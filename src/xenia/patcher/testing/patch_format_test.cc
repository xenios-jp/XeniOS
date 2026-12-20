/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "xenia/memory.h"
#include "xenia/patcher/patch_code.h"
#include "xenia/patcher/patch_db.h"
#include "xenia/patcher/patcher.h"

#include "third_party/catch/include/catch.hpp"

namespace {

using namespace xe::patcher;

constexpr std::string_view kGame = R"(
title_name = "Test Game"
title_ids = ["ABCD0001", "ABCD0002"]

[builds]
god = { hash = "0123456789ABCDEF" }
mythic = { hash = "FEDCBA9876543210" }

[symbols]
start = { pattern = "7C 08 02 A6" }
later = { pattern = "4E 80 00 20", god = 0x90010030, mythic = 0x90010040 }
gone = { pattern = "DE AD BE EF" }

[[patch]]
name = "Pair"
is_enabled = true
    [[patch.be32]]
    address = "start"
    value = 0x11111111
    [[patch.be32]]
    address = "start+0x10"
    value = 0x22222222
    expect = 0x60000000

[[patch]]
name = "Bad expect"
is_enabled = true
    [[patch.be32]]
    address = "later"
    value = 0x33333333
    [[patch.be32]]
    address = "start+4"
    value = 0x33333333
    expect = 0xFFFFFFFF

[[patch]]
name = "Off"
is_enabled = false
    [[patch.be32]]
    address = "start+0x40"
    value = 0x66666666

[[patch]]
name = "Missing"
is_enabled = true
    [[patch.be32]]
    address = "gone"
    value = 1

[[patch]]
name = "Variant"
is_enabled = true
builds = ["god"]
    [[patch.be32]]
    address = "start+0x2C"
    value = 0x77777777

[[patch]]
name = "Variant"
is_enabled = true
builds = ["mythic"]
    [[patch.be32]]
    address = "start+0x2C"
    value = 0x88888888

[[patch]]
name = "Per build"
is_enabled = true
    [[patch.be32]]
    address = "start+0x34"
    value = 0x99
    builds = ["god"]
    [[patch.be32]]
    address = "start+0x34"
    value = 0xAA
    builds = ["mythic"]

[[patch]]
name = "God only"
is_enabled = true
builds = ["god"]
    [[patch.be32]]
    address = "start+0x38"
    value = 1
)";

PatchFileEntry Read(std::string_view text) {
  return PatchDB(std::filesystem::path())
      .ReadPatchFromString("ABCD0001 - Test Game.patch.toml", text);
}

TEST_CASE("Patch reads follow a field across builds", "[patcher]") {
  auto file = Read(R"toml(
title_name = "Fields"
title_id = "ABCD0001"
hash = "0123456789ABCDEF"
[symbols]
field = { base = "load", at = 2, read = "s16" }
load = { pattern = "80 7F ?? ?? 2F 83 00 00" }
[[patch]]
name = "Use field"
[[patch.asm]]
at = "load+8"
code = "lwz r4, lo(field)(r31)"
[[patch.be32]]
address = "load+16+field"
value = "field+4"
)toml");
  REQUIRE(file.patch_info.size() == 1);
  for (int offset : {0x128, 0x134, -8}) {
    uint8_t data[] = {
        0x80, 0x7f, uint8_t(offset >> 8), uint8_t(offset), 0x2f, 0x83, 0, 0};
    PatchSymbols symbols;
    REQUIRE(
        ResolveSymbols({data, 0x82000000, sizeof(data)}, file.symbols, symbols)
            .empty());
    auto patch = file.patch_info.front();
    REQUIRE(patch.patch_data.size() == 2);
    REQUIRE(ResolveDataAddresses(patch, symbols, nullptr));
    for (const auto& e : patch.patch_data) {
      if (e.value_kind == PatchValueKind::kLow) {
        CHECK(e.data.patch_data ==
              std::vector<uint8_t>{0x80, 0x9f, data[2], data[3]});
      } else {
        CHECK(e.address == 0x82000010u + offset);
        CHECK(e.data.patch_data ==
              std::vector<uint8_t>{
                  uint8_t((offset + 4) >> 24), uint8_t((offset + 4) >> 16),
                  uint8_t((offset + 4) >> 8), uint8_t(offset + 4)});
      }
    }
  }
}

TEST_CASE("Typed reads preserve bits and fail closed", "[patcher]") {
  const std::string header = R"(
title_name = "Values"
title_id = "ABCD0001"
[builds]
stock = {hash = "0123456789ABCDEF"}
[symbols]
)";
  const uint8_t data[] = {0xff, 0x80, 0x12, 0x34, 0x56,
                          0x78, 0x90, 0xab, 0xff, 0x80};
  PatchImage image{data, 0x1000, sizeof(data)};
  PatchSymbols symbols;
  for (std::string type : {"be8", "be16", "be32", "be64", "s8", "s16", "s32",
                           "s64", "f32", "f64"}) {
    const auto write = type.starts_with("s") ? "be" + type.substr(1) : type;
    auto file = Read(header + "v = {stock = 0x1000, read = \"" + type +
                     "\"}\n[[patch]]\nname = \"Copy\"\n[[patch." + write +
                     "]]\naddress = 0x1000\nvalue = \"v\"\n");
    REQUIRE(ResolveSymbols(image, file.symbols, symbols, "stock").empty());
    REQUIRE(file.patch_info.size() == 1);
    auto& patch = file.patch_info.front();
    REQUIRE(patch.patch_data.size() == 1);
    REQUIRE(ResolveDataAddresses(patch, symbols, nullptr));
    const auto& bytes = patch.patch_data[0].data.patch_data;
    CHECK(bytes == std::vector<uint8_t>(data, data + bytes.size()));
  }
  auto file = Read(header + R"(
dup = {pattern = "FF 80"}
field = {base = "dup", read = "be16"}
over = {pattern = "90 AB", at = 1, read = "be32"}
cycle = {base = "cycle", read = "be8"}
float = {stock = 0x1000, read = "f32"}
wide = {stock = 0x1000, read = "be16"}
[[patch]]
name = "Bad"
[[patch.be8]]
address = 0x1000
value = "wide"
[[patch.f64]]
address = 0x1000
value = "float"
)");
  symbols.clear();
  auto failures = ResolveSymbols(image, file.symbols, symbols, "stock");
  CHECK(failures.at("field").is_ambiguous);
  CHECK(failures.contains("over"));
  CHECK(failures.contains("cycle"));
  CHECK_FALSE(EvaluateAddress("float", symbols));
  REQUIRE(file.patch_info.size() == 1);
  uint32_t failed = 0;
  CHECK_FALSE(ResolveDataAddresses(file.patch_info.front(), symbols, nullptr,
                                   "stock", &failed));
  CHECK(failed == 2);
  CHECK(Read(header + "bad = { stock = 1, read = \"be24\" }").title_id ==
        uint32_t(-1));
}

