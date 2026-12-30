// Skin pipeline recognition and shader reflection.
// SPDX-License-Identifier: MIT

#include "skin_shaders.hpp"

#include <windows.h>
#include <d3d12.h>

#include <filesystem>
#include <optional>
#include <shared_mutex>
#include <unordered_map>

#include "common/recent.hpp"
#include "motion_runtime.hpp"

using namespace reshade::api;

namespace npcmotion::runtime {
namespace {
namespace fs = std::filesystem;

constexpr char kCurrentBones[] = "BoneMatrices";
// The world's clock, looked up apart too: whether the world stood still while the camera was elsewhere.
const char* const kViewTime[1] = {"View_GameTime"};
// The frame's number, in every View of a frame the same: whose a draw is.
const char* const kViewFrame[1] = {"View_FrameNumber"};
constexpr char kPreviousBones[] = "PreviousBoneMatrices";

ff7r::Dxc g_reflection;
std::string g_reflection_error;

std::shared_mutex g_pipelines_mutex;
std::unordered_map<uint64_t, SkinRegisters> g_skin_pipelines;
// Whether a pipeline is one of them, as each thread knows it. (Who changes the map says so: Skins::Changed.)
using Skins = ff7r::Recent<struct SkinPipelines, bool>;
// Vertex shaders seen so far, by a hash of their bytecode (many pipelines share one): registers, or none.
std::mutex g_shaders_mutex;
std::unordered_map<uint64_t, std::optional<SkinRegisters>> g_shaders;
// Where the View keeps its values, from the first shader that told all of it: the buffer is the engine's, the same for
// every shader. Null until then.
std::atomic<const SkinRegisters*> g_view_places{nullptr};
std::atomic<size_t> g_reflection_failures{0};

// ---------------------------------------------------------------------------------------------
// Pipelines

uint64_t Fnv1a(const void* data, size_t size) {
  const auto* bytes = static_cast<const uint8_t*>(data);
  uint64_t hash = 0xCBF29CE484222325ull;
  for (size_t i = 0; i < size; ++i) hash = (hash ^ bytes[i]) * 0x100000001B3ull;
  return hash ^ size;
}

bool Contains(const void* data, size_t size, const char* text) {
  const size_t length = strlen(text);
  const auto* bytes = static_cast<const char*>(data);
  for (size_t i = 0; i + length <= size; ++i)
    if (bytes[i] == text[0] && memcmp(bytes + i, text, length) == 0) return true;
  return false;
}

std::optional<SkinRegisters> InspectVertexShader(const shader_desc& vs) {
  const uint64_t hash = Fnv1a(vs.code, vs.code_size);
  {
    std::lock_guard lock(g_shaders_mutex);
    if (const auto it = g_shaders.find(hash); it != g_shaders.end()) return it->second;
  }
  std::optional<SkinRegisters> result;
  // The resource names are in the DXIL metadata, so most shaders are ruled out without reflection.
  if (Contains(vs.code, vs.code_size, kPreviousBones)) {
    const ff7r::Dxc::Scope shared_parse;  // the questions below: one parse of the shader by dxcompiler
    SkinRegisters regs;
    if (g_reflection.FindPair(vs.code, vs.code_size, kCurrentBones, kPreviousBones, &regs.current, &regs.previous)) {
      regs.has_view = g_reflection.FindConstants(vs.code, vs.code_size, "View", kViewVariables,
                                                 std::size(kViewVariables), &regs.view, regs.view_offsets);
      ff7r::Binding matrices;
      regs.has_matrices = regs.has_view &&
                          g_reflection.FindConstants(vs.code, vs.code_size, "View", kViewMatrices,
                                                     std::size(kViewMatrices), &matrices, regs.matrix_offsets) &&
                          matrices.reg == regs.view.reg && matrices.space == regs.view.space;
      ff7r::Binding time;
      regs.has_time =
          regs.has_view &&
          g_reflection.FindConstants(vs.code, vs.code_size, "View", kViewTime, 1, &time, &regs.time_offset) &&
          time.reg == regs.view.reg && time.space == regs.view.space;
      ff7r::Binding frame;
      regs.has_frame =
          regs.has_view &&
          g_reflection.FindConstants(vs.code, vs.code_size, "View", kViewFrame, 1, &frame, &regs.frame_offset) &&
          frame.reg == regs.view.reg && frame.space == regs.view.space;
      result = regs;
      if (regs.has_matrices && regs.has_frame) {
        static SkinRegisters places;
        static std::once_flag once;
        std::call_once(once, [&] {
          places = regs;
          g_view_places.store(&places, std::memory_order_release);
        });
      }
    } else ++g_reflection_failures;
  }
  std::lock_guard lock(g_shaders_mutex);
  g_shaders.emplace(hash, result);
  return result;
}

void OnInitPipeline(device*, pipeline_layout, uint32_t subobject_count, const pipeline_subobject* subobjects,
                    pipeline pipeline) {
  for (uint32_t i = 0; i < subobject_count; ++i) {
    if (subobjects[i].type != pipeline_subobject_type::vertex_shader) continue;
    const auto* vs = static_cast<const shader_desc*>(subobjects[i].data);
    if (vs == nullptr || vs->code == nullptr || vs->code_size == 0) return;
    if (const std::optional<SkinRegisters> regs = InspectVertexShader(*vs)) {
      std::unique_lock lock(g_pipelines_mutex);
      g_skin_pipelines[pipeline.handle] = *regs;
      Skins::Changed();
    }
    return;
  }
}

void OnDestroyPipeline(device*, pipeline pipeline) {
  std::unique_lock lock(g_pipelines_mutex);
  if (g_skin_pipelines.erase(pipeline.handle) != 0) Skins::Changed();
}

}  // namespace

void InitializeReflection() {
  const auto& dir = g_part.folder;
  // What our parts ask of the game's shaders, kept from one game start to the next (common/dxc.hpp).
  if (const std::string kept = ff7r::KeepAnswers(g_part.files); !kept.empty())
    g_part.Log(reshade::log::level::info, kept);
  // The Vegetation and Hair Fix ships the same dxcompiler.dll; before its 0.3.0 it was called the Vegetation Fix, and
  // before 0.2.0 the Hair Fix.
  const fs::path dll_dirs[] = {g_part.files, dir / "FF7RebirthNpcMotion", dir / "FF7RebirthVegetationAndHairFix",
                               dir / "FF7RebirthVegetationFix", dir / "FF7RebirthHairFix"};
  if (g_reflection.Initialize(dll_dirs, std::size(dll_dirs), &g_reflection_error))
    g_part.Log(reshade::log::level::info,
               "Using " + g_reflection.path().string() + (g_enabled ? "; fix on." : "; fix off."));
  else g_part.Log(reshade::log::level::error, "Not working: " + g_reflection_error);
}

void RegisterSkinPipelines() {
  reshade::register_event<reshade::addon_event::init_pipeline>(OnInitPipeline);
  reshade::register_event<reshade::addon_event::destroy_pipeline>(OnDestroyPipeline);
}

size_t ReflectionFailures() {
  return g_reflection_failures.load();
}
const char* ReflectionError() {
  return g_reflection.initialized() ? nullptr : g_reflection_error.c_str();
}
const SkinRegisters* ViewPlaces() {
  return g_view_places.load(std::memory_order_acquire);
}

size_t PipelineCount() {
  std::shared_lock lock(g_pipelines_mutex);
  return g_skin_pipelines.size();
}

bool LookupSkin(uint64_t handle, SkinRegisters& registers) {
  if (!Skins::Of(handle, [&] {
        std::shared_lock lock(g_pipelines_mutex);
        return g_skin_pipelines.contains(handle);
      }))
    return false;
  std::shared_lock lock(g_pipelines_mutex);
  const auto it = g_skin_pipelines.find(handle);
  if (it == g_skin_pipelines.end()) return false;
  registers = it->second;
  return true;
}

}  // namespace npcmotion::runtime
