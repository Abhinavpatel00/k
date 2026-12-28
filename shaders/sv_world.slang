// Sunbeam Vale — sunlit Mediterranean diorama shader (BDA pulled, PCF shadows, dusk glow)

struct Vertex {
    float3 pos;
    float3 normal;
    float2 uv;
    float4 color;
};

struct Instance {
    float4x4 model;
    float4   tint;     // rgb = multiplier, a = special flag (0=normal, 1=water shimmer)
    float4   meta;     // x = emissive mul, y = roughness bias, z = wind sway, w = rim highlight
};

struct FrameUbo {
    float4x4 view_proj;
    float4x4 light_vp;
    float4   sun_dir_time;    // xyz = direction TO sun, w = elapsed time
    float4   sun_color_dusk;  // rgb = sun radiance, w = dusk factor (0=day, 1=evening)
    float4   sky_top_shadow;  // rgb = zenith sky, w = asfloat(shadow_srv_slot)
    float4   sky_hor_samp;    // rgb = horizon haze, w = asfloat(shadow_sampler_slot)
    float4   cam_pos_pad;     // xyz = camera world pos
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
};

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

float sample_shadow(float3 wp, float3 n, float3 ldir) {
    uint srv = asuint(g_frame.sky_top_shadow.w);
    uint smp = asuint(g_frame.sky_hor_samp.w);
    if (srv == 0xFFFFFFFFu || smp == 0xFFFFFFFFu) return 1.0;

    float4 lp = mul(g_frame.light_vp, float4(wp, 1.0));
    float3 proj = lp.xyz / max(lp.w, 1e-5);
    float2 uv = proj.xy * 0.5 + 0.5;
    uv.y = 1.0 - uv.y;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0 || proj.z <= 0.0) return 1.0;

    float bias = max(0.0018 * (1.0 - dot(n, ldir)), 0.0005);
    float ref_z = proj.z + bias;

    Texture2D<float> smap = g_textures[NonUniformResourceIndex(srv)];
    SamplerState sstate = g_samplers[NonUniformResourceIndex(smp)];

    float texel = 1.0 / 2048.0;
    float vis = 0.0;
    [unroll]
    for (int dy = -1; dy <= 1; ++dy) {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx) {
            float d = smap.SampleLevel(sstate, uv + float2(dx, dy) * texel * 1.25, 0.0);
            // Reverse-Z: nearer geometry has LARGER depth value
            vis += (ref_z >= d) ? 1.0 : 0.0;
        }
    }
    return vis * (1.0 / 9.0);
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
    if (inst.meta.z > 0.0) {
        float h = max(lp.y - 0.5, 0.0);
        wp.x += sin(t * 1.45 + wp.x * 0.35 + wp.z * 0.25) * 0.065 * h * inst.meta.z;
        wp.z += cos(t * 1.15 + wp.z * 0.31) * 0.035 * h * inst.meta.z;
    }
    if (inst.tint.a > 0.5) {
        wp.y += sin(t * 1.8 + wp.x * 0.55 + wp.z * 0.42) * 0.045;
    }

    float3 wn = normalize(mul((float3x3)inst.model, v.normal));

    VsOut o;
    o.pos = mul(g_frame.view_proj, float4(wp, 1.0));
    o.world_pos = wp;
    o.normal = wn;
    o.color = float4(v.color.rgb * inst.tint.rgb, inst.tint.a);
    o.meta = float4(pc.sub_emissive * inst.meta.x, max(pc.sub_gloss, inst.meta.y), inst.meta.z, inst.meta.w);
    o.uv = v.uv;
    return o;
}

[shader("fragment")]
float4 fragmentMain(VsOut i) : SV_Target0 {
    float3 N = normalize(i.normal);
    float3 L = normalize(g_frame.sun_dir_time.xyz);
    float3 V = normalize(g_frame.cam_pos_pad.xyz - i.world_pos);
    float3 H = normalize(L + V);

    float dusk = g_frame.sun_color_dusk.w;
    float t = g_frame.sun_dir_time.w;

    float3 albedo = i.color.rgb;
    float is_water = (i.color.a > 0.5) ? 1.0 : 0.0;

    if (is_water > 0.5) {
        float rip1 = sin(i.world_pos.x * 2.1 + t * 1.6 + i.world_pos.z * 0.7);
        float rip2 = cos(i.world_pos.z * 2.8 - t * 1.2 + i.world_pos.x * 0.5);
        N = normalize(float3((rip1 + rip2) * 0.055, 1.0, (rip2 - rip1) * 0.055));
        float crest = smoothstep(0.55, 0.96, (rip1 + rip2) * 0.5);
        albedo = lerp(albedo, float3(0.62, 0.90, 0.88), crest * 0.35);
    }

    // Crisp sunlight + soft PCF shadow
    float ndl = max(dot(N, L), 0.0);
    float sh = (ndl > 0.0) ? sample_shadow(i.world_pos, N, L) : 0.0;
    float sun_vis = lerp(1.0, sh, 0.82);

    // Warm Mediterranean hemisphere bounce (sky top -> warm terracotta earth bounce)
    float hemi = N.y * 0.5 + 0.5;
    float3 ground_bounce = lerp(float3(0.28, 0.21, 0.16), float3(0.14, 0.11, 0.16), dusk);
    float3 ambient = lerp(ground_bounce, g_frame.sky_top_shadow.rgb * 0.58, hemi);

    // Subtle rim light to keep low-poly silhouettes crisp and tactile
    float fres = pow(1.0 - max(dot(N, V), 0.0), 3.0);
    float3 rim = g_frame.sky_hor_samp.rgb * fres * (is_water > 0.5 ? 0.55 : 0.18);

    // Soft glossy specular for water, brass, and ceramic glazes
    float rough = clamp(0.68 - i.meta.y * 0.5, 0.08, 0.96);
    float shin = exp2(9.0 * (1.0 - rough));
    float spec = pow(max(dot(N, H), 0.0), shin) * (is_water > 0.5 ? 0.65 : 0.16) * sun_vis;

    float3 direct = g_frame.sun_color_dusk.rgb * ndl * sun_vis;
    float3 col = albedo * (ambient + direct) + g_frame.sun_color_dusk.rgb * spec + rim;

    // Warm golden emissive bloom ONLY on emissive submeshes (windows, hearth, lanterns)
    if (i.meta.x > 0.0) {
        float lamp_boost = lerp(0.85, 4.20, dusk);
        col += albedo * i.meta.x * lamp_boost;
    }

    // Subtle selection/hover highlight
    if (i.meta.w > 0.0) {
        col = lerp(col, float3(1.0, 0.94, 0.72), i.meta.w * 0.35);
    }

    // Gentle honey/apricot valley aerial haze
    float dist = length(g_frame.cam_pos_pad.xyz - i.world_pos);
    float fog = clamp((dist - 52.0) / 96.0, 0.0, 0.45);
    col = lerp(col, g_frame.sky_hor_samp.rgb, fog);

    col = aces_filmic(col * 0.78);
    return float4(col, 1.0);
}
