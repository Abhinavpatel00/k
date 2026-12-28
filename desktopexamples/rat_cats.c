/*
 * CHEESE HEIST: Squeak & Sneak! (Showcase Edition)
 * Cute & funny 3D game on mu_vk + Sculta + reusable Slug GPU Bezier text:
 *   - Articulated rat (running feet, wiggling ears, swaying tail, recoil arm + blaster)
 *   - Articulated chonky cats (trot, gallop, alert leap, confused paw-wave, dizzy sneeze flop!)
 *   - Mega-Chonk Persian boss cat every 3 waves (crown + bouncing yarn balls!)
 *   - Real 2048x2048 hardware PCF directional shadow map (reverse-Z)
 *   - Floating 3D Slug comic popups (ACHOO!, SNEAKY! x2, BONK!, BOSS!, SPICY!, ...) + crisp HUD
 *   - Power-ups (jalapeno rapid-fire, cheese shield) + wind-up decoy mouse [G]
 *   - Dynamic C-minor pizzicato stealth music (112 -> 168 BPM) + 13 procedural SFX + mute [M]
 *   - Cozy room props (mouse hole, wooden chairs, wall clock, drifting sunbeam dust motes)
 *
 * Controls:
 *   WASD / Arrows : Move (camera-relative)
 *   Mouse         : Aim on floor (Diorama) or turn w/ right-drag (Chase)
 *   Q / E         : Orbit camera
 *   LMB / F       : Fire Cheese Blaster
 *   Space         : Hide / Pop out of nearby prop (or Squeak Hop!)
 *   Shift         : Quick Squeak Dash
 *   G             : Toss Wind-Up Decoy Mouse (distracts cats!)
 *   C / Tab       : Toggle Diorama <-> Third-Person Chase Camera
 *   Mouse Wheel   : Zoom
 *   M             : Toggle Audio Mute
 *   R             : Restart
 *   F9            : Start / stop screen recording (MP4)
 *   Esc           : Quit
 */

#include "../desktop/mu_platform.h"
#include "../desktop/mu_recorder.h"
#include "../desktop/mu_slug.h"
#include "../desktop/mu_vk.h"
#include "rat_assets/rat_audio.h"
#include "rat_assets/rat_cameras.h"
#include "rat_assets/rat_meshes.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ARENA_HX          22.0f
#define ARENA_HZ          15.0f
#define WALL_H            2.85f
#define SHADOW_MAP_RES    2048u

#define MAX_HIDING        16
#define MAX_OBSTACLES     10
#define MAX_DECOR         18
#define MAX_TABLES        3
#define MAX_CATS          22
#define MAX_BULLETS       72
#define MAX_YARNS         12
#define MAX_PARTICLES     360
#define MAX_PICKUPS       30
#define MAX_POPUPS        40
#define MAX_DUST          64
#define MAX_DECALS        64
#define MAX_MILK_PUDDLES  5
#define MAX_BUTTER_PATS   5
#define MAX_RINGS         16

#define MAX_INSTANCES     3600u
#define MAX_BATCH_PER_ID  896u

#define PLAYER_RADIUS     0.42f
#define PLAYER_MAX_AMMO   6
#define PLAYER_MAX_HP     3

/* ------------------------------------------------------------------------- */
/* GPU ABI (must match shaders/rat_cats.slang)                               */
/* ------------------------------------------------------------------------- */

typedef struct RatInstance {
    float c0[4], c1[4], c2[4], c3[4];
    float tint[4];
    float extra[4]; /* x=mode, y=roundness, z=emissive, w=alpha */
} RatInstance;

typedef struct RatFrameUbo {
    float vp0[4], vp1[4], vp2[4], vp3[4];
    float lvp0[4], lvp1[4], lvp2[4], lvp3[4];
    float cam_pos[4];
    float sun_dir[4];
    float resolution[4];
    float shadow_info[4]; /* x=srv_slot, y=samp_slot, z=enabled, w=inv_res */
} RatFrameUbo;

typedef struct RatPush {
    uint64_t verts_addr;
    uint64_t indices_addr;
    uint64_t instances_addr;
    uint32_t base_index;
    uint32_t pad;
} RatPush;

/* ------------------------------------------------------------------------- */
/* Small helpers                                                             */
/* ------------------------------------------------------------------------- */

static uint32_t rng_state = 0x51A7C475u;

static float rng_f01(void) {
    uint32_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_state = x;
    return (float)(x & 0x00FFFFFFu) / (float)0x01000000u;
}

static float rng_range(float a, float b) { return a + (b - a) * rng_f01(); }
static float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

static float wrap_angle(float a) {
    while (a > RAT_PI)  a -= RAT_PI * 2.0f;
    while (a < -RAT_PI) a += RAT_PI * 2.0f;
    return a;
}

static float lerp_angle(float a, float b, float t) {
    return a + wrap_angle(b - a) * clampf(t, 0.0f, 1.0f);
}

static float dist_xz(RatVec3 a, RatVec3 b) {
    float dx = a.x - b.x, dz = a.z - b.z;
    return sqrtf(dx * dx + dz * dz);
}

static RatVec3 v3_norm_or(RatVec3 a, RatVec3 fallback) {
    float l = v3_len(a);
    return (l > 1e-6f) ? v3_scale(a, 1.0f / l) : fallback;
}

static void mat4_ortho_rz(float out[16], float l, float r, float b, float t, float zn, float zf) {
    memset(out, 0, 16 * sizeof(float));
    out[0]  = 2.0f / (r - l);
    out[5]  = 2.0f / (t - b);
    out[10] = 1.0f / (zf - zn);    /* reverse-Z: -zn -> 1.0, -zf -> 0.0 */
    out[12] = -(r + l) / (r - l);
    out[13] = -(t + b) / (t - b);
    out[14] = zf / (zf - zn);
    out[15] = 1.0f;
}

static bool seg_hits_aabb_xz(RatVec3 a, RatVec3 b, float cx, float cz, float hx, float hz) {
    float minx = cx - hx, maxx = cx + hx;
    float minz = cz - hz, maxz = cz + hz;
    float dx = b.x - a.x, dz = b.z - a.z;
    float tmin = 0.0f, tmax = 1.0f;
    if (fabsf(dx) < 1e-6f) {
        if (a.x < minx || a.x > maxx) return false;
    } else {
        float inv = 1.0f / dx;
        float t1 = (minx - a.x) * inv, t2 = (maxx - a.x) * inv;
        if (t1 > t2) { float tmp = t1; t1 = t2; t2 = tmp; }
        if (t1 > tmin) tmin = t1;
        if (t2 < tmax) tmax = t2;
        if (tmin > tmax) return false;
    }
    if (fabsf(dz) < 1e-6f) {
        if (a.z < minz || a.z > maxz) return false;
    } else {
        float inv = 1.0f / dz;
        float t1 = (minz - a.z) * inv, t2 = (maxz - a.z) * inv;
        if (t1 > t2) { float tmp = t1; t1 = t2; t2 = tmp; }
        if (t1 > tmin) tmin = t1;
        if (t2 < tmax) tmax = t2;
        if (tmin > tmax) return false;
    }
    return true;
}

static void mat_to_inst(RatInstance *inst, const float m[16]) {
    inst->c0[0] = m[0];  inst->c0[1] = m[1];  inst->c0[2] = m[2];  inst->c0[3] = m[3];
    inst->c1[0] = m[4];  inst->c1[1] = m[5];  inst->c1[2] = m[6];  inst->c1[3] = m[7];
    inst->c2[0] = m[8];  inst->c2[1] = m[9];  inst->c2[2] = m[10]; inst->c2[3] = m[11];
    inst->c3[0] = m[12]; inst->c3[1] = m[13]; inst->c3[2] = m[14]; inst->c3[3] = m[15];
}

/* ------------------------------------------------------------------------- */
/* Draw-list collector                                                       */
/* ------------------------------------------------------------------------- */

typedef struct DrawList {
    RatInstance opaque_items[MESH_COUNT][MAX_BATCH_PER_ID];
    uint32_t    opaque_count[MESH_COUNT];
    RatInstance alpha_items[MESH_COUNT][MAX_BATCH_PER_ID];
    uint32_t    alpha_count[MESH_COUNT];
    RatInstance hud_items[MAX_BATCH_PER_ID];
    uint32_t    hud_count;
} DrawList;

static DrawList g_dl;

static void dl_clear(void) {
    memset(g_dl.opaque_count, 0, sizeof(g_dl.opaque_count));
    memset(g_dl.alpha_count, 0, sizeof(g_dl.alpha_count));
    g_dl.hud_count = 0;
}

static void dl_add_mat(RatMeshId id, const float m[16], float r, float g, float b, float flash,
                       float emissive, float mode) {
    uint32_t *cnt = &g_dl.opaque_count[id];
    if (*cnt >= MAX_BATCH_PER_ID) return;
    RatInstance *it = &g_dl.opaque_items[id][(*cnt)++];
    mat_to_inst(it, m);
    it->tint[0] = r; it->tint[1] = g; it->tint[2] = b; it->tint[3] = flash;
    it->extra[0] = mode; it->extra[1] = 0.0f; it->extra[2] = emissive; it->extra[3] = 1.0f;
}

static void dl_add_mesh(RatMeshId id, RatVec3 pos, float yaw, float pitch, float roll,
                        RatVec3 scale, float r, float g, float b, float flash,
                        float emissive, float mode) {
    float m[16];
    rat_mat4_trs(m, pos, yaw, pitch, roll, scale);
    dl_add_mat(id, m, r, g, b, flash, emissive, mode);
}

static void dl_add_alpha(RatMeshId id, RatVec3 pos, float yaw, float pitch, float roll,
                         RatVec3 scale, float r, float g, float b, float emissive, float alpha) {
    uint32_t *cnt = &g_dl.alpha_count[id];
    if (*cnt >= MAX_BATCH_PER_ID) return;
    RatInstance *it = &g_dl.alpha_items[id][(*cnt)++];
    float m[16];
    rat_mat4_trs(m, pos, yaw, pitch, roll, scale);
    mat_to_inst(it, m);
    it->tint[0] = r; it->tint[1] = g; it->tint[2] = b; it->tint[3] = 0.0f;
    it->extra[0] = 0.0f; it->extra[1] = 0.0f; it->extra[2] = emissive; it->extra[3] = alpha;
}

static void dl_add_decal(RatVec3 pos, float yaw, float sx, float sz, float r, float g, float b,
                         float emissive, float alpha, float kind) {
    uint32_t *cnt = &g_dl.alpha_count[MESH_QUAD];
    if (*cnt >= MAX_BATCH_PER_ID) return;
    RatInstance *it = &g_dl.alpha_items[MESH_QUAD][(*cnt)++];
    float m[16];
    rat_mat4_trs(m, v3_make(pos.x, 0.025f, pos.z), yaw, -RAT_PI * 0.5f, 0.0f, v3_make(sx, sz, 1.0f));
    mat_to_inst(it, m);
    it->tint[0] = r; it->tint[1] = g; it->tint[2] = b; it->tint[3] = 0.0f;
    it->extra[0] = 3.0f; it->extra[1] = kind; it->extra[2] = emissive; it->extra[3] = alpha;
}

static void dl_add_hud(float cx, float cy, float w, float h, float r, float g, float b, float a, float roundness) {
    if (g_dl.hud_count >= MAX_BATCH_PER_ID) return;
    RatInstance *it = &g_dl.hud_items[g_dl.hud_count++];
    float m[16];
    rat_mat4_identity(m);
    m[0] = w; m[5] = h; m[12] = cx; m[13] = cy;
    mat_to_inst(it, m);
    it->tint[0] = r; it->tint[1] = g; it->tint[2] = b; it->tint[3] = 0.0f;
    it->extra[0] = 4.0f; it->extra[1] = roundness; it->extra[2] = 0.0f; it->extra[3] = a;
}

/* ------------------------------------------------------------------------- */
/* Game entities                                                             */
/* ------------------------------------------------------------------------- */

typedef enum ObsKind { OBS_SOFA = 0, OBS_FRIDGE, OBS_BOOKSHELF, OBS_CRATES } ObsKind;

typedef struct Obstacle {
    ObsKind kind;
    float   x, z, hx, hz, yaw, scale, height;
    float   tint[3];
} Obstacle;

typedef struct DecorProp {
    RatMeshId mesh;
    RatVec3   pos;
    float     yaw, scale;
    bool      warm_lamp;
} DecorProp;

typedef enum HideKind { HIDE_BOX = 0, HIDE_TEACUP, HIDE_FLOWERPOT, HIDE_CHEESE_FORT } HideKind;

typedef struct HidingSpot {
    HideKind kind;
    RatVec3  pos;
    float    yaw, radius, scale, wiggle, wiggle_phase;
    bool     can_creep;
    float    suspicion;
} HidingSpot;

typedef enum CatBreed {
    BREED_TABBY = 0,
    BREED_TUXEDO,
    BREED_CALICO,
    BREED_KITTEN,
    BREED_DETECTIVE,
    BREED_POUNCER,
    BREED_LOAF,
    BREED_WIZARD,
    BREED_BOSS
} CatBreed;

typedef enum CatState {
    CAT_PATROL = 0,
    CAT_ALERT,
    CAT_CHASE,
    CAT_CONFUSED,
    CAT_SNEEZED,
    CAT_SLEEP,
    CAT_ROLL,
    CAT_BUBBLED,
    CAT_CATNIP
} CatState;

typedef struct Cat {
    bool     active;
    CatBreed breed;
    CatState state;
    RatVec3  pos, vel, target, home_wp, roll_dir;
    float    yaw, vy, radius;
    int      hp, max_hp;
    float    state_timer, hit_flash, walk_phase, squash, spin, flop_roll;
    float    yarn_cd, special_cd, buff_timer, bubble_timer, catnip_timer, slip_cd, blink_timer;
    float    sneeze_squint;
    int      alert_hide_idx;
    bool     saw_player_hide;
} Cat;

typedef enum GunMode {
    GUN_NORMAL = 0,
    GUN_SPREAD,
    GUN_BOUNCE,
    GUN_CANNON,
    GUN_PEPPER,
    GUN_BUBBLE
} GunMode;

typedef struct Bullet {
    bool    active, sneaky, spicy;
    GunMode mode;
    RatVec3 pos, vel;
    float   life, speed_mul;
    int     bounces;
} Bullet;

typedef struct YarnBall {
    bool    active;
    RatVec3 pos, vel;
    float   life, spin;
} YarnBall;

typedef struct DecoyMouse {
    bool    active;
    RatVec3 pos, vel;
    float   yaw, life, phase;
} DecoyMouse;

typedef struct Particle {
    bool      active;
    RatMeshId mesh;
    RatVec3   pos, vel;
    float     life, max_life, scale, grow, r, g, b, emissive, gravity, spin, yaw;
} Particle;

typedef struct DustMote {
    RatVec3 pos;
    float   phase, speed, size;
} DustMote;

typedef enum PickupKind {
    PICK_CHEESE = 0,
    PICK_JALAPENO,
    PICK_SHIELD,
    PICK_SPREAD,
    PICK_BOUNCE,
    PICK_CANNON,
    PICK_PEPPER,
    PICK_BUBBLE
} PickupKind;

typedef struct Pickup {
    bool       active;
    PickupKind kind;
    RatVec3    pos;
    float      phase, life;
} Pickup;

typedef struct Popup {
    bool     active;
    char     text[24];
    RatVec3  pos;
    float    vy, life, max_life, size;
    float    r, g, b, or_, og_, ob_;
    uint32_t fx;
} Popup;

typedef struct FloorDecal {
    bool    active;
    RatVec3 pos;
    float   yaw, size, life, max_life, r, g, b, alpha, kind;
} FloorDecal;

typedef struct ShockRing {
    bool    active;
    RatVec3 pos;
    float   radius, max_radius, life, max_life, r, g, b;
} ShockRing;

typedef struct HeistCheese {
    bool    active, carried;
    RatVec3 pos;
    float   phase, respawn_timer;
} HeistCheese;

typedef struct LaserDot {
    bool    active;
    RatVec3 pos, center;
    float   life, phase;
} LaserDot;

typedef struct Player {
    RatVec3 pos, dash_dir;
    float   vy, yaw, walk_phase, run_blend, cheese_joy, near_panic;
    float   squash, recoil, fire_cd, dash_cd, dash_timer;
    float   decoy_cd, catnip_cd, laser_cd, spicy_timer, gun_timer;
    float   butter_timer, blink_timer, paw_timer;
    GunMode gun_mode;
    bool    has_shield;
    int     ammo, hp;
    float   ammo_regen, invuln, ambush_timer, hit_flash;
    bool    hiding;
    int     hide_idx;
} Player;

typedef struct GameState {
    RatCamera   cam;
    Player      player;
    Obstacle    obstacles[MAX_OBSTACLES];
    int         num_obstacles;
    DecorProp   decor[MAX_DECOR];
    int         num_decor;
    RatVec3     tables[MAX_TABLES];
    RatVec3     milk_puddles[MAX_MILK_PUDDLES];
    RatVec3     butter_pats[MAX_BUTTER_PATS];
    HidingSpot  hides[MAX_HIDING];
    Cat         cats[MAX_CATS];
    Bullet      bullets[MAX_BULLETS];
    YarnBall    yarns[MAX_YARNS];
    DecoyMouse  decoy;
    LaserDot    laser;
    HeistCheese heist;
    Particle    particles[MAX_PARTICLES];
    DustMote    dust[MAX_DUST];
    FloorDecal  decals[MAX_DECALS];
    ShockRing   rings[MAX_RINGS];
    Pickup      pickups[MAX_PICKUPS];
    Popup       popups[MAX_POPUPS];

    float       time, hit_stop, spawn_timer, pickup_spawn_timer;
    float       combo_timer, fever_timer, fever_confetti_cd;
    int         score, best_score, combo_count, heists_done;
    int         sneak_bonks, wave, last_boss_wave, cats_sneezed, cheese_collected;
    bool        title_mode, paused, game_over;
    float       hide_dim, flash_banner;
    int         nearest_hide;
    bool        mouse_locked, has_prev_mouse;
    float       prev_mx, prev_my;

    /* Screen recording (desktop/mu_recorder.h) */
    bool        recording;
    float       rec_elapsed;
    uint64_t    rec_frames;
} GameState;

static GameState g_game;
static const RatVec3 kMouseHolePos = { -14.5f, 0.0f, -ARENA_HZ + 0.08f };
static const RatVec3 kMouseHoles[3] = {
    { -14.5f, 0.0f, -ARENA_HZ + 0.08f },
    {   2.4f, 0.0f, -ARENA_HZ + 0.08f },
    {  16.2f, 0.0f, -ARENA_HZ + 0.08f },
};
static const RatVec3 kSunDir       = { 0.52f, 0.78f, 0.35f };

static void load_best_score(void) {
    const char *home = getenv("HOME");
    if (!home) return;
    char path[256];
    snprintf(path, sizeof(path), "%s/.local/share/cheese_heist.txt", home);
    FILE *f = fopen(path, "r");
    if (!f) return;
    int val = 0;
    if (fscanf(f, "%d", &val) == 1 && val > g_game.best_score) g_game.best_score = val;
    fclose(f);
}

static void save_best_score(void) {
    if (g_game.score <= g_game.best_score) return;
    g_game.best_score = g_game.score;
    const char *home = getenv("HOME");
    if (!home || getenv("RAT_TEST_FRAMES")) return;
    char path[256];
    snprintf(path, sizeof(path), "%s/.local/share/cheese_heist.txt", home);
    FILE *f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "%d\n", g_game.best_score);
    fclose(f);
}

static uint8_t *load_file_bytes(const char *path, size_t *out_size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz <= 0) { fclose(f); return NULL; }
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) { fclose(f); return NULL; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) { free(buf); fclose(f); return NULL; }
    fclose(f);
    *out_size = (size_t)sz;
    return buf;
}

static void spawn_decal(RatVec3 pos, float yaw, float size, float r, float g, float b, float alpha, float life, float kind) {
    int slot = 0;
    float worst = 1e9f;
    for (int i = 0; i < MAX_DECALS; ++i) {
        if (!g_game.decals[i].active) { slot = i; break; }
        if (g_game.decals[i].life < worst) { worst = g_game.decals[i].life; slot = i; }
    }
    g_game.decals[slot] = (FloorDecal){ true, v3_make(pos.x, 0.0f, pos.z), yaw, size, life, life, r, g, b, alpha, kind };
}

static void spawn_ring(RatVec3 pos, float start_r, float max_r, float r, float g, float b, float life) {
    for (int i = 0; i < MAX_RINGS; ++i) {
        if (g_game.rings[i].active) continue;
        g_game.rings[i] = (ShockRing){ true, v3_make(pos.x, 0.0f, pos.z), start_r, max_r, life, life, r, g, b };
        return;
    }
}

/* ------------------------------------------------------------------------- */
/* Spawners & FX                                                             */
/* ------------------------------------------------------------------------- */

static void spawn_popup(RatVec3 pos, const char *text, float size, uint32_t fx,
                        float r, float g, float b, float or_, float og_, float ob_, float life) {
    int slot = 0;
    float worst = 1e9f;
    for (int i = 0; i < MAX_POPUPS; ++i) {
        if (!g_game.popups[i].active) { slot = i; break; }
        if (g_game.popups[i].life < worst) { worst = g_game.popups[i].life; slot = i; }
    }
    Popup *p = &g_game.popups[slot];
    p->active = true;
    snprintf(p->text, sizeof(p->text), "%s", text);
    p->pos = pos;
    p->vy = 1.45f;
    p->life = life;
    p->max_life = life;
    p->size = size;
    p->fx = fx;
    p->r = r; p->g = g; p->b = b;
    p->or_ = or_; p->og_ = og_; p->ob_ = ob_;
}

static void spawn_puff(RatVec3 pos, RatVec3 vel, float scale, float r, float g, float b,
                       float life, float emissive, float grav, float grow, RatMeshId mesh) {
    for (int i = 0; i < MAX_PARTICLES; ++i) {
        Particle *p = &g_game.particles[i];
        if (p->active) continue;
        p->active = true; p->mesh = mesh; p->pos = pos; p->vel = vel;
        p->life = life; p->max_life = life; p->scale = scale; p->grow = grow;
        p->r = r; p->g = g; p->b = b; p->emissive = emissive; p->gravity = grav;
        p->spin = rng_range(-5.0f, 5.0f); p->yaw = rng_range(0.0f, RAT_PI * 2.0f);
        return;
    }
}

static void burst_sneeze(RatVec3 pos, bool super_cheesy) {
    int count = super_cheesy ? 22 : 12;
    for (int i = 0; i < count; ++i) {
        float ang = rng_range(0.0f, RAT_PI * 2.0f);
        float spd = rng_range(1.6f, super_cheesy ? 6.4f : 4.2f);
        RatVec3 v = v3_make(cosf(ang) * spd, rng_range(1.5f, 4.9f), sinf(ang) * spd);
        bool gold = (i % 2 == 0) || super_cheesy;
        spawn_puff(v3_add(pos, v3_make(0.0f, 0.55f, 0.0f)), v,
                   rng_range(0.16f, 0.34f),
                   gold ? 1.0f : 0.96f, gold ? 0.85f : 0.95f, gold ? 0.22f : 0.98f,
                   rng_range(0.42f, 0.82f), gold ? 0.55f : 0.1f,
                   gold ? 9.5f : 2.5f, gold ? -0.15f : 0.35f,
                   gold ? MESH_CHEESE : MESH_SPHERE);
    }
}

static void burst_dust(RatVec3 pos, float r, float g, float b, int n) {
    for (int i = 0; i < n; ++i) {
        float ang = rng_range(0.0f, RAT_PI * 2.0f);
        float spd = rng_range(0.8f, 2.8f);
        spawn_puff(v3_add(pos, v3_make(0.0f, 0.15f, 0.0f)),
                   v3_make(cosf(ang) * spd, rng_range(0.8f, 2.4f), sinf(ang) * spd),
                   rng_range(0.14f, 0.26f), r, g, b, rng_range(0.28f, 0.52f),
                   0.0f, 3.0f, 0.45f, MESH_SPHERE);
    }
}

static void spawn_pickup(RatVec3 pos, PickupKind kind, float life) {
    for (int i = 0; i < MAX_PICKUPS; ++i) {
        Pickup *c = &g_game.pickups[i];
        if (c->active) continue;
        c->active = true; c->kind = kind;
        c->pos = v3_make(clampf(pos.x, -ARENA_HX + 1.0f, ARENA_HX - 1.0f), 0.0f,
                         clampf(pos.z, -ARENA_HZ + 1.0f, ARENA_HZ - 1.0f));
        c->phase = rng_range(0.0f, RAT_PI * 2.0f);
        c->life = life;
        return;
    }
}

static RatVec3 random_patrol_point(void) {
    for (int tries = 0; tries < 16; ++tries) {
        float x = rng_range(-ARENA_HX + 2.2f, ARENA_HX - 2.2f);
        float z = rng_range(-ARENA_HZ + 2.2f, ARENA_HZ - 2.2f);
        bool blocked = false;
        for (int i = 0; i < g_game.num_obstacles; ++i) {
            const Obstacle *o = &g_game.obstacles[i];
            if (fabsf(x - o->x) < o->hx + 0.95f && fabsf(z - o->z) < o->hz + 0.95f)
                blocked = true;
        }
        if (!blocked) return v3_make(x, 0.0f, z);
    }
    return v3_make(0.0f, 0.0f, 0.0f);
}

