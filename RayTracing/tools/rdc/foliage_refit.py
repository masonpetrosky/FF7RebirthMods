"""Trace orthographic rays through animated foliage with the renderer's alpha test.

Run after verify_foliage.py on a masked dispatch with matching texture dumps.
The union of the prefab's emitted meshlets supplies a reproducible workload.
Each active placement gets its actual wind weight, but a separate local-space
strip so its silhouette is visible from above without other scenery.
"""

import argparse
import json
import subprocess
import tempfile
from pathlib import Path

import numpy as np
from check_wind_log import WALL_CHECKS, cache_data, corner_sums
from export_masks_reference import fingerprint, mask_mip, pack
from foliage_offsets import dispatch, offsets
from verify_foliage import expand, fade, rotate


def corners(meshes, packed, vertices):
    owner, local = expand(meshes[:, 2].astype(np.int64))
    tri = packed[meshes[owner, 3] + local]
    indices = (tri[:, None] >> np.array([0, 10, 20])) & 1023
    if np.any(indices >= meshes[owner, :1]):
        raise ValueError("triangle outside meshlet")
    return vertices[meshes[owner, 1:2] + indices].ravel()


def orthographic(positions, copies, side=384):
    lo = positions.min(axis=0)
    hi = positions.max(axis=0)
    size = (hi[:2] - lo[:2]).max() + 256
    if size >= 8192:
        raise ValueError("prefab too large for independent strips")
    axis = (np.arange(side) + 0.5) / side - 0.5
    rays = np.zeros((copies, side, side, 8), dtype="<f4")
    rays[:, :, :, 0] = axis * size + (hi[0] + lo[0]) / 2 + np.arange(copies)[:, None, None] * 8192
    rays[:, :, :, 1] = axis[:, None] * size + (hi[1] + lo[1]) / 2
    rays[:, :, :, 2] = hi[2] + 256
    rays[:, :, :, 6] = -1
    rays[:, :, :, 7] = hi[2] - lo[2] + 512
    return rays


def sunlight(positions, quaternion, to_sun, side=384):
    """An isolated placement seen from the receiver side, in its own BLAS coordinates."""
    inverse = quaternion * np.array([-1, -1, -1, 1])
    z = rotate(inverse[None, :], to_sun)[0]
    z /= np.linalg.norm(z)
    x = np.cross(z, [0, 0, 1] if abs(z[2]) < 0.9 else [0, 1, 0])
    x /= np.linalg.norm(x)
    basis = np.stack([x, np.cross(z, x), z])
    rays = orthographic(positions @ basis.T, 1, side)
    # orthographic starts above the geometry. Start below and trace toward the sun.
    rays[..., 2] -= rays[..., 7]
    rays[..., :3] = rays[..., :3] @ basis
    rays[..., 4:7] = z
    return rays


def check(tmp, rest, wind, frames, stride, weights, phases, ray_count):
    ids = rest.view("<u4")[:, 3]
    active = ids != 0xFFFFFFFF
    changes = []
    baseline = np.fromfile(tmp / "static.bin", "<f4").reshape(ray_count, 4)[:, 0] >= 0
    opaque = np.fromfile(tmp / "opaque.bin", "<f4").reshape(ray_count, 4)[:, 0] >= 0
    print(f"rest coverage {baseline.sum()}/{ray_count}, force opaque {opaque.sum()}")
    if not 0 < baseline.sum() < opaque.sum() or np.any(baseline & ~opaque):
        raise ValueError("no measurable cutout silhouette")
    first = None
    for i, phase in enumerate(phases):
        delta = np.zeros_like(rest[:, :3])
        delta[active] = offsets(wind, 0, frames, stride, ids[active], phase)
        expected = rest[None, :, :3] + delta * weights[:, None, None]
        soup = np.fromfile(tmp / f"soup{i}.bin", "<f4").reshape(expected.shape)
        error = np.max(np.abs(soup - expected))
        if not error < 0.001:
            raise ValueError(f"wrong deformed positions, max error {error} cm")
        update = np.fromfile(tmp / f"update{i}.bin", "<u4").reshape(ray_count, 4)
        fresh = np.fromfile(tmp / f"fresh{i}.bin", "<u4").reshape(ray_count, 4)
        distance = update[:, 0].view("<f4")
        reference = fresh[:, 0].view("<f4")
        visible = distance >= 0
        changed = np.count_nonzero(visible != baseline)
        changes.append(changed)
        diff = np.count_nonzero(visible != (reference >= 0))
        gap = np.max(np.abs(distance - reference))
        ids_changed = np.count_nonzero(np.any(update[:, 1:] != fresh[:, 1:], axis=1))
        print(
            f"phase {phase:.3f} vertex error {error:.6f} cm, flips vs rest {changed}, "
            f"vs rebuild {diff}, depth error {gap:.6f} cm, differing IDs {ids_changed}"
        )
        if diff or ids_changed or not gap < 0.01:
            raise ValueError("refit disagrees with fresh masked ray hits")
        if i == 0:
            first = update
        elif i == len(phases) - 1 and not np.array_equal(update, first):
            raise ValueError("hits failed to repeat after one full cycle")
    if not max(changes):
        raise ValueError("no motion in masked silhouette")


