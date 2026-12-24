# `mu_vk_mobile` — Architecture & API Design

Thin, ergonomic, zero-overhead **Vulkan 1.1** mobile renderer over `external/mu_lib`, built as a sibling to the untouched desktop renderer (`mu_vk/`). Designed for shipping **many small indie games on Android** with minimal per-game boilerplate and native TBDR tile-memory performance.

---

## 1. Locked Decisions

| Axis | Decision |
|---|---|
| Isolation | New sibling dir `mu_vk_mobile/`; desktop `mu_vk/` is completely untouched. |
| Vulkan baseline | **Vulkan 1.1** (`minSdk 30` / Android 11; widest Mali / Adreno / PowerVR reach). No 1.2+ core requirements (no timeline semaphores, no dynamic rendering, no descriptor indexing). |
| Queue model | Single graphics+compute queue, externally synchronized (zero hidden mutexes, zero cross-queue ownership transfers). |
| Render passes | Explicit `VkRenderPass` + subpasses, hash-cached `VkRenderPass` & `VkFramebuffer` (native TBDR tile memory & `subpassLoad`). |
| Descriptors | **Option A + D**: 3 fixed sets (`set 0` frame, `set 1` material/pass, `set 2` draw-dynamic; `set 3` unreserved) + **128 B push constants** + optional per-frame reset `VkDescriptorPool` (`desc_alloc_frame`). |
| Vertex input | Hardware vertex + index buffers (primary, optimal for TBDR binning) + optional SSBO vertex pulling for 2D/UI/sprites. |
| GPU allocator | **VMA** (`external/vk_mem_alloc.h`), compiled as C++ (`mu_vk_mobile_impl.cpp`) behind an `extern "C"` header. |
| Transient attachments | `LAZILY_ALLOCATED` + `TRANSIENT_ATTACHMENT_BIT` first-class for depth / MSAA / subpass color, with automatic fallback on non-TBDR/lavapipe. |
| Frames & rings | **2 frames-in-flight** default (`#define`-overrideable); persistent mapped linear rings per frame: **128 KB UBO / 4 MB VBO / 8 MB staging**. |
| Deferred destroy | Per-frame `VkFence` + monotonic `frame_seq` driving `mu_deferred_free` + `mu_handle_pool` quarantine. |
| Pipelines & cache | Explicit `Pipe` handles + upfront `pipe_warm` precompile table keyed via `mu_swiss_map`. `VkPipelineCache` persisted to app files dir via `mu_files` + `mu_save` (CRC32C). |
| API style | Unprefixed C API matching `mu_vk.h` (`Ctx`, `init_ctx`, `pipe_create`, `draw_indexed`, etc.); never included in the same TU as desktop `mu_vk.h`. Transparent stack `Ctx`, `static inline` hot recording helpers over `CmdFnTable` (volk-style, no `-lvulkan`). |
| 2D ergonomics | Separate optional header `mu_vk_mobile_2d.h` (sprite / quad / debug-draw batcher); core `mu_vk_mobile.h` stays strictly low-level GPU. |
| Shaders | GLSL and/or Slang compiled offline to Vulkan 1.1 SPIR-V (`assets/`); shared `shaders/mu_vk_mobile_common.glsl` locks set/binding constants. |
| Platform & test | Clean `mu_platform_mobile.h` seam mirroring `mu_vk/mu_platform.h`: NativeActivity + GameActivity + headless Linux/lavapipe backends. Pre-rotation matrix helper. Suspend/resume keeps pipelines + CPU state alive while recreating swapchain/surface. |

### Non-Goals
- Desktop Vulkan 1.3 / bindless / ray tracing / mesh shaders (that stays in `mu_vk/`).
- Async compute / dedicated transfer queues (v1 is strictly single-queue).
- Runtime shader compilation inside the renderer.
- Hidden mutexes or automatic multi-threaded command recording.

---

## 2. Directory Layout

