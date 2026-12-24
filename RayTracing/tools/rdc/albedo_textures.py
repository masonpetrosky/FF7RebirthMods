"""The base colour and metallic textures Kalm's environment base pass reads, from tools/rdc_batches.py's output.

albedo_textures.py BATCHES_JSON [--ids]
Per base pass dispatch (a mesh dispatch whose pixel shader binds MaterialInfosSRVs and writes the G-buffer: events at
or after the first one whose batch reads MaterialTextures), per (group element, material) its batch draws: the
material's record (MaterialInfosSRVs[element], 112 bytes: texture indices at +0 base colour and +4 metallic), each
index plus the group's first texture (low 12 bits of RenderDataOffsets[element].x, the mesh shader's b2 at 2048 + 16 element),
clamped as the pixel shader clamps them (the group by BatchedCounterLimits.x, the first texture by .z: its $Globals at
32), and the texture the dispatch's MaterialTextures held there. Prints them, or with --ids only the texture ids, comma
separated (for tools/rdc_textures.py's RDC_IDS).
"""

import json
import struct
import sys


def main():
    data = json.load(open(sys.argv[1]))
    infos = {int(k): bytes(v) for k, v in data["material_infos"].items()}
    ids, lines = set(), []
    for d in data["dispatches"]:
        if not d.get("material_infos") or "ps_globals" not in d or not d.get("material_textures"):
            continue
        b2, globals_ = bytes(d["b2"]), bytes(d["ps_globals"])
        if len(b2) < 2048 + 16 or len(globals_) < 48:
            continue
        group_limit, _, texture_limit, _ = struct.unpack_from("<4I", globals_, 32)
        textures = {int(k): v for k, v in d["material_textures"].items()}
        for element, material, count in d["pairs"]:
            e = min(element, group_limit)
            rid = d["material_infos"].get(str(e))
            if rid is None or rid not in infos or (material + 1) * 112 > len(infos[rid]):
                continue
            first = min(struct.unpack_from("<I", b2, 2048 + 16 * element)[0] & 4095, texture_limit)
            base, metallic = struct.unpack_from("<2i", infos[rid], material * 112)
            slots = tuple(first + index if index >= 0 else None for index in (base, metallic))
            tex = tuple(None if s is None else textures.get(s) for s in slots)
            ids.update(t for t in tex if t is not None)
            lines.append(
                f"eid {d['eid']} element {element} material {material} meshlets {count} first {first} "
                f"base slot {slots[0]} tex {tex[0]} metallic slot {slots[1]} tex {tex[1]}"
            )
    if "--ids" in sys.argv:
        print(",".join(str(i) for i in sorted(ids)))
    else:
        print("\n".join(lines))
        print(f"{len(lines)} materials drawn, {len(ids)} textures")


main()
