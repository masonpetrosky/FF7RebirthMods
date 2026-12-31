// Interfaces between ReShade registration, pipeline patching and soft-edge command recording.
// SPDX-License-Identifier: MIT
#pragma once

#include <windows.h>
#define ImTextureID ImU64
#include <imgui.h>

#include <array>
#include <atomic>
#include <filesystem>
#include <memory>
#include <reshade.hpp>
#include <string>
#include <vector>

#include "common/addon.hpp"
#include "common/layouts.hpp"
#include "dxil_patcher.hpp"
#include "recordings.hpp"
#include "soft_edges.hpp"

namespace vegfix::runtime {
using namespace reshade::api;
namespace fs = std::filesystem;
using ShaderCode = std::shared_ptr<const std::vector<uint8_t>>;
// Characters (Unreal's GPU-skinned meshes: hair, fur, clothing) and scenery (everything else) have
// separate settings.
enum Group { kCharacters, kScenery, kGroupCount };
constexpr const char* kGroupNames[kGroupCount] = {"character", "scenery"};
constexpr uint64_t kSnapshotRequestPresents = 32;
// The pipeline that fills the layers, and the one for what the pipeline's own draw leaves visible (0: none).
using LayerPipelines = std::array<uint64_t, 2>;
// Where the fog pass's pixel shader finds the camera's jitter, this frame's and the last's: in the engine's View
// buffer. That draw's own View is the frame's that the blend after it belongs to; one read at another draw, on
// another thread, may be the next frame's. Unknown until the worker has looked into the shader.
struct FogView {
  ff7r::Binding view;
  uint32_t jitter = 0;  // View_TemporalAAJitter: byte offset
  bool known = false;
};
struct Bound {
  uint64_t clone = 0;
  LayerPipelines layers = {};
  bool fog = false;
  FogView fog_view;
};

extern ff7r::Part g_part;
extern std::atomic<uint64_t> g_presents;
extern std::atomic<bool> g_active, g_soft_enabled, g_soft_active, g_soft_later, g_soft_jitter;
extern std::atomic<uint32_t> g_soft_debug;
extern std::atomic<float> g_soft_tune[SoftEdges::Settings::kTunes];

struct PatchStatus {
  size_t sources[kGroupCount]{};
  size_t clones, layers, queued, clone_failures, layer_failures, dumped;
  std::string last_trace;
};
struct ShaderStatus {
  size_t dithered, failures, checked, layer_failures;
  std::string error;
};
struct SoftStatus {
  bool available;
  uint32_t draws, blends;
  std::string error;
};

int64_t NowMs();
std::wstring ReadIniString(const char* key, const wchar_t* fallback);
ShaderCode ReadFile(const fs::path& path);
void InitializeShaders(const PatchOptions (&options)[kGroupCount], bool soft);
ShaderStatus ReadShaderStatus();
void SetDumpShaders(bool dump);
void RegisterPipelines(bool dump);
void StartPatching();
void StopPatching(device* dev, bool last);
void ApplyOptions(Group group, const PatchOptions& options);
void PresentPatches(bool request_trace);
void RequestTrace();
PatchStatus ReadPatchStatus();
void PinPipelines(uint64_t original, Bound& known, Recording& use);
Bound LookupPipeline(command_list* list, uint64_t handle, pipeline_stage stages);
void CountTraceDraw(command_list* list);
void RegisterComposition();
void InitComposition(device* dev);
void StopComposition(device* dev);
void SoftEdgesHousekeeping(device* dev);
void ReportHistory();
void ReloadResolve();
SoftStatus ReadSoftStatus();
}  // namespace vegfix::runtime

extern "C" __declspec(dllexport) int FF7VH_ColorBeforeSoftEdges(int format, void** texture, void** scene);
extern "C" __declspec(dllexport) int FF7VH_AcquireColorBeforeSoftEdges(int format, void** texture, void** scene);
