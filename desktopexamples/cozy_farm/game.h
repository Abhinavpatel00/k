/*
 * game.h -- Sunleaf Sanctuary: 100% vegan cozy animal sanctuary & farming game.
 *
 * Modular architecture under desktopexamples/cozy_farm/:
 *   game.h     -- shared types, constants, APIs
 *   world.c    -- 34x22 sanctuary village map, seasons, terrain queries, init
 *   entities.c -- 12 vegan animal species, 6 friendly NPCs, quests, recipes, mini-games
 *   render.c   -- SDF storybook renderer, embedded font text, HUD, menus, dialogue
 *   audio.c    -- procedural kalimba/ambience/SFX synth (PulseAudio w/ silent fallback)
 *   save.c     -- versioned save/load under ~/.local/share/sunleaf_sanctuary/
 *   main.c     -- mu_vk/mu_platform lifecycle, input routing, game loop
 */
#ifndef COZY_GAME_H
#define COZY_GAME_H

#include "../../desktop/mu_platform.h"
#include "../../desktop/mu_vk.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define MAX_SPRITES   24576u
#define WORLD_W       96
#define WORLD_H       64
#define MAX_ANIMALS   48
#define MAX_NPCS      6
#define MAX_QUESTS    6
#define MAX_PARTICLES 400
#define MAX_DECOR     1050
#define MAX_FLIES     28
#define MAX_PETALS    32
#define MAX_TOASTS    4
#define SAVE_MAGIC    0x534C4653u /* 'SLFS' */
#define SAVE_VERSION  2u
#define WELCOME_COST  25

/* Single source of truth for sanctuary landmark centers (96x64 world) */
#define LM_COTTAGE_X   38.5f
#define LM_COTTAGE_Y   26.1f
#define LM_CHIMNEY_X   39.65f
#define LM_CHIMNEY_Y   24.48f
#define LM_STAND_X     44.75f
#define LM_STAND_Y     25.65f
#define LM_BOARD_X     48.0f
#define LM_BOARD_Y     25.8f
#define LM_FOUNTAIN_X  48.2f
#define LM_FOUNTAIN_Y  33.0f
#define LM_LAKE_X      70.5f
#define LM_LAKE_Y      34.6f
#define LM_LAKE_RX     6.8f
#define LM_LAKE_RY     4.8f
#define LM_GAZEBO_X    70.2f
#define LM_GAZEBO_Y    14.8f
#define LM_CAMP_X      49.0f
#define LM_CAMP_Y      52.5f
#define LM_PICNIC_X    43.5f
#define LM_PICNIC_Y    51.0f

/* =========================================================================
 * GPU Structs (matches shaders/cozy_farm.slang)
 * ========================================================================= */

enum {
    SHAPE_RECT   = 0u,
    SHAPE_CIRCLE = 1u,
    SHAPE_RING   = 2u,
    SHAPE_HEART  = 3u,
    SHAPE_STAR   = 4u,
    SHAPE_TRI    = 5u,
    SHAPE_LEAF   = 6u,
    SHAPE_GLOW   = 7u,
    SHAPE_GLYPH  = 8u,
};

typedef struct FrameUboGpu {
    float resolution[2];
    float shake[2];
    float time;
    float pad0;
    float pad1[2];
} FrameUboGpu;

typedef struct SpriteGpu {
    float    pos[2];
    float    half_ext[2];
    float    color[4];
    float    accent[4];
    float    rot;
    float    round;
    float    outline;
    uint32_t shape;
} SpriteGpu;

typedef struct Color {
    float r, g, b, a;
} Color;

static inline float srgb_to_lin(float c) {
    return (c <= 0.04045f) ? (c / 12.92f) : powf((c + 0.055f) / 1.055f, 2.4f);
}

static inline Color rgba(int r, int g, int b, float a) {
    return (Color){
        srgb_to_lin((float)r / 255.0f),
        srgb_to_lin((float)g / 255.0f),
        srgb_to_lin((float)b / 255.0f),
        a,
    };
}

static inline Color rgb(int r, int g, int b) {
    return rgba(r, g, b, 1.0f);
}

static inline Color c_mix(Color a, Color b, float t) {
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    return (Color){
        a.r + (b.r - a.r) * t,
        a.g + (b.g - a.g) * t,
        a.b + (b.b - a.b) * t,
        a.a + (b.a - a.a) * t,
    };
}

static inline float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline float lerpf(float a, float b, float t) {
    return a + (b - a) * t;
}

float randf01(void);
float randf(float lo, float hi);

/* =========================================================================
 * 100% Vegan Farming, Recipes, Animals, NPCs, Quests
 * ========================================================================= */

