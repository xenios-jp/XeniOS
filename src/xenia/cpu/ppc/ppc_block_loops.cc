/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/cpu/ppc/ppc_block_loops.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <cstring>

#include "xenia/cpu/ppc/ppc_opcode_info.h"
#include "xenia/cpu/processor.h"
#include "xenia/memory.h"

namespace xe {
namespace cpu {
namespace ppc {

namespace {

constexpr size_t kMaxLoop = 256;
constexpr uint32_t kMaxStride = 4096;
constexpr uint32_t kLine = 128;  // What dcbz clears.

// r 0-31, f 32-63, v 64-191.
constexpr int kFloat = 32, kVector = 64, kRegisters = 192;

uint32_t OffsetOf(int reg) {
  if (reg < kFloat) {
    return uint32_t(offsetof(PPCContext, r) + reg * 8);
  }
  if (reg < kVector) {
    return uint32_t(offsetof(PPCContext, f) + (reg - kFloat) * 8);
  }
  return uint32_t(offsetof(PPCContext, v) + (reg - kVector) * 16);
}

// What a register holds, in terms of what registers held before the round.
struct Value {
  enum Kind { kUnknown, kSum, kShifted, kLoaded };
  Kind kind = kUnknown;
  int registers[2] = {-1, -1};  // Of the sum or the address, the lower first.
  int64_t number = 0;           // Added to them, or how far it was shifted.
  uint32_t size = 0;            // Of what was loaded.

  bool SameRegisters(const Value& other) const {
    return registers[0] == other.registers[0] &&
           registers[1] == other.registers[1];
  }
  bool IsNumber() const { return kind == kSum && registers[0] < 0; }
  // Whether it is what the register held plus a number.
  bool IsAddedTo(int reg) const {
    return kind == kSum && registers[0] == reg && registers[1] < 0;
  }
};

Value Number(int64_t number) { return {.kind = Value::kSum, .number = number}; }

Value Add(const Value& a, const Value& b) {
  if (a.kind != Value::kSum || b.kind != Value::kSum) {
    return {};
  }
  Value sum = Number(a.number + b.number);
  int count = 0;
  for (int reg :
       {a.registers[0], a.registers[1], b.registers[0], b.registers[1]}) {
    if (reg < 0) {
      continue;
    }
    if (count == 2) {
      return {};
    }
    sum.registers[count++] = reg;
  }
  if (count == 2 && sum.registers[0] > sum.registers[1]) {
    std::swap(sum.registers[0], sum.registers[1]);
  }
  return sum;
}

class Finder {
 public:
  Finder(std::span<const uint32_t> before, std::span<const uint32_t> loop)
      : before_(before), loop_(loop) {}

  std::optional<BlockLoop> Find() {
    if (loop_.size() < 2 || loop_.size() > kMaxLoop) {
      return std::nullopt;
    }
    for (const uint32_t word : loop_) {
      const Memory memory = MemoryOf(word);
      if (memory.updates) {
        written_.set(A(word));
      }
      const int reg =
          memory.size ? (memory.stores ? -1 : memory.reg) : ResultOf(word);
      if (reg >= 0) {
        written_.set(reg);
      }
    }
    for (int reg = 0; reg < kRegisters; reg++) {
      values_[reg] = {.kind = Value::kSum, .registers = {reg, -1}};
    }
    for (at_ = 0; at_ + 1 < loop_.size(); at_++) {
      if (!Step(loop_[at_])) {
        return std::nullopt;
      }
    }
    if (at_ < skipped_until_ || !FindEnd(loop_[at_]) || !FindCarried() ||
        !FindMoved()) {
      return std::nullopt;
    }
    found_.instructions = uint32_t(loop_.size());
    return std::move(found_);
  }

 private:
  struct Access {
    Value address;
    Value value;
    uint32_t size;
    int reg;       // -1 for dcbz.
    bool certain;  // Not if a branch may skip it.
  };
  struct Compare {
    Value left, right;
    bool is_signed = false;
    bool known = false;
  };

