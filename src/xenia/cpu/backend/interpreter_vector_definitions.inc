/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// The vector instructions, in the form of interpreter_definitions.inc. The
// words of a vector register are in guest order and each is in host order, so
// guest byte i is byte i ^ 3 of the register and halfword i is i ^ 1.

constexpr Form kFormVAB = {.a = 'v', .b = 'v', .dest = 'v'};
constexpr Form kFormVB = {.b = 'v', .dest = 'v'};
constexpr Form kFormVABC = {.a = 'v', .b = 'v', .c = 'v', .dest = 'v'};
constexpr Form kFormVABS = {.a = 'v', .b = 'v', .s = 'v', .dest = 'v'};
constexpr Form kFormVBS = {.b = 'v', .s = 'v', .dest = 'v'};
constexpr Form Flushed(Form form) {
  form.clean = 3;
  return form;
}

XE_PIECE_INLINE uint8x16_t Bytes(uint16x8_t v) {
  return vreinterpretq_u8_u16(v);
}
XE_PIECE_INLINE uint8x16_t Bytes(uint32x4_t v) {
  return vreinterpretq_u8_u32(v);
}
XE_PIECE_INLINE uint8x16_t Bytes(uint64x2_t v) {
  return vreinterpretq_u8_u64(v);
}
XE_PIECE_INLINE uint8x16_t Bytes(int8x16_t v) { return vreinterpretq_u8_s8(v); }
XE_PIECE_INLINE uint8x16_t Bytes(int16x8_t v) {
  return vreinterpretq_u8_s16(v);
}
XE_PIECE_INLINE uint8x16_t Bytes(int32x4_t v) {
  return vreinterpretq_u8_s32(v);
}
XE_PIECE_INLINE uint8x16_t Bytes(float32x4_t v) {
  return vreinterpretq_u8_f32(v);
}
XE_PIECE_INLINE uint8x16_t Bytes(uint8x16_t v) { return v; }
#define U8(v) (v)
#define S8(v) vreinterpretq_s8_u8(v)
#define U16(v) vreinterpretq_u16_u8(v)
#define S16(v) vreinterpretq_s16_u8(v)
#define U32(v) vreinterpretq_u32_u8(v)
#define S32(v) vreinterpretq_s32_u8(v)
#define F32(v) vreinterpretq_f32_u8(v)

// The guest bytes 0-15 where they are in a register.
constexpr uint8x16_t kGuestBytes = {3,  2,  1, 0, 7,  6,  5,  4,
                                    11, 10, 9, 8, 15, 14, 13, 12};
XE_PIECE_INLINE uint8x16_t GuestBytesFrom(uint8_t first) {
  return vaddq_u8(vdupq_n_u8(first), kGuestBytes);
}
// Picks guest bytes of a : b.
XE_PIECE_INLINE uint8x16_t Pick(uint8x16_t a, uint8x16_t b,
                                uint8x16_t guest_index) {
  return vqtbl2q_u8(uint8x16x2_t{{a, b}}, veorq_u8(guest_index, vdupq_n_u8(3)));
}

// Loads and stores.
constexpr Form kFormVLoad = {.a = 'r', .b = 'r', .dest = 'v'};
constexpr Form kFormVStore = {.a = 'r', .b = 'r', .s = 'v'};
#define XE_VECTOR_PIECES(name, name128, form, ...) \
  XE_PIECE(name, form, __VA_ARGS__)                \
  XE_PIECE(name128, form, __VA_ARGS__)

#define XE_LOAD_VECTOR_PIECE(name)                                    \
  XE_PIECE(name, Based(flags, kFormVLoad), {                          \
    uint64_t address = x.a.r + x.b.r;                                 \
    x.d.v = vrev32q_u8(x.template LoadFrom<uint8x16_t, 16>(address)); \
  })
XE_LOAD_VECTOR_PIECE(lvx)
XE_LOAD_VECTOR_PIECE(lvx128)
XE_LOAD_VECTOR_PIECE(lvxl)
XE_LOAD_VECTOR_PIECE(lvxl128)
XE_LOAD_VECTOR_PIECE(lvebx)
XE_LOAD_VECTOR_PIECE(lvehx)
XE_LOAD_VECTOR_PIECE(lvewx)
XE_LOAD_VECTOR_PIECE(lvewx128)
#undef XE_LOAD_VECTOR_PIECE

#define XE_LOAD_LEFT_PIECE(name)                                      \
  XE_PIECE(name, Based(flags, kFormVLoad), {                          \
    uint64_t address = x.a.r + x.b.r;                                 \
    uint8x16_t bytes = x.template LoadFrom<uint8x16_t, 16>(address);  \
    x.d.v = vqtbl1q_u8(bytes, GuestBytesFrom(uint8_t(address & 15))); \
  })
XE_LOAD_LEFT_PIECE(lvlx)
XE_LOAD_LEFT_PIECE(lvlx128)
XE_LOAD_LEFT_PIECE(lvlxl)
XE_LOAD_LEFT_PIECE(lvlxl128)
#undef XE_LOAD_LEFT_PIECE

// An aligned address loads nothing, and the memory there may not exist.
alignas(16) inline constexpr uint8_t kNoBytes[16] = {};
#define XE_LOAD_RIGHT_PIECE(name)                                             \
  XE_PIECE(name, Based(flags, kFormVLoad), {                                  \
    uint64_t address = x.a.r + x.b.r;                                         \
    const uint8_t* from = x.template Host<16>(address);                       \
    uint8x16_t bytes = LoadGuest<uint8x16_t>(address & 15 ? from : kNoBytes); \
    x.d.v = vqtbl1q_u8(bytes, GuestBytesFrom(uint8_t(address | 0xF0)));       \
  })
XE_LOAD_RIGHT_PIECE(lvrx)
XE_LOAD_RIGHT_PIECE(lvrx128)
XE_LOAD_RIGHT_PIECE(lvrxl)
XE_LOAD_RIGHT_PIECE(lvrxl128)
#undef XE_LOAD_RIGHT_PIECE

XE_VECTOR_PIECES(lvsl, lvsl128, Based(flags, kFormVLoad), {
  x.d.v = GuestBytesFrom(uint8_t(uint32_t(x.a.r + x.b.r) & 15));
})
XE_VECTOR_PIECES(lvsr, lvsr128, Based(flags, kFormVLoad), {
  x.d.v = GuestBytesFrom(uint8_t(16 - (uint32_t(x.a.r + x.b.r) & 15)));
})

#define XE_STORE_VECTOR_PIECE(name)                     \
  XE_PIECE(name, Based(flags, kFormVStore), {           \
    uint64_t address = x.a.r + x.b.r;                   \
    uint8x16_t bytes = vrev32q_u8(x.s.v);               \
    x.template StoreTo<uint8x16_t, 16>(address, bytes); \
  })
XE_STORE_VECTOR_PIECE(stvx)
XE_STORE_VECTOR_PIECE(stvx128)
XE_STORE_VECTOR_PIECE(stvxl)
XE_STORE_VECTOR_PIECE(stvxl128)
#undef XE_STORE_VECTOR_PIECE

// The element at a guest byte offset, moved to the start of a register.
XE_PIECE_INLINE uint8x16_t Element(uint8x16_t v, uint32_t host_byte) {
  constexpr uint8x16_t kWordBytes = {0, 1, 2, 3, 0, 1, 2, 3,
                                     0, 1, 2, 3, 0, 1, 2, 3};
  return vqtbl1q_u8(v, vaddq_u8(vdupq_n_u8(uint8_t(host_byte)), kWordBytes));
}
XE_PIECE(stvebx, Based(flags, kFormVStore), {
  uint64_t address = x.a.r + x.b.r;
  uint8_t value = vgetq_lane_u8(Element(x.s.v, (address & 15) ^ 3), 0);
  x.template StoreTo<uint8_t>(address, value);
})
XE_PIECE(stvehx, Based(flags, kFormVStore), {
  uint64_t address = x.a.r + x.b.r;
  uint16_t value =
      Swap(vgetq_lane_u16(U16(Element(x.s.v, (address & 14) ^ 2)), 0));
  x.template StoreTo<uint16_t, 2>(address, value);
})
XE_VECTOR_PIECES(stvewx, stvewx128, Based(flags, kFormVStore), {
  uint64_t address = x.a.r + x.b.r;
  uint32_t value = Swap(vgetq_lane_u32(U32(Element(x.s.v, address & 12)), 0));
  x.template StoreTo<uint32_t, 4>(address, value);
})

