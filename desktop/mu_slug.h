/*
 * mu_slug.h -- Reusable GPU quadratic-Bezier vector text engine (Slug algorithm)
 * for the mu_vk Vulkan 1.3 BDA renderer.
 *
 * Single-header C11 library. Include after mu_vk.h (or standalone; it includes
 * mu_vk.h and mu_slug_font.h directly).
 */
#ifndef MU_SLUG_H
#define MU_SLUG_H

#include "mu_slug_font.h"
#include "mu_vk.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef MU_SLUG_MAX_GLYPHS_3D
#define MU_SLUG_MAX_GLYPHS_3D 2048u
#endif
#ifndef MU_SLUG_MAX_GLYPHS_2D
#define MU_SLUG_MAX_GLYPHS_2D 2048u
#endif

#define MU_SLUG_MAX_GLYPHS_PER_FRAME (MU_SLUG_MAX_GLYPHS_3D + MU_SLUG_MAX_GLYPHS_2D)

typedef enum SlugFx {
    SLUG_FX_NONE     = 0u,
    SLUG_FX_OUTLINE  = 1u << 0,
    SLUG_FX_SHADOW   = 1u << 1,
    SLUG_FX_GRADIENT = 1u << 2,
    SLUG_FX_POP      = 1u << 3,
    SLUG_FX_BOUNCE   = 1u << 4,
    SLUG_FX_WAVE     = 1u << 5,
    SLUG_FX_SHAKE    = 1u << 6
} SlugFx;

typedef struct SlugInstance {
    float    pos_size[4];     /* xyz = anchor (px in 2D, world in 3D), w = em size */
    float    color[4];        /* rgba (sRGB fill + alpha) */
    float    outline_anim[4]; /* rgb = sRGB outline, w = anim_t (0..1) */
    float    layout[4];       /* x = x_off_em, y = glyph_idx, z = scale_mul, w = y_off_em */
    uint32_t ids_fx[4];       /* x = ascii_idx, y = mode (0=2D,1=3D), z = fx_flags, w = seed */
} SlugInstance; /* 80 bytes */

typedef struct SlugPush {
    uint64_t curves_addr;
    uint64_t glyphs_addr;
    uint64_t instances_addr;
    uint32_t pad0;
    uint32_t pad1;
} SlugPush; /* 32 bytes */

typedef struct SlugFrameUbo {
    float vp[16];             /* column-major VP (reverse-Z) */
    float cam_right_time[4];  /* xyz = camera right, w = elapsed time */
    float cam_up_res_x[4];    /* xyz = camera up, w = win_w */
    float resolution_pad[4];  /* x = win_w, y = win_h, z = 0, w = 0 */
} SlugFrameUbo; /* 112 bytes */

MU_STATIC_ASSERT(sizeof(SlugCurve) == 32u, "SlugCurve must be 32 bytes");
MU_STATIC_ASSERT(sizeof(SlugGlyph) == 16u, "SlugGlyph must be 16 bytes");
MU_STATIC_ASSERT(sizeof(SlugInstance) == 80u, "SlugInstance must be 80 bytes");
MU_STATIC_ASSERT(sizeof(SlugPush) == 32u, "SlugPush must be 32 bytes");

typedef struct SlugCtx {
    Shader   shader;
    Pipeline pipe_2d;
    Pipeline pipe_3d;
    Buffer   curves;
    Buffer   glyphs;
    Buffer   instances;
    uint8_t *inst_mapped;
    uint64_t curves_addr;
    uint64_t glyphs_addr;
    uint64_t inst_base_addr;
    uint32_t frame_slot;
    uint32_t count_3d;
    uint32_t count_2d;
    uint32_t string_seed;
} SlugCtx;

static inline float mu_slug__char_scale(unsigned char ch) {
    if (ch >= 'a' && ch <= 'z' && ch != 'x') return 0.84f;
    return 1.0f;
}

static inline float mu_slug__line_width_em(const char *text) {
    if (!text) return 0.0f;
    float w = 0.0f;
    for (const char *p = text; *p && *p != '\n'; ++p) {
        unsigned char ch = (unsigned char)*p;
        if (ch < 128u) {
            w += kSlugGlyphs[ch].advance * mu_slug__char_scale(ch);
        }
    }
    return w;
}

