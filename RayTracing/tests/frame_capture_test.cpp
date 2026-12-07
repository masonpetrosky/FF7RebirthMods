// Offline test of the native swapchain A/B frame capturer (src/frame_capture.hpp): sequence parser, toggle save and
// restore, D3D12 backbuffer readback with non-256-aligned row pitch for both R10G10B10A2_UNORM (HDR10 PQ) and
// R16G16B16A16_FLOAT (scRGB), overlay hiding, cancellation, and zero debug-layer / GPU-based validation errors.
// SPDX-License-Identifier: MIT

#include "frame_capture.hpp"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "gpu.hpp"

namespace fs = std::filesystem;

namespace {

ID3D12Resource* MakeTexture2D(ID3D12Device* dev, uint32_t w, uint32_t h, DXGI_FORMAT fmt) {
  D3D12_HEAP_PROPERTIES heap = {};
  heap.Type = D3D12_HEAP_TYPE_DEFAULT;
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  desc.Width = w;
  desc.Height = h;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  desc.Format = fmt;
  desc.SampleDesc.Count = 1;
  desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
  ID3D12Resource* tex = nullptr;
  if (FAILED(dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_PRESENT, nullptr,
                                          IID_PPV_ARGS(&tex))))
    return nullptr;
  return tex;
}

void UploadTexture2D(ff7rt::test::Gpu& gpu, ID3D12Resource* tex, const uint8_t* pixels, uint32_t w, uint32_t h) {
  const D3D12_RESOURCE_DESC desc = tex->GetDesc();
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp = {};
  UINT rows = 0;
  UINT64 row_bytes = 0, total = 0;
  gpu.device->GetCopyableFootprints(&desc, 0, 1, 0, &fp, &rows, &row_bytes, &total);
  std::vector<uint8_t> staged(static_cast<size_t>(total), 0);
  for (uint32_t y = 0; y < h; ++y)
    std::memcpy(staged.data() + y * fp.Footprint.RowPitch, pixels + y * row_bytes, static_cast<size_t>(row_bytes));
  ID3D12Resource* up = gpu.Upload(staged);
  gpu.Run([&](ID3D12GraphicsCommandList* list) {
    D3D12_RESOURCE_BARRIER b = {};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = tex;
    b.Transition.Subresource = 0;
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
    list->ResourceBarrier(1, &b);
    D3D12_TEXTURE_COPY_LOCATION dst = {};
    dst.pResource = tex;
    dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION src = {};
    src.pResource = up;
    src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    src.PlacedFootprint = fp;
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
    list->ResourceBarrier(1, &b);
  });
  up->Release();
  (void)w;
}

std::vector<uint8_t> MakePattern(uint32_t w, uint32_t h, uint32_t bpp, uint32_t seed) {
  std::vector<uint8_t> out(static_cast<size_t>(w) * h * bpp);
  for (uint32_t y = 0; y < h; ++y) {
    for (uint32_t x = 0; x < w; ++x) {
      const size_t o = (static_cast<size_t>(y) * w + x) * bpp;
      for (uint32_t c = 0; c < bpp; ++c) {
        out[o + c] = static_cast<uint8_t>((x * 13u + y * 29u + c * 7u + seed * 53u) & 0xFFu);
      }
    }
  }
  return out;
}

}  // namespace

