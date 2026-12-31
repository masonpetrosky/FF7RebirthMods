// Checks the Streaming Fix add-on's change to ReShade's log file (src/log_file.hpp) on files of its own, opened the
// way ReShade opens its log: the import of WriteFile is found in this program's own table; a line with the marker in
// it tells which file it was written to, every write arrives unchanged and the import is put back, also when the
// writer throws; write-through can be switched off and on again on an open file, with the rest of its mode kept, for
// a file opened for overlapped writes too; what is no file is refused. Prints what a line costs either way.
// usage: log_file_test.exe
// SPDX-License-Identifier: MIT

#include "log_file.hpp"

#include <algorithm>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

namespace log_file = streamingfix::log_file;

namespace {

int g_failures = 0;

HANDLE entered = nullptr;
log_file::WriteFileCall forward_write = nullptr;

// Hold the writer inside the real forwarding path until WrittenTo restores the import.
BOOL WINAPI DelayedWrite(HANDLE file, LPCVOID data, DWORD bytes, LPDWORD written, LPOVERLAPPED overlapped) {
  SetEvent(entered);
  const auto deadline = GetTickCount64() + 5000;
  while (log_file::g_spy.watching.load() && GetTickCount64() < deadline) Sleep(1);
  return forward_write(file, data, bytes, written, overlapped);
}

void Expect(bool ok, const char* what) {
  std::printf("%s: %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) ++g_failures;
}

std::wstring TempFile(const wchar_t* prefix) {
  wchar_t folder[MAX_PATH], path[MAX_PATH];
  GetTempPathW(MAX_PATH, folder);
  GetTempFileNameW(folder, prefix, 0, path);
  return path;
}

HANDLE Open(const std::wstring& path, DWORD flags) {
  return CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                     FILE_ATTRIBUTE_NORMAL | flags, nullptr);
}

bool Write(HANDLE file, const std::string& text) {
  DWORD written = 0;
  return WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) && written == text.size();
}

// The path's last part.
std::wstring Name(const std::wstring& path) {
  const size_t slash = path.find_last_of(L"/\\");
  return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

LONGLONG Size(HANDLE file) {
  LARGE_INTEGER size{};
  return GetFileSizeEx(file, &size) ? size.QuadPart : -1;
}

// The median and the slowest of `count` appended lines, in microseconds.
void TimeLines(HANDLE file, const char* what, int count = 200) {
  const std::string line = "12:34:56:789 [12345] | INFO  | " + std::string(150, 'x') + "\r\n";
  LARGE_INTEGER frequency, start, end;
  QueryPerformanceFrequency(&frequency);
  std::vector<double> took;
  for (int i = 0; i < count; ++i) {
    QueryPerformanceCounter(&start);
    Write(file, line);
    QueryPerformanceCounter(&end);
    took.push_back(1e6 * static_cast<double>(end.QuadPart - start.QuadPart) / static_cast<double>(frequency.QuadPart));
  }
  std::sort(took.begin(), took.end());
  std::printf("      a line %s: median %.1f us, slowest %.1f\n", what, took[took.size() / 2], took.back());
}

}  // namespace

