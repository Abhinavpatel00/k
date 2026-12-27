/*
 * game.c -- Neon Arena shooter showcasing mu_vk + mu_platform + MuInputState.
 *
 * Controls:
 *   WASD / Arrows : move
 *   Mouse         : aim
 *   Space / LMB   : fire
 *   R             : restart
 *   Esc           : quit
 *
 * Rendering features exercised:
 *   - mu_platform (window + Vulkan surface + resize + MuInputState)
 *   - Pulled vertices via BDA (zero hardware vertex buffers, triple-buffered slot)
 *   - Frame UBO dynamic ring (uniform_push + cmd_bind_frame_uniform, set 1 binding 0)
 *   - 128 B push constants (sprites_addr BDA pointer)
 *   - Alpha-blended anti-aliased SDF sprites in a single cmd_draw call
 *   - Sticky error handling + shutdown_ctx auto-reap
 */

#include "mu_platform.h"
#include "mu_vk_prof.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* ----------------------------------------------------------------------- */
/* Named tunables (AGENTS.md Rule 16)                                      */
/* ----------------------------------------------------------------------- */

#define MAX_STARS     160u
#define MAX_BULLETS   128u
#define MAX_ENEMIES    64u
#define MAX_PARTICLES 512u
#define MAX_SPRITES   (MAX_STARS + MAX_BULLETS + MAX_ENEMIES + MAX_PARTICLES + 64u)

static const float kPlayerSpeed     = 1450.0f;
static const float kPlayerDrag      = 5.2f;
static const float kPlayerRadius    = 18.0f;
static const float kBulletSpeed     = 900.0f;
static const float kBulletRadius    = 6.0f;
static const float kBulletLife      = 1.4f;
static const float kFireCooldown    = 0.11f;
static const float kEnemyBaseSpeed  = 115.0f;
static const float kEnemyRadius     = 20.0f;
static const float kBaseSpawnRate   = 0.95f;
static const float kMinSpawnRate    = 0.22f;
static const float kShakeDecay      = 10.0f;
static const int   kPlayerMaxHp     = 5;
static const float kPi              = 3.14159265f;

/* ----------------------------------------------------------------------- */
/* GPU-shared structs (match shaders/sprite.vert)                          */
/* ----------------------------------------------------------------------- */

enum SpriteShape {
    SHAPE_DISC  = 0u,
    SHAPE_SHIP  = 1u,
    SHAPE_ENEMY = 2u,
    SHAPE_LASER = 3u,
    SHAPE_RECT  = 4u
};

typedef struct SpriteGpu {
    float pos[2];
    float half_ext[2];
    float color[4];
    float rot;
    uint32_t shape;
    float pad[2];
} SpriteGpu;

MU_STATIC_ASSERT(sizeof(SpriteGpu) == 48, "SpriteGpu matches scalar GLSL layout");

typedef struct FrameUboGpu {
    float resolution[2];
    float shake[2];
    float time;
    float pad0;
    float pad1[2];
} FrameUboGpu;

MU_STATIC_ASSERT(sizeof(FrameUboGpu) == 32, "FrameUboGpu std140");

/* ----------------------------------------------------------------------- */
/* Flat DOD game state (zero heap allocs after init)                       */
/* ----------------------------------------------------------------------- */

typedef struct Bullet {
    float x, y, vx, vy, life, rot;
} Bullet;

typedef struct Enemy {
    float x, y, vx, vy, rot, spin, radius, hp;
} Enemy;

typedef struct Particle {
    float x, y, vx, vy, life, max_life, size;
    float r, g, b;
} Particle;

typedef struct Star {
    float x, y, speed, size, bright;
} Star;

typedef struct Game {
    uint32_t rng;
    float    time;
    float    width, height;

    /* Player */
    float px, py, pvx, pvy, aim_angle;
    float fire_timer;
    float invuln_timer;
    int   hp;
    int   score;
    bool  game_over;

    /* Camera juice */
    float shake;

    /* Spawner */
    float spawn_timer;

    /* Dense swap-remove pools */
    Star     stars[MAX_STARS];
    Bullet   bullets[MAX_BULLETS];
    uint32_t num_bullets;
    Enemy    enemies[MAX_ENEMIES];
    uint32_t num_enemies;
    Particle particles[MAX_PARTICLES];
    uint32_t num_particles;
} Game;

