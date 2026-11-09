"""Every indexed vertex-shader draw of a capture with the depth target it renders to (RenderDoc's embedded Python): to
tell which of the base pass's characters and props the game also draws into its shadow maps (the cascade atlas
`ShadowDepthTexture`, the static shadow map's tiles), and with which section of which mesh.

Run with ..\\FF7RebirthMods\\tools\\rdc.sh tools/rdc_draw_targets.py and:
  RDC_FILE   path to the .rdc capture
  RDC_OUT    output directory (created)
Writes draw_targets.json: per draw its event, depth target (resource, size, format), viewport, vertex and pixel
shaders, vertex buffer 0 (positions: resource, offset), index buffer (resource, offset, stride) and the draw's index
range, instance count, the resource names its vertex shader binds (which say what kind of draw it is) and those its
pixel shader binds (a shadow depth draw with a pixel shader reading `Material_Texture2D_5` is cut out by a mask).
"""
import json
import os
import traceback

import renderdoc as rd

CAPTURE = os.environ["RDC_FILE"]
OUT_DIR = os.environ["RDC_OUT"]
os.makedirs(OUT_DIR, exist_ok=True)


def ok(result):
    return getattr(result, "code", result) == rd.ResultCode.Succeeded


def all_actions(actions, out):
    for a in actions:
        out.append(a)
        all_actions(a.children, out)
    return out


def main():
    cap = rd.OpenCaptureFile()
    if not ok(cap.OpenFile(CAPTURE, "", None)):
        raise RuntimeError("OpenFile failed")
    status, controller = cap.OpenCapture(rd.ReplayOptions(), None)
    if not ok(status):
        raise RuntimeError("OpenCapture failed")
    textures = {int(t.resourceId): t for t in controller.GetTextures()}
    actions = [a for a in all_actions(controller.GetRootActions(), [])
               if (a.flags & rd.ActionFlags.Drawcall) and (a.flags & rd.ActionFlags.Indexed)
               and not (a.flags & rd.ActionFlags.MeshDispatch)]
    records = []
    for a in actions:
        controller.SetFrameEvent(a.eventId, False)
        pipe = controller.GetPipelineState()
        depth = pipe.GetDepthTarget()
        did = int(depth.resource)
        tex = textures.get(did)
        vp = pipe.GetViewport(0)
        refl = pipe.GetShaderReflection(rd.ShaderStage.Vertex)
        names = []
        if refl is not None:
            names = [r.name for r in refl.readOnlyResources] + [c.name for c in refl.constantBlocks]
        prefl = pipe.GetShaderReflection(rd.ShaderStage.Pixel)
        ps_names = [r.name for r in prefl.readOnlyResources] if prefl is not None else []
        vbs = pipe.GetVBuffers()
        vb0 = vbs[0] if vbs else None
        ib = pipe.GetIBuffer()
        colors = [int(c.resource) for c in pipe.GetOutputTargets() if int(c.resource) != 0]
        records.append({
            "eid": a.eventId, "numIndices": int(a.numIndices), "numInstances": int(a.numInstances),
            "indexOffset": int(a.indexOffset), "baseVertex": int(a.baseVertex),
            "depth": did, "depthSize": [int(tex.width), int(tex.height)] if tex else None,
            "depthFormat": tex.format.Name() if tex else None, "colors": colors,
            "viewport": [vp.x, vp.y, vp.width, vp.height],
            "vs": int(pipe.GetShader(rd.ShaderStage.Vertex)), "ps": int(pipe.GetShader(rd.ShaderStage.Pixel)),
            "vb0": [int(vb0.resourceId), int(vb0.byteOffset), int(vb0.byteStride)] if vb0 else None,
            "ib": [int(ib.resourceId), int(ib.byteOffset), int(ib.byteStride)],
            "bindings": names, "psBindings": ps_names,
        })
    with open(os.path.join(OUT_DIR, "draw_targets.json"), "w", encoding="utf-8") as f:
        json.dump(records, f, indent=0)
    controller.Shutdown()
    cap.Shutdown()


try:
    main()
except Exception:
    with open(os.path.join(OUT_DIR, "draw_targets.error.txt"), "w") as f:
        f.write(traceback.format_exc())
os._exit(0)
