#!/usr/bin/env python3
"""Pure-stdlib glTF 2.0 (.glb) baker -> C11 header rat_meshes.h.

Color space note:
  glTF 2.0 PBR baseColorFactor is linear RGB. The game's swapchain is UNORM
  (no hardware sRGB encode), so this baker converts linear baseColorFactor to
  sRGB via c^(1/2.2) (exact IEC 61966-2-1 transfer function) so pastel colors
  stay vibrant and match Sculta preview renders directly.

Orientation & normalization note:
  Sculta authors geometry Z-up with front facing -Y and exports glTF 2.0 Y-up
  (Rx(-90 deg)), so every exported .glb already faces +Z with +Y up.
  Each baked mesh is centered in X/Z, shifted so min_y == 0.0, and uniformly
  scaled to its target dimension while preserving authored proportions.
"""

import json
import math
import os
import struct

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
OUT_HEADER = os.path.join(SCRIPT_DIR, "rat_meshes.h")

# (enum_name, filename, scale_axis, target_size, yaw_deg)
# scale_axis: 'x' (width), 'y' (height), 'z' (length)
ASSET_SPECS = [
    ("MESH_RAT",           "rat.glb",           "y", 0.75, 0.0),
    ("MESH_BLASTER",       "blaster.glb",       "z", 0.55, 0.0),
    ("MESH_CAT",           "cat.glb",           "y", 1.05, 0.0),
    ("MESH_CARDBOARD_BOX", "cardboard_box.glb", "y", 0.95, 0.0),
    ("MESH_TEACUP",        "teacup.glb",        "y", 1.10, 0.0),
    ("MESH_FLOWERPOT",     "flowerpot.glb",     "y", 1.35, 0.0),
    ("MESH_CHEESE",        "cheese_wedge.glb",  "z", 1.20, 0.0),
    ("MESH_SOFA",          "sofa_prop.glb",     "x", 2.40, 0.0),
    ("MESH_MOUSE_HOLE",    "mouse_hole.glb",    "y", 1.15, 0.0),
    ("MESH_CHAIR",         "chair_prop.glb",    "y", 1.65, 0.0),
    ("MESH_WALL_CLOCK",    "wall_clock.glb",    "y", 1.25, 0.0),
    ("MESH_CROWN",         "crown.glb",         "x", 0.54, 0.0),
    ("MESH_YARN_BALL",     "yarn_ball.glb",     "y", 0.65, 0.0),
    ("MESH_DECOY_MOUSE",   "decoy_mouse.glb",   "z", 0.62, 0.0),
    ("MESH_JALAPENO",      "jalapeno.glb",      "y", 0.65, 0.0),
    ("MESH_SHIELD_CHEESE", "shield_cheese.glb", "y", 0.68, 0.0),
    ("MESH_DINING_TABLE",  "dining_table.glb",  "x", 3.60, 0.0),
    ("MESH_BOOKSHELF",     "bookshelf.glb",     "y", 2.55, 0.0),
    ("MESH_FRIDGE",        "fridge.glb",        "y", 2.65, 0.0),
    ("MESH_FLOOR_LAMP",    "floor_lamp.glb",    "y", 2.55, 0.0),
    ("MESH_HOUSEPLANT",    "houseplant.glb",    "y", 1.95, 0.0),
    ("MESH_CRATE_STACK",   "crate_stack.glb",   "y", 1.45, 0.0),
    ("MESH_CAT_BED",       "cat_bed.glb",       "x", 1.75, 0.0),
    ("MESH_WIZARD_HAT",    "wizard_hat.glb",    "x", 0.56, 0.0),
    ("MESH_DETECTIVE_HAT", "detective_hat.glb", "x", 0.54, 0.0),
    ("MESH_MILK_BOTTLE",   "milk_bottle.glb",   "y", 0.72, 0.0),
    ("MESH_PEPPER_SHAKER", "pepper_shaker.glb", "y", 0.66, 0.0),
    ("MESH_FRAMED_ART",    "framed_art.glb",    "y", 1.15, 0.0),
    ("MESH_WALL_WINDOW",   "wall_window.glb",   "y", 1.48, 0.0),
    ("MESH_CATNIP_JAR",    "catnip_jar.glb",    "y", 0.68, 0.0),
    ("MESH_BUTTER_PAT",    "butter_pat.glb",    "x", 1.05, 0.0),
]

