"""Stage 0 check: a camera-independent LOD cut of the game's environment meshes, against the game's own selection.

check_lod_cut.py DUMP_DIR   (written by rdc_meshdispatch.py with RDC_EIDS=<cull>,<hierarchy>,<meshlets> and
                             RDC_SAVEBUF, e.g. the Kalm chain 2334,2478,2500)

For every LOD node the hierarchy pass walked (BatchedNodes at the hierarchy pass: control point, rendering group,
root node = z >> 16, error limit = asfloat(w)), the cut a BLAS would use: walk the 8-wide hierarchy from the root,
visit a child when limit < child error (+256 + 16 c, .w), take LOD groups (child reference with the top bit set) and
in them the meshlets (via MeshletGroupIndices) whose own error (CullData +32) is at most the limit. The game adds a
camera term: it skips children whose projected error is small (far away) and keeps meshlets up to the projected
bound, so its cut is the same near the camera and coarser far away. Its selection is BatchedMeshlets plus
CulledMeshlets (occluded, retested later) after the meshlet pass; it also drops meshlets outside the frustum, too
small or facing away, which the camera-independent cut keeps.

Pass: every game meshlet is in our cut, or (far away) coarser than the limit.
"""
import json
import os
import struct
import sys
from collections import defaultdict

import numpy as np

root_dir = sys.argv[1]
eids = sorted(int(d[4:]) for d in os.listdir(root_dir) if d.startswith("eid_"))
cull_eid, hier_eid, meshlet_eid = eids


def load(eid):
    folder = os.path.join(root_dir, f"eid_{eid}")
    return folder, json.load(open(os.path.join(folder, "bindings.json")))


def view_bytes(folder, record):
    data = open(os.path.join(folder, record["file"]), "rb").read()
    start, size = int(record["byteOffset"]), int(record["byteSize"])
    return data[start:start + size] if size else data[start:]


def srv(eid, name, kind="SRV"):
    folder, bindings = load(eid)
    found = {r["element"]: view_bytes(folder, r) for r in bindings if r["kind"] == kind and r["name"] == name}
    if not found:
        sys.exit(f"event {eid}: no saved {kind} {name}")
    return found


def cb(eid, name):
    folder, bindings = load(eid)
    for r in bindings:
        if r["kind"] == "CBV" and r["name"].strip("$") == name:
            return open(os.path.join(folder, r["file"]), "rb").read()
    sys.exit(f"event {eid}: no saved CBV {name}")


# --- the hierarchy pass's inputs: the LOD nodes the culling pass wrote, and the hierarchy itself
g_hier = cb(hier_eid, "Globals")
counts_hier = struct.unpack_from("4i", g_hier, 400)
lod_count = np.frombuffer(srv(hier_eid, "RearrangedIndirectDispatchInstanceCountSRV")[0], np.uint32)[counts_hier[3]]
lod_nodes = np.frombuffer(srv(hier_eid, "BatchedNodesSRV")[0], np.uint32).reshape(-1, 4)[:lod_count]
nodes = {k: v for k, v in srv(hier_eid, "MeshletLODHierarchyNodesSRVs").items()}
groups = {k: np.frombuffer(v, np.int32).reshape(-1, 16) for k, v in srv(hier_eid, "MeshletLODGroupsSRVs").items()}
# --- the meshlet pass's inputs and outputs
g_mesh = cb(meshlet_eid, "Globals")
counts_mesh = struct.unpack_from("4i", g_mesh, 416)  # BatchableCountsParameters (packoffset 416 in this shader)
group_base = counts_mesh[1]                          # added to the local group in the stored entries
group_indices = {k: np.frombuffer(v, np.uint32) for k, v in srv(meshlet_eid, "MeshletGroupIndicesSRVs").items()}
cull = {}
for k, v in srv(meshlet_eid, "CullDataSRVs").items():
    n = len(v) // 68
    cull[k] = np.frombuffer(v[:n * 68], np.uint8).reshape(n, 68)
own_error = {k: v[:, 32:36].copy().view(np.float32).ravel() for k, v in cull.items()}


def output_entries(name, counter_name):
    count = int(np.frombuffer(srv(meshlet_eid, counter_name, "UAV")[0], np.uint32)[0])
    entries = np.frombuffer(srv(meshlet_eid, name, "UAV")[0], np.uint32).reshape(-1, 2)[:count]
    return entries


batched = output_entries("BatchedMeshletsUAV", "BatchedMeshletsCounterUAV")
culled = output_entries("CulledMeshletsUAV", "CulledMeshletsCounterUAV")
game = defaultdict(set)  # (local group, control point) -> meshlets
for entries in (batched, culled):
    for x, y in entries:
        group = int(x >> 24) - group_base
        if 0 <= group < 256 and group in own_error:
            game[(group, int(y & 0xFFFFF))].add(int(x & 0xFFFFFF))
print(f"LOD nodes walked: {lod_count}; game output: {len(batched)} batched + {len(culled)} culled meshlets "
      f"(group base {group_base}); groups with data: {sorted(own_error)}")


def child(node_bytes, c):
    ref = struct.unpack_from("i", node_bytes, 384 + 4 * c)[0]
    err = struct.unpack_from("f", node_bytes, 256 + 16 * c + 12)[0]
    return ref, err


def cut(group, root, limit):
    """Meshlets of one mesh at the error limit, camera-independent."""
    selected = set()
    queue = [root]
    visited = 0
    while queue:
        n = queue.pop()
        visited += 1
        node = nodes[group][n * 416:(n + 1) * 416]
        for c in range(8):
            ref, err = child(node, c)
            if ref == -1 or not (limit < err):
                continue
            if ref < 0:
                first, count = groups[group][ref & 0x7FFFFFFF][:2]
                for entry in range(first, first + count):
                    m = int(group_indices[group][entry])
                    if own_error[group][m] <= limit:
                        selected.add(m)
            else:
                queue.append(ref)
    return selected, visited


ours = defaultdict(set)
limits: dict[tuple[int, int], float] = {}
for _x, y, z, w in lod_nodes:
    group, cp, root = int(y >> 24), int(y & 0xFFFFFF), int(z >> 16)
    limit = struct.unpack("f", struct.pack("I", int(w)))[0]
    selected, _ = cut(group, root, limit)
    ours[(group, cp)] |= selected
    limits[(group, cp)] = max(limit, limits.get((group, cp), limit))

matched = coarser = missing = extra = 0
bad = []
for key, theirs in game.items():
    mine = ours.get(key, set())
    for m in theirs:
        if m in mine:
            matched += 1
        elif own_error[key[0]][m] > limits.get(key, -1.0):
            coarser += 1
        else:
            missing += 1
            if len(bad) < 10:
                bad.append((key, m, float(own_error[key[0]][m]), limits.get(key)))
    extra += len(mine - theirs)
total_ours = sum(len(v) for v in ours.values())
print(f"game meshlets in our cut: {matched}; coarser than the limit (far away): {coarser}; MISSING: {missing}")
print(f"our cut: {total_ours} meshlets for {len(ours)} control points ({extra} the game left out of view or coarser)")
if bad:
    print("first missing:", bad)
print("PASS" if missing == 0 and matched > 0 else "FAIL")