  static uint32_t A(uint32_t word) { return (word >> 16) & 31; }
  static uint32_t B(uint32_t word) { return (word >> 11) & 31; }
  static uint32_t D(uint32_t word) { return (word >> 21) & 31; }
  static int32_t Displacement(uint32_t word) {
    const uint32_t primary = word >> 26;
    return int16_t(primary == 58 || primary == 62 ? word & 0xFFFC : word);
  }

  struct Memory {
    uint32_t size = 0;  // 0 if it is none of these.
    int reg = -1;
    bool stores = false;
    bool indexed = false;
    bool updates = false;
    bool aligned = false;  // Whether the address has to be for this to be it.
  };
  static Memory MemoryOf(uint32_t word) {
    const int r = int(D(word));
    const int f = r + kFloat;
    const int v = r + kVector;
    const int v128 = int(D(word) | (word << 3 & 0x60)) + kVector;
    switch (ppc::LookupOpcode(word)) {
#define XE_LOADS(size, l, lu, lx, lux, s, su, sx, sux) \
  case PPCOpcode::l:                                   \
    return {size, r};                                  \
  case PPCOpcode::lu:                                  \
    return {size, r, false, false, true};              \
  case PPCOpcode::lx:                                  \
    return {size, r, false, true};                     \
  case PPCOpcode::lux:                                 \
    return {size, r, false, true, true};               \
  case PPCOpcode::s:                                   \
    return {size, r, true};                            \
  case PPCOpcode::su:                                  \
    return {size, r, true, false, true};               \
  case PPCOpcode::sx:                                  \
    return {size, r, true, true};                      \
  case PPCOpcode::sux:                                 \
    return {size, r, true, true, true};
      XE_LOADS(1, lbz, lbzu, lbzx, lbzux, stb, stbu, stbx, stbux)
      XE_LOADS(2, lhz, lhzu, lhzx, lhzux, sth, sthu, sthx, sthux)
      XE_LOADS(4, lwz, lwzu, lwzx, lwzux, stw, stwu, stwx, stwux)
      XE_LOADS(8, ld, ldu, ldx, ldux, std, stdu, stdx, stdux)
#undef XE_LOADS
      case PPCOpcode::lfd:
        return {8, f};
      case PPCOpcode::lfdu:
        return {8, f, false, false, true};
      case PPCOpcode::stfd:
        return {8, f, true};
      case PPCOpcode::stfdu:
        return {8, f, true, false, true};
      // The left ones move a whole vector if the address is aligned.
      case PPCOpcode::lvx:
      case PPCOpcode::lvxl:
      case PPCOpcode::lvlx:
      case PPCOpcode::lvlxl:
        return {16, v, false, true, false, true};
      case PPCOpcode::stvx:
      case PPCOpcode::stvxl:
      case PPCOpcode::stvlx:
      case PPCOpcode::stvlxl:
        return {16, v, true, true, false, true};
      case PPCOpcode::lvx128:
      case PPCOpcode::lvxl128:
      case PPCOpcode::lvlx128:
      case PPCOpcode::lvlxl128:
        return {16, v128, false, true, false, true};
      case PPCOpcode::stvx128:
      case PPCOpcode::stvxl128:
      case PPCOpcode::stvlx128:
      case PPCOpcode::stvlxl128:
        return {16, v128, true, true, false, true};
      default:
        return {};
    }
  }

  // The register that an instruction other than a load or store writes.
  static int ResultOf(uint32_t word) {
    switch (ppc::LookupOpcode(word)) {
      case PPCOpcode::addi:
      case PPCOpcode::addis:
      case PPCOpcode::addic:
      case PPCOpcode::addicx:
      case PPCOpcode::addx:
        return int(D(word));
      case PPCOpcode::orx:
      case PPCOpcode::xorx:
      case PPCOpcode::rldicrx:
        return int(A(word));
      default:
        return -1;
    }
  }

