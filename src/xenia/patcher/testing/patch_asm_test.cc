/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <algorithm>
#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <vector>

#include "third_party/fmt/include/fmt/format.h"
#include "xenia/base/memory.h"
#include "xenia/memory.h"
#include "xenia/patcher/patch_asm.h"
#include "xenia/patcher/patch_code.h"
#include "xenia/patcher/patch_db.h"
#include "xenia/patcher/patcher.h"

#include "third_party/catch/include/catch.hpp"

namespace {

using namespace xe::patcher;

const std::filesystem::path kGamePatches = XE_GAME_PATCHES_DIR;

std::vector<std::string> Lines(const std::filesystem::path& path) {
  std::ifstream in(path);
  std::vector<std::string> out;
  for (std::string line; std::getline(in, line);) {
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    if (!line.empty() && !line.starts_with('#')) {
      out.push_back(line);
    }
  }
  return out;
}

std::vector<AsmWord> Assemble(std::string_view text, const AsmPlace& at = {}) {
  std::string error;
  auto words = AssembleBlock(text, at, &error);
  INFO(text << ": " << error);
  REQUIRE(words);
  return *words;
}

std::string Error(std::string_view text, const AsmPlace& at = {}) {
  std::string error;
  CHECK_FALSE(AssembleBlock(text, at, &error));
  return error;
}

TEST_CASE("The assembler gives every word of the shared vectors",
          "[patcher][asm]") {
  // xenios/ppc_vectors.txt: one example of every spelling the repository's
  // assembler knows, and every instruction the patches write.
  const auto vectors = Lines(kGamePatches / "xenios" / "ppc_vectors.txt");
  REQUIRE(vectors.size() > 1000);
  size_t bad = 0;
  for (const std::string& line : vectors) {
    const size_t space = line.find(' ');
    const uint32_t word =
        uint32_t(std::stoul(line.substr(0, space), nullptr, 16));
    const std::string text = line.substr(line.find_first_not_of(' ', space));
    std::string error;
    auto words = AssembleBlock(text, {}, &error);
    if (!words || words->size() != 1 || (*words)[0].word != word ||
        (*words)[0].kind != PatchValueKind::kNone) {
      if (++bad <= 20) {
        UNSCOPED_INFO(line << ": "
                           << (words && words->size() == 1
                                   ? fmt::format("{:08X}", (*words)[0].word)
                                   : error));
      }
    }
  }
  CHECK(bad == 0);
}

TEST_CASE("The assembler reads every case of the shared tests",
          "[patcher][asm]") {
  // xenios/asm_tests.txt: "at | code | words" or "at | code | error", run by
  // the repository's assembler too; its one-instruction cases at 0 are
  // checked against llvm-mc there.
  const auto cases = Lines(kGamePatches / "xenios" / "asm_tests.txt");
  REQUIRE(cases.size() > 100);
  size_t bad = 0;
  for (const std::string& line : cases) {
    const size_t bar1 = line.find(" | "), bar2 = line.rfind(" | ");
    REQUIRE(bar1 != bar2);
    const std::string at_text = line.substr(0, bar1);
    std::string code = line.substr(bar1 + 3, bar2 - bar1 - 3);
    const std::string want = line.substr(bar2 + 3);
    for (size_t i; (i = code.find(" ; ")) != std::string::npos;) {
      code.replace(i, 3, "\n");
    }
    std::string got = "error", error;
    const auto at = AsmPlace::Parse(at_text);
    if (at) {
      if (auto words = AssembleBlock(code, *at, &error)) {
        got.clear();
        for (const AsmWord& w : *words) {
          got += fmt::format("{}{:08X}", got.empty() ? "" : ", ", w.word);
          if (w.kind != PatchValueKind::kNone) {
            got += fmt::format(" {}={}",
                               w.kind == PatchValueKind::kBranch       ? "b"
                               : w.kind == PatchValueKind::kBranchLink ? "bl"
                               : w.kind == PatchValueKind::kHigh       ? "ha"
                                                                       : "lo",
                               w.target);
          }
        }
      }
    }
    if (got != want && ++bad <= 20) {
      UNSCOPED_INFO(line << ": " << got << " " << error);
    }
  }
  CHECK(bad == 0);
}

TEST_CASE("Assembly blocks: labels, symbols, halves and data",
          "[patcher][asm]") {
  const AsmPlace cave{"cave", 0x770};
  const auto words = Assemble(R"(
          lis     r11, ha(cave+0x7b0)       # a comment
          lwz     r10, lo(cave+0x7b0)(r11)
          cmpwi   r10, 0
          beq     done
          b       fill_82147490+0x4
  done:   blr
          bl      0x82000000
          .long   0x3F800000, -1
          .float  1.0
          addi    r3, r3, lo(table-cave)
  )",
                              cave);
  REQUIRE(words.size() == 11);
  CHECK(words[0].word == 0x3D600000u);
  CHECK(words[0].kind == PatchValueKind::kHigh);
  CHECK(words[0].target == "cave+0x7b0");
  CHECK(words[1].word == 0x814B0000u);
  CHECK(words[1].kind == PatchValueKind::kLow);
  CHECK(words[2].word == 0x2C0A0000u);
  CHECK(words[3].word == 0x41820008u);  // To done, two words on.
  CHECK(words[4].word == 0x48000000u);
  CHECK(words[4].kind == PatchValueKind::kBranch);
  CHECK(words[4].target == "fill_82147490+0x4");
  CHECK(words[5].word == 0x4E800020u);
  CHECK(words[6].kind == PatchValueKind::kBranchLink);
  CHECK(words[6].target == "0x82000000");
  CHECK(words[7].word == 0x3F800000u);
  CHECK(words[8].word == 0xFFFFFFFFu);
  CHECK(words[9].word == 0x3F800000u);
  CHECK(words[10].kind == PatchValueKind::kLow);
  CHECK(words[10].target == "table-cave");

