"""Enumerate the active save profile and restore only verified files after a replay."""

import fnmatch
import os
import shutil
import tempfile

from .save_history import digest, keep_session_copy

MULTIPLE_PROFILES = "Multiple Steam save profiles. Cannot safely select a profile for automated replay."


def require_one_profile(paths):
    folders = {os.path.dirname(path) for path in paths if path.lower().endswith(".sav")}
    if len(folders) > 1:
        raise RuntimeError(MULTIPLE_PROFILES)


def save_files(roots, window_settings):
    """Inspect every supported root before selecting a profile or touching backups."""
    selected = None
    paths = []
    for root in roots:
        try:
            accounts = os.listdir(root)
        except FileNotFoundError:
            continue
        for account in accounts:
            folder = os.path.join(root, account)
            try:
                names = os.listdir(folder)
            except NotADirectoryError:
                continue
            slots = [os.path.join(folder, name) for name in fnmatch.filter(names, "ff7rebirth*.sav")]
            if not slots:
                continue
            if selected is not None:
                if os.path.samefile(selected, folder):
                    continue
                raise RuntimeError(MULTIPLE_PROFILES)
            selected = folder
            paths = slots
            window = os.path.join(os.path.dirname(root), window_settings)
            if os.path.exists(window):
                paths.append(window)
    return {path: digest(path) for path in paths}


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


def restore(kept, staged_slot, *, folder, current, game_running, now):
    """close, the game closed: the save files as they were at start (what the session wrote kept aside)."""
    if not kept:
        return  # Never remove a new player's first saves without a pre-launch profile.
    staged_slot = staged_slot or {}
    paths = set(kept) | set(current)
    if staged_slot.get("path"):
        paths.add(staged_slot["path"])
    require_one_profile(paths)
    for path, expected in kept.items():
        if digest(os.path.join(folder, os.path.basename(path))) != expected:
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
            keep_session_copy(folder, path, written)
        if path in kept:
            backup = os.path.join(folder, name)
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
            print(f"{now()} {name}: written in the session, put back as it was (the session's in {folder})")
        else:
            exchange_save(path, written, identity=staged_slot.get("identity"))
            print(f"{now()} {name}: made in the session, moved to {folder}")