  // The value of a register now. A number if the code in front of the loop sets
  // it to one: then the stream checks that it has it.
  Value Read(int reg) {
    if (!set_[reg]) {
      read_.set(reg);
      if (reg < kFloat && !written_[reg]) {
        for (size_t i = before_.size(); i-- > 0;) {
          if (before_[i] >> 16 == (14u << 10 | uint32_t(reg) << 5)) {
            const int32_t number = int16_t(before_[i]);
            const std::pair<uint32_t, int32_t> guess(OffsetOf(reg), number);
            if (std::ranges::find(found_.expected, guess) ==
                found_.expected.end()) {
              found_.expected.push_back(guess);
            }
            return Number(number);
          }
        }
      }
    }
    return values_[reg];
  }
  void Write(int reg, const Value& value) {
    if (at_ < skipped_until_) {
      // It may keep what an earlier instruction or round left in it.
      values_[reg] = {};
      if (!set_[reg]) {
        uncertain_.set(reg);
      }
      return;
    }
    values_[reg] = value;
    set_.set(reg);
  }
  Value Address(uint32_t word, const Memory& memory) {
    const Value offset =
        memory.indexed ? Read(int(B(word))) : Number(Displacement(word));
    return A(word) || memory.updates ? Add(Read(int(A(word))), offset) : offset;
  }

  bool Step(uint32_t word) {
    if (const Memory memory = MemoryOf(word); memory.size) {
      return StepMemory(word, memory);
    }
    const uint32_t a = A(word), b = B(word), d = D(word);
    switch (ppc::LookupOpcode(word)) {
      case PPCOpcode::dcbt:
      case PPCOpcode::dcbtst:
      case PPCOpcode::dcbf:
      case PPCOpcode::dcbst:
        return true;
      case PPCOpcode::dcbz:
      case PPCOpcode::dcbz128: {
        const Value address = Address(word, {.indexed = true});
        accesses_.push_back({address, {}, kLine, -1, at_ >= skipped_until_});
        return address.kind == Value::kSum;
      }
      case PPCOpcode::addi:
        Write(d, a ? Add(Read(a), Number(Displacement(word)))
                   : Number(Displacement(word)));
        return true;
      case PPCOpcode::addis:
        Write(d, a ? Add(Read(a), Number(int32_t(word << 16)))
                   : Number(int32_t(word << 16)));
        return true;
      case PPCOpcode::addic:
      case PPCOpcode::addicx: {
        // The carry comes from the last round.
        if (at_ < skipped_until_) {
          return false;
        }
        const Value sum = Add(Read(a), Number(Displacement(word)));
        Write(d, sum);
        if (word >> 26 == 13) {
          SetCompare(0, {sum, Number(0), true, true});
        }
        return true;
      }
      case PPCOpcode::addx:
        if (word & 0x401) {
          return false;
        }
        Write(d, Add(Read(a), Read(b)));
        return true;
      case PPCOpcode::orx:
        // Not the hints for the thread priority.
        if (word & 1 || d != b || (d == a && d != 0)) {
          return false;
        }
        Write(a, Read(d));
        return true;
      case PPCOpcode::xorx:
        if (word & 1 || d != b) {
          return false;
        }
        Write(a, Number(0));
        return true;
      case PPCOpcode::rldicrx: {
        // sldi, usually of a mask that has a bit for every round.
        const uint32_t shift = b | (word << 4 & 0x20);
        const uint32_t end = (word >> 6 & 31) | (word & 0x20);
        if (word & 1 || a != d || end != 63 - shift) {
          return false;
        }
        Value value = Read(d);
        if (value.IsAddedTo(int(d)) && !value.number) {
          value.kind = Value::kShifted;
        }
        if (value.kind == Value::kShifted && value.registers[0] == int(d)) {
          value.number += shift;
        } else {
          value = {};
        }
        Write(a, value);
        return true;
      }
      case PPCOpcode::cmp:
      case PPCOpcode::cmpi:
      case PPCOpcode::cmpl:
      case PPCOpcode::cmpli: {
        if (word & 0x200000) {
          return false;  // 64 bits.
        }
        const uint32_t primary = word >> 26;
        const Value right = primary == 31   ? Read(b)
                            : primary == 11 ? Number(Displacement(word))
                                            : Number(uint16_t(word));
        const bool is_signed =
            primary == 11 || (primary == 31 && !(word & 0x40));
        SetCompare(d >> 2, {Read(a), right, is_signed, true});
        return !cr_uncertain_;
      }
      case PPCOpcode::bcx: {
        // Only over a few instructions that write nothing.
        const uint32_t distance = (word & 0xFFFC) / 4;
        const uint32_t bo = d;
        if (word & 3 || !(bo & 4) || at_ < skipped_until_ || distance < 2 ||
            distance >= loop_.size() - at_) {
          return false;
        }
        const uint32_t field = a >> 2;
        if (!(bo & 16) && !compares_[field].known) {
          cr_read_.set(field);
        }
        skipped_until_ = at_ + distance;
        return true;
      }
      default:
        return false;
    }
  }

