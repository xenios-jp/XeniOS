/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// A block is two linked pairs of generic, statically compiled operations.
// The sole copy of the operands lives in the guest thread's data cache.
// An instruction may store to guest memory only at the end of a block.
// This also avoids fetching a future word before a guest code write.
using Operand = DispatchCache::Operand;
using Block = DispatchCache::Block;

namespace trace_engine {
XE_INTERP_TAIL uint32_t begin(Context*, DispatchCache*, uint32_t, uint32_t,
                              uint32_t, Mapping);
}
// The ordinary handler is restored once. On a miss, only the current
// unchanged instruction is eligible for execution. The live recorder
// independently decodes and checks every subsequent instruction.
template <Op op>
XE_INTERP_TAIL uint32_t vector_watch(Context* c, DispatchCache* cache,
                                     uint32_t pc, uint32_t w, uint32_t ra,
                                     Mapping bias);
Handler monitor_vector(uint32_t w, Handler current);
Handler plan_comparison(Handler, uint32_t, uint32_t);
// Do not keep replacing a hot block with another one mapping to the
// same slot. A displaced site keeps the regular dispatch path until its
// own code changes or the first-level cache evicts it.
__attribute__((noinline)) XE_INTERP_TAIL uint32_t
unchain(Context* c, DispatchCache* cache, uint32_t pc, uint32_t w, uint32_t ra,
        Mapping bias) {
  const uint32_t following =
      (pc & 4095) < 4092 && pc + 4 != ra ? bias.instruction(pc + 4) : 0;
  auto fn = decode_handler(w, following >> 26);
  if ((following >> 26) == 16) {
    fn = plan_comparison(fn, w, following);
  }
  if (cache->use_traces && (w >> 26) - 4u <= 2u && pc >= 0x80040000u &&
      pc < 0x90000000u && (pc & 4095) <= 4096 - 8 * 4 && ra - pc >= 8 * 4) {
    unsigned count = 1;
    for (unsigned i = 1; i < 8; i++) {
      count += (bias.instruction(pc + i * 4) >> 26) - 4u <= 2u;
    }
    if (count >= 5) {
      fn = monitor_vector(w, fn);
    }
  }
  cache->entries[(pc >> 2) & DispatchCache::kEntryMask] = {fn, w};
  [[clang::musttail]] return fn(c, cache, pc, w, ra, bias);
}

template <Op op>
constexpr bool produces_gpr =
    op == Op::addi || op == Op::lwz || op == Op::lbz || op == Op::rlwinmx ||
    op == Op::addx || op == Op::subfx || op == Op::orx || op == Op::lwzx;

// The second operation can consume the first one's result in a host GPR.
// Keep the architectural write even on a dependency. A later I/O fallback
// must see the precise state at the faulting instruction.
template <Op op, bool forward>
inline __attribute__((always_inline)) bool block_step(Context* c, Mapping bias,
                                                      const Operand& inst,
                                                      uint64_t& value) {
  const auto& [d, a, b, shift, imm] = inst;
  auto* r = c->r;
  constexpr bool address = op == Op::addi || op == Op::lwz || op == Op::lbz ||
                           op == Op::lfs || op == Op::lwzx || op == Op::lfsx ||
                           op == Op::stw || op == Op::stfs || op == Op::stb;
  const uint64_t x = forward ? value : (address && !a ? 0 : r[a]);
  if constexpr (op == Op::addi) {
    value = x + int32_t(imm);
  } else if constexpr (op == Op::rlwinmx) {
    value = std::rotl(uint32_t(x), int(shift)) & imm;
  } else if constexpr (op == Op::addx) {
    value = x + r[b];
  } else if constexpr (op == Op::subfx) {
    value = r[b] - x;
  } else if constexpr (op == Op::orx) {
    value = x | r[b];
  } else {
    static_assert(address);
    uint32_t ea = uint32_t(x) +
                  ((op == Op::lwzx || op == Op::lfsx) ? uint32_t(r[b]) : imm);
    if (op != Op::stb && op != Op::lbz && may_be_mmio(ea)) {
      return false;
    }
    auto* ptr = bias.translate(c, ea);
    if constexpr (op == Op::lwz || op == Op::lwzx) {
      value = load_ram<uint32_t>(ptr);
    } else if constexpr (op == Op::lbz) {
      value = load_ram<uint8_t>(ptr);
    } else if constexpr (op == Op::lfs || op == Op::lfsx) {
      c->f[d] = std::bit_cast<float>(load_ram<uint32_t>(ptr));
    } else if constexpr (op == Op::stw) {
      store_ram(ptr, uint32_t(r[d]));
    } else if constexpr (op == Op::stfs) {
      store_ram(ptr, std::bit_cast<uint32_t>(float(c->f[d])));
    } else {
      static_assert(op == Op::stb);
      store_ram(ptr, uint8_t(r[d]));
    }
  }
  if constexpr (produces_gpr<op>) {
    r[d] = value;
  }
  return true;
}

