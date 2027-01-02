// Independent D3D12 test for descriptor lifetimes. Uses synthetic buffers only.
// SPDX-License-Identifier: MIT
#include <d3d12sdklayers.h>
#include <d3dcompiler.h>

#include <array>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

#include "capture/leaf_shadow.hpp"

using namespace ff7rt::leaf;
using Microsoft::WRL::ComPtr;

void Expect(bool ok, const char* text) {
  if (!ok) throw std::runtime_error(text);
}
void Check(HRESULT hr) {
  if (FAILED(hr)) {
    char line[64]{};
    std::snprintf(line, sizeof(line), "D3D error 0x%08x", static_cast<unsigned>(hr));
    throw std::runtime_error(line);
  }
}
void CpuTest() {
  using B = Book<3, 2, 8>;
  B b;
  uint32_t saved[B::slots]{};
  auto write = [&](uint64_t name, uint32_t value, ViewKind kind = ViewKind::srv) {
    b.Write(name, kind, [&](uint32_t slot) {
      Expect(slot < B::slots, "slot range");
      saved[slot] = value;
    });
  };
  auto read = [&](uint32_t heap, uint32_t offset, uint32_t value, Issue want = Issue::ok) {
    uint32_t result = UINT32_MAX;
    const auto code = b.Lookup(heap, offset, ViewKind::srv, result);
    Expect(code == want, "wrong decision");
    if (code == Issue::ok) Expect(result < B::slots && saved[result] == value, "wrong snapshot");
    else Expect(result == UINT32_MAX, "exposed a rejected slot");
  };
  write(8, 101);
  write(16, 102);
  b.Publish(1, 0, 2, 8, 8);
  read(1, 0, 101);
  read(1, 1, 102);
  write(8, 111);
  read(1, 0, 101);
  b.Publish(1, 2, 1, 8, 8);
  read(1, 2, 111);
  write(8, 112);
  read(1, 0, 0, Issue::tooOld);
  read(1, 2, 111);
  write(16, 0, ViewKind::absent);
  read(1, 1, 102);
  b.Publish(1, 3, 1, 16, 8);
  read(1, 3, 0, Issue::wrongKind);
  write(16, 88);
  read(1, 3, 0, Issue::wrongKind);
  read(1, 2, 0, Issue::tooOld);
  b.Publish(2, 0, 1, 16, 8);
  read(2, 0, 88);
  read(1, 1, 0, Issue::unknownCopy);
  b.Publish(2, 8, 1, 8, 8);
  read(2, 0, 0, Issue::unknownCopy);
  b.Publish(2, 8, 1, 0, 8);
  read(2, 8, 0, Issue::unknownCopy);
  b.Publish(2, 7, 1, 24, 8);
  read(2, 7, 0, Issue::unknownView);
  write(24, 91);
  read(2, 7, 0, Issue::tooOld);
  write(32, 77);
  read(1, 2, 0, Issue::noSpace);
  std::puts("CPU: range, overwrite, expiry, invalidation, heap identity, collision and exhaustion passed.");
}
void GpuTest() {
  ComPtr<ID3D12Debug> debug;
  Check(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)));
  debug->EnableDebugLayer();
  ComPtr<ID3D12Debug1> validation;
  Check(debug.As(&validation));
  validation->SetEnableGPUBasedValidation(true);
  ComPtr<ID3D12Device> d;
  Check(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&d)));
  ComPtr<ID3D12InfoQueue> info;
  Check(d.As(&info));
  {
    Shadow s;
    Expect(s.Start(d.Get()), "CPU heap");
    auto heap = [&](bool visible) {
      ComPtr<ID3D12DescriptorHeap> result;
      D3D12_DESCRIPTOR_HEAP_DESC desc{
          Shadow::type, 4, visible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
      Check(d->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&result)));
      return result;
    };
    auto cpu = heap(false), game = heap(true), other = heap(true), mine = heap(true);
    auto buffer = [&](D3D12_HEAP_TYPE mem, D3D12_RESOURCE_STATES state, bool uav = false) {
      ComPtr<ID3D12Resource> result;
      D3D12_HEAP_PROPERTIES props{mem};
      D3D12_RESOURCE_DESC desc{};
      desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
      desc.Width = 16;
      desc.Height = desc.SampleDesc.Count = 1;
      desc.DepthOrArraySize = desc.MipLevels = 1;
      desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
      if (uav) desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
      Check(d->CreateCommittedResource(&props, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&result)));
      return result;
    };
    auto a = buffer(D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    auto b = buffer(D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    auto c = buffer(D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    auto out = buffer(D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, true);
    auto back = buffer(D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    auto poison = buffer(D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, true);
    auto fill = [](ID3D12Resource* x, uint32_t value) {
      void* mapped = nullptr;
      Check(x->Map(0, nullptr, &mapped));
      std::memcpy(mapped, &value, 4);
      x->Unmap(0, nullptr);
    };
    fill(a.Get(), 105);
    fill(b.Get(), 706);
    fill(c.Get(), 999);
    const auto step = s.step;
    auto handle = [&](uint32_t index) {
      return Shadow::Cpu{cpu->GetCPUDescriptorHandleForHeapStart().ptr + uint64_t{step} * index};
    };
    auto srv = [&](uint32_t i, ID3D12Resource* src) {
      D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
      desc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
      desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
      desc.Format = DXGI_FORMAT_R32_UINT;
      desc.Buffer.NumElements = 4;
      d->CreateShaderResourceView(src, &desc, handle(i));
      s.Written(cpu.Get(), i, 1, 1000ull + i * step, ViewKind::srv);
    };
    auto uav = [&](ID3D12Resource* target) {
      D3D12_UNORDERED_ACCESS_VIEW_DESC desc{};
      desc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
      desc.Format = DXGI_FORMAT_R32_UINT;
      desc.Buffer.NumElements = 4;
      d->CreateUnorderedAccessView(target, nullptr, &desc, handle(2));
      s.Written(cpu.Get(), 2, 1, 1000ull + 2 * step, ViewKind::uav);
    };
    srv(0, a.Get());
    srv(1, b.Get());
    uav(out.Get());
    auto id = s.Name(game.Get(), true);
    Expect(id && s.Name(game.Get(), false) == id && s.Name(other.Get(), true) != id, "heap names");
    s.book.Publish(id, 0, 3, 1000, step);
    d->CopyDescriptorsSimple(3, game->GetCPUDescriptorHandleForHeapStart(), handle(0), Shadow::type);
    // Overwrite both original CPU SRVs and the UAV, then release the entire CPU heap.
    srv(0, c.Get());
    srv(1, c.Get());
    uav(poison.Get());
    cpu.Reset();
    auto start = game->GetGPUDescriptorHandleForHeapStart().ptr;
    const Shadow::Gpu views[3] = {{start}, {start + step}, {start + 2 * step}};
    const auto dst = mine->GetCPUDescriptorHandleForHeapStart();
    uint32_t at = 0;
    Visible visible;
    visible.Reset();
    UINT indices[3]{};
    Expect(s.Transfer(other.Get(), views, 3, true, dst, visible, 4, indices, at) == Issue::differentHeap, "wrong heap");
    Expect(s.Transfer(game.Get(), views, 3, false, dst, visible, 4, indices, at) == Issue::wrongKind && at == 2,
           "wrong UAV");
    Expect(s.Transfer(game.Get(), views, 3, true, dst, visible, 4, indices, at) == Issue::ok, "transfer");
    Expect(visible.used == 3 && indices[0] == 0 && indices[1] == 1 && indices[2] == 2, "initial allocation");
    Expect(s.Transfer(game.Get(), views, 3, true, dst, visible, 4, indices, at) == Issue::ok && visible.used == 3,
           "repeated tables must not consume slots");
    D3D12_DESCRIPTOR_RANGE ranges[2] = {{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, 0},
                                        {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, 2}};
    D3D12_ROOT_PARAMETER param{};
    param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    param.DescriptorTable = {2, ranges};
    D3D12_ROOT_SIGNATURE_DESC rootDesc{1, &param};
    ComPtr<ID3DBlob> blob, cs, errors;
    Check(D3D12SerializeRootSignature(&rootDesc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors));
    ComPtr<ID3D12RootSignature> root;
    Check(d->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)));
    const char shader[] =
        "Buffer<uint> a:register(t0);Buffer<uint> b:register(t1);RWBuffer<uint> dst:register(u0);"
        "[numthreads(1,1,1)]void main(){dst[0]=a[0];dst[1]=b[0];dst[2]=a[0]*1000+b[0];dst[3]=123;}";
    Check(D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "main", "cs_5_1", 0, 0, &cs, &errors));
    D3D12_COMPUTE_PIPELINE_STATE_DESC psoDesc{};
    psoDesc.pRootSignature = root.Get();
    psoDesc.CS = {cs->GetBufferPointer(), cs->GetBufferSize()};
    ComPtr<ID3D12PipelineState> pso;
    Check(d->CreateComputePipelineState(&psoDesc, IID_PPV_ARGS(&pso)));
    ComPtr<ID3D12CommandQueue> queue;
    D3D12_COMMAND_QUEUE_DESC q{};
    Check(d->CreateCommandQueue(&q, IID_PPV_ARGS(&queue)));
    ComPtr<ID3D12CommandAllocator> alloc;
    Check(d->CreateCommandAllocator(q.Type, IID_PPV_ARGS(&alloc)));
    ComPtr<ID3D12GraphicsCommandList> list;
    Check(d->CreateCommandList(0, q.Type, alloc.Get(), pso.Get(), IID_PPV_ARGS(&list)));
    ID3D12DescriptorHeap* heaps[] = {mine.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootSignature(root.Get());
    list->SetComputeRootDescriptorTable(0, mine->GetGPUDescriptorHandleForHeapStart());
    list->Dispatch(1, 1, 1);
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {out.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                          D3D12_RESOURCE_STATE_COPY_SOURCE};
    list->ResourceBarrier(1, &barrier);
    list->CopyResource(back.Get(), out.Get());
    Check(list->Close());
    ID3D12CommandList* lists[] = {list.Get()};
    ComPtr<ID3D12Fence> fence;
    Check(d->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    queue->ExecuteCommandLists(1, lists);
    Check(queue->Signal(fence.Get(), 1));
    Check(fence->SetEventOnCompletion(1, nullptr));
    // Publish a new version using the old CPU handle keys. The first list
    // must still read its original table on a second submission.
    s.book.Publish(id, 0, 3, 1000, step);
    Expect(s.Transfer(game.Get(), views, 3, true, dst, visible, 4, indices, at) == Issue::noSpace && visible.used == 3,
           "partial allocation on exhaustion");
    Expect(s.Transfer(game.Get(), views, 1, false, dst, visible, 4, indices, at) == Issue::ok && visible.used == 4 &&
               indices[0] == 3,
           "overwrite aliased the original SRV");
    game.Reset();
    queue->ExecuteCommandLists(1, lists);
    Check(queue->Signal(fence.Get(), 2));
    Check(fence->SetEventOnCompletion(2, nullptr));
    Check(d->GetDeviceRemovedReason());
    std::array<uint32_t, 4> got{};
    void* map = nullptr;
    Check(back->Map(0, nullptr, &map));
    std::memcpy(got.data(), map, 16);
    back->Unmap(0, nullptr);
    std::printf("After source heap destruction: %u %u %u %u\n", got[0], got[1], got[2], got[3]);
    Expect(got == std::array<uint32_t, 4>{105, 706, 105706, 123}, "stale descriptor");
  }
  int warnings = 0;
  for (UINT64 i = 0; i < info->GetNumStoredMessagesAllowedByRetrievalFilter(); ++i) {
    SIZE_T bytes = 0;
    Check(info->GetMessage(i, nullptr, &bytes));
    std::vector<char> mem(bytes);
    auto* m = reinterpret_cast<D3D12_MESSAGE*>(mem.data());
    Check(info->GetMessage(i, m, &bytes));
    if (m->Severity <= D3D12_MESSAGE_SEVERITY_WARNING) {
      std::puts(m->pDescription);
      ++warnings;
    }
  }
  Expect(!warnings, "D3D12 warning or error");
  std::puts("GPU validation passed with no warnings or errors.");
}
int main() {
  try {
    CpuTest();
    GpuTest();
    return 0;
  } catch (const std::exception& e) {
    std::puts(e.what());
    return 1;
  }
}
