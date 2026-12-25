"""The game's lights in a capture (RenderDoc's embedded Python): every draw whose pixel shader declares
DeferredLightUniforms, with that light's uniforms, and every pass whose shaders read the view's light list
(ForwardLightData), for stage 5's lamps: which lights the game draws in a view and what each one is.

Run with ..\\tools\\rdc.sh tools/rdc_lights.py and:
  RDC_FILE  path to the .rdc capture
  RDC_OUT   output directory (created)
Each pipeline's shaders are read at its first event (RenderDoc links a D3D12 pipeline to its shaders only in the
replayed state), then each light draw and the first event of each pipeline that reads ForwardLightData. Writes:
  pipelines.txt  per pipeline that declares a light-related constant buffer or resource: its events, its shaders'
                 entry points and the names found
  lights.json    per light draw: event, shaders, index count, instance count, the source texture id if present, the light attenuation texture's size
                 (1 x 1: the dummy an unshadowed light gets), every DeferredLightUniforms member, the vertex
                 shader's constants and the View's TranslatedWorldToClip and PreViewTranslation
  lights.txt     the same as a table
  forward.json   per pipeline reading ForwardLightData at its first event: the uniform buffer's members and the
                 local light buffer's first 64 lights (5 float4 each in Unreal 4.26, whatever the stride: raw)
  uniforms_e<eid>.bin       each light draw's 112 bytes of DeferredLightUniforms as bound
  vs_shader<id>.bin, ps_shader<id>.bin  each light draw's shader containers, once
  expected.txt   RenderDoc's reading of the members our lamps take, a line a light draw (tests/lamps_test.cpp)
"""

import json
import os
import struct
import traceback
from typing import Any

import renderdoc as rd

CAPTURE = os.environ["RDC_FILE"]
OUT_DIR = os.environ["RDC_OUT"]
os.makedirs(OUT_DIR, exist_ok=True)
LOG = open(os.path.join(OUT_DIR, "lights.log"), "w", encoding="utf-8")


def log(*parts):
    LOG.write(" ".join(str(p) for p in parts) + "\n")
    LOG.flush()


def ok(result):
    return getattr(result, "code", result) == rd.ResultCode.Succeeded


def all_actions(actions, out):
    for a in actions:
        out.append(a)
        all_actions(a.children, out)
    return out


def values(var):
    """A constant buffer variable as a name -> list (members flattened with dots)."""
    out = {}
    if var.members:
        for m in var.members:
            for k, v in values(m).items():
                out[var.name + "." + k] = v
        return out
    count = max(1, var.rows) * max(1, var.columns)
    if var.type in (rd.VarType.Float, rd.VarType.Half, rd.VarType.Double):
        vals = [float(x) for x in var.value.f32v[:count]]
    elif var.type in (rd.VarType.SInt, rd.VarType.SShort, rd.VarType.SByte, rd.VarType.SLong):
        vals = [int(x) for x in var.value.s32v[:count]]
    else:
        vals = [int(x) for x in var.value.u32v[:count]]
    out[var.name] = vals
    return out


def stencil_of(controller):
    """The draw's stencil test, by which the game may keep a light to some of the meshes: None when it is off."""
    state = controller.GetD3D12PipelineState().outputMerger.depthStencilState
    if not state.stencilEnable:
        return None
    face = state.frontFace
    return {
        "function": str(face.function).split(".")[-1],
        "reference": int(face.reference),
        "read": int(face.compareMask),
        "write": int(face.writeMask),
        "back": [str(state.backFace.function).split(".")[-1], int(state.backFace.reference)],
    }


def light_names(refl):
    """The constant buffers and resources of a shader whose names mention lights."""
    names = []
    if refl is None:
        return names
    for cb in refl.constantBlocks:
        if "Light" in cb.name:
            names.append("cb:" + cb.name)
    for res in list(refl.readOnlyResources) + list(refl.readWriteResources):
        if "Light" in res.name:
            names.append("res:" + res.name)
    return names


