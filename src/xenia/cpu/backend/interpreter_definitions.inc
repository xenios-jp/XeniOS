/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// What each integer, branch, memory and floating-point instruction does in a
// piece. See interpreter_pieces.h. The vector instructions are in
// interpreter_vector_definitions.inc.
//
// XE_PIECE(name, form, writes_cr, body): `x` is the instruction. The body reads
// x.a, x.b, x.c and x.s and sets x.d, x.updated and x.cr.

struct AnyDefinition {
  static constexpr bool FallsThrough(uint32_t) { return true; }
};

#define XE_PIECE_NAMED(name, form, writes_cr, ...)                    \
  template <>                                                         \
  struct Definition<PPCOpcode::name> : AnyDefinition {                \
    static constexpr Form MakeForm([[maybe_unused]] uint32_t flags) { \
      return form;                                                    \
    }                                                                 \
    static constexpr bool WritesCr([[maybe_unused]] uint32_t flags) { \
      return writes_cr;                                               \
    }                                                                 \
    template <typename X>                                             \
    XE_PIECE_INLINE static Next Run([[maybe_unused]] X& x) {          \
      [[maybe_unused]] constexpr uint32_t flags = X::kFlags;          \
      __VA_ARGS__                                                     \
      return Next::kFallThrough;                                      \
    }                                                                 \
  };
#define XE_PIECE(name, form, ...) XE_PIECE_NAMED(name, form, false, __VA_ARGS__)
#define XE_RECORD_PIECE(name, form, ...) \
  XE_PIECE_NAMED(name, form, (flags & kRc) != 0, __VA_ARGS__)
#define XE_CR_PIECE(name, form, ...) \
  XE_PIECE_NAMED(name, form, true, __VA_ARGS__)

// Integer forms.
constexpr Form kFormAB = {.a = 'r', .b = 'r', .dest = 'r'};
constexpr Form kFormA = {.a = 'r', .dest = 'r'};
constexpr Form kFormS = {.s = 'r', .dest = 'r', .dest_in_a = true};
constexpr Form kFormSB = {.b = 'r', .s = 'r', .dest = 'r', .dest_in_a = true};

constexpr Form With(Form form, Immediate kind) {
  form.immediate = kind;
  return form;
}
constexpr Form Based(uint32_t flags, Form form) {
  if (flags & kZero) {
    form.a = 0;
  }
  return form;
}

XE_PIECE(addi, Based(flags, With(kFormA, Immediate::kSigned)),
         { x.d.r = x.a.r + x.simm(); })
XE_PIECE(addis, Based(flags, With(kFormA, Immediate::kSigned)),
         { x.d.r = x.a.r + (uint64_t(x.simm()) << 16); })
XE_PIECE(mulli, With(kFormA, Immediate::kSigned), { x.d.r = x.a.r * x.simm(); })

// Adds with the carry out of the low 32 bits.
template <typename X>
XE_PIECE_INLINE void SetCarry(X& x, uint64_t sum) {
  x.template Set<uint8_t>(offsetof(PPCContext, xer_ca), uint8_t(sum >> 32));
}
template <typename X>
XE_PIECE_INLINE uint64_t Carry(X& x) {
  return x.template Get<uint8_t>(offsetof(PPCContext, xer_ca));
}
XE_PIECE_INLINE uint64_t Low(uint64_t value) { return uint32_t(value); }

XE_PIECE(addic, With(kFormA, Immediate::kSigned), {
  SetCarry(x, Low(x.a.r) + x.imm());
  x.d.r = x.a.r + x.simm();
})
XE_CR_PIECE(addicx, With(kFormA, Immediate::kSigned), {
  SetCarry(x, Low(x.a.r) + x.imm());
  x.d.r = x.a.r + x.simm();
  x.template Compare<int32_t>(int32_t(x.d.r), 0);
})
XE_PIECE(subficx, With(kFormA, Immediate::kSigned), {
  SetCarry(x, x.imm() - Low(x.a.r) + 0x100000000ull);
  x.d.r = x.simm() - x.a.r;
})
XE_RECORD_PIECE(addx, kFormAB, {
  x.d.r = x.a.r + x.b.r;
  x.Record(x.d.r);
})
XE_RECORD_PIECE(addcx, kFormAB, {
  SetCarry(x, Low(x.a.r) + Low(x.b.r));
  x.d.r = x.a.r + x.b.r;
  x.Record(x.d.r);
})
XE_RECORD_PIECE(addex, kFormAB, {
  uint64_t carry = Carry(x);
  SetCarry(x, Low(x.a.r) + Low(x.b.r) + carry);
  x.d.r = x.a.r + x.b.r + carry;
  x.Record(x.d.r);
})
XE_RECORD_PIECE(addzex, kFormA, {
  uint64_t carry = Carry(x);
  SetCarry(x, Low(x.a.r) + carry);
  x.d.r = x.a.r + carry;
  x.Record(x.d.r);
})
XE_RECORD_PIECE(addmex, kFormA, {
  uint64_t carry = Carry(x);
  SetCarry(x, Low(x.a.r) + carry + 0xFFFFFFFFull);
  x.d.r = x.a.r + carry - 1;
  x.Record(x.d.r);
})
XE_RECORD_PIECE(subfx, kFormAB, {
  x.d.r = x.b.r - x.a.r;
  x.Record(x.d.r);
})
XE_RECORD_PIECE(subfcx, kFormAB, {
  SetCarry(x, Low(x.b.r) - Low(x.a.r) + 0x100000000ull);
  x.d.r = x.b.r - x.a.r;
  x.Record(x.d.r);
})
XE_RECORD_PIECE(subfex, kFormAB, {
  uint64_t carry = Carry(x);
  SetCarry(x, Low(x.b.r) + Low(~x.a.r) + carry);
  x.d.r = x.b.r + ~x.a.r + carry;
  x.Record(x.d.r);
})
XE_RECORD_PIECE(subfzex, kFormA, {
  uint64_t carry = Carry(x);
  SetCarry(x, Low(~x.a.r) + carry);
  x.d.r = ~x.a.r + carry;
  x.Record(x.d.r);
})
XE_RECORD_PIECE(subfmex, kFormA, {
  uint64_t carry = Carry(x);
  SetCarry(x, Low(~x.a.r) + carry + 0xFFFFFFFFull);
  x.d.r = ~x.a.r + carry - 1;
  x.Record(x.d.r);
})
XE_RECORD_PIECE(negx, kFormA, {
  x.d.r = -x.a.r;
  x.Record(x.d.r);
})

