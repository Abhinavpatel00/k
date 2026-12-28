// Mossglade — Hand-painted storybook 3D world shader
// Features: 16-tap Vogel soft PCF shadows, baked AO, painterly world-space brushwork,
//           moss creep near ground, rippling brook water, warm dusk window glow, gentle fog.

struct Vertex {
    float3 pos;
    float3 normal;
    float2 uv;      // x = local height above ground (for moss/shading), y = baked AO (0..1)
    float4 color;   // rgb = linear base color, a = mat tag (0=solid, 1=water, 2=foliage, 3=stone, 4=roof, 5=plaster)
};

struct Instance {
    float4x4 model;
    float4   tint;  // rgb = color tint, a = flag override (<0 keep vertex tag, >=0 override)
    float4   meta;  // x = emissive mul, y = gloss bias, z = wind sway, w = ghost/alpha (0=solid, >0 ghost preview)
};

struct FrameUbo {
    float4x4 view_proj;
    float4x4 light_vp;
    float4x4 inv_view_proj;
    float4   sun_dir_time;     // xyz = direction TO sun, w = elapsed time
    float4   sun_color_dusk;   // rgb = sun radiance, w = dusk factor (0=day, 1=dusk)
    float4   sky_top_shadow;   // rgb = zenith sky, w = asfloat(shadow_srv_slot)
    float4   sky_hor_samp;     // rgb = horizon haze, w = asfloat(shadow_sampler_slot)
    float4   cam_pos_fog;      // xyz = camera world pos, w = fog density
    float4   fog_color_warm;   // rgb = fog color, w = window glow strength
};

[[vk::binding(0, 0)]] Texture2D<float> g_textures[];
[[vk::binding(2, 0)]] SamplerState g_samplers[];
[[vk::binding(0, 1)]] ConstantBuffer<FrameUbo> g_frame;

struct Push {
    uint64_t vert_addr;
    uint64_t idx_addr;
    uint64_t inst_addr;
    uint32_t first_index;
    uint32_t vertex_offset;
    float    sub_emissive;
    float    sub_gloss;
};

[[vk::push_constant]] Push pc;

struct VsOut {
    float4 pos       : SV_Position;
    float3 world_pos : TEXCOORD0;
    float3 normal    : TEXCOORD1;
    float4 color     : TEXCOORD2;
    float4 meta      : TEXCOORD3;
    float2 uv        : TEXCOORD4;
    float  tag       : TEXCOORD5;
};

float hash21(float2 p) {
    p = frac(p * float2(127.1, 311.7));
    p += dot(p, p + 34.5);
    return frac(p.x * p.y);
}

float hash31(float3 p) {
    p = frac(p * float3(103.1, 173.7, 251.3));
    p += dot(p, p.yzx + 33.33);
    return frac((p.x + p.y) * p.z);
}

float vnoise3(float3 p) {
    float3 i = floor(p);
    float3 f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    float n000 = hash31(i);
    float n100 = hash31(i + float3(1, 0, 0));
    float n010 = hash31(i + float3(0, 1, 0));
    float n110 = hash31(i + float3(1, 1, 0));
    float n001 = hash31(i + float3(0, 0, 1));
    float n101 = hash31(i + float3(1, 0, 1));
    float n011 = hash31(i + float3(0, 1, 1));
    float n111 = hash31(i + float3(1, 1, 1));
    float nx00 = lerp(n000, n100, f.x);
    float nx10 = lerp(n010, n110, f.x);
    float nx01 = lerp(n001, n101, f.x);
    float nx11 = lerp(n011, n111, f.x);
    return lerp(lerp(nx00, nx10, f.y), lerp(nx01, nx11, f.y), f.z);
}

float3 linear_to_srgb(float3 c) {
    c = max(c, 0.0);
    float3 lo = c * 12.92;
    float3 hi = 1.055 * pow(c, 1.0 / 2.4) - 0.055;
    return lerp(lo, hi, step(0.0031308, c));
}

float3 aces_filmic(float3 x) {
    const float a = 2.51, b = 0.03, c = 2.43, d = 0.59, e = 0.14;
    return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0);
}

