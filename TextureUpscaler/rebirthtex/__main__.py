"""Command line: python -m rebirthtex <setup|inventory|build> ..."""

from __future__ import annotations

import argparse
import csv
import re
import sys
import time
from collections import deque
from pathlib import Path

from .cityhash import ue_hash
from .game import package_path_from_file


def inventory_rows(filename: str):
    with open(filename, encoding="utf-8", newline="") as source:
        for row in csv.DictReader(source):
            if not row["error"] and row["path"].endswith(".uasset"):
                yield row


def selected_sizes(rows, wanted: set[int] | None = None) -> dict[str, int]:
    # Matches the package identity used by the game and the IoStore writer.
    seen = {}
    sizes = {}
    for row in rows:
        path = package_path_from_file(row["path"])
        key = ue_hash(path)
        if wanted is not None and key not in wanted:
            continue
        width, height = int(row["width"]), int(row["height"])
        metadata = (path, width, height, row.get("format"), row.get("export"))
        if seen.setdefault(key, metadata) != metadata:
            raise ValueError(f"Conflicting inventory rows for {path} and {seen[key][0]}")
        sizes[path] = max(width, height)
    return sizes


def select(inventory_csv: str, pattern: str, min_size: int, max_size: int, suffix: str) -> list[str]:
    regex = re.compile(pattern)
    sizes = selected_sizes(
        r
        for r in inventory_rows(inventory_csv)
        if regex.search(r["path"])
        and min_size <= max(int(r["width"]), int(r["height"])) <= max_size
        and r["path"].endswith(suffix + ".uasset")
        and r["format"] in ("PF_DXT1", "PF_BC7")
    )
    # Smallest first so an interrupted run covers the textures that gain most.
    return sorted(sizes, key=lambda path: (sizes[path], path))


def select_list(list_csv: str, inventory_csv: str) -> tuple[list[str], dict[str, int]]:
    """A per-texture selection: CSV with columns texture (package path) and factor (2 or 4)."""
    selected = {}
    with open(list_csv, encoding="utf-8", newline="") as source:
        for row in csv.DictReader(source):
            path, factor = row["texture"], row["factor"]
            if factor is None or factor.strip() not in ("2", "4"):
                raise ValueError(f"Expected factor 2 or 4 for {path}, got {factor!r}")
            entry = (path, int(factor))
            if selected.setdefault(ue_hash(path), entry) != entry:
                raise ValueError(f"Conflicting texture list entries for {path}")
    factors = dict(selected.values())
    sizes = selected_sizes(inventory_rows(inventory_csv), set(selected))
    return sorted(factors, key=lambda p: (sizes.get(p, 0), p)), factors


def cmd_build(args: argparse.Namespace) -> None:
    from .pack_name import validate_pack_name

    validate_pack_name(args.mod_name)
    from .game import Game

    if args.list:
        packages, factors = select_list(args.list, args.inventory)
    else:
        packages = select(args.inventory, args.match, args.min_size, args.max_size, args.suffix)
        factors = {}
    if args.exclude:
        with open(args.exclude, encoding="utf-8") as source:
            lines = (line.split("#", 1)[0].strip() for line in source)
            excluded = {ue_hash(line) for line in lines if line}
        count = len(packages)
        packages = [path for path in packages if ue_hash(path) not in excluded]
        print(f"{count - len(packages)} textures excluded by {args.exclude}", flush=True)
    print(f"{len(packages)} textures selected", flush=True)
    from .pipeline import Pipeline, write_mod

    game = Game(args.paks)
    pipe = Pipeline(
        game,
        args.model,
        Path(args.work),
        cached_only=args.cached_only,
        color_fix=not args.no_color_fix,
        fallback_cache=args.fallback_cache,
        probe=args.probe,
    )
    done, counts, start = [], {}, time.time()
    # ETA comes from recent upscale times: cached items replay instantly after a resume, and textures
    # are processed smallest first, so an overall average would badly underestimate what is left.
    recent: deque[float] = deque(maxlen=50)
    for i, path in enumerate(packages, 1):
        try:
            result, r = pipe.process(path, factors.get(path, 2))
        except Exception as exc:
            print(f"[{i}/{len(packages)}] FAILED {path}: {exc}", flush=True)
            counts["failed"] = counts.get("failed", 0) + 1
            continue
        key = result.status.split(":")[0]
        counts[key] = counts.get(key, 0) + 1
        if r is not None:
            done.append(path)
        if result.status == "upscaled":
            recent.append(result.seconds)
        per_item = sum(recent) / len(recent) if recent else (time.time() - start) / i
        eta = per_item * (len(packages) - i) / 3600
        print(f"[{i}/{len(packages)}] {result.status:9s} {result.seconds:5.1f}s eta {eta:4.1f}h {path}", flush=True)
    if counts.get("failed"):
        raise SystemExit(f"Texture failures: {counts['failed']}. No container written. Retry with the same cache.")
    if not done:
        raise SystemExit("No textures to pack. Existing output left unchanged.")
    print(f"processed in {(time.time() - start) / 60:.1f} min: {counts}; writing container...", flush=True)
    # Results are re-created from the on-disk cache so they never all sit in memory at once.
    utoc = write_mod(
        Path(args.out), args.mod_name, ((path, pipe.process(path, factors.get(path, 2))[1]) for path in done)
    )
    print(f"wrote {len(done)} textures to {utoc}")


def main(argv: list[str]) -> None:
    parser = argparse.ArgumentParser(prog="rebirthtex")
    sub = parser.add_subparsers(dest="command", required=True)
    sub.add_parser("setup", help="set up texconv, repak, PresentMon and the upscaling model")
    inv = sub.add_parser("inventory", help="list every texture in the game")
    inv.add_argument("paks")
    inv.add_argument("csv")
    build = sub.add_parser("build", help="upscale textures and write a ~mods container")
    build.add_argument("--paks", required=True)
    build.add_argument("--inventory", required=True)
    build.add_argument("--model", required=True)
    build.add_argument("--match", default=".", help="regex on the package file path")
    build.add_argument("--suffix", default="_C", help="texture name suffix, e.g. _C for color maps")
    build.add_argument("--min-size", type=int, default=256)
    build.add_argument("--max-size", type=int, default=1024)
    build.add_argument("--work", default="work")
    build.add_argument("--out", default="out")
    build.add_argument("--mod-name", default="FF7RebirthTextureUpscaler_P")
    build.add_argument("--cached-only", action="store_true", help="only pack textures that are already upscaled")
    build.add_argument("--exclude", help="file of package paths (one per line, # comments) to keep at original size")
    build.add_argument(
        "--no-color-fix",
        action="store_true",
        help="keep the model's colours (default: match each texture's local colours to the original)",
    )
    build.add_argument("--fallback-cache", help="cache folder whose results to reuse when these settings have none")
    build.add_argument(
        "--list",
        help="CSV (texture, factor) of package paths to upscale by 2x or 4x; replaces "
        "--match/--suffix/--min-size/--max-size (see tools/texel_density.py)",
    )
    build.add_argument(
        "--probe",
        action="store_true",
        help="replace every added top mip with a black/white checkerboard, to check in game that it is displayed",
    )
    args = parser.parse_args(argv)
    if args.command == "setup":
        from .setup_deps import main as setup_main

        setup_main()
    elif args.command == "inventory":
        from .inventory import main as inventory_main

        inventory_main(args.paks, args.csv)
    else:
        cmd_build(args)


if __name__ == "__main__":
    main(sys.argv[1:])
