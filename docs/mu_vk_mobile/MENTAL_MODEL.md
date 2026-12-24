# The Mental Model of `mu_vk_mobile`
### *How to think about mobile TBDR GPUs, why every API choice exists, and how to build any kind of game (developing on desktop, shipping on Android)*

---

## 0. Start Here: The One-Sentence Mental Model

> **On desktop, VRAM is a giant fast desk and the GPU reads/writes it freely.  
> On mobile, DRAM is a distant warehouse across a narrow dirt road—and every frame is a battle to keep your pixels inside the tiny, blazing-fast on-chip tile cache until the very end of the frame.**

Almost every difference between desktop `mu_vk` and mobile `mu_vk_mobile` flows directly from that single physical fact.

```mermaid
flowchart LR
    subgraph IMR["Desktop GPU (Immediate Mode / IMR)"]
        D1["Draw Tri 1"] --> D2["Write Color/Depth to VRAM"]
        D2 --> D3["Draw Tri 2"] --> D4["Read/Write VRAM"]
        D4 --> D5["Post-FX"] --> D6["Read/Write VRAM"]
    end
    subgraph TBDR["Mobile GPU (Tile-Based Deferred / TBDR)"]
        M1["Bin All Vertices<br/>(Position Only)"] --> M2["Split Screen into<br/>16x16 / 32x32 Tiles"]
        M2 --> M3["Load Tile ONCE<br/>(or Clear for FREE)"]
        M3 --> M4["Run Subpass 0 + 1<br/>in On-Chip SRAM"]
        M4 --> M5["Store Final Color<br/>ONCE to DRAM"]
    end
```

On a **Mali-G57 MC2** (the real GPU this renderer is already verified on), **Adreno**, or **PowerVR**:
- **Writing a 1080p RGBA8 + Depth buffer to DRAM** costs **tens of milliwatts** and stalls the memory bus.
- **Clearing an attachment (`LOAD_OP_CLEAR`)** costs **almost zero** (just writes a register for the tile buffer).
- **Discarding a transient buffer (`STORE_OP_DONT_CARE`)** costs **literally zero** (the tile is simply dropped when the GPU moves to the next tile—it never leaves SRAM).
- **Reading the previous subpass at the same pixel (`subpassLoad`)** is a **single on-chip register/SRAM read**, not a texture fetch from DRAM.

`mu_vk_mobile` is designed so the **easiest, shortest path in the API is automatically the fastest path on mobile silicon**.

---

## 1. The 5-Object Mental Model

When you write a game with `mu_vk_mobile`, you only hold **5 concepts** in your head:

```mermaid
flowchart TD
    CTX["Ctx (stack/static, owns Vulkan + VMA + mu_lib pools)"]
    CTX --> FS["FrameSlot x2 (ring-buffered per frame-in-flight)<br/>fence + cmd_main + cmd_upload + transient desc_pool<br/>+ 128 KB UBO / 4 MB VBO / 8 MB Staging rings"]
    CTX --> PASS["Pass + Fb (hash-cached via mu_swiss_map)<br/>Describes TBDR tiles, subpasses & attachments"]
    CTX --> SET["Descriptors: Option A + D (1 global VkPipelineLayout)<br/>set 0: Frame | set 1: Material/Pass/Input | set 2: Draw-Dyn<br/>+ 128 B push constants"]
    CTX --> PIPE["Pipe (precompiled at load via pipe_warm)<br/>Zero runtime shader compilation / hitches"]
    FS --> CMD["Cmd (static inline CmdFnTable dispatch)<br/>Zero-branch hot recording loop"]
```

