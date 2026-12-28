// rat_cats.slang -- Stylized cozy 3D toon/rim shader + 2D HUD quad mode
// Uses mu_vk bindless BDA push constants + reverse-Z depth (near=1, far=0).

struct RatVertex {
    float4 pos_u;     // xyz = position (Y-up, base y=0, fwd +Z), w = u
    float4 nrm_v;     // xyz = normal, w = v
    float4 col_flags; // rgb = sRGB color, w = flags (0=fixed, 1=tintable, 2=emissive)
};

struct RatInstance {
    float4 c0, c1, c2, c3; // column-major model matrix columns (layout-independent!)
    float4 tint;           // rgb = tint/override color, a = hit flash (0..1)
    float4 extra;          // x = mode (0=mesh, 1=floor, 2=wall, 3=shadow, 4=hud2d),
                           // y = roundness/wobble, z = emissive boost, w = alpha
};

struct FrameUbo {
    float4 vp0, vp1, vp2, vp3;     // column-major camera (or light during shadow pass) VP (reverse-Z)
    float4 lvp0, lvp1, lvp2, lvp3; // column-major directional light ortho VP (reverse-Z)
    float4 cam_pos;                // xyz = camera world pos, w = elapsed time
    float4 sun_dir;                // xyz = normalized vector toward sun, w = hide dim (0..1)
    float4 resolution;             // xy = window size px, z = cam mode (0=dio, 1=chase), w = vignette
    float4 shadow_info;            // x = srv_slot, y = sampler_slot, z = enabled (0/1), w = inv_map_size
};

[[vk::binding(0, 0)]]
Texture2D<float> g_textures[];

[[vk::binding(2, 0)]]
SamplerComparisonState g_shadow_samplers[];

float4 mul_col(float4 c0, float4 c1, float4 c2, float4 c3, float4 v) {
    return c0 * v.x + c1 * v.y + c2 * v.z + c3 * v.w;
}

float3 mul_col3(float4 c0, float4 c1, float4 c2, float3 v) {
    return c0.xyz * v.x + c1.xyz * v.y + c2.xyz * v.z;
}

struct Push {
    RatVertex   *verts;
    uint        *indices;
    RatInstance *instances;
    uint         base_index;
    uint         pad;
};

[[vk::push_constant]]
ConstantBuffer<Push> pc;

[[vk::binding(0, 1)]]
ConstantBuffer<FrameUbo> u_frame;

struct VsOut {
    float4 pos      : SV_Position;
    float3 world_p  : TEXCOORD0;
    float3 world_n  : TEXCOORD1;
    float4 color    : COLOR0;
    float4 extra    : TEXCOORD2;
    float2 uv       : TEXCOORD3;
};

float3 srgb_to_lin(float3 c) {
    return pow(max(c, float3(0.0, 0.0, 0.0)), float3(2.2, 2.2, 2.2));
}

float3 soft_tonemap(float3 c) {
    // Keeps bright highlights juicy and prevents chalky clipping on B8G8R8A8_SRGB
    return c / (1.0 + max(c, float3(0.0, 0.0, 0.0)) * 0.22);
}

[shader("vertex")]
VsOut vertMain(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    VsOut o;
    uint idx         = pc.indices[pc.base_index + vid];
    RatVertex v      = pc.verts[idx];
    RatInstance inst = pc.instances[iid];

    float mode = inst.extra.x;
    o.extra    = inst.extra;
    o.uv       = float2(v.pos_u.w, v.nrm_v.w);

    if (mode > 3.5) {
        // Mode 4: 2D HUD quad in pixel space via model matrix (col0=(w,0), col1=(0,h), col3=(cx,cy)).
        // Negative-Y viewport: clip +Y is UP, so ndc_y = 1 - 2*(py/res_y).
        float4 local_p = float4(v.pos_u.xyz, 1.0);
        float4 px      = mul_col(inst.c0, inst.c1, inst.c2, inst.c3, local_p);
        float2 res     = max(u_frame.resolution.xy, float2(1.0, 1.0));
        float2 ndc     = float2((px.x / res.x) * 2.0 - 1.0, 1.0 - (px.y / res.y) * 2.0);
        o.pos          = float4(ndc, 0.9999, 1.0);
        o.world_p      = float3(px.xy, 0.0);
        o.world_n      = float3(0.0, 0.0, 1.0);
        o.color        = float4(inst.tint.rgb, inst.extra.w);
        return o;
    }

    float4 wp = mul_col(inst.c0, inst.c1, inst.c2, inst.c3, float4(v.pos_u.xyz, 1.0));
    float3 n_adj = float3(
        v.nrm_v.x / max(dot(inst.c0.xyz, inst.c0.xyz), 1e-6),
        v.nrm_v.y / max(dot(inst.c1.xyz, inst.c1.xyz), 1e-6),
        v.nrm_v.z / max(dot(inst.c2.xyz, inst.c2.xyz), 1e-6)
    );
    float3 wn = normalize(mul_col3(inst.c0, inst.c1, inst.c2, n_adj));

    o.world_p = wp.xyz;
    o.world_n = wn;
    o.pos     = mul_col(u_frame.vp0, u_frame.vp1, u_frame.vp2, u_frame.vp3, wp);

    float flags = v.col_flags.w;
    float3 base = v.col_flags.rgb;
    if (flags > 0.5 && flags < 1.5) {
        // Tintable fur / accent part
        base *= inst.tint.rgb;
    } else if (mode > 0.5 && mode < 3.5) {
        // Procedural surface modes use instance tint directly
        base = inst.tint.rgb;
    }
    // Encode hit-flash blend in alpha channel (mesh mode) or keep flags
    o.color = float4(base, (flags > 1.5) ? 2.0 : inst.tint.a);
    return o;
}

