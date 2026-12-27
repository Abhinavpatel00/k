/*
 * mu_vk_mobile.h -- thin Vulkan 1.1 mobile TBDR renderer over mu_lib.
 *
 * Sibling to desktop desktop/ (untouched). Never include both mu_vk.h and
 * mu_vk_mobile.h in the same translation unit.
 *
 * Locked architecture:
 *   - Vulkan 1.1 baseline (Android 11 / minSdk 30); no 1.2+ core requirements.
 *   - Single graphics+compute queue, externally synchronized.
 *   - Explicit VkRenderPass + subpasses, hash-cached via mu_swiss_map.
 *   - Transient LAZILY_ALLOCATED attachments with automatic non-TBDR fallback.
 *   - Descriptors Option A + D:
 *       set 0: Frame (UBO + shadow + 2 global samplers)
 *       set 1: Material / Pass / Subpass input (persistent OR per-frame reset pool)
 *       set 2: Draw (single persistent UNIFORM_BUFFER_DYNAMIC into rings.ubo)
 *       set 3: unreserved (mobile min maxBoundDescriptorSets = 4)
 *       push : 128 B
 *   - Hardware vertex/index input primary (optimal for TBDR binning) +
 *     optional VERTEX_LAYOUT_NONE for fullscreen triangles / SSBO pulling.
 *   - VMA-backed memory (compiled as C++ in mu_vk_mobile_impl.cpp, extern "C").
 *   - 2 frames-in-flight default; fence-gated mu_deferred_free + mu_handle_pool.
 *   - Zero-branch release hot path via static inline CmdFnTable dispatch.
 */
#ifndef MU_VK_MOBILE_H
#define MU_VK_MOBILE_H

#include "mu/mu_common.h"
#include "mu/mu_deferred_free.h"
#include "mu/mu_frame_allocator.h"
#include "mu/mu_handle_pool.h"
#include "mu/mu_swiss_map.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(MU_VKM_IMPLEMENTATION) && !defined(VK_NO_PROTOTYPES)
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan_core.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ----------------------------------------------------------------------- */
/* Compile-time defaults (override with #define before including)          */
/* ----------------------------------------------------------------------- */

#ifndef MU_VKM_PROFILE
#  if defined(NDEBUG)
#    define MU_VKM_PROFILE 0
#  else
#    define MU_VKM_PROFILE 1
#  endif
#endif

#ifndef MU_VKM_FRAMES_IN_FLIGHT
#define MU_VKM_FRAMES_IN_FLIGHT           2u
#endif
#ifndef MU_VKM_MAX_SWAPCHAIN_IMAGES
#define MU_VKM_MAX_SWAPCHAIN_IMAGES       6u
#endif
#ifndef MU_VKM_MAX_ATTACHMENTS
#define MU_VKM_MAX_ATTACHMENTS            8u
#endif
#ifndef MU_VKM_MAX_SUBPASSES
#define MU_VKM_MAX_SUBPASSES              4u
#endif
#ifndef MU_VKM_MAX_SUBPASS_DEPS
#define MU_VKM_MAX_SUBPASS_DEPS           8u
#endif
#ifndef MU_VKM_MAX_VERTEX_BINDINGS
#define MU_VKM_MAX_VERTEX_BINDINGS        4u
#endif
#ifndef MU_VKM_MAX_VERTEX_ATTRS
#define MU_VKM_MAX_VERTEX_ATTRS           8u
#endif
#ifndef MU_VKM_PUSH_BYTES
#define MU_VKM_PUSH_BYTES                 128u /* Vulkan 1.1 guaranteed min */
#endif
#ifndef MU_VKM_RING_UBO_DEFAULT_BYTES
#define MU_VKM_RING_UBO_DEFAULT_BYTES     (128u * 1024u)
#endif
#ifndef MU_VKM_RING_VERTEX_DEFAULT_BYTES
#define MU_VKM_RING_VERTEX_DEFAULT_BYTES  (4u * 1024u * 1024u)
#endif
#ifndef MU_VKM_RING_STAGING_DEFAULT_BYTES
#define MU_VKM_RING_STAGING_DEFAULT_BYTES (8u * 1024u * 1024u)
#endif
#ifndef MU_VKM_FRAME_DESC_MAX_SETS
#define MU_VKM_FRAME_DESC_MAX_SETS        256u
#endif
#ifndef MU_VKM_PERSIST_DESC_MAX_SETS
#define MU_VKM_PERSIST_DESC_MAX_SETS      512u
#endif
#ifndef MU_VKM_DELETE_QUEUE_CAP
#define MU_VKM_DELETE_QUEUE_CAP           1024u
#endif
#ifndef MU_VKM_CPU_FRAME_ARENA_BYTES
#define MU_VKM_CPU_FRAME_ARENA_BYTES      (64u * 1024u)
#endif
#ifndef MU_VKM_MAX_UPLOADS_PER_FRAME
#define MU_VKM_MAX_UPLOADS_PER_FRAME      256u
#endif

/* Fixed descriptor sets & bindings (mirrors shaders/mu_vk_mobile_common.glsl) */
#define MU_SET_FRAME           0u
#define MU_BIND_FRAME_UBO      0u
#define MU_BIND_FRAME_SHADOW   1u
#define MU_BIND_FRAME_TEX0     2u
#define MU_BIND_FRAME_TEX1     3u

#define MU_SET_MATERIAL        1u
#define MU_BIND_MAT_TEX0       0u
#define MU_BIND_MAT_TEX1       1u
#define MU_BIND_MAT_TEX2       2u
#define MU_BIND_MAT_TEX3       3u
#define MU_BIND_MAT_UBO        4u
#define MU_BIND_MAT_INPUT0     5u
#define MU_BIND_MAT_INPUT1     6u

