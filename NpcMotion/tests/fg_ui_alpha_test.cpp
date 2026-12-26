// The HDR UI pass on a D3D12 command list, without the game or Streamline. Exercise both list lookups,
// the four textures in rotation, a resize, and the no-dispatch path after a list is destroyed.
// SPDX-License-Identifier: MIT

#include "fg_ui_alpha.hpp"

#include <cstdio>
#include <thread>
#include <vector>

#include "command_lists.hpp"
#include "rr_harness.hpp"

namespace {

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

}  // namespace

int main() {
  Gpu g;
  if (!g.Create()) return 2;
  UiAlphaPass pass;
  pass.begin_dispatch = Begin;
  pass.end_dispatch = End;
  // A full frame as the game draws it, then partial groups of 8x8 and padding at the end of each row.
  CheckImage(g, pass, 3840, 2160, DXGI_FORMAT_B8G8R8A8_UNORM, 5);
  CheckImage(g, pass, 1283, 723, DXGI_FORMAT_R8G8B8A8_UNORM, 6);
  g.Messages();
  std::printf("%d completed, %d skipped, %d failures, %d D3D12 errors\n", restored, skipped, errors, g.errors);
  return errors || g.errors ? 1 : 0;
}
