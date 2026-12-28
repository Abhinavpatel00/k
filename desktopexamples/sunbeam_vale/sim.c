#include "game.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SV_PI 3.14159265359f

static uint32_t xorshift32(uint32_t *s) {
    uint32_t x = *s ? *s : 0x9E3779B9u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x;
    return x;
}

static float rng_f(SvGame *g) {
    return (float)(xorshift32(&g->rng) & 0x00FFFFFFu) / (float)0x01000000u;
}

void sv_dir_delta(SvDir d, int *dx, int *dy) {
    static const int kDx[4] = { 0,  1,  0, -1 };
    static const int kDy[4] = { -1, 0,  1,  0 };
    *dx = kDx[(int)d & 3];
    *dy = kDy[(int)d & 3];
}

float sv_dir_yaw(SvDir d) {
    /* GLB forward (-Z) mapped to DIR_N=0, DIR_E=-PI/2, DIR_S=PI, DIR_W=+PI/2 */
    static const float kYaw[4] = { 0.0f, -SV_PI * 0.5f, SV_PI, SV_PI * 0.5f };
    return kYaw[(int)d & 3];
}

void sv_tile_to_world(int tx, int ty, float *ox, float *oz) {
    *ox = ((float)tx + 0.5f) * SV_TILE_SIZE;
    *oz = ((float)ty + 0.5f) * SV_TILE_SIZE;
}

void sv_world_to_tile(float wx, float wz, int *tx, int *ty) {
    *tx = (int)floorf(wx / SV_TILE_SIZE);
    *ty = (int)floorf(wz / SV_TILE_SIZE);
}

static inline bool in_bounds(int tx, int ty) {
    return tx >= 0 && tx < SV_GRID_W && ty >= 0 && ty < SV_GRID_H;
}

int sv_tool_cost(SvTool tool) {
    switch (tool) {
        case TOOL_BELT:       return 4;
        case TOOL_SPLITTER:   return 18;
        case TOOL_FARM_HERB:  return 32;
        case TOOL_FARM_GRAIN: return 34;
        case TOOL_KITCHEN:    return 65;
        case TOOL_ROASTERY:   return 75;
        case TOOL_SPA:        return 70;
        case TOOL_HOTEL:      return 180;
        default:              return 0;
    }
}

const char *sv_tool_name(SvTool tool) {
    switch (tool) {
        case TOOL_INSPECT:    return "Inspect";
        case TOOL_BELT:       return "Belt";
        case TOOL_SPLITTER:   return "Splitter";
        case TOOL_FARM_HERB:  return "Herb Farm";
        case TOOL_FARM_GRAIN: return "Grain Farm";
        case TOOL_KITCHEN:    return "Kitchen";
        case TOOL_ROASTERY:   return "Roastery";
        case TOOL_SPA:        return "Tea Spa";
        case TOOL_HOTEL:      return "Hotel";
        default:              return "";
    }
}

const char *sv_item_name(SvItemKind item) {
    switch (item) {
        case ITEM_HERB:   return "Figs & Herbs";
        case ITEM_GRAIN:  return "Oat Grain";
        case ITEM_MEZZE:  return "Tofu Mezze";
        case ITEM_PASTRY: return "Matcha Tart";
        case ITEM_TEA:    return "Calm Tea";
        default:          return "None";
    }
}

void sv_item_color(SvItemKind item, float out[3]) {
    switch (item) {
        case ITEM_HERB:   out[0] = 0.66f; out[1] = 0.25f; out[2] = 0.44f; break; /* plump fig + herb */
        case ITEM_GRAIN:  out[0] = 0.90f; out[1] = 0.72f; out[2] = 0.28f; break; /* golden oat */
        case ITEM_MEZZE:  out[0] = 0.90f; out[1] = 0.46f; out[2] = 0.24f; break; /* warm terracotta mezze */
        case ITEM_PASTRY: out[0] = 0.38f; out[1] = 0.74f; out[2] = 0.36f; break; /* vibrant matcha tart */
        case ITEM_TEA:    out[0] = 0.28f; out[1] = 0.78f; out[2] = 0.76f; break; /* serene teal tea */
        default:          out[0] = 0.90f; out[1] = 0.90f; out[2] = 0.90f; break;
    }
}

static int item_price(SvItemKind item) {
    switch (item) {
        case ITEM_MEZZE:  return 28;
        case ITEM_PASTRY: return 34;
        case ITEM_TEA:    return 24;
        default:          return 10;
    }
}

void sv_toast(SvGame *g, const char *msg) {
    snprintf(g->toast, sizeof(g->toast), "%s", msg);
    g->toast_t = 3.2f;
}

void sv_push_sfx(SvGame *g, SvSfx sfx) {
    if (sfx == SFX_NONE || g->pending_sfx_n >= 16) return;
    g->pending_sfx[g->pending_sfx_n++] = sfx;
}

static void add_popup(SvGame *g, float wx, float wy, float wz, const char *text, float r, float gr, float b) {
    for (int i = 0; i < SV_MAX_POPUPS; ++i) {
        SvPopup *p = &g->popups[i];
        if (!p->active) {
            p->active = true;
            p->wx = wx;
            p->wy = wy;
            p->wz = wz;
            p->life = 0.0f;
            p->max_life = 1.65f;
            snprintf(p->text, sizeof(p->text), "%s", text);
            p->color[0] = r; p->color[1] = gr; p->color[2] = b;
            return;
        }
    }
}

