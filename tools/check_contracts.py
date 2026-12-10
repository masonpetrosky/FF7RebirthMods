"""Repo-wide static contract checker for FF7RebirthMods.

Checks structural invariants that are cheap to verify statically before building or launching the game:
  1. Architecture boundaries: mod src/ directories only share code through common/ (no cross-mod ../ includes).
  2. Key registry (docs/keys.md): no shipped .ini or C++ default binds forbidden keys (F3, F10, F11, F12,
     Home, Page Down, 228) and no two mods collide on the same non-zero shipped key.
  3. Shipped INI contract: each shipped .ini starts with [Section], has no duplicate keys, and every key
     is actually referenced by that mod's C++ sources.
  4. Shipping shader hygiene: every concrete shader() in RayTracing/CMakeLists.txt is #included by RayTracing/src/.
  5. Cross-addon links: every Link<*Fn> in common/links.hpp has a static_assert signature check in a mod.
  6. DRED crash markers: every enum value in RayTracing/src/gpu_crash.hpp has a MarkerName() case in gpu_crash.cpp.
  7. Context & map hygiene: CLAUDE.md files stay <= 60 lines, RayTracing/docs/state.md <= 40 lines, and every path
     listed in RayTracing/docs/map.md and tools/README.md exists on disk.
  8. Disk writes off the game's threads: no add-on source calls reshade::log::message or WritePrivateProfileString*
     itself. They go through Part::Log, Part::WriteIniString and Part::SaveIniString (common/part.hpp), so the
     add-on's background queue (common/background.hpp) can take a render callback's writes: a log line written in
     one cost 5-15 ms of a frame while the game streamed (2026-12-09).

Usage:
  python tools/check_contracts.py
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

import frame_spikes

ROOT = Path(__file__).resolve().parents[1]

MODS: list[tuple[str, str, str]] = [
    ("Anisotropic", "Anisotropic/src", "Anisotropic/config/FF7RebirthAnisotropic.ini"),
    ("FrameLimit", "FrameLimit/src", "FrameLimit/config/FF7RebirthFrameLimit.ini"),
    ("NpcMotion", "NpcMotion/src", "NpcMotion/config/FF7RebirthNpcMotion.ini"),
    (
        "VegetationAndHairFix",
        "VegetationAndHairFix/src",
        "VegetationAndHairFix/config/FF7RebirthVegetationAndHairFix.ini",
    ),
    ("RayTracing", "RayTracing/src", "RayTracing/FF7RebirthRayTracing.ini"),
    ("StreamingFix", "StreamingFix/src", "StreamingFix/config/FF7RebirthStreamingFix.ini"),
]

# Reserved by Windows, Steam, game, ReShade, or dropped by perf_session.py (docs/keys.md).
FORBIDDEN_VK: dict[int, str] = {
    34: "Page Down (ReShade screenshot)",
    36: "Home (ReShade overlay)",
    114: "F3 (game)",
    121: "F10 (Windows menu key)",
    122: "F11 (game windowed toggle)",
    123: "F12 (Steam screenshot)",
    228: "228 (dropped by Windows when injected by perf_session.py)",
}

VK_MAP: dict[str, int] = {
    "VK_NEXT": 34,
    "VK_HOME": 36,
    "VK_INSERT": 45,
    "VK_DELETE": 46,
    "VK_F1": 112,
    "VK_F2": 113,
    "VK_F3": 114,
    "VK_F4": 115,
    "VK_F5": 116,
    "VK_F6": 117,
    "VK_F7": 118,
    "VK_F8": 119,
    "VK_F9": 120,
    "VK_F10": 121,
    "VK_F11": 122,
    "VK_F12": 123,
}

INCLUDE_RE = re.compile(r'^\s*#\s*include\s+[<"]([^>"]+)[>"]', re.M)
INI_KV_RE = re.compile(r"^([A-Za-z0-9_]+)\s*=\s*(.*)$")
CPP_KEY_DEFAULT_RE = re.compile(r'ReadIniInt\s*\(\s*L?"([A-Za-z0-9_]*Key)"\s*,\s*([A-Za-z0-9_]+)\s*\)')
SHADER_DECL_RE = re.compile(r"^\s*shader\(\s*([A-Za-z0-9_${}]+)\b", re.M)
SHADER_INC_RE = re.compile(r'#\s*include\s+"(k[A-Za-z0-9_]+)\.h"')
LINK_FN_RE = re.compile(r"using\s+([A-Za-z0-9_]+Fn)\s*=")
MAP_PATH_RE = re.compile(r"`((?:src|tools|docs)/[A-Za-z0-9_./-]+)`")

MAX_CLAUDE_LINES = 60
MAX_STATE_LINES = 40


def _parse_vk(token: str) -> int | None:
    t = token.strip()
    if t in VK_MAP:
        return VK_MAP[t]
    if t.isdigit():
        return int(t)
    if t.lower().startswith("0x"):
        try:
            return int(t, 16)
        except ValueError:
            return None
    return None


def check_include_boundaries() -> list[str]:
    errors: list[str] = []
    mod_names = {name for name, _, _ in MODS}
    for mod, src_rel, _ in MODS:
        src_dir = ROOT / src_rel
        for path in sorted(src_dir.iterdir()):
            if path.suffix not in (".cpp", ".hpp", ".h"):
                continue
            text = path.read_text(encoding="utf-8", errors="ignore")
            for inc in INCLUDE_RE.findall(text):
                norm = inc.replace("\\", "/")
                parts = [p for p in norm.split("/") if p not in ("", ".")]
                for part in parts:
                    if part in mod_names and part != mod:
                        errors.append(f'cross-mod include in {path.relative_to(ROOT)}: #include "{inc}"')
                        break
    return errors


def check_ini_and_keys() -> list[str]:
    errors: list[str] = []
    shipped_keys: dict[int, list[str]] = {}

    for mod, src_rel, ini_rel in MODS:
        ini_path = ROOT / ini_rel
        if not ini_path.exists():
            errors.append(f"missing shipped ini: {ini_rel}")
            continue
        lines = ini_path.read_text(encoding="utf-8", errors="ignore").splitlines()
        if not lines or not re.match(r"^\[.+\]$", lines[0].strip()):
            errors.append(f"{ini_rel}: line 1 must be a [Section] header (required by package.ps1)")

        src_dir = ROOT / src_rel
        src_corpus = "\n".join(
            p.read_text(encoding="utf-8", errors="ignore")
            for p in sorted(src_dir.iterdir())
            if p.suffix in (".cpp", ".hpp", ".h")
        )

        seen_keys: set[str] = set()
        for lineno, raw in enumerate(lines, 1):
            stripped = raw.strip()
            if not stripped or stripped.startswith(";") or stripped.startswith("["):
                continue
            m = INI_KV_RE.match(stripped)
            if not m:
                continue
            key, val = m.group(1), m.group(2).split(";", 1)[0].strip()
            if key in seen_keys:
                errors.append(f"{ini_rel}:{lineno}: duplicate INI key '{key}'")
            seen_keys.add(key)

            if f'"{key}"' not in src_corpus:
                errors.append(f"{ini_rel}:{lineno}: key '{key}' is not referenced in {src_rel}/")

            if key.endswith("Key"):
                vk = _parse_vk(val)
                if vk is not None and vk != 0:
                    if vk in FORBIDDEN_VK:
                        errors.append(f"{ini_rel}:{lineno}: {key}={vk} uses forbidden key {FORBIDDEN_VK[vk]}")
                    shipped_keys.setdefault(vk, []).append(f"{mod}:{key}")

        for key_name, default_tok in CPP_KEY_DEFAULT_RE.findall(src_corpus):
            vk = _parse_vk(default_tok)
            if vk is not None and vk in FORBIDDEN_VK:
                errors.append(
                    f"{src_rel}: default {key_name}={default_tok} ({vk}) uses forbidden key {FORBIDDEN_VK[vk]}"
                )

    for vk, owners in sorted(shipped_keys.items()):
        if len(owners) > 1:
            errors.append(f"shipped key conflict for VK {vk}: {', '.join(owners)}")

    return errors


def check_shipping_shaders() -> list[str]:
    errors: list[str] = []
    cmake_path = ROOT / "RayTracing" / "CMakeLists.txt"
    cmake_text = cmake_path.read_text(encoding="utf-8", errors="ignore")
    declared = [sym for sym in SHADER_DECL_RE.findall(cmake_text) if "$" not in sym]

    src_dir = ROOT / "RayTracing" / "src"
    included: set[str] = set()
    for p in src_dir.iterdir():
        if p.suffix in (".cpp", ".hpp", ".h"):
            included.update(SHADER_INC_RE.findall(p.read_text(encoding="utf-8", errors="ignore")))

    for sym in sorted(set(declared)):
        if sym not in included:
            errors.append(
                f"RayTracing/CMakeLists.txt: shipping shader({sym}) is never #included in RayTracing/src/ "
                "(move to test_shader() or delete)"
            )
    return errors


def check_links() -> list[str]:
    errors: list[str] = []
    links_path = ROOT / "common" / "links.hpp"
    link_types = LINK_FN_RE.findall(links_path.read_text(encoding="utf-8", errors="ignore"))
    all_cpp = "\n".join(
        p.read_text(encoding="utf-8", errors="ignore")
        for _, src_rel, _ in MODS
        for p in (ROOT / src_rel).iterdir()
        if p.suffix in (".cpp", ".hpp")
    )
    for fn_type in link_types:
        if f"ff7r::links::{fn_type}" not in all_cpp or "static_assert" not in all_cpp:
            errors.append(f"common/links.hpp: no static_assert check found for ff7r::links::{fn_type}")
    return errors


def check_dred_markers() -> list[str]:
    errors: list[str] = []
    hpp = (ROOT / "RayTracing" / "src" / "gpu_crash.hpp").read_text(encoding="utf-8", errors="ignore")
    cpp = (ROOT / "RayTracing" / "src" / "gpu_crash.cpp").read_text(encoding="utf-8", errors="ignore")
    enum_match = re.search(r"enum\s+class\s+Marker\s*:\s*uint8_t\s*\{([^}]+)\}", hpp, re.S)
    if not enum_match:
        return ["RayTracing/src/gpu_crash.hpp: could not locate enum class Marker"]
    enum_vals = {int(val): name for name, val in re.findall(r"\b(k[A-Za-z0-9_]+)\s*=\s*(\d+)", enum_match.group(1))}
    switch_match = re.search(r"const\s+char\*\s+MarkerName\s*\([^)]*\)\s*\{([^}]+)\}", cpp, re.S)
    if not switch_match:
        return ["RayTracing/src/gpu_crash.cpp: could not locate MarkerName()"]
    case_vals = {int(v) for v in re.findall(r"\bcase\s+(\d+)\s*:", switch_match.group(1))}
    for val, name in sorted(enum_vals.items()):
        if val not in case_vals:
            errors.append(f"RayTracing/src/gpu_crash.cpp: Marker::{name} ({val}) missing case in MarkerName()")
    for val in sorted(case_vals - set(enum_vals)):
        errors.append(f"RayTracing/src/gpu_crash.cpp: MarkerName() has case {val} with no Marker enum entry")
    return errors


DIRECT_WRITE_RE = re.compile(r"\b(reshade::log::message|WritePrivateProfileString[AW]?)\s*\(")


def check_disk_writes() -> list[str]:
    errors: list[str] = []
    folders = [src_rel for _, src_rel, _ in MODS] + ["Combined/src", "common"]
    for folder in folders:
        for path in sorted((ROOT / folder).iterdir()):
            if path.suffix not in (".cpp", ".hpp", ".h") or path.relative_to(ROOT).as_posix() == "common/part.hpp":
                continue
            lines = path.read_text(encoding="utf-8", errors="ignore").splitlines()
            for number, line in enumerate(lines, 1):
                found = DIRECT_WRITE_RE.search(line.split("//", 1)[0])
                if found:
                    errors.append(
                        f"{path.relative_to(ROOT).as_posix()}:{number}: calls {found.group(1)} itself; use Part::Log, "
                        "Part::WriteIniString or Part::SaveIniString (common/part.hpp)"
                    )
    return errors


def check_log_readers() -> list[str]:
    """A tool that reads a log line of an add-on's finds the words the source writes (a reworded line would leave the
    tool reading nothing, and saying nothing)."""
    errors: list[str] = []
    source = (ROOT / frame_spikes.SOURCE).read_text(encoding="utf-8", errors="ignore")
    joined = re.sub(r'"\s*\n\s*"', "", source)  # a format string's literals, one after the other
    for words in frame_spikes.WORDS:
        if words not in joined:
            errors.append(
                f"{frame_spikes.SOURCE}: the Frame spikes line no longer has {words!r} (tools/frame_spikes.py)"
            )
    found = frame_spikes.window(frame_spikes.sample())
    if found != {"late": 3, "presents": 3, "late ms": 37.0, "slowest": 39.3, "mean": 17.52}:
        errors.append(f"tools/frame_spikes.py: its reader does not read its own words' line: {found}")
    return errors


def check_doc_and_map_hygiene() -> list[str]:
    errors: list[str] = []
    claude_files = [ROOT / "CLAUDE.md", *sorted(ROOT.glob("*/CLAUDE.md"))]
    for path in claude_files:
        if not path.exists():
            continue
        n = len(path.read_text(encoding="utf-8", errors="ignore").splitlines())
        if n > MAX_CLAUDE_LINES:
            errors.append(f"{path.relative_to(ROOT)}: {n} lines exceeds {MAX_CLAUDE_LINES}-line context budget")

    state_path = ROOT / "RayTracing" / "docs" / "state.md"
    if state_path.exists():
        n = len(state_path.read_text(encoding="utf-8", errors="ignore").splitlines())
        if n > MAX_STATE_LINES:
            errors.append(f"RayTracing/docs/state.md: {n} lines exceeds {MAX_STATE_LINES}-line budget")

    indexed_docs = [
        (ROOT / "RayTracing" / "docs" / "map.md", ROOT / "RayTracing"),
        (ROOT / "tools" / "README.md", ROOT),
    ]
    for doc_path, base_dir in indexed_docs:
        if not doc_path.exists():
            errors.append(f"missing index doc: {doc_path.relative_to(ROOT)}")
            continue
        text = doc_path.read_text(encoding="utf-8", errors="ignore")
        for ref in sorted(set(MAP_PATH_RE.findall(text))):
            if "*" in ref:
                continue
            target = base_dir / ref.rstrip("/")
            if not target.exists():
                errors.append(f"{doc_path.relative_to(ROOT)}: referenced path `{ref}` does not exist")
    return errors


def main() -> int:
    checks = [
        ("include boundaries", check_include_boundaries),
        ("shipped INI & key registry", check_ini_and_keys),
        ("shipping shader hygiene", check_shipping_shaders),
        ("cross-addon link contracts", check_links),
        ("DRED crash markers", check_dred_markers),
        ("disk writes off the game's threads", check_disk_writes),
        ("log lines the tools read", check_log_readers),
        ("context & map hygiene", check_doc_and_map_hygiene),
    ]
    total_errors = 0
    for label, fn in checks:
        errs = fn()
        if errs:
            total_errors += len(errs)
            print(f"[FAIL] {label} ({len(errs)}):")
            for err in errs:
                print(f"  - {err}")
        else:
            print(f"[ok]   {label}")
    if total_errors:
        print(f"contract checks failed ({total_errors} issue(s))", file=sys.stderr)
        return 1
    print("all contract checks passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
