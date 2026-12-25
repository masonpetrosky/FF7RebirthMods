// Holds video memory, so that the game beside it has what a smaller card would give it: vram_hog MIB SECONDS.
// Buffers of 256 MiB in video memory, of the highest residency priority and each in use twenty times a second: Windows
// takes from the others first. Prints its own and the card's numbers every five seconds. Ends by itself.
// SPDX-License-Identifier: MIT

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

using Microsoft::WRL::ComPtr;

int main(int argc, char** argv) {
  const uint64_t asked = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 0;
  const uint64_t seconds = argc > 2 ? std::strtoull(argv[2], nullptr, 10) : 0;
  if (asked < 256 || asked > 1u << 20 || seconds == 0 || seconds > 7200) {
    std::fprintf(stderr, "vram_hog MIB (256 and up) SECONDS (7200 at most)\n");
    return 2;
  }
  ComPtr<IDXGIFactory6> factory;
  ComPtr<IDXGIAdapter3> adapter;
  ComPtr<ID3D12Device1> device;
  if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))) ||
      FAILED(factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter))) ||
      FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)))) {
    std::fprintf(stderr, "no Direct3D 12 device\n");
    return 1;
  }
  DXGI_ADAPTER_DESC1 desc = {};
  adapter->GetDesc1(&desc);
  std::printf("%ls, %llu MB of its own\n", desc.Description,
              static_cast<unsigned long long>(desc.DedicatedVideoMemory >> 20));

  constexpr uint64_t kPiece = 256ull << 20;
  D3D12_HEAP_PROPERTIES heap = {};
  heap.Type = D3D12_HEAP_TYPE_DEFAULT;
  D3D12_RESOURCE_DESC buffer = {};
  buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  buffer.Width = kPiece;
  buffer.Height = buffer.DepthOrArraySize = buffer.MipLevels = 1;
  buffer.SampleDesc.Count = 1;
  buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  std::vector<ComPtr<ID3D12Resource>> held;
  for (uint64_t mb = 0; mb < asked; mb += 256) {
    ComPtr<ID3D12Resource> piece;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COMMON,
                                               nullptr, IID_PPV_ARGS(&piece))))
      break;
    ID3D12Pageable* page = piece.Get();
    const D3D12_RESIDENCY_PRIORITY priority = D3D12_RESIDENCY_PRIORITY_MAXIMUM;
    device->SetResidencyPriority(1, &page, &priority);
    held.push_back(piece);
  }
  std::printf("holding %zu MB of the %llu asked\n", held.size() * 256, static_cast<unsigned long long>(asked));

  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;
  ComPtr<ID3D12Fence> fence;
  D3D12_COMMAND_QUEUE_DESC copy_queue = {};
  copy_queue.Type = D3D12_COMMAND_LIST_TYPE_COPY;
  if (held.size() < 2 || FAILED(device->CreateCommandQueue(&copy_queue, IID_PPV_ARGS(&queue))) ||
      FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COPY, IID_PPV_ARGS(&allocator))) ||
      FAILED(
          device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COPY, allocator.Get(), nullptr, IID_PPV_ARGS(&list))) ||
      FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) {
    std::fprintf(stderr, "nothing to hold or no copy queue\n");
    return 1;
  }
  list->Close();
  HANDLE done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  uint64_t value = 0, next_line = 0;
  const uint64_t start = GetTickCount64();
  while (GetTickCount64() - start < seconds * 1000) {
    allocator->Reset();
    list->Reset(allocator.Get(), nullptr);
    for (size_t i = 0; i < held.size(); ++i)  // a buffer in COMMON becomes a copy's source or target by itself
      list->CopyBufferRegion(held[i].Get(), 65536 * (i % 2), held[(i + 1) % held.size()].Get(), 1u << 20, 65536);
    list->Close();
    ID3D12CommandList* lists[] = {list.Get()};
    queue->ExecuteCommandLists(1, lists);
    queue->Signal(fence.Get(), ++value);
    if (fence->GetCompletedValue() < value) {
      fence->SetEventOnCompletion(value, done);
      WaitForSingleObject(done, 10000);
    }
    if (const HRESULT lost = device->GetDeviceRemovedReason(); FAILED(lost)) {
      std::printf("the device was lost: 0x%08lX\n", static_cast<unsigned long>(lost));
      return 1;
    }
    if (const uint64_t at = (GetTickCount64() - start) / 1000; at >= next_line) {
      DXGI_QUERY_VIDEO_MEMORY_INFO info = {};
      adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info);
      std::printf("%llu s: budget %llu MB, in use %llu MB\n", static_cast<unsigned long long>(at),
                  static_cast<unsigned long long>(info.Budget >> 20),
                  static_cast<unsigned long long>(info.CurrentUsage >> 20));
      std::fflush(stdout);
      next_line = at + 5;
    }
    Sleep(50);
  }
  CloseHandle(done);
  return 0;
}