TEST_CASE("Optional string terminators count toward expect", "[patcher]") {
  const std::string header = R"(
title_name = "Strings"
title_id = "ABCD0001"
hash = "0123456789ABCDEF"
[[patch]]
name = "Text"
)";
  auto file = Read(header + R"(
[[patch.string]]
address = 1
value = "A"
[[patch.string]]
address = 2
value = "A"
null_terminated = true
expect = "41 00"
[[patch.string]]
address = 3
value = "A\u0000"
null_terminated = true
[[patch.string]]
address = 4
value = ""
null_terminated = true
[[patch.u16string]]
address = 5
value = "A"
null_terminated = true
expect = "?? ?? 00 00"
)");
  REQUIRE(file.patch_info.size() == 1);
  const auto& entries = file.patch_info[0].patch_data;
  REQUIRE(entries.size() == 5);
  CHECK(entries[0].data.patch_data == std::vector<uint8_t>{65});
  CHECK(entries[1].data.patch_data == std::vector<uint8_t>{65, 0});
  CHECK(entries[2].data.patch_data == entries[1].data.patch_data);
  CHECK(entries[3].data.patch_data == std::vector<uint8_t>{0});
  REQUIRE(entries[4].data.patch_data.size() == 4);
  CHECK(entries[4].data.patch_data[2] == 0);
  CHECK(entries[4].data.patch_data[3] == 0);
  for (const auto* bad : {"[[patch.string]]\nvalue = \"A\"\nexpect = \"41\"",
                          "[[patch.be8]]\nvalue = 1"}) {
    auto invalid =
        Read(header + bad + "\naddress = 1\nnull_terminated = true\n");
    REQUIRE(invalid.patch_info.size() == 1);
    CHECK(invalid.patch_info[0].is_unreadable);
  }
}

TEST_CASE("Patch files of the new format", "[patcher]") {
  const PatchFileEntry file = Read(kGame);
  REQUIRE(file.title_id == 0xABCD0001u);
  CHECK(file.title_ids == std::vector<uint32_t>{0xABCD0001u, 0xABCD0002u});
  REQUIRE(file.builds.size() == 2);
  CHECK(file.builds.at("god") == std::vector<uint64_t>{0x0123456789ABCDEFull});
  CHECK(file.BuildName(0xFEDCBA9876543210ull) == "mythic");
  CHECK(file.BuildName(1).empty());
  // The hashes of the builds are the file's hashes.
  CHECK(file.hashes.size() == 2);
  // An address for a build, and a pattern that finds it too.
  const auto later =
      std::ranges::find(file.symbols, "later", &PatchSymbolDef::name);
  REQUIRE(later != file.symbols.end());
  CHECK(later->per_build.at("god") == 0x90010030u);
  CHECK(later->per_build.at("mythic") == 0x90010040u);
  // An entry for each build.
  size_t per_build_entries = 0;
  for (const PatchInfoEntry& patch : file.patch_info) {
    if (patch.patch_name != "Per build") {
      continue;
    }
    REQUIRE(patch.patch_data.size() == 2);
    for (const PatchDataEntry& entry : patch.patch_data) {
      REQUIRE(entry.builds.size() == 1);
      ++per_build_entries;
      CHECK(entry.data.patch_data.back() ==
            (entry.builds[0] == "god" ? 0x99 : 0xAA));
    }
  }
  CHECK(per_build_entries == 2);
  // The entry keys.
  for (const PatchInfoEntry& patch : file.patch_info) {
    if (patch.patch_name == "Pair") {
      REQUIRE(patch.patch_data.size() == 2);
      CHECK(patch.patch_data[1].expect == std::vector<uint8_t>{0x60, 0, 0, 0});
    }
  }
  // A symbol with neither pattern, base nor any address is not one.
  CHECK(Read("title_name = \"T\"\ntitle_ids = [\"12345678\"]\n"
             "[symbols]\nbad = { at = 4 }\n")
            .title_id == uint32_t(-1));
  // A file needs a title id, one way or the other.
  CHECK(Read("title_name = \"T\"\nhash = \"0123456789ABCDEF\"\n").title_id ==
        uint32_t(-1));
  // A bad expect is not an entry.
  CHECK(Read("title_name = \"T\"\ntitle_id = \"12345678\"\n"
             "hash = \"0123456789ABCDEF\"\n[[patch]]\nname = \"A\"\n"
             "[[patch.be32]]\naddress = 0x82000000\nvalue = 1\nexpect = 2.5\n")
            .patch_info[0]
            .patch_data.empty());
}

