"""Stage 0 check: decode one of the game's mesh-shader dispatches from its raw buffers and compare with RenderDoc.

check_meshlet_decode.py DUMP_DIR   (an eid_<n> folder written by rdc_meshdispatch.py with RDC_SAVEBUF and RDC_MSOUT)

The environment's mesh shader (MainInBasePass, e.g. Kalm event 11450) draws one meshlet per thread group:
  entry    = BatchedMeshlets[BatchedMeshletsOffset0[Counts.y] + groupID.y * 64 + groupID.x]   (uint2; groups at or
             past RearrangedIndirectDispatchMeshInstanceCount[Counts.y] output one zero triangle)
  meshlet  = entry.x & 0xFFFFFF, group = (entry.x >> 24) - Counts.x, control point = entry.y & 0xFFFFF
  Meshlets[group][meshlet] = {vertex count, vertex offset, triangle count, triangle offset}
  triangle = PrimitiveIndices[group][triangle offset + i]: three 10-bit local vertex indices
  vertex   = Positions[group][3 v .. 3 v + 2] with v = UniqueVertexIndices[group][vertex offset + i]
  ControlPoints[group][cp] (32 bytes): +4 float3 position, +16 float4 rotation quaternion (no scale)
  translated world = rotate(q, vertex) + cp position + RenderDataPositions[group] + MassiveEnvironmentOrigin.xyz
                     + View_PreViewTranslation;  clip = translated world (row vector) x View_TranslatedWorldToClip
Prints how far the decoded clip positions and triangles are from RenderDoc's mesh shader output.
"""
import json
import os
import sys

import numpy as np

dump = sys.argv[1]
bindings = json.load(open(os.path.join(dump, "bindings.json")))
msout = json.load(open(os.path.join(dump, "msout.json")))


def view_bytes(record):
    data = open(os.path.join(dump, record["file"]), "rb").read()
    start = int(record["byteOffset"])
    size = int(record["byteSize"])
    return data[start:start + size] if size else data[start:]


def srv(name):
    """{array element: bytes of the view} for an SRV (arrays have several elements)."""
    found = {r["element"]: view_bytes(r) for r in bindings if r["kind"] == "SRV" and r["name"] == name}
    if not found:
        sys.exit(f"no saved SRV {name}")
    return found


def cb(name):
    for r in bindings:
        if r["kind"] == "CBV" and r["name"].strip("$") == name and r["stage"] == "Mesh":
            return open(os.path.join(dump, r["file"]), "rb").read()
    sys.exit(f"no saved CBV {name}")


g = cb("Globals")
origin = np.frombuffer(g, np.float32, 3, 0).astype(np.float64)
counts = np.frombuffer(g, np.int32, 4, 400)
view = cb("View")
to_clip = np.frombuffer(view, np.float32, 16, 0).reshape(4, 4).astype(np.float64)
pre_view = np.frombuffer(view, np.float32, 3, 1248).astype(np.float64)
groups_cb = cb("MassiveEnvironmentRenderingGroups")
group_pos = np.frombuffer(groups_cb, np.float32, 128 * 4, 0).reshape(128, 4)[:, :3].astype(np.float64)
print(f"Counts {counts.tolist()}, origin {origin.tolist()}, PreViewTranslation {pre_view.tolist()}")

