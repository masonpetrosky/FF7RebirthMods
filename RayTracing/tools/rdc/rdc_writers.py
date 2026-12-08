"""Every event that writes the given resources (RenderDoc's embedded Python, its usage records): to tell whether only
the light draws change scene colour between two events, e.g. the game's lamps and sun on capture 9367 (docs/plan.md,
stage 7, build 66: the direct light ours, measured against the game's own draws).

Run with ..\\tools\\rdc.sh tools/rdc_writers.py and:
  RDC_FILE   path to the .rdc capture
  RDC_OUT    output directory (created)
  RDC_IDS    comma-separated resource IDs, the numbers RenderDoc shows (e.g. 2352 for ResourceId::2352)
  RDC_RANGE  optional "first,last": only events in this range
Writes writers.json: per resource, every event that writes it (as a colour or depth target, a copy, a clear, a
resolve, an unordered-access write) with the usage's name and the action's name and pixel shader.
"""
import json
import os
import traceback

import renderdoc as rd

CAPTURE = os.environ["RDC_FILE"]
OUT = os.environ["RDC_OUT"]
IDS = [int(i) for i in os.environ["RDC_IDS"].split(",") if i]
RANGE = [int(e) for e in os.environ.get("RDC_RANGE", "").split(",") if e]

WRITES = {"ColorTarget", "DepthStencilTarget", "CopyDst", "Copy", "Clear", "ResolveDst", "Resolve", "GenMips",
          "VS_RWResource", "HS_RWResource", "DS_RWResource", "GS_RWResource", "PS_RWResource", "CS_RWResource",
          "TS_RWResource", "MS_RWResource", "All_RWResource", "CPUWrite", "Discard"}


def ok(result):
    return getattr(result, "code", result) == rd.ResultCode.Succeeded


def main():
    os.makedirs(OUT, exist_ok=True)
    cap = rd.OpenCaptureFile()
    if not ok(cap.OpenFile(CAPTURE, "", None)):
        raise RuntimeError("OpenFile failed")
    status, controller = cap.OpenCapture(rd.ReplayOptions(), None)
    if not ok(status):
        raise RuntimeError("OpenCapture failed")
    names = {}
    for r in controller.GetResources():
        names[int(r.resourceId)] = r
    actions = {}

    def walk(list_):
        for a in list_:
            actions[a.eventId] = a
            walk(a.children)

    walk(controller.GetRootActions())
    sdfile = controller.GetStructuredFile()
    out = {}
    for rid_value in IDS:
        rid = names[rid_value].resourceId
        rows = []
        for use in controller.GetUsage(rid):
            usage = str(use.usage).split(".")[-1]
            if usage not in WRITES:
                continue
            if RANGE and not (RANGE[0] <= use.eventId <= RANGE[1]):
                continue
            a = actions.get(use.eventId)
            rows.append({"eid": use.eventId, "usage": usage,
                         "action": a.GetName(sdfile) if a is not None else ""})
        # The pixel shader of each colour-target write (which light shader drew it).
        for row in rows:
            if row["usage"] == "ColorTarget":
                controller.SetFrameEvent(row["eid"], False)
                ps = controller.GetPipelineState().GetShader(rd.ShaderStage.Pixel)
                row["ps"] = str(ps)
        out[str(rid_value)] = {"name": names[rid_value].name, "writes": rows}
    with open(os.path.join(OUT, "writers.json"), "w", encoding="utf-8") as f:
        json.dump(out, f, indent=1)
    controller.Shutdown()
    cap.Shutdown()


try:
    main()
except Exception:
    os.makedirs(OUT, exist_ok=True)
    with open(os.path.join(OUT, "error.txt"), "w", encoding="utf-8") as f:
        f.write(traceback.format_exc())
finally:
    os._exit(0)
