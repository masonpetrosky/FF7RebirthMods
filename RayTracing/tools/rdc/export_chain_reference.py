"""Reference for tests/manager_test.cpp's whole chain: per mesh of each group the triangles of its cut, decoded in Python
from the base pass's own arrays, as a count and a hash (independent of our shaders).

export_chain_reference.py CUT_JSON BASE_DUMP_DIR OUT_FILE
  CUT_JSON: tools/export_cut_reference.py's JSON for the chain (e.g. captures/cut_reference_chain12.json, CHAIN
  2570,2600,2622); BASE_DUMP_DIR: the base pass dispatch that draws the same groups (captures/meshdispatch_f8775_11450/
  eid_11450; its array elements are the chain's, both global groups 12-13).
Writes OUT_FILE: per line "group mesh triangles hash", the hash a 64-bit FNV-1a over the mesh's triangles sorted as
36-byte strings (three float3 positions each, mesh space, as the decode stores them).
"""
import json
import os
import sys

import numpy as np

cut = json.load(open(sys.argv[1]))
dump = sys.argv[2]
bindings = json.load(open(os.path.join(dump, "bindings.json")))


def srv(name):
    found = {}
    for r in bindings:
        if r["kind"] == "SRV" and r["name"] == name and r.get("file"):
            data = open(os.path.join(dump, r["file"]), "rb").read()
            start, size = int(r["byteOffset"]), int(r["byteSize"])
            found[r["element"]] = data[start:start + size] if size else data[start:]
    return found


def fnv(chunks):
    h = 0xcbf29ce484222325
    for c in chunks:
        for byte in c:
            h ^= byte
            h = (h * 0x100000001b3) & 0xFFFFFFFFFFFFFFFF
    return h


meshlets, uvi, prim, positions = (srv(n) for n in ("MeshletsSRVs", "UniqueVertexIndicesSRVs", "PrimitiveIndicesSRVs",
                                                   "PositionsSRVs"))
lines = []
for g_text, meshes in sorted(cut.items(), key=lambda kv: int(kv[0])):
    g = int(g_text)
    ml = np.frombuffer(meshlets[g], np.uint32).reshape(-1, 4)
    ui = np.frombuffer(uvi[g], np.uint32)
    pi = np.frombuffer(prim[g], np.uint32)
    pos = np.frombuffer(positions[g], np.uint8)
    total = 0
    for m_text in sorted(meshes, key=int):
        triangles = []
        for meshlet in meshes[m_text]["meshlets"]:
            vc, vo, pc, po = (int(v) for v in ml[meshlet])
            for t in range(pc):
                packed = int(pi[po + t])
                tri = b"".join(bytes(pos[12 * int(ui[vo + ((packed >> (10 * k)) & 1023)]):][:12]) for k in range(3))
                triangles.append(tri)
        triangles.sort()
        total += len(triangles)
        lines.append(f"{g} {m_text} {len(triangles)} {fnv(triangles):016x}")
    print(f"group {g}: {len(meshes)} meshes, {total} triangles")
open(sys.argv[3], "w").write("\n".join(lines) + "\n")
