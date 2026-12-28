#ifndef MOSSGLADE_GAME_H
#define MOSSGLADE_GAME_H

#include "mu_vk.h"
#include "mu_platform.h"
#include "mu_gltf.h"
#include "mu_slug.h"

#include <stdbool.h>
#include <stdint.h>

#define MG_PI           3.14159265359f
#define MG_WORLD_RADIUS 24.0f
#define MG_TERR_RES     64

#define MG_MAX_WALLS    128
#define MG_MAX_WALL_PTS 48
#define MG_MAX_COTTAGES 48
#define MG_MAX_TOWERS   48
#define MG_MAX_WINDOWS  192
#define MG_MAX_PATHS    96
#define MG_MAX_PATH_PTS 32
#define MG_MAX_PROPS    512
#define MG_MAX_PARTICLES 320
#define MG_MAX_BIRDS    12
#define MG_MAX_MOTES    64
#define MG_MAX_UI_QUADS 192

#define MG_MAX_PROC_VERTS 393216u
#define MG_MAX_PROC_IDXS  786432u
#define MG_MAX_INSTS      4096u

#define MG_PALETTE_COUNT  5
#define MG_MOOD_COUNT     4

typedef enum MgTool {
    TOOL_WALL = 0,     /* Drag curved crenellated stone wall (auto-arches over paths/brook!) */
    TOOL_COTTAGE,      /* Click/drag cozy gabled cottage with chimney, windows, door */
    TOOL_TOWER,        /* Click/drag round turret with conical spire & banner */
    TOOL_WINDOW,       /* Click any wall, cottage or tower to pop in a cozy window! */
    TOOL_PATH,         /* Drag cobbled garden path (carves arches under walls!) */
    TOOL_GARDEN,       /* Scatter lush trees, bushes, flowers */
    TOOL_PROPS,        /* Place lanterns, wishing well, bench, mossy rocks */
    TOOL_TERRAIN,      /* Gently raise/lower hills (Shift lowers) */
    TOOL_ERASE,        /* Gently pop & remove hovered building/window/prop */
    TOOL_COUNT
} MgTool;

typedef enum MgPropKind {
    PROP_OAK = 0,
    PROP_CYPRESS,
    PROP_BUSH,
    PROP_FLOWERS,
    PROP_LANTERN,
    PROP_WELL,
    PROP_BENCH,
    PROP_ROCKS,
    PROP_KIND_COUNT
} MgPropKind;

typedef enum MgMeshId {
    MESH_OAK = 0,
    MESH_CYPRESS,
    MESH_BUSH,
    MESH_FLOWERS,
    MESH_CHIMNEY,
    MESH_WINDOW,
    MESH_WINDOW_TALL,
    MESH_WINDOW_ROUND,
    MESH_DOOR,
    MESH_LANTERN,
    MESH_BANNER,
    MESH_WELL,
    MESH_BENCH,
    MESH_ROCKS,
    MESH_COUNT
} MgMeshId;

typedef enum MgMatTag {
    TAG_SOLID   = 0,
    TAG_WATER   = 1,
    TAG_FOLIAGE = 2,
    TAG_STONE   = 3,
    TAG_ROOF    = 4,
    TAG_PLASTER = 5,
    TAG_SMOKE   = 6
} MgMatTag;

typedef enum MgSfx {
    SFX_NONE = 0,
    SFX_STONE,
    SFX_ROOF,
    SFX_LEAF,
    SFX_POP,
    SFX_ARCH,
    SFX_CHIME
} MgSfx;

/* 48 bytes matching shaders/mg_world.slang Vertex */
typedef struct MgVertex {
    float pos[3];
    float normal[3];
    float uv[2];    /* x = height above ground, y = baked AO [0..1] */
    float color[4]; /* rgb = linear color, a = MgMatTag */
} MgVertex;

