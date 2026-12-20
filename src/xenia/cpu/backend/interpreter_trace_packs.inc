/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// Each 16-bit key contains an opcode and four base-three slot choices.
// Zero is reserved for boundaries. Only the operation and slot classes
// are compiled in. All operands and immediates come from the live trace.
static_assert(unsigned(Op::kInvalid) < 512);
constexpr unsigned token(Op op, unsigned route) {
  return unsigned(op) * 128 + 1 + route;
}
// Execute a branch only in the last position. The transfer uses the live
// count and condition, tests for preemption and can rejoin an existing
// guarded block. A side exit publishes the current registers exactly once.
template <unsigned code, bool proven>
__attribute__((always_inline)) inline uint64_t part(
    Context* c, DispatchCache* cache, const Node* p, uint32_t ra, Gprs& g,
    Fprs& f, Mapping map, const Node*& next, Step& handler) {
  constexpr Op op = Op((code - 1) / 128);
  if constexpr (op != Op::bcx) {
    return perform < op, (code - 1) % 128,
           proven && normal_math(op) > (c, cache, p, ra, g, f, map);
  } else {
    const uint32_t w = p->word, bo = (w >> 21) & 31;
    if (w & 1) {
      c->lr = p->pc + 4;
    }
    const bool take =
        ((bo & 4) || branch_on_count(c, bo)) &&
        ((bo & 16) || bool(cr(c)[(w >> 16) & 31]) == bool(bo & 8));
    const uint32_t target = take ? p->imm : p->pc + 4;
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
    return advance;
  }
}
template <unsigned... tokens>
constexpr bool terminal_only() {
  constexpr Op ops[] = {Op((tokens - 1) / 128)...};
  for (unsigned i = 0; i + 1 < sizeof...(tokens); ++i) {
    if (ops[i] == Op::bx || ops[i] == Op::bcx || ops[i] == Op::bclrx ||
        ops[i] == Op::bcctrx) {
      return false;
    }
  }
  return true;
}
template <bool proven, unsigned... tokens>
__attribute__((noinline)) XE_INTERP_TAIL uint64_t packet(Context* c,
                                                         DispatchCache* cache,
                                                         const Node* p,
                                                         uint32_t ra, Gprs g,
                                                         Fprs f, Mapping map) {
  static_assert(terminal_only<tokens...>());
  auto next = p + sizeof...(tokens);
  auto handler = next->fn;
  uint64_t result = advance;
  unsigned i = 0;
  bool done = (((result = part<tokens, proven>(c, cache, p + i++, ra, g, f, map,
                                               next, handler)) == advance) &&
               ...);
  if (!done) {
    return result;
  }
  [[clang::musttail]] return handler(c, cache, next, ra, g, f, map);
}
template <unsigned... Ts>
constexpr uint64_t pattern() {
  uint64_t key = 0;
  unsigned offset = 0;
  ((key |= uint64_t(Ts) << (16 * offset++)), ...);
  return key;
}
// Precompute the index at build time. Keys contain opcode classes and
// routes only. Full equality is required before selecting a handler.
template <unsigned... codes>
constexpr Step typed_packet() {
  if constexpr ((normal_math(Op((codes - 1) / 128)) || ...)) {
    return packet<true, codes...>;
  }
  return packet<false, codes...>;
}
struct Match {
  uint64_t key;
  Step fn;
  Step typed;
};
constexpr unsigned home(uint64_t key) {
  return unsigned(((key ^ (key >> 32)) * 0x9e3779b97f4a7c15ull) >> 53);
}
constexpr auto make_index() {
  std::array<Match, 2048> result{};
  auto put = [&](uint64_t key, Step fn, Step typed) {
    unsigned i = home(key);
    while (result[i].key) {
      i = (i + 1) & 2047;
    }
    result[i] = {key, fn, typed};
  };
#define XE_ROUTE(...)                                     \
  put(pattern<__VA_ARGS__>(), packet<false, __VA_ARGS__>, \
      typed_packet<__VA_ARGS__>())
  XE_ROUTE(token(Op::ld, 1), token(Op::ld, 1), token(Op::ld, 1),
           token(Op::ld, 1));
  XE_ROUTE(token(Op::addi, 0), token(Op::addi, 0));
  XE_ROUTE(token(Op::vmsum4fp128, 0), token(Op::vmsum4fp128, 0),
           token(Op::vmsum4fp128, 0));
  XE_ROUTE(token(Op::ld, 1), token(Op::ld, 1), token(Op::ld, 1));
  XE_ROUTE(token(Op::vmsum4fp128, 0), token(Op::vmsum4fp128, 0));
  XE_ROUTE(token(Op::ld, 0), token(Op::ld, 0), token(Op::ld, 0),
           token(Op::ld, 0));
  XE_ROUTE(token(Op::vmsum4fp128, 0), token(Op::vmsum4fp128, 0),
           token(Op::vmsum4fp128, 0), token(Op::vmsum4fp128, 0));
  XE_ROUTE(token(Op::ld, 0), token(Op::ld, 0), token(Op::ld, 0));
  XE_ROUTE(token(Op::ld, 1), token(Op::ld, 1));
  XE_ROUTE(token(Op::vmrghw, 0), token(Op::vmrghw, 0));
  XE_ROUTE(token(Op::vmrghw, 0), token(Op::vmrghw, 0), token(Op::vmrghw, 0));
  XE_ROUTE(token(Op::std, 1), token(Op::std, 1), token(Op::std, 1),
           token(Op::std, 1));
  XE_ROUTE(token(Op::ld, 0), token(Op::ld, 0));
  XE_ROUTE(token(Op::lfs, 1), token(Op::lfs, 1));
  XE_ROUTE(token(Op::std, 1), token(Op::std, 1), token(Op::std, 1));
  XE_ROUTE(token(Op::ld, 2), token(Op::ld, 2), token(Op::ld, 2),
           token(Op::ld, 2));
  XE_ROUTE(token(Op::ld, 2), token(Op::ld, 2), token(Op::ld, 2));
  XE_ROUTE(token(Op::addx, 3), token(Op::addx, 21), token(Op::rlwinmx, 0),
           token(Op::rlwinmx, 20));
  XE_ROUTE(token(Op::lfsx, 0), token(Op::addi, 0), token(Op::lfsx, 2),
           token(Op::addi, 10));
  XE_ROUTE(token(Op::addi, 0), token(Op::fmulsx, 10), token(Op::addi, 0),
           token(Op::addi, 0));
  XE_ROUTE(token(Op::addx, 21), token(Op::rlwinmx, 0), token(Op::rlwinmx, 20),
           token(Op::lfsx, 9));
  XE_ROUTE(token(Op::cmpli, 0), token(Op::fmaddsx, 12), token(Op::stfs, 9),
           token(Op::bcx, 0));
  XE_ROUTE(token(Op::stfs, 18), token(Op::fmulsx, 18), token(Op::stfs, 18),
           token(Op::addi, 0));
  XE_ROUTE(token(Op::vmrghw, 0), token(Op::vmrglw, 0));
  XE_ROUTE(token(Op::std, 1), token(Op::std, 1));
  XE_ROUTE(token(Op::lwz, 0), token(Op::lwz, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::bcx, 0));
  XE_ROUTE(token(Op::fmaddsx, 63), token(Op::stfs, 9));
  XE_ROUTE(token(Op::addi, 0), token(Op::addi, 0), token(Op::addi, 0));
  XE_ROUTE(token(Op::lfs, 9), token(Op::stfs, 10));
  XE_ROUTE(token(Op::ld, 2), token(Op::ld, 2));
  XE_ROUTE(token(Op::stw, 18), token(Op::lfs, 9));
  XE_ROUTE(token(Op::fmulsx, 18), token(Op::stfs, 18), token(Op::addi, 0));
  XE_ROUTE(token(Op::vmrghw, 0), token(Op::vmrghw, 0), token(Op::vmrghw, 0),
           token(Op::vmrghw, 0));
  XE_ROUTE(token(Op::lfsx, 9), token(Op::addi, 0), token(Op::fmulsx, 10));
  XE_ROUTE(token(Op::addi, 0), token(Op::cmpli, 0));
  XE_ROUTE(token(Op::vmsum4fp128, 0), token(Op::vmrghw, 0),
           token(Op::vmrghw, 0), token(Op::vmrghw, 0));
  XE_ROUTE(token(Op::rlwinmx, 1), token(Op::lfs, 18), token(Op::addx, 3));
  XE_ROUTE(token(Op::vmulfp128, 0), token(Op::vmulfp128, 0));
  XE_ROUTE(token(Op::vmaddfp, 0), token(Op::vmaddfp, 0));
  XE_ROUTE(token(Op::lwz, 0), token(Op::lwz, 0), token(Op::lwz, 0));
  XE_ROUTE(token(Op::vmsum4fp128, 0), token(Op::vmsum4fp128, 0),
           token(Op::vmsum4fp128, 0), token(Op::vmrghw, 0));
  XE_ROUTE(token(Op::vmsum4fp128, 0), token(Op::vmsum4fp128, 0),
           token(Op::vmrghw, 0), token(Op::vmrghw, 0));
  XE_ROUTE(token(Op::vmulfp128, 0), token(Op::vmulfp128, 0),
           token(Op::vmulfp128, 0));
  XE_ROUTE(token(Op::lfs, 2), token(Op::lfs, 2));
  XE_ROUTE(token(Op::stfs, 10), token(Op::addi, 0));
  XE_ROUTE(token(Op::vmulfp128, 0), token(Op::vmulfp128, 0),
           token(Op::vmulfp128, 0), token(Op::vmulfp128, 0));
  XE_ROUTE(token(Op::stfs, 10), token(Op::addi, 10));
  XE_ROUTE(token(Op::fmaddsx, 2), token(Op::stfs, 1), token(Op::fmaddsx, 2),
           token(Op::stfs, 1));
  XE_ROUTE(token(Op::vmsum4fp128, 0), token(Op::vmrghw, 0),
           token(Op::vmrghw, 0));
  XE_ROUTE(token(Op::fmaddsx, 42), token(Op::lfsx, 18));
  XE_ROUTE(token(Op::fmaddsx, 42), token(Op::lfsx, 18), token(Op::stfs, 10),
           token(Op::fmaddsx, 63));
  XE_ROUTE(token(Op::mtspr, 0), token(Op::bclrx, 0));
  XE_ROUTE(token(Op::addi, 11), token(Op::vmsum4fp128, 0),
           token(Op::vmsum4fp128, 0), token(Op::vmsum4fp128, 0));
  XE_ROUTE(token(Op::lfsx, 0), token(Op::addi, 0));
  XE_ROUTE(token(Op::vmaddfp, 0), token(Op::vmaddfp, 0), token(Op::vmaddfp, 0));
  XE_ROUTE(token(Op::stfs, 9), token(Op::addi, 0));
  XE_ROUTE(token(Op::stfs, 18), token(Op::addi, 0));
  XE_ROUTE(token(Op::stfs, 9), token(Op::bcx, 0));
  XE_ROUTE(token(Op::lwz, 0), token(Op::lwz, 0), token(Op::lwz, 0),
           token(Op::lwz, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::lfsx, 2));
  XE_ROUTE(token(Op::rlwinmx, 0), token(Op::rlwinmx, 20));
  XE_ROUTE(token(Op::lfs, 1), token(Op::rlwinmx, 0), token(Op::lfs, 1));
  XE_ROUTE(token(Op::addi, 0), token(Op::rlwinmx, 0));
  XE_ROUTE(token(Op::lfsx, 18), token(Op::stfs, 10), token(Op::fmaddsx, 63),
           token(Op::stfs, 9));
  XE_ROUTE(token(Op::lfs, 2), token(Op::lfs, 2), token(Op::lfs, 2));
  XE_ROUTE(token(Op::vmrghw, 0), token(Op::vmrglw, 0), token(Op::vmrghw, 0),
           token(Op::vmrglw, 0));
  XE_ROUTE(token(Op::lfsx, 9), token(Op::addi, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::lfsx, 0));
  XE_ROUTE(token(Op::vmrghw, 0), token(Op::vmrglw, 0), token(Op::lvx128, 3),
           token(Op::addi, 11));
  XE_ROUTE(token(Op::lfs, 1), token(Op::fsubsx, 0));
  XE_ROUTE(token(Op::fmaddsx, 42), token(Op::lfsx, 18), token(Op::stfs, 9),
           token(Op::fmaddsx, 63));
  XE_ROUTE(token(Op::addi, 0), token(Op::addi, 10), token(Op::addi, 0),
           token(Op::lfsx, 9));
  XE_ROUTE(token(Op::addx, 21), token(Op::lfs, 0), token(Op::rlwinmx, 1),
           token(Op::rlwinmx, 20));
  XE_ROUTE(token(Op::cmpli, 0), token(Op::lfsx, 20), token(Op::fmulsx, 10),
           token(Op::fmulsx, 20));
  XE_ROUTE(token(Op::faddsx, 16), token(Op::stfs, 9), token(Op::addi, 0),
           token(Op::bcx, 0));
  XE_ROUTE(token(Op::stfs, 0), token(Op::fsubsx, 0), token(Op::addi, 0),
           token(Op::faddsx, 0));
  XE_ROUTE(token(Op::stfs, 1), token(Op::fmaddsx, 2), token(Op::stfs, 1),
           token(Op::fmaddsx, 2));
  XE_ROUTE(token(Op::rlwinmx, 1), token(Op::lfs, 18));
  XE_ROUTE(token(Op::fmaddsx, 12), token(Op::stfs, 9));
  XE_ROUTE(token(Op::addi, 10), token(Op::stfs, 18));
  XE_ROUTE(token(Op::rlwinmx, 0), token(Op::fmaddsx, 1), token(Op::stfs, 0),
           token(Op::lfsx, 0));
  XE_ROUTE(token(Op::lfs, 2), token(Op::lfs, 2), token(Op::lfs, 2),
           token(Op::lfs, 2));
  XE_ROUTE(token(Op::rlwinmx, 20), token(Op::lfsx, 9));
  XE_ROUTE(token(Op::vmaddfp, 0), token(Op::vmaddfp, 0), token(Op::vmaddfp, 0),
           token(Op::vmaddfp, 0));
  XE_ROUTE(token(Op::stfs, 1), token(Op::fmaddsx, 2), token(Op::stfs, 1));
  XE_ROUTE(token(Op::vmrghw, 0), token(Op::vmrglw, 0), token(Op::vmrghw, 0));
  XE_ROUTE(token(Op::addi, 11), token(Op::vmrghw, 0), token(Op::vmrglw, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::addi, 0), token(Op::addi, 0),
           token(Op::addi, 0));
  XE_ROUTE(token(Op::lfs, 9), token(Op::addi, 0), token(Op::stfs, 10));
  XE_ROUTE(token(Op::lfsx, 18), token(Op::stfs, 9), token(Op::fmaddsx, 63),
           token(Op::stfs, 9));
  XE_ROUTE(token(Op::stw, 18), token(Op::addi, 0), token(Op::bcx, 0));
  XE_ROUTE(token(Op::stvx, 3), token(Op::addi, 11));
  XE_ROUTE(token(Op::ld, 0), token(Op::lwz, 0), token(Op::mtspr, 0),
           token(Op::bclrx, 0));
  XE_ROUTE(token(Op::vmrglw, 0), token(Op::vmrghw, 0), token(Op::vmrglw, 0));
  XE_ROUTE(token(Op::lfs, 1), token(Op::lfs, 1), token(Op::fsubsx, 0));
  XE_ROUTE(token(Op::fmulsx, 3), token(Op::fmulsx, 12), token(Op::faddsx, 6));
  XE_ROUTE(token(Op::stfs, 9), token(Op::addi, 0), token(Op::bcx, 0));
  XE_ROUTE(token(Op::lwz, 9), token(Op::addi, 0));
  XE_ROUTE(token(Op::fmaddsx, 1), token(Op::stfs, 0), token(Op::lfsx, 0));
  XE_ROUTE(token(Op::lfsx, 0), token(Op::rlwinmx, 0), token(Op::fmaddsx, 1));
  XE_ROUTE(token(Op::addi, 0), token(Op::addi, 10), token(Op::addi, 0));
  XE_ROUTE(token(Op::vmrghw, 0), token(Op::vmrglw, 0), token(Op::lvx128, 3));
  XE_ROUTE(token(Op::faddsx, 2), token(Op::stfs, 0), token(Op::addi, 0),
           token(Op::addi, 0));
  XE_ROUTE(token(Op::fcmpu, 3), token(Op::faddsx, 0), token(Op::faddsx, 2),
           token(Op::bcx, 0));
  XE_ROUTE(token(Op::fmrx, 1), token(Op::cmpi, 0), token(Op::fmrx, 1),
           token(Op::bcx, 0));
  XE_ROUTE(token(Op::fmrx, 1), token(Op::twi, 0), token(Op::fmrx, 19),
           token(Op::orx, 0));
  XE_ROUTE(token(Op::lfsx, 0), token(Op::fmaddsx, 18), token(Op::faddsx, 2),
           token(Op::stfs, 0));
  XE_ROUTE(token(Op::lwz, 1), token(Op::mtspr, 0), token(Op::bclrx, 0));
  XE_ROUTE(token(Op::lwz, 9), token(Op::addi, 0), token(Op::addi, 0));
  XE_ROUTE(token(Op::lvx128, 3), token(Op::addi, 11),
           token(Op::vmsum4fp128, 0));
  XE_ROUTE(token(Op::orx, 0), token(Op::orx, 0));
  XE_ROUTE(token(Op::fmaddsx, 42), token(Op::lfsx, 18), token(Op::stfs, 9));
  XE_ROUTE(token(Op::addi, 10), token(Op::addi, 0));
  XE_ROUTE(token(Op::rlwinmx, 0), token(Op::lfs, 1));
  XE_ROUTE(token(Op::lfs, 1), token(Op::fmulsx, 0));
  XE_ROUTE(token(Op::lfs, 1), token(Op::rlwinmx, 0));
  XE_ROUTE(token(Op::fmaddsx, 2), token(Op::stfs, 1));
  XE_ROUTE(token(Op::addi, 0), token(Op::addi, 10));
  XE_ROUTE(token(Op::lvx128, 3), token(Op::addi, 11));
  XE_ROUTE(token(Op::fmaddsx, 1), token(Op::stfs, 0));
  XE_ROUTE(token(Op::lwz, 0), token(Op::mtspr, 0), token(Op::bclrx, 0));
  XE_ROUTE(token(Op::lfs, 1), token(Op::addi, 0), token(Op::lfs, 1));
  XE_ROUTE(token(Op::rlwinmx, 0), token(Op::addi, 0));
  XE_ROUTE(token(Op::rlwinmx, 20), token(Op::addi, 0));
  XE_ROUTE(token(Op::vmrglw, 0), token(Op::vmrghw, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::addi, 0), token(Op::rlwinmx, 0));
  XE_ROUTE(token(Op::vmrghw, 0), token(Op::addi, 0), token(Op::vmrghw, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::lfs, 1));
  XE_ROUTE(token(Op::addi, 0), token(Op::cmpl, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::vmrghw, 0), token(Op::vmrglw, 0));
  XE_ROUTE(token(Op::stfs, 0), token(Op::lfsx, 0));
  XE_ROUTE(token(Op::rlwinmx, 0), token(Op::addi, 0), token(Op::addi, 0));
  XE_ROUTE(token(Op::lfs, 11), token(Op::stfs, 10));
  XE_ROUTE(token(Op::stfs, 10), token(Op::fmaddsx, 63), token(Op::stfs, 9),
           token(Op::addi, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::lwz, 19));
  XE_ROUTE(token(Op::stfs, 0), token(Op::addi, 0), token(Op::addi, 0));
  XE_ROUTE(token(Op::fmaddsx, 63), token(Op::stfs, 9), token(Op::fmaddsx, 42));
  XE_ROUTE(token(Op::rlwinmx, 0), token(Op::lfs, 1), token(Op::rlwinmx, 0),
           token(Op::lfs, 1));
  XE_ROUTE(token(Op::stfs, 1), token(Op::fmaddsx, 2));
  XE_ROUTE(token(Op::addi, 0), token(Op::stfs, 10));
  XE_ROUTE(token(Op::addi, 11), token(Op::vmsum4fp128, 0));
  XE_ROUTE(token(Op::addi, 9), token(Op::fmrx, 1), token(Op::fmrx, 1));
  XE_ROUTE(token(Op::lfsx, 0), token(Op::faddsx, 0), token(Op::faddsx, 24));
  XE_ROUTE(token(Op::lwzx, 0), token(Op::mtspr, 0), token(Op::bcctrx, 0));
  XE_ROUTE(token(Op::lwz, 9), token(Op::rlwinmx, 20));
  XE_ROUTE(token(Op::lfs, 1), token(Op::addi, 0));
  XE_ROUTE(token(Op::lfs, 9), token(Op::addi, 0));
  XE_ROUTE(token(Op::stfs, 0), token(Op::addi, 0));
  XE_ROUTE(token(Op::fmaddsx, 63), token(Op::stfs, 9), token(Op::fmaddsx, 42),
           token(Op::lfsx, 18));
  XE_ROUTE(token(Op::lfsx, 0), token(Op::rlwinmx, 0));
  XE_ROUTE(token(Op::stw, 18), token(Op::addi, 0));
  XE_ROUTE(token(Op::lfs, 1), token(Op::rlwinmx, 0), token(Op::lfs, 1),
           token(Op::rlwinmx, 0));
  XE_ROUTE(token(Op::addi, 11), token(Op::stvx, 3), token(Op::addi, 11));
  XE_ROUTE(token(Op::fsubsx, 0), token(Op::fsubsx, 0));
  XE_ROUTE(token(Op::std, 2), token(Op::std, 2), token(Op::std, 2),
           token(Op::std, 2));
  XE_ROUTE(token(Op::addx, 21), token(Op::lfs, 0));
  XE_ROUTE(token(Op::fmaddsx, 1), token(Op::stfs, 0), token(Op::lfsx, 0),
           token(Op::fmaddsx, 1));
  XE_ROUTE(token(Op::fmaddsx, 66), token(Op::fmaddsx, 12));
  XE_ROUTE(token(Op::rlwinmx, 0), token(Op::fmaddsx, 1));
  XE_ROUTE(token(Op::fmulsx, 12), token(Op::faddsx, 6));
  XE_ROUTE(token(Op::fmulsx, 3), token(Op::fmulsx, 12));
  XE_ROUTE(token(Op::faddsx, 0), token(Op::faddsx, 12));
  XE_ROUTE(token(Op::stfs, 9), token(Op::fmaddsx, 63), token(Op::stfs, 9),
           token(Op::addi, 0));
  XE_ROUTE(token(Op::vmrglw, 0), token(Op::lvx128, 3));
  XE_ROUTE(token(Op::vmrglw, 0), token(Op::vmrglw, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::addi, 0), token(Op::addi, 0),
           token(Op::rlwinmx, 0));
  XE_ROUTE(token(Op::stvx, 3), token(Op::addi, 11), token(Op::stvx, 3),
           token(Op::addi, 11));
  XE_ROUTE(token(Op::faddsx, 16), token(Op::stfs, 9));
  XE_ROUTE(token(Op::addi, 0), token(Op::vmrghw, 0));
  XE_ROUTE(token(Op::ld, 1), token(Op::lwz, 1), token(Op::mtspr, 0),
           token(Op::bclrx, 0));
  XE_ROUTE(token(Op::std, 2), token(Op::std, 2), token(Op::std, 2));
  XE_ROUTE(token(Op::lwz, 1), token(Op::mtspr, 0));
  XE_ROUTE(token(Op::std, 0), token(Op::std, 0), token(Op::std, 0),
           token(Op::std, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::faddsx, 0));
  XE_ROUTE(token(Op::stfs, 0), token(Op::lfsx, 0), token(Op::fmaddsx, 1),
           token(Op::fmaddsx, 2));
  XE_ROUTE(token(Op::rlwinmx, 1), token(Op::rlwinmx, 20));
  XE_ROUTE(token(Op::rlwinmx, 0), token(Op::rlwinmx, 0));
  XE_ROUTE(token(Op::addx, 3), token(Op::addx, 21), token(Op::fmulsx, 1),
           token(Op::rlwinmx, 0));
  XE_ROUTE(token(Op::lfsu, 9), token(Op::rlwinmx, 20), token(Op::addi, 10),
           token(Op::rlwinmx, 1));
  XE_ROUTE(token(Op::lfsx, 0), token(Op::lfsx, 2), token(Op::fmulsx, 0),
           token(Op::stfsu, 0));
  XE_ROUTE(token(Op::stfsu, 9), token(Op::fmaddsx, 18), token(Op::stfsu, 18),
           token(Op::bcx, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::lfs, 1), token(Op::addi, 0),
           token(Op::lfs, 1));
  XE_ROUTE(token(Op::addi, 0), token(Op::rlwinmx, 10));
  XE_ROUTE(token(Op::addi, 0), token(Op::lfsx, 9));
  XE_ROUTE(token(Op::lfs, 0), token(Op::rlwinmx, 1));
  XE_ROUTE(token(Op::fmaddsx, 18), token(Op::stfs, 20), token(Op::fmrx, 1),
           token(Op::fmulsx, 12));
  XE_ROUTE(token(Op::fmrx, 1), token(Op::fmulsx, 12), token(Op::fmaddsx, 12),
           token(Op::fmulsx, 6));
  XE_ROUTE(token(Op::fmulsx, 0), token(Op::lfs, 1));
  XE_ROUTE(token(Op::vor, 0), token(Op::vor, 0));
  XE_ROUTE(token(Op::extshx, 0), token(Op::lhz, 0));
  XE_ROUTE(token(Op::stfs, 9), token(Op::fmaddsx, 63), token(Op::stfs, 9),
           token(Op::fmaddsx, 42));
  XE_ROUTE(token(Op::lwz, 0), token(Op::mtspr, 0));
  XE_ROUTE(token(Op::std, 0), token(Op::std, 0), token(Op::std, 0));
  XE_ROUTE(token(Op::rlwinmx, 10), token(Op::addx, 0), token(Op::addx, 10),
           token(Op::cmpli, 2));
  XE_ROUTE(token(Op::addi, 0), token(Op::cmpli, 0), token(Op::fmaddsx, 42),
           token(Op::lfsx, 18));
  XE_ROUTE(token(Op::rlwinmx, 0), token(Op::addi, 0), token(Op::cmpli, 0),
           token(Op::fmaddsx, 42));
  XE_ROUTE(token(Op::rlwinmx, 0), token(Op::rlwinmx, 0), token(Op::addi, 0),
           token(Op::cmpli, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::cmpl, 3), token(Op::bcx, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::fmulsx, 0));
  XE_ROUTE(token(Op::lwz, 1), token(Op::lwz, 1));
  XE_ROUTE(token(Op::ld, 2), token(Op::lwz, 2), token(Op::mtspr, 0),
           token(Op::bclrx, 0));
  XE_ROUTE(token(Op::rlwinmx, 20), token(Op::lwzx, 2), token(Op::cmpl, 3),
           token(Op::bcx, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::addx, 10), token(Op::addi, 0));
  XE_ROUTE(token(Op::vmrghw, 0), token(Op::addi, 0));
  XE_ROUTE(token(Op::std, 0), token(Op::std, 0));
  XE_ROUTE(token(Op::lfs, 1), token(Op::rlwinmx, 0), token(Op::lfs, 1),
           token(Op::addi, 0));
  XE_ROUTE(token(Op::rlwinmx, 0), token(Op::lfs, 1), token(Op::addi, 0),
           token(Op::lfs, 1));
  XE_ROUTE(token(Op::addi, 2), token(Op::lfsx, 0), token(Op::rlwinmx, 0),
           token(Op::fmaddsx, 1));
  XE_ROUTE(token(Op::lwz, 0), token(Op::lwz, 0), token(Op::lwz, 0),
           token(Op::bcx, 0));
  XE_ROUTE(token(Op::lfs, 1), token(Op::addi, 0), token(Op::lfs, 1),
           token(Op::addi, 0));
  XE_ROUTE(token(Op::rlwinmx, 20), token(Op::addi, 10), token(Op::rlwinmx, 1));
  XE_ROUTE(token(Op::fmaddsx, 0), token(Op::fmaddsx, 0));
  XE_ROUTE(token(Op::stvx128, 0), token(Op::addi, 0), token(Op::bcx, 0));
  XE_ROUTE(token(Op::lfs, 1), token(Op::fmulsx, 0), token(Op::lfs, 1));
  XE_ROUTE(token(Op::vaddfp, 0), token(Op::vaddfp, 0), token(Op::vaddfp, 0));
  XE_ROUTE(token(Op::addis, 0), token(Op::addi, 0));
  XE_ROUTE(token(Op::orx, 0), token(Op::orx, 0), token(Op::orx, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::lfs, 1), token(Op::addi, 0));
  XE_ROUTE(token(Op::lfs, 1), token(Op::fmulsx, 0), token(Op::lfs, 1),
           token(Op::fmulsx, 0));
  XE_ROUTE(token(Op::lfs, 1), token(Op::lfs, 1), token(Op::lfs, 1));
  XE_ROUTE(token(Op::vspltw, 0), token(Op::stvx128, 3));
  XE_ROUTE(token(Op::addi, 0), token(Op::addi, 0), token(Op::rlwinmx, 10));
  XE_ROUTE(token(Op::rlwinmx, 10), token(Op::addi, 0), token(Op::cmpl, 3),
           token(Op::bcx, 0));
  XE_ROUTE(token(Op::lwz, 0), token(Op::addi, 0));
  XE_ROUTE(token(Op::std, 2), token(Op::std, 2));
  XE_ROUTE(token(Op::stvx128, 3), token(Op::addi, 11));
  XE_ROUTE(token(Op::fmrx, 1), token(Op::bcx, 0));
  XE_ROUTE(token(Op::rlwinmx, 2), token(Op::lwzx, 0), token(Op::mtspr, 0),
           token(Op::bcctrx, 0));
  XE_ROUTE(token(Op::vspltw128, 0), token(Op::vspltw128, 0));
  XE_ROUTE(token(Op::stvx, 3), token(Op::addi, 11), token(Op::stvx, 3));
  XE_ROUTE(token(Op::ld, 19), token(Op::lwz, 1), token(Op::mtspr, 0),
           token(Op::bclrx, 0));
  XE_ROUTE(token(Op::mfspr, 0), token(Op::bx, 0));
  XE_ROUTE(token(Op::vaddfp, 0), token(Op::vaddfp, 0));
  XE_ROUTE(token(Op::mtspr, 0), token(Op::bcctrx, 0));
  XE_ROUTE(token(Op::lhz, 18), token(Op::addi, 0), token(Op::lwz, 9));
  XE_ROUTE(token(Op::rlwinmx, 0), token(Op::lwzx, 0), token(Op::addi, 0));
  XE_ROUTE(token(Op::faddsx, 2), token(Op::stfs, 0));
  XE_ROUTE(token(Op::lwzx, 0), token(Op::addi, 0), token(Op::andx, 0));
  XE_ROUTE(token(Op::fmulsx, 0), token(Op::lfs, 1), token(Op::fmulsx, 0));
  XE_ROUTE(token(Op::faddsx, 0), token(Op::faddsx, 24));
  XE_ROUTE(token(Op::lfsx, 0), token(Op::fmaddsx, 18));
  XE_ROUTE(token(Op::lwz, 9), token(Op::lwz, 18));
  XE_ROUTE(token(Op::fmaddsx, 42), token(Op::lfsx, 20), token(Op::stfs, 10),
           token(Op::fmaddsx, 63));
  XE_ROUTE(token(Op::lfsx, 20), token(Op::stfs, 10), token(Op::fmaddsx, 63),
           token(Op::stfs, 9));
  XE_ROUTE(token(Op::stvx128, 0), token(Op::addi, 0));
  XE_ROUTE(token(Op::extshx, 0), token(Op::lhz, 0), token(Op::extshx, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::fmaddsx, 42));
  XE_ROUTE(token(Op::rlwinmx, 9), token(Op::addx, 16));
  XE_ROUTE(token(Op::rlwinmx, 19), token(Op::addi, 1));
  XE_ROUTE(token(Op::fmulsx, 0), token(Op::lfs, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::cmpli, 0), token(Op::bcx, 0));
  XE_ROUTE(token(Op::lwz, 2), token(Op::mtspr, 0), token(Op::bclrx, 0));
  XE_ROUTE(token(Op::fmaddsx, 18), token(Op::stfs, 20));
  XE_ROUTE(token(Op::rlwinmx, 10), token(Op::cmpli, 1));
  XE_ROUTE(token(Op::vmsum4fp128, 0), token(Op::vmsum4fp128, 0),
           token(Op::vmsum4fp128, 0), token(Op::lvx128, 3));
  XE_ROUTE(token(Op::fsubsx, 0), token(Op::lfs, 0));
  XE_ROUTE(token(Op::std, 1), token(Op::std, 1), token(Op::stw, 1),
           token(Op::bclrx, 0));
  XE_ROUTE(token(Op::fmaddsx, 9), token(Op::fmulsx, 2), token(Op::fmulsx, 5),
           token(Op::fmaddsx, 27));
  XE_ROUTE(token(Op::rlwinmx, 20), token(Op::addi, 10));
  XE_ROUTE(token(Op::addi, 11), token(Op::stvx, 3));
  XE_ROUTE(token(Op::lvx128, 0), token(Op::addi, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::rlwinmx, 0), token(Op::fmaddsx, 33),
           token(Op::lfsx, 18));
  XE_ROUTE(token(Op::vmaddfp, 0), token(Op::lvx128, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::lwz, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::bx, 0));
  XE_ROUTE(token(Op::lfs, 0), token(Op::rlwinmx, 11));
  XE_ROUTE(token(Op::lfs, 0), token(Op::rlwinmx, 19));
  XE_ROUTE(token(Op::fmaddsx, 2), token(Op::stfs, 0));
  XE_ROUTE(token(Op::rlwinmx, 1), token(Op::lwzx, 0), token(Op::mtspr, 0),
           token(Op::bcctrx, 0));
  XE_ROUTE(token(Op::addi, 1), token(Op::addx, 2));
  XE_ROUTE(token(Op::lwz, 18), token(Op::addx, 1));
  XE_ROUTE(token(Op::lwz, 1), token(Op::lwz, 18));
  XE_ROUTE(token(Op::lwz, 18), token(Op::cmpi, 2));
  XE_ROUTE(token(Op::lwz, 18), token(Op::cmpi, 2), token(Op::bcx, 0));
  XE_ROUTE(token(Op::addi, 11), token(Op::stvx128, 3), token(Op::addi, 11));
  XE_ROUTE(token(Op::vmsum4fp128, 0), token(Op::vmrghw, 0),
           token(Op::vmsum4fp128, 0));
  XE_ROUTE(token(Op::fmulsx, 2), token(Op::fmulsx, 5), token(Op::fmaddsx, 27));
  XE_ROUTE(token(Op::addi, 0), token(Op::rlwinmx, 20), token(Op::lfs, 1),
           token(Op::rlwinmx, 0));
  XE_ROUTE(token(Op::lfs, 1), token(Op::addi, 0), token(Op::lfs, 1),
           token(Op::lfsx, 20));
  XE_ROUTE(token(Op::lfs, 1), token(Op::lfsx, 20), token(Op::addi, 18),
           token(Op::fmaddsx, 63));
  XE_ROUTE(token(Op::lfs, 1), token(Op::stfs, 10), token(Op::addi, 0),
           token(Op::rlwinmx, 20));
  XE_ROUTE(token(Op::addi, 10), token(Op::rlwinmx, 1));
  XE_ROUTE(token(Op::addi, 2), token(Op::lfs, 1), token(Op::addi, 2));
  XE_ROUTE(token(Op::addi, 18), token(Op::fmaddsx, 63), token(Op::stfs, 9),
           token(Op::rlwinmx, 20));
  XE_ROUTE(token(Op::fmaddsx, 33), token(Op::lfsx, 18), token(Op::fmaddsx, 63),
           token(Op::stfs, 9));
  XE_ROUTE(token(Op::lfsx, 18), token(Op::fmaddsx, 63), token(Op::stfs, 9),
           token(Op::stfs, 1));
  XE_ROUTE(token(Op::rlwinmx, 20), token(Op::lfs, 1), token(Op::rlwinmx, 0));
  XE_ROUTE(token(Op::rlwinmx, 10), token(Op::cmpli, 1), token(Op::bcx, 0));
  XE_ROUTE(token(Op::addi, 11), token(Op::stvx, 3), token(Op::addi, 11),
           token(Op::stvx, 3));
  XE_ROUTE(token(Op::lvx128, 1), token(Op::vmaddfp, 0));
  XE_ROUTE(token(Op::addi, 10), token(Op::bcx, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::stw, 9), token(Op::addi, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::lwz, 9));
  XE_ROUTE(token(Op::lvx128, 0), token(Op::vmaddfp, 0));
  XE_ROUTE(token(Op::lfd, 1), token(Op::lfd, 1), token(Op::lfd, 1),
           token(Op::lfd, 1));
  XE_ROUTE(token(Op::stvx, 3), token(Op::addi, 11), token(Op::vmulfp128, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::lwz, 0), token(Op::addi, 0));
  XE_ROUTE(token(Op::rlwinmx, 0), token(Op::lfsx, 0));
  XE_ROUTE(token(Op::vspltw, 0), token(Op::vspltw, 0));
  XE_ROUTE(token(Op::lfs, 1), token(Op::lfsx, 0), token(Op::rlwinmx, 0),
           token(Op::fmaddsx, 1));
  XE_ROUTE(token(Op::lfs, 11), token(Op::addi, 20));
  XE_ROUTE(token(Op::addi, 10), token(Op::rlwinmx, 10));
  XE_ROUTE(token(Op::stfs, 1), token(Op::addi, 10));
  XE_ROUTE(token(Op::lwz, 18), token(Op::lwz, 9), token(Op::cmpl, 7),
           token(Op::bcx, 0));
  XE_ROUTE(token(Op::vmulfp128, 0), token(Op::stvx, 3), token(Op::addi, 11));
  XE_ROUTE(token(Op::cmpli, 2), token(Op::stw, 9), token(Op::bcx, 0));
  XE_ROUTE(token(Op::lwz, 2), token(Op::lwz, 2));
  XE_ROUTE(token(Op::lhz, 18), token(Op::addi, 0));
  XE_ROUTE(token(Op::ld, 1), token(Op::ld, 1), token(Op::ld, 19));
  XE_ROUTE(token(Op::addi, 0), token(Op::addx, 10));
  XE_ROUTE(token(Op::addx, 10), token(Op::addi, 0));
  XE_ROUTE(token(Op::vor128, 0), token(Op::vor128, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::fmaddsx, 42), token(Op::bcx, 0));
  XE_ROUTE(token(Op::vsldoi, 0), token(Op::lvlx, 0));
  XE_ROUTE(token(Op::lfs, 1), token(Op::faddsx, 0));
  XE_ROUTE(token(Op::stvx, 0), token(Op::stvx, 0));
  XE_ROUTE(token(Op::fmaddsx, 1), token(Op::fmaddsx, 2));
  XE_ROUTE(token(Op::addi, 10), token(Op::lvlx, 0), token(Op::lvrx, 0),
           token(Op::vor, 0));
  XE_ROUTE(token(Op::fmaddsx, 42), token(Op::lfsx, 20), token(Op::stfs, 10));
  XE_ROUTE(token(Op::addi, 1), token(Op::lfs, 0), token(Op::fmaddsx, 42),
           token(Op::lfsx, 20));
  XE_ROUTE(token(Op::fmaddsx, 63), token(Op::stfs, 9), token(Op::stfs, 1),
           token(Op::addi, 10));
  XE_ROUTE(token(Op::lfs, 2), token(Op::fmaddsx, 42), token(Op::lfsx, 18),
           token(Op::stfs, 11));
  XE_ROUTE(token(Op::lfsx, 18), token(Op::stfs, 11), token(Op::fmaddsx, 63),
           token(Op::stfs, 9));
  XE_ROUTE(token(Op::stfs, 1), token(Op::addi, 10), token(Op::lfs, 2),
           token(Op::fmaddsx, 42));
  XE_ROUTE(token(Op::stfs, 9), token(Op::addi, 0), token(Op::addi, 0),
           token(Op::rlwinmx, 0));
  XE_ROUTE(token(Op::stfs, 9), token(Op::addi, 0), token(Op::fmaddsx, 42),
           token(Op::lfsx, 18));
  XE_ROUTE(token(Op::stfs, 9), token(Op::addi, 19), token(Op::fmaddsx, 42),
           token(Op::lfsx, 18));
  XE_ROUTE(token(Op::stfs, 9), token(Op::rlwinmx, 0), token(Op::addi, 1),
           token(Op::lfs, 0));
  XE_ROUTE(token(Op::stfs, 10), token(Op::fmaddsx, 63), token(Op::stfs, 9),
           token(Op::addi, 19));
  XE_ROUTE(token(Op::stfs, 10), token(Op::fmaddsx, 63), token(Op::stfs, 9),
           token(Op::rlwinmx, 0));
  XE_ROUTE(token(Op::faddsx, 0), token(Op::lfs, 1), token(Op::faddsx, 0));
  XE_ROUTE(token(Op::orx, 0), token(Op::orx, 0), token(Op::orx, 0),
           token(Op::orx, 0));
  XE_ROUTE(token(Op::orx, 0), token(Op::addi, 0));
  XE_ROUTE(token(Op::lfd, 1), token(Op::lfd, 1), token(Op::lfd, 1));
  XE_ROUTE(token(Op::vmsum4fp128, 0), token(Op::vmsum4fp128, 0),
           token(Op::lvx128, 3));
  XE_ROUTE(token(Op::addi, 11), token(Op::vmulfp128, 0));
  XE_ROUTE(token(Op::addi, 1), token(Op::addi, 1));
  XE_ROUTE(token(Op::fmaddsx, 1), token(Op::fmaddsx, 2), token(Op::lfs, 1),
           token(Op::fmaddsx, 2));
  XE_ROUTE(token(Op::lwzx, 2), token(Op::cmpl, 3));
  XE_ROUTE(token(Op::stvx128, 3), token(Op::addi, 11), token(Op::stvx128, 3),
           token(Op::addi, 11));
  XE_ROUTE(token(Op::rlwinmx, 0), token(Op::lwzx, 0));
  XE_ROUTE(token(Op::lwz, 0), token(Op::rlwinmx, 0));
  XE_ROUTE(token(Op::lwz, 0), token(Op::lfs, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::rlwinmx, 0), token(Op::rlwinmx, 0));
  XE_ROUTE(token(Op::stfs, 9), token(Op::rlwinmx, 20), token(Op::rlwinmx, 0),
           token(Op::rlwinmx, 0));
  XE_ROUTE(token(Op::vmrghw, 0), token(Op::vmrglw, 0),
           token(Op::vmsum4fp128, 0), token(Op::vmsum4fp128, 0));
  XE_ROUTE(token(Op::addi, 20), token(Op::rlwinmx, 10));
  XE_ROUTE(token(Op::fmaddsx, 9), token(Op::fmulsx, 2), token(Op::fmulsx, 5));
  XE_ROUTE(token(Op::rlwinmx, 10), token(Op::addi, 10), token(Op::rlwinmx, 10),
           token(Op::lwzx, 10));
  XE_ROUTE(token(Op::vmulfp128, 0), token(Op::vsel, 0));
  XE_ROUTE(token(Op::addi, 1), token(Op::lfs, 0), token(Op::fmaddsx, 42));
  XE_ROUTE(token(Op::vmaddfp, 0), token(Op::vmulfp128, 0));
  XE_ROUTE(token(Op::rlwinmx, 10), token(Op::addi, 0));
  XE_ROUTE(token(Op::addi, 1), token(Op::lvx128, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::addi, 0), token(Op::cmpl, 3),
           token(Op::bcx, 0));
  XE_ROUTE(token(Op::fmaddsx, 0), token(Op::faddsx, 0));
  XE_ROUTE(token(Op::fmaddsx, 2), token(Op::stfs, 0), token(Op::fmaddsx, 2),
           token(Op::stfs, 0));
  XE_ROUTE(token(Op::addi, 18), token(Op::lfs, 1), token(Op::stfs, 10));
  XE_ROUTE(token(Op::stvewx, 0), token(Op::stvewx, 0));
  XE_ROUTE(token(Op::vcmpeqfp, 0), token(Op::vmulfp128, 0));
  XE_ROUTE(token(Op::lfs, 1), token(Op::faddsx, 0), token(Op::lfs, 1));
  XE_ROUTE(token(Op::rlwinmx, 10), token(Op::rlwinmx, 0));
  XE_ROUTE(token(Op::vmrghw, 0), token(Op::lvx128, 3));
  XE_ROUTE(token(Op::addi, 0), token(Op::rlwinmx, 20));
  XE_ROUTE(token(Op::vor, 0), token(Op::vor, 0), token(Op::vor, 0));
  XE_ROUTE(token(Op::fmulsx, 20), token(Op::lfs, 1));
  XE_ROUTE(token(Op::fmaddsx, 1), token(Op::fmaddsx, 2), token(Op::stfs, 1),
           token(Op::fmaddsx, 2));
  XE_ROUTE(token(Op::stfs, 1), token(Op::fmaddsx, 2), token(Op::stfs, 1),
           token(Op::stfs, 1));
  XE_ROUTE(token(Op::lwzx, 0), token(Op::addi, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::lvx128, 0));
  XE_ROUTE(token(Op::lwz, 2), token(Op::mtspr, 0));
  XE_ROUTE(token(Op::stfs, 0), token(Op::fmaddsx, 2), token(Op::stfs, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::addi, 0), token(Op::bcx, 0));
  XE_ROUTE(token(Op::vnmsubfp, 0), token(Op::vmaddfp, 0),
           token(Op::vmulfp128, 0), token(Op::vsel, 0));
  XE_ROUTE(token(Op::rlwinmx, 2), token(Op::addi, 18));
  XE_ROUTE(token(Op::vmaddfp, 0), token(Op::vspltw128, 0));
  XE_ROUTE(token(Op::vmaddfp, 0), token(Op::lvx128, 1));
  XE_ROUTE(token(Op::lfs, 2), token(Op::lfs, 2), token(Op::fmulsx, 6));
  XE_ROUTE(token(Op::lvlx, 3), token(Op::vsldoi, 0));
  XE_ROUTE(token(Op::lwz, 0), token(Op::bcx, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::andx, 0));
  XE_ROUTE(token(Op::addi, 11), token(Op::addi, 2));
  XE_ROUTE(token(Op::rlwinmx, 0), token(Op::addi, 2));
  XE_ROUTE(token(Op::addi, 2), token(Op::rlwinmx, 10));
  XE_ROUTE(token(Op::rlwinmx, 20), token(Op::lfs, 1));
  XE_ROUTE(token(Op::fmulsx, 24), token(Op::lfs, 1), token(Op::fmulsx, 0),
           token(Op::lfs, 1));
  XE_ROUTE(token(Op::rlwinmx, 0), token(Op::cmp, 0), token(Op::bcx, 0));
  XE_ROUTE(token(Op::fmrx, 1), token(Op::fmulsx, 0), token(Op::lfs, 1),
           token(Op::fmulsx, 24));
  XE_ROUTE(token(Op::lfs, 1), token(Op::fmrx, 1), token(Op::fmulsx, 0),
           token(Op::lfs, 1));
  XE_ROUTE(token(Op::stvx, 3), token(Op::addi, 9));
  XE_ROUTE(token(Op::addi, 20), token(Op::bcx, 0));
  XE_ROUTE(token(Op::vrsqrtefp, 0), token(Op::vor, 0));
  XE_ROUTE(token(Op::fmaddsx, 18), token(Op::stfs, 20), token(Op::addi, 20),
           token(Op::bcx, 0));
  XE_ROUTE(token(Op::fmaddsx, 36), token(Op::fmaddsx, 24), token(Op::stfs, 20),
           token(Op::fmulsx, 0));
  XE_ROUTE(token(Op::fmulsx, 0), token(Op::addi, 0), token(Op::addi, 10),
           token(Op::cmpli, 0));
  XE_ROUTE(token(Op::fmulsx, 6), token(Op::fmaddsx, 12), token(Op::fmaddsx, 18),
           token(Op::stfs, 20));
  XE_ROUTE(token(Op::lwz, 18), token(Op::lwz, 9));
  XE_ROUTE(token(Op::lfs, 0), token(Op::addx, 0), token(Op::lfs, 0),
           token(Op::addx, 0));
  XE_ROUTE(token(Op::lvlx, 0), token(Op::lvrx, 0), token(Op::vor, 0));
  XE_ROUTE(token(Op::lhz, 0), token(Op::extshx, 0));
  XE_ROUTE(token(Op::lhz, 0), token(Op::lhz, 0));
  XE_ROUTE(token(Op::faddsx, 0), token(Op::stfs, 0));
  XE_ROUTE(token(Op::ld, 1), token(Op::lwz, 19), token(Op::mtspr, 2),
           token(Op::bclrx, 0));
  XE_ROUTE(token(Op::lfsx, 19), token(Op::stfs, 9), token(Op::fmaddsx, 63),
           token(Op::stfs, 9));
  XE_ROUTE(token(Op::stfs, 9), token(Op::fmaddsx, 42), token(Op::lfsx, 19),
           token(Op::stfs, 9));
  XE_ROUTE(token(Op::lfsx, 18), token(Op::stfs, 10), token(Op::fmaddsx, 63),
           token(Op::stfs, 11));
  XE_ROUTE(token(Op::lwz, 0), token(Op::lwz, 0), token(Op::rlwinmx, 0));
  XE_ROUTE(token(Op::lwz, 0), token(Op::orx, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::cmpi, 0));
  XE_ROUTE(token(Op::lfs, 10), token(Op::stfs, 11));
  XE_ROUTE(token(Op::lwz, 1), token(Op::rlwinmx, 0));
  XE_ROUTE(token(Op::fmulsx, 0), token(Op::stfs, 0));
  XE_ROUTE(token(Op::lfs, 10), token(Op::lfs, 2));
  XE_ROUTE(token(Op::rlwinmx, 10), token(Op::addi, 10), token(Op::rlwinmx, 10));
  XE_ROUTE(token(Op::lhz, 0), token(Op::extshx, 2));
  XE_ROUTE(token(Op::extshx, 20), token(Op::cmpi, 2), token(Op::bcx, 0));
  XE_ROUTE(token(Op::stfs, 9), token(Op::addi, 0), token(Op::fmaddsx, 42),
           token(Op::bcx, 0));
  XE_ROUTE(token(Op::addi, 10), token(Op::addi, 0), token(Op::cmpli, 1));
  XE_ROUTE(token(Op::addi, 0), token(Op::cmpi, 0), token(Op::bcx, 0));
  XE_ROUTE(token(Op::addx, 0), token(Op::bcx, 0));
  XE_ROUTE(token(Op::lfs, 10), token(Op::lfs, 19));
  XE_ROUTE(token(Op::lwz, 0), token(Op::cmpli, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::addi, 0), token(Op::cmp, 0));
  XE_ROUTE(token(Op::rldiclx, 9), token(Op::addi, 20));
  XE_ROUTE(token(Op::stvx128, 3), token(Op::addi, 11), token(Op::stvx128, 3));
  XE_ROUTE(token(Op::fmaddsx, 2), token(Op::stfs, 0), token(Op::fmaddsx, 2));
  XE_ROUTE(token(Op::addi, 11), token(Op::stvx128, 3));
  XE_ROUTE(token(Op::addi, 1), token(Op::lfs, 0));
  XE_ROUTE(token(Op::andx, 0), token(Op::cmpi, 0), token(Op::bcx, 0));
  XE_ROUTE(token(Op::lfsx, 0), token(Op::fmaddsx, 1), token(Op::fmaddsx, 2),
           token(Op::stfs, 1));
  XE_ROUTE(token(Op::stfs, 0), token(Op::lfsx, 0), token(Op::rlwinmx, 0),
           token(Op::fmaddsx, 1));
  XE_ROUTE(token(Op::rlwinmx, 0), token(Op::lfs, 1), token(Op::rlwinmx, 2),
           token(Op::lfs, 1));
  XE_ROUTE(token(Op::slwx, 3), token(Op::andx, 0), token(Op::cmpi, 0),
           token(Op::bcx, 0));
  XE_ROUTE(token(Op::vor128, 0), token(Op::vor128, 0), token(Op::vor128, 0),
           token(Op::vor128, 0));
  XE_ROUTE(token(Op::vor, 0), token(Op::bcx, 0));
  XE_ROUTE(token(Op::addi, 9), token(Op::addi, 18), token(Op::rlwinmx, 10));
  XE_ROUTE(token(Op::addi, 0), token(Op::addi, 0), token(Op::cmp, 0),
           token(Op::bcx, 0));
  XE_ROUTE(token(Op::lwz, 9), token(Op::lwz, 0));
  XE_ROUTE(token(Op::addi, 2), token(Op::fmaddsx, 1), token(Op::rlwinmx, 0),
           token(Op::stfs, 0));
  XE_ROUTE(token(Op::addi, 10), token(Op::stfsu, 0), token(Op::fmrx, 0),
           token(Op::bcx, 0));
  XE_ROUTE(token(Op::fmaddsx, 1), token(Op::stfs, 0), token(Op::addi, 2),
           token(Op::lfsx, 0));
  XE_ROUTE(token(Op::lfs, 1), token(Op::addi, 2), token(Op::lfs, 1),
           token(Op::lfsx, 0));
  XE_ROUTE(token(Op::lfs, 1), token(Op::fmaddsx, 2), token(Op::stfs, 0),
           token(Op::lfsx, 0));
  XE_ROUTE(token(Op::lfs, 1), token(Op::rlwinmx, 2), token(Op::lfs, 1),
           token(Op::addi, 2));
  XE_ROUTE(token(Op::stfs, 1), token(Op::stfs, 1), token(Op::addi, 20),
           token(Op::stfs, 1));
  XE_ROUTE(token(Op::stfsu, 0), token(Op::fmrx, 0), token(Op::bcx, 0));
  XE_ROUTE(token(Op::vmrglw, 0), token(Op::vmsum4fp128, 0),
           token(Op::vmsum4fp128, 0));
  XE_ROUTE(token(Op::addi, 10), token(Op::rlwinmx, 10), token(Op::lwzx, 10));
  XE_ROUTE(token(Op::addi, 18), token(Op::lfs, 1));
  XE_ROUTE(token(Op::fmulsx, 2), token(Op::fmulsx, 5));
  XE_ROUTE(token(Op::addi, 10), token(Op::addi, 0), token(Op::cmpli, 1),
           token(Op::bcx, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::dcbt, 0));
  XE_ROUTE(token(Op::lfd, 1), token(Op::lfd, 1));
  XE_ROUTE(token(Op::lfs, 10), token(Op::lfs, 0));
  XE_ROUTE(token(Op::addi, 9), token(Op::addi, 0));
  XE_ROUTE(token(Op::vmrghw, 0), token(Op::vmrglw, 0),
           token(Op::vmsum4fp128, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::stw, 9));
  XE_ROUTE(token(Op::lvx128, 0), token(Op::vmaddfp, 0), token(Op::vmaddfp, 0));
  XE_ROUTE(token(Op::rlwinmx, 20), token(Op::rlwinmx, 0),
           token(Op::rlwinmx, 0));
  XE_ROUTE(token(Op::lvlx128, 1), token(Op::vsldoi128, 0),
           token(Op::vsldoi128, 0), token(Op::bcx, 0));
  XE_ROUTE(token(Op::vmulfp128, 0), token(Op::vmaddfp, 0));
  XE_ROUTE(token(Op::stvx, 0), token(Op::addi, 0));
  XE_ROUTE(token(Op::vmsum4fp128, 0), token(Op::vmsum4fp128, 0),
           token(Op::lvx128, 3), token(Op::vmsum4fp128, 0));
  XE_ROUTE(token(Op::vmaddfp, 0), token(Op::lvx128, 0), token(Op::vmaddfp, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::cmpli, 1));
  XE_ROUTE(token(Op::lvx128, 0), token(Op::addi, 1), token(Op::lvx128, 0));
  XE_ROUTE(token(Op::lwz, 0), token(Op::cmpl, 0));
  XE_ROUTE(token(Op::rlwinmx, 0), token(Op::cmpli, 0));
  XE_ROUTE(token(Op::stw, 1), token(Op::bclrx, 0));
  XE_ROUTE(token(Op::addi, 1), token(Op::lvx128, 0), token(Op::addi, 1));
  XE_ROUTE(token(Op::addi, 1), token(Op::lvx128, 0), token(Op::addi, 1),
           token(Op::lvx128, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::cmp, 0));
  XE_ROUTE(token(Op::addi, 10), token(Op::cmpli, 0));
  XE_ROUTE(token(Op::addi, 9), token(Op::addi, 0), token(Op::rlwinmx, 10));
  XE_ROUTE(token(Op::addi, 20), token(Op::addi, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::rlwinmx, 2));
  XE_ROUTE(token(Op::faddsx, 0), token(Op::lfs, 1));
  XE_ROUTE(token(Op::vmulfp128, 0), token(Op::stvx, 3));
  XE_ROUTE(token(Op::lvx128, 0), token(Op::vmulfp128, 0));
  XE_ROUTE(token(Op::fmaddsx, 63), token(Op::stfs, 11));
  XE_ROUTE(token(Op::fmulsx, 15), token(Op::stfsx, 12), token(Op::fmulsx, 15),
           token(Op::stfsx, 12));
  XE_ROUTE(token(Op::lbz, 9), token(Op::andx, 10), token(Op::cmpli, 1),
           token(Op::bcx, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::addi, 0), token(Op::cmpli, 0));
  XE_ROUTE(token(Op::stfs, 0), token(Op::lfsx, 2));
  XE_ROUTE(token(Op::stw, 1), token(Op::stw, 1));
  XE_ROUTE(token(Op::stfs, 9), token(Op::rlwinmx, 20));
  XE_ROUTE(token(Op::lfs, 0), token(Op::stfsx, 3), token(Op::lwz, 0));
  XE_ROUTE(token(Op::vmulfp128, 0), token(Op::lvx128, 0),
           token(Op::vmulfp128, 0));
  XE_ROUTE(token(Op::vmulfp128, 0), token(Op::vnmsubfp, 0),
           token(Op::vmaddfp, 0));
  XE_ROUTE(token(Op::lwz, 9), token(Op::cmpl, 7), token(Op::bcx, 0));
  XE_ROUTE(token(Op::stw, 9), token(Op::bcx, 0));
  XE_ROUTE(token(Op::rlwinmx, 2), token(Op::lwzx, 0));
  XE_ROUTE(token(Op::lwz, 2), token(Op::lwz, 2), token(Op::lwz, 2));
  XE_ROUTE(token(Op::lvx128, 3), token(Op::addi, 11), token(Op::lvx128, 3),
           token(Op::addi, 11));
  XE_ROUTE(token(Op::addi, 10), token(Op::rlwinmx, 20));
  XE_ROUTE(token(Op::lvrx, 0), token(Op::vor, 0));
  XE_ROUTE(token(Op::rlwinmx, 0), token(Op::cmpl, 0));
  XE_ROUTE(token(Op::dcbt, 0), token(Op::addi, 0), token(Op::dcbt, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::addicx, 0));
  XE_ROUTE(token(Op::stfs, 1), token(Op::stfs, 1));
  XE_ROUTE(token(Op::ld, 1), token(Op::ld, 19));
  XE_ROUTE(token(Op::lfs, 0), token(Op::lfs, 0));
  XE_ROUTE(token(Op::lvx128, 0), token(Op::lvx128, 0));
  XE_ROUTE(token(Op::lfs, 1), token(Op::stfs, 10));
  XE_ROUTE(token(Op::lwz, 1), token(Op::lwz, 1), token(Op::lwz, 1));
  XE_ROUTE(token(Op::addi, 0), token(Op::vmaddfp, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::rlwinmx, 1));
  XE_ROUTE(token(Op::addi, 1), token(Op::addi, 1), token(Op::addi, 1));
  XE_ROUTE(token(Op::fmaddsx, 33), token(Op::lfsx, 18));
  XE_ROUTE(token(Op::lwz, 0), token(Op::lfs, 0), token(Op::lwz, 0));
  XE_ROUTE(token(Op::slwx, 24), token(Op::andx, 14), token(Op::cmpli, 1),
           token(Op::bcx, 0));
  XE_ROUTE(token(Op::rlwinmx, 10), token(Op::lwzx, 10));
  XE_ROUTE(token(Op::lfs, 2), token(Op::addi, 19), token(Op::stfs, 1));
  XE_ROUTE(token(Op::addx, 24), token(Op::rlwinmx, 10), token(Op::addx, 10),
           token(Op::lvlx128, 3));
  XE_ROUTE(token(Op::lhz, 9), token(Op::rlwinmx, 19), token(Op::rlwinmx, 10));
  XE_ROUTE(token(Op::vspltw128, 0), token(Op::vmulfp128, 0));
  XE_ROUTE(token(Op::lfs, 0), token(Op::lfs, 1));
  XE_ROUTE(token(Op::lvx128, 3), token(Op::vmsum4fp128, 0));
  XE_ROUTE(token(Op::orx, 4), token(Op::orx, 4));
  XE_ROUTE(token(Op::lfs, 1), token(Op::fmulsx, 24), token(Op::lfs, 1));
  XE_ROUTE(token(Op::lvx128, 3), token(Op::addi, 11), token(Op::vmrghw, 0),
           token(Op::vmrglw, 0));
  XE_ROUTE(token(Op::vmrghw, 0), token(Op::lvx128, 3), token(Op::vmrglw, 0),
           token(Op::addi, 11));
  XE_ROUTE(token(Op::vmsum4fp128, 0), token(Op::lvx128, 3),
           token(Op::vmsum4fp128, 0), token(Op::addi, 11));
  XE_ROUTE(token(Op::vmsum4fp128, 0), token(Op::vmrghw, 0),
           token(Op::vmsum4fp128, 0), token(Op::vmrghw, 0));
  XE_ROUTE(token(Op::addicx, 0), token(Op::addi, 0), token(Op::addi, 0),
           token(Op::bcx, 0));
  XE_ROUTE(token(Op::fmulsx, 0), token(Op::lfs, 1), token(Op::fmulsx, 24));
  XE_ROUTE(token(Op::lfs, 1), token(Op::fmrx, 1), token(Op::fmulsx, 0));
  XE_ROUTE(token(Op::stw, 1), token(Op::stw, 1), token(Op::stw, 1));
  XE_ROUTE(token(Op::vmsum4fp128, 0), token(Op::lvx128, 3));
  XE_ROUTE(token(Op::addi, 0), token(Op::stvx, 0));
  XE_ROUTE(token(Op::vmaddfp, 0), token(Op::vmaddfp, 0), token(Op::lvx128, 0),
           token(Op::vmaddfp, 0));
  XE_ROUTE(token(Op::lhz, 9), token(Op::addi, 0));
  XE_ROUTE(token(Op::vmsum3fp128, 0), token(Op::vrsqrtefp, 0),
           token(Op::vor, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::cmp, 1), token(Op::bcx, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::lfs, 2));
  XE_ROUTE(token(Op::lfs, 2), token(Op::addi, 0), token(Op::lfs, 2));
  XE_ROUTE(token(Op::rlwinmx, 10), token(Op::lfs, 2), token(Op::rlwinmx, 0));
  XE_ROUTE(token(Op::lvx128, 0), token(Op::addi, 1));
  XE_ROUTE(token(Op::fmulsx, 15), token(Op::stfsx, 12), token(Op::fmulsx, 15));
  XE_ROUTE(token(Op::rlwinmx, 1), token(Op::lwzx, 0));
  XE_ROUTE(token(Op::rlwinmx, 0), token(Op::addi, 1));
  XE_ROUTE(token(Op::lwz, 1), token(Op::rlwinmx, 0), token(Op::lwz, 1));
  XE_ROUTE(token(Op::stfs, 0), token(Op::fmaddsx, 2));
  XE_ROUTE(token(Op::lwz, 9), token(Op::lfs, 0), token(Op::stfsx, 3),
           token(Op::lwz, 0));
  XE_ROUTE(token(Op::stvx, 0), token(Op::stvx, 0), token(Op::bcx, 0));
  XE_ROUTE(token(Op::lfs, 2), token(Op::rlwinmx, 0));
  XE_ROUTE(token(Op::addi, 11), token(Op::stvx128, 3), token(Op::addi, 11),
           token(Op::stvx128, 3));
  XE_ROUTE(token(Op::addi, 0), token(Op::cmpli, 1), token(Op::bcx, 0));
  XE_ROUTE(token(Op::vmulfp128, 0), token(Op::stvx, 3), token(Op::addi, 11),
           token(Op::vmulfp128, 0));
  XE_ROUTE(token(Op::lfs, 1), token(Op::rlwinmx, 2), token(Op::lfs, 1));
  XE_ROUTE(token(Op::orx, 0), token(Op::rlwinmx, 10), token(Op::cmpli, 1),
           token(Op::bcx, 0));
  XE_ROUTE(token(Op::fmaddsx, 27), token(Op::stfs, 1));
  XE_ROUTE(token(Op::vmulfp128, 0), token(Op::lvx128, 0));
  XE_ROUTE(token(Op::lfs, 1), token(Op::lfs, 1), token(Op::lfs, 1),
           token(Op::lfs, 1));
  XE_ROUTE(token(Op::addi, 0), token(Op::cmp, 0), token(Op::bcx, 0));
  XE_ROUTE(token(Op::lfs, 2), token(Op::fmulsx, 3));
  XE_ROUTE(token(Op::addi, 0), token(Op::lvx128, 0), token(Op::addi, 0));
  XE_ROUTE(token(Op::stw, 9), token(Op::bx, 0));
  XE_ROUTE(token(Op::stvx, 0), token(Op::bcx, 0));
  XE_ROUTE(token(Op::vmulfp128, 0), token(Op::vcmpeqfp, 0),
           token(Op::vmulfp128, 0));
  XE_ROUTE(token(Op::dcbt, 0), token(Op::addi, 0));
  XE_ROUTE(token(Op::vmaddfp, 0), token(Op::vmaddfp, 0), token(Op::lvx128, 0));
  XE_ROUTE(token(Op::fmulsx, 3), token(Op::lfs, 19));
  XE_ROUTE(token(Op::addi, 1), token(Op::vor, 0), token(Op::addi, 2),
           token(Op::vor, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::lwz, 1));
  XE_ROUTE(token(Op::lfs, 1), token(Op::fmaddsx, 2));
  XE_ROUTE(token(Op::lwz, 0), token(Op::rlwinmx, 18));
  XE_ROUTE(token(Op::lvx128, 0), token(Op::addi, 1), token(Op::lvx128, 0),
           token(Op::addi, 1));
  XE_ROUTE(token(Op::lfsx, 5), token(Op::lwz, 18));
  XE_ROUTE(token(Op::vor, 0), token(Op::vor, 0), token(Op::vor, 0),
           token(Op::vor, 0));
  XE_ROUTE(token(Op::vnmsubfp, 0), token(Op::vmaddfp, 0));
  XE_ROUTE(token(Op::rlwinmx, 2), token(Op::addi, 0));
  XE_ROUTE(token(Op::addi, 19), token(Op::stfs, 1));
  XE_ROUTE(token(Op::lfs, 0), token(Op::addx, 0));
  XE_ROUTE(token(Op::fmulsx, 6), token(Op::lfs, 0));
  XE_ROUTE(token(Op::vmaddfp, 0), token(Op::vmaddfp, 0), token(Op::vmaddfp, 0),
           token(Op::vperm128, 0));
  XE_ROUTE(token(Op::lfs, 18), token(Op::lfs, 2));
  XE_ROUTE(token(Op::addx, 10), token(Op::lvlx128, 3), token(Op::lvlx128, 1));
  XE_ROUTE(token(Op::vsldoi128, 0), token(Op::vsldoi128, 0), token(Op::bcx, 0));
  XE_ROUTE(token(Op::stvx, 0), token(Op::addi, 1));
  XE_ROUTE(token(Op::stvx128, 0), token(Op::stvx128, 0));
  XE_ROUTE(token(Op::lfs, 0), token(Op::lfs, 2));
  XE_ROUTE(token(Op::andx, 10), token(Op::cmpli, 1), token(Op::bcx, 0));
  XE_ROUTE(token(Op::vmulfp128, 0), token(Op::vnmsubfp, 0));
  XE_ROUTE(token(Op::fmulsx, 0), token(Op::fmulsx, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::lwzx, 0));
  XE_ROUTE(token(Op::vmsum4fp128, 0), token(Op::lvx128, 0),
           token(Op::vmsum4fp128, 0));
  XE_ROUTE(token(Op::vmaddfp, 0), token(Op::lvx128, 3));
  XE_ROUTE(token(Op::lfs, 19), token(Op::fmulsx, 6));
  XE_ROUTE(token(Op::lfs, 10), token(Op::fmulsx, 3));
  XE_ROUTE(token(Op::lvx128, 3), token(Op::vmaddfp, 0), token(Op::vmaddfp, 0));
  XE_ROUTE(token(Op::fmulsx, 3), token(Op::lfs, 0));
  XE_ROUTE(token(Op::lfs, 2), token(Op::fmulsx, 6));
  XE_ROUTE(token(Op::lwz, 1), token(Op::stw, 1));
  XE_ROUTE(token(Op::fmulsx, 6), token(Op::lfs, 2));
  XE_ROUTE(token(Op::stfs, 0), token(Op::bclrx, 0));
  XE_ROUTE(token(Op::addi, 0), token(Op::orx, 0));
  XE_ROUTE(token(Op::vmaddfp, 0), token(Op::stvx128, 1));
  XE_ROUTE(token(Op::vmaddfp, 0), token(Op::vmaddfp, 0),
           token(Op::vperm128, 0));
  XE_ROUTE(token(Op::lfs, 2), token(Op::lfs, 1), token(Op::lfs, 2),
           token(Op::lfs, 1));
  XE_ROUTE(token(Op::vmaddfp, 0), token(Op::stvx128, 0));
  XE_ROUTE(token(Op::lvx128, 3), token(Op::addi, 11), token(Op::lvx128, 3));
  XE_ROUTE(token(Op::addi, 0), token(Op::lvx128, 3));
  XE_ROUTE(token(Op::addi, 0), token(Op::lbz, 9));
  XE_ROUTE(token(Op::addi, 20), token(Op::rlwinmx, 20));
  XE_ROUTE(token(Op::frspx, 0), token(Op::fmulsx, 0), token(Op::stfs, 0));
  XE_ROUTE(token(Op::vmsum4fp128, 0), token(Op::addi, 11),
           token(Op::vmsum4fp128, 0));
  XE_ROUTE(token(Op::addi, 11), token(Op::vmulfp128, 0),
           token(Op::vmulfp128, 0));
  XE_ROUTE(token(Op::lfs, 0), token(Op::lwz, 0));
  XE_ROUTE(token(Op::addi, 11), token(Op::lvx128, 3), token(Op::addi, 11));
  XE_ROUTE(token(Op::addi, 0), token(Op::addi, 0), token(Op::lwz, 1));
  XE_ROUTE(token(Op::addi, 0), token(Op::addi, 0), token(Op::cmpli, 0),
           token(Op::bcx, 0));
  XE_ROUTE(token(Op::fmaddsx, 1), token(Op::rlwinmx, 0));
  XE_ROUTE(token(Op::fmrx, 0), token(Op::bcx, 0));
  XE_ROUTE(token(Op::lvlx, 0), token(Op::lvrx, 0));
  XE_ROUTE(token(Op::lwz, 1), token(Op::addi, 0));
  XE_ROUTE(token(Op::vmsum3fp128, 0), token(Op::vrsqrtefp, 0));
  XE_ROUTE(token(Op::stw, 2), token(Op::stw, 2));
  XE_ROUTE(token(Op::dcbt, 0), token(Op::dcbt, 0));
  XE_ROUTE(token(Op::addi, 2), token(Op::addi, 2));
  XE_ROUTE(token(Op::lvx128, 0), token(Op::vmaddfp, 0), token(Op::lvx128, 0));
  XE_ROUTE(token(Op::vmulfp128, 0), token(Op::vmaddfp, 0),
           token(Op::vmaddfp, 0), token(Op::vmaddfp, 0));
  XE_ROUTE(token(Op::fmaddsx, 12), token(Op::fmaddsx, 12));
  XE_ROUTE(token(Op::vmaddfp, 0), token(Op::vmaddfp, 0),
           token(Op::vmulfp128, 0));
  XE_ROUTE(token(Op::rlwinmx, 10), token(Op::addi, 10));
  XE_ROUTE(token(Op::vmaddfp, 0), token(Op::lvx128, 0), token(Op::vmaddfp, 0),
           token(Op::vmaddfp, 0));
  XE_ROUTE(token(Op::lvx128, 3), token(Op::vmaddfp, 0));
  XE_ROUTE(token(Op::fmaddsx, 0), token(Op::lfs, 1), token(Op::fmaddsx, 0));
  XE_ROUTE(token(Op::fmulsx, 15), token(Op::stfsx, 12));
  XE_ROUTE(token(Op::addicx, 0), token(Op::addi, 10));
  XE_ROUTE(token(Op::stvx, 3), token(Op::addi, 11), token(Op::vmulfp128, 0),
           token(Op::vmulfp128, 0));
  XE_ROUTE(token(Op::stwu, 10), token(Op::orx, 0), token(Op::orx, 0));
  XE_ROUTE(token(Op::vmrghw, 0), token(Op::vmsum4fp128, 0),
           token(Op::vmrghw, 0), token(Op::vmsum4fp128, 0));
  XE_ROUTE(token(Op::rlwinmx, 0), token(Op::lwz, 1));
  XE_ROUTE(token(Op::lwz, 0), token(Op::cmpli, 0), token(Op::bcx, 0));
  XE_ROUTE(token(Op::stvx, 0), token(Op::stvx, 0), token(Op::stvx, 0));
  XE_ROUTE(token(Op::rlwinmx, 1), token(Op::lfs, 0));
  XE_ROUTE(token(Op::addi, 9), token(Op::orx, 0), token(Op::orx, 0));
  XE_ROUTE(token(Op::stfs, 0), token(Op::lwz, 9));
#undef XE_ROUTE
  return result;
}
inline Step packed(uint64_t key, const Node* p, unsigned count) {
  static constexpr auto index = make_index();
  for (unsigned i = home(key); index[i].key; i = (i + 1) & 2047) {
    if (index[i].key == key) {
      auto normal = index[i].fn;
      auto typed = index[i].typed;
      if (normal == typed) {
        return normal;
      }
      for (unsigned j = 0; j < count; ++j) {
        auto op = Op(((key >> (16 * j) & 65535) - 1) / 128);
        if (normal_math(op) && p[j].imm != 15) {
          return normal;
        }
      }
      return typed;
    }
  }
  return nullptr;
}
// Evaluate a short group in its original order with a single range test.
// The decoder has verified the register routes, base and displacements.
// A failed check leaves every operation untouched for the normal decoder.
template <Op op>
constexpr unsigned access_size =
    (op == Op::ld || op == Op::std)                     ? 8
    : (op == Op::lhz || op == Op::lha || op == Op::sth) ? 2
    : (op == Op::lbz || op == Op::stb)                  ? 1
                                                        : 4;