# Articulated cat parts keep their exact local joint-pivot origin (scaled uniformly).
CAT_PART_SCALE = 0.913
CAT_PART_SPECS = [
    ("MESH_CAT_BODY", "cat_body.glb"),
    ("MESH_CAT_HEAD", "cat_head.glb"),
    ("MESH_CAT_PAW",  "cat_paw.glb"),
    ("MESH_CAT_TAIL", "cat_tail.glb"),
]

# Articulated rat parts keep their exact local joint-pivot origin (scaled uniformly).
RAT_PART_SCALE = 0.968
RAT_PART_SPECS = [
    ("MESH_RAT_BODY", "rat_body.glb"),
    ("MESH_RAT_HEAD", "rat_head.glb"),
    ("MESH_RAT_EAR",  "rat_ear.glb"),
    ("MESH_RAT_FOOT", "rat_foot.glb"),
    ("MESH_RAT_ARM",  "rat_arm.glb"),
    ("MESH_RAT_TAIL", "rat_tail.glb"),
]

COMPONENT_FMT = {
    5120: ("b", 1),
    5121: ("B", 1),
    5122: ("h", 2),
    5123: ("H", 2),
    5125: ("I", 4),
    5126: ("f", 4),
}

TYPE_COUNT = {
    "SCALAR": 1,
    "VEC2": 2,
    "VEC3": 3,
    "VEC4": 4,
    "MAT2": 4,
    "MAT3": 9,
    "MAT4": 16,
}


def lin_to_srgb(c):
    c = max(0.0, min(1.0, float(c)))
    if c <= 0.0031308:
        return c * 12.92
    return 1.055 * (c ** (1.0 / 2.2)) - 0.055


def mat4_identity():
    return [
        1.0, 0.0, 0.0, 0.0,
        0.0, 1.0, 0.0, 0.0,
        0.0, 0.0, 1.0, 0.0,
        0.0, 0.0, 0.0, 1.0,
    ]


def mat4_mul(a, b):
    # Column-major 4x4 matrix multiply: out = a * b
    out = [0.0] * 16
    for col in range(4):
        for row in range(4):
            s = 0.0
            for k in range(4):
                s += a[k * 4 + row] * b[col * 4 + k]
            out[col * 4 + row] = s
    return out


def mat4_from_trs(t, q, s):
    tx, ty, tz = t
    qx, qy, qz, qw = q
    sx, sy, sz = s
    xx, yy, zz = qx * qx, qy * qy, qz * qz
    xy, xz, yz = qx * qy, qx * qz, qy * qz
    wx, wy, wz = qw * qx, qw * qy, qw * qz
    return [
        (1.0 - 2.0 * (yy + zz)) * sx, (2.0 * (xy + wz)) * sx,       (2.0 * (xz - wy)) * sx,       0.0,
        (2.0 * (xy - wz)) * sy,       (1.0 - 2.0 * (xx + zz)) * sy, (2.0 * (yz + wx)) * sy,       0.0,
        (2.0 * (xz + wy)) * sz,       (2.0 * (yz - wx)) * sz,       (1.0 - 2.0 * (xx + yy)) * sz, 0.0,
        tx,                           ty,                           tz,                           1.0,
    ]


def mat4_det3(m):
    a00, a10, a20 = m[0], m[1], m[2]
    a01, a11, a21 = m[4], m[5], m[6]
    a02, a12, a22 = m[8], m[9], m[10]
    return (
        a00 * (a11 * a22 - a12 * a21)
        - a01 * (a10 * a22 - a12 * a20)
        + a02 * (a10 * a21 - a11 * a20)
    )


