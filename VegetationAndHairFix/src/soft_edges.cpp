// SPDX-License-Identifier: MIT

#include "soft_edges.hpp"

#include <algorithm>

#include "kSoftDownsample.h"
#include "kSoftFinish.h"
#include "kSoftLight.h"
#include "kSoftResolve.h"

namespace vegfix {

namespace {

// Table layout (soft_edges.hlsl): t0 to t2 the layers, t3 the scene's depth, t4 its colour, t5.. light levels, t11.. ID
// levels, t17 and t18 the visible hair, t19 to t22 what is kept, t23 the motion, t24 what Finish needs, u0 and u1
// results, u2 and u3 the colour before, u4 to u7 what to keep, u8 what Finish needs.
constexpr uint32_t kLightSlot = 5;
constexpr uint32_t kIdSlot = kLightSlot + SoftEdges::kLevels;
constexpr uint32_t kVisibleSlot = kIdSlot + SoftEdges::kLevels;
constexpr uint32_t kKeptSlot = kVisibleSlot + SoftEdges::kTargets;
constexpr uint32_t kKeptTextures = 4;
constexpr uint32_t kVelocitySlot = kKeptSlot + kKeptTextures;
constexpr uint32_t kMixedSlot = kVelocitySlot + 1;
constexpr uint32_t kSrvSlots = kMixedSlot + 1;
constexpr uint32_t kKeepSlot = 4;  // (of the UAVs)
constexpr uint32_t kMixedUav = kKeepSlot + kKeptTextures;
constexpr uint32_t kUavSlots = kMixedUav + 1;
// Clear detects a missing blend. Keep a backstop for long gaps without a scene depth clear.
// Up to six presents per render, on another queue, so allow two bursts across a recording boundary.
constexpr uint64_t kHistoryPresents = 12;
constexpr uint32_t kTableSize = kSrvSlots + kUavSlots;

constexpr DXGI_FORMAT kLevelFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
constexpr DXGI_FORMAT kIdFormat = DXGI_FORMAT_R8_UNORM;
constexpr float kClearColor[4] = {};
constexpr const wchar_t* kTargetNames[SoftEdges::kTargets] = {L"FF7RebirthVegetationAndHairFix hair colours",
                                                              L"FF7RebirthVegetationAndHairFix hair normals"};
constexpr const wchar_t* kVisibleNames[SoftEdges::kTargets] = {L"FF7RebirthVegetationAndHairFix visible hair colours",
                                                               L"FF7RebirthVegetationAndHairFix visible hair normals"};

struct Params {
  uint32_t size[2];
  uint32_t source_size[2];
  uint32_t debug;
  uint32_t snapshot_mask;
  float tune[SoftEdges::Settings::kTunes];
  uint32_t later;
  float jitter_back[2];
  uint32_t noise;
};
static_assert(sizeof(Params) == 60);

template <typename T>
void Release(T*& p) {
  if (p != nullptr) p->Release();
  p = nullptr;
}

D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
  D3D12_RESOURCE_BARRIER b = {};
  b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  b.Transition.pResource = resource;
  b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  b.Transition.StateBefore = before;
  b.Transition.StateAfter = after;
  return b;
}

ID3D12Resource* CreateTexture(ID3D12Device* device, uint32_t width, uint32_t height, DXGI_FORMAT format,
                              D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state, const D3D12_CLEAR_VALUE* clear,
                              uint32_t samples = 1) {
  D3D12_HEAP_PROPERTIES heap = {};
  heap.Type = D3D12_HEAP_TYPE_DEFAULT;
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  desc.Width = width;
  desc.Height = height;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  desc.Format = format;
  desc.SampleDesc.Count = samples;
  desc.Flags = flags;
  ID3D12Resource* resource = nullptr;
  if (FAILED(
          device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, clear, IID_PPV_ARGS(&resource))))
    return nullptr;
  return resource;
}

ID3D12PipelineState* CreateCompute(ID3D12Device* device, ID3D12RootSignature* root, const void* code, size_t size) {
  D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {};
  desc.pRootSignature = root;
  desc.CS = {code, size};
  ID3D12PipelineState* pso = nullptr;
  if (FAILED(device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&pso)))) return nullptr;
  return pso;
}

