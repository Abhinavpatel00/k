/*
 * mu_vk.h -- thin Vulkan 1.3 bindless renderer layer over mu (pass 7).
 *
 * Declarations + static inline hot recording helpers. The implementation is
 * C11 (mu_vk_impl.c); VMA is isolated behind a C shim in mu_vk_vma.cpp. VMA
 * and volk are never visible here.
 *
 * Architecture (pass 7, locked):
 *   - Modern PC Vulkan 1.3 (RDNA2+ / RTX 20+ / Arc): BDA default-on, sync2,
 *     dynamic rendering, timeline semaphores, scalar block layout, MDI count.
 *   - Fully transparent stack-allocated `Ctx`; single-threaded recording.
 *   - Zero hidden view cache: explicit `ImageView` owns VkImageView + SRV/UAV
 *     slots. `image_create` optionally outputs a default full-range view.
 *   - 1 global UPDATE_AFTER_BIND | UPDATE_UNUSED_WHILE_PENDING | PARTIALLY_BOUND
 *     set with write-once slots until retired (100% spec-legal streaming via
 *     new slot + material buffer patch + deferred old image/view destroy).
 *   - Pulled vertices via BDA/SSBO only (including 2D/UI); 128 B push constants;
 *     no hardware vertex streams; no hardware mesh shaders.
 *   - Single graphics+compute queue for v1; prologue CB (uploads) + main CB
 *     (resettable on frame_abort); zero-copy staging_alloc + *_staged uploads.
 *   - `pass_begin` auto-sets full-area viewport (negative-Y flip) and scissor.
 *   - `Status` renamed to `GpuStatus` to avoid X11/Xlib.h macro clash.
 *   - Zero-branch release hot path (debug asserts contracts) via static inline
 *     dispatch helpers backed by `CmdFnTable` (volk-compatible, no -lvulkan).
 */
#ifndef MU_VK_H
#define MU_VK_H

#include "../external/mu_lib/mu.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(MU_VK_IMPLEMENTATION) && !defined(VK_NO_PROTOTYPES)
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan_core.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ----------------------------------------------------------------------- */
/* Compile-time defaults (override with #define before including)          */
/* ----------------------------------------------------------------------- */

#ifndef MU_VK_PROFILE
#if defined(NDEBUG)
#define MU_VK_PROFILE 0
#else
#define MU_VK_PROFILE 1
#endif
#endif

#ifndef MU_VK_MAX_COLOR_ATTACHMENTS
#define MU_VK_MAX_COLOR_ATTACHMENTS 8u
#endif
#ifndef MU_VK_PUSH_BYTES
#define MU_VK_PUSH_BYTES 128u /* spec-guaranteed minimum */
#endif
#ifndef MU_VK_FRAMES_IN_FLIGHT
#define MU_VK_FRAMES_IN_FLIGHT 3u
#endif
#ifndef MU_VK_MAX_SWAPCHAIN_IMAGES
#define MU_VK_MAX_SWAPCHAIN_IMAGES 8u
#endif
#ifndef MU_VK_DELETE_QUEUE_CAPACITY
#define MU_VK_DELETE_QUEUE_CAPACITY 1024u
#endif
#ifndef MU_VK_MAX_RETIRE_RECORDS
#define MU_VK_MAX_RETIRE_RECORDS 1024u
#endif
#ifndef MU_VK_MAX_IMAGE_SLOTS
#define MU_VK_MAX_IMAGE_SLOTS 65536u /* SRV heap */
#endif
#ifndef MU_VK_MAX_STORAGE_IMAGE_SLOTS
#define MU_VK_MAX_STORAGE_IMAGE_SLOTS 16384u /* UAV heap */
#endif
#ifndef MU_VK_MAX_SAMPLERS
#define MU_VK_MAX_SAMPLERS 64u
#endif
#ifndef MU_VK_BINDLESS_FLUSH_BATCH
#define MU_VK_BINDLESS_FLUSH_BATCH 1024u /* chunked vkUpdateDescriptorSets scratch */
#endif
#ifndef MU_VK_MAX_PENDING_UPLOADS
#define MU_VK_MAX_PENDING_UPLOADS 1024u
#endif
#ifndef MU_VK_RING_UNIFORM_DEFAULT_BYTES
#define MU_VK_RING_UNIFORM_DEFAULT_BYTES (256u * 1024u)
#endif
#ifndef MU_VK_RING_VERTEX_DEFAULT_BYTES
#define MU_VK_RING_VERTEX_DEFAULT_BYTES (12u * 1024u * 1024u)
#endif
#ifndef MU_VK_RING_STAGING_DEFAULT_BYTES
#define MU_VK_RING_STAGING_DEFAULT_BYTES (24u * 1024u * 1024u)
#endif

#define MU_VK_SLOT_NONE UINT32_MAX
#define MU_VK_NO_QUEUE_FAMILY UINT32_MAX

/* Root descriptor set & binding indices:
 *   set 0 (MU_VK_SET_BINDLESS):  UPDATE_AFTER_BIND | UPDATE_UNUSED_WHILE_PENDING | PARTIALLY_BOUND
 *   set 1 (MU_VK_SET_FRAME_UBO): UNIFORM_BUFFER_DYNAMIC pointing at rings.uniform */
#define MU_VK_SET_BINDLESS          0u
#define MU_VK_SET_FRAME_UBO         1u
#define MU_VK_BINDING_SAMPLED_IMAGE 0u /* set 0, aliased: 2D / 2DArray / Cube / 3D / shadow */
#define MU_VK_BINDING_STORAGE_IMAGE 1u /* set 0, aliased: RW2D / RW2DArray / RW3D */
#define MU_VK_BINDING_SAMPLER       2u /* set 0 */
#define MU_VK_BINDING_FRAME_UBO     0u /* set 1, UNIFORM_BUFFER_DYNAMIC */

/* ----------------------------------------------------------------------- */
/* Layer-owned enums                                                       */
/* ----------------------------------------------------------------------- */

/* Values mirror Vulkan directly; no conversion is needed. */
typedef enum Aspect {
    ASPECT_COLOR   = VK_IMAGE_ASPECT_COLOR_BIT,
    ASPECT_DEPTH   = VK_IMAGE_ASPECT_DEPTH_BIT,
    ASPECT_STENCIL = VK_IMAGE_ASPECT_STENCIL_BIT
} Aspect;

typedef enum Format {
    FORMAT_UNDEFINED            = VK_FORMAT_UNDEFINED,
    FORMAT_R8_UNORM             = VK_FORMAT_R8_UNORM,
    FORMAT_R8G8_UNORM           = VK_FORMAT_R8G8_UNORM,
    FORMAT_R8G8B8A8_UNORM       = VK_FORMAT_R8G8B8A8_UNORM,
    FORMAT_R8G8B8A8_SRGB        = VK_FORMAT_R8G8B8A8_SRGB,
    FORMAT_B8G8R8A8_UNORM       = VK_FORMAT_B8G8R8A8_UNORM,
    FORMAT_B8G8R8A8_SRGB        = VK_FORMAT_B8G8R8A8_SRGB,
    FORMAT_R10G10B10A2_UNORM    = VK_FORMAT_A2B10G10R10_UNORM_PACK32,
    FORMAT_B10G11R11_UFLOAT     = VK_FORMAT_B10G11R11_UFLOAT_PACK32,
    FORMAT_R16_SFLOAT           = VK_FORMAT_R16_SFLOAT,
    FORMAT_R16G16_SFLOAT        = VK_FORMAT_R16G16_SFLOAT,
    FORMAT_R16G16B16A16_SFLOAT  = VK_FORMAT_R16G16B16A16_SFLOAT,
    FORMAT_R32_UINT             = VK_FORMAT_R32_UINT,
    FORMAT_R32_SINT             = VK_FORMAT_R32_SINT,
    FORMAT_R32_SFLOAT           = VK_FORMAT_R32_SFLOAT,
    FORMAT_R32G32_SFLOAT        = VK_FORMAT_R32G32_SFLOAT,
    FORMAT_R32G32B32_SFLOAT     = VK_FORMAT_R32G32B32_SFLOAT,
    FORMAT_R32G32B32A32_SFLOAT  = VK_FORMAT_R32G32B32A32_SFLOAT,
    FORMAT_D16_UNORM            = VK_FORMAT_D16_UNORM,
    FORMAT_D32_SFLOAT           = VK_FORMAT_D32_SFLOAT,
    FORMAT_D24_UNORM_S8_UINT    = VK_FORMAT_D24_UNORM_S8_UINT,
    FORMAT_D32_SFLOAT_S8_UINT   = VK_FORMAT_D32_SFLOAT_S8_UINT,
    FORMAT_S8_UINT              = VK_FORMAT_S8_UINT,
    /* Block-compressed formats (row_pitch_bytes -> block-aligned texels). */
    FORMAT_BC1_RGB_UNORM        = VK_FORMAT_BC1_RGB_UNORM_BLOCK,
    FORMAT_BC1_RGB_SRGB         = VK_FORMAT_BC1_RGB_SRGB_BLOCK,
    FORMAT_BC1_RGBA_UNORM       = VK_FORMAT_BC1_RGBA_UNORM_BLOCK,
    FORMAT_BC1_RGBA_SRGB        = VK_FORMAT_BC1_RGBA_SRGB_BLOCK,
    FORMAT_BC3_UNORM            = VK_FORMAT_BC3_UNORM_BLOCK,
    FORMAT_BC3_SRGB             = VK_FORMAT_BC3_SRGB_BLOCK,
    FORMAT_BC4_UNORM            = VK_FORMAT_BC4_UNORM_BLOCK,
    FORMAT_BC4_SNORM            = VK_FORMAT_BC4_SNORM_BLOCK,
    FORMAT_BC5_UNORM            = VK_FORMAT_BC5_UNORM_BLOCK,
    FORMAT_BC5_SNORM            = VK_FORMAT_BC5_SNORM_BLOCK,
    FORMAT_BC6H_UFLOAT          = VK_FORMAT_BC6H_UFLOAT_BLOCK,
    FORMAT_BC6H_SFLOAT          = VK_FORMAT_BC6H_SFLOAT_BLOCK,
    FORMAT_BC7_UNORM            = VK_FORMAT_BC7_UNORM_BLOCK,
    FORMAT_BC7_SRGB             = VK_FORMAT_BC7_SRGB_BLOCK
} Format;

