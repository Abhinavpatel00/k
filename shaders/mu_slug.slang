// mu_slug.slang -- Reusable GPU quadratic-Bezier vector text engine (Slug algorithm)
// Uses mu_vk bindless BDA push constants, layout-independent column-major math,
// and reverse-Z depth (near=1, far=0). Outputs linear RGB for B8G8R8A8_SRGB.

static const uint SLUG_FX_OUTLINE  = 1u << 0;
static const uint SLUG_FX_SHADOW   = 1u << 1;
static const uint SLUG_FX_GRADIENT = 1u << 2;
static const uint SLUG_FX_POP      = 1u << 3;
static const uint SLUG_FX_BOUNCE   = 1u << 4;
static const uint SLUG_FX_WAVE     = 1u << 5;
static const uint SLUG_FX_SHAKE    = 1u << 6;

static const float SLUG_PAD_EM = 0.24;

struct SlugCurve {
    float2 p0;
    float2 p1;
    float2 p2;
    float2 pad;
}; // 32 bytes

struct SlugGlyph {
    uint  first_curve;
    uint  curve_count;
    float advance;
    float pad;
}; // 16 bytes

struct SlugInstance {
    float4 pos_size;     // xyz = anchor (px in 2D, world in 3D), w = em size
    float4 color;        // rgb = sRGB fill, a = alpha
    float4 outline_anim; // rgb = sRGB outline, w = anim_t (0..1)
    float4 layout;       // x = x_off_em, y = glyph_idx, z = scale_mul, w = y_off_em
    uint4  ids_fx;       // x = ascii_idx, y = mode (0=2D, 1=3D), z = fx_flags, w = string_seed
}; // 80 bytes

struct Push {
    SlugCurve    *curves;
    SlugGlyph    *glyphs;
    SlugInstance *instances;
    uint          pad0;
    uint          pad1;
}; // 32 bytes

struct SlugFrameUbo {
    float4 vp0, vp1, vp2, vp3; // column-major VP columns (reverse-Z)
    float4 cam_right_time;     // xyz = camera right, w = elapsed time
    float4 cam_up_res_x;       // xyz = camera up, w = win_w
    float4 resolution_pad;     // x = win_w, y = win_h, zw = 0
};

[[vk::push_constant]]
ConstantBuffer<Push> pc;

[[vk::binding(0, 1)]]
ConstantBuffer<SlugFrameUbo> u_frame;

float4 mul_col(float4 c0, float4 c1, float4 c2, float4 c3, float4 v) {
    return c0 * v.x + c1 * v.y + c2 * v.z + c3 * v.w;
}

float3 srgb_to_lin(float3 c) {
    return pow(max(c, float3(0.0, 0.0, 0.0)), float3(2.2, 2.2, 2.2));
}

struct VsOut {
    float4 pos          : SV_Position;
    float2 uv           : TEXCOORD0;
    float4 color        : COLOR0;
    float4 outline_anim : TEXCOORD1;
    nointerpolation uint4 glyph_fx : TEXCOORD2; // x=first, y=count, z=fx_flags, w=mode
};

