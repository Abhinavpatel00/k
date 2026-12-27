/*
 * mu_vk_mobile_impl.cpp -- Vulkan 1.1 mobile TBDR implementation.
 *
 * Compiled as C++17 (VMA requires C++). Public API is pure extern "C" in
 * mu_vk_mobile.h. Links with volk.c (no -lvulkan dependency).
 */

#define MU_VKM_IMPLEMENTATION
#include "mu_vk_mobile.h"
#include "mu_vk_mobile_prof.h"

#include <volk.h>

#define VMA_IMPLEMENTATION
#define VMA_STATIC_VULKAN_FUNCTIONS  0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 0
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wtype-limits"
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wnullability-completeness"
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wunused-private-field"
#endif
#endif
#include "vk_mem_alloc.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#define MU_SAVE_IMPLEMENTATION
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include "mu/mu_save.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if MU_VKM_PROFILE && defined(__ANDROID__) && (__ANDROID_API__ >= 30)
#include <android/log.h>
#include <android/thermal.h>
#define VKM_HAS_ANDROID_THERMAL 1
#else
#define VKM_HAS_ANDROID_THERMAL 0
#endif

#if MU_VKM_PROFILE
static double vkm__now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec * 1e-6;
}
#endif

/* ----------------------------------------------------------------------- */
/* Internal constants                                                      */
/* ----------------------------------------------------------------------- */

static const uint32_t kInitialPoolCap       = 64u;
static const uint32_t kPipelineCacheFmtId   = 0x4D564B4Du; /* "MVKM" */
static const uint32_t kPipelineCacheChunkId = 0x50434831u; /* "PCH1" */
static const uint16_t kPipelineCacheChunkV  = 1u;

/* ----------------------------------------------------------------------- */
/* Internal pool records                                                   */
/* ----------------------------------------------------------------------- */

typedef struct BufEntry {
    VkBuffer      buf;
    VmaAllocation alloc;
    uint64_t      size;
    void         *mapped;
#if MU_VKM_PROFILE
    uint64_t      alloc_bytes;
    uint32_t      mem_cat;
#endif
} BufEntry;

typedef struct ImgEntry {
    VkImage       img;
    VmaAllocation alloc;
    uint32_t      width;
    uint32_t      height;
    uint32_t      depth;
    uint32_t      mips;
    uint32_t      layers;
    uint32_t      samples;
    Format        format;
    uint32_t      aspect;
    bool          external; /* true for swapchain images */
#if MU_VKM_PROFILE
    uint64_t      alloc_bytes;
    uint32_t      mem_cat;
#endif
} ImgEntry;

typedef struct ViewEntry {
    VkImageView view;
    Img         img;
    uint32_t    width;
    uint32_t    height;
    bool        is_swapchain;
} ViewEntry;

typedef struct SamplerEntry {
    VkSampler sampler;
    uint64_t  hash;
} SamplerEntry;

typedef struct PassEntry {
    VkRenderPass pass;
    uint64_t     hash;
} PassEntry;

typedef struct FbEntry {
    VkFramebuffer fb;
    uint64_t      hash;
    uint32_t      width;
    uint32_t      height;
    uint32_t      swap_gen;
    bool          uses_swapchain;
} FbEntry;

typedef struct PipeEntry {
    VkPipeline         pipe;
    VkShaderStageFlags push_stages;
} PipeEntry;

typedef struct SetEntry {
    VkDescriptorSet set;
    bool            transient;
} SetEntry;

typedef enum DestroyKind {
    DESTROY_BUF = 0,
    DESTROY_IMG,
    DESTROY_VIEW,
    DESTROY_PIPE,
    DESTROY_SET
} DestroyKind;

typedef struct DestroyRec {
    DestroyKind        kind;
    mu_handle_t        handle;
    VkBuffer           buf;
    VkImage            img;
    VkImageView        view;
    VkPipeline         pipe;
    VkDescriptorSet    set;
    VmaAllocation      alloc;
    bool               has_alloc;
#if MU_VKM_PROFILE
    uint64_t           alloc_bytes;
    uint32_t           mem_cat;
#endif
} DestroyRec;

#if MU_VKM_PROFILE
struct VkmProf {
    mu_stats       frame_stats;
    mu_stats       wait_stats;
    mu_stats       submit_stats;
    mu_alloc_stats cpu_alloc;

    VkQueryPool    qpools[MU_VKM_FRAMES_IN_FLIGHT];
    uint32_t       q_count[MU_VKM_FRAMES_IN_FLIGHT];
    uint32_t       span_count[MU_VKM_FRAMES_IN_FLIGHT];
    uint32_t       frame_span_id[MU_VKM_FRAMES_IN_FLIGHT];
    char           span_names[MU_VKM_FRAMES_IN_FLIGHT][MU_VKM_PROF_MAX_GPU_SPANS][MU_VKM_PROF_SPAN_NAME_LEN];
    uint32_t       span_qbegin[MU_VKM_FRAMES_IN_FLIGHT][MU_VKM_PROF_MAX_GPU_SPANS];
    uint32_t       span_qend[MU_VKM_FRAMES_IN_FLIGHT][MU_VKM_PROF_MAX_GPU_SPANS];
    float          timestamp_period_ns;
    bool           timestamps_supported;

    GpuSpan        last_spans[MU_VKM_PROF_MAX_GPU_SPANS];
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
    uint64_t       ubo_peak, vbo_peak, staging_peak, cpu_arena_peak;
    uint64_t       ubo_last, vbo_last, staging_last, cpu_arena_last;

    uint64_t       mem_bytes[MEM_CAT_COUNT];
    uint64_t       mem_cap_bytes;
    uint32_t       warn_pct;
    uint32_t       crit_pct;
    bool           has_ext_budget;

#if VKM_HAS_ANDROID_THERMAL
    AThermalManager *thermal_mgr;
#endif
};

static void prof_mem_add(Ctx *c, uint32_t cat, uint64_t bytes)
{
    if (c && c->prof && cat < MEM_CAT_COUNT)
        c->prof->mem_bytes[cat] += bytes;
}

static void prof_mem_sub(Ctx *c, uint32_t cat, uint64_t bytes)
{
    if (c && c->prof && cat < MEM_CAT_COUNT) {
        if (c->prof->mem_bytes[cat] >= bytes) c->prof->mem_bytes[cat] -= bytes;
        else c->prof->mem_bytes[cat] = 0u;
    }
}
#endif /* MU_VKM_PROFILE */

/* ----------------------------------------------------------------------- */
/* Hashing helper (64-bit FNV-1a + avalanche mix)                          */
/* ----------------------------------------------------------------------- */

static uint64_t hash_bytes(const void *data, size_t len, uint64_t seed)
{
    const uint8_t *p = (const uint8_t *)data;
    uint64_t h = seed ^ 14695981039346656037ULL;
    for (size_t i = 0; i < len; ++i) {
        h ^= (uint64_t)p[i];
        h *= 1099511628211ULL;
    }
    h ^= h >> 30;
    h *= 0xbf58476d1ce4e5b9ULL;
    h ^= h >> 27;
    h *= 0x94d049bb133111ebULL;
    h ^= h >> 31;
    return h;
}

static uint64_t align_up_u64(uint64_t v, uint64_t a)
{
    if (a <= 1u) return v;
    return (v + a - 1u) & ~(a - 1u);
}

static uint32_t auto_aspect(Format f)
{
    switch (f) {
    case FORMAT_D16_UNORM:
    case FORMAT_D32_SFLOAT:
        return VK_IMAGE_ASPECT_DEPTH_BIT;
    case FORMAT_D24_UNORM_S8_UINT:
        return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    default:
        return VK_IMAGE_ASPECT_COLOR_BIT;
    }
}

static VkSampleCountFlagBits to_sample_count(uint32_t s)
{
    switch (s) {
    case 0:
    case 1: return VK_SAMPLE_COUNT_1_BIT;
    case 2: return VK_SAMPLE_COUNT_2_BIT;
    case 4: return VK_SAMPLE_COUNT_4_BIT;
    case 8: return VK_SAMPLE_COUNT_8_BIT;
    default: return VK_SAMPLE_COUNT_1_BIT;
    }
}

static bool format_is_srgb(VkFormat f)
{
    return f == VK_FORMAT_R8G8B8A8_SRGB || f == VK_FORMAT_B8G8R8A8_SRGB;
}

/* ----------------------------------------------------------------------- */
/* Validation callback                                                     */
/* ----------------------------------------------------------------------- */

static VKAPI_ATTR VkBool32 VKAPI_CALL debug_cb(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT type,
    const VkDebugUtilsMessengerCallbackDataEXT *data,
    void *user)
{
    (void)type;
    (void)user;
    if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) {
        fprintf(stderr, "[mu_vk_mobile][%s] %s\n",
                (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) ? "ERR" : "WARN",
                data && data->pMessage ? data->pMessage : "(null)");
    }
    return VK_FALSE;
}

/* ----------------------------------------------------------------------- */
/* Deferred destroy callback                                               */
/* ----------------------------------------------------------------------- */

static void destroy_rec_cb(void *ptr, void *user)
{
    Ctx *c = (Ctx *)user;
    DestroyRec *r = (DestroyRec *)ptr;
    VmaAllocator vma = (VmaAllocator)c->vma;
    switch (r->kind) {
    case DESTROY_BUF:
        if (r->buf != VK_NULL_HANDLE) {
            if (r->has_alloc)
                vmaDestroyBuffer(vma, r->buf, r->alloc);
            else
                vkDestroyBuffer(c->device, r->buf, NULL);
#if MU_VKM_PROFILE
            if (r->has_alloc) prof_mem_sub(c, r->mem_cat, r->alloc_bytes);
#endif
        }
        break;
    case DESTROY_IMG:
        if (r->img != VK_NULL_HANDLE) {
            if (r->has_alloc)
                vmaDestroyImage(vma, r->img, r->alloc);
            else
                vkDestroyImage(c->device, r->img, NULL);
#if MU_VKM_PROFILE
            if (r->has_alloc) prof_mem_sub(c, r->mem_cat, r->alloc_bytes);
#endif
        }
        break;
    case DESTROY_VIEW:
        if (r->view != VK_NULL_HANDLE)
            vkDestroyImageView(c->device, r->view, NULL);
        break;
    case DESTROY_PIPE:
        if (r->pipe != VK_NULL_HANDLE)
            vkDestroyPipeline(c->device, r->pipe, NULL);
        break;
    case DESTROY_SET:
        if (r->set != VK_NULL_HANDLE && c->persist_desc_pool != VK_NULL_HANDLE)
            vkFreeDescriptorSets(c->device, c->persist_desc_pool, 1u, &r->set);
        break;
    }
    MU_FREE(r);
}

static void defer_push(Ctx *c, const DestroyRec *rec)
{
    DestroyRec *copy = (DestroyRec *)MU_MALLOC(sizeof(DestroyRec));
    if (!copy) {
        /* Last-resort sync destroy on OOM so GPU objects never leak silently */
        vkDeviceWaitIdle(c->device);
        DestroyRec tmp = *rec;
        destroy_rec_cb(&tmp, c);
        return;
    }
    *copy = *rec;
    uint64_t retire = c->next_seq + 1u;
    if (!mu_deferred_free_push(&c->delete_queue, retire, copy)) {
        /* Grow ring or sync drain if full */
        if (mu_deferred_free_reserve(&c->delete_queue, c->delete_queue.capacity * 2u)) {
            if (!mu_deferred_free_push(&c->delete_queue, retire, copy)) {
                vkDeviceWaitIdle(c->device);
                destroy_rec_cb(copy, c);
            }
        } else {
            vkDeviceWaitIdle(c->device);
            destroy_rec_cb(copy, c);
        }
    }
}

/* ----------------------------------------------------------------------- */
/* Ring helpers                                                            */
/* ----------------------------------------------------------------------- */

static bool ring_init(Ctx *c, RingSlice *r, uint64_t cap, VkBufferUsageFlags usage)
{
    memset(r, 0, sizeof(*r));
    VkBufferCreateInfo bci = {};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size  = cap;
    bci.usage = usage;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VmaAllocationCreateInfo aci = {};
    aci.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
    aci.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;

    VmaAllocation alloc = VK_NULL_HANDLE;
    VmaAllocationInfo info = {};
    VkResult res = vmaCreateBuffer((VmaAllocator)c->vma, &bci, &aci, &r->buf, &alloc, &info);
    if (res != VK_SUCCESS) return false;

    r->vma_alloc = alloc;
    r->mapped    = (uint8_t *)info.pMappedData;
    r->cap       = cap;
    r->head      = 0u;
#if MU_VKM_PROFILE
    prof_mem_add(c, MEM_CAT_RINGS, info.size ? info.size : cap);
#endif
    return r->mapped != NULL;
}

static void ring_destroy(Ctx *c, RingSlice *r)
{
    if (r->buf != VK_NULL_HANDLE && c->vma) {
        vmaDestroyBuffer((VmaAllocator)c->vma, r->buf, (VmaAllocation)r->vma_alloc);
    }
    memset(r, 0, sizeof(*r));
}

static uint64_t ring_bump(RingSlice *r, uint64_t size, uint64_t align)
{
    uint64_t off = align_up_u64(r->head, align);
    if (off + size > r->cap) return UINT64_MAX;
    r->head = off + size;
    return off;
}

static VkCommandBuffer ensure_upload_cb(Ctx *c)
{
    FrameSlot *slot = &c->frames[c->frame_index % MU_VKM_FRAMES_IN_FLIGHT];
    if (!slot->upload_open) {
        VkCommandBufferBeginInfo bi = {};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(slot->cmd_upload, &bi);
        slot->upload_open = true;
        slot->has_uploads = true;
    }
    return slot->cmd_upload;
}

/* ----------------------------------------------------------------------- */
/* Fixed Option A + D descriptor infrastructure                            */
/* ----------------------------------------------------------------------- */

