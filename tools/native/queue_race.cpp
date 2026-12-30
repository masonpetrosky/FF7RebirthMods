// Development add-on (not shipped): makes the game's rare crash at the start come every time, or only watches how near
// a start comes to it (StreamingFix/docs/recon.md, "The crash at the start").
//
// Unreal's D3D12 residency manager keeps a list of the GPU queues it has seen. A queue joins it at its first command
// list, without the lock under which another thread walks that list (EnqueueSyncPoint, exe+0xae37ac). The walk reads
// the count, takes memory for that many queues and then writes one entry for each it finds: a queue that joined in
// between is written past the end. This add-on stands in for the walk's call of the allocator, which lies between the
// two.
//
// queue_race.txt beside it (in the game's folder): the most ms one walk is held for a queue to join, the most ms all of
// them together, how many queues a walk must have counted to be held, and the file to write to. With 0 0 nothing is
// held. SPDX-License-Identifier: MIT
#include <windows.h>

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <reshade.hpp>
#include <string>
#include <thread>

#include "StreamingFix/src/game_code.hpp"

namespace code = streamingfix::game_code;

extern "C" __declspec(dllexport) const char* NAME = "FF7 Rebirth queue race";
extern "C" __declspec(dllexport) const char* DESCRIPTION = "Development tool: the game's crash at the start, forced.";

