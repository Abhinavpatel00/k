# mu_vk — Header Design (pass 4)

Status: **design only**. No implementation yet. This file is the authoritative
API/header design; where `DESIGN.md` differs, this file wins. The decisions
below were answered by the user in the design Q&A on 2026-12-22 and revised on
2026-12-23 (pass 3: nested hot/cold `ctx` state, timeline-keyed retirement,
embedded primary swapchain, stored feature chain; pass 4: skill audit fixes,
surface callback, compact barriers, per-slot descriptor updates, upload regions,
frame abort, status/feature validation).

Companion: `DESIGN.md` (layer design, updated to pass 4).
Rationale for the deferred-destroy options: `mu_vk/docs/deferred-destroy-options.html`.
Skill audit: `mu_vk/docs/skill-audit.html`; descriptor/bindful notes:
`mu_vk/docs/bindless-vs-bindful.html`.

---

## 1. Library shape

- **Single-header library**: `mu_vk/mu_vk.h`.
  - Including `mu_vk.h` normally gives declarations only. It must compile
    standalone as the first include in **C99, C11 and C++14** with
    `-Wall -Wextra -Werror`.
  - Defining `MU_VK_IMPLEMENTATION` before including emits the implementation.
    The implementation block is C++ (VMA requires C++); compiling it in a C TU
    is a hard `#error`.
  - **One implementation TU**: `mu_vk/mu_vk_impl.cpp` defines
    `MU_VK_IMPLEMENTATION` and is the only TU compiled for the layer. It
    compiles as C++11 (or later) and exposes the API with `extern "C"`.
  - VMA (`vk_mem_alloc.h`) and volk (`volk.h`/`volk.c` logic) are reachable
    only inside the implementation block, never from the declaration section.
- **Vendored dependencies** live under `mu_vk/third_party/`:
  - Vulkan-Headers v1.4.309
  - volk (`volk.h`, `volk.c`)
  - VMA (`vk_mem_alloc.h`)
  - GLFW source (demo target only; not part of the public header)
- **Public header include dependencies**:
  - `mu.h` (for `mu_handle_t`, `mu_handle_pool`, `mu_sparse_set`,
    `mu_deferred_free`, `mu_frame_allocator`, `mu_log.h`, etc. — the complete
    `ctx` struct exposes these containers).
  - `<vulkan/vulkan_core.h>` — only because the transparent `ctx` exposes
    `VkInstance`, `VkPhysicalDevice`, `VkDevice`, `VkQueue`, and layer enums take
    numeric values from `VK_*` constants. Applications never have to name a
    Vulkan type except the caller-owned `VkSurfaceKHR` at the window boundary
    (including the `create_surface` callback type).
- **Hot-path calls**: public recording functions are ordinary `extern "C"`
  calls into `mu_vk_impl.cpp`. There is no static-inline header hot path. The
  `bench` and release targets may enable `-flto`; the measured record-cost gate
  (§11) decides whether LTO is required. This is the accepted consequence of
  single-header + VMA's C++ requirement.
- **Naming contract** (from DESIGN §3):
  - `*_create` allocates GPU memory and returns an object/handle; `*_init`
    initialises caller-provided storage; `*_destroy`/`*_shutdown` retire.
  - `num_` for counts, `_bytes` for byte quantities.
  - Outputs last; small POD results returned by value.
  - Types `ctx`, `buffer`, `image`, `target`, `pipeline`, `program`, `sampler`;
    constants `MU_VK_*`; functions `snake_case`. There is no public `surface`
    type: `ctx_desc.create_surface` returns the raw `VkSurfaceKHR`, which the
    caller owns and destroys after `ctx_shutdown`.
  - Enums are **PascalCase** types with **UPPER_SNAKE** members. Enums that
    mirror a Vulkan enum 1:1 use the `VK_*` value as the initializer (zero
    runtime cost, examples: `Aspect`, `Format`, `ImageLayout`, `DeviceType`).
  - Enums that must make zero-initialisation the sane default use
    layer-defined numbering (starting at 0 = default) and are converted in
    `pipeline_create`/`pass_begin` (boot-time or per-pass, never per draw).
    This resolves pass-1 contradictions (`VkPrimitiveTopology` 0 is points while
    the recipe promised zero = triangles; `VkCullModeFlags` 0 is none while the
    recipe promised zero = back; `VkCompareOp` 0 is NEVER while the recipe
    promised zero = GREATER).

---

## 2. Compile-time configuration (`#ifndef` overridable before include)

```c
#define MU_VK_MAX_COLOR_ATTACHMENTS 8u
#define MU_VK_MAX_VERTEX_STREAMS    4u
#define MU_VK_MAX_VERTEX_ATTRS      16u
#define MU_VK_PUSH_BYTES            128u   /* Vulkan guaranteed minimum */
#define MU_VK_FRAMES_IN_FLIGHT      3u
#define MU_VK_MAX_SWAPCHAIN_IMAGES  8u     /* compile-time max per swapchain */
#define MU_VK_DELETE_QUEUE_CAPACITY 1024u  /* default; overridable in ctx_desc */
#define MU_VK_MAX_RETIRE_RECORDS    1024u  /* default; overridable in ctx_desc */
#define MU_VK_MAX_IMAGE_SLOTS       4096u  /* default; overridable in ctx_desc */
#define MU_VK_MAX_BUFFER_SLOTS      4096u  /* default; overridable in ctx_desc */
#define MU_VK_MAX_SAMPLERS          16u    /* default; overridable in ctx_desc */
#define MU_VK_MAX_PENDING_UPLOADS   1024u  /* default; overridable in ctx_desc */
#define MU_VK_RING_UNIFORM_DEFAULT_BYTES (256u * 1024u)          /* 256 KiB total */
#define MU_VK_RING_VERTEX_DEFAULT_BYTES  (12u * 1024u * 1024u)   /* 12 MiB total */
#define MU_VK_RING_STAGING_DEFAULT_BYTES (24u * 1024u * 1024u)   /* 24 MiB total */
#define MU_VK_SLOT_NONE             UINT32_MAX
#define MU_VK_NO_QUEUE_FAMILY       UINT32_MAX
```

Ring sizes are **total** ring sizes in bytes, split across the 3 in-flight
frames (per-frame budget ≈ total / 3). Runtime overrides in `ctx_desc`: `0`
means use the compile-time default. The macros can also be overridden by
`#define` before including `mu_vk.h` for a fixed build.

---

## 3. Layer-owned enums

### 3.1 Mirror values directly from Vulkan (no conversion)

```c
typedef enum Aspect {
    ASPECT_COLOR   = VK_IMAGE_ASPECT_COLOR_BIT,
    ASPECT_DEPTH   = VK_IMAGE_ASPECT_DEPTH_BIT,
    ASPECT_STENCIL = VK_IMAGE_ASPECT_STENCIL_BIT
} Aspect;

typedef enum Format {
    FORMAT_UNDEFINED         = VK_FORMAT_UNDEFINED,
    FORMAT_R8G8B8A8_UNORM    = VK_FORMAT_R8G8B8A8_UNORM,
    FORMAT_R8G8B8A8_SRGB     = VK_FORMAT_R8G8B8A8_SRGB,
    FORMAT_B8G8R8A8_UNORM    = VK_FORMAT_B8G8R8A8_UNORM,
    FORMAT_B8G8R8A8_SRGB     = VK_FORMAT_B8G8R8A8_SRGB,
    FORMAT_R16G16_SFLOAT     = VK_FORMAT_R16G16_SFLOAT,
    FORMAT_R16G16B16A16_SFLOAT = VK_FORMAT_R16G16B16A16_SFLOAT,
    FORMAT_R32G32_SFLOAT     = VK_FORMAT_R32G32_SFLOAT,
    FORMAT_R32G32B32A32_SFLOAT = VK_FORMAT_R32G32B32A32_SFLOAT,
    FORMAT_D16_UNORM         = VK_FORMAT_D16_UNORM,
    FORMAT_D32_SFLOAT        = VK_FORMAT_D32_SFLOAT,
    FORMAT_D24_UNORM_S8_UINT = VK_FORMAT_D24_UNORM_S8_UINT,
    FORMAT_S8_UINT           = VK_FORMAT_S8_UINT
} Format;

typedef enum ImageLayout {
    LAYOUT_UNDEFINED                  = VK_IMAGE_LAYOUT_UNDEFINED,
    LAYOUT_COLOR_ATTACHMENT_OPTIMAL   = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
    LAYOUT_DEPTH_ATTACHMENT_OPTIMAL   = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
    LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
    LAYOUT_SHADER_READ_ONLY_OPTIMAL   = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
    LAYOUT_TRANSFER_SRC_OPTIMAL       = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
    LAYOUT_TRANSFER_DST_OPTIMAL       = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
    LAYOUT_PRESENT_SRC_KHR            = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
    LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
    LAYOUT_GENERAL                    = VK_IMAGE_LAYOUT_GENERAL
} ImageLayout;

typedef enum DeviceType {
    DEVICE_TYPE_OTHER         = VK_PHYSICAL_DEVICE_TYPE_OTHER,
    DEVICE_TYPE_INTEGRATED    = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU,
    DEVICE_TYPE_DISCRETE      = VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU,
    DEVICE_TYPE_VIRTUAL       = VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU,
    DEVICE_TYPE_CPU           = VK_PHYSICAL_DEVICE_TYPE_CPU
} DeviceType;

typedef enum BufferUsage {
    BUFFER_USAGE_VERTEX   = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
    BUFFER_USAGE_INDEX    = VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
    BUFFER_USAGE_UNIFORM  = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
    BUFFER_USAGE_STORAGE  = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
    BUFFER_USAGE_INDIRECT = VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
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

/* Layer-owned barrier flags; converted once in cmd_barrier to
 * VkPipelineStageFlags2 / VkAccessFlags2. Subset covers the layer's passes:
 * vertices/indices, pre-raster, fragment, color/depth output, compute, copy,
 * and all-commands. Zero = none. */
typedef enum Stage {
    STAGE_NONE = 0,
    STAGE_VERTEX_INPUT = 1u << 0,
    STAGE_VERTEX_SHADER = 1u << 1,
    STAGE_FRAGMENT_SHADER = 1u << 2,
    STAGE_COLOR_ATTACHMENT_OUTPUT = 1u << 3,
    STAGE_EARLY_FRAGMENT_TESTS = 1u << 4,
    STAGE_LATE_FRAGMENT_TESTS = 1u << 5,
    STAGE_COMPUTE_SHADER = 1u << 6,
    STAGE_TRANSFER = 1u << 7,
    STAGE_ALL_COMMANDS = 1u << 8
} Stage;

typedef enum Access {
    ACCESS_NONE = 0,
    ACCESS_VERTEX_ATTRIBUTE_READ = 1u << 0,
    ACCESS_INDEX_READ = 1u << 1,
    ACCESS_UNIFORM_READ = 1u << 2,
    ACCESS_SHADER_READ = 1u << 3,
    ACCESS_SHADER_WRITE = 1u << 4,
    ACCESS_COLOR_ATTACHMENT_READ = 1u << 5,
    ACCESS_COLOR_ATTACHMENT_WRITE = 1u << 6,
    ACCESS_DEPTH_STENCIL_ATTACHMENT_READ = 1u << 7,
    ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE = 1u << 8,
    ACCESS_TRANSFER_READ = 1u << 9,
    ACCESS_TRANSFER_WRITE = 1u << 10
} Access;
```

