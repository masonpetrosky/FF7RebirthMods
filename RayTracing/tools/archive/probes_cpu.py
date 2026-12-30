# The probes' pixel sampling (src/indirect/probes.hlsl: ProbesIrradiance, CascadeIrradiance, SampleDistance, SampleIrradiance)
# on the CPU, from probes_test --light-only's dump, vectorised over points, with every probe's terms kept for a look
# (docs/recon.md, "The deck's teeth offline": on the market's deck pixels the GPU's light to 1e-7 at the median,
# tools/probes_validate.py). Keep it in step with probes.hlsl.
import numpy as np

KDIMS = np.array([32, 32, 16])
SPACING = np.array([100.0, 400.0, 1600.0])
PER_CASCADE = 32 * 32 * 16
DIST_SIDE, DIST_IN = 16, 14
IRR_SIDE, IRR_IN = 8, 6
FRONT_SHARE = 0.25


def half(u16):
    return u16.astype(np.uint16).view(np.float16).astype(np.float64)


class Dump:
    def __init__(self, prefix):
        self.info = {}
        for line in open(prefix + "_info.txt"):
            k, _, v = line.strip().partition(" ")
            self.info.setdefault(k, []).append(v)
        self.w, self.h = int(self.info["width"][0]), int(self.info["height"][0])
        self.camera = np.array([float(x) for x in self.info["camera"][0].split()])
        self.pre = np.array([float(x) for x in self.info["pre"][0].split()])
        self.lift = [float(x) for x in self.info["lift"][0].split()]
        # The probes' behind margin (probes build 8's Settings; a dump before it: build 7's 0.1).
        self.behind_margin = float(self.info["behind_margin"][0]) if "behind_margin" in self.info else 0.1
        self.origins = np.zeros((3, 3), np.int64)
        self.z_shift = np.zeros(3)  # probes build 9's kZShift (a dump before it: none)
        for c in self.info["cascade"]:
            parts = c.split()
            ci = int(parts[0])
            self.origins[ci] = [int(parts[2]), int(parts[3]), int(parts[4])]
            if "z_shift" in parts:
                self.z_shift[ci] = float(parts[parts.index("z_shift") + 1])
        st = np.fromfile(prefix + "_state.bin", dtype=np.uint32).reshape(-1, 8)
        self.offset = st[:, 0:3].view(np.float32).astype(np.float64)
        self.flags = st[:, 3]
        self.cell = st[:, 4:7].view(np.int32).astype(np.int64)
        self.updates = st[:, 7]
        dist = np.fromfile(prefix + "_distance.bin", dtype=np.uint32).reshape(-1, DIST_SIDE, DIST_SIDE)
        self.mean = half(dist & 0xFFFF)
        self.mean2 = half(dist >> 16)
        irr = np.fromfile(prefix + "_irradiance.bin", dtype=np.uint32).reshape(-1, IRR_SIDE, IRR_SIDE, 2)
        self.irr = np.stack([half(irr[..., 0] & 0xFFFF), half(irr[..., 0] >> 16), half(irr[..., 1] & 0xFFFF)], -1)
        self.light = np.fromfile(prefix + "_light.bin", dtype=np.float32).reshape(self.h, self.w, 4)

    def index_of_cell(self, ci, cell):
        slot = ((cell % KDIMS) + KDIMS) % KDIMS
        return ci * PER_CASCADE + slot[..., 0] + 32 * (slot[..., 1] + 32 * slot[..., 2])


def oct_from_direction(d):
    d = d / np.abs(d).sum(-1, keepdims=True)
    e = d[..., :2].copy()
    neg = d[..., 2] < 0
    sx = np.where(d[..., 0] >= 0, 1.0, -1.0)
    sy = np.where(d[..., 1] >= 0, 1.0, -1.0)
    ex = (1 - np.abs(d[..., 1])) * sx
    ey = (1 - np.abs(d[..., 0])) * sy
    e[..., 0] = np.where(neg, ex, e[..., 0])
    e[..., 1] = np.where(neg, ey, e[..., 1])
    return e


def bilinear(maps, index, d, inside, side):
    x = (oct_from_direction(d) * 0.5 + 0.5) * inside + 0.5
    a = np.clip(np.floor(x), 0, side - 2).astype(np.int64)
    f = np.clip(x - a, 0, 1)

    def t(dx, dy):  # texel (a.x + dx, a.y + dy) of each point's probe: maps[probe, row, column]
        return maps[index, a[..., 1] + dy, a[..., 0] + dx]

    fx, fy = f[..., 0], f[..., 1]
    if maps.ndim == 4:
        fx, fy = fx[:, None], fy[:, None]
    return (t(0, 0) * (1 - fx) + t(1, 0) * fx) * (1 - fy) + (t(0, 1) * (1 - fx) + t(1, 1) * fx) * fy


