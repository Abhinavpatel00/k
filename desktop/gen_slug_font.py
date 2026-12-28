#!/usr/bin/env python3
"""
Generate mu_slug_font.h: bold, rounded comic-style quadratic-Bezier vector font
for the mu_vk GPU Slug text engine.

Zero external dependencies (pure Python stdlib).
Every glyph is constructed from chunky rounded capsules (straight sides +
quadratic rounded end-caps) with strictly CCW winding, so overlapping strokes
fuse cleanly under Slug nonzero winding with zero holes or seam artifacts.
"""

import math
import os
import sys

# Stroke radius in em units (em height = 1.0, baseline = 0.0, top = 1.0).
# Diameter = 2*R = 0.19 -> plump, crisp comic-book weight.
R = 0.095


def capsule_ccw(a, b, r=R):
    """Expand segment A->B into a closed CCW loop of quadratic Beziers (p0,p1,p2)."""
    ax, ay = a
    bx, by = b
    dx, dy = bx - ax, by - ay
    length = math.hypot(dx, dy)
    if length < 1e-5:
        # Degenerate segment -> plump rounded dot (4 CCW quadratic arcs).
        p0 = (ax + r, ay)
        p1 = (ax, ay + r)
        p2 = (ax - r, ay)
        p3 = (ax, ay - r)
        return [
            (p0, (ax + r, ay + r), p1),
            (p1, (ax - r, ay + r), p2),
            (p2, (ax - r, ay - r), p3),
            (p3, (ax + r, ay - r), p0),
        ]

    tx, ty = dx / length, dy / length
    nx, ny = -ty, tx  # left normal (CCW 90 deg from tangent)

    # 4 join points along the straight sides + 2 cap apexes
    a_right = (ax - nx * r, ay - ny * r)
    b_right = (bx - nx * r, by - ny * r)
    b_tip   = (bx + tx * r, by + ty * r)
    b_left  = (bx + nx * r, by + ny * r)
    a_left  = (ax + nx * r, ay + ny * r)
    a_tip   = (ax - tx * r, ay - ty * r)

    # Corner control points (k=1.0 -> exact endpoint tangent match, plump round caps)
    b_c1 = (bx + (tx - nx) * r, by + (ty - ny) * r)
    b_c2 = (bx + (tx + nx) * r, by + (ty + ny) * r)
    a_c1 = (ax + (-tx + nx) * r, ay + (-ty + ny) * r)
    a_c2 = (ax + (-tx - nx) * r, ay + (-ty - ny) * r)

    def mid(p, q):
        return ((p[0] + q[0]) * 0.5, (p[1] + q[1]) * 0.5)

    return [
        (a_right, mid(a_right, b_right), b_right),
        (b_right, b_c1, b_tip),
        (b_tip,   b_c2, b_left),
        (b_left,  mid(b_left, a_left), a_left),
        (a_left,  a_c1, a_tip),
        (a_tip,   a_c2, a_right),
    ]


def poly_capsules(pts, r=R, closed=False):
    """Connect a polyline of points with overlapping CCW capsules."""
    curves = []
    n = len(pts)
    limit = n if closed else n - 1
    for i in range(limit):
        curves.extend(capsule_ccw(pts[i], pts[(i + 1) % n], r))
    return curves


def arc_pts(cx, cy, rx, ry, deg_start, deg_end, steps=6):
    pts = []
    for i in range(steps + 1):
        t = i / steps
        ang = math.radians(deg_start + (deg_end - deg_start) * t)
        pts.append((cx + rx * math.cos(ang), cy + ry * math.sin(ang)))
    return pts


def dot_capsule(cx, cy, r=R * 1.12):
    return capsule_ccw((cx, cy), (cx, cy), r)


