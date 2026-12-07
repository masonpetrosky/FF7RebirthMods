# probes_cpu.py against the GPU: the default sampling's light at a window of the capture's pixels, from the same depth,
# G-buffer A and View, compared with probes_test --light-only's _light.bin.
# probes_validate.py <prefix> <view cbuffer> <depth bin> <gbuffer A raw> x0 y0 x1 y1
import sys

import numpy as np

sys.path.insert(0, __import__("os").path.dirname(__file__))
import probes_cpu as pc  # noqa: E402


def pixel_inputs(view, depth, gba, xs, ys, w, h):
    z = depth[ys, xs]
    surface = pc.surface_at(view, xs.astype(np.float64), ys.astype(np.float64), z)
    to_cam = view["camera_tw"] - surface
    v = to_cam / np.linalg.norm(to_cam, axis=-1, keepdims=True)
    raw = gba[ys, xs]
    rgb = np.stack([raw & 1023, (raw >> 10) & 1023, (raw >> 20) & 1023], -1).astype(np.float64) / 1023.0
    n = rgb * 2 - 1
    n /= np.linalg.norm(n, axis=-1, keepdims=True)
    n = np.where(((n * to_cam).sum(-1) < 0)[:, None], -n, n)
    axes = []
    for step in ((1, 0), (0, 1)):
        x0 = np.clip(xs - step[0], 0, w - 1)
        y0 = np.clip(ys - step[1], 0, h - 1)
        x1 = np.clip(xs + step[0], 0, w - 1)
        y1 = np.clip(ys + step[1], 0, h - 1)
        z0, z1 = depth[y0, x0], depth[y1, x1]
        s1 = pc.surface_at(view, x1.astype(np.float64), y1.astype(np.float64), z1) - surface
        s0 = surface - pc.surface_at(view, x0.astype(np.float64), y0.astype(np.float64), z0)
        axes.append(np.where((np.abs(z1 - z) < np.abs(z - z0))[:, None], s1, s0))
    g = np.cross(axes[0], axes[1])
    gl = (g * g).sum(-1)
    g = np.where((gl > 1e-12)[:, None], g / np.sqrt(np.maximum(gl, 1e-30))[:, None], n)
    g = np.where(((g * to_cam).sum(-1) < 0)[:, None], -g, g)
    world = surface - view["pre"]
    return world, n, v, g, z


if __name__ == "__main__":
    prefix, view_path, depth_path, gba_path = sys.argv[1:5]
    x0, y0, x1, y1 = (int(a) for a in sys.argv[5:9])
    dump = pc.Dump(prefix)
    view = pc.load_view(view_path)
    w, h = dump.w, dump.h
    depth = np.fromfile(depth_path, dtype=np.float32).reshape(h, w, 2)[..., 0].astype(np.float64)
    gba = np.fromfile(gba_path, dtype=np.uint32).reshape(h, w)
    ys, xs = np.mgrid[y0:y1, x0:x1]
    xs, ys = xs.ravel(), ys.ravel()
    keep = depth[ys, xs] > 0
    xs, ys = xs[keep], ys[keep]
    world, n, v, g, z = pixel_inputs(view, depth, gba, xs, ys, w, h)
    cpu, lit, _ = pc.irradiance(dump, world, n, v, g)
    gpu = dump.light[ys, xs]
    both = lit & (gpu[:, 3] > 0)
    def lum(a):
        return 0.2126 * a[:, 0] + 0.7152 * a[:, 1] + 0.0722 * a[:, 2]
    a, b = lum(cpu[both]), lum(gpu[both, :3].astype(np.float64))
    rel = np.abs(a - b) / np.maximum(b, 1e-9)
    print("pixels %d, lit on both %d (cpu only %d, gpu only %d)" % (len(xs), both.sum(), (lit & ~(gpu[:, 3] > 0)).sum(),
                                                                  (~lit & (gpu[:, 3] > 0)).sum()))
    print("relative difference: median %.2e, 99th %.2e, max %.2e; over 1%%: %d" % (
        np.median(rel), np.percentile(rel, 99), rel.max(), (rel > 0.01).sum()))
    print("camera (world)", dump.camera, "the view's camera (world)", view["camera_tw"] - view["pre"])
