"""The game started and closed for a test session: game.py start [--title] [--plain] [--save FILE] [--world-timeout S]
                                                                  [--settle S] [--launch-timeout S] [--load-row N]
                                                   game.py close [--force] [--put-back]
                                                   game.py status

start   refuses when the game already runs or another session's save backup is pending. Starts it through Steam,
        waits for the ray tracing's device line in ReShade.log, then from the title screen loads the newest save
        (Enter three times, four seconds apart: the title's prompt, Continue, its confirmation) and waits for the
        world. With --save it opens that save through Load Game, whose list is sorted by the time inside each save (its
        row comes from there; --load-row N opens another: 1 = newest, -1 = oldest). --title stops at the title screen. The request's
        time and the game's process go to build/game_session.json: close closes only a game this script started.
        Steam can take minutes over a launch (2026-12-09: an update of its shared redistributables ran an install
        script for two, two starts gave up after one and the game came up after both, with nobody to close it): while
        Steam's own log (logs/console_log.txt) shows a launch this script asked for under way, start waits for the
        process up to --launch-timeout (600 s) and says where Steam is; a game Steam starts after that is still this
        script's by that log (status says so, close closes it). A launch Steam holds for a person's answer (2026-12-11:
        its cloud sync failed 20 s into a launch, "waiting for user response to SynchronizingCloud "syncfailed"") is
        said once it has stood ten seconds (a launch that goes on passes such a line within its second: CreatingProcess
        "" on 2026-12-09), and while Steam holds it start asks for no other (Steam takes none: two requests came to nothing)
        and says so. Closing its "Launching..." window only hid it; a graceful restart of Steam (steam.exe -shutdown,
        then steam.exe -silent as its Run key has it, started outside the shell's process tree) let it go. A launch
        from before the running Steam began is gone. --settle S waits
        that long in the world before it returns: for half a minute after a load the game streams from the drive, and
        a full-size film begun then waits on its writer (2026-12-09: two presents of half a second, and the film
        cancelled itself with "the drive did not keep up"; the same drive idle wrote 1.5 GB a second). Use 45 before
        a film. --plain is for the game without our add-on (a control run: the add-on's file renamed away while the
        game is closed, to see what of a route's slow frames is the game's own): no line of the ray tracing's is
        there to wait for, so the device is ReShade's own line (3 s before ours) and the world is taken on the clock,
        12 s after the third Enter (with the add-on it came 4 s after it on 2026-12-09). With Capture=0 the
        device still has its line, but the world's lamps do not. Only the world uses the clock then.
close   asks the game's window to close (no key is sent) and waits for the process to end; --force ends it after 60 s.
        Then restores the original saves and removes the staged slot if unchanged. When the game
        has already ended it puts them back only with --put-back (the session's own game crashed; without it the
        user may have played since).
        Refuses a game this script did not start. Reports a fatal error from Unreal (Saved/Crashes) even if Windows
        has no Application Error event (crash_offset.py). Either returns code 3 when closed, because something
        of ours or the game's failed on the way out (2026-12-09: our add-on had aborted at every exit for days,
        unnoticed). With no game running and Steam still at a launch this script asked for, it says so and exits
        with 1: the game may yet come.
status  whether the game runs, whether this script started it, whether it is in front, and a launch of this script's
        that Steam has not finished.

No Esc is ever sent (the Claude app takes a system-wide Esc as its Stop). Exit code 0: done; 1: not done, said why;
3: fatal error on launch or a crash recorded at close. 4: closed by force after the 60 s timeout.
"""

import argparse
import ctypes
import glob
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
import winreg
import xml.etree.ElementTree as ET
from contextlib import contextmanager
from ctypes import wintypes

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cpu_tools import crash_offset, hang_dump
from perf_session import GAME, GAME_DIR, bring_game_to_front, game_in_front, game_running, game_windows, tap

