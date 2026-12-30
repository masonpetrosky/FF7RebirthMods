"""Who a stuck process is waiting for: a dump of its threads, and their stacks read back from it.

hang_dump.py write PID [FOLDER]           a minidump of the process (build/hangs)
hang_dump.py read FILE.dmp [--all] [--frames 24] [--build DLL]

game.py close --force writes one before it ends a game that did not close in 60 s. The stacks are unwound with the
modules' own unwind data (the files where the dump says they are). Where that ends early, a line "scanned:" and then
every value further up the stack that points just past a call instruction, old return addresses among them. The
add-on's own frames get their function from the PDB beside the build (the analysis Python, as crash_offset.py), other
modules' the nearest exported name before them. A thread that stopped in an exception shows its code, and for an access
violation the address, above the frame it happened in: a game that "does not close" has often crashed while closing.
Without --all, threads that only wait inside Windows for work (no module but Windows' own on the stack) are counted, not
listed.
"""

import argparse
import bisect
import ctypes
import functools
import os
import struct
import sys
import time
from ctypes import wintypes

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
FOLDER = os.path.join(ROOT, "build", "hangs")
BUILD = os.path.join(ROOT, "build", "Combined", "FF7RebirthMods.addon64")

THREADS, MODULES, THREAD_NAMES = 3, 4, 24  # MINIDUMP_STREAM_TYPE
RSP, RIP = 4, 16  # their places in a CONTEXT from Rax on (0x78, eight bytes each)


def write(pid, folder=FOLDER):
    """Writes the process's threads, stacks and module list to a file and returns its path (None: Windows refused)."""
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    dbghelp = ctypes.WinDLL("dbghelp", use_last_error=True)
    kernel32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    kernel32.OpenProcess.restype = wintypes.HANDLE
    kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
    dbghelp.MiniDumpWriteDump.argtypes = [
        wintypes.HANDLE, wintypes.DWORD, wintypes.HANDLE, wintypes.DWORD, ctypes.c_void_p, ctypes.c_void_p,
        ctypes.c_void_p,
    ]  # fmt: skip
    import msvcrt

    os.makedirs(folder, exist_ok=True)
    path = os.path.join(folder, time.strftime("hang-%Y%m%d-%H%M%S.dmp"))
    process = kernel32.OpenProcess(0x0400 | 0x0010 | 0x0040, False, pid)  # query, read memory, duplicate handles
    if not process:
        return None
    try:
        with open(path, "wb") as f:
            # With handles, unloaded modules, the memory the stacks point to (what a crash was reading) and thread times
            kinds = 0x4 | 0x20 | 0x40 | 0x1000
            done = dbghelp.MiniDumpWriteDump(process, pid, msvcrt.get_osfhandle(f.fileno()), kinds, None, None, None)
    finally:
        kernel32.CloseHandle(process)
    if not done:
        os.remove(path)
        return None
    return path


