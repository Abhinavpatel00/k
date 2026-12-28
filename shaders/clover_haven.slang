// clover_haven.slang -- Sunlit Animal-Crossing-inspired cozy vegan sanctuary shader.
// Features: 2048x2048 PCF shadow map, soft pastel hemisphere bounce, warm sun + dusk/night
// lantern & campfire glow, rolling wind-swaying foliage, animated meadow pond + shoreline foam,
// tilled/wet soil tinting, soft rim light, crisp 2D HUD quads, sky dome with sun/moon & stars!

struct CloverVertex {
    float4 pos_u;     // xyz = position (Y-up, base y=0, fwd +Z), w = u
    float4 nrm_v;     // xyz = unit outward normal, w = v
    float4 col_flags; // rgb = sRGB color, w = flags (0=fixed, 2=emissive, 3=foliage)
};

struct CloverInstance {
    float4 c0, c1, c2, c3; // column-major model matrix
    float4 tint;           // rgb = tint/override color, a = mix/highlight (0..1)
    float4 extra;          // x = mode (0=mesh, 1=terrain, 2=water, 3=decal, 4=sky, 5=hud, 6=glow/heart)
                           // y = param (decal: 0=shadow, 1=select ring; mesh: wet/highlight)
                           // z = emissive boost (0..2)
                           // w = alpha (0..1)
};

struct FrameUbo {
    float4 vp0, vp1, vp2, vp3;     // camera (or light during shadow pass) VP (reverse-Z)
    float4 lvp0, lvp1, lvp2, lvp3; // directional sun ortho VP (reverse-Z)
    float4 cam_pos;                // xyz = cam world pos, w = elapsed time
    float4 sun_dir;                // xyz = normalized toward sun, w = night factor (0=day, 1=night)
    float4 resolution;             // xy = window size px, z = pond center x, w = pond center z
    float4 shadow_info;            // x = srv_slot, y = samp_slot, z = enabled, w = inv_map_size
    float4 sky_zenith;             // rgb = linear zenith, w = pond radius
    float4 sky_horizon;            // rgb = linear horizon, w = water level y
};

[[vk::binding(0, 0)]]
Texture2D<float> g_textures[];

[[vk::binding(2, 0)]]
SamplerComparisonState g_shadow_samplers[];

struct Push {
    CloverVertex   *verts;
    uint           *indices;
    CloverInstance *instances;
    uint            base_index;
    uint            pad;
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
    return (x * (1.0 + x * 0.14)) / (1.0 + x * 0.40);
}

