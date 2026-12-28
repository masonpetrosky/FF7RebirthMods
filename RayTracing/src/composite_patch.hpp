// Stage 5's way into the game's ambient composite (docs/plan.md, stage 5, "Where it enters"; Kalm 14568): its
// compute shader's DXIL disassembled, edited and assembled again (ff7r::Dxc::Disassemble and Assemble), as the
// Vegetation and Hair Fix patches the game's foliage shaders.
//
// The composite adds per pixel (diffuse + specular) x PreExposure to its output, its alpha lum(diffuse) x PreExposure,
// where diffuse = AO x multi-bounce x (AmbiguousLightB + m D_B) x the shading model's diffuse factor: D_B the probe
// light steered toward EnvironmentIrradianceB by luminance, m the View's environment light modifier (1 where a pixel's
// flag does not ask for it). The patch finds that product by the values it is made of, from the three resources it
// reads (EnvironmentIrradianceBTexture, AmbiguousLightBTexture, OutTextureColor), and refuses a shader of another
// shape.
//
// Stage 6 (docs/plan.md, "Reflections, the game form"): its specular is (AmbiguousLightA + R) x the specular occlusion
// x the shading model's specular factor, R the reflection captures blended toward ScreenSpaceReflectionsTexture in
// log space by SSR's alpha. With `reflections`, where SSR's alpha is our marker (more than 1.5; the game's SSR writes
// at most 1), R is SSR's colour (times OneOverPreExposure, as the composite reads SSR) plus (alpha - 2) x the captures'
// D (sky plus the broad part of a rough lobe). The capture and AmbiguousLightA keep the game's occlusion.
// Only the ray's colour uses max(occlusion, material AO), since it already tested visibility.
// Found by its structure, SSR's load and its scaling,
// the blend (FMax, Log, the fsub, the alpha's fmul, the fadd, Exp; the fsub's other side the Log of FMax(1e-9, D)), R's
// sum with AmbiguousLightA, that sum's product with the occlusion. SPDX-License-Identifier: MIT

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "common/dxc.hpp"

namespace ff7rt::composite {

enum class Mode {
  // Where B's alpha is our mark (2 or more; SampleGI writes 1 or 0), the diffuse irradiance is B's
  // colour as it is (pre-exposed, so times OneOverPreExposure, as the composite reads B) times the material's own AO
  // (its texture's: detail no ray of ours sees; an eye's is 1) with the game's multi-bounce factor for it, which is as
  // the game has it where its screen-space AO is open; with no m and no AO texture (our rays have that visibility); and
  // AmbiguousLightB with the game's factors. Elsewhere the game's, unchanged.
  //   To B comes what its alpha says of the artists' light (fill_mark.h), as the game shows that: their bake has one
  // colour for all sides, and the picture has that of the surroundings' pictures, between which and the bake the game
  // steers. So there the steering gets the bake's light back as SampleGI had it (in the colour of
  // EnvironmentIrradianceATexture, which has the same one), and the part of it that is meant goes to B's as it comes
  // out. Where m is under 1 (what the artists dim for a shot) it is not laid on ours: it is the least there is
  // (fill_light.hlsli, ShownDiffuse).
  kOurs,
  // Where B's alpha is our mark, B (times OneOverPreExposure) takes the place of the steered probe light D_B alone:
  // AO x multi-bounce x (AmbiguousLightB + m B), the AO the game's shaped one of the AO texture and the material's AO
  // (our probes' light treated as the game treats its own: stage 5's probes, docs/plan.md); elsewhere the game's.
  kProbes,
  // For the tests: the output written with the game's diffuse irradiance product (AO x multi-bounce x (AmbiguousLightB
  // + m D_B)) times PreExposure, alpha 1, in place of the composite's sum: B as kOurs wants it for the same light.
  kDebugDiffuse,
  // For the tests: the same with the sum before the AO and multi-bounce factor (AmbiguousLightB + m D_B), so a test
  // can tell the steering's part from the AO's.
  kDebugSum,
  // For the tests: the same with the material's own AO (what kOurs keeps) in every channel.
  kDebugMaterialAo,
  // For the tests: the same with the steered probe light D_B alone (what kProbes takes B for).
  kDebugProbeLight,
};

// The game's composite by the names it declares (a quick test on the container, before any disassembly).
bool IsComposite(const void* code, size_t size);

// Edits the composite's disassembly for `mode` (and, for kOurs and kProbes, with `reflections` the specular path);
// false, with the reason, when its shape is not the one known.
bool PatchText(std::string& text, Mode mode, std::string* why, bool reflections = false);

// Disassembled, patched and assembled again.
bool Patch(const ff7r::Dxc& dxc, const void* code, size_t size, Mode mode, std::vector<uint8_t>* patched,
           std::string* why, bool reflections = false);

}  // namespace ff7rt::composite
