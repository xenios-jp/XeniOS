/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// A direct-mapped cache of compiled-in handlers, private to a guest thread.
// Always match the live guest word. Patches, stores and overlay replacements
// need no instruction-cache invalidation protocol. Nothing here is executable
// memory or tied to a game address.
namespace {
// Every entry and target within a tail chain uses the same private
// convention. The ordinary ABI is retained on unsupported compilers.
#if defined(__clang__) && __has_attribute(preserve_none)
#define XE_INTERP_TAIL __attribute__((preserve_none))
#else
#define XE_INTERP_TAIL
#endif
struct DispatchCache;
struct Mapping;
using Handler = uint32_t(XE_INTERP_TAIL*)(Context*, DispatchCache*, uint32_t,
                                          uint32_t, uint32_t, Mapping);
// A dataflow plan for a CTR loop over one or more vector streams.
// All addresses and coefficients remain guest inputs.
struct VectorLoop {
  struct MemoryOp {
    uint8_t reg, base, index;
    uint32_t address(const uint64_t* r) const {
      return uint32_t((base ? r[base] : 0) + r[index]) & ~15u;
    }
  };
  struct Product {
    uint8_t dest, lhs, addend, factor;
  };
  struct Advance {
    uint8_t dest, step;
  };
  struct Increment {
    uint8_t dest;
    int16_t amount;
  };
  uint32_t pc, size;
  uint32_t words[32];
  MemoryOp loads[8], stores[4];
  Product products[4];
  Advance ramps[4];
  Increment adds[4];
  unsigned num_loads, num_stores, num_products, num_ramps, num_adds;
};

#if defined(__clang__) && __has_attribute(musttail)
__attribute__((noinline)) XE_INTERP_TAIL uint32_t refill(Context*,
                                                         DispatchCache*,
                                                         uint32_t, uint32_t,
                                                         uint32_t, Mapping);
#endif
// A bounded run of VMX cache-line operations. The offsets are a live
// register table shared by every transfer, checked once at entry.
struct TransferRun {
  struct Line {
    uint8_t pc_offset, base, first, last;
    bool load;
    uint8_t zero_base, zero_index, zero_pc;
    uint8_t advance, increment, clear;
  };
  uint32_t pc, length, count, offsets;
  uint16_t end_offset;
  uint8_t scratch, bias;
  bool copy;
  Handler fallback;
  Line lines[16];
  uint32_t words[256];
};
// The dynamic guard usually protects more than eight guest instructions.
// Compare both sources in place. The final pair may overlap bytes already
// checked but never reaches another page or a later instruction.
__attribute__((always_inline)) inline bool matching_code(
    const uint8_t* live, const uint32_t* recorded, uint32_t bytes) {
  const auto* saved = reinterpret_cast<const uint8_t*>(recorded);
  if (bytes < 32) {
    // The decoder emits complete words. This fallback also handles empty
    // segments before a branch when the caller is a scalar region.
    for (uint32_t i = 0; i < bytes; i += 4) {
      uint32_t word;
      std::memcpy(&word, live + i, sizeof(word));
      if (word != recorded[i / 4]) {
        return false;
      }
    }
    return true;
  }
  auto delta = [&](uint32_t i) {
    return veorq_u8(vld1q_u8(live + i), vld1q_u8(saved + i));
  };
  uint8x16_t left = vdupq_n_u8(0);
  uint8x16_t right = vdupq_n_u8(0);
  const uint32_t last = bytes - 32;
  for (uint32_t i = 0; i < last; i += 32) {
    left = vorrq_u8(left, delta(i));
    right = vorrq_u8(right, delta(i + 16));
  }
  left = vorrq_u8(left, delta(last));
  right = vorrq_u8(right, delta(last + 16));
  return !vmaxvq_u32(vreinterpretq_u32_u8(vorrq_u8(left, right)));
}

// Keep both guest memory bases in arguments across the handler chain.
// Select between them only after computing the full guest address.
// Existing access checks, RAM ordering and byte conversion are unchanged.
struct Mapping {
  uint8_t* low;
  uint8_t* high;
  // Keep the same live word checks after every instruction. The lower
  // mapping is the existing virtual code base, already in an argument.
  inline uint32_t instruction(uint32_t pc) const {
    uint32_t word;
    std::memcpy(&word, low + pc, sizeof(word));
    return xe::byte_swap(word);
  }
  inline uint8_t* translate(Context* c, uint32_t addr) const {
#if XE_PLATFORM_WIN32
    return c->TranslateVirtual(addr);
#else
    return (addr >= 0xe0000000u ? high : low) + addr;
#endif
  }
};
static_assert(sizeof(Mapping) == 2 * sizeof(void*));
// A private, lazy cache of straight-line arithmetic and memory operations.
// Store only data and pointers to ordinary compiled handlers.
struct ScalarRegion {
  struct Args {
    uint8_t d, a, b, z;
    uint32_t imm;
  };
  struct Pair;
  using Step = uint32_t (*)(Context*, DispatchCache*, uint32_t, const Pair*,
                            uint64_t, double, Mapping);
  struct Pair {
    Step fn;
    Args left, right;
  };
  static constexpr unsigned kLimit = 64;
  uint32_t pc, size;
  // Mask of external FPR inputs and the PC of the first FP computation.
  uint32_t inputs, first_math;
  bool counted;
  uint32_t words[kLimit];
  Pair pairs[kLimit / 2 + 1];
};

#include "xenia/cpu/backend/interpreter_loop_layout.inc"
#include "xenia/cpu/backend/interpreter_stream_layout.inc"
#include "xenia/cpu/backend/interpreter_trace_layout.inc"
struct DispatchCache {
  struct Entry {
    Handler fn;
    uint32_t word;
    uint32_t visits = 0;
    // Both fields belong to this thread. Load the pointer alongside
    // the complete live-word tag before selecting the continuation.
    inline Handler resolve(uint32_t live) const {
#if defined(__clang__) && defined(__aarch64__) && defined(__LITTLE_ENDIAN__)
      static_assert(sizeof(Entry) == 16 && offsetof(Entry, word) == 8);
      uint64_t metadata;
      std::memcpy(&metadata, reinterpret_cast<const uint8_t*>(this) + 8,
                  sizeof(metadata));
      Handler target = fn;
      // Keep both reads together. This emits no instruction and captures
      // no permanent state. The tag still guards every indirect transfer.
      __asm__("" : "+r"(target), "+r"(metadata));
      if (__builtin_expect(uint32_t(metadata) != live, 0)) {
        // Avoid if-converting a predicted hit into a load-to-select
        // dependency. This marker emits no code on either path.
        __asm__ volatile("");
        return refill;
      }
      return target;
#else
      return word == live ? fn : refill;
#endif
    }
  };
  // Each branch holds two 16-bit links. Use the entire index space
  // so distinct hot guest pages displace one another less often.
  static constexpr unsigned kEntryMask = 0xffff;
  Entry entries[kEntryMask + 1];
  // The last eighth of guest memory may have a different host bias.
  // Index by the high three address bits, avoiding a branch or a second
  // pointer selection on every scalar and vector transfer.
  uint8_t* bases[8];
  inline Mapping mapping() const { return {bases[0], bases[7]}; }
  struct Operand {
    uint8_t d, a, b, shift;
    uint32_t imm;
  };
  struct Block {
    uint8x16_t code;
    Operand ops[4];
    Handler second;
    uint32_t pc, next_index;
  };
  static_assert(sizeof(Block) == 64);
  static constexpr unsigned kBlockMask = 4095;
  // Only read after filling a dispatch slot. Leave untouched slots cold.
  Block blocks[kBlockMask + 1];
  // The entry and the plan are installed together on this guest thread.
  // The complete PC disambiguates aliases in the smaller plan cache.
  struct Path {
    uint32_t pc, target, links;
    uint32_t code[8];
    Operand args[8];
  };
  static_assert(sizeof(Path) <= 112);
  static constexpr unsigned kPathMask = 2047;
  Path paths[kPathMask + 1];
  struct Reduction {
    uint8x16_t code[2];
    uint32_t pc, mask;
    uint8_t size, offset, shift, index, base, table, counter, linear, indexed,
        acc;
    int16_t disp, step, delta, stride;
  };
  Reduction reductions[32];
  TransferRun transfers[4];
  VectorLoop loops[16];
  std::unique_ptr<ScalarRegion> scalar_regions[64];
  InterpreterImports imports;
  std::unique_ptr<WholeLoop> whole_loops[16];
  WholeStream whole_streams[32];
  // Four candidates per set. Keep the index in the already allocated dispatch
  // entry, so the common path never has to search all four candidates.
  static constexpr unsigned kTraceSets = 32;
  static constexpr unsigned kTraceWays = 4;
  static constexpr unsigned kTraceMask = kTraceSets * kTraceWays - 1;
  static_assert(std::has_single_bit(kTraceSets) &&
                std::has_single_bit(kTraceWays));
  std::unique_ptr<TracePlan> traces[kTraceMask + 1];
  uint8_t replacement[kTraceSets]{};
  const bool use_traces = cvars::interp_traces;
  const bool use_blocks;
  const bool use_sequences;
  const bool use_regions;
  const bool use_whole_loops;

  static constexpr uint32_t kUpper = 0xe0000000u;
  explicit DispatchCache(Context* c)
      : use_blocks(cvars::interp_blocks),
        use_sequences(cvars::interp_sequences),
        use_regions(use_sequences && use_blocks && cvars::interp_regions),
        use_whole_loops(use_regions && cvars::interp_whole_loops) {
    for (auto& base : bases) {
      base = c->virtual_membase;
    }
    bases[7] = c->TranslateVirtual(kUpper) - kUpper;
    // A real zero word must take the slow path too. Give empty slots
    // a valid target so that every dispatch needs just one word test.
#if defined(__clang__) && __has_attribute(musttail)
    std::fill_n(entries, kEntryMask + 1, Entry{refill, 0});
#endif
  }

