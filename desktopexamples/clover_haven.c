/*
 * CLOVER HAVEN -- Cozy 3D Vegan Animal Sanctuary & Farming Game
 * Built with Sculta 0.5.1 geometry + C11 + Vulkan 1.3 (mu_vk) + Slang + mu_slug.
 *
 * Controls:
 *   WASD / Arrows : Move villager
 *   Shift         : Sprint
 *   Q / Z         : Gently rotate camera left / right (or drag RMB)
 *   E / Space     : Smart interact (talk to animals, plant/water/harvest, open shop, place decor)
 *   1 - 6         : Select seed / buy item / quick-pick hotbar
 *   B             : Toggle Decorate Mode (place/rotate furniture anywhere!)
 *   R             : Rotate furniture preview in Decorate Mode
 *   X             : Pick up nearest placed decor (in Decorate Mode)
 *   G             : Gift held veggie to animal while chatting
 *   F             : Invite animal to follow / stop following while chatting
 *   Tab           : Switch Shop tab (Seeds / Sell / Decor)
 *   T             : Fast-forward Day / Sunset / Night cycle
 *   F5            : Save game (also auto-saves on exit!)
 *   M             : Mute audio
 *   Esc           : Close panel / Exit
 */

#include "../desktop/mu_platform.h"
#include "../desktop/mu_slug.h"
#include "../desktop/mu_vk.h"
#include "clover_assets/clover_audio.h"
#include "clover_assets/clover_meshes.h"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PI_F 3.14159265358979f
#define SAVE_PATH "clover_haven.sav"
#define SAVE_MAGIC 0x434C5631u

/* World constants */
#define WORLD_HALF      42.0f
#define TERRAIN_GRID    84
#define WATER_GRID      28
#define POND_CX         14.0f
#define POND_CZ         6.0f
#define POND_R          7.8f
#define WATER_Y         -0.36f

#define COTTAGE_X       -4.5f
#define COTTAGE_Z       -12.5f
#define SHOP_X          7.5f
#define SHOP_Z          -8.5f
#define BRIDGE_X        14.0f
#define BRIDGE_Z        6.0f

#define FARM_ORIGIN_X   -12.5f
#define FARM_ORIGIN_Z   -1.5f
#define FARM_COLS       4
#define FARM_ROWS       4
#define FARM_STEP       2.35f
#define NUM_PLOTS       (FARM_COLS * FARM_ROWS)

#define NUM_ANIMALS     6
#define NUM_CROPS       6
#define NUM_FURN_TYPES  8
#define MAX_PLACED      48
#define MAX_TREES       26
#define MAX_PINES       18
#define MAX_BLOSSOMS    10
#define MAX_BOULDERS    14
#define MAX_LANTERNS    8
#define MAX_FENCES      18
#define MAX_FLOWERS     64
#define MAX_GRASS       220
#define MAX_BUTTERFLIES 14
#define MAX_FIREFLIES   48
#define MAX_PARTICLES   160
#define MAX_POPUPS      20
#define MAX_INSTANCES   4096u
#define SHADOW_MAP_RES  2048u

/* ------------------------------------------------------------------------- */
/* GPU ABI (matches shaders/clover_haven.slang)                              */
/* ------------------------------------------------------------------------- */

typedef struct CloverInstance {
    float c0[4], c1[4], c2[4], c3[4];
    float tint[4];
    float extra[4]; /* x=mode, y=param, z=emissive, w=alpha */
} CloverInstance;

typedef struct CloverFrameUbo {
    float vp0[4], vp1[4], vp2[4], vp3[4];
    float lvp0[4], lvp1[4], lvp2[4], lvp3[4];
    float cam_pos[4];
    float sun_dir[4];
    float resolution[4];
    float shadow_info[4];
    float sky_zenith[4];
    float sky_horizon[4];
} CloverFrameUbo;

typedef struct CloverPush {
    uint64_t verts_addr;
    uint64_t indices_addr;
    uint64_t instances_addr;
    uint32_t base_index;
    uint32_t pad;
} CloverPush;

/* ------------------------------------------------------------------------- */
/* Math Helpers                                                              */
/* ------------------------------------------------------------------------- */

typedef struct V3 { float x, y, z; } V3;
static inline V3 v3(float x, float y, float z) { return (V3){x, y, z}; }
static inline V3 v3_add(V3 a, V3 b) { return v3(a.x+b.x, a.y+b.y, a.z+b.z); }
static inline V3 v3_sub(V3 a, V3 b) { return v3(a.x-b.x, a.y-b.y, a.z-b.z); }
static inline V3 v3_scale(V3 a, float s) { return v3(a.x*s, a.y*s, a.z*s); }
static inline float v3_dot(V3 a, V3 b) { return a.x*b.x + a.y*b.y + a.z*b.z; }
static inline float v3_len(V3 a) { return sqrtf(v3_dot(a, a)); }
static inline float v3_len2_xz(V3 a, V3 b) { float dx=a.x-b.x, dz=a.z-b.z; return dx*dx+dz*dz; }
static inline V3 v3_cross(V3 a, V3 b) {
    return v3(a.y*b.z - a.z*b.y, a.z*b.x - a.x*b.z, a.x*b.y - a.y*b.x);
}
static inline V3 v3_norm(V3 a) {
    float l = v3_len(a);
    return l > 1e-6f ? v3_scale(a, 1.0f/l) : v3(0,1,0);
}
static inline float clampf(float x, float lo, float hi) { return x < lo ? lo : (x > hi ? hi : x); }
static inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }
static inline float wrap_angle(float a) {
    while (a >  PI_F) a -= 2.0f * PI_F;
    while (a < -PI_F) a += 2.0f * PI_F;
    return a;
}

static void m4_mul(float *out, const float *a, const float *b) {
    float r[16];
    for (int c = 0; c < 4; ++c)
        for (int row = 0; row < 4; ++row)
            r[c*4+row] = a[0*4+row]*b[c*4+0] + a[1*4+row]*b[c*4+1] + a[2*4+row]*b[c*4+2] + a[3*4+row]*b[c*4+3];
    memcpy(out, r, sizeof(r));
}

static void m4_look_at(float *m, V3 eye, V3 target, V3 up) {
    V3 f = v3_norm(v3_sub(target, eye));
    V3 r = v3_norm(v3_cross(f, up));
    V3 u = v3_cross(r, f);
    m[0]=r.x;  m[4]=r.y;  m[8]=r.z;   m[12]=-v3_dot(r, eye);
    m[1]=u.x;  m[5]=u.y;  m[9]=u.z;   m[13]=-v3_dot(u, eye);
    m[2]=-f.x; m[6]=-f.y; m[10]=-f.z; m[14]= v3_dot(f, eye);
    m[3]=0;    m[7]=0;    m[11]=0;    m[15]=1;
}

static void m4_persp_rz(float *m, float fovy, float aspect, float near_p) {
    float f = 1.0f / tanf(fovy * 0.5f);
    memset(m, 0, 64);
    m[0] = f / aspect;
    m[5] = f;
    m[11] = -1.0f;
    m[14] = near_p;
}

static void m4_ortho_rz(float *m, float l, float r, float b, float t, float n, float f) {
    memset(m, 0, 64);
    m[0] = 2.0f / (r - l);
    m[5] = 2.0f / (t - b);
    m[10] = 1.0f / (f - n);
    m[12] = -(r + l) / (r - l);
    m[13] = -(t + b) / (t - b);
    m[14] = f / (f - n);
    m[15] = 1.0f;
}

static uint32_t g_rng = 0x51A7C0FEu;
static float frand01(void) {
    uint32_t x = g_rng;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    g_rng = x;
    return (float)(x & 0xFFFFFFu) / (float)0x1000000u;
}

/* ------------------------------------------------------------------------- */
/* Game Data Definitions                                                     */
/* ------------------------------------------------------------------------- */

typedef struct CropDef {
    const char *name;
    CloverMeshId mesh;
    int seed_cost;
    int sell_price;
    float grow_sec;
    float color[3];
} CropDef;

static const CropDef kCrops[NUM_CROPS] = {
    { "Carrot",     MESH_CROP_CARROT,     10, 28, 16.0f, {0.98f, 0.50f, 0.16f} },
    { "Strawberry", MESH_CROP_STRAWBERRY, 15, 42, 20.0f, {0.95f, 0.24f, 0.30f} },
    { "Pumpkin",    MESH_CROP_PUMPKIN,    25, 70, 28.0f, {0.95f, 0.54f, 0.16f} },
    { "Sunflower",  MESH_CROP_SUNFLOWER,  18, 50, 22.0f, {1.00f, 0.84f, 0.20f} },
    { "Tomato",     MESH_CROP_TOMATO,     20, 55, 24.0f, {0.94f, 0.24f, 0.20f} },
    { "Turnip",     MESH_CROP_TURNIP,     12, 34, 18.0f, {0.72f, 0.42f, 0.82f} },
};

typedef struct FurnDef {
    const char *name;
    CloverMeshId mesh;
    int cost;
    float radius;
} FurnDef;

static const FurnDef kFurn[NUM_FURN_TYPES] = {
    { "Bench",        MESH_BENCH,        45, 1.15f },
    { "Picnic Quilt", MESH_PICNIC,       65, 1.35f },
    { "Planter Box",  MESH_PLANTER,      35, 0.90f },
    { "Lantern",      MESH_LANTERN,      40, 0.50f },
    { "Mailbox",      MESH_MAILBOX,      30, 0.45f },
    { "Signpost",     MESH_SIGNPOST,     25, 0.45f },
    { "Campfire",     MESH_CAMPFIRE,     55, 0.95f },
    { "Blossom Tree", MESH_TREE_BLOSSOM, 50, 0.95f },
};

typedef struct AnimalDef {
    const char *name;
    const char *species;
    CloverMeshId mesh;
    CloverSfx voice;
    int fav_crop;
    const char *lines[3];
    const char *gift_line;
    float home_x, home_z;
} AnimalDef;

static const AnimalDef kAnimalDefs[NUM_ANIMALS] = {
    { "Clover", "Rabbit", MESH_RABBIT, CLOVER_SFX_TALK_RABBIT, 0,
      { "Every bunny is safe and cozy here!", "Fresh carrots make my ears wiggle!", "The blossom petals smell like spring." },
      "OH! Crunchy garden carrots! You're my best friend!", -2.5f, 3.0f },
    { "Mochi", "Cat", MESH_CAT, CLOVER_SFX_TALK_CAT, 1,
      { "Purr... sunny naps on the quilt are the best.", "No fish in the pond need catching today!", "Strawberries smell sweeter than catnip!" },
      "Meow! Sweetest berry ever! Thank you, friend!", 4.5f, -1.5f },
    { "Biscuit", "Dog", MESH_DOG, CLOVER_SFX_TALK_DOG, 2,
      { "Woof! I love guarding our pumpkin patch!", "Want to go on a cozy walk by the bridge?", "Everybody in Clover Haven is family!" },
      "BOOF! A whole pumpkin?! Tail wagging overdrive!", 8.2f, 2.2f },
    { "Maple", "Bear", MESH_BEAR, CLOVER_SFX_TALK_BEAR, 3,
      { "Sunflowers brighten the whole valley.", "I baked berry scones with oat milk today!", "Come warm up by the campfire tonight." },
      "What a radiant sunflower! My heart is so full!", -8.0f, -7.2f },
    { "Pip", "Fox", MESH_FOX, CLOVER_SFX_TALK_FOX, 4,
      { "Those red tomatoes look extra glossy!", "Soft dusk light makes the lanterns sparkle.", "Thanks for keeping this forest peaceful." },
      "Yip-yip! Ripe vine tomatoes! You spoiled me!", 2.2f, -9.2f },
    { "Sprout", "Frog", MESH_FROG, CLOVER_SFX_TALK_FROG, 5,
      { "Ribbit! The pond bridge is my favorite spot!", "Watering crops gives me happy rain vibes.", "Turnips are top-tier cozy snacks!" },
      "Ribbit-hooray! A lovely purple turnip! Thank you!", 10.5f, 10.2f },
};

/* ------------------------------------------------------------------------- */
/* World & Entity Structs                                                    */
/* ------------------------------------------------------------------------- */

typedef struct FarmPlot {
    float x, z;
    int crop;       /* -1 = empty, 0..NUM_CROPS-1 */
    float growth;   /* 0..1 */
    bool watered;
} FarmPlot;

typedef struct Animal {
    V3 pos;
    float yaw;
    float bob_phase;
    float state_t;
    V3 target;
    bool moving;
    bool following;
    int hearts;     /* 1..5 */
    bool gifted_today;
    float happy_t;
    int line_idx;
} Animal;

typedef struct PlacedItem {
    bool active;
    int type;
    float x, z, yaw;
} PlacedItem;

typedef struct Prop {
    float x, z, yaw, scale;
} Prop;

typedef struct Particle {
    bool active;
    V3 pos, vel;
    float life, max_life, size;
    float color[3];
} Particle;

typedef struct Popup3D {
    bool active;
    V3 pos;
    float life, max_life;
    float color[3];
    char text[40];
} Popup3D;

typedef enum UiMode {
    UI_NONE = 0,
    UI_CHAT,
    UI_SHOP,
} UiMode;

typedef struct SaveData {
    uint32_t magic;
    int coins;
    int day;
    float day_time;
    int seeds[NUM_CROPS];
    int harvest[NUM_CROPS];
    int furn_inv[NUM_FURN_TYPES];
    FarmPlot plots[NUM_PLOTS];
    int hearts[NUM_ANIMALS];
    bool gifted[NUM_ANIMALS];
    PlacedItem placed[MAX_PLACED];
} SaveData;

