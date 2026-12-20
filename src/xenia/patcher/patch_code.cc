/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/patcher/patch_code.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstring>

#include "third_party/fmt/include/fmt/format.h"
#include "xenia/base/math.h"
#include "xenia/base/memory.h"

#include "third_party/mbedtls/include/mbedtls/sha256.h"

namespace xe {
namespace patcher {

namespace {

int HexDigit(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}

std::optional<int64_t> ParseNumber(std::string_view text) {
  if (text.empty()) {
    return std::nullopt;
  }
  int base = 10;
  if (text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
    base = 16;
    text.remove_prefix(2);
  }
  int64_t value = 0;
  auto [end, ec] =
      std::from_chars(text.data(), text.data() + text.size(), value, base);
  if (ec != std::errc() || end != text.data() + text.size()) {
    return std::nullopt;
  }
  return value;
}

std::string_view Trim(std::string_view text) {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
    text.remove_prefix(1);
  }
  while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) {
    text.remove_suffix(1);
  }
  return text;
}

}  // namespace

bool ParseExpectBytes(std::string_view text, std::vector<uint8_t>& bytes,
                      std::vector<uint8_t>& mask) {
  bytes.clear();
  mask.clear();
  size_t i = 0;
  while (i < text.size()) {
    char c = text[i];
    if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
      ++i;
      continue;
    }
    if (i + 1 >= text.size()) {
      return false;
    }
    if (c == '?' && text[i + 1] == '?') {
      bytes.push_back(0);
      mask.push_back(0);
    } else {
      int hi = HexDigit(c), lo = HexDigit(text[i + 1]);
      if (hi < 0 || lo < 0) {
        return false;
      }
      bytes.push_back(uint8_t(hi << 4 | lo));
      mask.push_back(0xFF);
    }
    i += 2;
  }
  return !bytes.empty();
}

bool ParsePattern(std::string_view text, std::vector<uint8_t>& bytes,
                  std::vector<uint8_t>& mask) {
  // A pattern must start and end with a fixed byte, so a match has one place.
  return ParseExpectBytes(text, bytes, mask) && mask.front() && mask.back();
}

std::array<uint8_t, 32> Sha256(std::span<const uint8_t> data) {
  std::array<uint8_t, 32> out;
  mbedtls_sha256(data.data(), data.size(), out.data(), 0);
  return out;
}

std::vector<uint32_t> FindPattern(const PatchImage& image,
                                  std::span<const uint8_t> bytes,
                                  std::span<const uint8_t> mask, size_t limit) {
  std::vector<uint32_t> matches;
  const size_t n = bytes.size();
  if (!n || n > image.size) {
    return matches;
  }
  // memchr for a fixed byte that is rare in PowerPC code, then compare the
  // rest. Opcode, register and zero bytes are in most words, so searching for
  // one of them stops at nearly every word.
  static constexpr uint8_t kCommon[] = {
      0x00, 0x7C, 0x38, 0x4E, 0x80, 0x60, 0x48, 0x4B, 0x39, 0x3D, 0x81, 0x91,
      0x90, 0x41, 0x40, 0x2C, 0x7D, 0x7F, 0xFF, 0x94, 0x21, 0x20, 0x01};
  size_t anchor = 0;
  for (size_t i = 0; i < n; ++i) {
    if (mask[i] == 0xFF && !std::ranges::count(kCommon, bytes[i])) {
      anchor = i;
      break;
    }
  }
  const uint8_t* q = image.data + anchor;
  const uint8_t* const last = image.data + (image.size - n) + anchor;
  while (q <= last) {
    q = static_cast<const uint8_t*>(
        std::memchr(q, bytes[anchor], size_t(last - q) + 1));
    if (!q) {
      break;
    }
    const uint8_t* p = q - anchor;
    size_t i = 0;
    while (i < n && (p[i] & mask[i]) == bytes[i]) {
      ++i;
    }
    if (i == n) {
      matches.push_back(image.base + uint32_t(p - image.data));
      if (matches.size() >= limit) {
        break;
      }
    }
    ++q;
  }
  return matches;
}

