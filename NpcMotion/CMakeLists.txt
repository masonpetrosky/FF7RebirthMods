cmake_minimum_required(VERSION 3.24)
project(FF7RebirthNpcMotion VERSION 0.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:/W4;/permissive-;/utf-8>")

# NVIDIA's DLSS SDK (the NGX headers; the static library only for tests/rr_test.cpp) is downloaded by
# tools/fetch_dlss_sdk.ps1 and stays under NVIDIA's license.
set(DLSS_SDK_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/dlss CACHE PATH "NVIDIA DLSS SDK directory")
if(NOT EXISTS ${DLSS_SDK_DIR}/include/nvsdk_ngx_helpers_dlssd_d3d.h)
  message(FATAL_ERROR "DLSS SDK not found in ${DLSS_SDK_DIR}. Run tools/fetch_dlss_sdk.ps1 first.")
endif()

# The code our add-ons share (common/CMakeLists.txt), when this folder builds alone.
if(NOT TARGET ff7r_common)
  add_subdirectory(../common ${CMAKE_BINARY_DIR}/common)
endif()

# Ray Reconstruction's guides pass (src/rr_guides.hlsl), compiled to DXIL headers with the pinned DXC release
# (tools/fetch_dxc.ps1 -> third_party/dxc/release/bin/x64, matching RayTracing) when present, else the Windows SDK's
# dxc beside fxc: shader(<symbol> <file> <profile> <entry>) writes ${SHADER_DIR}/<symbol>.h.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/dxc/release/bin/x64/dxc.exe")
  set(NPCMOTION_DXC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/dxc/release/bin/x64")
else()
  find_program(FXC fxc REQUIRED)
  get_filename_component(NPCMOTION_DXC_DIR ${FXC} DIRECTORY)
endif()
find_program(NPCMOTION_DXC dxc HINTS ${NPCMOTION_DXC_DIR} NO_DEFAULT_PATH NO_CACHE REQUIRED)
set(SHADER_DIR ${CMAKE_CURRENT_BINARY_DIR}/shaders)
set(SHADER_HEADERS)
function(shader symbol file profile entry)
  set(header ${SHADER_DIR}/${symbol}.h)
  add_custom_command(
    OUTPUT ${header}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${SHADER_DIR}
    COMMAND ${NPCMOTION_DXC} -nologo -T ${profile} -E ${entry} -O3 -HV 2021 -Vn ${symbol} -Fh ${header} ${CMAKE_CURRENT_SOURCE_DIR}/src/${file}
    DEPENDS src/${file} ${NPCMOTION_DXC} "${NPCMOTION_DXC_DIR}/dxcompiler.dll"
    VERBATIM)
  set(SHADER_HEADERS ${SHADER_HEADERS} ${header} PARENT_SCOPE)
endfunction()
shader(kRrGuides rr_guides.hlsl cs_6_0 Guides)
shader(kRrShowGuide rr_guides.hlsl cs_6_0 ShowGuide)
shader(kFgExtractUIAlpha fg_ui_alpha.hlsl cs_6_0 ExtractUIAlpha)

if("$ENV{FF7_MARKER_TRIAL}" STREQUAL "1")
  shader(kMarkerTrial marker_trial.hlsl cs_6_0 Pickup)
  add_executable(marker_trial_test tests/marker_trial_test.cpp ${SHADER_DIR}/kMarkerTrial.h)
  target_include_directories(marker_trial_test PRIVATE src ${SHADER_DIR})
  target_include_directories(marker_trial_test SYSTEM PRIVATE ${DLSS_SDK_DIR}/include)
  target_link_libraries(marker_trial_test PRIVATE d3d12 dxgi dxguid)
  set_source_files_properties(src/addon.cpp src/motion.cpp src/dlss_fg.cpp PROPERTIES COMPILE_DEFINITIONS FF7_MARKER_TRIAL)
endif()

set(RR_SOURCES src/ray_reconstruction.cpp src/rr_guides.cpp ${SHADER_HEADERS})

# The add-on's code as a part (docs/one-addon.md, step 3b): an object library, every object kept, for this add-on and
# the combined one; what links it gets the shared headers.
add_library(NpcMotionPart OBJECT src/addon.cpp src/game_patches.cpp src/motion.cpp src/skin_shaders.cpp
  src/descriptor_mirror.cpp src/dlss_fg.cpp src/dlss_probe.cpp
  ${RR_SOURCES})
target_include_directories(NpcMotionPart PRIVATE src PUBLIC .. PRIVATE ${SHADER_DIR}
  PUBLIC ../third_party/reshade ../third_party/imgui)
target_include_directories(NpcMotionPart SYSTEM PRIVATE ${DLSS_SDK_DIR}/include)
target_link_libraries(NpcMotionPart PUBLIC ff7r_common d3d12 dxgi dxguid version)

# The ReShade add-on on its own: the part and its DllMain, with a version resource for ReShade's add-on list.
configure_file(src/version.rc.in version.rc @ONLY)
add_library(FF7RebirthNpcMotion SHARED src/dll_main.cpp ${CMAKE_CURRENT_BINARY_DIR}/version.rc)
target_link_libraries(FF7RebirthNpcMotion PRIVATE NpcMotionPart)

# Offline check of Ray Reconstruction's path on this PC (D3D12 debug layer, NGX initialised like the game's, the game's
# own nvngx_dlssd.dll): rr_test.exe <the game's Win64 folder> <scratch folder>.
if(EXISTS ${DLSS_SDK_DIR}/lib/nvsdk_ngx_s.lib)
  add_executable(rr_test tests/rr_test.cpp ${RR_SOURCES})
  target_compile_definitions(rr_test PRIVATE NPCMOTION_RR_WITH_NGX_LIBRARY)
  target_include_directories(rr_test PRIVATE src .. ${SHADER_DIR})
  target_include_directories(rr_test SYSTEM PRIVATE ${DLSS_SDK_DIR}/include)
  target_link_libraries(rr_test PRIVATE ${DLSS_SDK_DIR}/lib/nvsdk_ngx_s.lib d3d12 dxgi dxguid version)
  # The Super Resolution model a DLSS library runs per mode and hint: dlss_preset_check.exe <folder with nvngx_dlss.dll>.
  add_executable(dlss_preset_check tools/dlss_preset_check.cpp)
  target_include_directories(dlss_preset_check PRIVATE src ..)
  target_include_directories(dlss_preset_check SYSTEM PRIVATE ${DLSS_SDK_DIR}/include)
  target_link_libraries(dlss_preset_check PRIVATE ${DLSS_SDK_DIR}/lib/nvsdk_ngx_s.lib d3d12 dxgi dxguid version)
  # Ray Reconstruction offline on a capture's frame, the colour a frame given (RayTracing/docs/plan.md,
  # "Ray Reconstruction offline"): rr_frames.exe <the game's Win64 folder> <scratch folder> --view ... (its header).
  add_executable(rr_frames tests/rr_frames.cpp ${RR_SOURCES})
  target_compile_definitions(rr_frames PRIVATE NPCMOTION_RR_WITH_NGX_LIBRARY)
  target_include_directories(rr_frames PRIVATE src .. ${SHADER_DIR})
  target_include_directories(rr_frames SYSTEM PRIVATE ${DLSS_SDK_DIR}/include)
  target_link_libraries(rr_frames PRIVATE ${DLSS_SDK_DIR}/lib/nvsdk_ngx_s.lib d3d12 dxgi dxguid version)
endif()
set_target_properties(FF7RebirthNpcMotion PROPERTIES SUFFIX ".addon64")

# Offline checks for SR adapter selection, scoped game hints and RR library compatibility.
add_executable(rr_completion_test tests/rr_completion_test.cpp)
target_include_directories(rr_completion_test PRIVATE ..)
add_executable(rr_camera_test tests/rr_camera_test.cpp)
target_include_directories(rr_camera_test PRIVATE src)
add_executable(rr_preset_test tests/rr_preset_test.cpp)
target_include_directories(rr_preset_test PRIVATE src ..)

add_executable(dynamic_fg_test tests/dynamic_fg_test.cpp ${SHADER_DIR}/kFgExtractUIAlpha.h)
target_include_directories(dynamic_fg_test PRIVATE src .. ${SHADER_DIR})
target_link_libraries(dynamic_fg_test PRIVATE d3d12 dxgi dxguid)

# The HDR UI pass with real command lists and synthetic textures, independent of the game's Streamline version.
add_executable(fg_ui_alpha_test tests/fg_ui_alpha_test.cpp ${SHADER_DIR}/kFgExtractUIAlpha.h)
target_include_directories(fg_ui_alpha_test PRIVATE src .. ${SHADER_DIR})
target_include_directories(fg_ui_alpha_test SYSTEM PRIVATE ${DLSS_SDK_DIR}/include)
target_link_libraries(fg_ui_alpha_test PRIVATE d3d12 dxgi dxguid)

# Pose reuse across game frames and generated presents.
add_executable(bone_history_test tests/bone_history_test.cpp)
target_include_directories(bone_history_test PRIVATE src)

# Offline check of what the descriptor heaps' slots show (src/heap_views.hpp); --time: what following the copies takes.
add_executable(heap_views_test tests/heap_views_test.cpp)
target_include_directories(heap_views_test PRIVATE src)

# Offline check of the bone register lookup against shaders saved from a capture (tools/rdc_scripts/rdc_shaderdump.py).
add_executable(reflect_test tests/reflect_test.cpp)
target_link_libraries(reflect_test PRIVATE ff7r_common dxguid)

# Finds the dynamic resolution menu code in the game's executable and checks the redirected loops' values.
add_executable(resolution_menu_test tests/resolution_menu_test.cpp)
target_include_directories(resolution_menu_test PRIVATE src ..)

# Runs the texture bias routine the way the game enters it.
enable_language(ASM_MASM)
add_executable(bias_routine_test tests/bias_routine_test.cpp tests/bias_routine_test.asm)
target_include_directories(bias_routine_test PRIVATE src)
