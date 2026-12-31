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
// The handle is ReShade's own and nothing gives it out. So the add-on asks ReShade for a line with kMarker in it and
// looks at which file ReShade writes it to: for the length of that one call ReShade's import of WriteFile points at
// SpyWriteFile, which passes every write on unchanged. Nothing of ReShade stays changed but the file's mode, which the
// add-on puts back when it unloads.
// SPDX-License-Identifier: MIT
#pragma once

#include <windows.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>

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

// ---- which file a module writes a line to --------------------------------------------------------------------------

// The slot of `module`'s import table that holds the address of `function`, imported by name from any DLL; null when
// the module imports none of that name (or its table does not read as one).
inline void** FindImport(HMODULE module, const char* function) {
  const auto* const base = reinterpret_cast<const uint8_t*>(module);
  if (base == nullptr) return nullptr;
  const auto* const dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  if (dos->e_magic != IMAGE_DOS_SIGNATURE) return nullptr;
  const auto* const nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return nullptr;
  const size_t size = nt->OptionalHeader.SizeOfImage;
  const size_t length = strlen(function) + 1;
  const auto inside = [size](size_t rva, size_t bytes) { return rva != 0 && rva < size && bytes <= size - rva; };
  const IMAGE_DATA_DIRECTORY& imports = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
  for (size_t at = imports.VirtualAddress; inside(at, sizeof(IMAGE_IMPORT_DESCRIPTOR));
       at += sizeof(IMAGE_IMPORT_DESCRIPTOR)) {
    const auto* const dll = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + at);
    if (dll->Name == 0 && dll->FirstThunk == 0) break;  // the table's end
    // (Without its lookup table a DLL's names are gone once Windows has filled the slots in.)
    if (dll->OriginalFirstThunk == 0 || dll->FirstThunk == 0) continue;
    for (size_t index = 0;; ++index) {
      const size_t name_at = dll->OriginalFirstThunk + index * sizeof(IMAGE_THUNK_DATA64);
      const size_t slot_at = dll->FirstThunk + index * sizeof(IMAGE_THUNK_DATA64);
      if (!inside(name_at, sizeof(IMAGE_THUNK_DATA64)) || !inside(slot_at, sizeof(IMAGE_THUNK_DATA64))) break;
      const ULONGLONG name = reinterpret_cast<const IMAGE_THUNK_DATA64*>(base + name_at)->u1.AddressOfData;
      if (name == 0) break;
      if (IMAGE_SNAP_BY_ORDINAL64(name)) continue;
      const size_t text_at = static_cast<size_t>(name) + offsetof(IMAGE_IMPORT_BY_NAME, Name);
      if (!inside(text_at, length) || memcmp(base + text_at, function, length) != 0) continue;
      return reinterpret_cast<void**>(const_cast<uint8_t*>(base) + slot_at);
    }
  }
  return nullptr;
}

// What the add-on's line says of itself, and what SpyWriteFile knows it by. No '%': ReShade formats its lines.
inline constexpr std::string_view kMarker = "ReShade's log file is the one this line is written to";
inline constexpr DWORD kLongestLine = 4096;   // bytes: a write longer than this is no log line, and is not read
inline constexpr int kLongestWriteMs = 2000;  // how long the add-on waits for a write that was under way to end

using WriteFileCall = BOOL(WINAPI*)(HANDLE file, LPCVOID data, DWORD bytes, LPDWORD written, LPOVERLAPPED overlapped);

struct Spy {
  std::atomic<bool> retired{false};
  std::atomic<WriteFileCall> real{nullptr};  // what the import held: every write goes on to it
  std::atomic<bool> watching{false};
  std::atomic<HANDLE> file{nullptr};  // where a line with kMarker went
  std::atomic<int> inside{0};         // threads in SpyWriteFile now
};
inline Spy g_spy;

// In place of the module's WriteFile while WrittenTo runs: notes the file a line with kMarker goes to, changes nothing.
inline BOOL WINAPI SpyWriteFile(HANDLE file, LPCVOID data, DWORD bytes, LPDWORD written, LPOVERLAPPED overlapped) {
  g_spy.inside.fetch_add(1);
  if (g_spy.watching.load() && data != nullptr && bytes >= kMarker.size() && bytes <= kLongestLine &&
      std::string_view(static_cast<const char*>(data), bytes).find(kMarker) != std::string_view::npos)
    g_spy.file.store(file);
  const BOOL ok = g_spy.real.load()(file, data, bytes, written, overlapped);
  g_spy.inside.fetch_sub(1);  // (leaves the thread's last error as the write set it)
  return ok;
}

// Returns once no thread is in SpyWriteFile, or after kLongestWriteMs (a disk that has stopped answering). Its code
// must not be unloaded before: the add-on calls this as it unloads too, long after the import was put back.
inline bool WaitForWrites() {
  for (int ms = 0; g_spy.inside.load() != 0; ++ms) {
    if (ms >= kLongestWriteMs) return false;
    Sleep(1);
  }
  return true;
}

// The file `module` writes a line with kMarker in it to while `write` runs: ReShade's log, when `module` is ReShade
// and `write` logs such a line and returns once it is written. Null when the module wrote no such line through its
// import of WriteFile. One call at a time (the add-on's load, or a click in its overlay).
template <typename Write>
HANDLE WrittenTo(HMODULE module, Write&& write) {
  if (g_spy.retired.load()) return nullptr;
  void** const slot = FindImport(module, "WriteFile");
  DWORD protection = 0;
  if (slot == nullptr || !VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &protection)) return nullptr;
  void* const spy = reinterpret_cast<void*>(&SpyWriteFile);
  void* const real = *slot;
  g_spy.real.store(reinterpret_cast<WriteFileCall>(real));
  g_spy.file.store(nullptr);
  g_spy.watching.store(true);
  // Keep code callable if another hook retains our address or a writer stalls.
  HMODULE owner = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(spy), &owner) ||
      InterlockedCompareExchangePointer(slot, spy, real) != real) {
    g_spy.watching = false;
    VirtualProtect(slot, sizeof(*slot), protection, &protection);
    if (owner) FreeLibrary(owner);
    return nullptr;
  }
  struct PutBack {  // also when `write` throws
    void** slot;
    void* real;
    void* spy;
    DWORD protection;
    HMODULE owner;
    ~PutBack() {
      // (Unless something else has taken the slot since: then that calls the spy, which goes on passing writes on.)
      const bool restored = InterlockedCompareExchangePointer(slot, real, spy) == spy;
      g_spy.watching.store(false);
      VirtualProtect(slot, sizeof(*slot), protection, &protection);
      if (restored && WaitForWrites()) FreeLibrary(owner);
      else g_spy.retired = true;  // keep the module reference and original forwarding target for process lifetime
    }
  } put_back{slot, real, spy, protection, owner};
  write();
  return g_spy.file.load();
}

}  // namespace streamingfix::log_file
