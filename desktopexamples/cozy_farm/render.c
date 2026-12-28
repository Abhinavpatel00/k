/*
 * render.c -- Storybook SDF renderer, embedded 5x7 font text, 12 vegan animals,
 *             6 friendly NPCs, village landmarks, HUD, dialogue, quests, menus.
 */
#include "game.h"
#include <stdio.h>
#include <string.h>

typedef struct SpriteBuf {
    SpriteGpu *data;
    uint32_t   count;
} SpriteBuf;

static const Color kInk    = {0.07f, 0.04f, 0.028f, 1.0f};
static const Color kNoOut  = {0.0f,  0.0f,  0.0f,   0.0f};
static const Color kShadow = {0.02f, 0.05f, 0.02f,  0.22f};

static void push_sp(SpriteBuf *sb, float x, float y, float hx, float hy,
                    Color col, Color out, float rot, float rnd, float out_px, uint32_t shape) {
    if (sb->count >= MAX_SPRITES || hx <= 0.1f || hy <= 0.1f) return;
    SpriteGpu *sp = &sb->data[sb->count++];
    sp->pos[0] = x; sp->pos[1] = y;
    sp->half_ext[0] = hx; sp->half_ext[1] = hy;
    sp->color[0] = col.r; sp->color[1] = col.g; sp->color[2] = col.b; sp->color[3] = col.a;
    sp->accent[0] = out.r; sp->accent[1] = out.g; sp->accent[2] = out.b; sp->accent[3] = out.a;
    sp->rot = rot; sp->round = rnd; sp->outline = out_px; sp->shape = shape;
}

static inline void draw_rect(SpriteBuf *sb, float x, float y, float hx, float hy, Color c, float rnd, float o) {
    push_sp(sb, x, y, hx, hy, c, o > 0.0f ? kInk : kNoOut, 0.0f, rnd, o, SHAPE_RECT);
}
static inline void draw_rect_ex(SpriteBuf *sb, float x, float y, float hx, float hy, Color c, Color oc, float rot, float rnd, float o) {
    push_sp(sb, x, y, hx, hy, c, oc, rot, rnd, o, SHAPE_RECT);
}
static inline void draw_circ(SpriteBuf *sb, float x, float y, float rx, float ry, Color c, float o) {
    push_sp(sb, x, y, rx, ry, c, o > 0.0f ? kInk : kNoOut, 0.0f, 0.0f, o, SHAPE_CIRCLE);
}
static inline void draw_circ_ex(SpriteBuf *sb, float x, float y, float rx, float ry, Color c, Color oc, float rot, float o) {
    push_sp(sb, x, y, rx, ry, c, oc, rot, 0.0f, o, SHAPE_CIRCLE);
}
static inline void draw_ring(SpriteBuf *sb, float x, float y, float rx, float ry, Color c, float thick) {
    push_sp(sb, x, y, rx, ry, c, kNoOut, 0.0f, thick, 0.0f, SHAPE_RING);
}
static inline void draw_heart(SpriteBuf *sb, float x, float y, float r, Color c, float o) {
    push_sp(sb, x, y, r, r, c, o > 0.0f ? kInk : kNoOut, 0.0f, 0.0f, o, SHAPE_HEART);
}
static inline void draw_star(SpriteBuf *sb, float x, float y, float r, float rot, Color c) {
    push_sp(sb, x, y, r, r, c, kNoOut, rot, 0.85f, 0.0f, SHAPE_STAR);
}
static inline void draw_tri(SpriteBuf *sb, float x, float y, float hx, float hy, Color c, float rot, float rnd, float o) {
    push_sp(sb, x, y, hx, hy, c, o > 0.0f ? kInk : kNoOut, rot, rnd, o, SHAPE_TRI);
}
static inline void draw_leaf(SpriteBuf *sb, float x, float y, float hx, float hy, Color c, float rot, float o) {
    push_sp(sb, x, y, hx, hy, c, o > 0.0f ? kInk : kNoOut, rot, 0.0f, o, SHAPE_LEAF);
}
static inline void draw_glow(SpriteBuf *sb, float x, float y, float rx, float ry, Color c, float soft) {
    push_sp(sb, x, y, rx, ry, c, kNoOut, 0.0f, soft, 0.0f, SHAPE_GLOW);
}

/* =========================================================================
 * Crisp Embedded 5x7 Font Text Rendering (zero textures, razor-sharp AA)
 * ========================================================================= */

static float text_width(const char *s, float scale) {
    if (!s || !*s) return 0.0f;
    size_t len = strlen(s);
    return (float)len * (scale * 6.0f) - scale;
}

static void draw_text_ex(SpriteBuf *sb, float x, float y, float scale, const char *s,
                         Color col, Color shadow, float shadow_px) {
    if (!s) return;
    float cw = scale * 5.0f;
    float ch = scale * 7.0f;
    float step = scale * 6.0f;
    float cx = x + cw * 0.5f;
    float cy = y + ch * 0.5f;
    for (const char *p = s; *p; ++p) {
        uint8_t c = (uint8_t)*p;
        if (c > 32u && c <= 126u) {
            push_sp(sb, cx, cy, cw * 0.5f, ch * 0.5f, col, shadow, 0.0f, 0.0f, shadow_px,
                    ((uint32_t)c << 4u) | SHAPE_GLYPH);
        }
        cx += step;
    }
}

static inline void draw_text(SpriteBuf *sb, float x, float y, float scale, const char *s, Color col) {
    draw_text_ex(sb, x, y, scale, s, col, kNoOut, 0.0f);
}

static inline void draw_text_c(SpriteBuf *sb, float cx, float cy, float scale, const char *s, Color col) {
    float tw = text_width(s, scale);
    draw_text_ex(sb, cx - tw * 0.5f, cy - scale * 3.5f, scale, s, col, kNoOut, 0.0f);
}

static inline void draw_text_cs(SpriteBuf *sb, float cx, float cy, float scale, const char *s, Color col, Color sh) {
    float tw = text_width(s, scale);
    draw_text_ex(sb, cx - tw * 0.5f, cy - scale * 3.5f, scale, s, col, sh, fmaxf(1.2f, scale * 0.5f));
}

static void draw_text_wrapped(SpriteBuf *sb, float x, float y, float max_w, float scale, const char *s, Color col) {
    int max_chars = (int)(max_w / (scale * 6.0f));
    if (max_chars < 8) max_chars = 8;
    float line_h = scale * 10.5f;
    float ly = y;
    const char *p = s;
    while (*p) {
        while (*p == ' ') p++;
        if (!*p) break;
        char line[128];
        int len = 0;
        int last_sp = -1;
        while (p[len] && len < max_chars && len < 120) {
            line[len] = p[len];
            if (p[len] == ' ') last_sp = len;
            len++;
        }
        if (p[len] && last_sp > 0) {
            len = last_sp;
        }
        line[len] = '\0';
        draw_text(sb, x, ly, scale, line, col);
        p += len;
        ly += line_h;
    }
}

/* =========================================================================
 * Landmarks & Props
 * ========================================================================= */

static void draw_cottage(SpriteBuf *sb, const View *v, float night_k, float time) {
    float tp = v->tile_px;
    float cx = to_sx(v, LM_COTTAGE_X);
    float cy = to_sy(v, LM_COTTAGE_Y);

    draw_circ(sb, cx, cy + tp * 1.1f, tp * 2.55f, tp * 0.72f, kShadow, 0.0f);
    draw_rect(sb, cx, cy + tp * 0.36f, tp * 2.05f, tp * 0.98f, rgb(252, 240, 214), 0.12f, 2.2f);
    draw_rect(sb, cx, cy + tp * 1.15f, tp * 2.10f, tp * 0.22f, rgb(146, 98, 66), 0.22f, 1.8f);

    /* Chimney */
    float chx = to_sx(v, LM_CHIMNEY_X), chy = to_sy(v, LM_CHIMNEY_Y);
    draw_rect(sb, chx, chy, tp * 0.28f, tp * 0.52f, rgb(168, 152, 142), 0.18f, 1.8f);
    draw_rect(sb, chx, chy - tp * 0.42f, tp * 0.35f, tp * 0.11f, rgb(138, 122, 114), 0.25f, 1.6f);

    /* Terracotta gabled roof */
    draw_tri(sb, cx, cy - tp * 0.95f, tp * 2.52f, tp * 1.02f, rgb(216, 98, 72), 0.0f, 0.22f, 2.4f);
    draw_rect(sb, cx, cy - tp * 0.06f, tp * 2.28f, tp * 0.14f, rgb(236, 126, 96), 0.45f, 1.8f);
    draw_circ(sb, cx, cy - tp * 0.78f, tp * 0.28f, tp * 0.28f,
              c_mix(rgb(184, 224, 248), rgb(255, 224, 128), night_k * 0.9f + 0.15f), 2.0f);

    /* Door & welcoming wreath */
    float dx = cx - tp * 0.50f, dy = cy + tp * 0.72f;
    draw_rect(sb, dx, dy, tp * 0.38f, tp * 0.54f, rgb(166, 102, 58), 0.35f, 2.0f);
    draw_circ(sb, dx + tp * 0.20f, dy + tp * 0.06f, tp * 0.065f, tp * 0.065f, rgb(252, 208, 76), 1.0f);
    draw_ring(sb, dx, dy - tp * 0.16f, tp * 0.16f, tp * 0.16f, rgb(92, 178, 76), 0.38f);
    draw_circ(sb, dx, dy - tp * 0.02f, tp * 0.055f, tp * 0.055f, rgb(236, 86, 98), 0.8f);

    /* Glowing windows + flower boxes */
    float wxs[2] = {cx + tp * 0.88f, cx - tp * 1.42f};
    Color wc = c_mix(rgb(174, 222, 248), rgb(255, 218, 108), night_k * 0.95f + 0.18f);
    for (int i = 0; i < 2; ++i) {
        float wx = wxs[i], wy = cy + tp * 0.52f;
        if (night_k > 0.12f) draw_glow(sb, wx, wy, tp * 1.1f, tp * 0.95f, rgba(255, 210, 105, night_k * 0.45f), 0.95f);
        draw_rect(sb, wx, wy, tp * 0.38f, tp * 0.34f, wc, 0.22f, 1.8f);
        draw_rect(sb, wx, wy, tp * 0.36f, tp * 0.035f, rgb(138, 92, 58), 0.4f, 0.0f);
        draw_rect(sb, wx, wy, tp * 0.035f, tp * 0.32f, rgb(138, 92, 58), 0.4f, 0.0f);
        draw_rect(sb, wx, wy + tp * 0.34f, tp * 0.44f, tp * 0.10f, rgb(154, 98, 62), 0.3f, 1.4f);
        float sway = sinf(time * 2.1f + (float)i) * tp * 0.02f;
        draw_circ(sb, wx - tp * 0.2f + sway, wy + tp * 0.23f, tp * 0.09f, tp * 0.09f, rgb(255, 122, 152), 1.0f);
        draw_circ(sb, wx + sway * 0.5f,     wy + tp * 0.21f, tp * 0.09f, tp * 0.09f, rgb(255, 218, 88), 1.0f);
        draw_circ(sb, wx + tp * 0.2f + sway, wy + tp * 0.23f, tp * 0.09f, tp * 0.09f, rgb(198, 146, 248), 1.0f);
    }
}

static void draw_stand(SpriteBuf *sb, const View *v) {
    float tp = v->tile_px;
    float cx = to_sx(v, LM_STAND_X), cy = to_sy(v, LM_STAND_Y);
    draw_circ(sb, cx, cy + tp * 0.72f, tp * 1.55f, tp * 0.38f, kShadow, 0.0f);
    /* Counter & posts */
    draw_rect(sb, cx - tp * 1.15f, cy + tp * 0.05f, tp * 0.11f, tp * 0.72f, rgb(146, 96, 62), 0.2f, 1.6f);
    draw_rect(sb, cx + tp * 1.15f, cy + tp * 0.05f, tp * 0.11f, tp * 0.72f, rgb(146, 96, 62), 0.2f, 1.6f);
    draw_rect(sb, cx, cy + tp * 0.42f, tp * 1.25f, tp * 0.40f, rgb(186, 128, 78), 0.18f, 2.0f);
    /* Striped cute canopy awning */
    for (int i = 0; i < 6; ++i) {
        float ax = cx - tp * 1.10f + (float)i * tp * 0.44f;
        Color ac = (i % 2 == 0) ? rgb(238, 108, 98) : rgb(252, 246, 232);
        draw_rect(sb, ax, cy - tp * 0.56f, tp * 0.24f, tp * 0.34f, ac, 0.30f, 1.4f);
    }
    /* Produce display (vegan veggies & berries!) */
    draw_circ(sb, cx - tp * 0.65f, cy + tp * 0.12f, tp * 0.16f, tp * 0.15f, rgb(250, 134, 42), 1.3f);
    draw_circ(sb, cx - tp * 0.20f, cy + tp * 0.12f, tp * 0.15f, tp * 0.14f, rgb(238, 68, 86), 1.3f);
    draw_circ(sb, cx + tp * 0.25f, cy + tp * 0.12f, tp * 0.16f, tp * 0.15f, rgb(108, 138, 242), 1.3f);
    draw_circ(sb, cx + tp * 0.70f, cy + tp * 0.12f, tp * 0.17f, tp * 0.15f, rgb(255, 208, 56), 1.3f);
    draw_text_c(sb, cx, cy - tp * 0.98f, clampf(tp * 0.032f, 1.4f, 2.1f), "KITCHEN (C)", rgb(255, 248, 224));
}

static void draw_quest_board(SpriteBuf *sb, const View *v, bool has_claimable) {
    float tp = v->tile_px;
    float cx = to_sx(v, LM_BOARD_X), cy = to_sy(v, LM_BOARD_Y);
    draw_circ(sb, cx, cy + tp * 0.55f, tp * 0.78f, tp * 0.22f, kShadow, 0.0f);
    draw_rect(sb, cx - tp * 0.45f, cy + tp * 0.25f, tp * 0.09f, tp * 0.48f, rgb(138, 92, 58), 0.2f, 1.5f);
    draw_rect(sb, cx + tp * 0.45f, cy + tp * 0.25f, tp * 0.09f, tp * 0.48f, rgb(138, 92, 58), 0.2f, 1.5f);
    draw_rect(sb, cx, cy - tp * 0.16f, tp * 0.76f, tp * 0.48f, rgb(198, 146, 94), 0.18f, 2.0f);
    /* Pinned cozy notes */
    draw_rect(sb, cx - tp * 0.34f, cy - tp * 0.24f, tp * 0.20f, tp * 0.24f, rgb(254, 246, 218), 0.12f, 1.0f);
    draw_rect(sb, cx + tp * 0.24f, cy - tp * 0.14f, tp * 0.22f, tp * 0.22f, rgb(232, 246, 254), 0.12f, 1.0f);
    draw_circ(sb, cx - tp * 0.34f, cy - tp * 0.40f, tp * 0.05f, tp * 0.05f, rgb(236, 92, 108), 0.8f);
    draw_circ(sb, cx + tp * 0.24f, cy - tp * 0.28f, tp * 0.05f, tp * 0.05f, rgb(252, 206, 62), 0.8f);
    draw_text_c(sb, cx, cy - tp * 0.86f, clampf(tp * 0.032f, 1.4f, 2.1f), "QUESTS (Q)",
                has_claimable ? rgb(255, 224, 88) : rgb(255, 248, 224));
}

