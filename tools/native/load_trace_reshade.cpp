// A stand-in for ReShade that records what our add-ons ask of it as they load and unload, for
// tools/native/load_trace.cpp (docs/one-addon.md, step 3b): every add-on registration, event and overlay registration
// and log line, and every ini read and write the add-on makes (when an add-on registers, its imports of the
// private-profile functions are pointed here). One line per call, written as it comes, so a crash keeps what came
// before it. The registering add-on's folder is written as <addon>, so that traces made in different folders compare; a
// line from another thread than the loader's starts with "(thread)". SPDX-License-Identifier: MIT

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#define RESHADE_API_LIBRARY_EXPORT
#include <cstdio>
#include <cstring>
#include <mutex>
#include <reshade.hpp>
#include <string>

namespace {

std::mutex g_mutex;
FILE* g_out = nullptr;
DWORD g_loader_thread = 0;
std::string g_folder;  // the registering add-on's folder, written as <addon>

std::string Utf8(const wchar_t* text) {
  if (text == nullptr) return "(null)";
  const int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
  std::string out(size > 0 ? size - 1 : 0, '\0');
  if (size > 1) WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), size, nullptr, nullptr);
  return out;
}

std::string Lower(std::string text) {
  for (char& c : text) c = c == '/' ? '\\' : static_cast<char>(tolower(static_cast<unsigned char>(c)));
  return text;
}

// `text` with every mention of the add-on's folder as <addon> (case and slashes aside).
std::string Normalise(const std::string& text) {
  if (g_folder.empty()) return text;
  const std::string lower = Lower(text);
  const std::string folder = Lower(g_folder);
  std::string out;
  size_t from = 0;
  for (size_t at; (at = lower.find(folder, from)) != std::string::npos; from = at + folder.size())
    out += text.substr(from, at - from) + "<addon>";
  return out + text.substr(from);
}

void Record(const std::string& line) {
  std::lock_guard lock(g_mutex);
  if (g_out == nullptr) return;
  const std::string text = (GetCurrentThreadId() == g_loader_thread ? "" : "(thread) ") + Normalise(line) + "\n";
  fwrite(text.data(), 1, text.size(), g_out);
  fflush(g_out);
}

std::string Quoted(const wchar_t* text) {
  return text == nullptr ? "(null)" : "\"" + Utf8(text) + "\"";
}

UINT WINAPI TraceGetPrivateProfileIntW(LPCWSTR section, LPCWSTR key, INT fallback, LPCWSTR file) {
  const UINT value = GetPrivateProfileIntW(section, key, fallback, file);
  Record("ini int [" + Utf8(section) + "] " + Utf8(key) + " (fallback " + std::to_string(fallback) +
         ") = " + std::to_string(static_cast<int>(value)) + " in " + Utf8(file));
  return value;
}

DWORD WINAPI TraceGetPrivateProfileStringW(LPCWSTR section, LPCWSTR key, LPCWSTR fallback, LPWSTR out, DWORD size,
                                           LPCWSTR file) {
  const DWORD length = GetPrivateProfileStringW(section, key, fallback, out, size, file);
  Record("ini string [" + Utf8(section) + "] " + Utf8(key) + " (fallback " + Quoted(fallback) + ", " +
         std::to_string(size) + " characters) = " + (out != nullptr && size != 0 ? Quoted(out) : "(none)") + " in " +
         Utf8(file));
  return length;
}

BOOL WINAPI TraceWritePrivateProfileStringW(LPCWSTR section, LPCWSTR key, LPCWSTR value, LPCWSTR file) {
  Record("ini write [" + Utf8(section) + "] " + Utf8(key) + " = " + Quoted(value) + " in " + Utf8(file));
  wchar_t failed_key[128] = {};
  const DWORD length = GetEnvironmentVariableW(L"FF7R_TRACE_FAIL_KEY", failed_key, 128);
  if (length && length < 128 && key && lstrcmpW(key, failed_key) == 0) {
    SetLastError(ERROR_WRITE_FAULT);
    return FALSE;
  }
  return WritePrivateProfileStringW(section, key, value, file);
}

void* Replacement(const char* name) {
  if (strcmp(name, "GetPrivateProfileIntW") == 0) return reinterpret_cast<void*>(&TraceGetPrivateProfileIntW);
  if (strcmp(name, "GetPrivateProfileStringW") == 0) return reinterpret_cast<void*>(&TraceGetPrivateProfileStringW);
  if (strcmp(name, "WritePrivateProfileStringW") == 0) return reinterpret_cast<void*>(&TraceWritePrivateProfileStringW);
  if (strstr(name, "PrivateProfile") != nullptr) Record("import not traced: " + std::string(name));
  return nullptr;
}

