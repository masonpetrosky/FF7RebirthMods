// SPDX-License-Identifier: MIT
#pragma once

#include <d3d12.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "recordings.hpp"

namespace vegfix {

// The native D3D12 side of soft edges: the layers each hair draw goes into, and the compute passes that put the lit
// hair together from them (src/soft_edges.hlsl explains both). The add-on does the bookkeeping of the game's command
// list state around them.
class SoftEdges {
 public:
  // The layers of a pixel are samples of two multisampled render targets (base colour and opacity; normal and draw ID)
  // with a depth buffer. The hair the game's own draw left visible has two such targets with one sample.
  // (Five layers in eight samples: 3% nearer to the true picture, for twice the memory and a third more time.)
  static constexpr uint32_t kLayers = 4;
  // A layer holds the nearest fragment more opaque than this.
  static constexpr float kThresholds[kLayers] = {0.02f, 0.16f, 0.36f, 0.58f};
  static constexpr uint32_t kTargets = 2;
  static constexpr DXGI_FORMAT kTargetFormats[kTargets] = {DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, DXGI_FORMAT_R8G8B8A8_UNORM};
  static constexpr DXGI_FORMAT kDepthFormat = DXGI_FORMAT_D32_FLOAT;
  static constexpr uint32_t kLevels = 6;
  // The ID of the n-th hair draw of a frame, as the blend factor: 1..255 / 255, exact in 8 bits.
  static float DrawId(uint32_t n) { return static_cast<float>(n % 255 + 1) / 255.0f; }

  struct Settings {
    uint32_t debug = 0;  // 1 = the hair's opacity, 2 = its light alone, 3 = the game's own hair pixels
    // How light is shared among the pixels round one, the opacity that counts as solid, and how long light is kept
    // (soft_edges.hlsl's g_spread and the four after it).
    static constexpr uint32_t kTunes = 5;
    float tune[kTunes] = {1.0f, 0.001f, 32.0f, 0.78f, 24.0f};
    ID3D12Resource* depth = nullptr;     // the scene's, readable by compute shaders
    ID3D12Resource* velocity = nullptr;  // the game's (R16G16_UNORM), readable by compute shaders; null: none is kept
    // The camera's jitter of the frame before less this frame's, in pixels (right and down): the motion leaves it out.
    float jitter_back[2] = {};
    // Ray Reconstruction needs the colour before transparency. Its format is known only after the blend.
    bool snapshot = false;
    // `scene` is ray tracing's noise, which Ray Reconstruction cleans after the blend: another number, over 0, every
    // frame. 0: it is not.
    uint32_t noise = 0;
    uint64_t present = 0;  // for motion history
    // Finish follows once the game has drawn what is see-through. Until then `scene` shows no hair where the game's own
    // draw left what lies behind it.
    bool later = false;
  };

  SoftEdges() = default;
  SoftEdges(const SoftEdges&) = delete;
  SoftEdges& operator=(const SoftEdges&) = delete;
  ~SoftEdges();

  // Root signature, pipelines and descriptor heaps.
  bool Initialize(ID3D12Device* device, std::string* error);
  // Another build of the Resolve pass, to try one while the game runs. False: it is no such shader.
  bool ReplaceResolve(const void* code, size_t size);
  bool initialized() const { return root_signature_ != nullptr; }

  // Replaced resources live through the final recording that referenced them.
  bool EnsureSize(uint32_t width, uint32_t height);
  bool Matches(uint32_t width, uint32_t height) const;
  uint32_t width() const {
    std::lock_guard lock(mutex_);
    return width_;
  }
  uint32_t height() const {
    std::lock_guard lock(mutex_);
    return height_;
  }
  // Keeps RTV and DSV handles stable through the native draw calls.
  std::unique_lock<std::mutex> LockLayers(Recording& use, uint32_t width, uint32_t height);
  uint32_t TakeMissedTables() { return missed_tables_.exchange(0); }
  uint32_t TakeHistoryUsed() {
    return history_used_.exchange(0);
  }  // blends that used the kept light, since the last call
  // The first of kTargets consecutive RTV descriptors (one descriptor range for OMSetRenderTargets).
  D3D12_CPU_DESCRIPTOR_HANDLE layer_rtvs() const { return rtvs_; }
  D3D12_CPU_DESCRIPTOR_HANDLE visible_rtvs() const {
    return {rtvs_.ptr + static_cast<SIZE_T>(kTargets) * rtv_increment_};
  }
  D3D12_CPU_DESCRIPTOR_HANDLE layer_dsv() const { return dsv_; }
  // Every sample at the pixel's centre, for whatever draws into the layers or clears them, or as it was by default.
  static void CentreSamples(ID3D12GraphicsCommandList* cmd, bool centre);

