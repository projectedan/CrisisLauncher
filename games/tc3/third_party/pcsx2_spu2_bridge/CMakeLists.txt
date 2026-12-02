# SPDX-License-Identifier: GPL-3.0-or-later
# tc3-pcsx2-spu2.dll: PCSX2 2.8.2's SPU2 core (compiled unmodified from the pinned checkout) behind Fukami's
# rrv_pcsx2_spu2 C interface, as a DLL the Time Crisis 3 runtime loads at start (TC3_SPU2_PCSX2=<folder>).
# Nothing of PCSX2 or Fukami is copied into this repository except the interface header; see UPSTREAM.md.
#   tools\build_pcsx2_spu2.bat
cmake_minimum_required(VERSION 3.20)
project(tc3_pcsx2_spu2 LANGUAGES CXX)

set(TC3_FUKAMI_DIR "E:/Download/Porting/tools/downloads/fukami" CACHE PATH "Fukami checkout (tools/pcsx2-spu2 and build-deps/pcsx2-2.8.2)")
if(NOT EXISTS "${TC3_FUKAMI_DIR}/tools/pcsx2-spu2/CMakeLists.txt")
    message(FATAL_ERROR "TC3_FUKAMI_DIR has no tools/pcsx2-spu2: ${TC3_FUKAMI_DIR}")
endif()

set(RRV_SPU2_BUILD_TESTS ON CACHE BOOL "" FORCE)      # spu2_selftest: tone, determinism, threading
set(RRV_SPU2_TSAN_TESTS OFF CACHE BOOL "" FORCE)
set(RRV_RSPU2_DRIVER_TESTS OFF CACHE BOOL "" FORCE)   # Ridge Racer V's driver: not ours
enable_testing()
add_subdirectory("${TC3_FUKAMI_DIR}/tools/pcsx2-spu2" rrv_pcsx2_spu2)

add_library(tc3-pcsx2-spu2 SHARED dll_main.cpp exports.def)
target_link_libraries(tc3-pcsx2-spu2 PRIVATE rrv_pcsx2_spu2)