user32 = ctypes.WinDLL("user32", use_last_error=True)
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
kernel32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
kernel32.OpenProcess.restype = wintypes.HANDLE
kernel32.GetProcessTimes.argtypes = [wintypes.HANDLE] + [ctypes.POINTER(wintypes.FILETIME)] * 4
kernel32.TerminateProcess.argtypes = [wintypes.HANDLE, wintypes.UINT]
kernel32.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
kernel32.WaitForSingleObject.restype = wintypes.DWORD
kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
LOG = os.path.join(GAME_DIR, "ReShade.log")
MARKER = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "build", "game_session.json")
STEAM_URL = "steam://rungameid/2909400"
DEVICE_LINE = "Ray Tracing: Device"
PLAIN_DEVICE_LINE = "Redirecting D3D12CreateDevice"  # ReShade's own, 3 s before the ray tracing's
# The ray tracing off for the session (Ray Reconstruction cannot run, known at its load): no line of its follows.
SESSION_OFF_LINE = "tracing stays off this session"
STUCK_EXIT_LINE = "crashed while closing and left its process behind"  # common/addon.hpp, stuck_exit
CLOSING_FAULT = re.compile(r"crashed while closing, at exe\+0x([0-9a-f]+)")  # and its SayFault
# With Capture=0 the manager never starts, even when the ray tracing part and Ray Reconstruction load.
CAPTURE_OFF_LINE = re.compile(r"Ray Tracing: Loaded, built from commit .*; capture off, survey every ")
# The lighting-only profile never needs the experimental probes' lamp survey.
WORLD_LINE = re.compile(
    r"Lamps \((?:at the probes' hits|logged only)\): local light draws [1-9]|(?:Ray|Path) tracing waits for Ray Reconstruction"
    r"|(?:Sun shadows ours: sun draws \d+|AO ours \([^\n]+?readers after them \d+), our passes [1-9]"
)
# Steam's console log: a launch is the lines of one ActionID, from its first task to "Completed"; the processes it
# made are named after them (the launcher's, then the game's own a second or two later).
STEAM_TASK = re.compile(
    r"^\[([\d-]+ [\d:]+)\] GameAction \[AppID 2909400, ActionID (\d+)\] : LaunchApp changed task to (\w+)"
)
STEAM_PROCESS = re.compile(r"^\[([\d-]+ [\d:]+)\] Game process (?:added|updated) : AppID 2909400 .*ProcID (\d+)")
# A launch that waits for a person: its task and Steam's reason (SynchronizingCloud "syncfailed").
STEAM_WAITING = re.compile(
    r"^\[([\d-]+ [\d:]+)\] GameAction \[AppID 2909400, ActionID (\d+)\] : LaunchApp waiting for user response to "
    r'(\w+) "([^"]*)"'
)
# Steam's first line of a launch against this script's request for it, seconds: the same second as a rule (the log's
# times are whole seconds), a minute and more when Steam itself has to start first.
ASKED_FROM, ASKED_TO = -1.5, 90.0
# The game's own process begins a second after Steam's last line of the launch, and Steam's log names it a second
# after that. For this long after that line a start still waits for the process, and a game that began by then is
# the launch's without its name (2026-12-09: a start gave up in that second, close took the game for the user's
# own, and it stayed open with a batch's build in place).
LAUNCH_GRACE = 30.0
# A launch that goes on passes Steam's "waiting for user response" within its second (CreatingProcess "" on
# 2026-12-09); one that has stood this long waits for a person.
HELD_AFTER = 10.0
WM_CLOSE = 0x0010
ES_CONTINUOUS, ES_SYSTEM_REQUIRED, ES_DISPLAY_REQUIRED = 0x80000000, 0x1, 0x2
MOUSEEVENTF_MOVE = 0x0001
# Treat all installed saves as the player's, including slot 27. Use --save to stage the cleared game
# for Chapter Selection in a free slot. A session writes saves (the game autosaves into
# slot 000), and the title's Continue loads the newest save of any slot, so start keeps a copy of every save file in
# SAVES_KEPT. After closing the game, restore originals and remove only the unchanged staged slot.
# New or replaced slots may have arrived from cloud sync. Leave them in the profile.
SAVE_FOLDERS = [
    os.path.join(os.path.expanduser("~"), docs, "My Games", "FINAL FANTASY VII REBIRTH", "Steam")
    for docs in (os.path.join("OneDrive", "Documents"), "Documents")
]
SAVES_KEPT = os.path.join(os.path.dirname(MARKER), "saves_kept")
# The output size and the window's mode, which the game keeps beside its saves' folder: kept and put back with them.
WINDOW_SETTINGS = os.path.join("Saved", "Config", "WindowsNoEditor", "GameUserSettings.ini")
# Where a slot's file holds the time it was saved, by which the game sorts its Load Game list.
SAVE_TIME = 0x3DC0


def now():
    return time.strftime("%H:%M:%S")


def process_ids(image):
    result = subprocess.run(
        ["tasklist", "/FI", f"IMAGENAME eq {image}", "/NH", "/FO", "CSV"], capture_output=True, text=True, check=True
    )
    if not result.stdout.strip():
        raise RuntimeError(f"Could not verify process list for {image}")
    return sorted(
        int(line.split('","')[1])
        for line in result.stdout.splitlines()
        if line.lower().startswith(f'"{image.lower()}"')
    )


def game_pids():
    return process_ids(GAME)


def process_created(pid):
    """When the process began, seconds since 1970 (None when it cannot be asked)."""
    handle = kernel32.OpenProcess(0x1000, False, pid)  # PROCESS_QUERY_LIMITED_INFORMATION
    if not handle:
        return None
    try:
        return handle_created(handle)
    finally:
        kernel32.CloseHandle(handle)


def handle_created(handle):
    times = [wintypes.FILETIME() for _ in range(4)]
    done = kernel32.GetProcessTimes(handle, *[ctypes.byref(t) for t in times])
    if not done:
        return None
    return ((times[0].dwHighDateTime << 32) | times[0].dwLowDateTime) / 1e7 - 11644473600.0


class SessionBusy(RuntimeError):
    """A different automation session owns the save profile."""


@contextmanager
def session_lock():
    """Windows mutexes are reentrant on the owning thread and released after a crash."""
    api = ctypes.WinDLL("kernel32", use_last_error=True)
    api.CreateMutexW.argtypes = [ctypes.c_void_p, wintypes.BOOL, wintypes.LPCWSTR]
    api.CreateMutexW.restype = wintypes.HANDLE
    api.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
    api.WaitForSingleObject.restype = wintypes.DWORD
    api.ReleaseMutex.argtypes = api.CloseHandle.argtypes = [wintypes.HANDLE]
    # Independent checkouts can manage the same profile. Use the profile roots, not the checkout.
    identity = os.pathsep.join(os.path.normcase(os.path.abspath(p)) for p in SAVE_FOLDERS)
    name = "Local\\FF7RebirthMods-" + hashlib.sha256(identity.encode()).hexdigest()
    handle = api.CreateMutexW(None, False, name)
    if not handle:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        result = api.WaitForSingleObject(handle, 0)
        if result == 258:
            raise SessionBusy("Another game session is changing the profile. No action taken.")
        if result not in (0, 0x80):  # WAIT_OBJECT_0 or WAIT_ABANDONED
            raise ctypes.WinError(ctypes.get_last_error())
        try:
            yield
        finally:
            api.ReleaseMutex(handle)
    finally:
        api.CloseHandle(handle)


