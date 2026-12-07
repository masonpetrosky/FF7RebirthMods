"""Stage 0 check: rebuild a vertex-shader draw's clip positions from its raw inputs and compare with RenderDoc.

check_vs_draw.py DUMP_DIR   (an eid_<n> folder written by rdc_meshdispatch.py with RDC_SAVEBUF and RDC_MSOUT)

Skinned draws (they bind BoneMatrices; Unreal 4.26's GPU skin vertex factory, Kalm base pass event 12361):
  bone rows  B_k[r] = BoneMatrices[4 * index_k + r].xyz  (r = 0..3; ATTRIBUTE3 indices, ATTRIBUTE4 weights)
  skinned    = [position, 1] x sum_k weight_k * B_k     (a 4x3 matrix per bone, row 3 = translation)
  translated = skinned x Primitive_LocalToWorld (rows 0-2) + LocalToWorld row 3 + View_PreViewTranslation
Static draws (local vertex factory): translated = [position, 1] x LocalToWorld + View_PreViewTranslation, with
LocalToWorld from the Primitive constant buffer when the draw has one.
Then clip = translated (row vector) x View_TranslatedWorldToClip.
"""
import json
import os
import struct
import sys

import numpy as np

dump = sys.argv[1]
bindings = json.load(open(os.path.join(dump, "bindings.json")))
ia = json.load(open(os.path.join(dump, "ia.json")))
msout = json.load(open(os.path.join(dump, "msout.json")))

FORMATS = {  # RenderDoc format name -> numpy dtype, components, scale (None = integer, 1/255 = UNORM8 ...)
    "R32G32B32_FLOAT": (np.float32, 3, 1.0), "R32G32B32A32_FLOAT": (np.float32, 4, 1.0),
    "R32G32_FLOAT": (np.float32, 2, 1.0), "R16G16_FLOAT": (np.float16, 2, 1.0),
    "R16G16B16A16_FLOAT": (np.float16, 4, 1.0), "R8G8B8A8_UINT": (np.uint8, 4, None),
    "R16G16B16A16_UINT": (np.uint16, 4, None), "R8G8B8A8_UNORM": (np.uint8, 4, 1 / 255.0),
    "R16G16B16A16_UNORM": (np.uint16, 4, 1 / 65535.0), "R32G32B32A32_UINT": (np.uint32, 4, None),
    "R32_UINT": (np.uint32, 1, None),
}


def cb(stage, name):
    for r in bindings:
        if r["kind"] == "CBV" and r["stage"] == stage and r["name"].strip("$") == name:
            return open(os.path.join(dump, r["file"]), "rb").read()
    return None


def srv_bytes(stage, name):
    for r in bindings:
        if r["kind"] == "SRV" and r["stage"] == stage and r["name"] == name:
            data = open(os.path.join(dump, r["file"]), "rb").read()
            start, size = int(r["byteOffset"]), int(r["byteSize"])
            return data[start:start + size] if size else data[start:]
    return None


vbs = {vb["slot"]: (open(os.path.join(dump, vb["file"]), "rb").read() if "file" in vb else b"", vb["byteStride"])
       for vb in ia["vbuffers"]}


def attribute(name, vertices):
    """Values of one vertex input for the given vertex indices, as float64 (or int64 for integer formats)."""
    a = next(x for x in ia["inputs"] if x["name"] == name)
    if a["format"] not in FORMATS:
        sys.exit(f"unhandled format {a['format']} for {name}")
    dtype, n, scale = FORMATS[a["format"]]
    data, stride = vbs[a["slot"]]
    item = np.dtype(dtype).itemsize * n
    raw = np.frombuffer(data, np.uint8)
    rows = np.stack([raw[v * stride + a["byteOffset"]:v * stride + a["byteOffset"] + item] for v in vertices])
    values = rows.copy().view(dtype).reshape(len(vertices), n)
    return values.astype(np.int64) if scale is None else values.astype(np.float64) * scale


ib = ia["ibuffer"]
index_dtype = np.uint16 if ib["byteStride"] == 2 else np.uint32
indices = np.frombuffer(open(os.path.join(dump, ib["file"]), "rb").read(), index_dtype)
draw = indices[ia["indexOffset"]:ia["indexOffset"] + ia["numIndices"]].astype(np.int64) + ia["baseVertex"]
unique = np.unique(draw)

