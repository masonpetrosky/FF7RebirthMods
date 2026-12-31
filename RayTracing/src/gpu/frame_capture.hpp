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
  // A film of a longer stretch (a route through the world, 2026-12-08): every `every`-th present is recorded, and of
  // each frame every `scale`-th pixel of every `scale`-th row is kept (in the swapchain's own format, unfiltered).
  // Given in the step's toggle list (every=6,scale=4): reserved names, not toggles of the add-on. Each step also gets
  // <step>.times.txt: per frame its index, the performance counter at its present and the local time.
  uint32_t every = 1, scale = 1;
  // A box of the picture alone (x0=1300,y0=800,x1=2300,y1=1900, the picture's own pixels, before `scale`; x1 or y1
  // 0: to that edge): what one character fills at full resolution is a tenth of the bytes, so the drive keeps up and
  // the game keeps its pace. Reserved names like every and scale; the step's json has the box kept ("crop").
  uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  // cuts=N: only the N presents from each camera cut of the game's on (Callbacks::camera_cuts), the cut's own
  // first: every shot of a flight at full size without the minutes between. A step ends once it has `frames`
  // of them, or when it is cancelled (what it holds stays). Reserved like every and scale.
  uint32_t cuts = 0;
  std::vector<Toggle> toggles;
};

struct Callbacks {
  // Read/write one of the add-on's toggles by name; returns false if the name is unknown.
  std::function<std::function<bool()>(const std::string&)> snapshot;
  std::function<bool(const std::string& name, int* out_value)> get_toggle;
  std::function<bool(const std::string& name, int value)> set_toggle;
  std::function<void(bool is_error, const std::string& message)> log;
  // How many camera cuts the game has made, counted before a cut's first present (NPC Motion's count). Every
  // film's times give it for each frame, from the film's first; a step with cuts=N cannot start without it.
  std::function<uint64_t()> camera_cuts;
};

// Parses a semicolon-separated sequence spec:
//   name[:frames[:settle[:toggle=val,toggle=val,...]]]; ...
// (frames 1..kMaxFrames; among the toggles every=N, scale=N, cuts=N and the box x0, y0, x1, y1 are the step's own,
// see Step.)
inline constexpr int kMaxFrames = 100000;
// Empty spec gives one default step ("capture:16:4"). Returns false with `error` on malformed input.
bool ParseSequence(const std::string& spec, std::vector<Step>* out, std::string* error);

class Recorder {
 public:
  Recorder() = default;
  ~Recorder();
  Recorder(const Recorder&) = delete;
  Recorder& operator=(const Recorder&) = delete;

  // Starts a capture sequence into `folder` (created if needed). Saves and later restores every toggle touched by
  // `steps`. Returns false (and logs why) if already active, if `folder` is empty, if any toggle name is unknown, or
  // if the folder's drive has less than the floor free.
  bool Start(const std::filesystem::path& folder, const std::string& sequence_spec, const std::string& commit,
             Callbacks callbacks, std::string* error = nullptr);

  // What a capture must leave free on its drive (2026-12-09: a film whose stop key went unseen ran on towards its
  // 92 GB): none starts below it, and one that reaches it is cancelled. Tests set their own.
  static constexpr uint64_t kMinFreeBytes = 16ull << 30;
  void SetMinFreeBytes(uint64_t bytes) { min_free_bytes_ = bytes; }

  // Cancels an active capture, restores all modified toggles, and lets in-flight GPU copies drain cleanly.
  void Cancel(const char* reason = "cancelled by user");

  // Called on every Present with the native device, presentation queue, current swapchain backbuffer, and color space
  // label (e.g. "hdr10_pq", "scrgb", "srgb"). `initial_state` is D3D12_RESOURCE_STATE_PRESENT in game.
  void AtPresent(ID3D12Device* device, ID3D12CommandQueue* queue, ID3D12Resource* backbuffer,
                 const char* color_space_name, D3D12_RESOURCE_STATES initial_state = D3D12_RESOURCE_STATE_PRESENT);

  // Drains any pending GPU work and stops the background writer thread (called at OnDestroyDevice, never under the
  // loader lock).
  void Shutdown();
  // At the process's end, when no Shutdown ran (the game exits without destroying its device): Windows has ended the
  // writer thread with the others, perhaps inside a lock of ours, and frees what the recorder holds. The recorder
  // lets go of everything as it is (no lock taken, no GPU work under the loader lock) and its destructor does nothing.
  void Abandon() {
    abandoned_ = true;
    if (writer_thread_.joinable()) writer_thread_.detach();
  }

  // True while a sequence is settling, recording, or draining GPU readbacks.
  bool Active() const { return active_.load(std::memory_order_relaxed); }

