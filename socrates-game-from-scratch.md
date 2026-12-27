# Socrates Plan: Build a Desktop Game from Scratch with `mu_lib` + `desktop`

**Goal:** Build a small playable 2D desktop game from scratch using `external/mu_lib` and the `desktop/` Vulkan API, understanding each piece well enough to explain, predict, and measure it.

**Status legend:** `[ ]` untouched · `[~]` current · `[x]` mastered · `[!]` needs review

## Modules

| ID | Module | Purpose |
|---|---|---|
| M1 | Project Skeleton & Platform Loop | Get a window open, poll input, and shut down cleanly. |
| M2 | GPU Context & First Frame | Initialize `mu_vk`, acquire a swapchain image, and clear the screen. |
| M3 | Shaders & First Triangle | Compile SPIR-V, create a pipeline, and draw geometry with BDA + push constants. |
| M4 | Buffers, Uniforms & Camera | Upload mesh data and pass per-frame transforms safely. |
| M5 | Textures, Sprites & Batching | Load images into bindless slots and draw many sprites cheaply. |
| M6 | Game Loop & Input | Add fixed-step simulation, movement, collision, and score. |
| M7 | Game Feel & Audio | Add feedback, timing, sound, and simple polish. |
| M8 | Debug, Profile & Ship | Use profiling tools, validate release settings, and package the game. |

## Items

### M1 — Project Skeleton & Platform Loop

- [x] **M1.1 — Platform lifecycle**  
  Claim: I can explain how `Platform`, `PlatformDesc`, `init_platform`, `poll_platform`, and `shutdown_platform` own the window and lifetime.  
  Gate: explain the order; predict what happens when `poll_platform` returns false; measure by observing `should_close` / clean exit.

- [x] **M1.2 — Poll loop and input snapshot**  
  Claim: I can explain why input is polled once per frame and how `Platform.input` is refreshed.  
  Gate: explain the per-frame order; predict how a just-pressed key differs from a held key; measure with a printed key state.

- [ ] **M1.3 — Error handling and shutdown order**  
  Claim: I can explain `GpuStatus`/sticky errors and why platform + GPU teardown must happen in reverse creation order.  
  Gate: explain failure path; predict what happens if `init_ctx_platform` fails; measure clean exit code and no leaked resources.

### M2 — GPU Context & First Frame

- [x] **M2.1 — GPU initialization and swapchain**  
  Claim: I can explain `init_ctx_platform`, `CtxDesc`, `SwapchainDesc`, and the one-time setup error check.  
  Gate: explain field roles; predict required setup order; measure `frame_status == STATUS_OK`.

- [x] **M2.2 — `frame_begin` / `frame_end` and clear color**  
  Claim: I can explain the frame lifecycle: acquire image, record commands, submit, present.  
  Gate: explain the sequence; predict why `frame_begin` may return `NULL`; measure a colored window.

- [x] **M2.3 — Resize, minimize, and swapchain auto-heal**  
  Claim: I can explain how resize and minimized windows flow through `poll_platform` and `frame_begin`.  
  Gate: explain the state transition; predict the safe reaction to `NULL` or zero size; measure resize and minimize recovery.

### M3 — Shaders & First Triangle

- [x] **M3.1 — SPIR-V shader assets**  
  Claim: I can explain the shader descriptor, GLSL/SPIR-V build step, and where compiled `.spv` files live.  
  Gate: explain compile vs runtime; predict missing shader failure; measure shader creation success.

- [x] **M3.2 — Render pass and graphics pipeline**  
  Claim: I can explain attachments, load/store ops, pipeline state, and why all state is explicit in `PipelineDesc`.  
  Gate: explain pipeline binding; predict what happens with wrong attachment format; measure a cleared pass plus draw.

- [x] **M3.3 — BDA vertex pull and push constants**  
  Claim: I can explain `buffer_address`, push constants, `cmd_draw`, and the coordinate/depth conventions.  
  Gate: explain data flow CPU→GPU; predict draw result after moving push-constant offset; measure a visible triangle.

### M4 — Buffers, Uniforms & Camera

- [x] **M4.1 — Buffer creation and staging upload**  
  Claim: I can explain `staging_alloc`, `buffer_upload_staged`, and why staging exists.  
  Gate: explain memory path and lifetime; predict when data is readable by GPU; measure correct vertex upload.

- [!] **M4.2 — Frame uniforms and transforms**  
  Claim: I can explain `uniform_push`, `cmd_bind_frame_uniform`, and ring-tail reuse across frames in flight.  
  Gate: explain why per-frame slices are needed; predict what happens if the same slice is reused too early; measure stable moving triangle.