static void resolve_arena_circle(RatVec3 *pos, float radius, bool skip_hide_idx, int skip_idx) {
    pos->x = clampf(pos->x, -ARENA_HX + radius, ARENA_HX - radius);
    pos->z = clampf(pos->z, -ARENA_HZ + radius, ARENA_HZ - radius);
    for (int i = 0; i < g_game.num_obstacles; ++i) {
        const Obstacle *o = &g_game.obstacles[i];
        float cx = clampf(pos->x, o->x - o->hx, o->x + o->hx);
        float cz = clampf(pos->z, o->z - o->hz, o->z + o->hz);
        float dx = pos->x - cx, dz = pos->z - cz;
        float d2 = dx * dx + dz * dz;
        if (d2 < radius * radius) {
            if (d2 > 1e-6f) {
                float d = sqrtf(d2);
                pos->x += (dx / d) * (radius - d);
                pos->z += (dz / d) * (radius - d);
            } else {
                pos->z += (pos->z >= o->z) ? (o->hz + radius) : -(o->hz + radius);
            }
        }
    }
    /* Dining table legs only (rat & cats run RIGHT underneath the tabletop!) */
    for (int t_i = 0; t_i < MAX_TABLES; ++t_i) {
        static const float kLegOff[4][2] = { {-1.48f,-0.76f}, {1.48f,-0.76f}, {-1.48f,0.76f}, {1.48f,0.76f} };
        for (int l = 0; l < 4; ++l) {
            float lx = g_game.tables[t_i].x + kLegOff[l][0];
            float lz = g_game.tables[t_i].z + kLegOff[l][1];
            float dx = pos->x - lx, dz = pos->z - lz;
            float min_d = radius + 0.16f;
            float d2 = dx * dx + dz * dz;
            if (d2 < min_d * min_d && d2 > 1e-6f) {
                float d = sqrtf(d2);
                pos->x += (dx / d) * (min_d - d);
                pos->z += (dz / d) * (min_d - d);
            }
        }
    }
    for (int i = 0; i < MAX_HIDING; ++i) {
        if (skip_hide_idx && i == skip_idx) continue;
        const HidingSpot *h = &g_game.hides[i];
        float dx = pos->x - h->pos.x, dz = pos->z - h->pos.z;
        float min_d = radius + h->radius * 0.72f;
        float d2 = dx * dx + dz * dz;
        if (d2 < min_d * min_d && d2 > 1e-6f) {
            float d = sqrtf(d2);
            pos->x += (dx / d) * (min_d - d);
            pos->z += (dz / d) * (min_d - d);
        }
    }
}

static bool has_line_of_sight(RatVec3 a, RatVec3 b) {
    for (int i = 0; i < g_game.num_obstacles; ++i) {
        const Obstacle *o = &g_game.obstacles[i];
        if (seg_hits_aabb_xz(a, b, o->x, o->z, o->hx, o->hz)) return false;
    }
    return true;
}

static void spawn_cat_kind(CatBreed breed, RatVec3 sp, bool use_pos) {
    int slot = -1;
    for (int i = 0; i < MAX_CATS; ++i) {
        if (!g_game.cats[i].active) { slot = i; break; }
    }
    if (slot < 0) return;

    Cat *c = &g_game.cats[slot];
    memset(c, 0, sizeof(*c));
    c->active = true;
    c->breed = breed;

    if (!use_pos) {
        for (int t = 0; t < 12; ++t) {
            int side = (int)(rng_f01() * 4.0f);
            if (side == 0)      sp = v3_make(-ARENA_HX + 1.4f, 0.0f, rng_range(-ARENA_HZ + 1.8f, ARENA_HZ - 1.8f));
            else if (side == 1) sp = v3_make( ARENA_HX - 1.4f, 0.0f, rng_range(-ARENA_HZ + 1.8f, ARENA_HZ - 1.8f));
            else if (side == 2) sp = v3_make(rng_range(-ARENA_HX + 2.0f, ARENA_HX - 2.0f), 0.0f, -ARENA_HZ + 1.4f);
            else                sp = v3_make(rng_range(-ARENA_HX + 2.0f, ARENA_HX - 2.0f), 0.0f,  ARENA_HZ - 1.4f);
            if (dist_xz(sp, g_game.player.pos) > 7.5f) break;
        }
    }

    c->state = CAT_PATROL;
    c->special_cd = rng_range(2.2f, 4.2f);
    switch (breed) {
    case BREED_BOSS:
        c->max_hp = 7 + (g_game.wave / 3); c->radius = 1.08f; c->yarn_cd = 1.8f;
        rat_audio_play(RAT_SFX_BOSS_ROAR);
        rat_cam_add_shake(&g_game.cam, 0.45f);
        spawn_popup(v3_add(sp, v3_make(0, 2.35f, 0)), "MEGA-CHONK!", 0.48f,
                    SLUG_FX_OUTLINE | SLUG_FX_SHADOW | SLUG_FX_GRADIENT | SLUG_FX_POP | SLUG_FX_SHAKE,
                    1.0f, 0.36f, 0.25f, 0.18f, 0.04f, 0.08f, 2.1f);
        burst_sneeze(sp, true);
        break;
    case BREED_KITTEN:    c->max_hp = 1; c->radius = 0.42f; break;
    case BREED_DETECTIVE: c->max_hp = 2; c->radius = 0.58f; break;
    case BREED_POUNCER:   c->max_hp = 2; c->radius = 0.58f; c->special_cd = 2.0f; break;
    case BREED_LOAF:      c->max_hp = 3; c->radius = 0.72f; c->state = CAT_SLEEP; break;
    case BREED_WIZARD:    c->max_hp = 2; c->radius = 0.60f; c->special_cd = 3.8f; break;
    case BREED_CALICO:    c->max_hp = 2; c->radius = 0.62f; break;
    case BREED_TUXEDO:    c->max_hp = 1; c->radius = 0.56f; break;
    default:              c->max_hp = 1; c->radius = 0.58f; break;
    }

    c->hp = c->max_hp; c->pos = sp;
    c->home_wp = random_patrol_point(); c->target = c->home_wp;
    c->walk_phase = rng_range(0.0f, RAT_PI * 2.0f);
    c->alert_hide_idx = -1;
    burst_dust(sp, 0.98f, 0.92f, 0.85f, 8);
}

static void spawn_cat(bool force_boss) {
    if (force_boss) { spawn_cat_kind(BREED_BOSS, v3_make(0, 0, 0), false); return; }
    float r = rng_f01();
    if (r < 0.16f) {
        RatVec3 base = v3_make(rng_range(-ARENA_HX + 3, ARENA_HX - 3), 0, rng_range(-ARENA_HZ + 3, ARENA_HZ - 3));
        spawn_cat_kind(BREED_KITTEN, base, true);
        spawn_cat_kind(BREED_KITTEN, v3_add(base, v3_make(1.0f, 0, 0.4f)), true);
    } else if (r < 0.30f) spawn_cat_kind(BREED_DETECTIVE, v3_make(0, 0, 0), false);
    else if (r < 0.44f)   spawn_cat_kind(BREED_POUNCER,   v3_make(0, 0, 0), false);
    else if (r < 0.56f)   spawn_cat_kind(BREED_LOAF,      v3_make(0, 0, 0), false);
    else if (r < 0.68f)   spawn_cat_kind(BREED_WIZARD,    v3_make(0, 0, 0), false);
    else if (r < 0.80f)   spawn_cat_kind(BREED_CALICO,    v3_make(0, 0, 0), false);
    else if (r < 0.90f)   spawn_cat_kind(BREED_TUXEDO,    v3_make(0, 0, 0), false);
    else                  spawn_cat_kind(BREED_TABBY,     v3_make(0, 0, 0), false);
}

static bool has_active_boss(void) {
    for (int i = 0; i < MAX_CATS; ++i) {
        if (g_game.cats[i].active && g_game.cats[i].breed == BREED_BOSS && g_game.cats[i].state != CAT_SNEEZED)
            return true;
    }
    return false;
}

static void game_reset(void) {
    RatCamMode prev_mode = g_game.cam.mode;
    int prev_best = g_game.best_score;
    memset(&g_game, 0, sizeof(g_game));
    g_game.best_score = prev_best;
    load_best_score();
    rat_cam_init(&g_game.cam, v3_make(0.0f, 0.55f, 0.0f), ARENA_HX, ARENA_HZ);
    g_game.cam.mode = prev_mode;
    g_game.cam.blend = (prev_mode == RAT_CAM_CHASE) ? 1.0f : 0.0f;

    /* Solid furniture obstacles across 3 cozy rooms (Kitchen | Living | Pantry) */
    g_game.num_obstacles = 10;
    g_game.obstacles[0] = (Obstacle){ OBS_SOFA,      -3.8f, -2.6f, 1.40f, 0.70f, 0.0f,          1.18f, 1.25f, {0.38f, 0.72f, 0.74f} };
    g_game.obstacles[1] = (Obstacle){ OBS_SOFA,       4.2f,  3.2f, 1.40f, 0.70f, RAT_PI,        1.18f, 1.25f, {0.82f, 0.48f, 0.60f} };
    g_game.obstacles[2] = (Obstacle){ OBS_SOFA,       0.0f,  9.8f, 1.40f, 0.70f, RAT_PI,        1.18f, 1.25f, {0.74f, 0.64f, 0.42f} };
    g_game.obstacles[3] = (Obstacle){ OBS_FRIDGE,   -19.6f,-12.8f, 0.90f, 0.82f, 0.0f,          1.22f, 3.00f, {1, 1, 1} };
    g_game.obstacles[4] = (Obstacle){ OBS_FRIDGE,   -19.6f,  8.5f, 0.90f, 0.82f, RAT_PI * 0.5f, 1.12f, 2.80f, {1, 1, 1} };
    g_game.obstacles[5] = (Obstacle){ OBS_BOOKSHELF,  9.2f,-13.4f, 1.35f, 0.55f, 0.0f,          1.22f, 2.90f, {1, 1, 1} };
    g_game.obstacles[6] = (Obstacle){ OBS_BOOKSHELF, 18.8f,-13.4f, 1.35f, 0.55f, 0.0f,          1.22f, 2.90f, {1, 1, 1} };
    g_game.obstacles[7] = (Obstacle){ OBS_CRATES,    18.6f, -3.2f, 0.95f, 0.78f, -0.35f,        1.25f, 1.65f, {1, 1, 1} };
    g_game.obstacles[8] = (Obstacle){ OBS_CRATES,    17.4f,  9.6f, 0.95f, 0.78f,  0.42f,        1.25f, 1.65f, {1, 1, 1} };
    g_game.obstacles[9] = (Obstacle){ OBS_CRATES,   -10.2f, 11.4f, 0.95f, 0.78f,  0.18f,        1.20f, 1.60f, {1, 1, 1} };

    /* 3 Dining tables (rat & cats run RIGHT underneath!) */
    g_game.tables[0] = v3_make(-13.8f, 0.0f, -1.8f); /* Kitchen breakfast table */
    g_game.tables[1] = v3_make(  0.2f, 0.0f,  0.4f); /* Living coffee/dining table */
    g_game.tables[2] = v3_make( 13.8f, 0.0f,  2.8f); /* Study work table */

    /* Non-blocking cozy room art (floor lamps w/ warm pools, houseplants, cat beds, chairs) */
    g_game.num_decor = 16;
    g_game.decor[0]  = (DecorProp){ MESH_FLOOR_LAMP, v3_make( -6.8f, 0, -13.0f),  0.2f, 1.18f, true  };
    g_game.decor[1]  = (DecorProp){ MESH_FLOOR_LAMP, v3_make(  6.8f, 0, -13.0f), -0.3f, 1.18f, true  };
    g_game.decor[2]  = (DecorProp){ MESH_FLOOR_LAMP, v3_make( 14.5f, 0, -12.6f),  0.1f, 1.18f, true  };
    g_game.decor[3]  = (DecorProp){ MESH_FLOOR_LAMP, v3_make(-16.2f, 0,  -8.4f),  0.4f, 1.15f, true  };
    g_game.decor[4]  = (DecorProp){ MESH_HOUSEPLANT, v3_make( -8.4f, 0, -13.2f),  0.4f, 1.15f, false };
    g_game.decor[5]  = (DecorProp){ MESH_HOUSEPLANT, v3_make(  6.2f, 0,  12.6f), -0.6f, 1.18f, false };
    g_game.decor[6]  = (DecorProp){ MESH_HOUSEPLANT, v3_make(-20.4f, 0,  13.2f),  0.9f, 1.25f, false };
    g_game.decor[7]  = (DecorProp){ MESH_HOUSEPLANT, v3_make( 20.4f, 0,  13.2f), -1.1f, 1.25f, false };
    g_game.decor[8]  = (DecorProp){ MESH_HOUSEPLANT, v3_make( 20.4f, 0,  -8.8f),  0.2f, 1.12f, false };
    g_game.decor[9]  = (DecorProp){ MESH_CAT_BED,    v3_make( -5.2f, 0,  -8.6f),  0.3f, 1.10f, false };
    g_game.decor[10] = (DecorProp){ MESH_CAT_BED,    v3_make( 12.6f, 0,  -7.8f), -0.5f, 1.12f, false };
    g_game.decor[11] = (DecorProp){ MESH_CAT_BED,    v3_make( -9.8f, 0,   6.6f),  0.8f, 1.05f, false };
    g_game.decor[12] = (DecorProp){ MESH_CHAIR,      v3_make(-16.2f, 0,  -1.8f),  RAT_PI * 0.5f, 1.12f, false };
    g_game.decor[13] = (DecorProp){ MESH_CHAIR,      v3_make(-11.4f, 0,  -1.8f), -RAT_PI * 0.5f, 1.12f, false };
    g_game.decor[14] = (DecorProp){ MESH_CHAIR,      v3_make( 11.4f, 0,   2.8f),  RAT_PI * 0.5f, 1.12f, false };
    g_game.decor[15] = (DecorProp){ MESH_CHAIR,      v3_make( 16.2f, 0,   2.8f), -RAT_PI * 0.5f, 1.12f, false };

    /* 16 hiding spots spread generously across Kitchen, Living & Pantry */
    g_game.hides[0]  = (HidingSpot){ HIDE_BOX,         v3_make(-17.8f, 0,  -6.5f),  0.22f, 0.78f, 1.05f, 0, 0, true,  0 };
    g_game.hides[1]  = (HidingSpot){ HIDE_BOX,         v3_make(-11.2f, 0, -10.8f), -0.30f, 0.78f, 1.05f, 0, 0, true,  0 };
    g_game.hides[2]  = (HidingSpot){ HIDE_TEACUP,      v3_make(-15.5f, 0,   4.8f),  0.45f, 0.74f, 1.14f, 0, 0, false, 0 };
    g_game.hides[3]  = (HidingSpot){ HIDE_FLOWERPOT,   v3_make(-18.2f, 0,  11.8f),  0.0f,  0.68f, 1.14f, 0, 0, false, 0 };
    g_game.hides[4]  = (HidingSpot){ HIDE_CHEESE_FORT, v3_make( -9.5f, 0,  -5.5f),  0.55f, 0.78f, 1.28f, 0, 0, false, 0 };
    g_game.hides[5]  = (HidingSpot){ HIDE_BOX,         v3_make( -6.8f, 0,   3.4f),  0.18f, 0.78f, 1.05f, 0, 0, true,  0 };
    g_game.hides[6]  = (HidingSpot){ HIDE_BOX,         v3_make(  1.2f, 0,  -8.4f),  0.08f, 0.78f, 1.05f, 0, 0, true,  0 };
    g_game.hides[7]  = (HidingSpot){ HIDE_TEACUP,      v3_make( -2.8f, 0,   6.8f),  0.55f, 0.74f, 1.14f, 0, 0, false, 0 };
    g_game.hides[8]  = (HidingSpot){ HIDE_FLOWERPOT,   v3_make(  5.4f, 0,  -5.6f),  0.9f,  0.68f, 1.14f, 0, 0, false, 0 };
    g_game.hides[9]  = (HidingSpot){ HIDE_CHEESE_FORT, v3_make(  2.4f, 0,   8.2f), -0.45f, 0.78f, 1.28f, 0, 0, false, 0 };
    g_game.hides[10] = (HidingSpot){ HIDE_BOX,         v3_make(  8.6f, 0,  -1.8f), -0.35f, 0.78f, 1.05f, 0, 0, true,  0 };
    g_game.hides[11] = (HidingSpot){ HIDE_BOX,         v3_make( 15.8f, 0,  -7.6f),  0.40f, 0.78f, 1.05f, 0, 0, true,  0 };
    g_game.hides[12] = (HidingSpot){ HIDE_TEACUP,      v3_make( 10.2f, 0,   8.6f), -0.7f,  0.74f, 1.14f, 0, 0, false, 0 };
    g_game.hides[13] = (HidingSpot){ HIDE_FLOWERPOT,   v3_make( 19.2f, 0,   4.8f),  0.6f,  0.68f, 1.14f, 0, 0, false, 0 };
    g_game.hides[14] = (HidingSpot){ HIDE_CHEESE_FORT, v3_make( 13.8f, 0,  -3.2f),  0.22f, 0.78f, 1.28f, 0, 0, false, 0 };
    g_game.hides[15] = (HidingSpot){ HIDE_TEACUP,      v3_make( -6.2f, 0,  11.8f),  0.15f, 0.74f, 1.14f, 0, 0, false, 0 };

    g_game.player.pos = v3_make(0.0f, 0.0f, -5.2f);
    g_game.player.yaw = 0.0f;
    g_game.player.ammo = PLAYER_MAX_AMMO;
    g_game.player.hp = PLAYER_MAX_HP;
    g_game.player.hide_idx = -1;

    g_game.wave = 1;
    g_game.spawn_timer = 1.8f;
    g_game.pickup_spawn_timer = 4.0f;
    g_game.nearest_hide = -1;

    for (int i = 0; i < MAX_DUST; ++i) {
        g_game.dust[i] = (DustMote){
            .pos   = v3_make(rng_range(-ARENA_HX + 1.5f, ARENA_HX - 1.5f),
                             rng_range(0.6f, 3.8f),
                             rng_range(-ARENA_HZ + 1.5f, ARENA_HZ - 1.5f)),
            .phase = rng_range(0.0f, RAT_PI * 2.0f),
            .speed = rng_range(0.35f, 0.95f),
            .size  = rng_range(0.045f, 0.095f),
        };
    }

    /* Floor hazards & boosts across all 3 rooms */
    g_game.milk_puddles[0] = v3_make(-16.2f, 0, -5.0f);
    g_game.milk_puddles[1] = v3_make( -9.8f, 0,  2.8f);
    g_game.milk_puddles[2] = v3_make( -1.8f, 0, -4.6f);
    g_game.milk_puddles[3] = v3_make(  8.8f, 0,  6.2f);
    g_game.milk_puddles[4] = v3_make( 15.8f, 0, -1.8f);

    g_game.butter_pats[0] = v3_make(-13.8f, 0,  8.8f);
    g_game.butter_pats[1] = v3_make( -4.8f, 0,  5.2f);
    g_game.butter_pats[2] = v3_make(  5.4f, 0, -1.2f);
    g_game.butter_pats[3] = v3_make( 12.2f, 0,  9.2f);
    g_game.butter_pats[4] = v3_make( 18.6f, 0, -9.8f);

    /* Golden Heist Mega-Wedge starts across the house in the East Pantry! */
    g_game.heist.active = true;
    g_game.heist.carried = false;
    g_game.heist.pos = v3_make(14.8f, 0.0f, 7.6f);

    /* Showcase a lively variety of cats right from frame 1! */
    spawn_cat_kind(BREED_DETECTIVE, v3_make(-11.8f, 0,  3.5f), true);
    spawn_cat_kind(BREED_POUNCER,   v3_make(  8.8f, 0,  4.8f), true);
    spawn_cat_kind(BREED_WIZARD,    v3_make( 15.2f, 0, -5.2f), true);
    spawn_cat_kind(BREED_LOAF,      v3_make( -5.2f, 0, -8.6f), true);
    spawn_cat_kind(BREED_LOAF,      v3_make( 12.6f, 0, -7.8f), true);
    spawn_cat_kind(BREED_KITTEN,    v3_make(-14.0f, 0,  7.2f), true);
    spawn_cat_kind(BREED_KITTEN,    v3_make(-12.8f, 0,  7.6f), true);

    /* Generous initial power-up showcase spread around the house */
    spawn_pickup(v3_make( -3.6f, 0, -6.2f), PICK_SPREAD,   40.0f);
    spawn_pickup(v3_make(  3.8f, 0, -6.0f), PICK_BUBBLE,   40.0f);
    spawn_pickup(v3_make( -9.0f, 0,  0.5f), PICK_BOUNCE,   40.0f);
    spawn_pickup(v3_make(  9.2f, 0,  0.5f), PICK_PEPPER,   40.0f);
    spawn_pickup(v3_make(  0.0f, 0,  5.6f), PICK_CANNON,   40.0f);
    spawn_pickup(v3_make(-13.8f, 0,  2.2f), PICK_JALAPENO, 40.0f);
    spawn_pickup(v3_make( 13.8f, 0, -1.8f), PICK_SHIELD,   40.0f);
    spawn_pickup(v3_make( -5.5f, 0,  7.5f), PICK_CHEESE,   40.0f);
    spawn_pickup(v3_make(  6.5f, 0, -9.5f), PICK_CHEESE,   40.0f);

    spawn_popup(v3_make(0.0f, 1.55f, -5.2f), "SQUEAK!", 0.44f,
                SLUG_FX_OUTLINE | SLUG_FX_SHADOW | SLUG_FX_GRADIENT | SLUG_FX_POP | SLUG_FX_BOUNCE,
                1.0f, 0.92f, 0.30f, 0.16f, 0.08f, 0.06f, 1.6f);
}

static void toggle_hide(void) {
    Player *pl = &g_game.player;
    if (pl->hiding) {
        int hi = pl->hide_idx;
        pl->hiding = false; pl->hide_idx = -1;
        pl->ambush_timer = 1.6f; pl->vy = 5.2f; pl->squash = 0.42f;
        rat_audio_play(RAT_SFX_POP_OUT);
        if (hi >= 0 && hi < MAX_HIDING) {
            HidingSpot *h = &g_game.hides[hi];
            h->wiggle = 0.9f;
            pl->pos = v3_add(h->pos, v3_make(sinf(pl->yaw) * (h->radius + 0.55f), 0.0f,
                                             cosf(pl->yaw) * (h->radius + 0.55f)));
            resolve_arena_circle(&pl->pos, PLAYER_RADIUS, false, -1);
            burst_dust(pl->pos, 0.98f, 0.90f, 0.72f, 10);
        }
        return;
    }

    if (g_game.nearest_hide >= 0) {
        int hi = g_game.nearest_hide;
        HidingSpot *h = &g_game.hides[hi];
        pl->hiding = true; pl->hide_idx = hi;
        pl->pos = h->pos; pl->vy = 0.0f; pl->squash = -0.35f;
        h->wiggle = 1.25f;
        burst_dust(h->pos, 0.98f, 0.88f, 0.65f, 12);
        rat_cam_add_shake(&g_game.cam, 0.08f);
        rat_audio_play(RAT_SFX_HIDE);
        spawn_popup(v3_add(h->pos, v3_make(0, 1.55f, 0)), "SHH!", 0.34f,
                    SLUG_FX_OUTLINE | SLUG_FX_POP | SLUG_FX_WAVE,
                    0.45f, 0.96f, 0.72f, 0.08f, 0.16f, 0.14f, 0.95f);

        for (int i = 0; i < MAX_CATS; ++i) {
            Cat *c = &g_game.cats[i];
            if (!c->active || c->state == CAT_SNEEZED) continue;
            if (h->kind == HIDE_FLOWERPOT) {
                /* Flowerpot perk: instant stealth wipe even mid-chase! */
                c->saw_player_hide = false;
                if (c->state == CAT_CHASE || c->state == CAT_ALERT) {
                    c->state = CAT_CONFUSED; c->state_timer = 2.6f;
                }
                continue;
            }
            float d = dist_xz(c->pos, h->pos);
            if (d < 5.2f && has_line_of_sight(c->pos, h->pos) &&
                (c->state == CAT_CHASE || c->state == CAT_ALERT || d < 3.4f)) {
                c->saw_player_hide = true; c->alert_hide_idx = hi;
                c->target = h->pos; c->state = CAT_ALERT; c->state_timer = 0.5f;
                h->suspicion = 1.0f;
            } else if (c->state == CAT_CHASE || c->state == CAT_ALERT) {
                c->state = CAT_CONFUSED; c->state_timer = 2.6f; c->saw_player_hide = false;
                spawn_popup(v3_add(c->pos, v3_make(0, 1.4f, 0)), "HUH?", 0.32f,
                            SLUG_FX_OUTLINE | SLUG_FX_POP, 0.52f, 0.86f, 1.0f, 0.08f, 0.12f, 0.22f, 1.0f);
            }
        }
        if (h->kind == HIDE_FLOWERPOT) {
            spawn_ring(h->pos, 0.4f, 4.2f, 0.45f, 0.96f, 0.60f, 0.45f);
            spawn_popup(v3_add(h->pos, v3_make(0, 1.95f, 0)), "POOF! SAFE", 0.30f,
                        SLUG_FX_OUTLINE | SLUG_FX_POP, 0.48f, 0.98f, 0.62f, 0.06f, 0.18f, 0.10f, 1.0f);
        } else if (h->kind == HIDE_CHEESE_FORT) {
            spawn_popup(v3_add(h->pos, v3_make(0, 1.95f, 0)), "4X RELOAD!", 0.28f,
                        SLUG_FX_OUTLINE | SLUG_FX_POP, 1.0f, 0.90f, 0.28f, 0.18f, 0.10f, 0.02f, 0.95f);
        } else if (h->kind == HIDE_TEACUP) {
            pl->ambush_timer = 2.4f;
            spawn_popup(v3_add(h->pos, v3_make(0, 1.95f, 0)), "TEA STEALTH!", 0.28f,
                        SLUG_FX_OUTLINE | SLUG_FX_POP, 0.68f, 0.96f, 1.0f, 0.08f, 0.14f, 0.20f, 0.95f);
        }
    } else if (pl->pos.y <= 0.02f) {
        pl->vy = 5.4f; pl->squash = 0.35f;
        burst_dust(pl->pos, 0.96f, 0.92f, 0.86f, 5);
        rat_audio_play(RAT_SFX_SQUEAK);
    }
}

