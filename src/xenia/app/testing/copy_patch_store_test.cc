/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/app/copy_patch_store.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "third_party/catch/include/catch.hpp"
#include "third_party/fmt/include/fmt/format.h"
#include "xenia/base/memory.h"
#include "xenia/cpu/testing/xex_fixture.h"
#include "xenia/cpu/xex_module.h"
#include "xenia/patcher/patcher.h"

namespace {

using namespace xe;
using xe::app::CheckCopyThroughStore;
using xe::app::CopyCheckFailure;
using xe::app::CopyCheckKey;
using xe::app::CopyPatchCheck;
using xe::app::CopyPatchStore;
using xe::app::PatchFilesDigest;
using xe::app::ReadCopyCheckInputs;
using xe::cpu::testing::XexFixture;
using xe::cpu::testing::XexpFixture;

constexpr uint32_t kTitleId = 0xABCD07E7;
constexpr uint32_t kCode = 0x82010000;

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

void WriteText(const std::filesystem::path& path, const std::string& text) {
  WriteFile(path, {reinterpret_cast<const uint8_t*>(text.data()), text.size()});
}

uint64_t HashOf(const XexFixture& xex) {
  auto image = cpu::ReadXexHostImage(xex.Build());
  REQUIRE(image);
  const auto hash = cpu::LoadXexHostImageCode(*image);
  REQUIRE(hash);
  return *hash;
}

// A patch file that knows the stock and the updated build, with one patch on.
std::string PatchText(uint64_t stock_hash, uint64_t updated_hash,
                      std::string_view name) {
  return fmt::format(
      R"(title_name = "Test Game"
title_ids = ["ABCD07E7"]

[builds]
stock = {{ hash = "{:016X}" }}
updated = {{ hash = "{:016X}" }}

[[patch]]
name = "{}"
is_enabled = true
    [[patch.be32]]
    address = 0x{:08X}
    value = 0x60000000
)",
      stock_hash, updated_hash, name, kCode);
}

