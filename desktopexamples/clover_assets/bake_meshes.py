#!/usr/bin/env python3
"""Pure-stdlib glTF 2.0 (.glb) baker -> C11 header clover_meshes.h for CLOVER HAVEN.

Vertex layout (48 bytes):
  pos_u     : xyz (Y-up, base min_y == 0.0, facing +Z), u
  nrm_v     : xyz (unit outward normal), v
  col_flags : rgb (sRGB 0..1), flags:
                0.0 = fixed material
                1.0 = water / soft ripple
                2.0 = emissive (mat name starts with "glow_")
                3.0 = foliage (mat name starts with "leaf_" or "bush_") -> wind sway!
"""

import json
import math
import os
import struct

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
OUT_HEADER = os.path.join(SCRIPT_DIR, "clover_meshes.h")

# (enum_name, filename, scale_axis, target_size)
ASSET_SPECS = [
    ("MESH_PLAYER",         "player.glb",          "y", 1.55),
    ("MESH_RABBIT",         "animal_rabbit.glb",   "y", 1.62),
    ("MESH_CAT",            "animal_cat.glb",      "y", 1.44),
    ("MESH_DOG",            "animal_dog.glb",      "y", 1.42),
    ("MESH_BEAR",           "animal_bear.glb",     "y", 1.62),
    ("MESH_FOX",            "animal_fox.glb",      "y", 1.48),
    ("MESH_FROG",           "animal_frog.glb",     "y", 1.24),
    ("MESH_COTTAGE",        "cottage.glb",         "y", 5.60),
    ("MESH_SHOP_STALL",     "shop_stall.glb",      "y", 3.10),
    ("MESH_BRIDGE",         "bridge.glb",          "x", 6.20),
    ("MESH_TREE_OAK",       "tree_oak.glb",        "y", 5.60),
    ("MESH_TREE_PINE",      "tree_pine.glb",       "y", 6.40),
    ("MESH_TREE_BLOSSOM",   "tree_blossom.glb",    "y", 5.40),
    ("MESH_FENCE",          "fence.glb",           "x", 2.80),
    ("MESH_LANTERN",        "lantern.glb",         "y", 2.55),
    ("MESH_BOULDER",        "boulder.glb",         "x", 2.00),
    ("MESH_FLOWERS",        "flowers.glb",         "y", 0.56),
    ("MESH_GRASS_TUFT",     "grass_tuft.glb",      "y", 0.58),
    ("MESH_BENCH",          "bench.glb",           "x", 2.15),
    ("MESH_PICNIC",         "picnic.glb",          "x", 2.65),
    ("MESH_PLANTER",        "planter.glb",         "x", 1.68),
    ("MESH_MAILBOX",        "mailbox.glb",         "y", 1.48),
    ("MESH_SIGNPOST",       "signpost.glb",        "y", 1.88),
    ("MESH_CAMPFIRE",       "campfire.glb",        "x", 1.65),
    ("MESH_SOIL_PLOT",      "soil_plot.glb",       "x", 1.78),
    ("MESH_CROP_SPROUT",    "crop_sprout.glb",     "y", 0.42),
    ("MESH_CROP_CARROT",    "crop_carrot.glb",     "y", 0.86),
    ("MESH_CROP_STRAWBERRY","crop_strawberry.glb", "y", 0.62),
    ("MESH_CROP_PUMPKIN",   "crop_pumpkin.glb",    "y", 0.78),
    ("MESH_CROP_SUNFLOWER", "crop_sunflower.glb",  "y", 1.38),
    ("MESH_CROP_TOMATO",    "crop_tomato.glb",     "y", 1.12),
    ("MESH_CROP_TURNIP",    "crop_turnip.glb",     "y", 0.78),
    ("MESH_WATERING_CAN",   "watering_can.glb",    "y", 0.42),
]

