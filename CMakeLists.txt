# SPDX-License-Identifier: GPL-3.0-or-later
# Meridian: a Horizon OS abstraction layer for recompiled Switch and Switch 2 games.
#   on its own:   cmake --preset linux && cmake --build --preset linux && ctest --preset linux
#   in a port:    add_subdirectory(meridian)  then  nxrt_add_game(...)      (docs/GETTING_STARTED.md)
cmake_minimum_required(VERSION 3.25)
if(NOT DEFINED CMAKE_MSVC_RUNTIME_LIBRARY)      # /MT: players need no Visual C++ Redistributable
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()
project(meridian C CXX)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()
if(NOT PROJECT_IS_TOP_LEVEL)
    set(NXRT_BUILD_TESTS OFF CACHE BOOL "Build the runtime's own tests")
endif()
enable_testing()
add_subdirectory(runtime)
include(cmake/NxrtGame.cmake)
if(PROJECT_IS_TOP_LEVEL)
    option(MERIDIAN_EXAMPLES "Build the example programs" ON)
    if(MERIDIAN_EXAMPLES)
        add_subdirectory(examples/hello)
    endif()
endif()
