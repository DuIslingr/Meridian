# SPDX-License-Identifier: GPL-3.0-or-later
#
# nxrecomp_add_module(<target>
#     INPUT <module file>          NSO, NRO or static ELF (see --kind)
#     NAME <module name>           default: main        (the generated descriptor is `nxmod_<NAME>`)
#     [BASE <0x...>]               guest address the module is mapped at (default: by its name, nxrecomp/config.py)
#     [INDEX <n>]                  NxModule.index / import-id module number: different for every module of a program
#     [CONFIG <file.py>]           the game's lifter config (class Config, nxrecomp/config.py); most games need none
#     [GAME <name>]                the same by name: games/<name>/config.py beside nxrecomp/, for a port that keeps it there
#     [KIND nso|nro|nx_elf|static_elf] default: guessed from the file's magic
#     [SHARDS <n>]                 exactly n translation units c_000.cpp ... (default: by the size of the module)
#     [JOBS <n>]                   lifter processes (default: all cores)
#     [JOB_POOL <pool>]            Ninja job pool of the lift step (declared by the caller in the JOB_POOLS global property)
#     [PATCHES <file>]             instruction patch list
#     [SITES <file>]               site list: patches, inline callouts, function hooks (nxrecomp/program.py load_sites)
#     [MISSED <file>]              functions a run of the game found missing: "<program>_missed.txt", which the runtime writes. It need not be there yet
#     [OUTDIR <dir>])              where the generated sources go (default: <build>/gen/<target>)
#
# Lifts the module with `python -m nxrecomp lift` (a build step, re-run when the input or the lifter changes) and builds
# the result as the static library <target>. Link it into the runtime: it provides `nxmod_<NAME>` (ctx.h: NxModule) and
# expects the runtime to provide the functions ctx.h declares as runtime-provided. Public include directories: recomp/include
# (nxrecomp/ctx.h) and the generated folder (funcs.h).
#
# Flags: C++20, no exceptions/RTTI, -fno-strict-aliasing and -ffp-contract=off (lifted FP must not be fused or reordered), -mcx16
# (128-bit exclusives are cmpxchg16b), -fno-math-errno (sqrtf and friends become instructions; the guest's errno is guest memory),
# -fno-finite-loops (C++ lets a compiler drop a loop without effects; a guest thread may stop in one).
# Functions longer than the game config's optnone_insns are emitted with NX_OPTNONE by the lifter itself (bounded compile time);
# cmake/nx_cc_launcher.py adds the time-limit fallback.

set(NXRECOMP_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." CACHE PATH "recomp/ folder")
if(NOT NX_PYTHON)
  foreach(_p "${NXRECOMP_ROOT}/../.venv/bin/python" "${NXRECOMP_ROOT}/../.venv/Scripts/python.exe")
    if(EXISTS "${_p}")
      set(NX_PYTHON "${_p}" CACHE FILEPATH "Python with the packages of recomp/requirements.txt")
    endif()
  endforeach()
  if(NOT NX_PYTHON)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    set(NX_PYTHON "${Python3_EXECUTABLE}" CACHE FILEPATH "Python with the packages of recomp/requirements.txt")
  endif()
endif()
set(NX_OPT "2" CACHE STRING "optimisation level of the lifted code: 1 builds faster, 2 runs faster")
set(NX_CPU "x86-64-v3" CACHE STRING "the oldest processor the lifted code runs on (-march): x86-64-v3 has AVX2 and FMA (2013 on), x86-64-v2 has SSE4.2; native is this computer only")
set(NX_EXTRA_FLAGS "" CACHE STRING "more compile flags of the lifted code, space-separated (a profile-guided build: -fprofile-instr-generate, then -fprofile-instr-use=<file>)")
option(NX_USE_LAUNCHER "wrap lifted-code compiles in cmake/nx_cc_launcher.py (time-limit fallback to optnone / -O0)" OFF)

file(GLOB NX_LIFTER_SOURCES CONFIGURE_DEPENDS
     "${NXRECOMP_ROOT}/nxrecomp/*.py" "${NXRECOMP_ROOT}/nxrecomp/lift/*.py" "${NXRECOMP_ROOT}/nxrecomp/lift/tier2/*.py"
     "${NXRECOMP_ROOT}/include/nxrecomp/*.h")
set(NX_LIFTER_SOURCES "${NX_LIFTER_SOURCES}" CACHE INTERNAL "")      # a port calls nxrecomp_add_module from a folder above this one

# How lifted code is compiled, for the processor `cpu` (-march).
function(nxrecomp_compile_options target cpu)
  separate_arguments(extra_flags NATIVE_COMMAND "${NX_EXTRA_FLAGS}")
  set(shared -fno-strict-aliasing -fno-math-errno -mcx16 -march=${cpu})
  set(clang_only -ffp-contract=off -fno-finite-loops)
  if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 17)
    message(FATAL_ERROR "the lifted code needs clang 17 or later (-fdenormal-fp-math=dynamic), and this is clang ${CMAKE_CXX_COMPILER_VERSION}")
  endif()
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    list(APPEND clang_only -fdenormal-fp-math=dynamic)      # the guest may flush denormals (ctx.h nx_set_fpcr)
  endif()
  list(APPEND shared ${extra_flags})
  if(MSVC)   # clang-cl leaves out these options with a warning, which /w hides: it takes clang's own through /clang:.
             # /GS-: no stack cookie in every lifted function that has a local array.
    list(TRANSFORM clang_only PREPEND "/clang:")
    target_compile_options(${target} PRIVATE /O${NX_OPT} /w /EHs-c- /GR- /GS- -Werror=unknown-argument ${clang_only} ${shared})
  else()
    target_compile_options(${target} PRIVATE -O${NX_OPT} -w -fno-exceptions -fno-rtti -fno-stack-protector ${clang_only} ${shared})
  endif()