#define MU_SET_DRAW            2u
#define MU_BIND_DRAW_UBO       0u

#define MU_VKM_ATT_UNUSED      UINT32_MAX

/* ----------------------------------------------------------------------- */
/* Typed opaque handles (64-bit generational via mu_handle_pool)           */
/* ----------------------------------------------------------------------- */

typedef struct Buf     { mu_handle_t h; } Buf;
typedef struct Img     { mu_handle_t h; } Img;
typedef struct ImgView { mu_handle_t h; } ImgView;
typedef struct Sampler { mu_handle_t h; } Sampler;
typedef struct Pass    { mu_handle_t h; } Pass;
typedef struct Fb      { mu_handle_t h; } Fb;
typedef struct Pipe    { mu_handle_t h; } Pipe;
typedef struct Set     { mu_handle_t h; } Set;
typedef struct Shader  { VkShaderModule mod; } Shader;

#define BUF_NULL     ((Buf){ MU_HANDLE_INVALID })
#define IMG_NULL     ((Img){ MU_HANDLE_INVALID })
#define VIEW_NULL    ((ImgView){ MU_HANDLE_INVALID })
#define SAMPLER_NULL ((Sampler){ MU_HANDLE_INVALID })
#define PASS_NULL    ((Pass){ MU_HANDLE_INVALID })
#define FB_NULL      ((Fb){ MU_HANDLE_INVALID })
#define PIPE_NULL    ((Pipe){ MU_HANDLE_INVALID })
#define SET_NULL     ((Set){ MU_HANDLE_INVALID })
#define SHADER_NULL  ((Shader){ VK_NULL_HANDLE })

MU_FORCE_INLINE bool buf_valid(Buf x)         { return x.h != MU_HANDLE_INVALID; }
MU_FORCE_INLINE bool img_valid(Img x)         { return x.h != MU_HANDLE_INVALID; }
MU_FORCE_INLINE bool view_valid(ImgView x)    { return x.h != MU_HANDLE_INVALID; }
MU_FORCE_INLINE bool sampler_valid(Sampler x) { return x.h != MU_HANDLE_INVALID; }
MU_FORCE_INLINE bool pass_valid(Pass x)       { return x.h != MU_HANDLE_INVALID; }
MU_FORCE_INLINE bool fb_valid(Fb x)           { return x.h != MU_HANDLE_INVALID; }
MU_FORCE_INLINE bool pipe_valid(Pipe x)       { return x.h != MU_HANDLE_INVALID; }
MU_FORCE_INLINE bool set_valid(Set x)         { return x.h != MU_HANDLE_INVALID; }
MU_FORCE_INLINE bool shader_valid(Shader x)   { return x.mod != VK_NULL_HANDLE; }

/* ----------------------------------------------------------------------- */
/* Layer enums (Vulkan values directly -> zero translation overhead)       */
/* ----------------------------------------------------------------------- */

typedef enum GpuStatus {
    GPU_OK             = 0,
    GPU_SUBOPTIMAL     = 1,
    GPU_OUT_OF_DATE    = 2,
    GPU_ERR_ARGS       = -1,
    GPU_ERR_INIT       = -2,
    GPU_ERR_NO_DEVICE  = -3,
    GPU_ERR_OOM        = -4,
    GPU_ERR_SWAPCHAIN  = -5,
    GPU_ERR_PIPELINE   = -6,
    GPU_ERR_LOST       = -7,
    GPU_ERR_IO         = -8
} GpuStatus;

typedef enum Format {
    FORMAT_UNDEFINED           = VK_FORMAT_UNDEFINED,
    FORMAT_R8_UNORM            = VK_FORMAT_R8_UNORM,
    FORMAT_R8G8_UNORM          = VK_FORMAT_R8G8_UNORM,
    FORMAT_R8G8B8A8_UNORM      = VK_FORMAT_R8G8B8A8_UNORM,
    FORMAT_R8G8B8A8_SRGB       = VK_FORMAT_R8G8B8A8_SRGB,
    FORMAT_B8G8R8A8_UNORM      = VK_FORMAT_B8G8R8A8_UNORM,
    FORMAT_B8G8R8A8_SRGB       = VK_FORMAT_B8G8R8A8_SRGB,
    FORMAT_R16G16B16A16_SFLOAT = VK_FORMAT_R16G16B16A16_SFLOAT,
    FORMAT_R32_SFLOAT          = VK_FORMAT_R32_SFLOAT,
    FORMAT_R32G32_SFLOAT       = VK_FORMAT_R32G32_SFLOAT,
    FORMAT_R32G32B32_SFLOAT    = VK_FORMAT_R32G32B32_SFLOAT,
    FORMAT_R32G32B32A32_SFLOAT = VK_FORMAT_R32G32B32A32_SFLOAT,
    FORMAT_D16_UNORM           = VK_FORMAT_D16_UNORM,
    FORMAT_D24_UNORM_S8_UINT   = VK_FORMAT_D24_UNORM_S8_UINT,
    FORMAT_D32_SFLOAT          = VK_FORMAT_D32_SFLOAT
} Format;

typedef enum Aspect {
    ASPECT_COLOR   = VK_IMAGE_ASPECT_COLOR_BIT,
    ASPECT_DEPTH   = VK_IMAGE_ASPECT_DEPTH_BIT,
    ASPECT_STENCIL = VK_IMAGE_ASPECT_STENCIL_BIT
} Aspect;

