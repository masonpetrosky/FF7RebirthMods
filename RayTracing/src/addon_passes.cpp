// Our work at the game's passes (addon_state.hpp): the culling chains' surveys and copies, the base pass and masked
// prepass dispatches for the close, the character and prop draws (and which sections cast in the game's shadow
// passes), the light draws (the view's scene, and our passes: the AO at the AO texture's first reader after the game's
// resolve, the sun's shadows at its draw), stage 5's ambient light at SampleGI's dispatch, a list's close and
// submission.
// SPDX-License-Identifier: MIT

#include "addon_state.hpp"
#include "compute.hpp"
#include "gpu_crash.hpp"
#include "scene_fit.hpp"

namespace ff7rt::addon {

using ff7rt::gpu_crash::Mark;  // build 3 (8): markers for a GPU crash report's breadcrumbs (with GpuCrashReport=1)
using ff7rt::gpu_crash::Marker;

namespace {

bool SkipShadow(command_list* cmd_list, CommandListData& data);  // skip_shadows (below)

void NoteSkip(std::atomic<uint64_t>& counter, const std::string& why) {
  ++counter;
  std::lock_guard lock(g_skip_mutex);
  g_skip_why = why;
}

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
  in.masks = scene.masks;
  memcpy(in.alpha_limits, scene.alpha_limits, sizeof(in.alpha_limits));
  in.environment_instances = scene.environment_instances;  // build 61: what it names, read back (NoteFit)
  in.scene_serial = scene.serial;
  in.frame = scene.frame;
  Mark(list, Marker::kSceneFit);
  ff7rt::scene_fit::Record(list, in);
  data.fit_view_key = data.view_key;
  data.fit_frame = data.view_frame;
}

// Just before a culling-chain dispatch: our survey, then the game's compute state back for its dispatch.
void AtChainDispatch(command_list* cmd_list, CommandListData& data) {
  const ff7rt::PassKind kind = data.current.pass;
  ++g_runs[static_cast<int>(kind)];
  if (!g_manager_ready || !data.usable || !g_manager.Wants(kind)) return;
  device* dev = cmd_list->get_device();
  const auto* layouts = ff7r::Layouts::Of(dev);
  if (layouts == nullptr) return;
  std::string why;
  if (!CanRestore(*layouts, data.compute, &why)) {
    NoteSkip(g_skipped_restore, why);
    return;
  }
  ff7rt::survey::GameBindings game;
  ID3D12DescriptorHeap* heap = nullptr;
  if (!MakeBindings(dev, *layouts, data.compute, kind, shader_stage::compute, &game, &heap, &why)) {
    NoteSkip(g_skipped_bindings, why);
    return;
  }
  auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  Mark(list, Marker::kSurvey);
  if (!g_manager.AtChainDispatch(list, &data.work, game)) return Mark(list, Marker::kBackToGame);
  RestoreCompute(list, data.compute);
  list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(data.current_pipeline));
  Mark(list, Marker::kBackToGame);
  ++g_restores;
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
                (heap.Type == D3D12_HEAP_TYPE_CUSTOM &&
                 heap.CPUPageProperty != D3D12_CPU_PAGE_PROPERTY_NOT_AVAILABLE &&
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
  static_assert(FF7RT_VIEW_TRANSLATED_WORLD_TO_CLIP == 0 &&
                    FF7RT_VIEW_PRE_VIEW_TRANSLATION + 12 <= FF7RT_VIEW_STATE_FRAME_INDEX + 4 &&
                    FF7RT_VIEW_PRE_EXPOSURE + 4 <= FF7RT_VIEW_STATE_FRAME_INDEX + 4 &&
                    FF7RT_VIEW_TRANSLATED_WORLD_CAMERA_ORIGIN + 12 <= FF7RT_VIEW_STATE_FRAME_INDEX + 4,
                "the View's rows read must lie before its frame index's end");
  uint8_t view[FF7RT_VIEW_STATE_FRAME_INDEX + 4];
  if (!ReadUploaded(data, range, sizeof(view), view)) {
    ++g_view_frames_unread;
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
  float camera[3] = {};
  memcpy(camera, view + FF7RT_VIEW_TRANSLATED_WORLD_CAMERA_ORIGIN, 12);
  for (int a = 0; a < 3; ++a) data.view_camera[a] = camera[a] - translation[a];
  data.view_frame = frame;
  data.view_key = ff7rt::capture::ViewKey(frame, translation);
}

// A base pass dispatch whose pixel shader binds the materials (stage 4): its bindings for the albedo capture at the
// list's close (the materials its batch draws, game_survey.hlsl "Albedo").
void AtAlbedoDispatch(command_list* cmd_list, CommandListData& data) {
  ++g_runs[static_cast<int>(ff7rt::PassKind::kAlbedo)];
  if (!g_manager_ready || !data.usable || !g_manager.Wants(ff7rt::PassKind::kAlbedo)) return;
  device* dev = cmd_list->get_device();
  const auto* layouts = ff7r::Layouts::Of(dev);
  if (layouts == nullptr) return;
  ff7rt::survey::GameBindings game;
  ID3D12DescriptorHeap* heap = nullptr;
  std::string why;
  if (!MakeBindings(dev, *layouts, data.graphics, ff7rt::PassKind::kAlbedo, shader_stage::mesh, &game, &heap, &why)) {
    NoteSkip(g_skipped_bindings, why);
    return;
  }
  g_manager.AtAlbedoDispatch(&data.work, game, heap);
}

// A base pass dispatch: its bindings, for the survey at the list's close.
void AtBaseDispatch(command_list* cmd_list, CommandListData& data) {
  ++g_runs[static_cast<int>(ff7rt::PassKind::kBase)];
  if (data.current.albedo) AtAlbedoDispatch(cmd_list, data);
  if (!g_manager_ready || !data.usable || !g_manager.Wants(ff7rt::PassKind::kBase)) return;
  device* dev = cmd_list->get_device();
  const auto* layouts = ff7r::Layouts::Of(dev);
  if (layouts == nullptr) return;
  ff7rt::survey::GameBindings game;
  ID3D12DescriptorHeap* heap = nullptr;
  std::string why;
  if (!MakeBindings(dev, *layouts, data.graphics, ff7rt::PassKind::kBase, shader_stage::mesh, &game, &heap, &why)) {
    NoteSkip(g_skipped_bindings, why);
    return;
  }
  // The scene depth and the View for the check: the depth plane is read through an SRV of the view's format.
  ff7rt::capture::DepthInfo depth;
  if (data.dsv != 0) {
    const resource r = dev->get_resource_from_view(resource_view{data.dsv});
    const auto format = static_cast<DXGI_FORMAT>(dev->get_resource_view_desc(resource_view{data.dsv}).format);
    const DXGI_FORMAT srv = format == DXGI_FORMAT_D32_FLOAT_S8X24_UINT ? DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS
                            : format == DXGI_FORMAT_D32_FLOAT         ? DXGI_FORMAT_R32_FLOAT
                            : format == DXGI_FORMAT_D24_UNORM_S8_UINT ? DXGI_FORMAT_R24_UNORM_X8_TYPELESS
                            : format == DXGI_FORMAT_D16_UNORM         ? DXGI_FORMAT_R16_UNORM
                                                                      : DXGI_FORMAT_UNKNOWN;
    uint32_t param = 0;
    if (r.handle != 0 && srv != DXGI_FORMAT_UNKNOWN &&
        layouts->LocateRootConstantBuffer(data.graphics.layout, shader_stage::mesh, 1, 0, &param) &&
        param < data.graphics.buffers.size() && data.graphics.buffers[param].type == descriptor_type::constant_buffer) {
      depth.depth = reinterpret_cast<ID3D12Resource*>(r.handle);
      depth.srv_format = srv;
      depth.view = Address(data.graphics.buffers[param].range);
      depth.globals = game.globals;
      ViewIdentityOf(data, data.graphics.buffers[param].range);
      depth.view_key = data.view_key;
      depth.view_frame = data.view_frame;
    }
  }
  g_manager.AtBaseDispatch(&data.work, game, heap, depth);
}

// An environment shadow depth mesh pass's dispatch: its bindings, for the survey at the list's close with the base
// pass's (a group that no base pass draws is decoded here; docs/plan.md, "The environment's casters out of view").
void AtShadowMeshDispatch(command_list* cmd_list, CommandListData& data) {
  ++g_runs[static_cast<int>(ff7rt::PassKind::kShadowMesh)];
  if (!g_manager_ready || !data.usable || !g_manager.Wants(ff7rt::PassKind::kShadowMesh)) return;
  device* dev = cmd_list->get_device();
  const auto* layouts = ff7r::Layouts::Of(dev);
  if (layouts == nullptr) return;
  ff7rt::survey::GameBindings game;
  ID3D12DescriptorHeap* heap = nullptr;
  std::string why;
  if (!MakeBindings(dev, *layouts, data.graphics, ff7rt::PassKind::kShadowMesh, shader_stage::mesh, &game, &heap, &why,
                    data.current.groups_register)) {
    NoteSkip(g_skipped_bindings, why);
    return;
  }
  game.texcoords = game.texcoords && data.current.texcoords;
  g_manager.AtBaseDispatch(&data.work, game, heap, ff7rt::capture::DepthInfo{});
}

// A masked prepass dispatch: its bindings, for the masks at the list's close.
void AtMaskedDispatch(command_list* cmd_list, CommandListData& data) {
  ++g_runs[static_cast<int>(ff7rt::PassKind::kMasked)];
  if (!g_manager_ready || !data.usable || !g_manager.Wants(ff7rt::PassKind::kMasked)) return;
  device* dev = cmd_list->get_device();
  const auto* layouts = ff7r::Layouts::Of(dev);
  if (layouts == nullptr) return;
  ff7rt::survey::GameBindings game;
  ID3D12DescriptorHeap* heap = nullptr;
  std::string why;
  if (!MakeBindings(dev, *layouts, data.graphics, ff7rt::PassKind::kMasked, shader_stage::mesh, &game, &heap, &why)) {
    NoteSkip(g_skipped_bindings, why);
    return;
  }
  g_manager.AtMaskedDispatch(&data.work, game, heap);
}

bool IsChain(ff7rt::PassKind kind) {
  return kind == ff7rt::PassKind::kCulling || kind == ff7rt::PassKind::kLod || kind == ff7rt::PassKind::kMeshlet;
}

void AtAoReader(command_list* cmd_list, CommandListData& data, bool dispatch);  // below, with the light draws
void UpdateLamps(CommandListData& data, const buffer_range& view, D3D12_GPU_VIRTUAL_ADDRESS* address, uint32_t* count,
                 D3D12_GPU_VIRTUAL_ADDRESS* remap_address = nullptr, uint32_t* prev_count = nullptr);  // below, with the light draws

void NoteGiSkip(const std::string& why) {
  ++g_gi_skipped;
  std::lock_guard lock(g_gi_mutex);
  g_gi_skip_why = why;
}

// The GPU handle of a table entry of the game's compute bindings: the descriptor of `kind` (an SRV or a UAV) at register
// `b`; false when no bound table holds it or its heap is unknown.
// The same of the graphics bindings (`stage` pixel: a draw's pixel shader), or of the compute ones.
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

bool ComputeEntry(device* dev, const ff7r::Layouts& layouts, const CommandListData& data, const ff7r::Binding& b,
                  bool unordered_access, D3D12_GPU_DESCRIPTOR_HANDLE* handle) {
  return BoundEntry(dev, layouts, data.compute, shader_stage::compute, b, unordered_access, handle);
}

// Stage 5 (docs/plan.md, "Step 1 in game", "Step 2"): at SampleGI's dispatch, while our ambient light is on, the
// game's dispatch, then ours writing EnvironmentIrradianceB through the game's own UAV descriptor of it (still in
// that state; no resource of ours needed): step 1's marker, our first light, or the probes (the view's scene from the
// manager, then the parts, each timed: the sky's calibration from the bake in B and its level; our rays and the reuse
// into B, or the probes' rays, their blend and each pixel's light from them into B); then the game's compute state
// back. True: the original call is skipped, issued here first.
// Passes made at the first SampleGI's dispatch, for its view rect (after the probes: their root signature): GiMode=4's
// screen probes, stage 6's reflections. A view larger than that later, or a failure, leaves them off for good (logged
// once, with what the picture keeps without them).
struct MadeAtSampleGi {
  const char* name;     // "the screen probes"
  const char* without;  // "the probes alone light the picture"
  bool (*initialize)(ID3D12Device*, uint32_t, uint32_t, std::string*);
  std::atomic<bool>* ready;
  std::atomic<bool>* failed;
  uint32_t* size;  // the view rect they were made for
  std::mutex mutex;
};

bool Made(MadeAtSampleGi& m, device* dev, uint32_t width, uint32_t height) {
  std::lock_guard lock(m.mutex);
  if (m.failed->load()) return false;
  std::string name = m.name;
  name[0] = static_cast<char>(toupper(name[0]));
  if (!m.ready->load()) {
    std::string error;
    if (!m.initialize(reinterpret_cast<ID3D12Device*>(dev->get_native()), width, height, &error)) {
      *m.failed = true;
      g_part.Log(reshade::log::level::warning, name + " not made, " + m.without + ": " + error + ".");
      return false;
    }
    m.size[0] = width;
    m.size[1] = height;
    *m.ready = true;
    g_part.Log(reshade::log::level::info,
        name + " made for a view of " + std::to_string(width) + " x " + std::to_string(height) + ".");
  }
  if (uint64_t{width} * height > uint64_t{m.size[0]} * m.size[1]) {
    *m.failed = true;
    g_part.Log(reshade::log::level::warning, "A view of " + std::to_string(width) + " x " + std::to_string(height) +
                                          ", larger than " + m.name + " were made for: " + m.without + " from now.");
    return false;
  }
  return true;
}

MadeAtSampleGi g_screen_probes_made = {"the screen probes", "the probes alone light the picture",
                                       ff7rt::screen_probes::Initialize, &g_screen_probes_ready,
                                       &g_screen_probes_failed, g_screen_probes_size, {}};
MadeAtSampleGi g_reflections_made = {"our reflections", "the game's reflections stay", ff7rt::reflections::Initialize,
                                     &g_reflections_ready, &g_reflections_failed, g_reflections_size, {}};
MadeAtSampleGi g_direct_made = {"our direct light", "the game's light draws stay", ff7rt::direct_light::Initialize,
                                &g_direct_ready, &g_direct_failed, g_direct_size, {}};

// RecordPixelLight's `details` (probes.hpp): on with the characters' treatment, the view key's view, detail rays
// (bits 2-5), each ray its own white noise (bit 6, g_rr_white), the threshold (bits 8-15), bits 16-21
// term-isolation diagnostics (g_rr_diag), the characters' far field's lookups over 4 (bits 22-25, g_rr_far_lookups)
// and their open directions' tests over 4 (bits 28-31, g_rr_open_tests),
// and the first hop meeting the characters and props, the environment's (bit 26) and the characters' (bit 27,
// g_rr_contact's bits 1 and 2).
uint32_t DetailBits(bool characters) {
  uint32_t bits = (g_rr_diag.load(std::memory_order_relaxed) & 0x3Fu) << 16;
  if (g_rr_white.load(std::memory_order_relaxed)) bits |= 0x40u;
  if (g_rr_hair_kind.load(std::memory_order_relaxed)) bits |= 0x80u;
  bits |= (g_rr_contact.load(std::memory_order_relaxed) & 3u) << 26;
  if (!characters) return bits;
  if (g_rr_far_on.load(std::memory_order_relaxed))
    bits |= (std::min(g_rr_far_lookups.load(std::memory_order_relaxed) / 4u, 15u)) << 22 |
            (std::min(g_rr_open_tests.load(std::memory_order_relaxed) / 4u, 15u)) << 28;
  if (g_rr_detail.load(std::memory_order_relaxed)) bits |= 1u;
  if (g_rr_detail_view.load(std::memory_order_relaxed)) bits |= 2u;
  bits |= (g_rr_detail_rays.load(std::memory_order_relaxed) & 15u) << 2;
  const uint32_t code = static_cast<uint32_t>(std::clamp(g_rr_detail_normal * 255.0f + 0.5f, 1.0f, 255.0f));
  return bits | (code << 8);
}

bool AtSampleGi(command_list* cmd_list, CommandListData& data, uint32_t x, uint32_t y, uint32_t z) {
  ++g_sample_gi_dispatches;
  if (!GiOn() || !g_gi_ready || g_gi_mode == ff7rt::gi::Mode::kOff || !data.usable)
    return false;
  const Timer timer(kCbLight);
  device* dev = cmd_list->get_device();
  const auto* layouts = ff7r::Layouts::Of(dev);
  const bool probes = ProbesMode();
  const bool light = g_gi_mode == ff7rt::gi::Mode::kLight || probes;
  std::string why;
  D3D12_GPU_DESCRIPTOR_HANDLE b = {}, depth = {}, gbuffer_a = {}, gbuffer_b = {};
  uint64_t view = 0;
  buffer_range view_range = {};
  SunLight sun;
  if (g_composite_clones.load(std::memory_order_relaxed) == 0) {
    why = "no composite patched, so nothing would take what our pass writes";
  } else if (layouts == nullptr) {
    why = "no descriptor tracking";
  } else if (CanRestore(*layouts, data.compute, &why)) {
    if (!ComputeEntry(dev, *layouts, data, data.current.gi_b, true, &b))
      why = "B's UAV is in no bound table or known heap (" + layouts->Describe(data.compute.layout) + ")";
  }
  if (why.empty() && light) {
    uint32_t param = 0;
    const ff7r::Binding& v = data.current.gi_view;
    if (!data.current.gi_light) {
      why = "SampleGI's bindings for our light are not the known ones";
    } else if (probes && !g_probes_ready) {
      why = "the probes' buffers were not made";
    } else if (!g_fit_ready) {
      why = "no verdict on whether our scene fits the view (its pass was not made)";
    } else if (!g_manager_ready) {
      why = "no scene (the capture is off)";
    } else if (!ComputeEntry(dev, *layouts, data, data.current.gi_depth, false, &depth) ||
               !ComputeEntry(dev, *layouts, data, data.current.gi_gbuffer_a, false, &gbuffer_a) ||
               !ComputeEntry(dev, *layouts, data, data.current.gi_gbuffer_b, false, &gbuffer_b)) {
      why = "SampleGI's scene depth or G-buffers are in no bound table";
    } else if (!layouts->LocateRootConstantBuffer(data.compute.layout, shader_stage::compute, v.reg, v.space, &param) ||
               param >= data.compute.buffers.size() ||
               data.compute.buffers[param].type != descriptor_type::constant_buffer) {
      why = "SampleGI's View is no root constant buffer seen";
    } else {
      ViewIdentityOf(data, data.compute.buffers[param].range);
      view_range = data.compute.buffers[param].range;
      view = Address(data.compute.buffers[param].range);
      {
        std::lock_guard lock(g_sun_light_mutex);
        sun = g_sun_light;
      }
      if (data.view_key == 0 || !(data.view_pre_exposure > 0))
        why = "SampleGI's View could not be read";
      else if (!sun.seen)
        why = "no sun's light draw seen yet";
    }
  }
  if (!why.empty()) {
    NoteGiSkip(why);
    return false;
  }
  auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  cmd_list->dispatch(x, y, z);  // the game's SampleGI
  Mark(list, Marker::kAmbientPass);
  ff7rt::compute::UavBarrier(list);
  const uint32_t width = x * data.current.gi_group[0], height = y * data.current.gi_group[1];
  bool ours = true;
  if (!light) {
    ff7rt::gi::Record(list, g_gi_mode, b, width, height);
  } else {
    // The view's scene (usually the sun's draw built it in this list already), then our block.
    ff7rt::capture::Manager::SceneView scene;
    Mark(list, Marker::kSceneAtLight);
    ours = g_manager.AtGiPass(list, &data.work, view, data.view_key, &scene, &why);
    if (ours) {
      JudgeFit(list, data, depth, view, scene);  // where our scene does not fit the view, the game's light stays
      ff7rt::gi::LightInputs in;
      in.fit = ff7rt::scene_fit::Address();
      in.depth = depth;
      in.gbuffer_a = gbuffer_a;
      in.gbuffer_b = gbuffer_b;
      in.b = b;
      in.view = view;
      in.tlas = scene.tlas;
      in.records = scene.records;
      in.uv_soup = scene.uv_soup;
      in.masks = scene.masks;
      in.albedo_records = scene.albedo_records;
      in.albedo_tiles = scene.albedo_tiles;
      in.section_albedo = scene.sections;
      in.soup = scene.soup;
      memcpy(in.alpha_limits, scene.alpha_limits, sizeof(in.alpha_limits));
      in.albedo_tile_count = scene.albedo_tile_count;
      in.section_slots = scene.section_slots;
      in.environment_instances = scene.environment_instances;
      in.soup_triangles = scene.alpha_limits[1];
      in.normal_bias = g_ao_normal_bias;
      in.normal_scale = g_ao_normal_scale;
      in.rays = g_gi_rays;
      in.frame = data.view_frame & 0xFFFFu;
      in.pre_exposure = data.view_pre_exposure;
      memcpy(in.sun_color, sun.color, sizeof(in.sun_color));
      memcpy(in.to_sun, sun.to_sun, sizeof(in.to_sun));
      in.width = width;
      in.height = height;
      // The seconds since the last block (the sky's blend), at most a quarter (a pause or a load is not an hour).
      static std::atomic<int64_t> last_block{0};
      LARGE_INTEGER now = {}, frequency = {};
      QueryPerformanceCounter(&now);
      QueryPerformanceFrequency(&frequency);
      const int64_t before = last_block.exchange(now.QuadPart);
      in.dt = before == 0 ? 1.0f / 60
                          : static_cast<float>(std::clamp(static_cast<double>(now.QuadPart - before) /
                                                              static_cast<double>(frequency.QuadPart),
                                                          0.0, 0.25));
      // Our block in its parts, each timed (the manager's pass timing began as kGiSky in AtGiPass).
      Mark(list, Marker::kAmbientPass);
      ff7rt::gi::RecordSky(list, in, ff7rt::gi::LevelSettings{});
      if (probes) {
        // This frame's share of the probes traced and blended round the camera, then each pixel's light from them.
        g_manager.NextPassTiming(list, &data.work, ff7rt::capture::Manager::kGiRays);
        ff7rt::probes::RecordBegin(list);
        ff7rt::probes::Settings settings = g_probe_settings;
        // The lamps left out or given back by the tests' key (lamps build 4's A/B): every texel follows at the base
        // hysteresis a while, as for a change of the sun's light.
        static std::atomic<uint32_t> last_test_state{kProbesTestDefault};
        const uint32_t test_state = g_probes_test_state.load(std::memory_order_relaxed);
        if ((last_test_state.exchange(test_state) == kProbesTestNoLamps) != (test_state == kProbesTestNoLamps))
          ff7rt::probes::LightChanged();
        switch (test_state) {  // the tests' key (addon.cpp)
          case kProbesTestBuild7:
            settings.too_near = 0;
            settings.behind_margin = 0.1f;
            break;
          case kProbesTestEveryProbe:
            settings.sample_mode = 1;
            break;
          case kProbesTestShare:
            settings.sample_mode = 2;
            break;
          default:
            break;
        }
        D3D12_GPU_VIRTUAL_ADDRESS lamps = 0, lamp_remap = 0;
        uint32_t lamp_count = 0, prev_lamp_count = 0;
        UpdateLamps(data, view_range, &lamps, &lamp_count, &lamp_remap, &prev_lamp_count);  // stage 5's lamps: this list's, kept
        const uint32_t quality = g_ambient_quality.load(std::memory_order_relaxed);
        // The bounce cache in this frame's RR form rays (its flag in the constants RecordTrace writes).
        const bool bounce = g_bounce_cache.load(std::memory_order_relaxed) &&
                            (RrForm(kRrAmbient) || RrForm(kRrReflections)) && ScreenProbesShown();
        ff7rt::probes::SetBounceCache(bounce);
        // Phase 4: once Full-Irradiance SHaRC owns environment bounces and DDGI has warmed up (16 frames), double
        // DDGI probe periods ({8, 16, 16}) so every frame stays evenly paced (still uploading fresh LastLamps and
        // ProbeConstants every frame) while halving DDGI ProbeTrace + ProbeBlend GPU time.
        static std::atomic<uint32_t> probe_updates{0};
        const uint32_t pu = probe_updates.fetch_add(1, std::memory_order_relaxed);
        if (PathTracedActive() && bounce && pu >= 16u) {
          for (uint32_t c = 0; c < ff7rt::probes::kCascades; ++c) settings.periods[c] *= 2u;
        }
        ff7rt::probes::RecordTrace(list, in, data.view_camera, data.view_frame, settings, lamps, lamp_count);
        g_manager.NextPassTiming(list, &data.work, ff7rt::capture::Manager::kGiBlend);
        ff7rt::probes::RecordBlend(list, in);
        if (bounce) {
          g_manager.NextPassTiming(list, &data.work, ff7rt::capture::Manager::kGiCache);
          ff7rt::probes::RecordBounceCache(list, in);
        }
        g_manager.NextPassTiming(list, &data.work, ff7rt::capture::Manager::kGiSample);
        if (ScreenProbesShown() && RrForm(kRrAmbient)) {
          // The RR form ("Every effect as NVIDIA intends", docs/plan.md): each pixel's own ray a frame into B, no
          // screen probes and no history; Ray Reconstruction denoises it.
          ff7rt::gi::LightInputs pixel_in = in;
          pixel_in.frame = data.view_frame & 0xFFFFu;
          const uint32_t rr_hits = quality >= kQualityUltra ? 2u : g_rr_hits.load(std::memory_order_relaxed);
          if (g_rr_restir.load(std::memory_order_relaxed)) {  // ReSTIR GI: the rays reused over frames and neighbours
            static std::atomic<uint32_t> last_frame{0xFFFFFFFFu};
            ff7rt::probes::RestirSettings restir;
            restir.hits = rr_hits;
            restir.fresh = last_frame.exchange(data.view_frame) + 1 != data.view_frame;
            ff7rt::probes::RecordRestir(list, pixel_in, restir);
          } else if (g_rr_guided.load(std::memory_order_relaxed) && rr_hits >= 2) {  // guided by the last frame's rays
            static std::atomic<uint32_t> last_frame{0xFFFFFFFFu};
            ff7rt::probes::RecordPixelGuided(list, pixel_in, last_frame.exchange(data.view_frame) + 1 != data.view_frame);
          } else if (PathTracedActive() && g_path_indirect.load(std::memory_order_relaxed) && ReflectionsWanted() &&
                     Made(g_reflections_made, dev, width, height) && ff7rt::reflections::Buffer() != nullptr) {
            const bool with_floor = g_rr_floor.load(std::memory_order_relaxed);
            ff7rt::probes::RecordPathIndirect(
                list, pixel_in, rr_hits, ff7rt::reflections::Buffer()->GetGPUVirtualAddress(), with_floor,
                (g_rr_contact.load(std::memory_order_relaxed) & 1u) != 0,
                g_emissive_reflections.load(std::memory_order_relaxed), g_emissive_k.load(std::memory_order_relaxed),
                true, quality);
            if (with_floor) {
              g_manager.NextPassTiming(list, &data.work, ff7rt::capture::Manager::kGiFloor);
              ff7rt::probes::RecordFloor(list, pixel_in, false);
            }
            data.reflections_skip_rays = true;
          } else {
            const bool characters = g_rr_character_on.load(std::memory_order_relaxed);
            const bool with_floor = g_rr_floor.load(std::memory_order_relaxed);
            // RrFarKey's other state: build 40's form, the characters' four rays alone.
            const uint32_t base_char_rays = g_rr_far_on.load(std::memory_order_relaxed) ? g_rr_character_rays : 4u;
            const uint32_t character_rays =
                quality <= kQualityMedium ? 1u : (quality >= kQualityUltra ? 4u : base_char_rays);
            // Its two dispatches and the floor's update timed apart (build 44).
            struct Between {
              ID3D12GraphicsCommandList* list;
              CommandListData* data;
            } between = {list, &data};
            ff7rt::probes::RecordPixelLight(
                list, pixel_in, 1, rr_hits, 0, characters && character_rays > 1 ? character_rays : 0,
                characters ? g_rr_character_reach : 0, with_floor, DetailBits(characters),
                [](void* c) {
                  auto* b = static_cast<Between*>(c);
                  g_manager.NextPassTiming(b->list, &b->data->work, ff7rt::capture::Manager::kGiExtra);
                },
                &between, g_rr_character_hits.load(std::memory_order_relaxed),
                g_props_as_environment.load(std::memory_order_relaxed),
                g_rr_diag_pass.load(std::memory_order_relaxed));
            if (with_floor) {  // the floor for the next frame
              g_manager.NextPassTiming(list, &data.work, ff7rt::capture::Manager::kGiFloor);
              ff7rt::probes::RecordFloor(list, pixel_in, false);
            }
          }
        } else if (ScreenProbesShown() && Made(g_screen_probes_made, dev, width, height)) {
          // GiMode=4: the screen probes write B (their own history taken afresh after a frame without them).
          static std::atomic<uint32_t> last_frame{0xFFFFFFFFu};
          ff7rt::screen_probes::Settings settings_now = ScreenSettingsFor(g_ambient_quality.load());
          settings_now.fresh = last_frame.exchange(data.view_frame) + 1 != data.view_frame;
          ff7rt::screen_probes::Record(list, in, settings_now);
        } else {
          ff7rt::probes::RecordSample(list, in);
        }
        // Stage 6: our reflections' inputs kept for the composite's dispatch (AtComposite), where their passes run after
        // the game's SSR draw, whose bindings give the game's motion vectors ("Reflections in motion", C).
        if (ReflectionsWanted() && Made(g_reflections_made, dev, width, height)) {
          static std::atomic<uint32_t> last_frame{0xFFFFFFFFu};
          ff7rt::reflections::Settings reflect;
          reflect.fresh = last_frame.exchange(data.view_frame) + 1 != data.view_frame;
          data.reflections_pending = true;
          data.reflections_in = in;
          data.reflections_settings = reflect;
          {
            std::lock_guard lock(g_water_mutex);
            g_water_last_in = in;
          }
        }
        // Stage 7 item 3 (PathTraced): initialize direct_light at SampleGI's view size; if we skipped the game's light
        // draws in this list, schedule DirectLightPT for AtComposite (after SSR provides motion vectors).
        if (PathTracedActive() && Made(g_direct_made, dev, width, height) && data.direct_skipped_lights) {
          data.direct_pending = true;
          data.direct_in = in;
          data.direct_remap = lamp_remap;
          data.direct_prev_lamps = prev_lamp_count;
          data.direct_frame = data.view_frame;
        }
        ff7rt::probes::RecordEnd(list);
        ff7rt::gi::RecordEnd(list, in);
        g_manager.AtPassDone(list, &data.work);
      } else {
        g_manager.NextPassTiming(list, &data.work, ff7rt::capture::Manager::kGiRays);
        const bool rays = ff7rt::gi::RecordRays(list, in, g_gi_reuse);
        if (rays && g_gi_reuse) {
          g_manager.NextPassTiming(list, &data.work, ff7rt::capture::Manager::kGiReuse);
          ff7rt::gi::RecordReuse(list, in);
        }
        ff7rt::gi::RecordEnd(list, in);
        g_manager.AtPassDone(list, &data.work);
        if (!rays) {
          ours = false;
          why = "our ambient light's samples buffer could not be made";
        }
      }
    }
  }
  ff7rt::compute::UavBarrier(list);
  RestoreCompute(list, data.compute);
  list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(data.current_pipeline));
  Mark(list, Marker::kBackToGame);
  if (ours)
    ++g_gi_passes;
  else
    NoteGiSkip(why);  // the game's dispatch issued, ours not
  return true;
}

void NoteReflectionSkip(const std::string& why) {
  ++g_reflections_skipped;
  std::lock_guard lock(g_reflections_mutex);
  g_reflections_skip_why = why;
}

void NoteDirectSkip(const std::string& why) {
  ++g_direct_skipped;
  std::lock_guard lock(g_direct_mutex);
  g_direct_skip_why = why;
}

// Stage 7 item 3 (PathTraced): runs DirectLightPT + DirectLightFinish at the composite's dispatch, writing our
// ReSTIR DI lamps + soft-disc sun additively into OutTextureColor UAV (where Fit == 0) before the composite runs.
void AtCompositeDirect(command_list* cmd_list, CommandListData& data) {
  data.direct_pending = false;
  const Timer timer(kCbLight);
  device* dev = cmd_list->get_device();
  const auto* layouts = ff7r::Layouts::Of(dev);
  std::string why;
  D3D12_GPU_DESCRIPTOR_HANDLE scene_color = {};
  D3D12_GPU_DESCRIPTOR_HANDLE srvs[8] = {};
  const LightLayout& dl = data.current.composite_direct;
  if (!dl.has_direct_inputs())
    why = "composite G-buffer/AO/ThinFilm bindings not known";
  else if (data.current.composite_out.reg == 0xFF)
    why = "composite OutTextureColor UAV binding not known";
  else if (layouts == nullptr)
    why = "no descriptor tracking";
  else if (!CanRestore(*layouts, data.compute, &why))
    ;
  else if (!ComputeEntry(dev, *layouts, data, data.current.composite_out, true, &scene_color))
    why = "composite OutTextureColor UAV not in bound table";
  else {
    const ff7r::Binding bindings[8] = {dl.depth,     dl.gbuffer_a, dl.gbuffer_b, dl.gbuffer_c,
                                       dl.gbuffer_d, dl.gbuffer_e, dl.ao,        dl.thin_film};
    for (int i = 0; i < 8; ++i) {
      if (!ComputeEntry(dev, *layouts, data, bindings[i], false, &srvs[i])) {
        why = "composite G-buffer/AO/ThinFilm SRV not in bound table";
        break;
      }
    }
  }
  if (!why.empty()) return NoteDirectSkip(why);

  ff7rt::direct_light::Inputs din;
  din.depth = srvs[0];
  din.gbuffer_a = srvs[1];
  din.gbuffer_b = srvs[2];
  din.gbuffer_c = srvs[3];
  din.gbuffer_d = srvs[4];
  din.gbuffer_e = srvs[5];
  din.ao = srvs[6];
  din.thin_film = srvs[7];
  if (data.ssr_velocity.ptr != 0 && HeapOf(dev, data.ssr_velocity.ptr) == HeapOf(dev, scene_color.ptr))
    din.velocity = data.ssr_velocity;
  din.scene_color = scene_color;
  din.view = data.direct_in.view;
  din.tlas = data.direct_in.tlas;
  din.records = data.direct_in.records;
  din.uv_soup = data.direct_in.uv_soup;
  din.masks = data.direct_in.masks;
  memcpy(din.alpha_limits, data.direct_in.alpha_limits, sizeof(din.alpha_limits));
  din.fit = data.direct_in.fit;
  din.lamps = ff7rt::probes::LastLamps(&din.lamp_count);
  din.lamp_remap = data.direct_remap;
  din.prev_lamp_count = data.direct_prev_lamps;
  {
    std::lock_guard lock(g_sun_light_mutex);
    din.has_sun = g_sun_light.seen;
    if (din.has_sun) memcpy(din.sun_rows, g_sun_light.rows, sizeof(din.sun_rows));
  }
  din.width = data.direct_in.width;
  din.height = data.direct_in.height;
  din.frame = data.direct_frame;
  din.pre_exposure = data.direct_in.pre_exposure;
  din.normal_bias = g_normal_bias;
  din.normal_scale = g_normal_scale;
  din.light_bias = g_light_bias;
  din.hair_bias = g_hair_bias;
  din.lamp_clearance = g_local_unshadowed_clearance;
  din.soft_lamp = true;
  din.soft_sun = RrForm(kRrSun);
  din.no_ssao = true;  // PathTraced traces exact ray visibility for lamps & sun; material AO (GBufferC.a) is kept
  din.no_glossy_ris = g_ambient_quality.load(std::memory_order_relaxed) <= kQualityMedium;
  static std::atomic<uint32_t> last_direct_frame{0xFFFFFFFFu};
  din.fresh = last_direct_frame.exchange(data.direct_frame) + 1 != data.direct_frame;

  auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  Mark(list, Marker::kAmbientPass);
  // Sample pre-lamp OutTextureColor UAV (base-pass emissive only, since local/sun light draws were skipped under
  // ReplaceWhereFits where Fit == 0) + diffuse section albedo right before DirectLightPT adds direct light.
  if (g_screen_ready.load(std::memory_order_relaxed) && din.pre_exposure > 0.0f && data.direct_in.section_slots > 0) {
    if (ID3D12Resource* sections_res = g_manager.section_albedo()) {
      const auto state_of = [](ff7rt::capture::ListWork::State s) {
        using S = ff7rt::capture::ListWork::State;
        switch (s) {
          case S::kUav: return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
          case S::kRead: return D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
          case S::kReadPixel:
            return D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
          case S::kCopySource: return D3D12_RESOURCE_STATE_COPY_SOURCE;
          case S::kCopyDest: return D3D12_RESOURCE_STATE_COPY_DEST;
          default: return D3D12_RESOURCE_STATE_COMMON;
        }
      };
      const D3D12_RESOURCE_STATES sec_state = state_of(data.work.sections);
      static std::atomic<uint32_t> pt_emissive_samplings{0};
      const uint32_t n = pt_emissive_samplings.fetch_add(1, std::memory_order_relaxed);
      ff7rt::screen::EmissiveUavInputs ein;
      ein.depth = din.depth;
      ein.gbuffer_b = din.gbuffer_b;
      ein.gbuffer_c = din.gbuffer_c;
      ein.scene_color = din.scene_color;
      ein.view = din.view;
      ein.tlas = din.tlas;
      ein.records = din.records;
      ein.uv_soup = din.uv_soup;
      ein.masks = din.masks;
      ein.albedo_records = data.direct_in.albedo_records;
      ein.sections = data.direct_in.section_albedo;
      ein.fit = din.fit;
      memcpy(ein.alpha_limits, din.alpha_limits, sizeof(ein.alpha_limits));
      ein.section_slots = data.direct_in.section_slots;
      ein.width = din.width;
      ein.height = din.height;
      ein.inv_pre_exposure = 1.0f / din.pre_exposure;
      ein.emissive_cell = ff7rt::survey::SectionEmissiveCell(n);
      ein.albedo_subcell = ((n >> 4) & 3u) | (((n >> 6) & 3u) << 8);
      ein.sample_emissive = g_emissive_reflections.load(std::memory_order_relaxed);
      ein.sample_albedo = true;
      ff7rt::compute::Transition(list, sections_res, sec_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      bool sampled = false;
      {
        std::lock_guard lock(g_screen_mutex);
        sampled = g_screen_pass.RecordEmissiveUav(list, ein);
      }
      ff7rt::compute::Transition(list, sections_res, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, sec_state);
      if (sampled && ein.sample_emissive) ++g_emissive_passes;
    }
  }
  g_manager.BeginPassTiming(list, &data.work, ff7rt::capture::Manager::kDirectLight);
  ff7rt::probes::RecordBegin(list);
  // Phase 2: splat pure base-pass emissive from pre-lamp OutTextureColor UAV into SHaRC world cells (<0.05 ms) so
  // neon signs, floor puck lights, Mako pools, and bar lights emit real colored multi-bounce GI and reflections.
  if (g_emissive_reflections.load(std::memory_order_relaxed) && ff7rt::probes::BounceCacheOn() &&
      din.pre_exposure > 0.0f) {
    ff7rt::gi::LightInputs ein_b = data.direct_in;
    ein_b.depth = din.depth;
    ein_b.gbuffer_a = din.gbuffer_a;
    ein_b.gbuffer_b = din.gbuffer_b;
    ein_b.b = din.scene_color;
    ein_b.velocity = din.velocity;
    ein_b.frame = din.frame;
    ein_b.pre_exposure = din.pre_exposure;
    ff7rt::probes::RecordBounceEmissive(list, ein_b);
  }
  const bool done = ff7rt::direct_light::Record(list, din, &why);
  ff7rt::probes::RecordEnd(list);
  g_manager.AtPassDone(list, &data.work);
  RestoreCompute(list, data.compute);
  list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(data.current_pipeline));
  Mark(list, Marker::kBackToGame);
  if (done) {
    ++g_direct_passes;
    g_direct_ran_at = g_presents.load(std::memory_order_relaxed);
  } else {
    NoteDirectSkip(why);
  }
}

// Stage 6 (docs/plan.md, "Reflections, the game form", "Reflections in motion"): at the composite's dispatch, with the
// inputs this list's SampleGI kept and our clone patched for the specular path bound: our rays (reflections.hpp,
// RecordRays: with the SSR draw's scene depth, G-buffers and motion vectors where they were found, else SampleGI's
// descriptors and no motion vectors), then the game's SSR texture through our sums (RecordResolve: copied into our
// output, ours over it where we have a surface, copied back), then the game's compute state back for the composite's
// own dispatch.
void AtComposite(command_list* cmd_list, CommandListData& data) {
  data.reflections_pending = false;
  const Timer timer(kCbLight);
  const auto* layouts = ff7r::Layouts::Of(cmd_list->get_device());
  std::string why;
  const bool reflects = (data.current_pipeline == data.current.clone && data.current.clone_reflects) ||
                        (data.current_pipeline == data.current.clone_ours && data.current.clone_ours_reflects);
  if (!reflects)
    why = "the composite bound is no clone of ours with the specular path";
  else if (data.ssr_texture == nullptr)
    why = "no SSR draw before the composite in its command list";
  else if ((data.ssr_state & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) == 0)
    why = "the SSR texture is in no state the composite reads it in (" + std::to_string(data.ssr_state) + ")";
  else if (layouts == nullptr)
    why = "no descriptor tracking";
  else
    CanRestore(*layouts, data.compute, &why);
  if (!why.empty()) return NoteReflectionSkip(why);
  ff7rt::gi::LightInputs in = data.reflections_in;
  ff7rt::reflections::Settings settings = data.reflections_settings;
  if (data.ssr_depth.ptr != 0 && data.ssr_gbuffer_a.ptr != 0 && data.ssr_gbuffer_b.ptr != 0 &&
      data.ssr_velocity.ptr != 0) {
    in.depth = data.ssr_depth;
    in.gbuffer_a = data.ssr_gbuffer_a;
    in.gbuffer_b = data.ssr_gbuffer_b;
    in.velocity = data.ssr_velocity;
    settings.velocity = true;
  }
  in.b = {};  // our passes write no B
  settings.emissive = g_emissive_reflections.load(std::memory_order_relaxed);
  settings.emissive_k = g_emissive_k.load(std::memory_order_relaxed);
  // The RR form ("Every effect as NVIDIA intends", docs/plan.md): every pixel's ray every frame, nothing kept or
  // filtered, its hit distance for Ray Reconstruction (FF7RT_SpecularHitDistance, NPC Motion's evaluation).
  if (RrForm(kRrReflections)) {
    const uint32_t rr_hits = g_rr_hits.load(std::memory_order_relaxed);
    settings = ff7rt::reflections::RrForm(settings);
    settings.smooth_one_hit = rr_hits <= 1;
    settings.rough_one_hit = settings.rougher_one_hit =
        rr_hits <= 1 || g_rr_rough_one_hit.load(std::memory_order_relaxed);
    if (g_rr_character_on.load(std::memory_order_relaxed)) {
      settings.character_rays = g_rr_character_rays > 1 ? g_rr_character_rays : 0;
      settings.character_reach = g_rr_character_reach;
      settings.glossy_form = static_cast<uint32_t>(g_rr_glossy_form.load(std::memory_order_relaxed));
    }
  }
  auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  Mark(list, Marker::kAmbientPass);
  const bool skip_rays = data.reflections_skip_rays;
  data.reflections_skip_rays = false;
  g_manager.BeginPassTiming(list, &data.work,
                            skip_rays ? ff7rt::capture::Manager::kReflectResolve : ff7rt::capture::Manager::kReflectRays);
  ff7rt::probes::RecordBegin(list);
  if (!skip_rays) {
    ff7rt::reflections::RecordRays(list, in, settings);
    ++g_reflection_rays;
    g_manager.NextPassTiming(list, &data.work, ff7rt::capture::Manager::kReflectResolve);
  }
  const bool done = ff7rt::reflections::RecordResolve(list, in, settings, data.ssr_texture, data.ssr_state, &why);
  ff7rt::probes::RecordEnd(list);
  g_manager.AtPassDone(list, &data.work);
  RestoreCompute(list, data.compute);
  list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(data.current_pipeline));
  Mark(list, Marker::kBackToGame);
  if (done) {
    ++g_reflection_resolves;
    g_reflections_ran_at = g_presents.load(std::memory_order_relaxed);
  } else {
    NoteReflectionSkip(why);
  }
}

}  // namespace