static SvBldgKind tool_to_bldg(SvTool t) {
    switch (t) {
        case TOOL_BELT:       return BLDG_BELT;
        case TOOL_SPLITTER:   return BLDG_SPLITTER;
        case TOOL_FARM_HERB:  return BLDG_FARM_HERB;
        case TOOL_FARM_GRAIN: return BLDG_FARM_GRAIN;
        case TOOL_KITCHEN:    return BLDG_KITCHEN;
        case TOOL_ROASTERY:   return BLDG_ROASTERY;
        case TOOL_SPA:        return BLDG_SPA;
        case TOOL_HOTEL:      return BLDG_HOTEL;
        default:              return BLDG_NONE;
    }
}

static bool spawn_crate_at(SvGame *g, int tx, int ty, SvItemKind kind, SvDir dir) {
    if (!in_bounds(tx, ty)) return false;
    /* Avoid stacking directly on top of another crate near tile entry */
    for (int i = 0; i < SV_MAX_CRATES; ++i) {
        SvCrate *c = &g->crates[i];
        if (c->active && c->tx == tx && c->ty == ty && c->prog < 0.45f) {
            return false;
        }
    }
    for (int i = 0; i < SV_MAX_CRATES; ++i) {
        SvCrate *c = &g->crates[i];
        if (!c->active) {
            float wx, wz;
            sv_tile_to_world(tx, ty, &wx, &wz);
            c->active = true;
            c->kind = (uint8_t)kind;
            c->dir = (uint8_t)dir;
            c->tx = (int16_t)tx;
            c->ty = (int16_t)ty;
            c->prog = 0.05f;
            c->wx = wx;
            c->wz = wz;
            c->bob_phase = rng_f(g) * 6.283f;
            return true;
        }
    }
    return false;
}

static int register_hotel(SvGame *g, int tx, int ty, const char *name, SvItemKind craving) {
    if (g->hotel_count >= SV_MAX_HOTELS) return -1;
    int id = g->hotel_count++;
    SvHotel *h = &g->hotels[id];
    memset(h, 0, sizeof(*h));
    h->active = true;
    h->tx = (int16_t)tx;
    h->ty = (int16_t)ty;
    snprintf(h->name, sizeof(h->name), "%s", name);
    h->craving = (uint8_t)craving;
    h->capacity = 6;
    h->stars = 2;
    h->stock_mezze = 1;
    h->stock_pastry = 0;
    h->stock_tea = 0;
    h->crave_timer = 14.0f + (float)id * 5.0f;

    for (int dy = 0; dy < 2; ++dy) {
        for (int dx = 0; dx < 2; ++dx) {
            SvTile *t = &g->grid[ty + dy][tx + dx];
            t->bldg = (dx == 0 && dy == 0) ? BLDG_HOTEL : BLDG_HOTEL_PART;
            t->hotel_id = (int16_t)id;
            t->dir = DIR_S;
            t->pulse = 1.0f;
        }
    }
    return id;
}

bool sv_can_place(const SvGame *g, int tx, int ty, SvTool tool) {
    if (tool == TOOL_INSPECT) return in_bounds(tx, ty);
    if (tool == TOOL_HOTEL) {
        if (g->hotel_count >= SV_MAX_HOTELS) return false;
        for (int dy = 0; dy < 2; ++dy) {
            for (int dx = 0; dx < 2; ++dx) {
                int nx = tx + dx, ny = ty + dy;
                if (!in_bounds(nx, ny)) return false;
                const SvTile *t = &g->grid[ny][nx];
                if (t->terrain == TERR_WATER || t->terrain == TERR_CLIFF) return false;
                if (t->bldg != BLDG_NONE) return false;
            }
        }
        return true;
    }
    if (!in_bounds(tx, ty)) return false;
    const SvTile *t = &g->grid[ty][tx];
    if (t->terrain == TERR_CLIFF) return false;
    if (t->terrain == TERR_WATER && tool != TOOL_BELT) return false;
    if (t->bldg != BLDG_NONE) {
        /* Allow re-rotating / replacing an existing belt smoothly while dragging */
        if (tool == TOOL_BELT && t->bldg == BLDG_BELT) return true;
        return false;
    }
    return true;
}

