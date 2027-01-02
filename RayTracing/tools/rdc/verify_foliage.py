"""Verify wind against the masked prepass or base pass. Use --weighted for type 0 prepass records.

Pass one event dumped with RDC_SAVEBUF and RDC_MSOUT=1 in the same replay.
GPU batch order can change between replays of a single frame.
"""

import argparse
import hashlib
import json
import subprocess
import tempfile
from pathlib import Path

import numpy as np
from foliage_offsets import dispatch, offsets


def rotate(q, p):
    twice = 2 * np.cross(q[:, :3], p)
    return p + q[:, 3:] * twice + np.cross(q[:, :3], twice)


def fade(relative, forward, near, radius, rate):
    """Distance factor at the near side of a sphere, including the off-axis projection."""
    z = relative @ forward
    d2 = np.sum(relative * relative, axis=1)
    lateral = np.sqrt(np.maximum(0, d2 - z * z))
    tangent = np.sqrt(np.maximum(0, d2 - radius * radius))
    cosine = (z * tangent - radius * lateral) / np.maximum(d2, 1e-20)
    clipped = (d2 < radius * radius) | (near > tangent * cosine)
    edge = lateral + np.sqrt(np.maximum(0, radius * radius - (near - z) ** 2))
    # This near-plane expression follows the captured shader, including near squared.
    cosine = np.where(clipped, near / np.abs(near * near + edge), cosine)
    distance = np.where(z + radius > near, cosine * np.maximum(near, z - radius), 0)
    return np.clip(1 - rate * distance, 0, 1)


