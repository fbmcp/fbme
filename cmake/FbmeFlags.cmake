# Copyright (c) 2026 Ioannis Brant-Ioannidis
# SPDX-License-Identifier: MIT

# Compiler and linker flags shared by all fbme targets.

set(FBME_SANITIZE "" CACHE STRING "Sanitizer build: '', 'address' or 'thread'")
set_property(CACHE FBME_SANITIZE PROPERTY STRINGS "" address thread)

# Sanitizers must apply to every target (library, tests, GoogleTest).
if(FBME_SANITIZE STREQUAL "address")
  # The vptr check needs RTTI in every object, but the library is built
  # with -fno-rtti, so polymorphic types shared with the (RTTI) client,
  # such as std::function and shared_ptr control blocks, give false
  # reports. Every other UBSan check stays on.
  add_compile_options(-fsanitize=address,undefined -fno-sanitize=vptr
                      -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
  add_link_options(-fsanitize=address,undefined -fno-sanitize=vptr)
elseif(FBME_SANITIZE STREQUAL "thread")
  add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
  add_link_options(-fsanitize=thread)
elseif(NOT FBME_SANITIZE STREQUAL "")
  message(FATAL_ERROR "Unknown FBME_SANITIZE value: ${FBME_SANITIZE}")
endif()

# Fuzzing: coverage instrumentation for everything; the fuzz targets add
# the libFuzzer runtime when they link (FBME_FUZZER_LINK).
if(FBME_BUILD_FUZZERS)
  if(CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang")
    # Apple clang ships no libFuzzer runtime. Instrument with its coverage
    # flags and link the runtime of Homebrew LLVM (brew install llvm),
    # together with the libc++ that runtime was built against.
    file(GLOB FBME_FUZZER_RUNTIME
      /opt/homebrew/opt/llvm/lib/clang/*/lib/darwin/libclang_rt.fuzzer_osx.a)
    if(NOT FBME_FUZZER_RUNTIME)
      message(FATAL_ERROR "libFuzzer runtime not found: brew install llvm")
    endif()
    list(GET FBME_FUZZER_RUNTIME 0 FBME_FUZZER_RUNTIME)
    add_compile_options(
      -fsanitize-coverage=inline-8bit-counters,pc-table,trace-cmp)
    set(FBME_FUZZER_LINK ${FBME_FUZZER_RUNTIME}
      -L/opt/homebrew/opt/llvm/lib/c++
      -Wl,-rpath,/opt/homebrew/opt/llvm/lib/c++)
  else()
    add_compile_options(-fsanitize=fuzzer-no-link)
    set(FBME_FUZZER_LINK -fsanitize=fuzzer)
  endif()
endif()

if(FBME_LTO AND FBME_SANITIZE STREQUAL "")
  include(CheckIPOSupported)
  check_ipo_supported(RESULT FBME_IPO_SUPPORTED OUTPUT FBME_IPO_ERROR)
endif()

# Flags for code that is part of the library itself. The core follows the
# Google style rules that also help speed: no exceptions and no RTTI.
function(fbme_set_library_flags target)
  set_target_properties(${target} PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    C_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON)
  target_compile_options(${target} PRIVATE
    -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion
    -fno-exceptions -fno-rtti
    $<$<CONFIG:Release,RelWithDebInfo>:-O3>)
  fbme_set_ipo(${target})
endfunction()

if(NOT APPLE)
  include(CheckCXXCompilerFlag)
  check_cxx_compiler_flag("-fno-semantic-interposition" FBME_HAS_NO_SEMANTIC_INTERPOSITION)
endif()

set(FBME_OBFUSCATE_FLAGS "")
list(APPEND FBME_OBFUSCATE_FLAGS -O3 -fomit-frame-pointer -ffunction-sections -fdata-sections)
if(FBME_HAS_NO_SEMANTIC_INTERPOSITION)
  list(APPEND FBME_OBFUSCATE_FLAGS -fno-semantic-interposition)
endif()

function(fbme_set_link_flags target)
  fbme_set_ipo(${target})
  if(APPLE)
    target_link_options(${target} PRIVATE
      $<$<CONFIG:Release>:-Wl,-x -Wl,-S -Wl,-dead_strip>)
  else()
    target_link_options(${target} PRIVATE
      $<$<CONFIG:Release>:-Wl,-s -Wl,--gc-sections>)
  endif()
endfunction()

function(fbme_set_ipo target)
  if(FBME_IPO_SUPPORTED)
    set_target_properties(${target} PROPERTIES
      INTERPROCEDURAL_OPTIMIZATION_RELEASE ON
      INTERPROCEDURAL_OPTIMIZATION_RELWITHDEBINFO ON)
  endif()
endfunction()