// Stores the first `count` bytes, fewer than 16.
XE_PIECE_INLINE void StoreBytes(uint8_t* p, uint8x16_t bytes, uint32_t count) {
  uint64_t value = vgetq_lane_u64(vreinterpretq_u64_u8(bytes), 0);
  if (count & 8) {
    StoreGuest(p, value);
    p += 8;
    value = vgetq_lane_u64(vreinterpretq_u64_u8(bytes), 1);
  }
  if (count & 4) {
    StoreGuest(p, uint32_t(value));
    p += 4;
    value >>= 32;
  }
  if (count & 2) {
    StoreGuest(p, uint16_t(value));
    p += 2;
    value >>= 16;
  }
  if (count & 1) {
    StoreGuest(p, uint8_t(value));
  }
}
#define XE_STORE_LEFT_PIECE(name)             \
  XE_PIECE(name, Based(flags, kFormVStore), { \
    uint64_t address = x.a.r + x.b.r;         \
    uint8_t* to = x.Host(address);            \
    uint8x16_t bytes = vrev32q_u8(x.s.v);     \
    uint32_t offset = address & 15;           \
    if (!offset) {                            \
      StoreGuest(to, bytes);                  \
    } else {                                  \
      StoreBytes(to, bytes, 16 - offset);     \
    }                                         \
  })
XE_STORE_LEFT_PIECE(stvlx)
XE_STORE_LEFT_PIECE(stvlx128)
XE_STORE_LEFT_PIECE(stvlxl)
XE_STORE_LEFT_PIECE(stvlxl128)
#undef XE_STORE_LEFT_PIECE
#define XE_STORE_RIGHT_PIECE(name)                                             \
  XE_PIECE(name, Based(flags, kFormVStore), {                                  \
    constexpr uint8x16_t kIndices = {0, 1, 2,  3,  4,  5,  6,  7,              \
                                     8, 9, 10, 11, 12, 13, 14, 15};            \
    uint64_t address = x.a.r + x.b.r;                                          \
    uint32_t count = address & 15;                                             \
    uint8x16_t index = veorq_u8(                                               \
        vaddq_u8(vdupq_n_u8(uint8_t(16 - count)), kIndices), vdupq_n_u8(3));   \
    StoreBytes(x.template Host<16>(address), vqtbl1q_u8(x.s.v, index), count); \
  })
XE_STORE_RIGHT_PIECE(stvrx)
XE_STORE_RIGHT_PIECE(stvrx128)
XE_STORE_RIGHT_PIECE(stvrxl)
XE_STORE_RIGHT_PIECE(stvrxl128)
#undef XE_STORE_RIGHT_PIECE

// Bitwise and integer operations on whole lanes.
#define XE_SIMPLE_PIECE(name, value) \
  XE_PIECE(name, kFormVAB, { x.d.v = Bytes(value); })
#define XE_SIMPLE_PIECES(name, name128, value) \
  XE_SIMPLE_PIECE(name, value)                 \
  XE_SIMPLE_PIECE(name128, value)
#define A x.a.v
#define B x.b.v
XE_SIMPLE_PIECES(vand, vand128, vandq_u8(A, B))
XE_SIMPLE_PIECES(vandc, vandc128, vbicq_u8(A, B))
XE_SIMPLE_PIECES(vor, vor128, vorrq_u8(A, B))
XE_SIMPLE_PIECES(vxor, vxor128, veorq_u8(A, B))
XE_SIMPLE_PIECES(vnor, vnor128, vmvnq_u8(vorrq_u8(A, B)))
XE_SIMPLE_PIECE(vaddubm, vaddq_u8(A, B))
XE_SIMPLE_PIECE(vadduhm, vaddq_u16(U16(A), U16(B)))
XE_SIMPLE_PIECE(vadduwm, vaddq_u32(U32(A), U32(B)))
XE_SIMPLE_PIECE(vsububm, vsubq_u8(A, B))
XE_SIMPLE_PIECE(vsubuhm, vsubq_u16(U16(A), U16(B)))
XE_SIMPLE_PIECE(vsubuwm, vsubq_u32(U32(A), U32(B)))
XE_SIMPLE_PIECE(vaddcuw,
                vandq_u32(vcgtq_u32(U32(A), vmvnq_u32(U32(B))), vdupq_n_u32(1)))
XE_SIMPLE_PIECE(vsubcuw, vandq_u32(vcgeq_u32(U32(A), U32(B)), vdupq_n_u32(1)))
XE_SIMPLE_PIECE(vavgub, vrhaddq_u8(A, B))
XE_SIMPLE_PIECE(vavguh, vrhaddq_u16(U16(A), U16(B)))
XE_SIMPLE_PIECE(vavguw, vrhaddq_u32(U32(A), U32(B)))
XE_SIMPLE_PIECE(vavgsb, vrhaddq_s8(S8(A), S8(B)))
XE_SIMPLE_PIECE(vavgsh, vrhaddq_s16(S16(A), S16(B)))
XE_SIMPLE_PIECE(vavgsw, vrhaddq_s32(S32(A), S32(B)))
XE_SIMPLE_PIECE(vmaxub, vmaxq_u8(A, B))
XE_SIMPLE_PIECE(vmaxuh, vmaxq_u16(U16(A), U16(B)))
XE_SIMPLE_PIECE(vmaxuw, vmaxq_u32(U32(A), U32(B)))
XE_SIMPLE_PIECE(vmaxsb, vmaxq_s8(S8(A), S8(B)))
XE_SIMPLE_PIECE(vmaxsh, vmaxq_s16(S16(A), S16(B)))
XE_SIMPLE_PIECE(vmaxsw, vmaxq_s32(S32(A), S32(B)))
XE_SIMPLE_PIECE(vminub, vminq_u8(A, B))
XE_SIMPLE_PIECE(vminuh, vminq_u16(U16(A), U16(B)))
XE_SIMPLE_PIECE(vminuw, vminq_u32(U32(A), U32(B)))
XE_SIMPLE_PIECE(vminsb, vminq_s8(S8(A), S8(B)))
XE_SIMPLE_PIECE(vminsh, vminq_s16(S16(A), S16(B)))
XE_SIMPLE_PIECE(vminsw, vminq_s32(S32(A), S32(B)))

// Shifts by the low bits of each lane.
#define COUNT8 S8(vandq_u8(B, vdupq_n_u8(7)))
#define COUNT16 S16(vandq_u8(B, Bytes(vdupq_n_u16(15))))
#define COUNT32 S32(vandq_u8(B, Bytes(vdupq_n_u32(31))))
XE_SIMPLE_PIECE(vslb, vshlq_u8(A, COUNT8))
XE_SIMPLE_PIECE(vslh, vshlq_u16(U16(A), COUNT16))
XE_SIMPLE_PIECES(vslw, vslw128, vshlq_u32(U32(A), COUNT32))
XE_SIMPLE_PIECE(vsrb, vshlq_u8(A, vnegq_s8(COUNT8)))
XE_SIMPLE_PIECE(vsrh, vshlq_u16(U16(A), vnegq_s16(COUNT16)))
XE_SIMPLE_PIECES(vsrw, vsrw128, vshlq_u32(U32(A), vnegq_s32(COUNT32)))
XE_SIMPLE_PIECE(vsrab, vshlq_s8(S8(A), vnegq_s8(COUNT8)))
XE_SIMPLE_PIECE(vsrah, vshlq_s16(S16(A), vnegq_s16(COUNT16)))
XE_SIMPLE_PIECES(vsraw, vsraw128, vshlq_s32(S32(A), vnegq_s32(COUNT32)))
// The count minus the lane size shifts the other way.
XE_SIMPLE_PIECE(vrlb, vorrq_u8(vshlq_u8(A, S8(vorrq_u8(B, vdupq_n_u8(0xF8)))),
                               vshlq_u8(A, COUNT8)))