template <Op first, Op second, bool tail, bool forward = false>
XE_INTERP_TAIL uint32_t block_pair(Context* c, DispatchCache* cache,
                                   uint32_t pc, uint32_t word, uint32_t ra,
                                   Mapping bias) {
  auto& block = cache->blocks[(pc >> 2) & DispatchCache::kBlockMask];
  if constexpr (!tail) {
    // The full tag protects the second-level cache independently of
    // instruction-cache aliases. Never fetch past a guest page.
    auto code = vld1q_u8(bias.low + pc);
    if (block.pc != pc) {
      [[clang::musttail]] return unchain(c, cache, pc, word, ra, bias);
    }
    if (ra - pc < 16 || vmaxvq_u32(vreinterpretq_u32_u8(code ^ block.code))) {
      [[clang::musttail]] return refill(c, cache, pc, word, ra, bias);
    }
  }
  constexpr unsigned i = tail ? 2 : 0;
  uint64_t reg = 0;
  if (!block_step<first, false>(c, bias, block.ops[i], reg)) {
    return pc + i * 4;
  }
  if (!block_step<second, forward>(c, bias, block.ops[i + 1], reg)) {
    return pc + i * 4 + 4;
  }
  if constexpr (!tail) {
    [[clang::musttail]] return block.second(c, cache, pc, word, ra, bias);
  } else {
    uint32_t next = pc + 16;
    if (next == ra || !(next & 4095)) {
      return next;
    }
    // Link to the stable cache slot, never a stale copy of its handler.
    auto& target = cache->entries[block.next_index];
    uint32_t live = bias.instruction(next);
    auto fn = target.resolve(live);
    [[clang::musttail]] return fn(c, cache, next, live, ra, bias);
  }
}

template <Op first, bool tail>
Handler second_op(Op op, const Operand* pair) {
  // Cache a dependency only when the decoded source is a register (r0
  // in the base field of a displacement operation means a literal zero).
  const bool dependent = produces_gpr<first> && pair[1].a == pair[0].d;
  switch (op) {
    case Op::addi:
      if constexpr (produces_gpr<first>) {
        if (dependent && pair[1].a) {
          return block_pair<first, Op::addi, tail, true>;
        }
      }
      return block_pair<first, Op::addi, tail>;
    case Op::lwz:
      if constexpr (produces_gpr<first>) {
        if (dependent && pair[1].a) {
          return block_pair<first, Op::lwz, tail, true>;
        }
      }
      return block_pair<first, Op::lwz, tail>;
    case Op::rlwinmx:
      if constexpr (produces_gpr<first>) {
        if (dependent) {
          return block_pair<first, Op::rlwinmx, tail, true>;
        }
      }
      return block_pair<first, Op::rlwinmx, tail>;
    case Op::lfs:
      return block_pair<first, Op::lfs, tail>;
    case Op::lfsx:
      return block_pair<first, Op::lfsx, tail>;
    case Op::lbz:
      return block_pair<first, Op::lbz, tail>;
    case Op::orx:
      return block_pair<first, Op::orx, tail>;
    case Op::addx:
      return block_pair<first, Op::addx, tail>;
    case Op::subfx:
      return block_pair<first, Op::subfx, tail>;
    case Op::lwzx:
      return block_pair<first, Op::lwzx, tail>;
    case Op::stw:
      if constexpr (tail) {
        return block_pair<first, Op::stw, tail>;
      }
      return nullptr;
    case Op::stfs:
      if constexpr (tail) {
        return block_pair<first, Op::stfs, tail>;
      }
      return nullptr;
    case Op::stb:
      if constexpr (tail) {
        return block_pair<first, Op::stb, tail>;
      }
      return nullptr;
    default:
      return nullptr;
  }
}

