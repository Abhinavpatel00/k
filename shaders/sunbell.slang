// sunbell.slang -- Stylized golden-hour sky-temple shader for SUNBELL.
// Features:
//   - 2048x2048 PCF soft directional shadow map
//   - Warm sun key + turquoise-to-terracotta hemisphere fill + rim backlight
//   - Material-aware response (0=matte/porcelain, 1=metallic brass/gold, 2=emissive, 3=wind foliage)
//   - Dynamic sky dome with radiant sun disk, golden atmospheric halo & horizon mist
//   - Translucent glowing shockwave rings, ground contact shadows, charge reticle,
//     tether energy beams, floating sunlit pollen motes & crisp 2D HUD rects!

struct SbVertex {
    float4 pos_u;     // xyz = position (Y-up, base y=0, fwd +Z), w = u
    float4 nrm_v;     // xyz = unit outward normal, w = v
    float4 col_flags; // rgb = sRGB color, w = flags (0=matte/ceramic, 1=metal, 2=emissive, 3=foliage)
};

struct SbInstance {
    float4 c0, c1, c2, c3; // column-major model matrix
    float4 tint;           // rgb = tint/override color, a = mix amount (0..1)
    float4 extra;          // x = mode (0=mesh, 1=ring, 2=shadow, 3=beam, 4=sky, 5=hud, 6=glow orb, 7=arrow)
                           // y = param (ring thickness / glow pulse / wave flash)
                           // z = emissive boost (0..3)
                           // w = alpha (0..1)
};

struct FrameUbo {
    float4 vp0, vp1, vp2, vp3;     // camera (or light during shadow pass) VP (reverse-Z)
    float4 lvp0, lvp1, lvp2, lvp3; // directional sun ortho VP (reverse-Z)
    float4 cam_pos;                // xyz = cam world pos, w = elapsed time
    float4 sun_dir;                // xyz = normalized toward sun, w = dusk factor (0=bright day, 1=amber dusk)
    float4 resolution;             // xy = window size px, z = harmony flash (0..1), w = combo glow (0..1)
    float4 shadow_info;            // x = srv_slot, y = samp_slot, z = enabled, w = inv_map_size
    float4 sky_zenith;             // rgb = linear zenith, w = fog density
    float4 sky_horizon;            // rgb = linear horizon, w = fog height fade
};

[[vk::binding(0, 0)]]
Texture2D<float> g_textures[];

[[vk::binding(2, 0)]]
SamplerComparisonState g_shadow_samplers[];

struct Push {
    SbVertex   *verts;
    uint       *indices;
    SbInstance *instances;
    uint        base_index;
    uint        pad;
};

[[vk::push_constant]]
ConstantBuffer<Push> pc;

[[vk::binding(0, 1)]]
ConstantBuffer<FrameUbo> u_frame;

struct VsOut {
    float4 pos     : SV_Position;
    float3 world_p : TEXCOORD0;
    float3 world_n : TEXCOORD1;
    float4 color   : COLOR0;
    float4 extra   : TEXCOORD2;
    float2 uv      : TEXCOORD3;
    float  vflag   : TEXCOORD4;
};

float4 mul_col(float4 c0, float4 c1, float4 c2, float4 c3, float4 v) {
    return c0 * v.x + c1 * v.y + c2 * v.z + c3 * v.w;
}

float3 mul_col3(float4 c0, float4 c1, float4 c2, float3 v) {
    return c0.xyz * v.x + c1.xyz * v.y + c2.xyz * v.z;
}

float3 srgb_to_lin(float3 c) {
    return pow(max(c, float3(0.0, 0.0, 0.0)), float3(2.2, 2.2, 2.2));
}

float3 soft_tonemap(float3 c) {
    float3 x = max(c, float3(0.0, 0.0, 0.0));
    return (x * (1.0 + x * 0.14)) / (1.0 + x * 0.42);
}

