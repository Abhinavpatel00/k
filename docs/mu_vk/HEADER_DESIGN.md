# mu_vk — Header Design (pass 7)

Status: **design locked (pass 7, 2026-12-24)**. Authoritative public header:
[mu_vk.h](mu_vk.h) (declarations + `static inline` hot recording helpers).
Deep-dive rationale for streaming slots & explicit views:
[docs/image-view-streaming-design.html](docs/image-view-streaming-design.html).
Companion: [../DESIGN.md](../DESIGN.md).

---

## 1. Library shape

- **Single header**: `mu_vk/mu_vk.h`.
  - Normal include exposes declarations + `static inline` hot recording calls
    (`buffer_address`, `image_view_srv`, `image_view_uav`, `cmd_bind_pipeline`,
    `cmd_bind_index_buffer`, `cmd_push_constants`, `cmd_set_viewport`,
    `cmd_set_scissor`, `cmd_draw`, `cmd_draw_indexed`, `cmd_draw_indirect`,
    `cmd_draw_indexed_indirect`, `cmd_draw_indexed_indirect_count`,
    `cmd_dispatch`, `cmd_dispatch_indirect`), backed by `cmd_fn_table` populated
    from volk during `ctx_init` (no `-lvulkan` link dependency).
  - Under `MU_VK_IMPLEMENTATION`, `VK_NO_PROTOTYPES` is defined before
    `<vulkan/vulkan_core.h>`. Implementation compiles as C++ (`mu_vk_impl.cpp`,
    VMA + volk private inside impl block) and exports cold/boundary calls as
    `extern "C"`.
  - Verified standalone under `gcc -std=c99`, `gcc -std=c99 -O3 -DNDEBUG`,
    `gcc -std=c11`, `g++ -std=c++14`, `g++ -std=c++14 -O3 -DNDEBUG`,
    `<X11/Xlib.h>` + `mu_vk.h`, and `MU_VK_IMPLEMENTATION` C++14.
- **Naming**: `Status` renamed to **`GpuStatus`** (avoids X11/Xlib.h
  `#define Status int` macro clash); no global prefixing elsewhere.
  Layer-owned enums use PascalCase types and UPPER_SNAKE members; zero-default
  enums convert once at create/pass/state setup.

---

## 2. Compile-time defaults (`#ifndef` overridable)

| Macro | Default | Notes |
|---|---|---|
| `MU_VK_MAX_COLOR_ATTACHMENTS` | `8u` | MRT cap |
| `MU_VK_PUSH_BYTES` | `128u` | Spec-guaranteed minimum; overflow goes to frame BDA ring |
| `MU_VK_FRAMES_IN_FLIGHT` | `3u` | Per-frame slot lanes |
| `MU_VK_MAX_SWAPCHAIN_IMAGES` | `8u` | Static cap per swapchain |
| `MU_VK_DELETE_QUEUE_CAPACITY` | `1024u` | Overridable in `ctx_desc` |
| `MU_VK_MAX_RETIRE_RECORDS` | `1024u` | Overridable in `ctx_desc` |
| `MU_VK_MAX_IMAGE_SLOTS` | `65536u` | SRV heap (`binding 0`) |
| `MU_VK_MAX_STORAGE_IMAGE_SLOTS` | `16384u` | UAV heap (`binding 1`) |
| `MU_VK_MAX_SAMPLERS` | `64u` | Sampler heap (`binding 2`) |
| `MU_VK_BINDLESS_FLUSH_BATCH` | `1024u` | Fixed-size chunked `vkUpdateDescriptorSets` scratch |
| `MU_VK_MAX_PENDING_UPLOADS` | `1024u` | Deferred prologue upload queue |
| `MU_VK_RING_UNIFORM_DEFAULT_BYTES` | `256 KiB` | Continuous wrapping ring |
| `MU_VK_RING_VERTEX_DEFAULT_BYTES` | `12 MiB` | Continuous wrapping ring |
| `MU_VK_RING_STAGING_DEFAULT_BYTES` | `24 MiB` | Continuous wrapping ring |

Root descriptor bindings (single global set `0`):
`MU_VK_BINDING_SAMPLED_IMAGE = 0`, `MU_VK_BINDING_STORAGE_IMAGE = 1`,
`MU_VK_BINDING_SAMPLER = 2`, `MU_VK_BINDING_FRAME_UBO = 3`.

