#include "game.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SV_PI 3.14159265359f
#define SV_SHADOW_RES 2048u
#define SV_INST_CAP 4096u

typedef struct SvPushWorld {
    uint64_t vert_addr;
    uint64_t idx_addr;
    uint64_t inst_addr;
    uint32_t first_index;
    uint32_t vertex_offset;
    float    sub_emissive;
    float    sub_gloss;
} SvPushWorld;

typedef struct SvPushUi {
    uint64_t quads_addr;
    uint32_t pad0;
    uint32_t pad1;
} SvPushUi;

/* ----------------------------------------------------------------------- */
/* Minimal column-major math helpers (reverse-Z depth [1 near .. 0 far])   */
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

static void mat4_trs_y(float out[16], float tx, float ty, float tz, float yaw, float sx, float sy, float sz) {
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
    out[14] = zn; /* infinite far plane reverse-Z: z_ndc = zn / -z_view */
}

static void mat4_ortho_revz(float out[16], float l, float r, float b, float t, float zn, float zf) {
    memset(out, 0, 16 * sizeof(float));
    out[0]  = 2.0f / (r - l);
    out[5]  = 2.0f / (t - b);
    out[10] = 1.0f / (zf - zn); /* reverse-Z: near -> 1, far -> 0 */
    out[12] = -(r + l) / (r - l);
    out[13] = -(t + b) / (t - b);
    out[14] = zf / (zf - zn);
    out[15] = 1.0f;
}

/* ----------------------------------------------------------------------- */
/* GPU mesh upload helpers                                                 */
/* ----------------------------------------------------------------------- */

static bool upload_mesh_buffers(Ctx *ctx, SvMesh *m, const SvVertex *verts, uint32_t vcount,
                                const uint32_t *idxs, uint32_t icount, const char *name) {
    BufferDesc vb = {
        .size_bytes = (uint64_t)vcount * sizeof(SvVertex),
        .usage      = BUFFER_USAGE_SHADER_DEVICE_ADDRESS | BUFFER_USAGE_STORAGE | BUFFER_USAGE_TRANSFER_DST,
        .memory     = MEM_DEVICE_LOCAL,
        .debug_name = name,
    };
    BufferDesc ib = {
        .size_bytes = (uint64_t)icount * sizeof(uint32_t),
        .usage      = BUFFER_USAGE_SHADER_DEVICE_ADDRESS | BUFFER_USAGE_STORAGE | BUFFER_USAGE_TRANSFER_DST,
        .memory     = MEM_DEVICE_LOCAL,
        .debug_name = name,
    };
    m->vbuf = create_buffer(ctx, &vb);
    m->ibuf = create_buffer(ctx, &ib);
    if (!m->vbuf.h || !m->ibuf.h) return false;

    if (buffer_upload(ctx, m->vbuf, 0, verts, vb.size_bytes, NULL) != STATUS_OK) return false;
    if (buffer_upload(ctx, m->ibuf, 0, idxs, ib.size_bytes, NULL) != STATUS_OK) return false;

    m->vaddr = buffer_address(ctx, m->vbuf);
    m->iaddr = buffer_address(ctx, m->ibuf);
    return true;
}

static bool load_sculta_glb(Ctx *ctx, SvMesh *out, const char *path) {
    MuGltfModel mod;
    if (!mu_gltf_load(&mod, path)) {
        fprintf(stderr, "[sunbeam] failed to load GLB: %s\n", path);
        return false;
    }

    SvVertex *verts = (SvVertex *)malloc((size_t)mod.vertex_count * sizeof(SvVertex));
    if (!verts) { mu_gltf_free(&mod); return false; }

    for (uint32_t i = 0; i < mod.vertex_count; ++i) {
        const MuGltfVertex *src = &mod.vertices[i];
        memcpy(verts[i].pos, src->pos, sizeof(src->pos));
        memcpy(verts[i].normal, src->normal, sizeof(src->normal));
        memcpy(verts[i].uv, src->uv, sizeof(src->uv));
        memcpy(verts[i].color, src->color, sizeof(src->color));
    }

    uint32_t pcount = mod.primitive_count;
    if (pcount > SV_MAX_SUBMESHES) pcount = SV_MAX_SUBMESHES;
    out->sub_count = pcount;
    for (uint32_t i = 0; i < pcount; ++i) {
        const MuGltfPrimitive *p = &mod.primitives[i];
        SvSubMesh *sm = &out->subs[i];
        sm->first_index = p->first_index;
        sm->index_count = p->index_count;
        sm->vertex_offset = 0; /* mu_gltf flattens indices relative to full vertex array */
        sm->color[0] = sm->color[1] = sm->color[2] = sm->color[3] = 1.0f;
        sm->metallic = 0.0f;
        sm->roughness = 0.7f;
        sm->emissive = false;
        sm->is_water = false;

        if (p->material >= 0 && (uint32_t)p->material < mod.material_count) {
            const MuGltfMaterial *mat = &mod.materials[p->material];
            memcpy(sm->color, mat->base_color, sizeof(sm->color));
            sm->metallic = mat->metallic;
            sm->roughness = mat->roughness;
            if (mat->emissive[0] + mat->emissive[1] + mat->emissive[2] > 0.1f) {
                sm->emissive = true;
            }
            if (strstr(mat->name, "water") != NULL) sm->is_water = true;
        }
        /* Bake material color into vertices for crisp single-array rendering */
        for (uint32_t k = 0; k < p->vertex_count; ++k) {
            uint32_t vi = p->first_vertex + k;
            if (vi < mod.vertex_count) {
                verts[vi].color[0] *= sm->color[0];
                verts[vi].color[1] *= sm->color[1];
                verts[vi].color[2] *= sm->color[2];
            }
        }
    }
    memcpy(out->bounds_min, mod.bounds_min, sizeof(out->bounds_min));
    memcpy(out->bounds_max, mod.bounds_max, sizeof(out->bounds_max));

    bool ok = upload_mesh_buffers(ctx, out, verts, mod.vertex_count, mod.indices, mod.index_count, path);
    free(verts);
    mu_gltf_free(&mod);
    return ok;
}

/* ----------------------------------------------------------------------- */
/* Procedural sculpted valley terrain & shimmering turquoise canal         */
/* ----------------------------------------------------------------------- */

static void push_quad(SvVertex **vptr, uint32_t *vcount, uint32_t *vcap,
                      uint32_t **iptr, uint32_t *icount, uint32_t *icap,
                      const float p0[3], const float p1[3], const float p2[3], const float p3[3],
                      const float n[3], const float col[3]) {
    if (*vcount + 4 > *vcap) {
        *vcap = *vcap ? (*vcap * 2) : 4096;
        *vptr = (SvVertex *)realloc(*vptr, (size_t)(*vcap) * sizeof(SvVertex));
    }
    if (*icount + 6 > *icap) {
        *icap = *icap ? (*icap * 2) : 6144;
        *iptr = (uint32_t *)realloc(*iptr, (size_t)(*icap) * sizeof(uint32_t));
    }
    uint32_t base = *vcount;
    const float *pts[4] = { p0, p1, p2, p3 };
    for (int k = 0; k < 4; ++k) {
        SvVertex *v = &(*vptr)[base + k];
        memcpy(v->pos, pts[k], 12);
        memcpy(v->normal, n, 12);
        v->uv[0] = (k == 1 || k == 2) ? 1.0f : 0.0f;
        v->uv[1] = (k >= 2) ? 1.0f : 0.0f;
        v->color[0] = col[0]; v->color[1] = col[1]; v->color[2] = col[2]; v->color[3] = 1.0f;
    }
    *vcount += 4;
    uint32_t *id = &(*iptr)[*icount];
    id[0] = base + 0; id[1] = base + 1; id[2] = base + 2;
    id[3] = base + 0; id[4] = base + 2; id[5] = base + 3;
    *icount += 6;
}