[shader("vertex")]
VsOut vertMain(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    VsOut o;
    SlugInstance inst = pc.instances[iid];
    uint ascii_idx = min(inst.ids_fx.x, 127u);
    uint mode      = inst.ids_fx.y;
    uint fx        = inst.ids_fx.z;
    SlugGlyph g    = pc.glyphs[ascii_idx];

    // Unit quad corners (2 triangles, CCW)
    static const float2 kCorners[6] = {
        float2(0.0, 0.0), float2(1.0, 0.0), float2(1.0, 1.0),
        float2(0.0, 0.0), float2(1.0, 1.0), float2(0.0, 1.0)
    };
    float2 q = kCorners[vid % 6u];

    float adv       = g.advance;
    float scale_mul = max(inst.layout.z, 0.01);
    float em_size   = inst.pos_size.w * scale_mul;
    float time      = u_frame.cam_right_time.w;
    float g_idx     = inst.layout.y;
    float anim_t    = saturate(inst.outline_anim.w);

    // Padded quad in glyph EM space (y=0 baseline, y=1 top)
    float2 em_uv = float2(
        lerp(-SLUG_PAD_EM, adv + SLUG_PAD_EM, q.x),
        lerp(-SLUG_PAD_EM, 1.0 + SLUG_PAD_EM, q.y)
    );

    // Vertex-level animation effects in EM units
    float pop_scale = 1.0;
    if ((fx & SLUG_FX_POP) != 0u) {
        if (anim_t <= 0.0) {
            pop_scale = 0.0;
        } else if (anim_t < 1.0) {
            float p = 0.35;
            pop_scale = max(0.0, pow(2.0, -9.0 * anim_t) *
                        sin((anim_t - p * 0.25) * (6.2831853 / p)) + 1.0);
        }
    }

    float2 anim_off_em = float2(0.0, 0.0);
    float phase = g_idx + float(inst.ids_fx.w & 63u) * 0.37;
    if ((fx & SLUG_FX_BOUNCE) != 0u) {
        anim_off_em.y += abs(sin(time * 5.8 + phase * 0.65)) * 0.20;
    }
    if ((fx & SLUG_FX_WAVE) != 0u) {
        anim_off_em.y += sin(time * 5.0 + phase * 0.72) * 0.14;
    }
    if ((fx & SLUG_FX_SHAKE) != 0u) {
        anim_off_em.x += sin(time * 49.0 + phase * 13.7) * 0.065;
        anim_off_em.y += cos(time * 57.0 + phase * 17.3) * 0.065;
    }

    // Scale around glyph center for clean pop-in
    float2 g_center = float2(adv * 0.5, 0.5);
    float2 local_em = g_center + (em_uv - g_center) * pop_scale + anim_off_em;

    // Position relative to string anchor (using unscaled layout offset in base em units)
    float base_em = inst.pos_size.w;
    float2 rel_pos = float2(
        inst.layout.x * base_em + local_em.x * em_size,
        inst.layout.w * base_em + local_em.y * em_size
    );

    if (mode == 0u) {
        // 2D screen-space: anchor is (x, baseline_y) in pixels from top-left.
        float2 res = max(u_frame.resolution_pad.xy, float2(1.0, 1.0));
        float px   = inst.pos_size.x + rel_pos.x;
        float py   = inst.pos_size.y - rel_pos.y;
        float2 ndc = float2((px / res.x) * 2.0 - 1.0, 1.0 - (py / res.y) * 2.0);
        o.pos = float4(ndc, 0.9999, 1.0);
    } else {
        // 3D camera-facing billboard anchored at world pos
        float3 right = u_frame.cam_right_time.xyz;
        float3 up    = u_frame.cam_up_res_x.xyz;
        float rl = length(right);
        float ul = length(up);
        right = (rl > 1e-5) ? (right / rl) : float3(1.0, 0.0, 0.0);
        up    = (ul > 1e-5) ? (up / ul)    : float3(0.0, 1.0, 0.0);

        float3 wp = inst.pos_size.xyz + right * rel_pos.x + up * rel_pos.y;
        o.pos = mul_col(u_frame.vp0, u_frame.vp1, u_frame.vp2, u_frame.vp3, float4(wp, 1.0));
    }

    o.uv           = em_uv;
    o.color        = inst.color;
    o.outline_anim = inst.outline_anim;
    o.glyph_fx     = uint4(g.first_curve, g.curve_count, fx, mode);
    return o;
}

// ---------------------------------------------------------------------------
// Exact Lengyel Slug quadratic-Bezier nonzero winding root tests
// ---------------------------------------------------------------------------

uint calc_root_code(float y1, float y2, float y3) {
    uint i1 = asuint(y1) >> 31u;
    uint i2 = asuint(y2) >> 30u;
    uint i3 = asuint(y3) >> 29u;
    uint shift = (i2 & 2u) | (i1 & ~2u);
    shift = (i3 & 4u) | (shift & ~4u);
    return (0x2E74u >> shift) & 0x0101u;
}