static bool create_descriptor_infra(Ctx *c)
{
    /* set 0: Frame */
    VkDescriptorSetLayoutBinding b0[4] = {};
    b0[0].binding = MU_BIND_FRAME_UBO;
    b0[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    b0[0].descriptorCount = 1u;
    b0[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    b0[1].binding = MU_BIND_FRAME_SHADOW;
    b0[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    b0[1].descriptorCount = 1u;
    b0[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    b0[2].binding = MU_BIND_FRAME_TEX0;
    b0[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    b0[2].descriptorCount = 1u;
    b0[2].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    b0[3].binding = MU_BIND_FRAME_TEX1;
    b0[3].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    b0[3].descriptorCount = 1u;
    b0[3].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    VkDescriptorSetLayoutCreateInfo lci0 = {};
    lci0.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    lci0.bindingCount = 4u;
    lci0.pBindings = b0;
    if (vkCreateDescriptorSetLayout(c->device, &lci0, NULL, &c->set_layouts[0]) != VK_SUCCESS)
        return false;

    /* set 1: Material / Pass / Subpass input */
    VkDescriptorSetLayoutBinding b1[7] = {};
    for (uint32_t i = 0; i < 4u; ++i) {
        b1[i].binding = i;
        b1[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        b1[i].descriptorCount = 1u;
        b1[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    b1[4].binding = MU_BIND_MAT_UBO;
    b1[4].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    b1[4].descriptorCount = 1u;
    b1[4].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    b1[5].binding = MU_BIND_MAT_INPUT0;
    b1[5].descriptorType = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
    b1[5].descriptorCount = 1u;
    b1[5].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    b1[6].binding = MU_BIND_MAT_INPUT1;
    b1[6].descriptorType = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
    b1[6].descriptorCount = 1u;
    b1[6].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    VkDescriptorSetLayoutCreateInfo lci1 = {};
    lci1.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    lci1.bindingCount = 7u;
    lci1.pBindings = b1;
    if (vkCreateDescriptorSetLayout(c->device, &lci1, NULL, &c->set_layouts[1]) != VK_SUCCESS)
        return false;

    /* set 2: Draw (dynamic UBO) */
    VkDescriptorSetLayoutBinding b2 = {};
    b2.binding = MU_BIND_DRAW_UBO;
    b2.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    b2.descriptorCount = 1u;
    b2.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

    VkDescriptorSetLayoutCreateInfo lci2 = {};
    lci2.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    lci2.bindingCount = 1u;
    lci2.pBindings = &b2;
    if (vkCreateDescriptorSetLayout(c->device, &lci2, NULL, &c->set_layouts[2]) != VK_SUCCESS)
        return false;

    /* Single shared global VkPipelineLayout */
    VkPushConstantRange pcr = {};
    pcr.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    pcr.offset = 0u;
    pcr.size = MU_VKM_PUSH_BYTES;

    VkPipelineLayoutCreateInfo plci = {};
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.setLayoutCount = 3u;
    plci.pSetLayouts = c->set_layouts;
    plci.pushConstantRangeCount = 1u;
    plci.pPushConstantRanges = &pcr;
    if (vkCreatePipelineLayout(c->device, &plci, NULL, &c->pipe_layout) != VK_SUCCESS)
        return false;

    /* Persistent pool (FREE_DESCRIPTOR_SET_BIT for deferred frees) */
    const uint32_t max_sets = MU_VKM_PERSIST_DESC_MAX_SETS;
    VkDescriptorPoolSize ps[4] = {};
    ps[0] = { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, max_sets * 2u };
    ps[1] = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, max_sets * 4u };
    ps[2] = { VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, max_sets * 2u };
    ps[3] = { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, MU_VKM_FRAMES_IN_FLIGHT + 4u };

    VkDescriptorPoolCreateInfo dpci = {};
    dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    dpci.maxSets = max_sets;
    dpci.poolSizeCount = 4u;
    dpci.pPoolSizes = ps;
    return vkCreateDescriptorPool(c->device, &dpci, NULL, &c->persist_desc_pool) == VK_SUCCESS;
}

static bool create_frame_desc_pool(Ctx *c, VkDescriptorPool *out_pool)
{
    const uint32_t max_sets = MU_VKM_FRAME_DESC_MAX_SETS;
    VkDescriptorPoolSize ps[3] = {};
    ps[0] = { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, max_sets };
    ps[1] = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, max_sets * 4u };
    ps[2] = { VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, max_sets * 2u };

    VkDescriptorPoolCreateInfo dpci = {};
    dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.flags = 0u; /* reset-only (O(1) vkResetDescriptorPool) */
    dpci.maxSets = max_sets;
    dpci.poolSizeCount = 3u;
    dpci.pPoolSizes = ps;
    return vkCreateDescriptorPool(c->device, &dpci, NULL, out_pool) == VK_SUCCESS;
}

/* ----------------------------------------------------------------------- */
/* Internal handle resolvers                                               */
/* ----------------------------------------------------------------------- */

static BufEntry *get_buf(const Ctx *c, Buf b)
{
    return (BufEntry *)mu_handle_pool_get((mu_handle_pool *)&c->bufs, b.h);
}
static ImgEntry *get_img(const Ctx *c, Img i)
{
    return (ImgEntry *)mu_handle_pool_get((mu_handle_pool *)&c->imgs, i.h);
}
static ViewEntry *get_view(const Ctx *c, ImgView v)
{
    return (ViewEntry *)mu_handle_pool_get((mu_handle_pool *)&c->views, v.h);
}
static SamplerEntry *get_sampler(const Ctx *c, Sampler s)
{
    return (SamplerEntry *)mu_handle_pool_get((mu_handle_pool *)&c->samplers, s.h);
}
static PassEntry *get_pass(const Ctx *c, Pass p)
{
    return (PassEntry *)mu_handle_pool_get((mu_handle_pool *)&c->passes, p.h);
}
static FbEntry *get_fb(const Ctx *c, Fb f)
{
    return (FbEntry *)mu_handle_pool_get((mu_handle_pool *)&c->fbs, f.h);
}
static PipeEntry *get_pipe(const Ctx *c, Pipe p)
{
    return (PipeEntry *)mu_handle_pool_get((mu_handle_pool *)&c->pipes, p.h);
}
static SetEntry *get_set(const Ctx *c, Set s)
{
    return (SetEntry *)mu_handle_pool_get((mu_handle_pool *)&c->sets, s.h);
}

extern "C" {

VkBuffer vkm__buf_vk(const Ctx *c, Buf b)
{
    const BufEntry *e = get_buf(c, b);
    MU_ASSERT(e != NULL);
    return e ? e->buf : VK_NULL_HANDLE;
}

VkImage vkm__img_vk(const Ctx *c, Img i)
{
    const ImgEntry *e = get_img(c, i);
    MU_ASSERT(e != NULL);
    return e ? e->img : VK_NULL_HANDLE;
}

uint32_t vkm__img_aspect(const Ctx *c, Img i)
{
    const ImgEntry *e = get_img(c, i);
    MU_ASSERT(e != NULL);
    return e ? e->aspect : (uint32_t)VK_IMAGE_ASPECT_COLOR_BIT;
}

VkRenderPass vkm__pass_vk(const Ctx *c, Pass p)
{
    const PassEntry *e = get_pass(c, p);
    MU_ASSERT(e != NULL);
    return e ? e->pass : VK_NULL_HANDLE;
}

VkFramebuffer vkm__fb_vk(const Ctx *c, Fb f)
{
    const FbEntry *e = get_fb(c, f);
    MU_ASSERT(e != NULL);
    return e ? e->fb : VK_NULL_HANDLE;
}

void vkm__fb_extent(const Ctx *c, Fb f, uint32_t *w, uint32_t *h)
{
    const FbEntry *e = get_fb(c, f);
    MU_ASSERT(e != NULL);
    if (e) { *w = e->width; *h = e->height; }
}

VkPipeline vkm__pipe_vk(const Ctx *c, Pipe p)
{
    const PipeEntry *e = get_pipe(c, p);
    MU_ASSERT(e != NULL);
    return e ? e->pipe : VK_NULL_HANDLE;
}

VkShaderStageFlags vkm__pipe_push_stages(const Ctx *c, Pipe p)
{
    const PipeEntry *e = get_pipe(c, p);
    return e ? e->push_stages : 0u;
}

VkDescriptorSet vkm__set_vk(const Ctx *c, Set s)
{
    const SetEntry *e = get_set(c, s);
    MU_ASSERT(e != NULL);
    return e ? e->set : VK_NULL_HANDLE;
}

/* ----------------------------------------------------------------------- */
/* init_ctx / shutdown_ctx                                                 */
/* ----------------------------------------------------------------------- */

static void fill_cmd_fn(CmdFnTable *t)
{
    t->bind_pipeline        = vkCmdBindPipeline;
    t->bind_desc_sets       = vkCmdBindDescriptorSets;
    t->push_constants       = vkCmdPushConstants;
    t->bind_vertex_buffers  = vkCmdBindVertexBuffers;
    t->bind_index_buffer    = vkCmdBindIndexBuffer;
    t->draw                 = vkCmdDraw;
    t->draw_indexed         = vkCmdDrawIndexed;
    t->set_viewport         = vkCmdSetViewport;
    t->set_scissor          = vkCmdSetScissor;
    t->begin_render_pass    = vkCmdBeginRenderPass;
    t->next_subpass         = vkCmdNextSubpass;
    t->end_render_pass      = vkCmdEndRenderPass;
    t->pipeline_barrier     = vkCmdPipelineBarrier;
    t->copy_buffer          = vkCmdCopyBuffer;
    t->copy_buffer_to_image = vkCmdCopyBufferToImage;
    t->dispatch             = vkCmdDispatch;
#if MU_VKM_PROFILE
    t->write_timestamp      = vkCmdWriteTimestamp;
    t->reset_query_pool     = vkCmdResetQueryPool;
#endif
}

/* Per-frame draw UBO descriptor sets (one per frame slot pointing at slot->ubo.buf) */
static VkDescriptorSet g_frame_draw_sets[MU_VKM_FRAMES_IN_FLIGHT];
static mu_handle_t     g_transient_sets[MU_VKM_FRAMES_IN_FLIGHT][MU_VKM_FRAME_DESC_MAX_SETS];
static uint32_t        g_transient_counts[MU_VKM_FRAMES_IN_FLIGHT];

GpuStatus init_ctx(Ctx *c, const CtxDesc *desc)
{
    if (!c || !desc) return GPU_ERR_ARGS;
    memset(c, 0, sizeof(*c));
    c->queue_family = UINT32_MAX;

    if (volkInitialize() != VK_SUCCESS)
        return GPU_ERR_INIT;

    /* Instance extensions */
    const char *exts[16];
    uint32_t ext_count = 0u;
    for (uint32_t i = 0; i < desc->instance_ext_count && ext_count < 15u; ++i)
        exts[ext_count++] = desc->instance_exts[i];

    const char *layers[2];
    uint32_t layer_count = 0u;
    bool use_val = false;
    if (desc->enable_validation) {
        uint32_t avail_l = 0u;
        vkEnumerateInstanceLayerProperties(&avail_l, NULL);
        VkLayerProperties *lps = avail_l ? (VkLayerProperties *)MU_MALLOC(avail_l * sizeof(*lps)) : NULL;
        if (lps && vkEnumerateInstanceLayerProperties(&avail_l, lps) == VK_SUCCESS) {
            for (uint32_t i = 0; i < avail_l; ++i) {
                if (strcmp(lps[i].layerName, "VK_LAYER_KHRONOS_validation") == 0) {
                    layers[layer_count++] = "VK_LAYER_KHRONOS_validation";
                    use_val = true;
                    break;
                }
            }
        }
        MU_FREE(lps);
        if (use_val && ext_count < 16u)
            exts[ext_count++] = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    }

    VkApplicationInfo app = {};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = desc->app_name ? desc->app_name : "mu_vk_mobile";
    app.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
    app.pEngineName = "mu_vk_mobile";
    app.engineVersion = VK_MAKE_VERSION(1, 0, 0);
    app.apiVersion = VK_API_VERSION_1_1;

    VkInstanceCreateInfo ici = {};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;
    ici.enabledLayerCount = layer_count;
    ici.ppEnabledLayerNames = layers;
    ici.enabledExtensionCount = ext_count;
    ici.ppEnabledExtensionNames = exts;

    if (vkCreateInstance(&ici, NULL, &c->instance) != VK_SUCCESS) {
        shutdown_ctx(c);
        return GPU_ERR_INIT;
    }
    volkLoadInstance(c->instance);
    c->get_instance_proc = vkGetInstanceProcAddr;
    c->caps.has_validation = use_val;

    if (use_val && vkCreateDebugUtilsMessengerEXT) {
        VkDebugUtilsMessengerCreateInfoEXT dm = {};
        dm.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
        dm.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                             VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        dm.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                         VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                         VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        dm.pfnUserCallback = debug_cb;
        vkCreateDebugUtilsMessengerEXT(c->instance, &dm, NULL, &c->debug_messenger);
    }

    /* Pick physical device (prefer discrete/integrated GPU over CPU, single gfx+compute queue) */
    uint32_t gpu_count = 0u;
    vkEnumeratePhysicalDevices(c->instance, &gpu_count, NULL);
    if (gpu_count == 0u) {
        shutdown_ctx(c);
        return GPU_ERR_NO_DEVICE;
    }
    VkPhysicalDevice *gpus = (VkPhysicalDevice *)MU_MALLOC(gpu_count * sizeof(VkPhysicalDevice));
    vkEnumeratePhysicalDevices(c->instance, &gpu_count, gpus);

    int best_score = -1;
    for (uint32_t i = 0; i < gpu_count; ++i) {
        uint32_t qf_count = 0u;
        vkGetPhysicalDeviceQueueFamilyProperties(gpus[i], &qf_count, NULL);
        VkQueueFamilyProperties *qfs = (VkQueueFamilyProperties *)MU_MALLOC(qf_count * sizeof(*qfs));
        vkGetPhysicalDeviceQueueFamilyProperties(gpus[i], &qf_count, qfs);
        uint32_t found_qf = UINT32_MAX;
        for (uint32_t q = 0; q < qf_count; ++q) {
            if ((qfs[q].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) ==
                (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) {
                found_qf = q;
                break;
            }
        }
        MU_FREE(qfs);
        if (found_qf == UINT32_MAX) continue;

        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(gpus[i], &props);
        if (props.apiVersion < VK_API_VERSION_1_1) continue;

        int score = 1;
        if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) score = 3;
        else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) score = 2;
        if (score > best_score) {
            best_score = score;
            c->phys = gpus[i];
            c->queue_family = found_qf;
        }
    }
    MU_FREE(gpus);
    if (c->phys == VK_NULL_HANDLE) {
        shutdown_ctx(c);
        return GPU_ERR_NO_DEVICE;
    }

    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(c->phys, &props);
    c->caps.vendor_id = props.vendorID;
    c->caps.device_id = props.deviceID;
    memcpy(c->caps.pipeline_cache_uuid, props.pipelineCacheUUID, VK_UUID_SIZE);
    c->caps.api_version = props.apiVersion;
    c->caps.min_ubo_align = (uint32_t)props.limits.minUniformBufferOffsetAlignment;
    c->caps.max_bound_sets = props.limits.maxBoundDescriptorSets;
    c->caps.max_push_bytes = props.limits.maxPushConstantsSize;
    c->caps.max_aniso = props.limits.maxSamplerAnisotropy;
    memcpy(c->caps.device_name, props.deviceName, VK_MAX_PHYSICAL_DEVICE_NAME_SIZE - 1u);
    c->caps.device_name[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE - 1u] = '\0';

    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(c->phys, &mp);
    c->caps.has_lazy_memory = false;
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
        if (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT) {
            c->caps.has_lazy_memory = true;
            break;
        }
    }

    /* Check swapchain + opportunistic VK_EXT_memory_budget extension support */
    bool has_surface_ext = false;
    for (uint32_t i = 0; i < ext_count; ++i) {
        if (strcmp(exts[i], VK_KHR_SURFACE_EXTENSION_NAME) == 0) {
            has_surface_ext = true;
            break;
        }
    }
    const char *dev_exts[4];
    uint32_t dev_ext_count = 0u;
    bool has_mem_budget = false;
    {
        uint32_t dev_ext_avail = 0u;
        vkEnumerateDeviceExtensionProperties(c->phys, NULL, &dev_ext_avail, NULL);
        VkExtensionProperties *deps = dev_ext_avail ? (VkExtensionProperties *)MU_MALLOC(dev_ext_avail * sizeof(*deps)) : NULL;
        if (deps && vkEnumerateDeviceExtensionProperties(c->phys, NULL, &dev_ext_avail, deps) == VK_SUCCESS) {
            for (uint32_t i = 0; i < dev_ext_avail; ++i) {
                if (has_surface_ext && strcmp(deps[i].extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0)
                    dev_exts[dev_ext_count++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
#if MU_VKM_PROFILE
                if (strcmp(deps[i].extensionName, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME) == 0) {
                    dev_exts[dev_ext_count++] = VK_EXT_MEMORY_BUDGET_EXTENSION_NAME;
                    has_mem_budget = true;
                }
#endif
            }
        }
        MU_FREE(deps);
    }

    VkPhysicalDeviceFeatures avail_feat;
    vkGetPhysicalDeviceFeatures(c->phys, &avail_feat);
    VkPhysicalDeviceFeatures enable_feat = {};
    enable_feat.samplerAnisotropy = avail_feat.samplerAnisotropy;

    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci = {};
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = c->queue_family;
    qci.queueCount = 1u;
    qci.pQueuePriorities = &qprio;

    VkDeviceCreateInfo dci = {};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1u;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = dev_ext_count;
    dci.ppEnabledExtensionNames = dev_exts;
    dci.pEnabledFeatures = &enable_feat;

    if (vkCreateDevice(c->phys, &dci, NULL, &c->device) != VK_SUCCESS) {
        shutdown_ctx(c);
        return GPU_ERR_INIT;
    }
    volkLoadDevice(c->device);
    vkGetDeviceQueue(c->device, c->queue_family, 0u, &c->queue);
    fill_cmd_fn(&c->cmd_fn);

    /* VMA with volk pointers (Vulkan 1.1) */
    VmaVulkanFunctions vf = {};
    vf.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
    vf.vkGetDeviceProcAddr = vkGetDeviceProcAddr;
    vf.vkGetPhysicalDeviceProperties = vkGetPhysicalDeviceProperties;
    vf.vkGetPhysicalDeviceProperties2KHR = vkGetPhysicalDeviceProperties2;
    vf.vkGetPhysicalDeviceMemoryProperties = vkGetPhysicalDeviceMemoryProperties;
    vf.vkAllocateMemory = vkAllocateMemory;
    vf.vkFreeMemory = vkFreeMemory;
    vf.vkMapMemory = vkMapMemory;
    vf.vkUnmapMemory = vkUnmapMemory;
    vf.vkFlushMappedMemoryRanges = vkFlushMappedMemoryRanges;
    vf.vkInvalidateMappedMemoryRanges = vkInvalidateMappedMemoryRanges;
    vf.vkBindBufferMemory = vkBindBufferMemory;
    vf.vkBindImageMemory = vkBindImageMemory;
    vf.vkGetBufferMemoryRequirements = vkGetBufferMemoryRequirements;
    vf.vkGetImageMemoryRequirements = vkGetImageMemoryRequirements;
    vf.vkCreateBuffer = vkCreateBuffer;
    vf.vkDestroyBuffer = vkDestroyBuffer;
    vf.vkCreateImage = vkCreateImage;
    vf.vkDestroyImage = vkDestroyImage;
    vf.vkCmdCopyBuffer = vkCmdCopyBuffer;
    vf.vkGetBufferMemoryRequirements2KHR = vkGetBufferMemoryRequirements2;
    vf.vkGetImageMemoryRequirements2KHR = vkGetImageMemoryRequirements2;
    vf.vkBindBufferMemory2KHR = vkBindBufferMemory2;
    vf.vkBindImageMemory2KHR = vkBindImageMemory2;
    vf.vkGetPhysicalDeviceMemoryProperties2KHR = vkGetPhysicalDeviceMemoryProperties2;

    VmaAllocatorCreateInfo vci = {};
    vci.vulkanApiVersion = VK_API_VERSION_1_1;
    vci.flags = has_mem_budget ? (VmaAllocatorCreateFlags)VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT : 0u;
    vci.physicalDevice = c->phys;
    vci.device = c->device;
    vci.instance = c->instance;
    vci.pVulkanFunctions = &vf;

    VmaAllocator vma = VK_NULL_HANDLE;
    if (vmaCreateAllocator(&vci, &vma) != VK_SUCCESS) {
        shutdown_ctx(c);
        return GPU_ERR_INIT;
    }
    c->vma = vma;

#if MU_VKM_PROFILE
    c->prof = (VkmProf *)MU_MALLOC(sizeof(VkmProf));
    if (!c->prof) { shutdown_ctx(c); return GPU_ERR_OOM; }
    memset(c->prof, 0, sizeof(VkmProf));
    mu_stats_init(&c->prof->frame_stats,  64u, 0.05, 100.0);
    mu_stats_init(&c->prof->wait_stats,   64u, 0.01, 100.0);
    mu_stats_init(&c->prof->submit_stats, 64u, 0.01, 100.0);
    mu_alloc_stats_init(&c->prof->cpu_alloc, NULL, NULL, NULL, NULL);
    c->prof->has_ext_budget = has_mem_budget;
    c->prof->mem_cap_bytes  = desc->mem_budget_cap_bytes;
    c->prof->warn_pct       = desc->mem_warn_pct ? desc->mem_warn_pct : MU_VKM_PROF_DEFAULT_WARN_PCT;
    c->prof->crit_pct       = desc->mem_crit_pct ? desc->mem_crit_pct : MU_VKM_PROF_DEFAULT_CRIT_PCT;
    c->prof->timestamp_period_ns = props.limits.timestampPeriod;
    c->prof->last_log_ms    = vkm__now_ms();
    {
        uint32_t qfc = 0u;
        vkGetPhysicalDeviceQueueFamilyProperties(c->phys, &qfc, NULL);
        VkQueueFamilyProperties *qfp = qfc ? (VkQueueFamilyProperties *)MU_MALLOC(qfc * sizeof(*qfp)) : NULL;
        if (qfp) {
            vkGetPhysicalDeviceQueueFamilyProperties(c->phys, &qfc, qfp);
            if (c->queue_family < qfc)
                c->prof->timestamps_supported = (qfp[c->queue_family].timestampValidBits > 0u) && (props.limits.timestampPeriod > 0.0f);
        }
        MU_FREE(qfp);
    }
    if (c->prof->timestamps_supported) {
        for (uint32_t i = 0; i < MU_VKM_FRAMES_IN_FLIGHT; ++i) {
            VkQueryPoolCreateInfo qpci = {};
            qpci.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
            qpci.queryType = VK_QUERY_TYPE_TIMESTAMP;
            qpci.queryCount = MU_VKM_PROF_MAX_GPU_SPANS * 2u;
            if (vkCreateQueryPool(c->device, &qpci, NULL, &c->prof->qpools[i]) != VK_SUCCESS)
                c->prof->timestamps_supported = false;
        }
    }
#if VKM_HAS_ANDROID_THERMAL
    c->prof->thermal_mgr = AThermal_acquireManager();
#endif
#else
    (void)has_mem_budget;
#endif /* MU_VKM_PROFILE */

    /* Pipeline cache (optional auto-load) */
    VkPipelineCacheCreateInfo pcci = {};
    pcci.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
    if (vkCreatePipelineCache(c->device, &pcci, NULL, &c->pipe_cache) != VK_SUCCESS) {
        shutdown_ctx(c);
        return GPU_ERR_INIT;
    }
    if (desc->pipeline_cache_path && desc->pipeline_cache_path[0])
        pipeline_cache_load(c, desc->pipeline_cache_path);

    /* mu_lib containers */
    if (!mu_handle_pool_init(&c->bufs,     sizeof(BufEntry),     kInitialPoolCap) ||
        !mu_handle_pool_init(&c->imgs,     sizeof(ImgEntry),     kInitialPoolCap) ||
        !mu_handle_pool_init(&c->views,    sizeof(ViewEntry),    kInitialPoolCap) ||
        !mu_handle_pool_init(&c->samplers, sizeof(SamplerEntry), 32u) ||
        !mu_handle_pool_init(&c->passes,   sizeof(PassEntry),    32u) ||
        !mu_handle_pool_init(&c->fbs,      sizeof(FbEntry),      32u) ||
        !mu_handle_pool_init(&c->pipes,    sizeof(PipeEntry),    kInitialPoolCap) ||
        !mu_handle_pool_init(&c->sets,     sizeof(SetEntry),     kInitialPoolCap) ||
        !mu_swiss_map_init(&c->pass_cache, 64u) ||
        !mu_swiss_map_init(&c->fb_cache, 64u) ||
        !mu_swiss_map_init(&c->sampler_cache, 32u) ||
        !mu_deferred_free_init(&c->delete_queue, MU_VKM_DELETE_QUEUE_CAP, destroy_rec_cb, c)) {
        shutdown_ctx(c);
        return GPU_ERR_OOM;
    }

    if (!create_descriptor_infra(c)) {
        shutdown_ctx(c);
        return GPU_ERR_INIT;
    }

    uint64_t ubo_cap = desc->ring_ubo_bytes ? desc->ring_ubo_bytes : MU_VKM_RING_UBO_DEFAULT_BYTES;
    uint64_t vbo_cap = desc->ring_vertex_bytes ? desc->ring_vertex_bytes : MU_VKM_RING_VERTEX_DEFAULT_BYTES;
    uint64_t stg_cap = desc->ring_staging_bytes ? desc->ring_staging_bytes : MU_VKM_RING_STAGING_DEFAULT_BYTES;

    for (uint32_t i = 0; i < MU_VKM_FRAMES_IN_FLIGHT; ++i) {
        FrameSlot *slot = &c->frames[i];
        VkFenceCreateInfo fci = {};
        fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        if (vkCreateFence(c->device, &fci, NULL, &slot->fence) != VK_SUCCESS) {
            shutdown_ctx(c);
            return GPU_ERR_INIT;
        }
        VkSemaphoreCreateInfo sci = {};
        sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        if (vkCreateSemaphore(c->device, &sci, NULL, &slot->img_available) != VK_SUCCESS) {
            shutdown_ctx(c);
            return GPU_ERR_INIT;
        }
        VkCommandPoolCreateInfo cpci = {};
        cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        cpci.queueFamilyIndex = c->queue_family;
        cpci.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        if (vkCreateCommandPool(c->device, &cpci, NULL, &slot->cmd_pool) != VK_SUCCESS) {
            shutdown_ctx(c);
            return GPU_ERR_INIT;
        }
        VkCommandBuffer cbs[2];
        VkCommandBufferAllocateInfo cbai = {};
        cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cbai.commandPool = slot->cmd_pool;
        cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cbai.commandBufferCount = 2u;
        if (vkAllocateCommandBuffers(c->device, &cbai, cbs) != VK_SUCCESS) {
            shutdown_ctx(c);
            return GPU_ERR_INIT;
        }
        slot->cmd_main   = cbs[0];
        slot->cmd_upload = cbs[1];

        if (!create_frame_desc_pool(c, &slot->desc_pool) ||
            !ring_init(c, &slot->ubo, ubo_cap, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT) ||
            !ring_init(c, &slot->vertex, vbo_cap, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT) ||
            !ring_init(c, &slot->staging, stg_cap, VK_BUFFER_USAGE_TRANSFER_SRC_BIT) ||
            !mu_frame_arena_init(&c->cpu_arenas[i], MU_VKM_CPU_FRAME_ARENA_BYTES)) {
            shutdown_ctx(c);
            return GPU_ERR_OOM;
        }

        /* Allocate persistent dynamic UBO set pointing at this frame's ubo ring */
        VkDescriptorSetAllocateInfo dsai = {};
        dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        dsai.descriptorPool = c->persist_desc_pool;
        dsai.descriptorSetCount = 1u;
        dsai.pSetLayouts = &c->set_layouts[MU_SET_DRAW];
        if (vkAllocateDescriptorSets(c->device, &dsai, &g_frame_draw_sets[i]) != VK_SUCCESS) {
            shutdown_ctx(c);
            return GPU_ERR_INIT;
        }
        VkDescriptorBufferInfo dbi = {};
        dbi.buffer = slot->ubo.buf;
        dbi.offset = 0u;
        dbi.range  = (ubo_cap < 16384u) ? ubo_cap : 16384u;
        VkWriteDescriptorSet w = {};
        w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w.dstSet = g_frame_draw_sets[i];
        w.dstBinding = MU_BIND_DRAW_UBO;
        w.descriptorCount = 1u;
        w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        w.pBufferInfo = &dbi;
        vkUpdateDescriptorSets(c->device, 1u, &w, 0u, NULL);
    }

    c->draw_vk_set = g_frame_draw_sets[0];
    c->cmd.ctx = c;
    c->cmd.fn = &c->cmd_fn;
    c->cmd.pipe_layout = c->pipe_layout;
    c->initialized = true;
    return GPU_OK;
}

void shutdown_ctx(Ctx *c)
{
    if (!c) return;
    if (c->device != VK_NULL_HANDLE)
        vkDeviceWaitIdle(c->device);

    swapchain_detach(c);

    /* Drain deferred frees */
    mu_deferred_free_destroy(&c->delete_queue);

    /* Reap any still-live pooled resources */
    for (uint32_t i = 0; i < mu_handle_pool_count(&c->pipes); ++i) {
        mu_handle_t h = mu_handle_pool_dense_handle(&c->pipes, i);
        PipeEntry *e = (PipeEntry *)mu_handle_pool_get(&c->pipes, h);
        if (e && e->pipe != VK_NULL_HANDLE) vkDestroyPipeline(c->device, e->pipe, NULL);
    }
    for (uint32_t i = 0; i < mu_handle_pool_count(&c->fbs); ++i) {
        mu_handle_t h = mu_handle_pool_dense_handle(&c->fbs, i);
        FbEntry *e = (FbEntry *)mu_handle_pool_get(&c->fbs, h);
        if (e && e->fb != VK_NULL_HANDLE) vkDestroyFramebuffer(c->device, e->fb, NULL);
    }
    for (uint32_t i = 0; i < mu_handle_pool_count(&c->passes); ++i) {
        mu_handle_t h = mu_handle_pool_dense_handle(&c->passes, i);
        PassEntry *e = (PassEntry *)mu_handle_pool_get(&c->passes, h);
        if (e && e->pass != VK_NULL_HANDLE) vkDestroyRenderPass(c->device, e->pass, NULL);
    }
    for (uint32_t i = 0; i < mu_handle_pool_count(&c->samplers); ++i) {
        mu_handle_t h = mu_handle_pool_dense_handle(&c->samplers, i);
        SamplerEntry *e = (SamplerEntry *)mu_handle_pool_get(&c->samplers, h);
        if (e && e->sampler != VK_NULL_HANDLE) vkDestroySampler(c->device, e->sampler, NULL);
    }
    for (uint32_t i = 0; i < mu_handle_pool_count(&c->views); ++i) {
        mu_handle_t h = mu_handle_pool_dense_handle(&c->views, i);
        ViewEntry *e = (ViewEntry *)mu_handle_pool_get(&c->views, h);
        if (e && e->view != VK_NULL_HANDLE) vkDestroyImageView(c->device, e->view, NULL);
    }
    for (uint32_t i = 0; i < mu_handle_pool_count(&c->imgs); ++i) {
        mu_handle_t h = mu_handle_pool_dense_handle(&c->imgs, i);
        ImgEntry *e = (ImgEntry *)mu_handle_pool_get(&c->imgs, h);
        if (e && !e->external && e->img != VK_NULL_HANDLE && c->vma)
            vmaDestroyImage((VmaAllocator)c->vma, e->img, e->alloc);
    }
    for (uint32_t i = 0; i < mu_handle_pool_count(&c->bufs); ++i) {
        mu_handle_t h = mu_handle_pool_dense_handle(&c->bufs, i);
        BufEntry *e = (BufEntry *)mu_handle_pool_get(&c->bufs, h);
        if (e && e->buf != VK_NULL_HANDLE && c->vma)
            vmaDestroyBuffer((VmaAllocator)c->vma, e->buf, e->alloc);
    }

    for (uint32_t i = 0; i < MU_VKM_FRAMES_IN_FLIGHT; ++i) {
        FrameSlot *slot = &c->frames[i];
        ring_destroy(c, &slot->ubo);
        ring_destroy(c, &slot->vertex);
        ring_destroy(c, &slot->staging);
        mu_frame_arena_destroy(&c->cpu_arenas[i]);
        if (c->device != VK_NULL_HANDLE) {
            if (slot->desc_pool != VK_NULL_HANDLE) vkDestroyDescriptorPool(c->device, slot->desc_pool, NULL);
            if (slot->cmd_pool != VK_NULL_HANDLE) vkDestroyCommandPool(c->device, slot->cmd_pool, NULL);
            if (slot->img_available != VK_NULL_HANDLE) vkDestroySemaphore(c->device, slot->img_available, NULL);
            if (slot->fence != VK_NULL_HANDLE) vkDestroyFence(c->device, slot->fence, NULL);
        }
        g_frame_draw_sets[i] = VK_NULL_HANDLE;
        g_transient_counts[i] = 0u;
    }

    mu_handle_pool_destroy(&c->bufs);
    mu_handle_pool_destroy(&c->imgs);
    mu_handle_pool_destroy(&c->views);
    mu_handle_pool_destroy(&c->samplers);
    mu_handle_pool_destroy(&c->passes);
    mu_handle_pool_destroy(&c->fbs);
    mu_handle_pool_destroy(&c->pipes);
    mu_handle_pool_destroy(&c->sets);
    mu_swiss_map_destroy(&c->pass_cache);
    mu_swiss_map_destroy(&c->fb_cache);
    mu_swiss_map_destroy(&c->sampler_cache);

    if (c->device != VK_NULL_HANDLE) {
        if (c->persist_desc_pool != VK_NULL_HANDLE) vkDestroyDescriptorPool(c->device, c->persist_desc_pool, NULL);
        if (c->pipe_layout != VK_NULL_HANDLE) vkDestroyPipelineLayout(c->device, c->pipe_layout, NULL);
        for (int i = 0; i < 3; ++i) {
            if (c->set_layouts[i] != VK_NULL_HANDLE)
                vkDestroyDescriptorSetLayout(c->device, c->set_layouts[i], NULL);
        }
        if (c->pipe_cache != VK_NULL_HANDLE) vkDestroyPipelineCache(c->device, c->pipe_cache, NULL);
    }

    if (c->vma) vmaDestroyAllocator((VmaAllocator)c->vma);
#if MU_VKM_PROFILE
    if (c->prof) {
        if (c->device != VK_NULL_HANDLE) {
            for (uint32_t i = 0; i < MU_VKM_FRAMES_IN_FLIGHT; ++i) {
                if (c->prof->qpools[i] != VK_NULL_HANDLE)
                    vkDestroyQueryPool(c->device, c->prof->qpools[i], NULL);
            }
        }
#if VKM_HAS_ANDROID_THERMAL
        if (c->prof->thermal_mgr) AThermal_releaseManager(c->prof->thermal_mgr);
#endif
        mu_stats_destroy(&c->prof->frame_stats);
        mu_stats_destroy(&c->prof->wait_stats);
        mu_stats_destroy(&c->prof->submit_stats);
        MU_FREE(c->prof);
        c->prof = NULL;
    }
#endif
    if (c->device != VK_NULL_HANDLE) vkDestroyDevice(c->device, NULL);
    if (c->debug_messenger != VK_NULL_HANDLE && vkDestroyDebugUtilsMessengerEXT)
        vkDestroyDebugUtilsMessengerEXT(c->instance, c->debug_messenger, NULL);
    if (c->instance != VK_NULL_HANDLE) vkDestroyInstance(c->instance, NULL);

    memset(c, 0, sizeof(*c));
}

/* ----------------------------------------------------------------------- */
/* VkPipelineCache persistence (mu_save CRC32C container)                  */
/* ----------------------------------------------------------------------- */

GpuStatus pipeline_cache_save(Ctx *c, const char *path)
{
    if (!c || !c->initialized || !path) return GPU_ERR_ARGS;
    size_t blob_sz = 0u;
    if (vkGetPipelineCacheData(c->device, c->pipe_cache, &blob_sz, NULL) != VK_SUCCESS || blob_sz == 0u)
        return GPU_ERR_IO;

    uint8_t *blob = (uint8_t *)MU_MALLOC(blob_sz);
    if (!blob) return GPU_ERR_OOM;
    if (vkGetPipelineCacheData(c->device, c->pipe_cache, &blob_sz, blob) != VK_SUCCESS) {
        MU_FREE(blob);
        return GPU_ERR_IO;
    }

    /* Container overhead: header + chunk header + metadata + footer + align */
    uint32_t cap = (uint32_t)(blob_sz + 256u);
    uint8_t *out = (uint8_t *)MU_MALLOC(cap);
    if (!out) { MU_FREE(blob); return GPU_ERR_OOM; }

    mu_save_writer w;
    mu_save_writer_begin(&w, out, cap, kPipelineCacheFmtId);
    mu_save_chunk_begin(&w, kPipelineCacheChunkId, kPipelineCacheChunkV);
    mu_save_u32(&w, c->caps.vendor_id);
    mu_save_u32(&w, c->caps.device_id);
    mu_save_u32(&w, c->caps.api_version);
    mu_save_bytes(&w, c->caps.pipeline_cache_uuid, VK_UUID_SIZE);
    mu_save_bytes(&w, blob, (uint32_t)blob_sz);
    mu_save_chunk_end(&w);
    uint32_t total = mu_save_writer_commit(&w);
    MU_FREE(blob);

    if (total == 0u) { MU_FREE(out); return GPU_ERR_IO; }

    FILE *fp = fopen(path, "wb");
    if (!fp) { MU_FREE(out); return GPU_ERR_IO; }
    size_t wrote = fwrite(out, 1u, total, fp);
    fclose(fp);
    MU_FREE(out);
    return (wrote == total) ? GPU_OK : GPU_ERR_IO;
}

GpuStatus pipeline_cache_load(Ctx *c, const char *path)
{
    if (!c || !c->initialized || !path) return GPU_ERR_ARGS;
    FILE *fp = fopen(path, "rb");
    if (!fp) return GPU_ERR_IO;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz <= 0 || sz > 64 * 1024 * 1024) { fclose(fp); return GPU_ERR_IO; }

    uint8_t *buf = (uint8_t *)MU_MALLOC((size_t)sz);
    if (!buf) { fclose(fp); return GPU_ERR_OOM; }
    size_t got = fread(buf, 1u, (size_t)sz, fp);
    fclose(fp);
    if (got != (size_t)sz) { MU_FREE(buf); return GPU_ERR_IO; }

    mu_save_reader r;
    if (mu_save_open(&r, buf, (uint32_t)sz, kPipelineCacheFmtId) != MU_SAVE_OK ||
        mu_save_find(&r, kPipelineCacheChunkId) != MU_SAVE_OK) {
        MU_FREE(buf);
        return GPU_ERR_IO;
    }

    uint32_t vid = mu_save_read_u32(&r);
    uint32_t did = mu_save_read_u32(&r);
    uint32_t api = mu_save_read_u32(&r);
    uint8_t uuid[VK_UUID_SIZE] = {};
    uint32_t uuid_len = mu_save_read_bytes(&r, uuid, VK_UUID_SIZE);
    if (vid != c->caps.vendor_id || did != c->caps.device_id ||
        api != c->caps.api_version || uuid_len != VK_UUID_SIZE ||
        memcmp(uuid, c->caps.pipeline_cache_uuid, VK_UUID_SIZE) != 0) {
        MU_FREE(buf);
        return GPU_ERR_IO;
    }

    uint32_t blob_cap = mu_save_chunk_remaining(&r);
    if (blob_cap == 0u) { MU_FREE(buf); return GPU_ERR_IO; }
    uint8_t *blob_buf = (uint8_t *)MU_MALLOC(blob_cap);
    if (!blob_buf) { MU_FREE(buf); return GPU_ERR_OOM; }
    uint32_t blob_len = mu_save_read_bytes(&r, blob_buf, blob_cap);
    MU_FREE(buf);
    if (blob_len == 0u || !mu_save_reader_ok(&r)) {
        MU_FREE(blob_buf);
        return GPU_ERR_IO;
    }

    VkPipelineCacheCreateInfo pcci = {};
    pcci.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
    pcci.initialDataSize = blob_len;
    pcci.pInitialData = blob_buf;

    VkPipelineCache loaded = VK_NULL_HANDLE;
    VkResult res = vkCreatePipelineCache(c->device, &pcci, NULL, &loaded);
    MU_FREE(blob_buf);
    if (res != VK_SUCCESS) return GPU_ERR_IO;

    if (c->pipe_cache != VK_NULL_HANDLE)
        vkDestroyPipelineCache(c->device, c->pipe_cache, NULL);
    c->pipe_cache = loaded;
    return GPU_OK;
}

/* ----------------------------------------------------------------------- */
/* Swapchain & Android suspend/resume                                      */
/* ----------------------------------------------------------------------- */

static void destroy_swapchain_fbs(Ctx *c)
{
    uint32_t i = 0u;
    while (i < mu_handle_pool_count(&c->fbs)) {
        mu_handle_t h = mu_handle_pool_dense_handle(&c->fbs, i);
        FbEntry *e = (FbEntry *)mu_handle_pool_get(&c->fbs, h);
        if (e && e->uses_swapchain) {
            uint64_t key = e->hash;
            if (e->fb != VK_NULL_HANDLE) vkDestroyFramebuffer(c->device, e->fb, NULL);
            mu_swiss_map_remove(&c->fb_cache, key);
            mu_handle_pool_free(&c->fbs, h);
            continue;
        }
        ++i;
    }
}

static PreTransform to_pre_transform(VkSurfaceTransformFlagBitsKHR t)
{
    switch (t) {
    case VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR:  return PRE_TRANSFORM_90;
    case VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR: return PRE_TRANSFORM_180;
    case VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR: return PRE_TRANSFORM_270;
    default:                                      return PRE_TRANSFORM_0;
    }
}

void pre_rotate_mat4(PreTransform rot, float out_m[16])
{
    memset(out_m, 0, 16u * sizeof(float));
    out_m[10] = 1.0f;
    out_m[15] = 1.0f;
    switch (rot) {
    case PRE_TRANSFORM_90:
        out_m[1] = 1.0f;
        out_m[4] = -1.0f;
        break;
    case PRE_TRANSFORM_180:
        out_m[0] = -1.0f;
        out_m[5] = -1.0f;
        break;
    case PRE_TRANSFORM_270:
        out_m[1] = -1.0f;
        out_m[4] = 1.0f;
        break;
    default:
        out_m[0] = 1.0f;
        out_m[5] = 1.0f;
        break;
    }
}

GpuStatus swapchain_attach(Ctx *c, VkSurfaceKHR surface, uint32_t w, uint32_t h)
{
    if (!c || !c->initialized || surface == VK_NULL_HANDLE) return GPU_ERR_ARGS;
    if (c->swapchain != VK_NULL_HANDLE) swapchain_detach(c);

    c->surface = surface;
    VkSurfaceCapabilitiesKHR caps;
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(c->phys, surface, &caps) != VK_SUCCESS)
        return GPU_ERR_SWAPCHAIN;

    uint32_t fmt_count = 0u;
    vkGetPhysicalDeviceSurfaceFormatsKHR(c->phys, surface, &fmt_count, NULL);
    if (fmt_count == 0u) return GPU_ERR_SWAPCHAIN;
    VkSurfaceFormatKHR *fmts = (VkSurfaceFormatKHR *)MU_MALLOC(fmt_count * sizeof(*fmts));
    vkGetPhysicalDeviceSurfaceFormatsKHR(c->phys, surface, &fmt_count, fmts);
    VkSurfaceFormatKHR chosen = fmts[0];
    for (uint32_t i = 0; i < fmt_count; ++i) {
        if (format_is_srgb(fmts[i].format) && fmts[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            chosen = fmts[i];
            break;
        }
    }
    MU_FREE(fmts);

    PreTransform pre_rot = to_pre_transform(caps.currentTransform);
    VkExtent2D ext = caps.currentExtent;
    if (ext.width == UINT32_MAX) {
        ext.width  = (w < caps.minImageExtent.width) ? caps.minImageExtent.width :
                     (w > caps.maxImageExtent.width) ? caps.maxImageExtent.width : w;
        ext.height = (h < caps.minImageExtent.height) ? caps.minImageExtent.height :
                     (h > caps.maxImageExtent.height) ? caps.maxImageExtent.height : h;
    } else if (pre_rot == PRE_TRANSFORM_90 || pre_rot == PRE_TRANSFORM_270) {
        /* Some Android drivers report logical rotated extent in currentExtent while
         * SurfaceFlinger expects the unrotated panel buffer dimensions for preTransform. */
        uint32_t tmp = ext.width;
        ext.width = ext.height;
        ext.height = tmp;
        if (ext.width < caps.minImageExtent.width) ext.width = caps.minImageExtent.width;
        if (ext.width > caps.maxImageExtent.width) ext.width = caps.maxImageExtent.width;
        if (ext.height < caps.minImageExtent.height) ext.height = caps.minImageExtent.height;
        if (ext.height > caps.maxImageExtent.height) ext.height = caps.maxImageExtent.height;
    }
    if (ext.width == 0u || ext.height == 0u) return GPU_OUT_OF_DATE;

    uint32_t img_count = caps.minImageCount + 1u;
    if (caps.maxImageCount > 0u && img_count > caps.maxImageCount) img_count = caps.maxImageCount;
    if (img_count > MU_VKM_MAX_SWAPCHAIN_IMAGES) img_count = MU_VKM_MAX_SWAPCHAIN_IMAGES;

    VkCompositeAlphaFlagBitsKHR comp_alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (!(caps.supportedCompositeAlpha & comp_alpha))
        comp_alpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;

    VkSwapchainCreateInfoKHR sci = {};
    sci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    sci.surface = surface;
    sci.minImageCount = img_count;
    sci.imageFormat = chosen.format;
    sci.imageColorSpace = chosen.colorSpace;
    sci.imageExtent = ext;
    sci.imageArrayLayers = 1u;
    sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sci.preTransform = caps.currentTransform;
    sci.compositeAlpha = comp_alpha;
    sci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    sci.clipped = VK_TRUE;

    if (vkCreateSwapchainKHR(c->device, &sci, NULL, &c->swapchain) != VK_SUCCESS)
        return GPU_ERR_SWAPCHAIN;

    c->swap_format = chosen.format;
    c->swap_extent = ext;
    c->swap_transform = to_pre_transform(caps.currentTransform);
    c->swap_count = 0u;
    vkGetSwapchainImagesKHR(c->device, c->swapchain, &c->swap_count, NULL);
    if (c->swap_count > MU_VKM_MAX_SWAPCHAIN_IMAGES) c->swap_count = MU_VKM_MAX_SWAPCHAIN_IMAGES;
    vkGetSwapchainImagesKHR(c->device, c->swapchain, &c->swap_count, c->swap_images);

    for (uint32_t i = 0; i < c->swap_count; ++i) {
        VkImageViewCreateInfo ivci = {};
        ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivci.image = c->swap_images[i];
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = c->swap_format;
        ivci.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u };
        VkImageView v = VK_NULL_HANDLE;
        if (vkCreateImageView(c->device, &ivci, NULL, &v) != VK_SUCCESS) {
            swapchain_detach(c);
            return GPU_ERR_SWAPCHAIN;
        }
        ViewEntry ve = { v, IMG_NULL, ext.width, ext.height, true };
        c->swap_views[i].h = mu_handle_pool_alloc(&c->views, &ve);

        VkSemaphoreCreateInfo smi = {};
        smi.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        vkCreateSemaphore(c->device, &smi, NULL, &c->render_finished[i]);
    }
    ++c->swap_gen;
    return GPU_OK;
}

void swapchain_detach(Ctx *c)
{
    if (!c || c->device == VK_NULL_HANDLE) return;
    if (c->swapchain == VK_NULL_HANDLE && c->swap_count == 0u) return;
    vkDeviceWaitIdle(c->device);
    destroy_swapchain_fbs(c);
    for (uint32_t i = 0; i < c->swap_count; ++i) {
        if (view_valid(c->swap_views[i])) {
            ViewEntry *ve = get_view(c, c->swap_views[i]);
            if (ve && ve->view != VK_NULL_HANDLE) vkDestroyImageView(c->device, ve->view, NULL);
            mu_handle_pool_free(&c->views, c->swap_views[i].h);
            c->swap_views[i] = VIEW_NULL;
        }
        if (c->render_finished[i] != VK_NULL_HANDLE) {
            vkDestroySemaphore(c->device, c->render_finished[i], NULL);
            c->render_finished[i] = VK_NULL_HANDLE;
        }
    }
    if (c->swapchain != VK_NULL_HANDLE) {
        vkDestroySwapchainKHR(c->device, c->swapchain, NULL);
        c->swapchain = VK_NULL_HANDLE;
    }
    c->swap_count = 0u;
    c->swap_acquired = false;
    c->swap_extent = { 0u, 0u };
    ++c->swap_gen;
}

GpuStatus swapchain_resize(Ctx *c, uint32_t w, uint32_t h)
{
    if (!c || c->surface == VK_NULL_HANDLE) return GPU_ERR_ARGS;
    if (w == 0u || h == 0u) {
        swapchain_detach(c);
        return GPU_OK;
    }
    VkSurfaceKHR s = c->surface;
    swapchain_detach(c);
    return swapchain_attach(c, s, w, h);
}

ImgView swapchain_current_view(const Ctx *c)
{
    if (!c || !c->swap_acquired || c->swap_image_index >= c->swap_count) return VIEW_NULL;
    return c->swap_views[c->swap_image_index];
}

/* ----------------------------------------------------------------------- */
/* Resources (VMA-backed)                                                  */
/* ----------------------------------------------------------------------- */

Buf buf_create(Ctx *c, const BufDesc *desc)
{
    if (!c || !desc || desc->size == 0u) return BUF_NULL;
    VkBufferCreateInfo bci = {};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size  = desc->size;
    bci.usage = desc->usage;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VmaAllocationCreateInfo aci = {};
    switch (desc->mem) {
    case MEM_CPU_TO_GPU: aci.usage = VMA_MEMORY_USAGE_CPU_TO_GPU; break;
    case MEM_GPU_TO_CPU: aci.usage = VMA_MEMORY_USAGE_GPU_TO_CPU; break;
    default:             aci.usage = VMA_MEMORY_USAGE_GPU_ONLY;   break;
    }
    if (desc->mapped && desc->mem != MEM_GPU_ONLY)
        aci.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;

    VkBuffer buf = VK_NULL_HANDLE;
    VmaAllocation alloc = VK_NULL_HANDLE;
    VmaAllocationInfo info = {};
    if (vmaCreateBuffer((VmaAllocator)c->vma, &bci, &aci, &buf, &alloc, &info) != VK_SUCCESS)
        return BUF_NULL;

    BufEntry e = { buf, alloc, desc->size, desc->mapped ? info.pMappedData : NULL
#if MU_VKM_PROFILE
                   , info.size ? info.size : desc->size, MEM_CAT_BUFFERS
#endif
                 };
#if MU_VKM_PROFILE
    prof_mem_add(c, MEM_CAT_BUFFERS, e.alloc_bytes);
#endif
    return (Buf){ mu_handle_pool_alloc(&c->bufs, &e) };
}

void *buf_map(const Ctx *c, Buf b)
{
    BufEntry *e = get_buf(c, b);
    return e ? e->mapped : NULL;
}

void buf_destroy(Ctx *c, Buf b)
{
    if (!c || !buf_valid(b)) return;
    BufEntry *e = get_buf(c, b);
    if (!e) return;
    DestroyRec rec = {};
    rec.kind = DESTROY_BUF;
    rec.handle = b.h;
    rec.buf = e->buf;
    rec.alloc = e->alloc;
    rec.has_alloc = true;
#if MU_VKM_PROFILE
    rec.alloc_bytes = e->alloc_bytes;
    rec.mem_cat = e->mem_cat;
#endif
    mu_handle_pool_free(&c->bufs, b.h);
    defer_push(c, &rec);
}

Img img_create(Ctx *c, const ImgDesc *desc, ImgView *out_default_view)
{
    if (out_default_view) *out_default_view = VIEW_NULL;
    if (!c || !desc || desc->width == 0u || desc->height == 0u) return IMG_NULL;

    uint32_t depth  = desc->depth   ? desc->depth   : 1u;
    uint32_t mips   = desc->mips    ? desc->mips    : 1u;
    uint32_t layers = desc->layers  ? desc->layers  : 1u;
    uint32_t aspect = desc->aspect  ? desc->aspect  : auto_aspect(desc->format);

    VkImageCreateInfo ici = {};
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType = (depth > 1u) ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    ici.format = (VkFormat)desc->format;
    ici.extent = { desc->width, desc->height, depth };
    ici.mipLevels = mips;
    ici.arrayLayers = layers;
    ici.samples = to_sample_count(desc->samples);
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = desc->usage;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VmaAllocationCreateInfo aci = {};
    if (desc->mem == MEM_LAZY_GPU) {
        ici.usage |= VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;
        aci.usage = c->caps.has_lazy_memory ? VMA_MEMORY_USAGE_GPU_LAZILY_ALLOCATED
                                            : VMA_MEMORY_USAGE_GPU_ONLY;
    } else if (desc->mem == MEM_CPU_TO_GPU) {
        aci.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
    } else if (desc->mem == MEM_GPU_TO_CPU) {
        aci.usage = VMA_MEMORY_USAGE_GPU_TO_CPU;
    } else {
        aci.usage = VMA_MEMORY_USAGE_GPU_ONLY;
    }

    VkImage img = VK_NULL_HANDLE;
    VmaAllocation alloc = VK_NULL_HANDLE;
    VmaAllocationInfo img_info = {};
    if (vmaCreateImage((VmaAllocator)c->vma, &ici, &aci, &img, &alloc, &img_info) != VK_SUCCESS)
        return IMG_NULL;

#if MU_VKM_PROFILE
    uint32_t mcat = (desc->mem == MEM_LAZY_GPU || (desc->usage & IMG_TRANSIENT)) ? MEM_CAT_TRANSIENT_LAZY :
                    (desc->usage & (IMG_COLOR_ATT | IMG_DEPTH_ATT))              ? MEM_CAT_RENDER_TARGETS :
                                                                                   MEM_CAT_TEXTURES;
    uint64_t abytes = img_info.size;
    prof_mem_add(c, mcat, abytes);
#else
    (void)img_info;
#endif
    ImgEntry ie = { img, alloc, desc->width, desc->height, depth, mips, layers,
                    desc->samples ? desc->samples : 1u, desc->format, aspect, false
#if MU_VKM_PROFILE
                    , abytes, mcat
#endif
                  };
    Img handle = { mu_handle_pool_alloc(&c->imgs, &ie) };
    if (out_default_view) {
        ImgViewDesc vd = {};
        vd.format = desc->format;
        vd.aspect = aspect;
        vd.mip_count = mips;
        vd.layer_count = layers;
        vd.view_type = (depth > 1u) ? VK_IMAGE_VIEW_TYPE_3D :
                       (layers > 1u) ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
        *out_default_view = img_view_create(c, handle, &vd);
    }
    return handle;
}

ImgView img_view_create(Ctx *c, Img img, const ImgViewDesc *desc)
{
    if (!c || !img_valid(img) || !desc) return VIEW_NULL;
    ImgEntry *ie = get_img(c, img);
    if (!ie) return VIEW_NULL;

    VkImageViewCreateInfo ivci = {};
    ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image = ie->img;
    ivci.viewType = desc->view_type ? desc->view_type : VK_IMAGE_VIEW_TYPE_2D;
    ivci.format = (desc->format != FORMAT_UNDEFINED) ? (VkFormat)desc->format : (VkFormat)ie->format;
    ivci.subresourceRange.aspectMask = desc->aspect ? desc->aspect : ie->aspect;
    ivci.subresourceRange.baseMipLevel = desc->base_mip;
    ivci.subresourceRange.levelCount = desc->mip_count ? desc->mip_count : (ie->mips - desc->base_mip);
    ivci.subresourceRange.baseArrayLayer = desc->base_layer;
    ivci.subresourceRange.layerCount = desc->layer_count ? desc->layer_count : (ie->layers - desc->base_layer);

    VkImageView view = VK_NULL_HANDLE;
    if (vkCreateImageView(c->device, &ivci, NULL, &view) != VK_SUCCESS)
        return VIEW_NULL;

    ViewEntry ve = { view, img, ie->width, ie->height, false };
    return (ImgView){ mu_handle_pool_alloc(&c->views, &ve) };
}

void img_destroy(Ctx *c, Img img)
{
    if (!c || !img_valid(img)) return;
    ImgEntry *e = get_img(c, img);
    if (!e) return;
    DestroyRec rec = {};
    rec.kind = DESTROY_IMG;
    rec.handle = img.h;
    rec.img = e->img;
    rec.alloc = e->alloc;
    rec.has_alloc = !e->external;
#if MU_VKM_PROFILE
    rec.alloc_bytes = e->alloc_bytes;
    rec.mem_cat = e->mem_cat;
#endif
    mu_handle_pool_free(&c->imgs, img.h);
    defer_push(c, &rec);
}

void img_view_destroy(Ctx *c, ImgView v)
{
    if (!c || !view_valid(v)) return;
    ViewEntry *e = get_view(c, v);
    if (!e) return;
    DestroyRec rec = {};
    rec.kind = DESTROY_VIEW;
    rec.handle = v.h;
    rec.view = e->view;
    mu_handle_pool_free(&c->views, v.h);
    defer_push(c, &rec);
}

bool img_readback(Ctx *c, Img img, void *out_bytes, uint64_t size)
{
    if (!c || !img_valid(img) || !out_bytes || size == 0u) return false;
    ImgEntry *ie = get_img(c, img);
    if (!ie) return false;

    BufDesc bd = { size, BUF_DST, MEM_GPU_TO_CPU, true };
    Buf tmp = buf_create(c, &bd);
    if (!buf_valid(tmp)) return false;
    BufEntry *be = get_buf(c, tmp);

    VkCommandBuffer cb = VK_NULL_HANDLE;
    VkCommandBufferAllocateInfo ai = {};
    ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    ai.commandPool = c->frames[c->frame_index % MU_VKM_FRAMES_IN_FLIGHT].cmd_pool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1u;
    vkAllocateCommandBuffers(c->device, &ai, &cb);

    VkCommandBufferBeginInfo bi = {};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cb, &bi);

    VkBufferImageCopy reg = {};
    reg.imageSubresource = { ie->aspect, 0u, 0u, 1u };
    reg.imageExtent = { ie->width, ie->height, 1u };
    vkCmdCopyImageToBuffer(cb, ie->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, be->buf, 1u, &reg);
    vkEndCommandBuffer(cb);

    VkSubmitInfo si = {};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1u;
    si.pCommandBuffers = &cb;
    vkQueueSubmit(c->queue, 1u, &si, VK_NULL_HANDLE);
    vkQueueWaitIdle(c->queue);

    memcpy(out_bytes, be->mapped, (size_t)size);
    vkFreeCommandBuffers(c->device, ai.commandPool, 1u, &cb);
#if MU_VKM_PROFILE
    prof_mem_sub(c, be->mem_cat, be->alloc_bytes);
#endif
    vmaDestroyBuffer((VmaAllocator)c->vma, be->buf, be->alloc);
    mu_handle_pool_free(&c->bufs, tmp.h);
    return true;
}

Sampler sampler_get(Ctx *c, const SamplerDesc *desc)
{
    if (!c || !desc) return SAMPLER_NULL;
    uint64_t h = hash_bytes(desc, sizeof(*desc), 0x51A9u);
    uint64_t cached = 0u;
    if (mu_swiss_map_get(&c->sampler_cache, h, &cached))
        return (Sampler){ (mu_handle_t)cached };

    VkSamplerCreateInfo sci = {};
    sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sci.minFilter = (VkFilter)desc->min_filter;
    sci.magFilter = (VkFilter)desc->mag_filter;
    sci.mipmapMode = (desc->mip_filter == FILTER_LINEAR)
                     ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = (VkSamplerAddressMode)desc->addr_u;
    sci.addressModeV = (VkSamplerAddressMode)desc->addr_v;
    sci.addressModeW = (VkSamplerAddressMode)desc->addr_w;
    sci.compareEnable = desc->compare_enable ? VK_TRUE : VK_FALSE;
    sci.compareOp = (VkCompareOp)desc->compare_op;
    if (desc->max_aniso > 1.0f && c->caps.max_aniso > 1.0f) {
        sci.anisotropyEnable = VK_TRUE;
        sci.maxAnisotropy = (desc->max_aniso < c->caps.max_aniso) ? desc->max_aniso : c->caps.max_aniso;
    }
    sci.maxLod = (desc->max_lod > 0.0f) ? desc->max_lod : VK_LOD_CLAMP_NONE;

    VkSampler samp = VK_NULL_HANDLE;
    if (vkCreateSampler(c->device, &sci, NULL, &samp) != VK_SUCCESS)
        return SAMPLER_NULL;

    SamplerEntry se = { samp, h };
    mu_handle_t handle = mu_handle_pool_alloc(&c->samplers, &se);
    mu_swiss_map_set(&c->sampler_cache, h, (uint64_t)handle);
    return (Sampler){ handle };
}

/* ----------------------------------------------------------------------- */
/* Per-frame linear rings & staging                                        */
/* ----------------------------------------------------------------------- */

void *ubo_ring_alloc(Ctx *c, uint32_t size, uint32_t *out_offset)
{
    MU_ASSERT(c && c->in_frame && out_offset);
    FrameSlot *slot = &c->frames[c->frame_index % MU_VKM_FRAMES_IN_FLIGHT];
    uint64_t off = ring_bump(&slot->ubo, size, c->caps.min_ubo_align ? c->caps.min_ubo_align : 256u);
    if (off == UINT64_MAX) return NULL;
    *out_offset = (uint32_t)off;
    return slot->ubo.mapped + off;
}

uint32_t ubo_ring_write(Ctx *c, const void *data, uint32_t size)
{
    uint32_t off = 0u;
    void *dst = ubo_ring_alloc(c, size, &off);
    MU_ASSERT(dst != NULL);
    if (dst && data) memcpy(dst, data, size);
    return off;
}

void *vbo_ring_alloc(Ctx *c, uint32_t size, uint32_t align, VkBuffer *out_buf, uint32_t *out_off)
{
    MU_ASSERT(c && c->in_frame && out_buf && out_off);
    FrameSlot *slot = &c->frames[c->frame_index % MU_VKM_FRAMES_IN_FLIGHT];
    uint64_t off = ring_bump(&slot->vertex, size, align ? align : 16u);
    if (off == UINT64_MAX) return NULL;
    *out_buf = slot->vertex.buf;
    *out_off = (uint32_t)off;
    return slot->vertex.mapped + off;
}

bool staging_alloc(Ctx *c, uint64_t size, uint32_t align, StagingSlice *out)
{
    MU_ASSERT(c && out);
    FrameSlot *slot = &c->frames[c->frame_index % MU_VKM_FRAMES_IN_FLIGHT];
    uint64_t off = ring_bump(&slot->staging, size, align ? align : 16u);
    if (off == UINT64_MAX) return false;
    out->ptr = slot->staging.mapped + off;
    out->buf = slot->staging.buf;
    out->offset = off;
    out->size = size;
    return true;
}

void buf_upload(Ctx *c, Buf dst, uint64_t dst_off, const void *data, uint64_t size)
{
    MU_ASSERT(c && buf_valid(dst) && data && size > 0u);
    StagingSlice s;
    if (!staging_alloc(c, size, 16u, &s)) return;
    memcpy(s.ptr, data, (size_t)size);
    VkCommandBuffer cb = ensure_upload_cb(c);
    VkBufferCopy reg = { s.offset, dst_off, size };
    vkCmdCopyBuffer(cb, s.buf, vkm__buf_vk(c, dst), 1u, &reg);
#if MU_VKM_PROFILE
    if (c->prof) c->prof->cur_cnt.upload_bytes += size;
#endif
}

void img_upload_2d(Ctx *c, Img dst, uint32_t w, uint32_t h, uint32_t mip,
                   const void *pixels, uint64_t bytes)
{
    MU_ASSERT(c && img_valid(dst) && pixels && bytes > 0u);
    ImgEntry *ie = get_img(c, dst);
    if (!ie) return;
    StagingSlice s;
    if (!staging_alloc(c, bytes, 16u, &s)) return;
    memcpy(s.ptr, pixels, (size_t)bytes);
#if MU_VKM_PROFILE
    if (c->prof) c->prof->cur_cnt.upload_bytes += bytes;
#endif
    VkCommandBuffer cb = ensure_upload_cb(c);

    VkImageMemoryBarrier b = {};
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.srcAccessMask = 0u;
    b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = ie->img;
    b.subresourceRange = { ie->aspect, mip, 1u, 0u, 1u };
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0u, 0u, NULL, 0u, NULL, 1u, &b);

    VkBufferImageCopy reg = {};
    reg.bufferOffset = s.offset;
    reg.imageSubresource = { ie->aspect, mip, 0u, 1u };
    reg.imageExtent = { w, h, 1u };
    vkCmdCopyBufferToImage(cb, s.buf, ie->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &reg);

    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         0u, 0u, NULL, 0u, NULL, 1u, &b);
}

/* ----------------------------------------------------------------------- */
/* Descriptors (Option A + D)                                              */
/* ----------------------------------------------------------------------- */

Set desc_alloc_persist(Ctx *c, DescSetSlot slot)
{
    MU_ASSERT(c && (slot == DESC_SET_FRAME || slot == DESC_SET_MATERIAL));
    VkDescriptorSet ds = VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo ai = {};
    ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ai.descriptorPool = c->persist_desc_pool;
    ai.descriptorSetCount = 1u;
    ai.pSetLayouts = &c->set_layouts[(uint32_t)slot];
    if (vkAllocateDescriptorSets(c->device, &ai, &ds) != VK_SUCCESS)
        return SET_NULL;
    SetEntry se = { ds, false };
    return (Set){ mu_handle_pool_alloc(&c->sets, &se) };
}

void desc_free_persist(Ctx *c, Set s)
{
    if (!c || !set_valid(s)) return;
    SetEntry *se = get_set(c, s);
    if (!se || se->transient) return;
    DestroyRec rec = {};
    rec.kind = DESTROY_SET;
    rec.handle = s.h;
    rec.set = se->set;
    mu_handle_pool_free(&c->sets, s.h);
    defer_push(c, &rec);
}

Set desc_alloc_frame(Ctx *c, DescSetSlot slot)
{
    MU_ASSERT(c && c->in_frame && (slot == DESC_SET_FRAME || slot == DESC_SET_MATERIAL));
    uint32_t fi = c->frame_index % MU_VKM_FRAMES_IN_FLIGHT;
    if (g_transient_counts[fi] >= MU_VKM_FRAME_DESC_MAX_SETS)
        return SET_NULL;
    VkDescriptorSet ds = VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo ai = {};
    ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ai.descriptorPool = c->frames[fi].desc_pool;
    ai.descriptorSetCount = 1u;
    ai.pSetLayouts = &c->set_layouts[(uint32_t)slot];
    if (vkAllocateDescriptorSets(c->device, &ai, &ds) != VK_SUCCESS)
        return SET_NULL;
    SetEntry se = { ds, true };
    mu_handle_t h = mu_handle_pool_alloc(&c->sets, &se);
    g_transient_sets[fi][g_transient_counts[fi]++] = h;
    return (Set){ h };
}

void desc_write_ubo(Ctx *c, Set s, uint32_t binding, Buf b, uint64_t off, uint64_t range)
{
    MU_ASSERT(c && set_valid(s) && buf_valid(b));
    BufEntry *be = get_buf(c, b);
    SetEntry *se = get_set(c, s);
    if (!be || !se) return;
    VkDescriptorBufferInfo dbi = { be->buf, off, range ? range : VK_WHOLE_SIZE };
    VkWriteDescriptorSet w = {};
    w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w.dstSet = se->set;
    w.dstBinding = binding;
    w.descriptorCount = 1u;
    w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    w.pBufferInfo = &dbi;
    vkUpdateDescriptorSets(c->device, 1u, &w, 0u, NULL);
}

void desc_write_img(Ctx *c, Set s, uint32_t binding, ImgView v, Sampler samp)
{
    MU_ASSERT(c && set_valid(s) && view_valid(v) && sampler_valid(samp));
    ViewEntry *ve = get_view(c, v);
    SamplerEntry *spe = get_sampler(c, samp);
    SetEntry *se = get_set(c, s);
    if (!ve || !spe || !se) return;
    VkDescriptorImageInfo dii = { spe->sampler, ve->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkWriteDescriptorSet w = {};
    w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w.dstSet = se->set;
    w.dstBinding = binding;
    w.descriptorCount = 1u;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = &dii;
    vkUpdateDescriptorSets(c->device, 1u, &w, 0u, NULL);
}

void desc_write_input(Ctx *c, Set s, uint32_t binding, ImgView v)
{
    MU_ASSERT(c && set_valid(s) && view_valid(v));
    ViewEntry *ve = get_view(c, v);
    SetEntry *se = get_set(c, s);
    if (!ve || !se) return;
    VkDescriptorImageInfo dii = { VK_NULL_HANDLE, ve->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkWriteDescriptorSet w = {};
    w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w.dstSet = se->set;
    w.dstBinding = binding;
    w.descriptorCount = 1u;
    w.descriptorType = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
    w.pImageInfo = &dii;
    vkUpdateDescriptorSets(c->device, 1u, &w, 0u, NULL);
}

/* ----------------------------------------------------------------------- */
/* RenderPass, Framebuffer & Pipelines                                     */
/* ----------------------------------------------------------------------- */

Pass pass_get(Ctx *c, const PassDesc *desc)
{
    if (!c || !desc || desc->att_count == 0u || desc->att_count > MU_VKM_MAX_ATTACHMENTS)
        return PASS_NULL;
    uint64_t h = hash_bytes(desc, sizeof(*desc), 0xB455u);
    uint64_t cached = 0u;
    if (mu_swiss_map_get(&c->pass_cache, h, &cached))
        return (Pass){ (mu_handle_t)cached };

    VkAttachmentDescription atts[MU_VKM_MAX_ATTACHMENTS] = {};
    for (uint32_t i = 0; i < desc->att_count; ++i) {
        const AttDesc *a = &desc->atts[i];
        atts[i].format = (VkFormat)a->format;
        atts[i].samples = to_sample_count(a->samples);
        atts[i].loadOp = (VkAttachmentLoadOp)a->load_op;
        atts[i].storeOp = (VkAttachmentStoreOp)a->store_op;
        atts[i].stencilLoadOp = (VkAttachmentLoadOp)a->stencil_load;
        atts[i].stencilStoreOp = (VkAttachmentStoreOp)a->stencil_store;
        atts[i].initialLayout = (VkImageLayout)a->initial_layout;
        atts[i].finalLayout = (VkImageLayout)a->final_layout;
    }

    uint32_t sp_count = desc->subpass_count ? desc->subpass_count : 1u;
    VkSubpassDescription sps[MU_VKM_MAX_SUBPASSES] = {};
    VkAttachmentReference col_refs[MU_VKM_MAX_SUBPASSES][MU_VKM_MAX_ATTACHMENTS] = {};
    VkAttachmentReference res_refs[MU_VKM_MAX_SUBPASSES][MU_VKM_MAX_ATTACHMENTS] = {};
    VkAttachmentReference inp_refs[MU_VKM_MAX_SUBPASSES][MU_VKM_MAX_ATTACHMENTS] = {};
    VkAttachmentReference dep_refs[MU_VKM_MAX_SUBPASSES] = {};

    if (desc->subpass_count == 0u) {
        uint32_t cc = 0u;
        bool has_d = false;
        for (uint32_t i = 0; i < desc->att_count; ++i) {
            if (auto_aspect(desc->atts[i].format) & VK_IMAGE_ASPECT_DEPTH_BIT) {
                dep_refs[0] = { i, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
                has_d = true;
            } else {
                col_refs[0][cc++] = { i, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
            }
        }
        sps[0].pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sps[0].colorAttachmentCount = cc;
        sps[0].pColorAttachments = cc ? col_refs[0] : NULL;
        sps[0].pDepthStencilAttachment = has_d ? &dep_refs[0] : NULL;
    } else {
        for (uint32_t s = 0; s < sp_count; ++s) {
            const SubpassDesc *sd = &desc->subpasses[s];
            for (uint32_t i = 0; i < sd->color_count; ++i) {
                col_refs[s][i] = { sd->color_atts[i], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
                if (sd->has_resolve)
                    res_refs[s][i] = { sd->resolve_atts[i], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
            }
            for (uint32_t i = 0; i < sd->input_count; ++i)
                inp_refs[s][i] = { sd->input_atts[i], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };

            sps[s].pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            sps[s].colorAttachmentCount = sd->color_count;
            sps[s].pColorAttachments = sd->color_count ? col_refs[s] : NULL;
            sps[s].pResolveAttachments = (sd->color_count && sd->has_resolve) ? res_refs[s] : NULL;
            sps[s].inputAttachmentCount = sd->input_count;
            sps[s].pInputAttachments = sd->input_count ? inp_refs[s] : NULL;
            if (sd->depth_att != MU_VKM_ATT_UNUSED) {
                dep_refs[s] = { sd->depth_att, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
                sps[s].pDepthStencilAttachment = &dep_refs[s];
            }
        }
    }

    VkSubpassDependency deps[MU_VKM_MAX_SUBPASS_DEPS] = {};
    for (uint32_t i = 0; i < desc->dep_count; ++i) {
        const SubpassDepDesc *d = &desc->deps[i];
        deps[i].srcSubpass = d->src_subpass;
        deps[i].dstSubpass = d->dst_subpass;
        deps[i].srcStageMask = d->src_stage;
        deps[i].dstStageMask = d->dst_stage;
        deps[i].srcAccessMask = d->src_access;
        deps[i].dstAccessMask = d->dst_access;
        deps[i].dependencyFlags = d->flags;
    }

    VkRenderPassCreateInfo rpci = {};
    rpci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rpci.attachmentCount = desc->att_count;
    rpci.pAttachments = atts;
    rpci.subpassCount = sp_count;
    rpci.pSubpasses = sps;
    rpci.dependencyCount = desc->dep_count;
    rpci.pDependencies = desc->dep_count ? deps : NULL;

    VkRenderPass rp = VK_NULL_HANDLE;
    if (vkCreateRenderPass(c->device, &rpci, NULL, &rp) != VK_SUCCESS)
        return PASS_NULL;

    PassEntry pe = { rp, h };
    mu_handle_t handle = mu_handle_pool_alloc(&c->passes, &pe);
    mu_swiss_map_set(&c->pass_cache, h, (uint64_t)handle);
    return (Pass){ handle };
}

Fb fb_get(Ctx *c, Pass pass, const ImgView *atts, uint32_t count,
          uint32_t w, uint32_t h, uint32_t layers)
{
    if (!c || !pass_valid(pass) || !atts || count == 0u || count > MU_VKM_MAX_ATTACHMENTS)
        return FB_NULL;
    uint64_t key_data[MU_VKM_MAX_ATTACHMENTS + 5];
    uint32_t k = 0u;
    key_data[k++] = pass.h;
    key_data[k++] = ((uint64_t)w << 32) | h;
    key_data[k++] = ((uint64_t)layers << 32) | count;
    bool uses_swap = false;
    VkImageView vk_atts[MU_VKM_MAX_ATTACHMENTS];
    for (uint32_t i = 0; i < count; ++i) {
        ViewEntry *ve = get_view(c, atts[i]);
        if (!ve) return FB_NULL;
        vk_atts[i] = ve->view;
        key_data[k++] = atts[i].h;
        if (ve->is_swapchain) uses_swap = true;
    }
    key_data[k++] = uses_swap ? c->swap_gen : 0u;
    uint64_t hash = hash_bytes(key_data, (size_t)k * sizeof(uint64_t), 0xFB00u);

    uint64_t cached = 0u;
    if (mu_swiss_map_get(&c->fb_cache, hash, &cached))
        return (Fb){ (mu_handle_t)cached };

    VkFramebufferCreateInfo fbci = {};
    fbci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    fbci.renderPass = vkm__pass_vk(c, pass);
    fbci.attachmentCount = count;
    fbci.pAttachments = vk_atts;
    fbci.width = w;
    fbci.height = h;
    fbci.layers = layers ? layers : 1u;

    VkFramebuffer fb = VK_NULL_HANDLE;
    if (vkCreateFramebuffer(c->device, &fbci, NULL, &fb) != VK_SUCCESS)
        return FB_NULL;

    FbEntry fe = { fb, hash, w, h, c->swap_gen, uses_swap };
    mu_handle_t handle = mu_handle_pool_alloc(&c->fbs, &fe);
    mu_swiss_map_set(&c->fb_cache, hash, (uint64_t)handle);
    return (Fb){ handle };
}

Shader shader_create(Ctx *c, const void *spv, size_t bytes)
{
    if (!c || !spv || bytes == 0u || (bytes & 3u) != 0u) return SHADER_NULL;
    VkShaderModuleCreateInfo ci = {};
    ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    ci.codeSize = bytes;
    ci.pCode = (const uint32_t *)spv;
    VkShaderModule mod = VK_NULL_HANDLE;
    if (vkCreateShaderModule(c->device, &ci, NULL, &mod) != VK_SUCCESS)
        return SHADER_NULL;
    return (Shader){ mod };
}

void shader_destroy(Ctx *c, Shader sh)
{
    if (c && shader_valid(sh))
        vkDestroyShaderModule(c->device, sh.mod, NULL);
}

static void fill_vertex_layout(const PipeDesc *d,
                               VkVertexInputBindingDescription *vbs, uint32_t *vb_n,
                               VkVertexInputAttributeDescription *vas, uint32_t *va_n)
{
    *vb_n = 0u;
    *va_n = 0u;
    switch (d->vertex_layout) {
    case VERTEX_LAYOUT_NONE:
        return;
    case VERTEX_LAYOUT_POS2_UV2_COL4:
        vbs[0] = { 0u, 20u, VK_VERTEX_INPUT_RATE_VERTEX }; *vb_n = 1u;
        vas[0] = { 0u, 0u, VK_FORMAT_R32G32_SFLOAT, 0u };
        vas[1] = { 1u, 0u, VK_FORMAT_R32G32_SFLOAT, 8u };
        vas[2] = { 2u, 0u, VK_FORMAT_R8G8B8A8_UNORM, 16u }; *va_n = 3u;
        return;
    case VERTEX_LAYOUT_POS3_UV2_COL4:
        vbs[0] = { 0u, 24u, VK_VERTEX_INPUT_RATE_VERTEX }; *vb_n = 1u;
        vas[0] = { 0u, 0u, VK_FORMAT_R32G32B32_SFLOAT, 0u };
        vas[1] = { 1u, 0u, VK_FORMAT_R32G32_SFLOAT, 12u };
        vas[2] = { 2u, 0u, VK_FORMAT_R8G8B8A8_UNORM, 20u }; *va_n = 3u;
        return;
    case VERTEX_LAYOUT_POS3_NORM3_UV2:
        vbs[0] = { 0u, 32u, VK_VERTEX_INPUT_RATE_VERTEX }; *vb_n = 1u;
        vas[0] = { 0u, 0u, VK_FORMAT_R32G32B32_SFLOAT, 0u };
        vas[1] = { 1u, 0u, VK_FORMAT_R32G32B32_SFLOAT, 12u };
        vas[2] = { 2u, 0u, VK_FORMAT_R32G32_SFLOAT, 24u }; *va_n = 3u;
        return;
    case VERTEX_LAYOUT_POS3_NORM3_TAN4_UV2:
        vbs[0] = { 0u, 48u, VK_VERTEX_INPUT_RATE_VERTEX }; *vb_n = 1u;
        vas[0] = { 0u, 0u, VK_FORMAT_R32G32B32_SFLOAT, 0u };
        vas[1] = { 1u, 0u, VK_FORMAT_R32G32B32_SFLOAT, 12u };
        vas[2] = { 2u, 0u, VK_FORMAT_R32G32B32A32_SFLOAT, 24u };
        vas[3] = { 3u, 0u, VK_FORMAT_R32G32_SFLOAT, 40u }; *va_n = 4u;
        return;
    case VERTEX_LAYOUT_CUSTOM:
        for (uint32_t i = 0; i < d->vb_count; ++i)
            vbs[i] = { d->vbs[i].binding, d->vbs[i].stride,
                       d->vbs[i].per_instance ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX };
        for (uint32_t i = 0; i < d->va_count; ++i)
            vas[i] = { d->vas[i].location, d->vas[i].binding, (VkFormat)d->vas[i].format, d->vas[i].offset };
        *vb_n = d->vb_count;
        *va_n = d->va_count;
        return;
    }
}

Pipe pipe_create(Ctx *c, const PipeDesc *desc)
{
    if (!c || !desc || !shader_valid(desc->vs) || !shader_valid(desc->fs) || !pass_valid(desc->pass))
        return PIPE_NULL;

    VkPipelineShaderStageCreateInfo stages[2] = {};
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = desc->vs.mod;
    stages[0].pName = desc->vs_entry ? desc->vs_entry : "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = desc->fs.mod;
    stages[1].pName = desc->fs_entry ? desc->fs_entry : "main";

    VkVertexInputBindingDescription vbs[MU_VKM_MAX_VERTEX_BINDINGS] = {};
    VkVertexInputAttributeDescription vas[MU_VKM_MAX_VERTEX_ATTRS] = {};
    uint32_t vb_n = 0u, va_n = 0u;
    fill_vertex_layout(desc, vbs, &vb_n, vas, &va_n);

    VkPipelineVertexInputStateCreateInfo vis = {};
    vis.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vis.vertexBindingDescriptionCount = vb_n;
    vis.pVertexBindingDescriptions = vb_n ? vbs : NULL;
    vis.vertexAttributeDescriptionCount = va_n;
    vis.pVertexAttributeDescriptions = va_n ? vas : NULL;

    VkPipelineInputAssemblyStateCreateInfo ias = {};
    ias.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ias.topology = (VkPrimitiveTopology)desc->topology;

    VkPipelineViewportStateCreateInfo vps = {};
    vps.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vps.viewportCount = 1u;
    vps.scissorCount = 1u;

    VkPipelineRasterizationStateCreateInfo rs = {};
    rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = (VkCullModeFlags)desc->cull;
    rs.frontFace = desc->front_cw ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms = {};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = to_sample_count(desc->samples);

    VkPipelineDepthStencilStateCreateInfo dss = {};
    dss.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    dss.depthTestEnable = desc->depth_test ? VK_TRUE : VK_FALSE;
    dss.depthWriteEnable = desc->depth_write ? VK_TRUE : VK_FALSE;
    dss.depthCompareOp = (desc->depth_op == 0) ? VK_COMPARE_OP_LESS_OR_EQUAL : (VkCompareOp)desc->depth_op;

    uint32_t cc = desc->color_count ? desc->color_count : 1u;
    VkPipelineColorBlendAttachmentState cbas[MU_VKM_MAX_ATTACHMENTS] = {};
    for (uint32_t i = 0; i < cc; ++i) {
        cbas[i].colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                 VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        switch (desc->blend) {
        case BLEND_ALPHA:
            cbas[i].blendEnable = VK_TRUE;
            cbas[i].srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            cbas[i].dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            cbas[i].colorBlendOp = VK_BLEND_OP_ADD;
            cbas[i].srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            cbas[i].dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            cbas[i].alphaBlendOp = VK_BLEND_OP_ADD;
            break;
        case BLEND_PREMUL:
            cbas[i].blendEnable = VK_TRUE;
            cbas[i].srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
            cbas[i].dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            cbas[i].colorBlendOp = VK_BLEND_OP_ADD;
            cbas[i].srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            cbas[i].dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            cbas[i].alphaBlendOp = VK_BLEND_OP_ADD;
            break;
        case BLEND_ADD:
            cbas[i].blendEnable = VK_TRUE;
            cbas[i].srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            cbas[i].dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
            cbas[i].colorBlendOp = VK_BLEND_OP_ADD;
            cbas[i].srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            cbas[i].dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            cbas[i].alphaBlendOp = VK_BLEND_OP_ADD;
            break;
        default:
            cbas[i].blendEnable = VK_FALSE;
            break;
        }
    }

    VkPipelineColorBlendStateCreateInfo cbs = {};
    cbs.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cbs.attachmentCount = cc;
    cbs.pAttachments = cbas;

    VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dyn_ci = {};
    dyn_ci.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dyn_ci.dynamicStateCount = 2u;
    dyn_ci.pDynamicStates = dyn;

    VkGraphicsPipelineCreateInfo gpci = {};
    gpci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    gpci.stageCount = 2u;
    gpci.pStages = stages;
    gpci.pVertexInputState = &vis;
    gpci.pInputAssemblyState = &ias;
    gpci.pViewportState = &vps;
    gpci.pRasterizationState = &rs;
    gpci.pMultisampleState = &ms;
    gpci.pDepthStencilState = &dss;
    gpci.pColorBlendState = &cbs;
    gpci.pDynamicState = &dyn_ci;
    gpci.layout = c->pipe_layout;
    gpci.renderPass = vkm__pass_vk(c, desc->pass);
    gpci.subpass = desc->subpass;

    VkPipeline pipe = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(c->device, c->pipe_cache, 1u, &gpci, NULL, &pipe) != VK_SUCCESS)
        return PIPE_NULL;

    VkShaderStageFlags pstages = 0u;
    if (desc->push_vert) pstages |= VK_SHADER_STAGE_VERTEX_BIT;
    if (desc->push_frag) pstages |= VK_SHADER_STAGE_FRAGMENT_BIT;
    PipeEntry pe = { pipe, pstages };
    return (Pipe){ mu_handle_pool_alloc(&c->pipes, &pe) };
}

uint32_t pipe_warm(Ctx *c, const PipeDesc *descs, uint32_t count)
{
    uint32_t ok = 0u;
    for (uint32_t i = 0; i < count; ++i) {
        if (pipe_valid(pipe_create(c, &descs[i]))) ++ok;
    }
    return ok;
}

void pipe_destroy(Ctx *c, Pipe p)
{
    if (!c || !pipe_valid(p)) return;
    PipeEntry *e = get_pipe(c, p);
    if (!e) return;
    DestroyRec rec = {};
    rec.kind = DESTROY_PIPE;
    rec.handle = p.h;
    rec.pipe = e->pipe;
    mu_handle_pool_free(&c->pipes, p.h);
    defer_push(c, &rec);
}

/* ----------------------------------------------------------------------- */
/* Frame loop                                                              */
/* ----------------------------------------------------------------------- */

GpuStatus frame_begin(Ctx *c)
{
    if (!c || !c->initialized || c->in_frame) return GPU_ERR_ARGS;
    uint32_t fi = c->frame_index % MU_VKM_FRAMES_IN_FLIGHT;
    FrameSlot *slot = &c->frames[fi];

    if (slot->submitted) {
#if MU_VKM_PROFILE
        double w0 = vkm__now_ms();
#endif
        VkResult wr = vkWaitForFences(c->device, 1u, &slot->fence, VK_TRUE, UINT64_MAX);
        if (wr != VK_SUCCESS) return GPU_ERR_LOST;
#if MU_VKM_PROFILE
        if (c->prof) {
            double w_ms = vkm__now_ms() - w0;
            c->prof->last_wait_ms = w_ms;
            mu_stats_push(&c->prof->wait_stats, w_ms);

            /* Non-blocking GPU timestamp readback for the completed slot */
            VkmProf *pf = c->prof;
            if (pf->timestamps_supported && pf->q_count[fi] > 0u) {
                uint64_t res[MU_VKM_PROF_MAX_GPU_SPANS * 2u * 2u];
                VkResult qr = vkGetQueryPoolResults(
                    c->device, pf->qpools[fi], 0u, pf->q_count[fi],
                    sizeof(res), res, sizeof(uint64_t) * 2u,
                    VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
                if (qr == VK_SUCCESS) {
                    pf->last_span_count = pf->span_count[fi];
                    pf->last_gpu_valid = false;
                    pf->last_gpu_frame_ms = 0.0;
                    for (uint32_t s = 0; s < pf->span_count[fi]; ++s) {
                        uint32_t qb = pf->span_qbegin[fi][s];
                        uint32_t qe = pf->span_qend[fi][s];
                        uint64_t t0 = res[qb * 2u], av0 = res[qb * 2u + 1u];
                        uint64_t t1 = res[qe * 2u], av1 = res[qe * 2u + 1u];
                        memcpy(pf->last_spans[s].name, pf->span_names[fi][s], MU_VKM_PROF_SPAN_NAME_LEN);
                        if (av0 && av1 && t1 >= t0) {
                            double ms = (double)(t1 - t0) * (double)pf->timestamp_period_ns * 1e-6;
                            pf->last_spans[s].dur_ms = ms;
                            pf->last_spans[s].start_ticks = t0;
                            pf->last_spans[s].end_ticks = t1;
                            if (s == pf->frame_span_id[fi]) {
                                pf->last_gpu_frame_ms = ms;
                                pf->last_gpu_valid = true;
                            }
                        } else {
                            pf->last_spans[s].dur_ms = 0.0;
                            pf->last_spans[s].start_ticks = 0u;
                            pf->last_spans[s].end_ticks = 0u;
                        }
                    }
                }
            }
        }
#endif
        if (slot->seq > c->completed_seq) c->completed_seq = slot->seq;
        slot->submitted = false;
    }

    /* Reclaim GPU resources & reset transient Option D descriptors */
    c->last_reaped = mu_deferred_free_reap(&c->delete_queue, c->completed_seq);
#if MU_VKM_PROFILE
    if (c->prof) {
        c->prof->last_cnt = c->prof->cur_cnt;
        c->prof->last_cnt.deferred_reaped = c->last_reaped;
        c->prof->last_cnt.deferred_pending = c->delete_queue.count;
        c->prof->last_cnt.transient_sets_used = g_transient_counts[fi];
        memset(&c->prof->cur_cnt, 0, sizeof(c->prof->cur_cnt));
        c->prof->ubo_last = slot->ubo.head;
        c->prof->vbo_last = slot->vertex.head;
        c->prof->staging_last = slot->staging.head;
        c->prof->cpu_arena_last = mu_frame_arena_used(&c->cpu_arenas[fi]);
        if (slot->ubo.head > c->prof->ubo_peak) c->prof->ubo_peak = slot->ubo.head;
        if (slot->vertex.head > c->prof->vbo_peak) c->prof->vbo_peak = slot->vertex.head;
        if (slot->staging.head > c->prof->staging_peak) c->prof->staging_peak = slot->staging.head;
        if (c->prof->cpu_arena_last > c->prof->cpu_arena_peak) c->prof->cpu_arena_peak = c->prof->cpu_arena_last;
        c->prof->q_count[fi] = 0u;
        c->prof->span_count[fi] = 0u;
        c->prof->frame_span_id[fi] = UINT32_MAX;
        double now = vkm__now_ms();
        if (c->prof->frame_start_ms > 0.0) {
            double f_ms = now - c->prof->frame_start_ms;
            c->prof->last_frame_ms = f_ms;
            mu_stats_push(&c->prof->frame_stats, f_ms);
        }
        c->prof->frame_start_ms = now;
    }
#endif
    vkResetCommandPool(c->device, slot->cmd_pool, 0u);
    vkResetDescriptorPool(c->device, slot->desc_pool, 0u);
    for (uint32_t i = 0; i < g_transient_counts[fi]; ++i)
        mu_handle_pool_free(&c->sets, g_transient_sets[fi][i]);
    g_transient_counts[fi] = 0u;

    slot->ubo.head = 0u;
    slot->vertex.head = 0u;
    slot->staging.head = 0u;
    slot->has_uploads = false;
    slot->upload_open = false;
    mu_frame_arena_reset(&c->cpu_arenas[fi]);
    c->draw_vk_set = g_frame_draw_sets[fi];

    /* Swapchain acquire (if attached) */
    c->swap_acquired = false;
    if (c->swapchain != VK_NULL_HANDLE) {
        VkResult ar = vkAcquireNextImageKHR(c->device, c->swapchain, UINT64_MAX,
                                            slot->img_available, VK_NULL_HANDLE,
                                            &c->swap_image_index);
        if (ar == VK_ERROR_OUT_OF_DATE_KHR) return GPU_OUT_OF_DATE;
        if (ar != VK_SUCCESS && ar != VK_SUBOPTIMAL_KHR) return GPU_ERR_SWAPCHAIN;
        c->swap_acquired = true;
    }

    vkResetFences(c->device, 1u, &slot->fence);
    VkCommandBufferBeginInfo bi = {};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(slot->cmd_main, &bi) != VK_SUCCESS)
        return GPU_ERR_LOST;

    c->cmd.cb = slot->cmd_main;
    c->cmd.last_pipe = VK_NULL_HANDLE;
    c->cmd.in_pass = false;
    c->in_frame = true;
#if MU_VKM_PROFILE
    if (c->prof && c->prof->timestamps_supported) {
        c->cmd.fn->reset_query_pool(slot->cmd_main, c->prof->qpools[fi], 0u, MU_VKM_PROF_MAX_GPU_SPANS * 2u);
        c->prof->frame_span_id[fi] = prof_gpu_begin(&c->cmd, "frame");
    }
#endif
    return GPU_OK;
}

GpuStatus frame_end(Ctx *c)
{
    if (!c || !c->in_frame) return GPU_ERR_ARGS;
    if (c->cmd.in_pass) pass_end(&c->cmd);

    uint32_t fi = c->frame_index % MU_VKM_FRAMES_IN_FLIGHT;
    FrameSlot *slot = &c->frames[fi];

#if MU_VKM_PROFILE
    if (c->prof && c->prof->timestamps_supported && c->prof->frame_span_id[fi] != UINT32_MAX)
        prof_gpu_end(&c->cmd, c->prof->frame_span_id[fi]);
    double sub0 = vkm__now_ms();
#endif
    vkEndCommandBuffer(slot->cmd_main);
    VkCommandBuffer cbs[2];
    uint32_t cb_count = 0u;
    if (slot->upload_open) {
        vkEndCommandBuffer(slot->cmd_upload);
        slot->upload_open = false;
        cbs[cb_count++] = slot->cmd_upload;
    }
    cbs[cb_count++] = slot->cmd_main;

    VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo si = {};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = cb_count;
    si.pCommandBuffers = cbs;
    if (c->swap_acquired) {
        si.waitSemaphoreCount = 1u;
        si.pWaitSemaphores = &slot->img_available;
        si.pWaitDstStageMask = &wait_stage;
        si.signalSemaphoreCount = 1u;
        si.pSignalSemaphores = &c->render_finished[c->swap_image_index];
    }

    if (vkQueueSubmit(c->queue, 1u, &si, slot->fence) != VK_SUCCESS) {
        c->in_frame = false;
        return GPU_ERR_LOST;
    }
    slot->seq = ++c->next_seq;
    slot->submitted = true;
    c->in_frame = false;

    GpuStatus status = GPU_OK;
    if (c->swap_acquired) {
        VkPresentInfoKHR pi = {};
        pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
        pi.waitSemaphoreCount = 1u;
        pi.pWaitSemaphores = &c->render_finished[c->swap_image_index];
        pi.swapchainCount = 1u;
        pi.pSwapchains = &c->swapchain;
        pi.pImageIndices = &c->swap_image_index;
        VkResult pr = vkQueuePresentKHR(c->queue, &pi);
        if (pr == VK_ERROR_OUT_OF_DATE_KHR) status = GPU_OUT_OF_DATE;
        else if (pr == VK_SUBOPTIMAL_KHR) status = GPU_SUBOPTIMAL;
        else if (pr != VK_SUCCESS) status = GPU_ERR_SWAPCHAIN;
        c->swap_acquired = false;
    }

    ++c->frame_index;
    ++c->total_frames;
#if MU_VKM_PROFILE
    if (c->prof) {
        double s_ms = vkm__now_ms() - sub0;
        c->prof->last_submit_ms = s_ms;
        mu_stats_push(&c->prof->submit_stats, s_ms);
    }
#endif
    return status;
}

#if MU_VKM_PROFILE
/* ----------------------------------------------------------------------- */
/* Profiler & memory budget implementation                                 */
/* ----------------------------------------------------------------------- */

void vkm_prof__cnt_pass(Ctx *c)    { if (c && c->prof) ++c->prof->cur_cnt.pass_begins; }
void vkm_prof__cnt_subpass(Ctx *c) { if (c && c->prof) ++c->prof->cur_cnt.subpasses; }
void vkm_prof__cnt_pipe(Ctx *c, bool skipped) {
    if (!c || !c->prof) return;
    if (skipped) ++c->prof->cur_cnt.pipe_skips;
    else         ++c->prof->cur_cnt.pipe_binds;
}
void vkm_prof__cnt_set(Ctx *c)     { if (c && c->prof) ++c->prof->cur_cnt.set_binds; }
void vkm_prof__cnt_push(Ctx *c, uint32_t bytes) {
    if (c && c->prof) c->prof->cur_cnt.push_bytes += bytes;
}
void vkm_prof__cnt_draw(Ctx *c, uint32_t verts, uint32_t inst, bool indexed) {
    if (!c || !c->prof) return;
    ++c->prof->cur_cnt.draws;
    if (indexed) ++c->prof->cur_cnt.indexed_draws;
    c->prof->cur_cnt.tris += (verts / 3u) * (inst ? inst : 1u);
}
void vkm_prof__cnt_barrier(Ctx *c) { if (c && c->prof) ++c->prof->cur_cnt.barriers; }

uint32_t prof_gpu_begin(Cmd *cmd, const char *name)
{
    if (!cmd || !cmd->ctx || !cmd->ctx->prof || !cmd->ctx->in_frame) return UINT32_MAX;
    VkmProf *pf = cmd->ctx->prof;
    if (!pf->timestamps_supported) return UINT32_MAX;
    uint32_t fi = cmd->ctx->frame_index % MU_VKM_FRAMES_IN_FLIGHT;
    if (pf->span_count[fi] >= MU_VKM_PROF_MAX_GPU_SPANS ||
        pf->q_count[fi] + 2u > MU_VKM_PROF_MAX_GPU_SPANS * 2u)
        return UINT32_MAX;
    uint32_t sid = pf->span_count[fi]++;
    uint32_t qb  = pf->q_count[fi]++;
    uint32_t qe  = pf->q_count[fi]++;
    pf->span_qbegin[fi][sid] = qb;
    pf->span_qend[fi][sid]   = qe;
    const char *src = name ? name : "span";
    size_t len = strlen(src);
    if (len >= MU_VKM_PROF_SPAN_NAME_LEN) len = MU_VKM_PROF_SPAN_NAME_LEN - 1u;
    memcpy(pf->span_names[fi][sid], src, len);
    pf->span_names[fi][sid][len] = '\0';
    cmd->fn->write_timestamp(cmd->cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, pf->qpools[fi], qb);
    return sid;
}

void prof_gpu_end(Cmd *cmd, uint32_t span_id)
{
    if (!cmd || !cmd->ctx || !cmd->ctx->prof || span_id == UINT32_MAX) return;
    VkmProf *pf = cmd->ctx->prof;
    uint32_t fi = cmd->ctx->frame_index % MU_VKM_FRAMES_IN_FLIGHT;
    if (!pf->timestamps_supported || span_id >= pf->span_count[fi]) return;
    cmd->fn->write_timestamp(cmd->cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                             pf->qpools[fi], pf->span_qend[fi][span_id]);
}

static TimingPct fill_pct(const mu_stats *s, double last_ms)
{
    TimingPct t = {};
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

void prof_snapshot(const Ctx *c, ProfSnapshot *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->thermal_status = THERMAL_UNKNOWN;
    out->thermal_headroom = -1.0f;
    if (!c || !c->prof) return;
    const VkmProf *pf = c->prof;

    out->frame = c->total_frames;
    out->cpu_frame  = fill_pct(&pf->frame_stats,  pf->last_frame_ms);
    out->cpu_wait   = fill_pct(&pf->wait_stats,   pf->last_wait_ms);
    out->cpu_submit = fill_pct(&pf->submit_stats, pf->last_submit_ms);

    out->gpu_frame_ms = pf->last_gpu_frame_ms;
    out->gpu_timestamps_valid = pf->last_gpu_valid;
    out->gpu_span_count = pf->last_span_count;
    memcpy(out->gpu_spans, pf->last_spans, pf->last_span_count * sizeof(GpuSpan));

    out->counters = pf->last_cnt;
    uint32_t fi = c->frame_index % MU_VKM_FRAMES_IN_FLIGHT;
    out->ubo_ring     = { pf->ubo_last,       pf->ubo_peak,       c->frames[fi].ubo.cap };
    out->vbo_ring     = { pf->vbo_last,       pf->vbo_peak,       c->frames[fi].vertex.cap };
    out->staging_ring = { pf->staging_last,   pf->staging_peak,   c->frames[fi].staging.cap };
    out->cpu_arena    = { pf->cpu_arena_last, pf->cpu_arena_peak, c->cpu_arenas[fi].capacity };

    uint64_t total = 0u;
    for (uint32_t i = 0; i < MEM_CAT_COUNT; ++i) {
        out->mem.cat_bytes[i] = pf->mem_bytes[i];
        total += pf->mem_bytes[i];
    }
    out->mem.total_live_bytes = total;
    out->mem.cap_bytes = pf->mem_cap_bytes;
    out->mem.has_ext_budget = pf->has_ext_budget;
    out->mem.warn_pct = pf->warn_pct;
    out->mem.crit_pct = pf->crit_pct;

    if (c->vma) {
        VmaBudget budgets[VK_MAX_MEMORY_HEAPS];
        vmaGetHeapBudgets((VmaAllocator)c->vma, budgets);
        VkPhysicalDeviceMemoryProperties mp;
        vkGetPhysicalDeviceMemoryProperties(c->phys, &mp);
        uint64_t usage = 0u, bud = 0u;
        for (uint32_t h = 0; h < mp.memoryHeapCount; ++h) {
            if (mp.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
                usage += budgets[h].usage;
                bud   += budgets[h].budget;
            }
        }
        out->mem.heap_usage_bytes = usage;
        out->mem.heap_budget_bytes = bud;
    }

    uint64_t ref_usage = out->mem.total_live_bytes;
    uint64_t ref_budget = out->mem.cap_bytes ? out->mem.cap_bytes : out->mem.heap_budget_bytes;
    if (ref_budget > 0u) {
        uint64_t pct = (ref_usage * 100u) / ref_budget;
        if (pct >= pf->crit_pct)      out->mem.pressure = MEM_CRIT;
        else if (pct >= pf->warn_pct) out->mem.pressure = MEM_WARN;
        else                          out->mem.pressure = MEM_OK;
    }

    mu_alloc_stats_snapshot cs = mu_alloc_stats_get(&pf->cpu_alloc);
    out->mem.cpu_current_bytes = cs.current_bytes;
    out->mem.cpu_peak_bytes    = cs.peak_bytes;
    out->mem.cpu_alloc_count   = cs.current_allocations;

#if VKM_HAS_ANDROID_THERMAL
    if (pf->thermal_mgr) {
        AThermalStatus st = AThermal_getCurrentThermalStatus(pf->thermal_mgr);
        out->thermal_status = (st >= ATHERMAL_STATUS_NONE && st <= ATHERMAL_STATUS_SHUTDOWN)
                              ? (ThermalStatus)st : THERMAL_UNKNOWN;
#if __ANDROID_API__ >= 31
        out->thermal_headroom = AThermal_getThermalHeadroom(pf->thermal_mgr, 10);
#endif
    }
#endif
}

void prof_reset_stats(Ctx *c)
{
    if (!c || !c->prof) return;
    mu_stats_reset(&c->prof->frame_stats);
    mu_stats_reset(&c->prof->wait_stats);
    mu_stats_reset(&c->prof->submit_stats);
    c->prof->ubo_peak = c->prof->vbo_peak = c->prof->staging_peak = c->prof->cpu_arena_peak = 0u;
    mu_alloc_stats_reset_peak(&c->prof->cpu_alloc);
}

bool prof_log_summary(Ctx *c, double interval_sec)
{
    if (!c || !c->prof) return false;
    double now = vkm__now_ms();
    if (interval_sec > 0.0 && (now - c->prof->last_log_ms) < interval_sec * 1000.0)
        return false;
    c->prof->last_log_ms = now;

    ProfSnapshot s;
    prof_snapshot(c, &s);
    const char *pstr = (s.mem.pressure == MEM_CRIT) ? "CRIT" :
                       (s.mem.pressure == MEM_WARN) ? "WARN" : "OK";
    double mb = 1024.0 * 1024.0;
    uint64_t cap = s.mem.cap_bytes ? s.mem.cap_bytes : s.mem.heap_budget_bytes;
    char line[320];
    snprintf(line, sizeof(line),
             "[prof] f=%llu | cpu p50=%.2f p99=%.2fms (wait=%.2f sub=%.2f) | gpu=%.2fms | "
             "draws=%u skip=%u tris=%u | mem=%.1f/%.0fMB (lazy=%.1fMB) [%s] | th=%d(hr=%.2f)",
             (unsigned long long)s.frame,
             s.cpu_frame.p50_ms, s.cpu_frame.p99_ms,
             s.cpu_wait.last_ms, s.cpu_submit.last_ms,
             s.gpu_frame_ms,
             s.counters.draws, s.counters.pipe_skips, s.counters.tris,
             (double)s.mem.total_live_bytes / mb,
             (double)cap / mb,
             (double)s.mem.cat_bytes[MEM_CAT_TRANSIENT_LAZY] / mb,
             pstr, (int)s.thermal_status, (double)s.thermal_headroom);
#if defined(__ANDROID__)
    __android_log_print(ANDROID_LOG_INFO, "mu_vk_mobile", "%s", line);
#else
    printf("%s\n", line);
#endif
    return true;
}

bool prof_export_chrome_trace(const Ctx *c, const char *path)
{
    if (!c || !c->prof || !path) return false;
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    fprintf(fp, "{\"traceEvents\":[\n");
    bool first = true;

    /* GPU spans (tid=0) */
    const VkmProf *pf = c->prof;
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

    /* CPU mu_profile trace ring events (tid=1) */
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

void *prof_cpu_alloc(Ctx *c, size_t bytes)
{
    if (!c || !c->prof) return MU_MALLOC(bytes);
    return mu_alloc_stats_alloc(&c->prof->cpu_alloc, bytes);
}

void *prof_cpu_realloc(Ctx *c, void *ptr, size_t bytes)
{
    if (!c || !c->prof) return MU_REALLOC(ptr, bytes);
    return mu_alloc_stats_realloc(&c->prof->cpu_alloc, ptr, bytes);
}

void prof_cpu_free(Ctx *c, void *ptr)
{
    if (!c || !c->prof) { MU_FREE(ptr); return; }
    mu_alloc_stats_free(&c->prof->cpu_alloc, ptr);
}
#endif /* MU_VKM_PROFILE */

} /* extern "C" */
