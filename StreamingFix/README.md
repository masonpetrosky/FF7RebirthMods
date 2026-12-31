# FF7 Rebirth Streaming Fix

A [ReShade](https://reshade.me) add-on for **FINAL FANTASY VII REBIRTH** (PC) that ends two kinds of long frames
while the game streams a new area in: the engine creating its upload memory again at every burst of streaming, and a
log line of any add-on waiting for the disk on one of the game's threads. It also prevents a rare crash of the game's
own at the start. It changes no file: a number and one byte of code in the running game's memory and the mode of
ReShade's open log file, all put back when the add-on unloads.

## The problem

**1. Upload pages.** Unreal Engine 4.26's Direct3D 12 back end copies streamed textures through "upload pages" of
4 MB that it takes from a pool. The pool keeps 5 unused pages (the console variable
`d3d12.FastAllocator.MinPagesToRetain`, which the game leaves at Unreal's default) and deletes one of the others
every frame. A burst of streaming needs dozens at once, so a second after each burst they are gone, and the next
burst creates them again: 87 to 99 pages in our 37-second test route, up to 24 in one frame. Each creation waits 2 to
4 ms for Windows while the pool's lock is held, and the thread that submits the frame's draw calls needs that lock
too. The frame takes 30 to 100 ms where its neighbours take 8 to 18.

**2. A log line on a game thread.** ReShade writes each line of `ReShade.log` to the disk before the logging call
returns (it opens the file write-through), which is right for a crash log and costs 0.05 ms on an idle disk. While
the game streams, the same write takes 5 to 30 ms. An add-on that logs from one of the game's threads at such a
moment holds that thread for as long. RenoDX, for one, logs two lines whenever the game creates a root signature it
has not created before, and the engine creates root signatures while it holds a lock that every other rendering task
needs: a frame of 30 to 55 ms the first time the camera turns to materials not seen yet in the session.

**3. A crash at the start.** About one start in 200 on our PC crashed some ten seconds in. The engine keeps a list of the
GPU queues it uses. A queue joins that list without the lock under which another thread takes memory for one entry a
queue and fills it, so a queue that joins in between is written past the end of that memory. It happens without any
add-on too.

[docs/recon.md](docs/recon.md) has the evidence and the engine's code for all three.

## What the add-on does

- **`UploadPagesKept`** (64): the engine keeps up to this many unused upload pages. The add-on finds the engine's
  count through its console variable's registration and writes the new value into it; the pool then keeps what one
  burst needed for the next. That is at most 256 MB of system memory, and only as much as the game has once needed at
  the same time (51 pages, 204 MB, after loading a save in our test).
- **`CachedLog`** (1): while the add-on is loaded, `ReShade.log` is written through Windows' file cache. Windows lets
  the mode of an open file be changed. The add-on verifies its marker in the log and changes the mode through
  a duplicate of the unique writer's handle. Ambiguous or inaccessible logs keep their original mode. A line then costs microseconds and is on the disk about a
  second later. A crash of the game still loses no line, because the cache is Windows'; only a crash of Windows
  itself or a power cut could lose that last second. ReShade's own files are not touched, and the mode is put back
  when the add-on unloads.
- **`QueueListFix`** (1): the engine takes room for four GPU queues more than it counted, so a queue that joins late is
  written into memory of its own. One byte of the game's code in memory, put back when the add-on unloads. In starts
  where we forced the moment, the game without it wrote past the end every time and often crashed or froze; with it,
  never.

## Measured

2026-12-09, RTX 5070 Ti, the game on an NVMe SSD, a scripted 37-second route from a fresh start of the game (a half
turn of the camera, then running with turns), three runs of each state by turns, PresentMon. Ray-traced lighting from
this repository was on (a median frame of 18.5 ms), frame generation off; RenoDX and SCSKiller were installed. A frame
counts by how far it is over its run's median.

| State | Upload pages created | Longest log write on a game thread | Frames 10 ms or more over (their time over) | Slowest frame |
| --- | --- | --- | --- | --- |
| the game and ReShade as they are | 91, 99, 87 | 1, 25, 13 ms | 12, 6, 1 (162, 81, 10 ms) | 54.2, 40.1, 28.4 ms |
| `UploadPagesKept=64` only | 9, 0, 0 | 1, 19, 25 ms | 6, 1, 4 (74, 23, 54 ms) | 34.3, 40.9, 36.1 ms |
| both (the defaults) | 0, 10, 0 | 0, 1, 1 ms | 0, 2, 1 (0, 21, 12 ms) | 27.9, 29.4, 29.9 ms |

Frames 6 to 10 ms over the median, as time over it: 207, 136 and 145 ms a run as the game is, 59, 117 and 86 ms with
the pages kept, 68, 41 and 128 ms with both. One run's totals spread widely, which is why each state ran three times;
an earlier batch of nine runs with the pages kept or not showed the same (the notes have it). What is left with both
on is a frame of 29 to 31 ms at the end of the camera's first turn in most runs (the creation of new root signatures
and pipelines itself) and the small hitches.

## Installation

Extract the zip into `...\FINAL FANTASY VII REBIRTH\End\Binaries\Win64`, next to ReShade 6.9.1 with full add-on support:
`FF7RebirthStreamingFix.addon64` and `FF7RebirthStreamingFix.ini` go there. To uninstall, delete both.

## Compatibility

- Tested with game build 23447986 (Steam, October 2026), ReShade 6.8.0 and an RTX 5070 Ti.
- Works next to the other add-ons in this repository, RenoDX HDR and SCSKiller. With SCSKiller the kept pages also end
  its upload heaps being made again in the middle of play (one creation of 6 to 52 ms in our route).
- If a game update moves the code the add-on looks for, or another ReShade does not write its log the way 6.8 does,
  the add-on changes nothing there and says so in `ReShade.log` and the overlay.
- `CachedLog` changes how ReShade's log is written for every add-on, not only this one. With `CachedLog=0` the log is
  as ReShade opens it.

## Settings

`FF7RebirthStreamingFix.ini`:

| Key | Default | Meaning |
| --- | --- | --- |
| `UploadPagesKept` | 64 | Unused 4 MB upload pages the engine keeps (up to 1024; the overlay offers 32, 64, 128 and 256). 0 = the game's own 5. |
| `CachedLog` | 1 | 1 = `ReShade.log` goes through Windows' file cache while the add-on is loaded. 0 = as ReShade opens it. |
| `QueueListFix` | 1 | 1 = the engine's rare crash at the start cannot happen. 0 = as the game has it. Read when the game starts. |

The overlay's Add-ons tab changes the first two at once and shows how many upload pages are alive and how many the game
created and released in the last half minute; `ReShade.log` gets that line every 30 seconds in which pages were
created or released.

## Building

Visual Studio 2022 or newer with the C++ x64 tools. In the repository root, `.\build.ps1` builds every add-on (this one
is `build\StreamingFix\FF7RebirthStreamingFix.addon64`), and `.\package.ps1 StreamingFix` also assembles a zip in
`dist\`. `build\StreamingFix\streaming_fix_test.exe` runs the add-on's search on the installed game's executable,
mapped as an image (none of its code runs); `build\StreamingFix\log_file_test.exe` tests finding a log file by a line
written to it, changing its mode and unloading the disposable `log_probe.dll` while another thread waits to write.
Keep the test DLL beside the test executable. Neither file is part of the add-on.

## License

MIT; see [LICENSE](../LICENSE). `third_party/reshade` and `third_party/imgui` in the repository root carry their own
licenses. FINAL FANTASY VII REBIRTH is a trademark of Square Enix; this project is not affiliated with or endorsed by
Square Enix.
