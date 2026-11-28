# Copyright (c) 2026 Ioannis Brant-Ioannidis
# SPDX-License-Identifier: MIT

# `format`, `format-check` and `lint` targets. Vendored code is excluded.

find_program(FBME_CLANG_FORMAT NAMES clang-format
  HINTS /opt/homebrew/opt/llvm/bin /usr/local/opt/llvm/bin)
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

if(FBME_CLANG_FORMAT)
  add_custom_target(format
    COMMAND ${FBME_CLANG_FORMAT} -i --style=file ${FBME_STYLE_FILES}
    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
    COMMENT "clang-format (Google style)")
  add_custom_target(format-check
    COMMAND ${FBME_CLANG_FORMAT} --dry-run --Werror --style=file
            ${FBME_STYLE_FILES}
    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
    COMMENT "Checking Google style formatting")
endif()

if(FBME_CLANG_TIDY)
  set(FBME_TIDY_FILES ${FBME_STYLE_FILES})
  list(FILTER FBME_TIDY_FILES INCLUDE REGEX "\\.cc$")
  if(WIN32)
    list(FILTER FBME_TIDY_FILES EXCLUDE REGEX "_posix\\.cc$")
  else()
    list(FILTER FBME_TIDY_FILES EXCLUDE REGEX "_win\\.cc$")
  endif()
  # A non-Apple clang-tidy needs the SDK path to find system headers.
  set(FBME_TIDY_EXTRA_ARGS "")
  if(APPLE)
    execute_process(COMMAND xcrun --show-sdk-path
      OUTPUT_VARIABLE FBME_SDK_PATH OUTPUT_STRIP_TRAILING_WHITESPACE
      ERROR_QUIET)
    if(FBME_SDK_PATH)
      set(FBME_TIDY_EXTRA_ARGS --extra-arg=-isysroot${FBME_SDK_PATH})
    endif()
  endif()
  add_custom_target(lint
    COMMAND ${FBME_CLANG_TIDY} -p ${PROJECT_BINARY_DIR} --quiet
            ${FBME_TIDY_EXTRA_ARGS} ${FBME_TIDY_FILES}
    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
    COMMENT "clang-tidy (google-* checks)")
endif()
