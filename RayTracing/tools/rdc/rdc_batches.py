"""What each environment mesh dispatch of a capture draws: its batch's meshlet entries, and the material tables.

Run with ..\\tools\\rdc.sh tools/rdc_batches.py and:
  RDC_FILE  path to the .rdc capture
  RDC_OUT   output JSON file
  RDC_SHADERS optional directory for shader containers, disassembly and extra PS sampling data in the JSON
For every mesh dispatch whose mesh shader reads `ControlPointsSRVs` (the environment's passes), at its event:
- its mesh and pixel shaders, and whether the pixel shader can discard (its disassembly has `Discard(`);
- its batch: `$Globals.MassiveEnvironmentCounts` (x: the first group's number, y: the batch), the batch's first entry
  (`BatchedMeshletsOffset0[4 b]`; the base pass's at `[b]`) and count
  (`RearrangedIndirectDispatchMeshInstanceCountSRV[b]`), and every entry of the batch decoded as the mesh shader does,
  counted per (group element, material): the element is x >> 24 minus Counts.x, the material y >> 20 (x & 0xFFFFFF
  is the meshlet, y & 0xFFFFF the control point);
- per array element, the ControlPoints buffer (to match groups across passes), the TexCoords buffer, and the
  MaterialInfos buffer when the pixel shader binds one (its bytes saved once per buffer);
- per element of the pixel shader's `MaterialTextures` that it read, the texture;
- the first 4096 bytes of its b2 constant buffer (`MassiveEnvironmentCullingGroups` or `RenderingGroups`), and
  the first 64 of its pixel shader's `$Globals`.
"""

import json
import os
import struct
import traceback

import renderdoc as rd

CAPTURE = os.environ["RDC_FILE"]
OUT = os.environ["RDC_OUT"]
SHADERS = os.environ.get("RDC_SHADERS")


def actions_of(actions, found):
    for a in actions:
        if a.flags & rd.ActionFlags.MeshDispatch:
            found.append(a)
        actions_of(a.children, found)
    return found


def ok(result):
    return getattr(result, "code", result) == rd.ResultCode.Succeeded


def u32(raw, at):
    return int.from_bytes(bytes(raw[at : at + 4]), "little")


def bound(pipe, stage, refl):
    """name -> {element: descriptor} for the read-only resources the stage used."""
    names = [r.name for r in refl.readOnlyResources]
    out = {}
    for used in pipe.GetReadOnlyResources(stage, True):
        idx = used.access.index
        if 0 <= idx < len(names):
            out.setdefault(names[idx], {})[int(getattr(used.access, "arrayElement", 0))] = used.descriptor
    return out


def sampling(controller, pipe, prefl, ps, textures):
    stage = rd.ShaderStage.Pixel
    views = {}
    for index, d in ps.get("MaterialTextures", {}).items():
        tex = textures.get(int(d.resource))
        if tex:
            views[index] = dict(
                resource=int(d.resource),
                width=tex.width,
                height=tex.height,
                mips=tex.mips,
                first=int(d.firstMip),
                count=int(d.numMips),
                format=d.format.Name(),
            )
    samplers = []
    for used in pipe.GetSamplers(stage, True):
        s = used.sampler
        samplers.append(
            dict(
                index=used.access.index,
                u=str(s.addressU),
                v=str(s.addressV),
                minify=str(s.filter.minify),
                magnify=str(s.filter.magnify),
                mip=str(s.filter.mip),
                bias=s.mipBias,
                anisotropy=s.maxAnisotropy,
                low=s.minLOD,
                high=s.maxLOD,
            )
        )
    result: dict = dict(views=views, samplers=samplers)
    for slot, block in enumerate(prefl.constantBlocks):
        for var in block.variables:
            if var.name == "View_TemporalSamplerBias":
                desc = pipe.GetConstantBlock(stage, slot, 0).descriptor
                raw = controller.GetBufferData(desc.resource, desc.byteOffset + var.byteOffset, 16)
                result["view_bias"] = struct.unpack("<4f", bytes(raw))
    return result


