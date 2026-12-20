/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// Compile a taken back edge into ordinary, statically linked handlers.
// All addresses, constants, registers and links are private runtime data.
namespace whole_loop {
using scalar_region::Args;
using scalar_region::Kind;
using scalar_region::Pair;
using scalar_region::Step;
using Segment = WholeLoop::Segment;

template <Kind op>
uint32_t last(Context* c, DispatchCache* cache, uint32_t pc, const Pair* p,
              uint64_t gpr, double fp, Mapping map) {
  if (!scalar_region::apply<op, false>(c, cache, p->left, gpr, fp, map)) {
    return pc;
  }
  [[clang::musttail]] return p[1].fn(c, cache, pc + 4, p + 1, gpr, fp, map);
}
template <size_t... I>
constexpr auto tails(std::index_sequence<I...>) {
  return std::array<Step, sizeof...(I)>{last<Kind(I)>...};
}
static constexpr auto single =
    tails(std::make_index_sequence<scalar_region::kKinds>{});

// Keep these uncommon operations out of the dense scalar pair table.
template <Op op>
uint32_t other(Context* c, DispatchCache* cache, uint32_t pc, const Pair* p,
               uint64_t gpr, double fp, Mapping map) {
  const auto& [d, a, b, z, imm] = p->left;
  if constexpr (op == Op::addis) {
    c->r[d] = (a ? c->r[a] : 0) + (uint64_t(int32_t(imm)) << 16);
  } else if constexpr (op == Op::addi) {
    c->r[d] = uint64_t(int32_t(imm));
  } else if constexpr (op == Op::ori) {
    c->r[a] = c->r[d] | uint16_t(imm);
  } else if constexpr (op == Op::cmpi) {
    if (d & 1) {
      compare(c, d & 28, int64_t(c->r[a]), int64_t(int32_t(imm)));
    } else {
      compare(c, d & 28, int32_t(c->r[a]), int32_t(imm));
    }
  } else if constexpr (op == Op::cmpli) {
    if (d & 1) {
      compare(c, d & 28, uint64_t(c->r[a]), uint64_t(uint16_t(imm)));
    } else {
      compare(c, d & 28, uint32_t(c->r[a]), uint32_t(uint16_t(imm)));
    }
  } else if constexpr (op == Op::lfd || op == Op::stfd) {
    const uint32_t ea = (a ? c->r[a] : 0) + imm;
    if (may_be_mmio(ea) ||
        (op == Op::stfd && ea >= 0x80000000u && ea < 0x90000000u)) {
      return pc;
    }
    auto* addr = map.translate(c, ea);
    if constexpr (op == Op::lfd) {
      c->f[d] = std::bit_cast<double>(load_ram<uint64_t>(addr));
    } else {
      store_ram(addr, std::bit_cast<uint64_t>(c->f[d]));
    }
  } else {
    static_assert(op == Op::dcbt);
  }
  [[clang::musttail]] return p[1].fn(c, cache, pc + 4, p + 1, gpr, fp, map);
}
Step auxiliary(uint32_t word) {
  switch (word >> 26) {
    case 10:
      return other<Op::cmpli>;
    case 11:
      return other<Op::cmpi>;
    case 14:
      return other<Op::addi>;
    case 15:
      return other<Op::addis>;
    case 24:
      return other<Op::ori>;
    case 31:
      return (word & 2047) == 556 ? other<Op::dcbt> : nullptr;
    case 50:
      return other<Op::lfd>;
    case 54:
      return other<Op::stfd>;
    default:
      return nullptr;
  }
}
// Each segment has a single entry. Guard all external arithmetic inputs there.
// An LFD may produce a double outside the fast single-precision range, so
// terminate the segment after it and check the next segment's inputs.
void track(Segment& part, uint32_t& defined, Kind kind, const Args& v,
           uint32_t pc) {
  if (kind >= Kind::Mul) {
    part.first_math = std::min(part.first_math, pc);
    uint32_t mask = 1u << v.a;
    if (kind != Kind::Mul) {
      mask |= 1u << v.b;
    }
    if (kind == Kind::Mul || kind == Kind::Madd) {
      mask |= 1u << v.z;
    }
    part.inputs |= mask & ~defined;
  }
  if (kind >= Kind::Mul || kind == Kind::Lfs || kind == Kind::Lfsx ||
      kind == Kind::Lfsu) {
    defined |= 1u << v.d;
  }
}
constexpr unsigned bucket(uint32_t pc) { return ((pc >> 2) ^ (pc >> 13)) & 15; }
__attribute__((noinline)) bool build(Context* c, WholeLoop& plan, uint32_t pc,
                                     uint32_t lastpc, uint32_t branch) {
  const unsigned n = (lastpc - pc) / 4 + 1;
  if (n > WholeLoop::kLimit || n < 4 || pc < 0x80040000u ||
      lastpc >= 0x90000000u || (lastpc >> 12) - (pc >> 12) > 1) {
    return false;
  }
  // The source page is live and the taken destination is about to be
  // fetched. Never scan across any third, potentially unmapped page.
  std::memcpy(plan.words, c->virtual_membase + pc, 4 * n);
  auto code = [&](unsigned i) { return xe::byte_swap(plan.words[i]); };
  if (code(n - 1) != branch) {
    return false;
  }
  uint8_t start[WholeLoop::kLimit + 1]{};
  start[0] = 1;
  for (unsigned i = 0; i < n - 1; ++i) {
    uint32_t w = code(i);
    if ((w >> 26) == 16) {
      if ((w & 0xfe800003u) != 0x40800000u || int16_t(w) <= 0) {
        return false;
      }
      unsigned dst = i + uint16_t(w) / 4;
      if (dst >= n) {
        return false;
      }
      start[i + 1] = start[dst] = 1;
    }
    if ((w >> 26) == 50 || !((pc + 4 * i + 4) & 4095)) {
      start[i + 1] = 1;
    }
  }
  unsigned count = 0;
  for (unsigned i = 0; i < n; i++) {
    if (start[i]) {
      if (count == WholeLoop::kSegments) {
        return false;
      }
      start[i] = uint8_t(++count);
    }
  }
  unsigned used = 0;
  for (unsigned i = 0; i < n;) {
    auto& part = plan.segments[start[i] - 1];
    part = {};
    part.first = pc + i * 4;
    part.first_math = UINT32_MAX;
    part.start = uint16_t(used);
    uint32_t defined = 0;
    scalar_region::Routes routes;
    uint16_t tags[WholeLoop::kLimit / 2];
    unsigned grouped = 0;
    auto close_group = [&](unsigned end) {
      if (grouped > 1) {
        scalar_region::schedule(plan.ops + end - grouped, tags, grouped);
      }
      grouped = 0;
    };
    while (true) {
      uint32_t w = code(i);
      if ((w >> 26) == 16) {
        part.branch = true;
        part.sense = (w >> 21) & 31;
        part.bit = (w >> 16) & 31;
        part.taken = i == n - 1 ? 0 : start[i + uint16_t(w) / 4] - 1;
        break;
      }
      if (i + 1 >= n) {
        return false;
      }
      auto& item = plan.ops[used++];
      auto a = scalar_region::decode(w, item.left);
      if (a == Kind::Invalid) {
        item.fn = auxiliary(w);
        if (!item.fn) {
          return false;
        }
        close_group(used - 1);
        routes = {};
        ++i;
      } else {
        track(part, defined, a, item.left, pc + i * 4);
        unsigned route = routes.step(a, item.left);
        ++i;
        auto b = start[i] ? Kind::Invalid
                          : scalar_region::decode(code(i), item.right);
        if (b == Kind::Invalid) {
          close_group(used - 1);
          item.fn = single[unsigned(a)];
        } else {
          track(part, defined, b, item.right, pc + i * 4);
          route |= routes.step(b, item.right) << 1;
          item.fn = scalar_region::select_pair(a, b, route);
          tags[grouped++] = (unsigned(a) * 2 + (route & 1)) |
                            ((unsigned(b) * 2 + (route >> 1)) << 6);
          ++i;
        }
      }
      if (start[i]) {
        break;
      }
    }
    close_group(used);
    part.end = pc + 4 * i;
    plan.ops[used++].fn = scalar_region::stop;
    if (part.branch) {
      ++i;
    }
    part.fallthrough = i == n ? uint8_t(count) : uint8_t(start[i] - 1);
  }
  plan.pc = pc;
  plan.last = lastpc;
  plan.count = count;
  return true;
}
XE_INTERP_TAIL uint32_t execute(Context* c, DispatchCache* cache, uint32_t pc,
                                uint32_t w, uint32_t ra, Mapping bias) {
  const auto* plan = cache->whole_loops[bucket(pc)].get();
  if (!plan || plan->pc != pc || ra - pc <= plan->last - pc ||
      (c->fpscr.value & 3)) {
    if (plan && plan->pc == pc) {
      cache->entries[(plan->last >> 2) & DispatchCache::kEntryMask] = {refill,
                                                                       0};
    }
    [[clang::musttail]] return unchain(c, cache, pc, w, ra, bias);
  }
  // The accepted scalar instructions never read or modify CTR. The value
  // stays live across iterations and is published on every exit.
  uint64_t ctr = c->ctr;
  unsigned at = 0;
  do {
    auto& part = plan->segments[at];
    uint32_t pos = part.first;
    const unsigned bytes = part.end - pos + (part.branch ? 4 : 0);
    if (!matching_code(bias.low + pos, plan->words + (pos - pc) / 4, bytes)) {
      // Deactivate this head. Resume at the first instruction of the
      // changed segment, leaving all previous writes committed.
      cache->entries[(pc >> 2) & DispatchCache::kEntryMask] = {refill, 0};
      cache->entries[(plan->last >> 2) & DispatchCache::kEntryMask] = {refill,
                                                                       0};
      c->ctr = ctr;
      return pos;
    }
    for (uint32_t mask = part.inputs; mask; mask &= mask - 1) {
      if (special_single(c->f[std::countr_zero(mask)])) {
        c->ctr = ctr;
        return pos;
      }
    }
    const auto* ops = plan->ops + part.start;
    auto next = ops->fn(c, cache, pos, ops, 0, 0, bias);
    if (next > part.first_math) {
      c->fpscr.value &= 0x0fffffff;
      c->fpscr_summary = 0;
    }
    if (next != part.end) {
      c->ctr = ctr;
      return next;
    }
    bool take = part.branch && (part.sense == 16 ? uint32_t(--ctr) != 0
                                                 : bool(cr(c)[part.bit]) ==
                                                       bool(part.sense & 8));
    at = take ? part.taken : part.fallthrough;
    const uint32_t fallthrough = next + 4 * part.branch;
    if ((take || !(fallthrough & 4095)) &&
        __atomic_load_n(&c->preempt_requested, __ATOMIC_RELAXED)) {
      c->ctr = ctr;
      return take ? plan->segments[at].first : fallthrough;
    }
  } while (at < plan->count);
  c->ctr = ctr;
  uint32_t next = plan->last + 4;
  if (next == ra || !(next & 4095)) {
    return next;
  }
  uint32_t live = bias.instruction(next);
  Handler fn = dispatch(cache, next, live);
  [[clang::musttail]] return fn(c, cache, next, live, ra, bias);
}
}  // namespace whole_loop