class Module:
    def __init__(self, base, size, path):
        self.base, self.size, self.path, self.name = base, size, path, os.path.basename(path)
        self.windows = "\\windows\\" in path.lower()

    @functools.cached_property
    def sections(self):
        """[(rva, bytes, runs)] of the module's file, read when first asked."""
        try:
            data = open(self.path, "rb").read()
        except OSError:
            return []
        out = []
        pe = struct.unpack_from("<I", data, 0x3C)[0]
        count, optional = struct.unpack_from("<H", data, pe + 6)[0], struct.unpack_from("<H", data, pe + 20)[0]
        self.directories = [struct.unpack_from("<II", data, pe + 24 + 112 + 8 * i) for i in range(4)]
        for i in range(count):
            at = pe + 24 + optional + 40 * i
            _, rva, raw_size, raw = struct.unpack_from("<IIII", data, at + 8)
            out.append((rva, data[raw : raw + raw_size], bool(struct.unpack_from("<I", data, at + 36)[0] & 0x20000000)))
        return out

    @functools.cached_property
    def code(self):
        return [(rva, data) for rva, data, runs in self.sections if runs]

    def bytes_at(self, rva, size):
        for start, data, _ in self.sections:
            if start <= rva and rva + size <= start + len(data):
                return data[rva - start : rva - start + size]
        return None

    @functools.cached_property
    def functions(self):
        """The first bytes of its functions that touch the stack, and (first, end, unwind information) of each."""
        if not self.sections:
            return [], []
        table = self.bytes_at(*self.directories[3]) or b""
        rows = [row for row in struct.iter_unpack("<III", table[: len(table) // 12 * 12]) if row[0]]
        return [row[0] for row in rows], rows

    def function(self, rva):
        starts, rows = self.functions
        at = bisect.bisect_right(starts, rva) - 1
        return rows[at] if at >= 0 and rva < rows[at][1] else None

    @functools.cached_property
    def exports(self):
        """Its exported functions' first bytes and names, by address."""
        if not self.sections or not self.directories[0][0]:
            return [], []
        head = self.bytes_at(self.directories[0][0], 40)
        if head is None:
            return [], []
        functions, names, functions_at, names_at, ordinals_at = struct.unpack_from("<IIIII", head, 20)
        addresses = self.bytes_at(functions_at, 4 * functions)
        name_rvas, ordinals = self.bytes_at(names_at, 4 * names), self.bytes_at(ordinals_at, 2 * names)
        if addresses is None or name_rvas is None or ordinals is None:
            return [], []
        rows = []
        for i in range(names):
            name_at = struct.unpack_from("<I", name_rvas, 4 * i)[0]
            address = struct.unpack_from("<I", addresses, 4 * struct.unpack_from("<H", ordinals, 2 * i)[0])[0]
            for start, data, _ in self.sections:
                if start <= name_at < start + len(data):
                    end = data.index(b"\0", name_at - start)
                    rows.append((address, data[name_at - start : end].decode("ascii", "replace")))
        rows.sort()
        return [row[0] for row in rows], [row[1] for row in rows]

    def exported(self, rva):
        starts, names = self.exports
        at = bisect.bisect_right(starts, rva) - 1
        return f"{names[at]}+{rva - starts[at]:#x}" if at >= 0 and rva - starts[at] < 0x4000 else ""

    def returns_here(self, address):
        """Whether a call instruction ends at `address`."""
        rva = address - self.base
        for start, data in self.code:
            at = rva - start
            if 7 <= at <= len(data):
                if data[at - 5] == 0xE8:
                    return True
                return any(data[at - n] == 0xFF and (data[at - n + 1] >> 3) & 7 == 2 for n in (2, 3, 4, 6, 7))
        return False


def text(data, rva):
    size = struct.unpack_from("<I", data, rva)[0]
    return data[rva + 4 : rva + 4 + size].decode("utf-16-le", "replace")


def read(path):
    """A dump's modules and threads: ([Module], [(id, name, rip, rsp, stack base, stack bytes)])."""
    data = open(path, "rb").read()
    count, directory = struct.unpack_from("<II", data, 8)
    streams = {}
    for i in range(count):
        kind, size, rva = struct.unpack_from("<III", data, directory + 12 * i)
        streams[kind] = (rva, size)
    modules, names, threads = [], {}, []
    rva = streams[MODULES][0]
    for i in range(struct.unpack_from("<I", data, rva)[0]):
        base, size, _, _, name = struct.unpack_from("<QIIII", data, rva + 4 + 108 * i)
        modules.append(Module(base, size, text(data, name)))
    if THREAD_NAMES in streams:
        rva = streams[THREAD_NAMES][0]
        for i in range(struct.unpack_from("<I", data, rva)[0]):
            thread, name = struct.unpack_from("<IQ", data, rva + 4 + 12 * i)
            names[thread] = text(data, name)
    rva = streams[THREADS][0]
    for i in range(struct.unpack_from("<I", data, rva)[0]):
        at = rva + 4 + 48 * i
        thread = struct.unpack_from("<I", data, at)[0]
        base, size, stack, _, context = struct.unpack_from("<QIIII", data, at + 24)
        registers = struct.unpack_from("<17Q", data, context + 0x78)
        threads.append((thread, names.get(thread, ""), registers, base, data[stack : stack + size]))
    return modules, threads


def unwind(module, rva, registers, load):
    """The caller's registers from the function's unwind information (x64 exception handling), or None."""
    registers = list(registers)
    row = module.function(rva)
    into = None if row is None else rva - row[0]
    while row is not None:
        head = module.bytes_at(row[2], 4)
        if head is None:
            return None
        flags, prologue, count, frame = head[0] >> 3, head[1], head[2], head[3]
        codes = module.bytes_at(row[2] + 4, 2 * ((count + 1) & ~1) + 12) or b""
        base = registers[frame & 15] - 16 * (frame >> 4) if frame & 15 else registers[RSP]
        i = 0
        while i < count:
            at, op, info = codes[2 * i], codes[2 * i + 1] & 15, codes[2 * i + 1] >> 4
            word, *high = struct.unpack_from("<HH", codes, 2 * i + 2) if 2 * i + 6 <= len(codes) else (0, 0)
            far = word | high[0] << 16
            long = (op == 1 and info == 1) or op in (5, 7, 9)
            slots = 3 if long else 2 if op in (1, 4, 6, 8) else 1
            if into is None or into >= prologue or at <= into:
                if op == 0:
                    registers[info] = load(registers[RSP])
                    registers[RSP] += 8
                elif op == 1:
                    registers[RSP] += far if info else 8 * word
                elif op == 2:
                    registers[RSP] += 8 * info + 8
                elif op == 3:
                    registers[RSP] = base
                elif op in (4, 5):
                    registers[info] = load(base + (far if op == 5 else 8 * word))
                elif op == 10:
                    at = registers[RSP] + 8 * info
                    registers[RIP], registers[RSP] = load(at), load(at + 24)
                    return None if None in registers else registers
            if None in registers:
                return None
            i += slots
        row = struct.unpack_from("<III", codes, 2 * ((count + 1) & ~1)) if flags & 4 else None
        into = None  # the chained part: a whole prologue
    registers[RIP] = load(registers[RSP])
    registers[RSP] += 8
    return None if None in registers else registers


def exception(load, context):
    """What KiUserExceptionDispatcher was called for: the record behind the CONTEXT its frame starts with."""
    code = load(context + 0x4F0)
    if code is None:
        return ""
    code &= 0xFFFFFFFF
    kind, address = load(context + 0x4F0 + 0x20), load(context + 0x4F0 + 0x28)
    if code == 0xC0000005 and address is not None:
        return f"exception {code:#x}, {('reading', 'writing')[kind] if kind in (0, 1) else 'running'} {address:#x}"
    return f"exception {code:#x}"


def frames(modules, thread, most):
    """[(module or None, address or a line of text)] of a thread, the innermost first."""
    _, _, registers, base, stack = thread
    find = lambda a: next((m for m in modules if m.base <= a < m.base + m.size), None)  # noqa: E731

    def load(address):
        at = address - base
        return struct.unpack_from("<Q", stack, at)[0] if 0 <= at <= len(stack) - 8 else None

    out = [(find(registers[RIP]), registers[RIP])]
    called = False  # the address is where a call returns to, not where the thread was stopped
    while len(out) < most:
        module = out[-1][0]
        before = registers[RSP]
        if module is None or not module.sections:
            break
        # A return address can be the first byte past a function that ends in the call: look at the call.
        rva = registers[RIP] - module.base - called
        after = unwind(module, rva, registers, load)
        if after is None or after[RSP] <= before:
            break
        called = not module.exported(rva).startswith("KiUserExceptionDispatcher+")
        if not called:
            out.append((None, exception(load, before)))
        registers = after
        if registers[RIP] == 0:
            return out
        out.append((find(registers[RIP]), registers[RIP]))
    if len(out) >= most or registers[RSP] - base >= len(stack) - 64:
        return out
    out.append((None, "scanned:"))
    for at in range(max(0, registers[RSP] - base) & ~7, len(stack) - 7, 8):
        value = struct.unpack_from("<Q", stack, at)[0]
        module = find(value)
        if module is not None and module.returns_here(value):
            out.append((module, value))
            if len(out) >= most:
                break
    return out


RIG_FAULTS = (0xB5880C, 0xB58879)  # in the executable: the rigs' memory, freed at the exit


def rig_exit(stacks):
    """Find the pair of faults in docs/one-addon.md, even if other threads also faulted."""
    # The bad read address varies. Match each exception's instruction and both callers, on two threads.
    rig, cleanup = set(), set()
    for thread, stack in enumerate(stacks):
        for i, (module, line) in enumerate(stack):
            if module is not None or not isinstance(line, str):
                continue
            if line == "scanned:":
                break
            following = stack[i + 1 : i + 4]
            if len(following) != 3 or any(m is None or m.name.lower() != "ff7rebirth_.exe" for m, _ in following):
                continue
            sites = tuple(addr - m.base for m, addr in following)
            if (
                line.startswith("exception 0xc0000005, reading ")
                and sites[0] in RIG_FAULTS
                and sites[1:] == (0x924C9A, 0x923991)
            ):
                rig.add(thread)
            if line == "exception 0xc0000005, writing 0x40" and sites == (0x1070587, 0x27B1990, 0x8FB098):
                cleanup.add(thread)
    return any(a != b for a in rig for b in cleanup)


def rig_exit_in(path):
    """Best effort after a failed close. An unreadable dump must never hide the original error."""
    if not path or not os.path.isfile(path):
        return False
    try:
        modules, threads = read(path)
        return rig_exit(frames(modules, thread, 20) for thread in threads)
    except (OSError, ValueError, IndexError, KeyError, struct.error):
        return False


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    write_parser = commands.add_parser("write")
    write_parser.add_argument("pid", type=int)
    write_parser.add_argument("folder", nargs="?", default=FOLDER)
    read_parser = commands.add_parser("read")
    read_parser.add_argument("file")
    read_parser.add_argument("--all", action="store_true")
    read_parser.add_argument("--frames", type=int, default=24)
    read_parser.add_argument("--build", default=BUILD)
    args = parser.parse_args()
    if args.command == "write":
        path = write(args.pid, args.folder)
        print(path or f"Windows refused a dump of process {args.pid}")
        return 0 if path else 1
    modules, threads = read(args.file)
    sys.path.insert(0, os.path.join(ROOT, "tools"))
    from cpu_tools import crash_offset

    namer = crash_offset.Namer(args.build)
    quiet = 0
    for thread in threads:
        stack = frames(modules, thread, args.frames)
        if not args.all and all(m is None or m.windows for m, _ in stack):
            quiet += 1
            continue
        print(f"thread {thread[0]} {thread[1]}")
        for module, address in stack:
            if module is None:
                print(f"  {address}" if isinstance(address, str) else f"    {address:#x}")
                continue
            offset = address - module.base
            ours = namer.usable and module.name.lower() == namer.name
            named = namer.where(offset) if ours else module.exported(offset)
            print(f"    {module.name}+{offset:#x}  {named}".rstrip())
    print(f"{len(threads)} threads, {quiet} waiting inside Windows alone")
    return 0


if __name__ == "__main__":
    sys.exit(main())