// The view of a depth texture's depth plane.
DXGI_FORMAT DepthViewFormat(ID3D12Resource* depth) {
  switch (depth != nullptr ? depth->GetDesc().Format : DXGI_FORMAT_D32_FLOAT) {
    case DXGI_FORMAT_R32G8X24_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
      return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
    case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
      return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    case DXGI_FORMAT_R16_TYPELESS:
    case DXGI_FORMAT_D16_UNORM:
      return DXGI_FORMAT_R16_UNORM;
    default:
      return DXGI_FORMAT_R32_FLOAT;
  }
}

uint32_t LevelSize(uint32_t size, uint32_t level) {
  return std::max(size >> level, 1u);
}

}  // namespace

SoftEdges::~SoftEdges() {
  ReleaseTextures();
  for (auto& snapshot : snapshots_) Release(snapshot);
  Release(finish_);
  Release(resolve_);
  Release(downsample_);
  Release(light_);
  Release(root_signature_);
  Release(view_heap_);
  Release(rtv_heap_);
  Release(dsv_heap_);
}

bool SoftEdges::Initialize(ID3D12Device* device, std::string* error) {
  device_ = device;
  // (Every graphics card the game runs on has it: the ones with mesh shaders.)
  D3D12_FEATURE_DATA_D3D12_OPTIONS2 options = {};
  if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS2, &options, sizeof(options))) ||
      options.ProgrammableSamplePositionsTier == D3D12_PROGRAMMABLE_SAMPLE_POSITIONS_TIER_NOT_SUPPORTED) {
    if (error) *error = "the graphics card cannot place its samples";
    return false;
  }
  D3D12_DESCRIPTOR_RANGE ranges[2] = {};
  ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
  ranges[0].NumDescriptors = kSrvSlots;
  ranges[0].OffsetInDescriptorsFromTableStart = 0;
  ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
  ranges[1].NumDescriptors = kUavSlots;
  ranges[1].OffsetInDescriptorsFromTableStart = kSrvSlots;
  D3D12_ROOT_PARAMETER params[2] = {};
  params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  params[0].Constants.Num32BitValues = sizeof(Params) / 4;
  params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  params[1].DescriptorTable.NumDescriptorRanges = 2;
  params[1].DescriptorTable.pDescriptorRanges = ranges;
  params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  D3D12_ROOT_SIGNATURE_DESC root = {};
  root.NumParameters = 2;
  root.pParameters = params;
  ID3DBlob* blob = nullptr;
  ID3DBlob* errors = nullptr;
  if (FAILED(D3D12SerializeRootSignature(&root, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, &errors)) ||
      FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                         IID_PPV_ARGS(&root_signature_)))) {
    if (error) *error = "could not create the root signature";
    Release(blob);
    Release(errors);
    return false;
  }
  Release(blob);
  Release(errors);

  light_ = CreateCompute(device, root_signature_, kSoftLight, sizeof(kSoftLight));
  downsample_ = CreateCompute(device, root_signature_, kSoftDownsample, sizeof(kSoftDownsample));
  resolve_ = CreateCompute(device, root_signature_, kSoftResolve, sizeof(kSoftResolve));
  finish_ = CreateCompute(device, root_signature_, kSoftFinish, sizeof(kSoftFinish));
  if (light_ == nullptr || downsample_ == nullptr || resolve_ == nullptr || finish_ == nullptr) {
    if (error) *error = "could not create the compute pipelines";
    return false;
  }

  D3D12_DESCRIPTOR_HEAP_DESC views = {};
  views.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
  views.NumDescriptors = kBlends * kTablesPerBlend * kTableSize;
  views.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
  D3D12_DESCRIPTOR_HEAP_DESC rtvs = {};
  rtvs.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
  rtvs.NumDescriptors = 2 * kTargets;
  D3D12_DESCRIPTOR_HEAP_DESC dsvs = {};
  dsvs.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
  dsvs.NumDescriptors = 1;
  if (FAILED(device->CreateDescriptorHeap(&views, IID_PPV_ARGS(&view_heap_))) ||
      FAILED(device->CreateDescriptorHeap(&rtvs, IID_PPV_ARGS(&rtv_heap_))) ||
      FAILED(device->CreateDescriptorHeap(&dsvs, IID_PPV_ARGS(&dsv_heap_)))) {
    if (error) *error = "could not create the descriptor heaps";
    return false;
  }
  view_increment_ = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  rtv_increment_ = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
  rtvs_ = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
  dsv_ = dsv_heap_->GetCPUDescriptorHandleForHeapStart();
  return true;
}

