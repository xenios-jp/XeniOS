/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_CPU_BACKEND_INTERPRETER_PIECES_H_
#define XENIA_CPU_BACKEND_INTERPRETER_PIECES_H_

#include <arm_neon.h>

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

#include "xenia/cpu/ppc/ppc_context.h"
#include "xenia/cpu/ppc/ppc_opcode.h"

// A piece is native code, compiled ahead of time, for a short sequence of
// PowerPC instructions. InterpreterStreams turns guest code into streams of
// piece addresses and their operands, and every piece jumps to the next one.
// Nothing executable is made at run time.
//
// A stream item is the address of a piece followed by its 32-bit operands. A
// register operand is the offset of the register in PPCContext.
namespace xe::cpu::backend::pieces {

using ppc::PPCContext;
using ppc::PPCOpcode;

// The state passed from piece to piece, all in registers:
//   stream      the item being run
//   context     PPCContext
//   low, high   host address of guest address 0, below and from low_end
//   low_end     the first guest address that is reached through high
//   window      low_end - 0xFFFF
//   integer     the last integer result
//   real        the last floating-point result
//   vector      the last vector result
//   entries     maps a guest address to the offset of its stream
//   streams     the start of all streams
//   ra          the guest address that returns to the host
//   fp_state    nonzero when floating-point has to run in the interpreter
//   keep        all ones, or the sign bits when denormals are flushed
//   exponent    the exponent bits of four floats
#define XE_PIECE_PARAMETERS                                              \
  const uint8_t *stream, uint8_t *context, uint8_t *low, uint8_t *high,  \
      uint32_t low_end, uint32_t window, uint64_t integer, double real,  \
      uint8x16_t vector, const uint8_t *entries, const uint8_t *streams, \
      uint32_t ra, uint32_t fp_state, uint32x4_t keep, uint32x4_t exponent
#define XE_PIECE_ARGUMENTS                                                     \
  stream, context, low, high, low_end, window, integer, real, vector, entries, \
      streams, ra, fp_state, keep, exponent
#define XE_PIECE_CALL __attribute__((preserve_none))
#define XE_PIECE_INLINE inline __attribute__((always_inline))

// Returns the guest address to go on from. Bit 0 is set if the instruction
// there has to run in the interpreter.
typedef XE_PIECE_CALL uint32_t Piece(XE_PIECE_PARAMETERS);

// Instruction flags. The special register is the flag of moves to and from it,
// and the format that of vpkd3d128 and vupkd3d128.
enum : uint32_t {
  kRc = 1,    // Record form.
  kZero = 2,  // rA is the constant 0.
  kWide = 4,  // 64-bit compare, wrapping mask or whole register.
  // Branches have BO without its hints.
  kCounterIsZero = 2,
  kIgnoreCounter = 4,
  kIfSet = 8,
  kIgnoreCr = 0x10,
  kAlways = kIgnoreCr | kIgnoreCounter,
  kLink = 0x20,       // Sets the link register.
  kFar = 0x40,        // Leaves the function.
  kLoops = 0x80,      // Branches backwards.
  kInline = 0x100,    // With kLink: the called function follows.
  kCrDistance = 8,    // Bits 8-10: how far back the CR field was written.
  kCrBit = 11,        // Bits 11-12: which bit of that field.
  kDead = 0x10000,    // The result is overwritten before the piece ends.
  kDeadCr = 0x20000,  // The CR field is overwritten before it is read.
};

// Where an operand comes from.
enum : uint8_t {
  kStream = 0,   // The register named in the stream.
                 // 1-3: the result of the instruction that far back.
  kUpdated = 4,  // + distance (1-3): the rA it updated.
  kCarried = 8,  // The last result before this piece.
  kSame = 0x40,  // + 4 * distance + operand: the register it read there.
};

enum class Immediate : uint8_t {
  kNone,
  kSigned,     // Sign extended 16 bits.
  kUnsigned,   // 16 bits.
  kField,      // The rA field.
  kShift,      // Shift amount.
  kRotate32,   // Rotation to the right and 32-bit mask.
  kRotate64,   // Rotation to the right and 64-bit mask.
  kOffset,     // Vector byte offset.
  kCrBits,     // Three CR bits.
  kPermute,    // Index of a word permutation.
  kInsert,     // Word permutation and blend mask.
  kCrMask,     // The CR fields to move.
  kPack,       // How to place packed data.
  kWord,       // Byte offset of a word.
  kScaleUp,    // 2^n as a float.
  kScaleDown,  // 2^-n as a float.
};

// The operands of an instruction. A register is 'r', 'f', 'v' or 0.
struct Form {
  char a = 0, b = 0, c = 0, s = 0;  // rA, rB, rC and rS (or rD) as sources.
  char dest = 0;
  bool dest_in_a = false;  // The result goes to the register in the rA field.
  bool update = false;     // rA receives the address.
  bool cr = false;         // Writes the CR field crfD.
  Immediate immediate = Immediate::kNone;
  bool cr_bit = false;    // Reads the CR bit BI.
  bool relative = false;  // Has a branch target in the same function.
  bool absolute = false;  // Has a guest address as its target.
  bool link = false;      // Has the address after it.
  bool ends = false;      // Nothing follows it in a piece.
  // A float result is exactly a single, or a vector result was flushed.
  uint8_t clean = 0;
  bool rounds = false;  // Reads the floating-point state.
  bool single = false;  // Single precision arithmetic on checked operands.
  bool memory = false;  // Loads or stores at rA + displacement.
};

struct Instruction {
  PPCOpcode op;
  uint32_t flags;
  uint8_t a, b, c, s;
  Form form;
};
static_assert(sizeof(Instruction) == 32);

struct Known {
  Piece* piece;
  const Instruction* instructions;
  uint32_t count;
};

// The pieces in interpreter_piece_list.inc, compiled in kParts files. The last
// part may have any number of pieces.
constexpr int kParts = 65;
constexpr size_t kPiecesPerPart = 660;
template <int part>
std::span<const Known> Part();

// Leaves the instruction with the index in `integer` to the interpreter.
XE_PIECE_CALL uint32_t Unusual(XE_PIECE_PARAMETERS);
// Leaves the stream before the item in `stream`.
XE_PIECE_CALL uint32_t Yield(XE_PIECE_PARAMETERS);

// How a definition ends.
enum class Next {
  kFallThrough,
  kUnusual,  // Changed nothing. The interpreter has to run it.
  kJump,     // Goes to the item in `stream`.
  kYield,    // The same, but the thread is asked to stop.
  kReturn,   // Leaves the streams with the guest address in `integer`.
};

// For the common side of a check. [[likely]] would make the other side cold,
// and the compiler moves cold code to functions of its own, which costs every
// piece a stack frame. The compiler only sees this in the condition of a branch
// itself.
#define XE_USUALLY(condition) \
  __builtin_expect_with_probability(!!(condition), 1, 0.9)

template <typename T>
XE_PIECE_INLINE T Load(const uint8_t* p) {
  T value;
  std::memcpy(&value, p, sizeof(T));
  return value;
}
template <typename T>
XE_PIECE_INLINE void Store(uint8_t* p, T value) {
  std::memcpy(p, &value, sizeof(T));
}

// Where a piece goes next. The compiler must not move these loads to where the
// address is used: they run while the piece does its work.
template <typename T>
XE_PIECE_INLINE T LoadEarly(const uint8_t* p) {
  typedef T __attribute__((aligned(1), may_alias)) Unaligned;
  return *reinterpret_cast<const volatile Unaligned*>(p);
}

// The offset of the stream for a guest address, or 0. Another thread may clear
// it at any time.
XE_PIECE_INLINE uint32_t LoadEntry(const uint8_t* entries, uint64_t pc) {
  return __atomic_load_n(reinterpret_cast<const uint32_t*>(entries + pc),
                         __ATOMIC_RELAXED);
}

// Guest memory. Each access has to be one native instruction that
// MMIOHandler can decode when it faults.
template <typename T>
XE_PIECE_INLINE T LoadGuest(const uint8_t* p) {
  typedef T __attribute__((aligned(1), may_alias)) Unaligned;
  return *reinterpret_cast<const volatile Unaligned*>(p);
}
template <typename T>
XE_PIECE_INLINE void StoreGuest(uint8_t* p, T value) {
  typedef T __attribute__((aligned(1), may_alias)) Unaligned;
  *reinterpret_cast<volatile Unaligned*>(p) = value;
}

// A CR field as it is stored: four bytes for LT, GT, EQ and SO.
struct CrField {
  uint32_t value;
  // LT, GT, EQ and SO again, for a branch in the same piece.
  bool bits[4];
};

struct Operand {
  uint64_t r;
  double f;
  uint8x16_t v;
};

// Pieces load this many operands at their start. More would not fit in the
// registers, and are loaded where they are used.
constexpr size_t kEarlyItems = 10;

template <size_t count, size_t words>
struct Frame {
  XE_PIECE_INLINE uint32_t Item(size_t offset) const {
    size_t i = (offset - 8) / 4;
    return i < kEarlyItems ? items[i] : Load<uint32_t>(piece_stream + offset);
  }

