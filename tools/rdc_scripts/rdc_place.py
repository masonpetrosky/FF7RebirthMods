"""A RenderDoc frame of a place that only the game's menus lead to (shared analysis Python).

tools/rdc_scripts/rdc_place.py FOLDER --save FILE [--minutes 15] [--steps FILE]

Starts the game under RenderDoc (launch_rdc.ps1: ReShade and with it our add-on off for the session, so the frame is
the game's own) with that save in a free slot, waits for its window and carries out the steps of tools/drive.py: sent
with "drive.py send FOLDER NAME STEP ...", or a file's. One more step here: frame=N captures the next N frames as
captures/ff7r_frame<number>.rdc (2 to 5 GB each) and waits until they are written; their paths are in
FOLDER/trigger.log. After "done" or --minutes it closes the game, puts the saves back and waits until the launcher
has put the game folder's DLLs back.

No log says where the game is: each step's picture does. The logos last a minute and more here. The title's prompt
takes "enter", then "down enter" is Load Game, whose list starts at the newest save ("up enter" its oldest, which a
test save is as a rule). The frames are of the picture the game renders itself: no DLSS, no HDR.
"""

import argparse
import os
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import shared_python  # noqa: F401

# isort: split
import drive
import game
import perf_session

ROOT = Path(__file__).resolve().parents[2]
RENDERDOC = ROOT.parents[1] / "Tools/RenderDoc/RenderDoc_1.47_64/qrenderdoc.exe"
LAUNCHER = ROOT / "tools/launch_rdc.ps1"


def frames(folder, count):
    """The step frame=N: RenderDoc's own remote trigger, which needs no key and no window in front."""
    log = folder / "trigger.log"
    subprocess.run(
        [str(RENDERDOC), "--python", str(ROOT / "tools/rdc_scripts/rdc_trigger.py")],
        env={**os.environ, "RDC_OUT": str(log), "RDC_FRAMES": str(int(count or 1))},
        timeout=420,
        check=False,
    )
    said = log.read_text(encoding="utf-8")
    print(said, flush=True)
    if "capture id" not in said:
        raise RuntimeError("RenderDoc captured nothing")


def hooks_off():
    """The game folder's DLLs that launch_rdc.ps1 set aside and has not put back yet."""
    return sorted(path.name for path in Path(game.GAME_DIR).glob("*.rdc-off"))


def restore(launcher):
    try:
        launcher.wait(timeout=120)
    except subprocess.TimeoutExpired:
        print("The launcher still runs with the game closed")
    if hooks_off() and not game.game_running():
        subprocess.run(["pwsh", "-NoProfile", "-File", str(LAUNCHER), "-Restore"], check=False)
    if left := hooks_off():
        print("NOT PUT BACK in the game's folder:", *left)
    return not left


def claim_renderdoc(launcher):
    """RenderDoc bypasses Steam. Verify the live PowerShell -> renderdoccmd -> game chain."""
    pids = game.game_pids()
    if len(pids) != 1 or launcher.poll() is not None:
        return False
    pid = pids[0]
    created = game.process_created(pid)
    if created is None:
        return False
    check = f"""
        $game = Get-CimInstance Win32_Process -Filter 'ProcessId={pid}'
        $parent = Get-CimInstance Win32_Process -Filter "ProcessId=$($game.ParentProcessId)"
        if ($parent.Name -ne 'renderdoccmd.exe' -or $parent.ParentProcessId -ne {launcher.pid} -or
            $parent.CreationDate -gt $game.CreationDate) {{ exit 1 }}
    """
    result = subprocess.run(["pwsh", "-NoProfile", "-Command", check], timeout=10)
    return result.returncode == 0 and launcher.poll() is None and game.record_process((pid, created))


@game.session_lock()
def run(args):
    marker = game.read_marker()
    if game.game_running() or marker.get("saves") or game.launch_pending(marker) or hooks_off():
        sys.exit("Game running, or a session before this one has not been cleaned up")
    args.folder.mkdir(parents=True)
    planned = drive.planned_steps(args.steps)
    saves = game.save_files()
    game.write_marker({"asked": [], "saves": game.keep_saves()})
    print(game.now(), args.save.name, "in as", game.bring_save(args.save), flush=True)
    game.wake_screen()
    started = time.time()
    ok = False
    with (args.folder / "launch.log").open("w", encoding="utf-8") as log:
        launcher = subprocess.Popen(["pwsh", "-NoProfile", "-File", str(LAUNCHER)], stdout=log, stderr=log)
        try:
            while not (game.game_running() and perf_session.game_windows()):
                if launcher.poll() is not None or time.time() - started > 300:
                    raise RuntimeError("The game did not start: see launch.log")
                time.sleep(1.0)
            if not claim_renderdoc(launcher):
                raise RuntimeError("Could not verify RenderDoc game ownership")
            print(game.now(), "the game's window is there", flush=True)
            time.sleep(5.0)
            if not game.ours():
                raise RuntimeError("RenderDoc game changed before input")
            perf_session.bring_game_to_front()
            ok = drive.follow(
                started, args.folder, args.minutes, planned, [], {"frame": lambda n: frames(args.folder, n)}
            )
        finally:
            ok &= game.close(argparse.Namespace(force=True, put_back=True)) == 0
            ok &= restore(launcher)
    if game.save_files() != saves:
        sys.exit("Save files differ after the run")
    return ok


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--save", type=Path, required=True)
    parser.add_argument("--minutes", type=float, default=15.0)
    parser.add_argument("--steps", type=Path)
    return 0 if run(parser.parse_args()) else 1


if __name__ == "__main__":
    sys.exit(main())
