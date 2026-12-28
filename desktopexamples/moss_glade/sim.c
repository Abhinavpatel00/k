#include "game.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ----------------------------------------------------------------------- */
/* Cozy Storybook Palettes & Lighting Moods                                */
/* ----------------------------------------------------------------------- */

const MgPalette g_mg_palettes[MG_PALETTE_COUNT] = {
    { "Limestone",  {0.62f, 0.56f, 0.47f}, {0.56f, 0.17f, 0.11f}, {0.48f, 0.43f, 0.36f} },
    { "Blush Rose", {0.72f, 0.50f, 0.46f}, {0.18f, 0.22f, 0.34f}, {0.54f, 0.47f, 0.40f} },
    { "Butter",     {0.78f, 0.65f, 0.42f}, {0.22f, 0.32f, 0.17f}, {0.52f, 0.45f, 0.36f} },
    { "Moss Stone", {0.42f, 0.46f, 0.38f}, {0.38f, 0.16f, 0.24f}, {0.36f, 0.38f, 0.31f} },
    { "Cream",      {0.80f, 0.72f, 0.58f}, {0.62f, 0.26f, 0.11f}, {0.54f, 0.48f, 0.39f} },
};

const MgMoodPreset g_mg_moods[MG_MOOD_COUNT] = {
    {
        "Morning Dew",
        {0.58f, 0.66f, 0.48f}, {1.65f, 1.48f, 1.18f},
        {0.18f, 0.42f, 0.85f}, {0.62f, 0.78f, 0.88f},
        {0.52f, 0.68f, 0.78f}, 0.0110f, 0.0f, 0.32f
    },
    {
        "Golden Hour",
        {0.78f, 0.36f, 0.50f}, {2.08f, 1.22f, 0.62f},
        {0.18f, 0.32f, 0.72f}, {0.96f, 0.58f, 0.34f},
        {0.80f, 0.52f, 0.38f}, 0.0110f, 0.45f, 1.45f
    },
    {
        "Storybook Dusk",
        {-0.62f, 0.24f, 0.74f}, {0.98f, 0.52f, 0.68f},
        {0.05f, 0.08f, 0.26f}, {0.42f, 0.22f, 0.38f},
        {0.18f, 0.14f, 0.28f}, 0.0135f, 0.92f, 2.35f
    },
    {
        "Misty Dawn",
        {-0.55f, 0.42f, -0.72f}, {1.50f, 1.15f, 0.96f},
        {0.28f, 0.42f, 0.68f}, {0.82f, 0.66f, 0.62f},
        {0.68f, 0.62f, 0.64f}, 0.0165f, 0.22f, 0.75f
    }
};

static uint32_t s_rng = 0xC0216ADEu;
static float frand01(void) {
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 17;
    s_rng ^= s_rng << 5;
    return (float)(s_rng & 0xFFFFFFu) / (float)0x1000000u;
}

static float clampf(float v, float a, float b) {
    return v < a ? a : (v > b ? b : v);
}

static float lerpf(float a, float b, float t) {
    return a + (b - a) * t;
}

float mg_water_level(void) {
    return -0.28f;
}

static float sample_grid(const float *arr, float x, float z) {
    const int N = MG_TERR_RES;
    float u = (x + MG_WORLD_RADIUS) / (MG_WORLD_RADIUS * 2.0f) * (float)(N - 1);
    float v = (z + MG_WORLD_RADIUS) / (MG_WORLD_RADIUS * 2.0f) * (float)(N - 1);
    u = clampf(u, 0.0f, (float)(N - 1) - 0.001f);
    v = clampf(v, 0.0f, (float)(N - 1) - 0.001f);
    int i = (int)u, j = (int)v;
    float fu = u - (float)i, fv = v - (float)j;
    float a = arr[j * N + i];
    float b = arr[j * N + i + 1];
    float c = arr[(j + 1) * N + i];
    float d = arr[(j + 1) * N + i + 1];
    return lerpf(lerpf(a, b, fu), lerpf(c, d, fu), fv);
}

float mg_terrain_height(const MgGame *g, float x, float z) {
    return sample_grid(g->terr_h, x, z);
}

float mg_path_factor(const MgGame *g, float x, float z) {
    return sample_grid(g->terr_path, x, z);
}

float mg_water_depth(const MgGame *g, float x, float z) {
    return fmaxf(mg_water_level() - sample_grid(g->terr_h, x, z), 0.0f);
}

void mg_push_sfx(MgGame *g, MgSfx sfx, float pitch) {
    int next = (g->sfx_head + 1) % MG_MAX_SFX;
    if (next == g->sfx_tail) return;
    g->sfx_q[g->sfx_head].kind = (uint8_t)sfx;
    g->sfx_q[g->sfx_head].pitch = pitch;
    g->sfx_head = next;
}

void mg_toast(MgGame *g, const char *msg) {
    if (!msg) return;
    snprintf(g->toast, sizeof(g->toast), "%s", msg);
    g->toast_timer = 2.6f;
}

void mg_spawn_burst(MgGame *g, float x, float y, float z, int count, uint8_t kind, const float col[3]) {
    int spawned = 0;
    for (int i = 0; i < MG_MAX_PARTICLES && spawned < count; ++i) {
        MgParticle *p = &g->particles[i];
        if (p->alive) continue;
        p->alive = 1;
        p->kind = kind;
        float a = frand01() * 2.0f * MG_PI;
        float spd = (kind == 1) ? (0.18f + frand01() * 0.25f) : (0.9f + frand01() * 2.2f);
        p->x = x + (frand01() - 0.5f) * 0.45f;
        p->y = y + frand01() * 0.35f;
        p->z = z + (frand01() - 0.5f) * 0.45f;
        p->vx = cosf(a) * spd;
        p->vz = sinf(a) * spd;
        p->vy = (kind == 1) ? (0.85f + frand01() * 0.55f) : (1.2f + frand01() * 2.4f);
        p->max_life = (kind == 1) ? (2.8f + frand01() * 1.6f) : (0.55f + frand01() * 0.65f);
        p->life = p->max_life;
        p->size = (kind == 1) ? (0.22f + frand01() * 0.16f) : (0.10f + frand01() * 0.12f);
        p->color[0] = col[0]; p->color[1] = col[1]; p->color[2] = col[2];
        spawned++;
    }
}

