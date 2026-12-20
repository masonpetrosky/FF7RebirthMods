"""Captures frame times (PresentMon) and GPU memory (nvidia-smi) while FF7 Rebirth runs.

Usage: perf_capture.py <label> [seconds]      e.g. perf_capture.py baseline 90

Writes work/perf/<label>_<timestamp>.csv (PresentMon), ..._gpu.csv (VRAM/utilization once per
second) and ..._meta.json (which mods were installed, game settings). PresentMon needs
administrator rights, so Windows shows a UAC prompt for it; the rest runs unelevated.
"""

from __future__ import annotations

import csv
import json
import subprocess
import sys
import threading
import time
from datetime import datetime
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from rebirthtex.setup_deps import PRESENTMON_VERSION, require_presentmon  # noqa: E402

GAME_PROCESS = "ff7rebirth_.exe"
GAME_DIR = Path(r"C:\Program Files (x86)\Steam\steamapps\common\FINAL FANTASY VII REBIRTH")
SETTINGS = Path.home() / "OneDrive" / "Documents" / "My Games" / "FINAL FANTASY VII REBIRTH" / "Saved" / "Config" / \
    "WindowsNoEditor" / "GameUserSettings.ini"


def game_running() -> bool:
    out = subprocess.run(["tasklist", "/FI", f"IMAGENAME eq {GAME_PROCESS}", "/NH"], capture_output=True, text=True).stdout
    return GAME_PROCESS.lower() in out.lower()


def sample_gpu(path: Path, stop: threading.Event) -> None:
    query = "timestamp,memory.used,memory.total,utilization.gpu,clocks.gr,temperature.gpu,power.draw"
    with open(path, "w", newline="") as f:
        writer = csv.writer(f)
        writer.writerow(["time", "memory_used_mib", "memory_total_mib", "gpu_util_pct", "clock_mhz", "temp_c", "power_w"])
        while not stop.is_set():
            out = subprocess.run(["nvidia-smi", f"--query-gpu={query}", "--format=csv,noheader,nounits"],
                                 capture_output=True, text=True).stdout.strip().splitlines()
            if out:
                writer.writerow([v.strip() for v in out[0].split(",")])
                f.flush()
            stop.wait(1.0)


def metadata(label: str, seconds: int) -> dict:
    mods_dir = GAME_DIR / "End" / "Content" / "Paks" / "~mods"
    mods = sorted((p.name, p.stat().st_size) for p in mods_dir.glob("*")) if mods_dir.exists() else []
    win64 = GAME_DIR / "End" / "Binaries" / "Win64"
    settings = SETTINGS.read_text(encoding="utf-8", errors="replace") if SETTINGS.exists() else ""
    return {
        "label": label,
        "started": datetime.now().isoformat(timespec="seconds"),
        "seconds": seconds,
        "presentmon_version": PRESENTMON_VERSION,
        "mods": mods,
        "reshade_installed": (win64 / "dxgi.dll").exists(),
        # The Vegetation and Hair Fix, called the Vegetation Fix before 0.3.0 and the Hair Fix before 0.2.0 (the key
        # keeps the oldest name).
        "hairfix_installed": any((win64 / name).exists()
                                 for name in ("FF7RebirthVegetationAndHairFix.addon64", "FF7RebirthVegetationFix.addon64",
                                              "FF7RebirthHairFix.addon64")),
        "texture_quality": next((l.split("=")[1] for l in settings.splitlines() if l.startswith("sg.TextureQuality=")), None),
    }


def main(label: str, seconds: str = "90") -> None:
    seconds_i = int(seconds)
    presentmon = require_presentmon()
    if not game_running():
        raise SystemExit(f"{GAME_PROCESS} is not running")
    out_dir = ROOT / "work" / "perf"
    out_dir.mkdir(parents=True, exist_ok=True)
    stem = f"{label}_{datetime.now():%Y%m%d_%H%M%S}"
    frames = out_dir / f"{stem}.csv"
    (out_dir / f"{stem}_meta.json").write_text(json.dumps(metadata(label, seconds_i), indent=2))

    stop = threading.Event()
    sampler = threading.Thread(target=sample_gpu, args=(out_dir / f"{stem}_gpu.csv", stop), daemon=True)
    sampler.start()
    # --delay skips the first seconds, so the UAC desktop switch is never part of a capture.
    args = ["--process_name", GAME_PROCESS, "--output_file", str(frames), "--delay", "3", "--timed", str(seconds_i),
            "--terminate_after_timed", "--stop_existing_session", "--no_console_stats"]
    # Start-Process joins argument arrays with spaces. Quote the Windows command line once.
    arg_list = subprocess.list2cmdline(args).replace("'", "''")
    exe = str(presentmon).replace("'", "''")
    print(f"capturing {seconds_i}s as '{label}' (approve the UAC prompt for PresentMon)...", flush=True)
    start = time.time()
    try:
        subprocess.run(["powershell", "-NoProfile", "-Command",
                        f"Start-Process -FilePath '{exe}' -ArgumentList '{arg_list}' -Verb RunAs -Wait -WindowStyle Hidden"],
                       check=True)
    finally:
        stop.set()
        sampler.join()
    if not frames.exists():
        raise SystemExit("PresentMon produced no output (UAC declined, or the game was not presenting?)")
    print(f"done in {time.time() - start:.0f}s -> {frames}")


if __name__ == "__main__":
    main(*sys.argv[1:])
