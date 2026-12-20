/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// Counted memory streams. Keep effective addresses and CTR in host registers,
// retaining sequential guest memory semantics even when streams overlap.
namespace whole_stream {
inline unsigned slot(uint32_t pc) { return ((pc >> 2) ^ (pc >> 11)) & 31; }
inline bool unsafe_store(uint32_t addr) {
  // Plans live inside a guest image. Calls also exclude the first 256 KiB
  // so a short write from the preceding heap cannot reach an instruction.
  return (addr >= 0x80000000u && addr < 0x90000000u) || may_be_mmio(addr);
}
// A changed interior word can leave the head word intact. Invalidate its
// cached handler, then let Execute resume at the untouched instruction.
template <unsigned size = 0>
inline bool unchanged(DispatchCache* cache, const WholeStream& p,
                      const uint8_t* text) {
  bool same;
  if constexpr (size != 0) {
    same = !std::memcmp(text, p.words, size);
  } else {
    // A vector stream contains five to nine words. Compare overlapping
    // ends to stay within the validated bytes, including a page-end loop.
    const auto* saved = reinterpret_cast<const uint8_t*>(p.words);
    const unsigned tail = p.size - 16;
    auto diff = (vld1q_u8(text) ^ vld1q_u8(saved)) |
                (vld1q_u8(text + tail) ^ vld1q_u8(saved + tail));
    if (p.size > 32) {
      diff |= vld1q_u8(text + 16) ^ vld1q_u8(saved + 16);
    }
    same = !vmaxvq_u32(vreinterpretq_u32_u8(diff));
  }
  if (!same) {
    cache->entries[(p.pc >> 2) & DispatchCache::kEntryMask] = {refill, 0};
  }
  return same;
}

XE_INTERP_TAIL uint32_t resume(Context* c, DispatchCache* cache, uint32_t next,
                               uint32_t, uint32_t ra, Mapping bias) {
  if (next == ra || !(next & 4095)) {
    return next;
  }
  uint32_t live = bias.instruction(next);
  auto& e = cache->entries[(next >> 2) & DispatchCache::kEntryMask];
  auto fn = e.resolve(live);
  [[clang::musttail]] return fn(c, cache, next, live, ra, bias);
}

template <typename T, unsigned size>
XE_INTERP_TAIL uint32_t copy(Context* c, DispatchCache* cache, uint32_t pc,
                             uint32_t w, uint32_t ra, Mapping bias) {
  const auto& p = cache->whole_streams[slot(pc)];
  if (p.pc != pc || ra - pc < size) {
    [[clang::musttail]] return unchain(c, cache, pc, w, ra, bias);
  }
  auto* r = c->r;
  uint64_t src = r[p.src], dst = r[p.dst], last = r[p.value], ctr = c->ctr;
  const auto* text = bias.low + pc;
  for (;;) {
    uint32_t a = uint32_t(src + p.src_disp), b = uint32_t(dst + p.dst_disp);
    if (may_be_mmio(a) || unsafe_store(b) || !unchanged<size>(cache, p, text)) {
      break;
    }
    // The temporary retains the final loaded guest value. No memcpy-like
    // assumption about input/output, direction, alignment or stride.
    last = load_ram<T>(bias.translate(c, a));
    store_ram<T>(bias.translate(c, b), T(last));
    src += p.src_step;
    dst += p.dst_step;
    if (!uint32_t(--ctr) ||
        __atomic_load_n(&c->preempt_requested, __ATOMIC_RELAXED)) {
      break;
    }
  }
  r[p.src] = src;
  r[p.dst] = dst;
  r[p.value] = last;
  bool finished = ctr != c->ctr && !uint32_t(ctr);
  c->ctr = ctr;
  if (!finished) {
    return pc;
  }
  [[clang::musttail]] return resume(c, cache, pc + size, w, ra, bias);
}

template <Op op, bool two>
XE_INTERP_TAIL uint32_t vectors(Context* c, DispatchCache* cache, uint32_t pc,
                                uint32_t w, uint32_t ra, Mapping bias) {
  const auto& p = cache->whole_streams[slot(pc)];
  if (p.pc != pc || ra - pc < p.size) {
    [[clang::musttail]] return unchain(c, cache, pc, w, ra, bias);
  }
  uint32_t a = p.inputs[0].start(c->r);
  uint32_t b = two ? p.inputs[1].start(c->r) : 0;
  uint32_t d = p.output.start(c->r);
  const bool njm = (c->vscr_vec.u32[3] & 0x10000) != 0;
  const auto* text = bias.low + pc;
  uint64_t ctr = c->ctr;
  for (;;) {
    if (unsafe_store(d) || may_be_mmio(a) || (two && may_be_mmio(b)) ||
        !unchanged(cache, p, text)) {
      break;
    }
    auto load_vec = [&](unsigned v, uint32_t address) {
      auto* mem = bias.translate(c, address & ~15u);
      vst1q_u8(c->v[v].u8, vrev32q_u8(vld1q_u8(mem)));
    };
    load_vec(p.inputs[0].reg, a);
    if constexpr (two) {
      load_vec(p.inputs[1].reg, b);
    }
    // Reuse the arithmetic of the ordinary handler. It snapshots sources
    // before writing, including an aliased coefficient or output register.
    vector_float(c, op, op != Op::vmaddfp, p.vd, p.va, p.vb, p.vc, njm);
    if (p.ramp) {
      vector_float(c, Op::vaddfp128, true, p.factor, p.factor, p.delta, 0, njm);
    }
    vst1q_u8(bias.translate(c, d & ~15u),
             vrev32q_u8(vld1q_u8(c->v[p.output.reg].u8)));
    a += p.inputs[0].stride;
    if constexpr (two) {
      b += p.inputs[1].stride;
    }
    d += p.output.stride;
    if (!uint32_t(--ctr) ||
        __atomic_load_n(&c->preempt_requested, __ATOMIC_RELAXED)) {
      break;
    }
  }
  const uint64_t completed = c->ctr - ctr;
  for (unsigned i = 0; i < p.num_adds; ++i) {
    c->r[p.adds[i].reg] += completed * uint64_t(p.adds[i].amount);
  }
  c->ctr = ctr;
  if (!completed || uint32_t(ctr)) {
    return pc;
  }
  [[clang::musttail]] return resume(c, cache, pc + p.size, w, ra, bias);
}

inline bool advance(uint32_t word, unsigned reg) {
  return (word >> 26) == 14 && ((word >> 21) & 31) == reg &&
         ((word >> 16) & 31) == reg;
}

__attribute__((noinline)) Handler build(Context* c, DispatchCache* cache,
                                        uint32_t pc, uint32_t ra) {
  if (pc < 0x80040000u || pc >= 0x90000000u) {
    return nullptr;
  }
  unsigned limit = std::min({48u, 4096u - (pc & 4095), ra - pc});
  if (limit < 12) {
    return nullptr;
  }
  uint32_t head = instruction(c, pc);
  unsigned major = head >> 26;
  WholeStream p{};
  p.pc = pc;
  auto get = [&](unsigned i) {
    auto w = instruction(c, pc + i * 4);
    p.words[i] = xe::byte_swap(w);
    return w;
  };
  p.words[0] = xe::byte_swap(head);
  if (major == 32 || major == 33 || (major == 58 && (head & 3) <= 1)) {
    bool wide = major == 58;
    bool update = wide ? (head & 1) : major == 33;
    p.size = update ? 12 : 20;
    if (limit < p.size ||
        get(p.size / 4 - 1) != (0x42000000u | uint16_t(4 - p.size))) {
      return nullptr;
    }
    uint32_t store = get(update ? 1 : 2);
    if ((store >> 26) != major + 4 ||
        (wide && (store & 3) != unsigned(update))) {
      return nullptr;
    }
    p.value = (head >> 21) & 31;
    p.src = (head >> 16) & 31;
    p.dst = (store >> 16) & 31;
    if (!p.src || !p.dst || p.src == p.dst || p.value == p.src ||
        p.value == p.dst || p.value != ((store >> 21) & 31)) {
      return nullptr;
    }
    p.src_disp = int16_t(wide ? head & ~3u : head);
    p.dst_disp = int16_t(wide ? store & ~3u : store);
    if (update) {
      p.src_step = p.src_disp;
      p.dst_step = p.dst_disp;
    } else {
      uint32_t left = get(1), right = get(3);
      if (!advance(left, p.src) || !advance(right, p.dst)) {
        return nullptr;
      }
      p.src_step = int16_t(left);
      p.dst_step = int16_t(right);
    }
    cache->whole_streams[slot(pc)] = p;
    if (wide) {
      return update ? copy<uint64_t, 12> : copy<uint64_t, 20>;
    }
    return update ? copy<uint32_t, 12> : copy<uint32_t, 20>;
  }
  if ((head & 0xfc0007f3) != 0x100000c3 || !cvars::interp_vector_loops) {
    return nullptr;
  }
  // Pointer increments are affine. Preserve the offset at each access
  // separately from the total increment carried to the following iteration.
  uint32_t offset[32]{};
  unsigned loads = 0;
  bool stored = false;
  Op op = Op::kInvalid;
  for (unsigned i = 0; (i + 1) * 4 <= limit; ++i) {
    uint32_t w = i ? get(i) : head;
    uint8_t a = (w >> 16) & 31, b = (w >> 11) & 31, d = (w >> 21) & 31;
    if (a && advance(w, a)) {
      if (p.num_adds == 3) {
        return nullptr;
      }
      p.adds[p.num_adds++] = {a, int16_t(w)};
      offset[a] += int16_t(w);
      continue;
    }
    if (w == (0x42000000u | uint16_t(-4 * i))) {
      if (!stored || !p.num_adds || i < 4 || i > 8) {
        return nullptr;
      }
      p.size = (i + 1) * 4;
      auto stride = [&](WholeStream::Address& v) {
        v.stride = offset[v.base] + offset[v.index];
      };
      for (unsigned j = 0; j < loads; ++j) {
        stride(p.inputs[j]);
      }
      stride(p.output);
      cache->whole_streams[slot(pc)] = p;
      switch (op) {
        case Op::vmulfp128:
          return loads == 2 ? vectors<Op::vmulfp128, true>
                            : vectors<Op::vmulfp128, false>;
        case Op::vaddfp128:
          return loads == 2 ? vectors<Op::vaddfp128, true>
                            : vectors<Op::vaddfp128, false>;
        case Op::vsubfp128:
          return loads == 2 ? vectors<Op::vsubfp128, true>
                            : vectors<Op::vsubfp128, false>;
        case Op::vmaddfp:
          return loads == 2 ? vectors<Op::vmaddfp, true>
                            : vectors<Op::vmaddfp, false>;
        default:
          return nullptr;
      }
    }
    if (stored) {
      return nullptr;
    }
    // Speculative words may be data. Do not call the asserting decoder.
    Op kind = Op::kInvalid;
    if ((w & 0xfc0007f3u) == 0x100000c3u) {
      kind = Op::lvx128;
    } else if ((w & 0xfc0007f3u) == 0x100001c3u) {
      kind = Op::stvx128;
    } else if ((w & 0xfc00003fu) == 0x1000002eu) {
      kind = Op::vmaddfp;
    } else if ((w & 0xfc0003d0u) == 0x14000010u) {
      kind = Op::vaddfp128;
    } else if ((w & 0xfc0003d0u) == 0x14000050u) {
      kind = Op::vsubfp128;
    } else if ((w & 0xfc0003d0u) == 0x14000090u) {
      kind = Op::vmulfp128;
    } else {
      return nullptr;
    }
    if (kind == Op::lvx128 || kind == Op::stvx128) {
      WholeStream::Address v{a, b, uint8_t(d | ((w & 12) << 3)),
                             offset[a] + offset[b], 0};
      if (kind == Op::lvx128) {
        if (loads == 2 || op != Op::kInvalid) {
          return nullptr;
        }
        p.inputs[loads++] = v;
      } else {
        if (op == Op::kInvalid || p.vd != v.reg) {
          return nullptr;
        }
        p.output = v;
        stored = true;
      }
      continue;
    }
    if (!loads) {
      return nullptr;
    }
    if (kind == Op::vmaddfp && op == Op::kInvalid) {
      p.vd = d;
      p.va = a;
      p.vb = b;
      p.vc = (w >> 6) & 31;
      op = kind;
      continue;
    }
    d |= (w & 12) << 3;
    a |= (w & 32) | ((w >> 4) & 64);
    b |= (w & 3) << 5;
    if (op == Op::kInvalid && (kind == Op::vmulfp128 || kind == Op::vaddfp128 ||
                               kind == Op::vsubfp128)) {
      p.vd = d;
      p.va = a;
      p.vb = b;
      op = kind;
    } else if (kind == Op::vaddfp128 && !p.ramp && a == d) {
      p.ramp = true;
      p.factor = a;
      p.delta = b;
    } else {
      return nullptr;
    }
  }
  return nullptr;
}
}  // namespace whole_stream
