// Which Super Resolution model a DLSS library runs in each quality mode at 4K output, for each hint: what NGX's own log
// says at the feature's creation. A hint of 0 is NVIDIA's default for the mode, which differs between libraries (the
// game ships 310.3, L and M came with 310.5), and SuperResolutionPreset=-1 (Auto) builds on it.
//
// usage: dlss_preset_check.exe <folder with nvngx_dlss.dll> [hint...]   (hints: 0 5 10 11 12 13 without any)
//
// Built beside rr_test, with NVIDIA's DLSS SDK (tools/fetch_dlss_sdk.ps1). Results: docs/dlss-models.md.
// SPDX-License-Identifier: MIT

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <nvsdk_ngx.h>
#include <nvsdk_ngx_helpers.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <vector>

#include "library_version.hpp"
#include "sr_hints.hpp"

using Microsoft::WRL::ComPtr;

namespace {

std::mutex g_mutex;
std::vector<std::string> g_lines;  // NGX's log since the last creation began

void NVSDK_CONV OnLog(const char* message, NVSDK_NGX_Logging_Level, NVSDK_NGX_Feature) {
  std::lock_guard lock(g_mutex);
  g_lines.emplace_back(message);
}

void Check(HRESULT hr, const char* what) {
  if (SUCCEEDED(hr)) return;
  std::fprintf(stderr, "%s failed: 0x%08lx\n", what, static_cast<unsigned long>(hr));
  std::exit(1);
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: dlss_preset_check.exe <folder with nvngx_dlss.dll> [hint...]\n");
    return 2;
  }
  std::vector<int> hints;
  for (int i = 2; i < argc; ++i) hints.push_back(_wtoi(argv[i]));
  if (hints.empty()) hints = {0, 5, 10, 11, 12, 13};

  ComPtr<IDXGIFactory6> factory;
  Check(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)), "CreateDXGIFactory2");
  ComPtr<IDXGIAdapter1> adapter;
  Check(factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)),
        "adapter");
  ComPtr<ID3D12Device> device;
  Check(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)), "D3D12CreateDevice");
  const D3D12_COMMAND_QUEUE_DESC queue_desc = {.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
  ComPtr<ID3D12CommandQueue> queue;
  Check(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)), "CreateCommandQueue");
  ComPtr<ID3D12CommandAllocator> allocator;
  Check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)), "allocator");
  ComPtr<ID3D12GraphicsCommandList> list;
  Check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)),
        "CreateCommandList");
  ComPtr<ID3D12Fence> fence;
  Check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "CreateFence");
  UINT64 value = 0;
  const auto submit = [&] {
    Check(list->Close(), "Close");
    ID3D12CommandList* const lists[] = {list.Get()};
    queue->ExecuteCommandLists(1, lists);
    Check(queue->Signal(fence.Get(), ++value), "Signal");
    Check(fence->SetEventOnCompletion(value, nullptr), "wait");
    Check(allocator->Reset(), "Reset allocator");
    Check(list->Reset(allocator.Get(), nullptr), "Reset list");
  };

  const wchar_t* const paths[] = {argv[1]};
  NVSDK_NGX_FeatureCommonInfo info = {};
  info.PathListInfo.Path = paths;
  info.PathListInfo.Length = 1;
  info.LoggingInfo.LoggingCallback = OnLog;
  info.LoggingInfo.MinimumLoggingLevel = NVSDK_NGX_LOGGING_LEVEL_VERBOSE;
  info.LoggingInfo.DisableOtherLoggingSinks = true;
  wchar_t temp[MAX_PATH];
  GetTempPathW(MAX_PATH, temp);
  if (NVSDK_NGX_FAILED(NVSDK_NGX_D3D12_Init_with_ProjectID(
          "5b9d6c1e-3f2a-4e8b-a7d4-0c6e2f19b384", NVSDK_NGX_ENGINE_TYPE_CUSTOM, "1.0", temp, device.Get(), &info))) {
    std::fprintf(stderr, "NGX init failed\n");
    return 1;
  }
  NVSDK_NGX_Parameter* params = nullptr;
  NVSDK_NGX_D3D12_GetCapabilityParameters(&params);

  const struct {
    const char* name;
    const char* log;  // its name in NGX's log
    NVSDK_NGX_PerfQuality_Value quality;
    double scale;
  } modes[] = {{"DLAA", "DLAA", NVSDK_NGX_PerfQuality_Value_DLAA, 1.0},
               {"Quality", "Quality", NVSDK_NGX_PerfQuality_Value_MaxQuality, 1.5},
               {"Balanced", "Balanced", NVSDK_NGX_PerfQuality_Value_Balanced, 1.7},
               {"Performance", "Perf", NVSDK_NGX_PerfQuality_Value_MaxPerf, 2.0},
               {"Ultra Performance", "Ultra", NVSDK_NGX_PerfQuality_Value_UltraPerformance, 3.0}};
  const auto library = [](const char* when) {
    std::printf("%s: %s\n", when, npcmotion::FindLoadedLibrary(npcmotion::kSuperResolutionFiles).text.c_str());
  };
  library("Before the first creation");
  int failed = 0;
  for (const int hint : hints)
    for (const auto& mode : modes) {
      for (const char* key : npcmotion::dlss_probe::kSrKeys)
        NVSDK_NGX_Parameter_SetUI(params, key, static_cast<unsigned>(hint));
      NVSDK_NGX_DLSS_Create_Params create = {};
      create.Feature.InWidth = static_cast<unsigned>(3840 / mode.scale);
      create.Feature.InHeight = static_cast<unsigned>(2160 / mode.scale);
      create.Feature.InTargetWidth = 3840;
      create.Feature.InTargetHeight = 2160;
      create.Feature.InPerfQualityValue = mode.quality;
      // The game's flags (0x4B).
      create.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_MVLowRes |
                                    NVSDK_NGX_DLSS_Feature_Flags_DepthInverted |
                                    NVSDK_NGX_DLSS_Feature_Flags_AutoExposure;
      create.InEnableOutputSubrects = true;
      {
        std::lock_guard lock(g_mutex);
        g_lines.clear();
      }
      NVSDK_NGX_Handle* feature = nullptr;
      const NVSDK_NGX_Result result = NGX_D3D12_CREATE_DLSS_EXT(list.Get(), 1, 1, &feature, params, &create);
      submit();
      if (NVSDK_NGX_FAILED(result)) ++failed;
      std::printf("hint %2d %-17s %s", hint, mode.name, NVSDK_NGX_FAILED(result) ? "FAILED" : "created");
      if (feature != nullptr) NVSDK_NGX_D3D12_ReleaseFeature(feature);
      std::lock_guard lock(g_mutex);
      // "[...NgxDltss::FillCreationParams...] Info: (Perf) Using App hint Preset E": a line for every mode, Ray
      // Reconstruction's library beside it writes its own.
      std::string said;
      for (const std::string& line : g_lines) {
        // (Ultra Performance is "(Ultra)" in 310.3 and "(UltraPerf)" in 310.9)
        const std::string ours = std::string("(") + mode.log;
        const size_t in = std::min(line.find(ours + ")"), line.find(ours + "Perf)"));
        if (line.find("NgxDltss") == std::string::npos || in == std::string::npos) continue;
        said = line.substr(in);
        while (!said.empty() && (said.back() == '\n' || said.back() == '\r')) said.pop_back();
      }
      std::printf(": %s\n", said.empty() ? "NGX's log names no model" : said.c_str());
    }
  library("At the end");
  NVSDK_NGX_D3D12_Shutdown1(device.Get());
  return failed == 0 ? 0 : 1;
}