def build_glyphs():
    """
    Return dict[char -> (advance, list_of_curves)].
    Center-line coordinates sit inside y in [R, 1-R] = [0.095, 0.905]
    and x in [margin+R, advance-margin-R].
    """
    lo = R
    hi = 1.0 - R
    mid = 0.50
    lm = 0.145  # left center x (left ink edge ~ 0.05)

    glyphs = {}

    def add(ch, advance, strokes):
        curves = []
        for s in strokes:
            curves.extend(s)
        glyphs[ch] = (advance, curves)

    def seg(p, q, r=R):
        return capsule_ccw(p, q, r)

    def pl(pts, r=R, closed=False):
        return poly_capsules(pts, r, closed)

    # Space (no curves)
    glyphs[' '] = (0.38, [])

    # --- Uppercase A-Z ---
    # A
    add('A', 0.78, [
        seg((0.15, lo), (0.39, hi)),
        seg((0.39, hi), (0.63, lo)),
        seg((0.23, 0.34), (0.55, 0.34)),
    ])
    # B
    add('B', 0.74, [
        seg((lm, lo), (lm, hi), r=R * 0.90),
        seg((lm, hi), (0.41, hi), r=R * 0.88),
        seg((lm, 0.51), (0.42, 0.51), r=R * 0.85),
        seg((lm, lo), (0.43, lo), r=R * 0.88),
        pl(arc_pts(0.41, 0.708, 0.19, 0.197, 90, -90, 5), r=R * 0.86),
        pl(arc_pts(0.43, 0.303, 0.21, 0.208, 90, -90, 5), r=R * 0.86),
    ])
    # C
    add('C', 0.74, [
        pl(arc_pts(0.40, 0.50, 0.245, 0.405, 42, 318, 9)),
    ])
    # D
    add('D', 0.76, [
        seg((lm, lo), (lm, hi)),
        seg((lm, hi), (0.34, hi)),
        seg((lm, lo), (0.34, lo)),
        pl(arc_pts(0.34, 0.50, 0.285, 0.405, 90, -90, 7)),
    ])
    # E
    add('E', 0.68, [
        seg((lm, lo), (lm, hi)),
        seg((lm, hi), (0.54, hi)),
        seg((lm, mid), (0.47, mid)),
        seg((lm, lo), (0.54, lo)),
    ])
    # F
    add('F', 0.65, [
        seg((lm, lo), (lm, hi)),
        seg((lm, hi), (0.53, hi)),
        seg((lm, 0.52), (0.45, 0.52)),
    ])
    # G
    add('G', 0.78, [
        pl(arc_pts(0.41, 0.50, 0.255, 0.405, 44, 345, 9)),
        seg((0.655, 0.41), (0.655, 0.19)),
        seg((0.43, 0.43), (0.655, 0.43)),
    ])
    # H
    add('H', 0.74, [
        seg((lm, lo), (lm, hi)),
        seg((0.595, lo), (0.595, hi)),
        seg((lm, 0.52), (0.595, 0.52)),
    ])
    # I
    add('I', 0.36, [
        seg((0.18, lo), (0.18, hi)),
    ])
    # J
    add('J', 0.60, [
        seg((0.45, hi), (0.45, 0.32)),
        pl(arc_pts(0.295, 0.30, 0.155, 0.205, 0, -162, 5)),
    ])
    # K
    add('K', 0.72, [
        seg((lm, lo), (lm, hi)),
        seg((0.57, hi), (lm + 0.03, 0.47)),
        seg((0.28, 0.56), (0.59, lo)),
    ])
    # L
    add('L', 0.64, [
        seg((lm, lo), (lm, hi)),
        seg((lm, lo), (0.52, lo)),
    ])
    # M
    add('M', 0.88, [
        seg((lm, lo), (lm, hi)),
        seg((lm, hi), (0.44, 0.33)),
        seg((0.44, 0.33), (0.735, hi)),
        seg((0.735, hi), (0.735, lo)),
    ])
    # N
    add('N', 0.75, [
        seg((lm, lo), (lm, hi)),
        seg((lm, hi), (0.605, lo)),
        seg((0.605, lo), (0.605, hi)),
    ])
    # O
    add('O', 0.80, [
        pl(arc_pts(0.40, 0.50, 0.255, 0.405, 0, 360, 10)[:-1], closed=True),
    ])
    # P
    add('P', 0.72, [
        seg((lm, lo), (lm, hi)),
        seg((lm, hi), (0.40, hi)),
        seg((lm, 0.47), (0.40, 0.47)),
        pl(arc_pts(0.40, 0.688, 0.195, 0.217, 90, -90, 6)),
    ])
    # Q
    add('Q', 0.82, [
        pl(arc_pts(0.40, 0.50, 0.255, 0.405, 0, 360, 10)[:-1], closed=True),
        seg((0.45, 0.30), (0.68, lo - 0.01)),
    ])
    # R
    add('R', 0.74, [
        seg((lm, lo), (lm, hi)),
        seg((lm, hi), (0.39, hi)),
        seg((lm, 0.48), (0.39, 0.48)),
        pl(arc_pts(0.39, 0.692, 0.195, 0.213, 90, -90, 6)),
        seg((0.36, 0.48), (0.60, lo)),
    ])
    # S
    add('S', 0.70, [
        pl(arc_pts(0.355, 0.71, 0.195, 0.195, 25, 252, 6)),
        seg((0.295, 0.525), (0.41, 0.48)),
        pl(arc_pts(0.345, 0.295, 0.205, 0.20, 72, -155, 6)),
    ])
    # T
    add('T', 0.70, [
        seg((0.125, hi), (0.575, hi)),
        seg((0.35, lo), (0.35, hi)),
    ])
    # U
    add('U', 0.74, [
        seg((lm, hi), (lm, 0.36)),
        seg((0.595, hi), (0.595, 0.36)),
        pl(arc_pts(0.37, 0.36, 0.225, 0.265, 180, 360, 7)),
    ])
    # V
    add('V', 0.74, [
        seg((0.135, hi), (0.37, lo)),
        seg((0.37, lo), (0.605, hi)),
    ])
    # W
    add('W', 0.96, [
        seg((0.135, hi), (0.285, lo)),
        seg((0.285, lo), (0.48, 0.60)),
        seg((0.48, 0.60), (0.675, lo)),
        seg((0.675, lo), (0.825, hi)),
    ])
    # X
    add('X', 0.72, [
        seg((0.145, hi), (0.575, lo)),
        seg((0.145, lo), (0.575, hi)),
    ])
    # Y
    add('Y', 0.72, [
        seg((0.145, hi), (0.36, 0.48)),
        seg((0.575, hi), (0.36, 0.48)),
        seg((0.36, 0.48), (0.36, lo)),
    ])
    # Z
    add('Z', 0.70, [
        seg((0.145, hi), (0.555, hi)),
        seg((0.555, hi), (0.145, lo)),
        seg((0.145, lo), (0.555, lo)),
    ])

    # --- Digits 0-9 ---
    # 0 (slightly narrower oval + crisp thin slash so distinct from O)
    add('0', 0.70, [
        pl(arc_pts(0.35, 0.50, 0.21, 0.405, 0, 360, 10)[:-1], r=R * 0.92, closed=True),
        seg((0.23, 0.30), (0.47, 0.70), r=R * 0.54),
    ])
    # 1
    add('1', 0.52, [
        seg((0.15, 0.72), (0.30, hi)),
        seg((0.30, hi), (0.30, lo)),
        seg((0.145, lo), (0.43, lo)),
    ])
    # 2
    add('2', 0.68, [
        pl(arc_pts(0.335, 0.68, 0.195, 0.225, 162, -25, 6)),
        seg((0.505, 0.585), (0.145, lo)),
        seg((0.145, lo), (0.555, lo)),
    ])
    # 3
    add('3', 0.68, [
        pl(arc_pts(0.32, 0.705, 0.19, 0.20, 148, -90, 5)),
        seg((0.29, 0.505), (0.36, 0.505)),
        pl(arc_pts(0.33, 0.30, 0.21, 0.205, 90, -148, 5)),
    ])
    # 4
    add('4', 0.72, [
        seg((0.46, lo), (0.46, hi)),
        seg((0.46, hi), (0.135, 0.33)),
        seg((0.135, 0.33), (0.59, 0.33)),
    ])
    # 5
    add('5', 0.68, [
        seg((0.52, hi), (0.18, hi)),
        seg((0.18, hi), (0.16, 0.52)),
        seg((0.16, 0.52), (0.35, 0.54)),
        pl(arc_pts(0.335, 0.32, 0.215, 0.225, 90, -155, 6)),
    ])
    # 6
    add('6', 0.70, [
        pl(arc_pts(0.355, 0.50, 0.21, 0.405, 58, 180, 5), r=R * 0.90),
        seg((0.145, 0.50), (0.145, 0.32), r=R * 0.90),
        pl(arc_pts(0.35, 0.315, 0.205, 0.22, 0, 360, 8)[:-1], r=R * 0.88, closed=True),
    ])
    # 7
    add('7', 0.66, [
        seg((0.14, hi), (0.53, hi)),
        seg((0.53, hi), (0.27, lo)),
    ])
    # 8
    add('8', 0.70, [
        pl(arc_pts(0.35, 0.72, 0.185, 0.185, 0, 360, 8)[:-1], r=R * 0.82, closed=True),
        pl(arc_pts(0.35, 0.305, 0.215, 0.21, 0, 360, 8)[:-1], r=R * 0.84, closed=True),
    ])
    # 9
    add('9', 0.70, [
        pl(arc_pts(0.35, 0.685, 0.205, 0.22, 0, 360, 8)[:-1], r=R * 0.88, closed=True),
        seg((0.555, 0.685), (0.555, 0.48), r=R * 0.90),
        pl(arc_pts(0.345, 0.48, 0.21, 0.385, 0, -125, 5), r=R * 0.90),
    ])

    # --- Punctuation: !?.,+-:x/()%[]'&* ---
    # !
    add('!', 0.36, [
        seg((0.18, 0.38), (0.18, hi)),
        dot_capsule(0.18, 0.105, R * 1.05),
    ])
    # ?
    add('?', 0.66, [
        pl(arc_pts(0.33, 0.705, 0.185, 0.20, 155, -75, 6)),
        seg((0.365, 0.505), (0.32, 0.38)),
        dot_capsule(0.32, 0.105, R * 1.05),
    ])
    # .
    add('.', 0.34, [
        dot_capsule(0.17, 0.105, R * 1.05),
    ])
    # ,
    add(',', 0.36, [
        dot_capsule(0.19, 0.15, R * 0.92),
        seg((0.20, 0.14), (0.12, -0.02), r=R * 0.72),
    ])
    # +
    add('+', 0.64, [
        seg((0.32, 0.22), (0.32, 0.78)),
        seg((0.145, 0.50), (0.495, 0.50)),
    ])
    # -
    add('-', 0.56, [
        seg((0.145, 0.48), (0.415, 0.48)),
    ])
    # :
    add(':', 0.34, [
        dot_capsule(0.17, 0.64, R * 0.98),
        dot_capsule(0.17, 0.19, R * 0.98),
    ])
    # x (multiplication mark, slightly shorter/centered lowercase-feel x)
    add('x', 0.62, [
        seg((0.15, 0.68), (0.47, 0.24), r=R * 0.92),
        seg((0.15, 0.24), (0.47, 0.68), r=R * 0.92),
    ])
    # /
    add('/', 0.56, [
        seg((0.14, lo), (0.42, hi)),
    ])
    # (
    add('(', 0.42, [
        pl(arc_pts(0.42, 0.50, 0.25, 0.415, 118, 242, 6)),
    ])
    # )
    add(')', 0.42, [
        pl(arc_pts(0.00, 0.50, 0.25, 0.415, 62, -62, 6)),
    ])
    # %
    add('%', 0.88, [
        pl(arc_pts(0.225, 0.765, 0.125, 0.135, 0, 360, 6)[:-1], r=R * 0.60, closed=True),
        seg((0.17, lo), (0.71, hi), r=R * 0.72),
        pl(arc_pts(0.655, 0.235, 0.125, 0.135, 0, 360, 6)[:-1], r=R * 0.60, closed=True),
    ])
    # [
    add('[', 0.44, [
        seg((0.17, lo), (0.17, hi)),
        seg((0.17, hi), (0.31, hi)),
        seg((0.17, lo), (0.31, lo)),
    ])
    # ]
    add(']', 0.44, [
        seg((0.27, lo), (0.27, hi)),
        seg((0.13, hi), (0.27, hi)),
        seg((0.13, lo), (0.27, lo)),
    ])
    # '
    add("'", 0.30, [
        seg((0.16, hi), (0.14, 0.63), r=R * 0.82),
    ])
    # &
    add('&', 0.78, [
        pl(arc_pts(0.33, 0.725, 0.155, 0.17, 30, 325, 6), r=R * 0.72),
        seg((0.22, 0.59), (0.58, lo), r=R * 0.78),
        seg((0.21, 0.55), (0.145, 0.29), r=R * 0.78),
        pl(arc_pts(0.34, 0.285, 0.195, 0.195, 180, 385, 6), r=R * 0.78),
        seg((0.505, 0.36), (0.615, 0.53), r=R * 0.76),
    ])
    # *
    add('*', 0.62, [
        seg((0.31, 0.42), (0.31, 0.86), r=R * 0.66),
        seg((0.12, 0.53), (0.50, 0.75), r=R * 0.66),
        seg((0.12, 0.75), (0.50, 0.53), r=R * 0.66),
    ])

    return glyphs


