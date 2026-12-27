/*
 * color_spaces.c -- interactive 2D slices through common color spaces.
 *
 * Controls:
 *   1..8          : sRGB, Linear sRGB, HSV, HSL, OKLab, OKLCH, CIELAB, CIELCH
 *   Tab           : next color space
 *   Up / Down     : cycle the slice plane (which channel is held constant)
 *   Left / Right  : drag the held channel through its range (hold to sweep)
 *   R             : reset the held channel to the plane default
 *   Esc           : quit
 *
 * Fullscreen triangle with a pulled vertex index, one std140 frame UBO
 * (set 1, binding 0) carrying the space/axis/slice parameters, and a fragment
 * shader that outputs linear RGB to the B8G8R8A8_SRGB swapchain. Colors
 * outside the sRGB gamut are muted and hatched.
 */

#include "mu_platform.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define NUM_SPACES 8

/* ----------------------------------------------------------------------- */
/* Space table (mirrors the descriptors in color_spaces.html)              */
/* ----------------------------------------------------------------------- */

typedef struct AxisDef {
    const char *name;
    float       scale;    /* natural = bias + scale * normalized (0..1) */
    float       bias;
    int         decimals;
    const char *unit;
} AxisDef;

typedef struct PlaneDef {
    uint8_t x, y, slice;  /* axis indices 0..2 */
    float   slice_default;
} PlaneDef;

typedef struct SpaceDef {
    const char *name;
    AxisDef     axis[3];
    PlaneDef    planes[3];
} SpaceDef;

static const SpaceDef kSpaces[NUM_SPACES] = {
    [0] = { "sRGB",
        { { "R", 1.0f, 0.0f, 3, "" }, { "G", 1.0f, 0.0f, 3, "" }, { "B", 1.0f, 0.0f, 3, "" } },
        { { 0, 1, 2, 0.5f }, { 0, 2, 1, 0.5f }, { 1, 2, 0, 0.5f } } },
    [1] = { "Linear sRGB",
        { { "R", 1.0f, 0.0f, 3, "" }, { "G", 1.0f, 0.0f, 3, "" }, { "B", 1.0f, 0.0f, 3, "" } },
        { { 0, 1, 2, 0.5f }, { 0, 2, 1, 0.5f }, { 1, 2, 0, 0.5f } } },
    [2] = { "HSV",
        { { "H", 360.0f, 0.0f, 0, "\xC2\xB0" }, { "S", 100.0f, 0.0f, 0, "%" }, { "V", 100.0f, 0.0f, 0, "%" } },
        { { 0, 1, 2, 0.85f }, { 0, 2, 1, 1.0f }, { 1, 2, 0, 0.0f } } },
    [3] = { "HSL",
        { { "H", 360.0f, 0.0f, 0, "\xC2\xB0" }, { "S", 100.0f, 0.0f, 0, "%" }, { "L", 100.0f, 0.0f, 0, "%" } },
        { { 0, 1, 2, 0.5f }, { 0, 2, 1, 1.0f }, { 1, 2, 0, 0.0f } } },
    [4] = { "OKLab",
        { { "L", 1.0f, 0.0f, 3, "" }, { "a", 0.8f, -0.4f, 3, "" }, { "b", 0.8f, -0.4f, 3, "" } },
        { { 1, 2, 0, 0.7f }, { 1, 0, 2, 0.5f }, { 2, 0, 1, 0.5f } } },
    [5] = { "OKLCH",
        { { "L", 1.0f, 0.0f, 3, "" }, { "C", 0.4f, 0.0f, 3, "" }, { "H", 360.0f, 0.0f, 0, "\xC2\xB0" } },
        { { 2, 1, 0, 0.7f }, { 2, 0, 1, 0.375f }, { 1, 0, 2, 0.0f } } },
    [6] = { "CIELAB",
        { { "L", 100.0f, 0.0f, 1, "" }, { "a", 256.0f, -128.0f, 1, "" }, { "b", 256.0f, -128.0f, 1, "" } },
        { { 1, 2, 0, 0.7f }, { 1, 0, 2, 0.5f }, { 2, 0, 1, 0.5f } } },
    [7] = { "CIELCH",
        { { "L", 100.0f, 0.0f, 1, "" }, { "C", 150.0f, 0.0f, 1, "" }, { "H", 360.0f, 0.0f, 0, "\xC2\xB0" } },
        { { 2, 1, 0, 0.7f }, { 2, 0, 1, 0.5f }, { 1, 0, 2, 0.0f } } },
};

