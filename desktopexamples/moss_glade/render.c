#include "game.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MG_SHADOW_RES     2048u
#define MG_GHOST_MAX_V    16384u
#define MG_GHOST_MAX_I    32768u
#define MG_GHOST_MAX_ATT  16

typedef struct MgPushWorld {
    uint64_t vert_addr;
    uint64_t idx_addr;
    uint64_t inst_addr;
    uint32_t first_index;
    uint32_t vertex_offset;
    float    sub_emissive;
    float    sub_gloss;
} MgPushWorld;

typedef struct MgPushUi {
    uint64_t quads_addr;
    uint32_t pad0;
    uint32_t pad1;
} MgPushUi;

typedef struct MgFrameUbo {
    float view_proj[16];
    float light_vp[16];
    float inv_view_proj[16];
    float sun_dir_time[4];
    float sun_color_dusk[4];
    float sky_top_shadow[4];
    float sky_hor_samp[4];
    float cam_pos_fog[4];
    float fog_color_warm[4];
} MgFrameUbo;

typedef struct MgUiQuadGpu {
    float rect[4];
    float color[4];
    float border[4];
    float params[4];
} MgUiQuadGpu;

typedef struct MgBatch {
    uint32_t first;
    uint32_t count;
} MgBatch;

struct MgRenderer {
    Format    color_fmt;
    uint32_t  win_w, win_h;

    Shader    sh_shadow, sh_sky, sh_world, sh_ui;
    Pipeline  pipe_shadow, pipe_sky, pipe_world, pipe_world_alpha, pipe_ui;

    Image     depth_img;
    ImageView depth_view;
    Image     shadow_img;
    ImageView shadow_view;
    Sampler   shadow_sampler;
    uint32_t  shadow_srv_slot;
    uint32_t  shadow_smp_slot;

    MgMesh    meshes[MESH_COUNT];
    MgMesh    puff_mesh;   /* low-poly sphere for smoke/sparkles/petals/motes */
    MgMesh    bird_mesh;   /* tiny storybook bird / butterfly */

    /* Dynamic procedural world mesh (triple-buffered host-mapped for zero stalls) */
    Buffer    proc_vb[MU_VK_FRAMES_IN_FLIGHT];
    Buffer    proc_ib[MU_VK_FRAMES_IN_FLIGHT];
    uint8_t  *proc_vmap[MU_VK_FRAMES_IN_FLIGHT];
    uint8_t  *proc_imap[MU_VK_FRAMES_IN_FLIGHT];
    uint64_t  proc_vaddr[MU_VK_FRAMES_IN_FLIGHT];
    uint64_t  proc_iaddr[MU_VK_FRAMES_IN_FLIGHT];
    uint32_t  proc_vdirty[MU_VK_FRAMES_IN_FLIGHT];
    uint32_t  last_vcount, last_icount;

    /* Per-frame ghost preview mesh */
    Buffer    ghost_vb[MU_VK_FRAMES_IN_FLIGHT];
    Buffer    ghost_ib[MU_VK_FRAMES_IN_FLIGHT];
    uint8_t  *ghost_vmap[MU_VK_FRAMES_IN_FLIGHT];
    uint8_t  *ghost_imap[MU_VK_FRAMES_IN_FLIGHT];
    uint64_t  ghost_vaddr[MU_VK_FRAMES_IN_FLIGHT];
    uint64_t  ghost_iaddr[MU_VK_FRAMES_IN_FLIGHT];

    /* Instances & UI */
    Buffer    inst_buf[MU_VK_FRAMES_IN_FLIGHT];
    uint8_t  *inst_map[MU_VK_FRAMES_IN_FLIGHT];
    uint64_t  inst_addr[MU_VK_FRAMES_IN_FLIGHT];
    Buffer    ui_buf[MU_VK_FRAMES_IN_FLIGHT];
    uint8_t  *ui_map[MU_VK_FRAMES_IN_FLIGHT];
    uint64_t  ui_addr[MU_VK_FRAMES_IN_FLIGHT];

    /* Staging scratch for readback screenshots */
    Buffer    rb_buf;
    uint32_t  rb_w, rb_h;

    SlugCtx   slug;
};

/* ----------------------------------------------------------------------- */
/* Minimal column-major math helpers (reverse-Z [1 near .. 0 far])         */
/* ----------------------------------------------------------------------- */

static void mat4_identity(float m[16]) {
    memset(m, 0, 16 * sizeof(float));
    m[0] = m[5] = m[10] = m[15] = 1.0f;
}

static void mat4_mul(float out[16], const float a[16], const float b[16]) {
    float r[16];
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            r[col * 4 + row] =
                a[0 * 4 + row] * b[col * 4 + 0] +
                a[1 * 4 + row] * b[col * 4 + 1] +
                a[2 * 4 + row] * b[col * 4 + 2] +
                a[3 * 4 + row] * b[col * 4 + 3];
        }
    }
    memcpy(out, r, sizeof(r));
}

static void mat4_trs(float out[16], float tx, float ty, float tz,
                     float yaw, float sx, float sy, float sz) {
    float c = cosf(yaw), s = sinf(yaw);
    mat4_identity(out);
    out[0]  =  c * sx; out[1]  = 0.0f; out[2]  = -s * sx;
    out[4]  =  0.0f;   out[5]  = sy;   out[6]  =  0.0f;
    out[8]  =  s * sz; out[9]  = 0.0f; out[10] =  c * sz;
    out[12] =  tx;     out[13] = ty;   out[14] =  tz;
}

static void mat4_look_at(float out[16], const float eye[3], const float tgt[3], const float up[3]) {
    float fx = tgt[0] - eye[0], fy = tgt[1] - eye[1], fz = tgt[2] - eye[2];
    float fl = sqrtf(fx * fx + fy * fy + fz * fz);
    if (fl > 1e-6f) { fx /= fl; fy /= fl; fz /= fl; }
    float rx = fy * up[2] - fz * up[1];
    float ry = fz * up[0] - fx * up[2];
    float rz = fx * up[1] - fy * up[0];
    float rl = sqrtf(rx * rx + ry * ry + rz * rz);
    if (rl > 1e-6f) { rx /= rl; ry /= rl; rz /= rl; }
    float ux = ry * fz - rz * fy;
    float uy = rz * fx - rx * fz;
    float uz = rx * fy - ry * fx;

    out[0] = rx;  out[1] = ux;  out[2]  = -fx; out[3]  = 0.0f;
    out[4] = ry;  out[5] = uy;  out[6]  = -fy; out[7]  = 0.0f;
    out[8] = rz;  out[9] = uz;  out[10] = -fz; out[11] = 0.0f;
    out[12] = -(rx * eye[0] + ry * eye[1] + rz * eye[2]);
    out[13] = -(ux * eye[0] + uy * eye[1] + uz * eye[2]);
    out[14] =  (fx * eye[0] + fy * eye[1] + fz * eye[2]);
    out[15] = 1.0f;
}

static void mat4_persp_revz(float out[16], float fovy, float aspect, float zn) {
    float f = 1.0f / tanf(fovy * 0.5f);
    memset(out, 0, 16 * sizeof(float));
    out[0]  = f / aspect;
    out[5]  = f;
    out[11] = -1.0f;
    out[14] = zn;
}

static void mat4_ortho_revz(float out[16], float l, float r, float b, float t, float zn, float zf) {
    memset(out, 0, 16 * sizeof(float));
    out[0]  = 2.0f / (r - l);
    out[5]  = 2.0f / (t - b);
    out[10] = 1.0f / (zf - zn);
    out[12] = -(r + l) / (r - l);
    out[13] = -(t + b) / (t - b);
    out[14] = zf / (zf - zn);
    out[15] = 1.0f;
}

