// Native in-addon swapchain A/B frame capturer (frame_capture.hpp).
// SPDX-License-Identifier: MIT

#include "gpu/frame_capture.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <unordered_set>

namespace ff7rt::frame_capture {

namespace {

std::string Trim(std::string s) {
  size_t a = 0;
  while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
  size_t b = s.size();
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
  return s.substr(a, b - a);
}

bool ValidStepName(const std::string& name) {
  if (name.empty() || name.size() > 64) return false;
  for (char c : name) {
    const unsigned char u = static_cast<unsigned char>(c);
    if (!std::isalnum(u) && c != '_' && c != '-') return false;
  }
  return true;
}

bool ParseInt(const std::string& s, int* out) {
  if (s.empty()) return false;
  char* end = nullptr;
  const long v = std::strtol(s.c_str(), &end, 10);
  if (end != s.c_str() + s.size()) return false;
  *out = static_cast<int>(v);
  return true;
}

std::string JsonEscape(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (char c : s) {
    if (c == '\\' || c == '"') out.push_back('\\');
    if (static_cast<unsigned char>(c) >= 0x20) out.push_back(c);
  }
  return out;
}

uint64_t QpcNow() {
  LARGE_INTEGER v;
  QueryPerformanceCounter(&v);
  return static_cast<uint64_t>(v.QuadPart);
}

uint64_t QpcFreq() {
  LARGE_INTEGER v;
  QueryPerformanceFrequency(&v);
  return static_cast<uint64_t>(v.QuadPart);
}

bool WriteTextFile(const std::filesystem::path& path, const std::string& text) {
  auto staging = path;
  staging += L".tmp";
  FILE* f = nullptr;
  if (_wfopen_s(&f, staging.c_str(), L"wb") != 0 || f == nullptr) return false;
  const size_t n = std::fwrite(text.data(), 1, text.size(), f);
  if (std::fclose(f) == 0 && n == text.size() && MoveFileExW(staging.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
    return true;
  DeleteFileW(staging.c_str());
  return false;
}

}  // namespace

bool ParseSequence(const std::string& spec, std::vector<Step>* out, std::string* error) {
  out->clear();
  const std::string trimmed = Trim(spec);
  if (trimmed.empty()) {
    Step s;
    s.name = "capture";
    s.frames = 16;
    s.settle = 4;
    out->push_back(std::move(s));
    return true;
  }

  std::unordered_set<std::string> seen_names;
  std::stringstream ss(trimmed);
  std::string item;
  while (std::getline(ss, item, ';')) {
    item = Trim(item);
    if (item.empty()) continue;

    // Split into up to 4 colon-separated parts: name[:frames[:settle[:toggles]]]
    std::vector<std::string> parts;
    size_t start = 0;
    for (int p = 0; p < 3; ++p) {
      const size_t pos = item.find(':', start);
      if (pos == std::string::npos) {
        parts.push_back(Trim(item.substr(start)));
        start = item.size();
        break;
      }
      parts.push_back(Trim(item.substr(start, pos - start)));
      start = pos + 1;
    }
    if (start < item.size()) parts.push_back(Trim(item.substr(start)));

    Step step;
    step.name = parts.empty() ? std::string() : parts[0];
    if (!ValidStepName(step.name)) {
      if (error) *error = "invalid step name '" + step.name + "' (use A-Z, a-z, 0-9, _, -)";
      return false;
    }
    auto key = step.name;
    for (auto& ch : key) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    const bool device =
        key.size() == 4 && (key.starts_with("com") || key.starts_with("lpt")) && key[3] >= '0' && key[3] <= '9';
    if (device || key == "con" || key == "aux" || key == "prn" || key == "nul" || key == "capture_manifest") {
      if (error) *error = "reserved step name '" + step.name + "'";
      return false;
    }
    if (!seen_names.insert(key).second) {
      if (error) *error = "duplicate step name '" + step.name + "'";
      return false;
    }
    if (parts.size() >= 2 && !parts[1].empty()) {
      int n = 0;
      if (!ParseInt(parts[1], &n) || n < 1 || n > kMaxFrames) {
        if (error) *error = "step '" + step.name + "': frames must be 1.." + std::to_string(kMaxFrames);
        return false;
      }
      step.frames = static_cast<uint32_t>(n);
    }
    if (parts.size() >= 3 && !parts[2].empty()) {
      int n = 0;
      if (!ParseInt(parts[2], &n) || n < 0 || n > 3600) {
        if (error) *error = "step '" + step.name + "': settle must be 0..3600";
        return false;
      }
      step.settle = static_cast<uint32_t>(n);
    }
    if (parts.size() >= 4 && !parts[3].empty()) {
      std::stringstream ts(parts[3]);
      std::string kv;
      while (std::getline(ts, kv, ',')) {
        kv = Trim(kv);
        if (kv.empty()) continue;
        const size_t eq = kv.find('=');
        if (eq == std::string::npos) {
          if (error) *error = "step '" + step.name + "': expected toggle=value, got '" + kv + "'";
          return false;
        }
        Toggle t;
        t.name = Trim(kv.substr(0, eq));
        std::transform(t.name.begin(), t.name.end(), t.name.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        const std::string val_str = Trim(kv.substr(eq + 1));
        if (t.name.empty() || !ParseInt(val_str, &t.value)) {
          if (error) *error = "step '" + step.name + "': bad toggle '" + kv + "'";
          return false;
        }
        if (t.name == "every" || t.name == "scale") {  // the step's own (Step), not toggles
          const bool every = t.name == "every";
          if (t.value < 1 || t.value > (every ? 1000 : 16)) {
            if (error) *error = "step '" + step.name + "': " + t.name + " must be 1.." + (every ? "1000" : "16");
            return false;
          }
          (every ? step.every : step.scale) = static_cast<uint32_t>(t.value);
          continue;
        }
        if (t.name == "x0" || t.name == "y0" || t.name == "x1" || t.name == "y1") {  // the step's box (Step)
          if (t.value < 0 || t.value > 65535) {
            if (error) *error = "step '" + step.name + "': " + t.name + " must be 0..65535";
            return false;
          }
          (t.name == "x0"   ? step.x0
           : t.name == "y0" ? step.y0
           : t.name == "x1" ? step.x1
                            : step.y1) = static_cast<uint32_t>(t.value);
          continue;
        }
        if (t.name == "cuts") {  // the step's own (Step)
          if (t.value < 1 || t.value > 1000) {
            if (error) *error = "step '" + step.name + "': cuts must be 1..1000";
            return false;
          }
          step.cuts = static_cast<uint32_t>(t.value);
          continue;
        }
        step.toggles.push_back(std::move(t));
      }
    }
    out->push_back(std::move(step));
  }

  if (out->empty()) {
    if (error) *error = "empty capture sequence";
    return false;
  }
  return true;
}

Recorder::~Recorder() {
  if (!abandoned_) Shutdown();
}

void Recorder::Log(bool is_error, const std::string& message) {
  if (callbacks_.log) callbacks_.log(is_error, message);
}

void Recorder::SetStatus(std::string text, double ttl_seconds) {
  std::lock_guard lock(status_mutex_);
  status_text_ = std::move(text);
  status_expire_qpc_ = ttl_seconds > 0.0 ? QpcNow() + static_cast<uint64_t>(ttl_seconds * QpcFreq()) : 0;
}

std::string Recorder::StatusText() const {
  std::lock_guard lock(status_mutex_);
  if (status_text_.empty()) return {};
  if (status_expire_qpc_ != 0 && QpcNow() >= status_expire_qpc_) return {};
  return status_text_;
}

bool Recorder::Start(const std::filesystem::path& folder, const std::string& sequence_spec, const std::string& commit,
                     Callbacks callbacks, std::string* error) {
  {
    std::lock_guard lock(writer_mutex_);
    if (writer_busy_ || !writer_queue_.empty() || quarantined_) {
      if (error) *error = "previous capture still pending";
      return false;
    }
  }
  if (phase_ != Phase::kIdle) {
    if (error) *error = "capture already in progress";
    return false;
  }
  if (folder.empty()) {
    if (error) *error = "DumpFolder is empty (set DumpFolder in FF7RebirthRayTracing.ini)";
    return false;
  }

  std::vector<Step> parsed;
  std::string parse_err;
  if (!ParseSequence(sequence_spec, &parsed, &parse_err)) {
    if (error) *error = parse_err;
    if (callbacks.log) callbacks.log(true, "Frame capture sequence rejected: " + parse_err);
    return false;
  }

  // Validate and save every unique toggle referenced across all steps before touching anything.
  std::vector<std::function<bool()>> saved;
  std::unordered_set<std::string> seen_toggles;
  uint32_t total_frames = 0;
  for (const Step& step : parsed) {
    total_frames += step.frames;
    if (step.cuts != 0 && !callbacks.camera_cuts) {
      const std::string msg = "step '" + step.name + "' waits for camera cuts, which nothing counts (no NPC Motion)";
      if (error) *error = msg;
      if (callbacks.log) callbacks.log(true, "Frame capture rejected: " + msg);
      return false;
    }
    for (const Toggle& t : step.toggles) {
      if (!seen_toggles.insert(t.name).second) continue;
      int orig = 0;
      if (!callbacks.set_toggle || !callbacks.get_toggle || !callbacks.get_toggle(t.name, &orig)) {
        const std::string msg = "unknown toggle '" + t.name + "' in step '" + step.name + "'";
        if (error) *error = msg;
        if (callbacks.log) callbacks.log(true, "Frame capture rejected: " + msg);
        return false;
      }
      auto restore = callbacks.snapshot ? callbacks.snapshot(t.name) : std::function<bool()>{};
      if (!restore) restore = [set = callbacks.set_toggle, name = t.name, orig] { return set(name, orig); };
      saved.push_back(std::move(restore));
    }
  }

  std::error_code ec;
  std::filesystem::create_directories(folder, ec);
  if (ec) {
    const std::string msg = "could not create folder '" + folder.string() + "': " + ec.message();
    if (error) *error = msg;
    if (callbacks.log) callbacks.log(true, "Frame capture rejected: " + msg);
    return false;
  }
  folder_ = folder;
  if (!FreeSpaceLeft()) {
    const std::string msg =
        "under " + std::to_string(min_free_bytes_ >> 30) + " GB free on the drive of '" + folder.string() + "'";
    if (error) *error = msg;
    if (callbacks.log) callbacks.log(true, "Frame capture rejected: " + msg);
    return false;
  }

  callbacks_ = std::move(callbacks);
  commit_ = commit;
  steps_ = std::move(parsed);
  saved_toggles_ = std::move(saved);
  step_index_ = 0;
  cancelled_ = false;
  stalled_ = false;
  total_recorded_ = 0;
  total_expected_ = total_frames;
  cuts_at_start_ = cuts_seen_ = CameraCuts();
  writer_errors_.store(0, std::memory_order_relaxed);

  {
    std::lock_guard lock(writer_mutex_);
    writer_stopping_ = false;
    if (!writer_thread_.joinable()) writer_thread_ = std::thread([this] { WriterLoop(); });
  }

  active_.store(true, std::memory_order_relaxed);
  Log(false, "Frame capture started: " + std::to_string(steps_.size()) + " step(s), " +
                 std::to_string(total_expected_) + " frame(s) -> " + folder_.string());
  if (!EnterStep(0)) {
    RestoreToggles();
    active_ = false;
    phase_ = Phase::kIdle;
    if (error) *error = "capture toggle rejected";
    return false;
  }
  return true;
}

bool Recorder::EnterStep(size_t index) {
  step_index_ = index;
  const Step& step = steps_[step_index_];
  // Restore baseline toggles first so each step only deviates by what it names explicitly.
  if (index)
    for (auto& restore : saved_toggles_)
      if (!restore()) return false;
  for (const auto& t : step.toggles)
    if (!callbacks_.set_toggle(t.name, t.value)) return false;
  recorded_in_step_ = 0;
  presents_in_step_ = 0;
  cut_frames_left_ = 0;
  settle_left_ = std::max(step.settle, kMinOverlayHideSettle);
  phase_ = Phase::kSettling;
  hide_overlay_.store(settle_left_ <= kMinOverlayHideSettle, std::memory_order_relaxed);
  SetStatus("Capture " + std::to_string(step_index_ + 1) + "/" + std::to_string(steps_.size()) + " (" + step.name +
            "): settling...");
  Log(false, "Frame capture step " + std::to_string(step_index_ + 1) + "/" + std::to_string(steps_.size()) + ": " +
                 step.name + " (" + std::to_string(step.frames) + " frames, settle " + std::to_string(settle_left_) +
                 ")");
  return true;
}

void Recorder::RestoreToggles() {
  for (auto it = saved_toggles_.rbegin(); it != saved_toggles_.rend(); ++it) {
    if (!(*it)()) {
      ++writer_errors_;
      Log(true, "Frame capture could not restore a setting");
    }
  }
  saved_toggles_.clear();
}

void Recorder::FinishSequence(bool cancelled, const std::string& note) {
  RestoreToggles();
  hide_overlay_.store(false, std::memory_order_relaxed);
  cancelled_ = cancelled;
  phase_ = Phase::kDraining;
  if (cancelled) {
    WriteJob sentinel;
    sentinel.total_frames = 0;  // tells writer to close any partial file without writing a manifest
    EnqueueWrite(std::move(sentinel));
    SetStatus("Capture cancelled: " + note, 6.0);
    Log(true, "Frame capture cancelled: " + note);
  } else {
    SetStatus("Capture saving (" + std::to_string(total_recorded_) + " frames)...", 10.0);
  }
}

void Recorder::Cancel(const char* reason) {
  if (phase_ == Phase::kIdle || phase_ == Phase::kDraining) return;
  FinishSequence(true, reason != nullptr ? reason : "cancelled");
}

std::string Recorder::StalledNote() {
  return "the drive did not keep up (a frame waited " + std::to_string(kWriterWaitMs) +
         " ms for the writer): film a box of the picture (x0, y0, x1, y1), fewer presents (every) or a smaller "
         "picture (scale)";
}

bool Recorder::FreeSpaceLeft() const {
  std::error_code ec;
  const std::filesystem::space_info space = std::filesystem::space(folder_, ec);
  return ec || space.available >= min_free_bytes_;  // a drive that cannot be asked is not held against the capture
}

bool Recorder::InitGpu(ID3D12Device* device, ID3D12CommandQueue* queue, const D3D12_RESOURCE_DESC& desc,
                       const char* color_space_name, std::string* error) {
  if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.SampleDesc.Count != 1 || desc.Width == 0 ||
      desc.Height == 0) {
    if (error) *error = "unsupported swapchain backbuffer description";
    return false;
  }
  device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint_, &num_rows_, &row_bytes_, &total_bytes_);
  if (num_rows_ != desc.Height || row_bytes_ == 0 || total_bytes_ == 0 || row_bytes_ % desc.Width != 0 ||
      footprint_.Footprint.RowPitch < row_bytes_) {
    if (error) *error = "unsupported swapchain format layout (format " + std::to_string(desc.Format) + ")";
    return false;
  }
  width_ = static_cast<uint32_t>(desc.Width);
  height_ = desc.Height;
  format_ = desc.Format;
  bpp_ = static_cast<uint32_t>(row_bytes_ / desc.Width);
  color_space_ = color_space_name != nullptr ? color_space_name : "unknown";
  device_ = device;
  queue_ = queue;
  queue_->AddRef();
  next_fence_ = 0;
  next_slot_ = 0;

  if (Fail(Fault::Fence) || FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)))) {
    if (error) *error = "CreateFence failed";
    ReleaseGpu(false);
    return false;
  }
  fence_event_ = Fail(Fault::Event) ? nullptr : CreateEventW(nullptr, FALSE, FALSE, nullptr);
  if (fence_event_ == nullptr) {
    if (error) *error = "CreateEventW failed";
    ReleaseGpu(false);
    return false;
  }

  D3D12_HEAP_PROPERTIES heap = {};
  heap.Type = D3D12_HEAP_TYPE_READBACK;
  D3D12_RESOURCE_DESC rb_desc = {};
  rb_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  rb_desc.Width = (total_bytes_ + 255) & ~UINT64{255};
  rb_desc.Height = 1;
  rb_desc.DepthOrArraySize = 1;
  rb_desc.MipLevels = 1;
  rb_desc.SampleDesc.Count = 1;
  rb_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

  for (uint32_t i = 0; i < kSlots; ++i) {
    GpuSlot& s = slots_[i];
    if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&s.alloc))) ||
        FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, s.alloc, nullptr, IID_PPV_ARGS(&s.list))) ||
        FAILED(s.list->Close()) || (i == 1 && Fail(Fault::Readback)) ||
        FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &rb_desc, D3D12_RESOURCE_STATE_COPY_DEST,
                                               nullptr, IID_PPV_ARGS(&s.readback)))) {
      if (error) *error = "failed to create D3D12 readback resources";
      ReleaseGpu(false);
      return false;
    }
  }
  return true;
}

