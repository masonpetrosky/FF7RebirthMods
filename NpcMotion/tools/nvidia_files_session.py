"""One driven session on other NVIDIA files than the installed ones, which go back afterwards (shared analysis Python):

    nvidia_files_session.py FILES OUT [--addon FILE] -- game --save build/test_saves/kalm_inn.sav --minutes 10 ...

FILES: a folder with Streamline's and DLSS's files (the bin/x64 of NVIDIA's Streamline SDK, or a backup of the game's).
Each one the game has under Engine/Plugins (StreamlineSubset, and nvngx_dlss.dll in DLSSSubset too) is swapped in.
--addon: a build of ours for the session. What follows -- goes to tools/drive.py open OUT; send it steps meanwhile.
Run from the repository root with the game closed. After a kill: tools/route_ab.py OUT's parent --restore.
--with FILE: another add-on beside ours for the session (FF7RebirthShownFrames.addon64, for fg_hud.py).
--device FILE: the game's own graphics options for the session, a ff7rebirthdevice.sav kept from one in which they were
set in the menu (build/test_saves/fg_2x.device: Frame Generation at 2x). The player's goes back, byte for byte.
"""

import argparse
import hashlib
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import game
import route_ab

TOOLS = Path(route_ab.TOOLS)
FOLDERS = ("StreamlineSubset", "DLSSSubset")


def digests(root):
    """Everything a session could leave changed: the plugins' libraries and our add-on, by SHA-256."""
    files = [
        p for folder in FOLDERS for p in (root / "Engine/Plugins" / folder / "Binaries/ThirdParty/Win64").iterdir()
    ]
    files.append(root / route_ab.ADDON)
    return {str(p.relative_to(root)): hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(files)}


def main():
    given = sys.argv[1:]
    cut = given.index("--") if "--" in given else len(given)
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("files", type=Path)
    parser.add_argument("out", type=Path)
    parser.add_argument("--addon", type=Path)
    parser.add_argument("--device", type=Path)
    parser.add_argument("--with", dest="extra", type=Path, action="append", default=[])
    args = parser.parse_args(given[:cut])
    root = Path(route_ab.GAME_ROOT)
    if game.game_running():
        sys.exit("the game is running")
    if args.out.exists():
        sys.exit(f"{args.out} is there already")
    swaps = []
    for folder in FOLDERS:
        there = Path("Engine/Plugins") / folder / "Binaries/ThirdParty/Win64"
        for source in sorted(args.files.resolve().glob("*.dll")):
            if (root / there / source.name).is_file():
                swaps.append(("swap", str(there / source.name), str(source)))
    if not swaps:
        sys.exit(f"nothing in {args.files} is a file of the game's")
    if args.addon:
        swaps.append(("swap", route_ab.ADDON, str(args.addon.resolve())))
    for extra in args.extra:
        swaps.append(("put", str(Path(route_ab.ADDON).with_name(extra.name)), str(extra.resolve())))
    device = next(Path(p) for p in game.save_files() if Path(p).name == "ff7rebirthdevice.sav")
    options = device.read_bytes()
    before = digests(root)
    kept = args.out.parent / (args.out.name + "-files")
    kept.mkdir(parents=True)
    changes = route_ab.Changes(swaps, str(kept))
    try:
        if args.device:
            (kept / device.name).write_bytes(options)  # (the copy to go back to, should this be killed)
            device.write_bytes(args.device.read_bytes())
        changes.apply()
        print(f"{len(swaps)} files swapped in", flush=True)
        code = subprocess.run(
            [sys.executable, str(TOOLS / "drive.py"), "open", str(args.out), *given[cut + 1 :]]
        ).returncode
    finally:
        if game.game_running():
            raise RuntimeError(f"the game still runs: close it, then tools/route_ab.py {args.out.parent} --restore")
        said = changes.undo()
        device.write_bytes(options)
        same = digests(root) == before and device.read_bytes() == options
        print("put back" if same else "NOT ALL PUT BACK", *said, flush=True)
    return code if same else 1


if __name__ == "__main__":
    sys.exit(main())
