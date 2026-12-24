# Descriptor Set Layout Comparison — Same Small Mobile Indie Game

All three examples implement the **exact same game frame** using our locked `mu_vk_mobile` conventions:
- Unprefixed C API (`Ctx`, `pass_begin`, `cmd_bind_set`, `draw_indexed`, etc.)
- Vulkan 1.1, single graphics+compute queue, 2 frames-in-flight
- 128 B push constants, hardware vertex/index buffers
- Explicit `VkRenderPass` + subpasses (TBDR transient attachments)

**The Game Frame:**
1. **Init:** 1 camera/frame UBO, 1 shadow map, 1 linear sampler, 2 materials (hero + enemy, each with albedo + normal + mat params), 1 post-FX tonemap/flash shader reading a subpass input attachment (`input_attachment`), 1 UI quad shader.
2. **Subpass 0 (Scene):** draw 1 hero + 20 enemies + 1 shadow-receiving ground mesh.
3. **Subpass 1 (Tonemap/Flash):** read Subpass 0 color via TBDR `subpassLoad` (no VRAM round-trip), apply hit-flash + exposure, write swapchain.
4. **Subpass 1 (UI):** draw 10 HUD quads (texture atlas).

---

## Option 1 — `A + optional D` (Recommended)
**3 fixed sets** + optional per-frame reset pool (`desc_alloc_frame`). `set 3` stays free/unreserved.

- `set 0`: **Frame** (FrameUBO, shadow map, common samplers)
- `set 1`: **Material / Pass** (albedo, normal, rough/mat UBO — *or* transient subpass inputs/post-FX textures)
- `set 2`: **Draw** (dynamic UBO/SSBO offset from per-frame ring; zero descriptor alloc)
- **Push constants (128 B):** model matrix/color/flags

### Shaders (GLSL)
```glsl
// scene.frag
layout(set = 0, binding = 0) uniform FrameUBO { mat4 vp; vec4 light_dir; } u_frame;
layout(set = 0, binding = 1) uniform sampler2D t_shadow;
layout(set = 1, binding = 0) uniform sampler2D t_albedo;
layout(set = 1, binding = 1) uniform sampler2D t_normal;
layout(set = 1, binding = 2) uniform MatUBO { vec4 tint; float rough; } u_mat;
layout(set = 2, binding = 0) uniform DrawUBO { mat4 model; } u_draw;
layout(push_constant) uniform PC { uint flags; float hit_flash; } pc;

// tonemap_subpass.frag (no material needed, reuses set 1 via desc_alloc_frame!)
layout(set = 0, binding = 0) uniform FrameUBO { mat4 vp; vec4 light_dir; } u_frame;
layout(input_attachment_index = 0, set = 1, binding = 0) uniform subpassInput u_scene_col;
layout(push_constant) uniform PC { float exposure; float flash; } pc;
```

### Game Init
```c
// Zero VkDescriptorSetLayout boilerplate — layouts are baked into Ctx!
Set frame_set = desc_alloc_persist(&ctx, DESC_SET_FRAME);
desc_write_ubo(frame_set, 0, frame_ubo_buf);
desc_write_img(frame_set, 1, shadow_view, linear_cmp_samp);

Set hero_mat  = desc_alloc_persist(&ctx, DESC_SET_MATERIAL);
desc_write_img(hero_mat,  0, hero_albedo,  linear_samp);
desc_write_img(hero_mat,  1, hero_normal,  linear_samp);
desc_write_ubo(hero_mat,  2, hero_mat_ubo);

Set enemy_mat = desc_alloc_persist(&ctx, DESC_SET_MATERIAL);
desc_write_img(enemy_mat, 0, enemy_albedo, linear_samp);
desc_write_img(enemy_mat, 1, enemy_normal, linear_samp);
desc_write_ubo(enemy_mat, 2, enemy_mat_ubo);

Set ui_set    = desc_alloc_persist(&ctx, DESC_SET_MATERIAL);
desc_write_img(ui_set,    0, ui_atlas,     linear_samp);

// Pipelines share the exact same global PipelineLayout automatically.
Pipe scene_pipe   = pipe_create(&ctx, &(PipeDesc){ .vs = scene_vs, .fs = scene_fs, .pass = rp_main, .subpass = 0, ... });
Pipe tonemap_pipe = pipe_create(&ctx, &(PipeDesc){ .vs = fs_vs,    .fs = tone_fs,  .pass = rp_main, .subpass = 1, ... });
Pipe ui_pipe      = pipe_create(&ctx, &(PipeDesc){ .vs = ui_vs,    .fs = ui_fs,    .pass = rp_main, .subpass = 1, ... });
```

