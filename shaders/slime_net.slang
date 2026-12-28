// slime_net.slang -- Sunlit Ghibli meadow, translucent jelly slimes, animated water,
// sky dome, cast-net aim ring, tether rope, fireflies & crisp 2D HUD.
// Uses mu_vk bindless BDA push constants + reverse-Z depth (near=1, far=0).

struct SlimeVertex {
    float4 pos_u;     // xyz = position (Y-up, base y=0, fwd +Z), w = u
    float4 nrm_v;     // xyz = unit outward normal, w = v
    float4 col_flags; // rgb = sRGB color, w = flags (0=fixed, 1=jelly, 2=emissive, 3=foliage)
};

struct SlimeInstance {
    float4 c0, c1, c2, c3; // column-major model matrix columns
    float4 tint;           // rgb = override/tint color, a = hit/spark flash (0..1)
    float4 extra;          // x = mode (0=mesh, 1=terrain, 2=water, 3=decal, 4=sky, 5=hud, 6=glow/rope)
                           // y = param (decal: 0=shadow, 1=net ring; mesh: wobble phase)
                           // z = emissive boost (0..2)
                           // w = alpha (0..1)
};

struct FrameUbo {
    float4 vp0, vp1, vp2, vp3;     // camera (or light during shadow pass) VP (reverse-Z)
    float4 lvp0, lvp1, lvp2, lvp3; // directional sun ortho VP (reverse-Z)
    float4 cam_pos;                // xyz = cam world pos, w = elapsed time
    float4 sun_dir;                // xyz = normalized toward sun, w = dusk factor (0=day, 1=twilight)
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
    SlimeVertex   *verts;
    uint          *indices;
    SlimeInstance *instances;
    uint           base_index;
    uint           pad;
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
    // Gentle filmic shoulder keeps sky/slime pastels rich without clipping
    float3 x = max(c, float3(0.0, 0.0, 0.0));
    return (x * (1.0 + x * 0.16)) / (1.0 + x * 0.42);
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
    float a = hash21(i);
    float b = hash21(i + float2(1.0, 0.0));
    float c = hash21(i + float2(0.0, 1.0));
    float d = hash21(i + float2(1.0, 1.0));
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}

