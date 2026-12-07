"""The API calls of an event range with their parameters, and the Direct3D 12 state at chosen events (RenderDoc's
embedded Python): for stage 2's pass at the sun's draw, which needs the light attenuation texture's states (its
barriers), the render targets and depth bound, the viewports and the graphics root signature's arguments.

Run with ..\\FF7RebirthMods\\tools\\rdc.sh tools/rdc_lighting_state.py and:
  RDC_FILE      path to the .rdc capture
  RDC_OUT       output directory (created)
  RDC_FIRST, RDC_LAST   the event range whose calls are listed (every call, with its parameters flattened)
  RDC_EIDS      comma-separated events whose pipeline state is written
  RDC_RESOURCES comma-separated resource IDs whose resource states are written at those events
Writes calls.txt and state.txt.
"""
import os
import traceback

import renderdoc as rd

CAPTURE = os.environ["RDC_FILE"]
OUT_DIR = os.environ["RDC_OUT"]
FIRST = int(os.environ["RDC_FIRST"])
LAST = int(os.environ["RDC_LAST"])
EIDS = [int(x) for x in os.environ.get("RDC_EIDS", "").split(",") if x.strip()]
RESOURCES = [int(x) for x in os.environ.get("RDC_RESOURCES", "").split(",") if x.strip()]
os.makedirs(OUT_DIR, exist_ok=True)


def ok(result):
    return getattr(result, "code", result) == rd.ResultCode.Succeeded


def flatten(obj, prefix, out, depth=0):
    """Every leaf of a structured object as name=value."""
    name = prefix + ("." if prefix else "") + obj.name
    if obj.NumChildren() == 0 or depth > 6:
        try:
            value = obj.AsString()
        except Exception:
            value = "?"
        out.append("%s=%s" % (name, value))
        return
    for i in range(obj.NumChildren()):
        flatten(obj.GetChild(i), name, out, depth + 1)


def main():
    cap = rd.OpenCaptureFile()
    if not ok(cap.OpenFile(CAPTURE, "", None)):
        raise RuntimeError("OpenFile failed")
    status, controller = cap.OpenCapture(rd.ReplayOptions(), None)
    if not ok(status):
        raise RuntimeError("OpenCapture failed")
    sfile = controller.GetStructuredFile()
    calls = []

    def walk(actions):
        for a in actions:
            for e in a.events:
                if FIRST <= e.eventId <= LAST:
                    chunk = sfile.chunks[e.chunkIndex]
                    leaves = []
                    for i in range(chunk.NumChildren()):
                        flatten(chunk.GetChild(i), "", leaves)
                    calls.append("%d %s %s" % (e.eventId, chunk.name, "; ".join(leaves)))
            walk(a.children)

    walk(controller.GetRootActions())
    calls.sort(key=lambda line: int(line.split(" ", 1)[0]))
    with open(os.path.join(OUT_DIR, "calls.txt"), "w") as f:
        f.write("\n".join(calls) + "\n")

    lines = []
    for eid in EIDS:
        controller.SetFrameEvent(eid, True)
        pipe = controller.GetPipelineState()
        d3d12 = controller.GetD3D12PipelineState()
        lines.append("event %d" % eid)
        for i, rt in enumerate(pipe.GetOutputTargets()):
            if rt.resource != rd.ResourceId.Null():
                lines.append("  render target %d: res%d %s" % (i, int(rt.resource), rt.format.Name()))
        depth = pipe.GetDepthTarget()
        if depth.resource != rd.ResourceId.Null():
            om = d3d12.outputMerger
            lines.append("  depth target: res%d %s depthReadOnly=%s stencilReadOnly=%s" % (
                int(depth.resource), depth.format.Name(), om.depthReadOnly, om.stencilReadOnly))
        for v in pipe.GetViewport(0), :
            lines.append("  viewport 0: %s %s %s %s" % (v.x, v.y, v.width, v.height))
        s = pipe.GetScissor(0)
        lines.append("  scissor 0: %s %s %s %s" % (s.x, s.y, s.width, s.height))
        try:
            blend = d3d12.outputMerger.blendState.blends[0]
            lines.append("  blend 0: enabled=%s write mask=%s color %s/%s/%s" % (
                blend.enabled, blend.writeMask, blend.colorBlend.source, blend.colorBlend.destination,
                blend.colorBlend.operation))
        except Exception as e:
            lines.append("  blend: %s" % e)
        rs = d3d12.rootSignature
        lines.append("  root signature res%d" % int(rs.resourceId))
        try:
            for i, el in enumerate(rs.parameters if hasattr(rs, "parameters") else []):
                lines.append("    param %d: %s" % (i, el))
        except Exception as e:
            lines.append("    params: %s" % e)
        for entry in d3d12.resourceStates:
            if int(entry.resourceId) in RESOURCES:
                lines.append("  res%d states: %s" % (int(entry.resourceId), ", ".join(str(st.name) for st in entry.states)))
    with open(os.path.join(OUT_DIR, "state.txt"), "w") as f:
        f.write("\n".join(lines) + "\n")
    controller.Shutdown()
    cap.Shutdown()


try:
    main()
except Exception:
    open(os.path.join(OUT_DIR, "error.txt"), "w").write(traceback.format_exc())
os._exit(0)
