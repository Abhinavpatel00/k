#version 450
#extension GL_GOOGLE_include_directive : enable
#include "../shaders/mu_vk_mobile_common.glsl"

layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_col;

layout(location = 0) out vec4 o_color;

void main() {
    /* Soft rounded-corner SDF card with crisp glowing rim */
    vec2 p = v_uv * 2.0 - 1.0;
    vec2 q = abs(p) - vec2(0.72);
    float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - 0.22;
    float alpha = 1.0 - smoothstep(-0.04, 0.04, d);
    float glow = exp(-abs(d) * 9.0) * 0.45;
    o_color = vec4(v_col.rgb * (0.85 + glow), v_col.a * alpha);
}
