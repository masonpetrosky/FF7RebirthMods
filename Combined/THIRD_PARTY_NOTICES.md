# Third-party notices

FF7 Rebirth Mods (`FF7RebirthMods.addon64`, our six add-ons as one) is MIT licensed (see `LICENSE` at the
repository's root). It includes or redistributes the following third-party components, from the repository's
`third_party/` (shared by all our add-ons).

## ReShade add-on headers and descriptor tracking

`third_party/reshade/` — Copyright (C) 2014 Patrick Mours. BSD 3-Clause License, see
`third_party/reshade/LICENSE.md`. <https://github.com/crosire/reshade>

NPC Motion's `src/descriptor_mirror.{hpp,cpp}` and the repository's `common/layouts.{hpp,cpp}` are adapted from
ReShade's `examples/utils/descriptor_tracking` — Copyright (C) 2021 Patrick Mours, BSD-3-Clause OR MIT.

ReShade itself is not redistributed; users install it separately.

## Dear ImGui header

`third_party/imgui/` — Copyright (c) 2014-2026 Omar Cornut. MIT License, see `third_party/imgui/LICENSE.txt`.
<https://github.com/ocornut/imgui>

## DirectX Shader Compiler

- `third_party/dxc/DxilHash.{h,cpp}` (the DXIL container hash, to sign the shaders the add-on patches) — Copyright (C)
  Microsoft Corporation. University of Illinois/NCSA Open Source License, see `third_party/dxc/LICENSE.TXT`, included
  in the package as `FF7RebirthMods/licenses/dxc-LICENSE.txt`.
- Release packages include `dxcompiler.dll` from the official
  [DirectX Shader Compiler v1.10.2611 release](https://github.com/microsoft/DirectXShaderCompiler/releases/tag/v1.10.2611),
  which the add-on uses to read shader reflection data and to compile the shaders it patches. It is distributed under
  the LLVM Release License (University of Illinois/NCSA) and the MIT License, included in the package as
  `FF7RebirthMods/licenses/dxcompiler-LICENSE-LLVM.txt` and `dxcompiler-LICENSE-MIT.txt`.

The DXIL validator (`dxil.dll`) is **not** redistributed. If a user places it next to `dxcompiler.dll` themselves,
the Vegetation and Hair Fix part uses it as an additional validation step.

## NVIDIA DLSS SDK

NPC Motion's DLSS Ray Reconstruction (`NpcMotion/src/ray_reconstruction.cpp`, automatic with `RayReconstruction=-1`) is
built with the NGX headers of NVIDIA's [DLSS SDK](https://github.com/NVIDIA/DLSS) v310.9.16, which the build fetches
(`tools/fetch_dlss_sdk.ps1`); they are not part of this repository. This software contains source code provided by
NVIDIA Corporation. The portions of the SDK compiled into the add-on remain under the NVIDIA RTX SDKs License, not the
MIT License, included in the package as `FF7RebirthMods/licenses/dlss-sdk-LICENSE.txt`. No NVIDIA library is
redistributed: Ray Reconstruction runs the game's own DLSS library.

NVIDIA, the NVIDIA logo and DLSS are trademarks and/or registered trademarks of NVIDIA Corporation in the U.S. and
other countries.
