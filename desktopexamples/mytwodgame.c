#include "../desktop/mu_platform.h"
#include "../desktop/mu_vk.h"
#include <stdio.h>
#include <string.h>

#define MAX_SPRITES 1024u

enum { SHAPE_RECT = 4u };
typedef struct Vertex {
    float x, y, pad0, pad1;
    float r, g, b, a;
} Vertex;
typedef struct FrameUbo {
    float offset[2];
    float time;
    float pad;
} FrameUbo;

typedef struct FrameUboGpu {
    float resolution[2];
    float shake[2];
    float time;
    float pad0;
    float pad1[2];
} FrameUboGpu;

typedef struct SpriteGpu {
    float    pos[2];      // pixel center
    float    half_ext[2]; // half width/height in pixels
    float    color[4];    // RGBA
    float    rot;         // radians
    uint32_t shape;       // 4 = rectangle
    float    pad[2];
} SpriteGpu;
static float elapsed = 0.0f;

#define GRID_W 16
#define GRID_H 10

static const char *kMap[GRID_H] = {
    "................", "...####...####..", "...#..........#.", "...#..........#.", "...#..........#.",
    "...######..#####", "........#.......", "..#.....#..###..", "..#####.#....#..", "........#....#..",
};

static void add_sprite(SpriteGpu *out, uint32_t *count, float x, float y, float hx, float hy, float r, float g, float b,
                       float a, float rot, uint32_t shape) {
    if (*count >= MAX_SPRITES)
        return;
    SpriteGpu *sp   = &out[(*count)++];
    sp->pos[0]      = x;
    sp->pos[1]      = y;
    sp->half_ext[0] = hx;
    sp->half_ext[1] = hy;
    sp->color[0]    = r;
    sp->color[1]    = g;
    sp->color[2]    = b;
    sp->color[3]    = a;
    sp->rot         = rot;
    sp->shape       = shape;
    sp->pad[0] = sp->pad[1] = 0.0f;
}
static uint32_t emit_board(SpriteGpu *out, float w, float h) {
    uint32_t n    = 0;
    float    cell = floorf(fminf(w / (float)GRID_W, h / (float)GRID_H));
    if (cell < 8.0f)
        cell = 8.0f;
    float ox = floorf((w - cell * GRID_W) * 0.5f);
    float oy = floorf((h - cell * GRID_H) * 0.5f);

    /* Checkerboard floor: one rect per cell. */
    for (int y = 0; y < GRID_H; ++y) {
        for (int x = 0; x < GRID_W; ++x) {
            bool  light = ((x + y) & 1) == 0;
            float px    = ox + ((float)x + 0.5f) * cell;
            float py    = oy + ((float)y + 0.5f) * cell;
            add_sprite(out, &n, px, py, cell * 0.62f, cell * 0.62f, light ? 0.46f : 0.38f, light ? 0.78f : 0.68f,
                       light ? 0.36f : 0.31f, 1.0f, 0.0f, SHAPE_RECT);
        }
    }

    /* Walls: dark outer rect, then green inner rect on top. */
    for (int y = 0; y < GRID_H; ++y) {
        for (int x = 0; x < GRID_W; ++x) {
            if (kMap[y][x] != '#')
                continue;
            float px = ox + ((float)x + 0.5f) * cell;
            float py = oy + ((float)y + 0.5f) * cell;
            add_sprite(out, &n, px, py, cell * 0.47f, cell * 0.47f, 0.20f, 0.27f, 0.29f, 1.0f, 0.0f, SHAPE_RECT);
            add_sprite(out, &n, px, py, cell * 0.28f, cell * 0.28f, 0.40f, 0.70f, 0.33f, 1.0f, 0.0f, SHAPE_RECT);
        }
    }
/* Blue player block at cell (1.5, 6.5). */
    float px = ox + 1.5f * cell;
    float py = oy + 6.5f * cell;

    add_sprite(out, &n, px, py, cell * 0.36f, cell * 0.36f,
               0.10f, 0.42f, 0.85f, 1.0f, 0.0f, SHAPE_RECT);
    add_sprite(out, &n, px, py, cell * 0.25f, cell * 0.25f,
               0.42f, 0.78f, 0.98f, 1.0f, 0.0f, SHAPE_RECT);

    /* Two dark eyes. */
    add_sprite(out, &n, px - cell * 0.10f, py - cell * 0.02f,
               cell * 0.055f, cell * 0.055f,
               0.04f, 0.12f, 0.28f, 1.0f, 0.0f, SHAPE_RECT);
    add_sprite(out, &n, px + cell * 0.10f, py - cell * 0.02f,
               cell * 0.055f, cell * 0.055f,
               0.04f, 0.12f, 0.28f, 1.0f, 0.0f, SHAPE_RECT);

    return n;
}

