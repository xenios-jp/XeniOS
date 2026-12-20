/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// Fold pointer updates only after proving that every address belongs to
// one of two affine streams. Preserve all intervening line clears. A guest
// register supplying the prefetch distance stays a checked runtime input.
bool lower_copy(TransferRun& p) {
  unsigned n = p.count / 2;
  if (p.count != 2 * n || (n != 4 && n != 8)) {
    return false;
  }
  unsigned src = p.lines[0].base, dst = p.lines[n].base,
           first = p.lines[0].first;
  if (!src || !dst || src == dst || first + n * 8 > 129) {
    return false;
  }
  unsigned scratch = 0, offset = 0, bias = 0;
  int distance = -1;
  for (unsigned j = 0; j < p.count; ++j) {
    const auto& op = p.lines[j];
    unsigned i = j % n;
    if (op.load != (j < n) || op.base != (j < n ? src : dst) ||
        op.first != first + i * 8 || op.last != p.lines[i].last ||
        (i + 1 < n && op.last != op.first + 7)) {
      return false;
    }
    if (op.zero_base) {
      if (op.zero_base != dst) {
        return false;
      }
      unsigned index = op.zero_index;
      if (scratch && index == scratch) {
        if (j < n && distance < 0) {
          distance = int(j);
        }
        if (distance < 0 || (j < n && offset != j - unsigned(distance)) ||
            j >= n) {
          return false;
        }
      } else {
        if (j < n || !index || index == src || index == dst ||
            (bias && bias != index) || distance < 0) {
          return false;
        }
        bias = index;
      }
    }
    if (op.advance != op.base && op.increment != op.base) {
      return false;
    }
    unsigned extra = op.advance == op.base ? op.increment : op.advance;
    if (extra) {
      if (extra != scratch) {
        return false;
      }
      ++offset;
    }
    if (op.clear) {
      if (scratch || op.clear == src || op.clear == dst || op.clear == bias) {
        return false;
      }
      scratch = op.clear;
      offset = 0;
    }
  }
  if (distance < 0) {
    distance = 0;
  }
  for (unsigned j = 0; j < p.count; ++j) {
    const auto& op = p.lines[j];
    if (bool(op.zero_base) != (distance != 0 && j >= unsigned(distance) &&
                               j < n + unsigned(distance))) {
      return false;
    }
  }
  if (distance && (!scratch || !bias || unsigned(distance) * 2 != n)) {
    return false;
  }
  p.scratch = scratch;
  p.end_offset = offset * 128;
  p.bias = bias;
  return true;
}

template <unsigned n>
inline __attribute__((always_inline)) bool execute_copy(Context* c,
                                                        DispatchCache* cache,
                                                        const TransferRun& p) {
  const auto src = p.lines[0].base, dst = p.lines[n].base;
  uint32_t a = c->r[src], b = c->r[dst];
  if (((a | b) & 127) || (a & 4095) > 4096 - 128 * n ||
      (b & 4095) > 4096 - 128 * n || (b >= 0x80000000u && b < 0x90000000u) ||
      may_be_mmio(a) || may_be_mmio(b) ||
      (p.bias && uint32_t(c->r[p.bias]) != n * 64)) {
    return false;
  }
  auto* in = cache->Translate(c, a);
  auto* out = cache->Translate(c, b);
  auto* v = c->v + p.lines[0].first;
  auto& last = c->v[p.lines[n - 1].last];
  for (unsigned i = 0; i < n; ++i) {
#pragma clang loop unroll(full)
    for (unsigned j = 0; j < 8; ++j) {
      auto& reg = (i == n - 1 && j == 7) ? last : v[8 * i + j];
      vst1q_u8(reg.u8, vrev32q_u8(vld1q_u8(in + 128 * i + 16 * j)));
    }
    if (p.bias && i >= n / 2) {
      std::memset(out + 128 * (i - n / 2), 0, 128);
    }
  }
  for (unsigned i = 0; i < n; ++i) {
#pragma clang loop unroll(full)
    for (unsigned j = 0; j < 8; ++j) {
      auto& reg = (i == n - 1 && j == 7) ? last : v[8 * i + j];
      vst1q_u8(out + 128 * i + 16 * j, vrev32q_u8(vld1q_u8(reg.u8)));
    }
    if (p.bias && i < n / 2) {
      std::memset(out + 128 * (i + n / 2), 0, 128);
    }
  }
  c->r[src] += 128 * n;
  c->r[dst] += 128 * n;
  if (p.scratch) {
    c->r[p.scratch] = p.end_offset;
  }
  return true;
}