bool OnDispatch(command_list* cmd_list, uint32_t x, uint32_t y, uint32_t z) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr) return false;
  if (data->current.ao_reader && data->ao_pending) AtAoReader(cmd_list, *data, true);
  if (data->current.sample_gi) return AtSampleGi(cmd_list, *data, x, y, z);
  if (data->current.composite && (data->reflections_pending || data->direct_pending)) {
    if (data->reflections_pending) AtComposite(cmd_list, *data);
    if (data->direct_pending) AtCompositeDirect(cmd_list, *data);
    return false;  // the game's composite, our clone bound
  }
  if (!IsChain(data->current.pass)) return false;
  const Timer timer(kCbChain);
  AtChainDispatch(cmd_list, *data);
  return false;
}

namespace {

thread_local bool t_in_water_draw = false;

struct WaterIndirectCtx {
  bool armed = false;
  command_list* cmd_list = nullptr;
  CommandListData* data = nullptr;
};
thread_local WaterIndirectCtx t_water_indirect;

using ExecuteIndirectFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12CommandSignature*, UINT,
                                                   ID3D12Resource*, UINT64, ID3D12Resource*, UINT64);
constexpr size_t kExecuteIndirectVtblSlot = 59;
ExecuteIndirectFn g_orig_execute_indirect = nullptr;
std::once_flag g_execute_indirect_once;

