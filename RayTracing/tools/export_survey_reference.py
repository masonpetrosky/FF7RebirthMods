"""Fake game tables for tests/survey_test.cpp from rdc_meshdispatch.py dumps (RDC_SAVEBUF) of one chain and its base
pass, and the answers the survey must give, computed here independently of the shaders.

export_survey_reference.py CULLING_DIR LOD_DIR MESHLET_DIR BASE_DIR OUT_DIR [SHADOW_DIR]
  e.g. captures/chain12_f8775/eid_2570 eid_2600 eid_2622 and captures/meshdispatch_f8775_11450/eid_11450. LOD_DIR "-":
  a chain without the LOD pass (no lod folder), as the cruise ship's groups whose prefabs have no LOD hierarchy
  (captures/flatchain_f7739: culling 1985, meshlet 2016, base 16382). Such a group's CurrentMeshMipIndices and
  MeshletGroupIndices are never read by the game's passes, so RenderDoc lists no descriptor for them; the game's heap
  holds one, which the survey copies, so here they are made up (zeros: one a mesh, one entry) and noted.
  BASE_DIR "-": no base pass. SHADOW_DIR: one of the environment's shadow depth mesh passes (game_passes.hpp
  kShadowMesh: its batch from entry 0, an entry's group its element as it is, the counts at $Globals +432, the
  groups' origins in MassiveEnvironmentCullingGroups +4096), e.g. Kalm's 9787 with the chain 3759/3792/3814
  (captures/chain_masked_f8775), whose group 77104 no base pass draws.

Per kind (culling, lod, meshlet, base) OUT_DIR/<kind>/ gets:
  manifest.txt   one line per view: resource index (game_passes.cpp order), array element, buffer file (absolute),
                 view type (s<stride> structured, u32 / u32x2 / f32 / f16x2 typed), first element, element count
  globals.bin    the dispatch's $Globals; groups.bin (base pass) its MassiveEnvironmentRenderingGroups, (culling and
                 shadow mesh passes) its MassiveEnvironmentCullingGroups
  expected.txt   work count as the game reads it, entries scanned, the referenced elements, and per referenced element
                 its fingerprint and per copied array (control points first) element count and stride (typed: 0),
                 and for the culling, base and shadow mesh passes the group origin (the arrays only the decode reads,
                 the UVs, are not described)
"""
import json
import os
import struct
import sys


KINDS = {
    "culling": [("NumCulledControlPointsSRV", "u32"), ("CulledControlPointsSRV", "u32"), ("ControlPointsSRVs", "s32"),
                ("PrimitiveInfosSRVs", "s144"), ("MeshInfosSRVs", "s112"), ("CurrentMeshMipIndicesSRVs", "u32")],
    "lod": [("RearrangedIndirectDispatchInstanceCountSRV", "u32"), ("BatchedNodesSRV", "s16"),
            ("ControlPointsSRVs", "s32"), ("MeshletLODGroupsSRVs", "s64"), ("MeshletLODHierarchyNodesSRVs", "s416")],
    "meshlet": [("RearrangedIndirectDispatchInstanceCountSRV", "u32"), ("BatchedNodesSRV", "s16"),
                ("ControlPointsSRVs", "s32"), ("CullDataSRVs", "s68"), ("MeshletGroupIndicesSRVs", "s4")],
    "base": [("BatchedMeshletsSRV", "u32x2"), ("BatchedMeshletsOffset0", "u32"),
             ("RearrangedIndirectDispatchMeshInstanceCountSRV", "u32"), ("ControlPointsSRVs", "s32"),
             ("MeshletsSRVs", "s16"), ("UniqueVertexIndicesSRVs", "u32"), ("PrimitiveIndicesSRVs", "u32"),
             ("PositionsSRVs", "f32"), ("TexcoordsSRVs", "f16x2")],
    "shadow": [("BatchedMeshletsSRV", "u32x2"), ("RearrangedIndirectDispatchMeshInstanceCountSRV", "u32"),
               ("ControlPointsSRVs", "s32"), ("MeshletsSRVs", "s16"), ("UniqueVertexIndicesSRVs", "u32"),
               ("PrimitiveIndicesSRVs", "u32"), ("PositionsSRVs", "f32"), ("TexcoordsSRVs", "f16x2")],
}
DECODE_ONLY = {"TexcoordsSRVs"}  # bound for the decode, neither described nor copied by the survey
WORK = {"culling": 2, "lod": 2, "meshlet": 2, "base": 3, "shadow": 2}  # the first resources are the work list


def size_of(view):
    return {"u32": 4, "u32x2": 8, "f32": 4, "f16x2": 4}.get(view) or int(view[1:])


def h32(x):  # game_survey.hlsl's lowbias32
    x &= 0xFFFFFFFF
    x ^= x >> 16
    x = (x * 0x7feb352d) & 0xFFFFFFFF
    x ^= x >> 15
    x = (x * 0x846ca68b) & 0xFFFFFFFF
    x ^= x >> 16
    return x


def fingerprint(data, count, stride):
    s = x = 0
    for t in range(min(count, 64)):
        words = struct.unpack_from("8I", data, t * stride)
        h = h32((t * 0x9E3779B9 + 1) & 0xFFFFFFFF)
        for w in words:
            h = h32(h ^ w)
        s = (s + h) & 0xFFFFFFFF
        x ^= h32((h + 0x632BE5AB) & 0xFFFFFFFF)
    return h32(s ^ h32(count)) | h32(x ^ h32((stride + 0x85EBCA6B) & 0xFFFFFFFF)) << 32