std::optional<uint32_t> InstructionTarget(const PatchImage& image,
                                          uint32_t address) {
  if ((address & 3) || !image.Contains(address, 4)) {
    return std::nullopt;
  }
  const uint32_t insn =
      xe::load_and_swap<uint32_t>(image.data + (address - image.base));
  const uint32_t op = insn >> 26;
  // b or bl (not absolute): where it goes. A call is how an import thunk,
  // which the loader rewrites to the same few words for every import, is found.
  if (op == 18 && !(insn & 2)) {
    return uint32_t(address + (int32_t(insn << 6) >> 6 & ~3));
  }
  // D-form loads and stores (lwz..stfdu, lha/lhz/sth, lbz/stb and friends),
  // and addi, which forms an address.
  if (op != 14 && (op < 32 || op > 55)) {
    return std::nullopt;
  }
  const uint32_t ra = (insn >> 16) & 31;
  if (!ra) {
    return std::nullopt;
  }
  int32_t value = int16_t(insn & 0xFFFF);
  // Walk back: an addi ra, ra, x adds to it; lis ra, x ends the search; any
  // other write to ra, or a branch (another block), fails.
  constexpr int kMaxBack = 64;
  uint32_t at = address;
  for (int i = 0; i < kMaxBack; ++i) {
    at -= 4;
    if (!image.Contains(at, 4)) {
      return std::nullopt;
    }
    const uint32_t prev =
        xe::load_and_swap<uint32_t>(image.data + (at - image.base));
    const uint32_t prev_op = prev >> 26;
    const uint32_t rd = (prev >> 21) & 31;
    const uint32_t rs = (prev >> 16) & 31;
    if (prev_op == 18 || prev_op == 16 || prev_op == 19) {
      // b, bc, blr/bctr: the value may come from elsewhere.
      return std::nullopt;
    }
    if (prev_op == 15 && rd == ra && rs == 0) {  // lis ra, hi
      return uint32_t(int32_t(prev << 16) + value);
    }
    if (prev_op == 14 && rd == ra && rs == ra) {  // addi ra, ra, lo
      value += int16_t(prev & 0xFFFF);
      continue;
    }
    // Other instructions that write rd (D-form ALU ops and loads) or ra (for
    // update forms and logical ops) are treated as a write to ra when they
    // name it in either place, which errs on the side of failing.
    const bool writes_rd = (prev_op >= 7 && prev_op <= 15) ||
                           (prev_op >= 32 && prev_op <= 47 && !(prev_op & 4)) ||
                           prev_op == 31 || prev_op == 58;
    const bool writes_rs = (prev_op >= 20 && prev_op <= 30) ||
                           (prev_op >= 32 && prev_op <= 55 && (prev_op & 1)) ||
                           prev_op == 31;
    if ((writes_rd && rd == ra) || (writes_rs && rs == ra)) {
      return std::nullopt;
    }
  }
  return std::nullopt;
}

namespace {
// Integer expressions use guest-sized terms. Keep signed offsets signed
// until the final range check. Wider values can still be copied verbatim.
std::optional<int64_t> EvaluateOffset(std::string_view text,
                                      const PatchSymbols& symbols) {
  int64_t value = 0;
  char sign = '+';
  for (;;) {
    text = Trim(text);
    const auto split = text.find_first_of("+-");
    const auto token = Trim(text.substr(0, split));
    int64_t term;
    if (auto it = symbols.find(token); it != symbols.end()) {
      const auto& symbol = it->second;
      if (symbol.read.kind == PatchReadKind::kFloat ||
          (symbol.read.kind != PatchReadKind::kSigned &&
           symbol.bits > UINT32_MAX)) {
        return std::nullopt;
      }
      term = int64_t(symbol.bits);
    } else if (auto number = ParseNumber(token)) {
      term = *number;
    } else {
      return std::nullopt;
    }
    if (term < INT32_MIN || term > UINT32_MAX) {
      return std::nullopt;
    }
    value += sign == '+' ? term : -term;
    if (split == std::string_view::npos) {
      return value;
    }
    sign = text[split];
    text.remove_prefix(split + 1);
  }
}
}  // namespace

std::optional<uint32_t> EvaluateAddress(std::string_view text,
                                        const PatchSymbols& symbols) {
  const auto value = EvaluateOffset(text, symbols);
  if (!value || *value < 0 || *value > UINT32_MAX) {
    return std::nullopt;
  }
  return uint32_t(*value);
}

namespace {
// Copy a captured value without converting floats through host arithmetic.
bool ResolveValue(PatchDataEntry& entry, const PatchSymbols& symbols) {
  auto& bytes = entry.data.patch_data;
  const auto it = symbols.find(Trim(entry.value_symbol));
  uint64_t bits;
  if (entry.value_kind == PatchValueKind::kFloat) {
    if (it == symbols.end() || it->second.read.kind != PatchReadKind::kFloat ||
        it->second.read.size != bytes.size()) {
      return false;
    }
    bits = it->second.bits;
  } else if (it != symbols.end() && it->second.read.size == 8 &&
             it->second.read.kind != PatchReadKind::kFloat &&
             bytes.size() == 8) {
    bits = it->second.bits;
  } else {
    const auto value = EvaluateOffset(entry.value_symbol, symbols);
    if (!value) {
      return false;
    }
    if (bytes.size() < 8) {
      const int64_t limit = int64_t{1} << (bytes.size() * 8);
      if (*value < -limit / 2 || *value >= limit) {
        return false;
      }
    }
    bits = uint64_t(*value);
  }
  for (auto it = bytes.rbegin(); it != bytes.rend(); ++it) {
    *it = uint8_t(bits);
    bits >>= 8;
  }
  return true;
}

// Writes |low| (16 bits) into the low half of the big-endian word in |bytes|,
// or all of a 16-bit one.
void SetLowHalf(std::vector<uint8_t>& bytes, uint16_t low) {
  if (bytes.size() < 2) {
    return;
  }
  bytes[bytes.size() - 2] = uint8_t(low >> 8);
  bytes[bytes.size() - 1] = uint8_t(low);
}
}  // namespace