static float rng_f01(Game *g) {
    uint32_t x = g->rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g->rng = x;
    return (float)(x & 0x00FFFFFFu) / (float)0x01000000u;
}

static float rng_range(Game *g, float lo, float hi) {
    return lo + (hi - lo) * rng_f01(g);
}

static void reset_game(Game *g, float w, float h) {
    g->width         = w;
    g->height        = h;
    g->px            = w * 0.5f;
    g->py            = h * 0.5f;
    g->pvx           = 0.0f;
    g->pvy           = 0.0f;
    g->aim_angle     = -kPi * 0.5f;
    g->fire_timer    = 0.0f;
    g->invuln_timer  = 0.0f;
    g->hp            = kPlayerMaxHp;
    g->score         = 0;
    g->game_over     = false;
    g->shake         = 0.0f;
    g->spawn_timer   = 0.4f;
    g->num_bullets   = 0u;
    g->num_enemies   = 0u;
    g->num_particles = 0u;

    for (uint32_t i = 0; i < MAX_STARS; ++i) {
        g->stars[i].x      = rng_range(g, 0.0f, w);
        g->stars[i].y      = rng_range(g, 0.0f, h);
        g->stars[i].speed  = rng_range(g, 12.0f, 65.0f);
        g->stars[i].size   = rng_range(g, 1.4f, 3.6f);
        g->stars[i].bright = rng_range(g, 0.25f, 0.85f);
    }
}

static void spawn_burst(Game *g, float x, float y, uint32_t count,
                        float r, float gc, float b, float speed_max) {
    for (uint32_t i = 0; i < count && g->num_particles < MAX_PARTICLES; ++i) {
        float ang = rng_range(g, 0.0f, 2.0f * kPi);
        float spd = rng_range(g, speed_max * 0.2f, speed_max);
        Particle *pt = &g->particles[g->num_particles++];
        pt->x        = x;
        pt->y        = y;
        pt->vx       = cosf(ang) * spd;
        pt->vy       = sinf(ang) * spd;
        pt->max_life = rng_range(g, 0.25f, 0.65f);
        pt->life     = pt->max_life;
        pt->size     = rng_range(g, 3.0f, 9.0f);
        pt->r        = r;
        pt->g        = gc;
        pt->b        = b;
    }
}

static void spawn_enemy(Game *g) {
    if (g->num_enemies >= MAX_ENEMIES) return;
    Enemy *e = &g->enemies[g->num_enemies++];
    int edge = (int)(rng_f01(g) * 4.0f) & 3;
    float pad = 40.0f;
    if (edge == 0)      { e->x = rng_range(g, 0.0f, g->width); e->y = -pad; }
    else if (edge == 1) { e->x = rng_range(g, 0.0f, g->width); e->y = g->height + pad; }
    else if (edge == 2) { e->x = -pad; e->y = rng_range(g, 0.0f, g->height); }
    else                { e->x = g->width + pad; e->y = rng_range(g, 0.0f, g->height); }
    e->vx     = 0.0f;
    e->vy     = 0.0f;
    e->rot    = rng_range(g, 0.0f, 2.0f * kPi);
    e->spin   = rng_range(g, -3.5f, 3.5f);
    e->radius = kEnemyRadius * rng_range(g, 0.85f, 1.35f);
    e->hp     = 1.0f;
}