COMPONENT_FMT = {
    5120: ("b", 1), 5121: ("B", 1), 5122: ("h", 2),
    5123: ("H", 2), 5125: ("I", 4), 5126: ("f", 4),
}
TYPE_COUNT = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT2": 4, "MAT3": 9, "MAT4": 16}

def lin_to_srgb(c):
    c = max(0.0, min(1.0, float(c)))
    if c <= 0.0031308:
        return c * 12.92
    return 1.055 * (c ** (1.0 / 2.2)) - 0.055

def load_glb(path):
    with open(path, "rb") as f:
        magic, version, total_len = struct.unpack("<4sII", f.read(12))
        assert magic == b"glTF", f"Not a GLB: {path}"
        pos = 12
        gltf = None
        bin_data = b""
        while pos < total_len:
            clen, ctype = struct.unpack("<II", f.read(8))
            chunk = f.read(clen)
            pos += 8 + clen
            if ctype == 0x4E4F534A:
                gltf = json.loads(chunk.decode("utf-8"))
            elif ctype == 0x004E4942:
                bin_data = chunk
    return gltf, bin_data

def read_accessor(gltf, bin_data, idx):
    acc = gltf["accessors"][idx]
    bv = gltf["bufferViews"][acc["bufferView"]]
    fmt_c, sz = COMPONENT_FMT[acc["componentType"]]
    cnt = TYPE_COUNT[acc["type"]]
    count = acc["count"]
    stride = bv.get("byteStride", sz * cnt)
    base = bv.get("byteOffset", 0) + acc.get("byteOffset", 0)
    out = []
    for i in range(count):
        off = base + i * stride
        vals = struct.unpack_from("<" + fmt_c * cnt, bin_data, off)
        out.append(vals if cnt > 1 else vals[0])
    return out

def mat4_mul(a, b):
    r = [0.0] * 16
    for c in range(4):
        for row in range(4):
            r[c * 4 + row] = sum(a[k * 4 + row] * b[c * 4 + k] for k in range(4))
    return r

def mat4_identity():
    return [1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1]

def quat_to_mat4(q, t, s):
    x, y, z, w = q
    sx, sy, sz = s
    tx, ty, tz = t
    xx, yy, zz = x*x, y*y, z*z
    xy, xz, yz = x*y, x*z, y*z
    wx, wy, wz = w*x, w*y, w*z
    return [
        (1 - 2*(yy + zz)) * sx, (2*(xy + wz)) * sx,     (2*(xz - wy)) * sx,     0.0,
        (2*(xy - wz)) * sy,     (1 - 2*(xx + zz)) * sy, (2*(yz + wx)) * sy,     0.0,
        (2*(xz + wy)) * sz,     (2*(yz - wx)) * sz,     (1 - 2*(xx + yy)) * sz, 0.0,
        tx, ty, tz, 1.0,
    ]

def node_local_mat(node):
    if "matrix" in node:
        return list(node["matrix"])
    return quat_to_mat4(
        node.get("rotation", [0.0, 0.0, 0.0, 1.0]),
        node.get("translation", [0.0, 0.0, 0.0]),
        node.get("scale", [1.0, 1.0, 1.0]),
    )

def xform_pt(m, p):
    x, y, z = p
    return (
        m[0]*x + m[4]*y + m[8]*z + m[12],
        m[1]*x + m[5]*y + m[9]*z + m[13],
        m[2]*x + m[6]*y + m[10]*z + m[14],
    )

def xform_nrm(m, n):
    x, y, z = n
    nx = m[0]*x + m[4]*y + m[8]*z
    ny = m[1]*x + m[5]*y + m[9]*z
    nz = m[2]*x + m[6]*y + m[10]*z
    l = math.sqrt(nx*nx + ny*ny + nz*nz)
    return (nx/l, ny/l, nz/l) if l > 1e-8 else (0.0, 1.0, 0.0)

