"""Compare the live wind shaders against RenderDoc data, including placement and mesh records.

Pass a masked prepass (eid_4342 or eid_4260 for the plants, eid_4242 for the tree),
the matching cut JSON from export_cut_reference.py and the path to foliage_pose_test.exe.
Only temporary files contain game data.
"""
# SPDX-License-Identifier: MIT

import argparse
import json
import subprocess
import tempfile
from pathlib import Path

import numpy as np
from foliage_offsets import dispatch, offsets
from verify_foliage import expand, fade, rotate, weighted_pose


def tree_pose(read, view, origin, groups, points, info, meshlets, vertices, prim, pos, ids, cut, tmp):
    """The closest visible tree on the approach. Check both material sections and all placement entries."""
    indices, inputs = [], []
    for part, start in [(30, 0), (31, 13468)]:
        mesh = meshlets[cut[str(part)]["meshlets"]]
        owner, local = expand(mesh[:, 2].astype(np.int64))
        packed = prim[mesh[owner, 3] + local]
        v = vertices[mesh[owner, 1, None] + ((packed[:, None] >> np.array([0, 10, 20])) & 1023)]
        inputs.append(v)
        indices.append(v - v.min() + start)
    all_vertices = np.concatenate(inputs)
    assert [len(section) for section in inputs] == [22458, 17064]
    original = pos[all_vertices].reshape(-1, 3)
    original.tofile(tmp / "soup.bin")
    np.concatenate(indices).astype("<u4").tofile(tmp / "indices.bin")

    forward = view[112:128].reshape(4, 4)[:3, 2]
    axes = view[:16].reshape(4, 4)[:3, :2]
    take = np.flatnonzero((points[:, 0] & 0x3FFFFFFF) == 15)
    np.testing.assert_array_equal(take, np.arange(507, 525))
    c = points[take].view("<f4")
    rec = info[15]
    r = rec.view("<f4")
    center = c[:, 1:4] + groups[256, :3] + origin[:3] + rotate(c[:, 4:], r[24:27]) - view[300:303]
    z = center @ forward
    visible = (z + r[27] > 0) & np.all(
        abs(center @ axes) <= z[:, None] + r[27] * np.sqrt(1 + (axes**2).sum(axis=0)), axis=1
    )
    amount = fade(center, forward, view[688], r[27], r[35])
    nearest = np.argmin(np.where(visible & (amount > 0), np.linalg.norm(center, axis=1), np.inf))
    assert visible[nearest] and amount[nearest] > 0
    placed = np.zeros((18, 4), "<u4")
    placed[nearest] = [0xFFFFF000, 1, 38, 2]

    pose = original.copy()
    index = ids[all_vertices.ravel()]
    active = index != 0xFFFFFFFF
    phase = view[693] * np.float32(59.9401) * r[31] + np.float32(15)
    shift = offsets(read("DeformContextASRVs", 0), int(rec[4]), int(rec[12]), int(rec[13]), index[active], phase)
    pose[active] += amount[nearest] * shift
    return original, placed, pose


def check_tree(tmp, original, placed, pose):
    np.testing.assert_array_equal(np.fromfile(tmp / "placed.bin", "<u4").reshape(-1, 4), placed)
    result = np.fromfile(tmp / "result.bin", "<f4").reshape(-1, 3)
    np.testing.assert_array_equal(result[: len(original)], original)
    delta = result[len(original) :]
    np.testing.assert_allclose(delta, pose, rtol=0, atol=0.002)
    attributes = np.arange(39522 * 12, dtype="u1")
    np.testing.assert_array_equal(np.fromfile(tmp / "uv.bin", "u1"), np.tile(attributes, 2))
    records = attributes[: 40 * 8].view("<u4").reshape(-1, 2).copy()
    albedo = attributes[: 40 * 4].view("<u4").copy()
    records[38:, 0] = (39522, 39522 + 22458)
    records[38:, 1] = records[30:32, 1]
    albedo[38:] = albedo[30:32]
    np.testing.assert_array_equal(np.fromfile(tmp / "records.bin", "<u4").reshape(-1, 2), records)
    np.testing.assert_array_equal(np.fromfile(tmp / "albedo.bin", "<u4"), albedo)
    print("Tree", 507 + placed[:, 3].argmax(), "maximum error (cm)", np.abs(delta - pose).max())
    return delta