def base_selection(folder, other, base, element, read, x, y):
    """Require identical source data before substituting the base pass's meshlet selection."""
    if not (other / "cb_Mesh_MassiveEnvironmentRenderingGroups.bin").is_file():
        raise ValueError("not a base pass")
    _, other_read, _, other_base, _, _, bx, by = dispatch(other)
    target = base + element - other_base
    if target < 0 or not np.any((bx >> 24) == base + element):
        raise ValueError("base pass does not reference this group")
    for name in (
        "ControlPoints",
        "PrimitiveInfos",
        "Meshlets",
        "UniqueVertexIndices",
        "PrimitiveIndices",
        "Positions",
        "Texcoords",
        "DeformContextA",
        "DeformContextIndices",
    ):
        if read(name + "SRVs", element) != other_read(name + "SRVs", target):
            raise ValueError(f"{name} changed between passes")
    for name, size in (("View", None), ("Globals", 12)):
        cb = f"cb_Mesh_{name}.bin"
        if (folder / cb).read_bytes()[:size] != (other / cb).read_bytes()[:size]:
            raise ValueError(f"{name} changed between passes")
    before = np.fromfile(folder / "cb_Mesh_MassiveEnvironmentCullingGroups.bin", "<f4").reshape(-1, 4)
    after = np.fromfile(other / "cb_Mesh_MassiveEnvironmentRenderingGroups.bin", "<f4").reshape(-1, 4)
    if not np.array_equal(before[256 + element, :3], after[target, :3]):
        raise ValueError("group moved between passes")
    keep = (bx >> 24) == base + element
    bx, by = bx[keep], by[keep]
    prepass = set(zip(x.tolist(), y.tolist(), strict=True))
    drawn = set(zip(bx.tolist(), by.tolist(), strict=True))
    print(f"meshlet instances prepass {len(prepass)}, base {len(drawn)}, shared {len(prepass & drawn)}")
    return bx, by


def cut_selection(folder, element, primitive_infos, prefab, meshes, vertices, packed, positions):
    """Reconstruct the actual BLAS mesh runs from the cut_test input, independent of visibility."""

    def blob(name):
        return (folder / f"g{element}_{name}.bin").read_bytes()

    if blob("primitive_infos") != primitive_infos:
        raise ValueError("cut and dispatch prefab tables differ")
    info = np.frombuffer(primitive_infos, "<u4").reshape(-1, 36)[prefab]
    first, last = map(int, info[:2])
    materials = np.frombuffer(blob("mesh_infos"), "<u4").reshape(-1, 28)[:, 0]
    bounds = np.frombuffer(blob("cull_data"), "<f4").reshape(-1, 17)[:, :4]
    words = np.frombuffer(blob("expected"), "<u4")
    if not len(words) or words[0] != len(materials) or not 0 <= first <= last < len(materials):
        raise ValueError("wrong mesh count or prefab range")
    runs = []
    at = 1
    for mesh, material in enumerate(materials):
        if at >= len(words) or int(words[at]) > len(words) - at - 1:
            raise ValueError("truncated meshlet run")
        count = int(words[at])
        ids = words[at + 1 : at + 1 + count]
        at += 1 + count
        if not first <= mesh <= last:
            continue
        if not count or len(np.unique(ids)) != count or ids.max() >= min(len(meshes), len(bounds)):
            raise ValueError("invalid meshlet selection")
        chosen = meshes[ids].astype(np.int64)
        nv, v, nt, t = chosen.T
        if np.any((nv > 128) | (nt > 128) | (v + nv > len(vertices)) | (t + nt > len(packed))):
            raise ValueError("meshlet outside captured arrays")
        part = corners(chosen, packed, vertices)
        if not len(part) or part.max() >= len(positions):
            raise ValueError("inactive triangles in cut")
        sphere = np.repeat(bounds[ids], 3 * nt, axis=0)
        xyz = positions[part]
        delta = xyz - sphere[:, :3]
        if not np.isfinite(xyz).all() or np.any(np.linalg.norm(delta, axis=1) > 2 * sphere[:, 3] + 20):
            raise ValueError("position outside meshlet bounds")
        print(f"mesh {mesh}, material {material}, {count} meshlets, {len(part) // 3} triangles")
        runs.append((int(material), part))
    if at != len(words):
        raise ValueError("unexpected data after meshlet runs")
    return runs