1. **`Ctx`** — One transparent struct (stack or `static`). Owns Vulkan 1.1 device, single graphics+compute queue, VMA allocator, `VkPipelineCache`, all `mu_handle_pool` registries, `mu_swiss_map` caches, and `mu_deferred_free` delete queue.
2. **`FrameSlot` (×2 default)** — Two alternating timelines (`MU_VKM_FRAMES_IN_FLIGHT = 2`). While the GPU renders frame `N`, the CPU records frame `N+1`. Each slot owns its own fence, command buffers (`cmd_upload` + `cmd_main`), transient descriptor pool, and persistently mapped linear bump rings (UBO, vertex, staging).
3. **`Pass` + `Fb`** — Your contract with the TBDR tile hardware. `Pass` describes *what* attachments exist, *how* they load/store, and *which* subpasses read/write them on-chip. `Fb` binds concrete `ImgView`s to a `Pass` at a `(w, h)` size. Both are deduplicated by hash (`pass_get` / `fb_get`).
4. **`Set` (Option A + D) + Push Constants** — Your data wiring into shaders. Every standard graphics pipeline shares **one global `VkPipelineLayout`**, so switching shaders never blows away bound sets.
5. **`Pipe`** — Precompiled immutable GPU state (`vs`, `fs`, `vertex_layout`, `blend`, `depth`, `cull`, `pass`, `subpass`). Compiled once at load via `pipe_create` / `pipe_warm`. Binding it is a single lookup with `last_pipe` dedup.

---

## 2. *Why* Every Single Choice Is the Way It Is

### 2.1 Why Vulkan 1.1 (instead of 1.3 like desktop `mu_vk`)?
- **Reality:** Android 11 (`minSdk 30`) guarantees **Vulkan 1.1** universally across Mali, Adreno, and PowerVR budget/mid-range phones. Vulkan 1.2/1.3 features (dynamic rendering, timeline semaphores, descriptor indexing / bindless, BDA) are either absent, emulated, or buggy on huge chunks of real indie-game devices.
- **Consequence:**
  - No `timeline semaphores` → we use **`VkFence` per `FrameSlot` + a CPU-tracked monotonic `next_seq` / `completed_seq` clock** driving `mu_deferred_free`. Same semantics, zero extension risk.
  - No `dynamic rendering` → we use **explicit `VkRenderPass` + subpasses**, which is *actually better* for TBDR anyway because subpass merging and `subpassLoad` are native to Vulkan 1.1!
  - No `bindless` → we use **bindful Option A + D**.

### 2.2 Why a Single Graphics+Compute Queue & No Hidden Mutexes?
- **Reality:** Most mobile SoCs either expose one real hardware queue or time-slice multiple queues over the same shader cores. Cross-queue barriers add ownership-transfer bugs and overhead for almost zero gain on small indie games.
- **Consequence:** `Ctx` is externally synchronized. Zero locks in the hot path, zero queue-family ownership barriers, deterministic frame behavior. If you load assets on a worker thread, decode pixels/meshes/SPIR-V off-thread and hand raw bytes to the main thread for `buf_upload` / `img_upload_2d`.

### 2.3 Why Explicit `VkRenderPass` + Subpasses + `MEM_LAZY_GPU`?
- **The TBDR Law:** If you render your scene into an offscreen image in Pass A, end the pass, and sample it in Pass B for tonemap/bloom/hit-flash, **the GPU dumps the entire image to DRAM and reads it back**.
- **With Subpasses:**
  1. Attach scene color (and depth) with `MEM_LAZY_GPU` + `IMG_TRANSIENT`.
  2. Set `load_op = LOAD_OP_CLEAR` (or `LOAD_OP_DONT_CARE`) and `store_op = STORE_OP_DONT_CARE`.
  3. Add one `SubpassDepDesc` with `VK_DEPENDENCY_BY_REGION_BIT`.
  4. In Subpass 1, read scene color via `subpassInput` (`subpassLoad`).
  - **On Mali/Adreno:** `LAZILY_ALLOCATED` memory often **doesn't even back the image with real DRAM pages**! Both Subpass 0 and Subpass 1 execute inside on-chip tile SRAM.
  - **On Desktop / Lavapipe (where `lazy_mem=0`):** `img_create` silently falls back to `VMA_MEMORY_USAGE_GPU_ONLY`, so your exact same game code runs with zero `#ifdef`s.

> **Never use `LOAD_OP_LOAD` on mobile unless you truly need yesterday's pixels.** Even a tiny transparent overlay pass that accidentally sets `LOAD_OP_LOAD` forces a full-screen DRAM read into tile SRAM.

### 2.4 Why Descriptors **Option A + D**?
Every game uses the exact same shader contract defined in `shaders/mu_vk_mobile_common.glsl`:

| Set | Macro | Allocation | Lifetime | What Lives Here |
|---|---|---|---|---|
| `0` | `MU_SET_FRAME` | `desc_alloc_persist` | Whole game / level | `FrameUBO` (`b0`), shadow map (`b1`), global env/LUT (`b2`, `b3`) |
| `1` | `MU_SET_MATERIAL` | `desc_alloc_persist` **OR** `desc_alloc_frame` | Asset lifetime **OR** 1 frame | Albedo (`b0`), normal (`b1`), rough/metal (`b2`), aux (`b3`), `MatUBO` (`b4`), `subpassInput` (`b5`, `b6`) |
| `2` | `MU_SET_DRAW` | Owned by `FrameSlot` | Automatic | Dynamic UBO offset into `rings.ubo` (`cmd_bind_draw_ubo`) |
| `3` | *(unreserved)* | — | — | Kept free below Vulkan 1.1 mobile min `maxBoundDescriptorSets = 4` |
| Push | `MU_VKM_PUSH_BYTES` | Inline CB | 1 draw | 128 B (model matrix/tint/flags/exposure) |

**Why this beats the alternatives for many small indie games:**
- **One global `VkPipelineLayout`:** Switching from `hero_pipe` → `enemy_pipe` → `tonemap_pipe` → `ui_pipe` **never invalidates `set 0`**. You bind `frame_set` once at the start of the pass and forget about it.
- **Persistent (`A`) for materials:** Static textures/material UBOs are written **once at load time**. Zero `vkUpdateDescriptorSets` during normal draws.
- **Transient (`D`) for one-off passes:** Need a quick tonemap `subpassInput`, hit-flash, or blur pass? Call `desc_alloc_frame(&ctx, DESC_SET_MATERIAL)`, write it, bind it, forget it. When that `FrameSlot`'s fence finishes, `vkResetDescriptorPool` wipes all transient sets in **O(1)**—zero manual frees, zero descriptor update-while-pending hazards on Vulkan 1.1!
- **Why `cmd_push` always passes `VERTEX | FRAGMENT`:** Because the shared `VkPipelineLayout` declares one `VkPushConstantRange` covering both stages (`0..128 B`). Passing only one stage violates `VUID-vkCmdPushConstants-offset-01796`. Passing both satisfies the spec unconditionally with **zero branches**.
- **Why each `FrameSlot` owns its own `draw_vk_set`:** Because `slot->ubo.buf` is a separate `VkBuffer` per frame-in-flight so the CPU never overwrites UBOs the GPU is still reading. Updating `c->draw_vk_set = g_frame_draw_sets[fi]` in `frame_begin` eliminates per-frame descriptor writes completely.

### 2.5 Why Hardware Vertex/Index Input (and Optional SSBO Pulling)?
- **Desktop `mu_vk`** pulls vertices from SSBO/BDA everywhere—great on desktop immediate-mode caches.
- **Mobile TBDR GPUs** split vertex shading into a **binning pass** (position only, before rasterizing any tile) and a **shading pass**. Hardware `VkVertexInputAttributeDescription` lets Mali/Adreno hardware skip unused attributes during binning and optimize vertex fetch natively.
- **Escape hatch:** `VERTEX_LAYOUT_NONE` lets fullscreen triangles (`gl_VertexIndex`) and SSBO-pulled custom effects work with zero vertex buffer at all.

### 2.6 Why 2 Frames-in-Flight + Linear Bump Rings?
- **Desktop defaults to 3 frames-in-flight** for maximum throughput; **mobile defaults to 2** (`MU_VKM_FRAMES_IN_FLIGHT = 2`) for:
  1. **Lower touch-to-photon latency** (crucial on 60 Hz mobile games!).
  2. **Half the ring VRAM** (default per slot: **128 KB UBO / 4 MB VBO / 8 MB staging** = ~24 MB total instead of ~36 MB+ on desktop).
- **Why linear bump rings (`ubo_ring_alloc`, `vbo_ring_alloc`, `staging_alloc`)?**
  - Zero `vkMapMemory`/`vkUnmapMemory` per frame (mapped once at init).
  - Zero allocator fragmentation or lock overhead (`head = align_up(head, align) + size`).
  - Whole ring resets to `head = 0` after the frame's `VkFence` signals.
- **Why a separate `cmd_upload` prologue CB?**
  - You can call `buf_upload` or `img_upload_2d` at *any* time during the frame (even mid-render-pass!).
  - On `frame_end`, if `slot->upload_open`, `mu_vk_mobile` submits `[cmd_upload, cmd_main]` together in **one single `vkQueueSubmit`**—zero extra semaphore, zero extra fence, uploads guaranteed visible before Pass 0 even begins.

