"""Static DXIL efficiency checker for compiled RayTracing shaders.

Reads the DXIL disassembly embedded by DXC (`-Fh`) inside `#if 0 ... #endif` in
RayTracing/build/shaders/k*.h and reports GPU performance indicators:
  - `alloca` local arrays (potential register spills to local VRAM / wave occupancy drops)
  - `double` (f64) ALU operations (1/32-1/64 throughput on consumer GeForce GPUs)
  - RayQuery trace calls, buffer/texture loads, and total IR instruction count

Usage:
  python RayTracing/tools/check_shaders.py [--all] [--max-alloca BYTES] [--fail-on-f64] [PATTERN ...]
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path
from typing import Any

# Hot shipping shaders checked by default (pass --all for every compiled shader header).
HOT_SHADERS = (
    "kSunPS",
    "kAoPS",
    "kLocalShadowPS",
    "kLocalCompositePS",
    "kDirectLightPT",
    "kMeshletClear",
    "kMeshletDecode",
    "kMeshletStart",
    "kMeshletPlace",
    "kMeshletGather",
    "kGiLevel",
    "kProbeTrace",
    "kProbeBlend",
    "kProbeAsked",
    "kProbeSample",
    "kProbePixel",
    "kProbePixel1",
    "kPathIndirectBase",
    "kPathIndirectCut",
    "kPathIndirectPairs",
    "kPathIndirectSpec",
    "kPathIndirectChar",
    "kPrimePixels",
    "kPathAdded",
    "kProbePixelExtra",
    "kProbePixelExtra1",
    "kBounceList",
    "kMovingUpdate",
    "kPrimeCells",
    "kBounceUpdate",
    "kBounceEmissive",
    "kReflectRr",
    "kReflectRrChar",
    "kReflectShared",
    "kReflectList",
    "kReflectSharedChar",
    "kProbePixelCached",
    "kReflectHold",
    "kReflectRrOut",
    "kWaterReflect",
)

ALLOCA_RE = re.compile(r"alloca\s+\[(\d+)\s+x\s+([^\]]+)\]")
F64_RE = re.compile(r"\b(fadd|fsub|fmul|fdiv|frem|fcmp|fpext|fptrunc|sitofp|uitofp|fptosi|fptoui)\b[^\n]*\bdouble\b")
TRACE_RE = re.compile(r"@dx\.op\.rayQuery_TraceRayInline\b")
LOAD_RE = re.compile(r"@dx\.op\.(rawBufferLoad|bufferLoad|textureLoad|sample\w*)\b")
BYTE_RE = re.compile(r"0x[0-9a-fA-F]{2}")


def elem_bytes(ty: str) -> int:
    t = ty.strip()
    if "double" in t or "i64" in t:
        return 8
    if "half" in t or "i16" in t:
        return 2
    if "i8" in t:
        return 1
    return 4


def analyze_header(header: Path) -> dict[str, Any]:
    text = header.read_text(encoding="utf-8", errors="ignore")
    endif = text.find("#endif")
    ir = text[:endif] if endif != -1 else ""
    body = text[endif:] if endif != -1 else text
    brace = body.find("{")
    payload = bytes(int(token, 16) for token in BYTE_RE.findall(body[brace:])) if brace != -1 else b""
    byte_count = len(payload)
    if (
        not re.search(r"^define void @", ir, re.MULTILINE)
        or not payload.startswith(b"DXBC")
        or byte_count < 32
        or int.from_bytes(payload[24:28], "little") != byte_count
        or "};" not in body
    ):
        raise ValueError(f"{header.name}: missing disassembly or malformed shader container")

    def word(offset: int) -> int:
        return int.from_bytes(payload[offset : offset + 4], "little")

    parts = word(28)
    invalid = ValueError(f"{header.name}: invalid DXIL chunk table or program")
    if not 0 < parts <= (byte_count - 32) // 4:
        raise invalid
    program = False
    end = 32 + 4 * parts
    for index in range(parts):
        start = word(32 + 4 * index)
        if start < end or start + 8 > byte_count:
            raise invalid
        size = word(start + 4)
        end = start + 8 + size
        if end > byte_count:
            raise invalid
        if payload[start : start + 4] == b"DXIL":
            bitcode = start + 16 + word(start + 24)
            if (
                size < 24
                or word(start + 12) * 4 != size
                or payload[start + 16 : start + 20] != b"DXIL"
                or bitcode < start + 32
                or bitcode + word(start + 28) > end
                or word(start + 28) < 4
                or payload[bitcode : bitcode + 4] != b"BC\xc0\xde"
            ):
                raise invalid
            program = True
    if not program:
        raise invalid

    allocas: list[tuple[int, str]] = []
    for n_str, ty in ALLOCA_RE.findall(ir):
        allocas.append((int(n_str) * elem_bytes(ty), f"[{n_str} x {ty.strip()}]"))
    f64_ops = len(F64_RE.findall(ir))
    traces = len(TRACE_RE.findall(ir))
    loads = len(LOAD_RE.findall(ir))
    insts = sum(1 for ln in ir.splitlines() if ln.startswith("  ") and not ln.startswith("  ;") and "=" in ln)
    return {
        "name": header.stem,
        "dxil_kb": byte_count / 1024.0,
        "insts": insts,
        "traces": traces,
        "loads": loads,
        "f64": f64_ops,
        "alloca_bytes": sum(b for b, _ in allocas),
        "allocas": allocas,
    }


def check_decode_steps(folder: Path) -> bool:
    """A breadcrumb is useful only when the compiler kept the game's streams separate."""
    expected = {
        "Indices": {"MeshletsSRVs", "UniqueVertexIndicesSRVs", "PrimitiveIndicesSRVs"},
        "Positions": {"PositionsSRVs"},
        "Uvs": {"TexcoordsSRVs"},
        "Publish": set(),
        "Inspect": set(),
        "Owned": {"OwnedUvSRVs"},
    }
    ok = True
    for kind in ("Base", "ShadowMesh"):
        for step, names in expected.items():
            header = folder / f"kSurvey{kind}{step}.h"
            ir = header.read_text(encoding="utf-8", errors="ignore") if header.is_file() else ""
            actual = set(re.findall(r"^;\s+(\w+SRVs)\s+texture\b", ir, re.MULTILINE))
            if step == "Owned":
                # The private signature can only see the requests and its own typed table.
                srvs = set(re.findall(r"^;\s+(\w+)\s+texture\b", ir, re.MULTILINE))
                private = re.search(
                    r"^;\s+OwnedUvSRVs\s+texture\s+f32\s+buf\s+T\d+\s+t0,space100\s*unbounded", ir, re.MULTILINE
                )
                load = re.search(r"call .*@dx\.op\.bufferLoad\.f32\(", ir)
                if srvs != {"Requests", "OwnedUvSRVs"} or not private or not load:
                    print(f"{header.name} must load a private typed table in space 100", file=sys.stderr)
                    ok = False
            if not ir or actual != names:
                print(f"{header.name} should bind {sorted(names)}, found {sorted(actual)}", file=sys.stderr)
                ok = False
    return ok