### Game Frame Loop
```c
pass_begin(&ctx, fb_main, rp_main, clears);

// --- Subpass 0: Scene ---
cmd_bind_pipe(&ctx, scene_pipe);
cmd_bind_set(&ctx, 0, frame_set);                 // bound ONCE for entire frame

// Hero
cmd_bind_set(&ctx, 1, hero_mat);
uint32_t off = ubo_ring_write(&ctx, &hero_draw, sizeof(hero_draw));
cmd_bind_set_dyn(&ctx, 2, ctx.draw_set, &off, 1);
cmd_push(&ctx, &hero_pc, sizeof(hero_pc));
draw_indexed(&ctx, hero_mesh.idx_count, 1, 0, 0, 0);

// 20 Enemies (same material! set 1 stays bound)
cmd_bind_set(&ctx, 1, enemy_mat);
for (uint32_t i = 0; i < 20; i++) {
    off = ubo_ring_write(&ctx, &enemy_draws[i], sizeof(DrawUBO));
    cmd_bind_set_dyn(&ctx, 2, ctx.draw_set, &off, 1);
    cmd_push(&ctx, &enemy_pcs[i], sizeof(PC));
    draw_indexed(&ctx, enemy_mesh.idx_count, 1, 0, 0, 0);
}

// --- Subpass 1: Tonemap (TBDR tile-local read) ---
pass_next_subpass(&ctx);
cmd_bind_pipe(&ctx, tonemap_pipe);
// set 0 (frame_set) is STILL valid — same PipelineLayout!
// Transient set auto-reclaimed when this frame's fence completes.
Set tone_in = desc_alloc_frame(&ctx, DESC_SET_MATERIAL);
desc_write_input(&ctx, tone_in, 0, scene_color_view);
cmd_bind_set(&ctx, 1, tone_in);
cmd_push(&ctx, &tone_pc, sizeof(tone_pc));
draw_n(&ctx, 3);

// --- Subpass 1: UI ---
cmd_bind_pipe(&ctx, ui_pipe);
cmd_bind_set(&ctx, 1, ui_set);
draw_indexed(&ctx, ui_quad_count * 6, 1, 0, 0, 0);

pass_end(&ctx);
```

### Trade-offs
- **Best for:** 90% of small 2D / stylized 3D indie games.
- **Gotcha:** If a single shader needs *both* a material (`albedo/normal`) *and* a subpass `input_attachment` simultaneously (e.g. water reading scene depth + water normal map), you either put scene depth in `set 0` (frame) or reserve one binding slot in `set 1` (e.g. binding 4 = `aux_input`). Note: **`set 3` is still completely unused**, so you could even add it later without breaking old shaders.

---

## Option 2 — `B + optional D`
**4 fixed sets** (right at Vulkan 1.1 mobile minimum `maxBoundDescriptorSets = 4`) + optional per-frame reset pool.

- `set 0`: **Frame** (FrameUBO, common samplers)
- `set 1`: **Pass / Lighting** (shadow map, subpass `input_attachment`s, light grid)
- `set 2`: **Material** (albedo, normal, rough/mat UBO)
- `set 3`: **Draw** (dynamic UBO/SSBO offset)

### Shaders (GLSL)
```glsl
// scene.frag
layout(set = 0, binding = 0) uniform FrameUBO { mat4 vp; vec4 light_dir; } u_frame;
layout(set = 1, binding = 0) uniform sampler2D t_shadow;
layout(set = 2, binding = 0) uniform sampler2D t_albedo;
layout(set = 2, binding = 1) uniform sampler2D t_normal;
layout(set = 2, binding = 2) uniform MatUBO { vec4 tint; float rough; } u_mat;
layout(set = 3, binding = 0) uniform DrawUBO { mat4 model; } u_draw;

// water.frag (simultaneously reads scene color/depth AND water material!)
layout(set = 0, binding = 0) uniform FrameUBO u_frame;
layout(input_attachment_index = 0, set = 1, binding = 1) uniform subpassInput u_scene_col;
layout(set = 2, binding = 0) uniform sampler2D t_water_normal;
layout(set = 3, binding = 0) uniform DrawUBO u_draw;
```

### Game Init
```c
Set frame_set = desc_alloc_persist(&ctx, DESC_SET_FRAME);
desc_write_ubo(frame_set, 0, frame_ubo_buf);

Set pass_set  = desc_alloc_persist(&ctx, DESC_SET_PASS);
desc_write_img(pass_set,  0, shadow_view, linear_cmp_samp);

Set hero_mat  = desc_alloc_persist(&ctx, DESC_SET_MATERIAL);
desc_write_img(hero_mat,  0, hero_albedo, linear_samp);
desc_write_img(hero_mat,  1, hero_normal, linear_samp);
desc_write_ubo(hero_mat,  2, hero_mat_ubo);
// (enemy_mat, ui_set identical but using DESC_SET_MATERIAL -> set 2)

// Still one global PipelineLayout — no SetLayoutDesc boilerplate.
Pipe scene_pipe   = pipe_create(&ctx, ...);
Pipe tonemap_pipe = pipe_create(&ctx, ...);
Pipe ui_pipe      = pipe_create(&ctx, ...);
```

