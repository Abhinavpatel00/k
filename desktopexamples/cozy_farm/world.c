/*
 * world.c -- Sunleaf Sanctuary 96x64 world sculpted with mu_lib/mu/mu_noise_math.h.
 *
 * Six cozy connected biomes:
 *   Heartwood Village (center)  -- Cottage, Kitchen Stand, Quest Board, Fountain
 *   Sunberry Farms (west)       -- Expansive farm fields & fruit orchard
 *   Lotus Lake & Creek (east)   -- Organic lake + south-flowing creek + 3 bridges
 *   Sakura Music Ridge (NE)     -- Cherry blossom grove & Lavender Music Gazebo
 *   Whispering Pine Woods (NW)  -- Mossy forest glade, glow mushrooms, foxes
 *   Starlight Camp Meadow (S)   -- Wildflower meadow, picnic blanket, campfire
 */
#include "game.h"
#include "../../external/mu_lib/mu/mu_noise_math.h"
#include <string.h>

static uint32_t g_rng = 0x5EEDC02Eu;
static const uint32_t kWorldSeed = 0x5A1FA202u;

float randf01(void) {
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return (float)(g_rng & 0x00FFFFFFu) / (float)0x01000000u;
}

float randf(float lo, float hi) {
    return lo + (hi - lo) * randf01();
}

const CropInfo kCrops[CROP_COUNT] = {
    {"Turnip",         "Trnp", 4.0f,  8, false, {0.66f, 0.28f, 0.72f, 1.0f}},
    {"Carrot",         "Crrt", 5.0f, 12, false, {0.96f, 0.34f, 0.06f, 1.0f}},
    {"Strawberry",     "Strw", 6.0f, 18, true,  {0.92f, 0.09f, 0.14f, 1.0f}},
    {"Sunflower",      "Sunf", 7.0f, 24, false, {0.99f, 0.70f, 0.06f, 1.0f}},
    {"Blueberry",      "Blub", 6.0f, 16, true,  {0.16f, 0.30f, 0.88f, 1.0f}},
    {"Pumpkin",        "Pmpk", 8.5f, 30, false, {0.96f, 0.42f, 0.04f, 1.0f}},
    {"Chamomile",      "Cham", 5.5f, 15, false, {0.98f, 0.84f, 0.22f, 1.0f}},
    {"Glow Mushroom",  "Shrm", 7.5f, 28, false, {0.32f, 0.82f, 0.88f, 1.0f}},
};

const RecipeInfo kRecipes[RECIPE_COUNT] = {
    {"Berry Smoothie", "Joyful sweet blend",   CROP_STRAWBERRY, 1, CROP_BLUEBERRY, 1, 48, {0.88f, 0.18f, 0.46f, 1.0f}},
    {"Carrot Soup",    "Warm cozy bowl",       CROP_CARROT,     1, CROP_TURNIP,    1, 32, {0.95f, 0.42f, 0.10f, 1.0f}},
    {"Chamomile Tea",  "Calming herbal brew",  CROP_CHAMOMILE,  2, -1,             0, 44, {0.96f, 0.80f, 0.28f, 1.0f}},
    {"Pumpkin Pie",    "Festive harvest pie",  CROP_PUMPKIN,    1, CROP_SUNFLOWER, 1, 72, {0.88f, 0.38f, 0.08f, 1.0f}},
    {"Glow Stew",      "Sparkly evening stew", CROP_MUSHROOM,   1, CROP_TURNIP,    1, 56, {0.26f, 0.78f, 0.84f, 1.0f}},
};

const char *world_biome_name(int biome) {
    switch (biome) {
    case BIOME_VILLAGE: return "Heartwood Village";
    case BIOME_FARM:    return "Sunberry Farms";
    case BIOME_LAKE:    return "Lotus Lake";
    case BIOME_SAKURA:  return "Sakura Ridge";
    case BIOME_WOODS:   return "Pine Woods";
    case BIOME_MEADOW:  return "Starlight Meadow";
    default:            return "Sunleaf Sanctuary";
    }
}