static inline float srgb_to_lin(float c) {
    return (c <= 0.04045f) ? (c / 12.92f) : powf((c + 0.055f) / 1.055f, 2.4f);
}

static bool build_terrain_meshes(Ctx *ctx, SvRenderer *r, const SvGame *g) {
    SvVertex *tv = NULL; uint32_t tvc = 0, tvcap = 0;
    uint32_t *ti = NULL; uint32_t tic = 0, ticap = 0;

    SvVertex *wv = NULL; uint32_t wvc = 0, wvcap = 0;
    uint32_t *wi = NULL; uint32_t wic = 0, wicap = 0;

    const float s = SV_TILE_SIZE;
    for (int y = 0; y < SV_GRID_H; ++y) {
        for (int x = 0; x < SV_GRID_W; ++x) {
            uint8_t terr = g->grid[y][x].terrain;
            float x0 = (float)x * s, x1 = x0 + s;
            float z0 = (float)y * s, z1 = z0 + s;
            float h = 0.0f;
            float col[3] = { 0.44f, 0.58f, 0.30f };
            float chk = ((x + y) & 1) ? 0.016f : -0.014f;

            if (terr == TERR_WATER) {
                h = -0.34f;
                col[0] = 0.56f; col[1] = 0.46f; col[2] = 0.32f; /* sandy canal bed */
                /* Water surface sheet */
                float wp0[3] = { x0, -0.08f, z1 };
                float wp1[3] = { x1, -0.08f, z1 };
                float wp2[3] = { x1, -0.08f, z0 };
                float wp3[3] = { x0, -0.08f, z0 };
                float wn[3] = { 0, 1, 0 };
                float wc[3] = { srgb_to_lin(0.18f), srgb_to_lin(0.62f), srgb_to_lin(0.66f) };
                push_quad(&wv, &wvc, &wvcap, &wi, &wic, &wicap, wp0, wp1, wp2, wp3, wn, wc);
            } else if (terr == TERR_PATH) {
                h = 0.03f;
                col[0] = 0.80f + chk * 0.5f; col[1] = 0.72f + chk * 0.4f; col[2] = 0.57f + chk * 0.3f;
            } else if (terr == TERR_BRIDGE) {
                h = 0.08f;
                col[0] = 0.55f + chk * 0.4f; col[1] = 0.39f + chk * 0.3f; col[2] = 0.24f;
                float wp0[3] = { x0, -0.08f, z1 };
                float wp1[3] = { x1, -0.08f, z1 };
                float wp2[3] = { x1, -0.08f, z0 };
                float wp3[3] = { x0, -0.08f, z0 };
                float wn[3] = { 0, 1, 0 };
                float wc[3] = { srgb_to_lin(0.18f), srgb_to_lin(0.62f), srgb_to_lin(0.66f) };
                push_quad(&wv, &wvc, &wvcap, &wi, &wic, &wicap, wp0, wp1, wp2, wp3, wn, wc);
            } else if (terr == TERR_FERTILE) {
                h = 0.01f;
                col[0] = 0.36f + chk; col[1] = 0.50f + chk; col[2] = 0.22f + chk * 0.5f;
            } else if (terr == TERR_CLIFF) {
                h = 1.65f + 0.45f * sinf((float)x * 0.7f + (float)y * 0.9f);
                col[0] = 0.72f + chk; col[1] = 0.60f + chk; col[2] = 0.44f + chk;
            } else {
                col[0] = 0.46f + chk; col[1] = 0.59f + chk; col[2] = 0.31f + chk * 0.5f;
            }
            col[0] = srgb_to_lin(col[0]);
            col[1] = srgb_to_lin(col[1]);
            col[2] = srgb_to_lin(col[2]);

            float p0[3] = { x0, h, z1 };
            float p1[3] = { x1, h, z1 };
            float p2[3] = { x1, h, z0 };
            float p3[3] = { x0, h, z0 };
            float n[3] = { 0, 1, 0 };
            push_quad(&tv, &tvc, &tvcap, &ti, &tic, &ticap, p0, p1, p2, p3, n, col);

            /* Side skirts for elevated cliff blocks & bridge edges */
            if (terr == TERR_CLIFF || terr == TERR_BRIDGE) {
                float drop = (terr == TERR_CLIFF) ? -0.4f : -0.35f;
                float sc[3] = { col[0] * 0.76f, col[1] * 0.74f, col[2] * 0.72f };
                float s0[3] = { x0, drop, z1 }, s1[3] = { x1, drop, z1 }, s2[3] = { x1, h, z1 }, s3[3] = { x0, h, z1 };
                float sn[3] = { 0, 0, 1 };
                push_quad(&tv, &tvc, &tvcap, &ti, &tic, &ticap, s0, s1, s2, s3, sn, sc);
                float b0[3] = { x1, drop, z0 }, b1[3] = { x0, drop, z0 }, b2[3] = { x0, h, z0 }, b3[3] = { x1, h, z0 };
                float bn[3] = { 0, 0, -1 };
                push_quad(&tv, &tvc, &tvcap, &ti, &tic, &ticap, b0, b1, b2, b3, bn, sc);
                float l0[3] = { x0, drop, z0 }, l1[3] = { x0, drop, z1 }, l2[3] = { x0, h, z1 }, l3[3] = { x0, h, z0 };
                float ln[3] = { -1, 0, 0 };
                push_quad(&tv, &tvc, &tvcap, &ti, &tic, &ticap, l0, l1, l2, l3, ln, sc);
                float r0[3] = { x1, drop, z1 }, r1[3] = { x1, drop, z0 }, r2[3] = { x1, h, z0 }, r3[3] = { x1, h, z1 };
                float rn[3] = { 1, 0, 0 };
                push_quad(&tv, &tvc, &tvcap, &ti, &tic, &ticap, r0, r1, r2, r3, rn, sc);
            }
        }
    }

    r->terrain_mesh.sub_count = 1;
    r->terrain_mesh.subs[0] = (SvSubMesh){ .first_index = 0, .index_count = tic, .color = {1,1,1,1} };
    bool ok = upload_mesh_buffers(ctx, &r->terrain_mesh, tv, tvc, ti, tic, "sv_terrain");

    if (ok && wic > 0) {
        r->water_mesh.sub_count = 1;
        r->water_mesh.subs[0] = (SvSubMesh){ .first_index = 0, .index_count = wic, .color = {1,1,1,1}, .is_water = true };
        ok = upload_mesh_buffers(ctx, &r->water_mesh, wv, wvc, wi, wic, "sv_water");
    }

    /* Solid outer sunlit meadow apron so world horizon feels huge & seamless */
    free(tv); free(ti); free(wv); free(wi);
    return ok;
}