def mat3_inv_transpose(m):
    # Inverse transpose of upper-left 3x3 (column-major)
    a00, a10, a20 = m[0], m[1], m[2]
    a01, a11, a21 = m[4], m[5], m[6]
    a02, a12, a22 = m[8], m[9], m[10]
    c00 = a11 * a22 - a12 * a21
    c01 = -(a10 * a22 - a12 * a20)
    c02 = a10 * a21 - a11 * a20
    det = a00 * c00 + a01 * c01 + a02 * c02
    if abs(det) < 1e-12:
        return (1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0)
    inv_det = 1.0 / det
    c10 = -(a01 * a22 - a02 * a21)
    c11 = a00 * a22 - a02 * a20
    c12 = -(a00 * a21 - a01 * a20)
    c20 = a01 * a12 - a02 * a11
    c21 = -(a00 * a12 - a02 * a10)
    c22 = a00 * a11 - a01 * a10
    # Cofactor matrix divided by det IS the inverse-transpose in row-major
    return (
        c00 * inv_det, c01 * inv_det, c02 * inv_det,
        c10 * inv_det, c11 * inv_det, c12 * inv_det,
        c20 * inv_det, c21 * inv_det, c22 * inv_det,
    )


def transform_pos(m, p):
    x, y, z = p
    return (
        m[0] * x + m[4] * y + m[8] * z + m[12],
        m[1] * x + m[5] * y + m[9] * z + m[13],
        m[2] * x + m[6] * y + m[10] * z + m[14],
    )


def transform_nrm(nmat, n):
    x, y, z = n
    nx = nmat[0] * x + nmat[1] * y + nmat[2] * z
    ny = nmat[3] * x + nmat[4] * y + nmat[5] * z
    nz = nmat[6] * x + nmat[7] * y + nmat[8] * z
    ln = math.sqrt(nx * nx + ny * ny + nz * nz)
    if ln < 1e-12:
        return (0.0, 1.0, 0.0)
    return (nx / ln, ny / ln, nz / ln)


def vec_sub(a, b):
    return (a[0] - b[0], a[1] - b[1], a[2] - b[2])


def vec_cross(a, b):
    return (
        a[1] * b[2] - a[2] * b[1],
        a[2] * b[0] - a[0] * b[2],
        a[0] * b[1] - a[1] * b[0],
    )


def vec_dot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def vec_norm(v):
    ln = math.sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2])
    if ln < 1e-12:
        return (0.0, 1.0, 0.0)
    return (v[0] / ln, v[1] / ln, v[2] / ln)


def read_glb(path):
    with open(path, "rb") as f:
        data = f.read()
    magic, version, total_len = struct.unpack_from("<III", data, 0)
    if magic != 0x46546C67 or version != 2:
        raise ValueError(f"{path}: not a valid glTF 2.0 binary (magic={hex(magic)}, ver={version})")
    off = 12
    gltf = None
    bin_blob = b""
    while off < total_len:
        clen, ctype = struct.unpack_from("<II", data, off)
        off += 8
        chunk = data[off:off + clen]
        off += clen
        if ctype == 0x4E4F534A:  # JSON
            gltf = json.loads(chunk.decode("utf-8"))
        elif ctype == 0x004E4942:  # BIN
            bin_blob = chunk
    if gltf is None:
        raise ValueError(f"{path}: missing JSON chunk")
    return gltf, bin_blob


def read_accessor(gltf, bin_blob, idx):
    acc = gltf["accessors"][idx]
    bv = gltf["bufferViews"][acc["bufferView"]]
    fmt, csize = COMPONENT_FMT[acc["componentType"]]
    ncomp = TYPE_COUNT[acc["type"]]
    count = acc["count"]
    base_off = bv.get("byteOffset", 0) + acc.get("byteOffset", 0)
    stride = bv.get("byteStride", ncomp * csize)
    pack_fmt = "<" + fmt * ncomp
    out = []
    for i in range(count):
        pos = base_off + i * stride
        vals = struct.unpack_from(pack_fmt, bin_blob, pos)
        out.append(vals[0] if ncomp == 1 else vals)
    return out


