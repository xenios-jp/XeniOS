/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <cstdint>
#include <iterator>
#include <vector>

#include "xenia/base/platform.h"
#include "xenia/base/xxhash.h"

#include "third_party/catch/include/catch.hpp"

namespace xe::base::test {

XE_NOINLINE uint64_t HashFolded(const uint32_t* values, size_t count) {
  uint32_t folded[8] = {};
  for (size_t i = 0; i < count; ++i) {
    folded[i % std::size(folded)] ^= values[i];
  }
  return XXH3_64bits(folded, sizeof(folded));
}

// Fails in optimized builds if the inlined hash reads the words before they are
// stored.
TEST_CASE("xxhash_inlined_after_stores", "[xxhash]") {
  std::vector<uint32_t> values;
  std::vector<uint32_t> folded(8);
  for (uint32_t i = 0; i < 20; ++i) {
    values.push_back(i * 77777);
    folded[i % 8] ^= values.back();
  }
  REQUIRE(HashFolded(values.data(), values.size()) ==
          XXH3_64bits(folded.data(), folded.size() * sizeof(uint32_t)));
}

}  // namespace xe::base::test
