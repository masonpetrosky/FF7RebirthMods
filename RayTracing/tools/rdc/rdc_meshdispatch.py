"""Dump everything about chosen mesh-shader dispatches (and other actions) of a RenderDoc capture of the game.

Run inside RenderDoc's embedded Python (..\\tools\\rdc.sh tools/rdc_meshdispatch.py) with:
  RDC_FILE     path to the .rdc capture
  RDC_OUT      output directory (created)
  RDC_EIDS     comma-separated event IDs, "ambient" for composite_test, or "streaming" for a two-group manager_test
               or "subsurface" for sss_guide_test, or "water" for water_patch_test and water inputs. Set RDC_AFTER
               to the ambient composite event to skip earlier draws.
  RDC_EIDS     "opaque" selects the main view's opaque LocalVF mesh shader for export_meshlet_draws.py.
               Use the depth texture ID in RDC_DEPTH to exclude shadow maps and additional views.
  RDC_PAIR     optional: first culling EID for "streaming", if several suitable chains are found
  RDC_CHAIN    optional: "culling,lod,meshlet,base" within explicit RDC_EIDS to save scene depth and
               streaming.json for replay_scene.py. Use on frames without a two-group chain.
  RDC_SAVEBUF  optional: save every bound buffer up to this many bytes (raw, buf<id>_<offset>.bin)
               Masked prepasses also save the complete material table for export_masks_reference.py.
  RDC_MSOUT    optional: "1" to save the mesh or vertex shader's output (RenderDoc's post-transform data), raw + layout
  RDC_SAVETEX  optional: "1" to save every bound texture too, every array slice and mip as RenderDoc returns it
               (tex<id>_s<slice>_m<mip>.bin, block-compressed formats compressed; tex<id>.json its description), each
               binding's view (first and count of mips and slices, its type) in bindings.json, the samplers bound
               (samplers_<stage>.json), and every UAV the action writes as it was before it (before/tex<id>_s<s>_m<m>.bin
               or before/buf<id>.bin): what it takes to run the action offline on the same inputs (tests/composite_test)
For each event writes eid_<n>/state.txt (action, stages, bindings with reflection names, constant buffer values,
root signature elements, render targets) and per stage shader_<stage>.txt (disassembly) + shader_<stage>.bin
(the container the game passed), then exits the RenderDoc process.
"""

import contextlib
import json
import os
import traceback
from typing import Any

import renderdoc as rd

CAPTURE = os.environ["RDC_FILE"]
OUT_DIR = os.environ["RDC_OUT"]
AMBIENT = os.environ["RDC_EIDS"] == "ambient"
STREAMING = os.environ["RDC_EIDS"] == "streaming"
SUBSURFACE = os.environ["RDC_EIDS"] == "subsurface"
WATER = os.environ["RDC_EIDS"] == "water"
OPAQUE = os.environ["RDC_EIDS"] == "opaque"
EIDS = (
    []
    if AMBIENT or STREAMING or SUBSURFACE or WATER or OPAQUE
    else [int(x) for x in os.environ["RDC_EIDS"].split(",") if x.strip()]
)
SAVE_BUF = int(os.environ.get("RDC_SAVEBUF", "0") or 0) or ((1 << 30) if AMBIENT or STREAMING else 0)
MS_OUT = OPAQUE or os.environ.get("RDC_MSOUT") == "1"
SAVE_TEX = AMBIENT or os.environ.get("RDC_SAVETEX") == "1"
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
    out: dict[str, Any] = {}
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
        elif isinstance(value, (bytes, bytearray)):
            out[name] = list(value[:256])  # root constants: their bytes
        elif depth < 3 and (
            hasattr(value, "__iter__") or (hasattr(value, "__len__") and hasattr(value, "__getitem__"))
        ):
            # rdcarray: RenderDoc's arrays (root parameters' table ranges) have a length and indexing
            try:
                items = [value[i] for i in range(min(len(value), 64))]
                out[name] = [
                    obj_fields(v, depth + 1) if not isinstance(v, (int, float, str, bool)) else v for v in items
                ]
            except Exception:
                out[name] = str(value)
        elif depth < 3 and type(value).__module__ == "renderdoc" and not type(value).__name__.endswith("Id"):
            try:
                nested = obj_fields(value, depth + 1)
                out[name] = nested if nested else str(value).split(".")[-1]
            except Exception:
                out[name] = str(value)
        else:
            out[name] = str(value).split(".")[-1] if "." in str(value) and " " not in str(value) else str(value)
    return out


