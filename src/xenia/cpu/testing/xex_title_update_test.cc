/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/cpu/xex_module.h"

#include <cstring>
#include <memory>

#include "third_party/catch/include/catch.hpp"
#include "xenia/cpu/processor.h"
#include "xenia/cpu/testing/util.h"
#include "xenia/cpu/testing/xex_fixture.h"
#include "xenia/memory.h"

using namespace xe::cpu;
using xe::cpu::testing::XexFixture;
using xe::cpu::testing::XexpFixture;

namespace {

// The image's hash once loaded, worked out on a copy of it.
std::optional<uint64_t> CodeHash(XexHostImage image) {
  return LoadXexHostImageCode(image);
}

std::vector<uint8_t> PatchHeadersOf(const std::vector<uint8_t>& xexp) {
  return {xexp.begin(), xexp.begin() + 0x1000};
}

}  // namespace

TEST_CASE("A title update fits by signature, then by key",
          "[xex][title_update]") {
  const auto base = XexFixture().Headers();
  XexpFixture update;
  update.base_headers = base;
  CHECK(GetTitleUpdateFit(base, PatchHeadersOf(update.Build()), false) ==
        TitleUpdateFit::kSignature);
  update.signature_fit = false;
  CHECK(GetTitleUpdateFit(base, PatchHeadersOf(update.Build()), false) ==
        TitleUpdateFit::kKey);
  update.key_fit = false;
  CHECK(GetTitleUpdateFit(base, PatchHeadersOf(update.Build()), false) ==
        TitleUpdateFit::kNone);
  // Another key: no fit.
  update.key_fit = true;
  CHECK(GetTitleUpdateFit(base, PatchHeadersOf(update.Build()), true) ==
        TitleUpdateFit::kNone);
  CHECK(GetPatchTargetVersion(PatchHeadersOf(update.Build())) == 0x00000A01);
  // An executable isn't an update.
  CHECK(GetTitleUpdateFit(base, base, false) == TitleUpdateFit::kNone);
  CHECK(GetPatchTargetVersion(base) == 0);
}

TEST_CASE("Broken title update headers fit nothing, never a crash",
          "[xex][title_update]") {
  const auto base = XexFixture().Headers();
  XexpFixture update;
  update.base_headers = base;
  const auto patch = PatchHeadersOf(update.Build());
  for (size_t size : {size_t(0), size_t(8), size_t(0x18), size_t(0x28),
                      size_t(0x200), size_t(0x240)}) {
    CHECK(GetTitleUpdateFit(base, {patch.data(), size}, false) ==
          TitleUpdateFit::kNone);
    (void)GetTitleUpdateFit({base.data(), size}, patch, false);
  }
  for (size_t i = 0; i < 0x300; ++i) {
    auto bad = patch;
    bad[i] ^= 0x5A;
    (void)GetTitleUpdateFit(base, bad, false);
    (void)GetPatchTargetVersion(bad);
  }
}

TEST_CASE("Launch picks the best fit, then the newest, then the first listed",
          "[xex][title_update]") {
  using F = TitleUpdateFit;
  CHECK_FALSE(PickTitleUpdate({}));
  std::vector<TitleUpdateCandidate> none = {{F::kNone, 9}, {F::kNone, 1}};
  CHECK_FALSE(PickTitleUpdate(none));
  std::vector<TitleUpdateCandidate> fits = {
      {F::kKey, 9}, {F::kSignature, 1}, {F::kNone, 20}};
  CHECK(PickTitleUpdate(fits) == 1);
  std::vector<TitleUpdateCandidate> newest = {
      {F::kSignature, 1}, {F::kSignature, 3}, {F::kSignature, 2}};
  CHECK(PickTitleUpdate(newest) == 1);
  std::vector<TitleUpdateCandidate> tie = {
      {F::kKey, 2}, {F::kSignature, 3}, {F::kSignature, 3}};
  CHECK(PickTitleUpdate(tie) == 1);
}

namespace {

// A base executable and an update that moves and clears parts of its code.
struct UpdatedFixture {
  XexFixture base;
  XexFixture updated;
  XexpFixture update;

  UpdatedFixture() {
    updated = base;
    auto& image = updated.image;
    std::memmove(image.data() + 0x20000, image.data() + 0x10100, 0x200);
    std::memset(image.data() + 0x18000, 0, 0x100);
    // The updated headers' page digests are kept in the base's headers for
    // the header delta to copy in.
    const auto headers = updated.Headers();
    const size_t at = XexFixture::DigestsOffset(headers);
    base.header_tail.assign(headers.begin() + at,
                            headers.begin() + at + updated.DigestsSize());
    update.base_headers = base.Headers();
    update.header_records = {{uint32_t(XexFixture::kTailOffset), uint32_t(at),
                              uint16_t(updated.DigestsSize()), true}};
    update.image_source_size = uint32_t(base.image.size());
    update.image_records = {{0x10100, 0x20000, 0x200, true},
                            {0, 0x18000, 0x100, false}};
  }
};

}  // namespace

