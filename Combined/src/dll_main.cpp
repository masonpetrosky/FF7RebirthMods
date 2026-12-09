// FF7RebirthMods.addon64: our FINAL FANTASY VII REBIRTH add-ons as one (docs/one-addon.md, step 4). The parts load
// in the order ReShade loads them as separate add-ons (by file name), so every event runs in the order it did;
// their settings are FF7RebirthMods.ini, each in its own section, taken over from their old inis at the first start
// (ff7r::CombinedMain, common/addon.hpp).
// SPDX-License-Identifier: MIT

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#define ImTextureID ImU64
#include <imgui.h>

#include <reshade.hpp>

#include "common/addon.hpp"

extern "C" __declspec(dllexport) const char* NAME = "FF7 Rebirth Mods";
extern "C" __declspec(dllexport) const char* DESCRIPTION =
    "Our FINAL FANTASY VII REBIRTH mods in one add-on: NPC Motion (motion vectors for characters whose animation the "
    "game skipped, DLSS settings and Ray Reconstruction), the Vegetation and Hair Fix (no dithered foliage, soft-edged "
    "hair and fur), 16x anisotropic filtering, the frame limit on shown frames, ray-traced lighting, and the "
    "Streaming Fix (no long frames while textures stream in).";

namespace {

// The add-on's own log lines and settings: FF7RebirthMods.ini, section [FF7RebirthMods].
ff7r::Part g_own("Mods", "FF7RebirthMods", "");

}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
  return ff7r::CombinedMain(
      module, reason, reserved, g_own,
      {&ff7r::parts::kAnisotropic, &ff7r::parts::kFrameLimit, &ff7r::parts::kNpcMotion, &ff7r::parts::kRayTracing,
       &ff7r::parts::kStreamingFix, &ff7r::parts::kVegetationAndHairFix});
}
