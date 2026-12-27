/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/base/platform.h"
#if XE_ARCH_ARM64
#include "xenia/cpu/backend/interpreter_streams.h"

#include <algorithm>
#include <bitset>
#include <climits>
#include <cstring>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>

#include "xenia/base/assert.h"
#include "xenia/base/cvar.h"
#include "xenia/base/logging.h"
#include "xenia/base/math.h"
#include "xenia/base/memory.h"
#include "xenia/cpu/backend/interpreter_loops.h"
#include "xenia/cpu/backend/interpreter_pieces.h"
#include "xenia/cpu/backend/jit_memory_ios.h"
#include "xenia/cpu/backend/vrsqrte_table.h"
#include "xenia/cpu/ppc/ppc_opcode_info.h"
#include "xenia/cpu/processor.h"
#include "xenia/memory.h"

DECLARE_bool(ignore_trap_instructions);

namespace xe::cpu::backend {

using namespace pieces;

namespace {

constexpr uint32_t kCodeBegin = 0x80000000, kCodeEnd = 0xA0000000;
constexpr uint32_t kEntryMask = kCodeEnd - kCodeBegin - 1;
constexpr bool IsCovered(uint32_t pc) {
  return pc >= kCodeBegin && pc < kCodeEnd;
}
constexpr size_t kStreamsSize = 0x20000000;
constexpr size_t kEntriesSize = kCodeEnd - kCodeBegin;
constexpr size_t kAddressesSize = kStreamsSize / 8 * sizeof(uint32_t);

// The start of the streams. Offset 0 is the stream of everything that has not
// been translated.
struct Head {
  Piece* missing;
  const uint32_t* addresses;
  const void* vrsqrte_table;  // For vrsqrtefp.
};
static_assert(sizeof(Head) == 24);

constexpr uint32_t kMaxInstructions = 4096;
// A load across two host pages of 16 KB takes about 30 cycles (measured on an
// M4 Pro), and pieces may read two operands at once. So no item lies across
// two.
constexpr uint32_t kStreamPage = 16 * 1024;
constexpr int kMaxPiece = 16;
constexpr int kMaxCopied = 25;
// A branch that far ahead is still in the same function.
constexpr uint32_t kMaxForward = 0x4000;
// How far in front of a loop to look for the constants it uses.
constexpr int kMaxBeforeLoop = 64;

constexpr uint32_t kEieio = 0x7C0006AC;
constexpr uint32_t kImport = 0x44000042;  // sc 2
// db16cyc and the hint for a low thread priority.
constexpr bool IsDelay(uint32_t word) {
  return word == 0x7FFFFB78 || word == 0x7C210B78;
}

// What a piece costs, less one for every load or store it saves.
constexpr int kPieceCost = 8;

struct Guest {
  uint32_t pc;
  uint32_t word;
  PPCOpcode op = PPCOpcode::kInvalid;
  uint32_t flags = 0;
  Form form;
  // Registers: r 0-31, f 32-63, v 64-191, or -1. As in kRegisterA and so on.
  int32_t reads[4] = {-1, -1, -1, -1};
  int32_t write = -1;
  // How to get the operand without loading it, or 0, or kFarAway.
  int8_t sources[4] = {};
  // The registers of the last results before it: r, f and v.
  int32_t carried[3] = {-1, -1, -1};
  // The instruction that wrote the CR field of the bit it reads.
  int32_t cr_writer = -1;
  bool leader = false;  // Reached from more than the instruction before it.
  bool copied = false;  // From a called function.
  uint8_t cr_reads = 0;
  uint8_t cr_writes = 0;
  // How many instructions later the result and the CR field are not needed any
  // more, or -1.
  int8_t dead_after = -1;
  int8_t cr_dead_after = -1;
};
constexpr int8_t kFarAway = -1;

int RegisterClass(int32_t reg) { return reg < 32 ? 0 : reg < 64 ? 1 : 2; }

uint32_t RegisterOffset(int32_t reg) {
  if (reg < 32) {
    return uint32_t(offsetof(PPCContext, r) + reg * 8);
  }
  if (reg < 64) {
    return uint32_t(offsetof(PPCContext, f) + (reg - 32) * 8);
  }
  return uint32_t(offsetof(PPCContext, v) + (reg - 64) * 16);
}

uint32_t ReadCode(const PPCContext* context, uint32_t pc) {
  return xe::load_and_swap<uint32_t>(context->TranslateVirtual(pc));
}

bool IsCommitted(const PPCContext* context, uint32_t pc) {
  auto* heap = context->processor->memory()->LookupHeap(pc);
  return heap && heap->IsPageCommitted(pc);
}

uint32_t BranchTarget(uint32_t pc, uint32_t word) {
  int32_t offset =
      (word >> 26) == 18 ? int32_t(word << 6) >> 6 : int32_t(int16_t(word));
  return uint32_t(offset & ~3) + ((word & 2) ? 0 : pc);
}

// Functions save and restore registers with a run of std, ld, stfd or lfd.
bool IsSaveOrRestore(uint32_t word) {
  uint32_t primary = word >> 26;
  if (!((word >> 16) & 31)) {
    return false;
  }
  if (primary == 58 || primary == 62) {
    return (word & 3) == 0;
  }
  return primary == 50 || primary == 54;
}
// Whether the second goes on with the next register and the next 8 bytes.
bool Continues(uint32_t previous, uint32_t word) {
  if (!IsSaveOrRestore(word) || word - previous != 0x00200008 ||
      !(word & 0x7FF8)) {
    return false;
  }
  // The load before it may have changed the base.
  return !((word >> 26) == 58 &&
           ((word >> 21) & 31) - 1 == ((word >> 16) & 31));
}

template <int... parts>
const std::vector<Known>& AllOf(std::integer_sequence<int, parts...>) {
  static const std::vector<Known> all = [] {
    std::vector<Known> list;
    list.reserve(kParts * kPiecesPerPart);
    (list.insert(list.end(), Part<parts>().begin(), Part<parts>().end()), ...);
    return list;
  }();
  return all;
}

// Finds pieces by their instructions, one instruction at a time.
class Index {
 public:
  Index() {
    std::unordered_map<uint64_t, const Known*> found;
    for (const Known& known :
         AllOf(std::make_integer_sequence<int, kParts>())) {
      uint64_t key = kStart;
      for (uint32_t i = 0; i < known.count; i++) {
        const Instruction& in = known.instructions[i];
        key = Extend(key, in.op, in.flags, Sources(in.a, in.b, in.c, in.s));
        const Known*& slot = found[key];
        if (i + 1 == known.count) {
          slot = &known;
        }
      }
    }
    slots_.resize(size_t(1) << (64 - std::countl_zero(found.size() * 2 | 1)));
    for (const auto& [key, known] : found) {
      size_t i = key & (slots_.size() - 1);
      while (slots_[i].key) {
        i = (i + 1) & (slots_.size() - 1);
      }
      slots_[i] = {key, known};
    }
  }

  static constexpr uint32_t Sources(uint32_t a, uint32_t b, uint32_t c,
                                    uint32_t s) {
    return a | b << 8 | c << 16 | s << 24;
  }

  // The key of a sequence without instructions. 0 is for empty slots.
  static constexpr uint64_t kStart = 1;

  // The key of a sequence with one more instruction. Only a few bits of an
  // instruction are ever set, so they have to reach all bits of the key: with
  // less, some pairs have the key of an unrelated piece.
  static constexpr uint64_t Extend(uint64_t key, PPCOpcode op, uint32_t flags,
                                   uint32_t sources) {
    key ^= uint64_t(op) << 52 | uint64_t(flags) << 32 | sources;
    key = (key ^ key >> 32) * 0x9E3779B97F4A7C15;
    key = (key ^ key >> 29) * 0xBF58476D1CE4E5B9;
    return key ^ key >> 32;
  }

  // Returns false if no piece starts with the sequence. `known` is null if the
  // sequence is only the start of longer ones.
  bool Find(uint64_t key, const Known*& known) const {
    for (size_t i = key & (slots_.size() - 1); slots_[i].key;
         i = (i + 1) & (slots_.size() - 1)) {
      if (slots_[i].key == key) {
        known = slots_[i].known;
        return true;
      }
    }
    return false;
  }

  // The same piece without looking for a preemption, for a branch back that
  // goes to a copy of its target. Null if there is none.
  const Known* WithoutLoop(const Known& looping) const {
    uint64_t key = kStart;
    for (uint32_t i = 0; i < looping.count; i++) {
      const Instruction& in = looping.instructions[i];
      const uint32_t flags =
          i + 1 == looping.count ? in.flags & ~kLoops : in.flags;
      key = Extend(key, in.op, flags, Sources(in.a, in.b, in.c, in.s));
    }
    const Known* known = nullptr;
    return Find(key, known) ? known : nullptr;
  }

  const Known* Single(PPCOpcode op, uint32_t flags) const {
    const Known* known = nullptr;
    return Find(Extend(kStart, op, flags, 0), known) ? known : nullptr;
  }

