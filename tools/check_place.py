"""Replay a test save through game.py and check the renderer across fresh log windows.

With the shared analysis Python: tools/check_place.py OUT_DIR build/test_saves/PLACE.sav --windows 8 --pictures
Each window is LogSeconds in the installed ini. Pictures are local HDR desktop samples while the game is in front.
No route or timing claims: the save can open into a scene, play or a prompt. Inspect the pictures for which.
"""

import argparse
import contextlib
import re
import shutil
import sys
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import game
import installed_ini
import session_files
from measurements import mesh_transfers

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


LIGHTING_CHANGE = "Ray Tracing: Lighting: "
LIGHTING_OFF = LIGHTING_CHANGE + "game lighting."
INSPECTING = "InspectMeshViews active. Environment UVs disabled for diagnostics."
TRACING = "Tracing sparse mesh transfers. Game UV reads disabled."
OWNED = "InspectMeshViews active. Owned UV control at close. Game UV reads disabled."


def stopped_decodes(text):
    """Prefer a unique GPU checkpoint when the game has recorded the same list address again."""
    marker = "the kept base pass and shadow mesh surveys and decodes"
    pattern = (
        r"- list 0x([0-9a-fA-F]+) on queue .*?first not finished #(\d+) Dispatch; .*?"
        rf'after our marker "{marker}" at #\d+, (\d+) operations before it'
    )
    for address, operation, preceding in re.findall(pattern, text):
        rows = re.findall(rf"^- list 0*{address} at present (\d+), (.*)$", text, re.I | re.M)
        # Older rows describe different recordings of this list. Only consider them for a
        # tiled UV dispatch after the copy, with matching GPU data. Missing data is inconclusive.
        candidates = []
        latest = None
        for age, (frame, row) in enumerate(reversed(rows)):
            if age and " tiled-decode" not in row:
                continue
            message, confirmed = decode_row(text, operation, int(preceding), frame, row)
            if not age:
                latest = message
            if confirmed and message is not None:
                candidates.append(message)
        if len(candidates) == 1:
            yield candidates[0]
        elif len(candidates) > 1:
            yield f"Dispatch #{operation} unfinished, multiple checkpointed recordings of the same list"
        elif latest:
            yield latest


