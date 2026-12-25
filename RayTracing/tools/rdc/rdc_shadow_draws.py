"""The sun's shadow depth draws against the base pass's character and prop draws (stage 2 build 3, casters out of
view): per indexed skinned or GPU scene draw, what our passes would take from it (RenderDoc's embedded Python).

Run with ..\\tools\\rdc.sh tools/rdc_shadow_draws.py and:
  RDC_FILE    path to the .rdc capture
  RDC_OUT     output directory (created)
  RDC_RANGES  optional: comma-separated event ranges first-last (Kalm: the cascades 8912-11031, the base pass
              12323-13958); every indexed draw when not set
Writes draws.json: per draw its event, vertex shader, pixel shader (0: none), viewport, colour targets bound (the base pass: four or more),
counts, the vertex shader's constant buffers (name:
resource, offset, size) and read-only resources (name: resource, offset, size), its vertex inputs (name, slot,
format, offset) and the vertex buffers bound (resource, offset, stride, size), the index buffer; read from the
buffers: the View's PreViewTranslation (+1248) and StateFrameIndex (+2800), the Primitive's LocalToWorld (skinned),
ShadowDepthPass's first 64 bytes, a GPU scene draw's primitive IDs (ATTRIBUTE13 in the base pass, a per-instance
R32_UINT in the shadow passes).
"""

import json
import os
import struct
import traceback

import renderdoc as rd

CAPTURE = os.environ["RDC_FILE"]
OUT_DIR = os.environ["RDC_OUT"]
RANGES = [tuple(int(x) for x in r.split("-")) for r in os.environ.get("RDC_RANGES", "").split(",") if r.strip()]
os.makedirs(OUT_DIR, exist_ok=True)


def ok(result):
    return getattr(result, "code", result) == rd.ResultCode.Succeeded


def all_actions(actions, out):
    for a in actions:
        out.append(a)
        all_actions(a.children, out)
    return out


def in_ranges(eid):
    return not RANGES or any(first <= eid <= last for first, last in RANGES)


def floats(controller, resource, offset, count):
    return list(struct.unpack("%df" % count, bytes(controller.GetBufferData(resource, offset, 4 * count))))


def describe(controller, a):
    pipe = controller.GetPipelineState()
    refl = pipe.GetShaderReflection(rd.ShaderStage.Vertex)
    if refl is None:
        return None
    srvs, srv_ids = {}, {}
    for used in pipe.GetReadOnlyResources(rd.ShaderStage.Vertex, True):
        idx = used.access.index
        if 0 <= idx < len(refl.readOnlyResources):
            d = used.descriptor
            name = refl.readOnlyResources[idx].name
            srvs[name] = {"resource": int(d.resource), "offset": int(d.byteOffset), "size": int(d.byteSize)}
            srv_ids[name] = d.resource
    if "BoneMatrices" not in srvs and "View_PrimitiveSceneData" not in srvs:
        return None
    cbs, cb_ids = {}, {}
    for slot, block in enumerate(refl.constantBlocks):
        try:
            d = pipe.GetConstantBlock(rd.ShaderStage.Vertex, slot, 0).descriptor
        except Exception:
            continue
        cbs[block.name] = {"resource": int(d.resource), "offset": int(d.byteOffset), "size": int(d.byteSize)}
        cb_ids[block.name] = d.resource
    v = pipe.GetViewport(0)
    targets = sum(1 for t in pipe.GetOutputTargets() if t.resource != rd.ResourceId.Null())
    record = {
        "eid": a.eventId,
        "vs": int(refl.resourceId),
        "ps": int(pipe.GetShader(rd.ShaderStage.Pixel)),
        "viewport": [v.x, v.y, v.width, v.height],
        "targets": targets,
        "instances": int(a.numInstances),
        "indices": int(a.numIndices),
        "indexOffset": int(a.indexOffset),
        "baseVertex": int(a.baseVertex),
        "instanceOffset": int(getattr(a, "instanceOffset", 0)),
        "cbs": cbs,
        "srvs": srvs,
    }
    if "View" in cbs:
        r, o = cb_ids["View"], cbs["View"]["offset"]
        record["preViewTranslation"] = floats(controller, r, o + 1248, 3)
        record["stateFrameIndex"] = struct.unpack("I", bytes(controller.GetBufferData(r, o + 2800, 4)))[0]
    if "Primitive" in cbs:
        record["localToWorld"] = floats(controller, cb_ids["Primitive"], cbs["Primitive"]["offset"], 16)
    if "ShadowDepthPass" in cbs:
        record["shadowDepthPass"] = floats(controller, cb_ids["ShadowDepthPass"], cbs["ShadowDepthPass"]["offset"], 16)
    inputs = [
        {
            "name": i.name,
            "slot": int(i.vertexBuffer),
            "format": i.format.Name(),
            "offset": int(i.byteOffset),
            "perInstance": bool(i.perInstance),
        }
        for i in pipe.GetVertexInputs()
    ]
    record["inputs"] = inputs
    vbs = pipe.GetVBuffers()
    record["vbs"] = [
        {
            "resource": int(b.resourceId),
            "offset": int(b.byteOffset),
            "stride": int(b.byteStride),
            "size": int(b.byteSize),
        }
        for b in vbs
    ]
    ib = pipe.GetIBuffer()
    record["ib"] = {"resource": int(ib.resourceId), "offset": int(ib.byteOffset), "stride": int(ib.byteStride)}
    # The primitive IDs: ATTRIBUTE13 in the base pass, a per-instance R32_UINT (ATTRIBUTE1) in the shadow passes.
    ids_in = next((i for i in inputs if i["name"] == "ATTRIBUTE13"), None) or next(
        (i for i in inputs if i["perInstance"] and i["format"] == "R32_UINT"), None
    )
    if ids_in is not None:
        record["idsInput"] = ids_in["name"]
    if ids_in is not None and "View_PrimitiveSceneData" in srvs and ids_in["slot"] < len(vbs):
        b = vbs[ids_in["slot"]]
        stride = int(b.byteStride)
        n = max(record["instances"], 1)
        first = int(b.byteOffset) + record["instanceOffset"] * stride + ids_in["offset"]
        raw = bytes(controller.GetBufferData(b.resourceId, first, (n - 1) * stride + 4))
        record["primitiveIds"] = [struct.unpack_from("I", raw, k * stride)[0] for k in range(n)]
    return record


def main():
    cap = rd.OpenCaptureFile()
    if not ok(cap.OpenFile(CAPTURE, "", None)):
        raise RuntimeError("OpenFile failed")
    status, controller = cap.OpenCapture(rd.ReplayOptions(), None)
    if not ok(status):
        raise RuntimeError("OpenCapture failed")
    actions = [
        a
        for a in all_actions(controller.GetRootActions(), [])
        if in_ranges(a.eventId)
        and (a.flags & rd.ActionFlags.Drawcall)
        and (a.flags & rd.ActionFlags.Indexed)
        and not (a.flags & rd.ActionFlags.MeshDispatch)
    ]
    draws = []
    for a in actions:
        controller.SetFrameEvent(a.eventId, True)
        record = describe(controller, a)
        if record is not None:
            draws.append(record)
    with open(os.path.join(OUT_DIR, "draws.json"), "w") as f:
        json.dump(draws, f, indent=1)
    controller.Shutdown()
    cap.Shutdown()


try:
    main()
except Exception:
    open(os.path.join(OUT_DIR, "error.txt"), "w").write(traceback.format_exc())
os._exit(0)
