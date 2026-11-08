"""Which elements of the environment's bindless arrays hold valid buffers at a mesh dispatch (RenderDoc capture).

Run inside RenderDoc's embedded Python (..\\FF7RebirthMods\\tools\\rdc.sh tools/rdc_array_extent.py) with:
  RDC_FILE, RDC_OUT (a text file), RDC_EIDS (comma-separated mesh dispatch events)
For each event and each SRV array of the mesh shader (ControlPointsSRVs, MeshletsSRVs, PositionsSRVs, ...), lists
every element RenderDoc reports in the bound range (not only the ones the dispatch read) with its resource and size,
so a pass of ours knows how far it may index without touching an empty or stale descriptor.
"""
import os
import traceback

import renderdoc as rd

OUT = open(os.environ["RDC_OUT"], "w", encoding="utf-8")
EIDS = [int(x) for x in os.environ["RDC_EIDS"].split(",") if x.strip()]
ARRAYS = ("ControlPointsSRVs", "MeshletsSRVs", "PositionsSRVs", "UniqueVertexIndicesSRVs", "PrimitiveIndicesSRVs")


def log(text):
    OUT.write(text + "\n")
    OUT.flush()


def main():
    cap = rd.OpenCaptureFile()
    cap.OpenFile(os.environ["RDC_FILE"], "", None)
    result, controller = cap.OpenCapture(rd.ReplayOptions(), None)
    buffers = {int(b.resourceId): b for b in controller.GetBuffers()}
    for eid in EIDS:
        controller.SetFrameEvent(eid, True)
        pipe = controller.GetPipelineState()
        refl = pipe.GetShaderReflection(rd.ShaderStage.Mesh)
        log(f"== event {eid}")
        for only_used in (True, False):
            accesses = pipe.GetReadOnlyResources(rd.ShaderStage.Mesh, only_used)
            by_name = {}
            for used in accesses:
                idx = used.access.index
                name = refl.readOnlyResources[idx].name if 0 <= idx < len(refl.readOnlyResources) else f"#{idx}"
                if name not in ARRAYS:
                    continue
                element = getattr(used.access, "arrayElement", 0)
                rid = used.descriptor.resource
                size = buffers[int(rid)].length if int(rid) in buffers else 0
                by_name.setdefault(name, []).append((element, int(rid), size))
            label = "used by the dispatch" if only_used else "all elements RenderDoc reports"
            for name in ARRAYS:
                items = sorted(by_name.get(name, []))
                valid = [e for e, rid, size in items if rid != 0]
                log(f"  {label}: {name}: {len(items)} elements, valid {len(valid)}: "
                    + ", ".join(f"{e}:{size // 1024}K" if rid else f"{e}:null" for e, rid, size in items[:64]))
    controller.Shutdown()
    cap.Shutdown()


try:
    main()
except Exception:
    log("FATAL " + traceback.format_exc())
finally:
    OUT.close()
    os._exit(0)