def mat_flags(name, mat):
    nl = (name or "").lower()
    em = mat.get("emissiveFactor", [0, 0, 0])
    if nl.startswith("glow_") or max(em) > 0.05:
        return 2.0
    if nl.startswith("leaf_") or nl.startswith("bush_"):
        return 3.0
    return 0.0

def extract_glb(path, scale_axis, target_size):
    gltf, bin_data = load_glb(path)
    nodes = gltf.get("nodes", [])
    meshes = gltf.get("meshes", [])
    mats = gltf.get("materials", [])
    verts = []
    idxs = []

    def visit(ni, parent_m):
        node = nodes[ni]
        wm = mat4_mul(parent_m, node_local_mat(node))
        if "mesh" in node:
            mesh = meshes[node["mesh"]]
            for prim in mesh.get("primitives", []):
                attrs = prim.get("attributes", {})
                if "POSITION" not in attrs:
                    continue
                pos = read_accessor(gltf, bin_data, attrs["POSITION"])
                nrm = read_accessor(gltf, bin_data, attrs["NORMAL"]) if "NORMAL" in attrs else [(0,1,0)] * len(pos)
                uv  = read_accessor(gltf, bin_data, attrs["TEXCOORD_0"]) if "TEXCOORD_0" in attrs else [(0,0)] * len(pos)
                ind = read_accessor(gltf, bin_data, prim["indices"]) if "indices" in prim else list(range(len(pos)))

                mi = prim.get("material", None)
                mat = mats[mi] if mi is not None and mi < len(mats) else {}
                pbr = mat.get("pbrMetallicRoughness", {})
                bcf = pbr.get("baseColorFactor", [0.85, 0.85, 0.85, 1.0])
                col = (lin_to_srgb(bcf[0]), lin_to_srgb(bcf[1]), lin_to_srgb(bcf[2]))
                flg = mat_flags(mat.get("name", ""), mat)

                base_v = len(verts)
                for i in range(len(pos)):
                    px, py, pz = xform_pt(wm, pos[i])
                    nx, ny, nz = xform_nrm(wm, nrm[i])
                    u, v = uv[i]
                    verts.append([px, py, pz, u, nx, ny, nz, v, col[0], col[1], col[2], flg])
                for k in ind:
                    idxs.append(base_v + int(k))
        for ch in node.get("children", []):
            visit(ch, wm)

    scene_idx = gltf.get("scene", 0)
    roots = gltf.get("scenes", [{"nodes": list(range(len(nodes)))}])[scene_idx].get("nodes", [])
    for r in roots:
        visit(r, mat4_identity())

    xs = [v[0] for v in verts]
    ys = [v[1] for v in verts]
    zs = [v[2] for v in verts]
    cx = 0.5 * (min(xs) + max(xs))
    cz = 0.5 * (min(zs) + max(zs))
    min_y = min(ys)
    span = {"x": max(xs)-min(xs), "y": max(ys)-min(ys), "z": max(zs)-min(zs)}[scale_axis]
    sc = target_size / max(span, 1e-6)
    for v in verts:
        v[0] = (v[0] - cx) * sc
        v[1] = (v[1] - min_y) * sc
        v[2] = (v[2] - cz) * sc
    return verts, idxs

def builtin_quad():
    return (
        [
            [-0.5, -0.5, 0.0, 0.0, 0,0,1, 0.0, 1,1,1, 0.0],
            [ 0.5, -0.5, 0.0, 1.0, 0,0,1, 0.0, 1,1,1, 0.0],
            [ 0.5,  0.5, 0.0, 1.0, 0,0,1, 1.0, 1,1,1, 0.0],
            [-0.5,  0.5, 0.0, 0.0, 0,0,1, 1.0, 1,1,1, 0.0],
        ],
        [0, 1, 2, 0, 2, 3],
    )

