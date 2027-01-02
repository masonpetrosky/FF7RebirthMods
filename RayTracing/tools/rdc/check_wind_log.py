"""Cross-check the Costa wind diagnostics against the captured base pass."""

import argparse
import math
import re
from collections import Counter, defaultdict
from itertools import groupby
from pathlib import Path

import numpy as np
from foliage_offsets import dispatch

VIEWS = re.compile(r"Wind views a5196a80fd778f3e at present (\d+) element (\d+) stable (\d+)")
PROBE = re.compile(r"Wind probe at present (\d+) indexed (\d+) sampled (\d+) invalid (\d+) max milli-cm (\d+)")
CAMERA = re.compile(r"Camera at (-?\d+ -?\d+ -?\d+, heading -?[\d.]+, pitch -?\d+\.\d+)")
CACHE = re.compile(
    r"Wind cache at present (\d+) state (\d+) sums ([0-9a-f]+) ([0-9a-f]+) ([0-9a-f]+) triangles (pending|\d+ \d+)"
)
MAP = re.compile(
    r"Wind map at present (\d+) via (.+?) triangles (\d+) checks "
    r"([0-9a-f]+) ([0-9a-f]+) ([0-9a-f]+) ([0-9a-f]+) (verified|rejected)"
)
WALL_CHECKS = (0x73100871, 0xADF275F1, 0x7E2C7C80, 0x87CF80CA)
POSE = re.compile(r"Wind pose recorded at present (\d+) generation (\d+) region (\d+)\.")
COMPLETED = re.compile(r"Wind completed region (\d+) generation (\d+) builds (\d+) refits (\d+)\.")
TIMES = re.compile(r"GPU time of our work: ([\d.]+) ms a present .*?scenes at the light draws ([\d.]+),")
PRESENT = re.compile(r"the slowest present ([\d.]+) ms, the mean ([\d.]+)\)")
PLACED = re.compile(r"The environment in the scenes: the last read back held (\d+) of the (\d+) control points")
# Keep in sync with kSceneRegions in capture_internal.hpp. Older captures used two.
SCENE_REGIONS = 3


def check_refits(log, *, regions=SCENE_REGIONS):
    """Check completed batches, independent of command lists that were merely recorded."""
    rows = COMPLETED.findall(log)
    if not rows or len(rows) != log.count("Wind completed region "):
        raise ValueError("missing or malformed wind completions")
    previous = {}
    seen = set()
    for row in rows:
        region, generation, builds, refits = map(int, row)
        old_generation, old_builds, old_refits = previous.get(region, (0, 0, 0))
        if region >= regions or not generation or not builds or not 0 <= refits - old_refits <= 60:
            raise ValueError(f"inconsistent completion {row}")
        if builds == old_builds:
            if generation != old_generation or refits == old_refits or (refits != 1 and refits % 60):
                raise ValueError(f"refit without a corresponding build or invalid count {row}")
            seen.add(region)
        elif builds != old_builds + 1 or (not old_builds and refits):
            raise ValueError(f"missing full build {row}")
        previous[region] = generation, builds, refits
    if seen != set(range(regions)):
        raise ValueError(f"expected completed updates of all {regions} scene regions, got {sorted(seen)}")
    for region, (_, builds, refits) in sorted(previous.items()):
        print(f"Region {region}, {builds} full builds, at least {refits} refits of four poses")


def stationary(log):
    """Keep consecutive fixed-camera windows outside the wall film, with settling margins."""
    before, start, rest = log.partition("Frame capture started:")
    _, done, after = rest.partition("Capture done:")
    if not start or not done or "Frame capture started:" in rest:
        raise ValueError("expected exactly one complete wall film")
    for section in (before, after):
        windows = []
        for window in section.split("Frame spikes: ")[1:]:
            camera, gpu = CAMERA.search(window), TIMES.search(window)
            present, placed = PRESENT.search(window), PLACED.search(window)
            if camera and gpu and present and placed:
                times = [float(x) for x in (gpu[2], gpu[1], present[2], present[1])]
                windows.append((camera[1], times, int(placed[1]), int(placed[2])))
            else:
                windows.append((None, [], 0, 0))
        for camera, run in groupby(windows, key=lambda w: w[0]):
            rows = list(run)[2:-1]
            if camera and len(rows) >= 4:
                if any(kept != wanted or not wanted for _, _, kept, wanted in rows):
                    raise ValueError(f"incomplete environment at {camera}")
                yield camera, np.array([r[1] for r in rows]), [r[2] for r in rows]


