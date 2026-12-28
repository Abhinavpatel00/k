/*
 * DEWDROP NET -- First-Person 3D Cozy Slime-Ranching with a Weighted Cast-Net!
 * Built with Sculta 0.5.1 geometry + C11 + Vulkan 1.3 (mu_vk) + Slang + mu_slug.
 *
 * Controls:
 *   WASD / Arrows  : Move
 *   Mouse          : Look (click window to lock cursor; Tab to release)
 *   Space          : Jump
 *   Shift          : Sprint
 *   Hold/Rel LMB   : Charge & throw weighted cast-net!
 *   E / RMB        : Reel caught net / pick berry bush / open shrine upgrades
 *   F / RMB        : Release slime from jar (when no net is deployed)
 *   Q              : Toss berry (lures wild slimes & feeds ranch slimes!)
 *   1 / 2 / 3 / 4  : Buy upgrade at Shrine (Net / Weights / Cord / Glow)
 *   T              : Fast-forward day / dusk cycle
 *   M              : Mute audio
 *   F9             : Start / stop screen recording (MP4)
 *   Esc            : Release mouse / Quit
 */

#include "../desktop/mu_platform.h"
#include "../desktop/mu_recorder.h"
#include "../desktop/mu_slug.h"
#include "../desktop/mu_vk.h"
#include "slime_assets/slime_audio.h"
#include "slime_assets/slime_meshes.h"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PI_F 3.14159265358979f

/* World layout */
#define WORLD_HALF        48.0f
#define TERRAIN_GRID      96
#define WATER_GRID        28
#define POND_CX           16.0f
#define POND_CZ           10.0f
#define POND_RADIUS       11.5f
#define WATER_Y           -0.38f

#define CORRAL_CX         -3.0f
#define CORRAL_CZ         -9.0f
#define CORRAL_HX          6.0f
#define CORRAL_HZ          5.0f

#define SHRINE_X          -13.0f
#define SHRINE_Z          -6.5f
#define COTTAGE_X          4.5f
#define COTTAGE_Z         -20.0f

#define SHADOW_MAP_RES    2048u
#define MAX_INSTANCES     4096u
#define MAX_SLIMES        32
#define MAX_BERRIES       24
#define MAX_GEMS          36
#define MAX_PARTICLES     180
#define MAX_FIREFLIES     64
#define MAX_POPUPS        24
#define MAX_TREES         26
#define MAX_PINES         20
#define MAX_BOULDERS      18
#define MAX_BUSHES        10
#define MAX_LILIES        9
#define MAX_LANTERNS      6
#define MAX_FLOWERS       72
#define MAX_GRASS         320
#define MAX_MUSHROOMS     26
#define MAX_BUTTERFLIES   18
#define MAX_BIRDS         7
#define MAX_JAR_CAP       16

/* ------------------------------------------------------------------------- */
/* GPU ABI (matches shaders/slime_net.slang)                                 */
/* ------------------------------------------------------------------------- */

typedef struct SlimeInstance {
    float c0[4], c1[4], c2[4], c3[4];
    float tint[4];
    float extra[4]; /* x=mode, y=param, z=emissive, w=alpha */
} SlimeInstance;

typedef struct SlimeFrameUbo {
    float vp0[4], vp1[4], vp2[4], vp3[4];
    float lvp0[4], lvp1[4], lvp2[4], lvp3[4];
    float cam_pos[4];
    float sun_dir[4];
    float resolution[4];
    float shadow_info[4];
    float sky_zenith[4];
    float sky_horizon[4];
} SlimeFrameUbo;

typedef struct SlimePush {
    uint64_t verts_addr;
    uint64_t indices_addr;
    uint64_t instances_addr;
    uint32_t base_index;
    uint32_t pad;
} SlimePush;

typedef struct V3 { float x, y, z; } V3;

