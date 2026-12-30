// SPDX-License-Identifier: MIT
#include <windows.h>

#include <algorithm>

#include "common/links.hpp"
#include "common/recent.hpp"
#include "runtime.hpp"

namespace vegfix::runtime {

namespace {
device* owner = nullptr;
// The present count at NPC Motion's last call to FF7VH_ColorBeforeSoftEdges (0: never): the composite takes a snapshot
// of the scene colour first while it asks (kSnapshotRequestPresents presents).
std::atomic<uint64_t> g_snapshot_asked{0};

vegfix::SoftEdges* g_soft = nullptr;  // created with the device
std::string g_soft_error;
std::atomic<uint64_t> g_layers_depth{0};  // the depth texture hair was last drawn against: the main view's
// The hair draws and the blends so far, and the last frame's (BeginFrame) for the overlay.
std::atomic<uint32_t> g_layer_draws{0}, g_layer_draws_shown{0};
std::atomic<uint32_t> g_composites{0}, g_composites_shown{0};
// Blends left out because the fog draw's command list had no compute root signature to put back after the blend's
// passes, since the last line about frames without a blend (CountFrame); and the blends made with the scene
// colour in another state than a render target's, with the last such state.
// The motion written beside the hair (the G-buffer pass's seventh target), and the state the game leaves it in once it
// is drawn. (Not the render-target state: barriers are recorded on other threads, ahead of the blend, and that one is
// the next frame's. Taking it for this frame's dropped the kept light in one frame of eight, 2026-12-27.)
std::atomic<uint64_t> g_layers_velocity{0};
std::atomic<uint32_t> g_velocity_state{0};
std::atomic<uint32_t> g_kept{0}, g_unkept{0};  // blends with the light kept from the frame before, and without
std::atomic<uint32_t> g_no_velocity{0}, g_velocity_odd_state{0};  // of those without: no texture; its last state
std::atomic<uint32_t> g_velocity_changes{0};                      // times the motion's texture was another
// The scene colour whose blend waits for what the game draws see-through (0: none), how many did and how many of those
// were finished.
std::atomic<uint64_t> g_unfinished{0};
std::atomic<uint32_t> g_waited{0}, g_finished{0};
std::atomic<uint32_t> g_jitter_read{0};  // blends that knew the camera's jitter, since the last reload
// Why the latest did not, for the log.
enum class JitterMiss : uint32_t { kNone, kOff, kShader, kRegister, kUnbound, kUnmapped, kRange };
constexpr const char* kJitterMisses[] = {"",
                                         "switched off",
                                         "the fog shader not looked into",
                                         "View in no root parameter",
                                         "View not bound",
                                         "View not readable",
                                         "out of range"};
std::atomic<JitterMiss> g_jitter_miss{JitterMiss::kNone};
std::atomic<uint32_t> g_blends_moved{0}, g_blend_moved_state{0};
std::atomic<int> g_soft_shader{0};        // SoftEdgesShader at the last ReloadKey: 1 in use, -1 not usable
std::atomic<uint64_t> g_layers_drawn{0};  // the present count at the last hair draw
// The largest G-buffer pass with hair draws since the last present: the layers follow the main view's size.
std::atomic<uint64_t> g_largest{0};  // width << 32 | height
uint32_t g_presents_smaller = 0;
// What the game has bound on a command list: the layers' draws and the soft-edge passes record native commands in
// the middle of the game's, and put this state back afterwards.
struct __declspec(uuid("3b8f1f2e-5d0c-4a7e-9c61-2f7e8d4b6a15")) CmdState {
  std::shared_ptr<Recording> use;

  Recording* Track(command_list* list) {
    if (!use) {
      auto* pool = ff7r::OwnData<Recordings>::Of(list->get_device());
      if (pool) use = pool->Begin(reinterpret_cast<ID3D12GraphicsCommandList*>(list->get_native()));
    }
    return use.get();
  }

  uint64_t original = 0;       // the pipeline the game bound
  uint64_t bound = 0;          // the pipeline actually bound: a patched clone or the original
  LayerPipelines layers = {};  // its layer pipelines, if any
  bool fog = false;            // it is the fog pass
  FogView fog_view;
  uint32_t rtv_count = 0;
  uint64_t rtvs[8] = {};
  uint64_t dsv = 0;
  float blend_factor[4] = {1.0f, 1.0f, 1.0f, 1.0f};  // D3D12's default; ReShade reports it with 8 bits per channel

  // Compute root signature and arguments, and the graphics descriptor tables.
  struct RootArg {
    enum Kind : uint8_t { kNone, kTable, kCbv, kSrv, kUav, kConstants } kind = kNone;
    uint64_t value = 0;               // GPU descriptor handle or GPU virtual address
    std::vector<uint32_t> constants;  // kConstants alone: with another kind they are of an argument before
    std::vector<uint8_t> constants_set;
  };
  uint64_t compute_layout = 0;
  std::vector<RootArg> compute;
  uint64_t graphics_layout = 0;
  std::vector<uint64_t> graphics_tables;
  std::vector<buffer_range> graphics_buffers;  // constant buffers bound as root descriptors

  // Set at the fog draw: the composite runs before the next command on this list.
  bool pending = false;
  uint64_t pending_scene = 0;
  uint32_t pending_state = 0;    // D3D12_RESOURCE_STATES
  float pending_jitter[2] = {};  // SoftEdges::Settings::jitter_back

  RootArg& ComputeArg(uint64_t layout, uint32_t index) {
    if (layout != compute_layout) {  // a new root signature: earlier arguments are gone
      compute_layout = layout;
      for (RootArg& arg : compute) arg.kind = RootArg::kNone;
    }
    if (compute.size() <= index) compute.resize(index + 1);
    return compute[index];
  }

