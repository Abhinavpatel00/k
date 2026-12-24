# The `mu_vk` Mental Model: Building Desktop Games on a Thin Vulkan 1.3 Layer

This guide explains how **`mu_vk` + `mu_platform` + `mu_lib`** fit together, the mental model behind every API choice, why things are shaped the way they are, and how to build any kind of desktop game with it — from a 2D sprite arena to a GPU-driven 3D renderer.

Authoritative files in this repo:
- Public GPU API: [mu_vk/mu_vk.h](mu_vk/mu_vk.h)
- Implementation: [mu_vk/mu_vk_impl.cpp](mu_vk/mu_vk_impl.cpp)
- Platform & input seam: [mu_vk/mu_platform.h](mu_vk/mu_platform.h), [mu_vk/mu_platform_glfw.c](mu_vk/mu_platform_glfw.c)
- Examples: [triangle.c](triangle.c), [game.c](game.c)
- Build: [Makefile](Makefile)
- Design notes: [DESIGN.md](DESIGN.md), [mu_vk/HEADER_DESIGN.md](mu_vk/HEADER_DESIGN.md)

---

## 1. The Big Idea: What `mu_vk` Removes vs What It Keeps

Classic Vulkan makes you fight two different battles at the same time:
1. **Ceremony & lifetime traps** — instance/device setup, feature chains, swapchain churn, descriptor pool math, destroying objects while the GPU is still reading them, managing hidden caches.
2. **Real GPU architecture** — synchronization, memory locality, shader data layout, render passes, culling, batching.

`mu_vk` **deletes #1** and **keeps #2 visible and cheap**.

```mermaid
flowchart TB
    App["Your Game (C or C++)"]
    Plat["mu_platform.h\n(window, surface, resize, MuInputState)"]
    MuLib["external/mu_lib\n(mu_files, mu_input, mu_handle_pool, mu_deferred_free, mu_id_pool)"]
    MuVk["mu_vk.h\n(handles, rings, bindless heap, passes, inline cmd_*)"]
    Impl["mu_vk_impl.cpp\n(volk + VMA, private C++17 TU)"]
    GPU["Vulkan 1.3 GPU\n(RDNA2+ / RTX 20+ / Arc)"]

    App --> Plat
    App --> MuLib
    App --> MuVk
    Plat --> MuVk
    MuVk --> Impl
    Impl --> GPU
```

### The core mental model in one sentence

> **You have 1 device queue, 3 frames in flight, 2 global descriptor sets bound for you, 3 wrapping rings, 128 bytes of push constants, raw 64-bit GPU buffer pointers (BDA), integer slots for textures/samplers, and explicit `ImageView`s.**

Everything in the API flows from those seven facts.

---

## 2. Why Every Major Design Choice Exists

### 2.1 Why `Ctx` is transparent and stack-allocated
`Ctx` is a normal struct in [mu_vk.h](mu_vk/mu_vk.h) with 64-byte-aligned hot lanes (`CtxHot`, `FrameState[3]`, `SwapchainState`).
- **No opaque heap handle / pImpl indirection:** hot recording calls (`cmd_draw`, `buffer_address`, `image_view_srv`) resolve directly inside the caller's TU.
- **No `-lvulkan` dependency:** `volk` loads every Vulkan function pointer at `init_ctx`, populating `CmdFnTable` (`cmd->fn`). Hot recording helpers are `static inline` calls straight through `cmd->fn->*`.
- **Single-threaded recording:** all recording state lives on `Cmd` (one per frame slot), so there are zero mutexes or atomics on the render path.

### 2.2 Why sticky errors + handle returns + auto-reap (no `if` pyramids)
In traditional C APIs, setup looks like this:
```c
if (!create_a(&ctx, &a)) { shutdown_ctx(&ctx); return 1; }
if (!create_b(&ctx, a, &b)) { destroy_a(&ctx, a); shutdown_ctx(&ctx); return 1; }
if (!create_c(&ctx, b, &c)) { destroy_b(&ctx, b); destroy_a(&ctx, a); shutdown_ctx(&ctx); return 1; }
```
Instead, `mu_vk` uses the **sticky error** pattern:
- `create_*` returns the 8-byte handle directly (`MU_VK_NO_*` = `{0}` on failure).
- Passing `{0}` into another `create_*` (e.g., `create_pipeline` with `sh == {0}`) is a safe **no-op** that returns `{0}`.
- Every `destroy_*` accepts `{0}` as a no-op.
- The **first** failure in `init_ctx`, `create_swapchain`, or any `create_*` is logged to `stderr` and stored in `ctx.hot.frame_status`.
- `shutdown_ctx(&ctx)` waits for GPU idle and **auto-reaps every live handle** in safe dependency order (`image_views → images → buffers → pipelines → shaders → samplers → query_pools`).

