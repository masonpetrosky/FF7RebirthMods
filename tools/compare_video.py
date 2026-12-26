"""Comparison videos and pictures out of tools/compare_film.py's films (shared analysis Python).

tools/compare_video.py video SCRIPT.json OUT.mp4 [--height 2160] [--only N] [--fast]
tools/compare_video.py still OUT.jpg FILMS SCENE MODE[,MODE...] SECOND [--box X0,Y0,X1,Y1] [--columns N] [--width W]
tools/compare_video.py offsets FILMS SCENE MODE,MODE

video   each shot of SCRIPT: the same seconds of two films on either side of a line that moves across the picture,
        each side named with its mode and the frame rate it ran at just then (PresentMon's presents of the film,
        over the last second). The films are lined up by what is in the picture, second by second.
          {"films": "captures/compare", "shots": [{"scene": "flight", "left": "original", "right": "pt", "from": 40,
           "seconds": 12, "line": [[0, 0.5], [3, 0.5], [6, 0.2], [9, 0.8], [12, 0.5]]}, {"card": ["line", ...],
           "seconds": 4}]}
        `from` counts in the left film, `line` is the line's place (0 to 1) at those seconds of the shot. A card is
        lines of text, or with "table": rows of columns.
still   the same moment (a second of the first mode's film) in each mode, side by side and named, for a gallery.
offsets how far the films lie apart, second by second, and how sure that is.

Decoding and encoding 4K takes the GPU: a video waits while the game runs, whoever started it.
"""

import argparse
import json
import subprocess
import sys
import time
from functools import lru_cache
from pathlib import Path

import shared_python  # noqa: F401

# isort: split
import cv2
import numpy as np
from PIL import Image, ImageDraw, ImageFont

sys.path.insert(0, str(Path(__file__).resolve().parent))
import compare_film
import noise_session
import perf_session

W, H, RATE = 3840, 2160, compare_film.RATE
SMALL = 192, 108
REACH = 20  # seconds two films may lie apart
NAMES = {
    "original": "Original game",
    "game": "Game's lighting, our other fixes on",
    "default": "Ray-traced shadows and AO",
    "rt": "Ray tracing, all effects",
    "pt": "Path tracing",
    "rt-quality": "Ray tracing, all effects, Quality",
    "pt-quality": "Path tracing, Quality",
}


def font(size, bold=False):
    return ImageFont.truetype(f"C:/Windows/Fonts/{'seguisb' if bold else 'segoeui'}.ttf", size)


@lru_cache(4)  # (some 0.4 GB a chapter's film, 0.75 a flight's)
def outlines(folder):
    """Each picture of a film, small, by its edges alone (the light differs, the things in the picture do not)."""
    decode = [noise_session.FFMPEG[0], "-loglevel", "error", "-hwaccel", "cuda", "-i", str(folder / "film.mkv")]
    decode += ["-vf", f"scale={SMALL[0]}:{SMALL[1]}:flags=area,format=gray", "-f", "rawvideo", "-"]
    raw = subprocess.run(decode, stdout=subprocess.PIPE, check=True).stdout
    pictures = np.frombuffer(raw, np.uint8).reshape(-1, SMALL[1], SMALL[0])
    edges = np.empty((len(pictures), SMALL[0] * SMALL[1]), np.float32)
    for edge, picture in zip(edges, pictures, strict=True):
        p = np.sqrt(picture.astype(np.float32))
        detail = cv2.GaussianBlur(np.abs(p - cv2.GaussianBlur(p, (0, 0), 2)), (0, 0), 1.5)
        detail /= cv2.GaussianBlur(detail, (0, 0), 12) + 0.1
        detail -= detail.mean()
        edge[:] = (detail / (np.linalg.norm(detail) + 1e-6)).ravel()
    return edges


def offset(first, second, at, seconds=1.0):
    """How many pictures later the second film shows what the first shows from `at` on, and how alike they are then."""
    a, b = outlines(first), outlines(second)
    here = np.arange(int(at * RATE), min(int((at + seconds) * RATE), len(a)), 5)
    alike = a[here] @ b.T
    best = (-1.0, 0)
    for shift in range(-REACH * RATE, REACH * RATE + 1):
        there = here + shift
        if there[0] >= 0 and there[-1] < len(b):
            best = max(best, (float(alike[np.arange(len(here)), there].mean()), shift))
    return best[1], best[0]


