# One pixel's light from the probes taken apart (tools/probes_cpu.py on a probes_test --light-only dump): its point,
# normals and view as the pixels' sampling takes them (tools/probes_validate.py's pixel_inputs), then per cascade its
# reach, share and the 8 probes' terms: on or off, position against the point, facing, Chebyshev visibility, trilinear
# weight, final weight, behind, irradiance. Ends with the light the CPU gives and the GPU's.
# probes_pick.py <prefix> <view cbuffer> <depth bin> <gbuffer A raw> <x> <y>
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import probes_cpu as pc  # noqa: E402
import probes_validate as pv  # noqa: E402

prefix, view_path, depth_path, gba_path = sys.argv[1:5]
x, y = int(sys.argv[5]), int(sys.argv[6])
dump = pc.Dump(prefix)
view = pc.load_view(view_path)
w, h = dump.w, dump.h
depth = np.fromfile(depth_path, dtype=np.float32).reshape(h, w, 2)[..., 0].astype(np.float64)
gba = np.fromfile(gba_path, dtype=np.uint32).reshape(h, w)
world, n, v, g, z = pv.pixel_inputs(view, depth, gba, np.array([x]), np.array([y]), w, h)
print("pixel %d %d: point %s cm (world), %.0f cm from the camera; normal %s, flat %s" % (
    x, y, np.round(world[0], 1), np.linalg.norm(world[0] - dump.camera), np.round(n[0], 2), np.round(g[0], 2)))
def lum(a):
    return 0.2126 * a[..., 0] + 0.7152 * a[..., 1] + 0.0722 * a[..., 2]
taken = 0.0
for ci in range(3):
    off = world[0] - dump.camera
    reach = (pc.KDIMS // 2 - 2) - np.abs(off) / pc.SPACING[ci]
    reach[2] += dump.z_shift[ci] if off[2] >= 0 else -dump.z_shift[ci]  # probes build 9
    edge = reach.min()
    if edge < 0.5 or taken >= 1:
        print("cascade %d (%d cm): edge %.2f, not taken" % (ci, pc.SPACING[ci], edge))
        continue
    front, fw, behind, bw, terms = pc.cascade(dump, ci, world, n, v, g, keep_terms=True)
    share = min(max((edge - 0.5) * 0.5, 0), 1) * (1 - taken)
    allw = fw[0] + bw[0]
    keep = 1 - min(max(fw[0] / (pc.FRONT_SHARE * allw), 0), 1) if allw > 0 else 1
    print("cascade %d (%d cm): edge %.2f, share %.3f; front weight %.4f, behind %.4f (kept %.2f of it)" % (
        ci, pc.SPACING[ci], edge, share, fw[0], bw[0], keep))
    for _k, t in enumerate(terms):
        d = t["probe"][0] - world[0]
        print("  probe %5d %s at %s (%+.0f %+.0f %+.0f from the point) wrap %.2f vis %.3f (d %.2f mean %.2f sd %.2f) "
              "tri %.3f weight %.4f%s irradiance %.0f" % (
                  t["index"][0], "on " if t["ok"][0] else "OFF", np.round(t["probe"][0], 0), d[0], d[1], d[2],
                  t["wrap"][0], t["vis"][0], t["d"][0], t["mean"][0],
                  np.sqrt(max(t["mean2"][0] - t["mean"][0] ** 2, 0)), t["tri"][0], t["weight"][0],
                  " behind" if t["behind"][0] else "", lum(t["irr"])[0]))
    taken += share
light, lit, _ = pc.irradiance(dump, world, n, v, g)
print("the CPU's light %.1f, the GPU's %.1f (luminance, E / pi)" % (lum(light)[0], lum(dump.light[y, x, :3])))
