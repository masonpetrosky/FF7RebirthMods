// SPDX-License-Identifier: MIT

#include "gpu/gpu_crash.hpp"

#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <cwchar>
#include <filesystem>
#include <vector>

namespace ff7rt::gpu_crash {

namespace {

bool g_contexts = false;  // the settings took the breadcrumbs' contexts (DRED 1.2): markers' texts in the report

const char* OpName(D3D12_AUTO_BREADCRUMB_OP op) {
  static const char* const kNames[] = {"SetMarker",
                                       "BeginEvent",
                                       "EndEvent",
                                       "DrawInstanced",
                                       "DrawIndexedInstanced",
                                       "ExecuteIndirect",
                                       "Dispatch",
                                       "CopyBufferRegion",
                                       "CopyTextureRegion",
                                       "CopyResource",
                                       "CopyTiles",
                                       "ResolveSubresource",
                                       "ClearRenderTargetView",
                                       "ClearUnorderedAccessView",
                                       "ClearDepthStencilView",
                                       "ResourceBarrier",
                                       "ExecuteBundle",
                                       "Present",
                                       "ResolveQueryData",
                                       "BeginSubmission",
                                       "EndSubmission",
                                       "DecodeFrame",
                                       "ProcessFrames",
                                       "AtomicCopyBufferUint",
                                       "AtomicCopyBufferUint64",
                                       "ResolveSubresourceRegion",
                                       "WriteBufferImmediate",
                                       "DecodeFrame1",
                                       "SetProtectedResourceSession",
                                       "DecodeFrame2",
                                       "ProcessFrames1",
                                       "BuildRaytracingAccelerationStructure",
                                       "EmitRaytracingAccelerationStructurePostbuildInfo",
                                       "CopyRaytracingAccelerationStructure",
                                       "DispatchRays",
                                       "InitializeMetaCommand",
                                       "ExecuteMetaCommand",
                                       "EstimateMotion",
                                       "ResolveMotionVectorHeap",
                                       "SetPipelineState1",
                                       "InitializeExtensionCommand",
                                       "ExecuteExtensionCommand",
                                       "DispatchMesh",
                                       "EncodeFrame",
                                       "ResolveEncoderOutputMetadata",
                                       "Barrier",
                                       "BeginCommandList",
                                       "DispatchGraph",
                                       "SetProgram"};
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
    case S_OK:
      return "not removed";
    case DXGI_ERROR_DEVICE_HUNG:
      return "DXGI_ERROR_DEVICE_HUNG";
    case DXGI_ERROR_DEVICE_REMOVED:
      return "DXGI_ERROR_DEVICE_REMOVED";
    case DXGI_ERROR_DEVICE_RESET:
      return "DXGI_ERROR_DEVICE_RESET";
    case DXGI_ERROR_DRIVER_INTERNAL_ERROR:
      return "DXGI_ERROR_DRIVER_INTERNAL_ERROR";
    case DXGI_ERROR_INVALID_CALL:
      return "DXGI_ERROR_INVALID_CALL";
    case E_OUTOFMEMORY:
      return "E_OUTOFMEMORY";
    default:
      return "another reason";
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

bool EnableDred(std::string* error) {
  wchar_t dir[MAX_PATH] = {};
  GetSystemDirectoryW(dir, MAX_PATH);
  HMODULE d3d12 = LoadLibraryW((std::filesystem::path(dir) / L"d3d12.dll").c_str());
  auto get = d3d12 != nullptr
                 ? reinterpret_cast<PFN_D3D12_GET_DEBUG_INTERFACE>(GetProcAddress(d3d12, "D3D12GetDebugInterface"))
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
  g_dred_on = true;
  return true;
}

bool EnableMarkers(ID3D12Device* device, std::string* error) {
  static std::mutex starting;
  std::lock_guard lock(starting);
  Microsoft::WRL::ComPtr<IUnknown> identity;
  if (FAILED(device->QueryInterface(IID_PPV_ARGS(&identity)))) {
    *error = "cannot identify the Direct3D device";
    return false;
  }
  if (MarkersOf(identity.Get()) != nullptr) return true;
  D3D12_FEATURE_DATA_D3D12_OPTIONS3 writes = {};
  D3D12_FEATURE_DATA_EXISTING_HEAPS heaps = {};
  constexpr auto kNeeded = D3D12_COMMAND_LIST_SUPPORT_FLAG_DIRECT | D3D12_COMMAND_LIST_SUPPORT_FLAG_COMPUTE;
  if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS3, &writes, sizeof(writes))) ||
      (writes.WriteBufferImmediateSupportFlags & kNeeded) != kNeeded ||
      FAILED(device->CheckFeatureSupport(D3D12_FEATURE_EXISTING_HEAPS, &heaps, sizeof(heaps))) || !heaps.Supported) {
    *error = "this Direct3D writes nothing into a program's own memory";
    return false;
  }
  // The memory and its two Direct3D objects stay until the process ends: the report reads it when the device is gone,
  // and lists of the game's with our writes in them may outlive our part.
  constexpr SIZE_T kBytes = SIZE_T{CrumbRing::kSlots} * 4;
  static_assert(kBytes % D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT == 0);
  void* const memory = VirtualAlloc(nullptr, kBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
  ID3D12Device3* maker = nullptr;
  ID3D12Heap* heap = nullptr;
  ID3D12Resource* buffer = nullptr;
  HRESULT hr = memory != nullptr ? device->QueryInterface(IID_PPV_ARGS(&maker)) : E_OUTOFMEMORY;
  if (SUCCEEDED(hr)) hr = maker->OpenExistingHeapFromAddress(memory, IID_PPV_ARGS(&heap));
  if (SUCCEEDED(hr)) {
    D3D12_RESOURCE_DESC desc = {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = kBytes;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER;  // (what lies in such a heap must have it)
    hr = device->CreatePlacedResource(heap, 0, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&buffer));
  }
  if (maker != nullptr) maker->Release();
  if (FAILED(hr)) {
    if (heap != nullptr) heap->Release();
    if (memory != nullptr) VirtualFree(memory, 0, MEM_RELEASE);
    *error = "no memory that outlives the device (" + Hex(static_cast<uint32_t>(hr)) + ")";
    return false;
  }
  heap->SetName(L"FF7RT GPU crash markers' heap");
  buffer->SetName(L"FF7RT GPU crash markers");
  auto* entry = new DeviceMarkers{identity.Detach(), g_devices.load(std::memory_order_relaxed), {}};
  entry->ring.Start(static_cast<const volatile uint32_t*>(memory), buffer->GetGPUVirtualAddress());
  g_devices.store(entry, std::memory_order_release);
  return true;
}

const char* MarkerName(uint32_t run) {
  switch (run) {
    case 1:
      return "the list begins";
    case 2:
      return "our survey at a culling chain";
    case 3:
      return "back to the game";
    case 4:
      return "our batch and scene at a light draw";
    case 5:
      return "our sun pass";
    case 6:
      return "our work at the list's close";
    case 7:
      return "the test's";
    case 8:
      return "our AO pass";
    case 9:
      return "our ambient light's pass";
    case 10:
      return "our judgement of the scene's fit";
    case 11:
      return "our local-light shadow pass";
    case 12:
      return "our path-traced direct light pass";
    case 13:
      return "our path-traced indirect pass";
    case 14:
      return "our reflections pass";
    case 15:
      return "our water reflection pass";
    case 16:
      return "the kept base pass and shadow mesh surveys and decodes";
    case 17:
      return "the kept mask and albedo captures";
    case 18:
      return "the close's cuts";
    case 19:
      return "the close's environment BLAS builds";
    case 20:
      return "the close's staging of characters and props";
    case 21:
      return "the close's characters and props processed in the list";
    case 22:
      return "our depth check";
    case 23:
      return "the close's readbacks";
    case 24:
      return "the light draw's staging of the list's own draws";
    case 25:
      return "the light draw's batch of kept draws";
    case 26:
      return "the light draw's scene";
    case 27:
      return "the draws' positions";
    case 28:
      return "the draws' BLAS builds";
    case 29:
      return "the draws' instances";
    case 30:
      return "our kept mesh pass surveys before a compute dispatch of the game's";
    case 31:
      return "our subsurface guide pass";
    case 32:
      return "our copy of the level's shadow map";
    case 33:
      return "the end of our work in the list";
    case 34:
      return "the recording was discarded";
    case 35:
      return "the depth check's scene";
    case 36:
      return "our copy of the colour before the game's blurs, or their guide";
    case 37:
      return "the game's motion blur after Ray Reconstruction";
    default:
      return "";
  }
}

namespace {

// Our marker that starts at operation `first` (gpu_crash.hpp, Mark: BeginEvent, that many SetMarker, EndEvent): its
// number and its last operation, or 0 when no marker of ours starts there.
uint32_t MarkerAt(const D3D12_AUTO_BREADCRUMB_NODE1* node, UINT first, UINT* last) {
  const UINT count = node->BreadcrumbCount;
  if (first >= count || node->pCommandHistory[first] != D3D12_AUTO_BREADCRUMB_OP_BEGINEVENT) return 0;
  UINT end = first + 1;
  while (end < count && node->pCommandHistory[end] == D3D12_AUTO_BREADCRUMB_OP_SETMARKER) ++end;
  const uint32_t run = end - first - 1;
  if (run == 0 || end >= count || node->pCommandHistory[end] != D3D12_AUTO_BREADCRUMB_OP_ENDEVENT ||
      *MarkerName(run) == 0)
    return 0;
  *last = end;
  return run;
}

// A list's operations in order: runs of one operation counted, our markers by name, the first not finished in
// brackets (a run ends before it). At most `limit` characters, the part around the unfinished operation kept.
std::string History(const D3D12_AUTO_BREADCRUMB_NODE1* node, UINT done, size_t limit) {
  const UINT count = node->BreadcrumbCount;
  std::string before, after;
  for (UINT i = 0; i < count;) {
    const D3D12_AUTO_BREADCRUMB_OP op = node->pCommandHistory[i];
    UINT last = 0;
    const uint32_t marker = MarkerAt(node, i, &last);
    UINT end = i + 1;
    std::string item;
    if (marker != 0 && !(done >= i && done <= last)) {
      item = std::string("<") + MarkerName(marker) + ">";
      end = last + 1;
    } else {
      while (i != done && end < count && end != done && node->pCommandHistory[end] == op) ++end;
      item = OpName(op);
      if (end - i > 1) item += " x" + std::to_string(end - i);
    }
    if (i == done) item = "[#" + std::to_string(i) + " " + item + "]";
    std::string& to = i < done ? before : after;
    to += (to.empty() ? "" : ", ") + item;
    i = end;
  }
  // What led to the unfinished operation matters most: its tail whole, then what follows it.
  if (before.size() > limit * 3 / 4) before = "... " + before.substr(before.size() - limit * 3 / 4);
  if (after.size() > limit / 4) after = after.substr(0, limit / 4) + " ...";
  return before + (before.empty() || after.empty() ? "" : ", ") + after;
}

std::string Quoted(uint32_t number, Marker marker) {
  return "#" + std::to_string(number) + " \"" + MarkerName(static_cast<uint32_t>(marker)) + "\"";
}

// How far the GPU got in our work, by the markers that it wrote itself. A marker names what follows it in its list: the
// GPU was in the step of the last one it reached, or in the game's own work where it reached them all.
std::string MarkersReached(const CrumbRing& crumbs) {
  constexpr size_t kListsShown = 12;
  constexpr uint32_t kMarkersShown = 12;
  const uint32_t last = crumbs.last();
  const uint32_t first = last >= CrumbRing::kSlots ? last - CrumbRing::kSlots + 1 : 1;
  // A recording of a list that did not reach all its markers: the number of the last it reached (0: none) and of the
  // first it did not.
  struct Stop {
    uint64_t list = 0;
    uint32_t reached = 0, missed = 0, begun = 0;
  };
  std::vector<Stop> open, stops;  // the lists' recordings under way at this number; those with a marker missed
  const auto end = [&](size_t i) {
    if (open[i].missed != 0) stops.push_back(open[i]);
    open.erase(open.begin() + static_cast<ptrdiff_t>(i));
  };
  std::vector<uint32_t> reached;  // the last of all
  for (uint32_t n = first; n != 0 && n <= last; ++n) {
    const CrumbRing::Crumb crumb = crumbs.At(n);
    size_t i = 0;
    while (i < open.size() && open[i].list != crumb.list) ++i;
    if (crumb.marker == Marker::kDiscarded) {
      if (i < open.size()) open.erase(open.begin() + static_cast<ptrdiff_t>(i));
      continue;
    }
    if (crumb.marker == Marker::kBegins && i < open.size()) end(i), i = open.size();
    if (i == open.size()) open.push_back({crumb.list, 0, 0, n});
    if (crumb.marker == Marker::kBegins) continue;
    if (crumb.reached) {
      open[i].reached = n;
      if (reached.size() == kMarkersShown) reached.erase(reached.begin());
      reached.push_back(n);
    } else if (open[i].missed == 0) {
      open[i].missed = n;
    }
  }
  while (!open.empty()) end(0);
  std::sort(stops.begin(), stops.end(), [](const Stop& a, const Stop& b) { return a.missed < b.missed; });

  std::string out =
      " Our steps by the markers that the GPU wrote as it came to them (GpuCrashReport=2 names the very "
      "operation, for some of the frame rate):";
  if (last == 0) return out + "\n- none was recorded: our lighting had not begun its work.";
  if (stops.empty())
    out += "\n- it reached them all: it stopped in the game's own work, or in what the game had others do.";
  for (size_t i = 0; i < stops.size() && i < kListsShown; ++i) {
    const Stop& stop = stops[i];
    out += "\n- list " + Hex(stop.list) + ": ";
    if (stop.reached != 0)
      out += "stopped after our marker " + Quoted(stop.reached, crumbs.At(stop.reached).marker) + "; ";
    else out += "none of our markers reached; ";
    out += "not reached:";
    uint32_t shown = 0;
    for (uint32_t n = stop.missed; n != 0 && n <= last && shown < kMarkersShown; ++n) {
      const CrumbRing::Crumb crumb = crumbs.At(n);
      if (crumb.list != stop.list) continue;
      if (crumb.marker == Marker::kBegins) break;
      out += (shown++ == 0 ? " " : ", ") + Quoted(n, crumb.marker);
    }
  }
  if (stops.size() > kListsShown) out += "\n- and " + std::to_string(stops.size() - kListsShown) + " more";
  out += "\nReached last:";
  for (size_t i = reached.size(); i-- > 0;) {
    const CrumbRing::Crumb crumb = crumbs.At(reached[i]);
    out += (i + 1 == reached.size() ? " " : ", ") + Quoted(reached[i], crumb.marker) + " in " + Hex(crumb.list);
  }
  return out + (reached.empty() ? " none." : ".");
}

}  // namespace

std::string Report(ID3D12Device* device, const Describe& describe) {
  const HRESULT reason = device->GetDeviceRemovedReason();
  std::string out =
      "GPU crash report (build 3 (8)): device " + ReasonName(reason) + " (" + Hex(static_cast<uint32_t>(reason)) + ")";
  Microsoft::WRL::ComPtr<IUnknown> identity;
  if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&identity))))
    if (auto* ring = MarkersOf(identity.Get())) return out + "." + MarkersReached(*ring);
  out += g_contexts ? "." : "; markers' texts not available (no DRED 1.2 settings).";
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
  // Every list under way (some of its operations finished: the GPU was in it) is described, and the first 8 of those
  // not begun.
  int lists = 0, unfinished = 0, under_way = 0, waiting = 0;
  std::string detail;
  for (const D3D12_AUTO_BREADCRUMB_NODE1* node = crumbs.pHeadAutoBreadcrumbNode; node != nullptr; node = node->pNext) {
    ++lists;
    const UINT count = node->BreadcrumbCount;
    const UINT done = node->pLastBreadcrumbValue != nullptr ? *node->pLastBreadcrumbValue : 0;
    if (done >= count) continue;
    ++unfinished;
    if (done != 0 ? ++under_way > 24 : ++waiting > 8) continue;
    const std::string list_name = NameOf(node->pCommandListDebugNameA, node->pCommandListDebugNameW);
    const std::string queue_name = NameOf(node->pCommandQueueDebugNameA, node->pCommandQueueDebugNameW);
    detail += "\n- list " + Hex(reinterpret_cast<uint64_t>(node->pCommandList)) +
              (list_name.empty() ? "" : " \"" + list_name + "\"") + " on queue " +
              Hex(reinterpret_cast<uint64_t>(node->pCommandQueue)) +
              (queue_name.empty() ? "" : " \"" + queue_name + "\"") + ": " + std::to_string(count) + " operations, " +
              std::to_string(done) + " finished; the first not finished #" + std::to_string(done) + " " +
              OpName(node->pCommandHistory[done]) + "; around it:";
    for (UINT i = done >= 4 ? done - 4 : 0; i < std::min<UINT>(count, done + 5); ++i)
      detail +=
          std::string(" ") + (i == done ? "[" : "") + "#" + std::to_string(i) + " " + OpName(node->pCommandHistory[i]) +
          (OpName(node->pCommandHistory[i])[0] == '(' ? " " + std::to_string(static_cast<int>(node->pCommandHistory[i]))
                                                      : "") +
          (i == done ? "]" : "");
    // Whose operation it is: our latest marker before it (gpu_crash.hpp, Mark), or none in this list (the game's
    // from its start).
    detail += "; ";
    bool ours = false;
    uint32_t which = 0;
    UINT at = 0, end = 0;
    for (UINT first = 0, last = 0; first < count; ++first) {
      const uint32_t marker = MarkerAt(node, first, &last);
      if (marker == 0) continue;
      ours = true;
      if (last < done) which = marker, at = first, end = last;
      first = last;
    }
    if (which != 0)
      detail += std::string("after our marker \"") + MarkerName(which) + "\" at #" + std::to_string(at) + ", " +
                std::to_string(done - end - 1) + " operations before it";
    else detail += "no marker of ours before it in this list";
    // The whole list when it was under way, or holds a marker of ours: which step of whose work the GPU was in.
    if (done != 0 || ours) detail += "; its operations: " + History(node, done, done != 0 ? 40000 : 3000);
    // DRED 1.2's markers' texts, where the driver keeps them (this PC's does not).
    for (UINT c = 0; c < node->BreadcrumbContextsCount && c < 4; ++c)
      detail += "; marker text #" + std::to_string(node->pBreadcrumbContexts[c].BreadcrumbIndex) + " \"" +
                Narrow(node->pBreadcrumbContexts[c].pContextString) + "\"";
  }
  out += "\nCommand lists not finished: " + std::to_string(unfinished) + " of " + std::to_string(lists) + ", " +
         std::to_string(under_way) + " of them under way (described: those, and the first 8 not begun)." + detail;
  dred->Release();
  {
    TrailRing& ring = TheTrail();
    const std::lock_guard lock(ring.mutex);
    const size_t count = std::min(ring.next, kTrailLines);
    if (count != 0) out += "\nOur work's trail (oldest first):";
    for (size_t i = 0; i < count; ++i) out += "\n- " + ring.lines[(ring.next - count + i) % kTrailLines];
  }
  return out;
}

namespace {

void ReportInto(ID3D12Device* device, const Describe* describe, std::string* out) {
  *out = Report(device, *describe);
}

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
      write(read ? report
                 : "GPU crash report (build 3 (8)): the device was removed, but what the GPU left could not be "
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