# ---------------------------------------------------------------------------
# Exact Lengyel Slug winding + ASCII rasterizer sanity verifier
# ---------------------------------------------------------------------------

def _as_sign_bit(x):
    return 1 if x < 0.0 else 0


def calc_root_code(y1, y2, y3):
    i1 = _as_sign_bit(y1)
    i2 = _as_sign_bit(y2) << 1
    i3 = _as_sign_bit(y3) << 2
    shift = i1 | i2 | i3
    return (0x2E74 >> shift) & 0x0101


def solve_horiz_poly(p1, p2, p3):
    ax = p1[0] - 2.0 * p2[0] + p3[0]
    ay = p1[1] - 2.0 * p2[1] + p3[1]
    bx = p1[0] - p2[0]
    by = p1[1] - p2[1]

    if abs(ay) < 1e-5:
        if abs(by) < 1e-9:
            return (1e9, 1e9)
        t = p1[1] / (2.0 * by)
        x = (ax * t - 2.0 * bx) * t + p1[0]
        return (x, x)

    ra = 1.0 / ay
    d = math.sqrt(max(by * by - ay * p1[1], 0.0))
    t1 = (by - d) * ra
    t2 = (by + d) * ra
    return (
        (ax * t1 - 2.0 * bx) * t1 + p1[0],
        (ax * t2 - 2.0 * bx) * t2 + p1[0],
    )


