/*
 * mu_vk.h -- thin Vulkan 1.3 renderer layer over mu.
 *
 * Declarations only. The implementation is compiled as C++ (VMA requires C++)
 * and is exposed through extern "C"; VMA and volk are never visible here.
 * See mu_vk/HEADER_DESIGN.md and DESIGN.md for the contracts.
 */
#ifndef MU_VK_H
#define MU_VK_H

#include "mu.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <vulkan/vulkan_core.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ----------------------------------------------------------------------- */
/* Compile-time defaults (override with #define before including)          */
/* ----------------------------------------------------------------------- */

#ifndef MU_VK_MAX_COLOR_ATTACHMENTS
#define MU_VK_MAX_COLOR_ATTACHMENTS 8u
#endif
#ifndef MU_VK_MAX_VERTEX_STREAMS
#define MU_VK_MAX_VERTEX_STREAMS 4u
#endif
#ifndef MU_VK_MAX_VERTEX_ATTRS
#define MU_VK_MAX_VERTEX_ATTRS 16u
#endif
#ifndef MU_VK_PUSH_BYTES
#define MU_VK_PUSH_BYTES 128u /* Vulkan guaranteed minimum */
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
#define MU_VK_MAX_IMAGE_SLOTS 4096u
#endif
#ifndef MU_VK_MAX_BUFFER_SLOTS
#define MU_VK_MAX_BUFFER_SLOTS 4096u
#endif
#ifndef MU_VK_MAX_SAMPLERS
#define MU_VK_MAX_SAMPLERS 16u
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
    FORMAT_R8G8B8A8_UNORM       = VK_FORMAT_R8G8B8A8_UNORM,
    FORMAT_R8G8B8A8_SRGB        = VK_FORMAT_R8G8B8A8_SRGB,
    FORMAT_B8G8R8A8_UNORM       = VK_FORMAT_B8G8R8A8_UNORM,
    FORMAT_B8G8R8A8_SRGB        = VK_FORMAT_B8G8R8A8_SRGB,
    FORMAT_R16G16_SFLOAT        = VK_FORMAT_R16G16_SFLOAT,
    FORMAT_R16G16B16A16_SFLOAT  = VK_FORMAT_R16G16B16A16_SFLOAT,
    FORMAT_R32G32_SFLOAT        = VK_FORMAT_R32G32_SFLOAT,
    FORMAT_R32G32B32A32_SFLOAT  = VK_FORMAT_R32G32B32A32_SFLOAT,
    FORMAT_D16_UNORM            = VK_FORMAT_D16_UNORM,
    FORMAT_D32_SFLOAT           = VK_FORMAT_D32_SFLOAT,
    FORMAT_D24_UNORM_S8_UINT    = VK_FORMAT_D24_UNORM_S8_UINT,
    FORMAT_S8_UINT              = VK_FORMAT_S8_UINT
} Format;

typedef enum ImageLayout {
    LAYOUT_UNDEFINED                     = VK_IMAGE_LAYOUT_UNDEFINED,
    LAYOUT_COLOR_ATTACHMENT_OPTIMAL      = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
    LAYOUT_DEPTH_ATTACHMENT_OPTIMAL      = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
    LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL =
        VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
    LAYOUT_SHADER_READ_ONLY_OPTIMAL      = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
    LAYOUT_TRANSFER_SRC_OPTIMAL          = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
    LAYOUT_TRANSFER_DST_OPTIMAL          = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
    LAYOUT_PRESENT_SRC_KHR               = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
    LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL =
        VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
    LAYOUT_GENERAL                       = VK_IMAGE_LAYOUT_GENERAL
} ImageLayout;

typedef enum DeviceType {
    DEVICE_TYPE_OTHER      = VK_PHYSICAL_DEVICE_TYPE_OTHER,
    DEVICE_TYPE_INTEGRATED = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU,
    DEVICE_TYPE_DISCRETE   = VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU,
    DEVICE_TYPE_VIRTUAL    = VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU,
    DEVICE_TYPE_CPU        = VK_PHYSICAL_DEVICE_TYPE_CPU
} DeviceType;

typedef enum BufferUsage {
    BUFFER_USAGE_VERTEX       = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
    BUFFER_USAGE_INDEX        = VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
    BUFFER_USAGE_UNIFORM      = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
    BUFFER_USAGE_STORAGE      = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
    BUFFER_USAGE_INDIRECT     = VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
    BUFFER_USAGE_TRANSFER_SRC = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
    BUFFER_USAGE_TRANSFER_DST = VK_BUFFER_USAGE_TRANSFER_DST_BIT
} BufferUsage;