static bool mat4_invert(float out[16], const float m[16]) {
    float inv[16];
    inv[0] = m[5]*m[10]*m[15] - m[5]*m[11]*m[14] - m[9]*m[6]*m[15] + m[9]*m[7]*m[14] + m[13]*m[6]*m[11] - m[13]*m[7]*m[10];
    inv[4] = -m[4]*m[10]*m[15] + m[4]*m[11]*m[14] + m[8]*m[6]*m[15] - m[8]*m[7]*m[14] - m[12]*m[6]*m[11] + m[12]*m[7]*m[10];
    inv[8] = m[4]*m[9]*m[15] - m[4]*m[11]*m[13] - m[8]*m[5]*m[15] + m[8]*m[7]*m[13] + m[12]*m[5]*m[11] - m[12]*m[7]*m[9];
    inv[12] = -m[4]*m[9]*m[14] + m[4]*m[10]*m[13] + m[8]*m[5]*m[14] - m[8]*m[6]*m[13] - m[12]*m[5]*m[10] + m[12]*m[6]*m[9];
    inv[1] = -m[1]*m[10]*m[15] + m[1]*m[11]*m[14] + m[9]*m[2]*m[15] - m[9]*m[3]*m[14] - m[13]*m[2]*m[11] + m[13]*m[3]*m[10];
    inv[5] = m[0]*m[10]*m[15] - m[0]*m[11]*m[14] - m[8]*m[2]*m[15] + m[8]*m[3]*m[14] + m[12]*m[2]*m[11] - m[12]*m[3]*m[10];
    inv[9] = -m[0]*m[9]*m[15] + m[0]*m[11]*m[13] + m[8]*m[1]*m[15] - m[8]*m[3]*m[13] - m[12]*m[1]*m[11] + m[12]*m[3]*m[9];
    inv[13] = m[0]*m[9]*m[14] - m[0]*m[10]*m[13] - m[8]*m[1]*m[14] + m[8]*m[2]*m[13] + m[12]*m[1]*m[10] - m[12]*m[2]*m[9];
    inv[2] = m[1]*m[6]*m[15] - m[1]*m[7]*m[14] - m[5]*m[2]*m[15] + m[5]*m[3]*m[14] + m[13]*m[2]*m[7] - m[13]*m[3]*m[6];
    inv[6] = -m[0]*m[6]*m[15] + m[0]*m[7]*m[14] + m[4]*m[2]*m[15] - m[4]*m[3]*m[14] - m[12]*m[2]*m[7] + m[12]*m[3]*m[6];
    inv[10] = m[0]*m[5]*m[15] - m[0]*m[7]*m[13] - m[4]*m[1]*m[15] + m[4]*m[3]*m[13] + m[12]*m[1]*m[7] - m[12]*m[3]*m[5];
    inv[14] = -m[0]*m[5]*m[14] + m[0]*m[6]*m[13] + m[4]*m[1]*m[14] - m[4]*m[2]*m[13] - m[12]*m[1]*m[6] + m[12]*m[2]*m[5];
    inv[3] = -m[1]*m[6]*m[11] + m[1]*m[7]*m[10] + m[5]*m[2]*m[11] - m[5]*m[3]*m[10] - m[9]*m[2]*m[7] + m[9]*m[3]*m[6];
    inv[7] = m[0]*m[6]*m[11] - m[0]*m[7]*m[10] - m[4]*m[2]*m[11] + m[4]*m[3]*m[10] + m[8]*m[2]*m[7] - m[8]*m[3]*m[6];
    inv[11] = -m[0]*m[5]*m[11] + m[0]*m[7]*m[9] + m[4]*m[1]*m[11] - m[4]*m[3]*m[9] - m[8]*m[1]*m[7] + m[8]*m[3]*m[5];
    inv[15] = m[0]*m[5]*m[10] - m[0]*m[6]*m[9] - m[4]*m[1]*m[10] + m[4]*m[2]*m[9] + m[8]*m[1]*m[6] - m[8]*m[2]*m[5];
    float det = m[0]*inv[0] + m[1]*inv[4] + m[2]*inv[8] + m[3]*inv[12];
    if (fabsf(det) < 1e-8f) return false;
    det = 1.0f / det;
    for (int i = 0; i < 16; ++i) out[i] = inv[i] * det;
    return true;
}

static void get_cam_eye(const MgGame *g, float eye[3], float tgt[3]) {
    tgt[0] = g->cam_tx;
    tgt[1] = g->cam_ty;
    tgt[2] = g->cam_tz;
    float cp = cosf(g->cam_pitch), sp = sinf(g->cam_pitch);
    eye[0] = tgt[0] + sinf(g->cam_yaw) * cp * g->cam_dist;
    eye[1] = tgt[1] + sp * g->cam_dist;
    eye[2] = tgt[2] + cosf(g->cam_yaw) * cp * g->cam_dist;
}

static bool ray_from_screen(const MgGame *g, float mx, float my, uint32_t w, uint32_t h,
                            float ro[3], float rd[3]) {
    if (w == 0 || h == 0) return false;
    float eye[3], tgt[3], up[3] = {0, 1, 0};
    get_cam_eye(g, eye, tgt);
    float view[16], proj[16], vp[16], ivp[16];
    mat4_look_at(view, eye, tgt, up);
    mat4_persp_revz(proj, 0.72f, (float)w / (float)h, 0.25f);
    mat4_mul(vp, proj, view);
    if (!mat4_invert(ivp, vp)) return false;

    float nx = (mx / (float)w) * 2.0f - 1.0f;
    float ny = 1.0f - (my / (float)h) * 2.0f;
    float p0[4] = {nx, ny, 1.0f, 1.0f};
    float p1[4] = {nx, ny, 0.1f, 1.0f};
    float w0[4], w1[4];
    for (int r = 0; r < 4; ++r) {
        w0[r] = ivp[r]*p0[0] + ivp[4+r]*p0[1] + ivp[8+r]*p0[2] + ivp[12+r]*p0[3];
        w1[r] = ivp[r]*p1[0] + ivp[4+r]*p1[1] + ivp[8+r]*p1[2] + ivp[12+r]*p1[3];
    }
    ro[0] = w0[0]/w0[3]; ro[1] = w0[1]/w0[3]; ro[2] = w0[2]/w0[3];
    rd[0] = w1[0]/w1[3] - ro[0]; rd[1] = w1[1]/w1[3] - ro[1]; rd[2] = w1[2]/w1[3] - ro[2];
    float rl = sqrtf(rd[0]*rd[0] + rd[1]*rd[1] + rd[2]*rd[2]);
    if (rl < 1e-6f) return false;
    rd[0] /= rl; rd[1] /= rl; rd[2] /= rl;
    return true;
}

bool mg_render_screen_to_ground(const MgGame *g, float mx, float my, uint32_t w, uint32_t h,
                                float *ox, float *oy, float *oz) {
    float ro[3], rd[3];
    if (!ray_from_screen(g, mx, my, w, h, ro, rd)) return false;

    /* Raymarch against rolling meadow heightfield */
    float prev_diff = ro[1] - mg_terrain_height(g, ro[0], ro[2]);
    float prev_t = 0.0f;
    for (float t = 0.6f; t < 110.0f; t += 0.55f) {
        float px = ro[0] + rd[0] * t;
        float py = ro[1] + rd[1] * t;
        float pz = ro[2] + rd[2] * t;
        if (fabsf(px) > MG_WORLD_RADIUS && fabsf(pz) > MG_WORLD_RADIUS) continue;
        float th = mg_terrain_height(g, px, pz);
        float diff = py - th;
        if (diff <= 0.0f && prev_diff > 0.0f) {
            float u = prev_diff / fmaxf(prev_diff - diff, 1e-5f);
            float ht = prev_t + (t - prev_t) * u;
            float fx = ro[0] + rd[0] * ht;
            float fz = ro[2] + rd[2] * ht;
            float rad = MG_WORLD_RADIUS - 1.5f;
            if (fx < -rad) fx = -rad;
            if (fx >  rad) fx =  rad;
            if (fz < -rad) fz = -rad;
            if (fz >  rad) fz =  rad;
            *ox = fx; *oz = fz;
            *oy = mg_terrain_height(g, fx, fz);
            return true;
        }
        prev_diff = diff;
        prev_t = t;
    }
    return false;
}