static void update_game(Game *g, const MuInputState *in, float w, float h) {
    float dt = in->dt;
    if (dt <= 0.0f || dt > 0.05f) dt = 1.0f / 60.0f;
    g->width  = w;
    g->height = h;
    g->time  += dt;

    /* Parallax starfield always scrolls. */
    for (uint32_t i = 0; i < MAX_STARS; ++i) {
        Star *s = &g->stars[i];
        s->y += s->speed * dt;
        if (s->y > h + 4.0f) {
            s->y = -4.0f;
            s->x = rng_range(g, 0.0f, w);
        }
    }

    g->shake *= expf(-kShakeDecay * dt);
    if (g->shake < 0.1f) g->shake = 0.0f;

    /* Particles always animate. */
    for (uint32_t i = 0; i < g->num_particles; ) {
        Particle *pt = &g->particles[i];
        pt->life -= dt;
        if (pt->life <= 0.0f) {
            g->particles[i] = g->particles[--g->num_particles];
            continue;
        }
        pt->x  += pt->vx * dt;
        pt->y  += pt->vy * dt;
        pt->vx *= expf(-2.5f * dt);
        pt->vy *= expf(-2.5f * dt);
        ++i;
    }

    if (g->game_over) {
        if (mu_input_key_pressed(in, MU_KEY_R)) {
            reset_game(g, w, h);
        }
        return;
    }

    /* Player movement. */
    float ax = 0.0f, ay = 0.0f;
    if (mu_input_key_down(in, MU_KEY_A) || mu_input_key_down(in, MU_KEY_LEFT))  ax -= 1.0f;
    if (mu_input_key_down(in, MU_KEY_D) || mu_input_key_down(in, MU_KEY_RIGHT)) ax += 1.0f;
    if (mu_input_key_down(in, MU_KEY_W) || mu_input_key_down(in, MU_KEY_UP))    ay -= 1.0f;
    if (mu_input_key_down(in, MU_KEY_S) || mu_input_key_down(in, MU_KEY_DOWN))  ay += 1.0f;
    float alen = sqrtf(ax * ax + ay * ay);
    if (alen > 0.0f) { ax /= alen; ay /= alen; }

    g->pvx += ax * kPlayerSpeed * dt;
    g->pvy += ay * kPlayerSpeed * dt;
    float drag = expf(-kPlayerDrag * dt);
    g->pvx *= drag;
    g->pvy *= drag;
    g->px  += g->pvx * dt;
    g->py  += g->pvy * dt;

    float margin = kPlayerRadius + 4.0f;
    if (g->px < margin)     { g->px = margin;     g->pvx = 0.0f; }
    if (g->px > w - margin) { g->px = w - margin; g->pvx = 0.0f; }
    if (g->py < margin)     { g->py = margin;     g->pvy = 0.0f; }
    if (g->py > h - margin) { g->py = h - margin; g->pvy = 0.0f; }

    /* Aim at mouse. */
    float mdx = in->mouse_x - g->px;
    float mdy = in->mouse_y - g->py;
    if (mdx * mdx + mdy * mdy > 1.0f) {
        g->aim_angle = atan2f(mdy, mdx);
    }

    /* Thruster spark when moving. */
    if (alen > 0.0f && g->num_particles < MAX_PARTICLES) {
        Particle *pt = &g->particles[g->num_particles++];
        float back = g->aim_angle + kPi + rng_range(g, -0.35f, 0.35f);
        pt->x        = g->px - ax * 14.0f;
        pt->y        = g->py - ay * 14.0f;
        pt->vx       = cosf(back) * rng_range(g, 80.0f, 180.0f);
        pt->vy       = sinf(back) * rng_range(g, 80.0f, 180.0f);
        pt->max_life = 0.22f;
        pt->life     = 0.22f;
        pt->size     = 4.5f;
        pt->r        = 0.2f;
        pt->g        = 0.85f;
        pt->b        = 1.0f;
    }

    /* Firing. */
    if (g->fire_timer > 0.0f) g->fire_timer -= dt;
    if (g->invuln_timer > 0.0f) g->invuln_timer -= dt;

    bool firing = mu_input_key_down(in, MU_KEY_SPACE) || mu_input_mouse_down(in, MU_MOUSE_LEFT);
    if (firing && g->fire_timer <= 0.0f && g->num_bullets < MAX_BULLETS) {
        float ca = cosf(g->aim_angle);
        float sa = sinf(g->aim_angle);
        Bullet *b = &g->bullets[g->num_bullets++];
        b->x    = g->px + ca * 22.0f;
        b->y    = g->py + sa * 22.0f;
        b->vx   = ca * kBulletSpeed;
        b->vy   = sa * kBulletSpeed;
        b->life = kBulletLife;
        b->rot  = g->aim_angle;
        g->fire_timer = kFireCooldown;
        g->shake = g->shake > 1.5f ? g->shake : 1.5f;
    }

    /* Update bullets. */
    for (uint32_t i = 0; i < g->num_bullets; ) {
        Bullet *b = &g->bullets[i];
        b->life -= dt;
        b->x    += b->vx * dt;
        b->y    += b->vy * dt;
        if (b->life <= 0.0f || b->x < -30.0f || b->x > w + 30.0f ||
            b->y < -30.0f || b->y > h + 30.0f) {
            g->bullets[i] = g->bullets[--g->num_bullets];
            continue;
        }
        ++i;
    }

    /* Spawn enemies (escalates with score). */
    g->spawn_timer -= dt;
    if (g->spawn_timer <= 0.0f) {
        spawn_enemy(g);
        float rate = kBaseSpawnRate - (float)g->score * 0.015f;
        g->spawn_timer = rate > kMinSpawnRate ? rate : kMinSpawnRate;
    }

    /* Update enemies + collisions. */
    float enemy_spd = kEnemyBaseSpeed + (float)g->score * 2.5f;
    for (uint32_t i = 0; i < g->num_enemies; ) {
        Enemy *e = &g->enemies[i];
        float dx = g->px - e->x;
        float dy = g->py - e->y;
        float dist = sqrtf(dx * dx + dy * dy);
        if (dist > 1.0f) {
            e->vx = (dx / dist) * enemy_spd;
            e->vy = (dy / dist) * enemy_spd;
        }
        e->x   += e->vx * dt;
        e->y   += e->vy * dt;
        e->rot += e->spin * dt;

        /* Bullet hits enemy? */
        bool killed = false;
        for (uint32_t j = 0; j < g->num_bullets; ) {
            Bullet *b = &g->bullets[j];
            float bx = b->x - e->x;
            float by = b->y - e->y;
            float rad = e->radius + kBulletRadius;
            if (bx * bx + by * by <= rad * rad) {
                spawn_burst(g, e->x, e->y, 18u, 1.0f, 0.45f, 0.15f, 290.0f);
                g->bullets[j] = g->bullets[--g->num_bullets];
                ++g->score;
                g->shake = g->shake > 6.5f ? g->shake : 6.5f;
                killed = true;
                break;
            }
            ++j;
        }
        if (killed) {
            g->enemies[i] = g->enemies[--g->num_enemies];
            continue;
        }

        /* Enemy hits player? */
        float hit_r = e->radius + kPlayerRadius * 0.75f;
        if (g->invuln_timer <= 0.0f && dist <= hit_r) {
            spawn_burst(g, g->px, g->py, 32u, 1.0f, 0.25f, 0.35f, 360.0f);
            g->hp -= 1;
            g->invuln_timer = 1.1f;
            g->shake = 14.0f;
            g->enemies[i] = g->enemies[--g->num_enemies];
            if (g->hp <= 0) {
                g->hp = 0;
                g->game_over = true;
                spawn_burst(g, g->px, g->py, 64u, 0.3f, 0.9f, 1.0f, 420.0f);
            }
            continue;
        }
        ++i;
    }
}