typedef enum ImageLayout {
    LAYOUT_UNDEFINED                      = VK_IMAGE_LAYOUT_UNDEFINED,
    LAYOUT_COLOR_ATTACHMENT_OPTIMAL       = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
    LAYOUT_DEPTH_ATTACHMENT_OPTIMAL       = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
    LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL =
        VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
    LAYOUT_SHADER_READ_ONLY_OPTIMAL       = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
    LAYOUT_TRANSFER_SRC_OPTIMAL           = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
    LAYOUT_TRANSFER_DST_OPTIMAL           = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
    LAYOUT_PRESENT_SRC_KHR                = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
    LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL =
        VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
    LAYOUT_GENERAL                        = VK_IMAGE_LAYOUT_GENERAL
} ImageLayout;

typedef enum ImageViewType {
    VIEW_TYPE_1D         = VK_IMAGE_VIEW_TYPE_1D,
    VIEW_TYPE_2D         = VK_IMAGE_VIEW_TYPE_2D,
    VIEW_TYPE_3D         = VK_IMAGE_VIEW_TYPE_3D,
    VIEW_TYPE_CUBE       = VK_IMAGE_VIEW_TYPE_CUBE,
    VIEW_TYPE_1D_ARRAY   = VK_IMAGE_VIEW_TYPE_1D_ARRAY,
    VIEW_TYPE_2D_ARRAY   = VK_IMAGE_VIEW_TYPE_2D_ARRAY,
    VIEW_TYPE_CUBE_ARRAY = VK_IMAGE_VIEW_TYPE_CUBE_ARRAY
} ImageViewType;

typedef enum ImageCreateFlags {
    IMAGE_CREATE_NONE                = 0,
    IMAGE_CREATE_MUTABLE_FORMAT      = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
    IMAGE_CREATE_CUBE_COMPATIBLE     = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT,
    IMAGE_CREATE_2D_ARRAY_COMPATIBLE = VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT
} ImageCreateFlags;

typedef enum DeviceType {
    DEVICE_TYPE_OTHER      = VK_PHYSICAL_DEVICE_TYPE_OTHER,
    DEVICE_TYPE_INTEGRATED = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU,
    DEVICE_TYPE_DISCRETE   = VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU,
    DEVICE_TYPE_VIRTUAL    = VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU,
    DEVICE_TYPE_CPU        = VK_PHYSICAL_DEVICE_TYPE_CPU
} DeviceType;

typedef enum BufferUsage {
    BUFFER_USAGE_INDEX                 = VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
    BUFFER_USAGE_UNIFORM               = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
    BUFFER_USAGE_STORAGE               = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
    BUFFER_USAGE_INDIRECT              = VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
    BUFFER_USAGE_TRANSFER_SRC          = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
    BUFFER_USAGE_TRANSFER_DST          = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
    BUFFER_USAGE_SHADER_DEVICE_ADDRESS = VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT
} BufferUsage;

typedef enum ImageUsage {
    IMAGE_USAGE_SAMPLED          = VK_IMAGE_USAGE_SAMPLED_BIT,
    IMAGE_USAGE_COLOR_ATTACHMENT = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
    IMAGE_USAGE_DEPTH_ATTACHMENT = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
    IMAGE_USAGE_TRANSFER_SRC     = VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
    IMAGE_USAGE_TRANSFER_DST     = VK_IMAGE_USAGE_TRANSFER_DST_BIT,
    IMAGE_USAGE_STORAGE          = VK_IMAGE_USAGE_STORAGE_BIT
} ImageUsage;

/* Layer-owned sync2 barrier flags, converted once in cmd_barrier. Zero = none. */
typedef enum Stage {
    STAGE_NONE                    = 0,
    STAGE_DRAW_INDIRECT           = 1u << 0,
    STAGE_VERTEX_INPUT            = 1u << 1,
    STAGE_VERTEX_SHADER           = 1u << 2,
    STAGE_FRAGMENT_SHADER         = 1u << 3,
    STAGE_PRE_RASTERIZATION       = 1u << 4,
    STAGE_EARLY_FRAGMENT_TESTS    = 1u << 5,
    STAGE_LATE_FRAGMENT_TESTS     = 1u << 6,
    STAGE_COLOR_ATTACHMENT_OUTPUT = 1u << 7,
    STAGE_COMPUTE_SHADER          = 1u << 8,
    STAGE_TRANSFER                = 1u << 9,
    STAGE_COPY                    = 1u << 10,
    STAGE_BLIT                    = 1u << 11,
    STAGE_RESOLVE                 = 1u << 12,
    STAGE_CLEAR                   = 1u << 13,
    STAGE_HOST                    = 1u << 14,
    STAGE_ALL_GRAPHICS            = 1u << 15,
    STAGE_ALL_COMMANDS            = 1u << 16
} Stage;

typedef enum Access {
    ACCESS_NONE                           = 0,
    ACCESS_INDIRECT_COMMAND_READ          = 1u << 0,
    ACCESS_INDEX_READ                     = 1u << 1,
    ACCESS_UNIFORM_READ                   = 1u << 2,
    ACCESS_SHADER_READ                    = 1u << 3,
    ACCESS_SHADER_SAMPLED_READ            = 1u << 4,
    ACCESS_SHADER_STORAGE_READ            = 1u << 5,
    ACCESS_SHADER_WRITE                   = 1u << 6,
    ACCESS_SHADER_STORAGE_WRITE           = 1u << 7,
    ACCESS_COLOR_ATTACHMENT_READ          = 1u << 8,
    ACCESS_COLOR_ATTACHMENT_WRITE         = 1u << 9,
    ACCESS_DEPTH_STENCIL_ATTACHMENT_READ  = 1u << 10,
    ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE = 1u << 11,
    ACCESS_TRANSFER_READ                  = 1u << 12,
    ACCESS_TRANSFER_WRITE                 = 1u << 13,
    ACCESS_HOST_READ                      = 1u << 14,
    ACCESS_HOST_WRITE                     = 1u << 15
} Access;

/* Zero-default enums: converted once at create/pass/state setup. */
typedef enum GpuStatus {
    STATUS_OK = 0,
    STATUS_RING_FULL,
    STATUS_OUT_OF_DATE,
    STATUS_SUBOPTIMAL,
    STATUS_SLOT_FULL,
    STATUS_NOT_READY,
    STATUS_TIMEOUT,
    STATUS_SURFACE_LOST,
    STATUS_DEVICE_LOST,
    STATUS_BAD_PARAM,
    STATUS_BAD_STATE,
    STATUS_UNSUPPORTED,
    STATUS_ERROR
} GpuStatus;

typedef enum MemoryUsage { /* 0 = device-local VRAM */
    MEM_DEVICE_LOCAL = 0,
    MEM_HOST_UPLOAD,   /* sequential-write WC / ReBAR */
    MEM_HOST_READBACK  /* host-cached random read */
} MemoryUsage;

typedef enum LoadOp { /* 0 = clear */
    LOAD_OP_CLEAR = 0,
    LOAD_OP_LOAD,
    LOAD_OP_DONT_CARE
} LoadOp;

typedef enum StoreOp { /* 0 = store */
    STORE_OP_STORE = 0,
    STORE_OP_DONT_CARE
} StoreOp;

typedef enum ResolveMode { /* 0 = none */
    RESOLVE_NONE = 0,
    RESOLVE_AVERAGE,
    RESOLVE_MIN,
    RESOLVE_MAX
} ResolveMode;

typedef enum PrimitiveTopology { /* 0 = triangles */
    TOPOLOGY_TRIANGLES = 0,
    TOPOLOGY_TRIANGLE_STRIP,
    TOPOLOGY_LINES,
    TOPOLOGY_LINE_STRIP,
    TOPOLOGY_POINTS
} PrimitiveTopology;

typedef enum TopologyClass { /* 0 = triangles (Pipeline compatibility anchor) */
    TOPOLOGY_CLASS_TRIANGLE = 0,
    TOPOLOGY_CLASS_LINE,
    TOPOLOGY_CLASS_POINT
} TopologyClass;