namespace {
// Gives one entry its address and value for the symbols. Empty on success,
// else the symbol or form that failed.
std::string ResolveEntry(PatchDataEntry& entry, const PatchSymbols& symbols) {
  if (!entry.symbol.empty()) {
    const auto address = EvaluateAddress(entry.symbol, symbols);
    if (!address) {
      return entry.symbol;
    }
    entry.address = *address;
  }
  if (entry.value_kind == PatchValueKind::kNone) {
    return {};
  }
  if (entry.value_kind == PatchValueKind::kInteger ||
      entry.value_kind == PatchValueKind::kFloat) {
    return ResolveValue(entry, symbols) ? std::string() : entry.value_symbol;
  }
  std::vector<std::vector<uint8_t>*> arrays = {&entry.data.patch_data};
  if (!entry.medium.empty()) {
    arrays.push_back(&entry.medium);
  }
  if (!entry.original.empty()) {
    arrays.push_back(&entry.original);
  }
  if (entry.value_kind == PatchValueKind::kBranch ||
      entry.value_kind == PatchValueKind::kBranchLink ||
      entry.value_kind == PatchValueKind::kAddress) {
    const auto target = EvaluateAddress(entry.value_symbol, symbols);
    if (!target) {
      return entry.value_symbol;
    }
    const auto word =
        entry.value_kind == PatchValueKind::kAddress
            ? target
            : BranchWord(entry.address, *target,
                         entry.value_kind == PatchValueKind::kBranchLink);
    if (!word) {
      return entry.value_symbol + " (out of reach)";
    }
    for (std::vector<uint8_t>* bytes : arrays) {
      for (int i = 0; i < 4 && bytes->size() >= 4; ++i) {
        (*bytes)[i] = uint8_t(*word >> (24 - i * 8));
      }
    }
  } else {
    const auto target = EvaluateOffset(entry.value_symbol, symbols);
    if (!target) {
      return entry.value_symbol;
    }
    const uint16_t low = entry.value_kind == PatchValueKind::kHigh
                             ? uint16_t((uint64_t(*target) + 0x8000) >> 16)
                             : uint16_t(uint64_t(*target));
    for (std::vector<uint8_t>* bytes : arrays) {
      SetLowHalf(*bytes, low);
    }
  }
  return {};
}

}  // namespace

namespace {
bool IsForBuild(const std::vector<std::string>& builds,
                std::string_view build) {
  return builds.empty() ||
         (!build.empty() &&
          std::ranges::find(builds, std::string(build)) != builds.end());
}
}  // namespace

bool ResolveDataAddresses(PatchInfoEntry& patch, const PatchSymbols& symbols,
                          std::string* why, std::string_view build,
                          uint32_t* failed_out) {
  auto fail = [&](const std::string& what) {
    if (why) {
      *why = what;
    }
    return false;
  };
  uint32_t size_request = 0;
  if (!patch.size_request_symbol.empty()) {
    const auto address = EvaluateAddress(patch.size_request_symbol, symbols);
    if (!address) {
      return fail(patch.size_request_symbol);
    }
    size_request = *address;
  }
  // Worked on copies: all or nothing.
  std::vector<PatchDataEntry> work;
  uint32_t failed_count = 0;
  std::string first_failure;
  for (const PatchDataEntry& original : patch.patch_data) {
    if (!IsForBuild(original.builds, build)) {
      continue;
    }
    PatchDataEntry entry = original;
    const std::string failed = ResolveEntry(entry, symbols);
    if (!failed.empty()) {
      if (++failed_count == 1) {
        first_failure = failed;
      }
      continue;
    }
    work.push_back(std::move(entry));
  }
  std::vector<PatchExpectHash> hashes;
  for (const PatchExpectHash& original : patch.expect_hashes) {
    if (!IsForBuild(original.builds, build)) {
      continue;
    }
    PatchExpectHash hash = original;
    if (!hash.symbol.empty()) {
      const auto address = EvaluateAddress(hash.symbol, symbols);
      if (!address) {
        if (++failed_count == 1) {
          first_failure = hash.symbol;
        }
        continue;
      }
      hash.address = *address;
    }
    hashes.push_back(std::move(hash));
  }
  if (failed_out) {
    *failed_out = failed_count;
  }
  if (failed_count) {
    return fail(first_failure);
  }
  patch.patch_data.swap(work);
  patch.expect_hashes.swap(hashes);
  if (!patch.size_request_symbol.empty()) {
    patch.size_request = size_request;
  }
  return true;
}

