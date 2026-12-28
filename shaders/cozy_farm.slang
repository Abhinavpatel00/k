struct Sprite {
    float2 pos;      // screen pixels, origin top-left (Y down)
    float2 half_ext; // half-width, half-height in pixels
    float4 color;    // linear RGBA fill
    float4 accent;   // linear RGBA outline (or shadow/highlight)
    float  rot;      // radians (CW in Y-down screen space)
    float  round;    // corner radius / thickness param (0..1)
    float  outline;  // outline thickness in pixels (0 = no outline)
    uint   shape;    // low 4 bits: 0..8 shape id; high bits (for shape==8): ASCII code
};

struct FrameUbo {
    float2 resolution;
    float2 shake;
    float  time;
    float  pad0;
    float2 pad1;
};

struct Push {
    Sprite* sprites;
};

[[vk::push_constant]]
ConstantBuffer<Push> pc;

[[vk::binding(0, 1)]]
ConstantBuffer<FrameUbo> u_frame;

struct VSOut {
    float4 pos     : SV_Position;
    float2 uv      : TEXCOORD0;
    float4 color   : TEXCOORD1;
    float4 accent  : TEXCOORD2;
    float2 ext     : TEXCOORD3;
    float2 params  : TEXCOORD4; // x=round, y=outline
    uint   shape   : TEXCOORD5;
};

static const float2 kQuad[6] = {
    float2(-1.0, -1.0),
    float2( 1.0,  1.0),
    float2( 1.0, -1.0),
    float2(-1.0, -1.0),
    float2(-1.0,  1.0),
    float2( 1.0,  1.0)
};

