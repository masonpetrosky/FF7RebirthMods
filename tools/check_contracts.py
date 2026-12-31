"""Repo-wide static contract checker for FF7RebirthMods.

Checks structural invariants that are cheap to verify statically before building or launching the game:
  1. Architecture boundaries: mod src/ directories only share code through common/ (no cross-mod ../ includes).
  2. Key registry (docs/keys.md): no shipped .ini or C++ default binds forbidden keys (F3, F10, F11, F12,
     Home, Page Down, 228) and no two mods collide on the same non-zero shipped key.
  3. Shipped INI contract: each shipped .ini starts with [Section], has no duplicate keys, and every key
     is actually referenced by that mod's C++ sources.
     Each shipped value is the code's default (Read*(L"Key", default)), so an ini without the line behaves as the
     shipped one (RayTracing/docs/plan.md, stage 8 item 1).
  4. Shipping shader hygiene: every concrete shader() in RayTracing/CMakeLists.txt is #included by RayTracing/src/.
  5. Cross-addon links: every Link<*Fn> in common/links.hpp has a static_assert signature check in a mod.
  6. DRED crash markers: every enum value in RayTracing/src/gpu/gpu_crash.hpp has a MarkerName() case in gpu_crash.cpp.
  7. Context & map hygiene: CLAUDE.md files stay <= 60 lines and 9,000 bytes, RayTracing/docs/state.md <= 7,000
     bytes, and every path
     listed in RayTracing/docs/map.md and tools/README.md exists on disk.
  8. Disk writes off the game's threads: no add-on source calls reshade::log::message or WritePrivateProfileString*
     itself. They go through Part::Log, Part::WriteIniString (common/part.hpp), so the
     add-on's background queue (common/background.hpp) can take a render callback's writes: a log line written in
     one cost 5-15 ms of a frame while the game streamed (2026-12-09).

Usage:
  python tools/check_contracts.py
"""

from __future__ import annotations

import csv
import re
import subprocess
import sys
from pathlib import Path
from urllib.parse import unquote

import frame_spikes

ROOT = Path(__file__).resolve().parents[1]

with (ROOT / "Combined/parts.csv").open(encoding="utf-8", newline="") as manifest:
    PARTS = list(csv.DictReader(manifest))
MODS = [(row["Name"], row["Name"] + "/src", row["Ini"]) for row in PARTS]


def check_parts() -> list[str]:
    """Keep the hand-written registration order and independent test expectations in sync."""
    names = [part["Name"] for part in PARTS]
    shipping = [part["Name"] for part in PARTS if part["Profile"] == "release"]
    errors = []
    if len(names) != len(set(names)) or not shipping or any(p["Profile"] not in {"release", "lighting"} for p in PARTS):
        errors.append("Combined/parts.csv: duplicate part or invalid profile")
    source = (ROOT / "Combined/src/dll_main.cpp").read_text(encoding="utf-8")
    release = re.sub(r"#ifdef FF7R_LIGHTING.*?#endif", "", source, flags=re.S)
    for code, expected in ((source, names), (release, shipping)):
        if re.findall(r"&ff7r::parts::k(\w+)", code) != expected:
            errors.append(f"Combined registration disagrees with parts.csv, expected {expected}")
    for part in PARTS:
        name = part["Name"]
        if (
            not re.fullmatch(r"[A-Za-z0-9]+", name)
            or name.lower() == "combined"
            or part["Ini"] not in {f"{name}/config/FF7Rebirth{name}.ini", f"{name}/FF7Rebirth{name}.ini"}
            or any(part.get(flag) not in {"0", "1"} for flag in ("Dxc", "Dlss"))
        ):
            errors.append(f"Combined/parts.csv: invalid metadata for {name}")
    tests = (ROOT / "tools/tests/test_load_trace.py").read_text(encoding="utf-8")
    expected_files = [(name, f"FF7Rebirth{name}.addon64") for name in names]
    if re.findall(r'^\s*\("(\w+)", "(FF7Rebirth\w+\.addon64)"\),', tests, re.M) != expected_files:
        errors.append("load_trace standalone expectations disagree with parts.csv")
    return errors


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
    "VK_END": 35,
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
# Bytes, not lines, are what an agent reads: under a line budget alone the state page grew to 15 KB in 40 lines of up
# to 2,261 characters (trimmed at the 2026-12-13 handoff).
MAX_CLAUDE_BYTES = 9000
MAX_STATE_BYTES = 7000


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
        for path in sorted(src_dir.rglob("*")):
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
            for p in sorted(src_dir.rglob("*"))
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