bool sv_place_tool(SvGame *g, int tx, int ty, SvTool tool, SvDir dir) {
    if (tool == TOOL_INSPECT) return false;
    if (!sv_can_place(g, tx, ty, tool)) {
        sv_push_sfx(g, SFX_ERROR);
        return false;
    }

    SvTile *t = &g->grid[ty][tx];
    if (tool == TOOL_BELT && t->bldg == BLDG_BELT) {
        if (t->dir != (uint8_t)dir) {
            t->dir = (uint8_t)dir;
            t->pulse = 0.6f;
            sv_push_sfx(g, SFX_PLACE);
        }
        return true;
    }

    int cost = sv_tool_cost(tool);
    if (g->coins < cost) {
        char buf[64];
        snprintf(buf, sizeof(buf), "Need %dc for %s", cost, sv_tool_name(tool));
        sv_toast(g, buf);
        sv_push_sfx(g, SFX_ERROR);
        return false;
    }

    g->coins -= cost;
    if (tool == TOOL_HOTEL) {
        static const char *kNames[] = {
            "Terrace Riad", "Olive Conservatory", "Canal Bathhouse",
            "Saffron Villa", "Cedar Courtyard", "Fig Pavilion",
            "Sunlit Cloister", "Verbena Inn", "Solstice Suites"
        };
        const char *nm = kNames[g->hotel_count % 9];
        static const SvItemKind kCrave[] = { ITEM_MEZZE, ITEM_PASTRY, ITEM_TEA };
        register_hotel(g, tx, ty, nm, kCrave[g->hotel_count % 3]);
        float wx, wz;
        sv_tile_to_world(tx, ty, &wx, &wz);
        add_popup(g, wx + 1.0f, 4.2f, wz + 1.0f, "NEW HOTEL!", 1.0f, 0.86f, 0.36f);
        sv_toast(g, "New vegan hotel opened! Connect belts to serve guests.");
        sv_push_sfx(g, SFX_BUILD_HOTEL);
        return true;
    }

    t->bldg = (uint8_t)tool_to_bldg(tool);
    t->dir = (uint8_t)dir;
    t->timer = 0.0f;
    t->in_a = 0;
    t->in_b = 0;
    t->out_item = ITEM_NONE;
    t->pulse = 1.0f;
    if (t->terrain == TERR_WATER && tool == TOOL_BELT) {
        t->terrain = TERR_BRIDGE;
    }
    sv_push_sfx(g, SFX_PLACE);
    return true;
}

bool sv_remove_at(SvGame *g, int tx, int ty) {
    if (!in_bounds(tx, ty)) return false;
    SvTile *t = &g->grid[ty][tx];
    if (t->bldg == BLDG_NONE || t->bldg == BLDG_HOTEL || t->bldg == BLDG_HOTEL_PART) return false;

    int refund = 0;
    switch (t->bldg) {
        case BLDG_BELT:       refund = 3;  break;
        case BLDG_SPLITTER:   refund = 14; break;
        case BLDG_FARM_HERB:  refund = 24; break;
        case BLDG_FARM_GRAIN: refund = 26; break;
        case BLDG_KITCHEN:    refund = 50; break;
        case BLDG_ROASTERY:   refund = 56; break;
        case BLDG_SPA:        refund = 52; break;
        default: break;
    }
    g->coins += refund;
    t->bldg = BLDG_NONE;
    t->in_a = t->in_b = 0;
    t->out_item = ITEM_NONE;
    t->timer = 0.0f;

    /* Remove crates sitting on cleared tile */
    for (int i = 0; i < SV_MAX_CRATES; ++i) {
        if (g->crates[i].active && g->crates[i].tx == tx && g->crates[i].ty == ty) {
            g->crates[i].active = false;
        }
    }
    sv_push_sfx(g, SFX_REMOVE);
    return true;
}

static void place_belt_line(SvGame *g, int x0, int y0, int x1, int y1) {
    int x = x0, y = y0;
    while (x != x1 || y != y1) {
        SvDir d = DIR_E;
        if (x < x1) d = DIR_E;
        else if (x > x1) d = DIR_W;
        else if (y < y1) d = DIR_S;
        else if (y > y1) d = DIR_N;
        if (in_bounds(x, y) && g->grid[y][x].bldg == BLDG_NONE) {
            g->grid[y][x].bldg = BLDG_BELT;
            g->grid[y][x].dir = (uint8_t)d;
            if (g->grid[y][x].terrain == TERR_WATER) g->grid[y][x].terrain = TERR_BRIDGE;
        }
        int dx, dy;
        sv_dir_delta(d, &dx, &dy);
        x += dx;
        y += dy;
    }
}

