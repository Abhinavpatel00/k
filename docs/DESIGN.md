# mu_vk — Design of a Thin Vulkan 1.3 Bindless PC Layer (Pass 7)

Status: **design locked (pass 7, 2026-12-24)**.
- Public API (authoritative): [mu_vk/mu_vk.h](mu_vk/mu_vk.h)
- Detailed header spec & pass-7 revision log: [mu_vk/HEADER_DESIGN.md](mu_vk/HEADER_DESIGN.md)
- Streaming slots & image view deep dive: [mu_vk/docs/image-view-streaming-design.html](mu_vk/docs/image-view-streaming-design.html)
- Earlier notes: [mu_vk/docs/deferred-destroy-options.html](mu_vk/docs/deferred-destroy-options.html),
  [mu_vk/docs/bindless-vs-bindful.html](mu_vk/docs/bindless-vs-bindful.html),
  [mu_vk/docs/skill-audit.html](mu_vk/docs/skill-audit.html)

No implementation (`mu_vk_impl.cpp`) yet.

---

## 0. Goal & Scope

A thin, zero-hidden-cost Vulkan 1.3 bindless layer over `mu` for **modern PC GPUs
(RDNA2+ / RTX 20+ / Arc)** that eliminates Vulkan setup boilerplate and resource
lifetime footguns while keeping recording cost at raw-Vulkan levels.

**Primary workloads:**
- GPU-driven geometry (compute cull + `vkCmdDrawIndexedIndirectCount` + pulled vertices/meshlets)
- Compute-heavy passes (Hi-Z, TAA/upscaling, bloom, mipgen, tiled/clustered lighting)
- Hitch-free asset streaming (zero-copy staging ring + prologue upload CB + spec-legal slot swaps)
- Fast iteration / live shader reload (`pipeline_reload` + binary `VkPipelineCache`)
- Embedded 2D / UI (`mu_draw2d`, ImGui-style dynamic batches via the same BDA pulled-vertex path)

**Non-goals in v1:**
- Render graph / automatic barrier solver (explicit `cmd_barrier` arrays + hybrid layout mirror)
- Multi-threaded command recording (single-threaded recording; all state lives on `cmd`)
- Active async compute / dedicated DMA transfer queue submissions (single graphics+compute queue in v1; timeline/barrier API shaped for later expansion)
- Hardware `VK_EXT_mesh_shader` (pure Vulkan 1.3 core pulled-vertex/compute meshlets)
- Automated SPIR-V `bindings.h` code generator (hand-written shared C/Slang constants for now)
- Sparse virtual texturing (`VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT`)

---

## 1. Locked Architecture Summary (Rounds 1–3)

| Area | Decision |
|---|---|
| Abstraction | Bindless-first thin layer: explicit barriers/passes, BDA + 1 heap, zero hidden allocs/caches |
| Hardware floor | Modern PC Vulkan 1.3 (RDNA2+ / RTX 20+ / Arc); EDS2 is core 1.3 (legacy EXT dropped) |
| `ctx` shape | Fully transparent stack-allocated `ctx` (no indirection, 64 B aligned hot/frame/swapchain blocks) |
| Naming | Only `Status` → `GpuStatus` (avoids X11 `Xlib.h` `#define Status int`); no global prefixing |
| Threading & queues | Single-threaded recording; single graphics+compute queue in v1 |
| Errors | `ctx_init` returns `GpuStatus`; hot path is zero-branch in release (contracts asserted in debug) |
| Hot calls | `static inline` in `mu_vk.h` via `cmd_fn_table` populated from volk (no `-lvulkan`) |
| Descriptors | 1 global `UPDATE_AFTER_BIND \| UPDATE_UNUSED_WHILE_PENDING \| PARTIALLY_BOUND` set; 65536 SRV / 16384 UAV / 64 samplers; 1024-write chunked flush |
| Streaming + views | **Combo 1**: write-once slots until retired (new slot + material patch via prologue CB) + explicit `image_view` (zero hidden view cache); `image_create` accepts nullable `out_default_view` |
| Render passes | `target` removed; `pass_desc` takes `image_view` for color/depth/resolve; `pass_begin` auto-sets full-area viewport (negative-Y flip) + scissor |
| Geometry & uniforms | Pulled vertices via BDA/SSBO only (incl. 2D/UI); frame UBO once per pass (`binding 3`); 128 B push-constant root with `offset_bytes` |
| Indirect / compute | `cmd_draw_indirect`, `cmd_draw_indexed_indirect`, `cmd_draw_indexed_indirect_count`, `cmd_dispatch_indirect`, `compute_pipeline_create` |
| Live reload & cache | `pipeline_reload(ctx*, pipeline, program)` swaps `VkPipeline` in-place (old retires on timeline); binary `VkPipelineCache` import/export |
| Memory & rings | `MemoryUsage` enum (`DEVICE_LOCAL` / `HOST_UPLOAD` / `HOST_READBACK`); continuous wrapping rings (`*_head`/`*_tail`, ReBAR fallback) |
| Uploads & abort | 2 CBs per frame (`prologue_cmdbuf` always submits + `cmdbuf` reset on `frame_abort`); deferred `image_upload`/`buffer_upload` + same-frame `cmd_upload_image` + zero-copy `staging_alloc`/`*_staged` |
| Layouts & barriers | Hybrid layout tracking (1 enum when `mips==1 && layers==1`, flat array when `>1`); global `memory_barrier` + subresource/byte ranges + fine sync2 `Stage`/`Access` flags |
| Dynamic state | Single `cmd_set_state` with bit-packed `uint64_t blend_packed[8]`, `FrontFace`, stencil ops, dynamic depth bias, opt-in EDS3 with static fallback |
| Formats & queries | BC1–BC7 + HDR/packed/D32_S8 formats; `query_pool` GPU timestamps; copy/blit/fill/clear helpers |
| Loader & deps | Vendored Vulkan-Headers + volk (`VK_NO_PROTOTYPES` under `MU_VK_IMPLEMENTATION`) + VMA (C++ impl TU only) |
| Clip space & depth | Reverse-Z (`COMPARE_GREATER = 0`, clear `0.0`); negative `VkViewport.height` Y flip |

