"""Measure animated vertex offsets in a saved masked environment dispatch.

Run with the analysis Python on captures/guided-rt/street-groups/eid_3848.
The direct (type 1) animation stores half-precision XYZ offsets every 16 bytes.
Report unique vertex indices per prefab and material, before the view fade.
Supports the masked prepass and base pass layouts. No game data is written.
"""

import argparse
import json
import struct
from pathlib import Path

import numpy as np
from export_masks_reference import fingerprint


def offsets(blob, start, frames, stride, indices, phase):
    """Interpolate the two cyclic samples straddling phase at half-frame centres."""
    if min(frames, stride) < 1 or start < 0 or start + frames * stride * 16 > len(blob):
        raise ValueError("animation outside captured buffer")
    if np.any(indices < 0) or np.any(indices >= stride):
        raise ValueError("animation index outside frame")
    samples = np.frombuffer(blob, dtype="<f2", count=frames * stride * 8, offset=start).reshape(frames, stride, 8)
    time = phase + 0.5
    frame = int(np.floor(time))
    t = time - frame
    a = samples[(frame - 1) % frames, indices, :3].astype(np.float32)
    b = samples[frame % frames, indices, :3].astype(np.float32)
    return a + t * (b - a)


def dispatch(folder):
    bindings = json.loads((folder / "bindings.json").read_text())
    views = {(r["name"], r["element"]): r for r in bindings if r["stage"] == "Mesh" and r["kind"] == "SRV"}

    def read(name, element=0):
        entry = views[name, element]
        blob = (folder / entry["file"]).read_bytes()
        start = entry["byteOffset"]
        stop = start + entry["byteSize"]
        if not 0 <= start < stop <= len(blob):
            raise ValueError(f"incomplete {name}[{element}]")
        return memoryview(blob)[start:stop]

    def uints(name, element, width):
        return np.frombuffer(read(name, element), "<u4").reshape(-1, width)

    globals_cb = (folder / "cb_Mesh_Globals.bin").read_bytes()
    base, batch = struct.unpack_from("<II", globals_cb, 400)
    clock = struct.unpack_from("<f", (folder / "cb_Mesh_View.bin").read_bytes(), 2772)[0]
    # A uint4 per batch at the masked prepass and a uint at the base pass.
    rendering = (folder / "cb_Mesh_MassiveEnvironmentRenderingGroups.bin").is_file()
    culling = (folder / "cb_Mesh_MassiveEnvironmentCullingGroups.bin").is_file()
    if rendering == culling:
        raise ValueError("expected exactly one group constant buffer")
    first = struct.unpack_from("<I", read("BatchedMeshletsOffset0"), (4 if rendering else 16) * batch)[0]
    count = struct.unpack_from("<I", read("RearrangedIndirectDispatchMeshInstanceCountSRV"), 4 * batch)[0]
    table = uints("BatchedMeshletsSRV", 0, 2)
    if first + count > len(table):
        raise ValueError("truncated meshlet batch")
    x, y = table[first : first + count].T
    return views, read, uints, base, clock, first, x, y


def survey(folder):
    views, read, uints, base, clock, _, x, y = dispatch(folder)
    elements = (x >> 24).astype(np.int64) - base
    for element in np.unique(elements).tolist():
        select = elements == element
        points = uints("ControlPointsSRVs", element, 8)
        print(f"element {element} fingerprint {fingerprint(points.tobytes(), len(points), 32):016x}")
        prefab = points[y[select] & 0xFFFFF, 0] & 0x3FFFFFFF
        material = y[select] >> 20
        meshlet = x[select] & 0xFFFFFF
        info = uints("PrimitiveInfosSRVs", element, 36)
        meshes = uints("MeshletsSRVs", element, 4)
        vertices = uints("UniqueVertexIndicesSRVs", element, 1).ravel()
        deform = uints("DeformContextIndicesSRVs", element, 1).ravel()
        for p, m in np.unique(np.column_stack((prefab, material)), axis=0).tolist():
            label = f"element {element} prefab {p} material {m}"
            record = info[p]
            kind = (int(record[3]) >> 2) & 3
            if kind != 1 or ("DeformContextASRVs", element) not in views:
                print(f"{label}: skipped (type {kind}, check captured views)")
                continue
            ids = np.unique(meshlet[(prefab == p) & (material == m)])
            indices = np.unique(np.concatenate([np.arange(start, start + n) for n, start in meshes[ids, :2].tolist()]))
            controls = deform[np.unique(vertices[indices])]
            active = controls[controls != 0xFFFFFFFF]
            if not active.size:
                print(f"{label}: no animated vertices")
                continue
            speed = float(record.view("<f4")[31]) * 59.9401
            args = read("DeformContextASRVs", element), int(record[4]), int(record[12]), int(record[13]), active
            start_phase = clock * speed + p
            at_capture = offsets(*args, start_phase)
            later = offsets(*args, start_phase + speed)
            distances = np.linalg.norm(later - at_capture, axis=1)
            if not np.isfinite(distances).all():
                raise ValueError(f"{label}: invalid offsets")
            print(
                f"{label}: {len(active)}/{len(controls)} animated, {args[2]} frames at {speed:.3f}/s, "
                f"one-second change p50/p95/max (cm) {np.percentile(distances, [50, 95, 100]).round(3)}"
            )


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    survey(parser.parse_args().folder)