template <typename IssueDraw>
bool AtWaterDraw(command_list* cmd_list, CommandListData& data, IssueDraw&& issue_draw) {
  if (t_in_water_draw) return false;
  ++g_water_draws;
  if (!g_water_ready.load(std::memory_order_relaxed) || !ReflectionsWanted() || !GiOn() ||
      g_ambient_quality.load(std::memory_order_relaxed) == kQualityLow)
    return false;
  if (data.current.water_gbuf_pso == 0 || data.current.water_reflect_pso == 0 ||
      data.current.water_reflect_layout == 0)
    return false;
  auto skip = [&](std::string why) {
    ++g_water_skipped;
    std::lock_guard lock(g_water_mutex);
    g_water_skip_why = std::move(why);
    return false;
  };
  if (!data.usable || data.in_render_pass || data.rtv_count == 0 || data.dsv == 0)
    return skip("no active render targets or DSV (or inside render pass)");
  device* dev = cmd_list->get_device();
  const auto* layouts = ff7r::Layouts::Of(dev);
  if (layouts == nullptr) return skip("no layouts");
  std::string why;
  if (!CanRestore(*layouts, data.graphics, &why, "graphics")) return skip(why);

  ff7rt::gi::LightInputs water_in = data.reflections_in;
  if (water_in.tlas == 0 || water_in.fit == 0 || water_in.width == 0 || water_in.height == 0) {
    std::lock_guard lock(g_water_mutex);
    water_in = g_water_last_in;
  }
  if (water_in.tlas == 0 || water_in.fit == 0 || water_in.width == 0 || water_in.height == 0)
    return skip("no frame scene / reflections inputs yet");

  const resource rt0 = dev->get_resource_from_view(resource_view{data.rtvs[0]});
  if (rt0.handle == 0) return skip("RT0 resource unknown");
  const D3D12_RESOURCE_DESC rt_desc = reinterpret_cast<ID3D12Resource*>(rt0.handle)->GetDesc();
  const uint32_t rt_w = static_cast<uint32_t>(rt_desc.Width);
  const uint32_t rt_h = rt_desc.Height;
  auto* d3d_dev = reinterpret_cast<ID3D12Device*>(dev->get_native());
  if (!ff7rt::water::EnsureSize(d3d_dev, rt_w, rt_h)) return skip("water resource allocation failed");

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
  const D3D12_CPU_DESCRIPTOR_HANDLE dsv{data.dsv};

  t_in_water_draw = true;

  // Pass 1: WaterGbufPS -> WaterGbuf (R.xyz) + WaterDepth (SV_Position.z), depth-tested against game's DSV.
  ff7rt::water::BeginGbuf(list);
  const D3D12_CPU_DESCRIPTOR_HANDLE water_rtv = ff7rt::water::RtvStart();
  list->OMSetRenderTargets(2, &water_rtv, TRUE, &dsv);
  list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(data.current.water_gbuf_pso));
  issue_draw();

  // Pass 2: WaterReflectCS -> trace 1 coherent ray per water pixel against our TLAS + sun/lamps/cascades/emissives.
  ff7rt::water::RecordTrace(list, water_in, g_emissive_reflections.load(std::memory_order_relaxed));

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
  list->SetGraphicsRootShaderResourceView(data.current.water_reflect_param, ff7rt::water::ReflectVa());
  list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(data.current.water_reflect_pso));
  issue_draw();

  ff7rt::water::EndShade(list);

  // Restore game's original graphics root signature, root arguments, and pipeline for any following draws.
  RestoreGraphics(list, data.graphics);
  list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(data.current_pipeline));

  t_in_water_draw = false;
  ++g_water_passes;
  return true;
}