XE_SIMPLE_PIECE(
    vrlh,
    vorrq_u16(vshlq_u16(U16(A), S16(vorrq_u8(B, Bytes(vdupq_n_u16(0xFFF0))))),
              vshlq_u16(U16(A), COUNT16)))
XE_SIMPLE_PIECES(
    vrlw, vrlw128,
    vorrq_u32(vshlq_u32(U32(A),
                        S32(vorrq_u8(B, Bytes(vdupq_n_u32(0xFFFFFFE0))))),
              vshlq_u32(U32(A), COUNT32)))
#undef COUNT8
#undef COUNT16
#undef COUNT32

// Shifts of the whole register.
XE_PIECE(vsl, kFormVAB, {
  uint8x16_t bytes = vrev32q_u8(A);
  uint8x16_t count = vrev32q_u8(vandq_u8(B, vdupq_n_u8(7)));
  uint8x16_t next = vextq_u8(bytes, vdupq_n_u8(0), 1);
  x.d.v =
      vrev32q_u8(vorrq_u8(vshlq_u8(next, S8(vorrq_u8(count, vdupq_n_u8(0xF8)))),
                          vshlq_u8(bytes, S8(count))));
})
XE_PIECE(vsr, kFormVAB, {
  uint8x16_t bytes = vrev32q_u8(A);
  int8x16_t count = S8(vrev32q_u8(vandq_u8(B, vdupq_n_u8(7))));
  uint8x16_t previous = vextq_u8(vdupq_n_u8(0), bytes, 15);
  x.d.v =
      vrev32q_u8(vorrq_u8(vshlq_u8(previous, vsubq_s8(vdupq_n_s8(8), count)),
                          vshlq_u8(bytes, vnegq_s8(count))));
})
// The number of bytes is in the last byte of vB.
template <typename X>
XE_PIECE_INLINE uint8_t ByteCount(X& x) {
  return uint8_t(vgetq_lane_u8(B, 12) >> 3 & 15);
}
XE_VECTOR_PIECES(vslo, vslo128, kFormVAB, {
  x.d.v = vqtbl1q_u8(A, veorq_u8(GuestBytesFrom(ByteCount(x)), vdupq_n_u8(3)));
})
XE_VECTOR_PIECES(vsro, vsro128, kFormVAB, {
  x.d.v = vqtbl1q_u8(
      A, veorq_u8(GuestBytesFrom(uint8_t(-ByteCount(x))), vdupq_n_u8(3)));
})

// VSCR[SAT] is sticky, so nothing is computed for it once it is set.
template <typename X, typename F>
XE_PIECE_INLINE void Saturate(X& x, F lost) {
  constexpr size_t kSaturated = offsetof(PPCContext, vscr_sat);
  if (!x.template Get<uint8_t>(kSaturated)) {
    x.template Set<uint8_t>(kSaturated, vmaxvq_u32(U32(Bytes(lost()))) != 0);
  }
}
#define XE_SATURATING_PIECE(name, saturated, wrapped)             \
  XE_PIECE(name, kFormVAB, {                                      \
    x.d.v = Bytes(saturated);                                     \
    Saturate(x, [&] { return veorq_u8(x.d.v, Bytes(wrapped)); }); \
  })
XE_SATURATING_PIECE(vaddubs, vqaddq_u8(A, B), vaddq_u8(A, B))
XE_SATURATING_PIECE(vadduhs, vqaddq_u16(U16(A), U16(B)),
                    vaddq_u16(U16(A), U16(B)))
XE_SATURATING_PIECE(vadduws, vqaddq_u32(U32(A), U32(B)),
                    vaddq_u32(U32(A), U32(B)))
XE_SATURATING_PIECE(vaddsbs, vqaddq_s8(S8(A), S8(B)), vaddq_u8(A, B))
XE_SATURATING_PIECE(vaddshs, vqaddq_s16(S16(A), S16(B)),
                    vaddq_u16(U16(A), U16(B)))
XE_SATURATING_PIECE(vaddsws, vqaddq_s32(S32(A), S32(B)),
                    vaddq_u32(U32(A), U32(B)))
XE_SATURATING_PIECE(vsububs, vqsubq_u8(A, B), vsubq_u8(A, B))
XE_SATURATING_PIECE(vsubuhs, vqsubq_u16(U16(A), U16(B)),
                    vsubq_u16(U16(A), U16(B)))
XE_SATURATING_PIECE(vsubuws, vqsubq_u32(U32(A), U32(B)),
                    vsubq_u32(U32(A), U32(B)))
XE_SATURATING_PIECE(vsubsbs, vqsubq_s8(S8(A), S8(B)), vsubq_u8(A, B))
XE_SATURATING_PIECE(vsubshs, vqsubq_s16(S16(A), S16(B)),
                    vsubq_u16(U16(A), U16(B)))
XE_SATURATING_PIECE(vsubsws, vqsubq_s32(S32(A), S32(B)),
                    vsubq_u32(U32(A), U32(B)))
#undef XE_SATURATING_PIECE

// Merges, splats and permutations.
#define BIG(v) vrev32q_u8(v)
#define SWAP16(v) vrev32q_u16(U16(v))
XE_SIMPLE_PIECE(vmrghb, BIG(vzip1q_u8(BIG(A), BIG(B))))
XE_SIMPLE_PIECE(vmrglb, BIG(vzip2q_u8(BIG(A), BIG(B))))
XE_SIMPLE_PIECE(vmrghh, vzip1q_u16(SWAP16(B), SWAP16(A)))
XE_SIMPLE_PIECE(vmrglh, vzip2q_u16(SWAP16(B), SWAP16(A)))
XE_SIMPLE_PIECES(vmrghw, vmrghw128, vzip1q_u32(U32(A), U32(B)))
XE_SIMPLE_PIECES(vmrglw, vmrglw128, vzip2q_u32(U32(A), U32(B)))

constexpr Form kFormSplat = With(kFormVB, Immediate::kField);
constexpr Form kFormSplatImmediate = {.dest = 'v',
                                      .immediate = Immediate::kField};
XE_PIECE(vspltb, kFormSplat,
         { x.d.v = vqtbl1q_u8(B, vdupq_n_u8(uint8_t((x.imm() & 15) ^ 3))); })
XE_PIECE(vsplth, kFormSplat, {
  uint32_t byte = ((x.imm() & 7) ^ 1) * 2;
  x.d.v = vqtbl1q_u8(B, Bytes(vdupq_n_u16(uint16_t(byte | (byte + 1) << 8))));
})
#define XE_SPLAT_WORD_PIECE(name)                                      \
  XE_PIECE(name, With(kFormVB, Immediate::kWord), {                    \
    if constexpr (X::kSelf.b == kStream) {                             \
      x.d.v = Bytes(vdupq_n_u32(Load<uint32_t>(                        \
          x.Register(X::kOffsets.registers[kRegisterB]) + x.imm())));  \
    } else {                                                           \
      x.d.v = vqtbl1q_u8(                                              \
          B, Bytes(vdupq_n_u32(x.imm() * 0x01010101u + 0x03020100u))); \
    }                                                                  \
  })
XE_SPLAT_WORD_PIECE(vspltw)
XE_SPLAT_WORD_PIECE(vspltw128)
#undef XE_SPLAT_WORD_PIECE
template <typename X>
XE_PIECE_INLINE int32_t SplatImmediate(X& x) {
  return int32_t(x.imm() ^ 16) - 16;
}
XE_PIECE(vspltisb, kFormSplatImmediate,
         { x.d.v = Bytes(vdupq_n_s8(int8_t(SplatImmediate(x)))); })
