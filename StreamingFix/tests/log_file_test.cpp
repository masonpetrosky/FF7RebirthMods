// Exercise log discovery and mode restoration on disposable files, including a
// writer paused across a real DLL unload. No game process or ReShade needed.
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

LONG NTAPI Malformed(HANDLE, ULONG, void* buffer, ULONG, ULONG* bytes) {
  *bytes = sizeof(log_file::Snapshot);
  const log_file::Snapshot invalid{99, 0};
  memcpy(buffer, &invalid, sizeof(invalid));
  return 0;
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
  // Which file a line goes to.
  const std::wstring log_path = TempFile(L"sfl"), other_path = TempFile(L"sfo");
  const HANDLE log = Open(log_path, FILE_FLAG_WRITE_THROUGH);  // as ReShade opens its log
  const HANDLE other = Open(other_path, 0);
  Expect(log != INVALID_HANDLE_VALUE && other != INVALID_HANDLE_VALUE, "two files to write to");
  if (log == INVALID_HANDLE_VALUE || other == INVALID_HANDLE_VALUE) return 1;
  const std::string marked =
      "12:34:56:789 [12345] | INFO  | [Add-on] [StreamingFix] " + std::string(log_file::kMarker) + " (and more).\r\n";
  const std::string plain = "12:34:56:789 [12345] | INFO  | a line of somebody else's\r\n";
  Expect(!log_file::Writer(log, nullptr) && !log_file::Writer(log, Malformed), "unavailable or truncated snapshot");
  Expect(!log_file::WrittenTo(log_path, [&] { Write(other, marked); }), "another file received the marker");
  Expect(!log_file::WrittenTo(log_path, [&] { Write(log, plain); }), "no marker in new bytes");
  bool thrown = false;
  try {
    log_file::WrittenTo(log_path, [&] {
      Write(log, marked);
      throw 1;
    });
  } catch (int) {
    thrown = true;
  }
  Expect(thrown && !log_file::WrittenTo(log_path, [] {}), "throw releases handles and old marker is ignored");
  HANDLE duplicate = nullptr;
  DuplicateHandle(GetCurrentProcess(), log, GetCurrentProcess(), &duplicate, 0, FALSE, DUPLICATE_SAME_ACCESS);
  Expect(!log_file::WrittenTo(log_path, [&] { Write(log, marked); }), "ambiguous writer refused");
  CloseHandle(duplicate);
  auto found = log_file::WrittenTo(log_path, [&] { Write(log, marked); });
  Expect(found && found.get() != log && log_file::SetWriteThrough(found.get(), false) &&
             log_file::WriteThrough(log) == false && log_file::WriteThrough(other) == false &&
             log_file::SetWriteThrough(found.get(), true),
         "owned duplicate changes and restores the writer mode");
  found.reset();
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

  // The writer has fetched its function before the probe unloads. Let it enter
  // only after FreeLibrary, the interval an in-callback counter cannot cover.
  wchar_t exe[MAX_PATH]{};
  GetModuleFileNameW(nullptr, exe, MAX_PATH);
  const auto dll = std::wstring(exe).substr(0, std::wstring(exe).find_last_of(L'\\') + 1) + L"log_probe.dll";
  HMODULE module = LoadLibraryW(dll.c_str());
  using Probe = BOOL(WINAPI*)(LPCWSTR, HANDLE, HANDLE, HANDLE);
  auto probe = module ? reinterpret_cast<Probe>(GetProcAddress(module, "Probe")) : nullptr;
  Expect(probe != nullptr, "load disposable log probe");
  if (probe) {
    HANDLE requested = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE fetched = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE resume = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    bool delivered = false;
    std::thread writer([&] {
      if (WaitForSingleObject(requested, 5000) != WAIT_OBJECT_0) return;
      auto volatile call = &WriteFile;
      SetEvent(fetched);
      if (WaitForSingleObject(resume, 5000) != WAIT_OBJECT_0) return;
      DWORD bytes = 0;
      delivered = call(other, plain.data(), static_cast<DWORD>(plain.size()), &bytes, nullptr) && bytes == plain.size();
    });
    const auto before = Size(other);
    Expect(probe(log_path.c_str(), log, requested, fetched), "paused writer during discovery");
    Expect(FreeLibrary(module) && !GetModuleHandleW(dll.c_str()), "probe unloaded before writer entry");
    SetEvent(resume);
    writer.join();
    Expect(delivered && Size(other) == before + static_cast<LONGLONG>(plain.size()), "delayed write delivered once");
    CloseHandle(requested);
    CloseHandle(fetched);
    CloseHandle(resume);
  }
  auto retained = log_file::WrittenTo(log_path, [&] { Write(log, marked); });
  CloseHandle(log);
  Expect(retained && log_file::SetWriteThrough(retained.get(), false) && log_file::WriteThrough(other) == true,
         "original handle closed without redirecting mode change");
  retained.reset();
  CloseHandle(event);
  CloseHandle(overlapped);
  CloseHandle(other);
  DeleteFileW(overlapped_path.c_str());
  DeleteFileW(other_path.c_str());
  DeleteFileW(log_path.c_str());

  std::printf("%s\n", g_failures == 0 ? "all checks passed" : "CHECKS FAILED");
  return g_failures == 0 ? 0 : 1;
}
