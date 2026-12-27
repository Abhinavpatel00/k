struct Sprite {
    float2 pos;      // screen pixels, origin top-left
    float2 half_ext; // half-width, half-height in pixels
    float4 color;    // RGBA linear
    float  rot;      // radians
    uint   shape;    // 0=disc, 1=ship, 2=enemy, 3=laser, 4=rect
    float2 pad;
};

struct FrameUbo {
    float2 resolution;
    float2 shake;
    float  time;
    float  pad0;
    float2 pad1;
};

struct Push {
    Sprite* sprites;
};

[[vk::push_constant]]
ConstantBuffer<Push> pc;

[[vk::binding(0, 1)]]
ConstantBuffer<FrameUbo> u_frame;

struct VSOut {
    float4 pos   : SV_Position;
    float2 uv    : TEXCOORD0;
    float4 color : TEXCOORD1;
    uint   shape : TEXCOORD2;
    float2 ext   : TEXCOORD3;
};

static const float2 kQuad[6] = {
    float2(-1.0, -1.0),
    float2( 1.0,  1.0),
    float2( 1.0, -1.0),
    float2(-1.0, -1.0),
    float2(-1.0,  1.0),
    float2( 1.0,  1.0)
};

[shader("vertex")]
VSOut vertMain(uint vid : SV_VertexID) {
    uint idx    = vid / 6u;
    uint corner = vid % 6u;
    Sprite s    = pc.sprites[idx];

    float2 local = kQuad[corner];
    float2 sized = local * s.half_ext;
    float c  = cos(s.rot);
    float sn = sin(s.rot);
    float2 rotated = float2(sized.x * c - sized.y * sn,
                            sized.x * sn + sized.y * c);

    // Convert pixel coordinates (Y-down) to Y-up NDC (matches mu_vk -Y viewport).
    float2 px  = s.pos + u_frame.shake + rotated;
    float2 ndc = (px / u_frame.resolution) * 2.0 - 1.0;
    ndc.y = -ndc.y;

    VSOut o;
    o.pos   = float4(ndc, 0.0, 1.0);
    o.uv    = local;
    o.color = s.color;
    o.shape = s.shape;
    o.ext   = s.half_ext;
    return o;
}

float sd_triangle(float2 p, float2 a, float2 b, float2 c) {
    float2 e0 = b - a, e1 = c - b, e2 = a - c;
    float2 v0 = p - a, v1 = p - b, v2 = p - c;
    float2 pq0 = v0 - e0 * clamp(dot(v0, e0) / dot(e0, e0), 0.0, 1.0);
    float2 pq1 = v1 - e1 * clamp(dot(v1, e1) / dot(e1, e1), 0.0, 1.0);
    float2 pq2 = v2 - e2 * clamp(dot(v2, e2) / dot(e2, e2), 0.0, 1.0);
    float s = sign(e0.x * e2.y - e0.y * e2.x);
    float2 d = min(min(float2(dot(pq0, pq0), s * (v0.x * e0.y - v0.y * e0.x)),
                       float2(dot(pq1, pq1), s * (v1.x * e1.y - v1.y * e1.x))),
                       float2(dot(pq2, pq2), s * (v2.x * e2.y - v2.y * e2.x)));
    return -sqrt(d.x) * sign(d.y);
}

[shader("fragment")]
float4 fragMain(VSOut input) : SV_Target {
    float2 v_uv    = input.uv;
    float4 v_color = input.color;
    uint   v_shape = input.shape;
    float2 v_ext   = input.ext;

    float alpha = 1.0;
    float3 col  = v_color.rgb;

    if (v_shape == 0u) {
        // Soft glowing disc / star / spark.
        float d = length(v_uv);
        alpha = smoothstep(1.0, 0.25, d);
        col += float3(0.4, 0.4, 0.4) * smoothstep(0.45, 0.0, d);
    } else if (v_shape == 1u) {
        // Player chevron ship pointing +X in local space.
        float d_hull = sd_triangle(v_uv, float2(0.95, 0.0), float2(-0.75, -0.78), float2(-0.75, 0.78));
        float d_cut  = sd_triangle(v_uv, float2(-0.2, 0.0), float2(-0.85, -0.45), float2(-0.85, 0.45));
        float d = max(d_hull, -d_cut);
        float glow = exp(-max(d, 0.0) * 6.0) * 0.45;
        float body = smoothstep(0.06, -0.04, d);
        float core = smoothstep(-0.08, -0.35, d);
        col = col * (body + glow) + float3(0.6, 0.95, 1.0) * core * 0.6;
        alpha = clamp(body + glow, 0.0, 1.0);
    } else if (v_shape == 2u) {
        // Enemy faceted diamond / drone with pulsing core.
        float2 ap = abs(v_uv);
        float d = (ap.x + ap.y) - 0.85;
        float body = smoothstep(0.07, -0.04, d);
        float rim  = smoothstep(0.18, 0.0, abs(d + 0.08));
        float glow = exp(-max(d, 0.0) * 5.0) * 0.4;
        col = col * (body * 0.75 + glow) + float3(1.0, 0.85, 0.6) * rim * 0.5;
        alpha = clamp(body + glow, 0.0, 1.0);
    } else if (v_shape == 3u) {
        // Glowing capsule laser bolt along +X.
        float2 p = float2(max(abs(v_uv.x) - 0.45, 0.0), v_uv.y * 1.4);
        float d = length(p);
        float body = smoothstep(0.75, 0.15, d);
        float core = smoothstep(0.35, 0.0, d);
        col = col * body + float3(1.0, 1.0, 1.0) * core * 0.8;
        alpha = body;
    } else {
        // Rounded HUD rect.
        float2 p = abs(v_uv) - float2(0.85, 0.85);
        float d = length(max(p, 0.0)) + min(max(p.x, p.y), 0.0);
        alpha = smoothstep(0.12, 0.0, d);
    }

    alpha *= v_color.a;
    if (alpha <= 0.005) discard;
    return float4(col, alpha);
}