int main(void) {
    Platform     platform = {0};
    PlatformDesc desc     = {
        .title     = "My First Game",
.width  = 960,
.height = 600,
        .resizable = false,
    };

    if (!init_platform(&platform, &desc)) {
        fprintf(stderr, "failed to init platform\n");
        return 1;
    }

    Ctx       ctx = {0};
    GpuStatus st  = init_ctx_platform(&ctx, &platform,
                                      &(CtxDesc){
                                          .app_name          = "My First Game",
                                          .app_version       = 1,
                                          .enable_validation = true,
                                      });

    create_swapchain(&ctx, &(SwapchainDesc){
                               .width        = platform.width,
                               .height       = platform.height,
                               .color_format = FORMAT_UNDEFINED,
                               .present_mode = PRESENT_MODE_FIFO,
                           });

    printf("GPU setup OK\n");

    Shader sprite_shader = create_shader_slang(&ctx, "shaders/sprite.slang");

    Pipeline tri_pipe = create_pipeline(&ctx, &(PipelineDesc){
                                                  .shader           = sprite_shader,
                                                  .num_colors       = 1,
                                                  .color_formats[0] = ctx.swapchain.cold.format,
                                                  .depth_format     = FORMAT_UNDEFINED,
                                                  .blend[0]         = blend_preset(BLEND_ALPHA),
                                                  .topology_class   = TOPOLOGY_CLASS_TRIANGLE,
                                                  .debug_name       = "sprite_pipeline",
                                              });

    const uint64_t slot_stride = (uint64_t)MAX_SPRITES * sizeof(SpriteGpu);
    // well isnt it three times more mem than we need?
    Buffer   sprite_buf = create_buffer(&ctx, &(BufferDesc){
                                                  .size_bytes = slot_stride * MU_VK_FRAMES_IN_FLIGHT,
                                                  .usage  = BUFFER_USAGE_SHADER_DEVICE_ADDRESS | BUFFER_USAGE_STORAGE,
                                                  .memory = MEM_HOST_UPLOAD,
                                                  .debug_name = "sprites_bda",
                                              });
    uint8_t *sprite_base_ptr  = (uint8_t *)buffer_map(&ctx, sprite_buf);
    uint64_t sprite_base_addr = buffer_address(&ctx, sprite_buf);
    while (poll_platform(&platform)) {
        /* input and rendering come next */

        if (mu_input_key_pressed(&platform.input, MU_KEY_ESCAPE))
            break;
        float     w = (float)(platform.width ? platform.width : 1u);
        float     h = (float)(platform.height ? platform.height : 1u);
        ImageView view;
        Cmd      *cmd = frame_begin(&ctx, &view);
        if (!cmd) {
            if (ctx.hot.frame_status != STATUS_OK || ctx.hot.device_lost)
                break;
            continue;
        }

        uint32_t   slot         = ctx.hot.frame_slot;
        SpriteGpu *sprites      = (SpriteGpu *)(sprite_base_ptr + (uint64_t)slot * slot_stride);
       uint32_t num_sprites = emit_board(sprites, w, h);
        uint64_t   sprites_addr = sprite_base_addr + (uint64_t)slot * slot_stride;
        FrameUboGpu ubo         = {
            .resolution = {w, h},
            .shake      = {0.0f, 0.0f},
            .time       = elapsed,
        };

        Slice ubo_slice = {0};
        uniform_push(&ctx, &ubo, sizeof(ubo), &ubo_slice);
        elapsed += 0.016f;
        PassDesc pass = {
            .num_colors = 1,
            .colors[0] =
                {
                    .view         = view,
                    .load         = LOAD_OP_CLEAR,
                    .store        = STORE_OP_STORE,
                    .final_layout = LAYOUT_UNDEFINED, /* default: PRESENT_SRC */
                    .clear        = {0.9f, 0.9f, 0.0f, 0.0f},
                },
        };

        pass_begin(cmd, &pass);
        cmd_bind_frame_uniform(cmd, ubo_slice);
        cmd_bind_pipeline(cmd, tri_pipe);
        cmd_push_constants(cmd, 0u, &sprites_addr, sizeof(sprites_addr));
        cmd_draw(cmd, num_sprites*6, 1, 0, 0);
        pass_end(cmd);

        frame_end(&ctx);
    }

    shutdown_platform(&platform);
    return 0;

