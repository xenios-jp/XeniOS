/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// Recognize data dependencies instead of matching any specific instruction
// stream. Vector loads can be interleaved with the arithmetic, but precede
// every store. A product consumes two loads and a constant or rising/falling
// coefficient. Its only consumers must be stores. Register updates commute
// only if their destinations aren't read again before the back edge.

template <unsigned lanes>
XE_INTERP_TAIL uint32_t vector_loop(Context* c, DispatchCache* cache,
                                    uint32_t pc, uint32_t w, uint32_t ra,
                                    Mapping bias) {
  auto& plan = cache->loops[(pc >> 2) & 15];
  if (plan.pc != pc || ra - pc < plan.size) {
    [[clang::musttail]] return unchain(c, cache, pc, w, ra, bias);
  }
  bool njm = (c->vscr_vec.u32[3] & 0x10000) != 0;
  for (;;) {
    if (std::memcmp(bias.low + pc, plan.words, plan.size)) {
      // The next iteration has not started. Recheck the first word too.
      uint32_t live = bias.instruction(pc);
      [[clang::musttail]] return refill(c, cache, pc, live, ra, bias);
    }
    uint32_t destinations[lanes];
#pragma clang loop unroll(full)
    for (unsigned i = 0; i < lanes; ++i) {
      auto addr = plan.stores[i].address(c->r);
      if ((addr >= 0x80000000u && addr < 0x90000000u) || may_be_mmio(addr)) {
        [[clang::musttail]] return unchain(c, cache, pc, w, ra, bias);
      }
      destinations[i] = addr;
    }
    // Snapshot loads in program order. They can overlap the destinations
    // and can reuse a register that an earlier product consumed.
    float32x4_t input[lanes * 2];
#pragma clang loop unroll(full)
    for (unsigned i = 0; i < 2 * lanes; ++i) {
      const auto& load = plan.loads[i];
      auto addr = load.address(c->r);
      auto bytes = vrev32q_u8(vld1q_u8(bias.translate(c, addr)));
      vst1q_u8(c->v[load.reg].u8, bytes);
      input[i] =
          vreinterpretq_f32_u32(flush_vector(vreinterpretq_u32_u8(bytes), njm));
    }
#pragma clang loop unroll(full)
    for (unsigned i = 0; i < lanes; ++i) {
      auto& p = plan.products[i];
      auto x = input[p.lhs], y = input[p.addend],
           z = vector_input(c->v[p.factor], njm);
      auto result =
          propagate(x, propagate(y, propagate(z, vfmaq_f32(y, x, z))));
      vst1q_u32(c->v[p.dest].u32,
                flush_vector(vreinterpretq_u32_f32(result), njm));
    }
    for (unsigned i = 0; i < plan.num_ramps; ++i) {
      auto& ramp = plan.ramps[i];
      vector_float(c, Op::vaddfp128, true, ramp.dest, ramp.dest, ramp.step, 0,
                   njm);
    }
#pragma clang loop unroll(full)
    for (unsigned i = 0; i < lanes; ++i) {
      auto bytes = vrev32q_u8(vld1q_u8(c->v[plan.stores[i].reg].u8));
      vst1q_u8(bias.translate(c, destinations[i]), bytes);
    }
    for (unsigned i = 0; i < plan.num_adds; ++i) {
      c->r[plan.adds[i].dest] += plan.adds[i].amount;
    }
    if (!branch_on_count(c, 16)) {
      break;
    }
    if (__atomic_load_n(&c->preempt_requested, __ATOMIC_RELAXED)) {
      return pc;
    }
  }
  uint32_t next = pc + plan.size;
  if (next == ra || !(next & 4095)) {
    return next;
  }
  auto live = bias.instruction(next);
  auto& entry = cache->entries[(next >> 2) & DispatchCache::kEntryMask];
  Handler fn = entry.resolve(live);
  [[clang::musttail]] return fn(c, cache, next, live, ra, bias);
}

__attribute__((noinline)) Handler build_vector_loop(Context* c,
                                                    DispatchCache* cache,
                                                    uint32_t pc, uint32_t ra) {
  // Restrict execution to image code, so a store to another heap can't
  // overwrite an instruction in the loop.
  if (pc < 0x80000000u || pc >= 0x90000000u) {
    return nullptr;
  }
  VectorLoop p{};
  p.pc = pc;
  // 0 means live-in. Values 1 through 8 identify load results. Keep
  // products, ramps, and invariant coefficient inputs disjoint.
  constexpr uint8_t product = 9, ramp = 10;
  uint8_t source[128]{};
  bool factor[128]{}, invariant[128]{}, changed[32]{};
  unsigned limit = std::min({128u, 4096u - (pc & 4095), ra - pc});
  for (unsigned offset = 0; offset + 4 <= limit; offset += 4) {
    uint32_t w = instruction(c, pc + offset);
    p.words[offset / 4] = xe::byte_swap(w);
    uint8_t d = (w >> 21) & 31, a = (w >> 16) & 31, b = (w >> 11) & 31;
    const uint32_t form = w & 0xfc0007f3;
    if (form == 0x100000c3 || form == 0x100001c3) {
      d |= (w & 12) << 3;
      if (changed[a] || changed[b]) {
        return nullptr;
      }
      if (form == 0x100000c3) {
        if (p.num_stores || p.num_loads == 8 || factor[d] || invariant[d] ||
            source[d] >= product) {
          return nullptr;
        }
        p.loads[p.num_loads++] = {d, a, b};
        source[d] = uint8_t(p.num_loads);
      } else {
        if (p.num_stores == 4 || source[d] != product) {
          return nullptr;
        }
        p.stores[p.num_stores++] = {d, a, b};
      }
    } else if ((w & 0xfc00003f) == 0x1000002e) {
      uint8_t z = (w >> 6) & 31;
      if (p.num_products == 4 || !source[a] || source[a] >= product ||
          !source[b] || source[b] >= product || source[z] || z == d ||
          factor[d] || invariant[d] || source[d] >= product) {
        return nullptr;
      }
      p.products[p.num_products++] = {d, uint8_t(source[a] - 1),
                                      uint8_t(source[b] - 1), z};
      factor[z] = true;
      source[d] = product;
    } else if ((w & 0xfc0003d0) == 0x14000010) {
      d |= (w & 12) << 3;
      a |= (w & 32) | ((w >> 4) & 64);
      b |= (w & 3) << 5;
      if (p.num_ramps == 4 || a != d || b == d || !factor[d] || invariant[d] ||
          source[b] || source[d]) {
        return nullptr;
      }
      p.ramps[p.num_ramps++] = {d, b};
      invariant[b] = true;
      source[d] = ramp;
    } else if ((w >> 26) == 14 && d == a && d) {
      if (p.num_adds == 4) {
        return nullptr;
      }
      changed[d] = true;
      p.adds[p.num_adds++] = {d, int16_t(w)};
    } else if (w == (0x42000000u | uint16_t(-offset))) {
      if (p.num_products != p.num_stores || p.num_loads != p.num_products * 2 ||
          !p.num_products) {
        return nullptr;
      }
      p.size = offset + 4;
      cache->loops[(pc >> 2) & 15] = p;
      switch (p.num_products) {
        case 1:
          return vector_loop<1>;
        case 2:
          return vector_loop<2>;
        case 3:
          return vector_loop<3>;
        case 4:
          return vector_loop<4>;
      }
    } else {
      return nullptr;
    }
  }
  return nullptr;
}