float2 solve_horiz_poly(float2 p1, float2 p2, float2 p3) {
    float2 a = p1 - p2 * 2.0 + p3;
    float2 b = p1 - p2;

    if (abs(a.y) < 1e-5) {
        if (abs(b.y) < 1e-8) return float2(1e9, 1e9);
        float t = p1.y * (0.5 / b.y);
        float x = (a.x * t - b.x * 2.0) * t + p1.x;
        return float2(x, x);
    }

    float ra = 1.0 / a.y;
    float d  = sqrt(max(b.y * b.y - a.y * p1.y, 0.0));
    float t1 = (b.y - d) * ra;
    float t2 = (b.y + d) * ra;
    return float2(
        (a.x * t1 - b.x * 2.0) * t1 + p1.x,
        (a.x * t2 - b.x * 2.0) * t2 + p1.x
    );
}

// Fast accurate unsigned squared distance from point P (at origin) to quadratic Bezier (p0, p1, p2)
float quad_dist_sq(float2 p0, float2 p1, float2 p2) {
    float2 a = p0 - p1 * 2.0 + p2;
    float2 seg = p2 - p0;
    float seg_len_sq = dot(seg, seg);

    // Linear segment fast path (all capsule straight sides)
    if (dot(a, a) < 1e-8) {
        float t = (seg_len_sq > 1e-10) ? saturate(-dot(p0, seg) / seg_len_sq) : 0.0;
        float2 d = p0 + seg * t;
        return dot(d, d);
    }

    // Coarse 4-sample seed + 2 safeguarded Newton steps on f(t) = dot(B(t), B'(t)) = 0
    float2 b = p1 - p0;
    float best_t = 0.0;
    float best_d2 = dot(p0, p0);
    [unroll]
    for (int k = 1; k <= 4; ++k) {
        float tk = float(k) * 0.25;
        float2 q = p0 + (b * 2.0 + a * tk) * tk;
        float d2 = dot(q, q);
        if (d2 < best_d2) {
            best_d2 = d2;
            best_t = tk;
        }
    }

    float t = best_t;
    [unroll]
    for (int it = 0; it < 2; ++it) {
        float2 q  = p0 + (b * 2.0 + a * t) * t;
        float2 dq = (b + a * t) * 2.0;
        float num = dot(q, dq);
        float den = dot(dq, dq) + 2.0 * dot(q, a);
        if (abs(den) > 1e-7) {
            t = saturate(t - num / den);
        }
    }
    float2 df = p0 + (b * 2.0 + a * t) * t;
    return min(best_d2, dot(df, df));
}

void eval_slug(uint first_curve, uint curve_count, float2 uv, float2 px_per_em,
               bool need_dist, out float out_cov, out float out_dist) {
    float xcov = 0.0;
    float xwgt = 0.0;
    float ycov = 0.0;
    float ywgt = 0.0;
    float min_d2 = 1e6;

    for (uint i = 0u; i < curve_count; ++i) {
        SlugCurve c = pc.curves[first_curve + i];
        float2 p0 = c.p0 - uv;
        float2 p1 = c.p1 - uv;
        float2 p2 = c.p2 - uv;

        uint code = calc_root_code(p0.y, p1.y, p2.y);
        if (code != 0u) {
            float2 r = solve_horiz_poly(p0, p1, p2) * px_per_em.x;
            if ((code & 1u) != 0u) {
                xcov += saturate(r.x + 0.5);
                xwgt = max(xwgt, saturate(1.0 - abs(r.x) * 2.0));
            }
            if (code > 1u) {
                xcov -= saturate(r.y + 0.5);
                xwgt = max(xwgt, saturate(1.0 - abs(r.y) * 2.0));
            }
        }

        // Vertical ray via swapped coordinates (negated sign to match xcov)
        float2 v0 = float2(p0.y, p0.x);
        float2 v1 = float2(p1.y, p1.x);
        float2 v2 = float2(p2.y, p2.x);
        uint vcode = calc_root_code(v0.y, v1.y, v2.y);
        if (vcode != 0u) {
            float2 vr = solve_horiz_poly(v0, v1, v2) * px_per_em.y;
            if ((vcode & 1u) != 0u) {
                ycov -= saturate(vr.x + 0.5);
                ywgt = max(ywgt, saturate(1.0 - abs(vr.x) * 2.0));
            }
            if (vcode > 1u) {
                ycov += saturate(vr.y + 0.5);
                ywgt = max(ywgt, saturate(1.0 - abs(vr.y) * 2.0));
            }
        }

        if (need_dist) {
            min_d2 = min(min_d2, quad_dist_sq(p0, p1, p2));
        }
    }

    float wsum = xwgt + ywgt;
    float c_avg = (wsum > 1e-5) ? (abs(xcov * xwgt + ycov * ywgt) / wsum)
                                : max(abs(xcov), abs(ycov));
    out_cov  = saturate(max(c_avg, min(abs(xcov), abs(ycov))));
    out_dist = sqrt(max(min_d2, 0.0));
}

