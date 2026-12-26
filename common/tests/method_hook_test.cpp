// MethodHook (common/method_hook.hpp): ours in a class's method, for every object of it, and the class as it was after.
// SPDX-License-Identifier: MIT
#include "common/method_hook.hpp"

#include <cstdio>

namespace {

struct Counter {
  virtual int First(int x) { return x + 1; }
  virtual int Second(int x) { return x + 2; }
  virtual ~Counter() = default;
};

using Method = int (*)(Counter*, int);
ff7r::MethodHook<Method> g_hook;
int g_calls = 0;

int Ours(Counter* self, int x) {
  ++g_calls;
  return 100 + g_hook.original()(self, x);
}

int Another(Counter*, int) {
  return -1;
}

int g_failed = 0;
void Check(bool ok, const char* what) {
  printf("%s %s\n", ok ? "  ok  " : "FAILED", what);
  if (!ok) ++g_failed;
}

// The calls go through the table of methods: the compiler must not know the class.
Counter* volatile g_objects[2];

void Unload(Counter* object, void** slot) {
  constexpr auto name = L"method_hook_fixture.dll";
  HMODULE module = LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (module == nullptr) return Check(false, "load the test add-on");
  using Set = bool (*)(void*);
  const auto set = reinterpret_cast<Set>(GetProcAddress(module, "SetMethod"));
  if (set == nullptr || !set(object)) {
    FreeLibrary(module);
    return Check(false, "install the test add-on");
  }
  Check(g_objects[0]->Second(1) == 203, "a call goes through the test add-on");
  const auto kept = reinterpret_cast<Method>(*slot);
  Check(ff7r::game_code::WritePointer(slot, reinterpret_cast<void*>(&Another)), "a later overlay keeps the entry");
  if (!set(nullptr) || !FreeLibrary(module) || GetModuleHandleW(name) != nullptr)
    return Check(false, "unload the test add-on");
  MEMORY_BASIC_INFORMATION info{};
  const bool alive = VirtualQuery(reinterpret_cast<void*>(kept), &info, sizeof(info)) == sizeof(info) &&
                     info.State == MEM_COMMIT && info.AllocationBase != module;
  Check(g_objects[0]->Second(1) == -1 && alive && kept(object, 1) == 3,
        "after DLL unload the overlay still owns the slot and its saved entry forwards to the original");
}

}  // namespace

int main() {
  static Counter a, b;
  g_objects[0] = &a;
  g_objects[1] = &b;
  const auto second = [](int i) { return g_objects[i]->Second(1); };

  Check(!g_hook.Put(nullptr, 1, &Ours) && !g_hook.put(), "no object, no hook");
  g_hook.Remove();
  Check(second(0) == 3, "removing what was never put changes nothing");

  Check(g_hook.Put(&a, 1, &Ours) && g_hook.put(), "put into the second method");
  Check(second(0) == 103 && second(1) == 103 && g_calls == 2,
        "every object of the class calls ours, ours the original");
  Check(g_objects[0]->First(1) == 2 && g_calls == 2, "the method beside it is as it was");
  Check(g_hook.Put(&b, 1, &Ours) && second(0) == 103 && g_calls == 3, "a second time: once is enough");

  g_hook.Remove();
  Check(!g_hook.put() && second(0) == 3 && second(1) == 3 && g_calls == 3, "the class has its own method again");

  Check(g_hook.Put(&a, 1, &Ours) && second(0) == 103, "put again");
  void** const slot = *reinterpret_cast<void***>(&a) + 1;
  const auto saved = reinterpret_cast<Method>(*slot);
  Check(ff7r::game_code::WritePointer(slot, reinterpret_cast<void*>(&Another)), "another hook over ours");
  g_hook.Remove();
  Check(second(0) == -1, "what stands over ours is not taken out with it");
  Check(saved(&a, 1) == 3, "a later hook's saved entry now calls the original directly");
  Check(ff7r::game_code::WritePointer(slot, reinterpret_cast<void*>(saved)) && second(0) == 3,
        "the later hook can put back the entry it saved");
  if (g_failed) return 1;  // Never install over a still-active entry to ourselves.
  Check(g_hook.Put(&b, 1, &Ours) && second(1) == 103 && saved(&b, 1) == 3,
        "installing again leaves old entries pointing to the original");
  g_hook.Remove();
  Check(second(0) == 3, "removing the replacement leaves the original");
  Unload(&a, slot);

  printf(g_failed == 0 ? "PASS\n" : "FAIL (%d)\n", g_failed);
  return g_failed == 0 ? 0 : 1;
}
