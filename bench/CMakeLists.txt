# Copyright (c) 2026 Ioannis Brant-Ioannidis
# SPDX-License-Identifier: MIT

add_executable(fbme_bench bench_main.cc)
target_link_libraries(fbme_bench PRIVATE fbme fbme_libdeflate_compress)
fbme_set_ipo(fbme_bench)
if(NOT MSVC)
  target_compile_options(fbme_bench PRIVATE
    $<$<CONFIG:Release,RelWithDebInfo>:-O3>)
endif()