```text
mu_vk_mobile/
├── DESIGN.md                       # This spec
├── DESCRIPTOR_OPTIONS.md           # Decision record comparing A+D vs B+D vs C
├── mu_vk_mobile.h                  # Pure C public API + static inline hot helpers
├── mu_vk_mobile_impl.cpp           # C++ TU (VMA + volk + Vulkan 1.1 impl, extern "C")
├── mu_vk_mobile_2d.h               # Optional header: sprite/quad/debug-draw batcher
├── mu_platform_mobile.h            # Platform seam (mirrors mu_vk/mu_platform.h)
├── mu_platform_android_native.c    # Legacy NativeActivity backend
├── mu_platform_android_game.c      # GameActivity prefab backend (preferred for new apps)
├── mu_platform_headless.c          # Linux Vulkan / lavapipe offscreen test backend
├── shaders/
│   └── mu_vk_mobile_common.glsl    # Shared set/binding/push-constant contract
└── tests/                          # Host headless tests (lavapipe)
```

---

## 3. `external/mu_lib` Reuse Matrix

| Need in `mu_vk_mobile` | `mu_lib` Module | Verified API / Role |
|---|---|---|
| Typed generational handles (`Buf`, `Img`, `ImgView`, `Pipe`, `Set`, `Pass`, `Fb`, `Sampler`) | `mu_handle_pool.h` | `mu_handle_t`, `mu_handle_make/index/gen`, `mu_handle_pool` dense storage + FIFO quarantine |
| Descriptor slot / subresource index tracking | `mu_id_pool.h` | `mu_id_pool_init/create_id/destroy_id` (range alloc for descriptor batches) |
| Hash caches (`VkRenderPass`, `VkFramebuffer`, `VkSampler`, `VkDescriptorSetLayout`, `Pipe` variants) | `mu_swiss_map.h` | `mu_swiss_map` (64-bit hash key -> cached index/handle), `mu_swiss_map_init/get/destroy` |
| Fence-gated GPU deferred destruction | `mu_deferred_free.h` | `mu_deferred_free_init/push/push_after/drain/destroy` keyed by `frame_seq` |
| Zero-malloc per-frame CPU scratch (barriers, `VkWriteDescriptorSet`, attachment lists, sort keys) | `mu_scratch.h`, `mu_frame_allocator.h` | `mu_scratch_pool` / `mu_scratch_scope`, `mu_frame_allocator` (lane per frame-in-flight) |
| Dynamic arrays (pending uploads, pipeline warm list, destroy batch) | `mu_array.h` | Growable typed arrays backed by `MU_MALLOC`/`MU_FREE` |
| Optional draw-call sorting (front-to-back / state-minimized) | `mu_sort.h` | Opt-in helper over caller-provided `DrawKey[]` |
| `VkPipelineCache` disk persistence & integrity | `mu_files.h`, `mu_save.h` | `mu_save_writer_begin/commit`, `mu_save_crc32c` checksum header + file IO |
| Timing, tracing, logging, atomics | `mu_profile.h`, `mu_log.h`, `mu_atomic.h`, `mu_time.h` | `MuProfileScope`, `mu_profile_end`, `log_logger`, `mu_atomic64_t` |
| Input state in platform seam | `mu_input.h` | `MuInputState` (matching `mu_vk/mu_platform.h`) |

Every allocation in `mu_vk_mobile` flows through `MU_MALLOC`/`MU_FREE` (CPU) or VMA (GPU). Per-frame hot paths (`frame_begin`, `pass_begin`, `cmd_*`, `draw_*`, `frame_end`) perform **zero heap allocations**.

---

## 4. Compile-Time Defaults

Override any macro before `#include "mu_vk_mobile.h"`:

```c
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
#ifndef MU_VKM_PUSH_BYTES
#define MU_VKM_PUSH_BYTES                 128u  /* Vulkan 1.1 guaranteed minimum */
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
#ifndef MU_VKM_DELETE_QUEUE_CAP
#define MU_VKM_DELETE_QUEUE_CAP           1024u
#endif
```

---

