# Copyright (c) 2026 Ioannis Brant-Ioannidis
# SPDX-License-Identifier: MIT

cmake_minimum_required(VERSION 3.24)

project(fbme
  VERSION 0.5.2
  DESCRIPTION "Fast bare metal extractor for ZIP and CAB archives"
  LANGUAGES C CXX)

option(FBME_BUILD_TESTS "Build the GoogleTest unit tests" ${PROJECT_IS_TOP_LEVEL})
option(FBME_BUILD_BENCH "Build the benchmark harness" ${PROJECT_IS_TOP_LEVEL})
option(FBME_BUILD_SHARED "Also build the shared library" ON)
option(FBME_LTO "Enable link-time optimisation in release builds" ON)
option(FBME_BUILD_FUZZERS "Build the libFuzzer targets (clang only)" OFF)
option(FBME_ENABLE_TEST_LICENSE_KEY
  "Include test-only license public key (tests only; never enable in release)"
  ${FBME_BUILD_TESTS})
string(TIMESTAMP FBME_BUILD_EPOCH_DEFAULT "%s" UTC)
set(FBME_BUILD_EPOCH "${FBME_BUILD_EPOCH_DEFAULT}" CACHE STRING
  "UTC build epoch seconds for license clock-skew floor")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

include(cmake/FbmeFlags.cmake)
include(cmake/Pgo.cmake)
include(cmake/Libdeflate.cmake)

# ---------------------------------------------------------------------------
# Library sources.
# ---------------------------------------------------------------------------
set(FBME_SOURCES
  src/codecs/inflate.cc
  src/codecs/lzx.cc
  src/core/arena.cc
  src/core/caps.cc
  src/core/scratch_plan.cc
  src/core/slot_ring.cc
  src/core/status.cc
  src/core/text.cc
  src/engine/api.cc
  src/engine/cab_archive.cc
  src/engine/cab_format.cc
  src/engine/context.cc
  src/engine/entry_name.cc
  src/engine/extract.cc
  src/engine/file_sink.cc
  src/engine/folder_output.cc
  src/engine/format_registry.cc
  src/engine/glob.cc
  src/engine/manifest.cc
  src/engine/matcher.cc
  src/engine/nested.cc
  src/engine/out_path.cc
  src/engine/pipeline.cc
  src/engine/scratch.cc
  src/engine/source.cc
  src/engine/zip_archive.cc
  src/engine/zip_format.cc
  src/engine/zip_stream.cc
  src/formats/cab.cc
  src/formats/detect.cc
  src/formats/zip.cc
  src/capi/fbme_c.cc
  src/license/ed25519_verify.cc
  src/license/license.cc
  src/platform/cpu.cc
  src/platform/fair_semaphore.cc
  src/platform/cpu_governor.cc
  src/platform/thread_pool.cc
)
if(WIN32)
  list(APPEND FBME_SOURCES
    src/platform/file_win.cc
    src/platform/out_file_win.cc
    src/platform/guarded_win.c
    src/platform/virtual_memory_win.cc)
else()
  list(APPEND FBME_SOURCES
    src/platform/file_posix.cc
    src/platform/out_file_posix.cc
    src/platform/virtual_memory_posix.cc)
endif()

# Compiled once, reused by the static and the shared library.
add_library(fbme_objects OBJECT ${FBME_SOURCES})
target_include_directories(fbme_objects PRIVATE
  ${PROJECT_SOURCE_DIR}/include
  ${PROJECT_SOURCE_DIR}
  ${PROJECT_SOURCE_DIR}/third_party/libdeflate)
target_compile_definitions(fbme_objects PRIVATE
  FBME_BUILDING_LIBRARY
  FBME_BUILD_EPOCH=${FBME_BUILD_EPOCH}
  $<$<BOOL:${FBME_ENABLE_TEST_LICENSE_KEY}>:FBME_ENABLE_TEST_LICENSE_KEY>)
fbme_set_library_flags(fbme_objects)

find_package(Threads REQUIRED)

# Tests and benchmarks also include internal headers from src/.
function(fbme_add_library name kind)
  add_library(${name} ${kind}
    $<TARGET_OBJECTS:fbme_objects>
    $<TARGET_OBJECTS:fbme_libdeflate>)
  target_include_directories(${name} PUBLIC
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}>
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/third_party/libdeflate>)
  target_link_libraries(${name} PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
  fbme_set_link_flags(${name})
endfunction()

fbme_add_library(fbme STATIC)
add_library(fbme::fbme ALIAS fbme)
if(WIN32)
  # Keep the static .lib apart from the shared library's import .lib.
  set_target_properties(fbme PROPERTIES OUTPUT_NAME fbme_static)
endif()

if(FBME_BUILD_SHARED)
  fbme_add_library(fbme_shared SHARED)
  fbme_hide_libdeflate_symbols(fbme_shared)
  target_compile_definitions(fbme_shared INTERFACE FBME_SHARED)
  set_target_properties(fbme_shared PROPERTIES
    OUTPUT_NAME fbme
    VERSION ${PROJECT_VERSION}
    SOVERSION ${PROJECT_VERSION_MAJOR})
  add_library(fbme::fbme_shared ALIAS fbme_shared)
endif()

# ---------------------------------------------------------------------------
# Install layout, used to build the release packages:
#   include/fbme/*.h, lib/ (static lib, import lib, .dylib), bin/ (.dll).
# ---------------------------------------------------------------------------
include(GNUInstallDirs)
install(DIRECTORY include/fbme DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(TARGETS fbme
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
if(FBME_BUILD_SHARED)
  install(TARGETS fbme_shared
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
endif()
install(FILES LICENSE DESTINATION .)
install(FILES third_party/libdeflate/COPYING
  DESTINATION . RENAME LICENSE.libdeflate)

# ---------------------------------------------------------------------------
# Tests and benchmarks.
# ---------------------------------------------------------------------------
if(FBME_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
if(FBME_BUILD_BENCH)
  add_subdirectory(bench)
endif()
fbme_add_pgo_train()
if(FBME_BUILD_FUZZERS)
  add_subdirectory(fuzz)
endif()

# ---------------------------------------------------------------------------
# Formatting and lint targets (Google style, see .clang-format/.clang-tidy).
# ---------------------------------------------------------------------------
include(cmake/StyleTargets.cmake)