batched = np.frombuffer(srv("BatchedMeshletsSRV")[0], np.uint32).reshape(-1, 2)
offset0 = np.frombuffer(srv("BatchedMeshletsOffset0")[0], np.uint32)
active = np.frombuffer(srv("RearrangedIndirectDispatchMeshInstanceCountSRV")[0], np.uint32)
cps = {k: v for k, v in srv("ControlPointsSRVs").items()}
meshlets = {k: np.frombuffer(v, np.uint32).reshape(-1, 4) for k, v in srv("MeshletsSRVs").items()}
uvi = {k: np.frombuffer(v, np.uint32) for k, v in srv("UniqueVertexIndicesSRVs").items()}
prims = {k: np.frombuffer(v, np.uint32) for k, v in srv("PrimitiveIndicesSRVs").items()}
positions = {}
for k, v in srv("PositionsSRVs").items():
    floats = np.frombuffer(v, np.float32)  # a pool: the buffer is larger than its data, not a multiple of 3 floats
    positions[k] = floats[:len(floats) // 3 * 3].reshape(-1, 3).astype(np.float64)
print("array elements:", sorted(meshlets), "control points per element:",
      {k: len(v) // 32 for k, v in cps.items()}, "vertices per element:", {k: len(v) for k, v in positions.items()})

dims = msout["dispatchSize"]
n_groups = dims[0] * dims[1] * dims[2]
sizes = msout["meshletSizes"]
stride = int(msout["vertexByteStride"])
ms_vertices = open(os.path.join(dump, "msout_vertices.bin"), "rb").read()
if msout["indexResourceId"] == msout["vertexResourceId"] and int(msout["indexByteOffset"]) > 0:
    # RenderDoc keeps the indices in the same buffer, after the vertices
    ms_vertices = ms_vertices[:int(msout["indexByteOffset"]) - int(msout["vertexByteOffset"])]
ms_indices = np.frombuffer(open(os.path.join(dump, "msout_indices.bin"), "rb").read(), np.uint32)
ms_pos = np.frombuffer(ms_vertices, np.uint8).reshape(-1, stride)[:, :16].copy().view(np.float32).reshape(-1, 4)
print(f"dispatch {dims} = {n_groups} groups; RenderDoc: {len(sizes)} meshlets, {len(ms_pos)} vertices, "
      f"{len(ms_indices)} indices; active groups {active[counts[1]]}")


def rotate(q, p):
    t = 2.0 * np.cross(q[:3], p)
    return p + q[3] * t + np.cross(q[:3], t)


worst = 0.0
worst_rel = 0.0
mismatched_counts = 0
mismatched_tris = 0
vertex_base = 0
index_base = 0
world_min = np.full(3, np.inf)
world_max = np.full(3, -np.inf)
for flat in range(n_groups):
    ms_n_idx, ms_n_vtx = sizes[flat]
    if flat >= active[counts[1]]:
        vc, pc = 3, 1
        mine = np.zeros((3, 4))
        tris = np.array([[0, 1, 2]])
    else:
        e0, e1 = batched[offset0[counts[1]] + flat]
        m, grp, cpi = int(e0 & 0xFFFFFF), int((e0 >> 24) - counts[0]), int(e1 & 0xFFFFF)
        vc, vo, pc, po = (int(x) for x in meshlets[grp][m])
        cp = cps[grp][cpi * 32:(cpi + 1) * 32]
        cp_pos = np.frombuffer(cp, np.float32, 3, 4).astype(np.float64)
        q = np.frombuffer(cp, np.float32, 4, 16).astype(np.float64)
        local = positions[grp][uvi[grp][vo:vo + vc]]
        world = np.array([rotate(q, p) for p in local]) + cp_pos + group_pos[grp] + origin
        world_min = np.minimum(world_min, world.min(axis=0))
        world_max = np.maximum(world_max, world.max(axis=0))
        translated = np.hstack([world + pre_view, np.ones((vc, 1))])
        mine = translated @ to_clip
        packed = prims[grp][po:po + pc]
        tris = np.stack([packed & 1023, (packed >> 10) & 1023, (packed >> 20) & 1023], axis=1)
    if (ms_n_vtx, ms_n_idx) != (vc, pc * 3):
        mismatched_counts += 1
        vertex_base += ms_n_vtx
        index_base += ms_n_idx
        continue
    theirs = ms_pos[vertex_base:vertex_base + vc].astype(np.float64)
    diff = np.abs(mine - theirs).max() if vc else 0.0
    scale = np.abs(theirs).max() if vc else 1.0
    worst = max(worst, diff)
    worst_rel = max(worst_rel, diff / max(scale, 1e-6))
    their_tris = ms_indices[index_base:index_base + pc * 3].reshape(-1, 3).astype(np.int64)
    if their_tris.size and their_tris.min() >= vertex_base:
        their_tris = their_tris - vertex_base  # RenderDoc may store indices into the whole vertex list
    if not np.array_equal(their_tris, tris):
        mismatched_tris += 1
    vertex_base += ms_n_vtx
    index_base += ms_n_idx

print(f"meshlets with other vertex/triangle counts than RenderDoc: {mismatched_counts} of {n_groups}")
print(f"meshlets with other triangles: {mismatched_tris}")
print(f"largest clip-space difference {worst:.6g} (relative to the vertex's largest clip component {worst_rel:.3g})")
print(f"world bounds of the decoded vertices (cm): {world_min.round(1).tolist()} .. {world_max.round(1).tolist()}")