  const uint8_t* stream;
  uint8_t* context;
  uint8_t* low;
  uint8_t* high;
  uint32_t low_end;
  uint32_t window;
  uint64_t integer;
  double real;
  uint8x16_t vector;
  const uint8_t* entries;
  const uint8_t* streams;
  uint32_t ra;
  uint32_t fp_state;
  uint32x4_t keep;
  uint32x4_t exponent;

  const uint8_t* piece_stream;  // `stream`, before a branch changes it.
  Operand carried;
  Operand operands[count][4];
  Operand results[count];
  uint64_t updated[count];
  CrField cr[count];
  uint8_t* bases[count];
  uint32_t items[words + 1];  // The first operands in the stream.
  int64_t relative;           // The distance to a branch target.
  Piece* piece;               // The one to jump to.
};

constexpr size_t kRegisterA = 0, kRegisterB = 1, kRegisterC = 2, kRegisterS = 3;

constexpr size_t ImmediateSize(Immediate kind) {
  switch (kind) {
    case Immediate::kNone:
      return 0;
    case Immediate::kRotate32:
      return 8;
    case Immediate::kRotate64:
    case Immediate::kCrBits:
      return 12;
    default:
      return 4;
  }
}

struct Offsets {
  uint16_t registers[4];
  uint16_t immediate, dest, cr, cr_bit, relative, absolute, link;
};

// Where the operands of each instruction are in the stream item. Make in
// interpreter_streams.cc writes them in the same order.
template <size_t count>
struct Layout {
  Offsets offsets[count] = {};
  size_t size = 8;

