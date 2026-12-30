"""Attribute Steam log records to launch requests without accessing the live session."""

import re
import time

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
# still pending until Steam names it (2026-12-09: a start gave up in that second, close took the game for the user's
# own, and it stayed open with a batch's build in place).
LAUNCH_GRACE = 30.0
# A launch that goes on passes Steam's "waiting for user response" within its second (CreatingProcess "" on
# 2026-12-09); one that has stood this long waits for a person.
HELD_AFTER = 10.0


STEAM_URL = re.compile(r'^\[([\d-]+ [\d:]+)\] ExecuteSteamURL: "steam://rungameid/2909400"')


def steam_launches(text, *, evidence=False):
    """The game's launches in Steam's console log, oldest first: when each began and last moved, its task now, the
    processes Steam named for it (a process line counts for the launch before it only within two minutes of that
    launch's last line: a game started without Steam's launch is none of its)."""
    launches = []
    request = None
    for line in text.splitlines():
        if evidence and (url := STEAM_URL.match(line)):
            request = time.mktime(time.strptime(url.group(1), "%Y-%m-%d %H:%M:%S"))
            continue
        task = STEAM_TASK.match(line)
        if task:
            when = time.mktime(time.strptime(task.group(1), "%Y-%m-%d %H:%M:%S"))
            last = launches[-1] if launches else None
            if last is None or last["action"] != task.group(2) or last["task"] == "Completed":
                launches.append(
                    {"action": task.group(2), "asked": when, "moved": when, "task": task.group(3), "pids": []}
                )
                if evidence:
                    launches[-1].update(request=request, reported={})
                    request = None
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
                pid = int(process.group(2))
                launches[-1]["pids"].append(pid)
                if evidence:
                    launches[-1]["reported"].setdefault(pid, when)
    return launches


def ownership_launches(text, asked):
    """Require Steam to record the dispatched URL, its next action and the game PID."""
    if not asked:
        return []
    return [
        launch
        for launch in steam_launches(text, evidence=True)
        if launch["request"] is not None
        and ASKED_FROM <= launch["request"] - asked[-1] <= 3.0
        and 0 <= launch["asked"] - launch["request"] <= 3.0
    ]


def matches_request(launch, request):
    return ASKED_FROM <= launch["asked"] - request <= ASKED_TO


def requested_launches(text, asked, since):
    return [
        launch
        for launch in steam_launches(text)
        if any(matches_request(launch, request) for request in asked)
        # An unfinished launch older than the running Steam (or with none running) is one Steam no longer holds.
        and (launch["task"] == "Completed" or (since is not None and launch["moved"] >= since - 1.0))
    ]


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


def steam_note(launch):
    return (
        f"; Steam is still at {launch['task']} with a launch this script asked for at "
        f"{time.strftime('%H:%M:%S', time.localtime(launch['asked']))}: the game may yet come (game.py close closes it)"
    )


def match_process(marker, pids, created_at, launches):
    """Refuse ambiguous processes and recycled IDs before consulting the Steam log."""
    if len(pids) != 1:
        return None
    pid = pids[0]
    created = created_at(pid)
    if created is None:
        return None
    known = marker.get("games", [])
    if known:
        return (pid, created) if known == [[pid, created]] else None
    matches = launches(marker)
    if len(matches) != 1:
        return None
    launch = matches[0]
    reported = launch["reported"].get(pid)
    if reported is None or not launch["asked"] + ASKED_FROM <= created <= launch["moved"] + LAUNCH_GRACE:
        return None
    return (pid, created) if ASKED_FROM <= reported - created <= 5.0 else None
