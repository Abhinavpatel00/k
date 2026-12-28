/*
 * mu_vk_impl.c -- Vulkan 1.3 bindless implementation for mu_vk.h.
 *
 * Pure C11; VMA lives behind the C shim in mu_vk_vma.cpp.
 * Links with volk.c, mu_id_pool.c, mu_bitset.c and mu_vk_vma.o (no -lvulkan).
 * Follows external/mu_lib/AGENTS.md: flat data, named tunables, MU_COLD/
 * MU_NOINLINE cold paths, MU_ASSERT contracts, lookup tables, zero frame malloc.
 */

#define MU_VK_IMPLEMENTATION
#include "mu/mu_files.h"
#include "mu/mu_id_pool.h"
#include "mu_vk.h"
#include "mu_vk_prof.h"

#include <volk.h>
#include "mu_vk_vma.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct MuVkCapture {
    bool     requested;
    bool     pending;
    uint32_t slot;
    uint64_t timeline;
    uint32_t width, height;
    Format   format;
    uint32_t alloc_w, alloc_h;
    VkBuffer bufs[MU_VK_FRAMES_IN_FLIGHT];
    void    *allocs[MU_VK_FRAMES_IN_FLIGHT];
    uint8_t *mapped[MU_VK_FRAMES_IN_FLIGHT];
} MuVkCapture;

#if MU_VK_PROFILE
struct MuVkProf {
    mu_stats       frame_stats;
    mu_stats       wait_stats;
    mu_stats       submit_stats;
    mu_alloc_stats cpu_alloc;

    VkQueryPool    qpools[MU_VK_FRAMES_IN_FLIGHT];
    uint32_t       q_count[MU_VK_FRAMES_IN_FLIGHT];
    uint32_t       span_count[MU_VK_FRAMES_IN_FLIGHT];
    uint32_t       frame_span_id[MU_VK_FRAMES_IN_FLIGHT];
    char           span_names[MU_VK_FRAMES_IN_FLIGHT][MU_VK_PROF_MAX_GPU_SPANS][MU_VK_PROF_SPAN_NAME_LEN];
    uint32_t       span_qbegin[MU_VK_FRAMES_IN_FLIGHT][MU_VK_PROF_MAX_GPU_SPANS];
    uint32_t       span_qend[MU_VK_FRAMES_IN_FLIGHT][MU_VK_PROF_MAX_GPU_SPANS];
    float          timestamp_period_ns;
    bool           timestamps_supported;

    GpuSpan        last_spans[MU_VK_PROF_MAX_GPU_SPANS];
    uint32_t       last_span_count;
    double         last_gpu_frame_ms;
    bool           last_gpu_valid;

    double         last_frame_ms;
    double         last_wait_ms;
    double         last_submit_ms;
    double         frame_start_ms;
    double         last_log_ms;

    FrameCounters  cur_cnt;
    FrameCounters  last_cnt;
    uint32_t       last_reaped;
    uint64_t       ubo_peak, vbo_peak, staging_peak;
    uint64_t       ubo_last, vbo_last, staging_last;

    uint64_t       mem_bytes[MEM_CAT_COUNT];
    uint64_t       mem_cap_bytes;
    uint32_t       warn_pct;
    uint32_t       crit_pct;
    bool           has_ext_budget;
};

static double prof_now_ms(void) {
    return (double)mu_time_now() * 1e-6;
}

static void prof_mem_add(Ctx *c, uint32_t cat, uint64_t bytes) {
    if (c && c->prof && cat < MEM_CAT_COUNT) {
        c->prof->mem_bytes[cat] += bytes;
    }
}

static void prof_mem_sub(Ctx *c, uint32_t cat, uint64_t bytes) {
    if (c && c->prof && cat < MEM_CAT_COUNT) {
        if (c->prof->mem_bytes[cat] >= bytes) c->prof->mem_bytes[cat] -= bytes;
        else c->prof->mem_bytes[cat] = 0u;
    }
}
#endif /* MU_VK_PROFILE */

/* ----------------------------------------------------------------------- */
/* Named tunables and constants (AGENTS.md Rule 16)                        */
/* ----------------------------------------------------------------------- */

static const uint32_t kInitialRegistryCap    = 64u;
static const uint32_t kMinUniformAlign       = 16u;
static const uint64_t kFrameUboWindowBytes   = 16384u; /* dynamic UBO descriptor range */
static const uint32_t kMinStagingAlign       = 16u;
static const uint32_t kMaxExtNames           = 64u;
static const uint32_t kSwapchainMinImageBias = 1u;
static const uint32_t kMaxAcquireRetries     = 2u;
static const uint64_t kWaitTimeoutNs         = UINT64_MAX;
static const uint64_t kBcBlockDim            = 4u;
static const uint32_t kMaxBarrierBatch       = 64u;

enum RetireKind {
    RETIRE_BUFFER = 1,
    RETIRE_IMAGE,
    RETIRE_VIEW,
    RETIRE_SAMPLER,
    RETIRE_PIPELINE,
    RETIRE_SHADER,
    RETIRE_QUERY_POOL,
    RETIRE_SWAPCHAIN,
    RETIRE_SLOT
};

enum DynFlags {
    DYN_BLEND_ENABLE     = 1u << 0,
    DYN_BLEND_EQUATION   = 1u << 1,
    DYN_COLOR_WRITE_MASK = 1u << 2,
    DYN_POLYGON_MODE     = 1u << 3
};

/* ----------------------------------------------------------------------- */
/* Cold logging & sticky error helpers                                     */
/* ----------------------------------------------------------------------- */

MU_COLD MU_NOINLINE static void log_err(const char *fmt, ...) {
    va_list args;
    fprintf(stderr, "[mu_vk] ");
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    va_end(args);
    fputc('\n', stderr);
}

MU_COLD MU_NOINLINE static GpuStatus set_error(Ctx *c, GpuStatus status, const char *fmt, ...) {
    va_list args;
    if (c && c->hot.frame_status == STATUS_OK) {
        c->hot.frame_status = status;
    }
    fprintf(stderr, "[mu_vk:%s] ", status_str(status));
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    va_end(args);
    fputc('\n', stderr);
    return status;
}

MU_COLD MU_NOINLINE static VKAPI_ATTR VkBool32 VKAPI_CALL debug_callback(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT type,
    const VkDebugUtilsMessengerCallbackDataEXT *data,
    void *user) {
    (void)type;
    (void)user;
    if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT) {
        fprintf(stderr, "[vulkan] %s\n", data->pMessage ? data->pMessage : "(null)");
    }
    return VK_FALSE;
}

static bool is_depth_format(Format fmt) {
    return fmt == FORMAT_D16_UNORM || fmt == FORMAT_D32_SFLOAT ||
           fmt == FORMAT_D24_UNORM_S8_UINT || fmt == FORMAT_D32_SFLOAT_S8_UINT;
}

static bool has_stencil_format(Format fmt) {
    return fmt == FORMAT_D24_UNORM_S8_UINT || fmt == FORMAT_D32_SFLOAT_S8_UINT ||
           fmt == FORMAT_S8_UINT;
}

static VkImageAspectFlags infer_aspect(Format fmt, uint32_t aspect) {
    if (aspect != 0u) return (VkImageAspectFlags)aspect;
    if (fmt == FORMAT_S8_UINT) return VK_IMAGE_ASPECT_STENCIL_BIT;
    if (has_stencil_format(fmt)) return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    if (is_depth_format(fmt)) return VK_IMAGE_ASPECT_DEPTH_BIT;
    return VK_IMAGE_ASPECT_COLOR_BIT;
}

static bool is_bc_format(Format fmt) {
    return fmt >= FORMAT_BC1_RGB_UNORM && fmt <= FORMAT_BC7_SRGB;
}

static uint32_t format_block_bytes(Format fmt) {
    switch (fmt) {
        case FORMAT_R8_UNORM:                                               return 1u;
        case FORMAT_R8G8_UNORM: case FORMAT_R16_SFLOAT: case FORMAT_D16_UNORM: return 2u;
        case FORMAT_R8G8B8A8_UNORM: case FORMAT_R8G8B8A8_SRGB:
        case FORMAT_B8G8R8A8_UNORM: case FORMAT_B8G8R8A8_SRGB:
        case FORMAT_R10G10B10A2_UNORM: case FORMAT_B10G11R11_UFLOAT:
        case FORMAT_R16G16_SFLOAT: case FORMAT_R32_UINT: case FORMAT_R32_SINT:
        case FORMAT_R32_SFLOAT: case FORMAT_D32_SFLOAT: case FORMAT_D24_UNORM_S8_UINT: return 4u;
        case FORMAT_R16G16B16A16_SFLOAT: case FORMAT_R32G32_SFLOAT:
        case FORMAT_D32_SFLOAT_S8_UINT:                                      return 8u;
        case FORMAT_R32G32B32_SFLOAT:                                        return 12u;
        case FORMAT_R32G32B32A32_SFLOAT:                                     return 16u;
        case FORMAT_BC1_RGB_UNORM: case FORMAT_BC1_RGB_SRGB:
        case FORMAT_BC1_RGBA_UNORM: case FORMAT_BC1_RGBA_SRGB:
        case FORMAT_BC4_UNORM: case FORMAT_BC4_SNORM:                        return 8u;
        case FORMAT_BC3_UNORM: case FORMAT_BC3_SRGB:
        case FORMAT_BC5_UNORM: case FORMAT_BC5_SNORM:
        case FORMAT_BC6H_UFLOAT: case FORMAT_BC6H_SFLOAT:
        case FORMAT_BC7_UNORM: case FORMAT_BC7_SRGB:                         return 16u;
        default:                                                             return 4u;
    }
}

static uint32_t mip_dim(uint32_t base, uint32_t mip) {
    uint32_t d = base >> mip;
    return d > 0u ? d : 1u;
}

/* ----------------------------------------------------------------------- */
/* Lookup tables for enum conversion (AGENTS.md Rule 5)                    */
/* ----------------------------------------------------------------------- */

static const VkAttachmentLoadOp kLoadOpTable[] = {
    VK_ATTACHMENT_LOAD_OP_CLEAR,
    VK_ATTACHMENT_LOAD_OP_LOAD,
    VK_ATTACHMENT_LOAD_OP_DONT_CARE
};

static const VkAttachmentStoreOp kStoreOpTable[] = {
    VK_ATTACHMENT_STORE_OP_STORE,
    VK_ATTACHMENT_STORE_OP_DONT_CARE
};

static const VkResolveModeFlagBits kResolveTable[] = {
    VK_RESOLVE_MODE_NONE,
    VK_RESOLVE_MODE_AVERAGE_BIT,
    VK_RESOLVE_MODE_MIN_BIT,
    VK_RESOLVE_MODE_MAX_BIT
};

static const VkPrimitiveTopology kTopologyTable[] = {
    VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
    VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
    VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
    VK_PRIMITIVE_TOPOLOGY_LINE_STRIP,
    VK_PRIMITIVE_TOPOLOGY_POINT_LIST
};

static const VkPrimitiveTopology kTopologyClassTable[] = {
    VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
    VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
    VK_PRIMITIVE_TOPOLOGY_POINT_LIST
};

static const VkCullModeFlags kCullTable[] = {
    VK_CULL_MODE_BACK_BIT,
    VK_CULL_MODE_FRONT_BIT,
    VK_CULL_MODE_NONE,
    VK_CULL_MODE_FRONT_AND_BACK
};

static const VkFrontFace kFrontFaceTable[] = {
    VK_FRONT_FACE_COUNTER_CLOCKWISE,
    VK_FRONT_FACE_CLOCKWISE
};

static const VkCompareOp kCompareTable[] = {
    VK_COMPARE_OP_GREATER,
    VK_COMPARE_OP_LESS,
    VK_COMPARE_OP_GREATER_OR_EQUAL,
    VK_COMPARE_OP_LESS_OR_EQUAL,
    VK_COMPARE_OP_EQUAL,
    VK_COMPARE_OP_NOT_EQUAL,
    VK_COMPARE_OP_ALWAYS,
    VK_COMPARE_OP_NEVER
};

static const VkStencilOp kStencilOpTable[] = {
    VK_STENCIL_OP_KEEP,
    VK_STENCIL_OP_ZERO,
    VK_STENCIL_OP_REPLACE,
    VK_STENCIL_OP_INCREMENT_AND_CLAMP,
    VK_STENCIL_OP_DECREMENT_AND_CLAMP,
    VK_STENCIL_OP_INVERT,
    VK_STENCIL_OP_INCREMENT_AND_WRAP,
    VK_STENCIL_OP_DECREMENT_AND_WRAP
};

static const VkPolygonMode kPolygonTable[] = {
    VK_POLYGON_MODE_FILL,
    VK_POLYGON_MODE_LINE,
    VK_POLYGON_MODE_POINT
};

static const VkPresentModeKHR kPresentModeTable[] = {
    VK_PRESENT_MODE_MAILBOX_KHR,
    VK_PRESENT_MODE_FIFO_KHR,
    VK_PRESENT_MODE_FIFO_RELAXED_KHR,
    VK_PRESENT_MODE_IMMEDIATE_KHR
};

static const VkPipelineStageFlags2 kStageBits[] = {
    VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT,
    VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT,
    VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT,
    VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
    VK_PIPELINE_STAGE_2_PRE_RASTERIZATION_SHADERS_BIT,
    VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT,
    VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
    VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
    VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
    VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
    VK_PIPELINE_STAGE_2_COPY_BIT,
    VK_PIPELINE_STAGE_2_BLIT_BIT,
    VK_PIPELINE_STAGE_2_RESOLVE_BIT,
    VK_PIPELINE_STAGE_2_CLEAR_BIT,
    VK_PIPELINE_STAGE_2_HOST_BIT,
    VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT,
    VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
};
static const uint32_t kStageBitCount = (uint32_t)(sizeof(kStageBits) / sizeof(kStageBits[0]));

static const VkAccessFlags2 kAccessBits[] = {
    VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT,
    VK_ACCESS_2_INDEX_READ_BIT,
    VK_ACCESS_2_UNIFORM_READ_BIT,
    VK_ACCESS_2_SHADER_READ_BIT,
    VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
    VK_ACCESS_2_SHADER_STORAGE_READ_BIT,
    VK_ACCESS_2_SHADER_WRITE_BIT,
    VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
    VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT,
    VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
    VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT,
    VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
    VK_ACCESS_2_TRANSFER_READ_BIT,
    VK_ACCESS_2_TRANSFER_WRITE_BIT,
    VK_ACCESS_2_HOST_READ_BIT,
    VK_ACCESS_2_HOST_WRITE_BIT,
};
static const uint32_t kAccessBitCount = (uint32_t)(sizeof(kAccessBits) / sizeof(kAccessBits[0]));

static VkPipelineStageFlags2 to_vk_stage(uint32_t s) {
    VkPipelineStageFlags2 out = 0;
    while (s) {
        uint32_t i = (uint32_t)__builtin_ctz(s);
        s &= s - 1u;
        if (i < kStageBitCount) out |= kStageBits[i];
    }
    return out;
}

static VkAccessFlags2 to_vk_access(uint32_t a) {
    VkAccessFlags2 out = 0;
    while (a) {
        uint32_t i = (uint32_t)__builtin_ctz(a);
        a &= a - 1u;
        if (i < kAccessBitCount) out |= kAccessBits[i];
    }
    return out;
}

static VkPipelineColorBlendAttachmentState unpack_blend(BlendPacked packed, uint8_t disable_mask) {
    VkPipelineColorBlendAttachmentState st;
    memset(&st, 0, sizeof(st));
    st.colorWriteMask = (VkColorComponentFlags)((~disable_mask) & 0xFu);

    BlendPreset preset = (BlendPreset)(packed & 0x7u);
    switch (preset) {
        case BLEND_DISABLED:
            st.blendEnable = VK_FALSE;
            break;
        case BLEND_ALPHA:
            st.blendEnable         = VK_TRUE;
            st.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            st.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            st.colorBlendOp        = VK_BLEND_OP_ADD;
            st.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            st.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            st.alphaBlendOp        = VK_BLEND_OP_ADD;
            break;
        case BLEND_PREMULTIPLIED:
            st.blendEnable         = VK_TRUE;
            st.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
            st.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            st.colorBlendOp        = VK_BLEND_OP_ADD;
            st.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            st.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            st.alphaBlendOp        = VK_BLEND_OP_ADD;
            break;
        case BLEND_ADDITIVE:
            st.blendEnable         = VK_TRUE;
            st.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
            st.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
            st.colorBlendOp        = VK_BLEND_OP_ADD;
            st.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            st.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            st.alphaBlendOp        = VK_BLEND_OP_ADD;
            break;
        case BLEND_MULTIPLY:
            st.blendEnable         = VK_TRUE;
            st.srcColorBlendFactor = VK_BLEND_FACTOR_DST_COLOR;
            st.dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
            st.colorBlendOp        = VK_BLEND_OP_ADD;
            st.srcAlphaBlendFactor = VK_BLEND_FACTOR_DST_ALPHA;
            st.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
            st.alphaBlendOp        = VK_BLEND_OP_ADD;
            break;
        case BLEND_CUSTOM:
            st.blendEnable         = ((packed >> 3) & 1u) ? VK_TRUE : VK_FALSE;
            st.srcColorBlendFactor = (VkBlendFactor)((packed >> 4) & 0xFu);
            st.dstColorBlendFactor = (VkBlendFactor)((packed >> 8) & 0xFu);
            st.colorBlendOp        = (VkBlendOp)((packed >> 12) & 0x7u);
            st.srcAlphaBlendFactor = (VkBlendFactor)((packed >> 15) & 0xFu);
            st.dstAlphaBlendFactor = (VkBlendFactor)((packed >> 19) & 0xFu);
            st.alphaBlendOp        = (VkBlendOp)((packed >> 23) & 0x7u);
            break;
    }
    return st;
}

/* ----------------------------------------------------------------------- */
/* Hybrid image layout mirror                                              */
/* ----------------------------------------------------------------------- */

static ImageLayout img_get_layout(const ImageRecord *rec, uint32_t mip, uint32_t layer) {
    if (!rec->subresource_layouts) return rec->current_layout;
    uint32_t idx = mip * rec->array_layers + layer;
    return rec->subresource_layouts[idx];
}

static void img_set_layout(ImageRecord *rec, uint32_t base_mip, uint32_t mip_count,
                           uint32_t base_layer, uint32_t layer_count, ImageLayout layout) {
    if (!rec->subresource_layouts) {
        rec->current_layout = layout;
        return;
    }
    for (uint32_t m = base_mip; m < base_mip + mip_count; ++m) {
        uint32_t row = m * rec->array_layers;
        for (uint32_t l = base_layer; l < base_layer + layer_count; ++l) {
            rec->subresource_layouts[row + l] = layout;
        }
    }
}

/* ----------------------------------------------------------------------- */
/* Extension list helper                                                   */
/* ----------------------------------------------------------------------- */

static bool ext_in_list(const char *const *list, uint32_t count, const char *name) {
    for (uint32_t i = 0; i < count; ++i) {
        if (strcmp(list[i], name) == 0) return true;
    }
    return false;
}

static bool ext_push(const char **out, uint32_t *count, const char *name) {
    if (ext_in_list(out, *count, name)) return true;
    if (*count >= kMaxExtNames) return false;
    out[(*count)++] = name;
    return true;
}

static bool has_vk_ext(const VkExtensionProperties *props, uint32_t count, const char *name) {
    for (uint32_t i = 0; i < count; ++i) {
        if (strcmp(props[i].extensionName, name) == 0) return true;
    }
    return false;
}

static bool has_vk_layer(const VkLayerProperties *props, uint32_t count, const char *name) {
    for (uint32_t i = 0; i < count; ++i) {
        if (strcmp(props[i].layerName, name) == 0) return true;
    }
    return false;
}

/* ----------------------------------------------------------------------- */
/* Delete queue & deferred retirement                                      */
/* ----------------------------------------------------------------------- */

static uint64_t next_retire_timeline(const Ctx *c) {
    if (c->hot.frame_active) {
        return c->frames[c->hot.frame_slot].timeline_value;
    }
    return c->device.timeline_counter + 1u;
}

static void free_retire_record(Ctx *c, uint32_t idx) {
    RetireRecord *r = &c->deletes.records[idx];
    r->kind      = 0u;
    r->next_free = c->deletes.record_free_head;
    c->deletes.record_free_head = idx;
}

static void retire_callback(void *ptr, void *user) {
    Ctx *c = (Ctx *)user;
    uint32_t idx = (uint32_t)((uintptr_t)ptr - 1u);
    RetireRecord *r = &c->deletes.records[idx];
    VkDevice dev = c->device.device;

    switch ((enum RetireKind)r->kind) {
        case RETIRE_BUFFER:
#if MU_VK_PROFILE
            prof_mem_sub(c, r->u.buffer.mem_cat, r->u.buffer.alloc_bytes);
#endif
            mu_vk_vma_destroy_buffer(c->device.vma, r->u.buffer.buffer, r->u.buffer.alloc);
            break;
        case RETIRE_IMAGE:
#if MU_VK_PROFILE
            prof_mem_sub(c, r->u.image.mem_cat, r->u.image.alloc_bytes);
#endif
            mu_vk_vma_destroy_image(c->device.vma, r->u.image.image, r->u.image.alloc);
            break;
        case RETIRE_VIEW:
            if (r->u.view.view) vkDestroyImageView(dev, r->u.view.view, NULL);
            if (r->u.view.srv_slot != MU_VK_SLOT_NONE) {
                mu_id_pool_destroy_id(&c->bindless.srv_ids, r->u.view.srv_slot);
            }
            if (r->u.view.uav_slot != MU_VK_SLOT_NONE) {
                mu_id_pool_destroy_id(&c->bindless.uav_ids, r->u.view.uav_slot);
            }
            break;
        case RETIRE_SAMPLER:
            if (r->u.sampler.sampler) vkDestroySampler(dev, r->u.sampler.sampler, NULL);
            break;
        case RETIRE_PIPELINE:
            if (r->u.pipeline.pipeline) vkDestroyPipeline(dev, r->u.pipeline.pipeline, NULL);
            break;
        case RETIRE_SHADER:
            if (r->u.shader.module) vkDestroyShaderModule(dev, r->u.shader.module, NULL);
            break;
        case RETIRE_QUERY_POOL:
            if (r->u.query_pool.pool) vkDestroyQueryPool(dev, r->u.query_pool.pool, NULL);
            break;
        case RETIRE_SWAPCHAIN:
            if (r->u.swapchain.swapchain) {
                vkDestroySwapchainKHR(dev, r->u.swapchain.swapchain, NULL);
            }
            if (r->u.swapchain.fences) {
                for (uint32_t i = 0; i < r->u.swapchain.image_count; ++i) {
                    if (r->u.swapchain.fences[i]) {
                        vkDestroyFence(dev, r->u.swapchain.fences[i], NULL);
                    }
                }
                free(r->u.swapchain.fences);
            }
            break;
        case RETIRE_SLOT:
            if (r->u.slot.is_uav == 1u) {
                mu_id_pool_destroy_id(&c->bindless.uav_ids, r->u.slot.slot);
            } else if (r->u.slot.is_uav == 2u) {
                mu_id_pool_destroy_id(&c->bindless.sampler_ids, r->u.slot.slot);
            } else {
                mu_id_pool_destroy_id(&c->bindless.srv_ids, r->u.slot.slot);
            }
            break;
    }

    free_retire_record(c, idx);
}

static bool init_delete_queue(Ctx *c) {
    uint32_t qcap = c->config.delete_queue_capacity;
    uint32_t rcap = c->config.max_retire_records;
    if (!mu_deferred_free_init(&c->deletes.queue, qcap, retire_callback, c)) {
        return false;
    }
    c->deletes.records = (RetireRecord *)calloc(rcap, sizeof(RetireRecord));
    if (!c->deletes.records) {
        mu_deferred_free_destroy(&c->deletes.queue);
        return false;
    }
    c->deletes.record_capacity = rcap;
    for (uint32_t i = 0; i + 1u < rcap; ++i) {
        c->deletes.records[i].next_free = i + 1u;
    }
    c->deletes.records[rcap - 1u].next_free = UINT32_MAX;
    c->deletes.record_free_head = 0u;
    c->deletes.previous_peak    = 0u;
    return true;
}

static bool grow_retire_records(Ctx *c, uint32_t new_cap) {
    if (new_cap <= c->deletes.record_capacity) return true;
    RetireRecord *grown = (RetireRecord *)realloc(c->deletes.records,
                                                  (size_t)new_cap * sizeof(RetireRecord));
    if (!grown) return false;
    uint32_t old_cap = c->deletes.record_capacity;
    memset(grown + old_cap, 0, (size_t)(new_cap - old_cap) * sizeof(RetireRecord));
    for (uint32_t i = old_cap; i + 1u < new_cap; ++i) {
        grown[i].next_free = i + 1u;
    }
    grown[new_cap - 1u].next_free = c->deletes.record_free_head;
    c->deletes.record_free_head   = old_cap;
    c->deletes.records            = grown;
    c->deletes.record_capacity    = new_cap;
    return true;
}

static void push_retire(Ctx *c, const RetireRecord *rec_val) {
    if (c->deletes.record_free_head == UINT32_MAX) {
        if (!grow_retire_records(c, c->deletes.record_capacity * 2u)) {
            vkDeviceWaitIdle(c->device.device);
            mu_deferred_free_drain(&c->deletes.queue);
        }
    }
    if (c->deletes.queue.count >= c->deletes.queue.capacity) {
        if (!mu_deferred_free_reserve(&c->deletes.queue, c->deletes.queue.capacity * 2u)) {
            vkDeviceWaitIdle(c->device.device);
            mu_deferred_free_drain(&c->deletes.queue);
        }
    }
    uint32_t idx = c->deletes.record_free_head;
    c->deletes.record_free_head = c->deletes.records[idx].next_free;
    c->deletes.records[idx] = *rec_val;
    c->deletes.records[idx].next_free = UINT32_MAX;

    uint64_t retire_val = next_retire_timeline(c);
    if (c->deletes.queue.count > 0u && retire_val < c->deletes.last_submitted_timeline) {
        retire_val = c->deletes.last_submitted_timeline;
    }
    c->deletes.last_submitted_timeline = retire_val;
    if (!mu_deferred_free_push(&c->deletes.queue, retire_val, (void *)(uintptr_t)(idx + 1u))) {
        retire_callback((void *)(uintptr_t)(idx + 1u), c);
    }
    if (c->deletes.queue.count > c->deletes.previous_peak) {
        c->deletes.previous_peak = c->deletes.queue.count;
    }
}

static void reap_completed(Ctx *c) {
    uint64_t completed = 0u;
    if (c->device.timeline_semaphore &&
        vkGetSemaphoreCounterValue(c->device.device, c->device.timeline_semaphore, &completed) == VK_SUCCESS) {
        uint32_t reaped = mu_deferred_free_reap(&c->deletes.queue, completed);
#if MU_VK_PROFILE
        if (c->prof) c->prof->last_reaped += reaped;
#else
        (void)reaped;
#endif
    }
}

/* ----------------------------------------------------------------------- */
/* Bindless descriptor helpers (set 0: SRV/UAV/sampler, set 1: frame UBO)  */
/* ----------------------------------------------------------------------- */

static void mark_dirty_bit(mu_bitset *bits, uint32_t *counter, uint32_t slot) {
    if (!mu_bitset_test(bits, slot)) {
        mu_bitset_set(bits, slot);
        ++(*counter);
    }
}

