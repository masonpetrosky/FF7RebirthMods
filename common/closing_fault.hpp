// Ends a game that crashes in its own code while it closes, before its crash handler gets hold of it. That handler
// runs the program's exit once more, crashes again and waits for itself for good: no window, all its memory kept, and
// Steam shows the game as running (docs/one-addon.md, "The game that does not close"; common/addon.hpp's stuck_exit
// ends it 45 s later where this did not see it). By then the game has saved and closed its window and swap chains.
// SPDX-License-Identifier: MIT
#pragma once

#include <windows.h>

#include <atomic>
#include <cstdint>

namespace ff7r::closing_fault {

inline constexpr DWORD kWait = 3000;  // ms for the game's other threads: a file may still be on its way to the disk

struct Rule {
  bool (*closed)() = nullptr;          // the game has no window and no picture any more
  void (*say)(uint32_t at) = nullptr;  // a line for the log: where in the game's executable
};
inline Rule g_rule;
inline std::atomic<bool> g_ending{false};
inline void* g_handler = nullptr;
// Where the game's executable lies, asked beforehand: a thread that is closing may hold the loader's lock.
inline uintptr_t g_game = 0;
inline uint32_t g_game_bytes = 0;

inline LONG CALLBACK OnFault(EXCEPTION_POINTERS* fault) {
  const EXCEPTION_RECORD& record = *fault->ExceptionRecord;
  const uintptr_t at = reinterpret_cast<uintptr_t>(record.ExceptionAddress) - g_game;
  if (record.ExceptionCode != EXCEPTION_ACCESS_VIOLATION || at >= g_game_bytes || !g_rule.closed())
    return EXCEPTION_CONTINUE_SEARCH;
  if (g_ending.exchange(true)) Sleep(INFINITE);  // a second thread's: the first ends the process
  g_rule.say(static_cast<uint32_t>(at));
  Sleep(kWait);
  TerminateProcess(GetCurrentProcess(), 0);
  return EXCEPTION_CONTINUE_SEARCH;
}

inline void Register(const Rule& rule) {
  g_rule = rule;
  g_game = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
  const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(g_game);
  g_game_bytes = reinterpret_cast<const IMAGE_NT_HEADERS*>(g_game + dos->e_lfanew)->OptionalHeader.SizeOfImage;
  g_handler = AddVectoredExceptionHandler(1, OnFault);
}
// Before the add-on's code goes.
inline void Remove() {
  if (g_handler != nullptr) RemoveVectoredExceptionHandler(g_handler);
  g_handler = nullptr;
}

}  // namespace ff7r::closing_fault
