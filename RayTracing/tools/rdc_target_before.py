"""The colour target chosen draws render to, as it is just before each of them and just after (RenderDoc's embedded
Python): what a run of draws added to scene colour, e.g. the game's lamps' direct light (docs/plan.md, stage 6,
"Reflections indoors": our lamps' units against the game's lighting on capture 9367).

Run with ..\\FF7RebirthMods\\tools\\rdc.sh tools/rdc_target_before.py and:
  RDC_FILE   path to the .rdc capture
  RDC_OUT    output directory (created)
  RDC_EIDS   comma-separated draws
For each draw: its first colour target (the resource it renders to) saved before it (the action before it replayed)
and after it, as RenderDoc returns the texture's first subresource: target_<eid>_before.bin and target_<eid>_after.bin,
with target_<eid>.json (resource, size, format, byte size, the event replayed for "before").
"""
import json
import os
import traceback

import renderdoc as rd

CAPTURE = os.environ["RDC_FILE"]
OUT = os.environ["RDC_OUT"]
EIDS = [int(e) for e in os.environ["RDC_EIDS"].split(",") if e]


def ok(result):
    return getattr(result, "code", result) == rd.ResultCode.Succeeded


def all_actions(controller):
    out = []

    def walk(list_):
        for a in list_:
            out.append(a)
            walk(a.children)

    walk(controller.GetRootActions())
    return sorted(out, key=lambda a: a.eventId)


def main():
    os.makedirs(OUT, exist_ok=True)
    cap = rd.OpenCaptureFile()
    if not ok(cap.OpenFile(CAPTURE, "", None)):
        raise RuntimeError("OpenFile failed")
    status, controller = cap.OpenCapture(rd.ReplayOptions(), None)
    if not ok(status):
        raise RuntimeError("OpenCapture failed")
    actions = all_actions(controller)
    textures = {t.resourceId: t for t in controller.GetTextures()}
    for eid in EIDS:
        before = max(a.eventId for a in actions if a.eventId < eid)
        controller.SetFrameEvent(eid, True)
        targets = [t for t in controller.GetPipelineState().GetOutputTargets() if t.resource != rd.ResourceId.Null()]
        if not targets:
            continue
        rid = targets[0].resource
        tex = textures[rid]
        sub = rd.Subresource(0, 0, 0)
        after = controller.GetTextureData(rid, sub)
        controller.SetFrameEvent(before, True)
        data_before = controller.GetTextureData(rid, sub)
        with open(os.path.join(OUT, "target_%d_before.bin" % eid), "wb") as f:
            f.write(bytes(data_before))
        with open(os.path.join(OUT, "target_%d_after.bin" % eid), "wb") as f:
            f.write(bytes(after))
        with open(os.path.join(OUT, "target_%d.json" % eid), "w", encoding="utf-8") as f:
            json.dump({"resource": str(rid), "width": tex.width, "height": tex.height, "format": str(tex.format.Name()),
                       "bytes": len(after), "before_event": before}, f, indent=1)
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