int world_biome_at(float x, float y) {
    if (y >= 44.0f) return BIOME_MEADOW;
    if (y < 22.0f && x >= 55.0f) return BIOME_SAKURA;
    if (y < 23.0f && x < 42.0f) return BIOME_WOODS;
    if (x < 33.0f) return BIOME_FARM;
    if (x >= 59.0f) return BIOME_LAKE;
    return BIOME_VILLAGE;
}

/* Organic lake + winding south-flowing creek sculpted with mu_noise_simplex2 */
static float creek_center_x(float y) {
    return LM_LAKE_X + 2.5f * sinf((y - 34.0f) * 0.16f) + 1.4f * mu_noise_simplex2(y * 0.11f, 3.7f, kWorldSeed);
}

bool is_pond_oval(float x, float y) {
    float warp = mu_noise_simplex2(x * 0.22f, y * 0.22f, kWorldSeed) * 0.16f;
    float dx = (x - LM_LAKE_X) / LM_LAKE_RX;
    float dy = (y - LM_LAKE_Y) / LM_LAKE_RY;
    if ((dx * dx + dy * dy + warp) < 1.0f) return true;

    /* Winding creek draining gently south from the lake */
    if (y >= 37.5f && y <= 59.5f) {
        float cx = creek_center_x(y);
        float w = 1.65f + 0.35f * sinf(y * 0.3f);
        if (fabsf(x - cx) < w) return true;
    }
    return false;
}

bool is_bridge_rect(float x, float y) {
    /* Main north-south wooden bridge over Lotus Lake */
    if (x >= LM_LAKE_X - 1.1f && x <= LM_LAKE_X + 1.1f && y >= 29.0f && y <= 40.5f) return true;
    /* East-west bridge over the southern creek (leads to Starlight Camp & East Orchard) */
    if (y >= 49.6f && y <= 51.8f && x >= 65.0f && x <= 78.0f) return true;
    /* Upper-creek footbridge at y=42 */
    if (y >= 41.2f && y <= 43.2f && x >= 65.5f && x <= 76.5f) return true;
    return false;
}

bool is_cottage_rect(float x, float y) {
    return x >= LM_COTTAGE_X - 2.3f && x <= LM_COTTAGE_X + 2.3f &&
           y >= LM_COTTAGE_Y - 2.0f && y <= LM_COTTAGE_Y + 1.6f;
}

bool is_gazebo_rect(float x, float y) {
    float dx = (x - LM_GAZEBO_X) / 2.0f;
    float dy = (y - LM_GAZEBO_Y) / 1.5f;
    return (dx * dx + dy * dy) < 1.0f;
}

bool is_stand_rect(float x, float y) {
    return x >= LM_STAND_X - 1.6f && x <= LM_STAND_X + 1.6f &&
           y >= LM_STAND_Y - 1.0f && y <= LM_STAND_Y + 1.1f;
}

bool is_board_rect(float x, float y) {
    return x >= LM_BOARD_X - 0.9f && x <= LM_BOARD_X + 0.9f &&
           y >= LM_BOARD_Y - 0.9f && y <= LM_BOARD_Y + 0.8f;
}

bool is_fountain_oval(float x, float y) {
    float dx = (x - LM_FOUNTAIN_X) / 1.25f;
    float dy = (y - LM_FOUNTAIN_Y) / 0.95f;
    return (dx * dx + dy * dy) < 1.0f;
}

bool is_world_blocked(float x, float y) {
    if (x < 2.2f || x > (float)WORLD_W - 2.2f || y < 2.6f || y > (float)WORLD_H - 2.0f)
        return true;
    if (x > LM_COTTAGE_X - 2.05f && x < LM_COTTAGE_X + 2.05f &&
        y > LM_COTTAGE_Y - 1.8f  && y < LM_COTTAGE_Y + 1.45f)
        return true;
    if (x > LM_STAND_X - 1.35f && x < LM_STAND_X + 1.35f &&
        y > LM_STAND_Y - 0.75f && y < LM_STAND_Y + 0.80f)
        return true;
    if (x > LM_BOARD_X - 0.65f && x < LM_BOARD_X + 0.65f &&
        y > LM_BOARD_Y - 0.6f  && y < LM_BOARD_Y + 0.65f)
        return true;
    if (is_fountain_oval(x, y))
        return true;
    if (is_pond_oval(x, y) && !is_bridge_rect(x, y))
        return true;
    return false;
}

