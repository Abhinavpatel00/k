<style>
  :root { --bg:#f6f7f9; --card:#fff; --ink:#1b1f24; --muted:#57606a; --line:#d0d7de; --accent:#0969da; --bad:#cf222e; --warn:#9a6700; --ok:#1a7f37; --code:#f0f3f6; }
  * { box-sizing: border-box; }
  body { margin:0; background:var(--bg); color:var(--ink); font:16px/1.6 -apple-system,BlinkMacSystemFont,"Segoe UI",Helvetica,Arial,sans-serif; }
  main, body > h1, body > h2, body > h3, body > p, body > ul, body > ol, body > table, body > pre, body > blockquote, body > hr { max-width: 1100px; margin-left:auto; margin-right:auto; padding-left:24px; padding-right:24px; }
  body > h1 { margin-top:32px; font-size:1.95rem; line-height:1.2; }
  body > h2 { margin-top:40px; padding-bottom:6px; border-bottom:2px solid var(--line); font-size:1.35rem; }
  body > h3 { margin-top:26px; font-size:1.08rem; }
  pre { background:var(--code); border:1px solid var(--line); border-radius:10px; padding:16px 18px; overflow-x:auto; font:13px/1.45 ui-monospace,SFMono-Regular,Menlo,Consolas,monospace; }
  code { background:var(--code); border-radius:4px; padding:1px 5px; font:0.9em ui-monospace,SFMono-Regular,Menlo,Consolas,monospace; }
  pre code { background:none; padding:0; }
  table { border-collapse:collapse; margin-top:10px; margin-bottom:18px; background:var(--card); display:table; width:calc(100% - 48px); }
  th, td { border:1px solid var(--line); padding:8px 10px; vertical-align:top; text-align:left; }
  th { background:#eef2f6; }
  blockquote { border-left:4px solid var(--accent); background:#fff; margin-top:14px; margin-bottom:14px; padding-top:8px; padding-bottom:8px; border-radius:0 8px 8px 0; color:var(--muted); }
</style>

# Vulkan Rendering Expert Skill — audit of `mu_vk` design

Status: design audit of the **pass-3** documents, updated 2026-12-23 with the
**pass-4 resolutions**. No implementation yet. Sources audited: `DESIGN.md`
(pass 3), `mu_vk/HEADER_DESIGN.md` (pass 3), and the local clone of
`oahc09/vulkan-rendering-expert-skill` at `/tmp/opencode/vulkan-rendering-expert-skill`
(skill protocol, `hard_rules.md`, `task_routing_rules.md`, architecture, resource,
synchronization, frame, swapchain and descriptor cards). The current authoritative
documents are now pass 4: `DESIGN.md` §15/§15b and `mu_vk/HEADER_DESIGN.md`
§9/§9.1/§9.2 record every accepted decision with rejected alternatives.

Tags used: `[CODE]` = pass-3 design text quoted at audit time; `[SPEC]` / `[REF]`
= Vulkan rules; `[GUIDE]` / `[ENGINE]` / `[TOOL]` = guidance or verification advice.

### Pass-4 resolution map (all audit findings accepted)

| Finding | Pass-4 resolution |
|---|---|
| F1 bindless all-set update race | Per-slot dirty bitsets + counts, flush only `sets[slot]` after that slot's timeline wait; one batched `vkUpdateDescriptorSets` per dirty slot from boot scratch; optional `bindless_flush` before first `pass_begin`; mid-recording changes otherwise visible next `frame_begin` for each slot; no `UPDATE_AFTER_BIND`; exact descriptor-indexing subfeatures/limits checked at boot. `HEADER_DESIGN.md` §3.3/§6.4, `bindless-vs-bindful.md`. |
| F2 surface/present queue ordering | `ctx_desc.create_surface` callback runs inside `ctx_init` after instance and before present queue/surface support/device selection; null = headless; no public surface handle. `HEADER_DESIGN.md` §5/§6.3. |
| F3 swapchain lifecycle/retirement | `oldSwapchain` replacement; acquire/present result mapping; optional `VK_EXT_swapchain_maintenance1` present fences else `vkDeviceWaitIdle` fallback (frame fence never proves present); zero/sentinel extent suspends target (`NOT_READY`) and positive reattach; extent/image-count/usage validation; shared-family concurrent sharing. `HEADER_DESIGN.md` §6.3, `DESIGN.md` §8. |
| F4 barrier producer/consumer | Compact `barrier_desc` arrays + layer-owned `Stage`/`Access`; layer mirrors per-image current layout for `oldLayout`; one `vkCmdPipelineBarrier2` per call; pass `StoreOp` and depth final layout. `HEADER_DESIGN.md` §6.2. |
| F5 timeline/deferred edge cases | `frame_abort` consumes acquired semaphore and signals reserved timeline value/presents; per-slot previous-value waits (no unsigned subtraction); checked wait/get/submit results; index tokens stable across record growth; strictly increasing non-decreasing keys; per-image/slot semaphore reuse rules. `HEADER_DESIGN.md` §5.2/§6.7, `deferred-destroy-options.md`. |
| F6 upload/transfer ownership | `image_upload` region descriptor; immediate copy into staging ring; current-frame or next-`frame_begin` record on graphics queue; pending-upload capacity; dedicated transfer queue reserved for future explicit transfers only. `HEADER_DESIGN.md` §6.1. |
| F7 ring wiring/state budget | Dynamic uniform buffer offset plus vertex/index ring binds in `cmd_draw`; ≤4 state-change calls per draw plus pipeline bind on change; uniform/vertex/staging alignment and wrap tests. `HEADER_DESIGN.md` §6.7, `DESIGN.md` §11. |
| F8 feature mapping | Exact layer-bit → Vulkan field/extension table, candidate filtering before selection, subfeature/descriptor-limit checks, named `MU_PANIC` on boot failure, optional maintenance1 fallback, stored feature chain. `HEADER_DESIGN.md` §3.3. |
| F9 API/layout consistency | Public `surface` type removed; expanded `Status` incl. `NOT_READY/TIMEOUT/SURFACE_LOST/DEVICE_LOST/BAD_PARAM/BAD_STATE`; device-lost ctx poison; idempotent shutdown; pass depth StoreOp/final layout; vertex format/stride validation; image upload mip/layer/region; static asserts and concrete nested ctx state. `HEADER_DESIGN.md` §5.1/§6.1/§6.2/§6.3/§6.7. |

Tests added beyond the original list: `t_bindless_flush`, `t_feature_gate`,
`t_barrier_hazard`, `t_upload`, `t_delete_queue`, `t_frame_abort`,
`t_swapchain_policy`, `t_offscreen`, `t_leak`, `t_record_cost`,
`t_shutdown_idempotent`, odd-tail/ring-overrun, and validation-layer headless
runs where available (not this sandbox).

---

## 1. Evidence Map and Architecture Map

`[CODE]` Current design chain:

```text
mu_vk/HEADER_DESIGN.md §5
  ctx (stack, transparent)
    ├─ hot        : ctx_hot, frames[3], swapchain hot arrays
    ├─ warm       : delete_queue, bindless_state, bindless sets[3]
    └─ cold       : instance_state, device_state, registries

mu_vk/HEADER_DESIGN.md §6 / DESIGN.md §5
  create ─► handle registry ─► VMA / VkBuffer / VkImage / VkPipeline
             │
             └─ destroy: handle generation++ now; retire record + token
                         -> timeline-keyed mu_deferred_free
                         -> reap when completed timeline >= retire_value

frame:
  frame_begin   : reserve timeline, wait slot, acquire, flush bindless,
                  reset rings / cmd
  record        : pass_begin (bind root set) -> cmd_bind_pipeline ->
                  cmd_push_constants -> cmd_draw / cmd_dispatch
  frame_submit  : vkQueueSubmit2 (acquire wait, present render_finished signal,
                  timeline signal)
  frame_end     : vkGetSemaphoreCounterValue -> reap retirements
  present       : vkQueuePresentKHR -> OUT_OF_DATE / SUBOPTIMAL handling
```

This chain is sound as a skeleton. The findings below are places where the
object-level or queue-level contract is still missing or wrong.

---

## 2. Findings — correctness / spec gaps

### F1 (P0) — Bindless "write all 3 sets at frame_begin" races with in-flight frames

`[CODE]` `mu_vk/HEADER_DESIGN.md §6.4`: "changes are flushed into all in-flight root
sets at the next `frame_begin` before recording."

`[SPEC]` A `VkDescriptorSet` that is referenced by a pending command buffer must
not be modified unless the binding was created with `UPDATE_AFTER_BIND` (and the
matching type feature and pool/layout flags are set) or the command buffer is no
longer pending. `[SPEC][REF]` `descriptor_set` / `descriptor_indexing` cards;
`vkUpdateDescriptorSets` host synchronization rules.

Writing `sets[0]`, `sets[1]`, `sets[2]` at `frame_begin` for frame slot 0 while
frames 1 and 2 are still executing writes descriptor sets that the GPU is reading.
This is the same class of bug that pass 1 had with one set, only multiplied by 3.

**Required fix:** only update the set for the current frame slot, after waiting for
that slot's previous submission. To still deliver changes made while other sets
exist, keep per-slot dirty tracking (for example three `mu_sparse_set`s or a
per-slot last-seen change sequence) and update only `sets[frame_slot]`.
`[GUIDE][ENGINE]`

Also missing: the exact descriptor-indexing subfeatures and limits. Needed at
minimum (if shaders use non-uniform indexing and partially bound arrays):
`descriptorBindingPartiallyBound`, `shaderSampledImageArrayNonUniformIndexing`,
the matching storage/uniform buffer non-uniform feature if used, and
`vkGetDescriptorSetLayoutSupport` / `vkGetPhysicalDeviceDescriptorIndexingProperties`
checks for `maxPerSetDescriptors` and per-type descriptor limits. A single
`MU_VK_FEATURE_DESCRIPTOR_INDEXING` bit does not enable those subfeatures.
`[SPEC]`

### F2 (P0) — Present queue family and surface/device init ordering

`[CODE]` `DESIGN.md §8`, `mu_vk/HEADER_DESIGN.md §5.1`, §6.3: `ctx_init` creates
the instance and logical device; the caller creates `VkSurfaceKHR` afterwards with
`ctx.instance.instance`; `device_state` has `graphics_queue`, `compute_queue`,
`transfer_queue` but no `present_queue` / `present_family`.

`[SPEC]` `vkGetPhysicalDeviceSurfaceSupportKHR` requires a `VkSurfaceKHR` and a
physical device; present-capable queue selection happens after the surface
exists. Queue families may support graphics but not presentation, or presentation
on a different family. `[REF]` surface / swapchain / device cards.

This means the current single `ctx_init` cannot correctly select a present queue
family on all devices. Options:

1. **Surface callback in `ctx_desc`** — `ctx_init` creates the instance, invokes
   `create_surface(instance, user)` supplied by the app (GLFW wrapper), then queries
   surface support and creates the device. Layer still contains no platform code.
2. **Two-phase init** — `ctx_init` creates instance only; app creates surface;
   `ctx_init_device(ctx, surface)` creates device/queues. More API surface.
3. **Create queues for candidate families** — create a queue for every family and
   choose the present family after surface creation; complex queue bookkeeping.
4. **Assume graphics family supports present** — simplest, but non-portable; not
   acceptable as a hard rule without a fallback.

Independently, `device_state` must contain `present_queue` and `present_family`
(and a query/selection rule). `[ENGINE]`

### F3 (P1) — Swapchain lifecycle and present-resource retirement are under-specified

`[CODE]` `DESIGN.md §7` and §8, `mu_vk/HEADER_DESIGN.md §6.3`: swapchain target,
`target_reattach`, `OUT_OF_DATE` / `SUBOPTIMAL`, binary semaphores.

Missing contracts:

- `oldSwapchain` field and exact order of create-new / retire-old.
- `VK_ERROR_OUT_OF_DATE_KHR` from acquire: no image acquired; do not submit/present
  and do not reset an unsubmitted frame fence. `VK_SUBOPTIMAL_KHR` from acquire
  does return an image; finish this frame and recreate afterwards. `[SPEC]`
- `VK_ERROR_SURFACE_LOST_KHR` / `VK_ERROR_DEVICE_LOST` status mapping and stop path.
- Present-resource retirement: a frame's submit completion does **not** prove the
  presentation engine has consumed the `render_finished[imageIndex]` binary
  semaphore. Reuse needs a present fence (`VK_EXT_swapchain_maintenance1`) or the
  conservative acquire/semaphore discipline. `[SPEC][GUIDE]`
- Extent: `currentExtent` may be `0xFFFFFFFF` (choose requested extent) or `0`
  (minimized: defer recreate). Clamp `minImageCount` / `maxImageCount` and check
  `MU_VK_MAX_SWAPCHAIN_IMAGES = 8`.
- `supportedUsageFlags`: swapchain image usage must be a subset of surface
  capabilities; decide direct `COLOR_ATTACHMENT` vs `TRANSFER_DST` blit.
- `preTransform`, `compositeAlpha`, `clipped`, color space, format list refresh.
- On extent change rebuild swapchain-dependent depth / MSAA / offscreen targets and
  update descriptors; transient rings and pipelines stay untouched.
- `target_reattach` should explain what it waits on and how old swapchain resources
  are retired.

### F4 (P1) — Barrier API cannot express producer/consumer dependency

`[CODE]` `mu_vk/HEADER_DESIGN.md §6.2`: `cmd_barrier_image(ctx, img, aspect,
new_layout)` and `cmd_barrier_buffer(ctx, buffer)`; no stage/access parameters.
`[SPEC][GUIDE]` `synchronization_lifecycle` / `synchronization2`: a barrier must
name source and destination stage/access (and layout transition for images). A
full `ALL_COMMANDS` barrier is legal but conservative and can stall stages.

Decide: expose layer-owned `Stage`/`Access` enums and a barrier struct, or document
these as full-flush helpers and add a measured cost note. Also define who tracks
current layout for the `oldLayout` field and when `pass_begin` / `pass_end` emit
attachment transitions. `pass_desc` currently has `color_final_layouts` but no
depth final layout or `StoreOp`. `[ENGINE]`

### F5 (P1) — Timeline/deferred-queue edge cases

`[CODE]` `DESIGN.md §5.2`, `mu_vk/HEADER_DESIGN.md §5.2`: keyed queue, reserved
timeline value, dropped-frame contract.

Missing details:

- No API/behavior for an aborted/dropped frame after `frame_begin` acquired an
  image and reserved a timeline value. It must either signal the reserved value
  with an empty submit and present/recover the acquired image, or retag all entries
  keyed to it. Define `frame_abort` / `frame_submit` error recovery. `[SPEC]`
- First-frame wait: do not compute `frame_id - frames_in_flight` with unsigned
  underflow; per-slot previous value wait (skip when never submitted) is simpler.
  `[SPEC]`
- Timeline wait stage masks: `ALL_COMMANDS` for the frame completion wait vs
  earliest consumer stage for acquire; not a blanket `TOP_OF_PIPE`. `[GUIDE]`
- Check `vkGetSemaphoreCounterValue` / `vkWaitSemaphores` results and timeout;
  `ctx_wait_idle` must check `vkDeviceWaitIdle` including `VK_ERROR_DEVICE_LOST`.
  `[SPEC]`
- Token must be an **index**, not a pointer into `retire_record[]`: growing the
  record pool at `frame_begin` may reallocate it while queue entries are pending.
  `[ENGINE]`
- Queue keys must be non-decreasing; debug assert and test. Enable
  `timelineSemaphore` feature explicitly; signal values strictly increase.
  `[SPEC]`

### F6 (P1) — Transfer queue, upload batching and queue-family ownership

`[CODE]` `DESIGN.md §5.4`: `image_upload` uses a dedicated transfer queue family if
one exists and batches uploads into the next frame's command buffer;
`mu_vk/HEADER_DESIGN.md §6.1` says uploads before `frame_begin` are batched into
the next frame's command buffer.

Two inconsistencies: a dedicated transfer queue needs its own command buffer and
submission (not the graphics frame's command buffer), and transfer-to-graphics
handoff needs a semaphore or timeline dependency plus queue-family ownership
transfer (release/acquire barriers) or resources created `VK_SHARING_MODE_CONCURRENT`.
`[SPEC]` `[REF]` queue family ownership / resource cards.

Also define: `image_upload` outside a frame (where staging data is stored, capacity
limit), `image_upload` inside a frame, staging ring consumption/retirement, return
status, and whether uploads are synchronous or become visible next frame. `[ENGINE]`

### F7 (P1) — Uniform/vertex/index ring wiring is incomplete

`[CODE]` `mu_vk/HEADER_DESIGN.md §6.7`: `uniform_push` returns a `slice`;
`draw_desc` carries vertex/index slices but no uniform slice; `cmd_draw` does not
describe how the shader receives the uniform slice. `cmd_draw` implies binding of
vertex/index ring buffers with offsets (`vkCmdBindVertexBuffers2`, `vkCmdBindIndexBuffer`),
but that state-change cost is not in the §11 "≤1 state-change call per draw" budget.

Decide and document:

- uniform ring access: dynamic uniform buffer offset (extra bind/state call),
  bindless buffer slot, or storage-buffer + push-constant offset;
- uniform slice alignment (`minUniformBufferOffsetAlignment`);
- whether `cmd_draw` binds geometry ring buffers each draw and how that is counted;
- staging ring capacity and flush semantics for `image_upload`. `[ENGINE][SPEC]`

### F8 (P1) — Feature mapping and device capability checks

`[CODE]` `DESIGN.md §4.1`, `mu_vk/HEADER_DESIGN.md §3.3`: feature bitfield,
`feature_chain`, five required defaults, opt-ins.

Needed mapping table from `MU_VK_FEATURE_*` to exact `VkPhysicalDevice*Features`
fields and extension names, plus checks before device creation:

| Bit | Vulkan field / extension |
|---|---|
| SYNCHRONIZATION2 | `VkPhysicalDeviceVulkan13Features.synchronization2` |
| DYNAMIC_RENDERING | `VkPhysicalDeviceVulkan13Features.dynamicRendering` |
| TIMELINE_SEMAPHORE | `VkPhysicalDeviceVulkan12Features.timelineSemaphore` |
| DESCRIPTOR_INDEXING | `VkPhysicalDeviceVulkan12Features.descriptorIndexing` + required subfeatures (F1) |
| 16BIT_STORAGE | choose the `VkPhysicalDeviceVulkan11Features` storage bits actually needed |
| BUFFER_DEVICE_ADDRESS | `VkPhysicalDeviceVulkan12Features.bufferDeviceAddress` |
| FULL_DRAW_INDEX32 | `VkPhysicalDeviceFeatures.fullDrawIndexUint32` |
| MAINTENANCE4 | `VkPhysicalDeviceVulkan13Features.maintenance4` |
| EXTENDED_DYNAMIC_STATE2 | `VK_EXT_extended_dynamic_state2` + feature bit |
| MAINTENANCE5 | `VK_KHR_maintenance5` + `VkPhysicalDeviceMaintenance5FeaturesKHR.maintenance5` |

Device selection must filter candidates by API version **and** required
features/extensions, not only device type. Request `VK_API_VERSION_1_3` (or
`min(loader, 1.3)`), enable extensions explicitly, verify availability with
`vkEnumerateDeviceExtensionProperties`, and define behavior for missing features
(`MU_PANIC` at boot). `[SPEC][ENGINE]`

### F9 (P2) — API/layout consistency issues

- `[CODE]` `mu_vk/HEADER_DESIGN.md §4` and §6.3 both `typedef struct surface` —
  duplicate definition; keep one declaration.
- `Status` has no `SURFACE_LOST`, `TIMEOUT` / `NOT_READY`, `DEVICE_LOST` mapping;
  define how `VkResult` from acquire/submit/present/wait is reported. `[SPEC]`
- `frame_state` has `image_available` per frame slot and `swapchain_hot` has
  `render_finished` per image; document semaphore reuse and acquire timeout path.
- `pass_desc` / `target_info` have no depth `StoreOp` or depth final layout; decide
  defaults and whether depth is always `STORE`. `[ENGINE]`
- `vertex_attr` / `vertex_stream`: validate format supports
  `VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT`, and `offset + format size <= stride` when
  `VK_KHR_portability_subset` applies. `[SPEC]` (skill hard rule 12)
- `ctx_shutdown` / `surface_destroy` / `target_destroy`: define idempotence,
  invalid-handle behavior and destroy order; check `vkDeviceWaitIdle` result and
  null handles after destroy. `[SPEC][ENGINE]`
- `[CODE]` `ctx` composition: `swapchain_state` hot arrays are inside `ctx`, but
  `ctx_hot` size, offsets and alignment static asserts are described, not concrete;
  ensure `sizeof(frame_state) % 64 == 0` and `offsetof` asserts are actually
  written in the header.
- `image_desc` has mips/layers, but high-level upload is mip 0 / layer 0 only;
  state whether mip/layer upload is a future API or `buffer` upload path. `[ENGINE]`

---

## 3. Teach: why these matter (short)

### 3.1 Descriptor updates are synchronization, not just memory writes

A descriptor set is a GPU-visible table. Updating a set that is still referenced by
a pending command buffer is a data race. Three legal strategies exist:
(1) one set per frame slot, update only after that slot's submission completes;
(2) `UPDATE_AFTER_BIND` with the exact per-type features and careful timing;
(3) stall until the set is idle. The design currently describes the write side of
(1) but writes all three sets, which is not safe. `[SPEC][GUIDE]`

### 3.2 WSI has its own lifecycle beyond the frame fence

`vkAcquireNextImageKHR` and `vkQueuePresentKHR` use binary semaphores, and
presentation resources can still be in use after the render submit fence signals.
`VK_EXT_swapchain_maintenance1` present fences give an explicit presentation
completion point; without them, use the conservative retirement policy and never
assume a frame fence proves present completion. `[SPEC][GUIDE]`

### 3.3 Queue family ownership is separate from semaphore dependencies

A semaphore orders execution and makes prior writes visible; it does **not** change
queue-family ownership. If a buffer/image is used on two different families, either
create it concurrent or insert release (`src`) and acquire (`dst`) ownership
barriers (and know the first-use rules). `[SPEC]`

### 3.4 Barriers need producer and consumer

`vkCmdPipelineBarrier2` answers "which stage/access produced this, and which
stage/access consumes it?". A layout transition alone does not tell the driver
that. Prefer explicit layer-owned stage/access types (or a compact barrier struct)
over a silent global barrier; if full-flush is chosen, measure it and document it
as a deliberate conservative API. `[SPEC][GUIDE]`

### 3.5 Feature bitfields must map to real enable fields

The Vulkan 1.3 floor guarantees core APIs exist, but features must still be
queried and enabled through `VkPhysicalDeviceFeatures2` / version feature structs,
and extensions must be enabled and checked. `16bit_storage`, descriptor-indexing
subfeatures and extension features are not all guaranteed by the version number
alone. `[SPEC]`

### 3.6 Timeline semaphores are monotonic completion counters

Signal values must increase; wait values may repeat or already be satisfied; a CPU
`vkGetSemaphoreCounterValue` snapshot is not an ownership proof. WSI binary
semaphores cannot be replaced by timeline semaphores. `[SPEC][REF]`

---

## 4. Validation / test plan additions

Pass-3 tests at audit time: `t_boot`, `t_offscreen`, `t_leak`,
`t_swapchain_policy`, `t_record_cost`, ring-overrun; validation layer absent in
this sandbox. All additions below are accepted into pass 4 `DESIGN.md` §12. Add:

1. `t_bindless_flush`: 3 frames in flight, bind/unbind/rebind between frames,
   validation + pixel check; catches F1.
2. `t_feature_gate`: enumerate candidates, verify default five features plus
   descriptor-indexing subfeatures/limits; report missing extension/feature by name.
3. `t_barrier_hazard`: offscreen compute/storage or transfer→sample hazards with
   validation; verify proxy stage/access mapping.
4. `t_upload`: upload before/during a frame, frame boundary visibility, staging
   wrap, device-idle shutdown.
5. `t_delete_queue`: destroy during recording, outside frame, dropped frame,
   growth at `frame_begin`, pool realloc with pending entries (token index test).
6. `t_swapchain_policy`: extent 0/minimized, `OUT_OF_DATE` vs `SUBOPTIMAL` acquire
   paths, `oldSwapchain` retirement, surface-lost status mapping.
7. `t_shutdown_idempotent`: double `ctx_shutdown`, destroy order, `VkResult` checks.
8. Validation-layer run gate on a machine where `VK_LAYER_KHRONOS_validation` is
   installed; record G1–G6 status. `[TOOL]`

---

## 5. Verification gate status for this audit

| Gate | Status |
|---|---|
| G1 spec/object chain | audit findings recorded above; no code changes yet |
| G2 Validation layer | **unverified** — layer not installed in this sandbox |
| G3 real display/GPU | **unverified** — only lavapipe; no display |
| G4 golden pixels | design only; tests not implemented |
| G5 performance | not measured; design stage |
| G6 shutdown/leak | design only; not implemented |

This is a design review; nothing is claimed as implemented or validated.

---

## 6. Decisions resolved from this audit

The six design questions raised after the original audit were answered and
folded into pass 4 (2026-12-23); no open decision remains:

1. **Bindless updates:** per-slot dirty bitsets + counts, flush only
   `sets[slot]` after that slot's wait, batched one `vkUpdateDescriptorSets`
   call per dirty slot, optional `bindless_flush` before first `pass_begin`;
   rejected global set/sparse-set/change-log/`UPDATE_AFTER_BIND`/per-entry calls.
2. **Surface/init ordering:** single `ctx_desc.create_surface` callback after
   instance before present queue/device selection, no surface handle; rejected
   two-phase init, public surface handles, assumed graphics presentation.
3. **Swapchain present retirement:** optional `VK_EXT_swapchain_maintenance1`
   present fences else `vkDeviceWaitIdle`; `oldSwapchain` replacement; zero
   extent suspends target and returns `NOT_READY`; rejected mandatory
   maintenance1/frame-fence inference/OUT_OF_DATE or 0x0 minimize handling.
4. **Barrier API:** compact arrays with layer-owned `Stage`/`Access` and layout
   mirror; rejected full-flush helpers, caller `oldLayout`, raw Vk structs.
5. **Transfer/upload:** region descriptor copied immediately into staging ring,
   recorded current/next frame on graphics queue; dedicated transfer queue
   reserved for future explicit transfers; rejected deferred source copy,
   immediate submit-stall, inside-frame-only, dedicated-queue upload.
6. **Uniform/geometry rings:** dynamic UBO offset + vertex/index ring binds in
   `cmd_draw`, all state changes counted (≤4/draw + pipeline bind on change);
   rejected bindless UBO slots, push-constants-only, global CPU-written UBO.

Full rejected-option rationale for every decision lives in `DESIGN.md` §15b and
`mu_vk/HEADER_DESIGN.md` §9–§9.2.
