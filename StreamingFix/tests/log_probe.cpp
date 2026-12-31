// A disposable add-on for the log discovery and unload test.
// SPDX-License-Identifier: MIT
#include "log_file.hpp"

extern "C" __declspec(dllexport) BOOL WINAPI Probe(LPCWSTR path, HANDLE log, HANDLE requested, HANDLE fetched) {
  namespace file = streamingfix::log_file;
  auto writer = file::WrittenTo(path, [&] {
    SetEvent(requested);
    if (WaitForSingleObject(fetched, 5000) != WAIT_OBJECT_0) return;
    DWORD bytes = 0;
    WriteFile(log, file::kMarker.data(), static_cast<DWORD>(file::kMarker.size()), &bytes, nullptr);
  });
  return writer && file::SetWriteThrough(writer.get(), false) && file::SetWriteThrough(writer.get(), true);
}
