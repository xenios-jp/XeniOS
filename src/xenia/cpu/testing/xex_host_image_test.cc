/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/cpu/xex_module.h"

#include "third_party/catch/include/catch.hpp"
#include "xenia/cpu/testing/xex_fixture.h"

using xe::cpu::ReadXexHostImage;
using xe::cpu::testing::XexFixture;

TEST_CASE("A host image is the executable's decoded image",
          "[xex][host_image]") {
  XexFixture fixture;
  const auto image = ReadXexHostImage(fixture.Build());
  REQUIRE(image);
  CHECK(image->base_address == 0x82000000);
  CHECK(image->data == fixture.image);
}

TEST_CASE("A host image fits the executable heap its base is in",
          "[xex][host_image]") {
  auto read = [](uint32_t base, uint32_t image_size) {
    XexFixture fixture;
    fixture.pages = {xe::XEX_SECTION_CODE};
    fixture.base = base;
    fixture.image_size = image_size;
    fixture.ResizeImage();
    return ReadXexHostImage(fixture.Build()).has_value();
  };
  // Larger than 64 MB, as some games are.
  CHECK(read(0x82000000, 0x04090000));
  // Up to the end of the 64 KB page heap, and past it.
  CHECK(read(0x8F000000, 0x01000000));
  CHECK_FALSE(read(0x8F000000, 0x01010000));
  // The 4 KB page heap.
  CHECK(read(0x9F000000, 0x01000000));
  CHECK_FALSE(read(0x9F000000, 0x01001000));
  // Outside both.
  CHECK_FALSE(read(0x70000000, 0x10000));
  CHECK_FALSE(read(0xA0000000, 0x10000));
}

TEST_CASE("A short or garbage executable has no host image",
          "[xex][host_image]") {
  const auto xex = XexFixture().Build();
  for (size_t size : {size_t(0), size_t(4), size_t(0x18), size_t(0x100),
                      size_t(0xFFF), size_t(0x1000)}) {
    CHECK_FALSE(ReadXexHostImage({xex.data(), size}));
  }
  std::vector<uint8_t> garbage(0x3000);
  for (size_t i = 0; i < garbage.size(); ++i) {
    garbage[i] = uint8_t(i * 131 + 17);
  }
  CHECK_FALSE(ReadXexHostImage(garbage));
  // Every header byte flipped in turn: never a crash.
  for (size_t i = 0; i < 0x200; ++i) {
    auto bad = xex;
    bad[i] ^= 0xA5;
    (void)ReadXexHostImage(bad);
  }
}