// Combine consecutive vector transfers and address updates. No memory
// operation moves past another, even with aliased pointers. Use the vector
// register file itself as the temporary so a later exit sees every result.
XE_INTERP_TAIL uint32_t transfer_run(Context* c, DispatchCache* cache,
                                     uint32_t pc, uint32_t w, uint32_t ra,
                                     Mapping bias) {
  const auto& plan = cache->transfers[(pc >> 5) & 3];
  if (plan.pc != pc || ra - pc < plan.length) {
    [[clang::musttail]] return unchain(c, cache, pc, w, ra, bias);
  }
  if (std::memcmp(bias.low + pc, plan.words, plan.length)) {
    auto live = bias.instruction(pc);
    [[clang::musttail]] return refill(c, cache, pc, live, ra, bias);
  }
  auto* r = c->r;
  auto* t = r + plan.offsets;
  auto diff = (vld1q_u64(t) ^ uint64x2_t{16, 32}) |
              (vld1q_u64(t + 2) ^ uint64x2_t{48, 64}) |
              (vld1q_u64(t + 4) ^ uint64x2_t{80, 96});
  if (vmaxvq_u32(vreinterpretq_u32_u64(diff)) || t[6] != 112) {
    [[clang::musttail]] return plan.fallback(c, cache, pc, w, ra, bias);
  }
  bool copied =
      plan.copy && (plan.count == 8 ? execute_copy<4>(c, cache, plan)
                                    : execute_copy<8>(c, cache, plan));
  if (!copied) {
    for (unsigned j = 0; j < plan.count; ++j) {
      const auto& line = plan.lines[j];
      uint32_t address = r[line.base];
      // Bail out before the first noncoalescible instruction, never before
      // a previous transfer. A zero or store must not patch a later word.
      if ((address & 15) || (address & 4095) > 4096 - 128 ||
          may_be_mmio(address) ||
          (!line.load && address >= 0x80000000u && address < 0x90000000u)) {
        return pc + 4 * line.pc_offset;
      }
      auto* ptr = bias.translate(c, address);
      auto* v = c->v + line.first;
      if (line.load) {
#pragma clang loop unroll(full)
        for (unsigned k = 0; k < 7; ++k) {
          vst1q_u8(v[k].u8, vrev32q_u8(vld1q_u8(ptr + 16 * k)));
        }
        vst1q_u8(c->v[line.last].u8, vrev32q_u8(vld1q_u8(ptr + 112)));
      } else {
#pragma clang loop unroll(full)
        for (unsigned k = 0; k < 7; ++k) {
          vst1q_u8(ptr + 16 * k, vrev32q_u8(vld1q_u8(v[k].u8)));
        }
        vst1q_u8(ptr + 112, vrev32q_u8(vld1q_u8(c->v[line.last].u8)));
      }
      if (line.zero_base) {
        uint32_t dest =
            uint32_t(r[line.zero_base] + r[line.zero_index]) & ~127u;
        if ((dest >= 0x80000000u && dest < 0x90000000u) || may_be_mmio(dest)) {
          return pc + 4 * line.zero_pc;
        }
        std::memset(bias.translate(c, dest), 0, 128);
      }
      if (line.advance) {
        r[line.advance] += 128;
      }
      if (line.increment) {
        r[line.increment] += 128;
      }
      if (line.clear) {
        r[line.clear] = 0;
      }
    }
  }
  uint32_t next = pc + plan.length;
  if (next == ra || !(next & 4095)) {
    return next;
  }
  uint32_t live = bias.instruction(next);
  auto& slot = cache->entries[(next >> 2) & DispatchCache::kEntryMask];
  auto fn = slot.resolve(live);
  [[clang::musttail]] return fn(c, cache, next, live, ra, bias);
}

