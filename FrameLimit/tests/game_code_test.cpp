// Checks the Frame Limit add-on's searches and changes (src/game_code.hpp) on the game's executable, mapped as an image
// the way Windows maps it for the game (none of its code runs): the three console variables, the engine limiter's load
// of t.MaxFPS, its redirection to the add-on's value and back, and the Streamline handler's vtable entry. Then the call
// counter routine on a vtable of its own: arguments and result pass through, and calls from several threads are all
// counted. Also that a changed limiter is refused.
// usage: game_code_test.exe [path to ff7rebirth_.exe]
// SPDX-License-Identifier: MIT

#include "game_code.hpp"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "adaptive_fg.hpp"
#include "dynamic_fg.hpp"

namespace code = framelimit::game_code;

namespace {

int g_failures = 0;

void Expect(bool ok, const char* what) {
  std::printf("%s: %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) ++g_failures;
}

template <size_t Size>
void TestRedirect() {
  uint8_t instruction[Size]{};
  code::Redirect<Size> redirect;
  Expect(redirect.Install(instruction, 123), "redirect installed");
  instruction[0] ^= 1;
  Expect(!redirect.Restore() && instruction[0] == 1, "another opcode survives unload");
  instruction[0] ^= 1;
  instruction[Size - 1] = 42;
  Expect(!redirect.Restore() && instruction[Size - 1] == 42, "another displacement survives unload");
  instruction[Size - 1] = 0;
  Expect(!redirect.Restore([](uint8_t*, size_t, int32_t) { return false; }) && redirect.site == instruction,
         "failed restore retains the original displacement and site");
  Expect(redirect.Restore() && !redirect.site && instruction[Size - 4] == 0, "restore retries successfully");
}

void TestAdaptive() {
  using namespace framelimit;
  Expect(AdaptiveCeiling(240, 237) == 216 && AdaptiveCeiling(144, 0) == 130 && AdaptiveCeiling(60, 50) == 50 &&
             AdaptiveCeiling(0, 0) == 0,
         "Adaptive FG leaves refresh headroom and honors a tighter limit");
  const auto capped = Predict(5, 1, 2, 144, 25);
  Expect(capped.rendered == 72 && capped.displayed == 144 && capped.score == 90 &&
             Predict(10, 1, 1, 144, 25).score > capped.score,
         "prefer 100 real frames to 72 real plus 72 generated");
  AdaptiveFg controller;
  auto sample = [&](double native, int weight = 25, int maximum = 6) {
    const auto frame = Predict(1000 / native, 1, controller.multiplier, 216, weight);
    controller.Sample(frame.displayed, frame.rendered, 1000 / native + GenerationMs(controller.multiplier, 1) - .4, 1,
                      maximum, 216, weight);
  };
  auto hold = [&](double fps, int weight = 25, int maximum = 6) {
    for (int i = 0; i < 18; ++i) sample(fps, weight, maximum);
    return controller.multiplier;
  };
  Expect(hold(125) == 1, "leave fast scenes at 1x");
  Expect(hold(113) == 2, "generate at 113 real FPS on 240 Hz");
  for (int i = 0; i < 18; ++i) sample(i % 2 ? 113 : 121);
  Expect(controller.multiplier == 2 && hold(121) == 1, "ignore rapid crossings, return to 1x on sustained 121 FPS");
  sample(40);
  Expect(controller.multiplier == 1, "no change on one slow window");
  Expect(hold(90) == 3, "more useful frames at 3x than 2x or a capped 4x");
  Expect(hold(35) == 6 && hold(125) == 1, "recover from a ceiling-limited high multiplier");
  Expect(hold(35, 25, 2) == 2, "respect a lower driver maximum");
  Expect(hold(60, 0) == 1 && hold(60, 100) > 1, "responsiveness and smoothness endpoints");
  const int before = controller.multiplier;
  for (int i = 0; i < 6; ++i) controller.Sample(120, 120, 0, 1, 6, 216, 25);
  Expect(controller.multiplier == before, "ignore reports while interpolation is suppressed");
  AdaptiveFg paced;
  paced.multiplier = 3;
  for (int i = 0; i < 8; ++i) paced.Sample(226, 75.3, 12.1, 1, 6, 226, 25, 3.45);
  Expect(paced.multiplier == 3, "don't bounce down when GPU timing excludes the submission gap");
  for (int i = 0; i < 6; ++i) paced.Sample(226, 75.3, 10.6, 1, 6, 226, 25, 3.4);
  Expect(paced.multiplier == 1, "use fresh GPU reports to leave a capped 3x");
  AdaptiveFg blind;
  blind.multiplier = 6;
  for (int i = 0; i < 6; ++i) blind.Sample(216, 216. / 6, 0, 1, 6, 216, 25);
  Expect(blind.multiplier < 6, "a missing timing report cannot trap the controller at a capped 6x");
  for (int i = 0; i < 28; ++i) {
    const auto frame = Predict(7, 1, blind.multiplier, 216, 25);
    blind.Sample(frame.displayed, frame.rendered, 0, 1, 6, 216, 25);
  }
  Expect(blind.multiplier == 1, "recover without driver timings");
}

std::string Hex(const uint8_t* p, size_t n) {
  std::string s;
  char b[4];
  for (size_t i = 0; i < n; ++i) {
    snprintf(b, sizeof(b), "%02X ", p[i]);
    s += b;
  }
  return s;
}

// A stand-in for HandleMaxTickRate: rcx = the handler, xmm1 = the desired tick rate, al = the result.
struct FakeHandler {
  void** vtable;
};
FakeHandler* g_seen_self = nullptr;
float g_seen_rate = 0.0f;
bool __fastcall FakeHandleMaxTickRate(FakeHandler* self, float rate) {
  g_seen_self = self;
  g_seen_rate = rate;
  return rate > 100.0f;
}
std::atomic<uint64_t> g_fake_calls{0};
bool __fastcall CountingHandleMaxTickRate(FakeHandler*, float) {
  g_fake_calls.fetch_add(1, std::memory_order_relaxed);
  return false;
}
using HandleFn = bool(__fastcall*)(FakeHandler*, float);

double Ms(LARGE_INTEGER a, LARGE_INTEGER b, LARGE_INTEGER f) {
  return 1000.0 * static_cast<double>(b.QuadPart - a.QuadPart) / static_cast<double>(f.QuadPart);
}

}  // namespace

int main(int argc, char** argv) {
  TestRedirect<code::kCallSize>();
  TestRedirect<code::kLimiterLoadSize>();
  TestAdaptive();
  using framelimit::DynamicTarget;
  Expect(DynamicTarget(true, 240, 237) == 144 && DynamicTarget(true, 360, 0) == 144,
         "Dynamic FG leaves headroom even with no fixed limit");
  Expect(
      DynamicTarget(true, 144, 141) == 108 && DynamicTarget(true, 120, 117) == 90 && DynamicTarget(true, 60, 57) == 45,
      "Dynamic FG follows a slower display");
  Expect(DynamicTarget(true, 240, 100) == 100, "Dynamic FG respects a lower limit");
  Expect(!DynamicTarget(false, 240, 237) && !DynamicTarget(true, 0, 237),
         "no Dynamic FG on unknown displays or when disabled");
  Expect(
      framelimit::Multiplier(51, 10) == 5 && framelimit::Multiplier(58, 10) == 6 && framelimit::Multiplier(90, 10) == 6,
      "counts up to six shown frames per rendered frame");
  const char* path = argc > 1 ? argv[1]
                              : "C:\\Program Files (x86)\\Steam\\steamapps\\common\\FINAL FANTASY VII "
                                "REBIRTH\\End\\Binaries\\Win64\\ff7rebirth_.exe";
  HMODULE module = LoadLibraryExA(path, nullptr, DONT_RESOLVE_DLL_REFERENCES);
  if (module == nullptr) {
    std::fprintf(stderr, "cannot map %s (error %lu)\n", path, GetLastError());
    return 2;
  }
  const code::Image image = code::Sections(module);
  std::printf("%s mapped at %p: .text %zu bytes, .rdata %zu, .data %zu\n", path, static_cast<void*>(image.base),
              image.text.size, image.rdata.size, image.data.size);
  LARGE_INTEGER f, t0, t1, t2, t3;
  QueryPerformanceFrequency(&f);

  // Console variables.
  QueryPerformanceCounter(&t0);
  const wchar_t* const names[3] = {L"t.MaxFPS", L"r.FrameGeneration.Method", L"rhi.SyncInterval"};
  uint8_t* objects[3];
  code::FindAutoVariables(image, names, 3, objects);
  QueryPerformanceCounter(&t1);
  for (int i = 0; i < 3; ++i)
    std::printf("      %-26ls object rva 0x%X\n", names[i], objects[i] ? image.Rva(objects[i]) : 0u);
  Expect(objects[0] && objects[1] && objects[2], "each console variable has exactly one registration");
  if (!objects[0]) return 1;
  float* const* max_fps = reinterpret_cast<float* const*>(objects[0] + code::kAutoVariableData);

  // The limiter's load.
  const std::vector<uint8_t*> loads = code::FindLoads(image, max_fps);
  for (uint8_t* p : loads) std::printf("      read of t.MaxFPS at rva 0x%X: %s\n", image.Rva(p), Hex(p, 18).c_str());
  Expect(loads.size() == 2, "t.MaxFPS's values are read in two places (GetMaxFPS, GetMaxTickRate)");
  uint8_t* const site = code::FindLimiterLoad(image, loads);
  QueryPerformanceCounter(&t2);
  Expect(site != nullptr, "exactly one of them is the limiter (vmovss xmm1, [rax + r9*4]; 0 < t.MaxFPS)");
  if (site == nullptr) return 1;
  std::printf("      limiter load at rva 0x%X\n", image.Rva(site));

  // The Streamline handler.
  void** const vtable = code::FindVtable(image, ".?AVFStreamlineMaxTickRateHandler@@");
  QueryPerformanceCounter(&t3);
  Expect(vtable != nullptr, "FStreamlineMaxTickRateHandler's vtable found from its type information");
  if (vtable != nullptr) {
    void* const handle = vtable[code::kHandleMaxTickRateSlot];
    std::printf("      vtable rva 0x%X, HandleMaxTickRate (slot %zu) rva 0x%X: %s\n", image.Rva(vtable),
                code::kHandleMaxTickRateSlot, image.Rva(handle), Hex(static_cast<uint8_t*>(handle), 12).c_str());
    Expect(image.text.Contains(handle), "the slot points into the game's code");
  }
  std::printf("      searches took %.0f ms (console variables), %.0f ms (loads), %.0f ms (vtable)\n", Ms(t0, t1, f),
              Ms(t1, t2, f), Ms(t2, t3, f));

  // Redirect the limiter's load to a value of the add-on's, and back.
  code::LimitValue value;
  Expect(code::MakeLimitValue(site, 118.5f, &value), "the add-on's value allocated near the limiter");
  int32_t disp = 0, original = 0;
  memcpy(&original, site + 3, 4);
  const bool reach = code::Displacement(site, code::kLimiterLoadSize, value.pointer, &disp);
  Expect(reach, "it is in reach of the load");
  if (reach) {
    std::printf(
        "      value page at %p (%+lld MB from the load)\n", static_cast<void*>(value.pointer),
        static_cast<long long>((reinterpret_cast<intptr_t>(value.pointer) - reinterpret_cast<intptr_t>(site)) >> 20));
    Expect(code::WriteDisplacement(site, code::kLimiterLoadSize, disp), "the load's displacement rewritten");
    const auto* loaded = reinterpret_cast<float* const*>(code::RipTarget(site, code::kLimiterLoadSize));
    Expect(loaded == value.pointer && *loaded == value.values && (*loaded)[0] == 118.5f && (*loaded)[1] == 118.5f,
           "the redirected load reads the add-on's value (118.5 for both threads)");
    value.Set(237.0f);
    Expect((*loaded)[0] == 237.0f && (*loaded)[1] == 237.0f, "a new value is read the same way");
    Expect(code::FindLimiterLoad(image, code::FindLoads(image, max_fps)) == nullptr,
           "a redirected load is no longer found as t.MaxFPS's (no second redirection)");
    Expect(code::WriteDisplacement(site, code::kLimiterLoadSize, original) &&
               code::RipTarget(site, code::kLimiterLoadSize) == reinterpret_cast<const uint8_t*>(max_fps),
           "the load put back reads t.MaxFPS again");
  }

  // A changed limiter is refused.
  {
    DWORD old;
    uint8_t* const tail = site + code::kLimiterLoadSize + 10;  // vcmpltss's imm8 predicate: 1 = less than
    VirtualProtect(tail, 1, PAGE_EXECUTE_READWRITE, &old);
    *tail = 2;  // less or equal
    Expect(code::FindLimiterLoad(image, loads) == nullptr, "a different comparison after the load is refused");
    *tail = 1;
    VirtualProtect(tail, 1, old, &old);
    Expect(code::FindLimiterLoad(image, loads) == site, "and found again once it is the game's");
  }

  // The real vtable entry can be replaced and put back.
  if (vtable != nullptr) {
    void* const handle = vtable[code::kHandleMaxTickRateSlot];
    code::CallCounter counter;
    Expect(code::MakeCallCounter(handle, &counter) && *counter.original == handle && counter.Count() == 0,
           "a call counter made for the game's HandleMaxTickRate");
    Expect(code::WritePointer(&vtable[code::kHandleMaxTickRateSlot], counter.code) &&
               vtable[code::kHandleMaxTickRateSlot] == counter.code,
           "the vtable entry (read-only data) points at the counter");
    Expect(code::WritePointer(&vtable[code::kHandleMaxTickRateSlot], handle) &&
               vtable[code::kHandleMaxTickRateSlot] == handle,
           "and back at the game's function");
  }

  // NVIDIA Reflex's mode: the call in HandleMaxTickRate, redirected to the switch and back.
  if (vtable != nullptr) {
    auto* const handle = static_cast<const uint8_t*>(vtable[code::kHandleMaxTickRateSlot]);
    code::ReflexSite rsite;
    const bool found = code::FindReflexModeCall(image, handle, &rsite);
    Expect(found, "Reflex's mode call found in HandleMaxTickRate, calling the frame generation check");
    if (found) {
      std::printf("      mode call at rva 0x%X, check at rva 0x%X, flags available rva 0x%X, enabled rva 0x%X\n",
                  image.Rva(rsite.call), image.Rva(rsite.check), image.Rva(rsite.available), image.Rva(rsite.enabled));
      code::ReflexSwitch sw;
      int32_t rdisp = 0, before = 0;
      memcpy(&before, rsite.call + 1, 4);
      Expect(code::MakeReflexSwitch(rsite.call, rsite.check, true, &sw) &&
                 code::Displacement(rsite.call, code::kCallSize, sw.code, &rdisp),
             "the switch allocated within reach of the call");
      Expect(code::WriteDisplacement(rsite.call, code::kCallSize, rdisp) &&
                 code::RipTarget(rsite.call, code::kCallSize) == sw.code,
             "the call goes to the switch");
      code::ReflexSite again;
      Expect(!code::FindReflexModeCall(image, handle, &again), "a redirected call is not found again");
      Expect(code::WriteDisplacement(rsite.call, code::kCallSize, before) &&
                 code::RipTarget(rsite.call, code::kCallSize) == rsite.check,
             "and goes to the game's check again once put back");
      // A changed check is refused.
      std::vector<uint8_t> copy(rsite.check, rsite.check + code::kCheckSize);
      copy[19] = 0x00;  // mov al, 0
      Expect(!code::IsReflexCheck(copy.data()) && code::IsReflexCheck(rsite.check),
             "a check that does not answer 1 is refused, the game's is accepted");
    }
  }

  // The switch on a check of its own: called the way HandleMaxTickRate calls the check.
  {
    using CheckFn = bool(__fastcall*)();
    static bool answer = false;
    const CheckFn fake = [] { return answer; };
    code::ReflexSwitch sw;
    Expect(code::MakeReflexSwitch(reinterpret_cast<const void*>(&main), reinterpret_cast<void*>(fake), false, &sw),
           "a switch for a stand-in check");
    const auto call = reinterpret_cast<CheckFn>(sw.code);
    answer = false;
    const bool off_false = call();
    answer = true;
    const bool off_true = call();
    sw.Set(true);
    answer = false;
    const bool on_false = call();
    sw.Set(false);
    const bool off_again = call();
    Expect(!off_false && off_true && on_false && !off_again,
           "off: the game's check decides (false, true); on: always true; off again: the check again");
  }

  // The counter on a vtable of its own: called the way the engine calls the handler.
  {
    void* fake_vtable[8] = {};
    fake_vtable[code::kHandleMaxTickRateSlot] = reinterpret_cast<void*>(&FakeHandleMaxTickRate);
    FakeHandler handler{fake_vtable};
    code::CallCounter counter;
    Expect(code::MakeCallCounter(fake_vtable[code::kHandleMaxTickRateSlot], &counter), "a counter for a stand-in");
    code::WritePointer(&fake_vtable[code::kHandleMaxTickRateSlot], counter.code);
    const auto call = [&](float rate) {
      return reinterpret_cast<HandleFn>(handler.vtable[code::kHandleMaxTickRateSlot])(&handler, rate);
    };
    const bool high = call(118.5f), low = call(60.0f);
    Expect(high && !low && g_seen_self == &handler && g_seen_rate == 60.0f && counter.Count() == 2,
           "the handler, the rate and the result pass through, and both calls are counted");

    void* counting_vtable[8] = {};
    counting_vtable[code::kHandleMaxTickRateSlot] = reinterpret_cast<void*>(&CountingHandleMaxTickRate);
    code::CallCounter threaded;
    code::MakeCallCounter(counting_vtable[code::kHandleMaxTickRateSlot], &threaded);
    code::WritePointer(&counting_vtable[code::kHandleMaxTickRateSlot], threaded.code);
    FakeHandler h{counting_vtable};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t)
      threads.emplace_back([&] {
        for (int i = 0; i < 250000; ++i) reinterpret_cast<HandleFn>(h.vtable[code::kHandleMaxTickRateSlot])(&h, 0.0f);
      });
    for (std::thread& t : threads) t.join();
    std::printf("      %llu calls counted, %llu reached the function\n",
                static_cast<unsigned long long>(threaded.Count()),
                static_cast<unsigned long long>(g_fake_calls.load()));
    Expect(threaded.Count() == 1000000 && g_fake_calls.load() == 1000000,
           "a million calls from four threads: every one counted and passed on");
  }

  FreeLibrary(module);
  std::printf("%s\n", g_failures == 0 ? "all checks passed" : "CHECKS FAILED");
  return g_failures == 0 ? 0 : 1;
}