static void flush_binding_words(Ctx *c, uint32_t binding, VkDescriptorType type,
                                mu_bitset *dirty_bits, uint32_t *dirty_count,
                                const VkDescriptorImageInfo *mirror) {
    if (*dirty_count == 0u) return;

    VkWriteDescriptorSet *writes = c->bindless.write_scratch;
    VkDescriptorImageInfo *infos = c->bindless.info_scratch;
    uint32_t batch = 0u;

    size_t slot = 0;
    while (*dirty_count > 0u && mu_bitset_next_set_bit(dirty_bits, &slot)) {
        mu_bitset_reset(dirty_bits, slot);
        --(*dirty_count);

        infos[batch] = mirror[slot];
        VkWriteDescriptorSet *wr = &writes[batch];
        wr->sType            = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        wr->pNext            = NULL;
        wr->dstSet           = c->bindless.set;
        wr->dstBinding       = binding;
        wr->dstArrayElement  = (uint32_t)slot;
        wr->descriptorCount  = 1u;
        wr->descriptorType   = type;
        wr->pImageInfo       = &infos[batch];
        wr->pBufferInfo      = NULL;
        wr->pTexelBufferView = NULL;
        ++batch;

        if (batch == MU_VK_BINDLESS_FLUSH_BATCH) {
            vkUpdateDescriptorSets(c->device.device, batch, writes, 0u, NULL);
            batch = 0u;
        }
        ++slot;
    }
    if (batch > 0u) {
        vkUpdateDescriptorSets(c->device.device, batch, writes, 0u, NULL);
    }
}

void bindless_flush(Ctx *c) {
    MU_ASSERT(c);
    flush_binding_words(c, MU_VK_BINDING_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                        c->bindless.dirty_srv_bits,
                        &c->bindless.dirty_srv_count, c->bindless.srv_mirror);
    flush_binding_words(c, MU_VK_BINDING_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                        c->bindless.dirty_uav_bits,
                        &c->bindless.dirty_uav_count, c->bindless.uav_mirror);
    flush_binding_words(c, MU_VK_BINDING_SAMPLER, VK_DESCRIPTOR_TYPE_SAMPLER,
                        c->bindless.dirty_sampler_bits,
                        &c->bindless.dirty_sampler_count, c->bindless.sampler_mirror);
}

static bool init_bindless(Ctx *c) {
    BindlessState *b = &c->bindless;
    b->srv_capacity     = c->config.max_image_slots;
    b->uav_capacity     = c->config.max_storage_image_slots;
    b->sampler_capacity = c->config.max_samplers;

    mu_id_pool_init(&b->srv_ids, b->srv_capacity);
    mu_id_pool_init(&b->uav_ids, b->uav_capacity);
    mu_id_pool_init(&b->sampler_ids, b->sampler_capacity);

    b->dirty_srv_bits     = mu_bitset_create_with_capacity(b->srv_capacity);
    b->dirty_uav_bits     = mu_bitset_create_with_capacity(b->uav_capacity);
    b->dirty_sampler_bits = mu_bitset_create_with_capacity(b->sampler_capacity);
    b->write_scratch      = (VkWriteDescriptorSet *)calloc(MU_VK_BINDLESS_FLUSH_BATCH, sizeof(VkWriteDescriptorSet));
    b->info_scratch       = (VkDescriptorImageInfo *)calloc(MU_VK_BINDLESS_FLUSH_BATCH, sizeof(VkDescriptorImageInfo));
    b->srv_mirror         = (VkDescriptorImageInfo *)calloc(b->srv_capacity, sizeof(VkDescriptorImageInfo));
    b->uav_mirror         = (VkDescriptorImageInfo *)calloc(b->uav_capacity, sizeof(VkDescriptorImageInfo));
    b->sampler_mirror     = (VkDescriptorImageInfo *)calloc(b->sampler_capacity, sizeof(VkDescriptorImageInfo));
    b->srv_retire_values     = (uint64_t *)calloc(b->srv_capacity, sizeof(uint64_t));
    b->uav_retire_values     = (uint64_t *)calloc(b->uav_capacity, sizeof(uint64_t));
    b->sampler_retire_values = (uint64_t *)calloc(b->sampler_capacity, sizeof(uint64_t));

    if (!b->dirty_srv_bits || !b->dirty_uav_bits || !b->dirty_sampler_bits ||
        !b->write_scratch || !b->info_scratch || !b->srv_mirror ||
        !b->uav_mirror || !b->sampler_mirror || !b->srv_retire_values ||
        !b->uav_retire_values || !b->sampler_retire_values) {
        return false;
    }

    /* set 0: UPDATE_AFTER_BIND bindless heap (SRV, UAV, Sampler). */
    VkDescriptorSetLayoutBinding bindings[3];
    memset(bindings, 0, sizeof(bindings));
    bindings[0].binding         = MU_VK_BINDING_SAMPLED_IMAGE;
    bindings[0].descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    bindings[0].descriptorCount = b->srv_capacity;
    bindings[0].stageFlags      = VK_SHADER_STAGE_ALL;
    bindings[1].binding         = MU_VK_BINDING_STORAGE_IMAGE;
    bindings[1].descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    bindings[1].descriptorCount = b->uav_capacity;
    bindings[1].stageFlags      = VK_SHADER_STAGE_ALL;
    bindings[2].binding         = MU_VK_BINDING_SAMPLER;
    bindings[2].descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLER;
    bindings[2].descriptorCount = b->sampler_capacity;
    bindings[2].stageFlags      = VK_SHADER_STAGE_ALL;

    VkDescriptorBindingFlags bflags[3] = {
        VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT,
        VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT,
        VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT
    };
    VkDescriptorSetLayoutBindingFlagsCreateInfo bf_ci;
    memset(&bf_ci, 0, sizeof(bf_ci));
    bf_ci.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
    bf_ci.bindingCount  = 3u;
    bf_ci.pBindingFlags = bflags;

    VkDescriptorSetLayoutCreateInfo sl_ci;
    memset(&sl_ci, 0, sizeof(sl_ci));
    sl_ci.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    sl_ci.pNext        = &bf_ci;
    sl_ci.flags        = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
    sl_ci.bindingCount = 3u;
    sl_ci.pBindings    = bindings;

    if (vkCreateDescriptorSetLayout(c->device.device, &sl_ci, NULL, &b->set_layout) != VK_SUCCESS) {
        return false;
    }

    VkDescriptorPoolSize psizes[3] = {
        { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, b->srv_capacity },
        { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, b->uav_capacity },
        { VK_DESCRIPTOR_TYPE_SAMPLER,       b->sampler_capacity }
    };
    VkDescriptorPoolCreateInfo pool_ci;
    memset(&pool_ci, 0, sizeof(pool_ci));
    pool_ci.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pool_ci.flags         = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
    pool_ci.maxSets       = 1u;
    pool_ci.poolSizeCount = 3u;
    pool_ci.pPoolSizes    = psizes;

    if (vkCreateDescriptorPool(c->device.device, &pool_ci, NULL, &b->pool) != VK_SUCCESS) {
        return false;
    }

    VkDescriptorSetAllocateInfo ds_ai;
    memset(&ds_ai, 0, sizeof(ds_ai));
    ds_ai.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ds_ai.descriptorPool     = b->pool;
    ds_ai.descriptorSetCount = 1u;
    ds_ai.pSetLayouts        = &b->set_layout;
    if (vkAllocateDescriptorSets(c->device.device, &ds_ai, &b->set) != VK_SUCCESS) {
        return false;
    }

    /* set 1: UNIFORM_BUFFER_DYNAMIC for rings.uniform (core 1.3, zero per-frame updates). */
    VkDescriptorSetLayoutBinding ubo_binding;
    memset(&ubo_binding, 0, sizeof(ubo_binding));
    ubo_binding.binding         = MU_VK_BINDING_FRAME_UBO;
    ubo_binding.descriptorType  = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    ubo_binding.descriptorCount = 1u;
    ubo_binding.stageFlags      = VK_SHADER_STAGE_ALL;

    VkDescriptorSetLayoutCreateInfo ubo_sl_ci;
    memset(&ubo_sl_ci, 0, sizeof(ubo_sl_ci));
    ubo_sl_ci.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    ubo_sl_ci.bindingCount = 1u;
    ubo_sl_ci.pBindings    = &ubo_binding;
    if (vkCreateDescriptorSetLayout(c->device.device, &ubo_sl_ci, NULL, &b->ubo_set_layout) != VK_SUCCESS) {
        return false;
    }

    VkDescriptorPoolSize ubo_psize = { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1u };
    VkDescriptorPoolCreateInfo ubo_pool_ci;
    memset(&ubo_pool_ci, 0, sizeof(ubo_pool_ci));
    ubo_pool_ci.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    ubo_pool_ci.maxSets       = 1u;
    ubo_pool_ci.poolSizeCount = 1u;
    ubo_pool_ci.pPoolSizes    = &ubo_psize;
    if (vkCreateDescriptorPool(c->device.device, &ubo_pool_ci, NULL, &b->ubo_pool) != VK_SUCCESS) {
        return false;
    }

    VkDescriptorSetAllocateInfo ubo_ai;
    memset(&ubo_ai, 0, sizeof(ubo_ai));
    ubo_ai.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ubo_ai.descriptorPool     = b->ubo_pool;
    ubo_ai.descriptorSetCount = 1u;
    ubo_ai.pSetLayouts        = &b->ubo_set_layout;
    if (vkAllocateDescriptorSets(c->device.device, &ubo_ai, &b->ubo_set) != VK_SUCCESS) {
        return false;
    }

    /* Root pipeline layout: set 0 (bindless), set 1 (frame UBO), 128 B push constants. */
    VkDescriptorSetLayout layouts[2] = { b->set_layout, b->ubo_set_layout };
    VkPushConstantRange pc_range;
    pc_range.stageFlags = VK_SHADER_STAGE_ALL;
    pc_range.offset     = 0u;
    pc_range.size       = MU_VK_PUSH_BYTES;

    VkPipelineLayoutCreateInfo pl_ci;
    memset(&pl_ci, 0, sizeof(pl_ci));
    pl_ci.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pl_ci.setLayoutCount         = 2u;
    pl_ci.pSetLayouts            = layouts;
    pl_ci.pushConstantRangeCount = 1u;
    pl_ci.pPushConstantRanges    = &pc_range;
    if (vkCreatePipelineLayout(c->device.device, &pl_ci, NULL, &b->root_layout) != VK_SUCCESS) {
        return false;
    }

    return true;
}

static void destroy_bindless(Ctx *c) {
    BindlessState *b = &c->bindless;
    VkDevice dev = c->device.device;

    if (dev) {
        if (b->placeholder_image_view) vkDestroyImageView(dev, b->placeholder_image_view, NULL);
        if (b->placeholder_image && c->device.vma) {
            mu_vk_vma_destroy_image(c->device.vma, b->placeholder_image, b->placeholder_image_alloc);
        }
        if (b->placeholder_sampler) vkDestroySampler(dev, b->placeholder_sampler, NULL);
        if (b->root_layout)    vkDestroyPipelineLayout(dev, b->root_layout, NULL);
        if (b->ubo_pool)       vkDestroyDescriptorPool(dev, b->ubo_pool, NULL);
        if (b->ubo_set_layout) vkDestroyDescriptorSetLayout(dev, b->ubo_set_layout, NULL);
        if (b->pool)           vkDestroyDescriptorPool(dev, b->pool, NULL);
        if (b->set_layout)     vkDestroyDescriptorSetLayout(dev, b->set_layout, NULL);
    }

    if (b->srv_ids.ranges)     mu_id_pool_deinit(&b->srv_ids);
    if (b->uav_ids.ranges)     mu_id_pool_deinit(&b->uav_ids);
    if (b->sampler_ids.ranges) mu_id_pool_deinit(&b->sampler_ids);

    mu_bitset_free(b->dirty_srv_bits);
    mu_bitset_free(b->dirty_uav_bits);
    mu_bitset_free(b->dirty_sampler_bits);
    free(b->write_scratch);
    free(b->info_scratch);
    free(b->srv_mirror);
    free(b->uav_mirror);
    free(b->sampler_mirror);
    free(b->srv_retire_values);
    free(b->uav_retire_values);
    free(b->sampler_retire_values);
    memset(b, 0, sizeof(*b));
}

/* ----------------------------------------------------------------------- */
/* Continuous wrapping rings                                               */
/* ----------------------------------------------------------------------- */

static bool create_ring_buffer(void *alloc, uint64_t size_bytes, VkBufferUsageFlags usage,
                               VkBuffer *out_buf, void **out_alloc, uint8_t **out_mapped) {
    VkBufferCreateInfo bci;
    memset(&bci, 0, sizeof(bci));
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size  = size_bytes;
    bci.usage = usage;

    const uint32_t flags = MU_VMA_HOST_ACCESS_SEQUENTIAL_WRITE |
                           MU_VMA_ALLOW_TRANSFER_INSTEAD | MU_VMA_MAPPED;
    void *mapped = NULL;
    if (mu_vk_vma_create_buffer(alloc, &bci, flags, out_buf, out_alloc, &mapped) != VK_SUCCESS) {
        return false;
    }
    *out_mapped = (uint8_t *)mapped;
    return true;
}

static bool init_rings(Ctx *c) {
    RingState *r = &c->rings;
    void *alloc = c->device.vma;
    r->uniform_size = c->config.uniform_ring_bytes;
    r->vertex_size  = c->config.vertex_ring_bytes;
    r->staging_size = c->config.staging_ring_bytes;

    if (!create_ring_buffer(alloc, r->uniform_size,
                            VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                            &r->uniform, &r->uniform_alloc, &r->uniform_mapped)) {
        return false;
    }
    if (!create_ring_buffer(alloc, r->vertex_size,
                            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                                VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                            &r->vertex, &r->vertex_alloc, &r->vertex_mapped)) {
        return false;
    }
    if (!create_ring_buffer(alloc, r->staging_size,
                            VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                            &r->staging, &r->staging_alloc, &r->staging_mapped)) {
        return false;
    }
#if MU_VK_PROFILE
    prof_mem_add(c, MEM_CAT_RINGS,
                 mu_vk_vma_get_alloc_size(alloc, r->uniform_alloc) +
                 mu_vk_vma_get_alloc_size(alloc, r->vertex_alloc) +
                 mu_vk_vma_get_alloc_size(alloc, r->staging_alloc));
#endif

    /* Point set 1 binding 0 at rings.uniform once (dynamic offset selects slice).
     * Range must satisfy dynamicOffset + range <= ring_size (VUID 01979). */
    VkDescriptorBufferInfo bi;
    bi.buffer = r->uniform;
    bi.offset = 0u;
    bi.range  = MU_MIN(kFrameUboWindowBytes,
                        MU_MIN(r->uniform_size, c->device.properties.limits.maxUniformBufferRange));

    VkWriteDescriptorSet wr;
    memset(&wr, 0, sizeof(wr));
    wr.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    wr.dstSet          = c->bindless.ubo_set;
    wr.dstBinding      = MU_VK_BINDING_FRAME_UBO;
    wr.dstArrayElement = 0u;
    wr.descriptorCount = 1u;
    wr.descriptorType  = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    wr.pBufferInfo     = &bi;
    vkUpdateDescriptorSets(c->device.device, 1u, &wr, 0u, NULL);
    return true;
}

static void destroy_rings(Ctx *c) {
    RingState *r = &c->rings;
    void *alloc = c->device.vma;
    if (alloc) {
        if (r->uniform) mu_vk_vma_destroy_buffer(alloc, r->uniform, r->uniform_alloc);
        if (r->vertex)  mu_vk_vma_destroy_buffer(alloc, r->vertex, r->vertex_alloc);
        if (r->staging) mu_vk_vma_destroy_buffer(alloc, r->staging, r->staging_alloc);
    }
    memset(r, 0, sizeof(*r));
}

static bool ring_alloc(uint64_t *head, uint64_t tail, uint64_t ring_size,
                       uint64_t size_bytes, uint64_t alignment, uint64_t *out_offset) {
    if (size_bytes == 0u || size_bytes > ring_size) return false;
    uint64_t h = MU_ALIGN_UP(*head, alignment);
    uint64_t off = h % ring_size;
    if (off + size_bytes > ring_size) {
        h += ring_size - off;
        off = 0u;
    }
    if ((h + size_bytes) - tail > ring_size) return false;
    *head = h + size_bytes;
    *out_offset = off;
    return true;
}

bool uniform_push(Ctx *c, const void *src, uint32_t size_bytes, Slice *out) {
    MU_ASSERT(c && src && out);
    uint64_t window = MU_MIN(kFrameUboWindowBytes,
                              MU_MIN(c->rings.uniform_size, c->device.properties.limits.maxUniformBufferRange));
    if (size_bytes == 0u || size_bytes > window) return false;
    uint64_t align = MU_MAX((uint32_t)c->device.properties.limits.minUniformBufferOffsetAlignment, kMinUniformAlign);
    uint64_t off = 0u;
    /* Reserve `window` tail clearance so dynamicOffset + bi.range <= uniform_size. */
    uint64_t h = MU_ALIGN_UP(c->rings.uniform_head, align);
    off = h % c->rings.uniform_size;
    if (off + window > c->rings.uniform_size) {
        h += c->rings.uniform_size - off;
        off = 0u;
    }
    if ((h + size_bytes) - c->rings.uniform_tail > c->rings.uniform_size) {
        return false;
    }
    c->rings.uniform_head = h + size_bytes;
    memcpy(c->rings.uniform_mapped + off, src, size_bytes);
    out->offset_bytes = off;
    out->size_bytes   = size_bytes;
    return true;
}

bool vertex_push(Ctx *c, const void *src, uint64_t size_bytes, uint32_t alignment, Slice *out) {
    MU_ASSERT(c && src && out);
    uint64_t align = alignment > 0u ? (uint64_t)alignment : kMinStagingAlign;
    uint64_t off = 0u;
    if (!ring_alloc(&c->rings.vertex_head, c->rings.vertex_tail, c->rings.vertex_size,
                    size_bytes, align, &off)) {
        return false;
    }
    memcpy(c->rings.vertex_mapped + off, src, (size_t)size_bytes);
    out->offset_bytes = off;
    out->size_bytes   = size_bytes;
    return true;
}

bool staging_alloc(Ctx *c, uint64_t size_bytes, uint32_t alignment, StagingSlice *out) {
    MU_ASSERT(c && out);
    uint64_t copy_align = c->device.properties.limits.optimalBufferCopyOffsetAlignment;
    uint64_t align = alignment > 0u ? (uint64_t)alignment : kMinStagingAlign;
    if (copy_align > align) align = copy_align;
    uint64_t off = 0u;
    if (!ring_alloc(&c->rings.staging_head, c->rings.staging_tail, c->rings.staging_size,
                    size_bytes, align, &off)) {
        return false;
    }
    out->ptr          = c->rings.staging_mapped + off;
    out->offset_bytes = off;
    out->size_bytes   = size_bytes;
    return true;
}

/* ----------------------------------------------------------------------- */
/* Swapchain helpers                                                       */
/* ----------------------------------------------------------------------- */

static VkFormat choose_swapchain_format(const VkSurfaceFormatKHR *fmts, uint32_t count,
                                        Format requested) {
    if (requested != FORMAT_UNDEFINED) {
        VkFormat want = (VkFormat)requested;
        for (uint32_t i = 0; i < count; ++i) {
            if (fmts[i].format == want && fmts[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
                return want;
            }
        }
    }
    for (uint32_t i = 0; i < count; ++i) {
        if (fmts[i].format == VK_FORMAT_B8G8R8A8_SRGB &&
            fmts[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            return VK_FORMAT_B8G8R8A8_SRGB;
        }
    }
    return count > 0u ? fmts[0].format : VK_FORMAT_UNDEFINED;
}

static VkPresentModeKHR choose_present_mode(const VkPresentModeKHR *modes, uint32_t count,
                                            PresentMode requested) {
    VkPresentModeKHR want = kPresentModeTable[(uint32_t)requested < 4u ? (uint32_t)requested : 0u];
    for (uint32_t i = 0; i < count; ++i) {
        if (modes[i] == want) return want;
    }
    return VK_PRESENT_MODE_FIFO_KHR;
}

static void release_swapchain_handles(Ctx *c) {
    SwapchainHot *h = &c->swapchain.hot;
    for (uint32_t i = 0; i < h->image_count; ++i) {
        if (h->view_handles[i].h != MU_HANDLE_INVALID) {
            mu_handle_pool_free(&c->registries.image_views, h->view_handles[i].h);
            h->view_handles[i] = MU_VK_NO_IMAGE_VIEW;
        }
        if (h->image_handles[i].h != MU_HANDLE_INVALID) {
            mu_handle_pool_free(&c->registries.images, h->image_handles[i].h);
            h->image_handles[i] = MU_VK_NO_IMAGE;
        }
        if (h->views[i]) {
            vkDestroyImageView(c->device.device, h->views[i], NULL);
            h->views[i] = VK_NULL_HANDLE;
        }
        if (h->render_finished[i]) {
            vkDestroySemaphore(c->device.device, h->render_finished[i], NULL);
            h->render_finished[i] = VK_NULL_HANDLE;
        }
        if (h->present_fences[i]) {
            vkDestroyFence(c->device.device, h->present_fences[i], NULL);
            h->present_fences[i] = VK_NULL_HANDLE;
        }
        h->images[i] = VK_NULL_HANDLE;
        memset(&h->states[i], 0, sizeof(h->states[i]));
        h->states[i].frame_slot = UINT32_MAX;
    }
    h->image_count = 0u;
}

static GpuStatus build_swapchain(Ctx *c, uint32_t req_w, uint32_t req_h,
                                 Format req_fmt, PresentMode req_mode) {
    if (!c->instance.surface) {
        return set_error(c, STATUS_BAD_STATE, "create_swapchain called with no surface");
    }

    VkSurfaceCapabilitiesKHR caps;
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(c->device.physical, c->instance.surface, &caps) != VK_SUCCESS) {
        return set_error(c, STATUS_ERROR, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR failed");
    }

    uint32_t w = caps.currentExtent.width;
    uint32_t h = caps.currentExtent.height;
    if (w == UINT32_MAX || h == UINT32_MAX) {
        w = req_w > 0u ? req_w : c->swapchain.cold.width;
        h = req_h > 0u ? req_h : c->swapchain.cold.height;
        w = MU_MIN(MU_MAX(w, caps.minImageExtent.width), caps.maxImageExtent.width);
        h = MU_MIN(MU_MAX(h, caps.minImageExtent.height), caps.maxImageExtent.height);
    }
    if (w == 0u || h == 0u) {
        c->swapchain.cold.suspended = true;
        return STATUS_NOT_READY;
    }

    uint32_t fmt_count = 0u;
    vkGetPhysicalDeviceSurfaceFormatsKHR(c->device.physical, c->instance.surface, &fmt_count, NULL);
    VkSurfaceFormatKHR fmts[64];
    if (fmt_count > 64u) fmt_count = 64u;
    vkGetPhysicalDeviceSurfaceFormatsKHR(c->device.physical, c->instance.surface, &fmt_count, fmts);
    VkFormat vk_fmt = choose_swapchain_format(fmts, fmt_count, req_fmt);
    if (vk_fmt == VK_FORMAT_UNDEFINED) {
        return set_error(c, STATUS_UNSUPPORTED, "no usable surface format");
    }

    uint32_t pm_count = 0u;
    vkGetPhysicalDeviceSurfacePresentModesKHR(c->device.physical, c->instance.surface, &pm_count, NULL);
    VkPresentModeKHR pms[16];
    if (pm_count > 16u) pm_count = 16u;
    vkGetPhysicalDeviceSurfacePresentModesKHR(c->device.physical, c->instance.surface, &pm_count, pms);
    VkPresentModeKHR vk_mode = choose_present_mode(pms, pm_count, req_mode);

    uint32_t img_count = caps.minImageCount + kSwapchainMinImageBias;
    if (caps.maxImageCount > 0u && img_count > caps.maxImageCount) {
        img_count = caps.maxImageCount;
    }
    if (img_count > MU_VK_MAX_SWAPCHAIN_IMAGES) img_count = MU_VK_MAX_SWAPCHAIN_IMAGES;

    VkSwapchainKHR old_sc = c->swapchain.cold.swapchain;
    uint32_t qf[2] = { c->device.graphics_family, c->device.present_family };
    bool concurrent = (qf[0] != qf[1]);

    VkSwapchainCreateInfoKHR sci;
    memset(&sci, 0, sizeof(sci));
    sci.sType                 = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    sci.surface               = c->instance.surface;
    sci.minImageCount         = img_count;
    sci.imageFormat           = vk_fmt;
    sci.imageColorSpace       = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    sci.imageExtent.width     = w;
    sci.imageExtent.height    = h;
    sci.imageArrayLayers      = 1u;
    sci.imageUsage            = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    sci.imageSharingMode      = concurrent ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE;
    sci.queueFamilyIndexCount = concurrent ? 2u : 0u;
    sci.pQueueFamilyIndices   = concurrent ? qf : NULL;
    sci.preTransform          = caps.currentTransform;
    sci.compositeAlpha        = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    sci.presentMode           = vk_mode;
    sci.clipped               = VK_TRUE;
    sci.oldSwapchain          = old_sc;

    VkSwapchainKHR new_sc = VK_NULL_HANDLE;
    VkResult vr = vkCreateSwapchainKHR(c->device.device, &sci, NULL, &new_sc);
    if (vr != VK_SUCCESS) {
        return set_error(c, STATUS_ERROR, "vkCreateSwapchainKHR failed (%d)", (int)vr);
    }

    if (old_sc) {
        vkDeviceWaitIdle(c->device.device);
        release_swapchain_handles(c);
        vkDestroySwapchainKHR(c->device.device, old_sc, NULL);
    }

    c->swapchain.cold.swapchain           = new_sc;
    c->swapchain.cold.old_swapchain       = VK_NULL_HANDLE;
    c->swapchain.cold.format              = (Format)vk_fmt;
    c->swapchain.cold.width               = w;
    c->swapchain.cold.height              = h;
    c->swapchain.cold.present_mode        = req_mode;
    c->swapchain.cold.vsync               = (vk_mode == VK_PRESENT_MODE_FIFO_KHR || vk_mode == VK_PRESENT_MODE_FIFO_RELAXED_KHR);
    c->swapchain.cold.needs_recreate      = false;
    c->swapchain.cold.suspended           = false;
    c->swapchain.cold.concurrent_families = concurrent;

    uint32_t actual = 0u;
    vkGetSwapchainImagesKHR(c->device.device, new_sc, &actual, NULL);
    if (actual > MU_VK_MAX_SWAPCHAIN_IMAGES) actual = MU_VK_MAX_SWAPCHAIN_IMAGES;
    vkGetSwapchainImagesKHR(c->device.device, new_sc, &actual, c->swapchain.hot.images);
    c->swapchain.hot.image_count = actual;

    for (uint32_t i = 0; i < actual; ++i) {
        VkImageViewCreateInfo vci;
        memset(&vci, 0, sizeof(vci));
        vci.sType                           = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        vci.image                           = c->swapchain.hot.images[i];
        vci.viewType                        = VK_IMAGE_VIEW_TYPE_2D;
        vci.format                          = vk_fmt;
        vci.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
        vci.subresourceRange.levelCount     = 1u;
        vci.subresourceRange.layerCount     = 1u;
        if (vkCreateImageView(c->device.device, &vci, NULL, &c->swapchain.hot.views[i]) != VK_SUCCESS) {
            return set_error(c, STATUS_ERROR, "swapchain vkCreateImageView failed");
        }

        VkSemaphoreCreateInfo sem_ci = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, NULL, 0u };
        if (vkCreateSemaphore(c->device.device, &sem_ci, NULL, &c->swapchain.hot.render_finished[i]) != VK_SUCCESS) {
            return set_error(c, STATUS_ERROR, "swapchain render_finished semaphore failed");
        }

        if (c->swapchain.cold.has_present_fences) {
            VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, VK_FENCE_CREATE_SIGNALED_BIT };
            vkCreateFence(c->device.device, &fci, NULL, &c->swapchain.hot.present_fences[i]);
        }

        ImageRecord irec;
        memset(&irec, 0, sizeof(irec));
        irec.vk             = c->swapchain.hot.images[i];
        irec.width          = w;
        irec.height         = h;
        irec.depth          = 1u;
        irec.mip_levels     = 1u;
        irec.array_layers   = 1u;
        irec.format         = (Format)vk_fmt;
        irec.usage          = IMAGE_USAGE_COLOR_ATTACHMENT | IMAGE_USAGE_TRANSFER_DST;
        irec.sample_count   = 1u;
        irec.current_layout = LAYOUT_UNDEFINED;
        irec.is_swapchain   = true;
        irec.debug_name     = "swapchain_image";
        Image ih = { mu_handle_pool_alloc(&c->registries.images, &irec) };
        c->swapchain.hot.image_handles[i] = ih;

        ImageViewRecord vrec;
        memset(&vrec, 0, sizeof(vrec));
        vrec.vk           = c->swapchain.hot.views[i];
        vrec.owner        = ih;
        vrec.view_type    = VIEW_TYPE_2D;
        vrec.format       = (Format)vk_fmt;
        vrec.width        = w;
        vrec.height       = h;
        vrec.aspect       = ASPECT_COLOR;
        vrec.mip_count    = 1u;
        vrec.layer_count  = 1u;
        vrec.srv_slot     = MU_VK_SLOT_NONE;
        vrec.uav_slot     = MU_VK_SLOT_NONE;
        vrec.is_swapchain = true;
        vrec.debug_name   = "swapchain_view";
        ImageView vh = { mu_handle_pool_alloc(&c->registries.image_views, &vrec) };
        c->swapchain.hot.view_handles[i] = vh;
        c->swapchain.hot.states[i].frame_slot = UINT32_MAX;
    }

    return STATUS_OK;
}