static void draw_gazebo(SpriteBuf *sb, const View *v, float time, bool music_active) {
    float tp = v->tile_px;
    float cx = to_sx(v, LM_GAZEBO_X), cy = to_sy(v, LM_GAZEBO_Y);
    draw_circ(sb, cx, cy + tp * 0.35f, tp * 2.15f, tp * 1.42f, kShadow, 0.0f);
    draw_circ(sb, cx, cy + tp * 0.15f, tp * 1.95f, tp * 1.25f, rgb(236, 214, 178), 2.0f);
    draw_circ(sb, cx, cy + tp * 0.15f, tp * 1.50f, tp * 0.92f, rgb(222, 194, 148), 0.0f);
    if (music_active) {
        float pulse = 1.0f + sinf(time * 6.0f) * 0.08f;
        draw_ring(sb, cx, cy + tp * 0.15f, tp * 1.8f * pulse, tp * 1.15f * pulse, rgba(226, 178, 255, 0.72f), 0.14f);
    }
    /* Four white wooden posts */
    float pxo[4] = {-1.3f, 1.3f, -1.0f, 1.0f};
    float pyo[4] = {-0.2f, -0.2f, 0.55f, 0.55f};
    for (int i = 0; i < 4; ++i) {
        draw_rect(sb, cx + pxo[i] * tp, cy + pyo[i] * tp - tp * 0.6f, tp * 0.09f, tp * 0.68f, rgb(250, 244, 232), 0.2f, 1.4f);
    }
    /* Pastel lavender roof canopy */
    draw_tri(sb, cx, cy - tp * 1.75f, tp * 2.15f, tp * 0.85f, rgb(174, 148, 218), 0.0f, 0.25f, 2.0f);
    draw_circ(sb, cx, cy - tp * 2.48f, tp * 0.14f, tp * 0.14f, rgb(255, 224, 96), 1.2f);
}

static void draw_fountain(SpriteBuf *sb, const View *v, float time) {
    float tp = v->tile_px;
    float cx = to_sx(v, LM_FOUNTAIN_X), cy = to_sy(v, LM_FOUNTAIN_Y);
    draw_circ(sb, cx, cy + tp * 0.18f, tp * 1.32f, tp * 0.92f, kShadow, 0.0f);
    draw_circ(sb, cx, cy, tp * 1.22f, tp * 0.86f, rgb(214, 206, 198), 2.0f);
    draw_circ(sb, cx, cy - tp * 0.06f, tp * 0.98f, tp * 0.66f, rgb(104, 198, 232), 1.4f);
    float jet = sinf(time * 7.0f) * tp * 0.06f;
    draw_circ(sb, cx, cy - tp * 0.25f, tp * 0.26f, tp * 0.22f, rgb(228, 222, 212), 1.4f);
    draw_circ(sb, cx, cy - tp * 0.56f + jet, tp * 0.16f, tp * 0.24f, rgba(212, 246, 255, 0.85f), 0.0f);
}

static void draw_campfire(SpriteBuf *sb, const View *v, float time, float night_k) {
    float tp = v->tile_px;
    float cx = to_sx(v, LM_CAMP_X), cy = to_sy(v, LM_CAMP_Y);
    draw_glow(sb, cx, cy, tp * 2.3f, tp * 1.9f, rgba(255, 178, 72, 0.24f + night_k * 0.42f), 0.95f);
    /* Circle of stones */
    for (int i = 0; i < 8; ++i) {
        float a = (float)i * ((float)M_PI * 0.25f);
        draw_circ(sb, cx + cosf(a) * tp * 0.48f, cy + sinf(a) * tp * 0.34f, tp * 0.13f, tp * 0.10f, rgb(156, 148, 142), 1.2f);
    }
    /* Logs */
    draw_rect_ex(sb, cx, cy, tp * 0.36f, tp * 0.09f, rgb(128, 82, 52), kInk,  0.42f, 0.4f, 1.3f);
    draw_rect_ex(sb, cx, cy, tp * 0.36f, tp * 0.09f, rgb(118, 74, 46), kInk, -0.42f, 0.4f, 1.3f);
    /* Cozy dancing flames */
    float flick = sinf(time * 11.0f) * tp * 0.05f;
    draw_leaf(sb, cx, cy - tp * 0.26f + flick * 0.3f, tp * 0.24f, tp * 0.34f + flick, rgb(252, 132, 42), 0.0f, 0.0f);
    draw_leaf(sb, cx, cy - tp * 0.20f, tp * 0.14f, tp * 0.22f - flick * 0.5f, rgb(255, 224, 88), 0.0f, 0.0f);
}

static void draw_tree(SpriteBuf *sb, const View *v, const DecorItem *d, int season, float time) {
    float tp = v->tile_px;
    float x = to_sx(v, d->x), y = to_sy(v, d->y);
    float s = tp * d->scale;
    float sway = sinf(time * 1.35f + d->phase) * s * 0.035f;

    draw_circ(sb, x, y + s * 0.28f, s * 0.72f, s * 0.30f, kShadow, 0.0f);
    draw_rect(sb, x, y + s * 0.04f, s * 0.18f, s * 0.38f, rgb(138, 92, 62), 0.25f, 1.8f);

    Color base, lite;
    if (d->kind == 5) {
        /* Cherry blossom tree */
        base = (season == SEASON_AUTUMN) ? rgb(236, 132, 74) :
               (season == SEASON_WINTER) ? rgb(212, 226, 242) : rgb(246, 152, 186);
        lite = (season == SEASON_AUTUMN) ? rgb(252, 192, 92) :
               (season == SEASON_WINTER) ? rgb(248, 252, 255) : rgb(255, 208, 224);
    } else if (season == SEASON_AUTUMN) {
        base = (d->sub == 2) ? rgb(214, 98, 52) : rgb(232, 148, 54);
        lite = rgb(252, 202, 88);
    } else if (season == SEASON_WINTER) {
        base = rgb(124, 164, 168);
        lite = rgb(234, 244, 252);
    } else {
        base = (d->sub == 1) ? rgb(104, 178, 82) : rgb(84, 164, 86);
        lite = c_mix(base, rgb(198, 232, 126), 0.42f);
    }

    draw_circ(sb, x - s * 0.35f + sway * 0.7f, y - s * 0.34f, s * 0.46f, s * 0.42f, base, 1.8f);
    draw_circ(sb, x + s * 0.35f + sway * 0.7f, y - s * 0.34f, s * 0.46f, s * 0.42f, base, 1.8f);
    draw_circ(sb, x + sway, y - s * 0.62f, s * 0.54f, s * 0.46f, lite, 1.8f);

    if (d->sub == 2 && season != SEASON_WINTER) {
        /* Cute orchard apples */
        draw_circ(sb, x - s * 0.25f + sway, y - s * 0.42f, s * 0.08f, s * 0.08f, rgb(246, 86, 98), 1.0f);
        draw_circ(sb, x + s * 0.22f + sway, y - s * 0.58f, s * 0.08f, s * 0.08f, rgb(246, 86, 98), 1.0f);
    } else if (d->sub == 4 && season != SEASON_WINTER) {
        /* Sweet peaches */
        draw_circ(sb, x - s * 0.20f + sway, y - s * 0.52f, s * 0.08f, s * 0.08f, rgb(255, 178, 128), 1.0f);
        draw_circ(sb, x + s * 0.24f + sway, y - s * 0.38f, s * 0.08f, s * 0.08f, rgb(255, 162, 134), 1.0f);
    }
}

/* =========================================================================
 * Crops (8 vegan crops)
 * ========================================================================= */

static void draw_crop(SpriteBuf *sb, float cx, float cy, float tp, uint8_t crop_type, uint8_t stage, float pop, float time) {
    float sway = sinf(time * 2.6f + cx * 0.04f + cy * 0.03f) * tp * 0.03f;
    float s = tp * (1.0f + sinf(pop * (float)M_PI) * 0.22f);

    if (stage == 0) {
        draw_circ(sb, cx - s * 0.13f, cy + s * 0.05f, s * 0.055f, s * 0.04f, rgb(228, 198, 134), 1.0f);
        draw_circ(sb, cx + s * 0.11f, cy - s * 0.05f, s * 0.055f, s * 0.04f, rgb(228, 198, 134), 1.0f);
        return;
    }
    if (stage == 1) {
        draw_leaf(sb, cx - s * 0.10f + sway * 0.4f, cy - s * 0.04f, s * 0.08f, s * 0.15f, rgb(120, 206, 86), -0.58f, 1.1f);
        draw_leaf(sb, cx + s * 0.10f + sway * 0.4f, cy - s * 0.04f, s * 0.08f, s * 0.15f, rgb(138, 222, 98),  0.58f, 1.1f);
        return;
    }
    if (stage == 2) {
        draw_leaf(sb, cx - s * 0.16f + sway * 0.6f, cy - s * 0.02f, s * 0.11f, s * 0.20f, rgb(84, 178, 72), -0.75f, 1.2f);
        draw_leaf(sb, cx + s * 0.16f + sway * 0.6f, cy - s * 0.02f, s * 0.11f, s * 0.20f, rgb(96, 192, 80),  0.75f, 1.2f);
        draw_leaf(sb, cx + sway * 0.8f, cy - s * 0.13f, s * 0.10f, s * 0.20f, rgb(124, 214, 94), 0.0f, 1.2f);
        return;
    }

    s *= 1.0f + sinf(time * 3.8f + cx * 0.1f) * 0.035f;
    switch (crop_type) {
    case CROP_TURNIP:
        draw_leaf(sb, cx - s * 0.14f + sway, cy - s * 0.22f, s * 0.10f, s * 0.20f, rgb(92, 194, 82), -0.45f, 1.1f);
        draw_leaf(sb, cx + s * 0.14f + sway, cy - s * 0.22f, s * 0.10f, s * 0.20f, rgb(110, 212, 92), 0.45f, 1.1f);
        draw_circ(sb, cx, cy + s * 0.02f, s * 0.25f, s * 0.23f, rgb(248, 242, 238), 1.6f);
        draw_circ(sb, cx, cy - s * 0.08f, s * 0.22f, s * 0.12f, rgb(198, 126, 214), 0.0f);
        break;
    case CROP_CARROT:
        draw_leaf(sb, cx - s * 0.12f + sway, cy - s * 0.24f, s * 0.08f, s * 0.20f, rgb(88, 188, 72), -0.42f, 1.1f);
        draw_leaf(sb, cx + s * 0.12f + sway, cy - s * 0.24f, s * 0.08f, s * 0.20f, rgb(108, 208, 86), 0.42f, 1.1f);
        draw_tri(sb, cx, cy + s * 0.04f, s * 0.21f, s * 0.26f, rgb(250, 134, 42), (float)M_PI, 0.35f, 1.6f);
        break;
    case CROP_STRAWBERRY:
        draw_leaf(sb, cx - s * 0.18f, cy + s * 0.02f, s * 0.14f, s * 0.18f, rgb(76, 168, 72), -1.1f, 1.2f);
        draw_leaf(sb, cx + s * 0.18f, cy + s * 0.02f, s * 0.14f, s * 0.18f, rgb(86, 182, 78),  1.1f, 1.2f);
        draw_heart(sb, cx + sway * 0.4f, cy + s * 0.02f, s * 0.25f, rgb(238, 62, 78), 1.6f);
        draw_circ(sb, cx - s * 0.08f, cy, s * 0.025f, s * 0.028f, rgb(255, 224, 128), 0.0f);
        draw_circ(sb, cx + s * 0.08f, cy + s * 0.03f, s * 0.025f, s * 0.028f, rgb(255, 224, 128), 0.0f);
        draw_leaf(sb, cx, cy - s * 0.18f, s * 0.09f, s * 0.09f, rgb(88, 194, 76), 0.0f, 1.0f);
        break;
    case CROP_SUNFLOWER:
        draw_rect(sb, cx + sway * 0.3f, cy - s * 0.04f, s * 0.05f, s * 0.26f, rgb(82, 168, 62), 0.4f, 1.1f);
        for (int p = 0; p < 8; ++p) {
            float ang = (float)p * ((float)M_PI * 0.25f);
            draw_circ(sb, cx + sway + cosf(ang) * s * 0.21f, cy - s * 0.22f + sinf(ang) * s * 0.21f,
                      s * 0.10f, s * 0.10f, rgb(255, 208, 48), 1.1f);
        }
        draw_circ(sb, cx + sway, cy - s * 0.22f, s * 0.17f, s * 0.17f, rgb(124, 72, 38), 1.5f);
        break;
    case CROP_BLUEBERRY:
        draw_circ(sb, cx, cy + s * 0.02f, s * 0.28f, s * 0.24f, rgb(76, 158, 78), 1.4f);
        draw_circ(sb, cx - s * 0.10f, cy - s * 0.04f, s * 0.10f, s * 0.10f, rgb(86, 118, 232), 1.2f);
        draw_circ(sb, cx + s * 0.10f, cy + s * 0.02f, s * 0.10f, s * 0.10f, rgb(104, 138, 248), 1.2f);
        draw_circ(sb, cx, cy + s * 0.10f, s * 0.09f, s * 0.09f, rgb(78, 108, 224), 1.2f);
        break;
    case CROP_PUMPKIN:
        draw_rect(sb, cx, cy - s * 0.20f, s * 0.06f, s * 0.11f, rgb(92, 146, 56), 0.3f, 1.1f);
        draw_circ(sb, cx - s * 0.13f, cy + s * 0.03f, s * 0.19f, s * 0.21f, rgb(238, 116, 36), 1.5f);
        draw_circ(sb, cx + s * 0.13f, cy + s * 0.03f, s * 0.19f, s * 0.21f, rgb(238, 116, 36), 1.5f);
        draw_circ(sb, cx, cy + s * 0.03f, s * 0.18f, s * 0.23f, rgb(250, 138, 48), 1.5f);
        break;
    case CROP_CHAMOMILE:
        draw_rect(sb, cx + sway * 0.4f, cy, s * 0.04f, s * 0.22f, rgb(92, 178, 72), 0.4f, 0.9f);
        for (int p = 0; p < 6; ++p) {
            float ang = (float)p * ((float)M_PI / 3.0f);
            draw_circ(sb, cx + sway + cosf(ang) * s * 0.15f, cy - s * 0.16f + sinf(ang) * s * 0.15f,
                      s * 0.09f, s * 0.07f, rgb(255, 252, 242), 1.0f);
        }
        draw_circ(sb, cx + sway, cy - s * 0.16f, s * 0.10f, s * 0.10f, rgb(255, 214, 58), 1.0f);
        break;
    case CROP_MUSHROOM:
        draw_glow(sb, cx, cy - s * 0.08f, s * 0.42f, s * 0.36f, rgba(96, 232, 248, 0.45f), 0.9f);
        draw_rect(sb, cx, cy + s * 0.10f, s * 0.11f, s * 0.16f, rgb(242, 236, 224), 0.35f, 1.3f);
        draw_circ(sb, cx, cy - s * 0.06f, s * 0.26f, s * 0.18f, rgb(86, 214, 232), 1.5f);
        draw_circ(sb, cx - s * 0.09f, cy - s * 0.10f, s * 0.05f, s * 0.04f, rgb(224, 252, 255), 0.0f);
        draw_circ(sb, cx + s * 0.10f, cy - s * 0.05f, s * 0.045f, s * 0.04f, rgb(224, 252, 255), 0.0f);
        break;
    }

    float sp_a = 0.45f + 0.55f * sinf(time * 4.8f + cx);
    if (time > 0.1f) {
        draw_star(sb, cx + s * 0.25f, cy - s * 0.28f, s * 0.12f * sp_a, time * 1.2f, rgba(255, 248, 178, sp_a));
    }
}

