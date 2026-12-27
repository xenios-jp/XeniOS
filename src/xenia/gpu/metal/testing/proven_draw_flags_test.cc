/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <cstdint>

#include "third_party/catch/include/catch.hpp"

#include "xenia/gpu/metal/metal_shader.h"

namespace xe {
namespace gpu {
namespace metal {
namespace test {

constexpr uint32_t kSettledDraws = ProvenDrawFlags::kSettledDraws;

TEST_CASE("Proven draw flags key pipelines once settled",
          "[proven_draw_flags]") {
  ProvenDrawFlags flags;
  // The first draw narrows the flags, the count starts after it.
  for (uint32_t i = 0; i < kSettledDraws; ++i) {
    REQUIRE(flags.NoteDraw(0b111) == 0);
  }
  REQUIRE(flags.NoteDraw(0b111) == 0b111);
  // Proving more than the flags have left changes nothing.
  REQUIRE(flags.NoteDraw(0b1111) == 0b111);
  // Proving less takes the bit for good, and settling starts again.
  REQUIRE(flags.NoteDraw(0b101) == 0);
  for (uint32_t i = 1; i < kSettledDraws; ++i) {
    REQUIRE(flags.NoteDraw(0b111) == 0);
  }
  REQUIRE(flags.NoteDraw(0b111) == 0b101);
}

TEST_CASE("Proven draw flags of a stored pipeline are settled",
          "[proven_draw_flags]") {
  ProvenDrawFlags flags;
  REQUIRE(flags.NoteDraw(0b111) == 0);
  flags.NoteStored(0b110);
  REQUIRE(flags.NoteDraw(0b111) == 0b110);
  flags.NoteStored(0b011);
  REQUIRE(flags.NoteDraw(0b111) == 0b010);
  // A draw proving less still unsettles them.
  REQUIRE(flags.NoteDraw(0b101) == 0);
}

}  // namespace test
}  // namespace metal
}  // namespace gpu
}  // namespace xe
