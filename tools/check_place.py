"""Replay a test save through game.py and check the renderer across fresh log windows.

With the shared analysis Python: tools/check_place.py OUT_DIR build/test_saves/PLACE.sav --windows 8 --pictures
Each window is LogSeconds in the installed ini. Pictures are local HDR desktop samples while the game is in front.
No route or timing claims: the save can open into a scene, play or a prompt. Inspect the pictures for which.
"""

import argparse
import re
import sys
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import game
import installed_ini

WINDOW = "Ray Tracing: Stale decodes"
CRASH = "Ray Tracing: GPU crash report"
BACKUPS = Path(__file__).resolve().parents[3] / "Backups" / "FF7Rebirth"


def picture(path):
    import noise_session
    from PIL import Image

    if not game.game_in_front() or not noise_session.monitor_on():
        print("No picture, the game is in the background or the monitor is off", flush=True)
        return
    with tempfile.TemporaryDirectory() as folder:
        raw = str(Path(folder) / "frame.raw")
        noise_session.record(raw, 1, timeout=10)
        if game.game_in_front():
            rgb = next(noise_session.frames_of(raw))
            Image.fromarray(noise_session.to_sdr(rgb)).resize((1280, 720), Image.Resampling.LANCZOS).save(path)


def watch(started, folder, windows, pictures):
    initial = game.log_since(started)
    baseline = initial.count(WINDOW)
    deadline = time.monotonic() + 60
    seen = 0
    while time.monotonic() < deadline:
        text = game.log_since(started)
        if CRASH in text or not game.game_running():
            print("GPU report or early game exit")
            return False
        count = text.count(WINDOW) - baseline
        if count > seen:
            seen = count
            deadline = time.monotonic() + 60
            print(f"{game.now()} {seen}/{windows} windows", flush=True)
            if pictures and (seen == 1 or seen >= windows):
                picture(folder / f"window-{seen}.png")
            if seen >= windows:
                # Include loading in the decode checks. Only judge fit once the world is up.
                return healthy(text, len(initial))
        time.sleep(1)
    print("No new renderer report in 60 seconds")
    return False


def healthy(text, world):
    fits = re.findall(r"judged to fit (\d+) times this window, not to (\d+)", text[world:])
    good = sum(int(a) for a, _ in fits)
    missed = sum(int(b) for _, b in fits)
    print(f"Scene fit {good} of {good + missed} judgements")
    ok = good > 0 and CRASH not in text
    for label, pattern in (
        ("Late records", r"pending after \d+ presents (\d+)"),
        ("Oversized entries", r"entries sized past one meshlet, left unwritten, (\d+)"),
        ("Unchecked decodes", r"decodes taken as done without their counters (\d+)"),
    ):
        counts = re.findall(pattern, text)
        print(f"{label} {sum(map(int, counts)) if counts else 'unreported'}")
        ok &= bool(re.search(pattern, text[world:])) and not any(map(int, counts))
    return ok


def restore_sky(ini, original):
    """Keep the next run's starting light identical. Never undo a player's edits."""
    current = ini.read_bytes()
    if original == current:
        return True
    sky = re.compile(rb"^LastSky=[^\r\n]*", re.MULTILINE)
    if game.game_running() or sky.sub(b"", current) != sky.sub(b"", original):
        print("Game running or settings other than LastSky changed. INI left alone.")
        return False
    backup = BACKUPS / time.strftime("%Y-%m-%d-%H%M%S-before-check-place-restore")
    backup.mkdir(parents=True)
    (backup / ini.name).write_bytes(current)
    ini.write_bytes(original)
    print(f"Restored LastSky after close. Session INI in {backup}")
    return ini.read_bytes() == original


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("save", type=Path)
    parser.add_argument("--windows", type=int, default=8)
    parser.add_argument("--pictures", action="store_true")
    args = parser.parse_args()
    if not args.save.is_file() or args.windows < 1:
        parser.error("Give a save file and a positive window count")
    if game.game_running() or game.read_marker().get("saves"):
        sys.exit("Game running or saves from a previous session still pending")
    args.folder.mkdir(parents=True)
    saves = game.save_files()
    ini = Path(installed_ini.INI)
    original = ini.read_bytes()
    started = time.time()
    launch = argparse.Namespace(
        save=str(args.save), title=False, plain=False, launch_timeout=600, world_timeout=240, settle=0
    )
    ok = False
    try:
        if game.start(launch) == 0 and not launch.plain:
            ok = watch(started, args.folder, args.windows, args.pictures)
    finally:
        if game.read_marker().get("saves"):
            ok &= game.close(argparse.Namespace(force=True, put_back=True)) == 0
            ok &= restore_sky(ini, original)
        text = game.log_since(started)
        (args.folder / "ReShade.log").write_text(text, encoding="utf-8")
        ok &= CRASH not in text
        if game.save_files() != saves:
            sys.exit("Save files differ after the run")
    print("PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