READ_DEFAULT_RE = re.compile(r'\bRead\w*\s*\(\s*L?"([A-Za-z0-9_]+)"\s*(?:,\s*((?:[^()]|\([^()]*\))*?))?\s*\)')
NUMBER_RE = re.compile(r"^[-+]?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?[fF]?$")

# Shipped keys whose code default the check cannot read from a Read*(L"Key", default) call, with that default by hand.
DEFAULTS_BY_HAND: dict[tuple[str, str], tuple[str, str]] = {
    ("VegetationAndHairFix", "Threshold"): ("0.4", "kDefaults[0] in src/addon.cpp, read through kThresholdKeys"),
    ("VegetationAndHairFix", "DitherStrength"): ("1.0", "kDefaults[0], read through kDitherKeys"),
    ("VegetationAndHairFix", "SceneryThreshold"): ("0.4", "kDefaults[1], read through kThresholdKeys"),
    ("VegetationAndHairFix", "SceneryDitherStrength"): ("0.0", "kDefaults[1], read through kDitherKeys"),
    ("RayTracing", "ProbeRays"): (
        "64",
        "probes::Settings::rays in src/probes.hpp (gi.hpp has a field of that name too)",
    ),
}


def _resolve_default(token: str, corpus: str, depth: int = 0) -> str | None:
    """A C++ default argument as the text an ini would hold, or None when it cannot be read statically."""
    t = token.strip()
    if depth > 4:
        return None
    if t.startswith(('L"', '"')) and t.endswith('"'):
        return t[t.index('"') + 1 : -1]
    if NUMBER_RE.match(t):
        return t.rstrip("fF")
    if m := re.fullmatch(r"(\d+)\s*<<\s*(\d+)", t):
        return str(int(m.group(1)) << int(m.group(2)))
    if m := re.fullmatch(r"static_cast<\w+>\((.+)\)", t):
        return _resolve_default(m.group(1), corpus, depth + 1)
    if t in VK_MAP:
        return str(VK_MAP[t])
    if t in ("true", "false"):
        return "1" if t == "true" else "0"
    if re.fullmatch(r"[A-Za-z_]\w*(?:(?:\.|::)[A-Za-z_]\w*)*", t):
        name = re.split(r"\.|::", t)[-1]
        # A constant, or the field a struct member is initialised with: one arithmetic declaration in the part.
        arithmetic = r"(?:std::)?(?:u?int(?:8|16|32|64)?_t|int|unsigned|float|double|bool|size_t)"
        found = re.findall(rf"\b(?:constexpr\s+)?(?:const\s+)?{arithmetic}\s+{name}\s*=\s*([^;,{{}}]+);", corpus)
        if len(set(found)) == 1:
            return _resolve_default(found[0], corpus, depth + 1)
        for body in re.findall(r"\benum\b[^{;]*\{([^}]*)\}", corpus):  # an enumerator: its value or its place
            value: int | None = -1
            for entry in re.sub(r"//[^\n]*", "", body).split(","):
                entry = entry.strip()
                if not entry:
                    continue
                entry_name, _, entry_value = entry.partition("=")
                if entry_value.strip():
                    try:
                        value = int(entry_value.strip(), 0)
                    except ValueError:  # an expression: this one and those after it unknown
                        value = None
                elif value is not None:
                    value += 1
                if entry_name.strip() == name:
                    return None if value is None else str(value)
    return None


def _same_value(shipped: str, code: str) -> bool:
    if NUMBER_RE.match(shipped) and NUMBER_RE.match(code):
        return float(shipped.rstrip("fF")) == float(code.rstrip("fF"))
    vk = _parse_vk(shipped)
    return shipped == code or (vk is not None and str(vk) == code)