  void SetCompare(uint32_t field, const Compare& compare) {
    if (at_ < skipped_until_) {
      cr_uncertain_ = true;
    }
    compares_[field] = compare;
  }

  bool StepMemory(uint32_t word, const Memory& memory) {
    const Value address = Address(word, memory);
    if (address.kind != Value::kSum) {
      return false;
    }
    if (memory.stores) {
      if (at_ < skipped_until_) {
        return false;
      }
      if (!set_[memory.reg]) {
        read_.set(memory.reg);
      }
      accesses_.push_back(
          {address, values_[memory.reg], memory.size, memory.reg, true});
    }
    if (memory.aligned) {
      aligned_.push_back(address);
    }
    if (memory.updates) {
      Write(int(A(word)), address);
      if (!memory.stores && int(A(word)) == memory.reg) {
        return false;
      }
    }
    if (!memory.stores) {
      loads_.push_back({address, {}, memory.size, memory.reg, true});
      Value value = address;
      value.kind = Value::kLoaded;
      value.size = memory.size;
      Write(memory.reg, value);
    }
    return true;
  }

  // The branch back.
  bool FindEnd(uint32_t word) {
    if (ppc::LookupOpcode(word) != PPCOpcode::bcx || word & 3) {
      return false;
    }
    const uint32_t bo = D(word), bi = A(word);
    if ((bo & 0x16) == 0x10) {
      // bdnz: goes on while the counter is at least 1.
      const uint32_t ctr = uint32_t(offsetof(PPCContext, ctr));
      found_.counter = {{ctr, BlockLoop::kNone}, ~0u};
      found_.limit = {.offset = 1};
      found_.step = -1;
      found_.added.emplace_back(ctr, -1);
      return true;
    }
    const Compare& compare = compares_[bi >> 2];
    if ((bo & 0x14) != 4 || !compare.known ||
        compare.left.kind != Value::kSum || compare.right.kind != Value::kSum) {
      return false;
    }
    Value counter = compare.left, limit = compare.right;
    if (!IsSteady(counter) || !IsSteady(limit)) {
      return false;
    }
    int64_t step = StepOf(counter);
    bool swapped = false;
    if (!step) {
      std::swap(counter, limit);
      step = StepOf(counter);
      swapped = true;
    }
    if (!step || step != int32_t(step) || StepOf(limit)) {
      return false;
    }
    const bool if_set = bo & 8;
    uint32_t bit = bi & 3;  // LT, GT or EQ, of the counter to the limit.
    if (bit == 3) {
      return false;
    }
    if (bit == 2) {
      if (if_set) {
        return false;
      }
      found_.until = BlockLoop::Until::kEqualsLimit;
    } else {
      bit ^= uint32_t(swapped);
      // Goes on while greater or while less, or equal too if the other is not
      // set.
      const bool greater = (bit == 1) == if_set;
      if (greater != (step < 0)) {
        return false;
      }
      found_.until =
          if_set ? BlockLoop::Until::kAtLimit : BlockLoop::Until::kPastLimit;
    }
    found_.counter = SumOf(counter);
    found_.limit = SumOf(limit);
    found_.step = int32_t(step);
    found_.is_signed = compare.is_signed;
    return true;
  }

