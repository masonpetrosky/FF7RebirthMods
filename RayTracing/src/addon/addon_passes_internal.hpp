// Helpers shared across the add-on's pass-hook source files (addon_passes_env.cpp, addon_passes_gi.cpp,
// addon_passes_draws.cpp, addon_passes_lights.cpp). Not for other files.
// SPDX-License-Identifier: MIT

#pragma once

#include <type_traits>

#include "addon/addon_bindings.hpp"

namespace ff7rt::addon {

// In addon_passes_env.cpp.
// (Once a view. Its time is its own in the log; `then`: what the list's work after it counts as.)
void MarkPixels(ID3D12GraphicsCommandList* list, CommandListData& data, D3D12_GPU_DESCRIPTOR_HANDLE depth,
                D3D12_GPU_DESCRIPTOR_HANDLE gbuffer_a, D3D12_GPU_DESCRIPTOR_HANDLE gbuffer_b,
                D3D12_GPU_DESCRIPTOR_HANDLE gbuffer_c,  // none where the pass has none bound
                D3D12_GPU_VIRTUAL_ADDRESS view, const ff7rt::capture::Manager::SceneView& scene,
                ff7rt::capture::Manager::TimingKind then);
void JudgeFit(ID3D12GraphicsCommandList* list, CommandListData& data, D3D12_GPU_DESCRIPTOR_HANDLE depth,
              D3D12_GPU_VIRTUAL_ADDRESS view, const ff7rt::capture::Manager::SceneView& scene);
bool ReadUploaded(CommandListData& data, const buffer_range& range, size_t size, void* out);
void ViewIdentityOf(CommandListData& data, const buffer_range& range);
bool BoundEntry(device* dev, const ff7r::Layouts& layouts, const Bound& bound, shader_stage stage,
                const ff7r::Binding& b, bool unordered_access, D3D12_GPU_DESCRIPTOR_HANDLE* handle);
bool AtWaterDrawImpl(command_list* cmd_list, CommandListData& data, void (*issue_draw)(void*), void* ctx);
template <typename IssueDraw>
inline bool AtWaterDraw(command_list* cmd_list, CommandListData& data, IssueDraw&& issue_draw) {
  auto fn = [](void* p) { (*static_cast<std::remove_reference_t<IssueDraw>*>(p))(); };
  return AtWaterDrawImpl(cmd_list, data, fn, &issue_draw);
}

// In addon_passes_gi.cpp.
uint32_t FramesSinceCut(CommandListData& data, const buffer_range& view);
bool AtSampleGi(command_list* cmd_list, CommandListData& data, uint32_t x, uint32_t y, uint32_t z);
void AtCompositeDirect(command_list* cmd_list, CommandListData& data);
void AtComposite(command_list* cmd_list, CommandListData& data);
// The game's mist, where it is bound now (mist.hpp), for the ambient pass of the same view and frame.
void NoteMist(command_list* cmd_list, CommandListData& data);

// Lighting draw routing. Lamp collection and reconstruction have their own hooks.
void AtAoReader(command_list* cmd_list, CommandListData& data, bool dispatch);
// addon_passes_lamps.cpp
// Looks for what glows in the picture as the base pass left it (lamp_scan.hpp). `in` without its frame and camera.
void ScanForLamps(ID3D12GraphicsCommandList* list, const CommandListData& data, ff7rt::lamp_scan::Inputs in);
bool UpdateLamps(CommandListData& data, const buffer_range& view, D3D12_GPU_VIRTUAL_ADDRESS* address, uint32_t* count,
                 D3D12_GPU_VIRTUAL_ADDRESS* remap_address = nullptr, uint32_t* prev_count = nullptr,
                 bool camera_cut = false);
bool AtLightingDraw(command_list* cmd_list, CommandListData& data, const ff7rt::screen::DrawCall& draw,
                    bool* suppress_draw);
bool SkipShadow(command_list* cmd_list, CommandListData& data);
// addon_passes_guides.cpp
// The game's subsurface recombine draw: the draw issued here, then Ray Reconstruction's subsurface guide made from
// its inputs and its output (sss_guide.hpp). False when the guide is not wanted or cannot be made at this draw: the
// caller lets the game's draw through.
bool AtSubsurfaceDrawImpl(command_list* cmd_list, CommandListData& data, void (*issue_draw)(void*), void* ctx);
template <typename IssueDraw>
inline bool AtSubsurfaceDraw(command_list* cmd_list, CommandListData& data, IssueDraw&& issue_draw) {
  auto fn = [](void* p) { (*static_cast<std::remove_reference_t<IssueDraw>*>(p))(); };
  return AtSubsurfaceDrawImpl(cmd_list, data, fn, &issue_draw);
}

// Before the first pass of one of the game's blurs (PipelineInfo::blur), a draw or a dispatch: the colour it is about
// to read kept for Ray Reconstruction's guide (blur_guide.hpp), where that is wanted. The game's own call goes on.
void AtBlur(command_list* cmd_list, CommandListData& data);
bool AtGlare(command_list* cmd_list, CommandListData& data);

}  // namespace ff7rt::addon