def main() -> int:
    parser = argparse.ArgumentParser(description="Static DXIL shader efficiency checker")
    parser.add_argument("--all", action="store_true", help="Check every compiled shader header")
    parser.add_argument(
        "--shader-dir",
        type=Path,
        default=None,
        help="Directory holding compiled k*.h headers (defaults to RayTracing/build/shaders or build/RayTracing/shaders)",
    )
    parser.add_argument("--max-alloca", type=int, default=256, help="Warn/fail if alloca bytes exceed N (default 256)")
    parser.add_argument("--fail-on-f64", action="store_true", help="Exit non-zero if any double (f64) ops exist")
    parser.add_argument(
        "--quiet", "-q", action="store_true", help="Print one summary line on pass, only failing rows on failure"
    )
    parser.add_argument("patterns", nargs="*", help="Optional substring filters on shader symbol names")
    args = parser.parse_args()

    rt_dir = Path(__file__).resolve().parents[1]
    repo_dir = rt_dir.parent
    if args.shader_dir is not None:
        shader_dir = args.shader_dir
    elif (rt_dir / "build" / "shaders").exists():
        shader_dir = rt_dir / "build" / "shaders"
    else:
        shader_dir = repo_dir / "build" / "RayTracing" / "shaders"
    if not shader_dir.exists():
        print(f"No compiled shaders in {shader_dir}; run build.ps1 or RayTracing/build.ps1 first.", file=sys.stderr)
        return 2

    required = {
        "NpcMotion": ("kFgExtractUIAlpha", "kRrGuides", "kRrShowGuide"),
        "VegetationAndHairFix": ("kSoftLight", "kSoftDownsample", "kSoftResolve", "kSoftFinish"),
    }.get(shader_dir.parent.name, HOT_SHADERS)
    if not args.patterns:
        missing = [name for name in required if not (shader_dir / f"{name}.h").is_file()]
        if missing:
            print(f"Missing required shaders: {', '.join(missing)}", file=sys.stderr)
            return 2
    if args.all or args.patterns:
        headers = sorted(shader_dir.glob("k*.h"))
        if args.patterns:
            headers = [h for h in headers if any(p.lower() in h.stem.lower() for p in args.patterns)]
    else:
        headers = [shader_dir / f"{name}.h" for name in required]

    if not headers:
        print("No matching shader headers found.", file=sys.stderr)
        return 2

    if not args.patterns and required is HOT_SHADERS and not check_decode_steps(shader_dir):
        return 1
    try:
        results = [analyze_header(h) for h in headers]
    except ValueError as error:
        print(error, file=sys.stderr)
        return 1
    results.sort(key=lambda r: (-r["alloca_bytes"], -r["f64"], -r["insts"]))
    rows: list[tuple[dict[str, Any], list[str], bool]] = []
    failed = False
    for r in results:
        notes: list[str] = []
        row_failed = False
        if r["f64"] > 0:
            notes.append(f"F64({r['f64']})")
            if args.fail_on_f64:
                row_failed = True
        if r["alloca_bytes"] > args.max_alloca:
            notes.append("SPILL: " + ", ".join(desc for _, desc in r["allocas"]))
            row_failed = True
        elif r["alloca_bytes"] > 0:
            notes.append(", ".join(desc for _, desc in r["allocas"]))
        if row_failed:
            failed = True
        rows.append((r, notes, row_failed))

    if args.quiet and not failed:
        max_alloca = max(r["alloca_bytes"] for r in results)
        total_f64 = sum(r["f64"] for r in results)
        print(f"ok: {len(results)} shader(s) ({total_f64} f64, max alloca {max_alloca} B)")
        return 0

    print(f"{'Shader':<24} {'DXIL KB':>7} {'IR ops':>7} {'Traces':>6} {'Loads':>6} {'f64':>4} {'Alloca B':>8}  Notes")
    print("-" * 86)
    for r, notes, row_failed in rows:
        if args.quiet and not row_failed:
            continue
        print(
            f"{r['name']:<24} {r['dxil_kb']:7.1f} {r['insts']:7d} {r['traces']:6d} {r['loads']:6d} "
            f"{r['f64']:4d} {r['alloca_bytes']:8d}  {'; '.join(notes)}"
        )
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