float hash21(float2 p) {
    p = frac(p * float2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return frac(p.x * p.y);
}

float noise2(float2 p) {
    float2 i = floor(p);
    float2 f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    return lerp(
        lerp(hash21(i), hash21(i + float2(1.0, 0.0)), f.x),
        lerp(hash21(i + float2(0.0, 1.0)), hash21(i + float2(1.0, 1.0)), f.x),
        f.y
    );
}

[shader("vertex")]
VsOut vertMain(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    VsOut o;
    uint idx            = pc.indices[pc.base_index + vid];
    CloverVertex v      = pc.verts[idx];
    CloverInstance inst = pc.instances[iid];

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

    // Cohesive rolling meadow breeze on foliage (flags == 3)
    if (mode < 0.5 && v.col_flags.w > 2.5) {
        float sway_h = saturate((lp.y - 0.06) * 0.55);
        float gust   = sin(time * 0.85 + inst.c3.x * 0.12 + inst.c3.z * 0.10) * 0.5 + 0.5;
        float ph     = time * 2.0 + inst.c3.x * 0.35 + inst.c3.z * 0.27 + lp.x * 0.7;
        float amp    = (0.045 + 0.075 * gust) * sway_h;
        lp.x += sin(ph) * amp;
        lp.z += cos(ph * 0.78) * amp * 0.70;
    }

    // Gentle pond water ripples
    if (mode > 1.5 && mode < 2.5) {
        float4 tmp = mul_col(inst.c0, inst.c1, inst.c2, inst.c3, float4(lp, 1.0));
        lp.y += sin(tmp.x * 1.2 + time * 1.7) * 0.025 + cos(tmp.z * 1.5 - time * 1.4) * 0.022;
    }

    float4 wp = mul_col(inst.c0, inst.c1, inst.c2, inst.c3, float4(lp, 1.0));
    float3 n_adj = float3(
        v.nrm_v.x / max(dot(inst.c0.xyz, inst.c0.xyz), 1e-6),
        v.nrm_v.y / max(dot(inst.c1.xyz, inst.c1.xyz), 1e-6),
        v.nrm_v.z / max(dot(inst.c2.xyz, inst.c2.xyz), 1e-6)
    );
    float3 wn = normalize(mul_col3(inst.c0, inst.c1, inst.c2, n_adj));

    o.world_p = wp.xyz;
    o.world_n = wn;
    o.pos     = mul_col(u_frame.vp0, u_frame.vp1, u_frame.vp2, u_frame.vp3, wp);

    // Sky dome pushed to far plane (reverse-Z)
    if (mode > 3.5 && mode < 4.5) {
        o.pos = o.pos.xyww;
        o.pos.z = 0.0001 * o.pos.w;
    }

    float3 vcol = srgb_to_lin(v.col_flags.rgb);
    if (mode > 0.5 && mode < 1.5) {
        o.color = float4(vcol, 1.0);
    } else if (mode > 2.5 && mode < 3.5) {
        o.color = float4(inst.tint.rgb, inst.extra.w);
    } else {
        // Optional tint/wet darken blend via inst.tint.a
        o.color = float4(lerp(vcol, srgb_to_lin(inst.tint.rgb), inst.tint.a), inst.extra.w);
    }
    return o;
}

float sample_shadow(float3 world_p, float3 world_n) {
    if (u_frame.shadow_info.z < 0.5) return 1.0;
    float3 n  = normalize(world_n);
    float3 l  = normalize(u_frame.sun_dir.xyz);
    float ndl = max(dot(n, l), 0.0);
    float3 sp = world_p + n * (0.045 + 0.075 * (1.0 - ndl));
    float4 lp = mul_col(u_frame.lvp0, u_frame.lvp1, u_frame.lvp2, u_frame.lvp3, float4(sp, 1.0));
    float3 ndc = lp.xyz / max(lp.w, 1e-6);
    float2 uv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0 || ndc.z <= 0.0 || ndc.z >= 1.0)
        return 1.0;
    uint srv  = (uint)u_frame.shadow_info.x;
    uint samp = (uint)u_frame.shadow_info.y;
    float inv = u_frame.shadow_info.w;
    float bias = 0.0014 + 0.0022 * (1.0 - ndl);
    float ref = ndc.z + bias;
    float sum = 0.0;
    [unroll]
    for (int y = -1; y <= 1; ++y) {
        [unroll]
        for (int x = -1; x <= 1; ++x) {
            sum += g_textures[srv].SampleCmpLevelZero(g_shadow_samplers[samp], uv + float2(x, y) * inv * 1.15, ref);
        }
    }
    return sum / 9.0;
}