typedef enum ImageUsage {
    IMAGE_USAGE_SAMPLED          = VK_IMAGE_USAGE_SAMPLED_BIT,
    IMAGE_USAGE_COLOR_ATTACHMENT = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
    IMAGE_USAGE_DEPTH_ATTACHMENT = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
    IMAGE_USAGE_TRANSFER_SRC     = VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
    IMAGE_USAGE_TRANSFER_DST     = VK_IMAGE_USAGE_TRANSFER_DST_BIT,
    IMAGE_USAGE_STORAGE          = VK_IMAGE_USAGE_STORAGE_BIT
} ImageUsage;

/* Layer-owned barrier flags, converted once in cmd_barrier. Zero = none. */
typedef enum Stage {
    STAGE_NONE                    = 0,
    STAGE_VERTEX_INPUT            = 1u << 0,
    STAGE_VERTEX_SHADER           = 1u << 1,
    STAGE_FRAGMENT_SHADER         = 1u << 2,
    STAGE_COLOR_ATTACHMENT_OUTPUT = 1u << 3,
    STAGE_EARLY_FRAGMENT_TESTS    = 1u << 4,
    STAGE_LATE_FRAGMENT_TESTS     = 1u << 5,
    STAGE_COMPUTE_SHADER          = 1u << 6,
    STAGE_TRANSFER                = 1u << 7,
    STAGE_ALL_COMMANDS            = 1u << 8
} Stage;

typedef enum Access {
    ACCESS_NONE                            = 0,
    ACCESS_VERTEX_ATTRIBUTE_READ           = 1u << 0,
    ACCESS_INDEX_READ                      = 1u << 1,
    ACCESS_UNIFORM_READ                    = 1u << 2,
    ACCESS_SHADER_READ                     = 1u << 3,
    ACCESS_SHADER_WRITE                    = 1u << 4,
    ACCESS_COLOR_ATTACHMENT_READ           = 1u << 5,
    ACCESS_COLOR_ATTACHMENT_WRITE          = 1u << 6,
    ACCESS_DEPTH_STENCIL_ATTACHMENT_READ   = 1u << 7,
    ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE  = 1u << 8,
    ACCESS_TRANSFER_READ                   = 1u << 9,
    ACCESS_TRANSFER_WRITE                  = 1u << 10
} Access;

/* Zero-default enums: converted once at create/pass setup. */
typedef enum Status {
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
    STATUS_ERROR
} Status;

typedef enum LoadOp { /* 0 = clear */
    LOAD_OP_CLEAR = 0,
    LOAD_OP_LOAD,
    LOAD_OP_DONT_CARE
} LoadOp;

typedef enum PrimitiveTopology { /* 0 = triangles */
    TOPOLOGY_TRIANGLES = 0,
    TOPOLOGY_TRIANGLE_STRIP,
    TOPOLOGY_LINES,
    TOPOLOGY_LINE_STRIP,
    TOPOLOGY_POINTS
} PrimitiveTopology;

typedef enum CullMode { /* 0 = back-face culling */
    CULL_BACK = 0,
    CULL_FRONT,
    CULL_NONE,
    CULL_FRONT_AND_BACK
} CullMode;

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

typedef enum PolygonMode { /* 0 = fill */
    POLYGON_FILL = 0,
    POLYGON_LINE,
    POLYGON_POINT
} PolygonMode;

typedef enum Blend { /* 0 = no blending */
    BLEND_NONE = 0,
    BLEND_ALPHA,
    BLEND_ADD,
    BLEND_MULTIPLY,
    BLEND_PREMULT,
    BLEND_EXPLICIT
} Blend;

typedef enum VertexBuiltin { /* 0 = no vertex input: fullscreen triangle */
    VERTEX_BUILTIN_NONE = 0,
    VERTEX_BUILTIN_PACKED,
    VERTEX_BUILTIN_DRAW2D
} VertexBuiltin;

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

typedef enum StoreOp { /* 0 = store */
    STORE_OP_STORE = 0,
    STORE_OP_DONT_CARE
} StoreOp;

