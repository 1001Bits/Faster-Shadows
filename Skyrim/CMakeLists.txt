cmake_minimum_required(VERSION 3.25)

set(NAME "FasterShadows")
set(VERSION 1.0.0)

if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_CURRENT_BINARY_DIR)
  message(FATAL_ERROR "In-source builds are not allowed.")
endif()

macro(set_from_environment VARIABLE)
  if(NOT DEFINED ${VARIABLE} AND DEFINED ENV{${VARIABLE}})
    set(${VARIABLE} $ENV{${VARIABLE}})
  endif()
endmacro()
set_from_environment(VCPKG_ROOT)
if(NOT DEFINED VCPKG_ROOT AND DEFINED CMAKE_TOOLCHAIN_FILE)
  get_filename_component(VCPKG_ROOT "${CMAKE_TOOLCHAIN_FILE}/../../.." ABSOLUTE)
endif()
if(DEFINED VCPKG_ROOT)
  set(VCPKG_ROOT "${VCPKG_ROOT}" CACHE PATH "vcpkg checkout")
  set(CMAKE_TOOLCHAIN_FILE "${VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake" CACHE STRING "")
  set(VCPKG_TARGET_TRIPLET "x64-windows-static-md" CACHE STRING "")
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL" CACHE STRING "")
else()
  message(FATAL_ERROR "Set VCPKG_ROOT to a vcpkg checkout.")
endif()

project(${NAME} VERSION ${VERSION} LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_compile_definitions(_CRT_SECURE_NO_WARNINGS)

option(FSS_BUILD_TESTS "Build the scheduler tests (pure logic, no game)" ON)

# CommonLibSSE-NG v13.0.0 (SE 1.5.97, AE incl. 1.7.x, VR), GPL-3.0-or-later with the modding and linking exceptions.
# Pinned by commit as well as by tag, so a moved tag cannot change builds.
include(FetchContent)
set(FETCHCONTENT_UPDATES_DISCONNECTED ON)
set(COMMONLIBSSE_NG_VERSION "13.0.0")
set(COMMONLIBSSE_NG_COMMIT "bf27825961c932c940304317156c412cda8300a7")
set(COMMONLIBSSE_OPENVR_COMMIT "60eb187801956ad277f1cae6680e3a410ee0873b")
set(COMMONLIBSSE_OPENVR_HEADER_SHA256 "0ffc25d09ddb50c78a56f15cc48fc724c55d1f4d06fd2ca009c9f985158e7f8c")
set(COMMONLIBSSE_OPENVR_LIBRARY_SHA256 "b92394fb290d9a99cae64af5ef5a71bf723dea4640f513acb9e43eeaa86cbcf5")
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ENABLE_SKYRIM_SE ON CACHE BOOL "" FORCE)
set(ENABLE_SKYRIM_AE ON CACHE BOOL "" FORCE)
set(ENABLE_SKYRIM_VR ON CACHE BOOL "" FORCE)
set(SKSE_SUPPORT_XBYAK OFF CACHE BOOL "" FORCE)
set(REX_OPTION_INI OFF CACHE BOOL "" FORCE)
set(REX_OPTION_JSON OFF CACHE BOOL "" FORCE)
set(REX_OPTION_TOML OFF CACHE BOOL "" FORCE)
set(SKSE_SUPPORT_PATCH_SAFETY ON CACHE BOOL "" FORCE)
set(COMMONLIB_PREBUILT OFF CACHE BOOL "" FORCE)
set(COMMONLIB_PREBUILT_MULTICONFIG OFF CACHE BOOL "" FORCE)
unset(COMMONLIB_PREBUILT_DIR CACHE)

find_package(Git REQUIRED)
FetchContent_Declare(
  CommonLibSSE
  GIT_REPOSITORY https://github.com/alandtse/CommonLibSSE-NG.git
  GIT_TAG "v${COMMONLIBSSE_NG_VERSION}"
  GIT_SHALLOW TRUE
  GIT_SUBMODULES ""
  SOURCE_SUBDIR _validate_pin_before_add_subdirectory
)
# MinHook's hde64 (v1.3.4, commit c3fcafdc) for CommonLib's patch-site check, pinned by archive hash.
FetchContent_Declare(
  hde64
  URL "https://codeload.github.com/TsudaKageyu/minhook/zip/c3fcafdc10146beb5919319d0683e44e3c30d537"
  URL_HASH SHA256=cdcb160f734d81bd4d235dfea79e3f5a661c8ef0ab74fa814272aa5449069034
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  SOURCE_SUBDIR src/hde
)
FetchContent_MakeAvailable(CommonLibSSE)