static void generate_valley(SvGame *g) {
    for (int y = 0; y < SV_GRID_H; ++y) {
        for (int x = 0; x < SV_GRID_W; ++x) {
            SvTile *t = &g->grid[y][x];
            memset(t, 0, sizeof(*t));
            t->hotel_id = -1;
            t->terrain = TERR_GRASS;

            /* Soft cliff border around valley rim */
            if (x == 0 || y == 0 || x == SV_GRID_W - 1 || y == SV_GRID_H - 1) {
                t->terrain = TERR_CLIFF;
            }
        }
    }

    /* Winding turquoise garden canal running North-South through east-center */
    for (int y = 1; y < SV_GRID_H - 1; ++y) {
        float cx = 21.5f + sinf((float)y * 0.28f) * 2.1f;
        int ix = (int)floorf(cx);
        for (int dx = 0; dx <= 1; ++dx) {
            int tx = ix + dx;
            if (tx > 1 && tx < SV_GRID_W - 2) {
                g->grid[y][tx].terrain = TERR_WATER;
            }
        }
    }

    /* Lush fertile soil belts beside the canal & west orchard */
    for (int y = 5; y <= 22; ++y) {
        for (int x = 3; x <= 9; ++x) {
            if (((x + y) % 3) != 0 && g->grid[y][x].terrain == TERR_GRASS) {
                g->grid[y][x].terrain = TERR_FERTILE;
            }
        }
        for (int x = 16; x <= 26; ++x) {
            if (g->grid[y][x].terrain == TERR_GRASS) {
                float cx = 21.5f + sinf((float)y * 0.28f) * 2.1f;
                if (fabsf((float)x - cx) < 3.6f) g->grid[y][x].terrain = TERR_FERTILE;
            }
        }
    }

    /* Cobblestone guest promenade from South-West Valley Gate linking all 3 hotels */
    for (int x = 2; x <= 32; ++x) {
        SvTile *t = &g->grid[17][x];
        if (t->terrain == TERR_WATER) t->terrain = TERR_BRIDGE;
        else if (t->terrain != TERR_CLIFF) t->terrain = TERR_PATH;
    }
    for (int y = 9; y <= 17; ++y) {
        if (g->grid[y][15].terrain == TERR_GRASS || g->grid[y][15].terrain == TERR_FERTILE) {
            g->grid[y][15].terrain = TERR_PATH;
        }
    }
    for (int y = 13; y <= 17; ++y) {
        if (g->grid[y][28].terrain == TERR_GRASS || g->grid[y][28].terrain == TERR_FERTILE) {
            g->grid[y][28].terrain = TERR_PATH;
        }
    }
    for (int y = 17; y <= 26; ++y) {
        g->grid[y][6].terrain = TERR_PATH;
    }

    /* Three distinctive starter vegan hotels across the valley */
    register_hotel(g, 9,  12, "Terrace Riad",       ITEM_MEZZE);
    register_hotel(g, 14,  6, "Olive Conservatory", ITEM_PASTRY);
    register_hotel(g, 27, 10, "Canal Bathhouse",    ITEM_TEA);

    /* Pre-built living supply chain feeding Hotel 1 ("Terrace Riad") from frame 1! */
    g->grid[13][3].bldg = BLDG_FARM_HERB;  g->grid[13][3].dir = DIR_E;
    g->grid[12][3].bldg = BLDG_FARM_GRAIN; g->grid[12][3].dir = DIR_E;
    g->grid[13][6].bldg = BLDG_KITCHEN;    g->grid[13][6].dir = DIR_E;
    g->grid[13][6].in_a = 1; g->grid[13][6].in_b = 1;
    place_belt_line(g, 4, 13, 6, 13);
    place_belt_line(g, 4, 12, 6, 12);
    g->grid[12][6].bldg = BLDG_BELT; g->grid[12][6].dir = DIR_S;
    place_belt_line(g, 7, 13, 9, 13);

    /* Starter herb farm + partial belt pointing toward Hotel 2 to invite expansion */
    g->grid[7][9].bldg = BLDG_FARM_GRAIN; g->grid[7][9].dir = DIR_E;
    place_belt_line(g, 10, 7, 12, 7);

    /* Starter crates gliding right away so world feels alive instantly */
    spawn_crate_at(g, 4, 13, ITEM_HERB, DIR_E);
    spawn_crate_at(g, 5, 12, ITEM_GRAIN, DIR_E);
    spawn_crate_at(g, 7, 13, ITEM_MEZZE, DIR_E);
    spawn_crate_at(g, 8, 13, ITEM_MEZZE, DIR_E);
    spawn_crate_at(g, 10, 7, ITEM_GRAIN, DIR_E);

    /* Starter tea farm across bridge near Hotel 3 */
    g->grid[19][25].bldg = BLDG_FARM_HERB; g->grid[19][25].dir = DIR_E;

    /* Scenic Mediterranean olive groves around cliffs & canal banks */
    g->tree_count = 0;
    for (int i = 0; i < 92 && g->tree_count < SV_MAX_TREES; ++i) {
        int tx = 1 + (int)(rng_f(g) * (SV_GRID_W - 2));
        int ty = 1 + (int)(rng_f(g) * (SV_GRID_H - 2));
        SvTile *t = &g->grid[ty][tx];
        if (t->terrain != TERR_GRASS || t->bldg != BLDG_NONE) continue;
        /* Keep central buildable courtyard open and clean */
        if (tx >= 2 && tx <= 18 && ty >= 5 && ty <= 20) {
            if (rng_f(g) > 0.14f) continue;
        }
        if (tx >= 24 && tx <= 31 && ty >= 8 && ty <= 21) {
            if (rng_f(g) > 0.22f) continue;
        }
        float wx, wz;
        sv_tile_to_world(tx, ty, &wx, &wz);
        SvProp *p = &g->trees[g->tree_count++];
        p->x = wx + (rng_f(g) - 0.5f) * 0.7f;
        p->z = wz + (rng_f(g) - 0.5f) * 0.7f;
        p->yaw = rng_f(g) * 6.283f;
        p->scale = 0.78f + rng_f(g) * 0.52f;
        p->variant = (uint8_t)(xorshift32(&g->rng) & 1u);
    }

    /* Cozy brass courtyard lantern posts along promenades & hotels */
    g->lantern_count = 0;
    const int lpos[][2] = {
        {8,16}, {11,16}, {14,16}, {17,16}, {20,16}, {23,16}, {26,16}, {29,16},
        {14,9}, {16,9}, {27,13}, {29,13}, {5,20}, {7,20}, {5,24}, {7,24},
        {13,5}, {16,5}, {26,9}, {30,9}, {8,11}, {11,11}
    };
    for (size_t i = 0; i < sizeof(lpos) / sizeof(lpos[0]) && g->lantern_count < SV_MAX_LANTERNS; ++i) {
        int lx = lpos[i][0], ly = lpos[i][1];
        if (!in_bounds(lx, ly) || g->grid[ly][lx].terrain == TERR_WATER || g->grid[ly][lx].terrain == TERR_CLIFF) continue;
        float wx, wz;
        sv_tile_to_world(lx, ly, &wx, &wz);
        SvProp *p = &g->lanterns[g->lantern_count++];
        p->x = wx - 0.65f;
        p->z = wz - 0.65f;
        p->yaw = (i & 1) ? 0.0f : SV_PI;
        p->scale = 0.92f;
    }
}

