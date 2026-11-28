// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Checks that the vendored libdeflate builds and round-trips, and that it can
// use a custom allocator (fbme will hand it arena memory in phase 3).

#include "libdeflate.h"

#include <atomic>
#include <cstdlib>
#include <string>
#include <vector>

#include "gtest/gtest.h"

namespace {

std::atomic<int> allocations{0};

void* CountingMalloc(size_t size) {
  ++allocations;
  return std::malloc(size);
}

void CountingFree(void* p) { std::free(p); }

TEST(LibdeflateTest, RoundTripsWithCustomAllocator) {
  std::string text;
  for (int i = 0; i < 5000; ++i) {
    text += "fbme extracts ZIP and CAB archives " + std::to_string(i % 97);
  }
  const auto* in = reinterpret_cast<const uint8_t*>(text.data());

  libdeflate_compressor* c = libdeflate_alloc_compressor(6);
  ASSERT_NE(c, nullptr);
  std::vector<uint8_t> packed(
      libdeflate_deflate_compress_bound(c, text.size()));
  const size_t packed_size = libdeflate_deflate_compress(
      c, in, text.size(), packed.data(), packed.size());
  libdeflate_free_compressor(c);
  ASSERT_GT(packed_size, 0u);
  ASSERT_LT(packed_size, text.size() / 5);

  libdeflate_options options = {};
  options.sizeof_options = sizeof(options);
  options.malloc_func = CountingMalloc;
  options.free_func = CountingFree;
  libdeflate_decompressor* d = libdeflate_alloc_decompressor_ex(&options);
  ASSERT_NE(d, nullptr);
  EXPECT_EQ(allocations.load(), 1);

  std::vector<uint8_t> out(text.size());
  size_t out_size = 0;
  ASSERT_EQ(libdeflate_deflate_decompress(d, packed.data(), packed_size,
                                          out.data(), out.size(), &out_size),
            LIBDEFLATE_SUCCESS);
  libdeflate_free_decompressor(d);
  ASSERT_EQ(out_size, text.size());
  EXPECT_EQ(std::string(out.begin(), out.end()), text);
  EXPECT_EQ(libdeflate_crc32(0, in, text.size()),
            libdeflate_crc32(0, out.data(), out.size()));
}

}  // namespace
