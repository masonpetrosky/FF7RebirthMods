// The GPU crash report (src/gpu/gpu_crash.hpp, docs/plan.md build 3 (8)) on a device removed on purpose: a dispatch
// reads, through a root view, a named buffer freed just before. The report must come from the watcher's thread and name
// the page fault, the freed buffer (DRED's lately freed allocations, and our own description of the address), the
// marker before the dispatch and the dispatch as the first operation not finished. Run it alone with the game closed.
// No arguments runs the non-faulting 'reached' test. With 'dred' (gpu_crash_test.exe dred [BEFORE AFTER]) the fault
// sits in a long list: BEFORE dispatches that read a live buffer before it and AFTER after it, a UAV barrier between
// each two, as our surveys at a list's close are; the report must still name the faulting dispatch itself (session 109:
// is a breadcrumb exact that deep in a list?). With `markers` before them (gpu_crash_test.exe markers [BEFORE AFTER])
// our markers alone are left, written by the GPU itself (GpuCrashReport=1): the report must name the one before the
// fault as the last reached and the one after it as not reached. With `reached` nothing faults: run, reuse and discard
// recordings and simulate a stop at a list's end. SPDX-License-Identifier: MIT

#include "gpu/gpu_crash.hpp"

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <charconv>
#include <cstdio>
#include <string>
#include <string_view>

#include "gpu/compute.hpp"
#include "kGpuCrashFault.h"

namespace {

int failures = 0;
DWORD main_thread = 0;

// Where a crash of this process is (its module and offset, the thread), instead of a silent end.
LONG WINAPI LastChance(EXCEPTION_POINTERS* e) {
  HMODULE module = nullptr;
  char name[MAX_PATH] = "(no module)";
  const auto at = reinterpret_cast<uintptr_t>(e->ExceptionRecord->ExceptionAddress);
  if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         reinterpret_cast<LPCSTR>(at), &module))
    GetModuleFileNameA(module, name, MAX_PATH);
  std::printf("CRASH: exception %08lx at %s +0x%llx on %s thread; reading %llx\nFAIL\n",
              e->ExceptionRecord->ExceptionCode, name,
              static_cast<unsigned long long>(at - reinterpret_cast<uintptr_t>(module)),
              GetCurrentThreadId() == main_thread ? "the main" : "another",
              e->ExceptionRecord->NumberParameters > 1
                  ? static_cast<unsigned long long>(e->ExceptionRecord->ExceptionInformation[1])
                  : 0ull);
  return EXCEPTION_EXECUTE_HANDLER;
}

void check(bool ok, const std::string& what) {
  std::printf("  %s: %s\n", ok ? "ok" : "FAIL", what.c_str());
  failures += ok ? 0 : 1;
}

bool Count(std::string_view input, int* value) {
  const char* end = input.data() + input.size();
  const auto parsed = std::from_chars(input.data(), end, *value);
  return parsed.ec == std::errc{} && parsed.ptr == end && *value >= 0;
}

