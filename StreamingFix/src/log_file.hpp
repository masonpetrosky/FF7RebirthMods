// ReShade's log file written through Windows' file cache (src/addon.cpp, CachedLog; docs/recon.md has the traces).
//
// ReShade opens its log with FILE_FLAG_WRITE_THROUGH: a line is on the disk before the call that wrote it returns, so
// that a crash loses none. On an idle disk that takes 0.05 ms and nobody sees it. While the game streams it takes 5 to
// 30 ms, and an add-on that logs from one of the game's threads holds that thread for as long: RenoDX writes two lines
// for every pipeline layout the game creates, inside the creation, while the engine holds its lock on the layouts, and
// the render thread waits for the tasks queued behind that lock. One frame of 40 to 55 ms where the others take 19.
//
// Windows lets the mode of an open file be changed (NtSetInformationFile with FileModeInformation: FILE_WRITE_THROUGH
// is one of its FILE_VALID_SET_FLAGS), and NTFS reads the mode at each write. With it cleared a line is copied into
// the file cache, 2 us, and Windows writes it within about a second. The cache is Windows', so a crash of the game
// still loses no line; a crash of Windows itself or a power cut could lose that last second.
//
// Retain a duplicate of the unique writer to ReShade.log. No writer ever calls into this add-on.
// The duplicate shares the file mode and stays valid if the original handle is closed or reused.
// SPDX-License-Identifier: MIT
#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace streamingfix::log_file {

// ---- a file's mode -------------------------------------------------------------------------------------------------

// Windows' native calls for it (ntdll.dll; no Win32 call reaches a file's mode).
struct IoStatus {
  union {
    LONG status;
    void* pointer;
  };
  ULONG_PTR information;
};
using FileInformationCall = LONG(NTAPI*)(HANDLE file, IoStatus* io, void* information, ULONG length, int kind);
inline constexpr int kFileModeInformation = 16;
inline constexpr ULONG kWriteThrough = 0x2;  // FILE_WRITE_THROUGH
inline constexpr ULONG kSettable = 0x36;     // FILE_VALID_SET_FLAGS: that, FILE_SEQUENTIAL_ONLY, and the two
                                             // FILE_SYNCHRONOUS_IO flags, which must be given back as they are

inline FileInformationCall Native(const char* name) {
  const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
  return ntdll != nullptr ? reinterpret_cast<FileInformationCall>(GetProcAddress(ntdll, name)) : nullptr;
}

// False when Windows does not tell `file`'s mode (not a file, or a handle no longer open).
inline bool Mode(HANDLE file, ULONG* mode) {
  static const FileInformationCall query = Native("NtQueryInformationFile");
  IoStatus io{};
  *mode = 0;
  return query != nullptr && query(file, &io, mode, sizeof(*mode), kFileModeInformation) >= 0;
}

// Whether every write to `file` is on the disk before its call returns; nothing when Windows does not tell.
inline std::optional<bool> WriteThrough(HANDLE file) {
  ULONG mode = 0;
  if (!Mode(file, &mode)) return std::nullopt;
  return (mode & kWriteThrough) != 0;
}

// Switches that on or off for the writes from here on. False when Windows refused, or the mode does not show it after.
inline bool SetWriteThrough(HANDLE file, bool on) {
  static const FileInformationCall set = Native("NtSetInformationFile");
  ULONG mode = 0;
  if (set == nullptr || !Mode(file, &mode)) return false;
  ULONG wanted = (mode & kSettable & ~kWriteThrough) | (on ? kWriteThrough : 0);
  IoStatus io{};
  if (set(file, &io, &wanted, sizeof(wanted), kFileModeInformation) < 0) return false;
  return WriteThrough(file) == on;
}

// The file's path as Windows has it (\\?\C:\...); empty when it has none.
inline std::wstring PathOf(HANDLE file) {
  wchar_t path[1024];
  const DWORD length = GetFinalPathNameByHandleW(file, path, static_cast<DWORD>(std::size(path)), FILE_NAME_NORMALIZED);
  return length != 0 && length < std::size(path) ? std::wstring(path, length) : std::wstring();
}

inline constexpr std::string_view kMarker = "ReShade's log file is the one this line is written to";