typedef enum MemUsage {
    MEM_GPU_ONLY  = 0,
    MEM_CPU_TO_GPU= 1,
    MEM_GPU_TO_CPU= 2,
    MEM_LAZY_GPU  = 3  /* TBDR transient; auto-falls back to GPU_ONLY */
} MemUsage;

typedef enum BufUsage {
    BUF_VERTEX   = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
    BUF_INDEX    = VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
    BUF_UNIFORM  = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
    BUF_STORAGE  = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
    BUF_SRC      = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
    BUF_DST      = VK_BUFFER_USAGE_TRANSFER_DST_BIT
} BufUsage;

typedef enum ImgUsage {
    IMG_SAMPLED    = VK_IMAGE_USAGE_SAMPLED_BIT,
    IMG_STORAGE    = VK_IMAGE_USAGE_STORAGE_BIT,
    IMG_COLOR_ATT  = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
    IMG_DEPTH_ATT  = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
    IMG_INPUT_ATT  = VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT,
    IMG_TRANSIENT  = VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT,
    IMG_SRC        = VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
    IMG_DST        = VK_IMAGE_USAGE_TRANSFER_DST_BIT
} ImgUsage;

typedef enum ImgLayout {
    LAYOUT_UNDEFINED         = VK_IMAGE_LAYOUT_UNDEFINED,
    LAYOUT_GENERAL           = VK_IMAGE_LAYOUT_GENERAL,
    LAYOUT_COLOR_ATT         = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
    LAYOUT_DEPTH_ATT         = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
    LAYOUT_SHADER_READ       = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
    LAYOUT_TRANSFER_SRC      = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
    LAYOUT_TRANSFER_DST      = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
    LAYOUT_PRESENT           = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR
} ImgLayout;

typedef enum LoadOp {
    LOAD_OP_LOAD      = VK_ATTACHMENT_LOAD_OP_LOAD,
    LOAD_OP_CLEAR     = VK_ATTACHMENT_LOAD_OP_CLEAR,
    LOAD_OP_DONT_CARE = VK_ATTACHMENT_LOAD_OP_DONT_CARE
} LoadOp;

typedef enum StoreOp {
    STORE_OP_STORE     = VK_ATTACHMENT_STORE_OP_STORE,
    STORE_OP_DONT_CARE = VK_ATTACHMENT_STORE_OP_DONT_CARE
} StoreOp;

typedef enum DescSetSlot {
    DESC_SET_FRAME    = MU_SET_FRAME,
    DESC_SET_MATERIAL = MU_SET_MATERIAL
} DescSetSlot;

typedef enum IndexType {
    INDEX_U16 = VK_INDEX_TYPE_UINT16,
    INDEX_U32 = VK_INDEX_TYPE_UINT32
} IndexType;

typedef enum Topology {
    TOPO_TRI_LIST  = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
    TOPO_TRI_STRIP = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
    TOPO_LINE_LIST = VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
    TOPO_LINE_STRIP= VK_PRIMITIVE_TOPOLOGY_LINE_STRIP,
    TOPO_POINT_LIST= VK_PRIMITIVE_TOPOLOGY_POINT_LIST
} Topology;

typedef enum CullMode {
    CULL_NONE  = VK_CULL_MODE_NONE,
    CULL_FRONT = VK_CULL_MODE_FRONT_BIT,
    CULL_BACK  = VK_CULL_MODE_BACK_BIT
} CullMode;

typedef enum CompareOp {
    CMP_NEVER        = VK_COMPARE_OP_NEVER,
    CMP_LESS         = VK_COMPARE_OP_LESS,
    CMP_EQUAL        = VK_COMPARE_OP_EQUAL,
    CMP_LESS_OR_EQ   = VK_COMPARE_OP_LESS_OR_EQUAL,
    CMP_GREATER      = VK_COMPARE_OP_GREATER,
    CMP_GREATER_OR_EQ= VK_COMPARE_OP_GREATER_OR_EQUAL,
    CMP_ALWAYS       = VK_COMPARE_OP_ALWAYS
} CompareOp;

typedef enum Filter {
    FILTER_NEAREST = VK_FILTER_NEAREST,
    FILTER_LINEAR  = VK_FILTER_LINEAR
} Filter;

typedef enum AddressMode {
    ADDR_REPEAT = VK_SAMPLER_ADDRESS_MODE_REPEAT,
    ADDR_CLAMP  = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
    ADDR_MIRROR = VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT
} AddressMode;

typedef enum BlendPreset {
    BLEND_NONE = 0,
    BLEND_ALPHA,
    BLEND_PREMUL,
    BLEND_ADD
} BlendPreset;

typedef enum VertexLayoutPreset {
    VERTEX_LAYOUT_NONE = 0,          /* fullscreen tri / SSBO pulling */
    VERTEX_LAYOUT_POS3_UV2_COL4,     /* 24 B: f3 pos, f2 uv, u8x4 col */
    VERTEX_LAYOUT_POS3_NORM3_UV2,    /* 32 B: f3 pos, f3 norm, f2 uv */
    VERTEX_LAYOUT_POS3_NORM3_TAN4_UV2,/* 48 B: f3 pos, f3 norm, f4 tan, f2 uv */
    VERTEX_LAYOUT_POS2_UV2_COL4,     /* 20 B: f2 pos, f2 uv, u8x4 col (2D/UI) */
    VERTEX_LAYOUT_CUSTOM
} VertexLayoutPreset;

typedef enum PreTransform {
    PRE_TRANSFORM_0   = 0,
    PRE_TRANSFORM_90  = 1,
    PRE_TRANSFORM_180 = 2,
    PRE_TRANSFORM_270 = 3
} PreTransform;