typedef struct GameState {
    V3 player_pos;
    float player_yaw;
    float walk_phase;
    float step_timer;
    float water_anim_t;
    bool moving;

    float cam_yaw;
    V3 cam_pos;
    V3 cam_fwd;
    float view_proj[16];

    float time;
    float day_time; /* 0..1 (0.25 morning, 0.5 noon, 0.78 sunset, 0.95 night) */
    int day;
    float night;
    V3 sun_dir;
    float sky_zenith[3], sky_horizon[3];

    int coins;
    int selected_seed;
    int seeds[NUM_CROPS];
    int harvest[NUM_CROPS];
    int furn_inv[NUM_FURN_TYPES];

    FarmPlot plots[NUM_PLOTS];
    Animal animals[NUM_ANIMALS];
    PlacedItem placed[MAX_PLACED];

    Prop oaks[MAX_TREES];
    Prop pines[MAX_PINES];
    Prop blossoms[MAX_BLOSSOMS];
    Prop boulders[MAX_BOULDERS];
    Prop lanterns[MAX_LANTERNS];
    Prop fences[MAX_FENCES];
    Prop flowers[MAX_FLOWERS];
    Prop grass[MAX_GRASS];
    float bfly_seed[MAX_BUTTERFLIES];
    float ff_seed[MAX_FIREFLIES];

    Particle parts[MAX_PARTICLES];
    Popup3D popups[MAX_POPUPS];

    UiMode ui;
    int chat_animal;
    char chat_text[128];
    int shop_tab; /* 0=Seeds, 1=Sell, 2=Decor */

    bool decor_mode;
    int decor_type;
    float decor_yaw;

    char prompt[96];
    char toast[96];
    float toast_t;

    bool rmb_dragging;
    double last_mx;
} GameState;

static GameState g;

/* Dynamic mesh pool */
static CloverVertex *g_all_verts = NULL;
static uint32_t     *g_all_idxs  = NULL;
static uint32_t      g_all_vcnt  = 0;
static uint32_t      g_all_icnt  = 0;
static CloverMeshInfo g_terr_mesh, g_water_mesh;

static uint32_t g_op_off[MESH_COUNT], g_op_cnt[MESH_COUNT];
static uint32_t g_sh_off[MESH_COUNT], g_sh_cnt[MESH_COUNT];

/* ------------------------------------------------------------------------- */
/* Terrain & Collision                                                       */
/* ------------------------------------------------------------------------- */

static float terrain_h(float x, float z) {
    /* Gentle storybook pond basin */
    float dx = x - POND_CX, dz = z - POND_CZ;
    float pd = sqrtf(dx*dx + dz*dz);
    float pond_dip = 0.0f;
    if (pd < POND_R + 3.0f) {
        float t = clampf(1.0f - (pd - (POND_R - 1.2f)) / 4.2f, 0.0f, 1.0f);
        pond_dip = t * t * (3.0f - 2.0f * t) * 1.45f;
    }
    /* Flat cozy village core, gentle rolling hillside rim */
    float edge = clampf((sqrtf(x*x + z*z) - 22.0f) / 22.0f, 0.0f, 1.0f);
    float hills = edge * edge * (2.6f + 0.85f * sinf(x * 0.14f) * cosf(z * 0.13f));
    float micro = (1.0f - clampf(1.0f - edge, 0.0f, 1.0f) * 0.88f) * 0.25f * sinf(x * 0.28f + 0.4f) * cosf(z * 0.24f);
    return hills + micro - pond_dip;
}

static bool is_on_bridge(float x, float z) {
    return fabsf(x - BRIDGE_X) <= 3.1f && fabsf(z - BRIDGE_Z) <= 1.35f;
}

static float ground_y_at(float x, float z) {
    if (is_on_bridge(x, z)) {
        float t = (x - BRIDGE_X) / 3.1f;
        float arch = 0.46f * (1.0f - t * t);
        return 0.14f + (arch > 0.0f ? arch : 0.0f);
    }
    return terrain_h(x, z);
}

static bool is_blocked(float x, float z) {
    if (fabsf(x) > WORLD_HALF - 4.0f || fabsf(z) > WORLD_HALF - 4.0f) return true;
    /* Pond water blocked except on arched footbridge */
    float dx = x - POND_CX, dz = z - POND_CZ;
    if (!is_on_bridge(x, z) && (dx*dx + dz*dz) < (POND_R - 0.8f) * (POND_R - 0.8f)) return true;
    /* Cottage footprint */
    if (fabsf(x - COTTAGE_X) < 3.0f && fabsf(z - COTTAGE_Z) < 2.6f) return true;
    /* Shop stall footprint */
    if (fabsf(x - SHOP_X) < 2.1f && fabsf(z - SHOP_Z) < 1.25f) return true;
    return false;
}

/* ------------------------------------------------------------------------- */
/* Particles & Popups                                                        */
/* ------------------------------------------------------------------------- */

static void spawn_burst(V3 pos, float r, float gr, float b, int count, float speed, float sz) {
    int spawned = 0;
    for (int i = 0; i < MAX_PARTICLES && spawned < count; ++i) {
        if (g.parts[i].active) continue;
        float a = frand01() * 2.0f * PI_F;
        float up = 1.6f + frand01() * 2.6f;
        float h = (0.35f + frand01() * 0.85f) * speed;
        g.parts[i] = (Particle){
            .active = true,
            .pos = v3(pos.x + (frand01()-0.5f)*0.4f, pos.y, pos.z + (frand01()-0.5f)*0.4f),
            .vel = v3(cosf(a)*h, up, sinf(a)*h),
            .life = 0.55f + frand01() * 0.35f,
            .max_life = 0.90f,
            .size = sz * (0.75f + frand01() * 0.5f),
            .color = {r, gr, b},
        };
        g.parts[i].max_life = g.parts[i].life;
        spawned++;
    }
}

static void spawn_popup(V3 pos, const char *text, float r, float gr, float b) {
    for (int i = 0; i < MAX_POPUPS; ++i) {
        if (!g.popups[i].active) {
            g.popups[i].active = true;
            g.popups[i].pos = pos;
            g.popups[i].life = 1.55f;
            g.popups[i].max_life = 1.55f;
            g.popups[i].color[0] = r; g.popups[i].color[1] = gr; g.popups[i].color[2] = b;
            snprintf(g.popups[i].text, sizeof(g.popups[i].text), "%s", text);
            return;
        }
    }
}

static void show_toast(const char *msg) {
    snprintf(g.toast, sizeof(g.toast), "%s", msg);
    g.toast_t = 2.6f;
}

/* ------------------------------------------------------------------------- */
/* Save / Load                                                               */
/* ------------------------------------------------------------------------- */

static void save_game(void) {
    SaveData sd;
    memset(&sd, 0, sizeof(sd));
    sd.magic = SAVE_MAGIC;
    sd.coins = g.coins;
    sd.day = g.day;
    sd.day_time = g.day_time;
    memcpy(sd.seeds, g.seeds, sizeof(sd.seeds));
    memcpy(sd.harvest, g.harvest, sizeof(sd.harvest));
    memcpy(sd.furn_inv, g.furn_inv, sizeof(sd.furn_inv));
    memcpy(sd.plots, g.plots, sizeof(sd.plots));
    for (int i = 0; i < NUM_ANIMALS; ++i) {
        sd.hearts[i] = g.animals[i].hearts;
        sd.gifted[i] = g.animals[i].gifted_today;
    }
    memcpy(sd.placed, g.placed, sizeof(sd.placed));
    FILE *f = fopen(SAVE_PATH, "wb");
    if (!f) { show_toast("Could not write save!"); return; }
    fwrite(&sd, sizeof(sd), 1, f);
    fclose(f);
    show_toast("Saved Clover Haven!");
    clover_audio_play(CLOVER_SFX_CHIME);
}

static bool load_game(void) {
    FILE *f = fopen(SAVE_PATH, "rb");
    if (!f) return false;
    SaveData sd;
    size_t rd = fread(&sd, sizeof(sd), 1, f);
    fclose(f);
    if (rd != 1 || sd.magic != SAVE_MAGIC) return false;
    g.coins = sd.coins;
    g.day = sd.day > 0 ? sd.day : 1;
    g.day_time = clampf(sd.day_time, 0.0f, 1.0f);
    memcpy(g.seeds, sd.seeds, sizeof(g.seeds));
    memcpy(g.harvest, sd.harvest, sizeof(g.harvest));
    memcpy(g.furn_inv, sd.furn_inv, sizeof(g.furn_inv));
    memcpy(g.plots, sd.plots, sizeof(g.plots));
    for (int i = 0; i < NUM_ANIMALS; ++i) {
        g.animals[i].hearts = sd.hearts[i] >= 1 ? sd.hearts[i] : 1;
        g.animals[i].gifted_today = sd.gifted[i];
    }
    memcpy(g.placed, sd.placed, sizeof(g.placed));
    return true;
}

/* ------------------------------------------------------------------------- */
/* World Initialization                                                      */
/* ------------------------------------------------------------------------- */

static bool too_close_to_core(float x, float z, float pad) {
    if (fabsf(x - COTTAGE_X) < 5.5f + pad && fabsf(z - COTTAGE_Z) < 5.0f + pad) return true;
    if (fabsf(x - SHOP_X) < 4.5f + pad && fabsf(z - SHOP_Z) < 4.0f + pad) return true;
    if (x > FARM_ORIGIN_X - 3.0f - pad && x < FARM_ORIGIN_X + FARM_COLS * FARM_STEP + 1.5f + pad &&
        z > FARM_ORIGIN_Z - 3.0f - pad && z < FARM_ORIGIN_Z + FARM_ROWS * FARM_STEP + 1.5f + pad) return true;
    float dx = x - POND_CX, dz = z - POND_CZ;
    if (dx*dx + dz*dz < (POND_R + 2.5f + pad) * (POND_R + 2.5f + pad)) return true;
    if (fabsf(x) < 4.0f && fabsf(z - 1.0f) < 4.0f) return true;
    return false;
}