typedef enum CullMode { /* 0 = back-face culling */
    CULL_BACK = 0,
    CULL_FRONT,
    CULL_NONE,
    CULL_FRONT_AND_BACK
} CullMode;

typedef enum FrontFace { /* 0 = counter-clockwise (matches negative viewport height) */
    FRONT_CCW = 0,
    FRONT_CW
} FrontFace;

typedef enum CompareOp { /* 0 = GREATER (reverse-Z) */
    COMPARE_GREATER = 0,
    COMPARE_LESS,
    COMPARE_GEQUAL,
    COMPARE_LEQUAL,
    COMPARE_EQUAL,
    COMPARE_NOT_EQUAL,
    COMPARE_ALWAYS,
    COMPARE_NEVER
} CompareOp;

typedef enum StencilOp { /* 0 = keep */
    STENCIL_KEEP = 0,
    STENCIL_ZERO,
    STENCIL_REPLACE,
    STENCIL_INCR_CLAMP,
    STENCIL_DECR_CLAMP,
    STENCIL_INVERT,
    STENCIL_INCR_WRAP,
    STENCIL_DECR_WRAP
} StencilOp;

typedef enum PolygonMode { /* 0 = fill */
    POLYGON_FILL = 0,
    POLYGON_LINE,
    POLYGON_POINT
} PolygonMode;

typedef enum BlendPreset { /* 0 = blending disabled */
    BLEND_DISABLED = 0,
    BLEND_ALPHA,
    BLEND_PREMULTIPLIED,
    BLEND_ADDITIVE,
    BLEND_MULTIPLY,
    BLEND_CUSTOM /* explicit packed fields are authoritative */
} BlendPreset;

typedef enum BlendFactor {
    BLEND_FACTOR_ZERO                = VK_BLEND_FACTOR_ZERO,
    BLEND_FACTOR_ONE                 = VK_BLEND_FACTOR_ONE,
    BLEND_FACTOR_SRC_COLOR           = VK_BLEND_FACTOR_SRC_COLOR,
    BLEND_FACTOR_ONE_MINUS_SRC_COLOR = VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
    BLEND_FACTOR_DST_COLOR           = VK_BLEND_FACTOR_DST_COLOR,
    BLEND_FACTOR_ONE_MINUS_DST_COLOR = VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR,
    BLEND_FACTOR_SRC_ALPHA           = VK_BLEND_FACTOR_SRC_ALPHA,
    BLEND_FACTOR_ONE_MINUS_SRC_ALPHA = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA
} BlendFactor;

typedef enum BlendOp {
    BLEND_OP_ADD              = VK_BLEND_OP_ADD,
    BLEND_OP_SUBTRACT         = VK_BLEND_OP_SUBTRACT,
    BLEND_OP_REVERSE_SUBTRACT = VK_BLEND_OP_REVERSE_SUBTRACT,
    BLEND_OP_MIN              = VK_BLEND_OP_MIN,
    BLEND_OP_MAX              = VK_BLEND_OP_MAX
} BlendOp;

/*
 * Bit-packed per-attachment blend state (zero = BLEND_DISABLED):
 *   bits  0..2 : BlendPreset (3 bits)
 *   bit   3    : enable      (1 bit, used only when preset == BLEND_CUSTOM)
 *   bits  4..7 : src_color   (4 bits, BlendFactor)
 *   bits  8..11: dst_color   (4 bits, BlendFactor)
 *   bits 12..14: color_op    (3 bits, BlendOp)
 *   bits 15..18: src_alpha   (4 bits, BlendFactor)
 *   bits 19..22: dst_alpha   (4 bits, BlendFactor)
 *   bits 23..25: alpha_op    (3 bits, BlendOp)
 */
typedef uint64_t BlendPacked;

static inline BlendPacked blend_preset(BlendPreset preset) {
    return (BlendPacked)(preset & 0x7u);
}

static inline BlendPacked blend_custom(bool enable,
                                        BlendFactor src_color, BlendFactor dst_color,
                                        BlendOp color_op,
                                        BlendFactor src_alpha, BlendFactor dst_alpha,
                                        BlendOp alpha_op) {
    return (BlendPacked)(BLEND_CUSTOM & 0x7u)
         | ((BlendPacked)(enable ? 1u : 0u) << 3)
         | ((BlendPacked)(src_color & 0xFu) << 4)
         | ((BlendPacked)(dst_color & 0xFu) << 8)
         | ((BlendPacked)(color_op  & 0x7u) << 12)
         | ((BlendPacked)(src_alpha & 0xFu) << 15)
         | ((BlendPacked)(dst_alpha & 0xFu) << 19)
         | ((BlendPacked)(alpha_op  & 0x7u) << 23);
}

typedef enum ColorWriteDisable {
    COLOR_WRITE_DISABLE_NONE = 0,
    COLOR_WRITE_DISABLE_R    = 1u << 0,
    COLOR_WRITE_DISABLE_G    = 1u << 1,
    COLOR_WRITE_DISABLE_B    = 1u << 2,
    COLOR_WRITE_DISABLE_A    = 1u << 3,
    COLOR_WRITE_DISABLE_RGBA = 0xFu
} ColorWriteDisable;

typedef enum IndexType {
    INDEX_TYPE_UINT16 = 0,
    INDEX_TYPE_UINT32
} IndexType;

typedef enum PresentMode { /* 0 = mailbox requested, FIFO fallback */
    PRESENT_MODE_MAILBOX = 0,
    PRESENT_MODE_FIFO,
    PRESENT_MODE_FIFO_RELAXED,
    PRESENT_MODE_IMMEDIATE
} PresentMode;

/* Feature/extension request bits. EDS2 is core in Vulkan 1.3 (unconditional). */
enum {
    MU_VK_FEATURE_SYNCHRONIZATION2             = 1u << 0,
    MU_VK_FEATURE_DYNAMIC_RENDERING            = 1u << 1,
    MU_VK_FEATURE_TIMELINE_SEMAPHORE           = 1u << 2,
    MU_VK_FEATURE_BUFFER_DEVICE_ADDRESS        = 1u << 3,
    MU_VK_FEATURE_DESCRIPTOR_INDEXING          = 1u << 4,
    MU_VK_FEATURE_16BIT_STORAGE                = 1u << 5,
    MU_VK_FEATURE_FULL_DRAW_INDEX32            = 1u << 6,
    MU_VK_FEATURE_MAINTENANCE4                 = 1u << 7,
    MU_VK_FEATURE_MAINTENANCE5                 = 1u << 8, /* opt-in ext */
    MU_VK_FEATURE_SCALAR_BLOCK_LAYOUT          = 1u << 9,
    MU_VK_FEATURE_SHADER_INT64                 = 1u << 10,
    MU_VK_FEATURE_MULTI_DRAW_INDIRECT          = 1u << 11,
    MU_VK_FEATURE_DRAW_INDIRECT_FIRST_INSTANCE = 1u << 12,
    MU_VK_FEATURE_SHADER_DRAW_PARAMETERS       = 1u << 13,
    MU_VK_FEATURE_SAMPLER_ANISOTROPY           = 1u << 14,
    MU_VK_FEATURES_REQUIRED_DEFAULT =
        MU_VK_FEATURE_SYNCHRONIZATION2 |
        MU_VK_FEATURE_DYNAMIC_RENDERING |
        MU_VK_FEATURE_TIMELINE_SEMAPHORE |
        MU_VK_FEATURE_BUFFER_DEVICE_ADDRESS |
        MU_VK_FEATURE_DESCRIPTOR_INDEXING |
        MU_VK_FEATURE_SCALAR_BLOCK_LAYOUT |
        MU_VK_FEATURE_SHADER_INT64 |
        MU_VK_FEATURE_MULTI_DRAW_INDIRECT |
        MU_VK_FEATURE_DRAW_INDIRECT_FIRST_INSTANCE |
        MU_VK_FEATURE_SHADER_DRAW_PARAMETERS |
        MU_VK_FEATURE_SAMPLER_ANISOTROPY
};

enum {
    MU_VK_EXT_SWAPCHAIN                  = 1u << 0,
    MU_VK_EXT_PIPELINE_CREATION_FEEDBACK = 1u << 1,
    /* Paired with instance extension VK_EXT_surface_maintenance1. */
    MU_VK_EXT_SWAPCHAIN_MAINTENANCE1     = 1u << 2,
    /* Optional: EDS3 blend enable/equation, color write mask, polygon mode. */
    MU_VK_EXT_EXTENDED_DYNAMIC_STATE3    = 1u << 3
};

/* ----------------------------------------------------------------------- */
/* Handles                                                                 */
/* ----------------------------------------------------------------------- */

typedef struct Buffer     { mu_handle_t h; } Buffer;
typedef struct Image      { mu_handle_t h; } Image;
typedef struct ImageView { mu_handle_t h; } ImageView;
typedef struct Pipeline   { mu_handle_t h; } Pipeline;
typedef struct Shader     { mu_handle_t h; } Shader;
typedef struct Sampler    { mu_handle_t h; } Sampler;
typedef struct QueryPool { mu_handle_t h; } QueryPool;