/* =========================================================================
 * 12 Cute Cruelty-Free Sanctuary Animals
 * ========================================================================= */

static void draw_eyes(SpriteBuf *sb, float hx, float hy, float sep, float r, bool closed, Color col) {
    if (closed) {
        draw_rect(sb, hx - sep, hy, r * 1.25f, r * 0.48f, col, 0.5f, 0.0f);
        draw_rect(sb, hx + sep, hy, r * 1.25f, r * 0.48f, col, 0.5f, 0.0f);
    } else {
        draw_circ(sb, hx - sep, hy, r, r * 1.12f, col, 0.0f);
        draw_circ(sb, hx + sep, hy, r, r * 1.12f, col, 0.0f);
        draw_circ(sb, hx - sep + r * 0.25f, hy - r * 0.30f, r * 0.34f, r * 0.34f, rgb(255, 255, 255), 0.0f);
        draw_circ(sb, hx + sep + r * 0.25f, hy - r * 0.30f, r * 0.34f, r * 0.34f, rgb(255, 255, 255), 0.0f);
    }
}

static void draw_animal(SpriteBuf *sb, const View *v, const Animal *a, float time, bool hovered, bool music) {
    float tp = v->tile_px;
    float x = to_sx(v, a->x), yb = to_sy(v, a->y);
    float f = a->facing;
    bool sleeping = (a->sleep_timer > 0.0f);
    float hop = sleeping ? 0.0f : fabsf(sinf(a->walk_phase)) * tp *
                ((a->kind == ANIMAL_BUNNY || a->kind == ANIMAL_FROG) ? 0.16f : 0.07f);
    float dance = music ? fabsf(sinf(time * 9.0f + (float)a->kind)) * tp * 0.16f : 0.0f;
    float hhop = (a->happy_timer > 0.0f) ? fabsf(sinf(a->happy_timer * 14.0f)) * tp * 0.28f : 0.0f;
    float br = sinf(time * 3.0f + (float)a->variant * 1.9f) * 0.025f;
    float y = yb - hop - hhop - dance;
    bool closed = (a->blink_timer < 0.0f || a->happy_timer > 0.2f || sleeping);

    if (a->kind == ANIMAL_DUCK) {
        draw_ring(sb, x, yb + tp * 0.10f, tp * (0.34f + sinf(time * 3.2f) * 0.05f), tp * 0.18f, rgba(230, 250, 255, 0.55f), 0.14f);
    } else {
        draw_circ(sb, x, yb + tp * 0.22f, tp * 0.34f, tp * 0.13f, kShadow, 0.0f);
    }
    if (hovered) {
        draw_ring(sb, x, yb + tp * 0.20f, tp * 0.48f, tp * 0.20f, rgba(255, 240, 130, 0.85f), 0.18f);
    }

    switch (a->kind) {
    case ANIMAL_SHEEP: {
        Color w = (a->variant == 0) ? rgb(252, 248, 240) : rgb(246, 232, 236);
        draw_rect(sb, x - tp * 0.16f, y + tp * 0.18f, tp * 0.06f, tp * 0.12f, rgb(86, 68, 62), 0.4f, 1.2f);
        draw_rect(sb, x + tp * 0.16f, y + tp * 0.18f, tp * 0.06f, tp * 0.12f, rgb(86, 68, 62), 0.4f, 1.2f);
        draw_circ(sb, x - tp * 0.16f, y - tp * 0.02f, tp * 0.22f, tp * 0.20f, w, 1.6f);
        draw_circ(sb, x + tp * 0.16f, y - tp * 0.02f, tp * 0.22f, tp * 0.20f, w, 1.6f);
        draw_circ(sb, x, y - tp * 0.14f, tp * 0.24f, tp * 0.20f, w, 1.6f);
        draw_circ(sb, x, y + tp * 0.02f, tp * (0.34f + br), tp * 0.20f, w, 0.0f);
        float hx = x + f * tp * 0.22f, hy = y - tp * 0.06f;
        draw_circ(sb, hx, hy, tp * 0.18f, tp * 0.16f, rgb(96, 78, 72), 1.5f);
        draw_circ(sb, hx, hy - tp * 0.14f, tp * 0.11f, tp * 0.08f, w, 1.1f);
        draw_eyes(sb, hx, hy, tp * 0.06f, tp * 0.032f, closed, rgb(252, 248, 240));
        draw_circ(sb, hx + f * tp * 0.09f, hy + tp * 0.06f, tp * 0.042f, tp * 0.026f, rgba(255, 148, 166, 0.8f), 0.0f);
        break;
    }
    case ANIMAL_CHICK: {
        Color b = (a->variant == 0) ? rgb(255, 244, 214) : (a->variant == 1) ? rgb(255, 218, 178) : rgb(250, 232, 134);
        draw_rect(sb, x - tp * 0.08f, y + tp * 0.19f, tp * 0.04f, tp * 0.08f, rgb(244, 152, 42), 0.4f, 1.0f);
        draw_rect(sb, x + tp * 0.08f, y + tp * 0.19f, tp * 0.04f, tp * 0.08f, rgb(244, 152, 42), 0.4f, 1.0f);
        draw_circ(sb, x, y, tp * (0.24f + br), tp * 0.22f, b, 1.6f);
        draw_circ(sb, x + f * tp * 0.04f, y - tp * 0.22f, tp * 0.065f, tp * 0.065f, rgb(232, 72, 78), 1.1f);
        draw_circ_ex(sb, x - f * tp * 0.08f, y + tp * 0.03f, tp * 0.11f, tp * 0.08f, c_mix(b, rgb(224, 168, 110), 0.25f), kInk, f * 0.25f, 1.1f);
        draw_tri(sb, x + f * tp * 0.24f, y - tp * 0.02f, tp * 0.07f, tp * 0.07f, rgb(252, 168, 42), f * (float)M_PI * 0.5f, 0.25f, 1.1f);
        draw_eyes(sb, x + f * tp * 0.09f, y - tp * 0.05f, tp * 0.045f, tp * 0.028f, closed, kInk);
        draw_circ(sb, x + f * tp * 0.12f, y + tp * 0.03f, tp * 0.04f, tp * 0.024f, rgba(255, 134, 152, 0.72f), 0.0f);
        break;
    }
    case ANIMAL_BUNNY: {
        Color fur = (a->variant == 0) ? rgb(252, 246, 238) : rgb(226, 198, 174);
        float eb = sinf(time * 4.5f + a->walk_phase) * 0.08f;
        draw_circ(sb, x - f * tp * 0.20f, y + tp * 0.08f, tp * 0.09f, tp * 0.09f, rgb(255, 255, 255), 1.2f);
        draw_circ_ex(sb, x - tp * 0.08f, y - tp * 0.30f, tp * 0.075f, tp * 0.19f, fur, kInk, -0.18f + eb, 1.4f);
        draw_circ_ex(sb, x - tp * 0.08f, y - tp * 0.29f, tp * 0.04f,  tp * 0.12f, rgb(255, 190, 200), kNoOut, -0.18f + eb, 0.0f);
        draw_circ_ex(sb, x + tp * 0.08f, y - tp * 0.30f, tp * 0.075f, tp * 0.19f, fur, kInk,  0.18f - eb, 1.4f);
        draw_circ_ex(sb, x + tp * 0.08f, y - tp * 0.29f, tp * 0.04f,  tp * 0.12f, rgb(255, 190, 200), kNoOut,  0.18f - eb, 0.0f);
        draw_circ(sb, x, y + tp * 0.06f, tp * 0.22f, tp * 0.18f, fur, 1.5f);
        draw_circ(sb, x + f * tp * 0.04f, y - tp * 0.09f, tp * 0.20f, tp * 0.17f, fur, 1.5f);
        draw_eyes(sb, x + f * tp * 0.06f, y - tp * 0.10f, tp * 0.07f, tp * 0.030f, closed, kInk);
        draw_circ(sb, x + f * tp * 0.07f, y - tp * 0.05f, tp * 0.03f, tp * 0.022f, rgb(255, 138, 158), 0.0f);
        break;
    }
    case ANIMAL_COW: {
        draw_rect(sb, x - tp * 0.22f, y + tp * 0.20f, tp * 0.07f, tp * 0.14f, rgb(250, 244, 238), 0.35f, 1.3f);
        draw_rect(sb, x + tp * 0.22f, y + tp * 0.20f, tp * 0.07f, tp * 0.14f, rgb(250, 244, 238), 0.35f, 1.3f);
        draw_rect(sb, x, y + tp * 0.02f, tp * 0.40f, tp * 0.26f, rgb(254, 248, 240), 0.72f, 1.7f);
        draw_circ(sb, x - tp * 0.12f, y - tp * 0.06f, tp * 0.13f, tp * 0.10f, rgb(120, 82, 64), 0.0f);
        draw_circ(sb, x + tp * 0.08f, y + tp * 0.10f, tp * 0.10f, tp * 0.08f, rgb(120, 82, 64), 0.0f);
        float hx = x + f * tp * 0.28f, hy = y - tp * 0.10f;
        /* Flower crown on Daisy the calf! */
        draw_circ(sb, hx - tp * 0.10f, hy - tp * 0.18f, tp * 0.06f, tp * 0.06f, rgb(255, 182, 206), 0.9f);
        draw_circ(sb, hx + tp * 0.10f, hy - tp * 0.18f, tp * 0.06f, tp * 0.06f, rgb(255, 224, 96), 0.9f);
        draw_circ(sb, hx, hy, tp * 0.24f, tp * 0.20f, rgb(254, 248, 240), 1.6f);
        draw_circ(sb, hx + f * tp * 0.02f, hy + tp * 0.10f, tp * 0.18f, tp * 0.10f, rgb(252, 188, 198), 1.2f);
        draw_eyes(sb, hx, hy - tp * 0.04f, tp * 0.085f, tp * 0.034f, closed, kInk);
        break;
    }
    case ANIMAL_DUCK:
        draw_circ(sb, x, y + tp * 0.02f, tp * 0.25f, tp * 0.18f, rgb(255, 224, 92), 1.5f);
        draw_circ(sb, x + f * tp * 0.14f, y - tp * 0.14f, tp * 0.16f, tp * 0.15f, rgb(255, 232, 108), 1.5f);
        draw_circ(sb, x + f * tp * 0.30f, y - tp * 0.12f, tp * 0.10f, tp * 0.055f, rgb(248, 134, 42), 1.1f);
        draw_eyes(sb, x + f * tp * 0.16f, y - tp * 0.16f, tp * 0.04f, tp * 0.026f, closed, kInk);
        draw_circ_ex(sb, x - f * tp * 0.06f, y + tp * 0.02f, tp * 0.12f, tp * 0.08f, rgb(246, 200, 62), kInk, f * 0.2f, 1.1f);
        break;
    case ANIMAL_PUP: {
        Color fur = (a->variant == 0) ? rgb(244, 198, 118) : rgb(224, 178, 134);
        float wag = sinf(time * (a->happy_timer > 0.0f || a->fetching ? 22.0f : 7.0f)) * 0.45f;
        draw_rect_ex(sb, x - f * tp * 0.28f, y + tp * 0.02f, tp * 0.12f, tp * 0.05f, fur, kInk, -f * 0.6f + wag, 0.5f, 1.2f);
        draw_rect(sb, x, y + tp * 0.05f, tp * 0.28f, tp * 0.18f, fur, 0.7f, 1.6f);
        /* Cozy red bandana! */
        draw_tri(sb, x + f * tp * 0.18f, y + tp * 0.04f, tp * 0.12f, tp * 0.12f, rgb(232, 82, 88), (float)M_PI, 0.2f, 1.1f);
        float hx = x + f * tp * 0.22f, hy = y - tp * 0.12f;
        draw_circ(sb, hx, hy, tp * 0.21f, tp * 0.18f, fur, 1.6f);
        /* Floppy ears */
        draw_circ_ex(sb, hx - tp * 0.18f, hy + tp * 0.02f, tp * 0.075f, tp * 0.13f, rgb(188, 128, 72), kInk,  0.35f, 1.3f);
        draw_circ_ex(sb, hx + tp * 0.18f, hy + tp * 0.02f, tp * 0.075f, tp * 0.13f, rgb(188, 128, 72), kInk, -0.35f, 1.3f);
        draw_eyes(sb, hx, hy - tp * 0.02f, tp * 0.075f, tp * 0.032f, closed, kInk);
        draw_circ(sb, hx, hy + tp * 0.05f, tp * 0.042f, tp * 0.030f, kInk, 0.0f);
        break;
    }
    case ANIMAL_CAT: {
        Color fur = (a->variant == 0) ? rgb(248, 188, 118) : rgb(188, 168, 162);
        draw_rect_ex(sb, x - f * tp * 0.26f, y - tp * 0.02f, tp * 0.14f, tp * 0.045f, fur, kInk, -f * 0.9f + sinf(time * 4.0f) * 0.2f, 0.5f, 1.2f);
        draw_circ(sb, x, y + tp * 0.06f, tp * 0.24f, tp * 0.18f, fur, 1.5f);
        float hx = x + f * tp * 0.10f, hy = y - tp * 0.10f;
        draw_tri(sb, hx - tp * 0.12f, hy - tp * 0.18f, tp * 0.08f, tp * 0.10f, fur, -0.25f, 0.2f, 1.3f);
        draw_tri(sb, hx + tp * 0.12f, hy - tp * 0.18f, tp * 0.08f, tp * 0.10f, fur,  0.25f, 0.2f, 1.3f);
        draw_circ(sb, hx, hy, tp * 0.20f, tp * 0.17f, fur, 1.5f);
        draw_eyes(sb, hx, hy - tp * 0.02f, tp * 0.07f, tp * 0.030f, closed, kInk);
        draw_circ(sb, hx, hy + tp * 0.04f, tp * 0.028f, tp * 0.020f, rgb(255, 138, 158), 0.0f);
        break;
    }
    case ANIMAL_PIGLET: {
        Color pink = rgb(255, 198, 206);
        draw_rect(sb, x - tp * 0.16f, y + tp * 0.18f, tp * 0.055f, tp * 0.11f, rgb(238, 152, 168), 0.4f, 1.1f);
        draw_rect(sb, x + tp * 0.16f, y + tp * 0.18f, tp * 0.055f, tp * 0.11f, rgb(238, 152, 168), 0.4f, 1.1f);
        draw_ring(sb, x - f * tp * 0.30f, y, tp * 0.07f, tp * 0.07f, rgb(238, 146, 162), 0.35f);
        draw_circ(sb, x, y + tp * 0.02f, tp * 0.30f, tp * 0.22f, pink, 1.6f);
        float hx = x + f * tp * 0.18f, hy = y - tp * 0.06f;
        draw_tri(sb, hx - tp * 0.10f, hy - tp * 0.16f, tp * 0.07f, tp * 0.08f, pink, -0.35f, 0.3f, 1.2f);
        draw_tri(sb, hx + tp * 0.10f, hy - tp * 0.16f, tp * 0.07f, tp * 0.08f, pink,  0.35f, 0.3f, 1.2f);
        draw_circ(sb, hx, hy, tp * 0.19f, tp * 0.17f, pink, 1.5f);
        draw_circ(sb, hx + f * tp * 0.08f, hy + tp * 0.04f, tp * 0.09f, tp * 0.065f, rgb(252, 148, 166), 1.2f);
        draw_eyes(sb, hx, hy - tp * 0.04f, tp * 0.065f, tp * 0.028f, closed, kInk);
        break;
    }
    case ANIMAL_FROG: {
        Color gr = rgb(116, 206, 98);
        draw_circ(sb, x, y + tp * 0.04f, tp * 0.22f, tp * 0.17f, gr, 1.5f);
        draw_circ(sb, x, y + tp * 0.10f, tp * 0.15f, tp * 0.09f, rgb(222, 246, 178), 0.0f);
        draw_circ(sb, x - tp * 0.11f, y - tp * 0.12f, tp * 0.08f, tp * 0.08f, gr, 1.3f);
        draw_circ(sb, x + tp * 0.11f, y - tp * 0.12f, tp * 0.08f, tp * 0.08f, gr, 1.3f);
        draw_eyes(sb, x, y - tp * 0.12f, tp * 0.11f, tp * 0.032f, closed, kInk);
        draw_circ(sb, x - tp * 0.14f, y + tp * 0.02f, tp * 0.04f, tp * 0.025f, rgba(255, 142, 162, 0.75f), 0.0f);
        draw_circ(sb, x + tp * 0.14f, y + tp * 0.02f, tp * 0.04f, tp * 0.025f, rgba(255, 142, 162, 0.75f), 0.0f);
        break;
    }
    case ANIMAL_FOX: {
        Color orng = rgb(238, 128, 62);
        /* Big fluffy white-tipped tail */
        draw_circ_ex(sb, x - f * tp * 0.30f, y + tp * 0.02f, tp * 0.20f, tp * 0.11f, orng, kInk, -f * 0.35f, 1.4f);
        draw_circ(sb, x - f * tp * 0.42f, y - tp * 0.04f, tp * 0.09f, tp * 0.08f, rgb(255, 248, 240), 0.0f);
        draw_circ(sb, x, y + tp * 0.06f, tp * 0.24f, tp * 0.18f, orng, 1.5f);
        float hx = x + f * tp * 0.16f, hy = y - tp * 0.10f;
        draw_tri(sb, hx - tp * 0.13f, hy - tp * 0.19f, tp * 0.08f, tp * 0.13f, orng, -0.22f, 0.2f, 1.3f);
        draw_tri(sb, hx + tp * 0.13f, hy - tp * 0.19f, tp * 0.08f, tp * 0.13f, orng,  0.22f, 0.2f, 1.3f);
        draw_circ(sb, hx, hy, tp * 0.20f, tp * 0.17f, orng, 1.5f);
        draw_circ(sb, hx, hy + tp * 0.07f, tp * 0.15f, tp * 0.09f, rgb(255, 248, 240), 0.0f);
        draw_eyes(sb, hx, hy - tp * 0.02f, tp * 0.07f, tp * 0.030f, closed, kInk);
        draw_circ(sb, hx, hy + tp * 0.04f, tp * 0.032f, tp * 0.022f, kInk, 0.0f);
        break;
    }
    case ANIMAL_ALPACA: {
        Color cream = rgb(250, 238, 222);
        draw_rect(sb, x - tp * 0.16f, y + tp * 0.22f, tp * 0.06f, tp * 0.16f, cream, 0.4f, 1.3f);
        draw_rect(sb, x + tp * 0.16f, y + tp * 0.22f, tp * 0.06f, tp * 0.16f, cream, 0.4f, 1.3f);
        draw_circ(sb, x, y + tp * 0.04f, tp * 0.30f, tp * 0.22f, cream, 1.6f);
        float hx = x + f * tp * 0.20f, hy = y - tp * 0.36f;
        draw_rect(sb, hx - f * tp * 0.04f, y - tp * 0.16f, tp * 0.12f, tp * 0.24f, cream, 0.5f, 1.5f);
        /* Cozy woven pastel scarf! */
        draw_rect(sb, hx - f * tp * 0.04f, y - tp * 0.18f, tp * 0.16f, tp * 0.065f, rgb(146, 206, 238), 0.5f, 1.1f);
        draw_circ(sb, hx - tp * 0.08f, hy - tp * 0.14f, tp * 0.055f, tp * 0.10f, cream, 1.2f);
        draw_circ(sb, hx + tp * 0.08f, hy - tp * 0.14f, tp * 0.055f, tp * 0.10f, cream, 1.2f);
        draw_circ(sb, hx, hy, tp * 0.18f, tp * 0.15f, cream, 1.5f);
        draw_eyes(sb, hx, hy, tp * 0.065f, tp * 0.028f, closed, kInk);
        draw_circ(sb, hx, hy + tp * 0.06f, tp * 0.05f, tp * 0.03f, rgba(255, 162, 178, 0.72f), 0.0f);
        break;
    }
    case ANIMAL_HEDGEHOG:
        draw_circ(sb, x - f * tp * 0.06f, y + tp * 0.02f, tp * 0.25f, tp * 0.20f, rgb(138, 98, 72), 1.6f);
        draw_circ(sb, x + f * tp * 0.12f, y + tp * 0.06f, tp * 0.17f, tp * 0.14f, rgb(246, 224, 194), 1.4f);
        draw_eyes(sb, x + f * tp * 0.16f, y + tp * 0.03f, tp * 0.055f, tp * 0.026f, closed, kInk);
        draw_circ(sb, x + f * tp * 0.26f, y + tp * 0.07f, tp * 0.034f, tp * 0.026f, kInk, 0.0f);
        break;
    }

    if (hovered) {
        draw_rect_ex(sb, x, y - tp * 0.66f, tp * 0.56f, tp * 0.17f, rgba(252, 244, 224, 0.94f), kInk, 0.0f, 0.8f, 1.4f);
        draw_text_c(sb, x, y - tp * 0.66f, clampf(tp * 0.026f, 1.2f, 1.7f), a->name, rgb(92, 58, 34));
    }
}