### Game Frame Loop
```c
pass_begin(&ctx, fb_main, rp_main, clears);

cmd_bind_pipe(&ctx, scene_pipe);
cmd_bind_set(&ctx, 0, frame_set);
cmd_bind_set(&ctx, 1, pass_set);                  // shadow map (or pass lights)

cmd_bind_set(&ctx, 2, hero_mat);
uint32_t off = ubo_ring_write(&ctx, &hero_draw, sizeof(hero_draw));
cmd_bind_set_dyn(&ctx, 3, ctx.draw_set, &off, 1);
cmd_push(&ctx, &hero_pc, sizeof(hero_pc));
draw_indexed(&ctx, hero_mesh.idx_count, 1, 0, 0, 0);

cmd_bind_set(&ctx, 2, enemy_mat);
for (uint32_t i = 0; i < 20; i++) {
    off = ubo_ring_write(&ctx, &enemy_draws[i], sizeof(DrawUBO));
    cmd_bind_set_dyn(&ctx, 3, ctx.draw_set, &off, 1);
    cmd_push(&ctx, &enemy_pcs[i], sizeof(PC));
    draw_indexed(&ctx, enemy_mesh.idx_count, 1, 0, 0, 0);
}

pass_next_subpass(&ctx);
cmd_bind_pipe(&ctx, tonemap_pipe);
Set tone_pass = desc_alloc_frame(&ctx, DESC_SET_PASS);
desc_write_input(&ctx, tone_pass, 1, scene_color_view);
cmd_bind_set(&ctx, 1, tone_pass);                 // cleaner separation: pass vs material
cmd_push(&ctx, &tone_pc, sizeof(tone_pc));
draw_n(&ctx, 3);

cmd_bind_pipe(&ctx, ui_pipe);
cmd_bind_set(&ctx, 2, ui_set);
draw_indexed(&ctx, ui_quad_count * 6, 1, 0, 0, 0);

pass_end(&ctx);
```

### Trade-offs
- **Best for:** Deferred / multi-subpass / lit 3D games where shaders frequently read **both** pass-level data (shadow/lights/`subpassLoad`) **and** material textures.
- **Gotcha:** Uses all 4 guaranteed mobile sets (`set 0..3`). Zero spare set slot for future expansion on strict Vulkan 1.1 hardware; every simple 2D game still pays mental overhead for `set 2` vs `set 1`.

---

## Option 3 — `C` (Explicit per-pipeline `SetLayoutDesc`)
Every game declares its own exact descriptor layouts; `mu_vk_mobile` deduplicates them with `mu_swiss_map`.

### Shaders (GLSL)
```glsl
// Same shaders, except every game invents its own set/binding numbering:
// scene.frag uses set 0=frame, 1=mat, 2=draw
// tonemap.frag uses set 0=input_attachment (different layout!)
// ui.frag uses set 0=atlas (different layout!)
```

### Game Init
```c
// Must define every layout by hand per game (or build your own shared helper library)
SetLayout l_frame = set_layout_get(&ctx, &(SetLayoutDesc){
    .count = 2,
    .bindings = {
        { 0, DESC_UBO,     STAGE_VERT | STAGE_FRAG },
        { 1, DESC_SAMPLER, STAGE_FRAG },
    },
});
SetLayout l_mat = set_layout_get(&ctx, &(SetLayoutDesc){
    .count = 3,
    .bindings = {
        { 0, DESC_COMBINED_IMG, STAGE_FRAG },
        { 1, DESC_COMBINED_IMG, STAGE_FRAG },
        { 2, DESC_UBO,          STAGE_FRAG },
    },
});
SetLayout l_draw = set_layout_get(&ctx, &(SetLayoutDesc){
    .count = 1,
    .bindings = { { 0, DESC_UBO_DYNAMIC, STAGE_VERT } },
});
SetLayout l_tone = set_layout_get(&ctx, &(SetLayoutDesc){
    .count = 1,
    .bindings = { { 0, DESC_INPUT_ATT, STAGE_FRAG } },
});
SetLayout l_ui = set_layout_get(&ctx, &(SetLayoutDesc){
    .count = 1,
    .bindings = { { 0, DESC_COMBINED_IMG, STAGE_FRAG } },
});

Set frame_set = desc_alloc_persist(&ctx, l_frame);
Set hero_mat  = desc_alloc_persist(&ctx, l_mat);
Set enemy_mat = desc_alloc_persist(&ctx, l_mat);
Set draw_set  = desc_alloc_persist(&ctx, l_draw);
Set ui_set    = desc_alloc_persist(&ctx, l_ui);
// ...desc_write_* calls same as above...

Pipe scene_pipe = pipe_create(&ctx, &(PipeDesc){
    .layouts = { l_frame, l_mat, l_draw }, .layout_count = 3,
    .vs = scene_vs, .fs = scene_fs, .pass = rp_main, .subpass = 0, ...
});
Pipe tonemap_pipe = pipe_create(&ctx, &(PipeDesc){
    .layouts = { l_tone }, .layout_count = 1,
    .vs = fs_vs, .fs = tone_fs, .pass = rp_main, .subpass = 1, ...
});
Pipe ui_pipe = pipe_create(&ctx, &(PipeDesc){
    .layouts = { l_ui }, .layout_count = 1,
    .vs = ui_vs, .fs = ui_fs, .pass = rp_main, .subpass = 1, ...
});
```

