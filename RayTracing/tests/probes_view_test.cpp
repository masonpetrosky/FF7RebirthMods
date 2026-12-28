// A saved scene from a camera of choice (tests/room_view.hlsl): the probes and the bounce cache settle round it as in
// play, then what lights each pixel's surface is summed over the frames after, a picture a part
// (tools/rdc/room_view.py puts them together). SPDX-License-Identifier: MIT

#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "kRoomView.h"
#include "probes_test.hpp"

namespace ff7rt::probes_test {

namespace {

void RunRoomView(Context& ctx, const std::string& view, size_t which) {
  using Microsoft::WRL::ComPtr;
  constexpr uint32_t kParts = 10, kWarm = 160;
  constexpr const char* kNames[kParts] = {"colour", "sun",   "lamps", "rest", "day",
                                          "bake",   "where", "glow",  "room", "self"};
  float at[3] = {}, yaw = 0, pitch = 0, across = 0;  // cm; degrees
  uint32_t width = 836, height = 470, frames = 256;
  if (std::sscanf(view.c_str(), "%f,%f,%f,%f,%f,%f,%u,%u,%u", &at[0], &at[1], &at[2], &yaw, &pitch, &across, &width,
                  &height, &frames) < 6 ||
      !(across > 1 && across < 170) || width == 0 || height == 0 || width > 3840 || height > 2160 || frames == 0) {
    ctx.check(false, "--view needs x,y,z,yaw,pitch,degrees across[,width,height[,frames]]");
    return;
  }
  ComPtr<ID3D12PipelineState> pass;
  pass.Attach(compute::MakePipeline(ctx.gpu.device, probes::RootSignature(), kRoomView, sizeof(kRoomView),
                                    "a scene's view", &ctx.error));
  // The camera's axes as the game has them: x ahead, y to the right, z up.
  constexpr float kDegree = 3.14159265f / 180;
  const float cy = std::cos(yaw * kDegree), sy = std::sin(yaw * kDegree), cp = std::cos(pitch * kDegree),
              sp = std::sin(pitch * kDegree), wide = std::tan(across * kDegree / 2),
              high = wide * static_cast<float>(height) / static_cast<float>(width);
  std::vector<float> start(16 + size_t{width} * height * kParts * 4, 0.0f);
  const float head[16] = {at[0],      at[1],     at[2], 0, cp * cy,         cp * sy,         sp,        0,
                          -sy * wide, cy * wide, 0,     0, -sp * cy * high, -sp * sy * high, cp * high, 0};
  std::copy(std::begin(head), std::end(head), start.begin());
  ComPtr<ID3D12Resource> first, out;
  first.Attach(ctx.gpu.Upload(start));
  out.Attach(ctx.gpu.Uav(start.size() * 4));
  if (!pass || !first || !out) {
    ctx.check(false, "a scene's view: " + ctx.error);
    return;
  }
  probes::SetBounceCache(true, true);
  for (uint32_t f = 0; f < kWarm + frames; ++f) {
    ctx.update(f < 16 ? ctx.every : ctx.game_schedule, 1, at);
    ctx.gpu.Run([&](ID3D12GraphicsCommandList* list) {
      if (f == 0 || f == kWarm) {
        compute::Transition(list, out.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        list->CopyBufferRegion(out.Get(), 0, first.Get(), 0, start.size() * 4);
        compute::Transition(list, out.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      }
      list->SetDescriptorHeaps(1, &ctx.scene.heap);
      gi::LightInputs in = ctx.in;
      in.frame = 100 + f;
      probes::RecordBegin(list);
      probes::RecordBounceCache(list, in, f == 0);
      in.out_pitch = width | height << 16;
      probes::RecordWithProbes(list, in, pass.Get(), 0, out->GetGPUVirtualAddress(), (width + 7) / 8, (height + 7) / 8);
      probes::RecordEnd(list);
      if (f + 1 == kWarm)
        compute::Transition(list, out.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    });
  }
  const std::vector<float> sums = ctx.gpu.ReadArray<float>(out.Get(), start.size());
  if (sums.size() != start.size()) {
    ctx.check(false, "a scene's view: readback");
    return;
  }
  size_t met = 0;
  std::vector<float> image(size_t{width} * height * 3);
  for (uint32_t part = 0; part < kParts; ++part) {
    for (size_t p = 0; p < size_t{width} * height; ++p) {
      const float* const of = &sums[16 + p * kParts * 4];
      const float hits = std::max(of[7], 1.0f);
      met += part == 0 && of[7] > 0;
      for (size_t c = 0; c < 3; ++c) image[p * 3 + c] = of[part * 4 + c] / hits;
      if (part == 9 && of[part * 4 + 3] > 0) image[p * 3] = -of[part * 4 + 3] / hits;  // (kSelf: a glowing back)
    }
    if (!ctx.images.empty())
      WritePfm(ctx.images + "_view" + std::to_string(which) + "_" + kNames[part] + ".pfm", width, height, image);
  }
  std::printf("The scene from %.0f %.0f %.0f, %.1f degrees round and %.1f up, %.1f across: %zu of %zu pixels on it\n",
              at[0], at[1], at[2], yaw, pitch, across, met, size_t{width} * height);
  ctx.check(met > size_t{width} * height / 2, "a scene's view: next to nothing in it");
}

}  // namespace

void RunRoomViews(Context& ctx, const std::vector<std::string>& views) {
  for (size_t i = 0; i < views.size(); ++i) RunRoomView(ctx, views[i], i);
}

}  // namespace ff7rt::probes_test
