# One add-on for all our FINAL FANTASY VII REBIRTH rendering mods (plan, 2026-12-06)

**Now (2026-12-27):** Combined 0.3.0 ships five parts, without the lighting, and is private. The user: "if the lighting
isn't way better in exchange for a way lower frame rate, then what we're providing isn't useful", and "Yes" to the
release without it. The same evening they wanted the lighting released after all, under a new goal
([HANDOFF](../HANDOFF.md), Open, 0); until it is there this stands. The target `FF7RebirthModsLighting` still builds
all six. What is said below of a launch for ray tracing and path tracing is the plan before that. How it goes public, on the user's word, is step 5 below. Until then [Nexus 2627](https://www.nexusmods.com/finalfantasy7rebirth/mods/2627)
keeps the unfinished experiment 0.1.0-exp1 of 2026-12-14, which nobody should play with; that experiment, the 0.1.0
GitHub draft and the standalone listings stay as they are. See [the installation guide](../Combined/INSTALL.txt) and
[the lighting's status](../RayTracing/docs/state.md).

The user, 2026-12-06: "We should probably just make all of our FF7 Rebirth mods one mod since all of it is
interconnected." Today five ReShade add-ons share the game, and they reach into each other through exports found by
file name:

| Export | From | Used by | For |
|---|---|---|---|
| `FF7NM_CameraCuts`, `FF7NM_InCameraCut` | NPC Motion | Ray Tracing | the game's camera cuts (the pause menu's stage out of our scene) |
| `FF7NM_TestCut` | NPC Motion | Ray Tracing | tests: Ray Reconstruction's history started anew (the capture toggle `cut`) |
| `FF7RT_LightingWanted` | Ray Tracing | NPC Motion | whether our lighting is on: Ray Reconstruction runs while it is |
| `FF7RT_SpecularHitDistance` | Ray Tracing | NPC Motion | Ray Reconstruction's specular hit distance guide |
| `FF7RT_SubsurfaceGuide` | Ray Tracing | NPC Motion | Ray Reconstruction's screen-space subsurface scattering guide (the game's skin blur) |
| `FF7RT_BlurGuide` | Ray Tracing | NPC Motion | Ray Reconstruction's depth of field guide (what the game's blurs changed) |
| `FF7RT_BeforeMotionBlur`, `FF7RT_MotionBlur` | Ray Tracing | NPC Motion | the colour from before the game's motion blur, and that blur made after Ray Reconstruction |
| `FF7VH_ColorBeforeSoftEdges` | Vegetation and Hair Fix | NPC Motion | Ray Reconstruction's colour before transparency |

Each also loads its own `dxcompiler.dll`, reads its own ini, draws its own overlay tab and takes its own keys, and
the order ReShade calls them in is their files' load order. One add-on makes those links plain function calls,
fixes the order, and gives the player one file, one ini, one overlay and one list of keys.

## What becomes one, what stays apart

- **One add-on, five parts:** NPC Motion, Vegetation and Hair Fix, Anisotropic, Frame Limit and Ray Tracing (a
  sixth, the Streaming Fix, joined the same way on 2026-12-09: `StreamingFix/`, `ff7r::parts::kStreamingFix`). Each
  part keeps its own folder, sources, tests and docs, and can be switched off in the ini by a key of its own in its
  section (not `Enabled`: NPC Motion and the Vegetation and Hair Fix already read that as their fix on at start, with
  the part loaded and its toggle key working); a part switched off registers no events, so it costs nothing.
- **The Texture Upscaler stays apart:** it is a Python tool that makes a pak, not an add-on.
- **Ray Tracing is not released yet.** The combined add-on can ship before it does, with that part left out of the
  release build (or in it, off by default) until stage 8.

## How it is built

- **Parts as libraries:** each part's code is a CMake object library (`<Mod>Part`) whose `addon.cpp` ends in its
  `ff7r::PartEntry`: `load`, `unload` and `unloaded` (step 3b). The combined add-on, in a new top folder
  (`Combined/`), links the five and calls `ff7r::PartsMain` with them in today's load order (ReShade loads the
  folder's add-ons alphabetically, ReShade.log 2026-12-06: Anisotropic, Frame Limit, NPC Motion, Ray Tracing,
  Vegetation and Hair Fix, then RenoDX's `renodx-ff7rebirth.addon64`), so every event runs in the order it does now.
  The combined file's name must still sort before RenoDX's (any `FF7Rebirth...` name does).
- **`common/part.hpp` per part, not per file:** each part's log lines and settings go through its own `ff7r::Part`
  (log tag, ini section, folder, ini) in place of the one `ThisAddon()` a DLL had, so log lines stay
  `[NpcMotion] ...` and settings stay in their sections (steps 3b and 3c).
- **The exports become an interface:** `common/links.hpp` with the four functions above. The combined add-on fills it
  with direct calls; the standalone builds keep the exports, so both work while the move goes on.
- **One copy of shared things:** `third_party/` (since step 2); DXC's use and the game's pipeline layouts in the
  static library `ff7r_common` (`common/dxc.hpp`, `common/layouts.hpp`, step 3c); one `dxcompiler.dll` in one
  folder, one overlay (`register_overlay` once, a collapsing section per part).