bool SoftEdges::ReplaceResolve(const void* code, size_t size) {
  ID3D12PipelineState* const made = CreateCompute(device_, root_signature_, code, size);
  if (made == nullptr) return false;
  std::lock_guard lock(mutex_);
  Release(resolve_);
  resolve_ = made;
  return true;
}

void SoftEdges::ReleaseTextures() {
  for (auto& target : targets_) Release(target);
  for (auto& target : visible_) Release(target);
  Release(layer_depth_);
  for (auto& level : levels_) Release(level);
  for (auto& level : id_levels_) Release(level);
  for (auto& set : history_)
    for (auto& texture : set) Release(texture);
  history_valid_ = history_failed_ = false;
  Release(mixed_);
  Release(drawn_);
  unfinished_ = nullptr;
  width_ = height_ = 0;
  cleared_ = false;
}

bool SoftEdges::Matches(uint32_t width, uint32_t height) const {
  std::lock_guard lock(mutex_);
  return targets_[0] != nullptr && width_ == width && height_ == height;
}

bool SoftEdges::EnsureSize(uint32_t width, uint32_t height) {
  std::lock_guard lock(mutex_);
  if (!initialized()) return false;
  if (targets_[0] && width_ == width && height_ == height) return true;
  for (auto& snapshot : snapshots_) Release(snapshot);
  pending_finish_.reset();
  snapshot_scene_ = nullptr;
  snapshot_allocated_ = false;
  ReleaseTextures();

  bool ok = true;
  for (uint32_t i = 0; ok && i < kTargets; ++i) {
    D3D12_CLEAR_VALUE clear = {};
    clear.Format = kTargetFormats[i];
    targets_[i] = CreateTexture(device_, width, height, kTargetFormats[i], D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                D3D12_RESOURCE_STATE_RENDER_TARGET, &clear, kLayers);
    visible_[i] = CreateTexture(device_, width, height, kTargetFormats[i], D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                D3D12_RESOURCE_STATE_RENDER_TARGET, &clear);
    ok = targets_[i] != nullptr && visible_[i] != nullptr;
  }
  if (ok) {
    D3D12_CLEAR_VALUE clear = {};
    clear.Format = kDepthFormat;  // (depth 0: reversed Z's farthest)
    layer_depth_ =
        CreateTexture(device_, width, height, DXGI_FORMAT_R32_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,
                      D3D12_RESOURCE_STATE_DEPTH_WRITE, &clear, kLayers);
    ok = layer_depth_ != nullptr;
  }
  for (uint32_t i = 0; ok && i < kLevels; ++i) {
    levels_[i] = CreateTexture(device_, LevelSize(width, i), LevelSize(height, i), kLevelFormat,
                               D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr);
    id_levels_[i] = CreateTexture(device_, LevelSize(width, i), LevelSize(height, i), kIdFormat,
                                  D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                                  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr);
    ok = levels_[i] != nullptr && id_levels_[i] != nullptr;
  }
  if (!ok) {
    ReleaseTextures();
    return false;
  }
  for (uint32_t i = 0; i < kTargets; ++i) {
    targets_[i]->SetName(kTargetNames[i]);
    visible_[i]->SetName(kVisibleNames[i]);
    const SIZE_T offset = static_cast<SIZE_T>(i) * rtv_increment_;
    device_->CreateRenderTargetView(targets_[i], nullptr, {layer_rtvs().ptr + offset});
    device_->CreateRenderTargetView(visible_[i], nullptr, {visible_rtvs().ptr + offset});
  }
  layer_depth_->SetName(L"FF7RebirthVegetationAndHairFix hair depth");
  D3D12_DEPTH_STENCIL_VIEW_DESC dsv = {};
  dsv.Format = kDepthFormat;
  dsv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DMS;
  device_->CreateDepthStencilView(layer_depth_, &dsv, dsv_);
  width_ = width;
  height_ = height;
  return true;
}