/* Raycast flush against any cottage wall, round tower shaft, or stone curtain wall! */
bool mg_render_screen_to_wall(const MgGame *g, float mx, float my, uint32_t w, uint32_t h,
                              float *ox, float *oy, float *oz, float *oyaw) {
    float ro[3], rd[3];
    if (!ray_from_screen(g, mx, my, w, h, ro, rd)) return false;

    float best_t = 1e9f;
    bool hit = false;

    /* 1. Cottages (OBB slab intersection) */
    for (int i = 0; i < g->cottage_count; ++i) {
        const MgCottage *ct = &g->cottages[i];
        if (!ct->alive) continue;
        float base_y = mg_terrain_height(g, ct->x, ct->z) + 0.42f;
        float top_y  = base_y + ct->h;
        float c = cosf(-ct->yaw), s = sinf(-ct->yaw);
        float rx0 = ro[0] - ct->x, rz0 = ro[2] - ct->z;
        float lox = rx0 * c + rz0 * s, loz = -rx0 * s + rz0 * c;
        float ldx = rd[0] * c + rd[2] * s, ldz = -rd[0] * s + rd[2] * c;
        float hx = ct->w * 0.5f, hz = ct->d * 0.5f;

        float tmin = 0.2f, tmax = best_t;
        int hit_axis = -1; float hit_sign = 1.0f;
        float bmin[3] = {-hx, base_y, -hz}, bmax[3] = {hx, top_y, hz};
        float lorig[3] = {lox, ro[1], loz}, ldir[3] = {ldx, rd[1], ldz};
        bool ok = true;
        for (int a = 0; a < 3; ++a) {
            if (fabsf(ldir[a]) < 1e-6f) {
                if (lorig[a] < bmin[a] || lorig[a] > bmax[a]) { ok = false; break; }
            } else {
                float t1 = (bmin[a] - lorig[a]) / ldir[a];
                float t2 = (bmax[a] - lorig[a]) / ldir[a];
                float sgn = -1.0f;
                if (t1 > t2) { float tmp = t1; t1 = t2; t2 = tmp; sgn = 1.0f; }
                if (t1 > tmin) { tmin = t1; hit_axis = a; hit_sign = sgn; }
                if (t2 < tmax) tmax = t2;
                if (tmin > tmax) { ok = false; break; }
            }
        }
        if (ok && (hit_axis == 0 || hit_axis == 2) && tmin < best_t) {
            best_t = tmin; hit = true;
            float px = ro[0] + rd[0] * tmin;
            float py = ro[1] + rd[1] * tmin;
            float pz = ro[2] + rd[2] * tmin;
            /* Clamp window vertically so it sits beautifully inside the wall */
            if (py < base_y + 0.35f) py = base_y + 0.35f;
            if (py > top_y - 1.1f)   py = top_y - 1.1f;
            float lnx = (hit_axis == 0) ? hit_sign : 0.0f;
            float lnz = (hit_axis == 2) ? hit_sign : 0.0f;
            float cw = cosf(ct->yaw), sw = sinf(ct->yaw);
            float wnx = lnx * cw + lnz * sw;
            float wnz = -lnx * sw + lnz * cw;
            *ox = px + wnx * 0.04f; *oy = py; *oz = pz + wnz * 0.04f;
            *oyaw = atan2f(wnx, wnz);
        }
    }

    /* 2. Round Castle Towers (cylinder intersection) */
    for (int i = 0; i < g->tower_count; ++i) {
        const MgTower *tw = &g->towers[i];
        if (!tw->alive) continue;
        float base_y = mg_terrain_height(g, tw->x, tw->z) + 0.80f;
        float top_y  = base_y + tw->h - 0.18f;
        float ox0 = ro[0] - tw->x, oz0 = ro[2] - tw->z;
        float A = rd[0]*rd[0] + rd[2]*rd[2];
        if (A < 1e-6f) continue;
        float B = 2.0f * (ox0*rd[0] + oz0*rd[2]);
        float C = ox0*ox0 + oz0*oz0 - tw->radius * tw->radius;
        float disc = B*B - 4.0f*A*C;
        if (disc < 0.0f) continue;
        float t = (-B - sqrtf(disc)) / (2.0f * A);
        if (t > 0.2f && t < best_t) {
            float py = ro[1] + rd[1] * t;
            if (py >= base_y && py <= top_y) {
                best_t = t; hit = true;
                float px = ro[0] + rd[0] * t;
                float pz = ro[2] + rd[2] * t;
                float nx = px - tw->x, nz = pz - tw->z;
                float nl = hypotf(nx, nz);
                if (nl > 1e-4f) { nx /= nl; nz /= nl; }
                *ox = px + nx * 0.03f; *oy = py - 0.35f; *oz = pz + nz * 0.03f;
                *oyaw = atan2f(nx, nz);
            }
        }
    }
    return hit;
}

/* ----------------------------------------------------------------------- */
/* GPU buffer upload & sculta GLB loader                                   */
/* ----------------------------------------------------------------------- */

static bool upload_mesh(Ctx *ctx, MgMesh *m, const MgVertex *verts, uint32_t vc,
                        const uint32_t *idxs, uint32_t ic, const char *name) {
    BufferDesc vb = {
        .size_bytes = (uint64_t)vc * sizeof(MgVertex),
        .usage      = BUFFER_USAGE_SHADER_DEVICE_ADDRESS | BUFFER_USAGE_STORAGE | BUFFER_USAGE_TRANSFER_DST,
        .memory     = MEM_DEVICE_LOCAL,
        .debug_name = name,
    };
    BufferDesc ib = {
        .size_bytes = (uint64_t)ic * sizeof(uint32_t),
        .usage      = BUFFER_USAGE_SHADER_DEVICE_ADDRESS | BUFFER_USAGE_STORAGE | BUFFER_USAGE_TRANSFER_DST,
        .memory     = MEM_DEVICE_LOCAL,
        .debug_name = name,
    };
    m->vbuf = create_buffer(ctx, &vb);
    m->ibuf = create_buffer(ctx, &ib);
    if (!m->vbuf.h || !m->ibuf.h) return false;
    m->vert_addr = buffer_address(ctx, m->vbuf);
    m->idx_addr  = buffer_address(ctx, m->ibuf);
    m->vertex_count = vc;
    m->index_count  = ic;

    if (buffer_upload(ctx, m->vbuf, 0, verts, vb.size_bytes, NULL) != STATUS_OK) return false;
    if (buffer_upload(ctx, m->ibuf, 0, idxs, ib.size_bytes, NULL) != STATUS_OK) return false;
    m->valid = true;
    return true;
}

static bool load_sculta_mesh(Ctx *ctx, MgMesh *m, const char *path, bool is_foliage) {
    memset(m, 0, sizeof(*m));
    MuGltfModel mod;
    if (!mu_gltf_load(&mod, path)) {
        fprintf(stderr, "[mossglade] failed to load %s\n", path);
        return false;
    }
    MgVertex *verts = (MgVertex *)malloc((size_t)mod.vertex_count * sizeof(MgVertex));
    if (!verts) { mu_gltf_free(&mod); return false; }

    for (uint32_t i = 0; i < mod.vertex_count; ++i) {
        const MuGltfVertex *gv = &mod.vertices[i];
        verts[i].pos[0] = gv->pos[0];
        verts[i].pos[1] = gv->pos[1];
        verts[i].pos[2] = gv->pos[2];
        verts[i].normal[0] = gv->normal[0];
        verts[i].normal[1] = gv->normal[1];
        verts[i].normal[2] = gv->normal[2];
        /* Height-above-ground in uv.x, soft grounded AO gradient in uv.y */
        verts[i].uv[0] = gv->pos[1];
        float ao = 0.68f + 0.32f * (gv->pos[1] / (mod.bounds_max[1] > 0.2f ? mod.bounds_max[1] : 1.0f));
        if (ao < 0.58f) ao = 0.58f;
        if (ao > 1.0f)  ao = 1.0f;
        verts[i].uv[1] = ao;
        verts[i].color[0] = gv->color[0];
        verts[i].color[1] = gv->color[1];
        verts[i].color[2] = gv->color[2];
        verts[i].color[3] = is_foliage ? (float)TAG_FOLIAGE : (float)TAG_SOLID;
    }

    uint32_t sc = mod.primitive_count < 16 ? mod.primitive_count : 16;
    m->sub_count = sc;
    for (uint32_t i = 0; i < sc; ++i) {
        const MuGltfPrimitive *p = &mod.primitives[i];
        m->subs[i].first_index   = p->first_index;
        m->subs[i].index_count   = p->index_count;
        m->subs[i].vertex_offset = 0;
        m->subs[i].base_color[0] = 1.0f;
        m->subs[i].base_color[1] = 1.0f;
        m->subs[i].base_color[2] = 1.0f;
        m->subs[i].emissive = 0.0f;
        m->subs[i].roughness = 0.8f;
        m->subs[i].tag = is_foliage ? (float)TAG_FOLIAGE : (float)TAG_SOLID;
        if (p->material >= 0 && (uint32_t)p->material < mod.material_count) {
            const MuGltfMaterial *mt = &mod.materials[p->material];
            m->subs[i].base_color[0] = mt->base_color[0];
            m->subs[i].base_color[1] = mt->base_color[1];
            m->subs[i].base_color[2] = mt->base_color[2];
            m->subs[i].emissive = (mt->emissive[0] + mt->emissive[1] + mt->emissive[2]) * 0.333f;
            m->subs[i].roughness = mt->roughness;
            if (strstr(mt->name, "leaf") || strstr(mt->name, "moss") || strstr(mt->name, "stem"))
                m->subs[i].tag = (float)TAG_FOLIAGE;
            else if (strstr(mt->name, "stone") || strstr(mt->name, "rock") || strstr(mt->name, "trim"))
                m->subs[i].tag = (float)TAG_STONE;
            else if (strstr(mt->name, "roof") || strstr(mt->name, "pot"))
                m->subs[i].tag = (float)TAG_ROOF;
            else if (strstr(mt->name, "water"))
                m->subs[i].tag = (float)TAG_WATER;
        }
        /* Bake material baseColor & tag directly into vertices for single fast batched pull */
        uint32_t end_i = p->first_index + p->index_count;
        for (uint32_t k = p->first_index; k < end_i; ++k) {
            uint32_t vi = mod.indices[k];
            if (vi >= mod.vertex_count) continue;
            verts[vi].color[0] = mod.vertices[vi].color[0] * m->subs[i].base_color[0];
            verts[vi].color[1] = mod.vertices[vi].color[1] * m->subs[i].base_color[1];
            verts[vi].color[2] = mod.vertices[vi].color[2] * m->subs[i].base_color[2];
            verts[vi].color[3] = m->subs[i].tag;
        }
    }

    bool ok = upload_mesh(ctx, m, verts, mod.vertex_count, mod.indices, mod.index_count, path);
    free(verts);
    mu_gltf_free(&mod);
    return ok;
}