XE_RECORD_PIECE(mullwx, kFormAB, {
  x.d.r = int64_t(int32_t(x.a.r)) * int32_t(x.b.r);
  x.Record(x.d.r);
})
XE_RECORD_PIECE(mulldx, kFormAB, {
  x.d.r = x.a.r * x.b.r;
  x.Record(x.d.r);
})
XE_RECORD_PIECE(mulhwx, kFormAB, {
  x.d.r = uint64_t((int64_t(int32_t(x.a.r)) * int32_t(x.b.r)) >> 32);
  x.Record(x.d.r);
})
XE_RECORD_PIECE(mulhwux, kFormAB, {
  x.d.r = (Low(x.a.r) * Low(x.b.r)) >> 32;
  x.Record(x.d.r);
})
XE_RECORD_PIECE(mulhdx, kFormAB, {
  x.d.r = uint64_t((__int128(int64_t(x.a.r)) * int64_t(x.b.r)) >> 64);
  x.Record(x.d.r);
})
XE_RECORD_PIECE(mulhdux, kFormAB, {
  x.d.r = uint64_t(((unsigned __int128)(x.a.r) * x.b.r) >> 64);
  x.Record(x.d.r);
})
XE_RECORD_PIECE(divwx, kFormAB, {
  int32_t divisor = int32_t(x.b.r);
  x.d.r = divisor ? uint32_t(int64_t(int32_t(x.a.r)) / divisor) : 0;
  x.Record(x.d.r);
})
XE_RECORD_PIECE(divwux, kFormAB, {
  uint32_t divisor = uint32_t(x.b.r);
  x.d.r = divisor ? uint32_t(x.a.r) / divisor : 0;
  x.Record(x.d.r);
})
XE_RECORD_PIECE(divdx, kFormAB, {
  int64_t dividend = int64_t(x.a.r);
  int64_t divisor = int64_t(x.b.r);
  x.d.r = !divisor || (dividend == INT64_MIN && divisor == -1)
              ? 0
              : uint64_t(dividend / divisor);
  x.Record(x.d.r);
})
XE_RECORD_PIECE(divdux, kFormAB, {
  x.d.r = x.b.r ? x.a.r / x.b.r : 0;
  x.Record(x.d.r);
})

XE_PIECE(ori, With(kFormS, Immediate::kUnsigned), { x.d.r = x.s.r | x.imm(); })
XE_PIECE(oris, With(kFormS, Immediate::kUnsigned),
         { x.d.r = x.s.r | (uint64_t(x.imm()) << 16); })
XE_PIECE(xori, With(kFormS, Immediate::kUnsigned), { x.d.r = x.s.r ^ x.imm(); })
XE_PIECE(xoris, With(kFormS, Immediate::kUnsigned),
         { x.d.r = x.s.r ^ (uint64_t(x.imm()) << 16); })
XE_CR_PIECE(andix, With(kFormS, Immediate::kUnsigned), {
  x.d.r = x.s.r & x.imm();
  x.template Compare<int32_t>(int32_t(x.d.r), 0);
})
XE_CR_PIECE(andisx, With(kFormS, Immediate::kUnsigned), {
  x.d.r = x.s.r & (uint64_t(x.imm()) << 16);
  x.template Compare<int32_t>(int32_t(x.d.r), 0);
})

#define XE_LOGIC_PIECE(name, value) \
  XE_RECORD_PIECE(name, kFormSB, {  \
    x.d.r = value;                  \
    x.Record(x.d.r);                \
  })
XE_LOGIC_PIECE(andx, x.s.r & x.b.r)
XE_LOGIC_PIECE(andcx, x.s.r & ~x.b.r)
XE_LOGIC_PIECE(orx, x.s.r | x.b.r)
XE_LOGIC_PIECE(orcx, x.s.r | ~x.b.r)
XE_LOGIC_PIECE(xorx, x.s.r ^ x.b.r)
XE_LOGIC_PIECE(nandx, ~(x.s.r & x.b.r))
XE_LOGIC_PIECE(norx, ~(x.s.r | x.b.r))
XE_LOGIC_PIECE(eqvx, ~(x.s.r ^ x.b.r))
XE_LOGIC_PIECE(slwx, uint32_t(x.s.r << (x.b.r & 63)))
XE_LOGIC_PIECE(srwx, Low(x.s.r) >> (x.b.r & 63))
XE_LOGIC_PIECE(sldx, x.b.r & 64 ? 0 : x.s.r << (x.b.r & 63))
XE_LOGIC_PIECE(srdx, x.b.r & 64 ? 0 : x.s.r >> (x.b.r & 63))
#undef XE_LOGIC_PIECE

// Sets the carry if ones are shifted out of a negative number.
template <typename X>
XE_PIECE_INLINE void ShiftRight(X& x, int64_t value, uint32_t amount,
                                uint64_t lost) {
  x.template Set<uint8_t>(offsetof(PPCContext, xer_ca),
                          value < 0 && (value & lost) != 0);
  x.d.r = uint64_t(value >> amount);
  x.Record(x.d.r);
}
XE_RECORD_PIECE(srawx, kFormSB, {
  uint32_t amount = x.b.r & 63;
  ShiftRight(x, int32_t(x.s.r), amount, ~(~0ull << amount));
})
XE_RECORD_PIECE(sradx, kFormSB, {
  uint32_t amount = x.b.r & 127;
  uint64_t lost = amount > 63 ? ~0ull : ~(~0ull << (amount & 63));
  ShiftRight(x, int64_t(x.s.r), amount < 63 ? amount : 63, lost);
})
XE_RECORD_PIECE(srawix, With(kFormS, Immediate::kShift), {
  uint32_t amount = x.imm() & 63;
  ShiftRight(x, int32_t(x.s.r), amount, ~(~0ull << amount));
})
XE_RECORD_PIECE(sradix, With(kFormS, Immediate::kShift), {
  uint32_t amount = x.imm() & 63;
  ShiftRight(x, int64_t(x.s.r), amount, ~(~0ull << amount));
})

