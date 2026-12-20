/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// Included inside trace_engine. Dispatch only exact opcodes from the PPC
// decoder. VMX128 extends the vector fields, never the GPR address fields.
// clang-format off
#define XE_TRACE_VMX_BOTH(X) \
  X(lvx) X(stvx) X(lvlx) X(lvrx) X(stvlx) X(stvrx) X(lvewx) X(stvewx) \
  X(lvsl) X(lvsr) X(vspltw) X(vspltisw) X(vperm) X(vsel) X(vsldoi) X(vmrghw) \
  X(vmrglw) X(vor) X(vand) X(vandc) X(vxor) X(vnor) X(vaddfp) X(vsubfp) \
  X(vminfp) X(vmaxfp) X(vmaddfp) X(vnmsubfp) X(vcmpeqfp) X(vcmpgefp) \
  X(vcmpgtfp) X(vcmpequw) X(vslw) X(vsrw) X(vrefp) X(vrsqrtefp) X(vupkhsh) \
  X(vupklsh) X(vupkhsb) X(vupklsb)
#define XE_TRACE_VMX_EXT(X) \
  X(vmulfp128) X(vmaddcfp128) X(vmsum3fp128) X(vmsum4fp128) X(vpermwi128) \
  X(vrlimi128) X(vcfpsxws128) X(vcfpuxws128) X(vcsxwfp128) X(vcuxwfp128) \
  X(vpkd3d128) X(vupkd3d128)
#define XE_TRACE_VMX_STD(X) \
  X(vadduwm) X(vsubuwm) X(vminuw) X(vmaxuw) X(vaddsws) X(vcmpgtuw) X(vctsxs) \
  X(vctuxs) X(vcfsx) X(vcfux) X(vspltb) X(vsplth) X(vcmpgtub) X(vmrghh) \
  X(vmrglh) X(vmrghb) X(vmrglb) X(vadduws) X(vsubuws) X(vspltisb) \
  X(vspltish)
// clang-format on

template <class Visitor>
inline bool decode_vector(Op op, uint32_t w, Visitor&& accept) {
  if ((op == Op::vpkd3d128 || op == Op::vupkd3d128) && ((w >> 18) & 7) == 7) {
    return false;
  }
  switch (op) {
#define XE_TRACE_ACCEPT(name)               \
  case Op::name:                            \
    accept.template operator()<Op::name>(); \
    return true;
#define XE_TRACE_PAIR(name) XE_TRACE_ACCEPT(name) XE_TRACE_ACCEPT(name##128)
    XE_TRACE_VMX_BOTH(XE_TRACE_PAIR)
    XE_TRACE_VMX_EXT(XE_TRACE_ACCEPT)
    XE_TRACE_VMX_STD(XE_TRACE_ACCEPT)
#undef XE_TRACE_PAIR
#undef XE_TRACE_ACCEPT
    default:
      return false;
  }
}

// Share the operation after decoding the different operand layouts.
constexpr Op vector_base_op(Op op) {
  switch (op) {
#define XE_TRACE_ALIAS(name) \
  case Op::name##128:        \
    return Op::name;
    XE_TRACE_VMX_BOTH(XE_TRACE_ALIAS)
#undef XE_TRACE_ALIAS
    default:
      return op;
  }
}
constexpr bool vector_extended_form(Op op) {
  switch (op) {
#define XE_TRACE_EXTENDED(name) case Op::name:
    XE_TRACE_VMX_EXT(XE_TRACE_EXTENDED)
#undef XE_TRACE_EXTENDED
    return true;
    default:
      return vector_base_op(op) != op;
  }
}
#undef XE_TRACE_VMX_BOTH
#undef XE_TRACE_VMX_EXT
#undef XE_TRACE_VMX_STD

template <Op op>
constexpr bool vector_memory = [] {
  constexpr Op k = vector_base_op(op);
  return k == Op::lvx || k == Op::stvx || k == Op::lvlx || k == Op::lvrx ||
         k == Op::stvlx || k == Op::stvrx || k == Op::lvewx ||
         k == Op::stvewx || k == Op::lvsl || k == Op::lvsr;
}();

// No side table. Overlay the scalar immediate slot only after accepting a
// vector opcode. Keep the original PPC word for guards and packet selection.
struct VectorFields {
  uint8_t d, a, b, aux;
};
static_assert(sizeof(VectorFields) == sizeof(uint32_t));

