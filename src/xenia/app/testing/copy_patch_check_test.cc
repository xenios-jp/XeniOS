/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/app/copy_patch_check.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <tuple>

#include "third_party/catch/include/catch.hpp"
#include "third_party/fmt/include/fmt/format.h"
#include "xenia/base/byte_order.h"
#include "xenia/cpu/processor.h"
#include "xenia/cpu/testing/util.h"
#include "xenia/cpu/testing/xex_fixture.h"
#include "xenia/cpu/xex_module.h"
#include "xenia/memory.h"
#include "xenia/patcher/patcher.h"

namespace {

using namespace xe;
using xe::app::CheckCopyPatches;
using xe::app::CheckExecutablePatches;
using xe::app::CopyPatchCheck;
using xe::app::TitleUpdateData;
using xe::cpu::testing::XexFixture;
using xe::cpu::testing::XexpFixture;
using xe::patcher::PatchApplyState;
using xe::patcher::PatchFailure;
using xe::patcher::PatchStatus;

constexpr uint32_t kTitleId = 0xABCD07E6;
constexpr uint32_t kCode = 0x82010000;

// A folder of the test's own, removed after.
struct TempDir {
  std::filesystem::path path;
  explicit TempDir(std::string_view name)
      : path(std::filesystem::temp_directory_path() / name) {
    std::filesystem::remove_all(path);
    std::filesystem::create_directories(path);
  }
  ~TempDir() { std::filesystem::remove_all(path); }
};

void WriteFile(const std::filesystem::path& path,
               std::span<const uint8_t> data) {
  std::filesystem::create_directories(path.parent_path());
  std::FILE* out = std::fopen(path.string().c_str(), "wb");
  REQUIRE(out);
  std::fwrite(data.data(), 1, data.size(), out);
  std::fclose(out);
}

uint32_t WordAt(const XexFixture& xex, uint32_t address) {
  return xe::load_and_swap<uint32_t>(xex.image.data() + (address - xex.base));
}

std::optional<uint64_t> HashOf(const XexFixture& xex) {
  auto image = cpu::ReadXexHostImage(xex.Build());
  return image ? cpu::LoadXexHostImageCode(*image) : std::nullopt;
}

// The title's patch file, for the builds of |stock| and |updated|.
void WritePatches(const std::filesystem::path& dir, const XexFixture& stock,
                  uint64_t updated_hash) {
  const uint64_t stock_hash = *HashOf(stock);
  const std::string text = fmt::format(
      R"(title_name = "Test Game"
title_ids = ["ABCD07E6"]

[builds]
stock = {{ hash = "{:016X}" }}
updated = {{ hash = "{:016X}" }}

[[patch]]
name = "Fits"
is_enabled = true
    [[patch.be32]]
    address = 0x{:08X}
    value = 0x60000000
    expect = 0x{:08X}

[[patch]]
name = "Other code"
is_enabled = true
    [[patch.be32]]
    address = 0x{:08X}
    value = 0x60000000
    expect = 0x{:08X}

[[patch]]
name = "Off"
is_enabled = false
    [[patch.be32]]
    address = 0x{:08X}
    value = 0x60000000

[[patch]]
name = "Updated only"
is_enabled = true
builds = ["updated"]
    [[patch.be32]]
    address = 0x{:08X}
    value = 0x60000000
)",
      stock_hash, updated_hash, kCode, WordAt(stock, kCode), kCode + 4,
      ~WordAt(stock, kCode + 4), kCode + 8, kCode + 12);
  const std::vector<uint8_t> bytes(text.begin(), text.end());
  WriteFile(dir / "ABCD07E6 - Test Game.patch.toml", bytes);
}

const PatchApplyState* StateOf(const CopyPatchCheck& check,
                               std::string_view name) {
  for (const PatchApplyState& state : check.patches) {
    if (state.patch_name == name) {
      return &state;
    }
  }
  return nullptr;
}

auto Fields(const PatchApplyState& s) {
  return std::tie(s.title_id, s.file, s.patch_name, s.status, s.reason,
                  s.failure, s.wanted, s.module_hash, s.build);
}