/* ----------------------------------------------------------------------- */
/* Depth & shadow image management                                         */
/* ----------------------------------------------------------------------- */

static void destroy_depth(SvRenderer *r, Ctx *ctx) {
    destroy_image_view(ctx, r->depth_view);
    destroy_image(ctx, r->depth_img);
    r->depth_view = MU_VK_NO_IMAGE_VIEW;
    r->depth_img = MU_VK_NO_IMAGE;
}

static bool create_depth(SvRenderer *r, Ctx *ctx, uint32_t w, uint32_t h) {
    ImageDesc dd = {
        .width      = w ? w : 1,
        .height     = h ? h : 1,
        .format     = FORMAT_D32_SFLOAT,
        .usage      = IMAGE_USAGE_DEPTH_ATTACHMENT,
        .debug_name = "sv_depth",
    };
    r->depth_img = create_image(ctx, &dd, &r->depth_view);
    r->win_w = w;
    r->win_h = h;
    return r->depth_img.h && r->depth_view.h;
}

bool sv_render_init(SvRenderer *r, Ctx *ctx, uint32_t w, uint32_t h, Format color_fmt, const SvGame *g) {
    memset(r, 0, sizeof(*r));
    r->color_fmt = color_fmt;
    r->shadow_srv_slot = UINT32_MAX;
    r->shadow_smp_slot = UINT32_MAX;
    r->inst_cap = SV_INST_CAP;

    r->sh_shadow = create_shader_slang(ctx, "shaders/sv_shadow.slang");
    r->sh_world  = create_shader_slang(ctx, "shaders/sv_world.slang");
    r->sh_ui     = create_shader_slang(ctx, "shaders/sv_ui.slang");
    if (!r->sh_shadow.h || !r->sh_world.h || !r->sh_ui.h) return false;

    PipelineDesc psh = {
        .shader         = r->sh_shadow,
        .num_colors     = 0,
        .depth_format   = FORMAT_D32_SFLOAT,
        .topology_class = TOPOLOGY_CLASS_TRIANGLE,
        .debug_name     = "sv_shadow_pipe",
    };
    PipelineDesc pwo = {
        .shader           = r->sh_world,
        .num_colors       = 1,
        .color_formats[0] = color_fmt,
        .depth_format     = FORMAT_D32_SFLOAT,
        .topology_class   = TOPOLOGY_CLASS_TRIANGLE,
        .debug_name       = "sv_world_pipe",
    };
    PipelineDesc pui = {
        .shader           = r->sh_ui,
        .num_colors       = 1,
        .color_formats[0] = color_fmt,
        .depth_format     = FORMAT_D32_SFLOAT,
        .blend[0]         = blend_preset(BLEND_ALPHA),
        .topology_class   = TOPOLOGY_CLASS_TRIANGLE,
        .debug_name       = "sv_ui_pipe",
    };
    r->pipe_shadow = create_pipeline(ctx, &psh);
    r->pipe_world  = create_pipeline(ctx, &pwo);
    r->pipe_ui     = create_pipeline(ctx, &pui);
    if (!r->pipe_shadow.h || !r->pipe_world.h || !r->pipe_ui.h) return false;

    if (!create_depth(r, ctx, w, h)) return false;

    ImageDesc sd = {
        .width      = SV_SHADOW_RES,
        .height     = SV_SHADOW_RES,
        .format     = FORMAT_D32_SFLOAT,
        .usage      = IMAGE_USAGE_DEPTH_ATTACHMENT | IMAGE_USAGE_SAMPLED,
        .debug_name = "sv_shadow_map",
    };
    r->shadow_img = create_image(ctx, &sd, &r->shadow_view);
    if (!r->shadow_img.h || !r->shadow_view.h) return false;

    SamplerDesc smp = {
        .linear_filter = false,
        .repeat        = false,
        .debug_name    = "sv_shadow_smp",
    };
    r->shadow_sampler = create_sampler(ctx, &smp);
    if (!r->shadow_sampler.h) return false;
    sampler_bind(ctx, r->shadow_sampler, &r->shadow_smp_slot);
    r->shadow_srv_slot = image_view_srv(ctx, r->shadow_view);
    bindless_flush(ctx);

    static const char *kGlbPaths[MESH_COUNT] = {
        "desktopexamples/sunbeam_assets/glb/hotel_riad.glb",
        "desktopexamples/sunbeam_assets/glb/farm_grove.glb",
        "desktopexamples/sunbeam_assets/glb/kitchen_press.glb",
        "desktopexamples/sunbeam_assets/glb/bakery_roast.glb",
        "desktopexamples/sunbeam_assets/glb/bath_conservatory.glb",
        "desktopexamples/sunbeam_assets/glb/belt_tile.glb",
        "desktopexamples/sunbeam_assets/glb/depot_hub.glb",
        "desktopexamples/sunbeam_assets/glb/guest_lowpoly.glb",
        "desktopexamples/sunbeam_assets/glb/crate_item.glb",
        "desktopexamples/sunbeam_assets/glb/tree_olive.glb",
        "desktopexamples/sunbeam_assets/glb/lantern_post.glb",
    };
    for (int i = 0; i < MESH_COUNT; ++i) {
        if (!load_sculta_glb(ctx, &r->meshes[i], kGlbPaths[i])) return false;
    }
    if (!build_terrain_meshes(ctx, r, g)) return false;

    for (uint32_t f = 0; f < MU_VK_FRAMES_IN_FLIGHT; ++f) {
        BufferDesc ib = {
            .size_bytes = (uint64_t)r->inst_cap * sizeof(SvInstanceGpu),
            .usage      = BUFFER_USAGE_SHADER_DEVICE_ADDRESS | BUFFER_USAGE_STORAGE,
            .memory     = MEM_HOST_UPLOAD,
            .debug_name = "sv_instances",
        };
        r->inst_buf[f] = create_buffer(ctx, &ib);
        r->inst_map[f] = (uint8_t *)buffer_map(ctx, r->inst_buf[f]);
        r->inst_addr[f] = buffer_address(ctx, r->inst_buf[f]);

        BufferDesc ub = {
            .size_bytes = (uint64_t)SV_MAX_UI_QUADS * sizeof(SvUiQuadGpu),
            .usage      = BUFFER_USAGE_SHADER_DEVICE_ADDRESS | BUFFER_USAGE_STORAGE,
            .memory     = MEM_HOST_UPLOAD,
            .debug_name = "sv_ui_quads",
        };
        r->ui_buf[f] = create_buffer(ctx, &ub);
        r->ui_map[f] = (uint8_t *)buffer_map(ctx, r->ui_buf[f]);
        r->ui_addr[f] = buffer_address(ctx, r->ui_buf[f]);
    }

    if (!mu_slug_init(&r->slug, ctx, color_fmt, FORMAT_D32_SFLOAT, "shaders/mu_slug.slang")) {
        fprintf(stderr, "[sunbeam] warning: mu_slug failed to init\n");
    }
    return true;
}

void sv_render_resize(SvRenderer *r, Ctx *ctx, uint32_t w, uint32_t h) {
    if (w == 0 || h == 0 || (w == r->win_w && h == r->win_h)) return;
    destroy_depth(r, ctx);
    create_depth(r, ctx, w, h);
}