XE_RECORD_PIECE(cntlzwx, kFormS, {
  x.d.r = std::countl_zero(uint32_t(x.s.r));
  x.Record(x.d.r);
})
XE_RECORD_PIECE(cntlzdx, kFormS, {
  x.d.r = std::countl_zero(x.s.r);
  x.Record(x.d.r);
})
XE_RECORD_PIECE(extsbx, kFormS, {
  x.d.r = uint64_t(int64_t(int8_t(x.s.r)));
  x.Record(x.d.r);
})
XE_RECORD_PIECE(extshx, kFormS, {
  x.d.r = uint64_t(int64_t(int16_t(x.s.r)));
  x.Record(x.d.r);
})
XE_RECORD_PIECE(extswx, kFormS, {
  x.d.r = uint64_t(int64_t(int32_t(x.s.r)));
  x.Record(x.d.r);
})

// Rotations are stored as an amount to the right and a mask. A mask that wraps
// around also takes the high copy of the rotated word.
template <typename X>
XE_PIECE_INLINE uint64_t RotateWord(X& x, uint32_t amount) {
  uint64_t rotated = __builtin_rotateright32(uint32_t(x.s.r), amount);
  if constexpr (X::kFlags & kWide) {
    rotated |= rotated << 32;
  }
  return rotated;
}
template <typename X>
XE_PIECE_INLINE uint64_t WordMask(X& x) {
  uint64_t mask = x.imm(4);
  if constexpr (X::kFlags & kWide) {
    mask |= 0xFFFFFFFF00000000ull;
  }
  return mask;
}
XE_RECORD_PIECE(rlwinmx, With(kFormS, Immediate::kRotate32), {
  x.d.r = RotateWord(x, x.imm()) & WordMask(x);
  x.Record(x.d.r);
})
XE_RECORD_PIECE(rlwnmx, With(kFormSB, Immediate::kRotate32), {
  x.d.r = RotateWord(x, -uint32_t(x.b.r)) & WordMask(x);
  x.Record(x.d.r);
})
XE_RECORD_PIECE(rlwimix,
                (Form{.a = 'r',
                      .s = 'r',
                      .dest = 'r',
                      .dest_in_a = true,
                      .immediate = Immediate::kRotate32}),
                {
                  uint64_t mask = WordMask(x);
                  x.d.r = (RotateWord(x, x.imm()) & mask) | (x.a.r & ~mask);
                  x.Record(x.d.r);
                })
template <typename X>
XE_PIECE_INLINE uint64_t Mask64(X& x) {
  return x.imm(4) | uint64_t(x.imm(8)) << 32;
}
#define XE_ROTATE_PIECE(name)                                    \
  XE_RECORD_PIECE(name, With(kFormS, Immediate::kRotate64), {    \
    x.d.r = __builtin_rotateright64(x.s.r, x.imm()) & Mask64(x); \
    x.Record(x.d.r);                                             \
  })
XE_ROTATE_PIECE(rldiclx)
XE_ROTATE_PIECE(rldicrx)
XE_ROTATE_PIECE(rldicx)
#undef XE_ROTATE_PIECE
XE_RECORD_PIECE(rldimix,
                (Form{.a = 'r',
                      .s = 'r',
                      .dest = 'r',
                      .dest_in_a = true,
                      .immediate = Immediate::kRotate64}),
                {
                  uint64_t mask = Mask64(x);
                  x.d.r = (__builtin_rotateright64(x.s.r, x.imm()) & mask) |
                          (x.a.r & ~mask);
                  x.Record(x.d.r);
                })

// Comparisons and the condition register. A field is four bytes that are 0 or
// 1.
#define XE_COMPARE_PIECE(name, form, narrow, wide)          \
  XE_CR_PIECE(name, form, {                                 \
    if constexpr (flags & kWide) {                          \
      x.template Compare<wide>(wide(x.a.r), wide(y));       \
    } else {                                                \
      x.template Compare<narrow>(narrow(x.a.r), narrow(y)); \
    }                                                       \
  })
#define y x.b.r
XE_COMPARE_PIECE(cmp, (Form{.a = 'r', .b = 'r', .cr = true}), int32_t, int64_t)
XE_COMPARE_PIECE(cmpl, (Form{.a = 'r', .b = 'r', .cr = true}), uint32_t,
                 uint64_t)
#undef y
#define y x.simm()
XE_COMPARE_PIECE(cmpi,
                 (Form{.a = 'r', .cr = true, .immediate = Immediate::kSigned}),
                 int32_t, int64_t)
#undef y
#define y x.imm()
XE_COMPARE_PIECE(cmpli,
                 (Form{
                     .a = 'r', .cr = true, .immediate = Immediate::kUnsigned}),
                 uint32_t, uint64_t)
#undef y
#undef XE_COMPARE_PIECE

#define XE_CR_LOGIC_PIECE(name, value)                              \
  XE_PIECE(name, (Form{.immediate = Immediate::kCrBits}), {         \
    [[maybe_unused]] uint8_t a = x.template Get<uint8_t>(x.imm(4)); \
    [[maybe_unused]] uint8_t b = x.template Get<uint8_t>(x.imm(8)); \
    x.template Set<uint8_t>(x.imm(), value);                        \
  })
XE_CR_LOGIC_PIECE(crand, a& b)
XE_CR_LOGIC_PIECE(crandc, a & !b)
XE_CR_LOGIC_PIECE(cror, a | b)
XE_CR_LOGIC_PIECE(crorc, a | !b)
XE_CR_LOGIC_PIECE(crxor, a ^ b)
XE_CR_LOGIC_PIECE(crnand, !(a & b))
XE_CR_LOGIC_PIECE(crnor, !(a | b))
XE_CR_LOGIC_PIECE(creqv, a == b)
#undef XE_CR_LOGIC_PIECE
XE_PIECE(mcrf, (Form{.immediate = Immediate::kCrBits}), {
  x.template Set<uint32_t>(x.imm() & ~3u,
                           x.template Get<uint32_t>(x.imm(4) & ~3u));
})

