"""Saves the light attenuation texture each chosen light draw reads, as it is at that draw (the shadow projections done).

Run with ..\\tools\\rdc.sh tools/rdc_attenuation.py and:
  RDC_FILE  path to the .rdc capture
  RDC_OUT   output folder (created)
  RDC_EIDS  comma-separated light draw events (tools/rdc_lights.py's lights.txt: those whose attenuation is not [1, 1])
Per event writes attenuation_<eid>.bin (the raw mip 0 RenderDoc returns: B8G8R8A8, 4 bytes a pixel) and
rect_<eid>.txt (the draw's viewport and scissor), and attenuation.json (each event's texture, size and format).
local_shadow_test reads them (`--lamp <uniforms>,<attenuation>`).
"""
import json
import os
import traceback
from typing import Any

import renderdoc as rd

CAPTURE = os.environ["RDC_FILE"]
OUT = os.environ["RDC_OUT"]
EIDS = [int(x) for x in os.environ["RDC_EIDS"].split(",") if x.strip()]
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
    textures = {int(t.resourceId): t for t in controller.GetTextures()}
    report: dict[int, Any] = {}
    for eid in EIDS:
        controller.SetFrameEvent(eid, True)
        pipe = controller.GetPipelineState()
        refl = pipe.GetShaderReflection(rd.ShaderStage.Pixel)
        found = None
        for used in pipe.GetReadOnlyResources(rd.ShaderStage.Pixel, True):
            idx = used.access.index
            name = refl.readOnlyResources[idx].name if refl and 0 <= idx < len(refl.readOnlyResources) else ""
            if name == "LightAttenuationTexture":
                found = int(used.descriptor.resource)
        tex = textures.get(found) if found is not None else None
        if tex is None:
            report[eid] = "no LightAttenuationTexture"
            continue
        data = bytes(controller.GetTextureData(tex.resourceId, rd.Subresource(0, 0, 0)))
        with open(os.path.join(OUT, "attenuation_%d.bin" % eid), "wb") as f:
            f.write(data)
        vp = pipe.GetViewport(0)
        sc = pipe.GetScissor(0)
        with open(os.path.join(OUT, "rect_%d.txt" % eid), "w") as f:
            f.write("vp: %.1f %.1f %.1f %.1f\nsc: %d %d %d %d\n" % (vp.x, vp.y, vp.width, vp.height, sc.x, sc.y,
                                                                    sc.width, sc.height))
        report[eid] = {"texture": found, "width": tex.width, "height": tex.height, "format": tex.format.Name(),
                       "bytes": len(data)}
    with open(os.path.join(OUT, "attenuation.json"), "w") as f:  # closed before os._exit, which flushes nothing
        json.dump(report, f, indent=1)
    controller.Shutdown()
    cap.Shutdown()


try:
    main()
except Exception:
    with open(os.path.join(OUT, "error.txt"), "w") as f:
        f.write(traceback.format_exc())
os._exit(0)