typedef struct MgSubmesh {
    uint32_t first_index;
    uint32_t index_count;
    uint32_t vertex_offset;
    float    base_color[3];
    float    emissive;
    float    roughness;
    float    tag;
} MgSubmesh;

typedef struct MgMesh {
    Buffer    vbuf;
    Buffer    ibuf;
    uint64_t  vert_addr;
    uint64_t  idx_addr;
    uint32_t  vertex_count;
    uint32_t  index_count;
    MgSubmesh subs[16];
    uint32_t  sub_count;
    bool      valid;
} MgMesh;

typedef struct MgInstance {
    float model[16];
    float tint[4];  /* rgb, a = tag override (<0 keep vertex tag) */
    float meta[4];  /* x = emissive mul, y = gloss bias, z = wind sway, w = alpha/ghost */
} MgInstance;

typedef struct MgWall {
    float    pts[MG_MAX_WALL_PTS][2]; /* x, z control points */
    int      pt_count;
    float    height;
    float    thickness;
    uint8_t  palette;
    uint8_t  crenellated;
    uint8_t  closed;    /* 1 if loop snapped closed */
    uint8_t  alive;
    float    pop;       /* spring animation 0 -> 1 */
    float    pop_vel;
    uint32_t seed;
} MgWall;

typedef struct MgCottage {
    float    x, z;
    float    w, d;      /* footprint width & depth */
    float    h;         /* wall height */
    float    yaw;
    uint8_t  palette;
    uint8_t  roof_palette;
    uint8_t  alive;
    uint8_t  has_chimney;
    float    chim_x, chim_y, chim_z; /* computed world chimney top for smoke */
    float    pop;
    float    pop_vel;
    uint32_t seed;
} MgCottage;

typedef struct MgTower {
    float    x, z;
    float    radius;
    float    h;
    uint8_t  palette;
    uint8_t  roof_palette;
    uint8_t  has_spire; /* 1 = conical spire + banner, 0 = flat battlements */
    uint8_t  alive;
    float    pop;
    float    pop_vel;
    uint32_t seed;
} MgTower;

typedef struct MgWindow {
    float   x, y, z;
    float   yaw;
    float   scale;
    uint8_t style;  /* 0 = arch+shutters+flowerbox, 1 = tall gothic lancet, 2 = round attic */
    uint8_t alive;
    float   pop;
    float   pop_vel;
} MgWindow;

typedef struct MgPath {
    float   pts[MG_MAX_PATH_PTS][2];
    int     pt_count;
    float   width;
    uint8_t alive;
} MgPath;

typedef struct MgProp {
    float    x, z;
    float    yaw;
    float    scale;
    uint8_t  kind;     /* MgPropKind */
    uint8_t  alive;
    float    pop;
    float    pop_vel;
    uint32_t seed;
} MgProp;

/* Placed decorative sculta attachment emitted by procedural architecture */
typedef struct MgAttach {
    uint8_t mesh_id;   /* MgMeshId */
    float   x, y, z;
    float   yaw;
    float   scale;
    float   tint[3];
    float   emissive;
    float   sway;
    float   alpha;
} MgAttach;

#define MG_MAX_ATTACH 1024

typedef struct MgParticle {
    float   x, y, z;
    float   vx, vy, vz;
    float   life, max_life;
    float   size;
    float   color[3];
    uint8_t kind; /* 0 = sparkle, 1 = smoke puff, 2 = stone dust, 3 = petal */
    uint8_t alive;
} MgParticle;

typedef struct MgBird {
    float cx, cy, cz;
    float radius;
    float speed;
    float phase;
    float color[3];
    float flap_speed;
} MgBird;

typedef struct MgMote {
    float x, y, z;
    float phase;
    float speed;
} MgMote;

typedef enum MgUndoKind {
    UNDO_WALL = 0,
    UNDO_COTTAGE,
    UNDO_TOWER,
    UNDO_WINDOW,
    UNDO_PATH,
    UNDO_PROP
} MgUndoKind;

