struct Vertex {
    float2 pos;
    float2 pad;
    float4 color;
};

struct Push {
    Vertex* verts;
};

struct FrameUbo {
    float2 offset;
    float time;
    float pad;
};

[[vk::push_constant]]
ConstantBuffer<Push> pc;

[[vk::binding(0, 1)]]
ConstantBuffer<FrameUbo> u_frame;

[shader("vertex")]
float4 vertMain(uint vid : SV_VertexID, out float4 col : COLOR) : SV_Position {
    Vertex v = pc.verts[vid];
    float t =u_frame.time/66;
    float2 move = float2(t*sin(22.4),t*cos(22.2))+ u_frame.offset;
 col = v.color;
return float4(v.pos+move, 0.0, 1.0);
}

[shader("fragment")]
float4 fragMain(float4 col : COLOR) : SV_Target {
    return col;
}
