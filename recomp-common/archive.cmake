# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
#
# archive.h's reader of ROM sets' .zip, .7z and .rar, as a library: archive.cpp, with zlib, the LZMA SDK's 7z decoder
# (lzma/, public domain, compiled as C) and libarchive's rar readers (BSD-2; downloaded here, built as a static library
# with nothing else of it: no tools, no other libraries looked for). A port:
#
#   include(recomp-common/archive.cmake)
#   target_link_libraries(<target> PRIVATE recomp_archive)    (and #include "archive.h")
#
# -DRECOMP_ARCHIVE_RAR=OFF leaves rar out (and the download): a .rar is then not opened.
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

option(RECOMP_ARCHIVE_RAR "Read ROM sets kept as .rar (libarchive, downloaded)" ON)
if(RECOMP_ARCHIVE_RAR)
    include(FetchContent)
    FetchContent_Declare(libarchive
        URL https://github.com/libarchive/libarchive/releases/download/v3.8.9/libarchive-3.8.9.tar.xz
        URL_HASH SHA256=888c934f9d95648ecb9163dc8e23ab80a476ecb81a8f1154704a227b5b676dde
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    # (its library alone, static, linking nothing but what the system has; its options set as plain variables, which
    # its option()s take, and the port's BUILD_SHARED_LIBS put back after)
    set(_recomp_off ENABLE_TEST ENABLE_INSTALL ENABLE_TAR ENABLE_CPIO ENABLE_CAT ENABLE_UNZIP ENABLE_OPENSSL ENABLE_MBEDTLS
        ENABLE_NETTLE ENABLE_CNG ENABLE_LIBB2 ENABLE_LZ4 ENABLE_LZO ENABLE_LZMA ENABLE_ZSTD ENABLE_ZLIB ENABLE_BZip2
        ENABLE_LIBXML2 ENABLE_EXPAT ENABLE_WIN32_XMLLITE ENABLE_PCREPOSIX ENABLE_PCRE2POSIX ENABLE_LIBGCC ENABLE_XATTR
        ENABLE_ACL ENABLE_ICONV)
    set(_recomp_shared_set OFF)
    if(DEFINED BUILD_SHARED_LIBS)
        set(_recomp_shared_set ON)
        set(_recomp_shared "${BUILD_SHARED_LIBS}")
    endif()
    set(BUILD_SHARED_LIBS OFF)
    set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
    # (no regular expressions: they are for its tar tool and file matching, and MinGW has none, which stops its configure)
    set(POSIX_REGEX_LIB NONE CACHE STRING "libarchive: no regular expressions (recomp-common/archive.cmake)" FORCE)
    foreach(_recomp_name IN LISTS _recomp_off)
        set(${_recomp_name} OFF)
    endforeach()
    FetchContent_MakeAvailable(libarchive)
    foreach(_recomp_name IN LISTS _recomp_off)
        unset(${_recomp_name})
    endforeach()
    unset(CMAKE_POLICY_DEFAULT_CMP0077)
    if(_recomp_shared_set)
        set(BUILD_SHARED_LIBS "${_recomp_shared}")
    else()
        unset(BUILD_SHARED_LIBS)
    endif()
    set_target_properties(archive_static PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_link_libraries(recomp_archive PRIVATE archive_static)
    if(WIN32)
        # (its temporary file names use BCryptGenRandom, linked by it only with its CNG crypto on: bcrypt.dll, a system one)
        target_link_libraries(recomp_archive PRIVATE bcrypt)
    endif()
    target_compile_definitions(recomp_archive PRIVATE RECOMP_ARCHIVE_RAR LIBARCHIVE_STATIC
        RECOMP_LIBARCHIVE_H="${libarchive_SOURCE_DIR}/libarchive/archive.h"
        RECOMP_LIBARCHIVE_ENTRY_H="${libarchive_SOURCE_DIR}/libarchive/archive_entry.h")
endif()