  // A new graphics root signature: earlier arguments are gone.
  void GraphicsLayout(uint64_t layout) {
    if (layout == graphics_layout) return;
    graphics_layout = layout;
    graphics_tables.clear();
    graphics_buffers.clear();
  }

  // As a list begins. (What the vectors hold stays allocated: the game begins lists many times a frame.)
  void Reset() {
    std::vector<RootArg> args = std::move(compute);
    std::vector<uint64_t> tables = std::move(graphics_tables);
    std::vector<buffer_range> buffers = std::move(graphics_buffers);
    *this = CmdState();
    for (RootArg& arg : args) arg.kind = RootArg::kNone;
    tables.clear();
    buffers.clear();
    compute = std::move(args);
    graphics_tables = std::move(tables);
    graphics_buffers = std::move(buffers);
  }
};

CmdState* State(command_list* cmd_list) {
  return ff7r::OwnData<CmdState>::Of(cmd_list);
}

bool SoftEdgesOn(command_list* list = nullptr) {
  return g_soft != nullptr && (!list || list->get_device() == owner) &&
         g_soft_enabled.load(std::memory_order_relaxed) && g_soft_active.load(std::memory_order_relaxed) &&
         g_active.load(std::memory_order_relaxed);
}

// Puts the game's state back after the add-on's compute passes. Binding no tables makes ReShade set the game's
// descriptor heaps again, and its compute root signature where it has set one; then the compute arguments,
// the graphics descriptor tables (the heaps were switched) and the pipeline.
void RestoreGameState(command_list* cmd_list, const CmdState& st) {
  auto* const native = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  cmd_list->bind_descriptor_tables(st.compute_layout != 0 ? shader_stage::all_compute : static_cast<shader_stage>(0),
                                   {st.compute_layout}, 0, 0, nullptr);
  for (uint32_t i = 0; i < st.compute.size(); ++i) {
    const auto& arg = st.compute[i];
    switch (arg.kind) {
      case CmdState::RootArg::kTable:
        native->SetComputeRootDescriptorTable(i, {arg.value});
        break;
      case CmdState::RootArg::kCbv:
        native->SetComputeRootConstantBufferView(i, arg.value);
        break;
      case CmdState::RootArg::kSrv:
        native->SetComputeRootShaderResourceView(i, arg.value);
        break;
      case CmdState::RootArg::kUav:
        native->SetComputeRootUnorderedAccessView(i, arg.value);
        break;
      case CmdState::RootArg::kConstants:
        for (uint32_t k = 0; k < arg.constants.size(); ++k)
          if (arg.constants_set[k]) native->SetComputeRoot32BitConstant(i, arg.constants[k], k);
        break;
      default:
        break;
    }
  }
  for (uint32_t i = 0; i < st.graphics_tables.size(); ++i)
    if (st.graphics_tables[i] != 0) native->SetGraphicsRootDescriptorTable(i, {st.graphics_tables[i]});
  if (st.bound != 0) native->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(st.bound));
}

// After the fog draw: put the hair together in the lit scene. The scene colour is taken
// in the state it is in by then (OnBarrier follows it): in some frames the game takes it out of the render-target
// state right after the fog draw (to 0xC0, a shader resource), before any command the blend can run at. Leaving the
// blend out there was hair without its soft tips for that frame, single frames while the camera turns (2026-12-09).
void RunPendingComposite(command_list* cmd_list, CmdState* st) {
  if (st == nullptr || !st->pending) return;
  st->pending = false;
  auto* const native = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  if (!SoftEdgesOn(cmd_list)) return;
  vegfix::SoftEdges::Settings settings;
  for (uint32_t i = 0; i < settings.kTunes; ++i) settings.tune[i] = g_soft_tune[i].load();
  settings.depth = reinterpret_cast<ID3D12Resource*>(g_layers_depth.load());
  // (The motion only where the game has made it readable by compute shaders, as it does after the G-buffer pass.)
  if ((g_velocity_state.load() & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) != 0)
    settings.velocity = reinterpret_cast<ID3D12Resource*>(g_layers_velocity.load());
  ++(settings.velocity != nullptr ? g_kept : g_unkept);
  if (g_layers_velocity.load() == 0) ++g_no_velocity;
  else if (settings.velocity == nullptr) g_velocity_odd_state = g_velocity_state.load();
  std::copy_n(st->pending_jitter, 2, settings.jitter_back);
  settings.debug = g_soft_debug.load();
  const uint64_t asked = g_snapshot_asked.load();
  settings.present = g_presents.load();
  settings.snapshot = asked != 0 && settings.present <= asked + kSnapshotRequestPresents;
  // (Ray Reconstruction alone asks for the colour before, and it runs where the light is ray-traced. NPC Motion.)
  settings.noise = settings.snapshot ? static_cast<uint32_t>(settings.present) | 0x80000000u : 0;
  // Out of the render-target state nothing see-through is drawn into it any more.
  settings.later = g_soft_later.load() && st->pending_state == D3D12_RESOURCE_STATE_RENDER_TARGET;
  if (st->pending_state != D3D12_RESOURCE_STATE_RENDER_TARGET) {
    g_blend_moved_state = st->pending_state;
    ++g_blends_moved;
  }
  if (!st->Track(cmd_list)) return;
  g_soft->Composite(native, reinterpret_cast<ID3D12Resource*>(st->pending_scene),
                    static_cast<D3D12_RESOURCE_STATES>(st->pending_state), settings, st->use.get());
  g_unfinished = reinterpret_cast<uint64_t>(g_soft->unfinished());
  if (g_unfinished.load() != 0) ++g_waited;
  RestoreGameState(cmd_list, *st);
  ++g_composites;
}

// The game takes the scene colour out of the render-target state: all that is see-through is drawn, and nothing can
// have read the colour since the blend. Nearly always once a frame, for the depth of field or the upscaler. (Where low
// resolution smoke comes back over it afterwards, that lies before the hair whole.) The rest of the blend is recorded
// here, whatever the options say by now: until it is, half the hair is missing.
void FinishBlend(command_list* cmd_list, CmdState& st, uint64_t scene, uint32_t state) {
  if (g_soft == nullptr || cmd_list->get_device() != owner || !g_unfinished.compare_exchange_strong(scene, 0)) return;
  if (!st.Track(cmd_list)) return;
  if (!g_soft->Finish(reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native()),
                      reinterpret_cast<ID3D12Resource*>(scene), static_cast<D3D12_RESOURCE_STATES>(state),
                      st.use.get()))
    return;
  RestoreGameState(cmd_list, st);
  ++g_finished;
}