/* ----------------------------------------------------------------------- */
/* Terrain sculpting & path painting                                       */
/* ----------------------------------------------------------------------- */

static void init_terrain(MgGame *g) {
    const int N = MG_TERR_RES;
    const float size = MG_WORLD_RADIUS * 2.0f;
    const float step = size / (float)(N - 1);

    for (int j = 0; j < N; ++j) {
        for (int i = 0; i < N; ++i) {
            float x = -MG_WORLD_RADIUS + (float)i * step;
            float z = -MG_WORLD_RADIUS + (float)j * step;
            float r = sqrtf(x * x + z * z);

            /* Gentle storybook rolling meadow + cozy central castle knoll */
            float h = 0.25f * sinf(x * 0.14f) * cosf(z * 0.16f)
                    + 0.18f * cosf((x + z) * 0.11f);
            float knoll = expf(-((x + 3.2f) * (x + 3.2f) + (z + 2.8f) * (z + 2.8f)) / 92.0f) * 1.35f;
            float hill2 = expf(-((x - 8.5f) * (x - 8.5f) + (z + 7.2f) * (z + 7.2f)) / 78.0f) * 1.10f;
            h += knoll + hill2;

            /* Winding shallow brook cutting peacefully across the front-right glade */
            float brook_z = 5.4f + sinf(x * 0.19f + 0.6f) * 2.8f + cosf(x * 0.08f) * 1.2f;
            float bd = fabsf(z - brook_z);
            if (bd < 3.4f) {
                float t = clampf(1.0f - bd / 3.4f, 0.0f, 1.0f);
                h -= t * t * 1.35f;
            }
            /* Gentle pond basin by the stone well */
            float pd = sqrtf((x - 7.8f) * (x - 7.8f) + (z - 5.8f) * (z - 5.8f));
            if (pd < 4.5f) {
                float t = clampf(1.0f - pd / 4.5f, 0.0f, 1.0f);
                h -= t * t * 0.95f;
            }

            /* Soft island cliff bevel near outer edge */
            if (r > MG_WORLD_RADIUS - 3.6f) {
                float t = clampf((r - (MG_WORLD_RADIUS - 3.6f)) / 3.6f, 0.0f, 1.0f);
                h -= t * t * 1.8f;
            }

            g->terr_h[j * N + i] = h;
            g->terr_path[j * N + i] = 0.0f;
            g->terr_water[j * N + i] = (h < mg_water_level()) ? 1.0f : 0.0f;
        }
    }
}

static void stamp_path_disc(MgGame *g, float cx, float cz, float radius) {
    const int N = MG_TERR_RES;
    const float size = MG_WORLD_RADIUS * 2.0f;
    const float step = size / (float)(N - 1);
    int r_cells = (int)ceilf(radius / step) + 1;
    int ci = (int)((cx + MG_WORLD_RADIUS) / step);
    int cj = (int)((cz + MG_WORLD_RADIUS) / step);
    for (int dj = -r_cells; dj <= r_cells; ++dj) {
        for (int di = -r_cells; di <= r_cells; ++di) {
            int i = ci + di, j = cj + dj;
            if (i < 0 || i >= N || j < 0 || j >= N) continue;
            float x = -MG_WORLD_RADIUS + (float)i * step;
            float z = -MG_WORLD_RADIUS + (float)j * step;
            float d = sqrtf((x - cx) * (x - cx) + (z - cz) * (z - cz));
            if (d < radius) {
                float t = 1.0f - d / radius;
                t = t * t * (3.0f - 2.0f * t);
                float *pv = &g->terr_path[j * N + i];
                if (t > *pv) *pv = clampf(t, 0.0f, 1.0f);
            }
        }
    }
    g->arch_dirty = true;
}

static void stamp_terrain_brush(MgGame *g, float cx, float cz, float radius, float amount) {
    const int N = MG_TERR_RES;
    const float size = MG_WORLD_RADIUS * 2.0f;
    const float step = size / (float)(N - 1);
    int r_cells = (int)ceilf(radius / step) + 1;
    int ci = (int)((cx + MG_WORLD_RADIUS) / step);
    int cj = (int)((cz + MG_WORLD_RADIUS) / step);
    for (int dj = -r_cells; dj <= r_cells; ++dj) {
        for (int di = -r_cells; di <= r_cells; ++di) {
            int i = ci + di, j = cj + dj;
            if (i < 1 || i >= N - 1 || j < 1 || j >= N - 1) continue;
            float x = -MG_WORLD_RADIUS + (float)i * step;
            float z = -MG_WORLD_RADIUS + (float)j * step;
            float d = sqrtf((x - cx) * (x - cx) + (z - cz) * (z - cz));
            if (d < radius) {
                float t = 1.0f - d / radius;
                t = t * t;
                g->terr_h[j * N + i] = clampf(g->terr_h[j * N + i] + amount * t, -1.6f, 4.8f);
            }
        }
    }
    g->arch_dirty = true;
}

/* ----------------------------------------------------------------------- */
/* Construction helpers                                                    */
/* ----------------------------------------------------------------------- */

static void push_undo(MgGame *g, MgUndoKind kind, int idx) {
    if (g->undo_count >= MG_MAX_UNDO) {
        memmove(&g->undo_stack[0], &g->undo_stack[1], (MG_MAX_UNDO - 1) * sizeof(MgUndoEntry));
        g->undo_count = MG_MAX_UNDO - 1;
    }
    g->undo_stack[g->undo_count].kind = (uint8_t)kind;
    g->undo_stack[g->undo_count].index = (int16_t)idx;
    g->undo_count++;
}

