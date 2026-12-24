#version 450
#extension GL_GOOGLE_include_directive : enable
#include "../shaders/mu_vk_mobile_common.glsl"

layout(location = 0) out vec2 v_uv;

void main() {
    vec2 pos = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    v_uv = pos;
    gl_Position = vec4(pos * 2.0 - 1.0, 0.0, 1.0);
}
