cmake_minimum_required(VERSION 3.24)
project(FF7RebirthStreamingFix VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:/W4;/permissive-;/utf-8>")

# The add-on's code as a part (docs/one-addon.md, step 3b): an object library, every object kept, for this add-on and
# the combined one; what links it gets the shared headers.
add_library(StreamingFixPart OBJECT src/addon.cpp)
target_include_directories(StreamingFixPart PRIVATE src PUBLIC .. ../third_party/reshade ../third_party/imgui)

# The ReShade add-on on its own: the part and its DllMain, with a version resource for ReShade's add-on list.
configure_file(src/version.rc.in version.rc @ONLY)
add_library(FF7RebirthStreamingFix SHARED src/dll_main.cpp ${CMAKE_CURRENT_BINARY_DIR}/version.rc)
target_link_libraries(FF7RebirthStreamingFix PRIVATE StreamingFixPart)
set_target_properties(FF7RebirthStreamingFix PROPERTIES SUFFIX ".addon64")

# Runs the add-on's search on the game's executable mapped as an image, and its change and the way back.
add_executable(streaming_fix_test tests/game_code_test.cpp)
target_include_directories(streaming_fix_test PRIVATE src ..)

# Runs the add-on's change to ReShade's log file (src/log_file.hpp) on files of its own: needs no game.
add_library(log_probe SHARED tests/log_probe.cpp)
target_include_directories(log_probe PRIVATE src)
add_executable(log_file_test tests/log_file_test.cpp)
add_dependencies(log_file_test log_probe)
target_include_directories(log_file_test PRIVATE src)