static float next_pentatonic_pitch(MgGame *g) {
    static const float scale[6] = {1.0f, 1.122f, 1.260f, 1.498f, 1.682f, 2.0f};
    int idx = ((int)g->sfx_note_idx) % 6;
    g->sfx_note_idx = fmodf(g->sfx_note_idx + 1.0f, 6.0f);
    return scale[idx];
}

static int add_wall_pts(MgGame *g, const float pts[][2], int count, float h, uint8_t pal, bool instant) {
    if (g->wall_count >= MG_MAX_WALLS || count < 2) return -1;
    int idx = g->wall_count++;
    MgWall *w = &g->walls[idx];
    memset(w, 0, sizeof(*w));
    if (count > MG_MAX_WALL_PTS) count = MG_MAX_WALL_PTS;
    for (int i = 0; i < count; ++i) {
        w->pts[i][0] = pts[i][0];
        w->pts[i][1] = pts[i][1];
    }
    w->pt_count = count;
    w->height = h;
    w->thickness = 0.72f;
    w->palette = pal;
    w->crenellated = 1;
    w->alive = 1;
    w->pop = instant ? 1.0f : 0.12f;
    w->pop_vel = instant ? 0.0f : 5.8f;
    w->seed = (uint32_t)(idx * 2654435761u + 12345u);
    g->arch_dirty = true;
    return idx;
}

static int add_cottage(MgGame *g, float x, float z, float w, float d, float h, float yaw,
                       uint8_t pal, uint8_t rpal, bool instant) {
    if (g->cottage_count >= MG_MAX_COTTAGES) return -1;
    int idx = g->cottage_count++;
    MgCottage *ct = &g->cottages[idx];
    memset(ct, 0, sizeof(*ct));
    ct->x = x; ct->z = z;
    ct->w = w; ct->d = d; ct->h = h;
    ct->yaw = yaw;
    ct->palette = pal;
    ct->roof_palette = rpal;
    ct->has_chimney = 1;
    ct->alive = 1;
    ct->pop = instant ? 1.0f : 0.10f;
    ct->pop_vel = instant ? 0.0f : 6.2f;
    ct->seed = (uint32_t)(idx * 911u + 42u);
    g->arch_dirty = true;
    return idx;
}

static int add_tower(MgGame *g, float x, float z, float r, float h,
                     uint8_t pal, uint8_t rpal, bool spire, bool instant) {
    if (g->tower_count >= MG_MAX_TOWERS) return -1;
    int idx = g->tower_count++;
    MgTower *t = &g->towers[idx];
    memset(t, 0, sizeof(*t));
    t->x = x; t->z = z;
    t->radius = r;
    t->h = h;
    t->palette = pal;
    t->roof_palette = rpal;
    t->has_spire = spire ? 1 : 0;
    t->alive = 1;
    t->pop = instant ? 1.0f : 0.10f;
    t->pop_vel = instant ? 0.0f : 6.5f;
    t->seed = (uint32_t)(idx * 577u + 77u);
    g->arch_dirty = true;
    return idx;
}

static int add_prop(MgGame *g, float x, float z, MgPropKind kind, float scale, float yaw, bool instant) {
    if (g->prop_count >= MG_MAX_PROPS) return -1;
    int idx = g->prop_count++;
    MgProp *p = &g->props[idx];
    memset(p, 0, sizeof(*p));
    p->x = x; p->z = z;
    p->kind = (uint8_t)kind;
    p->scale = scale;
    p->yaw = yaw;
    p->alive = 1;
    p->pop = instant ? 1.0f : 0.08f;
    p->pop_vel = instant ? 0.0f : 7.0f;
    p->seed = (uint32_t)(idx * 131u + 9u);
    return idx;
}

/* ----------------------------------------------------------------------- */
/* Starter Diorama Preset — Immediately Magical on Frame 1!                */
/* ----------------------------------------------------------------------- */

