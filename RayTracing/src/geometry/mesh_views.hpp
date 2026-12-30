// Opt-in mesh stream diagnostics. No ReShade handles are dereferenced or kept alive here.
// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "capture/survey.hpp"

namespace ff7rt::mesh_views {

struct View {
  uint64_t handle = 0, resource = 0, generation = 0, offset = 0, raw_size = 0, capacity = 0;
  uint32_t format = 0;
  uint64_t address = 0;
  bool sparse = false;
  bool operator==(const View&) const = default;

  uint64_t Elements(uint32_t expected, bool typed_counts = false) const {
    if (!generation || format != expected || offset > capacity || offset % 4) return 0;
    // The live D3D12 backend supplies typed counts for these two four-byte formats.
    // We have only observed zero offsets there. Don't guess units for a partial view.
    if (typed_counts && offset) return 0;
    if (typed_counts && raw_size != UINT64_MAX) return raw_size <= capacity / 4 ? raw_size : 0;
    const uint64_t length = raw_size == UINT64_MAX ? capacity - offset : raw_size;
    return length <= capacity - offset && length % 4 == 0 ? length / 4 : 0;
  }
  std::string Describe() const {
    char line[240];
    snprintf(line, sizeof(line), "%llx/%llx@%llu fmt %u offset %llu raw %llu capacity %llu base %llx sparse %u", handle,
             resource, generation, format, offset, raw_size, capacity, address, unsigned(sparse));
    return line;
  }
};

constexpr uint32_t kCount = survey::kElements;
using Handles = std::array<uint64_t, 2 * kCount>;  // positions then UVs
using Snapshot = std::array<View, 2 * kCount>;

// A recording ID lasts only until Reset. Stamps order the observed callbacks, not GPU execution.
// The offline reader joins events to the draw/replay pair and to actual queue submissions.
struct Recording {
  uint64_t id = 0;
};
enum class Action : uint32_t { kBarrier = 1, kSource, kDestination, kSubmit, kCreate, kDestroy };
enum class Transfer : uint32_t { kRegion = 1, kWhole, kUpload, kTexture };
struct Event {
  uint64_t stamp, recording, generation, a, b;
  Action action;
  uint32_t detail;
};
static_assert(sizeof(Event) == 48);
struct Window {
  uint64_t watermark, number, count, barriers, transfers;
  uint32_t magic, dropped;
};
static_assert(sizeof(Window) == 48);

inline std::string ShaderId(const std::array<uint64_t, 2>& mesh_digest) {
  // Same byte order as the 16-byte digest after DXBC in a saved shader.
  const auto* bytes = reinterpret_cast<const unsigned char*>(mesh_digest.data());
  constexpr char digits[] = "0123456789abcdef";
  std::string result;
  for (size_t i = 0; i < 16; ++i) {
    result += digits[bytes[i] >> 4];
    result += digits[bytes[i] & 15];
  }
  return result;
}

// Reflected half2 views do not say how many pairs make a vertex. Only use layouts verified
// from the mesh shader's loads (docs/recon.md, sessions 133-134). Zero disables UV access.
constexpr uint32_t UvSets(PassKind pass, std::string_view shader) {
  if (pass == PassKind::kBase) {
    if (shader == "d90173eec359f8697a78aa9eda16aa4a") return 2;  // 11682
    if (shader == "1ba4e94389b0a05a5cb63efe88262ba4" || shader == "02fee41a3fe1dd139a7688e274a1609b")
      return 1;  // 11450, 11650
  }
  if (pass == PassKind::kShadowMesh &&
      (shader == "3647f893c70872e68e8279f4c8f43b0d" || shader == "935e35d0c71bb53159635347b5ca48ca"))
    return 1;  // 8631, 8892
  return 0;
}

// Only the base pass verified against current and previous positions in lighting-tests.md.
constexpr bool WindLayout(PassKind pass, std::string_view shader) {
  return pass == PassKind::kBase && shader == "02fee41a3fe1dd139a7688e274a1609b";
}

struct Wind {
  static constexpr uint32_t spaces[] = {2, 9, 12};  // primitive info, animation A, vertex indices
  static constexpr uint32_t streams = 3;
  using Views = std::array<View, kCount * streams>;
  using Slots = std::array<uint64_t, kCount * streams>;
  std::array<uint64_t, streams> tables{};
  uint64_t view = 0;  // b1 of the draw, valid only on the original list
  Views draw{}, replay{};
  std::array<bool, kCount * streams> bound_at_submit{};

  // A matching CPU descriptor and generation do not establish residency or authorize a GPU load.
  uint32_t Stable(uint32_t element) const {
    if (element >= kCount) return 0;
    uint32_t mask = 0;
    for (uint32_t s = 0; s < streams; ++s) {
      const uint32_t i = s * kCount + element;
      if (draw[i].generation && draw[i] == replay[i] && bound_at_submit[i]) mask |= 1u << s;
    }
    return mask;
  }