[shader("fragment")]
float4 fragMain(VsOut i) : SV_Target {
    uint first_curve = i.glyph_fx.x;
    uint curve_count = i.glyph_fx.y;
    uint fx          = i.glyph_fx.z;
    if (curve_count == 0u) discard;

    bool has_outline  = (fx & SLUG_FX_OUTLINE)  != 0u;
    bool has_shadow   = (fx & SLUG_FX_SHADOW)   != 0u;
    bool has_gradient = (fx & SLUG_FX_GRADIENT) != 0u;

    float2 d_uv = max(fwidth(i.uv), float2(1e-5, 1e-5));
    float2 px_per_em = 1.0 / d_uv;
    float em_per_px  = max(d_uv.x, d_uv.y);

    float fill_cov = 0.0;
    float min_d    = 1e3;
    eval_slug(first_curve, curve_count, i.uv, px_per_em, has_outline || has_shadow, fill_cov, min_d);

    float3 fill_srgb = i.color.rgb;
    if (has_gradient) {
        float3 bot_col = fill_srgb * float3(0.95, 0.70, 0.56);
        float3 top_col = min(fill_srgb * 1.18 + float3(0.08, 0.07, 0.04), float3(1.0, 1.0, 1.0));
        fill_srgb = lerp(bot_col, top_col, smoothstep(0.08, 0.90, i.uv.y));
    }

    float outline_w = has_outline ? 0.086 : 0.0;
    float aa_em     = max(em_per_px * 0.72, 0.002);

    // Layer 1: Optional soft comic drop shadow (offset down-right in EM space)
    float3 acc_rgb = float3(0.0, 0.0, 0.0);
    float  acc_a   = 0.0;
    if (has_shadow) {
        float2 sh_uv = i.uv - float2(0.082, -0.090);
        float sh_cov = 0.0;
        float sh_d   = 1e3;
        eval_slug(first_curve, curve_count, sh_uv, px_per_em, true, sh_cov, sh_d);
        float sh_r = outline_w + 0.032;
        float sh_shape = max(sh_cov, smoothstep(sh_r + 0.055, max(0.0, sh_r - 0.045), sh_d));
        float sh_a = sh_shape * 0.58;
        acc_rgb = float3(0.04, 0.02, 0.07) * sh_a;
        acc_a   = sh_a;
    }

    // Layer 2: Optional bold comic ink outline (exterior SDF distance to Bezier curves)
    if (has_outline) {
        float out_cov = max(fill_cov, smoothstep(outline_w + aa_em, outline_w - aa_em, min_d));
        float3 out_lin = srgb_to_lin(i.outline_anim.rgb);
        acc_rgb = out_lin * out_cov + acc_rgb * (1.0 - out_cov);
        acc_a   = out_cov + acc_a * (1.0 - out_cov);
    }

    // Layer 3: Razor-sharp exact Slug glyph fill
    float3 fill_lin = srgb_to_lin(fill_srgb);
    acc_rgb = fill_lin * fill_cov + acc_rgb * (1.0 - fill_cov);
    acc_a   = fill_cov + acc_a * (1.0 - fill_cov);

    float final_a = acc_a * i.color.a;
    if (final_a < 0.004) discard;

    float3 out_rgb = acc_rgb / max(acc_a, 1e-4);
    return float4(out_rgb, final_a);
}
