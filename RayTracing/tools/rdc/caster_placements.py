"""Identify sunlight blockers by world origin in an InspectMeshViews=6 or 10 dump.

Compare one Costa wall view to the street base pass. Coordinates for --box
are in 3840 x 2160 output pixels, with the right and bottom edges excluded.
Use the same save, region and world origin. Check the camera before comparing
two dumps. Matching one position alone does not identify a specific triangle.
"""

import argparse
import struct
from pathlib import Path

import numpy as np
from export_masks_reference import fingerprint
from foliage_offsets import dispatch


def street(folder):
    _, _, uints, *_ = dispatch(folder)
    points = uints("ControlPointsSRVs", 2, 8)
    if fingerprint(points.tobytes(), len(points), 32) != 0xA5196A80FD778F3E:
        raise ValueError("expected Costa street palms in base pass element 2")
    groups = np.fromfile(folder / "cb_Mesh_MassiveEnvironmentRenderingGroups.bin", "<f4").reshape(-1, 4)
    origin = np.fromfile(folder / "cb_Mesh_Globals.bin", "<f4", count=3)
    return points.view("<f4")[:, 1:4] + groups[2, :3] + origin, points[:, 0] & 0x3FFFFFFF


def read(path, box, *, grid=None):
    if not path.name.startswith("caster_"):
        raise ValueError("expected a caster dump, not a camera depth check")
    raw = path.read_bytes()
    if len(raw) < 8:
        raise ValueError("truncated header")
    w, h = struct.unpack_from("<II", raw)
    if not w or not h or len(raw) != 8 + 16 * w * h:
        raise ValueError("invalid caster image dimensions")
    if grid is not None and (w, h) != grid:
        raise ValueError(f"expected grid {grid} in {path.name}")
    data = np.frombuffer(raw, "<f4", offset=8).reshape(h, w, 4)
    left, top, right, bottom = box
    if not 0 <= left < right <= 3840 or not 0 <= top < bottom <= 2160:
        raise ValueError("expected a box inside the 4K picture")
    x = (np.arange(w) + 0.5) * 3840 / w
    y = (np.arange(h) + 0.5) * 2160 / h
    patch = data[(y >= top) & (y < bottom)][:, (x >= left) & (x < right)].reshape(-1, 4)
    tags = patch[:, 3]
    if not len(patch) or not np.isfinite(patch).all() or np.any(tags < -1) or np.any(tags != np.floor(tags)):
        raise ValueError("empty or invalid caster data")
    return patch


def wall_sequence(paths, box, origin):
    """Count hard-shadow changes on the same wall rays, excluding ambiguous captures."""
    if len(paths) < 2:
        raise ValueError("expected at least two wall samples")
    masks = []
    for i, path in enumerate(paths):
        if i and path != paths[0].with_name(f"caster_{int(paths[0].stem.removeprefix('caster_')) + i}.bin"):
            raise ValueError("expected consecutive caster pictures from one run")
        data = read(path, box, grid=(480, 270))
        tags = data[:, 3].astype(np.int64)
        blocked = tags > 0
        if np.any(tags < 0) or not blocked.any() or blocked.all():
            raise ValueError(f"{path.name}: expected a partially shaded wall with valid samples")
        if np.any((tags[blocked] & 7) != 6) or np.any(np.linalg.norm(data[blocked, :3] - origin, axis=1) > 0.125):
            raise ValueError(f"{path.name}: unexpected caster on the wall")
        masks.append(blocked)
    states = np.stack(masks)
    counts = states.sum(axis=1)
    fraction = states.mean(axis=0)
    return {
        "pictures": len(paths),
        "samples": states.shape[1],
        "min_blocked": int(counts.min()),
        "max_blocked": int(counts.max()),
        "changed": int(np.count_nonzero((fraction > 0) & (fraction < 1))),
        "mixed_10_90": int(np.count_nonzero((fraction >= 0.1) & (fraction <= 0.9))),
        "mean_flips": float(np.mean(np.count_nonzero(states[1:] != states[:-1], axis=1))),
    }


def report(data, placements, prefabs):
    tags = data[:, 3].astype(np.int64)
    hits = tags > 0
    masked = (tags & 7) == 6
    print(f"{len(tags)} samples, {(tags < 0).sum()} unavailable, {(tags == 0).sum()} clear, {hits.sum()} blocked")
    if not hits.any():
        return
    origins, which, counts = np.unique(data[hits, :3], axis=0, return_inverse=True, return_counts=True)
    masked_counts = np.bincount(which.ravel(), weights=masked[hits], minlength=len(counts))
    for i in counts.argsort()[::-1][:12]:
        xyz = origins[i]
        distances = np.linalg.norm(placements - xyz, axis=1)
        # Allow a few float roundoff steps from subtracting the view translation.
        close = np.flatnonzero(distances <= 0.125)
        names = ", ".join(f"point {k} prefab {prefabs[k]}" for k in close)
        pos = " ".join(f"{v:.3f}" for v in xyz)
        print(f"{counts[i]} hits ({int(masked_counts[i])} masked) at {pos}, {names or 'no palm match'}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path, help="Costa base pass event 12588")
    parser.add_argument("images", nargs="+", type=Path)
    parser.add_argument("--box", nargs=4, type=int, default=[940, 235, 1290, 455])
    parser.add_argument("--wall", action="store_true", help="compare consecutive pictures of point 18 at CheckStep=4")
    args = parser.parse_args()
    positions, ids = street(args.folder)
    if args.wall:
        print(wall_sequence(args.images, args.box, positions[18]))
        raise SystemExit(0)
    for path in args.images:
        print(path.name)
        report(read(path, args.box), positions, ids)
