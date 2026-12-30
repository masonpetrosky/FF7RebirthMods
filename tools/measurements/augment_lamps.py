"""A capture's lamp folder with the level's lights it did not draw (FF7RebirthRayTracing, the off-screen lamps): each
undrawn level light within --reach of the camera gets a copy of a drawn lamp's uniforms of the same fixture type
(group: the actor's name without its number), with its own position and, for a spot, its direction (-its X axis).
The game's own values, no unit conversion; a fixture type the capture never drew is reported and left out.

Usage: augment_lamps.py <lamp folder> <out folder> --camera X Y Z [--reach CM] <level csv> [<level csv> ...]
(the CSVs from tools/measurements/level_lights.py --csv against the same capture)
"""

from __future__ import annotations

import argparse
import contextlib
import csv
import shutil
import struct
import sys
from collections import Counter, defaultdict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import shared_python  # noqa: F401

# isort: split
import numpy as np

# lamps.hpp's GameUniforms: 112 bytes; Position at 16, InvRadius 28, Color 32, Direction 48, SpotAngles 80.
POS, INV_RADIUS, COLOR, DIRECTION, SPOT = 16, 28, 32, 48, 80


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("lamps")
    ap.add_argument("out")
    ap.add_argument("csvs", nargs="+")
    ap.add_argument("--camera", nargs=3, type=float, required=True)
    ap.add_argument("--reach", type=float, default=4000.0)
    a = ap.parse_args()

    drawn = {}
    for f in sorted(Path(a.lamps).glob("uniforms_e*.bin")):
        b = f.read_bytes()
        if len(b) != 112:
            continue
        pos = np.array(struct.unpack_from("<3f", b, POS))
        inv_r = struct.unpack_from("<f", b, INV_RADIUS)[0]
        if not inv_r > 0:
            continue
        key = tuple(np.round(pos, 1))
        drawn.setdefault(key, (f.name, b, pos))
    dpos = np.array([v[2] for v in drawn.values()])
    names = list(drawn)
    print(f"{len(drawn)} distinct drawn lamps")

    rows = []
    for c in a.csvs:
        rows += list(csv.DictReader(open(c, encoding="utf-8")))
    cam = np.array(a.camera)
    exemplar: dict[tuple, bytes] = {}  # (group, radius, intensity), (group, radius), (group,): a drawn lamp's uniforms
    check = defaultdict(set)
    sign = Counter()
    matched_drawn = set()
    for r in rows:
        p = np.array([float(r["x"]), float(r["y"]), float(r["z"])])
        d = np.linalg.norm(dpos - p, axis=1)
        k = int(np.argmin(d))
        if d[k] < 20:
            _, b, _ = drawn[names[k]]
            matched_drawn.add(k)
            for key in ((r["group"], r["radius"], r["intensity"]), (r["group"], r["radius"]), (r["group"],)):
                exemplar.setdefault(key, b)
            colour = struct.unpack_from("<3f", b, COLOR)
            check[r["group"]].add((round(1 / struct.unpack_from("<f", b, INV_RADIUS)[0]), round(sum(colour))))
            spot = struct.unpack_from("<2f", b, SPOT)
            if spot[0] > -2:
                dirn = np.array(struct.unpack_from("<3f", b, DIRECTION))
                fwd = np.array([float(r["fx"]), float(r["fy"]), float(r["fz"])])
                sign[
                    "-forward" if np.dot(dirn, -fwd) > 0.99 else "+forward" if np.dot(dirn, fwd) > 0.99 else "neither"
                ] += 1
    print(f"drawn lamps a level light matches: {len(matched_drawn)} of {len(drawn)}")
    print(f"spot direction against the level's X axis: {dict(sign)}")
    varied = {g: v for g, v in check.items() if len(v) > 1}
    print(
        f"fixture types with one (radius, colour) among their drawn: {len(check) - len(varied)} of {len(check)}; "
        f"varied: {list(varied.items())[:6]}"
    )

    out = Path(a.out)
    if out.exists():
        shutil.rmtree(out)
    shutil.copytree(a.lamps, out)
    added, missing, how = 0, Counter(), Counter()
    for i, r in enumerate(rows):
        p = np.array([float(r["x"]), float(r["y"]), float(r["z"])])
        if np.linalg.norm(p - cam) > a.reach:
            continue
        if np.min(np.linalg.norm(dpos - p, axis=1)) < 20:
            continue  # drawn
        key = next(
            (
                k
                for k in ((r["group"], r["radius"], r["intensity"]), (r["group"], r["radius"]), (r["group"],))
                if k in exemplar
            ),
            None,
        )
        if key is None:
            missing[r["group"]] += 1
            continue
        how[len(key)] += 1
        b = bytearray(exemplar[key])
        with contextlib.suppress(ValueError):
            struct.pack_into("<f", b, INV_RADIUS, 1.0 / float(r["radius"]))  # the instance's own radius
        struct.pack_into("<3f", b, POS, *p)
        if struct.unpack_from("<2f", b, SPOT)[0] > -2:
            fwd = np.array([float(r["fx"]), float(r["fy"]), float(r["fz"])])
            struct.pack_into("<3f", b, DIRECTION, *(-fwd))
        (out / f"uniforms_e9{i:06d}.bin").write_bytes(bytes(b))
        added += 1
    print(f"by the same type, radius and intensity {how[3]}, type and radius {how[2]}, type alone {how[1]}")
    print(
        f"added {added} lamps within {a.reach:.0f} cm; left out (no drawn lamp of their type): "
        f"{sum(missing.values())}: {missing.most_common(12)}"
    )


if __name__ == "__main__":
    main()
