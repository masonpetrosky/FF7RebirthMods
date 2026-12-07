# FF7RebirthMods

All of our FINAL FANTASY VII REBIRTH mods in one repository, so a change can be made, built and tested across all of
them at once. Each mod still ships on its own (its own zip, Nexus page and release tag).

## Layout

| Folder | What it is | Ships as |
|---|---|---|
| `VegetationAndHairFix/` | ReShade add-on: undithered foliage, soft-edged hair and fur | `FF7RebirthVegetationAndHairFix.addon64` + `.ini` + folder with `dxcompiler.dll` |
| `NpcMotion/` | ReShade add-on: NPC motion vectors, DLSS settings; `docs/recon.md` is the main investigation log of the game's renderer | `FF7RebirthNpcMotion.addon64` + `.ini` + folder with `dxcompiler.dll` |
| `Anisotropic/` | ReShade add-on: 16x anisotropic filtering | `FF7RebirthAnisotropic.addon64` + `.ini` |
| `FrameLimit/` | ReShade add-on: one limit on the frames the display shows (frame generation included) instead of the game's 30-120 on rendered frames | `FF7RebirthFrameLimit.addon64` + `.ini` |
| `TextureUpscaler/` | Python: AI texture upscaling into a `~mods` IoStore package (its own `.venv`, `bin/`, `models/`, `work/`, all git-ignored) | `FF7RebirthTextureUpscaler_P.pak/.ucas/.utoc` in `Paks\~mods` |
| `RayTracing/` | ReShade add-on: our own ray-traced lighting (sun shadows, AO, ambient light, reflections) for DLSS Ray Reconstruction; its own `CLAUDE.md` (read it first, then its `docs/state.md`), `build.ps1`, offline tests and git-ignored `captures/` | not released yet: test builds of `FF7RebirthRayTracing.addon64` + `.ini` + folder with `dxcompiler.dll` |
| `Combined/` | ReShade add-on: the five above as one file, "FF7 Rebirth Mods" (`docs/one-addon.md`, step 4): `src/dll_main.cpp` hands the parts to `ff7r::CombinedMain` (`common/addon.hpp`); every part's settings in `FF7RebirthMods.ini`, each in its separate add-on's section, taken over from the old inis at the first start; its own README and notices | `FF7RebirthMods.addon64` + `.ini` (the parts' shipped inis, made by `package.ps1`) + folder with `dxcompiler.dll` |
| `third_party/` | ReShade and Dear ImGui headers, DXIL hash (DXC); one copy for every add-on, the ray tracing's too since 2026-12-06; git-ignored: the DLSS SDK (`tools/fetch_dlss_sdk.ps1`), the pinned DXC release in `dxc/release/` (`tools/fetch_dxc.ps1`: the ray tracing's shader compiler and the packages' `dxcompiler.dll`) and NVIDIA's RTXDI docs | |
| `common/` | what every add-on does the same way, one copy for all: `part.hpp` (each part's log lines, settings file and keys through its `ff7r::Part`, for any of a part's files), `addon.hpp` (the list of parts and `ff7r::PartsMain`, the `DllMain` that registers the add-on with ReShade and loads and unloads its parts), `dxc.hpp` (`dxcompiler.dll`: a shader's reflection, disassembly, assembly signed with DXC's hash; NPC Motion, Ray Tracing, Vegetation and Hair Fix), `layouts.hpp` (the game's pipeline layouts: where a register is bound at a draw; NPC Motion and Ray Tracing), `game_code.hpp` (the game's executable: sections, RIP-relative instructions, code writes, memory near the code, console variables; Frame Limit and NPC Motion), `links.hpp` (the calls between the add-ons: each export's type, its add-on and the lookup; each exporter checks its signature against it) | (compiled into each add-on; `dxc` and `layouts` as the static library `ff7r_common`, `common/CMakeLists.txt`, which a mod's CMake adds when built alone) |
| `docs/` | repository-wide plans: `one-addon.md`, making the five add-ons one (the user's wish, 2026-12-06) | |
| `tools/` | Game-wide investigation scripts: `launch_rdc.ps1` (game under RenderDoc), `rdc.sh` + `rdc_*.py` (read captures), `disasm.py`, `xref*.py`, `callers.py`, `memread.py` (the exe), `decode_png16.ps1` + `shot_bands.py` (HDR screenshots), `perf_session.py` + `perf_report.py` (frame times at one spot with each mod switched off and on by its key), `noise_session.py` (where the picture flickers at one spot, each mod switched off by its key: HDR ffmpeg bursts, flicker maps, A/A floor; sparkles a frame, `--crop` for a region of the screen), `orbit_session.py` (what a key's switch does while the camera turns: the same mouse turn recorded in HDR in each state, for smear and lag) + `orbit_faces.py` (how blotched given spots, faces, are in each state of such a turn), `cpu_sampler.cpp` + `cpu_profile.py` (where the game's CPU time goes, per thread and module) + `cpu_symbols.py` (one module's share by function and source line, from its PDB: FF7RebirthRayTracing's builds carry one; `--callers NAME` for who calls a function, e.g. `_malloc_base`), `gpu_timer.cpp` (development add-on: Shader Injector's passes timed on the GPU), `load_trace.cpp` + `load_trace_reshade.cpp` (add-ons loaded and unloaded beside a stand-in ReShade that records every registration, log line and ini read and write: `load_trace.exe <trace> <add-on>...`, for comparing two builds; with the game closed) | |
| `captures/` | git-ignored: every RenderDoc capture of the game and what the tools dumped from them (e.g. the Kalm capture `ff7r_frame8775.rdc`) | |
| `gamedata/` | git-ignored: the game's own config files, unpacked from its pak | |

Mod-specific tools stay in the mod (`NpcMotion/tools/` skinning scripts, `TextureUpscaler/tools/`). Paths in docs are
relative to the repository root unless the doc says otherwise.

## Build, check, package

- Each add-on's code is a part: a CMake object library `<Mod>Part` whose `addon.cpp` ends in its
  `ff7r::PartEntry` (load, unload, unloaded), and the standalone add-on is that plus its `src/dll_main.cpp` (`NAME`,
  `DESCRIPTION`, a `DllMain` calling `ff7r::PartsMain`); the combined add-on of `docs/one-addon.md` takes the parts.
- `.\build.ps1` builds every add-on and test tool into `build\<Mod>\`; `.\build.ps1 FF7RebirthNpcMotion frame_limit_test`
  builds only those targets (the configuration only by name: `-Config Debug`). Each `<Mod>/CMakeLists.txt` also builds
  alone (`cmake -S <Mod>`).
- The root build takes the ray tracing's add-on and part too (since step 4; its shaders compiled with
  `third_party\dxc\release` when `tools\fetch_dxc.ps1` has put it there, else `Documents\Tools\DXC`). Its offline
  tests build only in its own build, `RayTracing\build.ps1` into `RayTracing\build\` (`RayTracing/CLAUDE.md`).
- Bit-for-bit comparisons: set `$env:CL='/Brepro'; $env:_LINK_='/Brepro'` before building and two builds of the same
  source give identical files. That is how the 2026-10-31 move into this repository was checked against the five
  original repositories (all add-ons, test tools and release zips identical).
- `.\package.ps1 <Mod>` makes `dist\FF7Rebirth<Mod>-v<version>.zip` (version from `<Mod>/CMakeLists.txt`; the
  add-ons that use `dxcompiler.dll` get the pinned DXC release); `.\package.ps1 Combined` makes
  `dist\FF7RebirthMods-v<version>.zip`, its `FF7RebirthMods.ini` every part's shipped ini with `Load=1` (Ray Tracing,
  not released yet, `Load=0`); NPC Motion's and its zips carry the DLSS SDK's licence (`tools\fetch_dlss_sdk.ps1`).
- Releasing a mod: bump `project(... VERSION)` in its `CMakeLists.txt`, rewrite its `docs/release-notes.md`, commit,
  tag `<Mod>-v<version>` and push the tag; CI builds the zip and creates the GitHub release. Nexus uploads are
  separate and need the user's OK per action. The Nexus pages' "GitHub" download mirror points at the mod's release
  here (`releases/tag/<Mod>-v<version>`; `releases/latest` would be whichever mod released last), for every
  add-on on Nexus: Frame Limit 0.1.0 (Nexus 2498, 2026-11-08) and, since 2026-11-07, NPC Motion 0.2.0, Vegetation
  and Hair Fix 0.3.1 and Anisotropic 0.1.0 (published here that day with the same zip as its former repository's
  release, not marked latest; Vegetation and Hair Fix 0.3.0 likewise). Move the mirror at every release. The
  combined add-on releases as `Combined-v<version>` (FF7RebirthMods 0.1.0 on 2026-12-06, from 8a5bfaf, a draft again since that day; no Nexus
  page: the user's decision is one Nexus launch, named for ray tracing and path tracing, once those are ready,
  the other fixes in its description: `docs/one-addon.md` step 5). Nexus's
  Cloudflare check refuses some editor saves from an automated browser tab (media, requirements and mirrors,
  changelogs: 403 "Just a moment..."); those steps go to the user.

## Working on the game

- The game's Win64 folder is `C:\Program Files (x86)\Steam\steamapps\common\FINAL FANTASY VII REBIRTH\End\Binaries\Win64`.
  The game locks loaded add-ons: replace files only with the game closed, and copy what you replace to
  `..\..\Backups\FF7Rebirth\YYYY-MM-DD-before-<change>\` first. Which build of each mod is installed is recorded in
  `..\README.md`.
- Since 2026-12-06 the combined add-on is installed in place of the five standalone ones (`FF7RebirthMods.addon64`,
  `FF7RebirthMods.ini`, `FF7RebirthMods\`; the five in `..\..\Backups\FF7Rebirth\2026-12-06-before-one-addon-combined\`).
  Install a test build of a part as a build of the combined add-on, not as its standalone add-on next to it (that
  would leave the part out, with a warning). "The installed ini" below means that part's section of
  `FF7RebirthMods.ini`; the five old inis next to it are read no more once `ImportedOldInis=1`.
- Game sessions are mine to drive: close the game when a step needs it closed, install, start it, load in, run the
  session, and when no in-game step is left close the game I started myself; never tell the user to close it (the
  user, 2026-12-06: "Don't tell me to close the game. If you want it closed, close it yourself."). Leave alone a game
  the user started to play.
- Next to our add-ons in Win64: ReShade 6.8 (`dxgi.dll`) and RenoDX HDR (`renodx-ff7rebirth.addon64`). Shader
  Injector (`dsound.dll`, `ShaderInjector\`) and our Shader Injector Sync were removed on 2026-11-08 at the user's
  OK; our own ray tracing (`RayTracing/`) replaces its lighting, and the files are in
  `..\..\Backups\FF7Rebirth\2026-11-08-before-removing-shader-injector\`. While it was installed its dummy swap chain
  made the game window read `ReShade2.ini`; without it the window reads `ReShade.ini` again (ReShade.log, 2026-11-08
  20:05), which holds the same ReShade settings plus the add-ons' (RenoDX's peak 1000 nits). SCSKiller's recorder
  (`d3d12.dll`, a D3D12 proxy) is in Win64 too: SCSKiller removed it on 2026-10-30, put it back itself on
  2026-11-08 and updates it (1.4.8 since 2026-11-15); `tools\launch_rdc.ps1` switches it off for RenderDoc
  sessions. Its log is `AppData\Local\Programs\SCSKiller\data\app.log`.
- Keys already taken: Home = ReShade overlay, Page Down = ReShade screenshot, F3 and F11 = the game (F11 toggles
  windowed mode), F4/F5/F7 and End = NPC Motion, F6/F8/F9 = Vegetation and Hair Fix (set in the installed ini; the
  shipped ini has no keys), Page Up = Frame Limit (installed ini only), F13/F15 = NPC Motion's Ray Reconstruction
  test keys (F15, 126, steps through its guide views; view 5 is where the colour before transparency differs), 233 (on
  no keyboard) = its colour before transparency on and off (`RayReconstructionTransparencyGuideKey`, test sessions'
  ini only, since 2026-12-06), F14 = Frame Limit's Reflex test key, F16 = our ray tracing's probes test key (`ProbesTestKey`, test
  sessions' ini only, since 2026-11-22) and F17 = its reflections, ours or the game's (`ReflectionsKey`, test sessions'
  ini only, since 2026-11-25), F18 = its RR form, every effect as NVIDIA's Ray Reconstruction guide asks or today's (`RrFormKey`, test sessions' ini
  only, since 2026-11-27), F19 = its RR form's ambient light by ReSTIR GI or plain rays (`RrRestirKey`, test sessions' ini only,
  since 2026-11-27), F20 = its RR form's ambient light by guided or plain rays (`RrGuidedKey`, test sessions' ini only,
  since 2026-11-28), F21 = its RR form's characters' far field from the cascades or their rays all the way
  (`RrCharacterKey`, test sessions' ini only, since 2026-11-28), F23 = its RR form's detail pixels (thin leaves, rivets, edges) as
  the characters or as the rest (`RrDetailKey`, test sessions' ini only, since 2026-11-28), F24 = its detail pixels shown white
  in place of the ambient light (`RrDetailViewKey`, test sessions' ini only, since 2026-11-28), `\` (220) = its native
  in-addon swapchain A/B frame capturer (`CaptureKey`, test sessions' ini only, since 2026-11-29), 223 (VK_OEM_8, on no US keyboard) = its RR form's
  characters' open directions or build 40's four rays (`RrFarKey`, test sessions' ini only, since 2026-12-04), 225 (an
  OEM key, on no US keyboard) = its faces' casting, as the game (none) or ours (`FaceShadowsKey`, test sessions' ini
  only, since 2026-12-05), 226 (VK_OEM_102, on no US keyboard) = its RR form's bounce cache with one traced hit or
  build 52's two hits without it (`BounceCacheKey`, test sessions' ini only, since 2026-12-05), 227 (an OEM key, on no US keyboard) = its characters' pass with the characters alone, the props as the environment, or with the props too (`PropsKey`, test sessions' ini only, since 2026-12-05), 230 (an OEM key, on no US keyboard) = its characters' and props' glossy reflections, by their own motion, held (build 59), traced all the way (build 56) or their motion shown white, in turn (`GlossyFormKey`, test sessions' ini only, since 2026-12-05; not 228, which Windows never shows the add-ons as pressed when a script sends it: `tools/perf_session.py`'s `tap` now fails on such a key), F22 = its RR form's ambient light at the bake's level or our rays'
  alone (`RrFloorKey`, test sessions' ini only, since 2026-11-28) (keys the keyboard doesn't have, for scripted tests), Delete =
  our ray tracing's sun shadows, ours or the game's (`RayTracing/`, `SunShadowsKey`, since 2026-11-15),
  Insert = its AO, ours or the game's (`RtAoKey`, since 2026-11-20), F2 = its ambient light, ours or the game's
  (`GiKey`, stage 5, since 2026-11-21), F1 = its ambient light's quality, low to ultra in turn (`AmbientQualityKey`,
  installed ini only, since 2026-11-23; the game binds F1 and F2 only in its debug configs). Avoid F10, which Windows
  treats as the menu key, and F12, Steam's screenshot key. Check this list before adding a key.
- RenderDoc: `tools\launch_rdc.ps1` starts the game under RenderDoc 1.47 (since 2026-11-15; Kalm read the same as
  with 1.46) with every hook DLL switched off for the session (DLSS does not run under RenderDoc) and `tools\psopatch.py` working around the game's pipeline-library
  assert. Captures land in `captures\`. `tools/rdc.sh <script>` runs a capture script headless.
- How the add-ons share the game: NPC Motion and Vegetation and Hair Fix each load their own `dxcompiler.dll`
  (NPC Motion also looks in the Vegetation and Hair Fix folder). While Shader Injector was installed it hooked
  ReShade's D3D12 wrappers; its dummy D3D12 device was the game's own on a one-GPU PC.
- Performance: `tools/perf_session.py <out>` (game in front, party standing still) records PresentMon and toggles
  each mod by its key; `.\build.ps1 cpu_sampler` first for its CPU profile. Results go to `captures\perf\`.
  `tools/framelimit_session.py <out>` checks the Frame Limit add-on the same way. Check PresentMon's `PresentMode` is
  `Hardware: Independent Flip` before trusting frame pacing: on 2026-11-08 Dell Display and Peripheral Manager's
  invisible topmost `EAWorkWindow` (Easy Arrange) made it `Composed: Flip`, which turns G-SYNC off (frames only on
  whole refreshes). Measured
  2026-10-31 at a Grasslands spot (4K, DLSS Performance): GPU-bound at 63 fps; Shader Injector costs 1.7 ms of the
  15.8 ms frame, soft edges 0.1 ms, the NPC Motion fix nothing, and the Vegetation and Hair Fix saves 0.3 ms (a cutout
  draws faster than the dithering). NPC Motion's descriptor mirror takes 13% of the RHIThread (`NpcMotion/docs/recon.md`).
- Shader Injector itself is frostbone25's project: our shader changes to it live in the separate clone
  `..\ShaderInjector` as one branch per upstream pull request, not here. It is no longer installed (above).

## History

Until 2026-10-31 these were five repositories: FF7RebirthVegetationAndHairFix, FF7RebirthTextureUpscaler,
FF7RebirthNpcMotion, FF7RebirthAnisotropic and FF7RebirthShaderInjectorSync. Each came in with its full history
(`git log --follow` works across the move); their tags are now `<Mod>-v<version>`, commit IDs changed (the
old-to-new maps are kept with the original repositories in `..\..\Backups\Projects\2026-10-31-before-ff7-monorepo\`),
and NPC Motion's shelved wind motion vector experiment is the branch `shelved/npcmotion-wind-motion-vectors`.
Shader Injector Sync, retired with Shader Injector on 2026-11-08 and never released, left the repository on 2026-11-21
(out of the build, CI and packaging); its source is in the history up to 8b4c6dd.
On 2026-12-06 the ray tracing, until then the private repository FF7RebirthRayTracing, joined as `RayTracing/` with
its full history (git filter-repo: every commit's files under `RayTracing/`, and two lines rewritten so the published
history carries no personal detail), as the first step of `docs/one-addon.md`. Its shelved lamp-guiding experiment is
the branch `shelved/raytracing-lamps-guiding`. Its docs name builds by the former commit IDs:
`RayTracing/docs/commit-map.txt` maps them to the IDs here. The former repository as it was is in
`..\..\Backups\Projects\2026-12-06-before-raytracing-in-monorepo\`.