bool SoftEdges::EnsureHistory() {
  if (history_[0][0] != nullptr) return true;
  if (history_failed_) return false;
  for (auto& set : history_) {
    for (uint32_t i = 0; i < kHistoryTextures; ++i) {
      set[i] = CreateTexture(device_, width_, height_, kHistoryFormats[i], D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr);
      if (set[i] == nullptr) {  // not again before the next resize
        for (auto& made : history_)
          for (auto& texture : made) Release(texture);
        history_failed_ = true;
        return false;
      }
      set[i]->SetName(L"Soft edges: the light kept");
    }
  }
  history_valid_ = false;
  return true;
}

bool SoftEdges::EnsureLater(DXGI_FORMAT scene_format) {
  if (mixed_ == nullptr) {
    mixed_ = CreateTexture(device_, width_, height_, kLevelFormat, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                           D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr);
    if (mixed_ != nullptr) mixed_->SetName(L"Soft edges: the hair's part");
  }
  if (drawn_ == nullptr) {
    drawn_ = CreateTexture(device_, width_, height_, scene_format, D3D12_RESOURCE_FLAG_NONE,
                           D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr);
    if (drawn_ != nullptr) drawn_->SetName(L"Soft edges: the colour with what is see-through");
  }
  return mixed_ != nullptr && drawn_ != nullptr && drawn_->GetDesc().Format == scene_format;
}

void SoftEdges::KeepLayers(Recording& use) {
  for (auto* resource : targets_) use.Keep(resource);
  for (auto* resource : visible_) use.Keep(resource);
  use.Keep(layer_depth_);
}

std::unique_lock<std::mutex> SoftEdges::LockLayers(Recording& use, uint32_t width, uint32_t height) {
  std::unique_lock lock(mutex_);
  if (!targets_[0] || width != width_ || height != height_) return {};
  KeepLayers(use);
  return lock;
}

// Reserve the entire blend before writing a descriptor. Finish may run on another
// list, so both recordings retain the lease until their own marker completes.
bool SoftEdges::ReserveTables(Recording& use) {
  for (uint32_t i = 0; i < kBlends; ++i) {
    if (!busy_[i].expired()) continue;
    auto lease = std::make_shared<uint32_t>(i);
    busy_[i] = lease;
    use.tables.push_back(lease);
    next_table_ = i * kTablesPerBlend;
    return true;
  }
  return false;
}

SoftEdges::Table SoftEdges::NextTable() {
  const uint32_t index = next_table_++ % (kBlends * kTablesPerBlend);
  Table table;
  table.cpu = view_heap_->GetCPUDescriptorHandleForHeapStart();
  table.cpu.ptr += static_cast<SIZE_T>(index) * kTableSize * view_increment_;
  table.gpu = view_heap_->GetGPUDescriptorHandleForHeapStart();
  table.gpu.ptr += static_cast<UINT64>(index) * kTableSize * view_increment_;
  // Every slot gets a valid descriptor; unused ones are null views.
  for (uint32_t slot = 0; slot < kSrvSlots; ++slot) {
    if (slot < 3) WriteLayersSrv(table, slot, nullptr, slot < 2 ? kTargetFormats[slot] : DXGI_FORMAT_R32_FLOAT);
    else WriteSrv(table, slot, nullptr, kLevelFormat);
  }
  for (uint32_t slot = 0; slot < kUavSlots; ++slot) WriteUav(table, slot, nullptr, kLevelFormat);
  return table;
}

void SoftEdges::WriteSrv(const Table& table, uint32_t slot, ID3D12Resource* resource, DXGI_FORMAT format) {
  D3D12_SHADER_RESOURCE_VIEW_DESC srv = {};
  srv.Format = format;
  srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
  srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  srv.Texture2D.MipLevels = 1;
  D3D12_CPU_DESCRIPTOR_HANDLE cpu = table.cpu;
  cpu.ptr += static_cast<SIZE_T>(slot) * view_increment_;
  device_->CreateShaderResourceView(resource, &srv, cpu);
}

