// FF7 Rebirth Shown Frames: a development add-on (not shipped) that keeps every picture the game hands to the display,
// Frame Generation's included, for NpcMotion/tools/fg_hud.py.
//
// Frame Generation presents a generated picture and the game's own a fraction of a millisecond apart, and the card
// spaces them out: Windows' desktop capture sees one of the two. ReShade's present event sees both. When the file "go"
// appears in kFolder (build/shown), the next presents' back buffers are copied to memory (2.6 GB: 80 pictures in 4K
// HDR10) and then written to frames.bin, with a line each in frames.csv: the performance counter at its present, the
// back buffer's index. The copies cost the session time and memory: never measure a speed with this loaded.
//
// Loaded for one session by NpcMotion/tools/nvidia_files_session.py --with. SPDX-License-Identifier: MIT

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <reshade.hpp>
#include <thread>
#include <vector>

extern "C" __declspec(dllexport) const char* NAME = "FF7 Rebirth Shown Frames";
extern "C" __declspec(dllexport) const char* DESCRIPTION =
    "Development tool: keeps every picture handed to the display, generated ones included.";

using namespace reshade::api;

namespace {

const std::filesystem::path kFolder = SHOWN_FRAMES_FOLDER;
constexpr uint64_t kMemory = 2600ull << 20;

enum class State { kIdle, kAsked, kCopying, kCopied };
std::atomic<State> g_state{State::kIdle};
std::atomic<bool> g_quit{false};
std::thread g_worker;

struct Picture {
  resource buffer{0};
  int64_t time = 0;
  uint32_t index = 0;
};
// The presenting thread's while kCopying, the worker's once kCopied.
std::vector<Picture> g_pictures;
size_t g_next = 0;
device* g_device = nullptr;
command_queue* g_queue = nullptr;
uint32_t g_width = 0, g_height = 0, g_pitch = 0, g_format = 0;

void Log(const char* text) {
  reshade::log::message(reshade::log::level::info, text);
}

bool Prepare(command_queue* queue, swapchain* chain) {
  device* const dev = chain->get_device();
  const resource_desc desc = dev->get_resource_desc(chain->get_current_back_buffer());
  g_device = dev;
  g_queue = queue;
  g_width = desc.texture.width;
  g_height = desc.texture.height;
  g_format = static_cast<uint32_t>(desc.texture.format);
  g_pitch = (format_row_pitch(desc.texture.format, g_width) + 255) & ~255u;  // D3D12's row alignment
  const uint64_t bytes = uint64_t{g_pitch} * g_height;
  for (uint64_t left = kMemory; left >= bytes; left -= bytes) {
    Picture picture;
    if (!dev->create_resource(resource_desc(bytes, memory_heap::readback, resource_usage::copy_dest), nullptr,
                              resource_usage::copy_dest, &picture.buffer))
      break;
    g_pictures.push_back(picture);
  }
  g_next = 0;
  return !g_pictures.empty();
}

void OnPresent(command_queue* queue, swapchain* chain, const rect*, const rect*, uint32_t, const rect*) {
  State state = g_state.load(std::memory_order_acquire);
  if (state == State::kAsked) {
    state = Prepare(queue, chain) ? State::kCopying : State::kIdle;
    g_state.store(state, std::memory_order_release);
    return;  // (making the buffers took a while: the pictures begin with the next present)
  }
  if (state != State::kCopying || chain->get_device() != g_device || queue != g_queue) return;
  Picture& picture = g_pictures[g_next];
  LARGE_INTEGER now;
  QueryPerformanceCounter(&now);
  picture.time = now.QuadPart;
  picture.index = chain->get_current_back_buffer_index();
  const resource back = chain->get_current_back_buffer();
  command_list* const list = queue->get_immediate_command_list();
  list->barrier(back, resource_usage::present, resource_usage::copy_source);
  const uint32_t pixel = format_row_pitch(static_cast<format>(g_format), 1);
  list->copy_texture_to_buffer(back, 0, nullptr, picture.buffer, 0, g_pitch / pixel, g_height);
  list->barrier(back, resource_usage::copy_source, resource_usage::present);
  queue->flush_immediate_command_list();
  if (++g_next == g_pictures.size()) g_state.store(State::kCopied, std::memory_order_release);
}

void Write() {
  LARGE_INTEGER frequency;
  QueryPerformanceFrequency(&frequency);
  FILE *pictures = nullptr, *lines = nullptr;
  if (_wfopen_s(&pictures, (kFolder / "frames.part").c_str(), L"wb") != 0) return;
  if (_wfopen_s(&lines, (kFolder / "frames.csv").c_str(), L"w") != 0) {
    fclose(pictures);
    return;
  }
  fprintf(lines, "# %u x %u, pitch %u, format %u, counter %lld a second\nframe,time,buffer\n", g_width, g_height,
          g_pitch, g_format, static_cast<long long>(frequency.QuadPart));
  const uint64_t bytes = uint64_t{g_pitch} * g_height;
  int written = 0;
  for (const Picture& picture : g_pictures) {
    void* data = nullptr;
    if (g_device->map_buffer_region(picture.buffer, 0, bytes, map_access::read_only, &data)) {
      fwrite(data, 1, bytes, pictures);
      g_device->unmap_buffer_region(picture.buffer);
      fprintf(lines, "%d,%lld,%u\n", written++, static_cast<long long>(picture.time), picture.index);
    }
    g_device->destroy_resource(picture.buffer);
  }
  g_pictures.clear();
  fclose(lines);
  fclose(pictures);
  std::error_code ignored;
  std::filesystem::rename(kFolder / "frames.part", kFolder / "frames.bin", ignored);  // (there = whole)
  Log("[ShownFrames] written");
}

void Work() {
  while (!g_quit.load()) {
    Sleep(20);
    std::error_code ignored;
    if (g_state.load() == State::kIdle && std::filesystem::remove(kFolder / "go", ignored)) {
      g_state.store(State::kAsked);
    } else if (g_state.load(std::memory_order_acquire) == State::kCopied) {
      Sleep(500);  // (the last copies are long done on the GPU then)
      Write();
      g_state.store(State::kIdle);
    }
  }
}

}  // namespace

extern "C" __declspec(dllexport) bool AddonInit(HMODULE addon, HMODULE reshade_module) {
  if (!reshade::register_addon(addon, reshade_module)) return false;
  reshade::register_event<reshade::addon_event::present>(OnPresent);
  g_worker = std::thread(Work);
  Log("[ShownFrames] waits for its file");
  return true;
}

extern "C" __declspec(dllexport) void AddonUninit(HMODULE addon, HMODULE reshade_module) {
  g_quit.store(true);
  if (g_worker.joinable()) g_worker.join();
  reshade::unregister_event<reshade::addon_event::present>(OnPresent);
  reshade::unregister_addon(addon, reshade_module);
}