MU_STATIC_ASSERT(sizeof(Buffer) == 8, "8B handle");
MU_STATIC_ASSERT(sizeof(Image) == 8, "8B handle");
MU_STATIC_ASSERT(sizeof(ImageView) == 8, "8B handle");
MU_STATIC_ASSERT(sizeof(Pipeline) == 8, "8B handle");
MU_STATIC_ASSERT(sizeof(Shader) == 8, "8B handle");
MU_STATIC_ASSERT(sizeof(Sampler) == 8, "8B handle");
MU_STATIC_ASSERT(sizeof(QueryPool) == 8, "8B handle");

#ifdef __cplusplus
#define MU_VK_NO_BUFFER     Buffer{0}
#define MU_VK_NO_IMAGE      Image{0}
#define MU_VK_NO_IMAGE_VIEW ImageView{0}
#define MU_VK_NO_PIPELINE   Pipeline{0}
#define MU_VK_NO_SHADER     Shader{0}
#define MU_VK_NO_SAMPLER    Sampler{0}
#define MU_VK_NO_QUERY_POOL QueryPool{0}
#else
#define MU_VK_NO_BUFFER     ((Buffer){0})
#define MU_VK_NO_IMAGE      ((Image){0})
#define MU_VK_NO_IMAGE_VIEW ((ImageView){0})
#define MU_VK_NO_PIPELINE   ((Pipeline){0})
#define MU_VK_NO_SHADER     ((Shader){0})
#define MU_VK_NO_SAMPLER    ((Sampler){0})
#define MU_VK_NO_QUERY_POOL ((QueryPool){0})
#endif

typedef struct Ctx Ctx;
struct MuVkCapture;

/* ----------------------------------------------------------------------- */
/* Public descriptors                                                      */
/* ----------------------------------------------------------------------- */

typedef bool (*MuVkSurfaceCreateFn)(const Ctx *c, void *user,
                                        VkSurfaceKHR *out_surface);

typedef struct CtxDesc {
    const char *app_name;
    uint32_t    app_version;
    uint32_t    want_features;           /* MU_VK_FEATURE_*; 0 => REQUIRED_DEFAULT */
    uint32_t    want_ext_bits;           /* MU_VK_EXT_*; SWAPCHAIN for windows */
    const char *const *instance_extensions;
    uint32_t    num_instance_extensions;
    const char *const *device_extensions;
    uint32_t    num_device_extensions;
    MuVkSurfaceCreateFn create_surface; /* optional; required for swapchain */
    void       *surface_user;
    DeviceType  prefer_type;             /* 0 => DISCRETE preferred, any 1.3 fallback */
    bool        enable_validation;       /* debug: enable if layer present, else log */
    uint64_t    uniform_ring_bytes;      /* 0 => default (continuous wrapping ring) */
    uint64_t    vertex_ring_bytes;       /* 0 => default (continuous wrapping ring) */
    uint64_t    staging_ring_bytes;      /* 0 => default (continuous wrapping ring) */
    uint32_t    max_image_slots;         /* 0 => MU_VK_MAX_IMAGE_SLOTS (SRV) */
    uint32_t    max_storage_image_slots; /* 0 => MU_VK_MAX_STORAGE_IMAGE_SLOTS (UAV) */
    uint32_t    max_samplers;            /* 0 => MU_VK_MAX_SAMPLERS */
    uint32_t    max_pending_uploads;     /* 0 => MU_VK_MAX_PENDING_UPLOADS */
    uint32_t    delete_queue_capacity;   /* 0 => MU_VK_DELETE_QUEUE_CAPACITY */
    uint32_t    max_retire_records;      /* 0 => MU_VK_MAX_RETIRE_RECORDS */
    const void *pipeline_cache_data;     /* optional binary VkPipelineCache blob */
    uint64_t    pipeline_cache_size_bytes;
    void       *user_pNext;              /* appended last; duplicates owned structs UB */
    uint64_t    mem_budget_cap_bytes;    /* optional profiler soft cap; 0 => heap budget */
    uint32_t    mem_warn_pct;            /* 0 => 75% */
    uint32_t    mem_crit_pct;            /* 0 => 90% */
} CtxDesc;

typedef struct BufferDesc {
    uint64_t    size_bytes;
    uint32_t    usage;          /* BufferUsage bits */
    MemoryUsage memory;         /* 0 => MEM_DEVICE_LOCAL */
    const char *debug_name;
} BufferDesc;

typedef struct ImageDesc {
    uint32_t    width;
    uint32_t    height;
    uint32_t    depth;          /* 0 => 1 */
    uint32_t    mip_levels;     /* 0 => 1 */
    uint32_t    array_layers;   /* 0 => 1 */
    Format      format;
    uint32_t    usage;          /* ImageUsage bits */
    uint32_t    flags;          /* ImageCreateFlags bits */
    uint32_t    sample_count;   /* 0 => 1 */
    const char *debug_name;
} ImageDesc;

typedef struct ImageViewDesc {
    Image         img;
    ImageViewType view_type;    /* 0 => inferred from Image */
    Format        format;       /* FORMAT_UNDEFINED => Image format */
    uint32_t      aspect;       /* Aspect bits; 0 => inferred from format */
    uint32_t      base_mip;
    uint32_t      mip_count;    /* 0 => remaining mips */
    uint32_t      base_layer;
    uint32_t      layer_count;  /* 0 => remaining layers */
    uint32_t      usage;        /* SAMPLED/STORAGE subset; 0 => inherit from Image */
    const char   *debug_name;
} ImageViewDesc;

typedef struct ImageRegion {
    uint32_t mip_level;
    uint32_t base_layer;
    uint32_t layer_count; /* 0 => 1 */
    uint32_t offset[3];   /* texel x/y/z; z = depth slice */
    uint32_t extent[3];   /* texel width/height/depth; 0 => remaining to edge */
    Aspect   aspect;      /* 0 => inferred from format */
} ImageRegion;

typedef struct ImageBlitRegion {
    uint32_t mip_level;
    uint32_t base_layer;
    uint32_t layer_count; /* 0 => 1 */
    int32_t  offset_min[3];
    int32_t  offset_max[3]; /* all 0 => full mip extent */
    Aspect   aspect;        /* 0 => inferred from format */
} ImageBlitRegion;

typedef struct ImageUploadDesc {
    uint32_t    mip_level;
    uint32_t    array_layer;
    uint32_t    offset[3];       /* texel x/y/z; z = depth slice */
    uint32_t    extent[3];       /* texel width/height/depth; 0 => to edge */
    uint32_t    row_pitch_bytes; /* 0 => tightly packed; BC => block-aligned */
    const void *pixels;
    uint64_t    size_bytes;
} ImageUploadDesc;

typedef struct Slice {
    uint64_t offset_bytes;
    uint64_t size_bytes;
} Slice;

typedef struct StagingSlice {
    void    *ptr;          /* direct write pointer into staging ring (WC) */
    uint64_t offset_bytes;
    uint64_t size_bytes;
} StagingSlice;

typedef struct MemoryBarrier {
    uint32_t src_stage;  /* Stage bits */
    uint32_t src_access; /* Access bits */
    uint32_t dst_stage;
    uint32_t dst_access;
} MemoryBarrier;

typedef struct ImageBarrier {
    Image       img;
    Aspect      aspect;      /* 0 => inferred from format */
    uint32_t    base_mip;
    uint32_t    mip_count;   /* 0 => remaining mips */
    uint32_t    base_layer;
    uint32_t    layer_count; /* 0 => remaining layers */
    uint32_t    src_stage;   /* Stage bits */
    uint32_t    src_access;  /* Access bits */
    uint32_t    dst_stage;
    uint32_t    dst_access;
    ImageLayout new_layout;  /* LAYOUT_UNDEFINED allowed to discard */
} ImageBarrier;

typedef struct BufferBarrier {
    Buffer   buf;
    uint64_t offset_bytes;
    uint64_t size_bytes;  /* 0 => remaining buffer */
    uint32_t src_stage;
    uint32_t src_access;
    uint32_t dst_stage;
    uint32_t dst_access;
} BufferBarrier;

typedef struct BarrierDesc {
    const MemoryBarrier *memory;
    uint32_t              num_memory_barriers;
    const ImageBarrier  *images;
    uint32_t              num_image_barriers;
    const BufferBarrier *buffers;
    uint32_t              num_buffer_barriers;
} BarrierDesc;

typedef struct SwapchainDesc {
    uint32_t    width;        /* 0 => surface current extent */
    uint32_t    height;
    Format      color_format; /* FORMAT_UNDEFINED => BGRA8_SRGB preferred */
    PresentMode present_mode; /* 0 => MAILBOX requested, FIFO fallback */
} SwapchainDesc;

typedef struct SamplerDesc {
    bool      linear_filter; /* false => nearest */
    bool      repeat;        /* false => clamp to edge */
    bool      compare_enable;
    CompareOp compare_op;    /* 0 => GREATER */
    float     max_anisotropy;/* 0 => 1.0 (requires SAMPLER_ANISOTROPY feature) */
    const char *debug_name;
} SamplerDesc;

typedef struct ShaderDesc {
    const void *vs_spirv;
    uint64_t    vs_size_bytes;
    const void *fs_spirv;
    uint64_t    fs_size_bytes;
    const void *cs_spirv;
    uint64_t    cs_size_bytes;
    const char *debug_name;
} ShaderDesc;