def check_ini_defaults() -> list[str]:
    """Each shipped ini's value is the code's default: a player's ini that lacks a line gets what the shipped one says."""
    errors: list[str] = []
    for mod, src_rel, ini_rel in MODS:
        ini_path = ROOT / ini_rel
        if not ini_path.exists():
            continue
        corpus = "\n".join(
            p.read_text(encoding="utf-8", errors="ignore")
            for p in sorted((ROOT / src_rel).rglob("*"))
            if p.suffix in (".cpp", ".hpp", ".h")
        )
        reads: dict[str, set[str | None]] = {}
        for key, default in READ_DEFAULT_RE.findall(corpus):
            reads.setdefault(key, set()).add(_resolve_default(default, corpus) if default else "")
        for lineno, raw in enumerate(ini_path.read_text(encoding="utf-8", errors="ignore").splitlines(), 1):
            stripped = raw.strip()
            m = INI_KV_RE.match(stripped)
            if not m or stripped.startswith(";"):
                continue
            key, val = m.group(1), m.group(2).split(";", 1)[0].strip()
            if (mod, key) in DEFAULTS_BY_HAND:
                defaults: set[str | None] = {DEFAULTS_BY_HAND[(mod, key)][0]}
            else:
                defaults = reads.get(key, set())
            if not defaults:
                errors.append(f"{ini_rel}:{lineno}: {key} is read with no default this check can see")
            elif None in defaults:
                errors.append(f"{ini_rel}:{lineno}: {key}'s code default is not a literal or a known constant")
            else:
                known = sorted(d for d in defaults if d is not None)
                if len(known) > 1:
                    errors.append(f"{ini_rel}:{lineno}: {key} is read with different defaults {known}")
                elif not _same_value(val, known[0]):
                    errors.append(f"{ini_rel}:{lineno}: {key}={val}, the code's default {known[0]}")
    return errors


def check_shipping_shaders() -> list[str]:
    errors: list[str] = []
    cmake_path = ROOT / "RayTracing" / "CMakeLists.txt"
    cmake_text = cmake_path.read_text(encoding="utf-8", errors="ignore")
    declared = [sym for sym in SHADER_DECL_RE.findall(cmake_text) if "$" not in sym]

    src_dir = ROOT / "RayTracing" / "src"
    included: set[str] = set()
    for p in src_dir.rglob("*"):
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
        for p in (ROOT / src_rel).rglob("*")
        if p.suffix in (".cpp", ".hpp")
    )
    for fn_type in link_types:
        if f"ff7r::links::{fn_type}" not in all_cpp or "static_assert" not in all_cpp:
            errors.append(f"common/links.hpp: no static_assert check found for ff7r::links::{fn_type}")
    return errors


def check_dred_markers() -> list[str]:
    errors: list[str] = []
    hpp = (ROOT / "RayTracing" / "src" / "gpu" / "gpu_crash.hpp").read_text(encoding="utf-8", errors="ignore")
    cpp = (ROOT / "RayTracing" / "src" / "gpu" / "gpu_crash.cpp").read_text(encoding="utf-8", errors="ignore")
    enum_match = re.search(r"enum\s+class\s+Marker\s*:\s*uint8_t\s*\{([^}]+)\}", hpp, re.S)
    if not enum_match:
        return ["RayTracing/src/gpu/gpu_crash.hpp: could not locate enum class Marker"]
    enum_vals = {int(val): name for name, val in re.findall(r"\b(k[A-Za-z0-9_]+)\s*=\s*(\d+)", enum_match.group(1))}
    switch_match = re.search(r"const\s+char\*\s+MarkerName\s*\([^)]*\)\s*\{([^}]+)\}", cpp, re.S)
    if not switch_match:
        return ["RayTracing/src/gpu/gpu_crash.cpp: could not locate MarkerName()"]
    case_vals = {int(v) for v in re.findall(r"\bcase\s+(\d+)\s*:", switch_match.group(1))}
    for val, name in sorted(enum_vals.items()):
        if val not in case_vals:
            errors.append(f"RayTracing/src/gpu/gpu_crash.cpp: Marker::{name} ({val}) missing case in MarkerName()")
    for val in sorted(case_vals - set(enum_vals)):
        errors.append(f"RayTracing/src/gpu/gpu_crash.cpp: MarkerName() has case {val} with no Marker enum entry")
    return errors


DIRECT_WRITE_RE = re.compile(r"\b(reshade::log::message|WritePrivateProfileString[AW]?)\s*\(")


