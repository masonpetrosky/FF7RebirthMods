// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "common/dxc.hpp"

namespace vegfix {

// How the dithered opacity test is rewritten.
//   new_threshold = threshold + (noise - 0.5) * dither_strength
// dither_strength = 0 gives a plain alpha test (no screen-door noise at all);
// threshold = 0.5 with dither_strength = 1 reproduces the game's original behaviour.
struct PatchOptions {
  float threshold = 0.5f;
  float dither_strength = 0.0f;

  bool operator==(const PatchOptions&) const = default;
  // The game's own test, which a patch would leave unchanged.
  bool original() const { return threshold == 0.5f && dither_strength == 1.0f; }
};

// True if a DXIL container holds `name` as a bitcode string, such as a resource name in its reflection
// data (the STAT part): the add-ons' shared search, remembered a container and name (common/dxc.hpp).
using ff7r::ContainsName;

struct PatchStats {
  int opacity_tests = 0;  // dithered opacity-mask comparisons that were rewritten
  int fade_tests = 0;     // dithered fade (LOD / camera fade) comparisons, left untouched
  int other_tests = 0;    // comparisons against other noise channels, left untouched
};

enum class PatchResult { kNotApplicable, kPatched, kFailed };

// Rewrites the disassembly of a pixel shader in place. Returns true if anything was patched.
bool PatchDisassembly(std::string& text, const PatchOptions& options, PatchStats* stats);

// Soft edges: the game's passes draw the solid core of a dithered material as a plain alpha test at
// `core_threshold`, and a fringe pass draws the same geometry once more with a variant of its G-buffer pixel
// shader. That variant keeps every fragment more opaque than `fade_from` (and the game's dithered fade) and writes
// four targets (their blend states are in the add-on):
//   SV_Target0  x = 1 for a core fragment      y = depth of a fringe fragment
//               z = depth of a core fragment   w = fringe opacity: the texture's opacity, faded in from fade_from
//                                                and meeting the core at 1 just below core_threshold
//   SV_Target1  the core's base colour, w = 1 for a core fragment
//   SV_Target2  fringe base colour times fringe opacity, w = fringe opacity
//   SV_Target3  1 for a fringe fragment
struct FringeOptions {
  float core_threshold = 0.5f;
  float fade_from = 0.25f;

  bool operator==(const FringeOptions&) const = default;
};

// Turns the disassembly of a dithered G-buffer pixel shader into its fringe variant. Returns false (with the
// reason) if the shader does not have the expected shape.
bool MakeFringeDisassembly(std::string& text, const FringeOptions& options, std::string* reason);

// Disassembles, patches, reassembles and signs DXIL using dxcompiler.dll (common/dxc.hpp). If dxil.dll is present
// next to it, every patched shader is additionally checked by the official validator.
class DxilPatcher {
 public:
  // Loads dxcompiler.dll (required) and dxil.dll (optional) from the given directory.
  bool Initialize(const std::filesystem::path& dll_directory, std::string* error) {
    return dxc_.Initialize(&dll_directory, 1, error);
  }
  // From the first of the folders that has it.
  bool Initialize(const std::filesystem::path* folders, size_t count, std::string* error) {
    return dxc_.Initialize(folders, count, error);
  }
  bool initialized() const { return dxc_.initialized(); }
  bool validating() const { return dxc_.validating(); }
  const ff7r::Dxc& dxc() const { return dxc_; }

  PatchResult Patch(const void* code, size_t size, const PatchOptions& options, std::vector<uint8_t>* patched,
                    PatchStats* stats, std::string* error) const;
  // The fringe variant of a dithered G-buffer pixel shader (see FringeOptions).
  PatchResult MakeFringe(const void* code, size_t size, const FringeOptions& options, std::vector<uint8_t>* fringe,
                         std::string* error) const;

 private:
  ff7r::Dxc dxc_;
};

}  // namespace vegfix
