/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// A scalar reduction reads two doubles per iteration. One address has
// a rotated and masked index, the other walks a strided stream. Decode
// dependencies and increments once. Keep all architectural writes in
// order, including on a NaN exit, and poll the scheduler at every back edge.
template <bool counted>
XE_INTERP_TAIL uint32_t reduce_stream(Context* c, DispatchCache* cache,
                                      uint32_t pc, uint32_t w, uint32_t ra,
                                      Mapping bias) {
  const auto& p = cache->reductions[(pc >> 2) & 31];
  if (p.pc != pc || ra - pc < p.size || (c->fpscr.value & 3)) {
    [[clang::musttail]] return unchain(c, cache, pc, w, ra, bias);
  }
  auto* code = bias.low + pc;
  auto* r = c->r;
  auto* f = c->f;
  for (;;) {
    auto diff =
        (vld1q_u8(code) ^ p.code[0]) | (vld1q_u8(code + 16) ^ p.code[1]);
    if (vmaxvq_u32(vreinterpretq_u32_u8(diff))) {
      uint32_t live = bias.instruction(pc);
      [[clang::musttail]] return refill(c, cache, pc, live, ra, bias);
    }
    r[p.offset] = std::rotl(uint32_t(r[p.index]), int(p.shift)) & p.mask;
    uint64_t address = r[p.base] + p.disp;
    f[p.linear] = std::bit_cast<double>(
        load_ram<uint64_t>(bias.translate(c, uint32_t(address))));
    if constexpr (counted) {
      r[p.base] = address;
    } else {
      uint64_t lhs = r[p.counter];
      r[p.counter] = lhs + p.delta;
      c->xer_ca = uint32_t(r[p.counter]) < uint32_t(lhs);
      compare(c, 0, int32_t(r[p.counter]), int32_t(0));
    }
    r[p.index] += p.step;
    if constexpr (!counted) {
      r[p.base] += p.stride;
    }
    uint32_t indexed = r[p.offset] + r[p.table];
    f[p.indexed] =
        std::bit_cast<double>(load_ram<uint64_t>(bias.translate(c, indexed)));
    double sum = std::fma(f[p.indexed], f[p.linear], f[p.acc]);
    if (std::isnan(sum)) {
      return pc + p.size - 8;
    }
    f[p.acc] = sum;
    c->fpscr.value &= 0x0fffffff;
    c->fpscr_summary = 0;
    bool repeat;
    if constexpr (counted) {
      repeat = branch_on_count(c, 16);
    } else {
      repeat = !c->cr0.cr0_eq;
    }
    if (!repeat) {
      break;
    }
    if (__atomic_load_n(&c->preempt_requested, __ATOMIC_RELAXED)) {
      return pc;
    }
  }
  uint32_t next = pc + p.size;
  if (next == ra || !(next & 4095)) {
    return next;
  }
  auto live = bias.instruction(next);
  const auto& entry = cache->entries[(next >> 2) & DispatchCache::kEntryMask];
  auto fn = entry.resolve(live);
  [[clang::musttail]] return fn(c, cache, next, live, ra, bias);
}