typedef struct StencilFace {
    StencilOp fail;
    StencilOp pass;
    StencilOp depth_fail;
    CompareOp compare;
    uint32_t  compare_mask;
    uint32_t  write_mask;
    uint32_t  reference;
} StencilFace;

typedef struct DrawState {
    BlendPacked      blend[MU_VK_MAX_COLOR_ATTACHMENTS]; /* EDS3 dynamic blend */
    uint8_t           color_write_disable_mask[MU_VK_MAX_COLOR_ATTACHMENTS]; /* 0 => RGBA */
    StencilFace      stencil_front;
    StencilFace      stencil_back;
    float             depth_constant_bias; /* dynamic (core 1.0) */
    float             depth_slope_bias;    /* dynamic (core 1.0) */
    PrimitiveTopology topology;            /* 0 => triangles; match Pipeline class */
    CullMode          cull;                /* 0 => back */
    FrontFace         front_face;          /* 0 => CCW */
    CompareOp         depth_compare;       /* 0 => GREATER (reverse-Z) */
    PolygonMode       polygon;             /* 0 => fill */
    uint8_t           depth_write_off;     /* 0 => depth write enabled */
    uint8_t           depth_bias_enable;   /* 0 => disabled */
    uint8_t           rasterizer_discard;  /* 0 => disabled */
    uint8_t           stencil_enable;      /* 0 => disabled */
} DrawState;

typedef struct PipelineDesc {
    Shader        shader;
    uint32_t      num_colors;
    Format        color_formats[MU_VK_MAX_COLOR_ATTACHMENTS];
    Format        depth_format; /* FORMAT_UNDEFINED => none */
    uint32_t      sample_count; /* 0 => 1 */
    BlendPacked  blend[MU_VK_MAX_COLOR_ATTACHMENTS]; /* EDS3 static fallback */
    TopologyClass topology_class; /* 0 => triangle; compatibility anchor */
    PolygonMode   polygon;        /* 0 => fill; EDS3 static fallback */
    uint8_t       color_write_disable_mask[MU_VK_MAX_COLOR_ATTACHMENTS]; /* EDS3 fallback */
    uint32_t      dynamic_blend_enable : 1;     /* EDS3 opt-in */
    uint32_t      dynamic_blend_equation : 1;   /* EDS3 opt-in */
    uint32_t      dynamic_color_write_mask : 1; /* EDS3 opt-in */
    uint32_t      dynamic_polygon : 1;          /* EDS3 opt-in */
    uint32_t      stencil : 1;                  /* sets stencilAttachmentFormat */
    const char   *debug_name;
} PipelineDesc;

/* Zero hidden view cache: PassDesc takes explicit ImageView handles only. */
typedef struct AttachmentDesc {
    ImageView  view;
    LoadOp      load;         /* 0 => CLEAR */
    StoreOp     store;        /* 0 => STORE */
    ImageLayout final_layout; /* 0 => default (PRESENT_SRC for swapchain, keep else) */
    float       clear[4];     /* 0 => black */
    ImageView  resolve_view; /* optional MSAA resolve target view */
    ResolveMode resolve_mode; /* 0 => RESOLVE_AVERAGE if resolve_view valid */
} AttachmentDesc;

typedef struct DepthAttachmentDesc {
    ImageView  view;          /* invalid => no depth */
    LoadOp      load;          /* 0 => CLEAR */
    StoreOp     store;         /* 0 => STORE */
    LoadOp      stencil_load;  /* 0 => CLEAR */
    StoreOp     stencil_store; /* 0 => STORE */
    ImageLayout final_layout;  /* 0 => DEPTH(_STENCIL)_ATTACHMENT_OPTIMAL */
    float       depth_clear;   /* 0 => 0.0 (reverse-Z far) */
    uint32_t    stencil_clear;
} DepthAttachmentDesc;

typedef struct PassDesc {
    uint32_t              num_colors;
    AttachmentDesc       colors[MU_VK_MAX_COLOR_ATTACHMENTS];
    DepthAttachmentDesc depth;
    int32_t               render_offset[2];
    uint32_t              render_extent[2]; /* 0 => full attachment extent */
} PassDesc;

/* ----------------------------------------------------------------------- */
/* Hot Vulkan dispatch table (populated from volk at ctx_init)             */
/* ----------------------------------------------------------------------- */

typedef struct CmdFnTable {
    PFN_vkCmdBindPipeline             bind_pipeline;
    PFN_vkCmdBindIndexBuffer          bind_index_buffer;
    PFN_vkCmdPushConstants            push_constants;
    PFN_vkCmdSetViewport              set_viewport;
    PFN_vkCmdSetScissor               set_scissor;
    PFN_vkCmdDraw                     draw;
    PFN_vkCmdDrawIndexed              draw_indexed;
    PFN_vkCmdDrawIndirect             draw_indirect;
    PFN_vkCmdDrawIndexedIndirect      draw_indexed_indirect;
    PFN_vkCmdDrawIndexedIndirectCount draw_indexed_indirect_count;
    PFN_vkCmdDispatch                 dispatch;
    PFN_vkCmdDispatchIndirect         dispatch_indirect;
} CmdFnTable;

/* ----------------------------------------------------------------------- */
/* Recording command handle (single source of truth for recording state)   */
/* ----------------------------------------------------------------------- */

typedef struct Cmd {
    Ctx                *ctx;
    const CmdFnTable *fn;
    VkCommandBuffer     vk;
    VkPipeline          bound_pipeline;
    VkPipelineLayout    bound_layout;
    uint32_t            push_constants_size;
    uint8_t             push_constants[MU_VK_PUSH_BYTES];
    DrawState          state;
    uint32_t            bound_dyn_flags;
    uint8_t             bound_num_colors;
    bool                pass_active;
    bool                has_uploads;
} Cmd;

/* ----------------------------------------------------------------------- */
/* Transparent Ctx state                                                   */
/* ----------------------------------------------------------------------- */

typedef struct FeatureChain {
    VkPhysicalDeviceFeatures2                      core;
    VkPhysicalDeviceVulkan11Features               v11;
    VkPhysicalDeviceVulkan12Features               v12;
    VkPhysicalDeviceVulkan13Features               v13;
    VkPhysicalDeviceMaintenance5FeaturesKHR        maintenance5; /* opt-in */
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT eds3;       /* opt-in */
    VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT swapchain_maintenance1; /* opt-in */
} FeatureChain;

typedef struct InstanceState {
    VkInstance               instance;
    VkDebugUtilsMessengerEXT debug_messenger; /* NULL in release / absent layer */
    VkSurfaceKHR             surface;         /* callback-created; NULL = headless */
} InstanceState;

typedef struct DeviceState {
    VkPhysicalDevice                 physical;
    VkPhysicalDeviceProperties       properties;
    VkDevice                         device;
    uint32_t                         api_version;
    uint32_t                         enabled_features;
    FeatureChain                    features;
    VkQueue                          graphics_queue, compute_queue, transfer_queue, present_queue;
    uint32_t                         graphics_family, compute_family, transfer_family, present_family;
    void                            *vma; /* VmaAllocator; opaque here */
    VkPhysicalDeviceMemoryProperties memory_properties;
    VkPipelineCache                  pipeline_cache; /* VK_NULL_HANDLE if unused */
    VkSemaphore                      timeline_semaphore;
    uint64_t                         timeline_counter;
} DeviceState;

typedef struct SwapchainImageState {
    bool     acquired;
    bool     present_pending;
    bool     present_complete;
    uint32_t frame_slot; /* UINT32_MAX = unused */
} SwapchainImageState;

typedef struct SwapchainHot {
    VkImage               images[MU_VK_MAX_SWAPCHAIN_IMAGES];
    VkImageView           views[MU_VK_MAX_SWAPCHAIN_IMAGES];
    Image                 image_handles[MU_VK_MAX_SWAPCHAIN_IMAGES]; /* non-owned */
    ImageView            view_handles[MU_VK_MAX_SWAPCHAIN_IMAGES];  /* non-owned */
    SwapchainImageState states[MU_VK_MAX_SWAPCHAIN_IMAGES];
    VkSemaphore           render_finished[MU_VK_MAX_SWAPCHAIN_IMAGES];
    VkFence               present_fences[MU_VK_MAX_SWAPCHAIN_IMAGES]; /* maint1, else NULL */
    uint32_t              image_count;
    uint32_t              current_image;
} SwapchainHot;

typedef struct SwapchainCold {
    VkSwapchainKHR swapchain;
    VkSwapchainKHR old_swapchain;
    Format         format;
    uint32_t       width, height;
    PresentMode    present_mode;
    bool           vsync;
    bool           needs_recreate;
    bool           suspended;
    bool           has_present_fences;
    bool           concurrent_families;
} SwapchainCold;

typedef struct SwapchainState {
    SwapchainHot  hot;
    SwapchainCold cold;
} SwapchainState;

typedef struct RetireRecord {
    uint8_t  kind;
    uint8_t  pad[3];
    uint32_t next_free;
    union {
        struct {
            VkBuffer buffer;
            void    *alloc;
#if MU_VK_PROFILE
            uint64_t alloc_bytes;
            uint32_t mem_cat;
#endif
        } buffer;
        struct {
            VkImage  image;
            void    *alloc;
#if MU_VK_PROFILE
            uint64_t alloc_bytes;
            uint32_t mem_cat;
#endif
        } image;
        struct { VkImageView view; uint32_t srv_slot; uint32_t uav_slot; } view;
        struct { VkSampler sampler; } sampler;
        struct { VkPipeline pipeline; } pipeline;
        struct { VkShaderModule module; } shader;
        struct { VkQueryPool pool; } query_pool;
        struct {
            VkSwapchainKHR swapchain;
            VkFence       *fences;
            uint32_t       image_count;
        } swapchain;
        struct { uint32_t slot; uint8_t is_uav; } slot;
    } u;
} RetireRecord;