`Format` is intentionally a curated subset; new entries are added with
`= VK_FORMAT_*` as shaders need them. `ImageUsage`/`BufferUsage` values are
bitflags and are combined with `|`.

### 3.2 Zero-default enums (layer numbering, converted once at create/pass setup)

```c
typedef enum Status {
    STATUS_OK = 0,
    STATUS_RING_FULL,
    STATUS_OUT_OF_DATE,
    STATUS_SUBOPTIMAL,
    STATUS_SLOT_FULL,
    STATUS_NOT_READY,       /* minimized/suspended swapchain or retryable acquire */
    STATUS_TIMEOUT,
    STATUS_SURFACE_LOST,
    STATUS_DEVICE_LOST,     /* poisons ctx until shutdown */
    STATUS_BAD_PARAM,
    STATUS_BAD_STATE,
    STATUS_ERROR
} Status;

typedef enum LoadOp {           /* 0 = clear: zero-init pass clears */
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

typedef enum CullMode {          /* 0 = back-face culling */
    CULL_BACK = 0,
    CULL_FRONT,
    CULL_NONE,
    CULL_FRONT_AND_BACK
} CullMode;

typedef enum CompareOp {         /* 0 = GREATER (reverse-Z, D4) */
    COMPARE_GREATER = 0,
    COMPARE_LESS,
    COMPARE_GEQUAL,
    COMPARE_LEQUAL,
    COMPARE_EQUAL,
    COMPARE_NOT_EQUAL,
    COMPARE_ALWAYS,
    COMPARE_NEVER
} CompareOp;

typedef enum PolygonMode {       /* 0 = fill */
    POLYGON_FILL = 0,
    POLYGON_LINE,
    POLYGON_POINT
} PolygonMode;

typedef enum Blend {             /* 0 = no blending */
    BLEND_NONE = 0,
    BLEND_ALPHA,
    BLEND_ADD,
    BLEND_MULTIPLY,
    BLEND_PREMULT,
    BLEND_EXPLICIT
} Blend;

typedef enum VertexBuiltin {     /* 0 = no vertex input: fullscreen triangle */
    VERTEX_BUILTIN_NONE = 0,
    VERTEX_BUILTIN_PACKED,
    VERTEX_BUILTIN_DRAW2D
} VertexBuiltin;

typedef enum IndexType {
    INDEX_TYPE_UINT16 = 0,       /* mu_draw2d stream convention */
    INDEX_TYPE_UINT32
} IndexType;

typedef enum PresentMode {       /* 0 = mailbox requested, FIFO fallback */
    PRESENT_MODE_MAILBOX = 0,
    PRESENT_MODE_FIFO,
    PRESENT_MODE_FIFO_RELAXED,
    PRESENT_MODE_IMMEDIATE
} PresentMode;

typedef enum StoreOp {           /* 0 = store: zero-init pass keeps results */
    STORE_OP_STORE = 0,
    STORE_OP_DONT_CARE
} StoreOp;
```

### 3.3 Feature/extension bits (from DESIGN §4.1)

```c
enum {
    MU_VK_FEATURE_SYNCHRONIZATION2       = 1u << 0,
    MU_VK_FEATURE_DYNAMIC_RENDERING      = 1u << 1,
    MU_VK_FEATURE_TIMELINE_SEMAPHORE     = 1u << 2,
    MU_VK_FEATURE_BUFFER_DEVICE_ADDRESS  = 1u << 3,
    MU_VK_FEATURE_DESCRIPTOR_INDEXING    = 1u << 4,
    MU_VK_FEATURE_16BIT_STORAGE          = 1u << 5,
    MU_VK_FEATURE_FULL_DRAW_INDEX32      = 1u << 6,
    MU_VK_FEATURE_MAINTENANCE4           = 1u << 8,
    MU_VK_FEATURE_EXTENDED_DYNAMIC_STATE2 = 1u << 9,
    MU_VK_FEATURE_MAINTENANCE5           = 1u << 10, /* opt-in extension */
    MU_VK_FEATURES_REQUIRED_DEFAULT =
        MU_VK_FEATURE_SYNCHRONIZATION2 |
        MU_VK_FEATURE_DYNAMIC_RENDERING |
        MU_VK_FEATURE_TIMELINE_SEMAPHORE |
        MU_VK_FEATURE_DESCRIPTOR_INDEXING |
        MU_VK_FEATURE_16BIT_STORAGE,
};

enum {
    MU_VK_EXT_SWAPCHAIN = 1u << 0,
    /* optional debug-only extensions are auto-requested in debug builds */
    MU_VK_EXT_PIPELINE_CREATION_FEEDBACK = 1u << 1,
    /* opt-in; if requested and available present fences are used, else fallback */
    MU_VK_EXT_SWAPCHAIN_MAINTENANCE1 = 1u << 2
};
```

Default always requires the five bits in `MU_VK_FEATURES_REQUIRED_DEFAULT`.
Every requested bit is verified **before** a physical device is accepted; a
missing required feature is `MU_PANIC` with the feature named (boot failure,
not recoverable). Optional extension absence logs and falls back.

Exact mapping (every bit maps to named Vulkan fields; no feature bit is assumed
from the API version alone):

| Layer bit | Vulkan enable field / extension |
|---|---|
| `SYNCHRONIZATION2` | `VkPhysicalDeviceVulkan13Features.synchronization2` |
| `DYNAMIC_RENDERING` | `VkPhysicalDeviceVulkan13Features.dynamicRendering` |
| `TIMELINE_SEMAPHORE` | `VkPhysicalDeviceVulkan12Features.timelineSemaphore` |
| `BUFFER_DEVICE_ADDRESS` | `VkPhysicalDeviceVulkan12Features.bufferDeviceAddress` |
| `DESCRIPTOR_INDEXING` | `VkPhysicalDeviceVulkan12Features.descriptorIndexing` + `shaderSampledImageArrayNonUniformIndexing`, `shaderStorageBufferArrayNonUniformIndexing`, `descriptorBindingPartiallyBound` |
| `16BIT_STORAGE` | `VkPhysicalDeviceVulkan11Features.storageBuffer16BitAccess` + `uniformAndStorageBuffer16BitAccess` |
| `FULL_DRAW_INDEX32` | `VkPhysicalDeviceFeatures.fullDrawIndexUint32` |
| `MAINTENANCE4` | `VkPhysicalDeviceVulkan13Features.maintenance4` |
| `EXTENDED_DYNAMIC_STATE2` | `VK_EXT_extended_dynamic_state2` + `VkPhysicalDeviceExtendedDynamicState2FeaturesEXT.extendedDynamicState2` |
| `MAINTENANCE5` | `VK_KHR_maintenance5` + `VkPhysicalDeviceMaintenance5FeaturesKHR.maintenance5` |
| `MU_VK_EXT_SWAPCHAIN_MAINTENANCE1` | `VK_EXT_swapchain_maintenance1` + `VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT.swapchainMaintenance1` |

Descriptor indexing also requires boot checks of per-stage/set descriptor
limits and `vkGetDescriptorSetLayoutSupport` for the root layout (e.g.
`maxPerStageDescriptorSampledImages`, `maxPerStageDescriptorSamplers`,
`maxPerStageDescriptorStorageBuffers`, `maxDescriptorSetSampledImages` must fit
the requested image/buffer/sampler slot arrays; use
`vkGetPhysicalDeviceProperties2` / `VkPhysicalDeviceDescriptorIndexingProperties`).
A device missing any required bit, extension, or limit is skipped; if none
qualifies, `MU_PANIC` names each missing item.

The enabled chain is stored in `ctx.device.features` (`feature_chain`:
`core`, `v11`, `v12`, `v13`, `maintenance5`, `eds2`, plus optional
`swapchain_maintenance1` when that extension is enabled). `MAINTENANCE5`,
`EDS2`, `BUFFER_DEVICE_ADDRESS`, `FULL_DRAW_INDEX32` and
`SWAPCHAIN_MAINTENANCE1` are opt-in; the five required defaults stay the
minimum. There is no pipeline-cache feature (D3: no cache) and no
imageless-framebuffer feature (dynamic rendering has no framebuffers).

---

## 4. Handles and registries

```c
typedef struct buffer   { mu_handle_t h; } buffer;
typedef struct image    { mu_handle_t h; } image;
typedef struct target   { mu_handle_t h; } target;
typedef struct pipeline { mu_handle_t h; } pipeline;
typedef struct program  { mu_handle_t h; } program;
typedef struct sampler  { mu_handle_t h; } sampler;

MU_STATIC_ASSERT(sizeof(buffer) == 8, "8B handle");
/* ... same for every handle type ... */
```