def read_marker():
    try:
        with open(MARKER, encoding="utf-8") as source:
            marker = json.load(source)
    except FileNotFoundError:
        return {}
    if not isinstance(marker, dict) or ("saves" in marker and not isinstance(marker["saves"], dict)):
        raise ValueError("Invalid game session marker. Preserve the saved files for recovery.")
    return marker


def write_marker(marker):
    directory = os.path.dirname(MARKER)
    os.makedirs(directory, exist_ok=True)
    staged = tempfile.NamedTemporaryFile("w", encoding="utf-8", dir=directory, delete=False)
    try:
        with staged:
            json.dump(marker, staged)
            staged.flush()
            os.fsync(staged.fileno())
        os.replace(staged.name, MARKER)
    finally:
        if os.path.exists(staged.name):
            os.remove(staged.name)


def steam_log():
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Valve\Steam") as key:
            root = winreg.QueryValueEx(key, "SteamPath")[0]
    except OSError:
        root = os.path.join(GAME_DIR, *[".."] * 6)  # the game in Steam's own library
    return os.path.normpath(os.path.join(root, "logs", "console_log.txt"))


def steam_launches(text):
    """The game's launches in Steam's console log, oldest first: when each began and last moved, its task now, the
    processes Steam named for it (a process line counts for the launch before it only within two minutes of that
    launch's last line: a game started without Steam's launch is none of its)."""
    launches = []
    for line in text.splitlines():
        task = STEAM_TASK.match(line)
        if task:
            when = time.mktime(time.strptime(task.group(1), "%Y-%m-%d %H:%M:%S"))
            last = launches[-1] if launches else None
            if last is None or last["action"] != task.group(2) or last["task"] == "Completed":
                launches.append(
                    {"action": task.group(2), "asked": when, "moved": when, "task": task.group(3), "pids": []}
                )
            else:
                last["task"], last["moved"] = task.group(3), when
                last.pop("waiting", None)
            continue
        waiting = STEAM_WAITING.match(line)
        if waiting and launches and launches[-1]["action"] == waiting.group(2):
            when = time.mktime(time.strptime(waiting.group(1), "%Y-%m-%d %H:%M:%S"))
            launches[-1]["waiting"], launches[-1]["moved"] = f'{waiting.group(3)} "{waiting.group(4)}"', when
            continue
        process = STEAM_PROCESS.match(line)
        if process and launches:
            when = time.mktime(time.strptime(process.group(1), "%Y-%m-%d %H:%M:%S"))
            if when - launches[-1]["moved"] <= 120.0:
                launches[-1]["pids"].append(int(process.group(2)))
    return launches


def launches_asked(marker):
    """Steam's launches of the game that this script asked for (the marker's requests), oldest first."""
    try:
        with open(steam_log(), "rb") as log:
            log.seek(0, os.SEEK_END)
            log.seek(max(0, log.tell() - 1_000_000))
            text = log.read().decode("utf-8", errors="replace")
    except OSError:
        return []
    asked = marker.get("asked", [])
    since = steam_started()
    return [
        launch
        for launch in steam_launches(text)
        if any(ASKED_FROM <= launch["asked"] - request <= ASKED_TO for request in asked)
        # An unfinished launch older than the running Steam (or with none running) is one Steam no longer holds.
        and (launch["task"] == "Completed" or (since is not None and launch["moved"] >= since - 1.0))
    ]


def steam_started():
    """When the running Steam began, seconds since 1970 (None when it does not run; the log's times are whole
    seconds, hence the second's grace where it is asked)."""
    pids = process_ids("steam.exe")
    times = [created for pid in pids if (created := process_created(pid)) is not None]
    if pids and not times:
        raise RuntimeError("Could not verify Steam's start time. Retry after checking Steam.")
    return min(times) if times else None


def held_for_answer(launch, when=None):
    """True when Steam has held this launch for a person's answer for HELD_AFTER or longer."""
    when = time.time() if when is None else when
    return bool(launch and launch.get("waiting")) and when - launch["moved"] >= HELD_AFTER


def held_note(launch):
    return (
        f"Steam holds the launch this script asked for at {time.strftime('%H:%M:%S', time.localtime(launch['asked']))} "
        f"for a person's answer to {launch['waiting']} (since {time.strftime('%H:%M:%S', time.localtime(launch['moved']))}"
        "): nothing comes of it, and Steam takes no other launch, until someone answers in Steam or Steam restarts "
        "(steam.exe -shutdown, then steam.exe -silent outside the shell)"
    )


def under_way(marker):
    """The launch this script asked for that Steam has not finished (None when there is none)."""
    launches = [launch for launch in launches_asked(marker) if launch["task"] != "Completed"]
    return launches[-1] if launches else None


