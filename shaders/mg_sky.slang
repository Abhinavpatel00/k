// Mossglade — Hand-painted storybook sky dome & drifting clouds

struct FrameUbo {
    float4x4 view_proj;
    float4x4 light_vp;
    float4x4 inv_view_proj;
    float4   sun_dir_time;     // xyz = direction TO sun, w = elapsed time
    float4   sun_color_dusk;   // rgb = sun radiance, w = dusk factor
    float4   sky_top_shadow;   // rgb = zenith sky, w = asfloat(shadow_srv_slot)
    float4   sky_hor_samp;     // rgb = horizon haze, w = asfloat(shadow_sampler_slot)
    float4   cam_pos_fog;      // xyz = camera world pos, w = fog density
    float4   fog_color_warm;   // rgb = fog color, w = window glow strength
};

[[vk::binding(0, 1)]] ConstantBuffer<FrameUbo> g_frame;

struct VsOut {
    float4 pos : SV_Position;
    float2 ndc : TEXCOORD0;
};

float hash21(float2 p) {
    p = frac(p * float2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return frac(p.x * p.y);
}

float vnoise(float2 p) {
    float2 i = floor(p);
    float2 f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = hash21(i);
    float b = hash21(i + float2(1.0, 0.0));
    float c = hash21(i + float2(0.0, 1.0));
    float d = hash21(i + float2(1.0, 1.0));
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}

float fbm(float2 p) {
    float s = 0.0;
    float a = 0.52;
    for (int i = 0; i < 4; ++i) {
        s += a * vnoise(p);
        p = p * 2.03 + float2(17.1, 31.7);
        a *= 0.5;
    }
    return s;
}

float3 aces_filmic(float3 x) {
    const float a = 2.51, b = 0.03, c = 2.43, d = 0.59, e = 0.14;
    return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0);
}

float3 linear_to_srgb(float3 c) {
    c = max(c, 0.0);
    float3 lo = c * 12.92;
    float3 hi = 1.055 * pow(c, 1.0 / 2.4) - 0.055;
    return lerp(lo, hi, step(0.0031308, c));
}

[shader("vertex")]
VsOut vertexMain(uint vid : SV_VertexID) {
    float2 p = float2((vid == 2) ? 3.0 : -1.0, (vid == 1) ? 3.0 : -1.0);
    VsOut o;
    o.pos = float4(p, 0.0, 1.0); // Reverse-Z far plane = 0.0
    o.ndc = p;
    return o;
}

[shader("fragment")]
float4 fragmentMain(VsOut i) : SV_Target0 {
    // Reconstruct world ray direction (reverse-Z: near is z=1, far is z=0.001)
    float4 p0 = mul(g_frame.inv_view_proj, float4(i.ndc, 1.0, 1.0));
    float4 p1 = mul(g_frame.inv_view_proj, float4(i.ndc, 0.1, 1.0));
    float3 dir = normalize(p1.xyz / p1.w - p0.xyz / p0.w);

    float3 L = normalize(g_frame.sun_dir_time.xyz);
    float t = g_frame.sun_dir_time.w;
    float dusk = g_frame.sun_color_dusk.w;

    float h = clamp(dir.y, -0.25, 1.0);
    float sky_t = smoothstep(-0.04, 0.65, h);
    float3 sky = lerp(g_frame.sky_hor_samp.rgb, g_frame.sky_top_shadow.rgb, pow(sky_t, 0.72));

    // Warm horizon band tinted toward the sun
    float sun_dot = max(dot(dir, L), 0.0);
    float hor_glow = exp(-abs(h - 0.02) * 8.5) * pow(sun_dot, 3.0);
    sky += g_frame.sun_color_dusk.rgb * hor_glow * (0.28 + dusk * 0.25);

    // Soft glowing sun disc & painterly halo
    float disc = smoothstep(0.9965, 0.9988, sun_dot);
    float halo = pow(sun_dot, 22.0) * 0.36 + pow(sun_dot, 160.0) * 0.55;
    sky += g_frame.sun_color_dusk.rgb * (disc * 2.2 + halo);

    // Soft drifting watercolor clouds above horizon (lowered so clouds peek behind castles!)
    if (dir.y > -0.02) {
        float2 cuv = dir.xz / (max(dir.y, 0.0) + 0.14) * 1.12;
        cuv += float2(t * 0.010, t * 0.004);
        float c1 = fbm(cuv * 1.05);
        float c2 = fbm(cuv * 2.25 - float2(t * 0.006, 3.1));
        float cloud = smoothstep(0.45, 0.74, c1 * 0.74 + c2 * 0.34);
        cloud *= smoothstep(-0.02, 0.10, dir.y);
        float3 cloud_col = lerp(float3(1.06, 0.99, 0.92), g_frame.sun_color_dusk.rgb * 0.78 + float3(0.32, 0.22, 0.32), dusk * 0.62);
        float sun_rim = pow(sun_dot, 3.0) * 0.42;
        cloud_col += g_frame.sun_color_dusk.rgb * sun_rim;
        sky = lerp(sky, cloud_col, cloud * 0.78);
    }

    // Subtle below-horizon blend into meadow fog
    if (dir.y < 0.0) {
        float below = smoothstep(0.0, -0.22, dir.y);
        sky = lerp(sky, g_frame.fog_color_warm.rgb * 0.82, below);
    }

    float3 col = aces_filmic(sky);
    return float4(col, 1.0);
}
