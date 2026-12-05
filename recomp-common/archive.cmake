# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
#
# archive.h's reader of ROM sets' .zip and .7z, as a library: archive.cpp, with zlib, and the LZMA SDK's 7z decoder
# (lzma/, public domain, compiled as C). A port:
#
#   include(recomp-common/archive.cmake)
#   target_link_libraries(<target> PRIVATE recomp_archive)    (and #include "archive.h")
include_guard(GLOBAL)
enable_language(C)
find_package(ZLIB REQUIRED)

set(RECOMP_LZMA_SOURCES 7zAlloc 7zArcIn 7zBuf 7zCrc 7zCrcOpt 7zDec 7zStream Bcj2 Bra Bra86 BraIA64 CpuArch Delta Lzma2Dec
    LzmaDec Ppmd7 Ppmd7Dec)
list(TRANSFORM RECOMP_LZMA_SOURCES PREPEND "${CMAKE_CURRENT_LIST_DIR}/lzma/")
list(TRANSFORM RECOMP_LZMA_SOURCES APPEND .c)
add_library(recomp_archive STATIC "${CMAKE_CURRENT_LIST_DIR}/archive.cpp" ${RECOMP_LZMA_SOURCES})
target_compile_definitions(recomp_archive PRIVATE Z7_PPMD_SUPPORT Z7_EXTRACT_ONLY)
target_include_directories(recomp_archive PUBLIC "${CMAKE_CURRENT_LIST_DIR}")
target_link_libraries(recomp_archive PUBLIC ZLIB::ZLIB)
set_target_properties(recomp_archive PROPERTIES POSITION_INDEPENDENT_CODE ON)