bool Recorder::WaitForSlot(GpuSlot& slot) {
  if (!slot.in_flight) return true;
  if (!fence_) return false;
  if (fence_->GetCompletedValue() < slot.fence_value) {
    if (Fail(Fault::Wait)) return false;
    if (FAILED(fence_->SetEventOnCompletion(slot.fence_value, fence_event_))) return false;
    if (WaitForSingleObject(fence_event_, 5000) != WAIT_OBJECT_0) return false;
  }
  const auto completed = fence_->GetCompletedValue();
  return completed != UINT64_MAX && completed >= slot.fence_value;
}

void Recorder::CopySlotToWriter(GpuSlot& slot) {
  if (cancelled_) {
    slot.in_flight = false;
    slot.sequence_last = false;
    return;
  }
  void* mapped = nullptr;
  const D3D12_RANGE read_range = {0, static_cast<SIZE_T>(total_bytes_)};
  const D3D12_RANGE write_range = {0, 0};
  if (!Fail(Fault::Map) && SUCCEEDED(slot.readback->Map(0, &read_range, &mapped)) && mapped != nullptr) {
    WriteJob job;
    job.raw_path = folder_ / (slot.step_name + ".raw");
    job.meta_path = folder_ / (slot.step_name + ".json");
    job.manifest_path = folder_ / "capture_manifest.json";
    job.step_name = slot.step_name;
    job.color_space = color_space_;
    job.commit = commit_;
    job.frame_index = slot.frame_index;
    job.total_frames = slot.total_frames;
    const uint32_t scale = std::max(slot.scale, 1u);
    const uint32_t x0 = std::min(slot.x0, width_ - 1), y0 = std::min(slot.y0, height_ - 1);
    const uint32_t x1 = slot.x1 == 0 ? width_ : std::clamp(slot.x1, x0 + 1, width_);
    const uint32_t y1 = slot.y1 == 0 ? height_ : std::clamp(slot.y1, y0 + 1, height_);
    job.crop[0] = x0, job.crop[1] = y0, job.crop[2] = x1, job.crop[3] = y1;
    job.width = std::max((x1 - x0) / scale, 1u);
    job.height = std::max((y1 - y0) / scale, 1u);
    job.dxgi_format = static_cast<uint32_t>(format_);
    job.bpp = bpp_;
    job.sequence_last = slot.sequence_last;
    job.every = slot.every;
    job.scale = scale;
    job.cuts = slot.cuts, job.cut = slot.cut;
    job.qpc = slot.qpc;
    job.clock = slot.clock;
    const size_t row = static_cast<size_t>(job.width) * bpp_;
    job.pixels.resize(static_cast<size_t>(job.height) * row);
    const auto* src = static_cast<const uint8_t*>(mapped);
    uint8_t* dst = job.pixels.data();
    const size_t pitch = footprint_.Footprint.RowPitch;
    const uint8_t* box = src + static_cast<size_t>(y0) * pitch + static_cast<size_t>(x0) * bpp_;
    if (scale == 1) {
      if (pitch == row) {
        std::memcpy(dst, box, job.pixels.size());
      } else {
        for (uint32_t y = 0; y < job.height; ++y) std::memcpy(dst + y * row, box + y * pitch, row);
      }
    } else {
      const size_t step = static_cast<size_t>(scale) * bpp_;
      for (uint32_t y = 0; y < job.height; ++y) {
        const uint8_t* from = box + static_cast<size_t>(y) * scale * pitch;
        uint8_t* to = dst + y * row;
        for (uint32_t x = 0; x < job.width; ++x) std::memcpy(to + static_cast<size_t>(x) * bpp_, from + x * step, bpp_);
      }
    }
    slot.readback->Unmap(0, &write_range);
    if (!EnqueueWrite(std::move(job))) stalled_ = true;
  } else {
    ++writer_errors_;
    FinishSequence(true, "readback failed");
    Log(true, "Frame capture readback Map failed on step " + slot.step_name);
  }
  slot.in_flight = false;
  slot.sequence_last = false;
}