// The module hash and patch states a launch gives: the executable (and its
// update) loaded into guest memory, hashed and patched as the kernel does.
std::pair<uint64_t, std::vector<PatchApplyState>> Launch(
    const std::filesystem::path& patches, std::span<const uint8_t> xex,
    std::span<const uint8_t> xexp) {
  auto memory = std::make_unique<Memory>();
  REQUIRE(memory->Initialize());
  auto processor = std::make_unique<cpu::Processor>(memory.get(), nullptr);
  REQUIRE(processor->Setup(cpu::testing::CreateBackend()));
  auto module = std::make_unique<cpu::XexModule>(processor.get(), nullptr);
  REQUIRE(module->Load("default.xex", "game:\\default.xex", xex.data(),
                       xex.size()));
  if (!xexp.empty()) {
    auto patch = std::make_unique<cpu::XexModule>(processor.get(), nullptr);
    REQUIRE(patch->Load("default.xexp", "update:\\default.xexp", xexp.data(),
                        xexp.size()));
    REQUIRE(patch->ApplyPatch(module.get()) == 0);
  }
  REQUIRE(module->LoadContinue());
  // UserModule::CalculateHash.
  const auto* security = module->xex_security_info();
  const auto range = cpu::GetModuleCodeRange(
      {security->page_descriptors, security->page_descriptor_count},
      memory->LookupHeap(module->base_address())->page_size());
  REQUIRE(range);
  const uint64_t hash = cpu::HashModuleCode(
      {memory->TranslateVirtual(module->base_address() + range->offset),
       range->size});
  // KernelState::FinishLoadingUserModule.
  patcher::Patcher patcher(patches);
  patcher.ApplyPatchesForTitle(memory.get(), kTitleId, hash, true,
                               module->base_address(), module->image_size());
  auto states = patcher.PatchStates();
  module->Unload();
  return {hash, std::move(states)};
}

// A stock executable and an update that changes its code.
struct Game {
  XexFixture stock;
  XexFixture updated;
  XexpFixture update;
  Game() {
    // Not a title with a bundled patch file.
    stock.title_id = kTitleId;
    updated = stock;
    std::memset(updated.image.data() + 0x10100, 0, 0x100);
    const auto headers = updated.Headers();
    const size_t at = XexFixture::DigestsOffset(headers);
    stock.header_tail.assign(headers.begin() + at,
                             headers.begin() + at + updated.DigestsSize());
    update.base_headers = stock.Headers();
    update.header_records = {{uint32_t(XexFixture::kTailOffset), uint32_t(at),
                              uint16_t(updated.DigestsSize()), true}};
    update.image_source_size = uint32_t(stock.image.size());
    update.image_records = {{0, 0x10100, 0x100, false}};
  }
};

}  // namespace

TEST_CASE("A copy's patches are checked as its launch checks them",
          "[app][patch_check]") {
  Game game;
  TempDir patches("xenia-copy-patch-check-patches");
  WritePatches(patches.path, game.stock, *HashOf(game.updated));
  const auto stock_xex = game.stock.Build();
  const auto xexp = game.update.Build();
  patcher::Patcher patcher(patches.path);

  for (const bool with_update : {false, true}) {
    std::vector<TitleUpdateData> updates;
    if (with_update) {
      updates.push_back({"TU_1", xexp});
    }
    const CopyPatchCheck check = CheckExecutablePatches(
        patcher, "default.xex", stock_xex, updates, nullptr);
    REQUIRE(check.checked());
    CHECK(check.title_id == kTitleId);
    CHECK(check.update == (with_update ? "TU_1" : ""));
    CHECK(check.build == (with_update ? "updated" : "stock"));

    const auto [hash, states] =
        Launch(patches.path, stock_xex,
               with_update ? std::span<const uint8_t>(xexp)
                           : std::span<const uint8_t>());
    CHECK(check.module_hash == hash);
    REQUIRE(check.patches.size() == states.size());
    for (size_t i = 0; i < states.size(); ++i) {
      CHECK(Fields(check.patches[i]) == Fields(states[i]));
    }
  }

  const CopyPatchCheck stock =
      CheckExecutablePatches(patcher, "default.xex", stock_xex, {}, nullptr);
  CHECK(StateOf(stock, "Fits")->status == PatchStatus::kApplied);
  CHECK(StateOf(stock, "Other code")->failure == PatchFailure::kExpect);
  CHECK(StateOf(stock, "Off")->status == PatchStatus::kOff);
  CHECK(StateOf(stock, "Updated only")->failure == PatchFailure::kBuild);
}