typedef enum ScreenMode {
    SCREEN_TITLE    = 0,
    SCREEN_PLAYING  = 1,
    SCREEN_DIALOGUE = 2,
    SCREEN_QUESTS   = 3,
    SCREEN_COOKING  = 4,
    SCREEN_PAUSE    = 5,
    SCREEN_CONTROLS = 6,
} ScreenMode;

typedef enum Season {
    SEASON_SPRING = 0,
    SEASON_SUMMER = 1,
    SEASON_AUTUMN = 2,
    SEASON_WINTER = 3,
    SEASON_COUNT  = 4,
} Season;

typedef enum CropType {
    CROP_TURNIP     = 0,
    CROP_CARROT     = 1,
    CROP_STRAWBERRY = 2,
    CROP_SUNFLOWER  = 3,
    CROP_BLUEBERRY  = 4,
    CROP_PUMPKIN    = 5,
    CROP_CHAMOMILE  = 6,
    CROP_MUSHROOM   = 7,
    CROP_COUNT      = 8,
} CropType;

typedef struct CropInfo {
    const char *name;
    const char *short_name;
    float       grow_time;   /* seconds per watered stage (3 stages -> ripe) */
    int         sell_value;
    bool        regrows;
    Color       accent;
} CropInfo;

extern const CropInfo kCrops[CROP_COUNT];

typedef enum RecipeType {
    RECIPE_SMOOTHIE = 0, /* Strawberry + Blueberry */
    RECIPE_SOUP     = 1, /* Carrot + Turnip */
    RECIPE_TEA      = 2, /* Chamomile x2 */
    RECIPE_PIE      = 3, /* Pumpkin + Sunflower */
    RECIPE_STEW     = 4, /* Glow Mushroom + Turnip */
    RECIPE_COUNT    = 5,
} RecipeType;

typedef struct RecipeInfo {
    const char *name;
    const char *desc;
    int         ing1;
    int         qty1;
    int         ing2;   /* -1 if single ingredient */
    int         qty2;
    int         sell_value;
    Color       color;
} RecipeInfo;

extern const RecipeInfo kRecipes[RECIPE_COUNT];

typedef enum ToolMode {
    TOOL_FARM   = 0, /* smart farm/pet/interact */
    TOOL_TREAT  = 1, /* share a berry/carrot treat */
    TOOL_BRUSH  = 2, /* gentle brushing sparkles */
    TOOL_COUNT  = 3,
} ToolMode;

typedef enum TileKind {
    TILE_GRASS  = 0,
    TILE_PATH   = 1,
    TILE_TILLED = 2,
    TILE_WATER  = 3,
    TILE_BRIDGE = 4,
    TILE_PLAZA  = 5,
} TileKind;

typedef enum BiomeKind {
    BIOME_VILLAGE = 0, /* Heartwood Village */
    BIOME_FARM    = 1, /* Sunberry Farms */
    BIOME_LAKE    = 2, /* Lotus Lake & Creek */
    BIOME_SAKURA  = 3, /* Sakura Music Ridge */
    BIOME_WOODS   = 4, /* Whispering Pine Woods */
    BIOME_MEADOW  = 5, /* Starlight Camp Meadow */
} BiomeKind;

typedef struct Tile {
    uint8_t kind;
    uint8_t crop_type;
    uint8_t has_crop;
    uint8_t watered;
    uint8_t stage;      /* 0=seed, 1=sprout, 2=bud, 3=ripe */
    uint8_t biome;      /* BiomeKind */
    uint8_t shade;      /* 0..3 subtle mu_noise tint variation */
    float   growth;
    float   pop;
} Tile;

/* 12 adorable cruelty-free sanctuary species */
typedef enum AnimalKind {
    ANIMAL_SHEEP    = 0,
    ANIMAL_CHICK    = 1,
    ANIMAL_BUNNY    = 2,
    ANIMAL_COW      = 3,
    ANIMAL_DUCK     = 4,
    ANIMAL_PUP      = 5,
    ANIMAL_CAT      = 6,
    ANIMAL_PIGLET   = 7,
    ANIMAL_FROG     = 8,
    ANIMAL_FOX      = 9,
    ANIMAL_ALPACA   = 10,
    ANIMAL_HEDGEHOG = 11,
    ANIMAL_COUNT    = 12,
} AnimalKind;

typedef struct SpeciesInfo {
    const char *name;
    const char *sound;
    const char *fav_food;
    int         fav_crop;
} SpeciesInfo;

extern const SpeciesInfo kSpecies[ANIMAL_COUNT];