[shader("vertex")]
VsOut vertMain(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    VsOut o;
    uint idx           = pc.indices[pc.base_index + vid];
    SlimeVertex v      = pc.verts[idx];
    SlimeInstance inst = pc.instances[iid];

    float mode  = inst.extra.x;
    float time  = u_frame.cam_pos.w;
    o.extra     = inst.extra;
    o.uv        = float2(v.pos_u.w, v.nrm_v.w);
    o.vflag     = v.col_flags.w;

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
    // Cohesive rolling wind-gust wave on trees, bushes, grass tufts & flowers (flags == 3)
    if (mode < 0.5 && v.col_flags.w > 2.5) {
        float sway_h = saturate((lp.y - 0.08) * 0.65);
        float gust = sin(time * 0.9 + inst.c3.x * 0.14 + inst.c3.z * 0.11) * 0.5 + 0.5;
        float ph = time * 2.15 + inst.c3.x * 0.37 + inst.c3.z * 0.29 + lp.x * 0.8;
        float amp = (0.065 + 0.095 * gust) * sway_h;
        lp.x += sin(ph) * amp;
        lp.z += cos(ph * 0.82) * amp * 0.72;
    }
    // Subtle organic jelly breathing / wobble on slime bodies (flags == 1)
    if (mode < 0.5 && v.col_flags.w > 0.5 && v.col_flags.w < 1.5) {
        float ph = time * 3.8 + inst.extra.y;
        float wave = sin(ph + lp.y * 5.0) * 0.022;
        lp.x *= 1.0 + wave;
        lp.z *= 1.0 + wave;
        lp.y *= 1.0 - wave * 0.8;
    }
    // Soft pond water vertex ripples
    if (mode > 1.5 && mode < 2.5) {
        float4 tmp = mul_col(inst.c0, inst.c1, inst.c2, inst.c3, float4(lp, 1.0));
        lp.y += sin(tmp.x * 1.4 + time * 1.9) * 0.028 + cos(tmp.z * 1.7 - time * 1.5) * 0.024;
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

    // Sky dome sits at far plane (reverse-Z depth = 0)
    if (mode > 3.5 && mode < 4.5) {
        o.pos = o.pos.xyww;
        o.pos.z = 0.0001 * o.pos.w;
    }

    float3 base = v.col_flags.rgb;
    // Allow instance tinting for terrain/glow/decal/shiny variants
    if (mode > 1.5 && mode < 3.5) {
        base = inst.tint.rgb;
    } else if (mode > 5.5) {
        base = inst.tint.rgb;
    } else if (mode < 0.5 && inst.tint.a > 0.01 && v.col_flags.w > 0.5 && v.col_flags.w < 1.5) {
        base = lerp(base, inst.tint.rgb, saturate(inst.tint.a * 0.65));
    }
    o.color = float4(base, inst.tint.a);
    return o;
}

float sample_shadow(float3 wp, float3 n) {
    if (u_frame.shadow_info.z < 0.5) return 1.0;
    float3 L = normalize(u_frame.sun_dir.xyz);
    float ndl = max(dot(n, L), 0.0);
    float3 sp = wp + n * (0.045 + 0.045 * (1.0 - ndl));
    float4 lp = mul_col(u_frame.lvp0, u_frame.lvp1, u_frame.lvp2, u_frame.lvp3, float4(sp, 1.0));
    float3 ndc = lp.xyz / max(lp.w, 1e-6);
    float2 uv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0 || ndc.z <= 0.0 || ndc.z >= 1.0) {
        return 1.0;
    }
    uint tex_id  = (uint)(u_frame.shadow_info.x + 0.5);
    uint samp_id = (uint)(u_frame.shadow_info.y + 0.5);
    float texel  = u_frame.shadow_info.w;
    float z_ref  = ndc.z + 0.0014 + 0.0014 * (1.0 - ndl);
    Texture2D<float> tex = g_textures[NonUniformResourceIndex(tex_id)];
    SamplerComparisonState samp = g_shadow_samplers[NonUniformResourceIndex(samp_id)];
    float sum = 0.0;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            sum += tex.SampleCmpLevelZero(samp, uv + float2(dx, dy) * texel * 1.4, z_ref);
        }
    }
    return sum * (1.0 / 9.0);
}

