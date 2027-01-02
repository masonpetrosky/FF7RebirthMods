// Environment capture dispatches, water reflections, and command-list dispatch/lifecycle hooks.
// SPDX-License-Identifier: MIT

#include <cmath>

#include "addon/addon_counters.hpp"
#include "addon/addon_passes_internal.hpp"
#include "common/links.hpp"
#include "common/method_hook.hpp"
#include "geometry/scene_fit.hpp"
#include "gpu/compute.hpp"
#include "gpu/gpu_crash.hpp"

namespace ff7rt::addon {

namespace {
EnvironmentCounters g_environment_counters;
}  // namespace

const EnvironmentCounters& ReadEnvironmentCounters() {
  return g_environment_counters;
}

using ff7rt::gpu_crash::Mark;
using ff7rt::gpu_crash::Marker;

namespace {

void NoteSkip(std::atomic<uint64_t>& counter, const std::string& why) {
  ++counter;
  g_environment_counters.skip_reason.Set(why);
}

// A few words at `offset` of the $Globals (b0) a dispatch reads at `stage`: false when they cannot be read here.
bool ReadGlobals(const ff7r::Layouts& layouts, CommandListData& data, const Bound& bound, shader_stage stage,
                 uint32_t offset, size_t size, void* out) {
  uint32_t param = 0;
  if (!layouts.LocateRootConstantBuffer(bound.layout, stage, 0, 0, &param) || param >= bound.buffers.size() ||
      bound.buffers[param].type != descriptor_type::constant_buffer)
    return false;
  buffer_range range = bound.buffers[param].range;
  range.offset += offset;
  return ReadUploaded(data, range, size, out);
}

// How many groups the batch of a culling-chain dispatch holds, drawn or not (survey::GameBindings::held). The culling
// pass has it in its $Globals (kHeldFrom); the LOD and meshlet passes after it only name the batch. 0: not known, or
// not the same batch.
uint32_t HeldGroups(const ff7r::Layouts& layouts, CommandListData& data, ff7rt::PassKind kind) {
  uint32_t index = 0;
  const auto unread = [&](uint32_t step, uint32_t value) {
    g_environment_counters.batch_unread.store(uint64_t{value} << 32 | static_cast<uint32_t>(kind) << 8 | step,
                                              std::memory_order_relaxed);
    return 0u;
  };
  const uint32_t at = kind == ff7rt::PassKind::kMeshlet ? ff7rt::kMeshletBatchAt : ff7rt::kChainBatchAt;
  if (!ReadGlobals(layouts, data, data.compute, shader_stage::compute, at, sizeof(index), &index)) index = ~0u;
  if (kind != ff7rt::PassKind::kCulling)
    return index != data.batch_index ? unread(1, index) : data.batch_held != 0 ? data.batch_held : unread(2, index);
  data.batch_index = index;
  data.batch_held = 0;
  if (index == ~0u) return unread(3, 0);
  uint32_t counts[ff7rt::kHeldRows][4] = {};
  if (!ReadGlobals(layouts, data, data.compute, shader_stage::compute, ff7rt::kHeldFrom, sizeof(counts), counts))
    return unread(4, index);
  for (const auto& row : counts)
    if (row[2] == ff7rt::kHeldMark && row[3] == index && row[1] != 0 && row[1] <= ff7rt::survey::kBatchGroups)
      return data.batch_held = row[1];
  return unread(5, index);
}

// Just before a culling-chain dispatch: our survey, then the game's compute state back for its dispatch.
void AtChainDispatch(command_list* cmd_list, CommandListData& data) {
  const ff7rt::PassKind kind = data.current.pass;
  ++g_environment_counters.runs[static_cast<int>(kind)];
  if (!g_manager_ready || !data.usable) return;
  uint32_t held = 0;
  if (const auto* known = ff7r::Layouts::Of(cmd_list->get_device()); known != nullptr)
    held = HeldGroups(*known, data, kind);  // (every culling pass: the passes after it may be surveyed when it is not)
  if (!g_manager_ready || !data.usable || !g_manager.Wants(kind)) return;
  device* dev = cmd_list->get_device();
  const auto* layouts = ff7r::Layouts::Of(dev);
  if (layouts == nullptr) return;
  std::string why;
  if (!CanRestore(*layouts, data.compute, &why)) {
    NoteSkip(g_environment_counters.skipped_restore, why);
    return;
  }
  ff7rt::survey::GameBindings game;
  ID3D12DescriptorHeap* heap = nullptr;
  if (!MakeBindings(dev, *layouts, data.compute, kind, shader_stage::compute, &game, &heap, &why)) {
    NoteSkip(g_environment_counters.skipped_bindings, why);
    return;
  }
  game.held = held;
  ++(held != 0 ? g_environment_counters.batches_held : g_environment_counters.batches_drawn);
  auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  Mark(list, Marker::kSurvey);
  if (!g_manager.AtChainDispatch(list, &data.work, game)) return Mark(list, Marker::kBackToGame);
  RestoreCompute(list, data.compute);
  list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(data.current_pipeline));
  Mark(list, Marker::kBackToGame);
  ++g_environment_counters.restores;
}

// A base pass dispatch whose pixel shader binds the materials (stage 4): its bindings for the albedo capture at the
// list's close (the materials its batch draws, game_survey.hlsl "Albedo").
void AtAlbedoDispatch(command_list* cmd_list, CommandListData& data) {
  ++g_environment_counters.runs[static_cast<int>(ff7rt::PassKind::kAlbedo)];
  if (!g_manager_ready || !data.usable || !g_manager.Wants(ff7rt::PassKind::kAlbedo)) return;
  device* dev = cmd_list->get_device();
  const auto* layouts = ff7r::Layouts::Of(dev);
  if (layouts == nullptr) return;
  ff7rt::survey::GameBindings game;
  ID3D12DescriptorHeap* heap = nullptr;
  std::string why;
  if (!MakeBindings(dev, *layouts, data.graphics, ff7rt::PassKind::kAlbedo, shader_stage::mesh, &game, &heap, &why)) {
    NoteSkip(g_environment_counters.skipped_bindings, why);
    return;
  }
  g_manager.AtAlbedoDispatch(&data.work, game, heap);
}

// Compare the same heap slots when the mesh dispatch is seen and just before our replay.
static void SnapshotViews(device* dev, CommandListData& data, capture::ListWork::Base& base, bool replay) {
  if (g_wind_views && !replay &&
      !mesh_views::WindLayout(base.game.kind, mesh_views::ShaderId(data.current.mesh_digest)))
    return;
  if (!replay) {
    base.views = std::make_shared<mesh_views::Trace>();
    // Replay can run under a different pipeline. The layout belongs to the original draw.
    base.views->mesh_digest = data.current.mesh_digest;
    base.views->uv_sets = base.game.uv_sets;
  }
  const auto lookup = ff7r::links::MeshViews().fn;
  if (!lookup || !base.views) return;
  if (g_wind_views) {
    using Wind = mesh_views::Wind;
    if (!replay) {
      const auto* layouts = ff7r::Layouts::Of(dev);
      if (!layouts) return;
      base.views->wind = std::make_shared<Wind>();
      uint32_t param = 0;
      if (layouts->LocateRootConstantBuffer(data.graphics.layout, shader_stage::mesh, 1, 0, &param) &&
          param < data.graphics.buffers.size() && data.graphics.buffers[param].type == descriptor_type::constant_buffer)
        base.views->wind->view = Address(data.graphics.buffers[param].range);
      for (uint32_t s = 0; s < Wind::streams; ++s) {
        D3D12_GPU_DESCRIPTOR_HANDLE table{};
        if (BoundEntry(dev, *layouts, data.graphics, shader_stage::mesh, {0, Wind::spaces[s]}, false, &table) &&
            HeapOf(dev, table.ptr) == base.heap)
          base.views->wind->tables[s] = table.ptr;
      }
    }
    // Replay may have another pipeline bound. Consult the CPU mirror of the draw's tables only.
    if (!base.views->wind) return;
    Wind& wind = *base.views->wind;
    Wind::Slots slots{};
    for (uint32_t s = 0; s < Wind::streams; ++s)
      if (wind.tables[s]) lookup(dev, wind.tables[s], mesh_views::kCount, slots.data() + s * mesh_views::kCount);
    g_mesh_registry.ReadWind(slots, replay ? wind.replay : wind.draw);
    return;
  }
  size_t count = 0;
  PassResources(base.game.kind, &count);
  if (count < 2) return;
  // Last two tables are the scalar position stream and UV0 for both kinds of mesh pass.
  mesh_views::Handles views{};
  lookup(dev, base.game.tables[count - 2].ptr, mesh_views::kCount, views.data());
  if (base.game.uv_sets)
    lookup(dev, base.game.tables[count - 1].ptr, mesh_views::kCount, views.data() + mesh_views::kCount);
  g_mesh_registry.Read(views, replay ? base.views->replay : base.views->draw,
                       g_trace_transfers ? &data.transfers : nullptr, base.views.get());
}

static void KeepMesh(device* dev, CommandListData& data, const survey::GameBindings& game, ID3D12DescriptorHeap* heap,
                     const capture::DepthInfo& depth) {
  auto& work = data.work;
  const size_t before = work.bases.size();
  g_manager.AtBaseDispatch(&work, game, heap, depth);
  if (g_foliage_wind && work.bases.size() > before &&
      mesh_views::WindLayout(game.kind, mesh_views::ShaderId(data.current.mesh_digest))) {
    auto& base = work.bases.back();
    if (const auto* layouts = ff7r::Layouts::Of(dev)) {
      for (uint32_t s = 0; s < 4; ++s) {
        D3D12_GPU_DESCRIPTOR_HANDLE table{};
        if (BoundEntry(dev, *layouts, data.graphics, shader_stage::mesh, {0, 9u + s}, false, &table) &&
            HeapOf(dev, table.ptr) == base.heap)
          base.foliage[s] = table;
      }
    }
  }
  if (g_inspect_views && work.bases.size() > before) SnapshotViews(dev, data, work.bases.back(), false);
}

// A base pass dispatch: its bindings, for the survey at the list's close.
void AtBaseDispatch(command_list* cmd_list, CommandListData& data) {
  ++g_environment_counters.runs[static_cast<int>(ff7rt::PassKind::kBase)];
  if (data.current.albedo) AtAlbedoDispatch(cmd_list, data);
  if (!g_manager_ready || !data.usable || !g_manager.Wants(ff7rt::PassKind::kBase)) return;
  device* dev = cmd_list->get_device();
  const auto* layouts = ff7r::Layouts::Of(dev);
  if (layouts == nullptr) return;
  ff7rt::survey::GameBindings game;
  ID3D12DescriptorHeap* heap = nullptr;
  std::string why;
  if (!MakeBindings(dev, *layouts, data.graphics, ff7rt::PassKind::kBase, shader_stage::mesh, &game, &heap, &why)) {
    NoteSkip(g_environment_counters.skipped_bindings, why);
    return;
  }
  // The groups the batch holds, drawn or not, by the pixel shader's clamp on them.
  uint32_t last = 0;
  if (data.current.albedo &&
      ReadGlobals(*layouts, data, data.graphics, shader_stage::pixel, ff7rt::kBaseLastGroupAt, sizeof(last), &last) &&
      last < ff7rt::survey::kBatchGroups)
    game.held = last + 1;
  ++(game.held != 0 ? g_environment_counters.batches_held : g_environment_counters.batches_drawn);
  // The scene depth and the View for the check: the depth plane is read through an SRV of the view's format.
  ff7rt::capture::DepthInfo depth;
  if (data.dsv != 0) {
    const resource r = dev->get_resource_from_view(resource_view{data.dsv});
    const auto format = static_cast<DXGI_FORMAT>(dev->get_resource_view_desc(resource_view{data.dsv}).format);
    const DXGI_FORMAT srv = format == DXGI_FORMAT_D32_FLOAT_S8X24_UINT ? DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS
                            : format == DXGI_FORMAT_D32_FLOAT          ? DXGI_FORMAT_R32_FLOAT
                            : format == DXGI_FORMAT_D24_UNORM_S8_UINT  ? DXGI_FORMAT_R24_UNORM_X8_TYPELESS
                            : format == DXGI_FORMAT_D16_UNORM          ? DXGI_FORMAT_R16_UNORM
                                                                       : DXGI_FORMAT_UNKNOWN;
    uint32_t param = 0;
    if (r.handle != 0 && srv != DXGI_FORMAT_UNKNOWN &&
        layouts->LocateRootConstantBuffer(data.graphics.layout, shader_stage::mesh, 1, 0, &param) &&
        param < data.graphics.buffers.size() && data.graphics.buffers[param].type == descriptor_type::constant_buffer) {
      depth.depth = reinterpret_cast<ID3D12Resource*>(r.handle);
      depth.srv_format = srv;
      depth.view = Address(data.graphics.buffers[param].range);
      depth.globals = game.globals;
      // MassiveEnvironmentOrigin ($Globals' first row), read now for the scenes: once the game stops drawing the
      // world its buffer is written over (2026-12-08, Queen's Blood: the scenery then landed anywhere).
      uint32_t globals_param = 0;
      float origin[4] = {};
      if (layouts->LocateRootConstantBuffer(data.graphics.layout, shader_stage::mesh, 0, 0, &globals_param) &&
          globals_param < data.graphics.buffers.size() &&
          ReadUploaded(data, data.graphics.buffers[globals_param].range, sizeof(origin), origin) &&
          std::abs(origin[0]) <= 1e8f && std::abs(origin[1]) <= 1e8f && std::abs(origin[2]) <= 1e8f) {  // no NaN
        memcpy(depth.origin, origin, sizeof(depth.origin));
        depth.origin_read = true;
      }
      ViewIdentityOf(data, data.graphics.buffers[param].range);
      depth.view_key = data.view_key;
      depth.view_frame = data.view_frame;
    }
  }
  game.uv_sets = data.current.uv_sets;
  KeepMesh(dev, data, game, heap, depth);
}

// An environment shadow depth mesh pass's dispatch: its bindings, for the survey at the list's close with the base
// pass's (a group that no base pass draws is decoded here; docs/plan.md, "The environment's casters out of view").
void AtShadowMeshDispatch(command_list* cmd_list, CommandListData& data) {
  ++g_environment_counters.runs[static_cast<int>(ff7rt::PassKind::kShadowMesh)];
  if (!g_manager_ready || !data.usable || !g_manager.Wants(ff7rt::PassKind::kShadowMesh)) return;
  device* dev = cmd_list->get_device();
  const auto* layouts = ff7r::Layouts::Of(dev);
  if (layouts == nullptr) return;
  ff7rt::survey::GameBindings game;
  ID3D12DescriptorHeap* heap = nullptr;
  std::string why;
  game.uv_sets = data.current.texcoords ? data.current.uv_sets : 0;
  if (!MakeBindings(dev, *layouts, data.graphics, ff7rt::PassKind::kShadowMesh, shader_stage::mesh, &game, &heap, &why,
                    data.current.groups_register)) {
    NoteSkip(g_environment_counters.skipped_bindings, why);
    return;
  }
  KeepMesh(dev, data, game, heap, ff7rt::capture::DepthInfo{});
}

// A masked prepass dispatch: its bindings, for the masks at the list's close.
void AtMaskedDispatch(command_list* cmd_list, CommandListData& data) {
  ++g_environment_counters.runs[static_cast<int>(ff7rt::PassKind::kMasked)];
  if (!g_manager_ready || !data.usable || !g_manager.Wants(ff7rt::PassKind::kMasked)) return;
  device* dev = cmd_list->get_device();
  const auto* layouts = ff7r::Layouts::Of(dev);
  if (layouts == nullptr) return;
  ff7rt::survey::GameBindings game;
  ID3D12DescriptorHeap* heap = nullptr;
  std::string why;
  if (!MakeBindings(dev, *layouts, data.graphics, ff7rt::PassKind::kMasked, shader_stage::mesh, &game, &heap, &why)) {
    NoteSkip(g_environment_counters.skipped_bindings, why);
    return;
  }
  g_manager.AtMaskedDispatch(&data.work, game, heap);
}

// Before a compute dispatch of the game's: the surveys and captures of the list's mesh pass dispatches kept so far
// (base pass, shadow mesh, masked prepass, the base pass's materials), then the game's compute state back for its
// dispatch. The game fills a view's work lists, counts and offsets with compute dispatches of its own, a frame's
// shadow batches all into the same buffers and count slots (frame 8775: twelve fills of one work list, and batches
// that dispatch nothing), so nothing kept may wait past the next one. 2026-12-09: replayed at the list's close, an
// earlier batch's tables were read with the last batch's work list, and the GPU faulted on what its entries named
// (lists of 8 and 18 shadow batches). Any compute dispatch counts, not only the chains we know: the shadow views' own
// chains are pipelines we do not recognize. Graphics state is not touched, so the pipeline another part bound in
// place of the game's for the mesh dispatch itself (the vegetation fix's clones) stands.
void ReplayKept(command_list* cmd_list, CommandListData& data) {
  ff7rt::capture::ListWork& work = data.work;
  if (work.bases.empty() && work.masked.empty() && work.materials.empty()) return;
  const Timer timer(kCbEnvironment);
  std::string why;
  if (!CanRestoreSet(data.compute, &why)) {
    g_manager.DropKept(&work);
    NoteSkip(g_environment_counters.skipped_restore, why);
    return;
  }
  // The heaps the game has bound: those its compute tables lie in (its dispatch reads through them).
  device* dev = cmd_list->get_device();
  ID3D12DescriptorHeap* heaps[4] = {};
  size_t count = 0;
  for (const descriptor_table& table : data.compute.tables) {
    ID3D12DescriptorHeap* heap = HeapOfCached(dev, data, table.handle);
    bool known = heap == nullptr;
    for (size_t i = 0; i < count; ++i) known = known || heaps[i] == heap;
    if (!known && count < 4) heaps[count++] = heap;
  }
  auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  Mark(list, Marker::kReplay);
  if (g_inspect_views)
    for (auto& base : work.bases) SnapshotViews(dev, data, base, true);
  if (g_manager.ReplayKept(list, &work, heaps, count)) {
    RestoreCompute(list, data.compute);
    list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(data.current_pipeline));
    ++g_environment_counters.replays;
  }
  Mark(list, Marker::kBackToGame);
}