bool Recorder::DrainSlots(bool wait_all) {
  if (fence_ == nullptr) return true;
  // A single snapshot prevents a device-removal sentinel observed halfway
  // through draining from being mistaken for a completed copy.
  const auto completed = Fail(Fault::Removed) ? UINT64_MAX : fence_->GetCompletedValue();
  if (completed == UINT64_MAX) {
    if (!cancelled_) FinishSequence(true, "device removed");
    return true;
  }
  if (signal_pending_) {
    if (Fail(Fault::Signal) || FAILED(queue_->Signal(fence_, next_fence_))) return false;
    signal_pending_ = false;
  }
  // Drain in chronological fence order so frames always reach the writer strictly in order.
  uint32_t order[kSlots];
  uint32_t count = 0;
  for (uint32_t i = 0; i < kSlots; ++i) {
    if (slots_[i].in_flight) order[count++] = i;
  }
  std::sort(order, order + count,
            [&](uint32_t a, uint32_t b) { return slots_[a].fence_value < slots_[b].fence_value; });
  bool all_done = true;
  for (uint32_t k = 0; k < count; ++k) {
    GpuSlot& s = slots_[order[k]];
    if (completed < s.fence_value) {
      if (!wait_all) {
        all_done = false;
        break;  // keep strict chronological order: wait for earlier frames before copying later ones
      }
      if (!WaitForSlot(s)) {
        Log(true, "Frame capture timed out waiting for GPU fence");
        return false;
      }
    }
    CopySlotToWriter(s);
  }
  return all_done;
}

