"""Which environment materials are masked: tools/rdc_batches.py's output, per group.

batch_materials.py BATCHES_JSON
Per environment mesh dispatch: its shaders, whether its pixel shader can discard, its batch and how many meshlet
entries it draws. Then per group (known by its ControlPoints buffer, the same in every pass): the materials drawn by
dispatches whose pixel shader discards (masked) and by the others, and each material's record (14 ints, 14 floats of
FMassiveEnvironmentMaterialInfo, from the base pass's MaterialInfosSRVs), masked ones marked, so the field that tells
them apart stands out.
"""
import collections
import json
import struct
import sys

data = json.load(open(sys.argv[1]))
dispatches = data["dispatches"]
infos = {int(k): bytes(v) for k, v in data["material_infos"].items()}

print(f"{'eid':>6} {'ms':>7} {'ps':>7} disc {'batch':>5} {'count':>6}  groups:materials")
masked = collections.defaultdict(set)   # control points buffer -> materials in discarding dispatches
other = collections.defaultdict(set)
info_of = {}                            # control points buffer -> MaterialInfos buffer
for d in dispatches:
    per = collections.defaultdict(set)
    # A batch of no entries reads nothing (RenderDoc reads a length of 0 as the whole buffer).
    for element, material, _count in (d["pairs"] if d.get("count", 0) > 0 else []):
        per[element].add(material)
        group = d["control_points"].get(str(element))
        if group is not None:
            (masked if d["ps_discards"] else other)[group].add(material)
    for element, rid in d["material_infos"].items():
        group = d["control_points"].get(element)
        if group is not None:
            info_of[group] = rid
    summary = " ".join(f"{e}:{sorted(m)[:8]}{'...' if len(m) > 8 else ''}" for e, m in sorted(per.items()))
    print(f"{d['eid']:>6} {d['ms']:>7} {d['ps']:>7} {'yes ' if d['ps_discards'] else 'no  '} {d['batch']:>5} "
          f"{d.get('count', -1):>6}  {summary[:150]}")

print()
for group in sorted(masked):
    rid = info_of.get(group)
    raw = infos.get(rid, b"") if rid is not None else b""
    rows = len(raw) // 112
    print(f"group {group}: materials info buffer {rid} ({rows} rows); masked {sorted(masked[group])}; "
          f"others drawn {sorted(other[group] - masked[group])[:40]}")
    for m in range(rows):
        ints = struct.unpack_from("<14i", raw, 112 * m)
        floats = struct.unpack_from("<14f", raw, 112 * m + 56)
        mark = "MASKED" if m in masked[group] else ("drawn " if m in other[group] else "      ")
        print(f"  {m:3d} {mark} " + " ".join(f"{v:6d}" for v in ints) + " | " +
              " ".join(f"{v:7.3g}" for v in floats))