bool IsChain(ff7rt::PassKind kind) {
  return kind == ff7rt::PassKind::kCulling || kind == ff7rt::PassKind::kLod || kind == ff7rt::PassKind::kMeshlet;
}

thread_local bool t_in_water_draw = false;

using ExecuteIndirectFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12CommandSignature*, UINT,
                                                   ID3D12Resource*, UINT64, ID3D12Resource*, UINT64);
constexpr size_t kExecuteIndirectSlot = 59;
constinit ff7r::MethodHook<ExecuteIndirectFn> g_execute_indirect;

}  // namespace

// Whether our scene fits the list's view (scene_fit.hpp; session 38's pause menu), judged once per view and frame in a
// list, after the view's scene and before the first of our passes that lights it: they read the verdict on the GPU.
// Leaves the compute state (the caller puts the game's back). A compute pass reading the depth the caller gives: at the
// light draws the scene depth is in DEPTH_READ | NON_PIXEL_SHADER_RESOURCE | PIXEL_SHADER_RESOURCE (Kalm's capture,
// events 14287 and 14481), at SampleGI's dispatch its own depth input, which a compute pass reads there.
void JudgeFit(ID3D12GraphicsCommandList* list, CommandListData& data, D3D12_GPU_DESCRIPTOR_HANDLE depth,
              D3D12_GPU_VIRTUAL_ADDRESS view, const ff7rt::capture::Manager::SceneView& scene) {
  if (!g_fit_ready.load(std::memory_order_relaxed) ||
      (data.fit_view_key == data.view_key && data.fit_frame == data.view_frame))
    return;
  ff7rt::scene_fit::Inputs in;
  in.depth = depth;
  in.view = view;
  in.tlas = scene.tlas;
  in.records = scene.records;
  in.uv_soup = scene.uv_soup;
  in.leaf_positions = scene.soup;
  in.masks = scene.masks;
  memcpy(in.alpha_limits, scene.alpha_limits, sizeof(in.alpha_limits));
  in.environment_instances = scene.environment_instances;  // build 61: what it names, read back (NoteFit)
  in.scene_serial = scene.serial;
  in.frame = scene.frame;
  Mark(list, Marker::kSceneFit);
  data.fit_recorded |= ff7rt::scene_fit::Record(list, in, &data);
  data.fit_view_key = data.view_key;
  data.fit_frame = data.view_frame;
}