Result: setup reads top-to-bottom like prose, with **one check** before entering the frame loop:
```c
Ctx ctx = {0};
init_ctx_platform(&ctx, &plat, &(CtxDesc){ .app_name = "my_game", .enable_validation = true });
create_swapchain(&ctx, &(SwapchainDesc){ .width = plat.width, .height = plat.height });
Shader sh = create_shader(&ctx, &sh_desc);
Pipeline pipe = create_pipeline(&ctx, &pipe_desc);
if (ctx.hot.frame_status != STATUS_OK) {
    shutdown_ctx(&ctx);
    shutdown_platform(&plat);
    return 1;
}
```
> **Important invariant:** Hot inline helpers (`cmd_bind_pipeline`, `buffer_address`, etc.) stay **zero-branch** in release and `MU_ASSERT` valid handles in debug. Checking `ctx.hot.frame_status != STATUS_OK` once after setup guarantees you never enter the frame loop with `{0}` handles.

### 2.3 Why `Shader` (not `Program`)
`mu_vk` never exposes raw single-stage `VkShaderModule` handles. A `Shader` simply bundles the SPIR-V stages belonging to a pipeline (`vs + fs` for graphics, or `cs` for compute). Calling it `Shader` matches `sokol` (`sg_shader`) and reads naturally at call sites.

### 2.4 Why **two** descriptor sets (`set 0` + `set 1`), not one
Originally the design wanted a single global descriptor set (`set 0`). During implementation we hit a real Vulkan 1.3 spec rule:
1. **`UNIFORM_BUFFER_DYNAMIC` cannot live in an `UPDATE_AFTER_BIND` set.**
2. Overwriting a normal `UNIFORM_BUFFER` binding per pass on a single global set violates **`VUID-vkUpdateDescriptorSets-None-03047`** if an earlier pass in the same frame or an in-flight frame still references that binding.

So `mu_vk` splits them cleanly using pure **Vulkan 1.3 core** (zero extra extensions):

| Set | Binding | Type | Capacity | Flags / Behavior |
|---|---|---|---|---|
| `0` (`MU_VK_SET_BINDLESS`) | `0` (`MU_VK_BINDING_SAMPLED_IMAGE`) | `SAMPLED_IMAGE` | `65536` | `UPDATE_AFTER_BIND \| UPDATE_UNUSED_WHILE_PENDING \| PARTIALLY_BOUND` |
| `0` (`MU_VK_SET_BINDLESS`) | `1` (`MU_VK_BINDING_STORAGE_IMAGE`) | `STORAGE_IMAGE` | `16384` | same |
| `0` (`MU_VK_SET_BINDLESS`) | `2` (`MU_VK_BINDING_SAMPLER`) | `SAMPLER` | `64` | same |
| `1` (`MU_VK_SET_FRAME_UBO`) | `0` (`MU_VK_BINDING_FRAME_UBO`) | `UNIFORM_BUFFER_DYNAMIC` | `1` (`rings.uniform`) | Written **once at init**; dynamic offset selects your slice |

- `frame_begin` binds `set 0` for **both** graphics and compute automatically. You never touch `set 0` in game code.
- `cmd_bind_frame_uniform(cmd, ubo_slice)` binds `set 1` with `ubo_slice.offset_bytes` as the dynamic offset. **Zero `vkUpdateDescriptorSets` per frame.**