static void init_world(void) {
    memset(&g, 0, sizeof(g));
    g.player_pos = v3(0.5f, terrain_h(0.5f, 1.5f), 1.5f);
    g.player_yaw = 0.25f;
    g.cam_yaw = 0.0f;
    g.day = 1;
    g.day_time = 0.34f; /* Warm sunny morning! */
    g.coins = 120;
    g.selected_seed = 0;

    g.seeds[0] = 4; g.seeds[1] = 3; g.seeds[2] = 2; g.seeds[3] = 2; g.seeds[4] = 2; g.seeds[5] = 3;
    g.harvest[0] = 2; g.harvest[1] = 1;
    g.furn_inv[0] = 1; g.furn_inv[2] = 1; g.furn_inv[3] = 1;

    /* 4x4 Cozy Garden Beds with a lush living starter layout! */
    for (int r = 0; r < FARM_ROWS; ++r) {
        for (int c = 0; c < FARM_COLS; ++c) {
            int i = r * FARM_COLS + c;
            FarmPlot *p = &g.plots[i];
            p->x = FARM_ORIGIN_X + c * FARM_STEP;
            p->z = FARM_ORIGIN_Z + r * FARM_STEP;
            p->crop = -1;
            p->growth = 0.0f;
            p->watered = false;
        }
    }
    /* Starter growing & ripe veggies so the sanctuary feels alive immediately! */
    g.plots[0] = (FarmPlot){ g.plots[0].x, g.plots[0].z, 0, 1.0f, true };
    g.plots[1] = (FarmPlot){ g.plots[1].x, g.plots[1].z, 1, 1.0f, true };
    g.plots[2] = (FarmPlot){ g.plots[2].x, g.plots[2].z, 3, 1.0f, true };
    g.plots[4] = (FarmPlot){ g.plots[4].x, g.plots[4].z, 5, 0.7f, true };
    g.plots[5] = (FarmPlot){ g.plots[5].x, g.plots[5].z, 2, 0.5f, false };
    g.plots[6] = (FarmPlot){ g.plots[6].x, g.plots[6].z, 4, 0.8f, true };

    /* 6 Vegan Sanctuary Animal Villagers */
    for (int i = 0; i < NUM_ANIMALS; ++i) {
        const AnimalDef *d = &kAnimalDefs[i];
        g.animals[i] = (Animal){
            .pos = v3(d->home_x, ground_y_at(d->home_x, d->home_z), d->home_z),
            .yaw = frand01() * 2.0f * PI_F,
            .bob_phase = frand01() * 6.28f,
            .state_t = 1.5f + frand01() * 2.5f,
            .target = v3(d->home_x, 0, d->home_z),
            .hearts = (i == 0 ? 2 : 1),
        };
    }

    /* Cozy starter furniture around the plaza, cottage & pond */
    g.placed[0] = (PlacedItem){ true, 4, -7.8f, -9.8f, 0.15f };   /* Mailbox by cottage */
    g.placed[1] = (PlacedItem){ true, 5,  1.8f, -6.2f, -0.25f };  /* Village signpost */
    g.placed[2] = (PlacedItem){ true, 1, -1.8f,  7.5f, 0.35f };   /* Vegan picnic blanket under blossoms */
    g.placed[3] = (PlacedItem){ true, 0,  6.8f,  9.2f, -1.15f };  /* Bench overlooking pond */
    g.placed[4] = (PlacedItem){ true, 6,  2.5f, 11.5f, 0.0f };    /* Cozy evening campfire */
    g.placed[5] = (PlacedItem){ true, 2, -2.1f, -9.6f, 0.0f };    /* Flower planter by cottage */
    g.placed[6] = (PlacedItem){ true, 2, -7.2f, -9.6f, 0.0f };

    /* Cozy lantern posts lining plaza, cottage, shop & bridge */
    const float lpos[MAX_LANTERNS][2] = {
        { -1.2f, -8.8f }, { 4.2f, -6.8f }, { -3.5f, -3.5f }, { -14.2f, -3.5f },
        { 5.8f, 5.5f },   { 21.8f, 6.2f }, { 1.2f, 9.2f },   { -4.0f, 8.2f }
    };
    for (int i = 0; i < MAX_LANTERNS; ++i) {
        g.lanterns[i] = (Prop){ lpos[i][0], lpos[i][1], (float)i * 0.7f, 1.0f };
    }

    /* Cozy white-tipped garden fences framing the farm patch */
    int fi = 0;
    for (int i = 0; i < 4 && fi < MAX_FENCES; ++i) {
        g.fences[fi++] = (Prop){ FARM_ORIGIN_X - 0.1f + i * 2.75f, FARM_ORIGIN_Z - 1.9f, 0.0f, 1.0f };
    }
    for (int i = 0; i < 3 && fi < MAX_FENCES; ++i) {
        g.fences[fi++] = (Prop){ FARM_ORIGIN_X - 1.9f, FARM_ORIGIN_Z - 0.2f + i * 2.75f, PI_F * 0.5f, 1.0f };
    }
    for (int i = 0; i < 3 && fi < MAX_FENCES; ++i) {
        g.fences[fi++] = (Prop){ FARM_ORIGIN_X + 8.9f, FARM_ORIGIN_Z - 0.2f + i * 2.75f, PI_F * 0.5f, 1.0f };
    }
    for (int i = 0; i < 3 && fi < MAX_FENCES; ++i) {
        g.fences[fi++] = (Prop){ -6.8f + i * 2.8f, -16.8f, 0.0f, 1.0f };
    }
    while (fi < MAX_FENCES) g.fences[fi++] = (Prop){ 999.0f, 999.0f, 0.0f, 0.0f };

    /* Ring of fluffy oaks, cherry blossoms & cozy pines */
    for (int i = 0; i < MAX_TREES; ++i) {
        float a = (float)i / MAX_TREES * 2.0f * PI_F + frand01() * 0.18f;
        float r = 21.0f + frand01() * 14.0f;
        float tx = cosf(a) * r, tz = sinf(a) * r;
        if (too_close_to_core(tx, tz, 1.2f)) { tx += cosf(a) * 6.0f; tz += sinf(a) * 6.0f; }
        g.oaks[i] = (Prop){ tx, tz, frand01() * 6.28f, 0.85f + frand01() * 0.42f };
    }
    for (int i = 0; i < MAX_PINES; ++i) {
        float a = (float)i / MAX_PINES * 2.0f * PI_F + 0.12f;
        float r = 29.0f + frand01() * 10.0f;
        g.pines[i] = (Prop){ cosf(a) * r, sinf(a) * r, frand01() * 6.28f, 0.90f + frand01() * 0.45f };
    }
    /* Signature cherry blossom grove near the picnic blanket + cottage backdrop */
    const float bpos[MAX_BLOSSOMS][2] = {
        { -3.8f, 9.8f }, { -7.5f, 11.4f }, { -12.0f, -13.5f }, { 2.5f, -16.0f },
        { 12.5f, -12.5f }, { 21.0f, 13.5f }, { 16.5f, -5.5f }, { -17.5f, 6.5f },
        { 0.2f, 16.0f }, { -10.5f, 16.0f }
    };
    for (int i = 0; i < MAX_BLOSSOMS; ++i) {
        g.blossoms[i] = (Prop){ bpos[i][0], bpos[i][1], frand01() * 6.28f, 0.88f + frand01() * 0.28f };
    }
    for (int i = 0; i < MAX_BOULDERS; ++i) {
        float x = 0, z = 0;
        for (int tries = 0; tries < 20; ++tries) {
            x = (frand01() - 0.5f) * 58.0f;
            z = (frand01() - 0.5f) * 58.0f;
            if (!too_close_to_core(x, z, 0.5f)) break;
        }
        g.boulders[i] = (Prop){ x, z, frand01() * 6.28f, 0.72f + frand01() * 0.65f };
    }
    for (int i = 0; i < MAX_FLOWERS; ++i) {
        float x = (frand01() - 0.5f) * 46.0f;
        float z = (frand01() - 0.5f) * 46.0f;
        float dx = x - POND_CX, dz = z - POND_CZ;
        if (dx*dx + dz*dz < (POND_R + 0.8f) * (POND_R + 0.8f)) { x = -15.0f + frand01()*8.0f; z = 10.0f + frand01()*10.0f; }
        g.flowers[i] = (Prop){ x, z, frand01() * 6.28f, 0.82f + frand01() * 0.45f };
    }
    for (int i = 0; i < MAX_GRASS; ++i) {
        float x = (frand01() - 0.5f) * 66.0f;
        float z = (frand01() - 0.5f) * 66.0f;
        float dx = x - POND_CX, dz = z - POND_CZ;
        if (dx*dx + dz*dz < (POND_R + 0.6f) * (POND_R + 0.6f)) continue;
        g.grass[i] = (Prop){ x, z, frand01() * 6.28f, 0.72f + frand01() * 0.55f };
    }
    for (int i = 0; i < MAX_BUTTERFLIES; ++i) g.bfly_seed[i] = frand01() * 100.0f;
    for (int i = 0; i < MAX_FIREFLIES; ++i)   g.ff_seed[i]   = frand01() * 100.0f;

    /* Try loading saved sanctuary progress */
    if (load_game()) {
        show_toast("Welcome back to Clover Haven!");
    } else {
        show_toast("Welcome to Clover Haven! Press E near crops, friends, or shop.");
    }
}

/* ------------------------------------------------------------------------- */
/* Build Procedural Terrain + Water + Sculta Mesh Pool                       */
/* ------------------------------------------------------------------------- */