static void toss_decoy(RatVec3 aim_dir) {
    Player *pl = &g_game.player;
    if (pl->decoy_cd > 0.0f) return;
    pl->decoy_cd = 7.0f;
    aim_dir.y = 0.0f;
    aim_dir = v3_norm_or(aim_dir, v3_make(sinf(pl->yaw), 0.0f, cosf(pl->yaw)));
    g_game.decoy.active = true;
    g_game.decoy.pos = v3_add(pl->pos, v3_make(0, 0.55f, 0));
    g_game.decoy.vel = v3_add(v3_scale(aim_dir, 8.8f), v3_make(0, 4.4f, 0));
    g_game.decoy.yaw = atan2f(aim_dir.x, aim_dir.z);
    g_game.decoy.life = 5.4f;
    g_game.decoy.phase = 0.0f;
    rat_audio_play(RAT_SFX_DECOY);
    spawn_popup(v3_add(pl->pos, v3_make(0, 1.3f, 0)), "DECOY!", 0.36f,
                SLUG_FX_OUTLINE | SLUG_FX_SHADOW | SLUG_FX_POP | SLUG_FX_BOUNCE,
                0.42f, 0.95f, 0.82f, 0.06f, 0.16f, 0.18f, 1.1f);
}

static void toss_catnip(RatVec3 aim_dir) {
    Player *pl = &g_game.player;
    if (pl->catnip_cd > 0.0f) return;
    pl->catnip_cd = 10.0f;
    aim_dir.y = 0.0f;
    aim_dir = v3_norm_or(aim_dir, v3_make(sinf(pl->yaw), 0.0f, cosf(pl->yaw)));
    RatVec3 land = v3_add(pl->pos, v3_scale(aim_dir, 4.2f));
    land.x = clampf(land.x, -ARENA_HX + 1.2f, ARENA_HX - 1.2f);
    land.z = clampf(land.z, -ARENA_HZ + 1.2f, ARENA_HZ - 1.2f);
    rat_audio_play(RAT_SFX_CATNIP);
    spawn_ring(land, 0.5f, 6.2f, 0.36f, 0.98f, 0.58f, 0.65f);
    burst_dust(land, 0.36f, 0.98f, 0.58f, 22);
    spawn_decal(land, 0.0f, 3.6f, 0.34f, 0.92f, 0.52f, 0.42f, 6.5f, 1.0f);
    int hit_n = 0;
    for (int i = 0; i < MAX_CATS; ++i) {
        Cat *c = &g_game.cats[i];
        if (!c->active || c->state == CAT_SNEEZED) continue;
        if (dist_xz(c->pos, land) < 6.4f) {
            c->state = CAT_CATNIP;
            c->catnip_timer = (c->breed == BREED_BOSS) ? 2.8f : 4.8f;
            c->saw_player_hide = false;
            c->vy = 3.2f;
            hit_n++;
        }
    }
    spawn_popup(v3_add(land, v3_make(0, 1.6f, 0)), hit_n > 0 ? "CATNIP! PURR" : "NIP PUFF!", 0.38f,
                SLUG_FX_OUTLINE | SLUG_FX_SHADOW | SLUG_FX_POP | SLUG_FX_WAVE,
                0.42f, 1.0f, 0.62f, 0.06f, 0.20f, 0.10f, 1.3f);
}

static void fire_laser(RatVec3 aim_dir) {
    Player *pl = &g_game.player;
    if (pl->laser_cd > 0.0f) return;
    pl->laser_cd = 9.0f;
    aim_dir.y = 0.0f;
    aim_dir = v3_norm_or(aim_dir, v3_make(sinf(pl->yaw), 0.0f, cosf(pl->yaw)));
    RatVec3 ctr = v3_add(pl->pos, v3_scale(aim_dir, 6.2f));
    ctr.x = clampf(ctr.x, -ARENA_HX + 2.0f, ARENA_HX - 2.0f);
    ctr.z = clampf(ctr.z, -ARENA_HZ + 2.0f, ARENA_HZ - 2.0f);
    g_game.laser = (LaserDot){ true, ctr, ctr, 5.2f, 0.0f };
    rat_audio_play(RAT_SFX_LASER);
    spawn_popup(v3_add(ctr, v3_make(0, 1.4f, 0)), "LASER!", 0.36f,
                SLUG_FX_OUTLINE | SLUG_FX_POP | SLUG_FX_SHAKE,
                1.0f, 0.26f, 0.26f, 0.24f, 0.02f, 0.04f, 1.1f);
}

static void spawn_bullet_ray(RatVec3 origin, RatVec3 dir, float speed, bool sneaky, bool spicy,
                             GunMode mode, int bounces, float life) {
    for (int i = 0; i < MAX_BULLETS; ++i) {
        if (g_game.bullets[i].active) continue;
        Bullet *b = &g_game.bullets[i];
        b->active = true; b->sneaky = sneaky; b->spicy = spicy;
        b->mode = mode; b->bounces = bounces; b->life = life; b->speed_mul = 1.0f;
        b->pos = origin;
        b->vel = v3_add(v3_scale(dir, speed), v3_make(0.0f, (mode == GUN_BUBBLE) ? 0.5f : 1.1f, 0.0f));
        return;
    }
}

static RatVec3 rot_y_xz(RatVec3 d, float ang) {
    float c = cosf(ang), s = sinf(ang);
    return v3_make(d.x * c + d.z * s, 0.0f, -d.x * s + d.z * c);
}

static void fire_blaster(RatVec3 aim_dir) {
    Player *pl = &g_game.player;
    bool spicy = (pl->spicy_timer > 0.0f);
    GunMode mode = (pl->gun_timer > 0.0f) ? pl->gun_mode : GUN_NORMAL;
    bool free_ammo = spicy || mode != GUN_NORMAL;
    if (pl->fire_cd > 0.0f || (!free_ammo && pl->ammo <= 0)) return;

    bool sneaky = pl->hiding || pl->ambush_timer > 0.0f;
    if (pl->hiding) { toggle_hide(); pl->ambush_timer = 0.6f; }

    aim_dir.y = 0.0f;
    aim_dir = v3_norm_or(aim_dir, v3_make(sinf(pl->yaw), 0.0f, cosf(pl->yaw)));
    pl->yaw = atan2f(aim_dir.x, aim_dir.z);
    if (!free_ammo) pl->ammo--;

    RatVec3 right = v3_make(aim_dir.z, 0.0f, -aim_dir.x);
    RatVec3 muzzle = v3_add(v3_add(pl->pos, v3_scale(aim_dir, 0.68f)),
                            v3_add(v3_scale(right, 0.22f), v3_make(0.0f, 0.42f, 0.0f)));
    float base_spd = (sneaky || spicy) ? 19.6f : 15.8f;

    switch (mode) {
    case GUN_SPREAD:
        pl->fire_cd = spicy ? 0.14f : 0.26f;
        spawn_bullet_ray(muzzle, rot_y_xz(aim_dir, -0.22f), base_spd, sneaky, spicy, mode, 1, 1.7f);
        spawn_bullet_ray(muzzle, aim_dir,                   base_spd, sneaky, spicy, mode, 1, 1.7f);
        spawn_bullet_ray(muzzle, rot_y_xz(aim_dir,  0.22f), base_spd, sneaky, spicy, mode, 1, 1.7f);
        rat_audio_play(sneaky ? RAT_SFX_SNEAK_PEW : RAT_SFX_PEW);
        break;
    case GUN_BOUNCE:
        pl->fire_cd = spicy ? 0.13f : 0.24f;
        spawn_bullet_ray(muzzle, aim_dir, base_spd * 1.12f, sneaky, spicy, mode, 4, 3.2f);
        rat_audio_play(RAT_SFX_BOING);
        break;
    case GUN_CANNON:
        pl->fire_cd = spicy ? 0.24f : 0.40f;
        spawn_bullet_ray(muzzle, aim_dir, 14.5f, sneaky, spicy, mode, 1, 2.2f);
        rat_audio_play(RAT_SFX_SNEAK_PEW);
        break;
    case GUN_PEPPER:
        pl->fire_cd = spicy ? 0.22f : 0.36f;
        for (int p = -2; p <= 2; ++p) {
            spawn_bullet_ray(muzzle, rot_y_xz(aim_dir, (float)p * 0.14f), rng_range(16.5f, 20.5f),
                             sneaky, true, mode, 0, 0.55f);
        }
        rat_audio_play(RAT_SFX_PEPPER);
        break;
    case GUN_BUBBLE:
        pl->fire_cd = spicy ? 0.18f : 0.30f;
        spawn_bullet_ray(muzzle, aim_dir, 12.2f, sneaky, spicy, mode, 1, 2.4f);
        rat_audio_play(RAT_SFX_BUBBLE);
        break;
    default:
        pl->fire_cd = spicy ? 0.11f : 0.22f;
        spawn_bullet_ray(muzzle, aim_dir, base_spd, sneaky, spicy, GUN_NORMAL, 2, 1.8f);
        rat_audio_play(sneaky ? RAT_SFX_SNEAK_PEW : RAT_SFX_PEW);
        break;
    }

    pl->recoil = (mode == GUN_CANNON || mode == GUN_PEPPER) ? 1.5f : (spicy ? 1.2f : 1.0f);
    pl->squash = (mode == GUN_CANNON) ? -0.38f : -0.26f;
    rat_cam_add_shake(&g_game.cam, (mode == GUN_CANNON || mode == GUN_PEPPER) ? 0.20f : ((sneaky || spicy) ? 0.14f : 0.08f));
    burst_dust(muzzle, mode == GUN_BUBBLE ? 0.72f : 1.0f,
               mode == GUN_BUBBLE ? 0.94f : (spicy || mode == GUN_PEPPER ? 0.38f : 0.88f),
               mode == GUN_BUBBLE ? 1.0f : (spicy || mode == GUN_PEPPER ? 0.16f : 0.26f),
               (sneaky || spicy || mode != GUN_NORMAL) ? 8 : 5);

    for (int i = 0; i < MAX_CATS; ++i) {
        Cat *c = &g_game.cats[i];
        if (!c->active || c->state == CAT_SNEEZED || c->state == CAT_BUBBLED) continue;
        if (dist_xz(c->pos, pl->pos) < 8.5f) {
            if (c->state == CAT_SLEEP) {
                c->state = CAT_ALERT; c->state_timer = 0.55f; c->target = pl->pos; c->vy = 3.8f;
            } else if (c->state == CAT_PATROL) {
                c->state = CAT_ALERT; c->state_timer = 0.42f; c->target = pl->pos; c->vy = 3.6f; c->squash = 0.38f;
            }
        }
    }
}

static void damage_player(RatVec3 from_pos) {
    Player *pl = &g_game.player;
    if (pl->invuln > 0.0f || g_game.game_over) return;
    if (pl->has_shield) {
        pl->has_shield = false;
        pl->invuln = 1.1f;
        rat_cam_add_shake(&g_game.cam, 0.22f);
        rat_audio_play(RAT_SFX_POP_OUT);
        burst_sneeze(pl->pos, true);
        spawn_popup(v3_add(pl->pos, v3_make(0, 1.35f, 0)), "SAVED!", 0.40f,
                    SLUG_FX_OUTLINE | SLUG_FX_POP | SLUG_FX_GRADIENT,
                    1.0f, 0.90f, 0.25f, 0.18f, 0.10f, 0.02f, 1.1f);
        return;
    }

    pl->hp--; pl->invuln = 1.6f; pl->hit_flash = 1.0f; pl->squash = -0.45f; pl->vy = 4.6f;
    g_game.flash_banner = -0.55f;
    rat_cam_add_shake(&g_game.cam, 0.38f);
    g_game.hit_stop = 0.06f;
    rat_audio_play(RAT_SFX_BONK);
    spawn_popup(v3_add(pl->pos, v3_make(0, 1.35f, 0)), "BONK!", 0.46f,
                SLUG_FX_OUTLINE | SLUG_FX_SHADOW | SLUG_FX_POP | SLUG_FX_SHAKE,
                1.0f, 0.34f, 0.42f, 0.18f, 0.03f, 0.06f, 1.05f);

    RatVec3 knock = v3_sub(pl->pos, from_pos);
    knock.y = 0.0f;
    pl->dash_dir = v3_norm_or(knock, v3_make(0.0f, 0.0f, 1.0f));
    pl->dash_timer = 0.18f;
    burst_dust(pl->pos, 1.0f, 0.55f, 0.65f, 14);
    if (pl->hp <= 0) g_game.game_over = true;
}

static Recorder g_recorder;

#define REC_UI_CX_OFF   0.0f
#define REC_UI_CY       34.0f
#define REC_UI_HW       64.0f
#define REC_UI_HH       19.0f

static bool rat_rec_ui_hover(const Platform *plat) {
    float w = (float)(plat->width ? plat->width : 1u);
    float mx = plat->input.mouse_x, my = plat->input.mouse_y;
    return fabsf(mx - (w * 0.5f + REC_UI_CX_OFF)) <= REC_UI_HW &&
           fabsf(my - REC_UI_CY) <= REC_UI_HH;
}

