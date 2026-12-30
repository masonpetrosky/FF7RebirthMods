"""Estimate the cost and geometry error of sharing Costa palm poses during a turn.

Run on the Costa masked prepass event 3848. This measures local deformation
before visibility and shading. It cannot predict the number of changed pixels.
"""

import argparse
from pathlib import Path

import numpy as np
from export_masks_reference import fingerprint
from foliage_offsets import dispatch
from verify_foliage import fade, rotate


def errors(weights, levels, peak):
    """Bound static and frame-to-frame errors with the sampled wind phase held fixed."""
    if levels < 1 or not np.isfinite(peak) or peak <= 0:
        raise ValueError("expected positive pose count and peak")
    if weights.ndim != 2 or len(weights) < 2 or not np.all((weights >= 0) & (weights <= 1)):
        raise ValueError("expected at least two headings with valid fade weights")
    chosen = np.rint(weights * levels).astype(int)
    residual = chosen / levels - weights
    changed = np.diff(chosen, axis=0) != 0
    used = np.array([len(np.unique(row[row > 0])) for row in chosen])
    return {
        "min_used": int(used.min()),
        "max_used": int(used.max()),
        "switches": int(changed.sum()),
        "max_switches": int(changed.sum(axis=1).max()),
        "error_cm": float(np.abs(residual).max() * peak),
        "step_error_cm": float(np.abs(np.diff(residual, axis=0)).max() * peak),
    }


def sweep(folder):
    _, read, uints, *_ = dispatch(folder)
    points = uints("ControlPointsSRVs", 2, 8)
    if fingerprint(points.tobytes(), len(points), 32) != 0xA5196A80FD778F3E:
        raise ValueError("expected Costa street palms")
    info = uints("PrimitiveInfosSRVs", 2, 36)[1]
    if tuple(info[[4, 12, 13]]) != (1578624, 12, 10257):
        raise ValueError("expected prefab 1 clip")
    blob = read("DeformContextASRVs", 2)
    vectors = np.frombuffer(blob, "<f2", count=12 * 10257 * 8, offset=int(info[4])).reshape(-1, 8)
    peak = np.linalg.norm(vectors[:, :3].astype(np.float64), axis=1).max()
    copies = points[(points[:, 0] & 0x3FFFFFFF) == 1].view("<f4")
    params = info.view("<f4")
    origin = np.fromfile(folder / "cb_Mesh_Globals.bin", "<f4", count=3)
    groups = np.fromfile(folder / "cb_Mesh_MassiveEnvironmentCullingGroups.bin", "<f4").reshape(-1, 4)
    view = np.fromfile(folder / "cb_Mesh_View.bin", "<f4")
    centres = copies[:, 1:4] + groups[258, :3] + origin + rotate(copies[:, 4:], params[24:27])
    relative = centres - [219140, -113680, 1267]
    # Include the closing interval, starting at the caster-identification camera.
    headings = np.deg2rad(157.5 + np.arange(721) * 0.5)
    pitch = np.deg2rad(-10)
    weights = []
    for yaw in headings:
        forward = np.array([np.cos(pitch) * np.cos(yaw), np.cos(pitch) * np.sin(yaw), np.sin(pitch)])
        weights.append(fade(relative, forward, view[688], params[27], params[35]))
    return np.stack(weights), peak


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    args = parser.parse_args()
    weights, peak = sweep(args.folder)
    print(f"{weights.shape[1]} placements, peak {peak:.4f} cm")
    print("Wall counts for rest through full strength:", np.bincount(np.rint(weights[0] * 4).astype(int)))
    for levels in (1, 2, 4, 8, 16):
        print(levels, errors(weights, levels, peak))
