"""Dump everything about chosen mesh-shader dispatches (and other actions) of a RenderDoc capture of the game.

Run inside RenderDoc's embedded Python (..\\FF7RebirthMods\\tools\\rdc.sh tools/rdc_meshdispatch.py) with:
  RDC_FILE     path to the .rdc capture
  RDC_OUT      output directory (created)
  RDC_EIDS     comma-separated event IDs
  RDC_SAVEBUF  optional: save every bound buffer up to this many bytes (raw, buf<id>_<offset>.bin)
  RDC_MSOUT    optional: "1" to save the mesh or vertex shader's output (RenderDoc's post-transform data), raw + layout
For each event writes eid_<n>/state.txt (action, stages, bindings with reflection names, constant buffer values,
root signature elements, render targets) and per stage shader_<stage>.txt (disassembly) + shader_<stage>.bin
(the container the game passed), then exits the RenderDoc process.
"""
import json
import os
import traceback

import renderdoc as rd

CAPTURE = os.environ["RDC_FILE"]
OUT_DIR = os.environ["RDC_OUT"]
EIDS = [int(x) for x in os.environ["RDC_EIDS"].split(",") if x.strip()]
SAVE_BUF = int(os.environ.get("RDC_SAVEBUF", "0") or 0)
MS_OUT = os.environ.get("RDC_MSOUT") == "1"
os.makedirs(OUT_DIR, exist_ok=True)
LOG = open(os.path.join(OUT_DIR, "meshdispatch.log"), "a", encoding="utf-8")


def log(*parts):
    LOG.write(" ".join(str(p) for p in parts) + "\n")
    LOG.flush()


def ok(result):
    return getattr(result, "code", result) == rd.ResultCode.Succeeded


def fmt_var(var, indent=0):
    pad = "  " * indent
    if var.members:
        lines = ["%s%s:" % (pad, var.name)]
        for member in var.members:
            lines.extend(fmt_var(member, indent + 1))
        return lines
    rows, cols = max(var.rows, 1), max(var.columns, 1)
    count = rows * cols
    if var.type in (rd.VarType.Float, rd.VarType.Half, rd.VarType.Double):
        values = list(var.value.f32v[:count])
        text = ", ".join("%.6g" % v for v in values)
    elif var.type in (rd.VarType.SInt, rd.VarType.SShort, rd.VarType.SByte, rd.VarType.SLong):
        text = ", ".join(str(v) for v in var.value.s32v[:count])
    else:
        text = ", ".join("0x%x" % v for v in var.value.u32v[:count])
    return ["%s%s = %s" % (pad, var.name, text)]


def obj_fields(obj, depth=0):
    """Plain fields of a RenderDoc struct, for the root signature dump."""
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
        if isinstance(value, (int, float, str, bool)):
            out[name] = value
        elif depth < 2 and hasattr(value, "__iter__") and not isinstance(value, (bytes, bytearray)):
            try:
                out[name] = [obj_fields(v, depth + 1) if not isinstance(v, (int, float, str, bool)) else v
                             for v in list(value)[:64]]
            except Exception:
                out[name] = str(value)
        else:
            out[name] = str(value)
    return out


def all_actions(actions, by_eid):
    for a in actions:
        by_eid[a.eventId] = a
        all_actions(a.children, by_eid)
    return by_eid


