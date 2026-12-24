"""Where the picture flickers at one spot, with each mod switched off in turn: noise_session.py OUT_DIR [--frames N]

Start it with the game in front, the party and the camera still, and hands off the controls. It records the screen in
HDR (ffmpeg ddagrab, 16-bit float scRGB, each new frame at most once) for each state, A/B/A:
  all on, then each switch off and all on again: Vegetation and Hair Fix (F8), its soft edges (F6), NPC Motion's
  fix (F7), its DLSS jitter phases (F5), its DLSS pre-exposure (F4) and the ray tracing's sun shadows (Delete,
  FF7RebirthRayTracing's SunShadowsKey: off, the game's own shadows) (Shader Injector on Delete was the first
  switch until it was removed from the game on 2026-11-08)
letting each state settle --settle seconds first. A switched-off mod is always switched back on. Then, per state:
  - <state>-frame.png: the first frame in SDR (white 203 nits, extended Reinhard to 1000 nits, sRGB), full size;
  - <state>-mean.png: the mean of the frames, same mapping;
  - <state>-flicker.png: per-pixel temporal standard deviation of PQ-encoded luminance, white = flickers
    (0.04 PQ, about a tenth of the way from black to white in nits' perceptual steps);
  - <state>-std.npy: that deviation as float16, for crops and comparisons;
  - <state>-sparkles.png: where sparkles came and went (white = in 3 or more frames): a sparkle is a pixel brighter
    than 4x and 2 nits over the picture with every bright detail smaller than 7 x 7 pixels taken out (a grey opening),
    in a frame where it is one but not in half the state's frames (those are fixed highlights: lamps, the HUD); the
    sparkle pixels and specks a frame are printed per state and, for a switch, against its neighbouring states with
    the A/A floor (fireflies on hair, 2026-12-06);
and for each switch, <n>-<switch>-share.png: the flicker that goes away with it off (white = that switch's flicker;
the lower of the two neighbouring all-on states minus the off state), and <n>-<switch>-removes.png the reverse. The
A/A floor (how much two all-on states differ) is printed with it: a share near the floor is no share. The raw frames
stay in OUT_DIR (about 1 GB a state) for full-size crops; delete them afterwards. Keys must match the installed inis
(CLAUDE.md "Keys already taken").
--toggle NAME=VK compares something a key switches ON instead (states 'base' and 'NAME-on'), e.g. --toggle rr=0x7C
--rounds 2 for NPC Motion's DLSS Ray Reconstruction against the game's DLSS (RayReconstructionKey=124, F13).
The ray tracing's flicker A/B (its docs/plan.md, stage 2): --only raytracing --rounds 2 (all on, the game's shadows,
all on, the game's shadows, all on: the three all-on states give the A/A floor); its AO's (stage 3): --only ao; its
ambient light's (stage 5, which its ini starts with the game's: F2 switches ours ON): --toggle gi=0x71 --rounds 2,
then its tools/shadow_ab.py RUN_DIR --ours gi-on --theirs base.
--crop X,Y,W,H records only that region of the screen (ddagrab's own crop; W and H rounded down to 120 pixels, the
tiles'), so a state can have a hundred frames or more: --crop 600,480,1320,720 --frames 120 for the bar's group by
the plants (FF7RebirthRayTracing's session 97). The region is kept in OUT_DIR's crop.json for --analyse-only.
--on N and --back N press a toggle's key N times to switch it on and back, for a key that cycles more than two states:
the ray tracing's ProbesTestKey (F16 in its test sessions' ini) cycles five (since its lamps build 4, 2026-11-22): the
default, the probes' build 7 rules, DDGI's sampling, the share behind shown, and the lamps left out of the probes' rays
(with ProbesLamps=1). So --toggle ddgi=0x7F --on 2 --back 3 --rounds 2 compares the default (base) with DDGI's
(ddgi-on), and --toggle nolamps=0x7F --on 4 --back 1 --settle 16 --rounds 2 the lamps' bounce in the probes (base)
with none (nolamps-on). Leaving or entering the lamps-out state restarts the probes' change of light (640 frames, about
13 s at the 48 fps of a lamp-lit bar), noisier while it lasts: --settle 16 records after it (session 44, 2026-11-23,
settled 3 s, recorded inside it and its two all-on states differed more than the lamps did).
"""

import argparse
import glob
import json
import os
import subprocess
import sys
import time

import shared_python  # noqa: F401

# isort: split
import numpy as np
from PIL import Image
from scipy.ndimage import grey_opening, label

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from perf_session import NO_MONITOR, game_in_front, game_running, monitor_on, tap

