/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// Decode dense scalar calculations once per region. Each handler serves
// arbitrary input registers, constants and addresses. Guest stores and
// register updates remain in order, including at a partial exit.
namespace scalar_region {
using Args = ScalarRegion::Args;
using Pair = ScalarRegion::Pair;
using Step = ScalarRegion::Step;
enum class Kind : uint8_t {
  AddI,
  Add,
  Sub,
  Or,
  Rotate,
  Lwz,
  Lfs,
  Lfsx,
  Stw,
  Stfs,
  Stfsx,
  Lfsu,
  Stfsu,
  Ld,
  Std,
  Lbz,
  Lhz,
  Stb,
  Sra,
  Ext,
  Mulli,
  Mulw,
  Mul,
  Madd,
  Plus,
  Minus,
  Invalid
};
constexpr unsigned kKinds = unsigned(Kind::Invalid);

#define XE_FLOW_READ(slot, bank, reg) bank[reg]
template <Kind op, bool forward>
__attribute__((always_inline)) inline bool apply(Context* c,
                                                 DispatchCache* cache,
                                                 const Args& arg, uint64_t& gpr,
                                                 double& fp, Mapping map) {
  const auto& [d, a, b, z, imm] = arg;
  auto* r = c->r;
  auto* f = c->f;
  if constexpr (op == Kind::AddI) {
    r[d] = gpr = (forward ? gpr : XE_FLOW_READ(0, r, a)) + int32_t(imm);
  } else if constexpr (op == Kind::Add) {
    r[d] = gpr =
        (forward ? gpr : XE_FLOW_READ(0, r, a)) + XE_FLOW_READ(1, r, b);
  } else if constexpr (op == Kind::Sub) {
    r[d] = gpr =
        XE_FLOW_READ(1, r, b) - (forward ? gpr : XE_FLOW_READ(0, r, a));
  } else if constexpr (op == Kind::Or) {
    r[d] = gpr =
        (forward ? gpr : XE_FLOW_READ(0, r, a)) | XE_FLOW_READ(1, r, b);
  } else if constexpr (op == Kind::Rotate) {
    r[d] = gpr =
        std::rotl(uint32_t((forward ? gpr : XE_FLOW_READ(0, r, a))), int(b)) &
        imm;
  } else if constexpr (op == Kind::Sra) {
    auto x = int32_t((forward ? gpr : XE_FLOW_READ(0, r, a)));
    r[d] = gpr = x >> b;
    c->xer_ca = x < 0 && bool(uint32_t(x) & ((1u << b) - 1));
  } else if constexpr (op == Kind::Ext) {
    r[d] = gpr = int16_t((forward ? gpr : XE_FLOW_READ(0, r, a)));
  } else if constexpr (op == Kind::Mulli) {
    r[d] = gpr =
        (forward ? gpr : XE_FLOW_READ(0, r, a)) * uint64_t(int32_t(imm));
  } else if constexpr (op == Kind::Mulw) {
    r[d] = gpr = int64_t(int32_t((forward ? gpr : XE_FLOW_READ(0, r, a)))) *
                 int32_t(XE_FLOW_READ(1, r, b));
  } else if constexpr (op >= Kind::Mul) {
    // Single results are computed in double and rounded once. A NaN needs
    // scalar() to select the guest payload before the destination is written.
    constexpr bool mul = op == Kind::Mul, fused = op == Kind::Madd;
    const double x = (forward ? fp : XE_FLOW_READ(0, f, a)),
                 y = mul ? 0 : XE_FLOW_READ(1, f, b),
                 t = (mul || fused) ? XE_FLOW_READ(2, f, z) : 0;
    const double value = mul                ? x * t
                         : fused            ? std::fma(x, t, y)
                         : op == Kind::Plus ? x + y
                                            : x - y;
    if (std::isnan(value)) {
      return false;
    }
    f[d] = fp = double(float(value));
  } else {
    constexpr bool indexed = op == Kind::Lfsx || op == Kind::Stfsx;
    constexpr bool store = op == Kind::Stw || op == Kind::Stb ||
                           op == Kind::Stfs || op == Kind::Stfsx ||
                           op == Kind::Stfsu || op == Kind::Std;
    constexpr bool forward_base = forward && !store;
    const uint64_t sum =
        (forward_base ? gpr : XE_FLOW_READ(0, r, a)) +
        (indexed ? XE_FLOW_READ(1, r, b) : uint64_t(int32_t(imm)));
    const uint32_t addr = uint32_t(sum);
    // Exclude MMIO and all possible stores into image code, even if a
    // store starts just before the image. The caller checks the code range.
    if (may_be_mmio(addr) ||
        (store && addr >= 0x80000000u && addr < 0x90000000u)) {
      return false;
    }
    auto* mem = map.translate(c, addr);
    if constexpr (op == Kind::Lhz) {
      r[d] = gpr = load_ram<uint16_t>(mem);
    } else if constexpr (op == Kind::Lbz) {
      r[d] = gpr = load_ram<uint8_t>(mem);
    } else if constexpr (op == Kind::Stb) {
      store_ram(mem, uint8_t(forward ? gpr : XE_FLOW_READ(2, r, d)));
    } else if constexpr (op == Kind::Ld) {
      r[d] = gpr = load_ram<uint64_t>(mem);
    } else if constexpr (op == Kind::Std) {
      store_ram(mem, forward ? gpr : XE_FLOW_READ(2, r, d));
    } else if constexpr (op == Kind::Lwz) {
      r[d] = gpr = load_ram<uint32_t>(mem);
    } else if constexpr (op == Kind::Stw) {
      store_ram(mem, uint32_t(forward ? gpr : XE_FLOW_READ(2, r, d)));
    } else if constexpr (store) {
      store_ram(mem, std::bit_cast<uint32_t>(
                         float(forward ? fp : XE_FLOW_READ(2, f, d))));
    } else {
      f[d] = fp = std::bit_cast<float>(load_ram<uint32_t>(mem));
    }
    if constexpr (op == Kind::Lfsu || op == Kind::Stfsu) {
      r[a] = sum;
    }
  }
  return true;
}
#undef XE_FLOW_READ
template <Kind first, Kind second, unsigned route = 0>
uint32_t pair(Context* c, DispatchCache* cache, uint32_t pc, const Pair* p,
              uint64_t gpr, double fp, Mapping map) {
  // On an early exit, resume at the exact instruction that did not retire.
  auto fn = p[1].fn;
  if (!apply<first, (route & 1) != 0>(c, cache, p->left, gpr, fp, map)) {
    return pc;
  }
  if (!apply<second, (route & 2) != 0>(c, cache, p->right, gpr, fp, map)) {
    return pc + 4;
  }
  [[clang::musttail]] return fn(c, cache, pc + 8, p + 1, gpr, fp, map);
}
uint32_t stop(Context*, DispatchCache*, uint32_t pc, const Pair*, uint64_t,
              double, Mapping) {
  return pc;
}
// One static handler per operation pair. No native code is generated at
// runtime and no register numbers or immediates are part of the table.
template <size_t... I>
constexpr auto handlers(std::index_sequence<I...>) {
  return std::array<Step, sizeof...(I)>{
      pair<Kind(I / kKinds), Kind(I % kKinds)>...};
}
static constexpr auto kPairs =
    handlers(std::make_index_sequence<kKinds * kKinds>{});
Kind decode(uint32_t w, Args& out) {
  uint8_t d = w >> 21 & 31, a = w >> 16 & 31, b = w >> 11 & 31, z = w >> 6 & 31;
  out = {d, a, b, z, uint32_t(int16_t(w))};
  if ((w >> 26) == 59) {
    switch (w & 63) {
      case 50:
        return Kind::Mul;
      case 58:
        return Kind::Madd;
      case 42:
        return Kind::Plus;
      case 40:
        return Kind::Minus;
      default:
        return Kind::Invalid;
    }
  }
  if ((w >> 26) == 21) {
    unsigned me = (w >> 1) & 31;
    if ((w & 1) || z > me) {
      return Kind::Invalid;
    }
    out = {a, d, b, 0, (0xffffffffu >> z) & (0xffffffffu << (31 - me))};
    return Kind::Rotate;
  }
  if ((w >> 26) == 31) {
    switch (w & 2047) {
      case 532:
        return Kind::Add;
      case 824 * 2:
        out = {a, d, b, 0, 0};
        return Kind::Sra;
      case 922 * 2:
        out = {a, d, 0, 0, 0};
        return Kind::Ext;
      case 235 * 2:
        return Kind::Mulw;
      case 80:
        return Kind::Sub;
      case 888:
        if (is_delay_hint(w)) {
          return Kind::Invalid;
        }
        out = {a, d, b, 0, 0};
        return Kind::Or;
      case 1070:
        if (a) {
          return Kind::Lfsx;
        }
        break;
      case 1326:
        if (a) {
          return Kind::Stfsx;
        }
        break;
    }
    return Kind::Invalid;
  }
  if ((w >> 26) == 7) {
    return Kind::Mulli;
  }
  if (!a) {
    return Kind::Invalid;
  }
  switch (w >> 26) {
    case 14:
      return Kind::AddI;
    case 32:
      return Kind::Lwz;
    case 34:
      return Kind::Lbz;
    case 38:
      return Kind::Stb;
    case 40:
      return Kind::Lhz;
    case 36:
      return Kind::Stw;
    case 48:
      return Kind::Lfs;
    case 49:
      return Kind::Lfsu;
    case 52:
      return Kind::Stfs;
    case 53:
      return Kind::Stfsu;
    case 58:
      if (!(w & 3)) {
        return Kind::Ld;
      }
      break;
    case 62:
      if (!(w & 3)) {
        return Kind::Std;
      }
      break;
  }
  return Kind::Invalid;
}
// Track the latest integer and floating-point results independently.
// Carry them in argument registers across tail calls. The context is still
// written in program order, including on an exit in the middle of a pair.
struct Routes {
  int gpr = -1, fp = -1;
  unsigned step(Kind op, const Args& v) {
    switch (op) {
      case Kind::Stb:
      case Kind::Stw:
      case Kind::Std:
        return v.d == gpr;
      case Kind::Stfsu:
        if (v.a == gpr) {
          gpr = -1;
        }
        [[fallthrough]];
      case Kind::Stfs:
      case Kind::Stfsx:
        return v.d == fp;
      case Kind::Lfsu:
      case Kind::Lfs:
      case Kind::Lfsx: {
        bool hit = v.a == gpr;
        if (op == Kind::Lfsu && hit) {
          gpr = -1;
        }
        fp = v.d;
        return hit;
      }
      case Kind::Mul:
      case Kind::Madd:
      case Kind::Plus:
      case Kind::Minus: {
        bool hit = v.a == fp;
        fp = v.d;
        return hit;
      }
      default: {
        bool hit = v.a == gpr;
        gpr = v.d;
        return hit;
      }
    }
  }
};

// Specialize only common consumers. A miss uses the original pair,
// which reads the context and publishes both results to its successor.
template <Kind a, Kind b>
constexpr Step routed(unsigned route) {
  return route == 1   ? pair<a, b, 1>
         : route == 2 ? pair<a, b, 2>
                      : pair<a, b, 3>;
}
Step select_pair(Kind a, Kind b, unsigned route) {
  unsigned key = unsigned(a) * kKinds + unsigned(b);
  if (route) {
    switch (key) {
#define XE_ROUTE(x, y)                                 \
  case unsigned(Kind::x) * kKinds + unsigned(Kind::y): \
    return routed<Kind::x, Kind::y>(route)
      XE_ROUTE(AddI, Rotate);
      XE_ROUTE(Rotate, AddI);
      XE_ROUTE(Rotate, Lfsx);
      XE_ROUTE(Lwz, Lfs);
      XE_ROUTE(Lfs, Lwz);
      XE_ROUTE(Lwz, AddI);
      XE_ROUTE(Lwz, Rotate);
      XE_ROUTE(AddI, AddI);
      XE_ROUTE(Rotate, Rotate);
      XE_ROUTE(Add, Rotate);
      XE_ROUTE(Rotate, Stw);
      XE_ROUTE(Sub, AddI);
      XE_ROUTE(AddI, Sra);
      XE_ROUTE(Sra, Sra);
      XE_ROUTE(Sra, Stb);
      XE_ROUTE(Mulli, Sra);
      XE_ROUTE(Lfsx, Mul);
      XE_ROUTE(Lfsx, Madd);
      XE_ROUTE(Madd, Stfs);
      XE_ROUTE(Mul, Stfs);
      XE_ROUTE(Minus, Lfs);
      XE_ROUTE(Stfs, Lwz);
      XE_ROUTE(Stfsx, Lwz);
#undef XE_ROUTE
    }
    // Each case names a generic operation pair and a route. The last
    // integer and floating-point values remain the only two live slots.
    // A cold miss always falls through to the full architectural reads.
    switch ((key << 2) | route) {
      case 22:
        return pair<Kind::AddI, Kind::Lwz, 2>;
      case 26:
        return pair<Kind::AddI, Kind::Lfs, 2>;
      case 34:
        return pair<Kind::AddI, Kind::Stw, 2>;
      case 94:
        return pair<Kind::AddI, Kind::Madd, 2>;
      case 21:
        return pair<Kind::AddI, Kind::Lwz, 1>;
      case 25:
        return pair<Kind::AddI, Kind::Lfs, 1>;
      case 89:
        return pair<Kind::AddI, Kind::Mul, 1>;
      case 95:
        return pair<Kind::AddI, Kind::Madd, 3>;
      case 186:
        return pair<Kind::Add, Kind::Mulli, 2>;
      case 194:
        return pair<Kind::Add, Kind::Mul, 2>;
      case 226:
        return pair<Kind::Sub, Kind::Rotate, 2>;
      case 290:
        return pair<Kind::Sub, Kind::Mulli, 2>;
      case 227:
        return pair<Kind::Sub, Kind::Rotate, 3>;
      case 229:
        return pair<Kind::Sub, Kind::Lwz, 1>;
      case 233:
        return pair<Kind::Sub, Kind::Lfs, 1>;
      case 338:
        return pair<Kind::Or, Kind::Lfs, 2>;
      case 342:
        return pair<Kind::Or, Kind::Lfsx, 2>;
      case 321:
        return pair<Kind::Or, Kind::Sub, 1>;
      case 333:
        return pair<Kind::Or, Kind::Lwz, 1>;
      case 454:
        return pair<Kind::Rotate, Kind::Stfs, 2>;
      case 510:
        return pair<Kind::Rotate, Kind::Madd, 2>;
      case 421:
        return pair<Kind::Rotate, Kind::Add, 1>;
      case 437:
        return pair<Kind::Rotate, Kind::Lwz, 1>;
      case 441:
        return pair<Kind::Rotate, Kind::Lfs, 1>;
      case 457:
        return pair<Kind::Rotate, Kind::Stfsx, 1>;
      case 505:
        return pair<Kind::Rotate, Kind::Mul, 1>;
      case 509:
        return pair<Kind::Rotate, Kind::Madd, 1>;
      case 511:
        return pair<Kind::Rotate, Kind::Madd, 3>;
      case 530:
        return pair<Kind::Lwz, Kind::Sub, 2>;
      case 534:
        return pair<Kind::Lwz, Kind::Or, 2>;
      case 542:
        return pair<Kind::Lwz, Kind::Lwz, 2>;
      case 550:
        return pair<Kind::Lwz, Kind::Lfsx, 2>;
      case 554:
        return pair<Kind::Lwz, Kind::Stw, 2>;
      case 558:
        return pair<Kind::Lwz, Kind::Stfs, 2>;
      case 614:
        return pair<Kind::Lwz, Kind::Madd, 2>;
      case 618:
        return pair<Kind::Lwz, Kind::Plus, 2>;
      case 541:
        return pair<Kind::Lwz, Kind::Lwz, 1>;
      case 626:
        return pair<Kind::Lfs, Kind::AddI, 2>;
      case 634:
        return pair<Kind::Lfs, Kind::Sub, 2>;
      case 638:
        return pair<Kind::Lfs, Kind::Or, 2>;
      case 642:
        return pair<Kind::Lfs, Kind::Rotate, 2>;
      case 654:
        return pair<Kind::Lfs, Kind::Lfsx, 2>;
      case 714:
        return pair<Kind::Lfs, Kind::Mul, 2>;
      case 722:
        return pair<Kind::Lfs, Kind::Plus, 2>;
      case 663:
        return pair<Kind::Lfs, Kind::Stfs, 3>;
      case 738:
        return pair<Kind::Lfsx, Kind::Sub, 2>;
      case 746:
        return pair<Kind::Lfsx, Kind::Rotate, 2>;
      case 758:
        return pair<Kind::Lfsx, Kind::Lfsx, 2>;
      case 826:
        return pair<Kind::Lfsx, Kind::Plus, 2>;
      case 745:
        return pair<Kind::Lfsx, Kind::Rotate, 1>;
      case 749:
        return pair<Kind::Lfsx, Kind::Lwz, 1>;
      case 765:
        return pair<Kind::Lfsx, Kind::Stfs, 1>;
      case 829:
        return pair<Kind::Lfsx, Kind::Minus, 1>;
      case 850:
        return pair<Kind::Stw, Kind::Rotate, 2>;
      case 866:
        return pair<Kind::Stw, Kind::Stw, 2>;
      case 849:
        return pair<Kind::Stw, Kind::Rotate, 1>;
      case 853:
        return pair<Kind::Stw, Kind::Lwz, 1>;
      case 857:
        return pair<Kind::Stw, Kind::Lfs, 1>;
      case 861:
        return pair<Kind::Stw, Kind::Lfsx, 1>;
      case 865:
        return pair<Kind::Stw, Kind::Stw, 1>;
      case 869:
        return pair<Kind::Stw, Kind::Stfs, 1>;
      case 871:
        return pair<Kind::Stw, Kind::Stfs, 3>;
      case 925:
        return pair<Kind::Stw, Kind::Madd, 1>;
      case 927:
        return pair<Kind::Stw, Kind::Madd, 3>;
      case 929:
        return pair<Kind::Stw, Kind::Plus, 1>;
      case 938:
        return pair<Kind::Stfs, Kind::AddI, 2>;
      case 970:
        return pair<Kind::Stfs, Kind::Stw, 2>;
      case 974:
        return pair<Kind::Stfs, Kind::Stfs, 2>;
      case 1030:
        return pair<Kind::Stfs, Kind::Madd, 2>;
      case 937:
        return pair<Kind::Stfs, Kind::AddI, 1>;
      case 939:
        return pair<Kind::Stfs, Kind::AddI, 3>;
      case 953:
        return pair<Kind::Stfs, Kind::Rotate, 1>;
      case 961:
        return pair<Kind::Stfs, Kind::Lfs, 1>;
      case 963:
        return pair<Kind::Stfs, Kind::Lfs, 3>;
      case 965:
        return pair<Kind::Stfs, Kind::Lfsx, 1>;
      case 971:
        return pair<Kind::Stfs, Kind::Stw, 3>;
      case 973:
        return pair<Kind::Stfs, Kind::Stfs, 1>;
      case 975:
        return pair<Kind::Stfs, Kind::Stfs, 3>;
      case 1025:
        return pair<Kind::Stfs, Kind::Mul, 1>;
      case 1029:
        return pair<Kind::Stfs, Kind::Madd, 1>;
      case 1033:
        return pair<Kind::Stfs, Kind::Plus, 1>;
      case 1129:
        return pair<Kind::Stfsx, Kind::Mul, 1>;
      case 1133:
        return pair<Kind::Stfsx, Kind::Madd, 1>;
      case 1135:
        return pair<Kind::Stfsx, Kind::Madd, 3>;
      case 1265:
        return pair<Kind::Stfsu, Kind::Rotate, 1>;
      case 1297:
        return pair<Kind::Stfsu, Kind::Stfsu, 1>;
      case 1890:
        return pair<Kind::Sra, Kind::Rotate, 2>;
      case 2090:
        return pair<Kind::Mulli, Kind::Sub, 2>;
      case 2173:
        return pair<Kind::Mulli, Kind::Madd, 1>;
      case 2175:
        return pair<Kind::Mulli, Kind::Madd, 3>;
      case 2290:
        return pair<Kind::Mul, Kind::AddI, 2>;
      case 2306:
        return pair<Kind::Mul, Kind::Rotate, 2>;
      case 2318:
        return pair<Kind::Mul, Kind::Lfsx, 2>;
      case 2322:
        return pair<Kind::Mul, Kind::Stw, 2>;
      case 2330:
        return pair<Kind::Mul, Kind::Stfsx, 2>;
      case 2289:
        return pair<Kind::Mul, Kind::AddI, 1>;
      case 2307:
        return pair<Kind::Mul, Kind::Rotate, 3>;
      case 2313:
        return pair<Kind::Mul, Kind::Lfs, 1>;
      case 2317:
        return pair<Kind::Mul, Kind::Lfsx, 1>;
      case 2319:
        return pair<Kind::Mul, Kind::Lfsx, 3>;
      case 2381:
        return pair<Kind::Mul, Kind::Madd, 1>;
      case 2410:
        return pair<Kind::Madd, Kind::Rotate, 2>;
      case 2418:
        return pair<Kind::Madd, Kind::Lfs, 2>;
      case 2434:
        return pair<Kind::Madd, Kind::Stfsx, 2>;
      case 2442:
        return pair<Kind::Madd, Kind::Stfsu, 2>;
      case 2490:
        return pair<Kind::Madd, Kind::Plus, 2>;
      case 2413:
        return pair<Kind::Madd, Kind::Lwz, 1>;
      case 2417:
        return pair<Kind::Madd, Kind::Lfs, 1>;
      case 2435:
        return pair<Kind::Madd, Kind::Stfsx, 3>;
      case 2443:
        return pair<Kind::Madd, Kind::Stfsu, 3>;
      case 2481:
        return pair<Kind::Madd, Kind::Mul, 1>;
      case 2491:
        return pair<Kind::Madd, Kind::Plus, 3>;
      case 2498:
        return pair<Kind::Plus, Kind::AddI, 2>;
      case 2506:
        return pair<Kind::Plus, Kind::Sub, 2>;
      case 2522:
        return pair<Kind::Plus, Kind::Lfs, 2>;
      case 2530:
        return pair<Kind::Plus, Kind::Stw, 2>;
      case 2534:
        return pair<Kind::Plus, Kind::Stfs, 2>;
      case 2538:
        return pair<Kind::Plus, Kind::Stfsx, 2>;
      case 2501:
        return pair<Kind::Plus, Kind::Add, 1>;
      case 2507:
        return pair<Kind::Plus, Kind::Sub, 3>;
      case 2515:
        return pair<Kind::Plus, Kind::Rotate, 3>;
      case 2521:
        return pair<Kind::Plus, Kind::Lfs, 1>;
      case 2525:
        return pair<Kind::Plus, Kind::Lfsx, 1>;
      case 2531:
        return pair<Kind::Plus, Kind::Stw, 3>;
      case 2539:
        return pair<Kind::Plus, Kind::Stfsx, 3>;
      case 2595:
        return pair<Kind::Plus, Kind::Plus, 3>;
      case 2638:
        return pair<Kind::Minus, Kind::Stfs, 2>;
      case 2690:
        return pair<Kind::Minus, Kind::Mul, 2>;
    }
  }
  return kPairs[key];
}

#include "xenia/cpu/backend/interpreter_loop_groups.inc"

unsigned index(uint32_t pc) { return ((pc >> 4) ^ (pc >> 10)) & 63; }
XE_INTERP_TAIL uint32_t execute(Context* c, DispatchCache* cache, uint32_t pc,
                                uint32_t w, uint32_t ra, Mapping bias) {
  auto* p = cache->scalar_regions[index(pc)].get();
  if (!p || p->pc != pc || ra - pc < p->size || (c->fpscr.value & 3)) {
    [[clang::musttail]] return unchain(c, cache, pc, w, ra, bias);
  }
  // The compare covers the entire region including a folded bdnz.
  // No accepted instruction can modify the executable image.
  uint32_t next;
  for (;;) {
    if (!matching_code(bias.low + pc, p->words, p->size)) {
      uint32_t live = bias.instruction(pc);
      [[clang::musttail]] return refill(c, cache, pc, live, ra, bias);
    }
    // A widened float cannot have an exponent outside the single range
    // unless it is nonfinite. Remaining arithmetic inputs are live-ins.
    for (uint32_t m = p->inputs; m; m &= m - 1) {
      if (special_single(c->f[std::countr_zero(m)])) {
        [[clang::musttail]] return unchain(c, cache, pc, w, ra, bias);
      }
    }
    const uint32_t end = pc + p->size - 4 * p->counted;
    next = p->pairs[0].fn(c, cache, pc, p->pairs, 0, 0, bias);
    // These non-recording operations have identical FPSCR effects.
    // Apply them once, and only if the first one retired.
    if (next > p->first_math) {
      c->fpscr.value &= 0x0fffffff;
      c->fpscr_summary = 0;
    }
    if (next != end) {
      return next;
    }
    if (!p->counted) {
      break;
    }
    if (!branch_on_count(c, 16)) {
      next += 4;
      break;
    }
    if (__atomic_load_n(&c->preempt_requested, __ATOMIC_RELAXED)) {
      return pc;
    }
  }
  if (next == ra || !(next & 4095)) {
    return next;
  }
  uint32_t live = bias.instruction(next);
  auto& slot = cache->entries[(next >> 2) & DispatchCache::kEntryMask];
  auto fn = slot.resolve(live);
  [[clang::musttail]] return fn(c, cache, next, live, ra, bias);
}
__attribute__((noinline)) bool install(Context* c, DispatchCache* cache,
                                       uint32_t pc, uint32_t w, uint32_t ra) {
  const unsigned limit =
      std::min({4 * ScalarRegion::kLimit, 4096u - (pc & 4095), ra - pc});
  if (pc < 0x80040000u || pc >= 0x90000000u || limit < 48) {
    return false;
  }
  ScalarRegion p;
  unsigned n = 0;
  Routes routes;
  // Only inputs read before definition need checking. Region arithmetic
  // produces widened binary32 values and leaves the rounding mode intact.
  uint32_t inputs = 0, defined = 0, first_math = UINT32_MAX;
  auto track = [&](Kind kind, const Args& v, uint32_t at) {
    if (kind >= Kind::Mul) {
      if (first_math == UINT32_MAX) {
        first_math = at;
      }
      uint32_t src = 1u << v.a;
      if (kind != Kind::Mul) {
        src |= 1u << v.b;
      }
      if (kind == Kind::Mul || kind == Kind::Madd) {
        src |= 1u << v.z;
      }
      inputs |= src & ~defined;
    }
    if (kind >= Kind::Mul || kind == Kind::Lfs || kind == Kind::Lfsx ||
        kind == Kind::Lfsu) {
      defined |= 1u << v.d;
    }
  };
  // Stay in the current code page and never read through the caller's
  // return sentinel. An unmatched odd instruction remains on normal dispatch.
  while (n + 8 <= limit) {
    auto& q = p.pairs[n / 8];
    uint32_t x = instruction(c, pc + n), y = instruction(c, pc + n + 4);
    auto a = decode(x, q.left), b = decode(y, q.right);
    if (a == Kind::Invalid || b == Kind::Invalid) {
      break;
    }
    p.words[n / 4] = xe::byte_swap(x);
    p.words[n / 4 + 1] = xe::byte_swap(y);
    unsigned route = routes.step(a, q.left);
    route |= routes.step(b, q.right) << 1;
    q.fn = select_pair(a, b, route);
    track(a, q.left, pc + n);
    track(b, q.right, pc + n + 4);
    n += 8;
  }
  if (n < 48 || p.words[0] != xe::byte_swap(w)) {
    return false;
  }
  auto& dst = cache->scalar_regions[index(pc)];
  if (!dst) {
    dst.reset(new ScalarRegion);
  }
  dst->inputs = inputs;
  dst->first_math = first_math;
  dst->pc = pc;
  dst->size = n;
  std::memcpy(dst->words, p.words, n);
  std::memcpy(dst->pairs, p.pairs, (n / 8) * sizeof(Pair));
  dst->pairs[n / 8].fn = stop;
  dst->counted = false;
  if (n + 4 <= limit &&
      instruction(c, pc + n) == (0x42000000u | uint16_t(-int(n)))) {
    dst->words[n / 4] = xe::byte_swap(0x42000000u | uint16_t(-int(n)));
    dst->size += 4;
    dst->counted = true;
  }
  return true;
}
}  // namespace scalar_region