// The view's pixels marked for the passes that light it (scene_fit.hpp, RecordMarks): brows, lashes, stubble and fur,
// and where our copy of a surface stands before the drawn one. Once per view and frame in a list, at the first of those
// passes that has its G-buffers. Leaves the compute state, as JudgeFit.
void MarkPixels(ID3D12GraphicsCommandList* list, CommandListData& data, D3D12_GPU_DESCRIPTOR_HANDLE depth,
                D3D12_GPU_DESCRIPTOR_HANDLE gbuffer_a, D3D12_GPU_DESCRIPTOR_HANDLE gbuffer_b,
                D3D12_GPU_DESCRIPTOR_HANDLE gbuffer_c, D3D12_GPU_VIRTUAL_ADDRESS view,
                const ff7rt::capture::Manager::SceneView& scene, ff7rt::capture::Manager::TimingKind then) {
  if (!g_fit_ready.load(std::memory_order_relaxed) ||
      (data.marks_view_key == data.view_key && data.marks_frame == data.view_frame))
    return;
  ff7rt::scene_fit::MarkInputs in = {depth,      gbuffer_b,     view,          data.view_size[0], data.view_size[1],
                                     scene.tlas, scene.records, scene.uv_soup, scene.masks};
  memcpy(in.alpha_limits, scene.alpha_limits, sizeof(in.alpha_limits));
  if (g_ray_lifts.load(std::memory_order_relaxed)) in.gbuffer_a = gbuffer_a;
  in.gbuffer_c = gbuffer_c;
  in.frame = data.view_frame;
  ++g_environment_counters.marks;
  if (gbuffer_c.ptr != 0) ++g_environment_counters.marks_coloured;
  g_manager.NextPassTiming(list, &data.work, ff7rt::capture::Manager::kMarksPass);
  ff7rt::scene_fit::RecordMarks(list, in);
  g_manager.NextPassTiming(list, &data.work, then);
  data.marks_view_key = data.view_key;
  data.marks_frame = data.view_frame;
}