template <Op op, unsigned route, unsigned count>
__attribute__((noinline)) XE_INTERP_TAIL uint64_t
range_step(Context* c, DispatchCache* cache, const Node* p, uint32_t ra, Gprs g,
           Fprs f, Mapping map) {
  constexpr bool store = op == Op::std || op == Op::stw || op == Op::stfs ||
                         op == Op::stb || op == Op::sth;
  constexpr unsigned bytes = access_size<op>;
  constexpr unsigned width = count * bytes;
  uint32_t ea = uint32_t(gr<route>(c, g, p->x)) + p->imm;
  if ((ea & 4095) > 4096 - width || may_be_mmio(ea) ||
      (store && ea >= 0x80000000u && ea < 0x90000000u)) {
    return leave(c, p, g, f, p->pc);
  }
  auto* begin = map.translate(c, ea);
  const auto* next = p + count;
  auto handler = next->fn;
#pragma clang loop unroll(full)
  for (unsigned i = 0; i < count; ++i) {
    auto* addr = begin + i * bytes;
    const auto d = p[i].d;
    if constexpr (op == Op::ld) {
      c->r[d] = load_ram<uint64_t>(addr);
    }
    if constexpr (op == Op::lwz) {
      c->r[d] = load_ram<uint32_t>(addr);
    }
    if constexpr (op == Op::lbz) {
      c->r[d] = load_ram<uint8_t>(addr);
    }
    if constexpr (op == Op::lhz) {
      c->r[d] = load_ram<uint16_t>(addr);
    }
    if constexpr (op == Op::lha) {
      c->r[d] = int16_t(load_ram<uint16_t>(addr));
    }
    if constexpr (op == Op::lfs) {
      c->f[d] = std::bit_cast<float>(load_ram<uint32_t>(addr));
    }
    if constexpr (op == Op::std) {
      store_ram(addr, c->r[d]);
    }
    if constexpr (op == Op::stw) {
      store_ram(addr, uint32_t(c->r[d]));
    }
    if constexpr (op == Op::sth) {
      store_ram(addr, uint16_t(c->r[d]));
    }
    if constexpr (op == Op::stb) {
      store_ram(addr, uint8_t(c->r[d]));
    }
    if constexpr (op == Op::stfs) {
      store_ram(addr, std::bit_cast<uint32_t>(float(c->f[d])));
    }
  }
  [[clang::musttail]] return handler(c, cache, next, ra, g, f, map);
}

