// rat_shadow.slang -- Depth-only vertex shader for zero-warning reverse-Z shadow maps.

struct RatVertex {
    float4 pos_u;
    float4 nrm_v;
    float4 col_flags;
};

struct RatInstance {
    float4 c0, c1, c2, c3;
    float4 tint;
    float4 extra;
};

struct FrameUbo {
    float4 vp0, vp1, vp2, vp3;
    float4 lvp0, lvp1, lvp2, lvp3;
    float4 cam_pos;
    float4 sun_dir;
    float4 resolution;
    float4 shadow_info;
};

float4 mul_col(float4 c0, float4 c1, float4 c2, float4 c3, float4 v) {
    return c0 * v.x + c1 * v.y + c2 * v.z + c3 * v.w;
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

[shader("vertex")]
float4 vertMain(uint vid : SV_VertexID, uint iid : SV_InstanceID) : SV_Position {
    uint idx         = pc.indices[pc.base_index + vid];
    RatVertex v      = pc.verts[idx];
    RatInstance inst = pc.instances[iid];
    float4 wp        = mul_col(inst.c0, inst.c1, inst.c2, inst.c3, float4(v.pos_u.xyz, 1.0));
    return mul_col(u_frame.vp0, u_frame.vp1, u_frame.vp2, u_frame.vp3, wp);
}
