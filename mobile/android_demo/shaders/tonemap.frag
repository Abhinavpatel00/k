#version 450
#extension GL_GOOGLE_include_directive : enable
#include "../shaders/mu_vk_mobile_common.glsl"

layout(input_attachment_index = 0, set = MU_SET_MATERIAL, binding = MU_BIND_MAT_INPUT0)
    uniform subpassInput u_scene_col;

layout(push_constant) uniform PC {
    vec4 params; /* x = exposure, y = time, z = vignette, w = unused */
} pc;

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;

void main() {
    vec3 c = subpassLoad(u_scene_col).rgb * pc.params.x;
    /* Mild ACES-ish filmic curve */
    c = (c * (2.51 * c + 0.03)) / (c * (2.43 * c + 0.59) + 0.14);
    /* Subtle radial vignette */
    vec2 d = v_uv - 0.5;
    float vig = 1.0 - dot(d, d) * pc.params.z;
    o_color = vec4(clamp(c * vig, 0.0, 1.0), 1.0);
}