void mg_game_load_preset(MgGame *g) {
    mg_game_clear(g);
    init_terrain(g);

    /* Charming winding cobblestone path crossing under the front archway & brook */
    const float path_pts[][2] = {
        {-1.8f, 12.6f}, {-1.2f, 9.4f}, {-0.6f, 6.0f}, {-0.3f, 2.9f},
        {-0.8f, -0.2f}, {-2.0f, -2.0f}, {-3.3f, -2.4f}
    };
    for (int i = 0; i < 6; ++i) {
        for (int k = 0; k <= 10; ++k) {
            float u = (float)k / 10.0f;
            float px = lerpf(path_pts[i][0], path_pts[i + 1][0], u);
            float pz = lerpf(path_pts[i][1], path_pts[i + 1][1], u);
            stamp_path_disc(g, px, pz, 1.38f);
        }
    }
    /* Side garden path curving gently to the wishing well */
    for (int k = 0; k <= 14; ++k) {
        float u = (float)k / 14.0f;
        stamp_path_disc(g, lerpf(-0.5f, 4.6f, u), lerpf(1.2f, -0.3f, u) - 0.55f * sinf(u * MG_PI), 1.08f);
    }

    /* Cozy central storybook keep cottage + intersecting wing */
    add_cottage(g, -3.6f, -3.4f, 4.8f, 3.6f, 2.7f, 0.24f, 4, 0, true);
    add_cottage(g, -0.8f, -4.6f, 3.5f, 3.0f, 3.3f, -0.35f, 1, 1, true);
    add_cottage(g,  6.2f, -4.2f, 3.9f, 2.9f, 2.5f, -0.28f, 2, 0, true);

    /* Tall conical-spired fairytale turrets flanking the cottage & gate */
    add_tower(g, -6.2f, -2.8f, 1.55f, 5.2f, 0, 1, true,  true);
    add_tower(g,  2.6f, -3.0f, 1.35f, 4.3f, 3, 3, true,  true);
    add_tower(g, -5.6f,  2.4f, 1.25f, 3.4f, 0, 0, false, true);

    /* Sweeping smooth curved castle curtain wall — automatically carves vaulted stone ARCH over path! */
    const float front_wall[][2] = {
        {-5.6f, 2.4f}, {-3.4f, 3.1f}, {-0.3f, 3.0f}, {2.6f, 2.4f}, {4.5f, 1.4f}, {5.8f, -0.2f}
    };
    add_wall_pts(g, front_wall, 6, 2.75f, 0, true);

    /* Graceful low arched stone bridge wall framing the winding brook */
    const float bridge_wall[][2] = {
        {-3.4f, 5.8f}, {-0.6f, 6.2f}, {2.2f, 5.5f}
    };
    add_wall_pts(g, bridge_wall, 3, 2.45f, 3, true);

    /* Rear courtyard wall linking keep & cottage */
    const float back_wall[][2] = {
        {2.6f, -3.0f}, {4.2f, -3.6f}, {6.2f, -4.2f}
    };
    add_wall_pts(g, back_wall, 3, 2.25f, 0, true);

    /* Cozy wishing well, timber bench, warm garden lanterns, mossy boulders */
    add_prop(g,  4.8f, -0.3f, PROP_WELL,    1.05f, 0.35f, true);
    add_prop(g,  1.8f,  0.6f, PROP_BENCH,   1.00f, -0.45f, true);
    add_prop(g, -2.0f,  1.6f, PROP_LANTERN, 1.00f,  0.3f, true);
    add_prop(g,  1.2f,  3.8f, PROP_LANTERN, 1.00f, -2.4f, true);
    add_prop(g,  3.4f, -1.5f, PROP_LANTERN, 0.95f,  1.2f, true);
    add_prop(g, -1.5f,  8.6f, PROP_LANTERN, 0.95f,  0.0f, true);
    add_prop(g,  9.2f,  2.8f, PROP_ROCKS,   1.20f,  0.7f, true);
    add_prop(g, -8.2f,  5.0f, PROP_ROCKS,   1.05f,  2.1f, true);
    add_prop(g,  5.8f,  4.4f, PROP_ROCKS,   0.95f, -1.1f, true);

    /* Lush storybook ring of oak & cypress trees */
    static const float oaks[][3] = {
        {-10.2f, -5.8f, 1.18f}, {-9.2f, 0.6f, 1.05f}, {-8.8f, 7.6f, 1.12f},
        { 10.6f, -6.2f, 1.22f}, {11.2f, 0.2f, 1.08f}, { 9.8f, 8.8f, 1.00f},
        { -2.4f, -10.4f, 1.25f},{ 3.8f, -9.8f, 1.10f},{ 1.8f, 11.4f, 0.98f},
        { -5.6f,  9.8f, 0.95f}, { 7.8f, -9.2f, 1.15f},{-13.2f,-1.8f, 1.28f}
    };
    for (int i = 0; i < (int)(sizeof(oaks) / sizeof(oaks[0])); ++i) {
        add_prop(g, oaks[i][0], oaks[i][1], PROP_OAK, oaks[i][2], frand01() * 6.28f, true);
    }

    static const float cypress[][3] = {
        {-7.6f, -5.4f, 1.18f}, {-6.9f, -6.6f, 0.96f}, { 4.2f, -6.4f, 1.15f},
        { 8.8f, -2.6f, 1.08f}, { 9.6f, -3.9f, 0.94f}, {-7.2f,  3.8f, 1.02f},
        { 5.4f,  7.6f, 1.05f}, {-3.8f,  7.4f, 0.92f}, {-4.2f, -7.8f, 1.18f}
    };
    for (int i = 0; i < (int)(sizeof(cypress) / sizeof(cypress[0])); ++i) {
        add_prop(g, cypress[i][0], cypress[i][1], PROP_CYPRESS, cypress[i][2], frand01() * 6.28f, true);
    }

    /* Flowering bushes & wildflower meadow scatter */
    for (int i = 0; i < 36; ++i) {
        float a = frand01() * 6.283f;
        float r = 4.2f + frand01() * 14.5f;
        float x = cosf(a) * r, z = sinf(a) * r;
        if (mg_water_depth(g, x, z) > 0.02f || mg_path_factor(g, x, z) > 0.30f) continue;
        if (hypotf(x - 4.8f, z + 0.3f) < 2.2f) continue; /* keep wishing well clear! */
        add_prop(g, x, z, PROP_BUSH, 0.72f + frand01() * 0.55f, frand01() * 6.28f, true);
    }
    for (int i = 0; i < 72; ++i) {
        float a = frand01() * 6.283f;
        float r = 2.0f + frand01() * 16.5f;
        float x = cosf(a) * r, z = sinf(a) * r;
        if (mg_water_depth(g, x, z) > 0.01f || mg_path_factor(g, x, z) > 0.42f) continue;
        add_prop(g, x, z, PROP_FLOWERS, 0.80f + frand01() * 0.65f, frand01() * 6.28f, true);
    }

    g->arch_dirty = true;
    mg_rebuild_world_mesh(g);
}

void mg_game_clear(MgGame *g) {
    g->wall_count = 0;
    g->cottage_count = 0;
    g->tower_count = 0;
    g->window_count = 0;
    g->path_count = 0;
    g->prop_count = 0;
    g->undo_count = 0;
    g->dragging = false;
    g->drag_pt_count = 0;
    memset(g->particles, 0, sizeof(g->particles));
    init_terrain(g);
    g->arch_dirty = true;
}