def coming(marker, when=None):
    """True while the game's process may yet come from a launch this script asked for: Steam has not finished the
    launch, or finished it less than LAUNCH_GRACE ago."""
    when = time.time() if when is None else when
    launches = launches_asked(marker)
    return any(launch["task"] != "Completed" for launch in launches) or (
        bool(launches) and when - launches[-1]["moved"] < LAUNCH_GRACE
    )


def require_one_profile(paths):
    folders = {os.path.dirname(path) for path in paths if path.lower().endswith(".sav")}
    if len(folders) > 1:
        raise RuntimeError("Multiple Steam save profiles. Cannot safely select a profile for automated replay.")


def digest(path):
    with open(path, "rb") as source:
        return hashlib.sha256(source.read()).hexdigest()


def save_files():
    """The save files, {path: their bytes' SHA-256}: every slot and the system files, and last the window's settings."""
    for root in SAVE_FOLDERS:
        paths = glob.glob(os.path.join(root, "*", "ff7rebirth*.sav"))
        window = os.path.join(os.path.dirname(root), WINDOW_SETTINGS)
        if paths and os.path.exists(window):
            paths.append(window)
        require_one_profile(paths)
        found = {path: digest(path) for path in paths}
        if found:
            return found
    return {}


def keep_saves():
    """start: a copy of the save files in SAVES_KEPT; their digests, for the marker."""
    saves = save_files()
    if read_marker().get("saves"):
        raise RuntimeError("Previous session still needs its backup")
    shutil.rmtree(SAVES_KEPT, ignore_errors=True)
    os.makedirs(SAVES_KEPT)
    for path, expected in saves.items():
        backup = os.path.join(SAVES_KEPT, os.path.basename(path))
        shutil.copy2(path, backup)
        if digest(backup) != expected:
            raise RuntimeError("Save changed during backup. Nothing staged.")
    return saves


def bring_save(path):
    """start --save: a test place's save (build/test_saves) into the first free slot from 28, after keep_saves, so close
    takes it out again."""
    marker = read_marker()
    saves = marker.get("saves")
    if not saves:
        return None
    folder = os.path.dirname(next(name for name in saves if name.lower().endswith(".sav")))
    expected = digest(path)
    # Only a verified file may ever have a .sav name. Keep the file identity across
    # Windows rename so even a competing cloud save with identical bytes is safe.
    with tempfile.NamedTemporaryFile(dir=folder, prefix="ff7stage-", suffix=".tmp", delete=False) as staged:
        temporary = staged.name
    try:
        identity = os.stat(temporary).st_ino
        if not identity:
            os.remove(temporary)
            raise RuntimeError("Cannot verify staged file identity")
        marker["pending_copy"] = {"name": os.path.basename(temporary), "identity": identity}
        write_marker(marker)
        shutil.copyfile(path, temporary)
        if digest(temporary) != expected:
            raise RuntimeError("Test save changed while staging")
        for slot in range(28, 100):
            target = os.path.join(folder, f"ff7rebirth{slot:03d}.sav")
            if os.path.lexists(target):
                continue
            marker["staged_slot"] = {"path": target, "digest": expected, "identity": identity}
            write_marker(marker)
            try:
                os.rename(temporary, target)
            except FileExistsError:
                continue
            marker.pop("pending_copy")
            write_marker(marker)
            return os.path.basename(target)
        return None
    finally:
        discard_pending_copy(folder, marker.get("pending_copy"))


def discard_pending_copy(folder, pending):
    if not pending or not re.fullmatch(r"ff7stage-[\w-]+\.tmp", pending["name"]):
        return
    path = os.path.join(folder, pending["name"])
    if os.path.lexists(path) and os.stat(path, follow_symlinks=False).st_ino == pending["identity"]:
        os.remove(path)


def save_time(path):
    """The time the game sorts a save by (100 ns since the year 1), 0 for a file that is no slot's."""
    with open(path, "rb") as save:
        save.seek(SAVE_TIME)
        ticks = save.read(8)
    return int.from_bytes(ticks, "little") if len(ticks) == 8 else 0


def row_of(slot):
    """Where the save `slot` stands in the game's Load Game list (title_inputs' row), None without a unique time.
    2026-12-26: two test saves newer than the player's own were opened as the oldest row, -1, and it was a save of
    the player's that opened, for a whole night's films."""
    times = {
        os.path.basename(path): save_time(path)
        for path in save_files()
        if re.fullmatch(r"ff7rebirth[0-9]{3}\.sav", os.path.basename(path), re.IGNORECASE)
    }
    if not times.get(slot) or list(times.values()).count(times[slot]) != 1:
        return None
    newer = sum(1 for when in times.values() if when > times[slot])
    older = sum(1 for when in times.values() if 0 < when < times[slot])
    return newer + 1 if newer <= older else -older - 1


def exchange_save(path, expected, replacement=None, *, identity=None):
    """Windows os.rename never replaces a competing arrival. Only discard a verified displaced file."""
    held = path + ".ff7restore"
    if os.path.lexists(held):
        raise RuntimeError(f"Interrupted save recovery. Inspect {held} before retrying.")
    if expected is not None:
        os.rename(path, held)
    try:
        if expected is not None and (
            (identity is not None and os.stat(held, follow_symlinks=False).st_ino != identity)
            or digest(held) != expected
        ):
            raise RuntimeError("Save changed during recovery. Preserving the current file and session marker.")
        if replacement is not None:
            os.rename(replacement, path)
    except BaseException:
        if expected is not None:
            try:
                os.rename(held, path)
            except FileExistsError as conflict:
                raise RuntimeError(f"Concurrent save at {path}. Both files retained. Inspect {held}.") from conflict
        raise
    if expected is not None:
        os.remove(held)