- Invalid handle is all-zero: `{ MU_HANDLE_INVALID }`. Convenience macros
  `MU_VK_NO_BUFFER`, `MU_VK_NO_IMAGE`, ... are per-language aggregate init
  (`(buffer){0}` in C, `buffer{0}` in C++).
- Each kind has its own `mu_handle_pool` inside `ctx`; `*_destroy` frees the
  handle immediately (bumping generation so stale handles fail `valid`) and
  pushes a token into the timeline-keyed delete queue. Destruction is never
  synchronous on the frame path.
- Destroying an invalid/stale handle is a debug `MU_ASSERT` and a no-op in
  release; returning handles after destroy are zeroed by the caller-owned
  variable convention documented in §6. `ctx_shutdown` is idempotent and
  debug-asserts every resource pool is empty before teardown (leak gate).
- The queue is the **redesigned `mu_deferred_free` in `mu_lib`** (breaking
  change: old frame-bucket API replaced by one keyed ring; `mu_lib` tests/docs
  updated). API: `push(retire_value, ptr)`, `reap(completed_value)`,
  `reserve(capacity)`, `drain()`, plus `push_after(cur, delay, ptr)` for old
  N-frame callers. One container covers CPU frame delays and GPU timeline
  values; no second queue type.
- The payload is a preallocated **retire record** (not the handle slot, which
  is reused immediately). Queue entry holds a token into the fixed-capacity
  record pool; the reap callback destroys the Vk/VMA object and returns the
  record to the free list.
- Debug builds: `ctx_shutdown` asserts every pool has zero live resources and
  prints leaks with owner tags; every object is named through
  `vkSetDebugUtilsObjectNameEXT`.
- Bindless slot ids are plain `uint32_t`, `MU_VK_SLOT_NONE` = none, allocated
  through `mu_id_pool`; slot reuse only after the owning retire value completes.

---

## 5. `ctx` — one transparent public object

There is no public `device` type. A `ctx` owns the instance, physical/logical
device, queues, VMA, registries, transient rings, bindless state and frame
state. The complete struct is in `mu_vk.h`; an application stack-allocates it:

```c
ctx c;
if (!ctx_init(&c, &desc)) { /* boot error (usually panics) */ }
...
ctx_shutdown(&c);
```

```c
typedef struct ctx ctx;

/* Called once by ctx_init after the VkInstance exists, before present queue
 * selection / device creation. Return false or VK_NULL_HANDLE => init fails.
 * App owns the surface and destroys it after ctx_shutdown. NULL callback =
 * headless ctx (no swapchain target, no present queue). VkSurfaceKHR is the
 * only Vulkan type at this window boundary. */
typedef bool (*mu_vk_surface_create_fn)(const ctx *c, void *user,
                                        VkSurfaceKHR *out_surface);

typedef struct ctx_desc {
    const char *app_name;
    uint32_t    app_version;
    uint32_t    want_features;        /* MU_VK_FEATURE_*; 0 => REQUIRED_DEFAULT */
    uint32_t    want_ext_bits;        /* MU_VK_EXT_*; SWAPCHAIN for windows */
    const char *const *instance_extensions; /* e.g. glfwGetRequiredInstanceExtensions */
    uint32_t    num_instance_extensions;
    const char *const *device_extensions;   /* extra named device extensions */
    uint32_t    num_device_extensions;
    mu_vk_surface_create_fn create_surface; /* optional; required for swapchain */
    void       *surface_user;         /* passed to create_surface unchanged */
    DeviceType  prefer_type;          /* 0 => DISCRETE (prefer); falls back any 1.3 */
    bool        enable_validation;    /* debug: enable if layer present, else log */
    uint64_t    uniform_ring_bytes;   /* 0 => MU_VK_RING_UNIFORM_DEFAULT_BYTES */
    uint64_t    vertex_ring_bytes;    /* 0 => MU_VK_RING_VERTEX_DEFAULT_BYTES */
    uint64_t    staging_ring_bytes;   /* 0 => MU_VK_RING_STAGING_DEFAULT_BYTES */
    uint32_t    max_image_slots;      /* 0 => MU_VK_MAX_IMAGE_SLOTS */
    uint32_t    max_buffer_slots;     /* 0 => MU_VK_MAX_BUFFER_SLOTS */
    uint32_t    max_samplers;         /* 0 => MU_VK_MAX_SAMPLERS */
    uint32_t    max_pending_uploads;  /* 0 => MU_VK_MAX_PENDING_UPLOADS */
    uint32_t    delete_queue_capacity;/* 0 => MU_VK_DELETE_QUEUE_CAPACITY */
    uint32_t    max_retire_records;   /* 0 => MU_VK_MAX_RETIRE_RECORDS */
    void       *user_pNext;           /* appended last; UB if duplicates owned struct */
} ctx_desc;

bool ctx_init(ctx *c, const ctx_desc *desc);
void ctx_shutdown(ctx *c);            /* idempotent; waits idle then drains */
void ctx_wait_idle(ctx *c);           /* explicit sync; never called by frame path */
const char *status_str(Status s);     /* static string; cold path */
```

`ctx_init` contract:
- Zero-initialised `ctx_desc` is valid (desktop defaults, validation on in
  debug, no window). Sets up: instance, debug messenger if available/enabled,
  calls `create_surface` if non-null **after instance, before device** and
  stores the resulting `VkSurfaceKHR` in `ctx.instance.surface`, then selects
  physical device, creates logical device/queues, VMA, one descriptor-set
  layout, one root pipeline layout (shared by graphics/compute; push-constant
  range `VK_SHADER_STAGE_ALL`), 3 root descriptor sets (one per frame slot)
  pre-filled with placeholders (1x1 magenta/white checker image, zero
  buffer), transient rings, sync
  objects, command buffers, delete queue and retire-record pool, and preallocated
  bindless update/upload scratch.
- Physical device selection filters candidates by Vulkan 1.3 + every requested
  feature/extension/subfeature/limit and presentability to the surface on the
  chosen present family; it does not select first then discover a missing
  feature. Prefer `prefer_type` (0 => DISCRETE), then any qualifying 1.3 device
  (including lavapipe/CPU). If none qualifies, `MU_PANIC` names each missing
  item. Queues: one graphics+compute queue, one present queue (may share the
  graphics family; selected after surface exists), one dedicated transfer queue
  only if a separate family exists (reserved for future explicit transfers).
- With `create_surface` non-null, `VK_KHR_surface` and the supplied instance
  platform extensions are required; `MU_VK_EXT_SWAPCHAIN` enables swapchain
  support. Without swapchain extension, a window callback is an invalid config.
- Runtime fatal statuses: `STATUS_DEVICE_LOST` sets `ctx.hot`/device poison flag;
  every subsequent status-returning call except `ctx_shutdown`/`ctx_wait_idle`
  returns `STATUS_DEVICE_LOST`, bool-returning calls return `false`, and void
  calls are no-ops until shutdown. `STATUS_SURFACE_LOST` is returned to the
  caller, who must stop presenting and recreate the window/surface (shutdown +
  init in v1). `STATUS_NOT_READY`, `STATUS_TIMEOUT`, `STATUS_OUT_OF_DATE` are
  retryable.
- Boot failures (`VkResult`, missing required feature) call `MU_PANIC` with
  struct/result names. Missing validation layer is logged and ignored.

### 5.1 Public layout in `ctx` (transparent, read-only for applications)

`ctx` is composed of nested snake_case state structs rather than one flat field
list. The struct is still fully transparent, stack-allocated and accessor-free;
applications may read fields, but modifying any field is unsupported and debug
builds may assert invariants assuming they are unchanged.