def material_color_flags(gltf, mat_idx):
    if mat_idx is None or "materials" not in gltf or mat_idx >= len(gltf["materials"]):
        return (0.85, 0.85, 0.85, 0.0)
    mat = gltf["materials"][mat_idx]
    name = mat.get("name", "")
    pbr = mat.get("pbrMetallicRoughness", {})
    bcf = pbr.get("baseColorFactor", [1.0, 1.0, 1.0, 1.0])
    r = lin_to_srgb(bcf[0])
    g = lin_to_srgb(bcf[1])
    b = lin_to_srgb(bcf[2])
    em = mat.get("emissiveFactor", [0.0, 0.0, 0.0])
    em_lum = 0.2126 * em[0] + 0.7152 * em[1] + 0.0722 * em[2]
    if em_lum > 0.1:
        flags = 2.0
    elif name.startswith("fur_"):
        flags = 1.0
    else:
        flags = 0.0
    return (r, g, b, flags)


def load_glb_geometry(path, yaw_deg=0.0):
    gltf, bin_blob = read_glb(path)
    nodes = gltf.get("nodes", [])
    scenes = gltf.get("scenes", [])
    if scenes:
        scene_idx = gltf.get("scene", 0)
        root_nodes = scenes[scene_idx].get("nodes", list(range(len(nodes))))
    else:
        child_set = set()
        for nd in nodes:
            for ch in nd.get("children", []):
                child_set.add(ch)
        root_nodes = [i for i in range(len(nodes)) if i not in child_set]

    verts = []
    indices = []
    flipped_tris = 0
    fur_verts = 0
    emissive_verts = 0

    def visit(node_idx, parent_mat):
        nonlocal flipped_tris, fur_verts, emissive_verts
        nd = nodes[node_idx]
        if "matrix" in nd:
            local = [float(x) for x in nd["matrix"]]
        else:
            t = nd.get("translation", [0.0, 0.0, 0.0])
            q = nd.get("rotation", [0.0, 0.0, 0.0, 1.0])
            s = nd.get("scale", [1.0, 1.0, 1.0])
            local = mat4_from_trs(t, q, s)
        world = mat4_mul(parent_mat, local)

        if "mesh" in nd:
            nmat = mat3_inv_transpose(world)
            neg_scale = mat4_det3(world) < 0.0
            mesh = gltf["meshes"][nd["mesh"]]
            for prim in mesh.get("primitives", []):
                mode = prim.get("mode", 4)
                if mode != 4:  # TRIANGLES only
                    continue
                attrs = prim["attributes"]
                if "POSITION" not in attrs:
                    continue
                pos_raw = read_accessor(gltf, bin_blob, attrs["POSITION"])
                has_nrm = "NORMAL" in attrs
                nrm_raw = read_accessor(gltf, bin_blob, attrs["NORMAL"]) if has_nrm else None
                has_uv = "TEXCOORD_0" in attrs
                uv_raw = read_accessor(gltf, bin_blob, attrs["TEXCOORD_0"]) if has_uv else None
                if "indices" in prim:
                    idx_raw = read_accessor(gltf, bin_blob, prim["indices"])
                else:
                    idx_raw = list(range(len(pos_raw)))

                cr, cg, cb, flags = material_color_flags(gltf, prim.get("material"))

                if has_nrm:
                    base_v = len(verts)
                    for i, p in enumerate(pos_raw):
                        wp = transform_pos(world, p)
                        wn = transform_nrm(nmat, nrm_raw[i])
                        u, v = uv_raw[i] if has_uv else (0.0, 0.0)
                        verts.append([wp[0], wp[1], wp[2], float(u), wn[0], wn[1], wn[2], float(v), cr, cg, cb, flags])
                        if flags == 1.0:
                            fur_verts += 1
                        elif flags == 2.0:
                            emissive_verts += 1
                    for t_i in range(0, len(idx_raw) - 2, 3):
                        i0 = base_v + int(idx_raw[t_i])
                        i1 = base_v + int(idx_raw[t_i + 1])
                        i2 = base_v + int(idx_raw[t_i + 2])
                        p0, p1, p2 = verts[i0][:3], verts[i1][:3], verts[i2][:3]
                        fn = vec_cross(vec_sub(p1, p0), vec_sub(p2, p0))
                        n_avg = (
                            verts[i0][4] + verts[i1][4] + verts[i2][4],
                            verts[i0][5] + verts[i1][5] + verts[i2][5],
                            verts[i0][6] + verts[i1][6] + verts[i2][6],
                        )
                        if neg_scale or vec_dot(fn, n_avg) < 0.0:
                            if vec_dot(fn, n_avg) < 0.0:
                                i1, i2 = i2, i1
                                flipped_tris += 1
                            elif neg_scale:
                                i1, i2 = i2, i1
                                flipped_tris += 1
                        indices.extend((i0, i1, i2))
                else:
                    # Compute flat triangle normals when NORMAL is missing
                    for t_i in range(0, len(idx_raw) - 2, 3):
                        a = int(idx_raw[t_i])
                        b = int(idx_raw[t_i + 1])
                        c = int(idx_raw[t_i + 2])
                        if neg_scale:
                            b, c = c, b
                            flipped_tris += 1
                        p0 = transform_pos(world, pos_raw[a])
                        p1 = transform_pos(world, pos_raw[b])
                        p2 = transform_pos(world, pos_raw[c])
                        fn = vec_norm(vec_cross(vec_sub(p1, p0), vec_sub(p2, p0)))
                        base_v = len(verts)
                        for p_idx, wp in ((a, p0), (b, p1), (c, p2)):
                            u, v = uv_raw[p_idx] if has_uv else (0.0, 0.0)
                            verts.append([wp[0], wp[1], wp[2], float(u), fn[0], fn[1], fn[2], float(v), cr, cg, cb, flags])
                            if flags == 1.0:
                                fur_verts += 1
                            elif flags == 2.0:
                                emissive_verts += 1
                        indices.extend((base_v, base_v + 1, base_v + 2))

        for ch in nd.get("children", []):
            visit(ch, world)

    ident = mat4_identity()
    for r_idx in root_nodes:
        visit(r_idx, ident)

    if abs(yaw_deg) > 1e-6:
        rad = math.radians(yaw_deg)
        cy, sy = math.cos(rad), math.sin(rad)
        for v in verts:
            x, z = v[0], v[2]
            v[0] = cy * x + sy * z
            v[2] = -sy * x + cy * z
            nx, nz = v[4], v[6]
            v[4] = cy * nx + sy * nz
            v[6] = -sy * nx + cy * nz

    return verts, indices, flipped_tris, fur_verts, emissive_verts


