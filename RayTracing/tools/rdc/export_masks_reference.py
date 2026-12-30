"""Test data for tests/masks_test.cpp: a masked prepass dispatch dumped by rdc_meshdispatch.py (RDC_SAVEBUF) and the
masks it read, saved by rdc_textures.py.

export_masks_reference.py DISPATCH_DIR MASKS_DIR OUT_DIR
export_masks_reference.py DISPATCH_DIR --ids    prints the comma-separated resource ids for rdc_textures.py
  e.g. captures/masked_f8775/eid_4564 captures/masks_f8775 captures/masks_reference_f8775
OUT_DIR gets:
  manifest.txt       one line per buffer view, as export_survey_reference.py writes them: resource index (game_passes.cpp's
                     kMasked order), array element, file, view type, first element, element count; then per mask slot
                     the dispatch read: "texture <slot> <masks dir> <resource id>"
  globals.bin        the mesh shader's $Globals; groups.bin its MassiveEnvironmentCullingGroups; pixel_globals.bin the
                     pixel shader's $Globals
  expected.txt       "element <e> fingerprint <hex>" per referenced element; "claim <element> <material> <slot>" per
                     (element, material) the batch draws (slot: RenderDataCounters[element].z + material, clamped to
                     the pixel shader's MassiveEnvironmentCounts.x - 1 as the game clamps it); "mask <slot> <width>
                     <height> <mip>" per slot
  mask_<slot>.bin    the slot's mask as CopyMasks writes it: the first mip no larger than 512, one bit a texel at least
                     0.5, 32 texels a word, row-major
  near_<slot>.bin    the same layout: texels whose decoded value is within six steps of 0.5: the hardware's BC4
                     decoding differs from the exact interpolation by up to 5/255 there (RTX 5070 Ti, Kalm's masks),
                     so these may come out either way (the game samples through the same hardware)
"""

import json
import os
import struct
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bc4

RESOURCES = [
    ("BatchedMeshletsSRV", "u32x2"),
    ("BatchedMeshletsOffset0", "u32"),
    ("RearrangedIndirectDispatchMeshInstanceCountSRV", "u32"),
    ("ControlPointsSRVs", "s32"),
]
MASK_SIDE = 512


def size_of(view):
    return {"u32": 4, "u32x2": 8, "f32": 4}.get(view) or int(view[1:])


def h32(x):  # game_survey.hlsl's lowbias32
    x &= 0xFFFFFFFF
    x ^= x >> 16
    x = (x * 0x7FEB352D) & 0xFFFFFFFF
    x ^= x >> 15
    x = (x * 0x846CA68B) & 0xFFFFFFFF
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


def pack(bits):
    flat = bits.reshape(-1).astype(np.uint32)
    flat = np.concatenate([flat, np.zeros((-len(flat)) % 32, np.uint32)])
    return (flat.reshape(-1, 32) << np.arange(32, dtype=np.uint32)).sum(axis=1, dtype=np.uint64).astype(np.uint32)


def mask_mip(masks_dir, rid):
    with open(os.path.join(masks_dir, "tex%d.json" % rid)) as src:
        info = json.load(src)
    w, h, mips = info["width"], info["height"], info["mips"]
    mip = 0
    while mip + 1 < mips and max(w >> mip, h >> mip) > MASK_SIDE:
        mip += 1
    mw, mh = min(max(w >> mip, 1), MASK_SIDE), min(max(h >> mip, 1), MASK_SIDE)
    with open(os.path.join(masks_dir, "tex%d_mip%d.bin" % (rid, mip)), "rb") as src:
        data = src.read()
    return bc4.decode(data, max(w >> mip, 1), max(h >> mip, 1))[:mh, :mw], mip


