/*
 * save.c -- Clean versioned save/load for Sunleaf Sanctuary.
 * Saves to ~/.local/share/sunleaf_sanctuary/save.dat (fallback ./sunleaf_save.dat).
 */
#include "game.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

typedef struct SaveBlob {
    uint32_t magic;
    uint32_t version;
    int32_t  coins, hearts, harvested, pets_given, treats_given, brushes_given;
    int32_t  fetches_played, music_played, dishes_cooked, npcs_talked;
    int32_t  day, season, selected_crop, welcome_next, animal_count;
    float    day_time, px, py;
    uint8_t  raining, muted;
    int32_t  crop_bag[CROP_COUNT];
    int32_t  recipe_bag[RECIPE_COUNT];
    Tile     tiles[WORLD_H][WORLD_W];
    Animal   animals[MAX_ANIMALS];
    uint8_t  npc_hearts[MAX_NPCS];
    uint8_t  npc_talked[MAX_NPCS];
    Quest    quests[MAX_QUESTS];
} SaveBlob;

static void get_save_path(char *out, size_t cap, bool make_dir) {
    const char *home = getenv("HOME");
    if (home && home[0]) {
        char dir[448];
        int dn = snprintf(dir, sizeof(dir), "%s/.local/share/sunleaf_sanctuary", home);
        if (dn > 0 && (size_t)dn < sizeof(dir)) {
            if (make_dir) {
                char d1[448], d2[448];
                snprintf(d1, sizeof(d1), "%s/.local", home);
                snprintf(d2, sizeof(d2), "%s/.local/share", home);
                mkdir(d1, 0755);
                mkdir(d2, 0755);
                mkdir(dir, 0755);
            }
            if ((size_t)snprintf(out, cap, "%s/save.dat", dir) < cap) return;
        }
    }
    snprintf(out, cap, "sunleaf_save.dat");
}

bool save_exists(void) {
    char path[512];
    get_save_path(path, sizeof(path), false);
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    uint32_t hdr[2] = {0, 0};
    size_t n = fread(hdr, sizeof(uint32_t), 2, f);
    fclose(f);
    return n == 2 && hdr[0] == SAVE_MAGIC && hdr[1] == SAVE_VERSION;
}

bool save_game(const GameState *gs) {
    char path[512];
    get_save_path(path, sizeof(path), true);
    FILE *f = fopen(path, "wb");
    if (!f) return false;

    static SaveBlob b;
    memset(&b, 0, sizeof(b));
    b.magic          = SAVE_MAGIC;
    b.version        = SAVE_VERSION;
    b.coins          = gs->coins;
    b.hearts         = gs->hearts;
    b.harvested      = gs->harvested;
    b.pets_given     = gs->pets_given;
    b.treats_given   = gs->treats_given;
    b.brushes_given  = gs->brushes_given;
    b.fetches_played = gs->fetches_played;
    b.music_played   = gs->music_played;
    b.dishes_cooked  = gs->dishes_cooked;
    b.npcs_talked    = gs->npcs_talked;
    b.day            = gs->day;
    b.season         = gs->season;
    b.selected_crop  = gs->selected_crop;
    b.welcome_next   = gs->welcome_next;
    b.animal_count   = gs->animal_count;
    b.day_time       = gs->day_time;
    b.px             = gs->px;
    b.py             = gs->py;
    b.raining        = gs->raining ? 1 : 0;
    b.muted          = gs->muted ? 1 : 0;
    for (int i = 0; i < CROP_COUNT; ++i)   b.crop_bag[i]   = gs->crop_bag[i];
    for (int i = 0; i < RECIPE_COUNT; ++i) b.recipe_bag[i] = gs->recipe_bag[i];
    memcpy(b.tiles,   gs->tiles,   sizeof(b.tiles));
    memcpy(b.animals, gs->animals, sizeof(b.animals));
    for (int i = 0; i < MAX_NPCS; ++i) {
        b.npc_hearts[i] = gs->npcs[i].hearts;
        b.npc_talked[i] = gs->npcs[i].talked_today;
    }
    memcpy(b.quests, gs->quests, sizeof(b.quests));

    size_t written = fwrite(&b, sizeof(b), 1, f);
    fclose(f);
    return written == 1;
}

bool load_game(GameState *gs) {
    char path[512];
    get_save_path(path, sizeof(path), false);
    FILE *f = fopen(path, "rb");
    if (!f) return false;

    static SaveBlob b;
    size_t n = fread(&b, sizeof(b), 1, f);
    fclose(f);
    if (n != 1 || b.magic != SAVE_MAGIC || b.version != SAVE_VERSION) return false;
    if (b.animal_count < 0 || b.animal_count > MAX_ANIMALS) return false;

    init_new_game(gs);
    gs->coins          = b.coins;
    gs->hearts         = b.hearts;
    gs->harvested      = b.harvested;
    gs->pets_given     = b.pets_given;
    gs->treats_given   = b.treats_given;
    gs->brushes_given  = b.brushes_given;
    gs->fetches_played = b.fetches_played;
    gs->music_played   = b.music_played;
    gs->dishes_cooked  = b.dishes_cooked;
    gs->npcs_talked    = b.npcs_talked;
    gs->day            = b.day > 0 ? b.day : 1;
    gs->season         = (b.season >= 0 && b.season < SEASON_COUNT) ? b.season : 0;
    gs->selected_crop  = (b.selected_crop >= 0 && b.selected_crop < CROP_COUNT) ? b.selected_crop : 0;
    gs->welcome_next   = b.welcome_next;
    gs->animal_count   = b.animal_count;
    gs->day_time       = clampf(b.day_time, 0.0f, 0.999f);
    gs->px             = clampf(b.px, 2.5f, WORLD_W - 2.5f);
    gs->py             = clampf(b.py, 2.8f, WORLD_H - 2.2f);
    gs->cam_x          = gs->px;
    gs->cam_y          = gs->py;
    gs->raining        = b.raining != 0;
    gs->muted          = b.muted != 0;
    audio_set_muted(gs->muted);
    for (int i = 0; i < CROP_COUNT; ++i)   gs->crop_bag[i]   = b.crop_bag[i];
    for (int i = 0; i < RECIPE_COUNT; ++i) gs->recipe_bag[i] = b.recipe_bag[i];
    memcpy(gs->tiles,   b.tiles,   sizeof(b.tiles));
    memcpy(gs->animals, b.animals, sizeof(b.animals));
    for (int i = 0; i < MAX_NPCS; ++i) {
        gs->npcs[i].hearts       = b.npc_hearts[i] <= 5 ? b.npc_hearts[i] : 5;
        gs->npcs[i].talked_today = b.npc_talked[i];
    }
    memcpy(gs->quests, b.quests, sizeof(b.quests));
    gs->has_save_file = true;
    push_toast(gs, "Welcome back to Sunleaf Sanctuary!", rgb(255, 232, 152));
    return true;
}
