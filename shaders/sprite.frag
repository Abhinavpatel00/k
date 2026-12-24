#version 460

layout(location = 0) in vec2      v_uv;
layout(location = 1) in vec4      v_color;
layout(location = 2) flat in uint v_shape;
layout(location = 3) in vec2      v_ext;

layout(location = 0) out vec4 o_col;

float sd_triangle(vec2 p, vec2 a, vec2 b, vec2 c) {
    vec2 e0 = b - a, e1 = c - b, e2 = a - c;
    vec2 v0 = p - a, v1 = p - b, v2 = p - c;
    vec2 pq0 = v0 - e0 * clamp(dot(v0, e0) / dot(e0, e0), 0.0, 1.0);
    vec2 pq1 = v1 - e1 * clamp(dot(v1, e1) / dot(e1, e1), 0.0, 1.0);
    vec2 pq2 = v2 - e2 * clamp(dot(v2, e2) / dot(e2, e2), 0.0, 1.0);
    float s = sign(e0.x * e2.y - e0.y * e2.x);
    vec2 d = min(min(vec2(dot(pq0, pq0), s * (v0.x * e0.y - v0.y * e0.x)),
                     vec2(dot(pq1, pq1), s * (v1.x * e1.y - v1.y * e1.x))),
                     vec2(dot(pq2, pq2), s * (v2.x * e2.y - v2.y * e2.x)));
    return -sqrt(d.x) * sign(d.y);
}

void main() {
    float alpha = 1.0;
    vec3 col = v_color.rgb;

    if (v_shape == 0u) {
        /* Soft glowing disc / star / spark. */
        float d = length(v_uv);
        alpha = smoothstep(1.0, 0.25, d);
        col += vec3(0.4) * smoothstep(0.45, 0.0, d);
    } else if (v_shape == 1u) {
        /* Player chevron ship pointing +X in local space. */
        float d_hull = sd_triangle(v_uv, vec2(0.95, 0.0), vec2(-0.75, -0.78), vec2(-0.75, 0.78));
        float d_cut  = sd_triangle(v_uv, vec2(-0.2, 0.0), vec2(-0.85, -0.45), vec2(-0.85, 0.45));
        float d = max(d_hull, -d_cut);
        float glow = exp(-max(d, 0.0) * 6.0) * 0.45;
        float body = smoothstep(0.06, -0.04, d);
        float core = smoothstep(-0.08, -0.35, d);
        col = col * (body + glow) + vec3(0.6, 0.95, 1.0) * core * 0.6;
        alpha = clamp(body + glow, 0.0, 1.0);
    } else if (v_shape == 2u) {
        /* Enemy faceted diamond / drone with pulsing core. */
        vec2 ap = abs(v_uv);
        float d = (ap.x + ap.y) - 0.85;
        float body = smoothstep(0.07, -0.04, d);
        float rim  = smoothstep(0.18, 0.0, abs(d + 0.08));
        float glow = exp(-max(d, 0.0) * 5.0) * 0.4;
        col = col * (body * 0.75 + glow) + vec3(1.0, 0.85, 0.6) * rim * 0.5;
        alpha = clamp(body + glow, 0.0, 1.0);
    } else if (v_shape == 3u) {
        /* Glowing capsule laser bolt along +X. */
        vec2 p = vec2(max(abs(v_uv.x) - 0.45, 0.0), v_uv.y * 1.4);
        float d = length(p);
        float body = smoothstep(0.75, 0.15, d);
        float core = smoothstep(0.35, 0.0, d);
        col = col * body + vec3(1.0) * core * 0.8;
        alpha = body;
    } else {
        /* Rounded HUD rect. */
        vec2 p = abs(v_uv) - vec2(0.85, 0.85);
        float d = length(max(p, 0.0)) + min(max(p.x, p.y), 0.0);
        alpha = smoothstep(0.12, 0.0, d);
    }

    alpha *= v_color.a;
    if (alpha <= 0.005) discard;
    o_col = vec4(col, alpha);
}
