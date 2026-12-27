# Copyright (c) 2026 Ioannis Brant-Ioannidis
# SPDX-License-Identifier: MIT

# `lint` target (clang-tidy). Vendored code is excluded. scripts/lint.sh checks the format.

find_program(FBME_CLANG_TIDY NAMES clang-tidy
  HINTS /opt/homebrew/opt/llvm/bin /usr/local/opt/llvm/bin)

file(GLOB_RECURSE FBME_STYLE_FILES CONFIGURE_DEPENDS
  ${PROJECT_SOURCE_DIR}/include/*.h
  ${PROJECT_SOURCE_DIR}/src/*.h
  ${PROJECT_SOURCE_DIR}/src/*.cc
  ${PROJECT_SOURCE_DIR}/tests/*.h
  ${PROJECT_SOURCE_DIR}/tests/*.cc
  ${PROJECT_SOURCE_DIR}/bench/*.h
  ${PROJECT_SOURCE_DIR}/bench/*.cc
  ${PROJECT_SOURCE_DIR}/fuzz/*.cc)

if(FBME_CLANG_TIDY)
  set(FBME_TIDY_FILES ${FBME_STYLE_FILES})
  list(FILTER FBME_TIDY_FILES INCLUDE REGEX "\\.cc$")
  # A non-Apple clang-tidy needs the SDK path to find system headers.
  # The fuzzers and examples are not in the build's compile commands, so they get the include folders here.
  set(FBME_TIDY_EXTRA_ARGS
    --extra-arg=-I${PROJECT_SOURCE_DIR} --extra-arg=-I${PROJECT_SOURCE_DIR}/include
    --extra-arg=-I${PROJECT_SOURCE_DIR}/third_party/libdeflate)
  if(APPLE)
    execute_process(COMMAND xcrun --show-sdk-path
      OUTPUT_VARIABLE FBME_SDK_PATH OUTPUT_STRIP_TRAILING_WHITESPACE
      ERROR_QUIET)
    if(FBME_SDK_PATH)
      list(APPEND FBME_TIDY_EXTRA_ARGS --extra-arg=-isysroot${FBME_SDK_PATH})
    endif()
  endif()
  add_custom_target(lint
    COMMAND ${FBME_CLANG_TIDY} -p ${PROJECT_BINARY_DIR} --quiet
            ${FBME_TIDY_EXTRA_ARGS} ${FBME_TIDY_FILES}
    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
    COMMENT "clang-tidy (google-* checks)")
endif()