static inline V3 v3(float x, float y, float z) { return (V3){x, y, z}; }
static inline V3 v3_add(V3 a, V3 b) { return v3(a.x + b.x, a.y + b.y, a.z + b.z); }
static inline V3 v3_sub(V3 a, V3 b) { return v3(a.x - b.x, a.y - b.y, a.z - b.z); }
static inline V3 v3_scale(V3 a, float s) { return v3(a.x * s, a.y * s, a.z * s); }
static inline float v3_dot(V3 a, V3 b) { return a.x*b.x + a.y*b.y + a.z*b.z; }
static inline float v3_len(V3 a) { return sqrtf(v3_dot(a, a)); }
static inline V3 v3_cross(V3 a, V3 b) {
    return v3(a.y*b.z - a.z*b.y, a.z*b.x - a.x*b.z, a.x*b.y - a.y*b.x);
}
static inline V3 v3_norm(V3 a) {
    float l = v3_len(a);
    return (l > 1e-6f) ? v3_scale(a, 1.0f / l) : v3(0, 1, 0);
}
static inline float clampf(float x, float lo, float hi) { return x < lo ? lo : (x > hi ? hi : x); }
static inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }
static inline float smoothstepf(float e0, float e1, float x) {
    float t = clampf((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

static uint32_t g_rng = 0x9E3779B9u;
static float rng01(void) {
    uint32_t x = g_rng;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    g_rng = x;
    return (float)(x & 0x00FFFFFFu) / (float)0x01000000u;
}
static float rng_r(float a, float b) { return a + (b - a) * rng01(); }

/* Matrix math (column-major, reverse-Z depth near=1 far=0) */
static void m4_mul(float out[16], const float a[16], const float b[16]) {
    float r[16];
    for (int c = 0; c < 4; ++c)
        for (int row = 0; row < 4; ++row)
            r[c*4 + row] = a[0*4+row]*b[c*4+0] + a[1*4+row]*b[c*4+1] +
                           a[2*4+row]*b[c*4+2] + a[3*4+row]*b[c*4+3];
    memcpy(out, r, sizeof(r));
}

static void m4_look_at(float m[16], V3 eye, V3 target, V3 up) {
    V3 f = v3_norm(v3_sub(target, eye));
    V3 s = v3_norm(v3_cross(f, up));
    V3 u = v3_cross(s, f);
    memset(m, 0, 16 * sizeof(float));
    m[0] = s.x;  m[4] = s.y;  m[8]  = s.z;  m[12] = -v3_dot(s, eye);
    m[1] = u.x;  m[5] = u.y;  m[9]  = u.z;  m[13] = -v3_dot(u, eye);
    m[2] = -f.x; m[6] = -f.y; m[10] = -f.z; m[14] =  v3_dot(f, eye);
    m[15] = 1.0f;
}

static void m4_persp_rz(float m[16], float fov_y_rad, float aspect, float near_z) {
    float f = 1.0f / tanf(fov_y_rad * 0.5f);
    memset(m, 0, 16 * sizeof(float));
    m[0] = f / aspect;
    m[5] = f;
    m[10] = 0.0f;
    m[11] = -1.0f;
    m[14] = near_z;
}

static void m4_ortho_rz(float m[16], float l, float r, float b, float t, float n, float f) {
    memset(m, 0, 16 * sizeof(float));
    m[0] = 2.0f / (r - l);
    m[5] = 2.0f / (t - b);
    m[10] = 1.0f / (f - n);
    m[12] = -(r + l) / (r - l);
    m[13] = -(t + b) / (t - b);
    m[14] = f / (f - n);
    m[15] = 1.0f;
}

static void inst_trs(SlimeInstance *inst, V3 p, float yaw, float pitch, V3 s) {
    float cy = cosf(yaw), sy = sinf(yaw);
    float cp = cosf(pitch), sp = sinf(pitch);
    /* Ry(yaw) * Rx(pitch) * S(s) */
    inst->c0[0] = cy * s.x;       inst->c0[1] = 0.0f;     inst->c0[2] = -sy * s.x;     inst->c0[3] = 0.0f;
    inst->c1[0] = sy * sp * s.y;  inst->c1[1] = cp * s.y; inst->c1[2] = cy * sp * s.y; inst->c1[3] = 0.0f;
    inst->c2[0] = sy * cp * s.z;  inst->c2[1] = -sp * s.z;inst->c2[2] = cy * cp * s.z; inst->c2[3] = 0.0f;
    inst->c3[0] = p.x;            inst->c3[1] = p.y;      inst->c3[2] = p.z;           inst->c3[3] = 1.0f;
}

static void inst_beam(SlimeInstance *inst, V3 a, V3 b, float thick) {
    V3 d = v3_sub(b, a);
    float len = v3_len(d);
    if (len < 1e-4f) len = 1e-4f;
    V3 y = v3_scale(d, 1.0f / len);
    V3 ref = (fabsf(y.y) < 0.92f) ? v3(0, 1, 0) : v3(1, 0, 0);
    V3 x = v3_norm(v3_cross(ref, y));
    V3 z = v3_cross(y, x);
    /* Sphere/quad aligned along +Y from a to b (base y=0, height=1) */
    inst->c0[0] = x.x * thick; inst->c0[1] = x.y * thick; inst->c0[2] = x.z * thick; inst->c0[3] = 0.0f;
    inst->c1[0] = y.x * len;   inst->c1[1] = y.y * len;   inst->c1[2] = y.z * len;   inst->c1[3] = 0.0f;
    inst->c2[0] = z.x * thick; inst->c2[1] = z.y * thick; inst->c2[2] = z.z * thick; inst->c2[3] = 0.0f;
    inst->c3[0] = a.x;         inst->c3[1] = a.y;         inst->c3[2] = a.z;         inst->c3[3] = 1.0f;
}

/* ------------------------------------------------------------------------- */
/* Terrain heightfield & biome coloring                                      */
/* ------------------------------------------------------------------------- */

static float terrain_h(float x, float z) {
    /* Gentle sunlit rolling meadow hills */
    float h = sinf(x * 0.09f + 0.3f) * cosf(z * 0.085f) * 0.85f +
              sinf(x * 0.21f - z * 0.17f) * 0.28f;

    /* Flatten cozy ranch clearing + cottage terrace */
    float dr = hypotf((x - CORRAL_CX) * 0.72f, (z - (CORRAL_CZ - 3.0f)) * 0.65f);
    h = lerpf(0.0f, h, smoothstepf(8.5f, 17.5f, dr));

    /* Flatten upgrade shrine knoll */
    float ds = hypotf(x - SHRINE_X, z - SHRINE_Z);
    h = lerpf(0.75f, h, smoothstepf(3.0f, 8.0f, ds));

    /* Carve crystal mossy pond basin */
    float dp = hypotf(x - POND_CX, z - POND_CZ);
    float pond_t = smoothstepf(POND_RADIUS * 1.18f, POND_RADIUS * 0.55f, dp);
    h = lerpf(h, -1.65f, pond_t);

    /* Valley bowl hills ringing the outer horizon */
    float edge = fmaxf(fabsf(x), fabsf(z));
    float rim = smoothstepf(30.0f, 47.0f, edge);
    h += rim * rim * 10.5f + rim * (sinf(x * 0.28f) * 1.6f + cosf(z * 0.25f) * 1.4f);
    return h;
}

static V3 terrain_normal(float x, float z) {
    float e = 0.35f;
    float hx = terrain_h(x + e, z) - terrain_h(x - e, z);
    float hz = terrain_h(x, z + e) - terrain_h(x, z - e);
    return v3_norm(v3(-hx, 2.0f * e, -hz));
}

static void terrain_color(float x, float z, float y, float out[3]) {
    /* Lush Ghibli emerald/lime grass base */
    float r = 0.36f, g = 0.72f, b = 0.33f;
    float patch = 0.5f + 0.5f * sinf(x * 0.14f + cosf(z * 0.12f) * 2.0f);
    r = lerpf(r, 0.50f, patch * 0.55f);
    g = lerpf(g, 0.82f, patch * 0.45f);
    b = lerpf(b, 0.30f, patch * 0.35f);

    /* Warm sandy dirt path around ranch & leading to pond + shrine */
    float d_corral = fmaxf(fabsf(x - CORRAL_CX) - 6.2f, fabsf(z - CORRAL_CZ) - 5.2f);
    float ranch_dirt = smoothstepf(2.2f, -0.4f, d_corral);
    /* Path curve from corral gate to pond shore */
    float t_p = clampf((z - (CORRAL_CZ + 5.0f)) / 14.0f, 0.0f, 1.0f);
    float px = lerpf(CORRAL_CX, POND_CX - 6.0f, t_p);
    float pz = lerpf(CORRAL_CZ + 5.0f, POND_CZ - 1.5f, t_p);
    float d_path = hypotf(x - px, z - pz);
    float path = smoothstepf(2.4f, 0.9f, d_path) * (z > CORRAL_CZ + 2.0f && z < POND_CZ + 1.0f ? 1.0f : 0.0f);
    float d_shrine = hypotf(x - SHRINE_X, z - SHRINE_Z);
    float shrine_ring = smoothstepf(3.2f, 1.5f, d_shrine);

    float dirt = fmaxf(ranch_dirt * 0.72f, path * 0.85f);
    r = lerpf(r, 0.82f, dirt); g = lerpf(g, 0.69f, dirt); b = lerpf(b, 0.47f, dirt);

    /* Soft mossy stone glow under Shrine */
    r = lerpf(r, 0.44f, shrine_ring * 0.55f);
    g = lerpf(g, 0.74f, shrine_ring * 0.45f);
    b = lerpf(b, 0.68f, shrine_ring * 0.45f);

    /* Sandy golden shore around the pond */
    float dp = hypotf(x - POND_CX, z - POND_CZ);
    float sand = smoothstepf(POND_RADIUS + 2.8f, POND_RADIUS - 0.6f, dp);
    r = lerpf(r, 0.88f, sand * 0.88f);
    g = lerpf(g, 0.80f, sand * 0.85f);
    b = lerpf(b, 0.58f, sand * 0.82f);

    /* Slightly cooler alpine emerald tint up on distant hills */
    float high = smoothstepf(2.0f, 8.5f, y);
    r = lerpf(r, 0.28f, high * 0.55f);
    g = lerpf(g, 0.58f, high * 0.45f);
    b = lerpf(b, 0.36f, high * 0.35f);

    out[0] = r; out[1] = g; out[2] = b;
}

/* Build terrain + water + sky vertices appended after static Sculta meshes */
typedef struct DynamicMeshRange {
    uint32_t first_index;
    uint32_t index_count;
} DynamicMeshRange;

static SlimeVertex *g_all_verts;
static uint32_t     g_all_vert_cnt;
static uint32_t    *g_all_idxs;
static uint32_t     g_all_idx_cnt;
static DynamicMeshRange g_terrain_mesh, g_water_mesh;

static void build_world_meshes(void) {
    uint32_t tv = (TERRAIN_GRID + 1) * (TERRAIN_GRID + 1);
    uint32_t ti = TERRAIN_GRID * TERRAIN_GRID * 6;
    uint32_t wv = (WATER_GRID + 1) * (WATER_GRID + 1);
    uint32_t wi = WATER_GRID * WATER_GRID * 6;
    uint32_t base_v_cnt = (uint32_t)(sizeof(kSlimeVertices) / sizeof(kSlimeVertices[0]));
    uint32_t base_i_cnt = (uint32_t)(sizeof(kSlimeIndices) / sizeof(kSlimeIndices[0]));

    g_all_verts = (SlimeVertex *)malloc((base_v_cnt + tv + wv) * sizeof(SlimeVertex));
    g_all_idxs  = (uint32_t *)malloc((base_i_cnt + ti + wi) * sizeof(uint32_t));
    memcpy(g_all_verts, kSlimeVertices, sizeof(kSlimeVertices));
    memcpy(g_all_idxs,  kSlimeIndices,  sizeof(kSlimeIndices));
    g_all_vert_cnt = base_v_cnt;
    g_all_idx_cnt  = base_i_cnt;

    /* Terrain */
    uint32_t tbv = g_all_vert_cnt;
    g_terrain_mesh.first_index = g_all_idx_cnt;
    for (int gz = 0; gz <= TERRAIN_GRID; ++gz) {
        float vz = (float)gz / TERRAIN_GRID;
        float z = lerpf(-WORLD_HALF, WORLD_HALF, vz);
        for (int gx = 0; gx <= TERRAIN_GRID; ++gx) {
            float vx = (float)gx / TERRAIN_GRID;
            float x = lerpf(-WORLD_HALF, WORLD_HALF, vx);
            float y = terrain_h(x, z);
            V3 n = terrain_normal(x, z);
            float c[3]; terrain_color(x, z, y, c);
            g_all_verts[g_all_vert_cnt++] = (SlimeVertex){
                x, y, z, vx, n.x, n.y, n.z, vz, c[0], c[1], c[2], 0.0f
            };
        }
    }
    uint32_t stride = TERRAIN_GRID + 1;
    for (int gz = 0; gz < TERRAIN_GRID; ++gz) {
        for (int gx = 0; gx < TERRAIN_GRID; ++gx) {
            uint32_t a = tbv + gz * stride + gx;
            uint32_t b = a + 1;
            uint32_t c = a + stride;
            uint32_t d = c + 1;
            g_all_idxs[g_all_idx_cnt++] = a; g_all_idxs[g_all_idx_cnt++] = c; g_all_idxs[g_all_idx_cnt++] = b;
            g_all_idxs[g_all_idx_cnt++] = b; g_all_idxs[g_all_idx_cnt++] = c; g_all_idxs[g_all_idx_cnt++] = d;
        }
    }
    g_terrain_mesh.index_count = ti;

    /* Pond Water Sheet */
    uint32_t wbv = g_all_vert_cnt;
    g_water_mesh.first_index = g_all_idx_cnt;
    float w_half = POND_RADIUS * 1.16f;
    for (int gz = 0; gz <= WATER_GRID; ++gz) {
        float vz = (float)gz / WATER_GRID;
        float z = POND_CZ + lerpf(-w_half, w_half, vz);
        for (int gx = 0; gx <= WATER_GRID; ++gx) {
            float vx = (float)gx / WATER_GRID;
            float x = POND_CX + lerpf(-w_half, w_half, vx);
            g_all_verts[g_all_vert_cnt++] = (SlimeVertex){
                x, WATER_Y, z, vx, 0, 1, 0, vz, 0.2f, 0.8f, 0.9f, 0.0f
            };
        }
    }
    uint32_t wstride = WATER_GRID + 1;
    for (int gz = 0; gz < WATER_GRID; ++gz) {
        for (int gx = 0; gx < WATER_GRID; ++gx) {
            uint32_t a = wbv + gz * wstride + gx;
            uint32_t b = a + 1;
            uint32_t c = a + wstride;
            uint32_t d = c + 1;
            g_all_idxs[g_all_idx_cnt++] = a; g_all_idxs[g_all_idx_cnt++] = c; g_all_idxs[g_all_idx_cnt++] = b;
            g_all_idxs[g_all_idx_cnt++] = b; g_all_idxs[g_all_idx_cnt++] = c; g_all_idxs[g_all_idx_cnt++] = d;
        }
    }
    g_water_mesh.index_count = wi;
}

/* ------------------------------------------------------------------------- */
/* Game State                                                                */
/* ------------------------------------------------------------------------- */

typedef enum SlimeType { SLIME_DEW = 0, SLIME_HONEY, SLIME_BUBBLE, SLIME_STAR, SLIME_TYPE_COUNT } SlimeType;

static const char *kSlimeNames[SLIME_TYPE_COUNT] = { "DEW", "HONEY", "BUBBLE", "STAR" };
static const int   kSlimeValues[SLIME_TYPE_COUNT] = { 1, 2, 3, 5 };
static const float kSlimeColors[SLIME_TYPE_COUNT][3] = {
    {0.98f, 0.54f, 0.72f},
    {1.00f, 0.78f, 0.24f},
    {0.32f, 0.86f, 0.98f},
    {0.68f, 0.52f, 1.00f},
};
static const SlimeMeshId kSlimeMeshes[SLIME_TYPE_COUNT] = {
    MESH_SLIME_DEW, MESH_SLIME_HONEY, MESH_SLIME_BUBBLE, MESH_SLIME_STAR
};

typedef struct Slime {
    bool      active;
    SlimeType type;
    bool      ranched;     /* lives happily inside the ranch corral! */
    bool      trapped;     /* currently caught under the draped cast-net */
    V3        pos, vel;
    float     yaw;
    float     squash;      /* springy squash-stretch impulse */
    float     squash_v;
    float     hop_timer;
    float     hunger;      /* fed slimes drop sparkling Dew-Gems */
    float     flash;
    float     wobble_seed;
} Slime;

typedef struct Berry {
    bool active;
    V3   pos, vel;
    float age;
} Berry;

typedef struct DewGem {
    bool  active;
    V3    pos, vel;
    int   value;
    float age;
    float color[3];
} DewGem;

typedef struct Particle {
    bool  active;
    V3    pos, vel;
    float life, max_life;
    float size;
    float color[3];
} Particle;

typedef struct Popup3D {
    bool  active;
    V3    pos;
    float life, max_life;
    float color[3];
    char  text[28];
} Popup3D;

typedef struct Prop {
    V3    pos;
    float yaw, scale;
    float color[3];
} Prop;

typedef enum NetState { NET_READY = 0, NET_CHARGING, NET_FLYING, NET_LANDED, NET_REELING } NetState;

typedef struct Game {
    float time;
    float day_phase;       /* 0..1 gentle cycle: 0.25=noon, 0.72=sunset, 0.88=twilight */
    float dusk;            /* computed 0..1 */
    bool  fast_time;
    bool  mouse_locked;
    bool  first_mouse;
    double last_mx, last_my;

    /* Player */
    V3    pos, vel;
    float yaw, pitch;
    bool  grounded;
    float bob_phase;
    float hand_swing;

    /* Economy & Upgrades */
    int   gems;
    int   berries;
    int   total_caught;
    int   jar_cap;
    int   jar_count;
    SlimeType jar[MAX_JAR_CAP];
    int   upg_net;         /* wider cast-net radius */
    int   upg_weight;      /* longer throw range */
    int   upg_cord;        /* larger jar + faster reel */
    int   upg_glow;        /* attracts rare Starlight slimes anytime */

    /* Weighted Cast-Net */
    NetState net_state;
    float net_charge;      /* 0..1 */
    V3    net_pos, net_vel;
    V3    net_target;
    float net_timer;
    float net_radius;
    int   net_trapped_cnt;
    float net_wobble;

    /* Dynamic Entities */
    Slime    slimes[MAX_SLIMES];
    Berry    berries_world[MAX_BERRIES];
    DewGem   gems_world[MAX_GEMS];
    Particle parts[MAX_PARTICLES];
    Popup3D  popups[MAX_POPUPS];
    float    firefly_seed[MAX_FIREFLIES];

    /* World Props */
    Prop trees[MAX_TREES];
    Prop pines[MAX_PINES];
    Prop boulders[MAX_BOULDERS];
    Prop bushes[MAX_BUSHES];
    Prop lilies[MAX_LILIES];
    Prop lanterns[MAX_LANTERNS];
    Prop flowers[MAX_FLOWERS];
    Prop grass[MAX_GRASS];
    Prop mushrooms[MAX_MUSHROOMS];
    float bfly_seed[MAX_BUTTERFLIES];
    float bird_seed[MAX_BIRDS];

    /* Camera matrices */
    float view_proj[16];
    float sky_zenith[3], sky_horizon[3];
    V3    sun_dir;
    char  prompt[96];

    /* Screen recording (desktop/mu_recorder.h) */
    bool     recording;
    float    rec_elapsed;
    uint64_t rec_frames;
} Game;

static Game g;
static Recorder g_recorder;

/* Helpers */
static bool in_corral(float x, float z, float pad) {
    return fabsf(x - CORRAL_CX) < (CORRAL_HX + pad) && fabsf(z - CORRAL_CZ) < (CORRAL_HZ + pad);
}

static bool in_pond(float x, float z) {
    return hypotf(x - POND_CX, z - POND_CZ) < POND_RADIUS * 0.96f;
}

static float ground_y_at(float x, float z) {
    float th = terrain_h(x, z);
    return (in_pond(x, z) && th < WATER_Y) ? WATER_Y : th;
}

static float current_net_radius(void) { return 2.25f + g.upg_net * 0.65f; }
static float current_throw_range(void) { return 10.5f + g.upg_weight * 2.8f; }
static int   upgrade_cost(int lvl) { return 5 + lvl * 6; }

static void spawn_popup(V3 p, const char *txt, float r, float gr, float b) {
    for (int i = 0; i < MAX_POPUPS; ++i) {
        if (!g.popups[i].active) {
            g.popups[i].active = true;
            g.popups[i].pos = p;
            g.popups[i].life = 1.4f;
            g.popups[i].max_life = 1.4f;
            g.popups[i].color[0] = r; g.popups[i].color[1] = gr; g.popups[i].color[2] = b;
            snprintf(g.popups[i].text, sizeof(g.popups[i].text), "%s", txt);
            return;
        }
    }
}

static void spawn_burst(V3 p, float r, float gr, float b, int n, float spd) {
    int made = 0;
    for (int i = 0; i < MAX_PARTICLES && made < n; ++i) {
        if (!g.parts[i].active) {
            Particle *pt = &g.parts[i];
            pt->active = true;
            pt->pos = p;
            float a = rng_r(0, PI_F * 2.0f);
            float e = rng_r(0.2f, 1.0f) * spd;
            pt->vel = v3(cosf(a) * e, rng_r(1.5f, 4.6f), sinf(a) * e);
            pt->life = rng_r(0.45f, 0.95f);
            pt->max_life = pt->life;
            pt->size = rng_r(0.08f, 0.22f);
            pt->color[0] = r; pt->color[1] = gr; pt->color[2] = b;
            made++;
        }
    }
}

static void spawn_slime(SlimeType type, V3 p, bool ranched) {
    for (int i = 0; i < MAX_SLIMES; ++i) {
        if (!g.slimes[i].active) {
            Slime *s = &g.slimes[i];
            memset(s, 0, sizeof(*s));
            s->active = true;
            s->type = type;
            s->ranched = ranched;
            s->pos = p;
            s->yaw = rng_r(0, PI_F * 2.0f);
            s->hop_timer = rng_r(0.5f, 2.2f);
            s->wobble_seed = rng_r(0, 100.0f);
            s->squash = 0.22f;
            return;
        }
    }
}

static void spawn_gem(V3 p, SlimeType type) {
    for (int i = 0; i < MAX_GEMS; ++i) {
        if (!g.gems_world[i].active) {
            DewGem *dg = &g.gems_world[i];
            dg->active = true;
            dg->pos = v3(p.x, p.y + 0.55f, p.z);
            float a = rng_r(0, PI_F * 2.0f);
            dg->vel = v3(cosf(a) * 2.2f, 4.5f, sinf(a) * 2.2f);
            dg->value = kSlimeValues[type];
            dg->age = 0.0f;
            dg->color[0] = kSlimeColors[type][0];
            dg->color[1] = kSlimeColors[type][1];
            dg->color[2] = kSlimeColors[type][2];
            return;
        }
    }
}

static void init_world(void) {
    memset(&g, 0, sizeof(g));
    g.day_phase = 0.22f; /* crisp bright golden morning! */
    g.pos = v3(-3.0f, terrain_h(-3.0f, 3.0f) + 1.65f, 4.0f);
    g.yaw = 0.35f;
    g.pitch = -0.10f;
    g.berries = 6;
    g.jar_cap = 6;
    g.first_mouse = true;

    /* Starter wild slimes across Meadow & Mossy Pond */
    for (int i = 0; i < 6; ++i) {
        float x = rng_r(-18.0f, 10.0f), z = rng_r(4.0f, 22.0f);
        if (in_pond(x, z)) x -= 10.0f;
        spawn_slime(SLIME_DEW, v3(x, terrain_h(x, z), z), false);
    }
    for (int i = 0; i < 4; ++i) {
        float x = rng_r(-24.0f, -6.0f), z = rng_r(8.0f, 26.0f);
        spawn_slime(SLIME_HONEY, v3(x, terrain_h(x, z), z), false);
    }
    for (int i = 0; i < 5; ++i) {
        float a = i * (PI_F * 2.0f / 5.0f) + 0.3f;
        float r = rng_r(2.0f, 7.8f);
        float x = POND_CX + cosf(a) * r, z = POND_CZ + sinf(a) * r;
        spawn_slime(SLIME_BUBBLE, v3(x, WATER_Y, z), false);
    }
    /* One friendly starter Dew Slime already smiling in the corral! */
    spawn_slime(SLIME_DEW, v3(CORRAL_CX - 1.5f, 0.0f, CORRAL_CZ), true);
    spawn_slime(SLIME_HONEY, v3(CORRAL_CX + 1.8f, 0.0f, CORRAL_CZ + 0.8f), true);

    /* Lush perimeter ring of Ghibli Oak trees */
    int ti = 0;
    for (int i = 0; i < MAX_TREES; ++i) {
        float a = (float)i / MAX_TREES * PI_F * 2.0f + rng_r(-0.08f, 0.08f);
        float r = (i < 16) ? rng_r(27.0f, 36.0f) : rng_r(19.0f, 26.0f);
        float x = cosf(a) * r, z = sinf(a) * r;
        if (in_corral(x, z, 5.0f) || hypotf(x - POND_CX, z - POND_CZ) < POND_RADIUS + 3.2f ||
            hypotf(x - COTTAGE_X, z - COTTAGE_Z) < 6.5f || hypotf(x - SHRINE_X, z - SHRINE_Z) < 4.5f) {
            x *= 1.35f; z *= 1.35f;
        }
        g.trees[ti++] = (Prop){ v3(x, terrain_h(x, z) - 0.15f, z), rng_r(0, 6.28f), rng_r(0.82f, 1.38f), {1,1,1} };
    }

    /* Mossy boulders framing pond & hills */
    for (int i = 0; i < MAX_BOULDERS; ++i) {
        float x, z;
        if (i < 8) {
            float a = i * 0.82f + 0.4f;
            float r = POND_RADIUS + rng_r(0.6f, 2.5f);
            x = POND_CX + cosf(a) * r; z = POND_CZ + sinf(a) * r;
        } else {
            x = rng_r(-28.0f, 28.0f); z = rng_r(-26.0f, 28.0f);
            if (in_corral(x, z, 4.0f) || in_pond(x, z)) x += 18.0f;
        }
        g.boulders[i] = (Prop){ v3(x, terrain_h(x, z) - 0.12f, z), rng_r(0, 6.28f), rng_r(0.70f, 1.45f), {1,1,1} };
    }

    /* Berry bushes around ranch & meadow */
    float bx[MAX_BUSHES] = { -11.5f, -9.8f, 6.8f, 8.6f, -18.0f, -6.5f, 1.5f, 13.0f, -15.5f, 22.0f };
    float bz[MAX_BUSHES] = { -13.0f, -16.5f, -10.5f, -6.5f, 4.0f, 15.0f, 18.0f, -2.5f, 14.0f, 23.0f };
    for (int i = 0; i < MAX_BUSHES; ++i) {
        g.bushes[i] = (Prop){ v3(bx[i], terrain_h(bx[i], bz[i]) - 0.05f, bz[i]), rng_r(0, 6.28f), rng_r(0.9f, 1.25f), {1,1,1} };
    }

    /* Pond Lily Pads with pink lotus flowers */
    for (int i = 0; i < MAX_LILIES; ++i) {
        float a = i * (PI_F * 2.0f / MAX_LILIES) + 0.15f;
        float r = rng_r(3.2f, 8.8f);
        g.lilies[i] = (Prop){ v3(POND_CX + cosf(a) * r, WATER_Y + 0.01f, POND_CZ + sinf(a) * r), rng_r(0, 6.28f), rng_r(0.85f, 1.45f), {1,1,1} };
    }

    /* Cozy glowing lantern posts */
    float lx[MAX_LANTERNS] = { CORRAL_CX - 3.6f, CORRAL_CX + 3.6f, SHRINE_X + 2.8f, COTTAGE_X - 3.4f, POND_CX - 11.2f, -10.2f };
    float lz[MAX_LANTERNS] = { CORRAL_CZ + 5.6f, CORRAL_CZ + 5.6f, SHRINE_Z + 1.8f, COTTAGE_Z + 3.2f, POND_CZ - 3.0f, -10.5f };
    float lyaw[MAX_LANTERNS] = { 0.0f, 0.0f, -1.2f, 0.4f, 1.5f, 0.6f };
    for (int i = 0; i < MAX_LANTERNS; ++i) {
        g.lanterns[i] = (Prop){ v3(lx[i], terrain_h(lx[i], lz[i]), lz[i]), lyaw[i], 1.0f, {1,1,1} };
    }

    /* Cheerful sculpted 3D wildflower trios across the sunlit meadow */
    static const float fcols[4][3] = {
        {1.00f, 0.88f, 0.36f}, {1.00f, 0.66f, 0.78f}, {0.96f, 0.98f, 1.00f}, {0.72f, 0.66f, 1.00f}
    };
    for (int i = 0; i < MAX_FLOWERS; ++i) {
        float x = rng_r(-28.0f, 28.0f), z = rng_r(-22.0f, 28.0f);
        if (in_pond(x, z) || in_corral(x, z, 1.2f)) { x -= 14.0f; z += 7.0f; }
        int c = i & 3;
        g.flowers[i] = (Prop){ v3(x, terrain_h(x, z) - 0.02f, z), rng_r(0, 6.28f), rng_r(0.85f, 1.45f),
                               {fcols[c][0], fcols[c][1], fcols[c][2]} };
    }

    /* Dense swaying Ghibli grass tufts carpeting meadow, banks & hillocks */
    for (int i = 0; i < MAX_GRASS; ++i) {
        float x = rng_r(-32.0f, 32.0f), z = rng_r(-26.0f, 32.0f);
        if (hypotf(x - POND_CX, z - POND_CZ) < POND_RADIUS + 0.3f ||
            hypotf(x - COTTAGE_X, z - COTTAGE_Z) < 4.2f ||
            in_corral(x, z, -0.4f)) {
            float a = rng_r(0, 6.28f), r = rng_r(14.0f, 30.0f);
            x = cosf(a) * r; z = sinf(a) * r;
            if (hypotf(x - POND_CX, z - POND_CZ) < POND_RADIUS + 0.5f) { x = -x; }
        }
        g.grass[i] = (Prop){ v3(x, terrain_h(x, z) - 0.06f, z), rng_r(0, 6.28f), rng_r(0.75f, 1.55f), {1,1,1} };
    }

    /* Layered cedar/pine trees crowning the outer valley slopes */
    for (int i = 0; i < MAX_PINES; ++i) {
        float a = (float)i / MAX_PINES * PI_F * 2.0f + 0.16f + rng_r(-0.08f, 0.08f);
        float r = rng_r(31.0f, 41.0f);
        float x = cosf(a) * r, z = sinf(a) * r;
        g.pines[i] = (Prop){ v3(x, terrain_h(x, z) - 0.25f, z), rng_r(0, 6.28f), rng_r(0.95f, 1.55f), {1,1,1} };
    }

    /* Spotted woodland toadstools tucked around oaks, boulders & shrine */
    for (int i = 0; i < MAX_MUSHROOMS; ++i) {
        float x, z;
        if (i < 16) {
            Prop *t = &g.trees[i % MAX_TREES];
            float a = rng_r(0, 6.28f), r = rng_r(1.2f, 2.8f);
            x = t->pos.x + cosf(a) * r; z = t->pos.z + sinf(a) * r;
        } else {
            float a = rng_r(0, 6.28f), r = rng_r(2.0f, 5.2f);
            x = SHRINE_X + cosf(a) * r; z = SHRINE_Z + sinf(a) * r;
        }
        g.mushrooms[i] = (Prop){ v3(x, terrain_h(x, z) - 0.03f, z), rng_r(0, 6.28f), rng_r(0.85f, 1.65f), {1,1,1} };
    }

    for (int i = 0; i < MAX_FIREFLIES; ++i) g.firefly_seed[i] = rng_r(0, 1000.0f);
    for (int i = 0; i < MAX_BUTTERFLIES; ++i) g.bfly_seed[i] = rng_r(0, 1000.0f);
    for (int i = 0; i < MAX_BIRDS; ++i) g.bird_seed[i] = rng_r(0, 1000.0f);
}

/* ------------------------------------------------------------------------- */
/* Gameplay Simulation                                                       */
/* ------------------------------------------------------------------------- */

static V3 player_fwd(void) {
    float cp = cosf(g.pitch);
    return v3(sinf(g.yaw) * cp, sinf(g.pitch), -cosf(g.yaw) * cp);
}

static V3 net_hand_world(void) {
    V3 fwd = player_fwd();
    V3 right = v3_norm(v3_cross(fwd, v3(0, 1, 0)));
    V3 up = v3_cross(right, fwd);
    return v3_add(g.pos, v3_add(v3_scale(right, 0.42f), v3_add(v3_scale(up, -0.30f), v3_scale(fwd, 0.68f))));
}

static V3 compute_net_landing(float charge) {
    V3 fwd = v3_norm(v3(sinf(g.yaw), 0.0f, -cosf(g.yaw)));
    float pitch_boost = clampf(1.0f + g.pitch * 0.85f, 0.45f, 1.35f);
    float dist = lerpf(3.2f, current_throw_range(), charge) * pitch_boost;
    float tx = clampf(g.pos.x + fwd.x * dist, -38.0f, 38.0f);
    float tz = clampf(g.pos.z + fwd.z * dist, -38.0f, 38.0f);
    return v3(tx, ground_y_at(tx, tz), tz);
}

static void reel_net(void) {
    if (g.net_state != NET_LANDED) return;
    int caught = 0;
    for (int i = 0; i < MAX_SLIMES; ++i) {
        Slime *s = &g.slimes[i];
        if (!s->active || !s->trapped) continue;
        if (g.jar_count < g.jar_cap) {
            g.jar[g.jar_count++] = s->type;
            g.total_caught++;
            spawn_burst(s->pos, kSlimeColors[s->type][0], kSlimeColors[s->type][1], kSlimeColors[s->type][2], 14, 4.2f);
            s->active = false;
            caught++;
        } else {
            s->trapped = false;
            s->squash = 0.25f;
        }
    }
    if (caught >= 2) {
        char buf[32]; snprintf(buf, sizeof(buf), "MULTI x%d!", caught);
        spawn_popup(v3(g.net_pos.x, g.net_pos.y + 1.5f, g.net_pos.z), buf, 1.0f, 0.90f, 0.32f);
        slime_audio_play(SLIME_SFX_MULTI_CATCH);
    } else if (caught == 1) {
        spawn_popup(v3(g.net_pos.x, g.net_pos.y + 1.4f, g.net_pos.z), "CAUGHT!", 0.56f, 1.0f, 0.78f);
        slime_audio_play(SLIME_SFX_CATCH);
    }
    g.net_state = NET_REELING;
    g.net_timer = 0.26f - g.upg_cord * 0.04f;
    if (g.net_timer < 0.08f) g.net_timer = 0.08f;
    g.net_trapped_cnt = 0;
}

static void toss_berry(void) {
    if (g.berries <= 0) {
        spawn_popup(v3_add(g.pos, v3_scale(player_fwd(), 2.0f)), "NO BERRIES!", 1.0f, 0.45f, 0.50f);
        return;
    }
    for (int i = 0; i < MAX_BERRIES; ++i) {
        if (!g.berries_world[i].active) {
            V3 fwd = player_fwd();
            g.berries--;
            g.berries_world[i] = (Berry){
                .active = true,
                .pos = v3_add(g.pos, v3_scale(fwd, 0.7f)),
                .vel = v3_add(v3_scale(fwd, 11.5f), v3(0, 3.6f, 0)),
                .age = 0.0f,
            };
            g.hand_swing = 0.6f;
            slime_audio_play(SLIME_SFX_BERRY);
            return;
        }
    }
}

static void release_slime(void) {
    if (g.jar_count <= 0) return;
    SlimeType t = g.jar[--g.jar_count];
    V3 fwd = v3_norm(v3(sinf(g.yaw), 0, -cosf(g.yaw)));
    V3 sp = v3_add(g.pos, v3_scale(fwd, 2.2f));
    sp.y = ground_y_at(sp.x, sp.z) + 0.5f;
    bool ranched = in_corral(sp.x, sp.z, 0.4f);
    spawn_slime(t, sp, ranched);
    spawn_burst(sp, kSlimeColors[t][0], kSlimeColors[t][1], kSlimeColors[t][2], 10, 3.0f);
    spawn_popup(v3(sp.x, sp.y + 1.1f, sp.z), ranched ? "WELCOME HOME!" : "FREE!", 0.96f, 0.92f, 0.55f);
    slime_audio_play(SLIME_SFX_POP_OUT);
    g.hand_swing = 0.7f;
}

static void try_upgrade(int slot) {
    int *lvl = (slot == 1) ? &g.upg_net : (slot == 2) ? &g.upg_weight : (slot == 3) ? &g.upg_cord : &g.upg_glow;
    const char *nm = (slot == 1) ? "WIDER NET!" : (slot == 2) ? "BRASS WEIGHTS!" : (slot == 3) ? "SILK CORD!" : "GLOW TRIM!";
    if (*lvl >= 4) return;
    int cost = upgrade_cost(*lvl);
    if (g.gems < cost) {
        spawn_popup(v3(SHRINE_X, 3.1f, SHRINE_Z), "NEED GEMS!", 1.0f, 0.55f, 0.45f);
        return;
    }
    g.gems -= cost;
    (*lvl)++;
    g.jar_cap = 6 + g.upg_cord * 2;
    if (g.jar_cap > MAX_JAR_CAP) g.jar_cap = MAX_JAR_CAP;
    spawn_burst(v3(SHRINE_X, 2.8f, SHRINE_Z), 0.55f, 1.0f, 0.92f, 24, 5.5f);
    spawn_popup(v3(SHRINE_X, 3.4f, SHRINE_Z), nm, 0.62f, 1.0f, 0.88f);
    slime_audio_play(SLIME_SFX_UPGRADE);
}

static void update_game(Platform *plat, float dt) {
    g.time += dt;
    float day_speed = g.fast_time ? 0.14f : 0.0085f;
    g.day_phase = fmodf(g.day_phase + dt * day_speed, 1.0f);
    /* Dusk ramps smoothly around twilight phase (0.62..0.95) */
    g.dusk = smoothstepf(0.55f, 0.78f, g.day_phase) * (1.0f - smoothstepf(0.88f, 1.0f, g.day_phase));

    /* Sun orbit & Ghibli sky palette */
    float sun_ang = g.day_phase * PI_F * 2.0f;
    g.sun_dir = v3_norm(v3(cosf(sun_ang) * 0.65f, 0.32f + 0.62f * (1.0f - g.dusk * 0.65f), sinf(sun_ang) * 0.48f + 0.2f));
    g.sky_zenith[0]  = lerpf(0.24f, 0.09f, g.dusk);
    g.sky_zenith[1]  = lerpf(0.58f, 0.13f, g.dusk);
    g.sky_zenith[2]  = lerpf(0.95f, 0.34f, g.dusk);
    g.sky_horizon[0] = lerpf(0.82f, 0.68f, g.dusk);
    g.sky_horizon[1] = lerpf(0.92f, 0.36f, g.dusk);
    g.sky_horizon[2] = lerpf(0.98f, 0.48f, g.dusk);

    /* Spawn rare Starlight Slimes near Shrine during dusk or with Glow Trim! */
    int star_cnt = 0;
    for (int i = 0; i < MAX_SLIMES; ++i)
        if (g.slimes[i].active && !g.slimes[i].ranched && g.slimes[i].type == SLIME_STAR) star_cnt++;
    int desired_stars = (g.dusk > 0.35f || g.upg_glow > 0) ? (2 + g.upg_glow) : 0;
    if (star_cnt < desired_stars && rng01() < dt * 0.35f) {
        float a = rng_r(0, 6.28f), r = rng_r(5.0f, 11.0f);
        float sx = SHRINE_X + cosf(a) * r, sz = SHRINE_Z + sinf(a) * r;
        if (!in_corral(sx, sz, 1.0f)) spawn_slime(SLIME_STAR, v3(sx, terrain_h(sx, sz), sz), false);
    }

    MuInputState *in = &plat->input;
    GLFWwindow *win = (GLFWwindow *)plat->window;

    if (mu_input_key_pressed(in, MU_KEY_T)) g.fast_time = !g.fast_time;
    if (mu_input_key_pressed(in, MU_KEY_M)) slime_audio_toggle_mute();
    if (mu_input_key_pressed(in, MU_KEY_TAB)) {
        g.mouse_locked = !g.mouse_locked;
        glfwSetInputMode(win, GLFW_CURSOR, g.mouse_locked ? GLFW_CURSOR_DISABLED : GLFW_CURSOR_NORMAL);
        g.first_mouse = true;
    }
    if (mu_input_mouse_pressed(in, MU_MOUSE_LEFT) && !g.mouse_locked) {
        g.mouse_locked = true;
        glfwSetInputMode(win, GLFW_CURSOR, GLFW_CURSOR_DISABLED);
        g.first_mouse = true;
    }

    /* Smooth first-person mouse look */
    double mx = 0, my = 0;
    glfwGetCursorPos(win, &mx, &my);
    if (g.mouse_locked) {
        if (g.first_mouse) { g.last_mx = mx; g.last_my = my; g.first_mouse = false; }
        float dx = (float)(mx - g.last_mx);
        float dy = (float)(my - g.last_my);
        g.last_mx = mx; g.last_my = my;
        g.yaw   += dx * 0.0024f;
        g.pitch  = clampf(g.pitch - dy * 0.0024f, -1.25f, 1.15f);
    }

    /* Movement */
    float mv_f = (mu_input_key_down(in, MU_KEY_W) || mu_input_key_down(in, MU_KEY_UP) ? 1.0f : 0.0f) -
                 (mu_input_key_down(in, MU_KEY_S) || mu_input_key_down(in, MU_KEY_DOWN) ? 1.0f : 0.0f);
    float mv_r = (mu_input_key_down(in, MU_KEY_D) || mu_input_key_down(in, MU_KEY_RIGHT) ? 1.0f : 0.0f) -
                 (mu_input_key_down(in, MU_KEY_A) || mu_input_key_down(in, MU_KEY_LEFT) ? 1.0f : 0.0f);
    float spd = (mu_input_key_down(in, MU_KEY_LEFT_SHIFT) ? 11.5f : 7.2f);
    V3 wish = v3(sinf(g.yaw) * mv_f + cosf(g.yaw) * mv_r, 0, -cosf(g.yaw) * mv_f + sinf(g.yaw) * mv_r);
    if (v3_len(wish) > 0.01f) { wish = v3_norm(wish); g.bob_phase += dt * spd * 1.45f; }
    g.vel.x = lerpf(g.vel.x, wish.x * spd, fminf(1.0f, dt * 10.0f));
    g.vel.z = lerpf(g.vel.z, wish.z * spd, fminf(1.0f, dt * 10.0f));

    if (mu_input_key_pressed(in, MU_KEY_SPACE) && g.grounded) {
        g.vel.y = 7.4f; g.grounded = false;
    }
    g.vel.y -= 18.5f * dt;
    g.pos = v3_add(g.pos, v3_scale(g.vel, dt));
    g.pos.x = clampf(g.pos.x, -36.0f, 36.0f);
    g.pos.z = clampf(g.pos.z, -36.0f, 36.0f);
    float gy = ground_y_at(g.pos.x, g.pos.z) + 1.65f;
    if (g.pos.y <= gy) { g.pos.y = gy; g.vel.y = 0.0f; g.grounded = true; }
    g.hand_swing = fmaxf(0.0f, g.hand_swing - dt * 2.8f);

    /* Context prompts */
    g.prompt[0] = '\0';
    float d_shrine = hypotf(g.pos.x - SHRINE_X, g.pos.z - SHRINE_Z);
    int near_bush = -1;
    for (int i = 0; i < MAX_BUSHES; ++i)
        if (hypotf(g.pos.x - g.bushes[i].pos.x, g.pos.z - g.bushes[i].pos.z) < 2.8f) { near_bush = i; break; }

    if (g.net_state == NET_LANDED) {
        snprintf(g.prompt, sizeof(g.prompt), g.net_trapped_cnt > 0
            ? "[E / RMB] Reel in %d slime(s)!" : "[E / RMB] Reel net back", g.net_trapped_cnt);
    } else if (d_shrine < 4.5f) {
        snprintf(g.prompt, sizeof(g.prompt), "Shrine: [1]Net(%d) [2]Wt(%d) [3]Cord(%d) [4]Glow(%d)",
                 upgrade_cost(g.upg_net), upgrade_cost(g.upg_weight), upgrade_cost(g.upg_cord), upgrade_cost(g.upg_glow));
        if (mu_input_key_pressed(in, MU_KEY_1)) try_upgrade(1);
        if (mu_input_key_pressed(in, MU_KEY_2)) try_upgrade(2);
        if (mu_input_key_pressed(in, MU_KEY_3)) try_upgrade(3);
        if (mu_input_key_pressed(in, MU_KEY_4)) try_upgrade(4);
    } else if (near_bush >= 0) {
        snprintf(g.prompt, sizeof(g.prompt), "[E] Pick juicy berries");
    } else if (in_corral(g.pos.x, g.pos.z, 2.0f) && g.jar_count > 0) {
        snprintf(g.prompt, sizeof(g.prompt), "[F / RMB] Release slime into Ranch Corral!");
    }

    /* Actions */
    if (mu_input_key_pressed(in, MU_KEY_Q)) toss_berry();
    if (mu_input_key_pressed(in, MU_KEY_F)) release_slime();

    if (mu_input_key_pressed(in, MU_KEY_E)) {
        if (g.net_state == NET_LANDED) reel_net();
        else if (near_bush >= 0) {
            g.berries += 3;
            spawn_popup(v3(g.bushes[near_bush].pos.x, g.bushes[near_bush].pos.y + 1.5f, g.bushes[near_bush].pos.z),
                        "+3 BERRIES!", 1.0f, 0.36f, 0.52f);
            spawn_burst(v3(g.bushes[near_bush].pos.x, g.bushes[near_bush].pos.y + 0.8f, g.bushes[near_bush].pos.z),
                        0.98f, 0.28f, 0.44f, 8, 2.6f);
            slime_audio_play(SLIME_SFX_BERRY);
        } else if (d_shrine < 4.5f) {
            try_upgrade(1);
        }
    }
    if (mu_input_mouse_pressed(in, MU_MOUSE_RIGHT)) {
        if (g.net_state == NET_LANDED) reel_net();
        else release_slime();
    }

    /* Weighted Cast-Net State Machine */
    if (g.net_state == NET_READY && g.mouse_locked && mu_input_mouse_down(in, MU_MOUSE_LEFT)) {
        g.net_state = NET_CHARGING;
        g.net_charge = 0.05f;
    }
    if (g.net_state == NET_CHARGING) {
        g.net_charge = clampf(g.net_charge + dt * 1.15f, 0.0f, 1.0f);
        g.net_target = compute_net_landing(g.net_charge);
        if (!mu_input_mouse_down(in, MU_MOUSE_LEFT)) {
            /* Launch parabolic weighted net! */
            V3 start = net_hand_world();
            float flight_t = lerpf(0.44f, 0.72f, g.net_charge);
            g.net_pos = start;
            g.net_vel = v3(
                (g.net_target.x - start.x) / flight_t,
                (g.net_target.y - start.y + 0.5f * 18.0f * flight_t * flight_t) / flight_t,
                (g.net_target.z - start.z) / flight_t
            );
            g.net_radius = current_net_radius();
            g.net_state = NET_FLYING;
            g.net_timer = flight_t;
            g.hand_swing = 1.0f;
            slime_audio_play(SLIME_SFX_CAST);
        }
    } else if (g.net_state == NET_FLYING) {
        g.net_vel.y -= 18.0f * dt;
        g.net_pos = v3_add(g.net_pos, v3_scale(g.net_vel, dt));
        float gy_n = ground_y_at(g.net_pos.x, g.net_pos.z);
        if (g.net_pos.y <= gy_n + 0.05f) {
            g.net_pos.y = gy_n + 0.02f;
            g.net_state = NET_LANDED;
            g.net_wobble = 1.0f;
            g.net_trapped_cnt = 0;
            bool splash = in_pond(g.net_pos.x, g.net_pos.z);
            slime_audio_play(splash ? SLIME_SFX_SPLASH : SLIME_SFX_NET_LAND);
            spawn_burst(g.net_pos, splash ? 0.55f : 0.94f, splash ? 0.92f : 0.88f, splash ? 1.0f : 0.70f, 12, 3.6f);

            /* Scoop every slime inside the weighted hoop! */
            for (int i = 0; i < MAX_SLIMES; ++i) {
                Slime *s = &g.slimes[i];
                if (!s->active) continue;
                float d = hypotf(s->pos.x - g.net_pos.x, s->pos.z - g.net_pos.z);
                if (d <= g.net_radius + 0.45f) {
                    s->trapped = true;
                    s->ranched = false;
                    s->flash = 1.0f;
                    s->squash = -0.35f;
                    g.net_trapped_cnt++;
                }
            }
            if (g.net_trapped_cnt > 0) {
                slime_audio_play(g.net_trapped_cnt >= 2 ? SLIME_SFX_MULTI_CATCH : SLIME_SFX_CATCH);
            }
        }
    } else if (g.net_state == NET_LANDED) {
        g.net_wobble = fmaxf(0.0f, g.net_wobble - dt * 2.2f);
        /* Auto-scoop when player walks right up to their net */
        if (hypotf(g.pos.x - g.net_pos.x, g.pos.z - g.net_pos.z) < 2.15f) reel_net();
    } else if (g.net_state == NET_REELING) {
        g.net_timer -= dt;
        g.net_pos = v3_add(g.net_pos, v3_scale(v3_sub(net_hand_world(), g.net_pos), fminf(1.0f, dt * 16.0f)));
        if (g.net_timer <= 0.0f) g.net_state = NET_READY;
    }

    /* Berries physics */
    for (int i = 0; i < MAX_BERRIES; ++i) {
        Berry *b = &g.berries_world[i];
        if (!b->active) continue;
        b->age += dt;
        b->vel.y -= 16.0f * dt;
        b->pos = v3_add(b->pos, v3_scale(b->vel, dt));
        float gy_b = ground_y_at(b->pos.x, b->pos.z);
        if (b->pos.y < gy_b + 0.02f) { b->pos.y = gy_b + 0.02f; b->vel.x *= 0.6f; b->vel.z *= 0.6f; b->vel.y *= -0.35f; }
        if (b->age > 26.0f) b->active = false;
    }

    /* Slimes AI, hopping, berry eating & Dew-Gem drops */
    for (int i = 0; i < MAX_SLIMES; ++i) {
        Slime *s = &g.slimes[i];
        if (!s->active) continue;
        s->flash = fmaxf(0.0f, s->flash - dt * 3.0f);
        /* Springy squash-and-stretch oscillator */
        float k = 68.0f, damp = 7.5f;
        s->squash_v += (-k * s->squash - damp * s->squash_v) * dt;
        s->squash += s->squash_v * dt;

        if (s->trapped) {
            s->pos.x = lerpf(s->pos.x, g.net_pos.x, dt * 5.0f);
            s->pos.z = lerpf(s->pos.z, g.net_pos.z, dt * 5.0f);
            s->pos.y = ground_y_at(s->pos.x, s->pos.z);
            continue;
        }

        /* Find nearby tossed berry to lure/feed */
        int target_b = -1;
        float best_d = 9.0f;
        for (int j = 0; j < MAX_BERRIES; ++j) {
            if (!g.berries_world[j].active) continue;
            float d = hypotf(g.berries_world[j].pos.x - s->pos.x, g.berries_world[j].pos.z - s->pos.z);
            if (d < best_d) { best_d = d; target_b = j; }
        }
        if (target_b >= 0 && best_d < 0.95f) {
            g.berries_world[target_b].active = false;
            s->flash = 1.0f;
            s->squash = 0.32f;
            s->vel.y = 4.6f;
            spawn_gem(s->pos, s->type);
            spawn_burst(s->pos, 1.0f, 0.92f, 0.45f, 12, 3.4f);
            slime_audio_play(SLIME_SFX_EAT);
        }

        /* Ranched slimes happily drop passive Dew-Gems periodically */
        if (s->ranched) {
            s->hunger += dt;
            if (s->hunger > 14.0f) {
                s->hunger = 0.0f;
                spawn_gem(s->pos, s->type);
                s->squash = 0.25f;
                slime_audio_play(SLIME_SFX_GEM);
            }
        }

        /* Curious idle slimes peek happily toward the player when nearby! */
        float pd = hypotf(g.pos.x - s->pos.x, g.pos.z - s->pos.z);
        if (target_b < 0 && pd < 7.5f && s->pos.y <= ground_y_at(s->pos.x, s->pos.z) + 0.08f) {
            float want = atan2f(g.pos.x - s->pos.x, g.pos.z - s->pos.z);
            float diff = want - s->yaw;
            while (diff > PI_F) diff -= PI_F * 2.0f;
            while (diff < -PI_F) diff += PI_F * 2.0f;
            s->yaw += diff * fminf(1.0f, dt * 3.8f);
        }

        s->hop_timer -= dt;
        float gy_s = ground_y_at(s->pos.x, s->pos.z);
        if (s->hop_timer <= 0.0f && s->pos.y <= gy_s + 0.06f) {
            s->hop_timer = rng_r(1.1f, 2.8f);
            float tx = s->pos.x, tz = s->pos.z;
            if (target_b >= 0) {
                tx = g.berries_world[target_b].pos.x; tz = g.berries_world[target_b].pos.z;
                s->hop_timer = 0.7f;
            } else if (s->ranched) {
                tx = CORRAL_CX + rng_r(-4.5f, 4.5f); tz = CORRAL_CZ + rng_r(-3.8f, 3.8f);
            } else if (s->type == SLIME_BUBBLE) {
                float a = rng_r(0, 6.28f), r = rng_r(1.5f, 8.2f);
                tx = POND_CX + cosf(a) * r; tz = POND_CZ + sinf(a) * r;
            } else {
                float a = rng_r(0, 6.28f);
                tx = s->pos.x + cosf(a) * 5.0f; tz = s->pos.z + sinf(a) * 5.0f;
            }
            float dx = tx - s->pos.x, dz = tz - s->pos.z;
            s->yaw = atan2f(dx, dz);
            float hs = (target_b >= 0) ? 3.8f : rng_r(2.0f, 3.4f);
            V3 dir = v3_norm(v3(dx, 0, dz));
            s->vel.x = dir.x * hs; s->vel.z = dir.z * hs;
            s->vel.y = rng_r(3.6f, 5.4f);
            s->squash = 0.28f;
            if (v3_len(v3_sub(s->pos, g.pos)) < 12.0f && rng01() < 0.35f) slime_audio_play(SLIME_SFX_BOING);
        }

        s->vel.y -= 13.5f * dt;
        s->pos = v3_add(s->pos, v3_scale(s->vel, dt));
        if (s->ranched) {
            s->pos.x = clampf(s->pos.x, CORRAL_CX - CORRAL_HX + 0.8f, CORRAL_CX + CORRAL_HX - 0.8f);
            s->pos.z = clampf(s->pos.z, CORRAL_CZ - CORRAL_HZ + 0.8f, CORRAL_CZ + CORRAL_HZ - 0.8f);
        } else {
            s->pos.x = clampf(s->pos.x, -30.0f, 30.0f);
            s->pos.z = clampf(s->pos.z, -24.0f, 30.0f);
        }
        gy_s = ground_y_at(s->pos.x, s->pos.z);
        if (s->pos.y <= gy_s) {
            if (s->vel.y < -1.8f) {
                s->squash = -0.26f;
                if (in_pond(s->pos.x, s->pos.z) && v3_len(v3_sub(s->pos, g.pos)) < 18.0f)
                    spawn_burst(s->pos, 0.72f, 0.96f, 1.0f, 5, 2.0f);
            }
            s->pos.y = gy_s; s->vel.x *= 0.72f; s->vel.z *= 0.72f; s->vel.y = 0.0f;
        }
    }

    /* Dew-Gems magnet pickup */
    for (int i = 0; i < MAX_GEMS; ++i) {
        DewGem *dg = &g.gems_world[i];
        if (!dg->active) continue;
        dg->age += dt;
        V3 to_p = v3_sub(g.pos, dg->pos);
        float d = v3_len(to_p);
        if (d < 4.8f) {
            dg->pos = v3_add(dg->pos, v3_scale(v3_norm(to_p), dt * 11.0f));
            if (d < 1.25f) {
                g.gems += dg->value;
                char buf[24]; snprintf(buf, sizeof(buf), "+%d GEM", dg->value);
                spawn_popup(dg->pos, buf, 0.56f, 0.96f, 1.0f);
                slime_audio_play(SLIME_SFX_GEM);
                dg->active = false;
                continue;
            }
        } else {
            dg->vel.y -= 13.0f * dt;
            dg->pos = v3_add(dg->pos, v3_scale(dg->vel, dt));
            float gy_g = ground_y_at(dg->pos.x, dg->pos.z) + 0.25f;
            if (dg->pos.y < gy_g) { dg->pos.y = gy_g; dg->vel.x *= 0.5f; dg->vel.z *= 0.5f; dg->vel.y = 0.0f; }
        }
    }

    /* Particles & 3D Popups */
    for (int i = 0; i < MAX_PARTICLES; ++i) {
        Particle *pt = &g.parts[i];
        if (!pt->active) continue;
        pt->life -= dt;
        pt->vel.y -= 9.5f * dt;
        pt->pos = v3_add(pt->pos, v3_scale(pt->vel, dt));
        if (pt->life <= 0.0f) pt->active = false;
    }
    for (int i = 0; i < MAX_POPUPS; ++i) {
        Popup3D *pp = &g.popups[i];
        if (!pp->active) continue;
        pp->life -= dt;
        pp->pos.y += dt * 1.15f;
        if (pp->life <= 0.0f) pp->active = false;
    }
}

/* ------------------------------------------------------------------------- */
/* Frame Rendering                                                           */
/* ------------------------------------------------------------------------- */

static uint32_t g_op_off[MESH_COUNT], g_op_cnt[MESH_COUNT];
static uint32_t g_sh_off[MESH_COUNT], g_sh_cnt[MESH_COUNT];

typedef struct DrawList {
    SlimeInstance *dst;
    uint32_t count;
    uint32_t cap;
} DrawList;

static SlimeInstance *dl_push(DrawList *dl) {
    if (dl->count >= dl->cap) return NULL;
    return &dl->dst[dl->count++];
}

static void emit_hud_rect(DrawList *dl, float cx, float cy, float w, float h, float r, float gr, float b, float a, float round) {
    SlimeInstance *in = dl_push(dl);
    if (!in) return;
    in->c0[0]=w; in->c0[1]=0; in->c0[2]=0; in->c0[3]=0;
    in->c1[0]=0; in->c1[1]=h; in->c1[2]=0; in->c1[3]=0;
    in->c2[0]=0; in->c2[1]=0; in->c2[2]=1; in->c2[3]=0;
    in->c3[0]=cx; in->c3[1]=cy; in->c3[2]=0; in->c3[3]=1;
    in->tint[0]=r; in->tint[1]=gr; in->tint[2]=b; in->tint[3]=0;
    in->extra[0]=5.0f; in->extra[1]=round; in->extra[2]=0; in->extra[3]=a;
}

static void build_scene_instances(SlimeInstance *insts, uint32_t w, uint32_t h,
                                  uint32_t *out_terrain_idx, uint32_t *out_water_idx,
                                  uint32_t *out_sky_idx, uint32_t *out_decal_off, uint32_t *out_decal_cnt,
                                  uint32_t *out_glow_off, uint32_t *out_glow_cnt,
                                  uint32_t *out_hud_off, uint32_t *out_hud_cnt,
                                  SlugCtx *slug) {
    DrawList dl = { insts, 0, MAX_INSTANCES };
    memset(g_op_cnt, 0, sizeof(g_op_cnt));

    /* Opaque meshes grouped by SlimeMeshId */
    SlimeInstance *tmp = NULL;
    /* Pass 1: Slimes */
    for (int m = 0; m < MESH_COUNT; ++m) {
        g_op_off[m] = dl.count;
        if (m == MESH_SLIME_DEW || m == MESH_SLIME_HONEY || m == MESH_SLIME_BUBBLE || m == MESH_SLIME_STAR) {
            for (int i = 0; i < MAX_SLIMES; ++i) {
                Slime *s = &g.slimes[i];
                if (!s->active || kSlimeMeshes[s->type] != (SlimeMeshId)m) continue;
                tmp = dl_push(&dl); if (!tmp) break;
                float sy = 1.0f + s->squash;
                float sxz = 1.0f / sqrtf(fmaxf(0.45f, sy));
                float sz = (s->type == SLIME_STAR) ? 1.08f : 1.0f;
                inst_trs(tmp, s->pos, s->yaw, 0.0f, v3(sxz * sz, sy * sz, sxz * sz));
                tmp->tint[0]=1; tmp->tint[1]=1; tmp->tint[2]=1; tmp->tint[3]=s->flash;
                tmp->extra[0]=0.0f; tmp->extra[1]=s->wobble_seed;
                tmp->extra[2]=(s->type == SLIME_STAR) ? 0.35f : 0.0f; tmp->extra[3]=1.0f;
            }
        } else if (m == MESH_NET_COILED) {
            /* Held first-person weighted cast-net swaying gently in right hand */
            tmp = dl_push(&dl);
            if (tmp) {
                V3 fwd = player_fwd();
                V3 right = v3_norm(v3_cross(fwd, v3(0, 1, 0)));
                V3 up = v3_cross(right, fwd);
                float bob_x = cosf(g.bob_phase) * 0.018f;
                float bob_y = sinf(g.bob_phase * 2.0f) * 0.018f;
                float charge = (g.net_state == NET_CHARGING) ? g.net_charge : 0.0f;
                V3 hp = v3_add(g.pos, v3_add(v3_scale(right, 0.44f + bob_x + charge * 0.14f),
                        v3_add(v3_scale(up, -0.44f + bob_y + charge * 0.12f - g.hand_swing * 0.18f),
                               v3_scale(fwd, 0.72f - charge * 0.12f))));
                float spin = g.time * 0.5f * charge + g.hand_swing * 0.65f;
                inst_trs(tmp, hp, -g.yaw + 0.5f + spin, -0.25f - charge * 0.55f + g.hand_swing * 0.4f, v3(0.75f, 0.75f, 0.75f));
                tmp->tint[0]=1; tmp->tint[1]=1; tmp->tint[2]=1; tmp->tint[3]=0;
                tmp->extra[0]=0.0f; tmp->extra[1]=0.0f; tmp->extra[2]=0.0f; tmp->extra[3]=1.0f;
            }
        } else if (m == MESH_NET_OPEN) {
            if (g.net_state == NET_FLYING || g.net_state == NET_LANDED || g.net_state == NET_REELING) {
                tmp = dl_push(&dl);
                if (tmp) {
                    float open_t = (g.net_state == NET_FLYING) ? 0.85f :
                                   (g.net_state == NET_REELING ? 0.42f : 1.0f);
                    float r_sc = (g.net_radius / 1.20f) * open_t;
                    float wob = sinf(g.time * 12.0f) * 0.10f * g.net_wobble;
                    float h_sc = (g.net_trapped_cnt > 0 && g.net_state == NET_LANDED) ? 1.28f : 0.92f;
                    inst_trs(tmp, g.net_pos, g.time * (g.net_state == NET_FLYING ? 3.5f : 0.0f), 0.0f,
                             v3(r_sc + wob, h_sc - wob * 0.5f, r_sc - wob));
                    tmp->tint[0]=1; tmp->tint[1]=1; tmp->tint[2]=1; tmp->tint[3]=0;
                    tmp->extra[0]=0.0f; tmp->extra[1]=0.0f; tmp->extra[2]=g.upg_glow * 0.25f; tmp->extra[3]=1.0f;
                }
            }
        } else if (m == MESH_BERRY) {
            for (int i = 0; i < MAX_BERRIES; ++i) {
                if (!g.berries_world[i].active) continue;
                tmp = dl_push(&dl); if (!tmp) break;
                inst_trs(tmp, g.berries_world[i].pos, g.time * 2.0f + i, 0.0f, v3(1, 1, 1));
                tmp->tint[0]=1; tmp->tint[1]=1; tmp->tint[2]=1; tmp->tint[3]=0;
                tmp->extra[0]=0; tmp->extra[1]=0; tmp->extra[2]=0; tmp->extra[3]=1;
            }
        } else if (m == MESH_DEW_GEM) {
            for (int i = 0; i < MAX_GEMS; ++i) {
                DewGem *dg = &g.gems_world[i];
                if (!dg->active) continue;
                tmp = dl_push(&dl); if (!tmp) break;
                float bob = sinf(g.time * 3.8f + i) * 0.12f;
                inst_trs(tmp, v3(dg->pos.x, dg->pos.y + bob, dg->pos.z), g.time * 2.6f + i, 0.0f, v3(1.1f, 1.1f, 1.1f));
                tmp->tint[0]=dg->color[0]; tmp->tint[1]=dg->color[1]; tmp->tint[2]=dg->color[2]; tmp->tint[3]=0;
                tmp->extra[0]=0; tmp->extra[1]=0; tmp->extra[2]=0.65f; tmp->extra[3]=1;
            }
        } else if (m == MESH_TREE_OAK) {
            for (int i = 0; i < MAX_TREES; ++i) {
                tmp = dl_push(&dl); if (!tmp) break;
                inst_trs(tmp, g.trees[i].pos, g.trees[i].yaw, 0.0f, v3(g.trees[i].scale, g.trees[i].scale, g.trees[i].scale));
                tmp->tint[0]=1; tmp->tint[1]=1; tmp->tint[2]=1; tmp->tint[3]=0;
                tmp->extra[0]=0; tmp->extra[1]=0; tmp->extra[2]=0; tmp->extra[3]=1;
            }
        } else if (m == MESH_BOULDER) {
            for (int i = 0; i < MAX_BOULDERS; ++i) {
                tmp = dl_push(&dl); if (!tmp) break;
                inst_trs(tmp, g.boulders[i].pos, g.boulders[i].yaw, 0.0f, v3(g.boulders[i].scale, g.boulders[i].scale, g.boulders[i].scale));
                tmp->tint[0]=1; tmp->tint[1]=1; tmp->tint[2]=1; tmp->tint[3]=0;
                tmp->extra[0]=0; tmp->extra[1]=0; tmp->extra[2]=0; tmp->extra[3]=1;
            }
        } else if (m == MESH_BUSH_BERRY) {
            for (int i = 0; i < MAX_BUSHES; ++i) {
                tmp = dl_push(&dl); if (!tmp) break;
                inst_trs(tmp, g.bushes[i].pos, g.bushes[i].yaw, 0.0f, v3(g.bushes[i].scale, g.bushes[i].scale, g.bushes[i].scale));
                tmp->tint[0]=1; tmp->tint[1]=1; tmp->tint[2]=1; tmp->tint[3]=0;
                tmp->extra[0]=0; tmp->extra[1]=0; tmp->extra[2]=0; tmp->extra[3]=1;
            }
        } else if (m == MESH_FENCE) {
            /* Corral fences (with a wide cozy open front gate!) */
            static const float fx[] = { -4.5f, -1.5f, 1.5f, -9.0f, -9.0f, -9.0f, 3.0f, 3.0f, 3.0f, -7.5f, 1.5f };
            static const float fz[] = { -14.0f, -14.0f, -14.0f, -12.5f, -9.5f, -6.5f, -12.5f, -9.5f, -6.5f, -4.0f, -4.0f };
            static const float fy[] = { 0, 0, 0, PI_F*0.5f, PI_F*0.5f, PI_F*0.5f, PI_F*0.5f, PI_F*0.5f, PI_F*0.5f, 0, 0 };
            for (size_t i = 0; i < sizeof(fx)/sizeof(fx[0]); ++i) {
                tmp = dl_push(&dl); if (!tmp) break;
                inst_trs(tmp, v3(fx[i], terrain_h(fx[i], fz[i]) - 0.05f, fz[i]), fy[i], 0.0f, v3(1, 1, 1));
                tmp->tint[0]=1; tmp->tint[1]=1; tmp->tint[2]=1; tmp->tint[3]=0;
                tmp->extra[0]=0; tmp->extra[1]=0; tmp->extra[2]=0; tmp->extra[3]=1;
            }
        } else if (m == MESH_COTTAGE) {
            tmp = dl_push(&dl);
            if (tmp) {
                inst_trs(tmp, v3(COTTAGE_X, terrain_h(COTTAGE_X, COTTAGE_Z) - 0.1f, COTTAGE_Z), 0.25f, 0.0f, v3(1.18f, 1.18f, 1.18f));
                tmp->tint[0]=1; tmp->tint[1]=1; tmp->tint[2]=1; tmp->tint[3]=0;
                tmp->extra[0]=0; tmp->extra[1]=0; tmp->extra[2]=0; tmp->extra[3]=1;
            }
        } else if (m == MESH_LANTERN) {
            for (int i = 0; i < MAX_LANTERNS; ++i) {
                tmp = dl_push(&dl); if (!tmp) break;
                inst_trs(tmp, g.lanterns[i].pos, g.lanterns[i].yaw, 0.0f, v3(1, 1, 1));
                tmp->tint[0]=1; tmp->tint[1]=1; tmp->tint[2]=1; tmp->tint[3]=0;
                tmp->extra[0]=0; tmp->extra[1]=0; tmp->extra[2]=0; tmp->extra[3]=1;
            }
        } else if (m == MESH_LILY_PAD) {
            for (int i = 0; i < MAX_LILIES; ++i) {
                tmp = dl_push(&dl); if (!tmp) break;
                float bob = sinf(g.time * 1.4f + i) * 0.025f;
                inst_trs(tmp, v3(g.lilies[i].pos.x, g.lilies[i].pos.y + bob, g.lilies[i].pos.z), g.lilies[i].yaw, 0.0f,
                         v3(g.lilies[i].scale, g.lilies[i].scale, g.lilies[i].scale));
                tmp->tint[0]=1; tmp->tint[1]=1; tmp->tint[2]=1; tmp->tint[3]=0;
                tmp->extra[0]=0; tmp->extra[1]=0; tmp->extra[2]=0; tmp->extra[3]=1;
            }
        } else if (m == MESH_SHRINE) {
            tmp = dl_push(&dl);
            if (tmp) {
                inst_trs(tmp, v3(SHRINE_X, terrain_h(SHRINE_X, SHRINE_Z) - 0.05f, SHRINE_Z), 0.7f, 0.0f, v3(1.15f, 1.15f, 1.15f));
                tmp->tint[0]=1; tmp->tint[1]=1; tmp->tint[2]=1; tmp->tint[3]=0;
                tmp->extra[0]=0; tmp->extra[1]=0; tmp->extra[2]=0; tmp->extra[3]=1;
            }
        } else if (m == MESH_ARCH_GATE) {
            /* Welcoming timber archway gate over the front corral entrance! */
            tmp = dl_push(&dl);
            if (tmp) {
                inst_trs(tmp, v3(CORRAL_CX, terrain_h(CORRAL_CX, -4.0f) - 0.06f, -4.0f), 0.0f, 0.0f, v3(1.55f, 1.15f, 1.15f));
                tmp->tint[0]=1; tmp->tint[1]=1; tmp->tint[2]=1; tmp->tint[3]=0;
                tmp->extra[0]=0; tmp->extra[1]=0; tmp->extra[2]=0; tmp->extra[3]=1;
            }
        } else if (m == MESH_GRASS_TUFT) {
            for (int i = 0; i < MAX_GRASS; ++i) {
                tmp = dl_push(&dl); if (!tmp) break;
                inst_trs(tmp, g.grass[i].pos, g.grass[i].yaw, 0.0f, v3(g.grass[i].scale, g.grass[i].scale * 0.92f, g.grass[i].scale));
                tmp->tint[0]=1; tmp->tint[1]=1; tmp->tint[2]=1; tmp->tint[3]=0;
                tmp->extra[0]=0; tmp->extra[1]=0; tmp->extra[2]=0; tmp->extra[3]=1;
            }
        } else if (m == MESH_FLOWERS) {
            for (int i = 0; i < MAX_FLOWERS; ++i) {
                tmp = dl_push(&dl); if (!tmp) break;
                inst_trs(tmp, g.flowers[i].pos, g.flowers[i].yaw, 0.0f, v3(g.flowers[i].scale, g.flowers[i].scale, g.flowers[i].scale));
                tmp->tint[0]=1; tmp->tint[1]=1; tmp->tint[2]=1; tmp->tint[3]=0;
                tmp->extra[0]=0; tmp->extra[1]=0; tmp->extra[2]=0; tmp->extra[3]=1;
            }
        } else if (m == MESH_MUSHROOMS) {
            for (int i = 0; i < MAX_MUSHROOMS; ++i) {
                tmp = dl_push(&dl); if (!tmp) break;
                inst_trs(tmp, g.mushrooms[i].pos, g.mushrooms[i].yaw, 0.0f, v3(g.mushrooms[i].scale, g.mushrooms[i].scale, g.mushrooms[i].scale));
                tmp->tint[0]=1; tmp->tint[1]=1; tmp->tint[2]=1; tmp->tint[3]=0;
                tmp->extra[0]=0; tmp->extra[1]=0; tmp->extra[2]=0; tmp->extra[3]=1;
            }
        } else if (m == MESH_PINE_TREE) {
            for (int i = 0; i < MAX_PINES; ++i) {
                tmp = dl_push(&dl); if (!tmp) break;
                inst_trs(tmp, g.pines[i].pos, g.pines[i].yaw, 0.0f, v3(g.pines[i].scale, g.pines[i].scale, g.pines[i].scale));
                tmp->tint[0]=1; tmp->tint[1]=1; tmp->tint[2]=1; tmp->tint[3]=0;
                tmp->extra[0]=0; tmp->extra[1]=0; tmp->extra[2]=0; tmp->extra[3]=1;
            }
        }
        g_op_cnt[m] = dl.count - g_op_off[m];
    }

    /* Shadow casters subset = all opaque meshes except held net & tiny grass/flowers */
    memcpy(g_sh_off, g_op_off, sizeof(g_op_off));
    memcpy(g_sh_cnt, g_op_cnt, sizeof(g_op_cnt));
    g_sh_cnt[MESH_NET_COILED] = 0;
    g_sh_cnt[MESH_GRASS_TUFT] = 0;
    g_sh_cnt[MESH_FLOWERS]    = 0;

    /* Terrain instance */
    *out_terrain_idx = dl.count;
    tmp = dl_push(&dl);
    if (tmp) {
        inst_trs(tmp, v3(0, 0, 0), 0.0f, 0.0f, v3(1, 1, 1));
        tmp->tint[0]=1; tmp->tint[1]=1; tmp->tint[2]=1; tmp->tint[3]=0;
        tmp->extra[0]=1.0f; tmp->extra[1]=0; tmp->extra[2]=0; tmp->extra[3]=1.0f;
    }

    /* Sky dome instance (big sphere centered on camera) */
    *out_sky_idx = dl.count;
    tmp = dl_push(&dl);
    if (tmp) {
        inst_trs(tmp, v3(g.pos.x, g.pos.y - 80.0f, g.pos.z), 0.0f, 0.0f, v3(160.0f, 160.0f, 160.0f));
        tmp->tint[0]=1; tmp->tint[1]=1; tmp->tint[2]=1; tmp->tint[3]=0;
        tmp->extra[0]=4.0f; tmp->extra[1]=0; tmp->extra[2]=0; tmp->extra[3]=1.0f;
    }

    /* Pond water sheet instance (alpha pass) */
    *out_water_idx = dl.count;
    tmp = dl_push(&dl);
    if (tmp) {
        inst_trs(tmp, v3(0, 0, 0), 0.0f, 0.0f, v3(1, 1, 1));
        tmp->tint[0]=0.2f; tmp->tint[1]=0.8f; tmp->tint[2]=0.9f; tmp->tint[3]=0;
        tmp->extra[0]=2.0f; tmp->extra[1]=0; tmp->extra[2]=0; tmp->extra[3]=0.88f;
    }

    /* Decals: contact shadows + glowing cast-net target ring! */
    *out_decal_off = dl.count;
    for (int i = 0; i < MAX_SLIMES; ++i) {
        Slime *s = &g.slimes[i];
        if (!s->active) continue;
        tmp = dl_push(&dl); if (!tmp) break;
        float gy = ground_y_at(s->pos.x, s->pos.z) + 0.03f;
        float h_sc = clampf(1.0f - (s->pos.y - gy) * 0.14f, 0.35f, 1.0f);
        inst_trs(tmp, v3(s->pos.x, gy, s->pos.z), 0.0f, -PI_F * 0.5f, v3(1.15f * h_sc, 1.15f * h_sc, 1.0f));
        tmp->tint[0]=0; tmp->tint[1]=0; tmp->tint[2]=0; tmp->tint[3]=0;
        tmp->extra[0]=3.0f; tmp->extra[1]=0.0f; tmp->extra[2]=0; tmp->extra[3]=0.45f * h_sc;
    }
    if (g.net_state == NET_CHARGING) {
        tmp = dl_push(&dl);
        if (tmp) {
            float rad = current_net_radius();
            inst_trs(tmp, v3(g.net_target.x, g.net_target.y + 0.06f, g.net_target.z), 0.0f, -PI_F * 0.5f,
                     v3(rad * 2.0f, rad * 2.0f, 1.0f));
            tmp->tint[0]=0.56f; tmp->tint[1]=1.0f; tmp->tint[2]=0.86f; tmp->tint[3]=0;
            tmp->extra[0]=3.0f; tmp->extra[1]=1.0f; tmp->extra[2]=0.8f; tmp->extra[3]=0.92f;
        }
    }
    *out_decal_cnt = dl.count - *out_decal_off;

    /* Unlit glowing/living elements: butterflies, birds, chimney smoke, tether, aim arc, particles, fireflies */
    *out_glow_off = dl.count;
    /* Fluttering colorful butterflies drifting across wildflowers & bushes! */
    static const float bcols[4][3] = {
        {1.00f, 0.60f, 0.80f}, {0.58f, 0.90f, 1.00f}, {1.00f, 0.88f, 0.36f}, {0.82f, 0.68f, 1.00f}
    };
    for (int i = 0; i < MAX_BUTTERFLIES; ++i) {
        float s = g.bfly_seed[i];
        float bx = sinf(s * 0.91f + g.time * 0.38f) * 18.0f + cosf(g.time * 0.95f + s) * 2.5f;
        float bz = cosf(s * 1.17f + g.time * 0.31f) * 18.0f + sinf(g.time * 0.85f + s) * 2.5f;
        float by = ground_y_at(bx, bz) + 1.25f + sinf(g.time * 2.6f + s) * 0.55f;
        float yaw = atan2f(cosf(s * 0.91f + g.time * 0.38f), -sinf(s * 1.17f + g.time * 0.31f));
        float flap = sinf(g.time * 16.0f + s) * 0.16f + 0.22f;
        const float *bc = bcols[i & 3];
        tmp = dl_push(&dl); if (!tmp) break;
        inst_trs(tmp, v3(bx + 0.06f * cosf(yaw), by, bz - 0.06f * sinf(yaw)), yaw, 0.0f, v3(0.22f, flap * 0.35f, 0.14f));
        tmp->tint[0]=bc[0]; tmp->tint[1]=bc[1]; tmp->tint[2]=bc[2]; tmp->tint[3]=0;
        tmp->extra[0]=6.0f; tmp->extra[1]=0.0f; tmp->extra[2]=0.28f; tmp->extra[3]=0.94f;
        tmp = dl_push(&dl); if (!tmp) break;
        inst_trs(tmp, v3(bx - 0.06f * cosf(yaw), by, bz + 0.06f * sinf(yaw)), yaw, 0.0f, v3(0.22f, flap * 0.35f, 0.14f));
        tmp->tint[0]=bc[0]; tmp->tint[1]=bc[1]; tmp->tint[2]=bc[2]; tmp->tint[3]=0;
        tmp->extra[0]=6.0f; tmp->extra[1]=0.0f; tmp->extra[2]=0.28f; tmp->extra[3]=0.94f;
    }
    /* High soaring sunlit valley birds gliding lazily above the hills */
    for (int i = 0; i < MAX_BIRDS; ++i) {
        float s = g.bird_seed[i];
        float ang = g.time * (0.14f + 0.03f * (i % 3)) + s;
        float rad = 18.0f + (i % 4) * 5.5f;
        float bx = cosf(ang) * rad;
        float bz = sinf(ang) * rad;
        float by = 14.5f + (i % 3) * 2.8f + sinf(g.time * 0.8f + s) * 1.1f;
        float flap = sinf(g.time * 5.5f + s) * 0.16f;
        tmp = dl_push(&dl); if (!tmp) break;
        inst_trs(tmp, v3(bx, by, bz), -ang, flap, v3(1.15f, 0.09f, 0.28f));
        tmp->tint[0]=0.22f; tmp->tint[1]=0.26f; tmp->tint[2]=0.36f; tmp->tint[3]=0;
        tmp->extra[0]=6.0f; tmp->extra[1]=0.0f; tmp->extra[2]=0.0f; tmp->extra[3]=0.88f;
    }
    /* Cozy curling chimney smoke drifting up from the storybook cottage */
    for (int i = 0; i < 9; ++i) {
        float phase = fmodf(g.time * 0.24f + (float)i / 9.0f, 1.0f);
        float sx = COTTAGE_X + 1.45f + phase * 3.2f + sinf(g.time * 0.9f + i) * 0.45f;
        float sy = terrain_h(COTTAGE_X, COTTAGE_Z) + 6.1f + phase * 7.5f;
        float sz = COTTAGE_Z + 0.75f + phase * 1.4f + cosf(g.time * 0.7f + i) * 0.35f;
        float sz_p = lerpf(0.55f, 2.25f, phase);
        float a = sinf(phase * PI_F) * 0.56f;
        tmp = dl_push(&dl); if (!tmp) break;
        inst_trs(tmp, v3(sx, sy, sz), 0.0f, 0.0f, v3(sz_p, sz_p * 0.82f, sz_p));
        tmp->tint[0]=0.98f; tmp->tint[1]=0.96f; tmp->tint[2]=0.94f; tmp->tint[3]=0;
        tmp->extra[0]=6.0f; tmp->extra[1]=2.0f; tmp->extra[2]=0.0f; tmp->extra[3]=a;
    }
    /* Tether rope linking player hand to deployed cast-net! */
    if (g.net_state == NET_FLYING || g.net_state == NET_LANDED || g.net_state == NET_REELING) {
        tmp = dl_push(&dl);
        if (tmp) {
            V3 a = net_hand_world();
            V3 b = v3(g.net_pos.x, g.net_pos.y + 0.58f, g.net_pos.z);
            inst_beam(tmp, a, b, 0.025f);
            tmp->tint[0]=0.96f; tmp->tint[1]=0.90f; tmp->tint[2]=0.70f; tmp->tint[3]=0;
            tmp->extra[0]=6.0f; tmp->extra[1]=0.0f; tmp->extra[2]=0.25f; tmp->extra[3]=0.95f;
        }
    }
    /* Parabolic aim arc beads while charging */
    if (g.net_state == NET_CHARGING) {
        V3 start = net_hand_world();
        float ft = lerpf(0.44f, 0.72f, g.net_charge);
        V3 v0 = v3(
            (g.net_target.x - start.x) / ft,
            (g.net_target.y - start.y + 0.5f * 18.0f * ft * ft) / ft,
            (g.net_target.z - start.z) / ft
        );
        for (int k = 1; k <= 10; ++k) {
            float t = ft * ((float)k / 11.0f);
            V3 bp = v3(start.x + v0.x * t, start.y + v0.y * t - 9.0f * t * t, start.z + v0.z * t);
            tmp = dl_push(&dl); if (!tmp) break;
            inst_trs(tmp, bp, 0.0f, 0.0f, v3(0.16f, 0.16f, 0.16f));
            tmp->tint[0]=0.68f; tmp->tint[1]=1.0f; tmp->tint[2]=0.88f; tmp->tint[3]=0;
            tmp->extra[0]=6.0f; tmp->extra[1]=1.0f; tmp->extra[2]=0.9f; tmp->extra[3]=0.88f;
        }
    }
    /* Particles */
    for (int i = 0; i < MAX_PARTICLES; ++i) {
        Particle *pt = &g.parts[i];
        if (!pt->active) continue;
        tmp = dl_push(&dl); if (!tmp) break;
        float a = pt->life / pt->max_life;
        float sz = pt->size * (0.5f + 0.5f * a);
        inst_trs(tmp, pt->pos, 0.0f, 0.0f, v3(sz, sz, sz));
        tmp->tint[0]=pt->color[0]; tmp->tint[1]=pt->color[1]; tmp->tint[2]=pt->color[2]; tmp->tint[3]=0;
        tmp->extra[0]=6.0f; tmp->extra[1]=1.0f; tmp->extra[2]=0.8f; tmp->extra[3]=a;
    }
    /* Golden sunlit dandelion pollen by day -> glowing fireflies at dusk! */
    float ff_alpha = lerpf(0.52f, 0.96f, g.dusk);
    for (int i = 0; i < MAX_FIREFLIES; ++i) {
        float s = g.firefly_seed[i];
        float fx = sinf(s * 1.13f + g.time * 0.22f) * 26.0f;
        float fz = cosf(s * 0.77f + g.time * 0.18f) * 26.0f;
        float fy = terrain_h(fx, fz) + 1.15f + sinf(s + g.time * 1.3f) * 0.85f;
        float pulse = 0.55f + 0.45f * sinf(g.time * 3.6f + s);
        tmp = dl_push(&dl); if (!tmp) break;
        float sz = lerpf(0.08f, 0.15f, g.dusk) + 0.05f * pulse;
        inst_trs(tmp, v3(fx, fy, fz), 0.0f, 0.0f, v3(sz, sz, sz));
        tmp->tint[0]=lerpf(1.0f, 1.0f, g.dusk);
        tmp->tint[1]=lerpf(0.98f, 0.90f, g.dusk);
        tmp->tint[2]=lerpf(0.84f, 0.42f, g.dusk);
        tmp->tint[3]=0;
        tmp->extra[0]=6.0f; tmp->extra[1]=1.0f; tmp->extra[2]=lerpf(0.5f, 1.35f, g.dusk); tmp->extra[3]=ff_alpha * pulse;
    }
    *out_glow_cnt = dl.count - *out_glow_off;

    /* 2D Cozy HUD */
    *out_hud_off = dl.count;
    float cx = (float)w * 0.5f, cy = (float)h * 0.5f;
    /* Crisp minimalist reticle */
    emit_hud_rect(&dl, cx, cy, 10, 10, 1, 1, 1, 0.82f, 2.0f);
    emit_hud_rect(&dl, cx, cy, 4, 4, 0.58f, 1.0f, 0.86f, 0.95f, 1.0f);
    /* Top-left cozy status pill */
    emit_hud_rect(&dl, 165, 38, 290, 48, 0.08f, 0.14f, 0.16f, 0.68f, 0.18f);
    /* Bottom-center Slime Jar slots! */
    float slot_w = 34.0f, gap = 8.0f;
    float total_w = g.jar_cap * (slot_w + gap) - gap;
    float start_x = cx - total_w * 0.5f + slot_w * 0.5f;
    emit_hud_rect(&dl, cx, (float)h - 42.0f, total_w + 24.0f, 52.0f, 0.08f, 0.14f, 0.16f, 0.62f, 0.18f);
    for (int i = 0; i < g.jar_cap; ++i) {
        float sx = start_x + i * (slot_w + gap);
        if (i < g.jar_count) {
            const float *sc = kSlimeColors[g.jar[i]];
            emit_hud_rect(&dl, sx, (float)h - 42.0f, 26, 26, sc[0], sc[1], sc[2], 0.95f, 1.0f);
        } else {
            emit_hud_rect(&dl, sx, (float)h - 42.0f, 22, 22, 0.35f, 0.48f, 0.50f, 0.42f, 1.0f);
        }
    }
    /* Recording status pill (top-right, F9 toggles) */
    float rec_x = (float)w - 112.0f;
    emit_hud_rect(&dl, rec_x, 38.0f, 196.0f, 44.0f,
                  g.recording ? 0.34f : 0.08f, g.recording ? 0.10f : 0.14f,
                  g.recording ? 0.12f : 0.16f, 0.68f, 0.18f);
    {
        float blink = 0.55f + 0.45f * sinf(g.time * 6.0f);
        emit_hud_rect(&dl, rec_x - 76.0f, 38.0f, 11.0f, 11.0f, 1.0f, 0.25f, 0.28f,
                      g.recording ? blink : 0.42f, 1.0f);
    }

    /* Charge bar while holding LMB */
    if (g.net_state == NET_CHARGING) {
        emit_hud_rect(&dl, cx, cy + 44, 140, 12, 0.08f, 0.14f, 0.16f, 0.72f, 0.1f);
        float bw = 132.0f * g.net_charge;
        emit_hud_rect(&dl, cx - 66.0f + bw * 0.5f, cy + 44, bw, 7, 0.52f, 1.0f, 0.84f, 0.96f, 0.1f);
    }
    *out_hud_cnt = dl.count - *out_hud_off;

    /* Razor-sharp Slug text HUD + 3D Popups */
    char hud_txt[96];
    snprintf(hud_txt, sizeof(hud_txt), "GEMS %d   BERRIES %d   JAR %d/%d", g.gems, g.berries, g.jar_count, g.jar_cap);
    mu_slug_text_2d(slug, hud_txt, 165, 38, 17.0f, 0, 0.96f, 0.98f, 0.94f, 1.0f, 0.05f, 0.12f, 0.14f, g.time, true);
    {
        char rec_txt[48];
        if (g.recording) {
            snprintf(rec_txt, sizeof(rec_txt), "STOP %02d:%02d (F9)",
                     (int)g.rec_elapsed / 60, (int)g.rec_elapsed % 60);
        } else {
            snprintf(rec_txt, sizeof(rec_txt), "[F9] REC");
        }
        mu_slug_text_2d(slug, rec_txt, rec_x + 10.0f, 38.0f, 15.0f, 0,
                        g.recording ? 1.0f : 0.88f, g.recording ? 0.42f : 0.95f,
                        g.recording ? 0.38f : 0.88f, 1.0f,
                        0.05f, 0.12f, 0.14f, g.time, true);
    }
    if (g.prompt[0]) {
        mu_slug_text_2d(slug, g.prompt, cx, (float)h - 92.0f, 19.0f, 0, 1.0f, 0.95f, 0.66f, 1.0f, 0.06f, 0.10f, 0.12f, g.time, true);
    }
    if (!g.mouse_locked) {
        mu_slug_text_2d(slug, "DEWDROP NET  -  CLICK TO PLAY  (WASD + Hold LMB Cast-Net)", cx, cy - 58.0f, 22.0f, 0,
                        1.0f, 0.98f, 0.86f, 1.0f, 0.06f, 0.16f, 0.18f, g.time, true);
    }
    for (int i = 0; i < MAX_POPUPS; ++i) {
        Popup3D *pp = &g.popups[i];
        if (!pp->active) continue;
        float a = clampf(pp->life / pp->max_life, 0.0f, 1.0f);
        mu_slug_text_3d(slug, pp->text, pp->pos.x, pp->pos.y, pp->pos.z, 0.34f, 0,
                        pp->color[0], pp->color[1], pp->color[2], a, 0.05f, 0.08f, 0.12f, g.time);
    }
    (void)kSlimeNames;
}

/* ------------------------------------------------------------------------- */
/* Main                                                                      */
/* ------------------------------------------------------------------------- */

int main(int argc, char **argv) {
    int max_frames = 0;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) max_frames = atoi(argv[++i]);
    }

    init_world();
    build_world_meshes();
    slime_audio_init();
    recorder_init(&g_recorder, &(RecorderDesc){ .fps = 30u, .quality = 85, .hotkey = MU_KEY_F9 });

    Platform platform = {0};
    if (!init_platform(&platform, &(PlatformDesc){
        .title = "DEWDROP NET — Cozy Slime Ranch", .width = 1280, .height = 720, .resizable = true,
    })) {
        fprintf(stderr, "slime_net: init_platform failed\n");
        return 1;
    }

    Ctx ctx = {0};
    GpuStatus st = init_ctx_platform(&ctx, &platform, &(CtxDesc){ .app_name = "slime_net" });
    if (st != STATUS_OK) { fprintf(stderr, "slime_net: init_ctx failed: %s\n", status_str(st)); shutdown_platform(&platform); return 1; }
    st = create_swapchain(&ctx, &(SwapchainDesc){
        .width = platform.width, .height = platform.height,
        .color_format = FORMAT_UNDEFINED, .present_mode = PRESENT_MODE_FIFO,
    });
    if (st != STATUS_OK) { fprintf(stderr, "slime_net: swapchain failed\n"); shutdown_ctx(&ctx); shutdown_platform(&platform); return 1; }

    Shader shader = create_shader_slang(&ctx, "shaders/slime_net.slang");
    if (!shader.h) { fprintf(stderr, "slime_net: failed to load shaders/slime_net.slang\n"); return 1; }

    Pipeline pipe_shadow = create_pipeline(&ctx, &(PipelineDesc){
        .shader = shader, .num_colors = 0, .depth_format = FORMAT_D32_SFLOAT,
        .topology_class = TOPOLOGY_CLASS_TRIANGLE, .debug_name = "slime_shadow",
    });
    Pipeline pipe_opaque = create_pipeline(&ctx, &(PipelineDesc){
        .shader = shader, .num_colors = 1, .color_formats[0] = ctx.swapchain.cold.format,
        .depth_format = FORMAT_D32_SFLOAT, .blend[0] = blend_preset(BLEND_DISABLED),
        .topology_class = TOPOLOGY_CLASS_TRIANGLE, .debug_name = "slime_opaque",
    });
    Pipeline pipe_alpha = create_pipeline(&ctx, &(PipelineDesc){
        .shader = shader, .num_colors = 1, .color_formats[0] = ctx.swapchain.cold.format,
        .depth_format = FORMAT_D32_SFLOAT, .blend[0] = blend_preset(BLEND_ALPHA),
        .topology_class = TOPOLOGY_CLASS_TRIANGLE, .debug_name = "slime_alpha",
    });

    SlugCtx slug = {0};
    mu_slug_init(&slug, &ctx, ctx.swapchain.cold.format, FORMAT_D32_SFLOAT, "shaders/mu_slug.slang");

    /* Hardware PCF shadow map */
    ImageView shadow_view = {0};
    Image shadow_img = create_image(&ctx, &(ImageDesc){
        .width = SHADOW_MAP_RES, .height = SHADOW_MAP_RES, .format = FORMAT_D32_SFLOAT,
        .usage = IMAGE_USAGE_DEPTH_ATTACHMENT | IMAGE_USAGE_SAMPLED, .debug_name = "slime_shadow_map",
    }, &shadow_view);
    Sampler shadow_samp = create_sampler(&ctx, &(SamplerDesc){
        .linear_filter = true, .repeat = false, .compare_enable = true,
        .compare_op = COMPARE_GREATER, .debug_name = "slime_shadow_samp",
    });
    uint32_t shadow_tex_slot = image_view_srv(&ctx, shadow_view);
    uint32_t shadow_samp_slot = 0u;
    sampler_bind(&ctx, shadow_samp, &shadow_samp_slot);
    bindless_flush(&ctx);

    /* Static GPU mesh buffers (Sculta assets + terrain + pond water) */
    uint64_t vb_bytes = (uint64_t)g_all_vert_cnt * sizeof(SlimeVertex);
    uint64_t ib_bytes = (uint64_t)g_all_idx_cnt * sizeof(uint32_t);
    Buffer vb = create_buffer(&ctx, &(BufferDesc){
        .size_bytes = vb_bytes, .usage = BUFFER_USAGE_SHADER_DEVICE_ADDRESS | BUFFER_USAGE_STORAGE,
        .memory = MEM_HOST_UPLOAD, .debug_name = "slime_verts",
    });
    Buffer ib = create_buffer(&ctx, &(BufferDesc){
        .size_bytes = ib_bytes, .usage = BUFFER_USAGE_SHADER_DEVICE_ADDRESS | BUFFER_USAGE_STORAGE,
        .memory = MEM_HOST_UPLOAD, .debug_name = "slime_indices",
    });
    memcpy(buffer_map(&ctx, vb), g_all_verts, vb_bytes); buffer_unmap(&ctx, vb);
    memcpy(buffer_map(&ctx, ib), g_all_idxs,  ib_bytes); buffer_unmap(&ctx, ib);
    uint64_t vb_addr = buffer_address(&ctx, vb);
    uint64_t ib_addr = buffer_address(&ctx, ib);

    uint64_t inst_slot_bytes = (uint64_t)MAX_INSTANCES * sizeof(SlimeInstance);
    Buffer inst_buf = create_buffer(&ctx, &(BufferDesc){
        .size_bytes = inst_slot_bytes * MU_VK_FRAMES_IN_FLIGHT,
        .usage = BUFFER_USAGE_SHADER_DEVICE_ADDRESS | BUFFER_USAGE_STORAGE,
        .memory = MEM_HOST_UPLOAD, .debug_name = "slime_instances",
    });
    uint8_t *inst_base_ptr  = (uint8_t *)buffer_map(&ctx, inst_buf);
    uint64_t inst_base_addr = buffer_address(&ctx, inst_buf);

    uint32_t depth_w = 0, depth_h = 0;
    Image depth_img = {0};
    ImageView depth_view = {0};
    double prev_t = glfwGetTime();
    int frame_count = 0;

    while (poll_platform(&platform)) {
        if (mu_input_key_pressed(&platform.input, MU_KEY_ESCAPE)) {
            if (g.mouse_locked) {
                g.mouse_locked = false;
                glfwSetInputMode((GLFWwindow *)platform.window, GLFW_CURSOR, GLFW_CURSOR_NORMAL);
            } else break;
        }
        double now = glfwGetTime();
        float dt = (float)clampf((float)(now - prev_t), 0.001f, 0.05f);
        prev_t = now;

        recorder_handle_input(&g_recorder, &ctx, &platform);
        g.recording   = recorder_is_recording(&g_recorder);
        g.rec_elapsed = (float)g_recorder.elapsed;
        update_game(&platform, dt);

        uint32_t w = platform.width, h = platform.height;
        if (w == 0 || h == 0) continue;
        if (w != depth_w || h != depth_h) {
            if (depth_img.h) { destroy_image_view(&ctx, depth_view); destroy_image(&ctx, depth_img); }
            depth_img = create_image(&ctx, &(ImageDesc){
                .width = w, .height = h, .format = FORMAT_D32_SFLOAT,
                .usage = IMAGE_USAGE_DEPTH_ATTACHMENT, .debug_name = "slime_depth",
            }, &depth_view);
            depth_w = w; depth_h = h;
        }

        /* Camera VP */
        V3 fwd = player_fwd();
        V3 target = v3_add(g.pos, fwd);
        float c_view[16], c_proj[16];
        m4_look_at(c_view, g.pos, target, v3(0, 1, 0));
        m4_persp_rz(c_proj, 66.0f * PI_F / 180.0f, (float)w / (float)h, 0.12f);
        m4_mul(g.view_proj, c_proj, c_view);

        /* Sun shadow VP following player gently */
        float l_view[16], l_proj[16], l_vp[16];
        V3 l_focus = v3(g.pos.x, 0.0f, g.pos.z);
        m4_look_at(l_view, v3_add(l_focus, v3_scale(g.sun_dir, 46.0f)), l_focus, v3(0, 1, 0));
        m4_ortho_rz(l_proj, -32.0f, 32.0f, -32.0f, 32.0f, 6.0f, 96.0f);
        m4_mul(l_vp, l_proj, l_view);

        recorder_begin_frame(&g_recorder, &ctx, dt);

        ImageView color_view = {0};
        Cmd *cmd = frame_begin(&ctx, &color_view);
        if (!cmd) continue;
        uint32_t frame_slot = ctx.hot.frame_slot;

        SlimeInstance *insts = (SlimeInstance *)(inst_base_ptr + (uint64_t)frame_slot * inst_slot_bytes);
        uint64_t slot_addr = inst_base_addr + (uint64_t)frame_slot * inst_slot_bytes;
        mu_slug_begin(&slug, frame_slot);

        uint32_t terr_i = 0, water_i = 0, sky_i = 0, dec_off = 0, dec_cnt = 0;
        uint32_t gl_off = 0, gl_cnt = 0, hud_off = 0, hud_cnt = 0;
        build_scene_instances(insts, w, h, &terr_i, &water_i, &sky_i, &dec_off, &dec_cnt, &gl_off, &gl_cnt, &hud_off, &hud_cnt, &slug);

        /* Pass 1: Hardware PCF directional shadow map */
        {
            SlimeFrameUbo s_ubo = {
                .vp0={l_vp[0],l_vp[1],l_vp[2],l_vp[3]}, .vp1={l_vp[4],l_vp[5],l_vp[6],l_vp[7]},
                .vp2={l_vp[8],l_vp[9],l_vp[10],l_vp[11]}, .vp3={l_vp[12],l_vp[13],l_vp[14],l_vp[15]},
                .cam_pos={g.pos.x, g.pos.y, g.pos.z, g.time},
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
                SlimePush pc = { vb_addr, ib_addr, slot_addr + (uint64_t)g_sh_off[m]*sizeof(SlimeInstance), kSlimeMeshInfo[m].first_index, 0 };
                cmd_push_constants(cmd, 0u, &pc, sizeof(pc));
                cmd_draw(cmd, kSlimeMeshInfo[m].index_count, g_sh_cnt[m], 0, 0);
            }
            pass_end(cmd);
            ImageBarrier to_read = {
                .img=shadow_img, .aspect=ASPECT_DEPTH, .src_stage=STAGE_EARLY_FRAGMENT_TESTS|STAGE_LATE_FRAGMENT_TESTS,
                .src_access=ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE, .dst_stage=STAGE_FRAGMENT_SHADER, .dst_access=ACCESS_SHADER_READ,
                .new_layout=LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            };
            cmd_barrier(cmd, &(BarrierDesc){ .images=&to_read, .num_image_barriers=1 });
        }

        /* Pass 2: Main sunlit world + jelly slimes + animated water + sky + HUD + Slug */
        const float *vp = g.view_proj;
        SlimeFrameUbo ubo = {
            .vp0={vp[0],vp[1],vp[2],vp[3]}, .vp1={vp[4],vp[5],vp[6],vp[7]},
            .vp2={vp[8],vp[9],vp[10],vp[11]}, .vp3={vp[12],vp[13],vp[14],vp[15]},
            .lvp0={l_vp[0],l_vp[1],l_vp[2],l_vp[3]}, .lvp1={l_vp[4],l_vp[5],l_vp[6],l_vp[7]},
            .lvp2={l_vp[8],l_vp[9],l_vp[10],l_vp[11]}, .lvp3={l_vp[12],l_vp[13],l_vp[14],l_vp[15]},
            .cam_pos={g.pos.x, g.pos.y, g.pos.z, g.time},
            .sun_dir={g.sun_dir.x, g.sun_dir.y, g.sun_dir.z, g.dusk},
            .resolution={(float)w, (float)h, POND_CX, POND_CZ},
            .shadow_info={(float)shadow_tex_slot, (float)shadow_samp_slot, 1.0f, 1.0f/(float)SHADOW_MAP_RES},
            .sky_zenith={g.sky_zenith[0], g.sky_zenith[1], g.sky_zenith[2], POND_RADIUS},
            .sky_horizon={g.sky_horizon[0], g.sky_horizon[1], g.sky_horizon[2], WATER_Y},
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

        /* Opaque terrain + Sculta assets */
        cmd_bind_pipeline(cmd, pipe_opaque);
        DrawState st_op = { .cull=CULL_BACK, .front_face=FRONT_CCW, .depth_compare=COMPARE_GREATER };
        cmd_set_state(cmd, &st_op);
        {
            SlimePush pc = { vb_addr, ib_addr, slot_addr + (uint64_t)terr_i*sizeof(SlimeInstance), g_terrain_mesh.first_index, 0 };
            cmd_push_constants(cmd, 0u, &pc, sizeof(pc));
            cmd_draw(cmd, g_terrain_mesh.index_count, 1, 0, 0);
        }
        for (int m = 0; m < MESH_COUNT; ++m) {
            if (!g_op_cnt[m]) continue;
            SlimePush pc = { vb_addr, ib_addr, slot_addr + (uint64_t)g_op_off[m]*sizeof(SlimeInstance), kSlimeMeshInfo[m].first_index, 0 };
            cmd_push_constants(cmd, 0u, &pc, sizeof(pc));
            cmd_draw(cmd, kSlimeMeshInfo[m].index_count, g_op_cnt[m], 0, 0);
        }

        /* Sky Dome behind everything */
        {
            DrawState st_sky = { .cull=CULL_NONE, .depth_compare=COMPARE_GREATER, .depth_write_off=1 };
            cmd_set_state(cmd, &st_sky);
            SlimePush pc = { vb_addr, ib_addr, slot_addr + (uint64_t)sky_i*sizeof(SlimeInstance), kSlimeMeshInfo[MESH_SPHERE].first_index, 0 };
            cmd_push_constants(cmd, 0u, &pc, sizeof(pc));
            cmd_draw(cmd, kSlimeMeshInfo[MESH_SPHERE].index_count, 1, 0, 0);
        }

        /* Alpha-blended pond water, decals, glow orbs, rope tether, aim beads */
        cmd_bind_pipeline(cmd, pipe_alpha);
        DrawState st_al = { .cull=CULL_NONE, .front_face=FRONT_CCW, .depth_compare=COMPARE_GREATER, .depth_write_off=1 };
        cmd_set_state(cmd, &st_al);
        {
            SlimePush pc = { vb_addr, ib_addr, slot_addr + (uint64_t)water_i*sizeof(SlimeInstance), g_water_mesh.first_index, 0 };
            cmd_push_constants(cmd, 0u, &pc, sizeof(pc));
            cmd_draw(cmd, g_water_mesh.index_count, 1, 0, 0);
        }
        if (dec_cnt > 0) {
            SlimePush pc = { vb_addr, ib_addr, slot_addr + (uint64_t)dec_off*sizeof(SlimeInstance), kSlimeMeshInfo[MESH_QUAD].first_index, 0 };
            cmd_push_constants(cmd, 0u, &pc, sizeof(pc));
            cmd_draw(cmd, kSlimeMeshInfo[MESH_QUAD].index_count, dec_cnt, 0, 0);
        }
        if (gl_cnt > 0) {
            SlimePush pc = { vb_addr, ib_addr, slot_addr + (uint64_t)gl_off*sizeof(SlimeInstance), kSlimeMeshInfo[MESH_SPHERE].first_index, 0 };
            cmd_push_constants(cmd, 0u, &pc, sizeof(pc));
            cmd_draw(cmd, kSlimeMeshInfo[MESH_SPHERE].index_count, gl_cnt, 0, 0);
        }

        /* 2D HUD */
        if (hud_cnt > 0) {
            DrawState st_hud = { .cull=CULL_NONE, .depth_compare=COMPARE_ALWAYS, .depth_write_off=1 };
            cmd_set_state(cmd, &st_hud);
            SlimePush pc = { vb_addr, ib_addr, slot_addr + (uint64_t)hud_off*sizeof(SlimeInstance), kSlimeMeshInfo[MESH_QUAD].first_index, 0 };
            cmd_push_constants(cmd, 0u, &pc, sizeof(pc));
            cmd_draw(cmd, kSlimeMeshInfo[MESH_QUAD].index_count, hud_cnt, 0, 0);
        }

        /* Razor-sharp Slug GPU Bezier text */
        V3 cr_v = v3_norm(v3_cross(fwd, v3(0, 1, 0)));
        V3 cu_v = v3_cross(cr_v, fwd);
        float cr[3] = { cr_v.x, cr_v.y, cr_v.z };
        float cu[3] = { cu_v.x, cu_v.y, cu_v.z };
        mu_slug_flush(&slug, &ctx, cmd, vp, cr, cu, (float)w, (float)h, g.time);

        pass_end(cmd);
        frame_end(&ctx);
        recorder_end_frame(&g_recorder, &ctx);
        g.recording   = recorder_is_recording(&g_recorder);
        g.rec_elapsed = (float)g_recorder.elapsed;
        g.rec_frames  = g_recorder.frames;

        frame_count++;
        if (max_frames > 0 && frame_count >= max_frames) {
            printf("slime_net: completed %d test frames cleanly (slimes=%d, berries=%d, gems=%d)\n",
                   frame_count, MAX_SLIMES, g.berries, g.gems);
            break;
        }
    }

    recorder_shutdown(&g_recorder);
    buffer_unmap(&ctx, inst_buf);
    ctx_wait_idle(&ctx);
    mu_slug_shutdown(&slug, &ctx);
    if (depth_img.h) { destroy_image_view(&ctx, depth_view); destroy_image(&ctx, depth_img); }
    destroy_image_view(&ctx, shadow_view);
    destroy_image(&ctx, shadow_img);
    sampler_unbind(&ctx, shadow_samp_slot); /* shutdown_ctx reaps shadow_samp after retiring slot */
    destroy_buffer(&ctx, inst_buf);
    destroy_buffer(&ctx, ib);
    destroy_buffer(&ctx, vb);
    destroy_pipeline(&ctx, pipe_alpha);
    destroy_pipeline(&ctx, pipe_opaque);
    destroy_pipeline(&ctx, pipe_shadow);
    destroy_shader(&ctx, shader);
    shutdown_ctx(&ctx);
    shutdown_platform(&platform);
    slime_audio_shutdown();
    free(g_all_verts);
    free(g_all_idxs);
    return 0;
}
