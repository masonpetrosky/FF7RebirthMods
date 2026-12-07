"""The command list submissions of a capture in an event range (RenderDoc's embedded Python): every
ExecuteCommandLists, Signal and Wait, so it shows which events share a command list and in which order lists reach
the GPU.

Run with ..\\FF7RebirthMods\\tools\\rdc.sh tools/rdc_submissions.py and:
  RDC_FILE   path to the .rdc capture
  RDC_OUT    output directory (created)
  RDC_FIRST, RDC_LAST   the event range
Writes submissions.txt: per queue operation its event and name.
"""
import os
import traceback

import renderdoc as rd

CAPTURE = os.environ["RDC_FILE"]
OUT_DIR = os.environ["RDC_OUT"]
FIRST = int(os.environ["RDC_FIRST"])
LAST = int(os.environ["RDC_LAST"])
os.makedirs(OUT_DIR, exist_ok=True)


def ok(result):
    return getattr(result, "code", result) == rd.ResultCode.Succeeded


def main():
    cap = rd.OpenCaptureFile()
    if not ok(cap.OpenFile(CAPTURE, "", None)):
        raise RuntimeError("OpenFile failed")
    status, controller = cap.OpenCapture(rd.ReplayOptions(), None)
    if not ok(status):
        raise RuntimeError("OpenCapture failed")
    sfile = controller.GetStructuredFile()
    lines = []

    def walk(actions):
        for a in actions:
            if FIRST <= a.eventId <= LAST:
                for e in a.events:
                    chunk = sfile.chunks[e.chunkIndex] if 0 <= e.chunkIndex < len(sfile.chunks) else None
                    name = chunk.name if chunk is not None else ""
                    if any(k in name for k in ("ExecuteCommandLists", "Signal", "Wait", "Reset", "Close")):
                        lines.append("%d %s" % (e.eventId, name))
            walk(a.children)

    walk(controller.GetRootActions())
    with open(os.path.join(OUT_DIR, "submissions.txt"), "w") as f:
        f.write("\n".join(lines) + "\n")
    controller.Shutdown()
    cap.Shutdown()


try:
    main()
except Exception:
    with open(os.path.join(OUT_DIR, "submissions.error.txt"), "w") as f:
        f.write(traceback.format_exc())
os._exit(0)