uint64_t PackSize(uint32_t width, uint32_t height) {
  return static_cast<uint64_t>(width) << 32 | height;
}
uint64_t Pixels(uint64_t packed) {
  return (packed >> 32) * (packed & 0xFFFFFFFF);
}

// The size of a command list's first render target, or 0.
uint64_t TargetSize(command_list* cmd_list, const CmdState& st, resource* target) {
  if (st.rtv_count == 0 || st.rtvs[0] == 0) return 0;
  device* const dev = cmd_list->get_device();
  const resource res = dev->get_resource_from_view({st.rtvs[0]});
  if (res == 0) return 0;
  if (target != nullptr) *target = res;
  const resource_desc desc = dev->get_resource_desc(res);
  return PackSize(desc.texture.width, desc.texture.height);
}

// The motion's texture among a hair draw's targets: 16-bit pairs of the view's size.
void FindVelocity(command_list* cmd_list, const CmdState& st, uint64_t size) {
  constexpr uint32_t kTarget = 6;
  uint64_t found = 0;
  if (st.rtv_count > kTarget && st.rtvs[kTarget] != 0) {
    device* const dev = cmd_list->get_device();
    if (const resource res = dev->get_resource_from_view({st.rtvs[kTarget]}); res != 0) {
      const resource_desc desc = dev->get_resource_desc(res);
      const format format = desc.texture.format;
      if (PackSize(desc.texture.width, desc.texture.height) == size &&
          (format == format::r16g16_unorm || format == format::r16g16_typeless))
        found = res.handle;
    }
  }
  if (found != g_layers_velocity.load(std::memory_order_relaxed)) {
    g_layers_velocity = found;
    ++g_velocity_changes;
  }
}

// A character draw in the G-buffer pass: draw its layers first. `draw` repeats the game's draw call on the native
// command list.
template <typename Draw>
void DrawLayers(command_list* cmd_list, CmdState* st, Draw&& draw) {
  if (st == nullptr || st->layers.back() == 0 || st->dsv == 0 || !SoftEdgesOn(cmd_list)) return;
  const uint64_t size = TargetSize(cmd_list, *st, nullptr);
  if (size == 0) return;
  // The layers follow the largest G-buffer pass, the main view; smaller views (scene captures) get none.
  for (uint64_t largest = g_largest.load();
       Pixels(size) > Pixels(largest) && !g_largest.compare_exchange_weak(largest, size);) {
  }
  const uint32_t width = static_cast<uint32_t>(size >> 32), height = static_cast<uint32_t>(size);
  if (!g_soft->Matches(width, height)) {
    // Grow to a larger view at once. A smaller one is a scene capture, or the render resolution went down, which the
    // housekeeping at the presents follows.
    if (g_soft->width() != 0 && Pixels(size) <= Pixels(PackSize(g_soft->width(), g_soft->height()))) return;
    if (!g_soft->EnsureSize(width, height)) return;
  }
  if (const uint64_t depth = cmd_list->get_device()->get_resource_from_view({st->dsv}).handle;
      depth != g_layers_depth.load(std::memory_order_relaxed))
    g_layers_depth = depth;
  FindVelocity(cmd_list, *st, size);
  auto lock = g_soft->LockLayers(*st->use, width, height);
  if (!lock) return;

  auto* const native = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  const D3D12_CPU_DESCRIPTOR_HANDLE dsv = {st->dsv};
  const float id = vegfix::SoftEdges::DrawId(g_layer_draws.fetch_add(1));
  const float blend_factor[4] = {id, id, id, id};
  g_layers_drawn = g_presents.load();
  native->OMSetBlendFactor(blend_factor);
  const auto draw_into = [&](uint64_t pipeline, D3D12_CPU_DESCRIPTOR_HANDLE targets,
                             D3D12_CPU_DESCRIPTOR_HANDLE depth) {
    native->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(pipeline));
    native->OMSetRenderTargets(vegfix::SoftEdges::kTargets, &targets, TRUE, &depth);
    draw(native);
  };
  vegfix::SoftEdges::CentreSamples(native, true);
  draw_into(st->layers[0], g_soft->layer_rtvs(), g_soft->layer_dsv());
  vegfix::SoftEdges::CentreSamples(native, false);
  draw_into(st->layers[1], g_soft->visible_rtvs(), dsv);
  native->OMSetBlendFactor(st->blend_factor);
  D3D12_CPU_DESCRIPTOR_HANDLE rtvs[8];
  for (uint32_t i = 0; i < st->rtv_count; ++i) rtvs[i] = {st->rtvs[i]};
  native->OMSetRenderTargets(st->rtv_count, rtvs, FALSE, &dsv);
  native->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(st->bound));
}