template <Op op, unsigned route>
Step range_handler(unsigned length) {
  switch (length) {
    case 8:
      return range_step<op, route, 8>;
    case 6:
      return range_step<op, route, 6>;
    case 4:
      return range_step<op, route, 4>;
    case 3:
      return range_step<op, route, 3>;
    default:
      return range_step<op, route, 2>;
  }
}

// A tag below three requires the data register to be in Context. Consult
// the original operands even if optimize() chose a handler for a suffix.
template <Op op>
inline void plan_range(Node* nodes, const uint16_t* ids, unsigned remaining,
                       uint16_t* cost, unsigned route) {
  const auto& start = nodes[0];
  if (!start.x) {
    return;  // literal zero bases stay on the ordinary path
  }
  constexpr bool writes_base = op == Op::ld || op == Op::lwz || op == Op::lhz ||
                               op == Op::lha || op == Op::lbz;
  unsigned chosen = 0;
  for (unsigned k = 1; k < 8 && k < remaining; ++k) {
    if ((writes_base && nodes[k - 1].d == start.x) || ids[k] != ids[0] ||
        nodes[k].x != start.x ||
        nodes[k].imm != start.imm + k * access_size<op>) {
      break;
    }
    unsigned n = k + 1;
    if (n == 5 || n == 7 || 1 + cost[n] > cost[0]) {
      continue;
    }
    chosen = n;
    cost[0] = 1 + cost[n];
  }
  if (chosen) {
    nodes[0].fn = route == 1   ? range_handler<op, 1>(chosen)
                  : route == 2 ? range_handler<op, 2>(chosen)
                               : range_handler<op, 0>(chosen);
  }
}
__attribute__((noinline)) void plan_memory(Node* nodes, const uint16_t* ids,
                                           unsigned remaining, uint16_t* cost) {
  const unsigned route = (ids[0] - 1) % 128;
  if (route >= 3 || remaining < 2 || ids[1] != ids[0]) {
    return;
  }
  switch (Op((ids[0] - 1) / 128)) {
#define XE_SIMPLE_RUN(x)                                   \
  case Op::x:                                              \
    plan_range<Op::x>(nodes, ids, remaining, cost, route); \
    break
    XE_SIMPLE_RUN(ld);
    XE_SIMPLE_RUN(std);
    XE_SIMPLE_RUN(lwz);
    XE_SIMPLE_RUN(stw);
    XE_SIMPLE_RUN(lfs);
    XE_SIMPLE_RUN(stfs);
    XE_SIMPLE_RUN(lhz);
    XE_SIMPLE_RUN(lha);
    XE_SIMPLE_RUN(lbz);
    XE_SIMPLE_RUN(stb);
    XE_SIMPLE_RUN(sth);
#undef XE_SIMPLE_RUN
    default:
      break;
  }
}