GpuStatus create_swapchain(Ctx *c, const SwapchainDesc *desc) {
    MU_ASSERT(c && desc);
    if (c->hot.frame_status != STATUS_OK) return c->hot.frame_status;
    return build_swapchain(c, desc->width, desc->height, desc->color_format, desc->present_mode);
}

GpuStatus swapchain_resize(Ctx *c, uint32_t width, uint32_t height) {
    MU_ASSERT(c);
    if (width == 0u || height == 0u) {
        c->swapchain.cold.suspended = true;
        return STATUS_NOT_READY;
    }
    c->swapchain.cold.width          = width;
    c->swapchain.cold.height         = height;
    c->swapchain.cold.needs_recreate = true;
    c->swapchain.cold.suspended      = false;
    return STATUS_OK;
}

/* ----------------------------------------------------------------------- */
/* Context init / shutdown                                                 */
/* ----------------------------------------------------------------------- */

static bool check_required_features(const FeatureChain *f, uint32_t want) {
    if ((want & MU_VK_FEATURE_SYNCHRONIZATION2) && !f->v13.synchronization2) return false;
    if ((want & MU_VK_FEATURE_DYNAMIC_RENDERING) && !f->v13.dynamicRendering) return false;
    if ((want & MU_VK_FEATURE_TIMELINE_SEMAPHORE) && !f->v12.timelineSemaphore) return false;
    if ((want & MU_VK_FEATURE_BUFFER_DEVICE_ADDRESS) && !f->v12.bufferDeviceAddress) return false;
    if (want & MU_VK_FEATURE_DESCRIPTOR_INDEXING) {
        if (!f->v12.descriptorIndexing || !f->v12.runtimeDescriptorArray ||
            !f->v12.shaderSampledImageArrayNonUniformIndexing ||
            !f->v12.shaderStorageImageArrayNonUniformIndexing ||
            !f->v12.descriptorBindingSampledImageUpdateAfterBind ||
            !f->v12.descriptorBindingStorageImageUpdateAfterBind ||
            !f->v12.descriptorBindingUpdateUnusedWhilePending ||
            !f->v12.descriptorBindingPartiallyBound) {
            return false;
        }
    }
    if ((want & MU_VK_FEATURE_SCALAR_BLOCK_LAYOUT) && !f->v12.scalarBlockLayout) return false;
    if ((want & MU_VK_FEATURE_SHADER_INT64) && !f->core.features.shaderInt64) return false;
    if ((want & MU_VK_FEATURE_MULTI_DRAW_INDIRECT) && !f->core.features.multiDrawIndirect) return false;
    if ((want & MU_VK_FEATURE_DRAW_INDIRECT_FIRST_INSTANCE) && !f->core.features.drawIndirectFirstInstance) return false;
    if ((want & MU_VK_FEATURE_SHADER_DRAW_PARAMETERS) && !f->v11.shaderDrawParameters) return false;
    if ((want & MU_VK_FEATURE_SAMPLER_ANISOTROPY) && !f->core.features.samplerAnisotropy) return false;
    if ((want & MU_VK_FEATURE_16BIT_STORAGE) && !f->v11.storageBuffer16BitAccess) return false;
    if ((want & MU_VK_FEATURE_FULL_DRAW_INDEX32) && !f->core.features.fullDrawIndexUint32) return false;
    if ((want & MU_VK_FEATURE_MAINTENANCE4) && !f->v13.maintenance4) return false;
    return true;
}

static bool pick_physical_device(Ctx *c, const CtxDesc *desc, const char *const *dev_exts, uint32_t dev_ext_count) {
    uint32_t count = 0u;
    vkEnumeratePhysicalDevices(c->instance.instance, &count, NULL);
    if (count == 0u) return false;
    VkPhysicalDevice devs[16];
    if (count > 16u) count = 16u;
    vkEnumeratePhysicalDevices(c->instance.instance, &count, devs);

    DeviceType prefer = desc->prefer_type ? desc->prefer_type : DEVICE_TYPE_DISCRETE;
    int best_score = -1;
    VkPhysicalDevice best_pd = VK_NULL_HANDLE;
    uint32_t best_gfx = MU_VK_NO_QUEUE_FAMILY;
    uint32_t best_pres = MU_VK_NO_QUEUE_FAMILY;
    FeatureChain best_feats;
    memset(&best_feats, 0, sizeof(best_feats));

    for (uint32_t i = 0; i < count; ++i) {
        VkPhysicalDevice pd = devs[i];
        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(pd, &props);
        if (props.apiVersion < VK_API_VERSION_1_3) continue;

        uint32_t ec = 0u;
        vkEnumerateDeviceExtensionProperties(pd, NULL, &ec, NULL);
        VkExtensionProperties *ep = (VkExtensionProperties *)malloc((size_t)ec * sizeof(VkExtensionProperties));
        if (!ep) continue;
        vkEnumerateDeviceExtensionProperties(pd, NULL, &ec, ep);
        bool exts_ok = true;
        for (uint32_t k = 0; k < dev_ext_count; ++k) {
            if (!has_vk_ext(ep, ec, dev_exts[k])) { exts_ok = false; break; }
        }
        bool has_eds3 = has_vk_ext(ep, ec, VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME);
        bool has_m5   = has_vk_ext(ep, ec, VK_KHR_MAINTENANCE_5_EXTENSION_NAME);
        bool has_scm1 = has_vk_ext(ep, ec, VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
        free(ep);
        if (!exts_ok) continue;

        FeatureChain fc;
        memset(&fc, 0, sizeof(fc));
        fc.core.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        fc.v11.sType  = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
        fc.v12.sType  = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
        fc.v13.sType  = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
        fc.core.pNext = &fc.v11;
        fc.v11.pNext  = &fc.v12;
        fc.v12.pNext  = &fc.v13;
        void **tail = &fc.v13.pNext;
        if (has_m5 && (c->config.want_features & MU_VK_FEATURE_MAINTENANCE5)) {
            fc.maintenance5.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR;
            *tail = &fc.maintenance5;
            tail = &fc.maintenance5.pNext;
        }
        if (has_eds3 && (c->config.want_ext_bits & MU_VK_EXT_EXTENDED_DYNAMIC_STATE3)) {
            fc.eds3.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT;
            *tail = &fc.eds3;
            tail = &fc.eds3.pNext;
        }
        if (has_scm1 && (c->config.want_ext_bits & MU_VK_EXT_SWAPCHAIN_MAINTENANCE1)) {
            fc.swapchain_maintenance1.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT;
            *tail = &fc.swapchain_maintenance1;
            tail = &fc.swapchain_maintenance1.pNext;
        }
        vkGetPhysicalDeviceFeatures2(pd, &fc.core);
        if (!check_required_features(&fc, c->config.want_features)) continue;

        uint32_t qc = 0u;
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qc, NULL);
        VkQueueFamilyProperties qprops[32];
        if (qc > 32u) qc = 32u;
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qc, qprops);
        uint32_t gfx = MU_VK_NO_QUEUE_FAMILY;
        uint32_t pres = MU_VK_NO_QUEUE_FAMILY;
        for (uint32_t q = 0; q < qc; ++q) {
            bool is_gfx = (qprops[q].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) ==
                          (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT);
            VkBool32 is_pres = VK_FALSE;
            if (c->instance.surface) {
                vkGetPhysicalDeviceSurfaceSupportKHR(pd, q, c->instance.surface, &is_pres);
            }
            if (is_gfx && gfx == MU_VK_NO_QUEUE_FAMILY) gfx = q;
            if (is_gfx && is_pres && pres == MU_VK_NO_QUEUE_FAMILY) { gfx = q; pres = q; }
            if (is_pres && pres == MU_VK_NO_QUEUE_FAMILY) pres = q;
        }
        if (gfx == MU_VK_NO_QUEUE_FAMILY) continue;
        if (c->instance.surface && pres == MU_VK_NO_QUEUE_FAMILY) continue;

        int score = ((DeviceType)props.deviceType == prefer) ? 10 : 1;
        if (score > best_score) {
            best_score = score;
            best_pd    = pd;
            best_gfx   = gfx;
            best_pres  = pres;
            best_feats = fc;
        }
    }

    if (best_pd == VK_NULL_HANDLE) return false;
    c->device.physical        = best_pd;
    c->device.graphics_family = best_gfx;
    c->device.compute_family  = best_gfx;
    c->device.transfer_family = best_gfx;
    c->device.present_family  = (best_pres != MU_VK_NO_QUEUE_FAMILY) ? best_pres : best_gfx;
    c->device.features        = best_feats;
    vkGetPhysicalDeviceProperties(best_pd, &c->device.properties);
    vkGetPhysicalDeviceMemoryProperties(best_pd, &c->device.memory_properties);
    c->device.api_version = c->device.properties.apiVersion;
    return true;
}

static bool init_registries(Ctx *c) {
    return mu_handle_pool_init(&c->registries.buffers,     sizeof(BufferRecord),    kInitialRegistryCap) &&
           mu_handle_pool_init(&c->registries.images,      sizeof(ImageRecord),     kInitialRegistryCap) &&
           mu_handle_pool_init(&c->registries.image_views, sizeof(ImageViewRecord), kInitialRegistryCap) &&
           mu_handle_pool_init(&c->registries.pipelines,   sizeof(PipelineRecord),  kInitialRegistryCap) &&
           mu_handle_pool_init(&c->registries.shaders,     sizeof(ShaderRecord),    kInitialRegistryCap) &&
           mu_handle_pool_init(&c->registries.samplers,    sizeof(SamplerRecord),   32u) &&
           mu_handle_pool_init(&c->registries.query_pools, sizeof(QueryPoolRecord), 16u);
}

static void populate_cmd_fn_table(Ctx *c) {
    c->fn.bind_pipeline             = vkCmdBindPipeline;
    c->fn.bind_index_buffer         = vkCmdBindIndexBuffer;
    c->fn.push_constants            = vkCmdPushConstants;
    c->fn.set_viewport              = vkCmdSetViewport;
    c->fn.set_scissor               = vkCmdSetScissor;
    c->fn.draw                      = vkCmdDraw;
    c->fn.draw_indexed              = vkCmdDrawIndexed;
    c->fn.draw_indirect             = vkCmdDrawIndirect;
    c->fn.draw_indexed_indirect     = vkCmdDrawIndexedIndirect;
    c->fn.draw_indexed_indirect_count = vkCmdDrawIndexedIndirectCount;
    c->fn.dispatch                  = vkCmdDispatch;
    c->fn.dispatch_indirect         = vkCmdDispatchIndirect;
}

static void seed_draw_state(DrawState *s) {
    memset(s, 0, sizeof(*s));
    s->topology      = TOPOLOGY_TRIANGLES;
    s->cull          = CULL_BACK;
    s->front_face    = FRONT_CCW;
    s->depth_compare = COMPARE_GREATER;
    s->polygon       = POLYGON_FILL;
}