float sample_shadow_soft(float3 wp, float3 n, float3 ldir, float2 frag_xy) {
    uint srv = asuint(g_frame.sky_top_shadow.w);
    uint smp = asuint(g_frame.sky_hor_samp.w);
    if (srv == 0xFFFFFFFFu || smp == 0xFFFFFFFFu) return 1.0;

    float4 lp = mul(g_frame.light_vp, float4(wp, 1.0));
    float3 proj = lp.xyz / max(lp.w, 1e-5);
    float2 uv = proj.xy * 0.5 + 0.5;
    uv.y = 1.0 - uv.y;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0 || proj.z <= 0.0) return 1.0;

    float ndl = max(dot(n, ldir), 0.0);
    float bias = max(0.0019 * (1.0 - ndl), 0.00045);
    float ref_z = proj.z + bias;

    Texture2D<float> smap = g_textures[NonUniformResourceIndex(srv)];
    SamplerState sstate = g_samplers[NonUniformResourceIndex(smp)];

    // 20-tap wider rotated Vogel disk for silky storybook penumbra shadows!
    float angle = hash21(floor(frag_xy)) * 6.2831853;
    float ca = cos(angle), sa = sin(angle);
    float radius = 3.8 / 2048.0;

    float vis = 0.0;
    [unroll]
    for (int i = 0; i < 20; ++i) {
        float fi = (float)i + 0.5;
        float r = sqrt(fi / 20.0) * radius;
        float theta = fi * 2.39996323; // golden angle
        float2 off = float2(cos(theta), sin(theta)) * r;
        float2 roff = float2(off.x * ca - off.y * sa, off.x * sa + off.y * ca);
        float d = smap.SampleLevel(sstate, uv + roff, 0.0);
        vis += (ref_z >= d) ? 1.0 : 0.0;
    }
    return vis * (1.0 / 20.0);
}

[shader("vertex")]
VsOut vertexMain(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    uint* indices = (uint*)pc.idx_addr;
    Vertex* verts = (Vertex*)pc.vert_addr;
    Instance* insts = (Instance*)pc.inst_addr;

    uint idx = indices[pc.first_index + vid] + pc.vertex_offset;
    Vertex v = verts[idx];
    Instance inst = insts[iid];

    float3 lp = v.pos;
    float4 wp4 = mul(inst.model, float4(lp, 1.0));
    float3 wp = wp4.xyz;

    float t = g_frame.sun_dir_time.w;
    float tag = (inst.tint.a >= 0.0) ? inst.tint.a : v.color.a;

    // Gentle breeze sway on foliage, grass blades, flowers & banners
    if (inst.meta.z > 0.0) {
        float h = max(lp.y - 0.12, 0.0);
        float sway = sin(t * 1.42 + wp.x * 0.44 + wp.z * 0.30) * 0.055 * h * inst.meta.z;
        wp.x += sway;
        wp.z += cos(t * 1.12 + wp.z * 0.37 + wp.x * 0.21) * 0.032 * h * inst.meta.z;
    }
    // Rippling water vertices
    if (abs(tag - 1.0) < 0.25) {
        wp.y += sin(t * 1.9 + wp.x * 0.72 + wp.z * 0.55) * 0.025;
        wp.y += cos(t * 1.3 - wp.z * 0.90 + wp.x * 0.35) * 0.015;
    }

    float3 wn = mul((float3x3)inst.model, v.normal);
    float wl = length(wn);
    wn = (wl > 1e-5) ? (wn / wl) : float3(0.0, 1.0, 0.0);

    VsOut o;
    o.pos = mul(g_frame.view_proj, float4(wp, 1.0));
    o.world_pos = wp;
    o.normal = wn;
    o.color = float4(v.color.rgb * inst.tint.rgb, inst.meta.w); // a = ghost/fade
    o.meta = float4(pc.sub_emissive * inst.meta.x, max(pc.sub_gloss, inst.meta.y), inst.meta.z, inst.meta.w);
    o.uv = v.uv;
    o.tag = tag;
    return o;
}

