# Streaming Fix: how the stalls were found

The player's note of 2026-12-08: "Frame time spikes when running around." This page is the record of what they were:
the evidence, the engine's code by address, what the add-on changes and what is left. Addresses are RVAs in
`ff7rebirth_.exe` of game build 23447986 (image size 0x99d9000). The numbers are from an RTX 5070 Ti with the game on
an NVMe drive, our combined add-on's path tracing on (a median frame of 18.5 ms; the game alone 8.45 ms) and frame
generation off, with ReShade 6.8, RenoDX and SCSKiller installed as the player has them.

## Method

- **One route, played by a script** (`tools/route_session.py`; the route is `ROUTE` in `tools/route_ab.py`): 37 s
  from a fresh start of the game, a half turn of the camera 2.0 to 3.4 s in, then running with turns. PresentMon
  times every frame.
- **Arms by turns** (`tools/route_ab.py`): each arm three times or more, each run a fresh start of the game, nothing
  else running on the PC. One arm's stall totals spread 2-3x from run to run, so a single pair of runs proves nothing.
  A frame counts by how far it is over its own run's median: by 6..10 ms, by 10 ms or more.
- **What a long frame's threads did** (`tools/native/cpu_sampler.cpp` with `--watch`, read by `tools/cpu_tools/cpu_hitches.py
  --waits`): the stacks of the game's threads 500 times a second, the watched threads' also while they wait, with
  the owner of a critical section a thread waits for. `tools/cpu_tools/game_symbols.tsv` names the engine's functions that
  showed up, each told from its disassembly (`tools/inspection/disasm.py`, `tools/inspection/callers.py`, `tools/inspection/xref_addr.py`).
- **What Windows did** (`route_ab.py --watch`): a trace of the graphics kernel's events (xperf, the DxgKrnl
  provider: `docs/harness-issues.md` has the commands), every allocation with its size and thread.
- **What the log cost** (`tools/cpu_tools/log_stalls.py`): ReShade stamps a line before it writes it, so the time from a line
  to the same thread's next one shows how long its write took.

A long frame with nothing of ours in it is not "the game's own" until its threads have been read: both stalls below
were first written off that way.

## 1. The engine creates its upload pages again at every burst of streaming

**The frame.** Running into a new area, one frame of 30 to 100 ms: the RHI thread waits for a critical section, and
the pool threads that hold it one after another are each inside `CreateCommittedResource`, waiting 2 to 4 ms for
Windows to commit and lock 4 MB (the kernel trace: one 4,194,304-byte allocation after another on the video memory
manager's worker, in that frame and in no ordinary one).

**The code.** Unreal Engine 4.26's D3D12 RHI takes upload memory for streamed textures from the device's
`FD3D12FastAllocator` (device+0x14c0; its page pool at +0x14d0, its lock at +0x1510) in pages of 4 MB (pool+0x10),
each a committed upload buffer of its own.
- `Allocate` (b2278c): a request larger than a page branches off before the lock (b227c0 -> b22948: a buffer of its
  own). Any other takes the lock (returns to b227cf) and, when the page in use has no room, asks the pool for a page
  while it holds it (call f4c62c at b22904).
- The pool (f4c62c): a page nobody refers to whose frame fence has passed, else a new one: `new`, `CreateBuffer`
  (e69b44, returns to f4c732) and `Map`. The RHI thread takes the same lock for its own texture locks (786794), the
  streaming's pool threads at ae4369 and ae4349.
- The end of every frame (a4990c -> f4c7c0, returns to a4992d): while the pool holds more pages than the integer at
  0x6eecfbc, one unused page whose fence passed ten frames ago is deleted. That integer is the console variable
  `d3d12.FastAllocator.MinPagesToRetain` (read once, at f4c7de: `8B 05 disp32`, then `cmp [rcx+30h], eax`), and the
  game leaves it at Unreal's 5.

So the pages of one burst are gone a second later, and the next burst creates its dozens again, under the lock.

**With SCSKiller** (which the player has) the engine's buffers are placed in heaps SCSKiller's proxy makes, and the same
re-creation shows as one heap creation of 6 to 52 ms in the middle of the route ("upload buffers 128 MB made in 51.7
ms" in `scskiller.log`), with the route's longest frame on it (61.2 ms).

**The change.** `UploadPagesKept` (64) is written to that integer; the add-on finds it from the variable's
registration and takes it only when exactly one trim of the pool reads it (`src/game_code.hpp`;
`streaming_fix_test` runs the search on the installed executable). The pool then keeps what a burst needed for the
next one, the loading screen's first: at most 256 MB of system memory, and only what the game has once needed at the
same time. 64 and 128 pages could not be told apart over three runs each, so the default is the smaller.

**Measured before the part existed** (the count written into the running game's memory by a script; the player's
setup, three runs an arm by turns):

| Pages kept | Frames 6..10 ms over the median | 10 ms or more over | Slowest frame | Heap creations in the route |
| --- | --- | --- | --- | --- |
| 5 (the game's) | 18, 9, 13 (138, 68, 102 ms) | 4, 5, 4 (99, 69, 55 ms) | 61.2, 43.3, 38.3 ms | 5, 1, 5 (125, 6, 47 ms) |
| 64 | 6, 6, 6 (40, 47, 41 ms) | 2, 3, 2 (40, 50, 57 ms) | 47.3, 46.1, 54.9 ms | none |
| 128 | 8, 6, 2 (62, 47, 15 ms) | 3, 3, 2 (52, 32, 47 ms) | 42.3, 29.6, 43.1 ms | none |

Without SCSKiller, one traced run each: the slowest frame 105.2 ms with the game's 5 pages, 30.0 ms with 128 kept and
not one 4 MB allocation in the whole route.

## 2. A log line written inside a root signature's creation

What the table above still shows with the pages kept: one or two frames of 39 to 55 ms right at the turn of the
camera, in every arm, also without our add-on (there 18 to 27 ms where the others take 8.5).

**The frame** (a sampled run, 45.5 ms and 39.1 ms): the game thread waits for the render thread; the render thread
waits 20 ms for its command-list tasks (`FRHICommandListBase::WaitForTasks`, 14b0264); the RHI thread has nothing to
do; and the task threads wait for one critical section, held by a task thread that is inside `NtWriteFile`:

    NtWriteFile < WriteFile < ReShade (log::message) < ReShadeLogMessage < RenoDX
      < ReShade (create_pipeline_layout) < ReShade's hook of ID3D12Device::CreateRootSignature < the game (1863e66)

- The lock is `FD3D12RootSignatureManager`'s: `GetRootSignature` (16da5bc) takes it, looks the layout up, and
  creates a layout it has not seen yet while it holds it (1863e66 is the call of `CreateRootSignature`). Every task
  that needs any root signature waits meanwhile.
- RenoDX adds its constants to each new root signature and logs one line before the creation and one after it
  (`mods::shader::OnCreatePipelineLayout`, `OnInitPipelineLayout`).
- ReShade opens its log with `FILE_FLAG_WRITE_THROUGH` and writes each line with one `WriteFile` in the caller: the
  line is on the disk before the call returns. On an idle disk that is 0.05 ms. At the turn the game streams, and the
  log's own stamps show what the write then takes (the time from RenoDX's first line to its second, same thread):
  13 to 32 ms in each of the nine runs of the table above, 5 to 15 ms without our add-on. The difference is most
  likely ours: our parts' lines (some 350 in the route, 210 of them Ray Tracing's "A lamp" lines at the turn) are
  written by a background thread (`common/background.hpp`) and hold no frame themselves, but writes to one file wait
  for one another, so the game's thread waited for a line of ours as well as for its own.
- The turn brings the first sight of materials whose layouts the engine has not made yet, 13 of them in this route.
  Each layout is made once a session, so the stall comes back at every first sight of something new, not at every
  turn.

Not the cause, though it looked like one in the kernel trace: about ten pool threads that each submit a copy command
list and wait for its fence, 160 times in the frame. That is the engine's asynchronous texture upload, and it goes
on in the frames around it just the same.

**The change.** `CachedLog` (1): while the add-on is loaded, ReShade's log file is written through Windows' file
cache (`src/log_file.hpp`).
- Windows lets the mode of an open file be changed: `NtSetInformationFile` with `FileModeInformation`, whose
  settable flags are `FILE_WRITE_THROUGH`, `FILE_SEQUENTIAL_ONLY` and the two synchronous ones, which must be given
  back as the file was opened
  ([MS-FSCC 2.4.30](https://learn.microsoft.com/en-us/openspecs/windows_protocols/ms-fscc/52df7798-8330-474b-ac31-9afe8075640c),
  [FILE_MODE_INFORMATION](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/ns-ntifs-_file_mode_information)).
  The I/O manager keeps the mode in the file object and NTFS reads it at each write. Measured on a file opened as
  ReShade opens its log (`log_file_test`): a line 45 us written through, 1.5 us with the flag cleared, 45 us with it
  set again.
- The add-on opens a reader for ReShade.log beside the add-on. A snapshot of this process's handles
  identifies writable files. The add-on duplicates the one writer with the same volume and file ID and
  checks that its marker appeared in the bytes appended to the log. An inaccessible log, multiple writers
  or a missing marker leave caching disabled. The duplicate shares the original file mode. It remains valid
  if ReShade closes its handle before restoration. The add-on leaves every writer's function pointer alone,
  including when a writer pauses across unload.
- What it costs: a line reaches the disk about a second after it was written, not before the game goes on. The
  cache is Windows', so a crash of the game loses no line; a crash of Windows itself or a power cut could lose that
  last second. The mode is put back when the add-on unloads.
- A change to how ReShade runs, made from outside it: the alternative would have been a patch to RenoDX or to
  ReShade, which is not ours to ship. `CachedLog=0` leaves ReShade as it is.

## 3. The part as installed, with and without

Three runs of each state by turns, the installed combined add-on (22d0c60 plus this part), the states set by the
part's two ini keys; the player's setup as above. "Pages created" is what the part's own count logged in the run;
"the longest pair" is the longest time from RenoDX's line before a root signature's creation to its line after it.

| State | Pages created | The longest pair | Frames 6..10 ms over | 10 ms or more over | Slowest frame |
| --- | --- | --- | --- | --- | --- |
| `UploadPagesKept=0`, `CachedLog=0` (the game and ReShade as they are) | 91, 99, 87 | 1, 25, 13 ms | 27, 18, 19 (207, 136, 145 ms) | 12, 6, 1 (162, 81, 10 ms) | 54.2, 40.1, 28.4 ms |
| `UploadPagesKept=64`, `CachedLog=0` | 9, 0, 0 | 1, 19, 25 ms | 9, 17, 12 (59, 117, 86 ms) | 6, 1, 4 (74, 23, 54 ms) | 34.3, 40.9, 36.1 ms |
| both (the defaults) | 0, 10, 0 | 0, 1, 1 ms | 9, 6, 17 (68, 41, 128 ms) | 0, 2, 1 (0, 21, 12 ms) | 27.9, 29.4, 29.9 ms |

- With the pages kept the game creates none or ten in the route where it creates about ninety as it is (up to 24 in
  one frame), and the 54 ms frame of the first run (five long frames in a row at 21.3 s, no log line in them) has no
  like in the six runs with them kept.
- The write-through log is slow only while the disk is busy: two of the six runs with it caught the disk idle at
  every creation (1 ms), the other four had nine pairs of 4 to 25 ms between them, and five of their frames of 30 to
  41 ms have one in them (the pairs of 16 ms or more all do). Through the cache no pair took more than 1 ms in four
  runs (52 pairs).
- A first run with the installed build before this batch: slowest frame 31.0 ms, two frames 10 ms or more over.

**What is left** with both on: a frame of 29 to 31 ms at the end of the camera's first turn in three runs of four (in
one, four root signatures are created in it, their log lines 0 to 1 ms: the creations themselves, under the same lock)
and one at 21.2 s in one run (24 ms of GPU work in it where the median frame has 16.5); the frames 6..10 ms over, 41
to 128 ms a run, are no fewer than with the pages kept alone.

## Chapter 12 flight on 2026-12-26

Two fresh starts at 4K HDR, DLSS Performance, no frame generation. ReShade 6.9.1, RenoDX and the same
310.9.16 DLLs in both. The game capped itself at 120. In one session all six parts had `Load=0`, in
the other only Streaming Fix ran, with 64 pages and cached logging. Same 45 seconds of the flight
from `ch12_bronco_start.sav`, `route_session.py --route wait:45 --lead 0` and CPU sampling at 500 Hz
with `--threads 200 --stack 32 --watch RHIThread,RenderThread,#0`. Walking the second trace took
141 seconds after the 53-second sample. Allow at least that much again on this PC. The first walk
hit a 110-second timeout. Its intact prefix of 300,760 paired records reaches 37.13 seconds into
the route. We used only the common 0.4 to 37.0 seconds, validated by `bench_lighting.checked_presents`.
Both sessions stayed in hardware composed independent flip.