static void spawn_guest(SvGame *g, int target_hotel) {
    if (target_hotel < 0 || target_hotel >= g->hotel_count) return;
    SvHotel *h = &g->hotels[target_hotel];
    if (!h->active || h->guests_inside >= h->capacity) return;

    int slot = -1;
    for (int i = 0; i < SV_MAX_GUESTS; ++i) {
        if (!g->guests[i].active) { slot = i; break; }
    }
    if (slot < 0) return;

    static const float kPalette[][3] = {
        { 0.88f, 0.42f, 0.30f }, /* terracotta */
        { 0.24f, 0.64f, 0.62f }, /* sage teal */
        { 0.92f, 0.72f, 0.26f }, /* saffron */
        { 0.54f, 0.66f, 0.36f }, /* olive */
        { 0.72f, 0.46f, 0.62f }, /* fig plum */
        { 0.94f, 0.90f, 0.82f }  /* warm linen */
    };
    int ci = (int)(xorshift32(&g->rng) % 6u);

    SvGuest *gu = &g->guests[slot];
    gu->active = true;
    gu->state = GUEST_WALK_TO_HOTEL;
    gu->hotel_id = (int16_t)target_hotel;
    gu->want_item = h->craving;
    gu->wx = (6.5f + (rng_f(g) - 0.5f) * 1.1f) * SV_TILE_SIZE;
    gu->wz = (25.5f + rng_f(g) * 0.8f) * SV_TILE_SIZE;
    gu->yaw = 0.0f;
    gu->speed = 2.6f + rng_f(g) * 0.9f;
    gu->stay_timer = 11.0f + rng_f(g) * 6.0f;
    gu->patience = 1.0f;
    gu->bob_phase = rng_f(g) * 6.283f;
    gu->tint[0] = kPalette[ci][0];
    gu->tint[1] = kPalette[ci][1];
    gu->tint[2] = kPalette[ci][2];
}

void sv_sim_init(SvGame *g) {
    memset(g, 0, sizeof(*g));
    g->rng = 0x51A7C02Eu;
    g->coins = 260;
    g->day = 1;
    g->day_time = 0.24f; /* warm bright morning sunlight */
    g->speed_mul = 1;
    g->tool = TOOL_BELT;
    g->build_dir = DIR_E;
    g->selected_hotel = -1;

    /* Centered scenic view over Terrace Riad + Canal + Olive Conservatory */
    g->cam_tx = 28.0f;
    g->cam_tz = 26.0f;
    g->cam_yaw = 0.48f;
    g->cam_pitch = 0.62f;
    g->cam_dist = 42.0f;

    generate_valley(g);

    /* Spawn cozy initial low-poly guests walking across the promenades */
    for (int i = 0; i < 9; ++i) {
        int hid = i % g->hotel_count;
        spawn_guest(g, hid);
        /* Scatter initial positions along the stone walk */
        SvGuest *gu = &g->guests[i];
        if (gu->active) {
            float hx, hz;
            sv_tile_to_world(g->hotels[hid].tx, g->hotels[hid].ty, &hx, &hz);
            float t = 0.22f + 0.62f * (float)i / 9.0f;
            gu->wx = gu->wx * (1.0f - t) + (hx + 1.0f) * t;
            gu->wz = gu->wz * (1.0f - t) + (hz + 3.2f) * t;
        }
    }
    sv_toast(g, "Build farms & roller belts to feed all 3 vegan hotels!");
}

static bool hotel_consume(SvHotel *h, SvItemKind item) {
    if (item == ITEM_MEZZE  && h->stock_mezze  > 0) { h->stock_mezze--;  return true; }
    if (item == ITEM_PASTRY && h->stock_pastry > 0) { h->stock_pastry--; return true; }
    if (item == ITEM_TEA    && h->stock_tea    > 0) { h->stock_tea--;    return true; }
    if (h->stock_mezze  > 0) { h->stock_mezze--;  return true; }
    if (h->stock_pastry > 0) { h->stock_pastry--; return true; }
    if (h->stock_tea    > 0) { h->stock_tea--;    return true; }
    return false;
}

static void hotel_deliver(SvGame *g, SvHotel *h, SvItemKind item) {
    switch (item) {
        case ITEM_MEZZE:  if (h->stock_mezze  < 20) h->stock_mezze++;  break;
        case ITEM_PASTRY: if (h->stock_pastry < 20) h->stock_pastry++; break;
        case ITEM_TEA:    if (h->stock_tea    < 20) h->stock_tea++;    break;
        default: {
            /* Raw produce directly accepted at low margin */
            int earn = 8;
            g->coins += earn;
            float hx, hz;
            sv_tile_to_world(h->tx, h->ty, &hx, &hz);
            char buf[24];
            snprintf(buf, sizeof(buf), "+%dc", earn);
            add_popup(g, hx + 1.0f, 3.8f, hz + 1.0f, buf, 0.85f, 0.90f, 0.65f);
            return;
        }
    }
    h->serve_anim = 1.0f;
}