def decode_row(text, operation, preceding, frame, row):
    """Decode a single-survey close, accounting for barriers and copies between dispatches."""
    if not row.startswith("its close:") or row.count(" slot ") != 1:
        return None, False
    requests = re.findall(r"\{([^{}]+)\}", row)
    # Clear, Mark and Describe with three barriers, optional Size, Place, barrier, then one grid per decode.
    grids = [q for q in requests if " decode " in q]
    index = preceding - 8 - int(any(" size " in q for q in requests))
    stage = ""
    if " tiled-decode" in row and index >= 2 * len(grids) + 1:
        # After indices, one barrier and positions, the status checkpoint is transition/copy/transition.
        # Each tile then has a barrier + gather and a barrier + publish.
        offset = index - (2 * len(grids) + 5)
        if offset < 0 or offset % 2:
            return None, False
        tile, publish = divmod(offset // 2, 2)
        for position, request in enumerate(grids):
            count = re.search(r" tiles (\d+)$", request)
            if count is None:
                break
            if tile < int(count[1]):
                index = position
                action = "UV publish" if publish else "UV gather"
                if not publish and " inspect-only" in row:
                    action = "UV index inspection"
                elif not publish and " owned-uv" in row:
                    action = "owned UV gather"
                stage = f" ({action} tile {tile + 1} of {count[1]})"
                break
            tile -= int(count[1])
        if not stage:
            return None, False
    elif " split-decode" in row or " tiled-decode" in row:
        # All the requests in order, one barrier, then the same requests at the next stage.
        step, index = divmod(index, len(grids) + 1)
        if not 0 <= step < 3:
            return None, False
        stage = (" (indices)", " (positions and bounds)", " (UVs)")[step]
    if 0 <= index < len(grids) and " grid " in grids[index]:
        request = grids[index]
        source = "latest trail"
        verdict = ""
        if " tiled-decode" in row and stage.startswith(" (UV "):
            source = "unconfirmed trail"
        slot = re.search(r" slot (\d+) ", row)
        job = re.match(r"([0-9a-fA-F]+) decode \d+ #(\d+) ", request)
        if slot and job:
            checkpoint = re.findall(
                rf"^- GPU survey at present {frame} slot {slot[1]} #{job[2]} {job[1]} (status [^\r\n]+)",
                text,
                re.I | re.M,
            )
            if len(checkpoint) == 1 and source == "unconfirmed trail":
                source = "checkpointed trail"
                verdict = f". GPU {checkpoint[0]}"
        message = f"Dispatch #{operation} unfinished{stage}, {source} at present {frame}, {len(requests)} requests, {request}{verdict}"
        # A later readback can invalidate this cut while its dispatch is already on the GPU.
        # Never attribute a different cut of the same size, or treat the CPU readback as the time of the change.
        key = re.match(r"([0-9a-fA-F]+) decode .*? entries (\d+) grid ", request)
        if key:
            group, entries = key.groups()
            refresh = (
                rf"^- Refresh before decode {group} at present (\d+), entries {entries}, cut age (\d+), "
                r"cull age \d+, mips ([0-9a-f]+) to ([0-9a-f]+)\."
            )
            for at, age, old, new in re.findall(refresh, text, re.I | re.M):
                if int(at) - int(age) <= int(frame) < int(at) and old != new:
                    message += f". Resident mips changed in readback at present {at} (cut age {age})"
                    break
        return message, bool(verdict)
    return None, False


def full_decode(text, fingerprint):
    """A finished base-pass decode in a full batch, excluding shadow passes and offers in the crash trail."""
    pattern = (
        rf"Decode match {re.escape(fingerprint)} at present (\d+), base element \d+, "
        r"request #(\d+) of (\d+), entries (\d+) grid (\d+)x(\d+), stored (\d+) stale (\d+)"
    )
    covered = False
    for frame, slot, batch, entries, x, y, stored, stale in re.findall(pattern, text):
        print(
            f"{fingerprint} frame {frame} #{slot} of {batch}, {entries} entries {x}x{y}, stored {stored} stale {stale}"
        )
        covered |= batch == "32" and int(stored) + int(stale) > 0
    if not covered:
        print(f"No completed base decode of {fingerprint} in a full batch")
    return covered


def check_mesh_views(text, fingerprint, owned_uv=False):
    """Check all non-stale base observations and require the named group's full batches."""
    group = re.escape(fingerprint)
    batches = set(
        re.findall(
            rf"Decode match {group} at present (\d+), base element (\d+), request #\d+ of 32, "
            r"entries \d+ grid \d+x\d+, stored ([1-9]\d*) stale 0\.",
            text,
        )
    )
    rows = re.findall(
        r"Mesh views ([0-9a-f]{16}) at present (\d+) base element (\d+) stored ([1-9]\d*) stale 0 ([^\r\n]+)",
        text,
    )
    missing = batches.copy()
    passed = exercised = verified = expected = owned_batches = 0
    for key, frame, element, stored, details in rows:
        control = None
        details = re.sub(r"(?: shader [0-9a-f]{32})? trace \d+/\d+/\d+$", "", details)
        if owned_uv:
            control = re.search(r" owned-(video|system) (\d+)$", details)
            if control:
                details = details[: control.start()]
            elif details.endswith(" inspect-only"):
                details = details.removesuffix(" inspect-only")
            else:
                print(f"{key} at {frame} missing control mode")
                continue
        match = re.fullmatch(r"tile \[(\d+),(\d+)\) hash (\d+) end (\d+) GPU floats (\d+) pos (.+?) uv (.+)", details)
        if not match:
            print(f"{key} at {frame} missing range: {details}")
            continue
        low, high, checksum, end, floats, pos, uv = match.groups()
        valid = 0 <= int(low) < int(high) <= int(end) <= int(floats) // 3
        for desc in (pos, uv):
            capacity = re.search(r" live 1/1 vertices (\d+)$", desc)
            valid &= capacity is not None and int(capacity[1]) >= int(end)
            valid &= "changed from" not in desc
        target = key == fingerprint and (frame, element, stored) in batches
        if control:
            exercised += 1
            owned_batches += int(target)
            expected += 3 * int(stored)
            verified += int(control[2])
            valid &= int(control[2]) == 3 * int(stored)
            if target or not valid:
                print(f"  owned UV {control[1]} {control[2]}/{3 * int(stored)} at {frame}")
        passed += int(valid)
        if target:
            missing.discard((frame, element, stored))
        if target or not valid:
            print(f"{key} at {frame} element {element}, first tile [{low},{high}) hash {checksum}, end {end}")
            print(f"  position {pos}\n  UV {uv}")
    print(f"Live, in-range base observations {passed}/{len(rows)}")
    if owned_uv:
        print(
            f"Owned UV values {verified}/{expected} across {exercised} base observations, "
            f"{len(rows) - exercised} without reads, {owned_batches} full target batches with reads"
        )
        if not owned_batches:
            return False
    if not batches:
        print("No complete 32-request base decode with stored triangles and no stale entries")
    if missing:
        print(f"Missing mesh view ranges for {len(missing)} completed base decodes")
    return bool(batches) and not missing and passed == len(rows)


def inspect_decodes(text, fingerprint, game_lighting, owned_uv=False):
    # Kalm can finish the whole group before controls are available. A lighting
    # control must still have evidence from after the confirmed toggle.
    if game_lighting:
        text = text.partition(LIGHTING_OFF)[2]
    return full_decode(text, fingerprint) and check_mesh_views(text, fingerprint, owned_uv)


def watch(started, folder, windows, pictures, game_lighting, fingerprint, inspect_views=False, owned_uv=False):
    before = 0
    if game_lighting:
        before = len(game.log_since(started))
        if not game.tap(113, False, 0) or not game.wait_for(
            started, lambda log: LIGHTING_OFF in log[before:], 15, "game lighting confirmed"
        ):
            return False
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
                ok = healthy(text, len(initial), game_lighting)
                if inspect_views or owned_uv:
                    ok &= inspect_decodes(text[before:], fingerprint, game_lighting, owned_uv)
                elif fingerprint:
                    ok &= full_decode(text[len(initial) :], fingerprint)
                return ok
        time.sleep(1)
    print("No new renderer report in 60 seconds")
    return False


def healthy(text, world, game_lighting=False):
    fits = re.findall(r"judged to fit (\d+) times this window, not to (\d+)", text[world:])
    good = sum(int(a) for a, _ in fits)
    missed = sum(int(b) for _, b in fits)
    print(f"Scene fit {good} of {good + missed} judgements")
    ok = CRASH not in text
    if game_lighting:
        # F2 leaves geometry capture running, but lighting no longer judges scene fit.
        records = re.findall(r"records read (\d+)", text[world:])
        _, switched, after = text.partition(LIGHTING_OFF)
        ok &= bool(switched) and not any(
            key in after for key in (LIGHTING_CHANGE, "Path tracing: ON", "Ray tracing: ON")
        )
        ok &= any(map(int, records))
    else:
        ok &= good > 0
    for label, pattern in (
        ("Late records", r"pending after \d+ presents (\d+)"),
        ("Oversized entries", r"entries sized past one meshlet, left unwritten, (\d+)"),
        ("Unchecked decodes", r"decodes taken as done without their counters (\d+)"),
        ("Batches left out", r"Batches left out for want of room: (\d+)"),
    ):
        counts = re.findall(pattern, text)
        print(f"{label} {sum(map(int, counts)) if counts else 'unreported'}")
        ok &= bool(re.search(pattern, text[world:])) and not any(map(int, counts))
    return ok


def restore_sky(ini, original, staged=None):
    """Keep the next run's starting light identical. Never undo a player's edits."""
    current = ini.read_bytes()
    if original == current:
        return True
    # If this is the first run the renderer appends the key, including a line
    # ending. Remove that too, without normalizing any other INI bytes.
    sky = re.compile(rb"^LastSky=[^\r\n]*(?:\r?\n|$)", re.MULTILINE)
    if game.game_running() or sky.sub(b"", current) != sky.sub(b"", original if staged is None else staged):
        print("Game running or settings other than LastSky changed. INI left alone.")
        return False
    # A frame-limit session can unwind two settings layers in the same second.
    BACKUPS.mkdir(parents=True, exist_ok=True)
    prefix = time.strftime("%Y-%m-%d-%H%M%S-before-check-place-restore-")
    backup = Path(tempfile.mkdtemp(prefix=prefix, dir=BACKUPS))
    (backup / ini.name).write_bytes(current)
    session_files.write_bytes(ini, original)
    print(f"Restored session settings after close. Session INI in {backup}")
    return ini.read_bytes() == original


def prune_backups(keep=20):
    """The sessions' own copies of the INI, all but the newest gone: two a session, 717 folders by 2026-12-25. A folder
    that holds anything else stays."""
    made = re.compile(r"^[\d-]+-before-(replay|check-place-restore-.+)$")
    for folder in sorted(d for d in BACKUPS.iterdir() if made.match(d.name))[:-keep]:
        files = list(folder.iterdir())
        if len(files) == 1 and files[0].is_file() and files[0].suffix == ".ini":
            files[0].unlink()
            folder.rmdir()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("save", type=Path)
    parser.add_argument("--windows", type=int, default=8)
    parser.add_argument("--pictures", action="store_true")
    parser.add_argument("--game-lighting", action="store_true", help="confirm F2 off and check geometry capture only")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument(
        "--trace-transfers", action="store_true", help="record sparse mesh barriers and copies with UV reads off"
    )
    mode.add_argument("--owned-uv", action="store_true", help="verify private typed UV reads at list close")
    mode.add_argument(
        "--inspect-views",
        action="store_true",
        help="omit environment UV reads and compare mesh bindings for --full-decode",
    )
    parser.add_argument(
        "--full-decode", type=str.lower, metavar="FINGERPRINT", help="require this group in a full batch"
    )
    args = parser.parse_args()
    section = installed_ini.RAY_TRACING
    if args.game_lighting and installed_ini.value(section, "ToggleKey") not in ("", "113"):
        parser.error("--game-lighting requires the default F2 binding")
    if args.full_decode and (
        not re.fullmatch(r"[0-9a-f]{16}", args.full_decode) or installed_ini.value(section, "GpuCrashReport") != "2"
    ):
        parser.error("--full-decode requires a 16-digit hex fingerprint and GpuCrashReport=2")
    inspection = args.inspect_views or args.owned_uv or args.trace_transfers
    if inspection and not args.full_decode:
        parser.error("UV diagnostics need a --full-decode group")
    if not args.save.is_file() or args.windows < 1:
        parser.error("Give a save file and a positive window count")

    def run(started):
        initial = game.log_since(started)
        expected = TRACING if args.trace_transfers else OWNED if args.owned_uv else INSPECTING
        if inspection and expected not in initial:
            print("Stopping before controls because UV inspection was not confirmed")
            return False
        return watch(
            started,
            args.folder,
            args.windows,
            args.pictures,
            args.game_lighting,
            args.full_decode,
            args.inspect_views or args.trace_transfers,
            args.owned_uv,
        )

    settings = (
        {
            "InspectMeshViews": "3" if args.trace_transfers else "2" if args.owned_uv else "1",
            "LogSeconds": "1",
            "DumpFolder": str(args.folder.resolve()),
        }
        if inspection
        else None
    )
    ok = replay(args.folder, args.save, run, settings)
    if args.trace_transfers:
        ok &= mesh_transfers.check(args.folder, args.full_decode, LIGHTING_OFF if args.game_lighting else "")
    print("PASS" if ok else "FAIL")
    return 0 if ok else 1


@contextlib.contextmanager
def trial_build(folder, addon):
    """Use the route runner's recoverable swap around a replay, with an independent undo copy."""
    if addon is None:
        yield
        return
    import route_ab

    installed = Path(route_ab.GAME_ROOT) / route_ab.ADDON
    if not addon.is_file() or installed.samefile(addon):
        raise ValueError("Specify a separate trial build")
    backup = BACKUPS / time.strftime("%Y-%m-%d-%H%M%S-before-trial") / installed.name
    backup.parent.mkdir(parents=True)
    shutil.copy2(installed, backup)
    change = route_ab.Changes([("swap", route_ab.ADDON, str(addon))], str(folder))
    if game.game_running() or game.read_marker().get("saves"):
        raise RuntimeError("Game started during backup. No swap made.")
    try:
        change.apply()
        yield
    finally:
        if game.game_running():
            raise RuntimeError(f"Game still running. After close use route_ab.py {folder.parent} --restore")
        notes = change.undo()
        if notes or installed.read_bytes() != backup.read_bytes():
            raise RuntimeError(f"Check add-on restoration against {backup} ({notes})")
        print("Restored installed add-on", flush=True)


@game.session_lock()
def replay(
    folder,
    save,
    run,
    settings=None,
    *,
    record_load=False,
    load_row=None,
    own_window=None,
    addon=None,
    device_profile=None,
):
    """One fresh folder and one session. Stage any temporary settings only while closed: the ray tracing's keys, or
    another part's as "SECTION/KEY". `load_row`: another row of the game's list than the save's own.
    `own_window()`: whether the session opened ReShade's window itself, whose pages write what is clicked into the ini:
    the whole file goes back then."""
    marker = game.read_marker()
    if game.game_running() or marker.get("saves") or game.launch_pending(marker):
        sys.exit("Game running or previous launch or save recovery pending")
    folder.mkdir(parents=True)
    with trial_build(folder, addon):
        return _replay(folder, save, run, settings, record_load, load_row, own_window, device_profile)


def _replay(folder, save, run, settings, record_load, load_row, own_window, device_profile):
    saves = game.save_files()
    ini = Path(installed_ini.INI)
    original = staged = ini.read_bytes()
    started = time.time()
    launch = argparse.Namespace(
        save=str(save),
        device_profile=device_profile,
        load_row=load_row,
        title=False,
        plain=True,
        launch_timeout=600,
        world_timeout=240,
        settle=0,
        record_load=record_load,
    )
    ok = False
    try:
        if settings:
            backup = BACKUPS / time.strftime("%Y-%m-%d-%H%M%S-before-replay")
            backup.mkdir(parents=True)
            (backup / ini.name).write_bytes(original)
            for key, value in settings.items():
                section, _, name = key.rpartition("/")
                installed_ini.set_value(section or installed_ini.RAY_TRACING, name, value)
                staged = ini.read_bytes()
        if game.start(launch) == 0 and game.game_in_front() and game.SESSION_OFF_LINE not in game.log_since(started):
            ok = run(started)
    finally:
        try:
            if game.read_marker().get("saves"):
                ok &= game.close(argparse.Namespace(force=True, put_back=True)) == 0
        finally:
            ok &= restore_sky(ini, original, ini.read_bytes() if own_window and own_window() else staged)
        text = game.log_since(started)
        (folder / "ReShade.log").write_text(text, encoding="utf-8")
        if CRASH in text:
            ok = False
            for diagnostic in stopped_decodes(text):
                print(diagnostic)
        if game.save_files() != saves:
            sys.exit("Save files differ after the run")
    if ok and BACKUPS.is_dir():
        prune_backups()
    return ok


if __name__ == "__main__":
    sys.exit(main())