def check_disk_writes() -> list[str]:
    errors: list[str] = []
    part = (ROOT / "common/part.hpp").read_text(encoding="utf-8")
    if part.count("WritePrivateProfileStringW(") != 1 or not re.search(
        r"Background\(\)\.Save\([^;]*?Persist\(", part, re.S
    ):
        errors.append("common/part.hpp: persist settings inside Background().Save")
    folders = [src_rel for _, src_rel, _ in MODS] + ["Combined/src", "common"]
    for folder in folders:
        for path in sorted((ROOT / folder).rglob("*")):
            if path.suffix not in (".cpp", ".hpp", ".h") or path.relative_to(ROOT).as_posix() == "common/part.hpp":
                continue
            lines = path.read_text(encoding="utf-8", errors="ignore").splitlines()
            legacy_import = False
            for number, line in enumerate(lines, 1):
                if path == ROOT / "VegetationAndHairFix/src/addon.cpp" and line.startswith("void ImportOldSettings("):
                    legacy_import = True
                if line.startswith("}"):
                    legacy_import = False
                if "WriteMigrationKey(" in line and path != ROOT / "common/addon.hpp" and not legacy_import:
                    errors.append(
                        f"{path.relative_to(ROOT)}:{number}: synchronous writes are for startup migration only"
                    )
                found = DIRECT_WRITE_RE.search(line.split("//", 1)[0])
                if found:
                    errors.append(
                        f"{path.relative_to(ROOT).as_posix()}:{number}: calls {found.group(1)} itself; use Part::Log, "
                        "Part::WriteIniString (common/part.hpp)"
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
    sys.path.insert(0, str(ROOT / "RayTracing" / "tools"))
    try:
        import health_lines  # noqa: F401  (it takes its formats out of the sources as it loads)
    except ValueError as why:
        errors.append(f"RayTracing/tools/health_lines.py: {why}")
    return errors


def markdown_anchors(text: str) -> set[str]:
    """Local ATX headings and explicit anchors used in the repository's guides."""
    anchors = set(re.findall(r'<a\s+(?:id|name)="([^"]+)"', text))
    for title in re.findall(r"^#{1,6}\s+(.+)$", text, re.M):
        title = re.sub(r"\[([^]]+)\]\([^)]+\)", r"\1", title)
        slug = re.sub(r"[^\w -]", "", title.strip().lower()).replace(" ", "-")
        anchor = slug
        index = 0
        while anchor in anchors:
            index += 1
            anchor = f"{slug}-{index}"
        anchors.add(anchor)
    return anchors


def check_doc_links() -> list[str]:
    errors = []
    paths = subprocess.check_output(["git", "ls-files", "-z", "--", "*.md", ":!third_party/**"], cwd=ROOT)
    anchors = {}
    for name in paths.decode("utf-8").split("\0"):
        if not name or not (ROOT / name).is_file():
            continue
        doc = ROOT / name
        text = doc.read_text(encoding="utf-8")
        for link in re.findall(r"\]\(([^)\s:]+)\)", text):
            path, _, fragment = unquote(link).partition("#")
            target = (doc.parent / path if path else doc).resolve()
            if not target.is_relative_to(ROOT) or not target.exists():
                errors.append(f"{name}: missing path {link}")
            elif fragment and target.suffix.lower() == ".md":
                if target not in anchors:
                    anchors[target] = markdown_anchors(target.read_text(encoding="utf-8"))
                if fragment not in anchors[target]:
                    errors.append(f"{name}: missing heading {link}")
    return errors


def check_doc_and_map_hygiene() -> list[str]:
    errors: list[str] = []
    claude_files = [ROOT / "CLAUDE.md", *sorted(ROOT.glob("*/CLAUDE.md"))]
    for path in claude_files:
        if not path.exists():
            continue
        text = path.read_text(encoding="utf-8", errors="ignore")
        n = len(text.splitlines())
        if n > MAX_CLAUDE_LINES:
            errors.append(f"{path.relative_to(ROOT)}: {n} lines exceeds {MAX_CLAUDE_LINES}-line context budget")
        size = len(text.replace("\r\n", "\n").encode("utf-8"))
        if size > MAX_CLAUDE_BYTES:
            errors.append(f"{path.relative_to(ROOT)}: {size} bytes exceeds {MAX_CLAUDE_BYTES}-byte context budget")

    state_path = ROOT / "RayTracing" / "docs" / "state.md"
    if state_path.exists():
        size = len(state_path.read_text(encoding="utf-8", errors="ignore").replace("\r\n", "\n").encode("utf-8"))
        if size > MAX_STATE_BYTES:
            errors.append(
                f"RayTracing/docs/state.md: {size} bytes exceeds {MAX_STATE_BYTES}-byte budget (a snapshot: "
                "move finished work's accounts to docs/archive/state-history.md)"
            )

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


def check_inventories() -> list[str]:
    """Keep active tool names discoverable and offline case names paired with their commands."""
    errors = []
    for folder, index in (("tools", "tools/README.md"), ("RayTracing/tools", "RayTracing/docs/map.md")):
        text = (ROOT / index).read_text(encoding="utf-8")
        base = ROOT / folder
        # RenderDoc extractors and historical scripts have their own maps under RayTracing.
        paths = base.glob("*/*") if folder == "tools" else ()
        for path in sorted([*base.iterdir(), *paths]):
            if path.suffix not in {".cpp", ".py", ".sh", ".ps1", ".tsv", ".json"} or not path.is_file():
                continue
            ref = path.relative_to(base.parent).as_posix()
            if ref not in text:
                errors.append(f"{folder}/{path.relative_to(base).as_posix()}: document in {index}")
    renderer = ROOT / "RayTracing"
    source_map = (renderer / "docs/map.md").read_text(encoding="utf-8")
    index_paths = set(MAP_PATH_RE.findall(source_map))
    index_paths.update(re.findall(r"\]\(\.\./(src/[\w./-]+)\)", source_map))
    for path in sorted((renderer / "src").rglob("*")):
        if not path.is_file() or path.suffix not in {".h", ".hpp", ".cpp", ".hlsl", ".hlsli", ".in"}:
            continue
        ref = path.relative_to(renderer).as_posix()
        if ref not in index_paths:
            errors.append(f"{ref}: document the source in RayTracing/docs/map.md")
    toggles = (ROOT / "RayTracing/src/addon/capture_toggles.cpp").read_text(encoding="utf-8")
    getter, separator, setter = toggles.partition("bool CaptureSetToggle(")
    reads, writes = [set(re.findall(r'name == "(\w+)"', block)) for block in (getter, setter)]
    if not separator or not reads or reads != writes:
        errors.append(f"Capture toggles must support both reading and restoration: {sorted(reads ^ writes)}")
    inventory = ROOT / "RayTracing/tools/gpu_cases.txt"
    cases: set[str] = set()
    for line in inventory.read_text(encoding="utf-8").splitlines():
        match = re.fullmatch(r"(\w+) (required(?: synthetic)?)", line)
        if not match or match[1] in cases:
            errors.append(f"Bad or duplicate GPU inventory entry: {line}")
        else:
            cases.add(match[1])
    entries = inventory.read_text(encoding="utf-8").splitlines()
    table = source_map.split("## Pass & Subsystem Map", 1)[-1].split("\n## ", 1)[0]
    mapped = set()
    for row in table.splitlines():
        if row.startswith("| ") and "Active cases" not in row:
            cells = row.split("|")
            if len(cells) == 9:
                mapped.update(re.findall(r"`([\w.-]+)`", cells[5]))
    for name in sorted(mapped ^ cases):
        errors.append(f"{name}: active renderer map and GPU inventory disagree")
    required = sum(" required" in line for line in entries)
    standalone = sum(line.endswith(" synthetic") for line in entries)
    for doc, phrase in (
        ("HANDOFF.md", f"requires {required} cases, including {standalone}"),
        ("docs/development.md", f"{standalone} self-contained cases"),
    ):
        if phrase not in (ROOT / doc).read_text(encoding="utf-8"):
            errors.append(f"{doc}: GPU case totals disagree with {inventory.name} ({phrase})")
    commands = (inventory.parent / "run_tests.sh").read_text(encoding="utf-8")
    invoked = set(re.findall(r"^\s*r(?:_on\s+\S+)?\s+(\w+)\s", commands, re.M))
    for name in sorted(cases ^ invoked):
        errors.append(f"{name}: GPU inventory and run_tests.sh disagree")
    return errors


def main() -> int:
    checks = [
        ("combined part inventory", check_parts),
        ("include boundaries", check_include_boundaries),
        ("shipped INI & key registry", check_ini_and_keys),
        ("shipped INI values are the code's defaults", check_ini_defaults),
        ("shipping shader hygiene", check_shipping_shaders),
        ("cross-addon link contracts", check_links),
        ("DRED crash markers", check_dred_markers),
        ("disk writes off the game's threads", check_disk_writes),
        ("log lines the tools read", check_log_readers),
        ("tool and GPU inventories", check_inventories),
        ("Markdown paths and headings", check_doc_links),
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