```c
typedef struct feature_chain {
    VkPhysicalDeviceFeatures2               core;
    VkPhysicalDeviceVulkan11Features        v11;
    VkPhysicalDeviceVulkan12Features        v12;
    VkPhysicalDeviceVulkan13Features        v13;
    VkPhysicalDeviceMaintenance5FeaturesKHR maintenance5; /* opt-in */
    VkPhysicalDeviceExtendedDynamicState2FeaturesEXT eds2; /* opt-in */
    VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT swapchain_maintenance1; /* opt-in ext */
} feature_chain;

typedef struct instance_state {
    VkInstance instance;
    VkDebugUtilsMessengerEXT debug_messenger; /* NULL in release / absent layer */
    VkSurfaceKHR surface;             /* callback-created primary; NULL = headless */
    /* cold: loader, validation and extension state */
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
    void *vma;                        /* VmaAllocator; opaque here */
    /* cold: memory properties, extension state */
} device_state;

typedef struct frame_state {
    MU_ALIGN(64) cmd cmd;             /* valid between frame_begin/end */
    VkCommandBuffer cmdbuf;
    VkCommandPool cmdbuf_pool;
    VkSemaphore image_available;      /* binary acquire wait; reused only after slot wait */
    uint64_t timeline_value;          /* reserved at frame_begin, signalled at submit/abort */
    uint64_t staging_tail;            /* per-usage ring cursors */
    uint32_t acquired_image;          /* swapchain image index; UINT32_MAX = offscreen/none */
    bool has_previous_submission;     /* first use skips timeline wait (no underflow) */
    bool submitted;                   /* frame_submit/abort called; present/end allowed */
    bool presented;                   /* present called for swapchain frame */
    /* uniform/vertex cursors, cached bound pipeline/layout, push constants */
} frame_state;
MU_STATIC_ASSERT(sizeof(frame_state) % 64 == 0, "frame lanes padded to cache lines");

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
    VkSwapchainKHR swapchain;         /* current; old retired via oldSwapchain */
    VkSwapchainKHR old_swapchain;     /* pending retire; destroyed on reattach */
    Format format, depth_format;
    uint32_t width, height;
    PresentMode present_mode;
    bool vsync;
    bool needs_recreate;
    bool suspended;                   /* minimized/zero extent: frame_begin NOT_READY */
    bool has_present_fences;          /* maintenance1 active */
    bool concurrent_families;         /* swapchain images shared graphics+present */
} swapchain_cold;

typedef struct swapchain_state {
    swapchain_hot hot;                /* arrays first */
    swapchain_cold cold;              /* metadata after */
} swapchain_state;

typedef struct delete_queue {
    mu_deferred_free queue;           /* keyed {retire_value, token} ring */
    retire_record *records;           /* preallocated; grown only at frame_begin */
    uint32_t record_capacity;
    uint32_t record_free_head;        /* intrusive free-list index */
    uint32_t previous_peak;
    uint64_t last_submitted_timeline;
} delete_queue;

typedef struct bindless_state {
    VkDescriptorSetLayout set_layout;
    VkDescriptorPool pool;
    VkDescriptorSet sets[MU_VK_FRAMES_IN_FLIGHT]; /* 3 sets; updated only when own slot free */
    VkPipelineLayout root_layout;
    mu_id_pool image_ids, buffer_ids, sampler_ids;
    /* per-frame-slot dirty bitsets + dirty counts, one per kind; 4096 slots = 64 u64 words */
    uint64_t *dirty_image_bits[MU_VK_FRAMES_IN_FLIGHT];
    uint64_t *dirty_buffer_bits[MU_VK_FRAMES_IN_FLIGHT];
    uint64_t *dirty_sampler_bits[MU_VK_FRAMES_IN_FLIGHT];
    uint32_t dirty_image_count[MU_VK_FRAMES_IN_FLIGHT];
    uint32_t dirty_buffer_count[MU_VK_FRAMES_IN_FLIGHT];
    uint32_t dirty_sampler_count[MU_VK_FRAMES_IN_FLIGHT];
    /* boot-allocated scratch for ONE batched vkUpdateDescriptorSets per flush */
    VkWriteDescriptorSet *write_scratch;
    VkDescriptorImageInfo *image_info_scratch;
    VkDescriptorBufferInfo *buffer_info_scratch;
    VkDescriptorImageInfo *sampler_info_scratch;
    /* mirror arrays, placeholders, bound-validation sets */
} bindless_state;

typedef struct ctx_hot {
    uint32_t frame_slot;
    uint32_t frame_number;
    Status frame_status;
    cmd *active_cmd;
    /* active ring cursors, bound pipeline/layout, push-constant staging */
} ctx_hot;

typedef struct ctx {
    MU_ALIGN(64) ctx_hot hot;         /* first field; touched per draw/record */
    MU_ALIGN(64) frame_state frames[MU_VK_FRAMES_IN_FLIGHT];
    MU_ALIGN(64) swapchain_state swapchain; /* embedded primary; hot then cold */
    target swapchain_target;          /* handle passed to frame/pass */
    delete_queue deletes;
    bindless_state bindless;
    instance_state instance;
    device_state device;
    /* registries, effective config, debug state, third-party table pointers */
} ctx;
```

Layout and lifetime rules:

| Domain | Access | Contents | Freed |
|---|---|---|---|
| HOT | per draw / record | `ctx.hot`, active lane of `frames[]`, hot halves of `swapchain`; ring cursors, dirty bitset check, cached bound pipeline/layout, push-constant staging | never (reset per frame) |
| WARM | per pass / frame boundary / resize | `frames[3]`, `swapchain_hot` arrays, root descriptor sets, target info, upload records, update scratch | at shutdown / reattach |
| COLD | boot / asset load / teardown / resize | `instance_state`, `device_state`, `swapchain_cold`, pipeline layouts, registries, debug names, retire-record pool base | at shutdown |

- `ctx` starts with the 64-byte-aligned hot block; each `frame_state` is
  `MU_ALIGN(64)` and padded to a 64-byte multiple, so per-frame lanes never
  share a cache line. `swapchain_state` splits hot arrays from cold metadata.
- `MU_STATIC_ASSERT`s pin hot offsets/sizes (including `sizeof(frame_state) % 64 == 0`);
  adding a cold field ahead of hot data fails the compile.
- The hot record path does not chase cold pointers; cold handles are fetched
  once at `frame_begin`/`frame_submit`/resize.
- `cmd` and the nested state structs are declared before `ctx`; the section
  order in this document is logical, not textual.
- No ABI-stability promise across header revisions; single-header consumers
  rebuild with the header.

### 5.2 Deferred destruction: timeline-keyed `mu_deferred_free`

`mu_lib/mu/mu_deferred_free.h` is redesigned (breaking change) from the old
frame-bucket bucket array into one keyed FIFO ring:

```c
typedef struct mu_deferred_free_entry {
    uint64_t retire_value;
    void    *ptr;
} mu_deferred_free_entry;

bool     mu_deferred_free_init(mu_deferred_free *q, uint32_t capacity,
                               mu_deferred_free_fn fn, void *user);
bool     mu_deferred_free_push(mu_deferred_free *q, uint64_t retire_value, void *ptr);
bool     mu_deferred_free_push_after(mu_deferred_free *q, uint64_t current,
                                     uint32_t delay, void *ptr); /* inline: current+delay */
uint32_t mu_deferred_free_reap(mu_deferred_free *q, uint64_t completed_value);
bool     mu_deferred_free_reserve(mu_deferred_free *q, uint32_t capacity);
uint32_t mu_deferred_free_pending(const mu_deferred_free *q);
void     mu_deferred_free_drain(mu_deferred_free *q);
void     mu_deferred_free_destroy(mu_deferred_free *q);
```

- Keys are non-decreasing; `reap(completed)` pops the head while
  `head.retire_value <= completed` and runs the callback for each entry.
- `push_after(cur, delay, ptr)` reproduces old N-frame behavior for CPU callers
  (`push(cur + delay)`), so one container serves both use cases. Old
  `init(frames, ...)`, `push(ptr)`, `advance()` bucket API is removed;
  `mu_lib` tests/docs are updated.
- Payload ownership is a **preallocated retire-record pool + token** inside
  `ctx.deletes`: cleanup allocates a record from the free list `{kind, VkBuffer/
  VkImage, VmaAllocation, ...}`, pushes its **index token** (not a raw record
  pointer; growing at frame_begin may move the array), then frees the handle
  immediately. Callback destroys the Vk/VMA object and returns the record.
  No per-destroy `malloc`; default 1024 queue entries + 1024 records ≈ 60–70 KiB.
- Clock: during recording, a destroy tags `frame.timeline_value` (reserved as
  `++counter` at `frame_begin`). Outside a frame it tags
  `last_submitted_timeline`. `frame_end` reads the completed timeline and calls
  `reap`. A dropped/aborted frame is submitted as an empty (or layout-transition)
  frame that still signals its reserved timeline value; entries keyed to it
  retire normally.
- Timeline waits use the per-slot previous submission value (skip if that slot
  was never submitted); no unsigned `frame_number - frames_in_flight`
  underflow. Values are strictly increasing; queue keys non-decreasing (debug
  assert). `vkGetSemaphoreCounterValue`/`vkWaitSemaphores`/submit results are
  checked; device lost poisons ctx.
- Capacity: at `frame_begin`, grow queue and record pool to
  `max(current, previous_peak * 2)`; mid-frame overflow is `MU_PANIC` in debug,
  and in release waits/reaps oldest completed entries to make room, growing at
  the next frame boundary.
- Shutdown: idempotent; `ctx_wait_idle` (checks result) then `drain()` retires
  everything.

---

## 6. Resource API

### 6.1 Buffers and images

```c
typedef struct buffer_desc {
    uint64_t    size_bytes;
    uint32_t    usage;          /* BufferUsage bits */
    bool        host_visible;   /* persistent mapped host buffer when true */
    const char *debug_name;
} buffer_desc;

bool  buffer_create(ctx *c, const buffer_desc *desc, buffer *out);
void  buffer_destroy(ctx *c, buffer b);        /* deferred GPU destroy */
void *buffer_map(ctx *c, buffer b);            /* NULL if not host-visible */
void  buffer_unmap(ctx *c, buffer b);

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

bool image_create(ctx *c, const image_desc *desc, image *out);
void image_destroy(ctx *c, image img);

typedef struct image_upload_desc {
    uint32_t    mip_level;
    uint32_t    array_layer;
    uint32_t    offset[3];      /* texel x/y/z offset; z = depth slice */
    uint32_t    extent[3];      /* texel width/height/depth; 0 => remaining to edge */
    uint32_t    row_pitch_bytes;/* 0 => tightly packed rows */
    const void *pixels;
    uint64_t    size_bytes;
} image_upload_desc;

Status image_upload(ctx *c, image img, const image_upload_desc *desc);
```

`image_upload` copies `pixels` into the staging ring **immediately** (caller
may free/reuse the input after return) and appends an upload record. If a
frame is active, the `vkCmdCopyBufferToImage` + `TRANSFER_DST ->
SHADER_READ`/target layout barrier is recorded in that frame's command buffer;
outside a frame it is recorded at the next `frame_begin` from the
preallocated pending-upload array (`MU_VK_MAX_PENDING_UPLOADS` default 1024,
overridable in `ctx_desc`). Full returns `STATUS_RING_FULL` (staging ring or pending-upload
record array exhausted); `STATUS_BAD_PARAM` for invalid bounds/usage/format.
Debug builds assert the bad-param cases. No host stall, no
`vkQueueWaitIdle` on the frame path; source-side copy requires
`VK_IMAGE_USAGE_TRANSFER_DST_BIT`. Future mip-chain batch helpers are
out of scope; per-mip upload uses the same descriptor.

### 6.2 Barriers and commands

```c
typedef struct cmd {
    ctx            *ctx;
    VkCommandBuffer vk;
} cmd;

typedef struct image_barrier {
    image       img;
    Aspect      aspect;
    uint32_t    src_stage;      /* Stage bits (layer enum values) */
    uint32_t    src_access;     /* Access bits */
    uint32_t    dst_stage;
    uint32_t    dst_access;
    ImageLayout new_layout;     /* LAYOUT_UNDEFINED allowed to discard */
} image_barrier;

typedef struct buffer_barrier {
    buffer      buf;
    uint32_t    src_stage, src_access, dst_stage, dst_access;
} buffer_barrier;

typedef struct barrier_desc {
    const image_barrier  *images;  uint32_t num_image_barriers;
    const buffer_barrier *buffers; uint32_t num_buffer_barriers;
} barrier_desc;

void cmd_barrier(cmd *cmd, const barrier_desc *desc); /* one sync2 submit */
```