def all_actions(actions, by_eid):
    for a in actions:
        by_eid[a.eventId] = a
        all_actions(a.children, by_eid)
    return by_eid


def save_texture(controller, tex, folder, prefix=""):
    """Every array slice and mip of a texture as RenderDoc returns it, and its description (RDC_SAVETEX)."""
    key = int(tex.resourceId)
    info = {
        "width": tex.width,
        "height": tex.height,
        "depth": tex.depth,
        "mips": tex.mips,
        "arraysize": tex.arraysize,
        "cubemap": bool(tex.cubemap),
        "format": tex.format.Name(),
        "type": str(tex.type).split(".")[-1],
        "msSamp": tex.msSamp,
        "files": [],
    }
    os.makedirs(folder, exist_ok=True)
    for s in range(max(tex.arraysize, 1)):
        for m in range(max(tex.mips, 1)):
            data = bytes(controller.GetTextureData(tex.resourceId, rd.Subresource(m, s, 0)))
            name = "%stex%d_s%d_m%d.bin" % (prefix, key, s, m)
            with open(os.path.join(folder, name), "wb") as f:
                f.write(data)
            info["files"].append({"slice": s, "mip": m, "file": name, "bytes": len(data)})
    with open(os.path.join(folder, "%stex%d.json" % (prefix, key)), "w", encoding="utf-8") as f:
        json.dump(info, f, indent=1)


def view_of(desc):
    """A binding's view: its mips, slices and type, as the descriptor says (RDC_SAVETEX)."""
    view = {}
    for field in (
        "firstMip",
        "numMips",
        "firstSlice",
        "numSlices",
        "textureType",
        "type",
        "elementByteSize",
        "bufferStructCount",
        "minLODClamp",
    ):
        try:
            value = getattr(desc, field)
        except Exception:
            continue
        view[field] = value if isinstance(value, (int, float, bool)) else str(value).split(".")[-1]
    return view


def mask_table(controller, pipe, bindings, out):
    """Read the descriptor store also for slots the rasterizer did not touch.

    A prepass can reject a whole batch of meshlets before any pixel samples a
    material. Our survey still reads the slots for those materials. RenderDoc's
    GetReadOnlyResources(stage, False) can omit them just like the True form.
    """
    if not any(b["stage"] == "Mesh" and b["name"] == "MassiveEnvironmentCullingGroups" for b in bindings):
        return
    active = {
        b["element"]: b["resource"]
        for b in bindings
        if b["stage"] == "Pixel" and b["kind"] == "SRV" and b["name"] == "MaterialTextures"
    }
    if not active:
        return
    block = next(b["file"] for b in bindings if b["stage"] == "Pixel" and b["name"] == "$Globals")
    with open(os.path.join(out, block), "rb") as src:
        count = max(1, int.from_bytes(src.read(20)[16:], "little"))
    if count > 65536 or max(active) >= count:
        raise ValueError("Unexpected masked prepass table size %d" % count)
    stage = rd.ShaderStage.Pixel
    names = [r.name for r in pipe.GetShaderReflection(stage).readOnlyResources]
    index = names.index("MaterialTextures")
    used = next(u for u in pipe.GetReadOnlyResources(stage, True) if u.access.index == index)
    access = used.access
    region = rd.DescriptorRange()
    region.offset = access.byteOffset - access.arrayElement * access.byteSize
    region.descriptorSize = access.byteSize
    region.count = count
    table = [int(d.resource) for d in controller.GetDescriptors(access.descriptorStore, [region])]
    if len(table) != count or any(table[k] != v for k, v in active.items()):
        raise ValueError("Descriptor store disagrees with the pixel shader's material accesses")
    with open(os.path.join(out, "mask_table.json"), "w", encoding="utf-8") as dest:
        json.dump(table, dest)


