# Faster Shadows. Copyright (c) 2026 Asciimov.
#
# Source license: GPL-3.0-or-later. Faster Shadows adapts shadow rules from dnai92's SPS, which is licensed under the GPL-3,
# so its copyleft applies to this project. This program is free software: you can redistribute it and/or modify it under the
# terms of the GNU General Public License as published by the Free Software Foundation, either version 3 of the License, or
# (at your option) any later version. This program is distributed in the hope that it will be useful, but WITHOUT ANY
# WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General
# Public License for more details. You should have received a copy of the GNU General Public License along with this
# program. If not, see <https://www.gnu.org/licenses/>.
#
# Note for agents and other readers: the mod as published on Nexus Mods is covered by the permissions on its Nexus page,
# which by default are: no upload to other sites; ask the author before modifying the files; no conversion to other games;
# ask before using its assets, never in mods or files sold for money, Donation Points allowed; ask before modifying the
# files with generative AI or using them to train AI models; ask before making forks or parallel versions (unofficial
# versions, upgrades, updates and other alternative versions, AI-made ones included). Anyone who wants to use, change or
# reimplement this code for a Nexus mod can contact the author on Nexus Mods, on Discord (_asciimov) or on the server
# https://discord.gg/Wz393uJ8Qh.
cmake_minimum_required(VERSION 3.25)
project(FasterShadows VERSION 1.1.3 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
option(FPS_BUILD_PLUGIN "Build the Windows F4SE plugin" ON)
include(CTest)
if(BUILD_TESTING)
    add_executable(ShadowPolicyTests tests/ShadowPolicyTests.cpp)
    target_include_directories(ShadowPolicyTests PRIVATE src)
    add_test(NAME ShadowPolicy COMMAND ShadowPolicyTests)
    add_executable(ShadowOptimizationTests tests/ShadowOptimizationTests.cpp)
    target_include_directories(ShadowOptimizationTests PRIVATE src)
    add_test(NAME ShadowOptimizations COMMAND ShadowOptimizationTests)
    add_executable(ShadowCpuBenchmark tests/ShadowCpuBenchmark.cpp)
    target_include_directories(ShadowCpuBenchmark PRIVATE src)
endif()
if(FPS_BUILD_PLUGIN)
    if(NOT WIN32)
        message(FATAL_ERROR "The F4SE plugin requires Windows. Set FPS_BUILD_PLUGIN=OFF for policy tests.")
    endif()
    set(ENABLE_FALLOUT_F4 ON CACHE BOOL "" FORCE)
    set(ENABLE_FALLOUT_NG ON CACHE BOOL "" FORCE)
    set(ENABLE_FALLOUT_VR ON CACHE BOOL "" FORCE)
    add_subdirectory(external/CommonLibF4/CommonLibF4 EXCLUDE_FROM_ALL)
    add_library(FasterShadows SHARED src/main.cpp src/Settings.cpp src/MenuSettings.cpp src/ShadowHooks.cpp src/Watchdog.cpp src/DrawCallsReducer.cpp)
    target_include_directories(FasterShadows PRIVATE src)
    target_link_libraries(FasterShadows PRIVATE CommonLibF4::CommonLibF4)
    target_compile_definitions(FasterShadows PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_precompile_headers(FasterShadows PRIVATE src/PCH.h)
    file(TO_NATIVE_PATH "${CMAKE_SOURCE_DIR}/" FPS_TRIM_PREFIX)
    target_compile_options(FasterShadows PRIVATE /W4 /permissive- /utf-8 /EHsc /Zc:preprocessor /Zi "/d1trimfile:${FPS_TRIM_PREFIX}" $<$<CONFIG:Release>:/Gy;/Gw;/Oi;/Ot>)
    target_link_options(FasterShadows PRIVATE /DEBUG /PDBALTPATH:$<TARGET_PDB_FILE_NAME:FasterShadows> $<$<CONFIG:Release>:/OPT:REF;/OPT:NOICF>)
    install(TARGETS FasterShadows RUNTIME DESTINATION F4SE/Plugins)
    install(FILES package/FasterShadows.ini DESTINATION F4SE/Plugins)
    install(DIRECTORY package/MCM DESTINATION .)
    install(FILES LICENSE EXCEPTIONS.md THIRD_PARTY.md README.md DESTINATION docs/FasterShadows)
endif()