static bool create_puff_and_bird_meshes(Ctx *ctx, MgRenderer *r) {
    /* Low-poly icosahedron puff for smoke, sparkle motes & blossom petals */
    const float t = (1.0f + sqrtf(5.0f)) * 0.5f;
    const float raw_v[12][3] = {
        {-1,  t, 0}, { 1,  t, 0}, {-1, -t, 0}, { 1, -t, 0},
        { 0, -1, t}, { 0,  1, t}, { 0, -1,-t}, { 0,  1,-t},
        { t,  0,-1}, { t,  0, 1}, {-t,  0,-1}, {-t,  0, 1}
    };
    const uint32_t idx[60] = {
        0,11,5, 0,5,1, 0,1,7, 0,7,10, 0,10,11,
        1,5,9, 5,11,4, 11,10,2, 10,7,6, 7,1,8,
        3,9,4, 3,4,2, 3,2,6, 3,6,8, 3,8,9,
        4,9,5, 2,4,11, 6,2,10, 8,6,7, 9,8,1
    };
    MgVertex pv[12];
    for (int i = 0; i < 12; ++i) {
        float l = sqrtf(raw_v[i][0]*raw_v[i][0] + raw_v[i][1]*raw_v[i][1] + raw_v[i][2]*raw_v[i][2]);
        pv[i].pos[0] = pv[i].normal[0] = raw_v[i][0] / l;
        pv[i].pos[1] = pv[i].normal[1] = raw_v[i][1] / l;
        pv[i].pos[2] = pv[i].normal[2] = raw_v[i][2] / l;
        pv[i].uv[0] = 1.0f; pv[i].uv[1] = 1.0f;
        pv[i].color[0] = pv[i].color[1] = pv[i].color[2] = 1.0f;
        pv[i].color[3] = (float)TAG_SOLID;
    }
    r->puff_mesh.sub_count = 1;
    r->puff_mesh.subs[0] = (MgSubmesh){0, 60, 0, {1,1,1}, 0, 0.9f, TAG_SOLID};
    if (!upload_mesh(ctx, &r->puff_mesh, pv, 12, idx, 60, "mg_puff")) return false;

    /* Simple storybook flying V-bird/butterfly */
    MgVertex bv[6] = {
        {{0.0f,  0.0f,  0.22f}, {0,1,0}, {1,1}, {1,1,1,0}},
        {{0.0f,  0.0f, -0.22f}, {0,1,0}, {1,1}, {1,1,1,0}},
        {{-0.48f, 0.18f, -0.04f},{0,1,0}, {1,1}, {1,1,1,0}},
        {{ 0.48f, 0.18f, -0.04f},{0,1,0}, {1,1}, {1,1,1,0}},
        {{0.0f, -0.06f, 0.0f},  {0,-1,0},{1,1}, {1,1,1,0}},
        {{0.0f,  0.04f, -0.32f},{0,1,0}, {1,1}, {1,1,1,0}}
    };
    uint32_t bi[12] = {0,2,1, 0,1,3, 4,2,0, 4,0,3};
    r->bird_mesh.sub_count = 1;
    r->bird_mesh.subs[0] = (MgSubmesh){0, 12, 0, {1,1,1}, 0, 0.7f, TAG_SOLID};
    return upload_mesh(ctx, &r->bird_mesh, bv, 6, bi, 12, "mg_bird");
}

static bool create_depth(MgRenderer *r, Ctx *ctx, uint32_t w, uint32_t h) {
    ImageDesc dd = {
        .width      = w,
        .height     = h,
        .format     = FORMAT_D32_SFLOAT,
        .usage      = IMAGE_USAGE_DEPTH_ATTACHMENT,
        .debug_name = "mg_depth",
    };
    r->depth_img = create_image(ctx, &dd, &r->depth_view);
    r->win_w = w; r->win_h = h;
    return r->depth_img.h && r->depth_view.h;
}

static void destroy_depth(MgRenderer *r, Ctx *ctx) {
    if (r->depth_view.h) destroy_image_view(ctx, r->depth_view);
    if (r->depth_img.h)  destroy_image(ctx, r->depth_img);
    r->depth_view.h = 0; r->depth_img.h = 0;
}

MgRenderer *mg_render_create(Ctx *ctx, Format color_fmt, uint32_t w, uint32_t h) {
    MgRenderer *r = (MgRenderer *)calloc(1, sizeof(MgRenderer));
    if (!r) return NULL;
    r->color_fmt = color_fmt;
    r->shadow_srv_slot = UINT32_MAX;
    r->shadow_smp_slot = UINT32_MAX;

    r->sh_shadow = create_shader_slang(ctx, "shaders/mg_shadow.slang");
    r->sh_sky    = create_shader_slang(ctx, "shaders/mg_sky.slang");
    r->sh_world  = create_shader_slang(ctx, "shaders/mg_world.slang");
    r->sh_ui     = create_shader_slang(ctx, "shaders/mg_ui.slang");
    if (!r->sh_shadow.h || !r->sh_sky.h || !r->sh_world.h || !r->sh_ui.h) {
        fprintf(stderr, "[mossglade] shader load failed\n");
        free(r); return NULL;
    }

    r->pipe_shadow = create_pipeline(ctx, &(PipelineDesc){
        .shader = r->sh_shadow, .num_colors = 0, .depth_format = FORMAT_D32_SFLOAT,
        .topology_class = TOPOLOGY_CLASS_TRIANGLE, .debug_name = "mg_shadow_pipe"
    });
    r->pipe_sky = create_pipeline(ctx, &(PipelineDesc){
        .shader = r->sh_sky, .num_colors = 1, .color_formats[0] = color_fmt,
        .depth_format = FORMAT_D32_SFLOAT, .topology_class = TOPOLOGY_CLASS_TRIANGLE,
        .debug_name = "mg_sky_pipe"
    });
    r->pipe_world = create_pipeline(ctx, &(PipelineDesc){
        .shader = r->sh_world, .num_colors = 1, .color_formats[0] = color_fmt,
        .depth_format = FORMAT_D32_SFLOAT, .topology_class = TOPOLOGY_CLASS_TRIANGLE,
        .debug_name = "mg_world_pipe"
    });
    r->pipe_world_alpha = create_pipeline(ctx, &(PipelineDesc){
        .shader = r->sh_world, .num_colors = 1, .color_formats[0] = color_fmt,
        .depth_format = FORMAT_D32_SFLOAT, .blend[0] = blend_preset(BLEND_ALPHA),
        .topology_class = TOPOLOGY_CLASS_TRIANGLE, .debug_name = "mg_world_alpha_pipe"
    });
    r->pipe_ui = create_pipeline(ctx, &(PipelineDesc){
        .shader = r->sh_ui, .num_colors = 1, .color_formats[0] = color_fmt,
        .depth_format = FORMAT_D32_SFLOAT, .blend[0] = blend_preset(BLEND_ALPHA),
        .topology_class = TOPOLOGY_CLASS_TRIANGLE, .debug_name = "mg_ui_pipe"
    });

    if (!create_depth(r, ctx, w, h)) { free(r); return NULL; }

    r->shadow_img = create_image(ctx, &(ImageDesc){
        .width = MG_SHADOW_RES, .height = MG_SHADOW_RES, .format = FORMAT_D32_SFLOAT,
        .usage = IMAGE_USAGE_DEPTH_ATTACHMENT | IMAGE_USAGE_SAMPLED,
        .debug_name = "mg_shadow_map"
    }, &r->shadow_view);
    r->shadow_sampler = create_sampler(ctx, &(SamplerDesc){
        .linear_filter = false, .repeat = false, .debug_name = "mg_shadow_smp"
    });
    sampler_bind(ctx, r->shadow_sampler, &r->shadow_smp_slot);
    r->shadow_srv_slot = image_view_srv(ctx, r->shadow_view);
    bindless_flush(ctx);

    static const char *kGlbPaths[MESH_COUNT] = {
        "desktopexamples/moss_assets/glb/oak_tree.glb",
        "desktopexamples/moss_assets/glb/cypress_tree.glb",
        "desktopexamples/moss_assets/glb/bush_cluster.glb",
        "desktopexamples/moss_assets/glb/flower_patch.glb",
        "desktopexamples/moss_assets/glb/chimney.glb",
        "desktopexamples/moss_assets/glb/window_arch.glb",
        "desktopexamples/moss_assets/glb/window_tall.glb",
        "desktopexamples/moss_assets/glb/window_round.glb",
        "desktopexamples/moss_assets/glb/door_arch.glb",
        "desktopexamples/moss_assets/glb/lantern.glb",
        "desktopexamples/moss_assets/glb/banner_flag.glb",
        "desktopexamples/moss_assets/glb/well_fountain.glb",
        "desktopexamples/moss_assets/glb/bench_prop.glb",
        "desktopexamples/moss_assets/glb/mushroom_rocks.glb",
    };
    static const bool kFoliage[MESH_COUNT] = {
        true, true, true, true, false, false, false, false, false, false, false, false, false, false
    };
    for (int i = 0; i < MESH_COUNT; ++i) {
        if (!load_sculta_mesh(ctx, &r->meshes[i], kGlbPaths[i], kFoliage[i])) {
            free(r); return NULL;
        }
    }
    if (!create_puff_and_bird_meshes(ctx, r)) { free(r); return NULL; }

    /* Per-frame dynamic GPU buffers */
    for (uint32_t f = 0; f < MU_VK_FRAMES_IN_FLIGHT; ++f) {
        r->proc_vb[f] = create_buffer(ctx, &(BufferDesc){
            .size_bytes = (uint64_t)MG_MAX_PROC_VERTS * sizeof(MgVertex),
            .usage = BUFFER_USAGE_SHADER_DEVICE_ADDRESS | BUFFER_USAGE_STORAGE,
            .memory = MEM_HOST_UPLOAD, .debug_name = "mg_proc_vb"
        });
        r->proc_ib[f] = create_buffer(ctx, &(BufferDesc){
            .size_bytes = (uint64_t)MG_MAX_PROC_IDXS * sizeof(uint32_t),
            .usage = BUFFER_USAGE_SHADER_DEVICE_ADDRESS | BUFFER_USAGE_STORAGE,
            .memory = MEM_HOST_UPLOAD, .debug_name = "mg_proc_ib"
        });
        r->proc_vmap[f] = (uint8_t *)buffer_map(ctx, r->proc_vb[f]);
        r->proc_imap[f] = (uint8_t *)buffer_map(ctx, r->proc_ib[f]);
        r->proc_vaddr[f] = buffer_address(ctx, r->proc_vb[f]);
        r->proc_iaddr[f] = buffer_address(ctx, r->proc_ib[f]);
        r->proc_vdirty[f] = 1;

        r->ghost_vb[f] = create_buffer(ctx, &(BufferDesc){
            .size_bytes = (uint64_t)MG_GHOST_MAX_V * sizeof(MgVertex),
            .usage = BUFFER_USAGE_SHADER_DEVICE_ADDRESS | BUFFER_USAGE_STORAGE,
            .memory = MEM_HOST_UPLOAD, .debug_name = "mg_ghost_vb"
        });
        r->ghost_ib[f] = create_buffer(ctx, &(BufferDesc){
            .size_bytes = (uint64_t)MG_GHOST_MAX_I * sizeof(uint32_t),
            .usage = BUFFER_USAGE_SHADER_DEVICE_ADDRESS | BUFFER_USAGE_STORAGE,
            .memory = MEM_HOST_UPLOAD, .debug_name = "mg_ghost_ib"
        });
        r->ghost_vmap[f] = (uint8_t *)buffer_map(ctx, r->ghost_vb[f]);
        r->ghost_imap[f] = (uint8_t *)buffer_map(ctx, r->ghost_ib[f]);
        r->ghost_vaddr[f] = buffer_address(ctx, r->ghost_vb[f]);
        r->ghost_iaddr[f] = buffer_address(ctx, r->ghost_ib[f]);

        r->inst_buf[f] = create_buffer(ctx, &(BufferDesc){
            .size_bytes = (uint64_t)MG_MAX_INSTS * sizeof(MgInstance),
            .usage = BUFFER_USAGE_SHADER_DEVICE_ADDRESS | BUFFER_USAGE_STORAGE,
            .memory = MEM_HOST_UPLOAD, .debug_name = "mg_insts"
        });
        r->inst_map[f] = (uint8_t *)buffer_map(ctx, r->inst_buf[f]);
        r->inst_addr[f] = buffer_address(ctx, r->inst_buf[f]);

        r->ui_buf[f] = create_buffer(ctx, &(BufferDesc){
            .size_bytes = (uint64_t)MG_MAX_UI_QUADS * sizeof(MgUiQuadGpu),
            .usage = BUFFER_USAGE_SHADER_DEVICE_ADDRESS | BUFFER_USAGE_STORAGE,
            .memory = MEM_HOST_UPLOAD, .debug_name = "mg_ui"
        });
        r->ui_map[f] = (uint8_t *)buffer_map(ctx, r->ui_buf[f]);
        r->ui_addr[f] = buffer_address(ctx, r->ui_buf[f]);
    }

    if (!mu_slug_init(&r->slug, ctx, color_fmt, FORMAT_D32_SFLOAT, "shaders/mu_slug.slang")) {
        fprintf(stderr, "[mossglade] warning: mu_slug failed\n");
    }
    return r;
}

