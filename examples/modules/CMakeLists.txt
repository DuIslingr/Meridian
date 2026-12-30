# SPDX-License-Identifier: GPL-3.0-or-later
# A program that loads modules (NRO files) while it runs. A game's are in its RomFS: NROS "${ROMFS}".
set(NXRT_HOMEBREW_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/homebrew")
find_program(NXRT_GUEST_CLANG NAMES clang REQUIRED)
find_program(NXRT_GUEST_LLD NAMES ld.lld REQUIRED)
set(out "${CMAKE_CURRENT_BINARY_DIR}/game")
set(build "${NX_PYTHON}" "${NXRT_HOMEBREW_DIR}/build_nso.py" --clang "${NXRT_GUEST_CLANG}" --lld "${NXRT_GUEST_LLD}")
file(GLOB _hb CONFIGURE_DEPENDS "${NXRT_HOMEBREW_DIR}/*")
# The modules have to be there when the build is configured: each gets its address then.
# One is packed, as games made for system version 23 may have them.
set(relay_options --pack)
foreach(m counter relay)
  execute_process(COMMAND ${build} ${${m}_options} "${out}/romfs/${m}.nro" "${CMAKE_CURRENT_SOURCE_DIR}/${m}.c" COMMAND_ERROR_IS_FATAL ANY)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${m}.c" ${_hb})
endforeach()
add_custom_command(OUTPUT "${out}/exefs/main"
  COMMAND ${build} "${out}/exefs/main" -I "${out}/romfs" "${CMAKE_CURRENT_SOURCE_DIR}/program.c"
  DEPENDS program.c ${_hb} "${out}/romfs/counter.nro" "${out}/romfs/relay.nro" COMMENT "modules: the Switch program" VERBATIM)
nxrt_add_game(modules EXEFS "${out}/exefs" MODULES main NROS "${out}/romfs" SOURCES port.cpp)
if(NXRT_BUILD_TESTS)
  add_test(NAME example_modules COMMAND modules --gfx headless --exefs "${out}/exefs" --log "${CMAKE_CURRENT_BINARY_DIR}/modules.log")
  set_tests_properties(example_modules PROPERTIES TIMEOUT 60 LABELS gpu WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
endif()
