// SPDX-License-Identifier: MIT

#include "screen_probes.hpp"

#include <algorithm>

#include "compute.hpp"
#include "kScreenAdapt4.h"
#include "kScreenAdapt8.h"
#include "kScreenFilter.h"
#include "kScreenHarmonics.h"
#include "kScreenIntegrate.h"
#include "kScreenIntegrateAccumulate.h"
#include "kScreenIntegrateAlong.h"
#include "kScreenPlace.h"
#include "kScreenRemember.h"
#include "kScreenTrace.h"
#include "kScreenTrace2.h"
#include "kScreenTrace2Parts.h"
#include "kScreenTraceParts.h"
#include "probes.hpp"

namespace ff7rt::screen_probes {
namespace {

// screen_probes.hlsl's layout: per probe slot (kMaxProbes uniform, as many adaptive) its record, its rays (64 float4),
// its harmonics as traced and as filtered; the adaptive count (16 bytes); the 8 x 8 and 4 x 4 cell maps (4K's cells).
constexpr uint64_t kSlots = 2 * uint64_t{kMaxProbes}, kRays = 64, kHarmonicsBytes = 64;  // halves
// ... then the last frame's view (128 bytes) and the two histories, 16 bytes a pixel of the view rect.
constexpr uint64_t kMap8At = kSlots * (kRecordBytes + kRays * 16 + 2 * kHarmonicsBytes) + 16;
constexpr uint64_t kMap4At = kMap8At + (3840 / 8) * (2160 / 8) * 4;
constexpr uint64_t kPrevAt = kMap4At + (3840 / 4) * (2160 / 4) * 4;
constexpr uint64_t kHistoryAt = kPrevAt + 128;
uint64_t g_max_pixels = 0;

ID3D12PipelineState* g_place = nullptr;
ID3D12PipelineState* g_adapt[2] = {};
ID3D12PipelineState* g_trace[2] = {};
ID3D12PipelineState* g_trace_parts[2] = {};  // tests only (Settings::trace_skip), made at their first use
ID3D12PipelineState* g_integrate_along = nullptr;  // tests only (Settings::along_reflection), likewise
ID3D12PipelineState* g_harmonics = nullptr;
ID3D12PipelineState* g_filter = nullptr;
ID3D12PipelineState* g_integrate = nullptr;
ID3D12PipelineState* g_integrate_accumulate = nullptr;
ID3D12PipelineState* g_remember = nullptr;
ID3D12Resource* g_buffer = nullptr;

}  // namespace

bool Initialize(ID3D12Device* device, uint32_t max_width, uint32_t max_height, std::string* error) {
  Shutdown();
  ID3D12RootSignature* root = probes::RootSignature();
  if (root == nullptr) {
    *error = "the probes are not made";
    return false;
  }
  if (max_width == 0 || max_height == 0 || max_width > 3840 || max_height > 2160) {
    *error = "a view rect of " + std::to_string(max_width) + " x " + std::to_string(max_height) + " (at most 3840 x 2160)";
    return false;
  }
  g_max_pixels = uint64_t{max_width} * max_height;
  struct Made {
    ID3D12PipelineState** pso;
    const void* code;
    size_t size;
    const char* name;
  };
  const Made made[] = {
      {&g_place, kScreenPlace, sizeof(kScreenPlace), "the screen probes' placing"},
      {&g_adapt[0], kScreenAdapt8, sizeof(kScreenAdapt8), "the screen probes' adaptive placing (8 x 8)"},
      {&g_adapt[1], kScreenAdapt4, sizeof(kScreenAdapt4), "the screen probes' adaptive placing (4 x 4)"},
      {&g_trace[0], kScreenTrace, sizeof(kScreenTrace), "the screen probes' rays"},
      {&g_trace[1], kScreenTrace2, sizeof(kScreenTrace2), "the screen probes' rays, two hits traced"},
      {&g_harmonics, kScreenHarmonics, sizeof(kScreenHarmonics), "the screen probes' harmonics"},
      {&g_filter, kScreenFilter, sizeof(kScreenFilter), "the screen probes' filter"},
      {&g_integrate, kScreenIntegrate, sizeof(kScreenIntegrate), "the screen probes' light"},
      {&g_integrate_accumulate, kScreenIntegrateAccumulate, sizeof(kScreenIntegrateAccumulate),
       "the screen probes' light (tests' form)"},
      {&g_remember, kScreenRemember, sizeof(kScreenRemember), "the screen probes' view kept"},
  };
  for (const Made& m : made) {
    *m.pso = compute::MakePipeline(device, root, m.code, m.size, m.name, error);
    if (*m.pso == nullptr) {
      Shutdown();
      return false;
    }
  }
  g_buffer = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, kHistoryAt + 2 * g_max_pixels * 16,
                                 D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
  if (g_buffer == nullptr) {
    *error = "the screen probes' buffer";
    Shutdown();
    return false;
  }
  return true;
}

void Shutdown() {
  for (ID3D12PipelineState** p : {&g_place, &g_adapt[0], &g_adapt[1], &g_trace[0], &g_trace[1], &g_trace_parts[0],
                                  &g_trace_parts[1], &g_integrate_along, &g_harmonics, &g_filter, &g_integrate,
                                  &g_integrate_accumulate, &g_remember}) {
    compute::Release(*p);
    *p = nullptr;
  }
  compute::Release(g_buffer);
  g_buffer = nullptr;
}

ID3D12Resource* Buffer() { return g_buffer; }

Layout BufferLayout() { return {kMap8At, kMap4At, kPrevAt, kHistoryAt}; }

void Record(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, const Settings& settings,
            D3D12_GPU_VIRTUAL_ADDRESS out, ID3D12QueryHeap* stamps) {
  if (g_buffer == nullptr || in.width == 0 || in.height == 0 || in.width > 3840 || in.height > 2160 ||
      uint64_t{in.width} * in.height > g_max_pixels)
    return;
  uint32_t stamp = 0;
  const auto mark = [&]() {
    if (stamps != nullptr) list->EndQuery(stamps, D3D12_QUERY_TYPE_TIMESTAMP, stamp++);
  };
  mark();
  const uint32_t gx = (in.width + kTile - 1) / kTile, gy = (in.height + kTile - 1) / kTile;
  const uint32_t uniform = gx * gy, slots = uniform + std::min(kMaxProbes, 2 * uniform);  // AdaptiveLimit()
  const D3D12_GPU_VIRTUAL_ADDRESS screen = g_buffer->GetGPUVirtualAddress();
  gi::LightInputs k = in;  // screen_probes.hlsl's settings in samples_pitch
  k.samples_pitch = std::min(0xFFFFu, static_cast<uint32_t>(settings.plane_share * 10000 + 0.5f)) |
                    (settings.filter ? 0u : 0x10000u) | (settings.adaptive ? 0u : 0x20000u) |
                    (settings.temporal ? 0u : 0x40000u) | (settings.fixed_placing ? 0x80000u : 0u) |
                    (settings.fixed_rays ? 0x100000u : 0u) | (settings.rays <= 32 ? 0x200000u : 0u) |
                    (settings.fresh ? 0x400000u : 0u) | ((settings.outlier_cap & 3u) << 23) |
                    (settings.filter_adaptive ? 0u : 0x2000000u) |
                    (settings.trace_skip >= 0 ? static_cast<uint32_t>(settings.trace_skip & 15) << 28 : 0u) |
                    ((settings.hit_lookup & 3u) << 26);
  // Tests: the rays' work with parts skipped, its pipelines made at their first use.
  const uint32_t hits = settings.hits >= 2 ? 1 : 0;
  ID3D12PipelineState* trace = g_trace[hits];
  if (settings.trace_skip >= 0) {
    if (g_trace_parts[hits] == nullptr) {
      ID3D12Device* device = nullptr;
      std::string error;
      if (SUCCEEDED(list->GetDevice(IID_PPV_ARGS(&device)))) {
        g_trace_parts[hits] =
            hits == 1 ? compute::MakePipeline(device, probes::RootSignature(), kScreenTrace2Parts,
                                              sizeof(kScreenTrace2Parts), "the screen probes' rays in parts", &error)
                      : compute::MakePipeline(device, probes::RootSignature(), kScreenTraceParts,
                                              sizeof(kScreenTraceParts), "the screen probes' rays in parts", &error);
        device->Release();
      }
    }
    if (g_trace_parts[hits] != nullptr) trace = g_trace_parts[hits];
  }
  probes::RecordWithProbes(list, k, g_place, 0, screen, (gx + 7) / 8, (gy + 7) / 8);
  compute::UavBarrier(list);
  mark();
  for (uint32_t level = 0; level < 2; ++level) {  // 8 x 8 cells, then 4 x 4
    const uint32_t cell = level == 0 ? 8 : 4;
    const uint32_t cx = (in.width + cell - 1) / cell, cy = (in.height + cell - 1) / cell;
    probes::RecordWithProbes(list, k, g_adapt[level], 0, screen, (cx + 7) / 8, (cy + 7) / 8);
    compute::UavBarrier(list);
    mark();
  }
  probes::RecordWithProbes(list, k, trace, 0, screen, slots, 1);
  compute::UavBarrier(list);
  mark();
  probes::RecordWithProbes(list, k, g_harmonics, 0, screen, slots, 1);
  compute::UavBarrier(list);
  mark();
  probes::RecordWithProbes(list, k, g_filter, 0, screen, (slots + 63) / 64, 1);
  compute::UavBarrier(list);
  mark();
  ID3D12PipelineState* integrate = out != 0 ? g_integrate_accumulate : g_integrate;
  if (settings.along_reflection && out != 0) {
    if (g_integrate_along == nullptr) {
      ID3D12Device* device = nullptr;
      std::string error;
      if (SUCCEEDED(list->GetDevice(IID_PPV_ARGS(&device)))) {
        g_integrate_along = compute::MakePipeline(device, probes::RootSignature(), kScreenIntegrateAlong,
                                                  sizeof(kScreenIntegrateAlong),
                                                  "the screen probes' light along the reflection", &error);
        device->Release();
      }
    }
    if (g_integrate_along != nullptr) integrate = g_integrate_along;
  }
  probes::RecordWithProbes(list, k, integrate, out, screen,
                           (in.width + 7) / 8, (in.height + 7) / 8);
  compute::UavBarrier(list);
  mark();
  probes::RecordWithProbes(list, k, g_remember, 0, screen, 1, 1);
  compute::UavBarrier(list);
  mark();
}

}  // namespace ff7rt::screen_probes
