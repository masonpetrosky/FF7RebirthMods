"""The image a capture presents (its swap chain buffer at the last action), saved as a PNG (RenderDoc's embedded Python):
what the game drew with every hook DLL switched off (tools/launch_rdc.ps1 in FF7RebirthMods), to compare with a
screenshot of ours.

Run with ..\\FF7RebirthMods\\tools\\rdc.sh tools/rdc_final_image.py and:
  RDC_FILE  path to the .rdc capture
  RDC_OUT   the PNG to write (its folder is created); final_image.txt beside it says which texture and event
The buffer's values are written as they are (an HDR swap chain's PQ code values as 8-bit), enough to find a place.
"""
import os
import traceback

import renderdoc as rd

CAPTURE = os.environ["RDC_FILE"]
OUT = os.environ["RDC_OUT"]
os.makedirs(os.path.dirname(OUT), exist_ok=True)


def ok(result):
    return getattr(result, "code", result) == rd.ResultCode.Succeeded


def main():
    cap = rd.OpenCaptureFile()
    if not ok(cap.OpenFile(CAPTURE, "", None)):
        raise RuntimeError("OpenFile failed")
    status, controller = cap.OpenCapture(rd.ReplayOptions(), None)
    if not ok(status):
        raise RuntimeError("OpenCapture failed")
    actions = controller.GetRootActions()
    last = actions[-1]
    while last.children:
        last = last.children[-1]
    controller.SetFrameEvent(last.eventId, True)
    swap = [t for t in controller.GetTextures() if t.creationFlags & rd.TextureCategory.SwapBuffer]
    if not swap:
        raise RuntimeError("no swap chain buffer")
    tex = max(swap, key=lambda t: t.width * t.height)
    save = rd.TextureSave()
    save.resourceId = tex.resourceId
    save.destType = rd.FileType.PNG
    save.alpha = rd.AlphaMapping.Discard
    if not ok(controller.SaveTexture(save, OUT)):
        raise RuntimeError("SaveTexture failed")
    with open(os.path.join(os.path.dirname(OUT), "final_image.txt"), "a") as f:
        f.write("%s: texture %s %dx%d %s at event %d\n" % (os.path.basename(OUT), tex.resourceId, tex.width,
                                                             tex.height, tex.format.Name(), last.eventId))
    controller.Shutdown()
    cap.Shutdown()


try:
    main()
except Exception:
    open(OUT + ".error.txt", "w").write(traceback.format_exc())
os._exit(0)
