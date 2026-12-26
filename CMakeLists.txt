cmake_minimum_required(VERSION 3.24)
project(FrameWarp VERSION 3.0.0 LANGUAGES CXX)

if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "FrameWarp requires Windows, MSVC and x64.")
endif()
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(LATEWARP_DLL "${CMAKE_CURRENT_SOURCE_DIR}/third_party/latewarp/nvngx_latewarp.dll" CACHE FILEPATH
    "NVIDIA Reflex 2 Frame Warp DLL (not redistributable; copied next to the presenter)")

# NVIDIA NGX SDK (not included): a checkout of https://github.com/NVIDIA/DLSS, or a folder holding its
# headers and nvsdk_ngx_d.lib side by side.
set(FW_NGX_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/DLSS" CACHE PATH "NVIDIA DLSS SDK checkout (github.com/NVIDIA/DLSS)")
if(NOT EXISTS "${FW_NGX_DIR}/include/nvsdk_ngx.h" AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ngx/nvsdk_ngx.h")
  set(FW_NGX_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ngx")
endif()
find_path(FW_NGX_INCLUDE nvsdk_ngx.h PATHS "${FW_NGX_DIR}/include" "${FW_NGX_DIR}" NO_DEFAULT_PATH NO_CACHE)
find_file(FW_NGX_LIB nvsdk_ngx_d.lib PATHS "${FW_NGX_DIR}/lib/Windows_x86_64/x64" "${FW_NGX_DIR}" NO_DEFAULT_PATH NO_CACHE)
if(NOT FW_NGX_INCLUDE OR NOT FW_NGX_LIB)
  message(FATAL_ERROR "NVIDIA NGX SDK not found. Run\n  git clone --depth 1 https://github.com/NVIDIA/DLSS third_party/DLSS\n"
                      "or pass -DFW_NGX_DIR=<path to a DLSS SDK checkout>.")
endif()

add_library(fw_options INTERFACE)
target_compile_options(fw_options INTERFACE /W4 /permissive- /EHsc /utf-8 /MP)
target_compile_definitions(fw_options INTERFACE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE FW_VERSION="${PROJECT_VERSION}")
target_include_directories(fw_options INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/src")

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")  # (build/<config>, wherever a target is made)
add_subdirectory(src/addon)
add_subdirectory(src/presenter)
include(CTest)
if(BUILD_TESTING)
  add_subdirectory(tests)
endif()

install(TARGETS FrameWarpAddon RUNTIME DESTINATION .)
install(TARGETS FrameWarpPresenter RUNTIME DESTINATION FrameWarp)
if(EXISTS "${LATEWARP_DLL}")
  install(FILES "${LATEWARP_DLL}" DESTINATION FrameWarp)
endif()

# Optional local additions (not part of the repository).
include(dev/dev.cmake OPTIONAL)
