# SPDX-License-Identifier: GPL-3.0-or-later
# nxrt: the runtime for recompiled Switch and Switch 2 games: Horizon OS, graphics, sound and input on Windows and Linux. It knows no game.
cmake_minimum_required(VERSION 3.25)
# Static MSVC runtime (/MT): players need no Visual C++ Redistributable. Set before project() so every target below, third-party code
# included, uses it; the libraries this one links must agree (a mismatch is a link error).
if(NOT DEFINED CMAKE_MSVC_RUNTIME_LIBRARY)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()
project(nxrt C CXX)

set(NXRT_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}" CACHE INTERNAL "the runtime's own folder, for game modules")
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)

if(NOT WIN32 AND NOT UNIX)
    message(FATAL_ERROR "nxrt targets native Windows x64 and Linux x64 only")
endif()

option(NXRT_BUILD_TESTS "Build the nxrt_tests executable and register its CTest entries" ON)

# The generated-code ABI header (Ctx, call_indirect, ...) lives in the recompiler (recomp/include/nxrecomp/).
# Found next to the checkout (../recomp) or, for a git worktree under runtime-wt/<name>, two levels up (../../recomp).
set(NXRT_RECOMP_INCLUDE "${CMAKE_CURRENT_SOURCE_DIR}/../recomp/include" CACHE PATH "Directory that holds nxrecomp/")
if(NOT EXISTS "${NXRT_RECOMP_INCLUDE}/nxrecomp/ctx.h" AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../recomp/include/nxrecomp/ctx.h")
    get_filename_component(_nxrt_ri "${CMAKE_CURRENT_SOURCE_DIR}/../../recomp/include" ABSOLUTE)
    set(NXRT_RECOMP_INCLUDE "${_nxrt_ri}" CACHE PATH "Directory that holds nxrecomp/" FORCE)
endif()

if(MSVC AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    add_compile_options(/W3 -Wno-unused-parameter -Wno-missing-field-initializers -Wno-cast-function-type-mismatch
                        -Wno-cast-function-type-strict -Wno-language-extension-token)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang" AND NOT MSVC)
    # native Linux toolchain: keep the noise like the clang-cl build's; #pragma comment(lib) and the Windows headers
    # reaching the compat shim produce otherwise noisy pragmas and attributes.
    add_compile_options(-Wall -Wno-unknown-pragmas -Wno-attributes -Wno-unused-parameter -Wno-missing-field-initializers)
    # Crash, freeze and sampler reports walk the frame pointers (src/diag/stackwalk.cpp); without them they hold one address.
    add_compile_options(-fno-omit-frame-pointer -mno-omit-leaf-frame-pointer)
endif()
add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS _WIN32_WINNT=0x0A00)

option(NXRT_BUILD_GFX "Build the graphics shell (SDL3 + Vulkan + NVN front end, src/gfx, cmake/gfx.cmake)" ON)
# Game modules (docs/GAME_BOUNDARY.md) live with their port. Folders listed here are built with the runtime; each has a CMakeLists.txt that
# makes nxrt_game_<id> (and _core, _data). tests/fixture_game is a small one.
set(NXRT_GAME_DIRS "" CACHE STRING "folders of game modules to build along with the runtime, a list")
# The tests register one game. fixture = a made-up one (tests/fixture_game); else the id of a module from NXRT_GAME_DIRS.
set(NXRT_TEST_GAME "fixture" CACHE STRING "id of the game module the tests register (empty: none)")
set(NXRT_TEST_GAME_DIR "")
foreach(_dir ${NXRT_GAME_DIRS})
    get_filename_component(_id "${_dir}" NAME)
    if(_id STREQUAL NXRT_TEST_GAME)
        get_filename_component(NXRT_TEST_GAME_DIR "${_dir}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
    endif()
endforeach()

file(GLOB_RECURSE NXRT_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp")
list(FILTER NXRT_SOURCES EXCLUDE REGEX "/src/gfx/")   # the graphics shell is its own library (cmake/gfx.cmake)
add_library(nxrt STATIC ${NXRT_SOURCES})
target_include_directories(nxrt PUBLIC include)
if(EXISTS "${NXRT_RECOMP_INCLUDE}")
    target_include_directories(nxrt PUBLIC "${NXRT_RECOMP_INCLUDE}")
endif()
if(WIN32)
    target_link_libraries(nxrt PUBLIC psapi)
else()
    # the compat shim (src/core/win_compat*.cpp) runs on pthreads, dlfcn and the /proc + signal primitives of libc
    find_package(Threads REQUIRED)
    target_link_libraries(nxrt PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
endif()
# FFmpeg as the hardware movie decoder (src/media/video_ffmpeg.cpp): the emulators do it this way - libavcodec with
# D3D11VA on NVIDIA and Vulkan elsewhere. Off unless a build of FFmpeg is pointed at, or on Linux the system's is asked for.
set(NXRT_FFMPEG_DIR "" CACHE PATH "FFmpeg shared build (include/, lib/avcodec.lib) for the hardware movie decoder")
option(NXRT_FFMPEG_SYSTEM "Linux: the hardware movie decoder from the system's FFmpeg (pkg-config libavcodec, libavutil)" OFF)
if(NXRT_FFMPEG_SYSTEM AND NOT WIN32)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(NXRT_FFMPEG REQUIRED IMPORTED_TARGET libavcodec libavutil)
    target_compile_definitions(nxrt PRIVATE NXRT_HAVE_FFMPEG=1)
    target_link_libraries(nxrt PUBLIC PkgConfig::NXRT_FFMPEG)
    message(STATUS "nxrt: hardware movie decoder from the system's FFmpeg ${NXRT_FFMPEG_libavcodec_VERSION}")
elseif(NXRT_FFMPEG_DIR AND EXISTS "${NXRT_FFMPEG_DIR}/include/libavcodec/avcodec.h")
    target_include_directories(nxrt PRIVATE "${NXRT_FFMPEG_DIR}/include")
    target_compile_definitions(nxrt PRIVATE NXRT_HAVE_FFMPEG=1)
    target_link_libraries(nxrt PUBLIC "${NXRT_FFMPEG_DIR}/lib/avcodec.lib" "${NXRT_FFMPEG_DIR}/lib/avutil.lib")
    message(STATUS "nxrt: hardware movie decoder from FFmpeg at ${NXRT_FFMPEG_DIR}")
endif()
include(cmake/deps_dir.cmake)     # zstd
target_link_libraries(nxrt PRIVATE nxrt_zstd)
include(cmake/media_deps.cmake)   # libvpx for the Switch 2 video decoders (optional)

if(NXRT_BUILD_TESTS)
    enable_testing()
    file(GLOB NXRT_TEST_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/*.cpp")
    if(NOT WIN32)
        # tests/test_movie_mf.cpp drives the Media Foundation decoder backend (Windows Media Foundation + bcrypt).
        list(REMOVE_ITEM NXRT_TEST_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_movie_mf.cpp")
        # tests/test_svc_xaudio2.cpp drives the XAudio2 sink; Linux plays through the paced SDL sink (test_svc_audio.cpp).
        list(REMOVE_ITEM NXRT_TEST_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_svc_xaudio2.cpp")
    endif()
    # The tests of the test game's own runtime-side code (games/<id>/tests/core) run in the same executable.
    if(NXRT_TEST_GAME_DIR)
        file(GLOB NXRT_GAME_CORE_TEST_SOURCES CONFIGURE_DEPENDS "${NXRT_TEST_GAME_DIR}/tests/core/*.cpp")
        list(APPEND NXRT_TEST_SOURCES ${NXRT_GAME_CORE_TEST_SOURCES})
    endif()
    add_executable(nxrt_tests ${NXRT_TEST_SOURCES})
    target_include_directories(nxrt_tests PRIVATE tests)
    # nxrt calls into the graphics shell (switch2.cpp: HDR metadata, tt_core.cpp: screenshot writes), so the tests link it when it is built
    target_link_libraries(nxrt_tests PRIVATE nxrt $<TARGET_NAME_IF_EXISTS:nxrt_gfx>)
    target_compile_definitions(nxrt_tests PRIVATE NXRT_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
    # A linker map next to the exe: the crash handler and the watchdog name host code from it. Keep host allocations low
    # (HIGHENTROPYVA:NO) so the guest ranges at 0x71_0000_0000 and up are free; a 64 MiB main stack. On Linux the guest
    # ranges are held with MAP_FIXED_NOREPLACE reservations and ELF symbols carry the names, so neither is needed.
    if(MSVC)
        target_link_options(nxrt_tests PRIVATE /MAP /STACK:67108864 /HIGHENTROPYVA:NO /DEBUG)
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # Keep host allocations low the same way: a non-PIE exe's brk heap starts near 0x400000, so test buffers stay under
        # the 39-bit hipc buffer-descriptor limit (a PIE heap starts at 0x5555_5555_5000, which hipc::build rejects).
        target_compile_options(nxrt_tests PRIVATE -fno-pie)
        target_link_options(nxrt_tests PRIVATE -no-pie)
    endif()

    # One CTest entry per test group; the group names are listed by `nxrt_tests --list`. The list is read at configure
    # time from the NXTEST_GROUP lines of the test sources so that CMake needs no edit when a group is added.
    set(NXRT_GROUPS "")
    foreach(src ${NXRT_TEST_SOURCES})
        file(STRINGS "${src}" lines REGEX "^NXTEST_GROUP\\(")
        foreach(l ${lines})
            string(REGEX REPLACE "^NXTEST_GROUP\\(([a-z0-9_]+)\\).*$" "\\1" g "${l}")
            list(APPEND NXRT_GROUPS ${g})
        endforeach()
    endforeach()
    list(REMOVE_DUPLICATES NXRT_GROUPS)
    foreach(g ${NXRT_GROUPS})
        add_test(NAME ${g} COMMAND nxrt_tests ${g} WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
        set_tests_properties(${g} PROPERTIES TIMEOUT 120)
    endforeach()
    # These measure on which processor a thread runs and how soon: beside other tests they measure those.
    foreach(g kernel_threads kernel_starvation)
        if(g IN_LIST NXRT_GROUPS)
            set_tests_properties(${g} PROPERTIES RUN_SERIAL TRUE)
        endif()
    endforeach()
    message(STATUS "nxrt test groups: ${NXRT_GROUPS}")

    # Lifted-code integration tests (tests/lift): need the recompiler with its Python packages, and a clang that builds for AArch64.
    option(NXRT_BUILD_LIFT_TESTS "Lift test programs with nxrecomp and run them on the runtime (CTest entries lift_*)" ON)
    find_program(NXRT_GUEST_CLANG clang)
    if(NXRT_BUILD_LIFT_TESTS AND NXRT_GUEST_CLANG AND NXRT_BUILD_GFX AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../recomp/cmake/NxRecomp.cmake")
        set(NXRT_LIFT_TESTS_WANTED ON)      # added behind the graphics library, which the runner links
    else()
        message(STATUS "nxrt: lifted-code integration tests (tests/lift) are off: ../recomp or clang not found")
    endif()
endif()

if(NXRT_BUILD_GFX)
    include(cmake/gfx.cmake)
    # core TUs keep a few calls into the graphics shell (switch2.cpp, testtools/tt_core.cpp); with the shell
    # built those resolve normally, without it those files compile their no-op fallbacks under this macro.
    target_compile_definitions(nxrt PRIVATE NXRT_WITH_GFX=1)
endif()

foreach(_dir ${NXRT_GAME_DIRS})
    get_filename_component(_dir "${_dir}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
    get_filename_component(_id "${_dir}" NAME)
    add_subdirectory("${_dir}" "${CMAKE_BINARY_DIR}/games/${_id}")
endforeach()
if(NXRT_BUILD_TESTS AND NXRT_TEST_GAME STREQUAL "fixture")
    add_subdirectory(tests/fixture_game)
endif()
# The launcher's branding and factory settings: the data part of one game module and its launcher.rc (version info, manifest). Without that
# module the launcher builds unbranded, with no resources.
if(TARGET nxrt_launcher AND NXRT_LAUNCHER_GAME AND TARGET nxrt_game_${NXRT_LAUNCHER_GAME}_data)
    get_target_property(_nxrt_lg nxrt_game_${NXRT_LAUNCHER_GAME}_data SOURCE_DIR)
    if(EXISTS "${_nxrt_lg}/launcher.rc")
        target_sources(nxrt_launcher PRIVATE "${_nxrt_lg}/launcher.rc")
        target_link_options(nxrt_launcher PRIVATE /MANIFEST:NO)   # launcher.rc carries the manifest
    endif()
    target_link_libraries(nxrt_launcher PRIVATE nxrt_game_${NXRT_LAUNCHER_GAME}_data)
    target_compile_definitions(nxrt_launcher PRIVATE NXRT_LAUNCHER_GAME_REGISTER=nxrt_register_game_${NXRT_LAUNCHER_GAME}_data)
endif()
# Each test executable registers the most of the test game it links: the data part (launcher tests), the core part (runtime tests), the whole
# module (graphics tests). tests/test_main.cpp calls NXRT_TEST_GAME_REGISTER before the first test.
if(NXRT_BUILD_TESTS AND NXRT_TEST_GAME)
    set(_g "${NXRT_TEST_GAME}")
    foreach(pair "nxrt_tests;nxrt_game_${_g}_core;nxrt_register_game_${_g}_core" "nxrt_gfx_tests;nxrt_game_${_g};nxrt_register_game_${_g}"
                 "nxrt_launcher_tests;nxrt_game_${_g}_data;nxrt_register_game_${_g}_data")
        list(GET pair 0 exe)
        list(GET pair 1 lib)
        list(GET pair 2 fn)
        if(TARGET ${exe} AND TARGET ${lib})
            target_link_libraries(${exe} PRIVATE ${lib})
            target_compile_definitions(${exe} PRIVATE NXRT_TEST_GAME_REGISTER=${fn})
        endif()
    endforeach()
endif()
if(NXRT_LIFT_TESTS_WANTED)
    add_subdirectory(tests/lift)
endif()
