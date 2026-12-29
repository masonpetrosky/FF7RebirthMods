// FF7 Rebirth Streaming Fix
// ReShade add-on that ends two kinds of long frames FINAL FANTASY VII REBIRTH has while it streams in what comes into
// view: running into a new area, turning the camera (docs/recon.md has the traces of both), and a rare crash at the
// start that is the engine's own.
//
// 1. The engine's upload pages. Unreal Engine 4.26 copies a streamed texture's data to the GPU through upload memory
// it takes in 4 MB pages (the D3D12 device's FD3D12FastAllocator). A page is a committed upload buffer of its own;
// creating one waits for Windows to commit and lock its memory, 2 to 4 ms, and the engine creates it while it holds
// the allocator's lock. At the end of every frame the engine throws one unused page away until
// d3d12.FastAllocator.MinPagesToRetain are left, and the game leaves that at Unreal's 5. So every burst of streaming
// creates its pages again, dozens of them one after another under the lock, and the RHI thread, which takes the same
// lock for its own uploads, waits behind the streaming threads: one frame of 30 to 100 ms where the others take 8 to
// 19. The add-on raises the engine's own setting (UploadPagesKept, 64 by default: 256 MB of system memory at most, and
// only as much as the game has once needed at the same time), so the pages a burst needs are there from the bursts
// before it, the loading screen's first. One integer in the game's data, put back when the add-on unloads. It also
// counts the page-sized upload buffers the game creates and releases, for the log and the overlay to show what the
// setting does.
//
// 2. ReShade's log file (CachedLog, log_file.hpp). ReShade writes each log line through to the disk before the call
// returns, 5 to 30 ms while the game streams, and an add-on that logs from one of the game's threads holds the frame
// for it. While this add-on is loaded the log goes through Windows' file cache instead: a line costs microseconds
// and is on the disk about a second later.
//
// 3. The crash at the start (QueueListFix). A GPU queue joins the engine's list of queues at its first command list,
// without the lock under which another thread takes memory for one entry a queue and then fills it by that list. A
// queue that joins in between is written past the end, over the memory beside it: about one start of 200 crashed ten
// seconds in. The add-on has the engine take room for four queues more: one byte of the game's code in memory, put
// back when the add-on unloads.
// SPDX-License-Identifier: MIT

#include <windows.h>

#define ImTextureID ImU64
#include <imgui.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <optional>
#include <reshade.hpp>
#include <string>
#include <unordered_set>

#include "common/addon.hpp"
#include "game_code.hpp"
#include "log_file.hpp"

using namespace reshade::api;

namespace code = streamingfix::game_code;
namespace log_file = streamingfix::log_file;