SymbolFailures ResolveSymbols(const PatchImage& image,
                              const std::vector<PatchSymbolDef>& defs,
                              PatchSymbols& symbols, std::string_view build) {
  SymbolFailures failures;
  auto capture = [&](const PatchSymbolDef& def, int64_t address,
                     bool fixed = false) {
    if (address < 0 || address > UINT32_MAX) {
      failures[def.name].why = "out of range";
      return;
    }
    const uint32_t at = uint32_t(address);
    const uint32_t size = def.read.size;
    if (!fixed && def.ea) {
      const auto target = InstructionTarget(image, at);
      if (!target) {
        failures[def.name].why =
            fmt::format("no lis-based load or store at {:08X}", at);
        return;
      }
      symbols[def.name] = *target;
    } else if (!size) {
      symbols[def.name] = at;
    } else {
      if (!image.data || !image.Contains(at, size) ||
          address + size > 0x100000000ll) {
        failures[def.name].why =
            fmt::format("read outside module at {:08X}", at);
        return;
      }
      const auto* data = image.data + (at - image.base);
      uint64_t bits =
          def.read.kind == PatchReadKind::kSigned && (data[0] & 0x80)
              ? UINT64_MAX
              : 0;
      for (uint32_t i = 0; i < size; ++i) {
        bits = (bits << 8) | data[i];
      }
      symbols[def.name] = PatchSymbol(bits, def.read);
    }
    failures.erase(def.name);
  };
  std::vector<const PatchSymbolDef*> derived;
  for (const PatchSymbolDef& def : defs) {
    symbols.erase(def.name);
    if (!def.base.empty()) {
      derived.push_back(&def);
      continue;
    }
    std::string& why = failures[def.name].why;
    const auto own = def.per_build.find(std::string(build));
    if (!build.empty() && own != def.per_build.end()) {
      // The address for this build; a pattern only has to agree with it.
      const uint32_t at = own->second - uint32_t(def.offset);
      bool same = def.pattern.empty() ||
                  image.Contains(at, uint32_t(def.pattern.size()));
      for (size_t i = 0; same && i < def.pattern.size(); ++i) {
        same = (image.data[at - image.base + i] & def.mask[i]) ==
               (def.pattern[i] & def.mask[i]);
      }
      if (!same) {
        why = fmt::format(
            "the pattern isn't at {:08X}, the address for build {}", at, build);
        continue;
      }
      capture(def, own->second, true);
    } else if (def.pattern.empty()) {
      why = "no address for this build";
      continue;
    } else {
      // Two, to tell "more than once" from "once".
      const auto matches = FindPattern(image, def.pattern, def.mask, 2);
      if (matches.size() != 1) {
        failures[def.name] = {
            matches.size() > 1,
            fmt::format("pattern matched {}{} times, not 1", matches.size(),
                        matches.size() > 1 ? "+" : "")};
        continue;
      }
      capture(def, int64_t(matches[0]) + def.offset);
    }
  }
  // Resolve forward references without recursing on cyclic input.
  while (!derived.empty()) {
    const auto removed = std::erase_if(derived, [&](const PatchSymbolDef* def) {
      if (const auto failed = failures.find(def->base);
          failed != failures.end()) {
        failures[def->name] = failed->second;
      } else if (const auto base = symbols.find(def->base);
                 base != symbols.end()) {
        if (base->second.read.kind != PatchReadKind::kAddress) {
          failures[def->name].why = "base is a captured value";
        } else {
          capture(*def, int64_t(base->second.bits) + def->offset);
        }
      } else {
        return false;
      }
      return true;
    });
    if (!removed) {
      for (const auto* def : derived) {
        failures[def->name].why = "unknown or cyclic base " + def->base;
      }
      break;
    }
  }
  return failures;
}

std::optional<uint32_t> BranchWord(uint32_t from, uint32_t target, bool link) {
  const int64_t delta = int64_t(target) - int64_t(from);
  if ((delta & 3) || delta < -0x2000000 || delta >= 0x2000000) {
    return std::nullopt;
  }
  return (18u << 26) | (uint32_t(delta) & 0x03FFFFFC) | (link ? 1u : 0u);
}

}  // namespace patcher
}  // namespace xe
