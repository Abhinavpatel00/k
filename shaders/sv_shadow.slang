// Sunbeam Vale — directional shadow map depth pass (reverse-Z, BDA pulled geometry)

struct Vertex {
    float3 pos;
    float3 normal;
    float2 uv;
    float4 color;
};

struct Instance {
    float4x4 model;
    float4   tint;     // rgb tint, a = tint mode (0=multiply, 1=replace top/coat white)
    float4   meta;     // x = emissive boost, y = is_water, z = wind_sway, w = pad
};

struct FrameUbo {
    float4x4 view_proj;
    float4x4 light_vp;
    float4   sun_dir_time;    // xyz = direction TO sun, w = elapsed time
    float4   sun_color_dusk;  // rgb = sun radiance, w = dusk factor (0=day, 1=evening)
    float4   sky_top_shadow;  // rgb = zenith sky, w = shadow srv slot (as float/asuint)
    float4   sky_hor_samp;    // rgb = horizon haze, w = shadow sampler slot
    float4   cam_pos_pad;     // xyz = camera world pos
};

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

[shader("vertex")]
float4 vertexMain(uint vid : SV_VertexID, uint iid : SV_InstanceID) : SV_Position {
    uint* indices = (uint*)pc.idx_addr;
    Vertex* verts = (Vertex*)pc.vert_addr;
    Instance* insts = (Instance*)pc.inst_addr;

    uint idx = indices[pc.first_index + vid] + pc.vertex_offset;
    Vertex v = verts[idx];
    Instance inst = insts[iid];

    float4 wp = mul(inst.model, float4(v.pos, 1.0));
    if (inst.meta.z > 0.0) {
        float t = g_frame.sun_dir_time.w;
        float h = max(v.pos.y - 0.5, 0.0);
        wp.x += sin(t * 1.4 + wp.x * 0.35 + wp.z * 0.25) * 0.06 * h * inst.meta.z;
    }
    return mul(g_frame.light_vp, wp);
}
