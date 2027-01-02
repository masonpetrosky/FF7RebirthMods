"""Run the same offline session and image analysis suites locally and on Windows CI."""

import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SUITES = (
    ("tools/tests/test_session_files.py",),
    ("tools/tests/test_session_tools.py",),
    ("RayTracing/tools/test_baseline_status.py",),
    ("RayTracing/tools/test_shader_paths.py",),
    ("RayTracing/tools/test_kalm_stability.py",),
    ("-m", "unittest", "discover", "-s", "RayTracing/tools/rdc"),
    ("tools/tests/test_vegetation.py",),
    ("tools/tests/test_shoreline.py",),
    ("NpcMotion/tools/test_marker_motion.py",),
    ("NpcMotion/tools/test_pickup_switch.py",),
)


if __name__ == "__main__":
    for suite in SUITES:
        print("Running", *suite, flush=True)
        subprocess.run([sys.executable, "-u", *suite], cwd=ROOT, check=True)
    print(f"All {len(SUITES)} analysis suites passed")