def builtin_sphere(segs=12, rings=8):
    verts, idxs = [], []
    for r in range(rings + 1):
        v = r / rings
        phi = v * math.pi
        for s in range(segs + 1):
            u = s / segs
            th = u * math.pi * 2.0
            nx = math.sin(phi) * math.cos(th)
            ny = math.cos(phi)
            nz = math.sin(phi) * math.sin(th)
            verts.append([nx*0.5, ny*0.5 + 0.5, nz*0.5, u, nx, ny, nz, v, 1,1,1, 0.0])
    stride = segs + 1
    for r in range(rings):
        for s in range(segs):
            a = r * stride + s
            b = a + 1
            c = a + stride
            d = c + 1
            idxs.extend([a, c, b, b, c, d])
    return verts, idxs

def main():
    all_verts, all_idxs, infos = [], [], []
    names = ["MESH_QUAD", "MESH_SPHERE"]

    def add_mesh(verts, idxs):
        base_v = len(all_verts)
        base_i = len(all_idxs)
        all_verts.extend(verts)
        all_idxs.extend([base_v + k for k in idxs])
        xs = [v[0] for v in verts]; ys = [v[1] for v in verts]; zs = [v[2] for v in verts]
        infos.append((base_i, len(idxs), (min(xs), min(ys), min(zs)), (max(xs), max(ys), max(zs))))

    add_mesh(*builtin_quad())
    add_mesh(*builtin_sphere())

    for enum_name, fname, axis, target in ASSET_SPECS:
        p = os.path.join(SCRIPT_DIR, fname)
        v, i = extract_glb(p, axis, target)
        add_mesh(v, i)
        names.append(enum_name)
        print(f"  {enum_name:22s}: {len(v):5d} verts, {len(i)//3:5d} tris")

    with open(OUT_HEADER, "w") as f:
        f.write("#ifndef CLOVER_MESHES_H\n#define CLOVER_MESHES_H\n#include <stdint.h>\n\n")
        f.write("/* Auto-generated by clover_assets/bake_meshes.py from Sculta 0.5.1 .glb exports. */\n\n")
        f.write("typedef struct CloverVertex {\n")
        f.write("    float px, py, pz, u;\n")
        f.write("    float nx, ny, nz, v;\n")
        f.write("    float r, g, b, flags; /* 0=fixed, 2=emissive, 3=foliage */\n")
        f.write("} CloverVertex;\n\n")
        f.write("typedef enum CloverMeshId {\n")
        for idx, nm in enumerate(names):
            f.write(f"    {nm} = {idx},\n")
        f.write("    MESH_COUNT\n} CloverMeshId;\n\n")
        f.write("typedef struct CloverMeshInfo {\n")
        f.write("    uint32_t first_index;\n    uint32_t index_count;\n")
        f.write("    float min_xyz[3];\n    float max_xyz[3];\n} CloverMeshInfo;\n\n")
        f.write(f"static const CloverVertex kCloverVertices[{len(all_verts)}] = {{\n")
        for v in all_verts:
            f.write("    {" + ", ".join(f"{float(x):.5f}f" for x in v) + "},\n")
        f.write("};\n\n")
        f.write(f"static const uint32_t kCloverIndices[{len(all_idxs)}] = {{\n")
        for k in range(0, len(all_idxs), 16):
            f.write("    " + ", ".join(str(x) + "u" for x in all_idxs[k:k+16]) + ",\n")
        f.write("};\n\n")
        f.write("static const CloverMeshInfo kCloverMeshInfo[MESH_COUNT] = {\n")
        for bi, ic, mn, mx in infos:
            f.write(f"    {{{bi}u, {ic}u, {{{mn[0]:.4f}f, {mn[1]:.4f}f, {mn[2]:.4f}f}}, {{{mx[0]:.4f}f, {mx[1]:.4f}f, {mx[2]:.4f}f}}}},\n")
        f.write("};\n\n#endif\n")
    print(f"Wrote {OUT_HEADER}: {len(all_verts)} verts, {len(all_idxs)//3} tris")

if __name__ == "__main__":
    main()