// Points the module's imports of the private-profile functions at the ones above.
void Redirect(HMODULE module) {
  auto* const base = reinterpret_cast<uint8_t*>(module);
  const auto* nt =
      reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
  const IMAGE_DATA_DIRECTORY& imports = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
  if (imports.Size == 0) return;
  for (auto* d = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + imports.VirtualAddress); d->Name != 0; ++d) {
    const auto* names = reinterpret_cast<const IMAGE_THUNK_DATA64*>(
        base + (d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk));
    auto* slots = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + d->FirstThunk);
    for (; names->u1.AddressOfData != 0; ++names, ++slots) {
      if (IMAGE_SNAP_BY_ORDINAL64(names->u1.Ordinal)) continue;
      const char* name = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData)->Name;
      void* const to = Replacement(name);
      if (to == nullptr) continue;
      DWORD was = 0;
      VirtualProtect(&slots->u1.Function, sizeof(slots->u1.Function), PAGE_READWRITE, &was);
      slots->u1.Function = reinterpret_cast<ULONGLONG>(to);
      VirtualProtect(&slots->u1.Function, sizeof(slots->u1.Function), was, &was);
    }
  }
}

std::string FileName(void* module) {
  wchar_t path[MAX_PATH] = {};
  GetModuleFileNameW(static_cast<HMODULE>(module), path, MAX_PATH);
  const wchar_t* slash = wcsrchr(path, L'\\');
  return Utf8(slash != nullptr ? slash + 1 : path);
}

std::string Event(reshade::addon_event ev) {
  return std::to_string(static_cast<uint32_t>(ev));
}

std::string Title(const char* title) {
  return title == nullptr ? "(none)" : "\"" + std::string(title) + "\"";
}

}  // namespace

// The trace's file; the calling thread is the loader's.
extern "C" __declspec(dllexport) bool LoadTraceOpen(const wchar_t* path) {
  std::lock_guard lock(g_mutex);
  g_loader_thread = GetCurrentThreadId();
  return _wfopen_s(&g_out, path, L"wb") == 0;
}

// A line of the loader's own.
extern "C" __declspec(dllexport) void LoadTraceNote(const char* line) {
  Record(line);
}

extern "C" __declspec(dllexport) void LoadTraceClose() {
  std::lock_guard lock(g_mutex);
  if (g_out != nullptr) fclose(g_out);
  g_out = nullptr;
}

bool ReShadeRegisterAddon(void* module, uint32_t api_version) {
  wchar_t path[MAX_PATH] = {};
  GetModuleFileNameW(static_cast<HMODULE>(module), path, MAX_PATH);
  if (wchar_t* slash = wcsrchr(path, L'\\')) *slash = L'\0';
  {
    std::lock_guard lock(g_mutex);
    g_folder = Utf8(path);
  }
  Record("register_addon " + FileName(module) + " (API " + std::to_string(api_version) + ")");
  Redirect(static_cast<HMODULE>(module));
  return true;
}

void ReShadeUnregisterAddon(void* module) {
  Record("unregister_addon " + FileName(module));
}

extern "C" __declspec(dllexport) const void* ReShadeGetImGuiFunctionTable(uint32_t version) {
  Record("imgui functions (version " + std::to_string(version) + ")");
  alignas(16) static char table[1 << 16] = {};  // never called: the overlays are never drawn here
  return table;
}

void ReShadeLogMessage(void*, int level, const char* message) {
  Record("log " + std::to_string(level) + " " + (message != nullptr ? message : "(null)"));
}

void ReShadeRegisterEvent(reshade::addon_event ev, void*) {
  Record("register_event " + Event(ev));
}
void ReShadeRegisterEventForAddon(void* module, reshade::addon_event ev, void*) {
  Record("register_event " + Event(ev) + " for " + FileName(module));
}
void ReShadeUnregisterEvent(reshade::addon_event ev, void*) {
  Record("unregister_event " + Event(ev));
}
void ReShadeUnregisterEventForAddon(void* module, reshade::addon_event ev, void*) {
  Record("unregister_event " + Event(ev) + " for " + FileName(module));
}

void ReShadeRegisterOverlay(const char* title, void (*)(reshade::api::effect_runtime*)) {
  Record("register_overlay " + Title(title));
}
void ReShadeRegisterOverlayForAddon(void* module, const char* title, void (*)(reshade::api::effect_runtime*)) {
  Record("register_overlay " + Title(title) + " for " + FileName(module));
}
void ReShadeUnregisterOverlay(const char* title, void (*)(reshade::api::effect_runtime*)) {
  Record("unregister_overlay " + Title(title));
}
void ReShadeUnregisterOverlayForAddon(void* module, const char* title, void (*)(reshade::api::effect_runtime*)) {
  Record("unregister_overlay " + Title(title) + " for " + FileName(module));
}

void ReShadeGetBasePath(char* path, size_t* path_size) {
  Record("get_reshade_base_path");
  if (path != nullptr && path_size != nullptr && *path_size != 0) *path = '\0';
  if (path_size != nullptr) *path_size = 0;
}

bool ReShadeGetConfigValue(void*, reshade::api::effect_runtime*, const char* section, const char* key, char*,
                           size_t* value_size) {
  Record(std::string("get_config_value [") + (section ? section : "") + "] " + (key ? key : ""));
  if (value_size != nullptr) *value_size = 0;
  return false;
}

void ReShadeSetConfigValue(void*, reshade::api::effect_runtime*, const char* section, const char* key,
                           const char* value) {
  Record(std::string("set_config_value [") + (section ? section : "") + "] " + (key ? key : "") + " = " +
         (value ? value : "(null)"));
}