TEST_CASE("A copy that can't be read is not checked, never a crash",
          "[app][patch_check]") {
  Game game;
  TempDir patches("xenia-copy-patch-check-bad");
  WritePatches(patches.path, game.stock, *HashOf(game.updated));
  patcher::Patcher patcher(patches.path);
  const auto xex = game.stock.Build();
  const auto xexp = game.update.Build();

  auto check = [&](std::span<const uint8_t> bytes,
                   std::span<const TitleUpdateData> updates = {}) {
    return CheckExecutablePatches(patcher, "default.xex", bytes, updates,
                                  nullptr);
  };
  CHECK_FALSE(check({}).checked());
  for (size_t size : {size_t(4), size_t(0x18), size_t(0x100), size_t(0x1000),
                      xex.size() / 2, xex.size() - 1}) {
    CHECK_FALSE(check({xex.data(), size}).checked());
  }
  std::vector<uint8_t> garbage(0x40000);
  for (size_t i = 0; i < garbage.size(); ++i) {
    garbage[i] = uint8_t(i * 131 + 17);
  }
  CHECK_FALSE(check(garbage).checked());
  for (size_t i = 0; i < 0x400; i += 3) {
    auto bad = xex;
    bad[i] ^= 0xA5;
    (void)check(bad);
  }

  // An update for something else is passed over; one that fits but is broken
  // means the copy isn't checked, as its launch would fail.
  const std::vector<TitleUpdateData> garbage_update = {{"junk", garbage}};
  const CopyPatchCheck passed_over = check(xex, garbage_update);
  CHECK(passed_over.checked());
  CHECK(passed_over.update.empty());
  auto broken = xexp;
  broken.back() ^= 0xFF;
  CHECK_FALSE(
      check(xex, std::vector<TitleUpdateData>{{"TU", broken}}).checked());
  for (size_t size : {size_t(0x18), size_t(0x200), xexp.size() - 1}) {
    (void)check(xex, std::vector<TitleUpdateData>{
                         {"TU", {xexp.begin(), xexp.begin() + size}}});
  }
  for (size_t i = 0; i < 0x300; ++i) {
    auto bad = xexp;
    bad[i] ^= 0x5A;
    (void)check(xex, std::vector<TitleUpdateData>{{"TU", bad}});
  }
}

TEST_CASE("A copy whose pages don't match its headers is damaged",
          "[app][patch_check]") {
  Game game;
  TempDir patches("xenia-copy-patch-check-damaged-patches");
  WritePatches(patches.path, game.stock, *HashOf(game.updated));
  patcher::Patcher patcher(patches.path);
  auto xex = game.stock.Build();
  xex.back() ^= 0xFF;

  // As bytes, and as a folder's file, which is read once more past the file
  // cache: the same bytes, so still damaged. Its title is known.
  TempDir copy("xenia-copy-patch-check-damaged");
  WriteFile(copy.path / "default.xex", xex);
  for (const CopyPatchCheck& check :
       {CheckExecutablePatches(patcher, "default.xex", xex, {}, nullptr),
        CheckCopyPatches(patcher, copy.path, {}, nullptr)}) {
    CHECK(check.failure == app::CopyCheckFailure::kExecutableDamaged);
    CHECK(check.title_id == kTitleId);
  }
}