void STDMETHODCALLTYPE HookedExecuteIndirect(ID3D12GraphicsCommandList* self, ID3D12CommandSignature* sig,
                                             UINT max_count, ID3D12Resource* arg_buf, UINT64 arg_off,
                                             ID3D12Resource* count_buf, UINT64 count_off) {
  if (!t_water_indirect.armed) {
    g_orig_execute_indirect(self, sig, max_count, arg_buf, arg_off, count_buf, count_off);
    return;
  }
  const WaterIndirectCtx ctx = t_water_indirect;
  t_water_indirect.armed = false;
  const bool handled = AtWaterDraw(ctx.cmd_list, *ctx.data, [&] {
    g_orig_execute_indirect(self, sig, max_count, arg_buf, arg_off, count_buf, count_off);
  });
  if (!handled) g_orig_execute_indirect(self, sig, max_count, arg_buf, arg_off, count_buf, count_off);
}

}  // namespace

void InstallExecuteIndirectHook(ID3D12GraphicsCommandList* native) {
  if (native == nullptr) return;
  std::call_once(g_execute_indirect_once, [native]() {
    void** vtbl = *reinterpret_cast<void***>(native);
    DWORD old_prot = 0;
    if (VirtualProtect(&vtbl[kExecuteIndirectVtblSlot], sizeof(void*), PAGE_READWRITE, &old_prot)) {
      g_orig_execute_indirect = reinterpret_cast<ExecuteIndirectFn>(vtbl[kExecuteIndirectVtblSlot]);
      vtbl[kExecuteIndirectVtblSlot] = reinterpret_cast<void*>(&HookedExecuteIndirect);
      DWORD dummy = 0;
      VirtualProtect(&vtbl[kExecuteIndirectVtblSlot], sizeof(void*), old_prot, &dummy);
    }
  });
}

bool OnDispatchMesh(command_list* cmd_list, uint32_t x, uint32_t y, uint32_t z) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr) return false;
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
      ++g_skipped_shadow_dispatches;
      return true;
    }
  }
  return false;
}

bool OnDrawOrDispatchIndirect(command_list* cmd_list, indirect_command type, resource, uint64_t, uint32_t, uint32_t) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr) return false;
  if (data->current.water && type != indirect_command::dispatch && g_orig_execute_indirect != nullptr) {
    // Let ReShade call native ExecuteIndirect so HookedExecuteIndirect gets the exact CommandSignature & CountBuffer.
    t_water_indirect = {true, cmd_list, data};
    return false;
  }
  if (data->current.ao_reader && data->ao_pending) AtAoReader(cmd_list, *data, type != indirect_command::draw &&
                                                                         type != indirect_command::draw_indexed);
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
      ++g_skipped_shadow_dispatches;
      return true;
    }
  }
  return false;
}