def main():
    dirs = dict(zip(["culling", "lod", "meshlet", "base"], sys.argv[1:5]))
    out_root = sys.argv[5]
    if len(sys.argv) > 6:
        dirs["shadow"] = sys.argv[6]
    mesh_counts = {}  # culling: per element its meshes (for a made-up CurrentMeshMipIndices)
    for kind, folder in dirs.items():
        if folder == "-":
            print(kind, "none: a chain without it")
            continue
        out = os.path.join(out_root, kind)
        os.makedirs(out, exist_ok=True)
        bindings = json.load(open(os.path.join(folder, "bindings.json")))
        stage = "Mesh" if kind in ("base", "shadow") else "Compute"
        views = {}  # (resource index, element) -> (path, view, first, count, bytes of the view)
        manifest = []
        for index, (name, view) in enumerate(KINDS[kind]):
            for r in bindings:
                if r["kind"] != "SRV" or r["name"] != name or not r.get("file"):
                    continue
                path = os.path.abspath(os.path.join(folder, r["file"]))
                data = open(path, "rb").read()
                offset, size = int(r["byteOffset"]), int(r["byteSize"]) or len(data) - int(r["byteOffset"])
                es = size_of(view)
                first, count = offset // es, size // es
                views[(index, r["element"])] = (path, view, first, count, data[first * es:(first + count) * es])
                manifest.append(f"{index} {r['element']} {path} {view} {first} {count}")
                if kind == "culling" and name == "MeshInfosSRVs":
                    mesh_counts[r["element"]] = count
        globals_cb = next(open(os.path.join(folder, r["file"]), "rb").read() for r in bindings
                          if r["kind"] == "CBV" and r["stage"] == stage and r["name"].strip("$") == "Globals")
        open(os.path.join(out, "globals.bin"), "wb").write(globals_cb)
        groups_cb = None
        if kind in ("base", "shadow", "culling"):
            groups_name = "MassiveEnvironmentRenderingGroups" if kind == "base" else "MassiveEnvironmentCullingGroups"
            groups_cb = next(open(os.path.join(folder, r["file"]), "rb").read() for r in bindings
                             if r["kind"] == "CBV" and r["stage"] == stage and r["name"] == groups_name)
            open(os.path.join(out, "groups.bin"), "wb").write(groups_cb)

        # The work list, as the game's shader reads it.
        def u32(index, i, views=views):
            data = views[(index, 0)][4]
            return struct.unpack_from("I", data, i * 4)[0] if (i + 1) * 4 <= len(data) else 0

        if kind == "culling":
            w = struct.unpack_from("4I", globals_cb, 400)[3]
            count, available = u32(0, w * 4), views[(1, 0)][3]
            entries = [u32(1, i) >> 24 for i in range(min(count, available))]
        elif kind in ("lod", "meshlet"):
            params = struct.unpack_from("4I", globals_cb, 400 if kind == "lod" else 416)
            count = u32(0, params[3] if kind == "lod" else params[0])
            nodes = views[(1, 0)]
            entries = [struct.unpack_from("4I", nodes[4], i * 16)[1] >> 24 for i in range(min(count, nodes[3]))]
        elif kind == "shadow":
            counts = struct.unpack_from("4I", globals_cb, 432)
            count = u32(1, counts[1])
            batched = views[(0, 0)]
            entries = [struct.unpack_from("2I", batched[4], i * 8)[0] >> 24 for i in range(min(count, batched[3]))]
        else:
            counts = struct.unpack_from("4I", globals_cb, 400)
            start, count = u32(1, counts[1]), u32(2, counts[1])
            batched = views[(0, 0)]
            available = max(batched[3] - start, 0)
            entries = []
            for i in range(min(count, available)):
                g = struct.unpack_from("2I", batched[4], (start + i) * 8)[0] >> 24
                if g >= counts[0]:
                    entries.append(g - counts[0])
        referenced = sorted({e for e in entries if e < 64})
        lines = [f"work {count} scanned {len(entries)}", "referenced " + " ".join(map(str, referenced))]
        arrays = [i for i in range(WORK[kind], len(KINDS[kind])) if KINDS[kind][i][0] not in DECODE_ONLY]
        made_up = {("culling", "CurrentMeshMipIndicesSRVs"): lambda e: bytes(4 * mesh_counts.get(e, 0)),
                   ("meshlet", "MeshletGroupIndicesSRVs"): lambda e: bytes(4)}
        for e in referenced:
            for index in arrays:
                name, view = KINDS[kind][index]
                if (index, e) in views:
                    continue
                if (kind, name) not in made_up:
                    raise RuntimeError(f"{kind} element {e}: no {name}")
                data = made_up[(kind, name)](e)
                path = os.path.abspath(os.path.join(out, f"made_up_{name}_{e}.bin"))
                open(path, "wb").write(data)
                n = len(data) // size_of(view)
                views[(index, e)] = (path, view, 0, n, data)
                manifest.append(f"{index} {e} {path} {view} 0 {n}")
                print(f"{kind} element {e}: {name} made up ({n} zeros; the game never reads it)")
        open(os.path.join(out, "manifest.txt"), "w").write("\n".join(manifest) + "\n")
        for e in referenced:
            cp = views[(WORK[kind], e)]
            fields = [f"element {e} fingerprint {fingerprint(cp[4], cp[3], 32):016x}"]
            for index in arrays:
                path, view, first, n, _ = views[(index, e)]
                fields.append(f"{n} {size_of(view) if view.startswith('s') else 0}")
            if kind in ("base", "shadow", "culling"):
                assert groups_cb is not None
                at = e * 16 if kind == "base" else 4096 + e * 16
                fields.append("origin " + " ".join("%08x" % v for v in struct.unpack_from("3I", groups_cb, at)))
            lines.append(" ".join(fields))
        open(os.path.join(out, "expected.txt"), "w").write("\n".join(lines) + "\n")
        print(kind, lines[0], lines[1], f"({len(manifest)} views)")


main()
