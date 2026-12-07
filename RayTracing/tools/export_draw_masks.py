"""The masks of the masked characters and props of the base pass or the sun's shadow passes, for the offline tests (RenderDoc's embedded Python): per
draw whose pixel shader reads Material_Texture2D_5 as a BC4 texture, its first UV channel's vertex stream (ATTRIBUTE5,
R16G16_FLOAT, the UV the game's shadow pass tests the mask at) and the mask's mip whose larger side is at most 512
texels (the add-on copies masks to a 512 x 512 grid; a smaller texture's mip 0).

Run with ..\\FF7RebirthMods\\tools\\rdc.sh tools/export_draw_masks.py and:
  RDC_FILE   path to the .rdc capture
  RDC_OUT    the draws reference folder (tools/export_draws_reference.py's)
  RDC_FIRST, RDC_LAST   the event range (Kalm's base pass draws: 12323-13958; its cascades: 8912-11031)
Writes per such draw d<eid>_uv.bin (vertex buffer view of ATTRIBUTE5 from its offset in the vertex) and d<eid>_mask.bin
(the mip's BC4 blocks, row after row), and masks.txt: per draw the event, the UV stride, the mip's width and height,
the mip level and the texture's mip 0 width and height.
"""
import os
import traceback

import renderdoc as rd

CAPTURE = os.environ["RDC_FILE"]
OUT_DIR = os.environ["RDC_OUT"]
FIRST = int(os.environ["RDC_FIRST"])
LAST = int(os.environ["RDC_LAST"])


def ok(result):
    return getattr(result, "code", result) == rd.ResultCode.Succeeded


def all_actions(actions, out):
    for a in actions:
        out.append(a)
        all_actions(a.children, out)
    return out


def write(name, data):
    with open(os.path.join(OUT_DIR, name), "wb") as f:
        f.write(bytes(data))


def main():
    cap = rd.OpenCaptureFile()
    if not ok(cap.OpenFile(CAPTURE, "", None)):
        raise RuntimeError("OpenFile failed")
    status, controller = cap.OpenCapture(rd.ReplayOptions(), None)
    if not ok(status):
        raise RuntimeError("OpenCapture failed")
    textures = {int(t.resourceId): t for t in controller.GetTextures()}
    actions = [a for a in all_actions(controller.GetRootActions(), [])
               if FIRST <= a.eventId <= LAST and (a.flags & rd.ActionFlags.Drawcall)
               and (a.flags & rd.ActionFlags.Indexed) and not (a.flags & rd.ActionFlags.MeshDispatch)]
    lines = []
    for a in actions:
        controller.SetFrameEvent(a.eventId, False)
        pipe = controller.GetPipelineState()
        # A base pass draw (the G-buffer: four or more targets) or a shadow pass's (its vertex shader binds
        # ShadowDepthPass, no colour target).
        vrefl = pipe.GetShaderReflection(rd.ShaderStage.Vertex)
        shadow = vrefl is not None and any(c.name == "ShadowDepthPass" for c in vrefl.constantBlocks)
        if not shadow and sum(1 for t in pipe.GetOutputTargets() if int(t.resource) != 0) < 4:
            continue
        prefl = pipe.GetShaderReflection(rd.ShaderStage.Pixel)
        if prefl is None:
            continue
        names = [r.name for r in prefl.readOnlyResources]
        mask = None
        for used in pipe.GetReadOnlyResources(rd.ShaderStage.Pixel, True):
            idx = used.access.index
            if 0 <= idx < len(names) and names[idx] == "Material_Texture2D_5":
                mask = textures.get(int(used.descriptor.resource))
        if mask is None or mask.format.Name() != "BC4_UNORM":
            continue
        inputs = {i.name: i for i in pipe.GetVertexInputs()}
        uv = inputs.get("ATTRIBUTE5")
        if uv is None or uv.format.Name() != "R16G16_FLOAT":
            continue
        vb = pipe.GetVBuffers()[uv.vertexBuffer]
        e = a.eventId
        write("d%d_uv.bin" % e, controller.GetBufferData(vb.resourceId, vb.byteOffset + uv.byteOffset,
                                                         vb.byteSize - uv.byteOffset))
        mip = 0
        while max(mask.width >> mip, mask.height >> mip) > 512 and mip + 1 < mask.mips:
            mip += 1
        w, h = max(mask.width >> mip, 1), max(mask.height >> mip, 1)
        sub = rd.Subresource(mip, 0, 0)
        write("d%d_mask.bin" % e, controller.GetTextureData(mask.resourceId, sub))
        lines.append("%d %d %d %d %d %d %d" % (e, int(vb.byteStride), w, h, mip, mask.width, mask.height))
    with open(os.path.join(OUT_DIR, "masks.txt"), "w") as f:
        f.write("\n".join(lines) + "\n")
    controller.Shutdown()
    cap.Shutdown()


try:
    main()
except Exception:
    with open(os.path.join(OUT_DIR, "draw_masks.error.txt"), "w") as f:
        f.write(traceback.format_exc())
os._exit(0)
