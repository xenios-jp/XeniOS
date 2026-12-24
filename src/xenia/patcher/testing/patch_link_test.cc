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
#include <tuple>
#include <vector>

#include "third_party/fmt/include/fmt/format.h"
#include "xenia/base/cvar.h"
#include "xenia/base/memory.h"
#include "xenia/memory.h"
#include "xenia/patcher/patch_code.h"
#include "xenia/patcher/patch_db.h"
#include "xenia/patcher/patcher.h"

#include "third_party/catch/include/catch.hpp"

DECLARE_string(screen_fill_detail);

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

std::vector<std::string> BundledNames() {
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
  return names;
}

TEST_CASE("Every patch of every bundled file is read", "[patcher][asm]") {
  size_t patches = 0, by_build = 0;
  for (const std::string& name : BundledNames()) {
    const std::string text = ReadBundledPatchFile(name);
    by_build += text.find("value = {") != std::string::npos;
    const PatchFileEntry file = PatchDB({}).ReadPatchFromString(name, text);
    for (const PatchInfoEntry& patch : file.patch_info) {
      INFO(name << ": " << patch.patch_name);
      CHECK_FALSE(patch.is_unreadable);
      ++patches;
    }
  }
  CHECK(patches > 1000);
  CHECK(by_build > 5);  // Values by build are read too.
}

TEST_CASE("The app assembles every bundled block as the repository's tools do",
          "[patcher][asm]") {
  // The build writes the tools' words for every block (patch_asm_table.py).
  const std::vector<std::string> names = BundledNames();
  std::vector<std::string> ours;
  for (const std::string& name : names) {
    toml::table file = toml::parse(ReadBundledPatchFile(name));
    toml::array* list = file["patch"].as_array();
    for (size_t p = 0; list && p < list->size(); ++p) {
      toml::table& patch = *(*list)[p].as_table();
      if (!patch.contains("asm")) {
        continue;
      }
      const toml::array* own = patch["be32"].as_array();
      const size_t first = own ? own->size() : 0;
      std::string error;
      INFO(name << ": " << error);
      REQUIRE(ExpandAsmBlocks(patch, &error));
      const toml::array* be32 = patch["be32"].as_array();
      for (size_t i = first; i < be32->size(); ++i) {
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
        std::string expect = entry["expect"].value_or(std::string("-"));
        if (auto number = entry["expect"].value<int64_t>()) {
          expect = fmt::format("{:08X}", uint32_t(*number));
        }
        std::erase(expect, ' ');
        ours.push_back(fmt::format(
            "{}\t{}\t{}\t{:08X}\t{}\t{}", name,
            patch["name"].value_or(std::string()), address,
            uint32_t(entry["value"].value_or(int64_t(0))), target, expect));
      }
    }
  }
  const auto theirs = Lines(XE_PATCH_ASM_WORDS);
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
  std::vector<std::string> effects;
  int options_sent = 0;       // SetOptions calls.
  bool edram_asked = false;   // What SetUpExtendedEdram was asked.
  bool picture_live = false;  // Whether the quality changes while it runs.
};

class CodeDelegate : public Patcher::Delegate {
 public:
  bool SetUpExtendedEdram(bool wanted) override {
    edram_asked = wanted;
    return wanted && edram_given;
  }
  void SetScene(std::string_view) override {}
  void SetHud(const PatchHud&) override {}
  std::vector<std::string> effects;
  void SetEffects(std::string_view,
                  const std::vector<std::string>& wanted) override {
    effects = wanted;
  }
  void SetOptions(const Patcher::TitleOptions&) override { ++options_sent; }
  void OnFillAspect(double) override {}
  void OnPictureSizeRequest() override {}
  uint32_t AllocateCode(uint32_t near, uint32_t size,
                        const std::string&) override {
    return near == kCode && size <= 0x1000 ? code_at : 0;
  }
  static constexpr uint32_t kCode = 0x90011000;
  uint32_t code_at = kCode;  // Where the code is given room.
  int options_sent = 0;
  bool edram_asked = false;
  bool edram_given = false;
};