namespace {

constexpr int kDefaultPages = 64;
constexpr int kMostPages = 1024;
constexpr int kOffered[] = {0, 32, 64, 128, 256};  // by the overlay; 0 = the game's own
constexpr uint64_t kPageBytes = 4ull << 20;        // the engine's page: an upload buffer of exactly this size
constexpr uint64_t kWindowMs = 30000;              // a log line at most this often, and only when pages came or went

ff7r::Part g_part("StreamingFix");  // its log lines and settings

int32_t* g_variable = nullptr;            // the engine's count of pages to keep, in the game's data; null: not found
int32_t g_game_pages = 0;                 // its value as the add-on found it
std::atomic<int> g_pages{kDefaultPages};  // UploadPagesKept; 0 = the game's own
std::string g_status = "not loaded";

// The page-sized upload buffers the game has created and not released. A handle is in the set from its creation's
// event to its destruction's.
std::mutex g_pages_mutex;
std::unordered_set<uint64_t> g_alive;
std::atomic<uint32_t> g_created{0}, g_released{0};

// The log's window (the presents' thread; frame generation presents from a thread of its own, hence the lock).
std::mutex g_window_mutex;
uint64_t g_window_start = 0;
uint32_t g_window_created = 0, g_window_released = 0;  // the totals at the window's start
uint32_t g_present_created = 0;                        // the total at the present before
uint32_t g_window_burst = 0;                           // the most created between two presents, this window
std::atomic<uint32_t> g_most_burst{0};                 // the same, since the add-on loaded

uint8_t* g_queue_room = nullptr;      // the byte of the game's code that says how much room; null: not found
std::atomic<bool> g_queue_fix{true};  // QueueListFix
std::string g_queue_status = "not loaded";

// ReShade's log file (the add-on's load and unload, and a click in its overlay: never two at a time).
std::atomic<bool> g_cached_log{true};  // CachedLog
HANDLE g_log_file = nullptr;           // ReShade's handle to it, once found; null: not looked for, or not found
bool g_log_changed = false;            // its writes go through the file cache, by the add-on's doing
std::string g_log_status = "not loaded";

std::string Format(const char* format, ...) {
  char text[512];
  va_list args;
  va_start(args, format);
  vsnprintf(text, sizeof(text), format, args);
  va_end(args);
  return text;
}

std::string PagesName(int pages) {
  return pages > 0 ? Format("%d (%d MB)", pages, pages * static_cast<int>(kPageBytes >> 20)) : "the game's own";
}

// What the engine keeps from now on.
void Apply() {
  if (g_variable == nullptr) return;
  const int pages = g_pages.load();
  std::atomic_ref<int32_t>(*g_variable).store(pages > 0 ? pages : g_game_pages);
}

// The room for GPU queues as QueueListFix says, from here on. A single byte: no thread can read half of the change.
void ApplyQueueRoom() {
  if (g_queue_room == nullptr) return;
  const bool on = g_queue_fix.load();
  const uint8_t room = on ? code::kSafeQueueRoom : code::kGameQueueRoom;
  const bool written = *g_queue_room == room || code::WriteCode(g_queue_room, &room, 1);
  g_queue_status = !written
                       ? "Windows did not let the engine's list of GPU queues be changed: a rare crash at the start "
                         "stays possible."
                   : on ? "The engine takes room for a GPU queue that joins its list late: its rare crash at the start "
                          "cannot happen."
                        : "QueueListFix=0: the engine's list of GPU queues is as the game has it.";
  g_part.Log(written ? reshade::log::level::info : reshade::log::level::warning, g_queue_status);
}

// The log file's name, for a log line and the overlay.
std::string NameOf(HANDLE file) {
  const std::wstring path = log_file::PathOf(file);
  const std::wstring name = path.substr(path.find_last_of(L"\\/") + 1);  // (the whole of it when it has no folder)
  std::string text(name.size() * 3, '\0');
  text.resize(static_cast<size_t>(WideCharToMultiByte(CP_UTF8, 0, name.data(), static_cast<int>(name.size()),
                                                      text.data(), static_cast<int>(text.size()), nullptr, nullptr)));
  return text.empty() ? "its file" : text;
}

// ReShade's log as CachedLog says, from here on.
void ApplyLog() {
  reshade::log::level level = reshade::log::level::info;
  if (!g_cached_log.load()) {
    if (g_log_changed && log_file::SetWriteThrough(g_log_file, true)) g_log_changed = false;
    g_log_status = g_log_changed ? "CachedLog=0, but Windows did not let the mode of ReShade's log be put back: its "
                                   "lines go through the file cache until the game closes."
                                 : "CachedLog=0: every line of ReShade's log is on the disk before the game goes on, "
                                   "as ReShade opens it.";
    if (g_log_changed) level = reshade::log::level::warning;
  } else if (!g_log_changed) {
    if (g_log_file == nullptr)
      g_log_file = log_file::WrittenTo(reshade::internal::get_reshade_module_handle(), [] {
        g_part.Log(reshade::log::level::info,
                   std::string(log_file::kMarker) + " (how the add-on finds it, for CachedLog=1).");
        ff7r::Background().Flush();  // written, when it went to the add-on's own thread
      });
    const std::optional<bool> through = g_log_file != nullptr ? log_file::WriteThrough(g_log_file) : std::nullopt;
    if (g_log_file == nullptr) {
      g_log_status =
          "ReShade's log file was not found (this ReShade does not write its lines through WriteFile, or "
          "has no log file): its lines wait for the disk as before.";
      level = reshade::log::level::warning;
    } else if (through == false) {
      g_log_status = Format("ReShade's log (%s) does not wait for the disk as it is: nothing to change.",
                            NameOf(g_log_file).c_str());
    } else if (through == true && log_file::SetWriteThrough(g_log_file, false)) {
      g_log_changed = true;
      g_log_status = Format(
          "ReShade's log (%s) goes through Windows' file cache while this add-on is loaded: a log "
          "line no longer waits for the disk.",
          NameOf(g_log_file).c_str());
    } else {
      g_log_status = Format(
          "Windows did not let the mode of ReShade's log (%s) be changed: its lines wait for the "
          "disk as before.",
          NameOf(g_log_file).c_str());
      level = reshade::log::level::warning;
    }
  }
  g_part.Log(level, g_log_status);
}

void OnInitResource(device*, const resource_desc& desc, const subresource_data*, resource_usage, resource handle) {
  if (desc.type != resource_type::buffer || desc.heap != memory_heap::upload || desc.buffer.size != kPageBytes) return;
  {
    std::lock_guard lock(g_pages_mutex);
    if (!g_alive.insert(handle.handle).second) return;
  }
  g_created.fetch_add(1, std::memory_order_relaxed);
}

void OnDestroyResource(device*, resource handle) {
  {
    std::lock_guard lock(g_pages_mutex);
    if (g_alive.erase(handle.handle) == 0) return;
  }
  g_released.fetch_add(1, std::memory_order_relaxed);
}

void OnPresent(command_queue*, swapchain*, const rect*, const rect*, uint32_t, const rect*) {
  std::lock_guard lock(g_window_mutex);
  const uint32_t created = g_created.load(std::memory_order_relaxed);
  const uint32_t burst = created - g_present_created;
  g_present_created = created;
  g_window_burst = std::max(g_window_burst, burst);
  if (burst > g_most_burst.load(std::memory_order_relaxed)) g_most_burst.store(burst, std::memory_order_relaxed);
  const uint64_t now = GetTickCount64();
  if (g_window_start == 0) g_window_start = now;
  if (now - g_window_start < kWindowMs) return;
  const uint32_t released = g_released.load(std::memory_order_relaxed);
  if (created != g_window_created || released != g_window_released)
    g_part.Log(reshade::log::level::info,
               Format("Upload pages (4 MB each): %u alive; in the last %.0f s the game created %u and released %u, "
                      "at most %u between two presents.",
                      created - released, static_cast<double>(now - g_window_start) / 1000.0,
                      created - g_window_created, released - g_window_released, g_window_burst));
  g_window_start = now;
  g_window_created = created;
  g_window_released = released;
  g_window_burst = 0;
}

void OnOverlay(effect_runtime*) {
  ImGui::TextWrapped("%s", g_status.c_str());
  if (g_variable != nullptr) {
    const int pages = g_pages.load();
    if (ImGui::BeginCombo("Upload pages the engine keeps", PagesName(pages).c_str())) {
      for (int offered : kOffered) {
        if (!ImGui::Selectable(PagesName(offered).c_str(), offered == pages)) continue;
        g_pages = offered;
        g_part.WriteIniInt(L"UploadPagesKept", offered);
        Apply();
      }
      ImGui::EndCombo();
    }
    ImGui::SetItemTooltip(
        "Saved as UploadPagesKept in the ini and in effect at once. The game keeps %d and creates\n"
        "the rest again at every burst of streamed textures: long frames while running.",
        g_game_pages);
  }
  // The counts show what the game does with its pages, also where the add-on could not change it.
  const uint32_t created = g_created.load(), released = g_released.load();
  ImGui::Text("Upload pages now: %u (%u MB); created %u, released %u since the game started", created - released,
              (created - released) * static_cast<uint32_t>(kPageBytes >> 20), created, released);
  ImGui::Text("The most created between two presents: %u", g_most_burst.load());

  ImGui::Spacing();
  bool cached = g_cached_log.load();
  if (ImGui::Checkbox("ReShade's log through Windows' file cache", &cached)) {
    g_cached_log = cached;
    g_part.WriteIniInt(L"CachedLog", cached ? 1 : 0);
    ApplyLog();
  }
  ImGui::SetItemTooltip(
      "ReShade writes each log line to the disk before the game goes on, so that a crash loses none.\n"
      "While the game streams that takes 5 to 30 ms a line: a long frame whenever an add-on logs from\n"
      "one of the game's threads. Through the file cache a line costs microseconds and is on the disk\n"
      "about a second later; a crash of the game still loses none.\n"
      "Saved as CachedLog in the ini and in effect at once.");
  ImGui::TextWrapped("%s", g_log_status.c_str());

  ImGui::Spacing();
  ImGui::TextWrapped("%s", g_queue_status.c_str());  // (it matters in the first seconds: a key of the ini alone)
}

void InitializePages() {
  {  // a load after an unload (ReShade unloads its add-ons with the game's first device): nothing of that device's
    std::lock_guard lock(g_pages_mutex);
    g_alive.clear();
  }
  g_created = 0;
  g_released = 0;
  g_most_burst = 0;
  {
    std::lock_guard lock(g_window_mutex);
    g_window_start = 0;
    g_window_created = g_window_released = g_present_created = g_window_burst = 0;
  }
  g_variable = nullptr;
  g_pages = std::clamp(g_part.ReadIniInt(L"UploadPagesKept", kDefaultPages), 0, kMostPages);
  int32_t* const variable = code::FindPagesKept(code::GameImage());
  if (variable == nullptr || *variable < 0 || *variable > kMostPages) {
    g_status =
        "d3d12.FastAllocator.MinPagesToRetain was not found in the game's executable as the add-on knows it "
        "(another game version?); the game keeps its own upload pages.";
    g_part.Log(reshade::log::level::warning, g_status);
    return;
  }
  g_variable = variable;
  g_game_pages = *variable;
  Apply();
  const int pages = g_pages.load();
  g_status = pages > 0 ? Format("The engine keeps up to %s of its unused upload pages; the game's own count is %d.",
                                PagesName(pages).c_str(), g_game_pages)
                       : Format("UploadPagesKept=0: the engine keeps the game's own %d upload pages.", g_game_pages);
  g_part.Log(reshade::log::level::info, g_status);
}

void InitializeLog() {
  g_log_file = nullptr;
  g_log_changed = false;
  g_cached_log = g_part.ReadIniInt(L"CachedLog", 1) != 0;
  ApplyLog();
}

void InitializeQueueRoom() {
  g_queue_fix = g_part.ReadIniInt(L"QueueListFix", 1) != 0;
  g_queue_room = code::FindQueueRoom(code::GameImage());
  if (g_queue_room != nullptr) return ApplyQueueRoom();
  g_queue_status =
      "The engine's list of GPU queues was not found in the game's executable as the add-on knows it (another game "
      "version?): nothing is changed there.";
  g_part.Log(reshade::log::level::warning, g_queue_status);
}

void Load(HMODULE) {
  InitializeQueueRoom();
  InitializePages();
  InitializeLog();
  reshade::register_event<reshade::addon_event::init_resource>(OnInitResource);
  reshade::register_event<reshade::addon_event::destroy_resource>(OnDestroyResource);
  reshade::register_event<reshade::addon_event::present>(OnPresent);
}

void Unload() {
  reshade::unregister_event<reshade::addon_event::present>(OnPresent);
  reshade::unregister_event<reshade::addon_event::destroy_resource>(OnDestroyResource);
  reshade::unregister_event<reshade::addon_event::init_resource>(OnInitResource);
  log_file::WaitForWrites();  // (none since the log was found; the add-on's code is about to go)
}

// Puts back what the add-on changed, so that a later load finds both as the game and ReShade have them (PartsMain).
void Unloaded(bool process_ending) {
  if (process_ending) return;
  if (g_log_changed) log_file::SetWriteThrough(g_log_file, true);
  g_log_changed = false;
  g_log_file = nullptr;
  if (g_queue_room != nullptr && *g_queue_room == code::kSafeQueueRoom)
    code::WriteCode(g_queue_room, &code::kGameQueueRoom, 1);
  g_queue_room = nullptr;
  if (g_variable == nullptr) return;
  std::atomic_ref<int32_t>(*g_variable).store(g_game_pages);
  g_variable = nullptr;
}

}  // namespace

constinit const ff7r::PartEntry ff7r::parts::kStreamingFix{.part = &g_part,
                                                           .title = "Streaming Fix",
                                                           .load = Load,
                                                           .unload = Unload,
                                                           .unloaded = Unloaded,
                                                           .overlay = OnOverlay};
