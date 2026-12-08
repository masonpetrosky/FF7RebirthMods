"""Where our lamp shadow and the game's disagree, and why: local_shadow_test's --image and --detail of one lamp.

local_shadow_detail.py <prefix> [final.png]
  reads <prefix>.raw (--image: game .z | ours | ours soft or again | diff) and <prefix>.detail (--detail: 128 bytes a
  pixel, local_shadow.hlsl's DETAIL form; then the TLAS's instances), e.g. from tools/local_shadow_f8760.sh 36035
  --image x.raw --detail x.detail.
For the pixels we shadow and the game lights (and, beside them, those both shadow): how far the occluder is from the
receiver and from the lamp (the lamp found where the shadow rays meet), whether the receiver's own instance blocks it,
whether our surface lies off the game's depth (our scene differs there: a mask, a LOD, a pose), what the rays meet
in order (e<instance>.<geometry>: the environment's; d...: characters' and props'), and how far each lies from the
game's shadow in pixels (a rim along its edge, or shadows of their own); for the game's shadows we lack, how far from
ours. With final.png (the frame) <prefix>_view.png: the frame dimmed, both shadowing grey, ours alone white.
"""
import sys

import numpy as np
from scipy.ndimage import distance_transform_edt

prefix = sys.argv[1]
blob = np.fromfile(prefix + ".detail", dtype=np.uint8)
w, h, env, oth = (int(v) for v in np.frombuffer(blob[:16].tobytes(), dtype=np.uint32))
px = blob[16:16 + w * h * 128].view(np.uint32).reshape(h, w, 32)
flags = blob[16 + w * h * 128:].view(np.uint32).reshape(-1, 16)[:, 13] >> 24
pic = np.fromfile(prefix + ".raw", dtype=np.uint8)[8:].reshape(h, w * 4)
game, ours = pic[:, :w], pic[:, w:2 * w]
hit_t = px[..., 4].view(np.float32)
hit_pos = px[..., 5:8].view(np.float32)
cam_delta = px[..., 8].view(np.float32)
cam_index = px[..., 9]
nol = px[..., 10].view(np.float32)
origin = px[..., 12:15].view(np.float32)
chain = px[..., 16:28].reshape(h, w, 4, 3)[..., 0]
game_shadow = game < 128
false = (ours == 0) & ~game_shadow
both = (ours == 0) & game_shadow
missed = (ours == 255) & game_shadow

# The lamp: the point nearest the shadowed rays (least squares).
hits = px[..., 15] != 2
o = origin[hits].astype(np.float64)[::20]
d = hit_pos[hits].astype(np.float64)[::20] - o
d /= np.linalg.norm(d, axis=1, keepdims=True)
a, b = np.zeros((3, 3)), np.zeros(3)
for oi, di in zip(o, d):
    m = np.eye(3) - np.outer(di, di)
    a += m
    b += m @ oi
lamp = np.linalg.solve(a, b) if len(o) else np.zeros(3)
print(f"instances: {env} environment ({int(((flags[:env] & 4) == 0).sum())} with masks), {oth} characters and props;"
      f" the lamp at {np.round(lamp, 1)} (translated world)")


def name(word):
    i = int(word) >> 16
    return f"{'e' if i < env else 'd'}{i}.{int(word) & 0xFFFF}"


def report(label, sel):
    n = int(sel.sum())
    print(f"\n{label}: {n}")
    if n == 0:
        return
    t = hit_t[sel]
    print("  receiver to occluder (cm) 5/25/50/75/95%:", np.round(np.percentile(t, [5, 25, 50, 75, 95]), 1),
          f"under 5 cm {100 * (t < 5).mean():.1f}%")
    print("  occluder to lamp 5/50/95%:", np.round(np.percentile(np.linalg.norm(hit_pos[sel] - lamp, axis=1),
                                                                [5, 50, 95]), 1),
          " receiver to lamp:", np.round(np.percentile(np.linalg.norm(origin[sel] - lamp, axis=1), [5, 50, 95]), 1))
    print(f"  the receiver's own instance blocks: {100 * (px[..., 0][sel] == cam_index[sel]).mean():.1f}%;"
          f" our surface off the game's by >2 cm: {100 * (np.abs(cam_delta[sel]) > 2).mean():.1f}%;"
          f" N.L median {np.median(nol[sel]):.2f}")
    counts = {}
    for c in chain[sel]:
        k = []
        for word in c:
            if word == 0xFFFFFFFF:
                break
            s = name(word)
            if not k or k[-1] != s:
                k.append(s)
        counts[tuple(k)] = counts.get(tuple(k), 0) + 1
    print("  what the rays meet, nearest first:")
    for k, m in sorted(counts.items(), key=lambda x: -x[1])[:8]:
        print(f"    {m:7d}  {' > '.join(k)}")


report("we shadow, the game lights", false)
report("both shadow", both)
if false.any():
    fd = distance_transform_edt(~game_shadow)[false]
    print(f"\nours alone, px to the game's shadow 50/90/99%: {np.round(np.percentile(fd, [50, 90, 99]), 1)}"
          f" (within 2 px {100 * (fd <= 2).mean():.0f}%)")
if missed.any():
    md = distance_transform_edt(~(ours == 0))[missed]
    print(f"the game's alone: {int(missed.sum())}, px to ours 50/90/99%:",
          np.round(np.percentile(md, [50, 90, 99]), 1))
else:
    print("the game's alone: none")
if len(sys.argv) > 2:
    from PIL import Image
    frame = np.asarray(Image.open(sys.argv[2]).convert("L").resize((w, h)))
    view = (frame * 0.45).astype(np.uint8)
    view[both] = 110
    view[false] = 255
    Image.fromarray(view).save(prefix + "_view.png")