### 2.5 Why `uniform_push` reserves a fixed tail window (`kFrameUboWindowBytes`)
In Vulkan, a `UNIFORM_BUFFER_DYNAMIC` descriptor's `range` must satisfy:
$$\text{dynamicOffset} + \text{range} \le \text{bufferSize} \qquad (\text{VUID-vkCmdBindDescriptorSets-pDescriptorSets-01979})$$
If `range` were set to the whole ring size (`256 KiB`), *any* non-zero dynamic offset would violate the spec.
So `init_rings` sets `range = min(16384, uniform_size, maxUniformBufferRange)`, and `uniform_push` wraps back to offset `0` whenever `off + window > uniform_size`. That makes the VUID mathematically impossible to break while still fitting 16 independent UBO windows in the default 256 KiB ring.

> Consequence: a single `uniform_push` call is capped at `16 KiB` (clamped by `uniform_size` and `maxUniformBufferRange`). Larger structured data belongs in a BDA storage buffer, not a UBO.

### 2.6 Why pulled vertices via BDA (no hardware vertex input)
Modern desktop GPUs (RDNA2+, RTX 20+, Arc) read vertex buffers through the exact same L1/L2 memory path whether fetched by fixed-function input assembly or a shader load. Dropping hardware `VkVertexInputAttributeDescription`:
- Eliminates vertex-layout permutation explosion in pipelines.
- Lets **one pipeline** render arbitrary packed formats, compressed vertices, meshlets, 2D quads, or procedural geometry.
- Lets compute shaders cull/generate geometry into a buffer and graphics draw straight from its 64-bit GPU address (`buffer_address(ctx, buf)`).
- Gives you the **entire 128 B push constant block** for pointers, draw IDs, material indices, and matrix offsets — zero descriptor rebinds per draw.

```glsl
layout(buffer_reference, scalar) readonly buffer VertexBuf { Vertex v[]; };
layout(push_constant, scalar) uniform Push {
    uint64_t verts_addr;
    uint64_t mat_addr;
    uint     instance_base;
} pc;
```

### 2.7 Why `Image` and `ImageView` are separate (zero hidden view cache)
Many thin wrappers try to hide `VkImageView` behind a hashmap inside `pass_begin`. That always leaks complexity as soon as you need:
- Per-mip UAVs for Hi-Z / bloom / mipgen.
- Reading depth from a `D24_S8` / `D32_S8` image (depth-only aspect).
- Aliasing an `SRGB` texture as `UNORM` for compute writes (`IMAGE_CREATE_MUTABLE_FORMAT`).
- Cubemap faces or array slices as render targets.

In `mu_vk`:
- **`Image`** owns `VkImage`, VMA memory, `bound_count`, and layout tracking (a single enum for 1-mip/1-layer images; a flat `mips * layers` array otherwise).
- **`ImageView`** owns `VkImageView` **plus** its bindless `srv_slot` and/or `uav_slot`. Destroying a view retires the `VkImageView` and its slots together on the timeline clock and decrements `img.bound_count`.
- For the 90% case (a normal 2D texture), `create_image(&ctx, &desc, &default_view)` creates both in **one call**.

