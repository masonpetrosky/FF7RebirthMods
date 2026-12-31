"""Runs a long upscaling batch only while the game is closed.

Usage: batch_supervisor.py <log file> -- <build command ...>

Every 30 s: if FF7 Rebirth is running, the batch is stopped (it resumes from its cache later);
once the game has been closed for IDLE_MINUTES, the batch is (re)started. When the batch
finishes successfully the supervisor exits.
"""

from __future__ import annotations

import subprocess
import sys
import time
import uuid
from datetime import datetime
from pathlib import Path

IDLE_MINUTES = 10
POLL_SECONDS = 30
GAME = "ff7rebirth_.exe"


def game_running() -> bool | None:
    try:
        result = subprocess.run(
            ["tasklist", "/FI", f"IMAGENAME eq {GAME}", "/NH"], capture_output=True, text=True, timeout=10
        )
    except (OSError, subprocess.TimeoutExpired):
        return None
    if result.returncode or not result.stdout.strip():
        return None
    return GAME in result.stdout.lower()


def stop_batch(batch: subprocess.Popen) -> bool:
    if batch.poll() is not None:
        return True
    try:
        result = subprocess.run(["taskkill", "/T", "/F", "/PID", str(batch.pid)], capture_output=True, timeout=10)
        if result.returncode:
            return batch.poll() is not None
        batch.wait(timeout=10)
        return True
    except (OSError, subprocess.TimeoutExpired):
        return False


def log(path: Path, message: str) -> None:
    with open(path, "a", encoding="utf-8") as f:
        f.write(f"[supervisor {datetime.now():%Y-%m-%d %H:%M:%S}] {message}\n")


def main() -> None:
    log_path = Path(sys.argv[1])
    command = sys.argv[sys.argv.index("--") + 1 :]
    batch: subprocess.Popen | None = None
    # Never consume a stop request from another invocation, even on a shared log.
    stop = log_path.with_name(f"{log_path.name}.{uuid.uuid4().hex}.stop")
    log(log_path, f"stop file: {stop.name}")
    last_game_seen = float("-inf")
    log(log_path, f"started; batch runs {IDLE_MINUTES} min after the game closes")
    while True:
        running = game_running()
        if batch is not None and batch.poll() is not None:
            if batch.returncode == 0:
                stop.unlink(missing_ok=True)
                log(log_path, "batch finished")
                return
            log(log_path, f"batch exited with code {batch.returncode}; retrying after the idle delay")
            batch = None
            last_game_seen = time.monotonic()
        stopping = stop.exists()
        if stopping or running is not False:
            last_game_seen = time.monotonic()
            if running is None:
                log(log_path, "game status unavailable, deferring work")
            if batch is not None and not stop_batch(batch):
                log(log_path, "could not stop batch, retaining process handle for retry")
            elif batch is not None and batch.returncode == 0:
                stop.unlink(missing_ok=True)
                log(log_path, "batch finished")
                return
            elif stopping:
                stop.unlink(missing_ok=True)
                log(log_path, "stop requested, supervisor exiting")
                return
            else:
                if batch is not None:
                    log(log_path, "batch paused")
                batch = None
        elif batch is None and time.monotonic() - last_game_seen >= IDLE_MINUTES * 60:
            log(log_path, "game closed: batch resumed")
            with log_path.open("a", encoding="utf-8") as output:
                batch = subprocess.Popen(
                    command, stdout=output, stderr=subprocess.STDOUT, creationflags=subprocess.CREATE_NO_WINDOW
                )
        time.sleep(POLL_SECONDS)


if __name__ == "__main__":
    main()