class Film:
    """A film's pictures from a second on, whole, as BGR."""

    def __init__(self, folder, frame):
        start = max(frame - 0.4, 0) / RATE  # (the file's times are whole milliseconds, some just below a picture's)
        decode = [noise_session.FFMPEG[0], "-loglevel", "error", "-hwaccel", "cuda", "-ss", f"{start:.4f}"]
        decode += ["-i", str(folder / "film.mkv"), "-pix_fmt", "bgr24", "-f", "rawvideo", "-"]
        self.pipe = subprocess.Popen(decode, stdout=subprocess.PIPE, bufsize=W * H * 3)
        assert self.pipe.stdout is not None
        self.pictures = self.pipe.stdout
        self.last = None

    def read(self):
        """The next picture; past the end the last one again."""
        raw = self.pictures.read(W * H * 3)
        if len(raw) == W * H * 3:
            self.last = np.frombuffer(raw, np.uint8).reshape(H, W, 3)
        if self.last is None:
            raise EOFError("no picture there in the film")
        return self.last

    def close(self):
        self.pipe.kill()
        self.pipe.wait()


def rates(folder):
    """The frame rate over the last second, at each picture of a film."""
    at = compare_film.presents_of(folder)[0]
    ticks = compare_film.times_of(folder)[0]
    return np.searchsorted(at, ticks) - np.searchsorted(at, ticks - 1)


@lru_cache(64)
def plate(name, rate):
    """A name on a dark plate, the frame rate under it, as BGR."""
    big, small = font(60, True), font(48)
    lines = [(name, big), *([(f"{rate} fps", small)] if rate else [])]
    width = int(max(f.getlength(text) for text, f in lines)) + 72
    image = Image.new("RGB", (width, 40 + 74 * len(lines)), (14, 14, 14))
    draw = ImageDraw.Draw(image)
    for i, (text, f) in enumerate(lines):
        draw.text((36, 14 + 74 * i), text, (245, 245, 245), f)
    return np.array(image)[..., ::-1]


def put(picture, sign, right, limit):
    """A plate in a top corner, no wider than its side of the line."""
    h, w = sign.shape[:2]
    if right:
        x = max(W - w, limit)
        picture[:h, x:] = sign[:, w - (W - x) :] if W - x < w else sign
    else:
        shown = min(w, limit)
        picture[:h, :shown] = sign[:, :shown]


def shot(films, one, preview):
    left, right = films / f"{one['scene']}_{one['left']}", films / f"{one['scene']}_{one['right']}"
    first, count = round(one["from"] * RATE), round(one["seconds"] * RATE)
    shift, alike = offset(left, right, one["from"], one["seconds"])
    parts = [offset(left, right, one["from"] + s)[0] for s in range(int(one["seconds"]))]
    print(f"{one['scene']} {one['left']}|{one['right']}: {shift:+d} pictures, alike {alike:.2f}, by second {parts}")
    a, b = Film(left, first), Film(right, first + shift)
    fps_a, fps_b = rates(left), rates(right)
    seconds, places = zip(*one["line"], strict=True)
    names = NAMES[one["left"]], NAMES[one["right"]]
    try:
        for i in range(count):
            line = int(np.interp(i / RATE, seconds, places) * W) & ~1
            whole_a, whole_b = a.read(), b.read()
            if i % preview:
                continue
            picture = whole_b.copy()
            picture[:, :line] = whole_a[:, :line]
            ten = i - i % 20  # the numbers change three times a second, to be read
            put(picture, plate(names[1], int(fps_b[min(first + shift + ten, len(fps_b) - 1)])), True, line)
            put(picture, plate(names[0], int(fps_a[min(first + ten, len(fps_a) - 1)])), False, line)
            if 0 < line < W:
                picture[:, max(line - 3, 0) : line + 3] = 235
            yield picture
    finally:
        a.close()
        b.close()


def card(one):
    """Lines of text (the first large), then a table's rows, the numbers in line."""
    image = Image.new("RGB", (W, H), (16, 16, 18))
    draw = ImageDraw.Draw(image)
    rows, lines = one.get("table", []), one["card"]
    heights = [190 if i == 0 else 92 for i in range(len(lines))]
    y = (H - sum(heights) - 112 * len(rows)) // 2
    left = 560
    for i, (text, h) in enumerate(zip(lines, heights, strict=True)):
        if i == one.get("above", len(lines)):
            y = table(draw, rows, left, y)
        draw.text((left, y), text, (245, 245, 245) if i == 0 else (205, 205, 205), font(112 if i == 0 else 58, i == 0))
        y += h
    if one.get("above", len(lines)) >= len(lines):
        table(draw, rows, left, y)
    return np.array(image)[..., ::-1]


def table(draw, rows, left, y):
    for i, row in enumerate(rows):
        f = font(66, i == 0)
        for x, text in zip((0, 1750, 2350), row, strict=False):
            at = left + x + (0 if x == 0 else 330 - f.getlength(text))
            draw.text((at, y + 14), text, (245, 245, 245), f)
        draw.line((left, y + 110, left + 2700, y + 110), (90, 90, 90), 2)
        y += 112
    return y + 40