static uint32_t emit_sprites(const Game *g, SpriteGpu *out) {
    uint32_t n = 0u;

    /* Background stars. */
    for (uint32_t i = 0; i < MAX_STARS; ++i) {
        const Star *s = &g->stars[i];
        SpriteGpu *sp = &out[n++];
        sp->pos[0]      = s->x;
        sp->pos[1]      = s->y;
        sp->half_ext[0] = s->size;
        sp->half_ext[1] = s->size;
        sp->color[0]    = s->bright * 0.85f;
        sp->color[1]    = s->bright * 0.92f;
        sp->color[2]    = s->bright;
        sp->color[3]    = 0.75f;
        sp->rot         = 0.0f;
        sp->shape       = SHAPE_DISC;
    }

    /* Particles. */
    for (uint32_t i = 0; i < g->num_particles; ++i) {
        const Particle *pt = &g->particles[i];
        float a = pt->life / pt->max_life;
        SpriteGpu *sp = &out[n++];
        sp->pos[0]      = pt->x;
        sp->pos[1]      = pt->y;
        sp->half_ext[0] = pt->size * (0.4f + 0.6f * a);
        sp->half_ext[1] = sp->half_ext[0];
        sp->color[0]    = pt->r;
        sp->color[1]    = pt->g;
        sp->color[2]    = pt->b;
        sp->color[3]    = a;
        sp->rot         = 0.0f;
        sp->shape       = SHAPE_DISC;
    }

    /* Lasers. */
    for (uint32_t i = 0; i < g->num_bullets; ++i) {
        const Bullet *b = &g->bullets[i];
        SpriteGpu *sp = &out[n++];
        sp->pos[0]      = b->x;
        sp->pos[1]      = b->y;
        sp->half_ext[0] = 15.0f;
        sp->half_ext[1] = 5.5f;
        sp->color[0]    = 1.0f;
        sp->color[1]    = 0.95f;
        sp->color[2]    = 0.3f;
        sp->color[3]    = 1.0f;
        sp->rot         = b->rot;
        sp->shape       = SHAPE_LASER;
    }

    /* Enemies. */
    for (uint32_t i = 0; i < g->num_enemies; ++i) {
        const Enemy *e = &g->enemies[i];
        SpriteGpu *sp = &out[n++];
        sp->pos[0]      = e->x;
        sp->pos[1]      = e->y;
        sp->half_ext[0] = e->radius * 1.25f;
        sp->half_ext[1] = e->radius * 1.25f;
        sp->color[0]    = 1.0f;
        sp->color[1]    = 0.28f;
        sp->color[2]    = 0.22f;
        sp->color[3]    = 1.0f;
        sp->rot         = e->rot;
        sp->shape       = SHAPE_ENEMY;
    }

    /* Player ship. */
    if (!g->game_over) {
        float blink = (g->invuln_timer > 0.0f && ((int)(g->time * 16.0f) & 1)) ? 0.35f : 1.0f;
        SpriteGpu *sp = &out[n++];
        sp->pos[0]      = g->px;
        sp->pos[1]      = g->py;
        sp->half_ext[0] = 24.0f;
        sp->half_ext[1] = 22.0f;
        sp->color[0]    = 0.15f;
        sp->color[1]    = 0.88f;
        sp->color[2]    = 1.0f;
        sp->color[3]    = blink;
        sp->rot         = g->aim_angle;
        sp->shape       = SHAPE_SHIP;
    }

    /* Diegetic HUD: HP pips (top-left). */
    for (int i = 0; i < kPlayerMaxHp; ++i) {
        bool alive = i < g->hp;
        SpriteGpu *sp = &out[n++];
        sp->pos[0]      = 32.0f + (float)i * 28.0f;
        sp->pos[1]      = 28.0f;
        sp->half_ext[0] = 10.0f;
        sp->half_ext[1] = 7.0f;
        sp->color[0]    = alive ? 0.2f : 0.35f;
        sp->color[1]    = alive ? 0.95f : 0.12f;
        sp->color[2]    = alive ? 0.7f : 0.15f;
        sp->color[3]    = alive ? 0.95f : 0.45f;
        sp->rot         = 0.0f;
        sp->shape       = SHAPE_RECT;
    }

    /* Score pips (top-right, capped at 30 visible pips). */
    int pips = g->score < 30 ? g->score : 30;
    for (int i = 0; i < pips; ++i) {
        SpriteGpu *sp = &out[n++];
        int col = i % 10;
        int row = i / 10;
        sp->pos[0]      = g->width - 28.0f - (float)col * 16.0f;
        sp->pos[1]      = 26.0f + (float)row * 16.0f;
        sp->half_ext[0] = 5.0f;
        sp->half_ext[1] = 5.0f;
        sp->color[0]    = 1.0f;
        sp->color[1]    = 0.85f;
        sp->color[2]    = 0.25f;
        sp->color[3]    = 0.9f;
        sp->rot         = 0.0f;
        sp->shape       = SHAPE_DISC;
    }

    return n;
}