### Game Frame Loop
```c
pass_begin(&ctx, fb_main, rp_main, clears);

cmd_bind_pipe(&ctx, scene_pipe);
cmd_bind_set(&ctx, 0, frame_set);
cmd_bind_set(&ctx, 1, hero_mat);
uint32_t off = ubo_ring_write(&ctx, &hero_draw, sizeof(hero_draw));
cmd_bind_set_dyn(&ctx, 2, draw_set, &off, 1);
cmd_push(&ctx, &hero_pc, sizeof(hero_pc));
draw_indexed(&ctx, hero_mesh.idx_count, 1, 0, 0, 0);

cmd_bind_set(&ctx, 1, enemy_mat);
for (uint32_t i = 0; i < 20; i++) {
    off = ubo_ring_write(&ctx, &enemy_draws[i], sizeof(DrawUBO));
    cmd_bind_set_dyn(&ctx, 2, draw_set, &off, 1);
    cmd_push(&ctx, &enemy_pcs[i], sizeof(PC));
    draw_indexed(&ctx, enemy_mesh.idx_count, 1, 0, 0, 0);
}

pass_next_subpass(&ctx);
cmd_bind_pipe(&ctx, tonemap_pipe);
// NOTE: set 0 was l_frame, now it's l_tone (incompatible layout!)
//       Every lower set is invalidated and must be rebound explicitly.
Set tone_in = desc_alloc_frame(&ctx, l_tone);
desc_write_input(&ctx, tone_in, 0, scene_color_view);
cmd_bind_set(&ctx, 0, tone_in);
cmd_push(&ctx, &tone_pc, sizeof(tone_pc));
draw_n(&ctx, 3);

cmd_bind_pipe(&ctx, ui_pipe);
// Layout changed again -> rebind set 0 again.
cmd_bind_set(&ctx, 0, ui_set);
draw_indexed(&ctx, ui_quad_count * 6, 1, 0, 0, 0);

pass_end(&ctx);
```

### Trade-offs
- **Best for:** Highly custom engines, compute-heavy pipelines, or games with wildly different binding needs per pass (e.g. 12 textures in one shader, 0 in another).
- **Gotcha:** Highest boilerplate repeated in *every* small game you make; layout mismatches invalidate lower bound sets (validation errors if forgotten); you have to track `draw_set` and `SetLayout` handles yourself.

---

## Side-by-Side Summary

| Metric | Option 1 (`A + D`) | Option 2 (`B + D`) | Option 3 (`C`) |
|---|---|---|---|
| Init boilerplate per game | **Lowest** (~15 lines) | Low (~18 lines) | High (~45 lines) |
| `set` binds per frame above | 5 | 6 | 5 (but invalidates `set 0` twice) |
| `VkPipelineLayout` objects | **1 shared** | **1 shared** | Many (cached) |
| Unused set slots on 1.1 | **1 free (`set 3`)** | 0 (at HW limit 4) | N/A (per shader) |
| Shader reuse across games | **Effortless** | Effortless | Requires discipline |
| Water/deferred (pass + mat together) | Needs slot in `set 0` or `set 1` | **Native** | Native |
| Weird compute shader (8+ UAVs) | Needs alt layout escape hatch | Needs alt layout escape hatch | **Native** |
| CPU cost on hot draw loop | **Identical (zero-overhead)** | Identical | Slightly higher on pipe switch |

## Honest Recommendation for Many Small Indie Games
Pick **Option 1 (`A + D`)** as the default global layout (keeps every 2D/3D game tiny, fast, and shader-compatible, leaves `set 3` free), **or Option 2 (`B + D`)** if most of your games will do **multi-subpass TBDR lighting/water/shadows + materials simultaneously**. Either one can still take an optional custom `SetLayout` escape hatch for rare compute shaders later without complicating normal games.