  // Whether the registers in the sum only change by numbers.
  bool IsSteady(const Value& value) const {
    return std::ranges::all_of(value.registers, [this](int reg) {
      return reg < 0 || !set_[reg] || values_[reg].IsAddedTo(reg);
    });
  }
  // How much the sum changes from round to round then.
  int64_t StepOf(const Value& value) const {
    int64_t step = 0;
    for (int reg : value.registers) {
      step += reg >= 0 ? values_[reg].number : 0;
    }
    return step;
  }
  static BlockLoop::Sum SumOf(const Value& value) {
    BlockLoop::Sum sum;
    for (int i = 0; i < 2; i++) {
      if (value.registers[i] >= 0) {
        sum.registers[i] = OffsetOf(value.registers[i]);
      }
    }
    sum.offset = uint32_t(value.number);
    return sum;
  }

  // Every register has to be set again by each round, whatever it was, or go on
  // from its value in a way that is known.
  bool FindCarried() {
    if (cr_uncertain_) {
      return false;
    }
    for (int field = 0; field < 8; field++) {
      if (cr_read_[field] && compares_[field].known) {
        return false;
      }
    }
    for (int reg = 0; reg < kRegisters; reg++) {
      if (uncertain_[reg]) {
        return false;
      }
      if (!set_[reg] || !read_[reg]) {
        continue;
      }
      const Value& value = values_[reg];
      if (reg < kFloat && value.IsAddedTo(reg)) {
        if (value.number != int32_t(value.number)) {
          return false;
        }
        if (value.number) {
          found_.added.emplace_back(OffsetOf(reg), int32_t(value.number));
        }
      } else if (reg < kFloat && value.kind == Value::kShifted &&
                 value.registers[0] == reg) {
        found_.shifted.emplace_back(OffsetOf(reg), uint32_t(value.number));
      } else {
        return false;
      }
    }
    return true;
  }

  // What a round writes and from where.
  bool FindMoved() {
    if (accesses_.empty()) {
      return false;
    }
    const Value& target = accesses_[0].address;
    const int64_t stride = StepOf(target);
    if (!IsSteady(target) || stride <= 0 || stride > kMaxStride) {
      return false;
    }
    const bool only_lines = std::ranges::all_of(
        accesses_, [](const Access& access) { return access.reg < 0; });
    int64_t first = INT64_MAX;
    for (const Access& access : accesses_) {
      if (!access.address.SameRegisters(target)) {
        return false;
      }
      if (only_lines || access.reg >= 0) {
        first = std::min(first, access.address.number);
      }
    }

    // The access that writes each byte last.
    std::vector<int> last(stride, -1);
    for (size_t i = 0; i < accesses_.size(); i++) {
      const Access& access = accesses_[i];
      const int64_t begin = access.address.number - first;
      if (begin < 0) {
        return false;
      }
      if (access.reg < 0) {
        found_.target_alignment = kLine - 1;
        if (begin % kLine) {
          return false;
        }
        if (begin >= stride) {
          // Of a later round, which writes all of it.
          if (begin > kMaxStride) {
            return false;
          }
          found_.kept_rounds = std::max(
              found_.kept_rounds, uint32_t((begin + kLine - 1) / stride - 1));
          ahead_ = true;
          continue;
        }
      }
      if (begin + access.size > stride) {
        return false;
      }
      std::fill_n(last.begin() + begin, access.size,
                  access.certain ? int(i) : -1);
    }

    // All of it has to come from the same distance or the same register.
    bool copies = false, fills = false;
    Value source;
    for (int64_t at = 0; at < stride; at++) {
      if (last[at] < 0) {
        return false;
      }
      const Access& access = accesses_[last[at]];
      const int64_t begin = access.address.number - first;
      if (access.reg >= 0 && access.value.kind == Value::kLoaded) {
        if (fills || access.value.size < access.size) {
          return false;
        }
        // Where the first byte of the round is from.
        Value from = access.value;
        from.number += from.size - access.size - begin;
        if (!copies) {
          source = from;
          copies = true;
        } else if (!from.SameRegisters(source) ||
                   from.number != source.number) {
          return false;
        }
        continue;
      }
      // Only registers that the loop doesn't write, and lines.
      if (copies || (access.reg >= 0 && set_[access.reg])) {
        return false;
      }
      const uint32_t reg =
          access.reg < 0 ? BlockLoop::kNone : OffsetOf(access.reg);
      if (!fills) {
        found_.fill_register = reg;
        found_.fill_size = access.reg < 0 ? 16 : access.size;
        fills = true;
      } else if (found_.fill_register != reg ||
                 (access.reg >= 0 && found_.fill_size != access.size)) {
        return false;
      }
      if (begin % found_.fill_size) {
        return false;
      }
    }
    if (ahead_ && only_lines) {
      return false;
    }

    // Other loads may be from a device or from memory that isn't there.
    for (const Access& load : loads_) {
      const int64_t begin = load.address.number - source.number;
      if (!copies || !load.address.SameRegisters(source) || begin < 0 ||
          begin + load.size > stride) {
        return false;
      }
    }

    // The vector instructions take the address for aligned.
    for (const Value& address : aligned_) {
      if (address.SameRegisters(target) && !((address.number - first) & 15)) {
        found_.target_alignment |= 15;
      } else if (copies && address.SameRegisters(source) &&
                 !((address.number - source.number) & 15)) {
        found_.source_alignment |= 15;
      } else {
        return false;
      }
    }
    if ((found_.target_alignment | found_.source_alignment) & stride) {
      return false;
    }
    if (copies) {
      if (!IsSteady(source) || StepOf(source) != stride) {
        return false;
      }
      found_.source = SumOf(source);
    }
    found_.stride = uint32_t(stride);
    found_.target = SumOf(target);
    found_.target.offset = uint32_t(first);
    return true;
  }

