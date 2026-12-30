"""The game's character (skinned) and GPU scene draw pipelines in a capture, for tests/draw_pipelines_test.cpp: the
add-on's own recognition (src/geometry/draw_pipelines.cpp) run on the very shaders and input layouts it meets in game
(RenderDoc's embedded Python).

Run with ..\\tools\\rdc.sh tools/rdc_draw_pipelines.py and:
  RDC_FILE    path to the .rdc capture
  RDC_OUT     output directory (created)
  RDC_DRAWS   the capture's draws.json from tools/rdc_shadow_draws.py (every indexed skinned or GPU scene draw)
One pipeline per vertex shader, pixel shader, pass and vertex inputs among those draws (the pass: a shadow pass binds
ShadowDepthPass, the base pass four or more colour targets, the rest the depth prepass and others), at its first draw:
  e<eid>_vs.bin, e<eid>_ps.bin  the vertex and pixel shader containers (no pixel shader: no file)
  e<eid>_layout.txt             the pipeline's input layout as created: per element its semantic name and index, DXGI
                                format number, input slot, byte offset (4294967295: appended), per instance (0/1)
                                and step rate
pipelines.txt, a line per pipeline: eid pass kind draws, then the reference's streams from draws.json (RenderDoc's
own reading of the bindings, which the offline tests use): positions slot, skin slot, bone index offset, weight
offset, the second four influences' index and weight offsets (ATTRIBUTE14 and 15), primitive ID slot, primitive ID
offset, UV slot (255: none).
"""

import json
import os
import traceback
from typing import Any

import renderdoc as rd

CAPTURE = os.environ["RDC_FILE"]
OUT_DIR = os.environ["RDC_OUT"]
DRAWS = os.environ["RDC_DRAWS"]
os.makedirs(OUT_DIR, exist_ok=True)

# DXGI_FORMAT numbers of the formats the game's character and prop inputs use (dxgiformat.h).
DXGI = {
    "R32G32B32A32_FLOAT": 2,
    "R32G32B32_FLOAT": 6,
    "R16G16B16A16_FLOAT": 10,
    "R32G32_FLOAT": 16,
    "R10G10B10A2_UNORM": 24,
    "R10G10B10A2_UINT": 25,
    "R8G8B8A8_UNORM": 28,
    "R8G8B8A8_UINT": 30,
    "R8G8B8A8_SNORM": 31,
    "R16G16_FLOAT": 34,
    "R16G16_UNORM": 35,
    "R16G16_SNORM": 37,
    "R32_FLOAT": 41,
    "R32_UINT": 42,
    "B8G8R8A8_UNORM": 87,
}


def ok(result):
    return getattr(result, "code", result) == rd.ResultCode.Succeeded


def pass_of(d):
    if "ShadowDepthPass" in d["cbs"]:
        return "shadow"
    return "base" if d.get("targets", 0) >= 4 else "other"


def reference_streams(d):
    """The streams the offline tests read for this draw (tools/export_draws_reference.py does the same)."""
    by_name = {i["name"]: i for i in d["inputs"]}

    def slot(name):
        return by_name[name]["slot"] if name in by_name else 255

    def offset(name):
        return by_name[name]["offset"] if name in by_name else 255

    ids = by_name.get("ATTRIBUTE13") or next(
        (i for i in d["inputs"] if i["perInstance"] and i["format"] == "R32_UINT"), None
    )
    return [
        slot("ATTRIBUTE0"),
        slot("ATTRIBUTE3"),
        offset("ATTRIBUTE3"),
        offset("ATTRIBUTE4"),
        offset("ATTRIBUTE14"),
        offset("ATTRIBUTE15"),
        ids["slot"] if ids else 255,
        ids["offset"] if ids else 0,
        slot("ATTRIBUTE5"),
    ]


def main():
    draws = json.load(open(DRAWS))
    groups: dict[Any, dict[str, Any]] = {}
    for d in draws:
        kind = "skinned" if "BoneMatrices" in d["srvs"] else "gpu_scene"
        inputs = tuple((i["name"], i["slot"], i["format"], i["offset"], i["perInstance"]) for i in d["inputs"])
        key = (d["vs"], pass_of(d), inputs, d["ps"])
        if key not in groups:
            groups[key] = {"eid": d["eid"], "pass": key[1], "kind": kind, "draws": 0, "ref": reference_streams(d)}
        groups[key]["draws"] += 1
    cap = rd.OpenCaptureFile()
    if not ok(cap.OpenFile(CAPTURE, "", None)):
        raise RuntimeError("OpenFile failed")
    status, controller = cap.OpenCapture(rd.ReplayOptions(), None)
    if not ok(status):
        raise RuntimeError("OpenCapture failed")
    lines = []
    for g in sorted(groups.values(), key=lambda g: g["eid"]):
        controller.SetFrameEvent(g["eid"], True)
        pipe = controller.GetPipelineState()
        vs = pipe.GetShaderReflection(rd.ShaderStage.Vertex)
        ps = pipe.GetShaderReflection(rd.ShaderStage.Pixel)
        if vs is None:
            continue
        prefix = os.path.join(OUT_DIR, "e%d" % g["eid"])
        open(prefix + "_vs.bin", "wb").write(bytes(vs.rawBytes))
        if ps is not None:
            open(prefix + "_ps.bin", "wb").write(bytes(ps.rawBytes))
        with open(prefix + "_layout.txt", "w") as f:
            for e in controller.GetD3D12PipelineState().inputAssembly.layouts:
                name = e.format.Name()
                if name not in DXGI:
                    raise RuntimeError("format %s at event %d has no DXGI number here" % (name, g["eid"]))
                f.write(
                    "%s %d %d %d %d %d %d\n"
                    % (
                        e.semanticName,
                        e.semanticIndex,
                        DXGI[name],
                        e.inputSlot,
                        e.byteOffset & 0xFFFFFFFF,
                        1 if e.perInstance else 0,
                        e.instanceDataStepRate,
                    )
                )
        lines.append(
            "%d %s %s %d %s" % (g["eid"], g["pass"], g["kind"], g["draws"], " ".join(str(x) for x in g["ref"]))
        )
    with open(os.path.join(OUT_DIR, "pipelines.txt"), "w") as f:
        f.write("\n".join(lines) + "\n")
    controller.Shutdown()
    cap.Shutdown()


try:
    main()
except Exception:
    open(os.path.join(OUT_DIR, "error.txt"), "w").write(traceback.format_exc())
os._exit(0)