// Counts the game's frame that has just ended: its hair draws and blends for the overlay, and the frames with hair
// drawn and none blended, which are hair without its soft tips for that frame: said once in 600 frames (the first 20
// times). The blends are recorded in the frames' order on the thread that begins them. The draws are recorded on
// others, ahead of it: near a frame's end they are partly the next one's.
void CountFrame() {
  static std::mutex mutex;
  static uint32_t draws_before = 0, blends_before = 0, window = 0, unblended = 0, lines = 0, unfinished = 0;
  std::lock_guard lock(mutex);
  const uint32_t draws = g_layer_draws.load(), blends = g_composites.load();
  g_layer_draws_shown = draws - draws_before;
  g_composites_shown = blends - blends_before;
  if (draws != draws_before && blends == blends_before) ++unblended;
  draws_before = draws;
  blends_before = blends;
  if (++window < 600) return;
  // (A blend may wait as this frame begins.)
  const uint32_t missed = g_waited.load() - g_finished.load(),
                 dropped = missed > unfinished + 1 ? missed - unfinished : 0;
  if ((unblended != 0 || dropped != 0) && lines < 20) {
    ++lines;
    g_part.Log(reshade::log::level::warning, "Soft edges: " + std::to_string(unblended) +
                                                 " of the last 600 frames had hair drawn and none " + "blended, " +
                                                 std::to_string(dropped) + " a blend that was not finished.");
  }
  unfinished = missed;
  window = 0;
  unblended = 0;
}

// The game clears the scene depth: a frame of its main view begins, before anything of it is drawn against that depth.
// The coverage is cleared here too, in the game's own command list: the blend leaves it clean, but a frame with no fog
// pass to blend after left its hair in it. (Until 2026-12-25 it was cleared at the present, on the queue ReShade
// names there. Frame generation presents from another queue, in the middle of the next frame.)
void BeginFrame(command_list* cmd_list) {
  if (cmd_list->get_device() != owner) return;
  if (!SoftEdgesOn(cmd_list)) {
    if (g_soft != nullptr) g_soft->Clear(nullptr);
    return;
  }
  auto* st = State(cmd_list);
  if (!st || !st->Track(cmd_list)) {
    g_soft->Clear(nullptr);
    return;
  }
  g_soft->Clear(reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native()), st->use.get());
  CountFrame();
}

// The camera's jitter of the frame before less this frame's, in pixels, from the View buffer of the fog draw about to
// be recorded. False: it cannot be read (the kept light then keeps to the pixels, as before 2026-12-27).
bool ReadJitterBack(command_list* cmd_list, const CmdState& st, uint64_t size, float (&back)[2]) {
  const auto miss = [](JitterMiss why) {
    g_jitter_miss = why;
    return false;
  };
  if (!g_soft_jitter.load(std::memory_order_relaxed)) return miss(JitterMiss::kOff);
  if (!st.fog_view.known) return miss(JitterMiss::kShader);
  device* const dev = cmd_list->get_device();
  const ff7r::Layouts* const layouts = ff7r::Layouts::Of(dev);
  uint32_t param = 0;
  if (layouts == nullptr || !layouts->LocateRootConstantBuffer({st.graphics_layout}, shader_stage::pixel,
                                                               st.fog_view.view.reg, st.fog_view.view.space, &param))
    return miss(JitterMiss::kRegister);
  if (param >= st.graphics_buffers.size() || st.graphics_buffers[param].buffer == 0) return miss(JitterMiss::kUnbound);
  const buffer_range& range = st.graphics_buffers[param];
  float jitter[4];  // this frame's and the last's, in clip units (y up)
  void* mapped = nullptr;
  if (!dev->map_buffer_region(range.buffer, range.offset + st.fog_view.jitter, sizeof(jitter), map_access::read_only,
                              &mapped) ||
      mapped == nullptr)
    return miss(JitterMiss::kUnmapped);
  memcpy(jitter, mapped, sizeof(jitter));
  dev->unmap_buffer_region(range.buffer);
  const float x = (jitter[2] - jitter[0]) * 0.5f * static_cast<float>(size >> 32);
  const float y = (jitter[1] - jitter[3]) * 0.5f * static_cast<float>(static_cast<uint32_t>(size));
  if (!(std::abs(x) <= 1.01f && std::abs(y) <= 1.01f))
    return miss(JitterMiss::kRange);  // (each is within half a pixel)
  back[0] = x;
  back[1] = y;
  return true;
}

// The fog draw: the composite runs right after it, so the hair takes its light from fogged pixels.
void CheckFog(command_list* cmd_list, CmdState* st) {
  if (st == nullptr || !st->fog || !SoftEdgesOn(cmd_list)) return;
  resource scene = {0};
  const uint64_t size = TargetSize(cmd_list, *st, &scene);
  if (size == 0 || !g_soft->Matches(static_cast<uint32_t>(size >> 32), static_cast<uint32_t>(size))) return;
  // (The hair is recorded on other threads, near a frame's end partly for the next one.)
  if (g_presents.load() > g_layers_drawn.load() + 12) return;
  st->pending = true;
  st->pending_scene = scene.handle;
  st->pending_state = D3D12_RESOURCE_STATE_RENDER_TARGET;
  st->pending_jitter[0] = st->pending_jitter[1] = 0.0f;
  if (ReadJitterBack(cmd_list, *st, size, st->pending_jitter)) ++g_jitter_read;
}

void OnBindPipeline(command_list* cmd_list, pipeline_stage stages, pipeline pipeline) {
  Bound known = LookupPipeline(cmd_list, pipeline.handle, stages);
  CmdState* const st = State(cmd_list);
  if (known.clone || known.layers.back()) {
    if (st && st->Track(cmd_list)) PinPipelines(pipeline.handle, known, *st->use);
    else {
      known.clone = 0;
      known.layers = {};
    }
  }
  if (st != nullptr) {
    st->original = st->bound = pipeline.handle;
    st->layers = {};
    st->fog = false;
  }
  if ((stages & pipeline_stage::pixel_shader) == 0) return;
  if (st != nullptr) {
    st->layers = known.layers;
    st->fog = known.fog;
    st->fog_view = known.fog_view;
  }
  if (known.clone != 0 && g_active.load(std::memory_order_relaxed)) {
    cmd_list->bind_pipeline(stages, reshade::api::pipeline{known.clone});
    if (st != nullptr) st->bound = known.clone;
  }
}