TEST_CASE("A copy whose default.xex is a launcher is checked by its game",
          "[app][patch_check]") {
  Game game;
  TempDir patches("xenia-copy-patch-check-launcher-patches");
  WritePatches(patches.path, game.stock, *HashOf(game.updated));
  patcher::Patcher patcher(patches.path);
  XexFixture launcher;
  launcher.title_id = game.stock.title_id;
  launcher.image[0x10200] ^= 0xFF;
  REQUIRE(HashOf(launcher) != HashOf(game.stock));

  TempDir copy("xenia-copy-patch-check-launcher");
  WriteFile(copy.path / "default.xex", launcher.Build());
  WriteFile(copy.path / "Game_Xenon.xex", game.stock.Build());
  const auto check =
      CheckCopyPatches(patcher, copy.path / "default.xex", {}, nullptr);
  INFO(app::CopyCheckFailureName(check.failure) << " " << check.module);
  REQUIRE(check.checked());
  CHECK(check.module == "Game_Xenon.xex");
  CHECK(check.build == "stock");

  // An update installed for the game, in the content folder.
  TempDir content("xenia-copy-patch-check-content");
  WriteFile(content.path / "ABCD07E6" / "000B0000" / "TU_1" / "Game_Xenon.xexp",
            game.update.Build());
  const auto updated =
      CheckCopyPatches(patcher, copy.path, content.path, nullptr);
  REQUIRE(updated.checked());
  CHECK(updated.module == "Game_Xenon.xex");
  CHECK(updated.update == "TU_1");
  CHECK(updated.build == "updated");

  CHECK(CheckCopyPatches(patcher, copy.path / "missing.iso", {}, nullptr)
            .failure == app::CopyCheckFailure::kMissing);
  WriteFile(copy.path / "junk.iso", std::vector<uint8_t>(0x10000, 0x5A));
  CHECK(
      CheckCopyPatches(patcher, copy.path / "junk.iso", {}, nullptr).failure ==
      app::CopyCheckFailure::kUnreadable);
}

TEST_CASE("A launcher can select a checked unlisted DLL by relative path",
          "[app][patch_check]") {
  TempDir patches("xenia-copy-patch-modules");
  TempDir copy("xenia-copy-module-game");
  const std::string text = R"(
title_name = "Test Game"
title_ids = ["ABCD07E6"]
[builds]
client = { hash = "1111111111111111", module = "a/bin/Client.dll" }
[symbols]
site = { pattern = "7C 08 02 A6 94 21 FF 90" }
[[patch]]
name = "Client"
is_enabled = true
builds = ["client"]
    [[patch.be32]]
    address = "site"
    expect = 0x7C0802A6
    value = 0x60000000
)";
  WriteFile(patches.path / "test.patch.toml",
            std::vector<uint8_t>(text.begin(), text.end()));
  patcher::Patcher loader(patches.path);
  XexFixture exe;
  exe.title_id = kTitleId;
  WriteFile(copy.path / "default.xex", exe.Build());
  XexFixture client = exe;
  client.module_flags |= XEX_MODULE_DLL_MODULE;
  xe::store_and_swap<uint32_t>(client.image.data() + 0x10000, 0x7C0802A6);
  xe::store_and_swap<uint32_t>(client.image.data() + 0x10004, 0x9421FF90);
  const auto bytes = client.Build();
  const auto wrong =
      CheckExecutablePatches(loader, "b/bin/Client.dll", bytes, {}, nullptr);
  REQUIRE(wrong.checked());
  CHECK(wrong.patches.empty());
  WriteFile(copy.path / "a" / "bin" / "client.dll", bytes);
  const auto inputs = app::ReadCopyCheckInputs(copy.path, {}, &loader);
  CHECK(inputs.copy.size() == 2);
  const auto check = CheckCopyPatches(loader, copy.path, {}, nullptr, &inputs);
  REQUIRE(check.checked());
  CHECK(check.module == "a/bin/Client.dll");
  CHECK(check.build.empty());
  REQUIRE(check.patches.size() == 1);
  CHECK(check.patches.front().status == PatchStatus::kApplied);
  std::filesystem::remove(copy.path / "a" / "bin" / "client.dll");
  const auto removed = app::ReadCopyCheckInputs(copy.path, {}, &loader);
  CHECK(removed.copy.size() == 1);
}
