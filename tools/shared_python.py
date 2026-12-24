"""Import before numpy, OpenCV or Pillow in a tool of tools/ or RayTracing/tools: where this Python has none of them (the
plain `python` of a shell), the same command runs again with the shared one in Documents/Tools/Python/analysis (or
FF7REBIRTH_PYTHON), and its exit code is this one's. Three sessions died on `python tools/...` for want of it."""

import importlib.util
import os
import subprocess
import sys
from pathlib import Path

SHARED = Path(
    os.environ.get("FF7REBIRTH_PYTHON")
    or Path(__file__).resolve().parents[3] / "Tools/Python/analysis/Scripts/python.exe"
)

if (
    importlib.util.find_spec("numpy") is None
    and SHARED.is_file()
    and Path(sys.argv[0]).is_file()  # (not from `python -` or `-c`, whose program is read once)
    and not os.environ.get("FF7R_SHARED_PYTHON")  # (nor for ever, from a shared Python without numpy)
):
    environment = {**os.environ, "FF7R_SHARED_PYTHON": "1"}
    sys.exit(subprocess.run([str(SHARED), *sys.orig_argv[1:]], env=environment, check=False).returncode)