TEST_CASE("Patch symbols with an address per build", "[patcher]") {
  std::vector<uint8_t> bytes(0x40, 0);
  bytes[0x10] = 0x7C;
  bytes[0x11] = 0x08;
  bytes[0x12] = 0x02;
  bytes[0x13] = 0xA6;
  bytes[0x30] = 0x4E;
  bytes[0x31] = 0x80;
  bytes[0x33] = 0x20;
  const PatchImage image{bytes.data(), 0x90010000, uint32_t(bytes.size())};
  const PatchFileEntry file = Read(kGame);
  PatchSymbols symbols;
  // The address for the build is the symbol where a pattern isn't needed to
  // find it...
  auto failures = ResolveSymbols(image, file.symbols, symbols, "god");
  CHECK(symbols["later"] == 0x90010030u);
  // ...and a pattern has to agree with it: there is none at the mythic one.
  symbols.clear();
  failures = ResolveSymbols(image, file.symbols, symbols, "mythic");
  CHECK(failures.count("later") == 1);
  CHECK(symbols.count("later") == 0);
  CHECK(symbols["start"] == 0x90010010u);
  // Without a name of a build, the pattern decides.
  symbols.clear();
  failures = ResolveSymbols(image, file.symbols, symbols);
  CHECK(failures.count("later") == 0);
  CHECK(symbols["later"] == 0x90010030u);
  // A symbol with an address only, for a build that isn't in it.
  std::vector<PatchSymbolDef> defs(1);
  defs[0].name = "only";
  defs[0].per_build["god"] = 0x90010020;
  symbols.clear();
  CHECK(ResolveSymbols(image, defs, symbols, "god").empty());
  CHECK(symbols["only"] == 0x90010020u);
  symbols.clear();
  CHECK(ResolveSymbols(image, defs, symbols, "mythic")["only"].why ==
        "no address for this build");
}

// The offline check gives what the running game's check gave.
void CheckSameStates(const std::vector<PatchApplyState>& checked,
                     const std::vector<PatchApplyState>& ran) {
  REQUIRE(checked.size() == ran.size());
  for (size_t i = 0; i < checked.size(); ++i) {
    const PatchApplyState& a = checked[i];
    const PatchApplyState& b = ran[i];
    CHECK(std::tie(a.title_id, a.file, a.patch_name, a.status, a.reason,
                   a.failure, a.wanted, a.module_hash, a.build) ==
          std::tie(b.title_id, b.file, b.patch_name, b.status, b.reason,
                   b.failure, b.wanted, b.module_hash, b.build));
  }
}

struct Run {
  std::vector<PatchApplyState> states;
  std::vector<uint32_t> words;  // The image after patching, by word.
};

// Writes the game's file into a folder, starts "Test Game" with the module
// of |hash| (the title's executable, or another of its modules) and gives what
// the patcher did.
Run Start(std::string_view text, uint64_t hash, bool title_module = true,
          std::string_view module_path = {}) {
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / "xenia-patch-format-test";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  {
    std::FILE* out = std::fopen(
        (dir / "ABCD0001 - Test Game.patch.toml").string().c_str(), "wb");
    REQUIRE(out);
    std::fwrite(text.data(), 1, text.size(), out);
    std::fclose(out);
  }
  xe::Memory memory;
  REQUIRE(memory.Initialize());
  constexpr uint32_t base = 0x90010000;
  auto* heap = memory.LookupHeap(base);
  REQUIRE(heap != nullptr);
  REQUIRE(heap->AllocFixed(
      base, 0x1000, 0x1000,
      xe::kMemoryAllocationReserve | xe::kMemoryAllocationCommit,
      xe::kMemoryProtectRead | xe::kMemoryProtectWrite));
  auto* image = memory.TranslateVirtual<uint8_t*>(base);
  std::fill(image, image + 0x1000, uint8_t(0));
  const uint32_t mflr = 0x7C0802A6, nop = 0x60000000, blr = 0x4E800020;
  const uint32_t words[][2] = {{0x10, mflr}, {0x20, nop}, {0x30, blr}};
  for (const auto& [offset, word] : words) {
    for (int i = 0; i < 4; ++i) {
      image[offset + i] = uint8_t(word >> (24 - i * 8));
    }
  }
  // The image as it loads, for the same checks on a game that isn't running.
  const std::vector<uint8_t> copy(image, image + 0x100);
  Patcher patcher(dir);
  patcher.ApplyPatchesForTitle(&memory, 0xABCD0002, hash, title_module, base,
                               0x100, module_path);
  Run run;
  run.states = patcher.PatchStates();
  auto checked = Patcher(dir).CheckPatches(0xABCD0002, hash,
                                           PatchImage{copy.data(), base, 0x100},
                                           title_module, false, module_path);
  if (title_module) {
    CheckSameStates(checked, run.states);
  } else {
    run.states = std::move(checked);
  }
  for (uint32_t offset = 0; offset < 0x100; offset += 4) {
    run.words.push_back(uint32_t(image[offset]) << 24 |
                        image[offset + 1] << 16 | image[offset + 2] << 8 |
                        image[offset + 3]);
  }
  std::filesystem::remove_all(dir);
  return run;
}

const PatchApplyState& StateOf(const Run& run, std::string_view name) {
  for (const PatchApplyState& state : run.states) {
    if (state.patch_name == name) {
      return state;
    }
  }
  FAIL("no state for " << name);
  return run.states[0];
}