  std::string Describe(uint32_t element) const {
    if (element >= kCount) return "invalid element";
    std::string text = "stable " + std::to_string(Stable(element));
    for (uint32_t s = 0; s < streams; ++s) {
      const uint32_t i = s * kCount + element;
      text += " space " + std::to_string(spaces[s]) + " ";
      if (!tables[s]) text += "unbound";
      else {
        text += replay[i].Describe();
        if (draw[i] != replay[i]) text += " changed from " + draw[i].Describe();
        text += " bound " + std::to_string(bound_at_submit[i]);
      }
    }
    return text;
  }
};

struct Trace {
  std::array<uint64_t, 2> mesh_digest{};
  uint32_t uv_sets = 0;
  uint64_t recording = 0, draw_stamp = 0, replay_stamp = 0;
  Snapshot draw{}, replay{};
  std::array<bool, 2 * kCount> live_at_submit{};
  std::shared_ptr<Wind> wind;
};

class Registry {
 public:
  void Barrier(Recording& recording, uint64_t resource, uint32_t before, uint32_t after) {
    std::lock_guard lock(mutex_);
    ++barriers_;
    if (const uint64_t gen = Sparse(resource)) Emit(&recording, gen, Action::kBarrier, before, after);
  }
  // Size zero on a texture transfer means its byte extent is unknown. Whole copies use the allocation size.
  void Copy(Recording* recording, Transfer type, uint64_t source, uint64_t from, uint64_t dest, uint64_t to,
            uint64_t bytes) {
    std::lock_guard lock(mutex_);
    ++transfers_;
    const auto side = [&](uint64_t resource, uint64_t offset, Action action) {
      if (const uint64_t gen = Sparse(resource)) {
        const uint64_t length = bytes == UINT64_MAX ? buffers_.at(resource).bytes : bytes;
        Emit(recording, gen, action, offset, length, static_cast<uint32_t>(type));
      }
    };
    side(source, from, Action::kSource);
    side(dest, to, Action::kDestination);
  }
  void Execute(Recording& recording, uint64_t queue, uint32_t kind) {
    if (!recording.id) return;
    std::lock_guard lock(mutex_);
    Emit(&recording, 0, Action::kSubmit, queue, kind);
  }
  // Bound storage between reports, mark gaps explicitly, and leave disk I/O to the existing writer.
  Window Drain(std::vector<Event>& events) {
    std::lock_guard lock(mutex_);
    events.clear();
    events.swap(events_);
    Window window{stamp_, ++window_, events.size(), barriers_, transfers_, 0x3156554d, dropped_};
    barriers_ = transfers_ = dropped_ = 0;
    return window;
  }
  void Create(uint64_t resource, uint64_t bytes, uint64_t address = 0, bool sparse = false, bool trace = false,
              uint32_t initial_state = 0) {
    std::lock_guard lock(mutex_);
    buffers_[resource] = {++serial_, bytes, address, sparse, trace};
    if (trace && sparse) Emit(nullptr, serial_, Action::kCreate, bytes, initial_state);
  }
  void Destroy(uint64_t resource) {
    std::lock_guard lock(mutex_);
    if (const uint64_t gen = Sparse(resource); gen && buffers_.at(resource).trace)
      Emit(nullptr, gen, Action::kDestroy, 0, 0);
    buffers_.erase(resource);
  }
  void Bind(uint64_t view, uint64_t resource, uint32_t format, uint64_t offset, uint64_t raw_size) {
    std::lock_guard lock(mutex_);
    const auto it = buffers_.find(resource);
    const Buffer buffer = it == buffers_.end() ? Buffer{} : it->second;
    views_[view] = {view,         resource, buffer.generation, offset,       raw_size,
                    buffer.bytes, format,   buffer.address,    buffer.sparse};
  }
  void Unbind(uint64_t view) {
    std::lock_guard lock(mutex_);
    views_.erase(view);
  }
  void Read(const Handles& handles, Snapshot& out, Recording* recording = nullptr, Trace* trace = nullptr) {
    std::lock_guard lock(mutex_);
    if (recording && trace) {
      const uint64_t now = Stamp(recording);
      if (&out == &trace->draw) {
        trace->recording = recording->id;
        trace->draw_stamp = now;
      } else if (trace->recording == recording->id) trace->replay_stamp = now;
    }
    for (size_t i = 0; i < handles.size(); ++i) {
      const auto it = views_.find(handles[i]);
      out[i] = it == views_.end() ? View{handles[i]} : it->second;
    }
  }
  void ReadWind(const Wind::Slots& handles, Wind::Views& out) const {
    std::lock_guard lock(mutex_);
    for (size_t i = 0; i < handles.size(); ++i) {
      const auto it = views_.find(handles[i]);
      out[i] = it == views_.end() ? View{handles[i]} : it->second;
    }
  }
  bool PalmAtReplay(const Wind& wind, uint32_t element) const {
    if (element >= kCount || !wind.view || wind.view % 256) return false;
    constexpr uint64_t raw[] = {(144ull << 32) | 6, 2211840, (4ull << 32) | 372433};
    constexpr uint64_t bytes[] = {864, 8847360, 1489732};
    std::lock_guard lock(mutex_);
    for (uint32_t s = 0; s < Wind::streams; ++s) {
      const uint32_t i = s * kCount + element;
      const auto& v = wind.replay[i];
      if (!wind.tables[s] || !v.generation || !v.handle || wind.draw[i] != v || v.offset || !Live(v) ||
          v.format != uint32_t(s == 1 ? DXGI_FORMAT_R32_TYPELESS : DXGI_FORMAT_UNKNOWN) || v.capacity != bytes[s] ||
          v.raw_size != raw[s])
        return false;
      const auto it = views_.find(v.handle);
      if (it == views_.end() || it->second != v) return false;
    }
    return true;
  }
  void Submit(Trace& t) const {
    std::lock_guard lock(mutex_);
    if (t.wind) {
      for (size_t i = 0; i < t.wind->replay.size(); ++i) {
        const View& v = t.wind->replay[i];
        const auto it = views_.find(v.handle);
        t.wind->bound_at_submit[i] = v.generation && it != views_.end() && it->second == v && Live(v);
      }
      return;
    }
    for (size_t i = 0; i < t.replay.size(); ++i) t.live_at_submit[i] = Live(t.replay[i]);
  }
  std::string Describe(const Trace& t, uint32_t element, const survey::VertexRange& v, uint32_t floats) const {
    if (element >= kCount) return "invalid element";
    // Calibrate from the GPU's position GetDimensions, without querying the UV SRV.
    // A byte-based backend reports 4 * floats. Reject a disagreement below.
    const View& pos = t.replay[element];
    const bool typed_counts = floats && pos.raw_size == floats && pos.Elements(DXGI_FORMAT_R32_FLOAT, true) == floats;
    const auto describe = [&](size_t i, uint32_t format, uint32_t stride) {
      const View& view = t.replay[i];
      const auto n = view.Elements(format, typed_counts);
      bool live;
      {
        std::lock_guard lock(mutex_);
        live = Live(view);
      }
      std::string text = view.Describe();
      if (view != t.draw[i]) text += " changed from " + t.draw[i].Describe();
      text += " live " + std::to_string(t.live_at_submit[i]) + "/" + std::to_string(live);
      text += " vertices " + std::to_string(n / stride);
      if (!n) text += " unknown";
      else if (v.end > n / stride) text += " short";
      if (stride == 3 && n != floats) text += " GPU size mismatch";
      return text;
    };
    return "tile [" + std::to_string(v.first_end ? ~v.inverted_first : 0) + "," + std::to_string(v.first_end) +
           ") hash " + std::to_string(v.first_hash) + " end " + std::to_string(v.end) + " GPU floats " +
           std::to_string(floats) + " pos " + describe(element, DXGI_FORMAT_R32_FLOAT, 3) + " uv " +
           (t.uv_sets ? describe(element + kCount, DXGI_FORMAT_R16G16_FLOAT, t.uv_sets) : "unknown layout or unbound") +
           (t.recording ? " shader " + ShaderId(t.mesh_digest) + " trace " + std::to_string(t.recording) + "/" +
                              std::to_string(t.draw_stamp) + "/" + std::to_string(t.replay_stamp)
                        : "");
  }