bool can_farm_tile(const GameState *gs, int tx, int ty) {
    if (tx < 6 || tx > 58 || ty < 22 || ty > 56) return false;
    const Tile *t = &gs->tiles[ty][tx];
    if (t->kind == TILE_PATH || t->kind == TILE_PLAZA || t->kind == TILE_WATER || t->kind == TILE_BRIDGE)
        return false;
    float cx = (float)tx + 0.5f, cy = (float)ty + 0.5f;
    if (is_cottage_rect(cx, cy) || is_fountain_oval(cx, cy) || is_pond_oval(cx, cy) ||
        is_stand_rect(cx, cy) || is_board_rect(cx, cy) || is_gazebo_rect(cx, cy))
        return false;
    float dx = cx - LM_CAMP_X, dy = cy - LM_CAMP_Y;
    if (dx * dx + dy * dy < 4.5f) return false;
    return true;
}

static void paint_path(GameState *gs, int x0, int y0, int x1, int y1) {
    int dx = (x1 > x0) ? 1 : -1;
    int dy = (y1 > y0) ? 1 : -1;
    for (int x = x0; x != x1 + dx; x += dx) {
        if (x >= 0 && x < WORLD_W && y0 >= 0 && y0 < WORLD_H) {
            Tile *t = &gs->tiles[y0][x];
            if (t->kind == TILE_WATER) t->kind = TILE_BRIDGE;
            else if (t->kind == TILE_GRASS) t->kind = TILE_PATH;
        }
    }
    for (int y = y0; y != y1 + dy; y += dy) {
        if (x1 >= 0 && x1 < WORLD_W && y >= 0 && y < WORLD_H) {
            Tile *t = &gs->tiles[y][x1];
            if (t->kind == TILE_WATER) t->kind = TILE_BRIDGE;
            else if (t->kind == TILE_GRASS) t->kind = TILE_PATH;
        }
    }
}