void Recorder::ReleaseGpu(bool wait_for_gpu) {
  if (wait_for_gpu && !DrainSlots(true)) {
    // The host can still execute these lists. Keep the references and reject reuse.
    // A later shutdown retries only retirement. It must never enqueue pixels
    // after StopWriter has joined the last writer.
    if (!cancelled_) FinishSequence(true, "GPU work still pending at shutdown");
    quarantined_ = true;
    Log(true, "Frame capture retained GPU resources pending completion");
    return;
  }
  quarantined_ = false;
  signal_pending_ = false;
  for (GpuSlot& s : slots_) {
    if (s.list != nullptr) {
      s.list->Release();
      s.list = nullptr;
    }
    if (s.alloc != nullptr) {
      s.alloc->Release();
      s.alloc = nullptr;
    }
    if (s.readback != nullptr) {
      s.readback->Release();
      s.readback = nullptr;
    }
    s.in_flight = false;
    s.fence_value = 0;
    s.sequence_last = false;
  }
  if (fence_ != nullptr) {
    fence_->Release();
    fence_ = nullptr;
  }
  if (fence_event_ != nullptr) {
    CloseHandle(fence_event_);
    fence_event_ = nullptr;
  }
  device_ = nullptr;
  if (queue_) queue_->Release();
  queue_ = nullptr;
  width_ = height_ = bpp_ = 0;
  format_ = DXGI_FORMAT_UNKNOWN;
  next_fence_ = 0;
  next_slot_ = 0;
}