### 2.7 Why Fence-Gated Deferred Destruction?
If you destroy a `Buf`, `Img`, `ImgView`, `Pipe`, or persistent `Set` right after calling `draw_indexed`, the GPU hasn't executed that draw yet—immediate destruction causes GPU hangs/corruption or forces a full `vkDeviceWaitIdle` stall.
- `buf_destroy` / `img_destroy` / `img_view_destroy` / `pipe_destroy` / `desc_free_persist`:
  1. Immediately free the **generational handle** in `mu_handle_pool` (so stale caller uses fail loudly in debug—ABA-safe via generation counter + FIFO quarantine!).
  2. Push the raw Vulkan handles + VMA alloc into `mu_deferred_free` keyed by `c->next_seq + 1`.
  3. On a later `frame_begin`, once `slot->fence` proves the GPU passed that `seq`, `mu_deferred_free_reap` destroys everything in O(k) with **zero stalls**.

### 2.8 Why Precompiled `Pipe` + `pipe_warm` + `VkPipelineCache`?
- Compiling a shader pipeline on a phone CPU can take **5–80 ms**. Doing that lazily on the first explosion = visible frame stutter.
- `pipe_warm` builds every pipeline variant once during loading.
- `pipeline_cache_save` / `pipeline_cache_load` persists compiled driver microcode in a **`mu_save` container guarded by CRC32C**, plus `(vendor_id, device_id, api_version, pipelineCacheUUID)` validation. If the file is corrupt or the user updated their OS/GPU driver, it rejects cleanly and rebuilds an empty cache—never crashes.

### 2.9 Why `static inline` `CmdFnTable` Dispatch & Transparent `Ctx`?
- Calls like `cmd_bind_pipe`, `cmd_push`, `draw_indexed`, `pass_begin` compile down to direct function-pointer jumps inside your `.c` file—**zero wrapper function call overhead**, **zero `-lvulkan` link dependency** (volk-compatible), and **zero branches in release** (all invariants are `MU_ASSERT`s stripped in release).
- **Zero-collision separation:** `mu_vk_mobile_2d.h` stays optional so games that don't need a 2D sprite batcher pay zero code/state cost.

### 2.10 Why VMA (C++) Behind an `extern "C"` Header?
- Writing a rock-solid Vulkan memory allocator that handles `LAZILY_ALLOCATED` fallback, alignment quirks across Mali/Adreno/Intel/NVIDIA, and sub-allocation defragmentation takes months.
- Compiling `mu_vk_mobile_impl.cpp` as C++17 gives us battle-tested VMA while **every game stays pure, simple C11** including `mu_vk_mobile.h`.

### 2.11 Why Android Surface Pre-Rotation & `swapchain_detach`?
- Android phones rotate physically (portrait ↔ landscape). If you ignore `surface_caps.currentTransform` and ask the OS compositor to rotate your swapchain, Android performs a **full-screen extra blit every single frame**—burning battery and adding latency.
- `mu_vk_mobile` creates the swapchain at the native `currentTransform` and gives you `pre_rotate_mat4(ctx.swap_transform, mat)` so you multiply it into your projection matrix once per frame (**zero blit cost**).
- When the user presses Home (`APP_CMD_TERM_WINDOW`), `swapchain_detach` cleanly tears down *only* the swapchain, swapchain `ImgView`s, and swapchain-referencing `Fb`s—**keeping all `Pipe`s, `Pass`es, textures, meshes, and game state warm in memory**. Returning to the game (`APP_CMD_INIT_WINDOW`) is instant.

### 2.12 How `external/mu_lib` Powers Everything

| Subsystem | `mu_lib` Primitive | Why It Fits |
|---|---|---|
| Handle tables (`Buf`, `Img`, `ImgView`, `Sampler`, `Pass`, `Fb`, `Pipe`, `Set`) | `mu_handle_pool.h` | Dense contiguous storage + 64-bit `(slot, gen)` ABA-safe handles + FIFO quarantine |
| `Pass`, `Fb`, `Sampler` caches | `mu_swiss_map.h` | SIMD-accelerated 64-bit hash map; O(1) lookup, zero re-creation |
| GPU object retirement | `mu_deferred_free.h` | Monotonic circular queue (`reap(completed_seq)`) — zero per-frame sorting or scanning |
| Per-frame CPU scratch | `mu_frame_allocator.h` | One linear `mu_frame_arena` per `FrameSlot`, reset on fence wait — zero frame `malloc` |
| Pipeline cache persistence | `mu_save.h` | Versioned chunk format + hardware/SW CRC32C integrity check |
| Input seam | `mu_input.h` | Identical `MuInputState` struct as desktop `mu_vk` |