__attribute__((noinline)) Handler build_reduction(Context* c,
                                                  DispatchCache* cache,
                                                  uint32_t pc, uint32_t word,
                                                  uint32_t ra) {
  // Both variants finish in lfdx, fmadd and a relative back edge. Only
  // match the register dependencies that the fused operations require.
  const bool counted = instruction(c, pc + 4) >> 26 == 51;
  const unsigned n = counted ? 6 : 8;
  if (ra - pc < 4 * n) {
    return nullptr;
  }
  DispatchCache::Reduction p{};
  uint32_t words[8];
  for (unsigned i = 0; i < 2; ++i) {
    p.code[i] = vld1q_u8(c->virtual_membase + pc + i * 16);
    vst1q_u32(words + 4 * i, vreinterpretq_u32_u8(vrev32q_u8(p.code[i])));
  }
  auto d = [](uint32_t w) { return (w >> 21) & 31; };
  auto a = [](uint32_t w) { return (w >> 16) & 31; };
  auto b = [](uint32_t w) { return (w >> 11) & 31; };
  Operand rot;
  auto load = words[1], increment = words[counted ? 2 : 3];
  auto index = words[n - 3], mul = words[n - 2], branch = words[n - 1];
  if (words[0] != word || decode_operand(word, rot) != Op::rlwinmx ||
      (load >> 26) != (counted ? 51 : 50) || !a(load) ||
      (increment >> 26) != 14 || !a(increment) || a(increment) != rot.a ||
      d(increment) != rot.a || (index & 0xfc0007ff) != 0x7c0004ae ||
      a(index) != rot.d || !a(index) || (mul & 0xfc00003f) != 0xfc00003a ||
      a(mul) != d(index) || ((mul >> 6) & 31) != d(load) || b(mul) != d(mul) ||
      branch != ((counted ? 0x42000000u : 0x40820000u) |
                 uint16_t(-int(4 * (n - 1))))) {
    return nullptr;
  }
  if (!counted) {
    auto test = words[2], advance = words[4];
    if ((test >> 26) != 13 || a(test) != d(test) || (advance >> 26) != 14 ||
        a(advance) != a(load) || d(advance) != a(load)) {
      return nullptr;
    }
    p.counter = d(test);
    p.delta = int16_t(test);
    p.stride = int16_t(advance);
  }
  p.pc = pc;
  p.size = 4 * n;
  p.index = rot.a;
  p.offset = rot.d;
  p.shift = rot.shift;
  p.mask = rot.imm;
  p.base = a(load);
  p.linear = d(load);
  p.disp = int16_t(load);
  p.step = int16_t(increment);
  p.indexed = d(index);
  p.table = b(index);
  p.acc = d(mul);
  cache->reductions[(pc >> 2) & 31] = p;
  return counted ? reduce_stream<true> : reduce_stream<false>;
}

// A short test should not need a general arithmetic region or the full
// floating-point status check. Load addresses use only GPRs. Validate both
// before touching either destination and compare after both loads for aliases.
XE_INTERP_TAIL uint32_t float_test_branch(Context* c, DispatchCache* cache,
                                          uint32_t pc, uint32_t word,
                                          uint32_t ra, Mapping bias) {
  const auto& p = cache->blocks[(pc >> 2) & DispatchCache::kBlockMask];
  if (p.pc != pc || ra - pc < 16) {
    [[clang::musttail]] return unchain(c, cache, pc, word, ra, bias);
  }
  if (vmaxvq_u32(vreinterpretq_u32_u8(vld1q_u8(bias.low + pc) ^ p.code))) {
    [[clang::musttail]] return refill(c, cache, pc, word, ra, bias);
  }
  auto address = [&](const Operand& op) {
    return uint32_t(op.a ? c->r[op.a] : 0) + op.imm;
  };
  auto x = address(p.ops[0]), y = address(p.ops[1]);
  if (may_be_mmio(x) || may_be_mmio(y)) {
    return pc;
  }
  c->f[p.ops[0].d] =
      std::bit_cast<float>(load_ram<uint32_t>(bias.translate(c, x)));
  c->f[p.ops[1].d] =
      std::bit_cast<float>(load_ram<uint32_t>(bias.translate(c, y)));
  const auto& cmp = p.ops[2];
  const auto& br = p.ops[3];
  double lhs = c->f[cmp.a], rhs = c->f[cmp.b];
  uint32_t field = (lhs < rhs) | ((lhs > rhs) << 8) | ((lhs == rhs) << 16) |
                   (std::isunordered(lhs, rhs) << 24);
  std::memcpy(cr(c) + cmp.d, &field, 4);
  bool take = bool(cr(c)[br.a]) == bool(br.d & 8);
  uint32_t next = take ? br.imm : pc + 16;
  if (next == ra || next < 0x10000 || next >= 0xe0000000 ||
      next - kCallbackBase < kCallbackSize ||
      (take && __atomic_load_n(&c->preempt_requested, __ATOMIC_RELAXED))) {
    return next;
  }
  auto& slot =
      cache->entries[take ? p.next_index >> 16 : uint16_t(p.next_index)];
  uint32_t live = bias.instruction(next);
  auto fn = slot.resolve(live);
  [[clang::musttail]] return fn(c, cache, next, live, ra, bias);
}

