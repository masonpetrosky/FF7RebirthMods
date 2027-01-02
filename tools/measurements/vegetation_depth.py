"""Compare traced geometry and the game's depth in a fixed region of check dumps.

Use sample-grid coordinates (480 by 270 at 1920 by 1080 with step 4).
These are camera rays, including back faces. A masked hit need not be
foliage. A matching caster distance says nothing about shadow direction.
Only compare the same framing and settled scene. See depth_check.hlsl.
"""

import argparse
import struct
import sys
from collections import Counter
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import shared_python  # noqa: F401

# isort: split
import numpy as np


def read_check(path):
    raw = path.read_bytes()
    if len(raw) < 8:
        raise ValueError(f"{path}: missing check header")
    width, height = struct.unpack_from("<II", raw)
    if not width or not height or len(raw) != 8 + width * height * 16:
        raise ValueError(f"{path}: expected a complete four-channel depth check")
    values = np.frombuffer(raw, dtype="<f4", offset=8).reshape(height, width, 4)
    if not np.all(np.isfinite(values)):
        raise ValueError(f"{path}: non-finite check data")
    return values


def counts(data, records=None):
    ours, game, caster, met = np.moveaxis(data, -1, 0)
    # Alternate ray and opacity trials reuse these channels. Their negative
    # distances are not caster misses and their packed values are not mesh IDs.
    if np.any((caster <= 0) & (caster != -1)) or np.any(met < 0):
        raise ValueError("expected standard caster distances and mesh records, got diagnostic channels")
    drawn = game > 0
    hit = ours > 0
    both = drawn & hit
    delta = ours - game
    near = both & (delta < -0.01 * game)
    far = both & (delta > 0.01 * game)
    match = both & ~near & ~far
    if records is not None:
        # This is the mesh the ray *did* meet. A far hit can be the rock behind
        # an omitted plant. Record numbers are local to a scene, not asset IDs.
        for label, selected in (("near", near), ("far", far), ("match", match), ("ray_only", ~drawn & hit)):
            codes, number = np.unique(met[selected].astype(np.int64), return_counts=True)
            for code, n in zip(codes, number, strict=True):
                records.setdefault(int(code), Counter())[label] += int(n)
    masked = hit & ((met.astype(np.int64) & 7) == 6)
    casts = (caster > 0) & (np.abs(caster - ours) <= 0.01 * ours)
    return {
        "samples": game.size,
        "both_sky": np.count_nonzero(~drawn & ~hit),
        "ray_only": np.count_nonzero(~drawn & hit),
        "game_only": np.count_nonzero(drawn & ~hit),
        "near": np.count_nonzero(near),
        "far": np.count_nonzero(far),
        "match": np.count_nonzero(match),
        "masked": np.count_nonzero(masked),
        "masked_match": np.count_nonzero(masked & match),
        "masked_cast": np.count_nonzero(masked & casts),
    }


def transitions(previous, current):
    """Count depth-to-sky flips across consecutive checks, including reverse flips."""
    old, new = previous[..., :2] > 0, current[..., :2] > 0
    changed = old != new
    same = new[..., 0] == new[..., 1]
    both = changed[..., 0] & changed[..., 1]
    return {
        "pairs": same.size,
        "ray_flip": np.count_nonzero(changed[..., 0]),
        "game_flip": np.count_nonzero(changed[..., 1]),
        "together": np.count_nonzero(both & same),
        "opposite": np.count_nonzero(both & ~same),
    }


def depth_steps(previous, current):
    """On a common set of four hits, compare steps >1% of the nearer distance.

    The rock behind a moving blade can replace it without exposing sky. Count
    steps either way and distinguish simultaneous steps in opposite directions.
    This includes sampling jitter. Measure a frozen control at the same camera.
    """
    old, new = previous[..., :2], current[..., :2]
    valid = ((old > 0) & (new > 0)).all(axis=-1)
    delta = new - old
    changed = np.abs(delta) > 0.01 * np.minimum(old, new)
    ray, game = valid & changed[..., 0], valid & changed[..., 1]
    same = (delta[..., 0] > 0) == (delta[..., 1] > 0)
    return {
        "surface_pairs": np.count_nonzero(valid),
        "ray_step": np.count_nonzero(ray),
        "game_step": np.count_nonzero(game),
        "step_together": np.count_nonzero(ray & game & same),
        "step_opposite": np.count_nonzero(ray & game & ~same),
    }