template <typename X>
XE_PIECE_INLINE uint32_t CrHalf(X& x, size_t offset) {
  constexpr int8x16_t kShifts = {7, 6, 5, 4, 3, 2, 1, 0,
                                 7, 6, 5, 4, 3, 2, 1, 0};
  uint8x16_t bits = vshlq_u8(
      vandq_u8(x.template Get<uint8x16_t>(offset), vdupq_n_u8(1)), kShifts);
  return uint32_t(vaddv_u8(vget_low_u8(bits))) << 8 |
         vaddv_u8(vget_high_u8(bits));
}
XE_PIECE(mfcr,
         (Form{.dest = 'r',
               .immediate = flags & kWide ? Immediate::kNone
                                          : Immediate::kCrMask}),
         {
           if constexpr (flags & kWide) {
             x.d.r = CrHalf(x, 0) << 16 | CrHalf(x, 16);
           } else {
             // The mask has one bit set. Field 0 is bit 7.
             int bit = std::countr_zero(x.imm());
             uint32_t field =
                 x.template Get<uint32_t>(size_t(int64_t(7 - bit) * 4));
             x.d.r = ((field * 0x08040201u) >> 24 & 15) << (bit * 4);
           }
         })
XE_PIECE(mtcrf, (Form{.s = 'r', .immediate = Immediate::kCrMask}), {
  constexpr uint32x4_t kFields = {8, 4, 2, 1};
  constexpr uint8x16_t kBits = {128, 64, 32, 16, 8, 4, 2, 1,
                                128, 64, 32, 16, 8, 4, 2, 1};
  uint32_t mask = x.imm();
  auto half = [&](size_t offset, uint32_t fields, uint32_t value) {
    uint8x16_t written =
        vreinterpretq_u8_u32(vtstq_u32(vdupq_n_u32(fields), kFields));
    uint8x16_t bytes =
        vcombine_u8(vdup_n_u8(uint8_t(value >> 8)), vdup_n_u8(uint8_t(value)));
    uint8x16_t bits = vandq_u8(vtstq_u8(bytes, kBits), written);
    uint8x16_t old = x.template Get<uint8x16_t>(offset);
    x.template Set<uint8x16_t>(offset, vsubq_u8(vbicq_u8(old, written), bits));
  };
  half(0, mask >> 4, uint32_t(x.s.r) >> 16);
  half(16, mask, uint32_t(x.s.r));
})

// Special registers.
XE_PIECE(mfspr, (Form{.dest = 'r'}), {
  if constexpr (flags == 1) {
    x.d.r = x.ppc()->xer();
  } else {
    static_assert(flags == 8 || flags == 9);
    x.d.r = x.template Get<uint64_t>(flags == 8 ? offsetof(PPCContext, lr)
                                                : offsetof(PPCContext, ctr));
  }
})
XE_PIECE(mtspr, (Form{.s = 'r'}), {
  if constexpr (flags == 1) {
    x.ppc()->set_xer(uint32_t(x.s.r));
  } else {
    static_assert(flags == 8 || flags == 9);
    x.template Set<uint64_t>(
        flags == 8 ? offsetof(PPCContext, lr) : offsetof(PPCContext, ctr),
        x.s.r);
  }
})
XE_PIECE(mftb, (Form{.dest = 'r'}), {
  uint64_t ticks = Clock::QueryGuestTickCount();
  x.d.r = flags == 0x10D ? ticks >> 32 : ticks;
})
XE_PIECE(mfmsr, (Form{.dest = 'r'}),
         { x.d.r = x.template Get<uint64_t>(offsetof(PPCContext, msr)); })
XE_PIECE(mtmsrd, (Form{.s = 'r'}), {
  uint64_t msr = x.template Get<uint64_t>(offsetof(PPCContext, msr));
  x.template Set<uint64_t>(offsetof(PPCContext, msr),
                           (msr & ~0x8000ull) | (x.s.r & 0x8000));
})

// Nothing to do on the host.
#define XE_EMPTY_PIECE(name) XE_PIECE(name, Form{}, {})
XE_EMPTY_PIECE(dcbf)
XE_EMPTY_PIECE(dcbi)
XE_EMPTY_PIECE(dcbst)
XE_EMPTY_PIECE(dcbt)
XE_EMPTY_PIECE(dcbtst)
XE_EMPTY_PIECE(icbi)
XE_EMPTY_PIECE(td)
XE_EMPTY_PIECE(tdi)
XE_EMPTY_PIECE(tw)
XE_EMPTY_PIECE(twi)
#undef XE_EMPTY_PIECE
#define XE_BARRIER_PIECE(name) \
  XE_PIECE(name, Form{},       \
           { std::atomic_thread_fence(std::memory_order_seq_cst); })
XE_BARRIER_PIECE(eieio)
XE_BARRIER_PIECE(isync)
XE_BARRIER_PIECE(sync)
#undef XE_BARRIER_PIECE

// Branches.
constexpr uint32_t CrDistance(uint32_t flags) {
  return flags >> kCrDistance & 7;
}
constexpr bool ReadsCrBit(uint32_t flags) {
  return !(flags & kIgnoreCr) && !CrDistance(flags);
}

template <size_t index, typename X>
XE_PIECE_INLINE bool Taken(X& x) {
  constexpr uint32_t flags = X::kFlags;
  bool taken = true;
  if constexpr (!(flags & kIgnoreCounter)) {
    uint64_t counter = x.template Get<uint64_t>(offsetof(PPCContext, ctr)) - 1;
    x.template Set<uint64_t>(offsetof(PPCContext, ctr), counter);
    taken = (uint32_t(counter) == 0) == ((flags & kCounterIsZero) != 0);
  }
  if constexpr (!(flags & kIgnoreCr)) {
    uint8_t bit;
    if constexpr (CrDistance(flags) != 0) {
      bit = x.frame.cr[index - CrDistance(flags)].bits[flags >> kCrBit & 3];
    } else {
      bit = x.template Get<uint8_t>(x.Item(X::kOffsets.cr_bit));
    }
    taken = taken && (bit != 0) == ((flags & kIfSet) != 0);
  }
  return taken;
}

// Continues in the same function.
template <typename X>
XE_PIECE_INLINE Next Jump(X& x) {
  if constexpr (X::kFlags & kLoops) {
    if (x.PreemptRequested()) {
      x.frame.stream += x.frame.relative;
      return Next::kYield;
    }
  } else {
    x.frame.piece = LoadEarly<Piece*>(x.frame.stream + x.frame.relative);
  }
  x.frame.stream += x.frame.relative;
  return Next::kJump;
}

