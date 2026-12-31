// SPDX-License-Identifier: MIT
#include <algorithm>
#include <fstream>
#include <memory>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>

#include "common/crc32.hpp"
#include "common/pipeline_recipe.hpp"
#include "common/recent.hpp"
#include "patch_worker.hpp"
#include "runtime.hpp"
#include "shader_cache.hpp"

namespace vegfix::runtime {

namespace {
std::atomic<bool> dump_shaders{false};
std::atomic<size_t> layer_build_failures{0};
struct PipelineInfo {
  uint64_t serial = 0;  // distinguishes a pipeline from a later one that reuses the same handle
  device* dev = nullptr;
  uint32_t ps_hash = 0;
  uint32_t rt_count = 0;
  format rt_formats[8] = {};
  format ds_format = format::unknown;
  bool blend0 = false;
  bool depth_write = false;
  bool depth_test = false;
};

// Pipelines.
struct Source {
  device* dev;
  uint64_t serial;
  uint32_t ps_hash;
  Group group;
  std::shared_ptr<ff7r::PipelineRecipe> recipe;
  const void* original_code;  // the game's pixel shader, owned by the recipe
  size_t original_size;
  bool dirty = false;
};
std::shared_mutex g_pipeline_mutex;
std::unordered_map<uint64_t, PipelineInfo> g_pipelines;  // every graphics pipeline with a pixel shader
std::unordered_map<uint64_t, Source> g_sources;   // pipelines with a dithered pixel shader, for (re)building clones
std::unordered_map<uint64_t, pipeline> g_clones;  // original pipeline -> patched clone
uint64_t g_next_serial = 1;
std::atomic<size_t> g_source_count[kGroupCount];
std::atomic<size_t> g_clone_count{0};
std::atomic<size_t> g_clone_failures{0};

// Soft edges. Character pipelines of the G-buffer pass get layer pipelines: the same draw with the layers' variant of
// the pixel shader, into SoftEdges' layers. The hair is put together from them right after the fog pass.
constexpr const char* kFogResourceName = "FogStruct_IntegratedScatteringVolumeATexture";
std::unordered_map<uint64_t, LayerPipelines> g_layer_pipelines;  // by the original pipeline (g_pipeline_mutex)
std::unordered_map<uint64_t, FogView> g_fog_pipelines;           // the fog pass (g_pipeline_mutex)
std::atomic<size_t> g_fog_count{0};
std::atomic<size_t> g_layer_count{0};
// What the three maps say of a pipeline, as each thread knows it. (Who changes one of them says so before letting go of
// the lock: Binds::Changed.)
using Binds = ff7r::Recent<struct PipelineMaps, Bound>;
// Background worker. Analysing and patching shaders and compiling the patched pipelines happens
// here, never on the game's own threads, so the game's pipeline creation is not slowed down.
struct Job {
  device* dev;
  uint64_t pipeline;
  uint64_t serial;
  uint32_t ps_hash;
  std::shared_ptr<ff7r::PipelineRecipe> recipe;
  const void* original_code;
  size_t original_size;
  size_t bytes = recipe->PayloadBytes();
};
std::atomic<size_t> stale_jobs{0};
ff7r::BlobPool g_blob_pool;
// Shader dumping (developer).
std::mutex g_dump_mutex;
std::unordered_set<uint32_t> g_dumped;
std::atomic<size_t> g_dump_count{0};

// One-frame draw trace (developer), used to find out which shaders draw what.
enum class TraceState { kIdle, kArmed, kCapturing };
std::atomic<TraceState> g_trace_state{TraceState::kIdle};
std::mutex g_trace_mutex;
struct TraceEntry {
  uint32_t draws = 0;
  uint32_t first_seq = 0;
};
std::unordered_map<command_list*, uint64_t> g_trace_current;
std::unordered_map<uint64_t, TraceEntry> g_trace_entries;
uint32_t g_trace_seq = 0;
std::string g_last_trace_file;

void Patch(Job& job);
// Device teardown stops the worker. A process exit can bypass that callback,
// so the DLL's static destructors must never join a thread under the loader lock.
PatchWorker<Job>& Worker() {
  using WorkerType = PatchWorker<Job>;
  static const auto release = [](WorkerType* instance) {
    if (!instance->Joinable()) delete instance;
  };
  static std::unique_ptr<WorkerType, decltype(release)> worker(new WorkerType(Patch), release);
  return *worker;
}

// Characters are drawn with Unreal's GPU-skinned vertex factories, whose vertex shaders read the
// BoneMatrices buffer. Everything else is scenery: Square Enix's mesh-shader environment renderer
// (trees, rocks, buildings), static props and particles.
Group Classify(const ff7r::PipelineRecipe& recipe) {
  const shader_desc* vs = recipe.vertex_shader();
  if (vs != nullptr && vs->code != nullptr && vegfix::ContainsName(vs->code, vs->code_size, "BoneMatrices"))
    return kCharacters;
  return kScenery;
}

// ---------------------------------------------------------------------------------------------
// Developer tools: shader dump and draw trace

const char* FormatName(format f) {
  switch (f) {
    case format::unknown:
      return "-";
    case format::r8g8b8a8_unorm:
      return "rgba8";
    case format::r8g8b8a8_unorm_srgb:
      return "rgba8_srgb";
    case format::b8g8r8a8_unorm:
      return "bgra8";
    case format::b8g8r8a8_unorm_srgb:
      return "bgra8_srgb";
    case format::r10g10b10a2_unorm:
      return "rgb10a2";
    case format::r11g11b10_float:
      return "r11g11b10f";
    case format::r16g16b16a16_float:
      return "rgba16f";
    case format::r16g16_float:
      return "rg16f";
    case format::r16g16_unorm:
      return "rg16";
    case format::r16_float:
      return "r16f";
    case format::r32_float:
      return "r32f";
    case format::r8_unorm:
      return "r8";
    case format::r8g8_unorm:
      return "rg8";
    case format::r32g32_float:
      return "rg32f";
    case format::d32_float:
      return "d32";
    case format::d32_float_s8_uint:
      return "d32s8";
    case format::d24_unorm_s8_uint:
      return "d24s8";
    case format::d16_unorm:
      return "d16";
    default:
      return nullptr;
  }
}

std::string FormatString(format f) {
  if (const char* name = FormatName(f)) return name;
  return "fmt" + std::to_string(static_cast<uint32_t>(f));
}

std::string DescribePipeline(const PipelineInfo& info) {
  std::string rts;
  for (uint32_t i = 0; i < info.rt_count; ++i) rts += (i ? "|" : "") + FormatString(info.rt_formats[i]);
  if (rts.empty()) rts = "none";
  return rts + "," + FormatString(info.ds_format) + "," + (info.depth_test ? "1" : "0") + "," +
         (info.depth_write ? "1" : "0") + "," + (info.blend0 ? "1" : "0");
}

void DumpShader(uint32_t hash, const shader_desc& desc, const PipelineInfo& info) {
  static std::atomic<size_t> pending{0};
  constexpr size_t budget = 16 * 1024 * 1024;
  if (desc.code_size > budget) return;
  {
    std::lock_guard lock(g_dump_mutex);
    if (pending.load() > budget - desc.code_size || !g_dumped.insert(hash).second) return;
    pending += desc.code_size;
  }
  // Release the byte budget even when a full diagnostic queue drops the job.
  std::shared_ptr<void> reservation(nullptr, [size = desc.code_size](void*) { pending -= size; });
  ff7r::Background().Post([hash, description = DescribePipeline(info), reservation,
                           bytes = std::string(static_cast<const char*>(desc.code), desc.code_size)] {
    std::error_code ec;
    const fs::path dir = g_part.files / "dump";
    fs::create_directories(dir, ec);
    const fs::path file = dir / (HashName(hash) + ".ps.cso");
    if (!fs::exists(file, ec)) {
      std::ofstream out(file, std::ios::binary);
      out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
    std::ofstream csv(dir / "pipelines.csv", std::ios::app);
    csv << HashName(hash) << "," << description << "\n";
    ++g_dump_count;
  });
}

}  // namespace
void CountTraceDraw(command_list* cmd_list) {
  if (g_trace_state.load(std::memory_order_relaxed) != TraceState::kCapturing) return;
  std::lock_guard lock(g_trace_mutex);
  auto current = g_trace_current.find(cmd_list);
  if (current == g_trace_current.end()) return;
  auto& entry = g_trace_entries[current->second];
  if (entry.draws++ == 0) entry.first_seq = g_trace_seq++;
}

namespace {
void WriteTrace() {
  struct Row {
    uint32_t seq;
    uint32_t draws;
    PipelineInfo info;
    bool known;
    bool cloned;
    const char* group;
  };
  std::vector<Row> rows;
  {
    std::lock_guard trace_lock(g_trace_mutex);
    std::shared_lock pipeline_lock(g_pipeline_mutex);
    for (const auto& [handle, entry] : g_trace_entries) {
      Row row{entry.first_seq, entry.draws, {}, false, g_clones.count(handle) != 0, "-"};
      if (auto it = g_pipelines.find(handle); it != g_pipelines.end()) {
        row.info = it->second;
        row.known = true;
      }
      if (auto it = g_sources.find(handle); it != g_sources.end()) row.group = kGroupNames[it->second.group];
      rows.push_back(row);
    }
    g_trace_entries.clear();
    g_trace_current.clear();
    g_trace_seq = 0;
  }
  ff7r::Background().Post([rows = std::move(rows)]() mutable {
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.seq < b.seq; });

    std::error_code ec;
    const fs::path dir = g_part.files / "traces";
    fs::create_directories(dir, ec);
    SYSTEMTIME t;
    GetLocalTime(&t);
    char name[64];
    snprintf(name, sizeof(name), "trace_%04d%02d%02d_%02d%02d%02d.csv", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute,
             t.wSecond);
    std::ofstream out(dir / name);
    out << "order,ps_hash,draws,rts,ds_format,depth_test,depth_write,blend0,patched,group\n";
    for (const auto& row : rows) {
      out << row.seq << "," << (row.known ? HashName(row.info.ps_hash) : std::string("none")) << "," << row.draws << ","
          << (row.known ? DescribePipeline(row.info) : std::string("?,?,?,?,?")) << "," << (row.cloned ? 1 : 0) << ","
          << row.group << "\n";
    }
    out.close();
    if (!out) return;
    {
      std::lock_guard lock(g_trace_mutex);
      g_last_trace_file = name;
    }
    g_part.Log(reshade::log::level::info, "Wrote draw trace " + (dir / name).string());
  });
}

// ---------------------------------------------------------------------------------------------
// Worker

void DestroyLayers(device* dev, const LayerPipelines& pipelines) {
  for (const uint64_t handle : pipelines)
    if (handle != 0) dev->destroy_pipeline({handle});
}

// The layer pipelines of a character pipeline in the G-buffer pass: the same draw with the layers' variant of its pixel
// shader into two targets (SoftEdges):
//   the layers         a sample each, nearest first by a depth buffer of their own (reversed Z), which it writes
//   the visible hair   the fragment at the scene's finished depth: the one the game's draw leaves visible
// The draw's ID comes in as the blend factor (SoftEdges::DrawId) into the second target's alpha, so that a layer takes
// its light from its own draw's pixels alone. All 0 if the shader has no such variant.
LayerPipelines CreateLayerPipelines(const Job& job) {
  LayerPipelines pipelines = {};
  const ShaderCode code = GetLayerShader(job.ps_hash, job.original_code, job.original_size);
  if (code == nullptr) return pipelines;
  for (const bool visible : {false, true}) {
    ff7r::PipelineRecipe recipe;
    if (!recipe.CopyFrom(job.recipe->layout(), job.recipe->count(), job.recipe->data(), g_blob_pool)) break;
    recipe.pixel_shader()->code = code->data();
    recipe.pixel_shader()->code_size = code->size();
    const format targets[vegfix::SoftEdges::kTargets] = {format::r8g8b8a8_unorm_srgb, format::r8g8b8a8_unorm};
    recipe.Set(pipeline_subobject_type::render_target_formats, targets, vegfix::SoftEdges::kTargets);
    blend_desc blend;
    blend.blend_enable[1] = true;
    blend.source_color_blend_factor[1] = blend_factor::one;
    blend.dest_color_blend_factor[1] = blend_factor::zero;
    blend.source_alpha_blend_factor[1] = blend_factor::constant_alpha;
    blend.dest_alpha_blend_factor[1] = blend_factor::zero;
    recipe.Set(pipeline_subobject_type::blend_state, &blend, 1);
    depth_stencil_desc depth;
    depth.depth_enable = true;
    depth.depth_write_mask = !visible;
    depth.depth_func = visible ? compare_op::equal : compare_op::greater;
    depth.stencil_enable = false;
    recipe.Set(pipeline_subobject_type::depth_stencil_state, &depth, 1);
    if (!visible) {
      const format depth_format = format::d32_float;
      recipe.Set(pipeline_subobject_type::depth_stencil_format, &depth_format, 1);
      const uint32_t samples = vegfix::SoftEdges::kLayers, all = UINT32_MAX;
      recipe.Set(pipeline_subobject_type::sample_count, &samples, 1);
      recipe.Set(pipeline_subobject_type::sample_mask, &all, 1);
    }
    pipeline made = {0};
    if (!job.dev->create_pipeline(recipe.layout(), recipe.count(), recipe.data(), &made)) break;
    pipelines[visible ? 1 : 0] = made.handle;
  }
  if (pipelines.back() == 0) {
    ++layer_build_failures;
    g_part.Log(reshade::log::level::warning,
               "Failed to create the soft-edge pipelines for pixel shader " + HashName(job.ps_hash));
    DestroyLayers(job.dev, pipelines);
    pipelines = {};
  }
  return pipelines;
}

void Enqueue(Job job) {
  if (!Worker().Push(std::move(job)) && Worker().Snapshot().rejected == 1)
    g_part.Log(reshade::log::level::warning, "Patch queue limit reached. Keeping existing pipelines for skipped jobs.");
}

// Called with the pipeline lock. Only sources that already passed the queue
// budget are eligible. A full queue keeps the source dirty until the next drain.
void RetryRebuilds();

bool QueueRebuild(uint64_t handle, Source& source) {
  source.dirty = !Worker().Push(
      {source.dev, handle, source.serial, source.ps_hash, source.recipe, source.original_code, source.original_size},
      RetryRebuilds);
  return !source.dirty;
}

void RetryRebuilds() {
  std::unique_lock lock(g_pipeline_mutex);
  for (auto& [handle, source] : g_sources)
    if (source.dirty && !QueueRebuild(handle, source)) break;
}

void ProcessJob(Job& job) {
  uint32_t rt_count = 0;
  {
    std::shared_lock lock(g_pipeline_mutex);
    auto it = g_pipelines.find(job.pipeline);
    if (it == g_pipelines.end() || it->second.serial != job.serial) {
      ++stale_jobs;
      return;
    }
    rt_count = it->second.rt_count;
  }

  const Group group = Classify(*job.recipe);

  const auto [options, generation] = CurrentOptions(group);
  ShaderCode replacement =
      GetPatchedShader(job.ps_hash, job.original_code, job.original_size, group, options, generation);
  if (replacement == nullptr) return;

  // With the game's own test the original pipeline stays bound; the source is kept for other settings.
  pipeline clone = {0};
  if (!options.original()) {
    shader_desc* ps = job.recipe->pixel_shader();
    ps->code = replacement->data();
    ps->code_size = replacement->size();
    if (!job.dev->create_pipeline(job.recipe->layout(), job.recipe->count(), job.recipe->data(), &clone)) {
      ++g_clone_failures;
      g_part.Log(reshade::log::level::warning,
                 "Failed to create patched pipeline for pixel shader " + HashName(job.ps_hash));
      return;
    }
  }

  pipeline previous = {0};
  {
    std::unique_lock lock(g_pipeline_mutex);
    auto it = g_pipelines.find(job.pipeline);
    if (it == g_pipelines.end() || it->second.serial != job.serial) {
      lock.unlock();
      if (clone.handle != 0)
        job.dev->destroy_pipeline(clone);  // the original went away while we were compiling; never bound
      return;
    }
    if (auto existing = g_clones.find(job.pipeline); existing != g_clones.end()) previous = existing->second;
    if (clone.handle != 0) g_clones[job.pipeline] = clone;
    else g_clones.erase(job.pipeline);
    g_clone_count = g_clones.size();
    Binds::Changed();
    const Source source = {job.dev, job.serial, job.ps_hash, group, job.recipe, job.original_code, job.original_size};
    if (g_sources.insert_or_assign(job.pipeline, source).second) ++g_source_count[group];
  }
  if (previous.handle != 0) job.dev->destroy_pipeline(previous);

  // Characters in the G-buffer pass (several render targets) also get their layer pipelines, once.
  if (group == kCharacters && rt_count >= 4) {
    {
      std::shared_lock lock(g_pipeline_mutex);
      if (g_layer_pipelines.count(job.pipeline) != 0) rt_count = 0;
    }
    const LayerPipelines layers = rt_count != 0 ? CreateLayerPipelines(job) : LayerPipelines{};
    if (layers.back() != 0) {
      std::unique_lock lock(g_pipeline_mutex);
      auto it = g_pipelines.find(job.pipeline);
      if (it == g_pipelines.end() || it->second.serial != job.serial) {
        lock.unlock();
        DestroyLayers(job.dev, layers);
        return;
      }
      g_layer_pipelines[job.pipeline] = layers;
      g_layer_count = g_layer_pipelines.size();
      Binds::Changed();
    }
  }

  // A settings change while this job ran may have queued its rebuilds before this pipeline was a source.

  if (generation != CurrentOptions(group).generation) {
    std::unique_lock lock(g_pipeline_mutex);
    auto it = g_sources.find(job.pipeline);
    if (it != g_sources.end() && it->second.serial == job.serial) QueueRebuild(job.pipeline, it->second);
  }
}

bool PendingFog(const Job& job) {
  const auto it = g_pipelines.find(job.pipeline);
  return it != g_pipelines.end() && it->second.serial == job.serial && g_fog_pipelines.contains(job.pipeline);
}

void FindFogView(const Job& job) {
  {
    std::shared_lock lock(g_pipeline_mutex);
    if (!PendingFog(job)) return;
  }
  const FogView found = InspectFog(job.original_code, job.original_size);
  if (!found.known) {
    g_part.Log(reshade::log::level::warning,
               "Soft edges: the fog pass (" + HashName(job.ps_hash) + ") does not name the camera's jitter.");
    return;
  }
  std::unique_lock lock(g_pipeline_mutex);

  if (!PendingFog(job)) return;
  g_fog_pipelines.at(job.pipeline) = found;
  Binds::Changed();
}

void Patch(Job& job) {
  FindFogView(job);
  ProcessJob(job);
  static size_t processed = 0;
  static int64_t reported_ms = 0;
  ++processed;
  if (!Worker().Pending() && NowMs() - reported_ms >= 30000) {
    reported_ms = NowMs();
    const auto peak = Worker().Snapshot();
    g_part.Log(reshade::log::level::info,
               "Patch queue peak " + std::to_string(peak.peak_jobs) + " jobs, " + std::to_string(peak.peak_bytes) +
                   " payload bytes, " + std::to_string(stale_jobs.load()) + " stale, " +
                   std::to_string(peak.cancelled) + " cancelled, " + std::to_string(peak.coalesced) + " coalesced, " +
                   std::to_string(peak.rejected) + " rejected.");
    g_part.Log(reshade::log::level::info,
               std::to_string(processed) +
                   " pipelines processed: " + std::to_string(g_source_count[kCharacters].load()) + " character and " +
                   std::to_string(g_source_count[kScenery].load()) + " scenery pipelines dithered, " +
                   std::to_string(g_clone_count.load()) + " patched pipelines live.");
  }
}
void OnInitPipeline(device* device, pipeline_layout layout, uint32_t subobject_count,
                    const pipeline_subobject* subobjects, pipeline pipeline) {
  const shader_desc* ps = nullptr;
  PipelineInfo info;
  for (uint32_t i = 0; i < subobject_count; ++i) {
    const auto& sub = subobjects[i];
    switch (sub.type) {
      case pipeline_subobject_type::pixel_shader:
        ps = static_cast<const shader_desc*>(sub.data);
        break;
      case pipeline_subobject_type::render_target_formats:
        info.rt_count = std::min<uint32_t>(sub.count, 8);
        for (uint32_t k = 0; k < info.rt_count; ++k) info.rt_formats[k] = static_cast<const format*>(sub.data)[k];
        break;
      case pipeline_subobject_type::depth_stencil_format:
        info.ds_format = *static_cast<const format*>(sub.data);
        break;
      case pipeline_subobject_type::blend_state:
        info.blend0 = static_cast<const blend_desc*>(sub.data)->blend_enable[0];
        break;
      case pipeline_subobject_type::depth_stencil_state: {
        const auto* ds = static_cast<const depth_stencil_desc*>(sub.data);
        info.depth_test = ds->depth_enable;
        info.depth_write = ds->depth_write_mask;
        break;
      }
      default:
        break;
    }
  }
  if (ps == nullptr || ps->code == nullptr || ps->code_size == 0) return;

  info.ps_hash = ff7r::Crc32(ps->code, ps->code_size);
  info.dev = device;
  if (dump_shaders) DumpShader(info.ps_hash, *ps, info);
  // The fog pass draws into the scene colour (one float target) and reads the integrated fog volumes.
  const bool fog = info.rt_count == 1 && info.rt_formats[0] == format::r16g16b16a16_float &&
                   vegfix::ContainsName(ps->code, ps->code_size, kFogResourceName);
  {
    std::unique_lock lock(g_pipeline_mutex);
    info.serial = g_next_serial++;
    g_pipelines[pipeline.handle] = info;
    if (fog) {
      g_fog_pipelines[pipeline.handle] = {};
      g_fog_count = g_fog_pipelines.size();
      Binds::Changed();
    }
  }
  // (The fog pass's shader, which needs no patch, goes to the worker all the same: FindFogView.)

  if (!fog && KnownUnpatchable(info.ps_hash)) return;

  // Pipelines that come out of an ID3D12PipelineLibrary cannot be modified in create_pipeline,
  // so every patched pipeline is a clone, built on the worker and bound in place of the original.
  auto recipe = std::make_shared<ff7r::PipelineRecipe>();
  if (!recipe->CopyFrom(layout, subobject_count, subobjects, g_blob_pool)) return;
  const shader_desc* copied_ps = recipe->pixel_shader();
  Enqueue({device, pipeline.handle, info.serial, info.ps_hash, recipe, copied_ps->code, copied_ps->code_size});
}

void OnDestroyPipeline(device* device, pipeline pipeline) {
  reshade::api::pipeline clone = {0};
  LayerPipelines layers = {};
  {
    std::unique_lock lock(g_pipeline_mutex);
    const size_t before = g_fog_pipelines.size() + g_clones.size() + g_layer_pipelines.size();
    if (auto it = g_pipelines.find(pipeline.handle); it != g_pipelines.end()) {
      Worker().Cancel(device, it->second.serial);
      g_pipelines.erase(it);
    }
    if (g_fog_pipelines.erase(pipeline.handle) != 0) g_fog_count = g_fog_pipelines.size();
    if (auto it = g_sources.find(pipeline.handle); it != g_sources.end()) {
      --g_source_count[it->second.group];
      g_sources.erase(it);
    }
    if (auto it = g_clones.find(pipeline.handle); it != g_clones.end()) {
      clone = it->second;
      g_clones.erase(it);
      g_clone_count = g_clones.size();
    }
    if (auto it = g_layer_pipelines.find(pipeline.handle); it != g_layer_pipelines.end()) {
      layers = it->second;
      g_layer_pipelines.erase(it);
      g_layer_count = g_layer_pipelines.size();
    }
    if (g_fog_pipelines.size() + g_clones.size() + g_layer_pipelines.size() != before) Binds::Changed();
  }
  // Submitted and open lists retain their own native references.
  if (clone.handle != 0) device->destroy_pipeline(clone);
  DestroyLayers(device, layers);
}

// Forgets the pipelines of a device that goes away while others stay, and destroys its clones.
void ForgetDevice(device* device) {
  std::vector<reshade::api::pipeline> clones;
  {
    std::unique_lock lock(g_pipeline_mutex);

    std::erase_if(g_fog_pipelines, [device](const auto& entry) {
      const auto it = g_pipelines.find(entry.first);
      return it != g_pipelines.end() && it->second.dev == device;
    });
    g_fog_count = g_fog_pipelines.size();
    std::erase_if(g_pipelines, [device](const auto& entry) { return entry.second.dev == device; });
    for (auto it = g_sources.begin(); it != g_sources.end();) {
      if (it->second.dev != device) {
        ++it;
        continue;
      }
      if (auto clone = g_clones.find(it->first); clone != g_clones.end()) {
        clones.push_back(clone->second);
        g_clones.erase(clone);
      }
      if (auto layers = g_layer_pipelines.find(it->first); layers != g_layer_pipelines.end()) {
        for (const uint64_t layer : layers->second) clones.push_back({layer});
        g_layer_pipelines.erase(layers);
      }
      --g_source_count[it->second.group];
      it = g_sources.erase(it);
    }
    g_clone_count = g_clones.size();
    g_layer_count = g_layer_pipelines.size();
    Binds::Changed();
  }

  Worker().Forget(device);
  for (auto clone : clones) device->destroy_pipeline(clone);
}

}  // namespace