  // Between plain addresses, a branch is worked out at once.
  const auto plain = Assemble("b 0x82000100\nbl 0x82000000", {{}, 0x82000000});
  CHECK(plain[0].word == 0x48000100u);
  CHECK(plain[1].word == 0x4BFFFFFDu);

  CHECK(AsmPlace::Parse("name+0x10-4")->offset == 12);
  CHECK(AsmPlace::Parse("0x82000000")->Text() == "0x82000000");
  CHECK(AsmPlace{"a", -8}.Text() == "a-0x8");
  CHECK_FALSE(AsmPlace::Parse("a+0X10"));
  CHECK_FALSE(AsmPlace::Parse("a+"));
}

TEST_CASE("A line the assembler can't read is named", "[patcher][asm]") {
  CHECK(Error("nop\n  frob r1\n") ==
        "line 2: frob r1: unknown instruction frob");
  CHECK(Error("li r3, 0x10000") ==
        "line 1: li r3, 0x10000: immediate 65536 out of range");
  CHECK(Error("addi r3, r33, 1").starts_with("line 1: addi r3, r33, 1: "));
  CHECK(Error("beq other", {"cave", 0}) ==
        "line 1: beq other: a conditional branch can only go to its own "
        "block's base: other");
  CHECK(Error("x: nop\nx: nop") == "line 2: label x twice");
  CHECK(Error("ld r3, 6(r4)").ends_with("offset not a multiple of 4"));
  CHECK(Error("b 0x84000000", {{}, 0x82000000})
            .ends_with("branch out of reach: 0x84000000"));
}

toml::table Patch(std::string_view text) { return toml::parse(text); }