def slug_coverage(curves, ux, uy, px_per_em):
    xcov = 0.0
    xwgt = 0.0
    ycov = 0.0
    ywgt = 0.0

    for (p0, p1, p2) in curves:
        # Horizontal ray (+X)
        q0 = (p0[0] - ux, p0[1] - uy)
        q1 = (p1[0] - ux, p1[1] - uy)
        q2 = (p2[0] - ux, p2[1] - uy)
        code = calc_root_code(q0[1], q1[1], q2[1])
        if code != 0:
            r0, r1 = solve_horiz_poly(q0, q1, q2)
            r0 *= px_per_em
            r1 *= px_per_em
            if (code & 1) != 0:
                xcov += max(0.0, min(1.0, r0 + 0.5))
                xwgt = max(xwgt, max(0.0, min(1.0, 1.0 - abs(r0) * 2.0)))
            if code > 1:
                xcov -= max(0.0, min(1.0, r1 + 0.5))
                xwgt = max(xwgt, max(0.0, min(1.0, 1.0 - abs(r1) * 2.0)))

        # Vertical ray (+Y via swapped coordinates; negate sign to match xcov)
        v0 = (q0[1], q0[0])
        v1 = (q1[1], q1[0])
        v2 = (q2[1], q2[0])
        vcode = calc_root_code(v0[1], v1[1], v2[1])
        if vcode != 0:
            r0, r1 = solve_horiz_poly(v0, v1, v2)
            r0 *= px_per_em
            r1 *= px_per_em
            if (vcode & 1) != 0:
                ycov -= max(0.0, min(1.0, r0 + 0.5))
                ywgt = max(ywgt, max(0.0, min(1.0, 1.0 - abs(r0) * 2.0)))
            if vcode > 1:
                ycov += max(0.0, min(1.0, r1 + 0.5))
                ywgt = max(ywgt, max(0.0, min(1.0, 1.0 - abs(r1) * 2.0)))

    wsum = xwgt + ywgt
    if wsum > 1e-5:
        c = abs(xcov * xwgt + ycov * ywgt) / wsum
    else:
        c = max(abs(xcov), abs(ycov))
    cov = max(max(c, min(abs(xcov), abs(ycov))), 0.0)
    return min(cov, 1.0)


