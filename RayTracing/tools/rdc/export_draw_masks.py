"""The masks of the masked characters and props of the base pass or the sun's shadow passes, for the offline tests
(RenderDoc's embedded Python): per draw whose pixel shader reads Material_Texture2D_5 as a BC4 texture, its first UV
channel (the UV the game's shadow pass tests the mask at) and the mask's mip whose larger side is at most 512 texels
(the add-on copies masks to a 512 x 512 grid; a smaller texture's mip 0). A character's UVs are a vertex stream
(ATTRIBUTE5, R16G16_FLOAT); a prop's vertex shader fetches them from LocalVF_VertexFetch_TexCoordBuffer by the constants
in LocalVF.

Run with ..\\tools\\rdc.sh tools/export_draw_masks.py and:
  RDC_FILE   path to the .rdc capture
  RDC_OUT    the draws reference folder (tools/export_draws_reference.py's)
  RDC_FIRST, RDC_LAST   the event range (Kalm's base pass draws: 12323-13958; its cascades: 8912-11031)
  RDC_EIDS   instead of a range: the draws' events, comma-separated
Writes per such draw d<eid>_uv.bin (a character's: the vertex buffer view of ATTRIBUTE5 from its offset in the vertex)
and d<eid>_mask.bin (the mip's BC4 blocks, row after row), and masks.txt: per draw the event, the UV stride (0: a
prop's), the mip's width and height, the mip level and the texture's mip 0 width and height. A prop's also
d<eid>_fetch.bin (the buffer's view), d<eid>_factory.bin (LocalVF, 256 bytes) and d<eid>_texcoord.bin (the TEXCOORD0 its
vertex shader wrote for each index, float2), and fetch.txt: per prop the event and the view's DXGI format.
models.txt: per draw of the base pass, masked or not, the event, the shading model its pixel shader writes (0: not
found) and whether it throws pixels away by such a mask: what tells hair from cloth and fur, and people from things
(src/geometry/draw_pipelines.hpp, DrawLayout::model).
strands.txt: per such character's draw that a second texture cuts out too (DrawLayout::strands; the texture by its name,
as tests/draw_pipelines_test.cpp finds it): the event, how far behind a vertex's first UVs those for it are, and the two
exported mips' widths and heights: d<eid>_where.bin, where the strands are, and d<eid>_strands.bin, the atlas.
"""

import os
import re
import traceback

import renderdoc as rd

CAPTURE = os.environ["RDC_FILE"]
OUT_DIR = os.environ["RDC_OUT"]
EIDS = {int(e) for e in os.environ.get("RDC_EIDS", "").split(",") if e}
FIRST = min(EIDS) if EIDS else int(os.environ["RDC_FIRST"])
LAST = max(EIDS) if EIDS else int(os.environ["RDC_LAST"])
DXGI = {"R32G32_FLOAT": 16, "R16G16_FLOAT": 34}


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


def output_offset(refl, name):
    """Where RenderDoc puts a vertex shader output in a post-transform vertex: the position first, the rest packed in
    the signature's order."""
    at = 0
    for s in sorted(refl.outputSignature, key=lambda s: s.systemValue != rd.ShaderBuiltin.Position):
        if s.semanticIdxName == name:
            return at
        at += 4 * int(s.compCount)
    return None


def written_model(text):
    """The shading model a base pass's pixel shader writes, from RenderDoc's text of it: (model | marks) / 255 in the
    fourth G-buffer target's alpha (draw_pipelines.cpp, WrittenModel, reads the same from DXC's)."""

    def right_of(name):
        m = re.search(r"\b" + re.escape(name) + r" = (.*?);?\s*(?://.*)?$", text, re.M) if name else None
        return m.group(1) if m else ""

    def last_name(value):
        names = re.findall(r"_\d+", value)
        return names[-1] if names else ""

    whole = right_of(last_name(right_of("_OUT.SV_Target2.w")))
    bits = right_of(last_name(right_of(last_name(whole))))
    m = re.search(r"\| (\d+)", bits)
    return int(m.group(1)) & 15 if m and "0.0039" in whole else 0


def write_fetched(controller, pipe, a):
    """A prop's UVs as its vertex shader fetches them, and as it wrote them. The view's DXGI format, or None."""
    refl = pipe.GetShaderReflection(rd.ShaderStage.Vertex)
    e = a.eventId
    view = None
    for used in pipe.GetReadOnlyResources(rd.ShaderStage.Vertex, True):
        i = used.access.index
        names = refl.readOnlyResources
        if 0 <= i < len(names) and names[i].name == "LocalVF_VertexFetch_TexCoordBuffer":
            view = used.descriptor
    blocks = [i for i, b in enumerate(refl.constantBlocks) if b.name == "LocalVF"]
    at = [o for o in (output_offset(refl, n) for n in ("TEXCOORD0", "TEXCOORD")) if o is not None]
    if view is None or not blocks or not at or view.format.Name() not in DXGI:
        return None
    write("d%d_fetch.bin" % e, controller.GetBufferData(view.resource, view.byteOffset, view.byteSize))
    factory = pipe.GetConstantBlock(rd.ShaderStage.Vertex, blocks[0], 0).descriptor
    write("d%d_factory.bin" % e, controller.GetBufferData(factory.resource, factory.byteOffset, 256))
    controller.SetFrameEvent(e, True)
    mesh = controller.GetPostVSData(0, 0, rd.MeshDataStage.VSOut)
    vertices = bytes(controller.GetBufferData(mesh.vertexResourceId, mesh.vertexByteOffset, mesh.vertexByteSize))
    indices = bytes(controller.GetBufferData(mesh.indexResourceId, mesh.indexByteOffset, mesh.indexByteSize))
    stride, size = int(mesh.vertexByteStride), int(mesh.indexByteStride)
    out = bytearray()
    for i in range(int(a.numIndices)):
        v = int.from_bytes(indices[i * size : (i + 1) * size], "little") + int(mesh.baseVertex)
        out += vertices[v * stride + at[0] : v * stride + at[0] + 8]
    write("d%d_texcoord.bin" % e, out)
    return DXGI[view.format.Name()]


