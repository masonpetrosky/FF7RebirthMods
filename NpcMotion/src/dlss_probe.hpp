// Hooks the game's calls into NGX (DLSS) for development and small corrections: logs what the game hands to DLSS
// when it creates and evaluates the super resolution feature (with the View values the frame was rendered with), and
// can pass the engine's pre-exposure, which the game leaves at 1.
// The game links NGX's static library, which resolves NVSDK_NGX_D3D12_CreateFeature and EvaluateFeature from the
// driver's _nvngx.dll and keeps the pointers in its data section; the hooks swap those pointers for wrappers.
// SPDX-License-Identifier: MIT

#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

namespace npcmotion::dlss_probe {

// View uniform buffer values of a frame, read at its first skinned draw, or in a frame without one at the first draw
// that fills the G-buffer.
struct ViewValues {
  uint32_t frame = 0;          // View_FrameNumber (the caller's own count where the shader has none)
  float jitter[4] = {};        // View_TemporalAAJitter: current xy, previous zw (clip units)
  float taa_params[4] = {};    // View_TemporalAAParams: index, sequence length, jitter in pixels
  float mip_bias = 0;          // View_MaterialTextureMipBias
  float pre_exposure = 0;      // View_PreExposure
  float sampler_bias[4] = {};  // View_TemporalSamplerBias: .y is the bias the game's materials sample with
  // For Ray Reconstruction (row major, row vectors), when the shader's reflection has them.
  float world_to_view[16] = {};  // Translation(View_PreViewTranslation) * View_TranslatedWorldToView
  float view_to_clip[16] = {};   // View_ViewToClipNoAA (unjittered)
  bool has_matrices = false;
  float world_time = -1;  // View_GameTime; negative: not in the shader's reflection
};

// Installs the hooks once NGX is loaded. `log_path` empty = no logging.
void Initialize(const std::filesystem::path& log_path, bool pass_pre_exposure);
// Puts the game's NGX pointers back and closes the log (before the add-on is unloaded).
void Shutdown();
void SetSrPreset(int setting);
int SrPreset();
bool enabled();  // DLSS hook requested
bool logging();  // the probe log is on
// Once per present, those of generated frames too: they tell nothing about the game's frames here.
void OnPresent(uint64_t present);
// Logs the next `evaluations` DLSS evaluations in full.
void Arm(uint32_t evaluations);
// Keeps a View's values for the evaluation of its frame, which finds them by its jitter.
void SetViewValues(const ViewValues& values);
// Whether the View of this frame and jitter (View_TemporalAAParams) is kept already.
bool HasViewValues(uint32_t frame, const float (&taa_params)[4]);
ViewValues LatestViewValues();
// The game's DLSS evaluations so far.
uint64_t Evaluations();
// Why the View values of a frame could not be read (counted, shown in the log).
enum class ViewFailure { kNoReflection, kNoRootParameter, kNotBound, kMapFailed, kCount };
void CountViewFailure(ViewFailure reason);
// Live console variables shown in the log (nullptr when not found).
void SetConsoleVariables(const int32_t* temporal_aa_samples, const int32_t* temporal_aa_method);
void SetPassPreExposure(bool pass);
bool pass_pre_exposure();
std::string Status();
// The DLSS mode and sizes of the game's latest evaluations, e.g. "Balanced: render 2259x1271 -> 3840x2160 (feature
// created for 2227x1253)".
std::string Mode();

}  // namespace npcmotion::dlss_probe