template <>
struct Definition<PPCOpcode::bcx> {
  static constexpr Form MakeForm(uint32_t flags) {
    return {.cr_bit = ReadsCrBit(flags), .relative = true, .ends = true};
  }
  static constexpr bool WritesCr(uint32_t) { return false; }
  static constexpr bool FallsThrough(uint32_t flags) {
    return (flags & kAlways) != kAlways;
  }
  template <typename X>
  XE_PIECE_INLINE static Next Run(X& x) {
    if constexpr (X::kFlags & kLoops) {
      // Likely taken.
      x.frame.piece = Load<Piece*>(x.frame.stream + x.frame.relative);
    }
    if (!Taken<X::kIndex>(x)) {
      return Next::kFallThrough;
    }
    return Jump(x);
  }
};

template <>
struct Definition<PPCOpcode::bx> {
  static constexpr Form MakeForm(uint32_t flags) {
    if (flags & kInline) {
      return {.link = true};
    }
    bool absolute = (flags & (kLink | kFar)) != 0;
    return {.relative = !absolute,
            .absolute = absolute,
            .link = (flags & kLink) != 0,
            .ends = true};
  }
  static constexpr bool WritesCr(uint32_t) { return false; }
  static constexpr bool FallsThrough(uint32_t flags) {
    return (flags & kInline) != 0;
  }
  template <typename X>
  XE_PIECE_INLINE static Next Run(X& x) {
    constexpr uint32_t flags = X::kFlags;
    if constexpr (flags & kInline) {
      x.template Set<uint64_t>(offsetof(PPCContext, lr),
                               x.Item(X::kOffsets.link));
      return Next::kFallThrough;
    } else if constexpr (flags & (kLink | kFar)) {
      // The target has a stream already, or the one that asks for it.
      uint64_t target =
          LoadEarly<uint32_t>(x.frame.stream + X::kOffsets.absolute);
      const uint8_t* stream =
          x.frame.streams + LoadEntry(x.frame.entries, target);
      x.frame.piece = Load<Piece*>(stream);
      if constexpr (flags & kLink) {
        uint64_t link = x.Item(X::kOffsets.link);
        __builtin_prefetch(x.frame.entries + link);
        x.template Set<uint64_t>(offsetof(PPCContext, lr), link);
      }
      x.frame.integer = target;
      if (x.MustReturn(target) || (!(flags & kLink) && x.PreemptRequested())) {
        return Next::kReturn;
      }
      x.frame.stream = stream;
      return Next::kJump;
    } else {
      if constexpr (flags & kLoops) {
        x.frame.piece = LoadEarly<Piece*>(x.frame.stream + x.frame.relative);
      }
      return Jump(x);
    }
  }
};

// Branches to a register. A thread that is asked to stop does so at the next
// call through CTR or loop, not at a return.
template <size_t target_offset, bool checks_preemption>
struct RegisterBranch {
  static constexpr Form MakeForm(uint32_t flags) {
    return {.cr_bit = ReadsCrBit(flags),
            .link = (flags & kLink) != 0,
            .ends = true};
  }
  static constexpr bool WritesCr(uint32_t) { return false; }
  static constexpr bool FallsThrough(uint32_t flags) {
    return (flags & kAlways) != kAlways;
  }
  template <typename X>
  XE_PIECE_INLINE static Next Run(X& x) {
    constexpr bool links = (X::kFlags & kLink) != 0;
    if constexpr (links) {
      __builtin_prefetch(x.frame.entries + x.Item(X::kOffsets.link));
    }
    bool taken = Taken<X::kIndex>(x);
    uint64_t target = x.template Get<uint64_t>(target_offset) & 0xFFFFFFFC;
    if constexpr (links) {
      uint64_t link = x.Item(X::kOffsets.link);
      x.template Set<uint64_t>(offsetof(PPCContext, lr), link);
    }
    if (!taken) {
      return Next::kFallThrough;
    }
    return x.template Go < checks_preemption && !links > (target);
  }
};
template <>
struct Definition<PPCOpcode::bclrx>
    : RegisterBranch<offsetof(PPCContext, lr), false> {};
template <>
struct Definition<PPCOpcode::bcctrx>
    : RegisterBranch<offsetof(PPCContext, ctr), true> {};

// Loads and stores. Guest memory is big endian.
XE_PIECE_INLINE uint8_t Swap(uint8_t value) { return value; }
XE_PIECE_INLINE uint16_t Swap(uint16_t value) {
  return __builtin_bswap16(value);
}
XE_PIECE_INLINE uint32_t Swap(uint32_t value) {
  return __builtin_bswap32(value);
}
XE_PIECE_INLINE uint64_t Swap(uint64_t value) {
  return __builtin_bswap64(value);
}
// Memory instructions come as D (rA + displacement), DU (updating rA), DX
// (rA + rB) and DUX.
template <char dest, char source, uint8_t clean, bool indexed, bool updates>
constexpr Form MemoryForm(uint32_t flags) {
  Form form = {.a = 'r', .s = source, .dest = dest, .update = updates};
  if (indexed) {
    form.b = 'r';
  } else {
    form.immediate = Immediate::kSigned;
    form.memory = !updates;
  }
  form.clean = clean;
  if (!updates) {
    form = Based(flags, form);
  }
  return form;
}

template <typename Kind, bool indexed, bool updates>
struct Memory : AnyDefinition {
  static constexpr Form MakeForm(uint32_t flags) {
    return MemoryForm<Kind::kDest, Kind::kSource, Kind::kClean, indexed,
                      updates>(flags);
  }
  static constexpr bool WritesCr(uint32_t) { return false; }
  template <typename X>
  XE_PIECE_INLINE static Next Run(X& x) {
    using T = typename Kind::Value;
    if constexpr (X::kShared) {
      if (!x.CheckBase()) {
        return Next::kUnusual;
      }
      if constexpr (Kind::kSource != 0) {
        StoreGuest<T>(x.SharedHost(), Kind::ToGuest(x.s));
      } else {
        Kind::FromGuest(x.d, LoadGuest<T>(x.SharedHost()));
      }
    } else {
      uint64_t address;
      if constexpr (indexed) {
        address = x.a.r + x.b.r;
      } else {
        address = x.a.r + x.simm();
      }
      if constexpr (updates) {
        x.updated = address;
      }
      if constexpr (Kind::kSource != 0) {
        x.template StoreTo<T>(address, Kind::ToGuest(x.s));
      } else {
        Kind::FromGuest(x.d, x.template LoadFrom<T>(address));
      }
    }
    return Next::kFallThrough;
  }
};

