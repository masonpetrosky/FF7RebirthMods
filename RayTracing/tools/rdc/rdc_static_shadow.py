"""The game's shadow map of the whole level out of a RenderDoc capture, with what it answers at every pixel: the inputs of
its static shadow projection (MainStaticShadowPS) and the light attenuation texture after it, for sun_map_test
(docs/recon.md, "The sun's shadow map of the level").

Run inside RenderDoc's embedded Python (../tools/rdc.sh tools/rdc/rdc_static_shadow.py) with:
  RDC_FILE     path to the .rdc capture
  RDC_OUT      output directory (created)
Writes there:
  draws.txt              every shadow projection drawn over the picture: its event, which map it reads, the channels it
                         writes and how it blends
  static.json            the pictures' sizes and formats, and each buffer view's format
  shader.bin             the projection's pixel shader, as the game passed it
  globals.bin, view.bin  its constant buffers' bytes from where they are bound
  loaded.bin, tiles.bin, ranges.bin, depths.bin   the four buffers' views: the tiles' loaded bits, each place's tile
                         (-1 none), each tile's nearest depth and its range, the texels
  scene_depth.bin        the scene depth as RenderDoc returns it (D32S8: 8 bytes a texel)
  before.bin, after.bin, last.bin   the light attenuation texture before the draw, after it, and after the last of the
                         sun's projections
"""

import json
import os
import traceback

import renderdoc as rd

CAPTURE = os.environ["RDC_FILE"]
OUT = os.environ["RDC_OUT"]
VIEWS = {
    "StaticShadowLoadedTileData": "loaded",
    "StaticShadowDepthTileIndices": "tiles",
    "StaticShadowDepthRanges": "ranges",
    "StaticShadowDepthTileData": "depths",
}


def ok(result):
    return getattr(result, "code", result) == rd.ResultCode.Succeeded


def write(name, data):
    with open(os.path.join(OUT, name), "wb") as f:
        f.write(bytes(data))


def draws(controller):
    """The draws a projection may be: a screen's rectangle or a cascade's box, a few triangles each."""
    found = []

    def walk(actions):
        for a in actions:
            if a.flags & rd.ActionFlags.Drawcall and a.numIndices <= 36 and a.numInstances <= 1:
                found.append(a)
            walk(a.children)

    walk(controller.GetRootActions())
    return found


def main():
    os.makedirs(OUT, exist_ok=True)
    cap = rd.OpenCaptureFile()
    if not ok(cap.OpenFile(CAPTURE, "", None)):
        raise RuntimeError("OpenFile failed")
    status, controller = cap.OpenCapture(rd.ReplayOptions(), None)
    if not ok(status):
        raise RuntimeError("OpenCapture failed")
    textures = {int(t.resourceId): t for t in controller.GetTextures()}
    pixel = rd.ShaderStage.Pixel
    static, last, lines = None, None, []
    for a in draws(controller):
        controller.SetFrameEvent(a.eventId, False)
        pipe = controller.GetPipelineState()
        refl = pipe.GetShaderReflection(pixel)
        if refl is None:
            continue
        names = {r.name for r in refl.readOnlyResources}
        kind = (
            "static"
            if "StaticShadowDepthTileData" in names
            else "cascade"
            if "ShadowDepthTexture" in names
            else "sun"
            if "LightAttenuationTexture" in names
            else None
        )
        if kind is None:
            continue
        blend = pipe.GetColorBlends()[0]
        mask = int(blend.writeMask)
        lines.append(
            "%7d %-8s mask %x blend %s %s %s %s"
            % (
                a.eventId,
                kind,
                mask,
                blend.enabled,
                blend.colorBlend.source,
                blend.colorBlend.operation,
                blend.colorBlend.destination,
            )
        )
        if kind == "sun":
            continue
        if mask & 0xF == 3:
            last = a.eventId
            if kind == "static" and static is None:
                static = a.eventId
    with open(os.path.join(OUT, "draws.txt"), "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
    if static is None or last is None:
        return
    controller.SetFrameEvent(static, True)
    pipe = controller.GetPipelineState()
    refl = pipe.GetShaderReflection(pixel)
    write("shader.bin", refl.rawBytes)
    info = {"event": static, "last": last}
    depth = None
    for used in pipe.GetReadOnlyResources(pixel, True):
        name = refl.readOnlyResources[used.access.index].name
        desc = used.descriptor
        if name in VIEWS:
            data = controller.GetBufferData(desc.resource, desc.byteOffset, desc.byteSize)
            write(VIEWS[name] + ".bin", data)
            info[VIEWS[name]] = {"format": desc.format.Name(), "bytes": len(data)}
        elif name == "SceneTexturesStruct_SceneDepthTexture":
            depth = desc.resource
    for slot, block in enumerate(refl.constantBlocks):
        desc = pipe.GetConstantBlock(pixel, slot, 0).descriptor
        data = controller.GetBufferData(desc.resource, desc.byteOffset, min(int(desc.byteSize), 65536))
        write({"$Globals": "globals", "View": "view"}.get(block.name, "cb_" + block.name) + ".bin", data)
    target = pipe.GetOutputTargets()[0].resource
    if depth is None:
        raise RuntimeError("the static projection does not read the scene depth")
    for key, rid in (("scene_depth", depth), ("target", target)):
        t = textures[int(rid)]
        info[key] = {"width": t.width, "height": t.height, "format": t.format.Name()}
    write("scene_depth.bin", controller.GetTextureData(depth, rd.Subresource(0, 0, 0)))
    for name, event in (("before", static - 1), ("after", static), ("last", last)):
        controller.SetFrameEvent(event, True)
        write(name + ".bin", controller.GetTextureData(target, rd.Subresource(0, 0, 0)))
    with open(os.path.join(OUT, "static.json"), "w", encoding="utf-8") as f:
        json.dump(info, f, indent=1)
    controller.Shutdown()
    cap.Shutdown()


try:
    main()
except Exception:
    with open(os.path.join(OUT, "error.txt"), "w", encoding="utf-8") as f:
        f.write(traceback.format_exc())
finally:
    os._exit(0)
