/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_PATCHER_PATCH_CODE_H_
#define XENIA_PATCHER_PATCH_CODE_H_

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "xenia/patcher/patch_db.h"

// Patches that find their places by pattern and link code compiled to PowerPC.
// Nothing here touches the emulator: it works on a host copy or view of a
// module's image, so it can be checked against an image dump.
namespace xe {
namespace patcher {

// "7D 69 ?? 2E" (spaces optional between bytes): bytes and a mask that is 0xFF
// where the byte is fixed. False on bad text.
bool ParsePattern(std::string_view text, std::vector<uint8_t>& bytes,
                  std::vector<uint8_t>& mask);

// What a patch expects at a place: hex bytes as ParsePattern reads them, where
// ?? may also come first or last. False on bad text or no bytes.
bool ParseExpectBytes(std::string_view text, std::vector<uint8_t>& bytes,
                      std::vector<uint8_t>& mask);

// The SHA-256 of |data|.
std::array<uint8_t, 32> Sha256(std::span<const uint8_t> data);

// A module's image in host memory: |data| is guest address |base|.
struct PatchImage {
  const uint8_t* data = nullptr;
  uint32_t base = 0;
  uint32_t size = 0;

  bool Contains(uint32_t address, uint32_t length) const {
    return address >= base && length <= size && address - base <= size - length;
  }
};

// Every guest address where the pattern matches, up to |limit| of them.
std::vector<uint32_t> FindPattern(const PatchImage& image,
                                  std::span<const uint8_t> bytes,
                                  std::span<const uint8_t> mask, size_t limit);

// The address the instruction at |address| refers to: a b or bl's target; a
// D-form load's, store's or addi's address, from the lis (and addi) that set
// its base register earlier in the same block.
std::optional<uint32_t> InstructionTarget(const PatchImage& image,
                                          uint32_t address);

// Keep the original bits for exact float and 64-bit copies. Signed reads
// are sign extended so a negative field displacement stays negative.
struct PatchSymbol {
  uint64_t bits;
  PatchRead read;
  PatchSymbol(uint32_t address = 0) : bits(address) {}
  PatchSymbol(uint64_t value, PatchRead type) : bits(value), read(type) {}
  bool operator==(const PatchSymbol&) const = default;
};
using PatchSymbols = std::map<std::string, PatchSymbol, std::less<>>;

// Why a symbol didn't resolve.
struct SymbolFailure {
  // Its pattern is in the module more than once.
  bool is_ambiguous = false;
  std::string why;
};
using SymbolFailures = std::map<std::string, SymbolFailure, std::less<>>;

// Resolves |defs| into |symbols|, in any order (one may be based on another).
// Returns why each symbol that didn't resolve failed, by name.
// |build| is the module's build name in the file ([builds]), for the symbols
// that have an address of their own for it.
SymbolFailures ResolveSymbols(const PatchImage& image,
                              const std::vector<PatchSymbolDef>& defs,
                              PatchSymbols& symbols,
                              std::string_view build = {});

// "name", "name+0x10", "name-8", "0x82088800" or "name+16".
std::optional<uint32_t> EvaluateAddress(std::string_view text,
                                        const PatchSymbols& symbols);

// Gives a patch's symbolic data addresses (`address = "name+0x10"`), its
// expect_hash places and its symbolic size_request their guest addresses from
// |symbols|, and computes the values made from symbols. Entries for other
// builds than |build| are dropped first. All or nothing: if an entry doesn't
// resolve, nothing is changed and |why| says which. True when the patch has no
// symbolic address. |failed| gets how many entries didn't resolve (|why| names
// the first).
bool ResolveDataAddresses(PatchInfoEntry& patch, const PatchSymbols& symbols,
                          std::string* why, std::string_view build = {},
                          uint32_t* failed = nullptr);

// The word for "b target" or "bl target" at |from|, if in reach (+-32 MB).
std::optional<uint32_t> BranchWord(uint32_t from, uint32_t target, bool link);

}  // namespace patcher
}  // namespace xe

#endif  // XENIA_PATCHER_PATCH_CODE_H_
