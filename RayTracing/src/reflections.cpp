// SPDX-License-Identifier: MIT

#include "reflections.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>

#include "compute.hpp"
#include "kReflectAccumulate.h"
#include "kReflectBegin.h"
#include "kReflectClassify.h"
#include "kReflectFilter.h"
#include "kReflectHold.h"
#include "kReflectList.h"
#include "kReflectRays.h"
#include "kReflectRemember.h"
#include "kReflectRr.h"
#include "kReflectRrChar.h"
#include "kReflectRrOut.h"
#include "kReflectShared.h"
#include "kReflectSharedChar.h"
#ifdef FF7RT_TEST_SHADERS
#include "kReflectFilterTests.h"
#include "kReflectRrOutTests.h"
#endif
#include "probes.hpp"

namespace ff7rt::reflections {
namespace {

// reflections.hlsl's layout: the list's count and the frame's verdict (16 bytes), the last view (128), the glossy
// parts' motion counts (MotionCounts, build 59), then a word (the list), 8 bytes (the frame's samples), two histories
// of 16 bytes, the hit distance and two glossy holds (build 58) a pixel of the view rect.
constexpr uint64_t kMotionAt = 16 + 128, kMotionBytes = sizeof(MotionCounts), kListAt = kMotionAt + kMotionBytes,
                   kBytesPerPixel = 4 + 8 + 2 * 16 + 4 + 2 * 4;
static_assert(kListAt == probes::kSpecListOffset && kBytesPerPixel - 12 == probes::kSpecHitOffset);
// ListRays's groups (64 threads a listed pixel each) in rows of kRayGroupsWide (a dispatch takes at most 65535 a side;
// 4K's pixels are 129,600 groups).
constexpr uint32_t kRayGroupsWide = 1024;
constexpr uint32_t kMaxDimW = 7680, kMaxDimH = 4320;
constexpr uint64_t kRetireTicks = 32;
constexpr uint64_t kHitRetireTicks = 48;  // extra headroom while DLSS-RR reads previous frame's SpecularHitDistance
struct Retired {
  ID3D12Resource* res;
  uint64_t tick;
};
std::mutex g_buffer_mutex;
uint64_t g_max_pixels = 0;
uint64_t g_tick = 0;
std::vector<Retired> g_retired_buffers;

ID3D12PipelineState* g_begin = nullptr;
ID3D12PipelineState* g_classify = nullptr;
ID3D12PipelineState* g_rays = nullptr;
ID3D12PipelineState* g_accumulate = nullptr;
ID3D12PipelineState* g_filter = nullptr;
ID3D12PipelineState* g_filter_tests = nullptr;
ID3D12PipelineState* g_remember = nullptr;
ID3D12PipelineState* g_rr = nullptr;
ID3D12PipelineState* g_rr_char = nullptr;
ID3D12PipelineState* g_shared = nullptr;
ID3D12PipelineState* g_list = nullptr;
ID3D12PipelineState* g_shared_char = nullptr;
ID3D12PipelineState* g_hold = nullptr;
ID3D12PipelineState* g_rr_out = nullptr;
ID3D12PipelineState* g_rr_out_tests = nullptr;
ID3D12Resource* g_buffer = nullptr;
// The motion counts' ring (MotionCounts, a slot a frame the characters' pass ran), mapped.
ID3D12Resource* g_motion_readback = nullptr;
const uint8_t* g_motion_mapped = nullptr;
std::atomic<uint64_t> g_motion_records{0};

bool IsDirectRr(const Settings& s) {
  return s.smooth_rate == 0 && s.rough_rate == 0 && s.rougher_rate == 0 && s.smooth_frames == 0 &&
         s.rough_frames == 0 && s.filter_target == 0;
}
// The output (the SSR texture's rows), and those made before it for a smaller texture, retired after GPU drain.
std::mutex g_output_mutex;
ID3D12Resource* g_output = nullptr;
uint64_t g_output_bytes = 0;
std::vector<Retired> g_old_outputs;
// The RR form's specular hit distance texture (R32_FLOAT) and those made before it for another size, retired after GPU
// + DLSS-RR drain, and the count of resolves that wrote it.
ID3D12Resource* g_hit = nullptr;
std::vector<Retired> g_old_hits;
std::atomic<uint64_t> g_hit_stamp{0};

void Drain(std::vector<Retired>& retired, uint64_t now, uint64_t delay) {
  size_t keep = 0;
  for (size_t i = 0; i < retired.size(); ++i) {
    if (now - retired[i].tick >= delay) compute::Release(retired[i].res);
    else retired[keep++] = retired[i];
  }
  retired.resize(keep);
}

bool FitsBuffer(const gi::LightInputs& in, ID3D12Resource* buf, uint64_t max_pixels) {
  return buf != nullptr && in.width != 0 && in.height != 0 && in.width <= kMaxDimW && in.height <= kMaxDimH &&
         uint64_t{in.width} * in.height <= max_pixels;
}

ID3D12Resource* SnapshotBuffer(uint64_t* max_pixels, uint64_t* tick = nullptr) {
  std::lock_guard lock(g_buffer_mutex);
  if (max_pixels != nullptr) *max_pixels = g_max_pixels;
  if (tick != nullptr) *tick = g_tick;
  return g_buffer;
}

// An output of at least `bytes` (made larger when a texture needs more).
ID3D12Resource* OutputOf(ID3D12Device* device, uint64_t bytes, uint64_t now) {
  std::lock_guard lock(g_output_mutex);
  Drain(g_old_outputs, now, kRetireTicks);
  if (g_output != nullptr && bytes <= g_output_bytes) return g_output;
  ID3D12Resource* made = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, bytes,
                                             D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
  if (made == nullptr) return nullptr;
  made->SetName(L"FF7RT reflections output");
  if (g_output != nullptr) g_old_outputs.push_back({g_output, now});
  g_output = made;
  g_output_bytes = bytes;
  return made;
}

// The inputs of the passes later in the frame (Accumulate, Remember): they read none of the game's descriptors, so
// SampleGI's tables are not bound (the game may have bound another heap by then).
gi::LightInputs ResolveInputs(const gi::LightInputs& in, const Settings& settings) {
  gi::LightInputs k = in;
  k.depth = k.gbuffer_a = k.gbuffer_b = k.b = {};
  k.samples_pitch = Pack(settings);
  return k;
}

void Barriers(ID3D12GraphicsCommandList* list, ID3D12Resource* a, D3D12_RESOURCE_STATES a_before,
              D3D12_RESOURCE_STATES a_after, ID3D12Resource* b, D3D12_RESOURCE_STATES b_before,
              D3D12_RESOURCE_STATES b_after) {
  D3D12_RESOURCE_BARRIER barriers[2] = {};
  UINT n = 0;
  const auto add = [&](ID3D12Resource* r, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    if (r == nullptr || before == after) return;
    D3D12_RESOURCE_BARRIER& t = barriers[n++];
    t.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    t.Transition.pResource = r;
    t.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    t.Transition.StateBefore = before;
    t.Transition.StateAfter = after;
  };
  add(a, a_before, a_after);
  add(b, b_before, b_after);
  if (n > 0) list->ResourceBarrier(n, barriers);
}

}  // namespace

uint32_t Pack(const Settings& s) {
  return (s.smooth_rate & 3u) | ((s.rough_rate & 3u) << 2) | ((s.rougher_rate & 3u) << 24) |
         (s.smooth_one_hit ? 0x10u : 0u) | (s.rough_one_hit ? 0x20u : 0u) | (s.rougher_one_hit ? 0x40u : 0u) |
         (std::min(s.smooth_frames, 255u) << 8) | (std::min(s.rough_frames, 255u) << 16) | (s.fresh ? 1u << 26 : 0u) |
         (s.characters ? 0x80u : 0u) | (s.sky_to_composite ? 1u << 27 : 0u) |
         (std::min(s.filter_target / 4, 7u) << 28) | (s.velocity ? 1u << 31 : 0u);
}

bool Initialize(ID3D12Device* device, uint32_t max_width, uint32_t max_height, std::string* error) {
  Shutdown();
  ID3D12RootSignature* root = probes::RootSignature();
  if (root == nullptr) {
    *error = "the probes are not made";
    return false;
  }
  if (max_width == 0 || max_height == 0 || max_width > kMaxDimW || max_height > kMaxDimH) {
    *error = "a view rect of " + std::to_string(max_width) + " x " + std::to_string(max_height) + " (at most " +
             std::to_string(kMaxDimW) + " x " + std::to_string(kMaxDimH) + ")";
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
      {&g_begin, kReflectBegin, sizeof(kReflectBegin), "our reflections' start"},
      {&g_classify, kReflectClassify, sizeof(kReflectClassify), "our reflections' history and list"},
      {&g_rays, kReflectRays, sizeof(kReflectRays), "our reflections' rays"},
      {&g_accumulate, kReflectAccumulate, sizeof(kReflectAccumulate), "our reflections' sums"},
      {&g_filter, kReflectFilter, sizeof(kReflectFilter), "our reflections' filter"},
#ifdef FF7RT_TEST_SHADERS
      {&g_filter_tests, kReflectFilterTests, sizeof(kReflectFilterTests), "our reflections' filter (tests' form)"},
      {&g_rr_out_tests, kReflectRrOutTests, sizeof(kReflectRrOutTests), "our RR reflections' output (tests' form)"},
#endif
      {&g_remember, kReflectRemember, sizeof(kReflectRemember), "our reflections' view kept"},
      {&g_rr, kReflectRr, sizeof(kReflectRr), "our RR reflections"},
      {&g_list, kReflectList, sizeof(kReflectList), "glossy reflection pixels"},
      {&g_shared, kReflectShared, sizeof(kReflectShared), "environment reflections by path tracing's sample"},
      {&g_shared_char, kReflectSharedChar, sizeof(kReflectSharedChar), "moving surfaces in character reflections"},
      {&g_rr_char, kReflectRrChar, sizeof(kReflectRrChar), "our RR reflections on characters"},
      {&g_hold, kReflectHold, sizeof(kReflectHold), "our reflections' hold on moving glossy parts"},
      {&g_rr_out, kReflectRrOut, sizeof(kReflectRrOut), "our RR reflections' output"},
  };
  for (const Made& m : made) {
    *m.pso = compute::MakePipeline(device, root, m.code, m.size, m.name, error);
    if (*m.pso == nullptr) {
      Shutdown();
      return false;
    }
  }
  g_buffer = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, kListAt + g_max_pixels * kBytesPerPixel,
                                 D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
  if (g_buffer == nullptr) {
    *error = "our reflections' buffer";
    Shutdown();
    return false;
  }
  g_buffer->SetName(L"FF7RT reflections");
  g_motion_readback = compute::MakeBuffer(device, D3D12_HEAP_TYPE_READBACK, kMotionBytes * kMotionSlots,
                                          D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
  void* mapped = nullptr;
  if (g_motion_readback == nullptr || FAILED(g_motion_readback->Map(0, nullptr, &mapped)) || mapped == nullptr) {
    *error = "our reflections' motion counts";
    Shutdown();
    return false;
  }
  g_motion_mapped = static_cast<const uint8_t*>(mapped);
  g_motion_records = 0;
  g_motion_readback->SetName(L"FF7RT reflections motion counts");
  return true;
}

bool EnsureSize(ID3D12Device* device, uint32_t width, uint32_t height, std::string* error) {
  std::lock_guard lock(g_buffer_mutex);
  if (g_begin == nullptr || device == nullptr || width == 0 || height == 0 || width > kMaxDimW || height > kMaxDimH) {
    if (error != nullptr)
      *error = "a view rect of " + std::to_string(width) + " x " + std::to_string(height) + " (at most " +
               std::to_string(kMaxDimW) + " x " + std::to_string(kMaxDimH) + ")";
    return false;
  }
  const uint64_t pixels = uint64_t{width} * height;
  if (g_buffer != nullptr && pixels <= g_max_pixels) return true;
  ID3D12Resource* made = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, kListAt + pixels * kBytesPerPixel,
                                             D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
  if (made == nullptr) {
    if (error != nullptr) *error = "our reflections' buffer resize failed";
    return false;
  }
  made->SetName(L"FF7RT reflections");
  if (g_buffer != nullptr) g_retired_buffers.push_back({g_buffer, g_tick});
  g_buffer = made;
  g_max_pixels = pixels;
  Drain(g_retired_buffers, g_tick, kRetireTicks);
  return true;
}

void Tick() {
  uint64_t now = 0;
  {
    std::lock_guard lock(g_buffer_mutex);
    now = ++g_tick;
    if (!g_retired_buffers.empty()) Drain(g_retired_buffers, now, kRetireTicks);
  }
  {
    std::lock_guard lock(g_output_mutex);
    if (!g_old_outputs.empty()) Drain(g_old_outputs, now, kRetireTicks);
    if (!g_old_hits.empty()) Drain(g_old_hits, now, kHitRetireTicks);
  }
}

void Shutdown() {
  for (ID3D12PipelineState** p :
       {&g_begin, &g_classify, &g_rays, &g_accumulate, &g_filter, &g_filter_tests, &g_remember, &g_rr, &g_rr_char,
        &g_shared, &g_list, &g_shared_char, &g_hold, &g_rr_out, &g_rr_out_tests}) {
    compute::Release(*p);
    *p = nullptr;
  }
  {
    std::lock_guard lock(g_buffer_mutex);
    compute::Release(g_buffer);
    g_buffer = nullptr;
    g_max_pixels = 0;
    g_tick = 0;
    for (const Retired& r : g_retired_buffers) compute::Release(r.res);
    g_retired_buffers.clear();
  }
  if (g_motion_readback != nullptr && g_motion_mapped != nullptr) {
    const D3D12_RANGE none = {0, 0};
    g_motion_readback->Unmap(0, &none);
  }
  g_motion_mapped = nullptr;
  compute::Release(g_motion_readback);
  g_motion_readback = nullptr;
  std::lock_guard lock(g_output_mutex);
  compute::Release(g_output);
  g_output = nullptr;
  g_output_bytes = 0;
  for (const Retired& r : g_old_outputs) compute::Release(r.res);
  g_old_outputs.clear();
  compute::Release(g_hit);
  g_hit = nullptr;
  for (const Retired& r : g_old_hits) compute::Release(r.res);
  g_old_hits.clear();
}

ID3D12Resource* Buffer() {
  std::lock_guard lock(g_buffer_mutex);
  return g_buffer;
}

bool ReadMotion(MotionCounts* out, bool newest) {
  const uint64_t records = g_motion_records.load();
  if (g_motion_mapped == nullptr || records < (newest ? 1 : kMotionSlots)) return false;
  const uint64_t slot = (newest ? records - 1 : records) % kMotionSlots;  // else the oldest
  memcpy(out, g_motion_mapped + slot * kMotionBytes, kMotionBytes);
  if ((out->frame & 0x10000u) == 0) return false;  // Begin's mark: no count in it
  out->frame &= 0xFFFFu;
  return true;
}

std::string DescribeMotion(const MotionCounts& m) {
  uint64_t n = 0;
  for (uint32_t c : m.bins) n += c;
  const uint64_t pixels = n + m.unkept;
  // The upper edge of the bin holding the share q of the pixels (the last bin's lower edge and "+").
  auto at = [&](double q) {
    uint64_t sum = 0;
    for (uint32_t b = 0; b < kMotionBins; ++b) {
      sum += m.bins[b];
      if (n > 0 && sum >= q * n) {
        char s[16];
        if (b + 1 == kMotionBins) snprintf(s, sizeof(s), "%.2f+", b * kMotionBinPixels);
        else snprintf(s, sizeof(s), "%.2f", (b + 1) * kMotionBinPixels);
        return std::string(s);
      }
    }
    return std::string("-");
  };
  uint64_t from_still = 0, from_moving = 0;  // from 1.5 and from 3 render pixels (build 59's thresholds)
  for (uint32_t b = 0; b < kMotionBins; ++b) {
    if (b * kMotionBinPixels >= 1.5f) from_still += m.bins[b];
    if (b * kMotionBinPixels >= 3.0f) from_moving += m.bins[b];
  }
  const double share = pixels > 0 ? 1.0 / pixels : 0;
  // The hold's light this frame (LightSums' line sums 64 of them): its pixels' traced light and the means kept.
  uint64_t lit = 0, traced = 0;
  for (uint32_t b = 0; b < kLightBins; ++b) {
    lit += m.traced[b].pixels;
    traced += m.traced[b].light;
  }
  const double per_lit = lit > 0 ? 1.0 / 1024.0 / static_cast<double>(lit) : 0;
  char line[480];
  snprintf(
      line, sizeof(line),
      "Glossy motion, frame %u: %llu pixels (%u without the last view); own motion p10 %s, p50 %s, p90 %s, p99 %s, "
      "max %s px; %.1f%% from 1.5 px, %.1f%% from 3; held form %.3f on average, %.1f%% at 0.5 or more; light of %llu: "
      "traced %.5f, kept %.5f.",
      m.frame, static_cast<unsigned long long>(pixels), m.unkept, at(0.1).c_str(), at(0.5).c_str(), at(0.9).c_str(),
      at(0.99).c_str(), at(1.0).c_str(), 100.0 * from_still / std::max<uint64_t>(n, 1),
      100.0 * from_moving / std::max<uint64_t>(n, 1), m.held_sum / 256.0 * share, 100.0 * m.held * share,
      static_cast<unsigned long long>(lit), static_cast<double>(traced) * per_lit,
      static_cast<double>(m.kept_light) * per_lit);
  return line;
}

void LightSums::Add(const MotionCounts& m) {
  for (uint32_t b = 0; b < kLightBins; ++b) {
    pixels[b] += m.traced[b].pixels;
    light[b] += m.traced[b].light;
  }
  kept += m.kept_light;
  change += m.kept_change;
  ++frames;
}

std::string LightSums::Describe() const {
  uint64_t n = 0, sum = 0;
  for (uint32_t b = 0; b < kLightBins; ++b) {
    n += pixels[b];
    sum += light[b];
  }
  if (n == 0 || frames == 0) return "Glossy light: no pixel held.";
  const double traced = static_cast<double>(sum) / 1024.0 / static_cast<double>(n);
  const double held = static_cast<double>(kept) / 1024.0 / static_cast<double>(n);
  char line[640];
  int at = snprintf(line, sizeof(line),
                    "Glossy light, %u frames, %.0f pixels a frame: traced %.5f, the means kept %.5f (%.3f of it), "
                    "their change a frame %.2f%%; the rays by their light against the mean kept, pixels / light:",
                    frames, static_cast<double>(n) / frames, traced, held, traced > 0 ? held / traced : 0.0,
                    kept > 0 ? 100.0 * static_cast<double>(change) / static_cast<double>(kept) : 0.0);
  static const char* const kNames[kLightBins] = {"none kept", "to 4x",    "to 16x", "to 64x",
                                                 "to 256x",   "to 1024x", "over"};
  for (uint32_t b = 0; b < kLightBins && at > 0 && at < static_cast<int>(sizeof(line)); ++b)
    at += snprintf(line + at, sizeof(line) - at, " %s %.3f%% / %.2f%%%s", kNames[b],
                   100.0 * static_cast<double>(pixels[b]) / static_cast<double>(n),
                   sum > 0 ? 100.0 * static_cast<double>(light[b]) / static_cast<double>(sum) : 0.0,
                   b + 1 < kLightBins ? "," : ".");
  return line;
}

ID3D12Resource* Output() {
  std::lock_guard lock(g_output_mutex);
  return g_output;
}

ID3D12Resource* HitDistance(uint64_t* stamp) {
  std::lock_guard lock(g_output_mutex);
  if (stamp != nullptr) *stamp = g_hit_stamp.load();
  return g_hit;
}

// The frame's motion counts (the characters' pass's or the hold's) into the ring: from UNORDERED_ACCESS, where the
// passes promoted the buffer, and back for the passes after.
void CopyMotion(ID3D12GraphicsCommandList* list, ID3D12Resource* buf) {
  if (g_motion_mapped == nullptr) return;
  compute::Transition(list, buf, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
  const uint64_t record = g_motion_records.fetch_add(1);
  list->CopyBufferRegion(g_motion_readback, (record % kMotionSlots) * kMotionBytes, buf, kMotionAt, kMotionBytes);
  compute::Transition(list, buf, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
}

void RecordRays(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, const Settings& settings) {
  uint64_t max_pixels = 0;
  ID3D12Resource* buf = SnapshotBuffer(&max_pixels);
  if (!FitsBuffer(in, buf, max_pixels)) return;
  gi::LightInputs k = in;
  k.samples_pitch = Pack(settings);
  k.out_pitch = settings.shared_sample && settings.shared_depth ? probes::kSharedDepth : 0;
  // reflections.hlsl's: the characters' rays (bits 0-3), their reach (4-6), the emissive (7), its cap (8-13, 63 none),
  // the glossy parts' form (14-15).
  k.rays = (std::min(settings.character_rays, 15u)) | ((std::min(settings.character_reach, 7u)) << 4) |
           (settings.emissive ? 0x80u : 0u) | (std::min(settings.emissive_k, 63u) << 8) |
           (std::min(settings.glossy_form, 3u) << 14);
  const D3D12_GPU_VIRTUAL_ADDRESS buffer = buf->GetGPUVirtualAddress();
  probes::RecordWithProbes(list, k, g_begin, 0, buffer, 1, 1);
  compute::UavBarrier(list);
  if (IsDirectRr(settings)) {
    const bool compact = settings.shared_sample && settings.compact;
    auto* pass = compact ? g_list : settings.shared_sample ? g_shared : g_rr;
    probes::RecordWithProbes(list, k, pass, 0, buffer, (in.width + 7) / 8, (in.height + 7) / 8);
    compute::UavBarrier(list);
    if (compact || settings.character_rays > 0 || settings.character_reach > 0) {
      const uint32_t groups = static_cast<uint32_t>((uint64_t{in.width} * in.height + 63) / 64);
      probes::RecordWithProbes(list, k, (settings.shared_sample || settings.held) ? g_shared_char : g_rr_char, 0,
                               buffer, std::min(groups, kRayGroupsWide),
                               (groups + kRayGroupsWide - 1) / kRayGroupsWide);
      compute::UavBarrier(list);
      if (!settings.held) CopyMotion(list, buf);
    }
    return;
  }
  probes::RecordWithProbes(list, k, g_classify, 0, buffer, (in.width + 7) / 8, (in.height + 7) / 8);
  compute::UavBarrier(list);
  const uint32_t groups = static_cast<uint32_t>((uint64_t{in.width} * in.height + 63) / 64);
  probes::RecordWithProbes(list, k, g_rays, 0, buffer, std::min(groups, kRayGroupsWide),
                           (groups + kRayGroupsWide - 1) / kRayGroupsWide);
  compute::UavBarrier(list);
}

void RecordResolveTests(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, const Settings& settings,
                        D3D12_GPU_VIRTUAL_ADDRESS out) {
  uint64_t max_pixels = 0;
  ID3D12Resource* buf = SnapshotBuffer(&max_pixels);
  if (!FitsBuffer(in, buf, max_pixels) || out == 0 || g_rr_out_tests == nullptr || g_filter_tests == nullptr) return;
  const gi::LightInputs k = ResolveInputs(in, settings);
  const D3D12_GPU_VIRTUAL_ADDRESS buffer = buf->GetGPUVirtualAddress();
  if (IsDirectRr(settings)) {
    probes::RecordWithProbes(list, k, g_rr_out_tests, out, buffer, (in.width + 7) / 8, (in.height + 7) / 8);
    compute::UavBarrier(list);
    probes::RecordWithProbes(list, k, g_remember, 0, buffer, 1, 1);  // the view, for the characters' own motion
    compute::UavBarrier(list);
    return;
  }
  probes::RecordWithProbes(list, k, g_accumulate, 0, buffer, (in.width + 7) / 8, (in.height + 7) / 8);
  compute::UavBarrier(list);
  probes::RecordWithProbes(list, k, g_filter_tests, out, buffer, (in.width + 7) / 8, (in.height + 7) / 8);
  compute::UavBarrier(list);
  probes::RecordWithProbes(list, k, g_remember, 0, buffer, 1, 1);
  compute::UavBarrier(list);
}

bool RecordResolve(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, const Settings& settings,
                   ID3D12Resource* ssr, D3D12_RESOURCE_STATES ssr_state, std::string* why) {
  uint64_t max_pixels = 0, now = 0;
  ID3D12Resource* buf = nullptr;
  {
    std::lock_guard lock(g_buffer_mutex);
    now = ++g_tick;
    if (!g_retired_buffers.empty()) Drain(g_retired_buffers, now, kRetireTicks);
    buf = g_buffer;
    max_pixels = g_max_pixels;
  }
  if (!FitsBuffer(in, buf, max_pixels)) {
    *why = buf == nullptr ? "not made" : "the view is larger than they were made for";
    return false;
  }
  if (ssr == nullptr) {
    *why = "no SSR texture";
    return false;
  }
  const D3D12_RESOURCE_DESC desc = ssr->GetDesc();
  if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.SampleDesc.Count != 1 ||
      desc.DepthOrArraySize != 1 ||
      (desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT && desc.Format != DXGI_FORMAT_R16G16B16A16_TYPELESS) ||
      desc.Width > 0xFFFF || desc.Height > 0xFFFF) {
    *why =
        "the SSR texture is not a single-sample 2D R16G16B16A16 texture (format " + std::to_string(desc.Format) + ")";
    return false;
  }
  const uint32_t width = static_cast<uint32_t>(desc.Width), height = desc.Height;
  const uint32_t pitch =
      (width * 8 + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
  ID3D12Device* device = nullptr;
  if (FAILED(list->GetDevice(IID_PPV_ARGS(&device)))) {
    *why = "no device";
    return false;
  }
  // The RR form's hit distance rows after the SSR's (512-byte aligned for the copy's placed footprint).
  const uint64_t hit_at = (uint64_t{pitch} * height + 511) & ~uint64_t{511};
  const uint32_t hit_pitch =
      (width * 4 + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
  ID3D12Resource* output =
      OutputOf(device, settings.hit_distance ? hit_at + uint64_t{hit_pitch} * height : uint64_t{pitch} * height, now);
  ID3D12Resource* hit = nullptr;
  if (settings.hit_distance) {
    std::lock_guard lock(g_output_mutex);
    Drain(g_old_hits, now, kHitRetireTicks);
    const D3D12_RESOURCE_DESC have = g_hit != nullptr ? g_hit->GetDesc() : D3D12_RESOURCE_DESC{};
    if (g_hit == nullptr || have.Width != width || have.Height != height) {
      D3D12_HEAP_PROPERTIES heap = {};
      heap.Type = D3D12_HEAP_TYPE_DEFAULT;
      D3D12_RESOURCE_DESC d = {};
      d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
      d.Width = width;
      d.Height = height;
      d.DepthOrArraySize = 1;
      d.MipLevels = 1;
      d.Format = DXGI_FORMAT_R32_FLOAT;
      d.SampleDesc.Count = 1;
      ID3D12Resource* made = nullptr;
      if (SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d,
                                                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
                                                    IID_PPV_ARGS(&made)))) {
        made->SetName(L"FF7RT specular hit distance");
        if (g_hit != nullptr) g_old_hits.push_back({g_hit, now});
        g_hit = made;
      }
    }
    // A failed resize must not copy the new footprint into an older, smaller texture.
    if (g_hit && g_hit->GetDesc().Width == width && g_hit->GetDesc().Height == height) hit = g_hit;
  }
  device->Release();
  if (output == nullptr) {
    *why = "the output buffer was not made";
    return false;
  }
  D3D12_TEXTURE_COPY_LOCATION texture = {};
  texture.pResource = ssr;
  texture.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  texture.SubresourceIndex = 0;
  D3D12_TEXTURE_COPY_LOCATION rows = {};
  rows.pResource = output;
  rows.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
  rows.PlacedFootprint.Offset = 0;
  rows.PlacedFootprint.Footprint = {desc.Format, width, height, 1, pitch};
  // The game's SSR into the output, so that every pixel ours does not cover keeps it.
  Barriers(list, ssr, ssr_state, D3D12_RESOURCE_STATE_COPY_SOURCE, output, D3D12_RESOURCE_STATE_COMMON,
           D3D12_RESOURCE_STATE_COPY_DEST);
  list->CopyTextureRegion(&rows, 0, 0, 0, &texture, nullptr);
  Barriers(list, output, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr,
           D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COMMON);
  gi::LightInputs k = ResolveInputs(in, settings);
  k.out_pitch = (pitch / 8) | (height << 16);   // the output's pixels a row and its rows (reflections.hlsl, Accumulate)
  k.rays = hit != nullptr ? hit_pitch / 4 : 0;  // the hit distance rows' pitch in floats (Filter; 0: none)
  const D3D12_GPU_VIRTUAL_ADDRESS buffer = buf->GetGPUVirtualAddress();
  if (IsDirectRr(settings)) {
    if (settings.held && settings.velocity) {
      // The path-traced form's glossy parts held by their own motion (ReflectHold), from the surface as the rays'
      // passes read it: the depth and G-buffers stay bound, with the motion vectors that motion is against (none
      // found: no hold); GlossyForm's bits as RecordRays'.
      gi::LightInputs h = in;
      h.b = {};
      h.samples_pitch = Pack(settings);
      h.rays = (std::min(settings.glossy_form, 3u) << 14) | ((settings.held_test & 3u) << 12) |
               ((settings.held_test & 4u) << 9) | ((settings.held_test & 8u) << 7);
      probes::RecordWithProbes(list, h, g_hold, 0, buffer, (in.width + 7) / 8, (in.height + 7) / 8);
      compute::UavBarrier(list);
      CopyMotion(list, buf);
    }
    // The surface as the rays' passes read it: a share of the game's own reflection by its roughness, and where it is.
    k.depth = in.depth;
    k.gbuffer_a = in.gbuffer_a;
    k.gbuffer_b = in.gbuffer_b;
    probes::RecordWithProbes(list, k, g_rr_out, output->GetGPUVirtualAddress(), buffer, (in.width + 7) / 8,
                             (in.height + 7) / 8);
    compute::UavBarrier(list);
    // The view kept (build 57): where the last frame saw a point, for the characters' own motion (OwnMotion).
    probes::RecordWithProbes(list, k, g_remember, 0, buffer, 1, 1);
    compute::UavBarrier(list);
  } else {
    probes::RecordWithProbes(list, k, g_accumulate, 0, buffer, (in.width + 7) / 8, (in.height + 7) / 8);
    compute::UavBarrier(list);
    probes::RecordWithProbes(list, k, g_filter, output->GetGPUVirtualAddress(), buffer, (in.width + 7) / 8,
                             (in.height + 7) / 8);
    compute::UavBarrier(list);
    probes::RecordWithProbes(list, k, g_remember, 0, buffer, 1, 1);
    compute::UavBarrier(list);
  }
  // Ours back into the texture, which is left as it was found.
  Barriers(list, output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE, ssr,
           D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
  list->CopyTextureRegion(&texture, 0, 0, 0, &rows, nullptr);
  // The RR form: the hit distance rows into their texture, left where DLSS reads its inputs.
  if (hit != nullptr) {
    D3D12_TEXTURE_COPY_LOCATION hit_texture = {};
    hit_texture.pResource = hit;
    hit_texture.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION hit_rows = {};
    hit_rows.pResource = output;
    hit_rows.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    hit_rows.PlacedFootprint.Offset = hit_at;
    hit_rows.PlacedFootprint.Footprint = {DXGI_FORMAT_R32_FLOAT, width, height, 1, hit_pitch};
    Barriers(list, hit, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
             D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COMMON);
    list->CopyTextureRegion(&hit_texture, 0, 0, 0, &hit_rows, nullptr);
    Barriers(list, hit, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
             D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COMMON);
    ++g_hit_stamp;
  }
  Barriers(list, ssr, D3D12_RESOURCE_STATE_COPY_DEST, ssr_state, output, D3D12_RESOURCE_STATE_COPY_SOURCE,
           D3D12_RESOURCE_STATE_COMMON);
  return true;
}

}  // namespace ff7rt::reflections
