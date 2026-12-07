// FF7 Rebirth Frame Limit as an add-on of its own: the DllMain that loads its one part (src/addon.cpp;
// docs/one-addon.md, step 3b), and its name and description for ReShade's add-on list.
// SPDX-License-Identifier: MIT

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#define ImTextureID ImU64
#include <imgui.h>
#include <reshade.hpp>

#include "common/addon.hpp"

extern "C" __declspec(dllexport) const char* NAME = "FF7 Rebirth Frame Limit";
extern "C" __declspec(dllexport) const char* DESCRIPTION =
    "Replaces FINAL FANTASY VII REBIRTH's 30/60/90/120 limit on rendered frames with one limit on the frames the "
    "display shows, frame generation included, and keeps NVIDIA Reflex on also without frame generation.";

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
  return ff7r::PartsMain(module, reason, reserved, {&ff7r::parts::kFrameLimit});
}