---

## 2. Why Combo 1 (Streaming + Explicit Views)

Full analysis and diagrams live in
[mu_vk/docs/image-view-streaming-design.html](mu_vk/docs/image-view-streaming-design.html).

1. **`UPDATE_UNUSED_WHILE_PENDING` does not allow overwriting a slot dynamically
   read by an in-flight frame** (`VUID-vkUpdateDescriptorSets-None-03047`).
   With 1 global descriptor set, treating slots as **write-once until retired**
   (allocate new image+view → fresh unused slot → patch 4 B material index in
   prologue CB → retire old image+view+slot on timeline) is 100% spec-legal.
2. **Explicit `image_view` eliminates every hidden view cache** in `pass_begin`
   and unifies SRV, UAV, RTV, DSV, depth-only sampling of `D24_S8`/`D32_S8`,
   `SRGB`/`UNORM` aliasing (`IMAGE_CREATE_MUTABLE_FORMAT`), cubemap/array
   slices, and per-mip compute UAVs (Hi-Z, bloom, AMD SPD). `image_create`'s
   nullable `out_default_view` keeps the common texture path to 1 call.

---

## 3. Frame Flow

```
frame_begin(c, &cmd)       grow delete queue/retire pool if peak rose;
                           check device_lost; wait slot's previous timeline;
                           reserve timeline_value = ++counter;
                           record pending uploads into prologue_cmdbuf;
                           chunk-flush dirty bindless slots (<= 1024/call);
                           reset main cmdbuf + seed draw_state on cmd

[ app records on cmd ]     swapchain_acquire(c, &img, &view) if presenting;
                           cmd_barrier (memory/image subresource/buffer range);
                           pass_begin (auto viewport w/ -Y flip + scissor);
                           cmd_bind_frame_uniform (once per pass);
                           cmd_bind_pipeline / cmd_set_state / cmd_push_constants;
                           cmd_draw* / cmd_dispatch* (static inline via cmd->fn);
                           pass_end

frame_submit(c)            submit [prologue_cmdbuf, cmdbuf] via vkQueueSubmit2
                           (wait acquire sem if any; signal render_finished + timeline)
present(c)                 swapchain present (OUT_OF_DATE / SUBOPTIMAL -> GpuStatus)
frame_end(c)               read completed timeline; reap mu_deferred_free;
                           advance/release ring tails for completed frame

frame_abort(c)             guard device_lost; reset main cmdbuf ONLY;
                           submit prologue_cmdbuf (uploads stay valid) + layout
                           discard for swapchain if acquired; signal timeline; reap
```

---

## 4. Verification Gates (Planned for Implementation)

- **Header compile gate**: `mu_vk.h` compiles cleanly (`-Wall -Wextra -Werror`)
  under GCC C99, C99 `-O3 -DNDEBUG`, C11, C++14, C++14 `-O3 -DNDEBUG`,
  `<X11/Xlib.h>` + `mu_vk.h`, and `MU_VK_IMPLEMENTATION` C++14.
  *(Currently passing; Clang flags 2 pre-existing `-Wsometimes-uninitialized`
  errors in `external/mu_lib` only.)*
- **Headless tests (M1–M7)**: `t_boot`, `t_feature_gate`, `t_offscreen`,
  `t_barrier_hazard`, `t_upload` (deferred + same-frame + zero-copy staged),
  `t_bindless_flush` (1 set, chunked batches, write-once streaming swap),
  `t_leak` (10k churn, `bound_count` assertions), `t_delete_queue`,
  `t_frame_abort` (prologue CB preserves uploads), `t_swapchain_policy`,
  `t_record_cost` (inline record cost, state changes, frame allocs = 0).
- **Real-GPU validation**: RX 9070 XT pass timings via `query_pool`,
  validation-layer clean across all tests.

---

## 5. Milestones

| Milestone | Deliverable |
|---|---|
| M0 | Pass 7 API header (`mu_vk.h`) + docs + deep-dive HTML accepted |
| M1 | Vendored deps (Vulkan-Headers, volk, VMA), `mu_vk_impl.cpp`, keyed `mu_deferred_free`, `t_boot`, feature/limit gate |
| M2 | Buffers/BDA, continuous wrapping rings, images/explicit `image_view`, hybrid layout mirror, barriers, transfers, `t_offscreen`, `t_barrier_hazard` |
| M3 | Swapchain lifecycle (`create`/`resize`/`acquire`, `maintenance1` + `surface_maintenance1`), `t_swapchain_policy`, GLFW `demo_triangle` |
| M4 | 1 global `UPDATE_AFTER_BIND` set + chunked flush, pulled-vertex draw/MDI count, prologue CB + zero-copy `staging_alloc`, `t_upload`, `t_bindless_flush` |
| M5 | `pipeline_reload`, binary `VkPipelineCache`, `query_pool` timestamps, compute Hi-Z/mipgen test |
| M6 | `t_leak`, `t_delete_queue`, `t_frame_abort`, `t_record_cost` benchmarks & validation-layer sweep |
