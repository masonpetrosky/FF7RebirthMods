"""The scene depth buffer at chosen events of a capture (RenderDoc's embedded Python): its Direct3D 12 resource state per
subresource, the depth-stencil view and depth-stencil state the draw uses, and its contents.

Run with ..\\tools\\rdc.sh tools/rdc_depth_state.py and:
  RDC_FILE  path to the .rdc capture
  RDC_OUT   output directory (created)
  RDC_EIDS  comma-separated event IDs (draws or mesh dispatches with a depth target)
Writes depth_state.txt and, per event, depth_<eid>.bin (the depth target's first subresource as RenderDoc returns it)
with depth_<eid>.json (size, format, byte size).
"""
import json
import os
from typing import Any
import traceback

import renderdoc as rd

CAPTURE = os.environ["RDC_FILE"]
OUT_DIR = os.environ["RDC_OUT"]
EIDS = [int(x) for x in os.environ["RDC_EIDS"].split(",") if x.strip()]
os.makedirs(OUT_DIR, exist_ok=True)


def ok(result):
    return getattr(result, "code", result) == rd.ResultCode.Succeeded


def fields(obj, names):
    out: dict[str, Any] = {}
    for name in names:
        try:
            value = getattr(obj, name)
            out[name] = value if isinstance(value, (int, float, bool, str)) else str(value)
        except Exception:
            pass
    return out


def main():
    lines = []
    cap = rd.OpenCaptureFile()
    if not ok(cap.OpenFile(CAPTURE, "", None)):
        raise RuntimeError("OpenFile failed")
    status, controller = cap.OpenCapture(rd.ReplayOptions(), None)
    if not ok(status):
        raise RuntimeError("OpenCapture failed")
    textures = {int(t.resourceId): t for t in controller.GetTextures()}
    for eid in EIDS:
        controller.SetFrameEvent(eid, True)
        pipe = controller.GetPipelineState()
        depth = pipe.GetDepthTarget()
        rid = depth.resource
        lines.append("event %d: depth target res%d view format %s" % (eid, int(rid), depth.format.Name()))
        if rid == rd.ResourceId.Null():
            continue
        tex = textures.get(int(rid))
        if tex is not None:
            lines.append("  texture %dx%d %s mips %d arraysize %d" % (tex.width, tex.height, tex.format.Name(), tex.mips,
                                                                      tex.arraysize))
        d3d12 = controller.GetD3D12PipelineState()
        om = d3d12.outputMerger
        lines.append("  output merger: " + json.dumps(fields(om, ["depthReadOnly", "stencilReadOnly"])))
        dss = om.depthStencilState
        lines.append("  depth-stencil state: " + json.dumps(fields(dss, ["depthEnable", "depthWrites", "depthFunction",
                                                                         "stencilEnable"])))
        for entry in d3d12.resourceStates:
            if int(entry.resourceId) == int(rid):
                lines.append("  resource states: " + ", ".join(str(s.name) for s in entry.states))
        if tex is not None:
            data = controller.GetTextureData(rid, rd.Subresource(0, 0, 0))
            with open(os.path.join(OUT_DIR, "depth_%d.bin" % eid), "wb") as f:
                f.write(bytes(data))
            with open(os.path.join(OUT_DIR, "depth_%d.json" % eid), "w") as f:
                json.dump({"width": tex.width, "height": tex.height, "format": tex.format.Name(), "bytes": len(data)},
                          f)
            lines.append("  saved %d bytes" % len(data))
    with open(os.path.join(OUT_DIR, "depth_state.txt"), "w") as f:
        f.write("\n".join(lines) + "\n")
    controller.Shutdown()
    cap.Shutdown()


try:
    main()
except Exception:
    open(os.path.join(OUT_DIR, "depth_state.error.txt"), "w").write(traceback.format_exc())
os._exit(0)