def normalize_mesh(verts, scale_axis, target_size):
    mn = [min(v[i] for v in verts) for i in range(3)]
    mx = [max(v[i] for v in verts) for i in range(3)]
    raw_sz = [mx[i] - mn[i] for i in range(3)]
    axis_idx = {"x": 0, "y": 1, "z": 2}[scale_axis]
    scale = target_size / raw_sz[axis_idx] if raw_sz[axis_idx] > 1e-6 else 1.0
    cx = 0.5 * (mn[0] + mx[0])
    cz = 0.5 * (mn[2] + mx[2])
    by = mn[1]
    for v in verts:
        v[0] = (v[0] - cx) * scale
        v[1] = (v[1] - by) * scale
        v[2] = (v[2] - cz) * scale
    new_mn = [min(v[i] for v in verts) for i in range(3)]
    new_mx = [max(v[i] for v in verts) for i in range(3)]
    # Clamp tiny floating-point noise at base
    if abs(new_mn[1]) < 1e-6:
        new_mn[1] = 0.0
    return new_mn, new_mx, raw_sz, scale


def make_quad():
    # Unit quad in XY plane [-0.5..0.5], normal +Z (6 indices, 4 verts)
    verts = [
        [-0.5, -0.5, 0.0, 0.0,  0.0, 0.0, 1.0, 0.0,  1.0, 1.0, 1.0, 1.0],
        [ 0.5, -0.5, 0.0, 1.0,  0.0, 0.0, 1.0, 0.0,  1.0, 1.0, 1.0, 1.0],
        [ 0.5,  0.5, 0.0, 1.0,  0.0, 0.0, 1.0, 1.0,  1.0, 1.0, 1.0, 1.0],
        [-0.5,  0.5, 0.0, 0.0,  0.0, 0.0, 1.0, 1.0,  1.0, 1.0, 1.0, 1.0],
    ]
    indices = [0, 1, 2, 0, 2, 3]
    return verts, indices, [-0.5, -0.5, 0.0], [0.5, 0.5, 0.0]