def verify_wall_cache(parts, ids, xyz, cached_ids):
    """Check every decoded corner against the mode 7 compact index layout before tracing."""
    if len(parts) != 2 or len(xyz) != 12 * 10257 * 2 or len(cached_ids) != 54484:
        raise ValueError("unexpected wall clip sizes")
    if corner_sums(parts) != WALL_CHECKS:
        raise ValueError("triangle winding or membership differs from the wall cut")
    offset = 0
    for part, start, end in zip(parts, (93731, 177560), (142833, 182942), strict=True):
        if not np.array_equal(np.unique(part), np.arange(start, end)):
            raise ValueError("cut does not cover the expected wall vertex run")
        selected = cached_ids[part - start + offset]
        if not np.array_equal(selected, ids[part]):
            raise ValueError("compact deformation indices disagree with corner indices")
        offset += end - start
    if not np.array_equal(np.unique(cached_ids[cached_ids != 0xFFFFFFFF]), np.arange(10257)):
        raise ValueError("incomplete animation coverage")


def compare_poses(tmp, exe, rest, moving, delta, placements, strengths):
    for shared in (False, True):
        levels = np.zeros(97, "<u4")
        if shared:
            levels[placements] = np.rint(strengths * 4).astype("<u4")
            amounts = np.arange(1, 5, dtype="<f4") / 4
        else:
            amounts = strengths[placements == 18].astype("<f4")
            levels[18] = int(amounts[0] > 0)
        levels.tofile(tmp / "levels.bin")
        expected = np.tile(rest[:, :3], (len(amounts), 1, 1))
        expected[:, moving] += delta * amounts[:, None, None]
        expected.tofile(tmp / "expected.bin")
        command = [str(exe.resolve())]
        if shared:
            command.append("--shared")
        subprocess.run(command, cwd=tmp, check=True, timeout=60)