// Share decoded operands only within a straight-line run. None of these
// instructions access guest RAM or exit between the checked boundaries.
inline VectorFields fields(const Node& n) {
  return std::bit_cast<VectorFields>(n.imm);
}

template <unsigned count, bool merge>
__attribute__((noinline)) XE_INTERP_TAIL uint64_t dots(Context* c,
                                                       DispatchCache* cache,
                                                       const Node* p,
                                                       uint32_t ra, Gprs g,
                                                       Fprs f, Mapping map) {
  const auto* next = p + count + (merge ? 3 : 0);
  auto handler = next->fn;
  bool njm = (c->vscr_vec.u32[3] & 0x10000) != 0;
  // Capture the common operand once. Admission proves that no earlier
  // output changes it. Keep the original binary64 dot reduction, including
  // its truncation and non-finite handling, for every result.
  const auto common = c->v[fields(p[0]).a];
  vec128_t values[count];
#pragma clang loop unroll(full)
  for (unsigned i = 0; i < count; ++i) {
    auto v = fields(p[i]);
    vector_dot(values[i], Op::vmsum4fp128, common, c->v[v.b], njm);
    c->v[v.d] = values[i];
  }
  if constexpr (merge) {
    static_assert(count == 4);
    const auto first =
        vzip1q_u32(vld1q_u32(values[0].u32), vld1q_u32(values[2].u32));
    const auto second =
        vzip1q_u32(vld1q_u32(values[1].u32), vld1q_u32(values[3].u32));
    const auto last = vzip1q_u32(first, second);
    if (fields(p[4]).d != fields(p[6]).d) {
      vst1q_u32(c->v[fields(p[4]).d].u32, first);
    }
    if (fields(p[5]).d != fields(p[6]).d) {
      vst1q_u32(c->v[fields(p[5]).d].u32, second);
    }
    vst1q_u32(c->v[fields(p[6]).d].u32, last);
  }
  [[clang::musttail]] return handler(c, cache, next, ra, g, f, map);
}