void mg_game_init(MgGame *g) {
    memset(g, 0, sizeof(*g));
    g->proc_verts = (MgVertex *)calloc(MG_MAX_PROC_VERTS, sizeof(MgVertex));
    g->proc_idxs  = (uint32_t *)calloc(MG_MAX_PROC_IDXS, sizeof(uint32_t));

    g->tool = TOOL_WALL;
    g->palette = 0;
    g->roof_palette = 0;
    g->mood = 1; /* Golden Hour opens warm, luminous & breathtaking! */
    g->drag_height = 2.5f;
    g->hover_erase_kind = -1;
    g->hover_erase_idx = -1;

    /* Smooth framed 3/4 storybook diorama camera */
    g->cam_tx = g->cam_tx_t = -0.2f;
    g->cam_ty = 2.4f;
    g->cam_tz = g->cam_tz_t = 0.0f;
    g->cam_yaw = g->cam_yaw_t = 0.54f;
    g->cam_pitch = g->cam_pitch_t = 0.37f;
    g->cam_dist = g->cam_dist_t = 32.5f;

    /* Circling birds / butterflies */
    static const float bcols[4][3] = {
        {0.98f, 0.94f, 0.88f}, {0.98f, 0.80f, 0.42f},
        {0.82f, 0.62f, 0.95f}, {0.96f, 0.64f, 0.58f}
    };
    for (int i = 0; i < MG_MAX_BIRDS; ++i) {
        MgBird *b = &g->birds[i];
        b->cx = (frand01() - 0.5f) * 10.0f;
        b->cz = (frand01() - 0.5f) * 8.0f;
        b->cy = (i < 6) ? (7.5f + frand01() * 3.8f) : (1.8f + frand01() * 1.8f);
        b->radius = (i < 6) ? (4.5f + frand01() * 4.5f) : (1.4f + frand01() * 1.8f);
        b->speed = (i < 6) ? (0.42f + frand01() * 0.25f) : (0.95f + frand01() * 0.55f);
        b->phase = frand01() * 6.283f;
        b->flap_speed = (i < 6) ? (6.5f + frand01() * 2.0f) : (14.0f + frand01() * 4.0f);
        memcpy(b->color, bcols[i & 3], sizeof(b->color));
    }

    /* Drifting sunlit pollen / golden firefly motes */
    for (int i = 0; i < MG_MAX_MOTES; ++i) {
        MgMote *mt = &g->motes[i];
        mt->x = (frand01() - 0.5f) * 28.0f;
        mt->z = (frand01() - 0.5f) * 26.0f;
        mt->y = 0.8f + frand01() * 5.2f;
        mt->phase = frand01() * 6.283f;
        mt->speed = 0.35f + frand01() * 0.45f;
    }

    mg_game_load_preset(g);
    mg_toast(g, "Welcome to Mossglade! Drag to build walls, cottages & paths");
}

void mg_game_shutdown(MgGame *g) {
    free(g->proc_verts); g->proc_verts = NULL;
    free(g->proc_idxs);  g->proc_idxs  = NULL;
}

/* ----------------------------------------------------------------------- */
/* Undo, Erase & Interactive Tools                                         */
/* ----------------------------------------------------------------------- */

void mg_game_undo(MgGame *g) {
    while (g->undo_count > 0) {
        MgUndoEntry e = g->undo_stack[--g->undo_count];
        bool ok = false;
        if (e.kind == UNDO_WALL && e.index < g->wall_count && g->walls[e.index].alive) {
            g->walls[e.index].alive = 0; ok = true; g->arch_dirty = true;
        } else if (e.kind == UNDO_COTTAGE && e.index < g->cottage_count && g->cottages[e.index].alive) {
            g->cottages[e.index].alive = 0; ok = true; g->arch_dirty = true;
        } else if (e.kind == UNDO_TOWER && e.index < g->tower_count && g->towers[e.index].alive) {
            g->towers[e.index].alive = 0; ok = true; g->arch_dirty = true;
        } else if (e.kind == UNDO_WINDOW && e.index < g->window_count && g->windows[e.index].alive) {
            g->windows[e.index].alive = 0; ok = true;
        } else if (e.kind == UNDO_PROP && e.index < g->prop_count && g->props[e.index].alive) {
            g->props[e.index].alive = 0; ok = true;
        }
        if (ok) {
            mg_push_sfx(g, SFX_POP, 0.85f);
            mg_toast(g, "Undid last piece");
            return;
        }
    }
}

void mg_game_pick_erase(MgGame *g, float x, float z) {
    float best_d = 2.4f;
    g->hover_erase_kind = -1;
    g->hover_erase_idx = -1;

    for (int i = 0; i < g->tower_count; ++i) {
        if (!g->towers[i].alive) continue;
        float d = hypotf(x - g->towers[i].x, z - g->towers[i].z) - g->towers[i].radius * 0.6f;
        if (d < best_d) { best_d = d; g->hover_erase_kind = UNDO_TOWER; g->hover_erase_idx = i; }
    }
    for (int i = 0; i < g->cottage_count; ++i) {
        if (!g->cottages[i].alive) continue;
        float d = hypotf(x - g->cottages[i].x, z - g->cottages[i].z) - 1.2f;
        if (d < best_d) { best_d = d; g->hover_erase_kind = UNDO_COTTAGE; g->hover_erase_idx = i; }
    }
    for (int i = 0; i < g->wall_count; ++i) {
        if (!g->walls[i].alive) continue;
        for (int s = 0; s < g->walls[i].pt_count; ++s) {
            float d = hypotf(x - g->walls[i].pts[s][0], z - g->walls[i].pts[s][1]);
            if (d < best_d) { best_d = d; g->hover_erase_kind = UNDO_WALL; g->hover_erase_idx = i; }
        }
    }
    for (int i = 0; i < g->window_count; ++i) {
        if (!g->windows[i].alive) continue;
        float d = hypotf(x - g->windows[i].x, z - g->windows[i].z);
        if (d < best_d * 0.72f) { best_d = d; g->hover_erase_kind = UNDO_WINDOW; g->hover_erase_idx = i; }
    }
    for (int i = 0; i < g->prop_count; ++i) {
        if (!g->props[i].alive) continue;
        float d = hypotf(x - g->props[i].x, z - g->props[i].z);
        if (d < best_d * 0.85f) { best_d = d; g->hover_erase_kind = UNDO_PROP; g->hover_erase_idx = i; }
    }
}