  uint8_t* Translate(Context* c, uint32_t addr) const {
#if XE_PLATFORM_WIN32
    return c->TranslateVirtual(addr);
#else
    return bases[addr >> 29] + addr;
#endif
  }
};
struct InterpreterState {
  Reservation reservation;
  uint64_t last_delay_tick = 0;
  uint32_t last_delay_pc = 0;
  std::unique_ptr<DispatchCache> cache;
};
InterpreterState& state_for(void* ctx) {
  return *reinterpret_cast<InterpreterState*>(static_cast<uint8_t*>(ctx) -
                                              sizeof(InterpreterState));
}
static_assert(sizeof(InterpreterState) <= 4096);
#if defined(__clang__) && __has_attribute(musttail)
Handler decode_handler(uint32_t w, unsigned successor);
XE_INTERP_TAIL uint32_t slow(Context*, DispatchCache*, uint32_t pc, uint32_t,
                             uint32_t, Mapping) {
  return pc;
}
#if XE_PLATFORM_APPLE
inline unsigned activity_group(Op op) {
  return op == Op::kInvalid ? 6u : unsigned(ppc::GetOpcodeInfo(op).group);
}
#endif

// Keep the decoder and thread-local lookups off the idle path. Each refill
// reaches exactly one of the ordinary or specialized installation sites.
inline void note_refill(DispatchCache* cache, uint32_t pc, uint32_t w,
                        bool specialized) {
#if XE_PLATFORM_APPLE
  if (auto* s = activity::Recording()) {
    ++s->refills;
    ++s->decode[activity_group(ppc::LookupOpcode(w))];
    s->specialized += specialized;
    s->replacements +=
        cache->entries[(pc >> 2) & DispatchCache::kEntryMask].fn != refill;
  }
#endif
}
inline uint32_t instruction(Context* c, uint32_t pc) {
  uint32_t v;
  std::memcpy(&v, c->virtual_membase + pc, 4);
  return xe::byte_swap(v);
}
inline __attribute__((always_inline)) bool stream_steps(Context* c,
                                                        uint32_t& next,
                                                        uint32_t& word,
                                                        uint32_t ra) {
  auto* r = c->r;
  for (int i = 0; i < 5; ++i) {
    if ((word >> 26) == 14) {
      unsigned base_reg = (word >> 16) & 31;
      r[(word >> 21) & 31] = (base_reg ? r[base_reg] : 0) + int16_t(word);
    } else if ((word & 0xfc0007ff) != 0x7c0000ac &&
               (word & 0xfc0007ff) != 0x7c00022c) {
      break;
    }
    next += 4;
    if (next == ra || next >= 0xe0000000 ||
        next - kCallbackBase < kCallbackSize) {
      return false;
    }
    word = instruction(c, next);
  }
  return true;
}

inline bool special_single(double number) {
  uint64_t bits = std::bit_cast<uint64_t>(number) << 1;
  return bits &&
         (bits - (uint64_t(1023 - 149) << 53)) >= (uint64_t(128 + 149) << 53);
}
#include "xenia/cpu/backend/interpreter_blocks.inc"
#include "xenia/cpu/backend/interpreter_scalar_regions.inc"
#include "xenia/cpu/backend/interpreter_sequences.inc"
#include "xenia/cpu/backend/interpreter_trace_blocks.inc"
#include "xenia/cpu/backend/interpreter_transfers.inc"
#include "xenia/cpu/backend/interpreter_vector_loops.inc"

#include "xenia/cpu/backend/interpreter_streams.inc"
// Keep decode work out of the chain. An ordinary call on a cache miss
// causes Clang to spill registers on the hit path as well.
XE_INTERP_TAIL uint32_t refill(Context* c, DispatchCache* cache, uint32_t pc,
                               uint32_t w, uint32_t ra, Mapping bias) {
  // Filter ordinary loads before entering the stream decoder.
  bool stream = (w & 0xfc0007f3u) == 0x100000c3u;
  if ((w >> 26) == 32 || (w >> 26) == 33 || ((w >> 26) == 58 && (w & 3) <= 1)) {
    bool update = (w >> 26) == 33 || ((w >> 26) == 58 && (w & 1));
    unsigned back = update ? 8 : 16;
    stream =
        (pc & 4095) < 4096 - back && ra - pc > back &&
        bias.instruction(pc + back) == (0x42000000u | uint16_t(-int(back)));
  }
  if (stream && cache->use_whole_loops) {
    if (auto fn = whole_stream::build(c, cache, pc, ra)) {
      note_refill(cache, pc, w, true);
      cache->entries[(pc >> 2) & DispatchCache::kEntryMask] = {fn, w};
      [[clang::musttail]] return fn(c, cache, pc, w, ra, bias);
    }
  }
  // Reserve the region prologue for longer arithmetic and memory runs.
  if (((w >> 26) == 59 || (w & 0xfc0007ff) == 0x7c00042e || (w >> 26) == 7 ||
       (w >> 26) == 38 || (w & 0xfc0007ff) == 0x7c000670) &&
      cache->use_regions && scalar_region::install(c, cache, pc, w, ra)) {
    note_refill(cache, pc, w, true);
    cache->entries[(pc >> 2) & DispatchCache::kEntryMask] = {
        scalar_region::execute, w};
    [[clang::musttail]] return scalar_region::execute(c, cache, pc, w, ra,
                                                      bias);
  }
  // Only probe within one executable page and before the return sentinel.
  if (cache->use_blocks && cache->use_sequences && cache->use_traces &&
      ((short_path::heads >> (w >> 26)) & 1u) && (pc & 4095) <= 4096 - 12 &&
      ra - pc >= 12 &&
      ((short_path::followers[w >> 26] >> (bias.instruction(pc + 4) >> 26)) &
       1u)) {
    if (auto fn = short_path::build(cache, pc, w, ra, bias)) {
      note_refill(cache, pc, w, true);
      cache->entries[(pc >> 2) & DispatchCache::kEntryMask] = {fn, w};
      [[clang::musttail]] return fn(c, cache, pc, w, ra, bias);
    }
  }
  // Skip decoding a four-op block when the first opcode can't
  // produce an eligible head. Keep ordinary dispatch in a small path.
  constexpr uint64_t heads = (1ull << 4) | (1ull << 14) | (1ull << 15) |
                             (1ull << 21) | (1ull << 31) | (1ull << 32) |
                             (1ull << 34) | (1ull << 48);
  // Prefer short mixed tests with dedicated exits to generic blocks.
  constexpr uint64_t test_heads = (1ull << 14) | (1ull << 21) | (1ull << 32) |
                                  (1ull << 34) | (1ull << 58) | (1ull << 31) |
                                  (1ull << 48);
  if (cache->use_blocks && cache->use_sequences && (pc & 4095) <= 4096 - 16 &&
      ra - pc >= 12 && ((test_heads >> (w >> 26)) & 1)) {
    uint32_t second = bias.instruction(pc + 4);
    if (((w >> 26) == 48 && (second >> 26) == 48 && ra - pc >= 16) ||
        (second >> 27) == 5 ||
        ((second & ~0x200000u) == 0x7c0004ac && ra - pc >= 16)) {
      if (Handler fn = build_test(c, cache, pc, w)) {
        note_refill(cache, pc, w, true);
        cache->entries[(pc >> 2) & DispatchCache::kEntryMask] = {fn, w};
        [[clang::musttail]] return fn(c, cache, pc, w, ra, bias);
      }
    }
  }
  if (!((heads >> (w >> 26)) & 1)) {
    note_refill(cache, pc, w, false);
    [[clang::musttail]] return unchain(c, cache, pc, w, ra, bias);
  }
  if (cache->use_blocks && (pc & 4095) <= 4096 - 16 && ra - pc >= 16) {
    Handler fn = nullptr;
    if ((w >> 26) == 4) {
      if ((pc & 4095) <= 4096 - 32 && ra - pc >= 32) {
        if (cache->use_sequences && (w & 0xfc1f07f3) == 0x100000c3 &&
            pc >= 0x80000000u && pc < 0x90000000u && (pc & 4095) <= 4096 - 96 &&
            ra - pc >= 96 &&
            (bias.instruction(pc + 28) & 0xfc0007f3) == 0x100000c3) {
          fn = build_transfer_run(c, cache, pc, w, ra);
        }
        if (!fn) {
          fn = build_transfer(c, cache, pc, w);
        }
      }
      if (!fn && (w & 0xfc0007f3) == 0x100000c3 && cvars::interp_vector_loops) {
        fn = build_vector_loop(c, cache, pc, ra);
      }
    } else {
      if (cache->use_sequences && (w >> 26) == 21 && (pc & 4095) <= 4096 - 32) {
        unsigned load = bias.instruction(pc + 4) >> 26;
        if (load == 50 || load == 51) {
          fn = build_reduction(c, cache, pc, w, ra);
        }
      }
      // Primary opcodes can disqualify a whole block without constructing
      // operands. The builder still checks exact encodings and live bytes.
      if (!fn) {
        constexpr uint64_t simple = heads & ~(1ull << 4);
        constexpr uint64_t third = simple | (1ull << 10) | (1ull << 11);
        constexpr uint64_t last =
            simple | (1ull << 16) | (1ull << 36) | (1ull << 38) | (1ull << 52);
        if (((simple >> (bias.instruction(pc + 4) >> 26)) &
             (third >> (bias.instruction(pc + 8) >> 26)) &
             (last >> (bias.instruction(pc + 12) >> 26))) &
            1) {
          fn = build_block(c, cache, pc, w);
        }
      }
    }
    if (fn) {
      note_refill(cache, pc, w, true);
      cache->entries[(pc >> 2) & DispatchCache::kEntryMask] = {fn, w};
      [[clang::musttail]] return fn(c, cache, pc, w, ra, bias);
    }
  }
  note_refill(cache, pc, w, false);
  [[clang::musttail]] return unchain(c, cache, pc, w, ra, bias);
}
inline Handler dispatch(DispatchCache* cache, uint32_t pc, uint32_t w) {
  auto& entry = cache->entries[(pc >> 2) & DispatchCache::kEntryMask];
  return entry.resolve(w);
}
#include "xenia/cpu/backend/interpreter_whole_loops.inc"

// A trace can hand off directly to a previously recognized loop.
#include "xenia/cpu/backend/interpreter_traces.inc"
// Recognize eight adjacent VMX128 transfers using an indexed displacement
// table. Check the current instruction bytes as a pair of NEON vectors and
// the live register values before coalescing any work. Fall back for page
// boundaries, aliases of code, unaligned stores and partial register runs.
template <Op op>
inline bool vector_line(Context* c, DispatchCache* cache, uint32_t pc,
                        uint32_t w, uint32_t ra) {
  if ((w & 0x001f0000) || (pc & 4095) > 4096 - 32 || ra - pc < 32) {
    return false;
  }
  unsigned first = ((w >> 21) & 31) | ((w & 12) << 3);
  if ((first & 31) > 24) {
    return false;
  }
  uint32_t addr = c->r[(w >> 11) & 31];
  if ((addr & 127) ||
      (op != Op::lvx128 && (pc < 0x80000000u || pc >= 0x90000000u ||
                            (addr >= 0x80000000u && addr < 0x90000000u)))) {
    return false;
  }
  auto* code = c->virtual_membase + pc;
  uint32x4_t lo = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(code)));
  uint32x4_t hi = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(code + 16)));
  unsigned index = (vgetq_lane_u32(lo, 1) >> 16) & 31;
  if (!index || index > 25) {
    return false;
  }
  auto base = vdupq_n_u32(w + (index << 16));
  auto exp0 = base + uint32x4_t{0, 0x200000, 0x410000, 0x620000};
  auto exp1 = base + uint32x4_t{0x830000, 0xa40000, 0xc50000, 0xe60000};
  exp0 = vsetq_lane_u32(w, exp0, 0);
  if (vmaxvq_u32((lo ^ exp0) | (hi ^ exp1))) {
    return false;
  }
  auto* offsets = &c->r[index];
  auto diff = (vld1q_u64(offsets) ^ uint64x2_t{16, 32}) |
              (vld1q_u64(offsets + 2) ^ uint64x2_t{48, 64}) |
              (vld1q_u64(offsets + 4) ^ uint64x2_t{80, 96});
  if (vmaxvq_u32(vreinterpretq_u32_u64(diff)) || offsets[6] != 112) {
    return false;
  }
  auto* data = cache->Translate(c, addr);
#pragma clang loop unroll(full)
  for (unsigned i = 0; i < 8; i++) {
    if constexpr (op == Op::lvx128) {
      vst1q_u8(c->v[first + i].u8, vrev32q_u8(vld1q_u8(data + i * 16)));
    } else {
      vst1q_u8(data + i * 16, vrev32q_u8(vld1q_u8(c->v[first + i].u8)));
    }
  }
  return true;
}
// Every hot instruction has its own dispatch site. Clang must turn the
// indirect tail call into a jump, even with optimization disabled.
template <Op op, unsigned successor = 0, bool word_form = false,
          bool register_base = false, bool record = false>