def keep_session_copy(path, written):
    aside = os.path.join(SAVES_KEPT, "session-" + os.path.basename(path))
    if not os.path.exists(aside):
        with tempfile.NamedTemporaryFile(dir=SAVES_KEPT, delete=False) as tmp:
            staged = tmp.name
        try:
            shutil.copy2(path, staged)
            if digest(staged) != written:
                raise RuntimeError("Save changed while copying. Preserving the session marker.")
            os.rename(staged, aside)
        finally:
            if os.path.exists(staged):
                os.remove(staged)
    if digest(aside) != written:
        raise RuntimeError(f"Save changed since the previous restore attempt. Inspect {aside} and {path}.")


def put_back_saves(kept, staged_slot=None):
    """close, the game closed: the save files as they were at start (what the session wrote kept aside)."""
    if not kept:
        return  # Never remove a new player's first saves without a pre-launch profile.
    current = save_files()
    staged_slot = staged_slot or {}
    paths = set(kept) | set(current)
    if staged_slot.get("path"):
        paths.add(staged_slot["path"])
    require_one_profile(paths)
    for path, expected in kept.items():
        if digest(os.path.join(SAVES_KEPT, os.path.basename(path))) != expected:
            raise RuntimeError("Backup mismatch. Preserving the session marker and current saves.")
    if game_running():
        raise RuntimeError("Game started during backup verification. Recovery still pending.")
    for path in sorted(paths):
        name = os.path.basename(path)
        if os.path.lexists(path + ".ff7restore"):
            raise RuntimeError(f"Interrupted recovery. Inspect {path}.ff7restore before retrying.")
        written = current.get(path)
        if written == kept.get(path):
            continue
        # Exclusive creation can skip a new cloud slot. Its presence alone never proves ownership.
        if path not in kept and (
            path != staged_slot.get("path")
            or written != staged_slot.get("digest")
            or ("identity" in staged_slot and os.stat(path, follow_symlinks=False).st_ino != staged_slot["identity"])
        ):
            print(f"{now()} {name}: unexpected or changed slot preserved in the profile")
            continue
        if written is not None:
            keep_session_copy(path, written)
        if path in kept:
            backup = os.path.join(SAVES_KEPT, name)
            staged = tempfile.NamedTemporaryFile(dir=os.path.dirname(path), delete=False)
            try:
                staged.close()
                shutil.copy2(backup, staged.name)
                if digest(staged.name) != kept[path]:
                    raise RuntimeError("Staged restore differs from the original. Preserving the recovery marker.")
                exchange_save(path, written, staged.name)
            finally:
                if os.path.exists(staged.name):
                    os.remove(staged.name)
            print(f"{now()} {name}: written in the session, put back as it was (the session's in {SAVES_KEPT})")
        else:
            exchange_save(path, written, identity=staged_slot.get("identity"))
            print(f"{now()} {name}: made in the session, moved to {SAVES_KEPT}")


def session_process():
    """Return one (pid, creation time) for our test, or None if ambiguous.

    Match the marker by both fields as Windows reuses process IDs. During
    startup, use Steam's list or the time window before the ID appears.
    """
    marker = read_marker()
    pids = game_pids()
    if len(pids) != 1:
        return None
    pid = pids[0]
    created = process_created(pid)
    if created is None:
        return None
    for known, when in marker.get("games", []):
        if known == pid:
            # A reused PID must not fall through to the older Steam launch record.
            return (pid, created) if abs(when - created) < 2.0 else None
    for launch in launches_asked(marker):
        if created < launch["asked"] + ASKED_FROM:
            continue
        if pid in launch["pids"] or created <= launch["moved"] + LAUNCH_GRACE:
            return pid, created
    return None


def ours():
    return session_process() is not None


def claim():
    """The running game's processes into the marker: this script's from here on."""
    marker = read_marker()
    marker["games"] = [[pid, created] for pid in game_pids() if (created := process_created(pid)) is not None]
    marker["started"] = time.strftime("%Y-%m-%d %H:%M:%S")
    write_marker(marker)


def log_since(started):
    """ReShade.log's text if the game wrote it after `started` (ReShade starts the file afresh at each launch)."""
    try:
        if os.path.getmtime(LOG) < started:
            return ""
        return open(LOG, encoding="utf-8", errors="replace").read()
    except OSError:
        return ""


def steam_note(launch):
    return (
        f"; Steam is still at {launch['task']} with a launch this script asked for at "
        f"{time.strftime('%H:%M:%S', time.localtime(launch['asked']))}: the game may yet come (game.py close closes it)"
    )


def engine_crash(process):
    """Unreal can handle a fatal error itself, with a dialog but no Windows Application Error event.
    Match its report to this run by executable, PID and process lifetime. Never print the report's personal fields.
    """
    pid, created = process
    for saves in SAVE_FOLDERS:
        pattern = os.path.join(
            glob.escape(os.path.dirname(saves)), "Saved", "Crashes", "UE4CC-*", "CrashContext.runtime-xml"
        )
        for path in glob.iglob(pattern):
            try:
                if os.path.getmtime(path) < created:
                    continue
                props = ET.parse(path).find("RuntimeProperties")
            except (OSError, ET.ParseError, LookupError, ValueError):
                continue  # Unreal can still be writing this, try again at close
            if props is None or props.findtext("ProcessId") != str(pid):
                continue
            if props.findtext("ExecutableName", "").lower() != os.path.splitext(GAME)[0]:
                continue
            kind = props.findtext("CrashType")
            if kind not in ("Crash", "Assert", "GPUCrash", "OutOfMemory", "Hang"):
                continue
            frame = re.search(r"^\s*([\w.-]+)\s+0x[\da-f]+\s*\+\s*([\da-f]+)", props.findtext("PCallStack", ""), re.I)
            return f"{kind} in {frame[1]} + {frame[2]}" if frame else kind
    return None


