# SPDX-License-Identifier: GPL-3.0-or-later
# The made-up game the runtime's tests register.
# _core without its controls, for the tests that run without the graphics half
add_library(nxrt_game_fixture_core STATIC "${CMAKE_CURRENT_SOURCE_DIR}/fixture_game.cpp")
target_link_libraries(nxrt_game_fixture_core PUBLIC nxrt)
add_library(nxrt_game_fixture_data ALIAS nxrt_game_fixture_core)
if(TARGET nxrt_gfx)
    add_library(nxrt_game_fixture STATIC "${CMAKE_CURRENT_SOURCE_DIR}/fixture_game.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/fixture_play.cpp")
    target_link_libraries(nxrt_game_fixture PUBLIC nxrt nxrt_gfx)
    target_include_directories(nxrt_game_fixture PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../src/gfx")
    target_compile_definitions(nxrt_game_fixture PRIVATE NXRT_FIXTURE_PLAY=1)
endif()