def weighted_pose(read, element, record, phase, ids, pos, amount):
    """Type 0. A contains four rigid transforms per key, B gives UNORM8 weights and C gives local pivots."""
    a, b, c = (read(f"DeformContext{k}SRVs", element) for k in "ABC")
    frames = int(record[12])
    if frames < 1 or frames * 64 > record[5] or record[9] < 32 or np.any(ids >= record[7] // 4):
        raise ValueError("animation outside the prefab's records")
    keys = np.frombuffer(a, "<f2", count=frames * 32, offset=int(record[4])).reshape(frames, 4, 8)
    weights = np.frombuffer(b, "u1", count=int(record[7]), offset=int(record[6])).reshape(-1, 4)
    pivots = np.frombuffer(c, "<f2", count=16, offset=int(record[8])).reshape(4, 4)[:, :3].astype(np.float32)
    time = np.float32(phase + 0.5)
    frame = int(time)
    t = np.float32(time - frame)
    lhs, rhs = keys[[(frame - 1) % frames, frame % frames]].astype(np.float32)
    shift = lhs[:, :3] + t * (rhs[:, :3] - lhs[:, :3])
    q0, q1 = lhs[:, 4:], rhs[:, 4:]
    dot = (q0 * q1).sum(axis=1, keepdims=True)
    angle = np.arccos(np.clip(abs(dot), 0, 1))
    flip = np.where(dot < 0, np.float32(-1), np.float32(1))
    q = np.sin((1 - t) * angle) * q0 + flip * np.sin(t * angle) * q1
    # The shader tries a linear interpolation, then the nearest endpoint, if the arc collapses.
    q = np.where((q * q).sum(axis=1, keepdims=True) < 1e-6, q0 + t * (q1 - q0), q)
    q = np.where((q * q).sum(axis=1, keepdims=True) < 1e-6, q0 if t < 0.5 else q1, q)
    q /= np.linalg.norm(q, axis=1, keepdims=True)
    w = amount[:, None] * (weights[ids].astype(np.float32) / 255)
    result = pos * np.clip(1 - w.sum(axis=1, keepdims=True), 0, 1)
    for j in range(4):
        moved = rotate(q[j : j + 1], pos - pivots[j]) + pivots[j] + shift[j]
        result += w[:, j : j + 1] * moved
    return result


def weighted_cycle(read, element, record, ids, pos, amount, view, world, q):
    """Compare shared poses at all stored keys, holding the captured camera and meshlet set fixed."""
    steps = (0, 1, 2, 4, 8, 16)
    maxima = np.zeros(len(steps))
    counts = [len(np.unique(v[v > 0])) for v in (np.rint(amount * n) for n in steps)]
    rest = project(view, world, q, pos)
    visible = 0
    for frame in range(int(record[12])):
        phase = frame + 0.5
        moved = weighted_pose(read, element, record, phase, ids, pos, amount)
        ref = project(view, world, q, moved)
        keep = (ref[:, 3] > view[688]) & np.all(abs(ref[:, :2]) < ref[:, 3:], axis=1)
        if not keep.any():
            continue
        visible += 1
        ndc = ref[keep, :2] / ref[keep, 3:]
        for i, n in enumerate(steps):
            trial = rest
            if n:
                shared = weighted_pose(read, element, record, phase, ids, pos, np.rint(amount * n) / n)
                trial = project(view, world, q, shared)
            if np.any(trial[keep, 3] <= 0):
                maxima[i] = np.inf
                continue
            shift = trial[keep, :2] / trial[keep, 3:] - ndc
            maxima[i] = max(maxima[i], np.max(abs(shift * (view[636:638] * 0.5))))
    print(f"  keys in view {visible}, steps {steps}, nonzero poses {counts}, max pixels per axis {maxima.round(4)}")


def output(post, first, count):
    digest = hashlib.sha256((post / "shader_Mesh.bin").read_bytes()).hexdigest()
    rendering = digest == "a1cbfa228a9a5b6b24092befcd165f64274ab096f2a0f196297a94dd4b5e8ef0"
    if not rendering and digest != "f0a765531666431cfc5bc1b6f8d09329d1207237b662fc5e9be1a195942937ea":
        raise ValueError("unsupported mesh shader")
    width = 25 if rendering else 8
    meta = json.loads((post / "msout.json").read_text())
    indices, sizes = np.array(meta["meshletSizes"][:count], dtype=np.int64).T
    if len(sizes) < count or np.any(sizes <= 0) or meta["vertexByteStride"] != width * 4:
        raise ValueError("unexpected meshlet count or output layout")
    if meta["indexByteStride"] != 4 or np.any(indices % 3) or np.any(indices < 0):
        raise ValueError("unexpected post-transform triangle layout")
    starts = np.cumsum(sizes) - sizes
    vertices = np.fromfile(post / "msout_vertices.bin", "<f4", count=int(sizes.sum()) * width).reshape(-1, width)
    if not rendering and not np.array_equal(
        vertices.view("<u4")[:, 7], np.repeat(np.arange(first, first + count), sizes)
    ):
        raise ValueError("unexpected batch order in post-transform vertices")
    triangles = np.fromfile(post / "msout_indices.bin", "<u4", count=int(indices.sum())).reshape(-1, 3)
    return vertices, starts, sizes, triangles, indices // 3


def expand(counts):
    """The meshlet and local index of each emitted entry."""
    owner = np.repeat(np.arange(len(counts)), counts)
    local = np.arange(len(owner)) - np.repeat(np.cumsum(counts) - counts, counts)
    return owner, local


def project(view, world, q, positions):
    translated = rotate(q, positions) + (world + view[312:315])
    matrix = view[:16].reshape(4, 4)
    return translated @ matrix[:3] + matrix[3]


def gpu_check(exe, folder, view, record, blob, world, q, positions, ids, ref):
    """Pass raw records and meshlet-expanded inputs to the offline shader."""
    rows = np.zeros((len(ids), 12), dtype="<f4")
    rows[:, :3] = positions
    rows.view("<u4")[:, 3] = ids
    rows[:, 4:7] = world
    rows[:, 8:] = q
    with tempfile.TemporaryDirectory(dir=folder) as tmp:
        path = Path(tmp)
        (path / "input.bin").write_bytes(view[:704].tobytes() + record.tobytes() + rows.tobytes())
        (path / "wind.bin").write_bytes(blob)
        subprocess.run([exe.resolve()], cwd=path, check=True)
        actual = np.fromfile(path / "clip.bin", "<f4").reshape(ref.shape)
        fallback = np.fromfile(path / "rest.bin", "<f4").reshape(ref.shape)
        rest = project(view, world, q, positions)
        if not np.max(np.abs(fallback - rest)) < 0.1:
            raise ValueError("missing animation buffer did not preserve rest pose")
        return np.max(np.abs(actual - ref))


def compare_poses(view, ref, rest, bent, full, amount):
    """Measure the screen-space cost of sharing poses between instances of this prefab."""
    inside = (ref[:, 3] > view[688]) & np.all(np.abs(ref[:, :2]) <= ref[:, 3:], axis=1)
    if not inside.any():
        return
    size = view[636:638] / 2
    pixels = ref[inside, :2] / ref[inside, 3:] * size
    print(f"  {len(pixels)} indexed entries in viewport, displacement in internal pixels")
    for steps in (0, 1, 2, 4, 8, 16, None):
        if steps is None:
            clip = bent
            weight = amount
        else:
            weight = np.rint(amount * steps) / max(steps, 1)
            clip = rest + (full - rest) * weight[:, None]
        poses = np.unique(weight[weight > 0])
        visible = clip[inside]
        if np.any(visible[:, 3] <= 0):
            print(f"  steps={steps} crosses eye plane")
            continue
        delta = np.linalg.norm(visible[:, :2] / visible[:, 3:] * size - pixels, axis=1)
        print(
            f"  steps={steps} poses={len(poses)} p95={np.percentile(delta, 95):.4f} "
            f"max={delta.max():.4f} over 1px={np.count_nonzero(delta > 1)}"
        )


def cycle(view, rest, q, amount, blob, record, ids):
    """Estimate the effect of sharing poses at each stored key with the same camera and meshlets."""
    steps = (0, 1, 2, 4, 8, 16)
    maxima = np.zeros(len(steps))
    frames = int(record[12])
    for frame in range(frames):
        delta = offsets(blob, int(record[4]), frames, int(record[13]), ids, frame + 0.5)
        shift = rotate(q, delta) @ view[:16].reshape(4, 4)[:3]
        exact = rest + shift * amount[:, None]
        inside = (exact[:, 3] > view[688]) & np.all(np.abs(exact[:, :2]) <= exact[:, 3:], axis=1)
        if not inside.any():
            continue
        ndc = exact[inside, :2] / exact[inside, 3:]
        for i, n in enumerate(steps):
            weight = np.rint(amount[inside] * n) / max(n, 1)
            trial = rest[inside] + shift[inside] * weight[:, None]
            if np.any(trial[:, 3] <= 0):
                maxima[i] = np.inf
                continue
            error = (trial[:, :2] / trial[:, 3:] - ndc) * (view[636:638] / 2)
            maxima[i] = max(maxima[i], np.linalg.norm(error, axis=1).max())
    print(f"  {frames} keys, max pixels for {steps} steps: {maxima.round(4)}")


def check_motion(view, emitted, wind, amount, q, world, pos, ids, blob, record, prefab):
    """Check the two interpolants for motion in the base pass, including the zero sentinel."""
    now, previous = emitted[:, -8:-4], emitted[:, -4:]
    if not np.array_equal(now[wind], emitted[wind, :4]) or np.any(emitted[~wind, -8:] != 0):
        raise ValueError("unexpected motion outputs on animated or rigid vertices")
    if not np.any(wind):
        return
    phase = view[694] * np.float32(59.9401) * record.view("<f4")[31] + np.float32(prefab)
    delta = offsets(blob, int(record[4]), int(record[12]), int(record[13]), ids[wind], phase)
    translated = rotate(q[wind], pos[wind] + delta * amount[wind, None]) + (world[wind] + view[516:519])
    matrix = view[396:412].reshape(4, 4)
    expected = translated @ matrix[:3] + matrix[3]
    error = np.max(np.abs(expected - previous[wind]))
    print(f"  previous clip max error {error:.5f}, {wind.sum()} motion entries")
    if not error < 0.1:
        raise ValueError("previous clip position discrepancy")
    # Use the previous camera for both samples to remove camera motion and jitter.
    current_phase = view[693] * np.float32(59.9401) * record.view("<f4")[31] + np.float32(prefab)
    current_delta = offsets(blob, int(record[4]), int(record[12]), int(record[13]), ids[wind], current_phase)
    fixed = expected + rotate(q[wind], (current_delta - delta) * amount[wind, None]) @ matrix[:3]
    inside = wind & (now[:, 3] > view[688]) & np.all(np.abs(now[:, :2]) <= now[:, 3:], axis=1)
    valid = inside[wind] & (previous[wind, 3] > view[688]) & (fixed[:, 3] > view[688])
    if valid.any():
        old = previous[wind][valid]
        shift = fixed[valid, :2] / fixed[valid, 3:] - old[:, :2] / old[:, 3:]
        pixels = np.linalg.norm(shift * (view[636:638] / 2), axis=1)
        print(
            f"  {len(pixels)} in view, wind displacement p95={np.percentile(pixels, 95):.5f} "
            f"max={pixels.max():.5f} internal pixels"
        )


def verify(folder, gpu=None, poses=False, weighted=False):
    _, read, uints, base, clock, first, x, y = dispatch(folder)
    elements = (x >> 24).astype(np.int64) - base
    reference, starts, sizes, triangles, counts = output(folder, first, len(x))
    triangle_starts = np.cumsum(counts) - counts
    view = np.fromfile(folder / "cb_Mesh_View.bin", "<f4")
    rendering = reference.shape[1] != 8
    if weighted and rendering:
        raise ValueError("--weighted checks the prepass only")
    group_kind = "Rendering" if rendering else "Culling"
    groups = np.fromfile(folder / f"cb_Mesh_MassiveEnvironment{group_kind}Groups.bin", "<f4").reshape(-1, 4)
    origin = np.fromfile(folder / "cb_Mesh_Globals.bin", "<f4", count=3)
    camera = view[300:303]
    forward = view[112:128].reshape(4, 4)[:3, 2]
    near = view[688]
    errors = []
    moved = 0
    for element in np.unique(elements).tolist():
        indices = np.flatnonzero(elements == element)
        point = y[indices] & 0xFFFFF
        points = uints("ControlPointsSRVs", element, 8)[point]
        prefab = points[:, 0] & 0x3FFFFFFF
        info = uints("PrimitiveInfosSRVs", element, 36)
        meshes = uints("MeshletsSRVs", element, 4)[x[indices] & 0xFFFFFF]
        if not np.array_equal(meshes[:, 0], sizes[indices]) or not np.array_equal(meshes[:, 2], counts[indices]):
            raise ValueError("wrong meshlet layout")
        primitive = uints("PrimitiveIndicesSRVs", element, 1).ravel()
        owner, local = expand(counts[indices])
        packed = primitive[meshes[owner, 3] + local]
        corners = (packed[:, None] >> np.array([0, 10, 20])) & 1023
        batch = indices[owner]
        if np.any(corners >= sizes[batch, None]) or not np.array_equal(
            corners + starts[batch, None], triangles[triangle_starts[batch] + local]
        ):
            raise ValueError("meshlet topology differs from the prepass")
        vertices = uints("UniqueVertexIndicesSRVs", element, 1).ravel()
        deform = uints("DeformContextIndicesSRVs", element, 1).ravel()
        positions = np.frombuffer(read("PositionsSRVs", element), "<f4")
        positions = positions[: positions.size // 3 * 3].reshape(-1, 3)  # discard allocation padding
        for p in np.unique(prefab).tolist():
            record = info[p]
            if ((int(record[3]) >> 2) & 3) != (0 if weighted else 1):
                continue

            params = record.view("<f4")
            use = np.flatnonzero(prefab == p)
            batch = indices[use]
            instances = points[use].view("<f4")
            world = instances[:, 1:4] + groups[element if rendering else 256 + element, :3] + origin
            q = instances[:, 4:]
            centre = world + rotate(q, params[24:27])
            amount = fade(centre - camera, forward, near, params[27], params[35])
            owner, local = expand(sizes[batch])
            vertex = vertices[meshes[use, 1][owner] + local]
            emitted = reference[starts[batch][owner] + local]
            ref = emitted[:, :4]
            ids = deform[vertex]
            active = ids != 0xFFFFFFFF
            local_pos = positions[vertex].copy()
            delta = None
            phase = np.float32(clock) * np.float32(59.9401) * params[31] + np.float32(p)
            wind = active & (amount[owner] > 0)
            blob = read("DeformContextASRVs", element) if np.any(wind) else None
            if blob is not None:
                if weighted:
                    local_pos[wind] = weighted_pose(
                        read, element, record, phase, ids[wind], local_pos[wind], amount[owner[wind]]
                    )
                else:
                    delta = np.zeros_like(local_pos)
                    delta[active] = offsets(blob, int(record[4]), int(record[12]), int(record[13]), ids[active], phase)
                    local_pos += delta * amount[owner, None]
                if gpu:
                    header = record.copy()
                    header[0] = p  # prefab index for the phase, in place of the unused mesh index
                    if weighted:
                        # Rebase B and C into the single animation SRV used by the test.
                        header[6] += len(blob)
                        blob = bytes(blob) + bytes(read("DeformContextBSRVs", element))
                        header[8] += len(blob)
                        blob += bytes(read("DeformContextCSRVs", element))
                    maximum = gpu_check(
                        gpu, folder, view, header, blob, world[owner], q[owner], positions[vertex], ids, ref
                    )
                    print(f"GPU max={maximum:.5f}")
                    if not maximum < 0.1:
                        raise ValueError("GPU clip position discrepancy")

            rest = project(view, world[owner], q[owner], positions[vertex])
            if rendering:
                check_motion(
                    view, emitted, wind, amount[owner], q[owner], world[owner], positions[vertex], ids, blob, record, p
                )
            bent = project(view, world[owner], q[owner], local_pos)
            if weighted and wind.any():
                if poses:
                    weighted_cycle(
                        read, element, record, ids[wind], positions[vertex[wind]], amount[owner[wind]],
                        view, world[owner[wind]], q[owner[wind]],
                    )
                inside = wind & (ref[:, 3] > near) & np.all(abs(ref[:, :2]) < ref[:, 3:], axis=1)
                if inside.any():

                    def pixels(v, take=inside):
                        return v[take, :2] / v[take, 3:] * (view[636:638] * 0.5)

                    before = np.max(abs(pixels(rest) - pixels(ref)))
                    after = np.max(abs(pixels(bent) - pixels(ref)))
                    print(f"  max visible error per axis in pixels {before:.5f} -> {after:.5f}")
                    if not after < 0.01:
                        raise ValueError("weighted wind displacement mismatch")
            baseline = np.max(np.abs(rest - ref), axis=1)
            fitted = np.max(np.abs(bent - ref), axis=1)
            moved += int(np.count_nonzero(baseline > 0.1))
            points_moving = np.unique(point[use][owner[wind]])
            print(
                f"moving points={len(points_moving)}/{len(np.unique(point[use]))} "
                f"distinct fades={len(np.unique(amount[owner[wind]]))} moving entries={wind.sum()}"
            )
            print(
                f"element {element} prefab {p} n={len(vertex)} indexed={active.sum()} "
                f"fade={amount.min():.3f}..{amount.max():.3f} rest max={baseline.max():.5f} "
                f"corrected max={fitted.max():.5f}, p99={np.percentile(fitted, 99):.5f}"
            )
            if poses and delta is not None and blob is not None:
                unique = np.unique(x[batch] & 0xFFFFFF, return_index=True)[1]
                print(f"  {len(unique)} unique meshlets, {counts[batch[unique]].sum()} triangles in union")
                full = project(view, world[owner], q[owner], positions[vertex] + delta)
                compare_poses(view, ref[active], rest[active], bent[active], full[active], amount[owner[active]])
                cycle(view, rest[wind], q[owner[wind]], amount[owner[wind]], blob, record, ids[wind])
            errors.append(fitted)
    if not moved:
        raise ValueError("no measurable deformation in the selected animation records")
    return np.concatenate(errors)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--gpu", type=Path, help="path to foliage_test.exe for GPU validation")
    parser.add_argument("--poses", action="store_true", help="compare quantized wind weights in internal pixels")
    parser.add_argument("--weighted", action="store_true", help="type 0 skinning with four wind transforms")
    args = parser.parse_args()
    values = verify(args.folder, args.gpu, args.poses, args.weighted)
    print(f"Checked {len(values)} output vertices")
    if not np.all(values < 0.1):
        raise SystemExit("clip position discrepancy")
