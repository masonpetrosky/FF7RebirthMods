# Third-party notices

FF7 Rebirth Ray Tracing is MIT licensed (see `LICENSE` at the repository's root). It includes the following
third-party components, from the repository's `third_party/` (shared by all our add-ons).

## ReShade add-on headers and descriptor tracking

`third_party/reshade/` — Copyright (C) 2014 Patrick Mours. BSD 3-Clause License, see
`third_party/reshade/LICENSE.md`. <https://github.com/crosire/reshade>

The repository's `common/layouts.{hpp,cpp}` (shared by our add-ons) are adapted from ReShade's
`examples/utils/descriptor_tracking` —
Copyright (C) 2021 Patrick Mours, BSD-3-Clause OR MIT.

ReShade itself is not redistributed; users install it separately.

## Dear ImGui header

`third_party/imgui/` — Copyright (c) 2014-2025 Omar Cornut. MIT License, see
`third_party/imgui/LICENSE.txt`. <https://github.com/ocornut/imgui>

## DirectX Shader Compiler

`third_party/dxc/DxilHash.{h,cpp}` (the DXIL container hash, to sign the shaders the add-on patches) — from the
[DirectX Shader Compiler](https://github.com/microsoft/DirectXShaderCompiler), University of Illinois/NCSA Open
Source License, see `third_party/dxc/LICENSE.TXT`.

At run time the add-on reads shader reflection data with `dxcompiler.dll` from the official DirectX Shader Compiler
release (LLVM Release License and MIT License), which it finds in its own folder, NPC Motion's or the Vegetation and
Hair Fix's. The add-on has no
release yet; a release will ship that DLL with its licence files as NPC Motion's does.
