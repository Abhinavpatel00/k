#ifndef SUNBEAM_VALE_GAME_H
#define SUNBEAM_VALE_GAME_H

#include "mu_vk.h"
#include "mu_platform.h"
#include "mu_gltf.h"
#include "mu_slug.h"

#include <stdbool.h>
#include <stdint.h>

#define SV_GRID_W       36
#define SV_GRID_H       28
#define SV_TILE_SIZE    2.0f

#define SV_WORLD_W      ((float)SV_GRID_W * SV_TILE_SIZE)
#define SV_WORLD_H      ((float)SV_GRID_H * SV_TILE_SIZE)

#define SV_MAX_HOTELS   16
#define SV_MAX_CRATES   512
#define SV_MAX_GUESTS   96
#define SV_MAX_TREES    128
#define SV_MAX_LANTERNS 64
#define SV_MAX_POPUPS   64
#define SV_MAX_UI_QUADS 256

#define SV_SAVE_PATH    "sunbeam_vale.sav"

typedef enum SvDir {
    DIR_N = 0, /* (0, -1), yaw = 0 */
    DIR_E = 1, /* (+1, 0), yaw = -PI/2 */
    DIR_S = 2, /* (0, +1), yaw = PI */
    DIR_W = 3  /* (-1, 0), yaw = +PI/2 */
} SvDir;

typedef enum SvTerrain {
    TERR_GRASS   = 0,
    TERR_WATER   = 1,
    TERR_PATH    = 2,
    TERR_FERTILE = 3,
    TERR_BRIDGE  = 4,
    TERR_CLIFF   = 5
} SvTerrain;

typedef enum SvBldgKind {
    BLDG_NONE = 0,
    BLDG_BELT,
    BLDG_SPLITTER,
    BLDG_FARM_HERB,
    BLDG_FARM_GRAIN,
    BLDG_KITCHEN,
    BLDG_ROASTERY,
    BLDG_SPA,
    BLDG_HOTEL,
    BLDG_HOTEL_PART /* occupied footprint tiles of a 2x2 hotel */
} SvBldgKind;

typedef enum SvTool {
    TOOL_INSPECT = 0,
    TOOL_BELT,
    TOOL_SPLITTER,
    TOOL_FARM_HERB,
    TOOL_FARM_GRAIN,
    TOOL_KITCHEN,
    TOOL_ROASTERY,
    TOOL_SPA,
    TOOL_HOTEL,
    TOOL_COUNT
} SvTool;

typedef enum SvItemKind {
    ITEM_NONE = 0,
    ITEM_HERB,    /* Fresh Figs & Herbs */
    ITEM_GRAIN,   /* Oat & Soy Grain */
    ITEM_MEZZE,   /* Artisan Tofu & Fig Mezze (28c) */
    ITEM_PASTRY,  /* Matcha Oat Tart (34c) */
    ITEM_TEA,     /* Botanical Calm Tea (24c) */
    ITEM_COUNT
} SvItemKind;

typedef enum SvMeshId {
    MESH_HOTEL = 0,
    MESH_FARM,
    MESH_KITCHEN,
    MESH_ROASTERY,
    MESH_SPA,
    MESH_BELT,
    MESH_SPLITTER,
    MESH_GUEST,
    MESH_CRATE,
    MESH_TREE,
    MESH_LANTERN,
    MESH_COUNT
} SvMeshId;

typedef enum SvSfx {
    SFX_NONE = 0,
    SFX_PLACE,
    SFX_REMOVE,
    SFX_CRAFT,
    SFX_SERVE,
    SFX_CHECKIN,
    SFX_BUILD_HOTEL,
    SFX_ERROR,
    SFX_DAWN
} SvSfx;

typedef struct SvTile {
    uint8_t terrain;      /* SvTerrain */
    uint8_t bldg;         /* SvBldgKind */
    uint8_t dir;          /* SvDir */
    uint8_t split_rr;     /* round-robin index for splitters */
    int16_t hotel_id;     /* index into hotels[], or -1 */
    uint8_t in_a;         /* input buffer count 1 (herb/grain) */
    uint8_t in_b;         /* input buffer count 2 (grain) */
    uint8_t out_item;     /* ready output crate waiting to push */
    uint8_t reserved;
    float   timer;        /* harvest/craft progress */
    float   pulse;        /* visual pop animation 0..1 */
} SvTile;

