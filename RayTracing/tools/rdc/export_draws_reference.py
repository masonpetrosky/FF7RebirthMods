"""Reference data for the offline tests: every skinned and GPU scene draw of an event range (the base pass, or the
sun's shadow passes) with the inputs our passes read and the clip positions the game's vertex shader wrote
(RenderDoc's embedded Python).

Run with ..\\tools\\rdc.sh tools/export_draws_reference.py and:
  RDC_FILE   path to the .rdc capture
  RDC_OUT    output directory (created)
  RDC_FIRST, RDC_LAST   the event range (Kalm's base pass draws: 12323-13958; its cascades: 8912-11031)
  RDC_EIDS   instead of a range: the draws' events, comma-separated
  RDC_CLIP   0: no clip.bin (only tests/draws_test.cpp reads it, for the base pass)
Writes per draw d<eid>_*.bin and manifest.json:
  pos      vertex buffer 0's view (float3 positions, 12 bytes a vertex)
  skin     skinned: vertex buffer 3's view (four uint8 bone indices, four unorm8 weights: 8 bytes a vertex)
  ids      GPU scene: the draw's instances' primitive IDs (uint32 each: ATTRIBUTE13 in the base pass, a
           per-instance R32_UINT at ATTRIBUTE1 in the shadow passes)
  idx      the draw's indices (index offset to index offset + count; 2 or 4 bytes each)
  bones    skinned: the BoneMatrices view (float4 rows, four per bone)
  prim     skinned: the first 256 bytes of the Primitive constant buffer (LocalToWorld at 0)
  clip     the vertex shader's clip position (float4) for each of the draw's indices, in order
and once view.bin (the View constant buffer's first 4096 bytes: TranslatedWorldToClip at 0, PreViewTranslation at
1248) and scene.bin (the GPU scene's primitive data, when a GPU scene draw is in the range); identity.txt, a draw a
line: eid, the Primitive constant buffer's resource and offset (0 0 for a prop), the index buffer's resource and
the byte offset of the draw's first index (with its index count, the add-on's section): what a draw of the base
pass and a draw of a shadow pass of the same character share.
"""

import contextlib
import json
import os
import traceback
from typing import Any

import renderdoc as rd

CAPTURE = os.environ["RDC_FILE"]
OUT_DIR = os.environ["RDC_OUT"]
EIDS = {int(e) for e in os.environ.get("RDC_EIDS", "").split(",") if e}
FIRST = min(EIDS) if EIDS else int(os.environ["RDC_FIRST"])
LAST = max(EIDS) if EIDS else int(os.environ["RDC_LAST"])
CLIP = os.environ.get("RDC_CLIP", "1") != "0"
os.makedirs(OUT_DIR, exist_ok=True)


def ok(result):
    return getattr(result, "code", result) == rd.ResultCode.Succeeded


def all_actions(actions, out):
    for a in actions:
        out.append(a)
        all_actions(a.children, out)
    return out


