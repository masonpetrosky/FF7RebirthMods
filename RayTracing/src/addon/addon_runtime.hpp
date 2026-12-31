// Interfaces used by the device, frame and capture callbacks.
// SPDX-License-Identifier: MIT
#pragma once
#include <functional>

#include "addon/addon_state.hpp"
#include "gpu/frame_spikes.hpp"

namespace ff7rt::addon {

struct RuntimeSettings {
  double log_seconds = 10.0;
  bool capture_enabled = true;
  capture::Settings capture;
  fs::path dump_folder;
  int gpu_crash_report = 0;
  void Initialize();
};

class FileWriter;
std::string LightingDescription(lighting::Profile profile);
std::string ReadIniUtf8(const wchar_t* key);
std::function<bool()> CaptureSnapshot(const std::string& name);
bool CaptureGetToggle(const std::string& name, int* out);
bool CaptureSetToggle(const std::string& name, int value);
double Frequency();
void RecordFrameSpikes(FrameSpikes& spikes);
void ReportFrame(uint64_t shown, FrameSpikes& spikes, const RuntimeSettings& settings, FileWriter& files,
                 IDXGIAdapter3* adapter, bool scene_needed);

}  // namespace ff7rt::addon
