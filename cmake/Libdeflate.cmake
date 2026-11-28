# Copyright (c) 2026 Ioannis Brant-Ioannidis
# SPDX-License-Identifier: MIT

# Vendored libdeflate (MIT). It keeps its own C style and is excluded from
# formatting and lint. See third_party/libdeflate/VENDORED.txt.

set(FBME_LIBDEFLATE_DIR ${PROJECT_SOURCE_DIR}/third_party/libdeflate)

# Decompression and CRC-32 only: this part ships inside fbme.
add_library(fbme_libdeflate OBJECT
  ${FBME_LIBDEFLATE_DIR}/lib/utils.c
  ${FBME_LIBDEFLATE_DIR}/lib/arm/cpu_features.c
  ${FBME_LIBDEFLATE_DIR}/lib/x86/cpu_features.c
  ${FBME_LIBDEFLATE_DIR}/lib/deflate_decompress.c
  ${FBME_LIBDEFLATE_DIR}/lib/crc32.c)

# The compressor is only used by tests and benchmarks to make input data.
add_library(fbme_libdeflate_compress STATIC
  ${FBME_LIBDEFLATE_DIR}/lib/deflate_compress.c)

foreach(target fbme_libdeflate fbme_libdeflate_compress)
  target_include_directories(${target} PUBLIC ${FBME_LIBDEFLATE_DIR})
  set_target_properties(${target} PROPERTIES
    C_VISIBILITY_PRESET hidden
    POSITION_INDEPENDENT_CODE ON)
  if(MSVC)
    target_compile_options(${target} PRIVATE /W0
      $<$<CONFIG:Release,RelWithDebInfo>:/O2>)
    target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
  else()
    target_compile_options(${target} PRIVATE -w
      $<$<CONFIG:Release,RelWithDebInfo>:-O2>)
  endif()
  fbme_set_ipo(${target})
endforeach()

# libdeflate marks its API with default visibility. Inside libfbme those
# symbols must stay private, or they could clash with a copy of libdeflate
# the client links itself. On Windows nothing is exported unless
# LIBDEFLATE_DLL is set, so only the other platforms need this.
function(fbme_hide_libdeflate_symbols target)
  if(APPLE)
    target_link_options(${target} PRIVATE
      "LINKER:-unexported_symbol,_libdeflate_*")
  elseif(NOT WIN32)
    set(script ${PROJECT_BINARY_DIR}/fbme_exports.map)
    file(WRITE ${script} "{ global: *fbme*; local: *; };\n")
    target_link_options(${target} PRIVATE "LINKER:--version-script=${script}")
  endif()
endfunction()