void SoftEdges::WriteLayersSrv(const Table& table, uint32_t slot, ID3D12Resource* resource, DXGI_FORMAT format) {
  D3D12_SHADER_RESOURCE_VIEW_DESC srv = {};
  srv.Format = format;
  srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DMS;
  srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  D3D12_CPU_DESCRIPTOR_HANDLE cpu = table.cpu;
  cpu.ptr += static_cast<SIZE_T>(slot) * view_increment_;
  device_->CreateShaderResourceView(resource, &srv, cpu);
}

void SoftEdges::WriteUav(const Table& table, uint32_t slot, ID3D12Resource* resource, DXGI_FORMAT format) {
  D3D12_UNORDERED_ACCESS_VIEW_DESC uav = {};
  uav.Format = format;
  uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
  D3D12_CPU_DESCRIPTOR_HANDLE cpu = table.cpu;
  cpu.ptr += static_cast<SIZE_T>(kSrvSlots + slot) * view_increment_;
  device_->CreateUnorderedAccessView(resource, nullptr, &uav, cpu);
}

void SoftEdges::CentreSamples(ID3D12GraphicsCommandList* cmd, bool centre) {
  ID3D12GraphicsCommandList1* list = nullptr;
  if (FAILED(cmd->QueryInterface(IID_PPV_ARGS(&list)))) return;
  D3D12_SAMPLE_POSITION positions[kLayers] = {};
  if (centre) list->SetSamplePositions(kLayers, 1, positions);
  else list->SetSamplePositions(0, 0, nullptr);
  list->Release();
}

void SoftEdges::Clear(ID3D12GraphicsCommandList* cmd, Recording* use) {
  std::lock_guard lock(mutex_);
  if (targets_[0] == nullptr) return;
  // Motion points back just one render. A second clear means the last render never blended.
  if (cleared_ || cmd == nullptr) history_valid_ = false;
  if (cmd == nullptr) {
    cleared_ = false;
    return;
  }
  if (use) KeepLayers(*use);
  for (uint32_t i = 0; i < 2 * kTargets; ++i)
    cmd->ClearRenderTargetView({rtvs_.ptr + static_cast<SIZE_T>(i) * rtv_increment_}, kClearColor, 0, nullptr);
  CentreSamples(cmd, true);
  cmd->ClearDepthStencilView(dsv_, D3D12_CLEAR_FLAG_DEPTH, 0.0f, 0, 0, nullptr);
  CentreSamples(cmd, false);
  cleared_ = true;
}

ID3D12Resource* SoftEdges::unfinished() {
  std::lock_guard lock(mutex_);
  return unfinished_;
}

ID3D12Resource* SoftEdges::snapshot(DXGI_FORMAT format, ID3D12Resource** scene, ff7r::gpu::TextureAccess access) {
  std::lock_guard lock(mutex_);
  *scene = nullptr;
  if (snapshot_scene_ == nullptr) return nullptr;
  if (format == DXGI_FORMAT_UNKNOWN) format = snapshot_source_format_;
  for (uint32_t i = 0; i < kSnapshots; ++i) {
    if (format != kSnapshotFormats[i] || snapshots_[i] == nullptr) continue;
    *scene = snapshot_scene_;
    if (access != ff7r::gpu::TextureAccess::kTest) snapshot_scene_ = nullptr;
    return exported_[i].Get(snapshots_[i], access);
  }
  return nullptr;
}

void SoftEdges::DropSnapshot() {
  std::lock_guard lock(mutex_);
  snapshot_scene_ = nullptr;
}