  constexpr explicit Layout(const Instruction (&code)[count]) {
    auto take = [&](uint16_t& offset, bool present, size_t bytes = 4) {
      if (present) {
        offset = uint16_t(size);
        size += bytes;
      }
    };
    for (size_t i = 0; i < count; i++) {
      const Instruction& in = code[i];
      const Form& form = in.form;
      Offsets& to = offsets[i];
      take(to.registers[kRegisterB], form.b && in.b == kStream);
      take(to.registers[kRegisterC], form.c && in.c == kStream);
      take(to.registers[kRegisterS], form.s && in.s == kStream);
      take(to.registers[kRegisterA],
           form.a && (in.a == kStream || form.update));
      take(to.immediate, form.immediate != Immediate::kNone,
           ImmediateSize(form.immediate));
      take(to.dest, form.dest != 0);
      take(to.cr, form.cr);
      take(to.cr_bit, form.cr_bit);
      take(to.relative, form.relative);
      take(to.absolute, form.absolute);
      take(to.link, form.link);
    }
  }
};

// Loads and stores that share a base register check it once. Displacements
// have 16 bits, so a base at least 0x8000 inside either half is enough.
template <size_t count>
struct Groups {
  // The first instruction with the same base, or -1 if there is only one.
  int8_t first[count] = {};

