/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// Follow an observed path through conditional branches and calls. A trace
// never predicts a memory value. Only the control-flow path is speculative.
namespace trace_engine {
using Node = TracePlan::Node;
using Step = TracePlan::Step;
using Gprs = TracePlan::Gprs;
using Fprs = TracePlan::Fprs;
constexpr uint8_t none = TracePlan::none;
constexpr uint64_t resume = 1ull << 32;
constexpr unsigned slot(uint32_t pc) {
  return ((pc >> 2) ^ (pc >> 11) ^ (pc >> 19)) &
         (DispatchCache::kTraceSets - 1);
}
constexpr bool image(uint32_t pc) {
  return pc >= 0x80040000u && pc < 0x90000000u;
}
#include "xenia/cpu/backend/interpreter_trace_vectors.inc"

// Two integer and two FP values stay in argument registers across
// handler tail calls. Slots hold fixed guest registers over the whole path.
// Only the exit publishes them, including on misses partway through a trace.
inline uint64_t leave(Context* c, const Node* p, Gprs g, Fprs f,
                      uint64_t target) {
  const TracePlan& plan = *p->plan;
  if (plan.publish & 1) {
    c->r[plan.gi[0]] = g.a;
  }
  if (plan.publish & 2) {
    c->r[plan.gi[1]] = g.b;
  }
  if (plan.publish & 4) {
    c->f[plan.fi[0]] = f.a;
  }
  if (plan.publish & 8) {
    c->f[plan.fi[1]] = f.b;
  }
  return target;
}
XE_INTERP_TAIL uint64_t stop(Context* c, DispatchCache*, const Node* p,
                             uint32_t, Gprs g, Fprs f, Mapping map) {
  return leave(c, p, g, f, resume | p->pc);
}
inline void rearm(DispatchCache* cache, const TracePlan& t) {
  auto& entry = cache->entries[(t.origin >> 2) & DispatchCache::kEntryMask];
  if ((entry.word >> 26) == 16 || (entry.word >> 26) == 18) {
    entry = {refill, 0};
  }
}
// The matching signature lets a failed guard transfer the complete
// resident state without saving it to a normal call frame.
template <bool changed>
__attribute__((noinline)) XE_INTERP_TAIL uint64_t
guard_exit(Context* c, DispatchCache* cache, const Node* p, uint32_t, Gprs g,
           Fprs f, Mapping) {
  if constexpr (changed) {
    p->trace()->invalid = true;
    rearm(cache, *p->trace());
    auto& entry =
        cache->entries[(p->trace()->head >> 2) & DispatchCache::kEntryMask];
    entry = {refill, 0};
  }
  return leave(c, p, g, f, p->pc);
}

template <unsigned bytes = 0>
__attribute__((noinline)) XE_INTERP_TAIL uint64_t guard(Context* c,
                                                        DispatchCache* cache,
                                                        const Node* p,
                                                        uint32_t ra, Gprs g,
                                                        Fprs f, Mapping map) {
  if ((!(p->pc & 4095) &&
       __atomic_load_n(&c->preempt_requested, __ATOMIC_RELAXED)) ||
      ra - p->pc < p->imm) {
    [[clang::musttail]] return guard_exit<false>(c, cache, p, ra, g, f, map);
  }
  const auto* live = map.low + p->pc;
  const auto* recorded = p->trace()->code + p->word;
  const bool same = bytes ? !std::memcmp(live, recorded, bytes)
                          : matching_code(live, recorded, p->imm);
  if (!same) {
    [[clang::musttail]] return guard_exit<true>(c, cache, p, ra, g, f, map);
  }
  [[clang::musttail]] return p[1].fn(c, cache, p + 1, ra, g, f, map);
}
XE_INTERP_TAIL uint64_t repeat(Context* c, DispatchCache* cache, const Node* p,
                               uint32_t ra, Gprs g, Fprs f, Mapping map) {
  auto* head = p->trace()->steps;
  [[clang::musttail]] return head->fn(c, cache, head, ra, g, f, map);
}

// The route is selected once per operation. Slot zero means a direct
// context operand, one and two refer to the resident values above.
template <unsigned route>
inline uint64_t& gr(Context* c, Gprs& g, uint8_t id) {
  if constexpr (route == 1) {
    return g.a;
  }
  if constexpr (route == 2) {
    return g.b;
  }
  return c->r[id];
}
template <unsigned route>
inline double& fp(Context* c, Fprs& f, uint8_t id) {
  if constexpr (route == 1) {
    return f.a;
  }
  if constexpr (route == 2) {
    return f.b;
  }
  return c->f[id];
}
// Every branch target, loop re-entry or page split starts a new block.
// Within a block a value loaded from RAM as binary32 or rounded to
// binary32 is either in range or nonfinite. The supported arithmetic
// cannot produce a finite answer from an infinity or NaN. Check the
// binary64 answer before retirement, preserving the original two steps
// of rounding and the exact fallback for exceptional data.
constexpr bool normal_math(Op op) {
  return op == Op::fmulsx || op == Op::faddsx || op == Op::fsubsx ||
         op == Op::fmaddsx || op == Op::fmsubsx;
}
struct LocalFacts {
  uint32_t safe = 0;
  bool nearest = false;
  static uint32_t bit(uint8_t id) {
    return id >= 32 && id < 64 ? 1u << (id - 32) : 0;
  }
  void observe(Node& n, Op op) {
    if (normal_math(op)) {
      const auto a = bit(n.x), b = bit(n.y), c = bit(n.z);
      n.imm = (nearest ? 8u : 0u) | ((safe & a) ? 1u : 0u) |
              ((safe & b) ? 2u : 0u) | ((!c || (safe & c)) ? 4u : 0u);
      nearest = true;
      safe |= a | b | c | bit(n.d);
    } else if (op == Op::lfs || op == Op::lfsx || op == Op::lfsu ||
               op == Op::frspx) {
      safe |= bit(n.d);
      // A completed frsp also checked and updated FPSCR.
      if (op == Op::frspx) {
        nearest = true;
      }
    } else if (op != Op::stfs && op != Op::stfsx && op != Op::stfsu &&
               op != Op::stfd && op != Op::stfiwx) {
      // Includes moves, selects, double loads and integer conversions.
      safe &= ~bit(n.d);
    }
  }
};

// Fused packets reuse the exact effects and side exits of each scalar handler.
constexpr uint64_t advance = ~uint64_t(0);
template <Op op, unsigned route, bool complete = false>
__attribute__((always_inline)) inline uint64_t perform(Context* c,
                                                       DispatchCache* cache,
                                                       const Node* p,
                                                       uint32_t ra, Gprs& g,
                                                       Fprs& f, Mapping map) {
  constexpr unsigned X = route % 3, Y = route / 3 % 3, D = route / 9 % 3,
                     Z = route / 27;
  auto gx = [&]() { return gr<X>(c, g, p->x); };
  auto gy = [&]() { return gr<Y>(c, g, p->y); };
  auto fx = [&]() { return fp<X>(c, f, p->x); };
  auto fy = [&]() { return fp<Y>(c, f, p->y); };
  uint64_t& dst = gr<D>(c, g, p->d);
  double& fd = fp<D>(c, f, p->d);
  auto w = p->word;
  auto imm = p->imm;
  const auto* next = p + 1;

  if constexpr (op == Op::bcx || op == Op::bx || op == Op::bclrx ||
                op == Op::bcctrx) {
    unsigned bo = w >> 21 & 31;
    uint32_t target = op == Op::bclrx    ? uint32_t(c->lr) & ~3u
                      : op == Op::bcctrx ? uint32_t(c->ctr) & ~3u
                                         : imm;
    if (w & 1) {
      c->lr = p->pc + 4;
    }
    bool taken = op == Op::bx ||
                 (((bo & 4) || branch_on_count(c, bo)) &&
                  ((bo & 16) || bool(cr(c)[(w >> 16) & 31]) == bool(bo & 8)));
    if (!taken) {
      target = p->pc + 4;
    }
    if (taken && __atomic_load_n(&c->preempt_requested, __ATOMIC_RELAXED)) {
      return leave(c, p, g, f, target);
    }
    if (target != next->pc || target == ra || !image(target)) {
      return leave(c, p, g, f, resume | target);
    }
  } else if constexpr (op == Op::mfspr) {
    dst = (imm == 8 ? c->lr : c->ctr);
  } else if constexpr (op == Op::mtspr) {
    if (imm == 8) {
      c->lr = gx();
    } else {
      c->ctr = gx();
    }
  } else if constexpr (op == Op::addi || op == Op::addis) {
    uint64_t base = (X == 0 && !(w & 0x1f0000u)) ? 0 : gx();
    dst = base + uint64_t(int32_t(imm));
  } else if constexpr (op == Op::addx) {
    dst = gx() + gy();
  } else if constexpr (op == Op::subfx) {
    dst = gy() - gx();
  } else if constexpr (op == Op::mulli) {
    dst = gx() * uint64_t(int32_t(imm));
  } else if constexpr (op == Op::mulhwx) {
    dst = (int64_t(int32_t(gx())) * int32_t(gy())) >> 32;
  } else if constexpr (op == Op::mulhwux) {
    dst = uint64_t(uint32_t(gx())) * uint32_t(gy()) >> 32;
  } else if constexpr (op == Op::mullwx) {
    dst = int64_t(int32_t(gx())) * int32_t(gy());
  } else if constexpr (op == Op::orx) {
    dst = gx() | gy();
    if (w & 1) {
      compare(c, 0, int32_t(dst), 0);
    }
  } else if constexpr (op == Op::xorx) {
    dst = gx() ^ gy();
  } else if constexpr (op == Op::andx) {
    dst = gx() & gy();
  } else if constexpr (op == Op::andcx) {
    dst = gx() & ~gy();
  } else if constexpr (op == Op::norx) {
    dst = ~(gx() | gy());
  } else if constexpr (op == Op::rldiclx || op == Op::rldicrx) {
    auto value = std::rotl(gx(), int(((w >> 11) & 31) | ((w & 2) << 4)));
    dst = value & (op == Op::rldiclx ? ~0ull >> imm : ~0ull << (63 - imm));
  } else if constexpr (op == Op::mulldx) {
    dst = gx() * gy();
  } else if constexpr (op == Op::divwx) {
    dst = uint32_t(gy()) ? uint32_t(int64_t(int32_t(gx())) / int32_t(gy())) : 0;
  } else if constexpr (op == Op::divwux) {
    dst = uint32_t(gy()) ? uint32_t(gx()) / uint32_t(gy()) : 0;
  } else if constexpr (op == Op::twi) {
    if (!cvars::ignore_trap_instructions) {
      return leave(c, p, g, f, p->pc);
    }
  } else if constexpr (op == Op::negx) {
    dst = 0 - gx();
  } else if constexpr (op == Op::ori || op == Op::oris) {
    dst = gx() | imm;
  } else if constexpr (op == Op::xori) {
    dst = gx() ^ imm;
  } else if constexpr (op == Op::andix) {
    dst = gx() & imm;
    compare(c, 0, int32_t(dst), 0);
  } else if constexpr (op == Op::extshx) {
    dst = int16_t(gx());
  } else if constexpr (op == Op::extsbx) {
    dst = int8_t(gx());
  } else if constexpr (op == Op::extswx) {
    dst = int32_t(gx());
  } else if constexpr (op == Op::slwx) {
    dst = gy() & 32 ? 0 : uint32_t(gx()) << (gy() & 31);
  } else if constexpr (op == Op::srwx) {
    dst = gy() & 32 ? 0 : uint32_t(gx()) >> (gy() & 31);
  } else if constexpr (op == Op::srawix) {
    int32_t v = int32_t(gx());
    c->xer_ca = v < 0 && bool(uint32_t(v) & ((1u << imm) - 1));
    dst = v >> imm;
  } else if constexpr (op == Op::rlwinmx) {
    dst = std::rotl(uint32_t(gx()), int((w >> 11) & 31)) & imm;
    if (w & 1) {
      compare(c, 0, int32_t(dst), 0);
    }
  } else if constexpr (op == Op::addic || op == Op::addicx) {
    auto a = gx();
    dst = a + uint64_t(int32_t(imm));
    c->xer_ca = uint32_t(dst) < uint32_t(a);
    if constexpr (op == Op::addicx) {
      compare(c, 0, int32_t(dst), 0);
    }
  } else if constexpr (op == Op::cmp || op == Op::cmpi || op == Op::cmpl ||
                       op == Op::cmpli) {
    auto a = gx();
    uint64_t b = op == Op::cmpi    ? uint64_t(int32_t(imm))
                 : op == Op::cmpli ? uint64_t(imm)
                                   : gy();
    uint32_t field = (w >> 21) & 28;
    if constexpr (op == Op::cmp || op == Op::cmpi) {
      if (w & 0x200000) {
        compare(c, field, int64_t(a), int64_t(b));
      } else {
        compare(c, field, int32_t(a), int32_t(b));
      }
    } else {
      if (w & 0x200000) {
        compare(c, field, a, b);
      } else {
        compare(c, field, uint32_t(a), uint32_t(b));
      }
    }
  } else if constexpr (op == Op::lwzux || op == Op::lwzu || op == Op::stwu ||
                       op == Op::lfsu || op == Op::stfsu || op == Op::lbzu) {
    uint64_t sum = gx() + (op == Op::lwzux ? gy() : uint64_t(int32_t(imm)));
    uint32_t ea = uint32_t(sum);
    constexpr bool store = op == Op::stwu || op == Op::stfsu;
    if (may_be_mmio(ea) || (store && ea >= 0x80000000u && ea < 0x90000000u)) {
      return leave(c, p, g, f, p->pc);
    }
    auto* data = map.translate(c, ea);
    if constexpr (op == Op::lwzux || op == Op::lwzu) {
      dst = load_ram<uint32_t>(data);
    } else if constexpr (op == Op::lbzu) {
      dst = load_ram<uint8_t>(data);
    } else if constexpr (op == Op::lfsu) {
      fd = std::bit_cast<float>(load_ram<uint32_t>(data));
    } else if constexpr (op == Op::stwu) {
      store_ram(data, uint32_t(dst));
    } else {
      store_ram(data, std::bit_cast<uint32_t>(float(fd)));
    }
    gr<X>(c, g, p->x) = sum;
  } else if constexpr (op == Op::stbx || op == Op::sthx || op == Op::stfiwx) {
    uint32_t addr =
        uint32_t((X == 0 && !(w & 0x1f0000u)) ? 0 : gx()) + uint32_t(gy());
    if (may_be_mmio(addr) || (addr >= 0x80000000u && addr < 0x90000000u)) {
      return leave(c, p, g, f, p->pc);
    }
    auto* data = map.translate(c, addr);
    if constexpr (op == Op::stbx) {
      store_ram(data, uint8_t(dst));
    } else if constexpr (op == Op::sthx) {
      store_ram(data, uint16_t(dst));
    } else {
      store_ram(data, uint32_t(std::bit_cast<uint64_t>(fd)));
    }
  } else if constexpr (op == Op::fcfidx || op == Op::fctiwzx ||
                       op == Op::fctidzx) {
    double in = fx();
    if constexpr (op == Op::fcfidx) {
      if (c->fpscr.value & 3) {
        return leave(c, p, g, f, p->pc);
      }
      fd = double(std::bit_cast<int64_t>(in));
    } else {
      constexpr double bound = op == Op::fctidzx ? 0x1p63 : 0x1p31;
      if (!(in >= -bound && in < bound)) {
        return leave(c, p, g, f, p->pc);
      }
      fd = std::bit_cast<double>(int64_t(in));
    }
    c->fpscr.value &= 0x0fffffff;
    c->fpscr_summary = 0;
  } else if constexpr (op == Op::lwz || op == Op::lwzx || op == Op::lbz ||
                       op == Op::lbzx || op == Op::lhz || op == Op::lhzx ||
                       op == Op::lha || op == Op::lhax || op == Op::ld ||
                       op == Op::lfs || op == Op::lfsx || op == Op::lfd ||
                       op == Op::stw || op == Op::stwx || op == Op::stb ||
                       op == Op::sth || op == Op::std || op == Op::stfs ||
                       op == Op::stfsx || op == Op::stfd) {
    constexpr bool indexed =
        op == Op::lwzx || op == Op::lbzx || op == Op::lhzx || op == Op::lhax ||
        op == Op::lfsx || op == Op::stwx || op == Op::stfsx;
    constexpr bool store = op == Op::stw || op == Op::stwx || op == Op::stb ||
                           op == Op::sth || op == Op::std || op == Op::stfs ||
                           op == Op::stfsx || op == Op::stfd;
    uint32_t addr = uint32_t((X == 0 && !(w & 0x1f0000u)) ? 0 : gx()) +
                    uint32_t(indexed ? gy() : imm);
    if (may_be_mmio(addr) ||
        (store && addr >= 0x80000000u && addr < 0x90000000u)) {
      return leave(c, p, g, f, p->pc);
    }
    auto* ptr = map.translate(c, addr);
    if constexpr (op == Op::lwz || op == Op::lwzx) {
      dst = load_ram<uint32_t>(ptr);
    }
    if constexpr (op == Op::ld) {
      dst = load_ram<uint64_t>(ptr);
    }
    if constexpr (op == Op::lbz || op == Op::lbzx) {
      dst = load_ram<uint8_t>(ptr);
    }
    if constexpr (op == Op::lhz || op == Op::lhzx) {
      dst = load_ram<uint16_t>(ptr);
    }
    if constexpr (op == Op::lha || op == Op::lhax) {
      dst = int16_t(load_ram<uint16_t>(ptr));
    }
    if constexpr (op == Op::lfs || op == Op::lfsx) {
      fd = std::bit_cast<float>(load_ram<uint32_t>(ptr));
    }
    if constexpr (op == Op::lfd) {
      fd = std::bit_cast<double>(load_ram<uint64_t>(ptr));
    }
    if constexpr (op == Op::stw || op == Op::stwx) {
      store_ram(ptr, uint32_t(dst));
    }
    if constexpr (op == Op::std) {
      store_ram(ptr, uint64_t(dst));
    }
    if constexpr (op == Op::stb) {
      store_ram(ptr, uint8_t(dst));
    }
    if constexpr (op == Op::sth) {
      store_ram(ptr, uint16_t(dst));
    }
    if constexpr (op == Op::stfs || op == Op::stfsx) {
      store_ram(ptr, std::bit_cast<uint32_t>(float(fd)));
    }
    if constexpr (op == Op::stfd) {
      store_ram(ptr, std::bit_cast<uint64_t>(fd));
    }
  } else if constexpr (op == Op::fmrx) {
    fd = fx();
  } else if constexpr (op == Op::fnegx) {
    fd = -fx();
  } else if constexpr (op == Op::fabsx) {
    fd = std::fabs(fx());
  } else if constexpr (op == Op::fcmpu || op == Op::fcmpo) {
    auto l = fx(), m = fy();
    uint32_t cc = (l < m) | ((l > m) << 8) | ((l == m) << 16) |
                  (std::isunordered(l, m) << 24);
    std::memcpy(cr(c) + ((w >> 21) & 28), &cc, 4);
  } else if constexpr (op == Op::fmulsx || op == Op::faddsx ||
                       op == Op::fsubsx || op == Op::fmaddsx ||
                       op == Op::fmsubsx || op == Op::frspx ||
                       op == Op::fselx) {
    double x = fx(), y = op == Op::frspx ? 0 : fy(),
           z = (op == Op::fmaddsx || op == Op::fmsubsx || op == Op::fselx)
                   ? fp<Z>(c, f, p->z)
                   : 0;
    if constexpr (op == Op::fselx) {
      fd = x >= 0 ? z : y;
    } else {
      const unsigned proof = complete ? 15u : op == Op::frspx ? 0u : imm;
      if (!(proof & 8) && (c->fpscr.value & 3)) {
        return leave(c, p, g, f, p->pc);
      }
      if constexpr (op != Op::frspx) {
        if ((!(proof & 1) && special_single(x)) ||
            (!(proof & 2) && special_single(y)) ||
            (!(proof & 4) && special_single(z))) {
          return leave(c, p, g, f, p->pc);
        }
      }
      double result = op == Op::fmulsx   ? x * y
                      : op == Op::faddsx ? x + y
                      : op == Op::fsubsx ? x - y
                      : op == Op::frspx
                          ? float(x)
                          : std::fma(x, z, op == Op::fmsubsx ? -y : y);
      if (op == Op::frspx ? std::isnan(result) : !std::isfinite(result)) {
        return leave(c, p, g, f, p->pc);
      }
      fd = double(float(result));
      if (!(proof & 8)) {
        c->fpscr.value &= 0x0fffffff;
        c->fpscr_summary = 0;
      }
    }
  } else if constexpr (op == Op::dcbt || op == Op::dcbtst || op == Op::dcbf) {
  } else {
    if (!vector_step<op>(c, map, imm, vector_memory<op> ? gx() : 0,
                         vector_memory<op> ? gy() : 0)) {
      return leave(c, p, g, f, p->pc);
    }
  }
  return advance;
}
template <Op op, unsigned route, bool fused = false>
__attribute__((noinline)) XE_INTERP_TAIL uint64_t step(Context* c,
                                                       DispatchCache* cache,
                                                       const Node* p,
                                                       uint32_t ra, Gprs g,
                                                       Fprs f, Mapping map) {
  auto next = p + 1;
  auto handler = next->fn;
  if constexpr (op == Op::bcx) {
    unsigned w = p->word, bo = (w >> 21) & 31;
    if (w & 1) {
      c->lr = p->pc + 4;
    }
    bool take = ((bo & 4) || branch_on_count(c, bo)) &&
                ((bo & 16) || bool(cr(c)[(w >> 16) & 31]) == bool(bo & 8));
    uint32_t target = take ? p->imm : p->pc + 4;
    if (take && __atomic_load_n(&c->preempt_requested, __ATOMIC_RELAXED)) {
      return leave(c, p, g, f, target);
    }
    if (target != next->pc && p->z == 1) {
      next = p->trace()->steps + unsigned(p->x) + (unsigned(p->y) << 8);
      handler = next->fn;
    }
    if (target != next->pc || target == ra || !image(target)) {
      return leave(c, p, g, f, resume | target);
    }
    [[clang::musttail]] return handler(c, cache, next, ra, g, f, map);
  }
  uint64_t result = perform<op, route>(c, cache, p, ra, g, f, map);
  if (result != advance) {
    return result;
  }
  if constexpr (fused) {
    const auto& br = *next++;
    bool taken =
        bool(cr(c)[(br.word >> 16) & 31]) == bool(br.word & 0x01000000);
    uint32_t target = taken ? br.imm : br.pc + 4;
    if (taken && __atomic_load_n(&c->preempt_requested, __ATOMIC_RELAXED)) {
      return leave(c, p, g, f, target);
    }
    if (target != next->pc && br.z == 1) {
      next = p->trace()->steps + unsigned(br.x) + (unsigned(br.y) << 8);
    }
    if (target != next->pc || target == ra || !image(target)) {
      return leave(c, p, g, f, resume | target);
    }
    handler = next->fn;
  }
  [[clang::musttail]] return handler(c, cache, next, ra, g, f, map);
}

template <Op op, unsigned route>
__attribute__((noinline)) XE_INTERP_TAIL uint64_t
typed_step(Context* c, DispatchCache* cache, const Node* p, uint32_t ra, Gprs g,
           Fprs f, Mapping map) {
  const auto* next = p + 1;
  auto handler = next->fn;
  auto result = perform<op, route, true>(c, cache, p, ra, g, f, map);
  if (result != advance) {
    return result;
  }
  [[clang::musttail]] return handler(c, cache, next, ra, g, f, map);
}
template <Op op, size_t... I>
constexpr auto typed_set(std::index_sequence<I...>) {
  return std::array<Step, sizeof...(I)>{typed_step<op, I>...};
}
template <Op op>
Step typed_choice(unsigned route) {
  constexpr unsigned count = op == Op::fmaddsx || op == Op::fmsubsx ? 81 : 27;
  static constexpr auto table =
      typed_set<op>(std::make_index_sequence<count>());
  return table[route];
}
template <Op op, unsigned mask, bool fused, size_t... I>
constexpr auto handlers(std::index_sequence<I...>) {
  // Suppress unused dimensions before instantiating a handler.
  return std::array<Step, sizeof...(I)>{
      step<op,
           ((mask & 1) ? I % 3 : 0) + ((mask & 2) ? I / 3 % 3 * 3 : 0) +
               ((mask & 4) ? I / 9 % 3 * 9 : 0) +
               ((mask & 8) ? I / 27 * 27 : 0),
           fused>...};
}
template <Op op, unsigned mask, bool fused = false>
const Step* select() {
  constexpr unsigned count = mask & 8   ? 81
                             : mask & 4 ? 27
                             : mask & 2 ? 9
                             : mask     ? 3
                                        : 1;
  static constexpr auto choices =
      handlers<op, mask, fused>(std::make_index_sequence<count>{});
  return choices.data();
}
const Step* decode(Node& p, bool& branch) {
  uint32_t w = p.word;
  auto op = ppc::LookupOpcode(w);
  uint8_t a = (w >> 16) & 31, b = (w >> 11) & 31, d = (w >> 21) & 31,
          z = (w >> 6) & 31;
  uint8_t base = a ? a : none;
  p.x = p.y = p.d = p.z = none;
  p.imm = uint32_t(int16_t(w));
  // Only live instructions are decoded. The fast decoder rejects unhandled
  // overflow, record, delay, and update forms before any effects occur.
  auto accept = [&]<Op code>() -> const Step* {
    p.imm = vector_fields<code>(w);
    if constexpr (vector_memory<code>) {
      p.x = base;
      p.y = b;
      return select<code, 3>();
    } else {
      return select<code, 0>();
    }
  };
  const Step* vector = nullptr;
  auto visitor = [&]<Op code>() {
    vector = accept.template operator()<code>();
  };
  if ((w >> 26) == 4 || (w >> 26) == 5 || (w >> 26) == 6 || (w >> 26) == 31) {
    if (decode_vector(op, w, visitor)) {
      return vector;
    }
  }
  if (op != Op::lwzux && decode_handler(w, 0) == slow) {
    return nullptr;
  }
  switch (op) {
    case Op::divwx:
      p.x = a;
      p.y = b;
      p.d = d;
      return select<Op::divwx, 7>();
    case Op::divwux:
      p.x = a;
      p.y = b;
      p.d = d;
      return select<Op::divwux, 7>();
    case Op::mulldx:
      p.x = a;
      p.y = b;
      p.d = d;
      return select<Op::mulldx, 7>();
    case Op::twi:
      return select<Op::twi, 0>();
    case Op::stbx:
      p.x = base;
      p.y = b;
      p.d = d;
      return select<Op::stbx, 7>();
    case Op::sthx:
      p.x = base;
      p.y = b;
      p.d = d;
      return select<Op::sthx, 7>();
    case Op::stfiwx:
      p.x = base;
      p.y = b;
      p.d = d + 32;
      return select<Op::stfiwx, 7>();
    case Op::lwzu:
      if (!a) {
        return nullptr;
      }
      p.x = a;
      p.d = d;
      return select<Op::lwzu, 5>();
    case Op::lbzu:
      if (!a) {
        return nullptr;
      }
      p.x = a;
      p.d = d;
      return select<Op::lbzu, 5>();
    case Op::stwu:
      if (!a) {
        return nullptr;
      }
      p.x = a;
      p.d = d;
      return select<Op::stwu, 5>();
    case Op::lfsu:
      if (!a) {
        return nullptr;
      }
      p.x = a;
      p.d = d + 32;
      return select<Op::lfsu, 5>();
    case Op::stfsu:
      if (!a) {
        return nullptr;
      }
      p.x = a;
      p.d = d + 32;
      return select<Op::stfsu, 5>();
    case Op::lwzux:
      if (!a || (w & 1)) {
        return nullptr;
      }
      p.x = a;
      p.y = b;
      p.d = d;
      return select<Op::lwzux, 7>();
    case Op::fcfidx:
      p.x = b + 32;
      p.d = d + 32;
      return select<Op::fcfidx, 5>();
    case Op::fctiwzx:
      p.x = b + 32;
      p.d = d + 32;
      return select<Op::fctiwzx, 5>();
    case Op::fctidzx:
      p.x = b + 32;
      p.d = d + 32;
      return select<Op::fctidzx, 5>();
    case Op::rldiclx:
      p.x = d;
      p.d = a;
      p.imm = ((w >> 6) & 31) | (w & 32);
      return select<Op::rldiclx, 5>();
    case Op::rldicrx:
      p.x = d;
      p.d = a;
      p.imm = ((w >> 6) & 31) | (w & 32);
      return select<Op::rldicrx, 5>();
    case Op::bx:
      branch = true;
      p.imm = ((w & 2) ? 0 : p.pc) + uint32_t(int32_t(w << 6) >> 6 & ~3);
      return select<Op::bx, 0>();
    case Op::bcx:
      branch = true;
      p.imm = ((w & 2) ? 0 : p.pc) + uint32_t(int16_t(w) & ~3);
      return select<Op::bcx, 0>();
    case Op::bclrx:
      branch = true;
      return select<Op::bclrx, 0>();
    case Op::bcctrx:
      branch = true;
      return select<Op::bcctrx, 0>();
    case Op::mfspr:
      p.imm = a;
      p.d = d;
      return select<Op::mfspr, 4>();
    case Op::mtspr:
      p.imm = a;
      p.x = d;
      return select<Op::mtspr, 1>();
    case Op::addi:
      p.x = base;
      p.d = d;
      return select<Op::addi, 5>();
    case Op::addis:
      p.imm = w << 16;
      p.x = base;
      p.d = d;
      return select<Op::addis, 5>();
    case Op::addx:
      p.x = a;
      p.y = b;
      p.d = d;
      return select<Op::addx, 7>();
    case Op::subfx:
      p.x = a;
      p.y = b;
      p.d = d;
      return select<Op::subfx, 7>();
    case Op::mulhwx:
      p.x = a;
      p.y = b;
      p.d = d;
      return select<Op::mulhwx, 7>();
    case Op::mulhwux:
      p.x = a;
      p.y = b;
      p.d = d;
      return select<Op::mulhwux, 7>();
    case Op::mullwx:
      p.x = a;
      p.y = b;
      p.d = d;
      return select<Op::mullwx, 7>();
    case Op::orx:
      p.x = d;
      p.y = b;
      p.d = a;
      return select<Op::orx, 7>();
    case Op::xorx:
      p.x = d;
      p.y = b;
      p.d = a;
      return select<Op::xorx, 7>();
    case Op::andx:
      p.x = d;
      p.y = b;
      p.d = a;
      return select<Op::andx, 7>();
    case Op::andcx:
      p.x = d;
      p.y = b;
      p.d = a;
      return select<Op::andcx, 7>();
    case Op::norx:
      p.x = d;
      p.y = b;
      p.d = a;
      return select<Op::norx, 7>();
    case Op::slwx:
      p.x = d;
      p.y = b;
      p.d = a;
      return select<Op::slwx, 7>();
    case Op::srwx:
      p.x = d;
      p.y = b;
      p.d = a;
      return select<Op::srwx, 7>();
    case Op::extshx:
      p.x = d;
      p.d = a;
      return select<Op::extshx, 5>();
    case Op::extsbx:
      p.x = d;
      p.d = a;
      return select<Op::extsbx, 5>();
    case Op::extswx:
      p.x = d;
      p.d = a;
      return select<Op::extswx, 5>();
    case Op::srawix:
      p.imm = b;
      p.x = d;
      p.d = a;
      return select<Op::srawix, 5>();
    case Op::ori:
      p.imm = uint16_t(w);
      p.x = d;
      p.d = a;
      return select<Op::ori, 5>();
    case Op::xori:
      p.imm = uint16_t(w);
      p.x = d;
      p.d = a;
      return select<Op::xori, 5>();
    case Op::andix:
      p.imm = uint16_t(w);
      p.x = d;
      p.d = a;
      return select<Op::andix, 5>();
    case Op::oris:
      p.imm = w << 16;
      p.x = d;
      p.d = a;
      return select<Op::oris, 5>();
    case Op::rlwinmx:
      if (z > ((w >> 1) & 31)) {
        return nullptr;
      }
      p.imm = (0xffffffffu >> z) & (0xffffffffu << (31 - ((w >> 1) & 31)));
      p.x = d;
      p.d = a;
      return select<Op::rlwinmx, 5>();
    case Op::mulli:
      p.x = a;
      p.d = d;
      return select<Op::mulli, 5>();
    case Op::addic:
      p.x = a;
      p.d = d;
      return select<Op::addic, 5>();
    case Op::addicx:
      p.x = a;
      p.d = d;
      return select<Op::addicx, 5>();
    case Op::negx:
      p.x = a;
      p.d = d;
      return select<Op::negx, 5>();
    case Op::cmp:
      p.x = a;
      p.y = b;
      return select<Op::cmp, 3>();
    case Op::cmpl:
      p.x = a;
      p.y = b;
      return select<Op::cmpl, 3>();
    case Op::cmpi:
      p.x = a;
      return select<Op::cmpi, 1>();
    case Op::cmpli:
      p.imm = uint16_t(w);
      p.x = a;
      return select<Op::cmpli, 1>();
    case Op::lwz:
      p.x = base;
      p.d = d;
      return select<Op::lwz, 5>();
    case Op::lbz:
      p.x = base;
      p.d = d;
      return select<Op::lbz, 5>();
    case Op::lhz:
      p.x = base;
      p.d = d;
      return select<Op::lhz, 5>();
    case Op::lha:
      p.x = base;
      p.d = d;
      return select<Op::lha, 5>();
    case Op::ld:
      p.x = base;
      p.d = d;
      return select<Op::ld, 5>();
    case Op::stw:
      p.x = base;
      p.d = d;
      return select<Op::stw, 5>();
    case Op::stb:
      p.x = base;
      p.d = d;
      return select<Op::stb, 5>();
    case Op::sth:
      p.x = base;
      p.d = d;
      return select<Op::sth, 5>();
    case Op::std:
      p.x = base;
      p.d = d;
      return select<Op::std, 5>();
    case Op::lwzx:
      p.x = base;
      p.y = b;
      p.d = d;
      return select<Op::lwzx, 7>();
    case Op::lbzx:
      p.x = base;
      p.y = b;
      p.d = d;
      return select<Op::lbzx, 7>();
    case Op::lhzx:
      p.x = base;
      p.y = b;
      p.d = d;
      return select<Op::lhzx, 7>();
    case Op::lhax:
      p.x = base;
      p.y = b;
      p.d = d;
      return select<Op::lhax, 7>();
    case Op::stwx:
      p.x = base;
      p.y = b;
      p.d = d;
      return select<Op::stwx, 7>();
    case Op::lfs:
      p.x = base;
      p.d = d + 32;
      return select<Op::lfs, 5>();
    case Op::lfd:
      p.x = base;
      p.d = d + 32;
      return select<Op::lfd, 5>();
    case Op::stfs:
      p.x = base;
      p.d = d + 32;
      return select<Op::stfs, 5>();
    case Op::stfd:
      p.x = base;
      p.d = d + 32;
      return select<Op::stfd, 5>();
    case Op::lfsx:
      p.x = base;
      p.y = b;
      p.d = d + 32;
      return select<Op::lfsx, 7>();
    case Op::stfsx:
      p.x = base;
      p.y = b;
      p.d = d + 32;
      return select<Op::stfsx, 7>();
    case Op::faddsx:
      p.x = a + 32;
      p.y = b + 32;
      p.d = d + 32;
      return select<Op::faddsx, 7>();
    case Op::fsubsx:
      p.x = a + 32;
      p.y = b + 32;
      p.d = d + 32;
      return select<Op::fsubsx, 7>();
    case Op::fmulsx:
      p.x = a + 32;
      p.y = z + 32;
      p.d = d + 32;
      return select<Op::fmulsx, 7>();
    case Op::fmaddsx:
      p.x = a + 32;
      p.y = b + 32;
      p.d = d + 32;
      p.z = z + 32;
      return select<Op::fmaddsx, 15>();
    case Op::fmsubsx:
      p.x = a + 32;
      p.y = b + 32;
      p.d = d + 32;
      p.z = z + 32;
      return select<Op::fmsubsx, 15>();
    case Op::fselx:
      p.x = a + 32;
      p.y = b + 32;
      p.d = d + 32;
      p.z = z + 32;
      return select<Op::fselx, 15>();
    case Op::frspx:
      p.x = b + 32;
      p.d = d + 32;
      return select<Op::frspx, 5>();
    case Op::fmrx:
      p.x = b + 32;
      p.d = d + 32;
      return select<Op::fmrx, 5>();
    case Op::fnegx:
      p.x = b + 32;
      p.d = d + 32;
      return select<Op::fnegx, 5>();
    case Op::fabsx:
      p.x = b + 32;
      p.d = d + 32;
      return select<Op::fabsx, 5>();
    case Op::fcmpo:
      p.x = a + 32;
      p.y = b + 32;
      return select<Op::fcmpo, 3>();
    case Op::fcmpu:
      p.x = a + 32;
      p.y = b + 32;
      return select<Op::fcmpu, 3>();
    case Op::dcbt:
      return select<Op::dcbt, 0>();
    case Op::dcbtst:
      return select<Op::dcbtst, 0>();
    case Op::dcbf:
      return select<Op::dcbf, 0>();
    default:
      return nullptr;
  }
}

// Strip the register-file tag after selection. Every handler now has
// constant knowledge of which file and slot each operand uses.
inline void normalize(Node& n) {
  n.x &= 31;
  n.y &= 31;
  n.d &= 31;
  n.z &= 31;
}
#include "xenia/cpu/backend/interpreter_trace_packs.inc"
struct Allocation {
  uint16_t use[64]{};
  void note(const Node& n) {
    for (uint8_t i : {n.x, n.y, n.d, n.z}) {
      if (i != none) {
        ++use[i];
      }
    }
  }
  void choose(uint8_t* slot, unsigned base) const {
    unsigned best = 1, second = 1;
    for (uint8_t i = 0; i < 32; ++i) {
      auto score = use[base + i];
      if (score > best) {
        second = best;
        slot[1] = slot[0];
        best = score;
        slot[0] = i;
      } else if (score > second) {
        second = score;
        slot[1] = i;
      }
    }
  }
  static unsigned route(const TraceSlots& t, uint8_t reg) {
    if (reg == none) {
      return 0;
    }
    auto* ids = reg < 32 ? t.gi : t.fi;
    return ids[0] == (reg & 31) ? 1 : ids[1] == (reg & 31) ? 2 : 0;
  }
  void apply(TracePlan& t, const Step** tables, unsigned n) const {
    uint16_t ids[TracePlan::limit + TracePlan::branches + 2]{};
    choose(t.gi, 0);
    choose(t.fi, 32);
    for (unsigned i = 0; i < n; ++i) {
      if (tables[i]) {
        auto& v = t.steps[i];
        if (v.d != none) {
          unsigned target = route(t, v.d);
          if (target) {
            t.publish |= 1u << ((v.d >= 32 ? 2 : 0) + target - 1);
          }
        }
        if (tables[i] == select<Op::lwzux, 7>() ||
            tables[i] == select<Op::lwzu, 5>() ||
            tables[i] == select<Op::stwu, 5>() ||
            tables[i] == select<Op::lfsu, 5>() ||
            tables[i] == select<Op::stfsu, 5>() ||
            tables[i] == select<Op::lbzu, 5>()) {
          auto target = route(t, v.x);
          if (target) {
            t.publish |= 1u << (target - 1);
          }
        }
      }
    }
    LocalFacts facts;
    for (unsigned i = 0; i < n; i++) {
      if (tables[i]) {
        auto& h = t.steps[i];
        facts.observe(h, ppc::LookupOpcode(h.word));
        unsigned tag = route(t, h.x) + 3 * route(t, h.y) + 9 * route(t, h.d) +
                       27 * route(t, h.z);
        if (i + 1 < n && tables[i + 1] == select<Op::bcx, 0>() &&
            (t.steps[i + 1].word & 0xfe800003u) == 0x40800000u) {
          if (tables[i] == select<Op::cmpi, 1>()) {
            tables[i] = select<Op::cmpi, 1, true>();
          }
          if (tables[i] == select<Op::cmpli, 1>()) {
            tables[i] = select<Op::cmpli, 1, true>();
          }
          if (tables[i] == select<Op::cmp, 3>()) {
            tables[i] = select<Op::cmp, 3, true>();
          }
          if (tables[i] == select<Op::cmpl, 3>()) {
            tables[i] = select<Op::cmpl, 3, true>();
          }
          if (tables[i] == select<Op::fcmpu, 3>()) {
            tables[i] = select<Op::fcmpu, 3, true>();
          }
        }
        ids[i] = token(ppc::LookupOpcode(h.word), tag);
        h.fn = tables[i][tag];
        if (h.imm == 15) {
          switch (ppc::LookupOpcode(h.word)) {
            case Op::fmulsx:
              h.fn = typed_choice<Op::fmulsx>(tag);
              break;
            case Op::faddsx:
              h.fn = typed_choice<Op::faddsx>(tag);
              break;
            case Op::fsubsx:
              h.fn = typed_choice<Op::fsubsx>(tag);
              break;
            case Op::fmaddsx:
              h.fn = typed_choice<Op::fmaddsx>(tag);
              break;
            case Op::fmsubsx:
              h.fn = typed_choice<Op::fmsubsx>(tag);
              break;
            default:
              break;
          }
        }
        normalize(h);
      } else {
        facts = {};
        switch (t.steps[i].imm) {
          case 4:
            t.steps[i].fn = guard<4>;
            break;
          case 8:
            t.steps[i].fn = guard<8>;
            break;
          case 12:
            t.steps[i].fn = guard<12>;
            break;
          case 16:
            t.steps[i].fn = guard<16>;
            break;
          case 20:
            t.steps[i].fn = guard<20>;
            break;
          case 24:
            t.steps[i].fn = guard<24>;
            break;
          case 28:
            t.steps[i].fn = guard<28>;
            break;
          case 32:
            t.steps[i].fn = guard<32>;
            break;
        }
      }
    }
    for (unsigned i = 0; i + 1 < n; i++) {
      if (tables[i] != select<Op::bcx, 0>()) {
        continue;
      }
      auto& br = t.steps[i];
      const uint32_t alt = t.steps[i + 1].pc == br.imm ? br.pc + 4 : br.imm;
      for (unsigned j = 0; j < n; j++) {
        if (tables[j] || t.steps[j].pc != alt) {
          continue;
        }
        br.x = uint8_t(j);
        br.y = uint8_t(j >> 8);
        br.z = 1;
        break;
      }
    }
    optimize(t, ids, n);
  }
};
XE_INTERP_TAIL uint32_t run(Context*, DispatchCache*, uint32_t, uint32_t,
                            uint32_t, Mapping);
XE_INTERP_TAIL uint32_t continue_at(Context* c, DispatchCache* cache,
                                    uint32_t pc, uint32_t, uint32_t ra,
                                    Mapping bias) {
  if (pc == ra || !image(pc) || !(pc & 4095)) {
    return pc;
  }
  uint32_t w = bias.instruction(pc);
  auto fn = dispatch(cache, pc, w);
  [[clang::musttail]] return fn(c, cache, pc, w, ra, bias);
}
XE_INTERP_TAIL uint32_t run(Context* c, DispatchCache* cache, uint32_t pc,
                            uint32_t w, uint32_t ra, Mapping bias) {
  unsigned owner =
      cache->entries[(pc >> 2) & DispatchCache::kEntryMask].visits &
      DispatchCache::kTraceMask;
  const TracePlan* t = cache->traces[owner].get();
  if (!t || t->head != pc || t->invalid) {
    [[clang::musttail]] return unchain(c, cache, pc, w, ra, bias);
  }
  Gprs g{c->r[t->gi[0] & 31], c->r[t->gi[1] & 31]};
  Fprs f{c->f[t->fi[0] & 31], c->f[t->fi[1] & 31]};
  uint64_t result = t->steps[0].fn(c, cache, t->steps, ra, g, f, bias);
  if (!(result & resume)) {
    return uint32_t(result);
  }
  [[clang::musttail]] return continue_at(c, cache, uint32_t(result), 0, ra,
                                         bias);
}

// Record by executing each instruction once with uncached operands. The
// observed target, including a call or indirect return, becomes a guard.
// A failed instruction is left untouched for the reference decoder.
__attribute__((noinline)) uint64_t record(Context* c, DispatchCache* cache,
                                          uint32_t head, uint32_t ra,
                                          uint32_t origin) {
  auto plan = std::unique_ptr<TracePlan>(new TracePlan);
#if XE_PLATFORM_APPLE
  if (auto* sample = activity::Recording()) {
    ++sample->traces;
  }
#endif
  auto& t = *plan;
  t.gi[0] = t.gi[1] = t.fi[0] = t.fi[1] = none;
  t.head = head;
  t.count = 0;
  t.origin = origin;
  t.publish = 0;
  const Step* tables[TracePlan::limit + TracePlan::branches + 2]{};
  Allocation allocation;
  uint32_t pc = head;
  unsigned n = 0, blocks = 0, lines = 0;
  bool leader = true;
  Node* check = nullptr;
  uint64_t result = resume | pc;
  while (t.count < TracePlan::limit && image(pc) && pc != ra) {
    if (leader && blocks == TracePlan::branches) {
      break;
    }
    if (t.count && !(pc & 4095)) {
      if (__atomic_load_n(&c->preempt_requested, __ATOMIC_RELAXED)) {
        result = pc;
        break;
      }
      if (blocks == TracePlan::branches) {
        break;
      }
      leader = true;
    }
    uint32_t w = instruction(c, pc);
    // A precompiled whole loop or copy is cheaper than tracing its body.
    // End this trace before the first instruction the other handler owns.
    const auto& live = cache->entries[(pc >> 2) & DispatchCache::kEntryMask];
    if (live.word == w) {
      auto h = live.fn;
      if (h == whole_loop::execute || h == transfer_run ||
          h == vector_loop<1> || h == vector_loop<2> || h == vector_loop<3> ||
          h == vector_loop<4> || h == whole_stream::copy<uint32_t, 12> ||
          h == whole_stream::copy<uint32_t, 20> ||
          h == whole_stream::copy<uint64_t, 12> ||
          h == whole_stream::copy<uint64_t, 20>) {
        break;
      }
    }
    if ((w & 0xfc0007f3u) == 0x100000c3u || (w & 0xfc0007f3u) == 0x100001c3u ||
        (w & 0xfc0007f3u) == 0x10000503u) {
      // Even if the transfer builder has not yet installed its handler,
      // leave an unrolled copy intact. Resume before the current word.
      if (++lines == 4) {
#if XE_PLATFORM_APPLE
        if (auto* s = activity::Recording()) {
          ++s->trace_copy;
        }
#endif
        return result;
      }
    } else {
      lines = 0;
    }
    Node temp{nullptr, &t, pc, w, 0, none, none, none, none};
    bool branch = false;
    const Step* table = decode(temp, branch);
    if (!table) {
#if XE_PLATFORM_APPLE
      if (auto* s = activity::Recording()) {
        ++s->trace_decode;
      }
#endif
      break;
    }
    Node pair[2] = {temp, {stop, &t, pc + 4, 0, 0, none, none, none, none}};
    if (normal_math(ppc::LookupOpcode(w))) {
      pair[0].imm = 0;
    }
    normalize(pair[0]);
    result = table[0](c, cache, pair, ra, {0, 0}, {0, 0}, cache->mapping());
    if (!(result & resume)) {
#if XE_PLATFORM_APPLE
      if (auto* s = activity::Recording()) {
        ++s->trace_exit;
      }
#endif
      break;
    }
    if (leader) {
      check = &t.steps[n++];
      *check = {guard<>, &t, pc, t.count, 0, none, none, none, none};
      ++blocks;
    }
    check->imm += 4;
    t.code[t.count++] = xe::byte_swap(w);
    allocation.note(temp);
    tables[n] = table;
    t.steps[n++] = temp;
    pc = uint32_t(result);
    leader = branch;
    if (pc == head) {
      break;
    }
  }
  // A closed path reuses its resident registers across iterations.
  // A straight path has to amortize entry and exit in one pass.
  if (t.count >= 16 && (pc == head || t.count >= (head == origin ? 16 : 32))) {
    t.steps[n] = {
        pc == head ? repeat : stop, &t, pc, 0, 0, none, none, none, none};
    allocation.apply(t, tables, n);
    auto& first = cache->entries[(head >> 2) & DispatchCache::kEntryMask];
    unsigned base = slot(head);
    unsigned owner =
        base + DispatchCache::kTraceSets * (cache->replacement[base]++ &
                                            (DispatchCache::kTraceWays - 1));
    for (unsigned idx = base; idx <= DispatchCache::kTraceMask;
         idx += DispatchCache::kTraceSets) {
      const auto& old = cache->traces[idx];
      if (!old || old->invalid || old->head == head) {
        owner = idx;
        break;
      }
    }
    first = {run, xe::byte_swap(t.code[0]), owner};
    auto& prior = cache->traces[owner];
    // Do not displace the new owner on the next access to an alias.
    prior = std::move(plan);
#if XE_PLATFORM_APPLE
    if (auto* sample = activity::Recording()) {
      ++sample->trace_installs;
    }
#endif
  }
  return result;
}
XE_INTERP_TAIL uint32_t begin(Context* c, DispatchCache* cache, uint32_t head,
                              uint32_t origin, uint32_t ra, Mapping bias) {
  auto& entry = cache->entries[(head >> 2) & DispatchCache::kEntryMask];
  if (entry.fn == run || entry.fn == whole_loop::execute ||
      entry.fn == scalar_region::execute ||
      entry.fn == whole_stream::copy<uint32_t, 12> ||
      entry.fn == whole_stream::copy<uint32_t, 20> ||
      entry.fn == whole_stream::copy<uint64_t, 12> ||
      entry.fn == whole_stream::copy<uint64_t, 20> ||
      entry.fn == vector_loop<1> || entry.fn == vector_loop<2> ||
      entry.fn == vector_loop<3> || entry.fn == vector_loop<4> ||
      ((entry.word & 0xfc0007f3u) == 0x100000c3u &&
       entry.fn != decode_handler(entry.word, 0)) ||
      head == ra || !image(head) || !(head & 4095)) {
    [[clang::musttail]] return continue_at(c, cache, head, 0, ra, bias);
  }
  // A dispatch slot may be displaced without evicting its trace.
  // Recover only the exact head and first word. The usual live-byte
  // guards revalidate each executed block, including the first one.
  for (unsigned idx = slot(head); idx <= DispatchCache::kTraceMask;
       idx += DispatchCache::kTraceSets) {
    const auto& old = cache->traces[idx];
    if (old && old->head == head && !old->invalid) {
      uint32_t word = bias.instruction(head);
      if (xe::byte_swap(old->code[0]) != word) {
        old->invalid = true;
        continue;
      }
      entry = {run, word, idx};
#if XE_PLATFORM_APPLE
      if (auto* sample = activity::Recording()) {
        ++sample->trace_reuses;
      }
#endif
      [[clang::musttail]] return run(c, cache, head, word, ra, bias);
    }
  }
  uint64_t result = record(c, cache, head, ra, origin);
  if (!(result & resume)) {
    return uint32_t(result);
  }
  [[clang::musttail]] return continue_at(c, cache, uint32_t(result), 0, ra,
                                         bias);
}
}  // namespace trace_engine