/* Feature/extension request bits (DESIGN 4.1 / HEADER_DESIGN 3.3). */
enum {
    MU_VK_FEATURE_SYNCHRONIZATION2        = 1u << 0,
    MU_VK_FEATURE_DYNAMIC_RENDERING       = 1u << 1,
    MU_VK_FEATURE_TIMELINE_SEMAPHORE      = 1u << 2,
    MU_VK_FEATURE_BUFFER_DEVICE_ADDRESS   = 1u << 3,
    MU_VK_FEATURE_DESCRIPTOR_INDEXING     = 1u << 4,
    MU_VK_FEATURE_16BIT_STORAGE           = 1u << 5,
    MU_VK_FEATURE_FULL_DRAW_INDEX32       = 1u << 6,
    MU_VK_FEATURE_MAINTENANCE4            = 1u << 8,
    MU_VK_FEATURE_EXTENDED_DYNAMIC_STATE2 = 1u << 9,
    MU_VK_FEATURE_MAINTENANCE5            = 1u << 10, /* opt-in extension */
    MU_VK_FEATURES_REQUIRED_DEFAULT =
        MU_VK_FEATURE_SYNCHRONIZATION2 |
        MU_VK_FEATURE_DYNAMIC_RENDERING |
        MU_VK_FEATURE_TIMELINE_SEMAPHORE |
        MU_VK_FEATURE_DESCRIPTOR_INDEXING |
        MU_VK_FEATURE_16BIT_STORAGE
};

enum {
    MU_VK_EXT_SWAPCHAIN                  = 1u << 0,
    MU_VK_EXT_PIPELINE_CREATION_FEEDBACK = 1u << 1,
    MU_VK_EXT_SWAPCHAIN_MAINTENANCE1     = 1u << 2
};

/* ----------------------------------------------------------------------- */
/* Handles                                                                 */
/* ----------------------------------------------------------------------- */

typedef struct buffer   { mu_handle_t h; } buffer;
typedef struct image    { mu_handle_t h; } image;
typedef struct target   { mu_handle_t h; } target;
typedef struct pipeline { mu_handle_t h; } pipeline;
typedef struct program  { mu_handle_t h; } program;
typedef struct sampler  { mu_handle_t h; } sampler;

MU_STATIC_ASSERT(sizeof(buffer) == 8, "8B handle");
MU_STATIC_ASSERT(sizeof(image) == 8, "8B handle");
MU_STATIC_ASSERT(sizeof(target) == 8, "8B handle");
MU_STATIC_ASSERT(sizeof(pipeline) == 8, "8B handle");
MU_STATIC_ASSERT(sizeof(program) == 8, "8B handle");
MU_STATIC_ASSERT(sizeof(sampler) == 8, "8B handle");

#ifdef __cplusplus
#define MU_VK_NO_BUFFER   buffer{0}
#define MU_VK_NO_IMAGE    image{0}
#define MU_VK_NO_TARGET   target{0}
#define MU_VK_NO_PIPELINE pipeline{0}
#define MU_VK_NO_PROGRAM  program{0}
#define MU_VK_NO_SAMPLER  sampler{0}
#else
#define MU_VK_NO_BUFFER   ((buffer){0})
#define MU_VK_NO_IMAGE    ((image){0})
#define MU_VK_NO_TARGET   ((target){0})
#define MU_VK_NO_PIPELINE ((pipeline){0})
#define MU_VK_NO_PROGRAM  ((program){0})
#define MU_VK_NO_SAMPLER  ((sampler){0})
#endif

typedef struct ctx ctx;

/* ----------------------------------------------------------------------- */
/* Public descriptors                                                      */
/* ----------------------------------------------------------------------- */

typedef bool (*mu_vk_surface_create_fn)(const ctx *c, void *user,
                                        VkSurfaceKHR *out_surface);

typedef struct ctx_desc {
    const char *app_name;
    uint32_t    app_version;
    uint32_t    want_features;        /* MU_VK_FEATURE_*; 0 => REQUIRED_DEFAULT */
    uint32_t    want_ext_bits;        /* MU_VK_EXT_*; SWAPCHAIN for windows */
    const char *const *instance_extensions;
    uint32_t    num_instance_extensions;
    const char *const *device_extensions;
    uint32_t    num_device_extensions;
    mu_vk_surface_create_fn create_surface; /* optional; required for swapchain */
    void       *surface_user;
    DeviceType  prefer_type;          /* 0 => DISCRETE preferred, any 1.3 fallback */
    bool        enable_validation;    /* debug: enable if layer present, else log */
    uint64_t    uniform_ring_bytes;   /* 0 => default (total) */
    uint64_t    vertex_ring_bytes;    /* 0 => default (total) */
    uint64_t    staging_ring_bytes;   /* 0 => default (total) */
    uint32_t    max_image_slots;      /* 0 => MU_VK_MAX_IMAGE_SLOTS */
    uint32_t    max_buffer_slots;     /* 0 => MU_VK_MAX_BUFFER_SLOTS */
    uint32_t    max_samplers;         /* 0 => MU_VK_MAX_SAMPLERS */
    uint32_t    max_pending_uploads;  /* 0 => MU_VK_MAX_PENDING_UPLOADS */
    uint32_t    delete_queue_capacity;/* 0 => MU_VK_DELETE_QUEUE_CAPACITY */
    uint32_t    max_retire_records;   /* 0 => MU_VK_MAX_RETIRE_RECORDS */
    void       *user_pNext;           /* appended last; duplicates owned structs UB */
} ctx_desc;