  // True when ShowState / on-screen overlays should hide so recorded frames stay clean.
  bool HideOverlay() const { return hide_overlay_.load(std::memory_order_relaxed); }

  // Short status line for the on-screen overlay (empty when idle and past the post-capture banner window).
  std::string StatusText() const;

 private:
  enum class Fault { None, Fence, Event, Readback, Reset, Close, Signal, Wait, Removed, Map, WriterFull };
#ifdef FF7RT_TEST_SHADERS
  friend struct RecorderFailures;
  Fault fault_ = Fault::None;
  bool Fail(Fault operation) {
    if (operation != fault_) return false;
    fault_ = Fault::None;
    return true;
  }
#else
  static constexpr bool Fail(Fault) { return false; }
#endif
  static constexpr uint32_t kSlots = 3;
  // What waits for the writer, at most: steps write in bursts (cuts=N 40 frames of 4K, 1.3 GB in three quarters of a
  // second; a tour a few a picture) with seconds between them, and the game streams from the same drive. Room for six
  // large frames even above 4K.
  static constexpr size_t kBaseQueuedFrames = 6;
  static constexpr size_t kQueuedBytes = size_t{1} << 30;
  static constexpr size_t kMaxQueuedFrames = 96;
  // A present waits for the writer's queue when it is full, so a film holds every frame; but a drive that falls far
  // behind (a full SSD cache writes a frame a second) would hold each present that long, Windows would call the
  // game hung (after 5 s), and its window then takes no key, the capture's own included. A frame that waits this long
  // ends the capture instead. (500 ms and 200 MB until 2026-12-29: a tour's five pictures a load into Chapter 10.)
  static constexpr uint32_t kWriterWaitMs = 2000;
  static constexpr uint32_t kFreeSpaceCheckFrames = 32;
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
    uint32_t every = 1, scale = 1;
    uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // the step's box (Step)
    uint32_t cuts = 0, cut = 0;               // the step's cuts=N; the camera cuts since the film began
    uint64_t qpc = 0;                         // at the frame's present
    char clock[16] = {};                      // the local time then, HH:MM:SS:mmm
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
    uint32_t every = 1, scale = 1;
    uint32_t crop[4] = {};  // the box kept, in the picture's pixels: x0, y0, x1, y1
    uint32_t cuts = 0, cut = 0;
    uint64_t qpc = 0;
    std::string clock;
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
  bool EnterStep(size_t index);
  void RestoreToggles();
  void FinishSequence(bool cancelled, const std::string& note);
  void SetStatus(std::string text, double ttl_seconds = 0.0);
  void Log(bool is_error, const std::string& message);

  // Writer thread helpers. EnqueueWrite: false when the queue stayed full for kWriterWaitMs (the frame is dropped;
  // CopySlotToWriter sets `stalled_` and AtPresent cancels the capture); the cancel sentinel always goes in.
  bool EnqueueWrite(WriteJob job);
  uint64_t CameraCuts() const { return callbacks_.camera_cuts ? callbacks_.camera_cuts() : 0; }
  bool FreeSpaceLeft() const;
  static std::string StalledNote();
  void StopWriter();
  void WriterLoop();

  // State touched only on the present thread (or under Shutdown):
  Phase phase_ = Phase::kIdle;
  bool cancelled_ = false;
  std::filesystem::path folder_;
  std::string commit_;
  Callbacks callbacks_;
  std::vector<Step> steps_;
  std::vector<std::function<bool()>> saved_toggles_;
  size_t step_index_ = 0;
  uint32_t settle_left_ = 0;
  uint32_t recorded_in_step_ = 0;
  uint32_t presents_in_step_ = 0;  // while recording: a step with every = N records the presents 0, N, 2N, ...
  uint64_t cuts_at_start_ = 0;     // Callbacks::camera_cuts when the film began
  uint64_t cuts_seen_ = 0;         // and at the last present
  uint32_t cut_frames_left_ = 0;   // of a step with cuts=N: the presents still to record after the last cut
  uint32_t total_recorded_ = 0;
  uint32_t total_expected_ = 0;
  bool stalled_ = false;  // a frame waited kWriterWaitMs for the writer
  uint64_t min_free_bytes_ = kMinFreeBytes;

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
  bool abandoned_ = false;  // Abandon ran: the destructor leaves everything as it is
  std::mutex writer_mutex_;
  std::condition_variable writer_cv_;
  std::deque<WriteJob> writer_queue_;
  size_t queued_bytes_ = 0;
  bool writer_busy_ = false, signal_pending_ = false, quarantined_ = false;
  bool writer_stopping_ = false;
  std::atomic<uint64_t> writer_errors_{0};
};

}  // namespace ff7rt::frame_capture