def let_the_game_have_it():
    """Wait while the game runs."""
    if perf_session.game_running():
        print("the game runs: waiting for it to close", flush=True)
        while perf_session.game_running():
            time.sleep(5)
        print("going on", flush=True)


def video(args):
    script = json.loads(args.script.read_text(encoding="utf-8"))
    films = compare_film.ROOT / script["films"]
    height, preview = args.height, 6 if args.fast else 1
    encode = [noise_session.FFMPEG[0], "-loglevel", "error", "-y", "-f", "rawvideo", "-pix_fmt", "bgr24"]
    encode += ["-s", f"{W}x{H}", "-r", str(RATE // preview), "-i", "-"]
    encode += ["-vf", f"scale=-2:{height}:flags=lanczos:out_color_matrix=bt709:out_range=tv,format=yuv420p"]
    encode += ["-c:v", "h264_nvenc", "-preset", "p7", "-tune", "hq", "-rc", "vbr", "-cq", str(args.cq), "-b:v", "0"]
    encode += ["-maxrate", "90M", "-bufsize", "180M", "-colorspace", "bt709", "-color_primaries", "bt709"]
    encode += ["-color_trc", "bt709", "-movflags", "+faststart", str(args.out)]
    encoder = subprocess.Popen(encode, stdin=subprocess.PIPE)
    assert encoder.stdin is not None
    for n, one in enumerate(script["shots"]):
        if args.only is not None and n != args.only:
            continue
        if "card" in one:
            still = card(one).tobytes()
            for _ in range(round(one["seconds"] * RATE) // preview):
                encoder.stdin.write(still)
        else:
            for i, picture in enumerate(shot(films, one, preview)):
                if i % 30 == 0:
                    let_the_game_have_it()
                encoder.stdin.write(picture.tobytes())
    encoder.stdin.close()
    return encoder.wait() == 0


def still(args):
    modes = args.modes.split(",")
    folders = [args.films / f"{args.scene}_{mode}" for mode in modes]
    x0, y0, x1, y1 = args.box
    pictures = []
    for mode, folder in zip(modes, folders, strict=True):
        shift = 0 if folder == folders[0] else offset(folders[0], folder, args.second - 0.25, 0.5)[0]
        film = Film(folder, round(args.second * RATE) + shift)
        picture = film.read()[y0:y1, x0:x1].copy()
        film.close()
        sign = plate(NAMES[mode], 0)
        scale = (x1 - x0) / args.width
        sign = cv2.resize(sign, None, fx=scale * 0.62, fy=scale * 0.62, interpolation=cv2.INTER_AREA)
        picture[: sign.shape[0], : sign.shape[1]] = sign
        height = round((y1 - y0) / scale)
        pictures.append(cv2.resize(picture, (args.width, height), interpolation=cv2.INTER_AREA))
    columns = args.columns or len(pictures)
    gap = 8
    rows = -(-len(pictures) // columns)
    h, w = pictures[0].shape[:2]
    sheet = np.full((rows * h + (rows - 1) * gap, columns * w + (columns - 1) * gap, 3), 235, np.uint8)
    for i, picture in enumerate(pictures):
        y, x = i // columns * (h + gap), i % columns * (w + gap)
        sheet[y : y + h, x : x + w] = picture
    return cv2.imwrite(str(args.out), sheet, [cv2.IMWRITE_JPEG_QUALITY, 93])


def offsets(args):
    first, second = (args.films / f"{args.scene}_{mode}" for mode in args.modes.split(","))
    for s in range(0, len(outlines(first)) // RATE - 1, 2):
        shift, alike = offset(first, second, s)
        print(f"{s:3d} s: {shift:+4d} pictures, alike {alike:.2f}")
    return True


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    one = commands.add_parser("video")
    one.add_argument("script", type=Path)
    one.add_argument("out", type=Path)
    one.add_argument("--height", type=int, default=2160)
    one.add_argument("--cq", type=int, default=21)
    one.add_argument("--only", type=int)
    one.add_argument("--fast", action="store_true")
    one = commands.add_parser("still")
    one.add_argument("out", type=Path)
    one.add_argument("films", type=Path)
    one.add_argument("scene")
    one.add_argument("modes")
    one.add_argument("second", type=float)
    one.add_argument("--box", type=lambda text: tuple(int(v) for v in text.split(",")), default=(0, 0, W, H))
    one.add_argument("--columns", type=int)
    one.add_argument("--width", type=int, default=1920)
    one = commands.add_parser("offsets")
    one.add_argument("films", type=Path)
    one.add_argument("scene")
    one.add_argument("modes")
    args = parser.parse_args()
    return 0 if {"video": video, "still": still, "offsets": offsets}[args.command](args) else 1


if __name__ == "__main__":
    sys.exit(main())
