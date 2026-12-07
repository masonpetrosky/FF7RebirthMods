// Native in-addon swapchain A/B frame capturer (build 30): steps through a configured sequence of this add-on's
// toggles inside OnPresent, reads back consecutive swapchain backbuffers through a ring of D3D12 readback buffers
// (zero idle memory when inactive), and writes tightly packed raw HDR/SDR frames plus JSON metadata to DumpFolder on a
// background thread. Needs no external screen grabber, window focus or synthetic keypresses.
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ff7rt::frame_capture {

struct Toggle {
  std::string name;
  int value = 0;
};

struct Step {
  std::string name;
  uint32_t frames = 16;
  uint32_t settle = 60;
  std::vector<Toggle> toggles;
};

struct Callbacks {
  // Read/write one of the add-on's toggles by name; returns false if the name is unknown.
  std::function<bool(const std::string& name, int* out_value)> get_toggle;
  std::function<bool(const std::string& name, int value)> set_toggle;
  std::function<void(bool is_error, const std::string& message)> log;
};

// Parses a semicolon-separated sequence spec:
//   name[:frames[:settle[:toggle=val,toggle=val,...]]]; ...
// Empty spec gives one default step ("capture:16:4"). Returns false with `error` on malformed input.
bool ParseSequence(const std::string& spec, std::vector<Step>* out, std::string* error);

class Recorder {
 public:
  Recorder() = default;
  ~Recorder();
  Recorder(const Recorder&) = delete;
  Recorder& operator=(const Recorder&) = delete;

  // Starts a capture sequence into `folder` (created if needed). Saves and later restores every toggle touched by
  // `steps`. Returns false (and logs why) if already active, if `folder` is empty, or if any toggle name is unknown.
  bool Start(const std::filesystem::path& folder, const std::string& sequence_spec, const std::string& commit,
             Callbacks callbacks, std::string* error = nullptr);

  // Cancels an active capture, restores all modified toggles, and lets in-flight GPU copies drain cleanly.
  void Cancel(const char* reason = "cancelled by user");

  // Called on every Present with the native device, presentation queue, current swapchain backbuffer, and color space
  // label (e.g. "hdr10_pq", "scrgb", "srgb"). `initial_state` is D3D12_RESOURCE_STATE_PRESENT in game.
  void AtPresent(ID3D12Device* device, ID3D12CommandQueue* queue, ID3D12Resource* backbuffer,
                 const char* color_space_name, D3D12_RESOURCE_STATES initial_state = D3D12_RESOURCE_STATE_PRESENT);

  // Drains any pending GPU work and stops the background writer thread (called at OnDestroyDevice, never under the
  // loader lock).
  void Shutdown();

  // True while a sequence is settling, recording, or draining GPU readbacks.
  bool Active() const { return active_.load(std::memory_order_relaxed); }

  // True when ShowState / on-screen overlays should hide so recorded frames stay clean.
  bool HideOverlay() const { return hide_overlay_.load(std::memory_order_relaxed); }

  // Short status line for the on-screen overlay (empty when idle and past the post-capture banner window).
  std::string StatusText() const;

 private:
  static constexpr uint32_t kSlots = 3;
  static constexpr size_t kMaxQueuedFrames = 6;
  static constexpr uint32_t kMinOverlayHideSettle = 2;

  enum class Phase { kIdle, kSettling, kRecording, kDraining };

  struct GpuSlot {
    ID3D12CommandAllocator* alloc = nullptr;
    ID3D12GraphicsCommandList* list = nullptr;
    ID3D12Resource* readback = nullptr;
    uint64_t fence_value = 0;
    bool in_flight = false;
    // Metadata for the frame copied into this slot:
    std::string step_name;
    uint32_t frame_index = 0;
    uint32_t total_frames = 0;
    bool sequence_last = false;
  };

  struct WriteJob {
    std::filesystem::path raw_path;
    std::filesystem::path meta_path;
    std::filesystem::path manifest_path;
    std::string step_name;
    std::string color_space;
    std::string commit;
    uint32_t frame_index = 0;
    uint32_t total_frames = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t dxgi_format = 0;
    uint32_t bpp = 0;
    bool sequence_last = false;
    std::vector<uint8_t> pixels;
  };

  struct ManifestEntry {
    std::string name;
    uint32_t frames = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t dxgi_format = 0;
    uint32_t bpp = 0;
    std::string color_space;
  };

  bool InitGpu(ID3D12Device* device, ID3D12CommandQueue* queue, const D3D12_RESOURCE_DESC& desc,
               const char* color_space_name, std::string* error);
  void ReleaseGpu(bool wait_for_gpu);
  bool DrainSlots(bool wait_all);
  bool WaitForSlot(GpuSlot& slot);
  void CopySlotToWriter(GpuSlot& slot);
  void EnterStep(size_t index);
  void RestoreToggles();
  void FinishSequence(bool cancelled, const std::string& note);
  void SetStatus(std::string text, double ttl_seconds = 0.0);
  void Log(bool is_error, const std::string& message);

  // Writer thread helpers
  void EnqueueWrite(WriteJob job);
  void StopWriter();
  void WriterLoop();

  // State touched only on the present thread (or under Shutdown):
  Phase phase_ = Phase::kIdle;
  bool cancelled_ = false;
  std::filesystem::path folder_;
  std::string commit_;
  Callbacks callbacks_;
  std::vector<Step> steps_;
  std::vector<Toggle> saved_toggles_;
  size_t step_index_ = 0;
  uint32_t settle_left_ = 0;
  uint32_t recorded_in_step_ = 0;
  uint32_t total_recorded_ = 0;
  uint32_t total_expected_ = 0;

  // GPU readback ring (allocated only while active):
  ID3D12Device* device_ = nullptr;
  ID3D12CommandQueue* queue_ = nullptr;
  ID3D12Fence* fence_ = nullptr;
  HANDLE fence_event_ = nullptr;
  uint64_t next_fence_ = 0;
  uint32_t next_slot_ = 0;
  GpuSlot slots_[kSlots] = {};
  uint32_t width_ = 0;
  uint32_t height_ = 0;
  DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN;
  uint32_t bpp_ = 0;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint_ = {};
  UINT num_rows_ = 0;
  UINT64 row_bytes_ = 0;
  UINT64 total_bytes_ = 0;
  std::string color_space_;

  // Overlay & cross-thread state:
  std::atomic<bool> active_{false};
  std::atomic<bool> hide_overlay_{false};
  mutable std::mutex status_mutex_;
  std::string status_text_;
  uint64_t status_expire_qpc_ = 0;

  // Background disk writer:
  std::thread writer_thread_;
  std::mutex writer_mutex_;
  std::condition_variable writer_cv_;
  std::deque<WriteJob> writer_queue_;
  bool writer_stopping_ = false;
  std::atomic<uint64_t> writer_errors_{0};
};

}  // namespace ff7rt::frame_capture