template <typename T, bool swaps = true, typename Extended = T>
struct IntegerLoad {
  using Value = T;
  static constexpr char kDest = 'r', kSource = 0;
  static constexpr uint8_t kClean = 0;
  XE_PIECE_INLINE static void FromGuest(Operand& to, T value) {
    to.r = uint64_t(int64_t(Extended(swaps ? Swap(value) : value)));
  }
};
XE_PIECE_INLINE float SwapSingle(float value) {
  uint8x8_t bytes = vreinterpret_u8_f32(vset_lane_f32(value, vdup_n_f32(0), 0));
  return vget_lane_f32(vreinterpret_f32_u8(vrev32_u8(bytes)), 0);
}
struct SingleLoad {
  using Value = float;
  static constexpr char kDest = 'f', kSource = 0;
  static constexpr uint8_t kClean = 1;
  XE_PIECE_INLINE static void FromGuest(Operand& to, float value) {
    to.f = SwapSingle(value);
  }
};
struct DoubleLoad {
  using Value = uint8x8_t;
  static constexpr char kDest = 'f', kSource = 0;
  static constexpr uint8_t kClean = 0;
  XE_PIECE_INLINE static void FromGuest(Operand& to, uint8x8_t value) {
    to.f = vget_lane_f64(vreinterpret_f64_u8(vrev64_u8(value)), 0);
  }
};
template <typename T, bool swaps = true>
struct IntegerStore {
  using Value = T;
  static constexpr char kDest = 0, kSource = 'r';
  static constexpr uint8_t kClean = 0;
  XE_PIECE_INLINE static T ToGuest(const Operand& from) {
    return swaps ? Swap(T(from.r)) : T(from.r);
  }
};
struct SingleStore {
  using Value = float;
  static constexpr char kDest = 0, kSource = 'f';
  static constexpr uint8_t kClean = 0;
  XE_PIECE_INLINE static float ToGuest(const Operand& from) {
    return SwapSingle(float(from.f));
  }
};
struct DoubleStore {
  using Value = uint8x8_t;
  static constexpr char kDest = 0, kSource = 'f';
  static constexpr uint8_t kClean = 0;
  XE_PIECE_INLINE static uint8x8_t ToGuest(const Operand& from) {
    return vrev64_u8(vreinterpret_u8_f64(vdup_n_f64(from.f)));
  }
};

#define XE_MEMORY_PIECE(name, indexed, updates, ...)                           \
  template <>                                                                  \
  struct Definition<PPCOpcode::name> : Memory<__VA_ARGS__, indexed, updates> { \
  };
#define XE_MEMORY_PIECES(d, du, dx, dux, ...)   \
  XE_MEMORY_PIECE(d, false, false, __VA_ARGS__) \
  XE_MEMORY_PIECE(du, false, true, __VA_ARGS__) \
  XE_MEMORY_PIECE(dx, true, false, __VA_ARGS__) \
  XE_MEMORY_PIECE(dux, true, true, __VA_ARGS__)
XE_MEMORY_PIECES(lbz, lbzu, lbzx, lbzux, IntegerLoad<uint8_t>)
XE_MEMORY_PIECES(lhz, lhzu, lhzx, lhzux, IntegerLoad<uint16_t>)
XE_MEMORY_PIECES(lha, lhau, lhax, lhaux, IntegerLoad<uint16_t, true, int16_t>)
XE_MEMORY_PIECES(lwz, lwzu, lwzx, lwzux, IntegerLoad<uint32_t>)
XE_MEMORY_PIECES(ld, ldu, ldx, ldux, IntegerLoad<uint64_t>)
XE_MEMORY_PIECE(lwa, false, false, IntegerLoad<uint32_t, true, int32_t>)
XE_MEMORY_PIECE(lwax, true, false, IntegerLoad<uint32_t, true, int32_t>)
XE_MEMORY_PIECE(lwaux, true, true, IntegerLoad<uint32_t, true, int32_t>)
XE_MEMORY_PIECE(lhbrx, true, false, IntegerLoad<uint16_t, false>)
XE_MEMORY_PIECE(lwbrx, true, false, IntegerLoad<uint32_t, false>)
XE_MEMORY_PIECE(ldbrx, true, false, IntegerLoad<uint64_t, false>)
XE_MEMORY_PIECES(lfs, lfsu, lfsx, lfsux, SingleLoad)
XE_MEMORY_PIECES(lfd, lfdu, lfdx, lfdux, DoubleLoad)
XE_MEMORY_PIECES(stb, stbu, stbx, stbux, IntegerStore<uint8_t>)
XE_MEMORY_PIECES(sth, sthu, sthx, sthux, IntegerStore<uint16_t>)
XE_MEMORY_PIECES(stw, stwu, stwx, stwux, IntegerStore<uint32_t>)
XE_MEMORY_PIECES(std, stdu, stdx, stdux, IntegerStore<uint64_t>)
XE_MEMORY_PIECE(sthbrx, true, false, IntegerStore<uint16_t, false>)
XE_MEMORY_PIECE(stwbrx, true, false, IntegerStore<uint32_t, false>)
XE_MEMORY_PIECE(stdbrx, true, false, IntegerStore<uint64_t, false>)
XE_MEMORY_PIECES(stfs, stfsu, stfsx, stfsux, SingleStore)
XE_MEMORY_PIECES(stfd, stfdu, stfdx, stfdux, DoubleStore)
#undef XE_MEMORY_PIECES
#undef XE_MEMORY_PIECE

XE_PIECE(stfiwx, Based(flags, {.a = 'r', .b = 'r', .s = 'f'}), {
  uint32_t value = Swap(uint32_t(std::bit_cast<uint64_t>(x.s.f)));
  x.template StoreTo<uint32_t>(x.a.r + x.b.r, value);
})

#define XE_CLEAR_PIECE(name)                         \
  XE_PIECE(name, Based(flags, {.a = 'r', .b = 'r'}), \
           { std::memset(x.template Host<128>(x.a.r + x.b.r), 0, 128); })
XE_CLEAR_PIECE(dcbz)
XE_CLEAR_PIECE(dcbz128)
#undef XE_CLEAR_PIECE

