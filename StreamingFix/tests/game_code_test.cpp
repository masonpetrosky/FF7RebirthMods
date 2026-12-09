// Checks the Streaming Fix add-on's search (src/game_code.hpp) on the game's executable, mapped as an image the way
// Windows maps it for the game (none of its code runs): the engine's count of upload pages to keep is found from its
// console variable's registration, holds Unreal's 5, and is read by exactly one trim of the page pool; a variable no
// trim reads is refused.
// usage: streaming_fix_test.exe [path to ff7rebirth_.exe]
// SPDX-License-Identifier: MIT

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <atomic>
#include <cstdio>
#include <vector>

#include "game_code.hpp"

namespace code = streamingfix::game_code;

namespace {

int g_failures = 0;

void Expect(bool ok, const char* what) {
  std::printf("%s: %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) ++g_failures;
}

}  // namespace

int main(int argc, char** argv) {
  const char* path = argc > 1 ? argv[1]
                              : "C:\\Program Files (x86)\\Steam\\steamapps\\common\\FINAL FANTASY VII "
                                "REBIRTH\\End\\Binaries\\Win64\\ff7rebirth_.exe";
  HMODULE module = LoadLibraryExA(path, nullptr, DONT_RESOLVE_DLL_REFERENCES);
  if (module == nullptr) {
    std::fprintf(stderr, "cannot map %s (error %lu)\n", path, GetLastError());
    return 2;
  }
  const code::Image image = code::Sections(module);
  std::printf("%s mapped at %p: .text %zu bytes, .rdata %zu, .data %zu\n", path, static_cast<void*>(image.base),
              image.text.size, image.rdata.size, image.data.size);
  LARGE_INTEGER f, t0, t1;
  QueryPerformanceFrequency(&f);

  QueryPerformanceCounter(&t0);
  int32_t* const pages = code::FindPagesKept(image);
  QueryPerformanceCounter(&t1);
  Expect(pages != nullptr, "d3d12.FastAllocator.MinPagesToRetain's variable found, with exactly one trim reading it");
  if (pages == nullptr) return 1;
  std::printf("      variable rva 0x%X = %d; found in %.0f ms\n", image.Rva(pages), *pages,
              1000.0 * static_cast<double>(t1.QuadPart - t0.QuadPart) / static_cast<double>(f.QuadPart));
  Expect(*pages == 5, "it holds Unreal's 5");

  const std::vector<const uint8_t*> trims = code::FindTrims(image, pages);
  for (const uint8_t* p : trims) std::printf("      trim's load at rva 0x%X\n", image.Rva(p));
  Expect(trims.size() == 1 && image.text.Contains(trims[0], code::kLoadEaxSize), "the trim is in the game's code");

  // The change and the way back, as the add-on makes them.
  const int32_t game = *pages;
  std::atomic_ref<int32_t>(*pages).store(64);
  Expect(*pages == 64, "the count written");
  std::atomic_ref<int32_t>(*pages).store(game);
  Expect(*pages == 5, "and put back");

  // A variable that no trim reads (the integer next to it) is not taken for the engine's.
  Expect(code::FindTrims(image, pages + 1).empty(), "no trim reads the integer after it");

  std::printf("%s\n", g_failures == 0 ? "all checks passed" : "CHECKS FAILED");
  return g_failures == 0 ? 0 : 1;
}
