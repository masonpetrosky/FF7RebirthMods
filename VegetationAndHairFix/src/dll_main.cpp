// FF7 Rebirth Vegetation and Hair Fix as an add-on of its own: the DllMain that loads its one part (src/addon.cpp;
// docs/one-addon.md, step 3b), and its name and description for ReShade's add-on list.
// SPDX-License-Identifier: MIT

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#define ImTextureID ImU64
#include <imgui.h>
#include <reshade.hpp>

#include "common/addon.hpp"

extern "C" __declspec(dllexport) const char* NAME = "FF7 Rebirth Vegetation and Hair Fix";
extern "C" __declspec(dllexport) const char* DESCRIPTION =
    "Removes the dithered (screen-door) transparency of trees, grass and other foliage in FINAL FANTASY VII "
    "REBIRTH so DLSS, DLAA and FSR resolve it cleanly, and gives hair and fur soft, blended edges.";

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
  return ff7r::PartsMain(module, reason, reserved, {&ff7r::parts::kVegetationAndHairFix});
}
