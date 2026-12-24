"""Which buffers back each rendering group in every environment dispatch of a capture (RenderDoc's embedded Python).

Run with ..\\tools\\rdc.sh tools/rdc_group_map.py and:
  RDC_FILE  path to the .rdc capture
  RDC_OUT   output JSON file. Also records draw targets in a companion <file>.draws.json for export_draws_reference.
For every dispatch and mesh dispatch whose shader reads `ControlPointsSRVs`: the event, the entry point, per array
element the ControlPoints buffer it read, and the first 448 bytes of its $Globals (MassiveEnvironmentCounts at 400 in
the mesh shaders, BatchableCountsParameters at 400 or 416 in the culling chain), so tools/group_map.py can tell
whether a group has the same buffers in its culling chain and its base pass, and how the passes number the groups.
"""

import json
import os
import traceback

import renderdoc as rd

CAPTURE = os.environ["RDC_FILE"]
OUT = os.environ["RDC_OUT"]


def actions_of(actions, found, draws):
    for a in actions:
        if a.flags & (rd.ActionFlags.Dispatch | rd.ActionFlags.MeshDispatch):
            found.append(a)
        if a.flags & rd.ActionFlags.Drawcall and a.flags & rd.ActionFlags.Indexed:
            draws.append({"eid": a.eventId, "depth": int(a.depthOut), "targets": [int(t) for t in a.outputs if int(t)]})
        actions_of(a.children, found, draws)
    return found


def ok(result):
    return getattr(result, "code", result) == rd.ResultCode.Succeeded


def main():
    cap = rd.OpenCaptureFile()
    if not ok(cap.OpenFile(CAPTURE, "", None)):
        raise RuntimeError("OpenFile failed")
    status, controller = cap.OpenCapture(rd.ReplayOptions(), None)
    if not ok(status):
        raise RuntimeError("OpenCapture failed: %s" % status)
    records = []
    draws = []
    actions = actions_of(controller.GetRootActions(), [], draws)
    with open(OUT + ".draws.json", "w", encoding="utf-8") as f:
        json.dump(draws, f)
    for action in actions:
        controller.SetFrameEvent(action.eventId, False)
        pipe = controller.GetPipelineState()
        mesh = bool(action.flags & rd.ActionFlags.MeshDispatch)
        stage = rd.ShaderStage.Mesh if mesh else rd.ShaderStage.Compute
        refl = pipe.GetShaderReflection(stage)
        if refl is None:
            continue
        names = [r.name for r in refl.readOnlyResources]
        if "ControlPointsSRVs" not in names:
            continue
        elements = {}
        resources = {}
        for used in pipe.GetReadOnlyResources(stage, True):
            idx = used.access.index
            if 0 <= idx < len(names):
                element = int(getattr(used.access, "arrayElement", 0))
                d = used.descriptor
                resources.setdefault(names[idx], {})[element] = [int(d.resource), int(d.byteOffset), int(d.byteSize)]
                if names[idx] == "ControlPointsSRVs":
                    elements[element] = int(d.resource)
        globals_bytes = []
        for slot, block in enumerate(refl.constantBlocks):
            if block.name == "$Globals":
                desc = pipe.GetConstantBlock(stage, slot, 0).descriptor
                raw = controller.GetBufferData(desc.resource, desc.byteOffset, min(int(desc.byteSize), 448))
                globals_bytes = list(bytes(raw))
        records.append(
            {
                "eid": action.eventId,
                "mesh": mesh,
                "entry": pipe.GetShaderEntryPoint(stage),
                "shader": int(pipe.GetShader(stage)),
                "elements": elements,
                "globals": globals_bytes,
                "digest": bytes(refl.rawBytes)[4:20].hex(),
                "resources": resources,
                "depth": int(pipe.GetDepthTarget().resource) if mesh else 0,
                "targets": [int(o.resource) for o in pipe.GetOutputTargets() if int(o.resource)] if mesh else [],
            }
        )
    json.dump(records, open(OUT, "w"))
    controller.Shutdown()
    cap.Shutdown()


try:
    main()
except Exception:
    open(OUT + ".error.txt", "w").write(traceback.format_exc())
os._exit(0)