def classify_distance(hit, game):
    return np.where((hit > 0) & (hit < game * 0.99), -1, np.where((hit <= 0) | (hit > game * 1.01), 1, 0))


def native_counts(data):
    """CheckVegetation=1. The two traces use identical rays, including rejected candidates."""
    packed, game, filtered, last = np.moveaxis(data, -1, 0)
    flags = last.view("<u4")
    if np.any(flags & ~np.uint32(0x07F39F9F)):
        raise ValueError("unexpected vegetation flags, expected a paired vegetation dump")
    if any(np.any((v <= 0) & (v != -1)) for v in (packed, game, filtered)):
        raise ValueError("invalid distance in paired vegetation dump")
    active = game > 1
    tested = (flags & 31) != 0
    probe = (flags & (1 << 20)) != 0
    sun = (flags & (31 << 8)) != 0
    before = (flags & (1 << 16)) != 0
    after = (flags & (1 << 17)) != 0
    # Nonzero values name one of six private poses in this scene, not a test of the opacity filter.
    wind = (flags >> 21) & 7
    wind_sun = (flags >> 24) & 7
    if np.any((wind == 7) | (wind_sun == 7) | ((wind != 0) & (filtered <= 0)) | ((wind_sun != 0) & ~after)):
        raise ValueError("invalid animated foliage hit")
    if np.any((flags != 0) & ~active) or np.any((flags & 0x39F00 != 0) & ~probe):
        raise ValueError("vegetation flags without a valid camera or sun probe")
    if np.any((before != after) & ~sun):
        raise ValueError("sun visibility changed outside the tested vegetation")

    old, new = classify_distance(packed, game), classify_distance(filtered, game)
    if np.any((old != new) & active & ~tested):
        raise ValueError("camera hit changed outside the tested vegetation")
    return {
        "checks": 1,
        "active": np.count_nonzero(active),
        "tested": np.count_nonzero(tested),
        "guarded": np.count_nonzero(flags & 128),
        "packed_match": np.count_nonzero(tested & (old == 0)),
        "native_match": np.count_nonzero(tested & (new == 0)),
        "packed_near": np.count_nonzero(tested & (old < 0)),
        "native_near": np.count_nonzero(tested & (new < 0)),
        "packed_far_or_miss": np.count_nonzero(tested & (old > 0)),
        "native_far_or_miss": np.count_nonzero(tested & (new > 0)),
        "gained": np.count_nonzero(tested & (old != 0) & (new == 0)),
        "lost": np.count_nonzero(tested & (old == 0) & (new != 0)),
        "sun_probes": np.count_nonzero(probe),
        "sun_tested": np.count_nonzero(sun),
        "sun_guarded": np.count_nonzero(flags & 32768),
        "sun_new_blocker": np.count_nonzero(after & ~before),
        "sun_now_clear": np.count_nonzero(before & ~after),
        "wind_hits": np.count_nonzero(wind),
        "wind_match": np.count_nonzero((wind != 0) & (new == 0)),
        "wind_sun_hits": np.count_nonzero(wind_sun),
    }


def paired_counts(before, after):
    """Same fixed camera across two runs. A grass candidate may disappear when a different mesh is used."""
    if before.shape != after.shape:
        raise ValueError("paired check sizes differ")
    native_counts(before)
    native_counts(after)
    a, b = before[..., 1], after[..., 1]
    stable = (a > 1) & (b > 1) & (abs(a - b) <= 0.001 * a)
    either = ((before[..., 3].view("<u4") | after[..., 3].view("<u4")) & 31) != 0
    use = stable & either
    left = classify_distance(before[..., 2][use], a[use])
    right = classify_distance(after[..., 2][use], b[use])
    return {
        "checks": 1,
        "stable": np.count_nonzero(stable),
        "tested": len(left),
        "before_match": np.count_nonzero(left == 0),
        "after_match": np.count_nonzero(right == 0),
        "before_near": np.count_nonzero(left < 0),
        "after_near": np.count_nonzero(right < 0),
        "gained": np.count_nonzero((left != 0) & (right == 0)),
        "lost": np.count_nonzero((left == 0) & (right != 0)),
    }