---

## 3. Desktop Development Workflow ("Build on Desktop, Ship on Mobile")

Because `mu_vk_mobile` runs cleanly on **Linux desktop Vulkan (Intel/AMD/NVIDIA/lavapipe)** AND **Android arm64-v8a (Mali/Adreno)** through the exact same `mu_platform_mobile.h` seam, your day-to-day workflow is ultra-fast:

1. **Daily coding (desktop, <1 s turnaround):**
   - Compile with `-Wall -Wextra -Werror` and link `mu_platform_headless.c` (or a thin desktop surface runner).
   - Enable `cd.enable_validation = true` → **full `VK_LAYER_KHRONOS_validation`** catches every barrier, layout, push-range, and lifetime bug instantly.
2. **Real device check (push in seconds):**
   - Cross-compile with NDK `aarch64-linux-android30-clang` / `clang++` (or package with `mu_platform_android_game.c` for GameActivity APK).
   - Verify on actual Mali/Adreno silicon.

### The 3 Things Desktop Will *Lie* to You About
| Trap | On Desktop | On Mobile (Real Device) |
|---|---|---|
| **`MEM_LAZY_GPU` / `STORE_OP_DONT_CARE`** | `lazy_mem=0`; desktop GPUs silently allocate real VRAM and hide wasted bandwidth. | `lazy_mem=1` (verified on Mali-G57 MC2!); forgetting `STORE_OP_DONT_CARE` or using `LOAD_OP_LOAD` silently tanks FPS & heats the phone. |
| **Validation layer availability** | Usually installed (`validation=1`). | Often absent (`validation=0`) on stock phones unless you bundle `libVkLayer_khronos_validation.so` in debug APKs. |
| **Pre-rotation & suspend/resume** | Windows rarely rotate or destroy surfaces mid-game. | Phones fire `APP_CMD_TERM_WINDOW` on every phone call/tab-switch and report `PRE_TRANSFORM_90`/`270` in landscape. |

> **Golden rule:** Always test **logic & Vulkan spec legality** on desktop with validation ON, and test **performance, `lazy_mem=1`, rotation, and lifecycle** on a connected phone.

---

## 4. How to Build *Any* Kind of Game with `mu_vk_mobile`

Below are copy-pasteable architectural recipes using the exact `mu_vk_mobile` API.