template <unsigned count>
__attribute__((noinline)) XE_INTERP_TAIL uint64_t
interleave(Context* c, DispatchCache* cache, const Node* p, uint32_t ra, Gprs g,
           Fprs f, Mapping map) {
  auto* next = p + count;
  auto handler = next->fn;
#pragma clang loop unroll(full)
  for (unsigned i = 0; i < count; i += 2) {
    auto key = fields(p[i]);
    auto a = vld1q_u32(c->v[key.a].u32), b = vld1q_u32(c->v[key.b].u32);
    vst1q_u32(c->v[key.d].u32, vzip1q_u32(a, b));
    vst1q_u32(c->v[fields(p[i + 1]).d].u32, vzip2q_u32(a, b));
  }
  [[clang::musttail]] return handler(c, cache, next, ra, g, f, map);
}

inline bool join_dots(const Node* p, const uint16_t* ids) {
  for (unsigned i = 4; i < 7; ++i) {
    if (ids[i] != token(Op::vmrghw, 0)) {
      return false;
    }
  }
  // Each read must observe the indicated producer, even if registers
  // were reused. Both halves feed the final interleave.
  auto live = [&](unsigned from, unsigned until) {
    for (unsigned j = from + 1; j < until; ++j) {
      if (fields(p[j]).d == fields(p[from]).d) {
        return false;
      }
    }
    return true;
  };
  auto merge = [&](unsigned dest, unsigned x, unsigned y) {
    return fields(p[dest]).a == fields(p[x]).d &&
           fields(p[dest]).b == fields(p[y]).d && live(x, dest) &&
           live(y, dest);
  };
  return merge(4, 0, 2) && merge(5, 1, 3) && merge(6, 4, 5);
}

