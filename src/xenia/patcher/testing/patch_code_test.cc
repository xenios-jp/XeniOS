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
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "xenia/patcher/patch_code.h"
#include "xenia/patcher/patch_db.h"

#include "third_party/catch/include/catch.hpp"

namespace {

using namespace xe::patcher;

std::vector<uint8_t> Words(std::initializer_list<uint32_t> words) {
  std::vector<uint8_t> bytes;
  for (uint32_t word : words) {
    for (int shift = 24; shift >= 0; shift -= 8) {
      bytes.push_back(uint8_t(word >> shift));
    }
  }
  return bytes;
}

std::vector<uint8_t> Hex(std::string_view text) {
  std::vector<uint8_t> bytes, mask;
  REQUIRE(ParsePattern(text, bytes, mask));
  return bytes;
}

// The same object linked by ld.lld at 0x83000000 (.text, .data, .bss) with
// game_function = 0x83004000, game_value = 0x82A09234, game_small = 0x1234.
constexpr std::string_view kLinkedByLld =
    "2c03000041823ffc3c8082a06084923438a012344e8000207c0802a69421fff0"
    "900100143ca082a193c100087c7e1b783c6083008083008480a592347c84f214"
    "908300847c65221448003fb93c60830057c4177a83c100083863007c7c63202e"
    "8063000080010014382100107c0803a64e80002000003f8c1234000083000084"
    "82a0923400000000";

TEST_CASE("Patch patterns", "[patcher]") {
  std::vector<uint8_t> bytes, mask;
  REQUIRE(ParsePattern("7D 69 ?? 2E", bytes, mask));
  CHECK(bytes == std::vector<uint8_t>{0x7D, 0x69, 0x00, 0x2E});
  CHECK(mask == std::vector<uint8_t>{0xFF, 0xFF, 0x00, 0xFF});
  REQUIRE(ParsePattern("7d69??2e", bytes, mask));
  CHECK(bytes == std::vector<uint8_t>{0x7D, 0x69, 0x00, 0x2E});
  CHECK_FALSE(ParsePattern("7G", bytes, mask));
  CHECK_FALSE(ParsePattern("7D6", bytes, mask));
  // A match must have one place: fixed bytes at both ends.
  CHECK_FALSE(ParsePattern("7D 69 ??", bytes, mask));
  CHECK_FALSE(ParsePattern("?? 7D 69", bytes, mask));
  CHECK_FALSE(ParsePattern("", bytes, mask));

  const std::vector<uint8_t> image_bytes =
      Words({0x38600001, 0x4E800020, 0x38600002, 0x4E800020, 0x38600001});
  const PatchImage image{image_bytes.data(), 0x82000000,
                         uint32_t(image_bytes.size())};
  REQUIRE(ParsePattern("38 60 ?? ?? 4E 80 00 20", bytes, mask));
  CHECK(FindPattern(image, bytes, mask, 10) ==
        std::vector<uint32_t>{0x82000000, 0x82000008});
  CHECK(FindPattern(image, bytes, mask, 1) ==
        std::vector<uint32_t>{0x82000000});
  REQUIRE(ParsePattern("38 60 00 01", bytes, mask));
  CHECK(FindPattern(image, bytes, mask, 10) ==
        std::vector<uint32_t>{0x82000000, 0x82000010});
}

TEST_CASE("A pattern is found where every byte of it matches", "[patcher]") {
  // Every place a byte-by-byte comparison finds, in order, for patterns with
  // their fixed run anywhere and overlapping matches.
  std::vector<uint8_t> image_bytes(4096);
  uint32_t seed = 1;
  for (uint8_t& b : image_bytes) {
    seed = seed * 1103515245 + 12345;
    b = uint8_t((seed >> 16) % 4);
  }
  const PatchImage image{image_bytes.data(), 0x82000000,
                         uint32_t(image_bytes.size())};
  for (const char* text :
       {"01", "01 02", "01 ?? 02", "01 ?? ?? 02 03 00", "00 00 ?? 00 00 00",
        "03 ?? ?? ?? ?? 03", "02 02 02"}) {
    std::vector<uint8_t> bytes, mask;
    REQUIRE(ParsePattern(text, bytes, mask));
    std::vector<uint32_t> each;
    for (size_t at = 0; at + bytes.size() <= image_bytes.size(); ++at) {
      bool same = true;
      for (size_t i = 0; same && i < bytes.size(); ++i) {
        same = (image_bytes[at + i] & mask[i]) == bytes[i];
      }
      if (same) {
        each.push_back(0x82000000 + uint32_t(at));
      }
    }
    CHECK(FindPattern(image, bytes, mask, 1 << 20) == each);
    if (each.size() > 2) {
      CHECK(FindPattern(image, bytes, mask, 2) ==
            std::vector<uint32_t>(each.begin(), each.begin() + 2));
    }
  }
}

TEST_CASE("Patch instruction targets", "[patcher]") {
  const std::vector<uint8_t> image_bytes = Words({
      0x3D208201,  // 0x82000000 lis r9, 0x8201
      0x39290010,  // 0x82000004 addi r9, r9, 0x10
      0x80690020,  // 0x82000008 lwz r3, 0x20(r9)    -> 0x82010030
      0xC0090000,  // 0x8200000C lfs f0, 0(r9)       -> 0x82010010
      0x3D608201,  // 0x82000010 lis r11, 0x8201
      0x388BFFF0,  // 0x82000014 addi r4, r11, -0x10 -> 0x8200FFF0
      0x48000011,  // 0x82000018 bl +0x10            -> 0x82000028
      0x816B0004,  // 0x8200001C lwz r11, 4(r11): after a branch, no target
      0x4BFFFFE0,  // 0x82000020 b -0x20             -> 0x82000000
      0x3D208200,  // 0x82000024 lis r9, 0x8200
      0x7D2A4B78,  // 0x82000028 mr r10, r9 (or r10, r9, r9: writes r10)
      0x812A0000,  // 0x8200002C lwz r9, 0(r10): r10 not from a lis
  });
  const PatchImage image{image_bytes.data(), 0x82000000,
                         uint32_t(image_bytes.size())};
  CHECK(InstructionTarget(image, 0x82000008) == 0x82010030u);
  CHECK(InstructionTarget(image, 0x8200000C) == 0x82010010u);
  CHECK(InstructionTarget(image, 0x82000014) == 0x8200FFF0u);
  CHECK(InstructionTarget(image, 0x82000018) == 0x82000028u);
  CHECK(InstructionTarget(image, 0x82000020) == 0x82000000u);
  CHECK_FALSE(InstructionTarget(image, 0x8200001C));
  CHECK_FALSE(InstructionTarget(image, 0x8200002C));
  CHECK_FALSE(InstructionTarget(image, 0x82000002));
  CHECK_FALSE(InstructionTarget(image, 0x82000030));
}

TEST_CASE("Patch symbols", "[patcher]") {
  const std::vector<uint8_t> image_bytes = Words({
      0x7C0802A6,  // 0x82000000 mflr r0
      0x3D208201,  // 0x82000004 lis r9, 0x8201
      0x80690020,  // 0x82000008 lwz r3, 0x20(r9)
      0x4E800020,  // 0x8200000C blr
      0x4E800020,  // 0x82000010 blr
  });
  const PatchImage image{image_bytes.data(), 0x82000000,
                         uint32_t(image_bytes.size())};
  auto pattern = [](std::string name, std::string_view text, int64_t at = 0) {
    PatchSymbolDef def;
    def.name = std::move(name);
    REQUIRE(ParsePattern(text, def.pattern, def.mask));
    def.offset = at;
    return def;
  };
  auto ea = [&](std::string name, std::string_view text, int64_t at) {
    PatchSymbolDef def = pattern(std::move(name), text, at);
    def.ea = true;
    return def;
  };
  std::vector<PatchSymbolDef> defs = {
      ea("value", "7C 08 02 A6 3D 20 ?? ?? 80 69", 8),
      pattern("load", "7C 08 02 A6 3D 20 ?? ?? 80 69", 8),
      pattern("start", "7C 08 02 A6 3D 20 ?? ?? 80 69"),
  };
  PatchSymbols symbols;
  auto failures = ResolveSymbols(image, defs, symbols);
  CHECK(failures.empty());
  CHECK(symbols["start"] == 0x82000000u);
  CHECK(symbols["load"] == 0x82000008u);
  CHECK(symbols["value"] == 0x82010020u);

  defs = {
      pattern("missing", "12 34 56 78"),
      pattern("twice", "4E 80 00 20"),
      ea("no_ea", "7C 08 02 A6", 0),
      pattern("start", "7C 08 02 A6"),
  };
  symbols.clear();
  failures = ResolveSymbols(image, defs, symbols);
  CHECK(failures["missing"].why == "pattern matched 0 times, not 1");
  CHECK(failures["twice"].why == "pattern matched 2+ times, not 1");
  CHECK(failures["twice"].is_ambiguous);
  CHECK_FALSE(failures["missing"].is_ambiguous);
  CHECK(failures["no_ea"].why == "no lis-based load or store at 82000000");
  CHECK(failures.size() == 3);
  CHECK(symbols.count("start") == 1);

  CHECK(EvaluateAddress("start+0x10", {{"start", 0x82000000}}) == 0x82000010u);
  CHECK(EvaluateAddress(" start - 8 ", {{"start", 0x82000000}}) == 0x81FFFFF8u);
  CHECK(EvaluateAddress("0x82000000+16", {}) == 0x82000010u);
  CHECK_FALSE(EvaluateAddress("nothing+4", {}));
  CHECK_FALSE(EvaluateAddress("0-4", {}));
}

TEST_CASE("Patch branch words", "[patcher]") {
  CHECK(BranchWord(0x82000000, 0x82000010, false) == 0x48000010u);
  CHECK(BranchWord(0x82000010, 0x82000000, true) == 0x4BFFFFF1u);
  CHECK(BranchWord(0x82000000, 0x83FFFFFC, false) == 0x49FFFFFCu);
  CHECK_FALSE(BranchWord(0x82000000, 0x84000000, false));
  CHECK_FALSE(BranchWord(0x82000000, 0x82000002, false));
}

PatchFileEntry Read(std::string_view text) {
  return PatchDB(std::filesystem::path())
      .ReadPatchFromString("12345678 - Test Title.patch.toml", text);
}

TEST_CASE("Patch files with symbols", "[patcher]") {
  // No hash: a file that only finds its places by pattern needs none.
  const PatchFileEntry file = Read(
      "title_name = \"Test Title\"\n"
      "title_id = \"12345678\"\n"
      "[symbols]\n"
      "start = { pattern = \"7C 08 02 A6\", at = 4 }\n"
      "value = { pattern = \"7C 08 02 A6\", ea = true }\n"
      "next = { god = 0x82000008 }\n"
      "[[patch]]\n"
      "    name = \"Code\"\n"
      "    is_enabled = true\n"
      "    code = \"hook\"\n"
      "    [[patch.be32]]\n"
      "        address = \"start\"\n"
      "        value = 0x60000000\n"
      "    [[patch.be32]]\n"
      "        address = \"start+0x4\"\n"
      "        value = 0x48000001\n"
      "        bl = \"hook_entry\"\n"
      "[[patch]]\n"
      "    name = \"Edits, no longer read\"\n"
      "    is_enabled = true\n"
      "    edits = [ { at = \"start\", be32 = 1 } ]\n");
  REQUIRE(file.title_id == 0x12345678u);
  CHECK(file.hashes.empty());
  REQUIRE(file.symbols.size() == 3);
  REQUIRE(file.patch_info.size() == 2);

  const PatchInfoEntry& code = file.patch_info[0];
  CHECK(code.code == std::vector<std::string>{"hook"});
  REQUIRE(code.patch_data.size() == 2);
  CHECK(code.patch_data[0].symbol == "start");
  CHECK(code.patch_data[0].data.patch_data == Words({0x60000000}));
  CHECK(code.patch_data[1].symbol == "start+0x4");
  CHECK(code.patch_data[1].value_kind == PatchValueKind::kBranchLink);
  CHECK(code.patch_data[1].value_symbol == "hook_entry");

  // Edits are gone: a patch that still has them is left out.
  CHECK(file.patch_info[1].patch_data.empty());
  CHECK(file.patch_info[1].is_unreadable);
  // [code] entries are object records; old text is refused.
  CHECK(Read("title_name = \"T\"\ntitle_id = \"12345678\"\n"
             "[code]\nhook = \"TWFu\"\n")
            .title_ids.empty());

  CHECK(Read("title_name = \"T\"\ntitle_id = \"12345678\"\n"
             "[symbols]\nbad = { pattern = \"7G\" }\n")
            .title_id == uint32_t(-1));
  CHECK(Read("title_name = \"T\"\ntitle_id = \"12345678\"\n"
             "[symbols]\na = { at = 4 }\n")
            .title_id == uint32_t(-1));
  // Neither a hash nor symbols: not a patch file.
  CHECK(Read("title_name = \"T\"\ntitle_id = \"12345678\"\n").title_id ==
        uint32_t(-1));
}

TEST_CASE("Patch data at symbols", "[patcher]") {
  const PatchFileEntry file = Read(
      "title_name = \"Test Title\"\n"
      "title_id = \"12345678\"\n"
      "hash = \"0123456789ABCDEF\"\n"
      "[symbols]\n"
      "start = { pattern = \"7C 08 02 A6 3D 20\" }\n"
      "[[patch]]\n"
      "    name = \"Fill\"\n"
      "    is_enabled = false\n"
      "    aspect_auto = true\n"
      "    size_request = \"start+0x20\"\n"
      "    [[patch.f32]]\n"
      "        address = \"start+0x10\"\n"
      "        value = 1.7777778\n"
      "        aspect = \"scale\"\n"
      "        aspect_lo = 1.5\n"
      "        edram = \"extended\"\n"
      "    [[patch.be32]]\n"
      "        address = \"start-4\"\n"
      "        value = 640\n"
      "        value_medium = 480\n"
      "[[patch]]\n"
      "    name = \"Numeric\"\n"
      "    is_enabled = true\n"
      "    [[patch.be32]]\n"
      "        address = 0x82000000\n"
      "        value = 1\n");
  REQUIRE(file.patch_info.size() == 2);
  PatchInfoEntry fill = file.patch_info[0];
  const PatchInfoEntry numeric = file.patch_info[1];

  // The keys come along unchanged; the address waits for the module.
  REQUIRE(fill.patch_data.size() == 2);
  CHECK(fill.patch_data[1].symbol == "start+0x10");
  CHECK(fill.patch_data[1].address == 0);
  CHECK(fill.patch_data[1].aspect_kind == PatchAspectKind::kScale);
  CHECK(fill.patch_data[1].aspect_lo == 1.5);
  CHECK(fill.patch_data[1].edram == PatchEdram::kExtended);
  CHECK(fill.patch_data[0].symbol == "start-4");
  CHECK(fill.patch_data[0].HasSizes());
  CHECK(fill.size_request_symbol == "start+0x20");
  CHECK(HasSymbolicAddresses(fill));
  CHECK_FALSE(HasFixedAddresses(fill));

  // A numeric address is what it was.
  CHECK_FALSE(HasSymbolicAddresses(numeric));
  CHECK(HasFixedAddresses(numeric));
  CHECK(numeric.patch_data[0].address == 0x82000000u);
  CHECK(numeric.patch_data[0].symbol.empty());

  // Two builds with the place at different addresses.
  const std::vector<uint8_t> build_a =
      Words({0x60000000, 0x7C0802A6, 0x3D208201});
  const std::vector<uint8_t> build_b =
      Words({0x60000000, 0x60000000, 0x60000000, 0x7C0802A6, 0x3D208201});
  const std::vector<uint8_t> build_c = Words({0x60000000, 0x60000000});
  auto resolve = [&](const std::vector<uint8_t>& bytes, PatchInfoEntry& patch,
                     std::string* why) {
    const PatchImage image{bytes.data(), 0x82000000, uint32_t(bytes.size())};
    PatchSymbols symbols;
    ResolveSymbols(image, file.symbols, symbols);
    return ResolveDataAddresses(patch, symbols, why);
  };
  std::string why;
  PatchInfoEntry on_a = fill;
  REQUIRE(resolve(build_a, on_a, &why));
  CHECK(on_a.patch_data[1].address == 0x82000014u);
  CHECK(on_a.patch_data[0].address == 0x82000000u);
  CHECK(on_a.size_request == 0x82000024u);
  PatchInfoEntry on_b = fill;
  REQUIRE(resolve(build_b, on_b, &why));
  CHECK(on_b.patch_data[1].address == 0x8200001Cu);
  CHECK(on_b.patch_data[0].address == 0x82000008u);
  CHECK(on_b.size_request == 0x8200002Cu);
  // The keys are still there after it.
  CHECK(on_b.patch_data[1].aspect_lo == 1.5);
  CHECK(on_b.patch_data[0].medium.size() == 4);

  // A build without the place: nothing changes and it says why.
  PatchInfoEntry on_c = fill;
  CHECK_FALSE(resolve(build_c, on_c, &why));
  CHECK(why == "start+0x20");
  CHECK(on_c.patch_data[1].address == 0);
  CHECK(on_c.size_request == 1);

  // Numeric patches resolve as they were: nothing to do.
  PatchInfoEntry numeric_copy = numeric;
  CHECK(resolve(build_c, numeric_copy, &why));
  CHECK(numeric_copy.patch_data[0].address == 0x82000000u);
}

TEST_CASE("Patch data values from symbols", "[patcher]") {
  const PatchFileEntry file = Read(
      "title_name = \"Test Title\"\n"
      "title_id = \"12345678\"\n"
      "[symbols]\n"
      "start = { pattern = \"7C 08 02 A6 3D 20\" }\n"
      "cave = { pattern = \"7C 08 02 A6 3D 20\", at = 0x100 }\n"
      "data = { pattern = \"7C 08 02 A6 3D 20\", at = 0x9234 }\n"
      "[[patch]]\n"
      "    name = \"Values\"\n"
      "    is_enabled = false\n"
      "    aspect_auto = true\n"
      "    [[patch.be32]]\n"
      "        address = \"start+8\"\n"
      "        value = 0\n"
      "        b = \"cave\"\n"
      "    [[patch.be32]]\n"
      "        address = \"start+12\"\n"
      "        value = 0\n"
      "        bl = \"start-0x20\"\n"
      "    [[patch.be32]]\n"
      "        address = \"start+16\"\n"
      "        value = 0x3C600000\n"
      "        value_medium = 0x3C60AAAA\n"
      "        edram = \"extended\"\n"
      "        ha = \"data\"\n"
      "    [[patch.be32]]\n"
      "        address = \"start+20\"\n"
      "        value = 0x38630000\n"
      "        lo = \"data\"\n"
      "    [[patch.be16]]\n"
      "        address = \"start+24\"\n"
      "        value = 0\n"
      "        lo = \"data-start\"\n"
      "    [[patch.be16]]\n"
      "        address = 0x82000000\n"
      "        value = 0x1234\n"
      "        lo = \"start-data\"\n");
  REQUIRE(file.patch_info.size() == 1);
  const PatchInfoEntry& patch = file.patch_info[0];
  REQUIRE(patch.patch_data.size() == 6);
  CHECK(HasSymbolicAddresses(patch));
  // The entries are in the order of their types; they are found by what they
  // are made from.
  auto find = [](const PatchInfoEntry& from, std::string_view symbol,
                 PatchValueKind kind,
                 std::string_view at = "") -> const PatchDataEntry& {
    for (const PatchDataEntry& entry : from.patch_data) {
      if (entry.value_symbol == symbol && entry.value_kind == kind &&
          (at.empty() || entry.symbol == at)) {
        return entry;
      }
    }
    FAIL("no entry for " << symbol);
    return from.patch_data[0];
  };
  CHECK(find(patch, "start-0x20", PatchValueKind::kBranchLink).symbol ==
        "start+12");
  CHECK(find(patch, "data", PatchValueKind::kHigh).edram ==
        PatchEdram::kExtended);

  auto word = [](const PatchDataEntry& entry) {
    uint32_t value = 0;
    for (uint8_t byte : entry.data.patch_data) {
      value = value << 8 | byte;
    }
    return value;
  };
  for (uint32_t start : {0x82000004u, 0x82123450u}) {
    const std::vector<uint8_t> image_bytes =
        Words({0x60000000, 0x7C0802A6, 0x3D208201});
    // Only the symbol matters here, so the image is the pattern alone, put
    // where the build has it.
    std::vector<uint8_t> bytes(start - 0x82000000 + 8, 0);
    std::copy(image_bytes.begin() + 4, image_bytes.end(),
              bytes.begin() + (start - 0x82000000));
    const PatchImage image{bytes.data(), 0x82000000, uint32_t(bytes.size())};
    PatchSymbols symbols;
    REQUIRE(ResolveSymbols(image, file.symbols, symbols).empty());
    REQUIRE(symbols["start"] == start);
    PatchInfoEntry resolved = patch;
    std::string why;
    REQUIRE(ResolveDataAddresses(resolved, symbols, &why));
    const PatchDataEntry& branch =
        find(resolved, "cave", PatchValueKind::kBranch);
    const PatchDataEntry& branch_link =
        find(resolved, "start-0x20", PatchValueKind::kBranchLink);
    const PatchDataEntry& high = find(resolved, "data", PatchValueKind::kHigh);
    const PatchDataEntry& low = find(resolved, "data", PatchValueKind::kLow);
    const PatchDataEntry& diff =
        find(resolved, "data-start", PatchValueKind::kLow);
    const PatchDataEntry& wrapped =
        find(resolved, "start-data", PatchValueKind::kLow);
    const uint32_t data = start + 0x9234;
    CHECK(branch.address == start + 8);
    // b to cave: from start+8 to start+0x100.
    CHECK(word(branch) == (0x48000000u | (0x100 - 8)));
    // bl to start-0x20, backwards from start+12.
    CHECK(word(branch_link) ==
          (0x48000001u | ((uint32_t(-0x2C)) & 0x03FFFFFCu)));
    // The lis / addi pair rebuilds the address, whichever half the low one is.
    const uint32_t high_half = word(high) & 0xFFFF;
    const int32_t low_half = int16_t(word(low) & 0xFFFF);
    CHECK((word(high) & 0xFFFF0000u) == 0x3C600000u);
    CHECK((word(low) & 0xFFFF0000u) == 0x38630000u);
    CHECK(((high_half << 16) + uint32_t(low_half)) == data);
    // The smaller picture size's value gets the same half.
    REQUIRE(high.medium.size() == 4);
    CHECK(high.medium[0] == 0x3C);
    CHECK(high.medium[1] == 0x60);
    CHECK(high.medium[2] == uint8_t(high_half >> 8));
    CHECK(high.medium[3] == uint8_t(high_half));
    // Differences, on a 16-bit value: data - start, and start - data wrapped.
    CHECK(word(diff) == 0x9234u);
    CHECK(word(wrapped) == ((start - data) & 0xFFFFu));
    CHECK(wrapped.address == 0x82000000u);  // A numeric address stays.
    CHECK(high.edram == PatchEdram::kExtended);
  }

  // A symbol that isn't there leaves the whole patch as it was.
  PatchInfoEntry missing = patch;
  PatchSymbols few = {{"start", 0x82000004u}, {"data", 0x82009238u}};
  std::string why;
  CHECK_FALSE(ResolveDataAddresses(missing, few, &why));
  CHECK(why == "cave");
  for (size_t i = 0; i < missing.patch_data.size(); ++i) {
    CHECK(missing.patch_data[i].address == patch.patch_data[i].address);
    CHECK(missing.patch_data[i].data.patch_data ==
          patch.patch_data[i].data.patch_data);
  }

  // A branch out of reach (more than 32 MB) isn't made.
  PatchInfoEntry far = patch;
  PatchSymbols too_far = {
      {"start", 0x82000004u}, {"data", 0x82009238u}, {"cave", 0x8A000000u}};
  CHECK_FALSE(ResolveDataAddresses(far, too_far, &why));

  // b on a 16-bit value, or two of them in one entry, are not entries.
  const PatchFileEntry bad = Read(
      "title_name = \"T\"\ntitle_id = \"12345678\"\n"
      "[symbols]\nstart = { pattern = \"7C 08\" }\n"
      "[[patch]]\n    name = \"A\"\n    is_enabled = true\n"
      "    [[patch.be16]]\n        address = \"start\"\n"
      "        value = 1\n        b = \"start\"\n");
  REQUIRE(bad.patch_info.size() == 1);
  CHECK(bad.patch_info[0].patch_data.empty());
}

TEST_CASE("Patch files for another build", "[patcher]") {
  // GetTitlePatches reads the patches directory; this file goes there.
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / "xenia-patch-code-test";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  {
    std::FILE* out =
        std::fopen((dir / "ABCD1234 - Test.patch.toml").string().c_str(), "wb");
    REQUIRE(out);
    const std::string_view text =
        "title_name = \"Test\"\n"
        "title_id = \"ABCD1234\"\n"
        "hash = \"0123456789ABCDEF\"\n"
        "[symbols]\n"
        "start = { pattern = \"7C 08 02 A6\" }\n"
        "[[patch]]\n"
        "    name = \"Address\"\n"
        "    is_enabled = true\n"
        "    [[patch.be32]]\n"
        "        address = 0x82000000\n"
        "        value = 0x60000000\n"
        "[[patch]]\n"
        "    name = \"Pattern\"\n"
        "    is_enabled = true\n"
        "    [[patch.be32]]\n"
        "        address = \"start\"\n"
        "        value = 0x60000000\n"
        "[[patch]]\n"
        "    name = \"Symbol\"\n"
        "    is_enabled = true\n"
        "    [[patch.be32]]\n"
        "        address = \"start+4\"\n"
        "        value = 0x60000000\n"
        "        expect = 0x38600000\n"
        "[[patch]]\n"
        "    name = \"Checked\"\n"
        "    is_enabled = true\n"
        "    [[patch.be32]]\n"
        "        address = \"start\"\n"
        "        value = 0x60000000\n"
        "        expect = 0x7C0802A6\n"
        "[[patch]]\n"
        "    name = \"Both\"\n"
        "    is_enabled = true\n"
        "    [[patch.be32]]\n"
        "        address = \"start+4\"\n"
        "        value = 0x60000000\n"
        "    [[patch.be32]]\n"
        "        address = 0x82000000\n"
        "        value = 0x60000000\n";
    std::fwrite(text.data(), 1, text.size(), out);
    std::fclose(out);
  }
  PatchDB db(dir);
  auto names = [](const std::vector<PatchFileEntry>& files) {
    std::vector<std::string> out;
    for (const PatchFileEntry& file : files) {
      for (const PatchInfoEntry& patch : file.patch_info) {
        out.push_back(patch.patch_name);
      }
    }
    return out;
  };
  // The build the file was written for: everything.
  CHECK(names(db.GetTitlePatches(0xABCD1234, 0x0123456789ABCDEF)) ==
        std::vector<std::string>{"Address", "Pattern", "Symbol", "Checked",
                                 "Both"});
  // Another build: only what is found by pattern or symbol and says what it
  // expects at every place, so a build whose code differs is left alone.
  CHECK(names(db.GetTitlePatches(0xABCD1234, 0x1111111111111111)) ==
        std::vector<std::string>{"Symbol", "Checked"});
  CHECK(names(db.GetTitlePatches(0xABCD1234, std::nullopt)) ==
        std::vector<std::string>{"Symbol", "Checked"});
  std::filesystem::remove_all(dir);
}

}  // namespace
