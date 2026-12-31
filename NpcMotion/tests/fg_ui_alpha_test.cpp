// The HDR UI pass on a D3D12 command list, without the game or Streamline. Exercise both list lookups,
// the four textures in rotation, a resize, and the no-dispatch path after a list is destroyed.
// SPDX-License-Identifier: MIT

#include "fg_ui_alpha.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <thread>
#include <vector>

#include "command_lists.hpp"
#include "rr_harness.hpp"

namespace {

using Microsoft::WRL::ComPtr;
using npcmotion::dlss_fg::UiAlphaPass;
using rrtest::Gpu;
struct Bindings {
  ID3D12GraphicsCommandList* native_list;
};
npcmotion::CommandLists<Bindings> lists;
thread_local decltype(lists)::Key last_bind;
void* entered = nullptr;
int errors = 0, restored = 0, skipped = 0;

void Check(bool ok, const char* what) {
  if (ok) return;
  std::printf("FAIL: %s\n", what);
  ++errors;
}

void* Begin(void* list) {
  Check(!entered, "the last dispatch left its guard");
  entered = list;
  return lists.Acquire(list, last_bind);
}

void End(void* list, void* native) {
  Check(entered == list, "leave the guard for the list that entered it");
  entered = nullptr;
  if (native) {
    const auto read = lists.Find(native);
    Check(read.data && read.data->native_list == native, "restore only the live list used by the dispatch");
    ++restored;
  } else {
    ++skipped;
  }
}

// Query the reference count only for the test, with no GPU work outstanding.
ULONG References(ID3D12GraphicsCommandList* list) {
  list->AddRef();
  return list->Release();
}

void CheckImage(Gpu& g, UiAlphaPass& pass, UINT width, UINT height, DXGI_FORMAT format, unsigned frames) {
  auto* native = g.list.Get();
  Bindings data{native};
  int proxy = 0, wrapper = 0;
  last_bind = lists.Add(&proxy, native, &data);
  const auto input = rrtest::Texture(g.device.Get(), width, height, format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                     D3D12_RESOURCE_STATE_COPY_DEST, L"Test UI");
  constexpr auto target = D3D12_RESOURCE_STATE_RENDER_TARGET;
  constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  std::vector<uint32_t> pixels(size_t{width} * height);
  const ULONG refs = References(native);
  const int before = restored;
  auto previous = D3D12_RESOURCE_STATE_COPY_DEST;
  for (unsigned frame = 0; frame < frames; ++frame) {
    // Change every texel on each pass so a texture left over from a previous frame cannot pass.
    for (size_t i = 0; i < pixels.size(); ++i) pixels[i] = (static_cast<uint32_t>(i + 37 * frame) << 24) | 0x005ac301;
    const auto state = frame % 2 ? read : target;
    rrtest::Upload(g, input.Get(), pixels.data(), sizeof(uint32_t), previous, state);
    previous = state;
    const bool invert = frame % 3 != 1;
    void* cmd = frame % 2 ? static_cast<void*>(native) : &wrapper;
    auto* alpha = pass.Dispatch(cmd, input.Get(), format, state, width, height, invert);
    Check(alpha != nullptr && !entered, "the dispatched pass returned a texture and left the guard");
    if (!alpha) break;
    const auto result = rrtest::ReadBack<uint8_t>(g, alpha, read);
    Check(result.size() == pixels.size(), "the output has the requested dimensions");
    for (size_t i = 0; i < result.size() && i < pixels.size(); ++i) {
      const uint32_t a = pixels[i] >> 24;
      if (result[i] == (invert ? 255 - a : a)) continue;
      Check(false, "the R8 texture contains every expected opacity");
      break;
    }
    Check(References(native) == refs, "the temporary native list reference was released");
  }
  Check(restored == before + static_cast<int>(frames), "every successful dispatch requested restoration");
  // Keep a whole lap unsubmitted, including an output resize. No descriptor can be rewritten.
  for (uint32_t i = 0; i < npcmotion::dlss_fg::kUiAlphaRingSize; ++i)
    Check(pass.Dispatch(native, input.Get(), format, previous, width - (i % 2), height, 1) != nullptr,
          "reserve pending UI alpha slot");
  Check(!pass.Dispatch(native, input.Get(), format, previous, width, height, 1),
        "full UI alpha ring declines dispatch");
  g.Submit();
  pass.Presented();
  const int skipped_before = skipped;
  auto* held = lists.Acquire(&wrapper, last_bind);
  std::thread([&] { lists.Remove(&proxy, native); }).join();
  Check(held == native && References(native) == refs + 1, "the native reference outlives the registration");
  if (held) held->Release();
  const auto skip = [&] { return pass.Dispatch(&wrapper, input.Get(), format, previous, width, height, 1) == nullptr; };
  Check(skip(), "a removed list skips extraction");
  lists.Add(&proxy, native, &data);
  Check(skip(), "the old bind remains invalid after address reuse");
  Check(skipped == skipped_before + 2 && !entered && References(native) == refs, "both skips cleaned up");
  lists.Remove(&proxy, native);
  std::printf("%ux%u, %u frames, %zu opacity samples\n", width, height, frames, frames * pixels.size());
}

double Light(double code) {
  const double p = std::pow(code, 32.0 / 2523);
  return std::pow(std::max(p - 3424.0 / 4096, 0.0) / (2413.0 / 128 - 2392.0 / 128 * p), 16384.0 / 2610);
}

double Code(double light) {
  const double y = std::pow(light, 2610.0 / 16384);
  return std::pow((3424.0 / 4096 + 2413.0 / 128 * y) / (1 + 2392.0 / 128 * y), 2523.0 / 32);
}

// The opacity for DLSS-G's mix in HDR10 codes: against the same sum in doubles, and what it is for, the UI that DLSS-G
// takes out of the shown picture (shown - (1 - opacity) * scene) free of the scene.
void CheckHdrMix(Gpu& g, UiAlphaPass& pass) {
  constexpr UINT width = 1283, height = 723;
  auto* native = g.list.Get();
  Bindings data{native};
  int proxy = 0;
  last_bind = lists.Add(&proxy, native, &data);
  constexpr auto start = D3D12_RESOURCE_STATE_COPY_DEST;
  constexpr auto target = D3D12_RESOURCE_STATE_RENDER_TARGET;
  constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  const auto make = [&](DXGI_FORMAT format, const wchar_t* name) {
    return rrtest::Texture(g.device.Get(), width, height, format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, start, name);
  };
  const auto opacity = make(DXGI_FORMAT_B8G8R8A8_UNORM, L"Test opacity");
  const auto ui = make(DXGI_FORMAT_R10G10B10A2_UNORM, L"Test HDR UI");
  const auto scene = make(DXGI_FORMAT_R10G10B10A2_UNORM, L"Test scene");
  std::vector<uint32_t> a(size_t{width} * height), u(a.size()), s(a.size());
  uint32_t random = 1;
  const auto next = [&] { return (random = random * 1664525u + 1013904223u) >> 16; };
  for (size_t i = 0; i < a.size(); ++i) {
    a[i] = (i % 5 == 0 ? 255u : next() & 255u) << 24;  // (what the scene keeps; a fifth without any UI)
    const bool bare = i % 5 == 0;
    u[i] = bare ? 0u : (next() % 700) | (next() % 700) << 10 | (next() % 700) << 20;
    s[i] = i % 11 == 0 ? 0u : (next() % 800) | (next() % 800) << 10 | (next() % 800) << 20;
  }
  rrtest::Upload(g, opacity.Get(), a.data(), sizeof(uint32_t), start, target);
  rrtest::Upload(g, ui.Get(), u.data(), sizeof(uint32_t), start, target);
  rrtest::Upload(g, scene.Get(), s.data(), sizeof(uint32_t), start, read);
  auto* alpha = pass.Dispatch(native, opacity.Get(), DXGI_FORMAT_B8G8R8A8_UNORM, target, width, height, 1,
                              {ui.Get(), target}, {scene.Get(), read});
  Check(alpha != nullptr, "the HDR pass returned a texture");
  if (!alpha) return;
  const auto result = rrtest::ReadBack<uint8_t>(g, alpha, read);
  int off = 0, left = 0;
  for (size_t i = 0; i < a.size() && i < result.size(); ++i) {
    const double keep = (a[i] >> 24) / 255.0;
    double most = 0, code = 0, residue = 0;
    for (int c = 0; c < 3; ++c) {
      const double cu = (u[i] >> 10 * c & 1023) / 1023.0, cs = (s[i] >> 10 * c & 1023) / 1023.0;
      most = std::max(most, Code(Light(cu) + keep * Light(cs)) - cu);
      code = std::max(code, cs);
    }
    const double wanted = (keep == 1.0 && (u[i] & 0x3fffffff) == 0) || code < 2.0 / 1023
                              ? 1 - keep
                              : std::clamp(1 - most / code, 0.0, 1.0);
    if (std::abs(result[i] - 255 * wanted) > 1.6) ++off;
    if (code >= 2.0 / 1023) residue = most - (1 - result[i] / 255.0) * code;
    if (std::abs(residue) > 3.0 / 255) ++left;
  }
  Check(result.size() == a.size() && off == 0, "every HDR opacity is the one for the mix in codes");
  Check(left == 0, "the UI taken out of the shown picture holds none of the scene");
  std::printf("HDR mix: %zu opacities, %d off, %d with the scene left in the UI\n", result.size(), off, left);
  lists.Remove(&proxy, native);
}

// What the pass costs on the GPU at 4K, by the list's own clock: the game's opacity as it is, and for the HDR mix.
void Time(Gpu& g, UiAlphaPass& pass) {
  constexpr UINT width = 3840, height = 2160, turns = 16;
  auto* native = g.list.Get();
  Bindings data{native};
  int proxy = 0;
  last_bind = lists.Add(&proxy, native, &data);
  constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  ComPtr<ID3D12Resource> textures[3];
  const std::vector<uint32_t> pixels(size_t{width} * height, 0x40123456u);
  for (int i = 0; i < 3; ++i) {
    textures[i] = rrtest::Texture(
        g.device.Get(), width, height, i == 0 ? DXGI_FORMAT_B8G8R8A8_UNORM : DXGI_FORMAT_R10G10B10A2_UNORM,
        D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_DEST, L"Timed input");
    rrtest::Upload(g, textures[i].Get(), pixels.data(), sizeof(uint32_t), D3D12_RESOURCE_STATE_COPY_DEST, read);
  }
  D3D12_QUERY_HEAP_DESC desc = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2, 0};
  ComPtr<ID3D12QueryHeap> clock;
  UINT64 ticks = 0;
  if (FAILED(g.device->CreateQueryHeap(&desc, IID_PPV_ARGS(&clock))) || FAILED(g.queue->GetTimestampFrequency(&ticks)))
    return;
  const auto times = rrtest::Buffer(g.device.Get(), 16, D3D12_HEAP_TYPE_READBACK);
  for (const bool mix : {false, true}) {
    std::vector<double> ms;
    for (UINT turn = 0; turn < turns; ++turn) {
      native->EndQuery(clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0);
      pass.Dispatch(native, textures[0].Get(), DXGI_FORMAT_B8G8R8A8_UNORM, read, width, height, 1,
                    {mix ? textures[1].Get() : nullptr, read}, {mix ? textures[2].Get() : nullptr, read});
      native->EndQuery(clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1);
      native->ResolveQueryData(clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, times.Get(), 0);
      g.Submit();
      UINT64* at = nullptr;
      if (FAILED(times->Map(0, nullptr, reinterpret_cast<void**>(&at)))) return;
      ms.push_back(1000.0 * static_cast<double>(at[1] - at[0]) / static_cast<double>(ticks));
      times->Unmap(0, nullptr);
    }
    std::sort(ms.begin(), ms.end());
    std::printf("4K, %s: %.3f ms (median of %u)\n", mix ? "for the HDR mix" : "opacity as it is", ms[turns / 2], turns);
  }
  lists.Remove(&proxy, native);
}

}  // namespace