typedef struct SvCrate {
    bool    active;
    uint8_t kind;         /* SvItemKind */
    uint8_t dir;          /* travel direction */
    int16_t tx, ty;       /* current tile */
    float   prog;         /* 0..1 progress across tile */
    float   wx, wz;       /* interpolated world XZ */
    float   bob_phase;
} SvCrate;

typedef struct SvHotel {
    bool     active;
    int16_t  tx, ty;      /* top-left tile of 2x2 footprint */
    char     name[32];
    uint8_t  craving;     /* primary SvItemKind requested */
    uint8_t  stock_mezze;
    uint8_t  stock_pastry;
    uint8_t  stock_tea;
    uint8_t  guests_inside;
    uint8_t  capacity;
    uint8_t  stars;       /* 1..5 */
    uint32_t served_total;
    float    crave_timer;
    float    serve_anim;
} SvHotel;

typedef enum SvGuestState {
    GUEST_WALK_TO_HOTEL = 0,
    GUEST_STAYING,
    GUEST_LEAVING
} SvGuestState;

typedef struct SvGuest {
    bool    active;
    uint8_t state;
    int16_t hotel_id;
    uint8_t want_item;
    float   wx, wz;
    float   yaw;
    float   speed;
    float   stay_timer;
    float   patience;     /* 0..1 */
    float   bob_phase;
    float   tint[3];      /* cozy linen/coat outfit color */
} SvGuest;

typedef struct SvProp {
    float x, z;
    float yaw;
    float scale;
    uint8_t variant;
} SvProp;

typedef struct SvPopup {
    bool  active;
    float wx, wy, wz;
    float life;
    float max_life;
    char  text[24];
    float color[3];
} SvPopup;

typedef struct SvAudioState SvAudioState;

typedef struct SvGame {
    SvTile   grid[SV_GRID_H][SV_GRID_W];
    SvHotel  hotels[SV_MAX_HOTELS];
    int      hotel_count;
    SvCrate  crates[SV_MAX_CRATES];
    SvGuest  guests[SV_MAX_GUESTS];
    SvProp   trees[SV_MAX_TREES];
    int      tree_count;
    SvProp   lanterns[SV_MAX_LANTERNS];
    int      lantern_count;
    SvPopup  popups[SV_MAX_POPUPS];

    /* Economy & day loop */
    int32_t  coins;
    int32_t  served_total;
    int32_t  day;
    float    day_time;    /* 0..1 (0.0 dawn, 0.35 noon, 0.72 dusk, 0.90 lantern eve) */
    float    elapsed;
    int      speed_mul;   /* 1, 2, 3 */
    bool     paused;
    float    guest_spawn_t;
    int      focus_hotel;
    uint32_t rng;

    /* Tools & hover */
    SvTool   tool;
    SvDir    build_dir;
    int      hover_tx, hover_ty;
    bool     hover_valid;
    int      selected_hotel;
    int      selected_tx, selected_ty;
    bool     has_selection;
    char     toast[64];
    float    toast_t;

    /* Camera (orbiting sunlit diorama over large valley) */
    float    cam_tx, cam_tz;
    float    cam_yaw;
    float    cam_pitch;
    float    cam_dist;
    float    cam_pos[3];
    float    cam_right[3];
    float    cam_up[3];
    float    view_proj[16];
    float    light_vp[16];

    /* Audio callback hook */
    SvAudioState *audio;
    bool     muted;
    SvSfx    pending_sfx[16];
    int      pending_sfx_n;
} SvGame;

/* ----------------------------------------------------------------------- */
/* GPU renderer structures                                                 */
/* ----------------------------------------------------------------------- */

typedef struct SvVertex {
    float pos[3];
    float normal[3];
    float uv[2];
    float color[4];
} SvVertex; /* 48 bytes == MuGltfVertex */

typedef struct SvSubMesh {
    uint32_t first_index;
    uint32_t index_count;
    uint32_t vertex_offset;
    float    color[4];
    float    metallic;
    float    roughness;
    bool     emissive;
    bool     is_water;
} SvSubMesh;

#define SV_MAX_SUBMESHES 64

typedef struct SvMesh {
    Buffer    vbuf;
    Buffer    ibuf;
    uint64_t  vaddr;
    uint64_t  iaddr;
    SvSubMesh subs[SV_MAX_SUBMESHES];
    uint32_t  sub_count;
    float     bounds_min[3];
    float     bounds_max[3];
} SvMesh;