// The first `size` bytes of a constant buffer the game wrote on the CPU (its upload buffer, where single-frame uniform
// buffers live) into `out`; false when the buffer is not CPU-readable or too small. Caches resource heap/width per
// command list so repeated NoteLamp reads skip GetHeapProperties + GetDesc COM calls.
bool ReadUploaded(CommandListData& data, const buffer_range& range, size_t size, void* out) {
  auto* r = reinterpret_cast<ID3D12Resource*>(range.buffer.handle);
  if (r == nullptr) return false;
  uint64_t width = 0;
  bool readable = false;
  bool cached = false;
  for (uint32_t i = 0; i < data.upload_cache_count; ++i) {
    if (data.upload_cache[i].resource == r) {
      width = data.upload_cache[i].width;
      readable = data.upload_cache[i].readable;
      cached = true;
      break;
    }
  }
  if (!cached) {
    D3D12_HEAP_PROPERTIES heap = {};
    D3D12_HEAP_FLAGS flags = {};
    readable = SUCCEEDED(r->GetHeapProperties(&heap, &flags)) &&
               (heap.Type == D3D12_HEAP_TYPE_UPLOAD || heap.Type == D3D12_HEAP_TYPE_READBACK ||
                (heap.Type == D3D12_HEAP_TYPE_CUSTOM && heap.CPUPageProperty != D3D12_CPU_PAGE_PROPERTY_NOT_AVAILABLE &&
                 heap.CPUPageProperty != D3D12_CPU_PAGE_PROPERTY_UNKNOWN));
    if (readable) {
      const D3D12_RESOURCE_DESC desc = r->GetDesc();
      readable = desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER;
      width = desc.Width;
    }
    const uint32_t idx = data.upload_cache_count < 4 ? data.upload_cache_count++ : 3;
    data.upload_cache[idx] = {r, width, readable};
  }
  if (!readable || range.offset + size > width) return false;
  const D3D12_RANGE read_range = {static_cast<SIZE_T>(range.offset), static_cast<SIZE_T>(range.offset + size)};
  void* p = nullptr;
  if (FAILED(r->Map(0, &read_range, &p)) || p == nullptr) return false;
  memcpy(out, static_cast<const uint8_t*>(p) + range.offset, size);
  const D3D12_RANGE written = {0, 0};
  r->Unmap(0, &written);
  return true;
}