/* ----------------------------------------------------------------------- */
/* Descriptors (creation structs)                                          */
/* ----------------------------------------------------------------------- */

typedef struct CtxDesc {
    const char        *app_name;
    const char *const *instance_exts;
    uint32_t           instance_ext_count;
    bool               enable_validation;
    uint64_t           ring_ubo_bytes;      /* 0 -> default 128 KB */
    uint64_t           ring_vertex_bytes;   /* 0 -> default 4 MB */
    uint64_t           ring_staging_bytes;  /* 0 -> default 8 MB */
    const char        *pipeline_cache_path; /* optional; auto-load if present */
#if MU_VKM_PROFILE
    uint64_t           mem_budget_cap_bytes;/* 0 -> use device heap budget only */
    uint32_t           mem_warn_pct;        /* 0 -> 75 */
    uint32_t           mem_crit_pct;        /* 0 -> 90 */
#endif
} CtxDesc;

typedef struct BufDesc {
    uint64_t size;
    uint32_t usage;      /* BufUsage bitmask */
    MemUsage mem;
    bool     mapped;     /* persistently map if CPU-visible */
} BufDesc;

typedef struct ImgDesc {
    uint32_t width;
    uint32_t height;
    uint32_t depth;      /* 0 -> 1 */
    uint32_t mips;       /* 0 -> 1 */
    uint32_t layers;     /* 0 -> 1 */
    uint32_t samples;    /* 0 -> 1 (VK_SAMPLE_COUNT_1_BIT) */
    Format   format;
    uint32_t usage;      /* ImgUsage bitmask */
    MemUsage mem;        /* use MEM_LAZY_GPU for TBDR transient */
    uint32_t aspect;     /* 0 -> auto from format */
} ImgDesc;

typedef struct ImgViewDesc {
    Format          format;      /* FORMAT_UNDEFINED -> image format */
    uint32_t        aspect;      /* 0 -> image aspect */
    uint32_t        base_mip;
    uint32_t        mip_count;   /* 0 -> remaining */
    uint32_t        base_layer;
    uint32_t        layer_count; /* 0 -> remaining */
    VkImageViewType view_type;   /* 0 -> VK_IMAGE_VIEW_TYPE_2D */
} ImgViewDesc;

typedef struct SamplerDesc {
    Filter      min_filter;
    Filter      mag_filter;
    Filter      mip_filter;
    AddressMode addr_u;
    AddressMode addr_v;
    AddressMode addr_w;
    bool        compare_enable;
    CompareOp   compare_op;
    float       max_aniso;   /* <= 1.0 disables anisotropy */
    float       max_lod;     /* 0 -> VK_LOD_CLAMP_NONE */
} SamplerDesc;

typedef struct AttDesc {
    Format    format;
    uint32_t  samples;       /* 0 -> 1 */
    LoadOp    load_op;
    StoreOp   store_op;
    LoadOp    stencil_load;  /* default DONT_CARE */
    StoreOp   stencil_store; /* default DONT_CARE */
    ImgLayout initial_layout;
    ImgLayout final_layout;
} AttDesc;

typedef struct SubpassDesc {
    uint32_t color_count;
    uint32_t color_atts[MU_VKM_MAX_ATTACHMENTS];
    uint32_t resolve_atts[MU_VKM_MAX_ATTACHMENTS]; /* set enabled by has_resolve */
    bool     has_resolve;
    uint32_t depth_att;                            /* MU_VKM_ATT_UNUSED if none */
    uint32_t input_count;
    uint32_t input_atts[MU_VKM_MAX_ATTACHMENTS];
} SubpassDesc;

typedef struct SubpassDepDesc {
    uint32_t             src_subpass; /* VK_SUBPASS_EXTERNAL allowed */
    uint32_t             dst_subpass;
    VkPipelineStageFlags src_stage;
    VkPipelineStageFlags dst_stage;
    VkAccessFlags        src_access;
    VkAccessFlags        dst_access;
    VkDependencyFlags    flags;       /* e.g. VK_DEPENDENCY_BY_REGION_BIT */
} SubpassDepDesc;

typedef struct PassDesc {
    uint32_t       att_count;
    AttDesc        atts[MU_VKM_MAX_ATTACHMENTS];
    uint32_t       subpass_count; /* 0 -> single subpass referencing color 0..N */
    SubpassDesc    subpasses[MU_VKM_MAX_SUBPASSES];
    uint32_t       dep_count;
    SubpassDepDesc deps[MU_VKM_MAX_SUBPASS_DEPS];
} PassDesc;

typedef struct VertexBinding {
    uint32_t binding;
    uint32_t stride;
    bool     per_instance;
} VertexBinding;

typedef struct VertexAttr {
    uint32_t location;
    uint32_t binding;
    Format   format;
    uint32_t offset;
} VertexAttr;

typedef struct PipeDesc {
    Shader             vs;
    Shader             fs;
    const char        *vs_entry;      /* NULL -> "main" */
    const char        *fs_entry;      /* NULL -> "main" */
    Pass               pass;
    uint32_t           subpass;
    uint32_t           color_count;   /* 0 -> 1 */
    uint32_t           samples;       /* 0 -> 1 */
    VertexLayoutPreset vertex_layout;
    uint32_t           vb_count;      /* used when VERTEX_LAYOUT_CUSTOM */
    VertexBinding      vbs[MU_VKM_MAX_VERTEX_BINDINGS];
    uint32_t           va_count;      /* used when VERTEX_LAYOUT_CUSTOM */
    VertexAttr         vas[MU_VKM_MAX_VERTEX_ATTRS];
    Topology           topology;
    CullMode           cull;
    bool               front_cw;
    bool               depth_test;
    bool               depth_write;
    CompareOp          depth_op;      /* 0 -> CMP_LESS_OR_EQ */
    BlendPreset        blend;
    bool               push_vert;     /* enable push constants in VS */
    bool               push_frag;     /* enable push constants in FS */
} PipeDesc;