// The second device is real even on a machine with one adapter. Never submit work to an unknown address.
void CheckOtherDevice(ID3D12Device* first, ID3D12GraphicsCommandList* original) {
  using namespace ff7rt::gpu_crash;
  using Microsoft::WRL::ComPtr;
  auto& ours = TheCrumbs(original);
  const uint32_t before = ours.last();
  const std::string report = Report(first, nullptr);
  std::string error;
  check(EnableMarkers(first, &error) && &TheCrumbs(original) == &ours && ours.last() == before,
        "starting twice on the same device preserves its markers");
  ComPtr<IDXGIFactory4> factory;
  ComPtr<IDXGIAdapter> warp;
  ComPtr<ID3D12Device> second;
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;
  constexpr auto type = D3D12_COMMAND_LIST_TYPE_DIRECT;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))) ||
      FAILED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&second))) ||
      FAILED(second->CreateCommandAllocator(type, IID_PPV_ARGS(&allocator))) ||
      FAILED(second->CreateCommandList(0, type, allocator.Get(), nullptr, IID_PPV_ARGS(&list)))) {
    check(false, "a second device and list on WARP");
    return;
  }
  auto& off = TheCrumbs(list.Get());
  check(!off.on() && Report(second.Get(), nullptr) != report, "the second device does not inherit another's markers");
  if (off.on()) return;
  off.Begin(list.Get());
  Mark(list.Get(), Marker::kTest);
  CloseUnused(list.Get());
  check(ours.last() == before && off.last() == 0, "a foreign list leaves both histories alone");
  if (EnableMarkers(second.Get(), &error)) {
    auto& other = TheCrumbs(list.Get());
    const bool separate = other.on() && &other != &ours && other.last() == 0;
    check(separate, "WARP has its own marker buffer");
    if (!separate) return;
    if (FAILED(allocator->Reset()) || FAILED(list->Reset(allocator.Get(), nullptr))) {
      check(false, "resetting the WARP recording");
      return;
    }
    other.Begin(list.Get());
    Mark(list.Get(), Marker::kTest);
    CloseUnused(list.Get());
    check(other.last() == 3 && other.At(2).marker == Marker::kTest && other.At(3).marker == Marker::kDiscarded,
          "the second recording belongs only to WARP");
  } else {
    check(!TheCrumbs(list.Get()).on() && !error.empty(), "an unsupported WARP device stays off (" + error + ")");
  }
  check(&TheCrumbs(original) == &ours && ours.last() == before && Report(first, nullptr) == report,
        "the first device still reports its own history");
}

}  // namespace

