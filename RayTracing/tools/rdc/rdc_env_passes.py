"""Every environment pass shader in a capture with its declarations: the culling chain's compute passes and the mesh
passes that draw the batches, recognized by the resource names src/capture/game_passes.cpp keys on (RenderDoc's embedded
Python). Written for session 31 (2026-11-21): the add-on met LOD pass pipelines with the LOD pass's signature but
without RearrangedIndirectDispatchInstanceCountSRV, and the groups they process never reached our scene.

Run with ..\\tools\\rdc.sh tools/rdc_env_passes.py and:
  RDC_FILE    path to the .rdc capture
  RDC_OUT     output directory (created)
One entry per shader (by its resource id), at its first use:
  e<eid>_<stage>.bin   the shader's container (DXIL)
  e<eid>_<stage>.txt   RenderDoc's disassembly
passes.txt: per shader its first event, the uses, whether they are indirect, the kind the names suggest, every use's
event, then every
declared resource (name, register, space, array size or 0 for unbounded, read-only or read-write) and constant
buffer (name, register, its variables with byte offsets).
"""
import os
import traceback
from typing import Any

import renderdoc as rd

CAPTURE = os.environ["RDC_FILE"]
OUT_DIR = os.environ["RDC_OUT"]
os.makedirs(OUT_DIR, exist_ok=True)

# A name only that kind declares (src/capture/game_passes.cpp's signatures; the mesh passes by BatchedMeshletsOffset0).
SIGNATURES = [("culling", "NumCulledControlPointsSRV"), ("LOD", "MeshletLODHierarchyNodesSRVs"),
              ("meshlet", "MeshletGroupIndicesSRVs"), ("mesh pass", "BatchedMeshletsOffset0")]
# Any environment array: a shader that declares one but no signature is listed as "other".
ENVIRONMENT = ("ControlPointsSRVs", "MeshletLODGroupsSRVs", "MeshletsSRVs", "BatchedNodesSRV", "BatchedMeshletsSRV")


def ok(result):
    return getattr(result, "code", result) == rd.ResultCode.Succeeded


def actions(controller):
    out = []

    def walk(list_):
        for a in list_:
            if a.flags & (rd.ActionFlags.Dispatch | rd.ActionFlags.MeshDispatch):
                out.append(a)
            walk(a.children)

    walk(controller.GetRootActions())
    return out


def describe(refl):
    lines = []
    for kind, resources in (("ro", refl.readOnlyResources), ("rw", refl.readWriteResources)):
        for r in resources:
            lines.append("  %s %s t/u%d space%d array %d" % (kind, r.name, r.fixedBindNumber, r.fixedBindSetOrSpace,
                                                             r.bindArraySize if r.bindArraySize != 0xFFFFFFFF else 0))
    for c in refl.constantBlocks:
        variables = ", ".join("%s +%d" % (v.name, v.byteOffset) for v in c.variables)
        lines.append("  cb %s b%d space%d: %s" % (c.name, c.fixedBindNumber, c.fixedBindSetOrSpace, variables))
    return lines


def main():
    cap = rd.OpenCaptureFile()
    if not ok(cap.OpenFile(CAPTURE, "", None)):
        raise RuntimeError("OpenFile failed")
    status, controller = cap.OpenCapture(rd.ReplayOptions(), None)
    if not ok(status):
        raise RuntimeError("OpenCapture failed")
    shaders: dict[str, dict[str, Any]] = {}
    for a in actions(controller):
        controller.SetFrameEvent(a.eventId, False)
        pipe = controller.GetPipelineState()
        mesh = bool(a.flags & rd.ActionFlags.MeshDispatch)
        stage = rd.ShaderStage.Mesh if mesh else rd.ShaderStage.Compute
        refl = pipe.GetShaderReflection(stage)
        if refl is None:
            continue
        names = {r.name for r in refl.readOnlyResources} | {r.name for r in refl.readWriteResources}
        kind = next((k for k, s in SIGNATURES if s in names), None)
        if kind is None and not any(n in names for n in ENVIRONMENT):
            continue
        key = str(refl.resourceId)
        s: dict[str, Any] | None = shaders.get(key)
        if s is None:
            s = {"eid": a.eventId, "kind": kind or "other", "stage": "ms" if mesh else "cs",
                 "uses": 0, "indirect": 0, "lines": describe(refl), "names": names, "eids": []}
            shaders[key] = s
            prefix = os.path.join(OUT_DIR, "e%d_%s" % (a.eventId, s["stage"]))
            open(prefix + ".bin", "wb").write(bytes(refl.rawBytes))
            targets = controller.GetDisassemblyTargets(True)
            text = controller.DisassembleShader(pipe.GetComputePipelineObject() if not mesh else
                                                pipe.GetGraphicsPipelineObject(), refl, targets[0])
            open(prefix + ".txt", "w", encoding="utf-8").write(text)
        s["uses"] += 1
        s["eids"].append(a.eventId)
        s["indirect"] += 1 if a.flags & rd.ActionFlags.Indirect else 0
    with open(os.path.join(OUT_DIR, "passes.txt"), "w") as f:
        for s in sorted(shaders.values(), key=lambda s: s["eid"]):
            f.write("e%d %s %s: %d uses, %d indirect\n" % (s["eid"], s["stage"], s["kind"], s["uses"], s["indirect"]))
            f.write("  events %s\n" % " ".join(str(e) for e in s["eids"]))
            f.write("\n".join(s["lines"]) + "\n")
    controller.Shutdown()
    cap.Shutdown()


try:
    main()
except Exception:
    open(os.path.join(OUT_DIR, "error.txt"), "w").write(traceback.format_exc())
os._exit(0)