inline void vector_runs(Node* p, const uint16_t* ids, unsigned remaining,
                        uint16_t* cost) {
  auto choose = [&](unsigned length, Step fn) {
    if (cost[length] + 1 <= cost[0]) {
      p->fn = fn;
      cost[0] = cost[length] + 1;
    }
  };
  if (ids[0] == token(Op::vmsum4fp128, 0)) {
    auto shared = fields(p[0]).a;
    for (unsigned i = 1; i < 4 && i < remaining; ++i) {
      if (ids[i] != ids[0] || fields(p[i]).a != shared ||
          fields(p[i - 1]).d == shared) {
        break;
      }
      if (i == 1) {
        choose(2, dots<2, false>);
      }
      if (i == 2) {
        choose(3, dots<3, false>);
      }
      if (i == 3) {
        choose(4, dots<4, false>);
        if (remaining >= 7 && join_dots(p, ids)) {
          choose(7, dots<4, true>);
        }
      }
    }
  } else if (ids[0] == token(Op::vmrghw, 0)) {
    for (unsigned i = 0; i < 4 && i + 1 < remaining; i += 2) {
      if (ids[i] != ids[0] || ids[i + 1] != token(Op::vmrglw, 0)) {
        break;
      }
      auto x = fields(p[i]), y = fields(p[i + 1]);
      if (x.a != y.a || x.b != y.b || x.d == y.a || x.d == y.b) {
        break;
      }
      choose(i + 2, i == 0 ? interleave<2> : interleave<4>);
    }
  }
}