| Measure | All six off | Streaming Fix |
| --- | ---: | ---: |
| Frames | 4,362 | 4,382 |
| Frames with a sample in the upload allocator's lock call (`b227cf`) | 30 | 0 |
| Longest frame between 32.55 and 33.05 s | 64.05 ms | 11.85 ms |
| Frame at 5.92 to 5.94 s | 29.64 ms | 29.14 ms |
| Frame at 32.43 to 32.44 s | 31.14 ms | 28.23 ms |

In the 64 ms frame the RHI thread waited on the allocator while the owner changed between pool
threads working in D3D12. The render thread waited there too. This is the stall the existing fix
addresses. A pair of instrumented runs identifies a wait, without establishing a typical speedup.

The other two peaks remain. Both land on the two largest bursts of high-priority tasks with
`a26dc6` on the stack in each trace. The game thread waits on tasks under `c039c5` while the render
and RHI threads are idle, then waits on rendering. In the older `captures/compare/flight_original`
film, frames of 30, 27 and 27 ms at 36.05, 65.72 and 88.39 seconds fall within one video frame of
a hard cut. The earlier 31 ms peak at 9.56 has no comparable change of picture. Times here
are from the film clock, which starts earlier than the route.

Occlusion readback (`791161`) also shows up at 32.44 s but misses the first peak. This build
registers `r.NumBufferedOcclusionQueries` with a default of one. [Epic's reference](https://dev.epicgames.com/documentation/unreal-engine/unreal-engine-console-variables-reference)
describes the tradeoff between fewer waits and older visibility results. Leave that alone.

### The high-priority tasks

All 939 samples of `a26dc6` in the common interval (465 and 474) have `cf232a` above it on
`TaskGraphThreadHP` workers. That is **SQEX_KBD_Component**, in the game's Bonamik simulation.
In this build the registration at `2606e64` names the component and `/Script/KBDRt`. Its constructor
(`16ccc60` calls `16ccc84`) installs the table at `569ede8`. Slot +0x370 points to `cf20a4`, which
calls `7f4ce0` and returns to `cf232a`. The caller at `19ac706` runs many kinds of components.

The two bursts stand out by **which path** each tick took. Of the 939 samples, 889 came through
`7f7615`, the ordinary path with interpolation. All 47 in these four frames came through the other
two paths. Each frame caught one worker in the step at `7f7395` for four or five successive samples.
The game thread was waiting on tasks for the last three or four of those, and the render and RHI
threads were in event waits. That leaves part of each long frame to explain even if the entire
wait went away. Never add the parallel workers' times to estimate the saving.

| Run | End (s) | Frame (ms) | Samples at `a26dc6` | Threads in the KBD tick | Game thread samples waiting on tasks during the burst |
| --- | ---: | ---: | ---: | ---: | ---: |
| All off | 5.923 | 29.64 | 14 | 7 | 4 |
| All off | 32.431 | 31.14 | 13 | 8 | 3 |
| Streaming Fix | 5.942 | 29.14 | 9 | 6 | 3 |
| Streaming Fix | 32.440 | 28.23 | 11 | 7 | 3 |

To see it, use `python tools/cpu_tools/cpu_hitches.py DIR/paired DIR --under cf232a --waits` with
`DIR=captures/engine-flight/original1/profile`. For `stream1/profile` use prefix `cpu` instead of
`paired`. Repeat with `--under a26dc6`. The per-frame counts include every sampled stack. The
aggregate tables weight CPU time by how much of each interval the thread ran.

**What can multiply the work.** At `a26b48`, an ordinary update does one iteration. On reset
the loop takes its count from +0xac and clears it (`a26cef`), calling `7e592c` at most once
per iteration (`a26dc6`). The table with update method `a26a1c` at +0x18 has a reset at +0x30
(`104a580`) and a request for pre-roll at +0x38 (`17460e4`). The latter keeps the largest request
at +0xac. At `cf22dc` the tick resets on resuming and requests two iterations. Other callers
pass variable counts. The function at `21a6cb0` can limit these before dispatch. The registration
at `3a4be0` names its integer `SQEX.BonamikPreRollCountMax` (`90eb990`). Zero leaves the request
alone. Positive values cap it unless the caller opts out. A stack sample cannot tell us the count.
Test this separately from the upload fix. A shorter pre-roll might leave visible motion at a cut.

### Pre-roll experiment, 2026-12-26

A temporary build of Combined let us cap pre-roll separately from the other fixes. We read back
both the limit and the page count at the end of each flight and checked the picture, log and
present history. Same setup as the traces above. No CPU sampler or recording during the timing runs.

**One iteration.** Four 45-second flights with Streaming Fix, limits 0, 1, 1, 0. Zero leaves
the count to the game. The first peak fell from 28.90 and 33.55 ms to 22.01 and 21.84. The one
at 32.43 s fell from 30.18 and 29.09 to 23.52 and 21.90. The rate over the slowest 1% hardly
changed (71.5 and 71.6 fps). All four films show a black screen at the first peak.

**Eight iterations.** Six 90-second flights in the order below, then in reverse. Times in ms
for the longest frame in each window. Both control runs had all six parts unloaded. The other
four ran Streaming Fix with the usual 64 pages and cached log. The comparison that isolates
pre-roll is between the last two rows.

| Run | 5.93 s | 32.43 s | 62.10 s | 84.77 s | FPS over slowest 1% |
| --- | ---: | ---: | ---: | ---: | ---: |
| All six off | 30.25 / 29.45 | 30.30 / 30.98 | 27.60 / 26.45 | 29.16 / 29.15 | 68.44 / 69.43 |
| Streaming Fix | 29.27 / 30.10 | 29.13 / 29.60 | 28.27 / 28.92 | 30.35 / 29.43 | 69.71 / 69.40 |
| Same, pre-roll at most 8 | 24.56 / 24.96 | 26.27 / 27.20 | 28.29 / 25.06 | 25.97 / 25.31 | 72.66 / 72.32 |

Recheck with `python tools/measurements/flight_hitches.py captures/engine-flight/check8A/profile`.
The directories are `checkOffA`, `check0A`, `check8A` and their B runs. For 45 s use
`roll0a`, `roll1a`, `roll1b`, `roll0b`. One frame with about 20 ms of GPU work near
22.26 s lines up the clocks. The tool uses 90 ms either side of each expected peak. A 446 ms shift in one run
would have hidden every peak. The first, second and fourth peaks were shorter with the cap in
both comparisons. The third differed by 0.02 ms on the first pass. Mean rate with Streaming Fix
was 119.8 fps with and without the cap, against a ceiling of 120.

**Motion.** Four separate 4K 60 fps films, limits 0, 1, 8, 0 (`film0a`, `film1a`, `film8a`,
`film0b`). Matched the actual cuts near 36, 66 and 88 seconds on the film clock and checked
hair and clothing at full size. At the last cut look at the strap hanging from the jacket
beside the light skirt. With one iteration it starts bent and swings out. The gap in the
middle starts at 31 pixels and falls to 11 in 94 ms. In the two unchanged runs it stays
around 11 throughout. With eight the middle is close, but the tip starts 7 to 8 pixels
farther out and settles in two pictures. Measured the median horizontal gap at rows
1023 to 1070, and the tip's horizontal position relative to the skirt edge in those same
rows. The tip in the two unchanged runs agreed within a pixel on the first picture.

Leave the game's pre-roll alone. It accounts for part of the hitch, but shortening it changes
the motion it is there to settle. The limit applies across the game. The probe stayed out of the
add-on. A useful next test would preserve the number of simulation steps and measure the work
repeated inside them.

## The crash at the start (2026-12-28)

Two of some 440 starts since 2026-12-26 crashed about ten seconds in, on the game's own thread `CreateBufferThreadPool`
with nothing of ours on the stack: 12-26 12:33 at exe+0xae3859, writing at the first byte after a 4 MB region, and 12-28
22:33 at ntdll+0x1ceed, writing 0x98 (a critical section of a null object), called from exe+0xae0d92. **Both are one
fault of the engine's.** Streaming Fix has no part in it.

**The code** is Unreal 4.26's D3D12 residency manager (D3DX12Residency), run at every `ExecuteCommandLists` (87c930).
- The manager keeps a list of the GPU queues it has seen (+0x68) and their count (+0x78). A queue joins at its first
  command list (252aa1e, then `lock add` at 252aa22) **without a lock**.
- `EnqueueSyncPoint` (ae37ac) takes the lock at +0x28, reads the count (ae37e2), takes memory for that many entries of
  16 bytes behind a head of 32 (ae37fc), and then writes one entry for each queue **in the list** (ae3859). A queue that
  joined in between is written past the end: the pointer to its fence, then its fence value less one, 0 for a new queue.
- First crash: count 2, the third entry at 0x40 of a block of 0x40 at the end of its region. Second crash: the block
  beside it is an array of command list handles, 16 bytes each with the pointer second. Handle 0's pointer was read
  before the call (ae1005), was null after it (ae0d7d), and 0 is what the overrun writes there.

**Forced** (`tools/native/queue_race.cpp` holds the walk between the count and the memory until a queue joins;
`tools/startup_test.py` runs the starts by turns). Starts where the third queue joined inside the walk, and what followed:

| Build | Joined inside | Written past the end | Afterwards |
| --- | --- | --- | --- |
| the release, with Streaming Fix | 4 of 5 | 4 | 3 crashes at ntdll+0x1ceed with the same callers as 22:33, 1 ran on |
| the release, Streaming Fix off | 2 of 4 | 2 | 1 crash elsewhere in the game, 1 ran on |
| the game without our add-on | 1 of 3 | 1 | ran on |
| with `QueueListFix=1` | 5 of 8 | 0 | all ran on (one closed 9 s later by our own time cap) |

With the second queue forced instead (one start each), the game froze with Streaming Fix and without it, and ran on with
the fix. What an overrun breaks depends on the block beside it, so more starts have one than crash.

**Ordinary starts, only watched** (seven each, by turns): the third queue came 4.8 to 5.2 s after the add-ons, and the
next walk began 0.04 to 0.69 ms after the one before it in both (medians 0.20 ms with Streaming Fix, 0.55 without; the
spread is as wide as the difference). No overrun in the fourteen: at one in 200, starts alone would need thousands.

**The change** (`QueueListFix`, 1): the byte at exe+0xae37f4, `add rsi, 3` to `add rsi, 7`: room for four more queues than
were counted. The block's own count stays, so a queue that joined late simply counts from the next sync point on. The
part takes the place only when exactly one in the game's code reads like it, and puts the byte back when it unloads.
What it leaves: two queues joining at the same instant could lose one of the list's links; never seen.

## Looked at and left

- The engine has settings that spread texture uploads over frames (`r.Streaming.MaxNumTexturesToStreamPerFrame`,
  `r.Streaming.AmortizeCPUToGPUCopy`, `r.Streaming.FramesForFullUpdate`) and `D3D12.AsyncDeferredDeletion`; all four
  are in the executable. Neither stall was the uploads themselves, so none was tried.
- A request larger than a page (a buffer of its own) is created outside the allocator's lock: it holds its own
  thread only.