def scene_times(log):
    samples = list(stationary(log))
    if not samples:
        raise ValueError("no complete stationary lighting windows")
    print("Milliseconds per window, scene / total GPU work from the add-on / mean present / slowest present")
    for camera, times, counts in samples:
        print(f"{camera}, {len(times)} windows, {min(counts)} to {max(counts)} placements")
        print(f"  median {np.median(times, axis=0).round(3)}, p95 {np.percentile(times, 95, axis=0).round(3)}")


def mix(x):
    x = x.copy()
    x ^= x >> 16
    x *= np.uint32(0x7FEB352D)
    x ^= x >> 15
    x *= np.uint32(0x846CA68B)
    return x ^ (x >> 16)


def corner_sums(parts):
    """Keep winding and mesh boundaries, allow a different order of meshlets."""
    result = []
    for part in parts:
        a, b, c = part.reshape(-1, 3).astype("<u4").T
        h = mix(mix(mix(a) ^ b) ^ c)
        result.extend((int(h.sum(dtype=np.uint32)), int(np.bitwise_xor.reduce(h))))
    return tuple(result)


def check_map(log, *, pose=False, regions=SCENE_REGIONS):
    reports = MAP.findall(log)
    if not reports or len(reports) != log.count("Wind map at present "):
        raise ValueError("missing or malformed wind map reports")
    for frame, source, count, a, b, c, d, verdict in reports:
        sums = tuple(int(v, 16) for v in (a, b, c, d))
        if int(count) != 59935 or sums != WALL_CHECKS or verdict != "verified":
            raise ValueError(f"unverified wind map at present {frame} via {source}")
        print(f"Verified {count} triangles at present {frame} via {source}")
    retained = re.findall(r"Wind clip retained at present (\d+)", log)
    if len(retained) != 1 or not any(frame == retained[0] and state == "2" for frame, state, *_ in CACHE.findall(log)):
        raise ValueError("expected one confirmed publication of the wind clip")
    if pose:
        rows = [tuple(map(int, row)) for row in POSE.findall(log)]
        if len(rows) < 2 or len(rows) != log.count("Wind pose recorded at present "):
            raise ValueError("expected repeated pose recordings")
        ready = max(int(retained[0]), min(int(report[0]) for report in reports))
        previous = -1
        for frame, _, region in rows:
            if frame < ready or frame <= previous or region >= regions:
                raise ValueError(f"inconsistent wind pose at present {frame}")
            previous = frame
        print(
            f"{len(rows)} pose reports from present {rows[0][0]} to {previous}, "
            f"{len({row[1] for row in rows})} reported generations"
        )


def cache_data(read, uints):
    """The six bytes of XYZ per sample padded to eight, then the two index runs."""
    a = np.frombuffer(read("DeformContextASRVs", 2), "<u4", count=12 * 10257 * 4, offset=1578624)
    xyz = a.reshape(-1, 4)[:, :2].copy()
    xyz[:, 1] &= 65535
    ids = uints("DeformContextIndicesSRVs", 2, 1).ravel()
    return xyz.ravel(), np.concatenate((ids[93731:142833], ids[177560:182942]))


def cache_sums(folder):
    """Match the checksums of the two compacted arrays in wind_probe.hlsl."""
    _, read, uints, *_ = dispatch(folder)

    xyz, both = cache_data(read, uints)
    r = mix(xyz ^ mix(np.arange(xyz.size, dtype=np.uint32)))
    s = mix(both ^ mix(np.arange(both.size, dtype=np.uint32)))
    return (
        int(r.sum(dtype=np.uint32)),
        int(s.sum(dtype=np.uint32)),
        int(np.bitwise_xor.reduce(r) ^ np.bitwise_xor.reduce(s)),
    )


def check_cache(log, expected):
    states = Counter()
    verified = []
    rejected = Counter()
    for frame, state, a, b, c, triangles in CACHE.findall(log):
        states[state] += 1
        sums = tuple(int(value, 16) for value in (a, b, c))
        if state == "2" and sums == expected:
            verified.append(int(frame))
        elif state == "1" and sums != expected:
            rejected[sums] += 1
        elif state != "0" or any(sums):
            raise ValueError(f"unexpected cache status at present {frame}, triangles {triangles}")
    print(f"Skipped {states['0']}, rejected {states['1']}, verified {states['2']}")
    for sums, count in rejected.most_common(3):
        print(f"{count} rejections with sums", *(f"{s:08x}" for s in sums))
    if not verified:
        raise ValueError("no complete wall palm cache observed")
    print(f"Verified from present {min(verified)} to {max(verified)}")