float sample_shadow(float3 wp, float3 n) {
    if (u_frame.shadow_info.z < 0.5) return 1.0;
    float3 L = normalize(u_frame.sun_dir.xyz);
    float ndl = max(dot(n, L), 0.0);
    // Normal offset avoids shadow acne on low-poly curved Sculta meshes
    float3 sp = wp + n * (0.032 + 0.035 * (1.0 - ndl));
    float4 lp = mul_col(u_frame.lvp0, u_frame.lvp1, u_frame.lvp2, u_frame.lvp3, float4(sp, 1.0));
    float3 ndc = lp.xyz / max(lp.w, 1e-6);
    float2 uv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0 || ndc.z <= 0.0 || ndc.z >= 1.0) {
        return 1.0;
    }

    uint tex_id  = (uint)(u_frame.shadow_info.x + 0.5);
    uint samp_id = (uint)(u_frame.shadow_info.y + 0.5);
    float texel  = u_frame.shadow_info.w;
    // Small reverse-Z receiver bias (+ pushes closer to light in GREATER compare)
    float z_ref  = ndc.z + 0.0014 + 0.0012 * (1.0 - ndl);

    Texture2D<float> tex = g_textures[NonUniformResourceIndex(tex_id)];
    SamplerComparisonState samp = g_shadow_samplers[NonUniformResourceIndex(samp_id)];

    float sum = 0.0;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            sum += tex.SampleCmpLevelZero(samp, uv + float2(dx, dy) * texel * 1.35, z_ref);
        }
    }
    return sum * (1.0 / 9.0);
}

float3 shade_cute(float3 base_srgb, float3 n, float3 wp, float flash, float emissive_flag,
                  float emissive_boost, float mode) {
    float3 L = normalize(u_frame.sun_dir.xyz);
    float3 V = normalize(u_frame.cam_pos.xyz - wp);
    float3 H = normalize(L + V);

    float ndl = dot(n, L);
    float shadow = (mode < 2.5) ? sample_shadow(wp, n) : 1.0;
    // Crisp Nintendo-style toon shading with clear light/shadow separation
    float wrap = saturate(ndl * 0.68 + 0.32);
    float band = smoothstep(0.26, 0.34, wrap) * 0.42 + smoothstep(0.66, 0.74, wrap) * 0.46 + 0.12;
    float diff = lerp(wrap, band, 0.68) * lerp(0.22, 1.0, shadow);

    // Warm key light vs cool twilight-lilac shadow bounce for strong depth contrast
    float hemi = n.y * 0.5 + 0.5;
    float3 sky_amb    = float3(0.30, 0.35, 0.56);
    float3 ground_amb = float3(0.11, 0.08, 0.16);
    float3 ambient    = lerp(ground_amb, sky_amb, hemi);

    float3 sun_col  = float3(1.24, 1.02, 0.78);
    float3 base_lin = srgb_to_lin(base_srgb);

    // Subtle crisp rim highlight so characters pop off the floor
    float ndv = saturate(dot(n, V));
    float rim = pow(1.0 - ndv, 3.0) * ((mode < 0.5) ? 0.42 : 0.08) * (0.35 + 0.65 * saturate(n.y + 0.25));
    float3 rim_col = float3(1.0, 0.86, 0.62);

    // Glossy toy specular on characters/props only (masked by shadow!)
    float spec = pow(saturate(dot(n, H)), (mode < 0.5) ? 28.0 : 18.0) * ((mode < 0.5) ? 0.28 : 0.04) * shadow;

    float3 col = base_lin * (ambient + sun_col * diff * 0.92) + rim_col * rim * 0.24 + sun_col * spec;

    // Emissive cheese / blaster tip / star glow
    if (emissive_flag > 1.5 || emissive_boost > 0.01) {
        float glow = (emissive_flag > 1.5 ? 0.65 : 0.0) + emissive_boost * 0.85;
        col += base_lin * glow;
    }

    // Comic butter hit flash
    col = lerp(col, float3(1.0, 0.88, 0.35), saturate(flash));

    // Subtle cozy depth haze toward warm twilight plum (scaled for larger 44x32 house)
    float dist = length(u_frame.cam_pos.xyz - wp);
    float fog  = smoothstep(32.0, 82.0, dist);
    float3 fog_col = float3(0.14, 0.11, 0.18);
    col = lerp(col, fog_col, fog * 0.34);

    // Slight cozy vignette dim while hiding inside a prop
    col *= lerp(1.0, 0.72, saturate(u_frame.sun_dir.w));
    // Swapchain is VK_FORMAT_B8G8R8A8_SRGB -> return LINEAR RGB (no double gamma!)
    return soft_tonemap(col);
}