def ascii_render_word(glyphs, text, rows=12, px_per_em=11.0):
    cols = int(sum(glyphs[ch][0] for ch in text) * px_per_em) + 2
    lines = []
    for r in range(rows):
        uy = 1.0 - (r + 0.5) / rows
        x_cursor = 0.0
        row_chars = [' '] * cols
        for ch in text:
            adv, curves = glyphs[ch]
            c0 = max(0, int(x_cursor * px_per_em) - 1)
            c1 = min(cols, int((x_cursor + adv) * px_per_em) + 2)
            if curves:
                for c in range(c0, c1):
                    ux = (c + 0.5) / px_per_em - x_cursor
                    if -0.1 <= ux <= adv + 0.1:
                        cov = slug_coverage(curves, ux, uy, px_per_em)
                        if cov > 0.65:
                            row_chars[c] = '#'
                        elif cov > 0.28 and row_chars[c] == ' ':
                            row_chars[c] = '+'
            x_cursor += adv
        lines.append(''.join(row_chars).rstrip())
    return '\n'.join(lines)


def write_header(glyphs, out_path):
    all_curves = []
    table = [(0, 0, 0.38)] * 128

    for code in range(128):
        ch = chr(code)
        if ch in glyphs:
            adv, curves = glyphs[ch]
            first = len(all_curves)
            all_curves.extend(curves)
            table[code] = (first, len(curves), adv)

    # Map lowercase a-z directly to uppercase A-Z (except 'x' which has its own glyph)
    for c in range(ord('a'), ord('z') + 1):
        ch = chr(c)
        if ch in glyphs:
            continue
        up = ord(ch.upper())
        table[c] = table[up]

    # Default unmapped printable chars to space advance
    space_entry = table[ord(' ')]
    for code in range(128):
        if code not in range(ord('a'), ord('z') + 1) and chr(code) not in glyphs:
            table[code] = space_entry

    lines = [
        "/* Auto-generated by desktop/gen_slug_font.py -- DO NOT EDIT MANUALLY. */",
        "#ifndef MU_SLUG_FONT_H",
        "#define MU_SLUG_FONT_H",
        "",
        "#include <stdint.h>",
        "",
        "typedef struct SlugCurve {",
        "    float p0x, p0y;",
        "    float p1x, p1y;",
        "    float p2x, p2y;",
        "    float pad0, pad1;",
        "} SlugCurve; /* 32 bytes, 16-byte aligned */",
        "",
        "typedef struct SlugGlyph {",
        "    uint32_t first_curve;",
        "    uint32_t curve_count;",
        "    float    advance;",
        "    float    pad;",
        "} SlugGlyph; /* 16 bytes */",
        "",
        f"#define MU_SLUG_CURVE_COUNT {len(all_curves)}u",
        "#define MU_SLUG_GLYPH_COUNT 128u",
        "",
        f"static const SlugCurve kSlugCurves[{len(all_curves)}] = {{",
    ]
    for (p0, p1, p2) in all_curves:
        lines.append(
            f"    {{ {p0[0]:.5f}f, {p0[1]:.5f}f, {p1[0]:.5f}f, {p1[1]:.5f}f, "
            f"{p2[0]:.5f}f, {p2[1]:.5f}f, 0.0f, 0.0f }},"
        )
    lines.append("};")
    lines.append("")
    lines.append("static const SlugGlyph kSlugGlyphs[128] = {")
    for code in range(128):
        first, count, adv = table[code]
        label = repr(chr(code)) if 32 <= code <= 126 else f"0x{code:02X}"
        lines.append(f"    {{ {first:4d}u, {count:3d}u, {adv:.4f}f, 0.0f }}, /* {label} */")
    lines.append("};")
    lines.append("")
    lines.append("#endif /* MU_SLUG_FONT_H */")
    lines.append("")

    with open(out_path, "w", encoding="utf-8") as f:
        f.write("\n".join(lines))

    return len(all_curves)


def main():
    script_dir = os.path.dirname(os.path.abspath(__file__))
    out_path = os.path.join(script_dir, "mu_slug_font.h")
    glyphs = build_glyphs()
    total_curves = write_header(glyphs, out_path)

    defined = sorted(k for k in glyphs.keys() if k != ' ')
    print(f"Generated {out_path}: {len(defined)} glyphs + space, {total_curves} quadratic curves "
          f"({total_curves * 32} bytes curve buffer, {128 * 16} bytes glyph table).")
    print(f"Glyphs: {''.join(defined)}")
    if "--verify" in sys.argv:
        for sample in [
            "ABCDEFGHIJKLM",
            "NOPQRSTUVWXYZ",
            "0123456789",
            "!?.,+-:x/()%[]'&*",
            "ACHOO! SNEAKY? BONK!",
        ]:
            print(f"\n--- {sample} ---")
            print(ascii_render_word(glyphs, sample, rows=11, px_per_em=9.5))


if __name__ == "__main__":
    main()