typedef struct buffer_desc {
    uint64_t    size_bytes;
    uint32_t    usage;          /* BufferUsage bits */
    bool        host_visible;
    const char *debug_name;
} buffer_desc;

typedef struct image_desc {
    uint32_t    width;
    uint32_t    height;
    uint32_t    depth;          /* 0 => 1 */
    uint32_t    mip_levels;     /* 0 => 1 */
    uint32_t    array_layers;   /* 0 => 1 */
    Format      format;
    uint32_t    usage;          /* ImageUsage bits */
    uint32_t    sample_count;   /* 0 => 1 */
    const char *debug_name;
} image_desc;

typedef struct image_upload_desc {
    uint32_t    mip_level;
    uint32_t    array_layer;
    uint32_t    offset[3];       /* texel x/y/z; z = depth slice */
    uint32_t    extent[3];       /* texel width/height/depth; 0 => to edge */
    uint32_t    row_pitch_bytes; /* 0 => tightly packed */
    const void *pixels;
    uint64_t    size_bytes;
} image_upload_desc;

typedef struct slice {
    uint64_t offset_bytes;
    uint64_t size_bytes;
} slice;

typedef struct cmd {
    ctx            *ctx;
    VkCommandBuffer vk;
} cmd;

typedef struct image_barrier {
    image       img;
    Aspect      aspect;
    uint32_t    src_stage;  /* Stage bits */
    uint32_t    src_access; /* Access bits */
    uint32_t    dst_stage;
    uint32_t    dst_access;
    ImageLayout new_layout; /* LAYOUT_UNDEFINED allowed to discard */
} image_barrier;

typedef struct buffer_barrier {
    buffer   buf;
    uint32_t src_stage;
    uint32_t src_access;
    uint32_t dst_stage;
    uint32_t dst_access;
} buffer_barrier;

typedef struct barrier_desc {
    const image_barrier  *images;
    uint32_t              num_image_barriers;
    const buffer_barrier *buffers;
    uint32_t              num_buffer_barriers;
} barrier_desc;

typedef struct target_desc {
    uint32_t num_colors;
    Format   color_formats[MU_VK_MAX_COLOR_ATTACHMENTS];
    Format   depth_format; /* FORMAT_UNDEFINED => none */
    uint32_t width;
    uint32_t height;
    uint32_t sample_count; /* 0 => 1 */
    const char *debug_name;
} target_desc;

typedef struct target_info {
    uint32_t    width;
    uint32_t    height;
    uint32_t    num_colors;
    Format      color_formats[MU_VK_MAX_COLOR_ATTACHMENTS];
    Format      depth_format;
    uint32_t    sample_count;
    bool        is_swapchain;
    ImageLayout default_final_layout[MU_VK_MAX_COLOR_ATTACHMENTS];
    ImageLayout depth_default_final_layout;
} target_info;

typedef struct swapchain_desc {
    uint32_t    width;          /* 0 => surface current extent */
    uint32_t    height;
    Format      color_format;   /* FORMAT_UNDEFINED => BGRA8_SRGB preferred */
    Format      depth_format;   /* FORMAT_UNDEFINED => none */
    PresentMode present_mode;   /* 0 => MAILBOX requested, FIFO fallback */
} swapchain_desc;

typedef struct sampler_desc {
    bool      linear_filter; /* false => nearest */
    bool      repeat;        /* false => clamp to edge */
    bool      compare_enable;
    CompareOp compare_op;    /* 0 => GREATER */
    float     max_anisotropy;/* 0 => 1.0 */
    const char *debug_name;
} sampler_desc;

typedef struct program_desc {
    const void *vs_spirv;
    uint64_t    vs_size_bytes;
    const void *fs_spirv;
    uint64_t    fs_size_bytes;
    const void *cs_spirv;
    uint64_t    cs_size_bytes; /* compute program when non-null */
    const char *debug_name;
} program_desc;