  // Names the value of an operand: where it was loaded or computed.
  static constexpr uint32_t Value(const Instruction (&code)[count], size_t i,
                                  size_t operand) {
    const Instruction& in = code[i];
    uint8_t source = operand == kRegisterA   ? in.a
                     : operand == kRegisterB ? in.b
                     : operand == kRegisterC ? in.c
                                             : in.s;
    if (source == kStream) {
      return uint32_t(i * 4 + operand);
    }
    if (source == kCarried) {
      return 0x1000;
    }
    if (source & kSame) {
      return Value(code, i - ((source & 0x3F) >> 2), source & 3);
    }
    return uint32_t(i - (source & 3)) + (source & kUpdated ? 0x3000 : 0x2000);
  }

  constexpr explicit Groups(const Instruction (&code)[count]) {
    auto shares = [&](size_t i) {
      return code[i].form.memory && !(code[i].flags & kZero);
    };
    for (size_t i = 0; i < count; i++) {
      first[i] = -1;
      if (!shares(i)) {
        continue;
      }
      uint32_t base = Value(code, i, kRegisterA);
      for (size_t j = 0; j < count; j++) {
        if (j != i && shares(j) && Value(code, j, kRegisterA) == base) {
          first[i] = int8_t(j < i ? j : i);
          break;
        }
      }
    }
  }
};

// CR0 or CR6 after a comparison with zero, as four bytes: LT, GT, EQ and SO.
XE_PIECE_INLINE uint32_t SummaryOverflow(const uint8_t* context) {
  return uint32_t(context[offsetof(PPCContext, xer_so)]) << 24;
}

// What a definition sees of its instruction.
template <typename Code, size_t index>
struct Current {
  static constexpr Instruction kSelf = Code::kInstructions[index];
  static constexpr Offsets kOffsets = Code::kLayout.offsets[index];
  static constexpr uint32_t kFlags = kSelf.flags & ~(kDead | kDeadCr);
  static constexpr size_t kIndex = index;

  typename Code::Frame_& frame;
  // The operands.
  Operand &a, &b, &c, &s;
  // The results, stored by Sequence.
  Operand& d;
  uint64_t& updated;
  CrField& cr;

  XE_PIECE_INLINE explicit Current(typename Code::Frame_& f)
      : frame(f),
        a(f.operands[index][kRegisterA]),
        b(f.operands[index][kRegisterB]),
        c(f.operands[index][kRegisterC]),
        s(f.operands[index][kRegisterS]),
        d(f.results[index]),
        updated(f.updated[index]),
        cr(f.cr[index]) {
    Fetch<kRegisterB, kSelf.form.b, kSelf.b>();
    Fetch<kRegisterC, kSelf.form.c, kSelf.c>();
    Fetch<kRegisterS, kSelf.form.s, kSelf.s>();
    if constexpr (kFlags & kZero) {
      a.r = 0;
    }
    Fetch<kRegisterA, kSelf.form.a, kSelf.a>();
  }

  template <size_t operand, char kind, uint8_t source>
  XE_PIECE_INLINE void Fetch() {
    Operand& to = frame.operands[index][operand];
    if constexpr (kind == 0) {
      return;
    } else if constexpr (source == kStream) {
      const uint8_t* from = Register(kOffsets.registers[operand]);
      if constexpr (kind == 'r') {
        to.r = Load<uint64_t>(from);
      } else if constexpr (kind == 'f') {
        to.f = Load<double>(from);
      } else {
        to.v = Load<uint8x16_t>(from);
      }
    } else if constexpr (source == kCarried) {
      to = frame.carried;
    } else if constexpr (source & kSame) {
      to = frame.operands[index - ((source & 0x3F) >> 2)][source & 3];
    } else if constexpr (source & kUpdated) {
      to.r = frame.updated[index - (source & 3)];
    } else {
      to = frame.results[index - source];
    }
  }

  // Whether an operand comes from an instruction in this piece whose result has
  // this kind of `clean`.
  template <uint8_t kind>
  static constexpr bool IsClean(size_t operand) {
    return Code::template IsClean<kind>(index, operand);
  }

  XE_PIECE_INLINE uint32_t Item(size_t offset) const {
    return frame.Item(offset);
  }
  XE_PIECE_INLINE uint8_t* Register(size_t offset) const {
    return frame.context + Item(offset);
  }