 private:
  struct Buffer {
    uint64_t generation = 0, bytes = 0, address = 0;
    bool sparse = false, trace = false;
  };
  uint64_t Sparse(uint64_t resource) const {
    const auto it = buffers_.find(resource);
    return it != buffers_.end() && it->second.sparse ? it->second.generation : 0;
  }
  uint64_t Stamp(Recording* recording) {
    ++stamp_;
    if (recording && !recording->id) recording->id = stamp_;
    return stamp_;
  }
  void Emit(Recording* recording, uint64_t generation, Action action, uint64_t a, uint64_t b, uint32_t detail = 0) {
    const uint64_t stamp = Stamp(recording);
    if (events_.size() < 262144)
      events_.push_back({stamp, recording ? recording->id : 0, generation, a, b, action, detail});
    else ++dropped_;
  }
  std::vector<Event> events_;
  uint64_t stamp_ = 0, window_ = 0, barriers_ = 0, transfers_ = 0;
  uint32_t dropped_ = 0;

  bool Live(const View& view) const {
    const auto it = buffers_.find(view.resource);
    return it != buffers_.end() && it->second.generation == view.generation;
  }
  mutable std::mutex mutex_;
  uint64_t serial_ = 0;
  std::unordered_map<uint64_t, Buffer> buffers_;
  std::unordered_map<uint64_t, View> views_;
};

}  // namespace ff7rt::mesh_views
