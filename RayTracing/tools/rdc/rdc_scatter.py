"""The environment groups of a capture by their size: how many instances each places, and the tables of the big ones.

Run with ..\\tools\\rdc.sh tools/rdc/rdc_scatter.py and:
  RDC_FILE     path to the .rdc capture
  RDC_OUT      output directory (created)
  RDC_LEAST    control points from which a group's tables are saved (default 8000)
Every culling dispatch of the environment (its shader reads `NumCulledControlPointsSRV`) binds its groups' tables. Each
control points buffer is taken once, at its first dispatch. groups.json lists, per group: the event, the array element,
the counts (control points, prefabs, meshes), the group's origin, `MassiveEnvironmentOrigin`, and the camera (the
dispatch's View: a shadow view's own, so compare the events). Saved for a big one, by its buffer's id:
  <id>_cps.bin (32 bytes a control point), <id>_prims.bin (144 a prefab), <id>_meshes.bin (112 a mesh),
  <id>_mips.bin (4 a mesh).
2026-12-24: written to see what filled our scene's instance table (docs/recon.md, "What the instance table holds").
"""

import json
import os
import struct
import traceback

import renderdoc as rd

CAPTURE = os.environ["RDC_FILE"]
OUT_DIR = os.environ["RDC_OUT"]
LEAST = int(os.environ.get("RDC_LEAST", "8000"))
os.makedirs(OUT_DIR, exist_ok=True)

TABLES = {
    "PrimitiveInfosSRVs": ("prims", 144),
    "MeshInfosSRVs": ("meshes", 112),
    "CurrentMeshMipIndicesSRVs": ("mips", 4),
}


def ok(result):
    return getattr(result, "code", result) == rd.ResultCode.Succeeded


def dispatches(actions, found):
    for a in actions:
        if a.flags & rd.ActionFlags.Dispatch:
            found.append(a)
        dispatches(a.children, found)
    return found


def main():
    cap = rd.OpenCaptureFile()
    if not ok(cap.OpenFile(CAPTURE, "", None)):
        raise RuntimeError("OpenFile failed")
    status, controller = cap.OpenCapture(rd.ReplayOptions(), None)
    if not ok(status):
        raise RuntimeError("OpenCapture failed: %s" % status)
    stage = rd.ShaderStage.Compute
    groups, seen = [], set()
    for action in dispatches(controller.GetRootActions(), []):
        controller.SetFrameEvent(action.eventId, False)
        pipe = controller.GetPipelineState()
        refl = pipe.GetShaderReflection(stage)
        if refl is None:
            continue
        names = [r.name for r in refl.readOnlyResources]
        if "NumCulledControlPointsSRV" not in names:
            continue
        bound = {}
        for used in pipe.GetReadOnlyResources(stage, True):
            index = used.access.index
            if 0 <= index < len(names):
                element = int(getattr(used.access, "arrayElement", 0))
                bound.setdefault(names[index], {})[element] = used.descriptor
        blocks = {}
        for slot, block in enumerate(refl.constantBlocks):
            desc = pipe.GetConstantBlock(stage, slot, 0).descriptor
            size = min(int(desc.byteSize), 8192) or 8192
            blocks[block.name] = bytes(controller.GetBufferData(desc.resource, desc.byteOffset, size))
        origins = blocks.get("MassiveEnvironmentCullingGroups", b"")
        view = blocks.get("View", b"")
        for element, desc in sorted(bound.get("ControlPointsSRVs", {}).items()):
            rid = int(desc.resource)
            if rid in seen:
                continue
            seen.add(rid)
            rec = {"eid": action.eventId, "element": element, "id": rid, "control_points": int(desc.byteSize) // 32}
            if len(origins) >= 4096 + 16 * element + 16:
                rec["origin"] = struct.unpack_from("<4f", origins, 4096 + 16 * element)
            rec["environment_origin"] = struct.unpack_from("<4f", blocks["$Globals"], 0)
            rec["screen_size"] = struct.unpack_from("<4f", blocks["$Globals"], 128)
            if len(view) >= 1264:
                rec["camera"] = struct.unpack_from("<3f", view, 1200)
                rec["pre_view"] = struct.unpack_from("<3f", view, 1248)
            big = rec["control_points"] >= LEAST
            if big:
                with open(os.path.join(OUT_DIR, "%d_cps.bin" % rid), "wb") as f:
                    f.write(bytes(controller.GetBufferData(desc.resource, desc.byteOffset, desc.byteSize)))
            for name, (short, stride) in TABLES.items():
                table = bound.get(name, {}).get(element)
                rec[short] = int(table.byteSize) // stride if table is not None else -1
                if big and table is not None:
                    with open(os.path.join(OUT_DIR, "%d_%s.bin" % (rid, short)), "wb") as f:
                        f.write(bytes(controller.GetBufferData(table.resource, table.byteOffset, table.byteSize)))
            groups.append(rec)
    with open(os.path.join(OUT_DIR, "groups.json"), "w") as f:
        json.dump(groups, f, indent=1)
    controller.Shutdown()
    cap.Shutdown()


try:
    main()
except Exception:
    with open(os.path.join(OUT_DIR, "error.txt"), "w") as f:
        f.write(traceback.format_exc())
os._exit(0)
