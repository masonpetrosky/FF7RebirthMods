"""Serialize access to the installed profile and persist the replay recovery marker."""

import ctypes
import hashlib
import json
import os
import tempfile
from contextlib import contextmanager
from ctypes import wintypes


class SessionBusy(RuntimeError):
    """A different automation session owns the save profile."""


def profile_id(roots):
    identity = os.pathsep.join(os.path.normcase(os.path.abspath(p)) for p in roots)
    return hashlib.sha256(identity.encode()).hexdigest()


def owner_path(roots):
    return os.path.join(os.environ["LOCALAPPDATA"], "FF7RebirthMods", "sessions", profile_id(roots) + ".json")


def check_owner(path, marker):
    # Only the owning checkout may use its local journal and backups. Never
    # follow an external path from the owner record to restore or delete files.
    if not os.path.exists(path):
        return False
    owner = read_marker(path).get("marker")
    if not isinstance(owner, str) or not os.path.isabs(owner):
        raise SessionBusy(f"Invalid recovery owner in {path}. Preserve the backups for recovery.")
    if os.path.normcase(owner) != os.path.normcase(os.path.abspath(marker)):
        raise SessionBusy(f"Another checkout has pending recovery at {owner}. Run close --put-back there first.")
    if not os.path.isfile(marker):
        raise SessionBusy(f"Missing recovery marker {marker}. Preserve the backups for recovery.")
    return True


@contextmanager
def profile_lock(roots, marker=None):
    """Windows mutexes are reentrant on the owning thread and released after a crash."""
    api = ctypes.WinDLL("kernel32", use_last_error=True)
    api.CreateMutexW.argtypes = [ctypes.c_void_p, wintypes.BOOL, wintypes.LPCWSTR]
    api.CreateMutexW.restype = wintypes.HANDLE
    api.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
    api.WaitForSingleObject.restype = wintypes.DWORD
    api.ReleaseMutex.argtypes = api.CloseHandle.argtypes = [wintypes.HANDLE]
    # Independent checkouts can manage the same profile. Use the profile roots, not the checkout.
    folders = roots()
    name = "Local\\FF7RebirthMods-" + profile_id(folders)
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
            if marker:
                path, local = owner_path(folders), marker()
                if check_owner(path, local):
                    # A stop after publishing the owner or after completing
                    # recovery can leave an idle owner. Only its checkout clears it.
                    if "saves" not in read_marker(local):
                        os.remove(path)
                elif "saves" in read_marker(local):
                    # Adopt a pending session from before shared ownership.
                    write_marker(path, {"marker": os.path.abspath(local)})
            yield
        finally:
            api.ReleaseMutex(handle)
    finally:
        api.CloseHandle(handle)


def read_marker(path):
    try:
        with open(path, encoding="utf-8") as source:
            marker = json.load(source)
    except FileNotFoundError:
        return {}
    if not isinstance(marker, dict) or ("saves" in marker and not isinstance(marker["saves"], dict)):
        raise ValueError("Invalid game session marker. Preserve the saved files for recovery.")
    return marker


def write_marker(path, marker):
    directory = os.path.dirname(path)
    os.makedirs(directory, exist_ok=True)
    staged = tempfile.NamedTemporaryFile("w", encoding="utf-8", dir=directory, delete=False)
    try:
        with staged:
            json.dump(marker, staged)
            staged.flush()
            os.fsync(staged.fileno())
        os.replace(staged.name, path)
    finally:
        if os.path.exists(staged.name):
            os.remove(staged.name)


def publish_session(roots, local, marker):
    """Reserve the profile before recording a pending swap. Release it last."""
    path = owner_path(roots)
    with profile_lock(lambda: roots):
        owned = check_owner(path, local)
        if "saves" in marker and not owned:
            if not os.path.exists(local):
                write_marker(local, {})
            write_marker(path, {"marker": os.path.abspath(local)})
        write_marker(local, marker)
        if owned and "saves" not in marker:
            os.remove(path)