TEST_CASE("Reads use the original module and keep failed patches atomic",
          "[patcher]") {
  const auto run = Start(R"(
title_name = "Test Game"
title_ids = ["ABCD0001", "ABCD0002"]
[builds]
base = {hash = "0123456789ABCDEF"}
[symbols]
start = {base = 0x90010010}
original = {pattern = "7C 08 02 A6", read = "be32"}
missing = {base = "start", at = 239, read = "be16"}
[[patch]]
name = "Replace"
is_enabled = true
[[patch.be32]]
address = "start"
value = 0x60000000
[[patch]]
name = "Copy"
is_enabled = true
[[patch.be32]]
address = "start+4"
value = "original"
[[patch.string]]
address = "start+8"
value = "ABC"
null_terminated = true
expect = "00 00 00 00"
[[patch]]
name = "Outside"
is_enabled = true
[[patch.be32]]
address = "start+12"
value = 1
[[patch.be16]]
address = "start+16"
value = "missing"
)",
                         0x0123456789ABCDEFull);
  CHECK(run.words[4] == 0x60000000u);
  CHECK(run.words[5] == 0x7C0802A6u);
  CHECK(run.words[6] == 0x41424300u);
  CHECK(run.words[7] == 0u);
  CHECK(StateOf(run, "Outside").failure == PatchFailure::kSymbol);
}

TEST_CASE("Patches apply whole or not at all, per build", "[patcher]") {
  // The god build: the file's pattern finds mflr at 0x10.
  const Run god = Start(kGame, 0x0123456789ABCDEFull);
  auto at = [&](uint32_t offset) { return god.words[offset / 4]; };
  CHECK(StateOf(god, "Pair").status == PatchStatus::kApplied);
  CHECK(StateOf(god, "Pair").build == "god");
  CHECK(at(0x10) == 0x11111111u);
  CHECK(at(0x20) == 0x22222222u);

  // One entry's expect doesn't match: the patch writes nothing at all.
  const PatchApplyState& bad = StateOf(god, "Bad expect");
  CHECK(bad.status == PatchStatus::kNeedsUpdate);
  CHECK(bad.failure == PatchFailure::kExpect);
  CHECK(bad.wanted);
  CHECK(at(0x30) == 0x4E800020u);
  CHECK(at(0x14) == 0u);

  // A required entry that can't be found.
  const PatchApplyState& missing = StateOf(god, "Missing");
  CHECK(missing.status == PatchStatus::kNeedsUpdate);
  CHECK(missing.failure == PatchFailure::kSymbol);
  CHECK_FALSE(missing.reason.empty());

  // A patch that is off writes nothing.
  CHECK(StateOf(god, "Off").status == PatchStatus::kOff);
  CHECK(at(0x50) == 0u);

  // Patches of one name for different builds are one switch, the build's.
  CHECK(std::ranges::count(god.states, "Variant",
                           &PatchApplyState::patch_name) == 1);
  CHECK(StateOf(god, "Variant").status == PatchStatus::kApplied);
  CHECK(at(0x3C) == 0x77777777u);
  CHECK(at(0x44) == 0x99u);
  CHECK(at(0x48) == 1u);

  // The mythic build has its own value and its own address of "later", which
  // isn't where the pattern is: what uses it needs an update, nothing else
  // changes.
  const Run mythic = Start(kGame, 0xFEDCBA9876543210ull);
  CHECK(mythic.words[0x3C / 4] == 0x88888888u);
  CHECK(mythic.words[0x44 / 4] == 0xAAu);
  CHECK(mythic.words[0x48 / 4] == 0u);
  CHECK(StateOf(mythic, "Bad expect").failure == PatchFailure::kSymbol);
  CHECK(StateOf(mythic, "Variant").status == PatchStatus::kApplied);
  const PatchApplyState& god_only = StateOf(mythic, "God only");
  CHECK(god_only.status == PatchStatus::kNeedsUpdate);
  CHECK(god_only.failure == PatchFailure::kBuild);

  // A module the file doesn't know: what is at fixed places can't apply, and
  // nor can a patch that doesn't say what it expects at every place ("Pair"'s
  // first entry): such a module's code may differ there.
  const Run other = Start(kGame, 0x1111111111111111ull);
  CHECK(StateOf(other, "Pair").status == PatchStatus::kNeedsUpdate);
  CHECK(other.words[0x10 / 4] == 0x7C0802A6u);
  CHECK(other.words[0x3C / 4] == 0u);
  CHECK(StateOf(other, "Variant").status == PatchStatus::kNeedsUpdate);
}

