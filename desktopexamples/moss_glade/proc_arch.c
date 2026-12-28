#include "game.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ----------------------------------------------------------------------- */
/* Small deterministic hash & mesh builder helpers                         */
/* ----------------------------------------------------------------------- */

static uint32_t hash_u32(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

static float hash_f(uint32_t x) {
    return (float)(hash_u32(x) & 0xFFFFFFu) / (float)0x1000000u;
}

static float clampf(float v, float a, float b) {
    return v < a ? a : (v > b ? b : v);
}

static float lerpf(float a, float b, float t) {
    return a + (b - a) * t;
}

typedef struct MeshBuf {
    MgVertex *v;
    uint32_t *i;
    uint32_t  vc, max_v;
    uint32_t  ic, max_i;
    MgAttach *att;
    int       ac, max_a;
} MeshBuf;

static uint32_t mb_vert(MeshBuf *m, float x, float y, float z,
                        float nx, float ny, float nz,
                        float h_local, float ao,
                        const float col[3], float tag) {
    if (m->vc >= m->max_v) return m->max_v - 1;
    uint32_t id = m->vc++;
    MgVertex *vx = &m->v[id];
    vx->pos[0] = x; vx->pos[1] = y; vx->pos[2] = z;
    float l = sqrtf(nx * nx + ny * ny + nz * nz);
    if (l > 1e-6f) { nx /= l; ny /= l; nz /= l; } else { nx = 0; ny = 1; nz = 0; }
    vx->normal[0] = nx; vx->normal[1] = ny; vx->normal[2] = nz;
    vx->uv[0] = h_local;
    vx->uv[1] = ao;
    vx->color[0] = col[0]; vx->color[1] = col[1]; vx->color[2] = col[2];
    vx->color[3] = tag;
    return id;
}

static void mb_tri(MeshBuf *m, uint32_t a, uint32_t b, uint32_t c) {
    if (m->ic + 3 > m->max_i) return;
    m->i[m->ic++] = a;
    m->i[m->ic++] = b;
    m->i[m->ic++] = c;
}

/* Flat-shaded quad (CCW winding facing normal of (p1-p0) x (p2-p0)) */
static void mb_quad(MeshBuf *m,
                    const float p0[3], const float p1[3],
                    const float p2[3], const float p3[3],
                    const float h[4], const float ao[4],
                    const float col[3], float tag) {
    float ux = p1[0] - p0[0], uy = p1[1] - p0[1], uz = p1[2] - p0[2];
    float vx = p2[0] - p0[0], vy = p2[1] - p0[1], vz = p2[2] - p0[2];
    float nx = uy * vz - uz * vy;
    float ny = uz * vx - ux * vz;
    float nz = ux * vy - uy * vx;
    uint32_t a = mb_vert(m, p0[0], p0[1], p0[2], nx, ny, nz, h[0], ao[0], col, tag);
    uint32_t b = mb_vert(m, p1[0], p1[1], p1[2], nx, ny, nz, h[1], ao[1], col, tag);
    uint32_t c = mb_vert(m, p2[0], p2[1], p2[2], nx, ny, nz, h[2], ao[2], col, tag);
    uint32_t d = mb_vert(m, p3[0], p3[1], p3[2], nx, ny, nz, h[3], ao[3], col, tag);
    mb_tri(m, a, b, c);
    mb_tri(m, a, c, d);
}

static void mb_quad_n(MeshBuf *m,
                      const float p0[3], const float p1[3],
                      const float p2[3], const float p3[3],
                      const float n0[3], const float n1[3],
                      const float n2[3], const float n3[3],
                      const float h[4], const float ao[4],
                      const float col[3], float tag) {
    uint32_t a = mb_vert(m, p0[0], p0[1], p0[2], n0[0], n0[1], n0[2], h[0], ao[0], col, tag);
    uint32_t b = mb_vert(m, p1[0], p1[1], p1[2], n1[0], n1[1], n1[2], h[1], ao[1], col, tag);
    uint32_t c = mb_vert(m, p2[0], p2[1], p2[2], n2[0], n2[1], n2[2], h[2], ao[2], col, tag);
    uint32_t d = mb_vert(m, p3[0], p3[1], p3[2], n3[0], n3[1], n3[2], h[3], ao[3], col, tag);
    mb_tri(m, a, b, c);
    mb_tri(m, a, c, d);
}

static void mb_box_rot(MeshBuf *m, float cx, float cy0, float cz,
                       float sx, float sy, float sz, float yaw,
                       float h_base, float ao_bot, float ao_top,
                       const float col[3], float tag) {
    float c = cosf(yaw), s = sinf(yaw);
    float hx = sx * 0.5f, hz = sz * 0.5f;
    float p[8][3];
    static const float lx[8] = {-1, 1, 1, -1, -1, 1, 1, -1};
    static const float lz[8] = { 1, 1,-1, -1,  1, 1,-1, -1};
    static const float ly[8] = { 0, 0, 0,  0,  1, 1, 1,  1};
    for (int k = 0; k < 8; ++k) {
        float x = lx[k] * hx, z = lz[k] * hz;
        p[k][0] = cx + x * c + z * s;
        p[k][1] = cy0 + ly[k] * sy;
        p[k][2] = cz - x * s + z * c;
    }
    float hb[4] = {h_base, h_base, h_base + sy, h_base + sy};
    float ht[4] = {h_base + sy, h_base + sy, h_base + sy, h_base + sy};
    float aob[4] = {ao_bot, ao_bot, ao_top, ao_top};
    float aot[4] = {ao_top, ao_top, ao_top, ao_top};
    /* +Z front, +X right, -Z back, -X left, +Y top, -Y bottom */
    mb_quad(m, p[0], p[1], p[5], p[4], hb, aob, col, tag);
    mb_quad(m, p[1], p[2], p[6], p[5], hb, aob, col, tag);
    mb_quad(m, p[2], p[3], p[7], p[6], hb, aob, col, tag);
    mb_quad(m, p[3], p[0], p[4], p[7], hb, aob, col, tag);
    mb_quad(m, p[4], p[5], p[6], p[7], ht, aot, col, tag);
    mb_quad(m, p[3], p[2], p[1], p[0], hb, aob, col, tag);
}

static void mb_cyl(MeshBuf *m, float cx, float cy0, float cz,
                   float r0, float r1, float h, int segs,
                   float h_base, float ao0, float ao1,
                   const float col[3], float tag, bool cap_top) {
    float step = 2.0f * MG_PI / (float)segs;
    for (int k = 0; k < segs; ++k) {
        float a0 = (float)k * step;
        float a1 = (float)(k + 1) * step;
        float c0 = cosf(a0), s0 = sinf(a0);
        float c1 = cosf(a1), s1 = sinf(a1);
        float p0[3] = {cx + c0 * r0, cy0,     cz + s0 * r0};
        float p1[3] = {cx + c1 * r0, cy0,     cz + s1 * r0};
        float p2[3] = {cx + c1 * r1, cy0 + h, cz + s1 * r1};
        float p3[3] = {cx + c0 * r1, cy0 + h, cz + s0 * r1};
        float ny = (r0 - r1) / fmaxf(h, 0.01f);
        float n0[3] = {c0, ny, s0};
        float n1[3] = {c1, ny, s1};
        float hs[4] = {h_base, h_base, h_base + h, h_base + h};
        float aos[4] = {ao0, ao0, ao1, ao1};
        /* CCW outward facing around +Y: p0 -> p3 -> p2 -> p1 */
        mb_quad_n(m, p0, p3, p2, p1, n0, n0, n1, n1, hs, aos, col, tag);
        if (cap_top && r1 > 0.005f) {
            uint32_t vc = mb_vert(m, cx, cy0 + h, cz, 0, 1, 0, h_base + h, ao1, col, tag);
            uint32_t va = mb_vert(m, p3[0], p3[1], p3[2], 0, 1, 0, h_base + h, ao1, col, tag);
            uint32_t vb = mb_vert(m, p2[0], p2[1], p2[2], 0, 1, 0, h_base + h, ao1, col, tag);
            mb_tri(m, vc, vb, va);
        }
    }
}

static void mb_cone_roof(MeshBuf *m, float cx, float cy0, float cz,
                         float r_base, float h, int segs,
                         const float col[3], float tag) {
    float step = 2.0f * MG_PI / (float)segs;
    float eave_r = r_base;
    /* Subtle witch-hat concave flare (2 rings for silhouette magic!) */
    float r_mid = r_base * 0.44f;
    float y_mid = cy0 + h * 0.42f;
    float y_tip = cy0 + h;
    for (int k = 0; k < segs; ++k) {
        float a0 = (float)k * step;
        float a1 = (float)(k + 1) * step;
        float c0 = cosf(a0), s0 = sinf(a0);
        float c1 = cosf(a1), s1 = sinf(a1);
        float p0[3] = {cx + c0 * eave_r, cy0,   cz + s0 * eave_r};
        float p1[3] = {cx + c1 * eave_r, cy0,   cz + s1 * eave_r};
        float m0[3] = {cx + c0 * r_mid,  y_mid, cz + s0 * r_mid};
        float m1[3] = {cx + c1 * r_mid,  y_mid, cz + s1 * r_mid};
        float hs1[4] = {1.5f, 1.5f, 2.0f, 2.0f};
        float ao1[4] = {0.72f, 0.72f, 0.96f, 0.96f};
        mb_quad(m, p0, m0, m1, p1, hs1, ao1, col, tag);

        /* Underside soffit so looking up under eaves looks rich */
        float q0[3] = {cx + c0 * (eave_r * 0.72f), cy0, cz + s0 * (eave_r * 0.72f)};
        float q1[3] = {cx + c1 * (eave_r * 0.72f), cy0, cz + s1 * (eave_r * 0.72f)};
        float soff_col[3] = {col[0] * 0.45f, col[1] * 0.42f, col[2] * 0.40f};
        float hso[4] = {1.0f, 1.0f, 1.0f, 1.0f};
        float aoso[4] = {0.42f, 0.42f, 0.55f, 0.55f};
        mb_quad(m, q0, q1, p1, p0, hso, aoso, soff_col, TAG_SOLID);

        /* Upper cone to tip */
        float nx = (c0 + c1) * 0.5f, nz = (s0 + s1) * 0.5f;
        float ny = 0.48f;
        uint32_t vt = mb_vert(m, cx, y_tip, cz, nx, ny, nz, 3.0f, 1.0f, col, tag);
        uint32_t va = mb_vert(m, m0[0], m0[1], m0[2], c0, ny, s0, 2.0f, 0.95f, col, tag);
        uint32_t vb = mb_vert(m, m1[0], m1[1], m1[2], c1, ny, s1, 2.0f, 0.95f, col, tag);
        mb_tri(m, va, vt, vb);
    }
}

static void mb_attach(MeshBuf *m, uint8_t mesh_id, float x, float y, float z,
                      float yaw, float scale, const float tint[3],
                      float emissive, float sway, float alpha) {
    if (!m->att || m->ac >= m->max_a) return;
    MgAttach *a = &m->att[m->ac++];
    a->mesh_id = mesh_id;
    a->x = x; a->y = y; a->z = z;
    a->yaw = yaw; a->scale = scale;
    a->tint[0] = tint[0]; a->tint[1] = tint[1]; a->tint[2] = tint[2];
    a->emissive = emissive;
    a->sway = sway;
    a->alpha = alpha;
}

static void mb_vine_clump(MeshBuf *m, float cx, float cy, float cz,
                          float nx, float nz, float scale, uint32_t seed) {
    static const float leaf_cols[3][3] = {
        {0.05f, 0.21f, 0.04f},
        {0.09f, 0.30f, 0.06f},
        {0.14f, 0.36f, 0.07f}
    };
    float yaw = atan2f(nx, nz);
    for (int k = 0; k < 3; ++k) {
        const float *c = leaf_cols[(seed + (uint32_t)k) % 3u];
        float ox = (k == 0) ? 0.0f : ((k == 1 ? -1.0f : 1.0f) * 0.14f * scale);
        float oy = (k == 0) ? 0.14f * scale : ((k == 1 ? -0.04f : 0.02f) * scale);
        float sx = (k == 0 ? 0.28f : 0.22f) * scale;
        float sy = (k == 0 ? 0.22f : 0.17f) * scale;
        float tx = -nz, tz = nx;
        mb_box_rot(m, cx + nx * 0.05f + tx * ox, cy + oy, cz + nz * 0.05f + tz * ox,
                   sx, sy, 0.12f * scale, yaw + (float)(k - 1) * 0.25f,
                   0.3f, 0.65f, 0.96f, c, TAG_FOLIAGE);
    }
}

/* ----------------------------------------------------------------------- */
/* Terrain & water mesh builder                                            */
/* ----------------------------------------------------------------------- */

static void build_terrain_mesh(const MgGame *g, MeshBuf *m,
                               uint32_t *out_terr_ic,
                               uint32_t *out_water_ifirst,
                               uint32_t *out_water_ic) {
    const int N = MG_TERR_RES;
    const float size = MG_WORLD_RADIUS * 2.0f;
    const float step = size / (float)(N - 1);
    const float wl = mg_water_level();

    uint32_t base_v = m->vc;
    for (int j = 0; j < N; ++j) {
        for (int i = 0; i < N; ++i) {
            float x = -MG_WORLD_RADIUS + (float)i * step;
            float z = -MG_WORLD_RADIUS + (float)j * step;
            float h = g->terr_h[j * N + i];
            float p = g->terr_path[j * N + i];
            float wd = fmaxf(wl - h, 0.0f);

            /* Smooth finite-difference normal */
            float hl = g->terr_h[j * N + (i > 0 ? i - 1 : i)];
            float hr = g->terr_h[j * N + (i < N - 1 ? i + 1 : i)];
            float hd = g->terr_h[(j > 0 ? j - 1 : j) * N + i];
            float hu = g->terr_h[(j < N - 1 ? j + 1 : j) * N + i];
            float nx = (hl - hr) / (2.0f * step);
            float nz = (hd - hu) / (2.0f * step);
            float ny = 1.0f;

            /* Painterly lush meadow grass palette (linear RGB) */
            float n1 = sinf(x * 0.27f + z * 0.19f) * 0.5f + 0.5f;
            float n2 = cosf(x * 0.51f - z * 0.43f) * 0.5f + 0.5f;
            float meadow = n1 * 0.6f + n2 * 0.4f;
            float col[3] = {
                lerpf(0.06f, 0.14f, meadow),
                lerpf(0.18f, 0.30f, meadow),
                lerpf(0.03f, 0.05f, meadow)
            };

            /* Sun-kissed hilltop warm yellow-green tint */
            float hill = clampf((h - 0.8f) * 0.28f, 0.0f, 1.0f);
            col[0] = lerpf(col[0], 0.22f, hill * 0.50f);
            col[1] = lerpf(col[1], 0.32f, hill * 0.40f);
            col[2] = lerpf(col[2], 0.04f, hill * 0.40f);

            /* Rocky cliff slope blend */
            float slope = 1.0f - clampf(ny / sqrtf(nx * nx + ny * ny + nz * nz), 0.0f, 1.0f);
            float rock_t = clampf((slope - 0.12f) * 4.5f, 0.0f, 1.0f);
            float rdist = sqrtf(x * x + z * z);
            if (rdist > MG_WORLD_RADIUS - 2.6f) {
                rock_t = fmaxf(rock_t, clampf((rdist - (MG_WORLD_RADIUS - 2.6f)) / 2.2f, 0.0f, 1.0f));
            }
            col[0] = lerpf(col[0], 0.24f, rock_t);
            col[1] = lerpf(col[1], 0.22f, rock_t);
            col[2] = lerpf(col[2], 0.19f, rock_t);

            /* Warm sandy/pebble riverbed near/under brook */
            if (wd > -0.18f) {
                float bank = clampf((0.18f + wd) * 2.2f, 0.0f, 1.0f);
                col[0] = lerpf(col[0], 0.32f, bank * 0.72f);
                col[1] = lerpf(col[1], 0.26f, bank * 0.72f);
                col[2] = lerpf(col[2], 0.15f, bank * 0.72f);
            }

            /* Cobblestone garden path blend */
            float tag = (rock_t > 0.55f) ? TAG_STONE : TAG_FOLIAGE;
            if (p > 0.04f && wd < 0.06f) {
                float pt = clampf(p * 1.15f, 0.0f, 1.0f);
                float cob = 0.88f + 0.20f * sinf(x * 3.8f) * cosf(z * 3.6f);
                col[0] = lerpf(col[0], 0.44f * cob, pt);
                col[1] = lerpf(col[1], 0.38f * cob, pt);
                col[2] = lerpf(col[2], 0.28f * cob, pt);
                if (pt > 0.45f) tag = TAG_STONE;
            }

            /* Soft AO darkening in hollows & near brook bed + gentle contact AO under buildings */
            float ao = clampf(1.0f - slope * 0.45f - wd * 0.32f, 0.45f, 1.0f);
            for (int c = 0; c < g->cottage_count; ++c) {
                const MgCottage *ct = &g->cottages[c];
                if (!ct->alive) continue;
                float dx = fabsf(x - ct->x) - ct->w * 0.5f;
                float dz = fabsf(z - ct->z) - ct->d * 0.5f;
                float d2 = fmaxf(dx, 0.0f) * fmaxf(dx, 0.0f) + fmaxf(dz, 0.0f) * fmaxf(dz, 0.0f);
                if (d2 < 1.6f) ao *= lerpf(0.68f, 1.0f, sqrtf(d2) / 1.26f);
            }
            for (int tw = 0; tw < g->tower_count; ++tw) {
                const MgTower *t = &g->towers[tw];
                if (!t->alive) continue;
                float d = sqrtf((x - t->x) * (x - t->x) + (z - t->z) * (z - t->z)) - t->radius;
                if (d < 1.2f) ao *= lerpf(0.66f, 1.0f, clampf(d / 1.2f, 0.0f, 1.0f));
            }

            mb_vert(m, x, h, z, nx, ny, nz, 1.5f, ao, col, tag);
        }
    }

    for (int j = 0; j < N - 1; ++j) {
        for (int i = 0; i < N - 1; ++i) {
            uint32_t a = base_v + (uint32_t)(j * N + i);
            uint32_t b = base_v + (uint32_t)(j * N + i + 1);
            uint32_t c = base_v + (uint32_t)((j + 1) * N + i + 1);
            uint32_t d = base_v + (uint32_t)((j + 1) * N + i);
            /* CCW facing +Y */
            mb_tri(m, a, d, c);
            mb_tri(m, a, c, b);
        }
    }

    /* Outer floating diorama cliff skirt around edges so it feels like a handcrafted storybook world */
    const float skirt_y = -6.0f;
    const float cliff_col[3] = {0.42f, 0.37f, 0.31f};
    for (int i = 0; i < N - 1; ++i) {
        /* North edge (j=0), South (j=N-1), West (i=0), East (i=N-1) */
        int pairs[4][4] = {
            {0, i, 0, i + 1},
            {N - 1, i + 1, N - 1, i},
            {i + 1, 0, i, 0},
            {i, N - 1, i + 1, N - 1}
        };
        for (int e = 0; e < 4; ++e) {
            int j0 = pairs[e][0], i0 = pairs[e][1];
            int j1 = pairs[e][2], i1 = pairs[e][3];
            float x0 = -MG_WORLD_RADIUS + (float)i0 * step, z0 = -MG_WORLD_RADIUS + (float)j0 * step;
            float x1 = -MG_WORLD_RADIUS + (float)i1 * step, z1 = -MG_WORLD_RADIUS + (float)j1 * step;
            float y0 = g->terr_h[j0 * N + i0], y1 = g->terr_h[j1 * N + i1];
            float p0[3] = {x0, y0, z0}, p1[3] = {x1, y1, z1};
            float p2[3] = {x1, skirt_y, z1}, p3[3] = {x0, skirt_y, z0};
            float hs[4] = {1.0f, 1.0f, 0.0f, 0.0f};
            float aos[4] = {0.82f, 0.82f, 0.35f, 0.35f};
            mb_quad(m, p0, p1, p2, p3, hs, aos, cliff_col, TAG_STONE);
        }
    }

    *out_terr_ic = m->ic;

    /* Brook water sheet */
    *out_water_ifirst = m->ic;
    const float w_col[3] = {0.20f, 0.56f, 0.62f};
    uint32_t wb = m->vc;
    for (int j = 0; j < N; ++j) {
        for (int i = 0; i < N; ++i) {
            float x = -MG_WORLD_RADIUS + (float)i * step;
            float z = -MG_WORLD_RADIUS + (float)j * step;
            float h = g->terr_h[j * N + i];
            float wd = wl - h;
            /* uv.x stores shoreline foam mask (1 near shore, 0 deep) */
            float foam = clampf(1.0f - wd * 1.4f, 0.0f, 1.0f);
            float tint_w[3] = {
                lerpf(0.03f, 0.12f, foam),
                lerpf(0.18f, 0.42f, foam),
                lerpf(0.28f, 0.44f, foam)
            };
            (void)w_col;
            mb_vert(m, x, wl, z, 0, 1, 0, foam, 0.96f, tint_w, TAG_WATER);
        }
    }
    for (int j = 0; j < N - 1; ++j) {
        for (int i = 0; i < N - 1; ++i) {
            float h00 = g->terr_h[j * N + i];
            float h10 = g->terr_h[j * N + i + 1];
            float h11 = g->terr_h[(j + 1) * N + i + 1];
            float h01 = g->terr_h[(j + 1) * N + i];
            if (h00 > wl + 0.12f && h10 > wl + 0.12f && h11 > wl + 0.12f && h01 > wl + 0.12f) continue;
            uint32_t a = wb + (uint32_t)(j * N + i);
            uint32_t b = wb + (uint32_t)(j * N + i + 1);
            uint32_t c = wb + (uint32_t)((j + 1) * N + i + 1);
            uint32_t d = wb + (uint32_t)((j + 1) * N + i);
            mb_tri(m, a, d, c);
            mb_tri(m, a, c, b);
        }
    }
    *out_water_ic = m->ic - *out_water_ifirst;
}

/* ----------------------------------------------------------------------- */
/* Lush Waving Meadow Grass Blade Tufts (Tiny Glade velvety ground!)       */
/* ----------------------------------------------------------------------- */

static void build_grass_meadow(const MgGame *g, MeshBuf *m) {
    const float wl = mg_water_level();
    /* 1400 soft painterly multi-blade grass tufts across the island meadow */
    for (int i = 0; i < 1400; ++i) {
        uint32_t s = hash_u32((uint32_t)(i * 7919 + 101));
        float a = hash_f(s) * 2.0f * MG_PI;
        float r = sqrtf(hash_f(s + 1)) * (MG_WORLD_RADIUS - 3.6f);
        float x = cosf(a) * r;
        float z = sinf(a) * r;
        if (mg_path_factor(g, x, z) > 0.28f) continue;
        float gy = mg_terrain_height(g, x, z);
        if (gy < wl + 0.08f) continue;

        /* Skip building footprints */
        bool blocked = false;
        for (int c = 0; c < g->cottage_count; ++c) {
            const MgCottage *ct = &g->cottages[c];
            if (!ct->alive) continue;
            if (fabsf(x - ct->x) < ct->w * 0.56f && fabsf(z - ct->z) < ct->d * 0.56f) { blocked = true; break; }
        }
        if (blocked) continue;
        for (int tw = 0; tw < g->tower_count; ++tw) {
            const MgTower *t = &g->towers[tw];
            if (!t->alive) continue;
            if (hypotf(x - t->x, z - t->z) < t->radius + 0.35f) { blocked = true; break; }
        }
        if (blocked) continue;

        float tone = 0.84f + hash_f(s + 3) * 0.32f;
        float col_lo[3] = {0.06f * tone, 0.19f * tone, 0.03f * tone};
        float col_hi[3] = {0.19f * tone, 0.37f * tone, 0.06f * tone};
        float tuft_h = 0.26f + hash_f(s + 5) * 0.24f;
        float yaw = hash_f(s + 7) * MG_PI;
        /* 2 crossed softly tapered blades per tuft for fuzzy silhouette */
        for (int b = 0; b < 2; ++b) {
            float by = yaw + (float)b * 1.15f;
            float cx = cosf(by) * 0.14f, cz = sinf(by) * 0.14f;
            float lean_x = sinf(by) * 0.07f, lean_z = -cosf(by) * 0.07f;
            float p0[3] = {x - cx, gy - 0.03f, z - cz};
            float p1[3] = {x + cx, gy - 0.03f, z + cz};
            float p2[3] = {x + lean_x, gy + tuft_h, z + lean_z};
            uint32_t v0 = mb_vert(m, p0[0], p0[1], p0[2], 0, 1, 0, 0.1f, 0.56f, col_lo, TAG_FOLIAGE);
            uint32_t v1 = mb_vert(m, p1[0], p1[1], p1[2], 0, 1, 0, 0.1f, 0.56f, col_lo, TAG_FOLIAGE);
            uint32_t v2 = mb_vert(m, p2[0], p2[1], p2[2], 0, 1, 0, 1.0f, 1.00f, col_hi, TAG_FOLIAGE);
            mb_tri(m, v0, v1, v2);
        }
    }
}

/* ----------------------------------------------------------------------- */
/* Cozy Raised Cobblestone Path Pavers & Brook Stepping Stones             */
/* ----------------------------------------------------------------------- */

static void build_path_pavers(const MgGame *g, MeshBuf *m) {
    const int N = MG_TERR_RES;
    const float size = MG_WORLD_RADIUS * 2.0f;
    const float step = size / (float)(N - 1);
    const float wl = mg_water_level();

    /* Scatter charming nestled rounded flagstones across painted paths */
    for (int j = 2; j < N - 2; ++j) {
        for (int i = 2; i < N - 2; ++i) {
            float pf = g->terr_path[j * N + i];
            if (pf < 0.28f) continue;
            uint32_t seed = hash_u32((uint32_t)(j * 919 + i * 353 + 17));
            float cx = -MG_WORLD_RADIUS + ((float)i + (hash_f(seed) - 0.5f) * 0.65f) * step;
            float cz = -MG_WORLD_RADIUS + ((float)j + (hash_f(seed + 1) - 0.5f) * 0.65f) * step;
            float wd = mg_water_depth(g, cx, cz);
            float gy = mg_terrain_height(g, cx, cz);

            /* 2-3 organic flagstones per dense path cell */
            int count = (pf > 0.62f) ? 2 : 1;
            for (int k = 0; k < count; ++k) {
                uint32_t ks = hash_u32(seed + (uint32_t)(k * 97));
                float ox = (k == 0) ? 0.0f : (hash_f(ks) - 0.5f) * step * 0.72f;
                float oz = (k == 0) ? 0.0f : (hash_f(ks + 3) - 0.5f) * step * 0.72f;
                float px = cx + ox, pz = cz + oz;
                float py = mg_terrain_height(g, px, pz);
                float pr = (0.19f + hash_f(ks + 5) * 0.16f) * lerpf(0.75f, 1.05f, pf);
                float tone = 0.86f + hash_f(ks + 7) * 0.26f;
                float col[3] = {0.42f * tone, 0.37f * tone, 0.29f * tone};

                if (wd > 0.06f) {
                    /* Charming stepping stone arching slightly over the sparkling brook! */
                    py = wl - 0.02f + 0.08f * sinf(clampf(pf, 0.0f, 1.0f) * MG_PI * 0.5f);
                    pr *= 1.32f;
                    col[0] *= 0.88f; col[1] *= 0.90f; col[2] *= 0.94f;
                    mb_cyl(m, px, py - 0.30f, pz, pr * 1.08f, pr * 0.96f, 0.40f, 7,
                           0.2f, 0.55f, 0.95f, col, TAG_STONE, true);
                } else {
                    /* Ground-hugging cozy irregular limestone paver */
                    float h = 0.06f + hash_f(ks + 9) * 0.04f;
                    mb_cyl(m, px, py - 0.02f, pz, pr * 1.06f, pr * 0.92f, h, 7,
                           0.15f, 0.68f, 0.98f, col, TAG_STONE, true);
                }
            }

            /* Tiny wildflower & grass tufts hugging path borders (Tiny Glade magic!) */
            if (pf > 0.28f && pf < 0.56f && wd < 0.02f && (seed % 3u) == 0u) {
                float fx = cx + (hash_f(seed + 13) - 0.5f) * 0.55f;
                float fz = cz + (hash_f(seed + 17) - 0.5f) * 0.55f;
                float fy = mg_terrain_height(g, fx, fz);
                float gcol[3] = {0.10f, 0.29f, 0.05f};
                mb_box_rot(m, fx, fy - 0.02f, fz, 0.08f, 0.20f, 0.08f, hash_f(seed + 19) * 3.14f,
                           0.1f, 0.68f, 0.98f, gcol, TAG_FOLIAGE);
                if ((seed % 6u) == 0u) {
                    static const float bcols[3][3] = {
                        {0.92f, 0.78f, 0.24f}, {0.88f, 0.36f, 0.48f}, {0.58f, 0.52f, 0.92f}
                    };
                    mb_cyl(m, fx, fy + 0.16f, fz, 0.075f, 0.04f, 0.06f, 6,
                           0.5f, 0.86f, 1.0f, bcols[seed % 3u], TAG_SOLID, true);
                }
            }
            (void)gy;
        }
    }
}

/* ----------------------------------------------------------------------- */
/* Smooth Catmull-Rom Spline Wall with Multi-Arch Voussoirs & Organic Trim */
/* ----------------------------------------------------------------------- */

typedef struct SplinePt {
    float x, z;
    float s;     /* cumulative arc length */
    float tx, tz;/* unit tangent */
    float nx, nz;/* unit normal (-tz, tx) */
    float g;     /* terrain height */
    float corner;/* 0 straight .. 1 sharp bend */
} SplinePt;

typedef struct ArchSpan {
    float s_mid;
    float half_w;
    float spring_y;
    float crown_y;
    bool  over_water;
} ArchSpan;

#define MG_MAX_SPLINE 144
#define MG_MAX_ARCHES 8

static void sample_wall_spline(const MgGame *g, const MgWall *w,
                               SplinePt *out, int *out_n, int max_n) {
    int np = w->pt_count;
    if (np < 2) { *out_n = 0; return; }

    /* Subdivide each control span smoothly with Catmull-Rom */
    int n = 0;
    for (int i = 0; i < np - 1 && n < max_n - 1; ++i) {
        int i0 = i > 0 ? i - 1 : (w->closed ? np - 2 : 0);
        int i1 = i;
        int i2 = i + 1;
        int i3 = (i + 2 < np) ? (i + 2) : (w->closed ? 1 : np - 1);

        float p0x = w->pts[i0][0], p0z = w->pts[i0][1];
        float p1x = w->pts[i1][0], p1z = w->pts[i1][1];
        float p2x = w->pts[i2][0], p2z = w->pts[i2][1];
        float p3x = w->pts[i3][0], p3z = w->pts[i3][1];

        float seg_len = hypotf(p2x - p1x, p2z - p1z);
        int sub = (int)ceilf(seg_len / 0.34f);
        if (sub < 3) sub = 3;
        if (sub > 18) sub = 18;

        for (int k = 0; k < sub && n < max_n - 1; ++k) {
            float t = (float)k / (float)sub;
            float t2 = t * t, t3 = t2 * t;
            float x = 0.5f * ((2.0f * p1x) + (-p0x + p2x) * t +
                              (2.0f * p0x - 5.0f * p1x + 4.0f * p2x - p3x) * t2 +
                              (-p0x + 3.0f * p1x - 3.0f * p2x + p3x) * t3);
            float z = 0.5f * ((2.0f * p1z) + (-p0z + p2z) * t +
                              (2.0f * p0z - 5.0f * p1z + 4.0f * p2z - p3z) * t2 +
                              (-p0z + 3.0f * p1z - 3.0f * p2z + p3z) * t3);
            /* Skip nearly duplicate points */
            if (n > 0 && hypotf(x - out[n - 1].x, z - out[n - 1].z) < 0.08f) continue;
            out[n].x = x;
            out[n].z = z;
            out[n].g = mg_terrain_height(g, x, z);
            out[n].s = (n == 0) ? 0.0f : (out[n - 1].s + hypotf(x - out[n - 1].x, z - out[n - 1].z));
            out[n].corner = 0.0f;
            n++;
        }
    }
    /* Final endpoint */
    if (n < max_n) {
        float lx = w->pts[np - 1][0], lz = w->pts[np - 1][1];
        if (n == 0 || hypotf(lx - out[n - 1].x, lz - out[n - 1].z) > 0.04f) {
            out[n].x = lx; out[n].z = lz;
            out[n].g = mg_terrain_height(g, lx, lz);
            out[n].s = (n == 0) ? 0.0f : (out[n - 1].s + hypotf(lx - out[n - 1].x, lz - out[n - 1].z));
            out[n].corner = 0.0f;
            n++;
        }
    }

    /* Smooth centered tangents & miter normals (zero gaps, zero overlaps!) */
    for (int i = 0; i < n; ++i) {
        int a = (i > 0) ? i - 1 : 0;
        int b = (i < n - 1) ? i + 1 : n - 1;
        float tx = out[b].x - out[a].x;
        float tz = out[b].z - out[a].z;
        float l = hypotf(tx, tz);
        if (l > 1e-5f) { tx /= l; tz /= l; } else { tx = 1.0f; tz = 0.0f; }
        out[i].tx = tx; out[i].tz = tz;
        out[i].nx = -tz; out[i].nz = tx;
    }
    for (int i = 1; i < n - 1; ++i) {
        float d1x = out[i].x - out[i - 1].x, d1z = out[i].z - out[i - 1].z;
        float d2x = out[i + 1].x - out[i].x, d2z = out[i + 1].z - out[i].z;
        float l1 = hypotf(d1x, d1z), l2 = hypotf(d2x, d2z);
        if (l1 > 1e-4f && l2 > 1e-4f) {
            float dot = (d1x * d2x + d1z * d2z) / (l1 * l2);
            out[i].corner = clampf((0.68f - dot) * 2.5f, 0.0f, 1.0f);
        }
    }
    *out_n = n;
}

static bool eval_arch_opening(const ArchSpan *arches, int arch_cnt, float s,
                              float *out_y, int *out_idx) {
    for (int a = 0; a < arch_cnt; ++a) {
        float d = s - arches[a].s_mid;
        if (fabsf(d) < arches[a].half_w) {
            float r = clampf(d / arches[a].half_w, -1.0f, 1.0f);
            /* Softly pointed medieval Romanesque/Gothic arch curve! */
            float curve = powf(fmaxf(0.0f, 1.0f - r * r), 0.62f);
            *out_y = arches[a].spring_y + curve * (arches[a].crown_y - arches[a].spring_y);
            *out_idx = a;
            return true;
        }
    }
    *out_idx = -1;
    return false;
}

static void build_wall_geom(const MgGame *g, const MgWall *w, MeshBuf *m, bool ghost) {
    if (!w->alive || w->pt_count < 2) return;
    SplinePt sp[MG_MAX_SPLINE];
    int n = 0;
    sample_wall_spline(g, w, sp, &n, MG_MAX_SPLINE);
    if (n < 2) return;
    float total_s = sp[n - 1].s;
    if (total_s < 0.2f) return;

    const MgPalette *pal = &g_mg_palettes[w->palette % MG_PALETTE_COUNT];
    float pop = ghost ? 1.0f : clampf(w->pop, 0.05f, 1.15f);
    float wall_col[3]   = {pal->wall_col[0], pal->wall_col[1], pal->wall_col[2]};
    float cap_col[3]    = {pal->trim_col[0], pal->trim_col[1], pal->trim_col[2]};
    float plinth_col[3] = {wall_col[0] * 0.76f, wall_col[1] * 0.74f, wall_col[2] * 0.69f};
    float dark_col[3]   = {wall_col[0] * 0.42f, wall_col[1] * 0.40f, wall_col[2] * 0.37f};
    float ht = w->height * pop;
    float th = w->thickness * 0.5f;

    /* Detect EVERY distinct archway along the smooth spline (path OR brook!) */
    ArchSpan arches[MG_MAX_ARCHES];
    int arch_cnt = 0;
    if (total_s > 2.0f && ht > 1.65f) {
        bool in_span = false;
        float span_sum = 0.0f, span_w = 0.0f;
        float span_s0 = 0.0f, span_s1 = 0.0f;
        bool span_water = false;
        for (int i = 0; i < n; ++i) {
            float pf = mg_path_factor(g, sp[i].x, sp[i].z);
            float wd = mg_water_depth(g, sp[i].x, sp[i].z);
            float ov = fmaxf(pf, clampf(wd * 1.85f, 0.0f, 1.0f));
            bool open = (ov > 0.34f && sp[i].s > 0.85f && sp[i].s < total_s - 0.85f);
            if (open) {
                if (!in_span) { in_span = true; span_s0 = sp[i].s; span_sum = 0; span_w = 0; span_water = false; }
                span_s1 = sp[i].s;
                span_sum += sp[i].s * ov;
                span_w += ov;
                if (wd > 0.08f) span_water = true;
            } else if (in_span) {
                in_span = false;
                if (arch_cnt < MG_MAX_ARCHES) {
                    float sm = (span_w > 0.01f) ? (span_sum / span_w) : ((span_s0 + span_s1) * 0.5f);
                    /* Find ground height at arch center */
                    float ag = mg_terrain_height(g, sp[i].x, sp[i].z);
                    for (int q = 0; q < n; ++q) {
                        if (sp[q].s >= sm) { ag = sp[q].g; break; }
                    }
                    ag = fmaxf(ag, mg_water_level() - 0.06f);
                    float hw = clampf((span_s1 - span_s0) * 0.58f + 0.52f, 0.92f, span_water ? 1.55f : 1.28f);
                    /* Skip if overlapping previous arch */
                    if (arch_cnt > 0 && sm - arches[arch_cnt - 1].s_mid < (hw + arches[arch_cnt - 1].half_w + 0.65f)) continue;
                    float spring_y = ag + fminf(ht * 0.34f, 0.95f);
                    float crown_y  = spring_y + fminf(hw * 0.96f, ht * 0.52f);
                    if (crown_y < ag + ht - 0.32f) {
                        arches[arch_cnt++] = (ArchSpan){ sm, hw, spring_y, crown_y, span_water };
                    }
                }
            }
        }
    }

    /* Emit continuous smooth ribbon segments */
    for (int i = 0; i < n - 1; ++i) {
        const SplinePt *a = &sp[i];
        const SplinePt *b = &sp[i + 1];
        float sm = (a->s + b->s) * 0.5f;

        /* Subtle hand-built organic height ripple along the wall crest */
        float wave_a = 0.05f * sinf(a->s * 1.15f + (float)(w->seed & 255u));
        float wave_b = 0.05f * sinf(b->s * 1.15f + (float)(w->seed & 255u));
        float top_a = a->g + ht + wave_a;
        float top_b = b->g + ht + wave_b;

        float arch_ya = 0.0f, arch_yb = 0.0f;
        int idx_a = -1, idx_b = -1, idx_m = -1;
        float arch_ym = 0.0f;
        bool open_a = eval_arch_opening(arches, arch_cnt, a->s, &arch_ya, &idx_a);
        bool open_b = eval_arch_opening(arches, arch_cnt, b->s, &arch_yb, &idx_b);
        bool open_m = eval_arch_opening(arches, arch_cnt, sm,   &arch_ym, &idx_m);

        float bot_a = open_a ? arch_ya : (a->g - 1.15f);
        float bot_b = open_b ? arch_yb : (b->g - 1.15f);

        /* Main smoothly curved masonry faces */
        float f0[3] = {a->x + a->nx * th, bot_a, a->z + a->nz * th};
        float f1[3] = {b->x + b->nx * th, bot_b, b->z + b->nz * th};
        float f2[3] = {b->x + b->nx * th, top_b, b->z + b->nz * th};
        float f3[3] = {a->x + a->nx * th, top_a, a->z + a->nz * th};
        float b0[3] = {b->x - b->nx * th, bot_b, b->z - b->nz * th};
        float b1[3] = {a->x - a->nx * th, bot_a, a->z - a->nz * th};
        float b2[3] = {a->x - a->nx * th, top_a, a->z - a->nz * th};
        float b3[3] = {b->x - b->nx * th, top_b, b->z - b->nz * th};

        float na[3] = {a->nx, 0.0f, a->nz}, nb[3] = {b->nx, 0.0f, b->nz};
        float na_b[3] = {-a->nx, 0.0f, -a->nz}, nb_b[3] = {-b->nx, 0.0f, -b->nz};
        float hs_f[4] = {bot_a - a->g, bot_b - b->g, top_b - b->g, top_a - a->g};
        float ao_f[4] = {open_m ? 0.62f : 0.48f, open_m ? 0.62f : 0.48f, 0.98f, 0.98f};
        mb_quad_n(m, f0, f1, f2, f3, na, nb, nb, na, hs_f, ao_f, wall_col, TAG_STONE);
        mb_quad_n(m, b0, b1, b2, b3, nb_b, na_b, na_b, nb_b, hs_f, ao_f, wall_col, TAG_STONE);

        /* Smoothly overhanging beveled stone coping lip along walkway crest */
        float cth = th + 0.07f;
        float ch = 0.14f;
        float t0[3] = {a->x + a->nx * cth, top_a + ch, a->z + a->nz * cth};
        float t1[3] = {b->x + b->nx * cth, top_b + ch, b->z + b->nz * cth};
        float t2[3] = {b->x - b->nx * cth, top_b + ch, b->z - b->nz * cth};
        float t3[3] = {a->x - a->nx * cth, top_a + ch, a->z - a->nz * cth};
        float h_top[4] = {2.0f, 2.0f, 2.0f, 2.0f};
        float ao_top[4] = {0.96f, 0.96f, 0.96f, 0.96f};
        mb_quad(m, t0, t1, t2, t3, h_top, ao_top, cap_col, TAG_STONE);
        /* Coping side skirt strips */
        float cf0[3] = {a->x + a->nx * cth, top_a, a->z + a->nz * cth};
        float cf1[3] = {b->x + b->nx * cth, top_b, b->z + b->nz * cth};
        float cb0[3] = {b->x - b->nx * cth, top_b, b->z - b->nz * cth};
        float cb1[3] = {a->x - a->nx * cth, top_a, a->z - a->nz * cth};
        mb_quad(m, cf0, cf1, t1, t0, h_top, ao_top, cap_col, TAG_STONE);
        mb_quad(m, cb0, cb1, t3, t2, h_top, ao_top, cap_col, TAG_STONE);

        if (open_m) {
            /* Deep dark curved tunnel vault underside */
            float sv0[3] = {a->x + a->nx * th, bot_a, a->z + a->nz * th};
            float sv1[3] = {b->x + b->nx * th, bot_b, b->z + b->nz * th};
            float sv2[3] = {b->x - b->nx * th, bot_b, b->z - b->nz * th};
            float sv3[3] = {a->x - a->nx * th, bot_a, a->z - a->nz * th};
            float hv[4] = {1.1f, 1.1f, 1.1f, 1.1f};
            float aov[4] = {0.30f, 0.30f, 0.30f, 0.30f};
            mb_quad(m, sv0, sv3, sv2, sv1, hv, aov, dark_col, TAG_STONE);
        } else {
            /* Ground-hugging battered stone foundation skirt */
            float pth = th + 0.14f;
            float ph = 0.44f;
            float pf0[3] = {a->x + a->nx * pth, a->g - 1.0f, a->z + a->nz * pth};
            float pf1[3] = {b->x + b->nx * pth, b->g - 1.0f, b->z + b->nz * pth};
            float pf2[3] = {b->x + b->nx * th,  b->g + ph,   b->z + b->nz * th};
            float pf3[3] = {a->x + a->nx * th,  a->g + ph,   a->z + a->nz * th};
            float pb0[3] = {b->x - b->nx * pth, b->g - 1.0f, b->z - b->nz * pth};
            float pb1[3] = {a->x - a->nx * pth, a->g - 1.0f, a->z - a->nz * pth};
            float pb2[3] = {a->x - a->nx * th,  a->g + ph,   a->z - a->nz * th};
            float pb3[3] = {b->x - b->nx * th,  b->g + ph,   b->z - b->nz * th};
            float hp[4] = {-0.2f, -0.2f, 0.4f, 0.4f};
            float aop[4] = {0.38f, 0.38f, 0.88f, 0.88f};
            mb_quad(m, pf0, pf1, pf2, pf3, hp, aop, plinth_col, TAG_STONE);
            mb_quad(m, pb0, pb1, pb2, pb3, hp, aop, plinth_col, TAG_STONE);
        }

        /* Vertical stone jamb caps where solid wall meets an arch opening */
        if (open_m && !open_a) {
            float ja0[3] = {a->x + a->nx * th, a->g - 0.6f, a->z + a->nz * th};
            float ja1[3] = {a->x - a->nx * th, a->g - 0.6f, a->z - a->nz * th};
            float ja2[3] = {a->x - a->nx * th, arch_ya,     a->z - a->nz * th};
            float ja3[3] = {a->x + a->nx * th, arch_ya,     a->z + a->nz * th};
            float hj[4] = {0, 0, 1, 1}; float aoj[4] = {0.40f, 0.40f, 0.56f, 0.56f};
            mb_quad(m, ja0, ja1, ja2, ja3, hj, aoj, plinth_col, TAG_STONE);
        }
        if (open_m && !open_b) {
            float jb0[3] = {b->x - b->nx * th, b->g - 0.6f, b->z - b->nz * th};
            float jb1[3] = {b->x + b->nx * th, b->g - 0.6f, b->z + b->nz * th};
            float jb2[3] = {b->x + b->nx * th, arch_yb,     b->z + b->nz * th};
            float jb3[3] = {b->x - b->nx * th, arch_yb,     b->z - b->nz * th};
            float hj[4] = {0, 0, 1, 1}; float aoj[4] = {0.40f, 0.40f, 0.56f, 0.56f};
            mb_quad(m, jb0, jb1, jb2, jb3, hj, aoj, plinth_col, TAG_STONE);
        }

        /* Lush creeping ivy tendrils rooted at the wall base & rising gently in clusters */
        if (!ghost && !open_m && (hash_u32(w->seed + (uint32_t)(i * 43)) % 7u) == 0u) {
            float side = (hash_f(w->seed + (uint32_t)(i * 19)) > 0.5f) ? 1.0f : -1.0f;
            float mx = (a->x + b->x) * 0.5f, mz = (a->z + b->z) * 0.5f;
            float mg = (a->g + b->g) * 0.5f;
            float nx = a->nx * side, nz = a->nz * side;
            mb_vine_clump(m, mx + nx * (th + 0.04f), mg + 0.16f, mz + nz * (th + 0.04f),
                          nx, nz, 1.05f, w->seed + i);
            mb_vine_clump(m, mx + nx * th, mg + 0.52f + hash_f(w->seed + i) * 0.25f, mz + nz * th,
                          nx, nz, 0.85f, w->seed + i + 5);
        }
    }

    /* Sculpted radial VOUSSOIR stones, proud KEYSTONE & IMPOST capitals for every arch! */
    for (int ar = 0; ar < arch_cnt; ++ar) {
        const ArchSpan *A = &arches[ar];
        /* Locate arch center spline point */
        SplinePt cp = sp[n / 2];
        for (int i = 0; i < n - 1; ++i) {
            if (sp[i + 1].s >= A->s_mid) {
                float u = clampf((A->s_mid - sp[i].s) / fmaxf(sp[i + 1].s - sp[i].s, 1e-4f), 0.0f, 1.0f);
                cp.x = lerpf(sp[i].x, sp[i + 1].x, u);
                cp.z = lerpf(sp[i].z, sp[i + 1].z, u);
                cp.tx = lerpf(sp[i].tx, sp[i + 1].tx, u);
                cp.tz = lerpf(sp[i].tz, sp[i + 1].tz, u);
                float tl = hypotf(cp.tx, cp.tz);
                if (tl > 1e-4f) { cp.tx /= tl; cp.tz /= tl; }
                cp.nx = -cp.tz; cp.nz = cp.tx;
                cp.g = lerpf(sp[i].g, sp[i + 1].g, u);
                break;
            }
        }
        float yaw = atan2f(cp.tx, cp.tz);
        /* Smoothly curved radial VOUSSOIR stone arch ring + proud KEYSTONE */
        const int vn = 14;
        float span_r = A->crown_y - A->spring_y;
        for (int k = 0; k < vn; ++k) {
            float r0 = ((float)k / (float)vn) * 2.0f - 1.0f;
            float r1 = ((float)(k + 1) / (float)vn) * 2.0f - 1.0f;
            float c0 = powf(fmaxf(0.0f, 1.0f - r0 * r0), 0.62f);
            float c1 = powf(fmaxf(0.0f, 1.0f - r1 * r1), 0.62f);
            float s0 = r0 * A->half_w, s1 = r1 * A->half_w;
            float y0 = A->spring_y + c0 * span_r;
            float y1 = A->spring_y + c1 * span_r;
            bool is_key = (k == vn / 2 - 1 || k == vn / 2);
            float rm = (r0 + r1) * 0.5f;
            /* Outward arch normal for radial wedge thickness */
            float rlen = hypotf(rm * 0.9f, fmaxf(0.25f, 1.0f - fabsf(rm)));
            float out_t = (rm * 0.9f) / rlen;
            float out_y = fmaxf(0.25f, 1.0f - fabsf(rm)) / rlen;
            float rh = is_key ? 0.30f : 0.22f;
            float rth = th + (is_key ? 0.12f : 0.08f);
            float vcol[3] = {
                cap_col[0] * (is_key ? 1.07f : (0.95f + 0.08f * hash_f(w->seed + k * 13 + ar))),
                cap_col[1] * (is_key ? 1.04f : (0.95f + 0.08f * hash_f(w->seed + k * 13 + ar))),
                cap_col[2] * (is_key ? 1.01f : (0.95f + 0.08f * hash_f(w->seed + k * 13 + ar)))
            };
            float i0x = cp.x + cp.tx * s0, i0z = cp.z + cp.tz * s0;
            float i1x = cp.x + cp.tx * s1, i1z = cp.z + cp.tz * s1;
            float o0x = i0x + cp.tx * out_t * rh, o0z = i0z + cp.tz * out_t * rh, o0y = y0 + out_y * rh;
            float o1x = i1x + cp.tx * out_t * rh, o1z = i1z + cp.tz * out_t * rh, o1y = y1 + out_y * rh;
            float hv[4] = {1.2f, 1.2f, 1.5f, 1.5f};
            float aov[4] = {0.72f, 0.72f, 0.98f, 0.98f};
            for (int side = -1; side <= 1; side += 2) {
                float sn = (float)side * rth;
                float q0[3] = {i0x + cp.nx * sn, y0,  i0z + cp.nz * sn};
                float q1[3] = {i1x + cp.nx * sn, y1,  i1z + cp.nz * sn};
                float q2[3] = {o1x + cp.nx * sn, o1y, o1z + cp.nz * sn};
                float q3[3] = {o0x + cp.nx * sn, o0y, o0z + cp.nz * sn};
                if (side > 0) mb_quad(m, q0, q1, q2, q3, hv, aov, vcol, TAG_STONE);
                else          mb_quad(m, q1, q0, q3, q2, hv, aov, vcol, TAG_STONE);
            }
            /* Outer arch rim cap */
            float c0p[3] = {o0x + cp.nx * rth, o0y, o0z + cp.nz * rth};
            float c1p[3] = {o1x + cp.nx * rth, o1y, o1z + cp.nz * rth};
            float c2p[3] = {o1x - cp.nx * rth, o1y, o1z - cp.nz * rth};
            float c3p[3] = {o0x - cp.nx * rth, o0y, o0z - cp.nz * rth};
            mb_quad(m, c0p, c1p, c2p, c3p, hv, aov, vcol, TAG_STONE);
        }
        /* Stone impost capitals & sturdy jamb piers flanking the arch */
        for (int side = -1; side <= 1; side += 2) {
            float sx = cp.x + cp.tx * ((float)side * (A->half_w + 0.08f));
            float sz = cp.z + cp.tz * ((float)side * (A->half_w + 0.08f));
            float sg = mg_terrain_height(g, sx, sz);
            mb_box_rot(m, sx, sg - 0.8f, sz, (th + 0.11f) * 2.0f, (A->spring_y - sg) + 0.85f, 0.36f, yaw,
                       0.6f, 0.55f, 0.95f, plinth_col, TAG_STONE);
            mb_box_rot(m, sx, A->spring_y - 0.04f, sz, (th + 0.16f) * 2.0f, 0.16f, 0.48f, yaw,
                       1.1f, 0.78f, 1.0f, cap_col, TAG_STONE);
            /* Auto-sprout charming flowers & ivy beside every carved archway! */
            if (!ghost) {
                mb_attach(m, MESH_FLOWERS, sx + cp.nx * (th + 0.52f), sg, sz + cp.nz * (th + 0.52f),
                          yaw + (float)side, 0.92f, (float[3]){1,1,1}, 0.0f, 1.0f, 1.0f);
            }
        }
        /* Subtle hanging lantern glow right above gate arch on tall walls */
        if (!ghost && !A->over_water && ht > 2.3f) {
            mb_attach(m, MESH_FLOWERS, cp.x - cp.nx * (A->half_w * 0.4f + 0.7f), cp.g,
                      cp.z - cp.nz * (A->half_w * 0.4f + 0.7f), yaw, 0.95f, (float[3]){1,1,1}, 0.0f, 1.0f, 1.0f);
        }
    }

    /* Arc-length spaced, slightly irregular hand-placed merlons (Tiny Glade charm!) */
    if (w->crenellated && total_s > 0.85f) {
        float spacing = 0.92f;
        int mc = (int)(total_s / spacing);
        for (int k = 0; k < mc; ++k) {
            float target_s = ((float)k + 0.5f) * spacing;
            if (target_s < 0.35f || target_s > total_s - 0.35f) continue;
            /* Sample spline point by arc length */
            SplinePt mp = sp[0];
            for (int i = 0; i < n - 1; ++i) {
                if (sp[i + 1].s >= target_s) {
                    float u = clampf((target_s - sp[i].s) / fmaxf(sp[i + 1].s - sp[i].s, 1e-4f), 0.0f, 1.0f);
                    mp.x = lerpf(sp[i].x, sp[i + 1].x, u);
                    mp.z = lerpf(sp[i].z, sp[i + 1].z, u);
                    mp.tx = lerpf(sp[i].tx, sp[i + 1].tx, u);
                    mp.tz = lerpf(sp[i].tz, sp[i + 1].tz, u);
                    mp.nx = -mp.tz; mp.nz = mp.tx;
                    mp.g = lerpf(sp[i].g, sp[i + 1].g, u);
                    break;
                }
            }
            uint32_t ms = hash_u32(w->seed + (uint32_t)(k * 67 + 13));
            float m_yaw = atan2f(mp.tx, mp.tz);
            float m_h = (0.38f + hash_f(ms) * 0.14f) * pop;
            float m_len = 0.44f + hash_f(ms + 1) * 0.10f;
            float tone = 0.92f + hash_f(ms + 2) * 0.14f;
            float mcol[3] = {wall_col[0] * tone, wall_col[1] * tone, wall_col[2] * tone};
            for (int side = -1; side <= 1; side += 2) {
                float ox = mp.x + mp.nx * (float)side * (th - 0.08f);
                float oz = mp.z + mp.nz * (float)side * (th - 0.08f);
                mb_box_rot(m, ox, mp.g + ht + 0.08f, oz, 0.21f, m_h, m_len, m_yaw,
                           1.8f, 0.78f, 1.0f, mcol, TAG_STONE);
                mb_box_rot(m, ox, mp.g + ht + 0.08f + m_h, oz, 0.27f, 0.08f, m_len + 0.06f, m_yaw,
                           2.1f, 0.92f, 1.0f, cap_col, TAG_STONE);
            }
        }
    }

    /* Graceful stone piers ONLY at open endpoints (plus slender pilasters on sharp bends!) */
    for (int i = 0; i < n; ++i) {
        bool is_end = (!w->closed && (i == 0 || i == n - 1));
        bool is_sharp = (sp[i].corner > 0.65f && i > 2 && i < n - 3 && (i % 4 == 0));
        if (!is_end && !is_sharp) continue;
        float px = sp[i].x, pz = sp[i].z, pg = sp[i].g;
        float pr = is_end ? (th + 0.16f) : (th + 0.08f);
        float ph = ht + (is_end ? (w->crenellated ? 0.56f : 0.24f) : 0.16f);
        mb_cyl(m, px, pg - 1.05f, pz, pr * 1.12f, pr * 0.96f, ph + 1.05f, 12,
               -0.2f, 0.48f, 0.96f, wall_col, TAG_STONE, true);
        mb_cyl(m, px, pg + ph, pz, pr * 1.10f, pr * 1.06f, 0.14f, 12,
               2.0f, 0.88f, 1.0f, cap_col, TAG_STONE, true);
        if (is_end && w->crenellated) {
            mb_cyl(m, px, pg + ph + 0.14f, pz, pr * 0.84f, pr * 0.84f, 0.22f, 10,
                   2.2f, 0.86f, 1.0f, wall_col, TAG_STONE, true);
        }
    }
}

/* ----------------------------------------------------------------------- */
/* Procedural Cozy Cottage with Gabled Roof, Chimney, Windows & Door       */
/* ----------------------------------------------------------------------- */

static void build_cottage_geom(const MgGame *g, const MgCottage *ct, MeshBuf *m,
                               float *out_chim_x, float *out_chim_y, float *out_chim_z,
                               bool ghost) {
    if (!ct->alive) return;
    const MgPalette *pal  = &g_mg_palettes[ct->palette % MG_PALETTE_COUNT];
    const MgPalette *rpal = &g_mg_palettes[ct->roof_palette % MG_PALETTE_COUNT];
    float pop = ghost ? 1.0f : clampf(ct->pop, 0.05f, 1.15f);
    float base_y = mg_terrain_height(g, ct->x, ct->z);
    float w = ct->w * lerpf(0.88f, 1.0f, clampf(pop, 0.0f, 1.0f));
    float d = ct->d * lerpf(0.88f, 1.0f, clampf(pop, 0.0f, 1.0f));
    float h = ct->h * pop;
    float roof_h = fminf(w, d) * 0.62f * pop;
    float yaw = ct->yaw;
    float c = cosf(yaw), s = sinf(yaw);

    float plinth_col[3] = {pal->trim_col[0] * 0.78f, pal->trim_col[1] * 0.76f, pal->trim_col[2] * 0.72f};
    float beam_col[3]   = {0.34f, 0.23f, 0.14f};
    float wall_tag = (ct->palette == 3 || ct->palette == 0) ? TAG_STONE : TAG_PLASTER;

    /* Deep stone foundation plinth sunk below rolling terrain */
    mb_box_rot(m, ct->x, base_y - 1.4f, ct->z, w + 0.22f, 1.85f, d + 0.22f, yaw,
               -0.3f, 0.44f, 0.88f, plinth_col, TAG_STONE);

    /* Main cottage walls */
    mb_box_rot(m, ct->x, base_y + 0.42f, ct->z, w, h, d, yaw,
               0.25f, 0.66f, 0.98f, pal->wall_col, wall_tag);

    /* Half-timbered storybook corner posts + stone corner quoins + horizontal belt beam */
    float hw = w * 0.5f, hd = d * 0.5f;
    float corners[4][2] = {{-hw, -hd}, {hw, -hd}, {hw, hd}, {-hw, hd}};
    for (int k = 0; k < 4; ++k) {
        float px = ct->x + corners[k][0] * c + corners[k][1] * s;
        float pz = ct->z - corners[k][0] * s + corners[k][1] * c;
        if (wall_tag == TAG_STONE) {
            /* Alternating carved limestone corner quoins */
            int nq = (int)(h / 0.42f);
            for (int q = 0; q < nq; ++q) {
                float ql = (q & 1) ? 0.34f : 0.24f;
                float qd = (q & 1) ? 0.24f : 0.34f;
                mb_box_rot(m, px, base_y + 0.44f + (float)q * 0.42f, pz, ql, 0.34f, qd, yaw,
                           0.5f + (float)q * 0.3f, 0.72f, 0.96f, pal->trim_col, TAG_STONE);
            }
        } else {
            mb_box_rot(m, px, base_y + 0.40f, pz, 0.20f, h + 0.08f, 0.20f, yaw,
                       0.4f, 0.72f, 0.96f, beam_col, TAG_SOLID);
        }
    }
    /* Horizontal half-timbered upper belt beam + eave fascia rafters */
    mb_box_rot(m, ct->x, base_y + 0.42f + h - 0.14f, ct->z, w + 0.10f, 0.15f, d + 0.10f, yaw,
               1.6f, 0.65f, 0.92f, beam_col, TAG_SOLID);
    if (wall_tag == TAG_PLASTER) {
        mb_box_rot(m, ct->x, base_y + 0.42f + h * 0.56f, ct->z, w + 0.08f, 0.11f, d + 0.08f, yaw,
                   1.0f, 0.78f, 0.95f, beam_col, TAG_SOLID);
    }

    /* Gable triangular end walls (along +-X axis, ridge runs along X) */
    float eave_y = base_y + 0.42f + h;
    float ridge_y = eave_y + roof_h;
    for (int side = -1; side <= 1; side += 2) {
        float lx = (float)side * hw;
        float p0[3] = {ct->x + lx * c - hd * s, eave_y,  ct->z - lx * s - hd * c};
        float p1[3] = {ct->x + lx * c + hd * s, eave_y,  ct->z - lx * s + hd * c};
        float p2[3] = {ct->x + lx * c,          ridge_y, ct->z - lx * s};
        float nx = (float)side * c, nz = -(float)side * s;
        uint32_t v0 = mb_vert(m, p0[0], p0[1], p0[2], nx, 0.0f, nz, 1.8f, 0.86f, pal->wall_col, wall_tag);
        uint32_t v1 = mb_vert(m, p1[0], p1[1], p1[2], nx, 0.0f, nz, 1.8f, 0.86f, pal->wall_col, wall_tag);
        uint32_t v2 = mb_vert(m, p2[0], p2[1], p2[2], nx, 0.0f, nz, 2.4f, 0.98f, pal->wall_col, wall_tag);
        if (side > 0) mb_tri(m, v0, v2, v1);
        else          mb_tri(m, v0, v1, v2);
    }

    /* Thick overhanging shingled gabled roof */
    float ex = hw + 0.42f;
    float ez = hd + 0.46f;
    float rthick = 0.22f;
    for (int side = -1; side <= 1; side += 2) {
        float lz = (float)side * ez;
        float ly_drop = -0.24f;
        /* Outer roof slope */
        float a[3] = {ct->x - ex * c + lz * s, eave_y + ly_drop, ct->z + ex * s + lz * c};
        float b[3] = {ct->x + ex * c + lz * s, eave_y + ly_drop, ct->z - ex * s + lz * c};
        float cc[3]= {ct->x + ex * c,          ridge_y + rthick, ct->z - ex * s};
        float dd[3]= {ct->x - ex * c,          ridge_y + rthick, ct->z + ex * s};
        float hr[4] = {1.5f, 1.5f, 2.4f, 2.4f};
        float aor[4] = {0.82f, 0.82f, 1.0f, 1.0f};
        if (side > 0) mb_quad(m, a, b, cc, dd, hr, aor, rpal->roof_col, TAG_ROOF);
        else          mb_quad(m, b, a, dd, cc, hr, aor, rpal->roof_col, TAG_ROOF);

        /* Under-eave soffit for thick hand-crafted silhouette */
        float ua[3] = {ct->x - ex * c + lz * s, eave_y + ly_drop - 0.14f, ct->z + ex * s + lz * c};
        float ub[3] = {ct->x + ex * c + lz * s, eave_y + ly_drop - 0.14f, ct->z - ex * s + lz * c};
        float ucol[3] = {rpal->roof_col[0] * 0.48f, rpal->roof_col[1] * 0.45f, rpal->roof_col[2] * 0.44f};
        float hu[4] = {1.2f, 1.2f, 1.2f, 1.2f};
        float aou[4] = {0.42f, 0.42f, 0.42f, 0.42f};
        if (side > 0) mb_quad(m, ua, ub, b, a, hu, aou, ucol, TAG_SOLID);
        else          mb_quad(m, ub, ua, a, b, hu, aou, ucol, TAG_SOLID);

        /* Eave underside back to wall */
        float wb_a[3] = {ct->x - ex * c + (float)side * hd * s, eave_y - 0.08f, ct->z + ex * s + (float)side * hd * c};
        float wb_b[3] = {ct->x + ex * c + (float)side * hd * s, eave_y - 0.08f, ct->z - ex * s + (float)side * hd * c};
        if (side > 0) mb_quad(m, wb_a, wb_b, ub, ua, hu, aou, beam_col, TAG_SOLID);
        else          mb_quad(m, wb_b, wb_a, ua, ub, hu, aou, beam_col, TAG_SOLID);
    }

    /* Cozy timber ridge cap beam */
    mb_box_rot(m, ct->x, ridge_y + 0.08f, ct->z, ex * 2.0f + 0.08f, 0.20f, 0.22f, yaw,
               2.4f, 0.88f, 1.0f, beam_col, TAG_SOLID);

    /* Procedural sculta chimney, arched windows & timber door */
    if (!ghost) {
        if (ct->has_chimney) {
            float clx = (hash_f(ct->seed + 7) > 0.5f ? 0.28f : -0.28f) * w;
            float clz = -0.22f * d;
            float wx = ct->x + clx * c + clz * s;
            float wz = ct->z - clx * s + clz * c;
            float wy = eave_y + roof_h * 0.28f;
            float ch_sc = 0.88f * pop;
            mb_attach(m, MESH_CHIMNEY, wx, wy, wz, yaw, ch_sc, (float[3]){1,1,1}, 0.0f, 0.0f, 1.0f);
            if (out_chim_x) { *out_chim_x = wx; *out_chim_y = wy + 2.08f * ch_sc; *out_chim_z = wz; }
        }

        /* Door on front (+Z) face facing outward + cozy cobblestone doorstep! */
        float dz_f = hd + 0.04f;
        float dx_d = ct->x + dz_f * s;
        float dz_d = ct->z + dz_f * c;
        mb_attach(m, MESH_DOOR, dx_d, base_y + 0.36f, dz_d, yaw, 0.92f * pop,
                  (float[3]){1,1,1}, 0.0f, 0.0f, 1.0f);
        for (int st = 0; st < 3; ++st) {
            float sd = hd + 0.55f + (float)st * 0.52f;
            float sx = ct->x + sd * s + (st == 1 ? 0.12f : -0.06f) * c;
            float sz = ct->z + sd * c - (st == 1 ? 0.12f : -0.06f) * s;
            float sy = mg_terrain_height(g, sx, sz);
            float scol[3] = {0.46f - (float)st * 0.02f, 0.41f - (float)st * 0.02f, 0.33f - (float)st * 0.02f};
            mb_cyl(m, sx, sy - 0.02f, sz, 0.36f - (float)st * 0.05f, 0.30f - (float)st * 0.04f, 0.08f, 7,
                   0.1f, 0.72f, 0.98f, scol, TAG_STONE, true);
        }

        /* Warm arched windows on front, back, left & right facades */
        float wy_lo = base_y + 0.42f + h * 0.36f;
        int n_side = (w > 4.2f) ? 2 : 1;
        for (int i = 0; i < n_side; ++i) {
            float lx = (n_side == 2) ? ((i == 0 ? -0.28f : 0.28f) * w) : 0.0f;
            /* Back face */
            float bx = ct->x + lx * c - (hd + 0.03f) * s;
            float bz = ct->z - lx * s - (hd + 0.03f) * c;
            mb_attach(m, MESH_WINDOW, bx, wy_lo, bz, yaw + MG_PI, 0.92f * pop,
                      (float[3]){1,1,1}, 1.0f, 0.0f, 1.0f);
            /* Front face flanking windows if wide */
            if (n_side == 2) {
                float fx = ct->x + lx * c + (hd + 0.03f) * s;
                float fz = ct->z - lx * s + (hd + 0.03f) * c;
                mb_attach(m, MESH_WINDOW, fx, wy_lo, fz, yaw, 0.86f * pop,
                          (float[3]){1,1,1}, 1.0f, 0.0f, 1.0f);
            }
        }
        /* Gable end windows (high dormer glow!) */
        for (int side = -1; side <= 1; side += 2) {
            float lx = (float)side * (hw + 0.03f);
            float gx = ct->x + lx * c;
            float gz = ct->z - lx * s;
            mb_attach(m, MESH_WINDOW, gx, wy_lo, gz, yaw + (side > 0 ? MG_PI * 0.5f : -MG_PI * 0.5f),
                      0.88f * pop, (float[3]){1,1,1}, 1.0f, 0.0f, 1.0f);
            if (roof_h > 1.25f) {
                mb_attach(m, MESH_WINDOW_ROUND, gx, eave_y + roof_h * 0.14f, gz,
                          yaw + (side > 0 ? MG_PI * 0.5f : -MG_PI * 0.5f),
                          0.72f * pop, (float[3]){1,1,1}, 1.0f, 0.0f, 1.0f);
            }
        }

        /* Climbing vines around cottage stone base */
        int nv = 3 + (int)(hash_u32(ct->seed) % 3u);
        for (int v = 0; v < nv; ++v) {
            float a = hash_f(ct->seed + (uint32_t)(v * 19 + 3)) * 2.0f * MG_PI;
            float vx = ct->x + cosf(a) * (hw + 0.02f);
            float vz = ct->z + sinf(a) * (hd + 0.02f);
            mb_vine_clump(m, vx, base_y + 0.72f + hash_f(ct->seed + v) * 0.65f, vz,
                          cosf(a), sinf(a), 1.15f, ct->seed + v);
        }
    }
}

/* ----------------------------------------------------------------------- */
/* Procedural Round Castle Tower with Conical Spire / Battlements & Banner */
/* ----------------------------------------------------------------------- */

static void build_tower_geom(const MgGame *g, const MgTower *t, MeshBuf *m, bool ghost) {
    if (!t->alive) return;
    const MgPalette *pal  = &g_mg_palettes[t->palette % MG_PALETTE_COUNT];
    const MgPalette *rpal = &g_mg_palettes[t->roof_palette % MG_PALETTE_COUNT];
    float pop = ghost ? 1.0f : clampf(t->pop, 0.05f, 1.15f);
    float base_y = mg_terrain_height(g, t->x, t->z);
    float r = t->radius * lerpf(0.85f, 1.0f, clampf(pop, 0.0f, 1.0f));
    float h = t->h * pop;
    float plinth_col[3] = {pal->trim_col[0] * 0.78f, pal->trim_col[1] * 0.76f, pal->trim_col[2] * 0.72f};
    float cap_col[3]    = {pal->trim_col[0], pal->trim_col[1], pal->trim_col[2]};
    float wall_tag = (t->palette == 3 || t->palette == 0) ? TAG_STONE : TAG_PLASTER;

    /* Flared stone foundation skirt sunk into meadow */
    mb_cyl(m, t->x, base_y - 1.5f, t->z, r * 1.24f, r * 1.04f, 2.35f, 14,
           -0.3f, 0.42f, 0.88f, plinth_col, TAG_STONE, false);

    /* Main cylindrical tower shaft */
    mb_cyl(m, t->x, base_y + 0.80f, t->z, r * 1.02f, r * 0.96f, h, 14,
           0.5f, 0.68f, 0.98f, pal->wall_col, wall_tag, true);

    /* Decorative stone string-course band halfway up */
    float mid_y = base_y + 0.80f + h * 0.56f;
    mb_cyl(m, t->x, mid_y, t->z, r * 1.06f, r * 1.06f, 0.16f, 14,
           1.5f, 0.84f, 1.0f, cap_col, TAG_STONE, true);

    float top_y = base_y + 0.80f + h;
    /* Corbeled turret crown overhang */
    mb_cyl(m, t->x, top_y - 0.18f, t->z, r * 0.98f, r * 1.15f, 0.34f, 14,
           1.8f, 0.70f, 0.98f, cap_col, TAG_STONE, true);

    if (t->has_spire) {
        float spire_h = r * 2.15f * pop;
        mb_cone_roof(m, t->x, top_y + 0.14f, t->z, r * 1.38f, spire_h, 14,
                     rpal->roof_col, TAG_ROOF);
        if (!ghost) {
            mb_attach(m, MESH_BANNER, t->x, top_y + 0.12f + spire_h - 0.12f, t->z,
                      hash_f(t->seed + 5) * MG_PI, 0.95f * pop, (float[3]){1,1,1}, 0.0f, 0.9f, 1.0f);
        }
    } else {
        /* Crenellated flat battlement ring */
        int mc = 8;
        for (int k = 0; k < mc; ++k) {
            float a = (float)k * (2.0f * MG_PI / (float)mc);
            float mx = t->x + cosf(a) * (r * 1.01f);
            float mz = t->z + sinf(a) * (r * 1.01f);
            mb_box_rot(m, mx, top_y + 0.14f, mz, 0.24f, 0.52f, 0.54f, -a,
                       1.8f, 0.80f, 1.0f, pal->wall_col, TAG_STONE);
            mb_box_rot(m, mx, top_y + 0.66f, mz, 0.30f, 0.09f, 0.60f, -a,
                       2.1f, 0.92f, 1.0f, cap_col, TAG_STONE);
        }
        if (!ghost) {
            mb_attach(m, MESH_BANNER, t->x, top_y + 0.14f, t->z,
                      hash_f(t->seed + 9) * MG_PI, 1.15f * pop, (float[3]){1,1,1}, 0.0f, 0.9f, 1.0f);
        }
    }

    /* Spiral arched turret windows & climbing vines */
    if (!ghost) {
        int win_n = (h > 4.2f) ? 3 : 2;
        for (int k = 0; k < win_n; ++k) {
            float a = hash_f(t->seed + (uint32_t)(k * 17)) * 2.0f * MG_PI + (float)k * 2.1f;
            float wy = base_y + 1.4f + h * (0.28f + 0.28f * (float)k);
            float wr = r * 0.99f;
            mb_attach(m, (k == 0) ? MESH_WINDOW_TALL : MESH_WINDOW, t->x + sinf(a) * wr, wy, t->z + cosf(a) * wr,
                      a, 0.78f * pop, (float[3]){1,1,1}, 1.0f, 0.0f, 1.0f);
        }
        for (int k = 0; k < 4; ++k) {
            float a = hash_f(t->seed + (uint32_t)(k * 29 + 11)) * 2.0f * MG_PI;
            float vx = t->x + cosf(a) * (r * 1.08f);
            float vz = t->z + sinf(a) * (r * 1.08f);
            mb_vine_clump(m, vx, base_y + 0.6f + hash_f(t->seed + k) * 1.1f, vz,
                          cosf(a), sinf(a), 1.15f, t->seed + k);
        }
    }
}

/* ----------------------------------------------------------------------- */
/* Public rebuild + live ghost preview                                     */
/* ----------------------------------------------------------------------- */

void mg_rebuild_world_mesh(MgGame *g) {
    MeshBuf m = {
        .v = g->proc_verts, .i = g->proc_idxs,
        .vc = 0, .max_v = MG_MAX_PROC_VERTS,
        .ic = 0, .max_i = MG_MAX_PROC_IDXS,
        .att = g->attaches, .ac = 0, .max_a = MG_MAX_ATTACH
    };

    build_terrain_mesh(g, &m, &g->terr_icount, &g->water_ifirst, &g->water_icount);

    g->arch_ifirst = m.ic;
    build_grass_meadow(g, &m);
    build_path_pavers(g, &m);
    for (int i = 0; i < g->wall_count; ++i) {
        build_wall_geom(g, &g->walls[i], &m, false);
    }
    for (int i = 0; i < g->cottage_count; ++i) {
        float cx = 0, cy = 0, cz = 0;
        build_cottage_geom(g, &g->cottages[i], &m, &cx, &cy, &cz, false);
        if (g->cottages[i].alive && g->cottages[i].has_chimney) {
            g->cottages[i].chim_x = cx;
            g->cottages[i].chim_y = cy;
            g->cottages[i].chim_z = cz;
        }
    }
    for (int i = 0; i < g->tower_count; ++i) {
        build_tower_geom(g, &g->towers[i], &m, false);
    }
    g->arch_icount = m.ic - g->arch_ifirst;

    g->proc_vcount = m.vc;
    g->proc_icount = m.ic;
    g->attach_count = m.ac;
    g->arch_dirty = false;
    g->terr_dirty = false;
}

void mg_append_ghost_mesh(const MgGame *g, MgVertex *verts, uint32_t *vcount, uint32_t max_v,
                          uint32_t *idxs, uint32_t *icount, uint32_t max_i,
                          MgAttach *ghost_att, int *ghost_att_count, int max_att) {
    MeshBuf m = {
        .v = verts, .i = idxs,
        .vc = *vcount, .max_v = max_v,
        .ic = *icount, .max_i = max_i,
        .att = ghost_att, .ac = *ghost_att_count, .max_a = max_att
    };

    if (!g->hover_valid) return;

    if (g->tool == TOOL_WALL) {
        if (g->dragging && g->drag_pt_count >= 1) {
            MgWall gw;
            memset(&gw, 0, sizeof(gw));
            gw.alive = 1;
            gw.height = g->drag_height;
            gw.thickness = 0.72f;
            gw.palette = g->palette;
            gw.crenellated = 1;
            gw.pop = 1.0f;
            int n = g->drag_pt_count;
            if (n >= MG_MAX_WALL_PTS) n = MG_MAX_WALL_PTS - 1;
            for (int k = 0; k < n; ++k) {
                gw.pts[k][0] = g->drag_pts[k][0];
                gw.pts[k][1] = g->drag_pts[k][1];
            }
            gw.pts[n][0] = g->snap_valid ? g->snap_x : g->hover_x;
            gw.pts[n][1] = g->snap_valid ? g->snap_z : g->hover_z;
            gw.pt_count = n + 1;
            build_wall_geom(g, &gw, &m, true);
        } else {
            /* Subtle cursor pier marker (glows bright gold when snapping to a wall/tower!) */
            float px = g->snap_valid ? g->snap_x : g->hover_x;
            float pz = g->snap_valid ? g->snap_z : g->hover_z;
            float py = mg_terrain_height(g, px, pz);
            float col[3] = {1.0f, g->snap_valid ? 0.95f : 0.88f, g->snap_valid ? 0.35f : 0.62f};
            float r = g->snap_valid ? 0.62f : 0.42f;
            mb_cyl(&m, px, py, pz, r, r, g->snap_valid ? 0.45f : 0.28f, 12,
                   1.0f, 0.9f, 1.0f, col, TAG_SOLID, true);
        }
    } else if (g->tool == TOOL_COTTAGE) {
        MgCottage gc;
        memset(&gc, 0, sizeof(gc));
        gc.alive = 1;
        gc.palette = g->palette;
        gc.roof_palette = g->roof_palette;
        gc.pop = 1.0f;
        if (g->dragging) {
            float dx = g->hover_x - g->drag_start_x;
            float dz = g->hover_z - g->drag_start_z;
            gc.x = g->drag_start_x;
            gc.z = g->drag_start_z;
            float len = sqrtf(dx * dx + dz * dz);
            gc.w = clampf(len * 2.0f, 3.0f, 7.6f);
            gc.d = clampf(gc.w * 0.72f, 2.4f, 5.2f);
            gc.h = g->drag_height;
            gc.yaw = (len > 0.3f) ? atan2f(dx, dz) : 0.35f;
        } else {
            gc.x = g->hover_x; gc.z = g->hover_z;
            gc.w = 3.6f; gc.d = 2.7f; gc.h = 2.4f; gc.yaw = 0.25f;
        }
        build_cottage_geom(g, &gc, &m, NULL, NULL, NULL, true);
    } else if (g->tool == TOOL_TOWER) {
        MgTower gt;
        memset(&gt, 0, sizeof(gt));
        gt.alive = 1;
        gt.x = g->dragging ? g->drag_start_x : g->hover_x;
        gt.z = g->dragging ? g->drag_start_z : g->hover_z;
        gt.radius = 1.35f;
        gt.h = g->dragging ? g->drag_height : 4.2f;
        gt.palette = g->palette;
        gt.roof_palette = g->roof_palette;
        gt.has_spire = 1;
        gt.pop = 1.0f;
        build_tower_geom(g, &gt, &m, true);
    } else if (g->tool == TOOL_WINDOW) {
        if (g->hover_wall_valid) {
            static const uint8_t wm[3] = {MESH_WINDOW, MESH_WINDOW_TALL, MESH_WINDOW_ROUND};
            uint8_t mid = wm[g->window_style % 3u];
            mb_attach(&m, mid, g->hover_wall_x, g->hover_wall_y, g->hover_wall_z,
                      g->hover_wall_yaw, 0.96f, (float[3]){1.0f, 0.96f, 0.76f}, 1.2f, 0.0f, 0.76f);
        }
    } else if (g->tool == TOOL_PATH || g->tool == TOOL_TERRAIN || g->tool == TOOL_ERASE) {
        float col[3] = {
            g->tool == TOOL_ERASE ? 1.0f : 0.98f,
            g->tool == TOOL_ERASE ? 0.45f : 0.90f,
            g->tool == TOOL_ERASE ? 0.35f : 0.62f
        };
        float r = (g->tool == TOOL_TERRAIN) ? 2.4f : (g->tool == TOOL_PATH ? 1.15f : 0.95f);
        mb_cyl(&m, g->hover_x, g->hover_y + 0.04f, g->hover_z, r, r, 0.14f, 16,
               1.0f, 0.9f, 1.0f, col, TAG_SOLID, true);
    } else if (g->tool == TOOL_GARDEN || g->tool == TOOL_PROPS) {
        static const uint8_t garden_meshes[4] = {MESH_OAK, MESH_CYPRESS, MESH_BUSH, MESH_FLOWERS};
        static const uint8_t prop_meshes[4]   = {MESH_LANTERN, MESH_WELL, MESH_BENCH, MESH_ROCKS};
        uint8_t mid = (g->tool == TOOL_GARDEN)
            ? garden_meshes[g->garden_brush & 3]
            : prop_meshes[g->prop_brush & 3];
        mb_attach(&m, mid, g->hover_x, g->hover_y, g->hover_z, 0.2f, 1.0f,
                  (float[3]){1.0f, 0.96f, 0.78f}, 0.0f, 0.0f, 0.62f);
    }

    *vcount = m.vc;
    *icount = m.ic;
    *ghost_att_count = m.ac;
}