void sv_render_shutdown(SvRenderer *r, Ctx *ctx) {
    mu_slug_shutdown(&r->slug, ctx);
    for (uint32_t f = 0; f < MU_VK_FRAMES_IN_FLIGHT; ++f) {
        if (r->inst_map[f] && r->inst_buf[f].h) buffer_unmap(ctx, r->inst_buf[f]);
        if (r->ui_map[f] && r->ui_buf[f].h) buffer_unmap(ctx, r->ui_buf[f]);
        destroy_buffer(ctx, r->inst_buf[f]);
        destroy_buffer(ctx, r->ui_buf[f]);
    }
    for (int i = 0; i < MESH_COUNT; ++i) {
        destroy_buffer(ctx, r->meshes[i].vbuf);
        destroy_buffer(ctx, r->meshes[i].ibuf);
    }
    destroy_buffer(ctx, r->terrain_mesh.vbuf);
    destroy_buffer(ctx, r->terrain_mesh.ibuf);
    destroy_buffer(ctx, r->water_mesh.vbuf);
    destroy_buffer(ctx, r->water_mesh.ibuf);
    destroy_depth(r, ctx);
    if (r->shadow_smp_slot != UINT32_MAX) sampler_unbind(ctx, r->shadow_smp_slot);
    destroy_sampler(ctx, r->shadow_sampler);
    destroy_image_view(ctx, r->shadow_view);
    destroy_image(ctx, r->shadow_img);
    destroy_pipeline(ctx, r->pipe_shadow);
    destroy_pipeline(ctx, r->pipe_world);
    destroy_pipeline(ctx, r->pipe_ui);
    destroy_shader(ctx, r->sh_shadow);
    destroy_shader(ctx, r->sh_world);
    destroy_shader(ctx, r->sh_ui);
    memset(r, 0, sizeof(*r));
}

/* ----------------------------------------------------------------------- */
/* Camera & ground-plane raycast                                           */
/* ----------------------------------------------------------------------- */

void sv_render_update_camera(SvGame *g, uint32_t w, uint32_t h) {
    float aspect = (h > 0) ? (float)w / (float)h : 16.0f / 9.0f;
    float cp = cosf(g->cam_pitch), sp = sinf(g->cam_pitch);
    float cy = cosf(g->cam_yaw),   sy = sinf(g->cam_yaw);

    float target[3] = { g->cam_tx, 0.2f, g->cam_tz };
    g->cam_pos[0] = target[0] + g->cam_dist * cp * sy;
    g->cam_pos[1] = target[1] + g->cam_dist * sp;
    g->cam_pos[2] = target[2] + g->cam_dist * cp * cy;

    float up[3] = { 0.0f, 1.0f, 0.0f };
    float view[16], proj[16];
    mat4_look_at(view, g->cam_pos, target, up);
    mat4_persp_revz(proj, 0.72f, aspect, 0.4f);
    mat4_mul(g->view_proj, proj, view);

    g->cam_right[0] = view[0]; g->cam_right[1] = view[4]; g->cam_right[2] = view[8];
    g->cam_up[0]    = view[1]; g->cam_up[1]    = view[5]; g->cam_up[2]    = view[9];
}

bool sv_render_pick_tile(const SvGame *g, float mx, float my, uint32_t w, uint32_t h, int *tx, int *ty) {
    if (w == 0 || h == 0) return false;
    float aspect = (float)w / (float)h;
    float ndc_x = (mx / (float)w) * 2.0f - 1.0f;
    float ndc_y = 1.0f - (my / (float)h) * 2.0f;

    float target[3] = { g->cam_tx, 0.2f, g->cam_tz };
    float fx = target[0] - g->cam_pos[0], fy = target[1] - g->cam_pos[1], fz = target[2] - g->cam_pos[2];
    float fl = sqrtf(fx * fx + fy * fy + fz * fz);
    if (fl < 1e-5f) return false;
    fx /= fl; fy /= fl; fz /= fl;

    float t = tanf(0.72f * 0.5f);
    float rx = fx + g->cam_right[0] * (ndc_x * aspect * t) + g->cam_up[0] * (ndc_y * t);
    float ry = fy + g->cam_right[1] * (ndc_x * aspect * t) + g->cam_up[1] * (ndc_y * t);
    float rz = fz + g->cam_right[2] * (ndc_x * aspect * t) + g->cam_up[2] * (ndc_y * t);
    if (ry >= -0.02f) return false;

    float hit_t = -g->cam_pos[1] / ry;
    if (hit_t <= 0.0f) return false;
    float wx = g->cam_pos[0] + rx * hit_t;
    float wz = g->cam_pos[2] + rz * hit_t;
    sv_world_to_tile(wx, wz, tx, ty);
    return *tx >= 0 && *tx < SV_GRID_W && *ty >= 0 && *ty < SV_GRID_H;
}

/* ----------------------------------------------------------------------- */
/* Per-frame instance batching & rendering                                 */
/* ----------------------------------------------------------------------- */

typedef struct SvBatch {
    uint32_t offset;
    uint32_t count;
} SvBatch;

static void push_inst(SvInstanceGpu *dst, uint32_t *cursor, uint32_t cap,
                      float tx, float ty, float tz, float yaw, float sx, float sy, float sz,
                      float r, float g, float b, float a,
                      float emis, float gloss, float sway, float hi) {
    if (*cursor >= cap) return;
    SvInstanceGpu *it = &dst[(*cursor)++];
    mat4_trs_y(it->model, tx, ty, tz, yaw, sx, sy, sz);
    it->tint[0] = r; it->tint[1] = g; it->tint[2] = b; it->tint[3] = a;
    it->meta[0] = emis; it->meta[1] = gloss; it->meta[2] = sway; it->meta[3] = hi;
}

static void draw_mesh_batch(Cmd *cmd, const SvMesh *m, uint64_t inst_base, const SvBatch *b, bool shadow_pass) {
    if (b->count == 0 || m->sub_count == 0) return;
    uint64_t iaddr = inst_base + (uint64_t)b->offset * sizeof(SvInstanceGpu);
    for (uint32_t i = 0; i < m->sub_count; ++i) {
        const SvSubMesh *sm = &m->subs[i];
        if (shadow_pass && sm->is_water) continue;
        SvPushWorld pc = {
            .vert_addr     = m->vaddr,
            .idx_addr      = m->iaddr,
            .inst_addr     = iaddr,
            .first_index   = sm->first_index,
            .vertex_offset = sm->vertex_offset,
            .sub_emissive  = sm->emissive ? 1.0f : 0.0f,
            .sub_gloss     = sm->metallic > 0.4f ? 0.72f : (1.0f - sm->roughness) * 0.35f,
        };
        cmd_push_constants(cmd, 0, &pc, sizeof(pc));
        cmd_draw(cmd, sm->index_count, b->count, 0, 0);
    }
}

