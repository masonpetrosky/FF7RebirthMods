// What the capture manager's source files share (capture_manager.cpp, capture_environment.cpp, capture_draws.cpp,
// capture_scene.cpp): small helpers and constants. Not for other files.
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "capture_manager.hpp"
#include "survey.hpp"

namespace ff7rt::capture::internal {

inline int Index(PassKind kind) { return static_cast<int>(kind); }
inline constexpr int kC = static_cast<int>(PassKind::kCulling), kL = static_cast<int>(PassKind::kLod),
                     kM = static_cast<int>(PassKind::kMeshlet), kB = static_cast<int>(PassKind::kBase),
                     kS = static_cast<int>(PassKind::kShadowMesh);

// The arrays each chain kind copies (bit a; 0 = the control points, taken from the culling pass only).
inline uint32_t CopyMask(PassKind kind) {
  switch (kind) {
    case PassKind::kCulling: return 0b1111;  // control points, primitive infos, mesh infos, resident mips
    case PassKind::kLod: return 0b110;       // LOD groups, hierarchy nodes
    case PassKind::kMeshlet: return 0b110;   // cull data, group indices
    default: return 0;
  }
}
inline constexpr uint32_t kMipsMask = 0b1000;

inline D3D12_RESOURCE_STATES Native(ListWork::State s) {
  switch (s) {
    case ListWork::State::kUav: return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    case ListWork::State::kRead: return D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    case ListWork::State::kReadPixel:
      return D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    case ListWork::State::kCopySource: return D3D12_RESOURCE_STATE_COPY_SOURCE;
    case ListWork::State::kCopyDest: return D3D12_RESOURCE_STATE_COPY_DEST;
    default: return D3D12_RESOURCE_STATE_COMMON;
  }
}

inline std::string Hex(uint64_t v) {
  char text[24];
  snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(v));
  return text;
}

inline uint32_t Bits(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return u;
}

inline float Float(uint32_t u) {
  float f;
  memcpy(&f, &u, 4);
  return f;
}

inline constexpr uint32_t kRequestRegion = survey::kMaxRequests * survey::kRequestBytes;
inline constexpr uint32_t kTableHalf = 1u << 20;  // a scene's BLAS address tables: one region of scene_tables_
inline constexpr uint32_t kHeapSlots = 64;

// Adds the time from its making to its end to a total, in nanoseconds.
struct CpuTimer {
  explicit CpuTimer(uint64_t* total) : total(total) {}
  ~CpuTimer() {
    *total += static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count());
  }
  uint64_t* total;
  std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
};

}  // namespace ff7rt::capture::internal