def summarize(folder, first, last, box, records=None, *, native=False, against=None):
    if first < 1 or last < first:
        raise ValueError("expected an inclusive range of positive check numbers")
    if against is not None and against[1] < 1:
        raise ValueError("expected a positive paired check number")
    shape = None
    rows = []
    previous = None
    for index in range(first, last + 1):
        prefix = "leaf" if native or against is not None else "check"
        data = read_check(folder / f"{prefix}_{index}.bin")
        if shape is not None and shape != data.shape:
            raise ValueError("check size changed during sequence")
        shape = data.shape
        h, w, _ = shape
        left, top, right, bottom = box or (0, 0, w, h)
        if not (0 <= left < right <= w and 0 <= top < bottom <= h):
            raise ValueError(f"invalid sample box {box} for {w} by {h}")
        current = data[top:bottom, left:right]
        if against is not None:
            other, start = against
            paired = read_check(other / f"leaf_{start + index - first}.bin")
            if paired.shape != shape:
                raise ValueError("paired check sizes differ")
            rows.append(paired_counts(current, paired[top:bottom, left:right]))
            continue
        if native:
            rows.append(native_counts(current))
            continue
        row = counts(current, records)
        if previous is not None:
            row.update(transitions(previous, current))
            row.update(depth_steps(previous, current))
        previous = current
        rows.append(row)
    return {key: sum(row.get(key, 0) for row in rows) for key in rows[-1]}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("first", type=int)
    parser.add_argument("last", type=int)
    parser.add_argument("--box", type=int, nargs=4, metavar=("LEFT", "TOP", "RIGHT", "BOTTOM"))
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--records", action="store_true", help="group hits by scene record, largest disagreement first")
    mode.add_argument("--native", action="store_true", help="compare paired leaf dumps made with CheckVegetation=1")
    mode.add_argument(
        "--against",
        nargs=2,
        metavar=("FOLDER", "FIRST"),
        help="compare native distances with the same fixed camera in another CheckVegetation run",
    )
    args = parser.parse_args()
    against = (Path(args.against[0]), int(args.against[1])) if args.against else None
    records: dict[int, Counter[str]] = {}
    totals = summarize(
        args.folder,
        args.first,
        args.last,
        args.box,
        records if args.records else None,
        native=args.native,
        against=against,
    )
    if args.native or against is not None:
        for key, value in totals.items():
            print(f"{key:22} {value:10d}")
        n = totals["tested"]
        if n and against is not None:
            for name in ("match", "near"):
                print(f"{name:22} {totals['before_' + name] / n:.2%} -> {totals['after_' + name] / n:.2%}")
        elif n:
            print(
                f"Depth within 1%   packed {totals['packed_match'] / n:.2%}   native {totals['native_match'] / n:.2%}"
            )
        else:
            print("No native camera samples in the selected checks.")
        return
    for key, value in totals.items():
        base = "masked" if key in ("masked_match", "masked_cast") else "samples"
        if key in ("pairs", "ray_flip", "game_flip", "together", "opposite"):
            base = "pairs"
        if key in ("surface_pairs", "ray_step", "game_step", "step_together", "step_opposite"):
            base = "surface_pairs"
        n = totals[base]
        share = f"{100 * value / n:.2f}% of {base}" if n else f"no {base}"
        print(f"{key:15} {value:9d}  {share}")
    if args.records:
        print("Hit records (the object behind a missing leaf can be the far hit)")
        print("  record kind      near       far  ray_only     match")
        keys = ("near", "far", "ray_only", "match")
        for code, row in sorted(records.items(), key=lambda item: (-sum(item[1][k] for k in keys[:3]), item[0])):
            record = str(code // 8) if code >= 2 else "-"
            print(f"{record:>8} {code % 8:4}", *(f"{row[k]:9}" for k in keys))


if __name__ == "__main__":
    main()