[shader("vertex")]
VsOut vertMain(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    VsOut o;
    uint idx        = pc.indices[pc.base_index + vid];
    SbVertex v      = pc.verts[idx];
    SbInstance inst = pc.instances[iid];

    float mode = inst.extra.x;
    float time = u_frame.cam_pos.w;
    o.extra    = inst.extra;
    o.uv       = float2(v.pos_u.w, v.nrm_v.w);
    o.vflag    = v.col_flags.w;

    // Mode 5: 2D HUD quad in pixel space
    if (mode > 4.5 && mode < 5.5) {
        float4 px  = mul_col(inst.c0, inst.c1, inst.c2, inst.c3, float4(v.pos_u.xyz, 1.0));
        float2 res = max(u_frame.resolution.xy, float2(1.0, 1.0));
        float2 ndc = float2((px.x / res.x) * 2.0 - 1.0, 1.0 - (px.y / res.y) * 2.0);
        o.pos      = float4(ndc, 0.9999, 1.0);
        o.world_p  = float3(px.xy, 0.0);
        o.world_n  = float3(0.0, 0.0, 1.0);
        o.color    = float4(inst.tint.rgb, inst.extra.w);
        return o;
    }

    float3 lp = v.pos_u.xyz;
    // Gentle breeze sway on foliage canopies (flag == 3.0)
    if (mode < 0.5 && v.col_flags.w > 2.5) {
        float h = max(lp.y - 1.4, 0.0);
        float phase = time * 1.9 + inst.c3.x * 0.43 + inst.c3.z * 0.37 + lp.x * 0.8;
        lp.x += sin(phase) * 0.065 * h;
        lp.z += cos(phase * 0.82) * 0.048 * h;
        lp.y += sin(phase * 1.4) * 0.015 * h;
    }

    float4 wp = mul_col(inst.c0, inst.c1, inst.c2, inst.c3, float4(lp, 1.0));
    float3 wn = normalize(mul_col3(inst.c0, inst.c1, inst.c2, v.nrm_v.xyz));

    o.pos     = mul_col(u_frame.vp0, u_frame.vp1, u_frame.vp2, u_frame.vp3, wp);
    o.world_p = wp.xyz;
    o.world_n = wn;

    float3 base_col = srgb_to_lin(v.col_flags.rgb);
    float3 tint_col = srgb_to_lin(inst.tint.rgb);
    if (mode < 0.5) {
        o.color = float4(lerp(base_col, tint_col, inst.tint.a), inst.extra.w);
    } else {
        o.color = float4(tint_col, inst.extra.w);
    }
    return o;
}

float sample_shadow(float3 wp, float ndl) {
    if (u_frame.shadow_info.z < 0.5) return 1.0;
    float4 lp = mul_col(u_frame.lvp0, u_frame.lvp1, u_frame.lvp2, u_frame.lvp3, float4(wp, 1.0));
    if (lp.w <= 0.0001) return 1.0;
    float3 ndc = lp.xyz / lp.w;
    float2 uv = float2(ndc.x * 0.5 + 0.5, ndc.y * -0.5 + 0.5);
    if (uv.x < 0.005 || uv.x > 0.995 || uv.y < 0.005 || uv.y > 0.995) return 1.0;

    float bias = lerp(0.0022, 0.0008, saturate(ndl));
    float ref_z = ndc.z + bias;
    uint ti = uint(u_frame.shadow_info.x);
    uint si = uint(u_frame.shadow_info.y);
    float texel = u_frame.shadow_info.w;

    float sum = 0.0;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            sum += g_textures[ti].SampleCmpLevelZero(
                g_shadow_samplers[si], uv + float2(float(dx), float(dy)) * texel * 1.25, ref_z
            );
        }
    }
    return sum * (1.0 / 9.0);
}

