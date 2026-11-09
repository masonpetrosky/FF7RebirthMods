"""Census of a capture's vertex-shader draws in an event range (RenderDoc's embedded Python): per DrawIndexedInstanced
its kind (skinned: binds BoneMatrices; GPU scene: binds View_PrimitiveSceneData with a per-instance primitive ID
stream; other), its geometry (vertex buffer 0 = positions, index buffer, counts, offsets), the buffers it reads its
placement from, and the Direct3D 12 state of each of those buffers at the draw. The first draw of each kind also gets
its root signature and root arguments, to see where the add-on finds them.

Run with ..\\FF7RebirthMods\\tools\\rdc.sh tools/rdc_draw_census.py and:
  RDC_FILE   path to the .rdc capture
  RDC_OUT    output directory (created)
  RDC_FIRST, RDC_LAST   the event range (e.g. Kalm's base pass draws 12323-13958)
Writes draw_census.json (one record per draw) and draw_census.txt (the summary).
"""
import json
import os
import traceback
from collections import Counter, defaultdict

import renderdoc as rd

CAPTURE = os.environ["RDC_FILE"]
OUT_DIR = os.environ["RDC_OUT"]
FIRST = int(os.environ["RDC_FIRST"])
LAST = int(os.environ["RDC_LAST"])
os.makedirs(OUT_DIR, exist_ok=True)


def ok(result):
    return getattr(result, "code", result) == rd.ResultCode.Succeeded


def all_actions(actions, out):
    for a in actions:
        out.append(a)
        all_actions(a.children, out)
    return out


def fields(obj, depth=0):
    if depth > 3:
        return str(obj)
    if isinstance(obj, (int, float, bool, str)) or obj is None:
        return obj
    if isinstance(obj, (list, tuple)):
        return [fields(x, depth + 1) for x in obj][:64]
    out = {}
    for name in dir(obj):
        if name.startswith("_"):
            continue
        try:
            value = getattr(obj, name)
        except Exception:
            continue
        if callable(value):
            continue
        out[name] = fields(value, depth + 1)
    return out