typedef struct Animal {
    char     name[16];
    uint8_t  kind;
    uint8_t  variant;
    uint8_t  personality; /* 0=Playful, 1=Cuddly, 2=Sleepy, 3=Musical, 4=Curious */
    uint8_t  hearts;      /* 0..5 friendship */
    uint8_t  love_pts;    /* 0..2 towards next heart */
    uint8_t  in_parade;
    uint8_t  active;
    uint8_t  fetching;    /* 0=none, 1=run to ball, 2=return ball to player */
    float    x, y;
    float    tx, ty;
    float    facing;
    float    wait_timer;
    float    walk_phase;
    float    blink_timer;
    float    happy_timer;
    float    brush_timer;
    float    treat_timer;
    float    sleep_timer;
    float    pet_cooldown;
    float    note_timer;
} Animal;

typedef struct Npc {
    char     name[16];
    char     role[24];
    uint8_t  id;
    uint8_t  hearts;      /* 0..5 */
    uint8_t  talked_today;
    uint8_t  fav_crop;
    uint8_t  fav_recipe;
    float    x, y;
    float    home_x, home_y;
    float    tx, ty;
    float    facing;
    float    wait_timer;
    float    walk_phase;
    float    blink_timer;
    float    wave_timer;
    Color    hat_col;
    Color    shirt_col;
    Color    hair_col;
    Color    skin_col;
    const char *lines[4];
} Npc;

typedef enum QuestGoal {
    QGOAL_PET     = 0,
    QGOAL_HARVEST = 1,
    QGOAL_TREAT   = 2,
    QGOAL_FETCH   = 3,
    QGOAL_MUSIC   = 4,
    QGOAL_COOK    = 5,
    QGOAL_BRUSH   = 6,
    QGOAL_TALK    = 7,
} QuestGoal;

typedef struct Quest {
    char     title[32];
    char     desc[64];
    uint8_t  goal;
    uint8_t  npc_id;
    uint16_t progress;
    uint16_t target;
    uint16_t reward_coins;
    uint8_t  completed;
    uint8_t  claimed;
} Quest;

typedef enum PartKind {
    PART_HEART   = 0,
    PART_SPARK   = 1,
    PART_DROP    = 2,
    PART_LEAF    = 3,
    PART_SMOKE   = 4,
    PART_COIN    = 5,
    PART_DIRT    = 6,
    PART_RIPPLE  = 7,
    PART_NOTE    = 8,
    PART_ZZZ     = 9,
    PART_PETAL   = 10,
    PART_BUBBLE  = 11,
} PartKind;

typedef struct Particle {
    uint8_t kind;
    float   x, y;
    float   vx, vy;
    float   size;
    float   life;
    float   max_life;
    float   rot;
    Color   col;
    bool    active;
} Particle;

typedef struct Butterfly {
    float x, y;
    float angle;
    float speed;
    float phase;
    Color col;
} Butterfly;

typedef struct DecorItem {
    uint8_t kind; /* 0=tree, 1=bush, 2=flower, 3=lilypad, 4=lantern, 5=blossom, 6=picnic, 7=arch */
    uint8_t sub;
    float   x, y;
    float   scale;
    float   phase;
} DecorItem;

typedef struct Toast {
    char  text[48];
    float timer;
    float max_time;
    Color col;
} Toast;

typedef struct FetchBall {
    bool  active;
    bool  carried;
    int   carrier_idx;
    float x, y;
    float z;
    float vx, vy, vz;
} FetchBall;

typedef struct GameState {
    ScreenMode screen;
    bool       has_save_file;

    Tile       tiles[WORLD_H][WORLD_W];
    Animal     animals[MAX_ANIMALS];
    int        animal_count;
    Npc        npcs[MAX_NPCS];
    Quest      quests[MAX_QUESTS];
    Particle   parts[MAX_PARTICLES];
    Butterfly  flies[MAX_FLIES];
    DecorItem  decor[MAX_DECOR];
    int        decor_count;
    Toast      toasts[MAX_TOASTS];

    /* Player state */
    float      px, py;
    float      p_facing;
    float      p_walk;
    float      p_action;
    float      p_blink;
    float      footstep_timer;
    float      cam_x, cam_y;
    float      tile_px;

    /* Economy & vegan inventory */
    int        selected_crop;
    int        tool_mode;
    int        coins;
    int        hearts;
    int        harvested;
    int        pets_given;
    int        treats_given;
    int        brushes_given;
    int        fetches_played;
    int        music_played;
    int        dishes_cooked;
    int        npcs_talked;
    int        crop_bag[CROP_COUNT];
    int        recipe_bag[RECIPE_COUNT];

    /* Time, weather & cozy world activities */
    int        day;
    int        season;
    float      day_time;     /* 0..1 */
    bool       raining;
    float      rain_timer;
    float      smoke_timer;
    float      ripple_timer;
    float      petal_timer;
    float      elapsed;
    float      save_flash;

    /* Mini-games */
    FetchBall  ball;
    bool       music_active;
    float      music_timer;
    bool       parade_active;

    /* Interaction & UI */
    bool       use_mouse_aim;
    float      last_mouse_x;
    float      last_mouse_y;
    int        target_tx;
    int        target_ty;
    int        hover_animal;
    int        hover_npc;
    int        active_animal; /* animal card shown briefly */
    float      animal_card_timer;
    int        dlg_npc;
    int        dlg_line;
    int        welcome_next;
    int        menu_sel;
    bool       muted;
    bool       show_map;
    bool       show_fps_hint;
    bool       should_quit;

    /* Screen recording (desktop/mu_recorder.h) */
    bool       recording;
    float      rec_elapsed;
    uint64_t   rec_frames;
    bool       rec_toggle_requested;
} GameState;

