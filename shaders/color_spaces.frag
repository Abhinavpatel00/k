#version 460

/*
 * color_spaces.frag -- 2D slices through sRGB / Linear sRGB / HSV / HSL /
 * OKLab / OKLCH / CIELAB / CIELCH.
 *
 * The swapchain is B8G8R8A8_SRGB, so this shader outputs LINEAR RGB and the
 * hardware applies the sRGB OETF. Out-of-gamut pixels (outside the sRGB cube)
 * are muted and hatched so the gamut boundary is visible.
 */

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_col;

layout(set = 1, binding = 0, std140) uniform FrameUbo {
    vec4 meta;       /* x = space, y = xAxis, z = yAxis, w = sliceAxis */
    vec4 values;     /* x = xNatural, y = yNatural, z = sliceNatural, w = time */
    vec2 resolution;
    vec2 pad;
} u_frame;

/* ----------------------------------------------------------------------- */
/* sRGB transfer                                                           */
/* ----------------------------------------------------------------------- */

vec3 srgb_to_linear(vec3 c) {
    vec3 lo = c / 12.92;
    vec3 hi = pow((c + 0.055) / 1.055, vec3(2.4));
    return mix(hi, lo, vec3(lessThanEqual(c, vec3(0.04045))));
}

vec3 linear_to_srgb(vec3 c) {
    vec3 lo = c * 12.92;
    vec3 hi = 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055;
    return mix(hi, lo, vec3(lessThanEqual(c, vec3(0.0031308))));
}

/* ----------------------------------------------------------------------- */
/* HSV / HSL: h in 0..1, s/v/l in 0..1                                     */
/* ----------------------------------------------------------------------- */

vec3 hue_sector(float h, float c, float x, float m) {
    vec3 rgb;
    if (h < 1.0)      rgb = vec3(c, x, 0.0);
    else if (h < 2.0) rgb = vec3(x, c, 0.0);
    else if (h < 3.0) rgb = vec3(0.0, c, x);
    else if (h < 4.0) rgb = vec3(0.0, x, c);
    else if (h < 5.0) rgb = vec3(x, 0.0, c);
    else              rgb = vec3(c, 0.0, x);
    return rgb + m;
}

vec3 hsv_to_linear(vec3 c) {
    float h = fract(c.x) * 6.0;
    float s = c.y, v = c.z;
    float chroma = v * s;
    float x = chroma * (1.0 - abs(mod(h, 2.0) - 1.0));
    return srgb_to_linear(hue_sector(h, chroma, x, v - chroma));
}

vec3 hsl_to_linear(vec3 c) {
    float h = fract(c.x) * 6.0;
    float s = c.y, l = c.z;
    float chroma = (1.0 - abs(2.0 * l - 1.0)) * s;
    float x = chroma * (1.0 - abs(mod(h, 2.0) - 1.0));
    return srgb_to_linear(hue_sector(h, chroma, x, l - chroma * 0.5));
}

/* ----------------------------------------------------------------------- */
/* OKLab / OKLCH: L 0..1, a/b natural, C natural, H degrees                */
/* ----------------------------------------------------------------------- */

vec3 oklab_to_linear(vec3 c) {
    float l_ = c.x + 0.3963377774 * c.y + 0.2158037573 * c.z;
    float m_ = c.x - 0.1055613458 * c.y - 0.0638541728 * c.z;
    float s_ = c.x - 0.0894841775 * c.y - 1.2914855480 * c.z;
    float l = l_ * l_ * l_;
    float m = m_ * m_ * m_;
    float s = s_ * s_ * s_;
    return vec3(
         4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s,
        -1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s,
        -0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * s);
}

vec3 oklch_to_linear(vec3 c) {
    float rad = radians(c.z);
    return oklab_to_linear(vec3(c.x, c.y * cos(rad), c.y * sin(rad)));
}

/* ----------------------------------------------------------------------- */
/* XYZ (D65) / CIELAB / CIELCH: L 0..100, a/b natural, C natural, H deg    */
/* ----------------------------------------------------------------------- */