def main():
    ids_only = sys.argv[2:] == ["--ids"]
    folder = sys.argv[1]
    masks_dir, out = ("", "") if ids_only else sys.argv[2:4]
    if not ids_only:
        os.makedirs(out, exist_ok=True)
    bindings = json.load(open(os.path.join(folder, "bindings.json")))

    def cb(stage, name):
        return next(
            open(os.path.join(folder, r["file"]), "rb").read()
            for r in bindings
            if r["kind"] == "CBV" and r["stage"] == stage and r["name"].strip("$") == name
        )

    globals_cb, groups_cb, pixel_cb = (
        cb("Mesh", "Globals"),
        cb("Mesh", "MassiveEnvironmentCullingGroups"),
        cb("Pixel", "Globals"),
    )
    for name, data in (("globals.bin", globals_cb), ("groups.bin", groups_cb), ("pixel_globals.bin", pixel_cb)):
        if not ids_only:
            open(os.path.join(out, name), "wb").write(data)
    manifest, views = [], {}
    for index, (name, view) in enumerate(RESOURCES):
        for r in bindings:
            if r["kind"] != "SRV" or r["stage"] != "Mesh" or r["name"] != name or not r.get("file"):
                continue
            path = os.path.abspath(os.path.join(folder, r["file"]))
            data = open(path, "rb").read()
            offset, size = int(r["byteOffset"]), int(r["byteSize"]) or len(data) - int(r["byteOffset"])
            es = size_of(view)
            first, count = offset // es, size // es
            views[(index, r["element"])] = data[first * es : (first + count) * es], count
            manifest.append(f"{index} {r['element']} {path} {view} {first} {count}")
    textures = {
        r["element"]: r["resource"]
        for r in bindings
        if r["kind"] == "SRV" and r["stage"] == "Pixel" and r["name"] == "MaterialTextures"
    }
    table = os.path.join(folder, "mask_table.json")
    if os.path.isfile(table):
        with open(table) as src:
            textures = dict(enumerate(json.load(src)))

    # The batch as the masked prepass's mesh shader reads it: four offsets a batch.
    counts = struct.unpack_from("4I", globals_cb, 400)
    pixel_counts = struct.unpack_from("4I", pixel_cb, 16)
    first = struct.unpack_from("I", views[(1, 0)][0], 16 * counts[1])[0]
    count = struct.unpack_from("I", views[(2, 0)][0], 4 * counts[1])[0]
    batched = views[(0, 0)][0]
    pairs, referenced = set(), set()
    for i in range(min(count, len(batched) // 8 - first)):
        x, y = struct.unpack_from("2I", batched, (first + i) * 8)
        if (x >> 24) < counts[0] or (x >> 24) - counts[0] >= 64:
            continue
        element = (x >> 24) - counts[0]
        referenced.add(element)
        pairs.add((element, y >> 20))

    def slot_for(e, m):
        z = struct.unpack_from("4I", groups_cb, 16 * e)[2]
        return min(z + m, max(pixel_counts[0], 1) - 1)

    slots = sorted({slot_for(e, m) for e, m in pairs})
    missing = [s for s in slots if not textures.get(s)]
    if missing:
        raise ValueError(f"Mask slots {missing} missing from {folder}. Recapture with RDC_SAVEBUF.")
    if ids_only:
        print(",".join(map(str, sorted({textures[s] for s in slots}))))
        return
    for slot in slots:
        manifest.append(f"texture {slot} {os.path.abspath(masks_dir)} {textures[slot]}")
    with open(os.path.join(out, "manifest.txt"), "w") as dest:
        dest.write("\n".join(manifest) + "\n")
    lines = [f"batch {counts[1]} first {first} count {count}"]
    for e in sorted(referenced):
        cp, n = views[(3, e)]
        lines.append(f"element {e} fingerprint {fingerprint(cp, n, 32):016x}")
    for e, m in sorted(pairs):
        slot = slot_for(e, m)
        lines.append(f"claim {e} {m} {slot}")
        rid = textures[slot]
        texels, mip = mask_mip(masks_dir, rid)
        mh, mw = texels.shape
        pack(texels >= 128).tofile(os.path.join(out, "mask_%d.bin" % slot))
        pack(np.abs(texels.astype(np.int32) - 127.5) <= 6).tofile(os.path.join(out, "near_%d.bin" % slot))
        lines.append(f"mask {slot} {mw} {mh} {mip}")
    open(os.path.join(out, "expected.txt"), "w").write("\n".join(lines) + "\n")
    print("\n".join(lines))


if __name__ == "__main__":
    main()