typedef struct vertex_stream {
    uint32_t stride_bytes;
    uint32_t divisor;
} vertex_stream;

typedef struct vertex_attr {
    uint32_t location;
    uint32_t binding;
    Format   format;
    uint32_t offset_bytes;
} vertex_attr;

typedef struct vertex_desc {
    uint32_t      num_streams;
    vertex_stream streams[MU_VK_MAX_VERTEX_STREAMS];
    uint32_t      num_attrs;
    vertex_attr   attrs[MU_VK_MAX_VERTEX_ATTRS];
    VertexBuiltin builtin;
} vertex_desc;

typedef struct pipeline_desc {
    program   program;
    uint32_t  num_colors;
    Format    color_formats[MU_VK_MAX_COLOR_ATTACHMENTS];
    Format    depth_format; /* FORMAT_UNDEFINED => none */
    uint32_t  sample_count; /* 0 => 1 */
    vertex_desc vertex;
    Blend     blend[MU_VK_MAX_COLOR_ATTACHMENTS]; /* 0 => BLEND_NONE */
    PrimitiveTopology topology;         /* 0 => triangles */
    CullMode  cull;                     /* 0 => back */
    uint32_t  rasterizer_discard : 1;
    CompareOp depth_compare;            /* 0 => GREATER (reverse-Z) */
    uint32_t  depth_write_off : 1;      /* 0 => depth write enabled */
    uint32_t  depth_bias_enable : 1;
    float     depth_constant_bias;
    float     depth_slope_bias;
    uint32_t  stencil : 1;
    PolygonMode polygon;                /* 0 => fill */
} pipeline_desc;

typedef struct pass_desc {
    target      target; /* required; remaining fields may be zero */
    LoadOp      color_load[MU_VK_MAX_COLOR_ATTACHMENTS];       /* 0 => CLEAR */
    float       clear_color[MU_VK_MAX_COLOR_ATTACHMENTS][4];   /* 0 => black */
    StoreOp     color_store[MU_VK_MAX_COLOR_ATTACHMENTS];      /* 0 => STORE */
    ImageLayout color_final_layouts[MU_VK_MAX_COLOR_ATTACHMENTS]; /* 0 => default */
    LoadOp      depth_load;          /* 0 => CLEAR */
    float       depth_clear;         /* 0 => 0.0 */
    StoreOp     depth_store;         /* 0 => STORE */
    ImageLayout depth_final_layout;  /* 0 => target default */
} pass_desc;

typedef struct draw_desc {
    slice     vertices[MU_VK_MAX_VERTEX_STREAMS];
    uint32_t  num_vertex_streams;
    slice     indices;
    slice     uniform; /* slice from uniform_push; size_bytes==0 => none */
    IndexType index_type;
    uint32_t  vertex_count;
    uint32_t  instance_count;
    uint32_t  first_vertex;
    uint32_t  first_instance;
} draw_desc;

/* ----------------------------------------------------------------------- */
/* Transparent ctx state                                                   */
/* ----------------------------------------------------------------------- */

typedef struct feature_chain {
    VkPhysicalDeviceFeatures2 core;
    VkPhysicalDeviceVulkan11Features v11;
    VkPhysicalDeviceVulkan12Features v12;
    VkPhysicalDeviceVulkan13Features v13;
    VkPhysicalDeviceMaintenance5FeaturesKHR maintenance5; /* opt-in */
    VkPhysicalDeviceExtendedDynamicState2FeaturesEXT eds2; /* opt-in */
    VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT swapchain_maintenance1; /* opt-in */
} feature_chain;

typedef struct instance_state {
    VkInstance instance;
    VkDebugUtilsMessengerEXT debug_messenger; /* NULL in release / absent layer */
    VkSurfaceKHR surface; /* callback-created primary; NULL = headless */
} instance_state;

typedef struct device_state {
    VkPhysicalDevice physical;
    VkPhysicalDeviceProperties properties;
    VkDevice device;
    uint32_t api_version;
    uint32_t enabled_features;
    feature_chain features;
    VkQueue graphics_queue, compute_queue, transfer_queue, present_queue;
    uint32_t graphics_family, compute_family, transfer_family, present_family;
    void *vma; /* VmaAllocator; opaque here */
    VkPhysicalDeviceMemoryProperties memory_properties;
    VkSemaphore timeline_semaphore;
    uint64_t timeline_counter;
} device_state;

