/*
 * mu_gltf.c -- reusable glTF 2.0 / GLB mesh loader (cgltf implementation).
 */
#define CGLTF_IMPLEMENTATION
#include "cgltf.h"
#include "mu_gltf.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

typedef struct GltfBuilder {
    MuGltfVertex    *vertices;
    uint32_t         vertex_count, vertex_cap;
    uint32_t        *indices;
    uint32_t         index_count, index_cap;
    MuGltfPrimitive *primitives;
    uint32_t         primitive_count, primitive_cap;
    float            bounds_min[3];
    float            bounds_max[3];
} GltfBuilder;

static bool builder_ensure_vertices(GltfBuilder *b, uint32_t extra) {
    if (extra > UINT32_MAX - b->vertex_count) return false;
    uint32_t need = b->vertex_count + extra;
    if (need <= b->vertex_cap) return true;
    uint32_t cap = b->vertex_cap ? b->vertex_cap : 64u;
    while (cap < need) cap = (cap < UINT32_MAX / 2u) ? cap * 2u : need;
    MuGltfVertex *p = (MuGltfVertex *)realloc(b->vertices, (size_t)cap * sizeof(*p));
    if (!p) return false;
    b->vertices = p;
    b->vertex_cap = cap;
    return true;
}

static bool builder_ensure_indices(GltfBuilder *b, uint32_t extra) {
    if (extra > UINT32_MAX - b->index_count) return false;
    uint32_t need = b->index_count + extra;
    if (need <= b->index_cap) return true;
    uint32_t cap = b->index_cap ? b->index_cap : 128u;
    while (cap < need) cap = (cap < UINT32_MAX / 2u) ? cap * 2u : need;
    uint32_t *p = (uint32_t *)realloc(b->indices, (size_t)cap * sizeof(*p));
    if (!p) return false;
    b->indices = p;
    b->index_cap = cap;
    return true;
}

static bool builder_ensure_primitives(GltfBuilder *b, uint32_t extra) {
    if (extra > UINT32_MAX - b->primitive_count) return false;
    uint32_t need = b->primitive_count + extra;
    if (need <= b->primitive_cap) return true;
    uint32_t cap = b->primitive_cap ? b->primitive_cap : 16u;
    while (cap < need) cap = (cap < UINT32_MAX / 2u) ? cap * 2u : need;
    MuGltfPrimitive *p = (MuGltfPrimitive *)realloc(b->primitives, (size_t)cap * sizeof(*p));
    if (!p) return false;
    b->primitives = p;
    b->primitive_cap = cap;
    return true;
}

static bool builder_push_vertex(GltfBuilder *b, const MuGltfVertex *v) {
    if (!builder_ensure_vertices(b, 1u)) return false;
    b->vertices[b->vertex_count++] = *v;
    for (int k = 0; k < 3; ++k) {
        if (v->pos[k] < b->bounds_min[k]) b->bounds_min[k] = v->pos[k];
        if (v->pos[k] > b->bounds_max[k]) b->bounds_max[k] = v->pos[k];
    }
    return true;
}

static void copy_str(char *dst, size_t dst_size, const char *src) {
    if (!dst || dst_size == 0u) return;
    if (!src) src = "";
    snprintf(dst, dst_size, "%s", src);
}

static void transform_point(const float m[16], const float p[3], float out[3]) {
    out[0] = m[0] * p[0] + m[4] * p[1] + m[8]  * p[2] + m[12];
    out[1] = m[1] * p[0] + m[5] * p[1] + m[9]  * p[2] + m[13];
    out[2] = m[2] * p[0] + m[6] * p[1] + m[10] * p[2] + m[14];
}

static float mat4_det3(const float m[16]) {
    float a00 = m[0], a01 = m[4], a02 = m[8];
    float a10 = m[1], a11 = m[5], a12 = m[9];
    float a20 = m[2], a21 = m[6], a22 = m[10];
    return a00 * (a11 * a22 - a12 * a21)
         - a01 * (a10 * a22 - a12 * a20)
         + a02 * (a10 * a21 - a11 * a20);
}

