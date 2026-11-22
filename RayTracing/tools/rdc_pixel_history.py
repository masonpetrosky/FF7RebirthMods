"""Which draws wrote the scene depth at chosen points (RenderDoc's embedded Python): for the flat shapes on the ground
the capture misses (docs/recon.md, "Session 14"), the draws behind them and what kind each is.

Run with ..\\FF7RebirthMods\\tools\\rdc.sh tools/rdc_pixel_history.py and:
  RDC_FILE    path to the .rdc capture
  RDC_OUT     output directory (created)
  RDC_POINTS  semicolon-separated name:x,y points in the capture's thumbnail (2048 wide), scaled to the depth target
  RDC_TARGET  optional: "color0" for the base pass's first colour target (G-buffer A) instead of its depth: which
              events wrote the surface's G-buffer there (each with the colour after it)
The depth target is the one the base pass (a draw or dispatch with four or more colour targets) binds; its history
is taken at the last event of the frame. Writes history.txt: per point, every event that touched the depth there,
with its name, whether it passed, the depth after it, and for draws their vertex and pixel shaders' resource names
(to tell a skinned, GPU scene or mesh-shader draw from any other).
"""
import os
import traceback

import renderdoc as rd

CAPTURE = os.environ["RDC_FILE"]
OUT_DIR = os.environ["RDC_OUT"]
TARGET = os.environ.get("RDC_TARGET", "depth")
POINTS = []
for item in os.environ["RDC_POINTS"].split(";"):
    if item.strip():
        name, xy = item.split(":")
        x, y = xy.split(",")
        POINTS.append((name.strip(), float(x), float(y)))
os.makedirs(OUT_DIR, exist_ok=True)


def ok(result):
    return getattr(result, "code", result) == rd.ResultCode.Succeeded


def all_actions(actions, out):
    for a in actions:
        out.append(a)
        all_actions(a.children, out)
    return out


def names(refl):
    if refl is None:
        return []
    return [r.name for r in refl.readOnlyResources] + [c.name for c in refl.constantBlocks]


def main():
    cap = rd.OpenCaptureFile()
    if not ok(cap.OpenFile(CAPTURE, "", None)):
        raise RuntimeError("OpenFile failed")
    status, controller = cap.OpenCapture(rd.ReplayOptions(), None)
    if not ok(status):
        raise RuntimeError("OpenCapture failed")
    actions = all_actions(controller.GetRootActions(), [])
    by_eid = {a.eventId: a for a in actions}
    # The base pass's depth: the depth target of the last action with four or more colour targets (or, with
    # RDC_TARGET=color0, that action's first colour target).
    depth = None
    for a in actions:
        if not (a.flags & (rd.ActionFlags.Drawcall | rd.ActionFlags.MeshDispatch)):
            continue
        targets = [o for o in a.outputs if o != rd.ResourceId.Null()]
        if len(targets) >= 4 and a.depthOut != rd.ResourceId.Null():
            depth = targets[0] if TARGET == "color0" else a.depthOut
    if depth is None:
        raise RuntimeError("no base pass depth target")
    tex = next(t for t in controller.GetTextures() if t.resourceId == depth)
    last = actions[-1].eventId
    controller.SetFrameEvent(last, True)
    lines = ["depth target res%d %dx%d %s; history at event %d" % (int(depth), tex.width, tex.height,
                                                                     tex.format.Name(), last)]
    shaders = {}
    for name, tx, ty in POINTS:
        x, y = int(tx * tex.width / 2048), int(ty * tex.height / 1152)  # a 16:9 thumbnail, 2048 x 1152
        lines.append("%s: thumbnail (%d, %d) -> depth (%d, %d)" % (name, tx, ty, x, y))
        sub = rd.Subresource(0, 0, 0)
        history = controller.PixelHistory(depth, x, y, sub, rd.CompType.Typeless)
        for mod in history:
            a = by_eid.get(mod.eventId)
            desc = a.GetName(controller.GetStructuredFile()) if a is not None else "?"
            info = ""
            if a is not None and (a.flags & (rd.ActionFlags.Drawcall | rd.ActionFlags.MeshDispatch)):
                if mod.eventId not in shaders:
                    controller.SetFrameEvent(mod.eventId, True)
                    pipe = controller.GetPipelineState()
                    vs = pipe.GetShaderReflection(rd.ShaderStage.Vertex)
                    ms = pipe.GetShaderReflection(rd.ShaderStage.Mesh)
                    ps = pipe.GetShaderReflection(rd.ShaderStage.Pixel)
                    targets = sum(1 for o in a.outputs if o != rd.ResourceId.Null())
                    shaders[mod.eventId] = "targets %d; VS %s %s; MS %s %s; PS %s; indexed %s, %d indices x%d" % (
                        targets, int(vs.resourceId) if vs else "-", names(vs)[:8],
                        int(ms.resourceId) if ms else "-", names(ms)[:6], int(ps.resourceId) if ps else "-",
                        bool(a.flags & rd.ActionFlags.Indexed), a.numIndices, a.numInstances)
                    controller.SetFrameEvent(last, True)
                info = shaders[mod.eventId]
            after = ("colour after %s" % ", ".join("%.3f" % v for v in list(mod.postMod.col.floatValue)[:4])
                     if TARGET == "color0" else "depth after %.6f" % mod.postMod.depth)
            lines.append("  event %d %s: passed %s, %s; %s" % (mod.eventId, desc[:60], mod.Passed(), after, info))
    with open(os.path.join(OUT_DIR, "history.txt"), "w") as f:
        f.write("\n".join(lines) + "\n")
    controller.Shutdown()
    cap.Shutdown()


try:
    main()
except Exception:
    open(os.path.join(OUT_DIR, "error.txt"), "w").write(traceback.format_exc())
os._exit(0)
