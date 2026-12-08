// SPDX-License-Identifier: MIT

#include "gpu_crash.hpp"

#include <algorithm>
#include <cstdio>
#include <cwchar>
#include <filesystem>
#include <vector>

namespace ff7rt::gpu_crash {

namespace {

std::atomic<bool> g_markers{false};
bool g_contexts = false;  // the settings took the breadcrumbs' contexts (DRED 1.2): markers' texts in the report

const char* OpName(D3D12_AUTO_BREADCRUMB_OP op) {
  static const char* const kNames[] = {
      "SetMarker", "BeginEvent", "EndEvent", "DrawInstanced", "DrawIndexedInstanced", "ExecuteIndirect", "Dispatch",
      "CopyBufferRegion", "CopyTextureRegion", "CopyResource", "CopyTiles", "ResolveSubresource",
      "ClearRenderTargetView", "ClearUnorderedAccessView", "ClearDepthStencilView", "ResourceBarrier", "ExecuteBundle",
      "Present", "ResolveQueryData", "BeginSubmission", "EndSubmission", "DecodeFrame", "ProcessFrames",
      "AtomicCopyBufferUint", "AtomicCopyBufferUint64", "ResolveSubresourceRegion", "WriteBufferImmediate",
      "DecodeFrame1", "SetProtectedResourceSession", "DecodeFrame2", "ProcessFrames1",
      "BuildRaytracingAccelerationStructure", "EmitRaytracingAccelerationStructurePostbuildInfo",
      "CopyRaytracingAccelerationStructure", "DispatchRays", "InitializeMetaCommand", "ExecuteMetaCommand",
      "EstimateMotion", "ResolveMotionVectorHeap", "SetPipelineState1", "InitializeExtensionCommand",
      "ExecuteExtensionCommand", "DispatchMesh", "EncodeFrame", "ResolveEncoderOutputMetadata", "Barrier",
      "BeginCommandList", "DispatchGraph", "SetProgram"};
  const auto i = static_cast<size_t>(op);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "(operation)";
}

std::string Narrow(const wchar_t* text) {
  std::string out;
  for (; text != nullptr && *text != 0; ++text) out += *text < 128 ? static_cast<char>(*text) : '?';
  return out;
}

std::string NameOf(const char* a, const wchar_t* w) {
  if (w != nullptr && *w != 0) return Narrow(w);
  if (a != nullptr && *a != 0) return a;
  return "";
}

std::string Hex(uint64_t value) {
  char text[24];
  snprintf(text, sizeof(text), "0x%llx", static_cast<unsigned long long>(value));
  return text;
}

std::string ReasonName(HRESULT hr) {
  switch (hr) {
    case S_OK: return "not removed";
    case DXGI_ERROR_DEVICE_HUNG: return "DXGI_ERROR_DEVICE_HUNG";
    case DXGI_ERROR_DEVICE_REMOVED: return "DXGI_ERROR_DEVICE_REMOVED";
    case DXGI_ERROR_DEVICE_RESET: return "DXGI_ERROR_DEVICE_RESET";
    case DXGI_ERROR_DRIVER_INTERNAL_ERROR: return "DXGI_ERROR_DRIVER_INTERNAL_ERROR";
    case DXGI_ERROR_INVALID_CALL: return "DXGI_ERROR_INVALID_CALL";
    case E_OUTOFMEMORY: return "E_OUTOFMEMORY";
    default: return "another reason";
  }
}

std::string Allocations(const D3D12_DRED_ALLOCATION_NODE1* node) {
  std::string out;
  int n = 0;
  for (; node != nullptr && n < 12; node = node->pNext, ++n) {
    const std::string name = NameOf(node->ObjectNameA, node->ObjectNameW);
    out += (n == 0 ? "" : ", ") + (name.empty() ? std::string("(no name)") : "\"" + name + "\"");
    if (node->AllocationType == D3D12_DRED_ALLOCATION_TYPE_RESOURCE) out += " (resource)";
    else if (node->AllocationType == D3D12_DRED_ALLOCATION_TYPE_HEAP) out += " (heap)";
    else out += " (type " + std::to_string(static_cast<int>(node->AllocationType)) + ")";
  }
  if (node != nullptr) out += ", ...";
  return n == 0 ? "none" : out;
}

}  // namespace

bool Enable(std::string* error) {
  wchar_t dir[MAX_PATH] = {};
  GetSystemDirectoryW(dir, MAX_PATH);
  HMODULE d3d12 = LoadLibraryW((std::filesystem::path(dir) / L"d3d12.dll").c_str());
  auto get = d3d12 != nullptr ? reinterpret_cast<PFN_D3D12_GET_DEBUG_INTERFACE>(
                                    GetProcAddress(d3d12, "D3D12GetDebugInterface"))
                              : nullptr;
  if (get == nullptr) {
    *error = "no D3D12GetDebugInterface in the system's d3d12.dll";
    return false;
  }
  ID3D12DeviceRemovedExtendedDataSettings1* settings1 = nullptr;
  ID3D12DeviceRemovedExtendedDataSettings* settings = nullptr;
  if (SUCCEEDED(get(IID_PPV_ARGS(&settings1)))) {
    settings1->SetBreadcrumbContextEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
    settings = settings1;
    g_contexts = true;
  } else if (FAILED(get(IID_PPV_ARGS(&settings)))) {
    *error = "DRED's settings are not available";
    return false;
  }
  settings->SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
  settings->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
  settings->Release();
  g_markers = true;
  return true;
}

bool MarkersOn() { return g_markers.load(std::memory_order_relaxed); }

const char* MarkerName(uint32_t run) {
  switch (run) {
    case 2: return "our survey at a culling chain";
    case 3: return "back to the game";
    case 4: return "our batch and scene at a light draw";
    case 5: return "our sun pass";
    case 6: return "our work at the list's close";
    case 7: return "the test's";
    case 8: return "our AO pass";
    case 9: return "our ambient light's pass";
    case 10: return "our judgement of the scene's fit";
    case 11: return "our local-light shadow pass";
    case 12: return "our path-traced direct light pass";
    case 13: return "our path-traced indirect pass";
    case 14: return "our reflections pass";
    case 15: return "our water reflection pass";
    default: return "";
  }
}

void Mark(ID3D12GraphicsCommandList* list, Marker marker) {
  if (!MarkersOn() || list == nullptr) return;
  static const wchar_t kText[] = L"FF7RT";
  for (uint32_t i = 0; i < static_cast<uint32_t>(marker); ++i) list->SetMarker(0, kText, sizeof(kText));
}

std::string Report(ID3D12Device* device, const Describe& describe) {
  const HRESULT reason = device->GetDeviceRemovedReason();
  std::string out = "GPU crash report (build 3 (8)): device " + ReasonName(reason) + " (" +
                    Hex(static_cast<uint32_t>(reason)) + ")" +
                    (g_contexts ? "." : "; markers' texts not available (no DRED 1.2 settings).");
  ID3D12DeviceRemovedExtendedData1* dred = nullptr;
  if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dred)))) return out + " No DRED on this device.";

  D3D12_DRED_PAGE_FAULT_OUTPUT1 fault = {};
  if (SUCCEEDED(dred->GetPageFaultAllocationOutput1(&fault)) && fault.PageFaultVA != 0) {
    const std::string ours = describe ? describe(fault.PageFaultVA) : "";
    out += "\nPage fault at " + Hex(fault.PageFaultVA) + ": " + (ours.empty() ? "not in a buffer of ours" : ours) +
           "; allocations there: " + Allocations(fault.pHeadExistingAllocationNode) +
           "; lately freed there: " + Allocations(fault.pHeadRecentFreedAllocationNode) + ".";
  } else {
    out += "\nNo page fault reported.";
  }

  D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT1 crumbs = {};
  if (FAILED(dred->GetAutoBreadcrumbsOutput1(&crumbs))) {
    dred->Release();
    return out + "\nNo breadcrumbs.";
  }
  int lists = 0, unfinished = 0;
  std::string detail;
  for (const D3D12_AUTO_BREADCRUMB_NODE1* node = crumbs.pHeadAutoBreadcrumbNode; node != nullptr;
       node = node->pNext) {
    ++lists;
    const UINT count = node->BreadcrumbCount;
    const UINT done = node->pLastBreadcrumbValue != nullptr ? *node->pLastBreadcrumbValue : 0;
    if (done >= count) continue;
    if (++unfinished > 8) continue;
    const std::string list_name = NameOf(node->pCommandListDebugNameA, node->pCommandListDebugNameW);
    const std::string queue_name = NameOf(node->pCommandQueueDebugNameA, node->pCommandQueueDebugNameW);
    detail += "\n- list " + Hex(reinterpret_cast<uint64_t>(node->pCommandList)) +
              (list_name.empty() ? "" : " \"" + list_name + "\"") + " on queue " +
              Hex(reinterpret_cast<uint64_t>(node->pCommandQueue)) +
              (queue_name.empty() ? "" : " \"" + queue_name + "\"") + ": " + std::to_string(count) +
              " operations, " + std::to_string(done) + " finished; the first not finished #" + std::to_string(done) +
              " " + OpName(node->pCommandHistory[done]) + "; around it:";
    for (UINT i = done >= 4 ? done - 4 : 0; i < std::min<UINT>(count, done + 5); ++i)
      detail += std::string(" ") + (i == done ? "[" : "") + "#" + std::to_string(i) + " " +
                OpName(node->pCommandHistory[i]) + (OpName(node->pCommandHistory[i])[0] == '(' ?
                " " + std::to_string(static_cast<int>(node->pCommandHistory[i])) : "") + (i == done ? "]" : "");
    // Whose operation it is: our latest marker before it (a run of SetMarker operations, gpu_crash.hpp Marker), or
    // none in this list (the game's from its start).
    detail += "; ";
    bool found = false;
    for (UINT i = done; i-- > 0 && !found;) {
      if (node->pCommandHistory[i] != D3D12_AUTO_BREADCRUMB_OP_SETMARKER) continue;
      UINT first = i;
      while (first > 0 && node->pCommandHistory[first - 1] == D3D12_AUTO_BREADCRUMB_OP_SETMARKER) --first;
      const uint32_t run = i - first + 1;
      const std::string name = MarkerName(run);
      detail += name.empty() ? "after " + std::to_string(run) + " markers in a row at #" + std::to_string(first) +
                                   " (not ours)"
                             : "after our marker \"" + name + "\" at #" + std::to_string(first) + ", " +
                                   std::to_string(done - i - 1) + " operations before it";
      found = true;
    }
    if (!found) detail += "no marker of ours before it in this list";
    // DRED 1.2's markers' texts, where the driver keeps them (this PC's does not).
    for (UINT c = 0; c < node->BreadcrumbContextsCount && c < 4; ++c)
      detail += "; marker text #" + std::to_string(node->pBreadcrumbContexts[c].BreadcrumbIndex) + " \"" +
                Narrow(node->pBreadcrumbContexts[c].pContextString) + "\"";
  }
  out += "\nCommand lists not finished: " + std::to_string(unfinished) + " of " + std::to_string(lists) +
         (unfinished > 8 ? " (the first 8)" : "") + "." + detail;
  dred->Release();
  return out;
}