XE_PIECE(vspltish, kFormSplatImmediate,
         { x.d.v = Bytes(vdupq_n_s16(int16_t(SplatImmediate(x)))); })
XE_VECTOR_PIECES(vspltisw, vspltisw128, kFormSplatImmediate,
                 { x.d.v = Bytes(vdupq_n_s32(SplatImmediate(x))); })

XE_VECTOR_PIECES(vperm, vperm128, kFormVABC,
                 { x.d.v = Pick(A, B, vandq_u8(x.c.v, vdupq_n_u8(31))); })
XE_VECTOR_PIECES(vsldoi, vsldoi128, With(kFormVAB, Immediate::kOffset),
                 { x.d.v = Pick(A, B, GuestBytesFrom(uint8_t(x.imm() & 15))); })
XE_PIECE(vsel, kFormVABC, { x.d.v = vbslq_u8(x.c.v, B, A); })
XE_PIECE(vsel128, kFormVABS, { x.d.v = vbslq_u8(x.s.v, B, A); })

// Byte indices for the four word numbers in an 8-bit immediate, the first in
// the high bits.
struct WordPermutations {
  alignas(16) uint8_t bytes[256][16];
  constexpr WordPermutations() : bytes() {
    for (int i = 0; i < 256; i++) {
      for (int j = 0; j < 16; j++) {
        bytes[i][j] = uint8_t((i >> (6 - 2 * (j / 4)) & 3) * 4 + j % 4);
      }
    }
  }
};
inline constexpr WordPermutations kWordPermutations;
XE_PIECE(vpermwi128, With(kFormVB, Immediate::kPermute), {
  x.d.v =
      vqtbl1q_u8(B, Load<uint8x16_t>(kWordPermutations.bytes[x.imm() & 255]));
})
// The immediate has the permutation in bits 8-15 and a bit for each word to
// replace below.
XE_PIECE(vrlimi128, With(kFormVBS, Immediate::kInsert), {
  constexpr uint32x4_t kWords = {8, 4, 2, 1};
  uint32_t selection = x.imm();
  uint8x16_t rotated =
      vqtbl1q_u8(B, Load<uint8x16_t>(kWordPermutations.bytes[selection >> 8]));
  x.d.v = vbslq_u8(Bytes(vtstq_u32(vdupq_n_u32(selection), kWords)), rotated,
                   x.s.v);
})

// Packs and unpacks.
XE_SIMPLE_PIECES(vpkuhum, vpkuhum128, SWAP16(vuzp1q_u8(A, B)))
XE_SIMPLE_PIECES(vpkuwum, vpkuwum128, vrev32q_u16(vuzp1q_u16(U16(A), U16(B))))
XE_VECTOR_PIECES(vpkuhus, vpkuhus128, kFormVAB, {
  Saturate(x, [&] { return vshrq_n_u16(U16(vorrq_u8(B, A)), 8); });
  x.d.v = Bytes(SWAP16(vqmovn_high_u16(vqmovn_u16(U16(A)), U16(B))));
})
XE_VECTOR_PIECES(vpkshus, vpkshus128, kFormVAB, {
  Saturate(x, [&] { return vshrq_n_u16(U16(vorrq_u8(B, A)), 8); });
  x.d.v = Bytes(SWAP16(vqmovun_high_s16(vqmovun_s16(S16(A)), S16(B))));
})
XE_VECTOR_PIECES(vpkshss, vpkshss128, kFormVAB, {
  int8x8_t high = vqmovn_s16(S16(A));
  int8x8_t low = vqmovn_s16(S16(B));
  Saturate(x, [&] {
    return vorrq_u8(veorq_u8(B, Bytes(vmovl_s8(low))),
                    veorq_u8(A, Bytes(vmovl_s8(high))));
  });
  x.d.v = Bytes(SWAP16(Bytes(vcombine_s8(high, low))));
})
XE_VECTOR_PIECES(vpkuwus, vpkuwus128, kFormVAB, {
  Saturate(x, [&] { return vshrq_n_u32(U32(vorrq_u8(B, A)), 16); });
  x.d.v = Bytes(vcombine_u16(vrev32_u16(vqmovn_u32(U32(A))),
                             vrev32_u16(vqmovn_u32(U32(B)))));
})
XE_VECTOR_PIECES(vpkswus, vpkswus128, kFormVAB, {
  Saturate(x, [&] { return vshrq_n_u32(U32(vorrq_u8(B, A)), 16); });
  x.d.v = Bytes(vcombine_u16(vrev32_u16(vqmovun_s32(S32(A))),
                             vrev32_u16(vqmovun_s32(S32(B)))));
})
XE_VECTOR_PIECES(vpkswss, vpkswss128, kFormVAB, {
  int16x4_t high = vqmovn_s32(S32(A));
  int16x4_t low = vqmovn_s32(S32(B));
  Saturate(x, [&] {
    return vorrq_u8(veorq_u8(B, Bytes(vmovl_s16(low))),
                    veorq_u8(A, Bytes(vmovl_s16(high))));
  });
  x.d.v = Bytes(vcombine_s16(vrev32_s16(high), vrev32_s16(low)));
})
XE_PIECE(vpkpx, kFormVAB, {
  auto pixels = [](uint32x4_t v) {
    return vorrq_u32(
        vorrq_u32(vandq_u32(vshrq_n_u32(v, 9), vdupq_n_u32(0xFC00)),
                  vandq_u32(vshrq_n_u32(v, 6), vdupq_n_u32(0x3E0))),
        vandq_u32(vshrq_n_u32(v, 3), vdupq_n_u32(31)));
  };
  x.d.v = Bytes(vrev32q_u16(vuzp1q_u16(vreinterpretq_u16_u32(pixels(U32(A))),
                                       vreinterpretq_u16_u32(pixels(U32(B))))));
})
XE_VECTOR_PIECES(vupkhsb, vupkhsb128, kFormVB, {
  x.d.v =
      Bytes(vrev64q_s32(vreinterpretq_s32_s16(vmovl_s8(vget_low_s8(S8(B))))));
})
XE_VECTOR_PIECES(vupklsb, vupklsb128, kFormVB, {
  x.d.v =
      Bytes(vrev64q_s32(vreinterpretq_s32_s16(vmovl_s8(vget_high_s8(S8(B))))));
})
XE_VECTOR_PIECES(vupkhsh, vupkhsh128, kFormVB, {
  x.d.v = Bytes(vmovl_s16(vget_low_s16(vrev32q_s16(S16(B)))));
})
XE_VECTOR_PIECES(vupklsh, vupklsh128, kFormVB,
                 { x.d.v = Bytes(vmovl_high_s16(vrev32q_s16(S16(B)))); })
XE_PIECE_INLINE uint8x16_t UnpackPixels(int16x4_t pixels) {
  return Bytes(vorrq_s32(
      vorrq_s32(vandq_s32(vshll_n_s16(pixels, 6), vdupq_n_s32(0x1F0000)),
                vandq_s32(vmovl_s16(pixels), vdupq_n_s32(int32_t(0xFF00001F)))),
      vandq_s32(vshll_n_s16(pixels, 3), vdupq_n_s32(0x1F00))));
}
XE_PIECE(vupkhpx, kFormVB,
         { x.d.v = UnpackPixels(vget_low_s16(vrev32q_s16(S16(B)))); })
XE_PIECE(vupklpx, kFormVB,
         { x.d.v = UnpackPixels(vget_high_s16(vrev32q_s16(S16(B)))); })

