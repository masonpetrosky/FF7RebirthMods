// Offline test of the native swapchain A/B frame capturer (src/gpu/frame_capture.hpp): sequence parser, toggle save and
// restore, D3D12 backbuffer readback with non-256-aligned row pitch for both R10G10B10A2_UNORM (HDR10 PQ) and
// R16G16B16A16_FLOAT (scRGB), overlay hiding, cancellation, and zero debug-layer / GPU-based validation errors.
// SPDX-License-Identifier: MIT

#include "gpu/frame_capture.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "common/gpu_markers.hpp"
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

// Legacy borrowers must keep seeing a valid original resource. New consumers
// can acquire the replacement even after the producer drops its reference.
bool CheckTextureExport(ff7rt::test::Gpu& gpu) {
  using ff7r::gpu::TextureAccess;
  Microsoft::WRL::ComPtr<ID3D12Resource> producer, consumer;
  ff7r::gpu::TextureExport source;
  producer.Attach(gpu.Buffer(D3D12_HEAP_TYPE_UPLOAD, 4096, D3D12_RESOURCE_FLAG_NONE));
  auto* original = source.Get(producer.Get(), TextureAccess::kLegacy);
  if (!original || source.legacy.Get() != original) return false;
  producer.Attach(gpu.Buffer(D3D12_HEAP_TYPE_UPLOAD, 8192, D3D12_RESOURCE_FLAG_NONE));
  if (!producer || source.Get(producer.Get(), TextureAccess::kLegacy)) return false;
  consumer.Attach(source.Get(producer.Get(), TextureAccess::kAcquire));
  producer.Reset();
  return consumer && original->GetDesc().Width == 4096 && consumer->GetDesc().Width == 8192;
}

// Delay the original command list across a resize and two banks of newer
// work. Only the pool keeps the original upload alive for the eventual copy.
bool CheckDelayedSubmission(ff7rt::test::Gpu& gpu) {
  using Microsoft::WRL::ComPtr;
  ff7r::gpu::ResourcePool<2> pool;
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> delayed;
  gpu.NewList(&allocator, &delayed);
  const uint32_t value = 0x12345678;
  ComPtr<ID3D12Resource> current, readback;
  current.Attach(gpu.Upload(&value, sizeof(value)));
  readback.Attach(gpu.Buffer(D3D12_HEAP_TYPE_READBACK, sizeof(value), D3D12_RESOURCE_FLAG_NONE));
  if (!delayed || !current || !readback) return false;
  {
    ff7r::gpu::MarkRecording recording;
    if (!pool.Pin(recording, delayed.Get(), current.Get(), nullptr, nullptr, 0)) return false;
    delayed->CopyBufferRegion(readback.Get(), 0, current.Get(), 0, sizeof(value));
  }
  if (FAILED(delayed->Close())) return false;
  current.Attach(gpu.Buffer(D3D12_HEAP_TYPE_UPLOAD, 4096, D3D12_RESOURCE_FLAG_NONE));
  bool ok = true;
  gpu.Run([&](ID3D12GraphicsCommandList* list) {
    for (uint32_t i = 1; i <= 2 * ff7r::gpu::Completion::kSlots; ++i) {
      ff7r::gpu::MarkRecording recording;
      const bool accepted = pool.Pin(recording, list, current.Get(), nullptr, nullptr, 4);
      if (accepted != (i < 2 * ff7r::gpu::Completion::kSlots)) ok = false;
    }
  });
  pool.Collect();
  if (!ok || pool.FreeDescriptor(2) != 1 || pool.DescriptorBusy(4)) return false;
  ID3D12CommandList* lists[] = {delayed.Get()};
  gpu.queue()->ExecuteCommandLists(1, lists);
  gpu.WaitIdle();
  pool.Collect();
  void* bytes = nullptr;
  if (FAILED(readback->Map(0, nullptr, &bytes))) return false;
  const bool copied = std::memcmp(bytes, &value, sizeof(value)) == 0;
  readback->Unmap(0, nullptr);
  return copied && pool.FreeDescriptor(2) == 0;
}
}  // namespace

void CheckRecorderFailures(ff7rt::test::Gpu& gpu, ff7rt::test::Checks& check, const fs::path& root,
                           ID3D12Resource* tex);