void mg_render_resize(MgRenderer *r, Ctx *ctx, uint32_t w, uint32_t h) {
    if (!r || w == 0 || h == 0 || (w == r->win_w && h == r->win_h)) return;
    destroy_depth(r, ctx);
    create_depth(r, ctx, w, h);
}

void mg_render_destroy(MgRenderer *r, Ctx *ctx) {
    if (!r) return;
    mu_slug_shutdown(&r->slug, ctx);
    for (uint32_t f = 0; f < MU_VK_FRAMES_IN_FLIGHT; ++f) {
        destroy_buffer(ctx, r->proc_vb[f]);
        destroy_buffer(ctx, r->proc_ib[f]);
        destroy_buffer(ctx, r->ghost_vb[f]);
        destroy_buffer(ctx, r->ghost_ib[f]);
        destroy_buffer(ctx, r->inst_buf[f]);
        destroy_buffer(ctx, r->ui_buf[f]);
    }
    for (int i = 0; i < MESH_COUNT; ++i) {
        if (r->meshes[i].vbuf.h) destroy_buffer(ctx, r->meshes[i].vbuf);
        if (r->meshes[i].ibuf.h) destroy_buffer(ctx, r->meshes[i].ibuf);
    }
    if (r->puff_mesh.vbuf.h) destroy_buffer(ctx, r->puff_mesh.vbuf);
    if (r->puff_mesh.ibuf.h) destroy_buffer(ctx, r->puff_mesh.ibuf);
    if (r->bird_mesh.vbuf.h) destroy_buffer(ctx, r->bird_mesh.vbuf);
    if (r->bird_mesh.ibuf.h) destroy_buffer(ctx, r->bird_mesh.ibuf);
    destroy_buffer(ctx, r->rb_buf);
    destroy_depth(r, ctx);
    destroy_image_view(ctx, r->shadow_view);
    destroy_image(ctx, r->shadow_img);
    if (r->shadow_smp_slot != UINT32_MAX) sampler_unbind(ctx, r->shadow_smp_slot);
    destroy_sampler(ctx, r->shadow_sampler);
    destroy_pipeline(ctx, r->pipe_shadow);
    destroy_pipeline(ctx, r->pipe_sky);
    destroy_pipeline(ctx, r->pipe_world);
    destroy_pipeline(ctx, r->pipe_world_alpha);
    destroy_pipeline(ctx, r->pipe_ui);
    destroy_shader(ctx, r->sh_shadow);
    destroy_shader(ctx, r->sh_sky);
    destroy_shader(ctx, r->sh_world);
    destroy_shader(ctx, r->sh_ui);
    free(r);
}

/* ----------------------------------------------------------------------- */
/* Draw helpers                                                            */
/* ----------------------------------------------------------------------- */

static uint32_t push_inst(MgInstance *dst, uint32_t *cnt, const float m[16],
                          float tr, float tg, float tb, float tag_ovr,
                          float emiss, float gloss, float sway, float alpha) {
    if (*cnt >= MG_MAX_INSTS) return *cnt;
    MgInstance *in = &dst[(*cnt)++];
    memcpy(in->model, m, 64);
    in->tint[0] = tr; in->tint[1] = tg; in->tint[2] = tb; in->tint[3] = tag_ovr;
    in->meta[0] = emiss; in->meta[1] = gloss; in->meta[2] = sway; in->meta[3] = alpha;
    return *cnt - 1;
}

static void draw_mesh_batch(Cmd *cmd, const MgMesh *m, uint64_t inst_base,
                            const MgBatch *b, bool shadow_only) {
    if (!m->valid || b->count == 0) return;
    uint64_t iaddr = inst_base + (uint64_t)b->first * sizeof(MgInstance);
    for (uint32_t s = 0; s < m->sub_count; ++s) {
        const MgSubmesh *sub = &m->subs[s];
        if (sub->index_count == 0) continue;
        MgPushWorld pc = {
            .vert_addr     = m->vert_addr,
            .idx_addr      = m->idx_addr,
            .inst_addr     = iaddr,
            .first_index   = sub->first_index,
            .vertex_offset = sub->vertex_offset,
            .sub_emissive  = shadow_only ? 0.0f : sub->emissive,
            .sub_gloss     = shadow_only ? 0.0f : (1.0f - sub->roughness),
        };
        cmd_push_constants(cmd, 0, &pc, sizeof(pc));
        cmd_draw(cmd, sub->index_count, b->count, 0, 0);
    }
}

static void push_ui_rect(MgUiQuadGpu *uq, uint32_t *cnt,
                         float x, float y, float w, float h,
                         float cr, float cg, float cb, float ca,
                         float br, float bg, float bb, float ba,
                         float radius, float bw, float sw, float sh) {
    if (*cnt >= MG_MAX_UI_QUADS) return;
    MgUiQuadGpu *q = &uq[(*cnt)++];
    q->rect[0] = x / sw; q->rect[1] = y / sh; q->rect[2] = w / sw; q->rect[3] = h / sh;
    q->color[0] = cr; q->color[1] = cg; q->color[2] = cb; q->color[3] = ca;
    q->border[0] = br; q->border[1] = bg; q->border[2] = bb; q->border[3] = ba;
    q->params[0] = radius; q->params[1] = bw; q->params[2] = sw; q->params[3] = sh;
}