## 5. Descriptor Architecture (`Option A + D`)

One **shared global `VkPipelineLayout`** covers all standard graphics pipelines. Switching between shaders never invalidates `set 0`..`set 2`.

| Set | Slot Name | Allocation | Contents |
|---|---|---|---|
| `0` | `DESC_SET_FRAME` | Persistent (or per-frame) | Frame UBO (camera, time, lighting), shadow map, common samplers |
| `1` | `DESC_SET_MATERIAL` | Persistent **or** `desc_alloc_frame` | Albedo / normal / rough-metal / mat UBO — *or* subpass `input_attachment`s / post-FX textures |
| `2` | `DESC_SET_DRAW` | Single persistent `draw_set` + dynamic offset | `UNIFORM_BUFFER_DYNAMIC` pointing into `rings.ubo` |
| `3` | *(unreserved)* | — | Left free below Vulkan 1.1 mobile min `maxBoundDescriptorSets = 4` |
| Push | `MU_VKM_PUSH_BYTES` | Inline CB data | 128 B (model/color/flags/indices) |

### Fixed Binding Slots (also in `shaders/mu_vk_mobile_common.glsl`)
```glsl
// set 0: Frame
#define MU_SET_FRAME              0
#define MU_BIND_FRAME_UBO         0   // uniform buffer (std140)
#define MU_BIND_FRAME_SHADOW      1   // sampler2D / sampler2DShadow
#define MU_BIND_FRAME_TEX0        2   // optional global LUT / env
#define MU_BIND_FRAME_TEX1        3   // optional global depth / aux

// set 1: Material / Pass / Subpass input
#define MU_SET_MATERIAL           1
#define MU_BIND_MAT_TEX0          0   // combined image sampler (albedo / atlas)
#define MU_BIND_MAT_TEX1          1   // combined image sampler (normal)
#define MU_BIND_MAT_TEX2          2   // combined image sampler (rough/metal/AO)
#define MU_BIND_MAT_TEX3          3   // combined image sampler (emissive / aux)
#define MU_BIND_MAT_UBO           4   // uniform buffer (material params)
#define MU_BIND_MAT_INPUT0        5   // subpassInput (input_attachment_index = 0)
#define MU_BIND_MAT_INPUT1        6   // subpassInput (input_attachment_index = 1)

// set 2: Draw (dynamic UBO)
#define MU_SET_DRAW               2
#define MU_BIND_DRAW_UBO          0   // UNIFORM_BUFFER_DYNAMIC into rings.ubo
```

- **Why persistent + transient (`D`):**
  - Static materials use `desc_alloc_persist(&ctx, DESC_SET_MATERIAL)` (updated once at load, never re-written per frame).
  - One-off post-FX, tonemap, bloom, blur, or subpass-input passes use `desc_alloc_frame(&ctx, DESC_SET_MATERIAL)` from `frame[fi].desc_pool`, wiped in O(1) via `vkResetDescriptorPool` once that frame's `VkFence` signals.
  - Because `vkUpdateDescriptorSets` only touches unused transient sets, Vulkan 1.1 has **zero update-while-pending hazards**.
- **Escape hatch:** Compute shaders or unusual post-FX needing storage images/buffers use a separate cached `VkPipelineLayout` via `pipe_compute_create` (still deduped via `mu_swiss_map`).

### Shader Binding Helper (`mu_vk_mobile_common.glsl`)
- Supports both **GLSL** (`glslangValidator` / `glslc --target-env=vulkan1.1`) and **Slang** (`-target spirv -profile spirv_1_3`).
- Apps load precompiled `.spv` bytes from Android assets (`app_asset_read`) or embedded arrays; `mu_vk_mobile` only takes `(const void *spv, size_t bytes)`.

---

## 6. TBDR RenderPass, Subpasses & Transient Attachments

On Mali / Adreno / PowerVR, keeping attachments in **on-chip tile memory** avoids huge DRAM bandwidth and battery drain.