/* Row-major inverse-transpose of the upper 3x3, for transforming normals. */
static void normal_matrix(const float m[16], float out[9]) {
    float a00 = m[0], a01 = m[4], a02 = m[8];
    float a10 = m[1], a11 = m[5], a12 = m[9];
    float a20 = m[2], a21 = m[6], a22 = m[10];
    float det = a00 * (a11 * a22 - a12 * a21)
              - a01 * (a10 * a22 - a12 * a20)
              + a02 * (a10 * a21 - a11 * a20);
    if (fabsf(det) < 1e-20f) {
        out[0] = 1.0f; out[1] = 0.0f; out[2] = 0.0f;
        out[3] = 0.0f; out[4] = 1.0f; out[5] = 0.0f;
        out[6] = 0.0f; out[7] = 0.0f; out[8] = 1.0f;
        return;
    }
    float inv = 1.0f / det;
    out[0] =  (a11 * a22 - a12 * a21) * inv;
    out[1] = -(a10 * a22 - a12 * a20) * inv;
    out[2] =  (a10 * a21 - a11 * a20) * inv;
    out[3] = -(a01 * a22 - a02 * a21) * inv;
    out[4] =  (a00 * a22 - a02 * a20) * inv;
    out[5] = -(a00 * a21 - a01 * a20) * inv;
    out[6] =  (a01 * a12 - a02 * a11) * inv;
    out[7] = -(a00 * a12 - a02 * a10) * inv;
    out[8] =  (a00 * a11 - a01 * a10) * inv;
}

static void transform_normal(const float nm[9], const float n[3], float out[3]) {
    float x = nm[0] * n[0] + nm[1] * n[1] + nm[2] * n[2];
    float y = nm[3] * n[0] + nm[4] * n[1] + nm[5] * n[2];
    float z = nm[6] * n[0] + nm[7] * n[1] + nm[8] * n[2];
    float len = sqrtf(x * x + y * y + z * z);
    if (len > 1e-12f) {
        out[0] = x / len; out[1] = y / len; out[2] = z / len;
    } else {
        out[0] = 0.0f; out[1] = 1.0f; out[2] = 0.0f;
    }
}

static void read_uv(const cgltf_accessor *acc, size_t i, float out[2]) {
    out[0] = 0.0f; out[1] = 0.0f;
    if (!acc || i >= acc->count || cgltf_num_components(acc->type) < 2u) return;
    float tmp[2] = {0.0f, 0.0f};
    if (cgltf_accessor_read_float(acc, (cgltf_size)i, tmp, 2u)) {
        out[0] = tmp[0]; out[1] = tmp[1];
    }
}