static void push_ui_rect(SvUiQuadGpu *dst, uint32_t *n, float x, float y, float w, float h,
                         float cr, float cg, float cb, float ca,
                         float br, float bg, float bb, float ba,
                         float radius, float bw, float sw, float sh) {
    if (*n >= SV_MAX_UI_QUADS) return;
    SvUiQuadGpu *q = &dst[(*n)++];
    q->rect[0] = x; q->rect[1] = y; q->rect[2] = w; q->rect[3] = h;
    q->color[0] = cr; q->color[1] = cg; q->color[2] = cb; q->color[3] = ca;
    q->border[0] = br; q->border[1] = bg; q->border[2] = bb; q->border[3] = ba;
    q->params[0] = radius; q->params[1] = bw; q->params[2] = sw; q->params[3] = sh;
}

static void compute_sky_lighting(float day_time, float sun_dir[3], float sun_col[3],
                                 float sky_top[3], float sky_hor[3], float *out_dusk) {
    /* Smooth sunlit Mediterranean day: morning -> golden noon -> apricot dusk -> twilight lanterns */
    float ang = (day_time - 0.08f) * 2.0f * SV_PI;
    float elev = sinf(ang);
    float dusk = 1.0f - fmaxf(0.0f, fminf(1.0f, (elev + 0.12f) / 0.52f));
    *out_dusk = dusk;

    sun_dir[0] = cosf(ang) * 0.72f;
    sun_dir[1] = fmaxf(0.28f, elev * 0.85f + 0.25f);
    sun_dir[2] = 0.56f;
    float sl = sqrtf(sun_dir[0]*sun_dir[0] + sun_dir[1]*sun_dir[1] + sun_dir[2]*sun_dir[2]);
    sun_dir[0] /= sl; sun_dir[1] /= sl; sun_dir[2] /= sl;

    /* Blend warm golden daylight -> apricot dusk -> cozy violet-amber evening (never pitch black!) */
    sun_col[0] = 1.65f * (1.0f - dusk) + 1.10f * dusk;
    sun_col[1] = 1.42f * (1.0f - dusk) + 0.58f * dusk;
    sun_col[2] = 1.06f * (1.0f - dusk) + 0.44f * dusk;

    sky_top[0] = 0.24f * (1.0f - dusk) + 0.07f * dusk;
    sky_top[1] = 0.44f * (1.0f - dusk) + 0.10f * dusk;
    sky_top[2] = 0.78f * (1.0f - dusk) + 0.26f * dusk;

    sky_hor[0] = 0.76f * (1.0f - dusk) + 0.36f * dusk;
    sky_hor[1] = 0.64f * (1.0f - dusk) + 0.20f * dusk;
    sky_hor[2] = 0.44f * (1.0f - dusk) + 0.28f * dusk;
}