typedef struct swapchain_image_state {
    bool     acquired;
    bool     present_pending;
    bool     present_complete;
    uint32_t frame_slot; /* UINT32_MAX = unused */
} swapchain_image_state;

typedef struct swapchain_hot {
    VkImage images[MU_VK_MAX_SWAPCHAIN_IMAGES];
    VkImageView views[MU_VK_MAX_SWAPCHAIN_IMAGES];
    swapchain_image_state states[MU_VK_MAX_SWAPCHAIN_IMAGES];
    VkSemaphore render_finished[MU_VK_MAX_SWAPCHAIN_IMAGES];
    VkFence present_fences[MU_VK_MAX_SWAPCHAIN_IMAGES]; /* maint1, else NULL */
    uint32_t bindless_slots[MU_VK_MAX_SWAPCHAIN_IMAGES];
    uint32_t image_count;
    uint32_t current_image;
} swapchain_hot;

typedef struct swapchain_cold {
    VkSwapchainKHR swapchain; /* current; old retired via oldSwapchain */
    VkSwapchainKHR old_swapchain;
    Format format, depth_format;
    uint32_t width, height;
    PresentMode present_mode;
    bool vsync;
    bool needs_recreate;
    bool suspended;
    bool has_present_fences;
    bool concurrent_families;
} swapchain_cold;

typedef struct swapchain_state {
    swapchain_hot hot;
    swapchain_cold cold;
} swapchain_state;

typedef struct retire_record {
    uint8_t  kind;
    uint8_t  pad[3];
    uint32_t next_free;
    union {
        struct { VkBuffer buffer; void *alloc; } buffer;
        struct { VkImage image; VkImageView view; void *alloc; } image;
        struct { VkImageView view; } view;
        struct { VkSampler sampler; } sampler;
        struct { VkPipeline pipeline; } pipeline;
        struct { VkShaderModule module; } shader;
        struct {
            VkSwapchainKHR swapchain;
            VkFence *fences;
            uint32_t image_count;
        } swapchain;
    } u;
} retire_record;

typedef struct delete_queue {
    mu_deferred_free queue; /* keyed {retire_value, token} ring */
    retire_record *records; /* preallocated; grown only at frame_begin */
    uint32_t record_capacity;
    uint32_t record_free_head;
    uint32_t previous_peak;
    uint64_t last_submitted_timeline;
} delete_queue;

typedef struct bindless_state {
    VkDescriptorSetLayout set_layout;
    VkDescriptorPool pool;
    VkDescriptorSet sets[MU_VK_FRAMES_IN_FLIGHT];
    VkPipelineLayout root_layout;
    mu_id_pool image_ids, buffer_ids, sampler_ids;

    /* per-frame-slot dirty bitsets + dirty counts, one per kind */
    uint64_t *dirty_image_bits[MU_VK_FRAMES_IN_FLIGHT];
    uint64_t *dirty_buffer_bits[MU_VK_FRAMES_IN_FLIGHT];
    uint64_t *dirty_sampler_bits[MU_VK_FRAMES_IN_FLIGHT];
    uint32_t dirty_image_count[MU_VK_FRAMES_IN_FLIGHT];
    uint32_t dirty_buffer_count[MU_VK_FRAMES_IN_FLIGHT];
    uint32_t dirty_sampler_count[MU_VK_FRAMES_IN_FLIGHT];

    /* boot-allocated scratch for one batched vkUpdateDescriptorSets per flush */
    VkWriteDescriptorSet *write_scratch;
    VkDescriptorImageInfo *image_info_scratch;
    VkDescriptorBufferInfo *buffer_info_scratch;
    VkDescriptorImageInfo *sampler_info_scratch;

    /* mirror arrays, placeholders, bound-validation sets */
    uint32_t image_capacity, buffer_capacity, sampler_capacity;
    uint32_t image_words, buffer_words, sampler_words;
    VkDescriptorImageInfo *image_mirror;
    VkDescriptorBufferInfo *buffer_mirror;
    VkDescriptorImageInfo *sampler_mirror;
    uint64_t *image_retire_values;
    uint64_t *buffer_retire_values;
    uint64_t *sampler_retire_values;
    VkImage placeholder_image;
    VkImageView placeholder_image_view;
    void *placeholder_image_alloc;
    VkBuffer placeholder_zero_buffer;
    void *placeholder_zero_buffer_alloc;
    VkSampler placeholder_sampler;
    mu_sparse_set bound_images;
    mu_sparse_set bound_buffers;
    mu_sparse_set bound_samplers;
} bindless_state;