view = cb("Vertex", "View")
to_clip = np.frombuffer(view, np.float32, 16, 0).reshape(4, 4).astype(np.float64)
pre_view = np.frombuffer(view, np.float32, 3, 1248).astype(np.float64)
scene = srv_bytes("Vertex", "View_PrimitiveSceneData")
if scene is not None:
    # Unreal's GPU scene: the per-instance ATTRIBUTE13 is the primitive ID, 28 float4 rows per primitive in this
    # game, LocalToWorld = rows 0-3 (PreviousLocalToWorld rows 10-13)
    primitive_id = int(attribute("ATTRIBUTE13", [0])[0, 0])
    rows4 = np.frombuffer(scene, np.float32).reshape(-1, 4)
    local_to_world = rows4[primitive_id * 28:primitive_id * 28 + 4].astype(np.float64)
    print(f"GPU scene primitive {primitive_id}")
else:
    primitive = cb("Vertex", "Primitive")
    local_to_world = np.frombuffer(primitive, np.float32, 16, 0).reshape(4, 4).astype(np.float64)

position = attribute("ATTRIBUTE0", unique)[:, :3]
bones = srv_bytes("Vertex", "BoneMatrices")
if bones is not None:
    rows = np.frombuffer(bones, np.float32).reshape(-1, 4)[:, :3].astype(np.float64)
    index = attribute("ATTRIBUTE3", unique)
    weight = attribute("ATTRIBUTE4", unique)
    skinned = np.zeros((len(unique), 3))
    for k in range(4):
        m = rows[(4 * index[:, k])[:, None] + np.arange(4)[None, :]]  # (n, 4 rows, 3)
        skinned += weight[:, k:k + 1] * (np.einsum("ni,nij->nj", position, m[:, :3, :]) + m[:, 3, :])
    local = skinned
    kind = f"skinned, {len(rows) // 4} bones in the view, weight sums {weight.sum(1).min():.4f}..{weight.sum(1).max():.4f}"
else:
    local = position
    kind = "static"
translated = local @ local_to_world[:3, :3] + local_to_world[3, :3] + pre_view
clip = np.hstack([translated, np.ones((len(unique), 1))]) @ to_clip
mine = dict(zip(unique.tolist(), clip))

stride = int(msout["vertexByteStride"])
ms_vertices = open(os.path.join(dump, "msout_vertices.bin"), "rb").read()
if msout["indexResourceId"] == msout["vertexResourceId"] and int(msout["indexByteOffset"]) > int(msout["vertexByteOffset"]):
    ms_vertices = ms_vertices[:int(msout["indexByteOffset"]) - int(msout["vertexByteOffset"])]
ms_pos = np.frombuffer(ms_vertices[:len(ms_vertices) // stride * stride], np.uint8).reshape(-1, stride)[:, :16]
ms_pos = ms_pos.copy().view(np.float32).reshape(-1, 4).astype(np.float64)
ms_idx_dtype = np.uint16 if int(msout["indexByteStride"]) == 2 else np.uint32
ms_idx = np.frombuffer(open(os.path.join(dump, "msout_indices.bin"), "rb").read(), ms_idx_dtype).astype(np.int64)
ms_idx = ms_idx[:len(draw)] + int(msout["baseVertex"])

theirs = ms_pos[ms_idx]
ours = np.array([mine[v] for v in draw])
diff = np.abs(ours - theirs).max(axis=1)
scale = np.abs(theirs).max(axis=1)
print(f"{os.path.basename(dump)}: {kind}; {len(draw)} indices, {len(unique)} vertices")
print(f"LocalToWorld translation {local_to_world[3, :3].round(1).tolist()}, PreViewTranslation {pre_view.round(1).tolist()}")
print(f"largest clip difference {diff.max():.6g} (relative {np.max(diff / np.maximum(scale, 1e-6)):.3g}); "
      f"median {np.median(diff):.3g}")
print("PASS" if np.max(diff / np.maximum(scale, 1e-6)) < 1e-4 else "FAIL")