// Compact 5x7 font bitmaps for printable ASCII 32..126.
// Each glyph is 7 rows of 5 bits packed into 2 uints:
//   lo = row0 | (row1<<5) | (row2<<10) | (row3<<15) | (row4<<20) | (row5<<25)
//   hi = row6
// Bit 4 (0x10) is leftmost pixel; bit 0 (0x01) is rightmost pixel.
static const uint2 kFont5x7[95] = {
    // 32 ' '
    uint2(0x00000000u, 0x00u),
    // 33 '!'
    uint2(0x00108421u*0u | (4u)|(4u<<5)|(4u<<10)|(4u<<15)|(4u<<20)|(0u<<25), 4u),
    // 34 '"'
    uint2((10u)|(10u<<5)|(10u<<10), 0u),
    // 35 '#'
    uint2((10u)|(10u<<5)|(31u<<10)|(10u<<15)|(31u<<20)|(10u<<25), 10u),
    // 36 '$'
    uint2((4u)|(15u<<5)|(20u<<10)|(14u<<15)|(5u<<20)|(30u<<25), 4u),
    // 37 '%'
    uint2((24u)|(25u<<5)|(2u<<10)|(4u<<15)|(8u<<20)|(19u<<25), 3u),
    // 38 '&'
    uint2((12u)|(18u<<5)|(20u<<10)|(8u<<15)|(21u<<20)|(18u<<25), 13u),
    // 39 '''
    uint2((4u)|(4u<<5)|(8u<<10), 0u),
    // 40 '('
    uint2((2u)|(4u<<5)|(8u<<10)|(8u<<15)|(8u<<20)|(4u<<25), 2u),
    // 41 ')'
    uint2((8u)|(4u<<5)|(2u<<10)|(2u<<15)|(2u<<20)|(4u<<25), 8u),
    // 42 '*'
    uint2((0u)|(4u<<5)|(21u<<10)|(14u<<15)|(21u<<20)|(4u<<25), 0u),
    // 43 '+'
    uint2((0u)|(4u<<5)|(4u<<10)|(31u<<15)|(4u<<20)|(4u<<25), 0u),
    // 44 ','
    uint2((0u)|(0u<<5)|(0u<<10)|(0u<<15)|(4u<<20)|(4u<<25), 8u),
    // 45 '-'
    uint2((0u)|(0u<<5)|(0u<<10)|(31u<<15), 0u),
    // 46 '.'
    uint2((0u)|(0u<<5)|(0u<<10)|(0u<<15)|(0u<<20)|(12u<<25), 12u),
    // 47 '/'
    uint2((0u)|(1u<<5)|(2u<<10)|(4u<<15)|(8u<<20)|(16u<<25), 0u),
    // 48 '0'
    uint2((14u)|(17u<<5)|(19u<<10)|(21u<<15)|(25u<<20)|(17u<<25), 14u),
    // 49 '1'
    uint2((4u)|(12u<<5)|(4u<<10)|(4u<<15)|(4u<<20)|(4u<<25), 14u),
    // 50 '2'
    uint2((14u)|(17u<<5)|(1u<<10)|(2u<<15)|(4u<<20)|(8u<<25), 31u),
    // 51 '3'
    uint2((31u)|(2u<<5)|(4u<<10)|(2u<<15)|(1u<<20)|(17u<<25), 14u),
    // 52 '4'
    uint2((2u)|(6u<<5)|(10u<<10)|(18u<<15)|(31u<<20)|(2u<<25), 2u),
    // 53 '5'
    uint2((31u)|(16u<<5)|(30u<<10)|(1u<<15)|(1u<<20)|(17u<<25), 14u),
    // 54 '6'
    uint2((6u)|(8u<<5)|(16u<<10)|(30u<<15)|(17u<<20)|(17u<<25), 14u),
    // 55 '7'
    uint2((31u)|(1u<<5)|(2u<<10)|(4u<<15)|(8u<<20)|(8u<<25), 8u),
    // 56 '8'
    uint2((14u)|(17u<<5)|(17u<<10)|(14u<<15)|(17u<<20)|(17u<<25), 14u),
    // 57 '9'
    uint2((14u)|(17u<<5)|(17u<<10)|(15u<<15)|(1u<<20)|(2u<<25), 12u),
    // 58 ':'
    uint2((0u)|(12u<<5)|(12u<<10)|(0u<<15)|(12u<<20)|(12u<<25), 0u),
    // 59 ';'
    uint2((0u)|(4u<<5)|(4u<<10)|(0u<<15)|(4u<<20)|(4u<<25), 8u),
    // 60 '<'
    uint2((2u)|(4u<<5)|(8u<<10)|(16u<<15)|(8u<<20)|(4u<<25), 2u),
    // 61 '='
    uint2((0u)|(0u<<5)|(31u<<10)|(0u<<15)|(31u<<20), 0u),
    // 62 '>'
    uint2((8u)|(4u<<5)|(2u<<10)|(1u<<15)|(2u<<20)|(4u<<25), 8u),
    // 63 '?'
    uint2((14u)|(17u<<5)|(1u<<10)|(2u<<15)|(4u<<20)|(0u<<25), 4u),
    // 64 '@'
    uint2((14u)|(17u<<5)|(23u<<10)|(21u<<15)|(23u<<20)|(16u<<25), 14u),
    // 65 'A'
    uint2((14u)|(17u<<5)|(17u<<10)|(31u<<15)|(17u<<20)|(17u<<25), 17u),
    // 66 'B'
    uint2((30u)|(17u<<5)|(17u<<10)|(30u<<15)|(17u<<20)|(17u<<25), 30u),
    // 67 'C'
    uint2((14u)|(17u<<5)|(16u<<10)|(16u<<15)|(16u<<20)|(17u<<25), 14u),
    // 68 'D'
    uint2((28u)|(18u<<5)|(17u<<10)|(17u<<15)|(17u<<20)|(18u<<25), 28u),
    // 69 'E'
    uint2((31u)|(16u<<5)|(16u<<10)|(30u<<15)|(16u<<20)|(16u<<25), 31u),
    // 70 'F'
    uint2((31u)|(16u<<5)|(16u<<10)|(30u<<15)|(16u<<20)|(16u<<25), 16u),
    // 71 'G'
    uint2((14u)|(17u<<5)|(16u<<10)|(23u<<15)|(17u<<20)|(17u<<25), 15u),
    // 72 'H'
    uint2((17u)|(17u<<5)|(17u<<10)|(31u<<15)|(17u<<20)|(17u<<25), 17u),
    // 73 'I'
    uint2((14u)|(4u<<5)|(4u<<10)|(4u<<15)|(4u<<20)|(4u<<25), 14u),
    // 74 'J'
    uint2((7u)|(2u<<5)|(2u<<10)|(2u<<15)|(18u<<20)|(18u<<25), 12u),
    // 75 'K'
    uint2((17u)|(18u<<5)|(20u<<10)|(24u<<15)|(20u<<20)|(18u<<25), 17u),
    // 76 'L'
    uint2((16u)|(16u<<5)|(16u<<10)|(16u<<15)|(16u<<20)|(16u<<25), 31u),
    // 77 'M'
    uint2((17u)|(27u<<5)|(21u<<10)|(21u<<15)|(17u<<20)|(17u<<25), 17u),
    // 78 'N'
    uint2((17u)|(25u<<5)|(21u<<10)|(19u<<15)|(17u<<20)|(17u<<25), 17u),
    // 79 'O'
    uint2((14u)|(17u<<5)|(17u<<10)|(17u<<15)|(17u<<20)|(17u<<25), 14u),
    // 80 'P'
    uint2((30u)|(17u<<5)|(17u<<10)|(30u<<15)|(16u<<20)|(16u<<25), 16u),
    // 81 'Q'
    uint2((14u)|(17u<<5)|(17u<<10)|(17u<<15)|(21u<<20)|(18u<<25), 13u),
    // 82 'R'
    uint2((30u)|(17u<<5)|(17u<<10)|(30u<<15)|(20u<<20)|(18u<<25), 17u),
    // 83 'S'
    uint2((15u)|(16u<<5)|(16u<<10)|(14u<<15)|(1u<<20)|(1u<<25), 30u),
    // 84 'T'
    uint2((31u)|(4u<<5)|(4u<<10)|(4u<<15)|(4u<<20)|(4u<<25), 4u),
    // 85 'U'
    uint2((17u)|(17u<<5)|(17u<<10)|(17u<<15)|(17u<<20)|(17u<<25), 14u),
    // 86 'V'
    uint2((17u)|(17u<<5)|(17u<<10)|(17u<<15)|(17u<<20)|(10u<<25), 4u),
    // 87 'W'
    uint2((17u)|(17u<<5)|(17u<<10)|(21u<<15)|(21u<<20)|(27u<<25), 17u),
    // 88 'X'
    uint2((17u)|(17u<<5)|(10u<<10)|(4u<<15)|(10u<<20)|(17u<<25), 17u),
    // 89 'Y'
    uint2((17u)|(17u<<5)|(10u<<10)|(4u<<15)|(4u<<20)|(4u<<25), 4u),
    // 90 'Z'
    uint2((31u)|(1u<<5)|(2u<<10)|(4u<<15)|(8u<<20)|(16u<<25), 31u),
    // 91 '['
    uint2((14u)|(8u<<5)|(8u<<10)|(8u<<15)|(8u<<20)|(8u<<25), 14u),
    // 92 '\'
    uint2((0u)|(16u<<5)|(8u<<10)|(4u<<15)|(2u<<20)|(1u<<25), 0u),
    // 93 ']'
    uint2((14u)|(2u<<5)|(2u<<10)|(2u<<15)|(2u<<20)|(2u<<25), 14u),
    // 94 '^'
    uint2((4u)|(10u<<5)|(17u<<10), 0u),
    // 95 '_'
    uint2(0u, 31u),
    // 96 '`'
    uint2((8u)|(4u<<5)|(2u<<10), 0u),
    // 97 'a'
    uint2((0u)|(0u<<5)|(14u<<10)|(1u<<15)|(15u<<20)|(17u<<25), 15u),
    // 98 'b'
    uint2((16u)|(16u<<5)|(22u<<10)|(25u<<15)|(17u<<20)|(17u<<25), 30u),
    // 99 'c'
    uint2((0u)|(0u<<5)|(14u<<10)|(16u<<15)|(16u<<20)|(17u<<25), 14u),
    // 100 'd'
    uint2((1u)|(1u<<5)|(13u<<10)|(19u<<15)|(17u<<20)|(17u<<25), 15u),
    // 101 'e'
    uint2((0u)|(0u<<5)|(14u<<10)|(17u<<15)|(31u<<20)|(16u<<25), 14u),
    // 102 'f'
    uint2((6u)|(9u<<5)|(8u<<10)|(28u<<15)|(8u<<20)|(8u<<25), 8u),
    // 103 'g'
    uint2((0u)|(15u<<5)|(17u<<10)|(17u<<15)|(15u<<20)|(1u<<25), 14u),
    // 104 'h'
    uint2((16u)|(16u<<5)|(22u<<10)|(25u<<15)|(17u<<20)|(17u<<25), 17u),
    // 105 'i'
    uint2((4u)|(0u<<5)|(12u<<10)|(4u<<15)|(4u<<20)|(4u<<25), 14u),
    // 106 'j'
    uint2((2u)|(0u<<5)|(6u<<10)|(2u<<15)|(2u<<20)|(18u<<25), 12u),
    // 107 'k'
    uint2((16u)|(16u<<5)|(18u<<10)|(20u<<15)|(24u<<20)|(20u<<25), 18u),
    // 108 'l'
    uint2((12u)|(4u<<5)|(4u<<10)|(4u<<15)|(4u<<20)|(4u<<25), 14u),
    // 109 'm'
    uint2((0u)|(0u<<5)|(26u<<10)|(21u<<15)|(21u<<20)|(17u<<25), 17u),
    // 110 'n'
    uint2((0u)|(0u<<5)|(22u<<10)|(25u<<15)|(17u<<20)|(17u<<25), 17u),
    // 111 'o'
    uint2((0u)|(0u<<5)|(14u<<10)|(17u<<15)|(17u<<20)|(17u<<25), 14u),
    // 112 'p'
    uint2((0u)|(0u<<5)|(30u<<10)|(17u<<15)|(30u<<20)|(16u<<25), 16u),
    // 113 'q'
    uint2((0u)|(0u<<5)|(13u<<10)|(19u<<15)|(15u<<20)|(1u<<25), 1u),
    // 114 'r'
    uint2((0u)|(0u<<5)|(22u<<10)|(25u<<15)|(16u<<20)|(16u<<25), 16u),
    // 115 's'
    uint2((0u)|(0u<<5)|(14u<<10)|(16u<<15)|(14u<<20)|(1u<<25), 30u),
    // 116 't'
    uint2((8u)|(8u<<5)|(28u<<10)|(8u<<15)|(8u<<20)|(9u<<25), 6u),
    // 117 'u'
    uint2((0u)|(0u<<5)|(17u<<10)|(17u<<15)|(17u<<20)|(19u<<25), 13u),
    // 118 'v'
    uint2((0u)|(0u<<5)|(17u<<10)|(17u<<15)|(17u<<20)|(10u<<25), 4u),
    // 119 'w'
    uint2((0u)|(0u<<5)|(17u<<10)|(17u<<15)|(21u<<20)|(27u<<25), 17u),
    // 120 'x'
    uint2((0u)|(0u<<5)|(17u<<10)|(10u<<15)|(4u<<20)|(10u<<25), 17u),
    // 121 'y'
    uint2((0u)|(0u<<5)|(17u<<10)|(17u<<15)|(15u<<20)|(1u<<25), 14u),
    // 122 'z'
    uint2((0u)|(0u<<5)|(31u<<10)|(2u<<15)|(4u<<20)|(8u<<25), 31u),
    // 123 '{'
    uint2((2u)|(4u<<5)|(4u<<10)|(8u<<15)|(4u<<20)|(4u<<25), 2u),
    // 124 '|'
    uint2((4u)|(4u<<5)|(4u<<10)|(4u<<15)|(4u<<20)|(4u<<25), 4u),
    // 125 '}'
    uint2((8u)|(4u<<5)|(4u<<10)|(2u<<15)|(4u<<20)|(4u<<25), 8u),
    // 126 '~'
    uint2((0u)|(8u<<5)|(21u<<10)|(2u<<15), 0u),
};

