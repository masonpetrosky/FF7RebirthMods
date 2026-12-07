// FF7 Rebirth Ray Tracing as an add-on of its own: the DllMain that loads its one part (src/addon.cpp;
// docs/one-addon.md, step 3b).
// SPDX-License-Identifier: MIT

#include <windows.h>

#define ImTextureID ImU64
#include <imgui.h>
#include <reshade.hpp>

#include "common/addon.hpp"

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
  return ff7r::PartsMain(module, reason, reserved, {&ff7r::parts::kRayTracing});
}