def main():  # noqa: C901
    cap = rd.OpenCaptureFile()
    if not ok(cap.OpenFile(CAPTURE, "", None)):
        raise RuntimeError("OpenFile failed")
    status, controller = cap.OpenCapture(rd.ReplayOptions(), None)
    if not ok(status):
        raise RuntimeError("OpenCapture failed")
    sfile = controller.GetStructuredFile()
    textures = {int(t.resourceId): t for t in controller.GetTextures()}
    {int(b.resourceId): b for b in controller.GetBuffers()}

    # Every action's pipeline, from the SetPipelineState calls before it in its command list.
    events = []
    for a in all_actions(controller.GetRootActions(), []):
        for e in a.events:
            events.append((e.eventId, e.chunkIndex))
    events.sort()
    action_at = {a.eventId: a for a in all_actions(controller.GetRootActions(), [])}
    current = {}
    pso_events = {}
    for eid, chunk_index in events:
        chunk = sfile.chunks[chunk_index]
        name = chunk.name
        if name.endswith("::SetPipelineState") or name.endswith("::Reset"):
            child = chunk.FindChild("pPipelineState") or chunk.FindChild("pInitialState")
            cmd = chunk.FindChild("pCommandList")
            key = int(cmd.AsResourceId()) if cmd is not None else 0
            if child is not None:
                current[key] = int(child.AsResourceId())
            continue
        a = action_at.get(eid)
        if a is None or not (a.flags & (rd.ActionFlags.Drawcall | rd.ActionFlags.Dispatch)):
            continue
        cmd = chunk.FindChild("pCommandList")
        key = int(cmd.AsResourceId()) if cmd is not None else 0
        pso = current.get(key)
        if pso is not None:
            pso_events.setdefault(pso, []).append(eid)
    log("actions with a pipeline", sum(len(v) for v in pso_events.values()), "pipelines", len(pso_events))

    # Per pipeline, at its first event: its shaders' entry points and light-related names (RenderDoc links a D3D12
    # pipeline to its shaders only in the replayed state).
    pso_info: dict[int, dict[str, Any]] = {}
    for pso in sorted(pso_events, key=lambda p: pso_events[p][0]):
        eid = pso_events[pso][0]
        controller.SetFrameEvent(eid, False)
        pipe = controller.GetPipelineState()
        compute = bool(action_at[eid].flags & rd.ActionFlags.Dispatch)
        stages = (
            [rd.ShaderStage.Compute]
            if compute
            else [
                rd.ShaderStage.Vertex,
                getattr(rd.ShaderStage, "Task", rd.ShaderStage.Vertex),
                rd.ShaderStage.Mesh,
                rd.ShaderStage.Pixel,
            ]
        )
        info = {"entries": [], "names": [], "deferred_light": False, "forward": False}
        for stage in stages:
            refl = pipe.GetShaderReflection(stage)
            if refl is None:
                continue
            info["entries"].append(
                "%s:%s shader%d"
                % (str(stage).split(".")[-1], pipe.GetShaderEntryPoint(stage), int(pipe.GetShader(stage)))
            )
            names = light_names(refl)
            info["names"].extend(names)
            if stage == rd.ShaderStage.Pixel and any(cb.name == "DeferredLightUniforms" for cb in refl.constantBlocks):
                info["deferred_light"] = True
            if "cb:ForwardLightData" in names:
                info["forward"] = True
        pso_info[pso] = info
    log("pipelines read")

    with open(os.path.join(OUT_DIR, "pipelines.txt"), "w") as f:
        for pso in sorted(pso_events, key=lambda p: pso_events[p][0]):
            info = pso_info.get(pso)
            if not info or not info["names"]:
                continue
            ev = pso_events[pso]
            f.write(
                "pso%d events %d (%d-%d)%s%s\n  entries: %s\n  names: %s\n"
                % (
                    pso,
                    len(ev),
                    ev[0],
                    ev[-1],
                    " DEFERRED-LIGHT" if info["deferred_light"] else "",
                    " FORWARD" if info["forward"] else "",
                    ", ".join(info["entries"]),
                    ", ".join(sorted(set(info["names"]))),
                )
            )

    light_events = sorted(
        e for pso, ev in pso_events.items() if pso_info.get(pso, {}).get("deferred_light") for e in ev
    )
    log("light draws", len(light_events))
    lights = []
    for eid in light_events:
        controller.SetFrameEvent(eid, False)
        pipe = controller.GetPipelineState()
        a = action_at[eid]
        item = {"eid": eid, "indices": a.numIndices, "instances": a.numInstances}
        pipeline_obj = pipe.GetGraphicsPipelineObject()
        for stage, key in ((rd.ShaderStage.Vertex, "vs"), (rd.ShaderStage.Pixel, "ps")):
            refl = pipe.GetShaderReflection(stage)
            entry = pipe.GetShaderEntryPoint(stage)
            shader = pipe.GetShader(stage)
            item[key] = "%s shader%d" % (entry, int(shader))
            if refl is None:
                continue
            for slot, block in enumerate(refl.constantBlocks):
                if key == "ps" and block.name not in ("DeferredLightUniforms", "View"):
                    continue
                used = pipe.GetConstantBlock(stage, slot, 0)
                desc = used.descriptor
                contents = {}
                for var in controller.GetCBufferVariableContents(
                    pipeline_obj, shader, stage, entry, slot, desc.resource, desc.byteOffset, desc.byteSize
                ):
                    contents.update(values(var))
                if block.name == "View":
                    contents = {
                        k: v
                        for k, v in contents.items()
                        if k
                        in (
                            "View_TranslatedWorldToClip",
                            "View_PreViewTranslation",
                            "View_TranslatedWorldCameraOrigin",
                            "View_ViewSizeAndInvSize",
                        )
                    }
                item["%s_%s" % (key, block.name)] = contents
                item["%s_%s_at" % (key, block.name)] = "res%d+%d (%d bytes)" % (
                    int(desc.resource),
                    desc.byteOffset,
                    desc.byteSize,
                )
                if block.name == "DeferredLightUniforms":  # its bytes as the game wrote them
                    raw = controller.GetBufferData(desc.resource, desc.byteOffset, 112)
                    open(os.path.join(OUT_DIR, "uniforms_e%d.bin" % eid), "wb").write(bytes(raw))
            # Each shader's container once (the add-on's recognition is tested on them).
            path = os.path.join(OUT_DIR, "%s_shader%d.bin" % (key, int(shader)))
            if not os.path.exists(path):
                open(path, "wb").write(bytes(refl.rawBytes))
            if key == "ps":
                for used in pipe.GetReadOnlyResources(stage, True):
                    idx = used.access.index
                    name = refl.readOnlyResources[idx].name if 0 <= idx < len(refl.readOnlyResources) else ""
                    if name == "DeferredLightUniforms_SourceTexture":
                        item["source_texture"] = int(used.descriptor.resource)
                    if name == "LightAttenuationTexture":
                        tex = textures.get(int(used.descriptor.resource))
                        item["attenuation"] = [tex.width, tex.height] if tex else None
        targets = [int(t.resource) for t in pipe.GetOutputTargets() if t.resource != rd.ResourceId.Null()]
        item["targets"] = targets
        item["stencil"] = stencil_of(controller)
        lights.append(item)
    json.dump(lights, open(os.path.join(OUT_DIR, "lights.json"), "w"), indent=1)

    def g(d, name, n=1):
        v = d.get("DeferredLightUniforms_" + name) or d.get("DeferredLightUniforms." + name)
        if v is None:
            for k in d:
                if k.endswith(name):
                    v = d[k]
                    break
        return v[:n] if v else None

    with open(os.path.join(OUT_DIR, "lights.txt"), "w") as f:
        f.write(
            "eid vs ps indices attenuation | position | radius | colour | falloff | direction | spot angles |"
            " source radius, soft, length | context bits | stencil\n"
        )
        for it in lights:
            u = it.get("ps_DeferredLightUniforms", {})
            inv = g(u, "InvRadius")
            f.write(
                "%d %s %s %d %s | %s | %s | %s | %s | %s | %s | %s %s %s | %s | %s\n"
                % (
                    it["eid"],
                    it["vs"].split(" ")[0],
                    it["ps"],
                    it["indices"],
                    it.get("attenuation"),
                    g(u, "Position", 3),
                    (1.0 / inv[0]) if inv and inv[0] else inv,
                    g(u, "Color", 3),
                    g(u, "FalloffExponent"),
                    g(u, "Direction", 3),
                    g(u, "SpotAngles", 2),
                    g(u, "SourceRadius"),
                    g(u, "SoftSourceRadius"),
                    g(u, "SourceLength"),
                    ["%#x" % (v & 0xFFFFFFFF) for v in g(u, "LightContextBitField") or []],
                    it["stencil"],
                )
            )
    # RenderDoc's own reading of the members our lamps take, a line a light draw (tests/lamps_test.cpp parses the
    # uniforms_e<eid>.bin bytes and compares): eid vs ps, position, inverse radius, colour, direction, spot angles x y,
    # source radius.
    with open(os.path.join(OUT_DIR, "expected.txt"), "w") as f:
        for it in lights:
            u = it.get("ps_DeferredLightUniforms", {})
            fields = (
                (g(u, "Position", 3) or [])
                + (g(u, "InvRadius") or [])
                + (g(u, "Color", 3) or [])
                + (g(u, "Direction", 3) or [])
                + (g(u, "SpotAngles", 2) or [])
                + (g(u, "SourceRadius") or [])
            )
            f.write(
                "%d %s %s %s\n"
                % (it["eid"], it["vs"].split(" ")[-1], it["ps"].split(" ")[-1], " ".join("%.9g" % v for v in fields))
            )

    forward = []
    for pso in sorted(pso_events, key=lambda p: pso_events[p][0]):
        if not pso_info.get(pso, {}).get("forward"):
            continue
        eid = pso_events[pso][0]
        controller.SetFrameEvent(eid, False)
        pipe = controller.GetPipelineState()
        a = action_at[eid]
        compute = bool(a.flags & rd.ActionFlags.Dispatch)
        stages = [rd.ShaderStage.Compute] if compute else [rd.ShaderStage.Vertex, rd.ShaderStage.Pixel]
        pipeline_obj = pipe.GetComputePipelineObject() if compute else pipe.GetGraphicsPipelineObject()
        item = {"eid": eid, "pso": pso}
        for stage in stages:
            refl = pipe.GetShaderReflection(stage)
            if refl is None:
                continue
            entry = pipe.GetShaderEntryPoint(stage)
            shader = pipe.GetShader(stage)
            for slot, block in enumerate(refl.constantBlocks):
                if block.name != "ForwardLightData":
                    continue
                desc = pipe.GetConstantBlock(stage, slot, 0).descriptor
                contents = {}
                for var in controller.GetCBufferVariableContents(
                    pipeline_obj, shader, stage, entry, slot, desc.resource, desc.byteOffset, desc.byteSize
                ):
                    contents.update(values(var))
                item["ForwardLightData"] = contents
                item["entry"] = entry
            for used in pipe.GetReadOnlyResources(stage, True):
                idx = used.access.index
                name = refl.readOnlyResources[idx].name if 0 <= idx < len(refl.readOnlyResources) else ""
                if "ForwardLocalLightBuffer" in name:
                    d = used.descriptor
                    data = controller.GetBufferData(
                        d.resource, d.byteOffset, min(d.byteSize or 0, 64 * 5 * 16) or 64 * 5 * 16
                    )
                    item["local_light_buffer"] = {
                        "name": name,
                        "at": "res%d+%d" % (int(d.resource), d.byteOffset),
                        "floats": list(struct.unpack("<%df" % (len(data) // 4), data)),
                    }
        if "ForwardLightData" in item:
            forward.append(item)
        if len(forward) >= 3:
            break
    json.dump(forward, open(os.path.join(OUT_DIR, "forward.json"), "w"), indent=1)
    log("done")
    controller.Shutdown()
    cap.Shutdown()


try:
    main()
except Exception:
    log("FATAL", traceback.format_exc())
finally:
    LOG.close()
    os._exit(0)