typedef struct DeleteQueue {
    mu_deferred_free queue;   /* keyed {retire_value, token} ring */
    RetireRecord   *records; /* preallocated; grown only at frame_begin */
    uint32_t         record_capacity;
    uint32_t         record_free_head;
    uint32_t         previous_peak;
    uint64_t         last_submitted_timeline;
} DeleteQueue;

/*
 * set 0: global UPDATE_AFTER_BIND | UPDATE_UNUSED_WHILE_PENDING | PARTIALLY_BOUND
 *        set (SRV/UAV/sampler). Slots are write-once until retired on the timeline clock.
 * set 1: UNIFORM_BUFFER_DYNAMIC over rings.uniform (core 1.3; zero per-frame updates).
 */
typedef struct BindlessState {
    VkDescriptorSetLayout  set_layout;
    VkDescriptorPool       pool;
    VkDescriptorSet        set;
    VkDescriptorSetLayout  ubo_set_layout;
    VkDescriptorPool       ubo_pool;
    VkDescriptorSet        ubo_set;
    VkPipelineLayout       root_layout;
    mu_id_pool             srv_ids, uav_ids, sampler_ids;

    mu_bitset             *dirty_srv_bits;
    mu_bitset             *dirty_uav_bits;
    mu_bitset             *dirty_sampler_bits;
    uint32_t               dirty_srv_count;
    uint32_t               dirty_uav_count;
    uint32_t               dirty_sampler_count;

    /* Fixed-size chunked flush scratch (MU_VK_BINDLESS_FLUSH_BATCH entries). */
    VkWriteDescriptorSet  *write_scratch;
    VkDescriptorImageInfo *info_scratch;

    uint32_t               srv_capacity, uav_capacity, sampler_capacity;
    VkDescriptorImageInfo *srv_mirror;
    VkDescriptorImageInfo *uav_mirror;
    VkDescriptorImageInfo *sampler_mirror;
    uint64_t              *srv_retire_values;
    uint64_t              *uav_retire_values;
    uint64_t              *sampler_retire_values;

    VkImage                placeholder_image;
    VkImageView            placeholder_image_view;
    void                  *placeholder_image_alloc;
    VkSampler              placeholder_sampler;
} BindlessState;

typedef struct FrameState {
    MU_ALIGN(64) Cmd cmd;             /* main CB + single source of recording state */
    VkCommandBuffer  prologue_cmdbuf; /* upload prologue CB; always submitted on abort */
    VkCommandBuffer  cmdbuf;          /* main CB; reset on frame_abort */
    VkCommandPool    cmdbuf_pool;
    VkSemaphore      image_available; /* binary acquire wait; reused after slot wait */
    uint64_t         timeline_value;  /* reserved at frame_begin, signaled at submit/abort */
    uint64_t         uniform_tail;    /* ring tail snapshot at frame_begin */
    uint64_t         vertex_tail;
    uint64_t         staging_tail;
    uint32_t         acquired_image;  /* UINT32_MAX = offscreen/none */
    bool             capture;         /* read back presented image in frame_end */
    bool             has_previous_submission;
    bool             submitted;
    bool             presented;
} FrameState;

typedef struct CtxHot {
    uint32_t  frame_slot;
    uint32_t  frame_number;
    GpuStatus frame_status; /* sticky on init/create error; checked once after setup */
    Cmd      *active_cmd;
    bool      frame_active;
    bool      device_lost;
} CtxHot;

typedef struct BufferRecord {
    VkBuffer    vk;
    void       *alloc;
    uint64_t    size_bytes;
    uint64_t    device_address; /* 0 if BUFFER_USAGE_SHADER_DEVICE_ADDRESS unset */
    uint32_t    usage;
    MemoryUsage memory;
    void       *mapped;
    const char *debug_name;
#if MU_VK_PROFILE
    uint64_t    alloc_bytes;
    uint32_t    mem_cat;
#endif
} BufferRecord;

typedef struct ImageRecord {
    VkImage      vk;
    void        *alloc;
    uint32_t     width, height, depth;
    uint32_t     mip_levels, array_layers;
    Format       format;
    uint32_t     usage;
    uint32_t     flags;
    uint32_t     sample_count;
    uint32_t     bound_count;         /* live ImageView objects referencing this Image */
    ImageLayout  current_layout;      /* used when mip_levels == 1 && array_layers == 1 */
    ImageLayout *subresource_layouts; /* flat [mip_levels * array_layers] when > 1 */
    bool         is_swapchain;        /* non-owned swapchain Image */
    const char  *debug_name;
#if MU_VK_PROFILE
    uint64_t     alloc_bytes;
    uint32_t     mem_cat;
#endif
} ImageRecord;

typedef struct ImageViewRecord {
    VkImageView   vk;
    Image         owner;
    ImageViewType view_type;
    Format        format;
    uint32_t      width, height;      /* mip-adjusted extent for pass_begin auto viewport */
    uint32_t      aspect;
    uint32_t      base_mip, mip_count;
    uint32_t      base_layer, layer_count;
    uint32_t      srv_slot;           /* MU_VK_SLOT_NONE if not SAMPLED */
    uint32_t      uav_slot;           /* MU_VK_SLOT_NONE if not STORAGE */
    bool          is_swapchain;       /* non-owned swapchain view */
    const char   *debug_name;
} ImageViewRecord;

typedef struct PipelineRecord {
    VkPipeline    vk;
    PipelineDesc  desc;
    uint32_t      dyn_flags;
    bool          compute;
    const char   *debug_name;
} PipelineRecord;

typedef struct ShaderRecord {
    VkShaderModule vs;
    VkShaderModule fs;
    VkShaderModule cs;
    char           vs_entry[64];
    char           fs_entry[64];
    char           cs_entry[64];
    char          *slang_path;
    char          *spv_path;
    uint64_t       slang_mtime_ns;
    const char    *debug_name;
} ShaderRecord;

typedef struct SamplerRecord {
    VkSampler    vk;
    SamplerDesc desc;
    uint32_t     bound_count;
    const char  *debug_name;
} SamplerRecord;

typedef struct QueryPoolRecord {
    VkQueryPool vk;
    uint32_t    count;
    const char *debug_name;
} QueryPoolRecord;

typedef struct CtxRegistries {
    mu_handle_pool buffers;
    mu_handle_pool images;
    mu_handle_pool image_views;
    mu_handle_pool pipelines;
    mu_handle_pool shaders;
    mu_handle_pool samplers;
    mu_handle_pool query_pools;
} CtxRegistries;

typedef struct CtxConfig {
    uint32_t want_features;
    uint32_t want_ext_bits;
    uint64_t uniform_ring_bytes;
    uint64_t vertex_ring_bytes;
    uint64_t staging_ring_bytes;
    uint32_t max_image_slots;
    uint32_t max_storage_image_slots;
    uint32_t max_samplers;
    uint32_t max_pending_uploads;
    uint32_t delete_queue_capacity;
    uint32_t max_retire_records;
    bool     validation_requested;
} CtxConfig;

/* Continuous wrapping rings tracked by monotonic head/tail byte offsets. */
typedef struct RingState {
    VkBuffer uniform, vertex, staging;
    void    *uniform_alloc, *vertex_alloc, *staging_alloc;
    uint8_t *uniform_mapped, *vertex_mapped, *staging_mapped;
    uint64_t uniform_size, vertex_size, staging_size;
    uint64_t uniform_head, uniform_tail;
    uint64_t vertex_head, vertex_tail;
    uint64_t staging_head, staging_tail;
} RingState;

typedef struct UploadRecord {
    Image       img;
    uint32_t    mip_level;
    uint32_t    array_layer;
    uint32_t    offset[3];
    uint32_t    extent[3];
    uint32_t    row_pitch_bytes;
    uint64_t    staging_offset;
    uint64_t    size_bytes;
    ImageLayout final_layout;
    bool        valid;
} UploadRecord;

typedef struct UploadQueue {
    UploadRecord *records;
    uint32_t       count;
    uint32_t       capacity;
} UploadQueue;

typedef struct CtxRuntime {
    bool     initialized;
    bool     shutdown_complete;
    bool     validation_enabled;
    bool     surface_present;
    void    *volk_table;
    void    *vma_table;
    uint32_t instance_api_version;
    uint64_t shader_hot_last_poll_ns;
} CtxRuntime;

struct Ctx {
    MU_ALIGN(64) CtxHot         hot; /* first field; touched per frame */
    MU_ALIGN(64) FrameState     frames[MU_VK_FRAMES_IN_FLIGHT];
    MU_ALIGN(64) SwapchainState swapchain;
    CmdFnTable                 fn;
    DeleteQueue                 deletes;
    BindlessState               bindless;
    InstanceState               instance;
    DeviceState                 device;
    CtxRegistries               registries;
    CtxConfig                   config;
    RingState                   rings;
    UploadQueue                 uploads;
    CtxRuntime                  runtime;
    struct MuVkCapture         *capture; /* lazily allocated presented-frame readback */
#if MU_VK_PROFILE
    struct MuVkProf            *prof;
#endif
};