def replay(folder, cut_file, exe, tmp, advance):
    _, read, uints, _, clock, *_ = dispatch(folder)
    cut = json.loads(cut_file.read_text())["0"]
    groups = np.fromfile(folder / "cb_Mesh_MassiveEnvironmentCullingGroups.bin", "<f4").reshape(-1, 4)
    origin = np.fromfile(folder / "cb_Mesh_Globals.bin", "<f4", count=4)
    view = np.fromfile(folder / "cb_Mesh_View.bin", "<f4", count=704)
    if view[693] != clock:
        raise ValueError("Unexpected wind clock")
    view[693] += advance
    points = uints("ControlPointsSRVs", 0, 8)
    info = uints("PrimitiveInfosSRVs", 0, 36)
    (tmp / "view.bin").write_bytes(view.tobytes() + origin.tobytes() + groups[256].tobytes())
    (tmp / "copies.bin").write_bytes(points.tobytes() + info.tobytes())
    for i, name in enumerate(["A", "B", "C", "Indices"]):
        unused = len(points) == 735 and name in ("B", "C")
        (tmp / f"stream{i}.bin").write_bytes(bytes(4) if unused else read(f"DeformContext{name}SRVs", 0))

    vertices = uints("UniqueVertexIndicesSRVs", 0, 1).ravel()
    prim = uints("PrimitiveIndicesSRVs", 0, 1).ravel()
    ids = uints("DeformContextIndicesSRVs", 0, 1).ravel()
    meshlets = uints("MeshletsSRVs", 0, 4)
    raw = np.frombuffer(read("PositionsSRVs", 0), "<f4")
    pos = raw[: raw.size // 3 * 3].reshape(-1, 3)
    if len(points) == 735:
        reference = tree_pose(read, view, origin, groups, points, info, meshlets, vertices, prim, pos, ids, cut, tmp)
        subprocess.run([exe.resolve()], cwd=tmp, check=True)
        return check_tree(tmp, *reference)

    forward = view[112:128].reshape(4, 4)[:3, 2]
    axes = view[:16].reshape(4, 4)[:3, :2]
    inputs, indices, expected, levels = [], [], [], []
    placements = np.zeros((15186, 4), "<u4")
    attrs = np.arange(12753 * 12, dtype="u1")
    uv = attrs.reshape(-1, 12)
    records = attrs[: 33 * 8].view("<u4").reshape(-1, 2).copy()
    albedo = attrs[: 33 * 4].view("<u4").copy()
    uvs = [uv]
    address = 0x1FFFFF000
    triangle, dest = 0, 12753
    for p, slots, stride in [(7, 2, 4096), (12, 1, 8192), (13, 3, 2048)]:
        mesh = meshlets[cut[str(p)]["meshlets"]]
        owner, local = expand(mesh[:, 2].astype(np.int64))
        packed = prim[mesh[owner, 3] + local]
        v = vertices[mesh[owner, 1, None] + ((packed[:, None] >> np.array([0, 10, 20])) & 1023)]
        inputs.append(pos[v])
        indices.append(v - v.min())
        w = ids[v.ravel()]
        active = w != 0xFFFFFFFF
        record = info[p]
        r = record.view("<f4")
        phase = view[693] * np.float32(59.9401) * r[31] + np.float32(p)
        take = np.flatnonzero((points[:, 0] & 0x3FFFFFFF) == p)
        m = points[take].view("<f4")
        center = m[:, 1:4] + groups[256, :3] + origin[:3] + rotate(m[:, 4:], r[24:27]) - view[300:303]
        z = center @ forward
        inside = (z > 0) & np.all(abs(center @ axes) <= z[:, None] + r[27] * np.sqrt(1 + (axes**2).sum(axis=0)), axis=1)
        strength = np.where(inside, np.rint(16 * fade(center, forward, view[688], r[27], r[35])), 0)
        choices = sorted(set(map(int, strength)) - {0}, reverse=True)
        for level in (choices + [0] * slots)[:slots]:
            slot = 27 + len(levels)
            levels.append(level)
            if level:
                placements[take[strength == level] - 90943] = [address & 0xFFFFFFFF, address >> 32, slot, 1]
            address += stride
            moved = pos[v.ravel()].copy()
            if level:
                amount = np.full(active.sum(), level / 16, np.float32)
                moved[active] = weighted_pose(read, 0, record, phase, w[active], moved[active], amount)
            expected.append(moved)
            records[slot] = [dest, records[p, 1]]
            albedo[slot] = albedo[p]
            uvs.append(uv[triangle : triangle + len(v)])
            dest += len(v)
        triangle += len(v)
    soup = np.concatenate(inputs)
    soup.tofile(tmp / "soup.bin")
    np.concatenate(indices).astype("<u4").tofile(tmp / "indices.bin")
    subprocess.run([exe.resolve()], cwd=tmp, check=True)

    def check(name, data):
        actual = np.fromfile(tmp / (name + ".bin"), data.dtype).reshape(data.shape)
        np.testing.assert_array_equal(actual, data)

    packed = sum(level << (5 * j) for j, level in enumerate(levels))
    check("report", np.array([packed], "<u4"))
    valid = np.r_[0:9274, 12355:15186]
    np.testing.assert_array_equal(np.fromfile(tmp / "placed.bin", "<u4").reshape(-1, 4)[valid], placements[valid])
    check("uv", np.concatenate(uvs))
    check("records", records)
    check("albedo", albedo)
    result = np.fromfile(tmp / "result.bin", "<f4").reshape(-1, 3)
    np.testing.assert_array_equal(result[: soup.size // 3], soup.reshape(-1, 3))
    posed = result[soup.size // 3 :]
    reference = np.concatenate(expected)
    np.testing.assert_allclose(posed, reference, rtol=0, atol=0.002)
    print(
        folder.name,
        "levels",
        levels,
        "points",
        np.count_nonzero(placements[:, 3]),
        "maximum error (cm)",
        np.abs(posed - reference).max(),
    )
    return posed


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("cut", type=Path)
    parser.add_argument("exe", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as temp:
        a, b = [replay(args.folder, args.cut, args.exe, Path(temp), t) for t in (0, 0.317)]
        motion = np.linalg.norm(b - a, axis=1)
        if motion.max() < 0.01:
            raise ValueError("No motion across the two clock values")
        print("Peak motion (cm)", motion.max())
