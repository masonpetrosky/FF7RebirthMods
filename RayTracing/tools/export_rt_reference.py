"""Reference for the ray tracing test: one environment mesh dispatch's meshlets as instanced meshes, camera rays, and
the game's own triangles (RenderDoc's mesh shader output) in translated world.

export_rt_reference.py DUMP_DIR OUT_DIR [AIMED_RAYS] [GRID_W GRID_H]
  DUMP_DIR: an eid_<n> folder written by rdc_meshdispatch.py with RDC_SAVEBUF and RDC_MSOUT at an environment mesh
  dispatch (base pass variant), e.g. Kalm 11450. Defaults: 8192 aimed rays, a 160 x 90 grid.

The dispatch's work list (BatchedMeshlets, docs/recon.md) is split by rendering group and control point: each control
point a group is drawn with becomes one mesh of that group (its meshlets in work-list order) and one instance, the way
the add-on's BLASes (one per prefab) and TLAS instances (one per control point) will be made.
Per rendering group g:
  g<g>_meshlets.bin, _uvi.bin, _prim.bin, _positions.bin   the raw arrays (what our copies hold)
  g<g>_entries.bin     uint2 (mesh, meshlet) in run order
  g<g>_runs.bin        per mesh: uint entry count, first entry, 0, 0 (the cut's run format)
  g<g>_instances.bin   per mesh: its control point's 32-byte record, as the game stores it
  g<g>_origin.bin      float32 x 3: RenderDataPositions[g] (the base pass's b2)
scene.bin   float32 x 6: MassiveEnvironmentOrigin.xyz ($Globals), View_PreViewTranslation.xyz
rays.bin    per ray float32 origin.xyz, tmin, direction.xyz (unit), tmax: first the aimed rays (from the camera
            through the centroid of a random drawn triangle), then the grid (pixel centres of the view rect)
ray_counts.bin  uint32 x 2: aimed rays, grid rays
game_triangles.bin  float64 x 9 per triangle: the triangles of the dispatch's active meshlets from RenderDoc's mesh
            shader output, clip space taken back to translated world with the inverse of View_TranslatedWorldToClip
"""
import json
import os
import struct
import sys

import numpy as np

dump, out_dir = sys.argv[1], sys.argv[2]
aimed_rays = int(sys.argv[3]) if len(sys.argv) > 3 else 8192
grid_w, grid_h = (int(sys.argv[4]), int(sys.argv[5])) if len(sys.argv) > 5 else (160, 90)
os.makedirs(out_dir, exist_ok=True)
bindings = json.load(open(os.path.join(dump, "bindings.json")))
msout = json.load(open(os.path.join(dump, "msout.json")))


def srv(name):
    found = {}
    for r in bindings:
        if r["kind"] == "SRV" and r["name"] == name and r.get("file"):
            data = open(os.path.join(dump, r["file"]), "rb").read()
            start, size = int(r["byteOffset"]), int(r["byteSize"])
            found[r["element"]] = data[start:start + size] if size else data[start:]
    return found


def cb(name):
    for r in bindings:
        if r["kind"] == "CBV" and r["stage"] == "Mesh" and r["name"].strip("$") == name:
            return open(os.path.join(dump, r["file"]), "rb").read()
    sys.exit(f"no saved CBV {name}")


def write(name, data):
    open(os.path.join(out_dir, name), "wb").write(data)


globals_cb, view, groups_cb = cb("Globals"), cb("View"), cb("MassiveEnvironmentRenderingGroups")
counts = struct.unpack_from("4i", globals_cb, 400)
origin = np.frombuffer(globals_cb, np.float32, 3, 0)
pre_view = np.frombuffer(view, np.float32, 3, 1248)
camera = np.frombuffer(view, np.float32, 3, 1216)  # View_TranslatedWorldCameraOrigin
to_clip = np.frombuffer(view, np.float32, 16, 0).reshape(4, 4).astype(np.float64)
from_clip = np.linalg.inv(to_clip)
rect_min = np.frombuffer(view, np.float32, 2, 2528)
view_size = np.frombuffer(view, np.float32, 2, 2544)
write("scene.bin", np.concatenate([origin, pre_view]).astype(np.float32).tobytes())

batched = np.frombuffer(srv("BatchedMeshletsSRV")[0], np.uint32).reshape(-1, 2)
offset0 = int(np.frombuffer(srv("BatchedMeshletsOffset0")[0], np.uint32)[counts[1]])
active = int(np.frombuffer(srv("RearrangedIndirectDispatchMeshInstanceCountSRV")[0], np.uint32)[counts[1]])
work = batched[offset0:offset0 + active]

arrays = {name: srv(name) for name in ("MeshletsSRVs", "UniqueVertexIndicesSRVs", "PrimitiveIndicesSRVs",
                                        "PositionsSRVs", "ControlPointsSRVs")}
