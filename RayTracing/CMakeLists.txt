cmake_minimum_required(VERSION 3.24)
project(FF7RebirthRayTracing VERSION 0.0.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:/W4;/permissive-;/utf-8>")

# Our compute shaders, compiled to DXIL headers with the Windows SDK's dxc (which signs them with the dxil.dll next to
# it): shader(<symbol> <file> <profile> <entry> [<NAME=value> ...]) writes ${SHADER_DIR}/<symbol>.h, compiled with those
# defines. (NPC Motion's rule.)
find_program(FXC fxc REQUIRED)
get_filename_component(SDK_BIN_DIR ${FXC} DIRECTORY)
find_program(DXC dxc HINTS ${SDK_BIN_DIR} NO_DEFAULT_PATH REQUIRED)
set(SHADER_DIR ${CMAKE_CURRENT_BINARY_DIR}/shaders)
set(SHADER_HEADERS)
function(shader symbol file profile entry)
  set(header ${SHADER_DIR}/${symbol}.h)
  set(defines)
  foreach(define ${ARGN})
    list(APPEND defines -D ${define})
  endforeach()
  add_custom_command(
    OUTPUT ${header}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${SHADER_DIR}
    COMMAND ${DXC} -nologo -T ${profile} -E ${entry} -O3 -HV 2021 -I ${CMAKE_CURRENT_SOURCE_DIR}/src ${defines} -Vn ${symbol} -Fh ${header} ${CMAKE_CURRENT_SOURCE_DIR}/src/${file}
    DEPENDS src/${file} src/decode_core.hlsli src/alpha.hlsli src/view_layout.h
    VERBATIM)
  set(SHADER_HEADERS ${SHADER_HEADERS} ${header} PARENT_SCOPE)
endfunction()
# The capture manager's sources (capture_manager.hpp): its bookkeeping, the environment, the characters and props, the
# scenes and the depth check.
set(CAPTURE_MANAGER_SOURCES src/capture_manager.cpp src/capture_environment.cpp src/capture_draws.cpp
    src/capture_scene.cpp)
shader(kCaptureClearCounters capture_cut.hlsl cs_6_0 ClearCounters)
shader(kCaptureCut capture_cut.hlsl cs_6_0 Cut)
shader(kCaptureDecodeClear capture_decode.hlsl cs_6_0 ClearCounters)
shader(kCaptureSize capture_decode.hlsl cs_6_0 Size)
shader(kCaptureDecode capture_decode.hlsl cs_6_0 Decode)
# The offline tests' own instance and ray passes (tests/ray_passes.cpp).
shader(kAccelInstances ../tests/accel_instances.hlsl cs_6_0 Main)
shader(kRayTest ../tests/ray_test.hlsl cs_6_5 Main)
# Our passes at the game's culling, LOD, meshlet and base passes and its masked prepass (game_survey.hlsl), one set
# per pass kind.
foreach(kind Culling=1 Lod=2 Meshlet=3 Base=4 Masked=5)
  string(REPLACE "=" ";" parts ${kind})
  list(GET parts 0 name)
  list(GET parts 1 number)
  foreach(entry Clear Mark Describe Copy Finish)
    shader(kSurvey${name}${entry} game_survey.hlsl cs_6_0 ${entry} KIND=${number})
  endforeach()
endforeach()
# The base pass's decode through the game's tables (game_survey.hlsl, "Base pass only").
shader(kSurveyBaseSize game_survey.hlsl cs_6_0 SizeFromGame KIND=4)
shader(kSurveyBasePlace game_survey.hlsl cs_6_0 PlaceFromGame KIND=4)
shader(kSurveyBaseDecode game_survey.hlsl cs_6_0 DecodeFromGame KIND=4)
shader(kSurveyBaseDecodeFinish game_survey.hlsl cs_6_0 DecodeFinish KIND=4)
# The masked prepass's masks (game_survey.hlsl, "Masks").
shader(kSurveyMaskedClaim game_survey.hlsl cs_6_0 ClaimMasks KIND=5)
shader(kSurveyMaskedCopyMasks game_survey.hlsl cs_6_0 CopyMasks KIND=5)
shader(kSurveyMaskedMasksFinish game_survey.hlsl cs_6_0 MasksFinish KIND=5)
# The check in game: one group's TLAS instances, then rays through the game's depth samples.
shader(kGroupInstances group_instances.hlsl cs_6_0 Main)
shader(kMeshRecords mesh_records.hlsl cs_6_0 Main)
# Stage 2: the sun's visibility by ray tracing (offline form).
shader(kSunVisibility sun_shadow.hlsl cs_6_5 Visibility)
shader(kSunVisibilityDetail sun_shadow.hlsl cs_6_5 Visibility DETAIL=1)  # the test's diagnosis
shader(kSunVS sun_shadow.hlsl vs_6_5 SunVS PIXEL=1)  # the game's form: into the light attenuation texture
shader(kSunPS sun_shadow.hlsl ps_6_5 SunPS PIXEL=1)
# The offline test's stand-in for the game's sun draw (tests/fake_sun.hlsl).
shader(kFakeSunVS ../tests/fake_sun.hlsl vs_6_0 FakeVS)
shader(kFakeSunPS ../tests/fake_sun.hlsl ps_6_0 FakePS)
shader(kDepthCheckClear depth_check.hlsl cs_6_5 Clear)
shader(kDepthCheck depth_check.hlsl cs_6_5 Check)
shader(kDepthCheckSample depth_check.hlsl cs_6_5 Sample)
# Characters and props: a section's geometry (skinned or not) and its instances.
shader(kDrawGeometry draw_geometry.hlsl cs_6_0 Geometry SKINNED=0)
shader(kDrawCopyMask draw_geometry.hlsl cs_6_0 CopyMask)
shader(kDrawGeometrySkinned draw_geometry.hlsl cs_6_0 Geometry SKINNED=1)
shader(kDrawCharacterInstance draw_geometry.hlsl cs_6_0 CharacterInstance)
shader(kDrawPropInstances draw_geometry.hlsl cs_6_0 PropInstances)
shader(kDrawClearCounters draw_geometry.hlsl cs_6_0 ClearCounters)

# The ReShade add-on (stage 2: ray-traced sun shadows), with a version resource for ReShade's add-on list.
configure_file(src/version.rc.in version.rc @ONLY)
add_library(FF7RebirthRayTracing SHARED src/addon.cpp src/addon_pipelines.cpp src/addon_lists.cpp src/addon_passes.cpp
            src/descriptors.cpp src/dxil_names.cpp src/shader_reflection.cpp
            src/game_passes.cpp src/survey.cpp src/capture.cpp ${CAPTURE_MANAGER_SOURCES} src/compute.cpp src/accel.cpp
            src/draws.cpp src/sun_pass.cpp ${CMAKE_CURRENT_BINARY_DIR}/version.rc ${SHADER_HEADERS})
target_include_directories(FF7RebirthRayTracing PRIVATE src ${SHADER_DIR} ${CMAKE_CURRENT_BINARY_DIR} third_party/reshade third_party/imgui)
# build_info.h: the commit the add-on is built from, for its log (cmake/build_info.cmake, run at every build).
add_custom_target(build_info
  COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR} -DOUT=${CMAKE_CURRENT_BINARY_DIR}/build_info.h
          -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/build_info.cmake
  BYPRODUCTS ${CMAKE_CURRENT_BINARY_DIR}/build_info.h)
