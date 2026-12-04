cmake_minimum_required(VERSION 3.20)
project(vr-pixel-refresher VERSION 0.3.1 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# OpenXR headers and loader. The loader is built as libopenxr_loader.so and
# looked up next to the binary (the SDK's static loader cannot be consumed
# through FetchContent).
include(FetchContent)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_API_LAYERS OFF CACHE BOOL "" FORCE)
set(BUILD_CONFORMANCE_TESTS OFF CACHE BOOL "" FORCE)
set(DYNAMIC_LOADER ON CACHE BOOL "" FORCE)
FetchContent_Declare(openxr
  GIT_REPOSITORY https://github.com/KhronosGroup/OpenXR-SDK.git
  GIT_TAG release-1.1.65
  GIT_SHALLOW TRUE
  EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(openxr)

find_package(Vulkan REQUIRED)
find_program(GLSLC glslc REQUIRED)

# Compile the shaders to SPIR-V and embed them as C arrays.
set(SHADER_OUT ${CMAKE_CURRENT_BINARY_DIR}/shaders)
file(MAKE_DIRECTORY ${SHADER_OUT})
set(SHADER_INCS)
foreach(SHADER fullscreen.vert pattern.frag)
  set(SRC ${CMAKE_CURRENT_SOURCE_DIR}/shaders/${SHADER})
  set(OUT ${SHADER_OUT}/${SHADER}.inc)
  add_custom_command(OUTPUT ${OUT}
    COMMAND ${GLSLC} -O -mfmt=c -o ${OUT} ${SRC}
    DEPENDS ${SRC} VERBATIM)
  list(APPEND SHADER_INCS ${OUT})
endforeach()

add_executable(vr-pixel-refresher src/main.cpp ${SHADER_INCS})
target_include_directories(vr-pixel-refresher PRIVATE ${SHADER_OUT} third_party)
target_compile_definitions(vr-pixel-refresher PRIVATE APP_VERSION="${PROJECT_VERSION}")
# -funsigned-char: the bundled font table is a plain char array holding values above 127, which
# only compiles where char is unsigned (it is on ARM, it is not on x86).
target_compile_options(vr-pixel-refresher PRIVATE -Wall -Wextra -Wno-missing-field-initializers -funsigned-char)
target_link_libraries(vr-pixel-refresher PRIVATE OpenXR::openxr_loader Vulkan::Vulkan)

# The binary and the loader end up side by side in build/bin, and the binary
# looks for the loader next to itself. scripts/make-release.sh packs them from there.
# BUILD_RPATH_USE_ORIGIN keeps the absolute build folder out of the binary.
set_target_properties(vr-pixel-refresher PROPERTIES
  BUILD_RPATH_USE_ORIGIN ON
  RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set_target_properties(openxr_loader PROPERTIES LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