// hook_entry: li r3, 7; blr, as the repository's tools write the code file.
constexpr std::string_view kHookCode = R"(
size = 8
[symbols]
hook_entry = 0
[[array]]
address = "hook+0x0"
value = "386000074E800020"
)";

std::string HexSha256(std::span<const uint8_t> data) {
  std::string out;
  for (uint8_t byte : Sha256(data)) {
    out += fmt::format("{:02x}", byte);
  }
  return out;
}

void Write(const std::filesystem::path& path, std::string_view text) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream(path, std::ios::binary) << text;
}

// |aspect|: the screen's ratio, for screen-fill patches. |dll|: a module of
// the title's other than its executable loads after it. |code_at|: where the
// code is given room, if not right after the image. |later|: a quality chosen
// while the title runs. |edram_given|: the 40 MB EDRAM, if it's asked for.
Game Run(std::string_view text, double aspect = 0.0, bool dll = false,
         uint32_t code_at = CodeDelegate::kCode, const char* later = nullptr,
         bool edram_given = false) {
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / "xenia-patch-asm-test";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir / "test_game");
  std::ofstream(dir / "test_game" / "test_game.patch.toml", std::ios::binary)
      << text;
  Write(dir / "test_game" / "hook.code.toml", kHookCode);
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
  if (code_at != CodeDelegate::kCode) {
    REQUIRE(heap->AllocFixed(
        code_at, 0x1000, 0x1000,
        xe::kMemoryAllocationReserve | xe::kMemoryAllocationCommit,
        xe::kMemoryProtectRead | xe::kMemoryProtectWrite));
  }
  // The image as it loads, for the same checks on a game that isn't running.
  const std::vector<uint8_t> copy(image, image + 0x1000);
  CodeDelegate delegate;
  delegate.code_at = code_at;
  delegate.edram_given = edram_given;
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
  if (later) {
    const std::string before = cvars::screen_fill_detail;
    cvars::screen_fill_detail = later;
    patcher.UpdatePictureSize();
    cvars::screen_fill_detail = before;
  }
  Game game;
  game.picture_live = patcher.Picture().live;
  game.states = patcher.PatchStates();
  game.effects = delegate.effects;
  game.options_sent = delegate.options_sent;
  game.edram_asked = delegate.edram_asked;
  // A copy of the game that isn't running gets the same answers, from the
  // same checks: each patch's state, and whether the title needs the 40 MB
  // EDRAM (the delegate gave the standard one). Where the code gets memory
  // is the running game's, so a copy is checked with it right after the image,
  // where the game gives it.
  Patcher offline(dir);
  if (aspect > 0.0) {
    offline.SetDisplayAspect(aspect);
  }
  CHECK(offline.NeedsExtendedEdram(0xABCD0001) == delegate.edram_asked);
  const std::vector<PatchApplyState> checked =
      offline.CheckPatches(0xABCD0001, 0x0123456789ABCDEFull,
                           PatchImage{copy.data(), base, 0x1000}, true, false);
  REQUIRE(checked.size() == game.states.size());
  for (size_t i = 0; i < checked.size() && code_at == CodeDelegate::kCode;
       ++i) {
    const PatchApplyState& a = checked[i];
    const PatchApplyState& b = game.states[i];
    CHECK(std::tie(a.title_id, a.file, a.patch_name, a.status, a.reason,
                   a.failure, a.wanted, a.module_hash, a.build) ==
          std::tie(b.title_id, b.file, b.patch_name, b.status, b.reason,
                   b.failure, b.wanted, b.module_hash, b.build));
  }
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

