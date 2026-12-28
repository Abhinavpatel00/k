/*
 * SUNBELL -- A Tiny, Sunlit 3D Slingshot-Chime Ricochet Game
 * Built with Sculta 0.5.1 geometry + C11 + Vulkan 1.3 (mu_vk) + Slang + mu_slug.
 *
 * Controls:
 *   WASD / Arrows      : Roll & steer
 *   Space / Left Click : Hold to coil, release to Slingshot Dash (tap for quick dash-hop!)
 *   Shift / Right Click: Ground-Drop / Brake Ring (cancels drift, emits shockwave)
 *   R                  : Instant restart
 *   M                  : Toggle sound
 *   Esc                : Quit
 */

#include "../desktop/mu_platform.h"
#include "../desktop/mu_slug.h"
#include "../desktop/mu_vk.h"
#include "sunbell_assets/sunbell_audio.h"
#include "sunbell_assets/sunbell_meshes.h"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PI_F           3.14159265358979f
#define TAU_F          6.28318530717959f
#define SHADOW_MAP_RES 2048u
#define MAX_INSTANCES  2048u

#define MAIN_DECK_R    11.15f
#define MAIN_DECK_YOFF (-8.51f)
#define NUM_PADS       4
#define PAD_R          2.45f
#define PAD_DIST       11.15f
#define PAD_YOFF       (-2.98f)

#define MAX_BELLS      12
#define MAX_PUFFS      10
#define MAX_RINGS      24
#define MAX_PARTICLES  220
#define MAX_PETALS     56
#define MAX_POPUPS     16
#define NUM_CLOUDS     18

/* ------------------------------------------------------------------------- */
/* GPU ABI (matches shaders/sunbell.slang)                                   */
/* ------------------------------------------------------------------------- */

typedef struct SbInstance {
    float c0[4], c1[4], c2[4], c3[4];
    float tint[4];
    float extra[4]; /* x=mode, y=param, z=emissive, w=alpha */
} SbInstance;

typedef struct SbFrameUbo {
    float vp0[4], vp1[4], vp2[4], vp3[4];
    float lvp0[4], lvp1[4], lvp2[4], lvp3[4];
    float cam_pos[4];
    float sun_dir[4];
    float resolution[4];
    float shadow_info[4];
    float sky_zenith[4];
    float sky_horizon[4];
} SbFrameUbo;

typedef struct SbPush {
    uint64_t verts_addr;
    uint64_t indices_addr;
    uint64_t instances_addr;
    uint32_t base_index;
    uint32_t pad;
} SbPush;

/* ------------------------------------------------------------------------- */
/* Math Helpers                                                              */
/* ------------------------------------------------------------------------- */

typedef struct V3 { float x, y, z; } V3;
static inline V3 v3(float x, float y, float z) { return (V3){x, y, z}; }
static inline V3 v3_add(V3 a, V3 b) { return v3(a.x+b.x, a.y+b.y, a.z+b.z); }
static inline V3 v3_sub(V3 a, V3 b) { return v3(a.x-b.x, a.y-b.y, a.z-b.z); }
static inline V3 v3_scale(V3 a, float s) { return v3(a.x*s, a.y*s, a.z*s); }
static inline float v3_dot(V3 a, V3 b) { return a.x*b.x + a.y*b.y + a.z*b.z; }
static inline V3 v3_cross(V3 a, V3 b) {
    return v3(a.y*b.z - a.z*b.y, a.z*b.x - a.x*b.z, a.x*b.y - a.y*b.x);
}
static inline float v3_len_sq(V3 a) { return v3_dot(a, a); }
static inline float v3_len(V3 a) { return sqrtf(v3_len_sq(a)); }
static inline V3 v3_norm(V3 a) {
    float l = v3_len(a);
    return (l > 1e-6f) ? v3_scale(a, 1.0f / l) : v3(0, 0, 1);
}
static inline float clampf(float x, float lo, float hi) { return x < lo ? lo : (x > hi ? hi : x); }
static inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }
static inline float smooth_damp(float cur, float tgt, float rate, float dt) {
    return lerpf(cur, tgt, 1.0f - expf(-rate * dt));
}
static inline float wrap_angle(float a) {
    while (a > PI_F) a -= TAU_F;
    while (a < -PI_F) a += TAU_F;
    return a;
}

static void m4_mul(float out[16], const float a[16], const float b[16]) {
    float r[16];
    for (int c = 0; c < 4; ++c) {
        for (int row = 0; row < 4; ++row) {
            r[c*4 + row] = a[0*4+row]*b[c*4+0] + a[1*4+row]*b[c*4+1]
                         + a[2*4+row]*b[c*4+2] + a[3*4+row]*b[c*4+3];
        }
    }
    memcpy(out, r, sizeof(r));
}

static void m4_look_at(float out[16], V3 eye, V3 center, V3 up) {
    V3 f = v3_norm(v3_sub(center, eye));
    V3 s = v3_norm(v3_cross(f, up));
    V3 u = v3_cross(s, f);
    out[0]=s.x;  out[4]=s.y;  out[8]=s.z;   out[12]=-v3_dot(s, eye);
    out[1]=u.x;  out[5]=u.y;  out[9]=u.z;   out[13]=-v3_dot(u, eye);
    out[2]=-f.x; out[6]=-f.y; out[10]=-f.z; out[14]= v3_dot(f, eye);
    out[3]=0;    out[7]=0;    out[11]=0;    out[15]=1;
}

static void m4_persp_rz(float out[16], float fovy, float aspect, float near_z) {
    float f = 1.0f / tanf(fovy * 0.5f);
    memset(out, 0, 64);
    out[0]  = f / aspect;
    out[5]  = f;
    out[11] = -1.0f;
    out[14] = near_z;
}

static void m4_ortho_rz(float out[16], float l, float r, float b, float t, float n, float f) {
    memset(out, 0, 64);
    out[0]  = 2.0f / (r - l);
    out[5]  = 2.0f / (t - b);
    out[10] = 1.0f / (f - n);
    out[12] = -(r + l) / (r - l);
    out[13] = -(t + b) / (t - b);
    out[14] = f / (f - n);
    out[15] = 1.0f;
}

/* ------------------------------------------------------------------------- */
/* Game State                                                                */
/* ------------------------------------------------------------------------- */

typedef enum GameMode {
    MODE_TITLE = 0,
    MODE_PLAYING,
    MODE_GAMEOVER,
} GameMode;

typedef struct Bell {
    bool  active;
    bool  rung;
    bool  jade;        /* deep jade bell: 2x points + bigger shockwave! */
    int   chain_order; /* 0 = un-rung, 1..N = order rung this wave */
    V3    base_pos;
    V3    pos;
    float radius;
    float phase;
    float spawn_t;     /* 0..1 springy sprout-in animation */
    float swing_amp;
    float swing_angle;
    float swing_phase;
    float glow;
    float flash;
} Bell;

typedef struct Puff {
    bool  active;
    V3    pos;
    V3    vel;
    float yaw;
    float phase;
    float spawn_t;
    float radius;
    int   target_bell;
    float squash;
} Puff;

typedef struct RingFx {
    bool  active;
    V3    pos;
    float age;
    float life;
    float r_start;
    float r_end;
    float width;
    float col[3];
    float alpha;
    float fill;
} RingFx;

typedef struct Particle {
    bool  active;
    V3    pos;
    V3    vel;
    float age;
    float life;
    float size;
    float col[3];
    float glow;
    bool  gravity;
} Particle;

typedef struct Petal {
    V3    pos;
    float phase;
    float speed;
    float spin;
    float col[3];
    float size;
} Petal;

typedef struct Popup {
    bool  active;
    V3    pos;
    float age;
    float life;
    char  text[24];
    float col[3];
} Popup;

typedef struct Cloud {
    float angle;
    float dist;
    float y;
    float scale;
    float speed;
    float yaw;
} Cloud;

typedef struct GameState {
    GameMode mode;
    float    time;
    float    hitstop;
    float    slowmo_timer;
    float    harmony_flash;
    float    shake;

    /* Score / progression */
    int   score;
    int   best_score;
    int   wave;
    int   lives;
    int   combo;
    int   max_combo;
    float combo_timer;
    float sun_time;
    float max_sun_time;
    int   last_tick_sec;
    int   bells_rung_wave;
    int   bells_total_wave;
    int   bells_total_run;
    int   puffs_popped_run;
    float wave_clear_delay;
    bool  wave_clearing;
    int   last_rung_idx;
    int   first_rung_idx;

    /* Hero sprite physics */
    V3    pos;
    V3    vel;
    float yaw;
    float pitch;
    float roll;
    bool  grounded;
    float coyote;
    float squash;       /* >1 tall stretch, <1 flat squash */
    float bob_phase;
    bool  charging;
    float charge;       /* 0..1 */
    float dash_timer;   /* >0 = active comet dash (shatters puffs!) */
    float dash_cd;
    float invuln;
    float hit_flash;
    float aim_yaw;
    bool  use_mouse_aim;
    double last_mx, last_my;
    float trail_accum;

    /* Camera */
    V3    cam_pos;
    V3    cam_look;
    V3    cam_fwd;
    float cam_fov;
    float view_proj[16];
    float cam_kick;

    /* Atmosphere */
    V3    sun_dir;
    float dusk;
    float sky_zenith[3];
    float sky_horizon[3];

    /* World entities */
    V3       pad_pos[NUM_PADS];
    Bell     bells[MAX_BELLS];
    Puff     puffs[MAX_PUFFS];
    RingFx   rings[MAX_RINGS];
    Particle parts[MAX_PARTICLES];
    Petal    petals[MAX_PETALS];
    Popup    popups[MAX_POPUPS];
    Cloud    clouds[NUM_CLOUDS];

    uint32_t rng;
} GameState;

static GameState g;

static float randf(void) {
    uint32_t x = g.rng;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    g.rng = x;
    return (float)(x & 0xFFFFFFu) / (float)0x1000000u;
}
static float rand_range(float a, float b) { return a + (b - a) * randf(); }

/* ------------------------------------------------------------------------- */
/* GPU Mesh Buffer Packing                                                   */
/* ------------------------------------------------------------------------- */

static uint32_t g_op_off[MESH_COUNT], g_op_cnt[MESH_COUNT];
static uint32_t g_sh_off[MESH_COUNT], g_sh_cnt[MESH_COUNT];

/* ------------------------------------------------------------------------- */
/* VFX Helpers                                                               */
/* ------------------------------------------------------------------------- */

static void spawn_ring(V3 pos, float r0, float r1, float life, float width,
                       float cr, float cg, float cb, float alpha, float fill) {
    for (int i = 0; i < MAX_RINGS; ++i) {
        if (!g.rings[i].active) {
            g.rings[i] = (RingFx){
                .active = true, .pos = pos, .age = 0.0f, .life = life,
                .r_start = r0, .r_end = r1, .width = width,
                .col = {cr, cg, cb}, .alpha = alpha, .fill = fill,
            };
            return;
        }
    }
}

static void spawn_burst(V3 pos, float cr, float cg, float cb, int count,
                        float speed, float size, float glow, bool grav) {
    int spawned = 0;
    for (int i = 0; i < MAX_PARTICLES && spawned < count; ++i) {
        if (g.parts[i].active) continue;
        float th = rand_range(0.0f, TAU_F);
        float sp = speed * rand_range(0.45f, 1.25f);
        float vy = speed * rand_range(0.35f, 1.05f);
        g.parts[i] = (Particle){
            .active = true, .pos = pos,
            .vel = v3(cosf(th) * sp, vy, sinf(th) * sp),
            .age = 0.0f, .life = rand_range(0.38f, 0.85f),
            .size = size * rand_range(0.7f, 1.35f),
            .col = {cr, cg, cb}, .glow = glow, .gravity = grav,
        };
        spawned++;
    }
}