/* ----------------------------------------------------------------------- */
/* GPU-shared frame UBO (matches shaders/color_spaces.frag, std140)        */
/* ----------------------------------------------------------------------- */

typedef struct ColorUboGpu {
    float meta[4];       /* space, xAxis, yAxis, sliceAxis */
    float values[4];     /* unused, unused, slice (0..1), time */
    float resolution[2];
    float pad[2];
} ColorUboGpu;

MU_STATIC_ASSERT(sizeof(ColorUboGpu) == 48, "ColorUboGpu matches std140 layout");

typedef struct ColorState {
    int   space;
    int   plane;
    float slice;
    float time;
} ColorState;

static void state_reset_slice(ColorState *st) {
    st->slice = kSpaces[st->space].planes[st->plane].slice_default;
}

static void format_range(char *buf, size_t cap, const AxisDef *a) {
    snprintf(buf, cap, "%s=%.*f..%.*f%s", a->name, a->decimals, a->bias,
             a->decimals, a->bias + a->scale, a->unit);
}

static void format_value(char *buf, size_t cap, const AxisDef *a, float t) {
    snprintf(buf, cap, "%s=%.*f%s", a->name, a->decimals, a->bias + a->scale * t, a->unit);
}

static void print_state(const ColorState *st) {
    const SpaceDef *sp = &kSpaces[st->space];
    const PlaneDef *pl = &sp->planes[st->plane];
    char xb[48], yb[48], sb[48];
    format_range(xb, sizeof xb, &sp->axis[pl->x]);
    format_range(yb, sizeof yb, &sp->axis[pl->y]);
    format_value(sb, sizeof sb, &sp->axis[pl->slice], st->slice);
    printf("[%s] plane %d  x: %s | y: %s | slice: %s\n", sp->name, st->plane + 1, xb, yb, sb);
    fflush(stdout);
}

static bool update_state(ColorState *st, const MuInputState *in, float dt) {
    bool changed = false;
    int next_space = -1;

    for (int i = 0; i < NUM_SPACES; i++) {
        if (mu_input_key_pressed(in, (MuKey)(MU_KEY_1 + i))) next_space = i;
    }
    if (mu_input_key_pressed(in, MU_KEY_TAB)) next_space = (st->space + 1) % NUM_SPACES;

    if (next_space >= 0) {
        st->space = next_space;
        st->plane = 0;
        state_reset_slice(st);
        changed = true;
    }
    if (mu_input_key_pressed(in, MU_KEY_UP)) {
        st->plane = (st->plane + 2) % 3;
        state_reset_slice(st);
        changed = true;
    }
    if (mu_input_key_pressed(in, MU_KEY_DOWN)) {
        st->plane = (st->plane + 1) % 3;
        state_reset_slice(st);
        changed = true;
    }
    if (mu_input_key_pressed(in, MU_KEY_R)) {
        state_reset_slice(st);
        changed = true;
    }

    float dir = 0.0f;
    if (mu_input_key_down(in, MU_KEY_LEFT))  dir -= 1.0f;
    if (mu_input_key_down(in, MU_KEY_RIGHT)) dir += 1.0f;
    if (dir != 0.0f) {
        float v = st->slice + dir * dt * 0.35f;
        if (v < 0.0f) v = 0.0f;
        if (v > 1.0f) v = 1.0f;
        if (v != st->slice) {
            st->slice = v;
            changed = true;
        }
    }
    return changed;
}

