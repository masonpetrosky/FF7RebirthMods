"""Saves chosen textures of a capture: their description and every mip as raw subresource data.

Run with ..\\FF7RebirthMods\\tools\\rdc.sh tools/rdc_textures.py and:
  RDC_FILE  path to the .rdc capture
  RDC_OUT   output folder (created)
  RDC_IDS   comma-separated resource ids (as RenderDoc numbers them, e.g. from tools/rdc_batches.py's output)
  RDC_EID   optional: the event whose contents to save (default: the end of the frame)
Per texture writes tex<id>.json (width, height, depth, mips, array size, format name, byte size per mip) and
tex<id>_mip<m>.bin (the raw data RenderDoc returns for that subresource: block-compressed formats stay compressed).
"""
import json
import os
import traceback

import renderdoc as rd

CAPTURE = os.environ["RDC_FILE"]
OUT = os.environ["RDC_OUT"]
IDS = [int(x) for x in os.environ["RDC_IDS"].split(",") if x.strip()]
EID = int(os.environ.get("RDC_EID", "0") or 0)
os.makedirs(OUT, exist_ok=True)


def ok(result):
    return getattr(result, "code", result) == rd.ResultCode.Succeeded


def main():
    cap = rd.OpenCaptureFile()
    if not ok(cap.OpenFile(CAPTURE, "", None)):
        raise RuntimeError("OpenFile failed")
    status, controller = cap.OpenCapture(rd.ReplayOptions(), None)
    if not ok(status):
        raise RuntimeError("OpenCapture failed: %s" % status)
    if EID:
        controller.SetFrameEvent(EID, True)
    textures = {int(t.resourceId): t for t in controller.GetTextures()}
    report = {}
    for rid in IDS:
        t = textures.get(rid)
        if t is None:
            report[rid] = "not a texture"
            continue
        info = {"width": t.width, "height": t.height, "depth": t.depth, "mips": t.mips, "arraysize": t.arraysize,
                "format": t.format.Name(), "mip_bytes": []}
        for m in range(t.mips):
            sub = rd.Subresource(m, 0, 0)
            data = bytes(controller.GetTextureData(t.resourceId, sub))
            info["mip_bytes"].append(len(data))
            with open(os.path.join(OUT, "tex%d_mip%d.bin" % (rid, m)), "wb") as f:
                f.write(data)
        with open(os.path.join(OUT, "tex%d.json" % rid), "w") as f:
            json.dump(info, f, indent=1)
        report[rid] = "%dx%d %s, %d mips" % (t.width, t.height, t.format.Name(), t.mips)
    with open(os.path.join(OUT, "textures.json"), "w") as f:  # closed before os._exit, which flushes nothing
        json.dump(report, f, indent=1)
    controller.Shutdown()
    cap.Shutdown()


try:
    main()
except Exception:
    with open(os.path.join(OUT, "error.txt"), "w") as f:
        f.write(traceback.format_exc())
os._exit(0)