// The frame and view a View constant buffer belongs to (capture::ViewKey), into data.view_key and data.view_frame:
// its View_StateFrameIndex and View_PreViewTranslation (view_layout.h), and its View_PreExposure (stage 5), read from
// the game's upload buffer. Once per list and address (a list's draws share their View). Key 0 and frame ~0 when the
// buffer is not CPU-readable.
void ViewIdentityOf(CommandListData& data, const buffer_range& range) {
  const uint64_t address = Address(range);
  if (address == data.view_address) return;
  data.view_address = address;
  data.view_key = 0;
  data.view_frame = 0xFFFFFFFFu;
  data.view_pre_exposure = 0;
  data.view_clip_valid = false;
  for (float& c : data.view_camera) c = 0;
  for (uint32_t& s : data.view_size) s = 0;
  static_assert(FF7RT_VIEW_TRANSLATED_WORLD_TO_CLIP == 0 &&
                    FF7RT_VIEW_PRE_VIEW_TRANSLATION + 12 <= FF7RT_VIEW_STATE_FRAME_INDEX + 4 &&
                    FF7RT_VIEW_PRE_EXPOSURE + 4 <= FF7RT_VIEW_STATE_FRAME_INDEX + 4 &&
                    FF7RT_VIEW_SIZE_AND_INV_SIZE + 8 <= FF7RT_VIEW_STATE_FRAME_INDEX + 4 &&
                    FF7RT_VIEW_TRANSLATED_WORLD_CAMERA_ORIGIN + 12 <= FF7RT_VIEW_STATE_FRAME_INDEX + 4,
                "the View's rows read must lie before its frame index's end");
  uint8_t view[FF7RT_VIEW_STATE_FRAME_INDEX + 4];
  if (!ReadUploaded(data, range, sizeof(view), view)) {
    ++g_environment_counters.view_frames_unread;
    return;
  }
  uint32_t frame = 0;
  float translation[3] = {};
  memcpy(&frame, view + FF7RT_VIEW_STATE_FRAME_INDEX, 4);
  memcpy(translation, view + FF7RT_VIEW_PRE_VIEW_TRANSLATION, 12);
  memcpy(data.view_clip, view + FF7RT_VIEW_TRANSLATED_WORLD_TO_CLIP, sizeof(data.view_clip));
  memcpy(data.view_pre_translation, translation, sizeof(data.view_pre_translation));
  data.view_clip_valid = true;
  memcpy(&data.view_pre_exposure, view + FF7RT_VIEW_PRE_EXPOSURE, 4);
  float size[2] = {};
  memcpy(size, view + FF7RT_VIEW_SIZE_AND_INV_SIZE, sizeof(size));
  for (int a = 0; a < 2; ++a)
    if (size[a] >= 1 && size[a] <= 65535) data.view_size[a] = static_cast<uint32_t>(size[a]);
  float camera[3] = {};
  memcpy(camera, view + FF7RT_VIEW_TRANSLATED_WORLD_CAMERA_ORIGIN, 12);
  for (int a = 0; a < 3; ++a) data.view_camera[a] = camera[a] - translation[a];
  data.view_frame = frame;
  data.view_key = ff7rt::capture::ViewKey(frame, translation);
}