XE_INTERP_TAIL uint32_t run_hot(Context* c, DispatchCache* cache, uint32_t pc,
                                uint32_t w, uint32_t ra, Mapping bias) {
  const unsigned d = w >> 21 & 31, a = w >> 16 & 31, b = w >> 11 & 31;
  const uint64_t imm = int16_t(w);
  auto* r = c->r;
  // Nonzero address bases dominate normal loads and stores. Resolve
  // the r0 literal case when decoding, before entering the chain.
  uint64_t base = register_base ? r[a] : (a ? r[a] : 0);
  uint32_t ea = base + imm;
  uint32_t ex = base + r[b];
  uint64_t s = r[d], x = r[a], y = r[b];
  uint32_t next = pc + 4;
  // A call to the MMIO handler forces register saves on every access.
  // Return the unexecuted PC to the reference decoder instead. Test the
  // address before changing a register or making an update-form write.
  switch (op) {
    case Op::subfcx:
    case Op::subfex:
    case Op::addcx:
    case Op::addex: {
      constexpr bool sub = op == Op::subfcx || op == Op::subfex;
      uint64_t left = sub ? ~x : x;
      unsigned carry = op == Op::subfcx ? 1 : op == Op::addcx ? 0 : c->xer_ca;
      c->xer_ca = (uint64_t(uint32_t(left)) + uint32_t(y) + carry) >> 32;
      r[d] = left + y + carry;
      break;
    }
    case Op::mulldx:
      r[d] = x * y;
      break;
    case Op::divwux:
      r[d] = uint32_t(y) ? uint32_t(x) / uint32_t(y) : 0;
      break;
    case Op::divwx:
      // Widen before division so INT32_MIN / -1 is well-defined.
      r[d] = uint32_t(y) ? uint32_t(int64_t(int32_t(x)) / int32_t(y)) : 0;
      break;
    case Op::sldx:
      r[a] = y & 64 ? 0 : s << (y & 63);
      break;
    case Op::srdx:
      r[a] = y & 64 ? 0 : s >> (y & 63);
      break;
    case Op::sradx: {
      unsigned shift = y & 127;
      r[a] = int64_t(s) >> std::min(shift, 63u);
      c->xer_ca =
          int64_t(s) < 0 && (shift >= 64 || (s & ((1ull << shift) - 1)));
      break;
    }
    case Op::lhzu:
    case Op::lhau: {
      auto half = load_ram<uint16_t>(bias.translate(c, ea));
      r[d] = op == Op::lhau ? int16_t(half) : int(half);
      r[a] = base + imm;
      break;
    }
    case Op::stfsux:
      if (may_be_mmio(ex)) {
        return pc;
      }
      store_ram(bias.translate(c, ex), std::bit_cast<uint32_t>(float(c->f[d])));
      r[a] = base + y;
      break;
    case Op::fresx:
    case Op::frsqrtex:
      if (c->fpscr.value & 3) {
        return pc;
      }
      c->f[d] = op == Op::fresx ? ppc::EstimateReciprocalSingle(c->f[b])
                                : reciprocal_sqrt_estimate(c->f[b]);
      c->fpscr.value &= 0x0fffffff;
      c->fpscr_summary = 0;
      break;
    case Op::lvsl:
    case Op::lvsl128:
    case Op::lvsr:
    case Op::lvsr128: {
      constexpr bool ext = op == Op::lvsl128 || op == Op::lvsr128;
      constexpr bool left = op == Op::lvsl || op == Op::lvsl128;
      unsigned vd = d | (ext ? (w & 12) << 3 : 0);
      auto lanes =
          uint8x16_t{3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12};
      unsigned offset = ex & 15;
      vst1q_u8(c->v[vd].u8, lanes + vdupq_n_u8(left ? offset : 16 - offset));
      break;
    }
    case Op::stvlx:
    case Op::stvrx:
    case Op::stvrx128: {
      unsigned vd = d | (op == Op::stvrx128 ? (w & 12) << 3 : 0);
      auto value = vrev32q_u8(vld1q_u8(c->v[vd].u8));
      unsigned offset = ex & 15;
      if constexpr (op == Op::stvlx) {
        std::memcpy(bias.translate(c, ex), &value, 16 - offset);
      } else if (offset) {
        std::memcpy(bias.translate(c, ex & ~15u),
                    reinterpret_cast<const uint8_t*>(&value) + 16 - offset,
                    offset);
      }
      break;
    }
    case Op::vspltisb:
    case Op::vspltish:
    case Op::vspltisw:
    case Op::vspltisw128: {
      int32_t literal = int(a ^ 16) - 16;
      auto& dest = c->v[d | (op == Op::vspltisw128 ? (w & 12) << 3 : 0)];
      if constexpr (op == Op::vspltisb) {
        vst1q_s8(dest.i8, vdupq_n_s8(literal));
      } else if constexpr (op == Op::vspltish) {
        vst1q_s16(dest.i16, vdupq_n_s16(literal));
      } else {
        vst1q_s32(dest.i32, vdupq_n_s32(literal));
      }
      break;
    }
    case Op::vrlimi128: {
      // Build byte indices for a rotation of whole words. Keep the old
      // destination until all input bytes have been read, including aliases.
      auto& dest = c->v[d | ((w & 12) << 3)];
      auto input = vld1q_u8(c->v[b | ((w & 3) << 5)].u8);
      auto indices =
          uint8x16_t{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
      indices = (indices + vdupq_n_u8((w >> 4) & 12)) & vdupq_n_u8(15);
      auto rotated = vreinterpretq_u32_u8(vqtbl1q_u8(input, indices));
      auto mask = vtstq_u32(vdupq_n_u32(a), uint32x4_t{8, 4, 2, 1});
      vst1q_u32(dest.u32, vbslq_u32(mask, rotated, vld1q_u32(dest.u32)));
      break;
    }
    case Op::vupkhsh:
    case Op::vupkhsh128:
    case Op::vupklsh:
    case Op::vupklsh128: {
      constexpr bool ext = op == Op::vupkhsh128 || op == Op::vupklsh128;
      constexpr unsigned off =
          op == Op::vupkhsh128 || op == Op::vupkhsh ? 0 : 4;
      auto src = c->v[b | (ext ? (w & 3) << 5 : 0)].i16;
      auto dst = c->v[d | (ext ? (w & 12) << 3 : 0)].i32;
      vst1q_s32(dst, vmovl_s16(vrev32_s16(vld1_s16(src + off))));
      break;
    }
    case Op::vcfsx:
    case Op::vcfux:
    case Op::vcsxwfp128:
    case Op::vcuxwfp128:
    case Op::vctsxs:
    case Op::vctuxs:
    case Op::vcfpsxws128:
    case Op::vcfpuxws128: {
      constexpr bool ext = op == Op::vcsxwfp128 || op == Op::vcuxwfp128 ||
                           op == Op::vcfpsxws128 || op == Op::vcfpuxws128;
      constexpr bool sign = op == Op::vcfsx || op == Op::vcsxwfp128 ||
                            op == Op::vctsxs || op == Op::vcfpsxws128;
      auto& src = c->v[b | (ext ? (w & 3) << 5 : 0)];
      auto& dst = c->v[d | (ext ? (w & 12) << 3 : 0)];
      if constexpr (op == Op::vcfsx || op == Op::vcfux ||
                    op == Op::vcsxwfp128 || op == Op::vcuxwfp128) {
        // Scaling by an exact power of two cannot underflow a nonzero
        // converted integer. The only rounding is the initial conversion.
        auto value = sign ? vcvtq_f32_s32(vld1q_s32(src.i32))
                          : vcvtq_f32_u32(vld1q_u32(src.u32));
        float scale = std::bit_cast<float>((127u - a) << 23);
        vst1q_f32(dst.f32, vmulq_n_f32(value, scale));
      } else {
        auto value = vector_input(src, (c->vscr_vec.u32[3] & 0x10000) != 0);
        value = vmulq_n_f32(value, std::bit_cast<float>((127u + a) << 23));
        // AArch64 FCVTZ saturates and maps NaN to zero. Only out-of-range
        // ordered inputs set the sticky saturation flag.
        auto low = vcltq_f32(value, vdupq_n_f32(sign ? -0x1p31f : 0.0f));
        auto high = vcgeq_f32(value, vdupq_n_f32(sign ? 0x1p31f : 0x1p32f));
        c->vscr_sat |= vmaxvq_u32(low | high) != 0;
        if constexpr (sign) {
          vst1q_s32(dst.i32, vcvtq_s32_f32(value));
        } else {
          vst1q_u32(dst.u32, vcvtq_u32_f32(value));
        }
      }
      break;
    }
    case Op::vrefp:
    case Op::vrefp128:
    case Op::vrsqrtefp:
    case Op::vrsqrtefp128: {
      constexpr bool ext = op == Op::vrefp128 || op == Op::vrsqrtefp128;
      const auto& src = c->v[b | (ext ? (w & 3) << 5 : 0)];
      auto& dst = c->v[d | (ext ? (w & 12) << 3 : 0)];
      constexpr bool reciprocal = op == Op::vrefp || op == Op::vrefp128;
      auto bits = vld1q_u32(src.u32);
      if constexpr (!reciprocal) {
        bits = flush_vector(bits, (c->vscr_vec.u32[3] & 0x10000) != 0);
      }
      vector_estimate<reciprocal>(dst, bits);
      break;
    }
    case Op::vcmpgtub:
    case Op::vcmpequb: {
      auto l = vld1q_u8(c->v[a].u8), m = vld1q_u8(c->v[b].u8);
      auto result = op == Op::vcmpgtub ? vcgtq_u8(l, m) : vceqq_u8(l, m);
      if (w & 1024) {
        c->cr6.value = uint32_t(vminvq_u8(result) != 0) |
                       (uint32_t(vmaxvq_u8(result) == 0) << 16);
      }
      vst1q_u8(c->v[d].u8, result);
      break;
    }
    case Op::vadduwm:
    case Op::vsubuwm:
    case Op::vandc:
    case Op::vandc128:
    case Op::vslw:
    case Op::vslw128:
    case Op::vsrw:
    case Op::vsrw128: {
      constexpr bool ext =
          op == Op::vandc128 || op == Op::vslw128 || op == Op::vsrw128;
      unsigned va = a | (ext ? (w & 32) | ((w >> 4) & 64) : 0);
      unsigned vb = b | (ext ? (w & 3) << 5 : 0);
      unsigned vd = d | (ext ? (w & 12) << 3 : 0);
      auto l = vld1q_u32(c->v[va].u32), m = vld1q_u32(c->v[vb].u32);
      uint32x4_t result;
      if constexpr (op == Op::vadduwm) {
        result = l + m;
      } else if constexpr (op == Op::vsubuwm) {
        result = l - m;
      } else if constexpr (op == Op::vandc || op == Op::vandc128) {
        result = vbicq_u32(l, m);
      } else {
        auto shift = vreinterpretq_s32_u32(m & vdupq_n_u32(31));
        result = vshlq_u32(
            l, (op == Op::vslw || op == Op::vslw128) ? shift : -shift);
      }
      vst1q_u32(c->v[vd].u32, result);
      break;
    }
    case Op::addzex: {
      uint64_t sum = x + c->xer_ca;
      c->xer_ca = uint32_t(sum) < uint32_t(x);
      r[d] = sum;
      break;
    }
    case Op::ldx:
      r[d] = load_ram<uint64_t>(bias.translate(c, ex));
      break;
    case Op::stdx:
      store_ram(bias.translate(c, ex), s);
      break;
    case Op::sthu:
      store_ram(bias.translate(c, ea), uint16_t(s));
      r[a] = base + imm;
      break;
    case Op::twi:
      if (!cvars::ignore_trap_instructions) {
        return pc;
      }
      break;
    case Op::vupkd3d128:
    case Op::vpkd3d128: {
      // Share format conversion with the reference implementation but
      // avoid decoding the opcode and format again on the fast path.
      auto& target = c->v[d | ((w & 12) << 3)];
      const auto& source = c->v[b | ((w & 3) << 5)];
      if (!packed_vector(c, op, target, source, a, (w >> 6) & 31)) {
        return pc;
      }
      break;
    }
    case Op::vcmpbfp:
    case Op::vcmpbfp128: {
      constexpr bool ext = op == Op::vcmpbfp128;
      unsigned va = a | (ext ? (w & 32) | ((w >> 4) & 64) : 0);
      unsigned vb = b | (ext ? (w & 3) << 5 : 0);
      unsigned vd = d | (ext ? (w & 12) << 3 : 0);
      bool njm = (c->vscr_vec.u32[3] & 0x10000) != 0;
      auto l = vector_input(c->v[va], njm), m = vector_input(c->v[vb], njm);
      auto result = (~vcleq_f32(l, m) & vdupq_n_u32(0x80000000)) |
                    (~vcgeq_f32(l, -m) & vdupq_n_u32(0x40000000));
      if (w & (ext ? 64 : 1024)) {
        // Each result has only two possible bits. All ones is impossible.
        c->cr6.value = uint32_t(vmaxvq_u32(result) == 0) << 16;
      }
      vst1q_u32(c->v[vd].u32, result);
      break;
    }
    case Op::vsl:
    case Op::vsr: {
      auto bytes = vrev32q_u8(vld1q_u8(c->v[a].u8));
      auto shift =
          vreinterpretq_s8_u8(vrev32q_u8(vld1q_u8(c->v[b].u8)) & vdupq_n_u8(7));
      auto zero = vdupq_n_u8(0);
      uint8x16_t value;
      if constexpr (op == Op::vsl) {
        value = vshlq_u8(bytes, shift) |
                vshlq_u8(vextq_u8(bytes, zero, 1), shift - vdupq_n_s8(8));
      } else {
        value = vshlq_u8(bytes, -shift) |
                vshlq_u8(vextq_u8(zero, bytes, 15), vdupq_n_s8(8) - shift);
      }
      vst1q_u8(c->v[d].u8, vrev32q_u8(value));
      break;
    }
    case Op::vslb:
    case Op::vsrb:
    case Op::vaddubm: {
      auto l = vld1q_u8(c->v[a].u8), m = vld1q_u8(c->v[b].u8);
      auto shift = vreinterpretq_s8_u8(m & vdupq_n_u8(7));
      auto result = op == Op::vaddubm
                        ? l + m
                        : vshlq_u8(l, op == Op::vslb ? shift : -shift);
      vst1q_u8(c->v[d].u8, result);
      break;
    }
    case Op::vupkhsb:
    case Op::vupkhsb128:
    case Op::vupklsb:
    case Op::vupklsb128: {
      constexpr bool ext = op == Op::vupkhsb128 || op == Op::vupklsb128;
      constexpr unsigned off =
          op == Op::vupkhsb128 || op == Op::vupkhsb ? 0 : 8;
      auto src = c->v[b | (ext ? (w & 3) << 5 : 0)].i8;
      auto dst = c->v[d | (ext ? (w & 12) << 3 : 0)].i16;
      auto bytes = vrev32_s8(vld1_s8(src + off));
      vst1q_s16(dst, vrev32q_s16(vmovl_s8(bytes)));
      break;
    }
    case Op::sc: {
      // The decoder selects only level-2 import stubs. Resolve a miss
      // through the normal slow path, with its usual error handling.
      auto handler = cache->imports.Lookup(pc);
      if (!handler ||
          __atomic_load_n(&c->preempt_requested, __ATOMIC_RELAXED)) {
        return pc;
      }
      c->last_safepoint_pc = pc;
      handler(c, c->kernel_state);
      break;
    }
    case Op::ldu:
    case Op::stdu:
    case Op::lfdu:
    case Op::stfdu: {
      constexpr bool integer = op == Op::ldu || op == Op::stdu;
      uint64_t update = base + (integer ? imm & ~3ull : imm);
      auto* mem = bias.translate(c, uint32_t(update));
      if constexpr (op == Op::ldu) {
        r[d] = load_ram<uint64_t>(mem);
      } else if constexpr (op == Op::stdu) {
        store_ram(mem, s);
      } else if constexpr (op == Op::lfdu) {
        c->f[d] = std::bit_cast<double>(load_ram<uint64_t>(mem));
      } else {
        store_ram(mem, std::bit_cast<uint64_t>(c->f[d]));
      }
      r[a] = update;
      break;
    }
    case Op::mfcr: {
      // Each CR bit is stored in a byte. Pack pairs horizontally.
      auto pack = [](const uint8_t* ptr) {
        auto v = vld1q_u8(ptr) & vdupq_n_u8(1);
        auto bits = vshlq_u8(
            v, int8x16_t{7, 6, 5, 4, 3, 2, 1, 0, 7, 6, 5, 4, 3, 2, 1, 0});
        return (uint32_t(vaddv_u8(vget_low_u8(bits))) << 8) |
               vaddv_u8(vget_high_u8(bits));
      };
      uint32_t value = (pack(cr(c)) << 16) | pack(cr(c) + 16);
      if (w & (1u << 20)) {
        unsigned fields = (w >> 12) & 255;
        value = std::has_single_bit(fields)
                    ? value & (15u << (4 * std::countr_zero(fields)))
                    : 0;
      }
      r[d] = value;
      break;
    }
    case Op::rlwimix: {
      uint64_t v = std::rotl(uint32_t(s), int(b));
      uint64_t mask = mask64(32 + ((w >> 6) & 31), 32 + ((w >> 1) & 31));
      r[a] = (x & ~mask) | ((v | (v << 32)) & mask);
      break;
    }
    case Op::rldiclx:
    case Op::rldicrx: {
      unsigned m = ((w >> 6) & 31) | (w & 32);
      unsigned sh = b | ((w & 2) << 4);
      r[a] = std::rotl(s, int(sh)) &
             (op == Op::rldiclx ? ~0ull >> m : ~0ull << (63 - m));
      break;
    }
    case Op::lvlx:
    case Op::lvrx:
    case Op::lvlx128:
    case Op::lvrx128: {
      constexpr bool right = op == Op::lvrx || op == Op::lvrx128;
      constexpr bool ext = op == Op::lvlx128 || op == Op::lvrx128;
      auto& dest = c->v[d | (ext ? (w & 12) << 3 : 0)];
      auto off = ex & 15;
      if (right && !off) {
        vst1q_u8(dest.u8, vdupq_n_u8(0));
        break;
      }
      // Only load the containing aligned vector. Table lookup zeroes
      // the lanes outside the addressed left or right fragment.
      auto bytes = vld1q_u8(bias.translate(c, ex & ~15u));
      auto index =
          uint8x16_t{3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12};
      vst1q_u8(dest.u8,
               vqtbl1q_u8(bytes, index + vdupq_n_u8(off - (right ? 16 : 0))));
      break;
    }
    case Op::vmrghw:
    case Op::vmrghw128:
    case Op::vmrglw:
    case Op::vmrglw128:
    case Op::vmsum3fp128:
    case Op::vmsum4fp128:
    case Op::vsldoi:
    case Op::vsldoi128:
    case Op::vpermwi128:
    case Op::vcmpgtfp:
    case Op::vcmpgtfp128:
    case Op::vcmpequw:
    case Op::vcmpequw128:
    case Op::vcmpeqfp:
    case Op::vcmpeqfp128:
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
    case Op::vnmsubfp128:
    case Op::vor:
    case Op::vor128:
    case Op::vxor:
    case Op::vxor128:
    case Op::vand:
    case Op::vand128:
    case Op::vspltw:
    case Op::vspltw128:
    case Op::stvewx:
    case Op::stvewx128:
    case Op::vsel:
    case Op::vsel128:
    case Op::vcmpgefp:
    case Op::vcmpgefp128:
    case Op::vperm:
    case Op::vperm128:
    case Op::lvx:
    case Op::stvx:
    case Op::lvewx:
    case Op::lvewx128: {
      constexpr bool ext =
          op == Op::vaddfp128 || op == Op::vsubfp128 || op == Op::vmulfp128 ||
          op == Op::vmaxfp128 || op == Op::vminfp128 || op == Op::vmaddfp128 ||
          op == Op::vmaddcfp128 || op == Op::vnmsubfp128 || op == Op::vor128 ||
          op == Op::vxor128 || op == Op::vand128 || op == Op::vspltw128 ||
          op == Op::vsel128 || op == Op::vcmpgefp128 || op == Op::stvewx128 ||
          op == Op::vperm128 || op == Op::lvewx128 || op == Op::vmrghw128 ||
          op == Op::vmrglw128 || op == Op::vmsum3fp128 ||
          op == Op::vmsum4fp128 || op == Op::vsldoi128 ||
          op == Op::vpermwi128 || op == Op::vcmpgtfp128 ||
          op == Op::vcmpequw128 || op == Op::vcmpeqfp128;
      unsigned vd = d | (ext ? (w & 12) << 3 : 0);
      unsigned va = a | (ext ? (w & 32) | ((w >> 4) & 64) : 0);
      unsigned vb = b | (ext ? (w & 3) << 5 : 0);
      unsigned z = (w >> 6) & 31;
      auto& target = c->v[vd];
      if constexpr (op == Op::vmrghw || op == Op::vmrghw128 ||
                    op == Op::vmrglw || op == Op::vmrglw128) {
        auto l = vld1q_u32(c->v[va].u32), m = vld1q_u32(c->v[vb].u32);
        vst1q_u32(target.u32, (op == Op::vmrghw || op == Op::vmrghw128)
                                  ? vzip1q_u32(l, m)
                                  : vzip2q_u32(l, m));
      } else if constexpr (op == Op::vmsum3fp128 || op == Op::vmsum4fp128) {
        vector_dot(target, op, c->v[va], c->v[vb],
                   (c->vscr_vec.u32[3] & 0x10000) != 0);
      } else if constexpr (op == Op::vsldoi || op == Op::vsldoi128) {
        auto bytes =
            uint8x16_t{3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12};
        auto index = (bytes + vdupq_n_u8(z & 15)) ^ vdupq_n_u8(3);
        uint8x16x2_t ab = {vld1q_u8(c->v[va].u8), vld1q_u8(c->v[vb].u8)};
        vst1q_u8(target.u8, vqtbl2q_u8(ab, index));
      } else if constexpr (op == Op::vpermwi128) {
        unsigned perm = a | ((w >> 1) & 224);
        auto t = vld1q_u32(c->v[vb].u32);
        auto val = vshlq_u32(vdupq_n_u32(perm), int32x4_t{-6, -4, -2, 0}) &
                   vdupq_n_u32(3);
        auto index = val * vdupq_n_u32(0x04040404) + vdupq_n_u32(0x03020100);
        vst1q_u8(target.u8, vqtbl1q_u8(vreinterpretq_u8_u32(t),
                                       vreinterpretq_u8_u32(index)));
      } else if constexpr (op == Op::vcmpgefp || op == Op::vcmpgefp128 ||
                           op == Op::vcmpgtfp || op == Op::vcmpgtfp128 ||
                           op == Op::vcmpeqfp || op == Op::vcmpeqfp128 ||
                           op == Op::vcmpequw || op == Op::vcmpequw128) {
        uint32x4_t result;
        if constexpr (op == Op::vcmpequw || op == Op::vcmpequw128) {
          result = vceqq_u32(vld1q_u32(c->v[va].u32), vld1q_u32(c->v[vb].u32));
        } else {
          bool njm = (c->vscr_vec.u32[3] & 0x10000) != 0;
          auto left = vector_input(c->v[va], njm);
          auto right = vector_input(c->v[vb], njm);
          result = (op == Op::vcmpgefp || op == Op::vcmpgefp128)
                       ? vcgeq_f32(left, right)
                   : (op == Op::vcmpgtfp || op == Op::vcmpgtfp128)
                       ? vcgtq_f32(left, right)
                       : vceqq_f32(left, right);
        }
        if (w & (ext ? 64 : 1024)) {
          c->cr6.value = uint32_t(vminvq_u32(result) != 0) |
                         (uint32_t(vmaxvq_u32(result) == 0) << 16);
        }
        vst1q_u32(target.u32, result);
      } else if constexpr (op == Op::stvewx || op == Op::stvewx128) {
        if (may_be_mmio(ex)) {
          return pc;
        }
        store_ram(bias.translate(c, ex & ~3u), target.u32[(ex >> 2) & 3]);
      } else if constexpr (op == Op::lvx || op == Op::lvewx ||
                           op == Op::lvewx128) {
        vst1q_u8(target.u8, vrev32q_u8(vld1q_u8(bias.translate(c, ex & ~15u))));
      } else if constexpr (op == Op::stvx) {
        vst1q_u8(bias.translate(c, ex & ~15u), vrev32q_u8(vld1q_u8(target.u8)));
      } else if constexpr (op == Op::vspltw || op == Op::vspltw128) {
        vst1q_u32(target.u32, vdupq_n_u32(c->v[vb].u32[a & 3]));
      } else if constexpr (op == Op::vsel || op == Op::vsel128) {
        auto mask = vld1q_u8(c->v[ext ? vd : z].u8);
        vst1q_u8(target.u8,
                 vbslq_u8(mask, vld1q_u8(c->v[vb].u8), vld1q_u8(c->v[va].u8)));
      } else if constexpr (op == Op::vperm || op == Op::vperm128) {
        // The output byte reversal cancels the reversal of the indices.
        // Apply the source lane byte order to each lookup index instead.
        uint8x16x2_t ab = {vld1q_u8(c->v[va].u8), vld1q_u8(c->v[vb].u8)};
        auto indices = vld1q_u8(c->v[ext ? z & 7 : z].u8);
        indices = (indices & vdupq_n_u8(31)) ^ vdupq_n_u8(3);
        vst1q_u8(target.u8, vqtbl2q_u8(ab, indices));
      } else if constexpr (op == Op::vor || op == Op::vor128 ||
                           op == Op::vxor || op == Op::vxor128 ||
                           op == Op::vand || op == Op::vand128) {
        auto l = vld1q_u32(c->v[va].u32), m = vld1q_u32(c->v[vb].u32);
        vst1q_u32(target.u32, (op == Op::vor || op == Op::vor128)     ? l | m
                              : (op == Op::vxor || op == Op::vxor128) ? l ^ m
                                                                      : l & m);
      } else {
        vector_float(c, op, ext, vd, va, vb, z,
                     (c->vscr_vec.u32[3] & 0x10000) != 0);
      }
      break;
    }
    case Op::fsqrtx:
    case Op::fdivx:
    case Op::fnmsubx:
    case Op::fmsubx:
    case Op::fnmaddx:
    case Op::fsqrtsx:
    case Op::fdivsx:
    case Op::fmulsx:
    case Op::faddsx:
    case Op::fsubsx:
    case Op::fmaddsx:
    case Op::fmsubsx:
    case Op::fnmsubsx:
    case Op::fnmaddsx:
    case Op::fmulx:
    case Op::faddx:
    case Op::fsubx:
    case Op::fmaddx:
    case Op::frspx:

    {
      // Normal non-record arithmetic under round-to-nearest. Hand unusual
      // operands back to scalar() before changing any architectural state.
      if (c->fpscr.value & 3) {
        return pc;
      }
      constexpr bool mul = op == Op::fmulsx || op == Op::fmulx;
      constexpr bool subtract = op == Op::fmsubsx || op == Op::fnmsubsx ||
                                op == Op::fmsubx || op == Op::fnmsubx;
      constexpr bool negate = op == Op::fnmsubsx || op == Op::fnmaddsx ||
                              op == Op::fnmsubx || op == Op::fnmaddx;
      constexpr bool fused =
          op == Op::fmaddsx || op == Op::fmaddx || subtract || negate;
      constexpr bool single =
          op == Op::fmsubsx || op == Op::fnmsubsx || op == Op::fnmaddsx ||
          op == Op::fsqrtsx || op == Op::fdivsx || op == Op::fmulsx ||
          op == Op::fmaddsx || op == Op::faddsx || op == Op::fsubsx;
      double l = (op == Op::frspx || op == Op::fsqrtsx || op == Op::fsqrtx)
                     ? 0
                     : c->f[a],
             m = mul ? 0 : c->f[b],
             n = (mul || fused) ? c->f[(w >> 6) & 31] : 0;
      if constexpr (single) {
        if (special_single(l) || special_single(m) || special_single(n)) {
          return pc;
        }
      }
      double value;
      if constexpr (op == Op::fsqrtsx || op == Op::fsqrtx) {
        if (!(m >= 0)) {
          return pc;
        }
        value = std::sqrt(m);
      } else if constexpr (op == Op::fdivsx || op == Op::fdivx) {
        value = l / m;
      } else if constexpr (mul) {
        value = l * n;
      } else if constexpr (fused) {
        value = std::fma(l, n, subtract ? -m : m);
        if constexpr (negate) {
          // Negate after the fused rounding. Preserve the sign on exact
          // cancellation even if the compiler can form a negative FMA.
          __asm__("" : "+w"(value));
          value = -value;
        }
      } else if constexpr (op == Op::frspx) {
        value = float(m);
      } else if constexpr (op == Op::fsubsx || op == Op::fsubx) {
        value = l - m;
      } else {
        value = l + m;
      }
      if (std::isnan(value)) {
        return pc;
      }
      c->f[d] = single ? double(float(value)) : value;
      c->fpscr.value &= 0x0fffffff;
      c->fpscr_summary = 0;
      break;
    }
    case Op::fcfidx:
      if (c->fpscr.value & 3) {
        return pc;
      }
      c->f[d] = double(std::bit_cast<int64_t>(c->f[b]));
      c->fpscr.value &= 0x0fffffff;
      c->fpscr_summary = 0;
      break;
    case Op::fctidzx:
    case Op::fctiwzx: {
      const double in = c->f[b];
      constexpr double limit = op == Op::fctidzx ? 0x1p63 : 0x1p31;
      // Keep NaN and saturation in the shared implementation. The native
      // conversion truncates in range independently of the rounding mode.
      if (!(in >= -limit && in < limit)) {
        return pc;
      }
      c->f[d] = std::bit_cast<double>(int64_t(in));
      c->fpscr.value &= 0x0fffffff;
      c->fpscr_summary = 0;
      break;
    }
    case Op::fmrx:
      c->f[d] = c->f[b];
      break;
    case Op::fnegx:
      c->f[d] = -c->f[b];
      break;
    case Op::fabsx:
      c->f[d] = std::fabs(c->f[b]);
      break;
    case Op::fselx:
      c->f[d] = c->f[a] >= 0 ? c->f[(w >> 6) & 31] : c->f[b];
      break;
    case Op::fcmpu:
    case Op::fcmpo: {
      double l = c->f[a], m = c->f[b];
      uint32_t field = (l < m) | ((l > m) << 8) | ((l == m) << 16) |
                       (std::isunordered(l, m) << 24);
      std::memcpy(cr(c) + (d & 28), &field, 4);
      break;
    }
    case Op::lhzx:
      r[d] = load_ram<uint16_t>(bias.translate(c, ex));
      break;
    case Op::sthx:
      store_ram(bias.translate(c, ex), uint16_t(s));
      break;
    case Op::stbx:
      store_ram(bias.translate(c, ex), uint8_t(s));
      break;
    case Op::lbzu:
      r[d] = load_ram<uint8_t>(bias.translate(c, ea));
      r[a] = base + imm;
      break;
    case Op::stbu:
      store_ram(bias.translate(c, ea), uint8_t(s));
      r[a] = base + imm;
      break;
    case Op::lfsu:
      if (may_be_mmio(ea)) {
        return pc;
      }
      c->f[d] = std::bit_cast<float>(load_ram<uint32_t>(bias.translate(c, ea)));
      r[a] = base + imm;
      break;
    case Op::stfsu:
      if (may_be_mmio(ea)) {
        return pc;
      }
      store_ram(bias.translate(c, ea), std::bit_cast<uint32_t>(float(c->f[d])));
      r[a] = base + imm;
      break;
    case Op::lfdx:
      c->f[d] =
          std::bit_cast<double>(load_ram<uint64_t>(bias.translate(c, ex)));
      break;
    case Op::stfdx:
      store_ram(bias.translate(c, ex), std::bit_cast<uint64_t>(c->f[d]));
      break;
    case Op::stfiwx:
      if (may_be_mmio(ex)) {
        return pc;
      }
      store_ram(bias.translate(c, ex),
                uint32_t(std::bit_cast<uint64_t>(c->f[d])));
      break;
    case Op::negx:
      r[d] = 0 - x;
      break;
    case Op::cntlzwx:
      r[a] = std::countl_zero(uint32_t(s));
      break;
    case Op::cntlzdx:
      r[a] = std::countl_zero(s);
      break;
    case Op::lfsx:
      if (may_be_mmio(ex)) {
        return pc;
      }
      c->f[d] = std::bit_cast<float>(load_ram<uint32_t>(bias.translate(c, ex)));
      break;
    case Op::stfsx:
      if (may_be_mmio(ex)) {
        return pc;
      }
      store_ram(bias.translate(c, ex), std::bit_cast<uint32_t>(float(c->f[d])));
      break;
    case Op::addic:
    case Op::addicx:
    case Op::subficx: {
      uint64_t lhs = op == Op::subficx ? ~x : x;
      uint64_t sum = lhs + imm + (op == Op::subficx);
      c->xer_ca =
          (uint64_t(uint32_t(lhs)) + uint32_t(imm) + (op == Op::subficx)) >> 32;
      r[d] = sum;
      if (op == Op::addicx) {
        compare(c, 0, int32_t(sum), int32_t(0));
      }
      break;
    }
    case Op::addi:
      r[d] = base + imm;
      break;
    case Op::addis:
      r[d] = base + (imm << 16);
      break;
    case Op::ori:
      r[a] = s | uint16_t(w);
      break;
    case Op::oris:
      r[a] = s | (w << 16);
      break;
    case Op::xori:
      r[a] = s ^ uint16_t(w);
      break;
    case Op::andix:
      r[a] = s & uint16_t(w);
      compare(c, 0, int32_t(r[a]), 0);
      break;
    case Op::mulli:
      r[d] = x * imm;
      break;
    case Op::addx:
      r[d] = x + y;
      break;
    case Op::subfx:
      r[d] = y - x;
      break;
    case Op::mulhwx:
      r[d] = (int64_t(int32_t(x)) * int32_t(y)) >> 32;
      break;
    case Op::mulhwux:
      r[d] = (uint64_t(uint32_t(x)) * uint32_t(y)) >> 32;
      break;
    case Op::mullwx:
      r[d] = int64_t(int32_t(x)) * int32_t(y);
      break;
    case Op::orx:
      r[a] = s | y;
      if constexpr (record) {
        compare(c, 0, int32_t(r[a]), int32_t(0));
      }
      break;
    case Op::xorx:
      r[a] = s ^ y;
      break;
    case Op::andx:
      r[a] = s & y;
      break;
    case Op::andcx:
      r[a] = s & ~y;
      break;
    case Op::norx:
      r[a] = ~(s | y);
      break;
    case Op::slwx:
      r[a] = y & 32 ? 0 : uint32_t(s) << (y & 31);
      break;
    case Op::srwx:
      r[a] = y & 32 ? 0 : uint32_t(s) >> (y & 31);
      break;
    case Op::srawix:
      r[a] = int32_t(s) >> b;
      c->xer_ca = int32_t(s) < 0 && bool(s & ((1u << b) - 1));
      break;
    case Op::extshx:
      r[a] = int16_t(s);
      break;
    case Op::extsbx:
      r[a] = int8_t(s);
      break;
    case Op::extswx:
      r[a] = int32_t(s);
      break;
    case Op::rlwinmx: {
      // Non-wrapping word masks never select any of the duplicated upper
      // bits. The decoder marks those forms once at cache fill.
      if constexpr (word_form) {
        r[a] = std::rotl(uint32_t(s), int(b)) &
               (0xffffffffu >> ((w >> 6) & 31)) &
               (0xffffffffu << (31 - ((w >> 1) & 31)));
        break;
      }
      uint64_t v = std::rotl(uint32_t(s), int(b));
      r[a] =
          (v | (v << 32)) & mask64(32 + ((w >> 6) & 31), 32 + ((w >> 1) & 31));
      if (w & 1) {
        compare(c, 0, int32_t(r[a]), 0);
      }
      break;
    }
    case Op::cmp:
    case Op::cmpi: {
      uint64_t rhs = op == Op::cmp ? y : imm;
      if constexpr (!word_form) {
        compare(c, d & 28, int64_t(x), int64_t(rhs));
      } else {
        compare(c, d & 28, int32_t(x), int32_t(rhs));
      }
      break;
    }
    case Op::cmpl:
    case Op::cmpli: {
      uint64_t rhs = op == Op::cmpl ? y : uint16_t(w);
      if constexpr (!word_form) {
        compare(c, d & 28, x, rhs);
      } else {
        compare(c, d & 28, uint32_t(x), uint32_t(rhs));
      }
      break;
    }
    case Op::lwz:
    case Op::lwzu:
      if (may_be_mmio(ea)) {
        return pc;
      }
      r[d] = load_ram<uint32_t>(bias.translate(c, ea));
      if (op == Op::lwzu) {
        r[a] = base + imm;
      }
      break;
    case Op::lwzx:
      if (may_be_mmio(ex)) {
        return pc;
      }
      r[d] = load_ram<uint32_t>(bias.translate(c, ex));
      break;
    case Op::lbz:
      r[d] = load_ram<uint8_t>(bias.translate(c, ea));
      break;
    case Op::lbzx:
      r[d] = load_ram<uint8_t>(bias.translate(c, ex));
      break;
    case Op::lhz:
      r[d] = load_ram<uint16_t>(bias.translate(c, ea));
      break;
    case Op::lhax:
      r[d] = int16_t(load_ram<uint16_t>(bias.translate(c, ex)));
      break;
    case Op::lha:
      r[d] = int16_t(load_ram<uint16_t>(bias.translate(c, ea)));
      break;
    case Op::stw:
    case Op::stwu:
      if (may_be_mmio(ea)) {
        return pc;
      }
      store_ram(bias.translate(c, ea), uint32_t(s));
      if (op == Op::stwu) {
        r[a] = base + imm;
      }
      break;
    case Op::stwx:
      if (may_be_mmio(ex)) {
        return pc;
      }
      store_ram(bias.translate(c, ex), uint32_t(s));
      break;
    case Op::stb:
      store_ram(bias.translate(c, ea), uint8_t(s));
      break;
    case Op::sth:
      store_ram(bias.translate(c, ea), uint16_t(s));
      break;
    case Op::lfs:
      if (may_be_mmio(ea)) {
        return pc;
      }
      c->f[d] = std::bit_cast<float>(load_ram<uint32_t>(bias.translate(c, ea)));
      break;
    case Op::stfs:
      if (may_be_mmio(ea)) {
        return pc;
      }
      store_ram(bias.translate(c, ea), std::bit_cast<uint32_t>(float(c->f[d])));
      break;
    case Op::ld:
    case Op::std:
    case Op::lfd:
    case Op::stfd: {
      // Consecutive GPR and FPR saves/restores. Stop at a changed register
      // base, displacement wrap, branch target sentinel, or code page edge.
      for (unsigned reg = d;; ++reg) {
        if (op == Op::ld) {
          r[reg] = load_ram<uint64_t>(bias.translate(c, ea));
        }
        if (op == Op::std) {
          store_ram(bias.translate(c, ea), r[reg]);
        }
        if (op == Op::lfd) {
          c->f[reg] =
              std::bit_cast<double>(load_ram<uint64_t>(bias.translate(c, ea)));
        }
        if (op == Op::stfd) {
          store_ram(bias.translate(c, ea), std::bit_cast<uint64_t>(c->f[reg]));
        }
        if (reg == 31 || (op == Op::ld && a && reg == a) ||
            int16_t(w) > 32759 || !(next & 4095) || next == ra) {
          break;
        }
        w = (w & 0xffff0000) + 0x200000 + uint16_t(w + 8);
        if (bias.instruction(next) != w) {
          break;
        }
        ea += 8;
        next += 4;
      }
      break;
    }
    case Op::lvx128:
    case Op::stvx128:
    case Op::stvlx128: {
      if (vector_line<op>(c, cache, pc, w, ra)) {
        next = pc + 32;
        break;
      }
      // Stream VMX128 transfers in program order, including overlapping
      // destinations and partial left stores. Never read into another page.
      for (;;) {
        unsigned reg = ((w >> 21) & 31) | ((w & 12) << 3);
        unsigned idx = (w >> 16) & 31;
        uint32_t addr = (idx ? r[idx] : 0) + r[w >> 11 & 31];
        auto* mem = bias.translate(c, addr & ~15u);
        if (op == Op::lvx128) {
          vst1q_u8(c->v[reg].u8, vrev32q_u8(vld1q_u8(mem)));
        } else {
          auto v = vrev32q_u8(vld1q_u8(c->v[reg].u8));
          if (op == Op::stvlx128 && (addr & 15)) {
            std::memcpy(mem + (addr & 15), &v, 16 - (addr & 15));
          } else {
            vst1q_u8(mem, v);
          }
        }
        if (!(next & 4095) || next == ra) {
          break;
        }
        uint32_t following = bias.instruction(next);
        if ((following ^ w) & 0xfc0007f3) {
          break;
        }
        w = following;
        next += 4;
      }
      break;
    }
    case Op::dcbz:
    case Op::dcbz128:
      std::memset(bias.translate(c, ex & ~127u), 0, 128);
      break;
    case Op::dcbt:
    case Op::dcbst:
    case Op::dcbf:
    case Op::dcbtst:
      break;
    case Op::mfspr:
      r[d] = (a == 8 ? c->lr : c->ctr);
      break;
    case Op::mtspr:
      if (a == 8) {
        c->lr = s;
      } else {
        c->ctr = s;
      }
      break;
    case Op::bx:
    case Op::bcx:
    case Op::bclrx:
    case Op::bcctrx: {
      uint32_t target =
          op == Op::bx
              ? ((w & 2) ? 0 : pc) + uint32_t(int32_t(w << 6) >> 6 & ~3)
          : op == Op::bcx ? ((w & 2) ? 0 : pc) + uint32_t(int16_t(w) & ~3)
                          : uint32_t(op == Op::bclrx ? c->lr : c->ctr) & ~3u;
      if (w & 1) {
        c->lr = next;
      }
      if (op == Op::bx || (((d & 4) || branch_on_count(c, d)) &&
                           ((d & 16) || (bool(cr(c)[a]) == bool(d & 8))))) {
        if (target < 0x10000 || target >= 0xe0000000 ||
            target - kCallbackBase < kCallbackSize ||
            __atomic_load_n(&c->preempt_requested, __ATOMIC_RELAXED)) {
          return target;
        }
        next = target;
      }
      break;
    }
    default:
      return pc;
  }
  // All sequential boundaries that need to re-enter Execute are page
  // aligned except the return sentinel. Taken branches were checked above.
  if (__builtin_expect(next == ra || !(next & 4095), 0)) {
    return next;
  }
  uint32_t word = bias.instruction(next);
  // Treat the decoded successor as a hint only. Re-read its full word
  // after the first instruction commits, including stores into guest code.
  // Check extended opcodes too. A miss dispatches the new word at next.
  if constexpr (successor == 18 || successor == 16 || successor == 19) {
    // The link, target and count belong to the second instruction. Only
    // the unconditional return has a fixed encoding in opcode group 19.
    if ((successor == 19 && word == 0x4e800020u) ||
        // Let the branch handler see long relative backedges so it can
        // count trips and try the dedicated loop builder before tracing.
        (successor != 19 && (word >> 26) == successor &&
         !(successor == 16 && int16_t(word) <= -128 && !(word & 3) &&
           cache->use_traces))) {
      uint32_t target;
      if constexpr (successor == 19) {
        target = uint32_t(c->lr) & ~3u;
      } else {
        target = ((word & 2) ? 0 : next) +
                 (successor == 18 ? uint32_t(int32_t(word << 6) >> 6 & ~3)
                                  : uint32_t(int16_t(word) & ~3));
        if (word & 1) {
          c->lr = next + 4;
        }
      }
      unsigned bo = word >> 21 & 31;
      bool take =
          successor != 16 ||
          (((bo & 4) || branch_on_count(c, bo)) &&
           ((bo & 16) || bool(cr(c)[(word >> 16) & 31]) == bool(bo & 8)));
      next = take ? target : next + 4;
      if (next == ra || next < 0x10000 || next >= 0xe0000000 ||
          next - kCallbackBase < kCallbackSize ||
          (take && __atomic_load_n(&c->preempt_requested, __ATOMIC_RELAXED))) {
        return next;
      }
      word = bias.instruction(next);
    }
  } else if constexpr (successor == 31) {
    if constexpr (op == Op::orx || op == Op::addi) {
      if ((word & 0xfc0007ff) == 0x7c000378 && !is_delay_hint(word)) {
        r[(word >> 16) & 31] = r[(word >> 21) & 31] | r[(word >> 11) & 31];
        next += 4;
      }
    } else if constexpr (op == Op::lhz) {
      if ((word & 0xfc0007ff) == 0x7c000734) {
        r[(word >> 16) & 31] = int16_t(r[(word >> 21) & 31]);
        next += 4;
      }
    } else if constexpr (op == Op::lwz) {
      // A load often supplies a return address or a word comparison.
      // Preserve the LR or CR write even for a return between the steps.
      if ((word & 0xfc1fffff) == 0x7c0803a6) {  // mtlr
        c->lr = r[(word >> 21) & 31];
        next += 4;
        if (next == ra || !(next & 4095)) {
          return next;
        }
        if (bias.instruction(next) == 0x4e800020) {
          next = uint32_t(c->lr) & ~3u;
          if (next == ra || next < 0x10000 || next >= 0xe0000000 ||
              next - kCallbackBase < kCallbackSize ||
              __atomic_load_n(&c->preempt_requested, __ATOMIC_RELAXED)) {
            return next;
          }
        }
      } else if ((word & 0xfc2007bf) == 0x7c000000) {  // cmpw or cmplw
        auto lhs = uint32_t(r[(word >> 16) & 31]);
        auto rhs = uint32_t(r[(word >> 11) & 31]);
        if (word & 64) {
          compare(c, (word >> 21) & 28, lhs, rhs);
        } else {
          compare(c, (word >> 21) & 28, int32_t(lhs), int32_t(rhs));
        }
        next += 4;
        if (next == ra || !(next & 4095)) {
          return next;
        }
        auto br = bias.instruction(next);
        if ((br & 0xfe800003) == 0x40800000) {
          bool take = bool(cr(c)[(br >> 16) & 31]) == bool(br & 0x01000000);
          next += take ? int16_t(br) : 4;
          if (next == ra || next < 0x10000 || next >= 0xe0000000 ||
              next - kCallbackBase < kCallbackSize ||
              (take &&
               __atomic_load_n(&c->preempt_requested, __ATOMIC_RELAXED))) {
            return next;
          }
        }
      }
    }
    if (next != pc + 4) {
      if (next == ra || !(next & 4095)) {
        return next;
      }
      word = bias.instruction(next);
    }
  } else if constexpr (successor != 0) {
    if ((word >> 26) == successor) {
      const unsigned reg = (word >> 21) & 31, base_reg = (word >> 16) & 31;
      const uint64_t lhs = base_reg ? r[base_reg] : 0;
      const uint64_t sum = lhs + int16_t(word);
      if constexpr (successor == 32 || successor == 36 || successor == 48 ||
                    successor == 52) {
        // The first instruction has committed. Never replay it on an I/O hit.
        if (may_be_mmio(uint32_t(sum))) {
          return next;
        }
      }
      if constexpr (successor == 14) {
        r[reg] = sum;
      } else if constexpr (successor == 15) {
        r[reg] = lhs + (uint64_t(int16_t(word)) << 16);
      } else if constexpr (successor == 32) {
        r[reg] = load_ram<uint32_t>(bias.translate(c, uint32_t(sum)));
      } else if constexpr (successor == 36) {
        store_ram(bias.translate(c, uint32_t(sum)), uint32_t(r[reg]));
      } else if constexpr (successor == 48) {
        c->f[reg] = std::bit_cast<float>(
            load_ram<uint32_t>(bias.translate(c, uint32_t(sum))));
      } else if constexpr (successor == 52) {
        store_ram(bias.translate(c, uint32_t(sum)),
                  std::bit_cast<uint32_t>(float(c->f[reg])));
      } else {
        static_assert(successor == 0);
      }
      next += 4;
      if (next == ra || !(next & 4095)) {
        return next;
      }
      word = bias.instruction(next);
    }
  }
  // Cache hints are no-ops here. A memory stream often advances an
  // address between hints. Execute these simple steps in program order.
  if constexpr (op == Op::lvx128 || op == Op::stvlx128 || op == Op::stvx128 ||
                op == Op::dcbz128 || op == Op::dcbf || op == Op::dcbt) {
    if (!stream_steps(c, next, word, ra)) {
      return next;
    }
  }
  // Consume a following CR-only conditional branch without an extra
  // indirect dispatch. The live word and actual BI are checked every time.
  if constexpr (op == Op::cmp || op == Op::cmpi || op == Op::cmpl ||
                op == Op::cmpli || op == Op::fcmpo || op == Op::fcmpu ||
                op == Op::addicx || record) {
    if ((word & 0xfe800003) == 0x40800000 &&
        (int16_t(word) > -128 || !cache->use_whole_loops)) {
      bool take = bool(cr(c)[(word >> 16) & 31]) == bool(word & 0x01000000);
      next += take ? int16_t(word) : 4;
      if (next == ra || next < 0x10000 || next >= 0xe0000000 ||
          next - kCallbackBase < kCallbackSize ||
          (take && __atomic_load_n(&c->preempt_requested, __ATOMIC_RELAXED))) {
        return next;
      }
      word = bias.instruction(next);
    }
  }
  Handler fn = dispatch(cache, next, word);
  [[clang::musttail]] return fn(c, cache, next, word, ra, bias);
}
template <Op op>
Handler select_pair(uint32_t w, unsigned successor) {
  if (!(w & 0x1f0000)) {
    return &run_hot<op>;
  }
  if constexpr (op == Op::addi) {
    if (successor == 18) {
      return &run_hot<op, 18, false, true>;
    }
    if (successor == 16) {
      return &run_hot<op, 16, false, true>;
    }
    if (successor == 31) {
      return &run_hot<op, 31, false, true>;
    }
  }
  if constexpr (op == Op::lwz) {
    if (successor == 31) {
      return &run_hot<op, 31, false, true>;
    }
  }
  if constexpr (op == Op::stw) {
    if (successor == 19) {
      return &run_hot<op, 19, false, true>;
    }
  }
  switch (successor) {
    case 14:
      return &run_hot<op, 14, false, true>;
    case 15:
      return &run_hot<op, 15, false, true>;
    case 32:
      return &run_hot<op, 32, false, true>;
    case 36:
      return &run_hot<op, 36, false, true>;
    case 48:
      return &run_hot<op, 48, false, true>;
    case 52:
      return &run_hot<op, 52, false, true>;
    default:
      return &run_hot<op, 0, false, true>;
  }
}
// Only instantiate the common combinations, keeping uncommon pairs on
// the same scalar handler as an unexpected or changed successor.
template <Op op, unsigned... choices>
Handler select_successor(unsigned successor) {
  Handler fn = &run_hot<op>;
  ((fn = successor == choices ? &run_hot<op, choices> : fn), ...);
  return fn;
}
template <Op op>
XE_INTERP_TAIL uint32_t vector_watch(Context* c, DispatchCache* cache,
                                     uint32_t pc, uint32_t w, uint32_t ra,
                                     Mapping bias) {
  auto& e = cache->entries[(pc >> 2) & DispatchCache::kEntryMask];
  if (++e.visits >= 128) {
    e = {run_hot<op>, w};
    [[clang::musttail]] return trace_engine::begin(c, cache, pc, pc, ra, bias);
  }
  [[clang::musttail]] return run_hot<op>(c, cache, pc, w, ra, bias);
}
Handler monitor_vector(uint32_t w, Handler current) {
  switch (ppc::LookupOpcode(w)) {
    case Op::vmrghw:
      return current == run_hot<Op::vmrghw> ? vector_watch<Op::vmrghw>
                                            : current;
    case Op::vmrglw:
      return current == run_hot<Op::vmrglw> ? vector_watch<Op::vmrglw>
                                            : current;
    case Op::vmrghw128:
      return current == run_hot<Op::vmrghw128> ? vector_watch<Op::vmrghw128>
                                               : current;
    case Op::vmrglw128:
      return current == run_hot<Op::vmrglw128> ? vector_watch<Op::vmrglw128>
                                               : current;
    case Op::vmsum4fp128:
      return current == run_hot<Op::vmsum4fp128> ? vector_watch<Op::vmsum4fp128>
                                                 : current;
    case Op::vmsum3fp128:
      return current == run_hot<Op::vmsum3fp128> ? vector_watch<Op::vmsum3fp128>
                                                 : current;
    case Op::vspltw128:
      return current == run_hot<Op::vspltw128> ? vector_watch<Op::vspltw128>
                                               : current;
    case Op::vmulfp128:
      return current == run_hot<Op::vmulfp128> ? vector_watch<Op::vmulfp128>
                                               : current;
    case Op::vmaddfp:
      return current == run_hot<Op::vmaddfp> ? vector_watch<Op::vmaddfp>
                                             : current;
    case Op::vmaddfp128:
      return current == run_hot<Op::vmaddfp128> ? vector_watch<Op::vmaddfp128>
                                                : current;
    case Op::vsubfp128:
      return current == run_hot<Op::vsubfp128> ? vector_watch<Op::vsubfp128>
                                               : current;
    case Op::vaddfp128:
      return current == run_hot<Op::vaddfp128> ? vector_watch<Op::vaddfp128>
                                               : current;
    case Op::vperm128:
      return current == run_hot<Op::vperm128> ? vector_watch<Op::vperm128>
                                              : current;
    default:
      return current;
  }
}
// Decoded handlers carry only the control form. A cache entry can be
// shared by different sites with the same word, so always use the actual
// instruction address. CTR tests and absolute encodings stay generic.
template <bool conditional, bool positive, bool link>
XE_INTERP_TAIL uint32_t relative(Context* c, DispatchCache* cache, uint32_t pc,
                                 uint32_t w, uint32_t ra, Mapping bias) {
  uint32_t next = pc + 4;
  if constexpr (link) {
    c->lr = next;
  }
  if (!conditional || bool(cr(c)[(w >> 16) & 31]) == positive) {
    next = pc + (conditional ? uint32_t(int16_t(w) & ~3)
                             : uint32_t(int32_t(w << 6) >> 6 & ~3));
    if (next < 0x10000 || next >= 0xe0000000 ||
        next - kCallbackBase < kCallbackSize ||
        __atomic_load_n(&c->preempt_requested, __ATOMIC_RELAXED)) {
      return next;
    }
  }
  if (next == ra || !(next & 4095)) {
    return next;
  }
  uint32_t live = bias.instruction(next);
  auto fn = dispatch(cache, next, live);
  [[clang::musttail]] return fn(c, cache, next, live, ra, bias);
}
template <Op op>
inline Handler branch_choice(uint32_t word) {
  if constexpr (op == Op::bx) {
    if (!(word & 2)) {
      return word & 1 ? relative<false, false, true>
                      : relative<false, false, false>;
    }
  } else if constexpr (op == Op::bcx) {
    if ((word & 0x02800003u) == 0x00800000u) {
      return word & 0x01000000u ? relative<true, true, false>
                                : relative<true, false, false>;
    }
  }
  return run_hot<op>;
}

// A non-record rotate and mask can reduce to a logical shift or extract.
// Keep this rule independent of the sampled offsets and register numbers.
enum class WordMove { left, right, low, high, bit };
template <WordMove kind>
inline uint32_t word_move(uint32_t w, uint32_t x) {
  unsigned mb = (w >> 6) & 31, me = (w >> 1) & 31, b = (w >> 11) & 31;
  if constexpr (kind == WordMove::left) {
    return x << b;
  }
  if constexpr (kind == WordMove::right) {
    return x >> mb;
  }
  if constexpr (kind == WordMove::low) {
    return x & (0xffffffffu >> mb);
  }
  if constexpr (kind == WordMove::high) {
    return x & (0xffffffffu << (31 - me));
  }
  return (x >> ((0u - b) & 31)) & 1u;
}
template <WordMove kind>
XE_INTERP_TAIL uint32_t move_word(Context* c, DispatchCache* cache, uint32_t pc,
                                  uint32_t w, uint32_t ra, Mapping bias) {
  c->r[(w >> 16) & 31] = word_move<kind>(w, uint32_t(c->r[(w >> 21) & 31]));
  uint32_t next = pc + 4;
  if (next == ra || !(next & 4095)) {
    return next;
  }
  uint32_t live = bias.instruction(next);
  auto fn = dispatch(cache, next, live);
  [[clang::musttail]] return fn(c, cache, next, live, ra, bias);
}
inline Handler decode_move(uint32_t w) {
  unsigned mb = (w >> 6) & 31, me = (w >> 1) & 31, b = (w >> 11) & 31;
  if (!mb && me == 31 - b) {
    return move_word<WordMove::left>;
  }
  if (me == 31 && mb + b == 32) {
    return move_word<WordMove::right>;
  }
  if (!b && me == 31) {
    return move_word<WordMove::low>;
  }
  if (!b && !mb) {
    return move_word<WordMove::high>;
  }
  if (mb == 31 && me == 31) {
    return move_word<WordMove::bit>;
  }
  return run_hot<Op::rlwinmx, 0, true>;
}

// An ordinary word comparison may be followed by a branch on its own
// result. Only the condition class is compiled in. Recheck every field
// used to select the prediction before consuming the live branch.
template <Op op, unsigned bit, bool positive, bool wide = false>
XE_INTERP_TAIL uint32_t test_word(Context* c, DispatchCache* cache, uint32_t pc,
                                  uint32_t w, uint32_t ra, Mapping bias) {
  constexpr bool floating = op == Op::fcmpu || op == Op::fcmpo;
  constexpr bool is_signed = op == Op::cmp || op == Op::cmpi;
  using I = std::conditional_t<wide, int64_t, int32_t>;
  using U = std::conditional_t<wide, uint64_t, uint32_t>;
  using T =
      std::conditional_t<floating, double, std::conditional_t<is_signed, I, U>>;
  const unsigned field = (w >> 21) & 28;
  T x, y;
  if constexpr (floating) {
    x = c->f[(w >> 16) & 31];
    y = c->f[(w >> 11) & 31];
    const uint32_t flags = (x < y) | ((x > y) << 8) | ((x == y) << 16) |
                           (std::isunordered(x, y) << 24);
    std::memcpy(cr(c) + field, &flags, 4);
  } else {
    x = T(c->r[(w >> 16) & 31]);
    y = op == Op::cmpi    ? T(int16_t(w))
        : op == Op::cmpli ? T(uint16_t(w))
                          : T(c->r[(w >> 11) & 31]);
    compare(c, field, x, y);
  }
  uint32_t next = pc + 4;
  if (next == ra || !(next & 4095)) {
    return next;
  }
  auto live = bias.instruction(next);
  const uint32_t wanted =
      0x40800000u | (uint32_t(positive) << 24) | ((field + bit) << 16);
  if ((live & 0xff9f0003u) == wanted &&
      (int16_t(live) > -128 || !cache->use_whole_loops)) {
    bool condition = bit == 0 ? x < y : bit == 1 ? x > y : x == y;
    const bool take = condition == positive;
    next += take ? int16_t(live) : 4;
    if (next == ra || next < 0x10000 || next >= 0xe0000000 ||
        next - kCallbackBase < kCallbackSize ||
        (take && __atomic_load_n(&c->preempt_requested, __ATOMIC_RELAXED))) {
      return next;
    }
    live = bias.instruction(next);
  }
  auto fn = dispatch(cache, next, live);
  [[clang::musttail]] return fn(c, cache, next, live, ra, bias);
}
template <Op op, bool wide = false>
inline Handler comparison_handler(unsigned bit, bool first) {
  if (bit == 0) {
    return first ? test_word<op, 0, true, wide> : test_word<op, 0, false, wide>;
  }
  if (bit == 1) {
    return first ? test_word<op, 1, true, wide> : test_word<op, 1, false, wide>;
  }
  return first ? test_word<op, 2, true, wide> : test_word<op, 2, false, wide>;
}
Handler plan_comparison(Handler original, uint32_t w, uint32_t branch) {
  if ((branch & 0xfe800003u) != 0x40800000u ||
      ((branch >> 16) & 28) != ((w >> 21) & 28) || int16_t(branch) <= -128) {
    return original;
  }
  const unsigned bit = (branch >> 16) & 3;
  if (bit == 3) {
    return original;
  }
  bool first = (branch & 0x1000000u) != 0;
  if (original == run_hot<Op::cmpli, 0, true>) {
    return comparison_handler<Op::cmpli>(bit, first);
  }
  if (original == run_hot<Op::cmpi, 0, true>) {
    return comparison_handler<Op::cmpi>(bit, first);
  }
  if (original == run_hot<Op::cmp, 0, true>) {
    return comparison_handler<Op::cmp>(bit, first);
  }
  if (original == run_hot<Op::cmpl, 0, true>) {
    return comparison_handler<Op::cmpl>(bit, first);
  }
  if (original == run_hot<Op::cmp>) {
    return comparison_handler<Op::cmp, true>(bit, first);
  }
  if (original == run_hot<Op::cmpl>) {
    return comparison_handler<Op::cmpl, true>(bit, first);
  }
  if (original == run_hot<Op::cmpi>) {
    return comparison_handler<Op::cmpi, true>(bit, first);
  }
  if (original == run_hot<Op::cmpli>) {
    return comparison_handler<Op::cmpli, true>(bit, first);
  }
  if (original == run_hot<Op::fcmpu>) {
    return comparison_handler<Op::fcmpu>(bit, first);
  }
  if (original == run_hot<Op::fcmpo>) {
    return comparison_handler<Op::fcmpo>(bit, first);
  }
  return original;
}

// Pay for edge counts only until we have made an admission decision.
// Then replace this stub with the original compiled branch handler.
template <Op op>
XE_INTERP_TAIL uint32_t trace_watch(Context* c, DispatchCache* cache,
                                    uint32_t pc, uint32_t w, uint32_t ra,
                                    Mapping bias) {
  auto& entry = cache->entries[(pc >> 2) & DispatchCache::kEntryMask];
  uint32_t target = pc + (op == Op::bx ? uint32_t(int32_t(w << 6) >> 6 & ~3)
                                       : uint32_t(int16_t(w) & ~3));
  unsigned bo = (w >> 21) & 31;
  if (w & 1) {
    c->lr = pc + 4;
  }
  bool take = op == Op::bx ||
              (((bo & 4) || branch_on_count(c, bo)) &&
               ((bo & 16) || bool(cr(c)[(w >> 16) & 31]) == bool(bo & 8)));
  uint32_t next = take ? target : pc + 4;
  if (next == ra || next < 0x10000 || next >= 0xe0000000 ||
      next - kCallbackBase < kCallbackSize || !(next & 4095) ||
      (take && __atomic_load_n(&c->preempt_requested, __ATOMIC_RELAXED))) {
    return next;
  }
  if (!cache->use_traces || (take && ++entry.visits >= 16)) {
    entry.fn = branch_choice<op>(w);
    if (take && cache->use_traces) {
      [[clang::musttail]] return trace_engine::begin(c, cache, next, pc, ra,
                                                     bias);
    }
  }
  auto word = bias.instruction(next);
  auto fn = dispatch(cache, next, word);
  [[clang::musttail]] return fn(c, cache, next, word, ra, bias);
}
// A cold taken edge is the only point where both involved code pages
// are known to be live. Never speculate through an unmapped middle page.
XE_INTERP_TAIL uint32_t discover_loop(Context* c, DispatchCache* cache,
                                      uint32_t pc, uint32_t w, uint32_t ra,
                                      Mapping bias) {
  auto& slot = cache->entries[(pc >> 2) & DispatchCache::kEntryMask];

  unsigned bo = (w >> 21) & 31;
  bool take = bo == 16 ? branch_on_count(c, 16)
                       : bool(cr(c)[(w >> 16) & 31]) == bool(bo & 8);
  // A one-trip invocation has not proved that this is a cold loop.
  if (take || !cache->use_whole_loops) {
    slot = {
        cache->use_traces ? trace_watch<Op::bcx> : branch_choice<Op::bcx>(w),
        w};
  }
  uint32_t next = take ? pc + int16_t(w) : pc + 4;
  if (next == ra || next < 0x10000 || next >= 0xe0000000 ||
      next - kCallbackBase < kCallbackSize || (!take && !(next & 4095)) ||
      (take && __atomic_load_n(&c->preempt_requested, __ATOMIC_RELAXED))) {
    return next;
  }
  uint32_t live = bias.instruction(next);
  if (take && cache->use_whole_loops && next >= 0x80040000u &&
      pc < 0x90000000u && ra - next > pc - next &&
      ((live >> 26) == 32 || (live >> 26) == 7)) {
    auto plan = std::unique_ptr<WholeLoop>(new WholeLoop);
#if XE_PLATFORM_APPLE
    if (auto* sample = activity::Recording()) {
      ++sample->loops;
    }
#endif
    if (whole_loop::build(c, *plan, next, pc, w)) {
#if XE_PLATFORM_APPLE
      if (auto* sample = activity::Recording()) {
        ++sample->loop_installs;
      }
#endif
      auto& cached = cache->whole_loops[whole_loop::bucket(next)];
      if (cached && cached->pc != next) {
        // Re-arm a displaced back edge so it can learn a new plan later.
        auto& old =
            cache->entries[(cached->last >> 2) & DispatchCache::kEntryMask];
        const auto previous = old.fn;
        if (previous == run_hot<Op::bcx> || previous == trace_watch<Op::bcx> ||
            previous == relative<true, true, false> ||
            previous == relative<true, false, false>) {
          old = {refill, 0};
        }
      }
      cached = std::move(plan);
      cache->entries[(next >> 2) & DispatchCache::kEntryMask] = {
          whole_loop::execute, live};
    }
  }
  auto fn = dispatch(cache, next, live);
  [[clang::musttail]] return fn(c, cache, next, live, ra, bias);
}
Handler decode_handler(uint32_t w, unsigned successor) {
  // Handle common encodings directly on a cache miss. For extended
  // opcodes the low bit is included so record forms retain the normal
  // decoder. Treat a possible successor as a hint, even for a hot pair.
  switch (w >> 26) {
    case 7:
      return &run_hot<Op::mulli>;
    case 8:
      return &run_hot<Op::subficx>;
    case 10:
      return (w & 0x200000) ? &run_hot<Op::cmpli>
                            : &run_hot<Op::cmpli, 0, true>;
    case 11:
      return (w & 0x200000) ? &run_hot<Op::cmpi> : &run_hot<Op::cmpi, 0, true>;
    case 12:
      return &run_hot<Op::addic>;
    case 13:
      return &run_hot<Op::addicx>;
    case 14:
      return select_pair<Op::addi>(w, successor);
    case 15:
      return select_pair<Op::addis>(w, successor);
    case 16:
      if (int16_t(w) <= -128 && int16_t(w) > -int(WholeLoop::kLimit * 4) &&
          ((w & 0xffff0003u) == 0x42000000u ||
           (w & 0xfe800003u) == 0x40800000u)) {
        return discover_loop;
      }
      if (!(w & 2) && int16_t(w) < 0) {
        return trace_watch<Op::bcx>;
      }
      return branch_choice<Op::bcx>(w);
    case 18:
      if (!(w & 3) && (w & 0x2000000)) {
        return trace_watch<Op::bx>;
      }
      return branch_choice<Op::bx>(w);
    case 19:
      if ((w & 2046) == 32) {
        return &run_hot<Op::bclrx>;
      }
      if ((w & 2046) == 1056) {
        return &run_hot<Op::bcctrx>;
      }
      break;
    case 21:
      if (!(w & 1) && ((w >> 6) & 31) <= ((w >> 1) & 31)) {
        return decode_move(w);
      }
      return &run_hot<Op::rlwinmx>;
    case 24:
      return &run_hot<Op::ori>;
    case 25:
      return &run_hot<Op::oris>;
    case 26:
      return &run_hot<Op::xori>;
    case 28:
      return &run_hot<Op::andix>;
    case 31:
      switch (w & 2047) {
        case 150:
          return &run_hot<Op::mulhwx>;
        case 22:
          return &run_hot<Op::mulhwux>;
        case 686:  // lhax
          return &run_hot<Op::lhax>;
        case 889:  // or.
          return &run_hot<Op::orx, 0, false, false, true>;
        case 888:
          if (is_delay_hint(w)) {
            return slow;
          }
          return select_successor<Op::orx, 18, 31, 14, 32>(successor);
        case 532:
          return select_successor<Op::addx, 16, 32, 14>(successor);
        case 678:
          if (((w >> 11) & 1023) == 256 || ((w >> 11) & 1023) == 288) {
            return select_successor<Op::mfspr, 18, 36>(successor);
          }
          break;
        case 934:
          if (((w >> 11) & 1023) == 256 || ((w >> 11) & 1023) == 288) {
            return select_successor<Op::mtspr, 19>(successor);
          }
          break;
        case 80:
          return &run_hot<Op::subfx>;
        case 46:
          return &run_hot<Op::lwzx>;
        case 302:
          return &run_hot<Op::stwx>;
        case 1070:
          return select_pair<Op::lfsx>(w, successor);
        case 1326:
          return select_pair<Op::stfsx>(w, successor);
        case 0:
          return (w & 0x200000) ? &run_hot<Op::cmp>
                                : &run_hot<Op::cmp, 0, true>;
        case 64:
          return (w & 0x200000) ? &run_hot<Op::cmpl>
                                : &run_hot<Op::cmpl, 0, true>;
      }
      break;
    case 32:
      return select_pair<Op::lwz>(w, successor);
    case 33:
      return &run_hot<Op::lwzu>;
    case 34:
      return &run_hot<Op::lbz>;
    case 36:
      return select_pair<Op::stw>(w, successor);
    case 37:
      return select_successor<Op::stwu, 16, 32>(successor);
    case 38:
      return select_successor<Op::stb, 14>(successor);
    case 40:
      return select_successor<Op::lhz, 31>(successor);
    case 42:
      return &run_hot<Op::lha>;
    case 44:
      return &run_hot<Op::sth>;
    case 48:
      return select_pair<Op::lfs>(w, successor);
    case 49:
      return &run_hot<Op::lfsu>;
    case 50:
      return &run_hot<Op::lfd>;
    case 51:
      return &run_hot<Op::lfdu>;
    case 52:
      return select_pair<Op::stfs>(w, successor);
    case 53:
      return &run_hot<Op::stfsu>;
    case 54:
      return &run_hot<Op::stfd>;
    case 55:
      return &run_hot<Op::stfdu>;
    case 58:
      if (!(w & 3)) {
        return &run_hot<Op::ld>;
      }
      if ((w & 3) == 1) {
        return &run_hot<Op::ldu>;
      }
      break;
    case 59:
      switch (w & 63) {
        case 40:
          return &run_hot<Op::fsubsx>;
        case 42:
          return &run_hot<Op::faddsx>;
        case 50:
          return &run_hot<Op::fmulsx>;
        case 56:
          return &run_hot<Op::fmsubsx>;
        case 58:
          return &run_hot<Op::fmaddsx>;
        case 60:
          return &run_hot<Op::fnmsubsx>;
        case 62:
          return &run_hot<Op::fnmaddsx>;
      }
      break;
    case 62:
      if (!(w & 3)) {
        return &run_hot<Op::std>;
      }
      if ((w & 3) == 1) {
        return &run_hot<Op::stdu>;
      }
      break;
    case 63:
      switch (w & 2047) {
        case 0:
          return &run_hot<Op::fcmpu>;
        case 144:
          return &run_hot<Op::fmrx>;
      }
      break;
  }
  Op op = ppc::LookupOpcode(w);
  switch (op) {
    case Op::subfcx:
      return (w & 1025) ? slow : &run_hot<Op::subfcx>;
    case Op::subfex:
      return (w & 1025) ? slow : &run_hot<Op::subfex>;
    case Op::addcx:
      return (w & 1025) ? slow : &run_hot<Op::addcx>;
    case Op::addex:
      return (w & 1025) ? slow : &run_hot<Op::addex>;
    case Op::mulldx:
      return (w & 1025) ? slow : &run_hot<Op::mulldx>;
    case Op::divwux:
      return (w & 1025) ? slow : &run_hot<Op::divwux>;
    case Op::divwx:
      return (w & 1025) ? slow : &run_hot<Op::divwx>;
    case Op::sldx:
      return (w & 1) ? slow : &run_hot<Op::sldx>;
    case Op::srdx:
      return (w & 1) ? slow : &run_hot<Op::srdx>;
    case Op::sradx:
      return (w & 1) ? slow : &run_hot<Op::sradx>;
    case Op::lhzu:
      return &run_hot<Op::lhzu>;
    case Op::lhau:
      return &run_hot<Op::lhau>;
    case Op::stfsux:
      return &run_hot<Op::stfsux>;
    case Op::fresx:
      return (w & 1) ? slow : &run_hot<Op::fresx>;
    case Op::frsqrtex:
      return (w & 1) ? slow : &run_hot<Op::frsqrtex>;
    case Op::lvsl:
      return &run_hot<Op::lvsl>;
    case Op::lvsl128:
      return &run_hot<Op::lvsl128>;
    case Op::lvsr:
      return &run_hot<Op::lvsr>;
    case Op::lvsr128:
      return &run_hot<Op::lvsr128>;
    case Op::stvlx:
      return &run_hot<Op::stvlx>;
    case Op::stvrx:
      return &run_hot<Op::stvrx>;
    case Op::stvrx128:
      return &run_hot<Op::stvrx128>;
    case Op::vspltisb:
      return &run_hot<Op::vspltisb>;
    case Op::vspltish:
      return &run_hot<Op::vspltish>;
    case Op::vspltisw:
      return &run_hot<Op::vspltisw>;
    case Op::vspltisw128:
      return &run_hot<Op::vspltisw128>;
    case Op::vrlimi128:
      return &run_hot<Op::vrlimi128>;
    case Op::vupkhsh:
      return &run_hot<Op::vupkhsh>;
    case Op::vupkhsh128:
      return &run_hot<Op::vupkhsh128>;
    case Op::vupklsh:
      return &run_hot<Op::vupklsh>;
    case Op::vupklsh128:
      return &run_hot<Op::vupklsh128>;
    case Op::vcfsx:
      return &run_hot<Op::vcfsx>;
    case Op::vcfux:
      return &run_hot<Op::vcfux>;
    case Op::vcsxwfp128:
      return &run_hot<Op::vcsxwfp128>;
    case Op::vcuxwfp128:
      return &run_hot<Op::vcuxwfp128>;
    case Op::vctsxs:
      return &run_hot<Op::vctsxs>;
    case Op::vctuxs:
      return &run_hot<Op::vctuxs>;
    case Op::vcfpsxws128:
      return &run_hot<Op::vcfpsxws128>;
    case Op::vcfpuxws128:
      return &run_hot<Op::vcfpuxws128>;
    case Op::vrefp:
      return &run_hot<Op::vrefp>;
    case Op::vrefp128:
      return &run_hot<Op::vrefp128>;
    case Op::vrsqrtefp:
      return &run_hot<Op::vrsqrtefp>;
    case Op::vrsqrtefp128:
      return &run_hot<Op::vrsqrtefp128>;
    case Op::vcmpgtub:
      return &run_hot<Op::vcmpgtub>;
    case Op::vcmpequb:
      return &run_hot<Op::vcmpequb>;
    case Op::vadduwm:
      return &run_hot<Op::vadduwm>;
    case Op::vsubuwm:
      return &run_hot<Op::vsubuwm>;
    case Op::vandc:
      return &run_hot<Op::vandc>;
    case Op::vandc128:
      return &run_hot<Op::vandc128>;
    case Op::vslw:
      return &run_hot<Op::vslw>;
    case Op::vslw128:
      return &run_hot<Op::vslw128>;
    case Op::vsrw:
      return &run_hot<Op::vsrw>;
    case Op::vsrw128:
      return &run_hot<Op::vsrw128>;
    case Op::addzex:
      return (w & 1025) ? slow : &run_hot<Op::addzex>;
    case Op::ldx:
      return &run_hot<Op::ldx>;
    case Op::stdx:
      return &run_hot<Op::stdx>;
    case Op::sthu:
      return &run_hot<Op::sthu>;
    case Op::twi:
      return &run_hot<Op::twi>;
    case Op::vupkd3d128:
      return &run_hot<Op::vupkd3d128>;
    case Op::vpkd3d128:
      return &run_hot<Op::vpkd3d128>;
    case Op::vcmpbfp:
      return &run_hot<Op::vcmpbfp>;
    case Op::vcmpbfp128:
      return &run_hot<Op::vcmpbfp128>;
    case Op::vsl:
      return &run_hot<Op::vsl>;
    case Op::vsr:
      return &run_hot<Op::vsr>;
    case Op::vslb:
      return &run_hot<Op::vslb>;
    case Op::vsrb:
      return &run_hot<Op::vsrb>;
    case Op::vaddubm:
      return &run_hot<Op::vaddubm>;
    case Op::vupkhsb:
      return &run_hot<Op::vupkhsb>;
    case Op::vupkhsb128:
      return &run_hot<Op::vupkhsb128>;
    case Op::vupklsb:
      return &run_hot<Op::vupklsb>;
    case Op::vupklsb128:
      return &run_hot<Op::vupklsb128>;
    case Op::sc:
      return ((w >> 5) & 127) == 2 ? &run_hot<Op::sc> : slow;
    case Op::mfcr:
      return &run_hot<Op::mfcr>;
    case Op::lvlx:
      return &run_hot<Op::lvlx>;
    case Op::lvrx:
      return &run_hot<Op::lvrx>;
    case Op::lvlx128:
      return &run_hot<Op::lvlx128>;
    case Op::lvrx128:
      return &run_hot<Op::lvrx128>;
    case Op::vmrghw:
      return &run_hot<Op::vmrghw>;
    case Op::vmrghw128:
      return &run_hot<Op::vmrghw128>;
    case Op::vmrglw:
      return &run_hot<Op::vmrglw>;
    case Op::vmrglw128:
      return &run_hot<Op::vmrglw128>;
    case Op::vmsum3fp128:
      return &run_hot<Op::vmsum3fp128>;
    case Op::vmsum4fp128:
      return &run_hot<Op::vmsum4fp128>;
    case Op::vsldoi:
      return &run_hot<Op::vsldoi>;
    case Op::vsldoi128:
      return &run_hot<Op::vsldoi128>;
    case Op::vpermwi128:
      return &run_hot<Op::vpermwi128>;
    case Op::vcmpgtfp:
      return &run_hot<Op::vcmpgtfp>;
    case Op::vcmpgtfp128:
      return &run_hot<Op::vcmpgtfp128>;
    case Op::vcmpequw:
      return &run_hot<Op::vcmpequw>;
    case Op::vcmpequw128:
      return &run_hot<Op::vcmpequw128>;
    case Op::vcmpeqfp:
      return &run_hot<Op::vcmpeqfp>;
    case Op::vcmpeqfp128:
      return &run_hot<Op::vcmpeqfp128>;
    case Op::fsqrtx:
      return (w & 1) ? slow : &run_hot<Op::fsqrtx>;
    case Op::fdivx:
      return (w & 1) ? slow : &run_hot<Op::fdivx>;
    case Op::fnmsubx:
      return (w & 1) ? slow : &run_hot<Op::fnmsubx>;
    case Op::fmsubx:
      return (w & 1) ? slow : &run_hot<Op::fmsubx>;
    case Op::fnmaddx:
      return (w & 1) ? slow : &run_hot<Op::fnmaddx>;
    case Op::fsqrtsx:
      return (w & 1) ? slow : &run_hot<Op::fsqrtsx>;
    case Op::fdivsx:
      return (w & 1) ? slow : &run_hot<Op::fdivsx>;
    case Op::rlwimix:
      return (w & 1) ? slow : &run_hot<Op::rlwimix>;
    case Op::rldiclx:
      return (w & 1) ? slow : &run_hot<Op::rldiclx>;
    case Op::rldicrx:
      return (w & 1) ? slow : &run_hot<Op::rldicrx>;
    case Op::lfdx:
      return &run_hot<Op::lfdx>;
    case Op::stfdx:
      return &run_hot<Op::stfdx>;
    case Op::stfiwx:
      return &run_hot<Op::stfiwx>;
    case Op::negx:
      return (w & 1025) ? slow : &run_hot<Op::negx>;
    case Op::cntlzwx:
      return (w & 1) ? slow : &run_hot<Op::cntlzwx>;
    case Op::cntlzdx:
      return (w & 1) ? slow : &run_hot<Op::cntlzdx>;
    case Op::vaddfp:
      return &run_hot<Op::vaddfp>;
    case Op::vaddfp128:
      return &run_hot<Op::vaddfp128>;
    case Op::vsubfp:
      return &run_hot<Op::vsubfp>;
    case Op::vsubfp128:
      return &run_hot<Op::vsubfp128>;
    case Op::vmulfp128:
      return &run_hot<Op::vmulfp128>;
    case Op::vmaxfp:
      return &run_hot<Op::vmaxfp>;
    case Op::vmaxfp128:
      return &run_hot<Op::vmaxfp128>;
    case Op::vminfp:
      return &run_hot<Op::vminfp>;
    case Op::vminfp128:
      return &run_hot<Op::vminfp128>;
    case Op::vmaddfp:
      return &run_hot<Op::vmaddfp>;
    case Op::vnmsubfp:
      return &run_hot<Op::vnmsubfp>;
    case Op::vmaddfp128:
      return &run_hot<Op::vmaddfp128>;
    case Op::vmaddcfp128:
      return &run_hot<Op::vmaddcfp128>;
    case Op::vnmsubfp128:
      return &run_hot<Op::vnmsubfp128>;
    case Op::vor:
      return &run_hot<Op::vor>;
    case Op::vor128:
      return &run_hot<Op::vor128>;
    case Op::vxor:
      return &run_hot<Op::vxor>;
    case Op::vxor128:
      return &run_hot<Op::vxor128>;
    case Op::vand:
      return &run_hot<Op::vand>;
    case Op::vand128:
      return &run_hot<Op::vand128>;
    case Op::vspltw:
      return &run_hot<Op::vspltw>;
    case Op::vspltw128:
      return &run_hot<Op::vspltw128>;
    case Op::stvewx:
      return &run_hot<Op::stvewx>;
    case Op::stvewx128:
      return &run_hot<Op::stvewx128>;
    case Op::vsel:
      return &run_hot<Op::vsel>;
    case Op::vsel128:
      return &run_hot<Op::vsel128>;
    case Op::vcmpgefp:
      return &run_hot<Op::vcmpgefp>;
    case Op::vcmpgefp128:
      return &run_hot<Op::vcmpgefp128>;
    case Op::vperm:
      return &run_hot<Op::vperm>;
    case Op::vperm128:
      return &run_hot<Op::vperm128>;
    case Op::lvx:
      return &run_hot<Op::lvx>;
    case Op::stvx:
      return &run_hot<Op::stvx>;
    case Op::lvewx:
      return &run_hot<Op::lvewx>;
    case Op::lvewx128:
      return &run_hot<Op::lvewx128>;
    case Op::fmulsx:
      return (w & 1) ? slow : &run_hot<Op::fmulsx>;
    case Op::faddsx:
      return (w & 1) ? slow : &run_hot<Op::faddsx>;
    case Op::fsubsx:
      return (w & 1) ? slow : &run_hot<Op::fsubsx>;
    case Op::fmaddsx:
      return (w & 1) ? slow : &run_hot<Op::fmaddsx>;
    case Op::fmulx:
      return (w & 1) ? slow : &run_hot<Op::fmulx>;
    case Op::faddx:
      return (w & 1) ? slow : &run_hot<Op::faddx>;
    case Op::fsubx:
      return (w & 1) ? slow : &run_hot<Op::fsubx>;
    case Op::fmaddx:
      return (w & 1) ? slow : &run_hot<Op::fmaddx>;
    case Op::frspx:
      return (w & 1) ? slow : &run_hot<Op::frspx>;
    case Op::fcfidx:
      return (w & 1) ? slow : &run_hot<Op::fcfidx>;
    case Op::fctidzx:
      return (w & 1) ? slow : &run_hot<Op::fctidzx>;
    case Op::fctiwzx:
      return (w & 1) ? slow : &run_hot<Op::fctiwzx>;
    case Op::fmrx:
      return (w & 1) ? slow : &run_hot<Op::fmrx>;
    case Op::fnegx:
      return (w & 1) ? slow : &run_hot<Op::fnegx>;
    case Op::fabsx:
      return (w & 1) ? slow : &run_hot<Op::fabsx>;
    case Op::fselx:
      return (w & 1) ? slow : &run_hot<Op::fselx>;
    case Op::fcmpu:
      return (w & 1) ? slow : &run_hot<Op::fcmpu>;
    case Op::fcmpo:
      return (w & 1) ? slow : &run_hot<Op::fcmpo>;
    case Op::lhzx:
      return &run_hot<Op::lhzx>;
    case Op::sthx:
      return &run_hot<Op::sthx>;
    case Op::stbx:
      return &run_hot<Op::stbx>;
    case Op::lbzu:
      return &run_hot<Op::lbzu>;
    case Op::stbu:
      return &run_hot<Op::stbu>;
    case Op::lfsx:
      return select_pair<Op::lfsx>(w, successor);
    case Op::stfsx:
      return select_pair<Op::stfsx>(w, successor);
    case Op::addx:
      return (!(w & 1025)) ? &run_hot<Op::addx> : slow;
    case Op::subfx:
      return (!(w & 1025)) ? &run_hot<Op::subfx> : slow;
    case Op::mullwx:
      return (!(w & 1025)) ? &run_hot<Op::mullwx> : slow;
    case Op::orx:
      return (w & 1) || is_delay_hint(w) ? slow : &run_hot<Op::orx>;
    case Op::xorx:
      return (!(w & 1)) ? &run_hot<Op::xorx> : slow;
    case Op::andx:
      return (!(w & 1)) ? &run_hot<Op::andx> : slow;
    case Op::andcx:
      return (!(w & 1)) ? &run_hot<Op::andcx> : slow;
    case Op::norx:
      return (!(w & 1)) ? &run_hot<Op::norx> : slow;
    case Op::slwx:
      return (!(w & 1)) ? &run_hot<Op::slwx> : slow;
    case Op::srwx:
      return (!(w & 1)) ? &run_hot<Op::srwx> : slow;
    case Op::srawix:
      return (!(w & 1)) ? &run_hot<Op::srawix> : slow;
    case Op::extshx:
      return (!(w & 1)) ? &run_hot<Op::extshx> : slow;
    case Op::extsbx:
      return (!(w & 1)) ? &run_hot<Op::extsbx> : slow;
    case Op::extswx:
      return (!(w & 1)) ? &run_hot<Op::extswx> : slow;
    case Op::cmp:
      return (w & 0x200000) ? &run_hot<Op::cmp> : &run_hot<Op::cmp, 0, true>;
    case Op::cmpl:
      return (w & 0x200000) ? &run_hot<Op::cmpl> : &run_hot<Op::cmpl, 0, true>;
    case Op::lwzx:
      return &run_hot<Op::lwzx>;
    case Op::lbzx:
      return &run_hot<Op::lbzx>;
    case Op::stwx:
      return &run_hot<Op::stwx>;
    case Op::lvx128:
      return &run_hot<Op::lvx128>;
    case Op::stvx128:
      return &run_hot<Op::stvx128>;
    case Op::stvlx128:
      return &run_hot<Op::stvlx128>;
    case Op::dcbz:
      return &run_hot<Op::dcbz>;
    case Op::dcbz128:
      return &run_hot<Op::dcbz128>;
    case Op::dcbt:
      return &run_hot<Op::dcbt>;
    case Op::dcbst:
      return &run_hot<Op::dcbst>;
    case Op::dcbf:
      return &run_hot<Op::dcbf>;
    case Op::dcbtst:
      return &run_hot<Op::dcbtst>;
    case Op::mfspr:
      return (((w >> 11) & 1023) == 256 || ((w >> 11) & 1023) == 288)
                 ? &run_hot<Op::mfspr>
                 : slow;
    case Op::mtspr:
      return (((w >> 11) & 1023) == 256 || ((w >> 11) & 1023) == 288)
                 ? &run_hot<Op::mtspr>
                 : slow;
    default:
      return slow;
  }
}
#endif
}  // namespace

#undef XE_INTERP_TAIL