execute_process(
  COMMAND "${GIT_EXECUTABLE}" -c "safe.directory=${commonlibsse_SOURCE_DIR}" -C "${commonlibsse_SOURCE_DIR}" rev-parse HEAD
  RESULT_VARIABLE COMMONLIBSSE_PIN_RESULT
  OUTPUT_VARIABLE COMMONLIBSSE_RESOLVED_COMMIT
  OUTPUT_STRIP_TRAILING_WHITESPACE
  ERROR_QUIET
)
if(NOT COMMONLIBSSE_PIN_RESULT EQUAL 0 OR NOT COMMONLIBSSE_RESOLVED_COMMIT STREQUAL COMMONLIBSSE_NG_COMMIT)
  message(FATAL_ERROR "CommonLibSSE-NG v${COMMONLIBSSE_NG_VERSION} did not resolve to ${COMMONLIBSSE_NG_COMMIT} (got ${COMMONLIBSSE_RESOLVED_COMMIT})")
endif()

set(COMMONLIBSSE_OPENVR_ROOT "${commonlibsse_SOURCE_DIR}/extern/openvr")
file(MAKE_DIRECTORY "${COMMONLIBSSE_OPENVR_ROOT}/headers" "${COMMONLIBSSE_OPENVR_ROOT}/lib/win64")
file(DOWNLOAD
  "https://raw.githubusercontent.com/ValveSoftware/openvr/${COMMONLIBSSE_OPENVR_COMMIT}/headers/openvr.h"
  "${COMMONLIBSSE_OPENVR_ROOT}/headers/openvr.h"
  EXPECTED_HASH "SHA256=${COMMONLIBSSE_OPENVR_HEADER_SHA256}" TLS_VERIFY ON)
file(DOWNLOAD
  "https://raw.githubusercontent.com/ValveSoftware/openvr/${COMMONLIBSSE_OPENVR_COMMIT}/lib/win64/openvr_api.lib"
  "${COMMONLIBSSE_OPENVR_ROOT}/lib/win64/openvr_api.lib"
  EXPECTED_HASH "SHA256=${COMMONLIBSSE_OPENVR_LIBRARY_SHA256}" TLS_VERIFY ON)

add_subdirectory("${commonlibsse_SOURCE_DIR}" "${commonlibsse_BINARY_DIR}")
include("${commonlibsse_SOURCE_DIR}/cmake/CommonLibSSE.cmake")
get_target_property(COMMONLIBSSE_IS_IMPORTED CommonLibSSE IMPORTED)
if(NOT COMMONLIBSSE_IS_IMPORTED AND MSVC)
  target_compile_options(CommonLibSSE PRIVATE /MP4)
endif()

find_package(spdlog REQUIRED CONFIG)

set(SOURCES
  src/main.cpp
  src/Compat.cpp
  src/FrameClock.cpp
  src/GpuTimer.cpp
  src/LampShadows.cpp
  src/Menu.cpp
  src/Patch.cpp
  src/RainOcclusion.cpp
  src/ReceiverDepth.cpp
  src/Settings.cpp
  src/SunCascades.cpp
)
add_commonlibsse_plugin(${PROJECT_NAME} NAME "FasterShadows" AUTHOR "Asciimov" USE_ADDRESS_LIBRARY SOURCES ${SOURCES})
target_compile_features(${PROJECT_NAME} PRIVATE cxx_std_23)
target_precompile_headers(${PROJECT_NAME} PRIVATE src/PCH.h)
target_include_directories(${PROJECT_NAME} PRIVATE src)
target_link_libraries(${PROJECT_NAME} PRIVATE spdlog::spdlog)
target_compile_definitions(${PROJECT_NAME} PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
if(MSVC)
  target_compile_options(${PROJECT_NAME} PRIVATE /W4 /permissive- /utf-8 /Zc:preprocessor /Zc:__cplusplus /Zi /MP4)
  target_link_options(${PROJECT_NAME} PRIVATE /DEBUG /OPT:REF /INCREMENTAL:NO /PDBALTPATH:%_PDB%)
endif()

if(FSS_BUILD_TESTS)
  add_executable(CascadeCadenceTests tests/CascadeCadenceTests.cpp)
  target_include_directories(CascadeCadenceTests PRIVATE src)
  target_compile_features(CascadeCadenceTests PRIVATE cxx_std_23)
  add_executable(ReceiverMaskTests tests/ReceiverMaskTests.cpp)
  target_include_directories(ReceiverMaskTests PRIVATE src)
  target_compile_features(ReceiverMaskTests PRIVATE cxx_std_23)
endif()
