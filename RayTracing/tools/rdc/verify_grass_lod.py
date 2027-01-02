"""Check Gongaga's stationary blade against the prepass and export Place inputs for cut_test.

Pass the masked prepass (RDC_MSOUT=1 and RDC_SAVEBUF in one replay), its control-point
culling dispatch, and an output file. The expected detail level comes from emitted
meshlet IDs, independent of any distance formula. See docs/lighting-tests.md.
"""

import argparse
import json
from pathlib import Path

import numpy as np
from export_masks_reference import fingerprint
from foliage_offsets import dispatch
from verify_foliage import expand, fade, output, project, rotate


def verify(post, cull, dest):
    _, read, uints, base, _, first, x, y = dispatch(post)
    vertices, starts, sizes, triangles, counts = output(post, first, len(x))
    if vertices.shape[1] != 8:
        raise ValueError("expected the depth prepass")
    view = np.fromfile(post / "cb_Mesh_View.bin", "<f4")
    groups = np.fromfile(post / "cb_Mesh_MassiveEnvironmentCullingGroups.bin", "<f4").reshape(-1, 4)
    origin = np.fromfile(post / "cb_Mesh_Globals.bin", "<f4", count=4)
    bindings = json.loads((cull / "bindings.json").read_text())

    def culling(name):
        (item,) = [r for r in bindings if r["name"] == name and r["element"] == 0 and r["kind"] == "SRV"]
        return np.fromfile(cull / item["file"], "<u4", offset=item["byteOffset"], count=item["byteSize"] // 4)

    controls = uints("ControlPointsSRVs", 0, 8)
    if fingerprint(controls.tobytes(), len(controls), 32) != 0x4F0FE1A4038B8541 or not np.array_equal(
        controls.ravel(), culling("ControlPointsSRVs")
    ):
        raise ValueError("wrong culling chain or blade group")
    mesh = culling("MeshInfosSRVs").reshape(-1, 28)[5]
    resident = culling("CurrentMeshMipIndicesSRVs")[5]
    if tuple(mesh[[0, 2, 5]]) != (5, 40, 4) or resident > 3:
        raise ValueError("unexpected blade layout or residency")
    scale = np.fromfile(cull / "cb_Compute_Globals.bin", "<f4", offset=464, count=1)
    if not 0 < scale[0] < 1e6:
        raise ValueError("missing culling scale")
    batches = np.flatnonzero(x >> 24 == base)
    batches = batches[(controls[y[batches] & 0xFFFFF, 0] & 0x3FFFFFFF) == 5]
    ids, owner = np.unique(y[batches] & 0xFFFFF, return_inverse=True)
    mid = x[batches] & 0xFFFFFF
    runs = np.array([0, 17, 29, 35, 40]) + mesh[1]
    level = np.searchsorted(runs, mid, side="right") - 1
    by_point = np.zeros(len(ids), dtype="<u4")
    by_point[owner] = level
    if np.any((level < 0) | (level > 3)) or not np.array_equal(level, by_point[owner]):
        raise ValueError("mixed or unexpected cuts")
    if not len(ids) or np.any(by_point < resident) or len(np.unique(owner * 40 + mid)) != len(mid):
        raise ValueError("empty dispatch, nonresident cut or duplicate meshlets")
    # Frustum and occlusion culling can leave a proper subset of a single cut.
    print(f"partly culled placements {np.count_nonzero(np.bincount(owner) < np.diff(runs)[by_point])}")

    data = uints("MeshletsSRVs", 0, 4)[mid]
    if not np.array_equal(data[:, 0], sizes[batches]) or not np.array_equal(data[:, 2], counts[batches]):
        raise ValueError("meshlet sizes disagree")
    i, j = expand(counts[batches])
    prim = uints("PrimitiveIndicesSRVs", 0, 1).ravel()[data[i, 3] + j]
    corners = (prim[:, None] >> np.array([0, 10, 20])) & 1023
    start = np.cumsum(counts) - counts
    if np.any(corners >= sizes[batches[i], None]) or not np.array_equal(
        corners + starts[batches[i], None], triangles[start[batches[i]] + j]
    ):
        raise ValueError("triangle mismatch")
    i, j = expand(sizes[batches])
    vertex = uints("UniqueVertexIndicesSRVs", 0, 1).ravel()[data[i, 1] + j]
    emitted = vertices[starts[batches[i]] + j]
    uv = np.frombuffer(read("TexcoordsSRVs", 0), "<f2").reshape(-1, 2)
    if np.any(emitted[:, 6].view("<u4") >> 20 != mesh[0]) or not np.array_equal(emitted[:, 4:6], uv[vertex]):
        raise ValueError("UV or material mismatch")
    record = uints("PrimitiveInfosSRVs", 0, 36)[5].view("<f4")
    points = controls[ids].view("<f4")
    q = points[:, 4:]
    world = points[:, 1:4] + groups[256, :3] + origin[:3]
    centre = world + rotate(q, record[24:27]) - view[300:303]
    amount = fade(centre, view[112:128].reshape(4, 4)[:3, 2], view[688], record[27], record[35])
    pos = np.frombuffer(read("PositionsSRVs", 0), "<f4")
    pos = pos[: len(pos) // 3 * 3].reshape(-1, 3)
    rest = project(view, world[owner[i]], q[owner[i]], pos[vertex])
    error = np.max(np.abs(rest - emitted[:, :4]))
    print(f"{len(mid)} meshlets, {counts[batches].sum()} triangles, {len(vertex)} vertices")
    print(
        f"placements {np.bincount(by_point)}, scale {scale[0]}, nonzero wind {np.count_nonzero(amount)}, max clip {error}"
    )
    if np.any(amount) or not error < 0.1:
        raise ValueError("rest pose differs from the emitted grass")
    with dest.open("xb") as out:
        for block in (
            view[:640],
            origin,
            groups[256, :3],
            scale,
            mesh,
            resident,
            np.column_stack((controls[ids], by_point)),
        ):
            out.write(block.tobytes())


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("post", "cull", "dest"):
        parser.add_argument(key, type=Path)
    args = parser.parse_args()
    verify(args.post, args.cull, args.dest)
