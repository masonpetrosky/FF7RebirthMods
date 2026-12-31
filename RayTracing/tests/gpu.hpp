// Shared Direct3D 12 plumbing for the offline tests: a device with the debug layer (and optionally GPU-based
// validation), buffers, one-shot submissions, readbacks, and the debug layer's error count; and the tests' failed
// checks.
// Default-heap buffers are created in COMMON state and every submission is its own ExecuteCommandLists, so buffers
// are promoted implicitly to their first use in a list and decay back to COMMON after it.
// SPDX-License-Identifier: MIT

#pragma once

#include <windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <vector>

#include "gpu/gpu_crash.hpp"

namespace ff7rt::test {

// A test's checks: check(ok, what) counts a failed one in `wrong` and prints the first `shown` of them.
class Checks {
 public:
  explicit Checks(int shown = 40) : shown_(shown) {}
  void operator()(bool ok, const std::string& what) {
    if (!ok && ++wrong <= shown_) std::printf("  FAIL: %s\n", what.c_str());
  }
  int wrong = 0;

 private:
  int shown_;
};

inline std::vector<uint8_t> ReadFile(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  const std::streamoff size = file.tellg();
  if (size <= 0) return {};
  std::vector<uint8_t> bytes(static_cast<size_t>(size));
  if (!file.seekg(0).read(reinterpret_cast<char*>(bytes.data()), size)) return {};
  return bytes;
}

// Only for mandatory inputs of the standalone replay executables. A retained manifest can
// describe a large view whose backing dump has been removed. Never bind that view to the
// 256-byte placeholder Upload would create for an empty vector.
inline std::vector<uint8_t> ReadCaptureBuffer(const std::filesystem::path& path) {
  auto bytes = ReadFile(path);
  if (bytes.empty()) {
    std::fprintf(stderr, "Missing or empty capture buffer: %s\n", path.string().c_str());
    std::exit(2);
  }
  return bytes;
}

template <class T>
std::vector<T> ReadArray(const std::filesystem::path& path) {
  const std::vector<uint8_t> bytes = ReadFile(path);
  std::vector<T> values(bytes.size() / sizeof(T));
  if (!values.empty()) memcpy(values.data(), bytes.data(), values.size() * sizeof(T));
  return values;
}

// A shader-visible descriptor heap that a test's descriptors share, as the game's are all in its one online heap (the
// add-on batches a frame's characters and props through their descriptors at the sun's draw, where that heap stays
// bound): Take hands out consecutive descriptors.
struct DescriptorArena {
  ID3D12DescriptorHeap* heap = nullptr;
  UINT increment = 0;
  uint32_t next = 0, capacity = 0;
  bool Take(uint32_t count, uint32_t* first) {
    if (heap == nullptr || next + count > capacity) return false;
    *first = next;
    next += count;
    return true;
  }
  D3D12_CPU_DESCRIPTOR_HANDLE Cpu(uint32_t i) const {
    D3D12_CPU_DESCRIPTOR_HANDLE h = heap->GetCPUDescriptorHandleForHeapStart();
    h.ptr += size_t{i} * increment;
    return h;
  }
  D3D12_GPU_DESCRIPTOR_HANDLE Gpu(uint32_t i) const {
    D3D12_GPU_DESCRIPTOR_HANDLE h = heap->GetGPUDescriptorHandleForHeapStart();
    h.ptr += uint64_t{i} * increment;
    return h;
  }
};

class Gpu {
 public:
  ID3D12Device* device = nullptr;
  ID3D12CommandQueue* queue() const { return queue_; }