def write_mask(controller, texture, name):
    """The mip whose larger side is at most 512 texels, its BC4 blocks into the file: its width, height and level."""
    mip = 0
    while max(texture.width >> mip, texture.height >> mip) > 512 and mip + 1 < texture.mips:
        mip += 1
    write(name, controller.GetTextureData(texture.resourceId, rd.Subresource(mip, 0, 0)))
    return max(texture.width >> mip, 1), max(texture.height >> mip, 1), mip


def main():
    cap = rd.OpenCaptureFile()
    if not ok(cap.OpenFile(CAPTURE, "", None)):
        raise RuntimeError("OpenFile failed")
    status, controller = cap.OpenCapture(rd.ReplayOptions(), None)
    if not ok(status):
        raise RuntimeError("OpenCapture failed")
    textures = {int(t.resourceId): t for t in controller.GetTextures()}
    actions = [
        a
        for a in all_actions(controller.GetRootActions(), [])
        if FIRST <= a.eventId <= LAST
        and (not EIDS or a.eventId in EIDS)
        and (a.flags & rd.ActionFlags.Drawcall)
        and (a.flags & rd.ActionFlags.Indexed)
        and not (a.flags & rd.ActionFlags.MeshDispatch)
    ]
    lines, fetched, left_out, models, strands, written = [], [], [], [], [], {}
    for a in actions:
        controller.SetFrameEvent(a.eventId, False)
        pipe = controller.GetPipelineState()
        # A base pass draw (the G-buffer: four or more targets) or a shadow pass's (its vertex shader binds
        # ShadowDepthPass, no colour target).
        vrefl = pipe.GetShaderReflection(rd.ShaderStage.Vertex)
        shadow = vrefl is not None and any(c.name == "ShadowDepthPass" for c in vrefl.constantBlocks)
        if not shadow and sum(1 for t in pipe.GetOutputTargets() if int(t.resource) != 0) < 4:
            continue
        prefl = pipe.GetShaderReflection(rd.ShaderStage.Pixel)
        if prefl is None:
            continue
        names = [r.name for r in prefl.readOnlyResources]
        bound = {
            names[used.access.index]: textures.get(int(used.descriptor.resource))
            for used in pipe.GetReadOnlyResources(rd.ShaderStage.Pixel, True)
            if 0 <= used.access.index < len(names)
        }
        mask = bound.get("Material_Texture2D_5")
        e = a.eventId
        if not shadow:
            shader = int(prefl.resourceId)
            if shader not in written:
                text = controller.DisassembleShader(pipe.GetGraphicsPipelineObject(), prefl, "")
                written[shader] = (written_model(text), int("Discard(" in text and mask is not None))
            models.append("%d %d %d" % (e, *written[shader]))
        if mask is None:
            continue
        if mask.format.Name() != "BC4_UNORM":
            left_out.append("%d mask %s" % (e, mask.format.Name()))
            continue
        inputs = {i.name: i for i in pipe.GetVertexInputs()}
        uv = inputs.get("ATTRIBUTE5")
        uv_stride = 0
        if uv is not None and uv.format.Name() == "R16G16_FLOAT":
            vb = pipe.GetVBuffers()[uv.vertexBuffer]
            uv_stride = int(vb.byteStride)
            write(
                "d%d_uv.bin" % e,
                controller.GetBufferData(vb.resourceId, vb.byteOffset + uv.byteOffset, vb.byteSize - uv.byteOffset),
            )
        else:
            view_format = write_fetched(controller, pipe, a)
            if view_format is None:
                left_out.append("%d no UVs found" % e)
                continue
            fetched.append("%d %d" % (e, view_format))
        size = write_mask(controller, mask, "d%d_mask.bin" % e)
        lines.append("%d %d %d %d %d %d %d" % (e, uv_stride, *size, mask.width, mask.height))
        where = bound.get("Material_Texture2D_8")
        atlas = bound.get("Material_Texture2D_21", bound.get("Material_Texture2D_20"))
        behind = inputs.get("ATTRIBUTE7")
        named = where is not None and atlas is not None
        if named and uv_stride != 0 and uv is not None and behind is not None:
            if behind.vertexBuffer != uv.vertexBuffer or {where.format.Name(), atlas.format.Name()} != {"BC4_UNORM"}:
                left_out.append("%d strands %s, %s" % (e, where.format.Name(), atlas.format.Name()))
            else:
                sizes = (
                    *write_mask(controller, where, "d%d_where.bin" % e)[:2],
                    *write_mask(controller, atlas, "d%d_strands.bin" % e)[:2],
                )
                strands.append("%d %d %d %d %d %d" % (e, behind.byteOffset - uv.byteOffset, *sizes))
    for name, rows in (
        ("masks.txt", lines),
        ("fetch.txt", fetched),
        ("masks_left_out.txt", left_out),
        ("models.txt", models),
        ("strands.txt", strands),
    ):
        with open(os.path.join(OUT_DIR, name), "w") as f:
            f.write("".join(row + "\n" for row in rows))
    controller.Shutdown()
    cap.Shutdown()


try:
    main()
except Exception:
    with open(os.path.join(OUT_DIR, "draw_masks.error.txt"), "w") as f:
        f.write(traceback.format_exc())
os._exit(0)