template <bool tail>
Handler pair_handler(Op op, Op second, const Operand* pair) {
  switch (op) {
    case Op::addi:
      return second_op<Op::addi, tail>(second, pair);
    case Op::rlwinmx:
      return second_op<Op::rlwinmx, tail>(second, pair);
    case Op::addx:
      return second_op<Op::addx, tail>(second, pair);
    case Op::subfx:
      return second_op<Op::subfx, tail>(second, pair);
    case Op::orx:
      return second_op<Op::orx, tail>(second, pair);
    case Op::lwz:
      return second_op<Op::lwz, tail>(second, pair);
    case Op::lwzx:
      return second_op<Op::lwzx, tail>(second, pair);
    case Op::lbz:
      return second_op<Op::lbz, tail>(second, pair);
    case Op::lfs:
      return second_op<Op::lfs, tail>(second, pair);
    case Op::lfsx:
      return second_op<Op::lfsx, tail>(second, pair);
    default:
      return nullptr;
  }
}

// A word comparison and a relative CR-only branch terminate a block.
// Both exits are linked. Other branch forms keep the regular handler,
// including counted branches, calls and absolute destinations.
template <Op op>
XE_INTERP_TAIL uint32_t block_branch(Context* c, DispatchCache* cache,
                                     uint32_t pc, uint32_t, uint32_t ra,
                                     Mapping bias) {
  auto& block = cache->blocks[(pc >> 2) & DispatchCache::kBlockMask];
  const auto& cmp = block.ops[2];
  const auto& branch = block.ops[3];
  uint32_t lhs = c->r[cmp.a];
  uint32_t rhs =
      (op == Op::cmp || op == Op::cmpl) ? uint32_t(c->r[cmp.b]) : cmp.imm;
  if constexpr (op == Op::cmp || op == Op::cmpi) {
    compare(c, cmp.d & 28, int32_t(lhs), int32_t(rhs));
  } else {
    compare(c, cmp.d & 28, lhs, rhs);
  }
  bool take = bool(cr(c)[branch.a]) == bool(branch.d & 8);
  uint32_t next = take ? branch.imm : pc + 16;
  if (next == ra || next < 0x10000 || next >= 0xe0000000 ||
      next - kCallbackBase < kCallbackSize ||
      (take && __atomic_load_n(&c->preempt_requested, __ATOMIC_RELAXED))) {
    return next;
  }
  uint32_t link = take ? block.next_index >> 16 : uint16_t(block.next_index);
  auto& target = cache->entries[link];
  uint32_t live = bias.instruction(next);
  auto fn = target.resolve(live);
  [[clang::musttail]] return fn(c, cache, next, live, ra, bias);
}