FFMPEG = glob.glob(
    os.path.join(
        os.environ["LOCALAPPDATA"],
        "Microsoft",
        "WinGet",
        "Packages",
        "Gyan.FFmpeg.Essentials_*",
        "ffmpeg-*-essentials_build",
        "bin",
        "ffmpeg.exe",
    )
)
W, H = 3840, 2160
FRAME_BYTES = W * H * 8
FLICKER_WHITE = 0.04  # PQ deviation drawn white
TILE = 120  # the flicker's tiles, pixels
# A sparkle: brighter than SPARKLE_RATIO x and SPARKLE_NITS over the picture opened by SPARKLE_SIZE (its bright details
# smaller than that square taken out); fixed if one in at least SPARKLE_FIXED of the state's frames.
SPARKLE_RATIO, SPARKLE_NITS, SPARKLE_SIZE, SPARKLE_FIXED = 4.0, 2.0, 7, 0.5
# name, label, virtual key, extended key (for the scan code)
SWITCHES = [
    ("vegetation", "Vegetation and Hair Fix", 0x77, False),  # F8
    ("softedges", "soft edges", 0x75, False),  # F6
    ("npcmotion", "NPC Motion fix", 0x76, False),  # F7
    ("jitter", "DLSS jitter phases", 0x74, False),  # F5
    ("preexposure", "DLSS pre-exposure", 0x73, False),  # F4
    # Delete: FF7RebirthRayTracing's SunShadowsKey (perf_session.py's switch 6); off = the game's shadows
    ("raytracing", "ray tracing's sun shadows", 0x2E, True),
    # Insert: FF7RebirthRayTracing's RtAoKey (perf_session.py's switch 7, since 2026-11-20); off = the game's AO
    ("ao", "ray tracing's AO", 0x2D, True),
]


def record(path, frames, timeout=60, crop=None):
    """Records the next `frames` new frames of the main display (no duplicates) as raw rgbaf16le; `crop` (x, y, w, h)
    only that region."""
    region = f":offset_x={crop[0]}:offset_y={crop[1]}:video_size={crop[2]}x{crop[3]}" if crop else ""
    cmd = [
        FFMPEG[0],
        "-hide_banner",
        "-loglevel",
        "error",
        "-y",
        "-f",
        "lavfi",
        "-i",
        "ddagrab=output_idx=0:framerate=240:output_fmt=16bit:dup_frames=0:draw_mouse=0" + region,
        "-vf",
        "hwdownload,format=rgbaf16le",
        "-frames:v",
        str(frames),
        "-fps_mode",
        "passthrough",
        "-f",
        "rawvideo",
        path,
    ]
    # Windows takes the display's pictures away for a moment when a window comes up or the mode changes (887a0026).
    for left in (2, 1, 0):
        start = time.time()
        try:
            subprocess.run(cmd, check=True, timeout=timeout)
            break
        except subprocess.CalledProcessError:
            if not left:
                raise
            time.sleep(1)
    return time.time() - start


def pq(nits):
    """SMPTE ST 2084 encoding of luminance in nits: a perceptual scale (0..1)."""
    y = np.clip(nits / 10000.0, 0.0, 1.0)
    m1, m2, c1, c2, c3 = 0.1593017578125, 78.84375, 0.8359375, 18.8515625, 18.6875
    yp = np.power(y, m1)
    return np.power((c1 + c2 * yp) / (1.0 + c3 * yp), m2)


def to_sdr(rgb_scrgb):
    """scRGB (1.0 = 80 nits) to an SDR sRGB image: white 203 nits, extended Reinhard to 1000 nits."""
    nits = np.maximum(rgb_scrgb, 0.0) * 80.0
    x = nits / 203.0
    white = 1000.0 / 203.0
    mapped = np.clip(x * (1.0 + x / (white * white)) / (1.0 + x), 0.0, 1.0)
    srgb = np.where(mapped <= 0.0031308, 12.92 * mapped, 1.055 * np.power(mapped, 1 / 2.4) - 0.055)
    return (np.clip(srgb, 0, 1) * 255 + 0.5).astype(np.uint8)


def gray(values, white):
    return Image.fromarray((np.clip(values / white, 0, 1) * 255 + 0.5).astype(np.uint8))


def frames_of(raw_path, size=(W, H)):
    w, h = size
    frame_bytes = w * h * 8
    n = os.path.getsize(raw_path) // frame_bytes
    with open(raw_path, "rb") as f:
        for _ in range(n):
            yield np.frombuffer(f.read(frame_bytes), np.float16).reshape(h, w, 4)[..., :3].astype(np.float32)