static void spawn_popup(V3 pos, const char *txt, float cr, float cg, float cb) {
    for (int i = 0; i < MAX_POPUPS; ++i) {
        if (!g.popups[i].active) {
            Popup *p = &g.popups[i];
            p->active = true;
            p->pos = pos;
            p->age = 0.0f;
            p->life = 1.05f;
            p->col[0] = cr; p->col[1] = cg; p->col[2] = cb;
            strncpy(p->text, txt, sizeof(p->text) - 1);
            p->text[sizeof(p->text) - 1] = '\0';
            return;
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Surface Height & Wave Generation                                          */
/* ------------------------------------------------------------------------- */

static bool ground_height_at(float x, float z, float *out_y) {
    if (x*x + z*z <= MAIN_DECK_R * MAIN_DECK_R) {
        *out_y = 0.0f;
        return true;
    }
    for (int i = 0; i < NUM_PADS; ++i) {
        float dx = x - g.pad_pos[i].x;
        float dz = z - g.pad_pos[i].z;
        if (dx*dx + dz*dz <= PAD_R * PAD_R) {
            *out_y = g.pad_pos[i].y;
            return true;
        }
    }
    return false;
}

static void add_bell(float x, float z, float y, bool jade) {
    for (int i = 0; i < MAX_BELLS; ++i) {
        if (g.bells[i].active) continue;
        g.bells[i] = (Bell){
            .active = true, .rung = false, .jade = jade, .chain_order = 0,
            .base_pos = v3(x, y, z), .pos = v3(x, y, z),
            .radius = jade ? 1.15f : 1.02f,
            .phase = rand_range(0.0f, TAU_F),
            .spawn_t = 0.0f,
            .swing_amp = 0.08f, .swing_phase = rand_range(0.0f, TAU_F),
            .glow = 0.25f, .flash = 0.0f,
        };
        g.bells_total_wave++;
        return;
    }
}

static void add_puff(float x, float z, float y) {
    for (int i = 0; i < MAX_PUFFS; ++i) {
        if (g.puffs[i].active) continue;
        g.puffs[i] = (Puff){
            .active = true, .pos = v3(x, y, z), .vel = v3(0, 0, 0),
            .yaw = rand_range(0.0f, TAU_F), .phase = rand_range(0.0f, TAU_F),
            .spawn_t = 0.0f, .radius = 0.78f, .target_bell = -1, .squash = 1.0f,
        };
        return;
    }
}

static void spawn_wave(int wave) {
    memset(g.bells, 0, sizeof(g.bells));
    memset(g.puffs, 0, sizeof(g.puffs));
    g.bells_rung_wave = 0;
    g.bells_total_wave = 0;
    g.last_rung_idx = -1;
    g.first_rung_idx = -1;
    g.wave_clearing = false;
    g.wave_clear_delay = 0.0f;

    int pattern = (wave - 1) % 5;
    if (pattern == 0) {
        /* Sun Ring: inviting 5-bell courtyard circle */
        int n = 5;
        float r = 5.4f;
        for (int i = 0; i < n; ++i) {
            float a = -PI_F * 0.5f + (float)i * TAU_F / (float)n;
            add_bell(cosf(a) * r, sinf(a) * r, 0.9f, (i == 0 && wave >= 2));
        }
    } else if (pattern == 1) {
        /* Twin Arc + Center Jade Crown */
        add_bell(0.0f, 0.0f, 1.35f, true);
        for (int i = 0; i < 5; ++i) {
            float a = -0.35f + (float)i * TAU_F / 5.0f;
            add_bell(cosf(a) * 6.8f, sinf(a) * 6.2f, 0.95f, false);
        }
    } else if (pattern == 2) {
        /* Outer Satellite Hop! 4 corner jade bells + 2 inner gold bells */
        add_bell(-3.4f, 0.0f, 1.0f, false);
        add_bell( 3.4f, 0.0f, 1.0f, false);
        for (int i = 0; i < NUM_PADS; ++i) {
            add_bell(g.pad_pos[i].x, g.pad_pos[i].z, g.pad_pos[i].y + 1.15f, true);
        }
    } else if (pattern == 3) {
        /* Golden Spiral */
        int n = 7;
        for (int i = 0; i < n; ++i) {
            float t = (float)i / (float)(n - 1);
            float r = lerpf(2.2f, 8.2f, t);
            float a = t * TAU_F * 1.15f + wave * 0.5f;
            add_bell(cosf(a) * r, sinf(a) * r, 0.85f + 0.5f * (1.0f - t), (i == 0 || i == n - 1));
        }
    } else {
        /* Grand Star + Satellite Pairs */
        int n = 6;
        for (int i = 0; i < n; ++i) {
            float a = (float)i * TAU_F / (float)n + 0.25f;
            float r = (i % 2 == 0) ? 7.6f : 3.8f;
            add_bell(cosf(a) * r, sinf(a) * r, (i % 2 == 0) ? 1.1f : 0.95f, (i % 3 == 0));
        }
        add_bell(g.pad_pos[0].x, g.pad_pos[0].z, g.pad_pos[0].y + 1.1f, true);
        add_bell(g.pad_pos[3].x, g.pad_pos[3].z, g.pad_pos[3].y + 1.1f, true);
    }

    /* Spawn grumpy Storm-Puffs (gentle count early, lively later) */
    int num_puffs = (wave == 1) ? 1 : (wave < 5 ? wave : 5 + (wave - 5) / 2);
    if (num_puffs > MAX_PUFFS - 2) num_puffs = MAX_PUFFS - 2;
    for (int i = 0; i < num_puffs; ++i) {
        float a = rand_range(0.0f, TAU_F);
        float r = rand_range(4.2f, 8.6f);
        float px = cosf(a) * r, pz = sinf(a) * r;
        if (v3_len(v3(px - g.pos.x, 0, pz - g.pos.z)) < 3.4f) {
            px = -px; pz = -pz;
        }
        add_puff(px, pz, 0.85f);
    }
}

static void init_scenery(void) {
    g.pad_pos[0] = v3(-PAD_DIST, 0.22f, -PAD_DIST);
    g.pad_pos[1] = v3( PAD_DIST, 0.22f, -PAD_DIST);
    g.pad_pos[2] = v3(-PAD_DIST, 0.12f,  PAD_DIST);
    g.pad_pos[3] = v3( PAD_DIST, 0.12f,  PAD_DIST);

    for (int i = 0; i < NUM_CLOUDS; ++i) {
        g.clouds[i] = (Cloud){
            .angle = (float)i * TAU_F / (float)NUM_CLOUDS + rand_range(-0.18f, 0.18f),
            .dist  = rand_range(18.0f, 44.0f),
            .y     = rand_range(-10.5f, -3.5f),
            .scale = rand_range(1.15f, 2.35f),
            .speed = rand_range(0.015f, 0.042f) * (i % 2 == 0 ? 1.0f : 0.7f),
            .yaw   = rand_range(0.0f, TAU_F),
        };
    }

    for (int i = 0; i < MAX_PETALS; ++i) {
        bool gold = (i % 3 == 0);
        g.petals[i] = (Petal){
            .pos = v3(rand_range(-14.0f, 14.0f), rand_range(0.5f, 9.5f), rand_range(-14.0f, 14.0f)),
            .phase = rand_range(0.0f, TAU_F),
            .speed = rand_range(0.75f, 1.45f),
            .spin = rand_range(1.5f, 4.0f),
            .col = { gold ? 1.0f : 1.0f, gold ? 0.84f : 0.72f, gold ? 0.42f : 0.80f },
            .size = rand_range(0.10f, 0.17f),
        };
    }
}

static void start_run(void) {
    g.mode = MODE_PLAYING;
    g.score = 0;
    g.wave = 1;
    g.lives = 3;
    g.combo = 0;
    g.max_combo = 0;
    g.combo_timer = 0.0f;
    g.max_sun_time = 38.0f;
    g.sun_time = 38.0f;
    g.last_tick_sec = 8;
    g.bells_total_run = 0;
    g.puffs_popped_run = 0;
    g.hitstop = 0.0f;
    g.slowmo_timer = 0.0f;
    g.harmony_flash = 0.0f;
    g.shake = 0.0f;

    g.pos = v3(0.0f, 0.0f, 3.2f);
    g.vel = v3(0.0f, 0.0f, 0.0f);
    g.yaw = PI_F;
    g.aim_yaw = PI_F;
    g.pitch = 0.0f;
    g.roll = 0.0f;
    g.grounded = true;
    g.coyote = 0.14f;
    g.squash = 1.0f;
    g.charging = false;
    g.charge = 0.0f;
    g.dash_timer = 0.0f;
    g.dash_cd = 0.0f;
    g.invuln = 0.6f;
    g.hit_flash = 0.0f;

    memset(g.rings, 0, sizeof(g.rings));
    memset(g.parts, 0, sizeof(g.parts));
    memset(g.popups, 0, sizeof(g.popups));

    spawn_wave(1);
    spawn_ring(v3(0, 0.08f, 3.2f), 0.3f, 4.2f, 0.65f, 0.22f, 1.0f, 0.86f, 0.36f, 0.85f, 0.4f);
    sb_audio_play(SB_SFX_UI, 0);
}

static void init_world(void) {
    memset(&g, 0, sizeof(g));
    g.rng = 0x9E3779B9u;
    g.mode = MODE_TITLE;
    g.sun_dir = v3_norm(v3(0.52f, 0.68f, 0.52f));
    g.cam_pos = v3(0.0f, 13.5f, 20.5f);
    g.cam_look = v3(0.0f, 1.2f, 0.0f);
    g.cam_fov = 45.0f;
    g.pos = v3(0.0f, 0.0f, 3.0f);
    g.yaw = PI_F;
    g.squash = 1.0f;
    init_scenery();
    spawn_wave(1);
    for (int i = 0; i < MAX_BELLS; ++i) g.bells[i].spawn_t = 1.0f;
    for (int i = 0; i < MAX_PUFFS; ++i) g.puffs[i].spawn_t = 1.0f;
}

/* ------------------------------------------------------------------------- */
/* Gameplay Mechanics                                                        */
/* ------------------------------------------------------------------------- */

static int find_nearest_unrung_bell(V3 from, int exclude_idx, float *out_dist) {
    int best = -1;
    float best_d = 1e9f;
    for (int i = 0; i < MAX_BELLS; ++i) {
        if (!g.bells[i].active || g.bells[i].rung || i == exclude_idx) continue;
        float d = v3_len(v3(g.bells[i].pos.x - from.x, 0.0f, g.bells[i].pos.z - from.z));
        if (d < best_d) { best_d = d; best = i; }
    }
    if (out_dist) *out_dist = best_d;
    return best;
}

static void trigger_harmony_clear(bool loop_closure) {
    g.wave_clearing = true;
    g.wave_clear_delay = 0.85f;
    g.slowmo_timer = 0.42f;
    g.harmony_flash = 1.0f;
    g.shake = 0.55f;
    g.cam_kick = 0.85f;

    int bonus = g.wave * 250 + g.combo * 90 + (loop_closure ? 400 : 0);
    g.score += bonus;
    if (g.score > g.best_score) g.best_score = g.score;

    float time_gain = loop_closure ? 5.5f : 4.5f;
    g.sun_time = clampf(g.sun_time + time_gain, 0.0f, g.max_sun_time);

    /* Auto-ring any remaining bells for dramatic closure */
    for (int i = 0; i < MAX_BELLS; ++i) {
        if (!g.bells[i].active) continue;
        g.bells[i].rung = true;
        g.bells[i].glow = 1.8f;
        g.bells[i].flash = 1.0f;
        g.bells[i].swing_amp = 0.65f;
        spawn_burst(v3_add(g.bells[i].pos, v3(0, 0.7f, 0)), 1.0f, 0.88f, 0.35f, 12, 7.0f, 0.20f, 1.5f, true);
    }

    /* Grand golden wave pops every Storm-Puff into confetti! */
    spawn_ring(v3(g.pos.x, 0.22f, g.pos.z), 0.5f, 22.0f, 0.95f, 0.16f, 1.0f, 0.88f, 0.34f, 0.95f, 0.75f);
    spawn_ring(v3(0.0f, 0.30f, 0.0f), 0.5f, 20.0f, 1.10f, 0.12f, 0.52f, 1.0f, 0.90f, 0.78f, 0.3f);
    for (int i = 0; i < MAX_PUFFS; ++i) {
        if (!g.puffs[i].active) continue;
        spawn_burst(v3_add(g.puffs[i].pos, v3(0, 0.5f, 0)), 0.72f, 0.86f, 1.0f, 14, 7.5f, 0.18f, 1.2f, true);
        g.score += 120;
        if (g.score > g.best_score) g.best_score = g.score;
        g.puffs_popped_run++;
        g.puffs[i].active = false;
    }

    char msg[24];
    snprintf(msg, sizeof(msg), loop_closure ? "RESONANCE! +%d" : "HARMONY! +%d", bonus);
    spawn_popup(v3(g.pos.x, g.pos.y + 2.5f, g.pos.z), msg, 1.0f, 0.92f, 0.42f);
    sb_audio_play(SB_SFX_HARMONY, g.combo);
}

static void ring_bell(int idx, V3 move_in) {
    Bell *b = &g.bells[idx];
    b->rung = true;
    b->glow = 1.6f;
    b->flash = 1.0f;
    b->swing_amp = 0.72f;
    b->swing_phase = 0.0f;
    b->chain_order = ++g.bells_rung_wave;
    if (g.first_rung_idx < 0) g.first_rung_idx = idx;
    g.last_rung_idx = idx;

    g.combo++;
    if (g.combo > g.max_combo) g.max_combo = g.combo;
    g.combo_timer = 3.4f;
    g.bells_total_run++;

    int mult = g.combo < 10 ? g.combo : 10;
    int base_pts = b->jade ? 200 : 100;
    int pts = base_pts * mult;
    g.score += pts;
    if (g.score > g.best_score) g.best_score = g.score;
    if (g.combo % 5 == 0) {
        g.sun_time = clampf(g.sun_time + 1.5f, 0.0f, g.max_sun_time);
    }

    /* Hitstop + juice! */
    g.hitstop = 0.036f;
    g.shake = clampf(0.18f + 0.03f * (float)mult, 0.18f, 0.38f);
    g.cam_kick = 0.42f;
    g.squash = 1.48f;
    g.dash_timer = 0.42f;
    g.dash_cd = 0.0f;

    float wave_r = (b->jade ? 6.8f : 5.2f) + (float)mult * 0.42f;
    if (b->jade) {
        spawn_ring(v3(b->pos.x, b->pos.y + 0.05f, b->pos.z), 0.5f, wave_r, 0.58f, 0.22f, 0.35f, 1.0f, 0.90f, 0.92f, 0.55f);
        spawn_burst(v3_add(b->pos, v3(0, 0.8f, 0)), 0.45f, 1.0f, 0.90f, 18, 8.2f, 0.18f, 1.6f, true);
        sb_audio_play(SB_SFX_BELL_JADE, g.combo - 1);
    } else {
        spawn_ring(v3(b->pos.x, b->pos.y + 0.05f, b->pos.z), 0.5f, wave_r, 0.54f, 0.22f, 1.0f, 0.84f, 0.28f, 0.92f, 0.55f);
        spawn_burst(v3_add(b->pos, v3(0, 0.8f, 0)), 1.0f, 0.86f, 0.32f, 16, 7.6f, 0.17f, 1.5f, true);
        sb_audio_play(SB_SFX_BELL_GOLD, g.combo - 1);
    }

    char txt[24];
    snprintf(txt, sizeof(txt), "+%d", pts);
    spawn_popup(v3(b->pos.x, b->pos.y + 2.15f, b->pos.z), txt,
                b->jade ? 0.50f : 1.0f, b->jade ? 1.0f : 0.90f, b->jade ? 0.92f : 0.38f);

    /* Soundwave pops or knocks back nearby Storm-Puffs! */
    for (int i = 0; i < MAX_PUFFS; ++i) {
        if (!g.puffs[i].active) continue;
        float d = v3_len(v3(g.puffs[i].pos.x - b->pos.x, 0, g.puffs[i].pos.z - b->pos.z));
        if (d < wave_r * 0.72f) {
            spawn_burst(v3_add(g.puffs[i].pos, v3(0, 0.5f, 0)), 0.72f, 0.82f, 1.0f, 14, 7.0f, 0.16f, 1.2f, true);
            g.score += 150;
            if (g.score > g.best_score) g.best_score = g.score;
            g.puffs_popped_run++;
            g.sun_time = clampf(g.sun_time + 0.45f, 0.0f, g.max_sun_time);
            spawn_popup(v3(g.puffs[i].pos.x, g.puffs[i].pos.y + 1.4f, g.puffs[i].pos.z), "+150", 0.75f, 0.88f, 1.0f);
            sb_audio_play(SB_SFX_PUFF_POP, g.combo);
            g.puffs[i].active = false;
        }
    }

    /* Check wave clear! */
    if (g.bells_rung_wave >= g.bells_total_wave) {
        trigger_harmony_clear(false);
        return;
    }

    /* Smart Magnetic Ricochet toward the nearest un-rung bell! */
    float nd = 0.0f;
    int next_idx = find_nearest_unrung_bell(b->pos, idx, &nd);
    V3 dir = v3_norm(v3(move_in.x, 0.0f, move_in.z));
    if (next_idx >= 0) {
        V3 to_next = v3_norm(v3(g.bells[next_idx].pos.x - b->pos.x, 0.0f, g.bells[next_idx].pos.z - b->pos.z));
        float sp_in = clampf(nd * 1.18f, 10.5f, 18.5f);
        dir = v3_norm(v3_add(v3_scale(to_next, 0.78f), v3_scale(dir, 0.22f)));
        g.vel.x = dir.x * sp_in;
        g.vel.z = dir.z * sp_in;
        g.vel.y = clampf(6.8f + nd * 0.14f, 6.8f, 9.8f);
    } else {
        g.vel.x = dir.x * 13.0f;
        g.vel.z = dir.z * 13.0f;
        g.vel.y = 7.4f;
    }
    g.yaw = atan2f(dir.x, dir.z);
    g.grounded = false;
}

static void launch_dash(float charge_val, V3 move_dir) {
    float c = clampf(charge_val, 0.25f, 1.0f);
    V3 dir;
    if (v3_len_sq(move_dir) > 0.04f) {
        dir = v3_norm(move_dir);
    } else if (g.use_mouse_aim) {
        dir = v3(sinf(g.aim_yaw), 0.0f, cosf(g.aim_yaw));
    } else {
        dir = v3(sinf(g.yaw), 0.0f, cosf(g.yaw));
    }
    /* Gentle snap-assist if aiming roughly toward a nearby un-rung bell */
    int best_b = -1;
    float best_score = 0.72f;
    for (int i = 0; i < MAX_BELLS; ++i) {
        if (!g.bells[i].active || g.bells[i].rung) continue;
        V3 to_b = v3(g.bells[i].pos.x - g.pos.x, 0.0f, g.bells[i].pos.z - g.pos.z);
        float d = v3_len(to_b);
        if (d < 0.8f || d > 16.0f) continue;
        float dot = v3_dot(v3_scale(to_b, 1.0f / d), dir);
        if (dot > best_score) { best_score = dot; best_b = i; }
    }
    if (best_b >= 0) {
        V3 to_b = v3_norm(v3(g.bells[best_b].pos.x - g.pos.x, 0.0f, g.bells[best_b].pos.z - g.pos.z));
        dir = v3_norm(v3_add(v3_scale(dir, 0.45f), v3_scale(to_b, 0.55f)));
    }

    float spd = lerpf(14.5f, 25.5f, c);
    g.vel.x = dir.x * spd;
    g.vel.z = dir.z * spd;
    g.vel.y = lerpf(5.4f, 8.2f, c);
    g.yaw = atan2f(dir.x, dir.z);
    g.grounded = false;
    g.coyote = 0.0f;
    g.dash_timer = lerpf(0.32f, 0.48f, c);
    g.dash_cd = 0.14f;
    g.squash = lerpf(1.28f, 1.54f, c);
    g.cam_kick = 0.18f + 0.16f * c;
    g.charging = false;
    g.charge = 0.0f;

    spawn_ring(v3(g.pos.x, g.pos.y + 0.12f, g.pos.z), 0.35f, 2.8f + c * 1.4f, 0.38f, 0.28f, 1.0f, 0.90f, 0.46f, 0.88f, 0.35f);
    spawn_burst(v3(g.pos.x, g.pos.y + 0.5f, g.pos.z), 1.0f, 0.90f, 0.55f, 8 + (int)(c * 8.0f), 4.8f, 0.13f, 1.3f, false);
    sb_audio_play(SB_SFX_DASH, g.combo);
}

static void hurt_player(V3 knock_dir) {
    if (g.invuln > 0.0f || g.mode != MODE_PLAYING) return;
    g.lives--;
    g.combo = 0;
    g.combo_timer = 0.0f;
    g.invuln = 1.35f;
    g.hit_flash = 1.0f;
    g.shake = 0.48f;
    g.hitstop = 0.045f;
    V3 d = v3_len_sq(knock_dir) > 0.01f ? v3_norm(knock_dir) : v3(0, 0, 1);
    g.vel = v3(d.x * 9.5f, 6.2f, d.z * 9.5f);
    g.grounded = false;
    spawn_ring(v3(g.pos.x, g.pos.y + 0.2f, g.pos.z), 0.4f, 3.6f, 0.45f, 0.24f, 1.0f, 0.36f, 0.30f, 0.9f, 0.25f);
    spawn_burst(v3_add(g.pos, v3(0, 0.6f, 0)), 1.0f, 0.40f, 0.34f, 14, 6.5f, 0.15f, 1.1f, true);
    sb_audio_play(SB_SFX_HURT, 0);
    if (g.lives <= 0) {
        g.mode = MODE_GAMEOVER;
        sb_audio_play(SB_SFX_GAMEOVER, 0);
    }
}

/* ------------------------------------------------------------------------- */
/* Simulation Tick                                                           */
/* ------------------------------------------------------------------------- */

static void update_atmosphere(void) {
    float t_ratio = (g.mode == MODE_PLAYING) ? clampf(g.sun_time / g.max_sun_time, 0.0f, 1.0f) : 0.78f;
    float tgt_dusk = clampf((0.62f - t_ratio) / 0.56f, 0.0f, 1.0f);
    g.dusk = lerpf(g.dusk, tgt_dusk, 0.04f);

    float elev = lerpf(0.76f, 0.26f, g.dusk);
    float az = lerpf(0.82f, 1.38f, g.dusk);
    g.sun_dir = v3_norm(v3(cosf(az) * cosf(elev), sinf(elev), sinf(az) * cosf(elev)));

    /* Bright turquoise/cream sky -> warm amber/lavender sunset (linear values!) */
    g.sky_zenith[0]  = lerpf(0.08f, 0.20f, g.dusk);
    g.sky_zenith[1]  = lerpf(0.30f, 0.12f, g.dusk);
    g.sky_zenith[2]  = lerpf(0.68f, 0.34f, g.dusk);
    g.sky_horizon[0] = lerpf(0.68f, 0.78f, g.dusk);
    g.sky_horizon[1] = lerpf(0.56f, 0.28f, g.dusk);
    g.sky_horizon[2] = lerpf(0.42f, 0.18f, g.dusk);
}

static void update_game(Platform *platform, float raw_dt) {
    g.time += raw_dt;
    g.harmony_flash = fmaxf(0.0f, g.harmony_flash - raw_dt * 1.8f);
    g.shake = fmaxf(0.0f, g.shake - raw_dt * 2.2f);
    g.cam_kick = fmaxf(0.0f, g.cam_kick - raw_dt * 3.0f);
    g.hit_flash = fmaxf(0.0f, g.hit_flash - raw_dt * 3.8f);

    if (mu_input_key_pressed(&platform->input, MU_KEY_M)) {
        sb_audio_toggle_mute();
    }

    /* Clouds & drifting sakura/ginkgo petals always animate! */
    for (int i = 0; i < NUM_CLOUDS; ++i) {
        g.clouds[i].angle += g.clouds[i].speed * raw_dt;
    }
    for (int i = 0; i < MAX_PETALS; ++i) {
        Petal *pt = &g.petals[i];
        pt->pos.x += sinf(g.time * 0.7f + pt->phase) * 0.85f * raw_dt + 0.55f * raw_dt;
        pt->pos.y -= pt->speed * 0.52f * raw_dt;
        pt->pos.z += cosf(g.time * 0.55f + pt->phase) * 0.65f * raw_dt;
        if (pt->pos.y < -1.0f || pt->pos.x > 16.0f) {
            pt->pos = v3(rand_range(-15.0f, 12.0f), rand_range(7.0f, 12.0f), rand_range(-14.0f, 14.0f));
        }
    }

    /* Title & GameOver screens */
    if (g.mode != MODE_PLAYING) {
        sb_audio_set_charge(0.0f);
        if (mu_input_key_pressed(&platform->input, MU_KEY_SPACE) ||
            mu_input_key_pressed(&platform->input, MU_KEY_ENTER) ||
            mu_input_key_pressed(&platform->input, MU_KEY_R) ||
            mu_input_mouse_pressed(&platform->input, MU_MOUSE_LEFT)) {
            start_run();
        }
        /* Gentle living diorama bob */
        for (int i = 0; i < MAX_BELLS; ++i) {
            Bell *b = &g.bells[i];
            if (!b->active) continue;
            b->pos.y = b->base_pos.y + sinf(g.time * 1.9f + b->phase) * 0.14f;
            b->swing_phase += raw_dt * 2.2f;
            b->swing_angle = sinf(b->swing_phase) * 0.08f;
        }
        for (int i = 0; i < MAX_PUFFS; ++i) {
            if (!g.puffs[i].active) continue;
            g.puffs[i].pos.y = 0.85f + sinf(g.time * 2.4f + g.puffs[i].phase) * 0.16f;
        }
        g.pos.y = 0.0f + fabsf(sinf(g.time * 2.5f)) * 0.18f;
        g.bob_phase += raw_dt * 2.5f;
        update_atmosphere();

        /* Sweeping golden-hour orbit camera */
        float ca = g.time * 0.18f + 0.3f;
        float dist = (g.mode == MODE_TITLE) ? 19.5f : 22.0f;
        V3 tgt_cam = v3(sinf(ca) * dist, 10.5f + sinf(g.time * 0.35f) * 1.2f, cosf(ca) * dist);
        g.cam_pos.x = smooth_damp(g.cam_pos.x, tgt_cam.x, 3.0f, raw_dt);
        g.cam_pos.y = smooth_damp(g.cam_pos.y, tgt_cam.y, 3.0f, raw_dt);
        g.cam_pos.z = smooth_damp(g.cam_pos.z, tgt_cam.z, 3.0f, raw_dt);
        g.cam_look = v3(0.0f, 1.4f, 0.0f);
        g.cam_fwd = v3_norm(v3_sub(g.cam_look, g.cam_pos));
        return;
    }

    if (mu_input_key_pressed(&platform->input, MU_KEY_R)) {
        start_run();
        return;
    }

    /* Hitstop freeze for tactile bell impact! */
    if (g.hitstop > 0.0f) {
        g.hitstop -= raw_dt;
        return;
    }

    float dt = raw_dt;
    if (g.slowmo_timer > 0.0f) {
        g.slowmo_timer -= raw_dt;
        dt = raw_dt * 0.36f;
    }

    /* Sun-Dial countdown */
    if (!g.wave_clearing) {
        g.sun_time -= dt;
        if (g.sun_time < 8.0f && g.sun_time > 0.0f) {
            int sec = (int)ceilf(g.sun_time);
            if (sec < g.last_tick_sec) {
                g.last_tick_sec = sec;
                sb_audio_play(SB_SFX_TICK, 0);
            }
        } else {
            g.last_tick_sec = 8;
        }
        if (g.sun_time <= 0.0f) {
            g.sun_time = 0.0f;
            g.mode = MODE_GAMEOVER;
            sb_audio_set_charge(0.0f);
            sb_audio_play(SB_SFX_GAMEOVER, 0);
            return;
        }
    } else {
        g.wave_clear_delay -= raw_dt;
        if (g.wave_clear_delay <= 0.0f) {
            g.wave++;
            spawn_wave(g.wave);
            char wb[24];
            snprintf(wb, sizeof(wb), "WAVE %d", g.wave);
            spawn_popup(v3(g.pos.x, g.pos.y + 2.4f, g.pos.z), wb, 1.0f, 0.94f, 0.56f);
        }
    }

    /* Combo decay */
    if (g.combo_timer > 0.0f) {
        g.combo_timer -= dt;
        if (g.combo_timer <= 0.0f) g.combo = 0;
    }
    if (g.invuln > 0.0f) g.invuln -= raw_dt;
    if (g.dash_timer > 0.0f) g.dash_timer -= dt;
    if (g.dash_cd > 0.0f) g.dash_cd -= raw_dt;

    /* Input vector (relative to isometric camera facing -Z) */
    float ix = 0.0f, iz = 0.0f;
    if (mu_input_key_down(&platform->input, MU_KEY_W) || mu_input_key_down(&platform->input, MU_KEY_UP))    iz -= 1.0f;
    if (mu_input_key_down(&platform->input, MU_KEY_S) || mu_input_key_down(&platform->input, MU_KEY_DOWN))  iz += 1.0f;
    if (mu_input_key_down(&platform->input, MU_KEY_A) || mu_input_key_down(&platform->input, MU_KEY_LEFT))  ix -= 1.0f;
    if (mu_input_key_down(&platform->input, MU_KEY_D) || mu_input_key_down(&platform->input, MU_KEY_RIGHT)) ix += 1.0f;
    V3 move_in = v3(ix, 0.0f, iz);
    if (v3_len_sq(move_in) > 1.0f) move_in = v3_norm(move_in);

    /* Optional mouse aim */
    double mx = platform->input.mouse_x, my = platform->input.mouse_y;
    if (fabs(mx - g.last_mx) > 2.0 || fabs(my - g.last_my) > 2.0) {
        g.last_mx = mx; g.last_my = my;
        g.use_mouse_aim = true;
    }
    if (v3_len_sq(move_in) > 0.04f) g.use_mouse_aim = false;
    if (g.use_mouse_aim && platform->width > 0 && platform->height > 0) {
        float dx = (float)(mx / (double)platform->width) - 0.5f;
        float dy = (float)(my / (double)platform->height) - 0.5f;
        if (dx*dx + dy*dy > 0.0004f) g.aim_yaw = atan2f(dx, dy);
    }

    /* Ground-Drop / Brake Ring (Shift / RMB) */
    if (mu_input_key_pressed(&platform->input, MU_KEY_LEFT_SHIFT) ||
        mu_input_mouse_pressed(&platform->input, MU_MOUSE_RIGHT)) {
        g.vel.x *= 0.25f;
        g.vel.z *= 0.25f;
        if (!g.grounded) g.vel.y = -22.0f;
        g.charging = false;
        g.charge = 0.0f;
        g.dash_cd = 0.0f;
        spawn_ring(v3(g.pos.x, g.pos.y + 0.14f, g.pos.z), 0.3f, 3.2f, 0.32f, 0.22f, 0.92f, 0.96f, 1.0f, 0.72f, 0.2f);
        sb_audio_play(SB_SFX_SLAM, 0);
    }

    /* Coil-and-Slingshot Dash (Space / LMB) */
    bool hold_dash = mu_input_key_down(&platform->input, MU_KEY_SPACE) ||
                     mu_input_mouse_down(&platform->input, MU_MOUSE_LEFT);
    bool press_dash = mu_input_key_pressed(&platform->input, MU_KEY_SPACE) ||
                      mu_input_mouse_pressed(&platform->input, MU_MOUSE_LEFT);

    if (press_dash && g.dash_cd <= 0.0f && (g.grounded || g.coyote > 0.0f || g.dash_timer > 0.0f)) {
        g.charging = true;
        g.charge = 0.12f;
    }
    if (g.charging) {
        if (hold_dash) {
            g.charge = clampf(g.charge + raw_dt * 1.95f, 0.0f, 1.0f);
            if (v3_len_sq(move_in) > 0.04f) {
                float tgt = atan2f(move_in.x, move_in.z);
                g.yaw += wrap_angle(tgt - g.yaw) * clampf(raw_dt * 16.0f, 0.0f, 1.0f);
                g.aim_yaw = g.yaw;
            } else if (g.use_mouse_aim) {
                g.yaw += wrap_angle(g.aim_yaw - g.yaw) * clampf(raw_dt * 16.0f, 0.0f, 1.0f);
            }
            sb_audio_set_charge(g.charge);
        } else {
            sb_audio_set_charge(0.0f);
            launch_dash(g.charge, move_in);
        }
    } else {
        sb_audio_set_charge(0.0f);
    }

    /* Sprite Movement Physics */
    float accel = g.grounded ? (g.charging ? 18.0f : 44.0f) : 16.5f;
    float max_sp = g.charging ? 4.4f : 9.4f;
    if (v3_len_sq(move_in) > 0.04f) {
        g.vel.x += move_in.x * accel * dt;
        g.vel.z += move_in.z * accel * dt;
        float hsp = sqrtf(g.vel.x * g.vel.x + g.vel.z * g.vel.z);
        if (g.dash_timer <= 0.0f && hsp > max_sp) {
            g.vel.x = g.vel.x / hsp * lerpf(hsp, max_sp, 1.0f - expf(-9.0f * dt));
            g.vel.z = g.vel.z / hsp * lerpf(hsp, max_sp, 1.0f - expf(-9.0f * dt));
        }
        if (!g.charging) {
            float tgt_yaw = atan2f(g.vel.x, g.vel.z);
            g.yaw += wrap_angle(tgt_yaw - g.yaw) * clampf(dt * 12.0f, 0.0f, 1.0f);
        }
    } else if (g.grounded) {
        float damp = g.charging ? 12.0f : 8.5f;
        g.vel.x *= expf(-damp * dt);
        g.vel.z *= expf(-damp * dt);
    } else {
        g.vel.x *= expf(-1.2f * dt);
        g.vel.z *= expf(-1.2f * dt);
    }

    /* Gravity & integration */
    if (!g.grounded) {
        g.vel.y -= 24.0f * dt;
        g.coyote = fmaxf(0.0f, g.coyote - dt);
    } else {
        g.coyote = 0.14f;
    }

    g.pos.x += g.vel.x * dt;
    g.pos.y += g.vel.y * dt;
    g.pos.z += g.vel.z * dt;

    float floor_y = 0.0f;
    bool on_deck = ground_height_at(g.pos.x, g.pos.z, &floor_y);
    if (on_deck && g.pos.y <= floor_y && g.vel.y <= 0.0f && g.pos.y >= floor_y - 1.35f) {
        if (!g.grounded && g.vel.y < -6.0f) {
            float imp = clampf(-g.vel.y / 22.0f, 0.15f, 1.0f);
            g.squash = 1.0f - 0.32f * imp;
            spawn_burst(v3(g.pos.x, floor_y + 0.08f, g.pos.z), 0.96f, 0.90f, 0.78f, 6, 3.0f, 0.10f, 0.4f, false);
            if (g.vel.y < -15.0f) {
                spawn_ring(v3(g.pos.x, floor_y + 0.08f, g.pos.z), 0.4f, 4.4f, 0.38f, 0.24f, 1.0f, 0.88f, 0.44f, 0.85f, 0.35f);
                g.shake = 0.22f;
                for (int i = 0; i < MAX_PUFFS; ++i) {
                    if (!g.puffs[i].active) continue;
                    V3 d = v3(g.puffs[i].pos.x - g.pos.x, 0, g.puffs[i].pos.z - g.pos.z);
                    float l = v3_len(d);
                    if (l < 4.0f && l > 0.01f) {
                        g.puffs[i].vel = v3_add(g.puffs[i].vel, v3_scale(d, 10.0f / l));
                    }
                }
            }
        }
        g.pos.y = floor_y;
        g.vel.y = 0.0f;
        g.grounded = true;
    } else if (!on_deck || g.pos.y > floor_y + 0.02f) {
        g.grounded = false;
    }

    /* Cloud rescue updraft if falling into the sky! */
    if (g.pos.y < -5.2f) {
        g.lives--;
        g.combo = 0;
        g.combo_timer = 0.0f;
        g.invuln = 1.6f;
        g.pos = v3(0.0f, 4.5f, 2.5f);
        g.vel = v3(0.0f, 4.5f, 0.0f);
        g.grounded = false;
        g.dash_timer = 0.0f;
        spawn_ring(v3(0.0f, 0.14f, 2.5f), 0.4f, 4.6f, 0.55f, 0.24f, 1.0f, 0.96f, 0.88f, 0.9f, 0.4f);
        sb_audio_play(SB_SFX_RESCUE, 0);
        if (g.lives <= 0) {
            g.mode = MODE_GAMEOVER;
            sb_audio_play(SB_SFX_GAMEOVER, 0);
            return;
        }
    }

    /* Squash & tilt expressiveness */
    float tgt_squash = g.charging ? (1.0f - 0.36f * g.charge) : 1.0f;
    g.squash = smooth_damp(g.squash, tgt_squash, 16.0f, raw_dt);
    float hspeed = sqrtf(g.vel.x * g.vel.x + g.vel.z * g.vel.z);
    g.bob_phase += raw_dt * (g.grounded ? (2.2f + hspeed * 1.4f) : 1.0f);
    g.pitch = smooth_damp(g.pitch, clampf(hspeed * 0.028f, 0.0f, 0.38f), 12.0f, raw_dt);

    /* Comet dash trail sparks */
    if (g.dash_timer > 0.0f || g.combo >= 5) {
        g.trail_accum += raw_dt * (g.dash_timer > 0.0f ? 42.0f : 14.0f);
        while (g.trail_accum >= 1.0f) {
            g.trail_accum -= 1.0f;
            float gold = (g.combo >= 5) ? 1.0f : 0.86f;
            spawn_burst(v3(g.pos.x, g.pos.y + 0.55f, g.pos.z), 1.0f, gold, 0.40f, 1, 1.2f, 0.14f, 1.6f, false);
        }
    }

    /* Bells update + generous collision! */
    float magnet_bonus = (g.combo >= 5) ? 0.42f : 0.0f;
    for (int i = 0; i < MAX_BELLS; ++i) {
        Bell *b = &g.bells[i];
        if (!b->active) continue;
        b->spawn_t = clampf(b->spawn_t + raw_dt * 3.0f, 0.0f, 1.0f);
        b->flash = fmaxf(0.0f, b->flash - raw_dt * 2.6f);
        b->glow = lerpf(b->glow, b->rung ? 0.95f : 0.25f, 1.0f - expf(-3.5f * raw_dt));
        b->swing_amp = lerpf(b->swing_amp, b->rung ? 0.14f : 0.06f, 1.0f - expf(-2.4f * raw_dt));
        b->swing_phase += raw_dt * (b->rung ? 7.2f : 2.1f);
        b->swing_angle = sinf(b->swing_phase) * b->swing_amp;
        b->pos.y = b->base_pos.y + (b->rung ? 0.35f : 0.0f) + sinf(g.time * 2.2f + b->phase) * 0.13f;

        if (!b->rung && !g.wave_clearing) {
            float dx = g.pos.x - b->pos.x;
            float dz = g.pos.z - b->pos.z;
            float dy = (g.pos.y + 0.65f) - (b->pos.y + 0.75f);
            float hit_r = b->radius + 0.58f + magnet_bonus;
            if (dx*dx + dz*dz < hit_r * hit_r && fabsf(dy) < 2.25f) {
                ring_bell(i, g.vel);
                break;
            }
        }
    }

    /* Storm-Puffs update + dash shatter / player bump */
    for (int i = 0; i < MAX_PUFFS; ++i) {
        Puff *pf = &g.puffs[i];
        if (!pf->active) continue;
        pf->spawn_t = clampf(pf->spawn_t + raw_dt * 2.8f, 0.0f, 1.0f);
        pf->phase += raw_dt * 3.0f;
        pf->squash = smooth_damp(pf->squash, 1.0f, 10.0f, raw_dt);

        V3 to_p = v3(g.pos.x - pf->pos.x, 0.0f, g.pos.z - pf->pos.z);
        float d = v3_len(to_p);
        float chase_sp = 1.65f + (float)g.wave * 0.16f;
        if (chase_sp > 3.6f) chase_sp = 3.6f;
        if (d > 0.05f) {
            V3 steer = v3_scale(to_p, chase_sp / d);
            pf->vel.x = lerpf(pf->vel.x, steer.x, 1.0f - expf(-2.4f * dt));
            pf->vel.z = lerpf(pf->vel.z, steer.z, 1.0f - expf(-2.4f * dt));
            pf->yaw = atan2f(pf->vel.x, pf->vel.z);
        }
        pf->pos.x += pf->vel.x * dt;
        pf->pos.z += pf->vel.z * dt;
        /* Keep puffs softly on main island */
        float pr = sqrtf(pf->pos.x * pf->pos.x + pf->pos.z * pf->pos.z);
        if (pr > MAIN_DECK_R - 0.9f) {
            pf->pos.x *= (MAIN_DECK_R - 0.9f) / pr;
            pf->pos.z *= (MAIN_DECK_R - 0.9f) / pr;
            pf->vel.x *= -0.6f;
            pf->vel.z *= -0.6f;
        }
        pf->pos.y = 0.72f + sinf(pf->phase) * 0.18f;

        if (d < pf->radius + 0.56f && fabsf((g.pos.y + 0.55f) - pf->pos.y) < 1.35f) {
            if (g.dash_timer > 0.0f || g.combo >= 5) {
                /* SHATTER THE STORM-PUFF! */
                spawn_burst(v3_add(pf->pos, v3(0, 0.45f, 0)), 0.72f, 0.85f, 1.0f, 16, 7.6f, 0.17f, 1.4f, true);
                spawn_ring(v3(pf->pos.x, pf->pos.y, pf->pos.z), 0.3f, 3.2f, 0.38f, 0.25f, 0.70f, 0.86f, 1.0f, 0.9f, 0.35f);
                g.score += 150;
                if (g.score > g.best_score) g.best_score = g.score;
                g.puffs_popped_run++;
                g.sun_time = clampf(g.sun_time + 0.45f, 0.0f, g.max_sun_time);
                g.vel.y = fmaxf(g.vel.y, 5.2f);
                g.hitstop = 0.025f;
                g.shake = 0.18f;
                spawn_popup(v3(pf->pos.x, pf->pos.y + 1.5f, pf->pos.z), "+150", 0.75f, 0.90f, 1.0f);
                sb_audio_play(SB_SFX_PUFF_POP, g.combo);
                pf->active = false;
            } else {
                hurt_player(to_p);
                pf->vel = v3_scale(to_p, -6.5f / fmaxf(d, 0.1f));
                pf->squash = 0.72f;
            }
        }
    }

    /* VFX lifetimes */
    for (int i = 0; i < MAX_RINGS; ++i) {
        if (!g.rings[i].active) continue;
        g.rings[i].age += raw_dt;
        if (g.rings[i].age >= g.rings[i].life) g.rings[i].active = false;
    }
    for (int i = 0; i < MAX_PARTICLES; ++i) {
        Particle *pt = &g.parts[i];
        if (!pt->active) continue;
        pt->age += raw_dt;
        if (pt->age >= pt->life) { pt->active = false; continue; }
        if (pt->gravity) pt->vel.y -= 14.0f * raw_dt;
        pt->pos = v3_add(pt->pos, v3_scale(pt->vel, raw_dt));
    }
    for (int i = 0; i < MAX_POPUPS; ++i) {
        if (!g.popups[i].active) continue;
        g.popups[i].age += raw_dt;
        g.popups[i].pos.y += 1.45f * raw_dt;
        if (g.popups[i].age >= g.popups[i].life) g.popups[i].active = false;
    }

    update_atmosphere();

    /* Dynamic sunlit isometric-follow camera with gentle punch & shake */
    V3 tgt_look = v3(g.pos.x * 0.42f, g.pos.y * 0.25f + 0.9f, g.pos.z * 0.42f);
    float zoom = 20.6f + clampf(v3_len(v3(g.pos.x, 0, g.pos.z)) * 0.22f, 0.0f, 3.2f) - g.cam_kick * 1.4f;
    V3 tgt_cam = v3(tgt_look.x * 0.95f, 13.8f + zoom * 0.12f, tgt_look.z + zoom);
    g.cam_pos.x = smooth_damp(g.cam_pos.x, tgt_cam.x, 5.5f, raw_dt);
    g.cam_pos.y = smooth_damp(g.cam_pos.y, tgt_cam.y, 5.5f, raw_dt);
    g.cam_pos.z = smooth_damp(g.cam_pos.z, tgt_cam.z, 5.5f, raw_dt);
    g.cam_look.x = smooth_damp(g.cam_look.x, tgt_look.x, 7.5f, raw_dt);
    g.cam_look.y = smooth_damp(g.cam_look.y, tgt_look.y, 7.5f, raw_dt);
    g.cam_look.z = smooth_damp(g.cam_look.z, tgt_look.z, 7.5f, raw_dt);
    if (g.shake > 0.001f) {
        g.cam_pos.x += sinf(g.time * 73.0f) * g.shake * 0.55f;
        g.cam_pos.y += cosf(g.time * 89.0f) * g.shake * 0.42f;
    }
    g.cam_fov = smooth_damp(g.cam_fov, 44.0f + (g.dash_timer > 0.0f ? 4.5f : 0.0f), 9.0f, raw_dt);
    g.cam_fwd = v3_norm(v3_sub(g.cam_look, g.cam_pos));
}

/* ------------------------------------------------------------------------- */
/* Scene & HUD Builder                                                       */
/* ------------------------------------------------------------------------- */

typedef struct DrawList {
    SbInstance *buf;
    uint32_t    count;
    uint32_t    cap;
} DrawList;

static SbInstance *dl_push(DrawList *dl) {
    if (dl->count >= dl->cap) return NULL;
    return &dl->buf[dl->count++];
}

static void inst_trs(SbInstance *in, V3 pos, float yaw, float pitch, float roll, V3 sc) {
    float cy = cosf(yaw),   sy = sinf(yaw);
    float cp = cosf(pitch), sp = sinf(pitch);
    float cr = cosf(roll),  sr = sinf(roll);
    /* Ry * Rx * Rz * S */
    float m00 =  cy*cr + sy*sp*sr,  m01 = -cy*sr + sy*sp*cr,  m02 = sy*cp;
    float m10 =  cp*sr,             m11 =  cp*cr,             m12 = -sp;
    float m20 = -sy*cr + cy*sp*sr,  m21 =  sy*sr + cy*sp*cr,  m22 = cy*cp;
    in->c0[0]=m00*sc.x; in->c0[1]=m10*sc.x; in->c0[2]=m20*sc.x; in->c0[3]=0;
    in->c1[0]=m01*sc.y; in->c1[1]=m11*sc.y; in->c1[2]=m21*sc.y; in->c1[3]=0;
    in->c2[0]=m02*sc.z; in->c2[1]=m12*sc.z; in->c2[2]=m22*sc.z; in->c2[3]=0;
    in->c3[0]=pos.x;    in->c3[1]=pos.y;    in->c3[2]=pos.z;    in->c3[3]=1;
}

static void inst_flat_quad(SbInstance *in, V3 pos, float yaw, float sx, float sz) {
    float cy = cosf(yaw), sy = sinf(yaw);
    in->c0[0]= cy*sx; in->c0[1]=0; in->c0[2]=-sy*sx; in->c0[3]=0;
    in->c1[0]= sy*sz; in->c1[1]=0; in->c1[2]= cy*sz; in->c1[3]=0;
    in->c2[0]= 0;     in->c2[1]=1; in->c2[2]= 0;     in->c2[3]=0;
    in->c3[0]= pos.x; in->c3[1]=pos.y; in->c3[2]=pos.z; in->c3[3]=1;
}

static void inst_beam_quad(SbInstance *in, V3 a, V3 b, float width) {
    V3 d = v3_sub(b, a);
    float len = v3_len(d);
    if (len < 0.05f) len = 0.05f;
    V3 mid = v3_scale(v3_add(a, b), 0.5f);
    V3 u = v3_scale(d, 1.0f / len);
    V3 side = v3_norm(v3_cross(u, v3(0, 1, 0)));
    in->c0[0]=u.x*len;     in->c0[1]=u.y*len;     in->c0[2]=u.z*len;     in->c0[3]=0;
    in->c1[0]=side.x*width;in->c1[1]=side.y*width;in->c1[2]=side.z*width;in->c1[3]=0;
    in->c2[0]=0;           in->c2[1]=1;           in->c2[2]=0;           in->c2[3]=0;
    in->c3[0]=mid.x;       in->c3[1]=mid.y;       in->c3[2]=mid.z;       in->c3[3]=1;
}

static void emit_hud_rect(DrawList *dl, float cx, float cy, float w, float h,
                          float r, float gr, float b, float a, float rad) {
    SbInstance *in = dl_push(dl);
    if (!in) return;
    in->c0[0]=w;  in->c0[1]=0;  in->c0[2]=0; in->c0[3]=0;
    in->c1[0]=0;  in->c1[1]=h;  in->c1[2]=0; in->c1[3]=0;
    in->c2[0]=0;  in->c2[1]=0;  in->c2[2]=1; in->c2[3]=0;
    in->c3[0]=cx; in->c3[1]=cy; in->c3[2]=0; in->c3[3]=1;
    in->tint[0]=r; in->tint[1]=gr; in->tint[2]=b; in->tint[3]=1;
    in->extra[0]=5.0f; in->extra[1]=rad; in->extra[2]=0.0f; in->extra[3]=a;
}

typedef struct MeshItem {
    SbMeshId mesh;
    V3       pos;
    float    yaw, pitch, roll;
    V3       sc;
    float    tr, tg, tb, ta;
    float    emissive;
    bool     cast_shadow;
} MeshItem;

static MeshItem g_items[256];
static int g_item_cnt = 0;

static void add_mesh(SbMeshId m, V3 pos, float yaw, float pitch, float roll, V3 sc,
                     float tr, float tg, float tb, float ta, float em, bool shadow) {
    if (g_item_cnt >= 256) return;
    g_items[g_item_cnt++] = (MeshItem){ m, pos, yaw, pitch, roll, sc, tr, tg, tb, ta, em, shadow };
}

static void slug_center(SlugCtx *slug, const char *txt, float cx, float cy, float h,
                        float r, float gr, float b, float a) {
    mu_slug_text_2d(slug, txt, cx, cy, h, SLUG_FX_OUTLINE | SLUG_FX_SHADOW,
                    r, gr, b, a, 0.14f, 0.08f, 0.14f, 1.0f, true);
}

static void slug_left(SlugCtx *slug, const char *txt, float x, float y, float h,
                      float r, float gr, float b, float a) {
    mu_slug_text_2d(slug, txt, x, y, h, SLUG_FX_OUTLINE | SLUG_FX_SHADOW,
                    r, gr, b, a, 0.14f, 0.08f, 0.14f, 1.0f, false);
}

static void build_scene(SbInstance *buf, uint32_t w, uint32_t h,
                        uint32_t *sky_i, uint32_t *ring_off, uint32_t *ring_cnt,
                        uint32_t *shd_off, uint32_t *shd_cnt,
                        uint32_t *bm_off, uint32_t *bm_cnt,
                        uint32_t *arr_off, uint32_t *arr_cnt,
                        uint32_t *gl_off, uint32_t *gl_cnt,
                        uint32_t *hud_off, uint32_t *hud_cnt,
                        SlugCtx *slug) {
    g_item_cnt = 0;

    /* Main floating island & 4 satellite lantern pads */
    add_mesh(MESH_ISLAND_MAIN, v3(0.0f, MAIN_DECK_YOFF, 0.0f), 0, 0, 0, v3(1,1,1), 1,1,1,0, 0, true);
    for (int i = 0; i < NUM_PADS; ++i) {
        float bob = sinf(g.time * 1.15f + (float)i * 1.7f) * 0.06f;
        add_mesh(MESH_ISLAND_PAD, v3(g.pad_pos[i].x, PAD_YOFF + g.pad_pos[i].y + bob, g.pad_pos[i].z),
                 (float)i * 0.8f, 0, 0, v3(1,1,1), 1,1,1,0, 0, true);
        add_mesh(MESH_LANTERN, v3(g.pad_pos[i].x + (i % 2 == 0 ? -1.4f : 1.4f),
                                  g.pad_pos[i].y + bob,
                                  g.pad_pos[i].z + (i < 2 ? -1.4f : 1.4f)),
                 0.0f, 0, 0, v3(0.88f, 0.88f, 0.88f), 1,1,1,0, 0.65f, true);
    }

    /* Sunlit Sky-Temple Framing Props */
    add_mesh(MESH_TORII,   v3( 0.0f, 0.0f, -9.8f), 0.0f, 0, 0, v3(1.15f,1.15f,1.15f), 1,1,1,0, 0.35f, true);
    add_mesh(MESH_PILLAR,  v3(-4.2f, 0.0f, -9.4f), 0.0f, 0, 0, v3(0.92f,0.92f,0.92f), 1,1,1,0, 0.70f, true);
    add_mesh(MESH_PILLAR,  v3( 4.2f, 0.0f, -9.4f), 0.0f, 0, 0, v3(0.92f,0.92f,0.92f), 1,1,1,0, 0.70f, true);
    add_mesh(MESH_SAKURA,  v3(-8.4f, 0.0f, -5.8f), 0.4f, 0, 0, v3(1.08f,1.08f,1.08f), 1,1,1,0, 0, true);
    add_mesh(MESH_SAKURA,  v3( 8.2f, 0.0f, -5.6f), 2.1f, 0, 0, v3(0.98f,0.98f,0.98f), 1,1,1,0, 0, true);
    add_mesh(MESH_GINKGO,  v3(-8.5f, 0.0f,  5.0f), 1.1f, 0, 0, v3(0.96f,0.96f,0.96f), 1,1,1,0, 0, true);
    add_mesh(MESH_GINKGO,  v3( 8.6f, 0.0f,  4.4f), 3.6f, 0, 0, v3(1.04f,1.04f,1.04f), 1,1,1,0, 0, true);
    add_mesh(MESH_LANTERN, v3(-6.2f, 0.0f, -8.0f), 0.2f, 0, 0, v3(0.92f,0.92f,0.92f), 1,1,1,0, 0.65f, true);
    add_mesh(MESH_LANTERN, v3( 6.2f, 0.0f, -8.0f), -0.2f, 0, 0, v3(0.92f,0.92f,0.92f), 1,1,1,0, 0.65f, true);
    add_mesh(MESH_LANTERN, v3(-5.8f, 0.0f,  8.6f), 0.5f, 0, 0, v3(0.84f,0.84f,0.84f), 1,1,1,0, 0.65f, true);
    add_mesh(MESH_LANTERN, v3( 5.8f, 0.0f,  8.6f), -0.5f, 0, 0, v3(0.84f,0.84f,0.84f), 1,1,1,0, 0.65f, true);

    /* Drifting cloud sea below */
    for (int i = 0; i < NUM_CLOUDS; ++i) {
        Cloud *cl = &g.clouds[i];
        V3 cp = v3(cosf(cl->angle) * cl->dist, cl->y, sinf(cl->angle) * cl->dist);
        add_mesh(MESH_CLOUD, cp, cl->yaw, 0, 0, v3(cl->scale, cl->scale * 0.72f, cl->scale), 1,1,1,0, 0.05f, false);
    }

    /* Shrine Chime Bells */
    for (int i = 0; i < MAX_BELLS; ++i) {
        Bell *b = &g.bells[i];
        if (!b->active) continue;
        float sp = b->spawn_t < 1.0f ? (1.0f - powf(1.0f - b->spawn_t, 3.0f)) * (1.0f + sinf(b->spawn_t * PI_F) * 0.25f) : 1.0f;
        float pulse = 1.0f + b->flash * 0.22f + (b->rung ? sinf(g.time * 8.0f) * 0.03f : sinf(g.time * 3.0f + b->phase) * 0.025f);
        float sc = sp * pulse;
        float tr = b->jade ? 0.55f : 1.0f, tg = b->jade ? 1.0f : 0.90f, tb = b->jade ? 0.92f : 0.42f;
        add_mesh(b->jade ? MESH_BELL_JADE : MESH_BELL_GOLD,
                 b->pos, g.time * (b->rung ? 1.8f : 0.45f) + b->phase,
                 b->swing_angle * 0.35f, b->swing_angle,
                 v3(sc, sc, sc), tr, tg, tb, b->rung ? 0.28f : b->flash * 0.5f, b->glow, true);
    }

    /* Storm-Puff Enemies */
    for (int i = 0; i < MAX_PUFFS; ++i) {
        Puff *pf = &g.puffs[i];
        if (!pf->active) continue;
        float sp = pf->spawn_t < 1.0f ? (1.0f - powf(1.0f - pf->spawn_t, 3.0f)) : 1.0f;
        float sxz = sp * (1.0f + (1.0f - pf->squash) * 0.5f);
        float sy = sp * pf->squash;
        add_mesh(MESH_PUFF, pf->pos, pf->yaw, 0, sinf(pf->phase * 1.4f) * 0.10f,
                 v3(sxz, sy, sxz), 1,1,1,0, 0.18f, true);
    }

    /* Hero Sun-Bell Sprite */
    bool blink = (g.invuln > 0.0f && fmodf(g.time * 16.0f, 1.0f) > 0.5f);
    if (!blink) {
        float sy = g.squash;
        float sxz = 1.0f / sqrtf(clampf(sy, 0.5f, 1.8f));
        float bob = (g.grounded && !g.charging) ? fabsf(sinf(g.bob_phase)) * 0.09f : 0.0f;
        float em = g.charging ? g.charge * 0.72f : (g.dash_timer > 0.0f ? 0.55f : (g.combo >= 5 ? 0.42f : 0.0f));
        float ta = g.hit_flash > 0.05f ? g.hit_flash * 0.65f : (g.charging ? g.charge * 0.26f : 0.0f);
        float tr = g.hit_flash > 0.05f ? 1.0f : 1.0f;
        float tg = g.hit_flash > 0.05f ? 0.3f : 0.90f;
        float tb = g.hit_flash > 0.05f ? 0.25f : 0.35f;
        add_mesh(MESH_SPRITE, v3(g.pos.x, g.pos.y + bob, g.pos.z), g.yaw, g.pitch, g.roll,
                 v3(sxz, sy, sxz), tr, tg, tb, ta, em, true);
    }

    /* Sort mesh items into opaque & shadow ranges */
    DrawList dl = { .buf = buf, .count = 0, .cap = MAX_INSTANCES };
    for (int m = 0; m < MESH_COUNT; ++m) {
        g_op_off[m] = dl.count;
        for (int i = 0; i < g_item_cnt; ++i) {
            if (g_items[i].mesh != (SbMeshId)m) continue;
            SbInstance *in = dl_push(&dl);
            if (!in) break;
            inst_trs(in, g_items[i].pos, g_items[i].yaw, g_items[i].pitch, g_items[i].roll, g_items[i].sc);
            in->tint[0]=g_items[i].tr; in->tint[1]=g_items[i].tg; in->tint[2]=g_items[i].tb; in->tint[3]=g_items[i].ta;
            in->extra[0]=0.0f; in->extra[1]=0.0f; in->extra[2]=g_items[i].emissive; in->extra[3]=1.0f;
        }
        g_op_cnt[m] = dl.count - g_op_off[m];
    }
    for (int m = 0; m < MESH_COUNT; ++m) {
        g_sh_off[m] = dl.count;
        for (int i = 0; i < g_item_cnt; ++i) {
            if (g_items[i].mesh != (SbMeshId)m || !g_items[i].cast_shadow) continue;
            SbInstance *in = dl_push(&dl);
            if (!in) break;
            inst_trs(in, g_items[i].pos, g_items[i].yaw, g_items[i].pitch, g_items[i].roll, g_items[i].sc);
            in->extra[0]=0.0f; in->extra[3]=1.0f;
        }
        g_sh_cnt[m] = dl.count - g_sh_off[m];
    }

    /* Sky dome instance */
    *sky_i = dl.count;
    {
        SbInstance *in = dl_push(&dl);
        if (in) {
            inst_trs(in, v3(g.cam_pos.x, g.cam_pos.y - 80.0f, g.cam_pos.z), 0, 0, 0, v3(160,160,160));
            in->extra[0]=4.0f; in->extra[3]=1.0f;
        }
    }

    /* Soft contact drop shadows for airborne clarity! */
    *shd_off = dl.count;
    {
        float fy = 0.0f;
        if (ground_height_at(g.pos.x, g.pos.z, &fy)) {
            float sz = clampf(1.55f - (g.pos.y - fy) * 0.14f, 0.72f, 1.55f);
            SbInstance *in = dl_push(&dl);
            if (in) {
                inst_flat_quad(in, v3(g.pos.x, fy + 0.025f, g.pos.z), 0, sz, sz);
                in->tint[0]=0.14f; in->tint[1]=0.10f; in->tint[2]=0.18f;
                in->extra[0]=2.0f; in->extra[3]=clampf(0.46f - (g.pos.y - fy) * 0.05f, 0.14f, 0.46f);
            }
        }
        for (int i = 0; i < MAX_BELLS; ++i) {
            if (!g.bells[i].active) continue;
            if (ground_height_at(g.bells[i].base_pos.x, g.bells[i].base_pos.z, &fy)) {
                SbInstance *in = dl_push(&dl);
                if (in) {
                    inst_flat_quad(in, v3(g.bells[i].base_pos.x, fy + 0.022f, g.bells[i].base_pos.z), 0, 1.85f, 1.85f);
                    in->tint[0]=0.16f; in->tint[1]=0.11f; in->tint[2]=0.14f;
                    in->extra[0]=2.0f; in->extra[3]=0.34f;
                }
            }
        }
        for (int i = 0; i < MAX_PUFFS; ++i) {
            if (!g.puffs[i].active) continue;
            SbInstance *in = dl_push(&dl);
            if (in) {
                inst_flat_quad(in, v3(g.puffs[i].pos.x, 0.022f, g.puffs[i].pos.z), 0, 1.45f, 1.45f);
                in->tint[0]=0.12f; in->tint[1]=0.09f; in->tint[2]=0.22f;
                in->extra[0]=2.0f; in->extra[3]=0.36f;
            }
        }
    }
    *shd_cnt = dl.count - *shd_off;

    /* Expanding shockwave rings + bell target rings + hero charge/halo ring! */
    *ring_off = dl.count;
    {
        for (int i = 0; i < MAX_BELLS; ++i) {
            Bell *b = &g.bells[i];
            if (!b->active || b->rung) continue;
            float fy = 0.0f;
            if (ground_height_at(b->base_pos.x, b->base_pos.z, &fy)) {
                float pr = 2.1f + sinf(g.time * 4.0f + b->phase) * 0.25f;
                SbInstance *in = dl_push(&dl);
                if (in) {
                    inst_flat_quad(in, v3(b->base_pos.x, fy + 0.04f, b->base_pos.z), 0, pr, pr);
                    if (b->jade) { in->tint[0]=0.28f; in->tint[1]=1.0f; in->tint[2]=0.88f; }
                    else         { in->tint[0]=1.0f;  in->tint[1]=0.84f; in->tint[2]=0.28f; }
                    in->extra[0]=1.0f; in->extra[1]=0.16f; in->extra[2]=0.25f; in->extra[3]=0.68f;
                }
            }
        }
        /* Charge coil ring & 5x Golden Halo ring */
        if (g.charging) {
            float sz = lerpf(1.6f, 3.6f, g.charge);
            SbInstance *in = dl_push(&dl);
            if (in) {
                inst_flat_quad(in, v3(g.pos.x, g.pos.y + 0.06f, g.pos.z), 0, sz, sz);
                in->tint[0]=1.0f; in->tint[1]=0.88f; in->tint[2]=0.32f;
                in->extra[0]=1.0f; in->extra[1]=0.22f; in->extra[2]=0.7f; in->extra[3]=0.92f;
            }
        }
        if (g.combo >= 5 && g.mode == MODE_PLAYING) {
            float sz = 2.55f + sinf(g.time * 9.0f) * 0.16f;
            SbInstance *in = dl_push(&dl);
            if (in) {
                inst_flat_quad(in, v3(g.pos.x, g.pos.y + 0.55f, g.pos.z), g.time * 2.0f, sz, sz);
                in->tint[0]=1.0f; in->tint[1]=0.90f; in->tint[2]=0.34f;
                in->extra[0]=1.0f; in->extra[1]=0.18f; in->extra[2]=0.45f; in->extra[3]=0.78f;
            }
        }
        for (int i = 0; i < MAX_RINGS; ++i) {
            RingFx *r = &g.rings[i];
            if (!r->active) continue;
            float t = r->age / r->life;
            float e = 1.0f - powf(1.0f - t, 2.6f);
            float sz = lerpf(r->r_start, r->r_end, e) * 2.0f;
            SbInstance *in = dl_push(&dl);
            if (in) {
                inst_flat_quad(in, r->pos, 0, sz, sz);
                in->tint[0]=r->col[0]; in->tint[1]=r->col[1]; in->tint[2]=r->col[2];
                in->extra[0]=1.0f; in->extra[1]=r->width * (1.0f - t * 0.55f);
                in->extra[2]=r->fill * (1.0f - t); in->extra[3]=r->alpha * (1.0f - t);
            }
        }
    }
    *ring_cnt = dl.count - *ring_off;

    /* Golden Resonance Tether Beams linking rung bells in sequence! */
    *bm_off = dl.count;
    {
        for (int ord = 1; ord < MAX_BELLS; ++ord) {
            int ia = -1, ib = -1;
            for (int i = 0; i < MAX_BELLS; ++i) {
                if (!g.bells[i].active || !g.bells[i].rung) continue;
                if (g.bells[i].chain_order == ord) ia = i;
                if (g.bells[i].chain_order == ord + 1) ib = i;
            }
            if (ia >= 0 && ib >= 0) {
                SbInstance *in = dl_push(&dl);
                if (in) {
                    V3 pa = v3_add(g.bells[ia].pos, v3(0, 0.72f, 0));
                    V3 pb = v3_add(g.bells[ib].pos, v3(0, 0.72f, 0));
                    inst_beam_quad(in, pa, pb, 0.42f);
                    in->tint[0]=1.0f; in->tint[1]=0.88f; in->tint[2]=0.38f;
                    in->extra[0]=3.0f; in->extra[3]=0.85f;
                }
            }
        }
        /* Subtle guiding whisper line from sprite to nearest un-rung bell during play */
        if (g.mode == MODE_PLAYING && !g.wave_clearing) {
            float nd = 0.0f;
            int ni = find_nearest_unrung_bell(g.pos, -1, &nd);
            if (ni >= 0 && nd > 1.8f) {
                SbInstance *in = dl_push(&dl);
                if (in) {
                    V3 pa = v3(g.pos.x, g.pos.y + 0.16f, g.pos.z);
                    V3 pb = v3(g.bells[ni].pos.x, g.bells[ni].pos.y + 0.35f, g.bells[ni].pos.z);
                    inst_beam_quad(in, pa, pb, 0.18f);
                    in->tint[0]=1.0f; in->tint[1]=0.94f; in->tint[2]=0.68f;
                    in->extra[0]=3.0f; in->extra[3]=0.26f;
                }
            }
        }
    }
    *bm_cnt = dl.count - *bm_off;

    /* Crisp aim chevron arrow when charging */
    *arr_off = dl.count;
    if (g.charging) {
        float dist = 1.65f + g.charge * 1.15f;
        V3 ap = v3(g.pos.x + sinf(g.yaw) * dist, g.pos.y + 0.12f, g.pos.z + cosf(g.yaw) * dist);
        SbInstance *in = dl_push(&dl);
        if (in) {
            float cy = cosf(g.yaw), sy = sinf(g.yaw);
            float sx = 1.15f, sz = 1.35f + g.charge * 0.65f;
            in->c0[0]= cy*sx; in->c0[1]=0; in->c0[2]=-sy*sx; in->c0[3]=0;
            in->c1[0]= sy*sz; in->c1[1]=0; in->c1[2]= cy*sz; in->c1[3]=0;
            in->c2[0]= 0;     in->c2[1]=1; in->c2[2]= 0;     in->c2[3]=0;
            in->c3[0]= ap.x;  in->c3[1]=ap.y; in->c3[2]=ap.z; in->c3[3]=1;
            in->tint[0]=1.0f; in->tint[1]=0.92f; in->tint[2]=0.40f;
            in->extra[0]=7.0f; in->extra[3]=0.95f;
        }
    }
    *arr_cnt = dl.count - *arr_off;

    /* Floating sakura/ginkgo petals + juicy impact particles */
    *gl_off = dl.count;
    for (int i = 0; i < MAX_PETALS; ++i) {
        Petal *pt = &g.petals[i];
        SbInstance *in = dl_push(&dl);
        if (!in) break;
        inst_trs(in, pt->pos, g.time * pt->spin + pt->phase, pt->phase, 0, v3(pt->size, pt->size * 0.45f, pt->size));
        in->tint[0]=pt->col[0]; in->tint[1]=pt->col[1]; in->tint[2]=pt->col[2];
        in->extra[0]=6.0f; in->extra[2]=0.45f; in->extra[3]=0.88f;
    }
    for (int i = 0; i < MAX_PARTICLES; ++i) {
        Particle *pt = &g.parts[i];
        if (!pt->active) continue;
        float t = pt->age / pt->life;
        float sz = pt->size * (1.0f - t * 0.8f);
        SbInstance *in = dl_push(&dl);
        if (!in) break;
        inst_trs(in, pt->pos, 0, 0, 0, v3(sz, sz, sz));
        in->tint[0]=pt->col[0]; in->tint[1]=pt->col[1]; in->tint[2]=pt->col[2];
        in->extra[0]=6.0f; in->extra[2]=pt->glow; in->extra[3]=1.0f - t;
    }
    *gl_cnt = dl.count - *gl_off;

    /* 2D Minimal Vector HUD (mu_slug) + translucent pill backgrounds */
    *hud_off = dl.count;
    float fw = (float)w, fh = (float)h;
    if (g.mode == MODE_TITLE) {
        slug_center(slug, "SUNBELL", fw * 0.5f, fh * 0.24f, 88.0f, 1.0f, 0.94f, 0.68f, 0.98f);
        emit_hud_rect(&dl, fw * 0.5f, fh * 0.78f, 340.0f, 54.0f, 0.14f, 0.11f, 0.18f, 0.62f, 0.46f);
        float pulse = 0.78f + 0.22f * sinf(g.time * 4.5f);
        slug_center(slug, "PRESS SPACE TO PLAY", fw * 0.5f, fh * 0.78f + 8.0f, 22.0f, 1.0f, 0.92f, 0.62f, pulse);
        slug_center(slug, "WASD MOVE  |  HOLD SPACE DASH  |  SHIFT SLAM", fw * 0.5f, fh * 0.88f, 15.0f, 1.0f, 0.95f, 0.88f, 0.78f);
    } else if (g.mode == MODE_PLAYING) {
        /* Top-left Score + Wave + 3 Paper-Heart Lanterns */
        emit_hud_rect(&dl, 134.0f, 48.0f, 224.0f, 68.0f, 0.12f, 0.10f, 0.16f, 0.52f, 0.24f);
        char sb[32];
        snprintf(sb, sizeof(sb), "%d", g.score);
        slug_left(slug, sb, 36.0f, 46.0f, 34.0f, 1.0f, 0.96f, 0.82f, 1.0f);
        char wb[24];
        snprintf(wb, sizeof(wb), "WAVE %d", g.wave);
        slug_left(slug, wb, 36.0f, 72.0f, 15.0f, 1.0f, 0.84f, 0.42f, 0.95f);

        for (int i = 0; i < 3; ++i) {
            bool alive = (i < g.lives);
            emit_hud_rect(&dl, 168.0f + (float)i * 24.0f, 62.0f, 16.0f, 16.0f,
                          alive ? 1.0f : 0.32f, alive ? 0.44f : 0.26f, alive ? 0.36f : 0.32f,
                          alive ? 0.96f : 0.42f, 0.48f);
        }

        /* Top-center Sun-Dial Countdown Bar */
        float bar_w = 280.0f;
        float ratio = clampf(g.sun_time / g.max_sun_time, 0.0f, 1.0f);
        emit_hud_rect(&dl, fw * 0.5f, 36.0f, bar_w + 10.0f, 20.0f, 0.12f, 0.10f, 0.16f, 0.55f, 0.46f);
        bool urgent = (g.sun_time < 8.5f);
        float br = urgent ? 1.0f : 1.0f;
        float bg = urgent ? (0.35f + 0.25f * sinf(g.time * 12.0f)) : 0.84f;
        float bb = urgent ? 0.28f : 0.30f;
        float fill_w = fmaxf(4.0f, bar_w * ratio);
        emit_hud_rect(&dl, fw * 0.5f - (bar_w - fill_w) * 0.5f, 36.0f, fill_w, 12.0f, br, bg, bb, 0.96f, 0.45f);
        char tb[20];
        snprintf(tb, sizeof(tb), "%ds", (int)ceilf(g.sun_time));
        slug_center(slug, tb, fw * 0.5f, 66.0f, 18.0f, 1.0f, 0.95f, 0.82f, 0.92f);

        /* Top-right Combo Pill + Bell Progress */
        if (g.combo >= 2) {
            emit_hud_rect(&dl, fw - 102.0f, 48.0f, 152.0f, 60.0f, 0.14f, 0.10f, 0.18f, 0.58f, 0.28f);
            char cb[24];
            snprintf(cb, sizeof(cb), "x%d", g.combo);
            slug_center(slug, cb, fw - 102.0f, 52.0f, 34.0f, 1.0f, 0.88f, 0.32f, 1.0f);
            float cratio = clampf(g.combo_timer / 3.4f, 0.0f, 1.0f);
            emit_hud_rect(&dl, fw - 102.0f, 70.0f, 118.0f * cratio, 5.0f, 1.0f, 0.86f, 0.32f, 0.92f, 0.4f);
        } else {
            char bl[24];
            snprintf(bl, sizeof(bl), "%d/%d", g.bells_rung_wave, g.bells_total_wave);
            emit_hud_rect(&dl, fw - 76.0f, 42.0f, 102.0f, 40.0f, 0.12f, 0.10f, 0.16f, 0.48f, 0.34f);
            slug_center(slug, bl, fw - 76.0f, 49.0f, 20.0f, 1.0f, 0.90f, 0.54f, 0.95f);
        }

        /* Tiny mute hint bottom-right */
        slug_left(slug, sb_audio_is_muted() ? "[M] MUTED" : "[M] SFX", fw - 96.0f, fh - 18.0f, 13.0f, 1.0f, 0.95f, 0.88f, 0.65f);

        /* Floating 3D-projected score/harmony popups */
        for (int i = 0; i < MAX_POPUPS; ++i) {
            Popup *p = &g.popups[i];
            if (!p->active) continue;
            const float *m = g.view_proj;
            float cx = m[0]*p->pos.x + m[4]*p->pos.y + m[8]*p->pos.z + m[12];
            float cy = m[1]*p->pos.x + m[5]*p->pos.y + m[9]*p->pos.z + m[13];
            float cw = m[3]*p->pos.x + m[7]*p->pos.y + m[11]*p->pos.z + m[15];
            if (cw > 0.1f) {
                float sx = (cx / cw * 0.5f + 0.5f) * fw;
                float sy = (0.5f - cy / cw * 0.5f) * fh;
                float a = clampf(1.0f - p->age / p->life, 0.0f, 1.0f);
                slug_center(slug, p->text, sx, sy, 22.0f, p->col[0], p->col[1], p->col[2], a);
            }
        }
    } else {
        /* Crisp Game Over Summary Card */
        emit_hud_rect(&dl, fw * 0.5f, fh * 0.50f, 420.0f, 270.0f, 0.10f, 0.08f, 0.15f, 0.78f, 0.08f);
        slug_center(slug, "DUSK FALLS", fw * 0.5f, fh * 0.50f - 82.0f, 38.0f, 1.0f, 0.84f, 0.42f, 1.0f);
        char b1[48], b2[48], b3[48];
        snprintf(b1, sizeof(b1), "SCORE   %d", g.score);
        snprintf(b2, sizeof(b2), "BEST    %d", g.best_score);
        snprintf(b3, sizeof(b3), "WAVE %d  |  MAX x%d", g.wave, g.max_combo);
        slug_center(slug, b1, fw * 0.5f, fh * 0.50f - 18.0f, 24.0f, 1.0f, 0.96f, 0.86f, 0.98f);
        slug_center(slug, b2, fw * 0.5f, fh * 0.50f + 16.0f, 20.0f, 1.0f, 0.86f, 0.46f, 0.92f);
        slug_center(slug, b3, fw * 0.5f, fh * 0.50f + 48.0f, 17.0f, 0.82f, 0.90f, 0.98f, 0.85f);
        float pulse = 0.72f + 0.28f * sinf(g.time * 4.5f);
        slug_center(slug, "SPACE / CLICK TO PLAY AGAIN", fw * 0.5f, fh * 0.50f + 98.0f, 19.0f, 1.0f, 0.92f, 0.58f, pulse);
    }
    *hud_cnt = dl.count - *hud_off;
}

/* ------------------------------------------------------------------------- */
/* Entry Point                                                               */
/* ------------------------------------------------------------------------- */

int main(int argc, char **argv) {
    int max_frames = 0;
    bool auto_start = false;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) max_frames = atoi(argv[++i]);
        else if (strcmp(argv[i], "--play") == 0) auto_start = true;
    }

    init_world();
    if (auto_start) start_run();
    sb_audio_init();

    Platform platform = {0};
    if (!init_platform(&platform, &(PlatformDesc){
        .title = "SUNBELL", .width = 1280, .height = 720, .resizable = true,
    })) {
        fprintf(stderr, "sunbell: init_platform failed\n");
        return 1;
    }

    Ctx ctx = {0};
    GpuStatus st = init_ctx_platform(&ctx, &platform, &(CtxDesc){ .app_name = "sunbell" });
    if (st != STATUS_OK) {
        fprintf(stderr, "sunbell: init_ctx failed: %s\n", status_str(st));
        shutdown_platform(&platform);
        return 1;
    }
    st = create_swapchain(&ctx, &(SwapchainDesc){
        .width = platform.width, .height = platform.height,
        .color_format = FORMAT_UNDEFINED, .present_mode = PRESENT_MODE_FIFO,
    });
    if (st != STATUS_OK) {
        fprintf(stderr, "sunbell: swapchain failed\n");
        shutdown_ctx(&ctx);
        shutdown_platform(&platform);
        return 1;
    }

    Shader shader = create_shader_slang(&ctx, "shaders/sunbell.slang");
    if (!shader.h) { fprintf(stderr, "sunbell: failed to load shaders/sunbell.slang\n"); return 1; }

    Pipeline pipe_shadow = create_pipeline(&ctx, &(PipelineDesc){
        .shader = shader, .num_colors = 0, .depth_format = FORMAT_D32_SFLOAT,
        .topology_class = TOPOLOGY_CLASS_TRIANGLE, .debug_name = "sunbell_shadow",
    });
    Pipeline pipe_opaque = create_pipeline(&ctx, &(PipelineDesc){
        .shader = shader, .num_colors = 1, .color_formats[0] = ctx.swapchain.cold.format,
        .depth_format = FORMAT_D32_SFLOAT, .blend[0] = blend_preset(BLEND_DISABLED),
        .topology_class = TOPOLOGY_CLASS_TRIANGLE, .debug_name = "sunbell_opaque",
    });
    Pipeline pipe_alpha = create_pipeline(&ctx, &(PipelineDesc){
        .shader = shader, .num_colors = 1, .color_formats[0] = ctx.swapchain.cold.format,
        .depth_format = FORMAT_D32_SFLOAT, .blend[0] = blend_preset(BLEND_ALPHA),
        .topology_class = TOPOLOGY_CLASS_TRIANGLE, .debug_name = "sunbell_alpha",
    });

    SlugCtx slug = {0};
    mu_slug_init(&slug, &ctx, ctx.swapchain.cold.format, FORMAT_D32_SFLOAT, "shaders/mu_slug.slang");

    ImageView shadow_view = {0};
    Image shadow_img = create_image(&ctx, &(ImageDesc){
        .width = SHADOW_MAP_RES, .height = SHADOW_MAP_RES, .format = FORMAT_D32_SFLOAT,
        .usage = IMAGE_USAGE_DEPTH_ATTACHMENT | IMAGE_USAGE_SAMPLED, .debug_name = "sunbell_shadow_map",
    }, &shadow_view);
    Sampler shadow_samp = create_sampler(&ctx, &(SamplerDesc){
        .linear_filter = true, .repeat = false, .compare_enable = true,
        .compare_op = COMPARE_GREATER, .debug_name = "sunbell_shadow_samp",
    });
    uint32_t shadow_tex_slot = image_view_srv(&ctx, shadow_view);
    uint32_t shadow_samp_slot = 0u;
    sampler_bind(&ctx, shadow_samp, &shadow_samp_slot);
    bindless_flush(&ctx);

    Buffer vb = create_buffer(&ctx, &(BufferDesc){
        .size_bytes = sizeof(kSbVertices), .usage = BUFFER_USAGE_SHADER_DEVICE_ADDRESS | BUFFER_USAGE_STORAGE,
        .memory = MEM_HOST_UPLOAD, .debug_name = "sunbell_verts",
    });
    Buffer ib = create_buffer(&ctx, &(BufferDesc){
        .size_bytes = sizeof(kSbIndices), .usage = BUFFER_USAGE_SHADER_DEVICE_ADDRESS | BUFFER_USAGE_STORAGE,
        .memory = MEM_HOST_UPLOAD, .debug_name = "sunbell_indices",
    });
    memcpy(buffer_map(&ctx, vb), kSbVertices, sizeof(kSbVertices)); buffer_unmap(&ctx, vb);
    memcpy(buffer_map(&ctx, ib), kSbIndices,  sizeof(kSbIndices));  buffer_unmap(&ctx, ib);
    uint64_t vb_addr = buffer_address(&ctx, vb);
    uint64_t ib_addr = buffer_address(&ctx, ib);

    uint64_t inst_slot_bytes = (uint64_t)MAX_INSTANCES * sizeof(SbInstance);
    Buffer inst_buf = create_buffer(&ctx, &(BufferDesc){
        .size_bytes = inst_slot_bytes * MU_VK_FRAMES_IN_FLIGHT,
        .usage = BUFFER_USAGE_SHADER_DEVICE_ADDRESS | BUFFER_USAGE_STORAGE,
        .memory = MEM_HOST_UPLOAD, .debug_name = "sunbell_instances",
    });
    uint8_t *inst_base_ptr  = (uint8_t *)buffer_map(&ctx, inst_buf);
    uint64_t inst_base_addr = buffer_address(&ctx, inst_buf);

    uint32_t depth_w = 0, depth_h = 0;
    Image depth_img = {0};
    ImageView depth_view = {0};
    double prev_t = glfwGetTime();
    int frame_count = 0;

    while (poll_platform(&platform)) {
        if (mu_input_key_pressed(&platform.input, MU_KEY_ESCAPE)) break;
        double now = glfwGetTime();
        float dt = clampf((float)(now - prev_t), 0.001f, 0.05f);
        prev_t = now;
        update_game(&platform, dt);

        uint32_t w = platform.width, h = platform.height;
        if (w == 0 || h == 0) continue;
        if (w != depth_w || h != depth_h) {
            if (depth_img.h) { destroy_image_view(&ctx, depth_view); destroy_image(&ctx, depth_img); }
            depth_img = create_image(&ctx, &(ImageDesc){
                .width = w, .height = h, .format = FORMAT_D32_SFLOAT,
                .usage = IMAGE_USAGE_DEPTH_ATTACHMENT, .debug_name = "sunbell_depth",
            }, &depth_view);
            depth_w = w; depth_h = h;
        }

        float c_view[16], c_proj[16];
        m4_look_at(c_view, g.cam_pos, g.cam_look, v3(0, 1, 0));
        m4_persp_rz(c_proj, g.cam_fov * PI_F / 180.0f, (float)w / (float)h, 0.25f);
        m4_mul(g.view_proj, c_proj, c_view);

        float l_view[16], l_proj[16], l_vp[16];
        m4_look_at(l_view, v3_scale(g.sun_dir, 42.0f), v3(0, 0, 0), v3(0, 1, 0));
        m4_ortho_rz(l_proj, -20.0f, 20.0f, -20.0f, 20.0f, 6.0f, 84.0f);
        m4_mul(l_vp, l_proj, l_view);

        ImageView color_view = {0};
        Cmd *cmd = frame_begin(&ctx, &color_view);
        if (!cmd) continue;
        uint32_t frame_slot = ctx.hot.frame_slot;

        SbInstance *insts = (SbInstance *)(inst_base_ptr + (uint64_t)frame_slot * inst_slot_bytes);
        uint64_t slot_addr = inst_base_addr + (uint64_t)frame_slot * inst_slot_bytes;
        mu_slug_begin(&slug, frame_slot);

        uint32_t sky_i=0, ring_off=0, ring_cnt=0, shd_off=0, shd_cnt=0;
        uint32_t bm_off=0, bm_cnt=0, arr_off=0, arr_cnt=0, gl_off=0, gl_cnt=0, hud_off=0, hud_cnt=0;
        build_scene(insts, w, h, &sky_i, &ring_off, &ring_cnt, &shd_off, &shd_cnt,
                    &bm_off, &bm_cnt, &arr_off, &arr_cnt, &gl_off, &gl_cnt, &hud_off, &hud_cnt, &slug);

        /* Pass 1: Directional PCF Shadow Map */
        {
            SbFrameUbo s_ubo = {
                .vp0={l_vp[0],l_vp[1],l_vp[2],l_vp[3]}, .vp1={l_vp[4],l_vp[5],l_vp[6],l_vp[7]},
                .vp2={l_vp[8],l_vp[9],l_vp[10],l_vp[11]}, .vp3={l_vp[12],l_vp[13],l_vp[14],l_vp[15]},
                .cam_pos={g.cam_pos.x, g.cam_pos.y, g.cam_pos.z, g.time},
            };
            Slice su = {0}; uniform_push(&ctx, &s_ubo, sizeof(s_ubo), &su);
            ImageBarrier to_write = {
                .img=shadow_img, .aspect=ASPECT_DEPTH, .src_stage=STAGE_FRAGMENT_SHADER, .src_access=ACCESS_SHADER_READ,
                .dst_stage=STAGE_EARLY_FRAGMENT_TESTS|STAGE_LATE_FRAGMENT_TESTS, .dst_access=ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE,
                .new_layout=LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
            };
            cmd_barrier(cmd, &(BarrierDesc){ .images=&to_write, .num_image_barriers=1 });
            PassDesc sp = { .depth = { .view=shadow_view, .load=LOAD_OP_CLEAR, .store=STORE_OP_STORE, .depth_clear=0.0f } };
            pass_begin(cmd, &sp);
            cmd_bind_frame_uniform(cmd, su);
            cmd_bind_pipeline(cmd, pipe_shadow);
            DrawState ss = { .cull=CULL_BACK, .front_face=FRONT_CCW, .depth_compare=COMPARE_GREATER };
            cmd_set_state(cmd, &ss);
            for (int m = 0; m < MESH_COUNT; ++m) {
                if (!g_sh_cnt[m]) continue;
                SbPush pc = { vb_addr, ib_addr, slot_addr + (uint64_t)g_sh_off[m]*sizeof(SbInstance), kSbMeshInfo[m].first_index, 0 };
                cmd_push_constants(cmd, 0u, &pc, sizeof(pc));
                cmd_draw(cmd, kSbMeshInfo[m].index_count, g_sh_cnt[m], 0, 0);
            }
            pass_end(cmd);
            ImageBarrier to_read = {
                .img=shadow_img, .aspect=ASPECT_DEPTH, .src_stage=STAGE_EARLY_FRAGMENT_TESTS|STAGE_LATE_FRAGMENT_TESTS,
                .src_access=ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE, .dst_stage=STAGE_FRAGMENT_SHADER, .dst_access=ACCESS_SHADER_READ,
                .new_layout=LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            };
            cmd_barrier(cmd, &(BarrierDesc){ .images=&to_read, .num_image_barriers=1 });
        }

        /* Pass 2: Main sunlit sky-temple render */
        const float *vp = g.view_proj;
        SbFrameUbo ubo = {
            .vp0={vp[0],vp[1],vp[2],vp[3]}, .vp1={vp[4],vp[5],vp[6],vp[7]},
            .vp2={vp[8],vp[9],vp[10],vp[11]}, .vp3={vp[12],vp[13],vp[14],vp[15]},
            .lvp0={l_vp[0],l_vp[1],l_vp[2],l_vp[3]}, .lvp1={l_vp[4],l_vp[5],l_vp[6],l_vp[7]},
            .lvp2={l_vp[8],l_vp[9],l_vp[10],l_vp[11]}, .lvp3={l_vp[12],l_vp[13],l_vp[14],l_vp[15]},
            .cam_pos={g.cam_pos.x, g.cam_pos.y, g.cam_pos.z, g.time},
            .sun_dir={g.sun_dir.x, g.sun_dir.y, g.sun_dir.z, g.dusk},
            .resolution={(float)w, (float)h, g.harmony_flash, g.combo >= 5 ? 1.0f : 0.0f},
            .shadow_info={(float)shadow_tex_slot, (float)shadow_samp_slot, 1.0f, 1.0f/(float)SHADOW_MAP_RES},
            .sky_zenith={g.sky_zenith[0], g.sky_zenith[1], g.sky_zenith[2], 0.0085f},
            .sky_horizon={g.sky_horizon[0], g.sky_horizon[1], g.sky_horizon[2], 0.04f},
        };
        Slice ubo_s = {0}; uniform_push(&ctx, &ubo, sizeof(ubo), &ubo_s);

        PassDesc mp = {
            .num_colors = 1,
            .colors[0] = { .view=color_view, .load=LOAD_OP_CLEAR, .store=STORE_OP_STORE,
                           .final_layout=LAYOUT_UNDEFINED, .clear={g.sky_horizon[0], g.sky_horizon[1], g.sky_horizon[2], 1.0f} },
            .depth = { .view=depth_view, .load=LOAD_OP_CLEAR, .store=STORE_OP_DONT_CARE, .depth_clear=0.0f },
        };
        pass_begin(cmd, &mp);
        cmd_bind_frame_uniform(cmd, ubo_s);

        /* Opaque Sculta meshes */
        cmd_bind_pipeline(cmd, pipe_opaque);
        DrawState st_op = { .cull=CULL_BACK, .front_face=FRONT_CCW, .depth_compare=COMPARE_GREATER };
        cmd_set_state(cmd, &st_op);
        for (int m = 0; m < MESH_COUNT; ++m) {
            if (!g_op_cnt[m]) continue;
            SbPush pc = { vb_addr, ib_addr, slot_addr + (uint64_t)g_op_off[m]*sizeof(SbInstance), kSbMeshInfo[m].first_index, 0 };
            cmd_push_constants(cmd, 0u, &pc, sizeof(pc));
            cmd_draw(cmd, kSbMeshInfo[m].index_count, g_op_cnt[m], 0, 0);
        }

        /* Atmospheric Sky Dome */
        {
            DrawState st_sky = { .cull=CULL_NONE, .depth_compare=COMPARE_GREATER, .depth_write_off=1 };
            cmd_set_state(cmd, &st_sky);
            SbPush pc = { vb_addr, ib_addr, slot_addr + (uint64_t)sky_i*sizeof(SbInstance), kSbMeshInfo[MESH_SPHERE].first_index, 0 };
            cmd_push_constants(cmd, 0u, &pc, sizeof(pc));
            cmd_draw(cmd, kSbMeshInfo[MESH_SPHERE].index_count, 1, 0, 0);
        }

        /* Alpha FX: contact shadows, rings, tether beams, aim arrow, petals/sparks */
        cmd_bind_pipeline(cmd, pipe_alpha);
        DrawState st_al = { .cull=CULL_NONE, .front_face=FRONT_CCW, .depth_compare=COMPARE_GREATER, .depth_write_off=1 };
        cmd_set_state(cmd, &st_al);
        if (shd_cnt > 0) {
            SbPush pc = { vb_addr, ib_addr, slot_addr + (uint64_t)shd_off*sizeof(SbInstance), kSbMeshInfo[MESH_QUAD].first_index, 0 };
            cmd_push_constants(cmd, 0u, &pc, sizeof(pc));
            cmd_draw(cmd, kSbMeshInfo[MESH_QUAD].index_count, shd_cnt, 0, 0);
        }
        if (ring_cnt > 0) {
            SbPush pc = { vb_addr, ib_addr, slot_addr + (uint64_t)ring_off*sizeof(SbInstance), kSbMeshInfo[MESH_QUAD].first_index, 0 };
            cmd_push_constants(cmd, 0u, &pc, sizeof(pc));
            cmd_draw(cmd, kSbMeshInfo[MESH_QUAD].index_count, ring_cnt, 0, 0);
        }
        if (bm_cnt > 0) {
            SbPush pc = { vb_addr, ib_addr, slot_addr + (uint64_t)bm_off*sizeof(SbInstance), kSbMeshInfo[MESH_QUAD].first_index, 0 };
            cmd_push_constants(cmd, 0u, &pc, sizeof(pc));
            cmd_draw(cmd, kSbMeshInfo[MESH_QUAD].index_count, bm_cnt, 0, 0);
        }
        if (arr_cnt > 0) {
            SbPush pc = { vb_addr, ib_addr, slot_addr + (uint64_t)arr_off*sizeof(SbInstance), kSbMeshInfo[MESH_QUAD].first_index, 0 };
            cmd_push_constants(cmd, 0u, &pc, sizeof(pc));
            cmd_draw(cmd, kSbMeshInfo[MESH_QUAD].index_count, arr_cnt, 0, 0);
        }
        if (gl_cnt > 0) {
            SbPush pc = { vb_addr, ib_addr, slot_addr + (uint64_t)gl_off*sizeof(SbInstance), kSbMeshInfo[MESH_SPHERE].first_index, 0 };
            cmd_push_constants(cmd, 0u, &pc, sizeof(pc));
            cmd_draw(cmd, kSbMeshInfo[MESH_SPHERE].index_count, gl_cnt, 0, 0);
        }

        /* Crisp 2D HUD rects + mu_slug vector typography */
        if (hud_cnt > 0) {
            DrawState st_hud = { .cull=CULL_NONE, .depth_compare=COMPARE_ALWAYS, .depth_write_off=1 };
            cmd_set_state(cmd, &st_hud);
            SbPush pc = { vb_addr, ib_addr, slot_addr + (uint64_t)hud_off*sizeof(SbInstance), kSbMeshInfo[MESH_QUAD].first_index, 0 };
            cmd_push_constants(cmd, 0u, &pc, sizeof(pc));
            cmd_draw(cmd, kSbMeshInfo[MESH_QUAD].index_count, hud_cnt, 0, 0);
        }

        V3 cr_v = v3_norm(v3_cross(g.cam_fwd, v3(0, 1, 0)));
        V3 cu_v = v3_cross(cr_v, g.cam_fwd);
        float cr[3] = { cr_v.x, cr_v.y, cr_v.z };
        float cu[3] = { cu_v.x, cu_v.y, cu_v.z };
        mu_slug_flush(&slug, &ctx, cmd, vp, cr, cu, (float)w, (float)h, g.time);

        pass_end(cmd);
        frame_end(&ctx);

        frame_count++;
        if (max_frames > 0 && frame_count >= max_frames) {
            printf("sunbell: completed %d frames cleanly (mode=%d score=%d wave=%d bells=%d/%d)\n",
                   frame_count, (int)g.mode, g.score, g.wave, g.bells_rung_wave, g.bells_total_wave);
            break;
        }
    }

    buffer_unmap(&ctx, inst_buf);
    ctx_wait_idle(&ctx);
    mu_slug_shutdown(&slug, &ctx);
    if (depth_img.h) { destroy_image_view(&ctx, depth_view); destroy_image(&ctx, depth_img); }
    destroy_image_view(&ctx, shadow_view);
    destroy_image(&ctx, shadow_img);
    sampler_unbind(&ctx, shadow_samp_slot);
    destroy_buffer(&ctx, inst_buf);
    destroy_buffer(&ctx, ib);
    destroy_buffer(&ctx, vb);
    destroy_pipeline(&ctx, pipe_alpha);
    destroy_pipeline(&ctx, pipe_opaque);
    destroy_pipeline(&ctx, pipe_shadow);
    destroy_shader(&ctx, shader);
    shutdown_ctx(&ctx);
    shutdown_platform(&platform);
    sb_audio_shutdown();
    return 0;
}
