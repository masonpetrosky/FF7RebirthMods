"""Durable replay transitions. Callers hold the profile lock until each operation returns."""

import os
import re
import shutil
import tempfile
import time
from collections.abc import Callable
from dataclasses import dataclass

from .profile import exchange_save
from .save_history import digest

RECOVERY_FIELDS = {"saves", "dispatching", "pending_copy", "staged_slot"}


def discard_pending_copy(folder, pending):
    if not pending or not re.fullmatch(r"ff7stage-[\w-]+\.tmp", pending["name"]):
        return
    path = os.path.join(folder, pending["name"])
    if os.path.lexists(path) and os.stat(path, follow_symlinks=False).st_ino == pending["identity"]:
        os.remove(path)


@dataclass(frozen=True)
class ReplayJournal:
    read: Callable[[], dict]
    publish: Callable[[dict], None]

    def reserve(self, saves):
        # A staging failure must never inherit a previous process or launch request.
        if saves:
            self.publish({"saves": saves})

    def cancel(self, previous):
        """Undo only our unpublished launch's own slot. Preserve concurrent arrivals."""
        staged = self.read().get("staged_slot")
        if staged and os.path.exists(staged["path"]) and digest(staged["path"]) == staged["digest"]:
            exchange_save(staged["path"], staged["digest"], identity=staged["identity"])
        self.publish(previous)

    def stage_slot(self, path):
        """start --save: a test place's save (build/test_saves) into the first free slot from 28, after keep_saves, so close
        takes it out again."""
        marker = self.read()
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
            self.publish(marker)
            shutil.copyfile(path, temporary)
            if digest(temporary) != expected:
                raise RuntimeError("Test save changed while staging")
            for slot in range(28, 100):
                target = os.path.join(folder, f"ff7rebirth{slot:03d}.sav")
                if os.path.lexists(target):
                    continue
                marker["staged_slot"] = {"path": target, "digest": expected, "identity": identity}
                self.publish(marker)
                try:
                    os.rename(temporary, target)
                except FileExistsError:
                    continue
                marker.pop("pending_copy")
                self.publish(marker)
                return os.path.basename(target)
            return None
        finally:
            discard_pending_copy(folder, marker.get("pending_copy"))

    def dispatch(self, saves, has_slot, launch_steam):
        launch = {"saves": saves}
        if has_slot:
            launch["staged_slot"] = self.read()["staged_slot"]
        started = time.time()
        # A crash during ShellExecute must delay recovery, but cannot authorize
        # close. The owner record remains until the profile has been restored.
        self.publish({**launch, "dispatching": started})
        try:
            launch_steam()
        except OSError:
            self.publish(launch)
            raise
        launch["asked"] = [started]
        self.publish(launch)
        return started

    def restore(self, marker, put_back_saves, save_files):
        """Publish completion only after rereading and verifying every original."""
        kept = marker.get("saves")
        if kept is not None:
            pending = marker.get("pending_copy")
            if pending and kept:
                folder = os.path.dirname(next(name for name in kept if name.lower().endswith(".sav")))
                discard_pending_copy(folder, pending)
            staged_slot = marker.get("staged_slot")
            put_back_saves(kept, staged_slot)
            restored = save_files()
            if any(restored.get(path) != expected for path, expected in kept.items()):
                raise RuntimeError("Save verification failed. Preserving the recovery marker.")
            history = {key: value for key, value in marker.items() if key not in RECOVERY_FIELDS | {"games", "asked"}}
            if "games" in marker:
                history["last_games"] = marker["games"]
            self.publish(history)
        return True
