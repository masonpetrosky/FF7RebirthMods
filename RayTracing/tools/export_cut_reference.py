"""Reference for the GPU cut pass: every mesh of every rendering group of one culling chain, cut at its streamed mip.

export_cut_reference.py DUMP_DIR OUT_JSON
  DUMP_DIR: rdc_meshdispatch.py dumps (RDC_SAVEBUF) of the chain's culling, LOD and meshlet passes, e.g. the Kalm chain
  2433 (MeshInfos, CurrentMeshMipIndices), 2478 (LOD hierarchy, LOD groups) and 2500 (MeshletGroupIndices, CullData);
  the array elements must be the same groups in all three (checked through the ControlPoints buffers).

Per mesh m of group g: root = (MeshInfo +12) >> 16, mip = CurrentMeshMipIndices[m] (the finest mip streamed in, clamped
to the mesh's mip count at +20), limit = MeshInfo +48 + 4 mip; the cut walks the 8-wide hierarchy from the root,
visits a child when limit < its error (+256 + 16 c, .w), and in each LOD group (child reference with the top bit set)
takes the meshlets (MeshletGroupIndices) whose own error (CullData +32) is at most the limit: the rule
check_lod_cut.py verified against the game. Writes {group: {mesh: {root, mip, limit, meshlets}}} as JSON.
"""
import json
import os
import struct
import sys

import numpy as np

dump, out_path = sys.argv[1], sys.argv[2]


def bindings(eid):
    folder = os.path.join(dump, f"eid_{eid}")
    return folder, json.load(open(os.path.join(folder, "bindings.json")))


def array(eid, name):
    folder, b = bindings(eid)
    found = {}
    for r in b:
        if r["kind"] == "SRV" and r["name"] == name and r.get("file"):
            data = open(os.path.join(folder, r["file"]), "rb").read()
            start, size = int(r["byteOffset"]), int(r["byteSize"])
            found[r["element"]] = data[start:start + size] if size else data[start:]
    return found


def resources(eid, name):
    _, b = bindings(eid)
    return {r["element"]: r["resource"] for r in b if r["kind"] == "SRV" and r["name"] == name}


cull_eid, lod_eid, meshlet_eid = (int(x) for x in os.environ.get("CHAIN", "2433,2478,2500").split(","))
cp_cull, cp_lod, cp_meshlet = (resources(e, "ControlPointsSRVs") for e in (cull_eid, lod_eid, meshlet_eid))
groups_in_all = sorted(g for g in cp_lod if cp_cull.get(g) == cp_lod[g] == cp_meshlet.get(g))
print("groups with the same control points in the three passes:", groups_in_all,
      "(cull pass elements", sorted(cp_cull), ")")

mesh_infos = array(cull_eid, "MeshInfosSRVs")
current_mips = array(cull_eid, "CurrentMeshMipIndicesSRVs")
nodes = array(lod_eid, "MeshletLODHierarchyNodesSRVs")
lod_groups = {k: np.frombuffer(v, np.int32).reshape(-1, 16) for k, v in array(lod_eid, "MeshletLODGroupsSRVs").items()}
group_indices = {k: np.frombuffer(v, np.uint32) for k, v in array(meshlet_eid, "MeshletGroupIndicesSRVs").items()}
own_error = {}
for k, v in array(meshlet_eid, "CullDataSRVs").items():
    n = len(v) // 68
    own_error[k] = np.frombuffer(v[:n * 68], np.uint8).reshape(n, 68)[:, 32:36].copy().view(np.float32).ravel()


def cut(g, root, limit):
    selected = set()
    stack = [root]
    while stack:
        n = stack.pop()
        node = nodes[g][n * 416:(n + 1) * 416]
        for c in range(8):
            ref = struct.unpack_from("i", node, 384 + 4 * c)[0]
            err = struct.unpack_from("f", node, 256 + 16 * c + 12)[0]
            if ref == -1 or not (limit < err):
                continue
            if ref < 0:
                first, count = lod_groups[g][ref & 0x7FFFFFFF][:2]
                for entry in range(first, first + count):
                    m = int(group_indices[g][entry])
                    if own_error[g][m] <= limit:
                        selected.add(m)
            else:
                stack.append(ref)
    return sorted(selected)


result = {}
total = 0
for g in groups_in_all:
    if g not in mesh_infos or g not in current_mips:
        print(f"group {g}: no MeshInfos/CurrentMeshMipIndices in the culling pass dump")
        continue
    infos = mesh_infos[g]
    mips = np.frombuffer(current_mips[g], np.uint32)
    meshes = {}
    for m in range(len(infos) // 112):
        rec = infos[m * 112:(m + 1) * 112]
        root = struct.unpack_from("I", rec, 12)[0] >> 16
        mip_count = struct.unpack_from("i", rec, 20)[0]
        mip = int(min(mips[m], max(mip_count - 1, 0))) if m < len(mips) else 0
        limit = struct.unpack_from("f", rec, 48 + 4 * mip)[0]
        selected = cut(g, root, limit)
        total += len(selected)
        meshes[m] = {"root": root, "mip": mip, "mip_count": mip_count, "limit": limit, "meshlets": selected}
    result[g] = meshes
    print(f"group {g}: {len(meshes)} meshes, {sum(len(x['meshlets']) for x in meshes.values())} meshlets in the cut")
json.dump(result, open(out_path, "w"))
print(f"total {total} meshlets -> {out_path}")

# For tests/cut_test.cpp: per group the raw arrays (as our copies will hold them) and the expected cut,
# g<g>_expected.bin = mesh count, then per mesh: meshlet count and the meshlets (sorted), all uint32.
test_dir = os.path.splitext(out_path)[0]
os.makedirs(test_dir, exist_ok=True)
duplicates = 0
for g, meshes in result.items():
    raw = {"mesh_infos": mesh_infos[g], "current_mips": current_mips[g], "nodes": nodes[g],
           "lod_groups": lod_groups[g].tobytes(), "group_indices": group_indices[g].tobytes(),
           "cull_data": array(meshlet_eid, "CullDataSRVs")[g]}
    for name, data in raw.items():
        open(os.path.join(test_dir, f"g{g}_{name}.bin"), "wb").write(data)
    words = [len(meshes)]
    for m in range(len(meshes)):
        words.append(len(meshes[m]["meshlets"]))
        words.extend(meshes[m]["meshlets"])
    open(os.path.join(test_dir, f"g{g}_expected.bin"), "wb").write(np.array(words, np.uint32).tobytes())
print(f"test files in {test_dir}")