void Recorder::AtPresent(ID3D12Device* device, ID3D12CommandQueue* queue, ID3D12Resource* backbuffer,
                         const char* color_space_name, D3D12_RESOURCE_STATES initial_state) {
  if (phase_ == Phase::kIdle) return;

  if (phase_ == Phase::kDraining) {
    const bool drained = DrainSlots(false);
    if (stalled_ && !cancelled_) FinishSequence(true, StalledNote());  // its last frames: what is written stays
    if (drained) {
      ReleaseGpu(false);
      phase_ = Phase::kIdle;
      active_.store(false, std::memory_order_relaxed);
      hide_overlay_.store(false, std::memory_order_relaxed);
    }
    return;
  }

  if (device == nullptr || queue == nullptr || backbuffer == nullptr) return;
  const D3D12_RESOURCE_DESC desc = backbuffer->GetDesc();
  if (fence_ == nullptr) {
    std::string err;
    if (!InitGpu(device, queue, desc, color_space_name, &err)) {
      FinishSequence(true, err);
      return;
    }
  } else {
    if (queue != queue_ || device != device_) return;  // ignore secondary swapchains
    if (desc.Width != width_ || desc.Height != height_ || desc.Format != format_) {
      FinishSequence(true, "swapchain resized or format changed during capture");
      return;
    }
  }

  DrainSlots(false);
  if (cancelled_) return;
  if (stalled_) {
    FinishSequence(true, StalledNote());
    return;
  }

  const uint64_t cuts = CameraCuts();
  const bool cut = cuts != cuts_seen_;
  cuts_seen_ = cuts;
  if (phase_ == Phase::kSettling) {
    if (settle_left_ > 0) --settle_left_;
    hide_overlay_.store(settle_left_ <= kMinOverlayHideSettle, std::memory_order_relaxed);
    if (settle_left_ == 0) {
      phase_ = Phase::kRecording;
      hide_overlay_.store(true, std::memory_order_relaxed);
    }
    return;
  }

  // phase_ == Phase::kRecording: copy this frame's backbuffer into the next ring slot (of a step with every = N, the
  // presents 0, N, 2N, ... only; of one with cuts = N, only the N presents from each camera cut on).
  if (const uint32_t n = steps_[step_index_].cuts; n != 0) {
    if (cut) cut_frames_left_ = n, presents_in_step_ = 0;
    if (cut_frames_left_ == 0) return;
    --cut_frames_left_;
  }
  if (presents_in_step_++ % std::max(steps_[step_index_].every, 1u) != 0) return;
  GpuSlot& slot = slots_[next_slot_];
  next_slot_ = (next_slot_ + 1) % kSlots;
  if (slot.in_flight) {
    // Drain all earlier slots up through this one in chronological order.
    if (!WaitForSlot(slot)) {
      FinishSequence(true, "GPU fence wait failed");
      return;
    }
    DrainSlots(false);
    if (cancelled_) return;
  }

  if (Fail(Fault::Reset) || FAILED(slot.alloc->Reset()) || FAILED(slot.list->Reset(slot.alloc, nullptr))) {
    FinishSequence(true, "command list reset failed");
    return;
  }

  if (initial_state != D3D12_RESOURCE_STATE_COPY_SOURCE) {
    D3D12_RESOURCE_BARRIER to_copy = {};
    to_copy.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    to_copy.Transition.pResource = backbuffer;
    to_copy.Transition.Subresource = 0;
    to_copy.Transition.StateBefore = initial_state;
    to_copy.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    slot.list->ResourceBarrier(1, &to_copy);
  }

  D3D12_TEXTURE_COPY_LOCATION dst = {};
  dst.pResource = slot.readback;
  dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
  dst.PlacedFootprint = footprint_;

  D3D12_TEXTURE_COPY_LOCATION src = {};
  src.pResource = backbuffer;
  src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  src.SubresourceIndex = 0;

  slot.list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);

  if (initial_state != D3D12_RESOURCE_STATE_COPY_SOURCE) {
    D3D12_RESOURCE_BARRIER to_present = {};
    to_present.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    to_present.Transition.pResource = backbuffer;
    to_present.Transition.Subresource = 0;
    to_present.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
    to_present.Transition.StateAfter = initial_state;
    slot.list->ResourceBarrier(1, &to_present);
  }

  if (FAILED(slot.list->Close()) || Fail(Fault::Close)) {
    FinishSequence(true, "command list close failed");
    return;
  }

  ID3D12CommandList* cmd = slot.list;
  queue_->ExecuteCommandLists(1, &cmd);
  ++next_fence_;
  slot.in_flight = true;
  slot.fence_value = next_fence_;
  if (Fail(Fault::Signal) || FAILED(queue_->Signal(fence_, next_fence_))) {
    signal_pending_ = true;
    FinishSequence(true, "queue Signal failed");
    return;
  }

  const Step& step = steps_[step_index_];
  slot.step_name = step.name;
  slot.frame_index = recorded_in_step_;
  slot.total_frames = step.frames;
  slot.sequence_last = false;
  slot.every = step.every;
  slot.scale = step.scale;
  slot.x0 = step.x0, slot.y0 = step.y0, slot.x1 = step.x1, slot.y1 = step.y1;
  slot.cuts = step.cuts;
  slot.cut = static_cast<uint32_t>(cuts_seen_ - cuts_at_start_);
  slot.qpc = QpcNow();
  SYSTEMTIME local;
  GetLocalTime(&local);
  std::snprintf(slot.clock, sizeof(slot.clock), "%02u:%02u:%02u:%03u", local.wHour, local.wMinute, local.wSecond,
                local.wMilliseconds);

  ++recorded_in_step_;
  ++total_recorded_;
  if (total_recorded_ % kFreeSpaceCheckFrames == 0 && !FreeSpaceLeft()) {
    FinishSequence(true, "under " + std::to_string(min_free_bytes_ >> 30) + " GB left on the capture's drive");
    return;
  }

  if (recorded_in_step_ >= step.frames) {
    if (step_index_ + 1 < steps_.size()) {
      if (!EnterStep(step_index_ + 1)) FinishSequence(true, "capture toggle rejected");
    } else {
      slot.sequence_last = true;
      FinishSequence(false, "");
    }
  }
}

