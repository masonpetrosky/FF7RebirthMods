"""A compute dispatch of the game, as tools/rdc_meshdispatch.py dumped it with RDC_SAVETEX and RDC_SAVEBUF, made a plain
manifest the offline tests can run it from (tests/dispatch_harness.hpp): the game's shader with the game's root
signature, every descriptor at the table slot the game put it in, the root constant buffers, and the UAV it writes as
it was before.

export_dispatch_reference.py EID_DIR
  e.g. captures/composite_f8775/eid_14568 (the ambient composite, Kalm). Writes EID_DIR/manifest.txt:
  shader <file>                          the container the game created its pipeline with
  dispatch <x> <y> <z>
  table <param> <srv|uav|sampler|cbv> <base register> <count, 0 unbounded> <space>
  cbv <param> <register> <space> <file>   a root constant buffer (its bytes from the bound offset)
  texture <id> <dxgi format> <width> <height> <slices> <mips> <depth plane 0/1>
                                          its subresources in tex<id>_s<slice>_m<mip>.bin; depth plane 1: the saved
                                          D32S8 (8 bytes a texel), made an R32_FLOAT texture of its depth
  srv <param> <slot> texture <id> <dxgi view format> <2d|cube|cubearray|2darray> <first mip> <mips> <first slice> <slices>
  srv <param> <slot> buffer <file> <dxgi view format, 0 structured> <stride> <first element> <elements>
  uav <param> <slot> texture <id> <dxgi view format> <before file> <after file>
  sampler <param> <slot> <d3d12 filter> <address u> <v> <w> <max anisotropy> <min lod> <max lod> <mip bias>
  declared <param> <slot> <kind> <array 0/1>   every SRV and UAV the shader declares, by the HLSL type's name (Texture2D,
                                          TextureCube, TextureCubeArray, Texture2DArray, StructuredBuffer, Buffer,
                                          RWTexture2D): the kind of a slot the dispatch did not read (an array: its
                                          every slot from there)
  (DXGI and D3D12 enum values as numbers.) A binding the root signature has no slot for, or a format this script does
  not know, stops it with the reason.
"""
import json
import os
import re
import sys

# RenderDoc's format names -> DXGI_FORMAT values (dxgiformat.h).
DXGI = {
    "R16G16B16A16_TYPELESS": 9, "R16G16B16A16_FLOAT": 10, "R10G10B10A2_TYPELESS": 23, "R10G10B10A2_UNORM": 24,
    "R8G8B8A8_TYPELESS": 27, "R8G8B8A8_UNORM": 28, "R8G8B8A8_SRGB": 29, "R16G16_TYPELESS": 33, "R16G16_FLOAT": 34,
    "R16G16_UNORM": 35, "R32_TYPELESS": 39, "R32_FLOAT": 41, "R32_UINT": 42, "R32_SINT": 43, "R8_TYPELESS": 60,
    "R8_UNORM": 61, "B8G8R8A8_UNORM": 87, "B8G8R8A8_TYPELESS": 90, "B8G8R8A8_SRGB": 91, "BC6_TYPELESS": 94,
    "BC6_UFLOAT": 95, "BC6_SFLOAT": 96, "R11G11B10_FLOAT": 26, "R32G32B32A32_FLOAT": 2, "R32G32_FLOAT": 16,
    "R32G32_UINT": 17, "R16_FLOAT": 54, "R16_UNORM": 56, "Undefined": 0,
}
DEPTH = {"D32S8", "D32S8_TYPELESS"}
CATEGORY = {1: "cbv", 2: "sampler", 3: "srv", 4: "uav"}  # RenderDoc's DescriptorCategory
FILTER = {("Point", "Point", "Point"): 0x0, ("Point", "Point", "Linear"): 0x1, ("Linear", "Linear", "Point"): 0x14,
          ("Linear", "Linear", "Linear"): 0x15, ("Anisotropic", "Anisotropic", "Anisotropic"): 0x55,
          ("Anisotropic", "Anisotropic", "Linear"): 0x55}
ADDRESS = {"Wrap": 1, "Mirror": 2, "ClampEdge": 3, "ClampBorder": 4, "MirrorOnce": 5}
DIMENSION = {"Texture2D": "2d", "TextureCube": "cube", "TextureCubeArray": "cubearray", "Texture2DArray": "2darray"}


def fail(why):
    sys.exit("export_dispatch_reference: " + why)


def dxgi(name):
    if name not in DXGI:
        fail("format %s not known" % name)
    return DXGI[name]