MU_STATIC_ASSERT(offsetof(Ctx, hot) == 0, "Ctx hot block first");
MU_STATIC_ASSERT(sizeof(FrameState) % 64 == 0, "frame lanes padded to cache lines");
MU_STATIC_ASSERT(sizeof(Ctx) % 64 == 0, "Ctx cache-line aligned");

/* ----------------------------------------------------------------------- */
/* Cold / frame-boundary API (extern "C")                                  */
/* ----------------------------------------------------------------------- */

/* Sticky error: init_ctx, create_swapchain, and create_* record first failure in
 * c->hot.frame_status. create_* return MU_VK_NO_* on failure (and no-op on {0}
 * inputs). All destroy_* accept {0} as no-op. */
GpuStatus   init_ctx(Ctx *c, const CtxDesc *desc);
void        shutdown_ctx(Ctx *c);                       /* idempotent; auto-reaps live handles */
void        ctx_wait_idle(Ctx *c);                      /* explicit sync; never frame path */
const char *status_str(GpuStatus s);                    /* static string; cold path */
bool        pipeline_cache_export(const Ctx *c, void *out_data, uint64_t *io_size_bytes);

/* Buffers (BDA default-on). */
Buffer    create_buffer(Ctx *c, const BufferDesc *desc); /* MU_VK_NO_BUFFER on failure */
void      destroy_buffer(Ctx *c, Buffer b);              /* deferred GPU destroy; {0} ok */
void     *buffer_map(Ctx *c, Buffer b);                 /* NULL if MEM_DEVICE_LOCAL */
void      buffer_unmap(Ctx *c, Buffer b);
GpuStatus buffer_upload(Ctx *c, Buffer dst, uint64_t dst_offset_bytes,
                        const void *src, uint64_t size_bytes,
                        uint64_t *out_ready_timeline);

/* Zero-copy staging ring (decompress / read disk straight into staging). */
bool      staging_alloc(Ctx *c, uint64_t size_bytes, uint32_t alignment,
                        StagingSlice *out);
GpuStatus image_upload_staged(Ctx *c, Image img, const ImageRegion *region,
                              uint32_t row_pitch_bytes, StagingSlice staged,
                              uint64_t *out_ready_timeline);
GpuStatus cmd_upload_image_staged(Cmd *c, Image img, const ImageRegion *region,
                                  uint32_t row_pitch_bytes, StagingSlice staged);
GpuStatus buffer_upload_staged(Ctx *c, Buffer dst, uint64_t dst_offset_bytes,
                               StagingSlice staged, uint64_t *out_ready_timeline);

/* Images & explicit image_views (zero hidden view cache). */
Image     create_image(Ctx *c, const ImageDesc *desc,
                       ImageView *out_default_view);     /* nullable; MU_VK_NO_* on failure */
void      destroy_image(Ctx *c, Image img);              /* debug-asserts bound_count == 0; {0} ok */
GpuStatus image_upload(Ctx *c, Image img, const ImageUploadDesc *desc,
                       uint64_t *out_ready_timeline);   /* defers to next frame prologue */
GpuStatus cmd_upload_image(Cmd *c, Image img, const ImageUploadDesc *desc); /* !pass_active */

ImageView create_image_view(Ctx *c, const ImageViewDesc *desc); /* {0} img => no-op */
void      destroy_image_view(Ctx *c, ImageView v);       /* retires view + slots; {0} ok */

/* Samplers & explicit descriptor flush. */
Sampler   create_sampler(Ctx *c, const SamplerDesc *desc); /* MU_VK_NO_SAMPLER on failure */
void      destroy_sampler(Ctx *c, Sampler s);            /* debug-asserts bound_count == 0; {0} ok */
bool      sampler_bind(Ctx *c, Sampler s, uint32_t *out_slot);
void      sampler_unbind(Ctx *c, uint32_t slot);
void      bindless_flush(Ctx *c);                        /* chunked flush to global set */

/* Swapchain (separate from offscreen images; auto-healed by frame_begin/frame_end). */
GpuStatus create_swapchain(Ctx *c, const SwapchainDesc *desc); /* also sets sticky frame_status */
GpuStatus swapchain_resize(Ctx *c, uint32_t width, uint32_t height); /* 0,0 => suspend */

/* Shaders & pipelines (no hardware vertex streams; live reload supported). */
Shader    create_shader(Ctx *c, const ShaderDesc *desc); /* MU_VK_NO_SHADER on failure */
Shader    create_shader_slang(Ctx *c, const char *slang_path); /* single .slang -> build/<stem>.spv; auto-reloads in dev */
void      destroy_shader(Ctx *c, Shader s);              /* {0} ok */

Pipeline  create_pipeline(Ctx *c, const PipelineDesc *desc); /* {0} shader => no-op */
Pipeline  create_compute_pipeline(Ctx *c, Shader shader, const char *debug_name);
GpuStatus pipeline_reload(Ctx *c, Pipeline p, Shader new_shader); /* swaps VkPipeline; retires old */
void      destroy_pipeline(Ctx *c, Pipeline p);          /* {0} ok */
bool      pipeline_matches_pass(const Ctx *c, Pipeline p, const PassDesc *pass);

/* Transient rings (continuous wrapping). */
bool uniform_push(Ctx *c, const void *src, uint32_t size_bytes, Slice *out);
bool vertex_push(Ctx *c, const void *src, uint64_t size_bytes, uint32_t alignment,
                 Slice *out);

/* Frame lifecycle.
 * out_view nullable (headless/offscreen). Auto-acquires and recreates swapchain
 * on OUT_OF_DATE/SUBOPTIMAL; returns NULL when minimized (0x0) or on error
 * (sticky error recorded in c->hot.frame_status). frame_end submits, presents
 * if acquired (setting needs_recreate on OUT_OF_DATE/SUBOPTIMAL), and reaps. */
Cmd      *frame_begin(Ctx *c, ImageView *out_view);
GpuStatus frame_end(Ctx *c);
GpuStatus frame_abort(Ctx *c); /* resets main CB; prologue CB still submits uploads */

/* Presented-frame readback (recording / screenshots).
 * Call frame_capture_request between frames to arm a copy of the next presented
 * swapchain image. After frame_end, frame_capture_read waits for that frame and
 * returns mapped pixels. data is valid until the same frame slot is captured
 * again or the swapchain is resized. */
typedef struct FramePixels {
    const uint8_t *data;
    uint32_t       width, height;
    uint32_t       row_pitch_bytes;
    Format         format;
    uint64_t       timeline;
} FramePixels;

GpuStatus frame_capture_request(Ctx *c);
bool      frame_capture_pending(const Ctx *c);
GpuStatus frame_capture_read(Ctx *c, FramePixels *out);

/* Barriers, passes (auto full-area viewport/scissor w/ negative-Y flip) & transfers. */
void cmd_barrier(Cmd *c, const BarrierDesc *desc);
void pass_begin(Cmd *c, const PassDesc *desc);
void pass_end(Cmd *c);

void cmd_copy_buffer(Cmd *c, Buffer src, uint64_t src_offset_bytes,
                     Buffer dst, uint64_t dst_offset_bytes, uint64_t size_bytes);
void cmd_copy_image(Cmd *c, Image src, const ImageRegion *src_region,
                    Image dst, const ImageRegion *dst_region);
void cmd_blit_image(Cmd *c, Image src, const ImageBlitRegion *src_region,
                    Image dst, const ImageBlitRegion *dst_region, bool linear_filter);
void cmd_fill_buffer(Cmd *c, Buffer dst, uint64_t dst_offset_bytes,
                     uint64_t size_bytes, uint32_t value);
void cmd_clear_color_image(Cmd *c, Image img, const float rgba[4],
                           uint32_t base_mip, uint32_t mip_count,
                           uint32_t base_layer, uint32_t layer_count);

void cmd_bind_frame_uniform(Cmd *c, Slice ubo); /* set 1, binding 0 (dynamic); call once per pass */
void cmd_set_state(Cmd *c, const DrawState *state);

/* GPU timestamp queries. */
QueryPool create_query_pool(Ctx *c, uint32_t count, const char *debug_name);
void      destroy_query_pool(Ctx *c, QueryPool q);       /* {0} ok */
void      cmd_reset_queries(Cmd *c, QueryPool q, uint32_t first, uint32_t count);
void      cmd_write_timestamp(Cmd *c, QueryPool q, uint32_t index, Stage stage);
GpuStatus query_pool_read(Ctx *c, QueryPool q, uint32_t first, uint32_t count,
                          uint64_t *out_ticks, bool wait);

/* ----------------------------------------------------------------------- */
/* Hot inline API (zero-branch in release; contracts asserted in debug)    */
/* ----------------------------------------------------------------------- */

