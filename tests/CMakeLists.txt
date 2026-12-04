# Copyright (c) 2026 Ioannis Brant-Ioannidis
# SPDX-License-Identifier: MIT

include(FetchContent)
FetchContent_Declare(googletest
  GIT_REPOSITORY https://github.com/google/googletest.git
  GIT_TAG v1.17.0
  GIT_SHALLOW TRUE
  EXCLUDE_FROM_ALL)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

add_executable(fbme_tests
  arena_test.cc
  bit_reader_test.cc
  capi_smoke.c
  capi_test.cc
  caps_test.cc
  extract_cab_test.cc
  extract_callback_test.cc
  extract_folder_test.cc
  extract_nested_test.cc
  format_test.cc
  extract_zip_test.cc
  fair_semaphore_test.cc
  file_test.cc
  glob_test.cc
  inflate_test.cc
  libdeflate_test.cc
  license_test.cc
  lzx_test.cc
  matcher_test.cc
  out_path_test.cc
  scratch_plan_test.cc
  slot_ring_test.cc
  status_test.cc
  text_test.cc
  thread_pool_test.cc
  zip_fixtures_test.cc
  zip_stream_test.cc)
target_link_libraries(fbme_tests PRIVATE fbme fbme_libdeflate_compress
  GTest::gtest_main)
target_compile_definitions(fbme_tests PRIVATE
  FBME_TESTDATA_DIR="${PROJECT_SOURCE_DIR}/testdata")

# A real license for the tests that need a usable one: FBME_LICENSE at configure time (CI: a GitHub
# secret), else fbmcp-l's issued CI license next to this checkout. No build trusts fbmcp-l's test keys.
set(FBME_TEST_LICENSE "$ENV{FBME_LICENSE}")
set(FBME_CI_LICENSE_FILE "${PROJECT_SOURCE_DIR}/../fbmcp-l/fbme/issued/fbmcp-ci.lic")
if(NOT FBME_TEST_LICENSE AND EXISTS "${FBME_CI_LICENSE_FILE}")
  file(READ "${FBME_CI_LICENSE_FILE}" FBME_TEST_LICENSE)
  string(STRIP "${FBME_TEST_LICENSE}" FBME_TEST_LICENSE)
endif()
if(NOT FBME_TEST_LICENSE)
  message(WARNING "No real fbme license: set FBME_LICENSE before configuring. Tests that need a usable license will fail.")
endif()

include(GoogleTest)
# The test that measures CPU use runs alone: tests running next to it (ctest -j)
# take the CPU it measures.
gtest_discover_tests(fbme_tests
  DISCOVERY_MODE PRE_TEST
  TEST_FILTER "-*CapsMeasuredCpu"
  PROPERTIES ENVIRONMENT "FBME_LICENSE=${FBME_TEST_LICENSE}")
gtest_discover_tests(fbme_tests
  DISCOVERY_MODE PRE_TEST
  TEST_FILTER "*CapsMeasuredCpu"
  PROPERTIES ENVIRONMENT "FBME_LICENSE=${FBME_TEST_LICENSE}" RUN_SERIAL TRUE)

# Writes the CABs of testdata/cab/ (run by hand when the writer changes).
add_executable(fbme_make_cab_fixtures tools/make_cab_fixtures.cc)
target_include_directories(fbme_make_cab_fixtures PRIVATE ${PROJECT_SOURCE_DIR}
  ${PROJECT_SOURCE_DIR}/third_party/libdeflate)

# Independent check of locations and callback modes with Python's zipfile.
add_executable(fbme_locate_helper tools/locate_helper.cc)
target_link_libraries(fbme_locate_helper PRIVATE fbme)
find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
  file(GLOB FBME_ZIP_FIXTURES ${PROJECT_SOURCE_DIR}/testdata/zip/*.zip)
  add_test(NAME PythonVerifyZip
    COMMAND ${Python3_EXECUTABLE} -I
            ${CMAKE_CURRENT_SOURCE_DIR}/tools/verify_locations.py
            $<TARGET_FILE:fbme_locate_helper>
            ${CMAKE_CURRENT_BINARY_DIR}/verify_locations
            ${FBME_ZIP_FIXTURES})
  set_tests_properties(PythonVerifyZip PROPERTIES
    ENVIRONMENT "FBME_LICENSE=${FBME_TEST_LICENSE}")
endif()

# Independent check of CAB decoding with cabextract (libmspack). It runs
# only when cabextract is installed (brew install cabextract).
find_program(FBME_CABEXTRACT cabextract)
if(Python3_FOUND AND FBME_CABEXTRACT)
  file(GLOB FBME_CAB_FIXTURES ${PROJECT_SOURCE_DIR}/testdata/cab/*.cab)
  add_test(NAME CabextractVerifyCab
    COMMAND ${Python3_EXECUTABLE} -I
            ${CMAKE_CURRENT_SOURCE_DIR}/tools/verify_cab.py
            ${FBME_CABEXTRACT} $<TARGET_FILE:fbme_locate_helper>
            ${CMAKE_CURRENT_BINARY_DIR}/verify_cab
            ${FBME_CAB_FIXTURES})
  set_tests_properties(CabextractVerifyCab PROPERTIES
    ENVIRONMENT "FBME_LICENSE=${FBME_TEST_LICENSE}")
endif()
