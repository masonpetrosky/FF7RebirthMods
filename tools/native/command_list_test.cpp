// CPU checks for state passed from ReShade callbacks to Streamline or native D3D12 calls.
// SPDX-License-Identifier: MIT

#include <cstdio>
#include <thread>

#include "NpcMotion/src/command_lists.hpp"
#include "RayTracing/src/water/water_indirect.hpp"
#include "common/recent.hpp"
#include "common/root_buffer.hpp"

namespace {

int errors = 0;
void Check(bool ok, const char* what) {
  std::printf("%s: %s\n", ok ? "ok" : "FAIL", what);
  errors += !ok;
}

void UiAlpha() {
  npcmotion::CommandLists<int> lists;
  int list = 0, native = 0, wrapper = 0, first = 1, second = 2;
  int other = 0, other_native = 0;
  const auto last = lists.Add(&list, &native, &first);
  const auto newer = lists.Add(&other, &other_native, &second);
  Check(lists.Find(&native, newer).data == &first, "native address wins over the last bind");
  Check(lists.Find(&other, last).data == &second, "ReShade address wins over the last bind");
  Check(!lists.Find(&wrapper).data, "unknown list with no previous bind");
  {
    const auto read = lists.Find(&wrapper, last);
    Check(read.lock.owns_lock() && read.data == &first, "a wrapper can use the last bind under the read lock");
  }
  std::thread([&] { lists.Remove(&list, &native); }).join();
  Check(!lists.Find(&native).data, "another thread removed the native address");
  Check(!lists.Find(&list).data, "another thread removed the ReShade address");
  Check(!lists.Find(&wrapper, last).data, "another thread retired this thread's last bind");
  const auto replacement = lists.Add(&list, &native, &second);
  Check(!lists.Find(&wrapper, last).data, "reusing both addresses cannot resurrect a bind");
  Check(lists.Find(&wrapper, replacement).data == &second, "a fresh bind at the same address works");
}

struct List {
  int data = 0;
  template <typename T>
  T* create_private_data() {
    return &data;
  }
  template <typename T>
  void destroy_private_data() {}
};

void Water() {
  using Own = ff7r::OwnData<int>;
  List list, other;
  Own::Create(&list);
  const ff7rt::addon::WaterIndirect<List> armed{&list, 1, 2, 3, 4, Own::Generation()};
  auto pending = armed;
  const auto draw = [&] { return pending.Take(1, 2, 3, 4, Own::Generation()); };
  Check(draw() == &list && !draw(), "the matching water draw runs exactly once");
  pending = armed;
  pending.Cancel();
  Check(!draw(), "a later indirect callback cancels a blocked water draw");
  pending = armed;
  pending.Cancel(&other);
  Check(draw() == &list, "a different list closing leaves the pending draw alone");
  pending = armed;
  pending.Cancel(&list);
  Check(!draw(), "closing the list cancels a blocked water draw");
  for (int i = 1; i <= 4; ++i) {
    pending = armed;
    Check(!pending.Take(i == 1 ? 7 : 1, i == 2 ? 7 : 2, i == 3 ? 7 : 3, i == 4 ? 7 : 4, Own::Generation()) && !draw(),
          "a different list, buffer, offset or count consumes the pending draw without replaying it");
  }
  pending = armed;
  std::thread([&] {
    Own::Destroy(&list);
    Own::Create(&list);
  }).join();
  Check(!draw(), "a recycled list cannot consume the previous object's draw");
  Own::Destroy(&list);
}

}  // namespace

int main() {
  using namespace reshade::api;
  const auto resolve = [](const buffer_range& r) { return r.buffer.handle + r.offset; };
  const uint64_t address = 0x1122334455667788ull;
  for (auto type : {descriptor_type::buffer_shader_resource_view, descriptor_type::buffer_unordered_access_view,
                    descriptor_type::acceleration_structure}) {
    auto root = ff7r::RootBuffer::Decode({{}, 0, 0, 1, type, &address}, resolve);
    Check(root.address == address && root.range.buffer.handle == 0 && !root.opaque, "raw root GPU address");
  }
  const buffer_range range{{256}, 512, 1024};
  Check(ff7r::RootBuffer::Decode({{}, 0, 0, 1, descriptor_type::constant_buffer, &range}, resolve).address == 768,
        "CBV range offset");
  Check(ff7r::RootBuffer::Decode({}, resolve).opaque, "reject absent descriptor");
  UiAlpha();
  Water();
  std::puts(errors ? "FAIL" : "PASS");
  return errors ? 1 : 0;
}