typedef struct frame_state {
    MU_ALIGN(64) cmd cmd; /* valid between frame_begin/end */
    VkCommandBuffer cmdbuf;
    VkCommandPool cmdbuf_pool;
    VkSemaphore image_available; /* binary acquire wait; reused after slot wait */
    uint64_t timeline_value;     /* reserved at frame_begin, signalled at submit/abort */
    uint64_t uniform_tail;
    uint64_t vertex_tail;
    uint64_t staging_tail;
    uint32_t acquired_image;     /* UINT32_MAX = offscreen/none */
    bool has_previous_submission;
    bool submitted;
    bool presented;
    /* cached bound pipeline/layout and push-constant staging */
    VkPipeline bound_pipeline;
    VkPipelineLayout bound_layout;
    uint32_t push_constants_size;
    uint8_t push_constants[MU_VK_PUSH_BYTES];
} frame_state;

typedef struct ctx_hot {
    uint32_t frame_slot;
    uint32_t frame_number;
    Status frame_status;
    cmd *active_cmd;
    /* active ring cursors, bound pipeline/layout, push-constant staging */
    uint64_t uniform_cursor;
    uint64_t vertex_cursor;
    uint64_t staging_cursor;
    VkPipeline bound_pipeline;
    VkPipelineLayout bound_layout;
    uint32_t push_constants_size;
    uint8_t push_constants[MU_VK_PUSH_BYTES];
    bool frame_active;
    bool pass_active;
    bool device_lost;
} ctx_hot;

typedef struct buffer_record {
    VkBuffer vk;
    void *alloc;
    uint64_t size_bytes;
    uint32_t usage;
    bool host_visible;
    void *mapped;
    const char *debug_name;
} buffer_record;

typedef struct image_record {
    VkImage vk;
    VkImageView view;
    void *alloc;
    uint32_t width, height, depth;
    uint32_t mip_levels, array_layers;
    Format format;
    uint32_t usage;
    uint32_t sample_count;
    ImageLayout current_layout;
    const char *debug_name;
} image_record;

typedef struct target_record {
    target_info info;
    VkImage color_images[MU_VK_MAX_COLOR_ATTACHMENTS];
    VkImageView color_views[MU_VK_MAX_COLOR_ATTACHMENTS];
    void *color_allocs[MU_VK_MAX_COLOR_ATTACHMENTS];
    VkImage depth_image;
    VkImageView depth_view;
    void *depth_alloc;
    bool owns_resources;
    const char *debug_name;
} target_record;

typedef struct pipeline_record {
    VkPipeline vk;
    pipeline_desc desc;
    bool compute;
    const char *debug_name;
} pipeline_record;

typedef struct program_record {
    VkShaderModule vs;
    VkShaderModule fs;
    VkShaderModule cs;
    const char *debug_name;
} program_record;

typedef struct sampler_record {
    VkSampler vk;
    sampler_desc desc;
    const char *debug_name;
} sampler_record;

typedef struct ctx_registries {
    mu_handle_pool buffers;
    mu_handle_pool images;
    mu_handle_pool targets;
    mu_handle_pool pipelines;
    mu_handle_pool programs;
    mu_handle_pool samplers;
} ctx_registries;

typedef struct ctx_config {
    uint32_t want_features;
    uint32_t want_ext_bits;
    uint64_t uniform_ring_bytes;
    uint64_t vertex_ring_bytes;
    uint64_t staging_ring_bytes;
    uint32_t max_image_slots;
    uint32_t max_buffer_slots;
    uint32_t max_samplers;
    uint32_t max_pending_uploads;
    uint32_t delete_queue_capacity;
    uint32_t max_retire_records;
    bool     validation_requested;
} ctx_config;

typedef struct ring_state {
    VkBuffer uniform, vertex, staging;
    void *uniform_alloc, *vertex_alloc, *staging_alloc;
    uint8_t *uniform_mapped, *vertex_mapped, *staging_mapped;
    uint64_t uniform_size, vertex_size, staging_size;
} ring_state;

typedef struct upload_record {
    image      img;
    uint32_t   mip_level;
    uint32_t   array_layer;
    uint32_t   offset[3];
    uint32_t   extent[3];
    uint32_t   row_pitch_bytes;
    uint64_t   staging_offset;
    uint64_t   size_bytes;
    ImageLayout final_layout;
    bool       valid;
} upload_record;

