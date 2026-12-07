"""Checks tools/export_draws_reference.py's data: every draw's clip positions rebuilt on the CPU from its inputs (the
formulas of tools/check_vs_draw.py) against the ones the game's vertex shader wrote.

check_draws_reference.py DIR
  skinned:   skinned = [p, 1] x sum_k w_k B_k (BoneMatrices rows 4 b .. 4 b + 3, .xyz; four or eight influences)
  GPU scene: LocalToWorld = the GPU scene's rows 28 id .. 28 id + 3 (the instance's primitive ID)
  then translated = local x LocalToWorld (rows 0-2) + row 3 + View_PreViewTranslation, clip = [translated, 1] x
  View_TranslatedWorldToClip.
Prints per kind the worst relative clip difference and PASS when every draw is within 1e-5.
"""
import json
import os
import sys

import numpy as np

root = sys.argv[1]
m = json.load(open(os.path.join(root, "manifest.json")))
view = open(os.path.join(root, "view.bin"), "rb").read()
to_clip = np.frombuffer(view, np.float32, 16, 0).reshape(4, 4).astype(np.float64)
pre_view = np.frombuffer(view, np.float32, 3, 1248).astype(np.float64)
scene = np.frombuffer(open(os.path.join(root, "scene.bin"), "rb").read(), np.float32).reshape(-1, 4) \
    if m["scene"] else None


def load(eid, name, dtype):
    return np.frombuffer(open(os.path.join(root, "d%d_%s.bin" % (eid, name)), "rb").read(), dtype)


worst = {}
failed = 0
for d in m["draws"]:
    e = d["eid"]
    pos = load(e, "pos", np.float32).reshape(-1, 3).astype(np.float64)
    idx = load(e, "idx", np.uint16 if d["indexStride"] == 2 else np.uint32).astype(np.int64) + d["baseVertex"]
    clip_ref = load(e, "clip", np.float32).reshape(-1, 4).astype(np.float64)
    if d["kind"] == "skinned":
        # Only the vertices the section's indices reference: the vertex buffer holds every section of the mesh, each
        # with its own bone map, and the bones bound are this section's.
        skin = load(e, "skin", np.uint8).reshape(-1, d["skinStride"])
        bones = load(e, "bones", np.float32).reshape(-1, 4)[:, :3].astype(np.float64)
        bi = skin[:, d["indexAt"]:d["indexAt"] + 4].astype(np.int64)
        bw = skin[:, d["weightAt"]:d["weightAt"] + 4].astype(np.float64) / 255.0
        if "extraIndexAt" in d:  # eight influences
            bi = np.hstack([bi, skin[:, d["extraIndexAt"]:d["extraIndexAt"] + 4].astype(np.int64)])
            bw = np.hstack([bw, skin[:, d["extraWeightAt"]:d["extraWeightAt"] + 4].astype(np.float64) / 255.0])
        used = np.unique(idx)
        local = np.zeros_like(pos)
        for k in range(bi.shape[1]):
            rows = bones[(4 * bi[used, k])[:, None] + np.arange(4)[None, :]]  # (n, 4, 3)
            local[used] += bw[used, k:k + 1] * (np.einsum("ni,nij->nj", pos[used], rows[:, :3, :]) + rows[:, 3, :])
        l2w = np.frombuffer(load(e, "prim", np.uint8).tobytes(), np.float32, 16, 0).reshape(4, 4).astype(np.float64)
        transforms = [l2w]
    else:
        ids = load(e, "ids", np.uint32)
        local = pos
        assert scene is not None
        transforms = [scene[28 * int(i):28 * int(i) + 4].astype(np.float64) for i in ids]
    count = d["numIndices"]
    error = 0.0
    for t, l2w in enumerate(transforms):
        translated = local[idx] @ l2w[:3, :3] + l2w[3, :3] + pre_view
        clip = np.hstack([translated, np.ones((len(idx), 1))]) @ to_clip
        ref = clip_ref[t * count:(t + 1) * count] if len(clip_ref) >= (t + 1) * count else clip_ref[:count]
        diff = np.abs(clip - ref).max(axis=1) / np.maximum(np.abs(ref).max(axis=1), 1e-6)
        error = max(error, float(diff.max()))
    worst.setdefault(d["kind"], []).append((error, e))
    failed += error > 1e-5
for kind, values in worst.items():
    values.sort(reverse=True)
    print("%s: %d draws, worst relative clip difference %.3g (event %d), median %.3g" % (
        kind, len(values), values[0][0], values[0][1], float(np.median([v for v, _ in values]))))
print("PASS" if failed == 0 else "FAIL: %d draws differ" % failed)