void CheckSubmissionFailures(ff7rt::test::Gpu& gpu, ff7rt::test::Checks& check);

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
              steps.size() == 3 && steps[0].frames == 4 && steps[0].toggles.size() == 2 &&
              steps[1].name == "detail_view" && steps[1].frames == 2 && steps[2].name == "detail_off" &&
              steps[2].settle == 0,
          "multi-step spec parses cleanly");
    for (auto bad : {"A:1;a:1", "capture_manifest:1", "CoM1:1", "NUL:1"})
      check(!ff7rt::frame_capture::ParseSequence(bad, &steps, &err), "reject Windows output collisions");
    check(!ff7rt::frame_capture::ParseSequence("../evil:4:0", &steps, &err), "rejects path traversal step name");
    check(!ff7rt::frame_capture::ParseSequence("dup:2:0; dup:2:0", &steps, &err), "rejects duplicate step names");
    check(!ff7rt::frame_capture::ParseSequence("bad:0:0", &steps, &err), "rejects zero frame count");
    check(!ff7rt::frame_capture::ParseSequence("bad:2:0:detail", &steps, &err), "rejects malformed toggle");
    check(ff7rt::frame_capture::ParseSequence("film:900:2:every=6,scale=4,detail=1", &steps, &err) &&
              steps.size() == 1 && steps[0].frames == 900 && steps[0].every == 6 && steps[0].scale == 4 &&
              steps[0].toggles.size() == 1 && steps[0].toggles[0].name == "detail",
          "a film step's every and scale are its own, not toggles: " + err);
    check(!ff7rt::frame_capture::ParseSequence("film:4:0:every=0", &steps, &err) &&
              !ff7rt::frame_capture::ParseSequence("film:4:0:scale=17", &steps, &err) &&
              !ff7rt::frame_capture::ParseSequence("film:100001:0", &steps, &err),
          "rejects every 0, scale 17 and more frames than kMaxFrames");
    check(ff7rt::frame_capture::ParseSequence("film:4:0:x0=10,y0=5,x1=61,y1=30,gi=0", &steps, &err) &&
              steps.size() == 1 && steps[0].x0 == 10 && steps[0].y0 == 5 && steps[0].x1 == 61 && steps[0].y1 == 30 &&
              steps[0].toggles.size() == 1 && steps[0].toggles[0].name == "gi",
          "a film step's box is its own, not toggles: " + err);
    check(ff7rt::frame_capture::ParseSequence("film:80:0:cuts=40,cut=1", &steps, &err) && steps[0].cuts == 40 &&
              steps[0].toggles.size() == 1 && steps[0].toggles[0].name == "cut" &&
              !ff7rt::frame_capture::ParseSequence("film:4:0:cuts=0", &steps, &err) &&
              !ff7rt::frame_capture::ParseSequence("film:4:0:cuts=1001", &steps, &err),
          "cuts is the step's own, 1..1000; cut stays a toggle");
    check(!ff7rt::frame_capture::ParseSequence("film:4:0:x1=65536", &steps, &err) &&
              !ff7rt::frame_capture::ParseSequence("film:4:0:y0=-1", &steps, &err),
          "rejects a box past 65535 or below 0");
  }

  ff7rt::test::Gpu gpu;
  if (!gpu.Init(gbv)) {
    std::printf("D3D12 init failed\nFAIL\n");
    return 1;
  }

  CheckSubmissionFailures(gpu, check);
  check(CheckTextureExport(gpu), "owned and borrowed resources across replacement");
  check(CheckDelayedSubmission(gpu), "delayed GPU submission across resize");
  const fs::path tmp = fs::temp_directory_path() / "ff7rt_frame_capture_test";
  std::error_code ec;
  fs::remove_all(tmp, ec);

  // 2. Full A/B capture with non-256-aligned R10G10B10A2_UNORM (137 x 53 -> row 548 bytes, pitch 768 bytes).
  {
    constexpr uint32_t kW = 137, kH = 53, kBpp = 4;
    ID3D12Resource* tex = MakeTexture2D(gpu.device, kW, kH, DXGI_FORMAT_R10G10B10A2_UNORM);
    check(tex != nullptr, "create R10G10B10A2_UNORM texture");
    if (!tex) return 1;
    const auto initial = MakePattern(kW, kH, kBpp, 42);
    UploadTexture2D(gpu, tex, initial.data(), kW, kH);
    CheckRecorderFailures(gpu, check, tmp / "failures", tex);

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
    rec.SetMinFreeBytes(1u << 20);  // the test writes kilobytes
    std::string err;
    check(!rec.Start(tmp, "a:2:2:nonexistent=1", "test", cb, &err), "unknown toggle rejected before starting");

    auto rejected = cb;
    float radius = 90.5f;
    rejected.snapshot = [&](const std::string& name) -> std::function<bool()> {
      if (name != "detail") return {};
      return [&, saved = radius] {
        radius = saved;
        return true;
      };
    };
    rejected.set_toggle = [&](const std::string& name, int value) {
      if (name == "detail") {
        radius = static_cast<float>(value);
        return true;
      }
      return value == 0;
    };
    check(!rec.Start(tmp, "reject:1:1:detail=40,detail_view=1", "test", rejected, &err) && radius == 90.5f &&
              !rec.Active(),
          "rejected edit restores exact baseline");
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

  // 2b. A film: every third present, every second pixel of every second row (137 x 53 -> 68 x 26), with its times.
  {
    constexpr uint32_t kW = 137, kH = 53, kBpp = 4, kScale = 2;
    ID3D12Resource* tex = MakeTexture2D(gpu.device, kW, kH, DXGI_FORMAT_R10G10B10A2_UNORM);
    check(tex != nullptr, "create the film's texture");
    ff7rt::frame_capture::Callbacks cb;
    cb.get_toggle = [](const std::string&, int*) { return false; };
    cb.set_toggle = [](const std::string&, int) { return false; };
    cb.log = [](bool, const std::string&) {};
    ff7rt::frame_capture::Recorder rec;
    rec.SetMinFreeBytes(1u << 20);  // the test writes kilobytes
    std::string err;
    check(rec.Start(tmp / "film", "film:3:2:every=3,scale=2", "testcommit", cb, &err), "start the film: " + err);
    std::vector<uint8_t> expected;
    for (int present = 0; present < 30 && rec.Active(); ++present) {
      const std::vector<uint8_t> pat = MakePattern(kW, kH, kBpp, static_cast<uint32_t>(100 + present));
      UploadTexture2D(gpu, tex, pat.data(), kW, kH);
      // settle 2 -> presents 0, 1; then the presents 2, 5 and 8 are recorded.
      if (present == 2 || present == 5 || present == 8)
        for (uint32_t y = 0; y < kH / kScale; ++y)
          for (uint32_t x = 0; x < kW / kScale; ++x) {
            const uint8_t* p = pat.data() + (size_t{y} * kScale * kW + size_t{x} * kScale) * kBpp;
            expected.insert(expected.end(), p, p + kBpp);
          }
      rec.AtPresent(gpu.device, gpu.queue(), tex, "hdr10_pq", D3D12_RESOURCE_STATE_PRESENT);
      gpu.WaitIdle();
    }
    rec.Shutdown();
    tex->Release();
    const std::vector<uint8_t> got = ff7rt::test::ReadFile(tmp / "film" / "film.raw");
    check(got == expected, "film.raw holds the presents 2, 5 and 8, every second pixel of every second row (" +
                               std::to_string(got.size()) + " bytes, expected " + std::to_string(expected.size()) +
                               ")");
    const std::vector<uint8_t> meta = ff7rt::test::ReadFile(tmp / "film" / "film.json");
    const std::string meta_text(meta.begin(), meta.end());
    check(
        meta_text.find("\"width\": 68") != std::string::npos && meta_text.find("\"height\": 26") != std::string::npos &&
            meta_text.find("\"every\": 3") != std::string::npos && meta_text.find("\"scale\": 2") != std::string::npos,
        "film.json gives the kept size, every and scale");
    const std::vector<uint8_t> times = ff7rt::test::ReadFile(tmp / "film" / "film.times.txt");
    check(std::count(times.begin(), times.end(), '\n') == 3 && !times.empty() && times[0] == '0',
          "film.times.txt has a line a frame");
  }

  // 2c. A film of a box of the picture: x 10..61, y 5..30 of 137 x 53, every second pixel of every second row of
  // it (25 x 12), then the box alone to the picture's right and lower edges (x1 and y1 0).
  {
    constexpr uint32_t kW = 137, kH = 53, kBpp = 4;
    ID3D12Resource* tex = MakeTexture2D(gpu.device, kW, kH, DXGI_FORMAT_R10G10B10A2_UNORM);
    check(tex != nullptr, "create the boxed film's texture");
    ff7rt::frame_capture::Callbacks cb;
    cb.get_toggle = [](const std::string&, int*) { return false; };
    cb.set_toggle = [](const std::string&, int) { return false; };
    cb.log = [](bool, const std::string&) {};
    ff7rt::frame_capture::Recorder rec;
    rec.SetMinFreeBytes(1u << 20);  // the test writes kilobytes
    std::string err;
    check(rec.Start(tmp / "box", "half:2:2:x0=10,y0=5,x1=61,y1=30,scale=2; edge:1:2:x0=100,y0=40", "testcommit", cb,
                    &err),
          "start the boxed film: " + err);
    std::vector<uint8_t> expected_half, expected_edge;
    for (int present = 0; present < 30 && rec.Active(); ++present) {
      const std::vector<uint8_t> pat = MakePattern(kW, kH, kBpp, static_cast<uint32_t>(200 + present));
      UploadTexture2D(gpu, tex, pat.data(), kW, kH);
      // half: settle 2 -> presents 0, 1; it records 2 and 3. edge: settle 2 -> presents 4, 5; it records 6.
      if (present == 2 || present == 3)
        for (uint32_t y = 0; y < (30 - 5) / 2; ++y)
          for (uint32_t x = 0; x < (61 - 10) / 2; ++x) {
            const uint8_t* p = pat.data() + (size_t{5 + y * 2} * kW + 10 + x * 2) * kBpp;
            expected_half.insert(expected_half.end(), p, p + kBpp);
          }
      if (present == 6)
        for (uint32_t y = 40; y < kH; ++y)
          expected_edge.insert(expected_edge.end(), pat.data() + (size_t{y} * kW + 100) * kBpp,
                               pat.data() + (size_t{y} * kW + kW) * kBpp);
      rec.AtPresent(gpu.device, gpu.queue(), tex, "hdr10_pq", D3D12_RESOURCE_STATE_PRESENT);
      gpu.WaitIdle();
    }
    rec.Shutdown();
    tex->Release();
    check(ff7rt::test::ReadFile(tmp / "box" / "half.raw") == expected_half,
          "half.raw holds the box's every second pixel of every second row");
    check(ff7rt::test::ReadFile(tmp / "box" / "edge.raw") == expected_edge, "edge.raw holds the box to the edges");
    const std::vector<uint8_t> meta = ff7rt::test::ReadFile(tmp / "box" / "half.json");
    const std::string meta_text(meta.begin(), meta.end());
    check(meta_text.find("\"width\": 25") != std::string::npos &&
              meta_text.find("\"height\": 12") != std::string::npos &&
              meta_text.find("\"crop\": [10, 5, 61, 30]") != std::string::npos,
          "half.json gives the kept size and the box");
    const std::vector<uint8_t> edge = ff7rt::test::ReadFile(tmp / "box" / "edge.json");
    check(std::string(edge.begin(), edge.end()).find("\"crop\": [100, 40, 137, 53]") != std::string::npos,
          "edge.json gives the box to the picture's edges");
  }

  // 2d. cuts=2: the two presents from each camera cut on, a cut inside a run starting it anew, none while the step
  // settles; each frame's cut count in its times. Without a count of cuts no such film starts.
  {
    constexpr uint32_t kW = 137, kH = 53, kBpp = 4;
    ID3D12Resource* tex = MakeTexture2D(gpu.device, kW, kH, DXGI_FORMAT_R10G10B10A2_UNORM);
    check(tex != nullptr, "create the cut film's texture");
    ff7rt::frame_capture::Callbacks cb;
    cb.get_toggle = [](const std::string&, int*) { return false; };
    cb.set_toggle = [](const std::string&, int) { return false; };
    cb.log = [](bool, const std::string&) {};
    ff7rt::frame_capture::Recorder rec;
    rec.SetMinFreeBytes(1u << 20);  // the test writes kilobytes
    std::string err;
    check(!rec.Start(tmp / "cuts", "shots:5:2:cuts=2", "testcommit", cb, &err), "no cuts without a count: " + err);
    uint64_t cuts = 7;
    cb.camera_cuts = [&] { return cuts; };
    check(rec.Start(tmp / "cuts", "shots:5:2:cuts=2", "testcommit", cb, &err), "start the cut film: " + err);
    std::vector<uint8_t> expected;
    for (int present = 0; present < 30 && rec.Active(); ++present) {
      const std::vector<uint8_t> pat = MakePattern(kW, kH, kBpp, static_cast<uint32_t>(300 + present));
      UploadTexture2D(gpu, tex, pat.data(), kW, kH);
      // Cuts at present 1 (settling: not recorded), 4, 5 (inside the run of 4: 4, 5, 6) and 10 (10, 11).
      if (present == 1 || present == 4 || present == 5 || present == 10) ++cuts;
      if ((present >= 4 && present <= 6) || present == 10 || present == 11)
        expected.insert(expected.end(), pat.begin(), pat.end());
      rec.AtPresent(gpu.device, gpu.queue(), tex, "hdr10_pq", D3D12_RESOURCE_STATE_PRESENT);
      gpu.WaitIdle();
    }
    check(!rec.Active(), "the cut film ends at its frames");
    rec.Shutdown();
    tex->Release();
    check(ff7rt::test::ReadFile(tmp / "cuts" / "shots.raw") == expected, "shots.raw holds presents 4-6, 10 and 11");
    std::vector<uint8_t> text = ff7rt::test::ReadFile(tmp / "cuts" / "shots.times.txt");
    std::string counts;
    for (size_t i = 1; i < text.size(); ++i)
      if (text[i] == '\n') counts += static_cast<char>(text[i - 1]);
    check(counts == "23344", "shots.times.txt gives each frame's cut count: " + counts);
    text = ff7rt::test::ReadFile(tmp / "cuts" / "shots.json");
    check(std::string(text.begin(), text.end()).find("\"cuts\": 2") != std::string::npos, "shots.json gives cuts");
  }

  // 2e. A drive with less free than the floor: no capture starts.
  {
    ff7rt::frame_capture::Callbacks cb;
    cb.get_toggle = [](const std::string&, int*) { return false; };
    cb.set_toggle = [](const std::string&, int) { return false; };
    cb.log = [](bool, const std::string&) {};
    ff7rt::frame_capture::Recorder full;
    full.SetMinFreeBytes(~0ull);
    std::string err;
    check(!full.Start(tmp / "full", "a:2:2", "testcommit", cb, &err) &&
              err.find("free on the drive") != std::string::npos && !full.Active(),
          "no capture starts on a drive under the floor: " + err);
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
    rec.SetMinFreeBytes(1u << 20);  // the test writes kilobytes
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
    // What it had read back before the cancel stays readable (a film is ended by cancelling it): present 2, after
    // the settle of 2 (present 3's copy was still on its way and is dropped), the step's json saying 1 frame.
    const std::vector<uint8_t> partial = ff7rt::test::ReadFile(tmp / "scrgb" / "off.raw");
    const std::vector<uint8_t> partial_meta = ff7rt::test::ReadFile(tmp / "scrgb" / "off.json");
    const std::string partial_text(partial_meta.begin(), partial_meta.end());
    check(partial.size() == pat.size() && std::equal(pat.begin(), pat.end(), partial.begin()) &&
              partial_text.find("\"frames\": 1") != std::string::npos,
          "a cancelled step keeps the frame it had read back and says so in its json (" +
              std::to_string(partial.size()) + " bytes)");
  }

  fs::remove_all(tmp, ec);

  const UINT64 dbg_errors = gpu.DebugErrors();
  check(dbg_errors == 0, "zero D3D12 debug layer errors");
  std::printf("frame_capture: %d failed checks, %llu debug errors\n", check.wrong,
              static_cast<unsigned long long>(dbg_errors));
  std::printf("%s\n", check.wrong == 0 ? "PASS" : "FAIL");
  return check.wrong == 0 ? 0 : 1;
}
