#version 460
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_scalar_block_layout : require
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require

struct Sprite {
    vec2  pos;      /* screen pixels, origin top-left */
    vec2  half_ext; /* half-width, half-height in pixels */
    vec4  color;    /* RGBA linear */
    float rot;      /* radians */
    uint  shape;    /* 0=disc, 1=ship, 2=enemy, 3=laser, 4=rect */
    vec2  pad;
};

layout(buffer_reference, scalar) readonly buffer SpriteBuf {
    Sprite items[];
};

layout(set = 1, binding = 0, std140) uniform FrameUbo {
    vec2  resolution;
    vec2  shake;
    float time;
    float pad0;
    vec2  pad1;
} u_frame;

layout(push_constant, scalar) uniform Push {
    uint64_t sprites_addr;
} pc;

layout(location = 0) out vec2      v_uv;
layout(location = 1) out vec4      v_color;
layout(location = 2) flat out uint v_shape;
layout(location = 3) out vec2      v_ext;

const vec2 kQuad[6] = vec2[](
    vec2(-1.0, -1.0),
    vec2( 1.0,  1.0),
    vec2( 1.0, -1.0),
    vec2(-1.0, -1.0),
    vec2(-1.0,  1.0),
    vec2( 1.0,  1.0)
);

void main() {
    uint idx    = uint(gl_VertexIndex) / 6u;
    uint corner = uint(gl_VertexIndex) % 6u;
    Sprite s    = SpriteBuf(pc.sprites_addr).items[idx];

    vec2 local = kQuad[corner];
    vec2 sized = local * s.half_ext;
    float c = cos(s.rot);
    float sn = sin(s.rot);
    vec2 rotated = vec2(sized.x * c - sized.y * sn,
                        sized.x * sn + sized.y * c);

    /* Convert pixel coordinates (Y-down) to Y-up NDC (matches mu_vk -Y viewport). */
    vec2 px = s.pos + u_frame.shake + rotated;
    vec2 ndc = (px / u_frame.resolution) * 2.0 - 1.0;
    ndc.y = -ndc.y;

    gl_Position = vec4(ndc, 0.0, 1.0);
    v_uv        = local;
    v_color     = s.color;
    v_shape     = s.shape;
    v_ext       = s.half_ext;
}