void OnInitCommandList(command_list* cmd_list) {
  ff7r::OwnData<CmdState>::Create(cmd_list);
}
void OnDestroyCommandList(command_list* cmd_list) {
  ff7r::OwnData<CmdState>::Destroy(cmd_list);
}

void OnResetCommandList(command_list* cmd_list) {
  if (CmdState* const st = State(cmd_list)) st->Reset();
}

void OnCloseCommandList(command_list* cmd_list) {
  auto* st = State(cmd_list);
  RunPendingComposite(cmd_list, st);
  if (st && st->use) {
    st->use->Close(reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native()));
    st->use.reset();
  }
}

void OnBindPipelineStates(command_list* cmd_list, uint32_t count, const dynamic_state* states, const uint32_t* values) {
  CmdState* const st = State(cmd_list);
  if (st == nullptr) return;
  for (uint32_t i = 0; i < count; ++i) {
    if (states[i] != dynamic_state::blend_constant) continue;
    for (int c = 0; c < 4; ++c) st->blend_factor[c] = static_cast<float>((values[i] >> (8 * c)) & 0xFF) / 255.0f;
  }
}

void OnBindRenderTargets(command_list* cmd_list, uint32_t count, const resource_view* rtvs, resource_view dsv) {
  CmdState* const st = State(cmd_list);
  if (st == nullptr) return;
  st->rtv_count = std::min<uint32_t>(count, 8);
  for (uint32_t i = 0; i < st->rtv_count; ++i) st->rtvs[i] = rtvs[i].handle;
  st->dsv = dsv.handle;
}

void OnBindDescriptorTables(command_list* cmd_list, shader_stage stages, pipeline_layout layout, uint32_t first,
                            uint32_t count, const descriptor_table* tables, uint32_t, const uint32_t*) {
  CmdState* const st = State(cmd_list);
  if (st == nullptr) return;
  if ((stages & shader_stage::all_compute) != 0) {
    if (count == 0) st->ComputeArg(layout.handle, 0);  // SetComputeRootSignature
    for (uint32_t i = 0; i < count; ++i) {
      auto& arg = st->ComputeArg(layout.handle, first + i);
      arg.kind = CmdState::RootArg::kTable;
      arg.value = tables[i].handle;
    }
  }
  if ((stages & shader_stage::all_graphics) != 0) {
    st->GraphicsLayout(layout.handle);
    if (count != 0 && st->graphics_tables.size() < first + count) st->graphics_tables.resize(first + count);
    for (uint32_t i = 0; i < count; ++i) st->graphics_tables[first + i] = tables[i].handle;
  }
}

void OnPushDescriptors(command_list* cmd_list, shader_stage stages, pipeline_layout layout, uint32_t param,
                       const descriptor_table_update& update) {
  if (update.count == 0 || update.descriptors == nullptr) return;
  CmdState* const st = State(cmd_list);
  if (st == nullptr) return;
  if ((stages & shader_stage::all_graphics) != 0 && update.type == descriptor_type::constant_buffer) {
    st->GraphicsLayout(layout.handle);
    if (st->graphics_buffers.size() <= param) st->graphics_buffers.resize(param + 1);
    st->graphics_buffers[param] = static_cast<const buffer_range*>(update.descriptors)[0];
  }
  if ((stages & shader_stage::all_compute) == 0) return;
  auto& arg = st->ComputeArg(layout.handle, param);
  arg.kind = CmdState::RootArg::kNone;
  // Root descriptors, as ReShade 6.8 reports them: constant buffers as a buffer range, shader resources and unordered
  // access views as the GPU virtual address.
  switch (update.type) {
    case descriptor_type::constant_buffer: {
      const buffer_range& range = static_cast<const buffer_range*>(update.descriptors)[0];
      if (auto* const buffer = reinterpret_cast<ID3D12Resource*>(range.buffer.handle)) {
        arg.kind = CmdState::RootArg::kCbv;
        arg.value = buffer->GetGPUVirtualAddress() + range.offset;
      }
      break;
    }
    case descriptor_type::buffer_shader_resource_view:
    case descriptor_type::acceleration_structure:
      arg.kind = CmdState::RootArg::kSrv;
      arg.value = *static_cast<const uint64_t*>(update.descriptors);
      break;
    case descriptor_type::buffer_unordered_access_view:
      arg.kind = CmdState::RootArg::kUav;
      arg.value = *static_cast<const uint64_t*>(update.descriptors);
      break;
    default:
      break;
  }
}

void OnPushConstants(command_list* cmd_list, shader_stage stages, pipeline_layout layout, uint32_t param,
                     uint32_t first, uint32_t count, const void* values) {
  if ((stages & shader_stage::all_compute) == 0 || count == 0) return;
  CmdState* const st = State(cmd_list);
  if (st == nullptr) return;
  auto& arg = st->ComputeArg(layout.handle, param);
  if (arg.kind != CmdState::RootArg::kConstants) {
    arg.constants.clear();
    arg.constants_set.clear();
  }
  arg.kind = CmdState::RootArg::kConstants;
  if (arg.constants.size() < first + count) {
    arg.constants.resize(first + count);
    arg.constants_set.resize(first + count);
  }
  std::memcpy(arg.constants.data() + first, values, count * sizeof(uint32_t));
  std::fill_n(arg.constants_set.begin() + first, count, uint8_t{1});
}