### Core Rules
1. **Always prefer `LOAD_OP_CLEAR` or `LOAD_OP_DONT_CARE`** over `LOAD_OP_LOAD` (loading a full-screen attachment from DRAM destroys TBDR performance).
2. **Always use `STORE_OP_DONT_CARE`** on transient depth, stencil, MSAA color, and intermediate subpass color attachments.
3. **Transient attachments are first-class:** `IMG_USAGE_TRANSIENT` requests:
   - `VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT`
   - VMA memory preference `VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT`
   - Automatic fallback to regular device-local memory on GPUs without lazy memory (e.g. desktop Linux / lavapipe), recorded in `ctx.caps.has_lazy_memory`.
4. **Hash-cached `VkRenderPass` & `VkFramebuffer`:**
   - `pass_get(Ctx *c, const PassDesc *desc)` hashes attachment formats, sample counts, load/store ops, initial/final layouts, subpass color/depth/resolve/input indices, and dependencies -> looks up in `c->pass_cache` (`mu_swiss_map`).
   - `fb_get(Ctx *c, Pass pass, const ImgView *attachments, uint32_t count, uint32_t w, uint32_t h, uint32_t layers)` caches `VkFramebuffer` in `c->fb_cache` (`mu_swiss_map`). Invalidated automatically on `swapchain_resize` / suspend for swapchain-referencing framebuffers (tracked via generation tag).
5. **Subpass dependencies** are explicit and minimal (`COLOR_ATTACHMENT_OUTPUT` / `EARLY_FRAGMENT_TESTS`, `VK_DEPENDENCY_BY_REGION_BIT` for tile-local `subpassLoad` dependencies!).
6. **Dynamic state:** Only `viewport` and `scissor` are dynamic. `pass_begin` auto-sets viewport/scissor to `fb` extent (positive Y or configurable flip helper; pre-rotation baked cleanly into projection matrix via `pre_rotate_mat4`).

### Typical 2-Subpass Indie Game Pass
- Subpass 0: draws scene into transient HDR/color (`LAZILY_ALLOCATED`, `DONT_CARE` store) + transient depth (`DONT_CARE` store).
- `VK_DEPENDENCY_BY_REGION_BIT` self-tile dependency.
- Subpass 1: reads Subpass 0 color via `subpassInput` (`subpassLoad`), applies tonemap / hit-flash, then draws UI straight into the swapchain attachment (`STORE_OP_STORE`).
- **Result:** 0 DRAM writes for scene depth, 0 DRAM writes/reads for scene color!

---

## 7. Hardware Vertex Input + Optional SSBO Pulling

- **Default (3D meshes, terrain, skinned characters):** Classic `VkVertexInputBindingDescription` + `VkVertexInputAttributeDescription` with indexed draws (`draw_indexed`). TBDR GPUs execute a separate position-only binning pass; compact interleaved or split position streams keep vertex fetch fast and cache-friendly.
- **Predefined compact `VertexLayout` presets** (plus custom `VertexAttr[]`):
  - `VERTEX_LAYOUT_NONE` — for fullscreen triangles (`gl_VertexIndex`) and SSBO-pulled 2D/UI/sprites.
  - `VERTEX_LAYOUT_POS3_UV2_COL4` — quick 3D/unlit/particle meshes.
  - `VERTEX_LAYOUT_POS3_NORM3_UV2` — standard lit 3D meshes.
  - `VERTEX_LAYOUT_POS3_NORM3_TAN4_UV2` — normal-mapped 3D meshes.
  - `VERTEX_LAYOUT_POS2_UV2_COL4` — packed 2D sprites / UI quads (`mu_vk_mobile_2d.h`).
- **Dynamic streaming:** `vbo_ring_alloc(&ctx, bytes, align, &out_buf, &out_offset)` writes straight into the current frame's persistent mapped `rings.vertex` buffer.

---

## 8. Memory, Rings, Staging & Deferred Destruction