TEST_CASE("Assembly blocks are the be32 entries they stand for",
          "[patcher][asm]") {
  toml::table patch = Patch(R"(
name = "P"
builds = ["god"]
[[asm]]
at = "start"
expect = "7C 08 ?? A6  60 00 00 00"
edram = "extended"
code = '''
    nop
    bl hook_entry
'''
[[asm]]
at = 0x82000000
expect = "mflr r12"
code = "li r3, 0"
[[asm]]
at = "start+0x20"
expect = "zeros"
code = "blr"
)");
  std::string error;
  REQUIRE(ExpandAsmBlocks(patch, &error));
  CHECK_FALSE(patch.contains("asm"));
  const toml::array& be32 = *patch["be32"].as_array();
  REQUIRE(be32.size() == 4);
  auto field = [&](size_t i, const char* key) {
    return (*be32[i].as_table())[key];
  };
  CHECK(field(0, "address").value<std::string>() == "start");
  CHECK(field(0, "value").value<int64_t>() == 0x60000000);
  CHECK(field(0, "expect").value<std::string>() == "7C 08 ?? A6");
  CHECK(field(0, "edram").value<std::string>() == "extended");
  CHECK(field(1, "address").value<std::string>() == "start+0x4");
  CHECK(field(1, "bl").value<std::string>() == "hook_entry");
  CHECK(field(1, "expect").value<int64_t>() == 0x60000000);
  CHECK(field(2, "address").value<int64_t>() == 0x82000000);
  CHECK(field(2, "expect").value<int64_t>() == 0x7D8802A6);
  CHECK(field(3, "expect").value<int64_t>() == 0);

  for (const auto& [text, why] :
       {std::pair{"at = \"s\"\nexpect = \"zeros\"\ncode = \"nop\\nfrob\"",
                  "block at s: line 2: frob: unknown instruction frob"},
        std::pair{"at = \"s\"\nexpect = 1\ncode = \"nop\\nnop\"",
                  "block at s: a number as expect is for a block of one word"},
        std::pair{"at = \"s\"\nexpect = \"4? 00 00 00\"\ncode = \"nop\"",
                  "block at s: expect: ?? stands for a whole byte"},
        std::pair{"at = \"s\"\nexpect = \"nop\"\ncode = \"nop\\nnop\"",
                  "block at s: expect has 1 word(s) for a block of 2"},
        std::pair{"code = \"nop\"", "block at ?: it has no at"}}) {
    toml::table bad = Patch(std::string("[[asm]]\n") + text);
    CHECK_FALSE(ExpandAsmBlocks(bad, &error));
    CHECK(error == why);
    CHECK(bad.contains("asm"));
  }
}

// Each word the repository's tools compute for the asm blocks of the patch
// files the app carries (xenios/asm_manifest.txt, made by asm.py manifest),
// against what the app makes of the same files.
TEST_CASE("Every bundled patch file assembles as the repository's tools do",
          "[patcher][asm]") {
  const std::filesystem::path patches = kGamePatches / "patches";
  std::vector<std::string> names;
  for (const auto& item :
       std::filesystem::recursive_directory_iterator(patches)) {
    const std::string name =
        std::filesystem::relative(item.path(), patches).generic_string();
    if (item.is_regular_file() && name.ends_with(".patch.toml")) {
      names.push_back(name);
    }
  }
  std::ranges::sort(names);
  REQUIRE(names.size() > 100);
  std::vector<std::string> ours;
  for (const std::string& name : names) {
    toml::table file;
    try {
      file = toml::parse_file((patches / name).string());
    } catch (const toml::parse_error& e) {
      FAIL(name << ": " << e.description());
    }
    const toml::array* list = file["patch"].as_array();
    for (size_t p = 0; list && p < list->size(); ++p) {
      toml::table patch = *(*list)[p].as_table();
      const size_t before =
          patch["be32"].as_array() ? patch["be32"].as_array()->size() : 0;
      std::string error;
      INFO(name << " " << patch["name"].value_or(std::string()));
      REQUIRE(ExpandAsmBlocks(patch, &error));
      const toml::array* be32 = patch["be32"].as_array();
      for (size_t i = before; be32 && i < be32->size(); ++i) {
        const toml::table& entry = *(*be32)[i].as_table();
        std::string address = entry["address"].value_or(std::string());
        if (auto number = entry["address"].value<int64_t>()) {
          address = fmt::format("0x{:08X}", uint32_t(*number));
        }
        std::string target = "-";
        for (const char* key : {"b", "bl", "ha", "lo"}) {
          if (auto text = entry[key].value<std::string>()) {
            target = fmt::format("{} {}", key, *text);
          }
        }
        std::string expect = "-";
        if (auto number = entry["expect"].value<int64_t>()) {
          expect = fmt::format("{:08X}", uint32_t(*number));
        } else if (auto text = entry["expect"].value<std::string>()) {
          expect = *text;
          std::erase(expect, ' ');
        }
        ours.push_back(fmt::format(
            "{}\t{}\t{}\t{:08X}\t{}\t{}", name,
            patch["name"].value_or(std::string()), address,
            uint32_t(entry["value"].value_or(int64_t(0))), target, expect));
      }
    }
  }
  const auto theirs = Lines(kGamePatches / "xenios" / "asm_manifest.txt");
  REQUIRE(theirs.size() > 100);
  CHECK(ours.size() == theirs.size());
  for (size_t i = 0; i < std::min(ours.size(), theirs.size()); ++i) {
    if (ours[i] != theirs[i]) {
      FAIL_CHECK("line " << i << ": app " << ours[i] << "\ntools "
                         << theirs[i]);
      break;
    }
  }
}