int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IONBF, 0);  // every line out at once: the process may end with its device
  const std::string_view mode = argc > 1 ? argv[1] : "reached";
  const bool reached = mode == "reached";
  const bool markers = reached || mode == "markers";
  int before = 0, after = 0;
  if ((!markers && mode != "dred") ||
      (argc > 2 && (argc != 4 || !Count(argv[2], &before) || !Count(argv[3], &after)))) {
    std::puts(
        "gpu_crash_test [reached|markers|dred [BEFORE AFTER]]\n"
        "The default reached test uses live buffers. Both markers and dred deliberately remove the device.");
    return mode == "--help" || mode == "-h" ? 0 : 2;
  }
  main_thread = GetCurrentThreadId();
  SetUnhandledExceptionFilter(LastChance);
  std::string error;
  if (!markers) {
    const bool enabled = ff7rt::gpu_crash::EnableDred(&error);
    check(enabled, "DRED turned on before the device (" + (enabled ? std::string("on") : error) + ")");
    if (!enabled) return 1;
  }
  ID3D12Device* device = nullptr;
  if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)))) {
    std::printf("no Direct3D 12 device\nFAIL\n");
    return 1;
  }
  if (markers) {
    const bool enabled = ff7rt::gpu_crash::EnableMarkers(device, &error);
    check(enabled, "our markers written by the GPU (" + (enabled ? std::string("on") : error) + ")");
    if (!enabled) return 1;
  }
  const D3D12_COMMAND_QUEUE_DESC queue_desc = {D3D12_COMMAND_LIST_TYPE_DIRECT};
  ID3D12CommandQueue* queue = nullptr;
  ID3D12CommandAllocator* allocator = nullptr;
  ID3D12GraphicsCommandList* list = nullptr;
  device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue));
  device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator));
  device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr, IID_PPV_ARGS(&list));
  list->SetName(L"FF7RT test list");
  ID3D12RootSignature* root = ff7rt::compute::MakeRoot(device, 1, 1, 0, "the fault's", &error);
  ID3D12PipelineState* pso =
      root != nullptr
          ? ff7rt::compute::MakePipeline(device, root, kGpuCrashFault, sizeof(kGpuCrashFault), "the fault's", &error)
          : nullptr;
  ID3D12Resource* out =
      ff7rt::compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, 4096, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                                 D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  constexpr uint64_t kFreedBytes = 16u << 20;
  ID3D12Resource* freed = ff7rt::compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, kFreedBytes,
                                                     D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
  if (pso == nullptr || out == nullptr || freed == nullptr) {
    std::printf("setup failed: %s\nFAIL\n", error.c_str());
    return 1;
  }
  ID3D12Resource* alive = ff7rt::compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, kFreedBytes,
                                                     D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
  if (alive == nullptr) {
    std::printf("setup failed: no live buffer\nFAIL\n");
    return 1;
  }
  alive->SetName(L"FF7RT test alive");
  out->SetName(L"FF7RT test out");
  freed->SetName(L"FF7RT test freed");
  const D3D12_GPU_VIRTUAL_ADDRESS freed_va = freed->GetGPUVirtualAddress();
  freed->Release();  // gone before the dispatch reads it

  HANDLE reported = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  std::string report;
  ff7rt::gpu_crash::Watcher watcher;
  const bool watching = watcher.Start(
      device,
      [&](D3D12_GPU_VIRTUAL_ADDRESS va) {
        return va >= freed_va && va < freed_va + kFreedBytes ? std::string("in FF7RT test freed (ours, freed)")
                                                             : std::string();
      },
      [&](const std::string& text) {
        report = text;
        SetEvent(reported);
      },
      &error);
  check(watching, "the watcher started" + (watching ? std::string() : " (" + error + ")"));

  auto& crumbs = ff7rt::gpu_crash::TheCrumbs(list);
  crumbs.Begin(list);
  ff7rt::gpu_crash::Mark(list, ff7rt::gpu_crash::Marker::kTest);
  list->SetComputeRootSignature(root);
  list->SetPipelineState(pso);
  list->SetComputeRootUnorderedAccessView(1, out->GetGPUVirtualAddress());
  const UINT groups = static_cast<UINT>(kFreedBytes / 4096 / 64);
  for (int i = 0; i < before; ++i) {
    list->SetComputeRootShaderResourceView(0, alive->GetGPUVirtualAddress());
    list->Dispatch(groups, 1, 1);
    ff7rt::compute::UavBarrier(list);
  }
  list->SetComputeRootShaderResourceView(0, reached ? alive->GetGPUVirtualAddress() : freed_va);
  list->Dispatch(groups, 1, 1);
  for (int i = 0; i < after; ++i) {
    ff7rt::compute::UavBarrier(list);
    list->SetComputeRootShaderResourceView(0, alive->GetGPUVirtualAddress());
    list->Dispatch(groups, 1, 1);
  }
  ff7rt::gpu_crash::Mark(list, ff7rt::gpu_crash::Marker::kBackToGame);
  list->Close();
  ID3D12CommandList* lists[] = {list};
  if (reached) {
    using ff7rt::gpu_crash::Marker;
    ID3D12Fence* fence = nullptr;
    device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
    check(!crumbs.At(2).reached && !crumbs.At(3).reached, "no marker is reached before the list runs");
    queue->ExecuteCommandLists(1, lists);
    queue->Signal(fence, 1);
    fence->SetEventOnCompletion(1, nullptr);  // waits
    check(crumbs.last() == 3 && crumbs.At(2).reached && crumbs.At(3).reached, "both are once it has");
    check(crumbs.At(1).marker == Marker::kBegins && crumbs.At(2).marker == Marker::kTest &&
              crumbs.At(3).marker == Marker::kBackToGame && crumbs.At(2).list == reinterpret_cast<uint64_t>(list),
          "they are the test's, in its list");
    // The same list recorded once more and never run: nothing of its first recording may answer for the second.
    allocator->Reset();
    list->Reset(allocator, nullptr);
    crumbs.Begin(list);
    ff7rt::gpu_crash::Mark(list, Marker::kTest);
    list->Close();
    report = ff7rt::gpu_crash::Report(device, nullptr);
    std::printf("%s\n", report.c_str());
    check(report.find("none of our markers reached; not reached: #5 \"the test's\"") != std::string::npos,
          "a recording that has not run has none");
    check(report.find("Reached last: #3 \"back to the game\"") != std::string::npos, "the last reached is the first's");
    crumbs.Discard(list);
    report = ff7rt::gpu_crash::Report(device, nullptr);
    check(report.find("it reached them all") != std::string::npos && report.find("#5 ") == std::string::npos,
          "a discarded recording leaves no unfinished work");

    // Split one logical recording across two submissions so we can stop just before its final marker without a
    // device fault. A later discarded recording of this same list must not hide that stop.
    const auto reset = [&] { return SUCCEEDED(allocator->Reset()) && SUCCEEDED(list->Reset(allocator, nullptr)); };
    const auto run = [&](UINT64 value) {
      queue->ExecuteCommandLists(1, lists);
      queue->Signal(fence, value);
      fence->SetEventOnCompletion(value, nullptr);
    };
    if (!reset()) return 1;
    crumbs.Begin(list);
    ff7rt::gpu_crash::Mark(list, Marker::kCloseReadbacks);
    const uint32_t readbacks = crumbs.last();
    if (FAILED(list->Close())) return 1;
    run(2);
    if (!reset() || !ff7rt::gpu_crash::CloseForSubmit(list)) return 1;
    const uint32_t end = crumbs.last();
    report = ff7rt::gpu_crash::Report(device, nullptr);
    check(report.find("stopped after our marker #" + std::to_string(readbacks) +
                      " \"the close's readbacks\"; not reached: #" + std::to_string(end) +
                      " \"the end of our work in the list\"") != std::string::npos,
          "a stop in the last step names that step");
    if (!reset()) return 1;
    crumbs.Begin(list);
    ff7rt::gpu_crash::Mark(list, Marker::kCloseCheck);
    ff7rt::gpu_crash::CloseUnused(list);
    check(ff7rt::gpu_crash::Report(device, nullptr) == report,
          "discarding the next recording preserves the previous stop");

    if (!reset()) return 1;
    crumbs.Begin(list);
    ff7rt::gpu_crash::Mark(list, Marker::kDrawsInstances);
    if (!ff7rt::gpu_crash::CloseForSubmit(list)) return 1;
    run(3);
    const auto final = crumbs.At(crumbs.last());
    check(final.marker == Marker::kEnds && final.reached, "the GPU writes the closing marker on submission");
    CheckOtherDevice(device, list);
    watcher.Stop();
    std::printf(failures == 0 ? "PASS\n" : "FAIL\n");
    return failures == 0 ? 0 : 1;
  }
  std::printf("dispatching the fault (the GPU's work is reset; the screen may flicker)...\n");
  queue->ExecuteCommandLists(1, lists);  // nothing more on the device: it may be removed already (no fence made then)

  const bool came = WaitForSingleObject(reported, 30000) == WAIT_OBJECT_0;
  check(came, "the report came from the watcher within 30 s");
  std::printf("%s\n", report.c_str());
  check(report.find("DXGI_ERROR_DEVICE_HUNG") != std::string::npos ||
            report.find("DXGI_ERROR_DEVICE_REMOVED") != std::string::npos,
        "it gives the removal's reason");
  if (markers) {
    check(report.find("stopped after our marker #2 \"the test's\"; not reached: #3 \"back to the game\"") !=
              std::string::npos,
          "it stopped after our marker before the fault, and did not reach the one after it");
    check(report.find("Reached last: #2 \"the test's\"") != std::string::npos, "that one is the last reached");
    watcher.Stop();
    std::printf(failures == 0 ? "PASS\n" : "FAIL\n");
    return failures == 0 ? 0 : 1;
  }
  check(report.find("Dispatch]") != std::string::npos, "the first operation not finished is the dispatch");
  // The list: #0 its begin, the test's marker (an event of 7: 9 operations), then a dispatch and a barrier per
  // dispatch before the fault's.
  const int at = 10 + 2 * before;
  check(report.find("[#" + std::to_string(at) + " Dispatch]") != std::string::npos,
        "it is the faulting dispatch itself, #" + std::to_string(at));
  check(report.find("after our marker \"the test's\"") != std::string::npos &&
            report.find(std::to_string(2 * before) + " operations before it") != std::string::npos,
        "our marker is the last before it, " + std::to_string(2 * before) + " operations before it");
  // This PC's driver reports the MMU fault as a hang, without the address (2026-11-20): said, not required.
  const bool fault = report.find("Page fault at") != std::string::npos;
  std::printf("  (the page fault's address %s)\n",
              fault ? (report.find("FF7RT test freed") != std::string::npos ? "came, with the freed buffer named"
                                                                            : "came, without the freed buffer")
                    : "did not come from the driver");
  watcher.Stop();
  std::printf(failures == 0 ? "PASS\n" : "FAIL\n");
  return failures == 0 ? 0 : 1;
}