### 2.8 Why write-once bindless slots until retired (hitch-free streaming)
`UPDATE_UNUSED_WHILE_PENDING` lets you leave slots alone while in flight, **not** overwrite a slot an in-flight draw is dynamically indexing.
So when streaming a higher-mip texture upgrade:
1. Create a new `Image` + `ImageView` (gets a **fresh unused SRV slot**).
2. Upload pixels via `staging_alloc` + `image_upload_staged` (runs in next frame's prologue CB).
3. Patch the 4-byte `uint32_t tex_slot` in your GPU material buffer.
4. Call `destroy_image_view` + `destroy_image` on the old asset.
The old `Image`, `VkImageView`, and SRV slot stay alive until the GPU timeline semaphore passes the frame that could still read them. Zero stalls, 100% spec-legal.

### 2.9 Why `frame_begin(ctx, &view)` + `frame_end(ctx)` (and auto-heal swapchain)
Every Vulkan app gets burned by swapchain boilerplate (`OUT_OF_DATE`, `SUBOPTIMAL`, `0x0` minimized windows, `frame_abort`). `mu_vk` folds it into two calls:
- `Cmd *cmd = frame_begin(&ctx, &view);`
  1. Grows delete queue / retire records if previous peak exceeded 75%.
  2. Waits on this frame slot's previous timeline value (`MU_VK_FRAMES_IN_FLIGHT = 3`).
  3. Reclaims that completed frame's ring tails (`uniform_tail`, `vertex_tail`, `staging_tail`).
  4. Reaps completed deferred destroys via `mu_deferred_free`.
  5. If `out_view != NULL`: recreates swapchain if `needs_recreate`/`suspended`, acquires image, writes `*out_view`. Returns `NULL` if minimized (`0x0`) or on fatal error.
  6. Flushes queued uploads into `prologue_cmdbuf` and chunk-flushes dirty bindless slots (`<= 1024` writes/call).
  7. Begins main `cmdbuf`, binds `set 0` for graphics & compute, seeds default `DrawState`.
- `frame_end(&ctx);`
  1. Submits `[prologue_cmdbuf (if uploads), cmdbuf]` via `vkQueueSubmit2` signaling the frame's timeline value (and `render_finished` if presenting).
  2. Calls `vkQueuePresentKHR` if acquired; sets `needs_recreate = true` on `OUT_OF_DATE`/`SUBOPTIMAL`.
  3. Reaps any newly completed deferred destroys and advances `frame_number`.

Pass `out_view = NULL` for **headless or offscreen** frames (tools, baking, tests, server-side rendering).

### 2.10 Coordinate system & reverse-Z depth (don't get culled!)
- **Negative-Y viewport:** `pass_begin` automatically sets `viewport = (x, y + h, w, -h, 0, 1)` and matching full-area scissor.
  - This puts **NDC `+Y` UP** (like OpenGL), while `gl_FragCoord.y` stays Vulkan top-down.
  - With default `FRONT_CCW` and `CULL_BACK`, triangles must be **counter-clockwise in Y-up NDC**.
  - Example: `(-0.5, -0.5), (0.5, -0.5), (0.0, 0.5)` is front-facing.
  - If your vertex shader works in pixel coordinates (Y-down), flip `ndc.y = -ndc.y` AND keep quad indices CCW in Y-up NDC (see [shaders/sprite.vert](shaders/sprite.vert)).
- **Reverse-Z depth:** `COMPARE_GREATER = 0` and `depth_clear = 0.0f` are the zero-defaults!
  - Map near plane to `z = 1.0`, far plane to `z = 0.0` (infinite far plane projection).
  - Reverse-Z with `D32_SFLOAT` eliminates z-fighting across huge outdoor worlds because floating-point precision clusters near `0.0` (far), counteracting perspective foreshortening.
  - If you prefer classic depth (`0` near, `1` far), set `depth_clear = 1.0f` in `PassDesc.depth` and `depth_compare = COMPARE_LESS` in `DrawState`.

### 2.11 Why `mu_platform` is separate from `mu_vk`
`mu_vk.h` never includes GLFW, X11, Wayland, or Win32.
`mu_platform.h` hides window creation, surface extensions, `VkSurfaceKHR` creation, framebuffer resize forwarding (`swapchain_resize`), and `MuInputState` callbacks behind 4 calls:
```c
Platform plat = {0};
init_platform(&plat, &(PlatformDesc){ .title = "Game", .width = 1280, .height = 720, .resizable = true });
Ctx ctx = {0};
init_ctx_platform(&ctx, &plat, &(CtxDesc){ .app_name = "Game", .enable_validation = true });
// ...
while (poll_platform(&plat)) { /* plat.input, plat.width, plat.height */ }
shutdown_ctx(&ctx);
shutdown_platform(&plat);
```
To switch from GLFW to SDL, Win32, or native Wayland later, you swap **one file** (`mu_platform_glfw.c`). Your game code doesn't change a line.

---

## 3. Memory & Upload Strategy: Picking the Right Path

Every GPU resource maps to one of three `MemoryUsage` values or one of three wrapping rings:

| Need | API | Why |
|---|---|---|
| Static mesh / index / texture | `create_buffer(MEM_DEVICE_LOCAL)` + `buffer_upload` / `image_upload` | Fastest GPU VRAM bandwidth. Upload goes through staging ring automatically. |
| Large disk asset / decompression | `staging_alloc` → decompress straight into `staged.ptr` → `image_upload_staged` / `buffer_upload_staged` | **Zero-copy**: skips intermediate CPU `malloc` + `memcpy`. |
| Per-frame dynamic instances (sprites, particles, bones) | Triple-buffered `create_buffer(MEM_HOST_UPLOAD)` + `buffer_map` + slice by `ctx.hot.frame_slot` | CPU writes straight into mapped WC/ReBAR memory; GPU pulls via BDA. Zero per-frame staging copy, zero race across 3 frames in flight. |
| Small per-pass constants (camera, resolution, time) | `uniform_push(&ctx, &ubo, sizeof(ubo), &slice)` + `cmd_bind_frame_uniform(cmd, slice)` | Always aligned, wraps cleanly, bound at `set 1, binding 0`, zero descriptor updates. |
| One-off transient geometry (debug lines, UI quads) | `vertex_push(&ctx, data, bytes, align, &slice)` | Continuous 12 MiB wrapping ring; never allocates. |
| GPU → CPU readback (picking, screenshots, query data) | `create_buffer(MEM_HOST_READBACK)` + `cmd_copy_buffer` / `cmd_copy_image` | Host-cached memory for fast random CPU reads (WC memory is ~100× slower to read). |

> **Watch the frame-slot rule:** Anything you write from the CPU every frame (like `sprite_buf` in [game.c](game.c)) must either go through a wrapping ring (`uniform_push` / `vertex_push` / `staging_alloc`) OR be indexed by `ctx.hot.frame_slot` inside a `MU_VK_FRAMES_IN_FLIGHT`-sized buffer. Otherwise frame `N+1` overwrites memory frame `N` is still drawing!

---

## 4. The Lifecycle of a Frame

```mermaid
sequenceDiagram
    participant App as Game Loop
    participant Plat as mu_platform
    participant VK as mu_vk
    participant GPU as GPU Queue

    App->>Plat: poll_platform(&plat)
    Plat-->>App: MuInputState (dt, keys, mouse, wheel)
    App->>App: Fixed/variable sim update (no GPU calls)
    App->>VK: frame_begin(&ctx, &back_view)
    Note over VK: Wait slot's timeline → reap deletes → reclaim rings<br/>Heal/acquire swapchain → flush prologue uploads & bindless set 0
    VK-->>App: Cmd *cmd (or NULL if minimized)
    App->>VK: uniform_push / write frame_slot BDA buffer
    App->>VK: cmd_barrier / pass_begin / pass_end (as many passes as needed)
    App->>VK: frame_end(&ctx)
    VK->>GPU: vkQueueSubmit2([prologue, main]) + signal timeline
    VK->>GPU: vkQueuePresentKHR (sets needs_recreate if suboptimal)
```

Notice the ordering inside **one** `frame_begin` / `frame_end`:
- **Outside a pass** (`!cmd->pass_active`): compute dispatches (`cmd_dispatch*`), transfers (`cmd_copy_*`, `cmd_blit_image`, `cmd_fill_buffer`, `cmd_clear_color_image`, `cmd_upload_image`), query resets (`cmd_reset_queries`), and barriers (`cmd_barrier`).
- **Inside a pass** (`pass_begin` … `pass_end`): `cmd_bind_frame_uniform`, `cmd_bind_pipeline`, `cmd_set_state`, `cmd_push_constants`, `cmd_bind_index_buffer`, `cmd_set_viewport`, `cmd_set_scissor`, `cmd_draw*`.

---

## 5. Recipes for Any Desktop Game

### Recipe A — 2D Game / UI / Particle Engine (Sprite Batching)
This is exactly how [game.c](game.c) works:
1. Keep dense flat pools (`Bullet[]`, `Enemy[]`, `Particle[]`) with swap-remove (zero heap allocs after init).
2. Allocate one triple-buffered `MEM_HOST_UPLOAD | SHADER_DEVICE_ADDRESS` buffer holding `MU_VK_FRAMES_IN_FLIGHT * MAX_SPRITES * sizeof(SpriteGpu)`.
3. Pack sprites straight into `mapped + frame_slot * slot_stride`.
4. Push `FrameUbo` (`resolution`, `shake`, `time`) with `uniform_push`.
5. Bind `pipe` (`BLEND_ALPHA` or `BLEND_PREMULTIPLIED`), push `sprites_addr` via `cmd_push_constants`, issue **one** `cmd_draw(cmd, num_sprites * 6, 1, 0, 0)`.
6. For textured sprites/atlases: add `uint32_t tex_slot, samp_slot;` to `SpriteGpu` and sample in the fragment shader:
   ```glsl
   layout(set = 0, binding = 0) uniform texture2D u_textures[];
   layout(set = 0, binding = 2) uniform sampler   u_samplers[];
   vec4 texel = texture(sampler2D(u_textures[nonuniformEXT(v_tex)],
                                  u_samplers[nonuniformEXT(v_samp)]), v_uv);
   ```

### Recipe B — Loading Textures & Samplers (Bindless)
```c
ImageView albedo_view;
Image albedo = create_image(&ctx, &(ImageDesc){
    .width = w, .height = h,
    .format = FORMAT_R8G8B8A8_SRGB,
    .usage = IMAGE_USAGE_SAMPLED | IMAGE_USAGE_TRANSFER_DST,
    .debug_name = "albedo",
}, &albedo_view);

image_upload(&ctx, albedo, &(ImageUploadDesc){
    .pixels = rgba_pixels,
    .size_bytes = (uint64_t)w * h * 4u,
}, NULL);

Sampler linear = create_sampler(&ctx, &(SamplerDesc){
    .linear_filter = true,
    .repeat = true,
    .max_anisotropy = 8.0f,
});
uint32_t samp_slot = 0;
sampler_bind(&ctx, linear, &samp_slot);

// Integer indices to store in your GPU material struct:
uint32_t tex_slot = image_view_srv(&ctx, albedo_view);
```
> Both `image_upload` and the descriptor slot write take effect automatically at the next `frame_begin` (prologue upload + `bindless_flush`). If you want to use a texture immediately mid-frame outside a pass, call `cmd_upload_image` + `bindless_flush(&ctx)`.

### Recipe C — 3D Game (Depth Buffer, Reverse-Z, Indexed Meshes, Materials)
1. **Create depth buffer** matching swapchain extent (recreate when `plat.resized` changes `plat.width`/`plat.height`):
   ```c
   ImageView depth_view;
   Image depth = create_image(&ctx, &(ImageDesc){
       .width = plat.width, .height = plat.height,
       .format = FORMAT_D32_SFLOAT,
       .usage = IMAGE_USAGE_DEPTH_ATTACHMENT,
   }, &depth_view);
   ```
2. **Upload mesh once** into `MEM_DEVICE_LOCAL`:
   - Vertex buffer: `BUFFER_USAGE_SHADER_DEVICE_ADDRESS | BUFFER_USAGE_STORAGE | BUFFER_USAGE_TRANSFER_DST`
   - Index buffer: `BUFFER_USAGE_INDEX | BUFFER_USAGE_TRANSFER_DST`
3. **Create pipeline** with `.depth_format = FORMAT_D32_SFLOAT`.
4. **Render pass** with reverse-Z clear (`depth_clear = 0.0f`, `load = LOAD_OP_CLEAR`, `store = STORE_OP_STORE`):
   ```c
   PassDesc pass = {
       .num_colors = 1,
       .colors[0] = { .view = view, .load = LOAD_OP_CLEAR, .clear = { 0.05f, 0.07f, 0.1f, 1.0f } },
       .depth = { .view = depth_view, .load = LOAD_OP_CLEAR, .depth_clear = 0.0f },
   };
   pass_begin(cmd, &pass);
   cmd_bind_frame_uniform(cmd, camera_ubo);
   cmd_bind_pipeline(cmd, pbr_pipe);
   cmd_bind_index_buffer(cmd, mesh.ib, 0, INDEX_TYPE_UINT32);
   // Push 64-bit BDA pointers + material index per draw (zero descriptor binds!)
   cmd_push_constants(cmd, 0, &draw_pc, sizeof(draw_pc));
   cmd_draw_indexed(cmd, mesh.index_count, instance_count, 0, 0, 0);
   pass_end(cmd);
   ```
5. Use `create_shader` + `create_pipeline` with `COMPARE_GREATER` (already the default in `DrawState`). For transparent geometry, draw back-to-front with `depth_write_off = 1` and `blend[0] = blend_preset(BLEND_ALPHA)`.

### Recipe D — Multi-Pass Post-Processing / Deferred / Shadows
Chain passes explicitly with `cmd_barrier`:
1. **Shadow / G-buffer pass:** render into offscreen `ImageView`s with `final_layout = LAYOUT_SHADER_READ_ONLY_OPTIMAL`.
   - `pass_end` automatically transitions attachments to `final_layout` and updates the hybrid layout mirror.
2. **Lighting / post pass:** if reading an image you just wrote, either rely on `pass_end`'s transition or issue an explicit `cmd_barrier` for exact stage/access control (`STAGE_COLOR_ATTACHMENT_OUTPUT` / `ACCESS_COLOR_ATTACHMENT_WRITE` → `STAGE_FRAGMENT_SHADER` / `ACCESS_SHADER_SAMPLED_READ`).
3. **Final pass:** render to `back_view` from `frame_begin` (default `final_layout` for swapchain is `LAYOUT_PRESENT_SRC_KHR`).

### Recipe E — GPU-Driven Rendering (Compute Cull + Indirect Draw)
```c
// Outside pass: compute frustum/occlusion culling writes indirect cmds + count_buf
cmd_bind_pipeline(cmd, cull_pipe);
cmd_push_constants(cmd, 0, &cull_pc, sizeof(cull_pc));
cmd_dispatch(cmd, (num_objects + 63) / 64, 1, 1);

cmd_barrier(cmd, &(BarrierDesc){
    .num_buffer_barriers = 2,
    .buffers = (BufferBarrier[]){
        { .buf = indirect_buf, .src_stage = STAGE_COMPUTE_SHADER, .src_access = ACCESS_SHADER_WRITE,
          .dst_stage = STAGE_DRAW_INDIRECT, .dst_access = ACCESS_INDIRECT_COMMAND_READ },
        { .buf = count_buf,    .src_stage = STAGE_COMPUTE_SHADER, .src_access = ACCESS_SHADER_WRITE,
          .dst_stage = STAGE_DRAW_INDIRECT, .dst_access = ACCESS_INDIRECT_COMMAND_READ },
    },
});

pass_begin(cmd, &main_pass);
cmd_bind_frame_uniform(cmd, camera_ubo);
cmd_bind_pipeline(cmd, mesh_pipe);
cmd_bind_index_buffer(cmd, mega_ib, 0, INDEX_TYPE_UINT32);
cmd_draw_indexed_indirect_count(cmd, indirect_buf, 0, count_buf, 0, MAX_DRAWS, sizeof(VkDrawIndexedIndirectCommand));
pass_end(cmd);
```
> All indirect & MDI features (`multiDrawIndirect`, `drawIndirectFirstInstance`, `shaderDrawParameters`, `shaderInt64`, `scalarBlockLayout`) are **required by default** in `MU_VK_FEATURES_REQUIRED_DEFAULT`.

### Recipe F — Live Shader Reload & Pipeline Cache
- **Hot reload:** compile new SPIR-V, call `Shader next = create_shader(&ctx, &new_desc);`, then `pipeline_reload(&ctx, pipe, next);`. The old `VkPipeline` retires safely on the timeline clock — no stutter, no `vkDeviceWaitIdle`.
- **Fast startup:** on shutdown, export binary cache via `pipeline_cache_export(&ctx, buf, &size)` and save with `mu_files_write_atomic`; on next boot, pass it into `CtxDesc.pipeline_cache_data` / `pipeline_cache_size_bytes`.

### Recipe G — GPU Profiling with Timestamp Queries
```c
QueryPool qp = create_query_pool(&ctx, 2, "frame_ts");
// Inside frame (reset outside pass):
cmd_reset_queries(cmd, qp, 0, 2);
cmd_write_timestamp(cmd, qp, 0, STAGE_ALL_COMMANDS);
// ... passes ...
cmd_write_timestamp(cmd, qp, 1, STAGE_ALL_COMMANDS);

// A few frames later (non-blocking):
uint64_t ticks[2];
if (query_pool_read(&ctx, qp, 0, 2, ticks, false) == STATUS_OK) {
    double ms = (double)(ticks[1] - ticks[0]) * ctx.device.properties.limits.timestampPeriod * 1e-6;
}
```

### Recipe H — Input & Game Feel (`MuInputState`)
`poll_platform(&plat)` updates `plat.input` every frame before returning:
- Continuous movement: `mu_input_key_down(&plat.input, MU_KEY_W)`
- One-shot actions (jump, restart, pause): `mu_input_key_pressed(&plat.input, MU_KEY_R)` (captures taps even shorter than one frame!)
- Mouse: `plat.input.mouse_x`, `mouse_y`, `mouse_dx`, `mouse_dy`, `wheel_y`, `mu_input_mouse_down(&plat.input, MU_MOUSE_LEFT)`
- Frame delta: `plat.input.dt` (clamped by `mu_input_frame_begin` so alt-tab never teleports your physics!)
- Focus loss: automatically drops held keys via `mu_input_focus_lost` so characters never get stuck walking.

---

## 6. Rules & Pitfalls Checklist

1. **Always check `ctx.hot.frame_status != STATUS_OK` once after setup** before entering the loop.
2. **Always check `if (!cmd)` after `frame_begin`** — minimized windows legitimately return `NULL` with `frame_status == STATUS_OK`.
3. **Never write `MEM_HOST_UPLOAD` memory shared across frames without `frame_slot` slicing.**
4. **Keep UBO pushes `<= 16 KiB`; put big arrays in BDA buffers.**
5. **Respect winding:** CCW in Y-up NDC for default `FRONT_CCW` + `CULL_BACK` + negative-Y viewport.
6. **Reverse-Z defaults:** depth clear `0.0f` and `COMPARE_GREATER`. Set both explicitly if using forward-Z.
7. **Transfers, compute dispatches, query resets, and `cmd_upload_image` must be outside `pass_begin`…`pass_end`** (debug-asserted).
8. **Recreate offscreen depth/G-buffer images when `plat.resized` triggers** — swapchain auto-heals, your own offscreen attachments follow your game's dimensions.
9. **Build with `enable_validation = true` while developing** — `mu_vk` logs every Vulkan warning/error straight to `stderr`.
10. **Reuse `mu_lib`:** `mu_files_read_all` for loading assets/SPIR-V, `mu_input_*` for controls, `mu_handle_pool` / `mu_deferred_free` / `mu_id_pool` for your own engine registries.

---

## 7. Quick Reference: Current Implementation Boundaries

So you know exactly what is battle-tested today vs ready-but-unexercised:
- **Verified live with `VK_LAYER_KHRONOS_validation`:** `init_platform`/`poll_platform`/`shutdown_platform` + `MuInputState`, `init_ctx_platform`/`shutdown_ctx` (auto-reap), `create_swapchain`/`swapchain_resize`, `create_shader`, `create_pipeline` (`BLEND_ALPHA`), `create_buffer` (`MEM_HOST_UPLOAD` + BDA), `buffer_map`/`buffer_address`, `uniform_push`/`cmd_bind_frame_uniform` (`set 1` dynamic UBO), `cmd_push_constants`, `frame_begin`/`frame_end`, `pass_begin`/`pass_end`, `cmd_bind_pipeline`, `cmd_draw`.
- **Implemented & compiled (`-Wall -Wextra -Werror`), not yet runtime-tested:** bindless textures/samplers (`create_image`, `create_image_view`, `image_upload`, `staging_alloc`, `*_staged`, `sampler_bind`, `bindless_flush`), compute pipelines/dispatches, `pipeline_reload`, `pipeline_cache_export`, `cmd_barrier` multi-barrier batches, transfers (`copy`/`blit`/`fill`/`clear`), and `query_pool` timestamps.
- **Current intentional v1 limits:** single-threaded recording (`g_active_pass_transitions` is TU-local), single graphics+compute queue, `max_barriers` per `cmd_barrier` call = `64` (`kMaxBarrierBatch`), `frame_ubo` window = `16 KiB` (`kFrameUboWindowBytes`).
- **Build note:** `mu_vk_impl.cpp` compiles as **C++17** (required by latest VMA for `std::aligned_alloc`); your game and `mu_platform_glfw.c` compile cleanly as **C11** (or C++).