// What the patcher does with a file in a folder, its game folder beside it,
// on a module with a few known words.
struct Game {
  std::vector<PatchApplyState> states;
  std::vector<uint32_t> words;  // The image after patching, by word.
  std::vector<uint32_t> code;   // The code memory, by word.
  int options_sent = 0;         // SetOptions calls.
};

class CodeDelegate : public Patcher::Delegate {
 public:
  bool SetUpExtendedEdram(bool) override { return false; }
  void SetScene(std::string_view) override {}
  void SetHud(const PatchHud&) override {}
  void SetEffects(std::string_view, const std::vector<std::string>&) override {}
  void SetOptions(const Patcher::TitleOptions&) override { ++options_sent; }
  void OnFillAspect(double) override {}
  void OnPictureSizeRequest() override {}
  uint32_t AllocateCode(uint32_t near, uint32_t size,
                        const std::string&) override {
    return near == kCode && size <= 0x1000 ? kCode : 0;
  }
  static constexpr uint32_t kCode = 0x90011000;
  int options_sent = 0;
};

// hook_entry: li r3, 7; blr. A relocatable object as the repository's tools
// build one (clang -target powerpc-unknown-linux-gnu, llvm-strip).
constexpr std::string_view kHookObject =
    "f0VMRgECAQAAAAAAAAAAAAABABQAAAABAAAAAAAAAAAAAACAAAAAAAA0AAAAAAAoAAQAAThg"
    "AAdOgAAgAAAAAAAAAAAAAAAAAAAAAAAAAAEAAAAAAAAAABAAAAIAaG9va19lbnRyeQAudGV4"
    "dAAuc3RydGFiAC5zeW10YWIAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"
    "AAAAAAAAAAAAEgAAAAMAAAAAAAAAAAAAAFwAAAAiAAAAAAAAAAAAAAABAAAAAAAAAAwAAAAB"
    "AAAABgAAAAAAAAA0AAAACAAAAAAAAAAAAAAABAAAAAAAAAAaAAAAAgAAAAAAAAAAAAAAPAAA"
    "ACAAAAABAAAAAQAAAAQAAAAQ";

std::string HexSha256(std::span<const uint8_t> data) {
  std::string out;
  for (uint8_t byte : Sha256(data)) {
    out += fmt::format("{:02x}", byte);
  }
  return out;
}

// |aspect|: the screen's ratio, for screen-fill patches. |dll|: a module of
// the title's other than its executable loads after it.
Game Run(std::string_view text, const std::vector<uint8_t>& object = {},
         double aspect = 0.0, bool dll = false) {
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / "xenia-patch-asm-test";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir / "test_game");
  std::ofstream(dir / "test_game.patch.toml", std::ios::binary) << text;
  if (!object.empty()) {
    std::ofstream(dir / "test_game" / "hook.o", std::ios::binary)
        .write(reinterpret_cast<const char*>(object.data()),
               std::streamsize(object.size()));
  }
  xe::Memory memory;
  REQUIRE(memory.Initialize());
  constexpr uint32_t base = 0x90010000;
  auto* heap = memory.LookupHeap(base);
  REQUIRE(heap->AllocFixed(
      base, 0x2000, 0x1000,
      xe::kMemoryAllocationReserve | xe::kMemoryAllocationCommit,
      xe::kMemoryProtectRead | xe::kMemoryProtectWrite));
  auto* image = memory.TranslateVirtual<uint8_t*>(base);
  std::fill(image, image + 0x2000, uint8_t(0));
  const uint32_t words[][2] = {
      {0x10, 0x7C0802A6}, {0x14, 0x9421FFF0}, {0x18, 0x4E800020}};
  for (const auto& [offset, word] : words) {
    xe::store_and_swap<uint32_t>(image + offset, word);
  }
  CodeDelegate delegate;
  Patcher patcher(dir);
  patcher.SetDelegate(&delegate);
  if (aspect > 0.0) {
    patcher.SetDisplayAspect(aspect);
  }
  patcher.ApplyPatchesForTitle(&memory, 0xABCD0001, 0x0123456789ABCDEFull, true,
                               base, 0x1000);
  if (dll) {
    patcher.ApplyPatchesForTitle(&memory, 0xABCD0001, 0x1111222233334444ull,
                                 false, base + 0x1000, 0x1000);
  }
  Game game;
  game.states = patcher.PatchStates();
  game.options_sent = delegate.options_sent;
  for (uint32_t offset = 0; offset < 0x2000; offset += 4) {
    (offset < 0x1000 ? game.words : game.code)
        .push_back(xe::load_and_swap<uint32_t>(image + offset));
  }
  std::filesystem::remove_all(dir);
  return game;
}