void mg_game_erase_hovered(MgGame *g) {
    int k = g->hover_erase_kind, i = g->hover_erase_idx;
    if (k < 0 || i < 0) return;
    float px = g->hover_x, pz = g->hover_z;
    const float dust[3] = {0.88f, 0.84f, 0.72f};
    if (k == UNDO_WALL && g->walls[i].alive) {
        g->walls[i].alive = 0; g->arch_dirty = true;
    } else if (k == UNDO_COTTAGE && g->cottages[i].alive) {
        px = g->cottages[i].x; pz = g->cottages[i].z;
        g->cottages[i].alive = 0; g->arch_dirty = true;
    } else if (k == UNDO_TOWER && g->towers[i].alive) {
        px = g->towers[i].x; pz = g->towers[i].z;
        g->towers[i].alive = 0; g->arch_dirty = true;
    } else if (k == UNDO_WINDOW && g->windows[i].alive) {
        px = g->windows[i].x; pz = g->windows[i].z;
        g->windows[i].alive = 0;
    } else if (k == UNDO_PROP && g->props[i].alive) {
        px = g->props[i].x; pz = g->props[i].z;
        g->props[i].alive = 0;
    } else {
        return;
    }
    mg_spawn_burst(g, px, mg_terrain_height(g, px, pz) + 0.8f, pz, 14, 2, dust);
    mg_push_sfx(g, SFX_POP, 0.9f + frand01() * 0.25f);
    g->hover_erase_kind = -1; g->hover_erase_idx = -1;
}

void mg_game_place_window(MgGame *g) {
    if (!g->hover_wall_valid || g->window_count >= MG_MAX_WINDOWS) return;
    int idx = g->window_count++;
    MgWindow *win = &g->windows[idx];
    memset(win, 0, sizeof(*win));
    win->x = g->hover_wall_x;
    win->y = g->hover_wall_y;
    win->z = g->hover_wall_z;
    win->yaw = g->hover_wall_yaw;
    win->scale = (g->window_style == 2) ? 0.85f : 0.96f;
    win->style = g->window_style % 3u;
    win->alive = 1;
    win->pop = 0.08f;
    win->pop_vel = 7.4f;
    push_undo(g, UNDO_WINDOW, idx);
    const float spark[3] = {1.0f, 0.92f, 0.56f};
    const float petal[3] = {0.98f, 0.62f, 0.72f};
    mg_spawn_burst(g, win->x, win->y + 0.3f, win->z, 10, 0, spark);
    mg_spawn_burst(g, win->x, win->y + 0.1f, win->z, 8, 3, petal);
    mg_push_sfx(g, SFX_CHIME, next_pentatonic_pitch(g));
}

void mg_game_adjust_drag_height(MgGame *g, float delta) {
    g->drag_height = clampf(g->drag_height + delta, 1.8f, 6.4f);
}

void mg_game_tool_click(MgGame *g, float x, float z, bool shift) {
    float y = mg_terrain_height(g, x, z);
    const float spark[3] = {1.0f, 0.90f, 0.56f};
    const float petal[3] = {0.96f, 0.74f, 0.80f};
    if (g->tool == TOOL_GARDEN) {
        static const MgPropKind gmap[4] = {PROP_OAK, PROP_CYPRESS, PROP_BUSH, PROP_FLOWERS};
        MgPropKind pk = gmap[g->garden_brush & 3];
        float sc = 0.86f + frand01() * 0.34f;
        int idx = add_prop(g, x, z, pk, sc, frand01() * 6.283f, false);
        if (idx >= 0) {
            push_undo(g, UNDO_PROP, idx);
            mg_spawn_burst(g, x, y + 0.5f, z, 10, 3, petal);
            mg_push_sfx(g, SFX_LEAF, next_pentatonic_pitch(g));
        }
    } else if (g->tool == TOOL_PROPS) {
        static const MgPropKind pmap[4] = {PROP_LANTERN, PROP_WELL, PROP_BENCH, PROP_ROCKS};
        MgPropKind pk = pmap[g->prop_brush & 3];
        int idx = add_prop(g, x, z, pk, 1.0f, g->cam_yaw, false);
        if (idx >= 0) {
            push_undo(g, UNDO_PROP, idx);
            mg_spawn_burst(g, x, y + 0.6f, z, 12, 0, spark);
            mg_push_sfx(g, SFX_CHIME, next_pentatonic_pitch(g));
        }
    } else if (g->tool == TOOL_ERASE) {
        mg_game_pick_erase(g, x, z);
        mg_game_erase_hovered(g);
    } else if (g->tool == TOOL_TERRAIN) {
        stamp_terrain_brush(g, x, z, 2.6f, shift ? -0.35f : 0.35f);
    } else if (g->tool == TOOL_PATH) {
        stamp_path_disc(g, x, z, 1.35f);
        mg_push_sfx(g, SFX_STONE, 0.85f);
    }
}

static bool find_wall_snap(const MgGame *g, float x, float z, float *ox, float *oz) {
    float best = 1.45f;
    bool found = false;
    for (int i = 0; i < g->tower_count; ++i) {
        if (!g->towers[i].alive) continue;
        float d = hypotf(x - g->towers[i].x, z - g->towers[i].z);
        if (d < best + g->towers[i].radius * 0.65f) {
            best = d - g->towers[i].radius * 0.65f;
            *ox = g->towers[i].x; *oz = g->towers[i].z; found = true;
        }
    }
    for (int i = 0; i < g->wall_count; ++i) {
        if (!g->walls[i].alive || g->walls[i].pt_count < 2) continue;
        int e0 = 0, e1 = g->walls[i].pt_count - 1;
        float d0 = hypotf(x - g->walls[i].pts[e0][0], z - g->walls[i].pts[e0][1]);
        if (d0 < best) { best = d0; *ox = g->walls[i].pts[e0][0]; *oz = g->walls[i].pts[e0][1]; found = true; }
        float d1 = hypotf(x - g->walls[i].pts[e1][0], z - g->walls[i].pts[e1][1]);
        if (d1 < best) { best = d1; *ox = g->walls[i].pts[e1][0]; *oz = g->walls[i].pts[e1][1]; found = true; }
    }
    return found;
}