TEST_CASE("Effects on unlisted builds require every pattern", "[patcher]") {
  const std::string file = R"(
title_name = "Test Game"
title_id = "ABCD0001"
[builds]
disc = { hash = "FEDCBA9876543210" }
[symbols]
first = { pattern = "7C 08 02 A6" }
second = { pattern = "4E 80 00 20" }
absent = { pattern = "DE AD BE EF" }
repeated = { pattern = "00 00 00 00" }
[[effect]]
name = "hdr"
[[patch]]
name = "Light"
is_enabled = true
effect = "hdr"
)";
  auto run = [&](std::string requirements) {
    return Run(file + "effect_requires = " + requirements);
  };
  const auto good = run(R"(["first", "second"])");
  CHECK(StateOf(good, "Light").status == PatchStatus::kApplied);
  CHECK(good.effects == std::vector<std::string>{"hdr"});
  const auto missing = run(R"(["first", "absent"])");
  CHECK(StateOf(missing, "Light").failure == PatchFailure::kSymbol);
  CHECK(missing.effects.empty());
  const auto many = run(R"(["repeated"])");
  CHECK(StateOf(many, "Light").failure == PatchFailure::kAmbiguous);
  CHECK(many.effects.empty());
  CHECK(run(R"(["undefined"])").effects.empty());
  CHECK(run(R"(["first", 1])").effects.empty());
  CHECK(run("[]").effects.empty());
  CHECK(Run(file).effects.empty());
  CHECK(run(R"(["first"]
[[patch.be32]]
address = 0x90010010
value = 0
)")
            .effects.empty());
  std::string known = file;
  known.replace(known.find("FEDCBA9876543210"), 16, "0123456789ABCDEF");
  CHECK(Run(known).effects == good.effects);
  CHECK(Run(known + R"(effect_requires = ["absent"])").effects == good.effects);
}