// Minimize dispatches from each node to the next guard. A single
// operation is always legal, including at the final node of a trace.
__attribute__((noinline)) void optimize(TracePlan& t, const uint16_t* ids,
                                        unsigned n) {
  auto* steps = t.steps;
  uint16_t cost[TracePlan::limit + TracePlan::branches + 2];
  cost[n] = 0;
  for (unsigned i = n; i--;) {
    cost[i] = 1 + cost[i + 1];
    if (!ids[i]) {
      continue;
    }
    // A fused compare already includes the next conditional branch.
    // Do not replace it with a packet saving no dispatches.
    if (i + 1 < n && ids[i + 1] == token(Op::bcx, 0) &&
        (steps[i + 1].word & 0xfe800003u) == 0x40800000u) {
      Op code = Op((ids[i] - 1) / 128);
      if (code == Op::cmp || code == Op::cmpl || code == Op::cmpi ||
          code == Op::cmpli || code == Op::fcmpu) {
        cost[i] = 1 + cost[i + 2];
      }
    }
    uint64_t key = ids[i];
    for (unsigned len = 2; len <= 4 && i + len <= n; ++len) {
      unsigned tag = ids[i + len - 1];
      if (!tag) {
        break;
      }
      key |= uint64_t(tag) << (16 * (len - 1));
      if (1 + cost[i + len] >= cost[i]) {
        continue;
      }
      if (auto fn = packed(key, steps + i, len)) {
        steps[i].fn = fn;
        cost[i] = 1 + cost[i + len];
      }
    }
    plan_memory(steps + i, ids + i, n - i, cost + i);
    vector_runs(steps + i, ids + i, n - i, cost + i);
  }
}