def main():  # noqa: C901
    if len(sys.argv) != 2:
        fail(__doc__)
    folder = os.path.abspath(sys.argv[1])
    shader_text = open(os.path.join(folder, "shader_Compute.txt"), encoding="utf-8").read()
    # The shader's declarations: name -> (kind letter, register, space, type)
    declared = {}
    arrays = set()
    for m in re.finditer(r"^(\S+(?:<[^>]*>)?)\s+(\S+?)(\[\])?\s*:\s*register\(([tusb])(\d+), space(\d+)\);", shader_text,
                         re.M):
        declared[m.group(2)] = (m.group(4), int(m.group(5)), int(m.group(6)), m.group(1).split("<")[0])
        if m.group(3):
            arrays.add(m.group(2))
    for m in re.finditer(r"^cbuffer (\S+) : register\(b(\d+), space(\d+)\)", shader_text, re.M):
        declared[m.group(1)] = ("b", int(m.group(2)), int(m.group(3)), "cbuffer")
    state = open(os.path.join(folder, "state.txt"), encoding="utf-8").read()
    dims = re.search(r"dispatchDimension = \((\d+), (\d+), (\d+)\)", state)
    assert dims is not None
    bindings = json.load(open(os.path.join(folder, "bindings.json")))
    root = json.load(open(os.path.join(folder, "rootsig.json")))
    samplers = json.load(open(os.path.join(folder, "samplers_Compute.json")))
    lines = ["shader %s" % os.path.join(folder, "shader_Compute.bin"),
             "dispatch %s %s %s" % dims.groups()]
    tables = []  # (param, category, base, count, space)
    root_cbvs = []  # (param, register, space)
    for i, p in enumerate(root["parameters"]):
        ranges = p.get("tableRanges") or []
        if ranges:
            for r in ranges:
                count = int(r["count"])
                tables.append((i, CATEGORY[int(r["category"])], int(r["baseRegister"]),
                               0 if count == 0xFFFFFFFF else count, int(r["space"])))
                lines.append("table %d %s %d %d %d" % tables[-1])
        elif not p.get("constants"):
            root_cbvs.append((i, int(p["reg"]), int(p["space"])))

    def slot_of(kind, register, space, element):
        for param, category, base, count, sp in tables:
            if category == kind and sp == space and register >= base and (count == 0 or register < base + count):
                return param, register - base + element
        fail("no %s table holds register %d space %d" % (kind, register, space))

    for b in bindings:
        if b["kind"] == "CBV":
            letter, register, space, _ = declared[b["name"]]
            param = [c[0] for c in root_cbvs if c[1] == register and c[2] == space]
            if not param:
                fail("no root constant buffer at b%d space%d" % (register, space))
            lines.append("cbv %d %d %d %s" % (param[0], register, space, os.path.join(folder, b["file"])))
    textures = {}
    for b in bindings:
        if b["kind"] not in ("SRV", "UAV"):
            continue
        letter, register, space, decl_type = declared[b["name"]]
        kind = "srv" if b["kind"] == "SRV" else "uav"
        param, slot = slot_of(kind, register, space, int(b.get("element") or 0))
        view = b.get("view", {})
        rid = int(b["resource"])
        if b.get("file", "").startswith("tex"):
            info = json.load(open(os.path.join(folder, "tex%d.json" % rid)))
            if rid not in textures:
                depth = info["format"] in DEPTH
                textures[rid] = "texture %d %d %d %d %d %d %d" % (
                    rid, 41 if depth else dxgi(info["format"]), info["width"], info["height"],
                    max(info["arraysize"], 1), max(info["mips"], 1), 1 if depth else 0)
            view_format = 41 if b["format"] in DEPTH else dxgi(b["format"])
            if kind == "srv":
                if decl_type not in DIMENSION:
                    fail("%s: a %s view is not known" % (b["name"], decl_type))
                lines.append("srv %d %d texture %d %d %s %d %d %d %d" % (
                    param, slot, rid, view_format, DIMENSION[decl_type], view.get("firstMip", 0),
                    view.get("numMips", 1), view.get("firstSlice", 0), view.get("numSlices", 1)))
            else:
                before = os.path.join(folder, "before", "tex%d_s0_m0.bin" % rid)
                after = os.path.join(folder, "tex%d_s0_m0.bin" % rid)
                lines.append("uav %d %d texture %d %d %s %s" % (param, slot, rid, view_format, before, after))
        elif b.get("file", "").startswith("buf"):
            if kind != "srv":
                fail("%s: a buffer UAV is not supported yet" % b["name"])
            stride = int(view.get("elementByteSize", 4)) or 4
            offset, size = int(b["byteOffset"]), int(b["byteSize"])
            # The view's kind as the shader declares it: a StructuredBuffer<int> the game views as R32_UINT (RenderDoc
            # says) is read as structured (GPU-based validation says so), a Buffer<> typed.
            structured = decl_type == "StructuredBuffer"
            fmt = 0 if structured or b["format"] == "Undefined" else dxgi(b["format"])
            lines.append("srv %d %d buffer %s %d %d %d %d" % (param, slot, os.path.join(folder, b["file"]), fmt, stride,
                                                               offset // stride, size // stride))
        else:
            fail("%s: resource %d was not saved (RDC_SAVETEX and RDC_SAVEBUF)" % (b["name"], rid))
    for s in samplers:
        letter, register, space, _ = declared[s["name"]]
        param, slot = slot_of("sampler", register, space, int(s.get("element") or 0))
        key = (s["minify"], s["magnify"], s["mip"])
        if key not in FILTER or s["function"] != "Normal":
            fail("sampler %s: filter %s %s not known" % (s["name"], key, s["function"]))
        max_lod = min(float(s["maxLOD"]), 3.402823466e38)
        lines.append("sampler %d %d %d %d %d %d %g %g %.9g %g" % (
            param, slot, FILTER[key], ADDRESS[s["addressU"]], ADDRESS[s["addressV"]], ADDRESS[s["addressW"]],
            float(s["maxAnisotropy"]), float(s["minLOD"]), max_lod, float(s["mipBias"])))
    for name, (letter, register, space, decl_type) in sorted(declared.items()):
        if letter not in ("t", "u"):
            continue
        param, slot = slot_of("srv" if letter == "t" else "uav", register, space, 0)
        lines.append("declared %d %d %s %d" % (param, slot, decl_type, 1 if name in arrays else 0))
    lines[2:2] = sorted(textures.values())
    with open(os.path.join(folder, "manifest.txt"), "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
    print("manifest: %d lines, %d textures, %d bindings" % (len(lines), len(textures), len(bindings)))


main()