[shader("fragment")]
float4 fragmentMain(VsOut i) : SV_Target0 {
    float3 N = normalize(i.normal);
    float3 L = normalize(g_frame.sun_dir_time.xyz);
    float3 V = normalize(g_frame.cam_pos_fog.xyz - i.world_pos);
    float3 H = normalize(L + V);

    float dusk = g_frame.sun_color_dusk.w;
    float t = g_frame.sun_dir_time.w;
    float tag = i.tag;
    float ao = clamp(i.uv.y, 0.22, 1.0);
    float h_local = i.uv.x;

    float3 albedo = i.color.rgb;
    float is_water  = (abs(tag - 1.0) < 0.25) ? 1.0 : 0.0;
    float is_foliage = (abs(tag - 2.0) < 0.25) ? 1.0 : 0.0;
    float is_stone  = (abs(tag - 3.0) < 0.25) ? 1.0 : 0.0;
    float is_roof   = (abs(tag - 4.0) < 0.25) ? 1.0 : 0.0;
    float is_plaster = (abs(tag - 5.0) < 0.25) ? 1.0 : 0.0;
    float is_smoke  = (abs(tag - 6.0) < 0.25) ? 1.0 : 0.0;

    // Painterly world-space brushwork grain
    float n_macro = vnoise3(i.world_pos * 0.55);
    float n_mid   = vnoise3(i.world_pos * 2.10 + float3(3.7, 1.2, 8.4));
    float n_fine  = vnoise3(i.world_pos * 6.40);
    float brush = (n_macro * 0.5 + n_mid * 0.35 + n_fine * 0.15) - 0.5;

    if (is_stone > 0.5) {
        // Subtle cobblestone variation & mortar warmth + soft moss creeping up the bottom
        albedo *= 1.0 + brush * 0.28;
        float course = abs(frac(i.world_pos.y * 2.2 + n_mid * 0.14) - 0.5);
        float block  = abs(frac((i.world_pos.x + i.world_pos.z) * 1.35 + floor(i.world_pos.y * 2.2) * 0.5) - 0.5);
        float mortar = smoothstep(0.41, 0.49, max(course, block));
        albedo = lerp(albedo, albedo * float3(0.62, 0.60, 0.54), mortar * 0.52);
        // Lush moss creep on lower walls/towers
        float moss = smoothstep(1.15, 0.05, h_local) * smoothstep(0.28, 0.68, n_macro * 0.6 + n_mid * 0.4);
        albedo = lerp(albedo, float3(0.06, 0.19, 0.04), moss * 0.68);
    } else if (is_roof > 0.5) {
        // Hand-painted roof shingle rows with warm hue wobble
        albedo *= 1.0 + brush * 0.26;
        float shingle = smoothstep(0.0, 0.22, frac(i.world_pos.y * 4.2 + n_mid * 0.20));
        albedo *= lerp(0.72, 1.08, shingle);
    } else if (is_plaster > 0.5) {
        albedo *= 1.0 + brush * 0.14;
        float base_damp = smoothstep(0.65, 0.0, h_local);
        albedo = lerp(albedo, albedo * float3(0.68, 0.72, 0.60), base_damp * 0.42);
    } else if (is_foliage > 0.5) {
        // Dappled sunlit leaf variation
        albedo *= 1.0 + brush * 0.30;
    } else if (is_water > 0.5) {
        float rip1 = sin(i.world_pos.x * 2.8 + t * 1.9 + i.world_pos.z * 0.9);
        float rip2 = cos(i.world_pos.z * 3.2 - t * 1.4 + i.world_pos.x * 0.7);
        N = normalize(float3((rip1 + rip2) * 0.055, 1.0, (rip2 - rip1) * 0.055));
        float crest = smoothstep(0.42, 0.95, (rip1 + rip2) * 0.5);
        float foam = smoothstep(0.60, 0.88, h_local + n_mid * 0.24);
        albedo = lerp(albedo, lerp(float3(0.24, 0.62, 0.68), g_frame.sky_top_shadow.rgb * 1.05, 0.35), crest * 0.45);
        albedo = lerp(albedo, float3(0.84, 0.92, 0.88), foam * 0.58);
    } else if (is_smoke > 0.5) {
        float3 col = lerp(float3(0.76, 0.72, 0.66), float3(0.38, 0.34, 0.46), dusk * 0.65);
        col *= 0.80 + max(dot(N, L), 0.0) * 0.38;
        float dist = length(i.world_pos - g_frame.cam_pos_fog.xyz);
        float fog = 1.0 - exp(-pow(max(dist - 24.0, 0.0) * g_frame.cam_pos_fog.w, 1.35));
        col = lerp(col, g_frame.fog_color_warm.rgb, clamp(fog, 0.0, 0.85));
        return float4(aces_filmic(col), clamp(i.meta.w, 0.0, 1.0));
    } else {
        albedo *= 1.0 + brush * 0.14;
    }

    // Soft wrapped sunlight diffuse (velvety storybook shadows — never harsh black!)
    float ndl_raw = dot(N, L);
    float ndl_wrap = clamp((ndl_raw + 0.34) / 1.34, 0.0, 1.0);
    if (is_foliage > 0.5) {
        ndl_wrap = clamp((ndl_raw + 0.52) / 1.52, 0.0, 1.0);
    }

    float sh = (ndl_raw > -0.18) ? sample_shadow_soft(i.world_pos, N, L, i.pos.xy) : 0.0;
    float sun_vis = lerp(0.14, 1.0, sh);

    // Dreamy cool-periwinkle sky / warm-sage meadow bounce
    float hemi = N.y * 0.5 + 0.5;
    float3 shadow_tint = lerp(float3(0.18, 0.24, 0.38), float3(0.10, 0.11, 0.25), dusk);
    float3 ground_bounce = lerp(float3(0.15, 0.18, 0.10), float3(0.06, 0.05, 0.10), dusk);
    float3 sky_fill = lerp(ground_bounce, lerp(g_frame.sky_top_shadow.rgb * 0.52, shadow_tint, 0.46), hemi);

    float3 direct = g_frame.sun_color_dusk.rgb * ndl_wrap * sun_vis * 1.12;
    float3 ambient = sky_fill * lerp(0.36, 1.0, ao);

    float3 color = albedo * (direct + ambient);

    // Subsurface warm backlit leaf translucency (Ghibli/Tiny Glade sunlit trees & grass!)
    if (is_foliage > 0.5) {
        float back_lit = pow(clamp(dot(-L, V), 0.0, 1.0), 2.5);
        color += albedo * g_frame.sun_color_dusk.rgb * back_lit * 0.24 * ao;
    }

    // Delicate sunlit rim glow (storybook fairy-tale edge pop)
    float fresnel = pow(1.0 - max(dot(N, V), 0.0), 3.4);
    float rim_sun = fresnel * max(dot(-L, V) * 0.5 + 0.5, 0.2);
    color += g_frame.sun_color_dusk.rgb * rim_sun * (is_foliage > 0.5 ? 0.18 : 0.08) * (0.30 + 0.70 * ao);

    // Soft specular sheen for water & glazed tiles
    float gloss = max(i.meta.y, (is_water > 0.5) ? 0.88 : ((is_roof > 0.5) ? 0.20 : 0.06));
    if (gloss > 0.12) {
        float pwr = lerp(10.0, 96.0, gloss);
        float spec = pow(max(dot(N, H), 0.0), pwr) * gloss * sun_vis * (is_water > 0.5 ? 1.45 : 0.18);
        color += g_frame.sun_color_dusk.rgb * spec;
    }

    // Water Fresnel sky reflection
    if (is_water > 0.5) {
        float wf = pow(1.0 - max(dot(N, V), 0.0), 2.8);
        color = lerp(color, g_frame.sky_hor_samp.rgb * 0.78 + g_frame.sun_color_dusk.rgb * 0.10, wf * 0.58);
    }

    // Warm golden emissive windows & garden lanterns (brighter at golden hour & dusk!)
    float emiss = i.meta.x;
    if (emiss > 0.01) {
        float glow_mul = g_frame.fog_color_warm.w;
        float flicker = 0.94 + 0.06 * sin(t * 3.7 + i.world_pos.x * 2.1 + i.world_pos.z * 1.7);
        color += float3(1.0, 0.52, 0.12) * emiss * glow_mul * flicker * 2.15;
    }

    // Gentle distance + subtle valley height fog (starts past foreground castle!)
    float dist = length(i.world_pos - g_frame.cam_pos_fog.xyz);
    float dist_fog = 1.0 - exp(-pow(max(dist - 28.0, 0.0) * g_frame.cam_pos_fog.w, 1.35));
    float height_fog = smoothstep(2.0, -3.2, i.world_pos.y) * 0.20 * (1.0 - exp(-dist * 0.018));
    float fog = clamp(dist_fog + height_fog, 0.0, 0.82);
    color = lerp(color, g_frame.fog_color_warm.rgb, fog);

    // Ghost preview pulse (translucent magical cream-gold preview!)
    float out_alpha = 1.0;
    if (i.meta.w > 0.01 && i.meta.w < 0.99) {
        float pulse = 0.86 + 0.14 * sin(t * 5.0);
        color = lerp(color, float3(1.0, 0.86, 0.42), 0.44 * pulse);
        out_alpha = i.meta.w;
    }

    return float4(aces_filmic(color), out_alpha);
}
