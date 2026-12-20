# Third-party notices

FF7 Rebirth NPC Motion is MIT licensed (see `LICENSE`). It includes or redistributes the following
third-party components.

## ReShade add-on headers and descriptor tracking

`third_party/reshade/` — Copyright (C) 2014 Patrick Mours. BSD 3-Clause License, see
`third_party/reshade/LICENSE.md`. <https://github.com/crosire/reshade>

`src/descriptor_mirror.{hpp,cpp}` and the repository's `common/layouts.{hpp,cpp}` are adapted from ReShade's
`examples/utils/descriptor_tracking` —
Copyright (C) 2021 Patrick Mours, BSD-3-Clause OR MIT.

ReShade itself is not redistributed; users install it separately.

## Dear ImGui header

`third_party/imgui/` — Copyright (c) 2014-2025 Omar Cornut. MIT License, see
`third_party/imgui/LICENSE.txt`. <https://github.com/ocornut/imgui>

## DirectX Shader Compiler

`third_party/dxc/DxilHash.{h,cpp}` (the DXIL container hash, in the shared `common/dxc.cpp` the add-on is built with)
— Copyright (C) Microsoft Corporation. University of Illinois/NCSA Open Source License, see
`third_party/dxc/LICENSE.TXT`.

Release packages include `dxcompiler.dll` from the official
[DirectX Shader Compiler v1.10.2611 release](https://github.com/microsoft/DirectXShaderCompiler/releases/tag/v1.10.2611),
which the add-on uses to read shader reflection data. It is distributed under the LLVM Release License
(University of Illinois/NCSA) and the MIT License, included in the package as
`FF7RebirthNpcMotion/licenses/dxcompiler-LICENSE-LLVM.txt` and `dxcompiler-LICENSE-MIT.txt`.

## NVIDIA DLSS SDK

NPC Motion's DLSS Ray Reconstruction (`NpcMotion/src/ray_reconstruction.cpp`, off unless `RayReconstruction=1`) is
built with the NGX headers of NVIDIA's [DLSS SDK](https://github.com/NVIDIA/DLSS) v310.9.16, which the build fetches
(`tools/fetch_dlss_sdk.ps1`); they are not part of this repository. This software contains source code provided by
NVIDIA Corporation. The portions of the SDK compiled into the add-on remain under the NVIDIA RTX SDKs License, not the
MIT License, included in the package as `FF7RebirthNpcMotion/licenses/dlss-sdk-LICENSE.txt`. No NVIDIA library is
redistributed: Ray Reconstruction runs the game's own DLSS library.

NVIDIA, the NVIDIA logo and DLSS are trademarks and/or registered trademarks of NVIDIA Corporation in the U.S. and
other countries.