### 4.1 2D Games (Platformer, Roguelike, Bullet Hell, Visual Novel)
Use the optional [mu_vk_mobile_2d.h](file:///home/lk/newrenderer/mu_vk_mobile/mu_vk_mobile_2d.h) batcher—draws thousands of sprites in 1–2 draw calls with zero heap allocations:
- **Pass:** 1 single-subpass `Pass` targeting swapchain (`LOAD_OP_CLEAR`, `STORE_OP_STORE`).
- **Pipeline:** `VERTEX_LAYOUT_POS2_UV2_COL4`, `BLEND_ALPHA` (or `BLEND_PREMUL`), `CULL_NONE`, `depth_test = false`.
- **Frame loop:**
```c
batch2d_init(&batch, &ctx, 2048); /* once at load */

/* each frame inside pass_begin..pass_end: */
cmd_bind_set(&ctx.cmd, MU_SET_FRAME, frame_set);   /* ortho proj in FrameUBO */
batch2d_begin(&batch, sprite_pipe, atlas_set);
for (uint32_t i = 0; i < entity_count; ++i) {
    batch2d_quad(&batch, e[i].x, e[i].y, e[i].w, e[i].h,
                 e[i].u0, e[i].v0, e[i].u1, e[i].v1, e[i].rgba);
}
batch2d_set_material(&batch, ui_font_atlas_set);   /* auto-flushes only when atlas changes */
batch2d_rect(&batch, 16, 16, 200, 20, 0xFF44CC44u);
batch2d_end(&batch);
```
- **Why fast on mobile:** Single 16-bit static index buffer, vertices stream straight into mapped `rings.vertex`, zero `VkBuffer` churn, tiny 20 B vertex = fast TBDR binning.

### 4.2 Forward Stylized 3D Games (Low-Poly, Third-Person, Racing, FPS)
- **Pass:** 1 subpass with **color (swapchain)** + **depth (`FORMAT_D24_UNORM_S8_UINT` or `FORMAT_D16_UNORM`, `MEM_LAZY_GPU`, `IMG_TRANSIENT`, `LOAD_OP_CLEAR`, `STORE_OP_DONT_CARE`)**.
  - *Tip:* Prefer `FORMAT_D16_UNORM` on mobile if your near/far ratio allows it—half the tile SRAM & bandwidth!
- **Pipeline:** `VERTEX_LAYOUT_POS3_NORM3_UV2`, `CULL_BACK`, `depth_test = true`, `depth_write = true`.
- **Sets:**
  - `set 0`: `frame_set` (camera `viewProj`, sun direction, shadow map if any).
  - `set 1`: `material.set` (albedo, normal, `MatUBO`). **Sort meshes by material** to minimize `set 1` binds!
  - `set 2`: `ubo_ring_write` + `cmd_bind_draw_ubo` for per-object matrices/bones.
  - `cmd_push`: tiny per-draw flags/hit-flash/tint (up to 128 B).
```c
cmd_bind_pipe(&ctx.cmd, mesh_pipe);
cmd_bind_set(&ctx.cmd, MU_SET_FRAME, frame_set);
cmd_bind_set(&ctx.cmd, MU_SET_MATERIAL, mat_set);
for (uint32_t i = 0; i < mesh_count; ++i) {
    uint32_t off = ubo_ring_write(&ctx, &draws[i], sizeof(DrawUBO));
    cmd_bind_draw_ubo(&ctx.cmd, off);
    cmd_push(&ctx.cmd, &pcs[i], sizeof(PC));
    cmd_bind_vb(&ctx.cmd, 0u, meshes[i].vb, 0u);
    cmd_bind_ib(&ctx.cmd, meshes[i].ib, 0u, INDEX_U16);
    draw_indexed(&ctx.cmd, meshes[i].idx_count, 1u, 0u, 0, 0u);
}
```

### 4.3 Multi-Subpass TBDR Post-FX (Tonemap, Hit-Flash, Color Grading, Deferred-Lite)
Keep it **inside one `Pass`** so intermediate buffers stay in SRAM:
- **Attachment 0:** Scene color (`FORMAT_R16G16B16A16_SFLOAT` or `R8G8B8A8_UNORM`, `IMG_COLOR_ATT | IMG_INPUT_ATT | IMG_TRANSIENT`, `MEM_LAZY_GPU`, `LOAD_OP_CLEAR`, `STORE_OP_DONT_CARE`).
- **Attachment 1:** Depth (`MEM_LAZY_GPU`, `STORE_OP_DONT_CARE`).
- **Attachment 2:** Swapchain output (`LOAD_OP_DONT_CARE`, `STORE_OP_STORE`).
- **Dependency:** `0 → 1` with `VK_DEPENDENCY_BY_REGION_BIT`.
- **Subpass 0:** Render 3D/2D scene into Att 0 + Att 1.
- **Subpass 1:** `pass_next_subpass`, bind `tonemap_pipe` (`VERTEX_LAYOUT_NONE`), allocate transient set with `desc_alloc_frame`, call `desc_write_input(&ctx, s, MU_BIND_MAT_INPUT0, v_scene)`, push `{exposure, flash}`, `draw_n(&ctx.cmd, 3)`.
- *(This exact pattern is already verified pixel-for-pixel in [test_headless.c](file:///home/lk/newrenderer/mu_vk_mobile/tests/test_headless.c) on both Intel UHD and Mali-G57 MC2!)*

### 4.4 HUD, UI & Text Overlays
Draw UI **in the final subpass**, *after* tonemap/post-FX, directly into the swapchain attachment:
- Why? Crisp sRGB UI untouched by bloom/exposure, and **no extra render pass**!
- Upload font atlas once via `img_upload_2d` (for live dynamic textures like spectrograms/minimaps, re-upload via `img_upload_2d` at the top of the frame).
- Use `Batch2D` with `BLEND_ALPHA` and `depth_test = false`.

### 4.5 Particles, Trails & Ribbons
- Pre-create zero persistent vertex buffers!
- Every frame, write active particles into `vbo_ring_alloc` (or `Batch2D`), bind `BLEND_ADD` pipeline (`depth_test = true`, `depth_write = false`).
- Keep particle overdraw tight on mobile—**overdraw kills mobile fill-rate far faster than triangle count**.

### 4.6 Fullscreen Shaders, Procedural Skies & Menu Backgrounds
- Use `VERTEX_LAYOUT_NONE` and a 3-vertex fullscreen triangle (`gl_VertexIndex`):
```glsl
vec2 pos = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
gl_Position = vec4(pos * 2.0 - 1.0, 0.0, 1.0);
```
- Call `draw_n(&ctx.cmd, 3)`—no vertex buffer, no index buffer, zero wasted quad diagonal overdraw!

### 4.7 When to Use Desktop `mu_vk/` Instead of `mu_vk_mobile/`
Pick the right tool cleanly:
- **Use `mu_vk_mobile/`** when: targeting Android (or cross-platform indie 2D/stylized 3D games), shipping on Vulkan 1.1 hardware, wanting lowest boilerplate and automatic TBDR friendliness.
- **Use desktop `mu_vk/`** when: targeting PC-only Vulkan 1.3 GPUs (RDNA2+/RTX 20+/Arc) that need huge bindless texture heaps (65k SRVs), GPU-driven MDI indirect drawing, BDA pulled geometry, timeline semaphores, or complex multi-pass compute graphs.

---

## 5. Exact Frame Timeline (Start to Finish)

```mermaid
sequenceDiagram
    participant Game as Game Code
    participant Ctx as mu_vk_mobile (CPU)
    participant GPU as Vulkan 1.1 Queue

    Game->>Ctx: frame_begin(&ctx)
    Ctx->>GPU: vkWaitForFences(slot.fence)
    Ctx->>Ctx: reap mu_deferred_free(completed_seq)<br/>reset cmd_pool, transient desc_pool, rings, cpu_arena
    Ctx->>GPU: vkAcquireNextImageKHR (if swapchain attached)
    Game->>Ctx: buf_upload / img_upload_2d (optional; records cmd_upload)
    Game->>Ctx: pass_begin -> cmd_bind_pipe/set -> draw_indexed
    Game->>Ctx: pass_next_subpass -> desc_alloc_frame -> draw_n(3)
    Game->>Ctx: pass_end
    Game->>Ctx: frame_end(&ctx)
    Ctx->>GPU: 1x vkQueueSubmit([cmd_upload?, cmd_main], signal fence)
    Ctx->>GPU: vkQueuePresentKHR (if swapchain attached)
```

---

## 6. Ten Golden Rules (Pin This Next to Your Editor)

1. **Always `LOAD_OP_CLEAR` or `LOAD_OP_DONT_CARE`** — never `LOAD_OP_LOAD` unless unavoidable.
2. **Always `STORE_OP_DONT_CARE` + `MEM_LAZY_GPU`** on depth, MSAA, and intermediate subpass color attachments.
3. **Never write a shader that ignores `mu_vk_mobile_common.glsl`** — keep `set 0 / 1 / 2` identical across every game so materials & post-FX stay reusable.
4. **Warm all pipelines during loading (`pipe_warm`)** and persist the cache on `save_state` / shutdown (`pipeline_cache_save`).
5. **Never call `vkDeviceWaitIdle` during gameplay** — destroy resources freely via `*_destroy`; `mu_deferred_free` handles timing.
6. **Stream dynamic data via `ubo_ring_write` / `vbo_ring_alloc`**, never by creating/destroying `Buf`s each frame.
7. **Sort draws by `Pipe` → `Set 1` (material)** — `cmd_bind_pipe` skips redundant binds automatically.
8. **Use `desc_alloc_frame` for transient/post-FX sets**, `desc_alloc_persist` for static materials.
9. **Apply `pre_rotate_mat4(ctx.swap_transform, proj)`** on Android so rotation costs zero blits.
10. **Validate on desktop (`enable_validation = true`), profile on a real phone** — desktop cannot show you Mali/Adreno DRAM cliffs or `lazy_mem=1` behavior.