// The GPU handle of a table entry of the game's compute bindings: the descriptor of `kind` (an SRV or a UAV) at
// register `b`; false when no bound table holds it or its heap is unknown. The same of the graphics bindings (`stage`
// pixel: a draw's pixel shader), or of the compute ones.
bool BoundEntry(device* dev, const ff7r::Layouts& layouts, const Bound& bound, shader_stage stage,
                const ff7r::Binding& b, bool unordered_access, D3D12_GPU_DESCRIPTOR_HANDLE* handle) {
  ff7r::Layouts::Slot slot;
  const bool found =
      b.reg != 0xFF &&
      (unordered_access ? layouts.LocateUnorderedAccess(bound.layout, bound.tables, stage, b.reg, b.space, &slot)
                        : layouts.LocateShaderResource(bound.layout, bound.tables, stage, b.reg, b.space, &slot));
  if (!found || slot.param >= bound.tables.size() || bound.tables[slot.param].handle == 0) return false;
  handle->ptr = bound.tables[slot.param].handle + uint64_t{slot.binding} * g_srv_increment;
  return HeapOf(dev, handle->ptr) != nullptr;
}

bool AtWaterDrawImpl(command_list* cmd_list, CommandListData& data, void (*issue_draw)(void*), void* ctx) {
  if (t_in_water_draw) return false;
  ++g_environment_counters.water_draws;
  if (!g_water_ready.load(std::memory_order_relaxed) || !ReflectionsWanted() || ActiveQuality() == kQualityLow)
    return false;
  if (data.current.water_gbuf_pso == 0 || data.current.water_reflect_pso == 0 || data.current.water_reflect_layout == 0)
    return false;
  auto skip = [&](std::string why) {
    ++g_environment_counters.water_skipped;
    NoteIssue(PassIssue::WaterDraw, std::move(why));
    return false;
  };
  if (!data.usable || data.in_render_pass || data.rtv_count == 0 || data.dsv == 0)
    return skip("no active render targets or DSV (or inside render pass)");
  device* dev = cmd_list->get_device();
  const auto* layouts = ff7r::Layouts::Of(dev);
  if (layouts == nullptr) return skip("no layouts");
  std::string why;
  if (!CanRestore(*layouts, data.graphics, &why, "graphics")) return skip(why);

  auto bindings = data.probe_bindings;
  ff7rt::gi::LightInputs water_in = data.reflections_in;
  if (water_in.tlas == 0 || water_in.fit == 0 || water_in.width == 0 || water_in.height == 0) {
    const auto recent = RecentWaterInputs();
    if (!g_manager.RetainUpload(&data.work, recent.upload)) return skip("probe upload unavailable for water");
    water_in = recent.light;
    bindings = recent.bindings;
  }
  if (water_in.tlas == 0 || water_in.fit == 0 || water_in.width == 0 || water_in.height == 0)
    return skip("no frame scene / reflections inputs yet");

  const resource rt0 = dev->get_resource_from_view(resource_view{data.rtvs[0]});
  if (rt0.handle == 0) return skip("RT0 resource unknown");
  const D3D12_RESOURCE_DESC rt_desc = reinterpret_cast<ID3D12Resource*>(rt0.handle)->GetDesc();
  const uint32_t rt_w = static_cast<uint32_t>(rt_desc.Width);
  const uint32_t rt_h = rt_desc.Height;
  auto* d3d_dev = reinterpret_cast<ID3D12Device*>(dev->get_native());
  // Collect the game's active descriptor heaps (CBV_SRV_UAV and optional SAMPLER) so we can restore them after
  // WaterReflectCS binds our own 2-descriptor SRV heap.
  ID3D12DescriptorHeap* game_srv_heap = nullptr;
  ID3D12DescriptorHeap* game_smp_heap = nullptr;
  for (const descriptor_table t : data.graphics.tables) {
    if (t.handle == 0) continue;
    ID3D12DescriptorHeap* h = HeapOfCached(dev, data, t.handle);
    if (h == nullptr) continue;
    const D3D12_DESCRIPTOR_HEAP_TYPE ht = h->GetDesc().Type;
    if (ht == D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV) game_srv_heap = h;
    else if (ht == D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER) game_smp_heap = h;
  }
  if (game_srv_heap == nullptr) return skip("game SRV descriptor heap not found");

  auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  ff7r::gpu::MarkRecording recording;
  ff7rt::water::Target water_target;
  if (!ff7rt::water::EnsureSize(recording, list, d3d_dev, rt_w, rt_h, &water_target))
    return skip("water target or GPU completion slot unavailable");
  const D3D12_CPU_DESCRIPTOR_HANDLE dsv{data.dsv};

  Mark(list, Marker::kWaterPass);
  t_in_water_draw = true;

  // Pass 1: WaterGbufPS -> WaterGbuf (R.xyz) + WaterDepth (SV_Position.z), depth-tested against game's DSV.
  ff7rt::water::BeginGbuf(list, water_target);
  list->OMSetRenderTargets(2, &water_target.rtv_start, TRUE, &dsv);
  list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(data.current.water_gbuf_pso));
  issue_draw(ctx);

  // Pass 2: WaterReflectCS -> trace 1 coherent ray per water pixel against our TLAS + sun/lamps/cascades/emissives.
  const uint32_t capture_test = g_capture_test.load(std::memory_order_relaxed);
  const uint32_t water_test = ((capture_test >> 13) & 7u) | (capture_test & 48u) | ((capture_test & 1u) << 3);
  const ff7rt::probes::ViewScope view_bindings(bindings);
  ff7rt::water::RecordTrace(list, water_target, water_in, g_emissive_reflections.load(std::memory_order_relaxed),
                            water_test);

  // Pass 3: Restore game heaps + RTVs + DSV, bind cloned root signature + WaterReflect root SRV (t0, space99) +
  // WaterPatchPS, and draw the water mesh.
  ID3D12DescriptorHeap* restore_heaps[2] = {};
  UINT restore_heap_count = 0;
  restore_heaps[restore_heap_count++] = game_srv_heap;
  if (game_smp_heap != nullptr) restore_heaps[restore_heap_count++] = game_smp_heap;
  list->SetDescriptorHeaps(restore_heap_count, restore_heaps);

  D3D12_CPU_DESCRIPTOR_HANDLE game_rtvs[8] = {};
  for (uint32_t i = 0; i < data.rtv_count; ++i) game_rtvs[i] = {data.rtvs[i]};
  list->OMSetRenderTargets(data.rtv_count, game_rtvs, FALSE, &dsv);

  RestoreGraphics(list, data.graphics, reinterpret_cast<ID3D12RootSignature*>(data.current.water_reflect_layout));
  list->SetGraphicsRootShaderResourceView(data.current.water_reflect_param,
                                          water_target.reflect->GetGPUVirtualAddress());
  list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(data.current.water_reflect_pso));
  issue_draw(ctx);

  ff7rt::water::EndShade(list, water_target);

  // Restore game's original graphics root signature, root arguments, and pipeline for any following draws.
  RestoreGraphics(list, data.graphics);
  list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(data.current_pipeline));
  Mark(list, Marker::kBackToGame);

  t_in_water_draw = false;
  ++g_environment_counters.water_passes;
  return true;
}