TEST_CASE("On a version the file doesn't list, the variant that fits applies",
          "[patcher]") {
  constexpr std::string_view kVariants = R"(
title_name = "Test Game"
title_ids = ["ABCD0001", "ABCD0002"]

[builds]
campaign = { hash = "0123456789ABCDEF" }
multiplayer = { hash = "FEDCBA9876543210" }
prototype = { hash = "1111111111111111" }

[symbols]
start = { pattern = "7C 08 02 A6" }
lobby = { pattern = "DE AD BE EF" }

[[patch]]
name = "Fill"
is_enabled = true
builds = ["campaign"]
    [[patch.be32]]
    address = "start+0x10"
    value = 0x11111111
    expect = 0x60000000

[[patch]]
name = "Fill"
is_enabled = true
builds = ["multiplayer"]
    [[patch.be32]]
    address = "lobby"
    value = 0x22222222
    expect = 0x60000000

[[patch]]
name = "Fill"
is_enabled = true
builds = ["prototype"]
    [[patch.be32]]
    address = 0x90010040
    value = 0x33333333

[[patch]]
name = "Neither"
is_enabled = true
builds = ["campaign"]
    [[patch.be32]]
    address = "start+0x20"
    value = 0x44444444
    expect = 0x12345678

[[patch]]
name = "Neither"
is_enabled = true
builds = ["multiplayer"]
    [[patch.be32]]
    address = "lobby"
    value = 0x55555555
    expect = 0x60000000
)";
  auto one = [](const Run& run, std::string_view name) {
    CHECK(std::ranges::count(run.states, name, &PatchApplyState::patch_name) ==
          1);
    return StateOf(run, name);
  };
  // A title update nobody listed: the campaign variant's places are found and
  // hold what it expects, the multiplayer one's aren't, the prototype's are
  // fixed. One state a name, and nothing of a variant that doesn't fit.
  const Run unlisted = Start(kVariants, 0x2222222222222222ull);
  CHECK(one(unlisted, "Fill").status == PatchStatus::kApplied);
  CHECK(unlisted.words[0x20 / 4] == 0x11111111u);
  CHECK(unlisted.words[0x40 / 4] == 0u);
  CHECK(one(unlisted, "Neither").status == PatchStatus::kNeedsUpdate);
  CHECK(unlisted.words[0x30 / 4] == 0x4E800020u);

  // A listed version is as before: its own variant, and the others are
  // silent.
  const Run campaign = Start(kVariants, 0x0123456789ABCDEFull);
  CHECK(one(campaign, "Fill").status == PatchStatus::kApplied);
  CHECK(one(campaign, "Fill").build == "campaign");
  CHECK(one(campaign, "Neither").failure == PatchFailure::kExpect);
  const Run multiplayer = Start(kVariants, 0xFEDCBA9876543210ull);
  CHECK(one(multiplayer, "Fill").failure == PatchFailure::kSymbol);
  CHECK(multiplayer.words[0x20 / 4] == 0x60000000u);
  const Run prototype = Start(kVariants, 0x1111111111111111ull);
  CHECK(one(prototype, "Fill").status == PatchStatus::kApplied);
  CHECK(prototype.words[0x40 / 4] == 0x33333333u);
  CHECK(prototype.words[0x20 / 4] == 0x60000000u);
  CHECK(one(prototype, "Neither").failure == PatchFailure::kBuild);
}

TEST_CASE("A patch with an entry that can't be read isn't applied",
          "[patcher]") {
  constexpr std::string_view kHeader = R"(
title_name = "Test Game"
title_ids = ["ABCD0001", "ABCD0002"]
[builds]
god = { hash = "0123456789ABCDEF" }
[symbols]
start = { pattern = "7C 08 02 A6" }
)";
  // The first entry is right, the one after it isn't.
  const std::string_view bad_entries[] = {
      "[[patch.f32]]\naddress = \"start+4\"\nvalue = 2.0\nexpect = 1.5\n",
      "[[patch.be32]]\naddress = \"start+4\"\n",
      "[[patch.be32]]\naddress = \"start+4\"\nvalue = \"1\"\n",
      "[[patch.be32]]\nvalue = 1\n",
      "[patch.be16]\naddress = \"start+4\"\nvalue = 1\n",
      "[[patch.edits]]\nat = \"start+4\"\n",
      "[[patch.asm]]\nat = \"start+4\"\ncode = \"nop\\nfrob\"\n",
  };
  for (const std::string_view bad : bad_entries) {
    for (const uint64_t hash : {0x0123456789ABCDEFull, 0x1111111111111111ull}) {
      INFO(bad << " on " << hash);
      const std::string text =
          std::string(kHeader) +
          "[[patch]]\nname = \"Bad\"\nis_enabled = true\n"
          "[[patch.be32]]\naddress = \"start\"\nvalue = 0x11111111\n"
          "expect = 0x7C0802A6\n" +
          std::string(bad) +
          "[[patch]]\nname = \"Good\"\nis_enabled = true\n"
          "[[patch.be32]]\naddress = \"start+0x20\"\nvalue = 0x22222222\n"
          "expect = 0x4E800020\n";
      const Run run = Start(text, hash);
      // Nothing of it is written, and the user is told.
      CHECK(run.words[0x10 / 4] == 0x7C0802A6u);
      CHECK(run.words[0x14 / 4] == 0u);
      const PatchApplyState& state = StateOf(run, "Bad");
      CHECK(state.status == PatchStatus::kNeedsUpdate);
      CHECK(state.failure == PatchFailure::kEntry);
      CHECK(state.wanted);
      CHECK_FALSE(state.reason.empty());
      // The file's others still are.
      CHECK(StateOf(run, "Good").status == PatchStatus::kApplied);
      CHECK(run.words[0x30 / 4] == 0x22222222u);
    }
  }
}

}  // namespace

TEST_CASE("A file is found by any of its title ids, whatever its name",
          "[patcher][format]") {
  namespace fs = std::filesystem;
  const fs::path dir = fs::temp_directory_path() / "xe_titleids_test";
  fs::remove_all(dir);
  fs::create_directories(dir);
  std::ofstream(dir / "ABCD0010.patch.toml") << R"(
title_name = "Two Ids"
title_ids = ["ABCD0011", "ABCD0012"]
hash = "0123456789ABCDEF"
[[patch]]
name = "P"
    [[patch.be32]]
    address = 0x82000000
    value = 1
)";
  for (uint32_t id : {0xABCD0011u, 0xABCD0012u}) {
    const auto files = EnumeratePatchesForTitle(dir, id);
    REQUIRE(files.size() == 1);
    CHECK(files[0].entry.title_name == "Two Ids");
  }
  CHECK(EnumeratePatchesForTitle(dir, 0xABCD0010u).empty());
  fs::remove_all(dir);
}

