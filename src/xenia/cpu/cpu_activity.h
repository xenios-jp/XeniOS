/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */
#ifndef XENIA_CPU_CPU_ACTIVITY_H_
#define XENIA_CPU_CPU_ACTIVITY_H_

#include "xenia/base/platform.h"

#if XE_PLATFORM_APPLE
#include <time.h>
#include <atomic>
#include <cstdint>
#include <mutex>

namespace xe::cpu::activity {

// Cumulative counts for one diagnostics session. A compile that finishes
// after the first swap is counted there, regardless of what triggered it.
struct Compiles {
  std::atomic<uint64_t> functions{0}, ns{0}, precompiled{0};
  void Reset() {
    functions = 0;
    ns = 0;
    precompiled = 0;
  }
};
struct Jit {
  Compiles before, after;
  std::atomic<uint64_t> used{0}, capacity{0}, first_swap_used{0};
  std::atomic<uint64_t> sweeps{0}, invalidated{0}, retries{0};
};
inline Jit jit;
inline std::atomic<uint64_t> session{0};
inline std::atomic<bool> startup{false};
inline thread_local bool precompiling = false;
struct PrecompileScope {
  bool previous = precompiling;
  PrecompileScope() { precompiling = true; }
  ~PrecompileScope() { precompiling = previous; }
};

inline uint64_t Now() { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
inline uint64_t BeginCompile() {
  return session.load(std::memory_order_relaxed) ? Now() : 0;
}
inline void EndCompile(uint64_t begin) {
  if (!begin) {
    return;
  }
  const uint64_t elapsed = Now() - begin;
  auto& c = startup.load(std::memory_order_relaxed) ? jit.before : jit.after;
  c.functions.fetch_add(1, std::memory_order_relaxed);
  c.ns.fetch_add(elapsed, std::memory_order_relaxed);
  if (precompiling) {
    c.precompiled.fetch_add(1, std::memory_order_relaxed);
  }
}

// Only the submitting guest on the selected worker updates this sample.
// The scheduler can resume unrelated fibers between two swaps.
struct Sample {
  uint64_t cpu_ns = 0, wall_ns = 0, ready_ns = 0, blocked_ns = 0;
  uint64_t resumes = 0, wakes = 0;
  uint64_t refills = 0, replacements = 0;
  uint64_t traces = 0, trace_installs = 0, trace_reuses = 0;
  uint64_t loops = 0, loop_installs = 0;
  // PPCOpcodeGroup order. The final bucket covers unrecognized words.
  uint64_t decode[7] = {}, slow[7] = {};
  uint64_t specialized = 0, trace_decode = 0, trace_exit = 0, trace_copy = 0;
  uint64_t kernel_calls = 0, timed_calls = 0, kernel_ns = 0;
  uint64_t ticks = 0, running[6] = {};
};
struct Totals : Sample {
  uint64_t requests = 0, completed = 0, limited = 0, swaps = 0;
};
struct Local {
  uint64_t token = 0, start = 0, resumed = 0, blocked = 0;
  unsigned intervals = 0;
  bool in_service = false;
  const void* thread = nullptr;
  Sample sample;
};
inline thread_local Local local;
inline std::mutex lock;
inline Totals totals;
inline uint64_t sequence = 0;
// Low byte: idle, requested, or owner worker index + 2. Generations keep a
// previous title or a migrated fiber from publishing into a later request.
inline std::atomic<uint64_t> gate{0};
inline std::atomic<const void*> target{nullptr};
inline std::atomic<unsigned> reads{0};
inline std::atomic<uint64_t> ready_at{0};
// Stop after a single switch-heavy interval. Keep a separate hard cap
// so a title with many short waits can still complete its first interval.
constexpr unsigned kReadsPerInterval = 64;
constexpr unsigned kMaxReads = 1536;
constexpr unsigned kIntervals = 3;
inline void CancelLocked() {
  gate.store(0, std::memory_order_relaxed);
  target.store(nullptr, std::memory_order_relaxed);
}
inline void Begin() {
  std::lock_guard<std::mutex> guard(lock);
  CancelLocked();
  totals = {};
  jit.before.Reset();
  jit.after.Reset();
  jit.used = 0;
  jit.capacity = 0;
  jit.first_swap_used = 0;
  jit.sweeps = 0;
  jit.invalidated = 0;
  jit.retries = 0;
  startup = true;
  session.store(++sequence, std::memory_order_release);
}
inline void Stop() {
  std::lock_guard<std::mutex> guard(lock);
  session = 0;
  startup = false;
  CancelLocked();
}
inline void Request() {
  std::lock_guard<std::mutex> guard(lock);
  if (!session.load(std::memory_order_relaxed)) {
    return;
  }
  CancelLocked();
  ++totals.requests;
  reads.store(0, std::memory_order_relaxed);
  gate.store((++sequence << 8) | 1, std::memory_order_release);
}
inline Totals Snapshot() {
  std::lock_guard<std::mutex> guard(lock);
  return totals;
}
// The scheduler watchdog already holds its queue lock and checks each
// virtual CPU. Never delay it waiting for a diagnostics checkpoint.
inline Sample occupancy;
inline uint64_t occupancy_token = 0;
inline void ObserveWorkers(uint64_t token, unsigned mask) {
  std::unique_lock<std::mutex> guard(lock, std::try_to_lock);
  if (!guard || (token & 255) < 2 ||
      gate.load(std::memory_order_relaxed) != token) {
    return;
  }
  if (occupancy_token != token) {
    occupancy_token = token;
    occupancy = {};
  }
  ++occupancy.ticks;
  for (unsigned i = 0; i < 6; ++i) {
    occupancy.running[i] += (mask >> i) & 1u;
  }
}
inline void Finish(uint64_t token, const Sample* s = nullptr,
                   bool limit = false) {
  std::lock_guard<std::mutex> guard(lock);
  if (gate.load(std::memory_order_relaxed) != token) {
    return;
  }
  CancelLocked();
  if (limit) {
    ++totals.limited;
  }
  if (!s) {
    return;
  }
  ++totals.completed;
  totals.swaps += local.intervals;
  totals.cpu_ns += s->cpu_ns;
  totals.wall_ns += s->wall_ns;
  totals.ready_ns += s->ready_ns;
  totals.blocked_ns += s->blocked_ns;
  totals.resumes += s->resumes;
  totals.wakes += s->wakes;
  totals.refills += s->refills;
  totals.replacements += s->replacements;
  totals.traces += s->traces;
  totals.trace_installs += s->trace_installs;
  totals.trace_reuses += s->trace_reuses;
  totals.loops += s->loops;
  totals.loop_installs += s->loop_installs;
  if (occupancy_token == token) {
    totals.ticks += occupancy.ticks;
    for (unsigned i = 0; i < 6; ++i) {
      totals.running[i] += occupancy.running[i];
    }
  }
  for (unsigned i = 0; i < 7; ++i) {
    totals.decode[i] += s->decode[i];
    totals.slow[i] += s->slow[i];
  }
  totals.specialized += s->specialized;
  totals.trace_decode += s->trace_decode;
  totals.trace_exit += s->trace_exit;
  totals.trace_copy += s->trace_copy;
  totals.kernel_calls += s->kernel_calls;
  totals.timed_calls += s->timed_calls;
  totals.kernel_ns += s->kernel_ns;
}
inline bool Budget(uint64_t token, unsigned count) {
  if (reads.fetch_add(count, std::memory_order_relaxed) + count <= kMaxReads) {
    return true;
  }
  Finish(token, nullptr, true);
  return false;
}
inline uint64_t CPU() { return clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID); }
inline void Swap(int worker, const void* thread, uint64_t token) {
  if (worker < 0 || worker >= 254 || !thread) {
    return Finish(token);
  }
  if ((token & 255) == 1) {
    std::lock_guard<std::mutex> guard(lock);
    if (gate.load(std::memory_order_relaxed) != token) {
      return;
    }
    local = {};
    ready_at.store(0, std::memory_order_relaxed);
    local.thread = thread;
    local.token = token + 1 + worker;
    reads = 2;
    local.start = Now();
    local.resumed = CPU();
    target.store(thread, std::memory_order_relaxed);
    gate.store(local.token, std::memory_order_release);
    return;
  }
  if (token != local.token || thread != local.thread ||
      (token & 255) != uint64_t(worker + 2) || !local.resumed) {
    return Finish(token);
  }
  if (!Budget(token, 2)) {
    return;
  }
  const uint64_t cpu = CPU(), now = Now();
  if (cpu < local.resumed || now <= local.start ||
      now - local.start >= 2000000000) {
    return Finish(token);
  }
  local.sample.cpu_ns += cpu - local.resumed;
  local.resumed = cpu;
  local.sample.wall_ns = now - local.start;
  if (local.sample.cpu_ns > local.sample.wall_ns + 100000) {
    return Finish(token);
  }
  ++local.intervals;
  if (local.intervals == kIntervals ||
      reads.load(std::memory_order_relaxed) >
          kReadsPerInterval * local.intervals) {
    Finish(token, &local.sample);
  }
}
inline void FirstSwap() {
  if (startup.load(std::memory_order_relaxed) && startup.exchange(false)) {
    jit.first_swap_used.store(jit.used.load(std::memory_order_relaxed),
                              std::memory_order_relaxed);
  }
}
inline void Block(const void* self) {
  if (target.load(std::memory_order_relaxed) != self) {
    return;
  }
  const uint64_t id = gate.load(std::memory_order_relaxed);
  if (id && id == local.token && Budget(id, 1)) {
    local.blocked = Now();
  }
}
inline uint64_t Ready(const void* self) {
  if (target.load(std::memory_order_relaxed) != self) {
    return 0;
  }
  const uint64_t id = gate.load(std::memory_order_relaxed);
  return id && Budget(id, 1) ? Now() : 0;
}
template <bool entering>
[[gnu::noinline]] inline void Switch(const void* self, uint64_t ready = 0) {
  const auto token = gate.load(std::memory_order_relaxed);
  if (!token || local.token != token || local.thread != self) {
    return;
  }
  if (!Budget(token, entering && ready ? 2 : 1)) {
    return;
  }
  if constexpr (entering) {
    if (ready) {
      const uint64_t now = Now();
      if (ready < local.start || ready > now) {
        return Finish(token);
      }
      local.sample.ready_ns += now - ready;
      ++local.sample.resumes;
      if (local.blocked && local.blocked <= ready) {
        local.sample.blocked_ns += ready - local.blocked;
        ++local.sample.wakes;
      }
    }
    local.blocked = 0;
    local.resumed = CPU();
  } else {
    const uint64_t cpu = CPU();
    if (!local.resumed || cpu < local.resumed) {
      return Finish(token);
    }
    local.sample.cpu_ns += cpu - local.resumed;
    local.resumed = 0;
  }
}
// Only invoked by interpreter slow paths. No instrumentation in the
// per-instruction dispatch lookup or generated loop bodies.
inline Sample* Recording() {
  uint64_t id = gate.load(std::memory_order_relaxed);
  if (id && id == local.token && local.resumed) [[unlikely]] {
    return &local.sample;
  }
  return nullptr;
}
// Measure up to sixteen outermost kernel exports per sample. Use the
// submitter CPU clock so blocking and other fibers do not inflate the cost.
struct Service {
  uint64_t token = 0, begin = 0;
  Service() {
    if (gate.load(std::memory_order_relaxed)) [[unlikely]] {
      Start();
    }
  }
  ~Service() {
    if (token) [[unlikely]] {
      End();
    }
  }
  [[gnu::noinline]] void Start() {
    auto* s = Recording();
    if (!s || local.in_service) {
      return;
    }
    ++s->kernel_calls;
    if (s->kernel_calls > 16 || !Budget(local.token, 2)) {
      return;
    }
    token = local.token;
    local.in_service = true;
    begin = s->cpu_ns + CPU() - local.resumed;
  }
  [[gnu::noinline]] void End() {
    auto* s = Recording();
    if (!s || token != local.token) {
      return;
    }
    local.in_service = false;
    auto end = s->cpu_ns + CPU() - local.resumed;
    if (end >= begin) {
      ++s->timed_calls;
      s->kernel_ns += end - begin;
    }
  }
};
}  // namespace xe::cpu::activity
#endif  // XE_PLATFORM_APPLE
#endif  // XENIA_CPU_CPU_ACTIVITY_H_
