// SPDX-License-Identifier: MIT
#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include "gpu_completion.hpp"

namespace ff7r::gpu {

struct Markers {
  Completion progress;
  Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
  const volatile uint32_t* words = nullptr;

  bool Initialize(ID3D12GraphicsCommandList* list) {
    if (words) return true;
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    if (FAILED(list->GetDevice(IID_PPV_ARGS(&device)))) return false;
    D3D12_FEATURE_DATA_D3D12_OPTIONS3 options{};
    const auto flag = list->GetType() == D3D12_COMMAND_LIST_TYPE_DIRECT ? D3D12_COMMAND_LIST_SUPPORT_FLAG_DIRECT
                                                                        : D3D12_COMMAND_LIST_SUPPORT_FLAG_COMPUTE;
    if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS3, &options, sizeof(options))) ||
        !(options.WriteBufferImmediateSupportFlags & flag))
      return false;
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = Completion::kSlots * sizeof(uint32_t);
    desc.Height = desc.SampleDesc.Count = 1;
    desc.DepthOrArraySize = desc.MipLevels = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    void* data = nullptr;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
                                               nullptr, IID_PPV_ARGS(&buffer))) ||
        FAILED(buffer->Map(0, nullptr, &data)))
      return false;
    words = static_cast<const volatile uint32_t*>(data);
    return true;
  }

  void Poll() {
    if (words) progress.Poll(words);
  }
};

// Keep the recording alive through the last GPU use, including early returns.
// The caller serializes Begin and Poll. Each command list is submitted once.
struct MarkRecording {
  MarkRecording() = default;
  MarkRecording(const MarkRecording&) = delete;
  MarkRecording& operator=(const MarkRecording&) = delete;
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList2> list;
  D3D12_WRITEBUFFERIMMEDIATE_PARAMETER stamp{};

  bool Begin(Markers& markers, ID3D12GraphicsCommandList* commands) {
    if (FAILED(commands->QueryInterface(IID_PPV_ARGS(&list))) || !markers.Initialize(commands)) return false;
    stamp.Value = markers.progress.Begin();
    if (!stamp.Value) return false;
    const auto slot = (stamp.Value - 1) % Completion::kSlots;
    stamp.Dest = markers.buffer->GetGPUVirtualAddress() + sizeof(uint32_t) * slot;
    return true;
  }

  ~MarkRecording() {
    if (!stamp.Value) return;
    const auto after = D3D12_WRITEBUFFERIMMEDIATE_MODE_MARKER_OUT;
    list->WriteBufferImmediate(1, &stamp, &after);
  }
};

// A circular readback advances in recording order. Neither the reader nor the next
// writer may touch the bytes while the previous copy is outstanding. Caller holds the pass lock.
template <uint32_t Slots>
struct ReadbackRing {
  Markers markers;
  uint32_t tickets[Slots]{};
  bool Ready(uint64_t record) {
    markers.Poll();
    const auto ticket = tickets[record % Slots];
    return markers.progress.Retired(ticket, ticket);
  }
  bool Begin(uint64_t record, ID3D12GraphicsCommandList* list, MarkRecording& end) {
    if (!Ready(record) || !end.Begin(markers, list)) return false;
    tickets[record % Slots] = end.stamp.Value;
    return true;
  }
};

// Call under the producer lock. An acquire transfers one COM reference.
// Older DLLs cannot signal consumption. Keep one generation for them and
// decline subsequent sizes until device shutdown. Tests borrow synchronously.
enum class TextureAccess { kAcquire, kLegacy, kTest };
struct TextureExport {
  Microsoft::WRL::ComPtr<ID3D12Resource> legacy;

  ID3D12Resource* Get(ID3D12Resource* resource, TextureAccess access) {
    if (!resource) return nullptr;
    if (access == TextureAccess::kAcquire) resource->AddRef();
    if (access == TextureAccess::kLegacy) {
      if (!legacy) legacy = resource;
      if (legacy.Get() != resource) return nullptr;
    }
    return resource;
  }
};

// The pass mutex protects each pool. Allocate readback banks lazily. A
// completed ticket drops only its own references, even after a resize.
template <uint32_t Banks = 1>
class ResourcePool {
  struct Use {
    Microsoft::WRL::ComPtr<ID3D12Resource> first, second, third, fourth;
    uint32_t descriptor = UINT32_MAX;
  };
  struct Bank {
    Markers markers;
    RecordingPins<Use> pins;

    void Collect() {
      if (!markers.progress.outstanding) return;
      markers.Poll();
      pins.Collect(markers.progress);
    }
  };
  Bank banks[Banks];

 public:
  bool Pin(MarkRecording& recording, ID3D12GraphicsCommandList* list, ID3D12Resource* first,
           ID3D12Resource* second = nullptr, ID3D12Resource* third = nullptr, uint32_t descriptor = UINT32_MAX,
           ID3D12Resource* fourth = nullptr) {
    if (!list || !first) return false;
    for (auto& bank : banks) {
      bank.Collect();
      if (bank.markers.progress.Full()) continue;
      if (!recording.Begin(bank.markers, list)) return false;
      bank.pins.Pin(recording.stamp.Value, {first, second, third, fourth, descriptor});
      return true;
    }
    return false;
  }

  void Collect() {
    for (auto& bank : banks) bank.Collect();
  }

  uint32_t FreeDescriptor(uint32_t count) {
    Collect();
    uint32_t slot = 0;
    while (slot < count && DescriptorBusy(slot)) ++slot;
    return slot;
  }

  bool DescriptorBusy(uint32_t index) const {
    for (const auto& bank : banks)
      for (const auto& use : bank.pins.slots)
        if (use.descriptor == index) return true;
    return false;
  }
};

}  // namespace ff7r::gpu