// Follows the scene colour's state between the fog draw and the composite (the event comes after the barrier).
void OnBarrier(command_list* cmd_list, uint32_t count, const resource* resources, const resource_usage* old_states,
               const resource_usage* new_states) {
  if (const uint64_t velocity = g_layers_velocity.load(std::memory_order_relaxed); velocity != 0) {
    for (uint32_t i = 0; i < count; ++i)
      if (const auto state = static_cast<uint32_t>(new_states[i]);
          resources[i].handle == velocity && (state & D3D12_RESOURCE_STATE_RENDER_TARGET) == 0)
        g_velocity_state = state;
  }
  CmdState* const st = State(cmd_list);
  if (st == nullptr) return;
  const auto to_state = [&](uint32_t i) {
    const uint32_t state = static_cast<uint32_t>(new_states[i]);
    return (state & 0x80000000u) != 0 ? 0 : state;  // ReShade's "general" is D3D12's COMMON
  };
  if (st->pending) {
    for (uint32_t i = 0; i < count; ++i)
      if (resources[i].handle == st->pending_scene) st->pending_state = to_state(i);
    return;
  }
  const uint64_t scene = g_unfinished.load(std::memory_order_relaxed);
  if (scene == 0) return;
  for (uint32_t i = 0; i < count; ++i) {
    if (resources[i].handle != scene ||
        (static_cast<uint32_t>(old_states[i]) & D3D12_RESOURCE_STATE_RENDER_TARGET) == 0)
      continue;
    if (const uint32_t state = to_state(i); (state & D3D12_RESOURCE_STATE_RENDER_TARGET) == 0) {
      FinishBlend(cmd_list, *st, scene, state);
      return;
    }
  }
}

bool OnDraw(command_list* cmd_list, uint32_t vertex_count, uint32_t instance_count, uint32_t first_vertex,
            uint32_t first_instance) {
  CountTraceDraw(cmd_list);
  CmdState* const st = State(cmd_list);
  RunPendingComposite(cmd_list, st);
  DrawLayers(cmd_list, st, [&](ID3D12GraphicsCommandList* native) {
    native->DrawInstanced(vertex_count, instance_count, first_vertex, first_instance);
  });
  CheckFog(cmd_list, st);
  return false;
}

bool OnDrawIndexed(command_list* cmd_list, uint32_t index_count, uint32_t instance_count, uint32_t first_index,
                   int32_t vertex_offset, uint32_t first_instance) {
  CountTraceDraw(cmd_list);
  CmdState* const st = State(cmd_list);
  RunPendingComposite(cmd_list, st);
  DrawLayers(cmd_list, st, [&](ID3D12GraphicsCommandList* native) {
    native->DrawIndexedInstanced(index_count, instance_count, first_index, vertex_offset, first_instance);
  });
  CheckFog(cmd_list, st);
  return false;
}

bool OnDrawIndirect(command_list* cmd_list, indirect_command type, resource, uint64_t, uint32_t, uint32_t) {
  if (type != indirect_command::dispatch) CountTraceDraw(cmd_list);
  RunPendingComposite(cmd_list, State(cmd_list));
  return false;
}

// Any other command after the fog draw runs the pending composite first.
bool OnDispatch(command_list* cmd_list, uint32_t, uint32_t, uint32_t) {
  RunPendingComposite(cmd_list, State(cmd_list));
  return false;
}
bool OnCopyResource(command_list* cmd_list, resource, resource) {
  RunPendingComposite(cmd_list, State(cmd_list));
  return false;
}
bool OnCopyBufferRegion(command_list* cmd_list, resource, uint64_t, resource, uint64_t, uint64_t) {
  RunPendingComposite(cmd_list, State(cmd_list));
  return false;
}
bool OnCopyBufferToTexture(command_list* cmd_list, resource, uint64_t, uint32_t, uint32_t, resource, uint32_t,
                           const subresource_box*) {
  RunPendingComposite(cmd_list, State(cmd_list));
  return false;
}
bool OnCopyTextureRegion(command_list* cmd_list, resource, uint32_t, const subresource_box*, resource, uint32_t,
                         const subresource_box*, filter_mode) {
  RunPendingComposite(cmd_list, State(cmd_list));
  return false;
}
bool OnCopyTextureToBuffer(command_list* cmd_list, resource, uint32_t, const subresource_box*, resource, uint64_t,
                           uint32_t, uint32_t) {
  RunPendingComposite(cmd_list, State(cmd_list));
  return false;
}
bool OnResolveTextureRegion(command_list* cmd_list, resource, uint32_t, const subresource_box*, resource, uint32_t,
                            uint32_t, uint32_t, uint32_t, format) {
  RunPendingComposite(cmd_list, State(cmd_list));
  return false;
}
bool OnClearDepthStencil(command_list* cmd_list, resource_view dsv, const float* depth, const uint8_t*, uint32_t,
                         const rect*) {
  RunPendingComposite(cmd_list, State(cmd_list));
  // (The stencil alone is cleared once more after the base pass: `depth` is null there.)
  if (const uint64_t scene = g_layers_depth.load(std::memory_order_relaxed);
      depth != nullptr && scene != 0 && cmd_list->get_device()->get_resource_from_view(dsv).handle == scene)
    BeginFrame(cmd_list);
  return false;
}
bool OnClearRenderTarget(command_list* cmd_list, resource_view, const float[4], uint32_t, const rect*) {
  RunPendingComposite(cmd_list, State(cmd_list));
  return false;
}
bool OnClearUavUint(command_list* cmd_list, resource_view, const uint32_t[4], uint32_t, const rect*) {
  RunPendingComposite(cmd_list, State(cmd_list));
  return false;
}
bool OnClearUavFloat(command_list* cmd_list, resource_view, const float[4], uint32_t, const rect*) {
  RunPendingComposite(cmd_list, State(cmd_list));
  return false;
}