// A stock executable and an update that changes its code, as in
// copy_patch_check_test.cc.
struct Game {
  XexFixture stock;
  XexFixture updated;
  XexpFixture update;
  Game() {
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

std::string KeyOf(const std::filesystem::path& copy,
                  const std::filesystem::path& content,
                  patcher::Patcher& patcher) {
  auto inputs = ReadCopyCheckInputs(copy, content);
  inputs.patch_files = PatchFilesDigest(patcher, inputs.title_id);
  return CopyCheckKey(inputs);
}

}  // namespace

TEST_CASE("A copy's check key changes with what its check reads, and only then",
          "[app][patch_check]") {
  Game game;
  TempDir root("xenia-copy-patch-store-key");
  const auto patches = root.path / "patches";
  const auto copy = root.path / "copy";
  const auto content = root.path / "content";
  WriteText(patches / "ABCD07E7 - Test Game.patch.toml",
            PatchText(HashOf(game.stock), HashOf(game.updated), "One"));
  WriteFile(copy / "default.xex", game.stock.Build());
  std::filesystem::create_directories(content);
  patcher::Patcher patcher(patches);

  const auto inputs = ReadCopyCheckInputs(copy, content);
  CHECK(inputs.title_id == kTitleId);
  CHECK(inputs.security != 0);
  CHECK(inputs.updates.empty());
  const std::string stock_key = KeyOf(copy, content, patcher);
  CHECK(KeyOf(copy, content, patcher) == stock_key);

  // Files the check doesn't read change nothing.
  WriteText(copy / "readme.txt", "hello");
  WriteText(content / "FFFFFFFF" / "000B0000" / "TU_X" / "other.xexp", "x");
  WriteText(content / "ABCD07E7" / "00000001" / "save", "x");
  CHECK(KeyOf(copy, content, patcher) == stock_key);

  // A title update installed, then removed.
  const auto tu = content / "ABCD07E7" / "000B0000" / "TU_1";
  WriteFile(tu / "default.xexp", game.update.Build());
  const std::string update_key = KeyOf(copy, content, patcher);
  CHECK(update_key != stock_key);
  CHECK(ReadCopyCheckInputs(copy, content).updates.size() ==
        2);  // TU_1, and its file
  std::filesystem::remove_all(tu);
  CHECK(KeyOf(copy, content, patcher) == stock_key);

  // An update as a package file in the folder, not a folder.
  WriteFile(content / "ABCD07E7" / "000B0000" / "TU_2", game.update.Build());
  CHECK(KeyOf(copy, content, patcher) != stock_key);
  std::filesystem::remove(content / "ABCD07E7" / "000B0000" / "TU_2");
  CHECK(KeyOf(copy, content, patcher) == stock_key);

  // The patch file changed.
  WriteText(patches / "ABCD07E7 - Test Game.patch.toml",
            PatchText(HashOf(game.stock), HashOf(game.updated), "Two"));
  const std::string patched_key = KeyOf(copy, content, patcher);
  CHECK(patched_key != stock_key);

  // Another executable in its place, or another one beside it.
  WriteFile(copy / "default.xex", game.updated.Build());
  CHECK(KeyOf(copy, content, patcher) != patched_key);
  WriteFile(copy / "default.xex", game.stock.Build());
  const std::string restored = KeyOf(copy, content, patcher);
  WriteFile(copy / "Game_Xenon.xex", game.updated.Build());
  CHECK(KeyOf(copy, content, patcher) != restored);

  // A copy that isn't there, or can't be read, still has a key.
  const auto missing = ReadCopyCheckInputs(root.path / "missing.iso", content);
  CHECK(missing.title_id == 0);
  CHECK(missing.security == 0);
  WriteFile(root.path / "junk.iso", std::vector<uint8_t>(0x10000, 0x5A));
  CHECK(ReadCopyCheckInputs(root.path / "junk.iso", content).security == 0);
}

TEST_CASE("Kept checks are kept between launches and dropped with their copy",
          "[app][patch_check]") {
  TempDir root("xenia-copy-patch-store-file");
  const auto file = root.path / "patch_checks.json";
  CopyPatchCheck check;
  check.module = "default.xex";
  check.title_id = kTitleId;
  check.version = 0x00000001;
  check.module_hash = 0x797B4775D3BC9853ull;
  check.update = "TU_8";
  check.build = "tu8";
  patcher::PatchApplyState state;
  state.title_id = kTitleId;
  state.file = "ABCD07E7 - Test Game.patch.toml";
  state.patch_name = "Fill Screen";
  state.status = patcher::PatchStatus::kApplied;
  state.wanted = true;
  state.module_hash = check.module_hash;
  state.build = "tu8";
  check.patches.push_back(state);
  state.patch_name = "Stock only";
  state.status = patcher::PatchStatus::kNeedsUpdate;
  state.failure = patcher::PatchFailure::kBuild;
  state.reason = "for another version";
  check.patches.push_back(state);

  CopyPatchCheck missing;
  missing.failure = CopyCheckFailure::kMissing;
  {
    CopyPatchStore store(file);
    CHECK_FALSE(store.Last("/a.iso"));
    CHECK(store.Put("/a.iso", "k1", check));
    CHECK(store.Put("/b.iso", "k2", missing));
    // The same result under a new key is no change.
    CHECK_FALSE(store.Put("/a.iso", "k3", check));
    CHECK(store.IsCurrent("/a.iso", "k3"));
    CHECK_FALSE(store.IsCurrent("/a.iso", "k1"));
  }
  {
    CopyPatchStore store(file);
    const auto a = store.Last("/a.iso");
    REQUIRE(a);
    CHECK(store.IsCurrent("/a.iso", "k3"));
    CHECK(a->checked());
    CHECK(a->module_hash == check.module_hash);
    CHECK(a->update == "TU_8");
    CHECK(a->build == "tu8");
    REQUIRE(a->patches.size() == 2);
    CHECK(a->patches[0].patch_name == "Fill Screen");
    CHECK(a->patches[0].status == patcher::PatchStatus::kApplied);
    CHECK(a->patches[1].failure == patcher::PatchFailure::kBuild);
    CHECK(a->patches[1].reason == "for another version");
    const auto b = store.Last("/b.iso");
    REQUIRE(b);
    CHECK(b->failure == CopyCheckFailure::kMissing);
    store.Keep({"/a.iso"});
    CHECK_FALSE(store.Last("/b.iso"));
  }
  CHECK_FALSE(CopyPatchStore(file).Last("/b.iso"));
  CHECK(CopyPatchStore(file).Last("/a.iso"));

  // A broken file is an empty store, never a crash.
  for (const std::string text :
       {"", "{", "[]", R"({"version":1,"copies":[]})",
        R"({"version":1,"copies":{"/a.iso":{"key":1,"check":7}}})",
        R"({"version":99,"copies":{}})"}) {
    WriteText(file, text);
    CopyPatchStore store(file);
    CHECK_FALSE(store.IsCurrent("/a.iso", "k3"));
  }
}

TEST_CASE("A copy is checked again when its title update comes or goes",
          "[app][patch_check]") {
  Game game;
  TempDir root("xenia-copy-patch-store-through");
  const auto patches = root.path / "patches";
  const auto copy = root.path / "copy";
  const auto content = root.path / "content";
  WriteText(patches / "ABCD07E7 - Test Game.patch.toml",
            PatchText(HashOf(game.stock), HashOf(game.updated), "One"));
  WriteFile(copy / "default.xex", game.stock.Build());
  std::filesystem::create_directories(content);
  patcher::Patcher patcher(patches);
  CopyPatchStore store(root.path / "patch_checks.json");

  auto through = [&](bool* ran, bool* changed) {
    return CheckCopyThroughStore(store, patcher, copy, content, nullptr, ran,
                                 changed);
  };
  bool ran = false, changed = false;
  auto check = through(&ran, &changed);
  CHECK(ran);
  CHECK(changed);
  CHECK(check.build == "stock");
  check = through(&ran, &changed);
  CHECK_FALSE(ran);
  CHECK_FALSE(changed);
  CHECK(check.build == "stock");

  const auto tu = content / "ABCD07E7" / "000B0000" / "TU_1";
  WriteFile(tu / "default.xexp", game.update.Build());
  check = through(&ran, &changed);
  CHECK(ran);
  CHECK(changed);
  CHECK(check.build == "updated");
  CHECK(check.update == "TU_1");

  std::filesystem::remove_all(tu);
  check = through(&ran, &changed);
  CHECK(ran);
  CHECK(changed);
  CHECK(check.build == "stock");
  CHECK(store.Last(copy.string())->build == "stock");

  // A new patch file: checked again, with the patch's new name.
  WriteText(patches / "ABCD07E7 - Test Game.patch.toml",
            PatchText(HashOf(game.stock), HashOf(game.updated), "Two"));
  check = through(&ran, &changed);
  CHECK(ran);
  CHECK(changed);
  REQUIRE_FALSE(check.patches.empty());
  CHECK(check.patches[0].patch_name == "Two");
}

TEST_CASE("A copy that couldn't be read is read again, not kept",
          "[app][patch_check]") {
  Game game;
  TempDir root("xenia-copy-patch-store-unread");
  const auto patches = root.path / "patches";
  const auto copy = root.path / "copy";
  const auto content = root.path / "content";
  std::filesystem::create_directories(patches);
  std::filesystem::create_directories(content);
  patcher::Patcher patcher(patches);
  CopyPatchStore store(root.path / "patch_checks.json");

  bool ran = false, changed = false;
  auto check = CheckCopyThroughStore(store, patcher, copy, content, nullptr,
                                     &ran, &changed);
  CHECK(ran);
  CHECK(check.failure == xe::app::CopyCheckFailure::kMissing);
  check = CheckCopyThroughStore(store, patcher, copy, content, nullptr, &ran,
                                &changed);
  CHECK(ran);
  CHECK_FALSE(changed);

  // Readable now (a share that answers again): checked, not the old answer.
  WriteFile(copy / "default.xex", game.stock.Build());
  check = CheckCopyThroughStore(store, patcher, copy, content, nullptr, &ran,
                                &changed);
  CHECK(ran);
  CHECK(changed);
  CHECK(check.failure != xe::app::CopyCheckFailure::kMissing);
}

TEST_CASE("A copy of a title with no patch file is answered from its headers",
          "[app][patch_check]") {
  Game game;
  TempDir root("xenia-copy-patch-store-nofile");
  const auto patches = root.path / "patches";
  const auto copy = root.path / "copy";
  const auto content = root.path / "content";
  std::string other =
      PatchText(HashOf(game.stock), HashOf(game.updated), "One");
  other.replace(other.find("ABCD07E7"), 8, "ABCD0001");
  WriteText(patches / "ABCD0001 - Other Game.patch.toml", other);
  WriteFile(copy / "default.xex", game.stock.Build());
  std::filesystem::create_directories(content);
  patcher::Patcher patcher(patches);
  CopyPatchStore store(root.path / "patch_checks.json");

  bool ran = false, changed = false;
  const auto check = CheckCopyThroughStore(store, patcher, copy, content,
                                           nullptr, &ran, &changed);
  CHECK(ran);
  CHECK(check.checked());
  CHECK(check.title_id == kTitleId);
  CHECK(check.patches.empty());
  // The full check, which reads the image, gives the same patches.
  CHECK(xe::app::CheckCopyPatches(patcher, copy, content, nullptr)
            .patches.empty());
}