namespace {

constexpr uint8_t kCastsBit = 1, kMaskedBit = 2;  // a section's flags: drawn into a shadow map, cut out there by a mask

uint64_t SectionKey(uint64_t index_buffer, uint64_t first_byte, uint32_t index_count) {
  uint64_t h = index_buffer * 0x9E3779B97F4A7C15ull;
  h ^= first_byte + 0x632BE59BD9B4E019ull + (h << 6) + (h >> 2);
  h ^= uint64_t{index_count} + 0x85EBCA77C2B2AE63ull + (h << 6) + (h >> 2);
  return h;
}

// Lock-free probe of g_caster_table: returns true when `out` is authoritative (hit, or definitive miss with no overflow).
bool ProbeCasterFast(uint64_t key, uint8_t* out) {
  const uint64_t k = key != 0 ? key : 1;
  size_t idx = static_cast<size_t>(k ^ (k >> 30)) & kCasterTableMask;
  for (size_t probe = 0; probe < 64; ++probe) {
    const uint64_t slot_k = g_caster_table[idx].key.load(std::memory_order_acquire);
    if (slot_k == k) {
      *out = g_caster_table[idx].flags.load(std::memory_order_relaxed);
      return true;
    }
    if (slot_k == 0) {
      if (!g_caster_table_overflow.load(std::memory_order_acquire)) {
        *out = 0;
        return true;
      }
      return false;
    }
    idx = (idx + 1) & kCasterTableMask;
  }
  return false;
}

void NoteCaster(const CommandListData& data, uint32_t first_index, uint32_t index_count) {
  const CommandListData::VertexBuffer& ib = data.index_buffer;
  if (ib.buffer == 0) return;
  const uint64_t key = SectionKey(ib.buffer, ib.offset + uint64_t{first_index} * ib.stride, index_count);
  ++g_caster_draws;
  const uint8_t bits = kCastsBit | (data.current.shadow_masked ? kMaskedBit : 0);
  uint8_t cur = 0;
  if (g_casters_nonempty.load(std::memory_order_acquire) && ProbeCasterFast(key, &cur) && (cur & bits) == bits) return;
  std::lock_guard lock(g_casters_mutex);
  uint8_t& map_flags = g_casters[key];
  const uint8_t next = map_flags | bits;
  map_flags = next;
  const uint64_t k = key != 0 ? key : 1;
  size_t idx = static_cast<size_t>(k ^ (k >> 30)) & kCasterTableMask;
  bool stored = false;
  for (size_t probe = 0; probe < 64; ++probe) {
    const uint64_t slot_k = g_caster_table[idx].key.load(std::memory_order_relaxed);
    if (slot_k == k) {
      g_caster_table[idx].flags.store(next, std::memory_order_release);
      stored = true;
      break;
    }
    if (slot_k == 0) {
      g_caster_table[idx].flags.store(next, std::memory_order_relaxed);
      g_caster_table[idx].key.store(k, std::memory_order_release);
      stored = true;
      break;
    }
    idx = (idx + 1) & kCasterTableMask;
  }
  if (!stored) g_caster_table_overflow.store(true, std::memory_order_release);
  g_casters_nonempty.store(true, std::memory_order_release);
}

// A section's flags; before the first shadow pass everything casts.
uint8_t CasterFlags(uint64_t key) {
  if (!g_casters_nonempty.load(std::memory_order_acquire)) return kCastsBit;
  uint8_t flags = 0;
  if (ProbeCasterFast(key, &flags)) return flags;
  std::lock_guard lock(g_casters_mutex);
  if (g_casters.empty()) return kCastsBit;
  const auto it = g_casters.find(key);
  return it != g_casters.end() ? it->second : 0;
}

void SkipDraw(const char* why) {
  ++g_draws_skipped;
  std::lock_guard lock(g_draw_skip_mutex);
  g_draw_skip_why = why;
}

void ResolveBuffer(CommandListData::VertexBuffer& vb) {
  if (vb.resolved) return;
  if (vb.buffer != 0) {
    auto* r = reinterpret_cast<ID3D12Resource*>(vb.buffer);
    vb.gpu_va = r->GetGPUVirtualAddress();
    vb.buffer_size = r->GetDesc().Width;
  } else {
    vb.gpu_va = 0;
    vb.buffer_size = 0;
  }
  vb.resolved = true;
}

// A skinned or GPU scene draw of the base pass, or of a shadow pass (`shadow`: a caster, maybe out of view), in a frame
// whose draws are wanted: what our passes need, all of it checked against the buffers' sizes (our root views have no
// bounds checks). A base pass section that casts nothing in the game is taken for a check (WantsNonCasters), or every
// frame when its kind is wanted so (capture::Manager::TakesDraw: the non-casting props for reflections, the skinned ones
// for the characters' faces).
void RecordDraw(command_list* cmd_list, CommandListData& data, uint32_t index_count, uint32_t instance_count,
                uint32_t first_index, int32_t vertex_offset, uint32_t first_instance, bool shadow) {
  const Timer timer(kCbDraw);
  const DrawLayout& l = data.current.layout;
  if (!l.ok) return SkipDraw("its pipeline's inputs are not the known ones");
  device* dev = cmd_list->get_device();
  const auto* layouts = ff7r::Layouts::Of(dev);
  if (layouts == nullptr) return;
  ff7rt::capture::DrawRecord r;
  r.skinned = data.current.draw == Draw::skinned;
  ff7rt::draws::Geometry& g = r.geometry;
  // Positions: float3, a stream of their own.
  CommandListData::VertexBuffer& pos = data.vertex_buffers[l.pos_slot];
  ResolveBuffer(pos);
  if (pos.buffer == 0 || pos.stride != 12 || pos.offset % 4 != 0 || pos.offset >= pos.buffer_size)
    return SkipDraw("no float3 position stream");
  g.positions = pos.gpu_va + pos.offset;
  g.vertex_count = static_cast<uint32_t>(std::min<uint64_t>((pos.buffer_size - pos.offset) / 12, 0xFFFFFFFFu));
  // Indices: 16 or 32 bits, from a 4-byte aligned address.
  CommandListData::VertexBuffer& ib = data.index_buffer;
  ResolveBuffer(ib);
  const uint64_t first = ib.offset + uint64_t{first_index} * ib.stride;
  if (ib.buffer == 0 || (ib.stride != 2 && ib.stride != 4) ||
      first + uint64_t{index_count} * ib.stride > ib.buffer_size || ib.buffer_size - (first & ~uint64_t{3}) > 0xFFFFFFFFu)
    return SkipDraw("no index buffer in range");
  r.section = SectionKey(ib.buffer, first, index_count);
  const bool may_mask = l.uv_slot != 0xFF && l.mask.reg != 0xFF;
  const uint8_t caster = shadow && !may_mask ? kCastsBit : CasterFlags(r.section);
  r.shadow = shadow;
  r.casts = shadow || (caster & kCastsBit) != 0;
  if (!g_manager.TakesDraw(r.casts, r.skinned)) {
    ++g_draws_noncasting_left_out;
    return;
  }
  g.indices = ib.gpu_va + (first & ~uint64_t{3});
  g.index_byte_offset = static_cast<uint32_t>(first & 3);
  g.index_bytes = static_cast<uint32_t>(ib.buffer_size - (first & ~uint64_t{3}));
  g.index_count = index_count;
  g.index_size = ib.stride;
  g.base_vertex = vertex_offset;
  // Cached descriptor/root-CBV locations for (current_pipeline, graphics.layout) in this command list.
  const uint64_t pipe_key = data.current_pipeline, layout_key = data.graphics.layout.handle;
  CommandListData::DrawBindCache* bind = nullptr;
  for (auto& e : data.draw_bind_cache)
    if (e.pipeline == pipe_key && e.layout == layout_key && pipe_key != 0) {
      bind = &e;
      break;
    }
  if (bind == nullptr) {
    bind = &data.draw_bind_cache[data.draw_bind_next++ & 7u];
    *bind = {};
    bind->pipeline = pipe_key;
    bind->layout = layout_key;
    bind->has_srv = layouts->LocateShaderResource(data.graphics.layout, data.graphics.tables, shader_stage::vertex,
                                                  l.srv.reg, l.srv.space, &bind->srv);
    uint32_t param = 0;
    if (layouts->LocateRootConstantBuffer(data.graphics.layout, shader_stage::vertex, l.view.reg, l.view.space, &param))
      bind->view_param = param;
    if (r.skinned && layouts->LocateRootConstantBuffer(data.graphics.layout, shader_stage::vertex, l.primitive.reg,
                                                       l.primitive.space, &param))
      bind->primitive_param = param;
    if (may_mask)
      bind->has_mask = layouts->LocateShaderResource(data.graphics.layout, data.graphics.tables, shader_stage::pixel,
                                                     l.mask.reg, l.mask.space, &bind->mask);
  }
  ff7r::Layouts::Slot slot = bind->srv;
  if (!bind->has_srv || slot.param >= data.graphics.tables.size() || data.graphics.tables[slot.param].handle == 0) {
    if (!layouts->LocateShaderResource(data.graphics.layout, data.graphics.tables, shader_stage::vertex, l.srv.reg,
                                       l.srv.space, &slot) ||
        slot.param >= data.graphics.tables.size() || data.graphics.tables[slot.param].handle == 0)
      return SkipDraw("its BoneMatrices or GPU scene is in no bound table");
    bind->srv = slot;
    bind->has_srv = true;
  }
  const D3D12_GPU_DESCRIPTOR_HANDLE srv = {data.graphics.tables[slot.param].handle +
                                           uint64_t{slot.binding} * g_srv_increment};
  r.heap = HeapOfCached(dev, data, srv.ptr);
  if (r.heap == nullptr) return SkipDraw("its descriptor is in no known heap");
  const auto param_range = [&](uint32_t param) -> const buffer_range* {
    if (param >= data.graphics.buffers.size() || data.graphics.buffers[param].type != descriptor_type::constant_buffer)
      return nullptr;
    return &data.graphics.buffers[param].range;
  };
  const buffer_range* view = param_range(bind->view_param);
  r.view = view != nullptr ? Address(*view) : 0;
  if (r.view == 0) return SkipDraw("no View constant buffer");
  ViewIdentityOf(data, *view);
  r.view_key = data.view_key;
  r.view_frame = data.view_frame;
  if (r.skinned) {
    CommandListData::VertexBuffer& skin = data.vertex_buffers[l.skin_slot];
    ResolveBuffer(skin);
    if (skin.buffer == 0 || skin.stride == 0 || skin.stride % 4 != 0 || skin.offset % 4 != 0 ||
        skin.offset >= skin.buffer_size || skin.buffer_size - skin.offset > 0xFFFFFFFFu)
      return SkipDraw("no skin stream");
    g.skin = skin.gpu_va + skin.offset;
    g.skin_stride = skin.stride;
    g.skin_bytes = static_cast<uint32_t>(skin.buffer_size - skin.offset);
    g.index_at = l.index_at;
    g.weight_at = l.weight_at;
    g.extra_index_at = l.extra_index_at;
    g.extra_weight_at = l.extra_weight_at;
    g.bones = srv;
    const buffer_range* prim = param_range(bind->primitive_param);
    r.primitive = prim != nullptr ? Address(*prim) : 0;
    if (r.primitive == 0) return SkipDraw("no Primitive constant buffer");
  } else {
    CommandListData::VertexBuffer& ids = data.vertex_buffers[l.id_slot];
    ResolveBuffer(ids);
    const uint64_t at = ids.offset + uint64_t{first_instance} * ids.stride + l.id_offset;
    if (ids.buffer == 0 || ids.stride < 4 || at % 4 != 0 || instance_count == 0 ||
        at + uint64_t{instance_count - 1} * ids.stride + 4 > ids.buffer_size || ids.buffer_size - at > 0xFFFFFFFFu)
      return SkipDraw("no primitive ID stream in range");
    r.ids = ids.gpu_va + at;
    r.id_stride = ids.stride;
    r.id_bytes = static_cast<uint32_t>(ids.buffer_size - at);
    r.instance_count = instance_count;
    r.scene = srv;
  }
  // A section the game's shadow pass cuts out by its mask: the base pass's descriptor of the mask and its UVs.
  if ((caster & kMaskedBit) != 0 && may_mask) {
    CommandListData::VertexBuffer& uv = data.vertex_buffers[l.uv_slot];
    ResolveBuffer(uv);
    const uint64_t uv_from = uv.offset + l.uv_at;
    ff7r::Layouts::Slot mask_slot = bind->mask;
    bool mask_ok = bind->has_mask && mask_slot.param < data.graphics.tables.size() &&
                   data.graphics.tables[mask_slot.param].handle != 0;
    if (!mask_ok) {
      mask_ok = layouts->LocateShaderResource(data.graphics.layout, data.graphics.tables, shader_stage::pixel,
                                              l.mask.reg, l.mask.space, &mask_slot) &&
                mask_slot.param < data.graphics.tables.size() && data.graphics.tables[mask_slot.param].handle != 0;
      if (mask_ok) {
        bind->mask = mask_slot;
        bind->has_mask = true;
      }
    }
    if (uv.buffer != 0 && uv.stride >= 4 && uv_from % 4 == 0 && uv_from + 4 <= uv.buffer_size && mask_ok) {
      r.mask = {data.graphics.tables[mask_slot.param].handle + uint64_t{mask_slot.binding} * g_srv_increment};
      if (HeapOfCached(dev, data, r.mask.ptr) == r.heap) {
        g.uvs = uv.gpu_va + uv_from;
        g.uv_stride = uv.stride;
        g.uv_bytes = static_cast<uint32_t>(std::min<uint64_t>(uv.buffer_size - uv_from, 0xFFFFFFFFu));
        r.masked = true;
      }
    }
  }
  g_manager.AtDraw(&data.work, r);
  ++g_draws_recorded;
  if (shadow) ++g_draws_shadow;
  if (!r.casts) ++g_draws_not_casting;
  if (r.masked) ++g_draws_masked;
}

void SkipSun(const std::string& why) {
  ++g_sun_skipped;
  std::lock_guard lock(g_sun_skip_mutex);
  g_sun_skip_why = why;
}

void SkipAo(const std::string& why) {
  ++g_ao_skipped;
  std::lock_guard lock(g_ao_skip_mutex);
  g_ao_skip_why = why;
}

void SkipLocal(const std::string& why) {
  ++g_local_skipped;
  std::lock_guard lock(g_local_skip_mutex);
  g_local_skip_why = why;
}

// A plain 2D texture (one sample, one layer) behind a render target view, or null.
ID3D12Resource* PlainTarget(device* dev, uint64_t rtv) {
  if (rtv == 0) return nullptr;
  const resource r = dev->get_resource_from_view(resource_view{rtv});
  if (r.handle == 0) return nullptr;
  auto* texture = reinterpret_cast<ID3D12Resource*>(r.handle);
  const D3D12_RESOURCE_DESC desc = texture->GetDesc();
  return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.SampleDesc.Count == 1 &&
                 desc.DepthOrArraySize == 1
             ? texture
             : nullptr;
}

// A sun shadow projection draw: its render target is the light attenuation texture (B8G8R8A8 in Kalm; any single-sample
// 2D format is taken, in case another add-on such as RenoDX upgraded it: the pass makes a pipeline per format), in
// RENDER_TARGET now.
void NoteAttenuation(command_list* cmd_list, CommandListData& data) {
  ++g_sun_projection_draws;
  if (data.rtv_count == 0) return;
  ID3D12Resource* texture = PlainTarget(cmd_list->get_device(), data.rtvs[0]);
  if (texture == nullptr) return;
  data.attenuation = texture;
  data.attenuation_state = D3D12_RESOURCE_STATE_RENDER_TARGET;
  if (data.sun_drawn_in_list) data.local_attenuation_pending = true;
}

// A local-light shadow projection draw (mask 0xC writing .z/.w of LightAttenuationTexture right before a shadowed
// local-light draw): captures the attenuation texture and marks the very next local-light draw as shadowed (Tier 1).
void NoteLocalProjection(command_list* cmd_list, CommandListData& data) {
  ++g_local_projection_draws;
  if (data.rtv_count == 0) return;
  ID3D12Resource* texture = PlainTarget(cmd_list->get_device(), data.rtvs[0]);
  if (texture == nullptr) return;
  data.attenuation = texture;
  data.attenuation_state = D3D12_RESOURCE_STATE_RENDER_TARGET;
  data.local_attenuation_pending = true;
}

// The game's AO resolve (stage 3): its render target 0 is the AO texture (R8 in Kalm; any single-sample 2D format is
// taken), in RENDER_TARGET now, written over the resolve's viewport. Our AO pass is due at the next reader.
void NoteAoResolve(command_list* cmd_list, CommandListData& data) {
  ++g_ao_resolves;
  if (data.rtv_count == 0 || data.viewport_count == 0) return;
  ID3D12Resource* texture = PlainTarget(cmd_list->get_device(), data.rtvs[0]);
  if (texture == nullptr) return;
  data.ao = texture;
  data.ao_state = D3D12_RESOURCE_STATE_RENDER_TARGET;
  data.ao_viewport = data.viewports[0];
  data.ao_pending = true;
}

// Prepares inputs, game state, TLAS scene and SceneFit verdict at a light draw (shared by AO, sun, Tier 1 local shadow
// and Tier 2 unshadowed local shadow). On true, AtLightDraw has started pass timing (caller must finish with
// g_manager.AtPassDone and Mark(kBackToGame)).
bool PrepareLightPass(command_list* cmd_list, CommandListData& data, ff7rt::screen::Inputs& in,
                      ff7rt::capture::Manager::TimingKind timing, ff7rt::screen::GameState* out_game,
                      std::string* why) {
  if (data.in_render_pass) {
    *why = "drawn inside a render pass";
    return false;
  }
  if (data.rtv_count == 0) {
    *why = "no render targets known";
    return false;
  }
  device* dev = cmd_list->get_device();
  const auto* layouts = ff7r::Layouts::Of(dev);
  if (layouts == nullptr) {
    *why = "no descriptor tracking";
    return false;
  }
  if (!CanRestore(*layouts, data.graphics, why, "graphics")) return false;
  const LightLayout& l = data.current.lighting;
  // The game's descriptors of the scene depth and G-buffers A and B in its pixel shader's table.
  const auto table_entry = [&](const ff7r::Binding& b, D3D12_GPU_DESCRIPTOR_HANDLE* handle) {
    ff7r::Layouts::Slot slot;
    if (!layouts->LocateShaderResource(data.graphics.layout, data.graphics.tables, shader_stage::pixel, b.reg, b.space,
                                       &slot) ||
        slot.param >= data.graphics.tables.size() || data.graphics.tables[slot.param].handle == 0)
      return false;
    handle->ptr = data.graphics.tables[slot.param].handle + uint64_t{slot.binding} * g_srv_increment;
    return true;
  };
  const auto root_range = [&](const ff7r::Binding& b) -> const buffer_range* {
    uint32_t param = 0;
    if (b.reg == 0xFF ||
        !layouts->LocateRootConstantBuffer(data.graphics.layout, shader_stage::pixel, b.reg, b.space, &param) ||
        param >= data.graphics.buffers.size() || data.graphics.buffers[param].type != descriptor_type::constant_buffer)
      return nullptr;
    return &data.graphics.buffers[param].range;
  };
  if (!table_entry(l.depth, &in.depth) || !table_entry(l.gbuffer_a, &in.gbuffer_a) ||
      !table_entry(l.gbuffer_b, &in.gbuffer_b)) {
    *why = "the scene depth or G-buffers are in no bound table (" + layouts->Describe(data.graphics.layout) + ")";
    return false;
  }
  // Stage 4: G-buffer C for the sections' albedo when the draw binds it (without it the pass samples nothing).
  if (l.gbuffer_c.reg == 0xFF || !table_entry(l.gbuffer_c, &in.gbuffer_c)) in.gbuffer_c = {};
  const buffer_range* view = root_range(l.view);
  const buffer_range* light = root_range(l.light);
  in.view = view != nullptr ? Address(*view) : 0;
  in.light = light != nullptr ? Address(*light) : 0;
  const bool needs_light = in.kind != ff7rt::screen::Kind::kAo;
  if (in.view == 0 || (needs_light && in.light == 0)) {
    *why = "no View or DeferredLightUniforms constant buffer";
    return false;
  }
  ViewIdentityOf(data, *view);  // the view whose scene the rays trace
  const uint64_t view_key = data.view_key;
  in.ao_frame = data.view_frame & 0xFFFFu;  // the AO's rays move on with the game's frame
  in.ao_white = RrForm(kRrAo);              // the RR form: white noise a pixel and frame
  in.sun_frame = data.view_frame;
  in.local_frame = data.view_frame;
  // The game's state as it set it in this list.
  ff7rt::screen::GameState& game = *out_game;
  game = {};
  using RootArg = ff7rt::screen::GameState::RootArg;
  game.root_signature = reinterpret_cast<ID3D12RootSignature*>(data.graphics.layout.handle);
  const size_t params = std::max({data.graphics.tables.size(), data.graphics.buffers.size(),
                                  data.graphics.constants.size()});
  game.args.resize(params);
  for (size_t i = 0; i < params; ++i) {
    RootArg& a = game.args[i];
    if (i < data.graphics.tables.size() && data.graphics.tables[i].handle != 0) {
      a.kind = RootArg::Kind::kTable;
      a.value = data.graphics.tables[i].handle;
    } else if (i < data.graphics.buffers.size() && Address(data.graphics.buffers[i].range) != 0) {
      const descriptor_type type = data.graphics.buffers[i].type;
      a.kind = type == descriptor_type::constant_buffer               ? RootArg::Kind::kCbv
               : type == descriptor_type::buffer_shader_resource_view ? RootArg::Kind::kSrv
               : type == descriptor_type::buffer_unordered_access_view ? RootArg::Kind::kUav
                                                                       : RootArg::Kind::kNone;
      a.value = Address(data.graphics.buffers[i].range);
    } else if (i < data.graphics.constants.size() && !data.graphics.constants[i].empty()) {
      a.kind = RootArg::Kind::kConstants;
      a.constants = data.graphics.constants[i];
    }
  }
  game.pipeline = reinterpret_cast<ID3D12PipelineState*>(data.current_pipeline);
  game.topology = data.topology;
  game.render_target_count = data.rtv_count;
  for (uint32_t i = 0; i < data.rtv_count; ++i) game.render_targets[i].ptr = static_cast<SIZE_T>(data.rtvs[i]);
  game.depth_stencil.ptr = static_cast<SIZE_T>(data.dsv);
  game.viewport_count = data.viewport_count;
  game.scissor_count = data.scissor_count;
  memcpy(game.viewports, data.viewports, sizeof(game.viewports));
  memcpy(game.scissors, data.scissors, sizeof(game.scissors));
  auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  // The view's scene is built at its first light draw that asks (a compute pass and the TLAS): the game's compute
  // state, when it set one in this list, goes back after it (none before the light draws in Kalm's lighting list).
  const bool compute_set = data.compute.layout != 0;
  if (compute_set && !CanRestore(*layouts, data.compute, why)) return false;
  ff7rt::capture::Manager::SceneView scene;
  Mark(list, Marker::kSceneAtLight);
  if (!g_manager.AtLightDraw(list, &data.work, in.view, view_key, &scene, why, timing)) {
    Mark(list, Marker::kBackToGame);
    return false;
  }
  JudgeFit(list, data, in.depth, in.view, scene);  // our pass discards where our scene does not fit the view
  in.TakeScene(scene);
  in.fit = ff7rt::scene_fit::Address();
  // Sample pre-lamp SceneColor (base-pass emissive only) once per view right before the first light draw (AtAoReader).
  // Unbind RTVs before transitioning SceneColor out of RENDER_TARGET for CopyTextureRegion, then rebind them after so
  // callers that skip screen_pass::Record (e.g. PathTraced AtAoReader) never draw into a decompressed/unbound RTV.
  if (in.kind == ff7rt::screen::Kind::kAo && scene.sample_cell != ff7rt::survey::kNoSampleCell &&
      g_emissive_reflections.load(std::memory_order_relaxed) && data.view_pre_exposure > 0.0f && data.rtv_count > 0) {
    if (ID3D12Resource* scene_color = PlainTarget(dev, data.rtvs[0])) {
      static std::atomic<uint32_t> emissive_samplings{0};
      const uint32_t cell =
          ff7rt::survey::SectionEmissiveCell(emissive_samplings.fetch_add(1, std::memory_order_relaxed));
      list->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
      bool sampled = false;
      {
        std::lock_guard lock(g_screen_mutex);
        sampled = g_screen_pass.RecordEmissive(list, in, scene_color, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                               1.0f / data.view_pre_exposure, cell);
      }
      if (sampled) ++g_emissive_passes;
      list->OMSetRenderTargets(game.render_target_count, game.render_target_count != 0 ? game.render_targets : nullptr,
                               FALSE, game.depth_stencil.ptr != 0 ? &game.depth_stencil : nullptr);
    }
  }
  if (compute_set) RestoreCompute(list, data.compute);
  return true;
}

// Our pass of `in.kind` at a light draw (AO, sun, or Tier 1 local shadow), with the bindings of the draw's pipeline:
// the view's scene, then our pass into in.target, then the game's state back for its draw.
bool PassAtLightDraw(command_list* cmd_list, CommandListData& data, ff7rt::screen::Inputs& in,
                     ff7rt::capture::Manager::TimingKind timing, Marker marker, std::string* why) {
  ff7rt::screen::GameState game;
  if (!PrepareLightPass(cmd_list, data, in, timing, &game, why)) return false;
  auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  bool recorded = false;
  Mark(list, marker);
  {
    std::lock_guard lock(g_screen_mutex);
    recorded = g_screen_pass.Record(list, in, game, why);
  }
  g_manager.AtPassDone(list, &data.work);
  Mark(list, Marker::kBackToGame);
  if (!recorded) ff7rt::screen::RestoreGame(list, game, false, false);  // PrepareLightPass changed compute/PSO/RTV state
  return recorded;
}

// The sun's light draw, for our ambient light (stage 5 step 2a): its DeferredLightUniforms' Color (+32, lux) and
// Direction (+48, toward the sun), read on the CPU from the game's upload buffer, whether our sun pass runs or not.
void NoteSunLight(command_list* cmd_list, CommandListData& data) {
  const ff7r::Binding& light = data.current.lighting.light;
  const auto* layouts = ff7r::Layouts::Of(cmd_list->get_device());
  uint32_t param = 0;
  if (layouts == nullptr || light.reg == 0xFF ||
      !layouts->LocateRootConstantBuffer(data.graphics.layout, shader_stage::pixel, light.reg, light.space, &param) ||
      param >= data.graphics.buffers.size() || data.graphics.buffers[param].type != descriptor_type::constant_buffer)
    return;
  float uniforms[28];  // full 112-byte DeferredLightUniforms (stage 7: GameSunRadiance + SourceRadius)
  if (!ReadUploaded(data, data.graphics.buffers[param].range, sizeof(uniforms), uniforms)) return;
  SunLight sun;
  memcpy(sun.rows, uniforms, sizeof(sun.rows));
  memcpy(sun.color, uniforms + 8, 12);
  const float* d = uniforms + 12;
  const float length = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
  if (!(length > 0)) return;
  for (int i = 0; i < 3; ++i) sun.to_sun[i] = d[i] / length;
  sun.seen = true;
  std::lock_guard lock(g_sun_light_mutex);
  g_sun_light = sun;
}

// A local light's draw (stage 5's lamps, docs/plan.md "Lamps"): its DeferredLightUniforms read on the CPU from the
// game's upload ring, its lamp kept for this list's SampleGI (and returned for AtLocalLight without a second read).
bool NoteLamp(command_list* cmd_list, CommandListData& data, ff7rt::lamps::GameUniforms* out_uniforms,
              ff7rt::lamps::Lamp* out_lamp) {
  ++g_lamp_draws;
  const ff7r::Binding& u = data.current.light_uniforms;
  uint32_t param = data.lamp_bind_param;
  if (data.lamp_bind_pipeline != data.current_pipeline || data.lamp_bind_layout != data.graphics.layout.handle) {
    const auto* layouts = ff7r::Layouts::Of(cmd_list->get_device());
    param = 0xFFFFFFFFu;
    if (layouts != nullptr && u.reg != 0xFF)
      layouts->LocateRootConstantBuffer(data.graphics.layout, shader_stage::pixel, u.reg, u.space, &param);
    data.lamp_bind_pipeline = data.current_pipeline;
    data.lamp_bind_layout = data.graphics.layout.handle;
    data.lamp_bind_param = param;
  }
  ff7rt::lamps::GameUniforms uniforms;
  ff7rt::lamps::Lamp lamp;
  if (param >= data.graphics.buffers.size() || data.graphics.buffers[param].type != descriptor_type::constant_buffer ||
      !ReadUploaded(data, data.graphics.buffers[param].range, sizeof(uniforms), &uniforms)) {
    ++g_lamp_reads_failed;
    return false;
  }
  if (!ff7rt::lamps::FromUniforms(uniforms, &lamp)) return false;
  if (data.drawn_lamps.size() < 1024) data.drawn_lamps.push_back(lamp);
  if (out_uniforms != nullptr) *out_uniforms = uniforms;
  if (out_lamp != nullptr) *out_lamp = lamp;
  return true;
}

// This list's lamps into the kept list at its SampleGI (the probes' block), against the View's frustum (its
// TranslatedWorldToClip and PreViewTranslation read on the CPU); new lamps logged once each. With ProbesLamps on, the
// kept lamps for the probes' rays (*address, *count), else none.
void UpdateLamps(CommandListData& data, const buffer_range& view, D3D12_GPU_VIRTUAL_ADDRESS* address,
                 uint32_t* count, D3D12_GPU_VIRTUAL_ADDRESS* remap_address, uint32_t* prev_count) {
  *address = 0;
  *count = 0;
  if (remap_address != nullptr) *remap_address = 0;
  if (prev_count != nullptr) *prev_count = 0;
  static_assert(FF7RT_VIEW_TRANSLATED_WORLD_TO_CLIP == 0, "the View is read from its start");
  uint8_t bytes[FF7RT_VIEW_PRE_VIEW_TRANSLATION + 12];
  float clip[16], pre[3];
  const bool frustum = data.current.gi_view_clip && ReadUploaded(data, view, sizeof(bytes), bytes);
  if (frustum) {
    memcpy(clip, bytes, sizeof(clip));
    memcpy(pre, bytes + FF7RT_VIEW_PRE_VIEW_TRANSLATION, sizeof(pre));
  }
  LARGE_INTEGER now = {}, frequency = {};
  QueryPerformanceCounter(&now);
  QueryPerformanceFrequency(&frequency);
  const double seconds = static_cast<double>(now.QuadPart) / static_cast<double>(frequency.QuadPart);
  std::vector<std::string> lines;
  {
    std::lock_guard lock(g_lamps_mutex);
    if (frustum) {
      g_kept_lamps.Update(data.drawn_lamps, clip, pre, data.view_camera, seconds, ff7rt::lamps::Settings{});
    } else {
      // No frustum to keep lamps out of view by: this frame's alone, at once (no fades: the list starts anew).
      const float none[16] = {};
      const float zero[3] = {};
      ff7rt::lamps::Settings at_once;
      at_once.fade_seconds = 0;
      g_kept_lamps.Clear();
      g_kept_lamps.Update(data.drawn_lamps, none, zero, data.view_camera, seconds, at_once);
      ++g_lamp_window.no_frustum;
    }
    const ff7rt::lamps::Stats& s = g_kept_lamps.stats();
    LampWindow& w = g_lamp_window;
    ++w.updates;
    w.most_drawn = std::max(w.most_drawn, s.drawn);
    w.most_kept = std::max(w.most_kept, s.kept);
    w.most_marked = std::max(w.most_marked, s.marked);
    w.most_gone = std::max(w.most_gone, s.gone);
    w.most_fading_in = std::max(w.most_fading_in, s.fading_in);
    w.most_fading_out = std::max(w.most_fading_out, s.fading_out);
    w.dropped_in_view += s.dropped_in_view;
    w.dropped_far += s.dropped_far;
    w.dropped_old += s.dropped_old;
    w.over += s.over;
    for (const ff7rt::lamps::Lamp& l : data.drawn_lamps) {
      if (g_lamps_logged.size() >= kLampsLogged) break;
      if (std::any_of(g_lamps_logged.begin(), g_lamps_logged.end(),
                      [&](const ff7rt::lamps::Lamp& k) { return ff7rt::lamps::SameLight(k, l); }))
        continue;
      g_lamps_logged.push_back(l);
      double d = 0;
      for (int a = 0; a < 3; ++a) d += (l.position[a] - data.view_camera[a]) * (l.position[a] - data.view_camera[a]);
      char line[320];
      snprintf(line, sizeof(line),
               "A lamp (%zu): %s at %.0f %.0f %.0f cm (world), %.0f m from the camera, radius %.0f cm, colour %.0f "
               "%.0f %.0f, source %.0f cm%s.",
               g_lamps_logged.size(), l.spot_cos > -2 ? "a spot" : "a point light", l.position[0], l.position[1],
               l.position[2], std::sqrt(d) / 100, 1 / l.inv_radius, l.color[0], l.color[1], l.color[2],
               l.source_radius,
               l.spot_cos > -2 ? (", cone " + std::to_string(static_cast<int>(std::acos(std::clamp(l.spot_cos, -1.0f,
                                                                                                    1.0f)) *
                                                                             57.29578f)) +
                                  " degrees")
                                     .c_str()
                               : "");
      lines.push_back(line);
    }
    // The kept lamps and those lately gone (lamps build 4: their marks let the probes follow a lamp's coming and going);
    // none in the tests' key's no-lamps state.
    if (g_probes_lamps && g_probes_test_state.load(std::memory_order_relaxed) != kProbesTestNoLamps &&
        !g_kept_lamps.given().empty()) {
      *count = static_cast<uint32_t>(g_kept_lamps.given().size());
      ff7rt::lamps::GridStats grid;
      *address = ff7rt::probes::UploadLamps(g_kept_lamps.given().data(), *count, true, &grid);
      if (*address == 0) *count = 0;
      if (*address != 0) {  // under g_lamps_mutex, in the window above
        w.grid_entries = std::max(w.grid_entries, grid.entries);
        w.grid_most = std::max(w.grid_most, grid.most);
        w.grid_most_live = std::max(w.grid_most_live, grid.most_live);
        w.grid_coarsened += grid.coarsened != 0;
        w.grid_none += grid.dims[0] == 0;
        w.grid_cell = std::max(w.grid_cell, grid.cell);
        if (remap_address != nullptr && prev_count != nullptr && !g_kept_lamps.remap().empty()) {
          const uint32_t prev_n = static_cast<uint32_t>(g_kept_lamps.remap().size());
          *remap_address = ff7rt::direct_light::UploadRemap(g_kept_lamps.remap().data(), prev_n);
          *prev_count = *remap_address != 0 ? prev_n : 0u;
        }
      }
    }
  }
  data.drawn_lamps.clear();
  for (const std::string& line : lines) g_part.Log(reshade::log::level::info, line);
}

// The sun's light draw: its view's scene, then our visibility into the light attenuation texture, then the game's
// state back for its draw.
void AtSunDraw(command_list* cmd_list, CommandListData& data) {
  ++g_sun_draws;
  data.sun_drawn_in_list = true;
  data.local_attenuation_pending = false;
  if (!SunOn() || !g_screen_ready || !g_manager_ready || !data.usable) return;
  const Timer timer(kCbLight);
  if (data.attenuation == nullptr) return SkipSun("no sun shadow projection before it in its command list");
  ff7rt::screen::Inputs in;
  in.kind = ff7rt::screen::Kind::kSun;
  in.target = data.attenuation;
  in.target_state = data.attenuation_state;
  in.normal_bias = g_normal_bias;
  in.normal_scale = g_normal_scale;
  in.light_bias = g_light_bias;
  in.hair_bias = g_hair_bias;
  // The RR form: each pixel's ray at a random point of the sun's disc a frame (sun_shadow.hlsl).
  in.sun_disc = RrForm(kRrSun);
  in.sun_frame = data.view_frame;
  std::string why;
  if (PassAtLightDraw(cmd_list, data, in, ff7rt::capture::Manager::kSunPass, Marker::kSunPass, &why)) {
    ++g_sun_passes;
    g_sun_ran_at = g_presents.load(std::memory_order_relaxed);
  } else {
    SkipSun(why);
  }
}

bool LocalSoftEnabled() {
  const int ov = g_local_soft_override.load(std::memory_order_relaxed);
  return ov >= 0 ? ov != 0 : RrForm(kRrSun);
}

// Ensures data.view_clip / data.view_camera are populated from the current draw's pixel View CBV (no-op once read).
void EnsureLightView(command_list* cmd_list, CommandListData& data) {
  if (data.view_clip_valid || !data.current.local_layout) return;
  const auto* layouts = ff7r::Layouts::Of(cmd_list->get_device());
  uint32_t param = 0;
  const ff7r::Binding& v = data.current.lighting.view;
  if (layouts == nullptr || v.reg == 0xFF ||
      !layouts->LocateRootConstantBuffer(data.graphics.layout, shader_stage::pixel, v.reg, v.space, &param) ||
      param >= data.graphics.buffers.size() || data.graphics.buffers[param].type != descriptor_type::constant_buffer)
    return;
  ViewIdentityOf(data, data.graphics.buffers[param].range);
}

// Projects a local light's CullSphere conservatively to a pixel scissor rectangle inside the render target (and active
// viewport/scissor), plus distance from camera to sphere surface (`edge_dist`, cm). False if behind camera or offscreen.
bool ProjectCullSphereToScissor(const CommandListData& data, const ff7rt::lamps::Lamp& lamp, uint32_t rt_w,
                                uint32_t rt_h, D3D12_RECT* out_rect, float* out_edge_dist) {
  const float viewport[4] = {data.viewport_count > 0 ? data.viewports[0].TopLeftX : 0.0f,
                             data.viewport_count > 0 ? data.viewports[0].TopLeftY : 0.0f,
                             data.viewport_count > 0 ? data.viewports[0].Width : static_cast<float>(rt_w),
                             data.viewport_count > 0 ? data.viewports[0].Height : static_cast<float>(rt_h)};
  ff7rt::lamps::Box bounds;
  bounds.left = std::clamp<LONG>(static_cast<LONG>(std::floor(viewport[0])), 0, static_cast<LONG>(rt_w));
  bounds.top = std::clamp<LONG>(static_cast<LONG>(std::floor(viewport[1])), 0, static_cast<LONG>(rt_h));
  bounds.right = std::clamp<LONG>(static_cast<LONG>(std::ceil(viewport[0] + viewport[2])), bounds.left,
                                  static_cast<LONG>(rt_w));
  bounds.bottom = std::clamp<LONG>(static_cast<LONG>(std::ceil(viewport[1] + viewport[3])), bounds.top,
                                   static_cast<LONG>(rt_h));
  if (data.scissor_count > 0) {
    bounds.left = std::max<LONG>(bounds.left, data.scissors[0].left);
    bounds.top = std::max<LONG>(bounds.top, data.scissors[0].top);
    bounds.right = std::min<LONG>(bounds.right, data.scissors[0].right);
    bounds.bottom = std::min<LONG>(bounds.bottom, data.scissors[0].bottom);
  }
  ff7rt::lamps::Box box;
  if (!ff7rt::lamps::ScreenBox(lamp, data.view_clip_valid ? data.view_clip : nullptr, data.view_pre_translation,
                               data.view_camera, viewport, bounds, &box, out_edge_dist))
    return false;
  *out_rect = {box.left, box.top, box.right, box.bottom};
  return true;
}

// Local-light shadow pass:
//   - Tier 1 (`data.local_attenuation_pending`): replaces the game's shadow-mapped LightAttenuationTexture directly
//     right before the game's shadowed local-light draw; returns false so the game executes its draw normally.
//   - Tier 2 (unshadowed local light, when `g_local_unshadowed` is on and light passes radius/distance/count filters):
//     redirects the game's draw to our scratch RT, sub-rect copies to a linear root-SRV buffer, and additively
//     composites unshadowed pixels onto SceneColor; returns true to suppress the duplicate game draw.
bool AtLocalLight(command_list* cmd_list, CommandListData& data, bool have_lamp,
                  const ff7rt::lamps::GameUniforms& uniforms, const ff7rt::lamps::Lamp& lamp,
                  const ff7rt::screen::DrawCall* indexed_draw) {
  const bool is_shadowed = data.local_attenuation_pending;
  data.local_attenuation_pending = false;
  if (is_shadowed) {
    ++g_local_shadowed_draws;
    if (!LocalOn() || !g_screen_ready || !g_manager_ready || !data.usable || !have_lamp) return false;
    if ((uniforms.context_bits & 0x20000) == 0) return false;
    const Timer timer(kCbLight);
    if (data.attenuation == nullptr) {
      SkipLocal("no local shadow attenuation texture");
      return false;
    }
    if (!data.current.local_layout) {
      SkipLocal("local light shadow inputs not known");
      return false;
    }
    EnsureLightView(cmd_list, data);
    const D3D12_RESOURCE_DESC desc = data.attenuation->GetDesc();
    D3D12_RECT scissor = {};
    float edge_dist = 0.0f;
    if (!ProjectCullSphereToScissor(data, lamp, static_cast<uint32_t>(desc.Width), desc.Height, &scissor, &edge_dist))
      return false;
    ff7rt::screen::Inputs in;
    in.kind = ff7rt::screen::Kind::kLocal;
    in.target = data.attenuation;
    in.target_state = data.attenuation_state;
    in.normal_bias = g_normal_bias;
    in.normal_scale = g_normal_scale;
    in.light_bias = g_light_bias;
    in.hair_bias = g_hair_bias;
    in.local_soft = LocalSoftEnabled();
    in.local_frame = data.view_frame;
    in.local_clearance = g_local_clearance;
    in.own_scissor = true;
    in.scissor = scissor;
    std::string why;
    if (PassAtLightDraw(cmd_list, data, in, ff7rt::capture::Manager::kLocalPass, Marker::kLocalPass, &why))
      ++g_local_passes;
    else
      SkipLocal(why);
    return false;
  }

  // Tier 2: optional ray-traced shadows for large nearby unshadowed room lights.
  if (indexed_draw == nullptr || !have_lamp || !LocalOn() || !g_local_unshadowed || !g_screen_ready ||
      !g_manager_ready || !data.usable || !data.current.local_layout)
    return false;
  const float radius = lamp.inv_radius > 0.0f ? 1.0f / lamp.inv_radius : 0.0f;
  if (radius < g_local_unshadowed_min_radius) return false;
  if (data.rtv_count == 0) return false;
  ID3D12Resource* scene_color = PlainTarget(cmd_list->get_device(), data.rtvs[0]);
  if (scene_color == nullptr) return false;
  EnsureLightView(cmd_list, data);
  const D3D12_RESOURCE_DESC sc_desc = scene_color->GetDesc();
  D3D12_RECT box = {};
  float edge_dist = 0.0f;
  if (!ProjectCullSphereToScissor(data, lamp, static_cast<uint32_t>(sc_desc.Width), sc_desc.Height, &box, &edge_dist))
    return false;
  if (edge_dist > g_local_unshadowed_max_dist) return false;
  {
    std::lock_guard lock(g_local_pick_mutex);
    const float screens = float(box.right - box.left) * float(box.bottom - box.top) /
                          (float(sc_desc.Width) * float(sc_desc.Height));
    if (!g_local_pick.Take(edge_dist, screens, g_local_unshadowed_max_count, g_local_unshadowed_max_screens))
      return false;
  }

  const Timer timer(kCbLight);
  ff7rt::screen::Inputs in;
  in.kind = ff7rt::screen::Kind::kLocalComposite;
  in.normal_bias = g_normal_bias;
  in.normal_scale = g_normal_scale;
  in.light_bias = g_light_bias;
  in.hair_bias = g_hair_bias;
  in.local_soft = LocalSoftEnabled();
  in.local_frame = data.view_frame;
  in.local_clearance = g_local_unshadowed_clearance;
  ff7rt::screen::GameState game;
  std::string why;
  if (!PrepareLightPass(cmd_list, data, in, ff7rt::capture::Manager::kLocalPass, &game, &why)) {
    SkipLocal(why);
    return false;
  }
  auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  bool recorded = false;
  Mark(list, Marker::kLocalPass);
  {
    std::lock_guard lock(g_screen_mutex);
    recorded = g_screen_pass.RecordLocalUnshadowed(list, in, game, scene_color, box, *indexed_draw, &why);
  }
  g_manager.AtPassDone(list, &data.work);
  Mark(list, Marker::kBackToGame);
  if (!recorded) {
    if (game.pipeline != nullptr) list->SetPipelineState(game.pipeline);
    SkipLocal(why);
    return false;
  }
  ++g_local_unshadowed_passes;
  return true;
}

// The AO texture's first reader after the game's resolve in this list (stage 3; Kalm: the first local light's draw, or
// the sun's draw when no local light comes first): our AO into the texture, over the resolve's viewport, before the
// draw reads it. Once per resolve: the later readers (the other lights, the sun, the ambient composite) read ours. A
// dispatch (the composite) cannot take our pass: the game's AO stays when it reads first.
void AtAoReader(command_list* cmd_list, CommandListData& data, bool dispatch) {
  data.ao_pending = false;
  ++g_ao_first_readers;
  if (!AoOn() || !g_screen_ready || !g_manager_ready || !data.usable) return;
  if (PathTracedActive() && g_direct_ready.load(std::memory_order_relaxed)) {
    // PathTraced traces exact direct shadows and ignores the AO texture in Composite (kOurs).
    // Do NOT mutate command-list state (scene build / JudgeFit / CopyTextureRegion on SceneColor / RestoreGame)
    // right before the first AO reader draw (typically sun_light): AtSampleGi builds the scene and runs JudgeFit
    // cleanly in compute, and AtCompositeDirect samples pre-lamp OutTextureColor UAV (+ section albedo) right
    // before DirectLightPT, leaving the game's lighting draws completely untouched when Fit != 0 (e.g. Pause Menu).
    // Still stamp g_ao_ran_at so the game's SSAO chain stays skipped under ReplaceWhereFits where Fit == 0.
    g_ao_ran_at = g_presents.load(std::memory_order_relaxed);
    return;
  }
  const Timer timer(kCbLight);
  if (dispatch) return SkipAo("its first reader is a dispatch");
  if (!data.current.ao_layout) return SkipAo("its first reader's bindings are not the known ones");
  ff7rt::screen::Inputs in;
  in.kind = ff7rt::screen::Kind::kAo;
  in.target = data.ao;
  in.target_state = data.ao_state;
  in.ao_rays = RrForm(kRrAo) ? g_rr_ao_rays.load(std::memory_order_relaxed) : g_ao_rays;
  in.ao_radius = g_ao_radius;
  if (ProbesLight()) {  // the probes hold the larger enclosures: the AO the occlusion finer than they are at each point
    in.ao_probe_spacing_factor = g_probes_ao_spacing;
    ff7rt::probes::CascadesForAo(in.ao_probe_spacings, in.ao_probe_reach, in.ao_probe_z_shift);
  }
  in.ao_normal_bias = g_ao_normal_bias;
  in.ao_normal_scale = g_ao_normal_scale;
  in.ao_strength = g_ao_strength;
  in.ao_power = g_ao_power;
  in.own_rect = true;
  in.viewport = data.ao_viewport;
  std::string why;
  if (PassAtLightDraw(cmd_list, data, in, ff7rt::capture::Manager::kAoPass, Marker::kAoPass, &why)) {
    ++g_ao_passes;
    g_ao_ran_at = g_presents.load(std::memory_order_relaxed);
  } else {
    SkipAo(why);
  }
}

// Stage 6: the game's SSR draw: its render target 0 is the SSR texture the composite reads (R16G16B16A16 in Kalm), in
// RENDER_TARGET now.
void NoteSsr(command_list* cmd_list, CommandListData& data) {
  ++g_ssr_draws;
  if (data.rtv_count == 0) return;
  device* dev = cmd_list->get_device();
  ID3D12Resource* texture = PlainTarget(dev, data.rtvs[0]);
  if (texture == nullptr) return;
  data.ssr_texture = texture;
  data.ssr_state = D3D12_RESOURCE_STATE_RENDER_TARGET;
  // Its scene depth, G-buffers and motion vectors for our reflections' passes at the composite (all or none).
  data.ssr_depth = data.ssr_gbuffer_a = data.ssr_gbuffer_b = data.ssr_velocity = {};
  const auto* layouts = ff7r::Layouts::Of(dev);
  if (!data.current.ssr_inputs || layouts == nullptr) return;
  D3D12_GPU_DESCRIPTOR_HANDLE handles[4] = {};
  const ff7r::Binding bindings[4] = {data.current.ssr_depth, data.current.ssr_gbuffer_a, data.current.ssr_gbuffer_b,
                                     data.current.ssr_velocity};
  for (int i = 0; i < 4; ++i)
    if (!BoundEntry(dev, *layouts, data.graphics, shader_stage::pixel, bindings[i], false, &handles[i])) return;
  data.ssr_depth = handles[0];
  data.ssr_gbuffer_a = handles[1];
  data.ssr_gbuffer_b = handles[2];
  data.ssr_velocity = handles[3];
}

// A pass of the game's that ours replace (docs/plan.md, "The game's passes ours replace, as the default"): its draw
// recorded by us under our scene's fit predicate, so that it runs only where our scene does not fit the view, and, with
// `clear` 0 or more, its render target 0 cleared to that in its place where the scene fits; the original then
// suppressed. False, nothing recorded, in a render pass (the predicate's barriers) or without the scene's fit.
bool ReplaceWhereFits(command_list* cmd_list, const CommandListData& data, const ff7rt::screen::DrawCall& draw,
                      float clear) {
  if (data.in_render_pass || !g_fit_ready.load(std::memory_order_relaxed) || (clear >= 0 && data.rtv_count == 0))
    return false;
  auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  ff7rt::scene_fit::BeginPredicate(list, ff7rt::scene_fit::Run::kWhereNotFits);
  if (draw.indexed)
    list->DrawIndexedInstanced(draw.index_count, draw.instance_count, draw.first_index, draw.vertex_offset,
                               draw.first_instance);
  else
    list->DrawInstanced(draw.index_count, draw.instance_count, draw.first_index, draw.first_instance);
  if (clear >= 0) {
    ff7rt::scene_fit::Predicate(list, ff7rt::scene_fit::Run::kWhereFits);
    const float color[4] = {clear, clear, clear, clear};
    list->ClearRenderTargetView(D3D12_CPU_DESCRIPTOR_HANDLE{static_cast<SIZE_T>(data.rtvs[0])}, color, 0, nullptr);
  }
  ff7rt::scene_fit::EndPredicate(list);
  return true;
}

// At a draw (`draw` its arguments): the sun's, local lights', and AO's notes and passes, and SSR's note. Returns true
// when the draw is a lighting/projection draw (not a character/prop caster draw). `*suppress_draw` is set true when
// Tier 2 local shadows already executed the game's draw into our scratch RT and composited it onto SceneColor, and for
// the game's passes ours replace, recorded under our scene's fit predicate (ReplaceWhereFits).
bool AtLightingDraw(command_list* cmd_list, CommandListData& data, const ff7rt::screen::DrawCall& draw,
                    bool* suppress_draw) {
  bool scratch = false;
  bool& suppress = suppress_draw != nullptr ? *suppress_draw : scratch;
  const bool pt_skip = PathTracedActive() && g_direct_ready.load(std::memory_order_relaxed);
  if (data.current.sun_projection) {
    NoteAttenuation(cmd_list, data);
    // Where ours replace it, the texture starts the frame at 1 (docs/recon.md) until ours write it.
    if (((g_skip_sun_projection.load(std::memory_order_relaxed) && SunOn() && OursRanLately(g_sun_ran_at)) ||
         pt_skip) &&
        ReplaceWhereFits(cmd_list, data, draw, -1.0f)) {
      ++g_skipped_sun_projections;
      suppress = true;
    }
    return true;
  }
  if (data.current.local_projection) {
    NoteLocalProjection(cmd_list, data);
    if (pt_skip && ReplaceWhereFits(cmd_list, data, draw, -1.0f)) {
      ++g_skipped_local_projections;
      suppress = true;
    }
    return true;
  }
  if (data.current.ssr) {
    NoteSsr(cmd_list, data);
    // Where ours replace it: no reflection of the game's (alpha 0, the composite takes its captures), ours over it.
    if (g_skip_ssr.load(std::memory_order_relaxed) && ReflectionsOn() && OursRanLately(g_reflections_ran_at) &&
        ReplaceWhereFits(cmd_list, data, draw, 0.0f)) {
      ++g_skipped_ssr;
      suppress = true;
      return true;
    }
  }
  // The AO chain goes under the predicate from its main draw (the judgement it meets is the frame before's: ours judge
  // at the first light pass, after the chain), its blurs with it; its resolve's place, where the scene fits, the AO
  // texture unoccluded (1), ours over it at the first reader. The resolve's second target, the history the next frame's
  // main draw reads, keeps what it had there.
  if (data.current.ao_main && g_skip_ao.load(std::memory_order_relaxed) && AoOn() && OursRanLately(g_ao_ran_at) &&
      ReplaceWhereFits(cmd_list, data, draw, -1.0f)) {
    data.ao_chain_skipped = true;
    ++g_skipped_ao_draws;
    suppress = true;
    return true;
  }
  if (data.ao_chain_skipped && data.current.ao_blur && !data.current.ao_resolve &&
      ReplaceWhereFits(cmd_list, data, draw, -1.0f)) {
    ++g_skipped_ao_draws;
    suppress = true;
    return true;
  }
  if (data.current.ao_resolve) {
    NoteAoResolve(cmd_list, data);
    if (data.ao_chain_skipped) {
      data.ao_chain_skipped = false;
      if (ReplaceWhereFits(cmd_list, data, draw, 1.0f)) {
        ++g_skipped_ao_resolves;
        suppress = true;
        return true;
      }
    }
  }
  ff7rt::lamps::GameUniforms lamp_uniforms = {};
  ff7rt::lamps::Lamp lamp = {};
  bool have_lamp = false;
  if (data.current.local_light) have_lamp = NoteLamp(cmd_list, data, &lamp_uniforms, &lamp);
  if (data.current.ao_reader && data.ao_pending) AtAoReader(cmd_list, data, false);
  if (data.current.local_light) {
    if (pt_skip && ReplaceWhereFits(cmd_list, data, draw, -1.0f)) {
      data.direct_skipped_lights = true;
      data.local_attenuation_pending = false;
      ++g_skipped_local_lights;
      suppress = true;
      return true;
    }
    if (AtLocalLight(cmd_list, data, have_lamp, lamp_uniforms, lamp, draw.indexed ? &draw : nullptr) &&
        suppress_draw != nullptr)
      *suppress_draw = true;
    return true;
  }
  if (data.current.sun_light && (g_gi_enabled || pt_skip)) NoteSunLight(cmd_list, data);
  if (data.current.sun_light) {
    if (pt_skip && ReplaceWhereFits(cmd_list, data, draw, -1.0f)) {
      data.sun_drawn_in_list = true;
      data.local_attenuation_pending = false;
      data.direct_skipped_lights = true;
      ++g_skipped_sun_lights;
      suppress = true;
      return true;
    }
    AtSunDraw(cmd_list, data);
  }
  return data.current.sun_light;
}

// skip_shadows: a shadow map's depth draw or dispatch skipped after our scene has recorded it (1 every map, 2 the sun's
// atlas, 3 the lamps'). Whose map it is by its shape: the sun's cascades share one atlas wider than tall (8760: 4096 x
// 2048), a lamp's map is square (2048).
bool SkipShadow(command_list* cmd_list, CommandListData& data) {
  if (!LightingOn()) return false;
  const uint32_t mode = g_skip_shadows.load(std::memory_order_relaxed);
  if (mode == 0) return false;
  if (mode == 1) return true;
  if (data.dsv == 0) return false;
  if (data.shadow_dsv != data.dsv) {
    device* dev = cmd_list->get_device();
    const resource texture = dev->get_resource_from_view(resource_view{data.dsv});
    data.shadow_dsv = data.dsv;
    data.shadow_dsv_kind = 0;
    if (texture.handle != 0) {
      const resource_desc desc = dev->get_resource_desc(texture);
      data.shadow_dsv_kind = desc.texture.width > desc.texture.height ? 1 : 2;
    }
  }
  return data.shadow_dsv_kind == (mode == 2 ? 1 : 2);
}

}  // namespace