// Why the latest blend without the camera's jitter had none, in brackets, or nothing. (Once told, forgotten.)
std::string JitterMissed() {
  const JitterMiss why = g_jitter_miss.exchange(JitterMiss::kNone);
  return why == JitterMiss::kNone ? "" : std::string(" (") + kJitterMisses[static_cast<uint32_t>(why)] + ")";
}

// At each present: says when the blending starts, or that it does not, follows the main view's size, and releases
// textures replaced by a resize.

}  // namespace

void RegisterComposition() {
  reshade::register_event<reshade::addon_event::bind_pipeline>(OnBindPipeline);
  reshade::register_event<reshade::addon_event::draw>(OnDraw);
  reshade::register_event<reshade::addon_event::draw_indexed>(OnDrawIndexed);
  reshade::register_event<reshade::addon_event::draw_or_dispatch_indirect>(OnDrawIndirect);
  reshade::register_event<reshade::addon_event::init_command_list>(OnInitCommandList);
  reshade::register_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandList);
  reshade::register_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
  reshade::register_event<reshade::addon_event::close_command_list>(OnCloseCommandList);
  reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(OnBindRenderTargets);
  reshade::register_event<reshade::addon_event::bind_pipeline_states>(OnBindPipelineStates);
  reshade::register_event<reshade::addon_event::bind_descriptor_tables>(OnBindDescriptorTables);
  reshade::register_event<reshade::addon_event::push_descriptors>(OnPushDescriptors);
  reshade::register_event<reshade::addon_event::push_constants>(OnPushConstants);
  reshade::register_event<reshade::addon_event::barrier>(OnBarrier);
  reshade::register_event<reshade::addon_event::dispatch>(OnDispatch);
  reshade::register_event<reshade::addon_event::copy_resource>(OnCopyResource);
  reshade::register_event<reshade::addon_event::copy_buffer_region>(OnCopyBufferRegion);
  reshade::register_event<reshade::addon_event::copy_buffer_to_texture>(OnCopyBufferToTexture);
  reshade::register_event<reshade::addon_event::copy_texture_region>(OnCopyTextureRegion);
  reshade::register_event<reshade::addon_event::copy_texture_to_buffer>(OnCopyTextureToBuffer);
  reshade::register_event<reshade::addon_event::resolve_texture_region>(OnResolveTextureRegion);
  reshade::register_event<reshade::addon_event::clear_depth_stencil_view>(OnClearDepthStencil);
  reshade::register_event<reshade::addon_event::clear_render_target_view>(OnClearRenderTarget);
  reshade::register_event<reshade::addon_event::clear_unordered_access_view_uint>(OnClearUavUint);
  reshade::register_event<reshade::addon_event::clear_unordered_access_view_float>(OnClearUavFloat);
}

void InitComposition(device* device) {
  if (device->get_api() == device_api::d3d12) ff7r::OwnData<Recordings>::Create(device);
  if (g_soft == nullptr && device->get_api() == device_api::d3d12) {
    auto* soft = new vegfix::SoftEdges();
    if (soft->Initialize(reinterpret_cast<ID3D12Device*>(device->get_native()), &g_soft_error)) {
      owner = device;
      g_soft_error.clear();
      g_soft = soft;
    } else {
      g_part.Log(reshade::log::level::error, "Soft edges disabled: " + g_soft_error);
      delete soft;
    }
  }
}

void StopComposition(device* device) {
  if (device->get_api() == device_api::d3d12) ff7r::OwnData<Recordings>::Destroy(device);
  if (owner != device) return;
  delete g_soft;
  g_soft = nullptr;
  owner = nullptr;
  g_snapshot_asked = 0;
  g_layers_depth = g_layers_velocity = g_unfinished = 0;
  g_velocity_state = 0;
  g_largest = g_layers_drawn = 0;
  g_presents_smaller = 0;
}

SoftStatus ReadSoftStatus() {
  return {g_soft != nullptr, g_layer_draws_shown.load(), g_composites_shown.load(), g_soft_error};
}

void ReportHistory() {
  if (g_soft != nullptr) {
    char line[384];
    snprintf(line, sizeof(line),
             "Soft edges since the last reload: %u blends with motion (%u used what was kept, %u knew the camera's "
             "jitter%s), %u without (%u had no "
             "motion target; its last other state 0x%X), %u changes of the motion target.",
             g_kept.exchange(0), g_soft->TakeHistoryUsed(), g_jitter_read.exchange(0), JitterMissed().c_str(),
             g_unkept.exchange(0), g_no_velocity.exchange(0), g_velocity_odd_state.exchange(0),
             g_velocity_changes.exchange(0));
    g_part.Log(reshade::log::level::info, line);
  }
}