int main() {
  const HMODULE self = GetModuleHandleW(nullptr);

  // The import.
  void** const slot = log_file::FindImport(self, "WriteFile");
  Expect(slot != nullptr, "this program's import of WriteFile found");
  if (slot == nullptr) return 1;
  void* const real = *slot;
  Expect(real == reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "WriteFile")),
         "its slot holds kernel32's WriteFile");
  Expect(log_file::FindImport(self, "NoSuchFunctionAnywhere") == nullptr, "a function it does not import: none");
  Expect(log_file::FindImport(nullptr, "WriteFile") == nullptr, "no module: none");

  // Which file a line goes to.
  const std::wstring log_path = TempFile(L"sfl"), other_path = TempFile(L"sfo");
  const HANDLE log = Open(log_path, FILE_FLAG_WRITE_THROUGH);  // as ReShade opens its log
  const HANDLE other = Open(other_path, 0);
  Expect(log != INVALID_HANDLE_VALUE && other != INVALID_HANDLE_VALUE, "two files to write to");
  if (log == INVALID_HANDLE_VALUE || other == INVALID_HANDLE_VALUE) return 1;
  const std::string marked =
      "12:34:56:789 [12345] | INFO  | [Add-on] [StreamingFix] " + std::string(log_file::kMarker) + " (and more).\r\n";
  const std::string plain = "12:34:56:789 [12345] | INFO  | a line of somebody else's\r\n";
  HANDLE found = log_file::WrittenTo(self, [&] {
    Write(other, plain);
    Write(log, marked);
    Write(other, plain);
  });
  Expect(found == log, "the marked line's file is found among other writes");
  Expect(*slot == real, "the import is put back");
  Expect(log_file::g_spy.inside.load() == 0 && !log_file::g_spy.watching.load(), "nothing is left watching");
  Expect(Size(log) == static_cast<LONGLONG>(marked.size()) && Size(other) == static_cast<LONGLONG>(2 * plain.size()),
         "every write arrived as it was");
  found = log_file::WrittenTo(self, [&] { Write(other, plain); });
  Expect(found == nullptr, "no marked line: no file");
  found = log_file::WrittenTo(self, [&] { Write(other, std::string(log_file::kLongestLine + 1, 'x') + marked); });
  Expect(found == nullptr, "a write too long for a log line is not read");
  bool thrown = false;
  try {
    log_file::WrittenTo(self, [&] {
      Write(log, marked);
      throw 1;
    });
  } catch (int) {
    thrown = true;
  }
  Expect(thrown && *slot == real && !log_file::g_spy.watching.load(), "the import is put back when the writer throws");
  Expect(log_file::WaitForWrites(), "no write is under way");
  Expect(!Name(log_path).empty() && _wcsicmp(Name(log_file::PathOf(log)).c_str(), Name(log_path).c_str()) == 0,
         "the file's path names it");

  // Its mode.
  ULONG as_opened = 0, cleared = 0;
  Expect(log_file::Mode(log, &as_opened) && (as_opened & log_file::kWriteThrough) != 0,
         "a file opened as ReShade opens its log is write-through");
  Expect(log_file::WriteThrough(log) == true, "and says so");
  TimeLines(log, "written through to the disk");
  Expect(log_file::SetWriteThrough(log, false), "write-through switched off on the open file");
  Expect(log_file::Mode(log, &cleared) && cleared == (as_opened & ~log_file::kWriteThrough),
         "only that bit of its mode changed");
  TimeLines(log, "through the file cache     ");
  Expect(log_file::SetWriteThrough(log, false), "switching it off twice is fine");
  Expect(log_file::SetWriteThrough(log, true) && log_file::Mode(log, &cleared) && cleared == as_opened,
         "and on again: the mode as opened");
  TimeLines(log, "written through again      ");

  Expect(log_file::WriteThrough(other) == false, "a file opened without it is not write-through");
  Expect(log_file::SetWriteThrough(other, false) && log_file::WriteThrough(other) == false, "off stays off");
  Expect(log_file::SetWriteThrough(other, true) && log_file::WriteThrough(other) == true, "it can be switched on");

  const std::wstring overlapped_path = TempFile(L"sfv");
  const HANDLE overlapped = Open(overlapped_path, FILE_FLAG_WRITE_THROUGH | FILE_FLAG_OVERLAPPED);
  Expect(overlapped != INVALID_HANDLE_VALUE && log_file::WriteThrough(overlapped) == true &&
             log_file::SetWriteThrough(overlapped, false) && log_file::WriteThrough(overlapped) == false,
         "a file opened for overlapped writes: switched off too");

  // What is no file.
  const HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  Expect(!log_file::WriteThrough(event).has_value() && !log_file::SetWriteThrough(event, false),
         "an event has no such mode: refused");
  Expect(!log_file::WriteThrough(GetCurrentProcess()).has_value() &&
             !log_file::SetWriteThrough(GetCurrentProcess(), false),
         "nor has a process");
  Expect(log_file::PathOf(event).empty(), "nor a path");

  entered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  forward_write = reinterpret_cast<log_file::WriteFileCall>(real);
  std::thread writer;
  bool delivered = false;
  const auto before = Size(other);
  log_file::WrittenTo(self, [&] {
    auto delayed = reinterpret_cast<log_file::WriteFileCall>(*slot);
    log_file::g_spy.real = DelayedWrite;
    writer = std::thread([&, delayed] {
      DWORD bytes = 0;
      delivered =
          delayed(other, plain.data(), static_cast<DWORD>(plain.size()), &bytes, nullptr) && bytes == plain.size();
    });
    Expect(WaitForSingleObject(entered, 5000) == WAIT_OBJECT_0 && log_file::g_spy.inside.load() == 1,
           "writer held in callback");
  });
  Expect(*slot == real && !log_file::g_spy.inside.load() && !log_file::g_spy.retired,
         "restoration waited for callback exit");
  writer.join();
  CloseHandle(entered);
  Expect(delivered && Size(other) == before + static_cast<LONGLONG>(plain.size()), "delayed write forwarded once");

  // A later importer can keep the forwarding address even after our call returns.
  log_file::WriteFileCall retained = nullptr;
  log_file::WrittenTo(self, [&] {
    retained = reinterpret_cast<log_file::WriteFileCall>(*slot);
    InterlockedExchangePointer(slot, real);
  });
  Expect(log_file::g_spy.retired && *slot == real, "competing replacement retained");
  DWORD forwarded = 0;
  Expect(retained && retained(other, plain.data(), static_cast<DWORD>(plain.size()), &forwarded, nullptr) &&
             forwarded == plain.size(),
         "retained spy still forwards");
  Expect(log_file::WrittenTo(self, [] {}) == nullptr, "no recursive reinstall after replacement");
  CloseHandle(event);
  CloseHandle(overlapped);
  CloseHandle(other);
  CloseHandle(log);
  DeleteFileW(overlapped_path.c_str());
  DeleteFileW(other_path.c_str());
  DeleteFileW(log_path.c_str());

  std::printf("%s\n", g_failures == 0 ? "all checks passed" : "CHECKS FAILED");
  return g_failures == 0 ? 0 : 1;
}
