/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <cstdint>

#include "xenia/base/bit_range.h"

#include "third_party/catch/include/catch.hpp"

namespace xe::base::test {

TEST_CASE("bit_range_set_whole_blocks", "[bit_range]") {
  uint64_t bits[4] = {};
  xe::bit_range::SetRange(bits, 3, 250);
  REQUIRE(bits[0] == ~uint64_t(7));
  REQUIRE(bits[1] == ~uint64_t(0));
  REQUIRE(bits[2] == ~uint64_t(0));
  REQUIRE(bits[3] == (uint64_t(1) << 61) - 1);
}

}  // namespace xe::base::test