- Stage/Access are layer-owned flag values (converted once in `cmd_barrier`);
  no `VkPipelineStageFlags2`/`VkAccessFlags2` crosses to the app.
- The layer mirrors each image's current layout in its handle record (boot
  `LAYOUT_UNDEFINED`; updated by create/upload, `pass_begin/pass_end`,
  `cmd_barrier`, and target recreate). `oldLayout` comes from that mirror;
  debug builds assert transition consistency. Apps never pass/track
  `oldLayout`.
- All barriers in one `barrier_desc` are emitted in one
  `vkCmdPipelineBarrier2` call (batched arrays); no hidden per-draw barrier.
- Pass describes attachments via `target` (one description for offscreen and
  swapchain):

```c
typedef struct pass_desc {
    target      target;          /* required; remaining fields may be zero */
    LoadOp      color_load[MU_VK_MAX_COLOR_ATTACHMENTS];       /* 0 => CLEAR */
    float       clear_color[MU_VK_MAX_COLOR_ATTACHMENTS][4];   /* 0 => transparent black */
    StoreOp     color_store[MU_VK_MAX_COLOR_ATTACHMENTS];      /* 0 => STORE */
    ImageLayout color_final_layouts[MU_VK_MAX_COLOR_ATTACHMENTS]; /* 0 => target default */
    LoadOp      depth_load;          /* 0 => CLEAR */
    float       depth_clear;         /* 0 => 0.0 (reverse-Z far) */
    StoreOp     depth_store;         /* 0 => STORE */
    ImageLayout depth_final_layout;  /* 0 => target default */
} pass_desc;

void pass_begin(cmd *cmd, const pass_desc *desc);
void pass_end(cmd *cmd);
```

- `color_final_layouts[i] == LAYOUT_UNDEFINED` (zero) means the target's
  documented default (swapchain: `PRESENT_SRC_KHR`; offscreen: default layout
  recorded in `target_info`); a non-zero value is explicit per D1.
  `depth_final_layout == LAYOUT_UNDEFINED` means `target_info`'s
  `depth_default_final_layout` (depth/stencil attachment layout); non-zero is
  explicit.
- `StoreOp` zero means `STORE`; `STORE_OP_DONT_CARE` is the opt-in transient
  store elimination. Accepting all-zero `pass_desc` (except `target`) keeps the
  "clear/keep every attachment" default valid while allowing store elision.
- Dynamic rendering only: no `VkRenderPass`/`VkFramebuffer` exists.

### 6.3 Targets, swapchain, surface

```c
typedef struct target_desc {
    uint32_t num_colors;
    Format   color_formats[MU_VK_MAX_COLOR_ATTACHMENTS];
    Format   depth_format;      /* FORMAT_UNDEFINED => none */
    uint32_t width;
    uint32_t height;
    uint32_t sample_count;      /* 0 => 1 */
    const char *debug_name;
} target_desc;

typedef struct target_info {
    uint32_t width;
    uint32_t height;
    uint32_t num_colors;
    Format   color_formats[MU_VK_MAX_COLOR_ATTACHMENTS];
    Format   depth_format;
    uint32_t sample_count;
    bool     is_swapchain;
    ImageLayout default_final_layout[MU_VK_MAX_COLOR_ATTACHMENTS];
    ImageLayout depth_default_final_layout;
} target_info;

bool       target_create(ctx *c, const target_desc *desc, target *out);
void       target_destroy(ctx *c, target t);
target_info target_get_info(ctx *c, target t);
Status     target_reattach(ctx *c, target t, uint32_t width, uint32_t height);

typedef struct swapchain_desc {
    uint32_t    width;              /* 0 => surface current extent */
    uint32_t    height;
    Format      color_format;       /* FORMAT_UNDEFINED => BGRA8_SRGB preferred */
    Format      depth_format;       /* FORMAT_UNDEFINED => none */
    PresentMode present_mode;       /* 0 => MAILBOX requested, FIFO fallback */
} swapchain_desc;

bool   swapchain_target_create(ctx *c, const swapchain_desc *desc, target *out);
```

- No public surface type/APIs. `ctx_desc.create_surface` ran inside `ctx_init`
  and its `VkSurfaceKHR` lives in `ctx.instance.surface`; the caller owns it
  and destroys it with `vkDestroySurfaceKHR(c.instance.instance, surface,
  NULL)` **after** `ctx_shutdown`. A null callback gives headless ctx. Swapchain
  target creation requires a surface + `MU_VK_EXT_SWAPCHAIN`; otherwise fails
  (`false`, debug assert, reason logged).
- `ctx.swapchain` is the embedded primary swapchain state (`hot` arrays first,
  `cold` metadata after); `ctx.swapchain_target` is the `target` handle passes
  use. `swapchain_target_create` fills both and registers the target.
  `MU_VK_MAX_SWAPCHAIN_IMAGES` = 8; creation validates
  `minImageCount/maxImageCount` fits, clamps image count to the supported
  range and static cap, checks usage subset of surface-supported usage, picks
  composite alpha/supported format from surface list, resolves
  `currentExtent` (`0xFFFFFFFF` sentinel => nonzero requested extent; `0x0`
  or sentinel with no requested extent => creation fails `false` with reason
  logged, because later minimize is handled by `target_reattach(t, 0, 0)`),
  and uses `VK_SHARING_MODE_CONCURRENT` with graphics+present families when
  they differ (avoids per-frame ownership handoffs).
- `target_reattach(ctx, t, 0, 0)` on a swapchain target is a **deferred
  no-op**: keeps old swapchain/images/views alive, sets `cold.suspended =
  true`, returns `STATUS_NOT_READY`. `frame_begin` returns `STATUS_NOT_READY`
  while suspended without acquiring an image or reserving timeline state.
  Positive extent: requery capabilities; if still zero/sentinel-no-size return
  `STATUS_NOT_READY` (keep target/suspended); validate requested extent
  against `currentExtent` when fixed and against min/max extent (image count
  is clamped, extent is validated) or return `STATUS_BAD_PARAM` and keep
  target; otherwise create new swapchain with `oldSwapchain = old`, build new
  views, swap arrays, mark old for retirement (present fences if maintenance1
  else `vkDeviceWaitIdle` fallback), clear suspended. Offscreen target with
  zero extent returns `STATUS_BAD_PARAM`.
- `VK_EXT_swapchain_maintenance1`: if `MU_VK_EXT_SWAPCHAIN_MAINTENANCE1` was
  requested and extension/features are present, attach present fences per
  image/present and destroy old swapchain only after its present fences signal.
  Otherwise fallback waits `vkDeviceWaitIdle` before destroying the old
  swapchain; never infer present completion from the frame timeline/fence.
- Acquire result mapping: `SUCCESS` -> proceed; `SUBOPTIMAL` -> proceed with
  this frame and set `needs_recreate` (reattach after present); `OUT_OF_DATE`
  -> no image acquired, no submit/present, return `STATUS_OUT_OF_DATE`;
  `TIMEOUT`/`NOT_READY` -> skip frame status; `SURFACE_LOST` ->
  `STATUS_SURFACE_LOST`; `DEVICE_LOST` -> `STATUS_DEVICE_LOST` (poison ctx).
  Present mapping: `OUT_OF_DATE` -> `STATUS_OUT_OF_DATE`, `SUBOPTIMAL` ->
  `STATUS_SUBOPTIMAL`, lost statuses as above.
- `target_info` for a swapchain target reports current extent and current
  attachment formats; transient rings and pipelines are untouched by reattach.

### 6.4 Bindless slots and samplers

```c
bool image_bind(ctx *c, image img, uint32_t *out_slot);
bool buffer_bind(ctx *c, buffer b, uint32_t *out_slot);
bool sampler_bind(ctx *c, sampler s, uint32_t *out_slot);
void image_unbind(ctx *c, uint32_t slot);    /* deferred reuse via retire clock */
void buffer_unbind(ctx *c, uint32_t slot);
void sampler_unbind(ctx *c, uint32_t slot);
void bindless_flush(ctx *c);                 /* optional, before first pass_begin */

typedef struct sampler_desc {
    bool    linear_filter;      /* false => nearest */
    bool    repeat;             /* false => clamp to edge */
    bool    compare_enable;     /* shadow sampler */
    CompareOp compare_op;       /* 0 => GREATER */
    float   max_anisotropy;     /* 0 => 1.0 */
    const char *debug_name;
} sampler_desc;

bool sampler_create(ctx *c, const sampler_desc *desc, sampler *out);
void sampler_destroy(ctx *c, sampler s);
```

- Decoupled model: `SAMPLED_IMAGE` array + separate `SAMPLER` array + buffer
  slots. Capacity defaults 4096 images / 4096 buffers / 16 samplers,
  overridable in `ctx_desc` (slot ids are plain `uint32_t` per kind;
  `MU_VK_SLOT_NONE` = none; kind is known by API type — no encoded kind bits).
- `image_bind`/`buffer_bind`/`sampler_bind` set the slot bit and increment the
  count in that kind's bitset for **all three frame slots** (so every frame
  slot independently learns about the change). `frame_begin(slot)` waits that
  slot's previous submission, then flushes **only `sets[slot]`** for each dirty
  kind. Never writes another slot's set; never uses `UPDATE_AFTER_BIND`.
- One flush emits **one** `vkUpdateDescriptorSets` call containing all dirty
  image/buffer/sampler writes for that slot, built in boot-allocated scratch
  (`MU_VK_MAX_*` slots + sampler entries); worst-case write count =
  unique dirty slots, API calls = 1 (0 when clean). Batching shortens API-call
  overhead only; descriptor-write count is counted separately.
