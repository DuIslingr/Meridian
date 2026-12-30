# SPDX-License-Identifier: GPL-3.0-or-later
set(NXRT_HOMEBREW_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/homebrew")
find_program(NXRT_GUEST_CLANG NAMES clang REQUIRED)
find_program(NXRT_GUEST_LLD NAMES ld.lld REQUIRED)
set(exefs "${CMAKE_CURRENT_BINARY_DIR}/exefs")
file(GLOB _hb CONFIGURE_DEPENDS "${NXRT_HOMEBREW_DIR}/*")
add_custom_command(OUTPUT "${exefs}/main"
  COMMAND "${NX_PYTHON}" "${NXRT_HOMEBREW_DIR}/build_nso.py" "${exefs}/main" --clang "${NXRT_GUEST_CLANG}" --lld "${NXRT_GUEST_LLD}" "${CMAKE_CURRENT_SOURCE_DIR}/hello.c"
  DEPENDS hello.c ${_hb} COMMENT "hello: the Switch module" VERBATIM)
nxrt_add_game(hello EXEFS "${exefs}" MODULES main SOURCES port.cpp)
if(NXRT_BUILD_TESTS)
  # the program checks its own result: exit code 0, or the step that failed
  add_test(NAME example_hello COMMAND hello --gfx headless --exefs "${exefs}" --log "${CMAKE_CURRENT_BINARY_DIR}/hello.log")
  set_tests_properties(example_hello PROPERTIES TIMEOUT 60 LABELS gpu WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
endif()