[shader("fragment")]
float4 fragMain(VsOut i) : SV_Target {
    float mode = i.extra.x;
    float time = u_frame.cam_pos.w;
    float flash = u_frame.resolution.z;

    // Mode 5: crisp rounded 2D HUD quad (param = corner softness 0..0.5)
    if (mode > 4.5 && mode < 5.5) {
        float2 p = i.uv - 0.5;
        float rad = clamp(i.extra.y, 0.0, 0.49);
        float2 b = float2(0.5 - rad, 0.5 - rad);
        float2 d = abs(p) - b;
        float sdf = length(max(d, 0.0)) + min(max(d.x, d.y), 0.0) - rad;
        float a = smoothstep(0.025, -0.025, sdf) * i.color.a;
        if (a < 0.01) discard;
        return float4(i.color.rgb, a);
    }

    // Mode 4: Atmospheric Sky Dome with golden sun disk & scatter
    if (mode > 3.5 && mode < 4.5) {
        float3 dir = normalize(i.world_p - u_frame.cam_pos.xyz);
        float h = saturate(dir.y * 0.92 + 0.08);
        float3 sky = lerp(u_frame.sky_horizon.rgb, u_frame.sky_zenith.rgb, pow(h, 0.58));

        // Lower mist glow below floating island
        if (dir.y < 0.0) {
            float below = saturate(-dir.y * 3.0);
            float3 mist_col = lerp(u_frame.sky_horizon.rgb * 1.06, u_frame.sky_zenith.rgb * 0.85, 0.25);
            sky = lerp(sky, mist_col, below * 0.55);
        }

        // Subtle warm sun disk + atmospheric scatter halo
        float3 sun = normalize(u_frame.sun_dir.xyz);
        float sd = max(dot(dir, sun), 0.0);
        float dusk = u_frame.sun_dir.w;
        float3 sun_tint = lerp(float3(1.0, 0.86, 0.58), float3(1.0, 0.48, 0.22), dusk);
        sky += sun_tint * (pow(sd, 6.0) * 0.14 + pow(sd, 48.0) * 0.34 + smoothstep(0.9968, 0.9990, sd) * 0.85);
        // Soft horizon warmth ribbon
        sky += lerp(float3(0.90, 0.62, 0.40), float3(0.92, 0.36, 0.18), dusk) * exp(-abs(dir.y) * 9.0) * 0.12;
        // Harmony clear burst gently warms sky in gold
        sky += float3(1.0, 0.82, 0.42) * flash * 0.16;
        return float4(soft_tonemap(sky), 1.0);
    }

    // Mode 1: Translucent shockwave / charge ring decal
    if (mode > 0.5 && mode < 1.5) {
        float2 p = i.uv * 2.0 - 1.0;
        float r = length(p);
        float width = max(i.extra.y, 0.06);
        float ring = smoothstep(1.0, 1.0 - width * 0.55, r) * smoothstep(1.0 - width * 1.6, 1.0 - width * 0.95, r);
        float inner_fill = smoothstep(1.0, 0.0, r) * i.extra.z * 0.12;
        float a = (ring + inner_fill) * i.color.a;
        if (a < 0.01) discard;
        float3 c = i.color.rgb * (0.95 + ring * 0.55);
        return float4(soft_tonemap(c), a);
    }

    // Mode 2: Soft contact drop-shadow decal
    if (mode > 1.5 && mode < 2.5) {
        float2 p = i.uv * 2.0 - 1.0;
        float r = length(p);
        float a = smoothstep(1.0, 0.22, r) * i.color.a;
        if (a < 0.01) discard;
        return float4(i.color.rgb, a);
    }

    // Mode 3: Glowing golden resonance tether beam
    if (mode > 2.5 && mode < 3.5) {
        float across = abs(i.uv.y - 0.5) * 2.0;
        float core = exp(-across * across * 5.0);
        float pulse = 0.82 + 0.18 * sin(i.uv.x * 16.0 - time * 9.0);
        float end_fade = smoothstep(0.0, 0.08, i.uv.x) * smoothstep(1.0, 0.92, i.uv.x);
        float a = core * end_fade * i.color.a;
        if (a < 0.01) discard;
        float3 c = i.color.rgb * (1.0 + core * 0.65) * pulse;
        return float4(soft_tonemap(c), a);
    }

    // Mode 6: Soft glow / pollen / spark orb
    if (mode > 5.5 && mode < 6.5) {
        float3 c = i.color.rgb * (0.85 + i.extra.z * 0.75);
        return float4(soft_tonemap(c), i.color.a);
    }

    // Mode 7: Crisp ground aim arrow / chevron
    if (mode > 6.5 && mode < 7.5) {
        float2 p = i.uv;
        float x = abs(p.x - 0.5) * 2.0;
        float y = p.y;
        float half_w = lerp(0.88, 0.02, y);
        float edge = smoothstep(half_w + 0.05, half_w - 0.05, x) * smoothstep(0.12, 0.22, y) * smoothstep(1.0, 0.90, y);
        if (edge < 0.02) discard;
        float3 c = i.color.rgb * (0.95 + y * 0.45);
        return float4(soft_tonemap(c), edge * i.color.a);
    }

    // Mode 0: Stylized 3D Mesh shading
    float3 N = normalize(i.world_n);
    float3 L = normalize(u_frame.sun_dir.xyz);
    float3 V = normalize(u_frame.cam_pos.xyz - i.world_p);
    float3 H = normalize(L + V);

    float ndl = dot(N, L);
    float diff_raw = saturate(ndl);
    // Soft stylized wrap lighting with crisp shadow contrast
    float wrap = saturate((ndl + 0.30) / 1.30);
    float shadow = sample_shadow(i.world_p, diff_raw);
    float lit = wrap * lerp(0.42, 1.0, shadow);

    float dusk = u_frame.sun_dir.w;
    float3 sun_col = lerp(float3(1.02, 0.92, 0.76), float3(1.05, 0.58, 0.34), dusk);
    float3 sky_amb = lerp(float3(0.32, 0.48, 0.70), float3(0.34, 0.24, 0.44), dusk);
    float3 gnd_amb = lerp(float3(0.28, 0.24, 0.18), float3(0.20, 0.12, 0.16), dusk);
    float hemi = N.y * 0.5 + 0.5;
    float3 ambient = lerp(gnd_amb, sky_amb, hemi) * 0.68;

    float3 albedo = i.color.rgb;
    float flag = i.vflag;

    float3 col;
    if (flag > 1.5 && flag < 2.5) {
        // Emissive cores, runes, lantern flames
        col = albedo * (0.95 + i.extra.z * 0.85);
    } else {
        float fres = pow(1.0 - max(dot(N, V), 0.0), 3.0);
        float spec = 0.0;
        if (flag > 0.5 && flag < 1.5) {
            // Metallic brass / gold / jade-bronze
            float nh = max(dot(N, H), 0.0);
            spec = pow(nh, 36.0) * 0.85 + pow(nh, 8.0) * 0.18;
            float3 refl = lerp(u_frame.sky_horizon.rgb, u_frame.sky_zenith.rgb, saturate(reflect(-V, N).y * 0.5 + 0.5));
            col = albedo * (ambient * 0.62 + sun_col * lit * 0.78)
                + (albedo * 0.60 + float3(0.35, 0.28, 0.16)) * spec * lerp(0.35, 1.0, shadow)
                + refl * albedo * fres * 0.38;
        } else {
            // Matte / ceramic / foliage
            float nh = max(dot(N, H), 0.0);
            float gloss = (flag > 2.5) ? 0.06 : 0.26;
            float pwr   = (flag > 2.5) ? 10.0 : 28.0;
            spec = pow(nh, pwr) * gloss * lerp(0.3, 1.0, shadow);
            col = albedo * (ambient + sun_col * lit * 0.86) + sun_col * spec;
            // Warm backlit translucency for sakura & ginkgo canopies
            if (flag > 2.5) {
                float back = pow(saturate(dot(-L, V)), 2.5) * 0.18;
                col += albedo * sun_col * back;
            }
        }
        // Subtle crisp rim light for instant character/bell readability
        float3 rim_col = lerp(float3(0.95, 0.86, 0.66), float3(0.95, 0.58, 0.34), dusk);
        col += rim_col * fres * 0.16;
        // Emissive boost when ringing / charged / golden halo
        col += albedo * i.extra.z * 0.45;
    }

    // Gentle aerial perspective blending toward horizon
    float dist = length(i.world_p - u_frame.cam_pos.xyz);
    float fog = 1.0 - exp(-dist * u_frame.sky_zenith.w);
    float fog_h = exp(-max(i.world_p.y + 4.0, 0.0) * 0.05);
    col = lerp(col, u_frame.sky_horizon.rgb, saturate(fog * (0.30 + 0.55 * fog_h)));

    // Brief celebratory golden wash on grand harmony
    col += float3(1.0, 0.85, 0.48) * flash * 0.08;

    return float4(soft_tonemap(col), i.color.a);
}
