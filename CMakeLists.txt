cmake_minimum_required(VERSION 3.24)
project(FF7RebirthMods LANGUAGES CXX)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Every ReShade add-on in one build tree: build\<Mod>\FF7Rebirth<Mod>.addon64 plus each mod's test tools, and the
# combined add-on, build\Combined\FF7RebirthMods.addon64 (docs/one-addon.md, step 4). Each folder's own CMakeLists.txt
# also builds on its own (cmake -S <Mod>); the ray tracing's offline tests only there. TextureUpscaler is Python and
# has no build.
add_subdirectory(common)  # what several add-ons use (docs/one-addon.md, step 3c)
add_subdirectory(Anisotropic)
add_subdirectory(FrameLimit)
add_subdirectory(NpcMotion)
add_subdirectory(RayTracing)
add_subdirectory(StreamingFix)
add_subdirectory(VegetationAndHairFix)
add_subdirectory(Combined)

# State passed from ReShade to the frame generation and indirect water hooks.
add_executable(command_list_test tools/native/command_list_test.cpp)
target_include_directories(command_list_test PRIVATE .)
set_target_properties(command_list_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
target_compile_options(command_list_test PRIVATE /W4 /permissive- /utf-8)

# Investigation tool: samples the thread stacks of the running game (tools/cpu_tools/cpu_profile.py reads its output).
add_executable(cpu_sampler tools/native/cpu_sampler.cpp)
set_target_properties(cpu_sampler PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
target_compile_definitions(cpu_sampler PRIVATE UNICODE _UNICODE)
target_compile_options(cpu_sampler PRIVATE /W4 /permissive- /utf-8)
target_link_libraries(cpu_sampler PRIVATE dbghelp psapi winmm)
# The recorder of the comparison videos (tools/compare_film.py).
add_executable(screen_film tools/native/screen_film.cpp)
set_target_properties(screen_film PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
target_compile_options(screen_film PRIVATE /W4 /permissive- /utf-8)
target_link_libraries(screen_film PRIVATE d3d11 d3dcompiler dxgi user32 winmm)

# Check tool: loads add-ons beside a stand-in ReShade that records their registrations, log lines and ini reads and
# writes (tools/native/load_trace.cpp; docs/one-addon.md, step 3b): load_trace.exe <trace file> <add-on>...
add_library(load_trace_reshade SHARED tools/native/load_trace_reshade.cpp)
add_executable(load_trace tools/native/load_trace.cpp)
add_dependencies(load_trace load_trace_reshade)
set_target_properties(load_trace_reshade load_trace PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON
  MSVC_RUNTIME_LIBRARY "MultiThreaded")
target_compile_definitions(load_trace_reshade PRIVATE UNICODE _UNICODE)
target_compile_definitions(load_trace PRIVATE UNICODE _UNICODE)
target_compile_options(load_trace_reshade PRIVATE /W4 /permissive- /utf-8)
target_compile_options(load_trace PRIVATE /W4 /permissive- /utf-8)
target_include_directories(load_trace_reshade PRIVATE third_party/reshade)

# Development add-on (not shipped): times Shader Injector's passes on the GPU in game (see the file's header).
add_library(FF7RebirthGpuTimer SHARED tools/native/gpu_timer.cpp)
set_target_properties(FF7RebirthGpuTimer PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON SUFFIX ".addon64"
  MSVC_RUNTIME_LIBRARY "MultiThreaded")
target_compile_definitions(FF7RebirthGpuTimer PRIVATE UNICODE _UNICODE)
target_compile_options(FF7RebirthGpuTimer PRIVATE /W4 /permissive- /utf-8)
target_include_directories(FF7RebirthGpuTimer PRIVATE third_party/reshade third_party/imgui)

# Development add-on (not shipped): keeps every presented picture, generated ones included (see the file's header).
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/shown")
add_library(FF7RebirthShownFrames SHARED tools/native/shown_frames.cpp)
set_target_properties(FF7RebirthShownFrames PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON SUFFIX ".addon64"
  MSVC_RUNTIME_LIBRARY "MultiThreaded")
target_compile_definitions(FF7RebirthShownFrames PRIVATE UNICODE _UNICODE
  SHOWN_FRAMES_FOLDER="${CMAKE_BINARY_DIR}/shown")
target_compile_options(FF7RebirthShownFrames PRIVATE /W4 /permissive- /utf-8)
target_include_directories(FF7RebirthShownFrames PRIVATE third_party/reshade)

# Development add-on (not shipped): forces or watches the game's rare crash at the start (see the file's header).
add_library(FF7RebirthQueueRace SHARED tools/native/queue_race.cpp)
set_target_properties(FF7RebirthQueueRace PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON SUFFIX ".addon64"
  MSVC_RUNTIME_LIBRARY "MultiThreaded")
target_compile_definitions(FF7RebirthQueueRace PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(FF7RebirthQueueRace PRIVATE /W4 /permissive- /utf-8)
target_include_directories(FF7RebirthQueueRace PRIVATE . third_party/reshade)
