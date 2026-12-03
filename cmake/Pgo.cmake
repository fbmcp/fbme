# Copyright (c) 2026 Ioannis Brant-Ioannidis
# SPDX-License-Identifier: MIT

# Profile-guided optimisation (docs/performance/pgo.md): build with
# FBME_PGO=generate, run the benchmark harness as the training workload,
# then build again with FBME_PGO=use. The presets do this in three commands:
#   cmake --preset pgo-gen && cmake --build --preset pgo-gen --target pgo-train
#   cmake --preset pgo-use && cmake --build --preset pgo-use
# The profile covers the library and the vendored libdeflate alike.

set(FBME_PGO "" CACHE STRING "Profile-guided optimisation: '', 'generate' or 'use'")
set_property(CACHE FBME_PGO PROPERTY STRINGS "" generate use)
set(FBME_PGO_PROFILE "${PROJECT_BINARY_DIR}/fbme.profdata" CACHE FILEPATH
  "Merged profile: written by the pgo-train target, read with FBME_PGO=use")

# The training run: the whole benchmark harness, then the merge.
function(fbme_add_pgo_train)
  if(NOT FBME_PGO STREQUAL "generate")
    return()
  endif()
  if(NOT TARGET fbme_bench)
    message(FATAL_ERROR "FBME_PGO=generate needs FBME_BUILD_BENCH=ON")
  endif()
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND NOT MSVC)
    # The merger must come from the same LLVM as the compiler.
    get_filename_component(compiler_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
    find_program(FBME_LLVM_PROFDATA NAMES llvm-profdata
      HINTS ${compiler_dir} NO_DEFAULT_PATH)
    if(NOT FBME_LLVM_PROFDATA AND APPLE)
      execute_process(COMMAND xcrun -f llvm-profdata
        OUTPUT_VARIABLE FBME_LLVM_PROFDATA OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
    endif()
    if(NOT FBME_LLVM_PROFDATA)
      find_program(FBME_LLVM_PROFDATA NAMES llvm-profdata REQUIRED)
    endif()
    set(raw_dir ${PROJECT_BINARY_DIR}/pgo-raw)
    add_custom_target(pgo-train
      COMMAND ${CMAKE_COMMAND} -E rm -rf ${raw_dir}
      COMMAND ${CMAKE_COMMAND} -E make_directory ${raw_dir}
      COMMAND ${CMAKE_COMMAND} -E env LLVM_PROFILE_FILE=${raw_dir}/%p.profraw
              $<TARGET_FILE:fbme_bench>
      COMMAND ${FBME_LLVM_PROFDATA} merge -o ${FBME_PGO_PROFILE} ${raw_dir}
      DEPENDS fbme_bench
      USES_TERMINAL
      COMMENT "Training run for PGO: the benchmark harness")
  else()
    # GCC writes .gcda files and MSVC .pgc files as the program exits; the
    # use build reads them directly.
    add_custom_target(pgo-train
      COMMAND $<TARGET_FILE:fbme_bench>
      DEPENDS fbme_bench
      USES_TERMINAL
      COMMENT "Training run for PGO: the benchmark harness")
  endif()
endfunction()

if(FBME_PGO STREQUAL "")
  return()
endif()
if(NOT FBME_PGO MATCHES "^(generate|use)$")
  message(FATAL_ERROR "Unknown FBME_PGO value: ${FBME_PGO}")
endif()
if(NOT FBME_SANITIZE STREQUAL "" OR FBME_BUILD_FUZZERS)
  message(FATAL_ERROR "FBME_PGO does not mix with sanitizers or fuzzers")
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND NOT MSVC)
  # Clang's own (front-end) instrumentation: its profiles survive small
  # source changes better than GCC-style ones.
  if(FBME_PGO STREQUAL "generate")
    add_compile_options(-fprofile-instr-generate)
    add_link_options(-fprofile-instr-generate)
  else()
    if(NOT EXISTS "${FBME_PGO_PROFILE}")
      message(FATAL_ERROR "No profile at ${FBME_PGO_PROFILE}: build the "
                          "pgo-train target of the pgo-gen preset first")
    endif()
    # Code the training run never reaches (Windows paths, error cases) has
    # no profile; that is expected, so those warnings stay off.
    add_compile_options(-fprofile-instr-use=${FBME_PGO_PROFILE}
                        -Wno-profile-instr-unprofiled
                        -Wno-profile-instr-out-of-date)
    add_link_options(-fprofile-instr-use=${FBME_PGO_PROFILE})
  endif()
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  get_filename_component(FBME_PGO_DIR "${FBME_PGO_PROFILE}" DIRECTORY)
  if(FBME_PGO STREQUAL "generate")
    add_compile_options(-fprofile-generate=${FBME_PGO_DIR}/gcda)
    add_link_options(-fprofile-generate=${FBME_PGO_DIR}/gcda)
  else()
    add_compile_options(-fprofile-use=${FBME_PGO_DIR}/gcda
                        -fprofile-partial-training -Wno-missing-profile)
  endif()
elseif(MSVC)
  # MSVC profiles need whole-program optimisation; /GL is added for the
  # library by FBME_LTO, the linker flags here.
  if(FBME_PGO STREQUAL "generate")
    add_link_options(/LTCG /GENPROFILE:PGD=${FBME_PGO_PROFILE})
  else()
    add_link_options(/LTCG /USEPROFILE:PGD=${FBME_PGO_PROFILE})
  endif()
else()
  message(FATAL_ERROR "FBME_PGO is not supported with ${CMAKE_CXX_COMPILER_ID}")
endif()