### Per-Frame State (`FrameSlot`, `MU_VKM_FRAMES_IN_FLIGHT` = 2)
```c
typedef struct RingSlice {
    VkBuffer      buf;
    VmaAllocation alloc;
    uint8_t      *mapped;      /* persistently mapped */
    uint64_t      cap;
    uint64_t      head;        /* linear bump cursor; reset on fence wait */
} RingSlice;

typedef struct FrameSlot {
    VkFence          fence;             /* signaled when GPU finishes this slot */
    VkSemaphore      img_available;     /* swapchain acquire */
    VkCommandPool    cmd_pool;
    VkCommandBuffer  cmd_main;
    VkCommandBuffer  cmd_upload;        /* optional prologue upload CB */
    VkDescriptorPool desc_pool;         /* transient Option D pool (reset on wait) */
    RingSlice        ubo;               /* 128 KB default */
    RingSlice        vertex;            /* 4 MB default */
    RingSlice        staging;           /* 8 MB default */
    uint64_t         seq;               /* monotonic frame_seq submitted on this slot */
    bool             has_uploads;
} FrameSlot;
```

### Frame Lifecycle & Fence-Gated Retirement
1. **`frame_begin(Ctx *c)`**
   - Selects `fi = c->frame_index % MU_VKM_FRAMES_IN_FLIGHT`.
   - Waits on `slot->fence` (if already submitted) and resets it.
   - Advances `c->completed_seq = max(c->completed_seq, slot->seq)`.
   - **Reclaims:**
     - `vkResetCommandPool(dev, slot->cmd_pool, 0)`
     - `vkResetDescriptorPool(dev, slot->desc_pool, 0)` *(O(1) transient `Set` reset)*
     - Resets `slot->ubo.head = slot->vertex.head = slot->staging.head = 0`
     - Resets `c->frame_alloc` lane `fi` (`mu_frame_allocator`)
     - Drains `c->delete_queue` (`mu_deferred_free`) for all entries with `retire_value <= c->completed_seq` (destroys `VkImage`, `VkBuffer`, `VkImageView`, VMA allocs, and releases handle slots back to `mu_handle_pool`).
   - If swapchain is active, calls `vkAcquireNextImageKHR` (returns `GPU_SUBOPTIMAL`/`GPU_OUT_OF_DATE` cleanly without stalling or asserting).
   - Begins `slot->cmd_main` (`ONE_TIME_SUBMIT`).
2. **Staging uploads (`staging_alloc`, `buf_upload`, `img_upload`)**
   - Writes directly into `slot->staging` (zero-copy pointer).
   - Records `vkCmdCopyBuffer` / `vkCmdCopyBufferToImage` + layout barrier on `slot->cmd_upload` (lazy-begun only when `has_uploads == false`).
   - On `frame_end`, if `has_uploads`, submits `[cmd_upload, cmd_main]` together in a single `vkQueueSubmit` batch (zero extra semaphore, zero extra fence, uploads guaranteed visible before pass 0).
3. **`frame_end(Ctx *c)`**
   - Ends `cmd_main` (and `cmd_upload` if active).
   - Increments `c->next_seq`, stores `slot->seq = c->next_seq`.
   - Single `vkQueueSubmit` waiting on `img_available`, signaling `render_finished[swap_idx]` and `slot->fence`.
   - `vkQueuePresentKHR` (if swapchain active).
   - Advances `c->frame_index`.
4. **Destroy calls (`buf_destroy`, `img_destroy`, `img_view_destroy`, `pipe_destroy`, `set_free`)**
   - Never block or call `vkDeviceWaitIdle`.
   - Push `(c->next_seq + 1, tagged_record)` into `c->delete_queue` (`mu_deferred_free`).
   - Immediately invalidate caller's generational handle in `mu_handle_pool` so stale uses fail loudly in debug.

---

## 9. Pipelines & Persistent `VkPipelineCache`