def main():
    cap = rd.OpenCaptureFile()
    if not ok(cap.OpenFile(CAPTURE, "", None)):
        raise RuntimeError("OpenFile failed")
    status, controller = cap.OpenCapture(rd.ReplayOptions(), None)
    if not ok(status):
        raise RuntimeError("OpenCapture failed: %s" % status)
    targets = controller.GetDisassemblyTargets(True)
    textures = {}
    dumped = set()
    if SHADERS:
        os.makedirs(SHADERS, exist_ok=True)
        textures = {int(t.resourceId): t for t in controller.GetTextures()}
    discards = {}
    records, material_infos = [], {}
    for action in actions_of(controller.GetRootActions(), []):
        controller.SetFrameEvent(action.eventId, False)
        pipe = controller.GetPipelineState()
        refl = pipe.GetShaderReflection(rd.ShaderStage.Mesh)
        if refl is None or "ControlPointsSRVs" not in [r.name for r in refl.readOnlyResources]:
            continue
        ms = bound(pipe, rd.ShaderStage.Mesh, refl)
        rec = {
            "eid": action.eventId,
            "ms": int(pipe.GetShader(rd.ShaderStage.Mesh)),
            "ms_entry": pipe.GetShaderEntryPoint(rd.ShaderStage.Mesh),
        }
        prefl = pipe.GetShaderReflection(rd.ShaderStage.Pixel)
        ps = bound(pipe, rd.ShaderStage.Pixel, prefl) if prefl is not None else {}
        rec["ps"] = int(pipe.GetShader(rd.ShaderStage.Pixel)) if prefl is not None else 0
        if prefl is not None and rec["ps"] not in discards:
            text = controller.DisassembleShader(pipe.GetGraphicsPipelineObject(), prefl, targets[0])
            discards[rec["ps"]] = "Discard(" in text
        rec["ps_discards"] = discards.get(rec["ps"], False)
        if SHADERS:
            for label, shader in (("ms", refl), ("ps", prefl)):
                key = (label, rec[label])
                if shader is None or key in dumped:
                    continue
                path = os.path.join(SHADERS, "%s_%d" % key)
                with open(path + ".bin", "wb") as f:
                    f.write(bytes(shader.rawBytes))
                with open(path + ".txt", "w", encoding="utf-8") as f:
                    f.write(controller.DisassembleShader(pipe.GetGraphicsPipelineObject(), shader, targets[0]))
                dumped.add(key)
            if prefl is not None:
                rec.update(sampling(controller, pipe, prefl, ps, textures))
        # $Globals: MassiveEnvironmentCounts at 400.
        counts = [0, 0, 0, 0]
        for slot, block in enumerate(refl.constantBlocks):
            desc = pipe.GetConstantBlock(rd.ShaderStage.Mesh, slot, 0).descriptor
            if block.name == "$Globals":
                raw = controller.GetBufferData(desc.resource, desc.byteOffset, 416)
                counts = [u32(raw, 400 + 4 * i) for i in range(4)]
            elif slot == 2 or block.name in ("MassiveEnvironmentCullingGroups", "MassiveEnvironmentRenderingGroups"):
                # 4096: the base pass's RenderDataOffsets (each group's first texture) follow its positions at 2048.
                raw = controller.GetBufferData(desc.resource, desc.byteOffset, min(int(desc.byteSize), 4096))
                rec["b2_name"] = block.name
                rec["b2"] = list(bytes(raw))
        rec["counts"] = counts
        batch = counts[1]
        rec["batch"] = batch
        pairs = {}
        try:
            off_d = ms["BatchedMeshletsOffset0"][0]
            cnt_d = ms["RearrangedIndirectDispatchMeshInstanceCountSRV"][0]
            bm_d = ms["BatchedMeshletsSRV"][0]
            # The prepass reads its batch's first entry at element 4 b, the base pass (its pixel shader binds
            # MaterialInfosSRVs) at element b.
            stride = 4 if "MaterialInfosSRVs" in ps else 16
            first = u32(controller.GetBufferData(off_d.resource, off_d.byteOffset + stride * batch, 4), 0)
            count = u32(controller.GetBufferData(cnt_d.resource, cnt_d.byteOffset + 4 * batch, 4), 0)
            rec["first"], rec["count"] = first, count
            # RenderDoc interprets a zero length as the entire remaining buffer.
            raw = b""
            if count:
                raw = bytes(
                    controller.GetBufferData(bm_d.resource, bm_d.byteOffset + 8 * first, 8 * min(count, 1 << 20))
                )
            for i in range(0, len(raw) - 7, 8):
                x, y = u32(raw, i), u32(raw, i + 4)
                key = ((x >> 24) - counts[0], y >> 20)
                pairs[key] = pairs.get(key, 0) + 1
        except KeyError as e:
            rec["batch_error"] = "not bound: %s" % e
        rec["pairs"] = [[e, m, n] for (e, m), n in sorted(pairs.items())]
        rec["control_points"] = {e: int(d.resource) for e, d in ms.get("ControlPointsSRVs", {}).items()}
        rec["texcoords"] = {
            e: [int(d.resource), int(d.byteOffset), int(d.byteSize)] for e, d in ms.get("TexcoordsSRVs", {}).items()
        }
        infos = {}
        for e, d in ps.get("MaterialInfosSRVs", {}).items():
            rid = int(d.resource)
            infos[e] = rid
            if rid not in material_infos:
                raw = controller.GetBufferData(d.resource, d.byteOffset, min(int(d.byteSize), 1 << 20))
                material_infos[rid] = list(bytes(raw))
        rec["material_infos"] = infos
        rec["material_textures"] = {e: int(d.resource) for e, d in ps.get("MaterialTextures", {}).items()}
        # The pixel shader's $Globals (its first 64 bytes: the base pass's BatchedCounterLimits at 32, the clamps of
        # the group and of its first texture).
        if prefl is not None:
            for slot, block in enumerate(prefl.constantBlocks):
                if block.name == "$Globals":
                    desc = pipe.GetConstantBlock(rd.ShaderStage.Pixel, slot, 0).descriptor
                    rec["ps_globals"] = list(bytes(controller.GetBufferData(desc.resource, desc.byteOffset, 64)))
        records.append(rec)
    with open(OUT, "w") as f:  # closed before os._exit, which flushes nothing
        json.dump({"dispatches": records, "material_infos": material_infos}, f)
    controller.Shutdown()
    cap.Shutdown()


try:
    main()
except Exception:
    open(OUT + ".error.txt", "w").write(traceback.format_exc())
os._exit(0)