void sv_render_frame(SvRenderer *r, Ctx *ctx, Cmd *cmd, ImageView swap_view, uint32_t slot, SvGame *g) {
    slot %= MU_VK_FRAMES_IN_FLIGHT;
    sv_render_update_camera(g, r->win_w, r->win_h);

    float sun_dir[3], sun_col[3], sky_top[3], sky_hor[3], dusk = 0.0f;
    compute_sky_lighting(g->day_time, sun_dir, sun_col, sky_top, sky_hor, &dusk);
    if (g->audio) sv_audio_set_params(g->audio, dusk, g->muted);

    /* Orthographic directional shadow frustum covering the whole sunlit valley */
    float ltarget[3] = { SV_WORLD_W * 0.5f, 0.0f, SV_WORLD_H * 0.5f };
    float leye[3] = {
        ltarget[0] + sun_dir[0] * 65.0f,
        ltarget[1] + sun_dir[1] * 65.0f,
        ltarget[2] + sun_dir[2] * 65.0f
    };
    float lup[3] = { 0, 1, 0 };
    float lv[16], lp[16];
    mat4_look_at(lv, leye, ltarget, lup);
    mat4_ortho_revz(lp, -46.0f, 46.0f, -40.0f, 40.0f, 5.0f, 145.0f);
    mat4_mul(g->light_vp, lp, lv);

    SvInstanceGpu *insts = (SvInstanceGpu *)r->inst_map[slot];
    uint32_t cur = 0;
    uint32_t cap = r->inst_cap;

    /* Terrain & water batches */
    SvBatch b_terr = { cur, 0 };
    push_inst(insts, &cur, cap, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 0, 0, 0.08f, 0, 0);
    b_terr.count = cur - b_terr.offset;

    SvBatch b_water = { cur, 0 };
    push_inst(insts, &cur, cap, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1.0f, 0, 0.85f, 0, 0);
    b_water.count = cur - b_water.offset;

    SvBatch b_mesh[MESH_COUNT] = {0};

    /* 1. Hotels (yaw=PI turns the U-shaped sunlit courtyard, arch door & fountain toward camera!) */
    b_mesh[MESH_HOTEL].offset = cur;
    for (int i = 0; i < g->hotel_count; ++i) {
        const SvHotel *h = &g->hotels[i];
        if (!h->active) continue;
        float wx, wz;
        sv_tile_to_world(h->tx, h->ty, &wx, &wz);
        float sc = 1.0f + 0.045f * sinf(h->serve_anim * SV_PI);
        float hi = (g->selected_hotel == i) ? 0.55f : 0.0f;
        push_inst(insts, &cur, cap, wx + 1.0f, 0.0f, wz + 1.0f, SV_PI, sc, sc, sc, 1, 1, 1, 0, 1.0f, 0.25f, 0, hi);
    }
    b_mesh[MESH_HOTEL].count = cur - b_mesh[MESH_HOTEL].offset;

    /* 2. Belts */
    b_mesh[MESH_BELT].offset = cur;
    for (int y = 0; y < SV_GRID_H; ++y) {
        for (int x = 0; x < SV_GRID_W; ++x) {
            const SvTile *t = &g->grid[y][x];
            if (t->bldg != BLDG_BELT) continue;
            float wx, wz; sv_tile_to_world(x, y, &wx, &wz);
            float hy = (t->terrain == TERR_BRIDGE) ? 0.08f : 0.0f;
            float sc = 1.0f + t->pulse * 0.09f;
            push_inst(insts, &cur, cap, wx, hy, wz, sv_dir_yaw((SvDir)t->dir), sc, 1.0f, sc, 1, 1, 1, 0, 0, 0.18f, 0, 0);
        }
    }
    b_mesh[MESH_BELT].count = cur - b_mesh[MESH_BELT].offset;

    /* 3. Splitters */
    b_mesh[MESH_SPLITTER].offset = cur;
    for (int y = 0; y < SV_GRID_H; ++y) {
        for (int x = 0; x < SV_GRID_W; ++x) {
            const SvTile *t = &g->grid[y][x];
            if (t->bldg != BLDG_SPLITTER) continue;
            float wx, wz; sv_tile_to_world(x, y, &wx, &wz);
            float sc = 1.0f + t->pulse * 0.1f;
            push_inst(insts, &cur, cap, wx, 0.0f, wz, 0.0f, sc, sc, sc, 1, 1, 1, 0, 0, 0.25f, 0, 0);
        }
    }
    b_mesh[MESH_SPLITTER].count = cur - b_mesh[MESH_SPLITTER].offset;

    /* 4. Farms */
    b_mesh[MESH_FARM].offset = cur;
    for (int y = 0; y < SV_GRID_H; ++y) {
        for (int x = 0; x < SV_GRID_W; ++x) {
            const SvTile *t = &g->grid[y][x];
            if (t->bldg != BLDG_FARM_HERB && t->bldg != BLDG_FARM_GRAIN) continue;
            float wx, wz; sv_tile_to_world(x, y, &wx, &wz);
            float sc = 1.0f + t->pulse * 0.06f;
            float tr = (t->bldg == BLDG_FARM_GRAIN) ? 1.08f : 0.94f;
            float tg = (t->bldg == BLDG_FARM_GRAIN) ? 1.02f : 1.05f;
            float tb = (t->bldg == BLDG_FARM_GRAIN) ? 0.80f : 0.96f;
            push_inst(insts, &cur, cap, wx, 0.0f, wz, sv_dir_yaw((SvDir)t->dir), sc, sc, sc, tr, tg, tb, 0, 0, 0.14f, 0, 0);
        }
    }
    b_mesh[MESH_FARM].count = cur - b_mesh[MESH_FARM].offset;

    /* 5. Kitchens */
    b_mesh[MESH_KITCHEN].offset = cur;
    for (int y = 0; y < SV_GRID_H; ++y) {
        for (int x = 0; x < SV_GRID_W; ++x) {
            const SvTile *t = &g->grid[y][x];
            if (t->bldg != BLDG_KITCHEN) continue;
            float wx, wz; sv_tile_to_world(x, y, &wx, &wz);
            float sc = 1.0f + t->pulse * 0.06f;
            push_inst(insts, &cur, cap, wx, 0.0f, wz, sv_dir_yaw((SvDir)t->dir), sc, sc, sc, 1, 1, 1, 0, 1.0f, 0.25f, 0, 0);
        }
    }
    b_mesh[MESH_KITCHEN].count = cur - b_mesh[MESH_KITCHEN].offset;

    /* 6. Roasteries */
    b_mesh[MESH_ROASTERY].offset = cur;
    for (int y = 0; y < SV_GRID_H; ++y) {
        for (int x = 0; x < SV_GRID_W; ++x) {
            const SvTile *t = &g->grid[y][x];
            if (t->bldg != BLDG_ROASTERY) continue;
            float wx, wz; sv_tile_to_world(x, y, &wx, &wz);
            float sc = 1.0f + t->pulse * 0.06f;
            push_inst(insts, &cur, cap, wx, 0.0f, wz, sv_dir_yaw((SvDir)t->dir), sc, sc, sc, 1, 1, 1, 0, 1.0f, 0.35f, 0, 0);
        }
    }
    b_mesh[MESH_ROASTERY].count = cur - b_mesh[MESH_ROASTERY].offset;

    /* 7. Tea Spas */
    b_mesh[MESH_SPA].offset = cur;
    for (int y = 0; y < SV_GRID_H; ++y) {
        for (int x = 0; x < SV_GRID_W; ++x) {
            const SvTile *t = &g->grid[y][x];
            if (t->bldg != BLDG_SPA) continue;
            float wx, wz; sv_tile_to_world(x, y, &wx, &wz);
            float sc = 1.0f + t->pulse * 0.06f;
            push_inst(insts, &cur, cap, wx, 0.0f, wz, sv_dir_yaw((SvDir)t->dir), sc, sc, sc, 1, 1, 1, 0, 1.1f, 0.65f, 0, 0);
        }
    }
    b_mesh[MESH_SPA].count = cur - b_mesh[MESH_SPA].offset;

    /* 8. Low-poly guests */
    b_mesh[MESH_GUEST].offset = cur;
    for (int i = 0; i < SV_MAX_GUESTS; ++i) {
        const SvGuest *gu = &g->guests[i];
        if (!gu->active || gu->state == GUEST_STAYING) continue;
        float bob = fabsf(sinf(gu->bob_phase)) * 0.14f;
        push_inst(insts, &cur, cap, gu->wx, bob, gu->wz, gu->yaw, 0.96f, 0.96f, 0.96f,
                  gu->tint[0], gu->tint[1], gu->tint[2], 0, 0, 0.22f, 0, 0);
    }
    b_mesh[MESH_GUEST].count = cur - b_mesh[MESH_GUEST].offset;

    /* 9. Resource & dish crates gliding on roller belts */
    b_mesh[MESH_CRATE].offset = cur;
    for (int i = 0; i < SV_MAX_CRATES; ++i) {
        const SvCrate *c = &g->crates[i];
        if (!c->active) continue;
        float ic[3]; sv_item_color((SvItemKind)c->kind, ic);
        float bob = 0.26f + 0.025f * sinf(g->elapsed * 5.0f + c->bob_phase);
        push_inst(insts, &cur, cap, c->wx, bob, c->wz, sv_dir_yaw((SvDir)c->dir), 0.92f, 0.92f, 0.92f,
                  ic[0], ic[1], ic[2], 0, 0.05f, 0.28f, 0, 0);
    }
    b_mesh[MESH_CRATE].count = cur - b_mesh[MESH_CRATE].offset;

    /* 10. Olive trees (gentle Mediterranean breeze sway) */
    b_mesh[MESH_TREE].offset = cur;
    for (int i = 0; i < g->tree_count; ++i) {
        const SvProp *p = &g->trees[i];
        float tint_s = p->variant ? 1.06f : 0.92f;
        push_inst(insts, &cur, cap, p->x, 0.0f, p->z, p->yaw, p->scale, p->scale, p->scale,
                  tint_s * 0.96f, tint_s, tint_s * 0.92f, 0, 0, 0.08f, 1.0f, 0);
    }
    b_mesh[MESH_TREE].count = cur - b_mesh[MESH_TREE].offset;

    /* 11. Brass courtyard lanterns (warm dusk glow!) */
    b_mesh[MESH_LANTERN].offset = cur;
    for (int i = 0; i < g->lantern_count; ++i) {
        const SvProp *p = &g->lanterns[i];
        push_inst(insts, &cur, cap, p->x, 0.0f, p->z, p->yaw, p->scale, p->scale, p->scale,
                  1, 1, 1, 0, 1.25f, 0.55f, 0, 0);
    }
    b_mesh[MESH_LANTERN].count = cur - b_mesh[MESH_LANTERN].offset;

    /* Ghost placement preview on hovered tile */
    SvBatch b_ghost = { cur, 0 };
    SvMeshId ghost_mesh = MESH_COUNT;
    if (g->hover_valid && g->tool != TOOL_INSPECT) {
        bool ok = sv_can_place(g, g->hover_tx, g->hover_ty, g->tool);
        float wx, wz;
        sv_tile_to_world(g->hover_tx, g->hover_ty, &wx, &wz);
        float gr = ok ? 0.85f : 1.0f;
        float gg = ok ? 1.0f  : 0.35f;
        float gb = ok ? 0.72f : 0.30f;
        switch (g->tool) {
            case TOOL_BELT:       ghost_mesh = MESH_BELT; break;
            case TOOL_SPLITTER:   ghost_mesh = MESH_SPLITTER; break;
            case TOOL_FARM_HERB:
            case TOOL_FARM_GRAIN: ghost_mesh = MESH_FARM; break;
            case TOOL_KITCHEN:    ghost_mesh = MESH_KITCHEN; break;
            case TOOL_ROASTERY:   ghost_mesh = MESH_ROASTERY; break;
            case TOOL_SPA:        ghost_mesh = MESH_SPA; break;
            case TOOL_HOTEL:      ghost_mesh = MESH_HOTEL; wx += 1.0f; wz += 1.0f; break;
            default: break;
        }
        if (ghost_mesh != MESH_COUNT) {
            push_inst(insts, &cur, cap, wx, 0.08f, wz,
                      (g->tool == TOOL_HOTEL) ? 0.0f : sv_dir_yaw(g->build_dir),
                      1.02f, 1.02f, 1.02f, gr, gg, gb, 0, 0.4f, 0.3f, 0, ok ? 0.6f : 1.0f);
            b_ghost.count = 1;
        }
    }

    /* Frame UBO */
    SvFrameUboGpu ubo;
    memcpy(ubo.view_proj, g->view_proj, sizeof(ubo.view_proj));
    memcpy(ubo.light_vp, g->light_vp, sizeof(ubo.light_vp));
    ubo.sun_dir_time[0] = sun_dir[0]; ubo.sun_dir_time[1] = sun_dir[1]; ubo.sun_dir_time[2] = sun_dir[2]; ubo.sun_dir_time[3] = g->elapsed;
    ubo.sun_color_dusk[0] = sun_col[0]; ubo.sun_color_dusk[1] = sun_col[1]; ubo.sun_color_dusk[2] = sun_col[2]; ubo.sun_color_dusk[3] = dusk;
    float srv_f, smp_f;
    memcpy(&srv_f, &r->shadow_srv_slot, 4);
    memcpy(&smp_f, &r->shadow_smp_slot, 4);
    ubo.sky_top_shadow[0] = sky_top[0]; ubo.sky_top_shadow[1] = sky_top[1]; ubo.sky_top_shadow[2] = sky_top[2]; ubo.sky_top_shadow[3] = srv_f;
    ubo.sky_hor_samp[0] = sky_hor[0]; ubo.sky_hor_samp[1] = sky_hor[1]; ubo.sky_hor_samp[2] = sky_hor[2]; ubo.sky_hor_samp[3] = smp_f;
    ubo.cam_pos_pad[0] = g->cam_pos[0]; ubo.cam_pos_pad[1] = g->cam_pos[1]; ubo.cam_pos_pad[2] = g->cam_pos[2]; ubo.cam_pos_pad[3] = 0.0f;

    Slice ubo_slice = {0};
    if (!uniform_push(ctx, &ubo, sizeof(ubo), &ubo_slice)) return;

    /* ------------------------------------------------------------------- */
    /* Pass 1: 2048x2048 reverse-Z directional shadow map                  */
    /* ------------------------------------------------------------------- */
    ImageBarrier sb_in = {
        .img        = r->shadow_img,
        .aspect     = ASPECT_DEPTH,
        .src_stage  = STAGE_FRAGMENT_SHADER,
        .src_access = ACCESS_SHADER_SAMPLED_READ,
        .dst_stage  = STAGE_EARLY_FRAGMENT_TESTS | STAGE_LATE_FRAGMENT_TESTS,
        .dst_access = ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE,
        .new_layout = LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
    };
    cmd_barrier(cmd, &(BarrierDesc){ .images = &sb_in, .num_image_barriers = 1 });

    PassDesc sh_pass = {
        .num_colors = 0,
        .depth = {
            .view         = r->shadow_view,
            .load         = LOAD_OP_CLEAR,
            .store        = STORE_OP_STORE,
            .final_layout = LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
            .depth_clear  = 0.0f,
        },
    };
    pass_begin(cmd, &sh_pass);
    cmd_bind_pipeline(cmd, r->pipe_shadow);
    cmd_bind_frame_uniform(cmd, ubo_slice);
    DrawState st_sh = { .cull = CULL_NONE, .depth_compare = COMPARE_GREATER };
    cmd_set_state(cmd, &st_sh);

    uint64_t ibase = r->inst_addr[slot];
    draw_mesh_batch(cmd, &r->terrain_mesh, ibase, &b_terr, true);
    for (int i = 0; i < MESH_COUNT; ++i) {
        draw_mesh_batch(cmd, &r->meshes[i], ibase, &b_mesh[i], true);
    }
    pass_end(cmd);

    /* Transition shadow map -> shader read */
    ImageBarrier sb_out = {
        .img        = r->shadow_img,
        .aspect     = ASPECT_DEPTH,
        .src_stage  = STAGE_LATE_FRAGMENT_TESTS,
        .src_access = ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE,
        .dst_stage  = STAGE_FRAGMENT_SHADER,
        .dst_access = ACCESS_SHADER_SAMPLED_READ,
        .new_layout = LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
    };
    cmd_barrier(cmd, &(BarrierDesc){ .images = &sb_out, .num_image_barriers = 1 });

    /* ------------------------------------------------------------------- */
    /* Pass 2: Main sunlit valley + HUD + Slug SDF text                    */
    /* ------------------------------------------------------------------- */
    PassDesc main_pass = {
        .num_colors = 1,
        .colors[0] = {
            .view         = swap_view,
            .load         = LOAD_OP_CLEAR,
            .store        = STORE_OP_STORE,
            .final_layout = LAYOUT_PRESENT_SRC_KHR,
            .clear        = { sky_hor[0] * 0.88f, sky_hor[1] * 0.88f, sky_hor[2] * 0.88f, 1.0f },
        },
        .depth = {
            .view         = r->depth_view,
            .load         = LOAD_OP_CLEAR,
            .store        = STORE_OP_STORE,
            .final_layout = LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
            .depth_clear  = 0.0f,
        },
    };
    pass_begin(cmd, &main_pass);
    cmd_bind_pipeline(cmd, r->pipe_world);
    cmd_bind_frame_uniform(cmd, ubo_slice);
    DrawState st_wo = { .cull = CULL_NONE, .depth_compare = COMPARE_GREATER };
    cmd_set_state(cmd, &st_wo);

    draw_mesh_batch(cmd, &r->terrain_mesh, ibase, &b_terr, false);
    draw_mesh_batch(cmd, &r->water_mesh, ibase, &b_water, false);
    for (int i = 0; i < MESH_COUNT; ++i) {
        draw_mesh_batch(cmd, &r->meshes[i], ibase, &b_mesh[i], false);
    }
    if (b_ghost.count > 0 && ghost_mesh != MESH_COUNT) {
        draw_mesh_batch(cmd, &r->meshes[ghost_mesh], ibase, &b_ghost, false);
    }

    /* Warm espresso-and-cream 2D HUD */
    float sw = (float)r->win_w;
    float sh = (float)r->win_h;
    SvUiQuadGpu *uq = (SvUiQuadGpu *)r->ui_map[slot];
    uint32_t uqn = 0;

    /* Top resource bar (responsive for narrow tiled windows) */
    float top_gap = 12.0f;
    float top_l = fminf(430.0f, sw * 0.62f);
    float top_r = fminf(192.0f, sw * 0.32f);
    push_ui_rect(uq, &uqn, top_gap, 14, top_l, 42, 0.025f, 0.015f, 0.010f, 0.88f, 0.64f, 0.42f, 0.14f, 0.78f, 11, 1.5f, sw, sh);

    /* Right corner time/controls badge */
    push_ui_rect(uq, &uqn, sw - top_gap - top_r, 14, top_r, 42, 0.025f, 0.015f, 0.010f, 0.88f, 0.64f, 0.42f, 0.14f, 0.78f, 11, 1.5f, sw, sh);

    /* Bottom build hotbar (responsive button width so all 9 tools always fit!) */
    float max_bw = sw - 20.0f;
    float btn_step = fminf(92.0f, (max_bw - 14.0f) / (float)TOOL_COUNT);
    float btn_w = btn_step - 5.0f;
    float bar_w = btn_step * (float)TOOL_COUNT + 12.0f;
    float bar_x = (sw - bar_w) * 0.5f;
    float bar_y = sh - 68.0f;
    push_ui_rect(uq, &uqn, bar_x, bar_y, bar_w, 54, 0.025f, 0.015f, 0.010f, 0.90f, 0.64f, 0.42f, 0.14f, 0.78f, 12, 1.5f, sw, sh);
    for (int i = 0; i < TOOL_COUNT; ++i) {
        bool act = ((int)g->tool == i);
        float bx = bar_x + 8.5f + (float)i * btn_step;
        push_ui_rect(uq, &uqn, bx, bar_y + 6.0f, btn_w, 42.0f,
                     act ? 0.68f : 0.06f, act ? 0.36f : 0.038f, act ? 0.09f : 0.024f, act ? 0.96f : 0.82f,
                     act ? 0.98f : 0.38f, act ? 0.78f : 0.24f, act ? 0.36f : 0.12f, 0.88f,
                     8, act ? 2.0f : 1.0f, sw, sh);
    }

    /* Toast banner */
    float toast_w = fminf(520.0f, sw - 28.0f);
    if (g->toast_t > 0.0f && g->toast[0]) {
        push_ui_rect(uq, &uqn, (sw - toast_w) * 0.5f, 66, toast_w, 32,
                     0.035f, 0.020f, 0.012f, 0.86f, 0.72f, 0.46f, 0.16f, 0.72f, 9, 1.2f, sw, sh);
    }

    if (uqn > 0) {
        cmd_bind_pipeline(cmd, r->pipe_ui);
        DrawState st_ui = { .cull = CULL_NONE, .depth_compare = COMPARE_ALWAYS, .depth_write_off = 1 };
        cmd_set_state(cmd, &st_ui);
        SvPushUi upc = { .quads_addr = r->ui_addr[slot] };
        cmd_push_constants(cmd, 0, &upc, sizeof(upc));
        cmd_draw(cmd, 6, uqn, 0, 0);
    }

    /* Crisp vector HUD + 3D hotel badges via mu_slug */
    mu_slug_begin(&r->slug, slot);

    char hud[128];
    snprintf(hud, sizeof(hud), "DAY %d   %dc   SERVED %d   HOTELS %d",
             g->day, g->coins, g->served_total, g->hotel_count);
    mu_slug_text_2d(&r->slug, hud, top_gap + 14.0f, 41, fminf(17.0f, top_l * 0.041f), SLUG_FX_SHADOW,
                    0.99f, 0.93f, 0.78f, 1.0f, 0.1f, 0.08f, 0.06f, 0.0f, false);

    const char *dir_str[] = { "N", "E", "S", "W" };
    snprintf(hud, sizeof(hud), "%s %dx  DIR:%s", g->paused ? "PAUSE" : "PLAY", g->speed_mul, dir_str[g->build_dir & 3]);
    mu_slug_text_2d(&r->slug, hud, sw - top_gap - top_r * 0.5f, 41, fminf(15.5f, top_r * 0.08f), SLUG_FX_SHADOW,
                    0.98f, 0.86f, 0.56f, 1.0f, 0.1f, 0.08f, 0.06f, 0.0f, true);

    static const char *kShort[TOOL_COUNT] = {
        "1:Pick", "2:Belt", "3:Split", "4:Herb", "5:Grain", "6:Cook", "7:Roast", "8:Tea", "9:Hotel"
    };
    float lbl_sz = fmaxf(10.0f, fminf(12.5f, btn_w * 0.155f));
    for (int i = 0; i < TOOL_COUNT; ++i) {
        bool act = ((int)g->tool == i);
        float bx = bar_x + 8.5f + (float)i * btn_step + btn_w * 0.5f;
        mu_slug_text_2d(&r->slug, kShort[i], bx, bar_y + 25.0f, lbl_sz, SLUG_FX_NONE,
                        act ? 0.12f : 0.96f, act ? 0.08f : 0.90f, act ? 0.06f : 0.80f, 1.0f,
                        0, 0, 0, 0.0f, true);
        int cost = sv_tool_cost((SvTool)i);
        if (cost > 0) {
            char cb[16];
            snprintf(cb, sizeof(cb), "%dc", cost);
            mu_slug_text_2d(&r->slug, cb, bx, bar_y + 41.0f, lbl_sz * 0.9f, SLUG_FX_NONE,
                            act ? 0.22f : 0.92f, act ? 0.14f : 0.78f, act ? 0.06f : 0.44f, 1.0f,
                            0, 0, 0, 0.0f, true);
        }
    }

    if (g->toast_t > 0.0f && g->toast[0]) {
        mu_slug_text_2d(&r->slug, g->toast, sw * 0.5f, 87, fminf(13.5f, toast_w * 0.027f), SLUG_FX_NONE,
                        0.99f, 0.94f, 0.80f, 1.0f, 0, 0, 0, 0.0f, true);
    }

    /* 3D floating hotel status & craving signs */
    for (int i = 0; i < g->hotel_count; ++i) {
        const SvHotel *h = &g->hotels[i];
        if (!h->active) continue;
        float wx, wz;
        sv_tile_to_world(h->tx, h->ty, &wx, &wz);
        char badge[64];
        const char *cr = (h->craving == ITEM_MEZZE) ? "MEZZE" : (h->craving == ITEM_PASTRY) ? "TART" : "TEA";
        snprintf(badge, sizeof(badge), "%s\n[%dM %dP %dT] want %s",
                 h->name, h->stock_mezze, h->stock_pastry, h->stock_tea, cr);
        mu_slug_text_3d(&r->slug, badge, wx + 1.0f, 5.2f, wz + 1.0f, 0.55f,
                        SLUG_FX_OUTLINE | SLUG_FX_SHADOW,
                        1.0f, 0.95f, 0.82f, 1.0f,
                        0.18f, 0.12f, 0.08f, 0.0f);
    }

    /* Floating coin & event popups */
    for (int i = 0; i < SV_MAX_POPUPS; ++i) {
        const SvPopup *p = &g->popups[i];
        if (!p->active) continue;
        float a = 1.0f - (p->life / p->max_life);
        mu_slug_text_3d(&r->slug, p->text, p->wx, p->wy, p->wz, 0.65f,
                        SLUG_FX_OUTLINE,
                        p->color[0], p->color[1], p->color[2], a,
                        0.14f, 0.09f, 0.05f, 0.0f);
    }

    mu_slug_flush(&r->slug, ctx, cmd, g->view_proj, g->cam_right, g->cam_up, sw, sh, g->elapsed);
    pass_end(cmd);
}