int main(void) {
    Platform plat = {0};
    if (!init_platform(&plat, &(PlatformDesc){
        .title     = "mu_vk -- Color Space Slices (1-8 space, Up/Down plane, Left/Right slice, R reset, Esc quit)",
        .width     = 960,
        .height    = 960,
        .resizable = true,
    })) {
        return 1;
    }

    Ctx ctx = {0};
    init_ctx_platform(&ctx, &plat, &(CtxDesc){
        .app_name          = "mu_vk_color_spaces",
        .app_version       = 1,
        .enable_validation = true,
    });

    create_swapchain(&ctx, &(SwapchainDesc){
        .width        = plat.width,
        .height       = plat.height,
        .color_format = FORMAT_UNDEFINED, /* resolves to B8G8R8A8_SRGB */
        .present_mode = PRESENT_MODE_FIFO,
    });

    uint64_t vs_bytes = 0, fs_bytes = 0;
    void *vs_spv = NULL, *fs_spv = NULL;
    mu_files_read_all("build/color_spaces.vert.spv", &vs_spv, &vs_bytes);
    mu_files_read_all("build/color_spaces.frag.spv", &fs_spv, &fs_bytes);
    Shader sh = create_shader(&ctx, &(ShaderDesc){
        .vs_spirv      = vs_spv,
        .vs_size_bytes = vs_bytes,
        .fs_spirv      = fs_spv,
        .fs_size_bytes = fs_bytes,
        .debug_name    = "color_spaces_shader",
    });
    MU_FREE(vs_spv);
    MU_FREE(fs_spv);

    Pipeline pipe = create_pipeline(&ctx, &(PipelineDesc){
        .shader           = sh,
        .num_colors       = 1,
        .color_formats[0] = ctx.swapchain.cold.format,
        .depth_format     = FORMAT_UNDEFINED,
        .topology_class   = TOPOLOGY_CLASS_TRIANGLE,
        .debug_name       = "color_spaces_pipe",
    });

    if (ctx.hot.frame_status != STATUS_OK) {
        shutdown_ctx(&ctx);
        shutdown_platform(&plat);
        return 1;
    }

    ColorState st = {0};
    st.space = 0;
    st.plane = 0;
    state_reset_slice(&st);

    printf("Color Space Slices -- 1-8 space, Tab next, Up/Down plane, Left/Right slice, R reset, Esc quit\n");
    print_state(&st);

    while (poll_platform(&plat)) {
        if (mu_input_key_pressed(&plat.input, MU_KEY_ESCAPE)) break;

        st.time += plat.input.dt;
        if (update_state(&st, &plat.input, plat.input.dt)) print_state(&st);

        ImageView view;
        Cmd *cmd = frame_begin(&ctx, &view);
        if (!cmd) {
            if (ctx.hot.frame_status != STATUS_OK || ctx.hot.device_lost) break;
            continue;
        }

        const SpaceDef *sp = &kSpaces[st.space];
        const PlaneDef *pl = &sp->planes[st.plane];
        float w = (float)(plat.width ? plat.width : 1u);
        float h = (float)(plat.height ? plat.height : 1u);

        ColorUboGpu ubo = {
            .meta   = { (float)st.space, (float)pl->x, (float)pl->y, (float)pl->slice },
            .values = { 0.0f, 0.0f, st.slice, st.time },
            .resolution = { w, h },
        };
        Slice ubo_slice = {0};
        uniform_push(&ctx, &ubo, sizeof(ubo), &ubo_slice);

        PassDesc pass = {
            .num_colors = 1,
            .colors[0] = {
                .view         = view,
                .load         = LOAD_OP_CLEAR,
                .store        = STORE_OP_STORE,
                .final_layout = LAYOUT_UNDEFINED,
                .clear        = { 0.0f, 0.0f, 0.0f, 1.0f },
            },
        };

        pass_begin(cmd, &pass);
        cmd_bind_frame_uniform(cmd, ubo_slice);
        cmd_bind_pipeline(cmd, pipe);
        cmd_draw(cmd, 3u, 1u, 0u, 0u);
        pass_end(cmd);

        frame_end(&ctx);
    }

    shutdown_ctx(&ctx);
    shutdown_platform(&plat);
    return 0;
}