// A speculative word may be data. Do not use the asserting PPC decoder.
// Canonicalize the various source/target fields and precompute immediates.
Op decode_operand(uint32_t w, Operand& out) {
  uint8_t d = (w >> 21) & 31, a = (w >> 16) & 31, b = (w >> 11) & 31;
  out = {d, a, b, 0, uint32_t(int16_t(w))};
  switch (w >> 26) {
    case 10:
      out.imm = uint16_t(w);
      return Op::cmpli;
    case 11:
      return Op::cmpi;
    case 16:
      if ((w & 0xfe800003) == 0x40800000) {
        return Op::bcx;
      }
      break;
    case 14:
      return Op::addi;
    case 15:
      out.imm = w << 16;
      return Op::addi;
    case 21: {
      unsigned mb = (w >> 6) & 31, me = (w >> 1) & 31;
      if ((w & 1) || mb > me) {
        break;
      }
      out = {a, d, 0, b, (0xffffffffu >> mb) & (0xffffffffu << (31 - me))};
      return Op::rlwinmx;
    }
    case 31:
      switch (w & 2047) {
        case 0:
          return Op::cmp;
        case 32 * 2:
          return Op::cmpl;
        case 266 * 2:
          return Op::addx;
        case 40 * 2:
          return Op::subfx;
        case 444 * 2:
          if (is_delay_hint(w)) {
            break;
          }
          out = {a, d, b, 0, 0};
          return Op::orx;
        case 23 * 2:
          return Op::lwzx;
        case 535 * 2:
          return Op::lfsx;
      }
      break;
    case 32:
      return Op::lwz;
    case 34:
      return Op::lbz;
    case 36:
      return Op::stw;
    case 38:
      return Op::stb;
    case 48:
      return Op::lfs;
    case 52:
      return Op::stfs;
  }
  return Op::kInvalid;
}

__attribute__((noinline)) Handler build_block(Context* c, DispatchCache* cache,
                                              uint32_t pc, uint32_t w) {
  Block block{};
  block.code = vld1q_u8(c->virtual_membase + pc);
  uint32_t code[4];
  vst1q_u32(code, vreinterpretq_u32_u8(vrev32q_u8(block.code)));
  if (code[0] != w) {
    return nullptr;
  }
  Op ops[4];
  for (unsigned i = 0; i < 4; ++i) {
    ops[i] = decode_operand(code[i], block.ops[i]);
    if (ops[i] == Op::kInvalid ||
        (i < 2 &&
         (ops[i] == Op::cmp || ops[i] == Op::cmpl || ops[i] == Op::cmpi ||
          ops[i] == Op::cmpli || ops[i] == Op::bcx || ops[i] == Op::stw ||
          ops[i] == Op::stfs || ops[i] == Op::stb))) {
      return nullptr;
    }
  }
  Handler head = pair_handler<false>(ops[0], ops[1], block.ops);
  if (!head) {
    return nullptr;
  }
  block.pc = pc;
  block.next_index = ((pc >> 2) + 4) & DispatchCache::kEntryMask;
  if (ops[3] == Op::bcx && !(block.ops[2].d & 1)) {
    switch (ops[2]) {
      case Op::cmp:
        block.second = block_branch<Op::cmp>;
        break;
      case Op::cmpi:
        block.second = block_branch<Op::cmpi>;
        break;
      case Op::cmpl:
        block.second = block_branch<Op::cmpl>;
        break;
      case Op::cmpli:
        block.second = block_branch<Op::cmpli>;
        break;
      default:
        return nullptr;
    }
    auto& target = block.ops[3].imm;
    target += pc + 12;
    block.next_index |= ((target >> 2) & DispatchCache::kEntryMask) << 16;
  } else {
    block.second = pair_handler<true>(ops[2], ops[3], block.ops + 2);
    if (!block.second) {
      return nullptr;
    }
  }
  cache->blocks[(pc >> 2) & DispatchCache::kBlockMask] = block;
  return head;
}