def run(args, tmp):
    folder, element, prefab = args.folder, args.element, args.prefab
    _, read, uints, base, clock, _, x, y = dispatch(folder)
    selected = (x >> 24) == base + element
    x, y = x[selected], y[selected]
    points = uints("ControlPointsSRVs", element, 8)
    use = (points[y & 0xFFFFF, 0] & 0x3FFFFFFF) == prefab
    if not use.any():
        raise ValueError("prefab absent")
    drawn = np.unique(y[use] & 0xFFFFF)
    placements = np.flatnonzero((points[:, 0] & 0x3FFFFFFF) == prefab)
    instances = points[placements].view("<f4")
    info = uints("PrimitiveInfosSRVs", element, 36)[prefab]
    if (int(info[3]) >> 2) & 3 != 1:
        raise ValueError("expected direct deformation")
    params = info.view("<f4")
    view = np.fromfile(folder / "cb_Mesh_View.bin", "<f4")
    groups = np.fromfile(folder / "cb_Mesh_MassiveEnvironmentCullingGroups.bin", "<f4").reshape(-1, 4)
    origin = np.fromfile(folder / "cb_Mesh_Globals.bin", "<f4", count=3)
    centre = instances[:, 1:4] + groups[256 + element, :3] + origin + rotate(instances[:, 4:], params[24:27])
    away = centre - view[300:303]
    forward = view[114:126:4]
    if args.costa_wall:
        if prefab != 1 or fingerprint(points.tobytes(), len(points), 32) != 0xA5196A80FD778F3E:
            raise ValueError("expected Costa street prefab 1")
        # Rounded log values from the mode 6 stationary wall view.
        away = centre - [219140, -113680, 1267]
        h, t = np.deg2rad([157.5, -10])
        forward = np.array([np.cos(t) * np.cos(h), np.cos(t) * np.sin(h), np.sin(t)])
    weights = fade(away, forward, view[688], params[27], params[35])
    positive = weights > 0
    active = positive & np.isin(placements, drawn)
    if args.costa_wall:
        active = positive & (placements == 18)
        print("point 18, replaying at the wall view's fade")
    behind = np.count_nonzero(positive & (away @ forward <= 0))
    print(f"group placements {len(placements)}, positive fade {positive.sum()} including {behind} behind camera")
    if args.base:
        # Change only the meshlet union. Otherwise base pass culling changes the pose count too.
        x, y = base_selection(folder, args.base, base, element, read, x, y)
        use = (points[y & 0xFFFFF, 0] & 0x3FFFFFFF) == prefab
        if not use.any():
            raise ValueError("prefab absent from base pass")
        missing = np.setdiff1d(placements[active], y[use] & 0xFFFFF)
        print(f"selected moving placements absent from base pass {missing.tolist()}")
    weights = weights[active].astype("<f4")
    if not 1 <= len(weights) <= 16:
        raise ValueError("need 1 to 16 moving placements")
    print(f"element {element} prefab {prefab}, weights {weights.round(4)}", flush=True)
    weights.tofile(tmp / "weights.bin")
    start, frames, stride = (int(info[i]) for i in (4, 12, 13))
    wind = read("DeformContextASRVs", element)[start : start + frames * stride * 16]
    if not frames or not stride or len(wind) != frames * stride * 16:
        raise ValueError("incomplete animation")
    (tmp / "wind.bin").write_bytes(wind)
    np.array([frames, stride], "<u4").tofile(tmp / "settings.bin")
    now = np.float32(clock) * np.float32(59.9401) * params[31] + np.float32(prefab)
    phases = np.array([now + frames * i / 4 for i in (0, 1, 2, 3, 0)], "<f4")
    phases.tofile(tmp / "phases.bin")
    table = json.loads((folder / "mask_table.json").read_text())
    limit = int(np.fromfile(folder / "cb_Pixel_Globals.bin", "<u4")[4])
    first = int(groups.view("<u4")[element, 2])
    meshes = uints("MeshletsSRVs", element, 4)
    vertices = uints("UniqueVertexIndicesSRVs", element, 1).ravel()
    packed = uints("PrimitiveIndicesSRVs", element, 1).ravel()
    parts, records, masks = [], [], []
    total = 0
    positions = np.frombuffer(read("PositionsSRVs", element), "<f4")
    positions = positions[: positions.size // 3 * 3].reshape(-1, 3)
    if args.cut:
        runs = cut_selection(
            args.cut, element, read("PrimitiveInfosSRVs", element), prefab, meshes, vertices, packed, positions
        )
    else:
        runs = []
        for material in np.unique(y[use] >> 20).tolist():
            ids = np.unique(x[use & ((y >> 20) == material)] & 0xFFFFFF)
            runs.append((material, corners(meshes[ids], packed, vertices)))
    for material, part in runs:
        slot = min(first + material, max(limit, 1) - 1)
        alpha, _ = mask_mip(args.textures, table[slot])
        h, w = alpha.shape
        records.append([total, 0xC0000000 | ((h - 1) << 21) | ((w - 1) << 12) | len(parts)])
        masks.append(pack(alpha >= 128).tobytes().ljust(32768, b"\x00"))
        parts.append(part)
        total += len(part) // 3
    np.array(records, "<u4").tofile(tmp / "records.bin")
    (tmp / "masks.bin").write_bytes(b"".join(masks))
    np.array([len(part) // 3 for part in parts], "<u4").tofile(tmp / "counts.bin")
    indices = np.concatenate(parts)
    uints("TexcoordsSRVs", element, 1).ravel()[indices].tofile(tmp / "uv.bin")
    rest = np.zeros((len(indices), 4), dtype="<f4")
    rest[:, :3] = positions[indices]
    full_ids = uints("DeformContextIndicesSRVs", element, 1).ravel()
    if args.cut and args.costa_wall:
        xyz, cached_ids = cache_data(read, uints)
        verify_wall_cache(parts, full_ids, xyz, cached_ids)
        if args.pose_test:
            compact = np.concatenate((parts[0] - 93731, parts[1] - 177560 + 49102))
            np.concatenate((xyz, cached_ids, compact)).astype("<u4").tofile(tmp / "arena.bin")
        if args.map_test:
            # Vary triangle order without changing winding or the mesh record boundaries.
            for reverse in (False, True):
                order = -1 if reverse else 1
                np.concatenate([part.reshape(-1, 3)[::order] for part in parts]).astype("<u4").tofile(
                    tmp / "corners.bin"
                )
                subprocess.run([args.map_test.resolve(), "corners.bin"], cwd=tmp, check=True, timeout=60)
        raw = np.frombuffer(wind, "<u2").reshape(-1, 8)[:, :3]
        if not np.array_equal(raw, xyz.view("<u2").reshape(-1, 4)[:, :3]):
            raise ValueError("compact clip disagrees with the original XYZ deltas")
    ids = full_ids[indices]
    animated = ids[ids != 0xFFFFFFFF]
    if not len(animated) or animated.max() >= stride:
        raise ValueError("missing or invalid deformation indices")
    print(f"{len(animated)}/{len(ids)} animated corners, {len(np.unique(animated))}/{stride} unique offsets")
    rest.view("<u4")[:, 3] = ids
    rest.tofile(tmp / "rest.bin")
    if args.pose_test and args.costa_wall and args.cut:
        if len(points) != 97:
            raise ValueError("unexpected Costa placement count")
        np.concatenate((points.ravel(), info)).tofile(tmp / "copies.bin")
        np.array([*origin, 0, *groups[256 + element, :3], 0], "<f4").tofile(tmp / "globals.bin")
        view[300:303] = [219140, -113680, 1267]
        moving = ids != 0xFFFFFFFF
        for seconds, heading in ((clock, 157.5), (0.0, 157.5), (3.6, 157.5), (78.9, 157.5), (clock, 90), (clock, 270)):
            yaw, pitch = np.deg2rad([heading, -10])
            view[114:126:4] = [np.cos(pitch) * np.cos(yaw), np.cos(pitch) * np.sin(yaw), np.sin(pitch)]
            strengths = fade(away, view[114:126:4], view[688], params[27], params[35])
            view[693] = seconds
            view.tofile(tmp / "view.bin")
            phase = view[693] * np.float32(59.9401) * params[31] + np.float32(prefab)
            delta = offsets(wind, 0, frames, stride, ids[moving], phase)
            compare_poses(tmp, args.pose_test, rest, moving, delta, placements, strengths)
    if args.costa_wall:
        rays = sunlight(rest[:, :3], instances[active, 4:][0], np.array([-0.038, 0.865, 0.500]))
    else:
        rays = orthographic(rest[:, :3], len(weights))
    rays.tofile(tmp / "rays.bin")
    exe = args.exe.resolve()
    subprocess.run([exe, "--time"] if args.time else [exe], cwd=tmp, check=True, timeout=120)
    if not args.time:
        check(tmp, rest, wind, frames, stride, weights, phases, rays.size // 8)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("textures", type=Path)
    parser.add_argument("--exe", type=Path, default=Path("RayTracing/build/foliage_refit.exe"))
    parser.add_argument("--element", type=int, default=2)
    parser.add_argument("--prefab", type=int, default=3)
    parser.add_argument("--costa-wall", action="store_true", help="trace the point 18 shadow proxy with --prefab 1")
    source = parser.add_mutually_exclusive_group()
    source.add_argument("--base", type=Path, help="use the base pass meshlet union after verifying identical streams")
    source.add_argument("--cut", type=Path, help="use the complete cut from the cut_test input folder")
    parser.add_argument(
        "--time", action="store_true", help="time updates and ray queries separately without validation"
    )
    parser.add_argument("--map-test", type=Path, help="also verify the GPU wind map on the wall cut")
    parser.add_argument("--pose-test", type=Path, help="compare the live pose shader to the wall cut")
    options = parser.parse_args()
    if (options.map_test or options.pose_test) and not (options.costa_wall and options.cut):
        parser.error("--map-test and --pose-test require --costa-wall and --cut")
    with tempfile.TemporaryDirectory(dir=options.folder) as work:
        run(options, Path(work))