def session_crashed():
    for process in read_marker().get("games", []):
        crash = engine_crash(process)
        if crash:
            print(f"{now()} Unreal recorded a fatal error for the test process {process[0]}: {crash}", flush=True)
            return True
    return False


def wait_for_process(started, timeout):
    """True once the game's process is there: within a minute, or within `timeout` while Steam's log shows the launch
    this script asked for under way or just finished (where Steam is gets a line once it has stood there for ten
    seconds)."""
    said = ""
    while not game_running():
        waited = time.time() - started
        marker = read_marker()
        launch = under_way(marker)
        if held_for_answer(launch):
            print(f"{now()} the game is not running: {held_note(launch)}", flush=True)
            return False
        if launch and launch["task"] != said and time.time() - launch["moved"] >= 10.0:
            said = launch["task"]
            since = time.strftime("%H:%M:%S", time.localtime(launch["moved"]))
            print(f"{now()} Steam is at {said} (since {since})", flush=True)
        if waited > timeout or (waited > 60.0 and not coming(marker)):
            print(f"{now()} the game is not running" + (steam_note(launch) if launch else ""), flush=True)
            return False
        time.sleep(1.0)
    return True


def wait_for(started, found, timeout, what):
    """True once ReShade.log (written since `started`) has what `found` looks for; the game's process is there when
    this is called, so a game no longer running has ended."""
    end = time.time() + timeout
    while time.time() < end:
        if found(log_since(started)):
            print(f"{now()} {what}", flush=True)
            return True
        if not game_running():
            print(f"{now()} the game is not running", flush=True)
            return False
        time.sleep(1.0)
    print(f"{now()} not within {timeout:.0f} s: {what}", flush=True)
    return False


def title_inputs(row):
    """Key, extended, seconds to wait. The load list starts at the newest save and wraps on Up."""
    enter = (0x0D, False, 4.0)
    if row is None:
        return [enter] * 3
    if not row:
        raise ValueError("Rows count from 1 or -1")
    down = (0x28, True, 0.4)
    up = (0x26, True, 0.4)
    select = [down] * (row - 1) if row > 0 else [up] * -row
    return [enter, down, enter, *select, enter]


def wake_screen():
    """Wakes the screen and keeps it on while this script runs. Off, it gives no picture of itself and a session's
    first capture key did not reach the game (2026-12-24)."""
    kernel32.SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED)
    for step in (1, -1):
        user32.mouse_event(MOUSEEVENTF_MOVE, step, 0, 0, 0)
        time.sleep(0.05)


def stage_device_profile(profile):
    """Use a backed-up graphics profile for this session only, under normal save recovery."""
    kept = read_marker().get("saves", {})
    name = "ff7rebirthdevice.sav"
    targets = [path for path in kept if os.path.basename(path).lower() == name]
    if len(targets) != 1 or os.path.basename(profile).lower() != name:
        raise ValueError("Need one saved device file and a matching graphics profile")
    target = targets[0]
    backup = os.path.join(SAVES_KEPT, os.path.basename(target))
    with open(backup, "rb") as original, open(profile, "rb") as trial:
        before, data = original.read(), trial.read()
    if not data or len(data) != len(before) or hashlib.sha256(before).hexdigest() != kept[target]:
        raise ValueError("Graphics profile size or session backup mismatch")
    staged = tempfile.NamedTemporaryFile(dir=os.path.dirname(target), delete=False)
    try:
        with staged as out:
            out.write(data)
        if game_running() or save_files().get(target) != kept[target]:
            raise RuntimeError("Game started or device settings changed before staging")
        exchange_save(target, kept[target], staged.name)
    finally:
        if os.path.exists(staged.name):
            os.remove(staged.name)
    print(f"{now()} temporary graphics profile {hashlib.sha256(data).hexdigest()[:16]}", flush=True)


def prepare_replay(args, previous):
    """Back up the profile and resolve a requested slot before any launch request."""
    saves = keep_saves()
    # A failed slot copy must be recoverable without attributing a launch to Steam.
    if saves:
        write_marker({**previous, "saves": saves})
    if args.save:
        slot = bring_save(args.save)
        if slot is None:
            if saves:
                write_marker(previous)
            print(f"{args.save}: no save folder or no free slot: nothing started")
            return None
        if args.load_row is None and not args.title:
            args.load_row = row_of(slot)
            if args.load_row is None:
                # No game was launched. Leave any concurrent profile changes alone.
                staged = read_marker()["staged_slot"]
                if os.path.exists(staged["path"]) and digest(staged["path"]) == staged["digest"]:
                    exchange_save(staged["path"], staged["digest"], identity=staged["identity"])
                write_marker(previous)
                print(f"{slot}: missing or ambiguous save timestamp. Nothing started.")
                return None
        print(f"{now()} {os.path.basename(args.save)} in as {slot} for the session, row {args.load_row}", flush=True)
    return saves