static void draw_npc(SpriteBuf *sb, const View *v, const Npc *n, float time, bool hovered) {
    float tp = v->tile_px;
    float x = to_sx(v, n->x), yb = to_sy(v, n->y);
    float bob = fabsf(sinf(n->walk_phase)) * tp * 0.05f;
    float y = yb - bob;
    float f = n->facing;
    draw_circ(sb, x, yb + tp * 0.28f, tp * 0.30f, tp * 0.12f, kShadow, 0.0f);
    if (hovered) draw_ring(sb, x, yb + tp * 0.26f, tp * 0.45f, tp * 0.18f, rgba(255, 240, 140, 0.9f), 0.18f);

    draw_circ(sb, x - tp * 0.10f, y + tp * 0.26f, tp * 0.085f, tp * 0.065f, rgb(116, 76, 52), 1.3f);
    draw_circ(sb, x + tp * 0.10f, y + tp * 0.26f, tp * 0.085f, tp * 0.065f, rgb(116, 76, 52), 1.3f);
    draw_rect(sb, x, y + tp * 0.08f, tp * 0.24f, tp * 0.20f, n->shirt_col, 0.55f, 1.7f);

    float hy = y - tp * 0.16f;
    draw_circ(sb, x, hy - tp * 0.02f, tp * 0.26f, tp * 0.24f, n->hair_col, 1.6f);
    draw_circ(sb, x, hy, tp * 0.23f, tp * 0.21f, n->skin_col, 1.6f);
    draw_eyes(sb, x + f * tp * 0.02f, hy + tp * 0.02f, tp * 0.075f, tp * 0.030f, n->blink_timer < 0.0f, kInk);
    draw_circ(sb, x - tp * 0.13f, hy + tp * 0.08f, tp * 0.042f, tp * 0.026f, rgba(255, 134, 152, 0.72f), 0.0f);
    draw_circ(sb, x + tp * 0.13f, hy + tp * 0.08f, tp * 0.042f, tp * 0.026f, rgba(255, 134, 152, 0.72f), 0.0f);
    /* Hat */
    draw_circ(sb, x, hy - tp * 0.18f, tp * 0.30f, tp * 0.13f, n->hat_col, 1.6f);
    draw_circ(sb, x, hy - tp * 0.24f, tp * 0.19f, tp * 0.12f, n->hat_col, 1.5f);

    /* Cute talk badge or name */
    if (!n->talked_today || hovered) {
        float by = y - tp * 0.74f + sinf(time * 4.5f + (float)n->id) * tp * 0.04f;
        draw_rect_ex(sb, x, by, tp * 0.44f, tp * 0.16f, rgb(255, 250, 232), kInk, 0.0f, 0.8f, 1.4f);
        draw_text_c(sb, x, by, clampf(tp * 0.026f, 1.2f, 1.7f), n->name, rgb(92, 58, 34));
    }
}

static void draw_player(SpriteBuf *sb, const View *v, const GameState *gs) {
    float tp = v->tile_px;
    float x = to_sx(v, gs->px);
    float bob = fabsf(sinf(gs->p_walk)) * tp * 0.08f;
    float act = sinf(gs->p_action * (float)M_PI / 0.28f) * tp * 0.09f;
    float y = to_sy(v, gs->py) - bob - act;
    float f = gs->p_facing;
    float step = sinf(gs->p_walk) * tp * 0.08f;

    draw_circ(sb, x, to_sy(v, gs->py) + tp * 0.28f, tp * 0.30f, tp * 0.12f, kShadow, 0.0f);
    draw_circ(sb, x - tp * 0.11f + step, y + tp * 0.26f, tp * 0.09f, tp * 0.07f, rgb(124, 78, 52), 1.4f);
    draw_circ(sb, x + tp * 0.11f - step, y + tp * 0.26f, tp * 0.09f, tp * 0.07f, rgb(124, 78, 52), 1.4f);
    draw_rect(sb, x, y + tp * 0.08f, tp * 0.24f, tp * 0.20f, rgb(252, 240, 212), 0.55f, 1.7f);
    draw_rect(sb, x, y + tp * 0.14f, tp * 0.24f, tp * 0.14f, rgb(92, 148, 214), 0.50f, 1.6f);
    draw_circ(sb, x - tp * 0.09f, y + tp * 0.09f, tp * 0.03f, tp * 0.03f, rgb(255, 216, 84), 0.0f);
    draw_circ(sb, x + tp * 0.09f, y + tp * 0.09f, tp * 0.03f, tp * 0.03f, rgb(255, 216, 84), 0.0f);

    /* Held tool icon */
    Color tc = (gs->tool_mode == TOOL_TREAT) ? rgb(255, 134, 154) :
               (gs->tool_mode == TOOL_BRUSH) ? rgb(198, 232, 255) : rgb(120, 198, 232);
    draw_rect_ex(sb, x + f * tp * 0.30f, y + tp * 0.08f - act * 0.5f, tp * 0.10f, tp * 0.09f, tc, kInk, f * (gs->p_action > 0.0f ? 0.55f : 0.0f), 0.35f, 1.3f);

    float hy = y - tp * 0.16f;
    draw_circ(sb, x, hy, tp * 0.24f, tp * 0.22f, rgb(254, 224, 196), 1.8f);
    draw_eyes(sb, x + f * tp * 0.02f, hy + tp * 0.02f, tp * 0.08f, tp * 0.032f, gs->p_blink < 0.0f, kInk);
    draw_circ(sb, x - tp * 0.14f, hy + tp * 0.08f, tp * 0.048f, tp * 0.030f, rgba(255, 134, 148, 0.72f), 0.0f);
    draw_circ(sb, x + tp * 0.14f, hy + tp * 0.08f, tp * 0.048f, tp * 0.030f, rgba(255, 134, 148, 0.72f), 0.0f);

    draw_circ(sb, x, hy - tp * 0.16f, tp * 0.38f, tp * 0.14f, rgb(244, 206, 114), 1.8f);
    draw_circ(sb, x, hy - tp * 0.24f, tp * 0.22f, tp * 0.14f, rgb(252, 218, 128), 1.7f);
    draw_rect(sb, x, hy - tp * 0.19f, tp * 0.21f, tp * 0.042f, rgb(232, 98, 92), 0.5f, 1.0f);
}

/* =========================================================================
 * UI Panels, Title, HUD, Dialogue, Quests, Cooking, Pause, Controls
 * ========================================================================= */

static void draw_button(SpriteBuf *sb, float cx, float cy, float hw, float hh,
                        const char *label, Color bg, Color border, Color txt, float tscale) {
    draw_rect_ex(sb, cx, cy, hw, hh, bg, border, 0.0f, 0.55f, 2.4f);
    draw_text_c(sb, cx, cy, tscale, label, txt);
}