static inline void mu_slug_shutdown(SlugCtx *s, Ctx *ctx) {
    if (!s || !ctx) return;
    if (s->inst_mapped && s->instances.h) {
        buffer_unmap(ctx, s->instances);
        s->inst_mapped = NULL;
    }
    destroy_buffer(ctx, s->instances);
    destroy_buffer(ctx, s->glyphs);
    destroy_buffer(ctx, s->curves);
    destroy_pipeline(ctx, s->pipe_3d);
    destroy_pipeline(ctx, s->pipe_2d);
    destroy_shader(ctx, s->shader);
    memset(s, 0, sizeof(*s));
}

static inline bool mu_slug_init(SlugCtx *s, Ctx *ctx, Format color_fmt,
                                Format depth_fmt, const char *shader_path) {
    if (!s || !ctx || !shader_path) return false;
    memset(s, 0, sizeof(*s));

    s->shader = create_shader_slang(ctx, shader_path);
    if (!s->shader.h) return false;

    PipelineDesc pd_3d = {
        .shader           = s->shader,
        .num_colors       = 1u,
        .color_formats[0] = color_fmt,
        .depth_format     = depth_fmt,
        .blend[0]         = blend_preset(BLEND_ALPHA),
        .topology_class   = TOPOLOGY_CLASS_TRIANGLE,
        .debug_name       = "mu_slug_3d",
    };
    s->pipe_3d = create_pipeline(ctx, &pd_3d);
    if (!s->pipe_3d.h) {
        mu_slug_shutdown(s, ctx);
        return false;
    }

    PipelineDesc pd_2d = {
        .shader           = s->shader,
        .num_colors       = 1u,
        .color_formats[0] = color_fmt,
        .depth_format     = depth_fmt,
        .blend[0]         = blend_preset(BLEND_ALPHA),
        .topology_class   = TOPOLOGY_CLASS_TRIANGLE,
        .debug_name       = "mu_slug_2d",
    };
    s->pipe_2d = create_pipeline(ctx, &pd_2d);
    if (!s->pipe_2d.h) {
        mu_slug_shutdown(s, ctx);
        return false;
    }

    BufferDesc cb_desc = {
        .size_bytes = sizeof(kSlugCurves),
        .usage      = BUFFER_USAGE_SHADER_DEVICE_ADDRESS | BUFFER_USAGE_STORAGE,
        .memory     = MEM_HOST_UPLOAD,
        .debug_name = "mu_slug_curves",
    };
    s->curves = create_buffer(ctx, &cb_desc);
    if (!s->curves.h) {
        mu_slug_shutdown(s, ctx);
        return false;
    }
    void *cp = buffer_map(ctx, s->curves);
    if (!cp) {
        mu_slug_shutdown(s, ctx);
        return false;
    }
    memcpy(cp, kSlugCurves, sizeof(kSlugCurves));
    buffer_unmap(ctx, s->curves);
    s->curves_addr = buffer_address(ctx, s->curves);

    BufferDesc gb_desc = {
        .size_bytes = sizeof(kSlugGlyphs),
        .usage      = BUFFER_USAGE_SHADER_DEVICE_ADDRESS | BUFFER_USAGE_STORAGE,
        .memory     = MEM_HOST_UPLOAD,
        .debug_name = "mu_slug_glyphs",
    };
    s->glyphs = create_buffer(ctx, &gb_desc);
    if (!s->glyphs.h) {
        mu_slug_shutdown(s, ctx);
        return false;
    }
    void *gp = buffer_map(ctx, s->glyphs);
    if (!gp) {
        mu_slug_shutdown(s, ctx);
        return false;
    }
    memcpy(gp, kSlugGlyphs, sizeof(kSlugGlyphs));
    buffer_unmap(ctx, s->glyphs);
    s->glyphs_addr = buffer_address(ctx, s->glyphs);

    uint64_t slot_bytes = (uint64_t)MU_SLUG_MAX_GLYPHS_PER_FRAME * sizeof(SlugInstance);
    BufferDesc ib_desc = {
        .size_bytes = slot_bytes * MU_VK_FRAMES_IN_FLIGHT,
        .usage      = BUFFER_USAGE_SHADER_DEVICE_ADDRESS | BUFFER_USAGE_STORAGE,
        .memory     = MEM_HOST_UPLOAD,
        .debug_name = "mu_slug_instances",
    };
    s->instances = create_buffer(ctx, &ib_desc);
    if (!s->instances.h) {
        mu_slug_shutdown(s, ctx);
        return false;
    }
    s->inst_mapped = (uint8_t *)buffer_map(ctx, s->instances);
    if (!s->inst_mapped) {
        mu_slug_shutdown(s, ctx);
        return false;
    }
    s->inst_base_addr = buffer_address(ctx, s->instances);
    return true;
}