def cascade(dump, ci, world, n, v, plane, all_probes=False, keep_terms=False):
    """world, n, v, plane: (N, 3) world points and unit vectors. Returns the sums and, with keep_terms, per corner."""
    s = SPACING[ci]
    origin = dump.origins[ci]
    p = world + (n * dump.lift[0] + v * dump.lift[1]) * s
    lattice = p / s - origin
    base = np.floor(lattice).astype(np.int64)
    alpha = np.clip(lattice - base, 0, 1)
    N = world.shape[0]
    front = np.zeros((N, 3))
    front_w = np.zeros(N)
    behind = np.zeros((N, 3))
    behind_w = np.zeros(N)
    terms = []
    for i in range(8):
        corner = np.array([i & 1, (i >> 1) & 1, (i >> 2) & 1])
        cell = origin + np.clip(base + corner, 0, KDIMS - 1)
        index = dump.index_of_cell(ci, cell)
        ok = ((dump.flags[index] & 3) == 3) & np.all(dump.cell[index] == cell, -1)
        probe = cell * s + dump.offset[index]
        to_probe = probe - world
        to_probe /= np.linalg.norm(to_probe, axis=-1, keepdims=True)
        wrap = ((to_probe * n).sum(-1) + 1) * 0.5
        weight = wrap * wrap + 0.2
        out = p - probe
        dist = np.linalg.norm(out, axis=-1)
        dirn = out / np.maximum(dist, 1e-4)[:, None]
        mean = bilinear(dump.mean, index, dirn, DIST_IN, DIST_SIDE)
        mean2 = bilinear(dump.mean2, index, dirn, DIST_IN, DIST_SIDE)
        d = dist / s
        variance = np.abs(mean * mean - mean2)
        past = d - mean
        cheb = np.where(d > mean, variance / (variance + past * past + 1e-30), 1.0)
        vis = np.where(d > mean, np.maximum(0.05, cheb ** 3), 1.0)
        weight = weight * vis
        weight = np.maximum(1e-6, weight)
        weight = np.where(weight < 0.2, weight * weight * weight / 0.04, weight)
        tri = np.where(corner == 1, alpha, 1 - alpha).prod(-1)
        weight = weight * tri
        irr = bilinear(dump.irr, index, n, IRR_IN, IRR_SIDE)
        root = np.sqrt(np.maximum(irr, 0))
        is_behind = ((probe - world) * plane).sum(-1) < -dump.behind_margin * s
        wv = np.where(ok, weight, 0.0)
        fb = (~is_behind) | all_probes
        front += (wv * fb)[:, None] * root
        front_w += wv * fb
        behind += (wv * ~fb)[:, None] * root
        behind_w += wv * ~fb
        if keep_terms:
            terms.append(dict(index=index, ok=ok, probe=probe, wrap=wrap, d=d, mean=mean, mean2=mean2, vis=vis,
                              tri=tri, weight=wv, behind=is_behind, irr=irr, height=probe[:, 2] - world[:, 2]))
    return front, front_w, behind, behind_w, terms


def irradiance(dump, world, n, v, plane, all_probes=False, keep_terms=False):
    N = world.shape[0]
    out = np.zeros((N, 3))
    taken = np.zeros(N)
    first_terms = None
    for ci in range(3):
        off = world - dump.camera
        reach = (KDIMS // 2 - 2) - np.abs(off) / SPACING[ci]
        reach[..., 2] += np.where(off[..., 2] >= 0, dump.z_shift[ci], -dump.z_shift[ci])  # probes build 9
        edge = reach.min(-1)
        live = (edge >= 0.5) & (taken < 1)
        front, front_w, behind, behind_w, terms = cascade(dump, ci, world, n, v, plane, all_probes, keep_terms)
        if keep_terms and first_terms is None:
            first_terms = (ci, terms)
        all_w = front_w + behind_w
        keep = np.where(all_probes | ~(all_w > 0), 1.0, 1 - np.clip(front_w / (FRONT_SHARE * np.maximum(all_w, 1e-30)), 0, 1))
        weights = front_w + keep * behind_w
        live &= weights > 0
        share = np.clip((edge - 0.5) * 0.5, 0, 1) * (1 - taken)
        root = (front + keep[:, None] * behind) / np.maximum(weights, 1e-30)[:, None]
        out += np.where(live, share, 0)[:, None] * root * root
        taken += np.where(live, share, 0)
    result = out / np.maximum(taken, 1e-30)[:, None]
    return result, taken > 0, first_terms


def load_view(path):
    raw = np.fromfile(path, dtype=np.uint8)
    def f(off, n):
        return np.frombuffer(raw[off:off + 4 * n].tobytes(), dtype=np.float32).astype(np.float64)
    return dict(clip_to_tw=f(768, 16).reshape(4, 4), camera_tw=f(1216, 3), pre=f(1248, 3), rect_min=f(2528, 2),
                rect_size=f(2544, 2))


def surface_at(view, px, py, z):
    uv = (np.stack([px, py], -1) + 0.5 - view["rect_min"]) / view["rect_size"]
    ndc_x, ndc_y = uv[..., 0] * 2 - 1, 1 - uv[..., 1] * 2
    M = view["clip_to_tw"]
    hcl = ndc_x[..., None] * M[0] + ndc_y[..., None] * M[1] + z[..., None] * M[2] + M[3]
    return hcl[..., :3] / hcl[..., 3:4]