 private:
  struct Slot {
    uint64_t key;
    const Known* known;
  };
  std::vector<Slot> slots_;
};

const Index& GetIndex() {
  static const Index index;
  return index;
}

const Head& HeadOf(const uint8_t* streams) {
  return *reinterpret_cast<const Head*>(streams);
}

// The guest address of the instruction at the index in a stream item.
uint32_t AddressOf(const uint8_t* stream, const uint8_t* streams,
                   uint32_t index) {
  uint32_t address = HeadOf(streams).addresses[(stream - streams) / 8];
  if (address & 1) {
    return Load<uint32_t>(streams + (address & ~1u) + index * 4);
  }
  return address + index * 4;
}

uint32_t FloatState(const PPCContext* context) {
  return (context->fpscr.value & 0xF0000003) | uint32_t(context->fpscr_summary)
                                                   << 8;
}
uint32x4_t DenormalMask(const PPCContext* context) {
  return vdupq_n_u32((context->vscr_vec.u32[3] & 0x10000) ? 0x80000000 : ~0u);
}

// Where a branch goes that no function was translated for.
XE_PIECE_CALL uint32_t Missing(XE_PIECE_PARAMETERS) {
  return uint32_t(integer);
}

// Goes to an address outside of the streams.
XE_PIECE_CALL uint32_t Elsewhere(XE_PIECE_PARAMETERS) {
  return Load<uint32_t>(stream + 8);
}

// Runs what has no piece: one instruction, the `sc` of an import or a run of
// delays up to the address in the item.
enum class Special { kPlain, kImport, kDelays };
template <Special special>
XE_PIECE_CALL uint32_t Plain(XE_PIECE_PARAMETERS) {
  auto* c = reinterpret_cast<PPCContext*>(context);
  uint32_t pc = Load<uint32_t>(stream + 8);
  uint32_t operand = Load<uint32_t>(stream + 12);
  if constexpr (special == Special::kDelays) {
    RunDelays(c, pc, operand);
  } else if (!(special == Special::kImport ? CallImport(c, pc)
                                           : InterpretPlain(c, pc, operand))) {
    return Load<uint32_t>(stream + 8) | 1;
  }
  stream += 16;
  if (c->preempt_requested) {
    return AddressOf(stream, streams, 0);
  }
  keep = DenormalMask(c);
  fp_state = FloatState(c);
  [[clang::musttail]] return Load<Piece*>(stream)(XE_PIECE_ARGUMENTS);
}

// Moves consecutive registers from or to consecutive doublewords.
template <PPCOpcode op, uint32_t count>
XE_PIECE_CALL uint32_t Many(XE_PIECE_PARAMETERS) {
  constexpr bool kLoads = op == PPCOpcode::ld || op == PPCOpcode::lfd;
  const uint8_t* item = stream;
  stream += 20;
  Piece* next = LoadEarly<Piece*>(stream);
  uint8_t* registers = context + Load<uint32_t>(item + 8);
  uint32_t address = Load<uint32_t>(context + Load<uint32_t>(item + 12)) +
                     Load<uint32_t>(item + 16);
  uint64_t last = 0;
  if (uint64_t(address) + count * 8 <= low_end) {
    uint8_t* memory = low + address;
    uint8_t* from = kLoads ? memory : registers;
    uint8_t* to = kLoads ? registers : memory;
    uint8x16_t pair = {};
#pragma clang loop unroll(full)
    for (uint32_t i = 0; i + 1 < count; i += 2) {
      pair = vrev64q_u8(LoadGuest<uint8x16_t>(from + i * 8));
      StoreGuest(to + i * 8, pair);
    }
    if constexpr (count & 1) {
      last = __builtin_bswap64(LoadGuest<uint64_t>(from + (count - 1) * 8));
      StoreGuest(to + (count - 1) * 8, last);
    } else {
      last = vgetq_lane_u64(vreinterpretq_u64_u8(pair), 1);
    }
  } else {
#pragma clang loop unroll(full)
    for (uint32_t i = 0; i < count; i++) {
      uint32_t at = address + i * 8;
      uint8_t* memory = (at < low_end ? low : high) + at;
      last = __builtin_bswap64(
          LoadGuest<uint64_t>(kLoads ? memory : registers + i * 8));
      StoreGuest(kLoads ? registers + i * 8 : memory, last);
    }
  }
  if constexpr (op == PPCOpcode::ld) {
    integer = last;
  } else if constexpr (op == PPCOpcode::lfd) {
    real = std::bit_cast<double>(last);
  }
  [[clang::musttail]] return next(XE_PIECE_ARGUMENTS);
}

template <PPCOpcode op, uint32_t... counts>
constexpr std::array<Piece*, sizeof...(counts)> ManyOf(
    std::integer_sequence<uint32_t, counts...>) {
  return {&Many<op, counts + 3>...};
}
constexpr int kMinMany = 3;

// Runs from kMinMany to kMaxPiece long.
Piece* FindMany(PPCOpcode op, uint32_t count) {
  using Counts = std::make_integer_sequence<uint32_t, kMaxPiece - kMinMany + 1>;
  static constexpr auto kLoads = ManyOf<PPCOpcode::ld>(Counts());
  static constexpr auto kStores = ManyOf<PPCOpcode::std>(Counts());
  static constexpr auto kFloatLoads = ManyOf<PPCOpcode::lfd>(Counts());
  static constexpr auto kFloatStores = ManyOf<PPCOpcode::stfd>(Counts());
  const auto& pieces = op == PPCOpcode::ld    ? kLoads
                       : op == PPCOpcode::std ? kStores
                       : op == PPCOpcode::lfd ? kFloatLoads
                                              : kFloatStores;
  return pieces[count - kMinMany];
}

// Goes on with another item of the function.
XE_PIECE_CALL uint32_t Continue(XE_PIECE_PARAMETERS) {
  stream += Load<int32_t>(stream + 8);
  [[clang::musttail]] return Load<Piece*>(stream)(XE_PIECE_ARGUMENTS);
}

constexpr uint32_t kContinueSize = 12;
// A branch out of the function, or Elsewhere.
constexpr uint32_t kExitSize = 12;

// What decides whether to look at a BlockLoop any further, behind the address
// of EnterLoop. It has to be cheap, as most loops have few rounds.
struct LoopEntry {
  // The distance to the limit is the sum of these less the sum of those, plus
  // a number.
  uint32_t plus[2];
  uint32_t minus[2];
  uint32_t offset;
  uint32_t least;  // The usual code is faster if it is less than this.
  uint32_t loop;   // Where the LoopItem is, from the address of EnterLoop.
};
constexpr uint32_t kLoopEntrySize = 8 + sizeof(LoopEntry);

// A BlockLoop in a stream. After it come the expected values, the additions and
// the shifts, two words each.
struct LoopItem {
  uint32_t stride;
  uint32_t chunk;  // How many rounds to do before looking for a preemption.
  BlockLoop::Sum target;
  BlockLoop::Sum source;
  BlockLoop::Sum counter;
  BlockLoop::Sum limit;
  int32_t step;
  BlockLoop::Until until;
  uint32_t bias;  // Makes a signed comparison unsigned.
  uint32_t fill_size;
  uint32_t fill_register;
  uint32_t target_alignment;
  uint32_t source_alignment;
  uint32_t kept_rounds;
  uint32_t expected, added, shifted;  // How many of each.
};
constexpr uint32_t kLoopChunk = 0x8000;
// How many rounds run as usual before the first look at the registers, so that
// loops of few rounds don't pay for it.
constexpr uint32_t kUsualRounds = 3;
// RunLoop takes about as long as this many instructions of the loop.
constexpr uint32_t kLoopCost = 16;

XE_PIECE_INLINE uint32_t Evaluate(const BlockLoop::Sum& sum,
                                  const uint8_t* context) {
  uint32_t value = sum.offset;
  for (uint32_t reg : sum.registers) {
    if (reg != BlockLoop::kNone) {
      value += Load<uint32_t>(context + reg);
    }
  }
  return value;
}

// How many rounds the loop does after which it goes on.
XE_PIECE_INLINE uint32_t RoundsBeforeLast(const LoopItem& loop,
                                          const uint8_t* context) {
  const uint32_t counter = Evaluate(loop.counter, context) + loop.bias;
  const uint32_t limit = Evaluate(loop.limit, context) + loop.bias;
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
XE_PIECE_INLINE bool IsPlainRange(uint32_t begin, uint64_t size,
                                  uint32_t low_end) {
  constexpr uint32_t kTableEnd =
      Memory::kKernelPageTableBase + Memory::kKernelPageTableSize;
  const uint64_t end = begin + size;
  return end <= (begin < low_end ? low_end : 1ull << 32) &&
         (end <= Memory::kKernelPageTableBase || begin >= kTableEnd) &&
         (end <= 0x7F000000 || begin >= 0x80000000) &&
         (begin >= 0xA0000000 || end <= 0xA0000000) &&
         ((begin ^ uint32_t(end - 1)) >> 29 == 0 || begin < 0xA0000000);
}

XE_PIECE_INLINE void CopyRounds(uint8_t* to, const uint8_t* from, size_t size) {
  for (; size >= 64; size -= 64, to += 64, from += 64) {
    const uint8x16_t a = vld1q_u8(from), b = vld1q_u8(from + 16),
                     c = vld1q_u8(from + 32), d = vld1q_u8(from + 48);
    vst1q_u8(to, a);
    vst1q_u8(to + 16, b);
    vst1q_u8(to + 32, c);
    vst1q_u8(to + 48, d);
  }
#pragma clang loop vectorize(disable) unroll(disable)
  for (; size >= 8; size -= 8, to += 8, from += 8) {
    StoreGuest(to, LoadGuest<uint64_t>(from));
  }
#pragma clang loop vectorize(disable) unroll(disable)
  for (; size; size--, to++, from++) {
    StoreGuest(to, LoadGuest<uint8_t>(from));
  }
}
XE_PIECE_INLINE void FillRounds(uint8_t* to, uint8x16_t value, size_t size) {
  for (; size >= 64; size -= 64, to += 64) {
    vst1q_u8(to, value);
    vst1q_u8(to + 16, value);
    vst1q_u8(to + 32, value);
    vst1q_u8(to + 48, value);
  }
  // The value repeats at least every 16 bytes.
#pragma clang loop vectorize(disable) unroll(disable)
  for (; size >= 16; size -= 16, to += 16) {
    vst1q_u8(to, value);
  }
#pragma clang loop vectorize(disable) unroll(disable)
  for (; size; size--, to++, value = vextq_u8(value, value, 1)) {
    StoreGuest(to, vgetq_lane_u8(value, 0));
  }
}
// What a fill writes, in the order of memory.
XE_PIECE_INLINE uint8x16_t FillValue(const LoopItem& loop,
                                     const uint8_t* context) {
  if (loop.fill_register == BlockLoop::kNone) {
    return vdupq_n_u8(0);
  }
  const uint8_t* reg = context + loop.fill_register;
  if (loop.fill_size == 16) {
    return vrev32q_u8(Load<uint8x16_t>(reg));
  }
  const uint64_t value = Load<uint64_t>(reg);
  switch (loop.fill_size) {
    case 1:
      return vdupq_n_u8(uint8_t(value));
    case 2:
      return vreinterpretq_u8_u16(vdupq_n_u16(__builtin_bswap16(value)));
    case 4:
      return vreinterpretq_u8_u32(vdupq_n_u32(__builtin_bswap32(value)));
    default:
      return vreinterpretq_u8_u64(vdupq_n_u64(__builtin_bswap64(value)));
  }
}

// Does the first rounds of a loop that only copies or fills memory, if the
// registers have what it takes for that. The items behind it do the others.
XE_PIECE_CALL uint32_t RunLoop(XE_PIECE_PARAMETERS) {
  const uint8_t* item = stream;
  const uint8_t* words =
      item + reinterpret_cast<const LoopEntry*>(item + 8)->loop;
  const LoopItem& loop = *reinterpret_cast<const LoopItem*>(words);
  words += sizeof(LoopItem);
  stream += kLoopEntrySize;
  const uint32_t all = RoundsBeforeLast(loop, context);
  const uint32_t target = Evaluate(loop.target, context);
  bool possible = all > loop.kept_rounds && !(target & loop.target_alignment);
  for (uint32_t i = 0; i < loop.expected; i++, words += 8) {
    possible &= Load<uint64_t>(context + Load<uint32_t>(words)) ==
                uint64_t(int64_t(Load<int32_t>(words + 4)));
  }
  // With the last round.
  const uint64_t size = (uint64_t(all) + 1) * loop.stride;
  if (!possible || !IsPlainRange(target, size, low_end)) {
    [[clang::musttail]] return Load<Piece*>(stream)(XE_PIECE_ARGUMENTS);
  }
  uint8_t* to = (target < low_end ? low : high) + target;
  const uint8_t* from = nullptr;
  uint8x16_t value = {};
  if (loop.fill_size) {
    value = FillValue(loop, context);
  } else {
    const uint32_t source = Evaluate(loop.source, context);
    const uint32_t a = WithoutAlias(source), b = WithoutAlias(target);
    if (source & loop.source_alignment ||
        !IsPlainRange(source, size, low_end) ||
        (a < b ? b - a : a - b) < size) {
      [[clang::musttail]] return Load<Piece*>(stream)(XE_PIECE_ARGUMENTS);
    }
    from = (source < low_end ? low : high) + source;
  }

  const uint32_t rounds = all - loop.kept_rounds;
  uint32_t done = 0;
  bool stops;
  do {
    const uint32_t count = std::min(rounds - done, loop.chunk);
    const size_t bytes = size_t(count) * loop.stride;
    if (from) {
      CopyRounds(to, from, bytes);
      from += bytes;
    } else {
      FillRounds(to, value, bytes);
    }
    to += bytes;
    done += count;
    stops = __atomic_load_n(
        &reinterpret_cast<PPCContext*>(context)->preempt_requested,
        __ATOMIC_RELAXED);
  } while (done != rounds && !stops);

  for (uint32_t i = 0; i < loop.added; i++, words += 8) {
    uint8_t* reg = context + Load<uint32_t>(words);
    StoreGuest(reg, Load<uint64_t>(reg) +
                        uint64_t(int64_t(Load<int32_t>(words + 4)) * done));
  }
  for (uint32_t i = 0; i < loop.shifted; i++, words += 8) {
    uint8_t* reg = context + Load<uint32_t>(words);
    const uint64_t distance = uint64_t(Load<uint32_t>(words + 4)) * done;
    StoreGuest(reg, distance < 64 ? Load<uint64_t>(reg) << distance : 0);
  }
  if (stops) {
    return AddressOf(item, streams, 0);
  }
  [[clang::musttail]] return Load<Piece*>(stream)(XE_PIECE_ARGUMENTS);
}

// Comes before a round of a loop that only copies or fills memory. Goes to
// RunLoop if enough of them are left.
template <int plus, int minus>
XE_PIECE_CALL uint32_t EnterLoop(XE_PIECE_PARAMETERS) {
  const LoopEntry& entry = *reinterpret_cast<const LoopEntry*>(stream + 8);
  uint32_t left = entry.offset;
  for (int i = 0; i < plus; i++) {
    left += Load<uint32_t>(context + entry.plus[i]);
  }
  for (int i = 0; i < minus; i++) {
    left -= Load<uint32_t>(context + entry.minus[i]);
  }
  if (left >= entry.least) {
    [[clang::musttail]] return RunLoop(XE_PIECE_ARGUMENTS);
  }
  stream += kLoopEntrySize;
  [[clang::musttail]] return Load<Piece*>(stream)(XE_PIECE_ARGUMENTS);
}
constexpr Piece* kEnterLoop[3][3] = {
    {&EnterLoop<0, 0>, &EnterLoop<0, 1>, &EnterLoop<0, 2>},
    {&EnterLoop<1, 0>, &EnterLoop<1, 1>, &EnterLoop<1, 2>},
    {&EnterLoop<2, 0>, &EnterLoop<2, 1>, &EnterLoop<2, 2>}};

void Identify(Guest& guest) {
  uint64_t identity = InterpreterStreams::Identify(guest.word);
  guest.op = PPCOpcode(uint32_t(identity));
  guest.flags = uint32_t(identity >> 32);
}

Guest ReadGuest(const PPCContext* context, uint32_t pc) {
  Guest guest{pc, ReadCode(context, pc)};
  Identify(guest);
  return guest;
}

// The code of a small function that is copied into its caller.
struct Straight {
  std::vector<Guest> code;
  std::vector<std::pair<uint32_t, uint32_t>> ranges;
};

// Reads the function at the address if it only goes straight to its return.
std::optional<Straight> ReadStraight(const PPCContext* context, uint32_t pc,
                                     bool linked) {
  Straight straight;
  straight.ranges.emplace_back(pc, pc);
  uint32_t page = ~0u;
  for (int steps = 0; steps < kMaxCopied; steps++) {
    if (pc >> 12 != page) {
      if (!IsCovered(pc) || !IsCommitted(context, pc)) {
        return std::nullopt;
      }
      page = pc >> 12;
    }
    Guest guest = ReadGuest(context, pc);
    guest.copied = true;
    straight.ranges.back().second = pc + 4;
    if (guest.op == PPCOpcode::bclrx && guest.flags == kAlways) {
      if (!linked) {
        straight.code.push_back(guest);
      }
      return straight;
    }
    if (guest.op == PPCOpcode::bx && !guest.flags) {
      pc = BranchTarget(pc, guest.word);
      straight.ranges.emplace_back(pc, pc);
      continue;
    }
    if (guest.op == PPCOpcode::kInvalid) {
      return std::nullopt;
    }
    const Known* known = GetIndex().Single(guest.op, guest.flags);
    if (!known || known->instructions->form.ends) {
      return std::nullopt;
    }
    // The return would go somewhere else.
    if (linked && guest.op == PPCOpcode::mtspr && guest.flags == 8) {
      return std::nullopt;
    }
    straight.code.push_back(guest);
    pc += 4;
  }
  return std::nullopt;
}

// Fills in what the instruction reads and writes.
void FindRegisters(Guest& guest) {
  const uint32_t w = guest.word;
  const Form& form = guest.form;
  const bool vmx128 =
      ppc::GetOpcodeDisasmInfo(guest.op).format >= ppc::PPCOpcodeFormat::kVX128;
  auto place = [&](char kind, uint32_t number, uint32_t high_bits) {
    switch (kind) {
      case 'r':
        return int32_t(number);
      case 'f':
        return int32_t(number + 32);
      default:
        return int32_t((number | (vmx128 ? high_bits : 0)) + 64);
    }
  };
  const uint32_t a = (w >> 16) & 31, d = (w >> 21) & 31;
  const uint32_t d_high = (w << 3) & 0x60;
  if (form.a) {
    guest.reads[kRegisterA] = place(form.a, a, (w >> 4 & 0x40) | (w & 0x20));
  }
  if (form.b) {
    guest.reads[kRegisterB] = place(form.b, (w >> 11) & 31, (w & 3) << 5);
  }
  if (form.c) {
    const uint32_t mask = guest.op == PPCOpcode::vperm128 ? 7 : 31;
    guest.reads[kRegisterC] = place(form.c, (w >> 6) & mask, 0);
  }
  if (form.s) {
    guest.reads[kRegisterS] = place(form.s, d, d_high);
  }
  if (form.dest) {
    guest.write = form.dest_in_a ? int32_t(a) : place(form.dest, d, d_high);
  }

  const uint32_t field = (w >> 23) & 7;
  if (form.cr_bit) {
    guest.cr_reads = uint8_t(1 << ((w >> 18) & 7));
  } else if (form.immediate == Immediate::kCrBits) {
    guest.cr_reads =
        uint8_t(1 << field | 1 << ((w >> 18) & 7) | 1 << ((w >> 13) & 7));
  } else {
    switch (guest.op) {
      case PPCOpcode::mfcr:
      case PPCOpcode::mtcrf:
        guest.cr_reads = 0xFF;
        break;
      case PPCOpcode::mfspr:
      case PPCOpcode::mftb:
      case PPCOpcode::mtspr:
      case PPCOpcode::vpkd3d128:
      case PPCOpcode::vupkd3d128:
        // Their flags mean something else.
        break;
      case PPCOpcode::addicx:
      case PPCOpcode::andix:
      case PPCOpcode::andisx:
      case PPCOpcode::stwcx:
      case PPCOpcode::stdcx:
        guest.cr_writes = 1;
        break;
      default:
        if (form.cr) {
          guest.cr_writes = uint8_t(1 << field);
        } else if ((guest.flags & kRc) && !form.ends) {
          guest.cr_writes = form.dest == 'v' ? 1 << 6 : 1;
        }
        break;
    }
  }
}

// Loads and stores that may reach a device register have to go through
// InterpretPlain: those next to an eieio, and those with an address made from
// `lis rX, 0x7FC0` and up.
class DeviceAccesses {
 public:
  // Returns whether the instruction is one, and follows the addresses.
  bool Step(uint32_t word, bool before_eieio) {
    const uint32_t d = (word >> 21) & 31, a = (word >> 16) & 31,
                   b = (word >> 11) & 31;
    const PPCOpcode op = ppc::LookupOpcode(word);
    bool device = false;
    switch (op) {
      case PPCOpcode::lwz:
      case PPCOpcode::stw:
        device = before_eieio || bases_[a];
        break;
      case PPCOpcode::lwzx:
      case PPCOpcode::lwbrx:
      case PPCOpcode::stwx:
      case PPCOpcode::stwbrx:
        device = before_eieio || bases_[a] || bases_[b];
        break;
      default:
        break;
    }
    switch (op) {
      case PPCOpcode::addis:
        bases_[d] = !a && (word & 0xFFC0) == 0x7FC0;
        break;
      case PPCOpcode::addi:
        bases_[d] = bases_[a];
        break;
      case PPCOpcode::ori:
        bases_[a] = bases_[d];
        break;
      case PPCOpcode::lwz:
      case PPCOpcode::lwzx:
        bases_[d] = false;
        break;
      default:
        break;
    }
    return device;
  }

 private:
  std::bitset<32> bases_;
};

// Registers that hold a value somebody may still read. The last word has the
// CR fields.
struct Live {
  std::array<uint64_t, 3> registers;
  uint8_t cr;

  static constexpr Live All() { return {{~0ull, ~0ull, ~0ull}, 0xFF}; }
  bool operator==(const Live&) const = default;
  bool Has(int32_t reg) const {
    return (registers[reg / 64] >> (reg % 64)) & 1;
  }
  void Add(int32_t reg) { registers[reg / 64] |= 1ull << (reg % 64); }
  void Remove(int32_t reg) { registers[reg / 64] &= ~(1ull << (reg % 64)); }
};

// Writes operands to a stream.
class Writer {
 public:
  explicit Writer(uint8_t* to) : to_(to) {}
  template <typename T>
  void Put(T value) {
    std::memcpy(to_, &value, sizeof(T));
    to_ += sizeof(T);
  }
  uint8_t* to() const { return to_; }

 private:
  uint8_t* to_;
};

void PutImmediate(Writer& out, const Guest& guest) {
  const uint32_t w = guest.word;
  const uint32_t a = (w >> 16) & 31, b = (w >> 11) & 31, c = (w >> 6) & 31;
  switch (guest.form.immediate) {
    case Immediate::kNone:
      break;
    case Immediate::kSigned: {
      const uint32_t primary = w >> 26;
      out.Put(int32_t(
          int16_t(primary == 58 || primary == 62 ? w & 0xFFFC : w & 0xFFFF)));
      break;
    }
    case Immediate::kUnsigned:
      out.Put(uint32_t(uint16_t(w)));
      break;
    case Immediate::kField:
      out.Put(a);
      break;
    case Immediate::kShift:
      out.Put(guest.op == PPCOpcode::sradix ? b | ((w << 4) & 0x20) : b);
      break;
    case Immediate::kRotate32: {
      out.Put(guest.op == PPCOpcode::rlwnmx ? 0 : (0 - b) & 31);
      const uint32_t begin = c, end = (w >> 1) & 31;
      const uint32_t from = ~0u >> begin, to = ~0u << (31 - end);
      out.Put(begin <= end ? from & to : from | to);
      break;
    }
    case Immediate::kRotate64: {
      const uint32_t shift = b | ((w & 2) << 4);
      out.Put((0 - shift) & 63);
      const uint32_t bound = c | (w & 0x20);
      const uint64_t from = ~0ull >> bound, to = ~0ull << shift;
      uint64_t mask;
      if (guest.op == PPCOpcode::rldiclx) {
        mask = from;
      } else if (guest.op == PPCOpcode::rldicrx) {
        mask = ~0ull << (63 - bound);
      } else {
        mask = bound <= 63 - shift ? from & to : from | to;
      }
      out.Put(mask);
      break;
    }
    case Immediate::kOffset:
      out.Put(c);
      break;
    case Immediate::kCrBits:
      out.Put((w >> 21) & 31);
      out.Put(a);
      out.Put(b);
      break;
    case Immediate::kPermute:
      out.Put(a | ((w >> 1) & 0xE0));
      break;
    case Immediate::kInsert: {
      // Two bits for each word, and which of the words to take.
      const uint32_t shift = c & 3;
      uint32_t words = 0;
      for (uint32_t i = 0; i < 4; i++) {
        words |= ((shift + 3 - i) & 3) << (i * 2);
      }
      out.Put((w >> 16 & 15) | words << 8);
      break;
    }
    case Immediate::kCrMask:
      out.Put((w >> 12) & 0xFF);
      break;
    case Immediate::kPack:
      out.Put((a & 3) | (c & 3) << 2);
      break;
    case Immediate::kWord:
      out.Put((a & 3) * 4);
      break;
    case Immediate::kScaleUp:
      out.Put((a << 23) + 0x3F800000);
      break;
    case Immediate::kScaleDown:
      out.Put(0x3F800000 - (a << 23));
      break;
  }
}

// `instructions` is how many a round has.
void PutLoopEntry(Writer& out, const BlockLoop& loop, uint32_t instructions) {
  const bool down = loop.step < 0;
  const uint32_t step = uint32_t(std::abs(loop.step));
  const BlockLoop::Sum& from = down ? loop.counter : loop.limit;
  const BlockLoop::Sum& to = down ? loop.limit : loop.counter;
  LoopEntry entry = {};
  int plus = 0, minus = 0;
  for (int i = 0; i < 2; i++) {
    if (from.registers[i] != BlockLoop::kNone) {
      entry.plus[plus++] = from.registers[i];
    }
    if (to.registers[i] != BlockLoop::kNone) {
      entry.minus[minus++] = to.registers[i];
    }
  }
  // The last round can go past the limit by less than a step.
  entry.offset = from.offset - to.offset + step;
  entry.least = (loop.kept_rounds + 2 + kLoopCost / instructions) * step;
  out.Put(kEnterLoop[plus][minus]);
  out.Put(entry);
}

void PutLoop(Writer& out, const BlockLoop& loop) {
  LoopItem item = {};
  item.stride = loop.stride;
  item.chunk = std::max(kLoopChunk / loop.stride, 1u);
  item.target = loop.target;
  item.source = loop.source;
  item.counter = loop.counter;
  item.limit = loop.limit;
  item.step = loop.step;
  item.until = loop.until;
  item.bias = loop.is_signed ? 0x80000000 : 0;
  item.fill_size = loop.fill_size;
  item.fill_register = loop.fill_register;
  item.target_alignment = loop.target_alignment;
  item.source_alignment = loop.source_alignment;
  item.kept_rounds = loop.kept_rounds;
  item.expected = uint32_t(loop.expected.size());
  item.added = uint32_t(loop.added.size());
  item.shifted = uint32_t(loop.shifted.size());
  out.Put(item);
  for (const auto& expected : loop.expected) {
    out.Put(expected);
  }
  for (const auto& added : loop.added) {
    out.Put(added);
  }
  for (const auto& shifted : loop.shifted) {
    out.Put(shifted);
  }
}

}  // namespace

namespace pieces {

XE_PIECE_CALL uint32_t Unusual(XE_PIECE_PARAMETERS) {
  return AddressOf(stream, streams, uint32_t(integer)) | 1;
}

XE_PIECE_CALL uint32_t Yield(XE_PIECE_PARAMETERS) {
  return AddressOf(stream, streams, 0);
}

}  // namespace pieces

std::unique_ptr<InterpreterStreams> InterpreterStreams::Create() {
  std::unique_ptr<InterpreterStreams> streams(new InterpreterStreams());
  auto reserve = [](size_t size) {
    return memory::AllocFixed(nullptr, size,
                              memory::AllocationType::kReserveCommit,
                              memory::PageAccess::kReadWrite);
  };
#if XE_PLATFORM_IOS
  static_assert(kEntriesSize == IOSJitMemory::kExecuteRegionReserveSize);
  streams->entries_ = static_cast<uint32_t*>(IOSJitMemory::BorrowHeldRegion());
#endif
  if (!streams->entries_) {
    streams->entries_ = static_cast<uint32_t*>(reserve(kEntriesSize));
  }
  streams->streams_ = static_cast<uint8_t*>(reserve(kStreamsSize));
  streams->addresses_ = static_cast<uint32_t*>(reserve(kAddressesSize));
  if (!streams->entries_ || !streams->streams_ || !streams->addresses_) {
    return nullptr;
  }
  *reinterpret_cast<Head*>(streams->streams_) = {&Missing, streams->addresses_,
                                                 GetNormalVRsqrteTable()};
  streams->used_ = sizeof(Head);
  return streams;
}

InterpreterStreams::~InterpreterStreams() {
  auto release = [](void* memory, size_t size) {
    if (memory) {
      memory::DeallocFixed(memory, size, memory::DeallocationType::kRelease);
    }
  };
#if XE_PLATFORM_IOS
  if (IOSJitMemory::ReturnHeldRegion(entries_)) {
    entries_ = nullptr;
  }
#endif
  release(entries_, kEntriesSize);
  release(streams_, kStreamsSize);
  release(addresses_, kAddressesSize);
}

void InterpreterStreams::Invalidate(uint32_t begin, uint32_t end) {
  if (begin >= kCodeEnd || end <= kCodeBegin) {
    return;
  }
  std::lock_guard lock(mutex_);
  // Also for a function that is being read right now.
  ++generation_;
  begin = std::max(begin, kCodeBegin);
  end = std::min(end, kCodeEnd);
  // A region is shorter than 64 KB, so it begins in the block before at most.
  uint32_t block = (begin & kEntryMask) >> 16;
  const uint32_t last = ((end - 1) & kEntryMask) >> 16;
  for (block = block ? block - 1 : 0; block <= last; block++) {
    std::erase_if(regions_[block], [&](const Region& region) {
      if (region.begin >= end || region.end <= begin) {
        return false;
      }
      // Other threads read them meanwhile, and memset may clear a word in
      // parts.
      for (uint32_t pc = region.function_begin; pc < region.function_end;
           pc += 4) {
        std::atomic_ref(entries_[(pc & kEntryMask) / 4])
            .store(0, std::memory_order_relaxed);
      }
      return true;
    });
  }
}

uint64_t InterpreterStreams::Identify(uint32_t word) {
  PPCOpcode op = ppc::LookupOpcode(word);
  auto identity = [&](uint32_t flags) {
    return op == PPCOpcode::kInvalid ? uint64_t(op)
                                     : uint64_t(flags) << 32 | uint64_t(op);
  };
  // BO without the hints and the bits that don't matter.
  uint32_t bo = (word >> 21) & 0x1E;
  if (bo & kIgnoreCr) {
    bo &= ~uint32_t(kIfSet);
  }
  if (bo & kIgnoreCounter) {
    bo &= ~uint32_t(kCounterIsZero);
  }
  const uint32_t link = (word & 1) ? kLink : 0;
  const uint32_t zero = (word & 0x1F0000) ? 0 : kZero;
  const uint32_t special = ((word >> 6) & 0x3E0) | ((word >> 16) & 0x1F);
  switch (op) {
    case PPCOpcode::kInvalid:
      return identity(0);
    case PPCOpcode::addi:
    case PPCOpcode::addis:
    case PPCOpcode::lvsl:
    case PPCOpcode::lvsl128:
    case PPCOpcode::lvsr:
    case PPCOpcode::lvsr128:
      return identity(zero);
    case PPCOpcode::bx:
      return identity(link);
    case PPCOpcode::bcx:
      if (link) {
        op = PPCOpcode::kInvalid;
      }
      return identity(bo);
    case PPCOpcode::bcctrx:
      if (!(bo & kIgnoreCounter)) {
        op = PPCOpcode::kInvalid;
      }
      return identity(bo | link);
    case PPCOpcode::bclrx:
      return identity(bo | link);
    case PPCOpcode::cmp:
    case PPCOpcode::cmpi:
    case PPCOpcode::cmpl:
    case PPCOpcode::cmpli:
      return identity((word >> 19) & kWide);
    case PPCOpcode::mfcr:
      if (!(word & 0x100000)) {
        return identity(kWide);
      }
      if (std::popcount((word >> 12) & 0xFF) != 1) {
        op = PPCOpcode::kInvalid;
      }
      return identity(0);
    case PPCOpcode::mfspr:
    case PPCOpcode::mftb:
    case PPCOpcode::mtspr:
      return identity(special);
    case PPCOpcode::mtcrf:
      return identity(0);
    case PPCOpcode::orx:
      if (IsDelay(word)) {
        op = PPCOpcode::kInvalid;
      }
      return identity(word & kRc);
    case PPCOpcode::rlwimix:
    case PPCOpcode::rlwinmx:
    case PPCOpcode::rlwnmx:
      return identity(
          (((word >> 6) & 31) > ((word >> 1) & 31) ? uint32_t(kWide) : 0) |
          (word & kRc));
    case PPCOpcode::td:
    case PPCOpcode::tdi:
    case PPCOpcode::tw:
    case PPCOpcode::twi:
      if (!cvars::ignore_trap_instructions) {
        op = PPCOpcode::kInvalid;
      }
      return identity(0);
    case PPCOpcode::vpkd3d128:
    case PPCOpcode::vupkd3d128:
      return identity((word >> 18) & 7);
    default:
      break;
  }
  if (ppc::GetOpcodeInfo(op).group == ppc::PPCOpcodeGroup::kM) {
    return identity(zero);
  }
  switch (ppc::GetOpcodeDisasmInfo(op).format) {
    case ppc::PPCOpcodeFormat::kXO:
      if (word & 0x400) {
        // Overflow.
        op = PPCOpcode::kInvalid;
      }
      break;
    case ppc::PPCOpcodeFormat::kVC:
      return identity((word & 0x400) ? kRc : 0);
    case ppc::PPCOpcodeFormat::kVX128_R:
      return identity((word & 0x40) ? kRc : 0);
    default:
      break;
  }
  switch (word >> 26) {
    case 20:
    case 21:
    case 22:
    case 23:
    case 30:
    case 31:
    case 59:
    case 63:
      return identity(word & kRc);
    default:
      return identity(0);
  }
}

uint32_t InterpreterStreams::Run(PPCContext* c, uint32_t pc,
                                 uint32_t return_address) {
  const uint8_t* entries =
      reinterpret_cast<const uint8_t*>(entries_) - kCodeBegin;
  uint32_t offset = LoadEntry(entries, pc);
  if (!offset) {
    if (!Make(c, pc)) {
      return pc | 1;
    }
    // Still 0 if the code changed. Then this comes back with the same address.
    offset = LoadEntry(entries, pc);
  }
  const uint8_t* stream = streams_ + offset;
  const uint32_t low_end =
      xe::memory::allocation_granularity() > 0x1000 ? 0xE0000000 : 0xFFFFFFFF;
  uint8_t* low = c->virtual_membase;
  return Load<Piece*>(stream)(
      stream, reinterpret_cast<uint8_t*>(c), low, low + 0x1000, low_end,
      low_end - 0xFFFF, pc, 0.0, vdupq_n_u8(0), entries, streams_,
      return_address, FloatState(c), DenormalMask(c), vdupq_n_u32(0x7F800000));
}

bool InterpreterStreams::Make(PPCContext* context, uint32_t start) {
  if (full_) {
    return false;
  }
  const uint32_t generation = generation_.load();
  const Index& index = GetIndex();

  // Read the function: up to where nothing goes on, unless a branch before it
  // goes further.
  std::vector<Guest> read;
  bool falls_out = false;
  uint32_t furthest = start;
  for (uint32_t pc = start;; pc += 4) {
    if (pc != start) {
      if (pc >= kCodeEnd || read.size() == kMaxInstructions ||
          (!(pc & 0xFFF) && !IsCommitted(context, pc))) {
        falls_out = true;
        break;
      }
      // Go on with a stream that exists. But functions enter the runs that save
      // and restore registers everywhere, and those should stay in one piece.
      if (std::atomic_ref(entries_[(pc & kEntryMask) / 4])
              .load(std::memory_order_relaxed) &&
          !Continues(read.back().word, ReadCode(context, pc))) {
        falls_out = true;
        break;
      }
    }
    read.push_back(ReadGuest(context, pc));
    const uint32_t word = read.back().word;
    const uint32_t primary = word >> 26;
    if (primary == 16 || (primary == 18 && !(word & 1))) {
      const uint32_t target = BranchTarget(pc, word);
      if (target > pc && target - pc < kMaxForward) {
        furthest = std::max(furthest, target);
      }
    }
    const bool returns =
        primary == 19 && (word & 0x3FF) == 0x20 && !(~word & 0x2800000);
    const bool ends = !word || returns || (primary == 18 && !(word & 1));
    if (ends && furthest <= pc) {
      break;
    }
  }
  const uint32_t end = start + uint32_t(read.size()) * 4;

  // Copy small functions to where they are called.
  std::vector<Region> regions = {{start, end, start, end}};
  std::vector<Guest> code;
  code.reserve(read.size() + read.size() / 4);
  std::vector<int> places(read.size());
  for (size_t i = 0; i < read.size(); i++) {
    places[i] = int(code.size());
    Guest guest = read[i];
    if (guest.op == PPCOpcode::bx) {
      const bool linked = guest.flags & kLink;
      auto straight =
          ReadStraight(context, BranchTarget(guest.pc, guest.word), linked);
      if (straight) {
        if (linked) {
          guest.flags = kLink | kInline;
          code.push_back(guest);
        }
        for (const auto& [begin, finish] : straight->ranges) {
          regions.push_back({begin, finish, start, end});
        }
        code.insert(code.end(), straight->code.begin(), straight->code.end());
        continue;
      }
    }
    code.push_back(guest);
  }
  read.clear();
  const int count = int(code.size());
  code[0].leader = true;

  std::lock_guard lock(mutex_);
  if (entries_[(start & kEntryMask) / 4] || generation_ != generation) {
    return true;
  }
  for (const Region& region : regions) {
    regions_[(region.begin & kEntryMask) >> 16].push_back(region);
  }

  auto inside = [&](uint32_t target) {
    return target >= start && target < end;
  };
  auto place = [&](uint32_t target) { return places[(target - start) / 4]; };

  // Find what each instruction does, and which have no piece.
  DeviceAccesses devices;
  for (int i = 0; i < count; i++) {
    Guest& guest = code[i];
    if (devices.Step(guest.word, i + 1 < count && code[i + 1].word == kEieio)) {
      guest.op = PPCOpcode::kInvalid;
    }
    if (guest.op == PPCOpcode::bx || guest.op == PPCOpcode::bcx) {
      const uint32_t target = BranchTarget(guest.pc, guest.word);
      if (inside(target) && !(guest.flags & kLink)) {
        code[place(target)].leader = true;
        if (target <= guest.pc) {
          guest.flags |= kLoops;
        }
      } else if (guest.op == PPCOpcode::bx && !(guest.flags & kLink)) {
        guest.flags |= kFar;
      }
      if (!IsCovered(target) && (guest.flags & (kLink | kFar)) &&
          !(guest.flags & kInline)) {
        guest.op = PPCOpcode::kInvalid;
      }
    }
    const Known* known = guest.op == PPCOpcode::kInvalid
                             ? nullptr
                             : index.Single(guest.op, guest.flags);
    if (known) {
      guest.form = known->instructions->form;
      FindRegisters(guest);
    } else {
      guest.op = PPCOpcode::kInvalid;
    }
    // The next instruction is reached again after a call, and with an unknown
    // state after one that has no piece. Consecutive delays are one item.
    const uint32_t primary = guest.word >> 26;
    bool returns_to_next = false;
    if (guest.word & 1) {
      returns_to_next = primary == 16 ||
                        (primary == 18 && !(guest.flags & kInline)) ||
                        (primary == 19 && (guest.word & 0x7FE));
    }
    if (i + 1 < count &&
        ((!known && !(IsDelay(guest.word) && IsDelay(code[i + 1].word) &&
                      code[i + 1].pc == guest.pc + 4)) ||
         returns_to_next)) {
      code[i + 1].leader = true;
    }
  }

  // Find where the operands come from.
  {
    struct Written {
      int at = -1;
      bool updated = false;
    };
    std::array<Written, 192> written;
    std::array<int32_t, 8> cr_written;
    std::array<int32_t, 3> carried;
    for (int i = 0; i < count; i++) {
      Guest& guest = code[i];
      if (guest.leader) {
        written.fill({});
        cr_written.fill(-1);
        carried.fill(-1);
      }
      std::copy(carried.begin(), carried.end(), guest.carried);
      if (guest.op == PPCOpcode::kInvalid) {
        continue;
      }
      for (int k = 0; k < 4; k++) {
        if (guest.reads[k] < 0) {
          continue;
        }
        const Written& from = written[guest.reads[k]];
        if (from.at >= 0) {
          const int distance = i - from.at;
          guest.sources[k] =
              distance > 3 ? kFarAway
                           : int8_t(distance | (from.updated ? kUpdated : 0));
        }
      }
      if (guest.form.update) {
        written[guest.reads[kRegisterA]] = {i, true};
        carried[0] = guest.reads[kRegisterA];
      }
      if (guest.write >= 0) {
        written[guest.write] = {i, false};
        carried[RegisterClass(guest.write)] = guest.write;
      }
      if (guest.form.cr_bit && guest.flags <= 0xFF) {
        // A piece has the bits of a compare, except SO.
        const uint32_t bit = (guest.word >> 16) & 31;
        guest.cr_writer = (bit & 3) != 3 ? cr_written[bit / 4] : -1;
      }
      if (guest.cr_writes) {
        cr_written[std::countr_zero(guest.cr_writes)] = i;
      } else if (guest.form.immediate == Immediate::kCrBits) {
        cr_written[(guest.word >> 23) & 7] = -1;
      } else if (guest.op == PPCOpcode::mtcrf) {
        cr_written.fill(-1);
      }
    }
  }

  // Find which results nobody reads. After the function, all may be read.
  {
    std::vector<std::array<int, 2>> next(count, {-1, -1});
    for (int i = 0; i < count; i++) {
      const Guest& guest = code[i];
      if (guest.op == PPCOpcode::kInvalid) {
        continue;
      }
      const int following = i + 1 < count ? i + 1 : -1;
      if (!guest.form.ends) {
        next[i] = {following, following};
      } else if (!(guest.flags & kLink) &&
                 (guest.op == PPCOpcode::bx || guest.op == PPCOpcode::bcx)) {
        const uint32_t address = BranchTarget(guest.pc, guest.word);
        const int target = inside(address) ? place(address) : -1;
        next[i] = {target, guest.op == PPCOpcode::bx ? target : following};
      }
    }
    std::vector<Live> before(count), after(count);
    for (bool changed = true; changed;) {
      changed = false;
      for (int i = count - 1; i >= 0; i--) {
        const Guest& guest = code[i];
        Live live = next[i][0] < 0 ? Live::All() : before[next[i][0]];
        const Live other = next[i][1] < 0 ? Live::All() : before[next[i][1]];
        for (size_t k = 0; k < live.registers.size(); k++) {
          live.registers[k] |= other.registers[k];
        }
        live.cr |= other.cr;
        after[i] = live;
        if (guest.op == PPCOpcode::kInvalid) {
          live = Live::All();
        } else {
          live.cr &= ~guest.cr_writes;
          if (guest.write >= 0) {
            live.Remove(guest.write);
          }
          live.cr |= guest.cr_reads;
          for (int32_t reg : guest.reads) {
            if (reg >= 0) {
              live.Add(reg);
            }
          }
        }
        if (!(live == before[i])) {
          before[i] = live;
          changed = true;
        }
      }
    }
    for (int i = 0; i < count; i++) {
      Guest& guest = code[i];
      if (guest.op == PPCOpcode::kInvalid) {
        continue;
      }
      for (int k = 0; k < kMaxPiece && i + k < count; k++) {
        const Guest& at = code[i + k];
        if (k && (at.leader || at.op == PPCOpcode::kInvalid)) {
          break;
        }
        if (guest.write >= 0 && guest.dead_after < 0) {
          const bool replaced =
              k && (at.write == guest.write ||
                    (at.form.update && at.reads[kRegisterA] == guest.write));
          if (replaced || !after[i + k].Has(guest.write)) {
            guest.dead_after = int8_t(k);
          }
        }
        if (guest.cr_writes && guest.cr_dead_after < 0) {
          const uint8_t field = guest.cr_writes & -guest.cr_writes;
          if ((k && (at.cr_writes & guest.cr_writes)) ||
              !(after[i + k].cr & field)) {
            guest.cr_dead_after = int8_t(k);
          }
        }
      }
    }
  }

  // Find the cheapest way from the start to each instruction.
  struct Step {
    int cost = INT_MAX;
    int from = 0;
    const Known* known = nullptr;
    int many = 0;  // How many registers FindMany moves.
  };
  std::vector<Step> steps(count + 1);
  steps[0].cost = 0;

  // The start of a piece.
  struct Start {
    uint64_t key = Index::kStart;
    int saved = 0;
    int last = 0;         // The piece can't end before it.
    uint16_t dead = 0;    // The results that are not stored,
    uint8_t dead_cr = 0;  // and the CR fields.
  };
  for (int first = 0; first < count; first++) {
    if (steps[first].cost == INT_MAX) {
      continue;  // Inside a run of delays.
    }
    if (code[first].op == PPCOpcode::kInvalid) {
      int next = first + 1;
      while (IsDelay(code[first].word) && next < count && !code[next].leader) {
        next++;
      }
      steps[next] = {steps[first].cost + kPieceCost, first};
      continue;
    }

    // Tries all pieces with `length` instructions that match and one more.
    auto extend = [&](auto& self, int length, const Start& so_far) -> void {
      const int at = first + length;
      if (length == kMaxPiece || at == count) {
        return;
      }
      const Guest& guest = code[at];
      if ((length && guest.leader) || guest.op == PPCOpcode::kInvalid) {
        return;
      }

      // The ways to get each operand, the cheapest first.
      uint8_t ways[4][3];
      int way_count[4];
      for (int k = 0; k < 4; k++) {
        const int32_t reg = guest.reads[k];
        int n = 0;
        bool in_context = true;
        if (reg >= 0) {
          bool written = false;
          bool same = false;
          uint8_t shared = 0;
          for (int j = length - 1; j >= 0 && !written; j--) {
            const Guest& before = code[first + j];
            if (before.write == reg) {
              written = true;
              in_context = !((so_far.dead >> j) & 1);
            } else if (before.form.update && before.reads[kRegisterA] == reg) {
              written = true;
            } else if (!same) {
              for (int other = 0; other < 4 && !same; other++) {
                if (before.reads[other] == reg) {
                  same = true;
                  shared = uint8_t(kSame | (length - j) * 4 | other);
                }
              }
            }
          }
          const int8_t source = guest.sources[k];
          if (source && source != kFarAway && length >= (source & 3)) {
            ways[k][n++] = uint8_t(source);
          } else {
            if (same) {
              ways[k][n++] = shared;
            }
            if (!written && code[first].carried[RegisterClass(reg)] == reg) {
              ways[k][n++] = kCarried;
            }
          }
        }
        if (in_context) {
          ways[k][n++] = kStream;
        }
        way_count[k] = n;
      }
      const int combinations =
          way_count[0] * way_count[1] * way_count[2] * way_count[3];

      const bool has_compare =
          guest.cr_writer >= first && at - guest.cr_writer < 8;
      for (int compare = has_compare; compare >= 0; compare--) {
        uint32_t flags = guest.flags;
        if (compare) {
          flags |= uint32_t(at - guest.cr_writer) << kCrDistance |
                   ((guest.word >> 16) & 3) << kCrBit;
        } else if (so_far.dead_cr & guest.cr_reads) {
          return;
        }
        for (int dead = 3; dead >= 0; dead--) {
          Start start = so_far;
          start.dead_cr &= ~guest.cr_writes;
          if (dead & 1) {
            if (guest.dead_after < 0 ||
                length + guest.dead_after >= kMaxPiece) {
              continue;
            }
            start.last = std::max(start.last, at + guest.dead_after);
            start.dead |= 1 << length;
          }
          if (dead & 2) {
            if (guest.cr_dead_after < 0 ||
                length + guest.cr_dead_after >= kMaxPiece) {
              continue;
            }
            start.last = std::max(start.last, at + guest.cr_dead_after);
            start.dead_cr |= guest.cr_writes;
          }
          for (int way = 0; way < combinations; way++) {
            uint8_t sources[4];
            int rest = way;
            int saved = so_far.saved + compare + dead;
            for (int k = 0; k < 4; k++) {
              sources[k] = ways[k][rest % way_count[k]];
              rest /= way_count[k];
              saved += sources[k] != kStream;
            }
            start.saved = saved;
            start.key = Index::Extend(
                so_far.key, guest.op, flags | uint32_t(dead) * kDead,
                Index::Sources(sources[0], sources[1], sources[2], sources[3]));
            const Known* known = nullptr;
            if (!index.Find(start.key, known)) {
              continue;
            }
            if (known && start.last <= at) {
              Step& step = steps[at + 1];
              const int cost = steps[first].cost + kPieceCost - saved;
              if (cost < step.cost) {
                step = {cost, first, known};
              }
            }
            if (!guest.form.ends) {
              self(self, length + 1, start);
            }
          }
        }
      }
    };
    extend(extend, 0, {});

    int many = 1;
    while (many < kMaxPiece && first + many < count) {
      const Guest& guest = code[first + many];
      if (guest.leader || guest.pc != code[first].pc + many * 4 ||
          !Continues(code[first + many - 1].word, guest.word)) {
        break;
      }
      many++;
    }
    if (many >= kMinMany) {
      Step& step = steps[first + many];
      const int cost = steps[first].cost + kPieceCost - 2 * many;
      if (cost < step.cost) {
        step = {cost, first, nullptr, many};
      }
    }
  }

  std::vector<int> ends;
  for (int i = count; i; i = steps[i].from) {
    ends.push_back(i);
  }

  // Find the loops that only move memory.
  struct Loop {
    int first, last;
    BlockLoop loop;
  };
  std::vector<Loop> loops;
  size_t loops_size = 0;
  {
    std::vector<uint32_t> words(count);
    std::ranges::transform(code, words.begin(), &Guest::word);
    int first_free = 0;
    for (int last = 0; last < count; last++) {
      const Guest& guest = code[last];
      if (guest.op != PPCOpcode::bcx || !(guest.flags & kLoops)) {
        continue;
      }
      const uint32_t target = BranchTarget(guest.pc, guest.word);
      const int first = place(target);
      // Nothing may have been copied into it.
      if (first < first_free ||
          uint32_t(last - first) * 4 != guest.pc - target) {
        continue;
      }
      const std::span<const uint32_t> all(words);
      const int before = std::min(first, kMaxBeforeLoop);
      auto loop = FindBlockLoop(all.subspan(first - before, before),
                                all.subspan(first, last - first + 1));
      if (loop) {
        loops_size += kLoopEntrySize + sizeof(LoopItem) +
                      8 * (loop->expected.size() + loop->added.size() +
                           loop->shifted.size()) +
                      (kUsualRounds + 1) * ((last - first + 1) * 64 + 16);
        loops.push_back({first, last, std::move(*loop)});
        first_free = last + 1;
      }
    }
  }

  // An instruction has at most 13 operands, and at most every one is a piece.
  // What moves to the next page leaves less free than it needs itself.
  const size_t space = 2 * (size_t(count) * 64 + 64 + loops_size) + kStreamPage;
  if (kStreamsSize - used_ < space) {
    full_ = true;
    XELOGE("interp: out of memory for streams");
    return false;
  }

  // Write the streams.
  struct Branch {
    uint8_t* operand;
    uint32_t item;
    uint32_t target;
    int from;
  };
  struct Continued {
    uint8_t* operand;
    uint32_t item;
    int at;
  };
  struct Scattered {
    uint32_t item;
    int first;
    uint32_t count;
  };
  std::vector<uint32_t> offsets(count);
  std::vector<Branch> branches;
  std::vector<Continued> continued;
  std::vector<Scattered> scattered;
  Writer out(streams_ + used_);
  auto offset_of = [&](const uint8_t* p) { return uint32_t(p - streams_); };
  auto write_step = [&](int step_end) {
    const Step& step = steps[step_end];
    const Guest& head = code[step.from];
    const uint32_t item = offset_of(out.to());
    addresses_[item / 8] = head.pc;
    if (step.many) {
      out.Put(FindMany(head.op, uint32_t(step.many)));
      out.Put(RegisterOffset(head.write >= 0 ? head.write
                                             : head.reads[kRegisterS]));
      out.Put(RegisterOffset(head.reads[kRegisterA]));
      const bool ds = (head.word >> 26) >= 58;
      out.Put(int32_t(int16_t(head.word & (ds ? 0xFFFC : 0xFFFF))));
      return item;
    }
    if (!step.known) {
      if (IsDelay(head.word)) {
        out.Put(&Plain<Special::kDelays>);
        out.Put(head.pc);
        out.Put(code[step_end - 1].pc);
        return item;
      }
      out.Put(head.word == kImport ? &Plain<Special::kImport>
                                   : &Plain<Special::kPlain>);
      out.Put(head.pc);
      out.Put(head.word);
      return item;
    }
    for (uint32_t i = 1; i < step.known->count; i++) {
      if (code[step.from + i].pc != head.pc + i * 4) {
        scattered.push_back({item, step.from, step.known->count});
        break;
      }
    }
    out.Put(step.known->piece);
    for (uint32_t i = 0; i < step.known->count; i++) {
      const Instruction& in = step.known->instructions[i];
      const Guest& guest = code[step.from + i];
      auto put_register = [&](size_t k, bool present) {
        if (guest.reads[k] >= 0 && present) {
          out.Put(RegisterOffset(guest.reads[k]));
        }
      };
      put_register(kRegisterB, in.b == kStream);
      put_register(kRegisterC, in.c == kStream);
      put_register(kRegisterS, in.s == kStream);
      put_register(kRegisterA, in.a == kStream || in.form.update);
      PutImmediate(out, guest);
      if (guest.write >= 0) {
        out.Put(RegisterOffset(guest.write));
      }
      if (in.form.cr) {
        out.Put((guest.word >> 21) & 0x1C);
      }
      if (in.form.cr_bit) {
        out.Put((guest.word >> 16) & 0x1F);
      }
      const uint32_t target = BranchTarget(guest.pc, guest.word);
      if (in.form.relative) {
        branches.push_back({out.to(), item, target, step.from + int(i)});
        out.Put(uint32_t(0));
      }
      if (in.form.absolute) {
        out.Put(target);
      }
      if (in.form.link) {
        out.Put(guest.pc + 4);
      }
    }
    return item;
  };
  // Whether what lies between them is in one page, with room for a Continue
  // behind it.
  auto fits = [](uint32_t from, uint32_t to) {
    const uint32_t left = xe::round_up(to, kStreamPage) - to;
    return from / kStreamPage == (to - 1) / kStreamPage &&
           (!left || left >= kContinueSize);
  };
  // Starts again at an earlier place.
  auto rewind = [&](uint32_t to) {
    std::erase_if(branches, [&](const Branch& b) { return b.item >= to; });
    std::erase_if(scattered, [&](const Scattered& s) { return s.item >= to; });
    out = Writer(streams_ + to);
  };
  // Returns where the next `size` bytes go so that they fit.
  auto make_room = [&](size_t size) {
    const uint32_t at = offset_of(out.to());
    if (size <= kStreamPage && !fits(at, uint32_t(at + size))) {
      out = Writer(streams_ + xe::round_up(at, kStreamPage));
    }
    return offset_of(out.to());
  };
  // The same if the item before goes on with them.
  auto make_room_after = [&](size_t size, uint32_t pc) {
    const uint32_t at = offset_of(out.to());
    const uint32_t to = make_room(size);
    if (to != at) {
      addresses_[at / 8] = pc;
      Writer gap(streams_ + at);
      gap.Put(&Continue);
      gap.Put(to - at);
    }
    return to;
  };
  std::vector<uint32_t> sizes(count + 1);
  auto put_step = [&](int step_end) {
    uint32_t item = write_step(step_end);
    sizes[step_end] = offset_of(out.to()) - item;
    if (!fits(item, item + sizes[step_end])) {
      rewind(item);
      make_room_after(sizes[step_end], code[steps[step_end].from].pc);
      item = write_step(step_end);
    }
    assert_true(fits(item, offset_of(out.to())));
    return item;
  };
  // The first rounds of a loop that only moves memory go on with a copy of it.
  std::vector<const Known*> loop_ends;
  for (const Loop& loop : loops) {
    const Known*& known = steps[loop.last + 1].known;
    loop_ends.push_back(known);
    if (const Known* once = index.WithoutLoop(*known)) {
      known = once;
    }
  }
  // What follows an item that always jumps can be anywhere. If an item doesn't
  // fit, all from there on goes to the next page, and nothing has to jump over
  // the gap.
  size_t free_step = ends.size();
  uint32_t free_at = make_room(kContinueSize);
  for (size_t n = ends.size(); n-- > 0;) {
    const Step& step = steps[ends[n]];
    const uint32_t at = offset_of(out.to());
    offsets[step.from] = put_step(ends[n]);
    if (offsets[step.from] != at && free_at % kStreamPage) {
      rewind(free_at);
      out = Writer(streams_ + xe::round_up(free_at, kStreamPage));
      free_at = offset_of(out.to());
      n = free_step;
      continue;
    }
    if (step.known) {
      const Instruction& last = step.known->instructions[step.known->count - 1];
      if (last.form.ends &&
          (last.op == PPCOpcode::bx || (last.flags & kAlways) == kAlways)) {
        free_step = n;
        free_at = offset_of(out.to());
      }
    }
  }

  // Ways out of the function.
  std::unordered_map<uint32_t, uint32_t> exits;
  auto exit_to = [&](uint32_t target) {
    const auto [it, added] = exits.try_emplace(target, 0);
    if (added) {
      it->second = make_room(kExitSize);
      addresses_[it->second / 8] = target;
      out.Put(IsCovered(target) ? index.Single(PPCOpcode::bx, kFar)->piece
                                : &Elsewhere);
      out.Put(target);
    }
    return it->second;
  };
  if (falls_out) {
    make_room_after(kExitSize, end);
    exit_to(end);
  }

  // A loop that only moves memory has its first round among the other items and
  // goes on here: some more rounds, EnterLoop, and a loop for those it leaves.
  auto link = [&](const Branch& branch, uint32_t to) {
    Writer(branch.operand).Put(to - branch.item);
  };
  for (const Loop& loop : loops) {
    std::vector<int> round;
    for (int i = loop.last + 1; i != loop.first; i = steps[i].from) {
      round.push_back(i);
    }
    // All of them are in one page if possible.
    size_t size = kLoopEntrySize;
    for (int i : round) {
      size += (kUsualRounds + 1) * sizes[i];
    }
    make_room(size + (kUsualRounds + 1) * kContinueSize);
    // A branch inside the round stays in the same copy. In another one it could
    // keep the thread away from the round that looks for a preemption.
    std::vector<uint32_t> copy(loop.last - loop.first + 1);
    auto put_round = [&] {
      const size_t before = branches.size();
      for (size_t n = round.size(); n-- > 0;) {
        copy[steps[round[n]].from - loop.first] = put_step(round[n]);
      }
      const Branch back = branches.back();
      branches.pop_back();
      while (branches.size() > before) {
        const Branch branch = branches.back();
        branches.pop_back();
        link(branch, copy[place(branch.target) - loop.first]);
      }
      const uint32_t exit =
          make_room_after(kContinueSize, code[loop.last].pc + 4);
      addresses_[exit / 8] = code[loop.last].pc + 4;
      out.Put(&Continue);
      continued.push_back({out.to(), exit, loop.last + 1});
      out.Put(uint32_t(0));
      return back;
    };
    const auto first = std::ranges::find(branches, loop.last, &Branch::from);
    Branch back = *first;
    branches.erase(first);
    for (uint32_t i = 0; i < kUsualRounds; i++) {
      link(back, offset_of(out.to()));
      back = put_round();
    }
    const uint32_t entry = make_room(kLoopEntrySize);
    link(back, entry);
    addresses_[entry / 8] = code[loop.first].pc;
    PutLoopEntry(out, loop.loop, uint32_t(loop.last - loop.first + 1));
    const uint32_t begin = offset_of(out.to());
    steps[loop.last + 1].known = loop_ends[&loop - loops.data()];
    link(put_round(), begin);
    Writer(streams_ + entry + 8 + offsetof(LoopEntry, loop))
        .Put(make_room(sizeof(LoopItem) +
                       8 * (loop.loop.expected.size() + loop.loop.added.size() +
                            loop.loop.shifted.size())) -
             entry);
    PutLoop(out, loop.loop);
  }
  for (const Continued& at : continued) {
    const uint32_t to = at.at < count ? offsets[at.at] : exit_to(end);
    Writer(at.operand).Put(to - at.item);
  }
  for (const Branch& branch : branches) {
    const uint32_t to = inside(branch.target) ? offsets[place(branch.target)]
                                              : exit_to(branch.target);
    link(branch, to);
  }
  for (const Scattered& piece : scattered) {
    addresses_[piece.item / 8] = offset_of(out.to()) | 1;
    for (uint32_t i = 0; i < piece.count; i++) {
      out.Put(code[piece.first + i].pc);
    }
  }
  used_ = xe::round_up(offset_of(out.to()), 8u);

  // Other threads run the streams from here on.
  for (uint32_t pc = start; pc < end; pc += 4) {
    const int i = place(pc);
    uint32_t& entry = entries_[(pc & kEntryMask) / 4];
    if (code[i].leader && !entry) {
      std::atomic_ref(entry).store(offsets[i], std::memory_order_release);
    }
  }
  return true;
}

}  // namespace xe::cpu::backend
#endif  // XE_ARCH_ARM64
