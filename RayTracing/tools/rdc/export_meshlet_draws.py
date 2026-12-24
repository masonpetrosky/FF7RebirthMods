"""Include RenderDoc's opaque LocalVF mesh output in a lighting replay.

Run rdc_meshdispatch.py with RDC_EIDS=opaque and RDC_DEPTH set to the main DSV
(the depth id of the base draws in rdc_group_map.py's .draws.json). Pass that
folder, the indexed draw reference and a new output folder. Use the result as
--draws in replay_scene.py. All three folders must belong to the same frame.

This is a geometry reference. Each mesh dispatch becomes a static draw in the
camera's translated coordinates. check_meshlet_props.py separately compares the
live decoder's triangles with those same outputs, including winding.
"""

import argparse
import json
import shutil
from pathlib import Path

import numpy as np

PRE = 1248
PRIMITIVE = 28 * 16


def export(source, draws, output, events):
    view = (draws / "view.bin").read_bytes()
    inv = np.linalg.inv(np.frombuffer(view, np.float32, 16).reshape(4, 4).astype(np.float64))
    shared = (draws / "scene.bin").stat().st_size
    if shared % PRIMITIVE:
        raise ValueError("Unexpected GPU scene stride")
    transform = np.zeros((28, 4), np.float32)
    transform[:4] = np.eye(4)
    transform[3, :3] = -np.frombuffer(view, np.float32, 3, offset=PRE)
    shutil.copytree(draws, output)
    with (output / "scene.bin").open("ab") as scene:
        transform.tofile(scene)

    placed = total = 0
    with (output / "manifest.txt").open("a", encoding="utf-8") as manifest:
        for eid in events:
            folder = source / f"eid_{eid}"
            shader = (folder / "shader_Mesh.bin").read_bytes()
            if shader[4:20].hex() != "6405dda7837cccead4270b84a68703a7":
                raise ValueError(f"Unexpected shader at {eid}")
            mesh_view = (folder / "cb_Mesh_View.bin").read_bytes()
            if mesh_view[:64] != view[:64] or mesh_view[PRE : PRE + 12] != view[PRE : PRE + 12]:
                raise ValueError(f"Different view at {eid}")
            data = json.loads((folder / "msout.json").read_text())
            count = data["numIndices"]
            if count == 0:
                continue
            if data["vertexByteStride"] != 16 or data["indexByteStride"] != 4 or count % 3:
                raise ValueError(f"Unexpected mesh output layout at {eid}")
            size = sum(int(m[1]) for m in data["meshletSizes"])
            clip = np.fromfile(folder / "msout_vertices.bin", np.float32, count=4 * size).reshape(-1, 4)
            idx = np.fromfile(folder / "msout_indices.bin", np.uint32, count=count)
            if len(idx) != count or len(clip) != size or np.max(idx) >= size:
                raise ValueError(f"Incomplete mesh at {eid}")
            pos = (clip @ inv)[:, :3].astype(np.float32)
            if not np.all(np.isfinite(pos)):
                raise ValueError(f"Non-finite mesh at {eid}")
            if (output / f"d{eid}_pos.bin").exists():
                raise ValueError(f"Duplicate event at {eid}")
            pos.tofile(output / f"d{eid}_pos.bin")
            idx.tofile(output / f"d{eid}_idx.bin")
            clip[idx].tofile(output / f"d{eid}_clip.bin")
            np.array([shared // PRIMITIVE], np.uint32).tofile(output / f"d{eid}_ids.bin")
            print(eid, 2, len(idx), 1, 0, 0, size, 0, 4, 0, 0, 0, 0, 255, 255, 4, file=manifest)
            placed += 1
            total += count // 3
    if placed == 0:
        raise ValueError("No nonempty LocalVF dispatches")
    print(f"LocalVF reference adds {placed} draws with {total} triangles")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("draws", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--events", nargs="+", type=int, help="use specific dispatches with RDC_MSOUT=1")
    args = parser.parse_args()
    events = args.events or json.loads((args.source / "opaque.json").read_text())
    export(args.source, args.draws, args.output, events)


if __name__ == "__main__":
    main()
