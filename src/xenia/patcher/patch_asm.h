/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_PATCHER_PATCH_ASM_H_
#define XENIA_PATCHER_PATCH_ASM_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "xenia/patcher/patch_db.h"

namespace xe {
namespace patcher {

// A place in a patch file: a symbol of its [symbols] (empty for a plain
// address) plus an offset.
struct AsmPlace {
  std::string base;
  int64_t offset = 0;

  // "name", "name+0x10", "name-0x8", or "0x82001000" for a plain address.
  std::string Text() const;
  // Parses the forms Text() writes, with any number of + and - offsets.
  static std::optional<AsmPlace> Parse(std::string_view text);
};

// One instruction word of an assembled block. A word whose value depends on
// where a symbol is found has |kind| set, as a [[patch.be32]] entry with b, bl,
// ha or lo would; the bits it takes from there are 0 until the patcher resolves
// it.
struct AsmWord {
  uint32_t word = 0;
  PatchValueKind kind = PatchValueKind::kNone;
  std::string target;  // The place |kind| refers to, as AsmPlace::Text().
};

// Assembles the PowerPC text of a [[patch.asm]] block that starts at |at|: one
// instruction a line, `label:` and `# comment` allowed, `.long` and `.float`
// for data. A branch to the block's own base (or between plain addresses) is
// worked out here; one to another symbol becomes a b or bl word for the
// patcher. On failure returns nothing and sets |error| to "line N: <line>:
// why".
std::optional<std::vector<AsmWord>> AssembleBlock(std::string_view text,
                                                  const AsmPlace& at,
                                                  std::string* error);

// Turns the [[patch.asm]] blocks of one [[patch]] table into the
// [[patch.be32]] entries they stand for, as the game-patches repository's
// tools do (xenios/asm.py): one entry a word, with the block's expect split
// over its words and its builds and edram on each. On failure leaves |patch|
// as it was and sets |error| to "block at <at>: why".
bool ExpandAsmBlocks(toml::table& patch, std::string* error);

}  // namespace patcher
}  // namespace xe

#endif  // XENIA_PATCHER_PATCH_ASM_H_
