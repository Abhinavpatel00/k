// Mossglade — Cozy rounded SDF UI quads

struct UiQuad {
    float4 rect;    // x, y, w, h in NDC [0..1] screen coords (top-left origin)
    float4 color;   // sRGB RGBA fill
    float4 border;  // sRGB RGBA border
    float4 params;  // x = corner radius (px), y = border width (px), z = win_w, w = win_h
};

struct Push {
    uint64_t quads_addr;
    uint32_t pad0;
    uint32_t pad1;
};

[[vk::push_constant]] Push pc;

struct VsOut {
    float4 pos    : SV_Position;
    float2 uv     : TEXCOORD0;
    float4 color  : TEXCOORD1;
    float4 border : TEXCOORD2;
    float4 params : TEXCOORD3;
    float2 size_px: TEXCOORD4;
};

[shader("vertex")]
VsOut vertexMain(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    static const float2 corners[6] = {
        float2(0, 0), float2(1, 0), float2(1, 1),
        float2(0, 0), float2(1, 1), float2(0, 1)
    };
    UiQuad* quads = (UiQuad*)pc.quads_addr;
    UiQuad q = quads[iid];
    float2 c = corners[vid];

    float2 p01 = q.rect.xy + q.rect.zw * c;
    float2 ndc = float2(p01.x * 2.0 - 1.0, 1.0 - p01.y * 2.0);

    VsOut o;
    o.pos = float4(ndc, 0.0, 1.0);
    o.uv = c;
    o.color = q.color;
    o.border = q.border;
    o.params = q.params;
    o.size_px = q.rect.zw * q.params.zw;
    return o;
}

float sd_round_box(float2 p, float2 b, float r) {
    float2 q = abs(p) - b + r;
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}

[shader("fragment")]
float4 fragmentMain(VsOut i) : SV_Target0 {
    float2 half_sz = i.size_px * 0.5;
    float2 p = (i.uv - 0.5) * i.size_px;
    float r = min(i.params.x, min(half_sz.x, half_sz.y));
    float d = sd_round_box(p, half_sz, r);
    float aa = 1.1;
    float mask = 1.0 - smoothstep(-aa, aa, d);
    if (mask < 0.004) discard;

    float bw = i.params.y;
    float inner = 1.0 - smoothstep(-aa, aa, d + bw);
    float4 col = lerp(i.border, i.color, (bw > 0.01) ? inner : 1.0);
    col.a *= mask;
    return col;
}