typedef struct ClearValue {
    union {
        float    color[4];
        struct { float depth; uint32_t stencil; } ds;
    };
} ClearValue;

typedef struct StagingSlice {
    void    *ptr;
    VkBuffer buf;
    uint64_t offset;
    uint64_t size;
} StagingSlice;

/* ----------------------------------------------------------------------- */
/* Internal runtime state (transparent Ctx for zero-alloc stack ownership) */
/* ----------------------------------------------------------------------- */

typedef struct RingSlice {
    VkBuffer  buf;
    void     *vma_alloc;  /* VmaAllocation */
    uint8_t  *mapped;
    uint64_t  cap;
    uint64_t  head;
} RingSlice;

typedef struct FrameSlot {
    VkFence          fence;
    VkSemaphore      img_available;
    VkCommandPool    cmd_pool;
    VkCommandBuffer  cmd_main;
    VkCommandBuffer  cmd_upload;
    VkDescriptorPool desc_pool;       /* Option D transient pool (reset on fence) */
    RingSlice        ubo;
    RingSlice        vertex;
    RingSlice        staging;
    uint64_t         seq;
    bool             submitted;
    bool             has_uploads;
    bool             upload_open;
} FrameSlot;

typedef struct CmdFnTable {
    PFN_vkCmdBindPipeline        bind_pipeline;
    PFN_vkCmdBindDescriptorSets  bind_desc_sets;
    PFN_vkCmdPushConstants       push_constants;
    PFN_vkCmdBindVertexBuffers   bind_vertex_buffers;
    PFN_vkCmdBindIndexBuffer     bind_index_buffer;
    PFN_vkCmdDraw                draw;
    PFN_vkCmdDrawIndexed         draw_indexed;
    PFN_vkCmdSetViewport         set_viewport;
    PFN_vkCmdSetScissor          set_scissor;
    PFN_vkCmdBeginRenderPass     begin_render_pass;
    PFN_vkCmdNextSubpass         next_subpass;
    PFN_vkCmdEndRenderPass       end_render_pass;
    PFN_vkCmdPipelineBarrier     pipeline_barrier;
    PFN_vkCmdCopyBuffer          copy_buffer;
    PFN_vkCmdCopyBufferToImage   copy_buffer_to_image;
    PFN_vkCmdDispatch            dispatch;
#if MU_VKM_PROFILE
    PFN_vkCmdWriteTimestamp      write_timestamp;
    PFN_vkCmdResetQueryPool      reset_query_pool;
#endif
} CmdFnTable;

typedef struct Caps {
    uint32_t vendor_id;
    uint32_t device_id;
    uint8_t  pipeline_cache_uuid[VK_UUID_SIZE];
    uint32_t api_version;
    uint32_t min_ubo_align;
    uint32_t max_bound_sets;
    uint32_t max_push_bytes;
    float    max_aniso;
    bool     has_lazy_memory;
    bool     has_validation;
    char     device_name[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE];
} Caps;

typedef struct Ctx Ctx;

typedef struct Cmd {
    Ctx             *ctx;
    VkCommandBuffer  cb;
    const CmdFnTable *fn;
    VkPipelineLayout pipe_layout;
    VkPipeline       last_pipe;
    uint32_t         pass_w;
    uint32_t         pass_h;
    bool             in_pass;
    bool             push_vert;
    bool             push_frag;
    uint32_t         subpass;
    Pass             active_pass;
} Cmd;

struct Ctx {
    /* Core Vulkan objects */
    VkInstance       instance;
    VkDebugUtilsMessengerEXT debug_messenger;
    VkPhysicalDevice phys;
    VkDevice         device;
    VkQueue          queue;
    uint32_t         queue_family;
    void            *vma;              /* VmaAllocator */
    VkPipelineCache  pipe_cache;
    PFN_vkGetInstanceProcAddr get_instance_proc;
    CmdFnTable       cmd_fn;
    Caps             caps;

    /* Option A + D fixed descriptor infrastructure */
    VkDescriptorSetLayout set_layouts[3]; /* 0=frame, 1=material/pass, 2=draw */
    VkPipelineLayout      pipe_layout;
    VkDescriptorPool      persist_desc_pool;
    Set                   draw_set;       /* single persistent dynamic UBO set */
    VkDescriptorSet       draw_vk_set;

    /* Swapchain (NULL surface = headless offscreen mode) */
    VkSurfaceKHR     surface;
    VkSwapchainKHR   swapchain;
    VkFormat         swap_format;
    VkExtent2D       swap_extent;
    PreTransform     swap_transform;
    uint32_t         swap_count;
    uint32_t         swap_image_index;
    uint32_t         swap_gen;         /* bumped on resize/detach to invalidate FBs */
    VkImage          swap_images[MU_VKM_MAX_SWAPCHAIN_IMAGES];
    ImgView          swap_views[MU_VKM_MAX_SWAPCHAIN_IMAGES];
    VkSemaphore      render_finished[MU_VKM_MAX_SWAPCHAIN_IMAGES];
    bool             swap_acquired;

    /* Frame slots & retirement */
    FrameSlot        frames[MU_VKM_FRAMES_IN_FLIGHT];
    uint32_t         frame_index;
    uint64_t         next_seq;
    uint64_t         completed_seq;
    bool             in_frame;
    Cmd              cmd;

