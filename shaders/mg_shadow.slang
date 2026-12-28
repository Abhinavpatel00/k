// Mossglade — Reverse-Z shadow depth pass with gentle breeze sway

struct Vertex {
    float3 pos;
    float3 normal;
    float2 uv;      // x = material tag / height-above-ground, y = baked AO (0..1)
    float4 color;   // rgb = linear base color, a = special flag (0=solid, 1=water, 2=grass/foliage, 3=stone, 4=roof, 5=plaster)
};

struct Instance {
    float4x4 model;
    float4   tint;  // rgb = color tint, a = flag override (<0 keep vertex alpha, >=0 override)
    float4   meta;  // x = emissive mul, y = ground_y, z = wind sway, w = ghost/fade (0=solid, >0 ghost)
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

    float3 lp = v.pos;
    float4 wp4 = mul(inst.model, float4(lp, 1.0));
    float3 wp = wp4.xyz;

    float t = g_frame.sun_dir_time.w;
    if (inst.meta.z > 0.0) {
        float h = max(lp.y - 0.15, 0.0);
        wp.x += sin(t * 1.35 + wp.x * 0.42 + wp.z * 0.28) * 0.055 * h * inst.meta.z;
        wp.z += cos(t * 1.10 + wp.z * 0.37 + wp.x * 0.19) * 0.032 * h * inst.meta.z;
    }

    return mul(g_frame.light_vp, float4(wp, 1.0));
}

[shader("fragment")]
void fragmentMain() {}