---

## 3. Target platform & feature baseline

Target floor: **modern PC Vulkan 1.3** (RDNA2+ / RTX 20+ / Arc).

- **Required defaults** (`MU_VK_FEATURES_REQUIRED_DEFAULT`):
  - `SYNCHRONIZATION2` (`v13.synchronization2`)
  - `DYNAMIC_RENDERING` (`v13.dynamicRendering`)
  - `TIMELINE_SEMAPHORE` (`v12.timelineSemaphore`)
  - `BUFFER_DEVICE_ADDRESS` (`v12.bufferDeviceAddress`)
  - `DESCRIPTOR_INDEXING` (`v12.descriptorIndexing`, `runtimeDescriptorArray`,
    `shaderSampledImageArrayNonUniformIndexing`,
    `shaderStorageImageArrayNonUniformIndexing`,
    `descriptorBindingSampledImageUpdateAfterBind`,
    `descriptorBindingStorageImageUpdateAfterBind`,
    `descriptorBindingUpdateUnusedWhilePending`,
    `descriptorBindingPartiallyBound`)
  - `SCALAR_BLOCK_LAYOUT` (`v12.scalarBlockLayout`)
  - `SHADER_INT64` (`core.features.shaderInt64`)
  - `MULTI_DRAW_INDIRECT` (`core.features.multiDrawIndirect`)
  - `DRAW_INDIRECT_FIRST_INSTANCE` (`core.features.drawIndirectFirstInstance`)
  - `SHADER_DRAW_PARAMETERS` (`v11.shaderDrawParameters`)
  - `SAMPLER_ANISOTROPY` (`core.features.samplerAnisotropy`)
- **Removed**: legacy `VK_EXT_extended_dynamic_state2` check (core in 1.3).
- **Opt-in**: `16BIT_STORAGE`, `FULL_DRAW_INDEX32`, `MAINTENANCE4`,
  `MAINTENANCE5`, `MU_VK_EXT_PIPELINE_CREATION_FEEDBACK`,
  `MU_VK_EXT_SWAPCHAIN`, `MU_VK_EXT_SWAPCHAIN_MAINTENANCE1` (paired with
  instance extension `VK_EXT_surface_maintenance1`),
  `MU_VK_EXT_EXTENDED_DYNAMIC_STATE3` (non-fatal fallback to static PSO state).
- **`ctx_init`** returns **`GpuStatus`** (never `MU_PANIC`s on missing feature
  or driver failure). Accepts optional binary `VkPipelineCache` blob via
  `ctx_desc.pipeline_cache_data` / `pipeline_cache_size_bytes` (export via
  `pipeline_cache_export`). No app-side PSO hash cache.

---

## 4. Handles & Combo 1 image/view/streaming model

All handles are 8 B typed `mu_handle_t` wrappers: `buffer`, `image`,
`image_view`, `pipeline`, `program`, `sampler`, `query_pool`.
(`target` has been removed.)

- **`image`** owns `VkImage`, VMA allocation, `bound_count` (live `image_view`
  count; debug-asserted `== 0` in `image_destroy`), and **hybrid layout
  tracking** (`current_layout` when `mips == 1 && layers == 1`, flat
  `subresource_layouts[mips * layers]` when `> 1`). Does **not** own a
  `VkImageView` or descriptor slot.
- **`image_view`** owns `VkImageView` plus its bindless `srv_slot`
  (`IMAGE_USAGE_SAMPLED`) and/or `uav_slot` (`IMAGE_USAGE_STORAGE`).
  Destroying an `image_view` retires `VkImageView` and its slots together on
  the timeline clock and decrements the owning image's `bound_count`.
- **Zero hidden view cache**: `pass_desc` accepts `image_view` exclusively for
  color, depth, and MSAA resolve attachments. `image_create` accepts an
  optional nullable `image_view *out_default_view` so normal textures remain
  one call.
- **Swapchain** is separate from offscreen images:
  `swapchain_create`, `swapchain_resize(w, h)` (`0, 0` suspends and returns
  `STATUS_NOT_READY`), `swapchain_acquire(c, &img, &view)` returning non-owned
  handles.