static bool hit_rect(float mx, float my, float cx, float cy, float hw, float hh) {
    return fabsf(mx - cx) <= hw && fabsf(my - cy) <= hh;
}

static void draw_minimap(SpriteBuf *sb, const GameState *gs, float w, float h, bool expanded) {
    float mw = expanded ? 576.0f : 192.0f;
    float mh = expanded ? 384.0f : 128.0f;
    float mx0 = expanded ? (w * 0.5f - mw * 0.5f) : (w - mw - 14.0f);
    float my0 = expanded ? (h * 0.5f - mh * 0.5f) : 56.0f;
    float step_t = expanded ? 1.0f : 2.0f; /* 1 tile/cell expanded, 2 tiles/cell compact */
    float cw = mw / ((float)WORLD_W / step_t);
    float ch = mh / ((float)WORLD_H / step_t);

    if (expanded) {
        draw_rect(sb, w * 0.5f, h * 0.5f, w, h, rgba(22, 18, 14, 0.52f), 0.0f, 0.0f);
    }
    draw_rect_ex(sb, mx0 + mw * 0.5f, my0 + mh * 0.5f, mw * 0.5f + 6.0f, mh * 0.5f + 6.0f,
                 rgba(248, 236, 210, 0.96f), rgb(138, 92, 56), 0.0f, expanded ? 0.06f : 0.14f, 2.6f);

    int istep = (int)step_t;
    for (int ty = 0; ty < WORLD_H; ty += istep) {
        for (int tx = 0; tx < WORLD_W; tx += istep) {
            const Tile *t = &gs->tiles[ty][tx];
            Color c;
            if (t->kind == TILE_WATER) c = rgb(88, 184, 222);
            else if (t->kind == TILE_BRIDGE) c = rgb(186, 134, 86);
            else if (t->kind == TILE_PATH || t->kind == TILE_PLAZA) c = rgb(224, 204, 166);
            else if (t->kind == TILE_TILLED) c = rgb(156, 110, 72);
            else if (t->biome == BIOME_WOODS) c = rgb(98, 158, 92);
            else if (t->biome == BIOME_SAKURA) c = rgb(198, 178, 166);
            else if (t->biome == BIOME_FARM) c = rgb(158, 206, 108);
            else if (t->biome == BIOME_MEADOW) c = rgb(146, 204, 122);
            else c = rgb(138, 198, 102);

            float sx = mx0 + ((float)tx / step_t + 0.5f) * cw;
            float sy = my0 + ((float)ty / step_t + 0.5f) * ch;
            draw_rect(sb, sx, sy, cw * 0.54f, ch * 0.54f, c, 0.0f, 0.0f);
        }
    }

    /* Landmarks on map */
    float scx = mw / (float)WORLD_W, scy = mh / (float)WORLD_H;
    draw_rect(sb, mx0 + LM_COTTAGE_X * scx, my0 + LM_COTTAGE_Y * scy, expanded ? 12.0f : 5.0f, expanded ? 9.0f : 4.0f, rgb(216, 98, 72), 0.2f, 1.0f);
    draw_circ(sb, mx0 + LM_GAZEBO_X * scx, my0 + LM_GAZEBO_Y * scy, expanded ? 8.0f : 3.5f, expanded ? 8.0f : 3.5f, rgb(174, 148, 218), 0.8f);
    draw_circ(sb, mx0 + LM_CAMP_X * scx, my0 + LM_CAMP_Y * scy, expanded ? 6.0f : 3.0f, expanded ? 6.0f : 3.0f, rgb(252, 132, 42), 0.8f);

    /* Animal & NPC dots */
    for (int i = 0; i < gs->animal_count; ++i) {
        if (!gs->animals[i].active) continue;
        draw_circ(sb, mx0 + gs->animals[i].x * scx, my0 + gs->animals[i].y * scy,
                  expanded ? 3.5f : 1.9f, expanded ? 3.5f : 1.9f, rgb(255, 134, 168), 0.0f);
    }
    for (int i = 0; i < MAX_NPCS; ++i) {
        draw_circ(sb, mx0 + gs->npcs[i].x * scx, my0 + gs->npcs[i].y * scy,
                  expanded ? 5.0f : 2.6f, expanded ? 5.0f : 2.6f, rgb(88, 214, 212), 0.8f);
    }
    /* Player golden dot */
    draw_circ(sb, mx0 + gs->px * scx, my0 + gs->py * scy,
              expanded ? 6.5f : 3.4f, expanded ? 6.5f : 3.4f, rgb(255, 224, 68), 1.3f);

    /* Current biome label pill */
    if (!expanded) {
        const char *bn = world_biome_name(world_biome_at(gs->px, gs->py));
        draw_rect_ex(sb, mx0 + mw * 0.5f, my0 + mh + 16.0f, mw * 0.5f + 4.0f, 11.0f,
                     rgba(62, 42, 28, 0.86f), rgb(198, 162, 112), 0.0f, 0.7f, 1.2f);
        draw_text_c(sb, mx0 + mw * 0.5f, my0 + mh + 16.0f, 1.3f, bn, rgb(255, 240, 198));
    } else {
        draw_text_c(sb, w * 0.5f, my0 - 20.0f, 2.4f, "Sunleaf Sanctuary Map (TAB)", rgb(255, 246, 212));
        draw_text_c(sb, mx0 + 21.0f * scx, my0 + 12.0f * scy, 1.55f, "Pine Woods", rgb(255, 250, 234));
        draw_text_c(sb, mx0 + 70.0f * scx, my0 + 9.0f  * scy, 1.55f, "Sakura Ridge", rgb(255, 240, 248));
        draw_text_c(sb, mx0 + 18.0f * scx, my0 + 33.0f * scy, 1.55f, "Sunberry Farms", rgb(255, 248, 212));
        draw_text_c(sb, mx0 + 46.0f * scx, my0 + 22.0f * scy, 1.55f, "Heartwood Village", rgb(255, 248, 212));
        draw_text_c(sb, mx0 + 71.0f * scx, my0 + 39.0f * scy, 1.55f, "Lotus Lake", rgb(226, 250, 255));
        draw_text_c(sb, mx0 + 49.0f * scx, my0 + 56.0f * scy, 1.55f, "Starlight Meadow", rgb(255, 246, 212));
    }
}

static void draw_hud(SpriteBuf *sb, const GameState *gs, float w, float h) {
    Color wood_bg   = rgba(248, 236, 212, 0.94f);
    Color wood_dark = rgb(138, 92, 56);
    Color ink       = rgb(88, 56, 32);
    char buf[64];

    /* Top-left pills: Coins, Hearts, Friends */
    snprintf(buf, sizeof(buf), "%d", gs->coins);
    draw_rect_ex(sb, 76.0f, 28.0f, 62.0f, 18.0f, wood_bg, wood_dark, 0.0f, 0.85f, 2.2f);
    draw_circ(sb, 32.0f, 28.0f, 10.0f, 10.0f, rgb(255, 208, 56), 1.6f);
    draw_star(sb, 32.0f, 28.0f, 6.0f, gs->elapsed * 0.8f, rgb(255, 248, 198));
    draw_text(sb, 50.0f, 21.0f, 2.0f, buf, ink);

    snprintf(buf, sizeof(buf), "%d", gs->hearts);
    draw_rect_ex(sb, 202.0f, 28.0f, 54.0f, 18.0f, wood_bg, wood_dark, 0.0f, 0.85f, 2.2f);
    draw_heart(sb, 166.0f, 28.0f, 10.0f, rgb(255, 108, 146), 1.4f);
    draw_text(sb, 186.0f, 21.0f, 2.0f, buf, ink);

    snprintf(buf, sizeof(buf), "%d/%d", gs->animal_count, MAX_ANIMALS);
    draw_rect_ex(sb, 326.0f, 28.0f, 58.0f, 18.0f, wood_bg, wood_dark, 0.0f, 0.85f, 2.2f);
    draw_text_c(sb, 326.0f, 28.0f, 1.8f, buf, ink);

    /* Top-right Day/Season + Audio + Quests + Kitchen + Pause */
    static const char *kSeasons[4] = {"SPR", "SUM", "AUT", "WIN"};
    snprintf(buf, sizeof(buf), "%s D%d", kSeasons[gs->season & 3], gs->day);
    draw_rect_ex(sb, w - 82.0f, 28.0f, 68.0f, 18.0f, wood_bg, wood_dark, 0.0f, 0.85f, 2.2f);
    draw_text_c(sb, w - 82.0f, 28.0f, 1.85f, buf, ink);

    bool claimable = false;
    for (int i = 0; i < MAX_QUESTS; ++i) {
        if (gs->quests[i].completed && !gs->quests[i].claimed) { claimable = true; break; }
    }
    draw_button(sb, w - 208.0f, 28.0f, 46.0f, 17.0f, "QST(Q)",
                claimable ? rgb(255, 232, 134) : wood_bg, claimable ? rgb(218, 142, 42) : wood_dark, ink, 1.55f);
    draw_button(sb, w - 310.0f, 28.0f, 46.0f, 17.0f, "COK(C)", wood_bg, wood_dark, ink, 1.55f);
    draw_button(sb, w - 412.0f, 28.0f, 44.0f, 17.0f, gs->muted ? "MUTE" : "SFX(N)",
                gs->muted ? rgb(224, 212, 206) : wood_bg, wood_dark, ink, 1.5f);
    draw_button(sb, w - 516.0f, 28.0f, 44.0f, 17.0f, gs->recording ? "STOP" : "REC",
                gs->recording ? rgb(255, 206, 198) : wood_bg,
                gs->recording ? rgb(198, 64, 58) : wood_dark, ink, 1.6f);
    if (gs->recording) {
        float blink = 0.55f + 0.45f * sinf(gs->elapsed * 6.0f);
        draw_circ(sb, w - 516.0f, 56.0f, 4.0f, 4.0f, rgba(255, 72, 72, blink), 1.0f);
        snprintf(buf, sizeof(buf), "REC %02d:%02d", (int)gs->rec_elapsed / 60, (int)gs->rec_elapsed % 60);
        draw_text(sb, w - 506.0f, 50.0f, 1.4f, buf, rgb(255, 240, 230));
    }

    if (gs->save_flash > 0.0f) {
        draw_text(sb, 18.0f, 56.0f, 1.6f, "Saved!", rgba(255, 248, 198, clampf(gs->save_flash, 0.0f, 1.0f)));
    }

    /* Toasts (top center) */
    for (int i = 0; i < MAX_TOASTS; ++i) {
        if (gs->toasts[i].timer <= 0.0f) continue;
        float a = clampf(gs->toasts[i].timer * 2.0f, 0.0f, 1.0f);
        float tw = text_width(gs->toasts[i].text, 1.7f) + 28.0f;
        float ty = 64.0f + (float)i * 34.0f;
        draw_rect_ex(sb, w * 0.5f, ty, tw * 0.5f, 14.0f, rgba(62, 42, 28, 0.86f * a), rgba(255, 232, 174, 0.85f * a), 0.0f, 0.85f, 1.8f);
        Color tc = gs->toasts[i].col; tc.a = a;
        draw_text_c(sb, w * 0.5f, ty, 1.7f, gs->toasts[i].text, tc);
    }

    /* Animal friendship card (bottom-left when recently interacting) */
    if (gs->active_animal >= 0 && gs->animal_card_timer > 0.0f) {
        const Animal *a = &gs->animals[gs->active_animal];
        float cx = 132.0f, cy = h - 134.0f;
        draw_rect_ex(sb, cx, cy, 114.0f, 44.0f, wood_bg, wood_dark, 0.0f, 0.25f, 2.2f);
        snprintf(buf, sizeof(buf), "%s - %s", a->name, kSpecies[a->kind].name);
        draw_text_c(sb, cx, cy - 24.0f, 1.7f, buf, ink);
        for (int i = 0; i < 5; ++i) {
            draw_heart(sb, cx - 44.0f + (float)i * 22.0f, cy + 2.0f, 8.0f,
                       i < a->hearts ? rgb(255, 102, 142) : rgb(212, 198, 184), 1.0f);
        }
        snprintf(buf, sizeof(buf), "Fav: %s", kSpecies[a->kind].fav_food);
        draw_text_c(sb, cx, cy + 26.0f, 1.45f, buf, rgb(124, 86, 56));
    }

    /* Bottom centered Hotbar: 8 crops + Tools + Activities */
    float bar_y = h - 42.0f;
    float bw = 11 * 52.0f + 10 * 6.0f;
    float sx0 = w * 0.5f - bw * 0.5f;
    draw_rect_ex(sb, w * 0.5f, bar_y, bw * 0.5f + 14.0f, 34.0f,
                 rgba(138, 94, 58, 0.92f), kInk, 0.0f, 0.35f, 2.5f);

    for (int i = 0; i < CROP_COUNT; ++i) {
        float sx = sx0 + (float)i * 58.0f + 26.0f;
        bool sel = (gs->tool_mode == TOOL_FARM && gs->selected_crop == i);
        draw_rect_ex(sb, sx, bar_y, 23.0f, 23.0f,
                     sel ? rgb(255, 246, 206) : rgb(228, 206, 174),
                     sel ? rgb(246, 178, 42) : rgb(118, 82, 52), 0.0f, 0.28f, sel ? 3.0f : 1.6f);
        draw_crop(sb, sx, bar_y + 4.0f, 34.0f, (uint8_t)i, 3, 0.0f, 0.0f);
        snprintf(buf, sizeof(buf), "%d", gs->crop_bag[i]);
        draw_text(sb, sx + 4.0f, bar_y + 10.0f, 1.3f, buf, ink);
    }
    /* Right 3 activity slots on bar: Treat(G), Brush(K), Activities strip above */
    float tx = sx0 + 8 * 58.0f + 26.0f;
    float bx = sx0 + 9 * 58.0f + 26.0f;
    float rx = sx0 + 10 * 58.0f + 26.0f;
    draw_button(sb, tx, bar_y, 24.0f, 23.0f, "TRT",
                gs->tool_mode == TOOL_TREAT ? rgb(255, 212, 224) : rgb(228, 206, 174),
                gs->tool_mode == TOOL_TREAT ? rgb(232, 92, 132) : wood_dark, ink, 1.3f);
    draw_button(sb, bx, bar_y, 24.0f, 23.0f, "BRS",
                gs->tool_mode == TOOL_BRUSH ? rgb(206, 238, 255) : rgb(228, 206, 174),
                gs->tool_mode == TOOL_BRUSH ? rgb(78, 162, 228) : wood_dark, ink, 1.3f);
    draw_button(sb, rx, bar_y, 24.0f, 23.0f, "RIN",
                gs->raining ? rgb(186, 228, 255) : rgb(228, 206, 174),
                gs->raining ? rgb(66, 142, 224) : wood_dark, ink, 1.3f);

    /* Compact cozy action buttons along right side */
    draw_button(sb, w - 78.0f, h - 134.0f, 64.0f, 16.0f, "FETCH (F)", wood_bg, wood_dark, ink, 1.4f);
    draw_button(sb, w - 78.0f, h - 172.0f, 64.0f, 16.0f,
                gs->music_active ? "STOP (M)" : "MUSIC (M)",
                gs->music_active ? rgb(228, 206, 255) : wood_bg, wood_dark, ink, 1.4f);
    draw_button(sb, w - 78.0f, h - 210.0f, 64.0f, 16.0f,
                gs->parade_active ? "PARADE ON" : "PARADE(P)",
                gs->parade_active ? rgb(255, 232, 152) : wood_bg, wood_dark, ink, 1.35f);
    draw_button(sb, w - 78.0f, h - 248.0f, 64.0f, 16.0f, "PAL B(25)",
                gs->coins >= WELCOME_COST ? rgb(255, 226, 204) : rgba(220, 212, 198, 0.8f), wood_dark, ink, 1.35f);
}