  XE_PIECE_INLINE int64_t simm() const {
    return int32_t(Item(kOffsets.immediate));
  }
  XE_PIECE_INLINE uint32_t imm(size_t offset = 0) const {
    return Item(kOffsets.immediate + offset);
  }

  template <typename T>
  XE_PIECE_INLINE T Get(size_t offset) const {
    return Load<T>(frame.context + offset);
  }
  template <typename T>
  XE_PIECE_INLINE void Set(size_t offset, T value) const {
    Store<T>(frame.context + offset, value);
  }
  XE_PIECE_INLINE PPCContext* ppc() const {
    return reinterpret_cast<PPCContext*>(frame.context);
  }

  template <typename T>
  XE_PIECE_INLINE void Compare(T x, T y) {
    cr.value = (x == y  ? 0x10000u
                : x < y ? 1u
                        : 0x100u) |
               SummaryOverflow(frame.context);
    cr.bits[0] = x < y;
    cr.bits[1] = x > y;
    cr.bits[2] = x == y;
    cr.bits[3] = Get<uint8_t>(offsetof(PPCContext, xer_so)) != 0;
  }
  XE_PIECE_INLINE void Record(uint64_t value) {
    if constexpr (kFlags & kRc) {
      Compare<int32_t>(int32_t(value), 0);
    }
  }

  // Guest memory at the low 32 bits of `address`, aligned. These have two
  // instructions with a predictable branch. Without the empty statements the
  // compiler merges them and selects the address, and every load would wait for
  // the comparison.
  template <typename T, uint32_t alignment = 1>
  XE_PIECE_INLINE T LoadFrom(uint64_t address) {
    constexpr uint32_t kMask = ~(alignment - 1);
    if ((uint32_t(address) & kMask) < frame.low_end) [[likely]] {
      return LoadGuest<T>(frame.low + (address & kMask));
    }
    __asm__ volatile("");
    T value = LoadGuest<T>(frame.high + (address & kMask));
    __asm__ volatile("");
    return value;
  }
  template <typename T, uint32_t alignment = 1>
  XE_PIECE_INLINE void StoreTo(uint64_t address, T value) {
    constexpr uint32_t kMask = ~(alignment - 1);
    if ((uint32_t(address) & kMask) < frame.low_end) [[likely]] {
      StoreGuest<T>(frame.low + (address & kMask), value);
    } else {
      __asm__ volatile("");
      StoreGuest<T>(frame.high + (address & kMask), value);
      __asm__ volatile("");
    }
  }
  template <uint32_t alignment = 1>
  XE_PIECE_INLINE uint8_t* Host(uint64_t address) const {
    constexpr uint32_t kMask = ~(alignment - 1);
    return ((uint32_t(address) & kMask) < frame.low_end ? frame.low
                                                        : frame.high) +
           (address & kMask);
  }

  // Whether instructions in the piece load or store at the same rA.
  static constexpr bool kShared = Code::kGroups.first[index] >= 0;

  // Checks the shared rA, once. False if the accesses may be in both halves.
  XE_PIECE_INLINE bool CheckBase() {
    if constexpr (Code::kGroups.first[index] == int(index)) {
      uint32_t base = uint32_t(a.r);
      uint8_t* half;
      if (XE_USUALLY(base - 0x8000 < frame.window)) {
        half = frame.low;
      } else if (base - frame.low_end - 0x8000 <
                 uint32_t(-0x10000) - frame.low_end) {
        half = frame.high;
      } else {
        return false;
      }
      frame.bases[index] = half + base;
    }
    return true;
  }
  XE_PIECE_INLINE uint8_t* SharedHost() const {
    return frame.bases[Code::kGroups.first[index]] + simm();
  }

  XE_PIECE_INLINE bool PreemptRequested() const {
    return Get<uint8_t>(offsetof(PPCContext, preempt_requested)) != 0;
  }

  // Whether a guest address is not in a stream.
  XE_PIECE_INLINE bool MustReturn(uint64_t target) const {
    return uint32_t(target) == frame.ra ||
           int32_t(target) > int32_t(0x9FFFFFFF);
  }