static void trigger_arch_pop_near(MgGame *g, float x, float z) {
    const float spark[3] = {1.0f, 0.90f, 0.50f};
    for (int i = 0; i < g->wall_count; ++i) {
        MgWall *w = &g->walls[i];
        if (!w->alive) continue;
        for (int s = 0; s < w->pt_count - 1; ++s) {
            float ax = w->pts[s][0], az = w->pts[s][1];
            float bx = w->pts[s + 1][0], bz = w->pts[s + 1][1];
            float vx = bx - ax, vz = bz - az;
            float l2 = vx * vx + vz * vz;
            if (l2 < 1e-4f) continue;
            float t = clampf(((x - ax) * vx + (z - az) * vz) / l2, 0.0f, 1.0f);
            float cx = ax + vx * t, cz = az + vz * t;
            if (hypotf(x - cx, z - cz) < 0.95f && w->pop_vel < 0.5f && fabsf(w->pop - 1.0f) < 0.04f) {
                w->pop_vel = 3.2f;
                mg_spawn_burst(g, cx, mg_terrain_height(g, cx, cz) + 1.4f, cz, 12, 0, spark);
                mg_push_sfx(g, SFX_ARCH, next_pentatonic_pitch(g));
                mg_toast(g, "A cozy stone arch opened!");
            }
        }
    }
}

void mg_game_tool_drag_begin(MgGame *g, float x, float z) {
    g->dragging = true;
    float sx = x, sz = z;
    if (g->tool == TOOL_WALL && find_wall_snap(g, x, z, &sx, &sz)) {
        g->snap_valid = true; g->snap_x = sx; g->snap_z = sz;
    } else {
        g->snap_valid = false;
    }
    g->drag_start_x = sx;
    g->drag_start_z = sz;
    g->drag_pt_count = 1;
    g->drag_pts[0][0] = sx;
    g->drag_pts[0][1] = sz;
    g->paint_accum = 0.0f;
    if (g->tool == TOOL_WALL)    g->drag_height = 2.65f;
    if (g->tool == TOOL_COTTAGE) g->drag_height = 2.55f;
    if (g->tool == TOOL_TOWER)   g->drag_height = 4.4f;
}

void mg_game_tool_drag_move(MgGame *g, float x, float z, bool shift, float dt) {
    if (!g->dragging) return;
    if (g->tool == TOOL_WALL) {
        float sx = x, sz = z;
        g->snap_valid = find_wall_snap(g, x, z, &sx, &sz);
        if (g->snap_valid) { g->snap_x = sx; g->snap_z = sz; }
        float lx = g->drag_pts[g->drag_pt_count - 1][0];
        float lz = g->drag_pts[g->drag_pt_count - 1][1];
        /* Tight smooth sampling (1.15m) so sweeping curves feel velvety like Tiny Glade! */
        if (hypotf(x - lx, z - lz) > 1.15f && g->drag_pt_count < MG_MAX_WALL_PTS - 1) {
            g->drag_pts[g->drag_pt_count][0] = x;
            g->drag_pts[g->drag_pt_count][1] = z;
            g->drag_pt_count++;
            mg_push_sfx(g, SFX_STONE, next_pentatonic_pitch(g));
        }
    } else if (g->tool == TOOL_PATH) {
        stamp_path_disc(g, x, z, 1.32f);
        trigger_arch_pop_near(g, x, z);
        g->paint_accum += dt;
        if (g->paint_accum > 0.13f) {
            g->paint_accum = 0.0f;
            const float dust[3] = {0.82f, 0.76f, 0.60f};
            mg_spawn_burst(g, x, mg_terrain_height(g, x, z) + 0.15f, z, 3, 2, dust);
            mg_push_sfx(g, SFX_STONE, 0.80f + frand01() * 0.35f);
        }
    } else if (g->tool == TOOL_TERRAIN) {
        stamp_terrain_brush(g, x, z, 2.5f, (shift ? -1.4f : 1.4f) * dt);
    } else if (g->tool == TOOL_GARDEN) {
        g->paint_accum += dt;
        if (g->paint_accum > 0.22f) {
            g->paint_accum = 0.0f;
            mg_game_tool_click(g, x + (frand01() - 0.5f) * 1.1f, z + (frand01() - 0.5f) * 1.1f, shift);
        }
    } else if (g->tool == TOOL_ERASE) {
        mg_game_pick_erase(g, x, z);
        mg_game_erase_hovered(g);
    }
}

void mg_game_tool_drag_end(MgGame *g) {
    if (!g->dragging) return;
    g->dragging = false;
    const float spark[3] = {1.0f, 0.91f, 0.62f};
    const float dust[3]  = {0.92f, 0.88f, 0.78f};

    if (g->tool == TOOL_WALL) {
        float ex = g->snap_valid ? g->snap_x : g->hover_x;
        float ez = g->snap_valid ? g->snap_z : g->hover_z;
        bool closed = false;
        if (g->drag_pt_count >= 4 && hypotf(ex - g->drag_pts[0][0], ez - g->drag_pts[0][1]) < 1.8f) {
            ex = g->drag_pts[0][0]; ez = g->drag_pts[0][1]; closed = true;
        }
        if (g->drag_pt_count < MG_MAX_WALL_PTS &&
            hypotf(ex - g->drag_pts[g->drag_pt_count - 1][0],
                   ez - g->drag_pts[g->drag_pt_count - 1][1]) > 0.35f) {
            g->drag_pts[g->drag_pt_count][0] = ex;
            g->drag_pts[g->drag_pt_count][1] = ez;
            g->drag_pt_count++;
        }
        if (g->drag_pt_count >= 2) {
            int idx = add_wall_pts(g, g->drag_pts, g->drag_pt_count, g->drag_height, g->palette, false);
            if (idx >= 0) {
                if (closed) g->walls[idx].closed = 1;
                push_undo(g, UNDO_WALL, idx);
                for (int k = 0; k < g->drag_pt_count; ++k) {
                    float px = g->drag_pts[k][0], pz = g->drag_pts[k][1];
                    mg_spawn_burst(g, px, mg_terrain_height(g, px, pz) + 0.6f, pz, 5, 0, spark);
                }
                mg_push_sfx(g, SFX_ARCH, next_pentatonic_pitch(g));
            }
        }
        g->snap_valid = false;
    } else if (g->tool == TOOL_COTTAGE) {
        float dx = g->hover_x - g->drag_start_x;
        float dz = g->hover_z - g->drag_start_z;
        float len = hypotf(dx, dz);
        float w = clampf(len * 2.0f, 3.3f, 7.6f);
        float d = clampf(w * 0.72f, 2.5f, 5.2f);
        float yaw = (len > 0.3f) ? atan2f(dx, dz) : (frand01() - 0.5f) * 0.5f;
        int idx = add_cottage(g, g->drag_start_x, g->drag_start_z, w, d, g->drag_height,
                              yaw, g->palette, g->roof_palette, false);
        if (idx >= 0) {
            push_undo(g, UNDO_COTTAGE, idx);
            float y = mg_terrain_height(g, g->drag_start_x, g->drag_start_z);
            mg_spawn_burst(g, g->drag_start_x, y + 1.4f, g->drag_start_z, 18, 0, spark);
            mg_spawn_burst(g, g->drag_start_x, y + 0.4f, g->drag_start_z, 12, 2, dust);
            mg_push_sfx(g, SFX_ROOF, next_pentatonic_pitch(g));
        }
    } else if (g->tool == TOOL_TOWER) {
        int idx = add_tower(g, g->drag_start_x, g->drag_start_z, 1.35f, g->drag_height,
                            g->palette, g->roof_palette, (frand01() > 0.22f), false);
        if (idx >= 0) {
            push_undo(g, UNDO_TOWER, idx);
            float y = mg_terrain_height(g, g->drag_start_x, g->drag_start_z);
            mg_spawn_burst(g, g->drag_start_x, y + 2.2f, g->drag_start_z, 20, 0, spark);
            mg_push_sfx(g, SFX_CHIME, next_pentatonic_pitch(g));
        }
    }
    g->drag_pt_count = 0;
}

