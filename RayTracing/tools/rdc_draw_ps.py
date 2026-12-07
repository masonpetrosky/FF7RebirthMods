"""The pixel shaders of the base pass's vertex-shader draws (characters and props) in a capture: which can discard.

Run with ..\\FF7RebirthMods\\tools\\rdc.sh tools/rdc_draw_ps.py and:
  RDC_FILE   path to the .rdc capture
  RDC_OUT    output folder (created)
  RDC_FIRST  first event to look at, RDC_LAST the last (the base pass's draws; Kalm: 12323 and 13958)
  RDC_MIN_TARGETS  render targets a draw binds at least (default 4, the base pass; 0 for the shadow passes, Kalm's
                   8912-11031, whose draws without a pixel shader are left out)
For every indexed draw in that range with that many render targets bound: its vertex and pixel shaders, the
names of both stages' read-only resources (with each element's resource, format and size), and whether the pixel
shader can discard (`Discard(` in its disassembly). Writes draws.json, and ps_<id>.txt (the disassembly) once per
pixel shader that can discard.
"""
import json
import os
import traceback

import renderdoc as rd

CAPTURE = os.environ["RDC_FILE"]
OUT = os.environ["RDC_OUT"]
FIRST = int(os.environ.get("RDC_FIRST", "0"))
LAST = int(os.environ.get("RDC_LAST", "1000000000"))
MIN_TARGETS = int(os.environ.get("RDC_MIN_TARGETS", "4"))
os.makedirs(OUT, exist_ok=True)


def actions_of(actions, found):
    for a in actions:
        if a.flags & rd.ActionFlags.Drawcall and a.flags & rd.ActionFlags.Indexed and FIRST <= a.eventId <= LAST:
            found.append(a)
        actions_of(a.children, found)
    return found


def ok(result):
    return getattr(result, "code", result) == rd.ResultCode.Succeeded


def resources(pipe, stage, refl, textures, buffers):
    names = [r.name for r in refl.readOnlyResources]
    out = []
    for used in pipe.GetReadOnlyResources(stage, True):
        idx = used.access.index
        if not 0 <= idx < len(names):
            continue
        d = used.descriptor
        rid = int(d.resource)
        item = {"name": names[idx], "element": int(getattr(used.access, "arrayElement", 0)), "resource": rid,
                "format": str(d.format.Name()) if hasattr(d.format, "Name") else str(d.format)}
        if rid in textures:
            t = textures[rid]
            item.update({"width": t.width, "height": t.height, "mips": t.mips, "texture_format": t.format.Name()})
        elif rid in buffers:
            item.update({"byteOffset": int(d.byteOffset), "byteSize": int(d.byteSize)})
        out.append(item)
    return out


def main():
    cap = rd.OpenCaptureFile()
    if not ok(cap.OpenFile(CAPTURE, "", None)):
        raise RuntimeError("OpenFile failed")
    status, controller = cap.OpenCapture(rd.ReplayOptions(), None)
    if not ok(status):
        raise RuntimeError("OpenCapture failed: %s" % status)
    textures = {int(t.resourceId): t for t in controller.GetTextures()}
    buffers = {int(b.resourceId): b for b in controller.GetBuffers()}
    target = controller.GetDisassemblyTargets(True)[0]
    discards, records = {}, []
    for action in actions_of(controller.GetRootActions(), []):
        controller.SetFrameEvent(action.eventId, False)
        pipe = controller.GetPipelineState()
        if sum(1 for t in pipe.GetOutputTargets() if int(t.resource) != 0) < MIN_TARGETS:
            continue
        vrefl = pipe.GetShaderReflection(rd.ShaderStage.Vertex)
        prefl = pipe.GetShaderReflection(rd.ShaderStage.Pixel)
        if vrefl is None or prefl is None:
            continue
        ps = int(pipe.GetShader(rd.ShaderStage.Pixel))
        if ps not in discards:
            text = controller.DisassembleShader(pipe.GetGraphicsPipelineObject(), prefl, target)
            discards[ps] = "Discard(" in text
            if discards[ps]:
                with open(os.path.join(OUT, "ps_%d.txt" % ps), "w", encoding="utf-8") as f:
                    f.write(text)
        vnames = [r.name for r in vrefl.readOnlyResources]
        records.append({
            "eid": action.eventId, "vs": int(pipe.GetShader(rd.ShaderStage.Vertex)), "ps": ps,
            "ps_entry": pipe.GetShaderEntryPoint(rd.ShaderStage.Pixel), "discards": discards[ps],
            "kind": "skinned" if "BoneMatrices" in vnames else ("gpuscene" if "View_PrimitiveSceneData" in vnames
                                                                 else "other"),
            "numIndices": action.numIndices, "indexOffset": action.indexOffset, "baseVertex": action.baseVertex,
            "vs_resources": resources(pipe, rd.ShaderStage.Vertex, vrefl, textures, buffers),
            "ps_resources": resources(pipe, rd.ShaderStage.Pixel, prefl, textures, buffers),
            "inputs": [{"name": a.name, "slot": a.vertexBuffer, "byteOffset": a.byteOffset,
                        "format": a.format.Name(), "used": a.used} for a in pipe.GetVertexInputs()],
        })
    with open(os.path.join(OUT, "draws.json"), "w") as f:  # closed before os._exit, which flushes nothing
        json.dump(records, f, indent=1)
    controller.Shutdown()
    cap.Shutdown()


try:
    main()
except Exception:
    open(os.path.join(OUT, "error.txt"), "w").write(traceback.format_exc())
os._exit(0)