- **Zero runtime hitches:** `pipe_create` compiles a single `Pipe` synchronously against a `(Pass, subpass)` compatibility key; `pipe_warm(Ctx *c, const PipeDesc *descs, uint32_t count)` warms an entire game's pipeline table at load time.
- **No implicit draw-time compilation.** `cmd_bind_pipe` is a single direct array lookup (`mu_handle_pool`) + `vkCmdBindPipeline` (tracks `last_pipe` to skip redundant binds).
- **Persistent cache:**
  - `pipeline_cache_load(Ctx *c, const char *path)` reads blob via `mu_files`, validates header + `mu_save_crc32c` checksum + `(vendorID, deviceID, pipelineCacheUUID)` before passing to `vkCreatePipelineCache`.
  - `pipeline_cache_save(Ctx *c, const char *path)` serializes `vkGetPipelineCacheData` with `mu_save_writer` + CRC32C (call on pause / `APP_CMD_SAVE_STATE` / shutdown).
  - Corrupt or driver-updated cache gracefully falls back to an empty cache (never crashes).

---

## 10. Public API Surface Sketch (`mu_vk_mobile.h`)

Opaque 64-bit typed handles (distinct structs wrapping `mu_handle_t` for compile-time type safety):
```c
typedef struct Buf      { mu_handle_t h; } Buf;
typedef struct Img      { mu_handle_t h; } Img;
typedef struct ImgView  { mu_handle_t h; } ImgView;
typedef struct Sampler  { mu_handle_t h; } Sampler;
typedef struct Pass     { mu_handle_t h; } Pass;
typedef struct Fb       { mu_handle_t h; } Fb;
typedef struct Pipe     { mu_handle_t h; } Pipe;
typedef struct Set      { mu_handle_t h; } Set;
typedef struct Shader   { VkShaderModule mod; } Shader; /* lightweight, destroyed after pipe_warm */
```

### Core Function Groups
```c
/* Context & capabilities */
GpuStatus init_ctx(Ctx *c, const CtxDesc *desc);
void      shutdown_ctx(Ctx *c);                         /* idempotent; drains delete queue */
GpuStatus pipeline_cache_load(Ctx *c, const char *path);
GpuStatus pipeline_cache_save(Ctx *c, const char *path);

/* Swapchain & Android suspend/resume */
GpuStatus swapchain_attach(Ctx *c, VkSurfaceKHR surface, uint32_t w, uint32_t h);
void      swapchain_detach(Ctx *c);                     /* suspend: keeps pipelines & CPU state */
GpuStatus swapchain_resize(Ctx *c, uint32_t w, uint32_t h);
void      pre_rotate_mat4(PreTransform rot, float out_m[16]); /* zero-blit Android rotation */

/* Resources (VMA-backed) */
Buf       buf_create(Ctx *c, const BufDesc *desc);
void      buf_destroy(Ctx *c, Buf b);                   /* deferred */
Img       img_create(Ctx *c, const ImgDesc *desc, ImgView *out_default_view);
ImgView   img_view_create(Ctx *c, Img img, const ImgViewDesc *desc);
void      img_destroy(Ctx *c, Img img);                 /* deferred */
void      img_view_destroy(Ctx *c, ImgView v);          /* deferred */
Sampler   sampler_get(Ctx *c, const SamplerDesc *desc); /* cached via mu_swiss_map */

/* Per-frame linear rings & staging (zero-copy) */
void     *ubo_ring_alloc(Ctx *c, uint32_t size, uint32_t *out_offset);
uint32_t  ubo_ring_write(Ctx *c, const void *data, uint32_t size);
void     *vbo_ring_alloc(Ctx *c, uint32_t size, uint32_t align, VkBuffer *out_buf, uint32_t *out_off);
bool      staging_alloc(Ctx *c, uint64_t size, uint32_t align, StagingSlice *out);
void      buf_upload(Ctx *c, Buf dst, uint64_t dst_off, const void *data, uint64_t size);
void      img_upload_2d(Ctx *c, Img dst, uint32_t w, uint32_t h, uint32_t mip, const void *pixels, uint64_t bytes);

/* Descriptors (Option A + D) */
Set       desc_alloc_persist(Ctx *c, DescSetSlot slot); /* DESC_SET_FRAME | DESC_SET_MATERIAL */
void      desc_free_persist(Ctx *c, Set s);             /* deferred */
Set       desc_alloc_frame(Ctx *c, DescSetSlot slot);   /* transient; auto-reset on fence */
void      desc_write_ubo(Ctx *c, Set s, uint32_t binding, Buf b, uint64_t off, uint64_t range);
void      desc_write_img(Ctx *c, Set s, uint32_t binding, ImgView v, Sampler samp);
void      desc_write_input(Ctx *c, Set s, uint32_t binding, ImgView v);

/* RenderPass, Framebuffer & Pipelines (hash-cached / precompiled) */
Pass      pass_get(Ctx *c, const PassDesc *desc);
Fb        fb_get(Ctx *c, Pass pass, const ImgView *atts, uint32_t count, uint32_t w, uint32_t h, uint32_t layers);
Shader    shader_create(Ctx *c, const void *spv, size_t bytes);
void      shader_destroy(Ctx *c, Shader sh);
Pipe      pipe_create(Ctx *c, const PipeDesc *desc);
uint32_t  pipe_warm(Ctx *c, const PipeDesc *descs, uint32_t count);
void      pipe_destroy(Ctx *c, Pipe p);

/* Frame loop */
GpuStatus frame_begin(Ctx *c);
GpuStatus frame_end(Ctx *c);
```