int main() {
  Gpu g;
  if (!g.Create()) return 2;
  using npcmotion::dlss_fg::SameUiDevice;
  Check(SameUiDevice(g.device.Get(), g.device.Get()) && !SameUiDevice(g.device.Get(), nullptr), "UI device identity");
  ComPtr<IDXGIFactory4> factory;
  ComPtr<IDXGIAdapter> warp;
  ComPtr<ID3D12Device> other;
  if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) &&
      SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))) &&
      SUCCEEDED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&other))) &&
      other.Get() != g.device.Get()) {
    Check(!SameUiDevice(g.device.Get(), other.Get()), "unrelated WARP texture device accepted");
    std::puts("Checked HDR device ownership against WARP");
  }
  UiAlphaPass pass;
  pass.begin_dispatch = Begin;
  pass.end_dispatch = End;
  // A full frame as the game draws it, then partial groups of 8x8 and padding at the end of each row.
  CheckImage(g, pass, 3840, 2160, DXGI_FORMAT_B8G8R8A8_UNORM, 5);
  CheckImage(g, pass, 1283, 723, DXGI_FORMAT_R8G8B8A8_UNORM, 6);
  CheckHdrMix(g, pass);
  Time(g, pass);
  g.Messages();
  std::printf("%d completed, %d skipped, %d failures, %d D3D12 errors\n", restored, skipped, errors, g.errors);
  return errors || g.errors ? 1 : 0;
}
