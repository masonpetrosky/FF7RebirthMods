// Opt-in mesh stream diagnostics. No ReShade handles are dereferenced or kept alive here.
// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <unordered_map>

#include "survey.hpp"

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

struct Trace {
  Snapshot draw{}, replay{};
  std::array<bool, 2 * kCount> live_at_submit{};
};

class Registry {
 public:
  void Create(uint64_t resource, uint64_t bytes, uint64_t address = 0, bool sparse = false) {
    std::lock_guard lock(mutex_);
    buffers_[resource] = {++serial_, bytes, address, sparse};
  }
  void Destroy(uint64_t resource) {
    std::lock_guard lock(mutex_);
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
  void Read(const Handles& handles, Snapshot& out) const {
    std::lock_guard lock(mutex_);
    for (size_t i = 0; i < handles.size(); ++i) {
      const auto it = views_.find(handles[i]);
      out[i] = it == views_.end() ? View{handles[i]} : it->second;
    }
  }
  void Submit(Trace& t) const {
    std::lock_guard lock(mutex_);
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
           describe(element + kCount, DXGI_FORMAT_R16G16_FLOAT, 1);
  }

 private:
  struct Buffer {
    uint64_t generation = 0, bytes = 0, address = 0;
    bool sparse = false;
  };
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
