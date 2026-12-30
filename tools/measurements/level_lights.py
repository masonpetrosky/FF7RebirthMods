"""The level's lights (a lighting sublevel exported by tools/ue_export as JSON) against the lamps a RenderDoc capture
drew (RayTracing/captures/lights_<frame>/lights.txt): each light's world position from its own relative
transform and its attach parents', the drawn lamp nearest it, and the lights near the capture's camera that no lamp
matches (baked only, or culled).

Usage: level_lights.py <level json> <lights.txt> [--camera X Y Z] [--near CM] [--csv OUT]
"""

from __future__ import annotations

import argparse
import json
import math
import re
import sys
from pathlib import Path
from typing import Any

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import shared_python  # noqa: F401

# isort: split
import numpy as np


def rotator(r: dict | None) -> np.ndarray:
    """Unreal's FRotator (degrees: pitch about Y, yaw about Z, roll about X) as a matrix acting on column vectors."""
    if not r:
        return np.eye(3)
    p, y, ro = (math.radians(r.get(k, 0.0)) for k in ("Pitch", "Yaw", "Roll"))
    sp, cp, sy, cy, sr, cr = math.sin(p), math.cos(p), math.sin(y), math.cos(y), math.sin(ro), math.cos(ro)
    # FRotationMatrix: rows are the X, Y, Z axes.
    m = np.array(
        [
            [cp * cy, cp * sy, sp],
            [sr * sp * cy - cr * sy, sr * sp * sy + cr * cy, -sr * cp],
            [-(cr * sp * cy + sr * sy), cy * sr - cr * sp * sy, cr * cp],
        ]
    )
    return m.T


def vec(v: dict | None, default: float = 0.0) -> np.ndarray:
    if not v:
        return np.array([default] * 3)
    return np.array([v.get("X", default), v.get("Y", default), v.get("Z", default)])


def key_of(object_name: str) -> str:
    """'Class'Level:PersistentLevel.Actor.Component'' -> 'PersistentLevel.Actor.Component'."""
    m = re.search(r"'[^:]*:(.*)'$", object_name)
    return m.group(1) if m else object_name


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("level")
    ap.add_argument("drawn")
    ap.add_argument("--camera", nargs=3, type=float)
    ap.add_argument("--near", type=float, default=2000.0)
    ap.add_argument("--csv")
    a = ap.parse_args()

    exports = json.load(open(a.level, encoding="utf-8"))
    by_key = {}
    for e in exports:
        outer = e.get("Outer", {}).get("ObjectName", "")
        by_key[key_of(outer) + "." + e["Name"] if outer else e["Name"]] = e

    def world(e: dict, depth: int = 0) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
        """The component's world rotation, scale and location."""
        p = e.get("Properties", {})
        rot, scale, loc = (
            rotator(p.get("RelativeRotation")),
            vec(p.get("RelativeScale3D"), 1.0),
            vec(p.get("RelativeLocation")),
        )
        parent = p.get("AttachParent")
        if parent and depth < 16:
            pe = by_key.get(key_of(parent["ObjectName"]))
            if pe is not None:
                prot, pscale, ploc = world(pe, depth + 1)
                return prot @ rot, pscale * scale, ploc + prot @ (pscale * loc)
        return rot, scale, loc

    drawn = []
    skipped = 0
    for line in open(a.drawn, encoding="utf-8"):
        parts = line.split("|")
        if len(parts) < 4 or not parts[0].strip()[:1].isdigit():
            continue
        try:
            pos = json.loads(parts[1])
            radius = float(parts[2])
            colour = json.loads(parts[3])
        except ValueError:
            skipped += 1
            continue
        drawn.append((np.array(pos), radius, colour, line.split()[0]))
    dpos = np.array([d[0] for d in drawn]) if drawn else np.zeros((0, 3))
    print(f"{len(drawn)} drawn lamps in {a.drawn} ({skipped} lines of another form skipped)")

    rows: list[dict[str, Any]] = []
    for e in exports:
        if e.get("Type") not in ("PointLightComponent", "SpotLightComponent"):
            continue
        p = e.get("Properties", {})
        rot, _, loc = world(e)
        forward = rot[:, 0] / max(np.linalg.norm(rot[:, 0]), 1e-9)  # a spot shines along its X axis
        actor = key_of(e["Outer"]["ObjectName"]).split(".")[-1]
        group = re.sub(r"_?\d+$", "", actor)
        dist = np.linalg.norm(dpos - loc, axis=1) if len(drawn) else np.array([1e9])
        k = int(np.argmin(dist))
        rows.append(
            {
                "actor": actor,
                "group": group,
                "type": e["Type"][:-14],
                "mobility": str(p.get("Mobility", "(default)")).replace("EComponentMobility::", ""),
                "x": loc[0],
                "y": loc[1],
                "z": loc[2],
                "fx": forward[0],
                "fy": forward[1],
                "fz": forward[2],
                "radius": p.get("AttenuationRadius", "(default)"),
                "intensity": p.get("Intensity", "(default)"),
                "units": str(p.get("IntensityUnits", "(default)")).replace("ELightUnits::", ""),
                "max_draw": p.get("MaxDrawDistance", 0.0),
                "visible": p.get("bVisible", True),
                "nearest_drawn": float(dist[k]),
                "drawn_radius": drawn[k][1] if drawn else 0.0,
                "camera": float(np.linalg.norm(loc - np.array(a.camera))) if a.camera else 0.0,
            }
        )
    matched = sum(1 for r in rows if r["nearest_drawn"] < 20)
    print(f"{len(rows)} level lights; {matched} within 20 cm of a drawn lamp")
    used = set()
    for r in rows:
        if r["nearest_drawn"] < 20:
            used.add(round(r["x"]) * 0 + 1)
    if a.camera:
        near = sorted((r for r in rows if r["camera"] < a.near), key=lambda r: r["camera"])
        undrawn = [r for r in near if r["nearest_drawn"] >= 20]
        print(
            f"within {a.near:.0f} cm of the camera: {len(near)} level lights, {len(near) - len(undrawn)} drawn, "
            f"{len(undrawn)} not"
        )
        from collections import Counter

        print(
            "  drawn by group:",
            Counter((r["group"], r["mobility"]) for r in near if r["nearest_drawn"] < 20).most_common(12),
        )
        print("  NOT drawn by group:", Counter((r["group"], r["mobility"]) for r in undrawn).most_common(12))
        for r in undrawn[:25]:
            print(
                f"    {r['actor']:40s} {r['type']:6s} {r['mobility']:10s} cam {r['camera']:6.0f} cm  radius {r['radius']} "
                f"intensity {r['intensity']} {r['units']} maxdraw {r['max_draw']} visible {r['visible']} "
                f"nearest drawn {r['nearest_drawn']:.0f} cm"
            )
    # Drawn lamps no level light matches (from other sublevels).
    lpos = np.array([[r["x"], r["y"], r["z"]] for r in rows])
    unmatched = [d for d in drawn if np.min(np.linalg.norm(lpos - d[0], axis=1)) >= 20]
    print(f"drawn lamps no level light of this sublevel matches: {len(unmatched)} of {len(drawn)}")
    if a.csv:
        import csv

        with open(a.csv, "w", newline="", encoding="utf-8") as f:
            w = csv.DictWriter(f, fieldnames=list(rows[0]))
            w.writeheader()
            w.writerows(rows)


if __name__ == "__main__":
    main()