  // Continues at a guest address.
  template <bool checks_preemption>
  XE_PIECE_INLINE Next Go(uint64_t target) {
    frame.integer = target;
    if (!XE_USUALLY(!MustReturn(target) &&
                    !(checks_preemption && PreemptRequested()))) {
      return Next::kReturn;
    }
    frame.stream = frame.streams + LoadEntry(frame.entries, target);
    frame.piece = Load<Piece*>(frame.stream);
    return Next::kJump;
  }
};

template <PPCOpcode op>
struct Definition;

template <PPCOpcode op_, uint32_t flags = 0, uint8_t a = 0, uint8_t b = 0,
          uint8_t c = 0, uint8_t s = 0>
struct I {
  static constexpr PPCOpcode op = op_;
  static constexpr Instruction kInstruction = {
      op_, flags, a, b, c, s, Definition<op_>::MakeForm(flags)};
};

template <typename... Is>
struct Sequence {
  static constexpr size_t kCount = sizeof...(Is);
  static constexpr Instruction kInstructions[] = {Is::kInstruction...};
  static constexpr Layout<kCount> kLayout{kInstructions};
  static constexpr Groups<kCount> kGroups{kInstructions};

  static constexpr size_t kWords = (kLayout.size - 8) / 4;
  using Frame_ = Frame<kCount, kWords>;

  template <size_t i>
  XE_PIECE_INLINE static uint32_t DestOffset(const Frame_& frame) {
    return frame.Item(kLayout.offsets[i].dest);
  }

  template <uint8_t kind>
  static constexpr bool IsClean(size_t i, size_t operand) {
    const Instruction& in = kInstructions[i];
    uint8_t source = operand == kRegisterA   ? in.a
                     : operand == kRegisterB ? in.b
                     : operand == kRegisterC ? in.c
                                             : in.s;
    if (source & kSame) {
      size_t from = i - ((source & 0x3F) >> 2);
      // An earlier instruction checked it.
      return (kind == 1 && kInstructions[from].form.single) ||
             IsClean<kind>(from, source & 3);
    }
    if (source < 1 || source > 3) {
      return false;
    }
    size_t from = i - source;
    uint8_t clean = kInstructions[from].form.clean;
    return clean == kind || (clean == 2 && IsClean<kind>(from, kRegisterB));
  }

  template <char kind>
  XE_PIECE_INLINE static void StoreResult(uint8_t* to, const Operand& value) {
    if constexpr (kind == 'r') {
      Store(to, value.r);
    } else if constexpr (kind == 'f') {
      Store(to, value.f);
    } else {
      Store(to, value.v);
    }
  }

  template <size_t i>
  XE_PIECE_INLINE static void StoreCr(Frame_& frame) {
    constexpr Form form = kInstructions[i].form;
    size_t offset = form.dest == 'v' ? offsetof(PPCContext, cr6)
                                     : offsetof(PPCContext, cr0);
    if constexpr (form.cr) {
      offset = frame.Item(kLayout.offsets[i].cr);
    }
    Store(frame.context + offset, frame.cr[i].value);
  }

  // Whether one of the first `count` instructions did not store its result.
  static constexpr bool SkipsStores(size_t count) {
    for (size_t i = 0; i < count; i++) {
      if (kInstructions[i].flags & (kDead | kDeadCr)) {
        return true;
      }
    }
    return false;
  }

  // Results that no later instruction needs were not stored. The interpreter
  // needs them if it takes over in the middle of the piece. A later instruction
  // may have replaced one already, so all are stored again in their order.
  template <size_t i>
  XE_PIECE_INLINE static void StoreAgain(Frame_& frame) {
    constexpr Instruction in = kInstructions[i];
    if constexpr (in.form.update) {
      Store(
          frame.context + frame.Item(kLayout.offsets[i].registers[kRegisterA]),
          frame.updated[i]);
    }
    if constexpr (in.form.dest != 0) {
      StoreResult<in.form.dest>(frame.context + DestOffset<i>(frame),
                                frame.results[i]);
    }
    if constexpr (Definition<in.op>::WritesCr(in.flags)) {
      StoreCr<i>(frame);
    }
  }