static void build_world_meshes(void) {
    uint32_t terr_v = (TERRAIN_GRID + 1) * (TERRAIN_GRID + 1);
    uint32_t terr_i = TERRAIN_GRID * TERRAIN_GRID * 6;
    uint32_t wat_v  = (WATER_GRID + 1) * (WATER_GRID + 1);
    uint32_t wat_i  = WATER_GRID * WATER_GRID * 6;
    uint32_t sc_v   = (uint32_t)(sizeof(kCloverVertices) / sizeof(kCloverVertices[0]));
    uint32_t sc_i   = (uint32_t)(sizeof(kCloverIndices)  / sizeof(kCloverIndices[0]));

    g_all_verts = (CloverVertex *)malloc((sc_v + terr_v + wat_v) * sizeof(CloverVertex));
    g_all_idxs  = (uint32_t *)malloc((sc_i + terr_i + wat_i) * sizeof(uint32_t));
    memcpy(g_all_verts, kCloverVertices, sc_v * sizeof(CloverVertex));
    memcpy(g_all_idxs,  kCloverIndices,  sc_i * sizeof(uint32_t));
    g_all_vcnt = sc_v;
    g_all_icnt = sc_i;

    /* Sunlit meadow terrain with soft sandy village paths & sandy pond shore! */
    g_terr_mesh.first_index = g_all_icnt;
    g_terr_mesh.index_count = terr_i;
    uint32_t base_v = g_all_vcnt;
    for (int gz = 0; gz <= TERRAIN_GRID; ++gz) {
        for (int gx = 0; gx <= TERRAIN_GRID; ++gx) {
            float u = (float)gx / TERRAIN_GRID, v = (float)gz / TERRAIN_GRID;
            float x = (u * 2.0f - 1.0f) * WORLD_HALF;
            float z = (v * 2.0f - 1.0f) * WORLD_HALF;
            float y = terrain_h(x, z);
            float e = 0.45f;
            V3 n = v3_norm(v3(terrain_h(x-e,z)-terrain_h(x+e,z), 2.0f*e, terrain_h(x,z-e)-terrain_h(x,z+e)));

            /* Lush sunlit grass palette */
            float r = 0.34f, gr = 0.72f, b = 0.30f;
            /* Soft cozy dirt plaza & winding paths connecting cottage, shop, farm & bridge */
            float d_plaza = sqrtf((x - 1.0f)*(x - 1.0f) + (z + 4.5f)*(z + 4.5f));
            float d_path1 = fabsf(z + 2.5f);
            float d_path2 = fabsf(z - 6.0f);
            float path_w = 0.0f;
            if (d_plaza < 6.0f) path_w = fmaxf(path_w, clampf(1.0f - (d_plaza - 3.6f)/2.4f, 0.0f, 1.0f));
            if (x > -10.0f && x < 8.5f && d_path1 < 2.1f) path_w = fmaxf(path_w, clampf(1.0f - (d_path1 - 1.0f)/1.1f, 0.0f, 1.0f));
            if (x > -1.0f && x < 10.5f && d_path2 < 2.0f) path_w = fmaxf(path_w, clampf(1.0f - (d_path2 - 0.9f)/1.1f, 0.0f, 1.0f));
            r = lerpf(r, 0.86f, path_w * 0.82f);
            gr = lerpf(gr, 0.74f, path_w * 0.82f);
            b = lerpf(b, 0.50f, path_w * 0.82f);

            /* Sandy golden pond shoreline */
            float pd = sqrtf((x-POND_CX)*(x-POND_CX) + (z-POND_CZ)*(z-POND_CZ));
            if (pd < POND_R + 1.8f) {
                float st = clampf(1.0f - (pd - (POND_R - 0.8f))/2.6f, 0.0f, 1.0f);
                r = lerpf(r, 0.88f, st); gr = lerpf(gr, 0.80f, st); b = lerpf(b, 0.58f, st);
            }
            /* Slightly deeper emerald hillside rim */
            float rim = clampf((sqrtf(x*x+z*z) - 24.0f)/18.0f, 0.0f, 1.0f);
            r = lerpf(r, 0.24f, rim*0.45f); gr = lerpf(gr, 0.58f, rim*0.45f); b = lerpf(b, 0.24f, rim*0.45f);

            g_all_verts[g_all_vcnt++] = (CloverVertex){ x, y, z, u, n.x, n.y, n.z, v, r, gr, b, 0.0f };
        }
    }
    int stride = TERRAIN_GRID + 1;
    for (int gz = 0; gz < TERRAIN_GRID; ++gz) {
        for (int gx = 0; gx < TERRAIN_GRID; ++gx) {
            uint32_t a = base_v + (uint32_t)(gz * stride + gx);
            uint32_t b = a + 1, c = a + (uint32_t)stride, d = c + 1;
            g_all_idxs[g_all_icnt++] = a; g_all_idxs[g_all_icnt++] = c; g_all_idxs[g_all_icnt++] = b;
            g_all_idxs[g_all_icnt++] = b; g_all_idxs[g_all_icnt++] = c; g_all_idxs[g_all_icnt++] = d;
        }
    }

    /* Meadow pond water surface */
    g_water_mesh.first_index = g_all_icnt;
    g_water_mesh.index_count = wat_i;
    uint32_t wb = g_all_vcnt;
    float wr = POND_R + 1.2f;
    for (int gz = 0; gz <= WATER_GRID; ++gz) {
        for (int gx = 0; gx <= WATER_GRID; ++gx) {
            float u = (float)gx / WATER_GRID, v = (float)gz / WATER_GRID;
            float x = POND_CX + (u * 2.0f - 1.0f) * wr;
            float z = POND_CZ + (v * 2.0f - 1.0f) * wr;
            g_all_verts[g_all_vcnt++] = (CloverVertex){ x, WATER_Y, z, u, 0,1,0, v, 0.25f,0.72f,0.78f, 0.0f };
        }
    }
    int ws = WATER_GRID + 1;
    for (int gz = 0; gz < WATER_GRID; ++gz) {
        for (int gx = 0; gx < WATER_GRID; ++gx) {
            uint32_t a = wb + (uint32_t)(gz * ws + gx);
            uint32_t b = a + 1, c = a + (uint32_t)ws, d = c + 1;
            g_all_idxs[g_all_icnt++] = a; g_all_idxs[g_all_icnt++] = c; g_all_idxs[g_all_icnt++] = b;
            g_all_idxs[g_all_icnt++] = b; g_all_idxs[g_all_icnt++] = c; g_all_idxs[g_all_icnt++] = d;
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Interaction Helpers                                                       */
/* ------------------------------------------------------------------------- */

static int find_nearest_plot(float max_d) {
    int best = -1; float bd = max_d * max_d;
    V3 aim = v3_add(g.player_pos, v3(sinf(g.player_yaw)*0.9f, 0, cosf(g.player_yaw)*0.9f));
    for (int i = 0; i < NUM_PLOTS; ++i) {
        float dx = aim.x - g.plots[i].x, dz = aim.z - g.plots[i].z;
        float d2 = dx*dx + dz*dz;
        if (d2 < bd) { bd = d2; best = i; }
    }
    return best;
}

static int find_nearest_animal(float max_d) {
    int best = -1; float bd = max_d * max_d;
    for (int i = 0; i < NUM_ANIMALS; ++i) {
        float d2 = v3_len2_xz(g.player_pos, g.animals[i].pos);
        if (d2 < bd) { bd = d2; best = i; }
    }
    return best;
}

static int find_nearest_placed(V3 p, float max_d) {
    int best = -1; float bd = max_d * max_d;
    for (int i = 0; i < MAX_PLACED; ++i) {
        if (!g.placed[i].active) continue;
        float dx = p.x - g.placed[i].x, dz = p.z - g.placed[i].z;
        float d2 = dx*dx + dz*dz;
        if (d2 < bd) { bd = d2; best = i; }
    }
    return best;
}

static V3 decor_preview_pos(void) {
    V3 fwd = v3(sinf(g.player_yaw), 0, cosf(g.player_yaw));
    V3 p = v3_add(g.player_pos, v3_scale(fwd, 2.35f));
    p.x = clampf(p.x, -WORLD_HALF + 5.0f, WORLD_HALF - 5.0f);
    p.z = clampf(p.z, -WORLD_HALF + 5.0f, WORLD_HALF - 5.0f);
    p.y = ground_y_at(p.x, p.z);
    return p;
}

static bool near_shop(void) {
    float dx = g.player_pos.x - SHOP_X, dz = g.player_pos.z - (SHOP_Z + 1.4f);
    return dx*dx + dz*dz < 3.4f * 3.4f;
}

static void sell_all_harvest(void) {
    int earned = 0, cnt = 0;
    for (int i = 0; i < NUM_CROPS; ++i) {
        if (g.harvest[i] > 0) {
            earned += g.harvest[i] * kCrops[i].sell_price;
            cnt += g.harvest[i];
            g.harvest[i] = 0;
        }
    }
    if (cnt > 0) {
        g.coins += earned;
        clover_audio_play(CLOVER_SFX_COIN);
        char buf[64];
        snprintf(buf, sizeof(buf), "Sold %d veggies for %d coins!", cnt, earned);
        show_toast(buf);
        spawn_popup(v3_add(g.player_pos, v3(0, 2.3f, 0)), buf, 1.0f, 0.90f, 0.36f);
    } else {
        show_toast("No veggies in basket to sell yet!");
    }
}

static void gift_animal(int ai) {
    Animal *a = &g.animals[ai];
    const AnimalDef *d = &kAnimalDefs[ai];
    /* Prefer favorite crop if available, else any harvested veggie */
    int pick = -1;
    if (g.harvest[d->fav_crop] > 0) pick = d->fav_crop;
    else {
        for (int i = 0; i < NUM_CROPS; ++i) if (g.harvest[i] > 0) { pick = i; break; }
    }
    if (pick < 0) {
        snprintf(g.chat_text, sizeof(g.chat_text), "Harvest a veggie from the garden first to share a gift!");
        clover_audio_play(CLOVER_SFX_UI);
        return;
    }
    g.harvest[pick]--;
    int gain = (pick == d->fav_crop) ? 2 : 1;
    if (a->hearts < 5) a->hearts = a->hearts + gain > 5 ? 5 : a->hearts + gain;
    a->gifted_today = true;
    a->happy_t = 1.6f;
    snprintf(g.chat_text, sizeof(g.chat_text), "%s", pick == d->fav_crop ? d->gift_line : "Ooh, yummy fresh veggies! Thank you so much!");
    clover_audio_play(CLOVER_SFX_GIFT);
    spawn_burst(v3_add(a->pos, v3(0, 1.4f, 0)), 1.0f, 0.45f, 0.65f, 14, 1.8f, 0.22f);
    spawn_popup(v3_add(a->pos, v3(0, 2.2f, 0)), pick == d->fav_crop ? "+2 HEARTS!" : "+1 HEART!", 1.0f, 0.55f, 0.72f);
}

static void handle_smart_interact(void) {
    if (g.decor_mode) {
        if (g.furn_inv[g.decor_type] <= 0) {
            show_toast("Out of that decor! Buy more at the Shop.");
            return;
        }
        V3 p = decor_preview_pos();
        if (is_blocked(p.x, p.z)) {
            show_toast("Can't place right here — try open grass!");
            return;
        }
        for (int i = 0; i < MAX_PLACED; ++i) {
            if (!g.placed[i].active) {
                g.placed[i] = (PlacedItem){ true, g.decor_type, p.x, p.z, g.decor_yaw };
                g.furn_inv[g.decor_type]--;
                clover_audio_play(CLOVER_SFX_PLACE);
                spawn_burst(v3_add(p, v3(0, 0.5f, 0)), 1.0f, 0.94f, 0.62f, 10, 1.8f, 0.18f);
                spawn_popup(v3_add(p, v3(0, 1.6f, 0)), "Placed!", 0.98f, 0.94f, 0.60f);
                return;
            }
        }
        show_toast("Sanctuary decor limit reached!");
        return;
    }

    int ai = find_nearest_animal(2.6f);
    if (ai >= 0) {
        Animal *a = &g.animals[ai];
        const AnimalDef *d = &kAnimalDefs[ai];
        g.ui = UI_CHAT;
        g.chat_animal = ai;
        snprintf(g.chat_text, sizeof(g.chat_text), "%s", d->lines[a->line_idx % 3]);
        a->line_idx = (a->line_idx + 1) % 3;
        a->happy_t = 0.8f;
        /* Turn gently toward player */
        a->yaw = atan2f(g.player_pos.x - a->pos.x, g.player_pos.z - a->pos.z);
        clover_audio_play(d->voice);
        return;
    }

    if (near_shop()) {
        g.ui = UI_SHOP;
        g.shop_tab = 0;
        clover_audio_play(CLOVER_SFX_UI);
        return;
    }

    int pi = find_nearest_plot(2.0f);
    if (pi >= 0) {
        FarmPlot *p = &g.plots[pi];
        V3 pp = v3(p->x, ground_y_at(p->x, p->z) + 0.5f, p->z);
        if (p->crop < 0) {
            int s = g.selected_seed;
            if (g.seeds[s] <= 0) {
                /* Auto-fallback to any seed in pocket */
                s = -1;
                for (int i = 0; i < NUM_CROPS; ++i) if (g.seeds[i] > 0) { s = i; break; }
            }
            if (s < 0) {
                show_toast("No seeds left! Visit the Shop Stall.");
                return;
            }
            g.selected_seed = s;
            g.seeds[s]--;
            p->crop = s;
            p->growth = 0.05f;
            p->watered = false;
            clover_audio_play(CLOVER_SFX_PLANT);
            spawn_burst(pp, 0.58f, 0.88f, 0.42f, 8, 1.4f, 0.14f);
            char msg[48]; snprintf(msg, sizeof(msg), "Planted %s!", kCrops[s].name);
            spawn_popup(v3_add(pp, v3(0, 1.1f, 0)), msg, 0.72f, 1.0f, 0.62f);
        } else if (p->growth >= 1.0f) {
            int c = p->crop;
            g.harvest[c]++;
            p->crop = -1;
            p->growth = 0.0f;
            p->watered = false;
            clover_audio_play(CLOVER_SFX_HARVEST);
            spawn_burst(pp, kCrops[c].color[0], kCrops[c].color[1], kCrops[c].color[2], 14, 2.2f, 0.18f);
            char msg[48]; snprintf(msg, sizeof(msg), "+1 %s!", kCrops[c].name);
            spawn_popup(v3_add(pp, v3(0, 1.3f, 0)), msg, 1.0f, 0.92f, 0.44f);
        } else if (!p->watered) {
            p->watered = true;
            g.water_anim_t = 0.55f;
            clover_audio_play(CLOVER_SFX_WATER);
            spawn_burst(pp, 0.42f, 0.82f, 1.0f, 12, 1.8f, 0.14f);
            spawn_popup(v3_add(pp, v3(0, 1.1f, 0)), "Watered!", 0.55f, 0.88f, 1.0f);
        } else {
            show_toast("Growing nicely! Check back soon.");
        }
        return;
    }
}

/* ------------------------------------------------------------------------- */
/* Day/Night Sky & Lighting                                                  */
/* ------------------------------------------------------------------------- */

static void update_daylight(void) {
    /* 0.0=midnight, 0.25=dawn, 0.5=noon, 0.78=sunset, 0.95=night */
    float ang = (g.day_time - 0.25f) * 2.0f * PI_F;
    float sy = sinf(ang);
    float sx = cosf(ang) * 0.82f;
    float sz = 0.44f;
    float sun_y = sy > 0.08f ? sy : 0.08f;
    g.sun_dir = v3_norm(v3(sx, sun_y, sz));
    g.night = clampf((-sy + 0.18f) / 0.45f, 0.0f, 1.0f);
    float dusk = clampf(1.0f - fabsf(sy - 0.05f) / 0.26f, 0.0f, 1.0f);

    /* Pastel zenith/horizon sky colors */
    float zr = lerpf(0.28f, 0.06f, g.night), zg = lerpf(0.60f, 0.08f, g.night), zb = lerpf(0.92f, 0.20f, g.night);
    float hr = lerpf(0.76f, 0.12f, g.night), hg = lerpf(0.90f, 0.13f, g.night), hb = lerpf(0.98f, 0.26f, g.night);
    /* Warm peach sunset wash! */
    hr = lerpf(hr, 1.00f, dusk * 0.72f);
    hg = lerpf(hg, 0.62f, dusk * 0.72f);
    hb = lerpf(hb, 0.42f, dusk * 0.72f);
    zr = lerpf(zr, 0.44f, dusk * 0.45f);
    zg = lerpf(zg, 0.34f, dusk * 0.45f);
    zb = lerpf(zb, 0.62f, dusk * 0.45f);

    g.sky_zenith[0]  = zr; g.sky_zenith[1]  = zg; g.sky_zenith[2]  = zb;
    g.sky_horizon[0] = hr; g.sky_horizon[1] = hg; g.sky_horizon[2] = hb;
}

/* ------------------------------------------------------------------------- */
/* Frame Update                                                              */
/* ------------------------------------------------------------------------- */

static void update_game(Platform *platform, float dt) {
    MuInputState *in = &platform->input;
    g.time += dt;
    if (g.toast_t > 0.0f) g.toast_t -= dt;
    if (g.water_anim_t > 0.0f) g.water_anim_t -= dt;

    /* Gentle cozy 3-minute full day/night cycle */
    g.day_time += dt / 180.0f;
    if (mu_input_key_pressed(in, MU_KEY_T)) {
        g.day_time += 0.18f;
        clover_audio_play(CLOVER_SFX_CHIME);
    }
    if (g.day_time >= 1.0f) {
        g.day_time -= 1.0f;
        g.day++;
        for (int i = 0; i < NUM_ANIMALS; ++i) g.animals[i].gifted_today = false;
        char buf[48]; snprintf(buf, sizeof(buf), "Dawn of Day %d!", g.day);
        show_toast(buf);
        clover_audio_play(CLOVER_SFX_CHIME);
    }
    update_daylight();

    if (mu_input_key_pressed(in, MU_KEY_M)) clover_audio_toggle_mute();
    if (mu_input_key_pressed(in, MU_KEY_F5)) save_game();

    /* Right-mouse drag rotates cozy camera */
    double mx = in->mouse_x, my = in->mouse_y; (void)my;
    if (mu_input_mouse_down(in, MU_MOUSE_RIGHT)) {
        if (!g.rmb_dragging) { g.rmb_dragging = true; g.last_mx = mx; }
        g.cam_yaw -= (float)(mx - g.last_mx) * 0.006f;
        g.last_mx = mx;
    } else g.rmb_dragging = false;
    if (mu_input_key_down(in, MU_KEY_Q)) g.cam_yaw += 1.45f * dt;
    if (mu_input_key_down(in, MU_KEY_Z)) g.cam_yaw -= 1.45f * dt;

    /* Handle open UI overlays */
    if (g.ui == UI_CHAT) {
        if (mu_input_key_pressed(in, MU_KEY_E) || mu_input_key_pressed(in, MU_KEY_SPACE) || mu_input_key_pressed(in, MU_KEY_ENTER)) {
            g.ui = UI_NONE; clover_audio_play(CLOVER_SFX_UI);
        } else if (mu_input_key_pressed(in, MU_KEY_G)) {
            gift_animal(g.chat_animal);
        } else if (mu_input_key_pressed(in, MU_KEY_F)) {
            Animal *a = &g.animals[g.chat_animal];
            a->following = !a->following;
            snprintf(g.chat_text, sizeof(g.chat_text), a->following ? "Yay! Let's stroll together!" : "I'll rest right around here. See you soon!");
            clover_audio_play(CLOVER_SFX_UI);
        }
        return;
    }
    if (g.ui == UI_SHOP) {
        if (mu_input_key_pressed(in, MU_KEY_E) || mu_input_key_pressed(in, MU_KEY_SPACE)) {
            g.ui = UI_NONE; clover_audio_play(CLOVER_SFX_UI); return;
        }
        if (mu_input_key_pressed(in, MU_KEY_TAB)) {
            g.shop_tab = (g.shop_tab + 1) % 3; clover_audio_play(CLOVER_SFX_UI);
        }
        if (mu_input_key_pressed(in, MU_KEY_S)) sell_all_harvest();
        const MuKey numkeys[8] = { MU_KEY_1, MU_KEY_2, MU_KEY_3, MU_KEY_4, MU_KEY_5, MU_KEY_6, MU_KEY_7, MU_KEY_8 };
        for (int k = 0; k < 8; ++k) {
            if (!mu_input_key_pressed(in, numkeys[k])) continue;
            if (g.shop_tab == 0 && k < NUM_CROPS) {
                if (g.coins >= kCrops[k].seed_cost) {
                    g.coins -= kCrops[k].seed_cost; g.seeds[k]++;
                    clover_audio_play(CLOVER_SFX_COIN);
                } else show_toast("Not enough coins!");
            } else if (g.shop_tab == 1 && k < NUM_CROPS) {
                if (g.harvest[k] > 0) {
                    g.harvest[k]--; g.coins += kCrops[k].sell_price;
                    clover_audio_play(CLOVER_SFX_COIN);
                }
            } else if (g.shop_tab == 2 && k < NUM_FURN_TYPES) {
                if (g.coins >= kFurn[k].cost) {
                    g.coins -= kFurn[k].cost; g.furn_inv[k]++;
                    g.decor_type = k;
                    clover_audio_play(CLOVER_SFX_COIN);
                } else show_toast("Not enough coins!");
            }
        }
        return;
    }

    /* Hotbar / seed / decor selection */
    const MuKey numkeys[8] = { MU_KEY_1, MU_KEY_2, MU_KEY_3, MU_KEY_4, MU_KEY_5, MU_KEY_6, MU_KEY_7, MU_KEY_8 };
    for (int k = 0; k < 8; ++k) {
        if (mu_input_key_pressed(in, numkeys[k])) {
            if (g.decor_mode && k < NUM_FURN_TYPES) { g.decor_type = k; clover_audio_play(CLOVER_SFX_UI); }
            else if (!g.decor_mode && k < NUM_CROPS) { g.selected_seed = k; clover_audio_play(CLOVER_SFX_UI); }
        }
    }
    if (mu_input_key_pressed(in, MU_KEY_B)) {
        g.decor_mode = !g.decor_mode;
        clover_audio_play(CLOVER_SFX_UI);
        show_toast(g.decor_mode ? "Decorate Mode: E place, R rotate, X pick up, 1-8 item" : "Back to Sanctuary Mode");
    }
    if (g.decor_mode) {
        if (mu_input_key_pressed(in, MU_KEY_R)) { g.decor_yaw += PI_F * 0.25f; clover_audio_play(CLOVER_SFX_UI); }
        if (mu_input_key_pressed(in, MU_KEY_X)) {
            int idx = find_nearest_placed(decor_preview_pos(), 2.2f);
            if (idx >= 0) {
                int t = g.placed[idx].type;
                g.placed[idx].active = false;
                g.furn_inv[t]++;
                clover_audio_play(CLOVER_SFX_PLACE);
                show_toast("Picked up furniture into pocket!");
            }
        }
    }

    /* Player movement relative to cozy camera */
    float mx_in = 0.0f, mz_in = 0.0f;
    if (mu_input_key_down(in, MU_KEY_W) || mu_input_key_down(in, MU_KEY_UP))    mz_in += 1.0f;
    if (mu_input_key_down(in, MU_KEY_S) || mu_input_key_down(in, MU_KEY_DOWN))  mz_in -= 1.0f;
    if (mu_input_key_down(in, MU_KEY_D) || mu_input_key_down(in, MU_KEY_RIGHT)) mx_in += 1.0f;
    if (mu_input_key_down(in, MU_KEY_A) || mu_input_key_down(in, MU_KEY_LEFT))  mx_in -= 1.0f;
    float mlen = sqrtf(mx_in*mx_in + mz_in*mz_in);
    g.moving = (mlen > 0.05f);
    if (g.moving) {
        mx_in /= mlen; mz_in /= mlen;
        /* Camera looks from +Z toward -Z at yaw=0 */
        float fx = -sinf(g.cam_yaw), fz = -cosf(g.cam_yaw);
        float rx =  cosf(g.cam_yaw), rz = -sinf(g.cam_yaw);
        float vx = fx * mz_in + rx * mx_in;
        float vz = fz * mz_in + rz * mx_in;
        float spd = mu_input_key_down(in, MU_KEY_LEFT_SHIFT) ? 8.2f : 5.4f;
        float nx = g.player_pos.x + vx * spd * dt;
        float nz = g.player_pos.z + vz * spd * dt;
        if (!is_blocked(nx, g.player_pos.z)) g.player_pos.x = nx;
        if (!is_blocked(g.player_pos.x, nz)) g.player_pos.z = nz;
        float tyaw = atan2f(vx, vz);
        g.player_yaw += wrap_angle(tyaw - g.player_yaw) * clampf(dt * 12.0f, 0.0f, 1.0f);
        g.walk_phase += dt * (spd * 1.9f);
        g.step_timer -= dt;
        if (g.step_timer <= 0.0f) {
            clover_audio_play(CLOVER_SFX_STEP);
            g.step_timer = (spd > 6.5f) ? 0.24f : 0.34f;
        }
    }
    g.player_pos.y = ground_y_at(g.player_pos.x, g.player_pos.z);

    if (mu_input_key_pressed(in, MU_KEY_E) || mu_input_key_pressed(in, MU_KEY_SPACE)) {
        handle_smart_interact();
    }

    /* Update crops growing gently */
    for (int i = 0; i < NUM_PLOTS; ++i) {
        FarmPlot *p = &g.plots[i];
        if (p->crop >= 0 && p->growth < 1.0f) {
            float rate = (p->watered ? 1.0f : 0.25f) / kCrops[p->crop].grow_sec;
            p->growth += rate * dt;
            if (p->growth >= 1.0f) {
                p->growth = 1.0f;
                spawn_burst(v3(p->x, ground_y_at(p->x, p->z) + 0.8f, p->z), 1.0f, 0.92f, 0.42f, 8, 1.5f, 0.14f);
            }
        }
    }

    /* Update 6 charming wandering/following animal villagers */
    for (int i = 0; i < NUM_ANIMALS; ++i) {
        Animal *a = &g.animals[i];
        const AnimalDef *d = &kAnimalDefs[i];
        a->bob_phase += dt * (a->moving ? 8.5f : 2.2f);
        if (a->happy_t > 0.0f) a->happy_t -= dt;
        if (a->following) {
            float dx = g.player_pos.x - a->pos.x, dz = g.player_pos.z - a->pos.z;
            float dist = sqrtf(dx*dx + dz*dz);
            a->moving = dist > 2.6f;
            if (a->moving) {
                float spd = dist > 5.0f ? 5.2f : 3.4f;
                float nx = a->pos.x + (dx/dist)*spd*dt, nz = a->pos.z + (dz/dist)*spd*dt;
                if (!is_blocked(nx, nz)) { a->pos.x = nx; a->pos.z = nz; }
                a->yaw += wrap_angle(atan2f(dx, dz) - a->yaw) * clampf(dt * 8.0f, 0.0f, 1.0f);
            } else {
                a->yaw += wrap_angle(atan2f(dx, dz) - a->yaw) * clampf(dt * 4.0f, 0.0f, 1.0f);
            }
        } else {
            a->state_t -= dt;
            if (a->state_t <= 0.0f) {
                a->moving = (frand01() < 0.60f);
                a->state_t = 2.0f + frand01() * 3.5f;
                if (a->moving) {
                    float tx = d->home_x + (frand01() - 0.5f) * 9.0f;
                    float tz = d->home_z + (frand01() - 0.5f) * 9.0f;
                    if (!is_blocked(tx, tz)) a->target = v3(tx, 0, tz);
                    else a->moving = false;
                }
            }
            if (a->moving) {
                float dx = a->target.x - a->pos.x, dz = a->target.z - a->pos.z;
                float dist = sqrtf(dx*dx + dz*dz);
                if (dist < 0.35f) a->moving = false;
                else {
                    float nx = a->pos.x + (dx/dist)*1.85f*dt, nz = a->pos.z + (dz/dist)*1.85f*dt;
                    if (!is_blocked(nx, nz)) { a->pos.x = nx; a->pos.z = nz; }
                    else a->moving = false;
                    a->yaw += wrap_angle(atan2f(dx, dz) - a->yaw) * clampf(dt * 6.0f, 0.0f, 1.0f);
                }
            }
        }
        a->pos.y = ground_y_at(a->pos.x, a->pos.z);
    }

    /* Particles & floating popups */
    for (int i = 0; i < MAX_PARTICLES; ++i) {
        Particle *pt = &g.parts[i];
        if (!pt->active) continue;
        pt->life -= dt;
        if (pt->life <= 0.0f) { pt->active = false; continue; }
        pt->vel.y -= 5.8f * dt;
        pt->pos = v3_add(pt->pos, v3_scale(pt->vel, dt));
    }
    for (int i = 0; i < MAX_POPUPS; ++i) {
        Popup3D *pp = &g.popups[i];
        if (!pp->active) continue;
        pp->life -= dt;
        pp->pos.y += 0.72f * dt;
        if (pp->life <= 0.0f) pp->active = false;
    }

    /* Context-sensitive bottom prompt */
    g.prompt[0] = '\0';
    if (g.decor_mode) {
        snprintf(g.prompt, sizeof(g.prompt), "[E] Place %s (%d)   [R] Rotate   [X] Pick Up   [B] Exit",
                 kFurn[g.decor_type].name, g.furn_inv[g.decor_type]);
    } else {
        int ai = find_nearest_animal(2.6f);
        if (ai >= 0) {
            snprintf(g.prompt, sizeof(g.prompt), "[E] Chat with %s the %s", kAnimalDefs[ai].name, kAnimalDefs[ai].species);
        } else if (near_shop()) {
            snprintf(g.prompt, sizeof(g.prompt), "[E] Open Seed & Decor Shop");
        } else {
            int pi = find_nearest_plot(2.0f);
            if (pi >= 0) {
                FarmPlot *p = &g.plots[pi];
                if (p->crop < 0) snprintf(g.prompt, sizeof(g.prompt), "[E] Plant %s Seed (%d left)", kCrops[g.selected_seed].name, g.seeds[g.selected_seed]);
                else if (p->growth >= 1.0f) snprintf(g.prompt, sizeof(g.prompt), "[E] Harvest ripe %s!", kCrops[p->crop].name);
                else if (!p->watered) snprintf(g.prompt, sizeof(g.prompt), "[E] Water %s", kCrops[p->crop].name);
                else snprintf(g.prompt, sizeof(g.prompt), "%s growing (%d%%)", kCrops[p->crop].name, (int)(p->growth*100.0f));
            }
        }
    }

    /* Smooth cozy Animal Crossing elevated third-person camera */
    float cam_dist = 13.8f, cam_h = 8.4f;
    V3 desired = v3(g.player_pos.x + sinf(g.cam_yaw) * cam_dist,
                    g.player_pos.y + cam_h,
                    g.player_pos.z + cosf(g.cam_yaw) * cam_dist);
    float sm = clampf(dt * 7.5f, 0.0f, 1.0f);
    if (g.time < 0.05f) g.cam_pos = desired;
    else {
        g.cam_pos.x = lerpf(g.cam_pos.x, desired.x, sm);
        g.cam_pos.y = lerpf(g.cam_pos.y, desired.y, sm);
        g.cam_pos.z = lerpf(g.cam_pos.z, desired.z, sm);
    }
    V3 look = v3(g.player_pos.x, g.player_pos.y + 1.0f, g.player_pos.z);
    g.cam_fwd = v3_norm(v3_sub(look, g.cam_pos));
}

/* ------------------------------------------------------------------------- */
/* Instance Building                                                         */
/* ------------------------------------------------------------------------- */

typedef struct DrawList { CloverInstance *buf; uint32_t count; } DrawList;
static CloverInstance *dl_push(DrawList *dl) {
    if (dl->count >= MAX_INSTANCES) return NULL;
    return &dl->buf[dl->count++];
}

static void inst_trs(CloverInstance *in, V3 pos, float yaw, float pitch, V3 sc) {
    float cy = cosf(yaw), sy = sinf(yaw), cp = cosf(pitch), sp = sinf(pitch);
    in->c0[0] = cy*sc.x;      in->c0[1] = 0;           in->c0[2] = -sy*sc.x;     in->c0[3] = 0;
    in->c1[0] = sy*sp*sc.y;   in->c1[1] = cp*sc.y;     in->c1[2] = cy*sp*sc.y;   in->c1[3] = 0;
    in->c2[0] = sy*cp*sc.z;   in->c2[1] = -sp*sc.z;    in->c2[2] = cy*cp*sc.z;   in->c2[3] = 0;
    in->c3[0] = pos.x;        in->c3[1] = pos.y;       in->c3[2] = pos.z;        in->c3[3] = 1;
}

static void emit_hud_rect(DrawList *dl, float cx, float cy, float w, float h,
                          float r, float gr, float b, float a, float round) {
    CloverInstance *in = dl_push(dl); if (!in) return;
    inst_trs(in, v3(cx, cy, 0), 0, 0, v3(w, h, 1));
    in->tint[0] = r; in->tint[1] = gr; in->tint[2] = b; in->tint[3] = 0;
    in->extra[0] = 5.0f; in->extra[1] = round; in->extra[2] = 0; in->extra[3] = a;
}

typedef struct MeshBatch {
    CloverMeshId mesh;
    V3 pos; float yaw, pitch; V3 sc;
    float tr, tg, tb, ta, em;
} MeshBatch;
static MeshBatch g_mb[1200];
static int g_mb_cnt = 0;

static void mb_add(CloverMeshId mesh, V3 pos, float yaw, float pitch, V3 sc,
                   float tr, float tg, float tb, float ta, float em) {
    if (g_mb_cnt >= 1200) return;
    g_mb[g_mb_cnt++] = (MeshBatch){ mesh, pos, yaw, pitch, sc, tr, tg, tb, ta, em };
}

static void build_scene(CloverInstance *buf, uint32_t w, uint32_t h,
                        uint32_t *terr_i, uint32_t *sky_i, uint32_t *water_i,
                        uint32_t *dec_off, uint32_t *dec_cnt,
                        uint32_t *gl_off, uint32_t *gl_cnt,
                        uint32_t *hud_off, uint32_t *hud_cnt,
                        SlugCtx *slug) {
    DrawList dl = { buf, 0 };
    g_mb_cnt = 0;

    /* Player villager with bouncy Animal Crossing walk wobble! */
    float p_bob = g.moving ? fabsf(sinf(g.walk_phase)) * 0.14f : sinf(g.time * 2.6f) * 0.025f;
    float p_sq = g.moving ? 1.0f + sinf(g.walk_phase * 2.0f) * 0.05f : 1.0f + sinf(g.time * 2.6f) * 0.015f;
    mb_add(MESH_PLAYER, v3(g.player_pos.x, g.player_pos.y + p_bob, g.player_pos.z),
           g.player_yaw, g.moving ? sinf(g.walk_phase) * 0.06f : 0.0f,
           v3(1.0f/sqrtf(p_sq), p_sq, 1.0f/sqrtf(p_sq)), 1,1,1,0,0);

    /* Watering can briefly pops in front when watering! */
    if (g.water_anim_t > 0.0f) {
        V3 hp = v3_add(g.player_pos, v3(sinf(g.player_yaw)*0.72f, 0.78f, cosf(g.player_yaw)*0.72f));
        mb_add(MESH_WATERING_CAN, hp, g.player_yaw, 0.55f, v3(1,1,1), 1,1,1,0,0);
    }

    /* 6 adorable Vegan Animal Sanctuary Villagers */
    for (int i = 0; i < NUM_ANIMALS; ++i) {
        Animal *a = &g.animals[i];
        float hop = a->happy_t > 0.0f ? fabsf(sinf(a->happy_t * 14.0f)) * 0.45f
                  : (a->moving ? fabsf(sinf(a->bob_phase)) * 0.11f : 0.0f);
        float br = 1.0f + sinf(a->bob_phase) * 0.025f;
        mb_add(kAnimalDefs[i].mesh, v3(a->pos.x, a->pos.y + hop, a->pos.z),
               a->yaw, a->moving ? sinf(a->bob_phase) * 0.04f : 0.0f,
               v3(1.0f/sqrtf(br), br, 1.0f/sqrtf(br)), 1,1,1,0,0);
    }

    /* Cottage, Shop Stall & Arched Pond Footbridge */
    mb_add(MESH_COTTAGE, v3(COTTAGE_X, terrain_h(COTTAGE_X, COTTAGE_Z), COTTAGE_Z), 0.0f, 0.0f, v3(1.05f,1.05f,1.05f), 1,1,1,0,0);
    mb_add(MESH_SHOP_STALL, v3(SHOP_X, terrain_h(SHOP_X, SHOP_Z), SHOP_Z), -0.35f, 0.0f, v3(1.08f,1.08f,1.08f), 1,1,1,0,0);
    mb_add(MESH_BRIDGE, v3(BRIDGE_X, 0.02f, BRIDGE_Z), 0.0f, 0.0f, v3(1.0f,1.0f,1.0f), 1,1,1,0,0);

    /* Farm Soil Beds & Growing Vegan Crops */
    for (int i = 0; i < NUM_PLOTS; ++i) {
        FarmPlot *p = &g.plots[i];
        float gy = ground_y_at(p->x, p->z);
        /* Rich darker brown tint when watered! */
        if (p->watered) mb_add(MESH_SOIL_PLOT, v3(p->x, gy - 0.02f, p->z), 0,0, v3(1,1,1), 0.24f,0.14f,0.08f, 0.62f, 0);
        else mb_add(MESH_SOIL_PLOT, v3(p->x, gy - 0.02f, p->z), 0,0, v3(1,1,1), 1,1,1, 0, 0);

        if (p->crop >= 0) {
            if (p->growth < 0.45f) {
                float s = lerpf(0.62f, 1.15f, p->growth / 0.45f);
                mb_add(MESH_CROP_SPROUT, v3(p->x, gy + 0.14f, p->z), (float)i * 0.8f, 0, v3(s,s,s), 1,1,1,0,0);
            } else {
                float s = lerpf(0.62f, 1.05f, clampf((p->growth - 0.45f)/0.55f, 0.0f, 1.0f));
                float pulse = p->growth >= 1.0f ? (1.0f + sinf(g.time * 4.5f + i) * 0.045f) : 1.0f;
                mb_add(kCrops[p->crop].mesh, v3(p->x, gy + 0.14f, p->z), (float)i * 0.6f, 0,
                       v3(s*pulse, s*pulse, s*pulse), 1,1,1, 0, p->growth >= 1.0f ? 0.14f : 0.0f);
            }
        }
    }

    /* Placed Cozy Furniture / Decor */
    for (int i = 0; i < MAX_PLACED; ++i) {
        if (!g.placed[i].active) continue;
        float gy = ground_y_at(g.placed[i].x, g.placed[i].z);
        mb_add(kFurn[g.placed[i].type].mesh, v3(g.placed[i].x, gy, g.placed[i].z),
               g.placed[i].yaw, 0, v3(1,1,1), 1,1,1,0,0);
    }
    /* Decorate Mode live placement preview */
    if (g.decor_mode) {
        V3 pp = decor_preview_pos();
        bool bad = is_blocked(pp.x, pp.z) || g.furn_inv[g.decor_type] <= 0;
        mb_add(kFurn[g.decor_type].mesh, pp, g.decor_yaw, 0, v3(1,1,1),
               bad ? 1.0f : 0.55f, bad ? 0.35f : 1.0f, bad ? 0.35f : 0.75f, 0.45f, 0.25f);
    }

    /* World scenery */
    for (int i = 0; i < MAX_TREES; ++i)    mb_add(MESH_TREE_OAK, v3(g.oaks[i].x, terrain_h(g.oaks[i].x, g.oaks[i].z), g.oaks[i].z), g.oaks[i].yaw, 0, v3(g.oaks[i].scale,g.oaks[i].scale,g.oaks[i].scale), 1,1,1,0,0);
    for (int i = 0; i < MAX_PINES; ++i)    mb_add(MESH_TREE_PINE, v3(g.pines[i].x, terrain_h(g.pines[i].x, g.pines[i].z), g.pines[i].z), g.pines[i].yaw, 0, v3(g.pines[i].scale,g.pines[i].scale,g.pines[i].scale), 1,1,1,0,0);
    for (int i = 0; i < MAX_BLOSSOMS; ++i) mb_add(MESH_TREE_BLOSSOM, v3(g.blossoms[i].x, terrain_h(g.blossoms[i].x, g.blossoms[i].z), g.blossoms[i].z), g.blossoms[i].yaw, 0, v3(g.blossoms[i].scale,g.blossoms[i].scale,g.blossoms[i].scale), 1,1,1,0,0);
    for (int i = 0; i < MAX_BOULDERS; ++i) mb_add(MESH_BOULDER, v3(g.boulders[i].x, terrain_h(g.boulders[i].x, g.boulders[i].z), g.boulders[i].z), g.boulders[i].yaw, 0, v3(g.boulders[i].scale,g.boulders[i].scale,g.boulders[i].scale), 1,1,1,0,0);
    for (int i = 0; i < MAX_LANTERNS; ++i) mb_add(MESH_LANTERN, v3(g.lanterns[i].x, terrain_h(g.lanterns[i].x, g.lanterns[i].z), g.lanterns[i].z), g.lanterns[i].yaw, 0, v3(1,1,1), 1,1,1,0,0);
    for (int i = 0; i < MAX_FENCES; ++i) {
        if (g.fences[i].scale > 0.1f)
            mb_add(MESH_FENCE, v3(g.fences[i].x, terrain_h(g.fences[i].x, g.fences[i].z), g.fences[i].z), g.fences[i].yaw, 0, v3(1,1,1), 1,1,1,0,0);
    }
    for (int i = 0; i < MAX_FLOWERS; ++i)  mb_add(MESH_FLOWERS, v3(g.flowers[i].x, terrain_h(g.flowers[i].x, g.flowers[i].z), g.flowers[i].z), g.flowers[i].yaw, 0, v3(g.flowers[i].scale,g.flowers[i].scale,g.flowers[i].scale), 1,1,1,0,0);
    for (int i = 0; i < MAX_GRASS; ++i) {
        if (g.grass[i].scale > 0.1f)
            mb_add(MESH_GRASS_TUFT, v3(g.grass[i].x, terrain_h(g.grass[i].x, g.grass[i].z), g.grass[i].z), g.grass[i].yaw, 0, v3(g.grass[i].scale,g.grass[i].scale,g.grass[i].scale), 1,1,1,0,0);
    }

    /* Group opaque meshes by CloverMeshId for minimal draw calls */
    memset(g_op_off, 0, sizeof(g_op_off));
    memset(g_op_cnt, 0, sizeof(g_op_cnt));
    for (int m = 0; m < MESH_COUNT; ++m) {
        g_op_off[m] = dl.count;
        for (int k = 0; k < g_mb_cnt; ++k) {
            if (g_mb[k].mesh != (CloverMeshId)m) continue;
            CloverInstance *in = dl_push(&dl); if (!in) break;
            inst_trs(in, g_mb[k].pos, g_mb[k].yaw, g_mb[k].pitch, g_mb[k].sc);
            in->tint[0]=g_mb[k].tr; in->tint[1]=g_mb[k].tg; in->tint[2]=g_mb[k].tb; in->tint[3]=g_mb[k].ta;
            in->extra[0]=0; in->extra[1]=0; in->extra[2]=g_mb[k].em; in->extra[3]=1.0f;
            g_op_cnt[m]++;
        }
    }
    memcpy(g_sh_off, g_op_off, sizeof(g_op_off));
    memcpy(g_sh_cnt, g_op_cnt, sizeof(g_op_cnt));
    g_sh_cnt[MESH_GRASS_TUFT] = 0;
    g_sh_cnt[MESH_FLOWERS] = 0;
    g_sh_cnt[MESH_SOIL_PLOT] = 0;

    /* Terrain */
    *terr_i = dl.count;
    CloverInstance *tmp = dl_push(&dl);
    if (tmp) {
        inst_trs(tmp, v3(0,0,0), 0,0, v3(1,1,1));
        tmp->tint[0]=1; tmp->tint[1]=1; tmp->tint[2]=1; tmp->tint[3]=0;
        tmp->extra[0]=1; tmp->extra[1]=0; tmp->extra[2]=0; tmp->extra[3]=1;
    }

    /* Sky dome */
    *sky_i = dl.count;
    tmp = dl_push(&dl);
    if (tmp) {
        inst_trs(tmp, v3(g.cam_pos.x, g.cam_pos.y - 75.0f, g.cam_pos.z), 0,0, v3(160,160,160));
        tmp->tint[0]=1; tmp->tint[1]=1; tmp->tint[2]=1; tmp->tint[3]=0;
        tmp->extra[0]=4; tmp->extra[1]=0; tmp->extra[2]=0; tmp->extra[3]=1;
    }

    /* Pond water */
    *water_i = dl.count;
    tmp = dl_push(&dl);
    if (tmp) {
        inst_trs(tmp, v3(0,0,0), 0,0, v3(1,1,1));
        tmp->tint[0]=0.2f; tmp->tint[1]=0.8f; tmp->tint[2]=0.9f; tmp->tint[3]=0;
        tmp->extra[0]=2; tmp->extra[1]=0; tmp->extra[2]=0; tmp->extra[3]=0.88f;
    }

    /* Decals: soft character contact shadows + highlight ring on plot or decor placement */
    *dec_off = dl.count;
    tmp = dl_push(&dl);
    if (tmp) {
        inst_trs(tmp, v3(g.player_pos.x, g.player_pos.y + 0.04f, g.player_pos.z), 0, -PI_F*0.5f, v3(1.25f,1.25f,1));
        tmp->tint[0]=0.05f; tmp->tint[1]=0.08f; tmp->tint[2]=0.06f; tmp->tint[3]=0;
        tmp->extra[0]=3; tmp->extra[1]=0; tmp->extra[2]=0; tmp->extra[3]=0.36f;
    }
    for (int i = 0; i < NUM_ANIMALS; ++i) {
        Animal *a = &g.animals[i];
        tmp = dl_push(&dl); if (!tmp) break;
        inst_trs(tmp, v3(a->pos.x, ground_y_at(a->pos.x, a->pos.z)+0.04f, a->pos.z), 0, -PI_F*0.5f, v3(1.22f,1.22f,1));
        tmp->tint[0]=0.05f; tmp->tint[1]=0.08f; tmp->tint[2]=0.06f; tmp->tint[3]=0;
        tmp->extra[0]=3; tmp->extra[1]=0; tmp->extra[2]=0; tmp->extra[3]=0.34f;
    }
    if (g.decor_mode) {
        V3 pp = decor_preview_pos();
        bool bad = is_blocked(pp.x, pp.z) || g.furn_inv[g.decor_type] <= 0;
        tmp = dl_push(&dl);
        if (tmp) {
            float rad = kFurn[g.decor_type].radius * 2.2f;
            inst_trs(tmp, v3(pp.x, pp.y + 0.08f, pp.z), 0, -PI_F*0.5f, v3(rad, rad, 1));
            tmp->tint[0]=bad?1.0f:0.55f; tmp->tint[1]=bad?0.35f:1.0f; tmp->tint[2]=bad?0.35f:0.75f; tmp->tint[3]=0;
            tmp->extra[0]=3; tmp->extra[1]=1; tmp->extra[2]=0.8f; tmp->extra[3]=0.92f;
        }
    } else {
        int pi = find_nearest_plot(2.0f);
        if (pi >= 0) {
            tmp = dl_push(&dl);
            if (tmp) {
                FarmPlot *p = &g.plots[pi];
                inst_trs(tmp, v3(p->x, ground_y_at(p->x, p->z)+0.07f, p->z), 0, -PI_F*0.5f, v3(2.35f,2.35f,1));
                tmp->tint[0]=1.0f; tmp->tint[1]=0.92f; tmp->tint[2]=0.45f; tmp->tint[3]=0;
                tmp->extra[0]=3; tmp->extra[1]=1; tmp->extra[2]=0.6f; tmp->extra[3]=0.85f;
            }
        }
    }
    *dec_cnt = dl.count - *dec_off;

    /* Living atmosphere: butterflies, chimney smoke, night fireflies, particles */
    *gl_off = dl.count;
    static const float bcols[4][3] = {
        {1.0f,0.62f,0.82f}, {0.62f,0.92f,1.0f}, {1.0f,0.90f,0.38f}, {0.84f,0.70f,1.0f}
    };
    for (int i = 0; i < MAX_BUTTERFLIES; ++i) {
        float s = g.bfly_seed[i];
        float bx = sinf(s*0.91f + g.time*0.36f)*15.0f + cosf(g.time*0.9f+s)*2.0f;
        float bz = cosf(s*1.17f + g.time*0.29f)*15.0f + sinf(g.time*0.8f+s)*2.0f;
        float by = terrain_h(bx, bz) + 1.35f + sinf(g.time*2.5f+s)*0.55f;
        float flap = sinf(g.time*15.0f+s)*0.14f + 0.22f;
        const float *bc = bcols[i & 3];
        tmp = dl_push(&dl); if (!tmp) break;
        inst_trs(tmp, v3(bx, by, bz), g.time + s, 0, v3(0.28f, flap*0.42f, 0.16f));
        tmp->tint[0]=bc[0]; tmp->tint[1]=bc[1]; tmp->tint[2]=bc[2]; tmp->tint[3]=0;
        tmp->extra[0]=6; tmp->extra[1]=0; tmp->extra[2]=0.35f; tmp->extra[3]=0.94f;
    }
    /* Cozy curling chimney smoke */
    for (int i = 0; i < 8; ++i) {
        float ph = fmodf(g.time * 0.22f + (float)i / 8.0f, 1.0f);
        float sx = COTTAGE_X + 1.45f + ph * 2.8f + sinf(g.time*0.9f+i)*0.35f;
        float sy = terrain_h(COTTAGE_X, COTTAGE_Z) + 6.2f + ph * 6.5f;
        float sz = COTTAGE_Z + 0.72f + ph * 1.2f;
        float sp = lerpf(0.45f, 1.9f, ph);
        tmp = dl_push(&dl); if (!tmp) break;
        inst_trs(tmp, v3(sx, sy, sz), 0,0, v3(sp, sp*0.8f, sp));
        tmp->tint[0]=0.98f; tmp->tint[1]=0.96f; tmp->tint[2]=0.94f; tmp->tint[3]=0;
        tmp->extra[0]=6; tmp->extra[1]=0; tmp->extra[2]=0.0f; tmp->extra[3]=sinf(ph*PI_F)*0.48f;
    }
    /* Warm fireflies at dusk & night */
    float ff_a = lerpf(0.18f, 0.96f, g.night);
    for (int i = 0; i < MAX_FIREFLIES; ++i) {
        float s = g.ff_seed[i];
        float fx = sinf(s*1.13f + g.time*0.20f)*22.0f;
        float fz = cosf(s*0.77f + g.time*0.16f)*22.0f;
        float fy = terrain_h(fx, fz) + 1.1f + sinf(s + g.time*1.4f)*0.8f;
        float pulse = 0.55f + 0.45f * sinf(g.time*3.4f + s);
        float sz = lerpf(0.06f, 0.16f, g.night) + 0.05f * pulse;
        tmp = dl_push(&dl); if (!tmp) break;
        inst_trs(tmp, v3(fx, fy, fz), 0,0, v3(sz,sz,sz));
        tmp->tint[0]=1.0f; tmp->tint[1]=0.92f; tmp->tint[2]=0.44f; tmp->tint[3]=0;
        tmp->extra[0]=6; tmp->extra[1]=0; tmp->extra[2]=lerpf(0.3f, 1.4f, g.night); tmp->extra[3]=ff_a*pulse;
    }
    /* Particles */
    for (int i = 0; i < MAX_PARTICLES; ++i) {
        Particle *pt = &g.parts[i]; if (!pt->active) continue;
        float a = clampf(pt->life / pt->max_life, 0.0f, 1.0f);
        float sz = pt->size * (0.55f + 0.45f * a);
        tmp = dl_push(&dl); if (!tmp) break;
        inst_trs(tmp, pt->pos, 0,0, v3(sz,sz,sz));
        tmp->tint[0]=pt->color[0]; tmp->tint[1]=pt->color[1]; tmp->tint[2]=pt->color[2]; tmp->tint[3]=0;
        tmp->extra[0]=6; tmp->extra[1]=0; tmp->extra[2]=0.8f; tmp->extra[3]=a;
    }
    *gl_cnt = dl.count - *gl_off;

    /* Crisp Cozy UI Panels + Slug Vector Text */
    *hud_off = dl.count;
    float cx = (float)w * 0.5f, cy = (float)h * 0.5f;

    /* Top-left sanctuary status pill */
    emit_hud_rect(&dl, 178, 38, 326, 48, 0.08f, 0.16f, 0.12f, 0.72f, 0.22f);
    char top_txt[96];
    int hr = (int)(g.day_time * 24.0f) % 24, mn = (int)(g.day_time * 24.0f * 60.0f) % 60;
    snprintf(top_txt, sizeof(top_txt), "DAY %d  %02d:%02d   %d COINS", g.day, hr, mn, g.coins);
    mu_slug_text_2d(slug, top_txt, 178, 38, 17.0f, 0, 0.99f, 0.96f, 0.84f, 1.0f, 0.05f, 0.12f, 0.09f, g.time, true);

    /* Top-right compact key hints pill */
    emit_hud_rect(&dl, (float)w - 196, 38, 362, 42, 0.08f, 0.16f, 0.12f, 0.64f, 0.22f);
    mu_slug_text_2d(slug, "[B] Decor  [T] Time  [F5] Save  [Q/Z] Cam", (float)w - 196, 38, 14.0f, 0,
                    0.90f, 0.96f, 0.86f, 1.0f, 0.05f, 0.12f, 0.09f, g.time, true);

    /* Bottom-center compact seed/decor hotbar */
    if (!g.decor_mode) {
        float slot_w = 104.0f, gap = 8.0f;
        float tot_w = NUM_CROPS * (slot_w + gap) - gap;
        float sx0 = cx - tot_w * 0.5f + slot_w * 0.5f;
        emit_hud_rect(&dl, cx, (float)h - 42, tot_w + 26, 56, 0.08f, 0.16f, 0.12f, 0.72f, 0.20f);
        for (int i = 0; i < NUM_CROPS; ++i) {
            float sx = sx0 + i * (slot_w + gap);
            bool sel = (i == g.selected_seed);
            emit_hud_rect(&dl, sx, (float)h - 42, slot_w, 42,
                          sel ? 0.26f : 0.12f, sel ? 0.44f : 0.22f, sel ? 0.30f : 0.16f, sel ? 0.92f : 0.75f, 0.18f);
            char sb[40]; snprintf(sb, sizeof(sb), "%d %s %d", i+1, kCrops[i].name, g.seeds[i]);
            mu_slug_text_2d(slug, sb, sx, (float)h - 42, 12.0f, 0,
                            sel ? 1.0f : 0.88f, sel ? 0.96f : 0.92f, sel ? 0.72f : 0.86f, 1.0f,
                            0.04f, 0.10f, 0.08f, g.time, true);
        }
    } else {
        float slot_w = 112.0f, gap = 6.0f;
        float tot_w = NUM_FURN_TYPES * (slot_w + gap) - gap;
        float sx0 = cx - tot_w * 0.5f + slot_w * 0.5f;
        emit_hud_rect(&dl, cx, (float)h - 42, tot_w + 22, 56, 0.16f, 0.14f, 0.09f, 0.78f, 0.20f);
        for (int i = 0; i < NUM_FURN_TYPES; ++i) {
            float sx = sx0 + i * (slot_w + gap);
            bool sel = (i == g.decor_type);
            emit_hud_rect(&dl, sx, (float)h - 42, slot_w, 42,
                          sel ? 0.44f : 0.20f, sel ? 0.38f : 0.18f, sel ? 0.22f : 0.14f, sel ? 0.92f : 0.75f, 0.18f);
            char sb[40]; snprintf(sb, sizeof(sb), "%d %s(%d)", i+1, kFurn[i].name, g.furn_inv[i]);
            mu_slug_text_2d(slug, sb, sx, (float)h - 42, 11.0f, 0,
                            sel ? 1.0f : 0.88f, sel ? 0.95f : 0.90f, sel ? 0.72f : 0.84f, 1.0f,
                            0.04f, 0.10f, 0.08f, g.time, true);
        }
    }

    /* Context prompt above hotbar */
    if (g.prompt[0] && g.ui == UI_NONE) {
        emit_hud_rect(&dl, cx, (float)h - 94, 420, 34, 0.08f, 0.16f, 0.12f, 0.72f, 0.25f);
        mu_slug_text_2d(slug, g.prompt, cx, (float)h - 94, 15.0f, 0, 1.0f, 0.95f, 0.68f, 1.0f, 0.05f, 0.12f, 0.09f, g.time, true);
    }

    /* Toast banner */
    if (g.toast_t > 0.0f && g.toast[0]) {
        emit_hud_rect(&dl, cx, 88, 480, 36, 0.16f, 0.30f, 0.20f, 0.84f, 0.25f);
        mu_slug_text_2d(slug, g.toast, cx, 88, 15.0f, 0, 1.0f, 0.98f, 0.86f, 1.0f, 0.05f, 0.14f, 0.09f, g.time, true);
    }

    /* Animal Villager Dialogue Card */
    if (g.ui == UI_CHAT) {
        const AnimalDef *d = &kAnimalDefs[g.chat_animal];
        Animal *a = &g.animals[g.chat_animal];
        emit_hud_rect(&dl, cx, cy + 160, 680, 150, 0.12f, 0.20f, 0.14f, 0.92f, 0.16f);
        emit_hud_rect(&dl, cx - 200, cy + 88, 220, 36, 0.32f, 0.60f, 0.42f, 0.96f, 0.24f);
        char hdr[64];
        char stars[16] = {0};
        for (int s = 0; s < 5; ++s) stars[s] = (s < a->hearts) ? '*' : '.';
        snprintf(hdr, sizeof(hdr), "%s the %s  [%s]", d->name, d->species, stars);
        mu_slug_text_2d(slug, hdr, cx - 200, cy + 88, 15.0f, 0, 1.0f, 0.98f, 0.86f, 1.0f, 0.05f, 0.14f, 0.09f, g.time, true);
        mu_slug_text_2d(slug, g.chat_text, cx, cy + 152, 18.0f, 0, 0.98f, 0.97f, 0.90f, 1.0f, 0.04f, 0.10f, 0.08f, g.time, true);
        mu_slug_text_2d(slug, "[G] Gift Veggie   [F] Follow/Stay   [E] Close", cx, cy + 206, 14.0f, 0,
                        1.0f, 0.90f, 0.56f, 1.0f, 0.04f, 0.10f, 0.08f, g.time, true);
    }

    /* Seed, Harvest & Decor Shop Stall Panel */
    if (g.ui == UI_SHOP) {
        static const char *tabs[3] = { "BUY SEEDS", "SELL CROPS", "BUY DECOR" };
        emit_hud_rect(&dl, cx, cy, 560, 400, 0.11f, 0.18f, 0.13f, 0.94f, 0.12f);
        for (int t = 0; t < 3; ++t) {
            bool act = (t == g.shop_tab);
            emit_hud_rect(&dl, cx - 165 + t * 165, cy - 156, 154, 38,
                          act ? 0.34f : 0.18f, act ? 0.62f : 0.28f, act ? 0.42f : 0.20f, 0.96f, 0.20f);
            mu_slug_text_2d(slug, tabs[t], cx - 165 + t * 165, cy - 156, 14.0f, 0,
                            1.0f, 0.98f, 0.88f, 1.0f, 0.04f, 0.10f, 0.08f, g.time, true);
        }
        int count = (g.shop_tab == 2) ? NUM_FURN_TYPES : NUM_CROPS;
        for (int k = 0; k < count; ++k) {
            float ry = cy - 98 + k * 34.0f;
            emit_hud_rect(&dl, cx, ry, 500, 28, 0.16f, 0.26f, 0.18f, 0.82f, 0.14f);
            char row[96];
            if (g.shop_tab == 0)
                snprintf(row, sizeof(row), "[%d]  %s Seed   -   %d coins   (own %d)", k+1, kCrops[k].name, kCrops[k].seed_cost, g.seeds[k]);
            else if (g.shop_tab == 1)
                snprintf(row, sizeof(row), "[%d]  Sell %s   -   +%d coins   (have %d)", k+1, kCrops[k].name, kCrops[k].sell_price, g.harvest[k]);
            else
                snprintf(row, sizeof(row), "[%d]  %s   -   %d coins   (own %d)", k+1, kFurn[k].name, kFurn[k].cost, g.furn_inv[k]);
            mu_slug_text_2d(slug, row, cx, ry, 14.0f, 0, 0.96f, 0.97f, 0.90f, 1.0f, 0.04f, 0.08f, 0.06f, g.time, true);
        }
        mu_slug_text_2d(slug, "[1-8] Buy/Sell   [S] Sell All   [Tab] Switch Tab   [E] Close",
                        cx, cy + 168, 13.0f, 0, 1.0f, 0.90f, 0.56f, 1.0f, 0.04f, 0.08f, 0.06f, g.time, true);
    }

    *hud_cnt = dl.count - *hud_off;

    /* Floating 3D popups above crops/friends/decor */
    for (int i = 0; i < MAX_POPUPS; ++i) {
        Popup3D *pp = &g.popups[i]; if (!pp->active) continue;
        float a = clampf(pp->life / pp->max_life, 0.0f, 1.0f);
        mu_slug_text_3d(slug, pp->text, pp->pos.x, pp->pos.y, pp->pos.z, 0.36f, 0,
                        pp->color[0], pp->color[1], pp->color[2], a, 0.05f, 0.10f, 0.08f, g.time);
    }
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
    clover_audio_init();

    Platform platform = {0};
    if (!init_platform(&platform, &(PlatformDesc){
        .title = "CLOVER HAVEN -- Cozy Vegan Animal Sanctuary", .width = 1280, .height = 720, .resizable = true,
    })) {
        fprintf(stderr, "clover_haven: init_platform failed\n");
        return 1;
    }

    Ctx ctx = {0};
    GpuStatus st = init_ctx_platform(&ctx, &platform, &(CtxDesc){ .app_name = "clover_haven" });
    if (st != STATUS_OK) { fprintf(stderr, "clover_haven: init_ctx failed: %s\n", status_str(st)); shutdown_platform(&platform); return 1; }
    st = create_swapchain(&ctx, &(SwapchainDesc){
        .width = platform.width, .height = platform.height,
        .color_format = FORMAT_UNDEFINED, .present_mode = PRESENT_MODE_FIFO,
    });
    if (st != STATUS_OK) { fprintf(stderr, "clover_haven: swapchain failed\n"); shutdown_ctx(&ctx); shutdown_platform(&platform); return 1; }

    Shader shader = create_shader_slang(&ctx, "shaders/clover_haven.slang");
    if (!shader.h) { fprintf(stderr, "clover_haven: failed to load shaders/clover_haven.slang\n"); return 1; }

    Pipeline pipe_shadow = create_pipeline(&ctx, &(PipelineDesc){
        .shader = shader, .num_colors = 0, .depth_format = FORMAT_D32_SFLOAT,
        .topology_class = TOPOLOGY_CLASS_TRIANGLE, .debug_name = "clover_shadow",
    });
    Pipeline pipe_opaque = create_pipeline(&ctx, &(PipelineDesc){
        .shader = shader, .num_colors = 1, .color_formats[0] = ctx.swapchain.cold.format,
        .depth_format = FORMAT_D32_SFLOAT, .blend[0] = blend_preset(BLEND_DISABLED),
        .topology_class = TOPOLOGY_CLASS_TRIANGLE, .debug_name = "clover_opaque",
    });
    Pipeline pipe_alpha = create_pipeline(&ctx, &(PipelineDesc){
        .shader = shader, .num_colors = 1, .color_formats[0] = ctx.swapchain.cold.format,
        .depth_format = FORMAT_D32_SFLOAT, .blend[0] = blend_preset(BLEND_ALPHA),
        .topology_class = TOPOLOGY_CLASS_TRIANGLE, .debug_name = "clover_alpha",
    });

    SlugCtx slug = {0};
    mu_slug_init(&slug, &ctx, ctx.swapchain.cold.format, FORMAT_D32_SFLOAT, "shaders/mu_slug.slang");

    ImageView shadow_view = {0};
    Image shadow_img = create_image(&ctx, &(ImageDesc){
        .width = SHADOW_MAP_RES, .height = SHADOW_MAP_RES, .format = FORMAT_D32_SFLOAT,
        .usage = IMAGE_USAGE_DEPTH_ATTACHMENT | IMAGE_USAGE_SAMPLED, .debug_name = "clover_shadow_map",
    }, &shadow_view);
    Sampler shadow_samp = create_sampler(&ctx, &(SamplerDesc){
        .linear_filter = true, .repeat = false, .compare_enable = true,
        .compare_op = COMPARE_GREATER, .debug_name = "clover_shadow_samp",
    });
    uint32_t shadow_tex_slot = image_view_srv(&ctx, shadow_view);
    uint32_t shadow_samp_slot = 0u;
    sampler_bind(&ctx, shadow_samp, &shadow_samp_slot);
    bindless_flush(&ctx);

    uint64_t vb_bytes = (uint64_t)g_all_vcnt * sizeof(CloverVertex);
    uint64_t ib_bytes = (uint64_t)g_all_icnt * sizeof(uint32_t);
    Buffer vb = create_buffer(&ctx, &(BufferDesc){
        .size_bytes = vb_bytes, .usage = BUFFER_USAGE_SHADER_DEVICE_ADDRESS | BUFFER_USAGE_STORAGE,
        .memory = MEM_HOST_UPLOAD, .debug_name = "clover_verts",
    });
    Buffer ib = create_buffer(&ctx, &(BufferDesc){
        .size_bytes = ib_bytes, .usage = BUFFER_USAGE_SHADER_DEVICE_ADDRESS | BUFFER_USAGE_STORAGE,
        .memory = MEM_HOST_UPLOAD, .debug_name = "clover_indices",
    });
    memcpy(buffer_map(&ctx, vb), g_all_verts, vb_bytes); buffer_unmap(&ctx, vb);
    memcpy(buffer_map(&ctx, ib), g_all_idxs,  ib_bytes); buffer_unmap(&ctx, ib);
    uint64_t vb_addr = buffer_address(&ctx, vb);
    uint64_t ib_addr = buffer_address(&ctx, ib);

    uint64_t inst_slot_bytes = (uint64_t)MAX_INSTANCES * sizeof(CloverInstance);
    Buffer inst_buf = create_buffer(&ctx, &(BufferDesc){
        .size_bytes = inst_slot_bytes * MU_VK_FRAMES_IN_FLIGHT,
        .usage = BUFFER_USAGE_SHADER_DEVICE_ADDRESS | BUFFER_USAGE_STORAGE,
        .memory = MEM_HOST_UPLOAD, .debug_name = "clover_instances",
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
            if (g.ui != UI_NONE) g.ui = UI_NONE;
            else if (g.decor_mode) g.decor_mode = false;
            else break;
        }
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
                .usage = IMAGE_USAGE_DEPTH_ATTACHMENT, .debug_name = "clover_depth",
            }, &depth_view);
            depth_w = w; depth_h = h;
        }

        V3 look = v3(g.player_pos.x, g.player_pos.y + 1.0f, g.player_pos.z);
        float c_view[16], c_proj[16];
        m4_look_at(c_view, g.cam_pos, look, v3(0,1,0));
        m4_persp_rz(c_proj, 48.0f * PI_F / 180.0f, (float)w / (float)h, 0.25f);
        m4_mul(g.view_proj, c_proj, c_view);

        float l_view[16], l_proj[16], l_vp[16];
        V3 l_focus = v3(g.player_pos.x, 0.0f, g.player_pos.z);
        m4_look_at(l_view, v3_add(l_focus, v3_scale(g.sun_dir, 46.0f)), l_focus, v3(0,1,0));
        m4_ortho_rz(l_proj, -30.0f, 30.0f, -30.0f, 30.0f, 6.0f, 96.0f);
        m4_mul(l_vp, l_proj, l_view);

        ImageView color_view = {0};
        Cmd *cmd = frame_begin(&ctx, &color_view);
        if (!cmd) continue;
        uint32_t frame_slot = ctx.hot.frame_slot;

        CloverInstance *insts = (CloverInstance *)(inst_base_ptr + (uint64_t)frame_slot * inst_slot_bytes);
        uint64_t slot_addr = inst_base_addr + (uint64_t)frame_slot * inst_slot_bytes;
        mu_slug_begin(&slug, frame_slot);

        uint32_t terr_i=0, sky_i=0, water_i=0, dec_off=0, dec_cnt=0, gl_off=0, gl_cnt=0, hud_off=0, hud_cnt=0;
        build_scene(insts, w, h, &terr_i, &sky_i, &water_i, &dec_off, &dec_cnt, &gl_off, &gl_cnt, &hud_off, &hud_cnt, &slug);

        /* Pass 1: Directional Shadow Map */
        {
            CloverFrameUbo s_ubo = {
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
                CloverPush pc = { vb_addr, ib_addr, slot_addr + (uint64_t)g_sh_off[m]*sizeof(CloverInstance), kCloverMeshInfo[m].first_index, 0 };
                cmd_push_constants(cmd, 0u, &pc, sizeof(pc));
                cmd_draw(cmd, kCloverMeshInfo[m].index_count, g_sh_cnt[m], 0, 0);
            }
            pass_end(cmd);
            ImageBarrier to_read = {
                .img=shadow_img, .aspect=ASPECT_DEPTH, .src_stage=STAGE_EARLY_FRAGMENT_TESTS|STAGE_LATE_FRAGMENT_TESTS,
                .src_access=ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE, .dst_stage=STAGE_FRAGMENT_SHADER, .dst_access=ACCESS_SHADER_READ,
                .new_layout=LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            };
            cmd_barrier(cmd, &(BarrierDesc){ .images=&to_read, .num_image_barriers=1 });
        }

        /* Pass 2: Main sunlit sanctuary render */
        const float *vp = g.view_proj;
        CloverFrameUbo ubo = {
            .vp0={vp[0],vp[1],vp[2],vp[3]}, .vp1={vp[4],vp[5],vp[6],vp[7]},
            .vp2={vp[8],vp[9],vp[10],vp[11]}, .vp3={vp[12],vp[13],vp[14],vp[15]},
            .lvp0={l_vp[0],l_vp[1],l_vp[2],l_vp[3]}, .lvp1={l_vp[4],l_vp[5],l_vp[6],l_vp[7]},
            .lvp2={l_vp[8],l_vp[9],l_vp[10],l_vp[11]}, .lvp3={l_vp[12],l_vp[13],l_vp[14],l_vp[15]},
            .cam_pos={g.cam_pos.x, g.cam_pos.y, g.cam_pos.z, g.time},
            .sun_dir={g.sun_dir.x, g.sun_dir.y, g.sun_dir.z, g.night},
            .resolution={(float)w, (float)h, POND_CX, POND_CZ},
            .shadow_info={(float)shadow_tex_slot, (float)shadow_samp_slot, 1.0f, 1.0f/(float)SHADOW_MAP_RES},
            .sky_zenith={g.sky_zenith[0], g.sky_zenith[1], g.sky_zenith[2], POND_R},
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

        cmd_bind_pipeline(cmd, pipe_opaque);
        DrawState st_op = { .cull=CULL_BACK, .front_face=FRONT_CCW, .depth_compare=COMPARE_GREATER };
        cmd_set_state(cmd, &st_op);
        {
            CloverPush pc = { vb_addr, ib_addr, slot_addr + (uint64_t)terr_i*sizeof(CloverInstance), g_terr_mesh.first_index, 0 };
            cmd_push_constants(cmd, 0u, &pc, sizeof(pc));
            cmd_draw(cmd, g_terr_mesh.index_count, 1, 0, 0);
        }
        for (int m = 0; m < MESH_COUNT; ++m) {
            if (!g_op_cnt[m]) continue;
            CloverPush pc = { vb_addr, ib_addr, slot_addr + (uint64_t)g_op_off[m]*sizeof(CloverInstance), kCloverMeshInfo[m].first_index, 0 };
            cmd_push_constants(cmd, 0u, &pc, sizeof(pc));
            cmd_draw(cmd, kCloverMeshInfo[m].index_count, g_op_cnt[m], 0, 0);
        }

        /* Sky Dome */
        {
            DrawState st_sky = { .cull=CULL_NONE, .depth_compare=COMPARE_GREATER, .depth_write_off=1 };
            cmd_set_state(cmd, &st_sky);
            CloverPush pc = { vb_addr, ib_addr, slot_addr + (uint64_t)sky_i*sizeof(CloverInstance), kCloverMeshInfo[MESH_SPHERE].first_index, 0 };
            cmd_push_constants(cmd, 0u, &pc, sizeof(pc));
            cmd_draw(cmd, kCloverMeshInfo[MESH_SPHERE].index_count, 1, 0, 0);
        }

        /* Alpha pass: pond water, decals, glow orbs */
        cmd_bind_pipeline(cmd, pipe_alpha);
        DrawState st_al = { .cull=CULL_NONE, .front_face=FRONT_CCW, .depth_compare=COMPARE_GREATER, .depth_write_off=1 };
        cmd_set_state(cmd, &st_al);
        {
            CloverPush pc = { vb_addr, ib_addr, slot_addr + (uint64_t)water_i*sizeof(CloverInstance), g_water_mesh.first_index, 0 };
            cmd_push_constants(cmd, 0u, &pc, sizeof(pc));
            cmd_draw(cmd, g_water_mesh.index_count, 1, 0, 0);
        }
        if (dec_cnt > 0) {
            CloverPush pc = { vb_addr, ib_addr, slot_addr + (uint64_t)dec_off*sizeof(CloverInstance), kCloverMeshInfo[MESH_QUAD].first_index, 0 };
            cmd_push_constants(cmd, 0u, &pc, sizeof(pc));
            cmd_draw(cmd, kCloverMeshInfo[MESH_QUAD].index_count, dec_cnt, 0, 0);
        }
        if (gl_cnt > 0) {
            CloverPush pc = { vb_addr, ib_addr, slot_addr + (uint64_t)gl_off*sizeof(CloverInstance), kCloverMeshInfo[MESH_SPHERE].first_index, 0 };
            cmd_push_constants(cmd, 0u, &pc, sizeof(pc));
            cmd_draw(cmd, kCloverMeshInfo[MESH_SPHERE].index_count, gl_cnt, 0, 0);
        }
        if (hud_cnt > 0) {
            DrawState st_hud = { .cull=CULL_NONE, .depth_compare=COMPARE_ALWAYS, .depth_write_off=1 };
            cmd_set_state(cmd, &st_hud);
            CloverPush pc = { vb_addr, ib_addr, slot_addr + (uint64_t)hud_off*sizeof(CloverInstance), kCloverMeshInfo[MESH_QUAD].first_index, 0 };
            cmd_push_constants(cmd, 0u, &pc, sizeof(pc));
            cmd_draw(cmd, kCloverMeshInfo[MESH_QUAD].index_count, hud_cnt, 0, 0);
        }

        V3 cr_v = v3_norm(v3_cross(g.cam_fwd, v3(0,1,0)));
        V3 cu_v = v3_cross(cr_v, g.cam_fwd);
        float cr[3] = { cr_v.x, cr_v.y, cr_v.z };
        float cu[3] = { cu_v.x, cu_v.y, cu_v.z };
        mu_slug_flush(&slug, &ctx, cmd, vp, cr, cu, (float)w, (float)h, g.time);

        pass_end(cmd);
        frame_end(&ctx);

        frame_count++;
        if (max_frames > 0 && frame_count >= max_frames) {
            printf("clover_haven: completed %d frames cleanly (coins=%d, animals=%d, plots=%d)\n",
                   frame_count, g.coins, NUM_ANIMALS, NUM_PLOTS);
            break;
        }
    }

    if (max_frames == 0) save_game();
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
    clover_audio_shutdown();
    free(g_all_verts);
    free(g_all_idxs);
    return 0;
}
