/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// Link short, straight-line integer paths that end at a store,
// direct call, branch, or return. No instruction bytes, register numbers,
// displacements or target addresses are compiled into the executable.
namespace short_path {
using Slot = DispatchCache::Path;
using Arg = DispatchCache::Operand;
enum Kind : unsigned {
  Invalid,
  Immediate,
  Add,
  Move,
  Or,
  Rotate,
  Plus,
  Minus,
  OrImm,
  Word,
  Byte,
  Half,
  SignedHalf,
  Doubleword,
  Indexed,
  Float,
  GetLink,
  SetLink,
  Store,
  StoreByte,
  StoreHalf,
  StoreDouble,
  StoreFloat,
  Signed,
  Unsigned,
  SignedReg,
  UnsignedReg,
  Branch,
  Jump,
  Call,
  Return,
};
static_assert(Return < 32);
// Register routing is selected on decode, so an inlined use needs no
// run-time register comparison. Sources can cross another operation.
constexpr unsigned prev = 32, older = 64, rhs = 128;
constexpr bool writes(Kind k) {
  return k >= Immediate && k <= GetLink && k != Float;
}
constexpr bool terminal(Kind k) {
  return (k >= Store && k <= StoreFloat) || k >= Branch;
}
inline Kind classify(uint32_t word, Arg& arg) {
  const auto d = uint8_t(word >> 21 & 31), a = uint8_t(word >> 16 & 31),
             b = uint8_t(word >> 11 & 31);
  arg = {d, a, b, 0, uint32_t(int16_t(word))};
  switch (word >> 26) {
    case 14:
    case 15:
      if (word >> 26 == 15) {
        arg.imm = word << 16;
      }
      return a ? Add : Immediate;
    case 24:
      arg = {a, d, 0, 0, uint16_t(word)};
      return OrImm;
    case 10:
    case 11:
      if (d & 3) {
        return Invalid;
      }
      if (word >> 26 == 10) {
        arg.imm = uint16_t(word);
        return Unsigned;
      }
      return Signed;
    case 16:
      // Preserve the existing back-edge monitors, count tests and links.
      if ((word & 0xfe800003u) != 0x40800000u || int16_t(word) < 0) {
        return Invalid;
      }
      arg.shift = uint8_t(bool(d & 8));
      return Branch;
    case 18:
      if ((word & 2) || (!(word & 1) && (word & 0x02000000u))) {
        return Invalid;
      }
      arg.imm = uint32_t(int32_t(word << 6) >> 6) & ~3u;
      return (word & 1) ? Call : Jump;
    case 19:
      return word == 0x4e800020u ? Return : Invalid;
    case 21: {
      unsigned mb = word >> 6 & 31, me = word >> 1 & 31;
      if ((word & 1) || mb > me) {
        return Invalid;
      }
      arg = {a, d, 0, b, (0xffffffffu >> mb) & (0xffffffffu << (31 - me))};
      return Rotate;
    }
    case 31:
      switch (word & 2047) {
        case 0:
          return (d & 3) ? Invalid : SignedReg;
        case 64:
          return (d & 3) ? Invalid : UnsignedReg;
        case 888:
          if (is_delay_hint(word)) {
            return Invalid;
          }
          arg = {a, d, b, 0, 0};
          return b == d ? Move : Or;
        case 532:
          return Plus;
        case 80:
          return Minus;
        case 46:
          return a ? Indexed : Invalid;
        case 678:
          return a == 8 && b == 0 ? GetLink : Invalid;
        case 934:
          arg.a = d;
          return a == 8 && b == 0 ? SetLink : Invalid;
        default:
          return Invalid;
      }
    default:
      break;
  }
  if (!a) {
    return Invalid;
  }
  switch (word >> 26) {
    case 32:
      return Word;
    case 34:
      return Byte;
    case 36:
      return Store;
    case 38:
      return StoreByte;
    case 40:
      return Half;
    case 42:
      return SignedHalf;
    case 44:
      return StoreHalf;
    case 48:
      return Float;
    case 52:
      return StoreFloat;
    case 58:
      return (word & 3) ? Invalid : Doubleword;
    case 62:
      return (word & 3) ? Invalid : StoreDouble;
    default:
      return Invalid;
  }
}

template <unsigned id>
__attribute__((always_inline)) inline bool issue(Context* c, Mapping bias,
                                                 const Arg& arg, uint64_t& x,
                                                 uint64_t& y) {
  constexpr auto k = Kind(id & 31);
  static_assert(k != Invalid && k < Branch);
  auto* r = c->r;
  const uint64_t a = (id & prev) ? x : (id & older) ? y : r[arg.a];
  const uint64_t b = (id & rhs) ? x : r[arg.b];
  uint64_t value = 0;
  if constexpr (k == Immediate) {
    value = int32_t(arg.imm);
  } else if constexpr (k == Add) {
    value = a + int32_t(arg.imm);
  } else if constexpr (k == Move) {
    value = a;
  } else if constexpr (k == Or) {
    value = a | b;
  } else if constexpr (k == Rotate) {
    value = std::rotl(uint32_t(a), int(arg.shift)) & arg.imm;
  } else if constexpr (k == Plus) {
    value = a + b;
  } else if constexpr (k == Minus) {
    value = b - a;
  } else if constexpr (k == OrImm) {
    value = a | arg.imm;
  } else if constexpr (k == GetLink) {
    value = c->lr;
  } else if constexpr (k == SetLink) {
    c->lr = a;
  } else if constexpr (k == Signed || k == SignedReg) {
    compare(c, arg.d, int32_t(a), int32_t(k == Signed ? arg.imm : b));
  } else if constexpr (k == Unsigned || k == UnsignedReg) {
    compare(c, arg.d, uint32_t(a), uint32_t(k == Unsigned ? arg.imm : b));
  } else {
    uint32_t ea = uint32_t(a) + (k == Indexed ? uint32_t(b) : arg.imm);
    if constexpr (k == Word || k == Indexed || k == Float || k == Store ||
                  k == StoreFloat) {
      if (may_be_mmio(ea)) {
        return false;
      }
    }
    auto* ptr = bias.translate(c, ea);
    if constexpr (k == Word || k == Indexed) {
      value = load_ram<uint32_t>(ptr);
    } else if constexpr (k == Doubleword) {
      value = load_ram<uint64_t>(ptr);
    } else if constexpr (k == Half) {
      value = load_ram<uint16_t>(ptr);
    } else if constexpr (k == SignedHalf) {
      value = int16_t(load_ram<uint16_t>(ptr));
    } else if constexpr (k == Byte) {
      value = load_ram<uint8_t>(ptr);
    } else if constexpr (k == Float) {
      c->f[arg.d] = std::bit_cast<float>(load_ram<uint32_t>(ptr));
    } else if constexpr (k == StoreFloat) {
      store_ram(ptr, std::bit_cast<uint32_t>(float(c->f[arg.d])));
    } else {
      const auto src = (id & rhs) ? x : r[arg.d];
      if constexpr (k == Store) {
        store_ram(ptr, uint32_t(src));
      } else if constexpr (k == StoreDouble) {
        store_ram(ptr, src);
      } else if constexpr (k == StoreByte) {
        store_ram(ptr, uint8_t(src));
      } else if constexpr (k == StoreHalf) {
        store_ram(ptr, uint16_t(src));
      } else {
        static_assert(k == Store);
      }
    }
  }
  // Always make prior results visible before an operation that can fault.
  if constexpr (writes(k)) {
    r[arg.d] = value;
  }
  y = x;
  x = value;
  return true;
}

template <unsigned bytes>
__attribute__((always_inline)) inline bool unchanged(const Slot& p,
                                                     const uint8_t* live,
                                                     uint32_t word) {
  auto* copy = reinterpret_cast<const uint8_t*>(p.code);
  if constexpr (bytes == 12) {
    auto delta = veor_u8(vld1_u8(live + 4), vld1_u8(copy + 4));
    return xe::byte_swap(p.code[0]) == word &&
           !vget_lane_u64(vreinterpret_u64_u8(delta), 0);
  } else {
    auto diff = veorq_u8(vld1q_u8(live), vld1q_u8(copy));
    if constexpr (bytes > 16) {
      diff |=
          veorq_u8(vld1q_u8(live + bytes - 16), vld1q_u8(copy + bytes - 16));
    }
    return !vmaxvq_u32(vreinterpretq_u32_u8(diff));
  }
}

template <unsigned... code>
XE_INTERP_TAIL uint32_t execute(Context* c, DispatchCache* cache, uint32_t pc,
                                uint32_t word, uint32_t ra, Mapping bias) {
  constexpr unsigned count = sizeof...(code), bytes = 4 * count;
  static_assert(count >= 3 && count <= 8);
  constexpr unsigned tokens[] = {code...};
  constexpr Kind last = Kind(tokens[count - 1] & 31);
  const auto& p = cache->paths[(pc >> 2) & DispatchCache::kPathMask];
  if (__builtin_expect(p.pc != pc || ra - pc < bytes, 0)) {
    [[clang::musttail]] return unchain(c, cache, pc, word, ra, bias);
  }
  if (__builtin_expect(!unchanged<bytes>(p, bias.low + pc, word), 0)) {
    [[clang::musttail]] return refill(c, cache, pc, bias.instruction(pc), ra,
                                      bias);
  }
  uint64_t x = 0, y = 0;
  unsigned index = 0;
  auto step = [&]<unsigned id>() __attribute__((always_inline)) {
    if constexpr ((id & 31) < Branch) {
      if (!issue<id>(c, bias, p.args[index], x, y)) {
        return false;
      }
    }
    ++index;
    return true;
  };
  if (!(step.template operator()<code>() && ...)) {
    return pc + index * 4;
  }
  uint32_t next = pc + bytes;
  unsigned slot = uint16_t(p.links);
  if constexpr (last >= Branch) {
    if constexpr (last == Call) {
      c->lr = next;
    }
    bool take = true;
    if constexpr (last == Branch) {
      const auto& br = p.args[count - 1];
      take = bool(cr(c)[br.a]) == bool(br.shift);
    }
    if (take) {
      if constexpr (last == Return) {
        next = uint32_t(c->lr) & ~3u;
        slot = (next >> 2) & DispatchCache::kEntryMask;
      } else {
        next = p.target;
        slot = p.links >> 16;
      }
      if (next < 0x10000 || next >= 0xe0000000 ||
          next - kCallbackBase < kCallbackSize ||
          __atomic_load_n(&c->preempt_requested, __ATOMIC_RELAXED)) {
        return next;
      }
    }
  }
  if (next == ra || !(next & 4095)) {
    return next;
  }
  // The slot address is stable. Its handler can change on every visit,
  // including immediately after a store to a successor instruction.
  const auto& edge = cache->entries[slot];
  const uint32_t live = bias.instruction(next);
  auto fn = edge.resolve(live);
  [[clang::musttail]] return fn(c, cache, next, live, ra, bias);
}

constexpr uint64_t key(std::initializer_list<unsigned> ids) {
  uint64_t result = 0;
  for (auto id : ids) {
    result = (result << 8) | id;
  }
  return result;
}
struct Pattern {
  uint64_t id;
  Handler fn;
};
#define XE_PATH(...) \
  Pattern { key({__VA_ARGS__}), execute<__VA_ARGS__> }
constexpr Pattern patterns[] = {
    XE_PATH(Doubleword, Doubleword, Doubleword, Doubleword, Doubleword,
            Doubleword, Doubleword),
    XE_PATH(Doubleword, Doubleword, Doubleword, Doubleword, Doubleword,
            Doubleword, Doubleword, Doubleword),
    XE_PATH(Doubleword, Doubleword, Doubleword, Doubleword, Doubleword,
            Doubleword),
    XE_PATH(Word, SetLink | prev, Return),
    XE_PATH(Doubleword, Doubleword, Doubleword, Doubleword, Doubleword),
    XE_PATH(Doubleword, Doubleword, Doubleword, Doubleword),
    XE_PATH(Doubleword, Doubleword, Doubleword),
    XE_PATH(Add, Word | prev, SetLink | prev),
    XE_PATH(Word, UnsignedReg, Branch),
    XE_PATH(Doubleword, Doubleword, Doubleword, Word, SetLink | prev, Return),
    XE_PATH(Rotate, Unsigned | prev, Branch),
    XE_PATH(Add, Word | prev, SetLink | prev, Doubleword),
    XE_PATH(Doubleword, Doubleword, Doubleword, Doubleword, Doubleword,
            Doubleword, Doubleword, Word),
    XE_PATH(Doubleword, Doubleword, Doubleword, Doubleword, Doubleword,
            Doubleword, Word, SetLink | prev),
    XE_PATH(Half, Add, Word, Rotate, Indexed | prev, UnsignedReg | prev,
            Branch),
    XE_PATH(Doubleword, Doubleword, Doubleword, Doubleword, Word,
            SetLink | prev, Return),
    XE_PATH(Add, Word | prev, SetLink | prev, Doubleword, Doubleword, Return),
    XE_PATH(Add, Word | prev, SetLink | prev, Doubleword, Return),
    XE_PATH(Word, UnsignedReg | rhs, Branch),
    XE_PATH(Doubleword, Doubleword, Doubleword, Word, SetLink | prev),
    XE_PATH(Word, UnsignedReg | prev, Branch),
    XE_PATH(Add, Add, Add),
    XE_PATH(Add, Word, Indexed, UnsignedReg | older | rhs, Branch),
    XE_PATH(Add, Word | prev, SetLink | prev, Return),
    XE_PATH(Doubleword, Doubleword, Doubleword, Doubleword, Doubleword, Word,
            SetLink | prev, Return),
    XE_PATH(Doubleword, Doubleword, Doubleword, Doubleword, Doubleword,
            Doubleword, Word),
    XE_PATH(Half, Add, Word, Rotate, Indexed | prev, UnsignedReg | prev),
    XE_PATH(Doubleword, Doubleword, Doubleword, Doubleword, Word,
            SetLink | prev),
    XE_PATH(Half, Move, Word, Rotate, Plus | rhs, Rotate | prev, Plus | prev,
            Add | prev),
    XE_PATH(Add, Word | prev, SetLink | prev, Doubleword, Doubleword),
    XE_PATH(Word, Add, Unsigned | prev, Indexed, Add, Rotate | older,
            Rotate | prev),
    XE_PATH(Word, Add | prev, Store | rhs),
    XE_PATH(Immediate, Rotate, Add | older, Rotate, Add | older, Add,
            Add | older, Add | older),
    XE_PATH(Add, Word, Plus, Unsigned, Store),
    XE_PATH(Doubleword, Doubleword, Doubleword, Doubleword, Doubleword, Word,
            SetLink | prev),
    XE_PATH(Rotate, Unsigned | prev, Unsigned | older, Unsigned, Branch),
    XE_PATH(Add, Unsigned | prev, Branch),
    XE_PATH(Word, Immediate, OrImm | prev, Word, Indexed | prev, Rotate | prev,
            Signed | prev, Branch),
    XE_PATH(Move, Move, Move),
    XE_PATH(Half, Move, Word, Rotate, Plus | rhs, Rotate | prev, Plus | prev),
    XE_PATH(Add, Word, Indexed, UnsignedReg | older | rhs),
    XE_PATH(Rotate, Rotate, Minus | prev),
    XE_PATH(Add, Add, Add, Signed),
    XE_PATH(Word, Move, Move | prev, Move | prev, Move | prev, Move | prev,
            Move | prev, Move | prev),
    XE_PATH(Unsigned, Indexed, Add, Rotate | older, Rotate | prev),
    XE_PATH(Word, Add, Unsigned | prev, Indexed, Add, Rotate | older),
    XE_PATH(Immediate, Rotate, Add | older, Rotate, Add | older, Add,
            Add | older),
    XE_PATH(Half, Add, Word, Rotate, Indexed | prev),
    XE_PATH(Move, Immediate, Word | older, Move, Move | prev, Move | prev,
            Move | prev, Move | prev),
    XE_PATH(Move, Add, Add, Unsigned | older),
    XE_PATH(Word, Word, Rotate | older, Unsigned | prev, Rotate, Plus | rhs,
            Rotate | prev),
    XE_PATH(Doubleword, Doubleword, Doubleword, Word),
    XE_PATH(Word, Immediate, OrImm | prev, Word, Indexed | prev, Rotate | prev,
            Signed | prev),
    XE_PATH(Float, Add, StoreFloat),
    XE_PATH(Minus, Rotate | prev, Plus | prev),
    XE_PATH(Indexed, UnsignedReg, Branch),
    XE_PATH(Immediate, Word, Move, OrImm, Immediate, Move | prev, StoreByte),
    XE_PATH(Rotate, Move, Plus | older, UnsignedReg | prev, Branch),
    XE_PATH(Add, Add, SignedReg | older, Branch),
    XE_PATH(Word, Rotate | prev, Unsigned | prev, Branch),
    XE_PATH(Word, Rotate | prev, Unsigned | prev),
    XE_PATH(Doubleword, Doubleword, Doubleword, Doubleword, Word),
    XE_PATH(Word, Word, Add | older),
    XE_PATH(Word, Move, Move | prev, Move | prev, Move | prev, Move | prev,
            Move | prev),
    XE_PATH(Indexed, UnsignedReg | rhs, Branch),
    XE_PATH(Word, Unsigned | prev, Branch),
    XE_PATH(Rotate, Plus | rhs, Rotate | prev),
    XE_PATH(Add, Word, Plus, Unsigned),
    XE_PATH(SetLink, Doubleword, Doubleword, Return),
    XE_PATH(Half, Move, Word, Rotate, Plus | rhs, Rotate | prev),
    XE_PATH(OrImm, Word, Indexed | prev, Rotate | prev, Signed | prev, Branch),
    XE_PATH(Doubleword, Doubleword, Doubleword, Doubleword, Doubleword, Word),
    XE_PATH(Add, Float, Add, Half, Add, Word, Immediate, Add),
    XE_PATH(Add, UnsignedReg, Branch),
    XE_PATH(Doubleword, Doubleword, Return),
    XE_PATH(Move, Immediate, Word | older, Move, Move | prev, Move | prev,
            Move | prev),
    XE_PATH(Rotate, Unsigned | prev, Unsigned | older, Unsigned),
    XE_PATH(Immediate, Rotate, Add | older, Rotate, Add | older, Add),
    XE_PATH(Word, Move, OrImm, Immediate, Move | prev, StoreByte),
    XE_PATH(Immediate, Word, Move, OrImm, Immediate, Move | prev),
    XE_PATH(Add, Half, Add, Word, Immediate, Add, Call),
    XE_PATH(Rotate, Plus | prev, Byte | prev, Unsigned | prev, Branch),
    XE_PATH(Move, Move, Call),
    XE_PATH(Move, Word | prev, Rotate | prev, Unsigned | prev, Branch),
    XE_PATH(Word, Word, Rotate | older, Unsigned | prev, Rotate, Plus | rhs),
    XE_PATH(Word, Immediate, OrImm | prev, Word, Indexed | prev, Rotate | prev),
    XE_PATH(Word, Add, Add),
    XE_PATH(Word, Add, Store),
    XE_PATH(Rotate, UnsignedReg, Branch),
    XE_PATH(Word, Add, Unsigned | prev, Indexed, Add),
    XE_PATH(Word, Indexed | prev, Rotate | prev, Signed | prev, Branch),
    XE_PATH(Word, Move, Move | prev, Move | prev, Move | prev, Move | prev),
    XE_PATH(Doubleword, Add, StoreDouble),
    XE_PATH(Move, Rotate | prev, Unsigned | prev, Branch),
    XE_PATH(Byte, Unsigned | prev, Word, Byte | prev, Rotate | prev, Branch),
    XE_PATH(Add, Float, Add, Half, Add, Word, Immediate),
    XE_PATH(Half, Add, Word),
    XE_PATH(Unsigned, Indexed, Add, Rotate | older),
    XE_PATH(Word, Word, Rotate | older, Unsigned | prev, Rotate, Plus | rhs,
            Rotate | prev, Branch),
    XE_PATH(SetLink, Doubleword, Return),
    XE_PATH(Immediate, Rotate, Add | older, Rotate, Add | older),
    XE_PATH(Unsigned, Immediate, Add | prev, Branch),
    XE_PATH(Rotate, Move, Plus | older, UnsignedReg | prev),
    XE_PATH(Add, Rotate | prev, Plus | prev, UnsignedReg | prev, Branch),
    XE_PATH(Add, Add, Signed | older),
    XE_PATH(Rotate, Unsigned | prev, Rotate, Plus | rhs, Rotate | prev),
    XE_PATH(Half, Add, Word, Immediate, Add, Call),
    XE_PATH(Rotate, Plus | prev, Add | prev, Call),
    XE_PATH(Move, Immediate, Word | older, Move, Move | prev, Move | prev),
    XE_PATH(OrImm, Word, Indexed | prev, Rotate | prev, Signed | prev),
    XE_PATH(Unsigned, Unsigned, Unsigned, Branch),
    XE_PATH(Move, OrImm, Immediate, Move | prev, StoreByte),
    XE_PATH(Word, Move, OrImm, Immediate, Move | prev),
    XE_PATH(Move, Move, Move, Move),
    XE_PATH(Word, Word, Word),
    XE_PATH(Add, Rotate | prev, Store | rhs),
    XE_PATH(Half, Add, Word, Rotate),
    XE_PATH(Word, Immediate, Rotate | older, Unsigned | prev, Branch),
    XE_PATH(Add, Word, Rotate, Indexed | prev, UnsignedReg | prev, Branch),
    XE_PATH(Move, Move, Move, Call),
    XE_PATH(Float, Float, Float),
    XE_PATH(Rotate, Unsigned | prev, Unsigned | older),
    XE_PATH(Immediate, Add | prev, Branch),
    XE_PATH(Word, Add, Rotate | older),
    XE_PATH(Rotate, Plus | rhs, Rotate | prev, Word, Word | prev, Plus | prev,
            Byte | prev, Unsigned | prev),
    XE_PATH(Half, Move, Word, Rotate, Plus | rhs),
    XE_PATH(Plus, Rotate | prev, Word, Word | prev, Plus | prev, Byte | prev,
            Unsigned | prev, Branch),
    XE_PATH(Rotate, Plus | prev, Byte | prev, Unsigned | prev),
    XE_PATH(Rotate, Plus, Rotate),
    XE_PATH(Word, Word, Add),
    XE_PATH(Word, SignedReg, Branch),
    XE_PATH(Half, Rotate | prev, Unsigned | prev, Branch),
    XE_PATH(Byte, Add, Add, UnsignedReg | older),
    XE_PATH(Add, Add, SignedReg | older),
    XE_PATH(Word, SignedReg | rhs, Branch),
    XE_PATH(Move, Word | prev, Rotate | prev, Unsigned | prev),
    XE_PATH(Add, Half, Add, Word, Immediate, Add),
    XE_PATH(Add, Float, Add, Half, Add, Word),
    XE_PATH(Word, Word, Rotate | older, Unsigned | prev, Rotate),
    XE_PATH(Word, Add, Rotate | older, StoreDouble),
    XE_PATH(Immediate, Word, Move, OrImm, Immediate),
    XE_PATH(Word, Immediate, OrImm | prev, Word, Indexed | prev),
    XE_PATH(Signed, Immediate, Branch),
    XE_PATH(Word, Immediate, Rotate | older, Unsigned | prev),
    XE_PATH(Word, Move, Move | prev, Move | prev, Move | prev),
    XE_PATH(Word, Immediate, Immediate, Signed, Branch),
    XE_PATH(Word, Add, Unsigned | prev, Indexed),
    XE_PATH(Word, Add, Add | older, Store | rhs),
    XE_PATH(Word, Move, Rotate | older, Unsigned | prev, Branch),
    XE_PATH(Word, Add, Word, UnsignedReg | rhs, Move, Add, Branch),
    XE_PATH(Move, Move, Move, Move, Byte, Unsigned | prev, Branch),
    XE_PATH(Word, Word, Plus, Byte, Byte | older, Float, Byte, Rotate),
    XE_PATH(Byte, Unsigned | prev, Word, Byte | prev, Rotate | prev),
    XE_PATH(Rotate, Unsigned, Branch),
    XE_PATH(Plus, Unsigned, Store),
    XE_PATH(Word, Word, Rotate),
    XE_PATH(Unsigned, Word, Byte | prev, Rotate | prev, Branch),
    XE_PATH(Word, Indexed | prev, Rotate | prev, Signed | prev),
    XE_PATH(Word, Signed | prev, Branch),
    XE_PATH(Rotate, Plus | prev, Add | prev),
    XE_PATH(Doubleword, Or | prev, StoreDouble | rhs),
    XE_PATH(Byte, Unsigned | prev, Branch),
    XE_PATH(Byte, Add, Add),
    XE_PATH(Rotate, Move, Plus | older),
    XE_PATH(Immediate, Add | prev, Move | prev, Word | prev, Unsigned | prev,
            Branch),
    XE_PATH(Word, Add | prev, Word | prev, Move | prev, Rotate | prev,
            Add | prev, Store | rhs),
    XE_PATH(Add, Move | prev, Call),
    XE_PATH(Move, Add | prev, Jump),
    XE_PATH(Immediate, Add | prev, Return),
    XE_PATH(Word, Move, Add | older, Store | rhs),
    XE_PATH(Immediate, Add | prev, Store | rhs),
    XE_PATH(Add, Word | prev, Add | prev, Word | prev, Move | prev, Add | prev,
            Unsigned | prev, Branch),
};
#undef XE_PATH
constexpr unsigned bucket(uint64_t v) {
  return unsigned((v * 0x9e3779b97f4a7c15ull) >> 54);
}
constexpr auto make_table() {
  std::array<uint16_t, 1024> t{};
  for (unsigned i = 0; i < std::size(patterns); i++) {
    auto b = bucket(patterns[i].id);
    while (t[b]) {
      b = (b + 1) & 1023;
    }
    t[b] = i + 1;
  }
  return t;
}
static_assert(std::size(patterns) < 512);
constexpr auto table = make_table();
inline Handler match(uint64_t v) {
  for (unsigned b = bucket(v); table[b]; b = (b + 1) & 1023) {
    const auto& p = patterns[table[b] - 1];
    if (v == p.id) {
      return p.fn;
    }
  }
  return nullptr;
}

// Cheap prefilter of first and second primary opcodes in the patterns
// above. Bit j of followers[i] admits a possible pair (i, j). A false
// positive only costs a decode. The exact kind and routes are checked below.
constexpr uint64_t heads = 0x40101058120cc00ull;
constexpr uint64_t followers[] = {0x0ull,
                                  0x0ull,
                                  0x0ull,
                                  0x0ull,
                                  0x0ull,
                                  0x0ull,
                                  0x0ull,
                                  0x0ull,
                                  0x0ull,
                                  0x0ull,
                                  0x180008400ull,
                                  0xc000ull,
                                  0x0ull,
                                  0x0ull,
                                  0x101018020c400ull,
                                  0x10020c000ull,
                                  0x0ull,
                                  0x0ull,
                                  0x0ull,
                                  0x0ull,
                                  0x0ull,
                                  0x80200400ull,
                                  0x0ull,
                                  0x0ull,
                                  0x100000000ull,
                                  0x0ull,
                                  0x0ull,
                                  0x0ull,
                                  0x0ull,
                                  0x0ull,
                                  0x0ull,
                                  0x400000181204400ull,
                                  0x18020cc00ull,
                                  0x0ull,
                                  0x4400ull,
                                  0x0ull,
                                  0x0ull,
                                  0x0ull,
                                  0x0ull,
                                  0x0ull,
                                  0x80204000ull,
                                  0x0ull,
                                  0x0ull,
                                  0x0ull,
                                  0x0ull,
                                  0x0ull,
                                  0x0ull,
                                  0x0ull,
                                  0x100000000c000ull,
                                  0x0ull,
                                  0x0ull,
                                  0x0ull,
                                  0x0ull,
                                  0x0ull,
                                  0x0ull,
                                  0x0ull,
                                  0x0ull,
                                  0x0ull,
                                  0x40000008000c000ull,
                                  0x0ull,
                                  0x0ull,
                                  0x0ull,
                                  0x0ull,
                                  0x0ull};
__attribute__((noinline)) Handler build(DispatchCache* cache, uint32_t pc,
                                        uint32_t word, uint32_t ra,
                                        Mapping bias) {
  Slot plan{};
  uint64_t full = 0, plain = 0;
  unsigned last = 32, prior = 32;
  const unsigned limit =
      std::min({8u, (4096 - (pc & 4095)) >> 2, (ra - pc) >> 2});
  unsigned n = 0;
  for (; n < limit;) {
    const auto w = n ? bias.instruction(pc + 4 * n) : word;
    auto& arg = plan.args[n];
    Kind k = classify(w, arg);
    if (k == Invalid) {
      break;
    }
    unsigned id = k;
    if (k != Immediate && k != GetLink && k < Branch) {
      if (arg.a == last) {
        id |= prev;
      } else if (arg.a == prior) {
        id |= older;
      }
      if ((k == Plus || k == Minus || k == Or || k == Indexed ||
           k == SignedReg || k == UnsignedReg) &&
          arg.b == last) {
        id |= rhs;
      }
      if (k >= Store && k <= StoreDouble && arg.d == last) {
        id |= rhs;
      }
    }
    prior = last;
    last = writes(k) ? arg.d : 32;
    plan.code[n] = xe::byte_swap(w);
    plain = (plain << 8) | k;
    full = (full << 8) | id;
    if (k >= Branch) {
      plan.target = pc + 4 * n + arg.imm;
    }
    ++n;
    if (terminal(k)) {
      break;
    }
  }
  // Try the longest prefix first. A plain route reads each operand from
  // the context and remains valid for every register assignment.
  for (; n >= 3; --n, plain >>= 8, full >>= 8) {
    Handler fn = match(full);
    if (!fn && full != plain) {
      fn = match(plain);
    }
    if (fn) {
      plan.pc = pc;
      plan.links = (((pc >> 2) + n) & DispatchCache::kEntryMask) |
                   ((plan.target >> 2) << 16);
      cache->paths[(pc >> 2) & DispatchCache::kPathMask] = plan;
      return fn;
    }
  }
  return nullptr;
}
}  // namespace short_path