TEST_CASE("A Mac never reads Xenia Edge's patches folder",
          "[patcher][format]") {
  namespace fs = std::filesystem;
  using xe::patcher::kPatchesFolderName;
#if XE_PLATFORM_MACCATALYST
  CHECK(kPatchesFolderName == "xenios-patches");
#else
  CHECK(kPatchesFolderName == "patches");
#endif
  // Xenia Edge keeps its own patch files in <storage>/patches, which a Mac
  // shares with the app.
  const fs::path root = fs::temp_directory_path() / "xe_edge_folder_test";
  fs::remove_all(root);
  fs::create_directories(root / "patches");
  std::ofstream(root / "patches" / "ABCD0030 - Edge Game.patch.toml") << R"(
title_name = "Edge Game"
title_id = "ABCD0030"
hash = "0123456789ABCDEF"
[[patch]]
name = "Edge Squeeze"
is_enabled = true
    [[patch.be32]]
    address = 0x82000000
    value = 1
)";
  const auto files =
      EnumeratePatchesForTitle(root / kPatchesFolderName, 0xABCD0030);
  if (kPatchesFolderName == "patches") {
    CHECK(files.size() == 1);
  } else {
    CHECK(files.empty());
  }
  fs::remove_all(root);
}

TEST_CASE("A module other than the executable gets its own build's patches",
          "[patcher][format]") {
  // A game of several modules is one file, each module's patches limited to
  // its build; a DLL's build says which module it is. Its patches' symbols
  // are found in the DLL, and what they expect is checked there.
  constexpr std::string_view kModules = R"(
title_name = "Modules"
title_ids = ["ABCD0002"]

[builds]
exe = { hash = "0123456789ABCDEF" }
dll = { hash = "FEDCBA9876543210", module = "thing.dll" }

[symbols]
dll_ret = { pattern = "4E 80 00 20" }
everywhere = { pattern = "7C 08 02 A6" }

[[patch]]
name = "Exe"
is_enabled = true
builds = ["exe"]
    [[patch.be32]]
    address = 0x90010040
    value = 0x11111111

[[patch]]
name = "Exe pattern"
is_enabled = true
builds = ["exe"]
    [[patch.be32]]
    address = "everywhere+4"
    value = 0x55555555
    expect = 0

[[patch]]
name = "Dll"
is_enabled = true
builds = ["dll"]
    [[patch.be32]]
    address = "dll_ret+4"
    value = 0x22222222
    expect = 0

[[patch]]
name = "Dll bad expect"
is_enabled = true
builds = ["dll"]
    [[patch.be32]]
    address = "dll_ret+8"
    value = 0x33333333
    expect = 0x12345678

[[patch]]
name = "Dll fixed"
is_enabled = true
builds = ["dll"]
    [[patch.be32]]
    address = 0x90010044
    value = 0x44444444
)";
  const Run dll = Start(kModules, 0xFEDCBA9876543210ull, false);
  CHECK(dll.words[0x34 / 4] == 0x22222222u);
  CHECK(dll.words[0x38 / 4] == 0u);
  CHECK(dll.words[0x44 / 4] == 0x44444444u);
  CHECK(dll.words[0x40 / 4] == 0u);
  CHECK(dll.words[0x14 / 4] == 0u);
  const Run unknown = Start(kModules, 1, false, "bin/THING.dll");
  CHECK(unknown.words[0x34 / 4] == 0x22222222u);
  CHECK(unknown.words[0x38 / 4] == 0u);
  CHECK(unknown.words[0x44 / 4] == 0u);
  CHECK(unknown.words[0x14 / 4] == 0u);
  const Run exe = Start(kModules, 0x0123456789ABCDEFull);
  CHECK(exe.words[0x40 / 4] == 0x11111111u);
  CHECK(exe.words[0x14 / 4] == 0x55555555u);
  CHECK(exe.words[0x34 / 4] == 0u);
  CHECK(exe.words[0x44 / 4] == 0u);
  // The DLL's patches aren't the executable's to report.
  for (const PatchApplyState& state : exe.states) {
    CHECK(state.patch_name.rfind("Dll", 0) != 0);
  }
  // A version of the executable the file doesn't know: the DLL's fixed patch
  // isn't counted missing from it either.
  const Run other = Start(kModules, 0x1111111111111111ull);
  for (const PatchApplyState& state : other.states) {
    CHECK(state.patch_name.rfind("Dll", 0) != 0);
  }
}