[shader("fragment")]
float4 fragMain(VsOut i) : SV_Target {
    float mode = i.extra.x;
    float alpha = i.extra.w;

    // Mode 4: Crisp 2D HUD quad (rounded pill feel using extra.y = roundness 0..1)
    if (mode > 3.5) {
        float2 p = i.uv * 2.0 - 1.0; // -1..1
        float roundness = i.extra.y;
        float a = alpha;
        if (roundness > 0.05) {
            float d = length(p);
            a *= smoothstep(1.0, 1.0 - max(0.08, 0.20 * roundness), d);
        }
        if (a < 0.01) discard;
        return float4(srgb_to_lin(i.color.rgb), a);
    }

    // Mode 3: Ground decal — blob shadow (extra.y < 0.5) OR tinted glow/ring (extra.y >= 0.5)
    if (mode > 2.5) {
        float2 p = i.uv * 2.0 - 1.0;
        float d = length(p);
        if (i.extra.y > 1.5) {
            // Crisp glowing aura ring (wizard buff / bounce halo)
            float ring = smoothstep(0.68, 0.80, d) * (1.0 - smoothstep(0.88, 1.0, d));
            float a = ring * alpha;
            if (a < 0.01) discard;
            return float4(srgb_to_lin(i.color.rgb) * (1.0 + i.extra.z), a);
        } else if (i.extra.y > 0.5) {
            // Soft tinted flashlight / lamp pool decal
            float soft = smoothstep(1.0, 0.08, d) * alpha;
            if (soft < 0.01) discard;
            return float4(srgb_to_lin(i.color.rgb) * (1.0 + i.extra.z), soft);
        }
        float soft = smoothstep(1.0, 0.22, d) * alpha;
        if (soft < 0.01) discard;
        return float4(0.02, 0.012, 0.035, soft * 1.25);
    }

    float3 n = normalize(i.world_n);
    float3 base = i.color.rgb;

    // Mode 1: Multi-zone cozy house floor (Kitchen tiles | Living parquet+rug | Pantry cedar planks)
    if (mode > 0.5 && mode < 1.5) {
        float wx = i.world_p.x;
        float wz = i.world_p.z;

        // Zone A (West Kitchen x < -7.5): warm cream & sage checker tiles
        float2 kf = i.world_p.xz * 0.55;
        float2 kcell = floor(kf);
        float kchk = fmod(abs(kcell.x + kcell.y), 2.0);
        float3 k_col = lerp(float3(0.74, 0.68, 0.56), float3(0.42, 0.50, 0.44), kchk);
        float2 kg = abs(frac(kf) - 0.5);
        k_col = lerp(k_col, float3(0.22, 0.20, 0.18), smoothstep(0.46, 0.495, max(kg.x, kg.y)) * 0.60);

        // Zone B (Center Living Room -7.5..7.5): honey-walnut wood planks + teal-berry oval rug
        float row_id = floor(wz * 1.15);
        float plank_u = wx * 0.34 + fmod(abs(row_id), 2.0) * 0.5;
        float grain = 0.035 * sin(wx * 3.8 + row_id * 2.1);
        float3 l_col = float3(0.56, 0.39, 0.27) + float3(grain, grain * 0.6, grain * 0.3);
        float p_seam_z = smoothstep(0.45, 0.495, abs(frac(wz * 1.15) - 0.5));
        float p_seam_x = smoothstep(0.48, 0.498, abs(frac(plank_u) - 0.5));
        l_col = lerp(l_col, float3(0.26, 0.17, 0.12), max(p_seam_z, p_seam_x) * 0.65);

        // Large teal-berry woven oval rug in Living Room center
        float2 rug_p = float2(wx / 6.2, wz / 4.8);
        float rd = length(rug_p);
        if (rd < 1.0) {
            float3 rug_col = (rd > 0.86) ? float3(0.60, 0.22, 0.28) : float3(0.26, 0.46, 0.50);
            float stripe = step(0.5, frac(wx * 2.0)) * 0.04;
            float ring = smoothstep(0.62, 0.65, rd) * (1.0 - smoothstep(0.69, 0.72, rd));
            rug_col = lerp(rug_col + stripe, float3(0.88, 0.68, 0.40), ring * 0.82);
            l_col = lerp(rug_col, l_col, smoothstep(0.94, 1.0, rd));
        }

        // Zone C (East Pantry/Study x > 7.5): rich cedar planks + crimson runner rug
        float prow = floor(wx * 1.1);
        float pgrain = 0.03 * sin(wz * 4.1 + prow * 1.7);
        float3 p_col = float3(0.44, 0.30, 0.22) + float3(pgrain, pgrain * 0.65, pgrain * 0.35);
        float ps_x = smoothstep(0.45, 0.495, abs(frac(wx * 1.1) - 0.5));
        float ps_z = smoothstep(0.48, 0.498, abs(frac(wz * 0.36 + fmod(abs(prow), 2.0) * 0.5) - 0.5));
        p_col = lerp(p_col, float3(0.20, 0.13, 0.10), max(ps_x, ps_z) * 0.65);
        if (abs(wx - 13.8) < 2.1 && abs(wz) < 6.4) {
            float3 run_col = (abs(wx - 13.8) > 1.75 || abs(wz) > 6.0) ? float3(0.86, 0.68, 0.36) : float3(0.54, 0.20, 0.26);
            p_col = lerp(run_col, p_col, 0.12);
        }

        // Blend across brass-wood floor threshold strips
        float t_kl = smoothstep(-7.75, -7.25, wx);
        float t_lp = smoothstep( 7.25,  7.75, wx);
        base = lerp(lerp(k_col, l_col, t_kl), p_col, t_lp);
        if (abs(wx + 7.5) < 0.20 || abs(wx - 7.5) < 0.20) {
            base = float3(0.32, 0.22, 0.15);
        }

        // Subtle warm sunlit window stripes across the house
        float sun_patch = smoothstep(0.22, 0.66, sin(wx * 0.26 + 0.5) * cos(wz * 0.24));
        base += float3(0.08, 0.06, 0.025) * sun_patch;
    }

    // Mode 2: Multi-zone wallpaper / walnut wainscot walls framing the house
    if (mode > 1.5 && mode < 2.5) {
        float h = i.world_p.y;
        float wx = i.world_p.x;
        float stripe = step(0.5, frac((wx + i.world_p.z) * 0.55)) * 0.055;
        float3 wall_k = float3(0.56, 0.64, 0.58) - stripe; // kitchen muted sage
        float3 wall_l = float3(0.66, 0.54, 0.48) - stripe; // living warm biscuit-rose
        float3 wall_p = float3(0.46, 0.54, 0.60) - stripe; // pantry dusty slate-blue
        float3 wall_col = lerp(lerp(wall_k, wall_l, smoothstep(-7.8, -7.2, wx)), wall_p, smoothstep(7.2, 7.8, wx));
        float3 dado_col = float3(0.36, 0.23, 0.17);
        float3 trim_col = float3(0.84, 0.77, 0.66);
        base = (h < 0.78) ? dado_col : wall_col;
        if (abs(h - 0.78) < 0.075) base = trim_col;
        if (h < 0.18) base = float3(0.22, 0.15, 0.12);
    }

    float flash = (i.color.a > 1.5) ? 0.0 : i.color.a;
    float emissive_flag = (i.color.a > 1.5) ? 2.0 : 0.0;
    float3 shaded = shade_cute(base, n, i.world_p, flash, emissive_flag, i.extra.z, mode);
    return float4(shaded, alpha);
}