void StopPatching(device* device, bool last) {
  if (!last) {
    ForgetDevice(device);
    return;
  }
  Worker().Stop();
  std::vector<reshade::api::pipeline> clones;
  {
    std::unique_lock lock(g_pipeline_mutex);
    for (const auto& [original, clone] : g_clones) clones.push_back(clone);
    for (const auto& [original, layers] : g_layer_pipelines)
      for (const uint64_t layer : layers) clones.push_back({layer});
    g_clones.clear();
    g_layer_pipelines.clear();
    g_fog_pipelines.clear();
    g_fog_count = 0;
    g_sources.clear();
    g_pipelines.clear();
    for (auto& count : g_source_count) count = 0;
    g_clone_count = 0;
    g_layer_count = 0;
    Binds::Changed();
  }
  for (auto clone : clones) device->destroy_pipeline(clone);
}

void StartPatching() {
  stale_jobs = 0;
  Worker().Start();
}

void SetDumpShaders(bool dump) {
  dump_shaders = dump;
}
void RegisterPipelines(bool dump) {
  dump_shaders = dump;
  reshade::register_event<reshade::addon_event::init_pipeline>(OnInitPipeline);
  reshade::register_event<reshade::addon_event::destroy_pipeline>(OnDestroyPipeline);
}

// Switches a group to new patch options and rebuilds its dithered pipelines with them.
void ApplyOptions(Group group, const vegfix::PatchOptions& options) {
  if (!ChangeOptions(group, options)) return;
  size_t count = 0;
  {
    std::unique_lock lock(g_pipeline_mutex);
    for (auto& [handle, source] : g_sources) {
      if (source.group != group) continue;
      ++count;
      QueueRebuild(handle, source);
    }
  }
  g_part.Log(reshade::log::level::info,
             "Rebuilding " + std::to_string(count) + " " + kGroupNames[group] + " pipelines with new settings.");
}