GpuStatus init_ctx(Ctx *c, const CtxDesc *desc) {
    MU_ASSERT(c && desc);
    memset(c, 0, sizeof(*c));
    c->config.want_features           = desc->want_features ? desc->want_features : (uint32_t)MU_VK_FEATURES_REQUIRED_DEFAULT;
    c->config.want_ext_bits           = desc->want_ext_bits;
    c->config.uniform_ring_bytes      = desc->uniform_ring_bytes ? desc->uniform_ring_bytes : MU_VK_RING_UNIFORM_DEFAULT_BYTES;
    c->config.vertex_ring_bytes       = desc->vertex_ring_bytes ? desc->vertex_ring_bytes : MU_VK_RING_VERTEX_DEFAULT_BYTES;
    c->config.staging_ring_bytes      = desc->staging_ring_bytes ? desc->staging_ring_bytes : MU_VK_RING_STAGING_DEFAULT_BYTES;
    c->config.max_image_slots         = desc->max_image_slots ? desc->max_image_slots : MU_VK_MAX_IMAGE_SLOTS;
    c->config.max_storage_image_slots = desc->max_storage_image_slots ? desc->max_storage_image_slots : MU_VK_MAX_STORAGE_IMAGE_SLOTS;
    c->config.max_samplers            = desc->max_samplers ? desc->max_samplers : MU_VK_MAX_SAMPLERS;
    c->config.max_pending_uploads     = desc->max_pending_uploads ? desc->max_pending_uploads : MU_VK_MAX_PENDING_UPLOADS;
    c->config.delete_queue_capacity   = desc->delete_queue_capacity ? desc->delete_queue_capacity : MU_VK_DELETE_QUEUE_CAPACITY;
    c->config.max_retire_records      = desc->max_retire_records ? desc->max_retire_records : MU_VK_MAX_RETIRE_RECORDS;
    c->config.validation_requested    = desc->enable_validation;

    if (volkInitialize() != VK_SUCCESS) {
        return set_error(c, STATUS_UNSUPPORTED, "volkInitialize failed (no Vulkan loader)");
    }

    uint32_t inst_ver = volkGetInstanceVersion();
    c->runtime.instance_api_version = inst_ver;
    if (inst_ver < VK_API_VERSION_1_3) {
        return set_error(c, STATUS_UNSUPPORTED, "Vulkan 1.3 required");
    }

    /* Instance layers & extensions. */
    const char *inst_layers[4];
    uint32_t inst_layer_count = 0u;
    const char *inst_exts[kMaxExtNames];
    uint32_t inst_ext_count = 0u;
    for (uint32_t i = 0; i < desc->num_instance_extensions; ++i) {
        ext_push(inst_exts, &inst_ext_count, desc->instance_extensions[i]);
    }
    if (desc->enable_validation) {
        uint32_t lc = 0u;
        vkEnumerateInstanceLayerProperties(&lc, NULL);
        VkLayerProperties *lp = (VkLayerProperties *)malloc((size_t)lc * sizeof(VkLayerProperties));
        bool have_val = false;
        if (lp) {
            vkEnumerateInstanceLayerProperties(&lc, lp);
            have_val = has_vk_layer(lp, lc, "VK_LAYER_KHRONOS_validation");
            free(lp);
        }
        if (have_val) {
            inst_layers[inst_layer_count++] = "VK_LAYER_KHRONOS_validation";
            ext_push(inst_exts, &inst_ext_count, VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
            c->runtime.validation_enabled = true;
        } else {
            log_err("validation requested but VK_LAYER_KHRONOS_validation not present");
        }
    }
    if (c->config.want_ext_bits & MU_VK_EXT_SWAPCHAIN_MAINTENANCE1) {
        ext_push(inst_exts, &inst_ext_count, VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME);
    }

    VkApplicationInfo app_info;
    memset(&app_info, 0, sizeof(app_info));
    app_info.sType              = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app_info.pApplicationName   = desc->app_name ? desc->app_name : "mu_vk";
    app_info.applicationVersion = desc->app_version;
    app_info.pEngineName        = "mu_vk";
    app_info.engineVersion      = 1u;
    app_info.apiVersion         = VK_API_VERSION_1_3;

    VkValidationFeatureEnableEXT vf_enables[1] = { VK_VALIDATION_FEATURE_ENABLE_DEBUG_PRINTF_EXT };
    VkValidationFeaturesEXT vf_ci;
    memset(&vf_ci, 0, sizeof(vf_ci));
    vf_ci.sType                       = VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT;
    vf_ci.enabledValidationFeatureCount = c->runtime.validation_enabled ? 1u : 0u;
    vf_ci.pEnabledValidationFeatures    = vf_enables;

    VkInstanceCreateInfo ici;
    memset(&ici, 0, sizeof(ici));
    ici.sType                   = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pNext                   = c->runtime.validation_enabled ? &vf_ci : NULL;
    ici.pApplicationInfo        = &app_info;
    ici.enabledLayerCount       = inst_layer_count;
    ici.ppEnabledLayerNames     = inst_layers;
    ici.enabledExtensionCount   = inst_ext_count;
    ici.ppEnabledExtensionNames = inst_exts;

    VkResult vr = vkCreateInstance(&ici, NULL, &c->instance.instance);
    if (vr != VK_SUCCESS) {
        return set_error(c, STATUS_ERROR, "vkCreateInstance failed (%d)", (int)vr);
    }
    volkLoadInstance(c->instance.instance);

    if (c->runtime.validation_enabled && vkCreateDebugUtilsMessengerEXT) {
        VkDebugUtilsMessengerCreateInfoEXT dm_ci;
        memset(&dm_ci, 0, sizeof(dm_ci));
        dm_ci.sType           = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
        dm_ci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT |
                                VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                                VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        dm_ci.messageType     = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                                VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                                VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        dm_ci.pfnUserCallback = debug_callback;
        vkCreateDebugUtilsMessengerEXT(c->instance.instance, &dm_ci, NULL, &c->instance.debug_messenger);
    }

    if (desc->create_surface) {
        if (!desc->create_surface(c, desc->surface_user, &c->instance.surface)) {
            shutdown_ctx(c);
            return set_error(c, STATUS_ERROR, "create_surface callback failed");
        }
        c->runtime.surface_present = (c->instance.surface != VK_NULL_HANDLE);
    }

    /* Device extensions. */
    const char *req_dev_exts[kMaxExtNames];
    uint32_t req_dev_ext_count = 0u;
    for (uint32_t i = 0; i < desc->num_device_extensions; ++i) {
        ext_push(req_dev_exts, &req_dev_ext_count, desc->device_extensions[i]);
    }
    if (c->config.want_ext_bits & MU_VK_EXT_SWAPCHAIN) {
        ext_push(req_dev_exts, &req_dev_ext_count, VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    }

    if (!pick_physical_device(c, desc, req_dev_exts, req_dev_ext_count)) {
        shutdown_ctx(c);
        return set_error(c, STATUS_UNSUPPORTED, "no Vulkan 1.3 device satisfies required features/extensions");
    }

    /* Enable optional device extensions if present. */
    bool has_mem_budget = false;
    uint32_t pd_ec = 0u;
    vkEnumerateDeviceExtensionProperties(c->device.physical, NULL, &pd_ec, NULL);
    VkExtensionProperties *pd_ep = (VkExtensionProperties *)malloc((size_t)pd_ec * sizeof(VkExtensionProperties));
    if (pd_ep) {
        vkEnumerateDeviceExtensionProperties(c->device.physical, NULL, &pd_ec, pd_ep);
        if (has_vk_ext(pd_ep, pd_ec, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME)) {
            ext_push(req_dev_exts, &req_dev_ext_count, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
            has_mem_budget = true;
        }
        if (c->runtime.validation_enabled &&
            has_vk_ext(pd_ep, pd_ec, VK_KHR_SHADER_NON_SEMANTIC_INFO_EXTENSION_NAME)) {
            ext_push(req_dev_exts, &req_dev_ext_count, VK_KHR_SHADER_NON_SEMANTIC_INFO_EXTENSION_NAME);
        }
        if ((c->config.want_ext_bits & MU_VK_EXT_PIPELINE_CREATION_FEEDBACK) &&
            has_vk_ext(pd_ep, pd_ec, VK_EXT_PIPELINE_CREATION_FEEDBACK_EXTENSION_NAME)) {
            ext_push(req_dev_exts, &req_dev_ext_count, VK_EXT_PIPELINE_CREATION_FEEDBACK_EXTENSION_NAME);
        }
        if ((c->config.want_ext_bits & MU_VK_EXT_SWAPCHAIN_MAINTENANCE1) &&
            has_vk_ext(pd_ep, pd_ec, VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME)) {
            ext_push(req_dev_exts, &req_dev_ext_count, VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
            c->swapchain.cold.has_present_fences = true;
        }
        if ((c->config.want_ext_bits & MU_VK_EXT_EXTENDED_DYNAMIC_STATE3) &&
            has_vk_ext(pd_ep, pd_ec, VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME)) {
            ext_push(req_dev_exts, &req_dev_ext_count, VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME);
        }
        if ((c->config.want_features & MU_VK_FEATURE_MAINTENANCE5) &&
            has_vk_ext(pd_ep, pd_ec, VK_KHR_MAINTENANCE_5_EXTENSION_NAME)) {
            ext_push(req_dev_exts, &req_dev_ext_count, VK_KHR_MAINTENANCE_5_EXTENSION_NAME);
        }
        free(pd_ep);
    }

    float q_prio = 1.0f;
    VkDeviceQueueCreateInfo qci[2];
    memset(qci, 0, sizeof(qci));
    uint32_t qci_count = 1u;
    qci[0].sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci[0].queueFamilyIndex = c->device.graphics_family;
    qci[0].queueCount       = 1u;
    qci[0].pQueuePriorities = &q_prio;
    if (c->device.present_family != c->device.graphics_family) {
        qci[1].sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        qci[1].queueFamilyIndex = c->device.present_family;
        qci[1].queueCount       = 1u;
        qci[1].pQueuePriorities = &q_prio;
        qci_count = 2u;
    }

    /* Enable ONLY requested/verified features (avoids driver bugs & robustBufferAccess overhead). */
    FeatureChain enabled;
    memset(&enabled, 0, sizeof(enabled));
    uint32_t wf = c->config.want_features;
    enabled.core.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    enabled.v11.sType  = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
    enabled.v12.sType  = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    enabled.v13.sType  = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    enabled.core.pNext = &enabled.v11;
    enabled.v11.pNext  = &enabled.v12;
    enabled.v12.pNext  = &enabled.v13;

    if (wf & MU_VK_FEATURE_SYNCHRONIZATION2)   enabled.v13.synchronization2 = VK_TRUE;
    if (wf & MU_VK_FEATURE_DYNAMIC_RENDERING)  enabled.v13.dynamicRendering = VK_TRUE;
    if (wf & MU_VK_FEATURE_MAINTENANCE4)       enabled.v13.maintenance4     = VK_TRUE;
    if (wf & MU_VK_FEATURE_TIMELINE_SEMAPHORE) enabled.v12.timelineSemaphore = VK_TRUE;
    if (wf & MU_VK_FEATURE_BUFFER_DEVICE_ADDRESS) enabled.v12.bufferDeviceAddress = VK_TRUE;
    if (wf & MU_VK_FEATURE_DESCRIPTOR_INDEXING) {
        enabled.v12.descriptorIndexing                         = VK_TRUE;
        enabled.v12.runtimeDescriptorArray                     = VK_TRUE;
        enabled.v12.shaderSampledImageArrayNonUniformIndexing  = VK_TRUE;
        enabled.v12.shaderStorageImageArrayNonUniformIndexing  = VK_TRUE;
        enabled.v12.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
        enabled.v12.descriptorBindingStorageImageUpdateAfterBind = VK_TRUE;
        enabled.v12.descriptorBindingUpdateUnusedWhilePending  = VK_TRUE;
        enabled.v12.descriptorBindingPartiallyBound            = VK_TRUE;
    }
    if (wf & MU_VK_FEATURE_SCALAR_BLOCK_LAYOUT) enabled.v12.scalarBlockLayout = VK_TRUE;
    if (wf & MU_VK_FEATURE_SHADER_INT64)        enabled.core.features.shaderInt64 = VK_TRUE;
    if (wf & MU_VK_FEATURE_MULTI_DRAW_INDIRECT) enabled.core.features.multiDrawIndirect = VK_TRUE;
    if (wf & MU_VK_FEATURE_DRAW_INDIRECT_FIRST_INSTANCE) enabled.core.features.drawIndirectFirstInstance = VK_TRUE;
    if (wf & MU_VK_FEATURE_SHADER_DRAW_PARAMETERS) enabled.v11.shaderDrawParameters = VK_TRUE;
    if (wf & MU_VK_FEATURE_16BIT_STORAGE)          enabled.v11.storageBuffer16BitAccess = VK_TRUE;
    if (wf & MU_VK_FEATURE_FULL_DRAW_INDEX32)      enabled.core.features.fullDrawIndexUint32 = VK_TRUE;
    if (wf & MU_VK_FEATURE_SAMPLER_ANISOTROPY)     enabled.core.features.samplerAnisotropy = VK_TRUE;

    void **en_tail = &enabled.v13.pNext;
    if (c->device.features.maintenance5.maintenance5) {
        enabled.maintenance5.sType        = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR;
        enabled.maintenance5.maintenance5 = VK_TRUE;
        *en_tail = &enabled.maintenance5;
        en_tail  = &enabled.maintenance5.pNext;
    }
    if (ext_in_list(req_dev_exts, req_dev_ext_count, VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME)) {
        enabled.eds3.sType                                      = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT;
        enabled.eds3.extendedDynamicState3ColorBlendEnable      = c->device.features.eds3.extendedDynamicState3ColorBlendEnable;
        enabled.eds3.extendedDynamicState3ColorBlendEquation    = c->device.features.eds3.extendedDynamicState3ColorBlendEquation;
        enabled.eds3.extendedDynamicState3ColorWriteMask        = c->device.features.eds3.extendedDynamicState3ColorWriteMask;
        enabled.eds3.extendedDynamicState3PolygonMode           = c->device.features.eds3.extendedDynamicState3PolygonMode;
        *en_tail = &enabled.eds3;
        en_tail  = &enabled.eds3.pNext;
    }
    if (c->swapchain.cold.has_present_fences && c->device.features.swapchain_maintenance1.swapchainMaintenance1) {
        enabled.swapchain_maintenance1.sType                 = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT;
        enabled.swapchain_maintenance1.swapchainMaintenance1 = VK_TRUE;
        *en_tail = &enabled.swapchain_maintenance1;
        en_tail  = &enabled.swapchain_maintenance1.pNext;
    }
    if (desc->user_pNext) {
        *en_tail = desc->user_pNext;
    }
    c->device.features = enabled;
    c->device.features.core.pNext = &c->device.features.v11;
    c->device.features.v11.pNext  = &c->device.features.v12;
    c->device.features.v12.pNext  = &c->device.features.v13;
    {
        void **fix_tail = &c->device.features.v13.pNext;
        *fix_tail = NULL;
        if (enabled.maintenance5.sType) {
            *fix_tail = &c->device.features.maintenance5;
            fix_tail  = &c->device.features.maintenance5.pNext;
            *fix_tail = NULL;
        }
        if (enabled.eds3.sType) {
            *fix_tail = &c->device.features.eds3;
            fix_tail  = &c->device.features.eds3.pNext;
            *fix_tail = NULL;
        }
        if (enabled.swapchain_maintenance1.sType) {
            *fix_tail = &c->device.features.swapchain_maintenance1;
            fix_tail  = &c->device.features.swapchain_maintenance1.pNext;
            *fix_tail = NULL;
        }
        if (desc->user_pNext) {
            *fix_tail = desc->user_pNext;
        }
    }

    VkDeviceCreateInfo dci;
    memset(&dci, 0, sizeof(dci));
    dci.sType                   = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.pNext                   = &c->device.features.core;
    dci.queueCreateInfoCount    = qci_count;
    dci.pQueueCreateInfos       = qci;
    dci.enabledExtensionCount   = req_dev_ext_count;
    dci.ppEnabledExtensionNames = req_dev_exts;

    vr = vkCreateDevice(c->device.physical, &dci, NULL, &c->device.device);
    if (vr != VK_SUCCESS) {
        shutdown_ctx(c);
        return set_error(c, STATUS_ERROR, "vkCreateDevice failed (%d)", (int)vr);
    }
    volkLoadDevice(c->device.device);
    populate_cmd_fn_table(c);

    vkGetDeviceQueue(c->device.device, c->device.graphics_family, 0u, &c->device.graphics_queue);
    c->device.compute_queue  = c->device.graphics_queue;
    c->device.transfer_queue = c->device.graphics_queue;
    vkGetDeviceQueue(c->device.device, c->device.present_family, 0u, &c->device.present_queue);
    c->device.enabled_features = c->config.want_features;

    /* VMA allocator via C shim (BDA enabled; opportunistic VK_EXT_memory_budget). */
    if (mu_vk_vma_create(c->device.physical, c->device.device, c->instance.instance,
                         has_mem_budget, &c->device.vma) != VK_SUCCESS) {
        shutdown_ctx(c);
        return set_error(c, STATUS_ERROR, "vmaCreateAllocator failed");
    }

#if MU_VK_PROFILE
    c->prof = (struct MuVkProf *)calloc(1u, sizeof(struct MuVkProf));
    if (!c->prof) {
        shutdown_ctx(c);
        return set_error(c, STATUS_ERROR, "profiler alloc failed");
    }
    mu_stats_init(&c->prof->frame_stats,  64u, 0.05, 100.0);
    mu_stats_init(&c->prof->wait_stats,   64u, 0.01, 100.0);
    mu_stats_init(&c->prof->submit_stats, 64u, 0.01, 100.0);
    mu_alloc_stats_init(&c->prof->cpu_alloc, NULL, NULL, NULL, NULL);
    c->prof->has_ext_budget      = has_mem_budget;
    c->prof->mem_cap_bytes       = desc->mem_budget_cap_bytes;
    c->prof->warn_pct            = desc->mem_warn_pct ? desc->mem_warn_pct : MU_VK_PROF_DEFAULT_WARN_PCT;
    c->prof->crit_pct            = desc->mem_crit_pct ? desc->mem_crit_pct : MU_VK_PROF_DEFAULT_CRIT_PCT;
    c->prof->timestamp_period_ns = c->device.properties.limits.timestampPeriod;
    c->prof->last_log_ms         = prof_now_ms();
    {
        uint32_t qfc = 0u;
        vkGetPhysicalDeviceQueueFamilyProperties(c->device.physical, &qfc, NULL);
        VkQueueFamilyProperties *qfp = qfc ? (VkQueueFamilyProperties *)malloc(qfc * sizeof(*qfp)) : NULL;
        if (qfp) {
            vkGetPhysicalDeviceQueueFamilyProperties(c->device.physical, &qfc, qfp);
            if (c->device.graphics_family < qfc) {
                c->prof->timestamps_supported =
                    (qfp[c->device.graphics_family].timestampValidBits > 0u) &&
                    (c->device.properties.limits.timestampPeriod > 0.0f);
            }
            free(qfp);
        }
    }
    if (c->prof->timestamps_supported) {
        for (uint32_t i = 0; i < MU_VK_FRAMES_IN_FLIGHT; ++i) {
            VkQueryPoolCreateInfo qpci;
            memset(&qpci, 0, sizeof(qpci));
            qpci.sType      = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
            qpci.queryType  = VK_QUERY_TYPE_TIMESTAMP;
            qpci.queryCount = MU_VK_PROF_MAX_GPU_SPANS * 2u;
            if (vkCreateQueryPool(c->device.device, &qpci, NULL, &c->prof->qpools[i]) != VK_SUCCESS) {
                c->prof->timestamps_supported = false;
            }
        }
    }
#endif

    /* Optional VkPipelineCache import. */
    VkPipelineCacheCreateInfo pcc_ci;
    memset(&pcc_ci, 0, sizeof(pcc_ci));
    pcc_ci.sType           = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
    pcc_ci.initialDataSize = (size_t)desc->pipeline_cache_size_bytes;
    pcc_ci.pInitialData    = desc->pipeline_cache_data;
    vkCreatePipelineCache(c->device.device, &pcc_ci, NULL, &c->device.pipeline_cache);

    /* Timeline semaphore. */
    VkSemaphoreTypeCreateInfo st_ci = {
        VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, NULL, VK_SEMAPHORE_TYPE_TIMELINE, 0u
    };
    VkSemaphoreCreateInfo sem_ci = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &st_ci, 0u };
    if (vkCreateSemaphore(c->device.device, &sem_ci, NULL, &c->device.timeline_semaphore) != VK_SUCCESS) {
        shutdown_ctx(c);
        return set_error(c, STATUS_ERROR, "timeline semaphore create failed");
    }

    if (!init_registries(c) || !init_delete_queue(c) || !init_bindless(c) || !init_rings(c)) {
        shutdown_ctx(c);
        return set_error(c, STATUS_ERROR, "subsystem init failed");
    }

    c->uploads.capacity = c->config.max_pending_uploads;
    c->uploads.records  = (UploadRecord *)calloc(c->uploads.capacity, sizeof(UploadRecord));
    if (!c->uploads.records) {
        shutdown_ctx(c);
        return set_error(c, STATUS_ERROR, "upload queue alloc failed");
    }

    /* Per-frame command pools, prologue + main CBs, acquire semaphores. */
    for (uint32_t i = 0; i < MU_VK_FRAMES_IN_FLIGHT; ++i) {
        FrameState *f = &c->frames[i];
        VkCommandPoolCreateInfo cp_ci;
        memset(&cp_ci, 0, sizeof(cp_ci));
        cp_ci.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        cp_ci.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        cp_ci.queueFamilyIndex = c->device.graphics_family;
        if (vkCreateCommandPool(c->device.device, &cp_ci, NULL, &f->cmdbuf_pool) != VK_SUCCESS) {
            shutdown_ctx(c);
            return set_error(c, STATUS_ERROR, "command pool create failed");
        }
        VkCommandBuffer cbs[2];
        VkCommandBufferAllocateInfo cb_ai = {
            VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, f->cmdbuf_pool,
            VK_COMMAND_BUFFER_LEVEL_PRIMARY, 2u
        };
        if (vkAllocateCommandBuffers(c->device.device, &cb_ai, cbs) != VK_SUCCESS) {
            shutdown_ctx(c);
            return set_error(c, STATUS_ERROR, "command buffer alloc failed");
        }
        f->prologue_cmdbuf = cbs[0];
        f->cmdbuf          = cbs[1];
        f->acquired_image  = UINT32_MAX;

        VkSemaphoreCreateInfo acq_ci = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, NULL, 0u };
        if (vkCreateSemaphore(c->device.device, &acq_ci, NULL, &f->image_available) != VK_SUCCESS) {
            shutdown_ctx(c);
            return set_error(c, STATUS_ERROR, "acquire semaphore create failed");
        }
        f->cmd.ctx = c;
        f->cmd.fn  = &c->fn;
        f->cmd.vk  = f->cmdbuf;
        seed_draw_state(&f->cmd.state);
    }

    c->runtime.initialized = true;
    return STATUS_OK;
}

static void auto_reap_registries(Ctx *c) {
    /* Dependency order: views -> images -> buffers -> pipelines -> shaders -> samplers -> queries. */
    while (mu_handle_pool_count(&c->registries.image_views) > 0u) {
        ImageView v = { mu_handle_pool_dense_handle(&c->registries.image_views, 0u) };
        const ImageViewRecord *rec = (const ImageViewRecord *)mu_handle_pool_get_const(&c->registries.image_views, v.h);
        if (rec && rec->is_swapchain) {
            mu_handle_pool_free(&c->registries.image_views, v.h);
        } else {
            destroy_image_view(c, v);
        }
    }
    while (mu_handle_pool_count(&c->registries.images) > 0u) {
        Image img = { mu_handle_pool_dense_handle(&c->registries.images, 0u) };
        const ImageRecord *rec = (const ImageRecord *)mu_handle_pool_get_const(&c->registries.images, img.h);
        if (rec && rec->is_swapchain) {
            mu_handle_pool_free(&c->registries.images, img.h);
        } else {
            destroy_image(c, img);
        }
    }
    while (mu_handle_pool_count(&c->registries.buffers) > 0u) {
        Buffer b = { mu_handle_pool_dense_handle(&c->registries.buffers, 0u) };
        destroy_buffer(c, b);
    }
    while (mu_handle_pool_count(&c->registries.pipelines) > 0u) {
        Pipeline p = { mu_handle_pool_dense_handle(&c->registries.pipelines, 0u) };
        destroy_pipeline(c, p);
    }
    while (mu_handle_pool_count(&c->registries.shaders) > 0u) {
        Shader s = { mu_handle_pool_dense_handle(&c->registries.shaders, 0u) };
        destroy_shader(c, s);
    }
    while (mu_handle_pool_count(&c->registries.samplers) > 0u) {
        Sampler s = { mu_handle_pool_dense_handle(&c->registries.samplers, 0u) };
        destroy_sampler(c, s);
    }
    while (mu_handle_pool_count(&c->registries.query_pools) > 0u) {
        QueryPool q = { mu_handle_pool_dense_handle(&c->registries.query_pools, 0u) };
        destroy_query_pool(c, q);
    }
}

void shutdown_ctx(Ctx *c) {
    if (!c || c->runtime.shutdown_complete) return;

    VkDevice dev = c->device.device;
    if (dev) {
        vkDeviceWaitIdle(dev);
        c->hot.frame_active = false;
        release_swapchain_handles(c);
        if (c->swapchain.cold.swapchain) {
            vkDestroySwapchainKHR(dev, c->swapchain.cold.swapchain, NULL);
            c->swapchain.cold.swapchain = VK_NULL_HANDLE;
        }
        auto_reap_registries(c);
        if (c->deletes.queue.entries) {
            mu_deferred_free_drain(&c->deletes.queue);
            mu_deferred_free_destroy(&c->deletes.queue);
        }
        free(c->deletes.records);
        c->deletes.records = NULL;

        for (uint32_t i = 0; i < MU_VK_FRAMES_IN_FLIGHT; ++i) {
            if (c->frames[i].image_available) vkDestroySemaphore(dev, c->frames[i].image_available, NULL);
            if (c->frames[i].cmdbuf_pool)     vkDestroyCommandPool(dev, c->frames[i].cmdbuf_pool, NULL);
        }
#if MU_VK_PROFILE
        if (c->prof) {
            for (uint32_t i = 0; i < MU_VK_FRAMES_IN_FLIGHT; ++i) {
                if (c->prof->qpools[i]) vkDestroyQueryPool(dev, c->prof->qpools[i], NULL);
            }
            free(c->prof);
            c->prof = NULL;
        }
#endif
        if (c->capture) {
            for (uint32_t i = 0; i < MU_VK_FRAMES_IN_FLIGHT; ++i) {
                if (c->capture->bufs[i])
                    mu_vk_vma_destroy_buffer(c->device.vma, c->capture->bufs[i], c->capture->allocs[i]);
            }
            free(c->capture);
            c->capture = NULL;
        }
        destroy_rings(c);
        destroy_bindless(c);
        if (c->device.timeline_semaphore) vkDestroySemaphore(dev, c->device.timeline_semaphore, NULL);
        if (c->device.pipeline_cache)     vkDestroyPipelineCache(dev, c->device.pipeline_cache, NULL);
        if (c->device.vma)                mu_vk_vma_destroy(c->device.vma);
        vkDestroyDevice(dev, NULL);
        c->device.device = VK_NULL_HANDLE;
    }

    free(c->uploads.records);
    c->uploads.records = NULL;

    mu_handle_pool_destroy(&c->registries.buffers);
    mu_handle_pool_destroy(&c->registries.images);
    mu_handle_pool_destroy(&c->registries.image_views);
    mu_handle_pool_destroy(&c->registries.pipelines);
    mu_handle_pool_destroy(&c->registries.shaders);
    mu_handle_pool_destroy(&c->registries.samplers);
    mu_handle_pool_destroy(&c->registries.query_pools);

    if (c->instance.surface && c->instance.instance) {
        vkDestroySurfaceKHR(c->instance.instance, c->instance.surface, NULL);
    }
    if (c->instance.debug_messenger && c->instance.instance && vkDestroyDebugUtilsMessengerEXT) {
        vkDestroyDebugUtilsMessengerEXT(c->instance.instance, c->instance.debug_messenger, NULL);
    }
    if (c->instance.instance) {
        vkDestroyInstance(c->instance.instance, NULL);
    }
    c->runtime.initialized       = false;
    c->runtime.shutdown_complete = true;
}

void ctx_wait_idle(Ctx *c) {
    MU_ASSERT(c);
    if (c->device.device) {
        vkDeviceWaitIdle(c->device.device);
        reap_completed(c);
    }
}

const char *status_str(GpuStatus s) {
    switch (s) {
        case STATUS_OK:           return "STATUS_OK";
        case STATUS_RING_FULL:    return "STATUS_RING_FULL";
        case STATUS_OUT_OF_DATE:  return "STATUS_OUT_OF_DATE";
        case STATUS_SUBOPTIMAL:   return "STATUS_SUBOPTIMAL";
        case STATUS_SLOT_FULL:    return "STATUS_SLOT_FULL";
        case STATUS_NOT_READY:    return "STATUS_NOT_READY";
        case STATUS_TIMEOUT:      return "STATUS_TIMEOUT";
        case STATUS_SURFACE_LOST: return "STATUS_SURFACE_LOST";
        case STATUS_DEVICE_LOST:  return "STATUS_DEVICE_LOST";
        case STATUS_BAD_PARAM:    return "STATUS_BAD_PARAM";
        case STATUS_BAD_STATE:    return "STATUS_BAD_STATE";
        case STATUS_UNSUPPORTED:  return "STATUS_UNSUPPORTED";
        default:                  return "STATUS_ERROR";
    }
}

bool pipeline_cache_export(const Ctx *c, void *out_data, uint64_t *io_size_bytes) {
    MU_ASSERT(c && io_size_bytes);
    if (!c->device.pipeline_cache) { *io_size_bytes = 0u; return false; }
    size_t sz = (size_t)*io_size_bytes;
    VkResult vr = vkGetPipelineCacheData(c->device.device, c->device.pipeline_cache, &sz, out_data);
    *io_size_bytes = (uint64_t)sz;
    return vr == VK_SUCCESS;
}

/* ----------------------------------------------------------------------- */
/* Buffers                                                                 */
/* ----------------------------------------------------------------------- */

Buffer create_buffer(Ctx *c, const BufferDesc *desc) {
    MU_ASSERT(c && desc);
    if (c->hot.frame_status != STATUS_OK || desc->size_bytes == 0u) return MU_VK_NO_BUFFER;

    VkBufferCreateInfo bci;
    memset(&bci, 0, sizeof(bci));
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size  = desc->size_bytes;
    bci.usage = (VkBufferUsageFlags)desc->usage;

    uint32_t vma_flags = 0u;
    if (desc->memory == MEM_HOST_UPLOAD) {
        vma_flags = MU_VMA_HOST_ACCESS_SEQUENTIAL_WRITE | MU_VMA_MAPPED;
    } else if (desc->memory == MEM_HOST_READBACK) {
        vma_flags = MU_VMA_HOST_ACCESS_RANDOM | MU_VMA_MAPPED;
    }

    VkBuffer vk_buf = VK_NULL_HANDLE;
    void *alloc = NULL;
    void *mapped = NULL;
    VkResult vr = mu_vk_vma_create_buffer(c->device.vma, &bci, vma_flags, &vk_buf, &alloc, &mapped);
    if (vr != VK_SUCCESS) {
        set_error(c, STATUS_ERROR, "vmaCreateBuffer failed (%d)", (int)vr);
        return MU_VK_NO_BUFFER;
    }

    BufferRecord rec;
    memset(&rec, 0, sizeof(rec));
    rec.vk         = vk_buf;
    rec.alloc      = alloc;
    rec.size_bytes = desc->size_bytes;
    rec.usage      = desc->usage;
    rec.memory     = desc->memory;
    rec.mapped     = (desc->memory == MEM_DEVICE_LOCAL) ? NULL : mapped;
    rec.debug_name = desc->debug_name;
#if MU_VK_PROFILE
    rec.alloc_bytes = mu_vk_vma_get_alloc_size(c->device.vma, alloc);
    rec.mem_cat     = MEM_CAT_BUFFERS;
    prof_mem_add(c, rec.mem_cat, rec.alloc_bytes);
#endif
    if (desc->usage & BUFFER_USAGE_SHADER_DEVICE_ADDRESS) {
        VkBufferDeviceAddressInfo bdai = {
            VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, NULL, vk_buf
        };
        rec.device_address = vkGetBufferDeviceAddress(c->device.device, &bdai);
    }

    Buffer h = { mu_handle_pool_alloc(&c->registries.buffers, &rec) };
    return h;
}

void destroy_buffer(Ctx *c, Buffer b) {
    if (!c || b.h == MU_HANDLE_INVALID) return;
    BufferRecord *rec = (BufferRecord *)mu_handle_pool_get(&c->registries.buffers, b.h);
    if (!rec) return;

    RetireRecord rr;
    memset(&rr, 0, sizeof(rr));
    rr.kind            = RETIRE_BUFFER;
    rr.u.buffer.buffer = rec->vk;
    rr.u.buffer.alloc  = rec->alloc;
#if MU_VK_PROFILE
    rr.u.buffer.alloc_bytes = rec->alloc_bytes;
    rr.u.buffer.mem_cat     = rec->mem_cat;
#endif
    push_retire(c, &rr);
    mu_handle_pool_free(&c->registries.buffers, b.h);
}

void *buffer_map(Ctx *c, Buffer b) {
    if (!c || b.h == MU_HANDLE_INVALID) return NULL;
    BufferRecord *rec = (BufferRecord *)mu_handle_pool_get(&c->registries.buffers, b.h);
    return rec ? rec->mapped : NULL;
}

void buffer_unmap(Ctx *c, Buffer b) {
    (void)c;
    (void)b;
}

static GpuStatus submit_buffer_copy_now(Ctx *c, VkBuffer dst, uint64_t dst_off,
                                        uint64_t staging_off, uint64_t size_bytes,
                                        uint64_t *out_ready_timeline) {
    if (c->hot.frame_active) {
        FrameState *f = &c->frames[c->hot.frame_slot];
        if (!f->cmd.has_uploads) {
            VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL,
                                            VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
            vkResetCommandBuffer(f->prologue_cmdbuf, 0u);
            vkBeginCommandBuffer(f->prologue_cmdbuf, &bi);
            f->cmd.has_uploads = true;
        }
        VkBufferCopy region = { staging_off, dst_off, size_bytes };
        vkCmdCopyBuffer(f->prologue_cmdbuf, c->rings.staging, dst, 1u, &region);
        if (out_ready_timeline) *out_ready_timeline = f->timeline_value;
        return STATUS_OK;
    }

    /* Outside frame: immediate single-shot submit on graphics queue. */
    VkCommandPool pool = c->frames[0].cmdbuf_pool;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    VkCommandBufferAllocateInfo ai = {
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool,
        VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1u
    };
    if (vkAllocateCommandBuffers(c->device.device, &ai, &cb) != VK_SUCCESS) {
        return STATUS_ERROR;
    }
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL,
                                    VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    vkBeginCommandBuffer(cb, &bi);
    VkBufferCopy region = { staging_off, dst_off, size_bytes };
    vkCmdCopyBuffer(cb, c->rings.staging, dst, 1u, &region);
    vkEndCommandBuffer(cb);

    uint64_t tv = ++c->device.timeline_counter;
    VkCommandBufferSubmitInfo cbsi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, NULL, cb, 0u };
    VkSemaphoreSubmitInfo sig = {
        VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, NULL, c->device.timeline_semaphore, tv,
        VK_PIPELINE_STAGE_2_TRANSFER_BIT, 0u
    };
    VkSubmitInfo2 si;
    memset(&si, 0, sizeof(si));
    si.sType                    = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    si.commandBufferInfoCount   = 1u;
    si.pCommandBufferInfos      = &cbsi;
    si.signalSemaphoreInfoCount = 1u;
    si.pSignalSemaphoreInfos    = &sig;
    vkQueueSubmit2(c->device.graphics_queue, 1u, &si, VK_NULL_HANDLE);

    VkSemaphoreWaitInfo wi = { VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, NULL, 0u, 1u,
                               &c->device.timeline_semaphore, &tv };
    vkWaitSemaphores(c->device.device, &wi, kWaitTimeoutNs);
    vkFreeCommandBuffers(c->device.device, pool, 1u, &cb);
    if (out_ready_timeline) *out_ready_timeline = tv;
    return STATUS_OK;
}

GpuStatus buffer_upload_staged(Ctx *c, Buffer dst, uint64_t dst_offset_bytes,
                               StagingSlice staged, uint64_t *out_ready_timeline) {
    MU_ASSERT(c);
    BufferRecord *rec = (BufferRecord *)mu_handle_pool_get(&c->registries.buffers, dst.h);
    if (!rec) return STATUS_BAD_PARAM;
#if MU_VK_PROFILE
    if (c->prof) c->prof->cur_cnt.upload_bytes += staged.size_bytes;
#endif
    return submit_buffer_copy_now(c, rec->vk, dst_offset_bytes, staged.offset_bytes,
                                  staged.size_bytes, out_ready_timeline);
}

GpuStatus buffer_upload(Ctx *c, Buffer dst, uint64_t dst_offset_bytes,
                        const void *src, uint64_t size_bytes, uint64_t *out_ready_timeline) {
    MU_ASSERT(c && src);
    StagingSlice s;
    if (!staging_alloc(c, size_bytes, kMinStagingAlign, &s)) {
        return STATUS_RING_FULL;
    }
    memcpy(s.ptr, src, (size_t)size_bytes);
    return buffer_upload_staged(c, dst, dst_offset_bytes, s, out_ready_timeline);
}

/* ----------------------------------------------------------------------- */
/* Images & ImageViews                                                     */
/* ----------------------------------------------------------------------- */

static void record_image_barrier_vk(VkCommandBuffer cb, VkImage img, VkImageAspectFlags aspect,
                                    uint32_t base_mip, uint32_t mip_count,
                                    uint32_t base_layer, uint32_t layer_count,
                                    VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access,
                                    VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access,
                                    VkImageLayout old_layout, VkImageLayout new_layout) {
    VkImageMemoryBarrier2 b;
    memset(&b, 0, sizeof(b));
    b.sType                           = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
    b.srcStageMask                    = src_stage;
    b.srcAccessMask                   = src_access;
    b.dstStageMask                    = dst_stage;
    b.dstAccessMask                   = dst_access;
    b.oldLayout                       = old_layout;
    b.newLayout                       = new_layout;
    b.srcQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
    b.image                           = img;
    b.subresourceRange.aspectMask     = aspect;
    b.subresourceRange.baseMipLevel   = base_mip;
    b.subresourceRange.levelCount     = mip_count;
    b.subresourceRange.baseArrayLayer = base_layer;
    b.subresourceRange.layerCount     = layer_count;

    VkDependencyInfo dep;
    memset(&dep, 0, sizeof(dep));
    dep.sType                   = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dep.imageMemoryBarrierCount = 1u;
    dep.pImageMemoryBarriers    = &b;
    vkCmdPipelineBarrier2(cb, &dep);
}

static void record_image_upload_vk(VkCommandBuffer cb, VkBuffer staging, ImageRecord *rec,
                                   uint32_t mip, uint32_t layer, const uint32_t offset[3],
                                   const uint32_t extent[3], uint32_t row_pitch_bytes,
                                   uint64_t staging_off, ImageLayout final_layout) {
    uint32_t w = extent[0] ? extent[0] : (mip_dim(rec->width, mip) - offset[0]);
    uint32_t h = extent[1] ? extent[1] : (mip_dim(rec->height, mip) - offset[1]);
    uint32_t d = extent[2] ? extent[2] : (mip_dim(rec->depth, mip) - offset[2]);
    VkImageAspectFlags aspect = infer_aspect(rec->format, 0u);
    ImageLayout old_layout = img_get_layout(rec, mip, layer);

    if (old_layout != LAYOUT_TRANSFER_DST_OPTIMAL) {
        record_image_barrier_vk(cb, rec->vk, aspect, mip, 1u, layer, 1u,
                                VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0u,
                                VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                (VkImageLayout)old_layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    }

    uint32_t row_texels = 0u;
    if (row_pitch_bytes > 0u) {
        uint32_t bb = format_block_bytes(rec->format);
        row_texels = is_bc_format(rec->format)
                         ? (row_pitch_bytes / bb) * (uint32_t)kBcBlockDim
                         : (row_pitch_bytes / bb);
    }

    VkBufferImageCopy copy;
    memset(&copy, 0, sizeof(copy));
    copy.bufferOffset                    = staging_off;
    copy.bufferRowLength                 = row_texels;
    copy.imageSubresource.aspectMask     = aspect;
    copy.imageSubresource.mipLevel       = mip;
    copy.imageSubresource.baseArrayLayer = layer;
    copy.imageSubresource.layerCount     = 1u;
    copy.imageOffset                     = (VkOffset3D){ (int32_t)offset[0], (int32_t)offset[1], (int32_t)offset[2] };
    copy.imageExtent                     = (VkExtent3D){ w, h, d };
    vkCmdCopyBufferToImage(cb, staging, rec->vk, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &copy);

    record_image_barrier_vk(cb, rec->vk, aspect, mip, 1u, layer, 1u,
                            VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                            VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_SHADER_READ_BIT,
                            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, (VkImageLayout)final_layout);
    img_set_layout(rec, mip, 1u, layer, 1u, final_layout);
}

Image create_image(Ctx *c, const ImageDesc *desc, ImageView *out_default_view) {
    MU_ASSERT(c && desc);
    if (out_default_view) *out_default_view = MU_VK_NO_IMAGE_VIEW;
    if (c->hot.frame_status != STATUS_OK || desc->width == 0u || desc->height == 0u) {
        return MU_VK_NO_IMAGE;
    }

    uint32_t depth   = desc->depth ? desc->depth : 1u;
    uint32_t mips    = desc->mip_levels ? desc->mip_levels : 1u;
    uint32_t layers  = desc->array_layers ? desc->array_layers : 1u;
    uint32_t samples = desc->sample_count ? desc->sample_count : 1u;

    VkImageCreateInfo ici;
    memset(&ici, 0, sizeof(ici));
    ici.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.flags         = (VkImageCreateFlags)desc->flags;
    ici.imageType     = (depth > 1u) ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    ici.format        = (VkFormat)desc->format;
    ici.extent        = (VkExtent3D){ desc->width, desc->height, depth };
    ici.mipLevels     = mips;
    ici.arrayLayers   = layers;
    ici.samples       = (VkSampleCountFlagBits)samples;
    ici.tiling        = VK_IMAGE_TILING_OPTIMAL;
    ici.usage         = (VkImageUsageFlags)desc->usage;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VkImage vk_img = VK_NULL_HANDLE;
    void *alloc = NULL;
    VkResult vr = mu_vk_vma_create_image(c->device.vma, &ici, MU_VMA_PREFER_DEVICE,
                                         &vk_img, &alloc);
    if (vr != VK_SUCCESS) {
        set_error(c, STATUS_ERROR, "vmaCreateImage failed (%d)", (int)vr);
        return MU_VK_NO_IMAGE;
    }

    ImageRecord rec;
    memset(&rec, 0, sizeof(rec));
    rec.vk             = vk_img;
    rec.alloc          = alloc;
    rec.width          = desc->width;
    rec.height         = desc->height;
    rec.depth          = depth;
    rec.mip_levels     = mips;
    rec.array_layers   = layers;
    rec.format         = desc->format;
    rec.usage          = desc->usage;
    rec.flags          = desc->flags;
    rec.sample_count   = samples;
    rec.current_layout = LAYOUT_UNDEFINED;
    rec.debug_name     = desc->debug_name;
#if MU_VK_PROFILE
    rec.alloc_bytes = mu_vk_vma_get_alloc_size(c->device.vma, alloc);
    rec.mem_cat     = (desc->usage & (IMAGE_USAGE_COLOR_ATTACHMENT | IMAGE_USAGE_DEPTH_ATTACHMENT))
                      ? MEM_CAT_RENDER_TARGETS : MEM_CAT_TEXTURES;
    prof_mem_add(c, rec.mem_cat, rec.alloc_bytes);
#endif
    if (mips > 1u || layers > 1u) {
        rec.subresource_layouts = (ImageLayout *)calloc((size_t)mips * (size_t)layers, sizeof(ImageLayout));
    }

    Image h = { mu_handle_pool_alloc(&c->registries.images, &rec) };
    if (out_default_view) {
        ImageViewDesc vd;
        memset(&vd, 0, sizeof(vd));
        vd.img        = h;
        vd.debug_name = desc->debug_name;
        *out_default_view = create_image_view(c, &vd);
    }
    return h;
}

void destroy_image(Ctx *c, Image img) {
    if (!c || img.h == MU_HANDLE_INVALID) return;
    ImageRecord *rec = (ImageRecord *)mu_handle_pool_get(&c->registries.images, img.h);
    if (!rec || rec->is_swapchain) return;
    MU_ASSERT(rec->bound_count == 0u);

    free(rec->subresource_layouts);
    rec->subresource_layouts = NULL;

    RetireRecord rr;
    memset(&rr, 0, sizeof(rr));
    rr.kind          = RETIRE_IMAGE;
    rr.u.image.image = rec->vk;
    rr.u.image.alloc = rec->alloc;
#if MU_VK_PROFILE
    rr.u.image.alloc_bytes = rec->alloc_bytes;
    rr.u.image.mem_cat     = rec->mem_cat;
#endif
    push_retire(c, &rr);
    mu_handle_pool_free(&c->registries.images, img.h);
}

ImageView create_image_view(Ctx *c, const ImageViewDesc *desc) {
    MU_ASSERT(c && desc);
    if (c->hot.frame_status != STATUS_OK || desc->img.h == MU_HANDLE_INVALID) {
        return MU_VK_NO_IMAGE_VIEW;
    }
    ImageRecord *irec = (ImageRecord *)mu_handle_pool_get(&c->registries.images, desc->img.h);
    if (!irec) return MU_VK_NO_IMAGE_VIEW;

    ImageViewType vtype = desc->view_type;
    if ((uint32_t)vtype == 0u) {
        if (irec->depth > 1u) vtype = VIEW_TYPE_3D;
        else if (irec->array_layers > 1u) vtype = VIEW_TYPE_2D_ARRAY;
        else vtype = VIEW_TYPE_2D;
    }
    Format fmt = (desc->format != FORMAT_UNDEFINED) ? desc->format : irec->format;
    uint32_t aspect = infer_aspect(fmt, desc->aspect);
    uint32_t mip_count = desc->mip_count ? desc->mip_count : (irec->mip_levels - desc->base_mip);
    uint32_t layer_count = desc->layer_count ? desc->layer_count : (irec->array_layers - desc->base_layer);
    uint32_t usage = desc->usage ? desc->usage : irec->usage;

    VkImageViewCreateInfo vci;
    memset(&vci, 0, sizeof(vci));
    vci.sType                           = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vci.image                           = irec->vk;
    vci.viewType                        = (VkImageViewType)vtype;
    vci.format                          = (VkFormat)fmt;
    vci.subresourceRange.aspectMask     = (VkImageAspectFlags)aspect;
    vci.subresourceRange.baseMipLevel   = desc->base_mip;
    vci.subresourceRange.levelCount     = mip_count;
    vci.subresourceRange.baseArrayLayer = desc->base_layer;
    vci.subresourceRange.layerCount     = layer_count;

    VkImageView vk_view = VK_NULL_HANDLE;
    VkResult vr = vkCreateImageView(c->device.device, &vci, NULL, &vk_view);
    if (vr != VK_SUCCESS) {
        set_error(c, STATUS_ERROR, "vkCreateImageView failed (%d)", (int)vr);
        return MU_VK_NO_IMAGE_VIEW;
    }

    uint32_t srv_slot = MU_VK_SLOT_NONE;
    uint32_t uav_slot = MU_VK_SLOT_NONE;
    if (usage & IMAGE_USAGE_SAMPLED) {
        if (mu_id_pool_create_id(&c->bindless.srv_ids, &srv_slot)) {
            VkDescriptorImageInfo *info = &c->bindless.srv_mirror[srv_slot];
            info->sampler     = VK_NULL_HANDLE;
            info->imageView   = vk_view;
            info->imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            mark_dirty_bit(c->bindless.dirty_srv_bits, &c->bindless.dirty_srv_count, srv_slot);
        } else {
            vkDestroyImageView(c->device.device, vk_view, NULL);
            set_error(c, STATUS_SLOT_FULL, "SRV bindless heap full");
            return MU_VK_NO_IMAGE_VIEW;
        }
    }
    if (usage & IMAGE_USAGE_STORAGE) {
        if (mu_id_pool_create_id(&c->bindless.uav_ids, &uav_slot)) {
            VkDescriptorImageInfo *info = &c->bindless.uav_mirror[uav_slot];
            info->sampler     = VK_NULL_HANDLE;
            info->imageView   = vk_view;
            info->imageLayout = VK_IMAGE_LAYOUT_GENERAL;
            mark_dirty_bit(c->bindless.dirty_uav_bits, &c->bindless.dirty_uav_count, uav_slot);
        } else {
            if (srv_slot != MU_VK_SLOT_NONE) mu_id_pool_destroy_id(&c->bindless.srv_ids, srv_slot);
            vkDestroyImageView(c->device.device, vk_view, NULL);
            set_error(c, STATUS_SLOT_FULL, "UAV bindless heap full");
            return MU_VK_NO_IMAGE_VIEW;
        }
    }

    ++irec->bound_count;

    ImageViewRecord vrec;
    memset(&vrec, 0, sizeof(vrec));
    vrec.vk          = vk_view;
    vrec.owner       = desc->img;
    vrec.view_type   = vtype;
    vrec.format      = fmt;
    vrec.width       = mip_dim(irec->width, desc->base_mip);
    vrec.height      = mip_dim(irec->height, desc->base_mip);
    vrec.aspect      = aspect;
    vrec.base_mip    = desc->base_mip;
    vrec.mip_count   = mip_count;
    vrec.base_layer  = desc->base_layer;
    vrec.layer_count = layer_count;
    vrec.srv_slot    = srv_slot;
    vrec.uav_slot    = uav_slot;
    vrec.debug_name  = desc->debug_name;

    ImageView vh = { mu_handle_pool_alloc(&c->registries.image_views, &vrec) };
    return vh;
}

void destroy_image_view(Ctx *c, ImageView v) {
    if (!c || v.h == MU_HANDLE_INVALID) return;
    ImageViewRecord *rec = (ImageViewRecord *)mu_handle_pool_get(&c->registries.image_views, v.h);
    if (!rec || rec->is_swapchain) return;

    ImageRecord *irec = (ImageRecord *)mu_handle_pool_get(&c->registries.images, rec->owner.h);
    if (irec && irec->bound_count > 0u) --irec->bound_count;

    RetireRecord rr;
    memset(&rr, 0, sizeof(rr));
    rr.kind            = RETIRE_VIEW;
    rr.u.view.view     = rec->vk;
    rr.u.view.srv_slot = rec->srv_slot;
    rr.u.view.uav_slot = rec->uav_slot;
    push_retire(c, &rr);
    mu_handle_pool_free(&c->registries.image_views, v.h);
}

static GpuStatus enqueue_image_upload(Ctx *c, Image img, uint32_t mip, uint32_t layer,
                                      const uint32_t offset[3], const uint32_t extent[3],
                                      uint32_t row_pitch_bytes, uint64_t staging_off,
                                      uint64_t size_bytes, uint64_t *out_ready_timeline) {
    ImageRecord *rec = (ImageRecord *)mu_handle_pool_get(&c->registries.images, img.h);
    if (!rec) return STATUS_BAD_PARAM;
    if (c->uploads.count >= c->uploads.capacity) return STATUS_RING_FULL;

    UploadRecord *u = &c->uploads.records[c->uploads.count++];
    u->img             = img;
    u->mip_level       = mip;
    u->array_layer     = layer;
    u->offset[0]       = offset[0];
    u->offset[1]       = offset[1];
    u->offset[2]       = offset[2];
    u->extent[0]       = extent[0];
    u->extent[1]       = extent[1];
    u->extent[2]       = extent[2];
    u->row_pitch_bytes = row_pitch_bytes;
    u->staging_offset  = staging_off;
    u->size_bytes      = size_bytes;
    u->final_layout    = (rec->usage & IMAGE_USAGE_STORAGE) ? LAYOUT_GENERAL : LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    u->valid           = true;

    if (out_ready_timeline) *out_ready_timeline = c->device.timeline_counter + 1u;
#if MU_VK_PROFILE
    if (c->prof) c->prof->cur_cnt.upload_bytes += size_bytes;
#endif
    return STATUS_OK;
}

GpuStatus image_upload_staged(Ctx *c, Image img, const ImageRegion *region,
                              uint32_t row_pitch_bytes, StagingSlice staged,
                              uint64_t *out_ready_timeline) {
    MU_ASSERT(c && region);
    return enqueue_image_upload(c, img, region->mip_level, region->base_layer,
                                region->offset, region->extent, row_pitch_bytes,
                                staged.offset_bytes, staged.size_bytes, out_ready_timeline);
}

GpuStatus image_upload(Ctx *c, Image img, const ImageUploadDesc *desc,
                       uint64_t *out_ready_timeline) {
    MU_ASSERT(c && desc && desc->pixels);
    StagingSlice s;
    if (!staging_alloc(c, desc->size_bytes, kMinStagingAlign, &s)) {
        return STATUS_RING_FULL;
    }
    memcpy(s.ptr, desc->pixels, (size_t)desc->size_bytes);
    return enqueue_image_upload(c, img, desc->mip_level, desc->array_layer,
                                desc->offset, desc->extent, desc->row_pitch_bytes,
                                s.offset_bytes, s.size_bytes, out_ready_timeline);
}

GpuStatus cmd_upload_image_staged(Cmd *c, Image img, const ImageRegion *region,
                                  uint32_t row_pitch_bytes, StagingSlice staged) {
    MU_ASSERT(c && c->ctx && region && !c->pass_active);
    ImageRecord *rec = (ImageRecord *)mu_handle_pool_get(&c->ctx->registries.images, img.h);
    if (!rec) return STATUS_BAD_PARAM;
    ImageLayout fl = (rec->usage & IMAGE_USAGE_STORAGE) ? LAYOUT_GENERAL : LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    record_image_upload_vk(c->vk, c->ctx->rings.staging, rec, region->mip_level, region->base_layer,
                           region->offset, region->extent, row_pitch_bytes, staged.offset_bytes, fl);
    return STATUS_OK;
}

GpuStatus cmd_upload_image(Cmd *c, Image img, const ImageUploadDesc *desc) {
    MU_ASSERT(c && c->ctx && desc && desc->pixels && !c->pass_active);
    StagingSlice s;
    if (!staging_alloc(c->ctx, desc->size_bytes, kMinStagingAlign, &s)) {
        return STATUS_RING_FULL;
    }
    memcpy(s.ptr, desc->pixels, (size_t)desc->size_bytes);
    ImageRegion r;
    memset(&r, 0, sizeof(r));
    r.mip_level  = desc->mip_level;
    r.base_layer = desc->array_layer;
    memcpy(r.offset, desc->offset, sizeof(r.offset));
    memcpy(r.extent, desc->extent, sizeof(r.extent));
    return cmd_upload_image_staged(c, img, &r, desc->row_pitch_bytes, s);
}

/* ----------------------------------------------------------------------- */
/* Samplers                                                                */
/* ----------------------------------------------------------------------- */

Sampler create_sampler(Ctx *c, const SamplerDesc *desc) {
    MU_ASSERT(c && desc);
    if (c->hot.frame_status != STATUS_OK) return MU_VK_NO_SAMPLER;

    VkFilter filter = desc->linear_filter ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    VkSamplerAddressMode addr = desc->repeat ? VK_SAMPLER_ADDRESS_MODE_REPEAT : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;

    VkSamplerCreateInfo sci;
    memset(&sci, 0, sizeof(sci));
    sci.sType        = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sci.magFilter    = filter;
    sci.minFilter    = filter;
    sci.mipmapMode   = desc->linear_filter ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = addr;
    sci.addressModeV = addr;
    sci.addressModeW = addr;
    sci.maxLod       = VK_LOD_CLAMP_NONE;
    if (desc->max_anisotropy > 1.0f && c->device.features.core.features.samplerAnisotropy) {
        sci.anisotropyEnable = VK_TRUE;
        sci.maxAnisotropy    = desc->max_anisotropy < c->device.properties.limits.maxSamplerAnisotropy
                                   ? desc->max_anisotropy
                                   : c->device.properties.limits.maxSamplerAnisotropy;
    }
    if (desc->compare_enable) {
        sci.compareEnable = VK_TRUE;
        sci.compareOp     = kCompareTable[(uint32_t)desc->compare_op & 7u];
    }

    VkSampler vk_samp = VK_NULL_HANDLE;
    if (vkCreateSampler(c->device.device, &sci, NULL, &vk_samp) != VK_SUCCESS) {
        set_error(c, STATUS_ERROR, "vkCreateSampler failed");
        return MU_VK_NO_SAMPLER;
    }

    SamplerRecord rec;
    memset(&rec, 0, sizeof(rec));
    rec.vk         = vk_samp;
    rec.desc       = *desc;
    rec.debug_name = desc->debug_name;
    Sampler h = { mu_handle_pool_alloc(&c->registries.samplers, &rec) };
    return h;
}

void destroy_sampler(Ctx *c, Sampler s) {
    if (!c || s.h == MU_HANDLE_INVALID) return;
    SamplerRecord *rec = (SamplerRecord *)mu_handle_pool_get(&c->registries.samplers, s.h);
    if (!rec) return;
    MU_ASSERT(rec->bound_count == 0u);

    RetireRecord rr;
    memset(&rr, 0, sizeof(rr));
    rr.kind              = RETIRE_SAMPLER;
    rr.u.sampler.sampler = rec->vk;
    push_retire(c, &rr);
    mu_handle_pool_free(&c->registries.samplers, s.h);
}

bool sampler_bind(Ctx *c, Sampler s, uint32_t *out_slot) {
    MU_ASSERT(c && out_slot);
    SamplerRecord *rec = (SamplerRecord *)mu_handle_pool_get(&c->registries.samplers, s.h);
    if (!rec) return false;
    uint32_t slot = 0u;
    if (!mu_id_pool_create_id(&c->bindless.sampler_ids, &slot)) return false;
    c->bindless.sampler_mirror[slot].sampler     = rec->vk;
    c->bindless.sampler_mirror[slot].imageView   = VK_NULL_HANDLE;
    c->bindless.sampler_mirror[slot].imageLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    mark_dirty_bit(c->bindless.dirty_sampler_bits, &c->bindless.dirty_sampler_count, slot);
    ++rec->bound_count;
    *out_slot = slot;
    return true;
}

void sampler_unbind(Ctx *c, uint32_t slot) {
    MU_ASSERT(c);
    if (slot < c->bindless.sampler_capacity) {
        VkSampler vk = c->bindless.sampler_mirror[slot].sampler;
        if (vk != VK_NULL_HANDLE) {
            uint32_t n = mu_handle_pool_count(&c->registries.samplers);
            for (uint32_t i = 0u; i < n; ++i) {
                uint64_t h = mu_handle_pool_dense_handle(&c->registries.samplers, i);
                SamplerRecord *rec = (SamplerRecord *)mu_handle_pool_get(&c->registries.samplers, h);
                if (rec && rec->vk == vk && rec->bound_count > 0u) {
                    --rec->bound_count;
                    break;
                }
            }
        }
    }
    RetireRecord rr;
    memset(&rr, 0, sizeof(rr));
    rr.kind          = RETIRE_SLOT;
    rr.u.slot.slot   = slot;
    rr.u.slot.is_uav = 2u;
    push_retire(c, &rr);
}

/* ----------------------------------------------------------------------- */
/* Shaders & Pipelines                                                     */
/* ----------------------------------------------------------------------- */

static VkShaderModule create_shader_module(VkDevice dev, const void *code, uint64_t bytes) {
    if (!code || bytes == 0u) return VK_NULL_HANDLE;
    VkShaderModuleCreateInfo sm_ci;
    memset(&sm_ci, 0, sizeof(sm_ci));
    sm_ci.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    sm_ci.codeSize = (size_t)bytes;
    sm_ci.pCode    = (const uint32_t *)code;
    VkShaderModule mod = VK_NULL_HANDLE;
    if (vkCreateShaderModule(dev, &sm_ci, NULL, &mod) != VK_SUCCESS) return VK_NULL_HANDLE;
    return mod;
}

Shader create_shader(Ctx *c, const ShaderDesc *desc) {
    MU_ASSERT(c && desc);
    if (c->hot.frame_status != STATUS_OK) return MU_VK_NO_SHADER;

    VkDevice dev = c->device.device;
    ShaderRecord rec;
    memset(&rec, 0, sizeof(rec));
    rec.debug_name = desc->debug_name;

    if (desc->vs_spirv && desc->vs_size_bytes > 0u) {
        rec.vs = create_shader_module(dev, desc->vs_spirv, desc->vs_size_bytes);
        if (!rec.vs) { set_error(c, STATUS_ERROR, "VS shader module create failed"); return MU_VK_NO_SHADER; }
    }
    if (desc->fs_spirv && desc->fs_size_bytes > 0u) {
        rec.fs = create_shader_module(dev, desc->fs_spirv, desc->fs_size_bytes);
        if (!rec.fs) {
            if (rec.vs) vkDestroyShaderModule(dev, rec.vs, NULL);
            set_error(c, STATUS_ERROR, "FS shader module create failed");
            return MU_VK_NO_SHADER;
        }
    }
    if (desc->cs_spirv && desc->cs_size_bytes > 0u) {
        rec.cs = create_shader_module(dev, desc->cs_spirv, desc->cs_size_bytes);
        if (!rec.cs) {
            if (rec.vs) vkDestroyShaderModule(dev, rec.vs, NULL);
            if (rec.fs) vkDestroyShaderModule(dev, rec.fs, NULL);
            set_error(c, STATUS_ERROR, "CS shader module create failed");
            return MU_VK_NO_SHADER;
        }
    }
    if (!rec.vs && !rec.cs) {
        if (rec.fs) vkDestroyShaderModule(dev, rec.fs, NULL);
        set_error(c, STATUS_BAD_PARAM, "create_shader requires VS or CS SPIR-V");
        return MU_VK_NO_SHADER;
    }

    Shader h = { mu_handle_pool_alloc(&c->registries.shaders, &rec) };
    return h;
}

static char *dup_cstr(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s) + 1u;
    char *p = (char *)MU_MALLOC(n);
    if (p) memcpy(p, s, n);
    return p;
}

static bool file_mtime_ns(const char *path, uint64_t *out_ns) {
    *out_ns = 0u;
    if (!path || !path[0]) return false;
#if defined(_WIN32)
    struct _stat64 st;
    if (_stat64(path, &st) != 0) return false;
    *out_ns = (uint64_t)st.st_mtime * 1000000000ull;
    return true;
#else
    struct stat st;
    if (stat(path, &st) != 0) return false;
    *out_ns = (uint64_t)st.st_mtim.tv_sec * 1000000000ull + (uint64_t)st.st_mtim.tv_nsec;
    return true;
#endif
}

static void make_spv_cache_path(const char *slang_path, char *out, uint32_t out_cap) {
    char base[256];
    uint32_t blen = mu_files_basename(base, (uint32_t)sizeof(base), slang_path);
    if (blen > 6u && strcmp(base + blen - 6u, ".slang") == 0) {
        base[blen - 6u] = '\0';
    }
    snprintf(out, out_cap, "build/%s.spv", base);
}

static bool has_unsafe_shell_char(const char *s) {
    for (; *s; ++s) {
        unsigned char ch = (unsigned char)*s;
        if (ch == '"' || ch == '\'' || ch == '`' || ch == '$' || ch == '\\' ||
            ch == ';' || ch == '&' || ch == '|' || ch == '\n' || ch == '\r') {
            return true;
        }
    }
    return false;
}

static bool compile_slang_to_spv(const char *slang_path, const char *spv_path) {
    const char *slangc = getenv("SLANGC");
    if (!slangc || !slangc[0]) slangc = "slangc";
    if (has_unsafe_shell_char(slangc) || has_unsafe_shell_char(slang_path) || has_unsafe_shell_char(spv_path)) {
        fprintf(stderr, "[mu_vk] unsafe character in slang compile path: %s\n", slang_path);
        return false;
    }
    mu_files_mkdirs("build");
    char tmp_path[512];
    int tn = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", spv_path);
    if (tn < 0 || (size_t)tn >= sizeof(tmp_path)) return false;

    char cmd[1536];
    int cn = snprintf(cmd, sizeof(cmd),
                      "\"%s\" \"%s\" -target spirv -profile spirv_1_5 -o \"%s\"",
                      slangc, slang_path, tmp_path);
    if (cn < 0 || (size_t)cn >= sizeof(cmd)) return false;

    int rc = system(cmd);
    if (rc != 0) {
        remove(tmp_path);
        fprintf(stderr, "[mu_vk] slangc failed (%d): %s\n", rc, slang_path);
        return false;
    }
    if (rename(tmp_path, spv_path) != 0) {
        remove(tmp_path);
        fprintf(stderr, "[mu_vk] failed to replace %s\n", spv_path);
        return false;
    }
    return true;
}

static bool scan_spirv_entries(const void *data, uint64_t size_bytes,
                               char vs_out[64], char fs_out[64], char cs_out[64]) {
    vs_out[0] = '\0';
    fs_out[0] = '\0';
    cs_out[0] = '\0';
    if (!data || size_bytes < 20u || (size_bytes % 4u) != 0u) return false;
    const uint32_t *words = (const uint32_t *)data;
    uint64_t word_count_total = size_bytes / 4u;
    if (words[0] != 0x07230203u) return false; /* SPIR-V magic */

    for (uint64_t i = 5u; i < word_count_total; ) {
        uint32_t wc = words[i] >> 16u;
        uint32_t op = words[i] & 0xFFFFu;
        if (wc == 0u || i + wc > word_count_total) return false;
        if (op == 15u && wc >= 4u) { /* OpEntryPoint */
            uint32_t exec = words[i + 1u];
            const char *name = (const char *)&words[i + 3u];
            size_t max_bytes = (size_t)(wc - 3u) * 4u;
            size_t nlen = 0u;
            while (nlen < max_bytes && name[nlen] != '\0') ++nlen;
            if (nlen == max_bytes || nlen == 0u || nlen >= 64u) return false;
            char *dst = NULL;
            if (exec == 0u)      dst = vs_out; /* Vertex */
            else if (exec == 4u) dst = fs_out; /* Fragment */
            else if (exec == 5u) dst = cs_out; /* GLCompute */
            if (dst && dst[0] == '\0') {
                memcpy(dst, name, nlen + 1u);
            }
        }
        i += wc;
    }
    return (vs_out[0] != '\0' || cs_out[0] != '\0');
}

static void retire_shader_modules(Ctx *c, VkShaderModule vs, VkShaderModule fs, VkShaderModule cs) {
    VkShaderModule mods[3] = { vs, fs, cs };
    for (uint32_t i = 0u; i < 3u; ++i) {
        if (!mods[i]) continue;
        bool dup = false;
        for (uint32_t j = 0u; j < i; ++j) {
            if (mods[j] == mods[i]) { dup = true; break; }
        }
        if (dup) continue;
        RetireRecord rr;
        memset(&rr, 0, sizeof(rr));
        rr.kind            = RETIRE_SHADER;
        rr.u.shader.module = mods[i];
        push_retire(c, &rr);
    }
}

static bool load_slang_module(VkDevice dev, const char *spv_path,
                              VkShaderModule *out_mod,
                              char vs_out[64], char fs_out[64], char cs_out[64]) {
    *out_mod = VK_NULL_HANDLE;
    void *spv = NULL;
    uint64_t spv_bytes = 0u;
    if (!mu_files_read_all(spv_path, &spv, &spv_bytes)) return false;
    bool ok = scan_spirv_entries(spv, spv_bytes, vs_out, fs_out, cs_out);
    if (ok) {
        *out_mod = create_shader_module(dev, spv, spv_bytes);
        ok = (*out_mod != VK_NULL_HANDLE);
    }
    MU_FREE(spv);
    return ok;
}

Shader create_shader_slang(Ctx *c, const char *slang_path) {
    MU_ASSERT(c && slang_path);
    if (c->hot.frame_status != STATUS_OK || !slang_path[0]) return MU_VK_NO_SHADER;

    char spv_path[512];
    make_spv_cache_path(slang_path, spv_path, (uint32_t)sizeof(spv_path));

    uint64_t slang_mtime = 0u, spv_mtime = 0u;
    bool has_slang = file_mtime_ns(slang_path, &slang_mtime);
    bool has_spv   = file_mtime_ns(spv_path, &spv_mtime);

    if (has_slang && (!has_spv || spv_mtime < slang_mtime)) {
        if (!compile_slang_to_spv(slang_path, spv_path)) {
            set_error(c, STATUS_ERROR, "slangc compile failed");
            return MU_VK_NO_SHADER;
        }
        has_spv = true;
    }
    if (!has_spv) {
        set_error(c, STATUS_ERROR, "missing slang source and cached .spv");
        return MU_VK_NO_SHADER;
    }

    VkShaderModule mod = VK_NULL_HANDLE;
    ShaderRecord rec;
    memset(&rec, 0, sizeof(rec));
    if (!load_slang_module(c->device.device, spv_path, &mod,
                           rec.vs_entry, rec.fs_entry, rec.cs_entry)) {
        set_error(c, STATUS_ERROR, "failed to load compiled slang SPIR-V");
        return MU_VK_NO_SHADER;
    }

    if (rec.vs_entry[0]) rec.vs = mod;
    if (rec.fs_entry[0]) rec.fs = mod;
    if (rec.cs_entry[0]) rec.cs = mod;
    rec.slang_path     = dup_cstr(slang_path);
    rec.spv_path       = dup_cstr(spv_path);
    rec.slang_mtime_ns = slang_mtime;
    rec.debug_name     = rec.slang_path;
    if (!rec.slang_path || !rec.spv_path) {
        MU_FREE(rec.slang_path);
        MU_FREE(rec.spv_path);
        vkDestroyShaderModule(c->device.device, mod, NULL);
        set_error(c, STATUS_ERROR, "OOM storing shader paths");
        return MU_VK_NO_SHADER;
    }

    Shader h = { mu_handle_pool_alloc(&c->registries.shaders, &rec) };
    return h;
}

void destroy_shader(Ctx *c, Shader s) {
    if (!c || s.h == MU_HANDLE_INVALID) return;
    ShaderRecord *rec = (ShaderRecord *)mu_handle_pool_get(&c->registries.shaders, s.h);
    if (!rec) return;

    retire_shader_modules(c, rec->vs, rec->fs, rec->cs);
    MU_FREE(rec->slang_path);
    MU_FREE(rec->spv_path);
    mu_handle_pool_free(&c->registries.shaders, s.h);
}

static VkPipeline build_graphics_pipeline(Ctx *c, const PipelineDesc *desc,
                                          const ShaderRecord *srec, uint32_t *out_dyn_flags) {
    VkPipelineShaderStageCreateInfo stages[2];
    uint32_t stage_count = 0u;
    memset(stages, 0, sizeof(stages));
    stages[stage_count].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[stage_count].stage  = VK_SHADER_STAGE_VERTEX_BIT;
    stages[stage_count].module = srec->vs;
    stages[stage_count].pName  = srec->vs_entry[0] ? srec->vs_entry : "main";
    ++stage_count;
    if (srec->fs) {
        stages[stage_count].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[stage_count].stage  = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[stage_count].module = srec->fs;
        stages[stage_count].pName  = srec->fs_entry[0] ? srec->fs_entry : "main";
        ++stage_count;
    }

    /* Pulled vertices via BDA/SSBO only: empty vertex input state. */
    VkPipelineVertexInputStateCreateInfo vi;
    memset(&vi, 0, sizeof(vi));
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

    VkPipelineInputAssemblyStateCreateInfo ia;
    memset(&ia, 0, sizeof(ia));
    ia.sType    = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = kTopologyClassTable[(uint32_t)desc->topology_class < 3u ? (uint32_t)desc->topology_class : 0u];

    VkPipelineViewportStateCreateInfo vp;
    memset(&vp, 0, sizeof(vp));
    vp.sType         = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vp.viewportCount = 1u;
    vp.scissorCount  = 1u;

    VkPipelineRasterizationStateCreateInfo rs;
    memset(&rs, 0, sizeof(rs));
    rs.sType       = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode = kPolygonTable[(uint32_t)desc->polygon < 3u ? (uint32_t)desc->polygon : 0u];
    rs.cullMode    = VK_CULL_MODE_BACK_BIT;
    rs.frontFace   = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth   = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms;
    memset(&ms, 0, sizeof(ms));
    ms.sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = (VkSampleCountFlagBits)(desc->sample_count ? desc->sample_count : 1u);

    VkPipelineDepthStencilStateCreateInfo ds;
    memset(&ds, 0, sizeof(ds));
    ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;

    VkPipelineColorBlendAttachmentState blends[MU_VK_MAX_COLOR_ATTACHMENTS];
    VkFormat color_fmts[MU_VK_MAX_COLOR_ATTACHMENTS];
    for (uint32_t i = 0; i < desc->num_colors; ++i) {
        blends[i]     = unpack_blend(desc->blend[i], desc->color_write_disable_mask[i]);
        color_fmts[i] = (VkFormat)desc->color_formats[i];
    }

    VkPipelineColorBlendStateCreateInfo cb;
    memset(&cb, 0, sizeof(cb));
    cb.sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb.attachmentCount = desc->num_colors;
    cb.pAttachments    = blends;

    VkDynamicState dyn[24];
    uint32_t dyn_count = 0u;
    dyn[dyn_count++] = VK_DYNAMIC_STATE_VIEWPORT;
    dyn[dyn_count++] = VK_DYNAMIC_STATE_SCISSOR;
    dyn[dyn_count++] = VK_DYNAMIC_STATE_CULL_MODE;
    dyn[dyn_count++] = VK_DYNAMIC_STATE_FRONT_FACE;
    dyn[dyn_count++] = VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY;
    dyn[dyn_count++] = VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE;
    dyn[dyn_count++] = VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE;
    dyn[dyn_count++] = VK_DYNAMIC_STATE_DEPTH_COMPARE_OP;
    dyn[dyn_count++] = VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE;
    dyn[dyn_count++] = VK_DYNAMIC_STATE_DEPTH_BIAS;
    dyn[dyn_count++] = VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE;
    dyn[dyn_count++] = VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE;
    dyn[dyn_count++] = VK_DYNAMIC_STATE_STENCIL_OP;
    dyn[dyn_count++] = VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK;
    dyn[dyn_count++] = VK_DYNAMIC_STATE_STENCIL_WRITE_MASK;
    dyn[dyn_count++] = VK_DYNAMIC_STATE_STENCIL_REFERENCE;

    uint32_t dflags = 0u;
    const VkPhysicalDeviceExtendedDynamicState3FeaturesEXT *eds3 = &c->device.features.eds3;
    if (desc->dynamic_blend_enable && eds3->extendedDynamicState3ColorBlendEnable) {
        dyn[dyn_count++] = VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT;
        dflags |= DYN_BLEND_ENABLE;
    }
    if (desc->dynamic_blend_equation && eds3->extendedDynamicState3ColorBlendEquation) {
        dyn[dyn_count++] = VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT;
        dflags |= DYN_BLEND_EQUATION;
    }
    if (desc->dynamic_color_write_mask && eds3->extendedDynamicState3ColorWriteMask) {
        dyn[dyn_count++] = VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT;
        dflags |= DYN_COLOR_WRITE_MASK;
    }
    if (desc->dynamic_polygon && eds3->extendedDynamicState3PolygonMode) {
        dyn[dyn_count++] = VK_DYNAMIC_STATE_POLYGON_MODE_EXT;
        dflags |= DYN_POLYGON_MODE;
    }
    *out_dyn_flags = dflags;

    VkPipelineDynamicStateCreateInfo dyn_ci;
    memset(&dyn_ci, 0, sizeof(dyn_ci));
    dyn_ci.sType             = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dyn_ci.dynamicStateCount = dyn_count;
    dyn_ci.pDynamicStates    = dyn;

    VkPipelineRenderingCreateInfo rend_ci;
    memset(&rend_ci, 0, sizeof(rend_ci));
    rend_ci.sType                   = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    rend_ci.colorAttachmentCount    = desc->num_colors;
    rend_ci.pColorAttachmentFormats = color_fmts;
    rend_ci.depthAttachmentFormat   = (VkFormat)desc->depth_format;
    rend_ci.stencilAttachmentFormat = desc->stencil ? (VkFormat)desc->depth_format : VK_FORMAT_UNDEFINED;

    VkGraphicsPipelineCreateInfo gp_ci;
    memset(&gp_ci, 0, sizeof(gp_ci));
    gp_ci.sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    gp_ci.pNext               = &rend_ci;
    gp_ci.stageCount          = stage_count;
    gp_ci.pStages             = stages;
    gp_ci.pVertexInputState   = &vi;
    gp_ci.pInputAssemblyState = &ia;
    gp_ci.pViewportState      = &vp;
    gp_ci.pRasterizationState = &rs;
    gp_ci.pMultisampleState   = &ms;
    gp_ci.pDepthStencilState  = &ds;
    gp_ci.pColorBlendState    = &cb;
    gp_ci.pDynamicState       = &dyn_ci;
    gp_ci.layout              = c->bindless.root_layout;

    VkPipeline vk_pipe = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(c->device.device, c->device.pipeline_cache, 1u, &gp_ci, NULL, &vk_pipe) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    return vk_pipe;
}

Pipeline create_pipeline(Ctx *c, const PipelineDesc *desc) {
    MU_ASSERT(c && desc);
    if (c->hot.frame_status != STATUS_OK || desc->shader.h == MU_HANDLE_INVALID) {
        return MU_VK_NO_PIPELINE;
    }
    ShaderRecord *srec = (ShaderRecord *)mu_handle_pool_get(&c->registries.shaders, desc->shader.h);
    if (!srec || !srec->vs) return MU_VK_NO_PIPELINE;

    uint32_t dflags = 0u;
    VkPipeline vk_pipe = build_graphics_pipeline(c, desc, srec, &dflags);
    if (!vk_pipe) {
        set_error(c, STATUS_ERROR, "vkCreateGraphicsPipelines failed");
        return MU_VK_NO_PIPELINE;
    }

    PipelineRecord rec;
    memset(&rec, 0, sizeof(rec));
    rec.vk         = vk_pipe;
    rec.desc       = *desc;
    rec.dyn_flags  = dflags;
    rec.compute    = false;
    rec.debug_name = desc->debug_name;
    Pipeline h = { mu_handle_pool_alloc(&c->registries.pipelines, &rec) };
    return h;
}

Pipeline create_compute_pipeline(Ctx *c, Shader shader, const char *debug_name) {
    MU_ASSERT(c);
    if (c->hot.frame_status != STATUS_OK || shader.h == MU_HANDLE_INVALID) {
        return MU_VK_NO_PIPELINE;
    }
    ShaderRecord *srec = (ShaderRecord *)mu_handle_pool_get(&c->registries.shaders, shader.h);
    if (!srec || !srec->cs) return MU_VK_NO_PIPELINE;

    VkComputePipelineCreateInfo cp_ci;
    memset(&cp_ci, 0, sizeof(cp_ci));
    cp_ci.sType        = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cp_ci.stage.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cp_ci.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
    cp_ci.stage.module = srec->cs;
    cp_ci.stage.pName  = srec->cs_entry[0] ? srec->cs_entry : "main";
    cp_ci.layout       = c->bindless.root_layout;

    VkPipeline vk_pipe = VK_NULL_HANDLE;
    if (vkCreateComputePipelines(c->device.device, c->device.pipeline_cache, 1u, &cp_ci, NULL, &vk_pipe) != VK_SUCCESS) {
        set_error(c, STATUS_ERROR, "vkCreateComputePipelines failed");
        return MU_VK_NO_PIPELINE;
    }

    PipelineRecord rec;
    memset(&rec, 0, sizeof(rec));
    rec.vk          = vk_pipe;
    rec.desc.shader = shader;
    rec.compute     = true;
    rec.debug_name  = debug_name;
    Pipeline h = { mu_handle_pool_alloc(&c->registries.pipelines, &rec) };
    return h;
}

GpuStatus pipeline_reload(Ctx *c, Pipeline p, Shader new_shader) {
    MU_ASSERT(c);
    PipelineRecord *prec = (PipelineRecord *)mu_handle_pool_get(&c->registries.pipelines, p.h);
    ShaderRecord *srec   = (ShaderRecord *)mu_handle_pool_get(&c->registries.shaders, new_shader.h);
    if (!prec || !srec) return STATUS_BAD_PARAM;

    VkPipeline new_vk = VK_NULL_HANDLE;
    uint32_t dflags = prec->dyn_flags;
    if (prec->compute) {
        if (!srec->cs) return STATUS_BAD_PARAM;
        VkComputePipelineCreateInfo cp_ci;
        memset(&cp_ci, 0, sizeof(cp_ci));
        cp_ci.sType        = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        cp_ci.stage.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cp_ci.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
        cp_ci.stage.module = srec->cs;
        cp_ci.stage.pName  = srec->cs_entry[0] ? srec->cs_entry : "main";
        cp_ci.layout       = c->bindless.root_layout;
        if (vkCreateComputePipelines(c->device.device, c->device.pipeline_cache, 1u, &cp_ci, NULL, &new_vk) != VK_SUCCESS) {
            return STATUS_ERROR;
        }
    } else {
        if (!srec->vs) return STATUS_BAD_PARAM;
        new_vk = build_graphics_pipeline(c, &prec->desc, srec, &dflags);
        if (!new_vk) return STATUS_ERROR;
    }

    RetireRecord rr;
    memset(&rr, 0, sizeof(rr));
    rr.kind                = RETIRE_PIPELINE;
    rr.u.pipeline.pipeline = prec->vk;
    push_retire(c, &rr);

    prec->vk          = new_vk;
    prec->desc.shader = new_shader;
    prec->dyn_flags   = dflags;
    return STATUS_OK;
}

void destroy_pipeline(Ctx *c, Pipeline p) {
    if (!c || p.h == MU_HANDLE_INVALID) return;
    PipelineRecord *rec = (PipelineRecord *)mu_handle_pool_get(&c->registries.pipelines, p.h);
    if (!rec) return;

    RetireRecord rr;
    memset(&rr, 0, sizeof(rr));
    rr.kind                = RETIRE_PIPELINE;
    rr.u.pipeline.pipeline = rec->vk;
    push_retire(c, &rr);
    mu_handle_pool_free(&c->registries.pipelines, p.h);
}

bool pipeline_matches_pass(const Ctx *c, Pipeline p, const PassDesc *pass) {
    MU_ASSERT(c && pass);
    const PipelineRecord *prec = (const PipelineRecord *)mu_handle_pool_get_const(&c->registries.pipelines, p.h);
    if (!prec || prec->compute || prec->desc.num_colors != pass->num_colors) return false;
    for (uint32_t i = 0; i < pass->num_colors; ++i) {
        const ImageViewRecord *vr = (const ImageViewRecord *)mu_handle_pool_get_const(&c->registries.image_views, pass->colors[i].view.h);
        if (!vr || vr->format != prec->desc.color_formats[i]) return false;
    }
    if (pass->depth.view.h != MU_HANDLE_INVALID) {
        const ImageViewRecord *dr = (const ImageViewRecord *)mu_handle_pool_get_const(&c->registries.image_views, pass->depth.view.h);
        if (!dr || dr->format != prec->desc.depth_format) return false;
    } else if (prec->desc.depth_format != FORMAT_UNDEFINED) {
        return false;
    }
    return true;
}

/* ----------------------------------------------------------------------- */
/* Frame lifecycle                                                         */
/* ----------------------------------------------------------------------- */

static void flush_prologue_uploads(Ctx *c, FrameState *f) {
    if (c->uploads.count == 0u) return;

    if (!f->cmd.has_uploads) {
        VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL,
                                        VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
        vkResetCommandBuffer(f->prologue_cmdbuf, 0u);
        vkBeginCommandBuffer(f->prologue_cmdbuf, &bi);
        f->cmd.has_uploads = true;
    }
    for (uint32_t i = 0; i < c->uploads.count; ++i) {
        UploadRecord *u = &c->uploads.records[i];
        if (!u->valid) continue;
        ImageRecord *rec = (ImageRecord *)mu_handle_pool_get(&c->registries.images, u->img.h);
        if (rec) {
            record_image_upload_vk(f->prologue_cmdbuf, c->rings.staging, rec, u->mip_level, u->array_layer,
                                   u->offset, u->extent, u->row_pitch_bytes, u->staging_offset, u->final_layout);
        }
        u->valid = false;
    }
    c->uploads.count = 0u;
}

static bool capture_ensure_buffers(Ctx *c, MuVkCapture *cap, uint32_t w, uint32_t h, Format fmt) {
    bool supported = (fmt == FORMAT_R8G8B8A8_UNORM || fmt == FORMAT_R8G8B8A8_SRGB ||
                      fmt == FORMAT_B8G8R8A8_UNORM || fmt == FORMAT_B8G8R8A8_SRGB);
    if (!supported) {
        set_error(c, STATUS_UNSUPPORTED, "frame capture: unsupported swapchain format (%d)", (int)fmt);
        return false;
    }
    if (cap->alloc_w == w && cap->alloc_h == h && cap->bufs[0]) {
        cap->width  = w;
        cap->height = h;
        cap->format = fmt;
        return true;
    }
    for (uint32_t i = 0; i < MU_VK_FRAMES_IN_FLIGHT; ++i) {
        if (cap->bufs[i]) {
            RetireRecord rr;
            memset(&rr, 0, sizeof(rr));
            rr.kind            = RETIRE_BUFFER;
            rr.u.buffer.buffer = cap->bufs[i];
            rr.u.buffer.alloc  = cap->allocs[i];
            push_retire(c, &rr);
            cap->bufs[i]   = VK_NULL_HANDLE;
            cap->allocs[i] = NULL;
            cap->mapped[i] = NULL;
        }
    }
    cap->pending = false;
    cap->alloc_w = cap->alloc_h = 0u;
    VkBufferCreateInfo bci;
    memset(&bci, 0, sizeof(bci));
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size  = (VkDeviceSize)w * (VkDeviceSize)h * 4u;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    for (uint32_t i = 0; i < MU_VK_FRAMES_IN_FLIGHT; ++i) {
        VkBuffer vk_buf = VK_NULL_HANDLE;
        void *alloc = NULL;
        void *mapped = NULL;
        VkResult vr = mu_vk_vma_create_buffer(c->device.vma, &bci,
                                              MU_VMA_HOST_ACCESS_RANDOM | MU_VMA_MAPPED,
                                              &vk_buf, &alloc, &mapped);
        if (vr != VK_SUCCESS) {
            for (uint32_t k = 0; k < i; ++k) {
                mu_vk_vma_destroy_buffer(c->device.vma, cap->bufs[k], cap->allocs[k]);
                cap->bufs[k] = VK_NULL_HANDLE;
                cap->allocs[k] = NULL;
                cap->mapped[k] = NULL;
            }
            set_error(c, STATUS_ERROR, "frame capture buffer create failed (%d)", (int)vr);
            return false;
        }
        cap->bufs[i] = vk_buf;
        cap->allocs[i] = alloc;
        cap->mapped[i] = (uint8_t *)mapped;
    }
    cap->alloc_w = w;
    cap->alloc_h = h;
    cap->width   = w;
    cap->height  = h;
    cap->format  = fmt;
    return true;
}

Cmd *frame_begin(Ctx *c, ImageView *out_view) {
    MU_ASSERT(c);
    if (out_view) *out_view = MU_VK_NO_IMAGE_VIEW;
    if (c->hot.device_lost || c->hot.frame_status != STATUS_OK) return NULL;

    /* Pre-grow delete queue if previous peak exceeded 75% capacity. */
    if (c->deletes.previous_peak * 4u > c->deletes.queue.capacity * 3u) {
        mu_deferred_free_reserve(&c->deletes.queue, c->deletes.queue.capacity * 2u);
        grow_retire_records(c, c->deletes.record_capacity * 2u);
    }

    uint32_t slot = c->hot.frame_number % MU_VK_FRAMES_IN_FLIGHT;
    FrameState *f = &c->frames[slot];

    if (f->has_previous_submission) {
#if MU_VK_PROFILE
        double w0 = prof_now_ms();
#endif
        VkSemaphoreWaitInfo wi = {
            VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, NULL, 0u, 1u,
            &c->device.timeline_semaphore, &f->timeline_value
        };
        VkResult wr = vkWaitSemaphores(c->device.device, &wi, kWaitTimeoutNs);
        if (wr == VK_ERROR_DEVICE_LOST) {
            c->hot.device_lost = true;
            set_error(c, STATUS_DEVICE_LOST, "vkWaitSemaphores device lost");
            return NULL;
        }
#if MU_VK_PROFILE
        if (c->prof) {
            struct MuVkProf *pf = c->prof;
            double w_ms = prof_now_ms() - w0;
            pf->last_wait_ms = w_ms;
            mu_stats_push(&pf->wait_stats, w_ms);

            /* Non-blocking GPU timestamp readback for the completed slot. */
            if (pf->timestamps_supported && pf->q_count[slot] > 0u) {
                uint64_t res[MU_VK_PROF_MAX_GPU_SPANS * 2u * 2u];
                VkResult qr = vkGetQueryPoolResults(
                    c->device.device, pf->qpools[slot], 0u, pf->q_count[slot],
                    sizeof(res), res, sizeof(uint64_t) * 2u,
                    VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
                if (qr == VK_SUCCESS) {
                    pf->last_span_count = pf->span_count[slot];
                    pf->last_gpu_valid = false;
                    pf->last_gpu_frame_ms = 0.0;
                    for (uint32_t s = 0; s < pf->span_count[slot]; ++s) {
                        uint32_t qb = pf->span_qbegin[slot][s];
                        uint32_t qe = pf->span_qend[slot][s];
                        uint64_t t0 = res[qb * 2u], av0 = res[qb * 2u + 1u];
                        uint64_t t1 = res[qe * 2u], av1 = res[qe * 2u + 1u];
                        memcpy(pf->last_spans[s].name, pf->span_names[slot][s], MU_VK_PROF_SPAN_NAME_LEN);
                        if (av0 && av1 && t1 >= t0) {
                            double ms = (double)(t1 - t0) * (double)pf->timestamp_period_ns * 1e-6;
                            pf->last_spans[s].dur_ms      = ms;
                            pf->last_spans[s].start_ticks = t0;
                            pf->last_spans[s].end_ticks   = t1;
                            if (s == pf->frame_span_id[slot]) {
                                pf->last_gpu_frame_ms = ms;
                                pf->last_gpu_valid    = true;
                            }
                        } else {
                            pf->last_spans[s].dur_ms      = 0.0;
                            pf->last_spans[s].start_ticks = 0u;
                            pf->last_spans[s].end_ticks   = 0u;
                        }
                    }
                }
            }
        }
#endif
        /* Reclaim rings once this frame slot completes. */
        c->rings.uniform_tail = f->uniform_tail;
        c->rings.vertex_tail  = f->vertex_tail;
        c->rings.staging_tail = f->staging_tail;
    }
    reap_completed(c);
#ifndef NDEBUG
    {
        uint64_t now_ns = mu_time_now();
        if (c->runtime.shader_hot_last_poll_ns == 0u) {
            c->runtime.shader_hot_last_poll_ns = now_ns;
        } else if (now_ns - c->runtime.shader_hot_last_poll_ns >= 200000000ull) {
            c->runtime.shader_hot_last_poll_ns = now_ns;
            uint32_t scount = mu_handle_pool_count(&c->registries.shaders);
            uint32_t pcount = mu_handle_pool_count(&c->registries.pipelines);
            for (uint32_t si = 0u; si < scount; ++si) {
                Shader sh = { mu_handle_pool_dense_handle(&c->registries.shaders, si) };
                ShaderRecord *srec = (ShaderRecord *)mu_handle_pool_get(&c->registries.shaders, sh.h);
                if (!srec || !srec->slang_path || !srec->spv_path) continue;
                uint64_t mtime = 0u;
                if (!file_mtime_ns(srec->slang_path, &mtime) || mtime == srec->slang_mtime_ns) continue;
                srec->slang_mtime_ns = mtime;

                if (!compile_slang_to_spv(srec->slang_path, srec->spv_path)) continue;

                ShaderRecord tmp_srec;
                memset(&tmp_srec, 0, sizeof(tmp_srec));
                VkShaderModule new_mod = VK_NULL_HANDLE;
                if (!load_slang_module(c->device.device, srec->spv_path, &new_mod,
                                       tmp_srec.vs_entry, tmp_srec.fs_entry, tmp_srec.cs_entry)) {
                    fprintf(stderr, "[mu_vk] reload failed loading %s\n", srec->spv_path);
                    continue;
                }
                if (tmp_srec.vs_entry[0]) tmp_srec.vs = new_mod;
                if (tmp_srec.fs_entry[0]) tmp_srec.fs = new_mod;
                if (tmp_srec.cs_entry[0]) tmp_srec.cs = new_mod;

                typedef struct PendingPipe {
                    PipelineRecord *prec;
                    VkPipeline      new_vk;
                    uint32_t        dflags;
                } PendingPipe;
                PendingPipe *pending = pcount ? (PendingPipe *)MU_MALLOC((size_t)pcount * sizeof(PendingPipe)) : NULL;
                uint32_t match_count = 0u;
                bool ok = (pcount == 0u || pending != NULL);

                for (uint32_t pi = 0u; ok && pi < pcount; ++pi) {
                    Pipeline ph = { mu_handle_pool_dense_handle(&c->registries.pipelines, pi) };
                    PipelineRecord *prec = (PipelineRecord *)mu_handle_pool_get(&c->registries.pipelines, ph.h);
                    if (!prec || prec->desc.shader.h != sh.h) continue;
                    VkPipeline new_vk = VK_NULL_HANDLE;
                    uint32_t dflags = prec->dyn_flags;
                    if (prec->compute) {
                        if (!tmp_srec.cs) { ok = false; break; }
                        VkComputePipelineCreateInfo cp_ci;
                        memset(&cp_ci, 0, sizeof(cp_ci));
                        cp_ci.sType        = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
                        cp_ci.stage.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
                        cp_ci.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
                        cp_ci.stage.module = tmp_srec.cs;
                        cp_ci.stage.pName  = tmp_srec.cs_entry[0] ? tmp_srec.cs_entry : "main";
                        cp_ci.layout       = c->bindless.root_layout;
                        if (vkCreateComputePipelines(c->device.device, c->device.pipeline_cache, 1u, &cp_ci, NULL, &new_vk) != VK_SUCCESS) {
                            ok = false; break;
                        }
                    } else {
                        if (!tmp_srec.vs) { ok = false; break; }
                        new_vk = build_graphics_pipeline(c, &prec->desc, &tmp_srec, &dflags);
                        if (!new_vk) { ok = false; break; }
                    }
                    pending[match_count].prec   = prec;
                    pending[match_count].new_vk = new_vk;
                    pending[match_count].dflags = dflags;
                    ++match_count;
                }

                if (ok) {
                    for (uint32_t k = 0u; k < match_count; ++k) {
                        RetireRecord rr;
                        memset(&rr, 0, sizeof(rr));
                        rr.kind                = RETIRE_PIPELINE;
                        rr.u.pipeline.pipeline = pending[k].prec->vk;
                        push_retire(c, &rr);
                        pending[k].prec->vk        = pending[k].new_vk;
                        pending[k].prec->dyn_flags = pending[k].dflags;
                    }
                    retire_shader_modules(c, srec->vs, srec->fs, srec->cs);
                    srec->vs = tmp_srec.vs;
                    srec->fs = tmp_srec.fs;
                    srec->cs = tmp_srec.cs;
                    memcpy(srec->vs_entry, tmp_srec.vs_entry, sizeof(srec->vs_entry));
                    memcpy(srec->fs_entry, tmp_srec.fs_entry, sizeof(srec->fs_entry));
                    memcpy(srec->cs_entry, tmp_srec.cs_entry, sizeof(srec->cs_entry));
                    fprintf(stderr, "[mu_vk] reloaded %s (%u pipeline(s))\n", srec->slang_path, match_count);
                } else {
                    for (uint32_t k = 0u; k < match_count; ++k) {
                        vkDestroyPipeline(c->device.device, pending[k].new_vk, NULL);
                    }
                    vkDestroyShaderModule(c->device.device, new_mod, NULL);
                    fprintf(stderr, "[mu_vk] reload pipeline rebuild failed for %s\n", srec->slang_path);
                }
                MU_FREE(pending);
            }
        }
    }
#endif
#if MU_VK_PROFILE
    if (c->prof) {
        struct MuVkProf *pf = c->prof;
        pf->frame_start_ms = prof_now_ms();
        pf->last_cnt = pf->cur_cnt;
        pf->last_cnt.deferred_reaped  = pf->last_reaped;
        pf->last_cnt.deferred_pending = c->deletes.queue.count;
        pf->last_reaped = 0u;
        memset(&pf->cur_cnt, 0, sizeof(pf->cur_cnt));

        uint64_t u_used = (c->rings.uniform_head >= c->rings.uniform_tail)
                          ? (c->rings.uniform_head - c->rings.uniform_tail) : 0u;
        uint64_t v_used = (c->rings.vertex_head >= c->rings.vertex_tail)
                          ? (c->rings.vertex_head - c->rings.vertex_tail) : 0u;
        uint64_t s_used = (c->rings.staging_head >= c->rings.staging_tail)
                          ? (c->rings.staging_head - c->rings.staging_tail) : 0u;
        pf->ubo_last     = u_used;
        pf->vbo_last     = v_used;
        pf->staging_last = s_used;
        if (u_used > pf->ubo_peak)     pf->ubo_peak     = u_used;
        if (v_used > pf->vbo_peak)     pf->vbo_peak     = v_used;
        if (s_used > pf->staging_peak) pf->staging_peak = s_used;
    }
#endif

    f->acquired_image = UINT32_MAX;
    if (out_view && c->swapchain.cold.swapchain) {
        if (c->swapchain.cold.needs_recreate || c->swapchain.cold.suspended) {
            GpuStatus rs = build_swapchain(c, c->swapchain.cold.width, c->swapchain.cold.height,
                                           c->swapchain.cold.format, c->swapchain.cold.present_mode);
            if (rs == STATUS_NOT_READY) return NULL;
            if (rs != STATUS_OK) return NULL;
        }
        for (uint32_t attempt = 0; attempt < kMaxAcquireRetries; ++attempt) {
            uint32_t img_idx = 0u;
            VkResult ar = vkAcquireNextImageKHR(c->device.device, c->swapchain.cold.swapchain,
                                                kWaitTimeoutNs, f->image_available,
                                                VK_NULL_HANDLE, &img_idx);
            if (ar == VK_SUCCESS || ar == VK_SUBOPTIMAL_KHR) {
                if (ar == VK_SUBOPTIMAL_KHR) c->swapchain.cold.needs_recreate = true;
                f->acquired_image = img_idx;
                *out_view = c->swapchain.hot.view_handles[img_idx];
                break;
            }
            if (ar == VK_ERROR_OUT_OF_DATE_KHR) {
                GpuStatus rs = build_swapchain(c, c->swapchain.cold.width, c->swapchain.cold.height,
                                               c->swapchain.cold.format, c->swapchain.cold.present_mode);
                if (rs == STATUS_NOT_READY) return NULL;
                if (rs != STATUS_OK) return NULL;
                continue;
            }
            if (ar == VK_ERROR_DEVICE_LOST) c->hot.device_lost = true;
            set_error(c, ar == VK_ERROR_DEVICE_LOST ? STATUS_DEVICE_LOST : STATUS_ERROR,
                      "vkAcquireNextImageKHR failed (%d)", (int)ar);
            return NULL;
        }
        if (f->acquired_image == UINT32_MAX) return NULL;
    }

    c->hot.frame_slot   = slot;
    c->hot.frame_active = true;
    c->hot.active_cmd   = &f->cmd;
    f->timeline_value   = ++c->device.timeline_counter;
    f->uniform_tail     = c->rings.uniform_head;
    f->vertex_tail      = c->rings.vertex_head;
    f->staging_tail     = c->rings.staging_head;
    f->submitted        = false;
    f->presented        = false;
    f->capture          = false;
    if (out_view && f->acquired_image != UINT32_MAX && c->capture && c->capture->requested) {
        f->capture = true;
        c->capture->requested = false;
    }

    f->cmd.bound_pipeline   = VK_NULL_HANDLE;
    f->cmd.bound_layout     = c->bindless.root_layout;
    f->cmd.bound_dyn_flags  = 0u;
    f->cmd.bound_num_colors = 0u;
    f->cmd.pass_active      = false;
    f->cmd.has_uploads      = false;
    seed_draw_state(&f->cmd.state);

    flush_prologue_uploads(c, f);
    bindless_flush(c);

    vkResetCommandBuffer(f->cmdbuf, 0u);
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL,
                                    VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    vkBeginCommandBuffer(f->cmdbuf, &bi);

    /* Bind global bindless set 0 once for both graphics and compute. */
    vkCmdBindDescriptorSets(f->cmdbuf, VK_PIPELINE_BIND_POINT_GRAPHICS,
                            c->bindless.root_layout, MU_VK_SET_BINDLESS, 1u, &c->bindless.set, 0u, NULL);
    vkCmdBindDescriptorSets(f->cmdbuf, VK_PIPELINE_BIND_POINT_COMPUTE,
                            c->bindless.root_layout, MU_VK_SET_BINDLESS, 1u, &c->bindless.set, 0u, NULL);
#if MU_VK_PROFILE
    if (c->prof) {
        c->prof->q_count[slot]       = 0u;
        c->prof->span_count[slot]    = 0u;
        c->prof->frame_span_id[slot] = UINT32_MAX;
        if (c->prof->timestamps_supported) {
            vkCmdResetQueryPool(f->cmdbuf, c->prof->qpools[slot], 0u, MU_VK_PROF_MAX_GPU_SPANS * 2u);
            c->prof->frame_span_id[slot] = prof_gpu_begin(&f->cmd, "frame");
        }
        c->prof->cur_cnt.set_binds += 2u;
    }
#endif
    return &f->cmd;
}

GpuStatus frame_end(Ctx *c) {
    MU_ASSERT(c && c->hot.frame_active);
    FrameState *f = &c->frames[c->hot.frame_slot];

#if MU_VK_PROFILE
    if (c->prof && c->prof->timestamps_supported) {
        prof_gpu_end(&f->cmd, c->prof->frame_span_id[c->hot.frame_slot]);
    }
    double sub0 = c->prof ? prof_now_ms() : 0.0;
#endif
    bool capture_this = false;
    if (f->capture && f->acquired_image != UINT32_MAX && c->capture) {
        MuVkCapture *cap = c->capture;
        uint32_t cw = c->swapchain.cold.width;
        uint32_t ch = c->swapchain.cold.height;
        Format cfmt = c->swapchain.cold.format;
        if (cw && ch && capture_ensure_buffers(c, cap, cw, ch, cfmt)) {
            VkImage sc_img = c->swapchain.hot.images[f->acquired_image];
            uint32_t slot = c->hot.frame_slot;
            record_image_barrier_vk(f->cmdbuf, sc_img, VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u,
                                    VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                    VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                                    VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                                    VK_ACCESS_2_TRANSFER_READ_BIT,
                                    VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                                    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            VkBufferImageCopy region;
            memset(&region, 0, sizeof(region));
            region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            region.imageSubresource.layerCount = 1u;
            region.imageExtent = (VkExtent3D){ cw, ch, 1u };
            vkCmdCopyImageToBuffer(f->cmdbuf, sc_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                   cap->bufs[slot], 1u, &region);
            record_image_barrier_vk(f->cmdbuf, sc_img, VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u,
                                    VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                                    VK_ACCESS_2_TRANSFER_READ_BIT,
                                    VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, 0u,
                                    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                    VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
            capture_this = true;
        }
    }
    if (f->cmd.has_uploads) vkEndCommandBuffer(f->prologue_cmdbuf);
    vkEndCommandBuffer(f->cmdbuf);

    VkCommandBufferSubmitInfo cbs[2];
    uint32_t cb_count = 0u;
    if (f->cmd.has_uploads) {
        cbs[cb_count++] = (VkCommandBufferSubmitInfo){ VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, NULL, f->prologue_cmdbuf, 0u };
    }
    cbs[cb_count++] = (VkCommandBufferSubmitInfo){ VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, NULL, f->cmdbuf, 0u };

    VkSemaphoreSubmitInfo wait_si;
    uint32_t wait_count = 0u;
    if (f->acquired_image != UINT32_MAX) {
        wait_si = (VkSemaphoreSubmitInfo){ VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, NULL, f->image_available, 0u,
                    VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, 0u };
        wait_count = 1u;
    }

    VkSemaphoreSubmitInfo sigs[2];
    uint32_t sig_count = 0u;
    if (f->acquired_image != UINT32_MAX) {
        sigs[sig_count++] = (VkSemaphoreSubmitInfo){ VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, NULL,
                              c->swapchain.hot.render_finished[f->acquired_image], 0u,
                              VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT, 0u };
    }
    sigs[sig_count++] = (VkSemaphoreSubmitInfo){ VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, NULL,
                          c->device.timeline_semaphore, f->timeline_value,
                          VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0u };

    VkSubmitInfo2 si;
    memset(&si, 0, sizeof(si));
    si.sType                    = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    si.waitSemaphoreInfoCount   = wait_count;
    si.pWaitSemaphoreInfos      = wait_count ? &wait_si : NULL;
    si.commandBufferInfoCount   = cb_count;
    si.pCommandBufferInfos      = cbs;
    si.signalSemaphoreInfoCount = sig_count;
    si.pSignalSemaphoreInfos    = sigs;

    VkResult sr = vkQueueSubmit2(c->device.graphics_queue, 1u, &si, VK_NULL_HANDLE);
    f->has_previous_submission = true;
    f->submitted               = (sr == VK_SUCCESS);

    if (capture_this && sr == VK_SUCCESS && c->capture) {
        MuVkCapture *cap = c->capture;
        cap->pending  = true;
        cap->slot     = c->hot.frame_slot;
        cap->timeline = f->timeline_value;
        cap->width    = c->swapchain.cold.width;
        cap->height   = c->swapchain.cold.height;
        cap->format   = c->swapchain.cold.format;
    }

    GpuStatus status = STATUS_OK;
    if (sr != VK_SUCCESS) {
        if (sr == VK_ERROR_DEVICE_LOST) c->hot.device_lost = true;
        status = set_error(c, sr == VK_ERROR_DEVICE_LOST ? STATUS_DEVICE_LOST : STATUS_ERROR,
                           "vkQueueSubmit2 failed (%d)", (int)sr);
    } else if (f->acquired_image != UINT32_MAX) {
        VkSemaphore rf = c->swapchain.hot.render_finished[f->acquired_image];
        VkPresentInfoKHR pi;
        memset(&pi, 0, sizeof(pi));
        pi.sType              = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
        pi.waitSemaphoreCount = 1u;
        pi.pWaitSemaphores    = &rf;
        pi.swapchainCount     = 1u;
        pi.pSwapchains        = &c->swapchain.cold.swapchain;
        pi.pImageIndices      = &f->acquired_image;

        VkSwapchainPresentFenceInfoEXT pfi;
        if (c->swapchain.cold.has_present_fences && c->swapchain.hot.present_fences[f->acquired_image]) {
            VkFence pf = c->swapchain.hot.present_fences[f->acquired_image];
            vkWaitForFences(c->device.device, 1u, &pf, VK_TRUE, kWaitTimeoutNs);
            vkResetFences(c->device.device, 1u, &pf);
            memset(&pfi, 0, sizeof(pfi));
            pfi.sType          = VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_EXT;
            pfi.swapchainCount = 1u;
            pfi.pFences        = &pf;
            pi.pNext           = &pfi;
        }

        VkResult pr = vkQueuePresentKHR(c->device.present_queue, &pi);
        if (pr == VK_ERROR_OUT_OF_DATE_KHR || pr == VK_SUBOPTIMAL_KHR) {
            c->swapchain.cold.needs_recreate = true;
        } else if (pr == VK_ERROR_DEVICE_LOST) {
            c->hot.device_lost = true;
            status = set_error(c, STATUS_DEVICE_LOST, "vkQueuePresentKHR device lost");
        } else if (pr != VK_SUCCESS) {
            status = set_error(c, STATUS_ERROR, "vkQueuePresentKHR failed (%d)", (int)pr);
        }
        f->presented = true;
    }

    reap_completed(c);
#if MU_VK_PROFILE
    if (c->prof) {
        double now = prof_now_ms();
        double s_ms = now - sub0;
        double f_ms = now - c->prof->frame_start_ms;
        c->prof->last_submit_ms = s_ms;
        c->prof->last_frame_ms  = f_ms;
        mu_stats_push(&c->prof->submit_stats, s_ms);
        mu_stats_push(&c->prof->frame_stats,  f_ms);
    }
#endif
    c->hot.frame_active = false;
    c->hot.active_cmd   = NULL;
    ++c->hot.frame_number;
    return status;
}

GpuStatus frame_abort(Ctx *c) {
    MU_ASSERT(c && c->hot.frame_active);
    FrameState *f = &c->frames[c->hot.frame_slot];
    if (c->hot.device_lost) {
        c->hot.frame_active = false;
        c->hot.active_cmd   = NULL;
        return STATUS_DEVICE_LOST;
    }

    f->capture = false;
    vkResetCommandBuffer(f->cmdbuf, 0u);
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL,
                                    VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    if (f->acquired_image != UINT32_MAX) {
        vkBeginCommandBuffer(f->cmdbuf, &bi);
        record_image_barrier_vk(f->cmdbuf, c->swapchain.hot.images[f->acquired_image],
                                VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u,
                                VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, 0u,
                                VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, 0u,
                                VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
        vkEndCommandBuffer(f->cmdbuf);
    } else {
        vkBeginCommandBuffer(f->cmdbuf, &bi);
        vkEndCommandBuffer(f->cmdbuf);
    }
    return frame_end(c);
}

GpuStatus frame_capture_request(Ctx *c) {
    if (!c) return STATUS_BAD_PARAM;
    if (c->hot.frame_status != STATUS_OK) return c->hot.frame_status;
    if (c->hot.device_lost) return STATUS_DEVICE_LOST;
    if (!c->capture) {
        c->capture = (MuVkCapture *)calloc(1u, sizeof(MuVkCapture));
        if (!c->capture) {
            set_error(c, STATUS_ERROR, "frame capture state alloc failed");
            return STATUS_ERROR;
        }
    }
    c->capture->requested = true;
    return STATUS_OK;
}

bool frame_capture_pending(const Ctx *c) {
    return c && c->capture && c->capture->pending;
}

GpuStatus frame_capture_read(Ctx *c, FramePixels *out) {
    if (!c || !out) return STATUS_BAD_PARAM;
    MuVkCapture *cap = c->capture;
    if (!cap || !cap->pending) return STATUS_BAD_STATE;

    VkSemaphoreWaitInfo wi;
    memset(&wi, 0, sizeof(wi));
    wi.sType          = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
    wi.semaphoreCount = 1u;
    wi.pSemaphores    = &c->device.timeline_semaphore;
    wi.pValues        = &cap->timeline;
    VkResult wr = vkWaitSemaphores(c->device.device, &wi, kWaitTimeoutNs);
    if (wr == VK_ERROR_DEVICE_LOST) {
        c->hot.device_lost = true;
        set_error(c, STATUS_DEVICE_LOST, "frame capture wait device lost");
        return STATUS_DEVICE_LOST;
    }
    if (wr == VK_TIMEOUT) return STATUS_TIMEOUT;
    if (wr != VK_SUCCESS) return STATUS_ERROR;

    mu_vk_vma_invalidate_allocation(c->device.vma, cap->allocs[cap->slot]);
    out->data            = cap->mapped[cap->slot];
    out->width           = cap->width;
    out->height          = cap->height;
    out->row_pitch_bytes = cap->width * 4u;
    out->format          = cap->format;
    out->timeline        = cap->timeline;
    cap->pending = false;
    return STATUS_OK;
}

/* ----------------------------------------------------------------------- */
/* Barriers, Passes, Dynamic State & Transfers                             */
/* ----------------------------------------------------------------------- */

void cmd_barrier(Cmd *c, const BarrierDesc *desc) {
    MU_ASSERT(c && c->ctx && desc);
    VkMemoryBarrier2 mem_b[kMaxBarrierBatch];
    VkBufferMemoryBarrier2 buf_b[kMaxBarrierBatch];
    VkImageMemoryBarrier2 img_b[kMaxBarrierBatch];

    uint32_t mc = MU_MIN(desc->num_memory_barriers, kMaxBarrierBatch);
    uint32_t bc = MU_MIN(desc->num_buffer_barriers, kMaxBarrierBatch);
    uint32_t ic = MU_MIN(desc->num_image_barriers,  kMaxBarrierBatch);

    for (uint32_t i = 0; i < mc; ++i) {
        const MemoryBarrier *s = &desc->memory[i];
        mem_b[i] = (VkMemoryBarrier2){ VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, NULL,
                     to_vk_stage(s->src_stage), to_vk_access(s->src_access),
                     to_vk_stage(s->dst_stage), to_vk_access(s->dst_access) };
    }
    for (uint32_t i = 0; i < bc; ++i) {
        const BufferBarrier *s = &desc->buffers[i];
        const BufferRecord *br = (const BufferRecord *)mu_handle_pool_get_const(&c->ctx->registries.buffers, s->buf.h);
        MU_ASSERT(br != NULL);
        buf_b[i] = (VkBufferMemoryBarrier2){ VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2, NULL,
                     to_vk_stage(s->src_stage), to_vk_access(s->src_access),
                     to_vk_stage(s->dst_stage), to_vk_access(s->dst_access),
                     VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
                     br->vk, s->offset_bytes,
                     s->size_bytes ? s->size_bytes : (br->size_bytes - s->offset_bytes) };
    }
    for (uint32_t i = 0; i < ic; ++i) {
        const ImageBarrier *s = &desc->images[i];
        ImageRecord *ir = (ImageRecord *)mu_handle_pool_get(&c->ctx->registries.images, s->img.h);
        MU_ASSERT(ir != NULL);
        uint32_t mip_cnt   = s->mip_count ? s->mip_count : (ir->mip_levels - s->base_mip);
        uint32_t layer_cnt = s->layer_count ? s->layer_count : (ir->array_layers - s->base_layer);
        ImageLayout old_l  = img_get_layout(ir, s->base_mip, s->base_layer);

        VkImageMemoryBarrier2 *d = &img_b[i];
        memset(d, 0, sizeof(*d));
        d->sType                           = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
        d->srcStageMask                    = to_vk_stage(s->src_stage);
        d->srcAccessMask                   = to_vk_access(s->src_access);
        d->dstStageMask                    = to_vk_stage(s->dst_stage);
        d->dstAccessMask                   = to_vk_access(s->dst_access);
        d->oldLayout                       = (VkImageLayout)old_l;
        d->newLayout                       = (VkImageLayout)s->new_layout;
        d->srcQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
        d->dstQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
        d->image                           = ir->vk;
        d->subresourceRange.aspectMask     = infer_aspect(ir->format, (uint32_t)s->aspect);
        d->subresourceRange.baseMipLevel   = s->base_mip;
        d->subresourceRange.levelCount     = mip_cnt;
        d->subresourceRange.baseArrayLayer = s->base_layer;
        d->subresourceRange.layerCount     = layer_cnt;
        img_set_layout(ir, s->base_mip, mip_cnt, s->base_layer, layer_cnt, s->new_layout);
    }

    VkDependencyInfo dep;
    memset(&dep, 0, sizeof(dep));
    dep.sType                    = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dep.memoryBarrierCount       = mc;
    dep.pMemoryBarriers          = mc ? mem_b : NULL;
    dep.bufferMemoryBarrierCount = bc;
    dep.pBufferMemoryBarriers    = bc ? buf_b : NULL;
    dep.imageMemoryBarrierCount  = ic;
    dep.pImageMemoryBarriers     = ic ? img_b : NULL;
    vkCmdPipelineBarrier2(c->vk, &dep);
#if MU_VK_PROFILE
    if (c->ctx->prof) ++c->ctx->prof->cur_cnt.barriers;
#endif
}

static void apply_core_dynamic_state(Cmd *c, const DrawState *s) {
    vkCmdSetPrimitiveTopology(c->vk, kTopologyTable[(uint32_t)s->topology < 5u ? (uint32_t)s->topology : 0u]);
    vkCmdSetCullMode(c->vk, kCullTable[(uint32_t)s->cull & 3u]);
    vkCmdSetFrontFace(c->vk, kFrontFaceTable[(uint32_t)s->front_face & 1u]);
    vkCmdSetDepthTestEnable(c->vk, s->depth_compare != COMPARE_ALWAYS ? VK_TRUE : VK_FALSE);
    vkCmdSetDepthWriteEnable(c->vk, s->depth_write_off ? VK_FALSE : VK_TRUE);
    vkCmdSetDepthCompareOp(c->vk, kCompareTable[(uint32_t)s->depth_compare & 7u]);
    vkCmdSetDepthBiasEnable(c->vk, s->depth_bias_enable ? VK_TRUE : VK_FALSE);
    vkCmdSetDepthBias(c->vk, s->depth_constant_bias, 0.0f, s->depth_slope_bias);
    vkCmdSetRasterizerDiscardEnable(c->vk, s->rasterizer_discard ? VK_TRUE : VK_FALSE);
    vkCmdSetStencilTestEnable(c->vk, s->stencil_enable ? VK_TRUE : VK_FALSE);

    const StencilFace *sf = &s->stencil_front;
    const StencilFace *sb = &s->stencil_back;
    vkCmdSetStencilOp(c->vk, VK_STENCIL_FACE_FRONT_BIT, kStencilOpTable[sf->fail & 7u],
                      kStencilOpTable[sf->pass & 7u], kStencilOpTable[sf->depth_fail & 7u],
                      kCompareTable[sf->compare & 7u]);
    vkCmdSetStencilCompareMask(c->vk, VK_STENCIL_FACE_FRONT_BIT, sf->compare_mask);
    vkCmdSetStencilWriteMask(c->vk, VK_STENCIL_FACE_FRONT_BIT, sf->write_mask);
    vkCmdSetStencilReference(c->vk, VK_STENCIL_FACE_FRONT_BIT, sf->reference);

    vkCmdSetStencilOp(c->vk, VK_STENCIL_FACE_BACK_BIT, kStencilOpTable[sb->fail & 7u],
                      kStencilOpTable[sb->pass & 7u], kStencilOpTable[sb->depth_fail & 7u],
                      kCompareTable[sb->compare & 7u]);
    vkCmdSetStencilCompareMask(c->vk, VK_STENCIL_FACE_BACK_BIT, sb->compare_mask);
    vkCmdSetStencilWriteMask(c->vk, VK_STENCIL_FACE_BACK_BIT, sb->write_mask);
    vkCmdSetStencilReference(c->vk, VK_STENCIL_FACE_BACK_BIT, sb->reference);
}

void cmd_set_state(Cmd *c, const DrawState *state) {
    MU_ASSERT(c && c->ctx && state);
    c->state = *state;
    apply_core_dynamic_state(c, state);

    uint32_t dflags = c->bound_dyn_flags;
    if (dflags == 0u) return;

    uint32_t n = c->bound_num_colors ? c->bound_num_colors : 1u;
    if ((dflags & DYN_POLYGON_MODE) && vkCmdSetPolygonModeEXT) {
        vkCmdSetPolygonModeEXT(c->vk, kPolygonTable[(uint32_t)state->polygon < 3u ? (uint32_t)state->polygon : 0u]);
    }
    if ((dflags & DYN_BLEND_ENABLE) && vkCmdSetColorBlendEnableEXT) {
        VkBool32 en[MU_VK_MAX_COLOR_ATTACHMENTS];
        for (uint32_t i = 0; i < n; ++i) {
            en[i] = unpack_blend(state->blend[i], state->color_write_disable_mask[i]).blendEnable;
        }
        vkCmdSetColorBlendEnableEXT(c->vk, 0u, n, en);
    }
    if ((dflags & DYN_BLEND_EQUATION) && vkCmdSetColorBlendEquationEXT) {
        VkColorBlendEquationEXT eq[MU_VK_MAX_COLOR_ATTACHMENTS];
        for (uint32_t i = 0; i < n; ++i) {
            VkPipelineColorBlendAttachmentState st = unpack_blend(state->blend[i], state->color_write_disable_mask[i]);
            eq[i].srcColorBlendFactor = st.srcColorBlendFactor;
            eq[i].dstColorBlendFactor = st.dstColorBlendFactor;
            eq[i].colorBlendOp        = st.colorBlendOp;
            eq[i].srcAlphaBlendFactor = st.srcAlphaBlendFactor;
            eq[i].dstAlphaBlendFactor = st.dstAlphaBlendFactor;
            eq[i].alphaBlendOp        = st.alphaBlendOp;
        }
        vkCmdSetColorBlendEquationEXT(c->vk, 0u, n, eq);
    }
    if ((dflags & DYN_COLOR_WRITE_MASK) && vkCmdSetColorWriteMaskEXT) {
        VkColorComponentFlags masks[MU_VK_MAX_COLOR_ATTACHMENTS];
        for (uint32_t i = 0; i < n; ++i) {
            masks[i] = (VkColorComponentFlags)((~state->color_write_disable_mask[i]) & 0xFu);
        }
        vkCmdSetColorWriteMaskEXT(c->vk, 0u, n, masks);
    }
}

/* Store last pass attachments on the single-threaded Cmd owner? No, keep pass_end
 * transitions tracked via a small static-sized array private to this TU. */
static struct {
    Image       img[MU_VK_MAX_COLOR_ATTACHMENTS + 1u];
    uint32_t    mip[MU_VK_MAX_COLOR_ATTACHMENTS + 1u];
    uint32_t    layer[MU_VK_MAX_COLOR_ATTACHMENTS + 1u];
    ImageLayout final_layout[MU_VK_MAX_COLOR_ATTACHMENTS + 1u];
    uint32_t    count;
} g_active_pass_transitions;

void pass_begin(Cmd *c, const PassDesc *desc) {
    MU_ASSERT(c && c->ctx && desc && !c->pass_active);
#if MU_VK_PROFILE
    if (c->ctx->prof) ++c->ctx->prof->cur_cnt.pass_begins;
#endif
    VkRenderingAttachmentInfo color_atts[MU_VK_MAX_COLOR_ATTACHMENTS];
    uint32_t w = desc->render_extent[0];
    uint32_t h = desc->render_extent[1];
    g_active_pass_transitions.count = 0u;

    for (uint32_t i = 0; i < desc->num_colors; ++i) {
        const AttachmentDesc *ad = &desc->colors[i];
        ImageViewRecord *vr = (ImageViewRecord *)mu_handle_pool_get(&c->ctx->registries.image_views, ad->view.h);
        MU_ASSERT(vr != NULL);
        ImageRecord *ir = (ImageRecord *)mu_handle_pool_get(&c->ctx->registries.images, vr->owner.h);
        MU_ASSERT(ir != NULL);
        if (i == 0u && (w == 0u || h == 0u)) { w = vr->width; h = vr->height; }

        ImageLayout old_l = img_get_layout(ir, vr->base_mip, vr->base_layer);
        if (old_l != LAYOUT_COLOR_ATTACHMENT_OPTIMAL) {
            record_image_barrier_vk(c->vk, ir->vk, VK_IMAGE_ASPECT_COLOR_BIT,
                                    vr->base_mip, 1u, vr->base_layer, 1u,
                                    VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, 0u,
                                    VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                    VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT,
                                    (VkImageLayout)old_l, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
            img_set_layout(ir, vr->base_mip, 1u, vr->base_layer, 1u, LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        }

        ImageLayout fl = ad->final_layout;
        if (fl == LAYOUT_UNDEFINED && ir->is_swapchain) fl = LAYOUT_PRESENT_SRC_KHR;
        if (fl != LAYOUT_UNDEFINED && fl != LAYOUT_COLOR_ATTACHMENT_OPTIMAL) {
            uint32_t k = g_active_pass_transitions.count++;
            g_active_pass_transitions.img[k]          = vr->owner;
            g_active_pass_transitions.mip[k]          = vr->base_mip;
            g_active_pass_transitions.layer[k]        = vr->base_layer;
            g_active_pass_transitions.final_layout[k] = fl;
        }

        VkRenderingAttachmentInfo *ra = &color_atts[i];
        memset(ra, 0, sizeof(*ra));
        ra->sType       = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        ra->imageView   = vr->vk;
        ra->imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        ra->loadOp      = kLoadOpTable[(uint32_t)ad->load < 3u ? (uint32_t)ad->load : 0u];
        ra->storeOp     = kStoreOpTable[(uint32_t)ad->store < 2u ? (uint32_t)ad->store : 0u];
        memcpy(ra->clearValue.color.float32, ad->clear, sizeof(ad->clear));
        if (ad->resolve_view.h != MU_HANDLE_INVALID) {
            const ImageViewRecord *rvr = (const ImageViewRecord *)mu_handle_pool_get_const(&c->ctx->registries.image_views, ad->resolve_view.h);
            if (rvr) {
                ra->resolveImageView   = rvr->vk;
                ra->resolveImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                ra->resolveMode        = kResolveTable[(uint32_t)ad->resolve_mode < 4u && ad->resolve_mode != RESOLVE_NONE
                                                          ? (uint32_t)ad->resolve_mode : (uint32_t)RESOLVE_AVERAGE];
            }
        }
    }

    VkRenderingAttachmentInfo depth_att, stencil_att;
    bool has_depth = false, has_stencil = false;
    if (desc->depth.view.h != MU_HANDLE_INVALID) {
        const DepthAttachmentDesc *dd = &desc->depth;
        ImageViewRecord *dvr = (ImageViewRecord *)mu_handle_pool_get(&c->ctx->registries.image_views, dd->view.h);
        MU_ASSERT(dvr != NULL);
        ImageRecord *dir = (ImageRecord *)mu_handle_pool_get(&c->ctx->registries.images, dvr->owner.h);
        MU_ASSERT(dir != NULL);
        if (w == 0u || h == 0u) { w = dvr->width; h = dvr->height; }

        has_stencil = has_stencil_format(dvr->format);
        ImageLayout target_l = has_stencil ? LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        ImageLayout old_l = img_get_layout(dir, dvr->base_mip, dvr->base_layer);
        if (old_l != target_l) {
            record_image_barrier_vk(c->vk, dir->vk, (VkImageAspectFlags)dvr->aspect,
                                    dvr->base_mip, 1u, dvr->base_layer, 1u,
                                    VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT, 0u,
                                    VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                                    VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                                    (VkImageLayout)old_l, (VkImageLayout)target_l);
            img_set_layout(dir, dvr->base_mip, 1u, dvr->base_layer, 1u, target_l);
        }
        if (dd->final_layout != LAYOUT_UNDEFINED && dd->final_layout != target_l) {
            uint32_t k = g_active_pass_transitions.count++;
            g_active_pass_transitions.img[k]          = dvr->owner;
            g_active_pass_transitions.mip[k]          = dvr->base_mip;
            g_active_pass_transitions.layer[k]        = dvr->base_layer;
            g_active_pass_transitions.final_layout[k] = dd->final_layout;
        }

        memset(&depth_att, 0, sizeof(depth_att));
        depth_att.sType                         = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        depth_att.imageView                     = dvr->vk;
        depth_att.imageLayout                   = (VkImageLayout)target_l;
        depth_att.loadOp                        = kLoadOpTable[(uint32_t)dd->load < 3u ? (uint32_t)dd->load : 0u];
        depth_att.storeOp                       = kStoreOpTable[(uint32_t)dd->store < 2u ? (uint32_t)dd->store : 0u];
        depth_att.clearValue.depthStencil.depth = dd->depth_clear;
        has_depth = true;

        if (has_stencil) {
            memset(&stencil_att, 0, sizeof(stencil_att));
            stencil_att.sType                           = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
            stencil_att.imageView                       = dvr->vk;
            stencil_att.imageLayout                     = (VkImageLayout)target_l;
            stencil_att.loadOp                          = kLoadOpTable[(uint32_t)dd->stencil_load < 3u ? (uint32_t)dd->stencil_load : 0u];
            stencil_att.storeOp                         = kStoreOpTable[(uint32_t)dd->stencil_store < 2u ? (uint32_t)dd->stencil_store : 0u];
            stencil_att.clearValue.depthStencil.stencil = dd->stencil_clear;
        }
    }

    VkRenderingInfo ri;
    memset(&ri, 0, sizeof(ri));
    ri.sType                = VK_STRUCTURE_TYPE_RENDERING_INFO;
    ri.renderArea.offset    = (VkOffset2D){ desc->render_offset[0], desc->render_offset[1] };
    ri.renderArea.extent    = (VkExtent2D){ w, h };
    ri.layerCount           = 1u;
    ri.colorAttachmentCount = desc->num_colors;
    ri.pColorAttachments    = desc->num_colors ? color_atts : NULL;
    ri.pDepthAttachment     = has_depth ? &depth_att : NULL;
    ri.pStencilAttachment   = has_stencil ? &stencil_att : NULL;

    vkCmdBeginRendering(c->vk, &ri);
    c->pass_active = true;

    /* Auto full-area viewport with negative-Y flip + scissor. */
    cmd_set_viewport(c, (float)desc->render_offset[0],
                     (float)(desc->render_offset[1] + (int32_t)h),
                     (float)w, -(float)h, 0.0f, 1.0f);
    cmd_set_scissor(c, desc->render_offset[0], desc->render_offset[1], w, h);
    apply_core_dynamic_state(c, &c->state);
}

void pass_end(Cmd *c) {
    MU_ASSERT(c && c->ctx && c->pass_active);
    vkCmdEndRendering(c->vk);
    c->pass_active = false;

    for (uint32_t i = 0; i < g_active_pass_transitions.count; ++i) {
        ImageRecord *ir = (ImageRecord *)mu_handle_pool_get(&c->ctx->registries.images,
                                                            g_active_pass_transitions.img[i].h);
        if (!ir) continue;
        uint32_t mip   = g_active_pass_transitions.mip[i];
        uint32_t layer = g_active_pass_transitions.layer[i];
        ImageLayout old_l = img_get_layout(ir, mip, layer);
        ImageLayout new_l = g_active_pass_transitions.final_layout[i];
        VkPipelineStageFlags2 dst_stage = (new_l == LAYOUT_PRESENT_SRC_KHR)
                                              ? VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT
                                              : VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        VkAccessFlags2 dst_access = (new_l == LAYOUT_PRESENT_SRC_KHR)
                                        ? 0u
                                        : VK_ACCESS_2_SHADER_READ_BIT;
        record_image_barrier_vk(c->vk, ir->vk, infer_aspect(ir->format, 0u), mip, 1u, layer, 1u,
                                VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT |
                                    VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                                VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT |
                                    VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                                dst_stage, dst_access,
                                (VkImageLayout)old_l, (VkImageLayout)new_l);
        img_set_layout(ir, mip, 1u, layer, 1u, new_l);
    }
    g_active_pass_transitions.count = 0u;
}

void cmd_bind_frame_uniform(Cmd *c, Slice ubo) {
    MU_ASSERT(c && c->ctx);
    uint32_t dyn_off = (uint32_t)ubo.offset_bytes;
    vkCmdBindDescriptorSets(c->vk, VK_PIPELINE_BIND_POINT_GRAPHICS, c->ctx->bindless.root_layout,
                            MU_VK_SET_FRAME_UBO, 1u, &c->ctx->bindless.ubo_set, 1u, &dyn_off);
    vkCmdBindDescriptorSets(c->vk, VK_PIPELINE_BIND_POINT_COMPUTE, c->ctx->bindless.root_layout,
                            MU_VK_SET_FRAME_UBO, 1u, &c->ctx->bindless.ubo_set, 1u, &dyn_off);
#if MU_VK_PROFILE
    if (c->ctx->prof) c->ctx->prof->cur_cnt.set_binds += 2u;
#endif
}

void cmd_copy_buffer(Cmd *c, Buffer src, uint64_t src_offset_bytes,
                     Buffer dst, uint64_t dst_offset_bytes, uint64_t size_bytes) {
    MU_ASSERT(c && c->ctx && !c->pass_active);
    const BufferRecord *sr = (const BufferRecord *)mu_handle_pool_get_const(&c->ctx->registries.buffers, src.h);
    const BufferRecord *dr = (const BufferRecord *)mu_handle_pool_get_const(&c->ctx->registries.buffers, dst.h);
    MU_ASSERT(sr && dr);
    VkBufferCopy region = { src_offset_bytes, dst_offset_bytes, size_bytes };
    vkCmdCopyBuffer(c->vk, sr->vk, dr->vk, 1u, &region);
}

void cmd_copy_image(Cmd *c, Image src, const ImageRegion *sr_in,
                    Image dst, const ImageRegion *dr_in) {
    MU_ASSERT(c && c->ctx && sr_in && dr_in && !c->pass_active);
    const ImageRecord *si = (const ImageRecord *)mu_handle_pool_get_const(&c->ctx->registries.images, src.h);
    const ImageRecord *di = (const ImageRecord *)mu_handle_pool_get_const(&c->ctx->registries.images, dst.h);
    MU_ASSERT(si && di);
    uint32_t w = sr_in->extent[0] ? sr_in->extent[0] : (mip_dim(si->width, sr_in->mip_level) - sr_in->offset[0]);
    uint32_t h = sr_in->extent[1] ? sr_in->extent[1] : (mip_dim(si->height, sr_in->mip_level) - sr_in->offset[1]);
    uint32_t d = sr_in->extent[2] ? sr_in->extent[2] : (mip_dim(si->depth, sr_in->mip_level) - sr_in->offset[2]);

    VkImageCopy region;
    memset(&region, 0, sizeof(region));
    region.srcSubresource = (VkImageSubresourceLayers){ infer_aspect(si->format, (uint32_t)sr_in->aspect), sr_in->mip_level, sr_in->base_layer, sr_in->layer_count ? sr_in->layer_count : 1u };
    region.srcOffset      = (VkOffset3D){ (int32_t)sr_in->offset[0], (int32_t)sr_in->offset[1], (int32_t)sr_in->offset[2] };
    region.dstSubresource = (VkImageSubresourceLayers){ infer_aspect(di->format, (uint32_t)dr_in->aspect), dr_in->mip_level, dr_in->base_layer, dr_in->layer_count ? dr_in->layer_count : 1u };
    region.dstOffset      = (VkOffset3D){ (int32_t)dr_in->offset[0], (int32_t)dr_in->offset[1], (int32_t)dr_in->offset[2] };
    region.extent         = (VkExtent3D){ w, h, d };
    vkCmdCopyImage(c->vk, si->vk, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   di->vk, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &region);
}

void cmd_blit_image(Cmd *c, Image src, const ImageBlitRegion *sr_in,
                    Image dst, const ImageBlitRegion *dr_in, bool linear_filter) {
    MU_ASSERT(c && c->ctx && sr_in && dr_in && !c->pass_active);
    const ImageRecord *si = (const ImageRecord *)mu_handle_pool_get_const(&c->ctx->registries.images, src.h);
    const ImageRecord *di = (const ImageRecord *)mu_handle_pool_get_const(&c->ctx->registries.images, dst.h);
    MU_ASSERT(si && di);

    VkImageBlit region;
    memset(&region, 0, sizeof(region));
    region.srcSubresource = (VkImageSubresourceLayers){ infer_aspect(si->format, (uint32_t)sr_in->aspect), sr_in->mip_level, sr_in->base_layer, sr_in->layer_count ? sr_in->layer_count : 1u };
    region.srcOffsets[0]  = (VkOffset3D){ sr_in->offset_min[0], sr_in->offset_min[1], sr_in->offset_min[2] };
    bool s_zero = (sr_in->offset_max[0] == 0 && sr_in->offset_max[1] == 0 && sr_in->offset_max[2] == 0);
    region.srcOffsets[1]  = s_zero ? (VkOffset3D){ (int32_t)mip_dim(si->width, sr_in->mip_level),
                                                 (int32_t)mip_dim(si->height, sr_in->mip_level),
                                                 (int32_t)mip_dim(si->depth, sr_in->mip_level) }
                                   : (VkOffset3D){ sr_in->offset_max[0], sr_in->offset_max[1], sr_in->offset_max[2] };

    region.dstSubresource = (VkImageSubresourceLayers){ infer_aspect(di->format, (uint32_t)dr_in->aspect), dr_in->mip_level, dr_in->base_layer, dr_in->layer_count ? dr_in->layer_count : 1u };
    region.dstOffsets[0]  = (VkOffset3D){ dr_in->offset_min[0], dr_in->offset_min[1], dr_in->offset_min[2] };
    bool d_zero = (dr_in->offset_max[0] == 0 && dr_in->offset_max[1] == 0 && dr_in->offset_max[2] == 0);
    region.dstOffsets[1]  = d_zero ? (VkOffset3D){ (int32_t)mip_dim(di->width, dr_in->mip_level),
                                                 (int32_t)mip_dim(di->height, dr_in->mip_level),
                                                 (int32_t)mip_dim(di->depth, dr_in->mip_level) }
                                   : (VkOffset3D){ dr_in->offset_max[0], dr_in->offset_max[1], dr_in->offset_max[2] };

    vkCmdBlitImage(c->vk, si->vk, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   di->vk, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &region,
                   linear_filter ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
}

void cmd_fill_buffer(Cmd *c, Buffer dst, uint64_t dst_offset_bytes, uint64_t size_bytes, uint32_t value) {
    MU_ASSERT(c && c->ctx && !c->pass_active);
    const BufferRecord *dr = (const BufferRecord *)mu_handle_pool_get_const(&c->ctx->registries.buffers, dst.h);
    MU_ASSERT(dr != NULL);
    vkCmdFillBuffer(c->vk, dr->vk, dst_offset_bytes, size_bytes, value);
}

void cmd_clear_color_image(Cmd *c, Image img, const float rgba[4],
                           uint32_t base_mip, uint32_t mip_count,
                           uint32_t base_layer, uint32_t layer_count) {
    MU_ASSERT(c && c->ctx && rgba && !c->pass_active);
    const ImageRecord *ir = (const ImageRecord *)mu_handle_pool_get_const(&c->ctx->registries.images, img.h);
    MU_ASSERT(ir != NULL);
    VkClearColorValue cv;
    memcpy(cv.float32, rgba, sizeof(cv.float32));
    VkImageSubresourceRange range = {
        VK_IMAGE_ASPECT_COLOR_BIT, base_mip,
        mip_count ? mip_count : (ir->mip_levels - base_mip),
        base_layer, layer_count ? layer_count : (ir->array_layers - base_layer)
    };
    vkCmdClearColorImage(c->vk, ir->vk, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cv, 1u, &range);
}

/* ----------------------------------------------------------------------- */
/* GPU Timestamp Query Pools                                               */
/* ----------------------------------------------------------------------- */

QueryPool create_query_pool(Ctx *c, uint32_t count, const char *debug_name) {
    MU_ASSERT(c);
    if (c->hot.frame_status != STATUS_OK || count == 0u) return MU_VK_NO_QUERY_POOL;

    VkQueryPoolCreateInfo qci;
    memset(&qci, 0, sizeof(qci));
    qci.sType      = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    qci.queryType  = VK_QUERY_TYPE_TIMESTAMP;
    qci.queryCount = count;

    VkQueryPool vk_qp = VK_NULL_HANDLE;
    if (vkCreateQueryPool(c->device.device, &qci, NULL, &vk_qp) != VK_SUCCESS) {
        set_error(c, STATUS_ERROR, "vkCreateQueryPool failed");
        return MU_VK_NO_QUERY_POOL;
    }

    QueryPoolRecord rec = { vk_qp, count, debug_name };
    QueryPool h = { mu_handle_pool_alloc(&c->registries.query_pools, &rec) };
    return h;
}

void destroy_query_pool(Ctx *c, QueryPool q) {
    if (!c || q.h == MU_HANDLE_INVALID) return;
    QueryPoolRecord *rec = (QueryPoolRecord *)mu_handle_pool_get(&c->registries.query_pools, q.h);
    if (!rec) return;

    RetireRecord rr;
    memset(&rr, 0, sizeof(rr));
    rr.kind              = RETIRE_QUERY_POOL;
    rr.u.query_pool.pool = rec->vk;
    push_retire(c, &rr);
    mu_handle_pool_free(&c->registries.query_pools, q.h);
}

void cmd_reset_queries(Cmd *c, QueryPool q, uint32_t first, uint32_t count) {
    MU_ASSERT(c && c->ctx && !c->pass_active);
    const QueryPoolRecord *rec = (const QueryPoolRecord *)mu_handle_pool_get_const(&c->ctx->registries.query_pools, q.h);
    MU_ASSERT(rec != NULL);
    vkCmdResetQueryPool(c->vk, rec->vk, first, count);
}

void cmd_write_timestamp(Cmd *c, QueryPool q, uint32_t index, Stage stage) {
    MU_ASSERT(c && c->ctx);
    const QueryPoolRecord *rec = (const QueryPoolRecord *)mu_handle_pool_get_const(&c->ctx->registries.query_pools, q.h);
    MU_ASSERT(rec != NULL);
    vkCmdWriteTimestamp2(c->vk, to_vk_stage((uint32_t)stage), rec->vk, index);
}

GpuStatus query_pool_read(Ctx *c, QueryPool q, uint32_t first, uint32_t count,
                          uint64_t *out_ticks, bool wait) {
    MU_ASSERT(c && out_ticks);
    const QueryPoolRecord *rec = (const QueryPoolRecord *)mu_handle_pool_get_const(&c->registries.query_pools, q.h);
    if (!rec) return STATUS_BAD_PARAM;
    VkQueryResultFlags flags = VK_QUERY_RESULT_64_BIT | (wait ? (VkQueryResultFlags)VK_QUERY_RESULT_WAIT_BIT : 0u);
    VkResult vr = vkGetQueryPoolResults(c->device.device, rec->vk, first, count,
                                        (size_t)count * sizeof(uint64_t), out_ticks,
                                        sizeof(uint64_t), flags);
    if (vr == VK_SUCCESS) return STATUS_OK;
    if (vr == VK_NOT_READY) return STATUS_NOT_READY;
    return STATUS_ERROR;
}

/* ----------------------------------------------------------------------- */
/* Optional profiler & memory budget tracker (MU_VK_PROFILE)               */
/* ----------------------------------------------------------------------- */

#if MU_VK_PROFILE

void mu_vk_prof__cnt_pipe(Ctx *c, bool skipped) {
    if (!c || !c->prof) return;
    if (skipped) ++c->prof->cur_cnt.pipe_skips;
    else         ++c->prof->cur_cnt.pipe_binds;
}

void mu_vk_prof__cnt_push(Ctx *c, uint32_t bytes) {
    if (c && c->prof) c->prof->cur_cnt.push_bytes += bytes;
}

void mu_vk_prof__cnt_draw(Ctx *c, uint32_t verts, uint32_t inst, bool indexed) {
    if (!c || !c->prof) return;
    ++c->prof->cur_cnt.draws;
    if (indexed) ++c->prof->cur_cnt.indexed_draws;
    c->prof->cur_cnt.tris += (verts / 3u) * (inst ? inst : 1u);
}

void mu_vk_prof__cnt_indirect(Ctx *c, uint32_t draw_count) {
    if (!c || !c->prof) return;
    ++c->prof->cur_cnt.draws;
    c->prof->cur_cnt.indirect_draws += draw_count;
}

void mu_vk_prof__cnt_dispatch(Ctx *c) {
    if (c && c->prof) ++c->prof->cur_cnt.dispatches;
}

uint32_t prof_gpu_begin(Cmd *cmd, const char *name) {
    if (!cmd || !cmd->ctx || !cmd->ctx->prof || !cmd->ctx->hot.frame_active) return UINT32_MAX;
    struct MuVkProf *pf = cmd->ctx->prof;
    if (!pf->timestamps_supported) return UINT32_MAX;
    uint32_t slot = cmd->ctx->hot.frame_slot;
    if (pf->span_count[slot] >= MU_VK_PROF_MAX_GPU_SPANS ||
        pf->q_count[slot] + 2u > MU_VK_PROF_MAX_GPU_SPANS * 2u) {
        return UINT32_MAX;
    }
    uint32_t sid = pf->span_count[slot]++;
    uint32_t qb  = pf->q_count[slot]++;
    uint32_t qe  = pf->q_count[slot]++;
    pf->span_qbegin[slot][sid] = qb;
    pf->span_qend[slot][sid]   = qe;
    const char *src = name ? name : "span";
    size_t len = strlen(src);
    if (len >= MU_VK_PROF_SPAN_NAME_LEN) len = MU_VK_PROF_SPAN_NAME_LEN - 1u;
    memcpy(pf->span_names[slot][sid], src, len);
    pf->span_names[slot][sid][len] = '\0';
    vkCmdWriteTimestamp2(cmd->vk, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, pf->qpools[slot], qb);
    return sid;
}

void prof_gpu_end(Cmd *cmd, uint32_t span_id) {
    if (!cmd || !cmd->ctx || !cmd->ctx->prof || span_id == UINT32_MAX) return;
    struct MuVkProf *pf = cmd->ctx->prof;
    uint32_t slot = cmd->ctx->hot.frame_slot;
    if (!pf->timestamps_supported || span_id >= pf->span_count[slot]) return;
    vkCmdWriteTimestamp2(cmd->vk, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT,
                         pf->qpools[slot], pf->span_qend[slot][span_id]);
}

static TimingPct fill_timing_pct(const mu_stats *s, double last_ms) {
    TimingPct t;
    memset(&t, 0, sizeof(t));
    t.last_ms = last_ms;
    if (mu_stats_count(s) > 0u) {
        t.mean_ms = mu_stats_mean(s);
        t.min_ms  = mu_stats_min(s);
        t.max_ms  = mu_stats_max(s);
        t.p50_ms  = mu_stats_percentile(s, 0.50);
        t.p90_ms  = mu_stats_percentile(s, 0.90);
        t.p99_ms  = mu_stats_percentile(s, 0.99);
    }
    return t;
}

void prof_snapshot(const Ctx *c, ProfSnapshot *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!c || !c->prof) return;
    const struct MuVkProf *pf = c->prof;

    out->frame      = c->hot.frame_number;
    out->cpu_frame  = fill_timing_pct(&pf->frame_stats,  pf->last_frame_ms);
    out->cpu_wait   = fill_timing_pct(&pf->wait_stats,   pf->last_wait_ms);
    out->cpu_submit = fill_timing_pct(&pf->submit_stats, pf->last_submit_ms);

    out->gpu_frame_ms         = pf->last_gpu_frame_ms;
    out->gpu_timestamps_valid = pf->last_gpu_valid;
    out->gpu_span_count       = pf->last_span_count;
    memcpy(out->gpu_spans, pf->last_spans, pf->last_span_count * sizeof(GpuSpan));

    out->counters     = pf->last_cnt;
    out->ubo_ring     = (RingStats){ pf->ubo_last,     pf->ubo_peak,     c->rings.uniform_size };
    out->vbo_ring     = (RingStats){ pf->vbo_last,     pf->vbo_peak,     c->rings.vertex_size };
    out->staging_ring = (RingStats){ pf->staging_last, pf->staging_peak, c->rings.staging_size };

    uint64_t total = 0u;
    for (uint32_t i = 0; i < MEM_CAT_COUNT; ++i) {
        out->mem.cat_bytes[i] = pf->mem_bytes[i];
        total += pf->mem_bytes[i];
    }
    out->mem.total_live_bytes = total;
    out->mem.cap_bytes        = pf->mem_cap_bytes;
    out->mem.has_ext_budget   = pf->has_ext_budget;
    out->mem.warn_pct         = pf->warn_pct;
    out->mem.crit_pct         = pf->crit_pct;

    if (c->device.vma) {
        mu_vk_vma_get_device_local_budget(c->device.vma, c->device.physical,
                                          &out->mem.heap_usage_bytes, &out->mem.heap_budget_bytes);
    }

    uint64_t ref_budget = out->mem.cap_bytes ? out->mem.cap_bytes : out->mem.heap_budget_bytes;
    if (ref_budget > 0u) {
        uint64_t pct = (out->mem.total_live_bytes * 100u) / ref_budget;
        if (pct >= pf->crit_pct)      out->mem.pressure = MEM_CRIT;
        else if (pct >= pf->warn_pct) out->mem.pressure = MEM_WARN;
        else                          out->mem.pressure = MEM_OK;
    }

    mu_alloc_stats_snapshot cs = mu_alloc_stats_get(&pf->cpu_alloc);
    out->mem.cpu_current_bytes = cs.current_bytes;
    out->mem.cpu_peak_bytes    = cs.peak_bytes;
    out->mem.cpu_alloc_count   = cs.current_allocations;
}

void prof_reset_stats(Ctx *c) {
    if (!c || !c->prof) return;
    mu_stats_reset(&c->prof->frame_stats);
    mu_stats_reset(&c->prof->wait_stats);
    mu_stats_reset(&c->prof->submit_stats);
    c->prof->ubo_peak = c->prof->vbo_peak = c->prof->staging_peak = 0u;
    mu_alloc_stats_reset_peak(&c->prof->cpu_alloc);
}

bool prof_log_summary(Ctx *c, double interval_sec) {
    if (!c || !c->prof) return false;
    double now = prof_now_ms();
    if (interval_sec > 0.0 && (now - c->prof->last_log_ms) < interval_sec * 1000.0) {
        return false;
    }
    c->prof->last_log_ms = now;

    ProfSnapshot s;
    prof_snapshot(c, &s);
    const char *pstr = (s.mem.pressure == MEM_CRIT) ? "CRIT" :
                       (s.mem.pressure == MEM_WARN) ? "WARN" : "OK";
    double mb = 1024.0 * 1024.0;
    uint64_t cap = s.mem.cap_bytes ? s.mem.cap_bytes : s.mem.heap_budget_bytes;
    printf("[prof] f=%llu | cpu p50=%.2f p99=%.2fms (wait=%.2f sub=%.2f) | gpu=%.2fms | "
           "draws=%u skip=%u tris=%u | mem=%.1f/%.0fMB (buf=%.1f tex=%.1f rt=%.1f ring=%.1f) [%s]\n",
           (unsigned long long)s.frame,
           s.cpu_frame.p50_ms, s.cpu_frame.p99_ms,
           s.cpu_wait.last_ms, s.cpu_submit.last_ms,
           s.gpu_frame_ms,
           s.counters.draws, s.counters.pipe_skips, s.counters.tris,
           (double)s.mem.total_live_bytes / mb,
           (double)cap / mb,
           (double)s.mem.cat_bytes[MEM_CAT_BUFFERS] / mb,
           (double)s.mem.cat_bytes[MEM_CAT_TEXTURES] / mb,
           (double)s.mem.cat_bytes[MEM_CAT_RENDER_TARGETS] / mb,
           (double)s.mem.cat_bytes[MEM_CAT_RINGS] / mb,
           pstr);
    return true;
}

bool prof_export_chrome_trace(const Ctx *c, const char *path) {
    if (!c || !c->prof || !path) return false;
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    fprintf(fp, "{\"traceEvents\":[\n");
    bool first = true;

    const struct MuVkProf *pf = c->prof;
    double gpu_cursor_us = 0.0;
    for (uint32_t i = 0; i < pf->last_span_count; ++i) {
        const GpuSpan *sp = &pf->last_spans[i];
        double dur_us = sp->dur_ms * 1000.0;
        double ts_us = (sp->start_ticks > 0u)
                       ? (double)sp->start_ticks * (double)pf->timestamp_period_ns * 0.001
                       : gpu_cursor_us;
        if (!first) fprintf(fp, ",\n");
        first = false;
        fprintf(fp, "{\"name\":\"%s\",\"cat\":\"gpu\",\"ph\":\"X\",\"ts\":%.3f,\"dur\":%.3f,\"pid\":1,\"tid\":0}",
                sp->name, ts_us, dur_us);
        gpu_cursor_us += dur_us;
    }

    uint32_t cn = mu_profile_trace_count();
    for (uint32_t i = 0; i < cn; ++i) {
        MuProfileTraceEvent ev;
        if (!mu_profile_trace_get(i, &ev)) continue;
        if (!first) fprintf(fp, ",\n");
        first = false;
        fprintf(fp, "{\"name\":\"%s\",\"cat\":\"cpu\",\"ph\":\"X\",\"ts\":%.3f,\"dur\":%.3f,\"pid\":1,\"tid\":%u}",
                ev.name, (double)ev.start_ns * 0.001, (double)ev.dur_ns * 0.001, ev.tid ? ev.tid : 1u);
    }
    fprintf(fp, "\n]}\n");
    fclose(fp);
    return true;
}

void *prof_cpu_alloc(Ctx *c, size_t bytes) {
    if (!c || !c->prof) return MU_MALLOC(bytes);
    return mu_alloc_stats_alloc(&c->prof->cpu_alloc, bytes);
}

void *prof_cpu_realloc(Ctx *c, void *ptr, size_t bytes) {
    if (!c || !c->prof) return MU_REALLOC(ptr, bytes);
    return mu_alloc_stats_realloc(&c->prof->cpu_alloc, ptr, bytes);
}

void prof_cpu_free(Ctx *c, void *ptr) {
    if (!c || !c->prof) { MU_FREE(ptr); return; }
    mu_alloc_stats_free(&c->prof->cpu_alloc, ptr);
}

#endif /* MU_VK_PROFILE */
