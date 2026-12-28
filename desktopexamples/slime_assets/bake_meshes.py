#!/usr/bin/env python3
"""Pure-stdlib glTF 2.0 (.glb) baker -> C11 header slime_meshes.h for DEWDROP NET.

Vertex layout (48 bytes):
  pos_u     : xyz (Y-up, base min_y == 0.0, facing +Z), u
  nrm_v     : xyz (unit outward normal), v
  col_flags : rgb (sRGB 0..1), flags:
                0.0 = fixed material
                1.0 = jelly body (mat name starts with "jelly_") -> Fresnel/SSS!
                2.0 = emissive (mat name starts with "glow_")
                3.0 = foliage (mat name starts with "leaf_" or "bush_") -> wind sway!
"""

import json
import math
import os
import struct

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
OUT_HEADER = os.path.join(SCRIPT_DIR, "slime_meshes.h")

# (enum_name, filename, scale_axis, target_size)
ASSET_SPECS = [
    ("MESH_SLIME_DEW",    "slime_dew.glb",    "y", 0.90),
    ("MESH_SLIME_HONEY",  "slime_honey.glb",  "y", 0.92),
    ("MESH_SLIME_BUBBLE", "slime_bubble.glb", "y", 0.95),
    ("MESH_SLIME_STAR",   "slime_star.glb",   "y", 1.05),
    ("MESH_NET_COILED",   "net_coiled.glb",   "y", 0.62),
    ("MESH_NET_OPEN",     "net_open.glb",     "x", 2.40),
    ("MESH_BERRY",        "berry.glb",        "y", 0.36),
    ("MESH_DEW_GEM",      "dew_gem.glb",      "y", 0.42),
    ("MESH_TREE_OAK",     "tree_oak.glb",     "y", 5.80),
    ("MESH_BOULDER",      "boulder.glb",      "x", 2.10),
    ("MESH_FENCE",        "fence_post.glb",   "x", 3.10),
    ("MESH_COTTAGE",      "cottage.glb",      "y", 5.40),
    ("MESH_LANTERN",      "lantern_post.glb", "y", 2.65),
    ("MESH_LILY_PAD",     "lily_pad.glb",     "x", 1.35),
    ("MESH_SHRINE",       "shrine.glb",       "y", 2.85),
    ("MESH_BUSH_BERRY",   "bush_berry.glb",   "y", 1.15),
    ("MESH_GRASS_TUFT",   "grass_tuft.glb",   "y", 0.65),
    ("MESH_MUSHROOMS",    "mushroom_cluster.glb", "y", 0.68),
    ("MESH_PINE_TREE",    "pine_tree.glb",    "y", 6.80),
    ("MESH_ARCH_GATE",    "arch_gate.glb",    "y", 3.95),
    ("MESH_FLOWERS",      "flower_patch.glb", "y", 0.56),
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
    t = node.get("translation", [0.0, 0.0, 0.0])
    q = node.get("rotation", [0.0, 0.0, 0.0, 1.0])
    s = node.get("scale", [1.0, 1.0, 1.0])
    return quat_to_mat4(q, t, s)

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
    if nl.startswith("jelly_"):
        return 1.0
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

def builtin_sphere(segs=14, rings=10):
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
        print(f"  {enum_name:20s}: {len(v):5d} verts, {len(i)//3:5d} tris")

    with open(OUT_HEADER, "w") as f:
        f.write("#ifndef SLIME_MESHES_H\n#define SLIME_MESHES_H\n#include <stdint.h>\n\n")
        f.write("/* Auto-generated by slime_assets/bake_meshes.py from Sculta .glb exports. */\n\n")
        f.write("typedef struct SlimeVertex {\n")
        f.write("    float px, py, pz, u;\n")
        f.write("    float nx, ny, nz, v;\n")
        f.write("    float r, g, b, flags; /* 0=fixed, 1=jelly, 2=emissive, 3=foliage */\n")
        f.write("} SlimeVertex;\n\n")
        f.write("typedef enum SlimeMeshId {\n")
        for idx, nm in enumerate(names):
            f.write(f"    {nm} = {idx},\n")
        f.write("    MESH_COUNT\n} SlimeMeshId;\n\n")
        f.write("typedef struct SlimeMeshInfo {\n")
        f.write("    uint32_t first_index;\n    uint32_t index_count;\n")
        f.write("    float min_xyz[3];\n    float max_xyz[3];\n} SlimeMeshInfo;\n\n")
        f.write(f"static const SlimeVertex kSlimeVertices[{len(all_verts)}] = {{\n")
        for v in all_verts:
            f.write("    {" + ", ".join(f"{float(x):.5f}f" for x in v) + "},\n")
        f.write("};\n\n")
        f.write(f"static const uint32_t kSlimeIndices[{len(all_idxs)}] = {{\n")
        for k in range(0, len(all_idxs), 16):
            f.write("    " + ", ".join(str(x) + "u" for x in all_idxs[k:k+16]) + ",\n")
        f.write("};\n\n")
        f.write("static const SlimeMeshInfo kSlimeMeshInfo[MESH_COUNT] = {\n")
        for bi, ic, mn, mx in infos:
            f.write(f"    {{{bi}u, {ic}u, {{{mn[0]:.4f}f, {mn[1]:.4f}f, {mn[2]:.4f}f}}, {{{mx[0]:.4f}f, {mx[1]:.4f}f, {mx[2]:.4f}f}}}},\n")
        f.write("};\n\n#endif\n")
    print(f"Wrote {OUT_HEADER}: {len(all_verts)} verts, {len(all_idxs)//3} tris")

if __name__ == "__main__":
    main()
