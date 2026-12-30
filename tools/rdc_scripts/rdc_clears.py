"""List a RenderDoc capture's clears, and between them which draws used which depth target.

Run inside RenderDoc's embedded Python (tools/rdc.sh tools/rdc_scripts/rdc_clears.py) with:
  RDC_FILE  path to the .rdc capture
  RDC_OUT   output directory (writes clears.txt)

One line a clear (event, kind, resource) and one a run of draws with the same depth target and number of colour targets
(first and last event, draws). It answers where a frame of the game's begins for a target: the soft edges' coverage is
cleared with the scene depth it was drawn against (VegetationAndHairFix, 2026-12-25).
"""

import itertools
import os
import traceback

import renderdoc as rd

CAPTURE = os.environ["RDC_FILE"]
OUT_DIR = os.environ["RDC_OUT"]
os.makedirs(OUT_DIR, exist_ok=True)


def main():
    cap = rd.OpenCaptureFile()
    cap.OpenFile(CAPTURE, "", None)
    _result, controller = cap.OpenCapture(rd.ReplayOptions(), None)
    names = {int(r.resourceId): r.name for r in controller.GetResources()}
    sizes = {int(t.resourceId): "%dx%d" % (t.width, t.height) for t in controller.GetTextures()}
    events: list[tuple[int, str, str]] = []

    def label(resource):
        key = int(resource)
        return "res%d %s %s" % (key, sizes.get(key, "buffer"), names.get(key, "")) if key else "none"

    def walk(actions):
        for action in actions:
            flags = action.flags
            if flags & rd.ActionFlags.Clear:
                kind = "depth" if flags & rd.ActionFlags.ClearDepthStencil else "colour"
                events.append((action.eventId, "clear", "%s %s" % (kind, label(action.copyDestination))))
            elif flags & (rd.ActionFlags.Drawcall | rd.ActionFlags.MeshDispatch):
                colours = sum(1 for o in action.outputs if int(o) != 0)
                text = "%d colour targets, depth %s" % (colours, label(action.depthOut))
                events.append((action.eventId, "draws", text))
            walk(action.children)

    walk(controller.GetRootActions())
    lines: list[str] = []
    for (kind, text), group in itertools.groupby(events, key=lambda event: event[1:]):
        ids = [event[0] for event in group]
        if kind == "clear":
            lines += ["%6d clear %s" % (event, text) for event in ids]
        else:
            lines.append("%6d-%-6d %4d draws, %s" % (ids[0], ids[-1], len(ids), text))
    with open(os.path.join(OUT_DIR, "clears.txt"), "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
    controller.Shutdown()
    cap.Shutdown()


try:
    main()
except Exception:
    with open(os.path.join(OUT_DIR, "error.txt"), "w", encoding="utf-8") as f:
        f.write(traceback.format_exc())
os._exit(0)