const PatchApplyState& StateOf(const Game& game, std::string_view name) {
  for (const PatchApplyState& state : game.states) {
    if (state.patch_name == name) {
      return state;
    }
  }
  FAIL("no state for " << name);
  return game.states[0];
}

constexpr std::string_view kHeader = R"(
title_name = "Test Game"
title_id = "ABCD0001"
[builds]
god = { hash = "0123456789ABCDEF" }
[symbols]
start = { pattern = "7C 08 02 A6 94 21" }
)";

TEST_CASE("Assembly, masked expects and hashes apply in the game",
          "[patcher][asm]") {
  const std::array<uint8_t, 12> original = {0x7C, 0x08, 0x02, 0xA6, 0x94, 0x21,
                                            0xFF, 0xF0, 0x4E, 0x80, 0x00, 0x20};
  const std::string text =
      std::string(kHeader) + fmt::format(R"(
[[patch]]
name = "Masked"
is_enabled = true
    [[patch.asm]]
    at = "start"
    expect = "7C 08 ?? ??"
    code = "nop"
[[patch]]
name = "Masked wrong"
is_enabled = true
    [[patch.asm]]
    at = "start+4"
    expect = "?? 22 ?? ??"
    code = "nop"
[[patch]]
name = "Hashed"
is_enabled = true
    [[patch.expect_hash]]
    at = "start+4"
    size = 8
    sha256 = ["{1}", "{0}"]
    [[patch.asm]]
    at = "start+4"
    code = '''
        li r3, 1
        blr
    '''
[[patch]]
name = "Hashed wrong"
is_enabled = true
    [[patch.expect_hash]]
    at = "start"
    size = 8
    sha256 = "{0}"
    [[patch.be32]]
    address = "start+0x100"
    value = 1
[[patch]]
name = "Bad line"
is_enabled = true
    [[patch.asm]]
    at = "start+0x200"
    code = "nop\nnot an instruction"
[[patch]]
name = "Old edits"
is_enabled = true
edits = [ {{ at = "start+0x300", be32 = 1 }} ]
)",
                                         HexSha256({original.data() + 4, 8}),
                                         std::string(64, 'a'));
  const Game game = Run(text);
  auto at = [&](uint32_t offset) { return game.words[offset / 4]; };
  CHECK(StateOf(game, "Masked").status == PatchStatus::kApplied);
  CHECK(at(0x10) == 0x60000000u);
  CHECK(StateOf(game, "Masked wrong").failure == PatchFailure::kExpect);
  CHECK(StateOf(game, "Hashed").status == PatchStatus::kApplied);
  CHECK(at(0x14) == 0x38600001u);
  CHECK(at(0x18) == 0x4E800020u);
  CHECK(StateOf(game, "Hashed wrong").failure == PatchFailure::kExpect);
  CHECK(at(0x110) == 0u);
  CHECK(StateOf(game, "Bad line").failure == PatchFailure::kEntry);
  CHECK(at(0x210) == 0u);
  CHECK(StateOf(game, "Old edits").failure == PatchFailure::kEntry);
  CHECK(at(0x310) == 0u);

  // An expect_hash over a cave checks every entry in it.
  const PatchFileEntry file =
      PatchDB({}).ReadPatchFromString("test_game.patch.toml", text);
  REQUIRE(file.patch_info.size() == 6);
  CHECK(ChecksEveryPlace(file.patch_info[0]));
  CHECK(ChecksEveryPlace(file.patch_info[2]));
  CHECK_FALSE(ChecksEveryPlace(file.patch_info[3]));
}