static inline void mu_slug_begin(SlugCtx *s, uint32_t frame_slot) {
    if (!s) return;
    s->frame_slot  = frame_slot % MU_VK_FRAMES_IN_FLIGHT;
    s->count_3d    = 0u;
    s->count_2d    = 0u;
    s->string_seed = 0u;
}

static inline float mu_slug_measure(const char *text, float scale) {
    if (!text) return 0.0f;
    float max_w = 0.0f;
    const char *p = text;
    while (*p) {
        float w = mu_slug__line_width_em(p);
        if (w > max_w) max_w = w;
        while (*p && *p != '\n') ++p;
        if (*p == '\n') ++p;
    }
    return max_w * scale;
}

static inline void mu_slug__emit_text(SlugCtx *s, const char *text,
                                      float ax, float ay, float az, float size,
                                      uint32_t mode, uint32_t fx,
                                      float r, float g, float b, float a,
                                      float out_r, float out_g, float out_b,
                                      float anim_t, bool center,
                                      float line_step_sign) {
    if (!s || !s->inst_mapped || !text || !text[0] || size <= 0.0f || a <= 0.002f) {
        return;
    }

    uint64_t slot_off = (uint64_t)s->frame_slot *
                        ((uint64_t)MU_SLUG_MAX_GLYPHS_PER_FRAME * sizeof(SlugInstance));
    SlugInstance *dst_base = (SlugInstance *)(s->inst_mapped + slot_off);
    uint32_t seed = ++s->string_seed;

    uint32_t *counter = (mode == 0u) ? &s->count_2d : &s->count_3d;
    uint32_t  cap     = (mode == 0u) ? MU_SLUG_MAX_GLYPHS_2D : MU_SLUG_MAX_GLYPHS_3D;
    uint32_t  base    = (mode == 0u) ? MU_SLUG_MAX_GLYPHS_3D : 0u;

    float y_off_em = 0.0f;
    float g_idx    = 0.0f;
    const char *p  = text;

    while (*p) {
        float line_w = mu_slug__line_width_em(p);
        float x_off_em = center ? (-0.5f * line_w) : 0.0f;

        while (*p && *p != '\n') {
            unsigned char ch = (unsigned char)*p++;
            if (ch >= 128u) continue;
            const SlugGlyph *gl = &kSlugGlyphs[ch];
            float sm = mu_slug__char_scale(ch);

            if (gl->curve_count > 0u && *counter < cap) {
                SlugInstance *inst = &dst_base[base + (*counter)++];
                inst->pos_size[0]     = ax;
                inst->pos_size[1]     = ay;
                inst->pos_size[2]     = az;
                inst->pos_size[3]     = size;
                inst->color[0]        = r;
                inst->color[1]        = g;
                inst->color[2]        = b;
                inst->color[3]        = a;
                inst->outline_anim[0] = out_r;
                inst->outline_anim[1] = out_g;
                inst->outline_anim[2] = out_b;
                inst->outline_anim[3] = anim_t;
                inst->layout[0]       = x_off_em;
                inst->layout[1]       = g_idx;
                inst->layout[2]       = sm;
                inst->layout[3]       = y_off_em;
                inst->ids_fx[0]       = (uint32_t)ch;
                inst->ids_fx[1]       = mode;
                inst->ids_fx[2]       = fx;
                inst->ids_fx[3]       = seed;
            }
            x_off_em += gl->advance * sm;
            g_idx += 1.0f;
        }
        if (*p == '\n') {
            ++p;
            y_off_em += 1.28f * line_step_sign;
        }
    }
}

static inline void mu_slug_text_2d(SlugCtx *s, const char *text,
                                   float x, float y, float size_px, uint32_t fx,
                                   float r, float g, float b, float a,
                                   float out_r, float out_g, float out_b,
                                   float anim_t, bool center) {
    /* In 2D shader rel_pos.y is subtracted from anchor y (downward screen Y). */
    mu_slug__emit_text(s, text, x, y, 0.0f, size_px, 0u, fx,
                       r, g, b, a, out_r, out_g, out_b, anim_t, center, -1.0f);
}