// A worker can swap the clone between a thread-local lookup and this bind.
// Re-read the positive result and acquire every native reference under the map lock.
void PinPipelines(uint64_t original, Bound& known, Recording& use) {
  std::shared_lock lock(g_pipeline_mutex);
  const auto clone = g_clones.find(original);
  const auto layers = g_layer_pipelines.find(original);
  known.clone = clone == g_clones.end() ? 0 : clone->second.handle;
  known.layers = layers == g_layer_pipelines.end() ? LayerPipelines{} : layers->second;
  use.Keep(reinterpret_cast<ID3D12PipelineState*>(known.clone));
  for (auto handle : known.layers) use.Keep(reinterpret_cast<ID3D12PipelineState*>(handle));
}

Bound LookupPipeline(command_list* cmd_list, uint64_t handle, pipeline_stage stages) {
  if (g_trace_state.load(std::memory_order_relaxed) == TraceState::kCapturing) {
    std::lock_guard lock(g_trace_mutex);
    g_trace_current[cmd_list] = handle;
  }
  if ((stages & pipeline_stage::pixel_shader) == 0) return {};
  if (g_clone_count.load(std::memory_order_relaxed) == 0 && g_layer_count.load(std::memory_order_relaxed) == 0 &&
      g_fog_count.load(std::memory_order_relaxed) == 0)
    return {};

  const Bound known = Binds::Of(handle, [&] {
    Bound found;
    std::shared_lock lock(g_pipeline_mutex);
    if (auto it = g_clones.find(handle); it != g_clones.end()) found.clone = it->second.handle;
    if (auto it = g_layer_pipelines.find(handle); it != g_layer_pipelines.end()) found.layers = it->second;
    if (auto it = g_fog_pipelines.find(handle); it != g_fog_pipelines.end()) {
      found.fog = true;
      found.fog_view = it->second;
    }
    return found;
  });

  return known;
}

void RequestTrace() {
  if (g_trace_state == TraceState::kIdle) g_trace_state = TraceState::kArmed;
}

void PresentPatches(bool request_trace) {
  Worker().FirstPresent();
  if (request_trace) RequestTrace();

  switch (g_trace_state.load()) {
    case TraceState::kArmed:
      g_trace_state = TraceState::kCapturing;
      break;
    case TraceState::kCapturing:
      g_trace_state = TraceState::kIdle;
      WriteTrace();
      break;
    default:
      break;
  }
}

PatchStatus ReadPatchStatus() {
  std::lock_guard lock(g_trace_mutex);
  return {{g_source_count[kCharacters].load(), g_source_count[kScenery].load()},
          g_clone_count.load(),
          g_layer_count.load(),
          Worker().Pending(),
          g_clone_failures.load(),
          layer_build_failures.load(),
          g_dump_count.load(),
          g_last_trace_file};
}

}  // namespace vegfix::runtime