void ReloadResolve() {
  if (const fs::path file = ReadIniString("SoftEdgesShader", L""); !file.empty() && g_soft != nullptr) {
    const ShaderCode code = ReadFile(file);
    g_soft_shader = code != nullptr && g_soft->ReplaceResolve(code->data(), code->size()) ? 1 : -1;
  }
}
void SoftEdgesHousekeeping(device* dev) {
  if (auto* pool = ff7r::OwnData<Recordings>::Of(dev)) {
    const auto stats = pool->Collect();
    const auto missed = g_soft && dev == owner ? g_soft->TakeMissedTables() : 0;
    if (stats.missed || missed || (stats.completed && g_presents.load() % 1200 == 0)) {
      char line[192];
      snprintf(line, sizeof(line),
               "GPU recordings: %llu completed, %u pending, peak %u, skipped %u bindings and %u blends.",
               stats.completed, stats.outstanding, stats.peak, stats.missed, missed);
      g_part.Log(stats.missed || missed ? reshade::log::level::warning : reshade::log::level::info, line);
    }
  }
  if (!g_soft) return;
  static bool said_blend = false, said_moved = false, said_none = false, said_kept = false, said_later = false;
  static uint32_t draws_before = 0, presents_without_blend = 0;
  const uint32_t draws = g_layer_draws.load();
  const bool blends = g_composites.load() != 0, drawn = draws != draws_before;
  draws_before = draws;
  if (blends && !said_blend) {
    said_blend = true;
    g_part.Log(reshade::log::level::info, "Soft edges: blended after the fog pass (" + std::to_string(g_soft->width()) +
                                              "x" + std::to_string(g_soft->height()) + ").");
  }
  // Whether the light can be kept from frame to frame, once 300 blends have run.
  if (const uint32_t kept = g_kept.load(), unkept = g_unkept.load(); !said_kept && kept + unkept >= 300) {
    said_kept = true;
    char state[16];
    snprintf(state, sizeof(state), "0x%X", g_velocity_state.load());
    g_part.Log(reshade::log::level::info, "Soft edges: light kept along the hair's motion in " + std::to_string(kept) +
                                              " of " + std::to_string(kept + unkept) + " blends (motion in state " +
                                              state + "), with the camera's jitter in " +
                                              std::to_string(g_jitter_read.load()) + JitterMissed() + ".");
  }
  if (const uint32_t waited = g_waited.load(); !said_later && waited >= 300) {
    said_later = true;
    g_part.Log(reshade::log::level::info, "Soft edges: " + std::to_string(g_finished.load()) + " of " +
                                              std::to_string(waited) + " blends finished after what is see-through.");
  }
  // (Six presents a frame at the most: a hundred frames, or six hundred without frame generation.)
  if (!blends && drawn && ++presents_without_blend == 600 && !said_none) {
    said_none = true;
    g_part.Log(reshade::log::level::warning,
               "Soft edges: hair drawn at 600 presents without a fog pass to blend it after.");
  }
  // The first blend with the scene colour in another state than a render target's, with that state.
  if (!said_moved && g_blends_moved.load() != 0) {
    said_moved = true;
    char state[16];
    snprintf(state, sizeof(state), "0x%X", g_blend_moved_state.load());
    g_part.Log(reshade::log::level::info,
               std::string("Soft edges: blended with the scene colour in state ") + state +
                   " (the game had taken it out of the render-target state right after the fog draw).");
  }
  const uint64_t largest = g_largest.exchange(0);
  if (g_soft == nullptr) return;
  // A smaller main view (a lower render resolution) at 120 presents that saw a G-buffer pass: shrink the coverage to
  // it. A present that saw none says nothing: a generated frame's.
  if (largest != 0) {
    const uint32_t width = static_cast<uint32_t>(largest >> 32), height = static_cast<uint32_t>(largest);
    if (g_soft->Matches(width, height)) {
      g_presents_smaller = 0;
    } else if (++g_presents_smaller > 120) {
      g_presents_smaller = 0;
      g_soft->EnsureSize(width, height);
    }
  }
}

}  // namespace vegfix::runtime

// For NPC Motion's Ray Reconstruction (FF7RebirthMods, NpcMotion/src/ray_reconstruction.cpp): the scene colour as it
// was right before this frame's hair was put together in it, which DLSS-RR takes as its colour before transparency
// (NVIDIA's DLSS-RR Integration Guide, 3.4.11): what the layers add is then a transparency over a surface whose
// history it keeps, where moving soft hair over the scene behind left that surface's noise without history
// (FF7RebirthRayTracing, 2026-12-06: the sparkles in a man's curly hair). `format` is the DXGI format wanted (Ray
// Reconstruction's colour's; 0: the scene colour's). 1 with the snapshot (the scene colour's size, in
// NON_PIXEL_SHADER_RESOURCE, in the current evaluation's format) and its source texture, when a blend was recorded
// since the last call, else 0: the blend and the evaluation of a frame are recorded one after the other, and a frame
// without a blend has no snapshot. The call asks for the snapshots: kSnapshotRequestPresents presents without one, the
// composite takes none.
static int GetSnapshot(int format, void** texture, void** scene, ff7r::gpu::TextureAccess access) {
  if (texture == nullptr || scene == nullptr) return 0;
  using namespace vegfix::runtime;
  *texture = nullptr;
  *scene = nullptr;
  const uint64_t present = g_presents.load();
  g_snapshot_asked = present != 0 ? present : 1;
  if (g_soft == nullptr || !SoftEdgesOn()) return 0;
  ID3D12Resource* copied = nullptr;
  ID3D12Resource* const snapshot = g_soft->snapshot(static_cast<DXGI_FORMAT>(format), &copied, access);
  if (snapshot == nullptr) return 0;
  *texture = snapshot;
  *scene = copied;
  return 1;
}
extern "C" __declspec(dllexport) int FF7VH_ColorBeforeSoftEdges(int format, void** texture, void** scene) {
  return GetSnapshot(format, texture, scene, ff7r::gpu::TextureAccess::kLegacy);
}
extern "C" __declspec(dllexport) int FF7VH_AcquireColorBeforeSoftEdges(int format, void** texture, void** scene) {
  return GetSnapshot(format, texture, scene, ff7r::gpu::TextureAccess::kAcquire);
}
static_assert(std::is_same_v<decltype(&FF7VH_ColorBeforeSoftEdges), ff7r::links::ColorBeforeSoftEdgesFn>);
static_assert(std::is_same_v<decltype(&FF7VH_AcquireColorBeforeSoftEdges), ff7r::links::ColorBeforeSoftEdgesFn>);