  // `debug_layer` off: as in the game, for timing (no validation then).
  bool Init(bool gpu_based_validation, bool debug_layer = true) {
    // A suite run must not silently drop validation when a test omits or misparses --gbv.
    const bool required = GetEnvironmentVariableW(L"FF7RT_REQUIRE_GBV", nullptr, 0) != 0;
    if (required && !gpu_based_validation) {
      std::fprintf(stderr, "GPU validation requested by runner but missing in test options\n");
      return false;
    }
    bool enabled = false;
    ID3D12Debug* debug = nullptr;
    if (debug_layer && SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) {
      debug->EnableDebugLayer();
      ID3D12Debug1* debug1 = nullptr;
      if (gpu_based_validation && SUCCEEDED(debug->QueryInterface(IID_PPV_ARGS(&debug1)))) {
        debug1->SetEnableGPUBasedValidation(TRUE);
        enabled = true;
        debug1->Release();
      }
      debug->Release();
    }
    if (gpu_based_validation && !enabled) {
      std::fprintf(stderr, "Could not enable D3D12 GPU-based validation\n");
      return false;
    }
    // A device lost in the GPU's work then says at which operation (WaitIdle). Not in a timing's run.
    std::string error;
    if (debug_layer && !gpu_crash::EnableDred(&error))
      std::fprintf(stderr, "no GPU crash reports: %s\n", error.c_str());
    if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)))) return false;
    device->QueryInterface(IID_PPV_ARGS(&info_));
    if (enabled && !info_) return false;
    D3D12_COMMAND_QUEUE_DESC qd = {D3D12_COMMAND_LIST_TYPE_DIRECT, 0, D3D12_COMMAND_QUEUE_FLAG_NONE, 0};
    return SUCCEEDED(device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue_))) &&
           SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_))) &&
           (event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr)) != nullptr;
  }

  // A buffer of at least `size` bytes (a 256-byte multiple); an upload buffer gets `data`, zero-padded.
  ID3D12Resource* Buffer(D3D12_HEAP_TYPE type, size_t size, D3D12_RESOURCE_FLAGS flags,
                         const void* data = nullptr) const {
    D3D12_HEAP_PROPERTIES heap = {};
    heap.Type = type;
    D3D12_RESOURCE_DESC desc = {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = std::max<size_t>((size + 255) & ~size_t{255}, 256);
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags = flags;
    const D3D12_RESOURCE_STATES state = type == D3D12_HEAP_TYPE_UPLOAD     ? D3D12_RESOURCE_STATE_GENERIC_READ
                                        : type == D3D12_HEAP_TYPE_READBACK ? D3D12_RESOURCE_STATE_COPY_DEST
                                                                           : D3D12_RESOURCE_STATE_COMMON;
    ID3D12Resource* r = nullptr;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&r))))
      return nullptr;
    if (type == D3D12_HEAP_TYPE_UPLOAD) {
      void* mapped = nullptr;
      r->Map(0, nullptr, &mapped);
      const size_t written = data ? size : 0;
      if (written) memcpy(mapped, data, written);
      memset(static_cast<uint8_t*>(mapped) + written, 0, desc.Width - written);
      r->Unmap(0, nullptr);
    }
    return r;
  }

  // A buffer for acceleration structures (created in, and always in, RAYTRACING_ACCELERATION_STRUCTURE state).
  ID3D12Resource* Accel(size_t size) const {
    D3D12_HEAP_PROPERTIES heap = {};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc = {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = std::max<size_t>((size + 255) & ~size_t{255}, 256);
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    ID3D12Resource* r = nullptr;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                               D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, nullptr,
                                               IID_PPV_ARGS(&r))))
      return nullptr;
    return r;
  }

  ID3D12Resource* Upload(const void* data, size_t size) const {
    return Buffer(D3D12_HEAP_TYPE_UPLOAD, size, D3D12_RESOURCE_FLAG_NONE, data);
  }
  template <class T>
  ID3D12Resource* Upload(const std::vector<T>& values) const {
    return Upload(values.data(), values.size() * sizeof(T));
  }

  // A default-heap buffer (COMMON between submissions, as the game's static buffers are) of `offset` + `size` bytes,
  // `data` at `offset` and zeros before it.
  ID3D12Resource* Default(const void* data, size_t size, size_t offset = 0,
                          D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE) {
    ID3D12Resource* r = Buffer(D3D12_HEAP_TYPE_DEFAULT, offset + size, flags);
    std::vector<uint8_t> bytes(offset + size, 0);
    if (size != 0) memcpy(bytes.data() + offset, data, size);
    ID3D12Resource* staging = Upload(bytes);
    Run([&](ID3D12GraphicsCommandList* list) { list->CopyBufferRegion(r, 0, staging, 0, bytes.size()); });
    staging->Release();
    return r;
  }

  // A default-heap buffer for unordered access, every byte `fill`.
  ID3D12Resource* Uav(size_t size, uint8_t fill = 0) {
    ID3D12Resource* r = Buffer(D3D12_HEAP_TYPE_DEFAULT, size, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    std::vector<uint8_t> pattern(static_cast<size_t>(r->GetDesc().Width), fill);
    ID3D12Resource* staging = Upload(pattern);
    Run([&](ID3D12GraphicsCommandList* list) { list->CopyBufferRegion(r, 0, staging, 0, pattern.size()); });
    staging->Release();
    return r;
  }

  // A fresh direct command list and its allocator, the list open for recording.
  void NewList(ID3D12CommandAllocator** allocator, ID3D12GraphicsCommandList** list) const {
    if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(allocator))))
      FailQueue("allocator");
    if (FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, *allocator, nullptr, IID_PPV_ARGS(list))))
      FailQueue("command list");
  }

  // Records with `record` into a fresh command list, runs it and waits for it.
  void Run(const std::function<void(ID3D12GraphicsCommandList*)>& record) {
    ID3D12CommandAllocator* allocator = nullptr;
    ID3D12GraphicsCommandList* list = nullptr;
    NewList(&allocator, &list);
    record(list);
    if (FAILED(list->Close())) FailQueue("Close");
    ID3D12CommandList* lists[] = {list};
    queue_->ExecuteCommandLists(1, lists);
    WaitIdle();
    list->Release();
    allocator->Release();
  }

  // Waits for everything submitted to the queue so far. A device lost in it ends the test here, with the operation the
  // GPU stopped at: whatever came after would fail, or crash, somewhere else (2026-12-25).
  void WaitIdle() {
    if (FAILED(queue_->Signal(fence_, ++fence_value_))) FailQueue("Signal");
    if (FAILED(fence_->SetEventOnCompletion(fence_value_, event_))) FailQueue("SetEventOnCompletion");
    if (WaitForSingleObject(event_, 60000) != WAIT_OBJECT_0) FailQueue("fence wait");
    const auto completed = fence_->GetCompletedValue();
    if (completed == UINT64_MAX || completed < fence_value_ || FAILED(device->GetDeviceRemovedReason()))
      FailQueue("completion");
  }
  [[noreturn]] void FailQueue(const char* operation) const {
    std::printf("FAIL: GPU queue %s failed or timed out\n", operation);
    if (FAILED(device->GetDeviceRemovedReason())) std::printf("%s\n", gpu_crash::Report(device, describe).c_str());
    std::fflush(stdout);
    std::_Exit(3);
  }
  gpu_crash::Describe describe;  // for that report: what the test knows of an address (Manager::DescribeAddress)

  // `size` bytes of a default-heap buffer from `offset` (zeros past its end or when the readback fails).
  std::vector<uint8_t> Read(ID3D12Resource* buffer, size_t size, uint64_t offset = 0) {
    std::vector<uint8_t> bytes(size);
    const uint64_t width = buffer->GetDesc().Width;
    const size_t available = std::min<size_t>(size, static_cast<size_t>(width - std::min(offset, width)));
    if (size > available) std::printf("  (read of %zu bytes past the buffer's %zu)\n", size, available);
    ID3D12Resource* readback = Buffer(D3D12_HEAP_TYPE_READBACK, available, D3D12_RESOURCE_FLAG_NONE);
    Run([&](ID3D12GraphicsCommandList* list) { list->CopyBufferRegion(readback, 0, buffer, offset, available); });
    void* mapped = nullptr;
    D3D12_RANGE range = {0, available};
    if (FAILED(readback->Map(0, &range, &mapped)) || mapped == nullptr) {
      std::printf("  (readback failed: device removed?)\n");
      readback->Release();
      return bytes;
    }
    memcpy(bytes.data(), mapped, available);
    D3D12_RANGE none = {0, 0};
    readback->Unmap(0, &none);
    readback->Release();
    return bytes;
  }
  template <class T>
  std::vector<T> ReadArray(ID3D12Resource* buffer, size_t count) {
    const std::vector<uint8_t> bytes = Read(buffer, count * sizeof(T));
    std::vector<T> values(count);
    if (count != 0) memcpy(values.data(), bytes.data(), count * sizeof(T));
    return values;
  }

  // Errors (and corruption) the debug layer stored so far; prints the first few.
  UINT64 DebugErrors() const {
    UINT64 errors = 0;
    if (info_ == nullptr) return 0;
    for (UINT64 i = 0; i < info_->GetNumStoredMessages(); ++i) {
      SIZE_T size = 0;
      info_->GetMessage(i, nullptr, &size);
      std::vector<char> buffer(size);
      auto* message = reinterpret_cast<D3D12_MESSAGE*>(buffer.data());
      info_->GetMessage(i, message, &size);
      if (message->Severity <= D3D12_MESSAGE_SEVERITY_ERROR) {
        ++errors;
        if (errors <= 5) std::printf("debug layer: %s\n", message->pDescription);
      }
    }
    return errors;
  }

 private:
  ID3D12InfoQueue* info_ = nullptr;
  ID3D12CommandQueue* queue_ = nullptr;
  ID3D12Fence* fence_ = nullptr;
  HANDLE event_ = nullptr;
  UINT64 fence_value_ = 0;
};

}  // namespace ff7rt::test