#if MU_VK_PROFILE
void mu_vk_prof__cnt_pipe(Ctx *c, bool skipped);
void mu_vk_prof__cnt_push(Ctx *c, uint32_t bytes);
void mu_vk_prof__cnt_draw(Ctx *c, uint32_t verts, uint32_t inst, bool indexed);
void mu_vk_prof__cnt_indirect(Ctx *c, uint32_t draw_count);
void mu_vk_prof__cnt_dispatch(Ctx *c);
#define MU_VK_PROF_PIPE(ctx, skipped)            mu_vk_prof__cnt_pipe((ctx), (skipped))
#define MU_VK_PROF_PUSH(ctx, bytes)              mu_vk_prof__cnt_push((ctx), (bytes))
#define MU_VK_PROF_DRAW(ctx, v, i, idx)          mu_vk_prof__cnt_draw((ctx), (v), (i), (idx))
#define MU_VK_PROF_INDIRECT(ctx, count)          mu_vk_prof__cnt_indirect((ctx), (count))
#define MU_VK_PROF_DISPATCH(ctx)                 mu_vk_prof__cnt_dispatch((ctx))
#else
#define MU_VK_PROF_PIPE(ctx, skipped)            ((void)0)
#define MU_VK_PROF_PUSH(ctx, bytes)              ((void)0)
#define MU_VK_PROF_DRAW(ctx, v, i, idx)          ((void)0)
#define MU_VK_PROF_INDIRECT(ctx, count)          ((void)0)
#define MU_VK_PROF_DISPATCH(ctx)                 ((void)0)
#endif

static inline uint64_t buffer_address(const Ctx *c, Buffer b) {
    const BufferRecord *rec;
    MU_ASSERT(c);
    rec = (const BufferRecord *)mu_handle_pool_get_const(&c->registries.buffers, b.h);
    MU_ASSERT(rec != NULL);
    return rec->device_address;
}

static inline uint32_t image_view_srv(const Ctx *c, ImageView v) {
    const ImageViewRecord *rec;
    MU_ASSERT(c);
    rec = (const ImageViewRecord *)mu_handle_pool_get_const(&c->registries.image_views, v.h);
    MU_ASSERT(rec != NULL);
    return rec->srv_slot;
}

static inline uint32_t image_view_uav(const Ctx *c, ImageView v) {
    const ImageViewRecord *rec;
    MU_ASSERT(c);
    rec = (const ImageViewRecord *)mu_handle_pool_get_const(&c->registries.image_views, v.h);
    MU_ASSERT(rec != NULL);
    return rec->uav_slot;
}

static inline void cmd_bind_pipeline(Cmd *c, Pipeline p) {
    const PipelineRecord *rec;
    VkPipelineBindPoint bp;
    MU_ASSERT(c && c->ctx && c->fn);
    rec = (const PipelineRecord *)mu_handle_pool_get_const(&c->ctx->registries.pipelines, p.h);
    MU_ASSERT(rec != NULL);
    if (c->bound_pipeline == rec->vk) {
        MU_VK_PROF_PIPE(c->ctx, true);
        return;
    }
    bp = rec->compute ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS;
    c->fn->bind_pipeline(c->vk, bp, rec->vk);
    MU_VK_PROF_PIPE(c->ctx, false);
    c->bound_pipeline   = rec->vk;
    c->bound_dyn_flags  = rec->dyn_flags;
    c->bound_num_colors = (uint8_t)rec->desc.num_colors;
}

static inline void cmd_bind_index_buffer(Cmd *c, Buffer index_buf,
                                         uint64_t offset_bytes, IndexType index_type) {
    const BufferRecord *rec;
    VkIndexType vk_type;
    MU_ASSERT(c && c->ctx && c->fn);
    rec = (const BufferRecord *)mu_handle_pool_get_const(&c->ctx->registries.buffers, index_buf.h);
    MU_ASSERT(rec != NULL);
    vk_type = (index_type == INDEX_TYPE_UINT32) ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
    c->fn->bind_index_buffer(c->vk, rec->vk, offset_bytes, vk_type);
}

static inline void cmd_push_constants(Cmd *c, uint32_t offset_bytes,
                                      const void *data, uint32_t size_bytes) {
    MU_ASSERT(c && c->fn && data && size_bytes > 0u);
    MU_ASSERT(offset_bytes + size_bytes <= MU_VK_PUSH_BYTES);
    c->fn->push_constants(c->vk, c->bound_layout, VK_SHADER_STAGE_ALL,
                          offset_bytes, size_bytes, data);
    MU_VK_PROF_PUSH(c->ctx, size_bytes);
}

static inline void cmd_set_viewport(Cmd *c, float x, float y, float width,
                                    float height, float min_depth, float max_depth) {
    VkViewport vp;
    MU_ASSERT(c && c->fn);
    vp.x        = x;
    vp.y        = y;
    vp.width    = width;
    vp.height   = height;
    vp.minDepth = min_depth;
    vp.maxDepth = max_depth;
    c->fn->set_viewport(c->vk, 0u, 1u, &vp);
}

static inline void cmd_set_scissor(Cmd *c, int32_t x, int32_t y,
                                   uint32_t width, uint32_t height) {
    VkRect2D sc;
    MU_ASSERT(c && c->fn);
    sc.offset.x      = x;
    sc.offset.y      = y;
    sc.extent.width  = width;
    sc.extent.height = height;
    c->fn->set_scissor(c->vk, 0u, 1u, &sc);
}

static inline void cmd_draw(Cmd *c, uint32_t vertex_count, uint32_t instance_count,
                            uint32_t first_vertex, uint32_t first_instance) {
    MU_ASSERT(c && c->fn);
    c->fn->draw(c->vk, vertex_count, instance_count, first_vertex, first_instance);
    MU_VK_PROF_DRAW(c->ctx, vertex_count, instance_count, false);
}

static inline void cmd_draw_indexed(Cmd *c, uint32_t index_count, uint32_t instance_count,
                                    uint32_t first_index, int32_t vertex_offset,
                                    uint32_t first_instance) {
    MU_ASSERT(c && c->fn);
    c->fn->draw_indexed(c->vk, index_count, instance_count, first_index,
                        vertex_offset, first_instance);
    MU_VK_PROF_DRAW(c->ctx, index_count, instance_count, true);
}

static inline void cmd_draw_indirect(Cmd *c, Buffer indirect_buf, uint64_t offset_bytes,
                                     uint32_t draw_count, uint32_t stride_bytes) {
    const BufferRecord *rec;
    MU_ASSERT(c && c->ctx && c->fn);
    rec = (const BufferRecord *)mu_handle_pool_get_const(&c->ctx->registries.buffers, indirect_buf.h);
    MU_ASSERT(rec != NULL);
    c->fn->draw_indirect(c->vk, rec->vk, offset_bytes, draw_count, stride_bytes);
    MU_VK_PROF_INDIRECT(c->ctx, draw_count);
}

static inline void cmd_draw_indexed_indirect(Cmd *c, Buffer indirect_buf, uint64_t offset_bytes,
                                             uint32_t draw_count, uint32_t stride_bytes) {
    const BufferRecord *rec;
    MU_ASSERT(c && c->ctx && c->fn);
    rec = (const BufferRecord *)mu_handle_pool_get_const(&c->ctx->registries.buffers, indirect_buf.h);
    MU_ASSERT(rec != NULL);
    c->fn->draw_indexed_indirect(c->vk, rec->vk, offset_bytes, draw_count, stride_bytes);
    MU_VK_PROF_INDIRECT(c->ctx, draw_count);
}

static inline void cmd_draw_indexed_indirect_count(Cmd *c, Buffer indirect_buf, uint64_t offset_bytes,
                                                   Buffer count_buf, uint64_t count_offset_bytes,
                                                   uint32_t max_draw_count, uint32_t stride_bytes) {
    const BufferRecord *ind_rec;
    const BufferRecord *cnt_rec;
    MU_ASSERT(c && c->ctx && c->fn);
    ind_rec = (const BufferRecord *)mu_handle_pool_get_const(&c->ctx->registries.buffers, indirect_buf.h);
    cnt_rec = (const BufferRecord *)mu_handle_pool_get_const(&c->ctx->registries.buffers, count_buf.h);
    MU_ASSERT(ind_rec != NULL && cnt_rec != NULL);
    c->fn->draw_indexed_indirect_count(c->vk, ind_rec->vk, offset_bytes,
                                       cnt_rec->vk, count_offset_bytes,
                                       max_draw_count, stride_bytes);
    MU_VK_PROF_INDIRECT(c->ctx, max_draw_count);
}

static inline void cmd_dispatch(Cmd *c, uint32_t group_x, uint32_t group_y, uint32_t group_z) {
    MU_ASSERT(c && c->fn);
    c->fn->dispatch(c->vk, group_x, group_y, group_z);
    MU_VK_PROF_DISPATCH(c->ctx);
}

static inline void cmd_dispatch_indirect(Cmd *c, Buffer indirect_buf, uint64_t offset_bytes) {
    const BufferRecord *rec;
    MU_ASSERT(c && c->ctx && c->fn);
    rec = (const BufferRecord *)mu_handle_pool_get_const(&c->ctx->registries.buffers, indirect_buf.h);
    MU_ASSERT(rec != NULL);
    c->fn->dispatch_indirect(c->vk, rec->vk, offset_bytes);
    MU_VK_PROF_DISPATCH(c->ctx);
}

#ifdef __cplusplus
}
#endif

#endif /* MU_VK_H */