def inspect(controller, eid, textures, buffers, names, targets, actions):
    out = os.path.join(OUT_DIR, "eid_%d" % eid)
    os.makedirs(out, exist_ok=True)
    controller.SetFrameEvent(eid, True)
    pipe = controller.GetPipelineState()
    action = actions.get(eid)
    lines = ["event %d" % eid]
    if action is not None:
        lines.append("action '%s' flags=%s" % (action.GetName(controller.GetStructuredFile()), action.flags))
        for field in ("numIndices", "numInstances", "dispatchDimension", "dispatchThreadsDimension", "drawIndex"):
            try:
                lines.append("  %s = %s" % (field, getattr(action, field)))
            except Exception:
                pass
    flags = action.flags if action is not None else 0
    if flags & rd.ActionFlags.MeshDispatch:
        stages = [rd.ShaderStage.Task, rd.ShaderStage.Mesh, rd.ShaderStage.Pixel]
        pipeline_obj = pipe.GetGraphicsPipelineObject()
    elif flags & rd.ActionFlags.Dispatch:
        stages = [rd.ShaderStage.Compute]
        pipeline_obj = pipe.GetComputePipelineObject()
    else:
        stages = [rd.ShaderStage.Vertex, rd.ShaderStage.Pixel]
        pipeline_obj = pipe.GetGraphicsPipelineObject()

    def describe(rid):
        key = int(rid)
        tex = textures.get(key)
        if tex is not None:
            return "tex%d %dx%d %s mips=%d '%s'" % (key, tex.width, tex.height, tex.format.Name(), tex.mips,
                                                    names.get(key, ""))
        buf = buffers.get(key)
        if buf is not None:
            return "buf%d %d bytes '%s'" % (key, buf.length, names.get(key, ""))
        return "res%d '%s'" % (key, names.get(key, ""))

    saved = set()
    bindings = []  # machine-readable: every used SRV/UAV/CBV with its array slot and saved file
    for stage in stages:
        shader = pipe.GetShader(stage)
        if shader == rd.ResourceId.Null():
            lines.append("")
            lines.append("== %s: none" % stage)
            continue
        refl = pipe.GetShaderReflection(stage)
        entry = pipe.GetShaderEntryPoint(stage)
        stage_name = str(stage).split(".")[-1]
        lines.append("")
        lines.append("== %s shader%d entry=%s" % (stage_name, int(shader), entry))
        if refl is not None:
            with open(os.path.join(out, "shader_%s.bin" % stage_name), "wb") as f:
                f.write(bytes(refl.rawBytes))
            for sig_name, sig in (("input", refl.inputSignature), ("output", refl.outputSignature)):
                for p in sig:
                    lines.append("  %s %s%d reg%d comps=%d type=%s %s" % (
                        sig_name, p.semanticName, p.semanticIndex, p.regIndex, p.compCount, p.varType,
                        "per-primitive" if getattr(p, "perPrimitiveRate", False) else ""))
        for title, used_list, refl_list in (
                ("SRV", pipe.GetReadOnlyResources(stage, True), refl.readOnlyResources if refl else []),
                ("UAV", pipe.GetReadWriteResources(stage, True), refl.readWriteResources if refl else [])):
            for used in used_list:
                idx = used.access.index
                label = refl_list[idx].name if 0 <= idx < len(refl_list) else "#%d" % idx
                desc = used.descriptor
                rid = desc.resource
                element = getattr(used.access, "arrayElement", 0)
                lines.append("  %s %-32s [%d] %s  view=%s offset=%s size=%s stride=%s" % (
                    title, label, element, describe(rid), desc.format.Name(), getattr(desc, "byteOffset", "?"),
                    getattr(desc, "byteSize", "?"), getattr(desc, "elementByteSize", "?")))
                key = int(rid)
                record = {"stage": stage_name, "kind": title, "name": label, "element": element, "resource": key,
                          "byteOffset": getattr(desc, "byteOffset", 0), "byteSize": getattr(desc, "byteSize", 0),
                          "format": desc.format.Name()}
                if SAVE_BUF and key in buffers:
                    record["file"] = "buf%d.bin" % key
                    if key not in saved:
                        saved.add(key)
                        length = min(buffers[key].length, SAVE_BUF)
                        data = controller.GetBufferData(rid, 0, length)
                        with open(os.path.join(out, "buf%d.bin" % key), "wb") as f:
                            f.write(bytes(data))
                bindings.append(record)
        if refl is not None:
            for slot, block in enumerate(refl.constantBlocks):
                try:
                    used = pipe.GetConstantBlock(stage, slot, 0)
                    desc = used.descriptor
                    variables = controller.GetCBufferVariableContents(
                        pipeline_obj, shader, stage, entry, slot, desc.resource, desc.byteOffset, desc.byteSize)
                    lines.append("  CBV %s (slot %d, %s +%d, %d bytes)" % (
                        block.name, slot, describe(desc.resource), desc.byteOffset, desc.byteSize))
                    for var in variables:
                        lines.extend(fmt_var(var, 2))
                    # the raw bytes too (the text above rounds to 6 digits); only what the block declares
                    size = min(int(desc.byteSize), 65536)
                    raw = controller.GetBufferData(desc.resource, desc.byteOffset, size)
                    cb_file = "cb_%s_%s.bin" % (stage_name, block.name.strip("$"))
                    with open(os.path.join(out, cb_file), "wb") as f:
                        f.write(bytes(raw))
                    bindings.append({"stage": stage_name, "kind": "CBV", "name": block.name, "slot": slot,
                                     "resource": int(desc.resource), "byteOffset": int(desc.byteOffset),
                                     "byteSize": int(desc.byteSize), "file": cb_file})
                except Exception as exc:
                    lines.append("  CBV %s (slot %d) failed: %s" % (block.name, slot, exc))
        for target in targets[:1]:
            try:
                text = controller.DisassembleShader(pipeline_obj, refl, target)
                with open(os.path.join(out, "shader_%s.txt" % stage_name), "w", encoding="utf-8") as f:
                    f.write(text)
            except Exception as exc:
                lines.append("  disassembly failed: %s" % exc)
    if not (flags & rd.ActionFlags.Dispatch):
        for i, desc in enumerate(pipe.GetOutputTargets()):
            if desc.resource != rd.ResourceId.Null():
                lines.append("  RT%d %s view=%s" % (i, describe(desc.resource), desc.format.Name()))
        depth = pipe.GetDepthTarget()
        if depth.resource != rd.ResourceId.Null():
            lines.append("  DSV %s view=%s" % (describe(depth.resource), depth.format.Name()))
    if not (flags & (rd.ActionFlags.Dispatch | rd.ActionFlags.MeshDispatch)):
        # the input assembler: layout, vertex buffers, index buffer and the draw's offsets (ia.json + raw data)
        ia = {"indexOffset": int(getattr(action, "indexOffset", 0)), "baseVertex": int(getattr(action, "baseVertex", 0)),
              "vertexOffset": int(getattr(action, "vertexOffset", 0)), "numIndices": int(action.numIndices),
              "inputs": [], "vbuffers": [], "ibuffer": None}
        for a in pipe.GetVertexInputs():
            ia["inputs"].append({"name": a.name, "slot": int(a.vertexBuffer), "byteOffset": int(a.byteOffset),
                                 "format": a.format.Name(), "perInstance": bool(a.perInstance), "used": bool(a.used)})
        for i, vb in enumerate(pipe.GetVBuffers()):
            entry = {"slot": i, "resource": int(vb.resourceId), "byteOffset": int(vb.byteOffset),
                     "byteStride": int(vb.byteStride), "byteSize": int(vb.byteSize)}
            if SAVE_BUF and vb.resourceId != rd.ResourceId.Null():
                size = min(int(vb.byteSize), SAVE_BUF)
                data = controller.GetBufferData(vb.resourceId, vb.byteOffset, size)
                entry["file"] = "vb%d.bin" % i
                with open(os.path.join(out, entry["file"]), "wb") as f:
                    f.write(bytes(data))
            ia["vbuffers"].append(entry)
        ib = pipe.GetIBuffer()
        if ib.resourceId != rd.ResourceId.Null():
            ia["ibuffer"] = {"resource": int(ib.resourceId), "byteOffset": int(ib.byteOffset),
                             "byteStride": int(ib.byteStride), "byteSize": int(ib.byteSize)}
            if SAVE_BUF:
                size = min(int(ib.byteSize), SAVE_BUF)
                data = controller.GetBufferData(ib.resourceId, ib.byteOffset, size)
                ia["ibuffer"]["file"] = "ib.bin"
                with open(os.path.join(out, "ib.bin"), "wb") as f:
                    f.write(bytes(data))
        with open(os.path.join(out, "ia.json"), "w", encoding="utf-8") as f:
            json.dump(ia, f, indent=1)
        lines.append("input assembler: %d inputs, %d vertex buffers, index buffer %s" % (
            len(ia["inputs"]), len(ia["vbuffers"]), "yes" if ia["ibuffer"] else "no"))
    try:
        d3d12 = controller.GetD3D12PipelineState()
        sig = {"rootSignatureResourceId": str(d3d12.rootSignatureResourceId),
               "rootElements": [obj_fields(e) for e in d3d12.rootElements]}
        with open(os.path.join(out, "rootsig.json"), "w", encoding="utf-8") as f:
            json.dump(sig, f, indent=1, default=str)
    except Exception as exc:
        lines.append("root signature dump failed: %s" % exc)
    if MS_OUT and not (flags & rd.ActionFlags.Dispatch):
        try:
            stage_out = rd.MeshDataStage.MeshOut if flags & rd.ActionFlags.MeshDispatch else rd.MeshDataStage.VSOut
            mesh = controller.GetPostVSData(0, 0, stage_out)
            info = obj_fields(mesh)
            info["meshletSizes"] = [[int(m.numIndices), int(m.numVertices)] for m in mesh.meshletSizes]
            with open(os.path.join(out, "msout.json"), "w", encoding="utf-8") as f:
                json.dump(info, f, indent=1, default=str)
            if mesh.vertexResourceId != rd.ResourceId.Null():
                data = controller.GetBufferData(mesh.vertexResourceId, mesh.vertexByteOffset, mesh.vertexByteSize)
                with open(os.path.join(out, "msout_vertices.bin"), "wb") as f:
                    f.write(bytes(data))
            if mesh.indexResourceId != rd.ResourceId.Null():
                data = controller.GetBufferData(mesh.indexResourceId, mesh.indexByteOffset, mesh.indexByteSize)
                with open(os.path.join(out, "msout_indices.bin"), "wb") as f:
                    f.write(bytes(data))
            lines.append("mesh output: status=%s vertices %d bytes stride %d, indices %d bytes" % (
                mesh.status, mesh.vertexByteSize, mesh.vertexByteStride, mesh.indexByteSize))
        except Exception as exc:
            lines.append("mesh output failed: %s" % exc)
    with open(os.path.join(out, "state.txt"), "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
    with open(os.path.join(out, "bindings.json"), "w", encoding="utf-8") as f:
        json.dump(bindings, f, indent=1)
    log("inspected", eid)


def main():
    cap = rd.OpenCaptureFile()
    if not ok(cap.OpenFile(CAPTURE, "", None)):
        log("OpenFile failed")
        return
    result, controller = cap.OpenCapture(rd.ReplayOptions(), None)
    if not ok(result):
        log("OpenCapture failed:", result)
        return
    textures = {int(t.resourceId): t for t in controller.GetTextures()}
    buffers = {int(b.resourceId): b for b in controller.GetBuffers()}
    names = {int(r.resourceId): r.name for r in controller.GetResources()}
    targets = controller.GetDisassemblyTargets(True)
    log("disassembly targets:", list(targets))
    actions = all_actions(controller.GetRootActions(), {})
    for eid in EIDS:
        try:
            inspect(controller, eid, textures, buffers, names, targets, actions)
        except Exception:
            log("event", eid, "failed", traceback.format_exc())
    controller.Shutdown()
    cap.Shutdown()


try:
    main()
except Exception:
    log("FATAL", traceback.format_exc())
finally:
    LOG.close()
    os._exit(0)