- `bindless_flush(ctx)` is legal only after `frame_begin` and before the first
  `pass_begin`: flushes the current slot's set immediately (same cost as the
  next frame auto-flush) and clears only current slot's bits; without it,
  binds/unbinds done during recording become visible at the **next**
  `frame_begin` for that slot (each slot picks them up independently).
- Slot is not reusable until the deferred-retire timeline value passes
  (`mu_deferred_free` clock); placeholder magenta/white checker image and zero
  buffer fill every slot at boot.
- Required descriptor-indexing subfeatures/limits are verified at boot (see
  §3.3); missing item is reported by name, not discovered as a draw-time
  validation error.
- Rejected alternatives (reasons): global dirty set (lagging slots miss
  changes); write all 3 sets per change (overwrites descriptors pending frames
  are reading); `UPDATE_AFTER_BIND` (does not make writes race-free; extra
  flags/slow paths); per-slot `mu_sparse_set` (larger/scattered tracking
  footprint than bitsets); change-log+cursors (duplicate writes/coalescing
  scratch and cross-slot log lifetime); one API call per entry/kind (more host
  calls for same writes).

### 6.5 Shader programs

```c
typedef struct program_desc {
    const void *vs_spirv;  uint64_t vs_size_bytes;
    const void *fs_spirv;  uint64_t fs_size_bytes;
    const void *cs_spirv;  uint64_t cs_size_bytes; /* compute program when non-null */
    const char *debug_name;
} program_desc;

bool program_create(ctx *c, const program_desc *desc, program *out);
void program_destroy(ctx *c, program p);
```

SPIR-V agnostic: the layer loads bytes and never invokes a shader compiler at
runtime. Shaders for this layer live in `mu_vk/shaders/*.slang` and are compiled
by slangc at build time.

### 6.6 Pipelines (no spec constants)

```c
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
    uint32_t num_streams;
    vertex_stream streams[MU_VK_MAX_VERTEX_STREAMS];
    uint32_t num_attrs;
    vertex_attr attrs[MU_VK_MAX_VERTEX_ATTRS];
    VertexBuiltin builtin;
} vertex_desc;

typedef struct pipeline_desc {
    program   program;
    uint32_t  num_colors;
    Format    color_formats[MU_VK_MAX_COLOR_ATTACHMENTS];
    Format    depth_format;             /* FORMAT_UNDEFINED => none */
    uint32_t  sample_count;             /* 0 => 1 */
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

bool pipeline_create(ctx *c, const pipeline_desc *desc, pipeline *out);
void pipeline_destroy(ctx *c, pipeline p);
bool pipeline_matches_pass(const pipeline *p, const pass_desc *pass); /* debug check */
```

- `spec_consts` is deleted (D17); `bindings.h` is the single source of truth for
  launch/format constants.
- Renamed pass-1 `depth_write : 1` to `depth_write_off : 1` so zero-init means
  depth write on, matching DESIGN §4.3's stated zero-init contract.
- Zero-init `pipeline_desc` (except `program`): reverse-Z, depth write on, no
  depth bias, back cull, triangles, fill, no blending, 1 sample, fullscreen
  triangle (no vertex input). Vertex attribute struct: layer-owned
  `vertex_attr` with location/binding/format/offset (`_bytes` suffix for offset)
  instead of `VkVertexInputAttributeDescription`; this keeps `Vk*` out of the
  app-facing API and is converted at create.
- One global root pipeline layout shared by graphics and compute pipelines; the
  recipe has no layout field. It uses the one descriptor-set layout, binds the
  same 3 per-frame-slot sets, includes the decoupled bindless arrays and the
  dynamic uniform-buffer binding used by the transient uniform ring, and has a
  push-constant range with `stageFlags = VK_SHADER_STAGE_ALL`. `cmd_push_constants`
  records `vkCmdPushConstants(root_layout, VK_SHADER_STAGE_ALL, ...)`; this
  satisfies the rule that `VkPushConstantsInfo.stageFlags` include every stage
  in an overlapping range. Vulkan permits ranges/stages unused by a particular
  graphics or compute pipeline, so separate layouts are unnecessary. Rejected:
  two domain layouts (extra boot handle/current-layout tracking for no frame
  gain); moving compute push constants to UBO/SSBO; raw stage flags in the
  public API; any unmeasured "one layout is faster" claim.
- Creation is load-time only: debug asserts no frame is currently recording
  (`ctx.hot.active_cmd == NULL`); debug attaches
  `VK_EXT_pipeline_creation_feedback` and logs measured creation ms.
- Creation validates `vertex_attr`/`vertex_stream`: format supports
  `VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT`; for a stream with stride > 0,
  `offset_bytes + format texel size <= stride_bytes`; bindings and attributes
  are in range (`< MU_VK_MAX_VERTEX_*`); no implicit vertex-layout assumptions
  are added. Invalid recipe: debug assert + `false` (reason logged); release
  returns `false` without creating a pipeline. `pipeline_matches_pass` checks
  formats/samples in debug.

### 6.7 Transient rings and frame recording

```c
typedef struct slice {
    uint64_t offset_bytes;
    uint64_t size_bytes;
} slice;

bool uniform_push(ctx *c, const void *src, uint32_t size_bytes, slice *out);
bool vertex_push(ctx *c, const void *src, uint64_t size_bytes, uint32_t alignment, slice *out);

typedef struct draw_desc {
    slice    vertices[MU_VK_MAX_VERTEX_STREAMS];
    uint32_t num_vertex_streams;
    slice    indices;
    slice    uniform;           /* slice from uniform_push; size_bytes==0 => none */
    IndexType index_type;
    uint32_t vertex_count;
    uint32_t instance_count;
    uint32_t first_vertex;
    uint32_t first_instance;
} draw_desc;

Status frame_begin(ctx *c, target t);
Status frame_submit(ctx *c);
Status present(ctx *c);
Status frame_end(ctx *c);
Status frame_abort(ctx *c);       /* drop unsubmitted frame; still signals timeline */

void cmd_bind_pipeline(cmd *cmd, pipeline p);
void cmd_push_constants(cmd *cmd, const void *data, uint32_t size_bytes);
void cmd_draw(cmd *cmd, const draw_desc *desc);
void cmd_dispatch(cmd *cmd, uint32_t group_x, uint32_t group_y, uint32_t group_z);
```

- `uniform_push` / `vertex_push` allocate from the per-usage transient ring for
  the current frame; offsets align to `minUniformBufferOffsetAlignment` /
  `minStorageBufferOffsetAlignment` as applicable. On ring exhaustion: debug
  builds `MU_PANIC`; release returns `false` and caller degrades/drops the frame
  (D5) and uses `frame_abort` if already begun.
- Ring sizes are totals split across frames-in-flight; defaults 256 KiB /
  12 MiB / 24 MiB (uniform / vertex / staging), compile-time-overridable macros
  plus `ctx_desc` runtime overrides (0 = default).
- Frame call order is **`frame_begin -> record -> frame_submit -> present ->
  frame_end`** for swapchain targets; offscreen targets skip `present`
  (`frame_begin -> record -> frame_submit -> frame_end`). `present` maps
  `OUT_OF_DATE`/`SUBOPTIMAL` to status; caller may reattach after presenting.
  Invalid order/dead handle is debug assert and `STATUS_BAD_STATE` in release.
- `frame_begin`: grow delete queue/retire-record pool if previous peak higher;
  poison check; if swapchain suspended return `STATUS_NOT_READY` before waiting,
  acquiring or reserving; wait this slot's previous timeline value if
  `has_previous_submission`; acquire the swapchain image if target is swapchain
  (result mapping §6.3; `OUT_OF_DATE`/`TIMEOUT`/`NOT_READY` return without
  reserving a timeline value or starting recording; `SUBOPTIMAL` proceeds and
  sets `needs_recreate`; lost statuses map/poison). Only after acquire succeeds:
  reserve `frames[slot].timeline_value = ++counter`, reset ring cursors and
  active cmd, flush the dirty kinds for **this slot only** (one batched
  `vkUpdateDescriptorSets`, zero calls if clean), apply pending upload records
  (each records copy+layout barrier), and mark the frame active. No unsigned
  frame-number subtraction. Semaphore reuse: `image_available[slot]` is reused
  only after this slot's wait; `render_finished[image]` is per swapchain image
  and is not signalled again until that image is reacquired (present wait
  consumed); maintenance1 present fences are the explicit completion check.
- `frame_submit`: one `vkQueueSubmit2` (Vulkan 1.3 sync2) waiting acquire
  binary semaphore (if any), signalling present binary semaphore (if swapchain)
  and timeline semaphore at reserved value; checks result, maps device lost.
  Marks `submitted`.
- `present`: required once for swapchain frames between submit and end;
  presents acquired image, maps statuses, marks `presented`. `frame_end`:
  validates order, reads `vkGetSemaphoreCounterValue`, checks result, calls
  `mu_deferred_free_reap(completed)`, updates leak/stat counters (debug VMA
  stats), clears active frame state and leaves the frame slot available.
- `frame_abort`: valid after successful `frame_begin` and before
  `frame_submit`/`present`/`end` (drops an unsubmitted frame); resets the
  recorded command buffer, records only an image transition to present layout
  for swapchain targets if needed, submits one empty/layout-transition submit waiting the
  acquire semaphore and signalling the reserved timeline value (and present
  semaphore if swapchain), presents if swapchain, then performs the reap/clear
  half of `frame_end`; offscreen skips present. Thus a dropped frame consumes
  acquire/signal state and entries keyed to its reserved value reap; it never
  leaves a semaphore wait or timeline value untenable.
- Bindless root set is bound once in `pass_begin`; bind program/pipeline only on
  change. `cmd_draw` binds dynamic uniform offset (if `uniform` size > 0),
  vertex ring buffer(s)+offsets (`vkCmdBindVertexBuffers2`), index buffer
  (`vkCmdBindIndexBuffer`), and push constants. Per-draw state-change budget is
  therefore **≤4 calls** (dynamic UBO offset, vertex buffers, index buffer,
  push constants), measured separately from pipeline binds; cache/skip geometry
  binds when unchanged possible later behind measurement. Dynamic UBO chosen
  over bindless UBO slots (fewer descriptor writes/larger tables) or
  push-constants-only (128 B too small for general uniforms).