  template <typename Instruction_, size_t i>
  XE_PIECE_INLINE static Next Step(Frame_& frame) {
    using Definition_ = Definition<Instruction_::op>;
    constexpr Instruction in = kInstructions[i];
    constexpr Form form = in.form;
    Current<Sequence, i> current(frame);
    Next next = Definition_::Run(current);
    if (!XE_USUALLY(next != Next::kUnusual)) {
      if constexpr (SkipsStores(i)) {
        [&]<size_t... earlier>(std::index_sequence<earlier...>)
            __attribute__((always_inline)) {
              (StoreAgain<earlier>(frame), ...);
            }(std::make_index_sequence<i>());
      }
      frame.integer = i;
      return next;
    }
    if constexpr (form.update) {
      Store(
          frame.context + frame.Item(kLayout.offsets[i].registers[kRegisterA]),
          frame.updated[i]);
      frame.integer = frame.updated[i];
    }
    if constexpr (form.dest != 0) {
      if constexpr (!(in.flags & kDead)) {
        StoreResult<form.dest>(frame.context + DestOffset<i>(frame),
                               frame.results[i]);
      }
      if constexpr (form.dest == 'r') {
        frame.integer = frame.results[i].r;
      } else if constexpr (form.dest == 'f') {
        frame.real = frame.results[i].f;
      } else {
        frame.vector = frame.results[i].v;
      }
    }
    if constexpr (Definition_::WritesCr(in.flags) && !(in.flags & kDeadCr)) {
      StoreCr<i>(frame);
    }
    return next;
  }

  XE_PIECE_CALL __attribute__((aligned(64))) static uint32_t run(
      XE_PIECE_PARAMETERS) {
    constexpr bool kFallsThrough =
        Definition<kInstructions[kCount - 1].op>::FallsThrough(
            kInstructions[kCount - 1].flags);
    const uint8_t* after = stream + kLayout.size;
    Piece* piece = nullptr;
    if constexpr (kFallsThrough) {
      piece = LoadEarly<Piece*>(after);
    }
    Frame_ frame;
    frame.stream = stream;
    frame.piece_stream = stream;
    frame.context = context;
    frame.low = low;
    frame.high = high;
    frame.low_end = low_end;
    frame.window = window;
    frame.integer = integer;
    frame.real = real;
    frame.vector = vector;
    frame.entries = entries;
    frame.streams = streams;
    frame.ra = ra;
    frame.fp_state = fp_state;
    frame.keep = keep;
    frame.exponent = exponent;
    frame.carried = {integer, real, vector};
    constexpr size_t kRelative = kLayout.offsets[kCount - 1].relative;
    if constexpr (kRelative != 0) {
      frame.relative = LoadEarly<int32_t>(stream + kRelative);
    }
    for (size_t i = 0; i < kWords && i < kEarlyItems; i++) {
      if (8 + i * 4 == kRelative) {
        continue;
      }
      frame.items[i] = Load<uint32_t>(stream + 8 + i * 4);
    }
    Next next = Next::kFallThrough;
    [&]<size_t... i>(std::index_sequence<i...>) __attribute__((always_inline)) {
      (void)(((next = Step<Is, i>(frame)) == Next::kFallThrough) && ...);
    }(std::make_index_sequence<kCount>());
    integer = frame.integer;
    real = frame.real;
    vector = frame.vector;
    fp_state = frame.fp_state;
    switch (next) {
      case Next::kFallThrough:
        if constexpr (kFallsThrough) {
          stream = after;
          [[clang::musttail]] return piece(XE_PIECE_ARGUMENTS);
        } else {
          __builtin_unreachable();
        }
      case Next::kJump:
        stream = frame.stream;
        [[clang::musttail]] return frame.piece(XE_PIECE_ARGUMENTS);
      case Next::kYield:
        stream = frame.stream;
        [[clang::musttail]] return Yield(XE_PIECE_ARGUMENTS);
      case Next::kUnusual:
        [[clang::musttail]] return Unusual(XE_PIECE_ARGUMENTS);
      case Next::kReturn:
        return uint32_t(integer);
    }
    __builtin_unreachable();
  }
};

}  // namespace xe::cpu::backend::pieces

#endif  // XENIA_CPU_BACKEND_INTERPRETER_PIECES_H_