- **One ini, read once:** `FF7RebirthMods.ini` (the name is the user's choice; see the last section) with today's
  sections. At first start, a section missing from it is filled from the old ini of that part next to the add-on,
  so a player's settings carry over; the old inis are left in place (ReShade.log says which were read).
- **Builds:** `.\build.ps1` builds the combined add-on and, while the move goes on, the five standalone ones.
  `package.ps1 Combined` makes its zip.

## The game that does not close (2026-12-24)

Four of some 165 closes in our sessions left the process behind: no window, all its memory kept, and Steam showing the
game as running. All four came in the Chapter 12 flight. A dump (`tools/cpu_tools/hang_dump.py`) says what it is. `StaticExit`
purges the game's objects, and the destructor of a character rig's memory (`FRigVMMemoryContainer`) calls into a struct
description that is already gone: an access violation at exe+0xb5880c or +0xb58879. The crash handler then runs the
program's `exit()` once more, whose own destructors fault at exe+0x1070587, and it waits for itself for good.

**It is the game's.** No thread or stack frame of ours is in it, and with our ray tracing fully off the second of the
first two closes at that moment of the flight did the same. What we can do is keep it from staying behind:
`common/addon.hpp`, `stuck_exit`. ReShade ends an effect runtime with each swap chain. When the last has gone and 45 s
later there is still no new one and no window, the add-on writes a warning to ReShade.log and ends the process. (A clean
exit takes 3 to 5 s.) By then the game has written its saves and closed its window, so nothing is lost. `tools/game.py
close` reports such an end as a crash on exit and keeps a dump of it. First seen at work the same day: runtime gone at
05:22:48, process ended at 05:23:33.

Two Chapter 2 sessions on 2026-12-26 also hit this on exit, after recording the sixth cut. Both recordings
finished, both closes failed, and the harness restored and checked the saves and settings. The bad read
address varies. `game.py close` now names this pair only when the instructions and two callers of each fault
match on separate threads of the game's executable. It ignores guessed stack entries and still returns 3.
The pair was in ten saved dumps. Some also had other exceptions, so keep the full dump for review.

One of 2026-12-28 (23:21, a Chapter 11 session) began in another of the game's objects: reading 0x160 at exe+0x4fdc887,
called from exe+0xac974e, then the same second fault at exe+0x1070587. No frame of ours in the two threads that faulted.
`game.py close` does not name it, for its first fault is not the rig's.

The same evening's 23:44 close went one step further: a first fault at exe+0xae3921 (reading 0x1e7010002, called from
exe+0x792f93), and the crash handler's second exit then freed memory twice, which Windows recorded as heap corruption
in ntdll. All of 2026-12-29's three dumps are the rig's again. So the first fault varies, and what follows it is always
the handler's second exit.

**Since 2026-12-29 the add-on ends the game at the first fault** (`common/closing_fault.hpp`): once the game has run,
its last swap chain is gone and it has no window, an access violation in the game's executable is logged with its place
("The game crashed while closing, at exe+0x...") and the process ends 3 s later, before the crash handler sees it. A
fault in any other module, or while the game still has a window, goes on as before, and `stuck_exit` stays for what this
does not see. The fallback arms after the last runtime closes. A new runtime invalidates any pending exit,
including one queued behind logging. The final callback checks its lifetime and the window again.
`background_test` simulates recovery during that delay. `closing_fault_test` holds the five cases; `game.py close` reads the line and still returns 3.

## Order of work, each step's checks

1. **Ray Tracing joins this repository** as `RayTracing/`, its history kept (as the five repositories were brought in
   on 2026-10-31: `git log --follow` across the move). Its `build.ps1`, tests and tools work from there; FF7RebirthMods'
   game-wide tools stop reaching into a sibling folder.
   *Checks:* with `/Brepro` the add-on and every test tool are byte-identical to the same commit built in
   `..\FF7RebirthRayTracing`; `tools/run_tests.sh --gbv` passes and `test_baseline.py diff` prints the baseline.
   *Done 2026-12-06.* 23 of the 28 binaries byte-identical; the add-on differs only in its commit stamp (two places)
   and the hashes `/Brepro` derives from the file, four tests only in MSVC's anonymous namespace names (`?A0x`, a
   hash of the source file's path) and those hashes. The suite under GBV passed after the capture dumps' manifests,
   which name their data by absolute path, were rewritten for the new folder; `test_baseline.py diff`: 27 of 28
   tests as the baseline, probes one bounce-cache line by 0.02 points, which an A/A of the same binary showed to vary
   run to run.
2. **One `third_party/`:** Ray Tracing builds against the shared ReShade, ImGui and DXC sources.
   *Checks:* the same byte-identical builds where the sources are the same version; where a version differs, the
   newer one for all, and every test suite passes.
   *Done 2026-12-06.* Every file of the ray tracing's copy was the same as the shared one (line endings aside), so no
   version changed. With `/Brepro`, all 27 tests byte-identical to the build before, the add-on but for its commit
   stamp. Its git-ignored RTXDI docs moved to the shared `third_party/rtxdi_docs`.
