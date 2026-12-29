"""What the descriptor tables of the environment's passes hold past the groups a pass read (RenderDoc's embedded Python).

Run with ..\\tools\\rdc.sh tools/rdc/rdc_env_tables.py and:
  RDC_FILE   path to the .rdc capture
  RDC_OUT    output JSON file
  RDC_COUNT  entries read of each table (default 80)
RenderDoc lists only the array elements a shader read. Our survey may read an element no more than the game does unless
its descriptor is known to be good, so a group with nothing on screen was never copied (docs/recon.md, "The level at
once"). This reads the descriptor heap itself, for every dispatch and mesh dispatch whose shader declares
`ControlPointsSRVs`: per array the first RDC_COUNT descriptors behind its root table (resource, bytes, bytes a record,
the view's type), the elements the shader read, and the constants that number the groups (the first 448 bytes of its
$Globals, and of the pixel shader's).
"""

import json
import os
import traceback

import renderdoc as rd

CAPTURE = os.environ["RDC_FILE"]
OUT = os.environ["RDC_OUT"]
COUNT = int(os.environ.get("RDC_COUNT", "80"))


def ok(result):
    return getattr(result, "code", result) == rd.ResultCode.Succeeded


def actions_of(actions, found):
    for a in actions:
        if a.flags & (rd.ActionFlags.Dispatch | rd.ActionFlags.MeshDispatch):
            found.append(a)
        actions_of(a.children, found)
    return found


def constants(controller, pipe, stage, refl):
    for i, block in enumerate(refl.constantBlocks):
        if block.name != "$Globals":
            continue
        used = pipe.GetConstantBlock(stage, i, 0).descriptor
        data = bytes(controller.GetBufferData(used.resource, used.byteOffset, 448))
        return data.hex()
    return ""


def table_starts(controller):
    """Where each root table's ranges of read-only views begin in their heap: (space, register) -> (heap, bytes)."""
    starts = {}
    for parameter in controller.GetD3D12PipelineState().rootSignature.parameters:
        for r in parameter.tableRanges:
            if r.category == rd.DescriptorCategory.ReadOnlyResource:
                starts[(r.space, r.baseRegister)] = (parameter.heap, parameter.heapByteOffset + r.tableByteOffset)
    return starts


def main():
    cap = rd.OpenCaptureFile()
    if not ok(cap.OpenFile(CAPTURE, "", None)):
        raise RuntimeError("OpenFile failed")
    status, controller = cap.OpenCapture(rd.ReplayOptions(), None)
    if not ok(status):
        raise RuntimeError("OpenCapture failed: %s" % status)
    size = 32
    records = []
    for action in actions_of(controller.GetRootActions(), []):
        controller.SetFrameEvent(action.eventId, False)
        pipe = controller.GetPipelineState()
        mesh = bool(action.flags & rd.ActionFlags.MeshDispatch)
        stage = rd.ShaderStage.Mesh if mesh else rd.ShaderStage.Compute
        refl = pipe.GetShaderReflection(stage)
        if refl is None or "ControlPointsSRVs" not in [r.name for r in refl.readOnlyResources]:
            continue
        read = {}
        for used in pipe.GetReadOnlyResources(stage, True):
            size = used.access.byteSize or size
            read.setdefault(refl.readOnlyResources[used.access.index].name, set()).add(used.access.arrayElement)
        starts = table_starts(controller)
        arrays = {}
        for r in refl.readOnlyResources:
            if r.bindArraySize == 1 or (r.fixedBindSetOrSpace, r.fixedBindNumber) not in starts:
                continue
            heap, at = starts[(r.fixedBindSetOrSpace, r.fixedBindNumber)]
            region = rd.DescriptorRange()
            region.offset, region.descriptorSize, region.count = at, size, COUNT
            arrays[r.name] = {
                "read": sorted(read.get(r.name, [])),
                "at": at,
                "held": [
                    [int(d.resource), int(d.byteSize), int(d.elementByteSize), str(d.type).split(".")[-1]]
                    for d in controller.GetDescriptors(heap, [region])
                ],
            }
        record = {
            "eid": action.eventId,
            "mesh": mesh,
            "entry": refl.entryPoint,
            "groups": list(action.dispatchDimension),
            "globals": constants(controller, pipe, stage, refl),
            "arrays": arrays,
        }
        if mesh:
            pixel = pipe.GetShaderReflection(rd.ShaderStage.Pixel)
            if pixel is not None:
                record["pixel"] = constants(controller, pipe, rd.ShaderStage.Pixel, pixel)
        records.append(record)
    with open(OUT, "w", encoding="utf-8") as f:
        json.dump(records, f)
    controller.Shutdown()
    cap.Shutdown()


try:
    main()
except Exception:
    with open(OUT + ".error.txt", "w", encoding="utf-8") as f:
        f.write(traceback.format_exc())
os._exit(0)