---

## 7. Generated bindings (D10 scoped, D16 SPIR-V)

- Tool: `mu_vk/tools/gen_bindings.cpp` (C++ host tool using Slang reflection
  from **compiled SPIR-V**, per D16).
- Applies to `mu_vk/shaders` only. `external/mu_lib/mu/shaders` is ignored in
  this project (no repair work in scope).
- Scope D10: constants actually used (`MU_WG_*`, format enums as used), push
  constant field offsets + total `size_bytes`, descriptor binding indices and
  array sizes, plus static assertions for CPU-side mirrors; vertex/G-buffer
  byte layouts only for explicitly laid-out records the CPU writes.
- Output: `mu_vk/generated/bindings.h`, compiled by both CPU TUs and the shader
  tests; `make check-bindings` regenerates and fails on non-empty diff.
- `MU_STATIC_ASSERT(sizeof(push_struct) == MU_VK_REFLECTED_PUSH_SIZE)` and
  offset asserts catch drift at compile time.

---

## 8. Demo and tests

- **Demo** `demo_triangle`: uses **GLFW** (vendored source under
  `mu_vk/third_party/glfw/`), creates window with `GLFW_NO_API`, gets required
  instance extensions, supplies `ctx_desc.create_surface` callback that calls
  `glfwCreateWindowSurface(c->instance.instance, window, NULL, out_surface)`,
  calls `ctx_init`, creates swapchain target and draws triangle with
  `mu_vk/shaders/triangle.slang`. Caller destroys window/surface and
  `VkSurfaceKHR` after `ctx_shutdown`. Separate executable outside layer;
  compile-verified here and runs where display/GPU exists.
- **Tests** (`mu_vk/test/`, plain C99 executables):
  - `t_boot`: ctx_init on lavapipe, prints device/features, clean shutdown;
    repeat shutdown idempotent.
  - `t_feature_gate`: recommends candidate filtering and missing
    feature/extension/descriptor-limit named failures.
  - `t_offscreen`: offscreen target clear + readback, asserts pixel values,
    writes golden PNG via `mu_vk/tools/png.c` (stored-deflate, no libpng).
  - `t_barrier_hazard`: explicit transfer/sample or compute/storage hazard
    declared via `cmd_barrier` Stage/Access + layout mirror; pixel/validation
    check.
  - `t_upload`: `image_upload` region/mip/layer before and inside a frame,
    current vs next-frame visibility, staging wrap, source freed after return;
    pending-upload capacity.
  - `t_bindless_flush`: 3 frames in flight; bind/unbind/rebind every frame;
    dirty slot flush updates only its set after slot wait; `bindless_flush`
    before pass_begin; zero update calls on clean frame; batched one call.
  - `t_leak`: 10k create/destroy churn, asserts zero leaks and invalidated stale
    handles; exercises timeline-keyed retire queue and record pool.
  - `t_delete_queue`: growth at frame_begin, token stability across record
    reallocation, mid-frame overflow policy (debug panic / release wait+reap),
    dropped-frame reserved timeline value.
  - `t_swapchain_policy`: headless unit test of `OUT_OF_DATE`/`SUBOPTIMAL`,
    zero/sentinel extent minimize -> suspended/NOT_READY, oldSwapchain
    replacement, status mapping without window.
  - `t_record_cost`: record-cost benchmark (`mu_bench`), counts update calls vs
    descriptor writes, state-change calls, frame allocations.
- **Build targets** (`mu_vk/Makefile`, C99 for tests, C11 release/bench):
  `check` (`-std=c99 -O2 -Wall -Wextra -Werror -fno-strict-aliasing`),
  `headers` (compile `mu_vk.h` standalone as C99/C11/C++14), `test-headless`,
  `bench` (`-std=c11 -O3 -DNDEBUG`, optional `-flto`), `shaders` (slangc gate
  on `mu_vk/shaders`), `demo` (GLFW), `bindings-check`.

---

## 9. Deviations from DESIGN pass 1 (all user-approved)

| # | Pass 1 | Pass 2 / this header design | Reason |
|---|---|---|---|
| H1 | `ctx` + `device` split; caller-provided `device` storage | Single stack `ctx`, `ctx_init`/`ctx_shutdown`, fully transparent struct | User: no hidden APIs; no need to expose device |
| H2 | Module headers + `impl.c` | Single-header `mu_vk.h` + one `mu_vk_impl.cpp` (implementation block C++) | User: single-header; VMA C++ |
| H3 | `VK_NO_PROTOTYPES` + own function table, `-l:libvulkan.so.1` | Vendored **volk**, runtime loader via dlopen, no `-lvulkan` link | User: use volk |
| H4 | `Vk*` types in structs | Layer-owned enums (`Aspect`, `Format`, `ImageLayout`, `VertexAttr`, ...); `Vk*` types appear only inside the transparent `ctx`/`cmd` state handles and the caller-owned `VkSurfaceKHR` | Meets `Vk*` names gate; zero runtime cost via matching values |
| H5 | Zero-init enum contradictions in `pipeline_desc`/`pass_desc` | Zero-default numbering for `LoadOp`, `Topology`, `Cull`, `CompareOp`, `PolygonMode`; `depth_write_off`; pass uses `target` | Makes zero-init contract real |
| H6 | `win.h` Xlib helper suggested | `ctx_desc.create_surface` callback after instance returns caller-owned `VkSurfaceKHR`; no platform code in layer; demo uses GLFW | User: caller surface callback + GLFW demo |
| H7 | Fixed ring sizes implied | Compile-time defaults + `ctx_desc` overrides, totals 256 KiB/12 MiB/24 MiB | User: overridable defaults |
| H8 | Fixed bindless capacities | Defaults 4096/4096/16, overridable in `ctx_desc` | User choice |
| H9 | `pipeline_desc.spec_consts` placeholder | Deleted (D17) | Avoid two sources of truth |
| H10 | `mu/shaders` repair + D10 mirror of `mu/shaders` | Own minimal `mu_vk/shaders`; `mu/shaders` ignored; D10 applies to `mu_vk/shaders`, SPIR-V reflection | User choice; `mu_gate.slang`/`SHADER_FIXES.md` absent |
| H11 | D12/D13/D14 dispositions pending | Recorded for `mu/shaders` later: D12 leave removed, D13 fix behind named `MU_MORTAR_PEAK` constant, D14 keep duplicates; out of scope now | User answers, ignored while `mu/shaders` is ignored |
| H12 | Hot functions inline-visible (§10 rule 15) | Ordinary cross-TU calls; optional `-flto`; cold/debug paths outlined | Consequence of H2 |
| H13 | Deferred free = `mu_deferred_free` ring of frame buckets (retire depth 4) | Breaking redesign of `mu_deferred_free` in `mu_lib` into one timeline-keyed FIFO ring + `push_after` helper; preallocated retire-record pool + token; grow at `frame_begin`; debug panic / release wait+reap on mid-frame overflow | User: one keyed container for CPU + GPU use cases; no frame-path malloc |
| H14 | Flat `ctx` field list, separate `FlowSwapchain` concept undefined | Nested snake_case state structs (`instance_state`, `device_state`, `frame_state frames[3]`, `swapchain_state`, `delete_queue`, `bindless_state`, `ctx_hot`), strict 64B hot/cold alignment + static asserts; embedded primary swapchain (`ctx.swapchain`) + `ctx.swapchain_target` handle | User: previous-renderer struct organization, hot/cold separation |
| H15 | Implicit feature structs; imageless FB + pipeline cache mentioned | `feature_chain` stored in `device_state` (core, v11, v12, v13, maintenance5, eds2, optional swapchain_maintenance1); 5 required defaults; maintenance5/EDS2/BDA/full_draw_index32/maintenance1 opt-in; no pipeline cache, no imageless FB | D3, dynamic rendering, user choices |
| H16 | Unspecified swapchain/delete capacities | `MU_VK_MAX_SWAPCHAIN_IMAGES` = 8; delete queue / retire records default 1024 (compile-time + `ctx_desc`) | User choice |

### 9.1 Pass 4 decisions with rejected alternatives