// Comparisons. A record form sets CR6 to all lanes true or none.
template <typename X>
XE_PIECE_INLINE void Compared(X& x, uint8x16_t result) {
  x.d.v = result;
  if constexpr (X::kFlags & kRc) {
    uint32_t all = vminvq_u32(U32(result));
    uint32_t any = vmaxvq_u32(U32(result));
    x.cr.value = (all == ~0u ? 1u : 0u) + (any == 0 ? 0x10000u : 0u);
    x.cr.bits[0] = all == ~0u;
    x.cr.bits[2] = any == 0;
    x.cr.bits[1] = x.cr.bits[3] = false;
  }
}
#define XE_VECTOR_COMPARE_PIECE(name, value) \
  XE_RECORD_PIECE(name, kFormVAB, { Compared(x, Bytes(value)); })
#define XE_VECTOR_COMPARE_PIECES(name, name128, value) \
  XE_VECTOR_COMPARE_PIECE(name, value)                 \
  XE_VECTOR_COMPARE_PIECE(name128, value)
XE_VECTOR_COMPARE_PIECE(vcmpequb, vceqq_u8(A, B))
XE_VECTOR_COMPARE_PIECE(vcmpequh, vceqq_u16(U16(A), U16(B)))
XE_VECTOR_COMPARE_PIECES(vcmpequw, vcmpequw128, vceqq_u32(U32(A), U32(B)))
XE_VECTOR_COMPARE_PIECE(vcmpgtub, vcgtq_u8(A, B))
XE_VECTOR_COMPARE_PIECE(vcmpgtuh, vcgtq_u16(U16(A), U16(B)))
XE_VECTOR_COMPARE_PIECE(vcmpgtuw, vcgtq_u32(U32(A), U32(B)))
XE_VECTOR_COMPARE_PIECE(vcmpgtsb, vcgtq_s8(S8(A), S8(B)))
XE_VECTOR_COMPARE_PIECE(vcmpgtsh, vcgtq_s16(S16(A), S16(B)))
XE_VECTOR_COMPARE_PIECE(vcmpgtsw, vcgtq_s32(S32(A), S32(B)))

// Floating point. Denormals become zeros with the same sign while VSCR[NJ] is
// set. The result of an earlier instruction in the piece already has none.
template <typename X>
XE_PIECE_INLINE float32x4_t Flush(X& x, uint8x16_t value) {
  uint32x4_t bits = U32(value);
  uint32x4_t normal = vtstq_u32(bits, x.frame.exponent);
  // The compiler would replace CMTST and ORR by three instructions.
  __asm__("" : "+w"(normal));
  return vreinterpretq_f32_u32(
      vandq_u32(vorrq_u32(normal, x.frame.keep), bits));
}
template <size_t operand, typename X>
XE_PIECE_INLINE float32x4_t Input(X& x) {
  uint8x16_t value = x.frame.operands[X::kIndex][operand].v;
  if constexpr (X::template IsClean<3>(operand)) {
    return F32(value);
  }
  return Flush(x, value);
}
#define FA Input<kRegisterA>(x)
#define FB Input<kRegisterB>(x)
XE_VECTOR_COMPARE_PIECES(vcmpeqfp, vcmpeqfp128, vceqq_f32(FA, FB))
XE_VECTOR_COMPARE_PIECES(vcmpgefp, vcmpgefp128, vcgeq_f32(FA, FB))
XE_VECTOR_COMPARE_PIECES(vcmpgtfp, vcmpgtfp128, vcgtq_f32(FA, FB))
#define XE_BOUNDS_PIECE(name)                                         \
  XE_RECORD_PIECE(name, kFormVAB, {                                   \
    float32x4_t value = FA;                                           \
    float32x4_t bound = FB;                                           \
    uint32x4_t above =                                                \
        vbicq_u32(vdupq_n_u32(0x80000000), vcleq_f32(value, bound));  \
    uint32x4_t below = vbicq_u32(vdupq_n_u32(0x40000000),             \
                                 vcgeq_f32(value, vnegq_f32(bound))); \
    x.d.v = Bytes(vorrq_u32(above, below));                           \
    if constexpr (flags & kRc) {                                      \
      /* No lane can have all bits set. */                            \
      x.cr.bits[0] = x.cr.bits[1] = x.cr.bits[3] = false;             \
      x.cr.bits[2] = vmaxvq_u32(U32(x.d.v)) == 0;                     \
      x.cr.value = x.cr.bits[2] ? 0x10000u : 0u;                      \
    }                                                                 \
  })
XE_BOUNDS_PIECE(vcmpbfp)
XE_BOUNDS_PIECE(vcmpbfp128)
#undef XE_BOUNDS_PIECE

// A NaN operand is the result with its quiet bit set, vA before vB before vC.
XE_PIECE_INLINE float32x4_t Propagate(float32x4_t operand, float32x4_t result) {
  return vbslq_f32(
      vceqq_f32(operand, operand), result,
      vreinterpretq_f32_u32(
          vorrq_u32(vreinterpretq_u32_f32(operand), vdupq_n_u32(0x00400000))));
}
XE_PIECE_INLINE bool AnyNaN(float32x4_t value) {
  return std::isnan(vmaxvq_f32(value));
}
#define XE_VECTOR_FLOAT_PIECE(name, operation)     \
  XE_PIECE(name, Flushed(kFormVAB), {              \
    float32x4_t a = FA;                            \
    float32x4_t b = FB;                            \
    float32x4_t result = operation(a, b);          \
    if (AnyNaN(result)) {                          \
      result = Propagate(a, Propagate(b, result)); \
    }                                              \
    x.d.v = Bytes(Flush(x, Bytes(result)));        \
  })
XE_VECTOR_FLOAT_PIECE(vaddfp, vaddq_f32)
XE_VECTOR_FLOAT_PIECE(vaddfp128, vaddq_f32)
XE_VECTOR_FLOAT_PIECE(vsubfp, vsubq_f32)
XE_VECTOR_FLOAT_PIECE(vsubfp128, vsubq_f32)
XE_VECTOR_FLOAT_PIECE(vmulfp128, vmulq_f32)
XE_VECTOR_FLOAT_PIECE(vmaxfp, vmaxq_f32)
XE_VECTOR_FLOAT_PIECE(vmaxfp128, vmaxq_f32)
XE_VECTOR_FLOAT_PIECE(vminfp, vminq_f32)
XE_VECTOR_FLOAT_PIECE(vminfp128, vminq_f32)
#undef XE_VECTOR_FLOAT_PIECE

// a * c + b, or b - a * c.
template <bool subtracts, typename X>
XE_PIECE_INLINE void MultiplyAdd(X& x, float32x4_t a, float32x4_t b,
                                 float32x4_t c) {
  float32x4_t result = vfmaq_f32(subtracts ? vnegq_f32(b) : b, a, c);
  if (AnyNaN(result)) {
    if constexpr (subtracts) {
      result = vbslq_f32(vceqq_f32(result, result), vnegq_f32(result), result);
    }
    result = Propagate(a, Propagate(b, Propagate(c, result)));
  } else if constexpr (subtracts) {
    result = vnegq_f32(result);
  }
  x.d.v = Bytes(Flush(x, Bytes(result)));
}
#define FC Input<kRegisterC>(x)
#define FS Input<kRegisterS>(x)
XE_PIECE(vmaddfp, Flushed(kFormVABC), { MultiplyAdd<false>(x, FA, FB, FC); })
XE_PIECE(vnmsubfp, Flushed(kFormVABC), { MultiplyAdd<true>(x, FA, FB, FC); })
XE_PIECE(vmaddfp128, Flushed(kFormVABS), { MultiplyAdd<false>(x, FA, FS, FB); })
XE_PIECE(vmaddcfp128, Flushed(kFormVABS),
         { MultiplyAdd<false>(x, FA, FB, FS); })
XE_PIECE(vnmsubfp128, Flushed(kFormVABS), { MultiplyAdd<true>(x, FA, FS, FB); })
#undef FC
#undef FS