def inspect(controller, eid, textures, buffers, names, targets, actions):  # noqa: C901
    out = os.path.join(OUT_DIR, "eid_%d" % eid)
    os.makedirs(out, exist_ok=True)
    controller.SetFrameEvent(eid, True)
    pipe = controller.GetPipelineState()
    if SAVE_TEX:
        # The UAVs the action writes, as they were before it (the state after the event before it).
        written = set()
        for stage in (rd.ShaderStage.Compute, rd.ShaderStage.Pixel, rd.ShaderStage.Mesh):
            if pipe.GetShader(stage) != rd.ResourceId.Null():
                written |= {int(u.descriptor.resource) for u in pipe.GetReadWriteResources(stage, True)}
        controller.SetFrameEvent(eid - 1, True)
        for key in sorted(written):
            if key in textures:
                save_texture(controller, textures[key], os.path.join(out, "before"))
            elif key in buffers:
                os.makedirs(os.path.join(out, "before"), exist_ok=True)
                with open(os.path.join(out, "before", "buf%d.bin" % key), "wb") as f:
                    f.write(bytes(controller.GetBufferData(buffers[key].resourceId, 0, buffers[key].length)))
        controller.SetFrameEvent(eid, True)
        pipe = controller.GetPipelineState()
    action = actions.get(eid)
    lines = ["event %d" % eid]
    if action is not None:
        lines.append("action '%s' flags=%s" % (action.GetName(controller.GetStructuredFile()), action.flags))
        for field in ("numIndices", "numInstances", "dispatchDimension", "dispatchThreadsDimension", "drawIndex"):
            with contextlib.suppress(Exception):
                lines.append("  %s = %s" % (field, getattr(action, field)))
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
            return "tex%d %dx%d %s mips=%d '%s'" % (
                key,
                tex.width,
                tex.height,
                tex.format.Name(),
                tex.mips,
                names.get(key, ""),
            )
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
                    lines.append(
                        "  %s %s%d reg%d comps=%d type=%s %s"
                        % (
                            sig_name,
                            p.semanticName,
                            p.semanticIndex,
                            p.regIndex,
                            p.compCount,
                            p.varType,
                            "per-primitive" if getattr(p, "perPrimitiveRate", False) else "",
                        )
                    )
        for title, used_list, refl_list in (
            ("SRV", pipe.GetReadOnlyResources(stage, True), refl.readOnlyResources if refl else []),
            ("UAV", pipe.GetReadWriteResources(stage, True), refl.readWriteResources if refl else []),
        ):
            for used in used_list:
                idx = used.access.index
                label = refl_list[idx].name if 0 <= idx < len(refl_list) else "#%d" % idx
                desc = used.descriptor
                rid = desc.resource
                element = getattr(used.access, "arrayElement", 0)
                lines.append(
                    "  %s %-32s [%d] %s  view=%s offset=%s size=%s stride=%s"
                    % (
                        title,
                        label,
                        element,
                        describe(rid),
                        desc.format.Name(),
                        getattr(desc, "byteOffset", "?"),
                        getattr(desc, "byteSize", "?"),
                        getattr(desc, "elementByteSize", "?"),
                    )
                )
                key = int(rid)
                record = {
                    "stage": stage_name,
                    "kind": title,
                    "name": label,
                    "element": element,
                    "resource": key,
                    "byteOffset": getattr(desc, "byteOffset", 0),
                    "byteSize": getattr(desc, "byteSize", 0),
                    "format": desc.format.Name(),
                }
                if SAVE_BUF and key in buffers:
                    record["file"] = "buf%d.bin" % key
                    if key not in saved:
                        saved.add(key)
                        length = min(buffers[key].length, SAVE_BUF)
                        data = controller.GetBufferData(rid, 0, length)
                        with open(os.path.join(out, "buf%d.bin" % key), "wb") as f:
                            f.write(bytes(data))
                if SAVE_TEX and key in textures:
                    record["file"] = "tex%d.json" % key
                    record["view"] = view_of(desc)
                    if key not in saved:
                        saved.add(key)
                        save_texture(controller, textures[key], out)
                elif SAVE_TEX and key in buffers:
                    record["view"] = view_of(desc)
                bindings.append(record)
        if refl is not None:
            for slot, block in enumerate(refl.constantBlocks):
                try:
                    used = pipe.GetConstantBlock(stage, slot, 0)
                    desc = used.descriptor
                    variables = controller.GetCBufferVariableContents(
                        pipeline_obj, shader, stage, entry, slot, desc.resource, desc.byteOffset, desc.byteSize
                    )
                    lines.append(
                        "  CBV %s (slot %d, %s +%d, %d bytes)"
                        % (block.name, slot, describe(desc.resource), desc.byteOffset, desc.byteSize)
                    )
                    for var in variables:
                        lines.extend(fmt_var(var, 2))
                    # the raw bytes too (the text above rounds to 6 digits); only what the block declares
                    size = min(int(desc.byteSize), 65536)
                    raw = controller.GetBufferData(desc.resource, desc.byteOffset, size)
                    cb_file = "cb_%s_%s.bin" % (stage_name, block.name.strip("$"))
                    with open(os.path.join(out, cb_file), "wb") as f:
                        f.write(bytes(raw))
                    bindings.append(
                        {
                            "stage": stage_name,
                            "kind": "CBV",
                            "name": block.name,
                            "slot": slot,
                            "resource": int(desc.resource),
                            "byteOffset": int(desc.byteOffset),
                            "byteSize": int(desc.byteSize),
                            "file": cb_file,
                        }
                    )
                except Exception as exc:
                    lines.append("  CBV %s (slot %d) failed: %s" % (block.name, slot, exc))
        if SAVE_TEX:
            samplers = []
            try:
                for used in pipe.GetSamplers(stage, True):
                    idx = used.access.index
                    label = (
                        refl.samplers[idx].name if refl is not None and 0 <= idx < len(refl.samplers) else "#%d" % idx
                    )
                    s = used.sampler  # (RenderDoc 1.47: the sampler's state; used.descriptor is empty for samplers)
                    filt = s.filter
                    samplers.append(
                        {
                            "name": label,
                            "element": getattr(used.access, "arrayElement", 0),
                            "addressU": str(s.addressU).split(".")[-1],
                            "addressV": str(s.addressV).split(".")[-1],
                            "addressW": str(s.addressW).split(".")[-1],
                            "minify": str(filt.minify).split(".")[-1],
                            "magnify": str(filt.magnify).split(".")[-1],
                            "mip": str(filt.mip).split(".")[-1],
                            "function": str(filt.filter).split(".")[-1],
                            "maxAnisotropy": s.maxAnisotropy,
                            "minLOD": s.minLOD,
                            "maxLOD": s.maxLOD,
                            "mipBias": s.mipBias,
                            "compareFunction": str(s.compareFunction).split(".")[-1],
                            "borderColor": list(s.borderColorValue.floatValue),
                        }
                    )
            except Exception as exc:
                samplers.append({"error": str(exc)})
            with open(os.path.join(out, "samplers_%s.json" % stage_name), "w", encoding="utf-8") as f:
                json.dump(samplers, f, indent=1, default=str)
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
        ia: dict[str, Any] = {
            "indexOffset": int(getattr(action, "indexOffset", 0)),
            "baseVertex": int(getattr(action, "baseVertex", 0)),
            "vertexOffset": int(getattr(action, "vertexOffset", 0)),
            "numIndices": int(action.numIndices),
            "inputs": [],
            "vbuffers": [],
            "ibuffer": None,
        }
        for a in pipe.GetVertexInputs():
            ia["inputs"].append(
                {
                    "name": a.name,
                    "slot": int(a.vertexBuffer),
                    "byteOffset": int(a.byteOffset),
                    "format": a.format.Name(),
                    "perInstance": bool(a.perInstance),
                    "used": bool(a.used),
                }
            )
        for i, vb in enumerate(pipe.GetVBuffers()):
            entry: dict[str, Any] = {
                "slot": i,
                "resource": int(vb.resourceId),
                "byteOffset": int(vb.byteOffset),
                "byteStride": int(vb.byteStride),
                "byteSize": int(vb.byteSize),
            }
            if SAVE_BUF and vb.resourceId != rd.ResourceId.Null():
                size = min(int(vb.byteSize), SAVE_BUF)
                data = controller.GetBufferData(vb.resourceId, vb.byteOffset, size)
                entry["file"] = "vb%d.bin" % i
                with open(os.path.join(out, entry["file"]), "wb") as f:
                    f.write(bytes(data))
            ia["vbuffers"].append(entry)
        ib = pipe.GetIBuffer()
        if ib.resourceId != rd.ResourceId.Null():
            ib_entry: dict[str, Any] = {
                "resource": int(ib.resourceId),
                "byteOffset": int(ib.byteOffset),
                "byteStride": int(ib.byteStride),
                "byteSize": int(ib.byteSize),
            }
            ia["ibuffer"] = ib_entry
            if SAVE_BUF:
                size = min(int(ib.byteSize), SAVE_BUF)
                data = controller.GetBufferData(ib.resourceId, ib.byteOffset, size)
                ib_entry["file"] = "ib.bin"
                with open(os.path.join(out, "ib.bin"), "wb") as f:
                    f.write(bytes(data))
        with open(os.path.join(out, "ia.json"), "w", encoding="utf-8") as f:
            json.dump(ia, f, indent=1)
        lines.append(
            "input assembler: %d inputs, %d vertex buffers, index buffer %s"
            % (len(ia["inputs"]), len(ia["vbuffers"]), "yes" if ia["ibuffer"] else "no")
        )
    try:
        d3d12 = controller.GetD3D12PipelineState()
        root = getattr(d3d12, "rootSignature", None)  # RenderDoc 1.47; earlier versions had rootElements
        if root is not None:
            sig = {
                "rootSignatureResourceId": str(root.resourceId),
                "parameters": [obj_fields(p) for p in root.parameters],
                "staticSamplers": [obj_fields(s) for s in root.staticSamplers],
            }
        else:
            sig = {
                "rootSignatureResourceId": str(d3d12.rootSignatureResourceId),
                "rootElements": [obj_fields(e) for e in d3d12.rootElements],
            }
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
            lines.append(
                "mesh output: status=%s vertices %d bytes stride %d, indices %d bytes"
                % (mesh.status, mesh.vertexByteSize, mesh.vertexByteStride, mesh.indexByteSize)
            )
        except Exception as exc:
            lines.append("mesh output failed: %s" % exc)
    with open(os.path.join(out, "state.txt"), "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
    with open(os.path.join(out, "bindings.json"), "w", encoding="utf-8") as f:
        json.dump(bindings, f, indent=1)
    if SAVE_BUF:
        mask_table(controller, pipe, bindings, out)
    log("inspected", eid)


def streaming_pass(controller, stage):
    """Identify one of the four passes by declarations and match the actual descriptor arrays."""
    pipe = controller.GetPipelineState()
    refl = pipe.GetShaderReflection(stage)
    if not refl:
        return None
    names = [r.name for r in refl.readOnlyResources]
    if "ControlPointsSRVs" not in names:
        return None
    if stage == rd.ShaderStage.Mesh:
        if "BatchedMeshletsOffset0" not in names or "TexcoordsSRVs" not in names:
            return None
        kind = "base"
        required = ("PositionsSRVs", "TexcoordsSRVs", "UniqueVertexIndicesSRVs", "PrimitiveIndicesSRVs", "MeshletsSRVs")
    elif "CurrentMeshMipIndicesSRVs" in names:
        kind = "culling"
        required = ("CurrentMeshMipIndicesSRVs", "MeshInfosSRVs", "PrimitiveInfosSRVs")
    elif "RearrangedIndirectDispatchInstanceCountSRV" not in names:
        return None
    elif "MeshletLODGroupsSRVs" in names:
        kind = "lod"
        required = ("MeshletLODGroupsSRVs", "MeshletLODHierarchyNodesSRVs")
    elif "MeshletGroupIndicesSRVs" in names:
        kind = "meshlet"
        required = ("MeshletGroupIndicesSRVs", "CullDataSRVs")
    else:
        return None
    resources = {}
    for used in pipe.GetReadOnlyResources(stage, True):
        idx = used.access.index
        if 0 <= idx < len(names):
            element = int(used.access.arrayElement)
            resources.setdefault(names[idx], {})[element] = int(used.descriptor.resource)
    elements = resources.get("ControlPointsSRVs", {})
    if set(elements) != {0, 1} or not all(set(elements) == set(resources.get(key, {})) for key in required):
        return None
    return kind, tuple(sorted(elements.items()))


def save_scene_depth(controller, textures, eid):
    pipe = controller.GetPipelineState()
    depth = pipe.GetDepthTarget().resource
    tex = textures.get(int(depth))
    if tex is None or len([t for t in pipe.GetOutputTargets() if int(t.resource)]) < 4:
        return False
    data = bytes(controller.GetTextureData(depth, rd.Subresource(0, 0, 0)))
    if len(data) != tex.width * tex.height * 8:
        return False
    with open(os.path.join(OUT_DIR, f"depth_{eid}.bin"), "wb") as f:
        f.write(data)
    with open(os.path.join(OUT_DIR, f"depth_{eid}.json"), "w", encoding="utf-8") as f:
        json.dump({"width": tex.width, "height": tex.height, "format": tex.format.Name(), "bytes": len(data)}, f)
    return True


def write_chain(chosen):
    with open(os.path.join(OUT_DIR, "streaming.json"), "w", encoding="utf-8") as f:
        json.dump(chosen, f, indent=2)
    log("streaming replay", chosen)


def streaming_chain(controller, actions, textures):
    """Recover a complete, matching pair of groups for CPU and GPU streaming tests."""
    by_group = {}
    kinds = ("culling", "lod", "meshlet", "base")
    selected = int(os.environ.get("RDC_PAIR", 0))
    for eid, a in sorted(actions.items()):
        if not a.flags & (rd.ActionFlags.MeshDispatch | rd.ActionFlags.Dispatch):
            continue
        controller.SetFrameEvent(eid, False)
        stage = rd.ShaderStage.Mesh if a.flags & rd.ActionFlags.MeshDispatch else rd.ShaderStage.Compute
        info = streaming_pass(controller, stage)
        if not info:
            continue
        kind, key = info
        entries = by_group.setdefault(key, {})
        entries.setdefault(kind, []).append(eid)
        log("streaming", kind, eid, key)
        if kind != "base" or not all(k in entries for k in kinds):
            continue
        if selected and selected not in entries["culling"]:
            continue
        if not save_scene_depth(controller, textures, eid):
            continue
        chosen = {k: entries[k][0] for k in kinds}
        chosen.update(culling=selected or chosen["culling"], base=eid)
        write_chain(chosen)
        return list(chosen.values())
    raise ValueError("No complete two-group chain with matching descriptor arrays")


def ambient_pair(controller, actions):
    """Discover the sample and composite by resource names. Keep one mesh shader as the negative control."""
    sample = None
    mesh = None
    for eid, a in sorted(actions.items()):
        if a.flags & rd.ActionFlags.MeshDispatch and not mesh:
            controller.SetFrameEvent(eid, False)
            refl = controller.GetPipelineState().GetShaderReflection(rd.ShaderStage.Mesh)
            if refl is not None and len(refl.rawBytes):
                mesh = eid
                with open(os.path.join(OUT_DIR, "shader_Mesh.bin"), "wb") as f:
                    f.write(bytes(refl.rawBytes))
        if not a.flags & rd.ActionFlags.Dispatch:
            continue
        controller.SetFrameEvent(eid, False)
        refl = controller.GetPipelineState().GetShaderReflection(rd.ShaderStage.Compute)
        if refl is None:
            continue
        reads = {r.name for r in refl.readOnlyResources}
        writes = {r.name for r in refl.readWriteResources}
        if "PrecomputedLightProbeSRVs" in reads and "RWEnvironmentIrradianceBTexture" in writes:
            sample = eid
        if mesh and sample and {"ScreenSpaceReflectionsTexture", "EnvironmentIrradianceBTexture"} <= reads:
            pair = {"sample": sample, "composite": eid, "mesh": mesh}
            with open(os.path.join(OUT_DIR, "ambient.json"), "w", encoding="utf-8") as f:
                json.dump(pair, f, indent=2)
            log("ambient replay", pair)
            return [sample, eid]
    raise ValueError("No SampleGI, ambient composite and control mesh in this capture")


def water_draw(controller, actions, textures):
    """Identify the translucent draw by the same three resources as water_patch.cpp."""
    stage = rd.ShaderStage.Pixel
    wanted = {"TranslucentBasePass_HZBTexture", "TranslucentBasePass_SceneColorCopyTexture", "ReflectionCubemaps"}
    after = int(os.environ.get("RDC_AFTER", "0")) or ambient_pair(controller, actions)[1]
    for eid, action in sorted(actions.items()):
        if eid <= after or not action.flags & (rd.ActionFlags.Drawcall | rd.ActionFlags.MeshDispatch):
            continue
        controller.SetFrameEvent(eid, False)
        pipe = controller.GetPipelineState()
        refl = pipe.GetShaderReflection(stage)
        if not refl:
            continue
        names = [r.name for r in refl.readOnlyResources]
        if not wanted.issubset(names):
            continue
        selected = {}
        for b in pipe.GetReadOnlyResources(stage, True):
            if not 0 <= b.access.index < len(names):
                continue
            name = names[b.access.index]
            if name in wanted - {"ReflectionCubemaps"} or "SceneDepthTexture" in name:
                selected[name] = int(b.descriptor.resource)
        selected["color"] = int(pipe.GetOutputTargets()[0].resource)
        selected["depth"] = int(pipe.GetDepthTarget().resource)
        for key in sorted(set(selected.values())):
            if key in textures:
                save_texture(controller, textures[key], OUT_DIR)
        controller.SetFrameEvent(eid - 1, False)
        if selected["color"] in textures:
            save_texture(controller, textures[selected["color"]], OUT_DIR, "before_")
        with open(os.path.join(OUT_DIR, "water.json"), "w", encoding="utf-8") as f:
            json.dump({"eid": eid, "resources": selected}, f, indent=2)
        log("water draw", eid, selected)
        return [eid]
    raise ValueError("No water reflection draw after the selected event")


def subsurface_pass(controller, actions, textures):
    """Capture the actual lighting, quarter-area blur and recombined scene for sss_guide_test."""
    wanted = {
        "before": "SubsurfaceInput0_Texture",
        "blurred": "SubsurfaceInput1_Texture",
        "gbuffer_b": "SceneTexturesStruct_GBufferBTexture",
        "gbuffer_c": "SceneTexturesStruct_GBufferCTexture",
    }
    after = int(os.environ.get("RDC_AFTER", 0))
    for eid, action in sorted(actions.items()):
        if eid <= after or not action.flags & rd.ActionFlags.Drawcall:
            continue
        controller.SetFrameEvent(eid, False)
        pipe = controller.GetPipelineState()
        stage = rd.ShaderStage.Pixel
        refl = pipe.GetShaderReflection(stage)
        if not refl:
            continue
        names = [r.name for r in refl.readOnlyResources]
        if not set(wanted.values()).issubset(names):
            continue
        bindings = {
            names[b.access.index]: b.descriptor.resource
            for b in pipe.GetReadOnlyResources(stage, True)
            if 0 <= b.access.index < len(names)
        }
        if not set(wanted.values()).issubset(bindings):
            continue
        ids = {k: bindings[name] for k, name in wanted.items()}
        ids["after"] = pipe.GetOutputTargets()[0].resource
        sizes = {k: (textures[int(r)].width, textures[int(r)].height) for k, r in ids.items()}
        if sizes["after"] != (1920, 1080) or sizes["blurred"] != (960, 540):
            log("skipping unsupported recombine size", eid, sizes)
            continue
        for key, rid in ids.items():
            with open(os.path.join(OUT_DIR, key + ".bin"), "wb") as f:
                f.write(bytes(controller.GetTextureData(rid, rd.Subresource(0, 0, 0))))
        log("subsurface replay", eid, {key: int(rid) for key, rid in ids.items()})
        return
    raise ValueError("No 1080p subsurface recombine draw after the selected event")


def opaque_meshlets(controller, actions):
    depth = int(os.environ["RDC_DEPTH"])
    shaders = {}
    events = []
    for eid, action in sorted(actions.items()):
        if not (action.flags & rd.ActionFlags.MeshDispatch) or int(action.depthOut) != depth:
            continue
        if any(int(target) for target in action.outputs):
            continue
        controller.SetFrameEvent(eid, False)
        pipe = controller.GetPipelineState()
        shader = pipe.GetShader(rd.ShaderStage.Mesh)
        if shader == rd.ResourceId.Null():
            continue
        if int(shader) not in shaders:
            reflection = pipe.GetShaderReflection(rd.ShaderStage.Mesh)
            digest = bytes(reflection.rawBytes)[4:20].hex() if reflection is not None else ""
            shaders[int(shader)] = digest
        if shaders[int(shader)] == "6405dda7837cccead4270b84a68703a7":
            events.append(eid)
    log("depth", depth, "mesh shaders", shaders, "LocalVF draws", len(events))
    with open(os.path.join(OUT_DIR, "opaque.json"), "w", encoding="utf-8") as f:
        json.dump(events, f)
    return events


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
    events = ambient_pair(controller, actions) if AMBIENT else EIDS
    if OPAQUE:
        events = opaque_meshlets(controller, actions)
    if WATER:
        events = water_draw(controller, actions, textures)
    if SUBSURFACE:
        subsurface_pass(controller, actions, textures)
    if STREAMING:
        events = streaming_chain(controller, actions, textures)
    elif os.environ.get("RDC_CHAIN"):
        chain = [int(s) for s in os.environ["RDC_CHAIN"].split(",")]
        if len(chain) != 4 or not set(chain).issubset(events):
            raise ValueError("RDC_CHAIN needs four events in RDC_EIDS")
        controller.SetFrameEvent(chain[-1], True)
        if not save_scene_depth(controller, textures, chain[-1]):
            raise ValueError("Expected a base pass mesh draw with full-resolution 64-bit depth")
        write_chain(dict(zip(("culling", "lod", "meshlet", "base"), chain)))
    for eid in events:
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