__attribute__((noinline)) Handler build_transfer_run(Context* c,
                                                     DispatchCache* cache,
                                                     uint32_t pc, uint32_t w,
                                                     uint32_t ra) {
  TransferRun p{};
  p.pc = pc;
  unsigned limit = std::min({256u, (4096 - (pc & 4095)) / 4, (ra - pc) / 4});
  auto fetch = [&](unsigned i) {
    auto live = instruction(c, pc + 4 * i);
    p.words[i] = xe::byte_swap(live);
    return live;
  };
  constexpr uint32_t mask = 0xfc0007f3;
  unsigned i = 0;
  p.offsets = (instruction(c, pc + 4) >> 16) & 31;
  if (!p.offsets || p.offsets > 25) {
    return nullptr;
  }
  auto writable = [&](unsigned reg) { return reg && (reg - p.offsets >= 7); };
  while (i + 8 <= limit && p.count < 16) {
    auto word = fetch(i);
    uint32_t form = word & mask;
    bool load = form == 0x100000c3;
    if (!load && form != 0x10000503 && form != 0x100001c3) {
      break;
    }
    auto& line = p.lines[p.count];
    line.pc_offset = i;
    line.load = load;
    line.first = ((word >> 21) & 31) | ((word & 12) << 3);
    line.base = (word >> 11) & 31;
    if ((word & 0x1f0000) || line.first > 121) {
      break;
    }
    bool ok = true;
    for (unsigned k = 1; k < 8; ++k) {
      auto f = fetch(i + k);
      unsigned reg = ((f >> 21) & 31) | ((f & 12) << 3);
      if ((f & (mask | 0xf800)) != (word & (mask | 0xf800)) ||
          ((f >> 16) & 31) != p.offsets + k - 1 ||
          (k < 7 && reg != line.first + k)) {
        ok = false;
        break;
      }
      line.last = reg;
    }
    if (!ok) {
      break;
    }
    i += 8;
    while (i < limit) {
      uint32_t x = fetch(i);
      unsigned d = (x >> 21) & 31, a = (x >> 16) & 31, b = (x >> 11) & 31;
      if ((x & 0xfc0007ff) == 0x7c0000ac || (x & 0xfc0007ff) == 0x7c00022c) {
        // dcbf and dcbt are hints with no architectural state here.
      } else if ((x & 0xffe007ff) == 0x7c2007ec && a && !line.zero_base &&
                 !line.advance && !line.clear) {
        line.zero_base = a;
        line.zero_index = b;
        line.zero_pc = i;
      } else if ((x & 0xfc00ffff) == 0x38000080 && a == d && writable(a) &&
                 !line.clear && !line.increment) {
        if (line.advance) {
          line.increment = d;
        } else {
          line.advance = d;
        }
      } else if ((x & 0xfc0007ff) == 0x7c000278 && d == a && a == b &&
                 writable(a) && !line.clear) {
        line.clear = a;
      } else {
        break;
      }
      ++i;
    }
    ++p.count;
  }
  if (p.count < 3 || xe::byte_swap(p.words[0]) != w) {
    return nullptr;
  }
  p.copy = lower_copy(p);
  p.length = 4 * i;
  p.fallback = decode_handler(w, 0);
  cache->transfers[(pc >> 5) & 3] = p;
  return transfer_run;
}