TEST_CASE("Module declarations stay inside the game folder",
          "[patcher][format]") {
  const std::string prefix = R"(
title_name = "Test Game"
title_ids = ["ABCD0002"]
[builds]
client = { hash = "1111111111111111", module = ')";
  for (auto bad : {"", "/bin/a.dll", "bin/../a.dll", "a//b", "c:/a.dll", "bin/",
                   "bin/NUL.dll", R"(bin\..\a.dll)"}) {
    CHECK(Read(prefix + bad + "' }").title_ids.empty());
  }
  const auto file = Read(prefix + R"(bin\Client.dll' })");
  REQUIRE(!file.title_ids.empty());
  CHECK(file.build_modules.at("client") == "bin/Client.dll");
}

TEST_CASE("An unlisted secondary module needs a unique checked match",
          "[patcher][format]") {
  constexpr std::string_view file = R"(
title_name = "Test Game"
title_ids = ["ABCD0002"]
[builds]
title = { hash = "1111111111111111" }
a = { hash = "2222222222222222", module = "one/bin/client.dll" }
b = { hash = "3333333333333333", module = "two/bin/client.dll" }
c = { hash = "4444444444444444", module = "one/bin/client.dll" }
[symbols]
entry = { pattern = "7C 08 02 A6", a = 0x90010050 }
many = { pattern = "00 00 00 00" }
[[patch]]
name = "Switch"
builds = ["a"]
is_enabled = true
    [[patch.be32]]
    address = "entry"
    expect = 0x7C0802A6
    value = 1
[[patch]]
name = "Switch"
builds = ["b"]
is_enabled = true
    [[patch.be32]]
    address = "entry"
    expect = 0x7C0802A6
    value = 2
[[patch]]
name = "Twice"
builds = ["a"]
is_enabled = true
    [[patch.be32]]
    address = "entry+4"
    expect = 0
    value = 3
[[patch]]
name = "Twice"
builds = ["c"]
is_enabled = true
    [[patch.be32]]
    address = "entry+4"
    expect = 0
    value = 4
[[patch]]
name = "Wrong bytes"
builds = ["a"]
is_enabled = true
    [[patch.be32]]
    address = "entry+8"
    expect = 0
    value = 5
    [[patch.be32]]
    address = "entry+12"
    expect = 1
    value = 6
[[patch]]
name = "Repeated"
builds = ["a"]
is_enabled = true
    [[patch.be32]]
    address = "many"
    expect = 0
    value = 7
[[patch]]
name = "Unchecked"
builds = ["a"]
is_enabled = true
    [[patch.be32]]
    address = "entry+12"
    value = 8
[[patch]]
name = "Wrong module"
builds = ["title"]
is_enabled = true
    [[patch.be32]]
    address = "entry+16"
    expect = 0x60000000
    value = 9
[[patch]]
name = "Outside"
builds = ["a"]
is_enabled = true
    [[patch.be32]]
    address = "entry+0x100"
    expect = 0
    value = 10
[[patch]]
name = "Extended only"
builds = ["a"]
is_enabled = true
    [[patch.be32]]
    address = "entry+20"
    edram = "extended"
    expect = 0
    value = 11
[[patch]]
name = "Fixed"
builds = ["a"]
is_enabled = true
    [[patch.be32]]
    address = 0x90010028
    expect = 0
    value = 12
[[patch]]
name = "Occupied"
builds = ["a"]
is_enabled = true
size_request = "entry+16"
    [[patch.be32]]
    address = "entry+28"
    expect = 0
    value = 13
)";
  const auto one = Start(file, 5, false, R"(game:\ONE\bin\Client.dll)");
  CHECK(one.words[4] == 1);
  CHECK(one.words[5] == 0);
  CHECK(one.words[6] == 0);
  CHECK(one.words[7] == 0);
  CHECK(one.words[8] == 0x60000000);
  CHECK(one.words[9] == 0);
  CHECK(one.words[10] == 0);
  CHECK(one.words[11] == 0);
  CHECK(StateOf(one, "Extended only").status == PatchStatus::kOff);
  CHECK(StateOf(one, "Occupied").failure == PatchFailure::kExpect);
  CHECK(StateOf(one, "Switch").build.empty());
  CHECK(StateOf(one, "Twice").failure == PatchFailure::kAmbiguous);
  CHECK(StateOf(one, "Repeated").failure == PatchFailure::kAmbiguous);
  CHECK(StateOf(one, "Wrong bytes").failure == PatchFailure::kExpect);
  CHECK(StateOf(one, "Outside").failure == PatchFailure::kEntry);
  CHECK(Start(file, 5, false, "two/bin/client.dll").words[4] == 2);
  for (auto path :
       {"", "client.dll", "someone/bin/client.dll", "one/bin/other.dll"}) {
    const auto other = Start(file, 5, false, path);
    CHECK(other.states.empty());
    CHECK(other.words[4] == 0x7C0802A6);
  }
}

TEST_CASE("A file of a DLL alone leaves the executable alone",
          "[patcher][format]") {
  // The game's code is a DLL the executable loads; the file knows only it.
  constexpr std::string_view kDllOnly = R"(
title_name = "Dll Only"
title_ids = ["ABCD0002"]

[builds]
stock = { hash = "FEDCBA9876543210", module = "Main.xex" }

[[patch]]
name = "Fixed"
is_enabled = true
    [[patch.be32]]
    address = 0x90010044
    value = 0x44444444
)";
  const Run exe = Start(kDllOnly, 0x0123456789ABCDEFull);
  CHECK(exe.words[0x44 / 4] == 0u);
  CHECK(exe.states.empty());
  const Run dll = Start(kDllOnly, 0xFEDCBA9876543210ull, false);
  CHECK(dll.words[0x44 / 4] == 0x44444444u);
}

TEST_CASE("Games are one file each, and other files still load",
          "[patcher][format]") {
  namespace fs = std::filesystem;
  const fs::path dir = fs::temp_directory_path() / "xe_game_files_test";
  fs::remove_all(dir);
  fs::create_directories(dir / "old_folder");
  std::ofstream(dir / "my_game.patch.toml") << R"(
title_name = "My Game: Deluxe"
title_ids = ["ABCD0020"]
[builds]
stock = { hash = "0123456789ABCDEF" }
[[patch]]
name = "P"
replaces = ["Canary's P"]
    [[patch.be32]]
    address = 0x82000000
    value = 1
)";
  std::ofstream(dir / "ABCD0021 - Dropped.patch.toml") << R"(
title_name = "Dropped"
title_id = "ABCD0021"
hash = "0123456789ABCDEF"
[[patch]]
name = "Q"
    [[patch.be32]]
    address = 0x82000000
    value = 2
)";
  std::ofstream(dir / "notes.toml") << "title_name = \"not a patch file\"";
  // A folder is not a game any more.
  std::ofstream(dir / "old_folder" / "patch.toml") << R"(