float sample_glyph(uint ch, float2 uv_norm) {
    if (ch < 32u || ch > 126u) return 0.0;
    uint2 g = kFont5x7[ch - 32u];
    float gx = uv_norm.x * 5.0;
    float gy = uv_norm.y * 7.0;
    int ix = int(floor(gx));
    int iy = int(floor(gy));
    if (ix < 0 || ix >= 5 || iy < 0 || iy >= 7) return 0.0;
    uint row = (iy < 6) ? ((g.x >> uint(iy * 5)) & 31u) : (g.y & 31u);
    uint bit = (row >> uint(4 - ix)) & 1u;
    if (bit == 0u) return 0.0;
    // Slight cozy rounding per font dot so text feels storybook-soft.
    float2 cell = frac(float2(gx, gy)) - 0.5;
    float d = length(max(abs(cell) - 0.30, 0.0)) - 0.24;
    return 1.0 - smoothstep(-0.10, 0.14, d);
}

[shader("vertex")]
VSOut vertMain(uint vid : SV_VertexID) {
    uint idx    = vid / 6u;
    uint corner = vid % 6u;
    Sprite s    = pc.sprites[idx];

    float2 pad_ext = s.half_ext + float2(2.0, 2.0);
    float2 local   = kQuad[corner];
    float2 sized   = local * pad_ext;
    float c  = cos(s.rot);
    float sn = sin(s.rot);
    float2 rotated = float2(sized.x * c - sized.y * sn,
                            sized.x * sn + sized.y * c);

    float2 px  = s.pos + u_frame.shake + rotated;
    float2 ndc = (px / u_frame.resolution) * 2.0 - 1.0;
    ndc.y = -ndc.y; // mu_vk uses -Y viewport

    VSOut o;
    o.pos    = float4(ndc, 0.0, 1.0);
    o.uv     = sized;
    o.color  = s.color;
    o.accent = s.accent;
    o.ext    = max(s.half_ext, float2(0.5, 0.5));
    o.params = float2(s.round, s.outline);
    o.shape  = s.shape;
    return o;
}

