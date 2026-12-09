// FF7 Rebirth Streaming Fix as an add-on of its own: the DllMain that loads its one part (src/addon.cpp;
// docs/one-addon.md, step 3b), and its name and description for ReShade's add-on list.
// SPDX-License-Identifier: MIT

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#define ImTextureID ImU64
#include <imgui.h>
#include <reshade.hpp>

#include "common/addon.hpp"

extern "C" __declspec(dllexport) const char* NAME = "FF7 Rebirth Streaming Fix";
extern "C" __declspec(dllexport) const char* DESCRIPTION =
    "Ends the long frames FINAL FANTASY VII REBIRTH has while it streams textures in: the engine keeps its upload "
    "pages instead of creating them again at every burst.";

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
  return ff7r::PartsMain(module, reason, reserved, {&ff7r::parts::kStreamingFix});
}
