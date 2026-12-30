"""Check the opt-in GPU probe against the Costa street base pass and CPU deformation."""

import argparse
import re
import subprocess
import tempfile
from pathlib import Path

import numpy as np
from check_wind_log import cache_data
from export_masks_reference import fingerprint
from foliage_offsets import dispatch, offsets
from verify_foliage import expand, fade, rotate


def prepare(folder, work):
    _, read, uints, base, clock, _, x, y = dispatch(folder)
    inputs = (
        "BatchedMeshletsSRV",
        "BatchedMeshletsOffset0",
        "ControlPointsSRVs",
        "MeshletsSRVs",
        "UniqueVertexIndicesSRVs",
        "PrimitiveInfosSRVs",
        "DeformContextASRVs",
        "DeformContextIndicesSRVs",
    )
    for i, name in enumerate(inputs):
        (work / f"input{i}.bin").write_bytes(read(name, 0 if i < 2 else 2))
    np.concatenate(cache_data(read, uints)).tofile(work / "cache.bin")
    view = np.fromfile(folder / "cb_Mesh_View.bin", "<f4")
    globals_cb = np.fromfile(folder / "cb_Mesh_Globals.bin", "<u4")
    groups = np.fromfile(folder / "cb_Mesh_MassiveEnvironmentRenderingGroups.bin", "<f4").reshape(-1, 4)
    globals_cb.tofile(work / "globals.bin")
    view.tofile(work / "view.bin")
    points = uints("ControlPointsSRVs", 2, 8)
    key = fingerprint(points.tobytes(), len(points), 32)
    if key != 0xA5196A80FD778F3E:
        raise ValueError("expected the street palms in base event 12588")
    header = np.zeros(2048, "<u4")
    header[2], header[6], header[7], header[10] = len(x), base, globals_cb[101], 4
    header[48:50] = [key & 0xFFFFFFFF, key >> 32]
    header.view("<f4")[60:63] = groups[2, :3]
    header.tofile(work / "survey.bin")
    pick = (x >> 24) == base + 2
    cp = points[y[pick] & 0xFFFFF]
    use = (cp[:, 0] & 0x3FFFFFFF) == 3
    placements = cp[use].view("<f4")
    record = uints("PrimitiveInfosSRVs", 2, 36)[3]
    params = record.view("<f4")
    world = placements[:, 1:4] + groups[2, :3] + globals_cb.view("<f4")[:3]
    relative = world + rotate(placements[:, 4:], params[24:27]) - view[300:303]
    weights = fade(relative, view[114:126:4], view[688], params[27], params[35])
    meshes = uints("MeshletsSRVs", 2, 4)[x[pick][use] & 0xFFFFFF]
    owner, local = expand(meshes[:, 0].astype(np.int64))
    vertices = uints("UniqueVertexIndicesSRVs", 2, 1).ravel()[meshes[owner, 1] + local]
    ids = uints("DeformContextIndicesSRVs", 2, 1).ravel()[vertices]
    live = (ids != 0xFFFFFFFF) & (weights[owner] > 0)
    phase = np.float32(clock) * np.float32(59.9401) * params[31] + np.float32(3)
    delta = offsets(read(inputs[6], 2), int(record[4]), int(record[12]), int(record[13]), ids[live], phase)
    return int(live.sum()), float(np.max(np.linalg.norm(delta, axis=1) * weights[owner[live]]))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--exe", type=Path, default=Path("RayTracing/build/wind_probe_test.exe"))
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(dir=args.folder) as tmp:
        count, peak = prepare(args.folder, Path(tmp))
        result = subprocess.run([args.exe.resolve()], cwd=tmp, stdout=subprocess.PIPE, text=True, timeout=60)
        print(result.stdout, f"expected {count} entries, peak {peak:.4f} cm")
        result.check_returncode()
        match = re.search(r"probe (\d+) (\d+) (\d+) (\d+)", result.stdout)
        if not match:
            raise ValueError("missing probe result")
        indexed, sampled, failed, maximum = map(int, match.groups())
        if not indexed == sampled == count or failed or abs(maximum / 1000 - peak) > 0.002:
            raise ValueError("GPU probe did not match")
        subprocess.run([args.exe.resolve(), "--stage"], cwd=tmp, check=True, timeout=60)
        for stream, start in ((6, 1578624), (7, 93731 * 4)):
            path = Path(tmp) / f"input{stream}.bin"
            data = path.read_bytes()
            path.write_bytes(data[:start] + bytes([data[start] ^ 1]) + data[start + 1 :])
            subprocess.run([args.exe.resolve(), "--reject"], cwd=tmp, check=True, timeout=60)
            path.write_bytes(data)