TEST_CASE("Masked expects and hashes apply in the game", "[patcher][asm]") {
  const std::array<uint8_t, 12> original = {0x7C, 0x08, 0x02, 0xA6, 0x94, 0x21,
                                            0xFF, 0xF0, 0x4E, 0x80, 0x00, 0x20};
  const std::string text =
      std::string(kHeader) + fmt::format(R"(
[[patch]]
name = "Masked"
is_enabled = true
    [[patch.be32]]
    address = "start"
    value = 0x60000000
    expect = "7C 08 ?? ??"
[[patch]]
name = "Masked wrong"
is_enabled = true
    [[patch.be32]]
    address = "start+4"
    value = 0x60000000
    expect = "?? 22 ?? ??"
[[patch]]
name = "Hashed"
is_enabled = true
    [[patch.expect_hash]]
    at = "start+4"
    size = 8
    sha256 = ["{1}", "{0}"]
    [[patch.be32]]
    address = "start+4"
    value = 0x38600001
    [[patch.be32]]
    address = "start+8"
    value = 0x4E800020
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
  // A block with a bad line is refused whole.
  CHECK(StateOf(game, "Bad line").failure == PatchFailure::kEntry);
  CHECK(at(0x200) == 0u);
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

// A patch with its code, |entries| after the code's own.
std::string HookPatch(std::string_view header, std::string_view entries,
                      bool enabled = true, bool fill = false) {
  return fmt::format(R"({}
[code]
hook = {{ file = "hook.code.toml" }}
[[patch]]
name = "Hook"
is_enabled = {}
aspect_auto = {}
code = "hook"
    [[patch.be32]]
    address = "start"
    value = 0x48000001
    bl = "hook_entry"
    expect = 0x7C0802A6
{})",
                     header, enabled, fill, entries);
}

TEST_CASE("Code beside the patch file is placed, and blocks branch into it",
          "[patcher][asm]") {
  const Game game = Run(HookPatch(kHeader, R"(
    [[patch.be32]]
    address = "start+8"
    value = 0x3C800000
    ha = "hook_entry"
    expect = 0x4E800020
    [[patch.be32]]
    address = "start+0x40"
    value = 0
    addr32 = "hook+4"
)"));
  CHECK(StateOf(game, "Hook").status == PatchStatus::kApplied);
  CHECK(game.code[0] == 0x38600007u);
  CHECK(game.code[1] == 0x4E800020u);
  // bl from 0x90010010 to 0x90011000; lis r4 of its high half.
  CHECK(game.words[0x10 / 4] == 0x48000FF1u);
  CHECK(game.words[0x18 / 4] == 0x3C809001u);
  CHECK(game.words[0x50 / 4] == 0x90011004u);

  // A screen-fill patch, off as a switch and on by itself, places its code
  // like an enabled patch.
  const Game fill = Run(HookPatch(kHeader, "", false, true), 2.0);
  CHECK(fill.code[0] == 0x38600007u);
  CHECK(fill.words[0x10 / 4] == 0x48000FF1u);
}

TEST_CASE("An unlisted build needs checks on the hook, not new code memory",
          "[patcher][asm]") {
  std::string header(kHeader);
  header.replace(header.find("0123456789ABCDEF"), 16, "FEDCBA9876543210");
  const auto game = Run(HookPatch(header, ""));
  CHECK(StateOf(game, "Hook").status == PatchStatus::kApplied);
  CHECK(game.code[0] == 0x38600007u);
  CHECK(game.words[0x10 / 4] == 0x48000FF1u);

  const auto unchecked = Run(HookPatch(header, R"(
    [[patch.be32]]
    address = "start+8"
    value = 0
)"));
  CHECK(StateOf(unchecked, "Hook").failure == PatchFailure::kBuild);
  CHECK(unchecked.code[0] == 0u);
  CHECK(unchecked.words[0x10 / 4] == 0x7C0802A6u);
  CHECK(unchecked.words[0x18 / 4] == 0x4E800020u);

  auto text = HookPatch(header, "");
  text.replace(text.find("expect = 0x7C0802A6"), 19, "expect = 0x60000000");
  const auto mismatch = Run(text);
  CHECK(StateOf(mismatch, "Hook").failure == PatchFailure::kExpect);
  CHECK(mismatch.code[0] == 0u);
  CHECK(mismatch.words[0x10 / 4] == 0x7C0802A6u);
}

TEST_CASE("Code that can't be read, or writes outside itself, is refused",
          "[patcher][asm]") {
  auto refused = [](const std::string& text, std::string_view reason) {
    const Game game = Run(text);
    const PatchApplyState& state = StateOf(game, "Hook");
    INFO(state.reason);
    CHECK(state.status == PatchStatus::kNeedsUpdate);
    CHECK(state.reason.find(reason) != std::string::npos);
    CHECK(game.words[0x10 / 4] == 0x7C0802A6u);
    CHECK(game.code[0] == 0u);
  };
  std::string missing = HookPatch(kHeader, "");
  missing.replace(missing.find("hook.code.toml"), 4, "gone");
  refused(missing, "code file");
  // An entry past the block's end, or before it.
  refused(HookPatch(kHeader, R"(
    [[patch.be32]]
    address = "hook+0x6"
    value = 0
)"),
          "can't be read");
  refused(HookPatch(kHeader, R"(
    [[patch.be32]]
    address = "hook_entry-4"
    value = 0
)"),
          "can't be read");
  // hook_entry is the code's; a [symbols] entry of that name would move the
  // writes checked at the game's address into the code.
  refused(HookPatch(std::string(kHeader) +
                        "hook_entry = { pattern = \"7C 08 02 A6 94 21\" }\n",
                    ""),
          "code");
  // A code file that is too large, has a symbol outside it, or writes
  // anywhere but in itself, isn't read.
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / "xenia-patch-code-test";
  for (const auto& [from, to] : {std::pair{"size = 8", "size = 0x1000001"},
                                 std::pair{"size = 8", "size = 0"},
                                 std::pair{"hook_entry = 0", "hook_entry = 8"},
                                 std::pair{"\"hook+0x0\"", "\"start\""},
                                 std::pair{"\"hook+0x0\"", "\"hooks+0x0\""},
                                 std::pair{"size = 8", "size = ["}}) {
    std::string code(kHookCode);
    code.replace(code.find(from), std::string_view(from).size(), to);
    Write(dir / "test_game" / "hook.code.toml", code);
    const PatchFileEntry file = PatchDB(dir).ReadPatchFromString(
        "test_game/test_game.patch.toml", HookPatch(kHeader, ""));
    INFO(to);
    CHECK(file.code.at("hook").size == 0);
  }
  std::filesystem::remove_all(dir);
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
    [[patch.be32]]
    address = "start"
    value = 0x60000000
    expect = 0x7C0802A6
)";
  // The executable sends them; a DLL that adds nothing doesn't again.
  CHECK(Run(text).options_sent == 1);
  CHECK(Run(text, 0.0, true).options_sent == 1);
}

TEST_CASE("An expect_hash for some builds checks only those",
          "[patcher][asm]") {
  const std::array<uint8_t, 8> original = {0x7C, 0x08, 0x02, 0xA6,
                                           0x94, 0x21, 0xFF, 0xF0};
  const std::string right = HexSha256(original);
  const std::string wrong(64, 'a');
  // The game is build "god"; "tu1" is another.
  const std::string file = fmt::format(R"(
title_name = "Test Game"
title_id = "ABCD0001"
[builds]
god = {{ hash = "0123456789ABCDEF" }}
tu1 = {{ hash = "1111222233334444" }}
[symbols]
start = {{ pattern = "7C 08 02 A6 94 21" }}
[[patch]]
name = "Ours right"
is_enabled = true
    [[patch.expect_hash]]
    at = "start"
    size = 8
    sha256 = "{0}"
    builds = ["god"]
    [[patch.expect_hash]]
    at = "start"
    size = 8
    sha256 = "{1}"
    builds = ["tu1"]
    [[patch.be32]]
    address = "start+0x100"
    value = 1
[[patch]]
name = "Ours wrong"
is_enabled = true
    [[patch.expect_hash]]
    at = "start"
    size = 8
    sha256 = "{1}"
    builds = ["god", "tu1"]
    [[patch.be32]]
    address = "start+0x104"
    value = 1
[[patch]]
name = "Every build"
is_enabled = true
    [[patch.expect_hash]]
    at = "start"
    size = 8
    sha256 = "{1}"
    builds = []
    [[patch.be32]]
    address = "start+0x108"
    value = 1
)",
                                       right, wrong);
  const Game game = Run(file);
  auto at = [&](uint32_t offset) { return game.words[offset / 4]; };
  CHECK(StateOf(game, "Ours right").status == PatchStatus::kApplied);
  CHECK(at(0x110) == 1u);
  CHECK(StateOf(game, "Ours wrong").failure == PatchFailure::kExpect);
  CHECK(at(0x114) == 0u);
  CHECK(StateOf(game, "Every build").failure == PatchFailure::kExpect);
  CHECK(at(0x118) == 0u);
}

TEST_CASE("The bundled code files are read", "[patcher][asm]") {
  for (const char* name :
       {"halo_3/halo_3.patch.toml",
        "grand_theft_auto_v/grand_theft_auto_v.patch.toml"}) {
    const PatchFileEntry file =
        PatchDB({}).ReadPatchFromString(name, ReadBundledPatchFile(name));
    INFO(name);
    REQUIRE(file.code.size() == 1);
    CHECK(file.code.begin()->second.size > 0);
    CHECK(file.code.begin()->second.entries.size() > 10);
  }
}

TEST_CASE("A branch to code out of its reach isn't written", "[patcher][asm]") {
  // 64 MB past the image: a bl reaches 32 MB.
  const Game far = Run(HookPatch(kHeader, ""), 0.0, false, 0x94011000);
  const PatchApplyState& state = StateOf(far, "Hook");
  INFO(state.reason);
  CHECK(state.status != PatchStatus::kApplied);
  CHECK(far.words[0x10 / 4] == 0x7C0802A6u);
  // In reach, as a control.
  CHECK(StateOf(Run(HookPatch(kHeader, "")), "Hook").status ==
        PatchStatus::kApplied);
}

TEST_CASE("A copy's check takes the Picture setting as the game would",
          "[patcher][asm]") {
  const std::string text = std::string(kHeader) + R"(
[picture_setting]
screen = "Fill Screen"
levels = ["high"]
edram = ["high"]
[[patch]]
name = "Fill Screen"
is_enabled = true
    [[patch.be32]]
    address = "start"
    value = 0x60000000
    expect = 0x7C0802A6
)";
  // Run compares the copy's check with the game's at each size.
  const std::string before = cvars::screen_fill_detail;
  cvars::screen_fill_detail = "high";
  const Game high = Run(text, 2.0);
  CHECK(high.edram_asked);
  CHECK(StateOf(high, "Fill Screen").status == PatchStatus::kApplied);
  cvars::screen_fill_detail = "original";
  CHECK_FALSE(Run(text, 2.0).edram_asked);
  cvars::screen_fill_detail = before;
}