    /* mu_lib containers */
    mu_handle_pool   bufs;
    mu_handle_pool   imgs;
    mu_handle_pool   views;
    mu_handle_pool   samplers;
    mu_handle_pool   passes;
    mu_handle_pool   fbs;
    mu_handle_pool   pipes;
    mu_handle_pool   sets;
    mu_swiss_map     pass_cache;       /* hash -> Pass.h */
    mu_swiss_map     fb_cache;         /* hash -> Fb.h */
    mu_swiss_map     sampler_cache;    /* hash -> Sampler.h */
    mu_deferred_free delete_queue;
    mu_frame_arena   cpu_arenas[MU_VKM_FRAMES_IN_FLIGHT];

    /* Runtime stats */
    uint64_t         total_frames;
    uint32_t         last_reaped;
    GpuStatus        last_error;
    bool             initialized;
#if MU_VKM_PROFILE
    struct VkmProf  *prof;
#endif
};

/* ----------------------------------------------------------------------- */
/* Cold/lifecycle API (implemented in mu_vk_mobile_impl.cpp)               */
/* ----------------------------------------------------------------------- */

GpuStatus init_ctx(Ctx *c, const CtxDesc *desc);
void      shutdown_ctx(Ctx *c); /* idempotent; drains delete queue */

GpuStatus pipeline_cache_load(Ctx *c, const char *path);
GpuStatus pipeline_cache_save(Ctx *c, const char *path);

GpuStatus swapchain_attach(Ctx *c, VkSurfaceKHR surface, uint32_t w, uint32_t h);
void      swapchain_detach(Ctx *c); /* suspend: keeps pipelines & CPU state */
GpuStatus swapchain_resize(Ctx *c, uint32_t w, uint32_t h);
ImgView   swapchain_current_view(const Ctx *c);
void      pre_rotate_mat4(PreTransform rot, float out_m[16]);

/* Resources (VMA-backed) */
Buf       buf_create(Ctx *c, const BufDesc *desc);
void     *buf_map(const Ctx *c, Buf b);
void      buf_destroy(Ctx *c, Buf b); /* deferred */

Img       img_create(Ctx *c, const ImgDesc *desc, ImgView *out_default_view);
ImgView   img_view_create(Ctx *c, Img img, const ImgViewDesc *desc);
void      img_destroy(Ctx *c, Img img);     /* deferred */
void      img_view_destroy(Ctx *c, ImgView v); /* deferred */
bool      img_readback(Ctx *c, Img img, void *out_bytes, uint64_t size); /* sync helper for tests */

Sampler   sampler_get(Ctx *c, const SamplerDesc *desc); /* cached via mu_swiss_map */

/* Per-frame linear rings & staging (zero-copy) */
void     *ubo_ring_alloc(Ctx *c, uint32_t size, uint32_t *out_offset);
uint32_t  ubo_ring_write(Ctx *c, const void *data, uint32_t size);
void     *vbo_ring_alloc(Ctx *c, uint32_t size, uint32_t align, VkBuffer *out_buf, uint32_t *out_off);
bool      staging_alloc(Ctx *c, uint64_t size, uint32_t align, StagingSlice *out);
void      buf_upload(Ctx *c, Buf dst, uint64_t dst_off, const void *data, uint64_t size);
void      img_upload_2d(Ctx *c, Img dst, uint32_t w, uint32_t h, uint32_t mip, const void *pixels, uint64_t bytes);

/* Descriptors (Option A + D) */
Set       desc_alloc_persist(Ctx *c, DescSetSlot slot);
void      desc_free_persist(Ctx *c, Set s); /* deferred */
Set       desc_alloc_frame(Ctx *c, DescSetSlot slot); /* transient; reset on fence */
void      desc_write_ubo(Ctx *c, Set s, uint32_t binding, Buf b, uint64_t off, uint64_t range);
void      desc_write_img(Ctx *c, Set s, uint32_t binding, ImgView v, Sampler samp);
void      desc_write_input(Ctx *c, Set s, uint32_t binding, ImgView v);

/* RenderPass, Framebuffer & Pipelines */
Pass      pass_get(Ctx *c, const PassDesc *desc);
Fb        fb_get(Ctx *c, Pass pass, const ImgView *atts, uint32_t count,
                 uint32_t w, uint32_t h, uint32_t layers);
Shader    shader_create(Ctx *c, const void *spv, size_t bytes);
void      shader_destroy(Ctx *c, Shader sh);
Pipe      pipe_create(Ctx *c, const PipeDesc *desc);
uint32_t  pipe_warm(Ctx *c, const PipeDesc *descs, uint32_t count);
void      pipe_destroy(Ctx *c, Pipe p); /* deferred */

/* Frame loop */
GpuStatus frame_begin(Ctx *c);
GpuStatus frame_end(Ctx *c);

/* Internal handle resolvers (used by static inline recording helpers) */
VkBuffer        vkm__buf_vk(const Ctx *c, Buf b);
VkImage         vkm__img_vk(const Ctx *c, Img i);
VkRenderPass    vkm__pass_vk(const Ctx *c, Pass p);
VkFramebuffer   vkm__fb_vk(const Ctx *c, Fb f);
VkPipeline      vkm__pipe_vk(const Ctx *c, Pipe p);
VkShaderStageFlags vkm__pipe_push_stages(const Ctx *c, Pipe p);
VkDescriptorSet vkm__set_vk(const Ctx *c, Set s);
void            vkm__fb_extent(const Ctx *c, Fb f, uint32_t *w, uint32_t *h);
uint32_t        vkm__img_aspect(const Ctx *c, Img i);

