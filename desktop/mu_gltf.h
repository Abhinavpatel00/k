/*
 * mu_gltf.h -- reusable glTF 2.0 / GLB mesh loader built on cgltf.
 *
 * Loads a .glb or .gltf file into flat CPU arrays:
 *   - all scene-node instances are flattened with their world transforms applied
 *   - triangle strips/fans are converted to triangles
 *   - missing normals are generated as flat per-face normals
 *   - positions use model space (Y-up, right-handed, no normalization)
 *
 *   MuGltfModel model;
 *   if (mu_gltf_load(&model, "assets/chair.glb")) {
 *       for (uint32_t i = 0; i < model.primitive_count; ++i) {
 *           MuGltfPrimitive *p = &model.primitives[i];
 *           // draw model.vertices with model.indices [p->first_index .. +p->index_count]
 *       }
 *       mu_gltf_free(&model);
 *   }
 *
 * glTF baseColorFactor/emissiveFactor/COLOR_0 are linear RGB. The final base
 * color is material.base_color * vertex.color (when textures are not used).
 * Embedded image bytes (GLB bufferView) are copied into MuGltfImage.data;
 * external/URI images leave data NULL and keep uri/mime_type.
 */
#ifndef MU_GLTF_H
#define MU_GLTF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MuGltfVertex {
    float pos[3];
    float normal[3];
    float uv[2];     /* TEXCOORD_0, default (0,0) */
    float color[4];  /* COLOR_0 * material base color is applied by user; default (1,1,1,1) */
} MuGltfVertex; /* 48 bytes */

typedef struct MuGltfPrimitive {
    uint32_t first_index;   /* offset into model.indices */
    uint32_t index_count;
    uint32_t first_vertex;  /* offset into model.vertices */
    uint32_t vertex_count;
    int32_t  material;      /* index into model.materials, or -1 */
    int32_t  mesh;          /* source glTF mesh index, or -1 */
    int32_t  node;          /* source glTF node index, or -1 */
    char     name[64];      /* mesh name, else node name */
} MuGltfPrimitive;

typedef enum MuGltfAlphaMode {
    MU_GLTF_ALPHA_OPAQUE = 0,
    MU_GLTF_ALPHA_MASK,
    MU_GLTF_ALPHA_BLEND
} MuGltfAlphaMode;

typedef struct MuGltfMaterial {
    char            name[64];
    float           base_color[4]; /* linear RGBA, default (1,1,1,1) */
    float           metallic;      /* default 1 */
    float           roughness;     /* default 1 */
    float           emissive[3];   /* linear RGB, default (0,0,0) */
    MuGltfAlphaMode alpha_mode;
    float           alpha_cutoff;
    bool            double_sided;
    int32_t         base_color_image;          /* index into model.images, or -1 */
    int32_t         metallic_roughness_image;
    int32_t         normal_image;
    int32_t         emissive_image;
} MuGltfMaterial;

typedef struct MuGltfImage {
    char     name[64];
    char     uri[256];
    char     mime_type[32];
    uint8_t *data;      /* owned raw encoded bytes (PNG/JPEG/...), or NULL */
    size_t   size;
} MuGltfImage;

typedef struct MuGltfModel {
    MuGltfVertex    *vertices;
    uint32_t         vertex_count;
    uint32_t        *indices;
    uint32_t         index_count;
    MuGltfPrimitive *primitives;
    uint32_t         primitive_count;
    MuGltfMaterial  *materials;
    uint32_t         material_count;
    MuGltfImage     *images;
    uint32_t         image_count;
    float            bounds_min[3];
    float            bounds_max[3];
} MuGltfModel;

/* Load a .glb/.gltf file. Returns false on failure (model is zeroed). */
bool mu_gltf_load(MuGltfModel *model, const char *path);

/* Release all memory owned by model and zero it. Safe on zeroed model. */
void mu_gltf_free(MuGltfModel *model);

#ifdef __cplusplus
}
#endif

#endif /* MU_GLTF_H */