add_dependencies(FF7RebirthRayTracing build_info)
target_link_libraries(FF7RebirthRayTracing PRIVATE d3d12)
set_target_properties(FF7RebirthRayTracing PROPERTIES SUFFIX ".addon64")

# Offline check of the pipeline recognition on shader containers dumped from captures (tests/reflect_test.cpp).
add_executable(reflect_test tests/reflect_test.cpp src/dxil_names.cpp src/shader_reflection.cpp)
target_include_directories(reflect_test PRIVATE src)

# Offline check of the environment capture's cut on real game data (tests/cut_test.cpp, the folder from
# tools/export_cut_reference.py).
add_executable(cut_test tests/cut_test.cpp src/capture.cpp src/compute.cpp ${SHADER_HEADERS})
target_include_directories(cut_test PRIVATE src ${SHADER_DIR})
target_link_libraries(cut_test PRIVATE d3d12)

# Offline check of the environment capture's decode on real game data and on corrupted data (tests/decode_test.cpp,
# the folder from tools/export_decode_reference.py).
add_executable(decode_test tests/decode_test.cpp src/capture.cpp src/compute.cpp ${SHADER_HEADERS})
target_include_directories(decode_test PRIVATE src tests ${SHADER_DIR})
target_link_libraries(decode_test PRIVATE d3d12)