[shader("fragment")]
float4 fragMain(VsOut i) : SV_Target {
    float mode  = i.extra.x;
    float param = i.extra.y;
    float alpha = i.extra.w;
    float time  = u_frame.cam_pos.w;
    float dusk  = saturate(u_frame.sun_dir.w);
    float3 L    = normalize(u_frame.sun_dir.xyz);
    float3 V    = normalize(u_frame.cam_pos.xyz - i.world_p);

    // Mode 5: Crisp 2D HUD quad (rounded pill/circle via param)
    if (mode > 4.5 && mode < 5.5) {
        float2 p = i.uv * 2.0 - 1.0;
        float a = alpha;
        if (param > 0.05) {
            float d = length(p);
            float inner = (param > 1.5) ? 0.62 : 0.0;
            if (inner > 0.0) {
                a *= smoothstep(1.0, 0.88, d) * smoothstep(inner - 0.14, inner + 0.06, d);
            } else {
                a *= smoothstep(1.0, 1.0 - max(0.08, 0.22 * param), d);
            }
        }
        if (a < 0.01) discard;
        return float4(srgb_to_lin(i.color.rgb), a);
    }

    // Mode 6: Unlit glowing tether rope / firefly / pollen / butterfly / smoke puff / bird
    if (mode > 5.5) {
        float a = alpha;
        if (param > 0.5 && param < 1.5) {
            // Soft luminous orb (firefly / pollen / sparkle / arc bead)
            float d = length(i.uv * 2.0 - 1.0);
            a *= pow(saturate(1.0 - d), 1.65);
        } else if (param > 1.5) {
            // Billowy soft smoke cloud puff lit warmly from sun
            float d = length(i.uv * 2.0 - 1.0);
            a *= smoothstep(1.0, 0.22, d);
            float3 lit = lerp(float3(0.76, 0.78, 0.86), float3(1.0, 0.96, 0.90), saturate(i.world_n.y * 0.5 + 0.5));
            return float4(soft_tonemap(lit * srgb_to_lin(i.color.rgb) * (1.0 - dusk * 0.35)), a);
        }
        if (a < 0.01) discard;
        float3 c = srgb_to_lin(i.color.rgb) * (1.0 + i.extra.z);
        return float4(c, a);
    }

    // Mode 4: Luminous Ghibli sky gradient + sun disc + wispy clouds
    if (mode > 3.5 && mode < 4.5) {
        float3 d = normalize(i.world_p - u_frame.cam_pos.xyz);
        float h = saturate(d.y * 1.15);
        float3 sky = lerp(u_frame.sky_horizon.rgb, u_frame.sky_zenith.rgb, pow(h, 0.62));
        float sun_dot = max(dot(d, L), 0.0);
        float3 sun_glow_col = lerp(float3(1.0, 0.94, 0.72), float3(1.0, 0.58, 0.34), dusk);
        sky += sun_glow_col * (pow(sun_dot, 10.0) * 0.35 + pow(sun_dot, 220.0) * 1.55);

        // Soft stylized floating cumulus clouds
        if (d.y > 0.04) {
            float2 cuv = d.xz / (d.y + 0.18) * 1.65 + float2(time * 0.018, time * 0.008);
            float cn = noise2(cuv) * 0.6 + noise2(cuv * 2.2 + 7.1) * 0.4;
            float cloud = smoothstep(0.56, 0.78, cn) * smoothstep(0.04, 0.24, d.y);
            float3 cloud_col = lerp(float3(1.0, 0.98, 0.94), float3(0.95, 0.68, 0.62), dusk * 0.7);
            sky = lerp(sky, cloud_col, cloud * (0.72 - dusk * 0.30));
        }

        // Delicate twinkling stars at dusk
        if (dusk > 0.25 && d.y > 0.12) {
            float2 suv = floor(d.xz / (d.y + 0.25) * 85.0);
            float star = step(0.992, hash21(suv));
            float twinkle = 0.5 + 0.5 * sin(time * 3.0 + suv.x * 13.7 + suv.y * 7.3);
            sky += float3(0.92, 0.95, 1.0) * star * twinkle * saturate((dusk - 0.25) * 1.8) * 0.95;
        }
        return float4(soft_tonemap(sky), 1.0);
    }

    // Mode 3: Ground blob shadow OR glowing cast-net landing ring
    if (mode > 2.5 && mode < 3.5) {
        float2 p = i.uv * 2.0 - 1.0;
        float d = length(p);
        if (param > 0.5) {
            // Animated dashed glowing cast-net target ring
            float ang = atan2(p.y, p.x);
            float outer = smoothstep(1.0, 0.92, d) * smoothstep(0.80, 0.88, d);
            float inner = smoothstep(0.80, 0.0, d) * 0.18;
            float dash = 0.65 + 0.35 * sin(ang * 12.0 + time * 4.5);
            float a = (outer * dash + inner) * alpha;
            if (a < 0.01) discard;
            float3 col = srgb_to_lin(i.color.rgb) * (1.25 + 0.35 * sin(time * 5.0));
            return float4(col, a);
        }
        float soft = smoothstep(1.0, 0.18, d) * alpha;
        if (soft < 0.01) discard;
        return float4(0.03, 0.05, 0.06, soft * 0.85);
    }

    float3 n = normalize(i.world_n);
    float3 H = normalize(L + V);
    float shadow = sample_shadow(i.world_p, n);

    // Day/dusk light palette (always lush and legible!)
    float3 sun_col = lerp(float3(1.18, 1.08, 0.90), float3(0.95, 0.58, 0.42), dusk);
    float3 sky_amb = lerp(float3(0.46, 0.58, 0.72), float3(0.24, 0.26, 0.48), dusk);
    float3 gnd_amb = lerp(float3(0.24, 0.28, 0.18), float3(0.11, 0.10, 0.18), dusk);
    float hemi = n.y * 0.5 + 0.5;
    float3 ambient = lerp(gnd_amb, sky_amb, hemi);

    // Mode 2: Animated shimmering pond water!
    if (mode > 1.5 && mode < 2.5) {
        float2 pc_xz = u_frame.resolution.zw;
        float pr = max(u_frame.sky_zenith.w, 1.0);
        float dist_p = length(i.world_p.xz - pc_xz);
        float edge = saturate((pr - dist_p) / 2.2);

        float2 wuv = i.world_p.xz * 0.55;
        float c1 = noise2(wuv + float2(time * 0.28, -time * 0.18));
        float c2 = noise2(wuv * 1.9 + float2(-time * 0.22, time * 0.31));
        float caust = smoothstep(0.54, 0.82, (c1 + c2) * 0.5);

        float3 shallow = lerp(float3(0.18, 0.72, 0.68), float3(0.10, 0.32, 0.42), dusk);
        float3 deep    = lerp(float3(0.06, 0.36, 0.54), float3(0.04, 0.14, 0.28), dusk);
        float3 water_c = lerp(shallow, deep, saturate(edge * 0.95)) + float3(0.26, 0.44, 0.42) * caust * 0.35;

        // Expanding concentric pond ripple rings + shore foam
        float rip = sin(dist_p * 7.5 - time * 3.1) * 0.5 + 0.5;
        float foam = smoothstep(0.24, 0.02, edge) * (0.50 + 0.50 * rip);
        water_c = lerp(water_c, float3(0.90, 0.98, 1.0), foam * 0.78);
        // Gentle sparkling caustic highlights inside shallow ring
        float shimmer = smoothstep(0.84, 0.98, sin(i.world_p.x * 2.8 + time * 2.4) * cos(i.world_p.z * 2.6 - time * 1.9));
        water_c += sun_col * shimmer * (0.28 * (1.0 - dusk * 0.6));

        // Fresnel sky reflection + sparkling sun glint
        float3 wn = normalize(float3(
            (c1 - 0.5) * 0.18,
            1.0,
            (c2 - 0.5) * 0.18
        ));
        float fres = pow(1.0 - saturate(dot(wn, V)), 3.2);
        water_c = lerp(water_c, u_frame.sky_horizon.rgb * 0.92, fres * 0.62);
        float spec = pow(saturate(dot(wn, H)), 96.0) * shadow * 1.35;
        water_c += sun_col * spec;

        float dist_cam = length(u_frame.cam_pos.xyz - i.world_p);
        float fog = smoothstep(42.0, 108.0, dist_cam);
        water_c = lerp(water_c, u_frame.sky_horizon.rgb, fog * 0.72);
        return float4(soft_tonemap(water_c), lerp(0.76, 0.93, edge));
    }

    float3 base_lin = srgb_to_lin(i.color.rgb);

    // Mode 1: Lush stylized rolling meadow terrain micro-detail + wet shoreline rim
    if (mode > 0.5 && mode < 1.5) {
        float gn1 = noise2(i.world_p.xz * 0.20);
        float gn2 = noise2(i.world_p.xz * 1.45 + 11.4);
        float gn3 = noise2(i.world_p.xz * 4.2 + 3.7);
        base_lin *= lerp(0.86, 1.16, gn1 * 0.55 + gn2 * 0.30 + gn3 * 0.15);
        // Subtle rolling cloud shadows drifting gently across the sunny meadow!
        float cloud_sh = smoothstep(0.42, 0.76, noise2(i.world_p.xz * 0.045 + float2(time * 0.025, time * 0.012)));
        base_lin *= lerp(1.06, 0.80, cloud_sh * (1.0 - dusk * 0.8));
        // Darkened damp sand rim right where pond water laps the shore
        float dp = length(i.world_p.xz - u_frame.resolution.zw);
        float wet = smoothstep(u_frame.sky_zenith.w + 1.1, u_frame.sky_zenith.w - 0.5, dp);
        base_lin *= lerp(1.0, 0.68, wet);
    }

    float ndl = dot(n, L);
    float wrap = saturate(ndl * 0.62 + 0.38);
    float band = smoothstep(0.26, 0.36, wrap) * 0.38 + smoothstep(0.64, 0.76, wrap) * 0.44 + 0.18;
    float diff = lerp(wrap, band, 0.42) * lerp(0.32, 1.0, shadow);
    float3 col = base_lin * (ambient + sun_col * diff * 0.92);

    // Translucent jelly shader magic for slime bodies (flags == 1)!
    if (mode < 0.5 && i.vflag > 0.5 && i.vflag < 1.5) {
        float ndv = saturate(dot(n, V));
        float fres = pow(1.0 - ndv, 2.35);
        // Juicy subsurface backlight scattering when looking toward the sun!
        float back = pow(saturate(dot(V, -L)), 2.2) * 0.55 + 0.18;
        float3 sss = base_lin * (float3(1.15, 1.05, 0.95) * back * (0.45 + 0.55 * (1.0 - dusk)));
        // Bright candy clearcoat rim & dual specular sparkle!
        float spec1 = pow(saturate(dot(n, H)), 64.0) * 0.95;
        float spec2 = pow(saturate(dot(n, H)), 14.0) * 0.22;
        float3 rim_c = lerp(base_lin * 1.45, float3(1.0, 0.98, 0.95), 0.42);
        col = col * 0.88 + sss * 0.75 + rim_c * fres * 0.58 + sun_col * (spec1 + spec2);
    } else if (mode < 0.5) {
        // Soft rim + glossy specular on non-jelly props (eyes, brass, berries, gems)
        float ndv = saturate(dot(n, V));
        float rim = pow(1.0 - ndv, 3.2) * 0.22;
        float spec = pow(saturate(dot(n, H)), 32.0) * 0.26 * shadow;
        col += u_frame.sky_horizon.rgb * rim * 0.45 + sun_col * spec;
    }

    // Emissive boost (glowing cottage windows, lanterns, shrine crystal, Starlight slimes!)
    if (i.vflag > 1.5 && i.vflag < 2.5) {
        float glow = 0.72 + dusk * 1.25 + i.extra.z * 0.85;
        col += base_lin * glow;
    } else if (i.extra.z > 0.01) {
        col += base_lin * i.extra.z;
    }

    // Catch/happy flash highlight
    col = lerp(col, float3(1.0, 0.95, 0.75), saturate(i.color.a * 0.55));

    // Soft golden atmospheric aerial perspective (adds magical valley depth!)
    float dist = length(u_frame.cam_pos.xyz - i.world_p);
    float fog = smoothstep(34.0, 102.0, dist);
    float sun_haze = pow(saturate(dot(-V, L)), 3.0);
    float3 haze_col = lerp(u_frame.sky_horizon.rgb, lerp(float3(1.0, 0.92, 0.74), float3(1.0, 0.58, 0.44), dusk), sun_haze * 0.42);
    col = lerp(col, haze_col, fog * 0.74);

    return float4(soft_tonemap(col), alpha);
}