// Reservations are kept by the backend.
#define XE_RESERVE_PIECE(name, wide)                              \
  XE_PIECE(name, Based(flags, {.a = 'r', .b = 'r', .dest = 'r'}), \
           { x.d.r = LoadReserved(x.ppc(), uint32_t(x.a.r + x.b.r), wide); })
XE_RESERVE_PIECE(lwarx, false)
XE_RESERVE_PIECE(ldarx, true)
#undef XE_RESERVE_PIECE
#define XE_CONDITIONAL_PIECE(name, wide)                                      \
  XE_CR_PIECE(name, Based(flags, {.a = 'r', .b = 'r', .s = 'r'}), {           \
    bool stored =                                                             \
        StoreConditional(x.ppc(), uint32_t(x.a.r + x.b.r), x.s.r, wide);      \
    x.cr.value = (stored ? 0x10000u : 0u) | SummaryOverflow(x.frame.context); \
    x.cr.bits[0] = x.cr.bits[1] = false;                                      \
    x.cr.bits[2] = stored;                                                    \
    x.cr.bits[3] = x.cr.value >> 24 != 0;                                     \
  })
XE_CONDITIONAL_PIECE(stwcx, false)
XE_CONDITIONAL_PIECE(stdcx, true)
#undef XE_CONDITIONAL_PIECE

// Floating point. A piece handles the default rounding mode with no status bits
// to keep, and numbers whose results are the same as on the console. The
// interpreter handles the rest.
constexpr Form kFormMove = {.b = 'f', .dest = 'f', .clean = 2};
XE_PIECE(fmrx, kFormMove, { x.d.f = x.b.f; })
XE_PIECE(fabsx, kFormMove, { x.d.f = std::fabs(x.b.f); })
XE_PIECE(fnegx, kFormMove, { x.d.f = -x.b.f; })
XE_PIECE(fnabsx, kFormMove, { x.d.f = -std::fabs(x.b.f); })
XE_PIECE(fselx, (Form{.a = 'f', .b = 'f', .c = 'f', .dest = 'f'}),
         { x.d.f = x.a.f >= 0 ? x.c.f : x.b.f; })
#define XE_FLOAT_COMPARE_PIECE(name)                          \
  XE_CR_PIECE(name, (Form{.a = 'f', .b = 'f', .cr = true}), { \
    x.cr.value = x.a.f < x.b.f    ? 1u                        \
                 : x.a.f > x.b.f  ? 0x100u                    \
                 : x.a.f == x.b.f ? 0x10000u                  \
                                  : 0x1000000u;               \
    x.cr.bits[0] = x.a.f < x.b.f;                             \
    x.cr.bits[1] = x.a.f > x.b.f;                             \
    x.cr.bits[2] = x.a.f == x.b.f;                            \
    x.cr.bits[3] = std::isunordered(x.a.f, x.b.f);            \
  })
XE_FLOAT_COMPARE_PIECE(fcmpu)
XE_FLOAT_COMPARE_PIECE(fcmpo)
#undef XE_FLOAT_COMPARE_PIECE

// Whether single precision arithmetic treats a double differently from the
// console: if it is finite and beyond the range of singles.
XE_PIECE_INLINE bool IsBeyondSingles(double value) {
  uint64_t bits = std::bit_cast<uint64_t>(value) << 1;
  if (bits - 1 >= 0xFFDFFFFFFFFFFFFFull) {
    return false;
  }
  uint64_t exponent = bits >> 53;
  return exponent < 0x3FF - 149 || exponent >= 0x3FF + 128;
}
XE_PIECE_INLINE bool IsOutside(double value) {
  if (XE_USUALLY(double(float(value)) == value)) {
    return false;
  }
  return IsBeyondSingles(value);
}
template <size_t operand, typename X>
XE_PIECE_INLINE bool IsOutside(X& x) {
  // A result that was rounded to single in this piece needs no check.
  if constexpr (X::template IsClean<1>(operand)) {
    return false;
  }
  return IsOutside(x.frame.operands[X::kIndex][operand].f);
}

constexpr Form Arithmetic(Form form, bool single) {
  form.dest = 'f';
  form.rounds = true;
  form.single = single;
  form.clean = single;
  return form;
}
#define XE_FLOAT_PIECE(name, form, checks, value) \
  XE_PIECE(name, form, {                          \
    if (!XE_USUALLY(!x.frame.fp_state)) {         \
      return Next::kUnusual;                      \
    }                                             \
    if (checks) {                                 \
      return Next::kUnusual;                      \
    }                                             \
    double result = value;                        \
    if (!XE_USUALLY(!std::isnan(result))) {       \
      return Next::kUnusual;                      \
    }                                             \
    x.d.f = result;                               \
    x.frame.fp_state = 0;                         \
  })
#define XE_SINGLE_PIECE(name, form, checks, value, sign) \
  XE_PIECE(name, form, {                                 \
    if (!XE_USUALLY(!x.frame.fp_state)) {                \
      return Next::kUnusual;                             \
    }                                                    \
    if (checks) {                                        \
      return Next::kUnusual;                             \
    }                                                    \
    double result = value;                               \
    if (!XE_USUALLY(!std::isnan(result))) {              \
      return Next::kUnusual;                             \
    }                                                    \
    x.d.f = sign float(result);                          \
    x.frame.fp_state = 0;                                \
  })
#define XE_NEGATED_PIECE(name, form, value)                   \
  XE_PIECE(name, form, {                                      \
    if (!XE_USUALLY(!x.frame.fp_state)) {                     \
      return Next::kUnusual;                                  \
    }                                                         \
    double result = value;                                    \
    if (!XE_USUALLY(!std::isnan(result))) {                   \
      return Next::kUnusual;                                  \
    }                                                         \
    /* Rounded before the sign changes, as on the console. */ \
    __asm__("" : "+w"(result));                               \
    x.d.f = -result;                                          \
    x.frame.fp_state = 0;                                     \
  })