void init_new_game(GameState *gs) {
    memset(gs, 0, sizeof(*gs));
    gs->screen        = SCREEN_TITLE;
    gs->has_save_file = save_exists();
    gs->px            = 44.6f;
    gs->py            = 32.6f;
    gs->p_facing      = 1.0f;
    gs->cam_x         = 48.0f;
    gs->cam_y         = 31.8f;
    gs->tile_px       = 50.0f;
    gs->selected_crop = CROP_TURNIP;
    gs->tool_mode     = TOOL_FARM;
    gs->coins         = 60;
    gs->day           = 1;
    gs->season        = SEASON_SPRING;
    gs->day_time      = 0.25f;
    gs->hover_animal  = -1;
    gs->hover_npc     = -1;
    gs->active_animal = -1;
    gs->dlg_npc       = -1;

    gs->crop_bag[CROP_CARROT]     = 4;
    gs->crop_bag[CROP_STRAWBERRY] = 4;
    gs->crop_bag[CROP_BLUEBERRY]  = 3;
    gs->crop_bag[CROP_CHAMOMILE]  = 3;
    gs->crop_bag[CROP_TURNIP]     = 3;

    /* 1) Terrain base with mu_noise_fbm2 biome shade variation */
    for (int ty = 0; ty < WORLD_H; ++ty) {
        for (int tx = 0; tx < WORLD_W; ++tx) {
            float cx = (float)tx + 0.5f, cy = (float)ty + 0.5f;
            Tile *t = &gs->tiles[ty][tx];
            t->biome = (uint8_t)world_biome_at(cx, cy);
            float n = mu_noise_fbm2(mu_noise_perlin2, cx * 0.085f, cy * 0.085f, kWorldSeed, 3, 2.0f, 0.5f);
            t->shade = (uint8_t)clampf((n * 0.5f + 0.5f) * 3.99f, 0.0f, 3.0f);
            t->kind  = TILE_GRASS;
            if (is_pond_oval(cx, cy)) t->kind = TILE_WATER;
            if (is_bridge_rect(cx, cy) && is_pond_oval(cx, cy)) t->kind = TILE_BRIDGE;
        }
    }

    /* 2) Heartwood Village Plaza */
    for (int ty = 31; ty <= 34; ++ty) {
        for (int tx = 46; tx <= 50; ++tx) {
            gs->tiles[ty][tx].kind = TILE_PLAZA;
        }
    }

    /* 3) Winding road network connecting ALL 6 biomes! */
    paint_path(gs, 38, 27, 38, 32); /* Cottage down to main road */
    paint_path(gs, 12, 32, 70, 32); /* Main West-East grand sanctuary road */
    paint_path(gs, 45, 26, 45, 32); /* Kitchen Stand -> Plaza */
    paint_path(gs, 48, 26, 48, 32); /* Quest Board -> Plaza */
    paint_path(gs, 70, 15, 70, 51); /* Sakura Ridge -> Lotus Lake Bridge -> Starlight Meadow */
    paint_path(gs, 48, 34, 48, 52); /* Village Plaza -> Starlight Campfire */
    paint_path(gs, 20, 14, 20, 32); /* Whispering Pine Woods trail */
    paint_path(gs, 20, 14, 70, 14); /* Northern forest ridge linking Pine Woods & Sakura Ridge */
    paint_path(gs, 22, 32, 22, 50); /* Sunberry Farms -> South Meadow */
    paint_path(gs, 22, 50, 82, 50); /* Southern scenic meadow loop */
    paint_path(gs, 48, 42, 80, 42); /* Mid-east creek footbridge path */

    /* 4) Heartwood Starter Garden Beds (right next to cottage!) */
    for (int ty = 33; ty <= 37; ++ty) {
        for (int tx = 36; tx <= 43; ++tx) {
            Tile *t = &gs->tiles[ty][tx];
            t->kind = TILE_TILLED;
            if (ty == 33 && tx <= 39) {
                t->has_crop = 1; t->crop_type = CROP_SUNFLOWER; t->watered = 1;
                t->stage = (tx <= 37) ? 3 : 2;
            } else if (ty == 34 && tx <= 40) {
                t->has_crop = 1; t->crop_type = CROP_STRAWBERRY; t->watered = 1;
                t->stage = (tx <= 38) ? 3 : 2;
            } else if (ty == 35 && tx <= 40) {
                t->has_crop = 1; t->crop_type = CROP_CARROT; t->watered = (tx % 2 == 0);
                t->stage = (tx == 37) ? 3 : 1;
            } else if (ty == 36 && tx <= 39) {
                t->has_crop = 1; t->crop_type = CROP_BLUEBERRY; t->watered = 1;
                t->stage = (tx <= 37) ? 3 : 2;
            } else if (ty == 37 && tx >= 40 && tx <= 43) {
                t->has_crop = 1; t->crop_type = CROP_CHAMOMILE; t->watered = 1;
                t->stage = (tx <= 41) ? 3 : 2;
            } else if (ty == 33 && tx >= 41 && tx <= 42) {
                t->has_crop = 1; t->crop_type = CROP_PUMPKIN; t->watered = 1; t->stage = 2;
            } else if (ty == 34 && tx == 42) {
                t->has_crop = 1; t->crop_type = CROP_MUSHROOM; t->watered = 1; t->stage = 3;
            }
        }
    }

    /* 5) Big Sunberry Farms west fields (huge pre-tilled beds to expand into!) */
    for (int ty = 26; ty <= 30; ++ty) {
        for (int tx = 14; tx <= 20; ++tx) {
            Tile *t = &gs->tiles[ty][tx];
            t->kind = TILE_TILLED;
            if ((tx + ty) % 2 == 0) {
                t->has_crop = 1;
                t->crop_type = (uint8_t)((tx + ty) % CROP_COUNT);
                t->stage = (uint8_t)(1 + ((tx * 3 + ty) % 3));
                t->watered = 1;
            }
        }
    }
    for (int ty = 34; ty <= 39; ++ty) {
        for (int tx = 14; tx <= 20; ++tx) {
            gs->tiles[ty][tx].kind = TILE_TILLED;
        }
    }

    /* 6) Procedural trees & groves driven by mu_noise_fbm2 (dense borders, pine woods, sakura ridge, orchard!) */
    for (int ty = 2; ty < WORLD_H - 2; ty += 2) {
        for (int tx = 2; tx < WORLD_W - 2; tx += 2) {
            if (gs->decor_count >= MAX_DECOR - 240) break;
            float cx = (float)tx + 0.5f + ((mu_noise_hash_2i(tx, ty, kWorldSeed) & 255u) / 255.0f - 0.5f) * 1.1f;
            float cy = (float)ty + 0.5f + ((mu_noise_hash_2i(ty, tx, kWorldSeed ^ 7u) & 255u) / 255.0f - 0.5f) * 1.1f;
            int itx = (int)floorf(cx), ity = (int)floorf(cy);
            if (itx < 1 || itx >= WORLD_W - 1 || ity < 1 || ity >= WORLD_H - 1) continue;
            if (gs->tiles[ity][itx].kind != TILE_GRASS) continue;
            if (is_cottage_rect(cx, cy) || is_stand_rect(cx, cy) || is_board_rect(cx, cy) ||
                is_gazebo_rect(cx, cy) || is_fountain_oval(cx, cy) || is_pond_oval(cx, cy))
                continue;
            /* Keep main garden & campfire clearings open */
            if (cx >= 34.0f && cx <= 52.0f && cy >= 23.0f && cy <= 39.0f) continue;
            if (cx >= 12.0f && cx <= 23.0f && cy >= 24.0f && cy <= 41.0f) continue;
            if (fabsf(cx - LM_CAMP_X) < 5.5f && fabsf(cy - LM_CAMP_Y) < 4.5f) continue;
            if (fabsf(cx - LM_GAZEBO_X) < 5.0f && fabsf(cy - LM_GAZEBO_Y) < 4.0f) continue;
            /* Keep road corridors clear */
            bool near_path = false;
            for (int oy = -1; oy <= 1 && !near_path; ++oy)
                for (int ox = -1; ox <= 1; ++ox) {
                    int nx = itx + ox, ny = ity + oy;
                    if (nx >= 0 && nx < WORLD_W && ny >= 0 && ny < WORLD_H &&
                        (gs->tiles[ny][nx].kind == TILE_PATH || gs->tiles[ny][nx].kind == TILE_PLAZA ||
                         gs->tiles[ny][nx].kind == TILE_TILLED || gs->tiles[ny][nx].kind == TILE_BRIDGE)) {
                        near_path = true; break;
                    }
                }
            if (near_path) continue;

            float density = mu_noise_fbm2(mu_noise_perlin2, cx * 0.14f, cy * 0.14f, kWorldSeed ^ 99u, 3, 2.0f, 0.5f);
            bool border = (tx < 6 || tx >= WORLD_W - 6 || ty < 5 || ty >= WORLD_H - 5);
            int biome = gs->tiles[ity][itx].biome;
            float thresh = border ? -0.45f : (biome == BIOME_WOODS) ? -0.10f : (biome == BIOME_SAKURA) ? -0.02f : 0.18f;
            if (density < thresh) continue;

            uint32_t h = mu_noise_hash_2i(tx * 13, ty * 7, kWorldSeed);
            uint8_t kind = 0, sub = (uint8_t)(h % 5u);
            if (biome == BIOME_SAKURA && (h % 10u) < 8u) { kind = 5; sub = 3; }
            else if (biome == BIOME_WOODS) { kind = 0; sub = (uint8_t)(h % 2u); }
            else if (biome == BIOME_FARM) { kind = 0; sub = (h % 2u) ? 2 : 4; } /* apples & peaches! */
            else if (sub == 3) { kind = 5; }

            gs->decor[gs->decor_count++] = (DecorItem){
                .kind = kind, .sub = sub, .x = cx, .y = cy,
                .scale = 0.85f + ((h >> 8) & 255u) / 255.0f * 0.42f,
                .phase = ((h >> 16) & 255u) / 255.0f * 6.28f,
            };
        }
    }

    /* 7) Cozy Berry Bushes scattered across edges & woods */
    for (int i = 0; i < 65 && gs->decor_count < MAX_DECOR - 160; ++i) {
        float bx = randf(4.0f, WORLD_W - 4.0f), by = randf(4.0f, WORLD_H - 4.0f);
        int tx = (int)floorf(bx), ty = (int)floorf(by);
        if (gs->tiles[ty][tx].kind != TILE_GRASS || is_cottage_rect(bx, by) || is_pond_oval(bx, by)) continue;
        gs->decor[gs->decor_count++] = (DecorItem){
            .kind = 1, .sub = (uint8_t)(i % 3), .x = bx, .y = by,
            .scale = randf(0.82f, 1.18f), .phase = randf(0.0f, 6.28f),
        };
    }

    /* 8) Sanctuary Lanterns along village roads, bridges, gazebo & campfire */
    static const float lanterns[][2] = {
        {41.2f, 27.6f}, {46.5f, 30.8f}, {50.0f, 30.8f}, {46.5f, 34.8f}, {50.0f, 34.8f},
        {44.2f, 32.8f}, {33.5f, 31.2f}, {22.8f, 31.2f}, {13.0f, 31.2f},
        {61.5f, 31.2f}, {69.2f, 29.0f}, {71.8f, 29.0f}, {69.2f, 40.5f}, {71.8f, 40.5f},
        {68.0f, 16.5f}, {72.4f, 16.5f}, {46.8f, 51.4f}, {51.2f, 51.4f},
        {21.2f, 15.2f}, {52.0f, 13.2f}, {35.0f, 13.2f}, {66.0f, 49.0f}, {77.0f, 49.0f},
    };
    for (size_t i = 0; i < sizeof(lanterns) / sizeof(lanterns[0]) && gs->decor_count < MAX_DECOR; ++i) {
        gs->decor[gs->decor_count++] = (DecorItem){
            .kind = 4, .sub = 0, .x = lanterns[i][0], .y = lanterns[i][1],
            .scale = 1.0f, .phase = randf(0.0f, 6.28f),
        };
    }

    /* 9) Lotus Pond lily pads */
    static const float lilies[][2] = {
        {66.2f, 32.6f}, {67.4f, 36.2f}, {73.8f, 32.4f}, {74.6f, 36.4f},
        {68.0f, 37.8f}, {72.6f, 37.6f}, {65.6f, 35.0f}, {75.4f, 34.4f},
    };
    for (size_t i = 0; i < sizeof(lilies) / sizeof(lilies[0]) && gs->decor_count < MAX_DECOR; ++i) {
        gs->decor[gs->decor_count++] = (DecorItem){
            .kind = 3, .sub = (uint8_t)(i % 2), .x = lilies[i][0], .y = lilies[i][1],
            .scale = randf(0.85f, 1.2f), .phase = randf(0.0f, 6.28f),
        };
    }

    /* 10) Wildflowers scattered organically across the whole 96x64 sanctuary */
    for (int i = 0; i < 260 && gs->decor_count < MAX_DECOR; ++i) {
        float fx = randf(3.0f, WORLD_W - 3.0f), fy = randf(3.0f, WORLD_H - 3.0f);
        int tx = (int)floorf(fx), ty = (int)floorf(fy);
        if (gs->tiles[ty][tx].kind != TILE_GRASS) continue;
        if (is_cottage_rect(fx, fy) || is_pond_oval(fx, fy) || is_gazebo_rect(fx, fy)) continue;
        gs->decor[gs->decor_count++] = (DecorItem){
            .kind = 2, .sub = (uint8_t)(i % 4), .x = fx, .y = fy,
            .scale = randf(0.75f, 1.28f), .phase = randf(0.0f, 6.28f),
        };
    }

    /* 11) Butterflies across all biomes */
    Color fly_cols[4] = {
        rgb(255, 224, 110), rgb(255, 168, 204), rgb(166, 220, 255), rgb(245, 240, 255),
    };
    for (int i = 0; i < MAX_FLIES; ++i) {
        gs->flies[i] = (Butterfly){
            .x = randf(6.0f, WORLD_W - 6.0f), .y = randf(6.0f, WORLD_H - 6.0f),
            .angle = randf(0.0f, 6.28f), .speed = randf(0.7f, 1.5f),
            .phase = randf(0.0f, 6.28f), .col = fly_cols[i % 4],
        };
    }

    init_animals_and_npcs(gs);
    push_toast(gs, "Welcome to Sunleaf Sanctuary! (TAB=Map)", rgb(255, 232, 148));
}