### Hot-Path `static inline` Recording Helpers (via `CmdFnTable`)
Zero indirect-symbol link cost, zero branches in release builds (debug asserts check active pass/pipe invariants):
- `pass_begin(Cmd *cmd, Pass p, Fb fb, const ClearValue *clears, uint32_t clear_count)`
- `pass_next_subpass(Cmd *cmd)`
- `pass_end(Cmd *cmd)`
- `cmd_set_viewport(Cmd *cmd, float x, float y, float w, float h, float min_d, float max_d)`
- `cmd_set_scissor(Cmd *cmd, int32_t x, int32_t y, uint32_t w, uint32_t h)`
- `cmd_bind_pipe(Cmd *cmd, Pipe p)` *(skips redundant binds via `cmd->last_pipe`)*
- `cmd_bind_set(Cmd *cmd, uint32_t set_idx, Set s)`
- `cmd_bind_set_dyn(Cmd *cmd, uint32_t set_idx, Set s, const uint32_t *dyn_offs, uint32_t count)`
- `cmd_push(Cmd *cmd, const void *data, uint32_t bytes)`
- `cmd_bind_vb(Cmd *cmd, uint32_t binding, Buf b, uint64_t off)` / `cmd_bind_vb_raw(Cmd *cmd, uint32_t binding, VkBuffer b, uint64_t off)`
- `cmd_bind_ib(Cmd *cmd, Buf b, uint64_t off, IndexType type)`
- `draw_n(Cmd *cmd, uint32_t vert_count)`
- `draw_indexed(Cmd *cmd, uint32_t idx_count, uint32_t inst_count, uint32_t first_idx, int32_t vert_off, uint32_t first_inst)`
- `cmd_barrier_img(Cmd *cmd, Img img, ImgLayout old_l, ImgLayout new_l, StageMask src, StageMask dst, AccessMask src_a, AccessMask dst_a)`

---

## 11. Platform Seam (`mu_platform_mobile.h`)

Mirrors `mu_vk/mu_platform.h` with mobile lifecycle callbacks:
- `init_platform(Platform *p, const PlatformDesc *desc)`
- `shutdown_platform(Platform *p)`
- `poll_platform(Platform *p)` — pumps Android/headless events, updates `p->input` (`MuInputState`), sets flags: `resized`, `suspended`, `resumed`, `should_close`, `save_state`.
- `init_ctx_platform(Ctx *c, Platform *p, const CtxDesc *desc)` — wires required extensions (`VK_KHR_surface`, `VK_KHR_android_surface` on Android), calls `swapchain_attach` / `swapchain_detach` automatically on `INIT_WINDOW` / `TERM_WINDOW`.
- `platform_asset_read(const Platform *p, const char *path, void **out_data, size_t *out_bytes)` — reads SPIR-V / textures from Android `AAssetManager` (or POSIX file on headless Linux).
- `platform_files_dir(const Platform *p)` — writable dir for `VkPipelineCache` persistence.