TEST_CASE("Code beside the patch file links, and blocks branch into it",
          "[patcher][asm]") {
  const auto object = DecodeBase64(kHookObject);
  REQUIRE(object);
  const std::string record = fmt::format(
      "[code]\nhook = {{ object = \"hook.o\", sha256 = \"{}\", "
      "sources = [\"hook.S\"], sources_sha256 = \"{}\" }}\n",
      HexSha256(*object), std::string(64, '0'));
  const std::string patch = R"(
[[patch]]
name = "Hook"
is_enabled = true
code = "hook"
    [[patch.asm]]
    at = "start"
    expect = "mflr r0"
    code = "bl hook_entry"
    [[patch.asm]]
    at = "start+8"
    expect = "blr"
    code = '''
        lis r4, ha(hook_entry)
    '''
)";
  const Game game = Run(std::string(kHeader) + record + patch, *object);
  CHECK(StateOf(game, "Hook").status == PatchStatus::kApplied);
  CHECK(game.code[0] == 0x38600007u);
  CHECK(game.code[1] == 0x4E800020u);
  // bl from 0x90010010 to 0x90011000; lis r4 of its high half.
  CHECK(game.words[0x10 / 4] == 0x48000FF1u);
  CHECK(game.words[0x18 / 4] == 0x3C809001u);

  // An object whose sha256 isn't the record's isn't linked.
  std::vector<uint8_t> other = *object;
  other.back() ^= 1;
  const Game wrong = Run(std::string(kHeader) + record + patch, other);
  CHECK(StateOf(wrong, "Hook").status == PatchStatus::kNeedsUpdate);
  CHECK(wrong.words[0x10 / 4] == 0x7C0802A6u);
  CHECK(wrong.code[0] == 0u);
}

TEST_CASE("A screen-fill patch links its code", "[patcher][asm]") {
  // Off as a switch, on by itself: its code is linked like an enabled
  // patch's, so the fill writes can branch into it.
  auto object = DecodeBase64(kHookObject);
  REQUIRE(object);
  const std::string text =
      std::string(kHeader) + fmt::format(R"(
[code]
hook = {{ object = "hook.o", sha256 = "{}" }}
[[patch]]
name = "Fill Screen"
is_enabled = false
aspect_auto = true
code = "hook"
    [[patch.asm]]
    at = "start"
    expect = "mflr r0"
    code = "bl hook_entry"
)",
                                         HexSha256(*object));
  const Game game = Run(text, *object, 2.0);
  CHECK(game.code[0] == 0x38600007u);
  CHECK(game.code[1] == 0x4E800020u);
  CHECK(game.words[0x10 / 4] == 0x48000FF1u);
}

TEST_CASE("Code may not define a symbol of the file", "[patcher][asm]") {
  auto object = DecodeBase64(kHookObject);
  REQUIRE(object);
  // hook_entry is the object's; a [symbols] entry of that name would move
  // the writes checked at the game's address into the code.
  const std::string text = std::string(kHeader) +
                           "hook_entry = { base = \"start\" }\n" +
                           fmt::format(R"(
[code]
hook = {{ object = "hook.o", sha256 = "{}" }}
[[patch]]
name = "Hook"
is_enabled = true
code = "hook"
    [[patch.asm]]
    at = "start"
    expect = "mflr r0"
    code = "bl hook_entry"
)",
                                       HexSha256(*object));
  const Game game = Run(text, *object);
  CHECK(StateOf(game, "Hook").status == PatchStatus::kNeedsUpdate);
  CHECK(game.words[0x10 / 4] == 0x7C0802A6u);
  CHECK(game.code[0] == 0u);
}

TEST_CASE("Object and folder names stay in the patches folder",
          "[patcher][asm]") {
  auto object = DecodeBase64(kHookObject);
  REQUIRE(object);
  // The object is where a bad name would lead: beside the patch file, and in
  // the folder above the patches.
  const std::filesystem::path top =
      std::filesystem::temp_directory_path() / "xenia-patch-asm-names";
  const std::filesystem::path dir = top / "patches";
  std::filesystem::remove_all(top);
  std::filesystem::create_directories(dir / "test_game");
  for (const auto& path :
       {top / "hook.o", dir / "hook.o", dir / "test_game" / "hook.o"}) {
    std::ofstream(path, std::ios::binary)
        .write(reinterpret_cast<const char*>(object->data()),
               std::streamsize(object->size()));
  }
  auto linked = [&](std::string_view filename, std::string_view name) {
    const std::string text =
        std::string(kHeader) +
        fmt::format("[code]\nhook = {{ object = \"{}\", sha256 = \"{}\" }}\n",
                    name, HexSha256(*object));
    return !PatchDB(dir)
                .ReadPatchFromString(std::string(filename), text)
                .code_objects.empty();
  };
  CHECK(linked("test_game.patch.toml", "hook.o"));
  for (const std::string_view name :
       {"../hook.o", "..", ".hook.o", "a/b.o", "C:hook.o", "CON", "nul.o",
        "COM1", "lpt9.txt", "hook o"}) {
    INFO(name);
    CHECK_FALSE(linked("test_game.patch.toml", name));
  }
  // A file whose name before ".patch.toml" is dots has no game folder.
  CHECK_FALSE(linked("...patch.toml", "hook.o"));
  CHECK_FALSE(linked("..patch.toml", "hook.o"));
  std::filesystem::remove_all(top);
}

