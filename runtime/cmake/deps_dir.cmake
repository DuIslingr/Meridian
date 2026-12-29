# SPDX-License-Identifier: GPL-3.0-or-later
# Where pinned third-party sources are kept (NXRT_DEPS_DIR, shared by checkouts and worktrees, survives a clean build), and zstd, which the runtime
# itself needs: program files (src/loader/unpack.cpp) and the shader preload pack (src/gfx/nvn/nvn_shaders.cpp).
include(FetchContent)
if(DEFINED ENV{NXRT_DEPS_DIR})
    set(_nxrt_deps "$ENV{NXRT_DEPS_DIR}")
elseif(WIN32)
    set(_nxrt_deps "$ENV{LOCALAPPDATA}/nxrt/deps")
elseif(DEFINED ENV{XDG_CACHE_HOME})
    set(_nxrt_deps "$ENV{XDG_CACHE_HOME}/nxrt/deps")
else()
    set(_nxrt_deps "$ENV{HOME}/.cache/nxrt/deps")
endif()
file(TO_CMAKE_PATH "${_nxrt_deps}" _nxrt_deps)
set(NXRT_DEPS_DIR "${_nxrt_deps}" CACHE PATH "Where the pinned third-party sources are downloaded to")
set(FETCHCONTENT_QUIET OFF)
set(CMAKE_POLICY_DEFAULT_CMP0135 NEW)   # extracted files take the time of extraction

# The library sources only (no CLI, no x86-64 assembly).
FetchContent_Declare(zstd
    URL https://github.com/facebook/zstd/releases/download/v1.5.7/zstd-1.5.7.tar.gz
    DOWNLOAD_DIR "${NXRT_DEPS_DIR}"
    URL_HASH SHA256=eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3
    SOURCE_SUBDIR none)
FetchContent_MakeAvailable(zstd)
file(GLOB NXRT_ZSTD_SOURCES "${zstd_SOURCE_DIR}/lib/common/*.c" "${zstd_SOURCE_DIR}/lib/compress/*.c" "${zstd_SOURCE_DIR}/lib/decompress/*.c")
add_library(nxrt_zstd STATIC ${NXRT_ZSTD_SOURCES})
target_include_directories(nxrt_zstd SYSTEM PUBLIC "${zstd_SOURCE_DIR}/lib")
target_compile_definitions(nxrt_zstd PRIVATE ZSTD_DISABLE_ASM)
set_target_properties(nxrt_zstd PROPERTIES C_STANDARD 11)