namespace {

void ReportInto(ID3D12Device* device, const Describe* describe, std::string* out) { *out = Report(device, *describe); }

// The report under a structured exception guard: DRED's lists are the runtime's, read while it may still be writing
// them, and an access violation here must not take the process down with the device (no C++ objects in this frame).
bool GuardedReport(ID3D12Device* device, const Describe* describe, std::string* out) {
  __try {
    ReportInto(device, describe, out);
    return true;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}

}  // namespace

bool Watcher::Start(ID3D12Device* device, Describe describe, std::function<void(const std::string&)> write,
                    std::string* error) {
  Stop();
  if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)))) {
    *error = "no fence";
    return false;
  }
  fence_->SetName(L"FF7RT device removal fence");
  removed_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  // The runtime signals every fence with UINT64_MAX when the device is removed.
  if (removed_ == nullptr || stop_ == nullptr || FAILED(fence_->SetEventOnCompletion(UINT64_MAX, removed_))) {
    *error = "no removal event";
    Stop();
    return false;
  }
  device->AddRef();
  thread_ = std::thread([this, device, describe = std::move(describe), write = std::move(write)] {
    const HANDLE handles[2] = {stop_, removed_};
    if (WaitForMultipleObjects(2, handles, FALSE, INFINITE) == WAIT_OBJECT_0 + 1) {
      // The fence may signal before the runtime has the removal's reason and DRED's data: wait for the reason, then
      // a moment, and try the report three times.
      for (int i = 0; i < 40 && device->GetDeviceRemovedReason() == S_OK; ++i) Sleep(50);
      Sleep(250);
      std::string report;
      bool read = false;
      for (int attempt = 0; attempt < 3 && !read; ++attempt) {
        if (attempt != 0) Sleep(1000);
        read = GuardedReport(device, &describe, &report);
      }
      write(read ? report : "GPU crash report (build 3 (8)): the device was removed, but DRED's data could not be "
                            "read (three tries).");
    }
    device->Release();
  });
  return true;
}

void Watcher::Stop() {
  if (stop_ != nullptr) SetEvent(stop_);
  if (thread_.joinable()) thread_.join();
  if (fence_ != nullptr) fence_->Release();
  if (removed_ != nullptr) CloseHandle(removed_);
  if (stop_ != nullptr) CloseHandle(stop_);
  fence_ = nullptr;
  removed_ = stop_ = nullptr;
}

}  // namespace ff7rt::gpu_crash