void mg_render_frame(MgRenderer *r, Ctx *ctx, Cmd *cmd, MgGame *g, ImageView swap_view,
                     uint32_t slot, uint32_t w, uint32_t h, bool hide_ghost) {
    bool capture_pixels = hide_ghost;

    /* Sync procedural geometry into this frame's triple-buffered host arena */
    if (g->proc_vcount != r->last_vcount || g->proc_icount != r->last_icount || r->proc_vdirty[slot]) {
        for (uint32_t f = 0; f < MU_VK_FRAMES_IN_FLIGHT; ++f) r->proc_vdirty[f] = 1;
        r->last_vcount = g->proc_vcount;
        r->last_icount = g->proc_icount;
    }
    if (r->proc_vdirty[slot] && g->proc_vcount > 0) {
        memcpy(r->proc_vmap[slot], g->proc_verts, (size_t)g->proc_vcount * sizeof(MgVertex));
        memcpy(r->proc_imap[slot], g->proc_idxs,  (size_t)g->proc_icount * sizeof(uint32_t));
        r->proc_vdirty[slot] = 0;
    }

    /* Build live ghost preview geometry + attachments */
    uint32_t gv_cnt = 0, gi_cnt = 0;
    MgAttach ghost_att[MG_GHOST_MAX_ATT];
    int ghost_att_cnt = 0;
    if (!capture_pixels) {
        mg_append_ghost_mesh(g, (MgVertex *)r->ghost_vmap[slot], &gv_cnt, MG_GHOST_MAX_V,
                             (uint32_t *)r->ghost_imap[slot], &gi_cnt, MG_GHOST_MAX_I,
                             ghost_att, &ghost_att_cnt, MG_GHOST_MAX_ATT);
    }

    /* Gather instances */
    MgInstance *insts = (MgInstance *)r->inst_map[slot];
    uint32_t inst_cnt = 0;
    float idm[16];
    mat4_identity(idm);

    uint32_t idx_ident = push_inst(insts, &inst_cnt, idm, 1,1,1, -1.0f, 0.0f, 0.0f, 0.0f, 1.0f);
    uint32_t idx_ghost = push_inst(insts, &inst_cnt, idm, 1.0f, 0.94f, 0.72f, (float)TAG_SOLID, 0.25f, 0.0f, 0.0f, 0.56f);

    /* Group sculta mesh instances by mesh id */
    static const uint8_t prop_to_mesh[PROP_KIND_COUNT] = {
        MESH_OAK, MESH_CYPRESS, MESH_BUSH, MESH_FLOWERS,
        MESH_LANTERN, MESH_WELL, MESH_BENCH, MESH_ROCKS
    };
    MgBatch b_mesh[MESH_COUNT];
    memset(b_mesh, 0, sizeof(b_mesh));

    /* Collect into temp bucket arrays to keep draw calls batched! */
    static MgInstance s_buckets[MESH_COUNT][512];
    static int s_bcount[MESH_COUNT];
    memset(s_bcount, 0, sizeof(s_bcount));

    for (int i = 0; i < g->prop_count; ++i) {
        const MgProp *p = &g->props[i];
        if (!p->alive) continue;
        uint8_t mid = prop_to_mesh[p->kind % PROP_KIND_COUNT];
        if (s_bcount[mid] >= 512) continue;
        float sc = p->scale * p->pop;
        float y = mg_terrain_height(g, p->x, p->z) - 0.06f;
        float m[16];
        mat4_trs(m, p->x, y, p->z, p->yaw, sc, sc * (0.94f + 0.06f * p->pop), sc);
        float sway = (mid <= MESH_FLOWERS) ? 0.95f : 0.0f;
        float emiss = (mid == MESH_LANTERN) ? 1.0f : 0.0f;
        MgInstance *dst = &s_buckets[mid][s_bcount[mid]++];
        memcpy(dst->model, m, 64);
        dst->tint[0] = dst->tint[1] = dst->tint[2] = 1.0f; dst->tint[3] = -1.0f;
        dst->meta[0] = emiss; dst->meta[1] = 0.0f; dst->meta[2] = sway; dst->meta[3] = 1.0f;
    }

    /* Player-placed interactive windows with springy pop-in & warm dusk glow! */
    static const uint8_t win_to_mesh[3] = { MESH_WINDOW, MESH_WINDOW_TALL, MESH_WINDOW_ROUND };
    for (int i = 0; i < g->window_count; ++i) {
        const MgWindow *wn = &g->windows[i];
        if (!wn->alive) continue;
        uint8_t mid = win_to_mesh[wn->style % 3u];
        if (s_bcount[mid] >= 512) continue;
        float sc = wn->scale * wn->pop;
        float m[16];
        mat4_trs(m, wn->x, wn->y, wn->z, wn->yaw, sc, sc, sc);
        MgInstance *dst = &s_buckets[mid][s_bcount[mid]++];
        memcpy(dst->model, m, 64);
        dst->tint[0] = dst->tint[1] = dst->tint[2] = 1.0f; dst->tint[3] = -1.0f;
        dst->meta[0] = 1.0f; dst->meta[1] = 0.0f; dst->meta[2] = 0.0f; dst->meta[3] = 1.0f;
    }

    for (int i = 0; i < g->attach_count; ++i) {
        const MgAttach *a = &g->attaches[i];
        uint8_t mid = a->mesh_id;
        if (mid >= MESH_COUNT || s_bcount[mid] >= 512) continue;
        float m[16];
        mat4_trs(m, a->x, a->y, a->z, a->yaw, a->scale, a->scale, a->scale);
        MgInstance *dst = &s_buckets[mid][s_bcount[mid]++];
        memcpy(dst->model, m, 64);
        dst->tint[0] = a->tint[0]; dst->tint[1] = a->tint[1]; dst->tint[2] = a->tint[2];
        dst->tint[3] = -1.0f;
        dst->meta[0] = a->emissive; dst->meta[1] = 0.0f; dst->meta[2] = a->sway; dst->meta[3] = a->alpha;
    }

    for (int mid = 0; mid < MESH_COUNT; ++mid) {
        b_mesh[mid].first = inst_cnt;
        for (int k = 0; k < s_bcount[mid] && inst_cnt < MG_MAX_INSTS; ++k) {
            insts[inst_cnt++] = s_buckets[mid][k];
        }
        b_mesh[mid].count = inst_cnt - b_mesh[mid].first;
    }

    /* Ghost prop preview instances */
    MgBatch b_ghost_att = { inst_cnt, 0 };
    uint8_t ghost_mid = MESH_OAK;
    for (int i = 0; i < ghost_att_cnt && inst_cnt < MG_MAX_INSTS; ++i) {
        const MgAttach *a = &ghost_att[i];
        ghost_mid = a->mesh_id;
        float m[16];
        mat4_trs(m, a->x, a->y, a->z, a->yaw, a->scale, a->scale, a->scale);
        push_inst(insts, &inst_cnt, m, a->tint[0], a->tint[1], a->tint[2], -1.0f, 0.3f, 0.0f, 0.0f, a->alpha);
        b_ghost_att.count++;
    }

    /* Smoke puffs, sparkles, petals & golden firefly/pollen motes */
    MgBatch b_smoke = { inst_cnt, 0 };
    for (int i = 0; i < MG_MAX_PARTICLES; ++i) {
        const MgParticle *p = &g->particles[i];
        if (!p->alive || p->kind != 1) continue;
        float u = p->life / p->max_life;
        float sc = p->size * (1.25f - 0.5f * u);
        float m[16];
        mat4_trs(m, p->x, p->y, p->z, 0.0f, sc, sc, sc);
        push_inst(insts, &inst_cnt, m, p->color[0], p->color[1], p->color[2], (float)TAG_SMOKE,
                  0.0f, 0.0f, 0.0f, u * 0.58f);
        b_smoke.count++;
    }
    MgBatch b_spark = { inst_cnt, 0 };
    for (int i = 0; i < MG_MAX_PARTICLES; ++i) {
        const MgParticle *p = &g->particles[i];
        if (!p->alive || p->kind == 1) continue;
        float u = p->life / p->max_life;
        float sc = p->size * u;
        float m[16];
        mat4_trs(m, p->x, p->y, p->z, g->time * 2.0f, sc, sc, sc);
        float em = (p->kind == 0) ? 1.8f : 0.0f;
        push_inst(insts, &inst_cnt, m, p->color[0], p->color[1], p->color[2], (float)TAG_SOLID,
                  em, 0.0f, 0.0f, 1.0f);
        b_spark.count++;
    }
    for (int i = 0; i < MG_MAX_MOTES; ++i) {
        const MgMote *mt = &g->motes[i];
        float x = mt->x + sinf(g->time * mt->speed + mt->phase) * 1.4f;
        float y = mt->y + cosf(g->time * mt->speed * 1.3f + mt->phase) * 0.6f;
        float z = mt->z + cosf(g->time * mt->speed * 0.8f + mt->phase) * 1.2f;
        float pulse = 0.032f + 0.018f * sinf(g->time * 2.6f + mt->phase);
        float m[16];
        mat4_trs(m, x, y, z, 0.0f, pulse, pulse, pulse);
        push_inst(insts, &inst_cnt, m, 1.0f, 0.90f, 0.55f, (float)TAG_SOLID, 2.2f, 0.0f, 0.0f, 1.0f);
        b_spark.count++;
    }

    /* Circling birds / fluttering butterflies */
    MgBatch b_birds = { inst_cnt, 0 };
    for (int i = 0; i < MG_MAX_BIRDS; ++i) {
        const MgBird *b = &g->birds[i];
        float a = g->time * b->speed + b->phase;
        float bx = b->cx + cosf(a) * b->radius;
        float bz = b->cz + sinf(a) * b->radius;
        float by = b->cy + sinf(a * 2.0f + b->phase) * 0.45f;
        float flap = 0.55f + 0.65f * fabsf(sinf(g->time * b->flap_speed + b->phase));
        float sc = (i < 6) ? 0.95f : 0.48f;
        float m[16];
        mat4_trs(m, bx, by, bz, -a, sc, sc * flap, sc);
        push_inst(insts, &inst_cnt, m, b->color[0], b->color[1], b->color[2], (float)TAG_SOLID,
                  0.0f, 0.0f, 0.0f, 1.0f);
        b_birds.count++;
    }

    /* Camera & Mood UBO */
    const MgMoodPreset *mood = &g_mg_moods[g->mood % MG_MOOD_COUNT];
    float eye[3], tgt[3], up[3] = {0, 1, 0};
    get_cam_eye(g, eye, tgt);
    float view[16], proj[16], vp[16], ivp[16];
    mat4_look_at(view, eye, tgt, up);
    mat4_persp_revz(proj, 0.72f, (float)w / (float)h, 0.25f);
    mat4_mul(vp, proj, view);
    mat4_invert(ivp, vp);

    float ld[3] = {mood->sun_dir[0], mood->sun_dir[1], mood->sun_dir[2]};
    float ll = sqrtf(ld[0]*ld[0] + ld[1]*ld[1] + ld[2]*ld[2]);
    ld[0] /= ll; ld[1] /= ll; ld[2] /= ll;
    float s_eye[3] = {ld[0] * 38.0f, ld[1] * 38.0f, ld[2] * 38.0f};
    float s_tgt[3] = {0.0f, 0.5f, 0.0f};
    float lview[16], lproj[16], lvp[16];
    mat4_look_at(lview, s_eye, s_tgt, up);
    mat4_ortho_revz(lproj, -24.0f, 24.0f, -24.0f, 24.0f, 2.0f, 92.0f);
    mat4_mul(lvp, lproj, lview);

    MgFrameUbo ubo;
    memcpy(ubo.view_proj, vp, 64);
    memcpy(ubo.light_vp, lvp, 64);
    memcpy(ubo.inv_view_proj, ivp, 64);
    ubo.sun_dir_time[0] = ld[0]; ubo.sun_dir_time[1] = ld[1]; ubo.sun_dir_time[2] = ld[2]; ubo.sun_dir_time[3] = g->time;
    ubo.sun_color_dusk[0] = mood->sun_color[0]; ubo.sun_color_dusk[1] = mood->sun_color[1]; ubo.sun_color_dusk[2] = mood->sun_color[2]; ubo.sun_color_dusk[3] = mood->dusk;
    float srv_f, smp_f;
    memcpy(&srv_f, &r->shadow_srv_slot, 4);
    memcpy(&smp_f, &r->shadow_smp_slot, 4);
    ubo.sky_top_shadow[0] = mood->sky_top[0]; ubo.sky_top_shadow[1] = mood->sky_top[1]; ubo.sky_top_shadow[2] = mood->sky_top[2]; ubo.sky_top_shadow[3] = srv_f;
    ubo.sky_hor_samp[0] = mood->sky_hor[0]; ubo.sky_hor_samp[1] = mood->sky_hor[1]; ubo.sky_hor_samp[2] = mood->sky_hor[2]; ubo.sky_hor_samp[3] = smp_f;
    ubo.cam_pos_fog[0] = eye[0]; ubo.cam_pos_fog[1] = eye[1]; ubo.cam_pos_fog[2] = eye[2]; ubo.cam_pos_fog[3] = mood->fog_density;
    ubo.fog_color_warm[0] = mood->fog_color[0]; ubo.fog_color_warm[1] = mood->fog_color[1]; ubo.fog_color_warm[2] = mood->fog_color[2]; ubo.fog_color_warm[3] = mood->glow_mul;

    Slice ubo_slice = {0};
    if (!uniform_push(ctx, &ubo, sizeof(ubo), &ubo_slice)) return;

    uint64_t ibase = r->inst_addr[slot];

    /* ------------------------------------------------------------------- */
    /* Pass 1: 2048x2048 reverse-Z soft directional shadow map             */
    /* ------------------------------------------------------------------- */
    ImageBarrier sb_in = {
        .img = r->shadow_img, .aspect = ASPECT_DEPTH,
        .src_stage = STAGE_FRAGMENT_SHADER, .src_access = ACCESS_SHADER_SAMPLED_READ,
        .dst_stage = STAGE_EARLY_FRAGMENT_TESTS | STAGE_LATE_FRAGMENT_TESTS,
        .dst_access = ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE,
        .new_layout = LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
    };
    cmd_barrier(cmd, &(BarrierDesc){ .images = &sb_in, .num_image_barriers = 1 });

    pass_begin(cmd, &(PassDesc){
        .num_colors = 0,
        .depth = { .view = r->shadow_view, .load = LOAD_OP_CLEAR, .store = STORE_OP_STORE,
                   .final_layout = LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, .depth_clear = 0.0f }
    });
    cmd_bind_pipeline(cmd, r->pipe_shadow);
    cmd_bind_frame_uniform(cmd, ubo_slice);
    DrawState st_sh = { .cull = CULL_NONE, .depth_compare = COMPARE_GREATER };
    cmd_set_state(cmd, &st_sh);

    if (g->terr_icount > 0) {
        MgPushWorld pc = { r->proc_vaddr[slot], r->proc_iaddr[slot], ibase + idx_ident * sizeof(MgInstance), 0, 0, 0, 0 };
        cmd_push_constants(cmd, 0, &pc, sizeof(pc));
        cmd_draw(cmd, g->terr_icount, 1, 0, 0);
    }
    if (g->arch_icount > 0) {
        MgPushWorld pc = { r->proc_vaddr[slot], r->proc_iaddr[slot], ibase + idx_ident * sizeof(MgInstance), g->arch_ifirst, 0, 0, 0 };
        cmd_push_constants(cmd, 0, &pc, sizeof(pc));
        cmd_draw(cmd, g->arch_icount, 1, 0, 0);
    }
    for (int i = 0; i < MESH_COUNT; ++i) {
        draw_mesh_batch(cmd, &r->meshes[i], ibase, &b_mesh[i], true);
    }
    pass_end(cmd);

    ImageBarrier sb_out = {
        .img = r->shadow_img, .aspect = ASPECT_DEPTH,
        .src_stage = STAGE_LATE_FRAGMENT_TESTS, .src_access = ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE,
        .dst_stage = STAGE_FRAGMENT_SHADER, .dst_access = ACCESS_SHADER_SAMPLED_READ,
        .new_layout = LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
    };
    cmd_barrier(cmd, &(BarrierDesc){ .images = &sb_out, .num_image_barriers = 1 });

    /* ------------------------------------------------------------------- */
    /* Pass 2: Storybook Sky + World + Ghost + Soft Smoke + Cozy HUD       */
    /* ------------------------------------------------------------------- */
    pass_begin(cmd, &(PassDesc){
        .num_colors = 1,
        .colors[0] = {
            .view = swap_view, .load = LOAD_OP_CLEAR, .store = STORE_OP_STORE,
            .final_layout = LAYOUT_PRESENT_SRC_KHR,
            .clear = { mood->sky_hor[0], mood->sky_hor[1], mood->sky_hor[2], 1.0f }
        },
        .depth = {
            .view = r->depth_view, .load = LOAD_OP_CLEAR, .store = STORE_OP_STORE,
            .final_layout = LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, .depth_clear = 0.0f
        }
    });

    /* Sky dome full-screen triangle behind everything */
    cmd_bind_pipeline(cmd, r->pipe_sky);
    cmd_bind_frame_uniform(cmd, ubo_slice);
    DrawState st_sky = { .cull = CULL_NONE, .depth_compare = COMPARE_ALWAYS, .depth_write_off = 1 };
    cmd_set_state(cmd, &st_sky);
    cmd_draw(cmd, 3, 1, 0, 0);

    /* Opaque world geometry */
    cmd_bind_pipeline(cmd, r->pipe_world);
    cmd_bind_frame_uniform(cmd, ubo_slice);
    DrawState st_wo = { .cull = CULL_NONE, .depth_compare = COMPARE_GREATER };
    cmd_set_state(cmd, &st_wo);

    if (g->terr_icount > 0) {
        MgPushWorld pc = { r->proc_vaddr[slot], r->proc_iaddr[slot], ibase + idx_ident * sizeof(MgInstance), 0, 0, 0, 0 };
        cmd_push_constants(cmd, 0, &pc, sizeof(pc));
        cmd_draw(cmd, g->terr_icount, 1, 0, 0);
    }
    if (g->water_icount > 0) {
        MgPushWorld pc = { r->proc_vaddr[slot], r->proc_iaddr[slot], ibase + idx_ident * sizeof(MgInstance), g->water_ifirst, 0, 0, 0.85f };
        cmd_push_constants(cmd, 0, &pc, sizeof(pc));
        cmd_draw(cmd, g->water_icount, 1, 0, 0);
    }
    if (g->arch_icount > 0) {
        MgPushWorld pc = { r->proc_vaddr[slot], r->proc_iaddr[slot], ibase + idx_ident * sizeof(MgInstance), g->arch_ifirst, 0, 0, 0 };
        cmd_push_constants(cmd, 0, &pc, sizeof(pc));
        cmd_draw(cmd, g->arch_icount, 1, 0, 0);
    }
    for (int i = 0; i < MESH_COUNT; ++i) {
        draw_mesh_batch(cmd, &r->meshes[i], ibase, &b_mesh[i], false);
    }
    draw_mesh_batch(cmd, &r->puff_mesh, ibase, &b_spark, false);
    draw_mesh_batch(cmd, &r->bird_mesh, ibase, &b_birds, false);

    /* Translucent chimney smoke puffs & magical build ghost preview */
    cmd_bind_pipeline(cmd, r->pipe_world_alpha);
    cmd_bind_frame_uniform(cmd, ubo_slice);
    DrawState st_al = { .cull = CULL_NONE, .depth_compare = COMPARE_GREATER, .depth_write_off = 1 };
    cmd_set_state(cmd, &st_al);
    draw_mesh_batch(cmd, &r->puff_mesh, ibase, &b_smoke, false);
    if (gi_cnt > 0) {
        MgPushWorld pc = { r->ghost_vaddr[slot], r->ghost_iaddr[slot], ibase + idx_ghost * sizeof(MgInstance), 0, 0, 0.25f, 0 };
        cmd_push_constants(cmd, 0, &pc, sizeof(pc));
        cmd_draw(cmd, gi_cnt, 1, 0, 0);
    }
    if (b_ghost_att.count > 0) {
        draw_mesh_batch(cmd, &r->meshes[ghost_mid], ibase, &b_ghost_att, false);
    }

    /* Cozy minimalist parchment-and-moss bottom toolbar */
    float sw = (float)w, sh = (float)h;
    MgUiQuadGpu *uq = (MgUiQuadGpu *)r->ui_map[slot];
    uint32_t uqn = 0;

    float bar_pad = 10.0f;
    float btn_step = fminf(84.0f, (sw - 40.0f) / (float)(TOOL_COUNT + 2));
    float btn_w = btn_step - 6.0f;
    float bar_w = btn_step * (float)(TOOL_COUNT + 2) + bar_pad * 2.0f;
    float bar_x = (sw - bar_w) * 0.5f;
    float bar_y = sh - 66.0f;

    /* Top-left storybook title pill */
    push_ui_rect(uq, &uqn, 16, 14, 178, 36, 0.03f, 0.025f, 0.02f, 0.78f, 0.90f, 0.74f, 0.46f, 0.70f, 18, 1.2f, sw, sh);
    /* Top-right mood badge */
    push_ui_rect(uq, &uqn, sw - 196, 14, 180, 36, 0.03f, 0.025f, 0.02f, 0.78f, 0.90f, 0.74f, 0.46f, 0.70f, 18, 1.2f, sw, sh);

    /* Bottom floating build dock */
    push_ui_rect(uq, &uqn, bar_x, bar_y, bar_w, 52, 0.03f, 0.025f, 0.02f, 0.84f, 0.90f, 0.74f, 0.46f, 0.72f, 22, 1.4f, sw, sh);
    for (int i = 0; i < TOOL_COUNT; ++i) {
        bool act = ((int)g->tool == i);
        float bx = bar_x + bar_pad + (float)i * btn_step + 3.0f;
        push_ui_rect(uq, &uqn, bx, bar_y + 7.0f, btn_w, 38.0f,
                     act ? 0.82f : 0.08f, act ? 0.56f : 0.07f, act ? 0.22f : 0.06f, act ? 0.96f : 0.76f,
                     act ? 1.00f : 0.62f, act ? 0.88f : 0.52f, act ? 0.56f : 0.36f, 0.75f,
                     14, act ? 1.8f : 1.0f, sw, sh);
    }
    /* Palette swatch button */
    const MgPalette *pal = &g_mg_palettes[g->palette % MG_PALETTE_COUNT];
    float px = bar_x + bar_pad + (float)TOOL_COUNT * btn_step + 3.0f;
    push_ui_rect(uq, &uqn, px, bar_y + 7.0f, btn_w, 38.0f,
                 pal->wall_col[0], pal->wall_col[1], pal->wall_col[2], 0.94f,
                 pal->roof_col[0], pal->roof_col[1], pal->roof_col[2], 1.0f,
                 14, 3.0f, sw, sh);
    /* Undo button */
    float ux = bar_x + bar_pad + (float)(TOOL_COUNT + 1) * btn_step + 3.0f;
    push_ui_rect(uq, &uqn, ux, bar_y + 7.0f, btn_w, 38.0f,
                 0.22f, 0.20f, 0.17f, 0.68f, 0.68f, 0.62f, 0.50f, 0.60f, 14, 1.0f, sw, sh);

    /* Subtle toast pill */
    float toast_w = fminf(520.0f, sw - 28.0f);
    if (g->toast_timer > 0.0f && g->toast[0]) {
        push_ui_rect(uq, &uqn, (sw - toast_w) * 0.5f, 60, toast_w, 30,
                     0.03f, 0.025f, 0.02f, 0.78f, 0.90f, 0.74f, 0.46f, 0.62f, 15, 1.0f, sw, sh);
    }

    if (uqn > 0) {
        cmd_bind_pipeline(cmd, r->pipe_ui);
        DrawState st_ui = { .cull = CULL_NONE, .depth_compare = COMPARE_ALWAYS, .depth_write_off = 1 };
        cmd_set_state(cmd, &st_ui);
        MgPushUi upc = { .quads_addr = r->ui_addr[slot] };
        cmd_push_constants(cmd, 0, &upc, sizeof(upc));
        cmd_draw(cmd, 6, uqn, 0, 0);
    }

    /* Crisp vector SDF typography via mu_slug */
    mu_slug_begin(&r->slug, slot);
    mu_slug_text_2d(&r->slug, "MOSSGLADE", 34, 38, 17.5f, SLUG_FX_SHADOW,
                    0.99f, 0.93f, 0.78f, 1.0f, 0.1f, 0.08f, 0.05f, 0.0f, false);
    mu_slug_text_2d(&r->slug, mood->name, sw - 106, 37, 13.5f, SLUG_FX_SHADOW,
                    0.99f, 0.90f, 0.68f, 1.0f, 0.1f, 0.08f, 0.05f, 0.0f, true);

    static const char *kLabels[TOOL_COUNT] = {
        "Wall", "House", "Tower", "Window", "Path", "Garden", "Props", "Hills", "Erase"
    };
    float lbl_sz = fmaxf(10.5f, fminf(13.0f, btn_w * 0.17f));
    for (int i = 0; i < TOOL_COUNT; ++i) {
        bool act = ((int)g->tool == i);
        float bx = bar_x + bar_pad + (float)i * btn_step + 3.0f + btn_w * 0.5f;
        mu_slug_text_2d(&r->slug, kLabels[i], bx, bar_y + 31.0f, lbl_sz, SLUG_FX_SHADOW,
                        act ? 0.16f : 0.98f, act ? 0.12f : 0.93f, act ? 0.08f : 0.80f, 1.0f,
                        0.0f, 0.0f, 0.0f, 0.0f, true);
    }
    mu_slug_text_2d(&r->slug, "Tint", px + btn_w * 0.5f, bar_y + 31.0f, lbl_sz, SLUG_FX_SHADOW,
                    0.18f, 0.14f, 0.10f, 1.0f, 0,0,0,0, true);
    mu_slug_text_2d(&r->slug, "Undo", ux + btn_w * 0.5f, bar_y + 31.0f, lbl_sz, SLUG_FX_SHADOW,
                    0.98f, 0.93f, 0.80f, 1.0f, 0,0,0,0, true);

    if (g->toast_timer > 0.0f && g->toast[0]) {
        mu_slug_text_2d(&r->slug, g->toast, sw * 0.5f, 80, fminf(12.5f, toast_w * 0.025f), SLUG_FX_SHADOW,
                        0.99f, 0.94f, 0.82f, 1.0f, 0.1f, 0.08f, 0.05f, 0.0f, true);
    }

    float cam_right[3] = { view[0], view[4], view[8] };
    float cam_up[3]    = { view[1], view[5], view[9] };
    mu_slug_flush(&r->slug, ctx, cmd, vp, cam_right, cam_up, sw, sh, g->time);
    pass_end(cmd);
}