// A run of eight VMX128 transfers can span two encoded register banks.
// Decode the register sequence once, including any bank transition.
// The displacement registers are live guest inputs and must match at
// every execution. Misaligned and irregular transfers use run_hot.
template <bool load>
XE_INTERP_TAIL uint32_t transfer_block(Context* c, DispatchCache* cache,
                                       uint32_t pc, uint32_t w, uint32_t ra,
                                       Mapping bias) {
  auto& block = cache->blocks[(pc >> 2) & DispatchCache::kBlockMask];
  if (block.pc != pc) {
    [[clang::musttail]] return unchain(c, cache, pc, w, ra, bias);
  }
  auto* code = bias.low + pc;
  uint8x16_t last;
  std::memcpy(&last, block.ops, sizeof(last));
  auto changed = (vld1q_u8(code) ^ block.code) | (vld1q_u8(code + 16) ^ last);
  if (ra - pc < 32 || vmaxvq_u32(vreinterpretq_u32_u8(changed))) {
    [[clang::musttail]] return refill(c, cache, pc, w, ra, bias);
  }
  const auto& args = block.ops[2];
  uint32_t addr = uint32_t(c->r[args.b]);
  const auto* offsets = &c->r[args.a];
  auto diff = (vld1q_u64(offsets) ^ uint64x2_t{16, 32}) |
              (vld1q_u64(offsets + 2) ^ uint64x2_t{48, 64}) |
              (vld1q_u64(offsets + 4) ^ uint64x2_t{80, 96});
  if ((addr & 15) || (addr & 4095) > 4096 - 128 ||
      (!load && addr >= 0x80000000u && addr < 0x90000000u) ||
      vmaxvq_u32(vreinterpretq_u32_u64(diff)) || offsets[6] != 112) {
    [[clang::musttail]] return block.second(c, cache, pc, w, ra, bias);
  }
  auto* data = bias.translate(c, addr);
  auto* vectors = c->v + args.d;
#pragma clang loop unroll(full)
  for (unsigned i = 0; i < 8; ++i) {
    if constexpr (load) {
      vst1q_u8(vectors[i].u8, vrev32q_u8(vld1q_u8(data + i * 16)));
    } else {
      vst1q_u8(data + i * 16, vrev32q_u8(vld1q_u8(vectors[i].u8)));
    }
  }
  uint32_t next = pc + 32;
  if (next == ra || !(next & 4095)) {
    return next;
  }
  uint32_t live = bias.instruction(next);
  if (!stream_steps(c, next, live, ra)) {
    return next;
  }
  auto& target = cache->entries[(next >> 2) & DispatchCache::kEntryMask];
  Handler fn = target.resolve(live);
  [[clang::musttail]] return fn(c, cache, next, live, ra, bias);
}

Handler build_transfer(Context* c, DispatchCache* cache, uint32_t pc,
                       uint32_t w) {
  constexpr uint32_t mask = 0xfc0007f3;
  bool load = (w & mask) == 0x100000c3;
  if (!load && (w & mask) != 0x100001c3 && (w & mask) != 0x10000503) {
    return nullptr;
  }
  // Only coalesce stores if the guest code is in the executable image
  // range and the destination cannot alias any part of the block.
  if (!load && (pc < 0x80000000u || pc >= 0x90000000u)) {
    return nullptr;
  }
  if (w & 0x001f0000) {
    return nullptr;
  }
  Block block{};
  auto* bytes = c->virtual_membase + pc;
  block.code = vld1q_u8(bytes);
  auto last = vld1q_u8(bytes + 16);
  std::memcpy(block.ops, &last, sizeof(last));
  uint32_t code[8];
  vst1q_u32(code, vreinterpretq_u32_u8(vrev32q_u8(block.code)));
  vst1q_u32(code + 4, vreinterpretq_u32_u8(vrev32q_u8(last)));
  uint8_t first = ((w >> 21) & 31) | ((w & 12) << 3);
  uint8_t index = (code[1] >> 16) & 31;
  uint8_t base = (w >> 11) & 31;
  if (w != code[0] || first > 120 || !index || index > 25) {
    return nullptr;
  }
  for (unsigned i = 1; i < 8; ++i) {
    unsigned reg = first + i;
    uint32_t expected = (w & (mask | 0xf800)) | ((index + i - 1) << 16) |
                        ((reg & 31) << 21) | ((reg >> 5) << 2);
    if (code[i] != expected) {
      return nullptr;
    }
  }
  block.pc = pc;
  block.ops[2] = {first, index, base, 0, 0};
  block.second = decode_handler(w, 0);
  cache->blocks[(pc >> 2) & DispatchCache::kBlockMask] = block;
  return load ? transfer_block<true> : transfer_block<false>;
}
