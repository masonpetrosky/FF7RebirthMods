"""Permanent offline Path Tracing + DLSS-RR verification suite (zero external dependencies).

Runs `RayTracing/build/rr_verify.exe` across indoor (8760, 9367) and outdoor (8775, 7739) captures,
converts exposure-matched ACES+sRGB PPM outputs to PNG (pure Python zlib), and enforces quality gates:
  - Character metal (Cloud's sword / armor) brightness & metallic contrast
  - Firefly count across 4K DLSS-RR outputs
  - 64x64 glossy-floor & static-surface temporal pulsing
  - Character metal & skin temporal smoothness
"""
import argparse
import glob
import os
import struct
import subprocess
import sys
import zlib


def ppm_to_png(ppm_path, png_path):
    with open(ppm_path, "rb") as f:
        magic = f.readline().strip()
        assert magic == b"P6", f"expected P6 PPM, got {magic!r}"
        line = f.readline()
        while line.startswith(b"#"):
            line = f.readline()
        w, h = map(int, line.split())
        maxv = int(f.readline().strip())
        assert maxv == 255
        raw = f.read(w * h * 3)

    stride = w * 3
    rows = bytearray()
    for y in range(h):
        rows.append(0)
        rows.extend(raw[y * stride:(y + 1) * stride])

    def chunk(tag, data):
        crc = zlib.crc32(tag + data) & 0xFFFFFFFF
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", crc)

    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(bytes(rows), 6)) + chunk(b"IEND", b"")
    with open(png_path, "wb") as f:
        f.write(png)


def run_scene(verify_exe, repo, root, label, vanilla, hybrid, pt, gbuffer_b, chars, out_dir):
    out_pfx = os.path.join(out_dir, label)
    cmd = [
        verify_exe,
        "--label", label,
        "--vanilla", vanilla,
        "--hybrid", hybrid,
        "--pt", pt,
        "--gbuffer-b", gbuffer_b,
        "--characters", chars,
        "--frames", "16,32",
        "--out-prefix", out_pfx,
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    print(res.stdout, end="")
    if res.stderr:
        print(res.stderr, end="", file=sys.stderr)
    if res.returncode != 0:
        print(f"[ERROR] rr_verify failed for {label} (rc={res.returncode})")
        return False
    for ppm in sorted(glob.glob(out_pfx + "_*.ppm")):
        png = ppm[:-4] + ".png"
        ppm_to_png(ppm, png)
        os.remove(ppm)
    return True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dir", required=True, help="Directory holding generated rr_verify frame folders and rr_out/")
    parser.add_argument("--png-dir", default=None, help="Directory to write comparison PNGs (defaults to <dir>/pngs)")
    parser.add_argument("--scenes", default="8760,8760_move,9367,8775,7739", help="Comma-separated scenes to verify")
    args = parser.parse_args()

    repo = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    verify_exe = os.path.join(repo, "RayTracing", "build", "rr_verify.exe")
    if not os.path.exists(verify_exe):
        print(f"Missing {verify_exe}; run RayTracing/build.ps1 first.", file=sys.stderr)
        sys.exit(2)

    out_dir = args.png_dir or os.path.join(args.dir, "pngs")
    os.makedirs(out_dir, exist_ok=True)
    rr_out = os.path.join(args.dir, "rr_out")
    cap = os.path.join(repo, "RayTracing", "captures")

    configs = {
        "8760": (
            os.path.join(cap, "upscaler_f8760", "36949_8848.bin"),
            os.path.join(rr_out, "8760_hybrid"),
            os.path.join(rr_out, "8760_pt"),
            os.path.join(cap, "composite_f8760", "eid_36165", "tex3045_s0_m0.bin"),
            os.path.join(args.dir, "8760_pt", "characters.bin"),
        ),
        "8760_move": (
            os.path.join(cap, "upscaler_f8760", "36949_8848.bin"),
            os.path.join(rr_out, "8760_hybrid"),
            os.path.join(rr_out, "8760_pt_move"),
            os.path.join(cap, "composite_f8760", "eid_36165", "tex3045_s0_m0.bin"),
            os.path.join(args.dir, "8760_pt_move", "characters.bin"),
        ),
        "9367": (
            os.path.join(cap, "upscaler_f9367", "24748_2354.bin"),
            os.path.join(rr_out, "9367_hybrid"),
            os.path.join(rr_out, "9367_pt"),
            os.path.join(cap, "composite_f9367", "eid_24334", "tex2298_s0_m0.bin"),
            os.path.join(args.dir, "9367_pt", "characters.bin"),
        ),
        "8775": (
            os.path.join(cap, "composite_f8775", "eid_14568", "tex2374_s0_m0.bin"),
            os.path.join(rr_out, "8775_hybrid"),
            os.path.join(rr_out, "8775_pt"),
            os.path.join(cap, "composite_f8775", "eid_14568", "tex2320_s0_m0.bin"),
            os.path.join(args.dir, "8775_pt", "characters.bin"),
        ),
        "7739": (
            os.path.join(cap, "composite_f7739", "eid_23865", "tex2361_s0_m0.bin"),
            os.path.join(rr_out, "7739_hybrid"),
            os.path.join(rr_out, "7739_pt"),
            os.path.join(cap, "composite_f7739", "eid_23865", "tex2307_s0_m0.bin"),
            os.path.join(args.dir, "7739_pt", "characters.bin"),
        ),
    }

    ok = True
    for name in [s.strip() for s in args.scenes.split(",") if s.strip()]:
        if name not in configs:
            print(f"Unknown scene: {name}", file=sys.stderr)
            ok = False
            continue
        vanilla, hyb, pt, gbb, chars = configs[name]
        if not os.path.exists(pt + "_f032.r11"):
            print(f"[SKIP] {name}: missing {pt}_f032.r11")
            continue
        ok = run_scene(verify_exe, repo, args.dir, name, vanilla, hyb, pt, gbb, chars, out_dir) and ok

    print(f"\nComparison PNGs written to: {out_dir}")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