@session_lock()
def start(args):
    if game_running():
        print(
            f"the game already runs ({'started by this script' if ours() else 'not started by this script'}): "
            "nothing started"
        )
        return 1
    previous = read_marker()
    held = under_way(previous)
    if held_for_answer(held):
        print(f"{held_note(held)}: nothing started")
        return 1
    if launch_pending(previous):
        print("Steam can still start the previous session. Nothing started.")
        return 1
    started = time.time()
    if previous.get("saves"):
        print(f"previous session's saves pending in {SAVES_KEPT}: nothing started")
        return 1
    saves = prepare_replay(args, previous)
    if saves is None:
        return 1
    # The request goes into the marker before Steam has it: whatever Steam makes of it, and whenever, is this
    # script's (a day's requests are kept: Steam's log ties a late game to the one it came from).
    wake_screen()
    asked = [t for t in read_marker().get("asked", []) if started - t < 86400.0] + [started]
    launch = {"asked": asked, "saves": saves}
    if args.save:
        launch["staged_slot"] = read_marker()["staged_slot"]
    write_marker(launch)
    if getattr(args, "device_profile", None):
        stage_device_profile(args.device_profile)
    os.startfile(STEAM_URL)
    print(f"{now()} started through Steam", flush=True)
    if not wait_for_process(started, args.launch_timeout):
        return 1
    claim()
    device_line, said = (
        (PLAIN_DEVICE_LINE, "ReShade has the game's device")
        if args.plain
        else (DEVICE_LINE, "the ray tracing has its device")
    )
    if not wait_for(started, lambda text: device_line in text or SESSION_OFF_LINE in text, 240, said):
        return 1
    if not args.plain and SESSION_OFF_LINE in log_since(started):
        print(f"{now()} the ray tracing is off for the session: the world by the clock", flush=True)
        args.plain = True
    claim()  # the launcher's process has made way for the game's own by now
    if args.title:
        return 0
    time.sleep(19.0 if args.plain else 16.0)  # the logos, to the title's prompt
    if session_crashed():
        return 3
    if not game_running():
        print(f"{now()} the game ended before the title")
        return 1
    if not bring_game_to_front():
        print(f"{now()} the game did not come in front", flush=True)
    inputs = title_inputs(args.load_row)
    for press, (vk, extended, delay) in enumerate(inputs, 1):
        key = {0x0D: "Enter", 0x26: "Up", 0x28: "Down"}[vk]
        if not tap(vk, extended, 30):
            print(f"{now()} {key} {press} not sent: the game was not in front", flush=True)
            return 1
        print(f"{now()} {key} {press}", flush=True)
        # Only the load-transition recorder needs control before the fade.
        # The replay still owns the save, foreground check and close sequence.
        if press == len(inputs) and getattr(args, "record_load", False):
            return 0
        time.sleep(delay)
    if args.plain or CAPTURE_OFF_LINE.search(log_since(started)):
        time.sleep(12.0)
        if session_crashed():
            return 3
        if not game_running():
            print(f"{now()} the game ended during the load")
            return 1
        print(f"{now()} in the world by the clock (no line of the ray tracing's to say so)", flush=True)
    elif not wait_for(started, lambda text: WORLD_LINE.search(text) is not None, args.world_timeout, "in the world"):
        return 1
    time.sleep(5.0)  # the fade in
    if args.settle > 0:
        print(f"{now()} in the world; {args.settle:.0f} s for its loading to settle", flush=True)
        time.sleep(args.settle)
    print(f"{now()} the game in front: {game_in_front()}", flush=True)
    return 0


def exit_crash(asked):
    """3 and a line when Windows recorded the game's exit as a crash since `asked` (its event may take a few seconds
    to appear after the process is gone), else 0."""
    for _ in range(3):
        found = crash_offset.events(time.time() - asked + 5.0)
        if found:
            namer = crash_offset.Namer(crash_offset.BUILD)
            print(f"{now()} THE EXIT WAS RECORDED AS A CRASH: {crash_offset.describe(found[0], namer)}")
            return 3
        time.sleep(2.0)
    return 0


def launch_pending(marker):
    # Steam may still be starting up before the first line appears in its log.
    asked = marker.get("asked", [])
    if not asked:
        return False
    if coming(marker):
        return True
    return not marker.get("games") and time.time() - asked[-1] <= ASKED_TO and not launches_asked({"asked": asked[-1:]})


@session_lock()
def settle_saves():
    """The save files put back once this script has closed its game; the marker then forgets them."""
    marker = read_marker()
    if launch_pending(marker) or game_running():
        print("Game running or Steam launch pending. Preserved the recovery marker and backup. Retry close later.")
        return False
    kept = marker.pop("saves", None)
    if kept is not None:
        pending = marker.pop("pending_copy", None)
        if pending and kept:
            folder = os.path.dirname(next(name for name in kept if name.lower().endswith(".sav")))
            discard_pending_copy(folder, pending)
        staged_slot = marker.pop("staged_slot", None)
        put_back_saves(kept, staged_slot)
        restored = save_files()
        if any(restored.get(path) != expected for path, expected in kept.items()):
            raise RuntimeError("Save verification failed. Preserving the recovery marker.")
        write_marker(marker)
    return True


def write_dump(pid):
    try:
        return hang_dump.write(pid)
    except OSError as error:
        return f"none, {error}"