bool OnDraw(command_list* cmd_list, uint32_t vertex_count, uint32_t instance_count, uint32_t first_vertex,
            uint32_t first_instance) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr) return false;
  if (data->current.water) {
    auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
    if (AtWaterDraw(cmd_list, *data,
                    [&] { list->DrawInstanced(vertex_count, instance_count, first_vertex, first_instance); }))
      return true;
  }
  const ff7rt::screen::DrawCall draw = {false, vertex_count, instance_count, first_vertex, 0, first_instance};
  bool suppress = false;
  AtLightingDraw(cmd_list, *data, draw, &suppress);
  return suppress;
}

bool OnDrawIndexed(command_list* cmd_list, uint32_t index_count, uint32_t instance_count, uint32_t first_index,
                   int32_t vertex_offset, uint32_t first_instance) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr) return false;
  if (data->current.water) {
    auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
    if (AtWaterDraw(cmd_list, *data, [&] {
          list->DrawIndexedInstanced(index_count, instance_count, first_index, vertex_offset, first_instance);
        }))
      return true;
  }
  const ff7rt::screen::DrawCall draw = {true, index_count, instance_count, first_index, vertex_offset, first_instance};
  bool suppress = false;
  if (AtLightingDraw(cmd_list, *data, draw, &suppress)) return suppress;
  const bool shadow = data->current.shadow_depth;
  bool skip = false;
  if (shadow) {
    NoteCaster(*data, first_index, index_count);
    if (data->current.draw == Draw::none) ++g_shadow_draws_other;
    skip = SkipShadow(cmd_list, *data);
    if (skip) ++g_skipped_shadow_draws;
  }
  if (data->current.draw == Draw::none) return skip;
  ++g_draws[static_cast<int>(data->current.draw)];
  // The base pass draws into the G-buffer (seven targets); the shadow passes (ShadowDepthPass) draw every caster near
  // enough to shadow the picture, in view and out of it, with the base pass's View frame and translation (docs/recon.md,
  // "The sun's shadow passes' draws"); prepass and velocity draws bind at most one target and no ShadowDepthPass.
  if (g_manager_ready && data->usable && (data->render_targets >= 4 || shadow) && g_manager.WantsDraws())
    RecordDraw(cmd_list, *data, index_count, instance_count, first_index, vertex_offset, first_instance, shadow);
  return skip;
}

// Just before the game closes the command list: the base pass surveys, cuts and readback copies. Nothing of the
// game's follows in this list, so nothing needs putting back.
void OnCloseCommandList(command_list* cmd_list) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  // Lists with our work: readbacks, base pass or masked prepass dispatches (the masked prepass runs in lists of its
  // own, with no base pass) and their materials, or the check frame's draws.
  if (data == nullptr || !data->usable ||
      (data->work.records.empty() && data->work.bases.empty() && data->work.masked.empty() &&
       data->work.materials.empty() && data->work.draws.empty()))
    return;
  const Timer timer(kCbClose);
  Mark(reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native()), Marker::kClose);
  g_manager.AtClose(reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native()), &data->work);
}

void OnExecuteCommandList(command_queue* queue, command_list* cmd_list) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr || !data->work.HasWork()) return;
  const Timer timer(kCbSubmit);
  g_manager.AtExecute(reinterpret_cast<ID3D12CommandQueue*>(queue->get_native()), &data->work);
}

}  // namespace ff7rt::addon