TEST_CASE("An expect of only ?? is no check", "[patcher][asm]") {
  const std::string text = R"(
title_name = "Test Game"
title_id = "ABCD0001"
[symbols]
start = { pattern = "7C 08 02 A6 94 21" }
[[patch]]
name = "Wild"
is_enabled = true
    [[patch.be32]]
    address = "start"
    expect = "?? ?? ?? ??"
    value = 0x60000000
[[patch]]
name = "One byte"
is_enabled = true
    [[patch.be32]]
    address = "start"
    expect = "7C ?? ?? ??"
    value = 0x60000000
)";
  const PatchFileEntry file =
      PatchDB({}).ReadPatchFromString("test_game.patch.toml", text);
  REQUIRE(file.patch_info.size() == 2);
  CHECK_FALSE(ChecksEveryPlace(file.patch_info[0]));
  CHECK(ChecksEveryPlace(file.patch_info[1]));
}

TEST_CASE("Options are passed on again only when a module adds to them",
          "[patcher][asm]") {
  const std::string text = std::string(kHeader) + R"(
[[patch]]
name = "Uncapped"
is_enabled = true
refresh_cap = false
    [[patch.asm]]
    at = "start"
    expect = "mflr r0"
    code = "nop"
)";
  // The executable sends them; a DLL that adds nothing doesn't again.
  CHECK(Run(text).options_sent == 1);
  CHECK(Run(text, {}, 0.0, true).options_sent == 1);
}

// A relocatable object built here, so each of its fields can be broken:
// .text (li r3, 7; li r4, 0), its RELA (ADDR16_LO of f at +6), .symtab, .strtab
// and .bss.
struct TestObject {
  std::vector<uint8_t> bytes;
  static constexpr uint32_t kShoff = 0x100;
  enum Section { kText = 1, kRela, kSymtab, kStrtab, kBss, kCount };
  enum Field {
    kName,
    kType,
    kFlags,
    kAddr,
    kOffset,
    kSize,
    kLink,
    kInfo,
    kAlign,
    kEntsize
  };
  TestObject() : bytes(kShoff + kCount * 40, 0) {
    const uint8_t ident[] = {0x7F, 'E', 'L', 'F', 1, 2, 1};
    std::copy(std::begin(ident), std::end(ident), bytes.begin());
    Put16(16, 1);   // ET_REL
    Put16(18, 20);  // EM_PPC
    Put32(20, 1);
    Put32(32, kShoff);
    Put16(40, 52);
    Put16(46, 40);
    Put16(48, kCount);
    // .text at 0x40, .rela at 0x48, .symtab at 0x60, .strtab at 0x80.
    Put32(0x40, 0x38600007);
    Put32(0x44, 0x38800000);
    Put32(0x48, 6);              // r_offset
    Put32(0x4C, (1u << 8) | 4);  // symbol 1, R_PPC_ADDR16_LO
    Put32(0x70, 1);              // symbol 1: name "f"
    Put32(0x74, 4);              // value
    bytes[0x7C] = (1 << 4) | 2;  // global function
    Put16(0x7E, kText);
    bytes[0x81] = 'f';
    Set(kText, {0, 1, 6, 0, 0x40, 8, 0, 0, 4, 0});
    Set(kRela, {0, 4, 0, 0, 0x48, 12, kSymtab, kText, 4, 12});
    Set(kSymtab, {0, 2, 0, 0, 0x60, 32, kStrtab, 1, 4, 16});
    Set(kStrtab, {0, 3, 0, 0, 0x80, 3, 0, 0, 1, 0});
    Set(kBss, {0, 8, 3, 0, 0, 16, 0, 0, 8, 0});
  }
  void Put16(size_t at, uint16_t v) {
    xe::store_and_swap<uint16_t>(&bytes[at], v);
  }
  void Put32(size_t at, uint32_t v) {
    xe::store_and_swap<uint32_t>(&bytes[at], v);
  }
  void Set(Section section, std::array<uint32_t, 10> fields) {
    for (int f = 0; f < 10; ++f) {
      Put32(kShoff + section * 40 + f * 4, fields[f]);
    }
  }
  void Set(Section section, Field field, uint32_t value) {
    Put32(kShoff + section * 40 + field * 4, value);
  }
};