static void read_color(const cgltf_accessor *acc, size_t i, float out[4]) {
    out[0] = out[1] = out[2] = out[3] = 1.0f;
    if (!acc || i >= acc->count) return;
    cgltf_size comps = cgltf_num_components(acc->type);
    if (comps < 3u || comps > 4u) return;
    float tmp[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    if (cgltf_accessor_read_float(acc, (cgltf_size)i, tmp, 4u)) {
        out[0] = tmp[0]; out[1] = tmp[1]; out[2] = tmp[2];
        out[3] = (comps == 4u) ? tmp[3] : 1.0f;
    }
}

/* Convert primitive indices to a triangle list (raw vertex indices). */
static bool build_triangles(const cgltf_primitive *prim, uint32_t vertex_count,
                            uint32_t neg_scale,
                            uint32_t **out_tris, uint32_t *out_tri_count) {
    *out_tris = NULL;
    *out_tri_count = 0u;
    if (prim->type != cgltf_primitive_type_triangles &&
        prim->type != cgltf_primitive_type_triangle_strip &&
        prim->type != cgltf_primitive_type_triangle_fan) {
        return true;
    }

    uint32_t ic = 0u;
    if (prim->indices) {
        if (prim->indices->count > UINT32_MAX) return false;
        ic = (uint32_t)prim->indices->count;
    } else {
        ic = vertex_count;
    }
    if (ic < 3u) return true;

    uint32_t *raw = (uint32_t *)malloc((size_t)ic * sizeof(uint32_t));
    if (!raw) return false;
    if (prim->indices) {
        for (uint32_t i = 0; i < ic; ++i) {
            cgltf_size idx = cgltf_accessor_read_index(prim->indices, (cgltf_size)i);
            raw[i] = (idx < (cgltf_size)vertex_count) ? (uint32_t)idx : UINT32_MAX;
        }
    } else {
        for (uint32_t i = 0; i < ic; ++i) raw[i] = i;
    }

    uint32_t max_tris = (prim->type == cgltf_primitive_type_triangles) ? ic / 3u : ic - 2u;
    if (max_tris > UINT32_MAX / 3u) {
        free(raw);
        return false;
    }
    uint32_t *tris = (uint32_t *)malloc((size_t)max_tris * 3u * sizeof(uint32_t));
    if (!tris) {
        free(raw);
        return false;
    }

    uint32_t out_n = 0u;
    if (prim->type == cgltf_primitive_type_triangles) {
        for (uint32_t i = 0; i + 2u < ic; i += 3u) {
            uint32_t a = raw[i], b = raw[i + 1u], c = raw[i + 2u];
            if (a == UINT32_MAX || b == UINT32_MAX || c == UINT32_MAX) continue;
            if (neg_scale) { uint32_t t = b; b = c; c = t; }
            tris[out_n * 3u] = a; tris[out_n * 3u + 1u] = b; tris[out_n * 3u + 2u] = c;
            ++out_n;
        }
    } else if (prim->type == cgltf_primitive_type_triangle_strip) {
        for (uint32_t i = 0; i + 2u < ic; ++i) {
            uint32_t a = raw[i], b = raw[i + 1u], c = raw[i + 2u];
            if (a == UINT32_MAX || b == UINT32_MAX || c == UINT32_MAX) continue;
            if (i & 1u) { uint32_t t = a; a = b; b = t; }
            if (neg_scale) { uint32_t t = b; b = c; c = t; }
            tris[out_n * 3u] = a; tris[out_n * 3u + 1u] = b; tris[out_n * 3u + 2u] = c;
            ++out_n;
        }
    } else {
        for (uint32_t i = 0; i + 2u < ic; ++i) {
            uint32_t a = raw[0], b = raw[i + 1u], c = raw[i + 2u];
            if (a == UINT32_MAX || b == UINT32_MAX || c == UINT32_MAX) continue;
            if (neg_scale) { uint32_t t = b; b = c; c = t; }
            tris[out_n * 3u] = a; tris[out_n * 3u + 1u] = b; tris[out_n * 3u + 2u] = c;
            ++out_n;
        }
    }
    free(raw);
    if (out_n == 0u) {
        free(tris);
        return true;
    }
    *out_tris = tris;
    *out_tri_count = out_n;
    return true;
}

static bool append_primitive(GltfBuilder *b, const cgltf_data *data,
                             const cgltf_primitive *prim, const float world[16],
                             const cgltf_mesh *mesh, const cgltf_node *node) {
    const cgltf_accessor *pos_acc = cgltf_find_accessor(prim, cgltf_attribute_type_position, 0);
    if (!pos_acc || pos_acc->count == 0u) return true;
    if (pos_acc->count > UINT32_MAX) return false;
    uint32_t vc = (uint32_t)pos_acc->count;

    const cgltf_accessor *nrm_acc = cgltf_find_accessor(prim, cgltf_attribute_type_normal, 0);
    const cgltf_accessor *uv_acc  = cgltf_find_accessor(prim, cgltf_attribute_type_texcoord, 0);
    const cgltf_accessor *col_acc = cgltf_find_accessor(prim, cgltf_attribute_type_color, 0);
    if (nrm_acc && nrm_acc->count != vc) nrm_acc = NULL;
    if (uv_acc && uv_acc->count != vc) uv_acc = NULL;
    if (col_acc && col_acc->count != vc) col_acc = NULL;

    float nm[9];
    normal_matrix(world, nm);
    uint32_t neg_scale = mat4_det3(world) < 0.0f;

    uint32_t *tris = NULL;
    uint32_t tri_count = 0u;
    if (!build_triangles(prim, vc, neg_scale, &tris, &tri_count)) return false;
    if (tri_count == 0u) return true;

    int32_t material = prim->material ? (int32_t)cgltf_material_index(data, prim->material) : -1;
    uint32_t first_vertex  = b->vertex_count;
    uint32_t first_index   = b->index_count;
    uint32_t added_vertices = 0u;
    uint32_t added_indices  = tri_count * 3u;

    if (!builder_ensure_indices(b, added_indices)) {
        free(tris);
        return false;
    }

    if (nrm_acc) {
        if (!builder_ensure_vertices(b, vc)) {
            free(tris);
            return false;
        }
        for (uint32_t i = 0; i < vc; ++i) {
            MuGltfVertex v;
            memset(&v, 0, sizeof(v));
            float p[3] = {0.0f, 0.0f, 0.0f};
            cgltf_accessor_read_float(pos_acc, i, p, 3u);
            transform_point(world, p, v.pos);
            float n[3] = {0.0f, 1.0f, 0.0f};
            cgltf_accessor_read_float(nrm_acc, i, n, 3u);
            transform_normal(nm, n, v.normal);
            read_uv(uv_acc, i, v.uv);
            read_color(col_acc, i, v.color);
            if (!builder_push_vertex(b, &v)) {
                free(tris);
                return false;
            }
        }
        for (uint32_t i = 0; i < added_indices; ++i) {
            b->indices[b->index_count++] = first_vertex + tris[i];
        }
        added_vertices = vc;
    } else {
        /* Flat normals: expand each triangle to three unique vertices. */
        if (!builder_ensure_vertices(b, added_indices)) {
            free(tris);
            return false;
        }
        for (uint32_t t = 0; t < tri_count; ++t) {
            uint32_t ti[3] = { tris[t * 3u], tris[t * 3u + 1u], tris[t * 3u + 2u] };
            float wp[3][3];
            for (int c = 0; c < 3; ++c) {
                float p[3] = {0.0f, 0.0f, 0.0f};
                cgltf_accessor_read_float(pos_acc, ti[c], p, 3u);
                transform_point(world, p, wp[c]);
            }
            float e1[3] = { wp[1][0] - wp[0][0], wp[1][1] - wp[0][1], wp[1][2] - wp[0][2] };
            float e2[3] = { wp[2][0] - wp[0][0], wp[2][1] - wp[0][1], wp[2][2] - wp[0][2] };
            float fn[3] = {
                e1[1] * e2[2] - e1[2] * e2[1],
                e1[2] * e2[0] - e1[0] * e2[2],
                e1[0] * e2[1] - e1[1] * e2[0]
            };
            float len = sqrtf(fn[0] * fn[0] + fn[1] * fn[1] + fn[2] * fn[2]);
            if (len > 1e-12f) {
                fn[0] /= len; fn[1] /= len; fn[2] /= len;
            } else {
                fn[0] = 0.0f; fn[1] = 1.0f; fn[2] = 0.0f;
            }
            for (int c = 0; c < 3; ++c) {
                MuGltfVertex v;
                memset(&v, 0, sizeof(v));
                v.pos[0] = wp[c][0]; v.pos[1] = wp[c][1]; v.pos[2] = wp[c][2];
                v.normal[0] = fn[0]; v.normal[1] = fn[1]; v.normal[2] = fn[2];
                read_uv(uv_acc, ti[c], v.uv);
                read_color(col_acc, ti[c], v.color);
                if (!builder_push_vertex(b, &v)) {
                    free(tris);
                    return false;
                }
            }
            b->indices[b->index_count++] = first_vertex + t * 3u;
            b->indices[b->index_count++] = first_vertex + t * 3u + 1u;
            b->indices[b->index_count++] = first_vertex + t * 3u + 2u;
        }
        added_vertices = added_indices;
    }
    free(tris);

    if (!builder_ensure_primitives(b, 1u)) return false;
    MuGltfPrimitive *pr = &b->primitives[b->primitive_count++];
    memset(pr, 0, sizeof(*pr));
    pr->first_index  = first_index;
    pr->index_count  = added_indices;
    pr->first_vertex = first_vertex;
    pr->vertex_count = added_vertices;
    pr->material = material;
    pr->mesh = mesh ? (int32_t)cgltf_mesh_index(data, mesh) : -1;
    pr->node = node ? (int32_t)cgltf_node_index(data, node) : -1;
    if (mesh && mesh->name) copy_str(pr->name, sizeof(pr->name), mesh->name);
    else if (node && node->name) copy_str(pr->name, sizeof(pr->name), node->name);
    return true;
}

static bool visit_node(GltfBuilder *b, const cgltf_data *data,
                       const cgltf_node *node, int depth) {
    if (!node) return true;
    if (depth > 256) return true;
    float world[16];
    cgltf_node_transform_world(node, world);
    if (node->mesh) {
        for (cgltf_size i = 0; i < node->mesh->primitives_count; ++i) {
            if (!append_primitive(b, data, &node->mesh->primitives[i], world,
                                  node->mesh, node))
                return false;
        }
    }
    for (cgltf_size i = 0; i < node->children_count; ++i) {
        if (!visit_node(b, data, node->children[i], depth + 1)) return false;
    }
    return true;
}

static int32_t texture_image_index(const cgltf_data *data, const cgltf_texture_view *view) {
    if (!view || !view->texture || !view->texture->image) return -1;
    return (int32_t)cgltf_image_index(data, view->texture->image);
}

static bool load_materials(const cgltf_data *data, MuGltfModel *model) {
    model->material_count = (uint32_t)data->materials_count;
    if (model->material_count == 0u) return true;
    model->materials = (MuGltfMaterial *)calloc(model->material_count, sizeof(MuGltfMaterial));
    if (!model->materials) return false;
    for (uint32_t i = 0; i < model->material_count; ++i) {
        const cgltf_material *src = &data->materials[i];
        MuGltfMaterial *dst = &model->materials[i];
        copy_str(dst->name, sizeof(dst->name), src->name);
        dst->base_color[0] = 1.0f; dst->base_color[1] = 1.0f;
        dst->base_color[2] = 1.0f; dst->base_color[3] = 1.0f;
        dst->metallic = 1.0f;
        dst->roughness = 1.0f;
        dst->emissive[0] = dst->emissive[1] = dst->emissive[2] = 0.0f;
        dst->alpha_mode = MU_GLTF_ALPHA_OPAQUE;
        dst->alpha_cutoff = src->alpha_cutoff;
        dst->double_sided = src->double_sided != 0;
        dst->base_color_image = -1;
        dst->metallic_roughness_image = -1;
        dst->normal_image = -1;
        dst->emissive_image = -1;

        if (src->has_pbr_metallic_roughness) {
            const cgltf_pbr_metallic_roughness *pbr = &src->pbr_metallic_roughness;
            for (int k = 0; k < 4; ++k) dst->base_color[k] = pbr->base_color_factor[k];
            dst->metallic = pbr->metallic_factor;
            dst->roughness = pbr->roughness_factor;
            dst->base_color_image = texture_image_index(data, &pbr->base_color_texture);
            dst->metallic_roughness_image = texture_image_index(data, &pbr->metallic_roughness_texture);
        }
        for (int k = 0; k < 3; ++k) dst->emissive[k] = src->emissive_factor[k];
        dst->normal_image = texture_image_index(data, &src->normal_texture);
        dst->emissive_image = texture_image_index(data, &src->emissive_texture);

        if (src->alpha_mode == cgltf_alpha_mode_mask) dst->alpha_mode = MU_GLTF_ALPHA_MASK;
        else if (src->alpha_mode == cgltf_alpha_mode_blend) dst->alpha_mode = MU_GLTF_ALPHA_BLEND;
    }
    return true;
}

static bool load_images(const cgltf_data *data, MuGltfModel *model) {
    model->image_count = (uint32_t)data->images_count;
    if (model->image_count == 0u) return true;
    model->images = (MuGltfImage *)calloc(model->image_count, sizeof(MuGltfImage));
    if (!model->images) return false;
    for (uint32_t i = 0; i < model->image_count; ++i) {
        const cgltf_image *src = &data->images[i];
        MuGltfImage *dst = &model->images[i];
        copy_str(dst->name, sizeof(dst->name), src->name);
        copy_str(dst->uri, sizeof(dst->uri), src->uri);
        copy_str(dst->mime_type, sizeof(dst->mime_type), src->mime_type);
        if (src->buffer_view && src->buffer_view->size > 0u) {
            const uint8_t *bytes = cgltf_buffer_view_data(src->buffer_view);
            if (bytes) {
                dst->data = (uint8_t *)malloc((size_t)src->buffer_view->size);
                if (!dst->data) return false;
                memcpy(dst->data, bytes, (size_t)src->buffer_view->size);
                dst->size = (size_t)src->buffer_view->size;
            }
        }
    }
    return true;
}

bool mu_gltf_load(MuGltfModel *model, const char *path) {
    if (!model || !path) return false;
    memset(model, 0, sizeof(*model));

    cgltf_options opts;
    memset(&opts, 0, sizeof(opts));
    cgltf_data *data = NULL;
    cgltf_result res = cgltf_parse_file(&opts, path, &data);
    if (res != cgltf_result_success) {
        fprintf(stderr, "[mu_gltf] %s: parse failed (%d)\n", path, (int)res);
        return false;
    }
    res = cgltf_load_buffers(&opts, data, path);
    if (res != cgltf_result_success) {
        fprintf(stderr, "[mu_gltf] %s: buffer load failed (%d)\n", path, (int)res);
        cgltf_free(data);
        return false;
    }

    GltfBuilder b;
    memset(&b, 0, sizeof(b));
    b.bounds_min[0] = b.bounds_min[1] = b.bounds_min[2] = FLT_MAX;
    b.bounds_max[0] = b.bounds_max[1] = b.bounds_max[2] = -FLT_MAX;

    bool ok = true;
    const cgltf_scene *scene = NULL;
    if (data->scenes_count > 0u) {
        cgltf_size si = data->scene ? (cgltf_size)(data->scene - data->scenes) : 0u;
        if (si < data->scenes_count) scene = &data->scenes[si];
    }
    if (scene) {
        for (cgltf_size i = 0; i < scene->nodes_count && ok; ++i) {
            ok = visit_node(&b, data, scene->nodes[i], 0);
        }
    } else {
        for (cgltf_size i = 0; i < data->nodes_count && ok; ++i) {
            if (!data->nodes[i].parent) ok = visit_node(&b, data, &data->nodes[i], 0);
        }
    }
    if (ok && b.primitive_count == 0u) {
        /* Fallback for files with meshes not referenced by scene nodes. */
        float ident[16] = {
            1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1
        };
        for (cgltf_size m = 0; m < data->meshes_count && ok; ++m) {
            for (cgltf_size p = 0; p < data->meshes[m].primitives_count && ok; ++p) {
                ok = append_primitive(&b, data, &data->meshes[m].primitives[p], ident,
                                      &data->meshes[m], NULL);
            }
        }
    }

    if (ok) {
        model->vertices = b.vertices;
        model->vertex_count = b.vertex_count;
        model->indices = b.indices;
        model->index_count = b.index_count;
        model->primitives = b.primitives;
        model->primitive_count = b.primitive_count;
        if (b.vertex_count > 0u) {
            for (int k = 0; k < 3; ++k) {
                model->bounds_min[k] = b.bounds_min[k];
                model->bounds_max[k] = b.bounds_max[k];
            }
        }
        b.vertices = NULL; b.indices = NULL; b.primitives = NULL;
        ok = load_materials(data, model) && load_images(data, model);
    }

    free(b.vertices);
    free(b.indices);
    free(b.primitives);
    cgltf_free(data);

    if (!ok) {
        fprintf(stderr, "[mu_gltf] %s: load failed\n", path);
        mu_gltf_free(model);
        return false;
    }
    return true;
}

void mu_gltf_free(MuGltfModel *model) {
    if (!model) return;
    free(model->vertices);
    free(model->indices);
    free(model->primitives);
    free(model->materials);
    if (model->images) {
        for (uint32_t i = 0; i < model->image_count; ++i) free(model->images[i].data);
        free(model->images);
    }
    memset(model, 0, sizeof(*model));
}