template <Op op>
inline uint32_t vector_fields(uint32_t w) {
  constexpr bool ext = vector_extended_form(op);
  constexpr Op k = vector_base_op(op);
  const unsigned d = ((w >> 21) & 31) | (ext ? (w & 12) << 3 : 0);
  const unsigned imm = (w >> 16) & 31;
  if constexpr (vector_memory<op>) {
    // Neither GPR address field is extended. Leave live values to the routes.
    return std::bit_cast<uint32_t>(
        VectorFields{uint8_t(d), uint8_t(imm), 0, 0});
  }
  const unsigned a = imm | (ext ? (w & 32) | ((w >> 4) & 64) : 0);
  const unsigned b = ((w >> 11) & 31) | (ext ? (w & 3) << 5 : 0);
  unsigned z = (w >> 6) & 31;
  if constexpr (k == Op::vpermwi128) {
    z = imm | ((w >> 1) & 224);
  } else if constexpr (k == Op::vcmpequw || k == Op::vcmpgtuw ||
                       k == Op::vcmpgtub || k == Op::vcmpeqfp ||
                       k == Op::vcmpgtfp || k == Op::vcmpgefp) {
    z = (w & (ext ? 64 : 1024)) != 0;
  } else if constexpr (k == Op::vperm && ext) {
    z &= 7;
  } else if constexpr (k == Op::vsldoi) {
    z &= 15;
  } else if constexpr (k == Op::vsel && ext) {
    z = d;
  }
  return std::bit_cast<uint32_t>(
      VectorFields{uint8_t(d), uint8_t(a), uint8_t(b), uint8_t(z)});
}