struct Close {
  void operator()(HANDLE h) const { CloseHandle(h); }
};
using File = std::unique_ptr<void, Close>;

// ProcessHandleInformation, scoped to this process. Use the open log as the
// reference for the object type, so pipes and non-file handles need no name query.
struct Entry {
  HANDLE handle;
  ULONG_PTR handles, pointers;
  ULONG access, type, attributes, reserved;
};
struct Snapshot {
  ULONG_PTR count, reserved;
};
using Query = LONG(NTAPI*)(HANDLE, ULONG, void*, ULONG, ULONG*);

inline File Writer(HANDLE reference, Query query) {
  BY_HANDLE_FILE_INFORMATION expected{};
  if (!query || !GetFileInformationByHandle(reference, &expected)) return {};
  const auto process = GetCurrentProcess();
  constexpr ULONG process_handles = 51;
  constexpr LONG length_mismatch = static_cast<LONG>(0xc0000004);
  std::vector<Entry> storage(1024);
  ULONG bytes = 0;
  for (;;) {
    const ULONG room = static_cast<ULONG>(storage.size() * sizeof(Entry));
    const LONG result = query(process, process_handles, storage.data(), room, &bytes);
    if (result == length_mismatch) {
      if (storage.size() >= (1u << 20)) return {};
      storage.resize(storage.size() * 2);
      continue;
    }
    if (result < 0 || bytes < sizeof(Snapshot) || bytes > room) return {};
    break;
  }
  Snapshot header{};
  memcpy(&header, storage.data(), sizeof(header));
  if (header.count > (bytes - sizeof(header)) / sizeof(Entry)) return {};
  const auto* base = reinterpret_cast<const unsigned char*>(storage.data()) + sizeof(header);
  const auto entry = [&](size_t i) {
    Entry item{};
    memcpy(&item, base + i * sizeof(item), sizeof(item));
    return item;
  };
  ULONG type = 0;
  for (size_t i = 0; i < header.count; ++i) {
    const auto item = entry(i);
    if (item.handle == reference) {
      type = item.type;
      break;
    }
  }
  if (!type) return {};
  File writer;
  for (size_t i = 0; i < header.count; ++i) {
    const auto item = entry(i);
    if (item.type != type || !(item.access & (FILE_WRITE_DATA | FILE_APPEND_DATA))) continue;
    HANDLE copy = nullptr;
    if (!DuplicateHandle(process, item.handle, process, &copy, 0, FALSE, DUPLICATE_SAME_ACCESS)) continue;
    File held(copy);
    BY_HANDLE_FILE_INFORMATION info{};
    if (GetFileType(copy) != FILE_TYPE_DISK || !GetFileInformationByHandle(copy, &info) ||
        info.dwVolumeSerialNumber != expected.dwVolumeSerialNumber || info.nFileIndexHigh != expected.nFileIndexHigh ||
        info.nFileIndexLow != expected.nFileIndexLow)
      continue;
    if (writer) return {};  // ambiguous, including another copy of the same writer
    writer = std::move(held);
  }
  return writer;
}

// Verify the new marker through a separate reader. Its seek never moves the writer.
// A rotated, inaccessible or ambiguous log leaves caching disabled.
template <typename Write>
File WrittenTo(const std::wstring& path, Write&& write) {
  HANDLE raw = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (raw == INVALID_HANDLE_VALUE) return {};
  File reader(raw);
  static const auto query =
      reinterpret_cast<Query>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess"));
  auto writer = Writer(raw, query);
  LARGE_INTEGER before{}, after{};
  if (!writer || !GetFileSizeEx(raw, &before) || !SetFilePointerEx(raw, before, nullptr, FILE_BEGIN)) return {};
  write();
  if (!GetFileSizeEx(raw, &after) || after.QuadPart <= before.QuadPart) return {};
  const auto added = after.QuadPart - before.QuadPart;
  if (added > 65536) return {};
  std::string lines(static_cast<size_t>(added), 0);
  DWORD read = 0;
  if (!ReadFile(raw, lines.data(), static_cast<DWORD>(added), &read, nullptr) || read != added ||
      lines.find(kMarker) == std::string::npos)
    return {};
  return writer;
}

}  // namespace streamingfix::log_file
