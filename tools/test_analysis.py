"""Run the same offline session and image analysis suites locally and on Windows CI."""

import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SUITES = (
    ("tools/test_session_tools.py",),
    ("RayTracing/tools/test_baseline_status.py",),
    ("-m", "unittest", "discover", "-s", "RayTracing/tools/rdc"),
    ("tools/test_vegetation.py",),
    ("tools/test_shoreline.py",),
    ("NpcMotion/tools/test_marker_motion.py",),
    ("NpcMotion/tools/test_pickup_switch.py",),
)


if __name__ == "__main__":
    for suite in SUITES:
        print("Running", *suite, flush=True)
        subprocess.run([sys.executable, "-u", *suite], cwd=ROOT, check=True)
    print(f"All {len(SUITES)} analysis suites passed")
