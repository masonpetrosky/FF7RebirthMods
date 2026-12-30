"""Keep displaced saves outside the next replay's rotating backup."""

import hashlib
import os
import shutil
import tempfile
from pathlib import Path


def digest(path):
    with open(path, "rb") as source:
        return hashlib.sha256(source.read()).hexdigest()


def keep_session_copy(folder, path, written):
    aside = os.path.join(folder, "session-" + os.path.basename(path))
    if not os.path.exists(aside):
        with tempfile.NamedTemporaryFile(dir=folder, delete=False) as tmp:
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


def archive_session_copies(folder):
    """Run under the session lock, after recovery. Deduplicate identical revisions by slot and digest."""
    source = Path(folder)
    for copy in source.glob("session-*"):
        revision = digest(copy)
        destination = source.parent / "save_history" / revision / copy.name.removeprefix("session-")
        destination.parent.mkdir(parents=True, exist_ok=True)
        # On Windows rename is atomic and fails if the destination exists. A failed
        # rotation leaves either the source or the archived copy available on retry.
        if destination.exists():
            if digest(destination) != revision:
                raise RuntimeError(f"Conflicting save history at {destination}. Backup rotation stopped.")
            copy.unlink()
        else:
            copy.rename(destination)
