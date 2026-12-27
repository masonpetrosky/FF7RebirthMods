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

// A layer of soft edges: the samples that keep the fragments more opaque than the threshold.
struct Layer {
  float threshold = 0.0f;
  uint32_t samples = 1;
};

// Soft edges: the game's geometry is drawn once more with a variant of its G-buffer pixel shader that keeps every
// fragment more opaque than the first layer's threshold (and the game's dithered fade) and writes two targets:
//   SV_Target0   base colour, w = the texture's opacity
//   SV_Target1   the normal as the game's G-buffer A has it, w = 1 (the add-on blends its draw's ID in by it)
//   SV_Coverage  the samples of every layer the fragment is opaque enough for
// The layers come with rising thresholds.
// Turns the disassembly of a dithered G-buffer pixel shader into that variant. Returns false (with the reason) if the
// shader does not have the expected shape.
bool MakeLayersDisassembly(std::string& text, const std::vector<Layer>& layers, std::string* reason);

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
  // The layers' variant of a dithered G-buffer pixel shader (see MakeLayersDisassembly).
  PatchResult MakeLayers(const void* code, size_t size, const std::vector<Layer>& layers, std::vector<uint8_t>* variant,
                         std::string* error) const;

 private:
  ff7r::Dxc dxc_;
};

}  // namespace vegfix