endfunction()

function(nxrecomp_add_module target)
  cmake_parse_arguments(A "" "INPUT;NAME;BASE;INDEX;CONFIG;GAME;KIND;SHARDS;JOBS;JOB_POOL;OUTDIR;PATCHES;SITES;MISSED" "" ${ARGN})
  if(NOT A_NAME)
    set(A_NAME main)
  endif()
  string(REGEX REPLACE "[^A-Za-z0-9]" "_" mangled "${A_NAME}")      # as program.py write_module_files names the file
  if(A_GAME AND NOT A_CONFIG)
    set(A_CONFIG "${NXRECOMP_ROOT}/games/${A_GAME}/config.py")
  endif()
  foreach(v INPUT CONFIG SITES PATCHES MISSED)      # the lifter runs in another folder
    if(A_${v})
      cmake_path(ABSOLUTE_PATH A_${v} BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" NORMALIZE)
    endif()
  endforeach()
  if(NOT A_SHARDS)            # one file per 96 KiB of (compressed) module: a few seconds of compiling each
    set(A_SHARDS 1)
    if(EXISTS "${A_INPUT}")
      file(SIZE "${A_INPUT}" _size)
      math(EXPR A_SHARDS "${_size} / 98304 + 1")
      if(A_SHARDS GREATER 400)
        set(A_SHARDS 400)
      endif()
    endif()
  endif()
  if(NOT A_JOBS)
    cmake_host_system_information(RESULT A_JOBS QUERY NUMBER_OF_LOGICAL_CORES)
  endif()
  if(NOT A_OUTDIR)
    set(A_OUTDIR "${CMAKE_CURRENT_BINARY_DIR}/gen/${target}")
  endif()
  cmake_path(ABSOLUTE_PATH A_OUTDIR BASE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}" NORMALIZE)
  set(extra "")
  set(game_deps "")
  if(A_CONFIG)
    list(APPEND extra --game "${A_CONFIG}")
    list(APPEND game_deps "${A_CONFIG}")
  endif()
  if(A_BASE)
    list(APPEND extra --base ${A_BASE})
  endif()
  if(A_KIND)
    list(APPEND extra --kind ${A_KIND})
  endif()
  if(NOT "${A_INDEX}" STREQUAL "")
    list(APPEND extra --index ${A_INDEX})
  endif()
  if(A_PATCHES)
    list(APPEND extra --patches ${A_PATCHES})
  endif()
  if(A_SITES)
    list(APPEND extra --sites ${A_SITES})
  endif()
  set(missed_there "")
  if(A_MISSED)
    file(GLOB missed_there CONFIGURE_DEPENDS "${A_MISSED}")      # the build looks again when it appears
  endif()
  if(missed_there)
    list(APPEND extra --missed ${A_MISSED})
    list(APPEND game_deps "${A_MISSED}")
  endif()
  set(pool "")
  if(A_JOB_POOL)
    set(pool JOB_POOL ${A_JOB_POOL})
  endif()
  set(outs "${A_OUTDIR}/funcs.h" "${A_OUTDIR}/module_${mangled}.cpp")
  set(shard_srcs "")
  math(EXPR last "${A_SHARDS} - 1")
  foreach(i RANGE ${last})
    string(LENGTH "${i}" len)
    if(len EQUAL 1)
      set(n "00${i}")
    elseif(len EQUAL 2)
      set(n "0${i}")
    else()
      set(n "${i}")
    endif()
    list(APPEND shard_srcs "${A_OUTDIR}/c_${n}.cpp")
  endforeach()
  add_custom_command(
    OUTPUT ${outs} ${shard_srcs}
    COMMAND ${CMAKE_COMMAND} -E make_directory "${A_OUTDIR}"
    COMMAND "${NX_PYTHON}" -m nxrecomp lift "${A_INPUT}" "${A_OUTDIR}" --name ${A_NAME}
            --shards ${A_SHARDS} --jobs ${A_JOBS} ${extra}
    WORKING_DIRECTORY "${NXRECOMP_ROOT}"
    DEPENDS "${A_INPUT}" ${A_SITES} ${A_PATCHES} ${NX_LIFTER_SOURCES} ${game_deps}
    COMMENT "nxrecomp: lifting ${A_NAME} (${A_INPUT})"
    ${pool}
    VERBATIM)
  add_library(${target} STATIC ${shard_srcs} "${A_OUTDIR}/module_${mangled}.cpp")
  target_include_directories(${target} PUBLIC "${NXRECOMP_ROOT}/include" "${A_OUTDIR}")
  target_compile_features(${target} PUBLIC cxx_std_20)
  target_compile_definitions(${target} PRIVATE NX_INLINE_INDIRECT)
  nxrecomp_compile_options(${target} ${NX_CPU})
  if(NX_USE_LAUNCHER)
    set_target_properties(${target} PROPERTIES CXX_COMPILER_LAUNCHER "${NX_PYTHON};${NXRECOMP_ROOT}/cmake/nx_cc_launcher.py")
  endif()
endfunction()