static void update_game(Platform *plat, float dt) {
    MuInputState *in = &plat->input;
    float w = (float)(plat->width ? plat->width : 1u);
    float h = (float)(plat->height ? plat->height : 1u);
    float aspect = w / h;

    if (mu_input_key_pressed(in, MU_KEY_C) || mu_input_key_pressed(in, MU_KEY_TAB)) {
        if (g_game.cam.mode == RAT_CAM_DIORAMA) g_game.cam.chase_yaw = wrap_angle(g_game.player.yaw);
        rat_cam_toggle(&g_game.cam);
        burst_dust(g_game.player.pos, 0.72f, 0.90f, 1.0f, 6);
        rat_audio_play(RAT_SFX_CAM);
    }
    if (mu_input_key_pressed(in, MU_KEY_M)) rat_audio_toggle_mute();
    if (mu_input_key_pressed(in, MU_KEY_P) && !g_game.title_mode && !g_game.game_over) {
        g_game.paused = !g_game.paused;
        rat_audio_play(RAT_SFX_CAM);
    }
    if (mu_input_key_pressed(in, MU_KEY_R)) { game_reset(); return; }
    if (g_game.title_mode) {
        if (mu_input_key_pressed(in, MU_KEY_SPACE) || mu_input_key_pressed(in, MU_KEY_ENTER)) {
            g_game.title_mode = false;
            rat_audio_play(RAT_SFX_POWERUP);
            spawn_popup(v3_add(g_game.player.pos, v3_make(0, 1.55f, 0)), "SQUEAK!", 0.46f,
                        SLUG_FX_OUTLINE | SLUG_FX_SHADOW | SLUG_FX_GRADIENT | SLUG_FX_POP | SLUG_FX_BOUNCE,
                        1.0f, 0.92f, 0.30f, 0.16f, 0.08f, 0.06f, 1.5f);
        }
        g_game.time += dt;
        g_game.cam.mode = RAT_CAM_DIORAMA;
        g_game.cam.blend = 0.0f;
        g_game.cam.dio_yaw = RAT_PI + sinf(g_game.time * 0.22f) * 0.48f;
        g_game.cam.dio_dist = 20.5f;
        g_game.cam.dio_pitch = 0.72f;
        rat_cam_update(&g_game.cam, dt, v3_make(sinf(g_game.time * 0.18f) * 4.5f, 0.5f, 0.0f), 0.0f, false, aspect);
        return;
    }
    if (fabsf(in->wheel_y) > 0.001f) rat_cam_zoom(&g_game.cam, in->wheel_y);

    bool over_rec_ui = rat_rec_ui_hover(plat);
    float orbit_yaw = 0.0f, orbit_pitch = 0.0f;
    if (mu_input_key_down(in, MU_KEY_Q)) orbit_yaw += 2.2f * dt;
    if (mu_input_key_down(in, MU_KEY_E)) orbit_yaw -= 2.2f * dt;
    float mdx = 0.0f, mdy = 0.0f;
    if (g_game.has_prev_mouse) { mdx = in->mouse_x - g_game.prev_mx; mdy = in->mouse_y - g_game.prev_my; }
    g_game.prev_mx = in->mouse_x; g_game.prev_my = in->mouse_y; g_game.has_prev_mouse = true;
    if (g_game.cam.mode == RAT_CAM_CHASE && (mu_input_mouse_down(in, MU_MOUSE_RIGHT) || g_game.mouse_locked)) {
        orbit_yaw -= mdx * 0.0065f; orbit_pitch += mdy * 0.0045f;
    }
    if (fabsf(orbit_yaw) > 1e-5f || fabsf(orbit_pitch) > 1e-5f) rat_cam_orbit(&g_game.cam, orbit_yaw, orbit_pitch);

    if (g_game.paused) {
        rat_cam_update(&g_game.cam, dt, g_game.player.pos, g_game.player.yaw, g_game.player.hiding, aspect);
        return;
    }

    g_game.time += dt;
    if (g_game.flash_banner > 0.0f) g_game.flash_banner = fmaxf(0.0f, g_game.flash_banner - dt);
    if (g_game.flash_banner < 0.0f) g_game.flash_banner = fminf(0.0f, g_game.flash_banner + dt);
    if (g_game.combo_timer > 0.0f) {
        g_game.combo_timer -= dt;
        if (g_game.combo_timer <= 0.0f) g_game.combo_count = 0;
    }
    if (g_game.fever_timer > 0.0f) {
        g_game.fever_timer -= dt;
        g_game.fever_confetti_cd -= dt;
        if (g_game.fever_confetti_cd <= 0.0f) {
            g_game.fever_confetti_cd = 0.08f;
            spawn_puff(v3_add(g_game.player.pos, v3_make(rng_range(-4.5f, 4.5f), 4.5f, rng_range(-4.5f, 4.5f))),
                       v3_make(rng_range(-1.0f, 1.0f), rng_range(-1.0f, 0.5f), rng_range(-1.0f, 1.0f)),
                       rng_range(0.14f, 0.24f), 1.0f, rng_range(0.65f, 0.96f), rng_range(0.14f, 0.45f),
                       1.4f, 0.8f, 3.8f, 0.0f, MESH_CHEESE);
        }
    }
    for (int i = 0; i < MAX_DECALS; ++i) {
        if (!g_game.decals[i].active) continue;
        g_game.decals[i].life -= dt;
        if (g_game.decals[i].life <= 0.0f) g_game.decals[i].active = false;
    }
    for (int i = 0; i < MAX_RINGS; ++i) {
        ShockRing *sr = &g_game.rings[i];
        if (!sr->active) continue;
        sr->life -= dt;
        if (sr->life <= 0.0f) { sr->active = false; continue; }
        float k = 1.0f - (sr->life / sr->max_life);
        sr->radius = sr->max_radius * (0.15f + 0.85f * (1.0f - (1.0f - k) * (1.0f - k)));
    }

    /* Always drift golden sunbeam dust motes & popups */
    for (int i = 0; i < MAX_DUST; ++i) {
        DustMote *d = &g_game.dust[i];
        d->phase += dt * d->speed;
        d->pos.x += sinf(d->phase * 0.7f) * 0.14f * dt;
        d->pos.y += cosf(d->phase * 0.9f) * 0.10f * dt;
        d->pos.z += sinf(d->phase * 0.5f + 1.4f) * 0.14f * dt;
    }
    for (int i = 0; i < MAX_POPUPS; ++i) {
        Popup *p = &g_game.popups[i];
        if (!p->active) continue;
        p->life -= dt;
        if (p->life <= 0.0f) { p->active = false; continue; }
        p->pos.y += p->vy * dt;
        p->vy *= expf(-dt * 2.2f);
    }

    if (g_game.hit_stop > 0.0f) {
        g_game.hit_stop -= dt;
        rat_cam_update(&g_game.cam, dt, g_game.player.pos, g_game.player.yaw, g_game.player.hiding, aspect);
        return;
    }

    for (int i = 0; i < MAX_PARTICLES; ++i) {
        Particle *p = &g_game.particles[i];
        if (!p->active) continue;
        p->life -= dt;
        if (p->life <= 0.0f) { p->active = false; continue; }
        p->vel.y -= p->gravity * dt;
        p->pos = v3_add(p->pos, v3_scale(p->vel, dt));
        if (p->pos.y < 0.08f) { p->pos.y = 0.08f; p->vel.y = fabsf(p->vel.y) * 0.35f; p->vel.x *= 0.72f; p->vel.z *= 0.72f; }
        p->scale = fmaxf(0.03f, p->scale + p->grow * dt);
        p->yaw += p->spin * dt;
    }

    if (g_game.game_over) {
        rat_audio_set_tension(0.0f);
        rat_cam_update(&g_game.cam, dt, g_game.player.pos, g_game.player.yaw, false, aspect);
        return;
    }

    Player *pl = &g_game.player;
    pl->fire_cd      = fmaxf(0.0f, pl->fire_cd - dt);
    pl->dash_cd      = fmaxf(0.0f, pl->dash_cd - dt);
    pl->decoy_cd     = fmaxf(0.0f, pl->decoy_cd - dt);
    pl->catnip_cd    = fmaxf(0.0f, pl->catnip_cd - dt);
    pl->laser_cd     = fmaxf(0.0f, pl->laser_cd - dt);
    pl->butter_timer = fmaxf(0.0f, pl->butter_timer - dt);
    pl->blink_timer += dt;
    pl->paw_timer   -= dt;
    pl->spicy_timer  = fmaxf(0.0f, pl->spicy_timer - dt);
    pl->gun_timer    = fmaxf(0.0f, pl->gun_timer - dt);
    if (pl->gun_timer <= 0.0f) pl->gun_mode = GUN_NORMAL;
    pl->invuln       = fmaxf(0.0f, pl->invuln - dt);
    pl->recoil       = fmaxf(0.0f, pl->recoil - dt * 5.2f);
    pl->ambush_timer = fmaxf(0.0f, pl->ambush_timer - dt);
    pl->hit_flash    = fmaxf(0.0f, pl->hit_flash - dt * 4.0f);
    pl->cheese_joy   = fmaxf(0.0f, pl->cheese_joy - dt * 1.4f);
    pl->squash      *= expf(-dt * 11.0f);

    if (pl->ammo < PLAYER_MAX_AMMO) {
        float regen_mul = 1.0f;
        if (pl->hiding) regen_mul = (g_game.hides[pl->hide_idx].kind == HIDE_CHEESE_FORT) ? 4.2f : 2.4f;
        if (g_game.fever_timer > 0.0f) regen_mul = 4.5f;
        pl->ammo_regen += dt * regen_mul;
        if (pl->ammo_regen >= 0.78f) { pl->ammo_regen = 0.0f; pl->ammo++; }
    } else pl->ammo_regen = 0.0f;

    RatVec3 fwd, right;
    rat_cam_move_basis(&g_game.cam, &fwd, &right);
    float ix = 0.0f, iz = 0.0f;
    if (mu_input_key_down(in, MU_KEY_W) || mu_input_key_down(in, MU_KEY_UP))    iz += 1.0f;
    if (mu_input_key_down(in, MU_KEY_S) || mu_input_key_down(in, MU_KEY_DOWN))  iz -= 1.0f;
    if (mu_input_key_down(in, MU_KEY_D) || mu_input_key_down(in, MU_KEY_RIGHT)) ix += 1.0f;
    if (mu_input_key_down(in, MU_KEY_A) || mu_input_key_down(in, MU_KEY_LEFT))  ix -= 1.0f;
    RatVec3 move = v3_add(v3_scale(fwd, iz), v3_scale(right, ix));
    float move_len = v3_len(move);
    if (move_len > 0.01f) move = v3_scale(move, 1.0f / move_len);

    if ((mu_input_key_pressed(in, MU_KEY_LEFT_SHIFT) || mu_input_key_pressed(in, MU_KEY_RIGHT_SHIFT)) &&
        pl->dash_cd <= 0.0f && !pl->hiding) {
        pl->dash_dir = (move_len > 0.01f) ? move : v3_make(sinf(pl->yaw), 0.0f, cosf(pl->yaw));
        pl->dash_timer = 0.16f; pl->dash_cd = 0.85f; pl->squash = 0.36f;
        burst_dust(pl->pos, 0.98f, 0.94f, 0.85f, 8);
        rat_audio_play(RAT_SFX_SQUEAK);
    }

    if (pl->hiding) {
        HidingSpot *hs = &g_game.hides[pl->hide_idx];
        if (hs->can_creep && move_len > 0.05f) {
            hs->pos = v3_add(hs->pos, v3_scale(move, 1.45f * dt));
            resolve_arena_circle(&hs->pos, hs->radius * 0.72f, true, pl->hide_idx);
            pl->pos = hs->pos;
            hs->wiggle = fmaxf(hs->wiggle, 0.65f);
            pl->yaw = lerp_angle(pl->yaw, atan2f(move.x, move.z), dt * 6.0f);
        }
    } else if (pl->dash_timer > 0.0f) {
        pl->dash_timer -= dt;
        pl->pos = v3_add(pl->pos, v3_scale(pl->dash_dir, 14.5f * dt));
        resolve_arena_circle(&pl->pos, PLAYER_RADIUS, false, -1);
    } else {
        float spd = 6.4f;
        if (pl->butter_timer > 0.0f) spd *= 1.48f;
        if (g_game.fever_timer > 0.0f) spd *= 1.24f;
        if (g_game.heist.carried) spd *= 0.86f;
        pl->pos = v3_add(pl->pos, v3_scale(move, spd * dt));
        resolve_arena_circle(&pl->pos, PLAYER_RADIUS, false, -1);
        if (move_len > 0.05f) {
            pl->walk_phase += dt * (pl->butter_timer > 0.0f ? 20.0f : 15.0f);
            if (g_game.cam.mode == RAT_CAM_CHASE) pl->yaw = lerp_angle(pl->yaw, atan2f(move.x, move.z), dt * 12.0f);
            if (pl->paw_timer <= 0.0f && (pl->butter_timer > 0.0f || g_game.fever_timer > 0.0f || rng_f01() < 0.35f)) {
                pl->paw_timer = 0.16f;
                spawn_decal(pl->pos, pl->yaw, 0.42f, 1.0f, 0.84f, 0.24f, 0.42f, 7.5f, 1.0f);
            }
        }
    }

    /* Check butter pat turbo pads! */
    if (!pl->hiding) {
        for (int bp = 0; bp < MAX_BUTTER_PATS; ++bp) {
            if (dist_xz(pl->pos, g_game.butter_pats[bp]) < 1.05f && pl->butter_timer < 0.8f) {
                pl->butter_timer = 2.6f;
                rat_audio_play(RAT_SFX_SLIP);
                burst_dust(pl->pos, 1.0f, 0.92f, 0.36f, 8);
                spawn_popup(v3_add(pl->pos, v3_make(0, 1.35f, 0)), "ZOOM!", 0.32f,
                            SLUG_FX_OUTLINE | SLUG_FX_POP, 1.0f, 0.92f, 0.32f, 0.18f, 0.10f, 0.02f, 0.85f);
            }
        }
    }

    /* Golden Heist Mega-Wedge pickup & mouse-hole delivery! */
    if (g_game.heist.active) {
        g_game.heist.phase += dt * 2.8f;
        if (!g_game.heist.carried && !pl->hiding && dist_xz(pl->pos, g_game.heist.pos) < 1.35f) {
            g_game.heist.carried = true;
            rat_audio_play(RAT_SFX_POWERUP);
            spawn_ring(pl->pos, 0.4f, 3.6f, 1.0f, 0.88f, 0.24f, 0.5f);
            spawn_popup(v3_add(pl->pos, v3_make(0, 1.85f, 0)), "YOINK! HOLE!", 0.40f,
                        SLUG_FX_OUTLINE | SLUG_FX_SHADOW | SLUG_FX_GRADIENT | SLUG_FX_POP,
                        1.0f, 0.90f, 0.22f, 0.18f, 0.08f, 0.02f, 1.5f);
        } else if (g_game.heist.carried) {
            g_game.heist.pos = v3_add(pl->pos, v3_make(0, 1.15f, 0));
            for (int hi = 0; hi < 3; ++hi) {
                if (dist_xz(pl->pos, kMouseHoles[hi]) < 2.2f) {
                    g_game.heist.active = false; g_game.heist.carried = false;
                    g_game.heist.respawn_timer = 14.0f;
                    g_game.heists_done++;
                    g_game.score += 500;
                    if (pl->hp < PLAYER_MAX_HP) pl->hp++;
                    save_best_score();
                    g_game.flash_banner = 0.85f;
                    rat_audio_play(RAT_SFX_HEIST);
                    burst_sneeze(kMouseHoles[hi], true);
                    spawn_ring(kMouseHoles[hi], 0.5f, 5.5f, 1.0f, 0.88f, 0.24f, 0.65f);
                    spawn_popup(v3_add(kMouseHoles[hi], v3_make(0, 2.0f, 0)), "HEIST +500!", 0.50f,
                                SLUG_FX_OUTLINE | SLUG_FX_SHADOW | SLUG_FX_GRADIENT | SLUG_FX_POP | SLUG_FX_BOUNCE,
                                1.0f, 0.92f, 0.24f, 0.18f, 0.08f, 0.02f, 2.0f);
                    break;
                }
            }
        }
    } else {
        g_game.heist.respawn_timer -= dt;
        if (g_game.heist.respawn_timer <= 0.0f) {
            g_game.heist.active = true; g_game.heist.carried = false;
            float side = (pl->pos.x < 0.0f) ? 14.8f : -14.8f;
            g_game.heist.pos = v3_make(side, 0.0f, rng_range(-8.5f, 8.5f));
            spawn_popup(v3_add(g_game.heist.pos, v3_make(0, 1.8f, 0)), "GOLD CHEESE!", 0.42f,
                        SLUG_FX_OUTLINE | SLUG_FX_BOUNCE, 1.0f, 0.90f, 0.24f, 0.18f, 0.08f, 0.02f, 1.6f);
        }
    }

    /* Update wiggling laser dot */
    if (g_game.laser.active) {
        g_game.laser.life -= dt;
        g_game.laser.phase += dt * 4.2f;
        if (g_game.laser.life <= 0.0f) g_game.laser.active = false;
        else {
            g_game.laser.pos.x = clampf(g_game.laser.center.x + sinf(g_game.laser.phase * 1.7f) * 2.2f, -ARENA_HX + 1.0f, ARENA_HX - 1.0f);
            g_game.laser.pos.z = clampf(g_game.laser.center.z + cosf(g_game.laser.phase * 2.3f) * 1.8f, -ARENA_HZ + 1.0f, ARENA_HZ - 1.0f);
        }
    }

    float target_run = (!pl->hiding && (move_len > 0.05f || pl->dash_timer > 0.0f)) ? 1.0f : 0.0f;
    pl->run_blend += (target_run - pl->run_blend) * clampf(dt * 12.0f, 0.0f, 1.0f);
    if (pl->dash_timer > 0.0f) pl->walk_phase += dt * 24.0f;

    if (!pl->hiding && (pl->pos.y > 0.0f || pl->vy > 0.0f)) {
        pl->vy -= 18.0f * dt;
        pl->pos.y += pl->vy * dt;
        if (pl->pos.y <= 0.0f) { pl->pos.y = 0.0f; pl->vy = 0.0f; pl->squash = -0.25f; }
    }

    RatVec3 aim_dir = fwd;
    if (g_game.cam.mode == RAT_CAM_DIORAMA) {
        RatVec3 hit;
        if (rat_cam_screen_to_ground(&g_game.cam, in->mouse_x, in->mouse_y, w, h, 0.35f, &hit)) {
            RatVec3 d = v3_sub(hit, pl->pos); d.y = 0.0f;
            if (v3_len(d) > 0.08f) {
                aim_dir = v3_norm_or(d, fwd);
                if (!pl->hiding) pl->yaw = lerp_angle(pl->yaw, atan2f(aim_dir.x, aim_dir.z), dt * 18.0f);
            }
        }
    } else if (!over_rec_ui && (mu_input_mouse_down(in, MU_MOUSE_LEFT) || mu_input_key_down(in, MU_KEY_F))) {
        pl->yaw = atan2f(aim_dir.x, aim_dir.z);
    }

    /* Update wind-up decoy mouse */
    if (g_game.decoy.active) {
        DecoyMouse *dm = &g_game.decoy;
        dm->life -= dt;
        dm->phase += dt * 18.0f;
        if (dm->life <= 0.0f) {
            burst_dust(dm->pos, 0.65f, 0.96f, 0.85f, 10);
            dm->active = false;
        } else if (dm->pos.y > 0.02f || dm->vel.y > 0.0f) {
            dm->vel.y -= 16.0f * dt;
            dm->pos = v3_add(dm->pos, v3_scale(dm->vel, dt));
            if (dm->pos.y < 0.0f) { dm->pos.y = 0.0f; dm->vel.y = 0.0f; dm->vel.x *= 0.2f; dm->vel.z *= 0.2f; }
            resolve_arena_circle(&dm->pos, 0.35f, false, -1);
        } else {
            dm->yaw += 3.2f * dt;
            dm->pos = v3_add(dm->pos, v3_scale(v3_make(sinf(dm->yaw), 0.0f, cosf(dm->yaw)), 2.2f * dt));
            resolve_arena_circle(&dm->pos, 0.35f, false, -1);
        }
    }

    g_game.nearest_hide = -1;
    float best_d = 1e9f;
    for (int i = 0; i < MAX_HIDING; ++i) {
        HidingSpot *hs = &g_game.hides[i];
        hs->wiggle = fmaxf(0.0f, hs->wiggle - dt * 2.2f);
        hs->wiggle_phase += dt * 14.0f;
        hs->suspicion = fmaxf(0.0f, hs->suspicion - dt * 0.25f);
        float d = dist_xz(pl->pos, hs->pos) - hs->radius;
        if (d < 1.15f && d < best_d) { best_d = d; g_game.nearest_hide = i; }
    }

    if (mu_input_key_pressed(in, MU_KEY_SPACE)) toggle_hide();
    if (mu_input_key_pressed(in, MU_KEY_G)) toss_decoy(aim_dir);
    if (mu_input_key_pressed(in, MU_KEY_B)) toss_catnip(aim_dir);
    if (mu_input_key_pressed(in, MU_KEY_T)) fire_laser(aim_dir);
    if (!over_rec_ui && (mu_input_mouse_down(in, MU_MOUSE_LEFT) || mu_input_key_down(in, MU_KEY_F))) fire_blaster(aim_dir);

    g_game.hide_dim += ((pl->hiding ? 1.0f : 0.0f) - g_game.hide_dim) * clampf(dt * 8.0f, 0.0f, 1.0f);

    /* Update player cheese bullets (all 6 gun modes!) */
    for (int i = 0; i < MAX_BULLETS; ++i) {
        Bullet *b = &g_game.bullets[i];
        if (!b->active) continue;
        b->life -= dt;
        if (b->life <= 0.0f) { b->active = false; continue; }
        b->vel.y -= (b->mode == GUN_BUBBLE ? 0.6f : (b->mode == GUN_BOUNCE ? 3.5f : 6.5f)) * dt;
        b->pos = v3_add(b->pos, v3_scale(b->vel, dt));
        if (b->pos.y < 0.18f) {
            b->pos.y = 0.18f; b->vel.y = fabsf(b->vel.y) * (b->mode == GUN_BOUNCE ? 0.92f : 0.65f);
            if (--b->bounces < 0) { burst_dust(b->pos, 1.0f, b->spicy ? 0.35f : 0.85f, 0.22f, 6); b->active = false; continue; }
            if (b->mode == GUN_BOUNCE) rat_audio_play(RAT_SFX_BOING);
        }
        bool bounced_wall = false;
        if (fabsf(b->pos.x) > ARENA_HX - 0.18f) {
            if (b->mode == GUN_BOUNCE && b->bounces > 0) {
                b->pos.x = clampf(b->pos.x, -ARENA_HX + 0.20f, ARENA_HX - 0.20f);
                b->vel.x = -b->vel.x * 1.05f; b->bounces--; bounced_wall = true;
                rat_audio_play(RAT_SFX_BOING);
            } else { burst_dust(b->pos, 1.0f, b->spicy ? 0.35f : 0.85f, 0.22f, 6); b->active = false; continue; }
        }
        if (fabsf(b->pos.z) > ARENA_HZ - 0.18f) {
            if (b->mode == GUN_BOUNCE && b->bounces > 0) {
                b->pos.z = clampf(b->pos.z, -ARENA_HZ + 0.20f, ARENA_HZ - 0.20f);
                b->vel.z = -b->vel.z * 1.05f; b->bounces--; bounced_wall = true;
                rat_audio_play(RAT_SFX_BOING);
            } else { burst_dust(b->pos, 1.0f, b->spicy ? 0.35f : 0.85f, 0.22f, 6); b->active = false; continue; }
        }
        if (bounced_wall) burst_dust(b->pos, 0.65f, 1.0f, 0.55f, 5);

        bool hit_obs = false;
        for (int o = 0; o < g_game.num_obstacles; ++o) {
            const Obstacle *ob = &g_game.obstacles[o];
            if (b->pos.y < ob->height && fabsf(b->pos.x - ob->x) < ob->hx + 0.18f && fabsf(b->pos.z - ob->z) < ob->hz + 0.18f) {
                if (b->mode == GUN_BOUNCE && b->bounces > 0) {
                    float dx = fabsf(b->pos.x - ob->x) - ob->hx;
                    float dz = fabsf(b->pos.z - ob->z) - ob->hz;
                    if (dx > dz) b->vel.x = -b->vel.x * 1.04f;
                    else         b->vel.z = -b->vel.z * 1.04f;
                    b->bounces--;
                    rat_audio_play(RAT_SFX_BOING);
                    burst_dust(b->pos, 0.65f, 1.0f, 0.55f, 5);
                } else { hit_obs = true; break; }
            }
        }
        if (hit_obs) { burst_dust(b->pos, 1.0f, 0.85f, 0.25f, 6); b->active = false; continue; }

        if (rng_f01() < (b->mode == GUN_BUBBLE ? 0.22f : 0.40f)) {
            float pr = (b->mode == GUN_BUBBLE) ? 0.72f : (b->mode == GUN_BOUNCE ? 0.55f : 1.0f);
            float pg = (b->mode == GUN_BUBBLE) ? 0.94f : (b->mode == GUN_BOUNCE ? 1.0f : (b->spicy ? 0.36f : 0.88f));
            float pb = (b->mode == GUN_BUBBLE) ? 1.0f  : (b->mode == GUN_BOUNCE ? 0.40f : (b->spicy ? 0.14f : 0.22f));
            spawn_puff(b->pos, v3_make(rng_range(-0.4f, 0.4f), rng_range(0.2f, 0.9f), rng_range(-0.4f, 0.4f)),
                       b->mode == GUN_CANNON ? 0.18f : (b->spicy ? 0.12f : 0.09f), pr, pg, pb,
                       0.24f, 0.65f, 0.4f, -0.12f, MESH_SPHERE);
        }

        float b_rad = (b->mode == GUN_CANNON) ? 0.52f : ((b->mode == GUN_BUBBLE) ? 0.42f : 0.30f);
        for (int c_idx = 0; c_idx < MAX_CATS; ++c_idx) {
            Cat *c = &g_game.cats[c_idx];
            if (!c->active || c->state == CAT_SNEEZED) continue;
            if (dist_xz(b->pos, c->pos) < c->radius + b_rad && b->pos.y < (c->breed == BREED_BOSS ? 2.2f : 1.45f)) {
                /* Milk Bubble Trap freezes cats floating in place! */
                if (b->mode == GUN_BUBBLE) {
                    c->state = CAT_BUBBLED; c->bubble_timer = (c->breed == BREED_BOSS) ? 2.2f : 4.2f;
                    c->vy = 2.6f; c->hit_flash = 0.6f; c->squash = 0.28f;
                    b->active = false;
                    rat_audio_play(RAT_SFX_BUBBLE);
                    burst_dust(c->pos, 0.72f, 0.94f, 1.0f, 10);
                    spawn_popup(v3_add(c->pos, v3_make(0, 1.6f, 0)), "BUBBLE!", 0.34f,
                                SLUG_FX_OUTLINE | SLUG_FX_POP | SLUG_FX_WAVE,
                                0.65f, 0.94f, 1.0f, 0.06f, 0.16f, 0.24f, 1.1f);
                    break;
                }

                int dmg = (b->sneaky ? 2 : 1) + (b->spicy ? 1 : 0) + (b->mode == GUN_CANNON ? 2 : 0);
                if (c->state == CAT_BUBBLED) dmg += 1;
                bool is_cannon = (b->mode == GUN_CANNON);
                RatVec3 push = v3_norm_or(v3_make(b->vel.x, 0.0f, b->vel.z), v3_make(0, 0, 1));
                b->active = false;

                /* Mega Gouda splashes nearby cats! */
                int start_k = is_cannon ? 0 : c_idx;
                int end_k   = is_cannon ? MAX_CATS : (c_idx + 1);
                if (is_cannon) {
                    burst_sneeze(c->pos, true);
                    rat_cam_add_shake(&g_game.cam, 0.34f);
                }
                for (int k = start_k; k < end_k; ++k) {
                    Cat *tc = &g_game.cats[k];
                    if (!tc->active || tc->state == CAT_SNEEZED) continue;
                    if (is_cannon && dist_xz(tc->pos, c->pos) > 2.65f) continue;

                    tc->hp -= (k == c_idx) ? dmg : 2;
                    tc->hit_flash = 1.0f; tc->squash = 0.52f; tc->sneeze_squint = 0.8f;
                    tc->vy = (tc->breed == BREED_BOSS) ? 2.8f : 4.8f;
                    tc->vel = v3_scale(push, (tc->breed == BREED_BOSS) ? 2.6f : (is_cannon ? 7.8f : 5.2f));
                    g_game.hit_stop = (b->sneaky || is_cannon) ? 0.05f : 0.025f;
                    rat_cam_add_shake(&g_game.cam, (b->sneaky || is_cannon) ? 0.28f : 0.14f);

                    if (tc->hp <= 0) {
                        bool was_boss = (tc->breed == BREED_BOSS);
                        tc->state = CAT_SNEEZED; tc->state_timer = was_boss ? 2.8f : 2.4f;
                        tc->vy = 6.2f; tc->vel = v3_scale(push, 6.8f); tc->sneeze_squint = 1.0f;
                        g_game.cats_sneezed++;
                        g_game.combo_count++;
                        if (g_game.combo_count > 5) g_game.combo_count = 5;
                        g_game.combo_timer = 4.6f;
                        if (g_game.combo_count == 4 && g_game.fever_timer <= 0.0f) {
                            g_game.fever_timer = 6.5f;
                            g_game.flash_banner = 0.8f;
                            rat_audio_play(RAT_SFX_FEVER);
                            spawn_popup(v3_add(pl->pos, v3_make(0, 2.25f, 0)), "CHEDDAR FEVER!", 0.48f,
                                        SLUG_FX_OUTLINE | SLUG_FX_SHADOW | SLUG_FX_GRADIENT | SLUG_FX_POP | SLUG_FX_SHAKE,
                                        1.0f, 0.90f, 0.22f, 0.20f, 0.08f, 0.02f, 1.8f);
                        }
                        int mult = (g_game.combo_count > 1) ? g_game.combo_count : 1;
                        if (g_game.fever_timer > 0.0f) mult *= 2;
                        int base_pts = was_boss ? 600 : (b->sneaky ? 200 : (tc->breed == BREED_KITTEN ? 75 : 120));
                        g_game.score += base_pts * mult;
                        save_best_score();
                        if (b->sneaky) { g_game.sneak_bonks++; g_game.flash_banner = 0.7f; }
                        burst_sneeze(tc->pos, b->sneaky || was_boss || is_cannon);
                        spawn_ring(tc->pos, 0.35f, was_boss ? 5.2f : 2.8f, 1.0f, 0.88f, 0.26f, 0.42f);
                        spawn_decal(tc->pos, rng_range(0, 6.28f), was_boss ? 2.8f : 1.45f, 1.0f, 0.86f, 0.28f, 0.42f, 9.0f, 1.0f);
                        rat_audio_play(RAT_SFX_SNEEZE);

                        if (was_boss) {
                            for (int pk = 0; pk < 4; ++pk) {
                                PickupKind rpk = (pk == 0) ? PICK_SHIELD : ((pk == 1) ? PICK_CANNON : ((pk == 2) ? PICK_SPREAD : PICK_CHEESE));
                                spawn_pickup(v3_add(tc->pos, v3_make(rng_range(-1.8f, 1.8f), 0, rng_range(-1.8f, 1.8f))), rpk, 26.0f);
                            }
                            spawn_popup(v3_add(tc->pos, v3_make(0, 2.2f, 0)), "MEGA BONK!", 0.50f,
                                        SLUG_FX_OUTLINE | SLUG_FX_SHADOW | SLUG_FX_GRADIENT | SLUG_FX_POP | SLUG_FX_SHAKE,
                                        1.0f, 0.90f, 0.22f, 0.18f, 0.06f, 0.02f, 1.8f);
                        } else if (b->sneaky) {
                            spawn_pickup(tc->pos, PICK_CHEESE, 20.0f);
                            spawn_popup(v3_add(tc->pos, v3_make(0, 1.55f, 0)), "SNEAKY! x2", 0.42f,
                                        SLUG_FX_OUTLINE | SLUG_FX_SHADOW | SLUG_FX_GRADIENT | SLUG_FX_POP | SLUG_FX_BOUNCE,
                                        1.0f, 0.92f, 0.26f, 0.18f, 0.08f, 0.02f, 1.35f);
                        } else {
                            if (rng_f01() < 0.7f) spawn_pickup(tc->pos, PICK_CHEESE, 20.0f);
                            spawn_popup(v3_add(tc->pos, v3_make(0, 1.45f, 0)), is_cannon ? "GOUDA BOOM!" : "ACHOO!", 0.38f,
                                        SLUG_FX_OUTLINE | SLUG_FX_SHADOW | SLUG_FX_POP | SLUG_FX_SHAKE,
                                        1.0f, 0.96f, 0.82f, 0.24f, 0.10f, 0.04f, 1.05f);
                        }

                        int new_wave = 1 + g_game.cats_sneezed / 7;
                        if (new_wave > g_game.wave) {
                            g_game.wave = new_wave;
                            char wbuf[24];
                            snprintf(wbuf, sizeof(wbuf), "WAVE %d!", g_game.wave);
                            spawn_popup(v3_add(pl->pos, v3_make(0, 1.85f, 0)), wbuf, 0.46f,
                                        SLUG_FX_OUTLINE | SLUG_FX_SHADOW | SLUG_FX_GRADIENT | SLUG_FX_POP,
                                        0.45f, 0.96f, 1.0f, 0.06f, 0.12f, 0.22f, 1.6f);
                            if (g_game.wave % 3 == 0 && g_game.last_boss_wave != g_game.wave && !has_active_boss()) {
                                g_game.last_boss_wave = g_game.wave;
                                spawn_cat(true);
                            }
                        }
                    } else {
                        tc->state = (tc->breed == BREED_LOAF) ? CAT_ROLL : CAT_ALERT;
                        tc->state_timer = (tc->breed == BREED_LOAF) ? 2.4f : 0.55f;
                        if (tc->breed == BREED_LOAF) {
                            tc->roll_dir = v3_norm_or(v3_sub(pl->pos, tc->pos), v3_make(0, 0, 1));
                            tc->roll_dir.y = 0.0f;
                            rat_audio_play(RAT_SFX_BOWL);
                            spawn_popup(v3_add(tc->pos, v3_make(0, 1.5f, 0)), "BOWL!", 0.36f,
                                        SLUG_FX_OUTLINE | SLUG_FX_POP | SLUG_FX_SHAKE,
                                        1.0f, 0.68f, 0.24f, 0.22f, 0.08f, 0.02f, 1.0f);
                        } else {
                            tc->target = pl->pos;
                            burst_sneeze(tc->pos, false);
                            rat_audio_play(RAT_SFX_SNEEZE);
                            spawn_popup(v3_add(tc->pos, v3_make(0, tc->breed == BREED_BOSS ? 2.1f : 1.4f, 0)), "TCHOO!", 0.30f,
                                        SLUG_FX_OUTLINE | SLUG_FX_POP, 1.0f, 0.88f, 0.55f, 0.20f, 0.08f, 0.04f, 0.85f);
                        }
                    }
                }
                break;
            }
        }
    }

    /* Update boss bouncing yarn balls */
    for (int i = 0; i < MAX_YARNS; ++i) {
        YarnBall *y = &g_game.yarns[i];
        if (!y->active) continue;
        y->life -= dt;
        y->spin += dt * 9.0f;
        if (y->life <= 0.0f) { y->active = false; continue; }
        y->vel.y -= 13.0f * dt;
        y->pos = v3_add(y->pos, v3_scale(y->vel, dt));
        if (y->pos.y < 0.0f) { y->pos.y = 0.0f; y->vel.y = fabsf(y->vel.y) * 0.78f; }
        if (fabsf(y->pos.x) > ARENA_HX - 0.35f) y->vel.x = -y->vel.x;
        if (fabsf(y->pos.z) > ARENA_HZ - 0.35f) y->vel.z = -y->vel.z;
        if (!pl->hiding && dist_xz(y->pos, pl->pos) < 0.72f && y->pos.y < 0.9f) {
            y->active = false;
            damage_player(y->pos);
        }
    }

    /* Update pickups (cheese, jalapeno, shield + 5 gun power-up modes!) */
    for (int i = 0; i < MAX_PICKUPS; ++i) {
        Pickup *ch = &g_game.pickups[i];
        if (!ch->active) continue;
        ch->phase += dt * 3.4f;
        ch->life -= dt;
        if (ch->life <= 0.0f) { ch->active = false; continue; }
        if (!pl->hiding && dist_xz(pl->pos, ch->pos) < 1.15f) {
            ch->active = false;
            pl->cheese_joy = 1.0f;
            if (ch->kind == PICK_CHEESE) {
                g_game.score += 50; g_game.cheese_collected++;
                pl->ammo = PLAYER_MAX_AMMO;
                if (g_game.cheese_collected % 5 == 0 && pl->hp < PLAYER_MAX_HP) {
                    pl->hp++;
                    spawn_popup(v3_add(pl->pos, v3_make(0, 1.45f, 0)), "HP +1!", 0.38f,
                                SLUG_FX_OUTLINE | SLUG_FX_POP, 1.0f, 0.45f, 0.65f, 0.2f, 0.05f, 0.1f, 1.2f);
                } else {
                    spawn_popup(v3_add(ch->pos, v3_make(0, 1.05f, 0)), "YUM!", 0.32f,
                                SLUG_FX_OUTLINE | SLUG_FX_POP, 1.0f, 0.90f, 0.28f, 0.2f, 0.1f, 0.02f, 0.9f);
                }
                burst_dust(ch->pos, 1.0f, 0.88f, 0.22f, 10);
                rat_audio_play(RAT_SFX_CHEESE);
            } else if (ch->kind == PICK_JALAPENO) {
                pl->spicy_timer = 7.5f; pl->ammo = PLAYER_MAX_AMMO; g_game.score += 75;
                burst_dust(ch->pos, 1.0f, 0.32f, 0.18f, 14); rat_audio_play(RAT_SFX_POWERUP);
                spawn_popup(v3_add(pl->pos, v3_make(0, 1.45f, 0)), "SPICY!", 0.42f,
                            SLUG_FX_OUTLINE | SLUG_FX_SHADOW | SLUG_FX_GRADIENT | SLUG_FX_POP | SLUG_FX_SHAKE,
                            1.0f, 0.38f, 0.14f, 0.22f, 0.04f, 0.02f, 1.3f);
            } else if (ch->kind == PICK_SHIELD) {
                pl->has_shield = true; g_game.score += 75;
                burst_dust(ch->pos, 1.0f, 0.92f, 0.35f, 14); rat_audio_play(RAT_SFX_POWERUP);
                spawn_popup(v3_add(pl->pos, v3_make(0, 1.45f, 0)), "SHIELD!", 0.42f,
                            SLUG_FX_OUTLINE | SLUG_FX_SHADOW | SLUG_FX_POP | SLUG_FX_WAVE,
                            1.0f, 0.92f, 0.38f, 0.18f, 0.12f, 0.02f, 1.3f);
            } else {
                const char *label = "POWER!"; float pr = 1, pg = 0.85f, pb = 0.25f;
                if (ch->kind == PICK_SPREAD)      { pl->gun_mode = GUN_SPREAD; pl->gun_timer = 8.5f; label = "SPREAD!"; pr = 1.0f; pg = 0.84f; pb = 0.22f; }
                else if (ch->kind == PICK_BOUNCE) { pl->gun_mode = GUN_BOUNCE; pl->gun_timer = 9.0f; label = "BOING!";  pr = 0.48f; pg = 1.0f; pb = 0.44f; }
                else if (ch->kind == PICK_CANNON) { pl->gun_mode = GUN_CANNON; pl->gun_timer = 8.5f; label = "GOUDA!";  pr = 1.0f; pg = 0.56f; pb = 0.18f; }
                else if (ch->kind == PICK_PEPPER) { pl->gun_mode = GUN_PEPPER; pl->gun_timer = 8.0f; label = "PEPPER!"; pr = 1.0f; pg = 0.30f; pb = 0.24f; }
                else if (ch->kind == PICK_BUBBLE) { pl->gun_mode = GUN_BUBBLE; pl->gun_timer = 9.0f; label = "BUBBLE!"; pr = 0.58f; pg = 0.92f; pb = 1.0f; }
                pl->ammo = PLAYER_MAX_AMMO; g_game.score += 100;
                burst_dust(ch->pos, pr, pg, pb, 16);
                rat_audio_play(RAT_SFX_POWERUP);
                spawn_popup(v3_add(pl->pos, v3_make(0, 1.55f, 0)), label, 0.44f,
                            SLUG_FX_OUTLINE | SLUG_FX_SHADOW | SLUG_FX_GRADIENT | SLUG_FX_POP | SLUG_FX_BOUNCE,
                            pr, pg, pb, 0.12f, 0.08f, 0.16f, 1.4f);
            }
        }
    }

    int active_cats = 0;
    for (int i = 0; i < MAX_CATS; ++i) {
        if (g_game.cats[i].active && g_game.cats[i].state != CAT_SNEEZED) active_cats++;
    }
    int desired_cats = 7 + g_game.wave * 2;
    if (desired_cats > 16) desired_cats = 16;
    g_game.spawn_timer -= dt;
    if (g_game.spawn_timer <= 0.0f && active_cats < desired_cats) {
        spawn_cat(false);
        g_game.spawn_timer = fmaxf(1.8f, 4.2f - 0.28f * (float)g_game.wave);
    }

    g_game.pickup_spawn_timer -= dt;
    if (g_game.pickup_spawn_timer <= 0.0f) {
        float roll = rng_f01();
        PickupKind pk = PICK_CHEESE;
        if      (roll < 0.28f) pk = PICK_CHEESE;
        else if (roll < 0.40f) pk = PICK_JALAPENO;
        else if (roll < 0.50f) pk = PICK_SHIELD;
        else if (roll < 0.60f) pk = PICK_SPREAD;
        else if (roll < 0.70f) pk = PICK_BOUNCE;
        else if (roll < 0.80f) pk = PICK_CANNON;
        else if (roll < 0.90f) pk = PICK_PEPPER;
        else                   pk = PICK_BUBBLE;
        spawn_pickup(random_patrol_point(), pk, 28.0f);
        g_game.pickup_spawn_timer = 5.2f;
    }

    /* Update cats AI (9 distinct breeds!) */
    float panic_target = 0.0f;
    bool any_chase = false;
    for (int i = 0; i < MAX_CATS; ++i) {
        Cat *c = &g_game.cats[i];
        if (!c->active) continue;
        c->hit_flash = fmaxf(0.0f, c->hit_flash - dt * 4.5f);
        c->sneeze_squint = fmaxf(0.0f, c->sneeze_squint - dt * 2.0f);
        c->buff_timer = fmaxf(0.0f, c->buff_timer - dt);
        c->slip_cd = fmaxf(0.0f, c->slip_cd - dt);
        c->blink_timer += dt;
        c->special_cd -= dt;
        c->squash *= expf(-dt * 8.0f);

        if (c->pos.y > 0.0f || c->vy > 0.0f) {
            c->vy -= (c->state == CAT_BUBBLED ? 2.5f : 17.0f) * dt;
            c->pos.y += c->vy * dt;
            if (c->pos.y <= 0.0f) { c->pos.y = 0.0f; c->vy = 0.0f; c->squash = -0.32f; }
        }
        c->pos = v3_add(c->pos, v3_scale(c->vel, dt));
        c->vel = v3_scale(c->vel, expf(-dt * 5.0f));

        float base_speed = 3.0f;
        switch (c->breed) {
        case BREED_KITTEN:    base_speed = 4.25f; break;
        case BREED_TUXEDO:    base_speed = 3.55f; break;
        case BREED_DETECTIVE: base_speed = 2.95f; break;
        case BREED_POUNCER:   base_speed = 3.35f; break;
        case BREED_LOAF:      base_speed = 2.25f; break;
        case BREED_WIZARD:    base_speed = 2.65f; break;
        case BREED_CALICO:    base_speed = 2.75f; break;
        case BREED_BOSS:      base_speed = 2.25f; break;
        default:              base_speed = 3.05f; break;
        }
        base_speed += 0.14f * (float)(g_game.wave - 1);
        if (c->buff_timer > 0.0f) base_speed *= 1.38f;

        if (c->state == CAT_BUBBLED) {
            c->bubble_timer -= dt;
            c->pos.y = 0.65f + 0.20f * sinf(g_game.time * 4.5f + (float)i);
            c->spin += dt * 3.8f;
            if (c->bubble_timer <= 0.0f) {
                c->state = CAT_CONFUSED; c->state_timer = 1.5f; c->pos.y = 0.2f;
                burst_dust(c->pos, 0.72f, 0.94f, 1.0f, 10);
                spawn_popup(v3_add(c->pos, v3_make(0, 1.5f, 0)), "POP!", 0.30f,
                            SLUG_FX_OUTLINE | SLUG_FX_POP, 0.75f, 0.96f, 1.0f, 0.08f, 0.16f, 0.24f, 0.75f);
            }
            continue;
        }

        if (c->state == CAT_CATNIP) {
            c->catnip_timer -= dt;
            c->flop_roll += (1.55f - c->flop_roll) * clampf(dt * 8.0f, 0.0f, 1.0f);
            c->spin += dt * 1.4f;
            if (c->catnip_timer <= 0.0f) {
                c->flop_roll = 0.0f; c->state = CAT_CONFUSED; c->state_timer = 1.6f;
            }
            continue;
        }

        if (c->state == CAT_SNEEZED) {
            c->state_timer -= dt;
            c->spin += dt * (c->state_timer > 1.3f ? 14.0f : 6.0f);
            if (c->state_timer > 1.0f) {
                c->flop_roll += (1.45f - c->flop_roll) * clampf(dt * 8.0f, 0.0f, 1.0f);
            } else {
                c->flop_roll += (0.0f - c->flop_roll) * clampf(dt * 8.0f, 0.0f, 1.0f);
                RatVec3 to_hole = v3_sub(kMouseHolePos, c->pos); to_hole.y = 0.0f;
                RatVec3 flee = v3_norm_or(to_hole, v3_make(1, 0, 0));
                c->pos = v3_add(c->pos, v3_scale(flee, 7.2f * dt));
                c->yaw = atan2f(flee.x, flee.z);
                c->walk_phase += dt * 22.0f;
            }
            if (c->state_timer <= 0.0f) { burst_dust(c->pos, 1.0f, 0.92f, 0.78f, 10); c->active = false; }
            continue;
        }

        /* Wizard cat purr-buffs nearby cats! */
        if (c->breed == BREED_WIZARD && c->special_cd <= 0.0f) {
            c->special_cd = 6.2f;
            int buffed = 0;
            for (int k = 0; k < MAX_CATS; ++k) {
                Cat *ally = &g_game.cats[k];
                if (!ally->active || ally->state == CAT_SNEEZED || ally->state == CAT_BUBBLED) continue;
                if (dist_xz(ally->pos, c->pos) < 6.8f) {
                    ally->buff_timer = 4.5f;
                    if (ally->hp < ally->max_hp) ally->hp++;
                    buffed++;
                }
            }
            if (buffed > 0) {
                rat_audio_play(RAT_SFX_BUFF);
                spawn_popup(v3_add(c->pos, v3_make(0, 1.8f, 0)), "PURR-BUFF!", 0.34f,
                            SLUG_FX_OUTLINE | SLUG_FX_POP | SLUG_FX_WAVE,
                            0.85f, 0.56f, 1.0f, 0.14f, 0.04f, 0.24f, 1.15f);
            }
        }

        /* Spilled milk puddles make cats skid & spin out! */
        if (c->slip_cd <= 0.0f && c->state != CAT_SLEEP && c->state != CAT_SNEEZED) {
            for (int mp = 0; mp < MAX_MILK_PUDDLES; ++mp) {
                if (dist_xz(c->pos, g_game.milk_puddles[mp]) < 1.35f) {
                    c->slip_cd = 3.2f;
                    c->state = CAT_CONFUSED; c->state_timer = 1.8f;
                    c->vy = 3.8f; c->spin += 3.1f;
                    rat_audio_play(RAT_SFX_SLIP);
                    spawn_decal(c->pos, c->yaw, 1.6f, 0.94f, 0.96f, 1.0f, 0.36f, 5.5f, 1.0f);
                    spawn_popup(v3_add(c->pos, v3_make(0, 1.55f, 0)), "SLIP!", 0.34f,
                                SLUG_FX_OUTLINE | SLUG_FX_POP, 0.85f, 0.96f, 1.0f, 0.12f, 0.14f, 0.24f, 0.9f);
                    break;
                }
            }
        }

        /* Wind-up decoy & red laser pointer override cat attention! */
        bool laser_lure = g_game.laser.active && dist_xz(c->pos, g_game.laser.pos) < 11.5f;
        bool lured = laser_lure || (g_game.decoy.active && dist_xz(c->pos, g_game.decoy.pos) < 10.5f);
        RatVec3 lure_pos = laser_lure ? g_game.laser.pos : g_game.decoy.pos;
        float d_player = dist_xz(c->pos, pl->pos);
        float sight_range = (c->breed == BREED_DETECTIVE) ? 10.8f : ((c->breed == BREED_KITTEN) ? 6.8f : 8.6f);
        bool sees_rat = !lured && !pl->hiding && d_player < sight_range && has_line_of_sight(c->pos, pl->pos);

        /* Detective cat's flashlight cone spots nearby hidden players! */
        if (c->breed == BREED_DETECTIVE && pl->hiding && d_player < 5.6f) {
            RatVec3 to_p = v3_norm_or(v3_sub(pl->pos, c->pos), v3_make(0, 0, 1));
            RatVec3 fwd_c = v3_make(sinf(c->yaw), 0.0f, cosf(c->yaw));
            if (v3_dot(to_p, fwd_c) > 0.72f && has_line_of_sight(c->pos, pl->pos)) {
                g_game.hides[pl->hide_idx].suspicion = fminf(1.0f, g_game.hides[pl->hide_idx].suspicion + dt * 0.95f);
                if (g_game.hides[pl->hide_idx].suspicion > 0.98f) {
                    c->saw_player_hide = true; c->alert_hide_idx = pl->hide_idx;
                    c->state = CAT_CHASE; c->target = pl->pos; c->state_timer = 3.0f;
                    spawn_popup(v3_add(c->pos, v3_make(0, 1.6f, 0)), "FOUND!", 0.34f,
                                SLUG_FX_OUTLINE | SLUG_FX_SHAKE, 1.0f, 0.78f, 0.22f, 0.22f, 0.08f, 0.02f, 0.9f);
                }
            }
        }

        if (c->breed == BREED_BOSS && !pl->hiding && c->state != CAT_CONFUSED) {
            c->yarn_cd -= dt;
            if (c->yarn_cd <= 0.0f) {
                c->yarn_cd = 2.6f;
                for (int ys = 0; ys < MAX_YARNS; ++ys) {
                    if (!g_game.yarns[ys].active) {
                        RatVec3 yd = v3_norm_or(v3_sub(pl->pos, c->pos), v3_make(0, 0, 1));
                        yd.y = 0.0f;
                        g_game.yarns[ys] = (YarnBall){
                            .active = true,
                            .pos    = v3_add(c->pos, v3_make(0, 0.45f, 0)),
                            .vel    = v3_add(v3_scale(yd, 8.2f), v3_make(0, 4.4f, 0)),
                            .life   = 4.6f,
                        };
                        burst_dust(c->pos, 0.88f, 0.35f, 0.65f, 7);
                        break;
                    }
                }
            }
        }

        switch (c->state) {
        case CAT_SLEEP: {
            if (lured || (sees_rat && d_player < 5.2f)) {
                c->state = CAT_ROLL; c->state_timer = 2.8f;
                RatVec3 tgt = lured ? lure_pos : pl->pos;
                c->roll_dir = v3_norm_or(v3_sub(tgt, c->pos), v3_make(0, 0, 1));
                c->roll_dir.y = 0.0f;
                rat_audio_play(RAT_SFX_BOWL);
                spawn_popup(v3_add(c->pos, v3_make(0, 1.55f, 0)), "BOWL!", 0.38f,
                            SLUG_FX_OUTLINE | SLUG_FX_POP | SLUG_FX_SHAKE,
                            1.0f, 0.68f, 0.24f, 0.22f, 0.08f, 0.02f, 1.0f);
            }
        } break;

        case CAT_ROLL: {
            c->state_timer -= dt;
            c->spin += dt * 11.5f;
            c->pos = v3_add(c->pos, v3_scale(c->roll_dir, 8.8f * dt));
            c->yaw = atan2f(c->roll_dir.x, c->roll_dir.z);
            if (fabsf(c->pos.x) > ARENA_HX - c->radius - 0.1f) { c->roll_dir.x = -c->roll_dir.x; rat_cam_add_shake(&g_game.cam, 0.12f); }
            if (fabsf(c->pos.z) > ARENA_HZ - c->radius - 0.1f) { c->roll_dir.z = -c->roll_dir.z; rat_cam_add_shake(&g_game.cam, 0.12f); }
            if (c->state_timer <= 0.0f) { c->state = CAT_CONFUSED; c->state_timer = 2.2f; }
        } break;

        case CAT_PATROL: {
            if (lured) { c->state = CAT_CHASE; c->target = lure_pos; c->state_timer = 3.5f; break; }
            if (sees_rat) {
                c->state = CAT_ALERT; c->state_timer = 0.48f; c->target = pl->pos; c->vy = 3.8f; c->squash = 0.42f;
                rat_audio_play(RAT_SFX_CAT_ALERT);
                spawn_popup(v3_add(c->pos, v3_make(0, c->breed == BREED_BOSS ? 2.1f : 1.45f, 0)), "MEOW?!", 0.30f,
                            SLUG_FX_OUTLINE | SLUG_FX_POP, 1.0f, 0.84f, 0.25f, 0.20f, 0.06f, 0.04f, 0.85f);
                break;
            }
            RatVec3 to = v3_sub(c->target, c->pos); to.y = 0.0f;
            if (v3_len(to) < 0.75f) c->target = random_patrol_point();
            else {
                RatVec3 dir = v3_norm_or(to, v3_make(0, 0, 1));
                c->pos = v3_add(c->pos, v3_scale(dir, base_speed * 0.62f * dt));
                c->yaw = lerp_angle(c->yaw, atan2f(dir.x, dir.z), dt * 6.0f);
                c->walk_phase += dt * 9.0f;
            }
        } break;

        case CAT_ALERT: {
            c->state_timer -= dt;
            if (lured) c->target = lure_pos;
            else if (!pl->hiding) c->target = pl->pos;
            RatVec3 to = v3_sub(c->target, c->pos); to.y = 0.0f;
            if (v3_len(to) > 0.05f) c->yaw = lerp_angle(c->yaw, atan2f(to.x, to.z), dt * 12.0f);
            if (c->state_timer <= 0.0f) { c->state = CAT_CHASE; c->state_timer = 4.2f; }
        } break;

        case CAT_CHASE: {
            any_chase = true;
            c->state_timer -= dt;
            if (lured) { c->target = lure_pos; c->state_timer = 2.0f; }
            else if (sees_rat) { c->target = pl->pos; c->state_timer = 3.5f; }
            else if (c->saw_player_hide && c->alert_hide_idx >= 0) c->target = g_game.hides[c->alert_hide_idx].pos;
            RatVec3 to = v3_sub(c->target, c->pos); to.y = 0.0f;
            float dist = v3_len(to);

            /* Pouncer cat telegraphed arc leap! */
            if (c->breed == BREED_POUNCER && !lured && sees_rat && c->special_cd <= 0.0f && dist > 2.2f && dist < 6.8f && c->pos.y <= 0.05f) {
                RatVec3 pdir = v3_scale(to, 1.0f / dist);
                c->vel = v3_scale(pdir, 10.5f);
                c->vy = 6.2f; c->squash = 0.45f; c->special_cd = 3.4f;
                rat_audio_play(RAT_SFX_CAT_ALERT);
                spawn_popup(v3_add(c->pos, v3_make(0, 1.6f, 0)), "POUNCE!", 0.34f,
                            SLUG_FX_OUTLINE | SLUG_FX_POP, 1.0f, 0.56f, 0.24f, 0.20f, 0.06f, 0.02f, 0.85f);
            }

            if (dist > 0.1f) {
                RatVec3 dir = v3_scale(to, 1.0f / dist);
                c->pos = v3_add(c->pos, v3_scale(dir, base_speed * dt));
                c->yaw = lerp_angle(c->yaw, atan2f(dir.x, dir.z), dt * 10.0f);
                c->walk_phase += dt * 14.0f;
            }
            if (!lured && pl->hiding && c->saw_player_hide && c->alert_hide_idx == pl->hide_idx && dist < 1.45f) {
                g_game.hides[pl->hide_idx].wiggle = 1.6f;
                c->vy = 3.6f; c->saw_player_hide = false;
                toggle_hide(); damage_player(c->pos);
                c->state = CAT_CONFUSED; c->state_timer = 1.4f;
            } else if (!lured && !sees_rat && (dist < 0.75f || c->state_timer <= 0.0f)) {
                c->state = CAT_CONFUSED; c->state_timer = 2.4f; c->saw_player_hide = false;
            }
        } break;

        case CAT_CONFUSED: {
            c->state_timer -= dt;
            c->yaw += sinf(g_game.time * 5.2f + (float)i) * 2.2f * dt;
            if (lured) { c->state = CAT_CHASE; c->target = lure_pos; break; }
            if (sees_rat) { c->state = CAT_ALERT; c->state_timer = 0.35f; c->target = pl->pos; break; }
            if (c->state_timer <= 0.0f) { c->state = CAT_PATROL; c->target = random_patrol_point(); }
        } break;

        default: break;
        }

        if (c->state == CAT_CHASE || c->state == CAT_ALERT || c->state == CAT_ROLL) {
            if (d_player < 7.0f) {
                float p = clampf(1.0f - d_player / 7.0f, 0.0f, 1.0f);
                if (p > panic_target) panic_target = p;
            }
        }

        resolve_arena_circle(&c->pos, c->radius, false, -1);
        for (int j = i + 1; j < MAX_CATS; ++j) {
            Cat *o = &g_game.cats[j];
            if (!o->active || o->state == CAT_SNEEZED || o->state == CAT_BUBBLED) continue;
            float dx = c->pos.x - o->pos.x, dz = c->pos.z - o->pos.z;
            float min_d = c->radius + o->radius, d2 = dx * dx + dz * dz;
            if (d2 < min_d * min_d && d2 > 1e-5f) {
                float d = sqrtf(d2), push = (min_d - d) * 0.5f;
                c->pos.x += (dx / d) * push; c->pos.z += (dz / d) * push;
                o->pos.x -= (dx / d) * push; o->pos.z -= (dz / d) * push;
            }
        }
        if (!pl->hiding && c->state != CAT_SLEEP && dist_xz(c->pos, pl->pos) < c->radius + PLAYER_RADIUS * 0.72f) damage_player(c->pos);
    }

    pl->near_panic += (panic_target - pl->near_panic) * clampf(dt * 8.0f, 0.0f, 1.0f);
    float music_tension = clampf(panic_target * 0.9f + (any_chase ? 0.35f : 0.0f) + (has_active_boss() ? 0.45f : 0.0f), 0.0f, 1.0f);
    rat_audio_set_tension(music_tension);
    rat_cam_update(&g_game.cam, dt, pl->pos, pl->yaw, pl->hiding, aspect);
}

