// closing_fault.hpp: a process that faults while it closes ends by itself, quietly and with its line said; one that is
// still open, or that faults in someone else's code, goes on to its own crash handler. Each case is this program again.
// SPDX-License-Identifier: MIT

#include "common/closing_fault.hpp"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace {

constexpr DWORD kCrashed = 77;  // the game's own handler had it

bool Closed() {
  return true;
}
bool Open() {
  return false;
}
void Say(uint32_t at) {
  std::printf(at != 0 ? "said\n" : "said without its place\n");
  std::fflush(stdout);
}

LONG WINAPI TheGames(EXCEPTION_POINTERS*) {
  ExitProcess(kCrashed);
}

DWORD WINAPI Fault(void*) {
  volatile int* nothing = nullptr;
  *nothing = 1;
  return 0;
}

int Child(const std::string& what) {
  SetUnhandledExceptionFilter(TheGames);
  ff7r::closing_fault::Register({what == "open" ? Open : Closed, Say});
  if (what == "removed") ff7r::closing_fault::Remove();
  if (what == "elsewhere") {
    // Windows' own code reads the address: the fault is not in this program.
    using Length = int(WINAPI*)(const char*);
    const auto length = reinterpret_cast<Length>(GetProcAddress(GetModuleHandleW(L"kernelbase.dll"), "lstrlenA"));
    return length(reinterpret_cast<const char*>(1)) == 0 ? kCrashed : 1;  // (it catches that itself, and says 0)
  }
  if (what == "two") CloseHandle(CreateThread(nullptr, 0, Fault, nullptr, 0, nullptr));
  Fault(nullptr);
  return 1;
}

struct Result {
  DWORD code = 0;
  ULONGLONG ms = 0;
  std::string said;
};

Result Run(const char* what) {
  char self[MAX_PATH];
  GetModuleFileNameA(nullptr, self, MAX_PATH);
  std::string command = std::string("\"") + self + "\" --child " + what;
  SECURITY_ATTRIBUTES inherit = {sizeof(inherit), nullptr, TRUE};
  HANDLE read = nullptr, write = nullptr;
  Result result;
  if (!CreatePipe(&read, &write, &inherit, 0)) return result;
  SetHandleInformation(read, HANDLE_FLAG_INHERIT, 0);
  STARTUPINFOA start = {sizeof(start)};
  start.dwFlags = STARTF_USESTDHANDLES;
  start.hStdOutput = start.hStdError = write;
  PROCESS_INFORMATION process = {};
  const ULONGLONG before = GetTickCount64();
  const BOOL made =
      CreateProcessA(nullptr, command.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &start, &process);
  CloseHandle(write);
  if (made) {
    if (WaitForSingleObject(process.hProcess, 20000) != WAIT_OBJECT_0) TerminateProcess(process.hProcess, 99);
    WaitForSingleObject(process.hProcess, 5000);
    result.ms = GetTickCount64() - before;
    GetExitCodeProcess(process.hProcess, &result.code);
    char text[256];
    DWORD count = 0;
    while (ReadFile(read, text, sizeof(text), &count, nullptr) && count > 0) result.said.append(text, count);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
  }
  CloseHandle(read);
  return result;
}

}  // namespace

int main(int argc, char** argv) {
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
  if (argc == 3 && std::strcmp(argv[1], "--child") == 0) return Child(argv[2]);
  int failed = 0;
  const auto check = [&failed](bool right, const char* what) {
    if (!right) ++failed, std::printf("  FAIL: %s\n", what);
  };
  for (const char* what : {"closed", "two"}) {
    const Result r = Run(what);
    std::printf("%s: exit %lu after %llu ms, %zu letters said\n", what, r.code, r.ms, r.said.size());
    check(r.code == 0, "it did not end by itself");
    check(r.ms >= ff7r::closing_fault::kWait && r.ms < ff7r::closing_fault::kWait + 3000, "too soon, or too late");
    check(r.said.starts_with("said") && r.said.size() <= 6, "the line is not said, or twice, or without its place");
  }
  for (const char* what : {"open", "elsewhere", "removed"}) {
    const Result r = Run(what);
    std::printf("%s: exit %lu after %llu ms\n", what, r.code, r.ms);
    check(r.code == kCrashed && r.said.empty(), "the game's own handler did not get it");
  }
  std::printf(failed == 0 ? "PASS\n" : "FAIL\n");
  return failed == 0 ? 0 : 1;
}