#if MU_VKM_PROFILE
void vkm_prof__cnt_pass(Ctx *c);
void vkm_prof__cnt_subpass(Ctx *c);
void vkm_prof__cnt_pipe(Ctx *c, bool skipped);
void vkm_prof__cnt_set(Ctx *c);
void vkm_prof__cnt_push(Ctx *c, uint32_t bytes);
void vkm_prof__cnt_draw(Ctx *c, uint32_t verts, uint32_t inst, bool indexed);
void vkm_prof__cnt_barrier(Ctx *c);
#define VKM_CNT_PASS(c)             vkm_prof__cnt_pass(c)
#define VKM_CNT_SUBPASS(c)          vkm_prof__cnt_subpass(c)
#define VKM_CNT_PIPE(c, skipped)    vkm_prof__cnt_pipe(c, skipped)
#define VKM_CNT_SET(c)              vkm_prof__cnt_set(c)
#define VKM_CNT_PUSH(c, bytes)      vkm_prof__cnt_push(c, bytes)
#define VKM_CNT_DRAW(c, n, i, idx)  vkm_prof__cnt_draw(c, n, i, idx)
#define VKM_CNT_BARRIER(c)          vkm_prof__cnt_barrier(c)
#else
#define VKM_CNT_PASS(c)             ((void)0)
#define VKM_CNT_SUBPASS(c)          ((void)0)
#define VKM_CNT_PIPE(c, skipped)    ((void)0)
#define VKM_CNT_SET(c)              ((void)0)
#define VKM_CNT_PUSH(c, bytes)      ((void)0)
#define VKM_CNT_DRAW(c, n, i, idx)  ((void)0)
#define VKM_CNT_BARRIER(c)          ((void)0)
#endif

/* ----------------------------------------------------------------------- */
/* Hot-path static inline recording helpers (zero-branch in release)       */
/* ----------------------------------------------------------------------- */

MU_FORCE_INLINE void cmd_set_viewport(Cmd *cmd, float x, float y, float w, float h,
                                      float min_depth, float max_depth)
{
    MU_ASSERT(cmd && cmd->cb);
    VkViewport vp = { x, y, w, h, min_depth, max_depth };
    cmd->fn->set_viewport(cmd->cb, 0u, 1u, &vp);
}

MU_FORCE_INLINE void cmd_set_scissor(Cmd *cmd, int32_t x, int32_t y, uint32_t w, uint32_t h)
{
    MU_ASSERT(cmd && cmd->cb);
    VkRect2D sc = { { x, y }, { w, h } };
    cmd->fn->set_scissor(cmd->cb, 0u, 1u, &sc);
}