def main():
    cap = rd.OpenCaptureFile()
    if not ok(cap.OpenFile(CAPTURE, "", None)):
        raise RuntimeError("OpenFile failed")
    status, controller = cap.OpenCapture(rd.ReplayOptions(), None)
    if not ok(status):
        raise RuntimeError("OpenCapture failed")
    buffers = {int(b.resourceId): b for b in controller.GetBuffers()}
    sfile = controller.GetStructuredFile()
    actions = [a for a in all_actions(controller.GetRootActions(), [])
               if FIRST <= a.eventId <= LAST and (a.flags & rd.ActionFlags.Drawcall)
               and (a.flags & rd.ActionFlags.Indexed) and not (a.flags & rd.ActionFlags.MeshDispatch)]
    records = []
    first_of_kind = {}
    for a in actions:
        controller.SetFrameEvent(a.eventId, True)
        pipe = controller.GetPipelineState()
        d3d12 = controller.GetD3D12PipelineState()
        states = {int(e.resourceId): "|".join(str(s.name) for s in e.states) for e in d3d12.resourceStates}
        refl = pipe.GetShaderReflection(rd.ShaderStage.Vertex)
        srvs = {}
        if refl is not None:
            for used in pipe.GetReadOnlyResources(rd.ShaderStage.Vertex, True):
                idx = used.access.index
                name = refl.readOnlyResources[idx].name if 0 <= idx < len(refl.readOnlyResources) else "#%d" % idx
                d = used.descriptor
                srvs[name] = {"resource": int(d.resource), "byteOffset": int(getattr(d, "byteOffset", 0)),
                              "byteSize": int(getattr(d, "byteSize", 0)), "format": d.format.Name(),
                              "state": states.get(int(d.resource), "?")}
        cbs = {}
        if refl is not None:
            for slot, block in enumerate(refl.constantBlocks):
                try:
                    d = pipe.GetConstantBlock(rd.ShaderStage.Vertex, slot, 0).descriptor
                    cbs[block.name] = {"slot": slot, "resource": int(d.resource), "byteOffset": int(d.byteOffset),
                                       "byteSize": int(d.byteSize), "state": states.get(int(d.resource), "?")}
                except Exception:
                    pass
        inputs = [{"name": i.name, "slot": int(i.vertexBuffer), "byteOffset": int(i.byteOffset),
                   "format": i.format.Name(), "perInstance": bool(i.perInstance), "used": bool(i.used)}
                  for i in pipe.GetVertexInputs()]
        vbs = []
        for slot, vb in enumerate(pipe.GetVBuffers()):
            rid = int(vb.resourceId)
            vbs.append({"slot": slot, "resource": rid, "byteOffset": int(vb.byteOffset),
                        "byteStride": int(vb.byteStride), "byteSize": int(vb.byteSize),
                        "bufferBytes": int(buffers[rid].length) if rid in buffers else 0,
                        "state": states.get(rid, "?")})
        ib = pipe.GetIBuffer()
        rid = int(ib.resourceId)
        kind = ("skinned" if "BoneMatrices" in srvs else
                "gpuscene" if "View_PrimitiveSceneData" in srvs and any(i["perInstance"] for i in inputs) else "other")
        record = {"eid": a.eventId, "kind": kind, "name": a.GetName(sfile), "numIndices": int(a.numIndices),
                  "numInstances": int(a.numInstances), "indexOffset": int(a.indexOffset),
                  "baseVertex": int(a.baseVertex), "instanceOffset": int(getattr(a, "instanceOffset", 0)),
                  "vs": int(pipe.GetShader(rd.ShaderStage.Vertex)),
                  "inputs": inputs, "vbs": vbs,
                  "ib": {"resource": rid, "byteOffset": int(ib.byteOffset), "byteStride": int(ib.byteStride),
                         "byteSize": int(ib.byteSize), "state": states.get(rid, "?")},
                  "srvs": srvs, "cbs": cbs}
        if kind not in first_of_kind:
            first_of_kind[kind] = a.eventId
            record["rootSignature"] = str(getattr(d3d12, "rootSignatureResourceId", "?"))
            try:
                record["rootElements"] = fields(d3d12.rootElements)
            except Exception as exc:
                record["rootElements"] = "unavailable: %s" % exc
        records.append(record)

    with open(os.path.join(OUT_DIR, "draw_census.json"), "w", encoding="utf-8") as f:
        json.dump(records, f, indent=1, default=str)

    lines = ["%d indexed vertex-shader draws in events %d-%d" % (len(records), FIRST, LAST)]
    by_kind = defaultdict(list)
    for r in records:
        by_kind[r["kind"]].append(r)
    for kind, rs in sorted(by_kind.items()):
        triangles = sum(r["numIndices"] // 3 * r["numInstances"] for r in rs)
        meshes = {(r["vbs"][0]["resource"] if r["vbs"] else -1, r["ib"]["resource"], r["indexOffset"],
                   r["numIndices"], r["baseVertex"]) for r in rs}
        lines.append("")
        lines.append("%s: %d draws, %d distinct sections (vertex buffer 0, index buffer, range), %d triangles drawn, "
                     "instances %s, vertex shaders %d" % (
                         kind, len(rs), len(meshes), triangles,
                         dict(Counter(r["numInstances"] for r in rs).most_common(6)), len({r["vs"] for r in rs})))
        lines.append("  position formats: %s" % dict(Counter(
            next((i["format"] for i in r["inputs"] if i["name"] == "ATTRIBUTE0"), "none") for r in rs)))
        lines.append("  index sizes: %s" % dict(Counter(r["ib"]["byteStride"] for r in rs)))
        lines.append("  vertex buffer 0 states: %s" % dict(Counter(r["vbs"][0]["state"] if r["vbs"] else "-" for r in rs)))
        lines.append("  index buffer states: %s" % dict(Counter(r["ib"]["state"] for r in rs)))
        for role in ("BoneMatrices", "View_PrimitiveSceneData"):
            seen = [r["srvs"][role] for r in rs if role in r["srvs"]]
            if seen:
                lines.append("  %s: buffers %s, states %s, views %s" % (
                    role, sorted({s["resource"] for s in seen}), dict(Counter(s["state"] for s in seen)),
                    dict(Counter((s["byteSize"], s["format"]) for s in seen).most_common(4))))
        for role in ("Primitive", "View"):
            seen = [r["cbs"][role] for r in rs if role in r["cbs"]]
            if seen:
                lines.append("  cbuffer %s: slot %s, buffers %s, states %s" % (
                    role, sorted({s["slot"] for s in seen}), sorted({s["resource"] for s in seen})[:6],
                    dict(Counter(s["state"] for s in seen))))
        streams = Counter()
        for r in rs:
            for i in r["inputs"]:
                if i["used"]:
                    streams[(i["name"], i["slot"], i["format"], i["perInstance"])] += 1
        lines.append("  inputs used: %s" % ", ".join("%s slot %d %s%s x%d" % (n, s, f, " per instance" if p else "", c)
                                                    for (n, s, f, p), c in sorted(streams.items())))
        lines.append("  instance streams' states: %s" % dict(Counter(
            vb["state"] for r in rs for vb in r["vbs"]
            if any(i["perInstance"] and i["slot"] == vb["slot"] and i["used"] for i in r["inputs"]))))
    with open(os.path.join(OUT_DIR, "draw_census.txt"), "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
    controller.Shutdown()
    cap.Shutdown()


try:
    main()
except Exception:
    with open(os.path.join(OUT_DIR, "draw_census.error.txt"), "w") as f:
        f.write(traceback.format_exc())
os._exit(0)
