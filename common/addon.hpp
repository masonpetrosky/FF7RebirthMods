// What every one of our add-ons does the same way, part by part (docs/one-addon.md, step 3b): each part's log lines,
// settings and keys (common/part.hpp), and the DllMain that registers the add-on with ReShade and loads and unloads
// its parts. Today each add-on is one part; the combined add-on (step 4) will be all of them in one file.
// The add-on includes <reshade.hpp> before this header, and <imgui.h> before that, with ImTextureID defined: ReShade
// sets up its overlay functions only when it sees ImGui.
// SPDX-License-Identifier: MIT
#pragma once

#ifndef RESHADE_API_VERSION
#error "include <reshade.hpp> (after <imgui.h>) before common/addon.hpp"
#endif
#ifndef IMGUI_VERSION_NUM
#error "include <imgui.h> (with ImTextureID defined) before <reshade.hpp> and common/addon.hpp"
#endif

#include <initializer_list>
#include <iterator>

#include "common/part.hpp"

namespace ff7r {

// What the add-on does for one of its parts as it loads and unloads (PartsMain).
struct PartEntry {
  Part* part;                             // pointed at the add-on file before `load`
  void (*load)(HMODULE module);           // after ReShade's register_addon: reads its settings, registers its events
                                          // and overlay
  void (*unload)();                       // before ReShade's unregister_addon, or null
  void (*unloaded)(bool process_ending);  // after it, or null: puts back what the part changed in the game's memory
};

// Our parts, in the order ReShade loads them as separate add-ons (by file name). Each is defined at the end of its
// part's addon.cpp.
namespace parts {
extern const PartEntry kAnisotropic;
extern const PartEntry kFrameLimit;
extern const PartEntry kNpcMotion;
extern const PartEntry kRayTracing;
extern const PartEntry kVegetationAndHairFix;
}  // namespace parts

// The add-on's DllMain: registers it with ReShade and loads its parts in the order given; at unload, unloads them in
// the reverse order, unregisters the add-on (which also drops every event it registered) and tells each part it has
// gone. ReShade unloads its add-ons with the device while the game keeps running (the game creates a device at
// startup only to destroy it again), so a part puts the game's memory back then for a later load to find it as the
// game has it; when the process ends (`process_ending`) that is not needed.
inline BOOL PartsMain(HMODULE module, DWORD reason, LPVOID reserved, std::initializer_list<const PartEntry*> parts) {
  switch (reason) {
    case DLL_PROCESS_ATTACH:
      if (!reshade::register_addon(module)) return FALSE;
      for (const PartEntry* entry : parts) {
        entry->part->Locate(module);
        entry->load(module);
      }
      break;
    case DLL_PROCESS_DETACH:
      for (auto entry = std::rbegin(parts); entry != std::rend(parts); ++entry)
        if ((*entry)->unload != nullptr) (*entry)->unload();
      reshade::unregister_addon(module);
      for (auto entry = std::rbegin(parts); entry != std::rend(parts); ++entry)
        if ((*entry)->unloaded != nullptr) (*entry)->unloaded(reserved != nullptr);
      break;
  }
  return TRUE;
}

}  // namespace ff7r