namespace {

void STDMETHODCALLTYPE HookedExecuteIndirect(ID3D12GraphicsCommandList* self, ID3D12CommandSignature* sig,
                                             UINT max_count, ID3D12Resource* arg_buf, UINT64 arg_off,
                                             ID3D12Resource* count_buf, UINT64 count_off) {
  const auto original = g_execute_indirect.original();
  auto draw = [&] { original(self, sig, max_count, arg_buf, arg_off, count_buf, count_off); };
  if (t_water_indirect.list) {
    auto* cmd_list = t_water_indirect.Take(reinterpret_cast<uint64_t>(self), reinterpret_cast<uint64_t>(arg_buf),
                                           arg_off, max_count, ff7r::OwnData<CommandListData>::Generation());
    if (cmd_list && OursLive()) {
      auto* data = DataOf(cmd_list);
      if (data && data->live && data->current.water && AtWaterDraw(cmd_list, *data, draw)) return;
    }
  }
  draw();
}

}  // namespace

bool OnDispatch(command_list* cmd_list, uint32_t x, uint32_t y, uint32_t z) {
  if (!OursLive()) return false;
  auto* data = DataOf(cmd_list);
  if (data == nullptr) return false;
  if (!data->live) return false;
  ReplayKept(cmd_list, *data);
  if (data->current.ao_reader && data->ao_pending) AtAoReader(cmd_list, *data, true);
  if (data->current.mist) {
    NoteMist(cmd_list, *data);
    return false;
  }
  if (data->current.blur != Blur::none) {
    AtBlur(cmd_list, *data);
    return false;
  }
  if (data->current.sample_gi) return AtSampleGi(cmd_list, *data, x, y, z);
  if (data->current.composite && (data->reflections_pending || data->direct_pending || data->material_pending)) {
    if (data->reflections_pending) AtComposite(cmd_list, *data);
    if (data->direct_pending || data->material_pending) AtCompositeDirect(cmd_list, *data);
    return false;  // the game's composite, our clone bound
  }
  if (!IsChain(data->current.pass)) return false;
  const Timer timer(kCbChain);
  AtChainDispatch(cmd_list, *data);
  return false;
}

void HookExecuteIndirect(ID3D12GraphicsCommandList* native) {
  g_execute_indirect.Put(native, kExecuteIndirectSlot, &HookedExecuteIndirect);
}

void UnhookExecuteIndirect() {
  g_execute_indirect.Remove();
}

bool OnDispatchMesh(command_list* cmd_list, uint32_t x, uint32_t y, uint32_t z) {
  if (!OursLive()) return false;
  auto* data = DataOf(cmd_list);
  if (data == nullptr || !data->live) return false;
  if (data->current.water) {
    if (AtWaterDraw(cmd_list, *data, [&] { cmd_list->dispatch_mesh(x, y, z); })) return true;
  }
  if (data->current.pass == ff7rt::PassKind::kBase) {
    const Timer timer(kCbEnvironment);
    AtBaseDispatch(cmd_list, *data);
  } else if (data->current.pass == ff7rt::PassKind::kMasked) {
    const Timer timer(kCbEnvironment);
    AtMaskedDispatch(cmd_list, *data);
  } else if (data->current.pass == ff7rt::PassKind::kShadowMesh) {
    const Timer timer(kCbEnvironment);
    AtShadowMeshDispatch(cmd_list, *data);
    if (SkipShadow(cmd_list, *data)) {
      ++g_environment_counters.skipped_shadow_dispatches;
      return true;
    }
  }
  return false;
}

// Opaque GPU-scene props drawn as meshlets instead of indexed triangles. This prepass binds
// seven SRVs together. Reject any other layout rather than assuming the table is contiguous.
static void AtMeshletProp(command_list* cmd_list, CommandListData& data, resource arguments, uint64_t offset) {
  if (!data.usable || !g_manager_ready || !g_manager.WantsDraws() ||
      data.work.meshlets.size() >= ff7rt::capture::Manager::kMaxDrawsPerList || !arguments.handle || offset % 4)
    return;
  const auto* layouts = ff7r::Layouts::Of(cmd_list->get_device());
  if (!layouts) return;
  ff7rt::draws::MeshletDispatch d;
  d.arguments = reinterpret_cast<ID3D12Resource*>(arguments.handle);
  const auto desc = d.arguments->GetDesc();
  if (desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER || offset > desc.Width ||
      desc.Width - offset < sizeof(D3D12_DISPATCH_ARGUMENTS))
    return;
  d.offset = offset;
  const auto& state = data.graphics;
  for (uint32_t t = 0; t < 7; ++t) {
    ff7r::Layouts::Slot srv{};
    if (!layouts->LocateShaderResource(state.layout, state.tables, shader_stage::mesh, t, 0, &srv) ||
        srv.param >= state.tables.size() || !state.tables[srv.param].handle)
      return;
    const uint64_t ptr = state.tables[srv.param].handle + uint64_t{srv.binding} * g_srv_increment;
    if (t == 0) d.table.ptr = ptr;
    if (ptr != d.table.ptr + uint64_t{t} * g_srv_increment) return;
  }
  d.heap = HeapOfCached(cmd_list->get_device(), data, d.table.ptr);
  if (!d.heap || HeapOfCached(cmd_list->get_device(), data, d.table.ptr + 6ull * g_srv_increment) != d.heap) return;
  for (uint32_t b = 0; b < 2; ++b) {
    uint32_t i;
    if (!layouts->LocateRootConstantBuffer(state.layout, shader_stage::mesh, b, 0, &i) || i >= state.buffers.size() ||
        state.buffers[i].type != descriptor_type::constant_buffer)
      return;
    const auto& range = state.buffers[i].range;
    const uint64_t addr = Address(range);
    if (!addr || addr % 256) return;
    if (b == 0) {
      d.globals = addr;
    } else {
      d.view = addr;
      ViewIdentityOf(data, range);
    }
  }
  d.view_key = data.view_key;
  d.view_frame = data.view_frame;
  if (d.view_key != 0) data.work.meshlets.push_back(d);
}

