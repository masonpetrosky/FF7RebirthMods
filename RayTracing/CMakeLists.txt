cmake_minimum_required(VERSION 3.24)
project(FF7RebirthRayTracing VERSION 0.0.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:/W4;/permissive-;/utf-8>")

# The ReShade add-on (stage 1 probe build for now), with a version resource for ReShade's add-on list.
configure_file(src/version.rc.in version.rc @ONLY)
add_library(FF7RebirthRayTracing SHARED src/addon.cpp src/descriptors.cpp src/dxil_names.cpp src/shader_reflection.cpp
            ${CMAKE_CURRENT_BINARY_DIR}/version.rc)
target_include_directories(FF7RebirthRayTracing PRIVATE src third_party/reshade third_party/imgui)
target_link_libraries(FF7RebirthRayTracing PRIVATE d3d12)
set_target_properties(FF7RebirthRayTracing PROPERTIES SUFFIX ".addon64")

# Offline check of the pipeline recognition on shader containers dumped from captures (tests/reflect_test.cpp).
add_executable(reflect_test tests/reflect_test.cpp src/dxil_names.cpp src/shader_reflection.cpp)
target_include_directories(reflect_test PRIVATE src)