def make_box():
    # Unit cube [-0.5..0.5] x [0..1] x [-0.5..0.5] (36 indices, 24 verts)
    faces = [
        # normal, 4 corners CCW from outside
        (( 0.0,  0.0,  1.0), ((-0.5, 0.0,  0.5), ( 0.5, 0.0,  0.5), ( 0.5, 1.0,  0.5), (-0.5, 1.0,  0.5))),  # +Z
        (( 0.0,  0.0, -1.0), (( 0.5, 0.0, -0.5), (-0.5, 0.0, -0.5), (-0.5, 1.0, -0.5), ( 0.5, 1.0, -0.5))),  # -Z
        (( 1.0,  0.0,  0.0), (( 0.5, 0.0,  0.5), ( 0.5, 0.0, -0.5), ( 0.5, 1.0, -0.5), ( 0.5, 1.0,  0.5))),  # +X
        ((-1.0,  0.0,  0.0), ((-0.5, 0.0, -0.5), (-0.5, 0.0,  0.5), (-0.5, 1.0,  0.5), (-0.5, 1.0, -0.5))),  # -X
        (( 0.0,  1.0,  0.0), ((-0.5, 1.0,  0.5), ( 0.5, 1.0,  0.5), ( 0.5, 1.0, -0.5), (-0.5, 1.0, -0.5))),  # +Y
        (( 0.0, -1.0,  0.0), ((-0.5, 0.0, -0.5), ( 0.5, 0.0, -0.5), ( 0.5, 0.0,  0.5), (-0.5, 0.0,  0.5))),  # -Y
    ]
    uvs = ((0.0, 0.0), (1.0, 0.0), (1.0, 1.0), (0.0, 1.0))
    verts = []
    indices = []
    for n, corners in faces:
        base = len(verts)
        for p, uv in zip(corners, uvs):
            verts.append([p[0], p[1], p[2], uv[0], n[0], n[1], n[2], uv[1], 1.0, 1.0, 1.0, 1.0])
        indices.extend((base, base + 1, base + 2, base, base + 2, base + 3))
    return verts, indices, [-0.5, 0.0, -0.5], [0.5, 1.0, 0.5]


def make_sphere(slices=16, stacks=12):
    # Unit sphere radius 0.5 centered at (0, 0.5, 0)
    verts = []
    indices = []
    r = 0.5
    for st in range(stacks + 1):
        v = st / stacks
        phi = v * math.pi  # 0 (top +Y) to pi (bottom -Y)
        sp, cp = math.sin(phi), math.cos(phi)
        for sl in range(slices + 1):
            u = sl / slices
            theta = u * 2.0 * math.pi
            st_t, ct_t = math.sin(theta), math.cos(theta)
            nx = sp * ct_t
            ny = cp
            nz = sp * st_t
            verts.append([nx * r, 0.5 + ny * r, nz * r, u, nx, ny, nz, v, 1.0, 1.0, 1.0, 1.0])
    row = slices + 1
    for st in range(stacks):
        for sl in range(slices):
            a = st * row + sl
            b = a + 1
            c = a + row
            d = c + 1
            # Outward CCW winding
            if st > 0:
                indices.extend((a, b, c))
            if st < stacks - 1:
                indices.extend((b, d, c))
    return verts, indices, [-0.5, 0.0, -0.5], [0.5, 1.0, 0.5]