def sparkles_of(nits):
    """A frame's sparkle candidates (bool): over SPARKLE_RATIO x and SPARKLE_NITS above its grey opening."""
    opened = grey_opening(nits, size=(SPARKLE_SIZE, SPARKLE_SIZE))
    return (nits > SPARKLE_RATIO * opened) & (nits - opened > SPARKLE_NITS)


def analyse(raw_path, out_prefix, size=(W, H)):
    w, h = size
    mean_rgb = np.zeros((h, w, 3), np.float64)
    mean_pq = np.zeros((h, w), np.float64)
    m2 = np.zeros((h, w), np.float64)
    candidates = []
    n = 0
    for frame in frames_of(raw_path, size):
        if n == 0:
            Image.fromarray(to_sdr(frame)).save(out_prefix + "-frame.png")
        mean_rgb += frame
        nits = (0.2126 * frame[..., 0] + 0.7152 * frame[..., 1] + 0.0722 * frame[..., 2]) * 80.0
        candidates.append(np.packbits(sparkles_of(nits)))
        v = pq(nits)
        n += 1
        delta = v - mean_pq
        mean_pq += delta / n
        m2 += delta * (v - mean_pq)
    mean_rgb /= max(n, 1)
    std = np.sqrt(m2 / max(n - 1, 1)).astype(np.float32)
    Image.fromarray(to_sdr(mean_rgb.astype(np.float32))).save(out_prefix + "-mean.png")
    gray(std, FLICKER_WHITE).save(out_prefix + "-flicker.png")
    np.save(out_prefix + "-std.npy", std.astype(np.float16))
    # Sparkles: the candidates that are not fixed (one in at least SPARKLE_FIXED of the frames).
    masks = [np.unpackbits(c, count=w * h).reshape(h, w).astype(bool) for c in candidates]
    times = np.sum(masks, axis=0) if masks else np.zeros((h, w))
    fixed = times >= max(2, SPARKLE_FIXED * n)
    pixels, specks = 0, 0
    for m in masks:
        m &= ~fixed
        pixels += int(m.sum())
        specks += label(m)[1]
    seen = np.sum(masks, axis=0) if masks else np.zeros((h, w))
    gray(seen.astype(np.float32), 3.0).save(out_prefix + "-sparkles.png")
    tiles = std[: h // TILE * TILE, : w // TILE * TILE].reshape(h // TILE, TILE, w // TILE, TILE).mean(axis=(1, 3))
    order = np.argsort(tiles.ravel())[::-1][:6]
    worst = [
        {"x": int(c * TILE), "y": int(r * TILE), "mean": float(tiles[r, c])}
        for r, c in zip(*np.unravel_index(order, tiles.shape))
    ]
    return {
        "frames": n,
        "median": float(np.median(std)),
        "mean": float(std.mean()),
        "p99": float(np.percentile(std, 99)),
        "worst_tiles_120px": worst,
        "sparkle_pixels": pixels / max(n, 1),
        "sparkle_specks": specks / max(n, 1),
        "fixed_highlight_pixels": int(fixed.sum()),
    }


def main():  # noqa: C901
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("out_dir")
    parser.add_argument("--frames", type=int, default=16, help="frames per state (default 16)")
    parser.add_argument("--settle", type=float, default=3.0, help="seconds after a switch (default 3)")
    parser.add_argument("--only", default="", help="comma-separated switches, e.g. vegetation,jitter (default all)")
    parser.add_argument(
        "--toggle",
        action="append",
        default=[],
        metavar="NAME=VK[:ext]",
        help="instead of the mods' switches, a key that switches something ON, e.g. rr=0x7C (NPC "
        "Motion's Ray Reconstruction on F13); the states are then 'base' and '<NAME>-on'",
    )
    parser.add_argument("--rounds", type=int, default=1, help="times through the switches (default 1)")
    parser.add_argument(
        "--on",
        type=int,
        default=1,
        help="presses of a --toggle key that switch it on (default 1; more for a key that cycles)",
    )
    parser.add_argument(
        "--back",
        type=int,
        default=1,
        help="presses of a --toggle key that switch it back (default 1; 2 for a three-state cycle)",
    )
    parser.add_argument(
        "--crop",
        default="",
        metavar="X,Y,W,H",
        help="record only this region of the screen (W and H rounded down to 120 pixels)",
    )
    parser.add_argument("--analyse-only", action="store_true", help="analyse the raw frames already in OUT_DIR")
    parser.add_argument("--capture-only", action="store_true", help="record, then leave the analysis for later")
    args = parser.parse_args()
    if not FFMPEG:
        sys.exit("ffmpeg not found (winget Gyan.FFmpeg.Essentials)")
    if args.toggle:
        switches = []
        for toggle in args.toggle:
            name, _, key = toggle.partition("=")
            switches.append((name, name, int(key.removesuffix(":ext"), 0), key.endswith(":ext")))
        base, suffix = "base", "-on"
        on, back = max(1, args.on), max(1, args.back)
    else:
        switches = [s for s in SWITCHES if not args.only or s[0] in args.only.split(",")]
        base, suffix = "all-on", "-off"
        on, back = 1, 1
    switches = switches * args.rounds
    os.makedirs(args.out_dir, exist_ok=True)
    crop_file = os.path.join(args.out_dir, "crop.json")
    crop = None
    if args.crop:
        x, y, cw, ch = (int(v) for v in args.crop.split(","))
        crop = (x, y, cw // TILE * TILE, ch // TILE * TILE)
        if crop[2] == 0 or crop[3] == 0 or x < 0 or y < 0 or x + crop[2] > W or y + crop[3] > H:
            sys.exit(f"--crop {args.crop}: not a region of the {W}x{H} screen of at least {TILE} x {TILE} pixels")
        if not args.analyse_only:
            with open(crop_file, "w") as f:
                json.dump(crop, f)
    if args.analyse_only and crop is None and os.path.exists(crop_file):
        with open(crop_file) as f:
            crop = tuple(json.load(f))
    size = (crop[2], crop[3]) if crop else (W, H)
    tiles_across, tiles_down = size[0] // TILE, size[1] // TILE

    states = []
    if args.analyse_only:
        for raw in sorted(glob.glob(os.path.join(args.out_dir, "*.raw"))):
            states.append({"name": os.path.basename(raw)[3:-4], "raw": raw})
        base = "base" if any(s["name"] == "base" for s in states) else "all-on"
    else:
        if not game_running():
            sys.exit("the game is not running")
        if not monitor_on():
            sys.exit(NO_MONITOR + ": nothing done")
        print("Waiting for the game to be in front...", flush=True)
        while not game_in_front():
            time.sleep(0.25)
        print("Starting in 3 s; hands off the controls and the camera for about a minute.", flush=True)
        time.sleep(3.0)
        off = None
        presses_left = 0

        def capture(name):
            time.sleep(args.settle)
            if not game_in_front():
                raise RuntimeError("the game left the front")
            path = os.path.join(args.out_dir, f"{len(states):02d}-{name}.raw")
            seconds = record(path, args.frames, max(60, 2 * args.frames), crop)
            states.append({"name": name, "raw": path, "seconds": seconds})
            print(f"  {name:18s} {args.frames} frames in {seconds:.2f} s", flush=True)

        try:
            capture(base)
            for key, switch_label, vk, extended in switches:
                for press in range(on):  # a key that cycles: its presses to the state compared
                    if press > 0:
                        time.sleep(0.5)
                    if not tap(vk, extended, 0):
                        if press > 0:  # partway round the cycle: the rest of it brings the key back to the start
                            off = (key, switch_label, vk, extended)
                            presses_left = on + back - press
                        raise RuntimeError("the game left the front")
                off = (key, switch_label, vk, extended)
                presses_left = back
                capture(f"{key}{suffix}")
                while presses_left > 0:
                    if not tap(vk, extended, 600):
                        raise RuntimeError(f"could not switch {switch_label} back")
                    presses_left -= 1
                    if presses_left > 0:
                        time.sleep(0.5)
                off = None
                capture(base)
        finally:
            if off is not None:
                while presses_left > 0 and tap(off[2], off[3], 600):
                    presses_left -= 1
                    time.sleep(0.5)
                if presses_left == 0:
                    print(f"{off[1]} switched back")
                else:
                    print(f"WARNING: {off[1]} is still switched; press its key {presses_left} more time(s) in the game")
        print("Done; the game can be played again.", flush=True)
        if args.capture_only:
            return
        print("Analysing...", flush=True)

    for i, s in enumerate(states):
        s.update(analyse(s["raw"], os.path.join(args.out_dir, f"{i:02d}-{s['name']}"), size))
        print(
            f"  {s['name']:18s} frames {s['frames']:3d}  median {s['median']:.4f}  mean {s['mean']:.4f}  "
            f"p99 {s['p99']:.4f}  sparkles a frame {s['sparkle_pixels']:.1f} px in {s['sparkle_specks']:.1f} specks",
            flush=True,
        )

    def std_of(i):
        return np.load(os.path.join(args.out_dir, f"{i:02d}-{states[i]['name']}-std.npy")).astype(np.float32)

    def tiles_of(a):
        a = a[: tiles_down * TILE, : tiles_across * TILE]
        return a.reshape(tiles_down, TILE, tiles_across, TILE).mean(axis=(1, 3))

    def share_of(i, neighbours):
        """Flicker present in both neighbouring states but not in state i, and the reverse."""
        on = [std_of(j) for j in neighbours]
        mine = std_of(i)
        return np.clip(np.minimum.reduce(on) - mine, 0, None), np.clip(mine - np.maximum.reduce(on), 0, None)

    # A/A floor: the same estimator with an all-on state in the middle (its all-on neighbours two states away), so a
    # switch's share can be told from the scatter of the measurement itself, tile by tile.
    ons = [i for i, s in enumerate(states) if s["name"] == base]
    floor_tiles, floor_means = [], []
    for a, k, b in zip(ons, ons[1:], ons[2:]):
        adds, removes = share_of(k, (a, b))
        floor_tiles.append(np.maximum(tiles_of(adds), tiles_of(removes)))
        floor_means.append(float(max(adds.mean(), removes.mean())))
        if len(floor_tiles) == 1:
            gray(adds, FLICKER_WHITE).save(os.path.join(args.out_dir, "aa-share.png"))
    floor_tile = np.max(floor_tiles, axis=0) if floor_tiles else np.zeros((tiles_down, tiles_across))
    floor = max(floor_means) if floor_means else float("nan")
    print(f"A/A floor (an all-on state treated as a switch): mean {floor:.5f}, largest tile {floor_tile.max():.5f}")
    # The sparkles' A/A floor: how far an all-on state's count is from the mean of its all-on neighbours.
    base_sparkles = [states[i]["sparkle_pixels"] for i in ons]
    sparkle_floor = [
        abs(base_sparkles[k] - 0.5 * (base_sparkles[k - 1] + base_sparkles[k + 1]))
        for k in range(1, len(base_sparkles) - 1)
    ]
    if base_sparkles:
        print(
            f"Sparkles in the {base} states: "
            + ", ".join(f"{v:.1f}" for v in base_sparkles)
            + " px a frame"
            + (f"; A/A floor {max(sparkle_floor):.1f}" if sparkle_floor else "")
        )
    for i, s in enumerate(states):
        if s["name"] == base:
            continue
        neighbours = [j for j in (i - 1, i + 1) if 0 <= j < len(states) and states[j]["name"] == base]
        adds, removes = share_of(i, neighbours)
        switch = s["name"].rsplit("-", 1)[0]
        gray(adds, FLICKER_WHITE).save(os.path.join(args.out_dir, f"{i:02d}-{switch}-share.png"))
        gray(removes, FLICKER_WHITE).save(os.path.join(args.out_dir, f"{i:02d}-{switch}-removes.png"))
        s["adds_mean"], s["removes_mean"] = float(adds.mean()), float(removes.mean())
        over = tiles_of(adds) - floor_tile
        order = np.argsort(over.ravel())[::-1][:4]
        s["adds_tiles_120px"] = [
            {"x": int(c * (W // 32)), "y": int(r * (H // 18)), "over_floor": float(over[r, c])}
            for r, c in zip(*np.unravel_index(order, over.shape))
        ]
        tiles_over = int((over > 0).sum())
        around = [states[j]["sparkle_pixels"] for j in neighbours]
        print(
            f"  {s['name']:18s} flicker only in the {base} states {s['adds_mean']:.5f}, only in this one "
            f"{s['removes_mean']:.5f} (floor {floor:.5f}); tiles above the floor: {tiles_over} of "
            f"{tiles_down * tiles_across}, most at "
            + ", ".join(f"({t['x']},{t['y']}) +{t['over_floor']:.4f}" for t in s["adds_tiles_120px"][:3])
            + f"; sparkles a frame {s['sparkle_pixels']:.1f} px against "
            + " and ".join(f"{v:.1f}" for v in around)
            + f" in the {base} states beside it"
        )
    summary = {"floor": floor, "floor_means": floor_means, "crop": crop, "states": states}
    with open(os.path.join(args.out_dir, "states.json"), "w") as f:
        json.dump(summary, f, indent=1)


if __name__ == "__main__":
    main()