static void draw_dialogue(SpriteBuf *sb, const GameState *gs, float w, float h) {
    if (gs->dlg_npc < 0 || gs->dlg_npc >= MAX_NPCS) return;
    const Npc *n = &gs->npcs[gs->dlg_npc];
    float cx = w * 0.5f, cy = h - 118.0f;
    draw_rect_ex(sb, cx, cy, 340.0f, 82.0f, rgb(252, 242, 218), rgb(138, 92, 56), 0.0f, 0.16f, 3.2f);
    /* Portrait badge */
    draw_circ(sb, cx - 266.0f, cy, 44.0f, 44.0f, rgb(232, 214, 182), 2.2f);
    draw_circ(sb, cx - 266.0f, cy + 4.0f, 24.0f, 22.0f, n->skin_col, 1.6f);
    draw_circ(sb, cx - 266.0f, cy - 16.0f, 26.0f, 12.0f, n->hat_col, 1.5f);
    draw_eyes(sb, cx - 266.0f, cy + 4.0f, 8.0f, 3.2f, false, kInk);
    /* Name & role */
    char head[64];
    snprintf(head, sizeof(head), "%s  (%s)", n->name, n->role);
    draw_text(sb, cx - 204.0f, cy - 58.0f, 2.0f, head, rgb(120, 68, 36));
    for (int i = 0; i < 5; ++i) {
        draw_heart(sb, cx + 190.0f + (float)i * 22.0f, cy - 50.0f, 8.0f,
                   i < n->hearts ? rgb(255, 102, 142) : rgb(212, 198, 184), 1.0f);
    }
    /* Wrapped dialogue */
    draw_text_wrapped(sb, cx - 204.0f, cy - 22.0f, 480.0f, 1.9f, n->lines[gs->dlg_line & 3], rgb(76, 48, 28));
    /* Action buttons */
    char gbtn[48];
    snprintf(gbtn, sizeof(gbtn), "GIFT %s", kCrops[n->fav_crop].short_name);
    draw_button(sb, cx + 112.0f, cy + 52.0f, 76.0f, 18.0f, gbtn, rgb(255, 222, 186), rgb(212, 122, 58), rgb(88, 52, 28), 1.55f);
    draw_button(sb, cx + 258.0f, cy + 52.0f, 56.0f, 18.0f, "CLOSE", rgb(232, 214, 186), rgb(138, 92, 56), rgb(88, 52, 28), 1.55f);
}

static void draw_quests_panel(SpriteBuf *sb, const GameState *gs, float w, float h) {
    float cx = w * 0.5f, cy = h * 0.5f;
    draw_rect(sb, cx, cy, w, h, rgba(28, 22, 18, 0.45f), 0.0f, 0.0f);
    draw_rect_ex(sb, cx, cy, 320.0f, 232.0f, rgb(252, 242, 218), rgb(138, 92, 56), 0.0f, 0.12f, 3.2f);
    draw_text_c(sb, cx, cy - 196.0f, 2.6f, "Sanctuary Quests", rgb(118, 68, 36));
    for (int i = 0; i < MAX_QUESTS; ++i) {
        const Quest *q = &gs->quests[i];
        float ry = cy - 134.0f + (float)i * 56.0f;
        Color bg = q->claimed ? rgb(224, 234, 212) : q->completed ? rgb(255, 240, 182) : rgb(244, 228, 198);
        draw_rect_ex(sb, cx, ry, 284.0f, 22.0f, bg, rgb(156, 112, 72), 0.0f, 0.25f, 1.8f);
        draw_text(sb, cx - 268.0f, ry - 12.0f, 1.7f, q->title, rgb(86, 52, 28));
        draw_text(sb, cx - 268.0f, ry + 5.0f, 1.35f, q->desc, rgb(124, 88, 56));
        char pb[32];
        snprintf(pb, sizeof(pb), "%d/%d", q->progress, q->target);
        draw_text(sb, cx + 100.0f, ry - 5.0f, 1.6f, pb, rgb(92, 62, 36));
        if (q->claimed) {
            draw_text_c(sb, cx + 224.0f, ry, 1.5f, "DONE!", rgb(72, 148, 68));
        } else if (q->completed) {
            draw_button(sb, cx + 224.0f, ry, 44.0f, 14.0f, "CLAIM", rgb(255, 206, 86), rgb(186, 112, 28), rgb(88, 52, 24), 1.4f);
        } else {
            snprintf(pb, sizeof(pb), "+%dg", q->reward_coins);
            draw_text_c(sb, cx + 224.0f, ry, 1.5f, pb, rgb(156, 108, 42));
        }
    }
    draw_button(sb, cx, cy + 198.0f, 64.0f, 18.0f, "CLOSE (Q)", rgb(232, 212, 182), rgb(138, 92, 56), rgb(88, 52, 28), 1.6f);
}

static void draw_cooking_panel(SpriteBuf *sb, const GameState *gs, float w, float h) {
    float cx = w * 0.5f, cy = h * 0.5f;
    draw_rect(sb, cx, cy, w, h, rgba(28, 22, 18, 0.45f), 0.0f, 0.0f);
    draw_rect_ex(sb, cx, cy, 330.0f, 224.0f, rgb(252, 242, 218), rgb(138, 92, 56), 0.0f, 0.12f, 3.2f);
    draw_text_c(sb, cx, cy - 188.0f, 2.5f, "100% Plant Kitchen", rgb(118, 68, 36));
    for (int i = 0; i < RECIPE_COUNT; ++i) {
        const RecipeInfo *r = &kRecipes[i];
        float ry = cy - 122.0f + (float)i * 58.0f;
        bool ok = (gs->crop_bag[r->ing1] >= r->qty1) && (r->ing2 < 0 || gs->crop_bag[r->ing2] >= r->qty2);
        draw_rect_ex(sb, cx, ry, 294.0f, 23.0f, ok ? rgb(246, 238, 206) : rgb(232, 222, 206),
                     rgb(156, 112, 72), 0.0f, 0.25f, 1.8f);
        draw_circ(sb, cx - 268.0f, ry, 14.0f, 14.0f, r->color, 1.5f);
        draw_text(sb, cx - 244.0f, ry - 12.0f, 1.75f, r->name, rgb(86, 52, 28));
        char ing[64];
        if (r->ing2 >= 0)
            snprintf(ing, sizeof(ing), "%s(%d/%d) + %s(%d/%d)", kCrops[r->ing1].short_name, gs->crop_bag[r->ing1], r->qty1,
                     kCrops[r->ing2].short_name, gs->crop_bag[r->ing2], r->qty2);
        else
            snprintf(ing, sizeof(ing), "%s(%d/%d)", kCrops[r->ing1].short_name, gs->crop_bag[r->ing1], r->qty1);
        draw_text(sb, cx - 244.0f, ry + 5.0f, 1.35f, ing, rgb(124, 88, 56));
        draw_button(sb, cx + 228.0f, ry, 48.0f, 15.0f, ok ? "COOK" : "NEED",
                    ok ? rgb(198, 238, 178) : rgb(222, 212, 200), rgb(118, 86, 54), rgb(78, 48, 28), 1.45f);
    }
    draw_button(sb, cx, cy + 190.0f, 64.0f, 18.0f, "CLOSE (C)", rgb(232, 212, 182), rgb(138, 92, 56), rgb(88, 52, 28), 1.6f);
}

static void draw_title(SpriteBuf *sb, const GameState *gs, float w, float h) {
    float cx = w * 0.5f, cy = h * 0.5f;
    draw_rect(sb, cx, cy, w, h, rgba(24, 34, 22, 0.25f), 0.0f, 0.0f);
    draw_rect_ex(sb, cx, cy - 118.0f, 290.0f, 56.0f, rgba(252, 240, 210, 0.96f), rgb(138, 92, 56), 0.0f, 0.30f, 4.0f);
    draw_text_cs(sb, cx, cy - 128.0f, 3.8f, "SUNLEAF SANCTUARY", rgb(112, 66, 36), rgba(255, 226, 148, 0.9f));
    draw_text_c(sb, cx, cy - 86.0f, 1.7f, "A 100% Vegan Cozy Animal Haven", rgb(104, 142, 74));

    float by = cy - 6.0f;
    if (gs->has_save_file) {
        draw_button(sb, cx, by, 148.0f, 24.0f, "CONTINUE", rgb(198, 238, 178), rgb(78, 142, 68), rgb(52, 86, 42), 2.2f);
        by += 60.0f;
    }
    draw_button(sb, cx, by, 148.0f, 24.0f, "NEW SANCTUARY", rgb(255, 232, 168), rgb(186, 118, 46), rgb(92, 56, 26), 2.0f);
    draw_button(sb, cx, by + 60.0f, 148.0f, 24.0f, "CONTROLS", rgb(246, 234, 208), rgb(138, 92, 56), rgb(92, 56, 26), 2.0f);
    draw_button(sb, cx, by + 120.0f, 148.0f, 24.0f, "QUIT", rgb(246, 212, 206), rgb(166, 86, 78), rgb(96, 44, 42), 2.0f);
}

static void draw_pause(SpriteBuf *sb, const GameState *gs, float w, float h) {
    float cx = w * 0.5f, cy = h * 0.5f;
    draw_rect(sb, cx, cy, w, h, rgba(24, 20, 16, 0.45f), 0.0f, 0.0f);
    draw_rect_ex(sb, cx, cy, 190.0f, 178.0f, rgb(252, 242, 218), rgb(138, 92, 56), 0.0f, 0.16f, 3.2f);
    draw_text_c(sb, cx, cy - 140.0f, 2.8f, "PAUSED", rgb(118, 68, 36));
    draw_button(sb, cx, cy - 78.0f, 134.0f, 20.0f, "RESUME (ESC)", rgb(198, 238, 178), rgb(78, 142, 68), rgb(52, 86, 42), 1.8f);
    draw_button(sb, cx, cy - 26.0f, 134.0f, 20.0f, "SAVE NOW (F5)", rgb(255, 232, 168), rgb(186, 118, 46), rgb(92, 56, 26), 1.8f);
    draw_button(sb, cx, cy + 26.0f, 134.0f, 20.0f, gs->muted ? "AUDIO: OFF" : "AUDIO: ON", rgb(232, 236, 252), rgb(112, 126, 186), rgb(52, 58, 92), 1.8f);
    draw_button(sb, cx, cy + 78.0f, 134.0f, 20.0f, "CONTROLS", rgb(246, 234, 208), rgb(138, 92, 56), rgb(92, 56, 26), 1.8f);
    draw_button(sb, cx, cy + 130.0f, 134.0f, 20.0f, "SAVE & QUIT", rgb(246, 212, 206), rgb(166, 86, 78), rgb(96, 44, 42), 1.8f);
}

static void draw_controls(SpriteBuf *sb, float w, float h) {
    float cx = w * 0.5f, cy = h * 0.5f;
    draw_rect(sb, cx, cy, w, h, rgba(24, 20, 16, 0.55f), 0.0f, 0.0f);
    draw_rect_ex(sb, cx, cy, 300.0f, 224.0f, rgb(252, 242, 218), rgb(138, 92, 56), 0.0f, 0.14f, 3.2f);
    draw_text_c(sb, cx, cy - 186.0f, 2.5f, "Controls", rgb(118, 68, 36));
    static const char *lines[] = {
        "WASD / Arrows  : Walk around",
        "Space / E / Click : Interact / Pet / Farm",
        "1 - 8 / Wheel  : Pick vegan seeds",
        "G : Treat tool   K : Brush tool",
        "F : Throw fetch ball for animals!",
        "M : Music & Dance Circle",
        "P : Cozy Animal Parade",
        "R : Toggle gentle Spring Rain",
        "Q : Quests   C : Plant Kitchen",
        "B : Welcome new rescued pal (25g)",
        "T : Cycle time   F5 : Save   N : Mute   F9 : Record",
    };
    for (int i = 0; i < 11; ++i) {
        draw_text(sb, cx - 266.0f, cy - 142.0f + (float)i * 27.0f, 1.6f, lines[i], rgb(82, 52, 30));
    }
    draw_button(sb, cx, cy + 186.0f, 70.0f, 18.0f, "BACK", rgb(232, 212, 182), rgb(138, 92, 56), rgb(88, 52, 28), 1.8f);
}

/* =========================================================================
 * UI Click Router
 * ========================================================================= */