def write(name, data):
    with open(os.path.join(OUT_DIR, name), "wb") as f:
        f.write(bytes(data))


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
        if FIRST <= a.eventId <= LAST
        and (not EIDS or a.eventId in EIDS)
        and (a.flags & rd.ActionFlags.Drawcall)
        and (a.flags & rd.ActionFlags.Indexed)
        and not (a.flags & rd.ActionFlags.MeshDispatch)
    ]
    manifest: dict[str, Any] = {"draws": [], "view": None, "scene": None}
    for a in actions:
        controller.SetFrameEvent(a.eventId, True)
        pipe = controller.GetPipelineState()
        refl = pipe.GetShaderReflection(rd.ShaderStage.Vertex)
        if refl is None:
            continue
        srvs = {}
        for used in pipe.GetReadOnlyResources(rd.ShaderStage.Vertex, True):
            idx = used.access.index
            if 0 <= idx < len(refl.readOnlyResources):
                srvs[refl.readOnlyResources[idx].name] = used.descriptor
        cbs = {}
        for slot, block in enumerate(refl.constantBlocks):
            with contextlib.suppress(Exception):
                cbs[block.name] = pipe.GetConstantBlock(rd.ShaderStage.Vertex, slot, 0).descriptor
        inputs = {i.name: i for i in pipe.GetVertexInputs()}
        vbs = pipe.GetVBuffers()
        ids_in = inputs.get("ATTRIBUTE13") or next(
            (i for i in inputs.values() if i.perInstance and i.format.Name() == "R32_UINT"), None
        )
        if "BoneMatrices" in srvs:
            kind = "skinned"
        elif "View_PrimitiveSceneData" in srvs and ids_in is not None:
            kind = "gpuscene"
        else:
            continue
        pos_in = inputs.get("ATTRIBUTE0")
        if pos_in is None or pos_in.format.Name() != "R32G32B32_FLOAT":
            continue
        e = a.eventId
        prefix = "d%d_" % e
        vb0 = vbs[pos_in.vertexBuffer]
        write(
            prefix + "pos.bin",
            controller.GetBufferData(vb0.resourceId, vb0.byteOffset + pos_in.byteOffset, vb0.byteSize),
        )
        record = {
            "eid": e,
            "kind": kind,
            "numIndices": int(a.numIndices),
            "numInstances": int(a.numInstances),
            "indexOffset": int(a.indexOffset),
            "baseVertex": int(a.baseVertex),
            "instanceOffset": int(getattr(a, "instanceOffset", 0)),
            "posResource": int(vb0.resourceId),
            "posOffset": int(vb0.byteOffset),
            "posStride": int(vb0.byteStride),
            "vertices": int(vb0.byteSize) // max(int(vb0.byteStride), 1),
        }
        if kind == "skinned":
            idx_in, w_in = inputs["ATTRIBUTE3"], inputs["ATTRIBUTE4"]
            vb3 = vbs[idx_in.vertexBuffer]
            write(prefix + "skin.bin", controller.GetBufferData(vb3.resourceId, vb3.byteOffset, vb3.byteSize))
            record.update(
                {
                    "skinStride": int(vb3.byteStride),
                    "indexAt": int(idx_in.byteOffset),
                    "weightAt": int(w_in.byteOffset),
                    "indexFormat": idx_in.format.Name(),
                    "weightFormat": w_in.format.Name(),
                }
            )
            # Eight influences: ATTRIBUTE14/15 (the extra indices and weights) at their own offsets; with four they
            # alias ATTRIBUTE3/4.
            extra_i, extra_w = inputs.get("ATTRIBUTE14"), inputs.get("ATTRIBUTE15")
            if (
                extra_i is not None
                and extra_w is not None
                and extra_i.used
                and (int(extra_i.byteOffset), int(extra_w.byteOffset)) != (int(idx_in.byteOffset), int(w_in.byteOffset))
            ):
                record.update({"extraIndexAt": int(extra_i.byteOffset), "extraWeightAt": int(extra_w.byteOffset)})
            b = srvs["BoneMatrices"]
            write(prefix + "bones.bin", controller.GetBufferData(b.resource, b.byteOffset, b.byteSize))
            p = cbs["Primitive"]
            write(prefix + "prim.bin", controller.GetBufferData(p.resource, p.byteOffset, 256))
            record.update({"primResource": int(p.resource), "primOffset": int(p.byteOffset)})
        else:
            id_in = ids_in
            assert id_in is not None
            vb1 = vbs[id_in.vertexBuffer]
            first = vb1.byteOffset + int(getattr(a, "instanceOffset", 0)) * vb1.byteStride + id_in.byteOffset
            write(
                prefix + "ids.bin",
                controller.GetBufferData(vb1.resourceId, first, int(a.numInstances) * vb1.byteStride),
            )
            record["idStride"] = int(vb1.byteStride)
            if manifest["scene"] is None:
                s = srvs["View_PrimitiveSceneData"]
                write("scene.bin", controller.GetBufferData(s.resource, s.byteOffset, s.byteSize))
                manifest["scene"] = {"resource": int(s.resource), "bytes": int(s.byteSize)}
        if manifest["view"] is None:
            v = cbs["View"]
            write("view.bin", controller.GetBufferData(v.resource, v.byteOffset, 4096))
            manifest["view"] = {"resource": int(v.resource), "offset": int(v.byteOffset)}
        ib = pipe.GetIBuffer()
        record["indexStride"] = int(ib.byteStride)
        record["ibResource"] = int(ib.resourceId)
        record["ibOffset"] = int(ib.byteOffset)
        write(
            prefix + "idx.bin",
            controller.GetBufferData(
                ib.resourceId, ib.byteOffset + a.indexOffset * ib.byteStride, a.numIndices * ib.byteStride
            ),
        )
        manifest["draws"].append(record)
        if not CLIP:
            continue
        # The vertex shader's output: clip positions (the first 16 bytes of each output vertex) for every index.
        mesh = controller.GetPostVSData(0, 0, rd.MeshDataStage.VSOut)
        vdata = bytes(controller.GetBufferData(mesh.vertexResourceId, mesh.vertexByteOffset, mesh.vertexByteSize))
        idata = bytes(controller.GetBufferData(mesh.indexResourceId, mesh.indexByteOffset, mesh.indexByteSize))
        stride, istride = int(mesh.vertexByteStride), int(mesh.indexByteStride)
        clip = bytearray()
        for i in range(int(a.numIndices)):
            v = int.from_bytes(idata[i * istride : (i + 1) * istride], "little") + int(mesh.baseVertex)
            clip += vdata[v * stride : v * stride + 16]
        write(prefix + "clip.bin", clip)
    with open(os.path.join(OUT_DIR, "manifest.json"), "w", encoding="utf-8") as f:
        json.dump(manifest, f, indent=1)
    # The same for tests/draws_test.cpp, a draw a line: eid kind (1 skinned, 2 GPU scene) indices instances
    # index_offset base_vertex vertices pos_offset index_stride ib_offset skin_stride index_at weight_at
    # extra_index_at extra_weight_at (255: none) id_stride
    with open(os.path.join(OUT_DIR, "manifest.txt"), "w", encoding="utf-8") as f:
        for d in manifest["draws"]:
            skinned = d["kind"] == "skinned"
            f.write(
                " ".join(
                    str(v)
                    for v in (
                        d["eid"],
                        1 if skinned else 2,
                        d["numIndices"],
                        d["numInstances"],
                        d["indexOffset"],
                        d["baseVertex"],
                        d["vertices"],
                        d["posOffset"],
                        d["indexStride"],
                        d["ibOffset"],
                        d.get("skinStride", 0),
                        d.get("indexAt", 0),
                        d.get("weightAt", 0),
                        d.get("extraIndexAt", 255),
                        d.get("extraWeightAt", 255),
                        d.get("idStride", 0),
                    )
                )
                + "\n"
            )
    with open(os.path.join(OUT_DIR, "identity.txt"), "w", encoding="utf-8") as f:
        for d in manifest["draws"]:
            f.write(
                "%d %d %d %d %d %d\n"
                % (
                    d["eid"],
                    d.get("primResource", 0),
                    d.get("primOffset", 0),
                    d["ibResource"],
                    d["ibOffset"] + d["indexOffset"] * d["indexStride"],
                    d["numIndices"],
                )
            )
    controller.Shutdown()
    cap.Shutdown()


try:
    main()
except Exception:
    with open(os.path.join(OUT_DIR, "export.error.txt"), "w") as f:
        f.write(traceback.format_exc())
os._exit(0)