typedef struct MgUndoEntry {
    uint8_t kind;
    int16_t index;
} MgUndoEntry;

#define MG_MAX_UNDO 128

typedef struct MgSfxEvent {
    uint8_t kind;
    float   pitch;
} MgSfxEvent;

#define MG_MAX_SFX 16

typedef struct MgMoodPreset {
    const char *name;
    float sun_dir[3];
    float sun_color[3];
    float sky_top[3];
    float sky_hor[3];
    float fog_color[3];
    float fog_density;
    float dusk;
    float glow_mul;
} MgMoodPreset;

typedef struct MgPalette {
    const char *name;
    float wall_col[3];
    float roof_col[3];
    float trim_col[3];
} MgPalette;

typedef struct MgGame {
    /* World structures */
    float     terr_h[MG_TERR_RES * MG_TERR_RES];
    float     terr_path[MG_TERR_RES * MG_TERR_RES];
    float     terr_water[MG_TERR_RES * MG_TERR_RES];
    float     terr_base_y;

    MgWall    walls[MG_MAX_WALLS];
    int       wall_count;
    MgCottage cottages[MG_MAX_COTTAGES];
    int       cottage_count;
    MgTower   towers[MG_MAX_TOWERS];
    int       tower_count;
    MgWindow  windows[MG_MAX_WINDOWS];
    int       window_count;
    MgPath    paths[MG_MAX_PATHS];
    int       path_count;
    MgProp    props[MG_MAX_PROPS];
    int       prop_count;

    /* Undo stack */
    MgUndoEntry undo_stack[MG_MAX_UNDO];
    int         undo_count;

    /* Ambient life */
    MgParticle particles[MG_MAX_PARTICLES];
    MgBird     birds[MG_MAX_BIRDS];
    MgMote     motes[MG_MAX_MOTES];

    /* Procedural attachments rebuilt alongside proc geometry */
    MgAttach   attaches[MG_MAX_ATTACH];
    int        attach_count;

    /* Dynamic procedural CPU buffers (uploaded when arch_dirty is true) */
    MgVertex  *proc_verts;
    uint32_t  *proc_idxs;
    uint32_t   proc_vcount;
    uint32_t   proc_icount;
    uint32_t   terr_icount;   /* index range [0 .. terr_icount) */
    uint32_t   water_ifirst;  /* index range [water_ifirst .. +water_icount) */
    uint32_t   water_icount;
    uint32_t   arch_ifirst;   /* index range [arch_ifirst .. +arch_icount) */
    uint32_t   arch_icount;
    bool       arch_dirty;
    bool       terr_dirty;

    /* Tool & UI state */
    MgTool   tool;
    uint8_t  palette;
    uint8_t  roof_palette;
    uint8_t  mood;
    uint8_t  garden_brush; /* cycles oak/cypress/bush/flowers */
    uint8_t  prop_brush;   /* cycles lantern/well/bench/rocks */
    uint8_t  window_style; /* cycles arch+flowerbox / tall gothic / round attic */
    bool     muted;
    bool     orbit_mode;   /* touch-friendly orbit toggle */
    bool     show_help;

    /* Drag interaction state */
    bool     dragging;
    bool     hover_valid;
    float    hover_x, hover_y, hover_z;
    float    drag_start_x, drag_start_z;
    float    drag_pts[MG_MAX_WALL_PTS][2];
    int      drag_pt_count;
    float    drag_height;
    float    paint_accum;
    int      hover_erase_kind; /* -1 none, else MgUndoKind */
    int      hover_erase_idx;

    /* Live wall-surface snap for interactive window construction */
    bool     hover_wall_valid;
    float    hover_wall_x, hover_wall_y, hover_wall_z;
    float    hover_wall_yaw;

    /* Live snap feedback */
    bool     snap_valid;
    float    snap_x, snap_z;

    /* Camera (smooth orbit + pan + zoom) */
    float    cam_tx, cam_ty, cam_tz;
    float    cam_yaw, cam_pitch, cam_dist;
    float    cam_yaw_t, cam_pitch_t, cam_dist_t;
    float    cam_tx_t, cam_tz_t;

    /* Time & juice */
    float    time;
    float    sfx_note_idx;
    char     toast[96];
    float    toast_timer;

    /* Audio queue */
    MgSfxEvent sfx_q[MG_MAX_SFX];
    int        sfx_head;
    int        sfx_tail;

    /* Screenshot / headless mode */
    const char *shot_path;
    int         shot_frames;
    int         frame_idx;
    bool        headless_exit;
} MgGame;