3. **Parts as libraries and `common/links.hpp`**, the standalone add-ons built from them.
   *Checks:* the five standalone add-ons byte-identical to before the step (`/Brepro`) except where the links
   changed code paths, and those pass their tests (rr_test, frame_limit_test, Ray Tracing's suite).
   In three pieces, each committed on its own:
   - *3a, the links.* `common/links.hpp` holds the four calls. A standalone build finds the other add-on's export once,
     by module name as today; the combined build will call it directly. The three lookups that do this today (NPC
     Motion's `ray_reconstruction.cpp` for `FF7RT_SpecularHitDistance` and `FF7VH_ColorBeforeSoftEdges`, Ray
     Tracing's `addon.cpp` for `FF7NM_CameraCuts` and `FF7NM_InCameraCut`) call it instead. *Checks:* Anisotropic,
     Frame Limit and the Vegetation and Hair Fix byte-identical (untouched); NPC Motion's rr_test and Ray Tracing's
     suite under GBV pass and match their baselines; the log lines about the links unchanged.
     *Done 2026-12-06.* Each exporting file also checks its export's signature against the link's type
     (`static_assert`, no code). With `/Brepro` the three untouched add-ons and every test tool but NPC Motion's two
     Ray Reconstruction ones byte-identical, the Vegetation and Hair Fix with its new check included; Ray Tracing's 27
     tests byte-identical (so its suite's result stands); rr_test before and after: PASS, the same 25 checks with the
     same figures, the not-loaded path's log line the same. Every link's file and export found in the built add-ons'
     export tables. The found path runs first in game at step 4's session (its log lines' text is unchanged).
   - *3b, the parts.* Each add-on's `DllMain` becomes its part's `load`, `unload` and `unloaded`, run by one shared
     `ff7r::PartsMain` (`common/addon.hpp`): ReShade's `register_addon` once, then each part's `load` in order; at
     unload each part's `unload` in reverse order, ReShade's `unregister_addon`, then each part's `unloaded` (what NPC
     Motion and Frame Limit put back in the game's memory when the process goes on, Ray Tracing's adapter). Each
     part's log lines and settings go through its own `ff7r::Part` (log tag, ini section, folder, ini), which
     `PartsMain` points at the add-on file before `load`, in place of the one `ThisAddon()`, which in one DLL would be
     one for all five. The parts are listed in `common/addon.hpp` (`ff7r::parts::kNpcMotion` and so on), each defined
     at the end of its `addon.cpp`. Each part's sources become a CMake object library (`<Mod>Part`; every object is
     kept, where a static library would drop one that only exports), and the standalone add-on is that library plus
     `src/dll_main.cpp`: `NAME`, `DESCRIPTION` and a `DllMain` that calls `PartsMain` with its one part. Ray Tracing
     keeps its own log and ini helpers (another log prefix, section and string length) until 3c.
     *Checks:* (1) with `/Brepro`, every object whose source did not change byte-identical to before; (2) each
     standalone add-on's load trace identical before and after: `tools/load_trace.exe` loads it, with the installed
     inis, beside a stand-in ReShade that records every log line, event and overlay registration and every ini read
     and write (section, key, fallback, result) from load to unload; (3) exports and imports the same names; (4) the
     five parts' objects link into one test DLL with no clash but DXC's hash (two copies until 3c), and its load trace
     is the five standalone traces in load order; (5) NPC Motion's rr_test and Frame Limit's test pass as before.
     *Done 2026-12-06.* Clean `/Brepro` builds before and after: every object whose source did not change has the
     same code, data, relocations and symbols (the parts' objects moved to `<Mod>Part.dir`, so only the debug record
     of each object's own path differs). In the five changed `addon.cpp` objects, compared function by function, the
     only functions of ours that changed are those that log or read or write settings (now through the part, the
     change inlined into their callers) and `DllMain`; every string literal (every ini key and log text) is the same.
     Each standalone add-on's load trace is the same as before, line for line (Ray Tracing's but for its commit
     stamp's `+`, the tree being uncommitted), as an A/A of the before traces was; exports and imports the same
     names. Every test program and tool byte-identical, so rr_test's, Frame Limit's and Ray Tracing's results stand.
     The five parts' objects link into one test DLL with no clash (DXC's hash comes once, from the first of its two
     libraries) and nothing of ours defined differently in two parts (only `ff7r::Part`'s constructor and
     destructor, inlined differently from one file to another); its load trace is the five standalone add-ons'
     loaded together, line for line (255 lines). Not covered offline: the parts at run time, step 4's game session.
   - *3c, one copy of the shared code.* Three copies of DXC's use and two of the layout tracking become one each,
     in `ff7r_common`, a static library with DXC's hash that the parts using them link (once in the combined add-on):
     `common/dxc.hpp` (`ff7r::Dxc`): `dxcompiler.dll` from the first of the given folders that has it, never
     unloaded; a shader's resources, constants and thread group size by reflection (NPC Motion's and Ray Tracing's
     `shader_reflection.cpp`, Ray Tracing's the larger), and disassembly, assembly and signing with the open-source
     DXIL hash, validated when `dxil.dll` is beside it (Ray Tracing's copy and the Vegetation and Hair Fix's
     `DxilPatcher`, which keeps its patching). Its error, when no folder has the file, names the folders looked in
     (Ray Tracing's named NPC Motion's list).
     `common/layouts.hpp` (`ff7r::Layouts`): the game's root signatures (pipeline layouts), as Ray Tracing
     tracked them: where a register is bound at a draw or dispatch. One per device for each add-on file: its private
     data is keyed by the file (a tag and the file's image base), not by one uuid, which two standalone add-ons would
     share; the first part to register its events registers them and the last to let go unregisters them. NPC
     Motion owns the mirror of the descriptor heaps' contents (`descriptor_mirror.cpp`). In diagnostic
     sessions Ray Tracing asks it for the source view handles at a mesh dispatch and replay through
     `ff7r::links::MeshViews`. This uses the combined add-on's direct link and adds no second mirror.
     Ray Tracing's log lines and settings go through its `ff7r::Part`, its own section and prefix kept
     (`[FF7RebirthRayTracing]`, `FF7 Rebirth Ray Tracing: `) as its installed ini and `tools/session_summary.py`
     have them, and its keys through the shared `KeyPressed`; `Part` reads strings of up to 2047 characters (the
     capture sequence) and writes strings, which the Vegetation and Hair Fix's own string reads and writes then use.
     `Part` and `KeyPressed` move to `common/part.hpp`, which any of a part's files can include (`common/addon.hpp`
     needs ImGui before ReShade, for `PartsMain`).
     *Checks:* (1) each add-on's load trace reads the same keys of the same sections and files with the same values
     and logs the same lines as 3b's; (2) on the shaders of three captures' characters, props and lamps (Ray
     Tracing's dumps of 8775, 7739 and 10115): `dxilpatch`'s patched shaders, fringe variants and disassembly
     byte-identical before and after, and NPC Motion's and Ray Tracing's `reflect_test` print the same; (3) Ray
     Tracing's offline suite matches its baseline and passes under GPU-based validation, NPC Motion's tests pass;
     (4) the five parts link into one test DLL with one copy of each shared function, and its load trace is the
     five standalone add-ons' loaded together; (5) in game at Kalm, NPC Motion and Ray Tracing log the same
     reflection and layout lines as the installed builds do (the bone registers found, the layouts described, no
     new warnings).
     *Done 2026-12-06.* (1) Each add-on's load trace reads the same keys of the same sections and files with the
     same values and logs the same lines as 3b's; only the recorded buffer sizes differ (`Part`'s 2048-character
     string reads in place of the Vegetation and Hair Fix's 64 and Ray Tracing's 260 for its `DumpFolder`, `Part`'s
     32 for Ray Tracing's numbers in place of 64), NPC Motion's events (the layouts' four, then its mirror's four)
     and Ray Tracing's commit stamp. (2) On the 75 distinct shaders of the three captures' dumps, `dxilpatch`'s
     patched shaders, fringe variants and disassembly byte-identical before and after, with and without the
     validator; both `reflect_test`s print the same (Ray Tracing's but for its timings). (3) Ray Tracing's suite
     under GBV: 27 of 28 tests print what the baseline printed and the probes test differs only in its two
     run-to-run lines' third decimal, as before 3c; all 28 exit 0, no validation messages. NPC Motion's rr_test
     PASS, the same 25 checks with the same figures as 3b's; `rr_preset_test`, `resolution_menu_test`,
     `bias_routine_test` and `frame_limit_test` pass. (4) The five parts' 37 objects link into one test DLL with the
     root build's `ff7r_common`, with no clash: the shared code comes once, from the library (the parts define only
     its inline members), and nothing of ours is defined differently in two parts but `Part`'s constructor and
     destructor; its load trace is the five standalone add-ons' loaded together but for standalone Ray Tracing's
     own registration of the layouts' four events, which in one file the first part's covers. (5) In game at the
     bar (session 103's save; the Vegetation and Hair Fix still b16491b's): the same kinds of lines as the
     installed builds' run that day but for the commit stamp, the dump folder and the scene's groups; the same view
     values read (root parameter 6, to the digit) and pipelines recognized (sun light 1, sun projections 2, the
     game's SSR 1, composite clones 2, AO resolves 1, AO readers 6), every layout counter 0 (layouts not
     understood, uniforms not read, clones refused); the same warnings and the same load and unload sequence.
     Found there, as before 3c (step 4 has to deal with it): ReShade's unload of the add-ons during start, after its
     first device, finds the Vegetation and Hair Fix still registered ("was not unregistered!") and keeps it as an
     externally registered add-on, because its worker thread, stopped at that device's destruction, still holds the
     DLL (`GetModuleHandleExW`, released by `FreeLibraryAndExitThread`) when ReShade frees it. It goes on working,
     but in one file the hold would keep all five parts as they were through that unload.
4. **The combined add-on** (`Combined/`): `FF7RebirthMods.addon64`, "FF7 Rebirth Mods" (the user, 2026-12-06,
   "Yes, go ahead" to that name and to installing it in place of the five for these checks), its settings
   `FF7RebirthMods.ini`, its folder `FF7RebirthMods\` with `dxcompiler.dll`.
   - *One file, five parts:* `Combined/src/dll_main.cpp` calls `ff7r::CombinedMain` (`common/addon.hpp`) with the
     five parts in today's load order: it registers the add-on once, then points each part at `FF7RebirthMods.ini`
     (the part's own section) and loads it, unless its section says `Load=0` (the part then registers nothing) or
     its standalone add-on (`FF7Rebirth<Name>.addon64`) is next to it, which then keeps that part, with a warning
     (two copies of a part would change the game twice). At unload the reverse, as `PartsMain`.
   - *The settings carried over:* at the first start (no `ImportedOldInis` in `[FF7RebirthMods]`), each part's keys
     in its old ini next to the add-on are written into its section of `FF7RebirthMods.ini`, over the shipped
     defaults and keeping their comments; the old inis stay; ReShade.log names each ini taken over and its key
     count.
   - *Links as calls:* each part fills the links it gives (`PartEntry::link`: NPC Motion the camera cuts, Ray
     Tracing the specular hit distance, the Vegetation and Hair Fix the colour before its soft edges) before any
     part loads; a part left to its standalone add-on leaves its links to be found in that file.
   - *One overlay:* each part hands its settings overlay to its `PartEntry` (`overlay`) in place of registering it;
     `PartsMain` registers it as before, `CombinedMain` registers one that draws each part's under a collapsing
     header with its title, and a line for each part not loaded and why.
   - *One `dxcompiler.dll`:* `Part::files`, the add-on's own folder (`FF7RebirthMods\`; a standalone add-on's
     `FF7Rebirth<Name>\`), comes first in each part's DXC folders; the old folders follow, so an install that still
     has them works.
   - *The Vegetation and Hair Fix's worker returns:* the C runtime holds the DLL while a `std::thread` runs and lets
     go when its function returns; the worker ended in `FreeLibraryAndExitThread` with a hold of its own, which
     skipped the runtime's letting go and left the DLL loaded through ReShade's unload during start (3c's check 5).
     The part already waits for the worker at the device's destruction.
   - *Log lines and settings writes off the game's threads* (2026-12-09, `common/background.hpp`): ReShade writes each
     log line through to the disk before `reshade::log::message` returns, 0.1 ms on an idle disk and 5-15 ms while
     the game streams. A part's lines written from a render callback were the frame spikes of a run's first seconds
     (Ray Tracing's "A lamp (N)" lines, up to 256 a session: 21 ms for two of them in one SampleGI callback; the
     ten-second window's forty lines 2.5-5.3 ms of a present; the `LastSky` settings write 6 ms). `Part::Log` and
     `Part::WriteIniString` now post their write to the add-on's one `BackgroundQueue`, which preserves log order and
     coalesces pending settings by file, section and key. Settings survive log overflow. The thread lives while a device does: `PartsMain` and `CombinedMain` register `init_device`
     (`Start`, counted) and `destroy_device` (`Stop`: drains and joins) before any part registers its own, so the
     thread is gone, and the C runtime's hold of the DLL with it, before ReShade unloads the add-on after its last
     device; with no thread (before the first device, after the last, a failed start) a job runs in the caller, as
     before. At the process's end Windows has already ended the thread and the game never destroys its device:
     `Abandon` detaches without a lock, and the queue is never destroyed. A line's time in the log is its write's, a
     moment after the call; a crash report waits for the queue (`Flush`). Never call `reshade::log::message` or
     write the ini from a part directly. *Checks:* `background_test` (order kept, the caller never waits for a slow
     job, `Flush` and `Stop` drain, counted starts, four posting threads, the caller's thread before `Start` and
     after `Stop` and `Abandon`; in `tools/check_fast.ps1`); the load trace tests as before; in game the same run of
     the ship's hall: before 6 and 11 of 4,350 presents late with our SampleGI callback at 8-30 ms in them, after 3
     of 4,697 late and none with our work standing out, and ReShade.log's unload and reload of the add-on during
     start as before (no "was not unregistered").
   - *What a shader answered, remembered* (2026-12-09, `common/dxc.hpp`): three parts look at every pipeline the game
     makes, on the thread that makes it. Each question to dxcompiler's reflection parsed the container anew (0.7 ms
     on average on this game's shaders, up to 2 ms): Ray Tracing two or three a new character's or prop's pipeline
     (2.3 ms of its callback each), NPC Motion three, and the game makes such pipelines in bursts as people come into
     view (28 in ten seconds, 14 in one frame: 33 ms of a 48 ms present). A DXIL container carries a digest of its
     own contents, which Direct3D 12 checks, so an answer is kept by digest and question for the whole process
     (`ContainerDigest`; a no writes nothing to its outputs), `ContainsName`'s searches likewise (one copy now, in
     `common/`: Ray Tracing's and the Vegetation and Hair Fix's were the same code; the first 64 names asked have a
     bit a container), and under a `Dxc::Scope` one callback's questions about a shader not seen yet share one parse.
     Nothing is kept for what has no digest of its own (no "DXBC", another size than its header's, one byte sixteen
     times: zeros and Direct3D 12's stand-in values). *Checks:*
     `shader_memory_test` (in `tools/check_fast.ps1`: the search at every bit shift and at a container's ends; the
     memory's answers against fresh ones on made-up containers and, where RayTracing's captures are, every question
     on the game's 112 shader containers; a copy at another address; eight threads; one parse a scope), with teeth
     (two questions made to share a slot: it fails); in game the route of the ship's hall from a fresh start: Ray
     Tracing's pipeline callback 98 ms over the run before (one present 33 ms), 11 ms after for 66 pipelines (16
     parses in 6 ms, 210 name searches in 6 ms), the log's "Frame spikes" line now with the pipelines made and a
     window's most in one present.
   - *Ray Tracing in the root build:* `add_subdirectory(RayTracing)`, its tests left to its own build (`FF7RT_TESTS`,
     on only when it is built alone; its `reflect_test` and NPC Motion's share a name). DXC for its shaders from
     `tools/fetch_dxc.ps1` (the pinned release into `third_party/dxc/release/`, git-ignored, which packaging takes
     `dxcompiler.dll` from too), else `Documents\Tools\DXC`. CI builds and packages the combined add-on.
   - *Packaging:* `package.ps1 Combined` makes `dist\FF7RebirthMods-v<version>.zip`: the add-on, `FF7RebirthMods.ini`
     (the shipped inis' sections, each with `Load=1`), `FF7RebirthMods\dxcompiler.dll`, every part's notices.
   *Checks offline:* (1) a test DLL whose `std::thread` ends in `FreeLibraryAndExitThread` stays loaded after its
   host's `FreeLibrary` and one whose thread returns does not; (2) the combined add-on's load trace
   (`tools/load_trace.exe`) beside the installed inis is the five standalone add-ons' loaded together but for one
   `register_addon`, one overlay, one registration of the pipeline layouts' tracking (in one file the first part's
   covers the next, as 3c's test DLL showed), the settings' file and the import's reads, writes and log lines: every
   part reads the same keys with the same values; a second load reads the same values from `FF7RebirthMods.ini`
   alone, with no import; (3) `Load=0` in a section leaves out that part's registrations, settings and log lines, and
   a standalone add-on next to it leaves its part out with a warning; (4) each standalone add-on's trace as 3c's; (5)
   Ray Tracing's suite and NPC Motion's tests pass as before. *In game* (installed alone, the five standalone add-ons
   moved to a backup, the game closed first): ReShade.log has every part's lines as the standalone ones write them;
   the same capture sequence at the bar and at Kalm with the combined add-on and with the five gives pictures within
   the A/A floor (`tools/noise_session.py`, the frame tiles of session 103); frame times the same within noise
   (`tools/perf_session.py`); every key does what it did; each part switched off leaves the frame as without it; no
   add-on "was not unregistered" in ReShade.log. The player's installed settings read back identical.
   *Offline checks done 2026-12-06* (`tools/load_trace.exe` of this tree, beside copies of the installed inis): (1) a
   test DLL whose `std::thread` ends in `FreeLibraryAndExitThread` with a hold of its own is still loaded after the
   thread is joined and the host's `FreeLibrary`; one whose thread returns is unloaded. (2) The combined add-on's
   first start reads every part's keys with the same values, logs the same lines and registers the same events in the
   same order as the five standalone add-ons loaded together (243 lines each), but for the lines above; it takes over
   every key of each old ini's section (Anisotropic 1, Frame Limit 7, NPC Motion 18, Ray Tracing 96, the Vegetation
   and Hair Fix 12) and writes `ImportedOldInis=1`; the second start reads all from `FF7RebirthMods.ini`, with no
   import and no writes, the same 243 lines; with the package's `FF7RebirthMods.ini` (shipped values, then the
   take-over) the same again. (3) `Load=0` in `[NpcMotion]` and `[Anisotropic]`: a line for each part off, nothing
   else of theirs, and the other three as they are alone in one file (the layouts' events then Ray Tracing's own);
   with `FF7RebirthNpcMotion.addon64` next to it, one warning, the other four parts as alone and the standalone NPC
   Motion as alone. With only the old `dxcompiler.dll` folders (no `FF7RebirthMods\`) every part still finds DXC. (4)
   Each standalone add-on's trace, and the five together, line for line as 3c's (the installed ini's `DumpFolder`
   aside, moved for 3c's session). (5) Ray Tracing's suite under GBV: all 28 tests pass, 27 print what the baseline
   printed and the probes test differs only in its two run-to-run lines' third decimal, as before; NPC Motion's
   rr_test the same 25 checks as 3c's.
   *In game done 2026-12-06* (at the bar, session 103's save: the five as 3c installed them, then the combined add-on
   of this tree in their place, the five in `Backups\FF7Rebirth\2026-12-06-before-one-addon-combined\`; with each the
   same runs of `tools/noise_session.py`, `tools/perf_session.py` and `tools/framelimit_session.py`): at its first
   start the combined add-on took over the five old inis, and every installed setting reads back identical in
   `FF7RebirthMods.ini`. ReShade.log has every part's lines as the five write them (now "[FF7 Rebirth Mods]
   [NpcMotion] ..."), and ReShade's unload of the add-ons during start unregisters it cleanly, where the five's
   Vegetation and Hair Fix "was not unregistered"; that part found its cache (164 shaders) and `dxcompiler.dll` in
   `FF7RebirthMods\`. Pictures, in session 103's 240 x 216 tiles: the two installs' all-on states differ as one
   install's all-on states differ from each other (level |log2 ratio| median 0.0107 and 95th percentile 0.154 across,
   the floors 0.0104 and 0.0108, 0.201 and 0.139; flicker 95th percentile 0.0058 across, the floors 0.0090 and
   0.0094; median level ratio 0.9999); each switch changes the frame alike in both, and no switch's flicker or
   sparkle share leaves its run's A/A floor. Frame times: 45.1 to 45.4 fps all on against 44.7 to 45.1, each switch's
   cost the same within that spread; Frame Limit's 8 checks pass in both. CPU: the combined add-on has 21% of the
   render thread's samples (Ray Tracing's code 13%, NPC Motion's 5.5%, shared code the rest), the five 18% that day
   and 19% at the same spot on 2026-12-05 (Ray Tracing 11% and 13%): within the five's own spread. Keys: F4, F5, F6,
   F7, F8, Delete, Insert, Page Up, F1 and F2 work as before (End logs nothing, as with the five). The Vegetation and
   Hair Fix patched 43 character pipelines against 23 in 3c's session, other characters in view. Not run: the Kalm
   sequence (the bar has every part at work, and each part's code is 3c's but for the changes above).
5. **Release, without the lighting (2026-12-27).** Nothing public is agreed for it: the user's OK in principle of
   2026-12-25 was for the ray tracing launch, so the GitHub release and any Nexus page are asked for anew. Before it:
   - Nexus 2627 is the path tracing experiment's page. Five fixes need a page of their own, or that one rewritten. The
     drafts in `dist/nexus/` and `dist/launch-0.3.0/` describe the lighting and are out of date.
   - Pictures of the fixes themselves: foliage, hair, a crowd in motion, a floor. Foliage and hair are taken (2026-12-27,
     the release build in Kalm: `build/release/pictures/`, made by `compose.py` from `captures/photos/`), and so are the
     floor and the loading times, in Costa del Sol from `build/test_saves/costa_promenade.sav` (`build/release/round2.py`,
     `loading.py`). Loading, the same 28 s run through the town, two runs each by turns: the slowest frame 259 and 70 ms
     before, 37 and 24 ms after; frames of 10 ms or more over the median 509 and 138 ms before, 76 and 49 ms after. Two
     runs a side are few, and "before" had anisotropic filtering off too. The crowd is not taken: the people by the bus
     move as smoothly with NPC Motion not loaded. (What jumped on every eighth frame of that film was the whole picture,
     Cloud and the paving included.) It needs people farther off, or walking.
     Take the hair in Kalm again in that session: its light is smoother since `a78e48a`.
   - The speeds in `../Combined/docs/release-notes.md`, `../Combined/INSTALL.txt` and `../NpcMotion/docs/dlss-models.md`
     were timed on 2026-12-27 at noon, before hair was blended in layers. Time the three rows with the fixes again, two
     flights each (`ch12_bronco_start.sav`, as in `captures/compare/no_lighting`).
   - `../package.ps1 Combined`, then the tag `Combined-v0.3.0`, which publishes `../Combined/docs/release-notes.md`.

   **The launch with the lighting, as it stood (2026-12-26):** 0.3.0 is ready and held. The user plays it first and said "I'm not
   ready to launch yet" (2026-12-25). Their OK in principle covers two public steps, once they say go: the GitHub
   release and the existing Nexus page 2627, "with good comparison videos/screenshots", open about what it costs,
   and saying that it is a first release whose feedback gets worked on. Each asked for on its own: any other site
   (YouTube), the four standalone pages, the 0.1.0 draft, posts and replies. The order on that day:
   - Time the modes twice each on the build that ships (`../tools/time_arms.sh`) and put the figures into
     `../Combined/docs/release-notes.md`, `../Combined/INSTALL.txt` (its second line still says private candidate),
     the two drafts below and `../RayTracing/docs/state.md`.
   - `git apply dist/launch-0.3.0/front-pages.patch`: the README pages as they read once it is out (git-ignored, on
     this PC only: they tell people to download it). Nexus's page is `dist/nexus/lighting-0.3.0.bbcode`.
   - Pictures and videos: films of five scenes in every mode are in `captures/compare`, `../tools/compare_video.py`
     cuts them (its `video` command has not run on a whole script yet). They need no filming again (the user,
     2026-12-25), but PT and RT there are the build before the light after a camera cut was fixed: take no shot
     whose first second glows.
   - The gate and the saved frames' replays (`../RayTracing/CLAUDE.md`), `../package.ps1 Combined`, the zip as a
     player installs it (`../tools/check_combined_package.ps1`), then the tag `Combined-v0.3.0`: CI builds the zip
     and publishes it with the release notes. Then the same zip on Nexus.

   *The plan as it was made (2026-12-06):* one GitHub release and one new Nexus page for the combined add-on; the four released add-ons' pages
   (Nexus 2441-2443 and 2498) point to it. Every public step needs the user's OK for that step (Nexus's Cloudflare
   check sends some page edits to the user). Ray Tracing ships in it off (`Load=0`, with a note that it is not
   released) until it is released, its section kept, as a part with no `Load` key is loaded.
   *GitHub release done 2026-12-06* (the user: "Yes, push the tag"): `Combined-v0.1.0` from 8a5bfaf, "FF7RebirthMods
   v0.1.0", its zip `FF7RebirthMods-v0.1.0.zip` (the add-on, `FF7RebirthMods.ini` with Ray Tracing's `Load=0`,
   `FF7RebirthMods\dxcompiler.dll` and the licences, the DLSS SDK's among them: NPC Motion's Ray Reconstruction, off
   by default, is built with its NGX headers, a first in a release). Before the tag, the package's add-on and ini
   traced as a user gets them: fresh, and beside the four released add-ons' inis; the four parts read, take over and
   log as in step 4's packaged trace, and Ray Tracing registers nothing. The published zip's add-on, CI's build,
   traces line for line as the local one.
   *Nexus waits (the user, 2026-12-06, before the page was made: "let's wait until we have the ray tracing and path
   tracing ready and then we can release everything at once and call it ray tracing/path tracing but then in the
   description say it has other fixes"):* no Nexus page for the combined add-on and no notes on the four pages now.
   The Nexus launch comes with Ray Tracing released: one page named for ray tracing and path tracing, its description
   listing the other parts' fixes too. The GitHub release went back to a draft the same day (the user: "Yes, make it
   a draft"): hidden from visitors with its zip and notes, the tag `Combined-v0.1.0` still public; publish it again
   or replace it at the launch.
   *The launch's build is 0.3.0:* its text is `../Combined/docs/release-notes.md` (written 2026-12-24, 0.1.0's is in
   the history), the player's guide `../Combined/INSTALL.txt`. Its tag `Combined-v0.3.0` publishes both: not before the
   user says so.
   *The standalone add-ons (the user, 2026-12-09, asked whether the hair soft-edge fix of d4963e3 should go out as
   Vegetation and Hair Fix 0.3.2: "Aren't we deprecating vegetation and hair fix anyway when we publish path
   tracing"):* the launch deprecates them, so no standalone add-on gets a point release meanwhile; what is fixed
   since their last releases ships in the combined add-on at the launch (the Vegetation and Hair Fix's list is the
   comment at the top of its `docs/release-notes.md`). An inference, not the user's words: the same holds for
   Anisotropic, Frame Limit and NPC Motion, and a crash or a break after a patch of the game before the launch is
   asked anew. What deprecating means on each of the four Nexus pages beside the note pointing to the new page (its
   files archived or left) is decided at the launch, each a public step.
   *Nexus's forms, as the four pages met them (October-November 2026):* the pages' drafts (BBCode descriptions,
   cards, summaries) are in the git-ignored `dist/nexus/`, on this PC only. The editor is at
   `nexusmods.com/games/<game>/mods/<id>/edit/<step>`; its description fields are SCEditor instances (set them with
   `sceditor.instance(textarea).val(text)`: typing into the source textarea is not registered), its checkboxes are
   spans to click. A new version: Files tab, "Add file", upload type "Update existing file" with the old file, "Archive
   existing file" ticked (the row's own "Update" button opens the system's file picker). A file reads "not yet
   available" until Nexus's virus scan passes. Nexus's Cloudflare check refused automated saves of media,
   requirements and changelogs ("Just a moment..." 403); the user made those in a normal tab (an off-site requirement
   such as ReShade is under Requirements, "Mod requirements (legacy)"). Each page was checked logged out afterwards.
   More of the forms (all our pages up to 2026-12-22): the public page is `nexusmods.com/finalfantasy7rebirth/mods/<id>`,
   with `/games/` in front only the edit pages exist. A browser tool that takes no file over 10 MB: split the zip into
   9 MiB parts, put them into a file input added by script, join them with `new File`, compare the SHA-256
   (`crypto.subtle`) and hand the file to the page's drop input with a `DataTransfer` and a bubbling `change` event (the
   page then stands still for half a minute). The list of existing files opens only from the arrow at its right end.
   The version comes from the zip's name; the display name and "Update mod version to match" do not. The file's own
   description takes 255 characters, the page's summary 350, and their counters show what is left. A mirror: its row's
   menu, Edit, `#mirror-url`, Save in the dialog, then Save on the page. A picture's menu has "Set as thumbnail". After
   a save and a reload the description counts as changed again: one more Save clears that, and ungreys Publish. A post
   takes replies at its top level only: one to a nested comment says "nested reply" and lands at the top all the same.
   Edit a description in place at its anchors, so that later edits on the site survive.

## Decisions for the user

- **Where the source lives.** Decided 2026-12-06: public, here (the user: "yes you can make everything public"); step
  1 is done.
- **The name** of the add-on, its ini and its Nexus page. Decided 2026-12-06: "FF7 Rebirth Mods",
  `FF7RebirthMods.addon64` and `FF7RebirthMods.ini` (the user: "Yes, go ahead"); step 4 uses it.
- **The release** (step 5; since 2026-12-25 to the existing page 2627): each public step (the GitHub release's tag, the new Nexus page, the four pages' notes
  pointing to it) waits for the user's OK for that step. Decided 2026-12-06: the Nexus launch waits for Ray Tracing
  (and its path tracing) to be ready, then one page named for ray tracing and path tracing, with the other fixes in
  its description (step 5's note above). Decided 2026-12-09: the launch deprecates the standalone add-ons, and none
  gets a point release meanwhile (step 5's second note).
