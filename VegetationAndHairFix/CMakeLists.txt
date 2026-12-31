cmake_minimum_required(VERSION 3.24)
project(FF7RebirthVegetationAndHairFix VERSION 0.3.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:/permissive-;/utf-8>")
set(WARNINGS "$<$<COMPILE_LANGUAGE:CXX>:/W4>")

# The code our add-ons share (common/CMakeLists.txt: dxcompiler.dll's use, with DXC's DXIL hash), when this folder
# builds alone.
if(NOT TARGET ff7r_common)
  add_subdirectory(../common ${CMAKE_BINARY_DIR}/common)
endif()

# The add-on's own compute shaders, compiled to DXIL headers with the pinned DXC release (tools/fetch_dxc.ps1 ->
# third_party/dxc/release/bin/x64, matching RayTracing) when present, else the Windows SDK's dxc beside fxc:
# shader(<symbol> <file> <profile> <entry>) writes ${SHADER_DIR}/<symbol>.h.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/dxc/release/bin/x64/dxc.exe")
  set(VHFIX_DXC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/dxc/release/bin/x64")
else()
  find_program(FXC fxc REQUIRED)
  get_filename_component(VHFIX_DXC_DIR ${FXC} DIRECTORY)
endif()
find_program(VHFIX_DXC dxc HINTS ${VHFIX_DXC_DIR} NO_DEFAULT_PATH NO_CACHE REQUIRED)
set(SHADER_DIR ${CMAKE_CURRENT_BINARY_DIR}/shaders)
set(SHADER_HEADERS)
function(shader symbol file profile entry)
  set(header ${SHADER_DIR}/${symbol}.h)
  add_custom_command(
    OUTPUT ${header}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${SHADER_DIR}
    COMMAND ${VHFIX_DXC} -nologo -T ${profile} -E ${entry} -O3 -HV 2021 -Vn ${symbol} -Fh ${header} ${CMAKE_CURRENT_SOURCE_DIR}/${file}
    DEPENDS ${file} ${VHFIX_DXC} "${VHFIX_DXC_DIR}/dxcompiler.dll"
    VERBATIM)
  set(SHADER_HEADERS ${SHADER_HEADERS} ${header} PARENT_SCOPE)
endfunction()
shader(kSoftLight src/soft_edges.hlsl cs_6_0 Light)
shader(kSoftDownsample src/soft_edges.hlsl cs_6_0 Downsample)
shader(kSoftResolve src/soft_edges.hlsl cs_6_0 Resolve)
shader(kSoftFinish src/soft_edges.hlsl cs_6_0 Finish)

# The add-on's code as a part (docs/one-addon.md, step 3b): an object library, every object kept, for this add-on and
# the combined one; what links it gets the shared headers.
add_library(VegetationAndHairFixPart OBJECT src/addon.cpp src/composition.cpp src/patches.cpp src/shader_cache.cpp
  src/dxil_patcher.cpp src/soft_edges.cpp
  ${SHADER_HEADERS})
target_include_directories(VegetationAndHairFixPart PRIVATE src PUBLIC .. PRIVATE ${SHADER_DIR}
  PUBLIC ../third_party/reshade ../third_party/imgui)
target_compile_options(VegetationAndHairFixPart PRIVATE ${WARNINGS})
target_link_libraries(VegetationAndHairFixPart PUBLIC ff7r_common d3d12)

# The ReShade add-on on its own: the part and its DllMain, with a version resource for ReShade's add-on list.
configure_file(src/version.rc.in version.rc @ONLY)
add_library(FF7RebirthVegetationAndHairFix SHARED src/dll_main.cpp ${CMAKE_CURRENT_BINARY_DIR}/version.rc)
target_compile_options(FF7RebirthVegetationAndHairFix PRIVATE ${WARNINGS})
target_link_libraries(FF7RebirthVegetationAndHairFix PRIVATE VegetationAndHairFixPart)
set_target_properties(FF7RebirthVegetationAndHairFix PROPERTIES SUFFIX ".addon64")

# Offline patcher, for testing the shader patch against dumped shaders.
add_executable(dxilpatch tools/dxilpatch.cpp src/dxil_patcher.cpp)
target_include_directories(dxilpatch PRIVATE src)
target_compile_options(dxilpatch PRIVATE ${WARNINGS})
target_link_libraries(dxilpatch PRIVATE ff7r_common)

# Offline test of the soft-edge composite with the D3D12 debug layer.
shader(kTestStrandVertex tools/softedges_test.hlsl vs_6_0 StrandVertex)
shader(kTestStrandPixel tools/softedges_test.hlsl ps_6_0 StrandPixel)
add_executable(patch_worker_test tools/patch_worker_test.cpp)
target_include_directories(patch_worker_test PRIVATE src ..)

add_executable(softedges_test tools/softedges_test.cpp src/soft_edges.cpp ${SHADER_HEADERS})
target_include_directories(softedges_test PRIVATE .. src ${SHADER_DIR})
target_compile_options(softedges_test PRIVATE ${WARNINGS})
target_link_libraries(softedges_test PRIVATE d3d12 dxgi)
