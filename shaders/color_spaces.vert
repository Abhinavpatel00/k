#version 460

/* Fullscreen triangle: 3 pulled vertices, no vertex buffer. */
layout(location = 0) out vec2 v_uv;

void main() {
    vec2 pos = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2)); /* (0,0) (2,0) (0,2) */
    v_uv = pos;
    gl_Position = vec4(pos * 2.0 - 1.0, 0.0, 1.0);
}
