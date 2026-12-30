// Vertex shader bindings used by the motion and view callbacks.
// SPDX-License-Identifier: MIT
#pragma once

#include <iterator>

#include "common/dxc.hpp"

namespace npcmotion::runtime {
inline constexpr const char* kViewVariables[5] = {"View_TemporalAAJitter", "View_TemporalAAParams",
                                                  "View_MaterialTextureMipBias", "View_PreExposure",
                                                  "View_TemporalSamplerBias"};
// Ray Reconstruction's view matrices, looked up separately: a shader without them keeps the values above.
// WorldToView = Translation(PreViewTranslation) * TranslatedWorldToView (Unreal's GetViewMatrix()), and ViewToClipNoAA
// is the unjittered projection matrix (Unreal's GetProjectionNoAAMatrix()), matching NVIDIA's official UE DLSS-RR
// plugin.
inline constexpr const char* kViewMatrices[3] = {"View_TranslatedWorldToView", "View_ViewToClipNoAA",
                                                 "View_PreViewTranslation"};
// Graphics pipelines whose vertex shader reads PreviousBoneMatrices, with the registers of both bone buffers.
struct SkinRegisters {
  ff7r::Binding current, previous;
  // The View uniform buffer and the byte offsets of the values the DLSS hooks read (kViewVariables order).
  ff7r::Binding view;
  uint32_t view_offsets[std::size(kViewVariables)] = {};
  bool has_view = false;
  uint32_t matrix_offsets[std::size(kViewMatrices)] = {};  // in the same View buffer
  bool has_matrices = false;
  uint32_t time_offset = 0;
  bool has_time = false;
  uint32_t frame_offset = 0;
  bool has_frame = false;
};

bool LookupSkin(uint64_t handle, SkinRegisters& registers);
const SkinRegisters* ViewPlaces();

}  // namespace npcmotion::runtime
