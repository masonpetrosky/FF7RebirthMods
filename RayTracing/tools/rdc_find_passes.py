"""The events of a capture that a whole view for the offline tests needs, found by the names their shaders declare (as
the add-on finds them: src/addon_pipelines.cpp), so a new capture's dump script can be written (RenderDoc's embedded
Python). Written for capture 9367 (2026-11-27, the first indoor view).

Run with ..\\FF7RebirthMods\\tools\\rdc.sh tools/rdc_find_passes.py and:
  RDC_FILE  path to the .rdc capture
  RDC_OUT   output text file
For every dispatch, mesh dispatch and draw, the shader's names (compute, mesh or pixel; the vertex shader's too for
draws) are matched against:
  SampleGI       a compute shader writing RWEnvironmentIrradianceBTexture and reading PrecomputedLightProbeSRVs
  composite      a compute shader reading ScreenSpaceReflectionsTexture (the ambient and reflections' composite)
  SSR            a pixel shader with the SSRParams constant buffer (the game's screen-space reflections draw)
  light          a pixel shader with DeferredLightUniforms (the sun's draw and every lamp's)
  characters     a vertex shader reading BoneMatrices (the base pass's and the shadow passes' skinned draws)
  basepass-mesh  a mesh shader with BatchedMeshletsOffset0 (the environment's mesh passes)
Writes one line per matched event: kind, event, the action's name, and the render target or dispatch size.
"""
import os
import traceback

import renderdoc as rd

CAPTURE = os.environ["RDC_FILE"]
OUT = os.environ["RDC_OUT"]


def ok(result):
    return getattr(result, "code", result) == rd.ResultCode.Succeeded


def names_of(refl):
    if refl is None:
        return set(), set(), set()
    ro = {r.name for r in refl.readOnlyResources}
    rw = {r.name for r in refl.readWriteResources}
    cb = {c.name for c in refl.constantBlocks}
    return ro, rw, cb


def actions(controller):
    out = []

    def walk(list_):
        for a in list_:
            if a.flags & (rd.ActionFlags.Dispatch | rd.ActionFlags.MeshDispatch | rd.ActionFlags.Drawcall):
                out.append(a)
            walk(a.children)

    walk(controller.GetRootActions())
    return out


def main():
    cap = rd.OpenCaptureFile()
    if not ok(cap.OpenFile(CAPTURE, "", None)):
        raise RuntimeError("OpenFile failed")
    status, controller = cap.OpenCapture(rd.ReplayOptions(), None)
    if not ok(status):
        raise RuntimeError("OpenCapture failed")
    lines = []
    for a in actions(controller):
        controller.SetFrameEvent(a.eventId, False)
        pipe = controller.GetPipelineState()
        name = a.GetName(controller.GetStructuredFile())
        kinds = []
        if a.flags & rd.ActionFlags.Dispatch:
            ro, rw, cb = names_of(pipe.GetShaderReflection(rd.ShaderStage.Compute))
            if "RWEnvironmentIrradianceBTexture" in rw and "PrecomputedLightProbeSRVs" in ro:
                kinds.append("SampleGI")
            if "ScreenSpaceReflectionsTexture" in ro:
                kinds.append("composite")
            what = "dispatch %s" % (tuple(a.dispatchDimension),)
        else:
            if a.flags & rd.ActionFlags.MeshDispatch:
                ro, rw, cb = names_of(pipe.GetShaderReflection(rd.ShaderStage.Mesh))
                if "BatchedMeshletsOffset0" in ro or "BatchedMeshletsOffset0" in cb:
                    kinds.append("basepass-mesh")
            else:
                vro, _, _ = names_of(pipe.GetShaderReflection(rd.ShaderStage.Vertex))
                if "BoneMatrices" in vro:
                    kinds.append("characters")
            pro, _, pcb = names_of(pipe.GetShaderReflection(rd.ShaderStage.Pixel))
            if "SSRParams" in pcb:
                kinds.append("SSR")
            if "DeferredLightUniforms" in pcb:
                kinds.append("light")
            targets = [t for t in pipe.GetOutputTargets() if t.resource != rd.ResourceId.Null()]
            what = "targets %d" % len(targets)
        for k in kinds:
            lines.append("%-14s %7d  %s  %s" % (k, a.eventId, name, what))
    with open(OUT, "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
    controller.Shutdown()
    cap.Shutdown()


try:
    main()
except Exception:
    with open(OUT + ".error.txt", "w", encoding="utf-8") as f:
        f.write(traceback.format_exc())
finally:
    os._exit(0)