void SoftEdges::Composite(ID3D12GraphicsCommandList* cmd, ID3D12Resource* scene, D3D12_RESOURCE_STATES scene_state,
                          const Settings& settings, Recording* use) {
  std::lock_guard lock(mutex_);
  snapshot_scene_ = nullptr;
  unfinished_ = nullptr;
  pending_finish_.reset();
  if (targets_[0] == nullptr || !cleared_ || scene == nullptr) return;
  cleared_ = false;
  if (use && !ReserveTables(*use)) {
    ++missed_tables_;
    return;
  }

  // The scene colour is a typed float texture; views use its own format.
  DXGI_FORMAT scene_format = scene->GetDesc().Format;
  if (scene_format == DXGI_FORMAT_R16G16B16A16_TYPELESS) scene_format = DXGI_FORMAT_R16G16B16A16_FLOAT;

  Params params = {};
  params.debug = settings.debug;
  std::copy_n(settings.tune, Settings::kTunes, params.tune);
  std::copy_n(settings.jitter_back, 2, params.jitter_back);
  params.noise = settings.noise;
  const auto layers = [&](const Table& table) {  // (and the scene's depth)
    for (uint32_t i = 0; i < kTargets; ++i) {
      WriteLayersSrv(table, i, targets_[i], kTargetFormats[i]);
      WriteSrv(table, kVisibleSlot + i, visible_[i], kTargetFormats[i]);
    }
    WriteLayersSrv(table, 2, layer_depth_, DXGI_FORMAT_R32_FLOAT);
    WriteSrv(table, 3, settings.depth, DepthViewFormat(settings.depth));
  };
  const auto dispatch = [&](ID3D12PipelineState* pso, const Table& table, uint32_t width, uint32_t height) {
    params.size[0] = width;
    params.size[1] = height;
    cmd->SetPipelineState(pso);
    cmd->SetComputeRoot32BitConstants(0, sizeof(Params) / 4, &params, 0);
    cmd->SetComputeRootDescriptorTable(1, table.gpu);
    cmd->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
  };
  constexpr auto kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  constexpr auto kWrite = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

  CentreSamples(cmd, true);  // (the layers' depth changes state with the places it was drawn with)
  ID3D12DescriptorHeap* heaps[] = {view_heap_};
  cmd->SetDescriptorHeaps(1, heaps);
  cmd->SetComputeRootSignature(root_signature_);

  // In the Chapter 12 opening a cut can change the upscaler format after this pass. Keep both
  // typed outputs at the blend's size and select at evaluation. A failed allocation drops just
  // that format until the next resize or request cycle, without retrying every frame.
  static_assert(kSnapshots == 2 && kKeepSlot == 2 + kSnapshots && kKeptTextures == kHistoryTextures);
  if (settings.snapshot && !snapshot_allocated_) {
    for (uint32_t i = 0; i < kSnapshots; ++i) {
      snapshots_[i] = CreateTexture(device_, width_, height_, kSnapshotFormats[i],
                                    D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, kRead, nullptr);
      if (snapshots_[i] != nullptr) snapshots_[i]->SetName(L"Soft edges: colour before the blend");
    }
    snapshot_allocated_ = true;
  } else if (!settings.snapshot && snapshot_allocated_) {
    for (auto& snapshot : snapshots_) Release(snapshot);
    snapshot_allocated_ = false;
  }

  if (use) {
    KeepLayers(*use);
    for (auto* resource : levels_) use->Keep(resource);
    for (auto* resource : id_levels_) use->Keep(resource);
    for (auto* resource : snapshots_) use->Keep(resource);
    use->Keep(resolve_);
  }

  // Level 0: the light of the visible hair, and the colour of the rest.
  {
    D3D12_RESOURCE_BARRIER before[2 * kTargets + 4];
    UINT count = 0;
    for (uint32_t i = 0; i < kTargets; ++i) {
      before[count++] = Transition(targets_[i], D3D12_RESOURCE_STATE_RENDER_TARGET, kRead);
      before[count++] = Transition(visible_[i], D3D12_RESOURCE_STATE_RENDER_TARGET, kRead);
    }
    before[count++] = Transition(layer_depth_, D3D12_RESOURCE_STATE_DEPTH_WRITE, kRead);
    if (scene_state != kRead) before[count++] = Transition(scene, scene_state, kRead);
    before[count++] = Transition(levels_[0], kRead, kWrite);
    before[count++] = Transition(id_levels_[0], kRead, kWrite);
    cmd->ResourceBarrier(count, before);
    const Table table = NextTable();
    layers(table);
    WriteSrv(table, 4, scene, scene_format);
    WriteUav(table, 0, levels_[0], kLevelFormat);
    WriteUav(table, 1, id_levels_[0], kIdFormat);
    dispatch(light_, table, width_, height_);
  }
  // Coarser levels (the source level is read as the first light and ID slots).
  for (uint32_t level = 1; level < kLevels; ++level) {
    const D3D12_RESOURCE_BARRIER between[] = {
        Transition(levels_[level - 1], kWrite, kRead), Transition(id_levels_[level - 1], kWrite, kRead),
        Transition(levels_[level], kRead, kWrite), Transition(id_levels_[level], kRead, kWrite)};
    cmd->ResourceBarrier(_countof(between), between);
    const Table table = NextTable();
    WriteSrv(table, kLightSlot, levels_[level - 1], kLevelFormat);
    WriteSrv(table, kIdSlot, id_levels_[level - 1], kIdFormat);
    WriteUav(table, 0, levels_[level], kLevelFormat);
    WriteUav(table, 1, id_levels_[level], kIdFormat);
    params.source_size[0] = LevelSize(width_, level - 1);
    params.source_size[1] = LevelSize(height_, level - 1);
    dispatch(downsample_, table, LevelSize(width_, level), LevelSize(height_, level));
  }
  // The hair put together in the scene colour.
  // (The copy Finish reads is one of the whole texture: a scene colour larger than the view gets none.)
  const D3D12_RESOURCE_DESC scene_desc = scene->GetDesc();
  const bool later = settings.later && settings.debug == 0 && scene_desc.Width == width_ &&
                     scene_desc.Height == height_ && scene_desc.MipLevels == 1 && EnsureLater(scene_desc.Format);
  if (later && use) {
    use->Keep(mixed_);
    pending_finish_ = use->tables.back();
    finish_table_ = next_table_ + 1;  // Resolve consumes the next table.
  }
  params.later = later ? 1 : 0;
  const bool keep = settings.velocity != nullptr && settings.tune[4] > 0.0f && EnsureHistory();
  {
    D3D12_RESOURCE_BARRIER before[4 + kSnapshots + kHistoryTextures];
    UINT count = 0;
    before[count++] = Transition(levels_[kLevels - 1], kWrite, kRead);
    before[count++] = Transition(id_levels_[kLevels - 1], kWrite, kRead);
    before[count++] = Transition(scene, kRead, kWrite);
    const Table table = NextTable();
    if (later) {
      before[count++] = Transition(mixed_, kRead, kWrite);
      WriteUav(table, kMixedUav, mixed_, kLevelFormat);
    }
    for (uint32_t i = 0; i < kSnapshots; ++i) {
      if (snapshots_[i] == nullptr) continue;
      before[count++] = Transition(snapshots_[i], kRead, kWrite);
      WriteUav(table, 2 + i, snapshots_[i], kSnapshotFormats[i]);
      params.snapshot_mask |= 1u << i;
    }
    if (keep) {
      if (use)
        for (auto& set : history_)
          for (auto* resource : set) use->Keep(resource);
      const uint32_t write = history_written_ ^ 1;
      if (!history_valid_ || settings.present > history_present_ + kHistoryPresents) params.tune[4] = 0.0f;
      else ++history_used_;
      for (uint32_t i = 0; i < kHistoryTextures; ++i) {
        before[count++] = Transition(history_[write][i], kRead, kWrite);
        WriteSrv(table, kKeptSlot + i, history_[history_written_][i], kHistoryFormats[i]);
        WriteUav(table, kKeepSlot + i, history_[write][i], kHistoryFormats[i]);
      }
      WriteSrv(table, kVelocitySlot, settings.velocity, DXGI_FORMAT_R16G16_UNORM);
    } else {
      params.tune[4] = 0.0f;
    }
    cmd->ResourceBarrier(count, before);
    layers(table);
    for (uint32_t level = 0; level < kLevels; ++level) {
      WriteSrv(table, kLightSlot + level, levels_[level], kLevelFormat);
      WriteSrv(table, kIdSlot + level, id_levels_[level], kIdFormat);
    }
    WriteUav(table, 0, scene, scene_format);
    dispatch(resolve_, table, width_, height_);
  }
  D3D12_RESOURCE_BARRIER after[2 * kTargets + 3 + kSnapshots + kHistoryTextures];
  UINT count = 0;
  if (later) {
    after[count++] = Transition(mixed_, kWrite, kRead);
    unfinished_ = scene;
  }
  if (keep) {
    history_written_ ^= 1;
    for (auto* texture : history_[history_written_]) after[count++] = Transition(texture, kWrite, kRead);
    history_present_ = settings.present;
  }
  history_valid_ = keep;
  if (params.snapshot_mask != 0) {
    for (auto* snapshot : snapshots_) {
      if (snapshot != nullptr) after[count++] = Transition(snapshot, kWrite, kRead);
    }
    snapshot_scene_ = scene;
    snapshot_source_format_ = scene_format;
  }
  if (scene_state != kWrite) after[count++] = Transition(scene, kWrite, scene_state);
  for (uint32_t i = 0; i < kTargets; ++i) {
    after[count++] = Transition(targets_[i], kRead, D3D12_RESOURCE_STATE_RENDER_TARGET);
    after[count++] = Transition(visible_[i], kRead, D3D12_RESOURCE_STATE_RENDER_TARGET);
  }
  after[count++] = Transition(layer_depth_, kRead, D3D12_RESOURCE_STATE_DEPTH_WRITE);
  cmd->ResourceBarrier(count, after);
  CentreSamples(cmd, false);
}