Backends share the exact same `mu_platform_mobile.h` API:
1. `mu_platform_android_game.c` — GameActivity prefab glue (**recommended for new apps**; Fragments, real IME, permissions).
2. `mu_platform_android_native.c` — legacy `NativeActivity` glue.
3. `mu_platform_headless.c` — Linux Vulkan / lavapipe offscreen target for fast host testing & CI.

### Android Surface Pre-Rotation
- `swapchain` creates with `surface_caps.currentTransform` (no driver compositor blit penalty).
- `ctx.swapchain_transform` exposes `PRE_TRANSFORM_0 | 90 | 180 | 270`.
- `pre_rotate_mat4(ctx.swapchain_transform, mat)` multiplies the projection matrix (and `pass_begin` swaps viewport width/height when `90`/`270`).

---

## 12. Optional Helper Header (`mu_vk_mobile_2d.h`)

Kept strictly outside `mu_vk_mobile.h` so core stays pure low-level GPU:
- Packed `SpriteVertex { float x, y, u, v; uint32_t rgba; }` (20 B).
- Zero-alloc quad batcher writing directly into `vbo_ring_alloc` + static shared 16-bit index buffer (`0,1,2, 2,3,0` up to `max_quads`).
- Sorts/flushes automatically on `ImgView`/`Sampler`/`Pipe` change (or optional front-to-back/layer sort via `mu_sort.h`).
- Tiny immediate debug-line/rect primitives (`dbg2d_line`, `dbg2d_rect`, `dbg2d_circle`) for fast indie-game prototyping.

---

## 13. Verification Strategy & Milestones

### Host-First Testing (No Device Required)
- Compile with `-Wall -Wextra -Werror` on Linux host (`mu_vk_mobile_impl.cpp` + `mu_platform_headless.c`).
- Run headless tests on **lavapipe** (explicitly labeled **host/lavapipe-only**, never claimed as Android perf or TBDR correctness):
  1. Init/shutdown + leak check (zero validation errors).
  2. Hash-cache hit/miss test (`pass_get`, `fb_get`, `sampler_get`).
  3. 2-subpass TBDR `subpassInput` offscreen triangle -> tonemap -> readback pixel verify.
  4. Deferred destroy stress test (create/destroy 1000+ buffers/images across frames; verify zero validation errors & zero leaked slots).
  5. Transient `Option D` descriptor pool reset test (allocate/write 100 sets per frame across 10 frames).
  6. `VkPipelineCache` round-trip save/load + corrupt-CRC fallback test.
  7. Simulated `swapchain_detach` -> `swapchain_attach` suspend/resume keeping pipelines alive.

### On-Device Verification (Android, `minSdk 30`)
- Validate with `VK_LAYER_KHRONOS_validation` on at least one Mali and one Adreno GPU (specifically verifying `LAZILY_ALLOCATED` fallback, `pre_rotate_mat4` at 90°/270°, suspend/resume, and `subpassLoad` tiling).

### Implementation Order
1. `shaders/mu_vk_mobile_common.glsl` + `mu_vk_mobile.h` (types, handles, `Ctx`, `CmdFnTable`, inline helpers).
2. `mu_vk_mobile_impl.cpp` (device/volk/VMA, rings, deferred destroy, descriptor sets A+D, pass/fb/pipe caches, pipeline cache persistence).
3. `mu_platform_mobile.h` + `mu_platform_headless.c` + host lavapipe test suite.
4. `mu_vk_mobile_2d.h` (quad/sprite/debug-draw batcher) + sample 2-subpass demo.
5. `mu_platform_android_game.c` + `mu_platform_android_native.c` + Android build script.
