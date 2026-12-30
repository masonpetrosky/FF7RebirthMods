// Loads ReShade add-ons beside a stand-in ReShade that records what they ask of it
// (tools/native/load_trace_reshade.cpp), then unloads them, for comparing what two builds do as they load and unload
// (docs/one-addon.md, step 3b):
//   load_trace.exe <trace file> <add-on>...
// The add-ons load in the order given and unload in reverse while the process goes on, as ReShade unloads them with
// the device the game creates at startup, so what they put back in the game's memory runs too. The trace has the
// stand-in's lines (registrations, events, overlays, log lines, every ini read and write) and the loader's: each
// add-on's file, its NAME and DESCRIPTION exports, and its load and unload. Give the add-ons their inis (and any
// folder they load from, such as dxcompiler.dll's) beside them. Run it with the game closed: an add-on looks for the
// game's code in this program instead and logs what it does not find.
// SPDX-License-Identifier: MIT

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cstdio>
#include <string>
#include <vector>

namespace {

using OpenFn = bool (*)(const wchar_t*);
using NoteFn = void (*)(const char*);
using CloseFn = void (*)();

NoteFn g_note = nullptr;

std::string Utf8(const std::wstring& text) {
  const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, nullptr, 0, nullptr, nullptr);
  std::string out(size > 0 ? size - 1 : 0, '\0');
  if (size > 1) WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, out.data(), size, nullptr, nullptr);
  return out;
}

std::wstring FileName(const std::wstring& path) {
  const size_t slash = path.find_last_of(L"\\/");
  return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

void Note(const std::string& line) {
  g_note(("loader: " + line).c_str());
}

// The text an exported `const char* NAME` points to, or "(none)".
std::string ExportedText(HMODULE module, const char* name) {
  const auto* text = reinterpret_cast<const char* const*>(GetProcAddress(module, name));
  return text != nullptr && *text != nullptr ? "\"" + std::string(*text) + "\"" : "(none)";
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc < 3) {
    fwprintf(stderr, L"usage: load_trace.exe <trace file> <add-on>...\n");
    return 2;
  }
  wchar_t exe[MAX_PATH] = {};
  GetModuleFileNameW(nullptr, exe, MAX_PATH);
  std::wstring stand_in = exe;
  stand_in = stand_in.substr(0, stand_in.find_last_of(L'\\') + 1) + L"load_trace_reshade.dll";
  const HMODULE reshade = LoadLibraryW(stand_in.c_str());
  if (reshade == nullptr) {
    fwprintf(stderr, L"cannot load %ls (error %lu)\n", stand_in.c_str(), GetLastError());
    return 1;
  }
  const auto open = reinterpret_cast<OpenFn>(GetProcAddress(reshade, "LoadTraceOpen"));
  g_note = reinterpret_cast<NoteFn>(GetProcAddress(reshade, "LoadTraceNote"));
  const auto close = reinterpret_cast<CloseFn>(GetProcAddress(reshade, "LoadTraceClose"));
  if (open == nullptr || g_note == nullptr || close == nullptr || !open(argv[1])) {
    fwprintf(stderr, L"cannot open the trace %ls\n", argv[1]);
    return 1;
  }

  std::vector<std::pair<std::wstring, HMODULE>> loaded;
  bool failed = false;
  for (int i = 2; i < argc; ++i) {
    const std::wstring name = FileName(argv[i]);
    Note("load " + Utf8(name));
    const HMODULE module = LoadLibraryW(argv[i]);
    if (module == nullptr) {
      Note("load failed, error " + std::to_string(GetLastError()));
      failed = true;
      continue;
    }
    Note("NAME " + ExportedText(module, "NAME"));
    Note("DESCRIPTION " + ExportedText(module, "DESCRIPTION"));
    loaded.emplace_back(name, module);
  }
  for (auto it = loaded.rbegin(); it != loaded.rend(); ++it) {
    Note("unload " + Utf8(it->first));
    FreeLibrary(it->second);
  }
  Note("done");
  close();
  return failed ? 1 : 0;
}