typedef struct SvInstanceGpu {
    float model[16];
    float tint[4];
    float meta[4]; /* x=emissive, y=gloss, z=wind_sway, w=highlight */
} SvInstanceGpu; /* 96 bytes */

typedef struct SvFrameUboGpu {
    float view_proj[16];
    float light_vp[16];
    float sun_dir_time[4];
    float sun_color_dusk[4];
    float sky_top_shadow[4];
    float sky_hor_samp[4];
    float cam_pos_pad[4];
} SvFrameUboGpu;

typedef struct SvUiQuadGpu {
    float rect[4];
    float color[4];
    float border[4];
    float params[4];
} SvUiQuadGpu;

typedef struct SvRenderer {
    Shader    sh_shadow;
    Shader    sh_world;
    Shader    sh_ui;
    Pipeline  pipe_shadow;
    Pipeline  pipe_world;
    Pipeline  pipe_ui;

    Image     depth_img;
    ImageView depth_view;
    Image     shadow_img;
    ImageView shadow_view;
    Sampler   shadow_sampler;
    uint32_t  shadow_srv_slot;
    uint32_t  shadow_smp_slot;
    uint32_t  win_w, win_h;
    Format    color_fmt;

    SvMesh    meshes[MESH_COUNT];
    SvMesh    terrain_mesh;
    SvMesh    water_mesh;

    Buffer    inst_buf[MU_VK_FRAMES_IN_FLIGHT];
    uint8_t  *inst_map[MU_VK_FRAMES_IN_FLIGHT];
    uint64_t  inst_addr[MU_VK_FRAMES_IN_FLIGHT];
    uint32_t  inst_cap;

    Buffer    ui_buf[MU_VK_FRAMES_IN_FLIGHT];
    uint8_t  *ui_map[MU_VK_FRAMES_IN_FLIGHT];
    uint64_t  ui_addr[MU_VK_FRAMES_IN_FLIGHT];

    SlugCtx   slug;
} SvRenderer;

/* ----------------------------------------------------------------------- */
/* Simulation API (sim.c)                                                  */
/* ----------------------------------------------------------------------- */

void        sv_sim_init(SvGame *g);
void        sv_sim_tick(SvGame *g, float dt);
int         sv_tool_cost(SvTool tool);
const char *sv_tool_name(SvTool tool);
const char *sv_item_name(SvItemKind item);
void        sv_item_color(SvItemKind item, float out[3]);
bool        sv_can_place(const SvGame *g, int tx, int ty, SvTool tool);
bool        sv_place_tool(SvGame *g, int tx, int ty, SvTool tool, SvDir dir);
bool        sv_remove_at(SvGame *g, int tx, int ty);
void        sv_toast(SvGame *g, const char *msg);
void        sv_push_sfx(SvGame *g, SvSfx sfx);
void        sv_tile_to_world(int tx, int ty, float *ox, float *oz);
void        sv_world_to_tile(float wx, float wz, int *tx, int *ty);
float       sv_dir_yaw(SvDir d);
void        sv_dir_delta(SvDir d, int *dx, int *dy);
bool        sv_save_game(const SvGame *g, const char *path);
bool        sv_load_game(SvGame *g, const char *path);

/* ----------------------------------------------------------------------- */
/* Audio API (audio.c)                                                     */
/* ----------------------------------------------------------------------- */

SvAudioState *sv_audio_start(void);
void          sv_audio_stop(SvAudioState *a);
void          sv_audio_play(SvAudioState *a, SvSfx sfx);
void          sv_audio_set_params(SvAudioState *a, float dusk, bool muted);

/* ----------------------------------------------------------------------- */
/* Renderer API (render.c)                                                 */
/* ----------------------------------------------------------------------- */

bool sv_render_init(SvRenderer *r, Ctx *ctx, uint32_t w, uint32_t h, Format color_fmt, const SvGame *g);
void sv_render_resize(SvRenderer *r, Ctx *ctx, uint32_t w, uint32_t h);
void sv_render_shutdown(SvRenderer *r, Ctx *ctx);
void sv_render_update_camera(SvGame *g, uint32_t w, uint32_t h);
bool sv_render_pick_tile(const SvGame *g, float mx, float my, uint32_t w, uint32_t h, int *tx, int *ty);
void sv_render_frame(SvRenderer *r, Ctx *ctx, Cmd *cmd, ImageView swap_view, uint32_t slot, SvGame *g);

#endif /* SUNBEAM_VALE_GAME_H */
