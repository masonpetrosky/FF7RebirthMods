# FF7 Rebirth Ray Tracing

Ray-traced lighting for FINAL FANTASY VII REBIRTH (PC), as a ReShade add-on: ray-traced shadows, ambient occlusion,
global illumination and reflections, and later a path-traced mode, denoised by DLSS Ray Reconstruction.

In development, no release yet. Where it stands: [docs/state.md](docs/state.md); the plan with every stage's checks:
[docs/plan.md](docs/plan.md); the findings: [docs/recon.md](docs/recon.md). It feeds DLSS Ray Reconstruction through
[NPC Motion](../NpcMotion), which it needs.

`.\build.ps1` builds the add-on and its offline tests into `build\`. It needs Visual Studio 2022 or newer with the C++
x64 tools, and the DirectX Shader Compiler v1.9.2609 release, whose `bin\x64` the CMake cache entry `DXC_DIR` names.
The tests run on dumps of RenderDoc captures of the game, which are not in the repository.