typedef struct upload_queue {
    upload_record *records;
    uint32_t count;
    uint32_t capacity;
} upload_queue;

typedef struct ctx_runtime {
    bool initialized;
    bool shutdown_complete;
    bool validation_enabled;
    bool surface_present;
    void *volk_table; /* third-party dispatch-table pointer */
    void *vma_table;  /* third-party VMA-table pointer */
    uint32_t instance_api_version;
} ctx_runtime;

typedef struct ctx {
    MU_ALIGN(64) ctx_hot hot; /* first field; touched per draw/record */
    MU_ALIGN(64) frame_state frames[MU_VK_FRAMES_IN_FLIGHT];
    MU_ALIGN(64) swapchain_state swapchain; /* embedded primary; hot then cold */
    target swapchain_target;
    delete_queue deletes;
    bindless_state bindless;
    instance_state instance;
    device_state device;
    ctx_registries registries;
    ctx_config config;
    ring_state rings;
    upload_queue uploads;
    ctx_runtime runtime;
} ctx;

MU_STATIC_ASSERT(offsetof(ctx, hot) == 0, "ctx hot block first");
MU_STATIC_ASSERT(sizeof(frame_state) % 64 == 0, "frame lanes padded to cache lines");
MU_STATIC_ASSERT(sizeof(ctx) % 64 == 0, "ctx cache-line aligned");

/* ----------------------------------------------------------------------- */
/* API                                                                     */
/* ----------------------------------------------------------------------- */

bool ctx_init(ctx *c, const ctx_desc *desc);
void ctx_shutdown(ctx *c);                       /* idempotent */
void ctx_wait_idle(ctx *c);                      /* explicit sync; never frame path */
const char *status_str(Status s);                /* static string; cold path */

bool  buffer_create(ctx *c, const buffer_desc *desc, buffer *out);
void  buffer_destroy(ctx *c, buffer b);          /* deferred GPU destroy */
void *buffer_map(ctx *c, buffer b);
void  buffer_unmap(ctx *c, buffer b);

bool   image_create(ctx *c, const image_desc *desc, image *out);
void   image_destroy(ctx *c, image img);
Status image_upload(ctx *c, image img, const image_upload_desc *desc);

void cmd_barrier(cmd *cmd, const barrier_desc *desc);

void pass_begin(cmd *cmd, const pass_desc *desc);
void pass_end(cmd *cmd);

bool       target_create(ctx *c, const target_desc *desc, target *out);
void       target_destroy(ctx *c, target t);
target_info target_get_info(ctx *c, target t);
Status     target_reattach(ctx *c, target t, uint32_t width, uint32_t height);

bool swapchain_target_create(ctx *c, const swapchain_desc *desc, target *out);

bool image_bind(ctx *c, image img, uint32_t *out_slot);
bool buffer_bind(ctx *c, buffer b, uint32_t *out_slot);
bool sampler_bind(ctx *c, sampler s, uint32_t *out_slot);
void image_unbind(ctx *c, uint32_t slot);
void buffer_unbind(ctx *c, uint32_t slot);
void sampler_unbind(ctx *c, uint32_t slot);
void bindless_flush(ctx *c); /* optional, after frame_begin/before first pass_begin */

bool sampler_create(ctx *c, const sampler_desc *desc, sampler *out);
void sampler_destroy(ctx *c, sampler s);

bool program_create(ctx *c, const program_desc *desc, program *out);
void program_destroy(ctx *c, program p);

bool pipeline_create(ctx *c, const pipeline_desc *desc, pipeline *out);
void pipeline_destroy(ctx *c, pipeline p);
bool pipeline_matches_pass(const pipeline *p, const pass_desc *pass);

bool uniform_push(ctx *c, const void *src, uint32_t size_bytes, slice *out);
bool vertex_push(ctx *c, const void *src, uint64_t size_bytes, uint32_t alignment,
                 slice *out);

Status frame_begin(ctx *c, target t);
Status frame_submit(ctx *c);
Status present(ctx *c);
Status frame_end(ctx *c);
Status frame_abort(ctx *c); /* drop unsubmitted frame; still signals timeline */

void cmd_bind_pipeline(cmd *cmd, pipeline p);
void cmd_push_constants(cmd *cmd, const void *data, uint32_t size_bytes);
void cmd_draw(cmd *cmd, const draw_desc *desc);
void cmd_dispatch(cmd *cmd, uint32_t group_x, uint32_t group_y, uint32_t group_z);

#ifdef __cplusplus
}
#endif

#endif /* MU_VK_H */