def fmt_f(x):
    if abs(x) < 1e-7:
        x = 0.0
    s = f"{x:.5f}".rstrip("0").rstrip(".")
    if s in ("", "-0"):
        s = "0"
    if "." not in s and "e" not in s:
        s += ".0"
    return s + "f"


def main():
    all_verts = []
    all_indices = []
    mesh_infos = []

    def append_mesh(name, verts, indices, mn, mx):
        first_idx = len(all_indices)
        base_v = len(all_verts)
        all_verts.extend(verts)
        all_indices.extend(i + base_v for i in indices)
        mesh_infos.append((name, first_idx, len(indices), mn, mx, len(verts)))

    # 3 procedural primitive meshes
    qv, qi, qmn, qmx = make_quad()
    append_mesh("MESH_QUAD", qv, qi, qmn, qmx)
    bv, bi, bmn, bmx = make_box()
    append_mesh("MESH_BOX", bv, bi, bmn, bmx)
    sv, si, smn, smx = make_sphere()
    append_mesh("MESH_SPHERE", sv, si, smn, smx)

    # 8 Sculta-exported .glb meshes
    for enum_name, filename, scale_axis, target_size, yaw_deg in ASSET_SPECS:
        path = os.path.join(SCRIPT_DIR, filename)
        verts, indices, flipped, fur_v, em_v = load_glb_geometry(path, yaw_deg=yaw_deg)
        mn, mx, raw_sz, scale = normalize_mesh(verts, scale_axis, target_size)
        append_mesh(enum_name, verts, indices, mn, mx)
        print(
            f"{enum_name:18s} verts={len(verts):5d} tris={len(indices)//3:5d} "
            f"raw=({raw_sz[0]:.2f},{raw_sz[1]:.2f},{raw_sz[2]:.2f}) s={scale:.3f} "
            f"box=({mn[0]:.2f},{mn[1]:.2f},{mn[2]:.2f})..({mx[0]:.2f},{mx[1]:.2f},{mx[2]:.2f}) "
            f"flipped={flipped} fur_v={fur_v} em_v={em_v}"
        )

    # 4 articulated cat part meshes (keep exact joint pivots)
    for enum_name, filename in CAT_PART_SPECS:
        path = os.path.join(SCRIPT_DIR, filename)
        verts, indices, flipped, fur_v, em_v = load_glb_geometry(path, yaw_deg=0.0)
        mn = [1e30, 1e30, 1e30]
        mx = [-1e30, -1e30, -1e30]
        for v in verts:
            v[0] *= CAT_PART_SCALE
            v[1] *= CAT_PART_SCALE
            v[2] *= CAT_PART_SCALE
            for k in range(3):
                mn[k] = min(mn[k], v[k])
                mx[k] = max(mx[k], v[k])
        append_mesh(enum_name, verts, indices, mn, mx)
        print(
            f"{enum_name:18s} verts={len(verts):5d} tris={len(indices)//3:5d} "
            f"s={CAT_PART_SCALE:.3f} box=({mn[0]:.2f},{mn[1]:.2f},{mn[2]:.2f})..({mx[0]:.2f},{mx[1]:.2f},{mx[2]:.2f}) "
            f"flipped={flipped} fur_v={fur_v} em_v={em_v}"
        )

    # 6 articulated rat part meshes (keep exact joint pivots)
    for enum_name, filename in RAT_PART_SPECS:
        path = os.path.join(SCRIPT_DIR, filename)
        verts, indices, flipped, fur_v, em_v = load_glb_geometry(path, yaw_deg=0.0)
        mn = [1e30, 1e30, 1e30]
        mx = [-1e30, -1e30, -1e30]
        for v in verts:
            v[0] *= RAT_PART_SCALE
            v[1] *= RAT_PART_SCALE
            v[2] *= RAT_PART_SCALE
            for k in range(3):
                mn[k] = min(mn[k], v[k])
                mx[k] = max(mx[k], v[k])
        append_mesh(enum_name, verts, indices, mn, mx)
        print(
            f"{enum_name:18s} verts={len(verts):5d} tris={len(indices)//3:5d} "
            f"s={RAT_PART_SCALE:.3f} box=({mn[0]:.2f},{mn[1]:.2f},{mn[2]:.2f})..({mx[0]:.2f},{mx[1]:.2f},{mx[2]:.2f}) "
            f"flipped={flipped} fur_v={fur_v} em_v={em_v}"
        )

    print(f"TOTAL: verts={len(all_verts)} indices={len(all_indices)} tris={len(all_indices)//3}")

    lines = [
        "#ifndef RAT_MESHES_H",
        "#define RAT_MESHES_H",
        "#include <stdint.h>",
        "",
        "/* Auto-generated by rat_assets/bake_meshes.py from Sculta .glb exports.",
        " * Colors: glTF linear baseColorFactor converted to sRGB (UNORM swapchain).",
        " * Axes:   Y-up, base min_y == 0.0 (MESH_QUAD centered in XY), facing +Z.",
        " * Flags:  0.0 = fixed color, 1.0 = tintable (mat name starts with \"fur_\"), 2.0 = emissive.",
        " */",
        "",
        "typedef struct RatVertex {",
        "    float px, py, pz, u;       /* Y-up, base min_y == 0.0, facing +Z */",
        "    float nx, ny, nz, v;       /* unit outward normal */",
        "    float r, g, b, flags;      /* RGB 0..1; flags: 0=fixed, 1=tintable (mat starts with \"fur_\"), 2=emissive */",
        "} RatVertex; /* 48 bytes */",
        "",
        "typedef enum RatMeshId {",
        *[f"    {name} = {idx}," for idx, (name, *_rest) in enumerate(mesh_infos)],
        "    MESH_COUNT",
        "} RatMeshId;",
        "",
        "typedef struct RatMeshInfo {",
        "    uint32_t first_index;",
        "    uint32_t index_count;",
        "    float    min_xyz[3];",
        "    float    max_xyz[3];",
        "} RatMeshInfo;",
        "",
        f"static const RatVertex kRatVertices[{len(all_verts)}] = {{",
    ]

    for v in all_verts:
        vals = ", ".join(fmt_f(x) for x in v)
        lines.append(f"    {{{vals}}},")
    lines.append("};")
    lines.append("")
    lines.append(f"static const uint32_t kRatIndices[{len(all_indices)}] = {{")
    for i in range(0, len(all_indices), 12):
        chunk = ", ".join(str(x) for x in all_indices[i:i + 12])
        lines.append(f"    {chunk},")
    lines.append("};")
    lines.append("")
    lines.append("static const RatMeshInfo kRatMeshes[MESH_COUNT] = {")
    for name, first_idx, idx_cnt, mn, mx, _vc in mesh_infos:
        lines.append(
            f"    /* {name:18s} */ {{ {first_idx:6d}u, {idx_cnt:5d}u, "
            f"{{ {fmt_f(mn[0])}, {fmt_f(mn[1])}, {fmt_f(mn[2])} }}, "
            f"{{ {fmt_f(mx[0])}, {fmt_f(mx[1])}, {fmt_f(mx[2])} }} }},"
        )
    lines.append("};")
    lines.append("")
    lines.append("#endif")
    lines.append("")

    with open(OUT_HEADER, "w", encoding="utf-8") as f:
        f.write("\n".join(lines))
    sz_mb = os.path.getsize(OUT_HEADER) / (1024 * 1024)
    print(f"Wrote {OUT_HEADER} ({sz_mb:.2f} MiB)")


if __name__ == "__main__":
    main()