| # | Chosen | Rejected alternatives and why |
|---|---|---|
| H17 | Per-slot dirty **bitsets + counts**; flush only `sets[slot]` after that slot’s previous timeline wait; boot scratch; **one** `vkUpdateDescriptorSets` call per dirty slot holding all dirty image/buffer/sampler entries; optional `bindless_flush()` before first `pass_begin`; next-frame visibility otherwise; no `UPDATE_AFTER_BIND` | Write all 3 sets per frame_begin (races with pending frames’ sets); single global dirty set (earlier slots clear changes lagging slots never received); per-slot `mu_sparse_set` (scattered large arrays vs tiny contiguous bitsets); change log + cursors (duplicate writes unless coalesced, log lifetime/growth across 3 slots); `UPDATE_AFTER_BIND` (allows write after bind but not concurrent GPU access; extra flags/slow driver paths); one API call per entry or per slot kind (more host calls for the same writes); same-frame visibility without explicit flush impossible with safe slot update, so flush is opt-in |
| H18 | One `create_surface` callback in `ctx_desc`; `ctx_init` creates instance, callback returns raw `VkSurfaceKHR`, then present queue/device selection; no public surface handle; null callback = headless; app destroys surface after `ctx_shutdown` | Two-phase `ctx_init_device(ctx, surface)` (extra init API phase/state machine); keep `surface` handles/`swapchain_desc.surface` (extra registry/type and multi-surface queue-family ambiguity); assume graphics family can present (non-portable, fails on devices with separate present family); pre-create surface before ctx_init (no instance yet) |
| H19 | `target_reattach(t,0,0)` keeps old swapchain and marks target suspended, returns `NOT_READY`; `frame_begin` short-circuits `NOT_READY`; positive extent checks caps/clamps, creates new swapchain with `oldSwapchain`, then retires old; `OUT_OF_DATE` only from acquire/present | Returning `OUT_OF_DATE` for minimize (invites recreate loop every frame); returning `BAD_PARAM` (minimize is a normal event, not caller error); destroy old first (creation fails at 0 extent and loses target/pending resources); create 0×0 swapchain (invalid Vulkan extent); auto-recreate each frame (thrash) |
| H20 | Optional `VK_EXT_swapchain_maintenance1` present fences when requested/available; fallback `vkDeviceWaitIdle` before destroying old swapchain; never use frame timeline as present proof | Always require extension (breaks systems without layer/extension); keep old swapchain alive until reacquire without present fence (does not prove display/present completion); assume render submit fence means present finished (false; present is separate WSI lifecycle); destroy old before new succeeds |
| H21 | Compact `barrier_desc` arrays (`image_barrier`/`buffer_barrier`) with layer-owned Stage/Access flags; layer mirrors per-image current layout for `oldLayout`; batch into one `vkCmdPipelineBarrier2` | Full-flush `cmd_barrier_image/buffer` without stage/access (cannot express producer/consumer; overly conservative); single helper per barrier only (API-call chatter for arrays); caller-supplied `oldLayout` (burdens app/error-prone); default oldLayout=UNDEFINED silently (discards contents when preserving is needed); expose raw Vk barrier structs (breaks Vk-name gate) |
| H22 | Upload `image_upload` descriptor now (mip/layer/offset/extent/row pitch/size), copy pixels into staging ring **immediately**, record transfer+barrier in current frame if recording else next `frame_begin`; source reusable after return; pending-upload array + `STATUS_RING_FULL/BAD_PARAM` | Full-image mip0/layer0 old API (insufficient for mips/layers/subrect future); mip-chain batch now (extra staging bookkeeping/API); defer source copy until frame (source must stay alive/unsafe); uploads inside frame only (awkward asset path); immediate one-shot transfer submit+wait (frame stall); dedicated transfer queue upload (own CB/submission/semaphore + queue ownership handoff); always require `TRANSFER_DST` absent => reject clearly |
| H23 | Dynamic uniform buffer offset from per-frame uniform ring + vertex/index ring buffer binds in `cmd_draw`; state budget counts them (≤4 state calls/draw plus pipeline bind on change) | Bindless UBO slot (would enlarge table/write path and still need per-draw dynamic offset or descriptor updates); push-constants-only (128 B too small for general uniforms); one big global uniform buffer with CPU writes (needs per-frame slots/descriptor updates); hidden bind caching that skips required offset changes (correctness) |
| H24 | Explicit feature/extension mapping + subfeature and descriptor-limit validation before device selection; skip candidates missing any; `MU_PANIC` names each missing item; optional maintenance1 fallback; statuses add `NOT_READY/TIMEOUT/SURFACE_LOST/DEVICE_LOST/BAD_PARAM/BAD_STATE`; device-lost poisons ctx; `frame_abort`; per-slot timeline waits; pointer-free token indexes; shutdown idempotent | Select by API/device type only then fail later (bad boot diagnostics, half-created device); assume Vulkan 1.3 implies descriptor indexing defaults/limits (subfeatures are opt-in booleans); omit descriptor set layout support/property checks (array limits can fail at pipeline/layout use); panic on runtime `SURFACE_LOST/DEVICE_LOST` (unrecoverable app report vs return); unsigned frame subtraction (first-frame underflow); raw pointers as queue tokens (reallocation dangle); panic on stale handle in release (hard to diagnose; debug assert + no-op safer); custom abort path that leaves acquire semaphore/image/timeline unsignalled (deadlock/leak) |
| H25 | No public surface handle; `VkSurfaceKHR` is callback output only, app owns; app-facing `Vk*` still limited to callback output/caller handles | `surface` registry type (extra API/ownership) and multi-surface ambiguity; raw `VkInstance` in callback signature (more Vk* app names; pass `const ctx*` so app reads instance through transparent `ctx`); layer-owned window creation (violates no-platform-code rule) |
| H26 | Bindless stays desktop `mu_vk`; future mobile bindful is a separate backend reusing core frame/target/ring/barrier/deferred-destroy skeleton with per-slot descriptor pools and per-draw binds; do not bake root bindless layout into shared frame/pass APIs | One forced descriptor abstraction in v1 (premature abstraction/more API); baking bindless root layout/feature requirements into core (blocks mobile bindful reuse); pretending bindless is universally faster (mobile TBDR/driver variance, root rule 14); keeping `UPDATE_AFTER_BIND` (no gain, complexity) |
| H27 | One root pipeline layout shared by graphics/compute, with push-constant range `stageFlags = VK_SHADER_STAGE_ALL`; `cmd_push_constants` uses it with `VK_SHADER_STAGE_ALL`; same 3 per-frame sets; no unmeasured performance claim | Two domain layouts (extra boot handle/current-layout tracking; Vulkan allows unused ranges/stages in a layout, so not required); union of explicit graphics/compute bits plus `VK_SHADER_STAGE_ALL` command flag complications vs a single `ALL` range; moving compute params to UBO/SSBO (extra descriptor traffic/ring offsets, loses push constants); exposing raw `VkShaderStageFlags` in public API; per-pipeline layouts (object churn); benchmark only if profiling later shows stage-mask tracking cost |


### 9.2 Earlier header decisions with rejected alternatives

| # | Chosen | Rejected alternatives and why |
|---|---|---|
| H1 | Single transparent stack `ctx` with init/shutdown | Separate public `device` stored by caller + hidden accessors: extra public type/lifetime and hidden state lookup; heap-allocated opaque ctx: frame-path indirection and no stack embedding; global singleton: breaks multiple contexts/leak isolation. |
| H2 | Single-header `mu_vk.h` + `mu_vk_impl.cpp` | Multiple module headers: more include plumbing and duplicated declarations; implementation in C: VMA is C++ and cannot live in a C TU; header-only with VMA in app: would require app C++ compilation for every user. |
| H3 | Vendored volk + Vulkan-Headers, runtime dlopen, no `-lvulkan` | Direct loader prototypes/`-lvulkan`: link-time dependency and missing dev symlink in sandbox; hand-rolled function pointers: more boilerplate and harder extension loading; static linkage: breaks runtime loader portability. |
| H4 | Layer-owned enum types mapping Vulkan values | Raw `Vk*` enums/structs in app descriptors and pass APIs: breaks API-leakage gate and forces app to include Vulkan headers; converting values at runtime: unnecessary cost because values match; distinct arbitrary values: error-prone mapping and debug assertions. |
| H5 | Zero-valid defaults for `LoadOp`/topology/cull/compare/polygon/depth write, `target` in pass | Keeping Vulkan zero values (e.g. topology point/list mismatch, cull none, depth compare never, load none): zero-init passes would silently mean unintended states; requiring every field set: noisy setup and easy omissions. |
| H6 | Surface callback returns caller-owned `VkSurfaceKHR`; no layer platform code | `win.h`/Xlib helper inside layer: violates no platform code and duplicates GLFW; public surface handle/registry: extra ownership ambiguity; mandatory window callback: prevents headless ctx. |
| H7 | Compile-time ring defaults + `ctx_desc` overrides | Hard-coded ring sizes: cannot test overrun or tune memory; always heap-sized per context with no override: hides memory and adds boot path; tiny fixed rings: break real geometry/uniform loads. |
| H8 | Bindless capacities 4096/4096/16 defaults + `ctx_desc` overrides | Fixed capacities: large enough for atlases but wastes memory in small apps/tests, or too small for big scenes; unbounded dynamic arrays: allocation/validation complexity and no static scratch bound; one capacity for all kinds: wrong image/buffer/sampler ratios. |
| H9 | Delete `spec_consts` placeholder | Keeping placeholder field: two sources of truth for specialization constants and no real implementation; compile-time specialization baked into shaders: avoids per-pipeline runtime constants. |
| H10 | Own minimal `mu_vk/shaders`; ignore `mu/shaders` | Repairing `mu/shaders`: out of scope and referenced files missing; mirroring `mu/shaders` into layer: generated drift and unmaintained duplicates; using runtime shader compiler: adds runtime dependency and defeats SPIR-V-only layer. |
| H11 | Record D12/D13/D14 for future `mu/shaders`, out of scope | Applying those repairs now: `mu/shaders` ignored in this project; silently dropping dispositions: loses recorded user decisions; fixing `mu_gate.slang`: file absent/depends on out-of-scope shaders. |
| H12 | Ordinary public calls, optional LTO, cold/debug outlined | Force-inline all public APIs by header definitions: exposes implementation/VMA and huge compile times; macro-only APIs: debugging and C++ impl boundary issues; noinline hot calls: measurable call overhead on record path. |
| H13 | Timeline-keyed `mu_deferred_free` ring + token records | Old frame-bucket ring (fixed depth 4): can retire too early/late and cannot share CPU ULT/destroy clocks; raw handle pointer payload: slot reuse and array growth dangle; per-destroy malloc: violates zero frame-path allocation; wait-idle on destroy: stalls. |
| H14 | Nested hot/cold `ctx` structs + static asserts, embedded primary swapchain | Flat all-in-one `ctx`: cold fields pollute hot cache lines; heap-allocated swappable primary swapchain struct: indirection/pointer chasing; separate `FlowSwapchain` concept: unclear ownership and duplicate target state; no layout asserts: silent padding regressions. |
| H15 | Stored `feature_chain`; 5 required defaults; opt-in features; no cache/imageless FB | Implicit `pNext` chain at create only: cannot verify/report stored state; requiring every modern feature: excludes devices needlessly (portable defaults only 5); assuming 1.3 feature defaults: descriptor indexing/subfeatures are opt-in; pipeline cache/imageless FB: unnecessary for dynamic rendering/no cache. |
| H16 | 8 swapchain images max; 1024 delete/retire defaults, overridable | Dynamic unbounded swapchain arrays: heap move/reallocation complexity on frame path; too-few static images: fails high-image-count swapchains; fixed delete queue/record capacity: untestable overflow and memory tuning; unlimited growth: allocates on record/frame path contrary to zero-alloc rule. |
