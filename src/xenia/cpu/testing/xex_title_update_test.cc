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

using namespace xe::cpu;
using xe::cpu::testing::XexFixture;
using xe::cpu::testing::XexpFixture;

namespace {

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