[shader("fragment")]
float4 fragMain(VsOut i) : SV_Target {
    float mode  = i.extra.x;
    float time  = u_frame.cam_pos.w;
    float night = saturate(u_frame.sun_dir.w);
    float3 n    = normalize(i.world_n);
    float3 v    = normalize(u_frame.cam_pos.xyz - i.world_p);
    float3 l    = normalize(u_frame.sun_dir.xyz);

    // Mode 5: 2D HUD quad (rounded pill/box when extra.y > 0.5)
    if (mode > 4.5 && mode < 5.5) {
        float a = i.extra.w;
        if (i.extra.y > 0.5) {
            float2 d = abs(i.uv - float2(0.5, 0.5)) * 2.0;
            float r = i.extra.y * 0.14;
            float2 q = max(d - (1.0 - r), float2(0.0, 0.0));
            float dist = length(q) - r;
            a *= smoothstep(0.03, -0.03, dist);
        }
        if (a < 0.005) discard;
        return float4(i.color.rgb, a);
    }

    // Mode 4: Cozy storybook sky dome (day -> peach sunset -> starry lavender night!)
    if (mode > 3.5 && mode < 4.5) {
        float3 dir = normalize(i.world_p - u_frame.cam_pos.xyz);
        float h = saturate(dir.y);
        float3 sky = lerp(u_frame.sky_horizon.rgb, u_frame.sky_zenith.rgb, pow(h, 0.52));
        float sun_dot = max(dot(dir, l), 0.0);
        // Sun glow & crisp disc
        float3 sun_col = lerp(float3(1.0, 0.96, 0.80), float3(1.0, 0.58, 0.30), smoothstep(0.15, 0.65, night));
        sky += sun_col * (pow(sun_dot, 10.0) * 0.30 + smoothstep(0.9965, 0.9985, sun_dot) * 1.45) * (1.0 - night * 0.88);
        // Soft fluffy clouds
        if (dir.y > 0.02) {
            float2 cuv = dir.xz / (dir.y + 0.24) * 1.45 + float2(time * 0.012, time * 0.004);
            float cl = smoothstep(0.47, 0.72, noise2(cuv) * 0.66 + noise2(cuv * 2.3 + 4.1) * 0.34);
            float3 ccol = lerp(float3(1.0, 0.99, 0.95), float3(0.46, 0.42, 0.64), night);
            sky = lerp(sky, ccol, cl * 0.62 * smoothstep(0.02, 0.20, dir.y));
        }
        // Twinkling stars at night
        if (night > 0.25 && dir.y > 0.06) {
            float2 suv = floor(dir.xz / (dir.y + 0.15) * 60.0);
            float st = hash21(suv);
            if (st > 0.986) {
                float tw = 0.5 + 0.5 * sin(time * 3.0 + st * 400.0);
                sky += float3(0.95, 0.94, 1.0) * tw * (night - 0.25) * 1.25 * smoothstep(0.06, 0.25, dir.y);
            }
        }
        return float4(soft_tonemap(sky), 1.0);
    }

    // Mode 3: Ground decal (blob shadow / soft placement & plot selection ring)
    if (mode > 2.5 && mode < 3.5) {
        float2 d = i.uv * 2.0 - 1.0;
        float r = length(d);
        if (i.extra.y < 0.5) {
            // Soft contact shadow blob
            float s = smoothstep(1.0, 0.22, r);
            return float4(i.color.rgb, s * i.extra.w);
        } else {
            // Crisp selection / placement ring
            float ring = smoothstep(0.98, 0.88, r) * smoothstep(0.68, 0.78, r);
            float pulse = 0.85 + 0.15 * sin(time * 5.0);
            return float4(i.color.rgb * 1.2, ring * i.extra.w * pulse);
        }
    }

    // Mode 6: Soft unlit glow particle (fireflies, hearts, sparkles, water droplets!)
    if (mode > 5.5) {
        float2 d = i.uv * 2.0 - 1.0;
        float r = length(d);
        float a = smoothstep(1.0, 0.15, r) * i.extra.w;
        if (a < 0.01) discard;
        return float4(i.color.rgb * (1.2 + i.extra.z), a);
    }

    // Mode 2: Cozy sparkling meadow pond water
    if (mode > 1.5 && mode < 2.5) {
        float2 pond_c = u_frame.resolution.zw;
        float pond_r = u_frame.sky_zenith.w;
        float pd = length(i.world_p.xz - pond_c) / max(pond_r, 0.1);
        float shore = smoothstep(0.76, 0.99, pd);
        float w1 = sin(i.world_p.x * 2.2 + time * 2.1 + sin(i.world_p.z * 1.4));
        float w2 = cos(i.world_p.z * 2.6 - time * 1.7 + cos(i.world_p.x * 1.3));
        float ripple = (w1 + w2) * 0.5;
        float3 wn = normalize(float3(ripple * 0.09, 1.0, (w1 - w2) * 0.07));
        float fres = pow(1.0 - max(dot(wn, v), 0.0), 3.0);
        float3 deep_c = lerp(float3(0.08, 0.44, 0.58), float3(0.04, 0.10, 0.20), night);
        float3 shal_c = lerp(float3(0.24, 0.72, 0.70), float3(0.08, 0.22, 0.30), night);
        float3 base = lerp(deep_c, shal_c, shore);
        float3 refl = lerp(u_frame.sky_horizon.rgb, u_frame.sky_zenith.rgb, 0.45);
        float3 h = normalize(l + v);
        float spec = pow(max(dot(wn, h), 0.0), 96.0) * (1.0 - night * 0.75);
        float foam = smoothstep(0.84, 0.97, pd + ripple * 0.035) * 0.52;
        float3 col = lerp(base, refl, fres * 0.52) + float3(1.0, 0.96, 0.86) * spec * 1.05;
        col = lerp(col, float3(0.95, 0.98, 0.97), foam);
        return float4(soft_tonemap(col), 0.88);
    }

    // Mode 0 (mesh) & Mode 1 (terrain) -- Cozy Animal Crossing / Ghibli lighting
    float3 albedo = i.color.rgb;
    if (mode > 0.5 && mode < 1.5) {
        // Subtle painterly meadow grass variation + dirt village path around cottage/plaza
        float n1 = noise2(i.world_p.xz * 0.14);
        float n2 = noise2(i.world_p.xz * 0.42 + 7.3);
        albedo *= 0.92 + 0.16 * (n1 * 0.65 + n2 * 0.35);
    }

    float sh = sample_shadow(i.world_p, n);
    float ndl = max(dot(n, l), 0.0);
    // Soft half-lambert wrap so shadows stay friendly and plush!
    float wrap = saturate((dot(n, l) + 0.36) / 1.36);
    float sun_vis = wrap * lerp(0.50, 1.0, sh);

    float3 sun_col = lerp(float3(1.06, 0.98, 0.84), float3(0.28, 0.34, 0.58), night);
    float3 sky_amb = lerp(float3(0.40, 0.56, 0.76), float3(0.14, 0.18, 0.34), night);
    float3 gnd_amb = lerp(float3(0.26, 0.36, 0.22), float3(0.08, 0.10, 0.12), night);
    float3 hemi = lerp(gnd_amb, sky_amb, n.y * 0.5 + 0.5) * 0.78;

    float3 lit = albedo * (hemi + sun_col * sun_vis * 0.92);

    // Subtle warm sunlit rim for charming figurine separation
    float rim = pow(1.0 - max(dot(n, v), 0.0), 3.0) * saturate(n.y * 0.5 + 0.5);
    lit += lerp(float3(0.95, 0.98, 0.82), float3(0.45, 0.55, 0.85), night) * rim * 0.16;

    // Gentle emissive boost on cottage windows, garden lanterns & campfire flames!
    if (i.vflag > 1.5 && i.vflag < 2.5) {
        float glow = 0.75 + 1.15 * night;
        lit = albedo * glow + albedo * i.extra.z * 0.6;
    } else if (i.extra.z > 0.01) {
        lit += albedo * i.extra.z * 0.45;
    }

    // Soft atmospheric pastel distance fog
    float dist = length(i.world_p - u_frame.cam_pos.xyz);
    float fog = smoothstep(34.0, 96.0, dist);
    float3 fog_col = lerp(u_frame.sky_horizon.rgb, float3(0.10, 0.12, 0.22), night * 0.85);
    lit = lerp(lit, fog_col, fog * 0.72);

    return float4(soft_tonemap(lit), 1.0);
}