// Three or four operations ending in an immediate compare and a CR-only
// branch. Keep a guest synchronization instruction, if present, between
// the read and the comparison. Never memoize the value being polled.
template <Op producer, bool fence, class T, unsigned predicate = 3>
XE_INTERP_TAIL uint32_t test_branch(Context* c, DispatchCache* cache,
                                    uint32_t pc, uint32_t w, uint32_t ra,
                                    Mapping bias) {
  auto& p = cache->blocks[(pc >> 2) & DispatchCache::kBlockMask];
  constexpr uint32_t size = fence ? 16 : 12;
  if (p.pc != pc || ra - pc < size) {
    [[clang::musttail]] return unchain(c, cache, pc, w, ra, bias);
  }
  if (vmaxvq_u32(vreinterpretq_u32_u8(vld1q_u8(bias.low + pc) ^ p.code))) {
    [[clang::musttail]] return refill(c, cache, pc, w, ra, bias);
  }
  const auto& src = p.ops[0];
  uint64_t value = 0;
  if constexpr (producer == Op::lhax) {
    uint32_t addr = (src.a ? c->r[src.a] : 0) + c->r[src.b];
    if (may_be_mmio(addr)) {
      return pc;
    }
    value = int16_t(load_ram<uint16_t>(bias.translate(c, addr)));
    c->r[src.d] = value;
  } else if constexpr (producer == Op::extsbx || producer == Op::extshx) {
    value = producer == Op::extsbx ? int8_t(c->r[src.a]) : int16_t(c->r[src.a]);
    c->r[src.d] = value;
  } else if constexpr (producer == Op::ld) {
    uint32_t addr = (src.a ? c->r[src.a] : 0) + src.imm;
    value = load_ram<uint64_t>(bias.translate(c, addr));
    c->r[src.d] = value;
  } else if (!block_step<producer, false>(c, bias, src, value)) {
    return pc;
  }
  if constexpr (fence) {
    std::atomic_thread_fence(std::memory_order_seq_cst);
  }
  const auto& test = p.ops[1];
  const auto& branch = p.ops[2];
  compare(c, test.d, T(value), T(int32_t(test.imm)));
  // A same-field test uses its producing operands. A different field
  // or summary-overflow still reads the requested architectural byte.
  const T lhs = T(value), rhs = T(int32_t(test.imm));
  bool tested;
  if constexpr (predicate == 0) {
    tested = lhs < rhs;
  } else if constexpr (predicate == 1) {
    tested = lhs > rhs;
  } else if constexpr (predicate == 2) {
    tested = lhs == rhs;
  } else {
    tested = bool(cr(c)[branch.a]);
  }
  bool take = tested == bool(branch.d & 8);
  uint32_t next =
      take ? (branch.b ? (uint32_t(c->lr) & ~3u) : branch.imm) : pc + size;
  if (next == ra || next < 0x10000 || next >= 0xe0000000 ||
      next - kCallbackBase < kCallbackSize ||
      (take && __atomic_load_n(&c->preempt_requested, __ATOMIC_RELAXED))) {
    return next;
  }
  uint32_t live = bias.instruction(next);
  auto& entry = cache->entries[(next >> 2) & DispatchCache::kEntryMask];
  auto fn = entry.resolve(live);
  [[clang::musttail]] return fn(c, cache, next, live, ra, bias);
}
template <Op producer, bool fence, class T>
Handler tested_branch(unsigned bit) {
  switch (bit) {
    case 0:
      return test_branch<producer, fence, T, 0>;
    case 1:
      return test_branch<producer, fence, T, 1>;
    case 2:
      return test_branch<producer, fence, T, 2>;
    default:
      return test_branch<producer, fence, T>;
  }
}
template <Op producer, bool fence = false>
Handler test_handler(unsigned op, bool wide, unsigned bit) {
  if (wide) {
    return op == 11 ? tested_branch<producer, fence, int64_t>(bit)
                    : tested_branch<producer, fence, uint64_t>(bit);
  }
  return op == 11 ? tested_branch<producer, fence, int32_t>(bit)
                  : tested_branch<producer, fence, uint32_t>(bit);
}
__attribute__((noinline)) Handler build_test(Context* c, DispatchCache* cache,
                                             uint32_t pc, uint32_t word) {
  Block p{};
  p.pc = pc;
  p.code = vld1q_u8(c->virtual_membase + pc);
  uint32_t code[4];
  vst1q_u32(code, vreinterpretq_u32_u8(vrev32q_u8(p.code)));
  // Two loads, a floating-point compare and a CR-only branch. The
  // complete block fits in one NEON load and never writes guest memory.
  if (code[0] == word && (word >> 26) == 48 && (code[1] >> 26) == 48 &&
      (code[2] & 0xfc0007ff) == 0xfc000000 &&
      (code[3] & 0xfe800003) == 0x40800000) {
    for (unsigned i = 0; i < 4; ++i) {
      decode_operand(code[i], p.ops[i]);
    }
    p.ops[2].d &= 28;
    p.ops[3].imm += pc + 12;
    p.next_index = (uint32_t(uint16_t(p.ops[3].imm >> 2)) << 16) |
                   uint16_t((pc + 16) >> 2);
    cache->blocks[(pc >> 2) & DispatchCache::kBlockMask] = p;
    return float_test_branch;
  }
  bool fence = code[1] == 0x7c0004ac || code[1] == 0x7c2004ac;
  auto test = code[1 + fence], branch = code[2 + fence];
  bool lr = (branch & 0xfe8007ff) == 0x4c800020;
  if (code[0] != word || ((test >> 26) != 10 && (test >> 26) != 11) ||
      (!lr && (branch & 0xfe800003) != 0x40800000)) {
    return nullptr;
  }
  Op producer = decode_operand(word, p.ops[0]);
  if ((word & 0xfc000003) == 0xe8000000) {
    producer = Op::ld;
  }
  if ((word & 0xfc0007ff) == 0x7c0002ae) {
    producer = Op::lhax;
  }
  if ((word & 0xfc0007ff) == 0x7c000774 || (word & 0xfc0007ff) == 0x7c000734) {
    producer = word & 64 ? Op::extsbx : Op::extshx;
    std::swap(p.ops[0].d, p.ops[0].a);
  }
  decode_operand(test, p.ops[1]);
  auto& cmp = p.ops[1];
  if (cmp.a != p.ops[0].d) {
    return nullptr;
  }
  bool wide = cmp.d & 1;
  cmp.d &= 28;
  p.ops[2] = {uint8_t((branch >> 21) & 31), uint8_t((branch >> 16) & 31),
              uint8_t(lr), 0, pc + 8u + 4u * fence + int16_t(branch)};
  // The existing 16-byte code comparison and exact PC guard cover
  // both operands of this decision, including a change of branch bit.
  const unsigned bit = (p.ops[2].a & 28) == cmp.d ? p.ops[2].a & 3 : 3;
  unsigned op = test >> 26;
  Handler fn = nullptr;
  switch (producer) {
    case Op::lhax:
      if (!fence) {
        fn = test_handler<Op::lhax>(op, wide, bit);
      }
      break;
    case Op::extsbx:
      if (!fence) {
        fn = test_handler<Op::extsbx>(op, wide, bit);
      }
      break;
    case Op::extshx:
      if (!fence) {
        fn = test_handler<Op::extshx>(op, wide, bit);
      }
      break;
    case Op::lwzx:
      if (!fence) {
        fn = test_handler<Op::lwzx>(op, wide, bit);
      }
      break;
    case Op::ld:
      fn = fence ? test_handler<Op::ld, true>(op, wide, bit)
                 : test_handler<Op::ld>(op, wide, bit);
      break;
    case Op::lwz:
      fn = fence ? test_handler<Op::lwz, true>(op, wide, bit)
                 : test_handler<Op::lwz>(op, wide, bit);
      break;
    case Op::lbz:
      if (!fence) {
        fn = test_handler<Op::lbz>(op, wide, bit);
      }
      break;
    case Op::addi:
      if (!fence) {
        fn = test_handler<Op::addi>(op, wide, bit);
      }
      break;
    case Op::rlwinmx:
      if (!fence) {
        fn = test_handler<Op::rlwinmx>(op, wide, bit);
      }
      break;
    default:
      break;
  }
  if (fn) {
    cache->blocks[(pc >> 2) & DispatchCache::kBlockMask] = p;
  }
  return fn;
}
