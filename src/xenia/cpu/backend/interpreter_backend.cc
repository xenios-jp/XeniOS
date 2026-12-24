/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/base/platform.h"
#include "xenia/cpu/cpu_activity.h"
#if XE_ARCH_ARM64
#include "xenia/cpu/backend/interpreter_backend.h"

#include <arm_neon.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cfenv>
#include <cmath>
#include <cstring>
#include <limits>
#include <new>
#include "xenia/base/clock.h"
#include "xenia/base/logging.h"
#include "xenia/base/math.h"
#include "xenia/base/threading.h"
#include "xenia/cpu/backend/assembler.h"
#include "xenia/cpu/backend/interpreter_imports.h"
#include "xenia/cpu/backend/vrsqrte_table.h"
#include "xenia/cpu/cpu_flags.h"
#include "xenia/cpu/function.h"
#include "xenia/cpu/mmio_handler.h"
#include "xenia/cpu/ppc/ppc_context.h"
#include "xenia/cpu/ppc/ppc_estimates.h"
#include "xenia/cpu/ppc/ppc_instr.h"
#include "xenia/cpu/ppc/ppc_opcode_info.h"
#include "xenia/cpu/processor.h"
#include "xenia/cpu/thread_state.h"

DECLARE_bool(ignore_trap_instructions);
DECLARE_bool(release_core_in_spin_waits);
DEFINE_bool(interp_fast, true, "Chain predecoded PowerPC interpreter handlers.",
            "CPU");
DEFINE_bool(interp_pieces, true,
            "Run the interpreter from streams of compiled pieces.", "CPU");
DEFINE_bool(interp_blocks, true,
            "Use runtime-decoded PowerPC instruction blocks.", "CPU");
DEFINE_bool(interp_sequences, true,
            "Predecode common instruction sequences and scalar reductions.",
            "CPU");
DEFINE_bool(
    interp_regions, true,
    "Group longer scalar arithmetic and memory sequences in the interpreter.",
    "CPU");
DEFINE_bool(
    interp_whole_loops, true,
    "Keep counted streams and long scalar loops in the PowerPC interpreter.",
    "CPU");
DEFINE_bool(interp_vector_loops, true,
            "Interpret regular vector arithmetic loops as dataflow plans.",
            "CPU");
DEFINE_bool(interp_traces, true,
            "Follow guarded PowerPC traces with resident register slots.",
            "CPU");
namespace xe::cpu::backend {
using Context = ppc::PPCContext;
using Op = ppc::PPCOpcode;
namespace {
class InterpretedFunction final : public GuestFunction {
 public:
  InterpretedFunction(InterpreterBackend* backend, Module* module, uint32_t pc)
      : GuestFunction(module, pc), backend_(backend) {}
  uint8_t* machine_code() const override { return nullptr; }
  size_t machine_code_length() const override { return 0; }
  bool CallImpl(ThreadState* ts, uint32_t ra) override {
    return backend_->Execute(ts->context(), address(), ra);
  }

