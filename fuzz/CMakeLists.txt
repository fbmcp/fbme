# Copyright (c) 2026 Ioannis Brant-Ioannidis
# SPDX-License-Identifier: MIT

# libFuzzer targets. They need clang: on Linux with its libFuzzer runtime
# (apt install libclang-rt-18-dev), on macOS Homebrew LLVM (see
# cmake/FbmeFlags.cmake):
#   cmake --preset fuzz && cmake --build --preset fuzz
#   ./build/fuzz/fuzz/fbme_make_seeds seeds
#   ./build/fuzz/fuzz/fbme_zip_fuzzer -max_total_time=60 corpus/zip seeds/zip
foreach(name cab_fuzzer inflate_fuzzer lzx_fuzzer path_fuzzer zip_fuzzer)
  add_executable(fbme_${name} ${name}.cc)
  target_link_libraries(fbme_${name} PRIVATE fbme)
  target_include_directories(fbme_${name} PRIVATE ${PROJECT_SOURCE_DIR})
  target_link_libraries(fbme_${name} PRIVATE ${FBME_FUZZER_LINK})
endforeach()

# Seed inputs made with the test writers (a normal program, no fuzzer).
add_executable(fbme_make_seeds make_seeds.cc)
target_include_directories(fbme_make_seeds PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(fbme_make_seeds PRIVATE fbme_libdeflate
  fbme_libdeflate_compress)