constexpr Form kFormFAB = {.a = 'f', .b = 'f'};
constexpr Form kFormFAC = {.a = 'f', .c = 'f'};
constexpr Form kFormFABC = {.a = 'f', .b = 'f', .c = 'f'};
constexpr Form kFormFB = {.b = 'f'};
#define AB (IsOutside<kRegisterA>(x) || IsOutside<kRegisterB>(x))
#define AC (IsOutside<kRegisterA>(x) || IsOutside<kRegisterC>(x))
#define ABC (AB || IsOutside<kRegisterC>(x))
XE_FLOAT_PIECE(faddx, Arithmetic(kFormFAB, false), false, x.a.f + x.b.f)
XE_FLOAT_PIECE(fsubx, Arithmetic(kFormFAB, false), false, x.a.f - x.b.f)
XE_FLOAT_PIECE(fmulx, Arithmetic(kFormFAC, false), false, x.a.f* x.c.f)
XE_FLOAT_PIECE(fdivx, Arithmetic(kFormFAB, false), false, x.a.f / x.b.f)
XE_FLOAT_PIECE(fmaddx, Arithmetic(kFormFABC, false), false,
               std::fma(x.a.f, x.c.f, x.b.f))
XE_FLOAT_PIECE(fmsubx, Arithmetic(kFormFABC, false), false,
               std::fma(x.a.f, x.c.f, -x.b.f))
XE_NEGATED_PIECE(fnmaddx, Arithmetic(kFormFABC, false),
                 std::fma(x.a.f, x.c.f, x.b.f))
XE_NEGATED_PIECE(fnmsubx, Arithmetic(kFormFABC, false),
                 std::fma(x.a.f, x.c.f, -x.b.f))
XE_SINGLE_PIECE(faddsx, Arithmetic(kFormFAB, true), AB, x.a.f + x.b.f, +)
XE_SINGLE_PIECE(fsubsx, Arithmetic(kFormFAB, true), AB, x.a.f - x.b.f, +)
XE_SINGLE_PIECE(fmulsx, Arithmetic(kFormFAC, true), AC, x.a.f* x.c.f, +)
XE_SINGLE_PIECE(fdivsx, Arithmetic(kFormFAB, true), AB, x.a.f / x.b.f, +)
XE_SINGLE_PIECE(fmaddsx, Arithmetic(kFormFABC, true), ABC,
                std::fma(x.a.f, x.c.f, x.b.f), +)
XE_SINGLE_PIECE(fmsubsx, Arithmetic(kFormFABC, true), ABC,
                std::fma(x.a.f, x.c.f, -x.b.f), +)
XE_SINGLE_PIECE(fnmaddsx, Arithmetic(kFormFABC, true), ABC,
                std::fma(x.a.f, x.c.f, x.b.f), -)
XE_SINGLE_PIECE(fnmsubsx, Arithmetic(kFormFABC, true), ABC,
                std::fma(x.a.f, x.c.f, -x.b.f), -)
#undef AB
#undef AC
#undef ABC

constexpr Form Unchecked(Form form, uint8_t clean) {
  form = Arithmetic(form, false);
  form.clean = clean;
  return form;
}
XE_PIECE(frspx, Unchecked(kFormFB, 1), {
  if (x.frame.fp_state || std::isnan(x.b.f)) {
    return Next::kUnusual;
  }
  x.d.f = float(x.b.f);
  x.frame.fp_state = 0;
})
XE_PIECE(fsqrtx, Unchecked(kFormFB, 0), {
  // Not "below zero", so that NaN goes there too.
  if (x.frame.fp_state || !(x.b.f >= 0)) {
    return Next::kUnusual;
  }
  x.d.f = __builtin_sqrt(x.b.f);
  x.frame.fp_state = 0;
})
XE_PIECE(fsqrtsx, Arithmetic(kFormFB, true), {
  if (x.frame.fp_state || IsBeyondSingles(x.b.f) || !(x.b.f >= 0)) {
    return Next::kUnusual;
  }
  x.d.f = float(__builtin_sqrt(x.b.f));
  x.frame.fp_state = 0;
})
XE_PIECE(fresx, Unchecked(kFormFB, 1), {
  if (!XE_USUALLY(!x.frame.fp_state)) {
    return Next::kUnusual;
  }
  x.d.f = ppc::EstimateReciprocalSingle(x.b.f);
  x.frame.fp_state = 0;
})
// Positive normal numbers. The interpreter has the rest.
XE_PIECE(frsqrtex, Unchecked(kFormFB, 0), {
  uint64_t bits = std::bit_cast<uint64_t>(x.b.f);
  if (x.frame.fp_state || (bits >> 52) - 1 >= 2046) {
    return Next::kUnusual;
  }
  // The low bit of the exponent and three bits of the mantissa.
  alignas(16) static constexpr uint8_t kEstimates[16] = {
      96, 76, 60, 48, 32, 24, 16, 8, 241, 216, 192, 168, 152, 136, 128, 112};
  int64_t exponent = int64_t(bits >> 52) - 1023;
  x.d.f = std::bit_cast<double>(uint64_t(1022 - (exponent >> 1)) << 52 |
                                uint64_t(kEstimates[bits >> 49 & 15]) << 44);
  x.frame.fp_state = 0;
})
XE_PIECE(fcfidx, Unchecked(kFormFB, 0), {
  if (!XE_USUALLY(!x.frame.fp_state)) {
    return Next::kUnusual;
  }
  x.d.f = double(std::bit_cast<int64_t>(x.b.f));
})
template <typename X>
XE_PIECE_INLINE Next ToInteger(X& x, double value, double limit) {
  if (!(value >= -limit && value < limit)) {
    return Next::kUnusual;
  }
  x.d.f = std::bit_cast<double>(int64_t(value));
  x.frame.fp_state = 0;
  return Next::kFallThrough;
}
#define XE_CONVERT_PIECE(name, value, limit) \
  XE_PIECE(name, Unchecked(kFormFB, 0), {    \
    if (!XE_USUALLY(!x.frame.fp_state)) {    \
      return Next::kUnusual;                 \
    }                                        \
    return ToInteger(x, value, limit);       \
  })
XE_CONVERT_PIECE(fctiwx, __builtin_roundeven(x.b.f), 0x1p31)
XE_CONVERT_PIECE(fctiwzx, x.b.f, 0x1p31)
XE_CONVERT_PIECE(fctidx, __builtin_roundeven(x.b.f), 0x1p63)
XE_CONVERT_PIECE(fctidzx, x.b.f, 0x1p63)
#undef XE_CONVERT_PIECE
#undef XE_NEGATED_PIECE
#undef XE_SINGLE_PIECE
#undef XE_FLOAT_PIECE