template <Op op>
inline bool vector_step(Context* c, Mapping map, uint32_t data, uint64_t lhs,
                        uint64_t rhs) {
  constexpr Op k = vector_base_op(op);
  constexpr bool ext = vector_extended_form(op);
  const auto decoded = std::bit_cast<VectorFields>(data);
  const unsigned imm = decoded.a & 31;
  const unsigned d = decoded.d;
  auto& dest = c->v[d];
  if constexpr (vector_memory<op>) {
    // Use the register cache's live inputs. RA=0 is a literal, RB=0
    // still reads r0. All accesses stay in the aligned 16-byte line.
    uint32_t ea = uint32_t((decoded.a ? lhs : 0) + rhs);
    unsigned off = ea & 15;
    if constexpr (k == Op::lvsl || k == Op::lvsr) {
      // Address-derived permutation masks never access guest memory.
      uint8x16_t bytes{3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12};
      vst1q_u8(dest.u8, bytes + vdupq_n_u8(k == Op::lvsl ? off : 16 - off));
      return true;
    }
    if (may_be_mmio(ea)) {
      return false;
    }
    if constexpr (k == Op::stvx || k == Op::stvlx || k == Op::stvrx ||
                  k == Op::stvewx) {
      if (ea >= 0x80000000u && ea < 0x90000000u) {
        return false;
      }
    }
    if constexpr (k == Op::lvx || k == Op::lvewx) {
      vst1q_u8(dest.u8, vrev32q_u8(vld1q_u8(map.translate(c, ea & ~15u))));
    } else if constexpr (k == Op::stvx) {
      vst1q_u8(map.translate(c, ea & ~15u), vrev32q_u8(vld1q_u8(dest.u8)));
    } else if constexpr (k == Op::stvewx) {
      store_ram<uint32_t>(map.translate(c, ea & ~3u), dest.u32[off >> 2]);
    } else if constexpr (k == Op::lvlx || k == Op::lvrx) {
      if (k == Op::lvrx && !off) {
        vst1q_u8(dest.u8, vdupq_n_u8(0));
        return true;
      }
      auto line = vld1q_u8(map.translate(c, ea & ~15u));
      uint8x16_t index{3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12};
      index += vdupq_n_u8(off - (k == Op::lvrx ? 16 : 0));
      vst1q_u8(dest.u8, vqtbl1q_u8(line, index));
    } else if constexpr (k == Op::stvlx || k == Op::stvrx) {
      uint8_t bytes[16];
      vst1q_u8(bytes, vrev32q_u8(vld1q_u8(dest.u8)));
      if constexpr (k == Op::stvlx) {
        std::memcpy(map.translate(c, ea), bytes, 16 - off);
      } else if (off) {
        std::memcpy(map.translate(c, ea & ~15u), bytes + 16 - off, off);
      }
    }
    return true;
  }

  const unsigned a = decoded.a, b = decoded.b, z = decoded.aux;
  const auto& x = c->v[a];
  const auto& y = c->v[b];
  bool njm = (c->vscr_vec.u32[3] & 0x10000) != 0;
  if constexpr (k == Op::vaddfp || k == Op::vsubfp || k == Op::vmulfp128 ||
                k == Op::vminfp || k == Op::vmaxfp || k == Op::vmaddfp ||
                k == Op::vmaddcfp128 || k == Op::vnmsubfp) {
    vector_float(c, op, ext, d, a, b, z, njm);
  } else if constexpr (k == Op::vmsum3fp128 || k == Op::vmsum4fp128) {
    vector_dot(dest, op, x, y, njm);
  } else if constexpr (k == Op::vrefp || k == Op::vrsqrtefp) {
    // Keep the PPC approximation table and its special-value behavior.
    auto input = vld1q_u32(y.u32);
    if constexpr (k == Op::vrsqrtefp) {
      input = flush_vector(input, njm);
    }
    vector_estimate<k == Op::vrefp>(dest, input);
  } else if constexpr (k == Op::vpkd3d128 || k == Op::vupkd3d128) {
    return packed_vector(c, op, dest, y, imm, z);
  } else if constexpr (k == Op::vupkhsh || k == Op::vupklsh) {
    auto half = vld1_s16(y.i16 + (k == Op::vupkhsh ? 0 : 4));
    vst1q_s32(dest.i32, vmovl_s16(vrev32_s16(half)));
  } else if constexpr (k == Op::vupkhsb || k == Op::vupklsb) {
    auto bytes = vld1_s8(y.i8 + (k == Op::vupkhsb ? 0 : 8));
    vst1q_s16(dest.i16, vrev32q_s16(vmovl_s8(vrev32_s8(bytes))));
  } else if constexpr (k == Op::vmrghh || k == Op::vmrglh || k == Op::vmrghb ||
                       k == Op::vmrglb) {
    auto xa = vrev32q_u8(vld1q_u8(x.u8));
    auto yb = vrev32q_u8(vld1q_u8(y.u8));
    uint8x16_t out;
    if constexpr (k == Op::vmrghh || k == Op::vmrglh) {
      auto lo = vreinterpretq_u16_u8(xa), hi = vreinterpretq_u16_u8(yb);
      out = vreinterpretq_u8_u16(k == Op::vmrghh ? vzip1q_u16(lo, hi)
                                                 : vzip2q_u16(lo, hi));
    } else {
      out = k == Op::vmrghb ? vzip1q_u8(xa, yb) : vzip2q_u8(xa, yb);
    }
    vst1q_u8(dest.u8, vrev32q_u8(out));
  } else if constexpr (k == Op::vspltisb) {
    vst1q_s8(dest.i8, vdupq_n_s8(int(imm ^ 16) - 16));
  } else if constexpr (k == Op::vspltish) {
    vst1q_s16(dest.i16, vdupq_n_s16(int(imm ^ 16) - 16));
  } else if constexpr (k == Op::vspltw) {
    vst1q_u32(dest.u32, vdupq_n_u32(y.u32[imm & 3]));
  } else if constexpr (k == Op::vspltisw) {
    vst1q_s32(dest.i32, vdupq_n_s32(int(imm ^ 16) - 16));
  } else if constexpr (k == Op::vspltb) {
    vst1q_u8(dest.u8, vdupq_n_u8(y.u8[(imm & 15) ^ 3]));
  } else if constexpr (k == Op::vsplth) {
    vst1q_u16(dest.u16, vdupq_n_u16(y.u16[(imm & 7) ^ 1]));
  } else if constexpr (k == Op::vperm || k == Op::vsldoi) {
    uint8x16x2_t ab{vld1q_u8(x.u8), vld1q_u8(y.u8)};
    uint8x16_t indices;
    if constexpr (k == Op::vperm) {
      indices = vld1q_u8(c->v[z].u8) & vdupq_n_u8(31);
    } else {
      indices =
          uint8x16_t{3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12};
      indices += vdupq_n_u8(z);
    }
    vst1q_u8(dest.u8, vqtbl2q_u8(ab, indices ^ vdupq_n_u8(3)));
  } else if constexpr (k == Op::vpermwi128) {
    uint32_t perm = z;
    auto lanes =
        vshlq_u32(vdupq_n_u32(perm), int32x4_t{-6, -4, -2, 0}) & vdupq_n_u32(3);
    auto indices = lanes * vdupq_n_u32(0x04040404) + vdupq_n_u32(0x03020100);
    vst1q_u8(dest.u8,
             vqtbl1q_u8(vld1q_u8(y.u8), vreinterpretq_u8_u32(indices)));
  } else if constexpr (k == Op::vrlimi128) {
    uint8x16_t indices{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    indices = (indices + vdupq_n_u8((z & 3) * 4)) & vdupq_n_u8(15);
    auto rotated = vreinterpretq_u32_u8(vqtbl1q_u8(vld1q_u8(y.u8), indices));
    auto mask = vtstq_u32(vdupq_n_u32(imm), uint32x4_t{8, 4, 2, 1});
    vst1q_u32(dest.u32, vbslq_u32(mask, rotated, vld1q_u32(dest.u32)));
  } else if constexpr (k == Op::vctsxs || k == Op::vctuxs ||
                       k == Op::vcfpsxws128 || k == Op::vcfpuxws128) {
    constexpr bool sign = k == Op::vctsxs || k == Op::vcfpsxws128;
    auto value = vmulq_n_f32(vector_input(y, njm),
                             std::bit_cast<float>((127u + imm) << 23));
    auto low = vcltq_f32(value, vdupq_n_f32(sign ? -0x1p31f : 0.0f));
    auto high = vcgeq_f32(value, vdupq_n_f32(sign ? 0x1p31f : 0x1p32f));
    c->vscr_sat |= vmaxvq_u32(low | high) != 0;
    if constexpr (sign) {
      vst1q_s32(dest.i32, vcvtq_s32_f32(value));
    } else {
      vst1q_u32(dest.u32, vcvtq_u32_f32(value));
    }
  } else if constexpr (k == Op::vcfsx || k == Op::vcfux ||
                       k == Op::vcsxwfp128 || k == Op::vcuxwfp128) {
    constexpr bool sign = k == Op::vcfsx || k == Op::vcsxwfp128;
    auto value = sign ? vcvtq_f32_s32(vld1q_s32(y.i32))
                      : vcvtq_f32_u32(vld1q_u32(y.u32));
    vst1q_f32(dest.f32,
              vmulq_n_f32(value, std::bit_cast<float>((127u - imm) << 23)));
  } else {
    auto l = vld1q_u32(x.u32), r = vld1q_u32(y.u32);
    uint32x4_t result;
    if constexpr (k == Op::vor) {
      result = l | r;
    } else if constexpr (k == Op::vxor) {
      result = l ^ r;
    } else if constexpr (k == Op::vand) {
      result = l & r;
    } else if constexpr (k == Op::vandc) {
      result = vbicq_u32(l, r);
    } else if constexpr (k == Op::vnor) {
      result = ~(l | r);
    } else if constexpr (k == Op::vsel) {
      result = vbslq_u32(vld1q_u32(c->v[z].u32), r, l);
    } else if constexpr (k == Op::vmrghw) {
      result = vzip1q_u32(l, r);
    } else if constexpr (k == Op::vmrglw) {
      result = vzip2q_u32(l, r);
    } else if constexpr (k == Op::vadduwm) {
      result = l + r;
    } else if constexpr (k == Op::vsubuwm) {
      result = l - r;
    } else if constexpr (k == Op::vminuw) {
      result = vminq_u32(l, r);
    } else if constexpr (k == Op::vmaxuw) {
      result = vmaxq_u32(l, r);
    } else if constexpr (k == Op::vadduws || k == Op::vsubuws) {
      auto value = k == Op::vadduws ? l + r : l - r;
      auto clipped = k == Op::vadduws ? vcltq_u32(value, l) : vcltq_u32(l, r);
      c->vscr_sat |= vmaxvq_u32(clipped) != 0;
      result = k == Op::vadduws ? value | clipped : vbicq_u32(value, clipped);
    } else if constexpr (k == Op::vaddsws) {
      // Signed overflow iff both input signs differ from the wrapped sum.
      // Saturation is sticky in guest VSCR, independent of the host QC bit.
      auto sum = l + r;
      auto overflow = ((l ^ sum) & (r ^ sum)) >> 31;
      c->vscr_sat |= vmaxvq_u32(overflow);
      auto limit = vdupq_n_u32(0x7fffffffu) + (l >> 31);
      result = vbslq_u32(vdupq_n_u32(0) - overflow, limit, sum);
    } else if constexpr (k == Op::vslw || k == Op::vsrw) {
      auto shift = vreinterpretq_s32_u32(r & vdupq_n_u32(31));
      result = vshlq_u32(l, k == Op::vslw ? shift : -shift);
    } else if constexpr (k == Op::vcmpequw || k == Op::vcmpgtuw ||
                         k == Op::vcmpgtub || k == Op::vcmpeqfp ||
                         k == Op::vcmpgtfp || k == Op::vcmpgefp) {
      if constexpr (k == Op::vcmpequw) {
        result = vceqq_u32(l, r);
      } else if constexpr (k == Op::vcmpgtuw) {
        result = vcgtq_u32(l, r);
      } else if constexpr (k == Op::vcmpgtub) {
        result = vreinterpretq_u32_u8(
            vcgtq_u8(vreinterpretq_u8_u32(l), vreinterpretq_u8_u32(r)));
      } else {
        auto u = vector_input(x, njm), v = vector_input(y, njm);
        result = k == Op::vcmpgefp   ? vcgeq_f32(u, v)
                 : k == Op::vcmpgtfp ? vcgtq_f32(u, v)
                                     : vceqq_f32(u, v);
      }
      if (z) {
        c->cr6.value = uint32_t(vminvq_u32(result) == 0xffffffffu) |
                       (uint32_t(vmaxvq_u32(result) == 0) << 16);
      }
    } else {
      return false;
    }
    vst1q_u32(dest.u32, result);
  }
  return true;
}