/* ------------------------------------------------------------------------- */
/* Scene & Slug emission                                                     */
/* ------------------------------------------------------------------------- */

static void emit_world_and_hud(SlugCtx *slug, float win_w, float win_h) {
    dl_clear();
    float t = g_game.time;
    const Player *pl = &g_game.player;

    /* Floor & walls */
    dl_add_mesh(MESH_QUAD, v3_make(0.0f, 0.0f, 0.0f), 0.0f, -RAT_PI * 0.5f, 0.0f,
                v3_make(ARENA_HX * 2.0f + 0.6f, ARENA_HZ * 2.0f + 0.6f, 1.0f), 1, 1, 1, 0, 0, 1.0f);
    dl_add_mesh(MESH_BOX, v3_make(0.0f, 0.0f, -ARENA_HZ - 0.35f), 0, 0, 0,
                v3_make(ARENA_HX * 2.0f + 1.4f, WALL_H, 0.7f), 1, 1, 1, 0, 0, 2.0f);
    dl_add_mesh(MESH_BOX, v3_make(-ARENA_HX - 0.35f, 0.0f, 0.0f), 0, 0, 0,
                v3_make(0.7f, WALL_H, ARENA_HZ * 2.0f + 1.4f), 1, 1, 1, 0, 0, 2.0f);
    dl_add_mesh(MESH_BOX, v3_make(ARENA_HX + 0.35f, 0.0f, 0.0f), 0, 0, 0,
                v3_make(0.7f, WALL_H, ARENA_HZ * 2.0f + 1.4f), 1, 1, 1, 0, 0, 2.0f);
    float front_h = (g_game.cam.blend > 0.3f) ? 0.55f + (WALL_H - 0.55f) * g_game.cam.blend : 0.48f;
    dl_add_mesh(MESH_BOX, v3_make(0.0f, 0.0f, ARENA_HZ + 0.35f), 0, 0, 0,
                v3_make(ARENA_HX * 2.0f + 1.4f, front_h, 0.7f), 1, 1, 1, 0, 0, 2.0f);

    /* Cozy multi-room Sculta props (mouse holes, clocks, tables, furniture, lamps, plants, cat beds) */
    dl_add_mesh(MESH_MOUSE_HOLE, kMouseHolePos, 0.0f, 0, 0, v3_make(1.25f, 1.25f, 1.25f), 1, 1, 1, 0, 0, 0.0f);
    dl_add_mesh(MESH_MOUSE_HOLE, v3_make( 2.4f, 0.0f, -ARENA_HZ + 0.08f), 0.0f, 0, 0, v3_make(1.18f, 1.18f, 1.18f), 1, 1, 1, 0, 0, 0.0f);
    dl_add_mesh(MESH_MOUSE_HOLE, v3_make(16.2f, 0.0f, -ARENA_HZ + 0.08f), 0.0f, 0, 0, v3_make(1.18f, 1.18f, 1.18f), 1, 1, 1, 0, 0, 0.0f);
    dl_add_mesh(MESH_WALL_CLOCK, v3_make( 0.0f, 1.35f, -ARENA_HZ + 0.14f), 0.0f, 0, 0, v3_make(1.18f, 1.18f, 1.18f), 1, 1, 1, 0, 0, 0.0f);
    dl_add_mesh(MESH_WALL_CLOCK, v3_make(-11.2f, 1.35f, -ARENA_HZ + 0.14f), 0.0f, 0, 0, v3_make(0.95f, 0.95f, 0.95f), 1, 1, 1, 0, 0, 0.0f);

    /* Cozy cottage windows (with twilight floor moonbeams!) & framed paintings on back wall */
    static const float kWinX[3] = { -16.8f, -4.6f, 12.2f };
    for (int i = 0; i < 3; ++i) {
        dl_add_mesh(MESH_WALL_WINDOW, v3_make(kWinX[i], 0.95f, -ARENA_HZ + 0.10f), 0, 0, 0, v3_make(1.08f, 1.08f, 1.08f), 1, 1, 1, 0, 0.45f, 0.0f);
        dl_add_decal(v3_make(kWinX[i], 0, -ARENA_HZ + 3.2f), 0, 4.2f, 6.2f, 0.62f, 0.78f, 1.0f, 0.4f, 0.16f, 1.0f);
    }
    static const float kArtX[3] = { -7.6f, 5.8f, 19.2f };
    for (int i = 0; i < 3; ++i) {
        dl_add_mesh(MESH_FRAMED_ART, v3_make(kArtX[i], 1.15f, -ARENA_HZ + 0.10f), 0, 0, 0, v3_make(0.96f, 0.96f, 0.96f), 1, 1, 1, 0, 0.08f, 0.0f);
    }

    /* Spilled milk puddles (cats slip!) & golden butter pats (rat turbo slide!) */
    for (int i = 0; i < MAX_MILK_PUDDLES; ++i) {
        dl_add_decal(g_game.milk_puddles[i], (float)i * 0.8f, 2.75f, 2.15f, 0.94f, 0.96f, 1.0f, 0.25f, 0.80f, 1.0f);
    }
    for (int i = 0; i < MAX_BUTTER_PATS; ++i) {
        dl_add_mesh(MESH_BUTTER_PAT, g_game.butter_pats[i], (float)i * 0.6f, 0, 0, v3_make(1.0f, 1.0f, 1.0f), 1, 1, 1, 0, 0.35f, 0.0f);
    }

    /* Fading floor decals (cheesy pawprints, sneeze splats, milk skids) & shockwave rings */
    for (int i = 0; i < MAX_DECALS; ++i) {
        const FloorDecal *d = &g_game.decals[i];
        if (!d->active) continue;
        float fade = clampf(d->life / d->max_life, 0.0f, 1.0f);
        dl_add_decal(d->pos, d->yaw, d->size, d->size, d->r, d->g, d->b, 0.15f, d->alpha * fade, d->kind);
    }
    for (int i = 0; i < MAX_RINGS; ++i) {
        const ShockRing *sr = &g_game.rings[i];
        if (!sr->active) continue;
        float fade = clampf(sr->life / sr->max_life, 0.0f, 1.0f);
        dl_add_decal(sr->pos, 0, sr->radius * 2.0f, sr->radius * 2.0f, sr->r, sr->g, sr->b, 0.85f, fade * 0.72f, 2.0f);
    }

    /* Golden Heist Mega-Wedge (floor beacon or hoisted on rat's head!) */
    if (g_game.heist.active) {
        float bob = g_game.heist.carried ? (0.12f * sinf(t * 9.0f)) : (0.34f + 0.16f * sinf(g_game.heist.phase));
        dl_add_mesh(MESH_CHEESE, v3_add(g_game.heist.pos, v3_make(0, bob, 0)),
                    g_game.heist.phase * 1.1f, 0.14f, sinf(g_game.heist.phase) * 0.12f,
                    v3_make(g_game.heist.carried ? 0.62f : 0.88f, g_game.heist.carried ? 0.62f : 0.88f, g_game.heist.carried ? 0.62f : 0.88f),
                    1.0f, 0.92f, 0.18f, 0.18f, 0.75f, 0.0f);
        if (!g_game.heist.carried) {
            float pulse = 2.4f + 0.4f * sinf(t * 5.0f);
            dl_add_decal(g_game.heist.pos, 0, pulse, pulse, 1.0f, 0.88f, 0.18f, 0.8f, 0.55f, 2.0f);
        } else {
            for (int hi = 0; hi < 3; ++hi) {
                float pulse = 3.2f + 0.45f * sinf(t * 6.0f);
                dl_add_decal(kMouseHoles[hi], 0, pulse, pulse, 0.42f, 1.0f, 0.62f, 0.85f, 0.58f, 2.0f);
            }
        }
    }

    /* Wiggling red laser dot */
    if (g_game.laser.active) {
        dl_add_decal(g_game.laser.pos, 0, 1.15f, 1.15f, 1.0f, 0.14f, 0.16f, 1.0f, 0.88f, 1.0f);
        dl_add_mesh(MESH_SPHERE, v3_add(g_game.laser.pos, v3_make(0, 0.12f, 0)), 0, 0, 0,
                    v3_make(0.24f, 0.10f, 0.24f), 1.0f, 0.12f, 0.14f, 0.2f, 1.2f, 0.0f);
    }

    /* Dining tables (run right underneath!) */
    for (int i = 0; i < MAX_TABLES; ++i) {
        dl_add_mesh(MESH_DINING_TABLE, g_game.tables[i], 0.0f, 0, 0, v3_make(1.0f, 1.0f, 1.0f), 1, 1, 1, 0, 0, 0.0f);
    }

    /* Non-blocking cozy decor (floor lamps w/ warm glow pools, plants, cat beds, chairs) */
    for (int i = 0; i < g_game.num_decor; ++i) {
        const DecorProp *dp = &g_game.decor[i];
        float em = dp->warm_lamp ? 0.35f : 0.0f;
        dl_add_mesh(dp->mesh, dp->pos, dp->yaw, 0, 0, v3_make(dp->scale, dp->scale, dp->scale), 1, 1, 1, 0, em, 0.0f);
        if (dp->warm_lamp) {
            dl_add_decal(dp->pos, 0.0f, 5.2f, 5.2f, 1.0f, 0.80f, 0.38f, 0.5f, 0.22f, 1.0f);
        }
    }

    /* Solid furniture obstacles (sofas, retro mint fridges, bookshelves, crate stacks) */
    for (int i = 0; i < g_game.num_obstacles; ++i) {
        const Obstacle *o = &g_game.obstacles[i];
        RatMeshId mid = MESH_SOFA;
        if (o->kind == OBS_FRIDGE)    mid = MESH_FRIDGE;
        if (o->kind == OBS_BOOKSHELF) mid = MESH_BOOKSHELF;
        if (o->kind == OBS_CRATES)    mid = MESH_CRATE_STACK;
        dl_add_mesh(mid, v3_make(o->x, 0.0f, o->z), o->yaw, 0, 0,
                    v3_make(o->scale, o->scale, o->scale), o->tint[0], o->tint[1], o->tint[2], 0, 0, 0.0f);
    }

    /* Hiding spots + peeking eyes */
    for (int i = 0; i < MAX_HIDING; ++i) {
        const HidingSpot *h = &g_game.hides[i];
        bool occupied = pl->hiding && pl->hide_idx == i;
        bool highlight = !pl->hiding && g_game.nearest_hide == i;
        float wig = sinf(h->wiggle_phase) * h->wiggle * 0.14f;
        float sy = h->scale * (1.0f + (occupied ? 0.04f * sinf(t * 7.0f) : 0.0f));
        float sx = h->scale * (1.0f - (occupied ? 0.02f * sinf(t * 7.0f) : 0.0f));
        RatMeshId mid = MESH_CARDBOARD_BOX;
        if (h->kind == HIDE_TEACUP)      mid = MESH_TEACUP;
        if (h->kind == HIDE_FLOWERPOT)   mid = MESH_FLOWERPOT;
        if (h->kind == HIDE_CHEESE_FORT) mid = MESH_CHEESE;
        float flash = highlight ? (0.14f + 0.08f * sinf(t * 8.0f)) : (h->suspicion > 0.2f ? 0.12f : 0.0f);
        dl_add_mesh(mid, h->pos, h->yaw, wig * 0.4f, wig, v3_make(sx, sy, sx), 1, 1, 1, flash, 0, 0.0f);

        if (highlight) {
            mu_slug_text_3d(slug, "[SPACE] HIDE", h->pos.x, 1.72f + 0.08f * sinf(t * 5.0f), h->pos.z,
                            0.20f, SLUG_FX_OUTLINE | SLUG_FX_BOUNCE, 0.42f, 0.98f, 0.70f, 0.95f,
                            0.05f, 0.14f, 0.12f, 1.0f);
        }
        if (occupied) {
            float fy = (h->kind == HIDE_TEACUP || h->kind == HIDE_FLOWERPOT) ? 1.12f : 0.56f;
            float fwd_off = (h->kind == HIDE_TEACUP || h->kind == HIDE_FLOWERPOT) ? 0.22f : h->radius * 0.78f;
            float fx = sinf(pl->yaw), fz = cosf(pl->yaw), rx = fz, rz = -fx;
            RatVec3 eye_base = v3_make(h->pos.x + fx * fwd_off, fy + 0.03f * sinf(t * 5.0f), h->pos.z + fz * fwd_off);
            for (int side = -1; side <= 1; side += 2) {
                RatVec3 ep = v3_add(eye_base, v3_scale(v3_make(rx, 0, rz), (float)side * 0.14f));
                dl_add_mesh(MESH_SPHERE, ep, 0, 0, 0, v3_make(0.14f, 0.14f, 0.14f), 1, 1, 1, 0, 0.7f, 0.0f);
                dl_add_mesh(MESH_SPHERE, v3_add(ep, v3_scale(v3_make(fx, 0, fz), 0.055f)), 0, 0, 0,
                            v3_make(0.075f, 0.075f, 0.075f), 0.08f, 0.08f, 0.12f, 0, 0, 0.0f);
            }
            dl_add_mesh(MESH_SPHERE, v3_add(eye_base, v3_make(fx * 0.06f, -0.07f, fz * 0.06f)), 0, 0, 0,
                        v3_make(0.085f, 0.085f, 0.085f), 1.0f, 0.56f, 0.70f, 0, 0.2f, 0.0f);
        }
    }

    /* Pickups (all 8 distinct visuals!) */
    for (int i = 0; i < MAX_PICKUPS; ++i) {
        const Pickup *ch = &g_game.pickups[i];
        if (!ch->active) continue;
        float bob = 0.26f + 0.12f * sinf(ch->phase);
        RatVec3 bp = v3_make(ch->pos.x, bob, ch->pos.z);
        if (ch->kind == PICK_CHEESE) {
            dl_add_mesh(MESH_CHEESE, bp, ch->phase * 0.65f, 0.12f, 0,
                        v3_make(0.46f, 0.46f, 0.46f), 1.0f, 0.9f, 0.35f, 0, 0.35f, 0.0f);
        } else if (ch->kind == PICK_JALAPENO) {
            dl_add_mesh(MESH_JALAPENO, bp, ch->phase * 1.1f, 0.2f, sinf(ch->phase) * 0.18f,
                        v3_make(0.95f, 0.95f, 0.95f), 1, 1, 1, 0.08f, 0.45f, 0.0f);
        } else if (ch->kind == PICK_SHIELD) {
            dl_add_mesh(MESH_SHIELD_CHEESE, bp, ch->phase * 0.85f, 0, 0,
                        v3_make(0.95f, 0.95f, 0.95f), 1, 1, 1, 0.08f, 0.45f, 0.0f);
        } else if (ch->kind == PICK_SPREAD) {
            for (int f = -1; f <= 1; ++f) {
                float a = ch->phase * 0.8f + (float)f * 0.55f;
                dl_add_mesh(MESH_CHEESE, v3_add(bp, v3_make(cosf(a) * 0.22f, 0.0f, sinf(a) * 0.22f)),
                            a, 0.15f, 0, v3_make(0.28f, 0.28f, 0.28f), 1.0f, 0.85f, 0.20f, 0, 0.55f, 0.0f);
            }
            dl_add_decal(ch->pos, 0, 1.45f, 1.45f, 1.0f, 0.84f, 0.22f, 0.6f, 0.36f, 2.0f);
        } else if (ch->kind == PICK_BOUNCE) {
            dl_add_mesh(MESH_SPHERE, bp, ch->phase, 0, 0, v3_make(0.38f, 0.38f, 0.38f),
                        0.45f, 1.0f, 0.42f, 0, 0.72f, 0.0f);
            dl_add_decal(ch->pos, 0, 1.65f, 1.65f, 0.45f, 1.0f, 0.45f, 0.7f, 0.45f, 2.0f);
        } else if (ch->kind == PICK_CANNON) {
            dl_add_mesh(MESH_CHEESE, bp, ch->phase * 0.55f, 0.22f, 0,
                        v3_make(0.66f, 0.66f, 0.66f), 1.0f, 0.52f, 0.14f, 0.08f, 0.55f, 0.0f);
            dl_add_decal(ch->pos, 0, 1.75f, 1.75f, 1.0f, 0.54f, 0.16f, 0.7f, 0.42f, 2.0f);
        } else if (ch->kind == PICK_PEPPER) {
            dl_add_mesh(MESH_PEPPER_SHAKER, bp, ch->phase * 0.9f, 0.12f, 0,
                        v3_make(1.12f, 1.12f, 1.12f), 1, 1, 1, 0.06f, 0.42f, 0.0f);
            dl_add_decal(ch->pos, 0, 1.55f, 1.55f, 1.0f, 0.30f, 0.22f, 0.6f, 0.42f, 2.0f);
        } else if (ch->kind == PICK_BUBBLE) {
            dl_add_mesh(MESH_MILK_BOTTLE, bp, ch->phase * 0.75f, 0.08f, 0,
                        v3_make(1.10f, 1.10f, 1.10f), 1, 1, 1, 0.04f, 0.55f, 0.0f);
            dl_add_decal(ch->pos, 0, 1.65f, 1.65f, 0.58f, 0.94f, 1.0f, 0.7f, 0.48f, 2.0f);
        }
    }

    /* Wind-up decoy mouse */
    if (g_game.decoy.active) {
        const DecoyMouse *dm = &g_game.decoy;
        dl_add_mesh(MESH_DECOY_MOUSE, v3_make(dm->pos.x, dm->pos.y + fabsf(sinf(dm->phase)) * 0.04f, dm->pos.z),
                    dm->yaw, 0, sinf(dm->phase) * 0.10f, v3_make(1.05f, 1.05f, 1.05f), 1, 1, 1, 0, 0.15f, 0.0f);
    }

    /* Boss yarn balls */
    for (int i = 0; i < MAX_YARNS; ++i) {
        const YarnBall *y = &g_game.yarns[i];
        if (!y->active) continue;
        dl_add_mesh(MESH_YARN_BALL, y->pos, y->spin, y->spin * 0.8f, 0, v3_make(1.05f, 1.05f, 1.05f), 1, 1, 1, 0, 0.1f, 0.0f);
    }

    /* Articulated player rat */
    if (!pl->hiding) {
        bool blink = (pl->invuln > 0.0f) && (((int)(pl->invuln * 18.0f)) % 2 == 0);
        if (!blink) {
            float rb = pl->run_blend, wp = pl->walk_phase;
            float sW = sinf(wp), cW = cosf(wp);
            float dashing = (pl->dash_timer > 0.0f) ? 1.0f : 0.0f;
            float airborne = clampf(pl->pos.y * 1.8f, 0.0f, 1.0f);
            float breathe = 1.0f + sinf(t * 4.2f) * 0.025f;
            float bob = (pl->pos.y <= 0.02f) ? fabsf(sW) * 0.055f * rb : 0.0f;
            float roll = sW * 0.075f * rb;
            float pitch = 0.14f * rb + 0.26f * dashing;
            float sy = 1.05f * (1.0f + pl->squash) * breathe;
            float sx = 1.05f * (1.0f - pl->squash * 0.45f);

            float body_mat[16];
            rat_mat4_trs(body_mat, v3_make(pl->pos.x, pl->pos.y + bob, pl->pos.z),
                         pl->yaw, pitch, roll, v3_make(sx, sy, sx));
            dl_add_mat(MESH_RAT_BODY, body_mat, 1, 1, 1, pl->hit_flash, 0, 0.0f);

            float head_local[16], head_mat[16];
            rat_mat4_trs(head_local, v3_make(0.0f, 0.407f, 0.019f),
                         sinf(t * 2.2f) * 0.08f * (1.0f - rb),
                         -pitch * 0.55f + sinf(wp * 2.0f) * 0.05f * rb - 0.12f * pl->recoil,
                         -roll * 0.6f + sinf(t * 14.0f) * 0.10f * pl->cheese_joy,
                         v3_make(1, 1, 1));
            rat_mat4_mul(head_mat, body_mat, head_local);
            dl_add_mat(MESH_RAT_HEAD, head_mat, 1, 1, 1, pl->hit_flash, 0, 0.0f);

            float ear_twitch = sinf(t * 26.0f) * 0.16f * pl->near_panic;
            float ear_joy = sinf(t * 20.0f) * 0.28f * pl->cheese_joy;
            for (int side = -1; side <= 1; side += 2) {
                float sf = (float)side;
                float wig = sinf(wp + (side < 0 ? 0.0f : 0.9f)) * 0.22f * rb;
                float eloc[16], eworld[16];
                rat_mat4_trs(eloc, v3_make(sf * 0.145f, 0.155f, -0.012f),
                             sf * -0.32f, -0.18f - 0.22f * dashing + wig * 0.7f - 0.16f * airborne + ear_joy * 0.4f,
                             sf * (-0.34f + wig * 0.85f + ear_twitch + ear_joy * 0.6f), v3_make(1, 1, 1));
                rat_mat4_mul(eworld, head_mat, eloc);
                dl_add_mat(MESH_RAT_EAR, eworld, 1, 1, 1, pl->hit_flash, 0, 0.0f);
            }
            for (int side = -1; side <= 1; side += 2) {
                float sf = (float)side, sF = (side < 0) ? sW : -sW, cF = (side < 0) ? cW : -cW;
                float floc[16], fworld[16];
                rat_mat4_trs(floc, v3_make(sf * 0.102f, 0.098f + fmaxf(0.0f, cF) * 0.048f * rb, 0.045f),
                             0, -sF * 0.95f * rb - airborne * sf * 0.35f, 0, v3_make(1, 1, 1));
                rat_mat4_mul(fworld, body_mat, floc);
                dl_add_mat(MESH_RAT_FOOT, fworld, 1, 1, 1, pl->hit_flash, 0, 0.0f);
            }
            {
                float aloc[16], aworld[16];
                rat_mat4_trs(aloc, v3_make(-0.165f, 0.305f, 0.01f), 0.15f,
                             sW * 0.55f * rb - airborne * 0.65f + sinf(t * 16.0f) * 0.35f * pl->cheese_joy, -0.18f, v3_make(1, 1, 1));
                rat_mat4_mul(aworld, body_mat, aloc);
                dl_add_mat(MESH_RAT_ARM, aworld, 1, 1, 1, pl->hit_flash, 0, 0.0f);
            }
            {
                float aloc[16], aworld[16], gloc[16], gworld[16];
                rat_mat4_trs(aloc, v3_make(0.165f, 0.305f, 0.015f - pl->recoil * 0.08f),
                             -0.06f, -0.18f - pl->recoil * 0.42f, 0.10f, v3_make(1, 1, 1));
                rat_mat4_mul(aworld, body_mat, aloc);
                dl_add_mat(MESH_RAT_ARM, aworld, 1, 1, 1, pl->hit_flash, 0, 0.0f);
                rat_mat4_trs(gloc, v3_make(0.055f, -0.18f, 0.22f), 0.06f, 0.06f, 0, v3_make(0.92f, 0.92f, 0.92f));
                rat_mat4_mul(gworld, aworld, gloc);
                dl_add_mat(MESH_BLASTER, gworld, 1, 1, 1, pl->recoil * 0.28f + (pl->spicy_timer > 0 ? 0.25f : 0),
                           pl->spicy_timer > 0 ? 0.4f : 0, 0.0f);
            }
            {
                float wag_freq = (pl->cheese_joy > 0.05f) ? 20.0f : (rb > 0.2f ? 11.0f : 2.8f);
                float wag_amp  = (pl->cheese_joy > 0.05f) ? 0.58f : (0.18f + 0.34f * rb);
                float tloc[16], tworld[16];
                rat_mat4_trs(tloc, v3_make(0.0f, 0.106f, -0.165f),
                             sinf(t * wag_freq) * wag_amp * (1.0f - 0.65f * dashing),
                             -0.06f + 0.14f * dashing + sinf(t * 3.5f) * 0.08f,
                             sinf(t * wag_freq * 0.5f) * 0.18f * (0.4f + rb), v3_make(1, 1, 1));
                rat_mat4_mul(tworld, body_mat, tloc);
                dl_add_mat(MESH_RAT_TAIL, tworld, 1, 1, 1, pl->hit_flash, 0, 0.0f);
            }
        }
        /* Orbiting golden Swiss shield badge! */
        if (pl->has_shield) {
            float sa = t * 2.8f;
            dl_add_mesh(MESH_SHIELD_CHEESE,
                        v3_make(pl->pos.x + cosf(sa) * 0.72f, pl->pos.y + 0.35f + 0.05f * sinf(t * 5.0f), pl->pos.z + sinf(sa) * 0.72f),
                        -sa + RAT_PI * 0.5f, 0, 0, v3_make(0.45f, 0.45f, 0.45f), 1, 1, 1, 0, 0.6f, 0.0f);
        }
    }

    /* Articulated chonky cats (9 distinct breeds + accessories + bubbles!) */
    for (int i = 0; i < MAX_CATS; ++i) {
        const Cat *c = &g_game.cats[i];
        if (!c->active) continue;
        float tr = 1.0f, tg = 0.62f, tb = 0.28f, cscale = 1.05f;
        switch (c->breed) {
        case BREED_TUXEDO:    tr = 0.28f; tg = 0.30f; tb = 0.36f; cscale = 1.02f; break;
        case BREED_CALICO:    tr = 0.96f; tg = 0.85f; tb = 0.68f; cscale = 1.24f; break;
        case BREED_KITTEN:    tr = 1.00f; tg = 0.80f; tb = 0.86f; cscale = 0.68f; break;
        case BREED_DETECTIVE: tr = 0.64f; tg = 0.68f; tb = 0.74f; cscale = 1.06f; break;
        case BREED_POUNCER:   tr = 0.98f; tg = 0.46f; tb = 0.22f; cscale = 1.08f; break;
        case BREED_LOAF:      tr = 0.82f; tg = 0.56f; tb = 0.34f; cscale = 1.38f; break;
        case BREED_WIZARD:    tr = 0.56f; tg = 0.42f; tb = 0.88f; cscale = 1.12f; break;
        case BREED_BOSS:      tr = 0.98f; tg = 0.90f; tb = 0.72f; cscale = 1.88f; break;
        default: break;
        }

        float phase = c->walk_phase, id_f = (float)i;
        float body_y = 0, body_pitch = 0, body_roll = 0, body_yaw = c->yaw;
        float breathe = 1.0f + sinf(t * 3.1f + id_f * 1.7f) * 0.025f;
        float head_yaw = 0, head_pitch = 0, head_roll = 0;
        float tail_pitch = 0, tail_roll = 0, tail_puff = 1.0f;
        float paw_pitch[4] = {0}, paw_lift[4] = {0};

        switch (c->state) {
        case CAT_CATNIP: {
            body_roll = c->flop_roll; body_yaw = c->yaw + c->spin;
            for (int k = 0; k < 4; ++k) paw_pitch[k] = sinf(t * 7.0f + (float)k) * 0.55f;
            head_roll = sinf(t * 4.5f) * 0.35f; tail_roll = sinf(t * 5.0f) * 0.55f;
        } break;
        case CAT_SLEEP: {
            body_y = -0.14f; breathe = 1.0f + sinf(t * 1.8f + id_f) * 0.055f;
            head_pitch = 0.36f; head_roll = 0.25f;
            paw_pitch[0] = paw_pitch[1] = 0.85f; paw_pitch[2] = paw_pitch[3] = -0.75f;
            tail_pitch = 0.55f; tail_roll = 0.65f;
        } break;
        case CAT_ROLL: {
            body_pitch = c->spin; body_y = 0.30f;
            head_pitch = 0.35f; tail_pitch = -0.5f;
            for (int k = 0; k < 4; ++k) paw_pitch[k] = 0.8f;
        } break;
        case CAT_BUBBLED: {
            body_yaw = c->yaw + c->spin; body_roll = sinf(t * 3.2f + id_f) * 0.38f;
            for (int k = 0; k < 4; ++k) paw_pitch[k] = sinf(t * 9.0f + (float)k * 1.5f) * 0.65f;
            head_roll = 0.22f; tail_roll = sinf(t * 6.0f) * 0.45f;
        } break;
        case CAT_PATROL: {
            float sA = sinf(phase), cA = cosf(phase), sB = -sA, cB = -cA;
            paw_pitch[0] = paw_pitch[3] = -sA * 0.56f; paw_lift[0] = paw_lift[3] = fmaxf(0, cA) * 0.042f;
            paw_pitch[1] = paw_pitch[2] = -sB * 0.56f; paw_lift[1] = paw_lift[2] = fmaxf(0, cB) * 0.042f;
            body_y = 0.020f * fabsf(sA); body_roll = sA * 0.042f; body_pitch = cA * 0.028f;
            head_yaw = sinf(t * 1.55f + id_f * 2.3f) * 0.34f; head_pitch = 0.04f + sinf(phase * 2) * 0.04f;
            head_roll = -body_roll * 0.7f;
            tail_pitch = 0.10f + sinf(t * 2.1f + id_f) * 0.10f; tail_roll = sinf(t * 2.6f + id_f * 1.9f) * 0.34f;
        } break;
        case CAT_ALERT: {
            bool crouch = (c->state_timer > 0.34f);
            if (crouch) {
                body_y = -0.05f; body_pitch = 0.18f; breathe = 0.90f; head_pitch = -0.14f;
                paw_pitch[0] = paw_pitch[1] = -0.35f; paw_pitch[2] = paw_pitch[3] = 0.35f; tail_pitch = -0.55f;
            } else {
                body_y = 0.06f; body_pitch = -0.12f; head_pitch = -0.10f;
                paw_pitch[0] = paw_pitch[1] = -0.58f; paw_pitch[2] = paw_pitch[3] = 0.62f;
                tail_pitch = 0.28f; tail_roll = sinf(t * 28.0f + id_f) * 0.09f; tail_puff = 1.38f;
            }
        } break;
        case CAT_CHASE: {
            float gp = phase * 1.15f;
            paw_pitch[0] = -sinf(gp) * 0.85f;          paw_lift[0] = fmaxf(0, cosf(gp)) * 0.065f;
            paw_pitch[1] = -sinf(gp + 0.34f) * 0.85f;  paw_lift[1] = fmaxf(0, cosf(gp + 0.34f)) * 0.065f;
            paw_pitch[2] = -sinf(gp + RAT_PI) * 0.82f; paw_lift[2] = fmaxf(0, cosf(gp + RAT_PI)) * 0.065f;
            paw_pitch[3] = -sinf(gp + RAT_PI + 0.34f) * 0.82f; paw_lift[3] = fmaxf(0, cosf(gp + RAT_PI + 0.34f)) * 0.065f;
            body_y = fmaxf(0, sinf(gp)) * 0.085f; body_pitch = -cosf(gp) * 0.22f; body_roll = sinf(gp * 0.5f) * 0.06f;
            head_pitch = -body_pitch * 0.82f + 0.08f; head_yaw = sinf(gp * 0.5f) * 0.06f;
            tail_pitch = -0.42f + sinf(gp * 2) * 0.14f; tail_roll = sinf(gp * 1.25f) * 0.30f; tail_puff = 1.18f;
        } break;
        case CAT_CONFUSED: {
            body_y = -0.025f; body_pitch = -0.14f;
            head_roll = sinf(t * 3.4f + id_f) * 0.46f; head_yaw = sinf(t * 1.9f + id_f * 1.3f) * 0.45f;
            paw_pitch[0] = 0.08f; paw_pitch[1] = -1.18f + sinf(t * 7.8f + id_f) * 0.24f; paw_lift[1] = 0.06f;
            paw_pitch[2] = paw_pitch[3] = 0.18f; tail_pitch = -0.25f; tail_roll = sinf(t * 2.3f + id_f) * 0.42f;
        } break;
        case CAT_SNEEZED: {
            body_yaw = c->yaw + c->spin; body_roll = c->flop_roll;
            if (c->state_timer > 1.0f) {
                float kick = t * 24.0f + id_f;
                for (int k = 0; k < 4; ++k) paw_pitch[k] = sinf(kick + (float)k * 1.57f) * 1.05f;
                head_pitch = sinf(t * 18.0f) * 0.45f; head_roll = cosf(t * 15.0f) * 0.35f;
                tail_roll = sinf(t * 22.0f) * 0.65f; tail_puff = 1.45f;
            } else {
                float fp = phase * 1.4f;
                paw_pitch[0] = -sinf(fp) * 1.05f; paw_pitch[1] = -sinf(fp + 0.4f) * 1.05f;
                paw_pitch[2] = -sinf(fp + RAT_PI) * 1.05f; paw_pitch[3] = -sinf(fp + RAT_PI + 0.4f) * 1.05f;
                body_pitch = 0.22f - cosf(fp) * 0.20f; head_pitch = 0.25f; tail_pitch = -0.68f; tail_puff = 1.40f;
            }
        } break;
        }

        float sy = cscale * (1.0f + c->squash) * breathe;
        float sx = cscale * (1.0f - c->squash * 0.42f);
        float body_mat[16], head_mat[16];
        rat_mat4_trs(body_mat, v3_make(c->pos.x, c->pos.y + body_y * cscale, c->pos.z),
                     body_yaw, body_pitch, body_roll, v3_make(sx, sy, sx));
        dl_add_mat(MESH_CAT_BODY, body_mat, tr, tg, tb, c->hit_flash, 0, 0.0f);

        /* Head squints adorably when hit/sneezing! */
        {
            float local[16];
            float sq = 1.0f - c->sneeze_squint * 0.24f;
            rat_mat4_trs(local, v3_make(0.0f, 0.525f, 0.064f), head_yaw, head_pitch, head_roll, v3_make(1.0f + c->sneeze_squint * 0.16f, sq, 1.0f));
            rat_mat4_mul(head_mat, body_mat, local);
            dl_add_mat(MESH_CAT_HEAD, head_mat, tr, tg, tb, c->hit_flash, 0, 0.0f);
        }
        if (c->breed == BREED_BOSS) {
            float cloc[16], cworld[16];
            rat_mat4_trs(cloc, v3_make(0.04f, 0.44f, 0.04f), 0.15f, -0.06f, -0.22f, v3_make(0.92f, 0.92f, 0.92f));
            rat_mat4_mul(cworld, head_mat, cloc);
            dl_add_mat(MESH_CROWN, cworld, 1, 1, 1, c->hit_flash * 0.5f, 0.18f, 0.0f);
        } else if (c->breed == BREED_WIZARD) {
            float hloc[16], hworld[16];
            rat_mat4_trs(hloc, v3_make(0.0f, 0.40f, 0.0f), 0.0f, -0.08f, 0.10f, v3_make(1.05f, 1.05f, 1.05f));
            rat_mat4_mul(hworld, head_mat, hloc);
            dl_add_mat(MESH_WIZARD_HAT, hworld, 1, 1, 1, c->hit_flash * 0.4f, 0.25f, 0.0f);
        } else if (c->breed == BREED_DETECTIVE) {
            float hloc[16], hworld[16];
            rat_mat4_trs(hloc, v3_make(0.0f, 0.42f, 0.04f), 0.0f, -0.04f, 0.0f, v3_make(1.04f, 1.04f, 1.04f));
            rat_mat4_mul(hworld, head_mat, hloc);
            dl_add_mat(MESH_DETECTIVE_HAT, hworld, 1, 1, 1, c->hit_flash * 0.4f, 0.0f, 0.0f);
        }
        {
            float local[16], world[16];
            rat_mat4_trs(local, v3_make(0.0f, 0.274f, -0.383f), 0, tail_pitch, tail_roll, v3_make(tail_puff, 1, tail_puff));
            rat_mat4_mul(world, body_mat, local);
            dl_add_mat(MESH_CAT_TAIL, world, tr, tg, tb, c->hit_flash, 0, 0.0f);
        }
        static const float kPawAnchors[4][3] = {
            { -0.164f, 0.201f,  0.201f }, {  0.164f, 0.201f,  0.201f },
            { -0.183f, 0.201f, -0.219f }, {  0.183f, 0.201f, -0.219f },
        };
        for (int k = 0; k < 4; ++k) {
            float local[16], world[16];
            rat_mat4_trs(local, v3_make(kPawAnchors[k][0], kPawAnchors[k][1] + paw_lift[k], kPawAnchors[k][2]),
                         0, paw_pitch[k], 0, v3_make(1, 1, 1));
            rat_mat4_mul(world, body_mat, local);
            dl_add_mat(MESH_CAT_PAW, world, tr, tg, tb, c->hit_flash, 0, 0.0f);
        }

        /* Soft ground decals: Detective flashlight pool, Wizard aura ring, Buff halo */
        if (c->breed == BREED_DETECTIVE && c->state != CAT_SNEEZED && c->state != CAT_BUBBLED) {
            RatVec3 cone_p = v3_add(c->pos, v3_make(sinf(c->yaw) * 3.1f, 0, cosf(c->yaw) * 3.1f));
            dl_add_decal(cone_p, c->yaw, 3.2f, 5.2f, 1.0f, 0.88f, 0.44f, 0.5f, 0.24f, 1.0f);
        }
        if (c->breed == BREED_WIZARD && c->state != CAT_SNEEZED) {
            float pulse = 2.6f + 0.35f * sinf(t * 4.0f + id_f);
            dl_add_decal(c->pos, 0, pulse, pulse, 0.82f, 0.48f, 1.0f, 0.7f, 0.40f, 2.0f);
        } else if (c->buff_timer > 0.0f) {
            dl_add_decal(c->pos, 0, c->radius * 2.8f, c->radius * 2.8f, 1.0f, 0.82f, 0.32f, 0.6f, 0.35f, 2.0f);
        }
        /* Glossy floating soap bubble around bubbled cats! */
        if (c->state == CAT_BUBBLED) {
            float bsz = cscale * 1.48f;
            dl_add_alpha(MESH_SPHERE, v3_add(c->pos, v3_make(0, -0.05f, 0)), 0, 0, 0,
                         v3_make(bsz, bsz, bsz), 0.72f, 0.94f, 1.0f, 0.65f, 0.36f);
        }

        /* Slug 3D diegetic markers above cats! */
        float my = c->pos.y + cscale * 1.24f + 0.10f * sinf(t * 8.0f + id_f);
        if (c->state == CAT_CATNIP) {
            mu_slug_text_3d(slug, "PURR~", c->pos.x, my, c->pos.z, 0.34f,
                            SLUG_FX_OUTLINE | SLUG_FX_WAVE,
                            0.42f, 1.0f, 0.62f, 0.96f, 0.06f, 0.18f, 0.10f, 1.0f);
        } else if (c->state == CAT_SLEEP) {
            mu_slug_text_3d(slug, "zzZ", c->pos.x, my - 0.15f, c->pos.z, 0.34f,
                            SLUG_FX_OUTLINE | SLUG_FX_WAVE,
                            0.72f, 0.86f, 1.0f, 0.95f, 0.08f, 0.12f, 0.24f, 1.0f);
        } else if (c->state == CAT_ALERT || (c->state == CAT_CHASE && c->saw_player_hide)) {
            mu_slug_text_3d(slug, "!", c->pos.x, my, c->pos.z, 0.56f,
                            SLUG_FX_OUTLINE | SLUG_FX_SHADOW | SLUG_FX_SHAKE,
                            1.0f, 0.28f, 0.22f, 1.0f, 0.18f, 0.04f, 0.04f, 1.0f);
        } else if (c->state == CAT_CONFUSED) {
            mu_slug_text_3d(slug, "?", c->pos.x, my, c->pos.z, 0.50f,
                            SLUG_FX_OUTLINE | SLUG_FX_SHADOW | SLUG_FX_BOUNCE,
                            0.38f, 0.84f, 1.0f, 1.0f, 0.06f, 0.12f, 0.24f, 1.0f);
        } else if (c->state == CAT_SNEEZED) {
            for (int s = 0; s < 3; ++s) {
                float a = t * 7.5f + (float)s * (RAT_PI * 2.0f / 3.0f);
                dl_add_mesh(MESH_CHEESE, v3_make(c->pos.x + cosf(a) * 0.62f * (cscale / 1.05f), my - 0.18f + 0.08f * sinf(a * 2),
                            c->pos.z + sinf(a) * 0.62f * (cscale / 1.05f)), a * 2, 0.3f, 0.3f,
                            v3_make(0.24f, 0.24f, 0.24f), 1, 0.9f, 0.22f, 0, 0.85f, 0.0f);
            }
        }
        if (c->breed == BREED_BOSS && c->state != CAT_SNEEZED) {
            char bbuf[16];
            snprintf(bbuf, sizeof(bbuf), "HP %d", c->hp);
            mu_slug_text_3d(slug, bbuf, c->pos.x, c->pos.y + cscale * 1.48f, c->pos.z, 0.30f,
                            SLUG_FX_OUTLINE, 1.0f, 0.84f, 0.28f, 0.96f, 0.22f, 0.06f, 0.02f, 1.0f);
        }
    }

    /* Bullets (styled per gun mode!) */
    for (int i = 0; i < MAX_BULLETS; ++i) {
        const Bullet *b = &g_game.bullets[i];
        if (!b->active) continue;
        if (b->mode == GUN_BUBBLE) {
            dl_add_alpha(MESH_SPHERE, b->pos, 0, 0, 0, v3_make(0.54f, 0.54f, 0.54f), 0.70f, 0.94f, 1.0f, 0.85f, 0.58f);
        } else if (b->mode == GUN_CANNON) {
            dl_add_mesh(MESH_CHEESE, b->pos, t * 9, t * 4, 0, v3_make(0.62f, 0.62f, 0.62f), 1.0f, 0.58f, 0.16f, 0, 0.95f, 0.0f);
        } else if (b->mode == GUN_BOUNCE) {
            dl_add_mesh(MESH_SPHERE, b->pos, t * 12, 0, 0, v3_make(0.36f, 0.36f, 0.36f), 0.45f, 1.0f, 0.42f, 0, 1.0f, 0.0f);
        } else {
            float sc = (b->sneaky || b->spicy || b->mode == GUN_PEPPER) ? 0.40f : 0.30f;
            dl_add_mesh(MESH_SPHERE, b->pos, t * 8, 0, 0, v3_make(sc, sc, sc),
                        1.0f, (b->spicy || b->mode == GUN_PEPPER) ? 0.32f : (b->sneaky ? 0.72f : 0.90f),
                        (b->spicy || b->mode == GUN_PEPPER) ? 0.12f : (b->sneaky ? 0.12f : 0.22f),
                        0, (b->sneaky || b->spicy) ? 1.0f : 0.75f, 0.0f);
        }
    }

    /* Drifting sunbeam golden dust motes */
    for (int i = 0; i < MAX_DUST; ++i) {
        const DustMote *d = &g_game.dust[i];
        float twinkle = 0.22f + 0.18f * sinf(d->phase * 2.2f);
        dl_add_alpha(MESH_SPHERE, d->pos, 0, 0, 0, v3_make(d->size, d->size, d->size),
                     1.0f, 0.92f, 0.65f, 0.8f, twinkle);
    }

    /* Particles */
    for (int i = 0; i < MAX_PARTICLES; ++i) {
        const Particle *p = &g_game.particles[i];
        if (!p->active) continue;
        float fade = clampf(p->life / p->max_life, 0.0f, 1.0f);
        float sc = p->scale * (0.4f + 0.6f * fade);
        if (p->mesh == MESH_SPHERE) dl_add_alpha(p->mesh, p->pos, p->yaw, 0, 0, v3_make(sc, sc, sc), p->r, p->g, p->b, p->emissive, fade * 0.92f);
        else dl_add_mesh(p->mesh, p->pos, p->yaw, p->yaw * 0.5f, 0, v3_make(sc, sc, sc), p->r, p->g, p->b, 0, p->emissive, 0.0f);
    }

    /* Floating 3D Slug comic popups! */
    for (int i = 0; i < MAX_POPUPS; ++i) {
        const Popup *p = &g_game.popups[i];
        if (!p->active) continue;
        float age = 1.0f - (p->life / p->max_life);
        float alpha = (age > 0.72f) ? (1.0f - (age - 0.72f) / 0.28f) : 1.0f;
        mu_slug_text_3d(slug, p->text, p->pos.x, p->pos.y, p->pos.z, p->size, p->fx,
                        p->r, p->g, p->b, alpha, p->or_, p->og_, p->ob_, clampf(age * 4.5f, 0.0f, 1.0f));
    }

    /* Crisp 2D HUD pills + Slug typography */
    dl_add_hud(116.0f, 34.0f, 196.0f, 40.0f, 0.12f, 0.09f, 0.16f, 0.62f, 0.0f);
    mu_slug_text_2d(slug, "HP", 32.0f, 43.0f, 20.0f, SLUG_FX_OUTLINE, 1.0f, 0.72f, 0.78f, 1.0f, 0.10f, 0.04f, 0.08f, 1.0f, false);
    for (int i = 0; i < PLAYER_MAX_HP; ++i) {
        bool alive = i < pl->hp;
        dl_add_hud(98.0f + (float)i * 38.0f, 34.0f, 24.0f, 24.0f,
                   alive ? 1.0f : 0.35f, alive ? 0.38f : 0.25f, alive ? 0.56f : 0.30f, 0.96f, 1.0f);
    }

    dl_add_hud(116.0f, 76.0f, 196.0f, 28.0f, 0.12f, 0.09f, 0.16f, 0.62f, 0.0f);
    for (int i = 0; i < PLAYER_MAX_AMMO; ++i) {
        bool full = (i < pl->ammo) || (pl->spicy_timer > 0.0f);
        dl_add_hud(40.0f + (float)i * 28.0f, 76.0f, 20.0f, 14.0f,
                   full ? 1.0f : 0.28f, full ? (pl->spicy_timer > 0 ? 0.35f : 0.84f) : 0.25f,
                   full ? (pl->spicy_timer > 0 ? 0.12f : 0.18f) : 0.20f, 0.96f, 0.0f);
    }

    char score_buf[32], wave_buf[32];
    snprintf(score_buf, sizeof(score_buf), "SCORE %d", g_game.score);
    snprintf(wave_buf, sizeof(wave_buf), "WAVE %d", g_game.wave);
    dl_add_hud(win_w - 118.0f, 34.0f, 204.0f, 40.0f, 0.12f, 0.09f, 0.16f, 0.62f, 0.0f);
    mu_slug_text_2d(slug, score_buf, win_w - 118.0f, 43.0f, 21.0f,
                    SLUG_FX_OUTLINE | SLUG_FX_GRADIENT, 1.0f, 0.90f, 0.28f, 1.0f, 0.18f, 0.08f, 0.02f, 1.0f, true);
    mu_slug_text_2d(slug, wave_buf, win_w - 118.0f, 76.0f, 18.0f,
                    SLUG_FX_OUTLINE, 0.56f, 0.92f, 1.0f, 1.0f, 0.06f, 0.10f, 0.18f, 1.0f, true);

    /* REC pill (clickable; F9 hotkey) */
    {
        float rcx = win_w * 0.5f + REC_UI_CX_OFF;
        float blink = 0.55f + 0.45f * sinf(g_game.time * 6.0f);
        dl_add_hud(rcx, REC_UI_CY, REC_UI_HW * 2.0f, REC_UI_HH * 2.0f,
                   g_game.recording ? 0.34f : 0.12f, g_game.recording ? 0.08f : 0.09f,
                   g_game.recording ? 0.10f : 0.16f, 0.78f, 0.30f);
        dl_add_hud(rcx - REC_UI_HW + 16.0f, REC_UI_CY, 11.0f, 11.0f,
                   1.0f, 0.22f, 0.26f, g_game.recording ? blink : 0.55f, 1.0f);
        char rec_buf[48];
        if (g_game.recording) {
            snprintf(rec_buf, sizeof(rec_buf), "STOP REC %02d:%02d",
                     (int)g_game.rec_elapsed / 60, (int)g_game.rec_elapsed % 60);
        } else {
            snprintf(rec_buf, sizeof(rec_buf), "[F9] REC");
        }
        mu_slug_text_2d(slug, rec_buf, rcx + 8.0f, REC_UI_CY + 6.0f, 16.0f,
                        SLUG_FX_OUTLINE, g_game.recording ? 1.0f : 0.95f, g_game.recording ? 0.42f : 0.88f,
                        g_game.recording ? 0.36f : 0.75f, 0.98f,
                        g_game.recording ? 0.20f : 0.10f, 0.04f, 0.06f, 1.0f, true);
    }

    /* Diegetic off-screen beacon for Golden Heist Cheese! */
    if (g_game.heist.active && !g_game.heist.carried && !g_game.title_mode) {
        float sx = 0, sy = 0;
        bool on = rat_cam_world_to_screen(&g_game.cam, v3_add(g_game.heist.pos, v3_make(0, 1.0f, 0)), win_w, win_h, &sx, &sy);
        if (!on || sx < 40.0f || sx > win_w - 40.0f || sy < 40.0f || sy > win_h - 40.0f) {
            float ex = clampf(sx, 78.0f, win_w - 78.0f);
            float ey = clampf(sy, 110.0f, win_h - 90.0f);
            mu_slug_text_2d(slug, "GOLD CHEESE!", ex, ey, 16.0f,
                            SLUG_FX_OUTLINE | SLUG_FX_BOUNCE, 1.0f, 0.90f, 0.22f, 0.96f, 0.20f, 0.10f, 0.02f, 1.0f, true);
        }
    }

    /* Crisp 2D house mini-map (bottom-right) showing 3 rooms, player, gold cheese & cats! */
    if (!g_game.title_mode) {
        float mw = 168.0f, mh = 114.0f;
        float mx = win_w - mw * 0.5f - 18.0f;
        float my = win_h - mh * 0.5f - 44.0f;
        dl_add_hud(mx, my, mw + 6.0f, mh + 6.0f, 0.88f, 0.76f, 0.52f, 0.65f, 0.0f);
        dl_add_hud(mx, my, mw, mh, 0.14f, 0.11f, 0.19f, 0.82f, 0.0f);
        /* Room divider lines */
        float d1x = mx + (-7.5f / (ARENA_HX * 2.0f)) * mw;
        float d2x = mx + ( 7.5f / (ARENA_HX * 2.0f)) * mw;
        dl_add_hud(d1x, my, 1.5f, mh, 0.55f, 0.45f, 0.35f, 0.45f, 0.0f);
        dl_add_hud(d2x, my, 1.5f, mh, 0.55f, 0.45f, 0.35f, 0.45f, 0.0f);
        /* Hiding spots */
        for (int i = 0; i < MAX_HIDING; ++i) {
            float hx = mx + (g_game.hides[i].pos.x / (ARENA_HX * 2.0f)) * mw;
            float hz = my + (g_game.hides[i].pos.z / (ARENA_HZ * 2.0f)) * mh;
            dl_add_hud(hx, hz, 4.5f, 4.5f, 0.45f, 0.86f, 0.72f, 0.68f, 0.0f);
        }
        /* Golden Heist cheese beacon */
        if (g_game.heist.active) {
            float gx = mx + (g_game.heist.pos.x / (ARENA_HX * 2.0f)) * mw;
            float gz = my + (g_game.heist.pos.z / (ARENA_HZ * 2.0f)) * mh;
            float blink = 6.5f + 2.0f * sinf(t * 7.0f);
            dl_add_hud(gx, gz, blink, blink, 1.0f, 0.90f, 0.22f, 0.98f, 1.0f);
        }
        /* Cats */
        for (int i = 0; i < MAX_CATS; ++i) {
            const Cat *c = &g_game.cats[i];
            if (!c->active || c->state == CAT_SNEEZED) continue;
            float cx = mx + (c->pos.x / (ARENA_HX * 2.0f)) * mw;
            float cz = my + (c->pos.z / (ARENA_HZ * 2.0f)) * mh;
            float cr = 1.0f, cg = 0.42f, cb = 0.28f, csz = 5.5f;
            if (c->breed == BREED_BOSS)      { cr = 1.0f; cg = 0.20f; cb = 0.36f; csz = 9.0f; }
            else if (c->breed == BREED_WIZARD){ cr = 0.78f; cg = 0.48f; cb = 1.0f; }
            else if (c->state == CAT_BUBBLED){ cr = 0.55f; cg = 0.94f; cb = 1.0f; }
            else if (c->state == CAT_CATNIP) { cr = 0.42f; cg = 1.0f; cb = 0.62f; }
            else if (c->state == CAT_SLEEP)  { cr = 0.70f; cg = 0.74f; cb = 0.85f; }
            dl_add_hud(cx, cz, csz, csz, cr, cg, cb, 0.96f, 1.0f);
        }
        /* Player rat dot */
        float px = mx + (pl->pos.x / (ARENA_HX * 2.0f)) * mw;
        float pz = my + (pl->pos.z / (ARENA_HZ * 2.0f)) * mh;
        dl_add_hud(px, pz, 7.5f, 7.5f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f);
        dl_add_hud(px, pz, 4.5f, 4.5f, 0.35f, 1.0f, 0.55f, 1.0f, 1.0f);
    }

    bool is_chase = (g_game.cam.mode == RAT_CAM_CHASE);
    if (!g_game.title_mode) {
        char bar_buf[128];
        snprintf(bar_buf, sizeof(bar_buf), "%s  [G]%s  [B]%s  [T]%s  [P] PAUSE  [M]%s",
                 is_chase ? "[C] CHASE" : "[C] DIO",
                 pl->decoy_cd <= 0.0f ? " DECOY" : " ..",
                 pl->catnip_cd <= 0.0f ? " NIP" : " ..",
                 pl->laser_cd <= 0.0f ? " LASER" : " ..",
                 rat_audio_is_muted() ? " OFF" : " ON");
        mu_slug_text_2d(slug, bar_buf, 18.0f, win_h - 18.0f, 14.0f,
                        SLUG_FX_OUTLINE, 0.92f, 0.90f, 0.84f, 0.95f, 0.08f, 0.06f, 0.12f, 1.0f, false);
    }

    if (g_game.combo_count >= 2 || g_game.fever_timer > 0.0f) {
        char cbuf[32];
        if (g_game.fever_timer > 0.0f) snprintf(cbuf, sizeof(cbuf), "FEVER %.1f!", g_game.fever_timer);
        else snprintf(cbuf, sizeof(cbuf), "COMBO x%d!", g_game.combo_count);
        mu_slug_text_2d(slug, cbuf, win_w - 118.0f, 112.0f, 22.0f,
                        SLUG_FX_OUTLINE | SLUG_FX_GRADIENT | SLUG_FX_BOUNCE,
                        1.0f, 0.88f, 0.22f, 1.0f, 0.22f, 0.08f, 0.02f, 1.0f, true);
    }
    if (g_game.best_score > 0) {
        char bbuf[32];
        snprintf(bbuf, sizeof(bbuf), "BEST %d", g_game.best_score);
        mu_slug_text_2d(slug, bbuf, win_w - 118.0f, 138.0f, 14.0f,
                        SLUG_FX_OUTLINE, 0.96f, 0.78f, 0.52f, 0.90f, 0.12f, 0.06f, 0.04f, 1.0f, true);
    }

    if (g_game.title_mode) {
        dl_add_hud(win_w * 0.5f, win_h * 0.5f, win_w, win_h, 0.10f, 0.06f, 0.16f, 0.30f, 0.0f);
        mu_slug_text_2d(slug, "CHEESE HEIST!", win_w * 0.5f, win_h * 0.38f, 76.0f,
                        SLUG_FX_OUTLINE | SLUG_FX_SHADOW | SLUG_FX_GRADIENT | SLUG_FX_BOUNCE,
                        1.0f, 0.90f, 0.24f, 1.0f, 0.22f, 0.08f, 0.02f, 1.0f, true);
        mu_slug_text_2d(slug, "SQUEAK & SNEAK!", win_w * 0.5f, win_h * 0.50f, 30.0f,
                        SLUG_FX_OUTLINE | SLUG_FX_WAVE,
                        0.52f, 0.96f, 0.88f, 1.0f, 0.06f, 0.14f, 0.16f, 1.0f, true);
        mu_slug_text_2d(slug, "[SPACE] START", win_w * 0.5f, win_h * 0.64f, 30.0f,
                        SLUG_FX_OUTLINE | SLUG_FX_BOUNCE,
                        1.0f, 0.98f, 0.92f, 1.0f, 0.14f, 0.08f, 0.18f, 1.0f, true);
    }
    if (g_game.paused) {
        dl_add_hud(win_w * 0.5f, win_h * 0.5f, win_w, win_h, 0.08f, 0.06f, 0.14f, 0.42f, 0.0f);
        mu_slug_text_2d(slug, "PAUSED - PHOTO MODE", win_w * 0.5f, win_h * 0.46f, 44.0f,
                        SLUG_FX_OUTLINE | SLUG_FX_SHADOW,
                        0.68f, 0.94f, 1.0f, 1.0f, 0.06f, 0.10f, 0.20f, 1.0f, true);
        mu_slug_text_2d(slug, "ORBIT: Q/E  ZOOM: WHEEL  [P] RESUME", win_w * 0.5f, win_h * 0.56f, 20.0f,
                        SLUG_FX_OUTLINE, 1.0f, 0.90f, 0.34f, 0.96f, 0.16f, 0.08f, 0.02f, 1.0f, true);
    }

    if (pl->hiding) {
        mu_slug_text_2d(slug, "HIDDEN!", win_w * 0.5f, win_h - 32.0f, 22.0f,
                        SLUG_FX_OUTLINE | SLUG_FX_WAVE, 0.42f, 0.98f, 0.68f, 1.0f, 0.06f, 0.14f, 0.10f, 1.0f, true);
    } else if (pl->gun_timer > 0.0f && pl->gun_mode != GUN_NORMAL) {
        const char *mname = "POWER";
        float mr = 1, mg = 0.85f, mb = 0.25f;
        if (pl->gun_mode == GUN_SPREAD)      { mname = "TRIPLE CHEDDAR"; mr = 1.0f; mg = 0.86f; mb = 0.22f; }
        else if (pl->gun_mode == GUN_BOUNCE) { mname = "SWISS RICOCHET"; mr = 0.48f; mg = 1.0f; mb = 0.44f; }
        else if (pl->gun_mode == GUN_CANNON) { mname = "MEGA GOUDA";     mr = 1.0f; mg = 0.56f; mb = 0.18f; }
        else if (pl->gun_mode == GUN_PEPPER) { mname = "PEPPER CONE";    mr = 1.0f; mg = 0.32f; mb = 0.24f; }
        else if (pl->gun_mode == GUN_BUBBLE) { mname = "MILK BUBBLE";    mr = 0.58f; mg = 0.94f; mb = 1.0f; }
        char mbuf[40];
        snprintf(mbuf, sizeof(mbuf), "%s %.1f", mname, pl->gun_timer);
        mu_slug_text_2d(slug, mbuf, win_w * 0.5f, win_h - 32.0f, 22.0f,
                        SLUG_FX_OUTLINE | SLUG_FX_BOUNCE, mr, mg, mb, 1.0f, 0.08f, 0.08f, 0.14f, 1.0f, true);
    } else if (pl->spicy_timer > 0.0f) {
        mu_slug_text_2d(slug, "SPICY RAPID!", win_w * 0.5f, win_h - 32.0f, 22.0f,
                        SLUG_FX_OUTLINE | SLUG_FX_SHAKE, 1.0f, 0.42f, 0.16f, 1.0f, 0.22f, 0.04f, 0.02f, 1.0f, true);
    }

    if (is_chase && !g_game.game_over) {
        dl_add_hud(win_w * 0.5f, win_h * 0.5f, 18.0f, 3.0f, 1.0f, 0.92f, 0.35f, 0.85f, 0.0f);
        dl_add_hud(win_w * 0.5f, win_h * 0.5f, 3.0f, 18.0f, 1.0f, 0.92f, 0.35f, 0.85f, 0.0f);
    }

    if (fabsf(g_game.flash_banner) > 0.01f) {
        bool gold = g_game.flash_banner > 0.0f;
        float a = fminf(0.32f, fabsf(g_game.flash_banner) * 0.45f);
        dl_add_hud(win_w * 0.5f, 8.0f, win_w, 16.0f, gold ? 1.0f : 1.0f, gold ? 0.86f : 0.25f, gold ? 0.22f : 0.32f, a, 0.0f);
        dl_add_hud(win_w * 0.5f, win_h - 8.0f, win_w, 16.0f, gold ? 1.0f : 1.0f, gold ? 0.86f : 0.25f, gold ? 0.22f : 0.32f, a, 0.0f);
    }

    if (g_game.game_over) {
        dl_add_hud(win_w * 0.5f, win_h * 0.5f, win_w, win_h, 0.10f, 0.06f, 0.14f, 0.56f, 0.0f);
        mu_slug_text_2d(slug, "GAME OVER!", win_w * 0.5f, win_h * 0.46f, 68.0f,
                        SLUG_FX_OUTLINE | SLUG_FX_SHADOW | SLUG_FX_GRADIENT | SLUG_FX_BOUNCE,
                        1.0f, 0.36f, 0.42f, 1.0f, 0.18f, 0.02f, 0.06f, 1.0f, true);
        mu_slug_text_2d(slug, "[R] PLAY AGAIN", win_w * 0.5f, win_h * 0.58f, 28.0f,
                        SLUG_FX_OUTLINE | SLUG_FX_WAVE,
                        1.0f, 0.90f, 0.28f, 1.0f, 0.18f, 0.08f, 0.02f, 1.0f, true);
    }
}

