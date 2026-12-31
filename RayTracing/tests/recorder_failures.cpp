// A failed frame must not publish a successful capture or prevent the next one.
// SPDX-License-Identifier: MIT

#include <wrl/client.h>

#include <fstream>

#include "gpu.hpp"
#include "gpu/frame_capture.hpp"

namespace ff7rt::frame_capture {
namespace fs = std::filesystem;

struct RecorderFailures {
  using Fault = Recorder::Fault;
  test::Gpu& gpu;
  test::Checks& check;
  fs::path root;
  ID3D12Resource* texture;
  Recorder recorder;
  Callbacks callbacks;
  int toggle = 7;
  int run = 0;
  fs::path folder;

  void Present() { recorder.AtPresent(gpu.device, gpu.queue(), texture, "hdr10_pq"); }
  bool Start() {
    folder = root / std::to_string(++run);
    std::string error;
    const bool started = recorder.Start(folder, "probe:1:2:detail=0", "test", callbacks, &error);
    check(started && toggle == 0, "capture did not start: " + error);
    return started;
  }
  void Finish(bool success) {
    gpu.WaitIdle();
    Present();
    recorder.Shutdown();
    check(recorder.fault_ == Fault::None, "recorder fault not reached in run " + std::to_string(run));
    check(!recorder.Active() && !recorder.HideOverlay() && toggle == 7, "capture failure leaked toggle or overlay");
    check(!recorder.fence_ && !recorder.queue_ && !recorder.fence_event_ && !recorder.quarantined_,
          "capture still holds queue state");
    for (const auto& s : recorder.slots_)
      check(!s.readback && !s.list && !s.alloc && !s.in_flight, "partial capture allocation not released");
    check(fs::is_regular_file(folder / "capture_manifest.json") == success,
          "unexpected capture publication in run " + std::to_string(run));
  }
  void CheckPriorCapture() {
    if (!Start()) return;
    const auto manifest = folder / "capture_manifest.json";
    const auto raw = folder / "probe.raw";
    std::ofstream(manifest) << "prior capture";
    std::ofstream(raw) << "prior frame";
    HANDLE held = CreateFileW(manifest.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (held == INVALID_HANDLE_VALUE) {
      check(false, "hold previous manifest");
      return;
    }
    Present();
    Present();
    Present();
    gpu.WaitIdle();
    Present();
    recorder.Shutdown();
    CloseHandle(held);
    const auto contents = [](const fs::path& path) {
      const auto bytes = test::ReadFile(path);
      return std::string(bytes.begin(), bytes.end());
    };
    check(recorder.writer_errors_.load() && contents(manifest) == "prior capture" && contents(raw) == "prior frame",
          "failed manifest retirement modified a prior capture");
  }

  void Recover() {
    if (!Start()) return;
    Present();
    Present();
    Present();
    Finish(true);
  }

  void Run() {
    callbacks.get_toggle = [&](const std::string&, int* value) {
      *value = toggle;
      return true;
    };
    callbacks.set_toggle = [&](const std::string&, int value) {
      toggle = value;
      return true;
    };
    recorder.SetMinFreeBytes(1);
    for (auto fault : {Fault::Fence, Fault::Event, Fault::Readback, Fault::Reset, Fault::Close, Fault::Signal,
                       Fault::Removed, Fault::Map, Fault::WriterFull}) {
      if (!Start()) return;
      // Simulate removal only after the real queue has completed, never remove a live device.
      if (fault != Fault::Removed) recorder.fault_ = fault;
      Present();
      Present();
      Present();
      if (fault == Fault::Removed) {
        gpu.WaitIdle();
        recorder.fault_ = fault;
      }
      if (fault == Fault::Signal) {
        check(recorder.signal_pending_, "failed signal did not retain the slot");
        recorder.fault_ = Fault::Signal;
        recorder.Shutdown();
        check(recorder.quarantined_ && recorder.signal_pending_, "second signal failure released GPU objects");
        check(!recorder.Start(folder, "again:1:2", "test", callbacks), "capture reused an unsignalled queue");
      }
      Finish(false);
      Recover();
    }

    // Hold a real copy across Shutdown. Retry after completion with the writer
    // already stopped. A queued job here would block every subsequent Start.
    Microsoft::WRL::ComPtr<ID3D12Fence> gate;
    if (FAILED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate)))) {
      check(false, "create recorder gate");
      return;
    }
    if (!Start()) return;
    Present();
    Present();
    check(SUCCEEDED(gpu.queue()->Wait(gate.Get(), 1)), "hold recorder copy");
    Present();
    recorder.fault_ = Fault::Wait;
    recorder.Shutdown();
    check(recorder.quarantined_ && recorder.slots_[0].in_flight && recorder.slots_[0].readback,
          "shutdown timeout released an active copy");
    check(SUCCEEDED(gate->Signal(1)), "release recorder copy");
    Finish(false);
    Recover();

    CheckPriorCapture();
    Recover();

    // Real filesystem errors at each output boundary. A directory in place of
    // the target prevents a successful write even when the test runs as admin.
    for (const auto* blocked :
         {"probe.raw", "probe.times.txt", "probe.json", "capture_manifest.json", "capture_manifest.json.tmp"}) {
      if (!Start()) return;
      fs::create_directory(folder / blocked);
      Present();
      Present();
      Present();
      Finish(false);
      check(fs::is_directory(folder / blocked), "writer moved an unrelated directory");
      check(recorder.writer_errors_.load() != 0, "writer did not report blocked output");
      Recover();
    }
  }
};
}  // namespace ff7rt::frame_capture

void CheckRecorderFailures(ff7rt::test::Gpu& gpu, ff7rt::test::Checks& check, const std::filesystem::path& root,
                           ID3D12Resource* tex) {
  ff7rt::frame_capture::RecorderFailures{gpu, check, root, tex}.Run();
}