static bool try_push_output(SvGame *g, int tx, int ty, SvTile *t) {
    if (t->out_item == ITEM_NONE) return false;
    int dx, dy;
    sv_dir_delta((SvDir)t->dir, &dx, &dy);
    int nx = tx + dx, ny = ty + dy;
    if (!in_bounds(nx, ny)) return false;

    SvTile *nt = &g->grid[ny][nx];
    if (nt->bldg == BLDG_BELT || nt->bldg == BLDG_SPLITTER) {
        if (spawn_crate_at(g, nx, ny, (SvItemKind)t->out_item, (SvDir)nt->dir)) {
            t->out_item = ITEM_NONE;
            t->pulse = 0.55f;
            return true;
        }
    } else if (nt->bldg == BLDG_HOTEL || nt->bldg == BLDG_HOTEL_PART) {
        if (nt->hotel_id >= 0 && nt->hotel_id < g->hotel_count) {
            hotel_deliver(g, &g->hotels[nt->hotel_id], (SvItemKind)t->out_item);
            t->out_item = ITEM_NONE;
            return true;
        }
    }
    /* Fallback: try any adjacent belt/hotel */
    for (int d = 0; d < 4; ++d) {
        sv_dir_delta((SvDir)d, &dx, &dy);
        int ax = tx + dx, ay = ty + dy;
        if (!in_bounds(ax, ay)) continue;
        SvTile *at = &g->grid[ay][ax];
        if (at->bldg == BLDG_BELT && spawn_crate_at(g, ax, ay, (SvItemKind)t->out_item, (SvDir)at->dir)) {
            t->out_item = ITEM_NONE;
            return true;
        }
    }
    return false;
}

static bool tile_accept_crate(SvGame *g, SvTile *nt, SvItemKind kind) {
    if (nt->bldg == BLDG_KITCHEN) {
        if (kind == ITEM_HERB  && nt->in_a < 6) { nt->in_a++; return true; }
        if (kind == ITEM_GRAIN && nt->in_b < 6) { nt->in_b++; return true; }
        return false;
    }
    if (nt->bldg == BLDG_ROASTERY) {
        if ((kind == ITEM_GRAIN || kind == ITEM_HERB) && nt->in_a < 6) { nt->in_a++; return true; }
        return false;
    }
    if (nt->bldg == BLDG_SPA) {
        if (kind == ITEM_HERB && nt->in_a < 6) { nt->in_a++; return true; }
        return false;
    }
    if (nt->bldg == BLDG_HOTEL || nt->bldg == BLDG_HOTEL_PART) {
        if (nt->hotel_id >= 0 && nt->hotel_id < g->hotel_count) {
            hotel_deliver(g, &g->hotels[nt->hotel_id], kind);
            return true;
        }
    }
    return false;
}

static bool tile_has_crate_at(const SvGame *g, int tx, int ty, int skip_idx) {
    for (int i = 0; i < SV_MAX_CRATES; ++i) {
        if (i == skip_idx) continue;
        const SvCrate *c = &g->crates[i];
        if (c->active && c->tx == tx && c->ty == ty && c->prog < 0.55f) return true;
    }
    return false;
}