// The compiler swaps the operands of products and sums where that suits it, and
// with two NaNs the first one is the result.
XE_PIECE_INLINE float64x2_t MultiplyInOrder(float64x2_t a, float64x2_t b) {
  float64x2_t product;
  __asm__("fmul %0.2d, %1.2d, %2.2d" : "=w"(product) : "w"(a), "w"(b));
  return product;
}
XE_PIECE_INLINE float64x2_t AddInOrder(float64x2_t a, float64x2_t b) {
  float64x2_t sum;
  __asm__("fadd %0.2d, %1.2d, %2.2d" : "=w"(sum) : "w"(a), "w"(b));
  return sum;
}
XE_PIECE_INLINE double AddInOrder(double a, double b) {
  double sum;
  __asm__("fadd %d0, %d1, %d2" : "=w"(sum) : "w"(a), "w"(b));
  return sum;
}
// Dot products add in double precision and truncate the sum to a single. All of
// it stays in vector registers: a dependent chain of dot products would wait
// for each move to a general register and back.
template <int lanes, typename X>
XE_PIECE_INLINE void Dot(X& x, float32x4_t a, float32x4_t b) {
  float64x2_t low = MultiplyInOrder(vcvt_f64_f32(vget_low_f32(a)),
                                    vcvt_f64_f32(vget_low_f32(b)));
  float64x2_t high =
      MultiplyInOrder(vcvt_high_f64_f32(a), vcvt_high_f64_f32(b));
  double sum;
  if constexpr (lanes == 3) {
    sum =
        AddInOrder(AddInOrder(vgetq_lane_f64(low, 0), vgetq_lane_f64(high, 0)),
                   vgetq_lane_f64(low, 1));
  } else {
    sum = vaddvq_f64(AddInOrder(low, high));
  }
  float dot = float(vget_lane_f64(
      vreinterpret_f64_u64(vand_u64(vreinterpret_u64_f64(vdup_n_f64(sum)),
                                    vdup_n_u64(0xFFFFFFFFE0000000ull))),
      0));
  float32x4_t result = vdupq_n_f32(dot);
  // The exponent bits alone are infinity.
  if (std::fabs(dot) ==
      vgetq_lane_f32(vreinterpretq_f32_u32(x.frame.exponent), 0)) [[unlikely]] {
    // Keeps this a branch.
    __asm__ volatile("");
    if (std::isfinite(sum)) {
      result = vreinterpretq_f32_u32(vdupq_n_u32(0x7FC00000));
    }
  }
  // An underflow is a zero in any mode.
  uint32x4_t bits = vreinterpretq_u32_f32(result);
  uint32x4_t normal = vtstq_u32(bits, x.frame.exponent);
  __asm__("" : "+w"(normal));
  x.d.v = Bytes(vandq_u32(vorrq_u32(normal, vdupq_n_u32(0x80000000)), bits));
}
XE_PIECE(vmsum3fp128, Flushed(kFormVAB), { Dot<3>(x, FA, FB); })
XE_PIECE(vmsum4fp128, Flushed(kFormVAB), { Dot<4>(x, FA, FB); })

#define XE_ROUND_PIECES(name, name128, operation, input) \
  XE_VECTOR_PIECES(name, name128, Flushed(kFormVB),      \
                   { x.d.v = Bytes(operation(input)); })
XE_ROUND_PIECES(vrfim, vrfim128, vrndmq_f32, FB)
XE_ROUND_PIECES(vrfip, vrfip128, vrndpq_f32, FB)
// Rounding makes zeros of denormals here.
XE_ROUND_PIECES(vrfin, vrfin128, vrndnq_f32, F32(B))
XE_ROUND_PIECES(vrfiz, vrfiz128, vrndq_f32, F32(B))
#undef XE_ROUND_PIECES

#define XE_FROM_INTEGER_PIECES(name, name128, value)                \
  XE_VECTOR_PIECES(                                                 \
      name, name128, Flushed(With(kFormVB, Immediate::kScaleDown)), \
      { x.d.v = Bytes(vmulq_n_f32(value, std::bit_cast<float>(x.imm()))); })
XE_FROM_INTEGER_PIECES(vcfsx, vcsxwfp128, vcvtq_f32_s32(S32(B)))
XE_FROM_INTEGER_PIECES(vcfux, vcuxwfp128, vcvtq_f32_u32(U32(B)))
#undef XE_FROM_INTEGER_PIECES
XE_VECTOR_PIECES(vctsxs, vcfpsxws128, With(kFormVB, Immediate::kScaleUp), {
  float32x4_t value = vmulq_n_f32(F32(B), std::bit_cast<float>(x.imm()));
  Saturate(x, [&] {
    return vorrq_u32(vcgeq_f32(value, vdupq_n_f32(0x1p31f)),
                     vcltq_f32(value, vdupq_n_f32(-0x1p31f)));
  });
  x.d.v = Bytes(vcvtq_s32_f32(value));
})
XE_VECTOR_PIECES(vctuxs, vcfpuxws128, With(kFormVB, Immediate::kScaleUp), {
  float32x4_t value = vmulq_n_f32(FB, std::bit_cast<float>(x.imm()));
  Saturate(x, [&] {
    return vorrq_u32(vcgeq_f32(value, vdupq_n_f32(0x1p32f)), vcltzq_f32(value));
  });
  x.d.v = Bytes(vcvtq_u32_f32(value));
})

// Zeros give infinities and positive normal numbers use the table. The rest is
// left to the interpreter.
XE_VECTOR_PIECES(vrsqrtefp, vrsqrtefp128, kFormVB, {
  uint32x4_t bits = vreinterpretq_u32_f32(FB);
  uint32x4_t zero = vceqzq_u32(vandq_u32(bits, vdupq_n_u32(0x7FFFFFFF)));
  uint32x4_t normal = vcltq_u32(
      vsubq_u32(vshrq_n_u32(bits, 23), vdupq_n_u32(1)), vdupq_n_u32(254));
  if (vminvq_u32(vorrq_u32(zero, normal)) == 0) {
    return Next::kUnusual;
  }
  const uint8_t* table = Load<const uint8_t*>(x.frame.streams + 16);
  uint32x4_t index = vandq_u32(vshrq_n_u32(bits, 9), vdupq_n_u32(0x7FFF));
  auto entry = [&](uint32_t i) { return table + size_t(i) * 4; };
  uint32x4_t estimate = vdupq_n_u32(0);
  estimate = vsetq_lane_u32(Load<uint32_t>(entry(vgetq_lane_u32(index, 0))),
                            estimate, 0);
  estimate = vsetq_lane_u32(Load<uint32_t>(entry(vgetq_lane_u32(index, 1))),
                            estimate, 1);
  estimate = vsetq_lane_u32(Load<uint32_t>(entry(vgetq_lane_u32(index, 2))),
                            estimate, 2);
  estimate = vsetq_lane_u32(Load<uint32_t>(entry(vgetq_lane_u32(index, 3))),
                            estimate, 3);
  // Subtracts ((bits >> 24) - 63) << 23.
  uint32x4_t halved = vandq_u32(vshrq_n_u32(bits, 1), vdupq_n_u32(0x7F800000));
  estimate = vaddq_u32(vsubq_u32(estimate, halved), vdupq_n_u32(63u << 23));
  x.d.v = Bytes(
      vbslq_u32(zero, vorrq_u32(bits, vdupq_n_u32(0x7F800000)), estimate));
})

