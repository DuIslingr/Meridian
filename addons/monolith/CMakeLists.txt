# SPDX-License-Identifier: GPL-3.0-or-later
# Mods for games in Monolith Soft's archives: target_link_libraries(<game> PRIVATE nxrt_monolith), nxrt::monolith::install_archives().
add_library(nxrt_monolith STATIC src/archives.cpp src/wismt_patch.cpp)
target_include_directories(nxrt_monolith PUBLIC include PRIVATE src)
target_link_libraries(nxrt_monolith PUBLIC nxrt)
target_compile_features(nxrt_monolith PUBLIC cxx_std_20)

if(NXRT_BUILD_TESTS)
    add_executable(nxrt_monolith_tests tests/test_archives.cpp tests/test_picture.cpp tests/test_game_settings.cpp ${NXRT_SOURCE_DIR}/tests/test_main.cpp)
    target_include_directories(nxrt_monolith_tests PRIVATE ${NXRT_SOURCE_DIR}/tests ${NXRT_SOURCE_DIR}/src)
    target_link_libraries(nxrt_monolith_tests PRIVATE nxrt_monolith $<TARGET_NAME_IF_EXISTS:nxrt_gfx>)
    if(MSVC)
        target_link_options(nxrt_monolith_tests PRIVATE /STACK:67108864 /HIGHENTROPYVA:NO)
    endif()
    add_test(NAME addon_monolith COMMAND nxrt_monolith_tests WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
    set_tests_properties(addon_monolith PROPERTIES TIMEOUT 120)
endif()