float sd_round_box(float2 p, float2 b, float r) {
    float2 q = abs(p) - b + float2(r, r);
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}

float sd_ellipse_approx(float2 p, float2 ab) {
    float2 q = p / ab;
    float d = length(q) - 1.0;
    return d * min(ab.x, ab.y);
}

float sd_heart_norm(float2 p) {
    p.x = abs(p.x);
    if (p.y + p.x > 1.0) {
        return sqrt(dot(p - float2(0.25, 0.75), p - float2(0.25, 0.75))) - 0.35355339;
    }
    float2 a = p - float2(0.0, 1.0);
    float m = 0.5 * max(p.x + p.y, 0.0);
    float2 b = p - float2(m, m);
    return sqrt(min(dot(a, a), dot(b, b))) * sign(p.x - p.y);
}

float sd_tri_iso(float2 p, float2 q) {
    p.x = abs(p.x);
    float2 a = p - q * clamp(dot(p, q) / dot(q, q), 0.0, 1.0);
    float2 b = p - q * float2(clamp(p.x / q.x, 0.0, 1.0), 1.0);
    float s = -sign(q.y);
    float2 d = min(float2(dot(a, a), s * (p.x * q.y - p.y * q.x)),
                   float2(dot(b, b), s * (p.y - q.y)));
    return -sqrt(d.x) * sign(d.y);
}

