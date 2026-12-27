#version 450
#extension GL_GOOGLE_include_directive : enable
#include "../shaders/mu_vk_mobile_common.glsl"

layout(input_attachment_index = 0, set = MU_SET_MATERIAL, binding = MU_BIND_MAT_INPUT0)
    uniform subpassInput u_scene_col;

layout(push_constant) uniform PC {
    vec4 scale;
} pc;

layout(location = 0) out vec4 o_color;

void main() {
    vec4 c = subpassLoad(u_scene_col);
    o_color = clamp(c * pc.scale, 0.0, 1.0);
}
