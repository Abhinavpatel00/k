/*
 * mu_vk_mobile_2d.h -- optional zero-alloc sprite/quad/debug-draw batcher.
 *
 * Kept strictly separate from mu_vk_mobile.h so the core renderer stays pure
 * low-level GPU. Streams packed 20 B vertices into vbo_ring_alloc and uses one
 * shared static 16-bit index buffer (0,1,2, 2,3,0 per quad).
 */
#ifndef MU_VK_MOBILE_2D_H
#define MU_VK_MOBILE_2D_H

#include "mu_vk_mobile.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef MU_VKM_2D_MAX_QUADS
#define MU_VKM_2D_MAX_QUADS 4096u
#endif

typedef struct SpriteVertex {
    float    x, y;
    float    u, v;
    uint32_t rgba; /* packed RGBA8 */
} SpriteVertex;

typedef struct Batch2D {
    Ctx          *ctx;
    Buf           index_buf;     /* static U16 quad indices */
    Pipe          active_pipe;
    Set           active_set;    /* set 1 material/atlas */
    SpriteVertex *verts;         /* mapped slice in rings.vertex */
    VkBuffer      vk_vb;
    uint32_t      vb_off;
    uint32_t      quad_count;
    uint32_t      max_quads;
    uint32_t      draw_calls;
} Batch2D;

MU_INLINE bool batch2d_init(Batch2D *b, Ctx *c, uint32_t max_quads)
{
    if (!b || !c) return false;
    uint32_t mq = max_quads ? max_quads : MU_VKM_2D_MAX_QUADS;
    if (mq > 10922u) mq = 10922u; /* U16 vertex limit: 4 * 10922 < 65535 */

    size_t ib_bytes = (size_t)mq * 6u * sizeof(uint16_t);
    uint16_t *idx = (uint16_t *)MU_MALLOC(ib_bytes);
    if (!idx) return false;
    for (uint32_t i = 0; i < mq; ++i) {
        uint16_t v = (uint16_t)(i * 4u);
        idx[i * 6u + 0u] = v + 0u;
        idx[i * 6u + 1u] = v + 1u;
        idx[i * 6u + 2u] = v + 2u;
        idx[i * 6u + 3u] = v + 2u;
        idx[i * 6u + 4u] = v + 3u;
        idx[i * 6u + 5u] = v + 0u;
    }

    BufDesc bd = { (uint64_t)ib_bytes, BUF_INDEX | BUF_DST, MEM_GPU_ONLY, false };
    Buf ib = buf_create(c, &bd);
    if (!buf_valid(ib)) { MU_FREE(idx); return false; }
    buf_upload(c, ib, 0u, idx, (uint64_t)ib_bytes);
    MU_FREE(idx);

    b->ctx         = c;
    b->index_buf   = ib;
    b->active_pipe = PIPE_NULL;
    b->active_set  = SET_NULL;
    b->verts       = NULL;
    b->vk_vb       = VK_NULL_HANDLE;
    b->vb_off      = 0u;
    b->quad_count  = 0u;
    b->max_quads   = mq;
    b->draw_calls  = 0u;
    return true;
}

MU_INLINE void batch2d_destroy(Batch2D *b)
{
    if (!b || !b->ctx) return;
    if (buf_valid(b->index_buf)) buf_destroy(b->ctx, b->index_buf);
    b->index_buf = BUF_NULL;
    b->ctx = NULL;
}

MU_INLINE void batch2d_begin(Batch2D *b, Pipe pipe, Set material_set)
{
    b->active_pipe = pipe;
    b->active_set  = material_set;
    b->quad_count  = 0u;
    b->draw_calls  = 0u;
    b->verts = (SpriteVertex *)vbo_ring_alloc(
        b->ctx, b->max_quads * 4u * (uint32_t)sizeof(SpriteVertex), 16u,
        &b->vk_vb, &b->vb_off);
}

MU_INLINE void batch2d_flush(Batch2D *b)
{
    if (!b || b->quad_count == 0u || !b->verts) return;
    Cmd *cmd = &b->ctx->cmd;
    if (pipe_valid(b->active_pipe)) cmd_bind_pipe(cmd, b->active_pipe);
    if (set_valid(b->active_set))   cmd_bind_set(cmd, MU_SET_MATERIAL, b->active_set);
    cmd_bind_vb_raw(cmd, 0u, b->vk_vb, (uint64_t)b->vb_off);
    cmd_bind_ib(cmd, b->index_buf, 0u, INDEX_U16);
    draw_indexed(cmd, b->quad_count * 6u, 1u, 0u, 0, 0u);
    ++b->draw_calls;
    b->quad_count = 0u;
    b->verts = (SpriteVertex *)vbo_ring_alloc(
        b->ctx, b->max_quads * 4u * (uint32_t)sizeof(SpriteVertex), 16u,
        &b->vk_vb, &b->vb_off);
}

MU_INLINE void batch2d_quad(Batch2D *b, float x, float y, float w, float h,
                            float u0, float v0, float u1, float v1, uint32_t rgba)
{
    if (!b->verts) return;
    if (b->quad_count >= b->max_quads) batch2d_flush(b);
    if (!b->verts) return;
    SpriteVertex *v = b->verts + b->quad_count * 4u;
    v[0] = (SpriteVertex){ x,     y,     u0, v0, rgba };
    v[1] = (SpriteVertex){ x + w, y,     u1, v0, rgba };
    v[2] = (SpriteVertex){ x + w, y + h, u1, v1, rgba };
    v[3] = (SpriteVertex){ x,     y + h, u0, v1, rgba };
    ++b->quad_count;
}

MU_INLINE void batch2d_set_material(Batch2D *b, Set material_set)
{
    if (material_set.h != b->active_set.h) {
        batch2d_flush(b);
        b->active_set = material_set;
    }
}

MU_INLINE void batch2d_rect(Batch2D *b, float x, float y, float w, float h, uint32_t rgba)
{
    batch2d_quad(b, x, y, w, h, 0.0f, 0.0f, 1.0f, 1.0f, rgba);
}

MU_INLINE void batch2d_end(Batch2D *b)
{
    batch2d_flush(b);
    b->verts = NULL;
}

#ifdef __cplusplus
}
#endif

#endif /* MU_VK_MOBILE_2D_H */
