"""Test data for the albedo capture (stage 4): the base pass dispatch of the survey reference (Kalm 11450) as the albedo
capture reads it (game_passes.cpp, kAlbedo).

export_albedo_reference.py BATCHES_JSON BASE_DIR TEXTURES_DIR OUT_DIR [EID]
  e.g. captures/batches2_f8775.json captures/survey_reference_f8775/base captures/albedo_f8775/textures
       captures/survey_reference_f8775/albedo 11450
BATCHES_JSON is tools/rdc_batches.py's (with the base pass's RenderDataOffsets and pixel shader $Globals), BASE_DIR the
base pass reference of tools/export_survey_reference.py (its batch, control points, $Globals and groups), TEXTURES_DIR
tools/rdc_textures.py's dump of the textures tools/albedo_textures.py lists.
OUT_DIR gets:
  manifest.txt       the base reference's views of the batch and the control points (resources 0-3, kAlbedo's order),
                     per group element its MaterialInfosSRVs (resource 5, 112-byte records; materials_<id>.bin), and per
                     texture slot the dispatch's MaterialTextures held for a drawn material's base colour or metallic
                     "texture <slot> <textures dir> <resource id>"
  globals.bin        the mesh shader's $Globals; groups.bin its MassiveEnvironmentRenderingGroups (both the base
                     reference's); pixel_globals.bin the pixel shader's $Globals (its first 64 bytes, padded to 256)
  expected.txt       the base reference's work count and elements (fingerprints, the control points' count and
                     stride); then "material <element> <material> <base colour id> <metallic id> <meshlets>" per
                     (element, material) the batch draws
"""
import json
import os
import shutil
import struct
import sys


def main():
    batches, base_dir, textures_dir, out = sys.argv[1:5]
    eid = int(sys.argv[5]) if len(sys.argv) > 5 else 11450
    data = json.load(open(batches))
    d = next(x for x in data["dispatches"] if x["eid"] == eid)
    infos = {int(k): bytes(v) for k, v in data["material_infos"].items()}
    os.makedirs(out, exist_ok=True)
    rows = [r for r in open(os.path.join(base_dir, "manifest.txt")).read().splitlines()
            if r.split() and r.split()[0] in ("0", "1", "2", "3")]
    for element, rid in sorted((int(e), r) for e, r in d["material_infos"].items()):
        path = os.path.abspath(os.path.join(out, f"materials_{rid}.bin"))
        with open(path, "wb") as f:
            f.write(infos[rid])
        rows.append(f"5 {element} {path} s112 0 {len(infos[rid]) // 112}")
    b2, globals_ = bytes(d["b2"]), bytes(d["ps_globals"])
    group_limit, _, texture_limit, _ = struct.unpack_from("<4I", globals_, 32)
    textures = {int(k): v for k, v in d["material_textures"].items()}
    slots, materials = {}, []
    for element, material, count in d["pairs"]:
        rid = d["material_infos"].get(str(min(element, group_limit)))
        if rid is None:
            continue
        first = min(struct.unpack_from("<I", b2, 2048 + 16 * element)[0] & 4095, texture_limit)
        base, metallic = struct.unpack_from("<2i", infos[rid], material * 112)
        ids = []
        for index in (base, metallic):
            slot = first + index if index >= 0 else None
            tex = textures.get(slot) if slot is not None else None
            if tex is not None:
                slots[slot] = tex
            ids.append(tex if tex is not None else -1)
        materials.append(f"material {element} {material} {ids[0]} {ids[1]} {count}")
    textures_dir = os.path.abspath(textures_dir)
    rows += [f"texture {slot} {textures_dir} {tex}" for slot, tex in sorted(slots.items())]
    with open(os.path.join(out, "manifest.txt"), "w") as f:
        f.write("\n".join(rows) + "\n")
    for name in ("globals.bin", "groups.bin"):
        shutil.copyfile(os.path.join(base_dir, name), os.path.join(out, name))
    with open(os.path.join(out, "pixel_globals.bin"), "wb") as f:
        f.write(globals_ + bytes(256 - len(globals_)))
    expected = []
    for line in open(os.path.join(base_dir, "expected.txt")).read().splitlines():
        words = line.split()
        if words and words[0] == "element":  # the control points' count and stride alone
            expected.append(" ".join(words[:6]))
        elif words and words[0] in ("work", "referenced"):
            expected.append(line)
    with open(os.path.join(out, "expected.txt"), "w") as f:
        f.write("\n".join(expected + materials) + "\n")
    print(f"{len(materials)} materials drawn, {len(slots)} texture slots, {len(d['material_infos'])} groups")


main()
