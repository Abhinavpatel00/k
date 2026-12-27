#version 450
#extension GL_GOOGLE_include_directive : enable
#include "../shaders/mu_vk_mobile_common.glsl"

layout(set = MU_SET_FRAME, binding = MU_BIND_FRAME_UBO) uniform FrameUBO {
    vec4 base_color;
} u_frame;

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;

void main() {
    o_color = u_frame.base_color;
}