  // Records the passes on `cmd`: reads and writes `scene` (in `scene_state`, any one state, which it is left in again).
  // Leaves the add-on's descriptor heap, compute root signature and pipeline bound: the caller puts the game's back.
  // Nothing without a Clear since the last call: the layers are not this frame's.
  void Composite(ID3D12GraphicsCommandList* cmd, ID3D12Resource* scene, D3D12_RESOURCE_STATES scene_state,
                 const Settings& settings, Recording* use = nullptr);
  // The scene colour whose blend waits for Finish, or null.
  ID3D12Resource* unfinished();
  // Records the last pass on `cmd`, over `scene` as it is now (in `scene_state`, left in it again). The caller puts the
  // game's state back, as after Composite. False: there was nothing to finish in it, and nothing is recorded.
  bool Finish(ID3D12GraphicsCommandList* cmd, ID3D12Resource* scene, D3D12_RESOURCE_STATES scene_state,
              Recording* use = nullptr);
  // Clears the layers for a frame (they are in the RENDER_TARGET and DEPTH_WRITE states between passes).
  // Null when disabled for this frame. Forget the previous blend without recording any GPU work.
  void Clear(ID3D12GraphicsCommandList* cmd, Recording* use = nullptr);
  // The colour before the last blend in the requested upscaler format (UNKNOWN means the scene format).
  // Returns null for an unavailable format, a missed blend or after DropSnapshot. Borrowed in
  // NON_PIXEL_SHADER_RESOURCE.
  ID3D12Resource* snapshot(DXGI_FORMAT format, ID3D12Resource** scene,
                           ff7r::gpu::TextureAccess access = ff7r::gpu::TextureAccess::kTest);
  // The last blend's snapshot has served its frame: none until the next blend takes one.
  void DropSnapshot();

 private:
  void KeepLayers(Recording& use);
  struct Table {
    D3D12_CPU_DESCRIPTOR_HANDLE cpu;
    D3D12_GPU_DESCRIPTOR_HANDLE gpu;
  };
  Table NextTable();
  bool EnsureHistory();
  bool EnsureLater(DXGI_FORMAT scene_format);
  void WriteSrv(const Table& table, uint32_t slot, ID3D12Resource* resource, DXGI_FORMAT format);
  void WriteLayersSrv(const Table& table, uint32_t slot, ID3D12Resource* resource, DXGI_FORMAT format);
  void WriteUav(const Table& table, uint32_t slot, ID3D12Resource* resource, DXGI_FORMAT format);
  void ReleaseTextures();

  ID3D12Device* device_ = nullptr;
  ID3D12RootSignature* root_signature_ = nullptr;
  ID3D12PipelineState* light_ = nullptr;
  ID3D12PipelineState* downsample_ = nullptr;
  ID3D12PipelineState* resolve_ = nullptr;
  ID3D12PipelineState* finish_ = nullptr;
  ID3D12DescriptorHeap* view_heap_ = nullptr;  // shader visible, a ring of tables
  ID3D12DescriptorHeap* rtv_heap_ = nullptr;
  ID3D12DescriptorHeap* dsv_heap_ = nullptr;
  uint32_t view_increment_ = 0;
  uint32_t rtv_increment_ = 0;
  uint32_t next_table_ = 0;

  mutable std::mutex mutex_;
  uint32_t width_ = 0, height_ = 0;
  ID3D12Resource* targets_[kTargets] = {};  // the layers
  ID3D12Resource* visible_[kTargets] = {};
  ID3D12Resource* layer_depth_ = nullptr;
  ID3D12Resource* levels_[kLevels] = {};     // light and depth
  ID3D12Resource* id_levels_[kLevels] = {};  // draw ID
  D3D12_CPU_DESCRIPTOR_HANDLE rtvs_ = {};
  D3D12_CPU_DESCRIPTOR_HANDLE dsv_ = {};
  bool cleared_ = false;  // since the last blend
  // What Resolve leaves for Finish, and the scene colour's copy that reads from. Made at the first blend that needs
  // them.
  ID3D12Resource *mixed_ = nullptr, *drawn_ = nullptr;
  ID3D12Resource* unfinished_ = nullptr;  // only compared, never used
  // The light kept from frame to frame: written by one blend, read by the next. Made at the first blend with motion.
  static constexpr uint32_t kKept = 2, kHistoryTextures = kKept + 2;
  static constexpr DXGI_FORMAT kHistoryFormats[kHistoryTextures] = {
      DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R32G32_FLOAT,
      DXGI_FORMAT_R16G16B16A16_FLOAT};
  ID3D12Resource* history_[2][kHistoryTextures] = {};
  uint32_t history_written_ = 0;
  bool history_valid_ = false, history_failed_ = false;
  uint64_t history_present_ = 0;
  std::atomic<uint32_t> history_used_{0};
  static constexpr DXGI_FORMAT kSnapshotFormats[] = {DXGI_FORMAT_R11G11B10_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT};
  static constexpr uint32_t kSnapshots = sizeof(kSnapshotFormats) / sizeof(kSnapshotFormats[0]);
  ID3D12Resource* snapshots_[kSnapshots] = {};
  DXGI_FORMAT snapshot_source_format_ = DXGI_FORMAT_UNKNOWN;
  bool snapshot_allocated_ = false;
  ID3D12Resource* snapshot_scene_ = nullptr;  // only compared, never used; null: no snapshot to give
  ff7r::gpu::TextureExport exported_[kSnapshots];
  // Six light levels, resolve and a possible finish on a different list.
  static constexpr uint32_t kTablesPerBlend = kLevels + 2, kBlends = 16;
  std::weak_ptr<void> busy_[kBlends];
  std::shared_ptr<void> pending_finish_;
  uint32_t finish_table_ = 0;
  bool ReserveTables(Recording& use);
  std::atomic<uint32_t> missed_tables_{0};
};

}  // namespace vegfix