float sd_vesica_leaf(float2 p, float r, float d) {
    p = abs(p);
    float b = sqrt(max(r * r - d * d, 0.0));
    return ((p.y - b) * d > p.x * b)
        ? length(p - float2(0.0, b))
        : length(p - float2(-d, 0.0)) - r;
}

[shader("fragment")]
float4 fragMain(VSOut input) : SV_Target {
    float2 p       = input.uv;
    float2 p_up    = float2(p.x, -p.y);
    float2 ext     = input.ext;
    float  min_e   = min(ext.x, ext.y);
    float  rnd     = clamp(input.params.x, 0.0, 1.0);
    float  out_px  = max(input.params.y, 0.0);
    uint   shape   = input.shape & 0xFu;

    if (shape == 8u) {
        // Razor-sharp embedded 5x7 rounded ASCII glyph.
        uint ch = input.shape >> 4u;
        float2 uv01 = (p + ext) / (ext * 2.0);
        float fg = sample_glyph(ch, uv01);
        float sh = 0.0;
        if (input.accent.a > 0.001 && out_px > 0.01) {
            float2 soff = float2(out_px, out_px) / (ext * 2.0);
            sh = sample_glyph(ch, uv01 - soff) * input.accent.a;
        }
        float a = max(fg * input.color.a, sh);
        if (a <= 0.004) discard;
        float3 col = lerp(input.accent.rgb, input.color.rgb, clamp(fg * input.color.a / max(a, 0.001), 0.0, 1.0));
        return float4(col, a);
    }

    if (shape == 7u) {
        float2 q = p / ext;
        float d = length(q);
        float soft = max(0.05, rnd);
        float g = smoothstep(1.0, 1.0 - soft, d);
        g = pow(max(g, 0.0), 1.65);
        float a = g * input.color.a;
        if (a <= 0.002) discard;
        return float4(input.color.rgb, a);
    }

    float dist = 0.0;
    if (shape == 0u) {
        float r = rnd * min_e;
        dist = sd_round_box(p, ext, r);
    } else if (shape == 1u) {
        dist = sd_ellipse_approx(p, ext);
    } else if (shape == 2u) {
        float thick = max(1.0, rnd * min_e);
        float outer = sd_ellipse_approx(p, ext);
        dist = abs(outer + thick * 0.5) - thick * 0.5;
    } else if (shape == 3u) {
        float2 q = (p_up / max(min_e, 1.0)) * 0.68;
        q.y += 0.52;
        dist = sd_heart_norm(q) * (min_e / 0.68);
    } else if (shape == 4u) {
        float2 q = p_up / max(min_e, 1.0);
        float2 aq = abs(q);
        float rad = max(0.25, 0.85 - rnd * 0.3);
        float k = smoothstep(0.0, 1.0, 1.0 - min(aq.x, aq.y));
        float d = length(aq) * (1.0 + k * 0.15) - rad;
        float cross_d = pow(aq.x, 0.62) + pow(aq.y, 0.62) - 0.92;
        dist = (rnd > 0.5) ? (cross_d * 0.75 * min_e) : (min(cross_d * 0.72, d * 0.95) * min_e);
    } else if (shape == 5u) {
        float r = rnd * min_e * 0.35;
        float2 q = float2(ext.x - r, -(ext.y - r) * 2.0);
        float2 tp = float2(p_up.x, p_up.y - (ext.y - r));
        dist = sd_tri_iso(tp, q) - r;
    } else {
        float r = ext.x * 1.45;
        float d = ext.x * 0.55;
        float scale = ext.y / max(sqrt(max(r * r - d * d, 0.01)), 0.01);
        float2 lp = float2(p_up.x, p_up.y / max(scale, 0.25));
        dist = sd_vesica_leaf(lp, r, d) * min(scale, 1.0);
    }

    float aa = max(0.75, fwidth(dist) * 0.9);
    float outer_cov = 1.0 - smoothstep(-aa * 0.5, aa * 0.5, dist);
    if (outer_cov <= 0.002) discard;

    float3 col = input.color.rgb;
    float  alp = input.color.a;

    if (out_px > 0.05 && input.accent.a > 0.001) {
        float inner_cov = 1.0 - smoothstep(-out_px - aa * 0.5, -out_px + aa * 0.5, dist);
        col = lerp(input.accent.rgb, input.color.rgb, inner_cov);
        alp = lerp(input.accent.a, input.color.a, inner_cov);
    }

    alp *= outer_cov;
    if (alp <= 0.002) discard;
    return float4(col, alp);
}
