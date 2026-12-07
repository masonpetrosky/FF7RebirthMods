# The probes' light on our scene's real surfaces seen from above: probes_test --above's grid (with -normals: each
# point's hit z and normal) sampled by probes_cpu.py, each point's view toward a camera. Grey, whiter = more light.
# probes_surface_map.py <prefix> <grid name> <x0> <y0> <step> <columns> <rows> <out png> [--camera x y z] [--ddgi] [--lift n v]
#   [--pick x y]: that point's probes, term by term
import os
import sys

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(__file__))
import probes_cpu as pc  # noqa: E402

args = sys.argv[1:]
prefix, name = args[0], args[1]
x0, y0, step = float(args[2]), float(args[3]), float(args[4])
cols, rows = int(args[5]), int(args[6])
out = args[7]
dump = pc.Dump(prefix)
camera = dump.camera.copy()
if "--camera" in args:
    i = args.index("--camera")
    camera = np.array([float(a) for a in args[i + 1:i + 4]])
if "--lift" in args:
    i = args.index("--lift")
    dump.lift = [float(args[i + 1]), float(args[i + 2])]
ddgi = "--ddgi" in args
grid = np.fromfile(prefix + "_above_" + name + ".bin", dtype=np.float32).reshape(rows, cols, 4).astype(np.float64)
hit = grid[..., 0] > -1e8
gx = x0 + np.arange(cols) * step
gy = y0 - np.arange(rows) * step
X, Y = np.meshgrid(gx, gy)
world = np.stack([X, Y, grid[..., 0]], -1)[hit]
n = grid[..., 1:4][hit]
n /= np.maximum(np.linalg.norm(n, axis=-1, keepdims=True), 1e-9)
v = camera - world
v /= np.linalg.norm(v, axis=-1, keepdims=True)
light = np.zeros((world.shape[0], 3))
lit = np.zeros(world.shape[0], bool)
for a in range(0, world.shape[0], 200000):
    b = min(a + 200000, world.shape[0])
    light[a:b], lit[a:b], _ = pc.irradiance(dump, world[a:b], n[a:b], v[a:b], n[a:b], all_probes=ddgi)
lum = np.zeros((rows, cols))
lum[hit] = 0.2126 * light[:, 0] + 0.7152 * light[:, 1] + 0.0722 * light[:, 2]
valid = np.zeros((rows, cols), bool)
valid[hit] = lit
np.save(out.replace(".png", ".npy"), lum)
lo, hi = np.percentile(lum[valid], 1), np.percentile(lum[valid], 99.5)
img = (np.clip((lum - lo) / max(hi - lo, 1e-12), 0, 1) ** (1 / 2.2) * 255).astype(np.uint8)
Image.fromarray(img).save(out)
zimg = grid[..., 0].copy()
zlo, zhi = np.percentile(zimg[hit], 1), np.percentile(zimg[hit], 99)
Image.fromarray((np.clip((zimg - zlo) / max(zhi - zlo, 1e-6), 0, 1) * 255).astype(np.uint8)).save(
    out.replace(".png", "_height.png"))
print("light %.4g..%.4g (median %.4g) over %d points; heights %.1f..%.1f cm" % (lo, hi, np.median(lum[valid]),
                                                                            valid.sum(), zlo, zhi))
if "--pick" in args:
    i = args.index("--pick")
    px, py = float(args[i + 1]), float(args[i + 2])
    c, r = round((px - x0) / step), round((y0 - py) / step)
    w = np.array([[px, py, grid[r, c, 0]]])
    nn = grid[r, c, 1:4][None] / np.linalg.norm(grid[r, c, 1:4])
    vv = (camera - w) / np.linalg.norm(camera - w)
    res, _, terms_info = pc.irradiance(dump, w, nn, vv, nn, all_probes=ddgi, keep_terms=True)
    assert terms_info is not None
    ci, terms = terms_info
    print("point", w[0], "normal", nn[0], "light", res[0], "cascade", ci)
    for k, t in enumerate(terms):
        print("  corner %d probe %d ok %s at %s (height over the point %.1f) wrap %.3f d %.3f mean %.3f mean2 %.3f "
              "vis %.3f tri %.3f weight %.4f behind %s irr %s" % (
                  k, t["index"][0], t["ok"][0], np.round(t["probe"][0], 1), t["height"][0], t["wrap"][0], t["d"][0],
                  t["mean"][0], t["mean2"][0], t["vis"][0], t["tri"][0], t["weight"][0], t["behind"][0],
                  np.round(t["irr"][0], 1)))
