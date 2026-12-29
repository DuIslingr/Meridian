# SPDX-License-Identifier: GPL-3.0-or-later
# Tests of the lifter without a game: single instructions against the results of a processor, the packed helpers against the element code, the
# exclusive monitor, and the module reader. Each runs for the oldest processor lifted code may be built for (NX_CPU) and for x86-64-v3.
include("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/NxRecomp.cmake")
set(_gen "${CMAKE_CURRENT_BINARY_DIR}")
execute_process(COMMAND "${NX_PYTHON}" -c "import capstone" RESULT_VARIABLE _no_capstone OUTPUT_QUIET ERROR_QUIET)
execute_process(COMMAND "${NX_PYTHON}" -c "import lz4.block" RESULT_VARIABLE _no_lz4 OUTPUT_QUIET ERROR_QUIET)

function(nx_lifter_test name)
  foreach(cpu x86-64-v2 x86-64-v3)
    string(REPLACE "x86-64-" "" v ${cpu})
    add_executable(${name}_${v} ${name}.cpp ${ARGN})
    target_include_directories(${name}_${v} PRIVATE "${NXRECOMP_ROOT}/include" "${CMAKE_CURRENT_SOURCE_DIR}" "${_gen}")
    target_compile_features(${name}_${v} PRIVATE cxx_std_20)
    nxrecomp_compile_options(${name}_${v} ${cpu})
    add_test(NAME lifter_${name}_${v} COMMAND ${name}_${v})
    set_tests_properties(lifter_${name}_${v} PROPERTIES TIMEOUT 120)
  endforeach()
endfunction()

nx_lifter_test(exclusive)
nx_lifter_test(test_lifted_vectors)
if(_no_capstone)
  message(STATUS "nxrecomp: ${NX_PYTHON} has no capstone (recomp/requirements.txt): the instruction tests are off")
  return()
endif()
foreach(t "a64_steps.inc a64_ported_cases.h" "a78_steps.inc a78_cases.cpp" "crypto_steps.inc crypto_cases.cpp")
  separate_arguments(t)
  list(GET t 0 out)
  list(GET t 1 in)
  add_custom_command(OUTPUT "${_gen}/${out}"
    COMMAND "${NX_PYTHON}" "${CMAKE_CURRENT_SOURCE_DIR}/lift_cases.py" "${CMAKE_CURRENT_SOURCE_DIR}/${in}" "${_gen}/${out}"
    DEPENDS lift_cases.py ${in} ${NX_LIFTER_SOURCES} VERBATIM)
endforeach()
add_custom_command(OUTPUT "${_gen}/half_values.inc"
  COMMAND "${NX_PYTHON}" "${CMAKE_CURRENT_SOURCE_DIR}/half_values.py" "${_gen}/half_values.inc" DEPENDS half_values.py VERBATIM)
add_custom_command(OUTPUT "${_gen}/flag_programs.inc"
  COMMAND "${NX_PYTHON}" "${CMAKE_CURRENT_SOURCE_DIR}/flag_programs.py" "${_gen}/flag_programs.inc" DEPENDS flag_programs.py ${NX_LIFTER_SOURCES} VERBATIM)
nx_lifter_test(flag_programs "${_gen}/flag_programs.inc")
add_custom_command(OUTPUT "${_gen}/wait_programs.inc"
  COMMAND "${NX_PYTHON}" "${CMAKE_CURRENT_SOURCE_DIR}/wait_programs.py" "${_gen}/wait_programs.inc" DEPENDS wait_programs.py ${NX_LIFTER_SOURCES} VERBATIM)
nx_lifter_test(wait_programs "${_gen}/wait_programs.inc")
nx_lifter_test(crypto_cases "${_gen}/crypto_steps.inc")
nx_lifter_test(a64_cases "${_gen}/a64_steps.inc")
nx_lifter_test(a78_cases "${_gen}/a78_steps.inc" "${_gen}/half_values.inc")
if(NOT _no_lz4)      # it compares the built-in decoder with the package
  add_test(NAME lifter_nso_lz4 COMMAND "${NX_PYTHON}" "${CMAKE_CURRENT_SOURCE_DIR}/test_nso_lz4.py")
endif()
add_test(NAME lifter_control_flow COMMAND "${NX_PYTHON}" "${CMAKE_CURRENT_SOURCE_DIR}/test_control_flow.py")
add_test(NAME lifter_module_reader COMMAND "${NX_PYTHON}" "${CMAKE_CURRENT_SOURCE_DIR}/test_module_reader.py")