// The other estimates work as their functions in ppc_estimates.cc, for four
// lanes at once.
XE_PIECE_INLINE uint32x4_t LookUp(const uint16_t* table, uint32x4_t index) {
  uint16x8_t found = vdupq_n_u16(0);
  found = vsetq_lane_u16(table[vgetq_lane_u32(index, 0)], found, 0);
  found = vsetq_lane_u16(table[vgetq_lane_u32(index, 1)], found, 2);
  found = vsetq_lane_u16(table[vgetq_lane_u32(index, 2)], found, 4);
  found = vsetq_lane_u16(table[vgetq_lane_u32(index, 3)], found, 6);
  return vreinterpretq_u32_u16(found);
}
XE_PIECE_INLINE uint32x4_t QuietNaNOr(uint32x4_t bits, uint32x4_t result) {
  float32x4_t value = vreinterpretq_f32_u32(bits);
  return vbslq_u32(vceqq_f32(value, value), result,
                   vorrq_u32(bits, vdupq_n_u32(0x00400000)));
}
XE_VECTOR_PIECES(vrefp, vrefp128, kFormVB, {
  uint32x4_t bits = U32(B);
  uint32x4_t exponent = vandq_u32(vshrq_n_u32(bits, 23), vdupq_n_u32(0xFF));
  uint32x4_t segment = vandq_u32(vshrq_n_u32(bits, 18), vdupq_n_u32(31));
  uint32x4_t base = vdupq_n_u32(0);
  base =
      vsetq_lane_u32(ppc::kReciprocalBase[vgetq_lane_u32(segment, 0)], base, 0);
  base =
      vsetq_lane_u32(ppc::kReciprocalBase[vgetq_lane_u32(segment, 1)], base, 1);
  base =
      vsetq_lane_u32(ppc::kReciprocalBase[vgetq_lane_u32(segment, 2)], base, 2);
  base =
      vsetq_lane_u32(ppc::kReciprocalBase[vgetq_lane_u32(segment, 3)], base, 3);
  uint32x4_t mantissa =
      vmlsq_u32(base, LookUp(ppc::kReciprocalSlope, segment),
                vandq_u32(vshrq_n_u32(bits, 9), vdupq_n_u32(0x1FF)));
  // The exponent is 253 less that of the operand. The result is zero where that
  // is not above zero, and infinity for zeros and denormals.
  uint32x4_t result =
      vsliq_n_u32(mantissa, vsubq_u32(vdupq_n_u32(253), exponent), 23);
  result = vandq_u32(result, vcltq_u32(exponent, vdupq_n_u32(253)));
  result = vbslq_u32(vceqzq_u32(exponent), x.frame.exponent, result);
  result = vbslq_u32(vdupq_n_u32(0x80000000), bits, result);
  x.d.v = Bytes(QuietNaNOr(bits, result));
})
XE_VECTOR_PIECES(vexptefp, vexptefp128, kFormVB, {
  uint32x4_t bits = U32(B);
  // Fixed point, truncated, then its integer part and fraction rounded down.
  int32x4_t units = vcvtq_n_s32_f32(F32(B), 15);
  int32x4_t integer = vshrq_n_s32(units, 15);
  uint32x4_t index = vandq_u32(vreinterpretq_u32_s32(vshrq_n_s32(units, 4)),
                               vdupq_n_u32(0x7FF));
  uint32x4_t result = vaddq_u32(
      vshlq_n_u32(vreinterpretq_u32_s32(vaddq_s32(integer, vdupq_n_s32(126))),
                  23),
      vshlq_n_u32(LookUp(ppc::kPow2Table, index), 12));
  result = vandq_u32(result, vcgeq_s32(integer, vdupq_n_s32(-126)));
  result =
      vbslq_u32(vcgeq_s32(integer, vdupq_n_s32(128)), x.frame.exponent, result);
  x.d.v = Bytes(QuietNaNOr(bits, result));
})
XE_VECTOR_PIECES(vlogefp, vlogefp128, kFormVB, {
  uint32x4_t bits = U32(B);
  uint32x4_t exponent = vandq_u32(vshrq_n_u32(bits, 23), vdupq_n_u32(0xFF));
  uint32x4_t index = vandq_u32(vshrq_n_u32(bits, 12), vdupq_n_u32(0x7FF));
  // In 2048ths, which are exact in a float.
  int32x4_t units = vreinterpretq_s32_u32(
      vaddq_u32(vshlq_n_u32(vsubq_u32(exponent, vdupq_n_u32(127)), 11),
                LookUp(ppc::kLog2Table, index)));
  uint32x4_t result = vreinterpretq_u32_f32(vcvtq_n_f32_s32(units, 11));
  result = vbslq_u32(vceqq_u32(bits, x.frame.exponent), bits, result);
  result = vbslq_u32(vcltzq_s32(S32(B)), vdupq_n_u32(0x7FC00000), result);
  result = vbslq_u32(vceqzq_u32(exponent), vdupq_n_u32(0xFF800000), result);
  x.d.v = Bytes(QuietNaNOr(bits, result));
})

// Direct3D formats. The flags are the format:
//   0  D3DCOLOR     1  SHORT2     2  NORMPACKED32  3  FLOAT16_2
//   4  SHORT4       5  FLOAT16_4  6  NORMPACKED64
enum : uint32_t {
  kColor,
  kShort2,
  kPacked32,
  kFloat16x2,
  kShort4,
  kFloat16x4,
  kPacked64,
};
// Integers are the low bits of floats around 3.0. A sum that is the lowest
// value of its range is a NaN.
constexpr uint32_t kThree = 0x40400000;
XE_PIECE_INLINE uint32x4_t BiasOrNaN(int32x4_t value, int32_t lowest) {
  return vbslq_u32(
      vceqq_s32(value, vdupq_n_s32(lowest)), vdupq_n_u32(0x7FC00000),
      vreinterpretq_u32_s32(vaddq_s32(value, vdupq_n_s32(int32_t(kThree)))));
}
// The last two words of two-component formats.
XE_PIECE_INLINE uint32x4_t WithZeroAndOne(uint32x4_t v) {
  return vcombine_u32(vget_low_u32(v), uint32x2_t{0, 0x3F800000});
}
XE_PIECE(vupkd3d128, kFormVB, {
  constexpr uint8_t _ = 0xFF;
  if constexpr (flags == kColor) {
    constexpr uint8x16_t kBytes = {14, _, _, _, 13, _, _, _,
                                   12, _, _, _, 15, _, _, _};
    x.d.v = vorrq_u8(vqtbl1q_u8(B, kBytes), Bytes(vdupq_n_f32(1)));
  } else if constexpr (flags == kPacked32) {
    constexpr int32x4_t kUp = {22, 12, 2, 0};
    int32x4_t fields =
        vshrq_n_s32(vshlq_s32(vdupq_laneq_s32(S32(B), 3), kUp), 22);
    uint32_t w = vgetq_lane_u32(U32(B), 3) >> 30 | 0x3F800000;
    x.d.v = Bytes(vsetq_lane_u32(w, BiasOrNaN(fields, -512), 3));
  } else if constexpr (flags == kPacked64) {
    // Three 20-bit fields from the low end and 4 bits.
    uint64_t value =
        vgetq_lane_u64(vreinterpretq_u64_u32(vrev64q_u32(U32(B))), 1);
    auto field = [&](int up) { return int32_t(int64_t(value << up) >> 44); };
    int32x4_t fields = {field(44), field(24), field(4), 0};
    uint32_t w = uint32_t(value >> 60) | 0x3F800000;
    x.d.v = Bytes(vsetq_lane_u32(w, BiasOrNaN(fields, -0x80000), 3));
  } else {
    constexpr bool two = flags == kShort2 || flags == kFloat16x2;
    // The halfwords, in the high half of each word.
    constexpr uint8x16_t kTwo = {_, _, 14, 15, _, _, 12, 13,
                                 _, _, _,  _,  _, _, _,  _};
    constexpr uint8x16_t kFour = {_, _, 10, 11, _, _, 8,  9,
                                  _, _, 14, 15, _, _, 12, 13};
    uint32x4_t halves = U32(vqtbl1q_u8(B, two ? kTwo : kFour));
    uint32x4_t result;
    if constexpr (flags == kShort2 || flags == kShort4) {
      result =
          BiasOrNaN(vshrq_n_s32(vreinterpretq_s32_u32(halves), 16), -0x8000);
    } else {
      // Exponent 31 is an ordinary exponent, and denormals are zeros.
      uint32x4_t magnitude =
          vaddq_u32(vandq_u32(vshrq_n_u32(halves, 3), vdupq_n_u32(0xFFFE000)),
                    vdupq_n_u32(0x38000000));
      uint32x4_t zero = vceqzq_u32(vandq_u32(halves, vdupq_n_u32(0x7C000000)));
      result = vorrq_u32(vbicq_u32(magnitude, zero),
                         vandq_u32(halves, vdupq_n_u32(0x80000000)));
    }
    x.d.v = Bytes(two ? WithZeroAndOne(result) : result);
  }
})