by_group = {}
for x, y in work:
    by_group.setdefault(int(x >> 24) - counts[0], []).append((int(y & 0xFFFFF), int(x & 0xFFFFFF)))
total_instances = 0
for g, items in sorted(by_group.items()):
    for name, short in (("MeshletsSRVs", "meshlets"), ("UniqueVertexIndicesSRVs", "uvi"),
                        ("PrimitiveIndicesSRVs", "prim"), ("PositionsSRVs", "positions")):
        write(f"g{g}_{short}.bin", arrays[name][g])
    control_points = arrays["ControlPointsSRVs"][g]
    cps = sorted({cp for cp, _ in items})
    entries, runs, instances = [], [], bytearray()
    for mesh, cp in enumerate(cps):
        first = len(entries) // 2
        for c, m in items:
            if c == cp:
                entries += [mesh, m]
        runs += [len(entries) // 2 - first, first, 0, 0]
        instances += control_points[cp * 32:(cp + 1) * 32]
    write(f"g{g}_entries.bin", np.array(entries, np.uint32).tobytes())
    write(f"g{g}_runs.bin", np.array(runs, np.uint32).tobytes())
    write(f"g{g}_instances.bin", bytes(instances))
    write(f"g{g}_origin.bin", np.frombuffer(groups_cb, np.float32, 3, g * 16).tobytes())
    total_instances += len(cps)
    print(f"group {g}: {len(items)} entries, {len(cps)} control points (meshes and instances)")

# The game's triangles: RenderDoc's mesh shader output for the active meshlets, back to translated world.
stride = int(msout["vertexByteStride"])
ms_vertices = open(os.path.join(dump, "msout_vertices.bin"), "rb").read()
if msout["indexResourceId"] == msout["vertexResourceId"] and int(msout["indexByteOffset"]) > 0:
    ms_vertices = ms_vertices[:int(msout["indexByteOffset"]) - int(msout["vertexByteOffset"])]
ms_indices = np.frombuffer(open(os.path.join(dump, "msout_indices.bin"), "rb").read(), np.uint32)
clip = np.frombuffer(ms_vertices, np.uint8).reshape(-1, stride)[:, :16].copy().view(np.float32).reshape(-1, 4)
homogeneous = clip.astype(np.float64) @ from_clip
with np.errstate(invalid="ignore", divide="ignore"):  # the inactive groups' zero vertices; never used below
    translated = homogeneous[:, :3] / homogeneous[:, 3:4]
triangles = []
vertex_base = index_base = 0
for flat, (n_idx, n_vtx) in enumerate(msout["meshletSizes"]):
    if flat < active:
        idx = ms_indices[index_base:index_base + n_idx].astype(np.int64)
        if idx.size and idx.min() >= vertex_base:
            idx = idx - vertex_base
        triangles.append(translated[vertex_base + idx.reshape(-1, 3)])
    vertex_base += n_vtx
    index_base += n_idx
triangles = np.concatenate(triangles)
write("game_triangles.bin", triangles.astype(np.float64).tobytes())

# Rays from the camera: through the centroids of random drawn triangles, then a grid of pixel centres.
rng = np.random.default_rng(8775)
area = np.linalg.norm(np.cross(triangles[:, 1] - triangles[:, 0], triangles[:, 2] - triangles[:, 0]), axis=1)
candidates = np.flatnonzero(area > 1e-6)
picked = rng.choice(candidates, size=min(aimed_rays, len(candidates)), replace=False)
targets = triangles[picked].mean(axis=1)
px = (np.arange(grid_w) + 0.5) / grid_w * view_size[0] + rect_min[0]
py = (np.arange(grid_h) + 0.5) / grid_h * view_size[1] + rect_min[1]
gx, gy = np.meshgrid(px, py)
ndc = np.stack([(gx - rect_min[0]) / view_size[0] * 2 - 1, 1 - (gy - rect_min[1]) / view_size[1] * 2], axis=-1)
near = np.concatenate([ndc.reshape(-1, 2), np.ones((ndc.size // 2, 2))], axis=1) @ from_clip  # reverse Z: near is 1
grid_points = near[:, :3] / near[:, 3:4]
points = np.concatenate([targets, grid_points])
directions = points - camera.astype(np.float64)
directions /= np.linalg.norm(directions, axis=1, keepdims=True)
rays = np.zeros((len(points), 8), np.float32)
rays[:, 0:3] = camera
rays[:, 3] = 0.0
rays[:, 4:7] = directions
rays[:, 7] = 1e30
write("rays.bin", rays.tobytes())
write("ray_counts.bin", np.array([len(targets), len(grid_points)], np.uint32).tobytes())
print(f"{total_instances} instances, {len(triangles)} game triangles, {len(targets)} aimed + {len(grid_points)} grid "
      f"rays; camera {camera.tolist()} (translated world), PreViewTranslation {pre_view.tolist()}, "
      f"MassiveEnvironmentOrigin {origin.tolist()}, view {view_size.tolist()} at {rect_min.tolist()}")