namespace {

struct Walk {
  double at_ms = 0, since_last_ms = 0, held_ms = 0, taking_us = 0;
  uint32_t thread = 0, number = 0, before = 0, now = 0, room = 0;
};

using Take = void*(__fastcall*)(size_t, uint32_t);

Take g_take = nullptr;
double g_hold_ms = 0, g_hold_all_ms = 0;
uint32_t g_hold_from = 1;
std::string g_file;
std::atomic<double> g_held_all{0}, g_last_end{0};
std::atomic<uint32_t> g_walks{0}, g_known{0};
constexpr uint32_t kMost = 256;
Walk g_seen[kMost];  // the walks that found a new queue, and those that ran over
std::atomic<uint32_t> g_begun{0}, g_done{0};

double Ms() {
  static const double per = [] {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return 1000.0 / static_cast<double>(f.QuadPart);
  }();
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return static_cast<double>(t.QuadPart) * per;
}

// The queues in the list, as the game's own walk goes through it.
uint32_t Queues(const uint8_t* manager) {
  const auto* head = reinterpret_cast<const LIST_ENTRY*>(manager + 0x68);
  uint32_t n = 0;
  for (const LIST_ENTRY* e = head->Flink; e != head && n < 64; e = e->Flink) ++n;
  std::atomic_thread_fence(std::memory_order_seq_cst);
  return n;
}

// In place of FMemory::Malloc for the walk: its two arguments and the residency manager (the walk's rdi).
void* __fastcall TakeForWalk(size_t bytes, uint32_t alignment, const uint8_t* manager) {
  Walk walk;
  walk.at_ms = Ms();
  walk.number = g_walks.fetch_add(1) + 1;
  walk.room = static_cast<uint32_t>(bytes / 16) - 2;  // entries that fit behind the 32 bytes before them
  walk.before = Queues(manager);
  walk.now = walk.before;
  while (walk.now == walk.before && walk.before >= g_hold_from && walk.held_ms < g_hold_ms &&
         g_held_all.load() + walk.held_ms < g_hold_all_ms) {
    YieldProcessor();
    walk.now = Queues(manager);
    walk.held_ms = Ms() - walk.at_ms;
  }
  g_held_all = g_held_all.load() + walk.held_ms;  // (one walk at a time: the manager's lock)
  const double take = Ms();
  void* const memory = g_take(bytes, alignment);
  const double end = Ms();
  walk.taking_us = (end - take) * 1000.0;
  walk.now = Queues(manager);
  walk.since_last_ms = walk.at_ms - g_last_end.load();
  g_last_end = end;
  walk.thread = GetCurrentThreadId();
  if (walk.now != g_known.load() || walk.now > walk.before) {
    g_known = walk.now;
    const uint32_t i = g_begun.fetch_add(1);
    if (i < kMost) {
      g_seen[i] = walk;
      g_done.fetch_add(1, std::memory_order_release);
    }
  }
  return memory;
}

void Write() {
  FILE* out = nullptr;
  if (fopen_s(&out, g_file.c_str(), "w") != 0 || out == nullptr) return;
  std::fprintf(out, "hold %.0f ms, all %.0f ms\n", g_hold_ms, g_hold_all_ms);
  std::fflush(out);
  const double begin = Ms();
  double told = 0;
  for (uint32_t written = 0;; Sleep(5)) {
    for (; written < g_done.load(std::memory_order_acquire); ++written) {
      const Walk& w = g_seen[written];
      std::fprintf(out,
                   "%s at %.1f ms: walk %u, thread %u, queues %u -> %u, room %u, held %.2f ms, %.3f ms after the last, "
                   "memory in %.2f us\n",
                   w.now > w.room     ? "OVERRUN"
                   : w.now > w.before ? "joined inside"
                                      : "new queue",
                   w.at_ms - begin, w.number, w.thread, w.before, w.now, w.room, w.held_ms, w.since_last_ms,
                   w.taking_us);
      std::fflush(out);
    }
    if (Ms() - told > 1000.0) {
      told = Ms();
      std::fprintf(out, "alive at %.0f ms: %u walks, %u queues, held %.0f ms\n", told - begin, g_walks.load(),
                   g_known.load(), g_held_all.load());
      std::fflush(out);
    }
  }
}

bool Install(HMODULE module) {
  wchar_t path[MAX_PATH];
  GetModuleFileNameW(module, path, MAX_PATH);
  std::ifstream asked(std::filesystem::path(path).parent_path() / "queue_race.txt");
  if (!(asked >> g_hold_ms >> g_hold_all_ms >> g_hold_from >> std::ws) || !std::getline(asked, g_file)) return false;
  uint8_t* const room = code::FindQueueRoom(code::GameImage());
  if (room == nullptr) return false;
  uint8_t* const call = room + 8;  // shl rsi, 4; mov rcx, rsi; then the call of the allocator
  if (call[0] != 0xE8) return false;
  auto* const page = static_cast<uint8_t*>(code::AllocateNear(call, 4096));
  if (page == nullptr) return false;
  g_take = reinterpret_cast<Take>(code::RipTarget(call, 5));
  const uint8_t entry[] = {0x49, 0x89, 0xF8, 0xFF, 0x25, 0, 0, 0, 0};  // mov r8, rdi; jmp [rip+0]
  void* const target = reinterpret_cast<void*>(&TakeForWalk);
  memcpy(page, entry, sizeof(entry));
  memcpy(page + sizeof(entry), &target, sizeof(target));
  DWORD old;
  if (!VirtualProtect(page, 4096, PAGE_EXECUTE_READ, &old)) return false;
  int32_t disp;
  if (!code::Displacement(call, 5, page, &disp) || !code::WriteDisplacement(call, 5, disp)) return false;
  std::thread(Write).detach();
  return true;
}

}  // namespace

extern "C" __declspec(dllexport) bool AddonInit(HMODULE addon, HMODULE reshade_module) {
  static std::atomic<bool> installed{false};
  if (!reshade::register_addon(addon, reshade_module)) return false;
  if (!installed.exchange(true)) {
    // The game's code calls into this module from here on: it stays, whatever ReShade unloads.
    HMODULE stays = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                       reinterpret_cast<LPCWSTR>(&TakeForWalk), &stays);
    reshade::log::message(reshade::log::level::info,
                          Install(addon) ? "[QueueRace] stands in the walk" : "[QueueRace] NOT INSTALLED");
  }
  return true;
}

extern "C" __declspec(dllexport) void AddonUninit(HMODULE addon, HMODULE reshade_module) {
  reshade::unregister_addon(addon, reshade_module);
}