bool Recorder::EnqueueWrite(WriteJob job) {
  std::unique_lock lock(writer_mutex_);
  const bool sentinel = job.total_frames == 0;
  const auto has_room = [&] {
    return writer_stopping_ || writer_queue_.size() < kBaseQueuedFrames ||
           (writer_queue_.size() < kMaxQueuedFrames && queued_bytes_ + job.pixels.size() <= kQueuedBytes);
  };
  if (!sentinel &&
      (Fail(Fault::WriterFull) || !writer_cv_.wait_for(lock, std::chrono::milliseconds(kWriterWaitMs), has_room)))
    return false;
  if (writer_stopping_) return true;
  writer_queue_.push_back(std::move(job));
  queued_bytes_ += writer_queue_.back().pixels.size();
  lock.unlock();
  writer_cv_.notify_all();
  return true;
}

void Recorder::StopWriter() {
  {
    std::lock_guard lock(writer_mutex_);
    writer_stopping_ = true;
  }
  writer_cv_.notify_all();
  if (writer_thread_.joinable()) writer_thread_.join();
  std::lock_guard lock(writer_mutex_);
  writer_queue_.clear();
  queued_bytes_ = 0;
  writer_stopping_ = false;
}

void Recorder::WriterLoop() {
  FILE* open_file = nullptr;
  std::filesystem::path open_path;
  bool step_ok = true;
  std::vector<ManifestEntry> manifest;
  std::string times;   // the open step's frames: index, performance counter, local time, camera cuts so far
  WriteJob open_step;  // the open step's last frame (without its pixels), and how many are written
  uint32_t open_frames = 0;

  // The step's <step>.json and <step>.times.txt, with the frames it holds (fewer than asked for when cancelled).
  auto write_meta = [&](const WriteJob& job, uint32_t frames) {
    std::filesystem::path times_path = job.meta_path;
    times_path.replace_extension(".times.txt");
    if (!WriteTextFile(times_path, times)) return false;
    char buf[640];
    std::snprintf(buf, sizeof(buf),
                  "{\n"
                  "  \"name\": \"%s\",\n"
                  "  \"frames\": %u,\n"
                  "  \"width\": %u,\n"
                  "  \"height\": %u,\n"
                  "  \"dxgi_format\": %u,\n"
                  "  \"bytes_per_pixel\": %u,\n"
                  "  \"color_space\": \"%s\",\n"
                  "  \"commit\": \"%s\",\n"
                  "  \"every\": %u,\n"
                  "  \"scale\": %u,\n"
                  "  \"cuts\": %u,\n"
                  "  \"crop\": [%u, %u, %u, %u],\n"
                  "  \"qpc_frequency\": %llu\n"
                  "}\n",
                  JsonEscape(job.step_name).c_str(), frames, job.width, job.height, job.dxgi_format, job.bpp,
                  JsonEscape(job.color_space).c_str(), JsonEscape(job.commit).c_str(), job.every, job.scale, job.cuts,
                  job.crop[0], job.crop[1], job.crop[2], job.crop[3], static_cast<unsigned long long>(QpcFreq()));
    return WriteTextFile(job.meta_path, buf);
  };

  auto close_current = [&]() {
    if (open_file != nullptr) {
      if (std::fclose(open_file) != 0) {
        step_ok = false;
        ++writer_errors_;
        Log(true, "Frame capture close failed");
      }
      open_file = nullptr;
      open_path.clear();
    }
  };

  for (;;) {
    WriteJob job;
    {
      std::unique_lock lock(writer_mutex_);
      writer_busy_ = false;
      writer_cv_.wait(lock, [&] { return writer_stopping_ || !writer_queue_.empty(); });
      if (writer_queue_.empty()) break;
      writer_busy_ = true;
      job = std::move(writer_queue_.front());
      writer_queue_.pop_front();
      queued_bytes_ -= job.pixels.size();
    }
    writer_cv_.notify_all();

    if (job.total_frames == 0) {
      // Cancel sentinel: close any partial file and discard pending manifest entries. The frames the open step holds
      // stay readable: a film is ended by cancelling it (its json says how many it has).
      const bool partial = open_file != nullptr && open_frames != 0 && step_ok;
      close_current();
      if (partial && step_ok && !write_meta(open_step, open_frames)) {
        ++writer_errors_;
        step_ok = false;
      }
      if (partial && step_ok)
        Log(false, "Frame capture step written (cancelled): " + open_step.step_name + " (" +
                       std::to_string(open_frames) + " of " + std::to_string(open_step.total_frames) + " frames, " +
                       std::to_string(open_step.width) + "x" + std::to_string(open_step.height) + ")");
      open_frames = 0;
      manifest.clear();
      continue;
    }

    // Invalidate the old success record before overwriting any data it describes.
    if (job.frame_index == 0 && manifest.empty()) {
      auto previous = job.manifest_path;
      previous += L".previous";
      const auto attributes = GetFileAttributesW(job.manifest_path.c_str());
      const bool directory = attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
      if (directory || (!MoveFileExW(job.manifest_path.c_str(), previous.c_str(), MOVEFILE_REPLACE_EXISTING) &&
                        GetLastError() != ERROR_FILE_NOT_FOUND)) {
        ++writer_errors_;
        Log(true, "Frame capture cannot retire the previous manifest");
      }
    }
    if (job.frame_index == 0 || open_path != job.raw_path) {
      close_current();
      step_ok = true;
      times.clear();
      open_frames = 0;
      std::error_code ec;
      std::filesystem::create_directories(job.raw_path.parent_path(), ec);
      if (writer_errors_.load() || _wfopen_s(&open_file, job.raw_path.c_str(), L"wb") != 0 || open_file == nullptr) {
        step_ok = false;
        writer_errors_.fetch_add(1, std::memory_order_relaxed);
        Log(true, "Frame capture could not open " + job.raw_path.string());
      } else {
        open_path = job.raw_path;
      }
    }

    if (job.frame_index != open_frames || job.pixels.size() != uint64_t{job.width} * job.height * job.bpp) {
      step_ok = false;
      ++writer_errors_;
      Log(true, "Frame capture frame index or byte count mismatch");
    }
    if (step_ok && open_file != nullptr && !job.pixels.empty()) {
      const size_t written = std::fwrite(job.pixels.data(), 1, job.pixels.size(), open_file);
      if (written != job.pixels.size()) {
        step_ok = false;
        writer_errors_.fetch_add(1, std::memory_order_relaxed);
        Log(true, "Frame capture short write on " + job.raw_path.string());
      }
    }

    {
      char entry[64];
      std::snprintf(entry, sizeof(entry), "%u %llu %s %u\n", job.frame_index, static_cast<unsigned long long>(job.qpc),
                    job.clock.c_str(), job.cut);
      times += entry;
      ++open_frames;
      std::vector<uint8_t> pixels = std::move(job.pixels);  // written above; the rest of the job is the step's meta
      open_step = job;
      job.pixels = std::move(pixels);
    }

    if (job.frame_index + 1 >= job.total_frames) {
      close_current();
      open_frames = 0;
      if (step_ok) {
        if (!write_meta(job, job.total_frames)) {
          writer_errors_.fetch_add(1, std::memory_order_relaxed);
          Log(true, "Frame capture could not write " + job.meta_path.string());
        } else {
          manifest.push_back(
              {job.step_name, job.total_frames, job.width, job.height, job.dxgi_format, job.bpp, job.color_space});
          Log(false, "Frame capture step written: " + job.step_name + " (" + std::to_string(job.total_frames) +
                         " frames, " + std::to_string(job.width) + "x" + std::to_string(job.height) + ", dxgi_format " +
                         std::to_string(job.dxgi_format) + ", " + job.color_space + ")");
        }
      }
    }

    if (job.sequence_last) {
      std::string json = "{\n  \"commit\": \"" + JsonEscape(job.commit) + "\",\n  \"steps\": [\n";
      uint32_t total = 0;
      for (size_t i = 0; i < manifest.size(); ++i) {
        const ManifestEntry& e = manifest[i];
        total += e.frames;
        char entry[512];
        std::snprintf(entry, sizeof(entry),
                      "    {\"name\": \"%s\", \"frames\": %u, \"width\": %u, \"height\": %u, \"dxgi_format\": %u, "
                      "\"bytes_per_pixel\": %u, \"color_space\": \"%s\"}%s\n",
                      JsonEscape(e.name).c_str(), e.frames, e.width, e.height, e.dxgi_format, e.bpp,
                      JsonEscape(e.color_space).c_str(), i + 1 < manifest.size() ? "," : "");
        json += entry;
      }
      json += "  ]\n}\n";
      if (total != total_expected_ || manifest.size() != steps_.size()) ++writer_errors_;
      if (!writer_errors_.load() && !WriteTextFile(job.manifest_path, json)) ++writer_errors_;
      const uint64_t errs = writer_errors_.load(std::memory_order_relaxed);
      const std::string done = (errs ? "Capture failed: " : "Capture done: ") + std::to_string(total) + " frames (" +
                               std::to_string(manifest.size()) + " steps) -> " +
                               job.manifest_path.parent_path().filename().string() +
                               (errs ? " [" + std::to_string(errs) + " error(s)]" : "");
      SetStatus(done, 8.0);
      Log(errs != 0, done);
      manifest.clear();
    }
  }

  close_current();
}

void Recorder::Shutdown() {
  if (phase_ != Phase::kIdle) {
    RestoreToggles();
    ReleaseGpu(true);
    phase_ = Phase::kIdle;
    active_.store(false, std::memory_order_relaxed);
    hide_overlay_.store(false, std::memory_order_relaxed);
  } else {
    ReleaseGpu(quarantined_);
  }
  StopWriter();
}

}  // namespace ff7rt::frame_capture