- [x] **M4.3 — Camera, projection, and reverse-Z**  
  Claim: I can explain the NDC/viewport conventions and reverse-Z depth setup in `mu_vk`.  
  Gate: explain coordinate mapping; predict whether a quad is culled or off-screen; measure correct camera view.

### M5 — Textures, Sprites & Batching

- [x] **M5.1 — Images, views, and bindless SRV slots**  
  Claim: I can explain `Image`, `ImageView`, upload paths, and why bindless slots are write-once until retired.  
  Gate: explain object lifetime; predict slot behavior on replacement; measure a textured quad.

- [x] **M5.2 — Samplers and texture indexing in shaders**  
  Claim: I can explain sampler creation, binding layout, and passing a texture slot to a shader.  
  Gate: explain descriptor use; predict wrong-sampler artifact; measure correct filtering/clamping.

- [~] **M5.3 — Sprite batching and draw state**  
  Claim: I can explain `DrawState`, instancing/packed quads, and how to minimize draw calls.  
  Gate: explain batching tradeoff; predict draw-call count for N sprites; measure with profiler/overlay.

### M6 — Game Loop & Input

- [ ] **M6.1 — Fixed-step simulation and state**  
  Claim: I can explain separating simulation time from render time and keeping game state simple.  
  Gate: explain accumulator loop; predict movement at different frame rates; measure stable speed.

- [ ] **M6.2 — Input to player action**  
  Claim: I can explain mapping `MuInputState` into movement/actions and handling edge-triggered presses.  
  Gate: explain mapping; predict diagonal speed normalization; measure responsive controls.

- [ ] **M6.3 — Collision, spawning, and score**  
  Claim: I can explain AABB/circle collision, spawn cadence, and deterministic-ish game rules.  
  Gate: explain collision response; predict a given overlap; measure score/collision behavior.

### M7 — Game Feel & Audio

- [ ] **M7.1 — Feedback and polish**  
  Claim: I can explain hit feedback, screen shake, timing, and why small feedback changes perception.  
  Gate: explain feedback loop; predict perceived impact change; measure before/after behavior.

- [ ] **M7.2 — Audio integration with `mu_lib`**  
  Claim: I can explain how `mu_audio` initializes, plays one-shots, and shuts down cleanly.  
  Gate: explain audio lifetime; predict failure when device unavailable; measure sound on event.

### M8 — Debug, Profile & Ship

- [ ] **M8.1 — Profiling and validation**  
  Claim: I can explain `mu_vk_prof.h` / validation layers and how to read a frame budget.  
  Gate: explain measurement method; predict where time goes; measure frame time and draw cost.

- [ ] **M8.2 — Release check and packaging**  
  Claim: I can explain `make release-check`, `NDEBUG`, profile macros, and shipping only source/assets.  
  Gate: explain what changes in release; predict build output; measure passing release-check and clean repo.

## Log

| Date | Item | Evidence |
|---|---|---|
| 2026-12-24 | M1.1 | Explained lifecycle and failure cleanup; predicted `poll_platform` false; measured loop alive via `timeout` exit 124. |
| 2026-12-24 | M1.2 | Explained poll/input rolling; predicted second poll `pressed=false`; measured live poll loop with timeout. |
| 2026-12-24 | M2.1 | Explained surface/swapchain dependency; measured `GPU setup OK` and live timeout loop. |
| 2026-12-24 | M2.2 | Explained minimize vs fatal `frame_begin` handling; measured green window. |
| 2026-12-24 | M2.3 | Explained resize/suspend/recreate transitions; measured resize/minimize/restore recovery. |
| 2026-12-24 | M3.1 | Explained SPIR-V compile/load/ShaderDesc; measured clean startup after creating shader. |
| 2026-12-24 | M3.2 | Explained pass/pipeline separation and format matching; measured RGB triangle on clear background. |
| 2026-12-24 | M3.3 | Explained BDA vertex pull/push constants; compiled Slang shaders and measured rendered triangle. |
| 2026-12-24 | M4.1 | Explained device-local vs host-upload/staging and TRANSFER_DST; measured device-local map NULL + triangle rendered. |
| 2026-12-27 | M4.3 | Explained NDC/viewport mapping (negative-height flip) and reverse-Z; measured actual viewport args `(0,720,1280,-720)` and lab mappings. |
| 2026-12-27 | M5.1 | Explained Image vs ImageView, upload path, bindless SRV slots; ran slot-retire lab; correctly explained why in-flight slot cannot be overwritten. |
| 2026-12-27 | M5.2 | Explained sampler vs image split, bindless texture/sampler indices, `nonuniformEXT`; ran filter/wrap lab; correctly predicted nearest gives blocky look. |
