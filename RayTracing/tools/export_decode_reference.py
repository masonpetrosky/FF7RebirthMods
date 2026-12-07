"""Reference for the GPU decode pass: the triangles of the meshlets one mesh dispatch references, in mesh space.

export_decode_reference.py DUMP_DIR OUT_DIR
  DUMP_DIR: an eid_<n> folder written by rdc_meshdispatch.py (RDC_SAVEBUF) at an environment mesh dispatch (base pass
  variant), e.g. Kalm 11450.

For each array element (rendering group) the dispatch's list references: the group's Meshlets, UniqueVertexIndices,
PrimitiveIndices and Positions as raw files (what our copies will hold), the work list (mesh id, meshlet) with the
referenced meshlets spread over seven pretend meshes, and per entry the expected triangles: per triangle the three
positions (float32 x 9), triangle i of meshlet m = PrimitiveIndices[po + i] (three 10-bit local indices), vertex =
Positions[3 v .. 3 v + 2] with v = UniqueVertexIndices[vo + local].
Files: g<g>_meshlets.bin, _uvi.bin, _prim.bin, _positions.bin, _entries.bin (uint2), _expected.bin (per entry: uint
triangle count, then the triangles).
"""
import json
import os
import struct
import sys

import numpy as np

dump, out_dir = sys.argv[1], sys.argv[2]
os.makedirs(out_dir, exist_ok=True)
bindings = json.load(open(os.path.join(dump, "bindings.json")))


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


globals_cb = cb("Globals")
assert globals_cb is not None
counts = struct.unpack_from("4i", globals_cb, 400)
batched = np.frombuffer(srv("BatchedMeshletsSRV")[0], np.uint32).reshape(-1, 2)
offset0 = np.frombuffer(srv("BatchedMeshletsOffset0")[0], np.uint32)[counts[1]]
count = np.frombuffer(srv("RearrangedIndirectDispatchMeshInstanceCountSRV")[0], np.uint32)[counts[1]]
entries = batched[offset0:offset0 + count]
referenced = {}
for x, _ in entries:
    referenced.setdefault(int(x >> 24) - counts[0], set()).add(int(x & 0xFFFFFF))

meshlets, uvi, prim, positions = (srv(n) for n in ("MeshletsSRVs", "UniqueVertexIndicesSRVs", "PrimitiveIndicesSRVs",
                                                   "PositionsSRVs"))
for g, ms in sorted(referenced.items()):
    ml = np.frombuffer(meshlets[g], np.uint32).reshape(-1, 4)
    ui = np.frombuffer(uvi[g], np.uint32)
    pi = np.frombuffer(prim[g], np.uint32)
    floats = np.frombuffer(positions[g], np.float32)
    pos = floats[:len(floats) // 3 * 3].reshape(-1, 3)
    for name, data in (("meshlets", meshlets[g]), ("uvi", uvi[g]), ("prim", prim[g]), ("positions", positions[g])):
        open(os.path.join(out_dir, f"g{g}_{name}.bin"), "wb").write(data)
    work = []
    expected = bytearray()
    for i, m in enumerate(sorted(ms)):
        work += [i % 7, m]
        vc, vo, pc, po = (int(v) for v in ml[m])
        expected += struct.pack("I", pc)
        for t in range(pc):
            packed = int(pi[po + t])
            for k in range(3):
                v = int(ui[vo + ((packed >> (10 * k)) & 1023)])
                expected += pos[v].astype(np.float32).tobytes()
    open(os.path.join(out_dir, f"g{g}_entries.bin"), "wb").write(np.array(work, np.uint32).tobytes())
    open(os.path.join(out_dir, f"g{g}_expected.bin"), "wb").write(bytes(expected))
    print(f"group {g}: {len(ms)} meshlets, {(len(expected) - 4 * len(ms)) // 36} triangles")