bool OnDrawOrDispatchIndirect(command_list* cmd_list, indirect_command type, resource arguments, uint64_t offset,
                              uint32_t count, uint32_t) {
  // The preceding draw may have been blocked after our callback, without a native call to consume it.
  t_water_indirect.Cancel();
  if (!OursLive()) return false;
  auto* data = DataOf(cmd_list);
  if (data == nullptr || !data->live) return false;
  if (data->current.meshlet_prop && count == 1 &&
      (type == indirect_command::dispatch_mesh || type == indirect_command::unknown)) {
    AtMeshletProp(cmd_list, *data, arguments, offset);
    return false;
  }
  if (type == indirect_command::dispatch || (type == indirect_command::unknown && IsChain(data->current.pass)))
    ReplayKept(cmd_list, *data);
  if (data->current.water && type != indirect_command::dispatch && g_execute_indirect.put()) {
    // Let ReShade call native ExecuteIndirect so HookedExecuteIndirect gets the exact CommandSignature & CountBuffer.
    t_water_indirect = {cmd_list,
                        cmd_list->get_native(),
                        arguments.handle,
                        offset,
                        count,
                        ff7r::OwnData<CommandListData>::Generation()};
    return false;
  }
  if (data->current.ao_reader && data->ao_pending)
    AtAoReader(cmd_list, *data, type != indirect_command::draw && type != indirect_command::draw_indexed);
  const Timer timer(kCbEnvironment);
  const ff7rt::PassKind kind = data->current.pass;
  if (IsChain(kind) && (type == indirect_command::dispatch || type == indirect_command::unknown))
    AtChainDispatch(cmd_list, *data);
  else if (kind == ff7rt::PassKind::kBase &&
           (type == indirect_command::dispatch_mesh || type == indirect_command::unknown))
    AtBaseDispatch(cmd_list, *data);
  else if (kind == ff7rt::PassKind::kMasked &&
           (type == indirect_command::dispatch_mesh || type == indirect_command::unknown))
    AtMaskedDispatch(cmd_list, *data);
  else if (kind == ff7rt::PassKind::kShadowMesh &&
           (type == indirect_command::dispatch_mesh || type == indirect_command::unknown)) {
    AtShadowMeshDispatch(cmd_list, *data);
    if (SkipShadow(cmd_list, *data)) {
      ++g_environment_counters.skipped_shadow_dispatches;
      return true;
    }
  }
  return false;
}

// Just before the game closes the command list: the mesh pass surveys still kept (no compute dispatch of the game's
// followed their dispatches: ReplayKept), cuts and readback copies. Nothing of the game's follows in this list, so
// nothing needs putting back.
void OnCloseCommandList(command_list* cmd_list) {
  t_water_indirect.Cancel(cmd_list);
  if (!OursLive()) return;
  auto* data = DataOf(cmd_list);
  // Lists with our work: readbacks, base pass or masked prepass dispatches (the masked prepass runs in lists of its
  // own, with no base pass) and their materials, or the check frame's draws.
  if (data == nullptr || !data->usable || !data->live ||
      (data->work.records.empty() && !data->work.mesh_pass && data->work.draws.empty() && data->work.meshlets.empty()))
    return;
  const Timer timer(kCbClose);
  Mark(reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native()), Marker::kClose);
  if (g_inspect_views)
    for (auto& base : data->work.bases) SnapshotViews(cmd_list->get_device(), *data, base, true);
  g_manager.AtClose(reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native()), &data->work);
}

void OnExecuteCommandList(command_queue* queue, command_list* cmd_list) {
  const bool live = OursLive();
  auto* data = DataOf(cmd_list);
  if (data && data->fit_recorded) {
    ff7rt::scene_fit::EndRecording(data, true);
    data->fit_recorded = false;
  }
  if (!live && !g_trace_transfers) return;
  // Copy-only lists can populate a sparse buffer without any capture work of ours.
  if (g_trace_transfers && data && data->transfers.id)
    g_mesh_registry.Execute(data->transfers, queue->get_native(), static_cast<uint32_t>(queue->get_type()));
  if (!live || data == nullptr || !data->live || !data->work.HasWork()) return;
  const Timer timer(kCbSubmit);
  g_manager.AtExecute(reinterpret_cast<ID3D12CommandQueue*>(queue->get_native()), &data->work, &data->pending);
}
void OnFinishExecuteCommandList(command_queue* queue, command_list* cmd_list) {
  // A profile toggle between the callbacks must not strand a prepared batch.
  if (auto* data = DataOf(cmd_list); data && data->pending.queue)
    g_manager.FinishExecute(reinterpret_cast<ID3D12CommandQueue*>(queue->get_native()), &data->pending);
}

}  // namespace ff7rt::addon