bool handle_ui_click(GameState *gs, float sx, float sy, float w, float h) {
    float cx = w * 0.5f, cy = h * 0.5f;

    if (gs->screen == SCREEN_TITLE) {
        float by = cy - 6.0f;
        if (gs->has_save_file) {
            if (hit_rect(sx, sy, cx, by, 148.0f, 24.0f)) {
                if (load_game(gs)) { gs->screen = SCREEN_PLAYING; audio_play_sfx(SFX_QUEST, 0.0f); }
                return true;
            }
            by += 60.0f;
        }
        if (hit_rect(sx, sy, cx, by, 148.0f, 24.0f)) {
            init_new_game(gs); gs->screen = SCREEN_PLAYING; audio_play_sfx(SFX_QUEST, 0.1f); return true;
        }
        if (hit_rect(sx, sy, cx, by + 60.0f, 148.0f, 24.0f)) { gs->screen = SCREEN_CONTROLS; audio_play_sfx(SFX_CLICK, 0.0f); return true; }
        if (hit_rect(sx, sy, cx, by + 120.0f, 148.0f, 24.0f)) { gs->should_quit = true; return true; }
        return true;
    }

    if (gs->screen == SCREEN_CONTROLS) {
        if (hit_rect(sx, sy, cx, cy + 186.0f, 70.0f, 18.0f)) {
            gs->screen = SCREEN_TITLE; audio_play_sfx(SFX_CLICK, 0.0f);
        }
        return true;
    }

    if (gs->screen == SCREEN_PAUSE) {
        if (hit_rect(sx, sy, cx, cy - 78.0f, 134.0f, 20.0f)) { gs->screen = SCREEN_PLAYING; audio_play_sfx(SFX_CLICK, 0.0f); }
        else if (hit_rect(sx, sy, cx, cy - 26.0f, 134.0f, 20.0f)) { save_game(gs); gs->save_flash = 2.0f; push_toast(gs, "Sanctuary saved!", rgb(255, 232, 138)); audio_play_sfx(SFX_COIN, 0.0f); }
        else if (hit_rect(sx, sy, cx, cy + 26.0f, 134.0f, 20.0f)) { gs->muted = !gs->muted; audio_set_muted(gs->muted); }
        else if (hit_rect(sx, sy, cx, cy + 78.0f, 134.0f, 20.0f)) { gs->screen = SCREEN_CONTROLS; }
        else if (hit_rect(sx, sy, cx, cy + 130.0f, 134.0f, 20.0f)) { save_game(gs); gs->should_quit = true; }
        return true;
    }

    if (gs->screen == SCREEN_DIALOGUE) {
        float dy = h - 118.0f;
        if (hit_rect(sx, sy, cx + 112.0f, dy + 52.0f, 76.0f, 18.0f)) { gift_npc_favorite(gs, gs->dlg_npc); return true; }
        if (hit_rect(sx, sy, cx + 258.0f, dy + 52.0f, 56.0f, 18.0f) || !hit_rect(sx, sy, cx, dy, 340.0f, 82.0f)) {
            gs->screen = SCREEN_PLAYING; audio_play_sfx(SFX_CLICK, 0.0f); return true;
        }
        gs->dlg_line = (gs->dlg_line + 1) & 3; audio_play_sfx(SFX_TALK, 0.05f); return true;
    }

    if (gs->screen == SCREEN_QUESTS) {
        for (int i = 0; i < MAX_QUESTS; ++i) {
            float ry = cy - 134.0f + (float)i * 56.0f;
            if (hit_rect(sx, sy, cx + 224.0f, ry, 44.0f, 14.0f)) { claim_quest(gs, i); return true; }
        }
        if (hit_rect(sx, sy, cx, cy + 198.0f, 64.0f, 18.0f)) { gs->screen = SCREEN_PLAYING; audio_play_sfx(SFX_CLICK, 0.0f); }
        return true;
    }

    if (gs->screen == SCREEN_COOKING) {
        for (int i = 0; i < RECIPE_COUNT; ++i) {
            float ry = cy - 122.0f + (float)i * 58.0f;
            if (hit_rect(sx, sy, cx + 228.0f, ry, 48.0f, 15.0f)) { cook_recipe(gs, i); return true; }
        }
        if (hit_rect(sx, sy, cx, cy + 190.0f, 64.0f, 18.0f)) { gs->screen = SCREEN_PLAYING; audio_play_sfx(SFX_CLICK, 0.0f); }
        return true;
    }

    /* Playing HUD hits */
    if (hit_rect(sx, sy, w - 110.0f, 120.0f, 98.0f, 66.0f)) { gs->show_map = !gs->show_map; audio_play_sfx(SFX_CLICK, 0.0f); return true; }
    if (gs->show_map) { gs->show_map = false; audio_play_sfx(SFX_CLICK, 0.0f); return true; }
    if (hit_rect(sx, sy, w - 208.0f, 28.0f, 46.0f, 17.0f)) { gs->screen = SCREEN_QUESTS; audio_play_sfx(SFX_CLICK, 0.0f); return true; }
    if (hit_rect(sx, sy, w - 310.0f, 28.0f, 46.0f, 17.0f)) { gs->screen = SCREEN_COOKING; audio_play_sfx(SFX_CLICK, 0.0f); return true; }
    if (hit_rect(sx, sy, w - 412.0f, 28.0f, 44.0f, 17.0f)) { gs->muted = !gs->muted; audio_set_muted(gs->muted); return true; }
    if (hit_rect(sx, sy, w - 516.0f, 28.0f, 44.0f, 17.0f)) { gs->rec_toggle_requested = true; return true; }
    if (hit_rect(sx, sy, w - 78.0f, h - 134.0f, 64.0f, 16.0f)) { throw_fetch_ball(gs, gs->px + gs->p_facing * 4.5f, gs->py); return true; }
    if (hit_rect(sx, sy, w - 78.0f, h - 172.0f, 64.0f, 16.0f)) { toggle_music_circle(gs); return true; }
    if (hit_rect(sx, sy, w - 78.0f, h - 210.0f, 64.0f, 16.0f)) { toggle_parade(gs); return true; }
    if (hit_rect(sx, sy, w - 78.0f, h - 248.0f, 64.0f, 16.0f)) { welcome_new_animal(gs); return true; }

    float bar_y = h - 42.0f;
    float bw = 11 * 52.0f + 10 * 6.0f;
    float sx0 = w * 0.5f - bw * 0.5f;
    if (fabsf(sy - bar_y) <= 28.0f) {
        for (int i = 0; i < CROP_COUNT; ++i) {
            float bx = sx0 + (float)i * 58.0f + 26.0f;
            if (fabsf(sx - bx) <= 25.0f) { gs->selected_crop = i; gs->tool_mode = TOOL_FARM; audio_play_sfx(SFX_CLICK, 0.0f); return true; }
        }
        if (fabsf(sx - (sx0 + 8 * 58.0f + 26.0f)) <= 25.0f) { gs->tool_mode = (gs->tool_mode == TOOL_TREAT) ? TOOL_FARM : TOOL_TREAT; audio_play_sfx(SFX_CLICK, 0.0f); return true; }
        if (fabsf(sx - (sx0 + 9 * 58.0f + 26.0f)) <= 25.0f) { gs->tool_mode = (gs->tool_mode == TOOL_BRUSH) ? TOOL_FARM : TOOL_BRUSH; audio_play_sfx(SFX_CLICK, 0.0f); return true; }
        if (fabsf(sx - (sx0 + 10 * 58.0f + 26.0f)) <= 25.0f) { gs->raining = !gs->raining; audio_play_sfx(SFX_CLICK, 0.0f); return true; }
    }
    return false;
}

/* =========================================================================
 * Full Frame Emit
 * ========================================================================= */

typedef struct SortEnt {
    float   y;
    uint8_t kind; /* 0=player,1=animal,2=npc,3=tree,4=bush,5=cottage,6=stand,7=board,8=gazebo,9=lantern,10=campfire */
    int     idx;
} SortEnt;

