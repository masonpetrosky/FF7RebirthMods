"""Replay LocalVF prepass dispatches and compare every triangle with RenderDoc's mesh output.

Use rdc_meshdispatch.py with RDC_MSOUT=1 and RDC_SAVEBUF large enough for all seven SRVs.
Pass one or more resulting eid_* directories. Requires the analysis Python and a built
meshlet_props_test. The game must be closed. Intermediate GPU inputs live only for this test.
"""

from __future__ import annotations

import argparse
import json
import subprocess
import tempfile
from pathlib import Path

import numpy as np
from scipy.sparse.csgraph import maximum_bipartite_matching
from scipy.spatial import cKDTree

INPUTS = (
    "View_PrimitiveSceneData",
    "MeshShaderParameters_Meshlets",
    "MeshShaderParameters_UniqueVertexIndices",
    "MeshShaderParameters_PrimitiveIndices",
    "LocalVF_VertexFetch_PositionBuffer",
    "MeshletIndicesSRV",
    "PrimitiveIdsBufferSRV",
)


def replay(folder: Path, exe: Path) -> None:
    output = json.loads((folder / "msout.json").read_text())
    if output["vertexByteStride"] != 16 or output["indexByteStride"] != 4:
        raise ValueError("expected the opaque prepass with float4 position output and uint32 indices")
    shader = (folder / "shader_Mesh.bin").read_bytes()
    if shader[4:20].hex() != "6405dda7837cccead4270b84a68703a7":
        raise ValueError("unexpected LocalVF shader")
    bindings = {r["name"]: r for r in json.loads((folder / "bindings.json").read_text()) if r["stage"] == "Mesh"}
    view = (folder / bindings["View"]["file"]).read_bytes()
    with tempfile.TemporaryDirectory() as name:
        tmp = Path(name)
        (tmp / "view.bin").write_bytes(view)
        (tmp / "globals.bin").write_bytes((folder / bindings["$Globals"]["file"]).read_bytes())
        np.array(output["dispatchSize"], dtype=np.uint32).tofile(tmp / "groups.bin")
        for i, label in enumerate(INPUTS):
            entry = bindings[label]
            begin, size = entry["byteOffset"], entry["byteSize"]
            with (folder / entry["file"]).open("rb") as source:
                source.seek(begin)
                data = source.read(size)
            if len(data) != size:
                raise ValueError(f"incomplete buffer for {label}")
            (tmp / f"t{i}.bin").write_bytes(data)
        subprocess.run([str(exe), "--gbv", "--reference", str(tmp)], check=True, timeout=150)
        decoded = np.fromfile(tmp / "triangles.bin", np.float32).reshape(-1, 9)
    # RenderDoc outputs clip coordinates and rebases each meshlet's indices into one vertex stream.
    indices = np.fromfile(folder / "msout_indices.bin", np.uint32)[: output["numIndices"]]
    # The saved vertex range can include the index buffer as trailing bytes.
    vertices = sum(int(m[1]) for m in output["meshletSizes"])
    clip = np.fromfile(folder / "msout_vertices.bin", np.float32, count=4 * vertices).reshape(-1, 4)
    matrix = np.frombuffer(view, np.float32, count=16).reshape(4, 4).astype(np.float64)
    expected = (clip[indices] @ np.linalg.inv(matrix))[:, :3].reshape(-1, 9)
    if len(expected) != len(decoded) or not len(expected):
        raise ValueError(f"got {len(decoded)} triangles, expected {len(expected)}")
    # The groups reserve unordered ranges. Require a bijection within 0.01 cm, preserving
    # winding and the multiplicity of identical triangles.
    matches = cKDTree(expected).sparse_distance_matrix(cKDTree(decoded), 0.01, p=np.inf, output_type="coo_matrix")
    order = maximum_bipartite_matching(matches.tocsr(), perm_type="column")
    if np.any(order < 0):
        raise ValueError(f"{np.count_nonzero(order < 0)} unmatched triangles")
    worst = np.max(np.abs(expected - decoded[order]))
    print(f"{folder.name} matched all {len(expected)} triangles, max coordinate error {worst:.6f} cm")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folders", nargs="+", type=Path)
    parser.add_argument(
        "--exe", type=Path, default=Path(__file__).resolve().parents[2] / "build/meshlet_props_test.exe"
    )
    args = parser.parse_args()
    for folder in args.folders:
        replay(folder, args.exe)


if __name__ == "__main__":
    main()