float lab_f_inv(float t) {
    float d = 6.0 / 29.0;
    return t > d ? t * t * t : 3.0 * d * d * (t - 4.0 / 29.0);
}

vec3 xyz_to_linear(vec3 c) {
    return vec3(
         3.2404542 * c.x - 1.5371385 * c.y - 0.4985314 * c.z,
        -0.9692660 * c.x + 1.8760108 * c.y + 0.0415560 * c.z,
         0.0556434 * c.x - 0.2040259 * c.y + 1.0572252 * c.z);
}

vec3 lab_to_linear(vec3 c) {
    float fy = (c.x + 16.0) / 116.0;
    float fx = fy + c.y / 500.0;
    float fz = fy - c.z / 200.0;
    vec3 xyz = vec3(0.95047 * lab_f_inv(fx), lab_f_inv(fy), 1.08883 * lab_f_inv(fz));
    return xyz_to_linear(xyz);
}

vec3 lch_to_linear(vec3 c) {
    float rad = radians(c.z);
    return lab_to_linear(vec3(c.x, c.y * cos(rad), c.y * sin(rad)));
}

/* ----------------------------------------------------------------------- */
/* Space dispatch + slice assembly                                         */
/* ----------------------------------------------------------------------- */

vec3 space_to_linear(int space, vec3 c) {
    if (space == 0) return srgb_to_linear(clamp(c, 0.0, 1.0));
    if (space == 1) return c;
    if (space == 2) return hsv_to_linear(c);
    if (space == 3) return hsl_to_linear(c);
    if (space == 4) return oklab_to_linear(c);
    if (space == 5) return oklch_to_linear(c);
    if (space == 6) return lab_to_linear(c);
    return lch_to_linear(c);
}

void main() {
    int space = int(u_frame.meta.x + 0.5);
    int ax    = int(u_frame.meta.y + 0.5);
    int ay    = int(u_frame.meta.z + 0.5);
    int as    = int(u_frame.meta.w + 0.5);

    /* Every space has three normalized coordinates in 0..1. The host picks
     * which two are x/y and passes the third (the slice) in values.z.
     * mu_vk uses a -Y viewport, so v_uv.y is already 0 at the bottom. */
    vec2 uv = v_uv;
    vec3 n = vec3(0.0);
    n[ax] = uv.x;
    n[ay] = uv.y;
    n[as] = u_frame.values.z;

    /* Decode normalized coordinates to natural units. */
    vec3 c;
    if (space <= 3) {
        c = n; /* sRGB, Linear sRGB, HSV, HSL are already normalized */
    } else if (space == 4) {
        c = vec3(n.x, mix(-0.4, 0.4, n.y), mix(-0.4, 0.4, n.z));
    } else if (space == 5) {
        c = vec3(n.x, n.y * 0.4, n.z * 360.0);
    } else if (space == 6) {
        c = vec3(n.x * 100.0, mix(-128.0, 128.0, n.y), mix(-128.0, 128.0, n.z));
    } else {
        c = vec3(n.x * 100.0, n.y * 150.0, n.z * 360.0);
    }

    vec3 lin = space_to_linear(space, c);
    bool in_gamut = all(greaterThanEqual(lin, vec3(-0.0005))) &&
                    all(lessThanEqual(lin, vec3(1.0005)));

    /* Output linear RGB: the SRGB swapchain attachment applies the OETF. */
    vec3 out_lin = clamp(lin, 0.0, 1.0);
    if (!in_gamut) {
        /* Mute + hatch the clipped color in display space, then go back to linear. */
        vec3 enc = linear_to_srgb(out_lin);
        float lum = dot(enc, vec3(0.2126, 0.7152, 0.0722));
        enc = mix(vec3(lum), enc, 0.3) * 0.55 + 0.04;
        if (fract((gl_FragCoord.x + gl_FragCoord.y) / 10.0) < 0.23) enc *= 0.8;
        out_lin = srgb_to_linear(clamp(enc, 0.0, 1.0));
    }

    o_col = vec4(out_lin, 1.0);
}
