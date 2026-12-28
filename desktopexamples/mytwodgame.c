#include "../desktop/mu_platform.h"
#include "../desktop/mu_vk.h"
#include "../external/mu_lib/mu/mu_noise_math.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static const uint32_t kWallPercent = 22u;

static const float kTilePxDefault = 60.0f;
static const float kTilePxMin     = 36.0f;
static const float kTilePxMax     = 120.0f;
static const float kTilePxStep    = 6.0f;
#define MAX_SPRITES 1024u
typedef struct World {
    uint32_t seed;
} World;
enum { SHAPE_RECT = 4u };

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

static bool tile_is_wall(const World *world, int gx, int gy) {
    /* Keep spawn area open: tiles -1..1 around origin. */
    if (gx >= -1 && gx <= 1 && gy >= -1 && gy <= 1)
        return false;

    uint32_t h = mu_noise_hash_2i(gx, gy, world->seed);
    return (h % 100u) < kWallPercent;
}

static bool solid_cell(const World *world, int cx, int cy) {
    return tile_is_wall(world, cx, cy);
}

static bool collides_walls(const World *world, float x, float y, float r) {
    int x0 = (int)floorf(x - r), x1 = (int)floorf(x + r);
    int y0 = (int)floorf(y - r), y1 = (int)floorf(y + r);
    for (int cy = y0; cy <= y1; ++cy) {
        for (int cx = x0; cx <= x1; ++cx) {
            if (!solid_cell(world, cx, cy))
                continue;

            /* Closest point on this wall cell to the player's center. */
            float nx = x<(float)cx ? (float)cx : x>(float)(cx + 1) ? (float)(cx + 1) : x;
            float ny = y<(float)cy ? (float)cy : y>(float)(cy + 1) ? (float)(cy + 1) : y;
            float dx = x - nx, dy = y - ny;
            if (dx * dx + dy * dy < r * r)
                return true;
        }
    }
    return false;
}

typedef struct ViewLayout {
    float win_w, win_h;
    float cam_x, cam_y; /* camera center in tile units */
    float tile_px;      /* pixels per tile: zoom */
} ViewLayout;

static inline float view_px_x(const ViewLayout *v, float world_x) {
    return (world_x - v->cam_x) * v->tile_px + v->win_w * 0.5f;
}

static inline float view_px_y(const ViewLayout *v, float world_y) {
    return (world_y - v->cam_y) * v->tile_px + v->win_h * 0.5f;
}

static uint32_t emit_board(SpriteGpu *out, const World *world, ViewLayout v, float player_x, float player_y,
                           float aim_x, float aim_y) {
    uint32_t n       = 0;
    float    tile_px = v.tile_px;

    /* Which tile coordinates overlap the viewport? */
    int min_tx = (int)floorf(v.cam_x - v.win_w * 0.5f / tile_px) - 1;
    int max_tx = (int)floorf(v.cam_x + v.win_w * 0.5f / tile_px) + 1;
    int min_ty = (int)floorf(v.cam_y - v.win_h * 0.5f / tile_px) - 1;
    int max_ty = (int)floorf(v.cam_y + v.win_h * 0.5f / tile_px) + 1;

    for (int ty = min_ty; ty <= max_ty; ++ty) {
        for (int tx = min_tx; tx <= max_tx; ++tx) {
            if (!tile_is_wall(world, tx, ty))
                continue;

            float px = view_px_x(&v, (float)tx + 0.5f);
            float py = view_px_y(&v, (float)ty + 0.5f);
            add_sprite(out, &n, px, py, tile_px * 0.47f, tile_px * 0.47f, 0.20f, 0.27f, 0.29f, 1.0f, 0.0f,
                       SHAPE_RECT);
            add_sprite(out, &n, px, py, tile_px * 0.28f, tile_px * 0.28f, 0.40f, 0.70f, 0.33f, 1.0f, 0.0f,
                       SHAPE_RECT);
        }
    }

    /* Blue player block. */
    float px = view_px_x(&v, player_x);
    float py = view_px_y(&v, player_y);
    add_sprite(out, &n, px, py, tile_px * 0.36f, tile_px * 0.36f, 0.10f, 0.42f, 0.85f, 1.0f, 0.0f, SHAPE_RECT);
    add_sprite(out, &n, px, py, tile_px * 0.25f, tile_px * 0.25f, 0.42f, 0.78f, 0.98f, 1.0f, 0.0f, SHAPE_RECT);

    /* Two dark eyes. */
    float perp_x   = -aim_y;
    float perp_y   = aim_x;
    float eye_fwd  = tile_px * 0.08f;
    float eye_side = tile_px * 0.10f;

    for (int side = -1; side <= 1; side += 2) {
        float ex = px + aim_x * eye_fwd + perp_x * side * eye_side;
        float ey = py + aim_y * eye_fwd + perp_y * side * eye_side;
        add_sprite(out, &n, ex, ey, tile_px * 0.055f, tile_px * 0.055f, 0.04f, 0.12f, 0.28f, 1.0f, 0.0f,
                   SHAPE_RECT);
    }

    return n;
}