typedef struct View {
    float w, h;
    float cam_x, cam_y;
    float tile_px;
} View;

static inline float to_sx(const View *v, float wx) {
    return (wx - v->cam_x) * v->tile_px + v->w * 0.5f;
}
static inline float to_sy(const View *v, float wy) {
    return (wy - v->cam_y) * v->tile_px + v->h * 0.5f;
}
static inline float to_wx(const View *v, float sx) {
    return (sx - v->w * 0.5f) / v->tile_px + v->cam_x;
}
static inline float to_wy(const View *v, float sy) {
    return (sy - v->h * 0.5f) / v->tile_px + v->cam_y;
}

/* =========================================================================
 * Audio SFX IDs
 * ========================================================================= */

typedef enum SfxId {
    SFX_CLICK = 0,
    SFX_STEP,
    SFX_TILL,
    SFX_PLANT,
    SFX_WATER,
    SFX_HARVEST,
    SFX_PET,
    SFX_BRUSH,
    SFX_TREAT,
    SFX_ANIMAL_CHIRP,
    SFX_FETCH,
    SFX_COOK,
    SFX_QUEST,
    SFX_COIN,
    SFX_MUSIC_CHORD,
    SFX_TALK,
    SFX_COUNT,
} SfxId;

/* =========================================================================
 * Module Interfaces
 * ========================================================================= */

/* world.c */
const char *world_biome_name(int biome);
int  world_biome_at(float x, float y);
bool is_pond_oval(float x, float y);
bool is_bridge_rect(float x, float y);
bool is_cottage_rect(float x, float y);
bool is_gazebo_rect(float x, float y);
bool is_stand_rect(float x, float y);
bool is_board_rect(float x, float y);
bool is_fountain_oval(float x, float y);
bool is_world_blocked(float x, float y);
bool can_farm_tile(const GameState *gs, int tx, int ty);
void init_new_game(GameState *gs);

/* entities.c */
void push_toast(GameState *gs, const char *text, Color col);
void spawn_part(GameState *gs, PartKind kind, float x, float y,
                float vx, float vy, float size, float max_life, Color col);
void burst_hearts(GameState *gs, float x, float y, int n);
void burst_sparkles(GameState *gs, float x, float y, int n, Color col);
void burst_notes(GameState *gs, float x, float y, int n);
void add_animal(GameState *gs, AnimalKind kind, uint8_t variant, float x, float y, const char *custom_name);
void init_animals_and_npcs(GameState *gs);
void welcome_new_animal(GameState *gs);
void throw_fetch_ball(GameState *gs, float wx, float wy);
void toggle_music_circle(GameState *gs);
void toggle_parade(GameState *gs);
bool cook_recipe(GameState *gs, int recipe_idx);
void advance_quest(GameState *gs, QuestGoal goal, int amount);
void claim_quest(GameState *gs, int idx);
int  find_animal_near(const GameState *gs, float wx, float wy, float max_dist);
int  find_npc_near(const GameState *gs, float wx, float wy, float max_dist);
bool interact_animal(GameState *gs, int idx, int mode);
void start_npc_dialogue(GameState *gs, int npc_idx);
bool gift_npc_favorite(GameState *gs, int npc_idx);
bool smart_interact(GameState *gs, float wx, float wy);
void update_simulation(GameState *gs, float dt);

/* render.c */
uint32_t emit_game_frame(SpriteGpu *out, const GameState *gs, float w, float h);
bool     handle_ui_click(GameState *gs, float sx, float sy, float w, float h);

/* audio.c */
void audio_init(void);
void audio_shutdown(void);
void audio_set_muted(bool muted);
bool audio_is_muted(void);
void audio_set_mood(bool raining, bool music_circle, bool dusk);
void audio_play_sfx(SfxId id, float pitch_jitter);

/* save.c */
bool save_exists(void);
bool save_game(const GameState *gs);
bool load_game(GameState *gs);

#endif /* COZY_GAME_H */