TEST_CASE("A picture that can change while it runs asks for its largest EDRAM",
          "[patcher][asm]") {
  const std::string text = std::string(kHeader) + R"(
[picture_setting]
screen = "Fill Screen"
levels = ["high"]
edram = ["high"]
[[patch]]
name = "Fill Screen"
is_enabled = true
size_request = "start+0x100"
    [[patch.be32]]
    address = "start"
    value = 0x60000000
    expect = 0x7C0802A6
)";
  const std::string before = cvars::screen_fill_detail;
  cvars::screen_fill_detail = "original";
  // The player can go to High without a restart, which the EDRAM needs.
  CHECK(Run(text, 2.0).edram_asked);
  // Not where the memory doesn't hold High.
  Patcher::SetPictureLimits(PatchPictureSize::kOriginal,
                            PatchPictureSize::kOriginal, 0.0);
  CHECK_FALSE(Run(text, 2.0).edram_asked);
  Patcher::SetPictureLimits(PatchPictureSize::kHigh, PatchPictureSize::kHigh,
                            0.0);
  cvars::screen_fill_detail = before;
}

TEST_CASE("A running title is only asked for a picture it can draw",
          "[patcher][asm]") {
  const auto text = [](std::string_view edram, std::string_view values) {
    return fmt::format(R"({}
[picture_setting]
screen = "Fill Screen"
levels = ["high"]
{}
[[patch]]
name = "Fill Screen"
is_enabled = true
aspect_auto = true
size_request = "start+0x100"
    [[patch.be32]]
    address = "start+0x40"
    expect = 0
    {}
)",
                       kHeader, edram, values);
  };
  constexpr std::string_view kEdram = "edram = [\"high\"]";
  constexpr std::string_view kSizes = "value = 1080\nvalue_original = 720";
  const auto to_high = [&](std::string_view edram, std::string_view values,
                           bool edram_given) {
    const Game game = Run(text(edram, values), 2.0, false, CodeDelegate::kCode,
                          "high", edram_given);
    CHECK(StateOf(game, "Fill Screen").status == PatchStatus::kApplied);
    return std::pair(game.picture_live, game.words[0x110 / 4] != 0);
  };
  const std::string before = cvars::screen_fill_detail;
  cvars::screen_fill_detail = "original";
  CHECK(to_high("", kSizes, false) == std::pair(true, true));
  CHECK(to_high(kEdram, kSizes, true) == std::pair(true, true));
  // Without the 40 MB EDRAM, High waits for the next start.
  CHECK(to_high(kEdram, kSizes, false) == std::pair(false, false));
  // Nothing in the patch depends on the quality: no list without entries.
  CHECK_FALSE(to_high("", "value = 1080", false).second);
  cvars::screen_fill_detail = before;
}

}  // namespace
