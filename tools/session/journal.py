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


@contextmanager
def profile_lock(roots):
    """Windows mutexes are reentrant on the owning thread and released after a crash."""
    api = ctypes.WinDLL("kernel32", use_last_error=True)
    api.CreateMutexW.argtypes = [ctypes.c_void_p, wintypes.BOOL, wintypes.LPCWSTR]
    api.CreateMutexW.restype = wintypes.HANDLE
    api.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
    api.WaitForSingleObject.restype = wintypes.DWORD
    api.ReleaseMutex.argtypes = api.CloseHandle.argtypes = [wintypes.HANDLE]
    # Independent checkouts can manage the same profile. Use the profile roots, not the checkout.
    identity = os.pathsep.join(os.path.normcase(os.path.abspath(p)) for p in roots())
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