int main(void) {
    Platform     platform = {0};
    PlatformDesc desc     = {
        .title     = "My First Game",
        .width     = 960,
        .height    = 600,
        .resizable = true,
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
    // gameplay
    World world    = {.seed = 0xC0FFEEu};
    float player_x = 0.5f; /* tile (0,0) center */
    float player_y = 0.5f;
    float tile_px  = kTilePxDefault;

    while (poll_platform(&platform)) {
        /* input and rendering come next */

        if (mu_input_key_pressed(&platform.input, MU_KEY_ESCAPE))
            break;
        float w  = (float)(platform.width ? platform.width : 1u);
        float h  = (float)(platform.height ? platform.height : 1u);
        float dt = platform.input.dt;
        if (dt <= 0.0f || dt > 0.05f)
            dt = 1.0f / 60.0f;

        /* '-' shows more world; '=' zooms in */
        if (mu_input_key_pressed(&platform.input, MU_KEY_MINUS))
            tile_px = fmaxf(kTilePxMin, tile_px - kTilePxStep);
        if (mu_input_key_pressed(&platform.input, MU_KEY_EQUAL))
            tile_px = fminf(kTilePxMax, tile_px + kTilePxStep);

        float mx = 0.0f, my = 0.0f;
        if (mu_input_key_down(&platform.input, MU_KEY_A) || mu_input_key_down(&platform.input, MU_KEY_LEFT))
            mx -= 1.0f;
        if (mu_input_key_down(&platform.input, MU_KEY_D) || mu_input_key_down(&platform.input, MU_KEY_RIGHT))
            mx += 1.0f;
        if (mu_input_key_down(&platform.input, MU_KEY_W) || mu_input_key_down(&platform.input, MU_KEY_UP))
            my -= 1.0f;
        if (mu_input_key_down(&platform.input, MU_KEY_S) || mu_input_key_down(&platform.input, MU_KEY_DOWN))
            my += 1.0f;

        float len = sqrtf(mx * mx + my * my);
        if (len > 0.0f) {
            mx /= len;
            my /= len;
        }

        float player_speed  = 4.0f;  /* grid cells per second */
        float player_radius = 0.30f; /* in grid cells */

        float next_x = player_x + mx * player_speed * dt;
        if (!collides_walls(&world, next_x, player_y, player_radius))
            player_x = next_x;

        float next_y = player_y + my * player_speed * dt;
        if (!collides_walls(&world, player_x, next_y, player_radius))
            player_y = next_y;

        ViewLayout v = {
            .win_w   = w,
            .win_h   = h,
            .cam_x   = player_x,
            .cam_y   = player_y,
            .tile_px = tile_px,
        };

        float psx = view_px_x(&v, player_x);
        float psy = view_px_y(&v, player_y);

        float aim_x   = platform.input.mouse_x - psx;
        float aim_y   = platform.input.mouse_y - psy;
        float aim_len = sqrtf(aim_x * aim_x + aim_y * aim_y);
        if (aim_len > 0.001f) {
            aim_x /= aim_len;
            aim_y /= aim_len;
        } else {
            aim_x = 1.0f;
            aim_y = 0.0f;
        }
        ImageView view;
        Cmd      *cmd = frame_begin(&ctx, &view);
        if (!cmd) {
            if (ctx.hot.frame_status != STATUS_OK || ctx.hot.device_lost)
                break;
            continue;
        }

        uint32_t    slot         = ctx.hot.frame_slot;
        SpriteGpu  *sprites      = (SpriteGpu *)(sprite_base_ptr + (uint64_t)slot * slot_stride);
        uint32_t    num_sprites  = emit_board(sprites, &world, v, player_x, player_y, aim_x, aim_y);
        uint64_t    sprites_addr = sprite_base_addr + (uint64_t)slot * slot_stride;
        FrameUboGpu ubo          = {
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
        cmd_draw(cmd, num_sprites * 6, 1, 0, 0);
        pass_end(cmd);

        frame_end(&ctx);
    }

    shutdown_platform(&platform);
    return 0;
}
