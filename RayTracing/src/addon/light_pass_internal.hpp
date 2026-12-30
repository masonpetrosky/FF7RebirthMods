// Shared declarations for lighting hooks. Pass state belongs to each implementation.
// SPDX-License-Identifier: MIT
#pragma once
#include "addon/addon_passes_internal.hpp"
#include "gpu/gpu_crash.hpp"

namespace ff7rt::addon {
const buffer_range* PixelConstants(const CommandListData& data, const ff7r::Layouts* layouts, const ff7r::Binding& b);
ID3D12Resource* PlainTarget(device* dev, uint64_t rtv);
void SaveLightGraphics(const CommandListData& data, ff7rt::screen::GameState* out_game);
// Prepares inputs, game state, TLAS scene and SceneFit verdict at a light draw (shared by AO, sun, Tier 1 local shadow
// and Tier 2 unshadowed local shadow). On true, AtLightDraw has started pass timing (caller must finish with
// g_manager.AtPassDone and Mark(kBackToGame)). `judge_only`: the scene and its verdict alone, which ask the draw for
// its scene depth and View and no more (a shadow's projection has no G-buffers).
bool PrepareLightPass(command_list* cmd_list, CommandListData& data, ff7rt::screen::Inputs& in,
                      ff7rt::capture::Manager::TimingKind timing, ff7rt::screen::GameState* out_game, std::string* why,
                      bool judge_only = false);
bool PassAtLightDraw(command_list* cmd_list, CommandListData& data, ff7rt::screen::Inputs& in,
                     ff7rt::capture::Manager::TimingKind timing, gpu_crash::Marker marker, std::string* why);
bool NoteLamp(command_list* cmd_list, CommandListData& data, ff7rt::lamps::GameUniforms* out_uniforms,
              ff7rt::lamps::Lamp* out_lamp);
bool AtLocalLight(command_list* cmd_list, CommandListData& data, bool have_lamp,
                  const ff7rt::lamps::GameUniforms& uniforms, const ff7rt::lamps::Lamp& lamp,
                  const ff7rt::screen::DrawCall* indexed_draw);
void ResetLocalLights();
void ResetLampCollection();
void ResetReconstructionGuides();
}  // namespace ff7rt::addon