static void sim_step(SvGame *g, float dt) {
    g->elapsed += dt;

    /* Day cycle (~150s full sunlit Mediterranean day) */
    g->day_time += dt / 150.0f;
    if (g->day_time >= 1.0f) {
        g->day_time -= 1.0f;
        g->day++;
        int bonus = 30 + g->hotel_count * 25;
        g->coins += bonus;
        char buf[64];
        snprintf(buf, sizeof(buf), "Dawn of Day %d! Hospitality bonus +%dc", g->day, bonus);
        sv_toast(g, buf);
        sv_push_sfx(g, SFX_DAWN);
    }

    /* Update production buildings */
    for (int y = 0; y < SV_GRID_H; ++y) {
        for (int x = 0; x < SV_GRID_W; ++x) {
            SvTile *t = &g->grid[y][x];
            if (t->pulse > 0.0f) t->pulse = fmaxf(0.0f, t->pulse - dt * 3.0f);

            if (t->bldg == BLDG_FARM_HERB || t->bldg == BLDG_FARM_GRAIN) {
                float mult = (t->terrain == TERR_FERTILE) ? 1.4f : 1.0f;
                if (t->out_item == ITEM_NONE) {
                    t->timer += dt * mult;
                    if (t->timer >= 3.2f) {
                        t->timer = 0.0f;
                        t->out_item = (t->bldg == BLDG_FARM_HERB) ? ITEM_HERB : ITEM_GRAIN;
                        t->pulse = 0.7f;
                    }
                }
                if (t->out_item != ITEM_NONE) try_push_output(g, x, y, t);
            } else if (t->bldg == BLDG_KITCHEN) {
                if (t->out_item == ITEM_NONE && t->in_a > 0 && t->in_b > 0) {
                    t->timer += dt;
                    if (t->timer >= 2.8f) {
                        t->timer = 0.0f;
                        t->in_a--;
                        t->in_b--;
                        t->out_item = ITEM_MEZZE;
                        t->pulse = 1.0f;
                        sv_push_sfx(g, SFX_CRAFT);
                    }
                }
                if (t->out_item != ITEM_NONE) try_push_output(g, x, y, t);
            } else if (t->bldg == BLDG_ROASTERY) {
                if (t->out_item == ITEM_NONE && t->in_a > 0) {
                    t->timer += dt;
                    if (t->timer >= 3.0f) {
                        t->timer = 0.0f;
                        t->in_a--;
                        t->out_item = ITEM_PASTRY;
                        t->pulse = 1.0f;
                        sv_push_sfx(g, SFX_CRAFT);
                    }
                }
                if (t->out_item != ITEM_NONE) try_push_output(g, x, y, t);
            } else if (t->bldg == BLDG_SPA) {
                if (t->out_item == ITEM_NONE && t->in_a > 0) {
                    t->timer += dt;
                    if (t->timer >= 2.6f) {
                        t->timer = 0.0f;
                        t->in_a--;
                        t->out_item = ITEM_TEA;
                        t->pulse = 1.0f;
                        sv_push_sfx(g, SFX_CRAFT);
                    }
                }
                if (t->out_item != ITEM_NONE) try_push_output(g, x, y, t);
            }
        }
    }

    /* Advance crates smoothly along wooden roller belts & splitters */
    const float belt_speed = 1.45f; /* tiles per second */
    for (int i = 0; i < SV_MAX_CRATES; ++i) {
        SvCrate *c = &g->crates[i];
        if (!c->active) continue;
        if (!in_bounds(c->tx, c->ty)) { c->active = false; continue; }

        SvTile *t = &g->grid[c->tx][c->ty];
        if (t->bldg != BLDG_BELT && t->bldg != BLDG_SPLITTER) {
            c->active = false;
            continue;
        }
        c->dir = t->dir;

        int dx, dy;
        sv_dir_delta((SvDir)c->dir, &dx, &dy);
        float target_prog = c->prog + belt_speed * dt;
        if (target_prog >= 1.0f) {
            int nx = c->tx + dx, ny = c->ty + dy;
            if (t->bldg == BLDG_SPLITTER) {
                /* Round-robin across outgoing connected belts */
                bool moved = false;
                for (int k = 0; k < 4; ++k) {
                    int nd = (t->split_rr + k) & 3;
                    int sdx, sdy;
                    sv_dir_delta((SvDir)nd, &sdx, &sdy);
                    int sx = c->tx + sdx, sy = c->ty + sdy;
                    if (!in_bounds(sx, sy)) continue;
                    SvTile *st = &g->grid[sy][sx];
                    if (st->bldg == BLDG_BELT && st->dir != (uint8_t)((nd + 2) & 3)) {
                        if (!tile_has_crate_at(g, sx, sy, i)) {
                            c->tx = (int16_t)sx;
                            c->ty = (int16_t)sy;
                            c->dir = st->dir;
                            c->prog = 0.0f;
                            t->split_rr = (uint8_t)((nd + 1) & 3);
                            moved = true;
                            break;
                        }
                    } else if (tile_accept_crate(g, st, (SvItemKind)c->kind)) {
                        c->active = false;
                        t->split_rr = (uint8_t)((nd + 1) & 3);
                        moved = true;
                        break;
                    }
                }
                if (!moved) c->prog = 0.95f;
            } else if (in_bounds(nx, ny)) {
                SvTile *nt = &g->grid[ny][nx];
                if (nt->bldg == BLDG_BELT || nt->bldg == BLDG_SPLITTER) {
                    if (!tile_has_crate_at(g, nx, ny, i)) {
                        c->tx = (int16_t)nx;
                        c->ty = (int16_t)ny;
                        c->dir = nt->dir;
                        c->prog = target_prog - 1.0f;
                    } else {
                        c->prog = 0.95f;
                    }
                } else if (tile_accept_crate(g, nt, (SvItemKind)c->kind)) {
                    c->active = false;
                } else {
                    c->prog = 0.95f;
                }
            } else {
                c->prog = 0.95f;
            }
        } else {
            c->prog = target_prog;
        }

        if (c->active) {
            float cx, cz;
            sv_tile_to_world(c->tx, c->ty, &cx, &cz);
            sv_dir_delta((SvDir)c->dir, &dx, &dy);
            float off = (c->prog - 0.5f) * SV_TILE_SIZE;
            c->wx = cx + (float)dx * off;
            c->wz = cz + (float)dy * off;
        }
    }

    /* Update hotels & rotate cozy cravings */
    for (int i = 0; i < g->hotel_count; ++i) {
        SvHotel *h = &g->hotels[i];
        if (!h->active) continue;
        if (h->serve_anim > 0.0f) h->serve_anim = fmaxf(0.0f, h->serve_anim - dt * 2.2f);
        h->crave_timer -= dt;
        if (h->crave_timer <= 0.0f) {
            h->crave_timer = 26.0f + rng_f(g) * 14.0f;
            static const SvItemKind kDish[3] = { ITEM_MEZZE, ITEM_PASTRY, ITEM_TEA };
            h->craving = (uint8_t)kDish[(xorshift32(&g->rng)) % 3u];
        }
    }

    /* Spawn new low-poly guests strolling in from Valley Gate */
    g->guest_spawn_t -= dt;
    if (g->guest_spawn_t <= 0.0f && g->hotel_count > 0) {
        g->guest_spawn_t = 3.6f;
        int hid = (int)(xorshift32(&g->rng) % (uint32_t)g->hotel_count);
        spawn_guest(g, hid);
    }

    /* Update guests */
    for (int i = 0; i < SV_MAX_GUESTS; ++i) {
        SvGuest *gu = &g->guests[i];
        if (!gu->active) continue;
        gu->bob_phase += dt * 7.5f;

        if (gu->hotel_id < 0 || gu->hotel_id >= g->hotel_count) {
            gu->active = false;
            continue;
        }
        SvHotel *h = &g->hotels[gu->hotel_id];
        float hx, hz;
        sv_tile_to_world(h->tx, h->ty, &hx, &hz);
        float door_x = hx + 1.0f;
        float door_z = hz + 3.05f;

        if (gu->state == GUEST_WALK_TO_HOTEL) {
            float dx = door_x - gu->wx;
            float dz = door_z - gu->wz;
            float dist = sqrtf(dx * dx + dz * dz);
            if (dist < 0.75f) {
                gu->state = GUEST_STAYING;
                gu->stay_timer = 5.5f + rng_f(g) * 3.5f;
                if (h->guests_inside < h->capacity) h->guests_inside++;
                sv_push_sfx(g, SFX_CHECKIN);
            } else {
                float step = gu->speed * dt / dist;
                gu->wx += dx * step;
                gu->wz += dz * step;
                gu->yaw = atan2f(-dx, -dz);
            }
        } else if (gu->state == GUEST_STAYING) {
            gu->stay_timer -= dt;
            if (gu->stay_timer <= 0.0f) {
                if (h->guests_inside > 0) h->guests_inside--;
                bool fed = hotel_consume(h, (SvItemKind)gu->want_item);
                if (fed) {
                    int price = item_price((SvItemKind)gu->want_item);
                    int tip = (h->stock_tea > 0) ? 8 : 3;
                    int earn = price + tip;
                    g->coins += earn;
                    g->served_total++;
                    h->served_total++;
                    if (h->served_total >= 4)  h->stars = 3;
                    if (h->served_total >= 12) h->stars = 4;
                    if (h->served_total >= 26) h->stars = 5;
                    char buf[24];
                    snprintf(buf, sizeof(buf), "+%dc", earn);
                    add_popup(g, door_x, 3.6f, door_z - 0.8f, buf, 1.0f, 0.86f, 0.32f);
                    sv_push_sfx(g, SFX_SERVE);
                } else {
                    add_popup(g, door_x, 3.5f, door_z - 0.8f, "hungry", 0.94f, 0.56f, 0.44f);
                }
                gu->state = GUEST_LEAVING;
            }
        } else {
            /* Walk happily back toward Valley Gate */
            float gx = 6.5f * SV_TILE_SIZE;
            float gz = 26.2f * SV_TILE_SIZE;
            float dx = gx - gu->wx;
            float dz = gz - gu->wz;
            float dist = sqrtf(dx * dx + dz * dz);
            if (dist < 1.2f) {
                gu->active = false;
            } else {
                float step = gu->speed * 1.1f * dt / dist;
                gu->wx += dx * step;
                gu->wz += dz * step;
                gu->yaw = atan2f(-dx, -dz);
            }
        }
    }

    /* Float popups */
    for (int i = 0; i < SV_MAX_POPUPS; ++i) {
        SvPopup *p = &g->popups[i];
        if (!p->active) continue;
        p->life += dt;
        p->wy += dt * 1.35f;
        if (p->life >= p->max_life) p->active = false;
    }
}