MU_FORCE_INLINE void pass_begin(Cmd *cmd, Pass p, Fb fb,
                                const ClearValue *clears, uint32_t clear_count)
{
    MU_ASSERT(cmd && cmd->cb && !cmd->in_pass && pass_valid(p) && fb_valid(fb));
    uint32_t w = 0u, h = 0u;
    vkm__fb_extent(cmd->ctx, fb, &w, &h);
    VkRenderPassBeginInfo bi;
    bi.sType           = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    bi.pNext           = NULL;
    bi.renderPass      = vkm__pass_vk(cmd->ctx, p);
    bi.framebuffer     = vkm__fb_vk(cmd->ctx, fb);
    bi.renderArea      = (VkRect2D){ { 0, 0 }, { w, h } };
    bi.clearValueCount = clear_count;
    bi.pClearValues    = (const VkClearValue *)clears;
    cmd->fn->begin_render_pass(cmd->cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
    cmd->in_pass     = true;
    cmd->subpass     = 0u;
    cmd->active_pass = p;
    cmd->pass_w      = w;
    cmd->pass_h      = h;
    cmd->last_pipe   = VK_NULL_HANDLE;
    VKM_CNT_PASS(cmd->ctx);
    cmd_set_viewport(cmd, 0.0f, 0.0f, (float)w, (float)h, 0.0f, 1.0f);
    cmd_set_scissor(cmd, 0, 0, w, h);
}

MU_FORCE_INLINE void pass_next_subpass(Cmd *cmd)
{
    MU_ASSERT(cmd && cmd->in_pass);
    cmd->fn->next_subpass(cmd->cb, VK_SUBPASS_CONTENTS_INLINE);
    ++cmd->subpass;
    cmd->last_pipe = VK_NULL_HANDLE;
    VKM_CNT_SUBPASS(cmd->ctx);
}

MU_FORCE_INLINE void pass_end(Cmd *cmd)
{
    MU_ASSERT(cmd && cmd->in_pass);
    cmd->fn->end_render_pass(cmd->cb);
    cmd->in_pass     = false;
    cmd->active_pass = PASS_NULL;
    cmd->last_pipe   = VK_NULL_HANDLE;
}

MU_FORCE_INLINE void cmd_bind_pipe(Cmd *cmd, Pipe p)
{
    MU_ASSERT(cmd && cmd->cb && pipe_valid(p));
    VkPipeline vp = vkm__pipe_vk(cmd->ctx, p);
    if (MU_LIKELY(vp != cmd->last_pipe)) {
        cmd->fn->bind_pipeline(cmd->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, vp);
        cmd->last_pipe = vp;
        VkShaderStageFlags st = vkm__pipe_push_stages(cmd->ctx, p);
        cmd->push_vert = (st & VK_SHADER_STAGE_VERTEX_BIT) != 0u;
        cmd->push_frag = (st & VK_SHADER_STAGE_FRAGMENT_BIT) != 0u;
        VKM_CNT_PIPE(cmd->ctx, false);
    } else {
        VKM_CNT_PIPE(cmd->ctx, true);
    }
}

MU_FORCE_INLINE void cmd_bind_set(Cmd *cmd, uint32_t set_idx, Set s)
{
    MU_ASSERT(cmd && cmd->cb && set_idx < 3u && set_valid(s));
    VkDescriptorSet ds = vkm__set_vk(cmd->ctx, s);
    cmd->fn->bind_desc_sets(cmd->cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
                            cmd->pipe_layout, set_idx, 1u, &ds, 0u, NULL);
    VKM_CNT_SET(cmd->ctx);
}

MU_FORCE_INLINE void cmd_bind_set_dyn(Cmd *cmd, uint32_t set_idx, Set s,
                                      const uint32_t *dyn_offs, uint32_t count)
{
    MU_ASSERT(cmd && cmd->cb && set_idx < 3u && set_valid(s));
    VkDescriptorSet ds = vkm__set_vk(cmd->ctx, s);
    cmd->fn->bind_desc_sets(cmd->cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
                            cmd->pipe_layout, set_idx, 1u, &ds, count, dyn_offs);
    VKM_CNT_SET(cmd->ctx);
}

MU_FORCE_INLINE void cmd_bind_draw_ubo(Cmd *cmd, uint32_t dyn_offset)
{
    MU_ASSERT(cmd && cmd->cb);
    VkDescriptorSet ds = cmd->ctx->draw_vk_set;
    cmd->fn->bind_desc_sets(cmd->cb, VK_PIPELINE_BIND_POINT_GRAPHICS,
                            cmd->pipe_layout, MU_SET_DRAW, 1u, &ds, 1u, &dyn_offset);
    VKM_CNT_SET(cmd->ctx);
}

MU_FORCE_INLINE void cmd_push(Cmd *cmd, const void *data, uint32_t bytes)
{
    MU_ASSERT(cmd && cmd->cb && bytes <= MU_VKM_PUSH_BYTES);
    /* Shared VkPipelineLayout declares a single VERTEX|FRAGMENT push range (VUID-01796). */
    cmd->fn->push_constants(cmd->cb, cmd->pipe_layout,
                            VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                            0u, bytes, data);
    VKM_CNT_PUSH(cmd->ctx, bytes);
}

MU_FORCE_INLINE void cmd_bind_vb(Cmd *cmd, uint32_t binding, Buf b, uint64_t off)
{
    MU_ASSERT(cmd && cmd->cb && buf_valid(b));
    VkBuffer vb = vkm__buf_vk(cmd->ctx, b);
    cmd->fn->bind_vertex_buffers(cmd->cb, binding, 1u, &vb, &off);
}

MU_FORCE_INLINE void cmd_bind_vb_raw(Cmd *cmd, uint32_t binding, VkBuffer vb, uint64_t off)
{
    MU_ASSERT(cmd && cmd->cb && vb != VK_NULL_HANDLE);
    cmd->fn->bind_vertex_buffers(cmd->cb, binding, 1u, &vb, &off);
}

MU_FORCE_INLINE void cmd_bind_ib(Cmd *cmd, Buf b, uint64_t off, IndexType type)
{
    MU_ASSERT(cmd && cmd->cb && buf_valid(b));
    cmd->fn->bind_index_buffer(cmd->cb, vkm__buf_vk(cmd->ctx, b), off, (VkIndexType)type);
}

MU_FORCE_INLINE void draw_n(Cmd *cmd, uint32_t vert_count)
{
    MU_ASSERT(cmd && cmd->in_pass);
    cmd->fn->draw(cmd->cb, vert_count, 1u, 0u, 0u);
    VKM_CNT_DRAW(cmd->ctx, vert_count, 1u, false);
}

MU_FORCE_INLINE void draw_indexed(Cmd *cmd, uint32_t idx_count, uint32_t inst_count,
                                  uint32_t first_idx, int32_t vert_off, uint32_t first_inst)
{
    MU_ASSERT(cmd && cmd->in_pass);
    cmd->fn->draw_indexed(cmd->cb, idx_count, inst_count, first_idx, vert_off, first_inst);
    VKM_CNT_DRAW(cmd->ctx, idx_count, inst_count, true);
}

MU_FORCE_INLINE void cmd_barrier_img(Cmd *cmd, Img img,
                                     ImgLayout old_l, ImgLayout new_l,
                                     VkPipelineStageFlags src_stage,
                                     VkPipelineStageFlags dst_stage,
                                     VkAccessFlags src_access,
                                     VkAccessFlags dst_access)
{
    MU_ASSERT(cmd && cmd->cb && !cmd->in_pass && img_valid(img));
    VkImageMemoryBarrier b;
    b.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.pNext               = NULL;
    b.srcAccessMask       = src_access;
    b.dstAccessMask       = dst_access;
    b.oldLayout           = (VkImageLayout)old_l;
    b.newLayout           = (VkImageLayout)new_l;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image               = vkm__img_vk(cmd->ctx, img);
    b.subresourceRange    = (VkImageSubresourceRange){
        vkm__img_aspect(cmd->ctx, img), 0u, VK_REMAINING_MIP_LEVELS, 0u, VK_REMAINING_ARRAY_LAYERS
    };
    cmd->fn->pipeline_barrier(cmd->cb, src_stage, dst_stage, 0u,
                              0u, NULL, 0u, NULL, 1u, &b);
    VKM_CNT_BARRIER(cmd->ctx);
}

#ifdef __cplusplus
}
#endif

#endif /* MU_VK_MOBILE_H */
