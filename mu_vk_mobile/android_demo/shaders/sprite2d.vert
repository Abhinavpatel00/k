#version 450
#extension GL_GOOGLE_include_directive : enable
#include "../shaders/mu_vk_mobile_common.glsl"

layout(set = MU_SET_FRAME, binding = MU_BIND_FRAME_UBO) uniform FrameUBO {
    mat4 vp;        /* ortho * pre_rotate_mat4 */
    vec4 params;    /* x = time, y = aspect, zw = resolution */
} u_frame;

layout(location = 0) in vec2 a_pos;
layout(location = 1) in vec2 a_uv;
layout(location = 2) in vec4 a_col;

layout(location = 0) out vec2 v_uv;
layout(location = 1) out vec4 v_col;

void main() {
    v_uv = a_uv;
    v_col = a_col;
    gl_Position = u_frame.vp * vec4(a_pos, 0.0, 1.0);
}
