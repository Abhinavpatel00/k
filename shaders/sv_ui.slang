// Sunbeam Vale — 2D SDF rounded-rect HUD quad shader (BDA instanced)

struct UiQuad {
    float4 rect;    // x, y, w, h in pixels (top-left origin)
    float4 color;   // rgba linear
    float4 border;  // rgba border
    float4 params;  // x = radius px, y = border width px, z = screen w, w = screen h
};

struct Push {
    uint64_t quads_addr;
    uint32_t pad0;
    uint32_t pad1;
};

[[vk::push_constant]] Push pc;

struct VsOut {
    float4 pos    : SV_Position;
    float2 local  : TEXCOORD0;
    float2 half_s : TEXCOORD1;
    float4 color  : TEXCOORD2;
    float4 border : TEXCOORD3;
    float2 rb     : TEXCOORD4;
};

[shader("vertex")]
VsOut vertexMain(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    UiQuad* quads = (UiQuad*)pc.quads_addr;
    UiQuad q = quads[iid];

    static const float2 kCorners[6] = {
        float2(0.0, 0.0), float2(1.0, 0.0), float2(1.0, 1.0),
        float2(0.0, 0.0), float2(1.0, 1.0), float2(0.0, 1.0)
    };
    float2 c = kCorners[vid];
    float2 px = q.rect.xy + c * q.rect.zw;
    float2 ndc;
    ndc.x = (px.x / max(q.params.z, 1.0)) * 2.0 - 1.0;
    ndc.y = 1.0 - (px.y / max(q.params.w, 1.0)) * 2.0;

    VsOut o;
    o.pos = float4(ndc, 0.5, 1.0);
    o.half_s = q.rect.zw * 0.5;
    o.local = (c - 0.5) * q.rect.zw;
    o.color = q.color;
    o.border = q.border;
    o.rb = q.params.xy;
    return o;
}

[shader("fragment")]
float4 fragmentMain(VsOut i) : SV_Target0 {
    float r = min(i.rb.x, min(i.half_s.x, i.half_s.y));
    float2 dvec = abs(i.local) - (i.half_s - r);
    float d = length(max(dvec, 0.0)) + min(max(dvec.x, dvec.y), 0.0) - r;

    float alpha = 1.0 - smoothstep(-0.75, 0.75, d);
    if (alpha <= 0.002) discard;

    float bw = i.rb.y;
    float border_mask = (bw > 0.0) ? smoothstep(-bw - 0.75, -bw + 0.75, d) : 0.0;
    float4 col = lerp(i.color, i.border, border_mask * i.border.a);
    return float4(col.rgb, col.a * alpha);
}