// Where the packed data and the old register go, by the immediate:
// (how many words are placed) | 4 * (words to shift left). Bytes 16-31 are the
// packed data.
struct PackPlacements {
  alignas(16) uint8_t bytes[16][16];
};
inline constexpr PackPlacements kPackPlacements = {{
#define O(n) 4 * n, 4 * n + 1, 4 * n + 2, 4 * n + 3
    {O(0), O(1), O(2), O(3)},
    {O(0), O(1), O(2), O(4)},
    {O(0), O(1), O(5), O(4)},
    {O(0), O(1), O(5), O(4)},
    {O(0), O(1), O(2), O(3)},
    {O(0), O(1), O(4), O(3)},
    {O(0), O(5), O(4), O(3)},
    {O(0), O(5), O(4), O(3)},
    {O(0), O(1), O(2), O(3)},
    {O(0), O(4), O(2), O(3)},
    {O(5), O(4), O(2), O(3)},
    {O(5), O(4), O(2), O(3)},
    {O(0), O(1), O(2), O(3)},
    {O(4), O(1), O(2), O(3)},
    {O(4), O(1), O(2), O(3)},
    {O(0), O(1), O(2), O(5)},
#undef O
}};

// Packs four floats around 3.0 to integers from `lowest` to `highest`. NaNs
// become `nan`.
template <int count = 4, typename X>
XE_PIECE_INLINE uint32x4_t ClampPacked(X& x, uint32x4_t source,
                                       int32x4_t lowest, int32x4_t highest,
                                       uint32x4_t lanes, uint32x4_t nan) {
  int32x4_t value =
      vqsubq_s32(vreinterpretq_s32_u32(source), vdupq_n_s32(int32_t(kThree)));
  uint32x4_t number =
      vceqq_f32(vreinterpretq_f32_u32(source), vreinterpretq_f32_u32(source));
  Saturate(x, [&] {
    uint32x4_t lost = vornq_u32(
        vorrq_u32(vcgtq_s32(value, highest), vcltq_s32(value, lowest)), number);
    return count == 2 ? vcombine_u32(vget_low_u32(lost), vdup_n_u32(0)) : lost;
  });
  value = vmaxq_s32(vminq_s32(value, highest), lowest);
  return vbslq_u32(number, vandq_u32(vreinterpretq_u32_s32(value), lanes), nan);
}
XE_PIECE_INLINE uint32x4_t PackHalves(uint32x4_t bits) {
  uint32x4_t sign = vandq_u32(vshrq_n_u32(bits, 16), vdupq_n_u32(0x8000));
  uint32x4_t magnitude = vbicq_u32(bits, vdupq_n_u32(0x80000000));
  uint32x4_t half =
      vshrq_n_u32(vaddq_u32(magnitude, vdupq_n_u32(0xC8000000)), 13);
  // 2^-14 up to the largest number that fits.
  uint32x4_t fits = vcltq_u32(vaddq_u32(magnitude, vdupq_n_u32(0xC7800000)),
                              vdupq_n_u32(0x0F7FE000));
  uint32x4_t large = vandq_u32(vcgeq_u32(magnitude, vdupq_n_u32(0x47FFE000)),
                               vdupq_n_u32(0x7FFF));
  return vorrq_u32(vorrq_u32(large, sign), vandq_u32(half, fits));
}
XE_PIECE(vpkd3d128, With(kFormVBS, Immediate::kPack), {
  constexpr uint8_t _ = 0xFF;
  constexpr uint8x16_t kLowHalves = {4, 5, 0, 1, _, _, _, _,
                                     _, _, _, _, _, _, _, _};
  constexpr uint8x16_t kAllHalves = {12, 13, 8, 9, 4, 5, 0, 1,
                                     _,  _,  _, _, _, _, _, _};
  uint32x4_t source = U32(B);
  uint8x16_t packed;
  if constexpr (flags == kColor) {
    constexpr uint8x16_t kBytes = {8, 4, 0, 12, _, _, _, _,
                                   _, _, _, _,  _, _, _, _};
    uint32x4_t value = ClampPacked(x, source, vdupq_n_s32(0), vdupq_n_s32(255),
                                   vdupq_n_u32(~0u), vdupq_n_u32(0));
    packed = vqtbl1q_u8(Bytes(value), kBytes);
  } else if constexpr (flags == kShort2 || flags == kShort4) {
    uint32x4_t value = ClampPacked<flags == kShort2 ? 2 : 4>(
        x, source, vdupq_n_s32(-0x7FFF), vdupq_n_s32(0x7FFF), vdupq_n_u32(~0u),
        vdupq_n_u32(0x8000));
    packed =
        vqtbl1q_u8(Bytes(value), flags == kShort2 ? kLowHalves : kAllHalves);
  } else if constexpr (flags == kFloat16x2 || flags == kFloat16x4) {
    packed = vqtbl1q_u8(Bytes(PackHalves(source)),
                        flags == kFloat16x2 ? kLowHalves : kAllHalves);
  } else if constexpr (flags == kPacked32) {
    constexpr int32x4_t kLowest = {-511, -511, -511, 0};
    constexpr int32x4_t kHighest = {511, 511, 511, 3};
    constexpr uint32x4_t kLanes = {1023, 1023, 1023, 3};
    constexpr uint32x4_t kNaN = {512, 512, 512, 0};
    constexpr int32x4_t kUp = {0, 10, 20, 30};
    uint32x4_t value = ClampPacked(x, source, kLowest, kHighest, kLanes, kNaN);
    uint32_t word = vaddvq_u32(vshlq_u32(value, kUp));
    packed = Bytes(vsetq_lane_u32(word, vdupq_n_u32(0), 0));
  } else {
    static_assert(flags == kPacked64);
    constexpr int32x4_t kLowest = {-0x7FFFF, -0x7FFFF, -0x7FFFF, 0};
    constexpr int32x4_t kHighest = {0x7FFFF, 0x7FFFF, 0x7FFFF, 15};
    constexpr uint32x4_t kLanes = {0xFFFFF, 0xFFFFF, 0xFFFFF, 15};
    constexpr uint32x4_t kNaN = {0x80000, 0x80000, 0x80000, 0};
    constexpr int64x2_t kLowUp = {0, 20};
    constexpr int64x2_t kHighUp = {40, 60};
    uint32x4_t value = ClampPacked(x, source, kLowest, kHighest, kLanes, kNaN);
    uint64x2_t fields =
        vorrq_u64(vshlq_u64(vmovl_u32(vget_low_u32(value)), kLowUp),
                  vshlq_u64(vmovl_high_u32(value), kHighUp));
    packed = Bytes(vpaddq_u64(fields, vdupq_n_u64(0)));
  }
  x.d.v = vqtbl2q_u8(uint8x16x2_t{{x.s.v, packed}},
                     Load<uint8x16_t>(kPackPlacements.bytes[x.imm() & 15]));
})

#undef FA
#undef FB
#undef BIG
#undef SWAP16
#undef A
#undef B
#undef U8
#undef S8
#undef U16
#undef S16
#undef U32
#undef S32
#undef F32
#undef XE_VECTOR_COMPARE_PIECES
#undef XE_VECTOR_COMPARE_PIECE
#undef XE_SIMPLE_PIECES
#undef XE_SIMPLE_PIECE
#undef XE_VECTOR_PIECES