bool SoftEdges::Finish(ID3D12GraphicsCommandList* cmd, ID3D12Resource* scene, D3D12_RESOURCE_STATES scene_state,
                       Recording* use) {
  std::lock_guard lock(mutex_);
  if (scene == nullptr || scene != unfinished_) return false;
  if (use) {
    if (!pending_finish_) return false;
    use->tables.push_back(std::move(pending_finish_));
    next_table_ = finish_table_;
    use->Keep(mixed_);
    use->Keep(drawn_);
    use->Keep(levels_[0]);
    use->Keep(id_levels_[0]);
    if (history_valid_) use->Keep(history_[history_written_][kHistoryTextures - 1]);
  }
  unfinished_ = nullptr;
  constexpr auto kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  constexpr auto kWrite = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
  constexpr auto kFrom = D3D12_RESOURCE_STATE_COPY_SOURCE;
  constexpr auto kTo = D3D12_RESOURCE_STATE_COPY_DEST;
  DXGI_FORMAT scene_format = scene->GetDesc().Format;
  if (scene_format == DXGI_FORMAT_R16G16B16A16_TYPELESS) scene_format = DXGI_FORMAT_R16G16B16A16_FLOAT;

  D3D12_RESOURCE_BARRIER barriers[2] = {Transition(drawn_, kRead, kTo)};
  UINT count = 1;
  if (scene_state != kFrom) barriers[count++] = Transition(scene, scene_state, kFrom);
  cmd->ResourceBarrier(count, barriers);
  cmd->CopyResource(drawn_, scene);
  barriers[0] = Transition(drawn_, kTo, kRead);
  barriers[1] = Transition(scene, kFrom, kWrite);
  cmd->ResourceBarrier(2, barriers);

  Params params = {};
  params.size[0] = width_;
  params.size[1] = height_;
  const Table table = NextTable();
  WriteSrv(table, 4, drawn_, scene_format);
  WriteSrv(table, kLightSlot, levels_[0], kLevelFormat);
  WriteSrv(table, kIdSlot, id_levels_[0], kIdFormat);
  WriteSrv(table, kMixedSlot, mixed_, kLevelFormat);
  constexpr uint32_t kBack = kHistoryTextures - 1;
  if (history_valid_) WriteSrv(table, kKeptSlot + kBack, history_[history_written_][kBack], kHistoryFormats[kBack]);
  WriteUav(table, 0, scene, scene_format);
  ID3D12DescriptorHeap* heaps[] = {view_heap_};
  cmd->SetDescriptorHeaps(1, heaps);
  cmd->SetComputeRootSignature(root_signature_);
  cmd->SetPipelineState(finish_);
  cmd->SetComputeRoot32BitConstants(0, sizeof(Params) / 4, &params, 0);
  cmd->SetComputeRootDescriptorTable(1, table.gpu);
  cmd->Dispatch((width_ + 7) / 8, (height_ + 7) / 8, 1);
  if (scene_state != kWrite) {
    const auto back = Transition(scene, kWrite, scene_state);
    cmd->ResourceBarrier(1, &back);
  }
  return true;
}

}  // namespace vegfix