TEST_CASE("A title update applies to a host image as to a loaded one",
          "[xex][title_update]") {
  UpdatedFixture fixture;
  auto image = ReadXexHostImage(fixture.base.Build());
  REQUIRE(image);
  REQUIRE(XexModule::ApplyPatchToHostImage(*image, fixture.update.Build()) ==
          0);
  CHECK(image->data == fixture.updated.image);
  const auto updated = ReadXexHostImage(fixture.updated.Build());
  REQUIRE(updated);
  CHECK(CodeHash(*image) == CodeHash(*updated));
  CHECK(CodeHash(*image) != CodeHash(*ReadXexHostImage(fixture.base.Build())));
}

TEST_CASE("A title update is applied in place, with no second image",
          "[xex][title_update]") {
  UpdatedFixture fixture;
  auto image = ReadXexHostImage(fixture.base.Build());
  REQUIRE(image);
  image->data.reserve(fixture.updated.image.size());
  const uint8_t* buffer = image->data.data();
  REQUIRE(XexModule::ApplyPatchToHostImage(*image, fixture.update.Build()) ==
          0);
  CHECK(image->data.data() == buffer);
  CHECK(image->data == fixture.updated.image);
}

TEST_CASE("A title update that doesn't fit is an error, never a crash",
          "[xex][title_update]") {
  UpdatedFixture fixture;
  const auto original = ReadXexHostImage(fixture.base.Build());
  REQUIRE(original);
  auto expect_error = [&](const std::vector<uint8_t>& xexp) {
    auto image = *original;
    const int result = XexModule::ApplyPatchToHostImage(image, xexp);
    CHECK(result != 0);
    // Refused before the image is touched: its headers are the base's.
    CHECK(image.headers == original->headers);
    return result;
  };
  {
    auto update = fixture.update;
    update.key_fit = false;
    CHECK(expect_error(update.Build()) == 7);
  }
  {
    // The image it builds isn't the one its headers describe.
    auto update = fixture.update;
    update.header_records.clear();
    CHECK(expect_error(update.Build()) == 10);
  }
  {
    auto xexp = fixture.update.Build();
    xexp.back() ^= 0xFF;
    CHECK(expect_error(xexp) == 9);
  }
  {
    // Records outside the image.
    auto update = fixture.update;
    update.image_records.push_back({0, 0x3FF80, 0x100, false});
    expect_error(update.Build());
    update.image_records.back() = {0x7FFF0000, 0, 0x100, true};
    expect_error(update.Build());
    update = fixture.update;
    update.header_records.push_back({0, 0xFFF0, 0x100, true});
    expect_error(update.Build());
  }
  {
    auto update = fixture.update;
    update.image_source_size = 0x50000;
    CHECK(expect_error(update.Build()) == 11);
  }
  const auto xexp = fixture.update.Build();
  for (size_t size : {size_t(0), size_t(0x18), size_t(0x200), size_t(0x1000),
                      xexp.size() - 1}) {
    expect_error({xexp.begin(), xexp.begin() + size});
  }
  for (size_t i = 0; i < 0x300; ++i) {
    auto bad = xexp;
    bad[i] ^= 0x5A;
    auto image = *original;
    (void)XexModule::ApplyPatchToHostImage(image, bad);
  }
}

TEST_CASE("A title update applied on the host matches the loader's",
          "[xex][title_update]") {
  UpdatedFixture fixture;
  const auto base_xex = fixture.base.Build();
  const auto xexp = fixture.update.Build();
  auto host = ReadXexHostImage(base_xex);
  REQUIRE(host);
  REQUIRE(XexModule::ApplyPatchToHostImage(*host, xexp) == 0);

  auto memory = std::make_unique<xe::Memory>();
  REQUIRE(memory->Initialize());
  auto processor = std::make_unique<Processor>(memory.get(), nullptr);
  REQUIRE(processor->Setup(xe::cpu::testing::CreateBackend()));
  auto module = std::make_unique<XexModule>(processor.get(), nullptr);
  REQUIRE(module->Load("default.xex", "game:\\default.xex", base_xex.data(),
                       base_xex.size()));
  auto patch = std::make_unique<XexModule>(processor.get(), nullptr);
  REQUIRE(patch->Load("default.xexp", "update:\\default.xexp", xexp.data(),
                      xexp.size()));
  REQUIRE(patch->ApplyPatch(module.get()) == 0);
  CHECK(module->base_address() == host->base_address);
  const auto headers = module->header_data();
  CHECK(std::equal(headers.begin(), headers.end(), host->headers.begin(),
                   host->headers.end()));
  const uint8_t* loaded = memory->TranslateVirtual(module->base_address());
  CHECK(std::equal(host->data.begin(), host->data.end(), loaded));
  module->Unload();
}