 private:
  InterpreterBackend* backend_;
};
struct Reservation {
  uint64_t raw;
  uint32_t address;
  uint32_t version;
  uint32_t size;
};
constexpr uint32_t kCallbackBase = 0x80000000u, kCallbackSize = 0x40000;
inline uint8_t* cr(Context* c) {
  return reinterpret_cast<uint8_t*>(c) + offsetof(Context, cr0);
}
template <class T>
inline void compare(Context* c, uint32_t n, T x, T y) {
  uint32_t mask =
      (x == y ? 0x10000u : (x < y ? 1u : 0x100u)) | (uint32_t(c->xer_so) << 24);
  std::memcpy(cr(c) + n, &mask, 4);
}
inline bool may_be_mmio(uint32_t addr) { return (addr >> 22) == 0x1ff; }
template <typename T>
inline T load_ram(const uint8_t* data) {
  T x;
  std::memcpy(&x, data, sizeof(x));
  if constexpr (sizeof(T) == 1) {
    return x;
  } else {
    return xe::byte_swap(x);
  }
}
template <typename T>
inline void store_ram(uint8_t* data, T x) {
  if constexpr (sizeof(T) > 1) {
    x = xe::byte_swap(x);
  }
  std::memcpy(data, &x, sizeof(x));
}
template <typename T>
inline T load(Context* c, uint32_t addr) {
  if constexpr (sizeof(T) == 4) {
    T x;
    if (may_be_mmio(addr) && MMIOHandler::global_handler() &&
        MMIOHandler::global_handler()->CheckLoad(addr, &x)) {
      return x;
    }
  }
  return load_ram<T>(c->TranslateVirtual(addr));
}
template <typename T>
inline void store(Context* c, uint32_t addr, T x) {
  if constexpr (sizeof(T) == 4) {
    if (may_be_mmio(addr) && MMIOHandler::global_handler() &&
        MMIOHandler::global_handler()->CheckStore(addr, x)) {
      return;
    }
  }
  store_ram(c->TranslateVirtual(addr), x);
}
// Match the PPC frontend for bc and bclr. Decrement the full CTR, but
// only its low word participates in the branch decision. A nonzero upper
// word must not turn a short counted loop into billions of iterations.
inline bool branch_on_count(Context* c, unsigned bo) {
  return (uint32_t(--c->ctr) == 0) == bool(bo & 2);
}
inline bool is_delay_hint(uint32_t w) {
  // db16cyc and the low thread priority hint recognized by InstrEmit_orx.
  return w == 0x7FFFFB78 || w == 0x7C210B78;
}
inline uint64_t mask64(unsigned mb, unsigned me) {
  uint64_t l = ~0ull >> mb, r = ~0ull << (63 - me);
  return mb <= me ? l & r : l | r;
}

}  // namespace

#include "xenia/cpu/backend/interpreter_math.inc"

// Dispatch specializes the shared arithmetic helpers above.
#include "xenia/cpu/backend/interpreter_dispatch.inc"

namespace {
// Match A64's two closely spaced delays before letting the scheduler run
// another fiber. Treat a consecutive run of hints as one delay. In particular,
// don't sleep once per instruction or make the host wait for a queued fiber.
void delay_hint(Context* c, uint32_t pc) {
  if (!cvars::release_core_in_spin_waits) {
    return;
  }
  auto& state = state_for(c);
  const uint32_t previous = state.last_delay_pc;
  state.last_delay_pc = pc;
  if (pc == previous + 4) {
    return;
  }
  static const uint64_t gap =
      std::max<uint64_t>(1, Clock::host_tick_frequency_raw() / 1000000);
  const uint64_t now = Clock::host_tick_count_raw();
  if (!state.last_delay_tick || now - state.last_delay_tick > gap) {
    state.last_delay_tick = now;
    return;
  }
  state.last_delay_tick = 0;
  constexpr uint64_t kReleaseNs = 60000;
  if (auto release = spin_wait_release_handler) {
    release(c, kReleaseNs);
  } else {
    xe::threading::NanoSleep(kReleaseNs);
  }
}
}  // namespace

bool InterpreterBackend::Initialize(Processor* processor) {
  XELOGI("PowerPC interpreter active (no JIT)");
  if (cvars::interp_pieces) {
    streams_ = InterpreterStreams::Create();
  }
  return Backend::Initialize(processor);
}
void InterpreterBackend::CommitExecutableRange(uint32_t begin, uint32_t end) {
  if (streams_) {
    streams_->Invalidate(begin, end);
  }
}
void InterpreterBackend::InvalidateDynamicCalls(uint32_t begin, uint32_t last) {
  if (streams_) {
    streams_->Invalidate(begin, last == UINT32_MAX ? last : last + 1);
  }
}
std::unique_ptr<Assembler> InterpreterBackend::CreateAssembler() {
  return nullptr;
}
std::unique_ptr<GuestFunction> InterpreterBackend::CreateGuestFunction(
    Module* mod, uint32_t address) {
  return std::make_unique<InterpretedFunction>(this, mod, address);
}
void InterpreterBackend::InitializeBackendContext(void* ctx) {
  new (static_cast<uint8_t*>(ctx) - sizeof(InterpreterState))
      InterpreterState{};
}
void InterpreterBackend::DeinitializeBackendContext(void* ctx) {
  state_for(ctx).~InterpreterState();
}
uint32_t InterpreterBackend::CreateGuestTrampoline(GuestTrampolineProc proc,
                                                   void* a, void* b,
                                                   bool long_term) {
  std::lock_guard lock(callback_mutex_);
  for (uint32_t off = 0; off < kCallbackSize; off += 8) {
    uint32_t addr = kCallbackBase + (long_term ? kCallbackSize - 8 - off : off);
    if (callbacks_.emplace(addr, Callback{proc, a, b}).second) {
      return addr;
    }
  }
  return 0;
}
void InterpreterBackend::FreeGuestTrampoline(uint32_t address) {
  std::lock_guard lock(callback_mutex_);
  callbacks_.erase(address);
}
bool InterpreterBackend::InvokeCallback(Context* c, uint32_t address) {
  Callback call;
  {
    std::lock_guard lock(callback_mutex_);
    auto it = callbacks_.find(address);
    if (it == callbacks_.end()) {
      return false;
    }
    call = it->second;
  }
  call.proc(c, call.arg0, call.arg1);
  return true;
}
template <typename T>
T InterpreterBackend::Reserve(Context* c, uint32_t addr) {
  auto& g = generations_[(addr >> 7) & (generations_.size() - 1)];
  T raw;
  uint32_t ticket;
  do {
    ticket = g.load(std::memory_order_acquire);
    raw = __atomic_load_n(c->TranslateVirtual<T*>(addr), __ATOMIC_ACQUIRE);
  } while ((ticket & 1) || g.load(std::memory_order_acquire) != ticket);
  state_for(c).reservation = {raw, addr, ticket, sizeof(T)};
  return xe::byte_swap(raw);
}
template <typename T>
bool InterpreterBackend::ConditionalStore(Context* c, uint32_t addr, T value) {
  auto state = state_for(c).reservation;
  state_for(c).reservation.size = 0;
  if (state.size != sizeof(T) || state.address != addr) {
    return false;
  }
  auto& g = generations_[(addr >> 7) & (generations_.size() - 1)];
  auto ticket = state.version;
  if (!g.compare_exchange_strong(ticket, ticket + 1,
                                 std::memory_order_acq_rel)) {
    return false;
  }
  T expected = T(state.raw);
  bool ok = __atomic_compare_exchange_n(c->TranslateVirtual<T*>(addr),
                                        &expected, xe::byte_swap(value), false,
                                        __ATOMIC_SEQ_CST, __ATOMIC_RELAXED);
  g.store(ticket + 2, std::memory_order_release);
  return ok;
}
uint32_t InterpreterBackend::ReservedLoad32(Context* c, uint32_t addr) {
  return Reserve<uint32_t>(c, addr);
}
uint64_t InterpreterBackend::ReservedLoad64(Context* c, uint32_t addr) {
  return Reserve<uint64_t>(c, addr);
}
bool InterpreterBackend::ReservedStore32(Context* c, uint32_t addr,
                                         uint32_t x) {
  return ConditionalStore(c, addr, x);
}
bool InterpreterBackend::ReservedStore64(Context* c, uint32_t addr,
                                         uint64_t x) {
  return ConditionalStore(c, addr, x);
}

bool InterpreterBackend::ExecuteAny(Context* c, uint32_t pc, uint32_t ra) {
  auto* r = c->r;
  auto* f = c->f;
  uint32_t w = 0;
  Op op = Op::kInvalid;
#if defined(__clang__) && __has_attribute(musttail)
  DispatchCache* cache = nullptr;
  if (cvars::interp_fast) {
    auto& local = state_for(c).cache;
    if (!local) {
      local = std::make_unique<DispatchCache>(c);
    }
    cache = local.get();
  }
#endif
  auto fail = [&](const char* reason) {
    XELOGE("interp: {} at {:08X} word {:08X} lr {:08X} ctr {:08X} r1 {:08X}",
           reason, pc, w, uint32_t(c->lr), uint32_t(c->ctr), uint32_t(r[1]));
    return false;
  };
  // Consume the request before yielding, like the A64 safepoint. The
  // scheduler re-arms it when IRQL or a lock defers the context switch.
  auto safepoint = [&]() {
    if (__atomic_load_n(&c->preempt_requested, __ATOMIC_RELAXED)) {
      __atomic_store_n(&c->preempt_requested, 0, __ATOMIC_RELAXED);
      if (auto yield = preempt_yield_handler) {
        c->last_safepoint_pc = pc;
        yield(c);
      }
    }
  };
  for (;;) {
    if (pc == ra) {
      return true;
    }
    if ((pc - kCallbackBase) < kCallbackSize && InvokeCallback(c, pc)) {
      pc = uint32_t(c->lr);
      continue;
    }
    if (pc < 0x10000 || (pc & 3)) {
      return fail("invalid PC");
    }
    safepoint();
    bool translated = false;
    if (streams_ && (pc >> 29) == 4) {
      pc = streams_->Run(c, pc, ra);
      if (!(pc & 1)) {
        continue;
      }
      // Run the instruction it stopped at here.
      pc &= ~1u;
      translated = true;
    }
#if defined(__clang__) && __has_attribute(musttail)
    if (cache && !translated && pc < 0xe0000000) {
      uint32_t first = instruction(c, pc);
      pc =
          dispatch(cache, pc, first)(c, cache, pc, first, ra, cache->mapping());
      if (pc == ra) {
        return true;
      }
      if ((pc - kCallbackBase) < kCallbackSize && InvokeCallback(c, pc)) {
        pc = uint32_t(c->lr);
        continue;
      }
      if (pc < 0x10000 || (pc & 3)) {
        return fail("invalid PC");
      }
      safepoint();
    }
#endif
    w = load<uint32_t>(c, pc);
    op = ppc::LookupOpcode(w);
#if XE_PLATFORM_APPLE && defined(__clang__) && __has_attribute(musttail)
    // Count instructions actually executed by the generic interpreter,
    // including guarded exits that bypass the slow dispatch target.
    if (cache) {
      if (auto* sample = activity::Recording()) {
        ++sample->slow[activity_group(op)];
      }
    }
#endif
    const unsigned d = (w >> 21) & 31, a = (w >> 16) & 31, b = (w >> 11) & 31,
                   z = (w >> 6) & 31;
    const uint64_t imm = int16_t(w);
    const uint32_t disp = uint16_t(w);
    const uint64_t base = a ? r[a] : 0;
    const uint32_t ea = uint32_t(base + imm);
    const uint32_t ex = uint32_t(base + r[b]);
    const uint64_t x = r[a], y = r[b], s = r[d];
    uint64_t result;
    switch (op) {
      case Op::addi:
        r[d] = base + imm;
        break;
      case Op::addis:
        r[d] = base + (imm << 16);
        break;
      case Op::ori:
        r[a] = s | disp;
        break;
      case Op::oris:
        r[a] = s | (disp << 16);
        break;
      case Op::xori:
        r[a] = s ^ disp;
        break;
      case Op::xoris:
        r[a] = s ^ (disp << 16);
        break;
      case Op::andix:
        r[a] = s & disp;
        compare(c, 0, int32_t(r[a]), int32_t(0));
        break;
      case Op::andisx:
        r[a] = s & (disp << 16);
        compare(c, 0, int32_t(r[a]), int32_t(0));
        break;
      case Op::mulli:
        r[d] = x * imm;
        break;
      case Op::addic:
      case Op::addicx:
      case Op::subficx: {
        uint64_t lhs = op == Op::subficx ? ~x : x;
        uint64_t sum = lhs + imm + (op == Op::subficx);
        c->xer_ca =
            (uint64_t(uint32_t(lhs)) + uint32_t(imm) + (op == Op::subficx)) >>
            32;
        r[d] = sum;
        if (op == Op::addicx) {
          compare(c, 0, int32_t(sum), int32_t(0));
        }
        break;
      }
      case Op::addx:
        result = x + y;
        goto arithmetic;
      case Op::subfx:
        result = y - x;
        goto arithmetic;
      case Op::negx:
        result = 0 - x;
        goto arithmetic;
      case Op::addcx:
      case Op::addex:
      case Op::addmex:
      case Op::addzex:
      case Op::subfcx:
      case Op::subfex:
      case Op::subfmex:
      case Op::subfzex: {
        bool sub = op == Op::subfcx || op == Op::subfex || op == Op::subfmex ||
                   op == Op::subfzex;
        uint64_t left = sub ? ~x : x;
        uint64_t right = op == Op::addmex || op == Op::subfmex
                             ? ~0ull
                             : (op == Op::addzex || op == Op::subfzex ? 0 : y);
        uint64_t carry = op == Op::subfcx ? 1 : op == Op::addcx ? 0 : c->xer_ca;
        __uint128_t sum = __uint128_t(left) + right + carry;
        c->xer_ca = (uint64_t(uint32_t(left)) + uint32_t(right) + carry) >> 32;
        result = uint64_t(sum);
        goto arithmetic;
      }
      case Op::mulldx:
        result = x * y;
        goto arithmetic;
      case Op::mullwx:
        result = int64_t(int32_t(x)) * int64_t(int32_t(y));
        goto arithmetic;
      case Op::mulhdx:
        result = uint64_t((__int128(int64_t(x)) * int64_t(y)) >> 64);
        goto set_d;
      case Op::mulhdux:
        result = uint64_t((__uint128_t(x) * y) >> 64);
        goto set_d;
      case Op::mulhwx:
        result = (int64_t(int32_t(x)) * int32_t(y)) >> 32;
        goto set_d;
      case Op::mulhwux:
        result = (uint64_t(uint32_t(x)) * uint32_t(y)) >> 32;
        goto set_d;
      case Op::divwux:
        result = uint32_t(y) ? uint32_t(x) / uint32_t(y) : 0;
        goto arithmetic;
      case Op::divdux:
        result = y ? x / y : 0;
        goto arithmetic;
      case Op::divwx:
        result = uint32_t(y) ? uint32_t(int64_t(int32_t(x)) / int32_t(y)) : 0;
        goto arithmetic;
      case Op::divdx:
        result = (!y || (x == (1ull << 63) && y == ~0ull))
                     ? 0
                     : int64_t(x) / int64_t(y);
        goto arithmetic;
      arithmetic:
        if (w & 1024) {
          bool ov;
          switch (op) {
            case Op::divwx:
              ov =
                  !uint32_t(y) || (int32_t(x) == INT32_MIN && int32_t(y) == -1);
              break;
            case Op::divdx:
              ov = !y || (int64_t(x) == INT64_MIN && int64_t(y) == -1);
              break;
            case Op::divwux:
              ov = !uint32_t(y);
              break;
            case Op::divdux:
              ov = !y;
              break;
            case Op::negx:
              ov = int32_t(x) == INT32_MIN;
              break;
            case Op::mullwx:
              ov = int64_t(result) != int32_t(result);
              break;
            case Op::mulldx:
              ov = __int128(int64_t(x)) * int64_t(y) != int64_t(result);
              break;
            default: {
              auto l =
                  (op == Op::subfx || op == Op::subfcx || op == Op::subfex ||
                   op == Op::subfmex || op == Op::subfzex)
                      ? ~x
                      : x;
              auto rhs = op == Op::addmex || op == Op::subfmex   ? ~0ull
                         : op == Op::addzex || op == Op::subfzex ? 0
                                                                 : y;
              ov = int32_t((l ^ result) & (rhs ^ result)) < 0;
            }
          }
          c->xer_ov = ov;
          c->xer_so |= ov;
        }
      set_d:
        r[d] = result;
        if (w & 1) {
          compare(c, 0, int32_t(result), int32_t(0));
        }
        break;
      case Op::orx:
        if (is_delay_hint(w)) {
          delay_hint(c, pc);
          break;
        }
        result = s | y;
        goto set_a;
      case Op::xorx:
        result = s ^ y;
        goto set_a;
      case Op::norx:
        result = ~(s | y);
        goto set_a;
      case Op::andx:
        result = s & y;
        goto set_a;
      case Op::andcx:
        result = s & ~y;
        goto set_a;
      case Op::orcx:
        result = s | ~y;
        goto set_a;
      case Op::eqvx:
        result = ~(s ^ y);
        goto set_a;
      case Op::nandx:
        result = ~(s & y);
        goto set_a;
      case Op::extsbx:
        result = int8_t(s);
        goto set_a;
      case Op::extshx:
        result = int16_t(s);
        goto set_a;
      case Op::extswx:
        result = int32_t(s);
        goto set_a;
      case Op::cntlzwx:
        result = std::countl_zero(uint32_t(s));
        goto set_a;
      case Op::cntlzdx:
        result = std::countl_zero(s);
        goto set_a;
      case Op::slwx:
        result = y & 32 ? 0 : uint32_t(s) << (y & 31);
        goto set_a;
      case Op::srwx:
        result = y & 32 ? 0 : uint32_t(s) >> (y & 31);
        goto set_a;
      case Op::sldx:
        result = y & 64 ? 0 : s << (y & 63);
        goto set_a;
      case Op::srdx:
        result = y & 64 ? 0 : s >> (y & 63);
        goto set_a;
      case Op::srawx:
      case Op::srawix:
      case Op::sradx:
      case Op::sradix: {
        bool word = op == Op::srawx || op == Op::srawix;
        unsigned shift = op == Op::srawix   ? b
                         : op == Op::sradix ? b | ((w & 2) << 4)
                         : word             ? y & 63
                                            : y & 127;
        int64_t value = word ? int32_t(s) : int64_t(s);
        result = value >> std::min(shift, 63u);
        c->xer_ca = value < 0 &&
                    (shift >= 64 || (uint64_t(value) & ((1ull << shift) - 1)));
        goto set_a;
      }
      case Op::rlwimix:
      case Op::rlwnmx:
      case Op::rlwinmx: {
        // A wrapping mask includes the high half of the repeated word.
        uint64_t mask = mask64(z + 32, ((w >> 1) & 31) + 32);
        uint64_t value =
            std::rotl(uint32_t(s), int(op == Op::rlwnmx ? y & 31 : b));
        value |= value << 32;
        result = (value & mask) | (op == Op::rlwimix ? x & ~mask : 0);
        goto set_a;
      }
      case Op::rldiclx:
      case Op::rldicrx:
      case Op::rldicx:
      case Op::rldimix:
      case Op::rldclx:
      case Op::rldcrx: {
        unsigned sh = (op == Op::rldclx || op == Op::rldcrx)
                          ? y & 63
                          : b | ((w & 2) << 4);
        unsigned m = z | (w & 32);
        uint64_t mask = (op == Op::rldiclx || op == Op::rldclx) ? ~0ull >> m
                        : (op == Op::rldicrx || op == Op::rldcrx)
                            ? ~0ull << (63 - m)
                            : mask64(m, 63 - sh);
        result = (std::rotl(s, int(sh)) & mask) |
                 (op == Op::rldimix ? x & ~mask : 0);
        goto set_a;
      }
      set_a:
        r[a] = result;
        if (w & 1) {
          compare(c, 0, int32_t(result), int32_t(0));
        }
        break;
      case Op::cmp:
      case Op::cmpi: {
        auto rhs = op == Op::cmpi ? imm : y;
        if (d & 1) {
          compare(c, d & 28, int64_t(x), int64_t(rhs));
        } else {
          compare(c, d & 28, int32_t(x), int32_t(rhs));
        }
        break;
      }
      case Op::cmpl:
      case Op::cmpli: {
        auto rhs = op == Op::cmpli ? disp : y;
        if (d & 1) {
          compare(c, d & 28, x, rhs);
        } else {
          compare(c, d & 28, uint32_t(x), uint32_t(rhs));
        }
        break;
      }
      case Op::crand:
        cr(c)[d] = cr(c)[a] & cr(c)[b];
        break;
      case Op::crandc:
        cr(c)[d] = cr(c)[a] & !cr(c)[b];
        break;
      case Op::cror:
        cr(c)[d] = cr(c)[a] | cr(c)[b];
        break;
      case Op::crorc:
        cr(c)[d] = cr(c)[a] | !cr(c)[b];
        break;
      case Op::crxor:
        cr(c)[d] = cr(c)[a] ^ cr(c)[b];
        break;
      case Op::creqv:
        cr(c)[d] = cr(c)[a] == cr(c)[b];
        break;
      case Op::crnor:
        cr(c)[d] = !(cr(c)[a] | cr(c)[b]);
        break;
      case Op::crnand:
        cr(c)[d] = !(cr(c)[a] & cr(c)[b]);
        break;
      case Op::mcrf:
        std::memmove(cr(c) + (d & 28), cr(c) + (a & 28), 4);
        break;
      case Op::mcrxr: {
        auto* field = cr(c) + (d & 28);
        field[0] = c->xer_so;
        field[1] = c->xer_ov;
        field[2] = c->xer_ca;
        field[3] = 0;
        c->xer_so = c->xer_ov = c->xer_ca = 0;
        break;
      }
      case Op::mfcr: {
        // mfocrf places only the selected field in its original position.
        uint32_t fields = (w >> 12) & 255;
        if (!(w & (1u << 20))) {
          r[d] = c->cr();
        } else if (std::has_single_bit(fields)) {
          r[d] = c->cr() & (15u << (4 * std::countr_zero(fields)));
        } else {
          r[d] = 0;
        }
        break;
      }
      case Op::mtcrf: {
        uint32_t mask = 0;
        for (unsigned j = 0; j < 8; j++) {
          if (w & (1u << (12 + j))) {
            mask |= 15u << (j * 4);
          }
        }
        c->set_cr((c->cr() & ~mask) | (s & mask));
        break;
      }
      case Op::mfmsr:
        r[d] = c->msr;
        break;
      case Op::mtmsr:
        c->msr = s;
        break;
      case Op::mtmsrd:
        c->msr = (c->msr & ~0x8000ull) | (s & 0x8000);
        break;
      case Op::mfspr:
      case Op::mftb:
        switch (a | (b << 5)) {
          case 1:
            r[d] = c->xer();
            break;
          case 8:
            r[d] = c->lr;
            break;
          case 9:
            r[d] = c->ctr;
            break;
          case 256:
            r[d] = c->vrsave;
            break;
          case 268:
            r[d] = Clock::QueryGuestTickCount();
            break;
          case 269:
            r[d] = Clock::QueryGuestTickCount() >> 32;
            break;
          case 287:
            r[d] = cvars::pvr;
            break;
          default:
            return fail("unknown SPR read");
        }
        break;
      case Op::mtspr:
        switch (a | (b << 5)) {
          case 1:
            c->set_xer(s);
            break;
          case 8:
            c->lr = s;
            break;
          case 9:
            c->ctr = s;
            break;
          case 256:
            c->vrsave = s;
            break;
          default:
            return fail("unknown SPR write");
        }
        break;
      case Op::bx: {
        if (w & 1) {
          c->lr = pc + 4;
        }
        pc = ((w & 2) ? 0 : pc) + uint32_t(int32_t(w << 6) >> 6 & ~3);
        continue;
      }
      case Op::bcx:
      case Op::bclrx:
      case Op::bcctrx: {
        uint32_t target =
            op == Op::bcx ? ((w & 2) ? 0 : pc) + uint32_t(int16_t(w) & ~3)
                          : uint32_t(op == Op::bclrx ? c->lr : c->ctr) & ~3u;
        bool ctr_ok = (d & 4) || branch_on_count(c, d);
        bool cr_ok = (d & 16) || (bool(cr(c)[a]) == bool(d & 8));
        if (w & 1) {
          c->lr = pc + 4;
        }
        if (ctr_ok && cr_ok) {
          pc = target;
          continue;
        }
        break;
      }
      case Op::sc: {
        c->last_safepoint_pc = pc;
        if (((w >> 5) & 127) == 2) {
          const auto epoch = InterpreterImports::Epoch();
          auto* fn = processor_->ResolveFunction(pc);
          if (!fn || !fn->is_guest()) {
            return fail("unresolved import");
          }
          auto* guest = static_cast<GuestFunction*>(fn);
          if (auto handler = guest->extern_handler()) {
#if defined(__clang__) && __has_attribute(musttail)
            if (cache) {
              cache->imports.Remember(pc, epoch, handler);
            }
#endif
            handler(c, c->kernel_state);
          } else if (guest->behavior() == Function::Behavior::kExtern) {
            // Match the native backend for an unimplemented import. The
            // logging stub does not write a guest return value.
            XELOGE("undefined extern call to {:08X} {}", guest->address(),
                   guest->name());
          } else {
            return fail("missing import handler");
          }
        } else {
          c->scratch = pc + 4;
          auto hook = processor_->syscall_hook();
          if (!hook || !hook(c)) {
            return fail("syscall");
          }
        }
        break;
      }
      case Op::lwz:
      case Op::lwzu:
        r[d] = load<uint32_t>(c, ea);
        if (op == Op::lwzu) {
          r[a] = base + imm;
        }
        break;
      case Op::lbz:
      case Op::lbzu:
        r[d] = load<uint8_t>(c, ea);
        if (op == Op::lbzu) {
          r[a] = base + imm;
        }
        break;
      case Op::lhz:
      case Op::lhzu:
        r[d] = load<uint16_t>(c, ea);
        if (op == Op::lhzu) {
          r[a] = base + imm;
        }
        break;
      case Op::lha:
      case Op::lhau:
        r[d] = int16_t(load<uint16_t>(c, ea));
        if (op == Op::lhau) {
          r[a] = base + imm;
        }
        break;
      case Op::ld:
      case Op::ldu:
        r[d] = load<uint64_t>(c, base + (imm & ~3ull));
        if (op == Op::ldu) {
          r[a] = base + (imm & ~3ull);
        }
        break;
      case Op::lwa:
        r[d] = int32_t(load<uint32_t>(c, base + (imm & ~3ull)));
        break;
      case Op::lwzx:
      case Op::lwzux:
        r[d] = load<uint32_t>(c, ex);
        if (op == Op::lwzux) {
          r[a] = base + y;
        }
        break;
      case Op::lwax:
      case Op::lwaux:
        r[d] = int32_t(load<uint32_t>(c, ex));
        if (op == Op::lwaux) {
          r[a] = base + y;
        }
        break;
      case Op::lbzx:
      case Op::lbzux:
        r[d] = load<uint8_t>(c, ex);
        if (op == Op::lbzux) {
          r[a] = base + y;
        }
        break;
      case Op::lhzx:
      case Op::lhzux:
        r[d] = load<uint16_t>(c, ex);
        if (op == Op::lhzux) {
          r[a] = base + y;
        }
        break;
      case Op::lhax:
      case Op::lhaux:
        r[d] = int16_t(load<uint16_t>(c, ex));
        if (op == Op::lhaux) {
          r[a] = base + y;
        }
        break;
      case Op::ldx:
      case Op::ldux:
        r[d] = load<uint64_t>(c, ex);
        if (op == Op::ldux) {
          r[a] = base + y;
        }
        break;
      case Op::lwbrx:
        r[d] = xe::byte_swap(load<uint32_t>(c, ex));
        break;
      case Op::ldbrx:
        r[d] = xe::byte_swap(load<uint64_t>(c, ex));
        break;
      case Op::lhbrx:
        r[d] = xe::byte_swap(load<uint16_t>(c, ex));
        break;
      case Op::stw:
      case Op::stwu:
        store(c, ea, uint32_t(s));
        if (op == Op::stwu) {
          r[a] = base + imm;
        }
        break;
      case Op::stb:
      case Op::stbu:
        store(c, ea, uint8_t(s));
        if (op == Op::stbu) {
          r[a] = base + imm;
        }
        break;
      case Op::sth:
      case Op::sthu:
        store(c, ea, uint16_t(s));
        if (op == Op::sthu) {
          r[a] = base + imm;
        }
        break;
      case Op::std:
      case Op::stdu:
        store(c, base + (imm & ~3ull), s);
        if (op == Op::stdu) {
          r[a] = base + (imm & ~3ull);
        }
        break;
      case Op::stwx:
      case Op::stwux:
        store(c, ex, uint32_t(s));
        if (op == Op::stwux) {
          r[a] = base + y;
        }
        break;
      case Op::stbx:
      case Op::stbux:
        store(c, ex, uint8_t(s));
        if (op == Op::stbux) {
          r[a] = base + y;
        }
        break;
      case Op::sthx:
      case Op::sthux:
        store(c, ex, uint16_t(s));
        if (op == Op::sthux) {
          r[a] = base + y;
        }
        break;
      case Op::stdx:
      case Op::stdux:
        store(c, ex, s);
        if (op == Op::stdux) {
          r[a] = base + y;
        }
        break;
      case Op::stwbrx:
        store(c, ex, xe::byte_swap(uint32_t(s)));
        break;
      case Op::sthbrx:
        store(c, ex, xe::byte_swap(uint16_t(s)));
        break;
      case Op::stdbrx:
        store(c, ex, xe::byte_swap(s));
        break;
      case Op::lmw:
        for (unsigned n = d; n < 32; n++) {
          r[n] = load<uint32_t>(c, ea + 4 * (n - d));
        }
        break;
      case Op::stmw:
        for (unsigned n = d; n < 32; n++) {
          store(c, ea + 4 * (n - d), uint32_t(r[n]));
        }
        break;
      case Op::lswi:
      case Op::lswx:
      case Op::stswi:
      case Op::stswx: {
        const bool indexed = op == Op::lswx || op == Op::stswx;
        const bool is_load = op == Op::lswi || op == Op::lswx;
        const uint32_t start = indexed ? ex : uint32_t(base);
        // Like InstrEmit_lswx, a count of 0 still loads one byte.
        const uint32_t count =
            indexed ? std::max<uint32_t>(c->xer_count, is_load) : (b ? b : 32);
        for (uint32_t i = 0; i < count; i++) {
          uint64_t& word = r[(d + i / 4) & 31];
          const uint32_t shift = 24 - i % 4 * 8;
          if (is_load) {
            word = (i % 4 ? word : 0) | uint64_t(load<uint8_t>(c, start + i))
                                            << shift;
          } else {
            store(c, start + i, uint8_t(word >> shift));
          }
        }
        break;
      }
      case Op::lwarx:
        r[d] = ReservedLoad32(c, ex);
        break;
      case Op::ldarx:
        r[d] = ReservedLoad64(c, ex);
        break;
      case Op::stwcx:
      case Op::stdcx: {
        bool ok = op == Op::stwcx ? ReservedStore32(c, ex, s)
                                  : ReservedStore64(c, ex, s);
        c->cr0.value = (unsigned(ok) << 16) | (unsigned(c->xer_so) << 24);
        break;
      }
      case Op::lfd:
      case Op::lfdu:
        f[d] = std::bit_cast<double>(load<uint64_t>(c, ea));
        if (op == Op::lfdu) {
          r[a] = base + imm;
        }
        break;
      case Op::lfs:
      case Op::lfsu:
        f[d] = std::bit_cast<float>(load<uint32_t>(c, ea));
        if (op == Op::lfsu) {
          r[a] = base + imm;
        }
        break;
      case Op::lfdx:
      case Op::lfdux:
        f[d] = std::bit_cast<double>(load<uint64_t>(c, ex));
        if (op == Op::lfdux) {
          r[a] = base + y;
        }
        break;
      case Op::lfsx:
      case Op::lfsux:
        f[d] = std::bit_cast<float>(load<uint32_t>(c, ex));
        if (op == Op::lfsux) {
          r[a] = base + y;
        }
        break;
      case Op::stfd:
      case Op::stfdu:
        store(c, ea, std::bit_cast<uint64_t>(f[d]));
        if (op == Op::stfdu) {
          r[a] = base + imm;
        }
        break;
      case Op::stfs:
      case Op::stfsu:
        store(c, ea, std::bit_cast<uint32_t>(float(f[d])));
        if (op == Op::stfsu) {
          r[a] = base + imm;
        }
        break;
      case Op::stfdx:
      case Op::stfdux:
        store(c, ex, std::bit_cast<uint64_t>(f[d]));
        if (op == Op::stfdux) {
          r[a] = base + y;
        }
        break;
      case Op::stfsx:
      case Op::stfsux:
        store(c, ex, std::bit_cast<uint32_t>(float(f[d])));
        if (op == Op::stfsux) {
          r[a] = base + y;
        }
        break;
      case Op::stfiwx:
        store(c, ex, uint32_t(std::bit_cast<uint64_t>(f[d])));
        break;
      case Op::dcbz:
      case Op::dcbz128:
        std::memset(c->TranslateVirtual(ex & ~127u), 0, 128);
        break;
      case Op::dcbf:
      case Op::dcbi:
      case Op::dcbst:
      case Op::dcbt:
      case Op::dcbtst:
      case Op::icbi:
        break;
      case Op::isync:
      case Op::sync:
      case Op::eieio:
        std::atomic_thread_fence(std::memory_order_seq_cst);
        break;
      case Op::td:
      case Op::tdi:
      case Op::tw:
      case Op::twi:
        if (!cvars::ignore_trap_instructions) {
          return fail("trap checks unavailable");
        }
        break;
      default:
        if (!execute_math(c, op, w, ex)) {
          return fail("unsupported instruction");
        }
        break;
    }
    pc += 4;
  }
}

bool InterpretPlain(Context* c, uint32_t pc, uint32_t w) {
  auto* r = c->r;
  const Op op = ppc::LookupOpcode(w);
  const unsigned d = (w >> 21) & 31, a = (w >> 16) & 31, b = (w >> 11) & 31;
  const uint64_t base = a ? r[a] : 0;
  const uint32_t ea = uint32_t(base + int16_t(w));
  const uint32_t ex = uint32_t(base + r[b]);
  switch (op) {
    // The accesses that InterpreterStreams takes for a device's.
    case Op::lwz:
      r[d] = load<uint32_t>(c, ea);
      return true;
    case Op::lwzx:
      r[d] = load<uint32_t>(c, ex);
      return true;
    case Op::lwbrx:
      r[d] = xe::byte_swap(load<uint32_t>(c, ex));
      return true;
    case Op::stw:
      store(c, ea, uint32_t(r[d]));
      return true;
    case Op::stwx:
      store(c, ex, uint32_t(r[d]));
      return true;
    case Op::stwbrx:
      store(c, ex, xe::byte_swap(uint32_t(r[d])));
      return true;
    default:
      return execute_math(c, op, w, ex);
  }
}

void RunDelays(Context* c, uint32_t pc, uint32_t last) {
  delay_hint(c, pc);
  state_for(c).last_delay_pc = last;
}

bool CallImport(Context* c, uint32_t pc) {
#if defined(__clang__) && __has_attribute(musttail)
  const auto* cache = state_for(c).cache.get();
  const auto handler = cache ? cache->imports.Lookup(pc) : nullptr;
  if (!handler) {
    return false;
  }
  c->last_safepoint_pc = pc;
  handler(c, c->kernel_state);
  return true;
#else
  return false;
#endif
}

uint64_t LoadReserved(Context* c, uint32_t address, bool wide) {
  Backend* backend = c->processor->backend();
  return wide ? backend->ReservedLoad64(c, address)
              : backend->ReservedLoad32(c, address);
}
bool StoreConditional(Context* c, uint32_t address, uint64_t value, bool wide) {
  Backend* backend = c->processor->backend();
  return wide ? backend->ReservedStore64(c, address, value)
              : backend->ReservedStore32(c, address, uint32_t(value));
}
}  // namespace xe::cpu::backend
#endif