void sv_sim_tick(SvGame *g, float dt) {
    if (g->toast_t > 0.0f) g->toast_t = fmaxf(0.0f, g->toast_t - dt);
    if (g->paused) return;
    float scaled = dt * (float)g->speed_mul;
    /* Fixed small substeps keep belt/guest flow silky even at 3x speed */
    while (scaled > 0.0f) {
        float step = fminf(scaled, 0.033f);
        sim_step(g, step);
        scaled -= step;
    }
}

bool sv_save_game(const SvGame *g, const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    const uint32_t magic = 0x5356414Cu; /* 'SVAL' */
    fwrite(&magic, 4, 1, f);
    fwrite(&g->coins, sizeof(g->coins), 1, f);
    fwrite(&g->served_total, sizeof(g->served_total), 1, f);
    fwrite(&g->day, sizeof(g->day), 1, f);
    fwrite(&g->day_time, sizeof(g->day_time), 1, f);
    fwrite(&g->hotel_count, sizeof(g->hotel_count), 1, f);
    fwrite(g->hotels, sizeof(g->hotels), 1, f);
    fwrite(g->grid, sizeof(g->grid), 1, f);
    fclose(f);
    return true;
}

bool sv_load_game(SvGame *g, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    uint32_t magic = 0;
    if (fread(&magic, 4, 1, f) != 1 || magic != 0x5356414Cu) {
        fclose(f);
        return false;
    }
    bool ok = fread(&g->coins, sizeof(g->coins), 1, f) == 1 &&
              fread(&g->served_total, sizeof(g->served_total), 1, f) == 1 &&
              fread(&g->day, sizeof(g->day), 1, f) == 1 &&
              fread(&g->day_time, sizeof(g->day_time), 1, f) == 1 &&
              fread(&g->hotel_count, sizeof(g->hotel_count), 1, f) == 1 &&
              fread(g->hotels, sizeof(g->hotels), 1, f) == 1 &&
              fread(g->grid, sizeof(g->grid), 1, f) == 1;
    fclose(f);
    return ok;
}