static inline void mu_slug_text_3d(SlugCtx *s, const char *text,
                                   float wx, float wy, float wz, float size_world,
                                   uint32_t fx,
                                   float r, float g, float b, float a,
                                   float out_r, float out_g, float out_b,
                                   float anim_t) {
    /* 3D billboards are centered horizontally at (wx, wy, wz). */
    mu_slug__emit_text(s, text, wx, wy, wz, size_world, 1u, fx,
                       r, g, b, a, out_r, out_g, out_b, anim_t, true, -1.0f);
}

static inline void mu_slug_flush(SlugCtx *s, Ctx *ctx, Cmd *cmd,
                                 const float view_proj[16],
                                 const float cam_right[3],
                                 const float cam_up[3],
                                 float win_w, float win_h, float time) {
    if (!s || !ctx || !cmd) return;
    if (s->count_3d == 0u && s->count_2d == 0u) return;

    SlugFrameUbo ubo;
    memset(&ubo, 0, sizeof(ubo));
    if (view_proj) {
        memcpy(ubo.vp, view_proj, sizeof(ubo.vp));
    }
    if (cam_right) {
        ubo.cam_right_time[0] = cam_right[0];
        ubo.cam_right_time[1] = cam_right[1];
        ubo.cam_right_time[2] = cam_right[2];
    } else {
        ubo.cam_right_time[0] = 1.0f;
    }
    ubo.cam_right_time[3] = time;
    if (cam_up) {
        ubo.cam_up_res_x[0] = cam_up[0];
        ubo.cam_up_res_x[1] = cam_up[1];
        ubo.cam_up_res_x[2] = cam_up[2];
    } else {
        ubo.cam_up_res_x[1] = 1.0f;
    }
    ubo.cam_up_res_x[3]   = win_w;
    ubo.resolution_pad[0] = win_w;
    ubo.resolution_pad[1] = win_h;

    Slice ubo_slice = {0};
    if (!uniform_push(ctx, &ubo, (uint32_t)sizeof(ubo), &ubo_slice)) return;
    cmd_bind_frame_uniform(cmd, ubo_slice);

    uint64_t slot_off = (uint64_t)s->frame_slot *
                        ((uint64_t)MU_SLUG_MAX_GLYPHS_PER_FRAME * sizeof(SlugInstance));
    uint64_t slot_addr = s->inst_base_addr + slot_off;

    if (s->count_3d > 0u) {
        cmd_bind_pipeline(cmd, s->pipe_3d);
        DrawState st_3d = {
            .cull            = CULL_NONE,
            .depth_compare   = COMPARE_GREATER,
            .depth_write_off = 1u,
        };
        cmd_set_state(cmd, &st_3d);
        SlugPush pc = {
            .curves_addr    = s->curves_addr,
            .glyphs_addr    = s->glyphs_addr,
            .instances_addr = slot_addr,
            .pad0           = 0u,
            .pad1           = 0u,
        };
        cmd_push_constants(cmd, 0u, &pc, (uint32_t)sizeof(pc));
        cmd_draw(cmd, 6u, s->count_3d, 0u, 0u);
    }

    if (s->count_2d > 0u) {
        cmd_bind_pipeline(cmd, s->pipe_2d);
        DrawState st_2d = {
            .cull            = CULL_NONE,
            .depth_compare   = COMPARE_ALWAYS,
            .depth_write_off = 1u,
        };
        cmd_set_state(cmd, &st_2d);
        SlugPush pc = {
            .curves_addr    = s->curves_addr,
            .glyphs_addr    = s->glyphs_addr,
            .instances_addr = slot_addr + (uint64_t)MU_SLUG_MAX_GLYPHS_3D * sizeof(SlugInstance),
            .pad0           = 0u,
            .pad1           = 0u,
        };
        cmd_push_constants(cmd, 0u, &pc, (uint32_t)sizeof(pc));
        cmd_draw(cmd, 6u, s->count_2d, 0u, 0u);
    }
}

#ifdef __cplusplus
}
#endif

#endif /* MU_SLUG_H */