# Offline check of the acceleration structures over the capture: one dispatch's BLASes, instances and TLAS, rays
# against two CPU references (tests/rt_test.cpp, the folder from tools/export_rt_reference.py).
add_executable(rt_test tests/rt_test.cpp tests/ray_passes.cpp src/capture.cpp src/accel.cpp src/compute.cpp
               ${SHADER_HEADERS})
target_include_directories(rt_test PRIVATE src tests ${SHADER_DIR})
target_link_libraries(rt_test PRIVATE d3d12)

# Offline check of which pipelines are the game's culling, LOD, meshlet and base passes (tests/pass_test.cpp).
add_executable(pass_test tests/pass_test.cpp src/game_passes.cpp src/shader_reflection.cpp)
target_include_directories(pass_test PRIVATE src)

# Offline check of the View members our code reads (src/view_layout.h) in the game's shaders (tests/view_layout_test.cpp).
add_executable(view_layout_test tests/view_layout_test.cpp src/dxil_names.cpp src/game_passes.cpp
               src/shader_reflection.cpp)
target_include_directories(view_layout_test PRIVATE src)

# Offline check of our passes at the game's environment passes on fake game tables built from the Kalm capture's
# buffers (tests/survey_test.cpp), with GPU-based validation: referenced groups, fingerprints, sizes and copies.
add_executable(survey_test tests/survey_test.cpp src/survey.cpp src/game_passes.cpp src/shader_reflection.cpp src/compute.cpp
               ${SHADER_HEADERS})
target_include_directories(survey_test PRIVATE src tests ${SHADER_DIR})
target_link_libraries(survey_test PRIVATE d3d12)

# Offline check of the masks on the Kalm capture's masked prepass dispatch 4564 and its masks (tests/masks_test.cpp):
# the claims its batch makes and every mask's bits against the BC4 data decoded in Python.
add_executable(masks_test tests/masks_test.cpp src/survey.cpp src/game_passes.cpp src/shader_reflection.cpp src/compute.cpp
               ${SHADER_HEADERS})
target_include_directories(masks_test PRIVATE src tests ${SHADER_DIR})
target_link_libraries(masks_test PRIVATE d3d12)

# Offline check of the character and prop passes on Kalm's base pass draws (tests/draws_test.cpp).
add_executable(draws_test tests/draws_test.cpp tests/ray_passes.cpp src/draws.cpp src/accel.cpp src/compute.cpp
               ${SHADER_HEADERS})
target_include_directories(draws_test PRIVATE src tests ${SHADER_DIR})
target_link_libraries(draws_test PRIVATE d3d12)

# Offline check of the capture manager over simulated frames on fake game tables (tests/manager_test.cpp): surveys,
# copies, cuts and readbacks through its own fences, against the game's views and the Python cut.
add_executable(manager_test tests/manager_test.cpp ${CAPTURE_MANAGER_SOURCES} src/capture.cpp src/survey.cpp
               src/game_passes.cpp src/shader_reflection.cpp src/compute.cpp src/accel.cpp src/draws.cpp
               ${SHADER_HEADERS})
target_include_directories(manager_test PRIVATE src tests ${SHADER_DIR})
target_link_libraries(manager_test PRIVATE d3d12)

# Offline check of the masked surfaces end to end on the Kalm frame's masked group (tests/masked_scene_test.cpp): its
# masks captured at its masked prepass, and the check against the frame's depth with and without them.
add_executable(masked_scene_test tests/masked_scene_test.cpp ${CAPTURE_MANAGER_SOURCES} src/capture.cpp src/survey.cpp
               src/game_passes.cpp src/shader_reflection.cpp src/compute.cpp src/accel.cpp src/draws.cpp
               ${SHADER_HEADERS})
target_include_directories(masked_scene_test PRIVATE src tests ${SHADER_DIR})
target_link_libraries(masked_scene_test PRIVATE d3d12)

# Offline check of the sun's visibility by ray tracing on the Kalm frame against the game's shadows
# (tests/sun_shadow_test.cpp): no false shadows where we find an occluder, no acne where the game is lit.
add_executable(sun_shadow_test tests/sun_shadow_test.cpp ${CAPTURE_MANAGER_SOURCES} src/capture.cpp src/survey.cpp
               src/game_passes.cpp src/shader_reflection.cpp src/compute.cpp src/accel.cpp src/draws.cpp
               src/sun_pass.cpp ${SHADER_HEADERS})
target_include_directories(sun_shadow_test PRIVATE src tests ${SHADER_DIR})
target_link_libraries(sun_shadow_test PRIVATE d3d12)
