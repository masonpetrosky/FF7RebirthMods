"""Publish complete session files beside their destination, including recovery records."""

import os
import shutil
import tempfile
from contextlib import contextmanager
from pathlib import Path


@contextmanager
def staged_file(destination):
    target = Path(destination)
    with tempfile.NamedTemporaryFile(dir=target.parent, delete=False) as staged:
        path = Path(staged.name)
    try:
        yield path
        os.replace(path, target)
    finally:
        path.unlink(missing_ok=True)


def write_bytes(destination, data):
    with staged_file(destination) as staged:
        staged.write_bytes(data)


def copy_file(source, destination):
    with staged_file(destination) as staged:
        shutil.copyfile(source, staged)