def holds(log):
    """Log windows carry the last rounded camera, so discard the first window after a change."""
    windows = []
    for line in log.splitlines():
        if match := CAMERA.search(line):
            windows.append((match[1], []))
        if windows and (match := PROBE.search(line)):
            windows[-1][1].append((int(match[3]), int(match[5])))
    for camera, run in groupby(windows, key=lambda pair: pair[0]):
        settled = list(run)[1:]
        if len(settled) < 2:
            continue
        samples = [row for _, rows in settled for row in rows]
        if not samples:
            print(f"{camera}, {len(settled)} windows without probe reports")
            continue
        counts, peaks = zip(*samples, strict=True)
        print(
            f"{camera}, {len(settled)} windows, {len(samples)} rows, {min(counts)} to {max(counts)} sampled, "
            f"{len(set(peaks))} peaks from {min(peaks) / 1000:.3f} to {max(peaks) / 1000:.3f} cm"
        )


def peak_limit(folder):
    _, read, uints, *_ = dispatch(folder)
    info = uints("PrimitiveInfosSRVs", 2, 36)[3]
    start, size, frames, stride = map(int, info[[4, 5, 12, 13]])
    if (start, size, frames, stride) != (4454208, 548736, 12, 2858):
        raise ValueError("expected the Costa base pass palm animation")
    data = np.frombuffer(read("DeformContextASRVs", 2), "<f2", offset=start, count=size // 2)
    xyz = data.reshape(frames, stride, 8)[:, :, :3].astype(np.float64)
    # Linear interpolation and a saturated fade cannot increase the largest sample norm.
    return math.ceil(1000 * np.linalg.norm(xyz, axis=2).max()) + 1


def check(log, limit):
    views = VIEWS.findall(log)
    if not views or any(int(stable) != 7 for _, _, stable in views):
        raise ValueError("missing or unstable palm descriptors")
    peaks = defaultdict(set)
    presents = set()
    rows = 0
    for match in PROBE.finditer(log):
        frame, indexed, sampled, invalid, peak = map(int, match.groups())
        rows += 1
        if invalid or indexed != sampled or peak > limit or (not sampled and peak):
            raise ValueError(f"inconsistent or out-of-range result at present {frame}, {match.group()}")
        if sampled:
            peaks[sampled].add(peak)
            presents.add(frame)
    if not peaks:
        raise ValueError("no active samples on the route")
    count = max(peaks, key=lambda n: len(peaks[n]))
    high = max(max(values) for values in peaks.values())
    print(f"{len(views)} stable view reports, {rows} probe rows, {len(presents)} active presents")
    print(f"Peak {high / 1000:.3f} cm, bound {limit / 1000:.3f} cm")
    print(f"{len(peaks[count])} distinct peaks at {count} references")
    if len(presents) < 2 or len(peaks[count]) < 2:
        raise ValueError("no variation demonstrated at a repeated reference count")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path, help="base pass event 12588")
    parser.add_argument("log", type=Path, help="ReShade.log from one wind diagnostic session")
    parser.add_argument("--holds", action="store_true", help="summarize repeated logged camera positions")
    parser.add_argument(
        "--regions", type=int, choices=(2, 3), default=SCENE_REGIONS, help="expected scene regions (2 for older logs)"
    )
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--cache", action="store_true", help="check mode 7 staging instead of mode 5 samples")
    mode.add_argument("--map", action="store_true", help="check mode 8 clip retention and decoded indices")
    mode.add_argument("--pose", action="store_true", help="also require repeated pose recordings in modes 9 to 12")
    mode.add_argument("--refit", action="store_true", help="require completed mode 12 builds and refits")
    args = parser.parse_args()
    text = args.log.read_text(encoding="utf-8-sig", errors="replace")
    if args.cache or args.map or args.pose or args.refit:
        check_cache(text, cache_sums(args.folder))
        if not args.cache:
            check_map(text, pose=args.pose or args.refit, regions=args.regions)
        if args.refit:
            check_refits(text, regions=args.regions)
        if args.holds:
            scene_times(text)
    else:
        check(text, peak_limit(args.folder))
        if args.holds:
            holds(text)
