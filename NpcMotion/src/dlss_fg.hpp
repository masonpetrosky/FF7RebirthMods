// Hooks the game's NVIDIA Streamline DLSS Frame Generation (DLSS-G) calls to inspect tagged buffers
// (HUDLessColor, UIColorAndAlpha, UIAlpha, Depth, MotionVectors), enable DLSS-G Preset B
// (User Interface Recomposition: sl::DLSSGOptions::enableUserInterfaceRecomposition = eTrue),
// and in HDR mode extract full 8-bit UI opacity from FF7 Rebirth's Slate CompositeSDRTexture (B8G8R8A8)
// into a single-channel R8_UNORM kBufferTypeUIAlpha buffer (fixing the game's 2-bit R10G10B10A2_UNORM UI alpha).
// SPDX-License-Identifier: MIT

#pragma once

#include <cstdint>
#include <string>

namespace npcmotion::dlss_fg {

using LogFn = void (*)(int level, const char* text);
// Enters the guard and returns one reference to the native list, or null if we cannot restore the game's state.
using BeginDispatchFn = void* (*)(void* cmd_buf);
using EndDispatchFn = void (*)(void* cmd_buf, void* unwrapped_cmd);

void SetLogger(LogFn logger);
void SetDispatchHooks(BeginDispatchFn begin_fn, EndDispatchFn end_fn, uint64_t (*serial)(void*));
void Initialize(bool enable_preset_b, bool enable_hdr_ui_alpha, bool log_tags);
void Shutdown();
void OnPresent(uint64_t frame);
int DynamicFg(int target, bool* vsync);
int AdaptiveFg(int ceiling, int multiplier, int* maximum, int* applied, bool* vsync);
#ifdef FF7_MARKER_TRIAL
bool TrialSlate(const void* res, uint64_t& epoch, uint32_t& rate);
#endif
void EndRecording(uint64_t serial, bool submitted);
void OnClearRtv(uint64_t serial, void* d3d12_resource, const float color[4]);
void OnBarrier(void* commands, const void* d3d12_resource, uint32_t old_d3d12_state, uint32_t new_d3d12_state);

void SetPresetB(bool enable);
bool preset_b();
bool can_request_ui();
void SetHdrUiAlpha(bool enable);
bool hdr_ui_alpha();
std::string Status();

}  // namespace npcmotion::dlss_fg
