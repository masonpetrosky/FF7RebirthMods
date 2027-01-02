// Exercise the capture callbacks on real queues, with one native failure at a time.
// SPDX-License-Identifier: MIT

#include <wrl/client.h>

#include <array>

#include "capture/capture_internal.hpp"
#include "fake_frames.hpp"
#include "geometry/foliage_pose.hpp"

namespace ff7rt::capture {
using Microsoft::WRL::ComPtr;

struct SubmissionTest {
  using Fault = Manager::Impl::Fault;
  test::Gpu& gpu;
  test::Checks& check;
  Manager manager;
  Manager::Impl& state = *manager.impl_;
  ID3D12CommandQueue* queue = gpu.queue();

  void Inject(Fault fault, ID3D12CommandQueue* target = nullptr) {
    check(state.fault == Fault::None, "previous fault not reached");
    state.fault = fault;
    state.fault_queue = target;
  }

  void ExpectFault() { check(state.fault == Fault::None, "injected failure not reached"); }

  bool Start() {
    std::string error;
    const bool ok = manager.Initialize(gpu.device, test::FakeSettings(), &error);
    check(ok, "initialize capture after failure: " + error);
    return ok;
  }

  // A real GPU copy and timing readback go through the same close, pre-submit,
  // post-submit and present calls as a light pass. Only its capture slot keeps
  // the source alive while a CPU-controlled fence holds the queue.
  void DelayedCopy(ID3D12CommandQueue* other) {
    ComPtr<ID3D12Fence> gate;
    if (FAILED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate)))) {
      check(false, "create hold fence");
      return;
    }
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    gpu.NewList(&allocator, &list);
    ListWork work, probe;
    const auto upload = manager.ReserveUpload(&work, 1);
    if (!upload.generation) {
      check(false, "reserve first upload");
      return;
    }
    const auto index = work.records.front();
    constexpr uint32_t expected = 0x321fed;
    struct Source : mesh_views::Trace {
      ComPtr<ID3D12Resource> buffer;
    };
    auto source = std::make_shared<Source>();
    source->buffer.Attach(gpu.Upload(&expected, sizeof(expected)));
    std::weak_ptr<Source> alive = source;
    state.slots_[index].views = source;
    ComPtr<ID3D12Resource> result;
    result.Attach(gpu.Buffer(D3D12_HEAP_TYPE_READBACK, sizeof(expected), D3D12_RESOURCE_FLAG_NONE));
    // Exercise the production scene gather and TLAS build without external game assets.
    manager.SetSceneOn(true);
    Manager::SceneView scene{};
    std::string why;
    const auto tables = state.free_table_regions_.size();
    const bool built = manager.AtLightDraw(list.Get(), &work, 0, 1234, &scene, &why, Manager::kDirectLight);
    check(built && scene.tlas && state.free_table_regions_.size() + 1 == tables, "scene build: " + why);
    list->CopyBufferRegion(result.Get(), 0, source->buffer.Get(), 0, sizeof(expected));
    manager.AtPassDone(list.Get(), &work);
    manager.AtClose(list.Get(), &work);
    source.reset();
    if (FAILED(list->Close())) {
      check(false, "close timed list");
      manager.AtReset(&work);
      return;
    }
    const auto count = work.records.size();
    const auto before = state.stats_.processed;
    const auto scenes = state.stats_.scenes_counted;
    const auto frame = state.frame_;
    Submission pending;
    manager.AtExecute(queue, &work, &pending);
    manager.AtExecute(queue, &work, &pending);
    manager.AtReset(&work);
    manager.FinishExecute(other, &pending);
    manager.AtPresent();
    check(state.preparing_ == 1 && state.frame_ == frame && !manager.RetainUpload(&probe, upload),
          "duplicate pre-submit or foreign queue published the upload");
    if (FAILED(queue->Wait(gate.Get(), 1))) {
      check(false, "hold test queue");
      return;
    }
    ID3D12CommandList* lists[] = {list.Get()};
    queue->ExecuteCommandLists(1, lists);
    Inject(Fault::Frequency, queue);
    manager.FinishExecute(queue, &pending);
    ExpectFault();
    manager.FinishExecute(queue, &pending);
    check(!state.preparing_ && !state.queues_[queue].frequency && manager.RetainUpload(&probe, upload),
          "missing frequency blocked publication or duplicate post-submit underflowed");
    manager.AtReset(&probe);
    for (auto fault : {Fault::CreateFence, Fault::Signal, Fault::Signal}) {
      Inject(fault, queue);
      manager.AtPresent();
      ExpectFault();
      const auto& q = state.queues_.at(queue);
      check(!q.value && q.submitted.size() == count && state.slots_[index].state == SlotState::kSubmitted &&
                !manager.ReserveUpload(&probe, 1).generation && !alive.expired(),
            "failed queue operation released or duplicated a submission");
    }
    manager.AtPresent();
    check(state.queues_.at(queue).value == 1 && state.slots_[index].state == SlotState::kInFlight,
          "signal retry did not cover the original batch");

    // A different queue must make progress even while this one is stalled.
    ListWork second;
    auto next = manager.ReserveUpload(&second, 2);
    check(next.generation && next.bank != upload.bank, "second queue reused a live bank");
    manager.AtExecute(other, &second);
    manager.AtPresent();
    const auto& q = state.queues_.at(other);
    if (q.fence && q.value) {
      for (int i = 0; i < 5000 && q.fence->GetCompletedValue() < q.value; ++i) Sleep(1);
    }
    for (uint32_t i = 0; i <= storage::kQuarantineFrames; ++i) manager.AtPresent();
    check(state.stats_.processed == before + 1 && state.stats_.late_slots &&
              !manager.ReserveUpload(&probe, 1).generation && !alive.expired(),
          "late slot recycled on timeout or other queue stalled");
    check(SUCCEEDED(gate->Signal(1)), "release test queue");
    gpu.WaitIdle();
    Inject(Fault::Removed, queue);
    manager.AtPresent();
    ExpectFault();
    check(state.free_table_regions_.size() + 1 == tables && state.stats_.scenes_counted == scenes,
          "scene table or readback retired on device removal");
    check(!alive.expired() && state.stats_.processed == before + 1 && !manager.ReserveUpload(&probe, 1).generation,
          "device removal sentinel treated as completion");
    manager.AtPresent();
    manager.AtPresent();
    check(state.free_table_regions_.size() == tables && state.stats_.scenes_counted == scenes + 1,
          "scene readback not retired exactly once");
    check(
        alive.expired() && state.stats_.processed == before + 1 + count && manager.ReserveUpload(&probe, 1).generation,
        "retry did not retire the exact batch once");
    manager.AtReset(&probe);
    void* mapped = nullptr;
    if (SUCCEEDED(result->Map(0, nullptr, &mapped))) {
      check(*static_cast<uint32_t*>(mapped) == expected, "delayed GPU copy lost its input");
      result->Unmap(0, nullptr);
    } else check(false, "read delayed GPU copy");
  }

  void OwnedLists() {
    auto& own = state.batch_own_;
    for (auto fault : {Fault::AllocatorReset, Fault::ListReset}) {
      Inject(fault, queue);
      check(!state.OpenOwnList(&own, queue), "reset failure exposed an open list");
      ExpectFault();
    }
    ListWork work;
    if (!state.OpenOwnList(&own, queue)) {
      check(false, "recreate list after failed reset");
      return;
    }
    const auto upload = manager.ReserveUpload(&work, 1);
    const auto cursor = own.next;
    const auto tables = state.free_table_regions_.size();
    Manager::SceneView scene{};
    std::string why;
    check(manager.AtLightDraw(own.list, &work, 0, 5678, &scene, &why), "build abandoned scene");
    manager.AtPassDone(own.list, &work);
    Inject(Fault::Close, queue);
    check(!state.SubmitOwnList(&own, queue, &work) && !work.HasWork() && own.next == cursor && !own.list,
          "failed close advanced the allocator or leaked work");
    ExpectFault();
    check(state.free_table_regions_.size() == tables, "failed close leaked scene tables");
    for (const auto& region : state.scenes_) check(region.view_key != 5678, "abandoned scene remained visible");
    check(upload.generation && manager.ReserveUpload(&work, 1).generation, "failed close held the upload");
    manager.AtReset(&work);
    // Even empty command lists consume their allocators until signalled.
    for (uint32_t i = 0; i < Manager::Impl::kOwnAllocators; ++i) {
      if (!state.OpenOwnList(&own, queue) || !state.SubmitOwnList(&own, queue, &work)) {
        check(false, "resubmit after failed close");
        return;
      }
    }
    Inject(Fault::Signal, queue);
    manager.AtPresent();
    ExpectFault();
    check(!state.OpenOwnList(&own, queue), "unsignalled allocator reused");
    manager.AtPresent();
    gpu.WaitIdle();
    Inject(Fault::Removed, queue);
    check(!state.OpenOwnList(&own, queue), "removed device allowed allocator reuse");
    ExpectFault();
    check(state.OpenOwnList(&own, queue) && state.SubmitOwnList(&own, queue, &work), "allocator ring did not recover");
    manager.AtPresent();
    gpu.WaitIdle();
    manager.AtPresent();
    check(state.queues_.at(queue).frequency != 0, "timestamp frequency not retried");
  }

  void Restart() {
    Submission stale;
    ListWork held, old, fresh;
    auto bank = manager.ReserveUpload(&held, 1);
    manager.AtExecute(queue, &held, &stale);
    manager.ReserveUpload(&old, 2);
    if (old.records.empty()) {
      check(false, "second upload missing before device teardown");
      return;
    }
    const auto reused = old.records.front();
    manager.Shutdown();
    manager.Shutdown();
    if (!Start()) return;
    state.next_slot_ = reused;
    const auto replacement = manager.ReserveUpload(&fresh, 1);
    manager.AtReset(&old);
    manager.FinishExecute(queue, &stale);
    manager.AtPresent();
    check(!state.preparing_ && replacement.generation && replacement.generation != bank.generation &&
              !manager.RetainUpload(&old, bank) && !manager.ReserveUpload(&old, 1).generation,
          "previous device callback touched a new recording");
    manager.AtReset(&fresh);
    manager.AtReset(&fresh);
    check(manager.ReserveUpload(&old, 1).generation != 0, "duplicate reset lost the bank");
    manager.AtReset(&old);
  }

  void FoliageAllocation() {
    D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
    if (FAILED(gpu.device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options))) ||
        options.TiledResourcesTier < D3D12_TILED_RESOURCES_TIER_2)
      return;
    auto settings = test::FakeSettings();
    // Three MiB holds one region's 58,214 triangles, but the second request must fail.
    settings.soup_mb = 3;
    auto used = [&] {
      return std::array<uint64_t, 5>{state.work_alloc_.in_use(), state.soup_alloc_.in_use(),
                                     state.records_alloc_.in_use(), state.blas_alloc_.in_use(),
                                     state.scratch_alloc_.in_use()};
    };
    const auto start = [&] {
      std::string error;
      const bool ok = manager.Initialize(gpu.device, settings, &error);
      check(ok && error.empty(), "lighting initialization with optional foliage " + error);
      return ok;
    };
    if (!start()) return;
    const auto baseline = used();
    manager.Shutdown();
    settings.foliage_wind = true;
    if (!start()) return;
    check(!state.settings_.foliage_wind && !state.foliage_stage_ && !state.foliage_pose_ && !state.foliage_root_,
          "incomplete foliage setup remained active");
    check(used() == baseline, "partial foliage allocation leaked space");
    bool explained = false;
    for (const auto& line : manager.Report())
      if (line.find("no room for the foliage wind poses") != std::string::npos) explained = true;
    check(explained, "missing reason for static foliage fallback");
    manager.Shutdown();
    settings.soup_mb = test::FakeSettings().soup_mb;
    if (!start()) return;
    check(state.settings_.foliage_wind && state.foliage_pose_ && state.foliage_stage_,
          "failed foliage setup prevented a later retry");
    uint64_t span = 0;
    for (UINT j = 0; j < 4; ++j) {
      const auto stride = state.foliage_scratch_[j];
      check(stride && stride % D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT == 0,
            "invalid wind scratch stride");
      span += uint64_t{stride} * foliage::kSlots[j];
    }
    for (const auto& region : state.foliage_)
      check(region.scratch.bytes >= span, "wind builds exceed their scratch reservation");
    manager.Shutdown();
  }

  void Run() {
    FoliageAllocation();
    Inject(Fault::InitialClose);
    std::string error;
    check(!manager.Initialize(gpu.device, test::FakeSettings(), &error) && !error.empty(),
          "initial close failure ignored");
    ExpectFault();
    if (!Start()) return;
    ComPtr<ID3D12CommandQueue> second;
    D3D12_COMMAND_QUEUE_DESC desc{};
    if (SUCCEEDED(gpu.device->CreateCommandQueue(&desc, IID_PPV_ARGS(&second)))) DelayedCopy(second.Get());
    else check(false, "create second queue");
    OwnedLists();
    Restart();
    manager.Shutdown();
  }
};
}  // namespace ff7rt::capture

void CheckSubmissionFailures(ff7rt::test::Gpu& gpu, ff7rt::test::Checks& check) {
  ff7rt::capture::SubmissionTest{gpu, check}.Run();
}
