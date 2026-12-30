"""Where the game crashed inside one of our add-ons, from Windows' own record of it.

crash_offset.py [BUILD_DLL] [--days N] [--offset HEX ...]

Lists the Application Error events of the game (Windows' Application log) of the last N days (2), newest first: time,
faulting module, exception code, fault offset. An event whose module is BUILD_DLL's file (default
build\\Combined\\FF7RebirthMods.addon64) with the build's own link time stamp gets the function and source line of its
offset from the PDB beside the build (the inlined frames too); events of another build only their offset, as its code
lies elsewhere. --offset names offsets of the build directly.

0xc0000409 is a fast fail: abort() (std::terminate, an invalid C runtime parameter) or a stack cookie. The offset is
then inside the C runtime, and the caller is found by what runs at that moment: at the game's exit the destructors of
the add-on's globals (2026-12-09: a std::thread still attached, every exit since 2026-12-04). game.py close reports
such an event when the game it closes leaves one.

Naming offsets needs the analysis Python (Documents\\Tools\\Python\\analysis: capstone, through cpu_symbols.py); the
list alone does not.
"""

import argparse
import os
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
GAME = "ff7rebirth_.exe"
BUILD = os.path.join(ROOT, "build", "Combined", "FF7RebirthMods.addon64")

EVENTS = r"""
Get-WinEvent -FilterHashtable @{LogName='Application'; ProviderName='Application Error'; StartTime=(Get-Date).AddSeconds(-SECONDS)} -ErrorAction SilentlyContinue |
  Where-Object { $_.Message -match 'GAME' } | ForEach-Object {
    $m = $_.Message
    $module = if ($m -match 'Faulting module name: ([^,]+), version: [^,]+, time stamp: (\S+)') { $Matches[1] + ' ' + $Matches[2] } else { '? ?' }
    $code = if ($m -match 'Exception code: (\S+)') { $Matches[1] } else { '?' }
    $offset = if ($m -match 'Fault offset: (\S+)') { $Matches[1] } else { '?' }
    '{0:yyyy-MM-dd HH:mm:ss} {1} {2} {3}' -f $_.TimeCreated, $module, $code, $offset
  }
"""


def events(seconds):
    """The game's Application Error events of the last `seconds`, newest first: (day, time, module, stamp, code, offset)."""
    script = EVENTS.replace("SECONDS", repr(float(seconds))).replace("GAME", GAME.replace(".", r"\."))
    out = subprocess.run(["powershell", "-NoProfile", "-Command", script], capture_output=True, text=True).stdout
    return [tuple(line.split()) for line in out.splitlines() if len(line.split()) == 6]


def link_stamp(path):
    data = open(path, "rb").read(4096)
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    return struct.unpack_from("<I", data, pe + 8)[0]


class Namer:
    """Names a build's offsets from its PDB; `usable` is False (and `why` says so) without the analysis Python."""

    def __init__(self, build):
        self.build = build
        self.name = os.path.basename(build).lower()
        self.usable = False
        self.why = ""
        try:
            self.stamp = link_stamp(build)
            sys.path.insert(0, os.path.join(ROOT, "tools"))
            from cpu_tools.cpu_symbols import Symbols, sections

            _, image_size = sections(build)
            self.symbols = Symbols(build, image_size)
            self.usable = True
        except (ImportError, OSError, SystemExit) as error:
            self.stamp = 0
            self.why = str(error)

    def where(self, rva):
        function, chain = self.symbols.where(rva)
        if not chain:
            return function
        return "; ".join(f"{name} ({line})" for name, line in chain)

    def of(self, event):
        """What to say of an event's offset: its function, '(another build)', or '' for another module."""
        _, _, module, stamp, _, offset = event
        if module.lower() != self.name:
            return ""
        try:
            same = self.usable and int(stamp, 16) == self.stamp
            return self.where(int(offset, 16)) if same else "(another build, or no symbols)"
        except ValueError:
            return ""


def describe(event, namer=None):
    day, time, module, _, code, offset = event
    where = namer.of(event) if namer is not None else ""
    return f"{day} {time} {module} {code} +{offset[2:].lstrip('0') or '0'}" + (f"  {where}" if where else "")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("build_dll", nargs="?", default=BUILD)
    parser.add_argument("--days", type=float, default=2.0)
    parser.add_argument("--offset", action="append", default=[], help="an offset of the build to name (hex)")
    args = parser.parse_args()
    namer = Namer(args.build_dll)
    if not namer.usable:
        print(f"offsets not named: {namer.why}")
    for text in args.offset:
        rva = int(text, 16)
        print(f"+0x{rva:x}: {namer.where(rva) if namer.usable else '?'}")
    if args.offset:
        return
    print(f"{args.build_dll}: link time stamp 0x{namer.stamp:08x}")
    for event in events(args.days * 86400):
        print(describe(event, namer))


if __name__ == "__main__":
    main()