/* Global palettes & moods */
extern const MgPalette    g_mg_palettes[MG_PALETTE_COUNT];
extern const MgMoodPreset g_mg_moods[MG_MOOD_COUNT];

/* Terrain & math helpers (sim.c) */
float mg_terrain_height(const MgGame *g, float x, float z);
float mg_path_factor(const MgGame *g, float x, float z);
float mg_water_depth(const MgGame *g, float x, float z);
float mg_water_level(void);
void  mg_push_sfx(MgGame *g, MgSfx sfx, float pitch);
void  mg_toast(MgGame *g, const char *msg);
void  mg_spawn_burst(MgGame *g, float x, float y, float z, int count, uint8_t kind, const float col[3]);

/* Game lifecycle & simulation (sim.c) */
void  mg_game_init(MgGame *g);
void  mg_game_load_preset(MgGame *g);
void  mg_game_clear(MgGame *g);
void  mg_game_undo(MgGame *g);
void  mg_game_update(MgGame *g, float dt);
void  mg_game_tool_click(MgGame *g, float x, float z, bool shift);
void  mg_game_tool_drag_begin(MgGame *g, float x, float z);
void  mg_game_tool_drag_move(MgGame *g, float x, float z, bool shift, float dt);
void  mg_game_tool_drag_end(MgGame *g);
void  mg_game_pick_erase(MgGame *g, float x, float z);
void  mg_game_erase_hovered(MgGame *g);
void  mg_game_place_window(MgGame *g);
void  mg_game_adjust_drag_height(MgGame *g, float delta);
void  mg_game_shutdown(MgGame *g);

/* Procedural architecture mesh builder (proc_arch.c) */
void  mg_rebuild_world_mesh(MgGame *g);
void  mg_append_ghost_mesh(const MgGame *g, MgVertex *verts, uint32_t *vcount, uint32_t max_v,
                           uint32_t *idxs, uint32_t *icount, uint32_t max_i,
                           MgAttach *ghost_att, int *ghost_att_count, int max_att);

/* Vulkan renderer (render.c) */
typedef struct MgRenderer MgRenderer;
MgRenderer *mg_render_create(Ctx *ctx, Format color_fmt, uint32_t w, uint32_t h);
void        mg_render_destroy(MgRenderer *r, Ctx *ctx);
void        mg_render_resize(MgRenderer *r, Ctx *ctx, uint32_t w, uint32_t h);
bool        mg_render_screen_to_ground(const MgGame *g, float mx, float my, uint32_t w, uint32_t h,
                                       float *ox, float *oy, float *oz);
bool        mg_render_screen_to_wall(const MgGame *g, float mx, float my, uint32_t w, uint32_t h,
                                     float *ox, float *oy, float *oz, float *oyaw);
void        mg_render_frame(MgRenderer *r, Ctx *ctx, Cmd *cmd, MgGame *g, ImageView swap_view,
                            uint32_t slot, uint32_t w, uint32_t h, bool hide_ghost);

/* Cozy procedural audio (audio.c) */
typedef struct MgAudio MgAudio;
MgAudio *mg_audio_create(void);
void     mg_audio_destroy(MgAudio *a);
void     mg_audio_pump(MgAudio *a, MgGame *g);

#endif /* MOSSGLADE_GAME_H */