uint32_t emit_game_frame(SpriteGpu *out, const GameState *gs, float w, float h) {
    SpriteBuf sb = {.data = out, .count = 0};
    View v = {w, h, gs->cam_x, gs->cam_y, gs->tile_px};
    float tp = v.tile_px;

    float golden_k = (gs->day_time > 0.56f && gs->day_time < 0.80f)
                   ? sinf(((gs->day_time - 0.56f) / 0.24f) * (float)M_PI) : 0.0f;
    float night_k = (gs->day_time >= 0.72f) ? clampf((gs->day_time - 0.72f) / 0.14f, 0.0f, 1.0f)
                  : (gs->day_time < 0.12f)  ? clampf(1.0f - gs->day_time / 0.12f, 0.0f, 1.0f) : 0.0f;

    /* Seasonal meadow tones */
    Color g_even = (gs->season == SEASON_SPRING) ? rgb(146, 206, 106) :
                   (gs->season == SEASON_SUMMER) ? rgb(134, 198, 96)  :
                   (gs->season == SEASON_AUTUMN) ? rgb(174, 186, 98)  : rgb(224, 236, 246);
    Color g_odd  = (gs->season == SEASON_SPRING) ? rgb(138, 198, 98)  :
                   (gs->season == SEASON_SUMMER) ? rgb(124, 190, 88)  :
                   (gs->season == SEASON_AUTUMN) ? rgb(164, 176, 90)  : rgb(214, 228, 240);

    /* 1) Terrain tiles with organic mu_noise biome shades + water/bridges */
    int x0 = (int)floorf(to_wx(&v, -tp));
    int x1 = (int)ceilf(to_wx(&v, w + tp));
    int y0 = (int)floorf(to_wy(&v, -tp));
    int y1 = (int)ceilf(to_wy(&v, h + tp));
    for (int ty = y0; ty <= y1; ++ty) {
        for (int tx = x0; tx <= x1; ++tx) {
            float sx = to_sx(&v, (float)tx + 0.5f);
            float sy = to_sy(&v, (float)ty + 0.5f);
            Color gc = ((tx + ty) & 1) ? g_odd : g_even;
            if (tx >= 0 && tx < WORLD_W && ty >= 0 && ty < WORLD_H) {
                const Tile *t = &gs->tiles[ty][tx];
                if (gs->season != SEASON_WINTER) {
                    if (t->biome == BIOME_WOODS) gc = c_mix(gc, rgb(76, 146, 86), 0.36f);
                    else if (t->biome == BIOME_SAKURA) gc = c_mix(gc, rgb(186, 206, 134), 0.25f);
                    else if (t->biome == BIOME_FARM) gc = c_mix(gc, rgb(168, 212, 102), 0.22f);
                    else if (t->biome == BIOME_MEADOW) gc = c_mix(gc, rgb(134, 198, 126), 0.22f);
                    gc = c_mix(gc, rgb(198, 224, 132), (float)t->shade * 0.055f);
                }
                if (t->kind == TILE_WATER) {
                    float wave = sinf(gs->elapsed * 2.2f + (float)tx * 0.7f + (float)ty * 0.5f) * 0.06f;
                    Color wc = c_mix(rgb(76, 168, 212), rgb(118, 210, 236), 0.35f + wave);
                    draw_rect(&sb, sx, sy, tp * 0.52f, tp * 0.52f, wc, 0.0f, 0.0f);
                    continue;
                }
                draw_rect(&sb, sx, sy, tp * 0.52f, tp * 0.52f, gc, 0.0f, 0.0f);
                if (t->kind == TILE_BRIDGE) {
                    draw_rect(&sb, sx, sy, tp * 0.52f, tp * 0.52f, rgb(84, 178, 218), 0.0f, 0.0f);
                    draw_rect(&sb, sx, sy, tp * 0.48f, tp * 0.44f, rgb(186, 134, 86), 0.16f, 1.2f);
                } else if (t->kind == TILE_PATH) {
                    draw_rect(&sb, sx, sy, tp * 0.45f, tp * 0.43f, rgb(224, 204, 166), 0.35f, 1.0f);
                } else if (t->kind == TILE_PLAZA) {
                    draw_rect(&sb, sx, sy, tp * 0.48f, tp * 0.48f, rgb(232, 222, 198), 0.16f, 0.8f);
                } else if (t->kind == TILE_TILLED) {
                    Color soil = t->watered ? rgb(124, 80, 50) : rgb(172, 122, 78);
                    Color fur  = t->watered ? rgb(98, 60, 36) : rgb(146, 98, 60);
                    draw_rect_ex(&sb, sx, sy, tp * 0.46f, tp * 0.45f, soil, rgb(92, 58, 36), 0.0f, 0.24f, 1.4f);
                    draw_rect(&sb, sx, sy - tp * 0.18f, tp * 0.34f, tp * 0.042f, fur, 0.6f, 0.0f);
                    draw_rect(&sb, sx, sy,             tp * 0.34f, tp * 0.042f, fur, 0.6f, 0.0f);
                    draw_rect(&sb, sx, sy + tp * 0.18f, tp * 0.34f, tp * 0.042f, fur, 0.6f, 0.0f);
                }
            } else {
                draw_rect(&sb, sx, sy, tp * 0.52f, tp * 0.52f, gc, 0.0f, 0.0f);
            }
        }
    }

    /* 2) Shimmering highlight bands & Cozy Picnic Blanket */
    float px = to_sx(&v, LM_LAKE_X), py = to_sy(&v, LM_LAKE_Y);
    if (px > -tp * 10.0f && px < w + tp * 10.0f && py > -tp * 8.0f && py < h + tp * 8.0f) {
        for (int i = 0; i < 8; ++i) {
            float smx = px + sinf(gs->elapsed * 1.0f + (float)i * 1.4f) * tp * 3.8f;
            float smy = py + ((float)i - 3.5f) * tp * 0.9f;
            draw_rect(&sb, smx, smy, tp * 0.32f, tp * 0.045f, rgba(232, 250, 255, 0.45f), 0.9f, 0.0f);
        }
    }
    float pnx = to_sx(&v, LM_PICNIC_X), pny = to_sy(&v, LM_PICNIC_Y);
    if (pnx > -tp * 4.0f && pnx < w + tp * 4.0f && pny > -tp * 4.0f && pny < h + tp * 4.0f) {
        draw_rect_ex(&sb, pnx, pny, tp * 1.4f, tp * 1.0f, rgb(246, 152, 156), rgb(198, 92, 98), 0.0f, 0.14f, 1.6f);
        draw_rect(&sb, pnx, pny, tp * 1.32f, tp * 0.22f, rgb(255, 248, 242), 0.0f, 0.0f);
        draw_rect(&sb, pnx, pny, tp * 0.26f, tp * 0.94f, rgb(255, 248, 242), 0.0f, 0.0f);
        draw_circ(&sb, pnx - tp * 0.45f, pny - tp * 0.18f, tp * 0.22f, tp * 0.18f, rgb(252, 232, 182), 1.3f);
        draw_circ(&sb, pnx + tp * 0.42f, pny + tp * 0.16f, tp * 0.14f, tp * 0.14f, rgb(238, 72, 86), 1.2f);
    }

    /* 3) Wildflowers & Lily pads */
    for (int i = 0; i < gs->decor_count; ++i) {
        const DecorItem *d = &gs->decor[i];
        float sx = to_sx(&v, d->x), sy = to_sy(&v, d->y);
        if (sx < -tp || sx > w + tp || sy < -tp || sy > h + tp) continue;
        if (d->kind == 2 && gs->season != SEASON_WINTER) {
            float sway = sinf(gs->elapsed * 2.0f + d->phase) * tp * 0.02f;
            float s = tp * 0.075f * d->scale;
            Color fc = (d->sub == 0) ? rgb(255, 248, 232) : (d->sub == 1) ? rgb(255, 222, 86) :
                       (d->sub == 2) ? rgb(255, 166, 198) : rgb(198, 168, 248);
            draw_circ(&sb, sx + sway, sy, s * 1.25f, s * 1.15f, fc, 0.9f);
            draw_circ(&sb, sx + sway, sy, s * 0.48f, s * 0.48f, rgb(255, 194, 54), 0.0f);
        } else if (d->kind == 3) {
            draw_circ(&sb, sx, sy, tp * 0.28f * d->scale, tp * 0.20f * d->scale, rgb(92, 178, 88), 1.3f);
            if (d->sub == 0) draw_circ(&sb, sx + tp * 0.05f, sy - tp * 0.03f, tp * 0.09f, tp * 0.08f, rgb(255, 174, 204), 1.0f);
        }
    }

    /* 4) Wishing Fountain */
    draw_fountain(&sb, &v, gs->elapsed);

    /* 5) Target tile highlight */
    if (gs->screen == SCREEN_PLAYING && gs->target_tx >= 0 && gs->target_tx < WORLD_W &&
        gs->target_ty >= 0 && gs->target_ty < WORLD_H) {
        const Tile *tt = &gs->tiles[gs->target_ty][gs->target_tx];
        if (tt->kind == TILE_TILLED || (tt->kind == TILE_GRASS && can_farm_tile(gs, gs->target_tx, gs->target_ty))) {
            draw_rect_ex(&sb, to_sx(&v, (float)gs->target_tx + 0.5f), to_sy(&v, (float)gs->target_ty + 0.5f),
                         tp * 0.46f, tp * 0.46f, rgba(255, 248, 210, 0.16f), rgba(255, 236, 128, 0.85f), 0.0f, 0.24f, 2.4f);
        }
    }

    /* 6) Crops (viewport-culled) */
    int cx0 = x0 < 0 ? 0 : x0, cx1 = x1 >= WORLD_W ? WORLD_W - 1 : x1;
    int cy0 = y0 < 0 ? 0 : y0, cy1 = y1 >= WORLD_H ? WORLD_H - 1 : y1;
    for (int ty = cy0; ty <= cy1; ++ty) {
        for (int tx = cx0; tx <= cx1; ++tx) {
            const Tile *t = &gs->tiles[ty][tx];
            if (t->kind == TILE_TILLED && t->has_crop) {
                float sx = to_sx(&v, (float)tx + 0.5f), sy = to_sy(&v, (float)ty + 0.5f);
                draw_crop(&sb, sx, sy, tp, t->crop_type, t->stage, t->pop, gs->elapsed);
            }
        }
    }

    /* 7) Y-sorted layer (strictly viewport-culled for 60 FPS across 96x64!) */
    SortEnt ents[MAX_ANIMALS + MAX_NPCS + MAX_DECOR + 16];
    int nent = 0;
    float vw0 = (float)x0 - 3.5f, vw1 = (float)x1 + 3.5f;
    float vh0 = (float)y0 - 3.5f, vh1 = (float)y1 + 4.5f;
    ents[nent++] = (SortEnt){gs->py, 0, 0};
    if (LM_COTTAGE_X >= vw0 && LM_COTTAGE_X <= vw1 && LM_COTTAGE_Y >= vh0 && LM_COTTAGE_Y <= vh1)
        ents[nent++] = (SortEnt){LM_COTTAGE_Y + 1.35f, 5, 0};
    if (LM_STAND_X >= vw0 && LM_STAND_X <= vw1 && LM_STAND_Y >= vh0 && LM_STAND_Y <= vh1)
        ents[nent++] = (SortEnt){LM_STAND_Y + 0.8f, 6, 0};
    if (LM_BOARD_X >= vw0 && LM_BOARD_X <= vw1 && LM_BOARD_Y >= vh0 && LM_BOARD_Y <= vh1)
        ents[nent++] = (SortEnt){LM_BOARD_Y + 0.55f, 7, 0};
    if (LM_GAZEBO_X >= vw0 && LM_GAZEBO_X <= vw1 && LM_GAZEBO_Y >= vh0 && LM_GAZEBO_Y <= vh1)
        ents[nent++] = (SortEnt){LM_GAZEBO_Y + 0.3f, 8, 0};
    if (LM_CAMP_X >= vw0 && LM_CAMP_X <= vw1 && LM_CAMP_Y >= vh0 && LM_CAMP_Y <= vh1)
        ents[nent++] = (SortEnt){LM_CAMP_Y + 0.1f, 10, 0};
    for (int i = 0; i < gs->animal_count; ++i) {
        if (!gs->animals[i].active) continue;
        float ax = gs->animals[i].x, ay = gs->animals[i].y;
        if (ax >= vw0 && ax <= vw1 && ay >= vh0 && ay <= vh1)
            ents[nent++] = (SortEnt){ay, 1, i};
    }
    for (int i = 0; i < MAX_NPCS; ++i) {
        float nx = gs->npcs[i].x, ny = gs->npcs[i].y;
        if (nx >= vw0 && nx <= vw1 && ny >= vh0 && ny <= vh1)
            ents[nent++] = (SortEnt){ny, 2, i};
    }
    for (int i = 0; i < gs->decor_count; ++i) {
        float dx = gs->decor[i].x, dy = gs->decor[i].y;
        if (dx < vw0 || dx > vw1 || dy < vh0 || dy > vh1) continue;
        uint8_t k = gs->decor[i].kind;
        if (k == 0 || k == 5) ents[nent++] = (SortEnt){dy, 3, i};
        else if (k == 1) ents[nent++] = (SortEnt){dy, 4, i};
        else if (k == 4) ents[nent++] = (SortEnt){dy, 9, i};
    }
    for (int i = 1; i < nent; ++i) {
        SortEnt key = ents[i]; int j = i - 1;
        while (j >= 0 && ents[j].y > key.y) { ents[j + 1] = ents[j]; j--; }
        ents[j + 1] = key;
    }

    bool claimable = false;
    for (int i = 0; i < MAX_QUESTS; ++i) if (gs->quests[i].completed && !gs->quests[i].claimed) { claimable = true; break; }

    for (int i = 0; i < nent; ++i) {
        SortEnt e = ents[i];
        switch (e.kind) {
        case 0: draw_player(&sb, &v, gs); break;
        case 1: draw_animal(&sb, &v, &gs->animals[e.idx], gs->elapsed, e.idx == gs->hover_animal, gs->music_active); break;
        case 2: draw_npc(&sb, &v, &gs->npcs[e.idx], gs->elapsed, e.idx == gs->hover_npc); break;
        case 3: draw_tree(&sb, &v, &gs->decor[e.idx], gs->season, gs->elapsed); break;
        case 4: {
            const DecorItem *d = &gs->decor[e.idx];
            float bx = to_sx(&v, d->x), by = to_sy(&v, d->y), s = tp * d->scale;
            draw_circ(&sb, bx, by + s * 0.12f, s * 0.42f, s * 0.16f, kShadow, 0.0f);
            draw_circ(&sb, bx - s * 0.18f, by, s * 0.24f, s * 0.20f, rgb(86, 168, 82), 1.4f);
            draw_circ(&sb, bx + s * 0.18f, by, s * 0.24f, s * 0.20f, rgb(86, 168, 82), 1.4f);
            draw_circ(&sb, bx, by - s * 0.10f, s * 0.26f, s * 0.22f, rgb(104, 186, 92), 1.4f);
            if (d->sub == 0) {
                draw_circ(&sb, bx - s * 0.12f, by - s * 0.08f, s * 0.055f, s * 0.055f, rgb(246, 102, 128), 0.9f);
                draw_circ(&sb, bx + s * 0.14f, by - s * 0.04f, s * 0.055f, s * 0.055f, rgb(246, 102, 128), 0.9f);
            }
            break;
        }
        case 5: draw_cottage(&sb, &v, night_k, gs->elapsed); break;
        case 6: draw_stand(&sb, &v); break;
        case 7: draw_quest_board(&sb, &v, claimable); break;
        case 8: draw_gazebo(&sb, &v, gs->elapsed, gs->music_active); break;
        case 9: {
            const DecorItem *d = &gs->decor[e.idx];
            float lx = to_sx(&v, d->x), ly = to_sy(&v, d->y);
            draw_rect(&sb, lx, ly, tp * 0.06f, tp * 0.34f, rgb(116, 82, 56), 0.3f, 1.2f);
            draw_glow(&sb, lx, ly - tp * 0.32f, tp * 1.1f, tp * 1.1f, rgba(255, 212, 108, 0.18f + night_k * 0.55f), 0.95f);
            draw_circ(&sb, lx, ly - tp * 0.32f, tp * 0.12f, tp * 0.14f, c_mix(rgb(252, 238, 178), rgb(255, 214, 92), night_k), 1.3f);
            break;
        }
        case 10: draw_campfire(&sb, &v, gs->elapsed, night_k); break;
        }
    }

    /* Fetch ball! */
    if (gs->ball.active) {
        float bx = to_sx(&v, gs->ball.x), by = to_sy(&v, gs->ball.y);
        draw_circ(&sb, bx, by + tp * 0.08f, tp * 0.14f, tp * 0.06f, kShadow, 0.0f);
        draw_circ(&sb, bx, by - gs->ball.z * tp * 0.5f, tp * 0.13f, tp * 0.13f, rgb(246, 92, 96), 1.4f);
        draw_circ(&sb, bx - tp * 0.04f, by - gs->ball.z * tp * 0.5f - tp * 0.04f, tp * 0.04f, tp * 0.04f, rgb(255, 224, 198), 0.0f);
    }

    /* Butterflies */
    for (int i = 0; i < MAX_FLIES; ++i) {
        const Butterfly *b = &gs->flies[i];
        float bx = to_sx(&v, b->x), by = to_sy(&v, b->y) + sinf(b->phase * 0.5f) * tp * 0.06f;
        float flap = 0.4f + 0.6f * fabsf(sinf(b->phase));
        draw_circ_ex(&sb, bx - tp * 0.06f * flap, by, tp * 0.07f * flap, tp * 0.085f, b->col, kInk, -0.3f, 0.8f);
        draw_circ_ex(&sb, bx + tp * 0.06f * flap, by, tp * 0.07f * flap, tp * 0.085f, b->col, kInk,  0.3f, 0.8f);
    }

    /* Particles */
    for (int i = 0; i < MAX_PARTICLES; ++i) {
        const Particle *p = &gs->parts[i];
        if (!p->active) continue;
        float a = clampf(p->life / p->max_life, 0.0f, 1.0f);
        Color c = p->col; c.a *= a;
        float sx = to_sx(&v, p->x), sy = to_sy(&v, p->y), sz = p->size * tp;
        switch (p->kind) {
        case PART_HEART:  draw_heart(&sb, sx, sy, sz, c, 1.1f * a); break;
        case PART_SPARK:  draw_star(&sb, sx, sy, sz * (0.5f + 0.5f * a), p->rot, c); break;
        case PART_DROP:   draw_leaf(&sb, sx, sy, sz * 0.55f, sz * 1.1f, c, 0.24f, 0.0f); break;
        case PART_LEAF:   draw_leaf(&sb, sx, sy, sz * 0.65f, sz * 1.1f, c, p->rot, 0.8f); break;
        case PART_PETAL:  draw_circ_ex(&sb, sx, sy, sz, sz * 0.65f, c, kNoOut, p->rot + gs->elapsed, 0.0f); break;
        case PART_SMOKE:  draw_circ(&sb, sx, sy, sz, sz * 0.9f, c, 0.0f); break;
        case PART_COIN:   draw_circ(&sb, sx, sy, sz, sz, c, 1.4f * a); break;
        case PART_DIRT:   draw_circ(&sb, sx, sy, sz, sz * 0.85f, c, 0.0f); break;
        case PART_RIPPLE: draw_ring(&sb, sx, sy, sz, sz * 0.62f, c, 0.14f); break;
        case PART_BUBBLE: draw_ring(&sb, sx, sy, sz, sz, c, 0.25f); break;
        case PART_NOTE:
            draw_circ_ex(&sb, sx - sz * 0.18f, sy + sz * 0.28f, sz * 0.34f, sz * 0.25f, c, kInk, -0.35f, 0.9f * a);
            draw_rect(&sb, sx + sz * 0.10f, sy - sz * 0.16f, sz * 0.08f, sz * 0.45f, c, 0.4f, 0.7f * a);
            draw_leaf(&sb, sx + sz * 0.30f, sy - sz * 0.46f, sz * 0.16f, sz * 0.26f, c, 1.0f, 0.6f * a);
            break;
        case PART_ZZZ:    draw_text_c(&sb, sx, sy, clampf(sz * 0.18f, 1.5f, 2.2f), "z", c); break;
        }
    }

    /* Atmosphere overlays */
    if (gs->raining) draw_rect(&sb, w * 0.5f, h * 0.5f, w * 0.55f, h * 0.55f, rgba(84, 118, 152, 0.14f), 0.0f, 0.0f);
    if (golden_k > 0.01f) draw_rect(&sb, w * 0.5f, h * 0.5f, w * 0.55f, h * 0.55f, rgba(255, 168, 72, golden_k * 0.14f), 0.0f, 0.0f);
    if (night_k > 0.01f) {
        draw_rect(&sb, w * 0.5f, h * 0.5f, w * 0.55f, h * 0.55f, rgba(28, 38, 86, night_k * 0.32f), 0.0f, 0.0f);
        for (int i = 0; i < 20; ++i) {
            float fx = to_sx(&v, gs->cam_x - 12.0f + (float)((i * 41) % 24) + sinf(gs->elapsed * 0.7f + (float)i) * 0.9f);
            float fy = to_sy(&v, gs->cam_y - 7.0f  + (float)((i * 29) % 14) + cosf(gs->elapsed * 0.9f + (float)i * 1.4f) * 0.6f);
            float pulse = 0.5f + 0.5f * sinf(gs->elapsed * 3.5f + (float)i * 2.1f);
            draw_glow(&sb, fx, fy, 18.0f * pulse, 18.0f * pulse, rgba(255, 240, 128, night_k * 0.72f * pulse), 0.95f);
            draw_circ(&sb, fx, fy, 2.5f, 2.5f, rgba(255, 252, 200, night_k * pulse), 0.0f);
        }
    }

    /* Screens & HUD */
    if (gs->screen == SCREEN_TITLE) {
        draw_title(&sb, gs, w, h);
    } else if (gs->screen == SCREEN_CONTROLS) {
        draw_controls(&sb, w, h);
    } else {
        draw_hud(&sb, gs, w, h);
        draw_minimap(&sb, gs, w, h, gs->show_map);
        if (gs->screen == SCREEN_DIALOGUE) draw_dialogue(&sb, gs, w, h);
        else if (gs->screen == SCREEN_QUESTS) draw_quests_panel(&sb, gs, w, h);
        else if (gs->screen == SCREEN_COOKING) draw_cooking_panel(&sb, gs, w, h);
        else if (gs->screen == SCREEN_PAUSE) draw_pause(&sb, gs, w, h);
    }

    return sb.count;
}