int main(int argc, char** argv) {
  bool gbv = false;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--gbv") == 0) gbv = true;
  }

  ff7rt::test::Checks check;

  // 1. Sequence parser checks.
  {
    std::vector<ff7rt::frame_capture::Step> steps;
    std::string err;
    check(ff7rt::frame_capture::ParseSequence("", &steps, &err) && steps.size() == 1 && steps[0].name == "capture" &&
              steps[0].frames == 16,
          "empty spec yields default capture step");
    check(ff7rt::frame_capture::ParseSequence(
              "detail_on:4:2:detail=1,detail_view=0; detail_view:2:1:detail=1,detail_view=1; detail_off:3:0:detail=0",
              &steps, &err) &&
              steps.size() == 3 && steps[0].frames == 4 && steps[0].toggles.size() == 2 && steps[1].name == "detail_view" &&
              steps[1].frames == 2 && steps[2].name == "detail_off" && steps[2].settle == 0,
          "multi-step spec parses cleanly");
    check(!ff7rt::frame_capture::ParseSequence("../evil:4:0", &steps, &err), "rejects path traversal step name");
    check(!ff7rt::frame_capture::ParseSequence("dup:2:0; dup:2:0", &steps, &err), "rejects duplicate step names");
    check(!ff7rt::frame_capture::ParseSequence("bad:0:0", &steps, &err), "rejects zero frame count");
    check(!ff7rt::frame_capture::ParseSequence("bad:2:0:detail", &steps, &err), "rejects malformed toggle");
  }

  ff7rt::test::Gpu gpu;
  if (!gpu.Init(gbv)) {
    std::printf("D3D12 init failed\nFAIL\n");
    return 1;
  }

  const fs::path tmp = fs::temp_directory_path() / "ff7rt_frame_capture_test";
  std::error_code ec;
  fs::remove_all(tmp, ec);

  // 2. Full A/B capture with non-256-aligned R10G10B10A2_UNORM (137 x 53 -> row 548 bytes, pitch 768 bytes).
  {
    constexpr uint32_t kW = 137, kH = 53, kBpp = 4;
    ID3D12Resource* tex = MakeTexture2D(gpu.device, kW, kH, DXGI_FORMAT_R10G10B10A2_UNORM);
    check(tex != nullptr, "create R10G10B10A2_UNORM texture");

    std::map<std::string, int> toggles = {{"detail", 1}, {"detail_view", 0}};
    ff7rt::frame_capture::Callbacks cb;
    cb.get_toggle = [&](const std::string& name, int* out) {
      auto it = toggles.find(name);
      if (it == toggles.end()) return false;
      *out = it->second;
      return true;
    };
    cb.set_toggle = [&](const std::string& name, int val) {
      auto it = toggles.find(name);
      if (it == toggles.end()) return false;
      it->second = val;
      return true;
    };
    cb.log = [](bool, const std::string&) {};

    ff7rt::frame_capture::Recorder rec;
    std::string err;
    check(!rec.Start(tmp, "a:2:2:nonexistent=1", "test", cb, &err), "unknown toggle rejected before starting");

    const std::string spec = "step_a:4:3:detail=1,detail_view=0; step_b:2:2:detail=0,detail_view=1";
    check(rec.Start(tmp / "hdr10", spec, "testcommit", cb, &err), "start R10G10B10A2 capture: " + err);
    check(!rec.HideOverlay(), "overlay visible at start of 3-frame settle");

    std::vector<uint8_t> expected_a, expected_b;
    uint32_t a_count = 0, b_count = 0;
    for (int present = 0; present < 30 && rec.Active(); ++present) {
      const bool in_b = toggles["detail_view"] == 1;
      const uint32_t seed = static_cast<uint32_t>(present + 1);
      const std::vector<uint8_t> pat = MakePattern(kW, kH, kBpp, seed);
      UploadTexture2D(gpu, tex, pat.data(), kW, kH);

      // Expected recording frames:
      // step_a settle=3 -> presents 0,1,2 settle; presents 3,4,5,6 record step_a (4 frames).
      // step_b settle=2 -> presents 7,8 settle; presents 9,10 record step_b (2 frames).
      if (present >= 3 && present <= 6) {
        check(!in_b && toggles["detail"] == 1, "step_a toggles active during recording");
        check(rec.HideOverlay(), "overlay hidden during step_a recording");
        expected_a.insert(expected_a.end(), pat.begin(), pat.end());
        ++a_count;
      } else if (present >= 9 && present <= 10) {
        check(in_b && toggles["detail"] == 0, "step_b toggles active during recording");
        check(rec.HideOverlay(), "overlay hidden during step_b recording");
        expected_b.insert(expected_b.end(), pat.begin(), pat.end());
        ++b_count;
      }
      rec.AtPresent(gpu.device, gpu.queue(), tex, "hdr10_pq", D3D12_RESOURCE_STATE_PRESENT);
      gpu.WaitIdle();
    }
    rec.Shutdown();
    tex->Release();

    check(!rec.Active(), "recorder returned to idle");
    check(toggles["detail"] == 1 && toggles["detail_view"] == 0, "toggles restored after sequence");
    check(a_count == 4 && b_count == 2, "recorded exact step frame counts");

    const std::vector<uint8_t> got_a = ff7rt::test::ReadFile(tmp / "hdr10" / "step_a.raw");
    const std::vector<uint8_t> got_b = ff7rt::test::ReadFile(tmp / "hdr10" / "step_b.raw");
    check(got_a == expected_a, "step_a.raw matches uploaded pixels bit for bit (RowPitch stripped)");
    check(got_b == expected_b, "step_b.raw matches uploaded pixels bit for bit (RowPitch stripped)");
    check(fs::exists(tmp / "hdr10" / "step_a.json"), "step_a.json written");
    check(fs::exists(tmp / "hdr10" / "step_b.json"), "step_b.json written");
    check(fs::exists(tmp / "hdr10" / "capture_manifest.json"), "capture_manifest.json written");
  }

  // 3. R16G16B16A16_FLOAT (scRGB) + mid-step cancellation restores toggles cleanly.
  {
    constexpr uint32_t kW = 101, kH = 41, kBpp = 8;
    ID3D12Resource* tex = MakeTexture2D(gpu.device, kW, kH, DXGI_FORMAT_R16G16B16A16_FLOAT);
    check(tex != nullptr, "create R16G16B16A16_FLOAT texture");

    std::map<std::string, int> toggles = {{"gi", 1}};
    ff7rt::frame_capture::Callbacks cb;
    cb.get_toggle = [&](const std::string& name, int* out) {
      if (name != "gi") return false;
      *out = toggles[name];
      return true;
    };
    cb.set_toggle = [&](const std::string& name, int val) {
      if (name != "gi") return false;
      toggles[name] = val;
      return true;
    };
    cb.log = [](bool, const std::string&) {};

    ff7rt::frame_capture::Recorder rec;
    std::string err;
    check(rec.Start(tmp / "scrgb", "off:5:2:gi=0", "testcommit", cb, &err), "start scRGB capture: " + err);
    check(toggles["gi"] == 0, "gi toggled off for step");
    const std::vector<uint8_t> pat = MakePattern(kW, kH, kBpp, 99);
    UploadTexture2D(gpu, tex, pat.data(), kW, kH);
    for (int i = 0; i < 4; ++i) {
      rec.AtPresent(gpu.device, gpu.queue(), tex, "scrgb", D3D12_RESOURCE_STATE_PRESENT);
      gpu.WaitIdle();
    }
    rec.Cancel("test cancel");
    check(toggles["gi"] == 1, "gi restored immediately on cancel");
    check(!rec.HideOverlay(), "overlay restored on cancel");
    for (int i = 0; i < 4 && rec.Active(); ++i) {
      rec.AtPresent(gpu.device, gpu.queue(), tex, "scrgb", D3D12_RESOURCE_STATE_PRESENT);
      gpu.WaitIdle();
    }
    rec.Shutdown();
    tex->Release();
    check(!rec.Active(), "recorder idle after cancel drain");
    check(!fs::exists(tmp / "scrgb" / "capture_manifest.json"), "no manifest written on cancelled capture");
  }

  fs::remove_all(tmp, ec);

  const UINT64 dbg_errors = gpu.DebugErrors();
  check(dbg_errors == 0, "zero D3D12 debug layer errors");
  std::printf("frame_capture: %d failed checks, %llu debug errors\n", check.wrong,
              static_cast<unsigned long long>(dbg_errors));
  std::printf("%s\n", check.wrong == 0 ? "PASS" : "FAIL");
  return check.wrong == 0 ? 0 : 1;
}
