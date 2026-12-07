# One add-on for all our FINAL FANTASY VII REBIRTH rendering mods (plan, 2026-12-06)

The user, 2026-12-06: "We should probably just make all of our FF7 Rebirth mods one mod since all of it is
interconnected." Today five ReShade add-ons share the game, and they reach into each other through exports found by
file name:

| Export | From | Used by | For |
|---|---|---|---|
| `FF7NM_CameraCuts`, `FF7NM_InCameraCut` | NPC Motion | Ray Tracing | the game's camera cuts (the pause menu's stage out of our scene) |
| `FF7RT_SpecularHitDistance` | Ray Tracing | NPC Motion | Ray Reconstruction's specular hit distance guide |
| `FF7VH_ColorBeforeSoftEdges` | Vegetation and Hair Fix | NPC Motion | Ray Reconstruction's colour before transparency |

Each also loads its own `dxcompiler.dll`, reads its own ini, draws its own overlay tab and takes its own keys, and
the order ReShade calls them in is their files' load order. One add-on makes those links plain function calls,
fixes the order, and gives the player one file, one ini, one overlay and one list of keys.

## What becomes one, what stays apart

- **One add-on, five parts:** NPC Motion, Vegetation and Hair Fix, Anisotropic, Frame Limit and Ray Tracing. Each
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
- **`common/addon.hpp` per part, not per file:** each part's log lines and settings go through its own `ff7r::Part`
  (log tag, ini section, folder, ini) in place of the one `ThisAddon()` a DLL had, so log lines stay
  `[NpcMotion] ...` and settings stay in their sections (step 3b).
- **The exports become an interface:** `common/links.hpp` with the four functions above. The combined add-on fills it
  with direct calls; the standalone builds keep the exports, so both work while the move goes on.
- **One copy of shared things:** `third_party/` (since step 2), one `dxcompiler.dll` in one folder, one overlay
  (`register_overlay` once, a collapsing section per part).
- **One ini, read once:** `FF7RebirthMods.ini` (the name is the user's choice; see the last section) with today's
  sections. At first start, a section missing from it is filled from the old ini of that part next to the add-on,
  so a player's settings carry over; the old inis are left in place (ReShade.log says which were read).
- **Builds:** `.\build.ps1` builds the combined add-on and, while the move goes on, the five standalone ones.
  `package.ps1 Combined` makes its zip.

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
   - *3c, one copy of the shared code.* DXC's shader reflection (NPC Motion's and Ray Tracing's
     `shader_reflection.cpp`, each loading its own `dxcompiler.dll`) and ReShade's descriptor tracking (both adapted
     from ReShade's example) into `common/`. *Checks:* every test suite passes and matches its baseline; Ray Tracing
     and NPC Motion log the same reflection and descriptor lines in a game session.
4. **The combined add-on** (`Combined/`), with the overlay and the ini as above.
   *Checks offline:* its load trace (`tools/load_trace.exe`) is the five standalone add-ons' loaded together, as
   3b's test DLL's was. *In game* (installed
   alone, the five standalone add-ons moved to a backup, the game closed first): ReShade.log has every part's
   lines as the standalone ones write them; the same capture sequence at the bar and at Kalm with the combined
   add-on and with the five gives pictures within the A/A floor (`tools/noise_session.py`, the frame tiles of
   session 103); frame times the same within noise (`tools/perf_session.py`); every key does what it did; each part
   switched off leaves the frame as without it. The player's installed settings read back identical.
5. **Release:** one GitHub release and one new Nexus page for the combined add-on; the five pages point to it. Every
   public step needs the user's OK for that step (Nexus's Cloudflare check sends some page edits to the user).

## Decisions for the user

- **Where the source lives.** Decided 2026-12-06: public, here (the user: "yes you can make everything public"); step
  1 is done.
- **The name** of the add-on, its ini and its Nexus page.