int main(void) {
    Platform plat = {0};
    if (!init_platform(&plat, &(PlatformDesc){
        .title     = "mu_vk -- Neon Arena (WASD + Mouse + Space/LMB, R restart, Esc quit)",
        .width     = 1280,
        .height    = 720,
        .resizable = true,
    })) {
        return 1;
    }

    Ctx ctx = {0};
    init_ctx_platform(&ctx, &plat, &(CtxDesc){
        .app_name          = "mu_vk_neon_arena",
        .app_version       = 1,
        .enable_validation = true,
    });

    create_swapchain(&ctx, &(SwapchainDesc){
        .width        = plat.width,
        .height       = plat.height,
        .color_format = FORMAT_UNDEFINED,
        .present_mode = PRESENT_MODE_MAILBOX,
    });

    uint64_t vs_bytes = 0, fs_bytes = 0;
    void *vs_spv = NULL, *fs_spv = NULL;
    mu_files_read_all("build/sprite.vert.spv", &vs_spv, &vs_bytes);
    mu_files_read_all("build/sprite.frag.spv", &fs_spv, &fs_bytes);
    Shader sh = create_shader(&ctx, &(ShaderDesc){
        .vs_spirv      = vs_spv,
        .vs_size_bytes = vs_bytes,
        .fs_spirv      = fs_spv,
        .fs_size_bytes = fs_bytes,
        .debug_name    = "sprite_shader",
    });
    MU_FREE(vs_spv);
    MU_FREE(fs_spv);

    Pipeline pipe = create_pipeline(&ctx, &(PipelineDesc){
        .shader           = sh,
        .num_colors       = 1,
        .color_formats[0] = ctx.swapchain.cold.format,
        .depth_format     = FORMAT_UNDEFINED,
        .blend[0]         = blend_preset(BLEND_ALPHA),
        .topology_class   = TOPOLOGY_CLASS_TRIANGLE,
        .debug_name       = "sprite_pipe",
    });

    /* Triple-buffered host-upload BDA sprite buffer (zero copy, race-free). */
    const uint64_t slot_stride = (uint64_t)MAX_SPRITES * sizeof(SpriteGpu);
    Buffer sprite_buf = create_buffer(&ctx, &(BufferDesc){
        .size_bytes = slot_stride * MU_VK_FRAMES_IN_FLIGHT,
        .usage      = BUFFER_USAGE_SHADER_DEVICE_ADDRESS | BUFFER_USAGE_STORAGE,
        .memory     = MEM_HOST_UPLOAD,
        .debug_name = "sprites_bda",
    });

    if (ctx.hot.frame_status != STATUS_OK) {
        shutdown_ctx(&ctx);
        shutdown_platform(&plat);
        return 1;
    }

    uint8_t *sprite_base_ptr  = (uint8_t *)buffer_map(&ctx, sprite_buf);
    uint64_t sprite_base_addr = buffer_address(&ctx, sprite_buf);

    Game game = {0};
    game.rng = 0xC0FFEE12u;
    reset_game(&game, (float)plat.width, (float)plat.height);

    int last_printed_score = -1;
    bool printed_over = false;

    while (poll_platform(&plat)) {
        if (mu_input_key_pressed(&plat.input, MU_KEY_ESCAPE)) break;

        float w = (float)(plat.width ? plat.width : 1u);
        float h = (float)(plat.height ? plat.height : 1u);
        update_game(&game, &plat.input, w, h);

        if (game.score != last_printed_score) {
            printf("score: %d | hp: %d\n", game.score, game.hp);
            last_printed_score = game.score;
            printed_over = false;
        }
        if (game.game_over && !printed_over) {
            printf("GAME OVER — score: %d (press R to restart, Esc to quit)\n", game.score);
            printed_over = true;
        }

        ImageView view;
        Cmd *cmd = frame_begin(&ctx, &view);
        if (!cmd) {
            if (ctx.hot.frame_status != STATUS_OK || ctx.hot.device_lost) break;
            continue;
        }

        uint32_t slot = ctx.hot.frame_slot;
        SpriteGpu *dst_sprites = (SpriteGpu *)(sprite_base_ptr + (uint64_t)slot * slot_stride);
        uint32_t num_sprites   = emit_sprites(&game, dst_sprites);
        uint64_t sprites_addr  = sprite_base_addr + (uint64_t)slot * slot_stride;

        FrameUboGpu ubo = {
            .resolution = { w, h },
            .shake      = {
                rng_range(&game, -game.shake, game.shake),
                rng_range(&game, -game.shake, game.shake),
            },
            .time = game.time,
        };
        Slice ubo_slice = {0};
        uniform_push(&ctx, &ubo, sizeof(ubo), &ubo_slice);

        float pulse = game.game_over ? (0.08f + 0.05f * sinf(game.time * 5.0f)) : 0.0f;
        PassDesc pass = {
            .num_colors = 1,
            .colors[0] = {
                .view         = view,
                .load         = LOAD_OP_CLEAR,
                .store        = STORE_OP_STORE,
                .final_layout = LAYOUT_UNDEFINED,
                .clear        = { 0.03f + pulse, 0.035f, 0.07f, 1.0f },
            },
        };

        uint32_t sp_sprites = prof_gpu_begin(cmd, "sprites");
        pass_begin(cmd, &pass);
        cmd_bind_frame_uniform(cmd, ubo_slice);
        cmd_bind_pipeline(cmd, pipe);
        cmd_push_constants(cmd, 0u, &sprites_addr, sizeof(sprites_addr));
        cmd_draw(cmd, num_sprites * 6u, 1u, 0u, 0u);
        pass_end(cmd);
        prof_gpu_end(cmd, sp_sprites);

        frame_end(&ctx);
        prof_log_summary(&ctx, 2.0);
    }

    shutdown_ctx(&ctx);
    shutdown_platform(&plat);
    return 0;
}