/* ------------------------------------------------------------------------- */
/* Main                                                                      */
/* ------------------------------------------------------------------------- */

int main(void) {
    Platform platform = {0};
    PlatformDesc pdesc = { .title = "CHEESE HEIST: Squeak & Sneak!", .width = 1280, .height = 720, .resizable = true };
    if (!init_platform(&platform, &pdesc)) { fprintf(stderr, "rat_cats: failed to init platform\n"); return 1; }

    Ctx ctx = {0};
    GpuStatus st = init_ctx_platform(&ctx, &platform, &(CtxDesc){
        .app_name = "rat_cats", .app_version = 1, .enable_validation = true,
    });
    if (st != STATUS_OK) { fprintf(stderr, "rat_cats: init_ctx_platform failed: %s\n", status_str(st)); shutdown_platform(&platform); return 1; }

    st = create_swapchain(&ctx, &(SwapchainDesc){
        .width = platform.width, .height = platform.height,
        .color_format = FORMAT_UNDEFINED, .present_mode = PRESENT_MODE_FIFO,
    });
    if (st != STATUS_OK) { fprintf(stderr, "rat_cats: create_swapchain failed: %s\n", status_str(st)); shutdown_ctx(&ctx); shutdown_platform(&platform); return 1; }

    Shader shader = create_shader_slang(&ctx, "shaders/rat_cats.slang");
    if (!shader.h) { fprintf(stderr, "rat_cats: failed to load shaders/rat_cats.slang\n"); shutdown_ctx(&ctx); shutdown_platform(&platform); return 1; }

    /* Zero-warning vertex-only shadow shader */
    Shader shader_shadow = {0};
    size_t sh_spv_sz = 0;
    uint8_t *sh_spv = load_file_bytes("build/rat_shadow.vert.spv", &sh_spv_sz);
    if (sh_spv) {
        shader_shadow = create_shader(&ctx, &(ShaderDesc){
            .vs_spirv = sh_spv, .vs_size_bytes = sh_spv_sz,
            .fs_spirv = NULL, .fs_size_bytes = 0,
            .debug_name = "rat_shadow_vs",
        });
        free(sh_spv);
    }

    Pipeline pipe_shadow = create_pipeline(&ctx, &(PipelineDesc){
        .shader = shader_shadow.h ? shader_shadow : shader, .num_colors = 0, .depth_format = FORMAT_D32_SFLOAT,
        .topology_class = TOPOLOGY_CLASS_TRIANGLE, .debug_name = "rat_shadow",
    });
    Pipeline pipe_opaque = create_pipeline(&ctx, &(PipelineDesc){
        .shader = shader, .num_colors = 1, .color_formats[0] = ctx.swapchain.cold.format,
        .depth_format = FORMAT_D32_SFLOAT, .blend[0] = blend_preset(BLEND_DISABLED),
        .topology_class = TOPOLOGY_CLASS_TRIANGLE, .debug_name = "rat_opaque",
    });
    Pipeline pipe_alpha = create_pipeline(&ctx, &(PipelineDesc){
        .shader = shader, .num_colors = 1, .color_formats[0] = ctx.swapchain.cold.format,
        .depth_format = FORMAT_D32_SFLOAT, .blend[0] = blend_preset(BLEND_ALPHA),
        .topology_class = TOPOLOGY_CLASS_TRIANGLE, .debug_name = "rat_alpha",
    });

    SlugCtx slug = {0};
    if (!mu_slug_init(&slug, &ctx, ctx.swapchain.cold.format, FORMAT_D32_SFLOAT, "shaders/mu_slug.slang")) {
        fprintf(stderr, "rat_cats: mu_slug_init failed\n");
    }

    /* Hardware PCF directional shadow map + compare sampler */
    ImageView shadow_view = {0};
    Image shadow_img = create_image(&ctx, &(ImageDesc){
        .width = SHADOW_MAP_RES, .height = SHADOW_MAP_RES, .format = FORMAT_D32_SFLOAT,
        .usage = IMAGE_USAGE_DEPTH_ATTACHMENT | IMAGE_USAGE_SAMPLED, .debug_name = "rat_shadow_map",
    }, &shadow_view);
    Sampler shadow_samp = create_sampler(&ctx, &(SamplerDesc){
        .linear_filter = true, .repeat = false, .compare_enable = true,
        .compare_op = COMPARE_GREATER, .debug_name = "rat_shadow_samp",
    });
    uint32_t shadow_tex_slot = image_view_srv(&ctx, shadow_view);
    uint32_t shadow_samp_slot = 0u;
    sampler_bind(&ctx, shadow_samp, &shadow_samp_slot);
    bindless_flush(&ctx);

    /* Static mesh buffers */
    Buffer vb = create_buffer(&ctx, &(BufferDesc){
        .size_bytes = sizeof(kRatVertices), .usage = BUFFER_USAGE_SHADER_DEVICE_ADDRESS | BUFFER_USAGE_STORAGE,
        .memory = MEM_HOST_UPLOAD, .debug_name = "rat_verts",
    });
    Buffer ib = create_buffer(&ctx, &(BufferDesc){
        .size_bytes = sizeof(kRatIndices), .usage = BUFFER_USAGE_SHADER_DEVICE_ADDRESS | BUFFER_USAGE_STORAGE,
        .memory = MEM_HOST_UPLOAD, .debug_name = "rat_indices",
    });
    memcpy(buffer_map(&ctx, vb), kRatVertices, sizeof(kRatVertices)); buffer_unmap(&ctx, vb);
    memcpy(buffer_map(&ctx, ib), kRatIndices, sizeof(kRatIndices));   buffer_unmap(&ctx, ib);
    uint64_t vb_addr = buffer_address(&ctx, vb);
    uint64_t ib_addr = buffer_address(&ctx, ib);

    uint64_t inst_slot_bytes = (uint64_t)MAX_INSTANCES * sizeof(RatInstance);
    Buffer inst_buf = create_buffer(&ctx, &(BufferDesc){
        .size_bytes = inst_slot_bytes * MU_VK_FRAMES_IN_FLIGHT,
        .usage = BUFFER_USAGE_SHADER_DEVICE_ADDRESS | BUFFER_USAGE_STORAGE,
        .memory = MEM_HOST_UPLOAD, .debug_name = "rat_instances",
    });
    uint8_t *inst_base_ptr  = (uint8_t *)buffer_map(&ctx, inst_buf);
    uint64_t inst_base_addr = buffer_address(&ctx, inst_buf);

    /* Directional sun ortho reverse-Z matrix */
    RatVec3 sun_n = v3_norm_or(kSunDir, v3_make(0.5f, 0.8f, 0.3f));
    float l_view[16], l_proj[16], l_vp[16];
    rat_mat4_look_at(l_view, v3_scale(sun_n, 26.0f), v3_make(0.0f, 0.0f, 0.0f), v3_make(0.0f, 1.0f, 0.0f));
    mat4_ortho_rz(l_proj, -14.5f, 14.5f, -13.0f, 13.0f, 4.0f, 52.0f);
    rat_mat4_mul(l_vp, l_proj, l_view);

    uint32_t depth_w = 0, depth_h = 0;
    Image depth_img = {0};
    ImageView depth_view = {0};

    game_reset();
    rat_audio_init();
    recorder_init(&g_recorder, &(RecorderDesc){ .fps = 30u, .quality = 85, .hotkey = MU_KEY_F9 });

    if (getenv("RAT_TEST_CAM")) {
        g_game.cam.mode = RAT_CAM_CHASE;
        g_game.cam.blend = 1.0f;
        g_game.cam.chase_yaw = wrap_angle(g_game.player.yaw);
    }
    if (getenv("RAT_TEST_BOSS")) spawn_cat(true);

    const char *test_frames_env = getenv("RAT_TEST_FRAMES");
    if (!test_frames_env) g_game.title_mode = true;
    int max_frames = test_frames_env ? atoi(test_frames_env) : 0;
    int frame_count = 0;

    printf("CHEESE HEIST ready! WASD move | LMB/F shoot | Space hide | Shift dash | G decoy | B catnip | T laser | P pause | C/Tab cam | M mute | R restart | F9 record\n");

    while (poll_platform(&platform)) {
        if (mu_input_key_pressed(&platform.input, MU_KEY_ESCAPE)) break;
        float dt = platform.input.dt;
        if (dt <= 0.0f || dt > 0.05f) dt = 1.0f / 60.0f;

        uint32_t w = platform.width ? platform.width : 1u;
        uint32_t h = platform.height ? platform.height : 1u;
        if (w != depth_w || h != depth_h) {
            if (depth_view.h) destroy_image_view(&ctx, depth_view);
            if (depth_img.h)  destroy_image(&ctx, depth_img);
            depth_img = create_image(&ctx, &(ImageDesc){
                .width = w, .height = h, .format = FORMAT_D32_SFLOAT,
                .usage = IMAGE_USAGE_DEPTH_ATTACHMENT, .debug_name = "rat_depth",
            }, &depth_view);
            depth_w = w; depth_h = h;
        }

        recorder_handle_input(&g_recorder, &ctx, &platform);
        if (mu_input_mouse_pressed(&platform.input, MU_MOUSE_LEFT) &&
            rat_rec_ui_hover(&platform)) {
            recorder_toggle(&g_recorder, &ctx);
        }
        g_game.recording   = recorder_is_recording(&g_recorder);
        g_game.rec_elapsed = (float)g_recorder.elapsed;
        update_game(&platform, dt);
        recorder_begin_frame(&g_recorder, &ctx, dt);

        ImageView color_view;
        Cmd *cmd = frame_begin(&ctx, &color_view);
        if (!cmd) {
            if (ctx.hot.frame_status != STATUS_OK || ctx.hot.device_lost) break;
            continue;
        }

        uint32_t slot = ctx.hot.frame_slot;
        mu_slug_begin(&slug, slot);
        emit_world_and_hud(&slug, (float)w, (float)h);

        RatInstance *dst = (RatInstance *)(inst_base_ptr + (uint64_t)slot * inst_slot_bytes);
        uint64_t slot_addr = inst_base_addr + (uint64_t)slot * inst_slot_bytes;
        uint32_t cursor = 0;
        uint32_t op_off[MESH_COUNT] = {0}, op_cnt[MESH_COUNT] = {0};
        for (int m = 0; m < MESH_COUNT; ++m) {
            uint32_t c = g_dl.opaque_count[m];
            if (!c) continue;
            if (cursor + c > MAX_INSTANCES) c = MAX_INSTANCES - cursor;
            memcpy(dst + cursor, g_dl.opaque_items[m], (size_t)c * sizeof(RatInstance));
            op_off[m] = cursor; op_cnt[m] = c; cursor += c;
        }
        uint32_t al_off[MESH_COUNT] = {0}, al_cnt[MESH_COUNT] = {0};
        for (int m = 0; m < MESH_COUNT; ++m) {
            uint32_t c = g_dl.alpha_count[m];
            if (!c) continue;
            if (cursor + c > MAX_INSTANCES) c = MAX_INSTANCES - cursor;
            memcpy(dst + cursor, g_dl.alpha_items[m], (size_t)c * sizeof(RatInstance));
            al_off[m] = cursor; al_cnt[m] = c; cursor += c;
        }
        uint32_t hud_off = cursor, hud_cnt = g_dl.hud_count;
        if (cursor + hud_cnt > MAX_INSTANCES) hud_cnt = MAX_INSTANCES - cursor;
        if (hud_cnt > 0) { memcpy(dst + cursor, g_dl.hud_items, (size_t)hud_cnt * sizeof(RatInstance)); cursor += hud_cnt; }

        /* Dynamic player-centered texel-snapped directional shadow map for crisp shadows across 44x30m house */
        {
            float sh_half = 18.5f;
            float snap = (sh_half * 2.0f) / (float)SHADOW_MAP_RES;
            RatVec3 sh_center = v3_make(
                floorf(g_game.player.pos.x / snap) * snap,
                0.0f,
                floorf(g_game.player.pos.z / snap) * snap
            );
            rat_mat4_look_at(l_view, v3_add(sh_center, v3_scale(sun_n, 28.0f)), sh_center, v3_make(0.0f, 1.0f, 0.0f));
            mat4_ortho_rz(l_proj, -sh_half, sh_half, -sh_half, sh_half, 4.0f, 58.0f);
            rat_mat4_mul(l_vp, l_proj, l_view);
        }

        /* Pass 1: 2048x2048 directional shadow map */
        {
            RatFrameUbo sh_ubo = {
                .vp0 = {l_vp[0], l_vp[1], l_vp[2], l_vp[3]},
                .vp1 = {l_vp[4], l_vp[5], l_vp[6], l_vp[7]},
                .vp2 = {l_vp[8], l_vp[9], l_vp[10], l_vp[11]},
                .vp3 = {l_vp[12], l_vp[13], l_vp[14], l_vp[15]},
                .sun_dir = {sun_n.x, sun_n.y, sun_n.z, 0.0f},
                .shadow_info = {0, 0, 0, 0},
            };
            Slice sh_slice = {0};
            uniform_push(&ctx, &sh_ubo, sizeof(sh_ubo), &sh_slice);

            ImageBarrier to_depth = {
                .img = shadow_img, .aspect = ASPECT_DEPTH,
                .src_stage = STAGE_FRAGMENT_SHADER, .src_access = ACCESS_SHADER_READ,
                .dst_stage = STAGE_EARLY_FRAGMENT_TESTS | STAGE_LATE_FRAGMENT_TESTS,
                .dst_access = ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE,
                .new_layout = LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
            };
            cmd_barrier(cmd, &(BarrierDesc){ .images = &to_depth, .num_image_barriers = 1 });

            PassDesc sh_pass = {
                .num_colors = 0,
                .depth = {
                    .view = shadow_view, .load = LOAD_OP_CLEAR, .store = STORE_OP_STORE,
                    .final_layout = LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, .depth_clear = 0.0f,
                },
            };
            pass_begin(cmd, &sh_pass);
            cmd_bind_frame_uniform(cmd, sh_slice);
            cmd_bind_pipeline(cmd, pipe_shadow);
            DrawState st_sh = {
                .cull = CULL_BACK, .front_face = FRONT_CCW, .depth_compare = COMPARE_GREATER,
                .depth_bias_enable = 1, .depth_constant_bias = -1.25f, .depth_slope_bias = -1.75f,
            };
            cmd_set_state(cmd, &st_sh);
            for (int m = 1; m < MESH_COUNT; ++m) { /* skip floor MESH_QUAD */
                if (!op_cnt[m] || m == MESH_WALL_CLOCK || m == MESH_MOUSE_HOLE) continue;
                RatPush pc = { vb_addr, ib_addr, slot_addr + (uint64_t)op_off[m] * sizeof(RatInstance), kRatMeshes[m].first_index, 0 };
                cmd_push_constants(cmd, 0u, &pc, sizeof(pc));
                cmd_draw(cmd, kRatMeshes[m].index_count, op_cnt[m], 0, 0);
            }
            pass_end(cmd);

            ImageBarrier to_read = {
                .img = shadow_img, .aspect = ASPECT_DEPTH,
                .src_stage = STAGE_EARLY_FRAGMENT_TESTS | STAGE_LATE_FRAGMENT_TESTS,
                .src_access = ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE,
                .dst_stage = STAGE_FRAGMENT_SHADER, .dst_access = ACCESS_SHADER_READ,
                .new_layout = LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            };
            cmd_barrier(cmd, &(BarrierDesc){ .images = &to_read, .num_image_barriers = 1 });
        }

        /* Pass 2: Main 3D scene + HUD + Slug vector text */
        const float *vp = g_game.cam.view_proj;
        RatFrameUbo ubo = {
            .vp0 = {vp[0], vp[1], vp[2], vp[3]}, .vp1 = {vp[4], vp[5], vp[6], vp[7]},
            .vp2 = {vp[8], vp[9], vp[10], vp[11]}, .vp3 = {vp[12], vp[13], vp[14], vp[15]},
            .lvp0 = {l_vp[0], l_vp[1], l_vp[2], l_vp[3]}, .lvp1 = {l_vp[4], l_vp[5], l_vp[6], l_vp[7]},
            .lvp2 = {l_vp[8], l_vp[9], l_vp[10], l_vp[11]}, .lvp3 = {l_vp[12], l_vp[13], l_vp[14], l_vp[15]},
            .cam_pos = {g_game.cam.eye.x, g_game.cam.eye.y, g_game.cam.eye.z, g_game.time},
            .sun_dir = {sun_n.x, sun_n.y, sun_n.z, g_game.hide_dim},
            .resolution = {(float)w, (float)h, (float)g_game.cam.mode, g_game.hide_dim},
            .shadow_info = {(float)shadow_tex_slot, (float)shadow_samp_slot, 1.0f, 1.0f / (float)SHADOW_MAP_RES},
        };
        Slice ubo_slice = {0};
        uniform_push(&ctx, &ubo, sizeof(ubo), &ubo_slice);

        PassDesc pass = {
            .num_colors = 1,
            .colors[0] = { .view = color_view, .load = LOAD_OP_CLEAR, .store = STORE_OP_STORE,
                           .final_layout = LAYOUT_UNDEFINED, .clear = {0.13f, 0.11f, 0.18f, 1.0f} },
            .depth = { .view = depth_view, .load = LOAD_OP_CLEAR, .store = STORE_OP_DONT_CARE, .depth_clear = 0.0f },
        };
        pass_begin(cmd, &pass);
        cmd_bind_frame_uniform(cmd, ubo_slice);

        cmd_bind_pipeline(cmd, pipe_opaque);
        DrawState st_opaque = { .cull = CULL_BACK, .front_face = FRONT_CCW, .depth_compare = COMPARE_GREATER };
        cmd_set_state(cmd, &st_opaque);
        for (int m = 0; m < MESH_COUNT; ++m) {
            if (!op_cnt[m]) continue;
            RatPush pc = { vb_addr, ib_addr, slot_addr + (uint64_t)op_off[m] * sizeof(RatInstance), kRatMeshes[m].first_index, 0 };
            cmd_push_constants(cmd, 0u, &pc, sizeof(pc));
            cmd_draw(cmd, kRatMeshes[m].index_count, op_cnt[m], 0, 0);
        }

        cmd_bind_pipeline(cmd, pipe_alpha);
        DrawState st_alpha = { .cull = CULL_BACK, .front_face = FRONT_CCW, .depth_compare = COMPARE_GREATER, .depth_write_off = 1 };
        cmd_set_state(cmd, &st_alpha);
        for (int m = 0; m < MESH_COUNT; ++m) {
            if (!al_cnt[m]) continue;
            RatPush pc = { vb_addr, ib_addr, slot_addr + (uint64_t)al_off[m] * sizeof(RatInstance), kRatMeshes[m].first_index, 0 };
            cmd_push_constants(cmd, 0u, &pc, sizeof(pc));
            cmd_draw(cmd, kRatMeshes[m].index_count, al_cnt[m], 0, 0);
        }

        if (hud_cnt > 0) {
            DrawState st_hud = { .cull = CULL_NONE, .depth_compare = COMPARE_ALWAYS, .depth_write_off = 1 };
            cmd_set_state(cmd, &st_hud);
            RatPush pc = { vb_addr, ib_addr, slot_addr + (uint64_t)hud_off * sizeof(RatInstance), kRatMeshes[MESH_QUAD].first_index, 0 };
            cmd_push_constants(cmd, 0u, &pc, sizeof(pc));
            cmd_draw(cmd, kRatMeshes[MESH_QUAD].index_count, hud_cnt, 0, 0);
        }

        /* Camera right & up vectors for Slug 3D billboarded comic popups */
        RatVec3 cam_fwd = v3_norm_or(v3_sub(g_game.cam.target, g_game.cam.eye), v3_make(0, 0, -1));
        RatVec3 cam_right = v3_norm_or(v3_cross(cam_fwd, v3_make(0, 1, 0)), v3_make(1, 0, 0));
        RatVec3 cam_up = v3_cross(cam_right, cam_fwd);
        float cr[3] = { cam_right.x, cam_right.y, cam_right.z };
        float cu[3] = { cam_up.x, cam_up.y, cam_up.z };
        mu_slug_flush(&slug, &ctx, cmd, vp, cr, cu, (float)w, (float)h, g_game.time);

        pass_end(cmd);
        frame_end(&ctx);
        recorder_end_frame(&g_recorder, &ctx);
        g_game.recording   = recorder_is_recording(&g_recorder);
        g_game.rec_elapsed = (float)g_recorder.elapsed;
        g_game.rec_frames  = g_recorder.frames;

        frame_count++;
        if (max_frames > 0 && frame_count >= max_frames) {
            printf("rat_cats: completed %d test frames (score=%d, wave=%d, boss=%d, cam=%d)\n",
                   frame_count, g_game.score, g_game.wave, has_active_boss() ? 1 : 0, (int)g_game.cam.mode);
            break;
        }
    }

    recorder_shutdown(&g_recorder);
    rat_audio_shutdown();
    ctx_wait_idle(&ctx);
    mu_slug_shutdown(&slug, &ctx);
    if (depth_view.h) destroy_image_view(&ctx, depth_view);
    if (depth_img.h)  destroy_image(&ctx, depth_img);
    sampler_unbind(&ctx, shadow_samp_slot); /* shutdown_ctx reaps shadow_samp after retiring slot */
    if (shadow_view.h) destroy_image_view(&ctx, shadow_view);
    if (shadow_img.h)  destroy_image(&ctx, shadow_img);
    destroy_buffer(&ctx, inst_buf);
    destroy_buffer(&ctx, ib);
    destroy_buffer(&ctx, vb);
    destroy_pipeline(&ctx, pipe_alpha);
    destroy_pipeline(&ctx, pipe_opaque);
    destroy_pipeline(&ctx, pipe_shadow);
    if (shader_shadow.h) destroy_shader(&ctx, shader_shadow);
    destroy_shader(&ctx, shader);
    shutdown_ctx(&ctx);
    shutdown_platform(&platform);
    return 0;
}