- **1 global descriptor set** (`UPDATE_AFTER_BIND | UPDATE_UNUSED_WHILE_PENDING
  | PARTIALLY_BOUND`) with **write-once slots until retired**:
  - `binding 0`: aliased `SAMPLED_IMAGE` (2D / 2DArray / Cube / 3D / shadow)
  - `binding 1`: aliased `STORAGE_IMAGE` (RW2D / RW2DArray / RW3D)
  - `binding 2`: `SAMPLER` (explicit `sampler_bind` / `sampler_unbind`)
  - `binding 3`: frame UBO (`cmd_bind_frame_uniform`, bound once per pass)
  - Streaming upgrades allocate a **new image + view (fresh unused slot)**,
    patch the GPU material index via the prologue CB, and destroy the old
    image+view on the timeline clock — 100% compliant with
    `VUID-vkUpdateDescriptorSets-None-03047` without 3 descriptor sets.
  - `bindless_flush` emits chunked `vkUpdateDescriptorSets` calls capped at
    `MU_VK_BINDLESS_FLUSH_BATCH` (1024 writes per batch).
- **Formats**: includes `R8`/`R8G8`/`R16F`/`R32{U,S,F}`/`R32G32B32F`/
  `R10G10B10A2`/`B10G11R11`/`D32_SFLOAT_S8_UINT` and `BC1`–`BC7` (`row_pitch_bytes`
  converts to block-aligned texels for `VkBufferImageCopy.bufferRowLength`).
- **Image create flags**: `IMAGE_CREATE_MUTABLE_FORMAT` (required for
  `SRGB`/`UNORM` alias views since sRGB cannot be `STORAGE_IMAGE`),
  `IMAGE_CREATE_CUBE_COMPATIBLE`, `IMAGE_CREATE_2D_ARRAY_COMPATIBLE`.

---

## 5. Buffers, rings & zero-copy staging

- **`MemoryUsage` enum** replaces `bool host_visible`:
  - `MEM_DEVICE_LOCAL` (pure VRAM)
  - `MEM_HOST_UPLOAD` (sequential-write WC / ReBAR)
  - `MEM_HOST_READBACK` (host-cached random read)
- **BDA default-on**: `BUFFER_USAGE_SHADER_DEVICE_ADDRESS` + inline
  `buffer_address(const ctx *c, buffer b)`.
- **Continuous wrapping rings** (`ring_state` tracks monotonic
  `*_head`/`*_tail` byte offsets; no hard 1/3 split). `uniform`/`vertex` rings
  allocate via VMA `HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
  ALLOW_TRANSFER_INSTEAD_BIT` (ReBAR with safe fallback).
- **Uploads**:
  - `image_upload` / `buffer_upload`: copy into staging ring now, always defer
    GPU transfer to the **next frame's prologue CB**; optional
    `out_ready_timeline`.
  - `cmd_upload_image`: same-frame upload into the active CB (asserts
    `!pass_active`).
  - Zero-copy streaming path: `staging_alloc(c, size, align, &staged)` returns
    a direct write pointer (`staging_slice.ptr`), committed via
    `image_upload_staged`, `cmd_upload_image_staged`, or `buffer_upload_staged`.

---

## 6. Geometry, pipelines & dynamic state

- **Pulled vertices via BDA/SSBO only** (including 2D/UI). `vertex_desc` and
  `VERTEX_BUILTIN_*` are removed; no hardware vertex streams or hardware mesh
  shaders in v1.
- **Per-draw data**: frame UBO bound once per pass (`cmd_bind_frame_uniform`);
  per-draw index/BDA pointer passed via `cmd_push_constants(c, offset, data,
  size)` (128 B root range, zero descriptor rebinds per draw).
- **Draws & compute**: `cmd_bind_index_buffer`, `cmd_draw`, `cmd_draw_indexed`,
  `cmd_draw_indirect`, `cmd_draw_indexed_indirect`,
  `cmd_draw_indexed_indirect_count`, `cmd_dispatch`, `cmd_dispatch_indirect`
  (all `static inline` via `cmd_fn_table`).
- **Pipelines**: `pipeline_create` (graphics, `debug_name`, `stencil` sets
  `stencilAttachmentFormat`), `compute_pipeline_create`,
  `pipeline_reload(c, p, new_prog)` (rebuilds `VkPipeline` in-place, retires
  old on timeline), `pipeline_matches_pass(const ctx *c, pipeline p, const
  pass_desc *pass)`.