/* ----------------------------------------------------------------------- */
/* Per-frame Cozy Spring Physics, Smoke Puffs & Ambient Life               */
/* ----------------------------------------------------------------------- */

static void step_spring(float *val, float *vel, float dt, bool *dirty) {
    if (fabsf(*val - 1.0f) < 0.002f && fabsf(*vel) < 0.01f) {
        if (*val != 1.0f) { *val = 1.0f; *vel = 0.0f; if (dirty) *dirty = true; }
        return;
    }
    float k = 155.0f, damp = 11.5f;
    float acc = (1.0f - *val) * k - (*vel) * damp;
    *vel += acc * dt;
    *val += (*vel) * dt;
    if (*val < 0.05f) *val = 0.05f;
    if (*val > 1.24f) *val = 1.24f;
    if (dirty) *dirty = true;
}

void mg_game_update(MgGame *g, float dt) {
    if (dt > 0.05f) dt = 0.05f;
    g->time += dt;
    if (g->toast_timer > 0.0f) g->toast_timer -= dt;

    /* Silky smooth camera damping */
    float sm = 1.0f - expf(-10.0f * dt);
    g->cam_yaw   += (g->cam_yaw_t   - g->cam_yaw)   * sm;
    g->cam_pitch += (g->cam_pitch_t - g->cam_pitch) * sm;
    g->cam_dist  += (g->cam_dist_t  - g->cam_dist)  * sm;
    g->cam_tx    += (g->cam_tx_t    - g->cam_tx)    * sm;
    g->cam_tz    += (g->cam_tz_t    - g->cam_tz)    * sm;

    /* Bouncy placement springs */
    for (int i = 0; i < g->wall_count; ++i)
        if (g->walls[i].alive) step_spring(&g->walls[i].pop, &g->walls[i].pop_vel, dt, &g->arch_dirty);
    for (int i = 0; i < g->cottage_count; ++i)
        if (g->cottages[i].alive) step_spring(&g->cottages[i].pop, &g->cottages[i].pop_vel, dt, &g->arch_dirty);
    for (int i = 0; i < g->tower_count; ++i)
        if (g->towers[i].alive) step_spring(&g->towers[i].pop, &g->towers[i].pop_vel, dt, &g->arch_dirty);
    for (int i = 0; i < g->window_count; ++i)
        if (g->windows[i].alive) step_spring(&g->windows[i].pop, &g->windows[i].pop_vel, dt, NULL);
    for (int i = 0; i < g->prop_count; ++i)
        if (g->props[i].alive) step_spring(&g->props[i].pop, &g->props[i].pop_vel, dt, NULL);

    /* Gently curl chimney smoke puffs skyward */
    static float smoke_acc = 0.0f;
    smoke_acc += dt;
    if (smoke_acc > 0.34f) {
        smoke_acc = 0.0f;
        const float scol[3] = {0.92f, 0.90f, 0.86f};
        for (int i = 0; i < g->cottage_count; ++i) {
            const MgCottage *ct = &g->cottages[i];
            if (!ct->alive || !ct->has_chimney || ct->chim_y < -2.0f) continue;
            if (frand01() > 0.65f) continue;
            mg_spawn_burst(g, ct->chim_x, ct->chim_y, ct->chim_z, 1, 1, scol);
        }
    }

    /* Update particles */
    for (int i = 0; i < MG_MAX_PARTICLES; ++i) {
        MgParticle *p = &g->particles[i];
        if (!p->alive) continue;
        p->life -= dt;
        if (p->life <= 0.0f) { p->alive = 0; continue; }
        if (p->kind == 1) {
            /* Billowing soft smoke drifting in breeze */
            p->vx += (0.28f - p->vx) * dt * 0.6f;
            p->vz += (0.12f - p->vz) * dt * 0.6f;
            p->size += dt * 0.16f;
        } else {
            p->vy -= (p->kind == 3 ? 1.2f : 5.2f) * dt;
        }
        p->x += p->vx * dt;
        p->y += p->vy * dt;
        p->z += p->vz * dt;
    }

    /* Rebuild dynamic procedural geometry only when something changed */
    if (g->arch_dirty) {
        mg_rebuild_world_mesh(g);
    }
}
