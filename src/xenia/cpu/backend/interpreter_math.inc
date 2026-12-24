/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// Internal arithmetic helpers used by the ARM64 PowerPC interpreter.
namespace {
double reciprocal_sqrt_estimate(double y) {
  constexpr uint8_t lut[] = {241, 216, 192, 168, 152, 136, 128, 112,
                             96,  76,  60,  48,  32,  24,  16,  8};
  uint64_t bits = std::bit_cast<uint64_t>(y);
  int exp = (bits >> 52) & 2047;
  if (std::isnan(y)) {
    return std::bit_cast<double>(bits | (1ull << 51));
  }
  if (y < 0) {
    return std::numeric_limits<double>::quiet_NaN();
  }
  if (y == 0) {
    return std::copysign(INFINITY, y);
  }
  if (exp == 2047) {
    return 0;
  }
  if (!exp) {
    int n = std::countl_zero(bits) - 11;
    bits <<= n;
    exp = 1 - n;
  }
  int index = (((exp & 1) << 3) | ((bits >> 49) & 7)) ^ 8;
  return std::bit_cast<double>((uint64_t(1022 - ((exp - 1023) >> 1)) << 52) |
                               (uint64_t(lut[index]) << 44));
}
uint32_t vector_rsqrt(uint32_t bits) {
  if ((bits >> 23) - 1 <= 253u) {
    return GetNormalVRsqrteTable()[(bits >> 9) & 32767] -
           (((bits >> 24) - 63) << 23);
  }
  if ((bits & 0x7fffffff) > 0x7f800000) {
    return bits | 0x400000;
  }
  if (!(bits & 0x7fffffff)) {
    return bits | 0x7f800000;
  }
  if (bits >> 31) {
    return 0x7fc00000;
  }
  if (bits == 0x7f800000) {
    return 0;
  }
  if (bits == 0x400000) {
    return 0x5f34fd00;
  }
  int n = std::countl_zero(bits) - 8;
  int e = 1 - n;
  bits <<= n;
  return GetNormalVRsqrteTable()[((e & 1) << 14) | ((bits >> 9) & 16383)] -
         ((uint32_t((e >> 1) - 63)) << 23);
}
// A dot product or splat can feed a reciprocal. Compare all bits after
// input normalization. This keeps negative zero and NaN payloads distinct.
template <bool reciprocal>
inline void vector_estimate(vec128_t& dest, uint32x4_t bits) {
  auto lookup = [](uint32_t x) {
    if constexpr (reciprocal) {
      return ppc::EstimateReciprocal(x);
    } else {
      return vector_rsqrt(x);
    }
  };
  uint32_t first = lookup(bits[0]);
  if (!vmaxvq_u32(bits ^ vdupq_laneq_u32(bits, 0))) {
    vst1q_u32(dest.u32, vdupq_n_u32(first));
    return;
  }
  dest.u32[0] = first;
  for (unsigned lane = 1; lane < 4; ++lane) {
    dest.u32[lane] = lookup(bits[lane]);
  }
}
void write_status(Context* c, uint32_t v) {
  bool invalid = (v & 0x01f80700) != 0;
  bool enabled = ((v >> 25) & (v >> 3) & 15) || (invalid && (v & 128));
  c->set_fpscr_value((v & ~0x60000004u) | (uint32_t(invalid) << 29) |
                     (uint32_t(enabled) << 30));
}
uint32x4_t flush_vector(uint32x4_t bits, bool njm) {
  if (!njm) {
    return bits;
  }
  // A zero exponent maps to the original sign bit. Preserve the complete
  // representation of every nonzero exponent, including NaN payloads.
  auto full = vtstq_u32(bits, vdupq_n_u32(0x7f800000u));
  return bits & (full | vdupq_n_u32(0x80000000u));
}
float32x4_t vector_input(const vec128_t& v, bool njm) {
  return vreinterpretq_f32_u32(flush_vector(vld1q_u32(v.u32), njm));
}
float32x4_t propagate(float32x4_t src, float32x4_t result) {
  return vbslq_f32(vceqq_f32(src, src), result,
                   vreinterpretq_f32_u32(vreinterpretq_u32_f32(src) |
                                         vdupq_n_u32(0x00400000)));
}

bool scalar(Context* c, Op op, uint32_t w) {
#pragma clang fp exceptions(strict)
#pragma clang fp contract(off)
  // A guest rounding mode must never escape to a kernel callback or VMX.
  struct ScopedRounding {
    int previous = -1;
    explicit ScopedRounding(unsigned mode) {
      if (mode) {
        constexpr int modes[] = {FE_TONEAREST, FE_TOWARDZERO, FE_UPWARD,
                                 FE_DOWNWARD};
        previous = std::fegetround();
        std::fesetround(modes[mode]);
      }
    }
    ~ScopedRounding() {
      if (previous >= 0) {
        std::fesetround(previous);
      }
    }
  } rounding(c->fpscr.value & 3);
  const unsigned d = w >> 21 & 31, a = w >> 16 & 31, b = w >> 11 & 31,
                 z = w >> 6 & 31;
  auto* f = c->f;
  const double x = f[a], y = f[b], m = f[z];
  double value;
  bool rc = w & 1;
  uint32_t flags = 0;
  // Only record forms consume the ARM exception status. Keep the common
  // non-record forms free of status-register reads and writes.
  auto summary = [&](uint32_t raised) {
    c->fpscr.value &= 0x0fffffff;
    c->fpscr_summary =
        (raised ? 8 : 0) | ((raised & 1) ? 2 : 0) | ((raised & 4) ? 1 : 0);
  };
  if (rc) {
    __builtin_arm_wsr64("fpsr", 0);
  }

  auto round = [&](double v) {
    switch (c->fpscr.value & 3) {
      case 1:
        return std::trunc(v);
      case 2:
        return std::ceil(v);
      case 3:
        return std::floor(v);
      default:
        return std::nearbyint(v);
    }
  };
  switch (op) {
    case Op::faddx:
    case Op::faddsx:
      value = x + y;
      break;
    case Op::fsubx:
    case Op::fsubsx:
      value = x - y;
      break;
    case Op::fmulx:
    case Op::fmulsx:
      value = x * m;
      break;
    case Op::fdivx:
    case Op::fdivsx:
      value = x / y;
      break;
    case Op::fmaddx:
    case Op::fmaddsx:
      value = std::fma(x, m, y);
      break;
    case Op::fmsubx:
    case Op::fmsubsx:
      value = std::fma(x, m, -y);
      break;
    case Op::fnmaddx:
    case Op::fnmaddsx:
      value = -std::fma(x, m, y);
      break;
    case Op::fnmsubx:
    case Op::fnmsubsx:
      value = -std::fma(x, m, -y);
      break;
    case Op::fsqrtx:
    case Op::fsqrtsx:
      value = std::sqrt(y);
      break;
    case Op::frsqrtex:
      value = reciprocal_sqrt_estimate(y);
      break;
    case Op::fresx:
      value = ppc::EstimateReciprocalSingle(y);
      break;
    case Op::frspx:
      value = float(y);
      break;
    case Op::fcfidx:
      value = double(std::bit_cast<int64_t>(y));
      break;
    case Op::fctiwx:
    case Op::fctiwzx:
    case Op::fctidx:
    case Op::fctidzx: {
      bool word = op == Op::fctiwx || op == Op::fctiwzx;
      double n =
          op == Op::fctiwzx || op == Op::fctidzx ? std::trunc(y) : round(y);
      int64_t v = std::isnan(n) || n <= -0x1p63 ? INT64_MIN
                  : n >= 0x1p63                 ? INT64_MAX
                                                : int64_t(n);
      if (word) {
        v = std::clamp<int64_t>(v, INT32_MIN, INT32_MAX);
      }
      double limit = word ? 0x1p31 : 0x1p63;
      summary(rc ? (!(n >= -limit && n < limit) ? 1 : n != y ? 16 : 0) : 0);
      value = std::bit_cast<double>(v);
      goto put;
    }
    case Op::fselx:
      value = x >= 0 ? m : y;
      goto put;
    case Op::fmrx:
      value = y;
      goto put;
    case Op::fabsx:
      value = std::fabs(y);
      goto put;
    case Op::fnegx:
      value = -y;
      goto put;
    case Op::fnabsx:
      value = -std::fabs(y);
      goto put;
    case Op::fcmpo:
    case Op::fcmpu: {
      uint32_t code = x < y ? 8 : x > y ? 4 : x == y ? 2 : 1;
      // Follow InstrEmit_fcmpx_ in ppc_emit_fpu.cc. Xenia currently writes
      // the selected CR field only, leaving FPSCR.FPCC unchanged.
      for (int j = 0; j < 4; j++) {
        cr(c)[(d & 28) + j] = (code >> (3 - j)) & 1;
      }
      return true;
    }
    case Op::mffsx:
      value = std::bit_cast<double>(uint64_t(c->fpscr_value()) |
                                    0xfff8000000000000ull);
      goto put;
    case Op::mtfsfx: {
      uint32_t mask = 0;
      for (unsigned j = 0; j < 8; j++) {
        if (w & (1u << (17 + j))) {
          mask |= 15u << (4 * j);
        }
      }
      write_status(
          c, (c->fpscr_value() & ~mask) | (std::bit_cast<uint64_t>(y) & mask));
      goto record;
    }
    case Op::mtfsfix: {
      uint32_t shift = 28 - (d & 28);
      write_status(c, (c->fpscr_value() & ~(15u << shift)) |
                          (((w >> 12) & 15) << shift));
      goto record;
    }
    case Op::mtfsb0x:
    case Op::mtfsb1x: {
      uint32_t mask = 1u << (31 - d);
      uint32_t old = c->fpscr_value();
      bool raise = op == Op::mtfsb1x && !(old & mask) && (mask & 0x1ff80700u);
      if (d != 1 && d != 2) {
        write_status(c, (old & ~mask) | (op == Op::mtfsb1x ? mask : 0) |
                            (raise ? 0x80000000u : 0));
      }
      goto record;
    }
    case Op::mcrfs: {
      unsigned shift = 28 - (a & 28);
      for (int j = 0; j < 4; j++) {
        cr(c)[(d & 28) + j] = (c->fpscr_value() >> (shift + 3 - j)) & 1;
      }
      write_status(c, c->fpscr_value() & ~((15u << shift) & 0x9ff80700u));
      return true;
    }
    default:
      return false;
  }
  {
    bool estimate = op == Op::frsqrtex || op == Op::fresx;
    bool sqrt = op == Op::fsqrtx || op == Op::fsqrtsx;
    bool div = op == Op::fdivx || op == Op::fdivsx;
    bool mul = op == Op::fmulx || op == Op::fmulsx;
    bool fused =
        ((w >> 1) & 31) >= 28 && ((w >> 1) & 31) <= 31 && op != Op::fcfidx;
    bool unary = sqrt || estimate || op == Op::frspx || op == Op::fcfidx;
    double aa = unary ? 0 : x, bb = mul || op == Op::fcfidx ? 0 : y,
           mm = mul || fused ? m : 0;
    bool suppress = false;
    if (op != Op::fcfidx && op != Op::frspx) {
      if (std::isnan(value)) {
        auto first = std::isnan(aa)   ? aa
                     : std::isnan(bb) ? bb
                     : std::isnan(mm)
                         ? mm
                         : std::numeric_limits<double>::quiet_NaN();
        value = std::bit_cast<double>(std::bit_cast<uint64_t>(first) |
                                      (1ull << 51));
      } else if (fused && value == 0 &&
                 (op == Op::fnmaddx || op == Op::fnmaddsx ||
                  op == Op::fnmsubx || op == Op::fnmsubsx)) {
        double add = op == Op::fnmaddx || op == Op::fnmaddsx ? y : -y;
        // Negate after rounding. An ARM fused negative op has different zero
        // signs.
        double rounded = std::fma(x, m, add);
        // Clang can otherwise refold the sign change into the fused operation.
        __asm__("" : "+w"(rounded));
        uint64_t bits = std::bit_cast<uint64_t>(rounded);
        value = std::bit_cast<double>(bits ^ (1ull << 63));
      }
    }
    if ((w >> 26) == 59 && !estimate && !std::isnan(value)) {
      auto outside = [](double t) {
        return (t != 0 && std::fabs(t) < 0x1p-149) || std::fabs(t) >= 0x1p128;
      };
      bool quirk = (outside(aa) || outside(bb) || outside(mm)) &&
                   std::isfinite(aa) && std::isfinite(bb) && std::isfinite(mm);
      if (!quirk) {
        value = float(value);
      } else if (!div && !sqrt) {
        value = std::numeric_limits<double>::quiet_NaN();
        suppress = true;
      }
    }
    f[d] = value;
    if (rc && !suppress) {
      flags = __builtin_arm_rsr64("fpsr") & 31;
      auto snan = [](double v) {
        uint64_t bits = std::bit_cast<uint64_t>(v) & 0x7fffffffffffffff;
        return bits > 0x7ff0000000000000 && bits < 0x7ff8000000000000;
      };
      if (estimate) {
        flags = (y == 0)                                      ? 2
                : (op == Op::frsqrtex && y < 0)               ? 1
                : (op == Op::fresx && std::abs(y) < 0x1p-128) ? 4
                                                              : 0;
      }
      if (snan(aa) || snan(bb) || snan(mm)) {
        flags |= 1;
      }
      if (fused && ((x == 0 && std::isinf(m)) || (m == 0 && std::isinf(x)))) {
        flags |= 1;
      }
    }
    summary(flags);
    goto record;
  }
put:
  f[d] = value;
record:
  if (w & 1) {
    for (int j = 0; j < 4; j++) {
      cr(c)[4 + j] = (c->fpscr_value() >> (31 - j)) & 1;
    }
  }
  return true;
}
template <typename T>
T saturate(Context* c, int64_t x) {
  int64_t v = std::clamp<int64_t>(x, std::numeric_limits<T>::min(),
                                  std::numeric_limits<T>::max());
  c->vscr_sat |= x != v;
  return T(v);
}
// Shared by the general decoder and the specialized VMX dispatch sites.
inline __attribute__((always_inline)) void vector_float(Context* c, Op op,
                                                        bool ext, unsigned d,
                                                        unsigned a, unsigned b,
                                                        unsigned z, bool njm) {
  auto& dest = c->v[d];
  const auto& x = c->v[a];
  const auto& y = c->v[b];
  auto va = vector_input(x, njm), vb = vector_input(y, njm);
  float32x4_t result;
  switch (op) {
    case Op::vaddfp:
    case Op::vaddfp128:
      result = va + vb;
      break;
    case Op::vsubfp:
    case Op::vsubfp128:
      result = va - vb;
      break;
    case Op::vmulfp128:
      result = va * vb;
      break;
    case Op::vmaxfp:
    case Op::vmaxfp128:
      result = vmaxq_f32(va, vb);
      break;
    case Op::vminfp:
    case Op::vminfp128:
      result = vminq_f32(va, vb);
      break;
    default: {
      auto vc = vector_input(ext ? dest : c->v[z], njm);
      if (ext && op != Op::vmaddcfp128) {
        std::swap(vb, vc);
      }
      bool sub = op == Op::vnmsubfp || op == Op::vnmsubfp128;
      result = vfmaq_f32(sub ? -vb : vb, va, vc);
      if (sub) {
        result = vbslq_f32(vceqq_f32(result, result), -result, result);
      }
      result = propagate(vc, result);
      break;
    }
  }
  result = propagate(va, propagate(vb, result));
  vst1q_u32(dest.u32, flush_vector(vreinterpretq_u32_f32(result), njm));
}

// Keep the dot product rounding and saturation identical on both paths.
inline void vector_dot(vec128_t& dest, Op op, const vec128_t& x,
                       const vec128_t& y, bool njm) {
  auto u = vector_input(x, njm), t = vector_input(y, njm);
  float64x2_t lo =
      vcvt_f64_f32(vget_low_f32(u)) * vcvt_f64_f32(vget_low_f32(t));
  float64x2_t hi = vcvt_high_f64_f32(u) * vcvt_high_f64_f32(t);
  if (op == Op::vmsum3fp128) {
    // Keeps the sign if the other products are all -0.
    hi[1] = -0.0;
  }
  double sum = vaddvq_f64(lo + hi);
  float dot = float(std::bit_cast<double>(std::bit_cast<uint64_t>(sum) &
                                          0xffffffffe0000000ull));
  // Finish the scalar value once before broadcasting to all lanes.
  // Preserve finite-overflow canonicalization and signed underflow.
  uint32_t bits = std::bit_cast<uint32_t>(dot);
  if ((bits & 0x7fffffffu) == 0x7f800000u && std::isfinite(sum)) {
    bits = std::bit_cast<uint32_t>(std::numeric_limits<float>::quiet_NaN());
  }
  if (!(bits & 0x7f800000u)) {
    bits &= 0x80000000u;
  }
  vst1q_u32(dest.u32, vdupq_n_u32(bits));
}

// Build into a temporary so aliased inputs and partially replaced outputs
// retain their architectural values until the instruction is complete.
inline bool packed_vector(Context* c, Op op, vec128_t& dest, const vec128_t& y,
                          unsigned imm, unsigned z) {
  vec128_t v{};
  switch (op) {
    case Op::vupkd3d128: {
      uint32_t q = y.u32[3];
      unsigned type = imm >> 2;
      if (type == 0) {
        for (int j = 0; j < 4; j++) {
          v.u32[j] = 0x3f800000 | ((q >> (((2 - j) & 3) * 8)) & 255);
        }
      } else if (type == 1 || type == 4 || type == 3 || type == 5) {
        bool two = type == 1 || type == 3;
        v.f32[3] = 1;
        for (int j = 0; j < (two ? 2 : 4); j++) {
          uint16_t n = y.u16[(two ? 6 : 4) + (j ^ 1)];
          if (type == 1 || type == 4) {
            v.u32[j] = n == 0x8000 ? 0x7fc00000 : 0x40400000 + int16_t(n);
          } else {
            v.f32[j] = xenos_half_to_float(n);
          }
        }
      } else if (type == 2 || type == 6) {
        uint64_t n = type == 2 ? q : (uint64_t(y.u32[2]) << 32) | q;
        int bits = type == 2 ? 10 : 20;
        for (int j = 0; j < 3; j++) {
          // The minimum signed value is the packed NaN sentinel.
          int32_t component = int32_t(n << (32 - bits)) >> (32 - bits);
          v.u32[j] = component == -(1 << (bits - 1)) ? 0x7FC00000u
                                                     : 0x40400000u + component;
          n >>= bits;
        }
        // W is unsigned and biased around 1.0, unlike XYZ (3.0).
        v.u32[3] = 0x3F800000u + uint32_t(n);
      } else {
        return false;
      }
      break;
    }
    case Op::vpkd3d128: {
      unsigned type = imm >> 2, count = imm & 3, shift = z & 3;
      uint64_t p = 0;
      if (type > 6) {
        return false;
      }
      for (int j = 0; j < 4; j++) {
        if ((type == 1 || type == 3) && j >= 2) {
          break;
        }
        int bits = type == 0   ? 8
                   : type == 2 ? (j == 3 ? 2 : 10)
                   : type == 6 ? (j == 3 ? 4 : 20)
                               : 16;
        uint64_t mask = (1u << bits) - 1;
        int lane = type == 0                ? ((2 - j) & 3)
                   : type == 1 || type == 3 ? 1 - j
                   : type == 4 || type == 5 ? 3 - j
                                            : j;
        int sh =
            (type == 2 || type == 6) ? (type == 2 ? 10 : 20) * j : lane * bits;
        if (type == 3 || type == 5) {
          p |= uint64_t(float_to_xenos_half(y.f32[j])) << sh;
        } else {
          bool sign = type != 0 && ((type != 2 && type != 6) || j < 3);
          int high = sign ? int(mask >> 1) : int(mask);
          int low = sign ? -high : 0;
          int64_t n = int64_t(int32_t(y.u32[j])) - 0x40400000;
          bool nan = std::isnan(y.f32[j]);
          if (n > high || n < low || nan) {
            c->vscr_sat = 1;
          }
          n = nan ? (sign ? low - 1 : 0) : std::clamp<int64_t>(n, low, high);
          p |= (uint64_t(n) & mask) << sh;
        }
      }
      v = dest;
      if (count && !(count == 3 && shift == 3)) {
        v.u32[3 - shift] = uint32_t(p);
      }
      if (count >= 2 && (shift < 3 || count == 3)) {
        v.u32[(6 - shift) & 3] = uint32_t(p >> 32);
      }
      break;
    }
    default:
      return false;
  }
  dest = v;
  return true;
}

bool execute_math(Context* c, Op op, uint32_t w, uint32_t ex) {
  if ((w >> 26) == 63 || (w >> 26) == 59) {
    return scalar(c, op, w);
  }
  if (op == Op::kInvalid) {
    return false;
  }
  const auto format = ppc::GetOpcodeDisasmInfo(op).format;
  using F = ppc::PPCOpcodeFormat;
  const bool ext = format >= F::kVX128;
  const unsigned d = ((w >> 21) & 31) | (ext ? (w & 12) << 3 : 0),
                 imm = w >> 16 & 31;
  const unsigned a = imm | (ext ? (w & 32) | ((w >> 4) & 64) : 0),
                 b = ((w >> 11) & 31) | (ext ? (w & 3) << 5 : 0);
  const unsigned z = w >> 6 & 31, off = ex & 15;
  const auto& x = c->v[a];
  const auto& y = c->v[b];
  auto& dest = c->v[d];
  vec128_t v{};
  uint8_t bytes[16] = {};
  auto unpack = [&](const vec128_t& u) { return vrev32q_u8(vld1q_u8(u.u8)); };
  auto pack = [&](uint8x16_t u) { vst1q_u8(dest.u8, vrev32q_u8(u)); };
  bool njm = (c->vscr_vec.u32[3] & 0x10000) != 0;
  switch (op) {
    case Op::vaddfp:
    case Op::vaddfp128:
    case Op::vsubfp:
    case Op::vsubfp128:
    case Op::vmulfp128:
    case Op::vmaxfp:
    case Op::vmaxfp128:
    case Op::vminfp:
    case Op::vminfp128:
    case Op::vmaddfp:
    case Op::vnmsubfp:
    case Op::vmaddfp128:
    case Op::vmaddcfp128:
    case Op::vnmsubfp128: {
      vector_float(c, op, ext, d, a, b, z, njm);
      return true;
    }
    case Op::lvx:
    case Op::lvx128:
    case Op::lvxl:
    case Op::lvxl128:
    case Op::lvebx:
    case Op::lvehx:
    case Op::lvewx:
    case Op::lvewx128:
      pack(vld1q_u8(c->TranslateVirtual(ex & ~15u)));
      return true;
    case Op::stvx:
    case Op::stvx128:
    case Op::stvxl:
    case Op::stvxl128:
      vst1q_u8(c->TranslateVirtual(ex & ~15u), unpack(dest));
      return true;
    case Op::lvlx:
    case Op::lvlx128:
    case Op::lvlxl:
    case Op::lvlxl128:
      std::memcpy(bytes, c->TranslateVirtual(ex), 16 - off);
      pack(vld1q_u8(bytes));
      return true;
    case Op::lvrx:
    case Op::lvrx128:
    case Op::lvrxl:
    case Op::lvrxl128:
      if (off) {
        std::memcpy(bytes + 16 - off, c->TranslateVirtual(ex & ~15u), off);
      }
      pack(vld1q_u8(bytes));
      return true;
    case Op::stvlx:
    case Op::stvlx128:
    case Op::stvlxl:
    case Op::stvlxl128:
      vst1q_u8(bytes, unpack(dest));
      std::memcpy(c->TranslateVirtual(ex), bytes, 16 - off);
      return true;
    case Op::stvrx:
    case Op::stvrx128:
    case Op::stvrxl:
    case Op::stvrxl128:
      vst1q_u8(bytes, unpack(dest));
      if (off) {
        std::memcpy(c->TranslateVirtual(ex & ~15u), bytes + 16 - off, off);
      }
      return true;
    case Op::stvewx:
    case Op::stvewx128:
      store(c, ex & ~3u, dest.u32[off / 4]);
      return true;
    case Op::stvehx:
      store(c, ex & ~1u, dest.u16[(off / 2) ^ 1]);
      return true;
    case Op::stvebx:
      store(c, ex, dest.u8[off ^ 3]);
      return true;
    case Op::lvsl:
    case Op::lvsl128:
    case Op::lvsr:
    case Op::lvsr128:
      for (unsigned j = 0; j < 16; j++) {
        v.u8[j ^ 3] =
            j + ((op == Op::lvsl || op == Op::lvsl128) ? off : 16 - off);
      }
      break;
    case Op::mfvscr:
      v = c->vscr_vec;
      v.u32[3] |= c->vscr_sat;
      break;
    case Op::mtvscr:
      c->vscr_vec = y;
      c->vscr_sat = y.u32[3] & 1;
      c->vscr_vec.u32[3] &= ~1u;
      return true;
    case Op::vperm:
    case Op::vperm128: {
      auto mask = unpack(c->v[ext ? z & 7 : z]) & vdupq_n_u8(31);
      uint8x16x2_t ab = {unpack(x), unpack(y)};
      pack(vqtbl2q_u8(ab, mask));
      return true;
    }
    case Op::vpermwi128: {
      uint32_t perm = imm | ((w >> 1) & 224);
      for (int j = 0; j < 4; j++) {
        v.u32[j] = y.u32[(perm >> (6 - 2 * j)) & 3];
      }
      break;
    }
    case Op::vrlimi128:
      for (int j = 0; j < 4; j++) {
        v.u32[j] = (imm & (8 >> j)) ? y.u32[(j + (z & 3)) & 3] : dest.u32[j];
      }
      break;
    case Op::vsel:
    case Op::vsel128: {
      const auto& mask = ext ? dest : c->v[z];
      for (int j = 0; j < 4; j++) {
        v.u32[j] = (y.u32[j] & mask.u32[j]) | (x.u32[j] & ~mask.u32[j]);
      }
      break;
    }
    case Op::vsldoi:
    case Op::vsldoi128:
      for (int j = 0; j < 16; j++) {
        int i = j + (z & 15);
        v.u8[j ^ 3] = (i < 16 ? x : y).u8[(i & 15) ^ 3];
      }
      break;
    case Op::vspltisb:
      std::fill_n(v.i8, 16, int(imm ^ 16) - 16);
      break;
    case Op::vspltish:
      std::fill_n(v.i16, 8, int(imm ^ 16) - 16);
      break;
    case Op::vspltisw:
    case Op::vspltisw128:
      std::fill_n(v.i32, 4, int(imm ^ 16) - 16);
      break;
    case Op::vspltb:
      std::fill_n(v.u8, 16, y.u8[(imm & 15) ^ 3]);
      break;
    case Op::vsplth:
      std::fill_n(v.u16, 8, y.u16[(imm & 7) ^ 1]);
      break;
    case Op::vspltw:
    case Op::vspltw128:
      std::fill_n(v.u32, 4, y.u32[imm & 3]);
      break;
    case Op::vmrghw:
    case Op::vmrghw128:
    case Op::vmrglw:
    case Op::vmrglw128: {
      unsigned start = op == Op::vmrghw || op == Op::vmrghw128 ? 0 : 2;
      for (int j = 0; j < 4; j++) {
        v.u32[j] = (j & 1 ? y : x).u32[start + j / 2];
      }
      break;
    }
    case Op::vmrghb:
    case Op::vmrglb:
      pack(op == Op::vmrghb ? vzip1q_u8(unpack(x), unpack(y))
                            : vzip2q_u8(unpack(x), unpack(y)));
      return true;
    case Op::vmrghh:
    case Op::vmrglh: {
      auto lo = vreinterpretq_u16_u8(unpack(x)),
           hi = vreinterpretq_u16_u8(unpack(y));
      pack(vreinterpretq_u8_u16(op == Op::vmrghh ? vzip1q_u16(lo, hi)
                                                 : vzip2q_u16(lo, hi)));
      return true;
    }

    case Op::vslo:
    case Op::vslo128:
    case Op::vsro:
    case Op::vsro128: {
      int skip = (y.u8[12] >> 3) & 15;
      for (int j = 0; j < 16; j++) {
        int i = (op == Op::vslo || op == Op::vslo128) ? j + skip : j - skip;
        v.u8[j ^ 3] = unsigned(i) < 16 ? x.u8[i ^ 3] : 0;
      }
      break;
    }
    case Op::vsl:
    case Op::vsr: {
      for (int j = 0; j < 16; j++) {
        int n = y.u8[j ^ 3] & 7;
        if (op == Op::vsl) {
          v.u8[j ^ 3] =
              (x.u8[j ^ 3] << n) | (j < 15 ? x.u8[(j + 1) ^ 3] >> (8 - n) : 0);
        } else {
          v.u8[j ^ 3] =
              (x.u8[j ^ 3] >> n) | (j ? x.u8[(j - 1) ^ 3] << (8 - n) : 0);
        }
      }
      break;
    }
    case Op::vpkpx:
      for (int j = 0; j < 8; j++) {
        uint32_t pixel = (j < 4 ? x : y).u32[j & 3];
        v.u16[j ^ 1] = ((pixel >> 9) & 0xfc00) | ((pixel >> 6) & 0x3e0) |
                       ((pixel >> 3) & 31);
      }
      break;
    case Op::vupkhpx:
    case Op::vupklpx:
      for (int j = 0; j < 4; j++) {
        uint32_t n = y.u16[(j + (op == Op::vupkhpx ? 0 : 4)) ^ 1];
        v.u32[j] = ((n & 32768) ? 0xff000000 : 0) | ((n << 6) & 0x1f0000) |
                   ((n << 3) & 0x1f00) | (n & 31);
      }
      break;
    case Op::vupkd3d128:
    case Op::vpkd3d128:
      return packed_vector(c, op, dest, y, imm, z);
    case Op::vminub:
      for (int j = 0; j < 16; j++) {
        v.u8[j] = std::min(x.u8[j], y.u8[j]);
      }
      break;
    case Op::vmaxub:
      for (int j = 0; j < 16; j++) {
        v.u8[j] = std::max(x.u8[j], y.u8[j]);
      }
      break;
    case Op::vcmpgtub:
      for (int j = 0; j < 16; j++) {
        v.u8[j] = -(x.u8[j] > y.u8[j]);
      }
      break;
    case Op::vcmpequb:
      for (int j = 0; j < 16; j++) {
        v.u8[j] = -(x.u8[j] == y.u8[j]);
      }
      break;
    case Op::vaddubm:
      for (int j = 0; j < 16; j++) {
        v.u8[j] = x.u8[j] + y.u8[j];
      }
      break;
    case Op::vsububm:
      for (int j = 0; j < 16; j++) {
        v.u8[j] = x.u8[j] - y.u8[j];
      }
      break;
    case Op::vslb:
      for (int j = 0; j < 16; j++) {
        v.u8[j] = x.u8[j] << (y.u8[j] & 7);
      }
      break;
    case Op::vrlb:
      for (int j = 0; j < 16; j++) {
        v.u8[j] = std::rotl(x.u8[j], int(y.u8[j] & 7));
      }
      break;
    case Op::vsrb:
      for (int j = 0; j < 16; j++) {
        v.u8[j] = x.u8[j] >> (y.u8[j] & 7);
      }
      break;
    case Op::vavgub:
      for (int j = 0; j < 16; j++) {
        v.u8[j] = (int64_t(x.u8[j]) + y.u8[j] + 1) >> 1;
      }
      break;
    case Op::vaddubs:
      for (int j = 0; j < 16; j++) {
        v.u8[j] = saturate<uint8_t>(c, int64_t(x.u8[j]) + y.u8[j]);
      }
      break;
    case Op::vsububs:
      for (int j = 0; j < 16; j++) {
        v.u8[j] = saturate<uint8_t>(c, int64_t(x.u8[j]) - y.u8[j]);
      }
      break;
    case Op::vminsb:
      for (int j = 0; j < 16; j++) {
        v.i8[j] = std::min(x.i8[j], y.i8[j]);
      }
      break;
    case Op::vmaxsb:
      for (int j = 0; j < 16; j++) {
        v.i8[j] = std::max(x.i8[j], y.i8[j]);
      }
      break;
    case Op::vcmpgtsb:
      for (int j = 0; j < 16; j++) {
        v.i8[j] = -(x.i8[j] > y.i8[j]);
      }
      break;
    case Op::vsrab:
      for (int j = 0; j < 16; j++) {
        v.i8[j] = x.i8[j] >> (y.i8[j] & 7);
      }
      break;
    case Op::vavgsb:
      for (int j = 0; j < 16; j++) {
        v.i8[j] = (int64_t(x.i8[j]) + y.i8[j] + 1) >> 1;
      }
      break;
    case Op::vaddsbs:
      for (int j = 0; j < 16; j++) {
        v.i8[j] = saturate<int8_t>(c, int64_t(x.i8[j]) + y.i8[j]);
      }
      break;
    case Op::vsubsbs:
      for (int j = 0; j < 16; j++) {
        v.i8[j] = saturate<int8_t>(c, int64_t(x.i8[j]) - y.i8[j]);
      }
      break;
    case Op::vminuh:
      for (int j = 0; j < 8; j++) {
        v.u16[j] = std::min(x.u16[j], y.u16[j]);
      }
      break;
    case Op::vmaxuh:
      for (int j = 0; j < 8; j++) {
        v.u16[j] = std::max(x.u16[j], y.u16[j]);
      }
      break;
    case Op::vcmpgtuh:
      for (int j = 0; j < 8; j++) {
        v.u16[j] = -(x.u16[j] > y.u16[j]);
      }
      break;
    case Op::vcmpequh:
      for (int j = 0; j < 8; j++) {
        v.u16[j] = -(x.u16[j] == y.u16[j]);
      }
      break;
    case Op::vadduhm:
      for (int j = 0; j < 8; j++) {
        v.u16[j] = x.u16[j] + y.u16[j];
      }
      break;
    case Op::vsubuhm:
      for (int j = 0; j < 8; j++) {
        v.u16[j] = x.u16[j] - y.u16[j];
      }
      break;
    case Op::vslh:
      for (int j = 0; j < 8; j++) {
        v.u16[j] = x.u16[j] << (y.u16[j] & 15);
      }
      break;
    case Op::vrlh:
      for (int j = 0; j < 8; j++) {
        v.u16[j] = std::rotl(x.u16[j], int(y.u16[j] & 15));
      }
      break;
    case Op::vsrh:
      for (int j = 0; j < 8; j++) {
        v.u16[j] = x.u16[j] >> (y.u16[j] & 15);
      }
      break;
    case Op::vavguh:
      for (int j = 0; j < 8; j++) {
        v.u16[j] = (int64_t(x.u16[j]) + y.u16[j] + 1) >> 1;
      }
      break;
    case Op::vadduhs:
      for (int j = 0; j < 8; j++) {
        v.u16[j] = saturate<uint16_t>(c, int64_t(x.u16[j]) + y.u16[j]);
      }
      break;
    case Op::vsubuhs:
      for (int j = 0; j < 8; j++) {
        v.u16[j] = saturate<uint16_t>(c, int64_t(x.u16[j]) - y.u16[j]);
      }
      break;
    case Op::vminsh:
      for (int j = 0; j < 8; j++) {
        v.i16[j] = std::min(x.i16[j], y.i16[j]);
      }
      break;
    case Op::vmaxsh:
      for (int j = 0; j < 8; j++) {
        v.i16[j] = std::max(x.i16[j], y.i16[j]);
      }
      break;
    case Op::vcmpgtsh:
      for (int j = 0; j < 8; j++) {
        v.i16[j] = -(x.i16[j] > y.i16[j]);
      }
      break;
    case Op::vsrah:
      for (int j = 0; j < 8; j++) {
        v.i16[j] = x.i16[j] >> (y.i16[j] & 15);
      }
      break;
    case Op::vavgsh:
      for (int j = 0; j < 8; j++) {
        v.i16[j] = (int64_t(x.i16[j]) + y.i16[j] + 1) >> 1;
      }
      break;
    case Op::vaddshs:
      for (int j = 0; j < 8; j++) {
        v.i16[j] = saturate<int16_t>(c, int64_t(x.i16[j]) + y.i16[j]);
      }
      break;
    case Op::vsubshs:
      for (int j = 0; j < 8; j++) {
        v.i16[j] = saturate<int16_t>(c, int64_t(x.i16[j]) - y.i16[j]);
      }
      break;
    case Op::vavguw:
      for (int j = 0; j < 4; j++) {
        v.u32[j] = (int64_t(x.u32[j]) + y.u32[j] + 1) >> 1;
      }
      break;
    case Op::vadduws:
      for (int j = 0; j < 4; j++) {
        v.u32[j] = saturate<uint32_t>(c, int64_t(x.u32[j]) + y.u32[j]);
      }
      break;
    case Op::vsubuws:
      for (int j = 0; j < 4; j++) {
        v.u32[j] = saturate<uint32_t>(c, int64_t(x.u32[j]) - y.u32[j]);
      }
      break;
    case Op::vavgsw:
      for (int j = 0; j < 4; j++) {
        v.i32[j] = (int64_t(x.i32[j]) + y.i32[j] + 1) >> 1;
      }
      break;
    case Op::vaddsws:
      for (int j = 0; j < 4; j++) {
        v.i32[j] = saturate<int32_t>(c, int64_t(x.i32[j]) + y.i32[j]);
      }
      break;
    case Op::vsubsws:
      for (int j = 0; j < 4; j++) {
        v.i32[j] = saturate<int32_t>(c, int64_t(x.i32[j]) - y.i32[j]);
      }
      break;
    case Op::vupkhsb:
    case Op::vupkhsb128:
      for (int j = 0; j < 8; j++) {
        v.i16[j ^ 1] = y.i8[(j + 0) ^ 3];
      }
      break;
    case Op::vupklsb:
    case Op::vupklsb128:
      for (int j = 0; j < 8; j++) {
        v.i16[j ^ 1] = y.i8[(j + 8) ^ 3];
      }
      break;
    case Op::vupkhsh:
    case Op::vupkhsh128:
      for (int j = 0; j < 4; j++) {
        v.i32[j ^ 0] = y.i16[(j + 0) ^ 1];
      }
      break;
    case Op::vupklsh:
    case Op::vupklsh128:
      for (int j = 0; j < 4; j++) {
        v.i32[j ^ 0] = y.i16[(j + 4) ^ 1];
      }
      break;
    case Op::vpkshss:
    case Op::vpkshss128:
      for (int j = 0; j < 16; j++) {
        v.i8[j ^ 3] = saturate<int8_t>(c, (j < 8 ? x : y).i16[(j % 8) ^ 1]);
      }
      break;
    case Op::vpkshus:
    case Op::vpkshus128:
      for (int j = 0; j < 16; j++) {
        v.u8[j ^ 3] = saturate<uint8_t>(c, (j < 8 ? x : y).i16[(j % 8) ^ 1]);
      }
      break;
    case Op::vpkuhum:
    case Op::vpkuhum128:
      for (int j = 0; j < 16; j++) {
        v.u8[j ^ 3] = (j < 8 ? x : y).u16[(j % 8) ^ 1];
      }
      break;
    case Op::vpkuhus:
    case Op::vpkuhus128:
      for (int j = 0; j < 16; j++) {
        v.u8[j ^ 3] = saturate<uint8_t>(c, (j < 8 ? x : y).u16[(j % 8) ^ 1]);
      }
      break;
    case Op::vpkswss:
    case Op::vpkswss128:
      for (int j = 0; j < 8; j++) {
        v.i16[j ^ 1] = saturate<int16_t>(c, (j < 4 ? x : y).i32[(j % 4) ^ 0]);
      }
      break;
    case Op::vpkswus:
    case Op::vpkswus128:
      for (int j = 0; j < 8; j++) {
        v.u16[j ^ 1] = saturate<uint16_t>(c, (j < 4 ? x : y).i32[(j % 4) ^ 0]);
      }
      break;
    case Op::vpkuwum:
    case Op::vpkuwum128:
      for (int j = 0; j < 8; j++) {
        v.u16[j ^ 1] = (j < 4 ? x : y).u32[(j % 4) ^ 0];
      }
      break;
    case Op::vpkuwus:
    case Op::vpkuwus128:
      for (int j = 0; j < 8; j++) {
        v.u16[j ^ 1] = saturate<uint16_t>(c, (j < 4 ? x : y).u32[(j % 4) ^ 0]);
      }
      break;
    case Op::vmsum3fp128:
    case Op::vmsum4fp128: {
      vector_dot(v, op, x, y, njm);
      break;
    }
    default:
      for (int j = 0; j < 4; j++) {
        uint32_t l = x.u32[j], r = y.u32[j];
        auto flush = [&](uint32_t bits) {
          return njm && !(bits & 0x7f800000) ? bits & 0x80000000 : bits;
        };
        float u = std::bit_cast<float>(flush(l)),
              t = std::bit_cast<float>(flush(r));
        uint32_t& k = v.u32[j];
        float& h = v.f32[j];
        switch (op) {
          case Op::vand:
          case Op::vand128:
            k = l & r;
            break;
          case Op::vandc:
          case Op::vandc128:
            k = l & ~r;
            break;
          case Op::vor:
          case Op::vor128:
            k = l | r;
            break;
          case Op::vxor:
          case Op::vxor128:
            k = l ^ r;
            break;
          case Op::vnor:
          case Op::vnor128:
            k = ~(l | r);
            break;
          case Op::vadduwm:
            k = l + r;
            break;
          case Op::vsubuwm:
            k = l - r;
            break;
          case Op::vaddcuw:
            k = l + r < l;
            break;
          case Op::vsubcuw:
            k = l >= r;
            break;
          case Op::vslw:
          case Op::vslw128:
            k = l << (r & 31);
            break;
          case Op::vsrw:
          case Op::vsrw128:
            k = l >> (r & 31);
            break;
          case Op::vsraw:
          case Op::vsraw128:
            k = int32_t(l) >> (r & 31);
            break;
          case Op::vrlw:
          case Op::vrlw128:
            k = std::rotl(l, int(r & 31));
            break;
          case Op::vmaxuw:
            k = std::max(l, r);
            break;
          case Op::vminuw:
            k = std::min(l, r);
            break;
          case Op::vmaxsw:
            k = std::max(int32_t(l), int32_t(r));
            break;
          case Op::vminsw:
            k = std::min(int32_t(l), int32_t(r));
            break;
          case Op::vrefp:
          case Op::vrefp128:
            k = ppc::EstimateReciprocal(r);
            break;
          case Op::vrsqrtefp:
          case Op::vrsqrtefp128:
            k = vector_rsqrt(flush(r));
            break;
          case Op::vexptefp:
          case Op::vexptefp128:
            k = ppc::EstimatePow2(r);
            break;
          case Op::vlogefp:
          case Op::vlogefp128:
            k = ppc::EstimateLog2(r);
            break;
          case Op::vcfsx:
          case Op::vcsxwfp128:
            h = std::ldexp(float(int32_t(r)), -int(imm));
            break;
          case Op::vcfux:
          case Op::vcuxwfp128:
            h = std::ldexp(float(r), -int(imm));
            break;
          case Op::vctsxs:
          case Op::vcfpsxws128: {
            double n = std::ldexp(double(t), imm);
            if (std::isnan(n)) {
              n = 0;
            }
            c->vscr_sat |= n >= 0x1p31 || n < -0x1p31;
            k = int32_t(std::clamp(n, -0x1p31, 0x1p31 - 1));
            break;
          }
          case Op::vctuxs:
          case Op::vcfpuxws128: {
            double n = std::ldexp(double(t), imm);
            if (std::isnan(n)) {
              n = 0;
            }
            c->vscr_sat |= n >= 0x1p32 || n < 0;
            k = uint32_t(std::clamp(n, 0., 0x1p32 - 1));
            break;
          }
          case Op::vrfim:
          case Op::vrfim128:
            h = std::floor(t);
            break;
          case Op::vrfin:
          case Op::vrfin128:
            h = std::nearbyint(t);
            break;
          case Op::vrfip:
          case Op::vrfip128:
            h = std::ceil(t);
            break;
          case Op::vrfiz:
          case Op::vrfiz128:
            h = std::trunc(t);
            break;
          case Op::vcmpequw:
          case Op::vcmpequw128:
            k = -(l == r);
            break;
          case Op::vcmpgtuw:
            k = -(l > r);
            break;
          case Op::vcmpgtsw:
            k = -(int32_t(l) > int32_t(r));
            break;
          case Op::vcmpeqfp:
          case Op::vcmpeqfp128:
            k = -(u == t);
            break;
          case Op::vcmpgefp:
          case Op::vcmpgefp128:
            k = -(u >= t);
            break;
          case Op::vcmpgtfp:
          case Op::vcmpgtfp128:
            k = -(u > t);
            break;
          case Op::vcmpbfp:
          case Op::vcmpbfp128:
            k = (!(u <= t) ? 0x80000000 : 0) | (!(u >= -t) ? 0x40000000 : 0);
            break;
          default:
            return false;
        }
      }
      break;
  }
  if (op >= Op::vcmpbfp && op <= Op::vcmpgtuw && (w & (ext ? 64 : 1024))) {
    bool all = (v.u64[0] & v.u64[1]) == ~0ull;
    bool none = (v.u64[0] | v.u64[1]) == 0;
    c->cr6.value = uint32_t(all) | (uint32_t(none) << 16);
  }
  dest = v;
  return true;
}
}  // namespace