TEST_CASE("A malformed object is refused, never linked out of bounds",
          "[patcher][asm]") {
  auto links = [](const TestObject& object) {
    std::string error;
    auto linked = LinkObject(object.bytes, 0x82000000, {}, &error);
    INFO(error);
    return linked.has_value();
  };
  {
    const TestObject good;
    std::string error;
    auto linked = LinkObject(good.bytes, 0x82000000, {}, &error);
    INFO(error);
    REQUIRE(linked);
    CHECK(linked->bytes.size() == 24);  // 8 of code, 16 of zeros
    CHECK(xe::load_and_swap<uint32_t>(&linked->bytes[4]) == 0x38800004u);
    CHECK(linked->symbols.at("f") == 0x82000004u);
  }
  auto refused = [&](auto&& edit) {
    TestObject object;
    edit(object);
    CHECK_FALSE(links(object));
  };
  // Relocations reaching past a short section, however far.
  refused(
      [](TestObject& o) { o.Set(TestObject::kText, TestObject::kSize, 1); });
  refused([](TestObject& o) { o.Put32(0x48, 0x100000); });
  refused([](TestObject& o) { o.Put32(0x48, 7); });
  refused([](TestObject& o) { o.Put32(0x48, 0xFFFFFFFF); });
  refused([](TestObject& o) {
    o.Put32(0x48, 6);
    o.Put32(0x4C, (1u << 8) | 1);  // ADDR32 needs 4 bytes, 2 are left
  });
  refused([](TestObject& o) { o.Put32(0x4C, (9u << 8) | 4); });
  refused([](TestObject& o) {
    o.Set(TestObject::kRela, TestObject::kEntsize, 13);
  });
  refused(
      [](TestObject& o) { o.Set(TestObject::kRela, TestObject::kSize, 13); });
  // Zeroed data that is too large, or whose alignment isn't sane.
  refused([](TestObject& o) {
    o.Set(TestObject::kBss, TestObject::kSize, 0x80000000);
  });
  refused([](TestObject& o) {
    o.Set(TestObject::kBss, TestObject::kSize, 16 << 20);
  });
  refused([](TestObject& o) {
    o.Set(TestObject::kBss, TestObject::kAlign, 0x80000000);
  });
  refused(
      [](TestObject& o) { o.Set(TestObject::kBss, TestObject::kAlign, 3); });
  refused([](TestObject& o) {
    o.Set(TestObject::kBss, TestObject::kSize, 0x7FFFFFFC);
    o.Set(TestObject::kText, TestObject::kAlign, 0x1000);
  });
  // Tables that aren't what they say, or aren't in the file.
  refused([](TestObject& o) {
    o.Set(TestObject::kSymtab, TestObject::kLink, TestObject::kBss);
  });
  refused([](TestObject& o) {
    o.Set(TestObject::kSymtab, TestObject::kLink, TestObject::kText);
  });
  refused(
      [](TestObject& o) { o.Set(TestObject::kSymtab, TestObject::kLink, 99); });
  refused([](TestObject& o) {
    o.Set(TestObject::kSymtab, TestObject::kEntsize, 8);
  });
  refused([](TestObject& o) {
    o.Set(TestObject::kText, TestObject::kOffset, 0xFFFFFFFC);
  });
  refused([](TestObject& o) {
    o.Set(TestObject::kText, TestObject::kSize, 0x10000);
  });
  refused([](TestObject& o) {
    o.Set(TestObject::kStrtab, TestObject::kOffset, 0x80000000);
  });
  refused([](TestObject& o) { o.Put16(48, 0xFFFF); });
  refused([](TestObject& o) { o.Put32(32, 0xFFFFFFF0); });
  refused([](TestObject& o) { o.Put16(46, 8); });
  refused([](TestObject& o) { o.bytes.resize(kMaxObjectFileSize + 1); });
  refused([](TestObject& o) { o.bytes.resize(40); });
  // Two symbol tables.
  refused([](TestObject& o) {
    o.Set(TestObject::kBss,
          {0, 2, 0, 0, 0x60, 32, TestObject::kStrtab, 1, 4, 16});
  });
}

}  // namespace