def force_close(process):
    # The user might have relaunched during the minute spent waiting for a
    # graceful exit. A process name or a recycled PID alone cannot identify it.
    if process is None or session_process() != process:
        print(f"{now()} the test process changed during close. Left the game and saves alone.")
        return 1
    # Keep the same kernel object through dump collection, even if Windows reuses the PID.
    access = 0x1000 | 0x0001 | 0x100000  # QUERY_LIMITED_INFORMATION, TERMINATE, SYNCHRONIZE
    handle = kernel32.OpenProcess(access, False, process[0])
    if not handle:
        print(f"{now()} cannot open the test process for shutdown")
        return 1
    try:
        if handle_created(handle) != process[1]:
            print(f"{now()} process changed before shutdown")
            return 1
        print(f"{now()} its threads (tools/cpu_tools/hang_dump.py read): {write_dump(process[0])}")
        if kernel32.WaitForSingleObject(handle, 0) == 258:  # WAIT_TIMEOUT, still running
            kernel32.TerminateProcess(handle, 1)
        if kernel32.WaitForSingleObject(handle, 3000) != 0:
            print(f"{now()} cannot confirm the test process exited")
            return 1
    finally:
        kernel32.CloseHandle(handle)
    running = game_running()
    print(
        f"{now()} the game did not close in 60 s. Finished timeout recovery for PID {process[0]}. Running now {running}"
    )
    if running:
        return 1
    if not settle_saves():
        return 1
    return 4  # the run failed even when recovery succeeded


@session_lock()
def close(args):
    if not game_running():
        launch = under_way(read_marker())
        print("the game is not running" + (steam_note(launch) if launch else ""))
        if read_marker().get("saves"):
            if args.put_back:  # the session's game ended by itself (a crash) and no one played since
                if launch or not settle_saves():
                    return 1
                if session_crashed():
                    return 3
            else:
                print(
                    f"  (not put back, the user may have played since: the session's copy of the saves in "
                    f"{SAVES_KEPT}; --put-back when the session's own game crashed)"
                )
        return 1 if launch else 0
    process = session_process()
    if process is None:
        print("Could not identify a single game started by this script. Left the game alone.")
        return 1
    asked = time.time()
    for hwnd in game_windows():
        owner = wintypes.DWORD()
        user32.GetWindowThreadProcessId(wintypes.HWND(hwnd), ctypes.byref(owner))
        if owner.value != process[0] or process_created(owner.value) != process[1]:
            continue
        user32.PostMessageW(wintypes.HWND(hwnd), WM_CLOSE, 0, 0)
    end = time.time() + 60
    dump = None
    while time.time() < end:
        if not game_running():
            print(f"{now()} the game closed")
            if not settle_saves():
                return 1
            log = log_since(asked)
            fault = CLOSING_FAULT.search(log)
            if fault:
                known = int(fault[1], 16) in hang_dump.RIG_FAULTS
                print(f"{now()} THE GAME CRASHED WHILE CLOSING, at exe+0x{fault[1]}; the add-on ended it")
                if known:
                    print(f"{now()} Its FRigVMMemoryContainer shutdown fault (docs/one-addon.md).")
                return 3
            if STUCK_EXIT_LINE in log:
                print(f"{now()} THE GAME CRASHED WHILE CLOSING; the add-on ended it (its threads: {dump})")
                if hang_dump.rig_exit_in(dump):
                    print(f"{now()} Found FRigVMMemoryContainer shutdown faults in the dump (docs/one-addon.md).")
                return 3
            return 3 if session_crashed() else exit_crash(asked)
        if dump is None and time.time() > end - 30:  # an exit takes 3 to 5 s, and the add-on ends a stuck one after 45
            dump = write_dump(process[0])
        time.sleep(1.0)
    if args.force:
        return force_close(process)
    print(f"{now()} the game did not close in 60 s (close --force ends it)")
    return 1


def status(_args):
    launch = under_way(read_marker())
    print(
        f"running {game_running()} (pids {game_pids()}), started by this script {ours()}, in front {game_in_front()}"
        + (steam_note(launch) if launch else "")
    )
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    start_parser = commands.add_parser("start")
    start_parser.add_argument("--title", action="store_true", help="stop at the title screen")
    start_parser.add_argument("--save", help="a test save, in a free slot for the session")
    start_parser.add_argument("--load-row", type=int, help="Load Game list position (1 newest, -1 oldest), not slot ID")
    start_parser.add_argument("--plain", action="store_true", help="the game without our add-on: no line of ours")
    start_parser.add_argument("--world-timeout", type=float, default=240.0)
    start_parser.add_argument("--settle", type=float, default=0.0, help="seconds in the world before returning")
    start_parser.add_argument("--launch-timeout", type=float, default=600.0, help="for Steam to start the game")
    close_parser = commands.add_parser("close")
    close_parser.add_argument("--force", action="store_true")
    close_parser.add_argument("--put-back", action="store_true", help="the saves too when the game already ended")
    commands.add_parser("status")
    args = parser.parse_args()
    if args.command == "start" and args.load_row is not None and (args.title or not 1 <= abs(args.load_row) <= 100):
        parser.error("--load-row needs a nonzero row in -100..100 and cannot be combined with --title")
    try:
        sys.exit({"start": start, "close": close, "status": status}[args.command](args))
    except SessionBusy as error:
        sys.exit(str(error))


if __name__ == "__main__":
    main()