title_name = "Old"
title_ids = ["ABCD0020"]
)";

  const auto game = EnumeratePatchesForTitle(dir, 0xABCD0020);
  REQUIRE(game.size() == 1);
  CHECK(game[0].filename == "my_game.patch.toml");
  CHECK(PatchDisplayName(game[0]) == "My Game: Deluxe");
  REQUIRE(game[0].entry.patch_info.size() == 1);

  const auto loose = EnumeratePatchesForTitle(dir, 0xABCD0021);
  REQUIRE(loose.size() == 1);
  CHECK(loose[0].filename == "ABCD0021 - Dropped.patch.toml");
  CHECK(PatchDisplayName(loose[0]) == "Dropped");
  fs::remove_all(dir);
}

TEST_CASE("A file's scene and effects are kept for the GPU", "[patcher]") {
  const PatchFileEntry file = Read(R"(
title_name = "Test Game"
title_id = "ABCD0001"
hash = "0123456789ABCDEF"
[scene]
camera = [4, 8]
near = 0.5
[[picture]]
name = "depth"
from = "depth"
[[effect]]
name = "glow"
source = "kernel void glow() {}"
[[patch]]
name = "Glow"
effect = "glow"
    [[patch.be32]]
    address = 0x82000000
    value = 1
)");
  REQUIRE(file.title_id == 0xABCD0001u);
  CHECK(file.scene_toml.find("camera") != std::string::npos);
  CHECK(file.scene_toml.find("[scene]") == std::string::npos);
  CHECK(file.effects_toml.find("[[effect]]") != std::string::npos);
  CHECK(file.effects_toml.find("[[picture]]") != std::string::npos);
  CHECK(file.effects_toml.find("kernel void glow") != std::string::npos);
  CHECK(file.effects_toml.find("[[patch]]") == std::string::npos);
  REQUIRE(file.patch_info.size() == 1);
  CHECK(file.patch_info[0].effects == std::vector<std::string>{"glow"});
  // Most files have neither.
  CHECK(Read(kGame).scene_toml.empty());
  CHECK(Read(kGame).effects_toml.empty());
}

TEST_CASE("Copies a 2.3.5 build saved are left alone, not read",
          "[patcher][format]") {
  namespace fs = std::filesystem;
  // 2.3.5 (Edge's scheme) saved a copy of the game's file when a patch was
  // switched, as "<title id> - <title>.patch.toml". 2.4 carries its own file
  // for the game: the copy is not read (no patch twice, nothing old in use)
  // and stays where it is; the user's switches start from the defaults.
  const auto halo3 = EnumeratePatchesForTitle({}, 0x4D5307E6);
  REQUIRE(halo3.size() == 1);
  const fs::path dir = fs::temp_directory_path() / "xe_old_copy_test";
  fs::remove_all(dir);
  fs::create_directories(dir);
  const fs::path old = dir / "4D5307E6 - Halo 3.patch.toml";
  std::ofstream(old) << "title_name = \"Halo 3\"\ntitle_id = \"4D5307E6\"\n"
                        "hash = \"0123456789ABCDEF\"\n\n[[patch]]\n"
                        "name = \"No motion blur\"\nis_enabled = true\n"
                        "    [[patch.be32]]\n    address = 0x82000000\n"
                        "    value = 1\n";
  const auto files = EnumeratePatchesForTitle(dir, 0x4D5307E6);
  CHECK(fs::exists(old));
  fs::remove_all(dir);
  REQUIRE(files.size() == 1);
  CHECK(files[0].toml_content == halo3[0].toml_content);
  CHECK_FALSE(files[0].in_folder);
}

TEST_CASE("Asking for a version's support fills in the issue, nothing else",
          "[patcher][format]") {
  const std::string url = VersionSupportURL(
      "Halo 3", 0x4D5307E6, 0x0123456789ABCDEFull, "", {"Fill Screen", "A&B"});
  CHECK(
      url.starts_with("https://github.com/xenios-jp/game-patches/issues/new?"
                      "template=version_support.yml&title="));
  CHECK(url.find("&title_name=Halo%203&") != std::string::npos);
  CHECK(url.find("&title_id=4D5307E6&") != std::string::npos);
  CHECK(url.find("&module_hash=0123456789ABCDEF&") != std::string::npos);
  CHECK(url.find("&build=unknown&") != std::string::npos);
  CHECK(url.find("&patches=-%20Fill%20Screen%0A-%20A%26B%0A&") !=
        std::string::npos);
  CHECK(url.find(' ') == std::string::npos);
  CHECK(VersionSupportURL("G", 1, 2, "tu3", {}).find("&build=tu3&") !=
        std::string::npos);
}

TEST_CASE("A game's Picture setting owns its size, EDRAM and MetalFX",
          "[patcher]") {
  const PatchFileEntry file = Read(R"(
title_name = "T"
title_id = "ABCD0001"
hash = "0123456789ABCDEF"
[picture_setting]
screen = "Fill Screen"
levels = ["high"]
edram = ["high", "original"]
metalfx = true
[[patch]]
name = "Fill Screen"
    [[patch.be32]]
    address = 0x82000000
    value = 1
)");
  REQUIRE(file.picture);
  // Original is always a level, and never needs the 40 MB EDRAM.
  CHECK(file.picture->levels == 0b101);
  CHECK(file.picture->edram == 0b001);
  // Medium, which the file doesn't have, draws at High.
  CHECK(file.picture->Effective(PatchPictureSize::kMedium) ==
        PatchPictureSize::kHigh);
  CHECK(file.patch_info[0].extended_edram);
  CHECK(file.patch_info[0].metalfx);
  CHECK_FALSE(Read(kGame).picture);
}