- **Dynamic state**: single `cmd_set_state(cmd*, const draw_state*)` with
  bit-packed `blend_packed` (`uint64_t` per attachment, helpers `blend_preset`
  / `blend_custom`), `FrontFace` (`FRONT_CCW = 0`), `stencil_front`/`back`,
  dynamic `depth_constant_bias`/`depth_slope_bias`, and opt-in EDS3 with static
  fallback. `pass_begin` auto-sets full-area viewport (negative-Y flip) and
  scissor; override with inline `cmd_set_viewport` / `cmd_set_scissor`.

---

## 7. Frame flow, barriers, transfers & queries

- **Single graphics+compute queue** in v1 (timeline/barrier API ready for
  future async compute / DMA transfer queues).
- **Single-threaded recording**; all recording state lives on `cmd` (no
  duplicated state in `ctx_hot`).
- **Two CBs per frame slot**:
  - `prologue_cmdbuf`: pending uploads (always submits even on `frame_abort`).
  - `cmdbuf`: main pass recording (reset on `frame_abort`, guarded against
    `device_lost`).
- **Frame lifecycle**: `frame_begin(c, &cmd)` → record → `frame_submit` →
  `present` (swapchain only) → `frame_end`.
- **Barriers** (`barrier_desc`): global `memory_barrier[]`, `image_barrier[]`
  with subresource range (`base_mip`, `mip_count`, `base_layer`, `layer_count`),
  and `buffer_barrier[]` with byte range (`offset_bytes`, `size_bytes`). Finer
  sync2 `Stage`/`Access` flags cover `DRAW_INDIRECT`, `PRE_RASTERIZATION`,
  `COPY`/`BLIT`/`RESOLVE`/`CLEAR`, `HOST`, `INDIRECT_COMMAND_READ`,
  `SHADER_SAMPLED_READ`, `SHADER_STORAGE_READ`/`WRITE`, `HOST_READ`/`WRITE`.
- **Transfer helpers**: `cmd_copy_buffer`, `cmd_copy_image`, `cmd_blit_image`,
  `cmd_fill_buffer`, `cmd_clear_color_image`.
- **GPU timestamps**: `query_pool_create`/`destroy`, `cmd_reset_queries`,
  `cmd_write_timestamp`, `query_pool_read` (ticks scale via
  `ctx.device.properties.limits.timestampPeriod`).
- **Shader constants**: hand-written shared C/Slang headers for now (no
  automated `bindings.h` generator in v1).

---

## 8. Pass-7 revision log

| Change | Pass 5 | Pass 7 |
|---|---|---|
| Status enum | `Status` (clashed with X11) | `GpuStatus` |
| Render target model | `target` owning hidden images | Removed; explicit `image_view` everywhere, zero view cache |
| Bindless model | 3 sets, no `UPDATE_AFTER_BIND`, 4096/4096/16 | 1 global `UPDATE_AFTER_BIND` set, write-once slots, 65536/16384/64, 1024-write batched flush |
| Buffer binding | `buffer_bind` SSBO table + dynamic UBO rebind | BDA default-on + frame UBO once + 128 B push-constant root |
| Geometry | `vertex_desc` + `VERTEX_BUILTIN_*` + ring-only `slice` | Pulled vertices via BDA/SSBO only (incl. 2D/UI) + MDI count |
| Upload & abort | 1 CB, implicit pass-active branch, memcpy-only | Prologue CB + main CB, deferred `image_upload` / explicit `cmd_upload_image`, zero-copy `staging_alloc` + `*_staged` |
| Hot calls | Cross-TU `extern "C"` | `static inline` via `cmd_fn_table` (volk-compatible) |
| Live reload & cache | None | `pipeline_reload` + binary `VkPipelineCache` import/export |
| Memory & formats | `bool host_visible`, 12 formats | `MemoryUsage` enum, continuous wrapping rings, BC1–BC7 + HDR/packed/D32_S8 |
| Blend state | 32 B `blend_attachment` struct | Bit-packed `uint64_t blend_packed` |
| Shader reflection | `gen_bindings.cpp` / `bindings.h` | Hand-written shared C/Slang constants (deferred) |