  std::span<const uint32_t> before_;
  std::span<const uint32_t> loop_;
  size_t at_ = 0;
  size_t skipped_until_ = 0;  // A branch may go there.
  std::array<Value, kRegisters> values_;
  std::bitset<kRegisters> written_;    // Anywhere in the loop.
  std::bitset<kRegisters> set_;        // By every round, so far.
  std::bitset<kRegisters> read_;       // Before that.
  std::bitset<kRegisters> uncertain_;  // Not set by every round before that.
  std::array<Compare, 8> compares_;
  std::bitset<8> cr_read_;
  bool cr_uncertain_ = false;
  bool ahead_ = false;
  std::vector<Access> accesses_;  // Stores and dcbz.
  std::vector<Access> loads_;
  std::vector<Value> aligned_;
  BlockLoop found_;
};

uint32_t Evaluate(const BlockLoop::Sum& sum, const uint8_t* context) {
  uint32_t value = sum.offset;
  for (uint32_t reg : sum.registers) {
    if (reg != BlockLoop::kNone) {
      value += *reinterpret_cast<const uint32_t*>(context + reg);
    }
  }
  return value;
}

// How many rounds the loop does after which it goes on.
uint32_t RoundsBeforeLast(const BlockLoop& loop, const uint8_t* context) {
  // Makes a signed comparison unsigned.
  const uint32_t bias = loop.is_signed ? 0x80000000 : 0;
  const uint32_t counter = Evaluate(loop.counter, context) + bias;
  const uint32_t limit = Evaluate(loop.limit, context) + bias;
  const bool down = loop.step < 0;
  const uint32_t step = down ? 0u - uint32_t(loop.step) : uint32_t(loop.step);
  const uint32_t left = down ? counter - limit : limit - counter;
  if (loop.until == BlockLoop::Until::kEqualsLimit) {
    return left % step ? 0 : left / step;
  }
  if (down ? counter < limit : limit < counter) {
    return 0;
  }
  if (loop.until == BlockLoop::Until::kAtLimit) {
    return left / step + (left % step != 0);
  }
  return left / step + (left / step != ~0u);
}

// Where the physical memory is that an address reaches, or the address.
constexpr uint32_t WithoutAlias(uint32_t address) {
  return address < 0xA0000000   ? address
         : address < 0xE0000000 ? address & 0x1FFFFFFF
                                : (address & 0x1FFFFFFF) + 0x1000;
}

// Whether a range is in one piece of host memory and has no registers of
// devices and no entries of the kernel's page table.
bool IsPlainRange(uint32_t begin, uint64_t size) {
  constexpr uint32_t kTableEnd =
      xe::Memory::kKernelPageTableBase + xe::Memory::kKernelPageTableSize;
  const uint64_t end = begin + size;
  return end <= 1ull << 32 &&
         (end <= xe::Memory::kKernelPageTableBase || begin >= kTableEnd) &&
         (end <= 0x7F000000 || begin >= 0x80000000) &&
         (begin >= 0xA0000000 ? (begin ^ uint32_t(end - 1)) >> 29 == 0
                              : end <= 0xA0000000);
}

// Copies, or repeats 64 bytes if `advance` is 0. In steps that don't tear the
// values of the guest, unlike memcpy.
void Move(uint8_t* to, const uint8_t* from, size_t size, size_t advance) {
  for (; size >= 64; size -= 64, to += 64, from += advance) {
    std::memcpy(to, from, 64);
  }
  for (; size >= 8; size -= 8, to += 8, from += 8) {
    std::memcpy(to, from, 8);
  }
  for (; size; size--) {
    *to++ = *from++;
  }
}

}  // namespace

std::optional<BlockLoop> FindBlockLoop(std::span<const uint32_t> before,
                                       std::span<const uint32_t> loop) {
  return Finder(before, loop).Find();
}

bool RunBlockLoop(const BlockLoop& loop, PPCContext* ppc_context) {
  auto* context = reinterpret_cast<uint8_t*>(ppc_context);
  const uint32_t all = RoundsBeforeLast(loop, context);
  const uint32_t target = Evaluate(loop.target, context);
  // With the last round.
  const uint64_t size = (uint64_t(all) + 1) * loop.stride;
  // User mode has page tables of its own, so its ranges can be in pieces.
  if (all <= loop.kept_rounds || target & loop.target_alignment ||
      !IsPlainRange(target, size) ||
      ppc_context->virtual_membase !=
          ppc_context->processor->memory()->virtual_membase()) {
    return false;
  }
  for (const auto& [reg, value] : loop.expected) {
    if (*reinterpret_cast<int64_t*>(context + reg) != value) {
      return false;
    }
  }
  uint8_t* to = ppc_context->TranslateVirtual<uint8_t*>(target);
  const uint8_t* from;
  uint8_t fill[64] = {};
  if (loop.fill_size) {
    from = fill;
    if (loop.fill_register != BlockLoop::kNone) {
      // Vectors are little endian words.
      const uint32_t swap = loop.fill_size == 16 ? 3 : loop.fill_size - 1;
      for (uint32_t i = 0; i < 16; i++) {
        fill[i] =
            context[loop.fill_register + ((i & (loop.fill_size - 1)) ^ swap)];
      }
      std::memcpy(fill + 16, fill, 16);
      std::memcpy(fill + 32, fill, 32);
    }
  } else {
    const uint32_t source = Evaluate(loop.source, context);
    const uint32_t a = WithoutAlias(source), b = WithoutAlias(target);
    if (source & loop.source_alignment || !IsPlainRange(source, size) ||
        (a < b ? b - a : a - b) < size) {
      return false;
    }
    from = ppc_context->TranslateVirtual<uint8_t*>(source);
  }

  // Moves this much before it looks for a preemption.
  const uint32_t chunk = std::max(0x8000 / loop.stride, 1u);
  const uint32_t rounds = all - loop.kept_rounds;
  uint32_t done = 0;
  bool stops;
  do {
    const uint32_t count = std::min(rounds - done, chunk);
    const size_t bytes = size_t(count) * loop.stride;
    Move(to, from, bytes, loop.fill_size ? 0 : 64);
    to += bytes;
    from += loop.fill_size ? 0 : bytes;
    done += count;
    stops = *static_cast<volatile uint8_t*>(&ppc_context->preempt_requested);
  } while (done != rounds && !stops);

  for (const auto& [reg, step] : loop.added) {
    *reinterpret_cast<uint64_t*>(context + reg) +=
        uint64_t(int64_t(step) * done);
  }
  for (const auto& [reg, shift] : loop.shifted) {
    const uint64_t distance = uint64_t(shift) * done;
    auto& value = *reinterpret_cast<uint64_t*>(context + reg);
    value = distance < 64 ? value << distance : 0;
  }
  return stops;
}

}  // namespace ppc
}  // namespace cpu
}  // namespace xe
