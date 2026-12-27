/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "third_party/catch/include/catch.hpp"

#include "xenia/base/threading.h"
#include "xenia/cpu/backend/backend.h"
#include "xenia/cpu/export_resolver.h"
#include "xenia/emulator.h"
#include "xenia/kernel/guest_scheduler.h"
#include "xenia/kernel/kernel_state.h"
#include "xenia/kernel/xboxkrnl/xboxkrnl_ordinals.h"
#include "xenia/kernel/xboxkrnl/xboxkrnl_rtl.h"
#include "xenia/kernel/xthread.h"

namespace xe {
namespace kernel {
namespace test {

namespace {

using xboxkrnl::X_RTL_CRITICAL_SECTION;

constexpr int kCpus = 6;

struct Random {
  uint64_t state;
  uint32_t operator()(uint32_t below) {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return uint32_t((state >> 16) % below);
  }
};

void Busy(uint32_t pauses) {
  for (uint32_t i = 0; i < pauses; ++i) {
    xe::SpinPause();
  }
}

// What JIT code does at the head of a block.
void Safepoint(cpu::ppc::PPCContext* context) {
  auto* flag = reinterpret_cast<volatile uint8_t*>(&context->preempt_requested);
  if (*flag) {
    *flag = 0;
    if (auto handler = cpu::backend::preempt_yield_handler) {
      handler(context);
    }
  }
}

class Kernel {
 public:
  Kernel()
      : root_(
            std::filesystem::temp_directory_path() /
            ("xenia-critical-section-test-" +
             std::to_string(
                 std::chrono::steady_clock::now().time_since_epoch().count()))),
        emulator_("", root_ / "storage", root_ / "content", root_ / "cache") {
    REQUIRE(emulator_.Setup(nullptr, nullptr, false, nullptr, nullptr,
                            nullptr) == X_STATUS_SUCCESS);
    enter_ = Export(ordinals::RtlEnterCriticalSection);
    try_enter_ = Export(ordinals::RtlTryEnterCriticalSection);
    leave_ = Export(ordinals::RtlLeaveCriticalSection);
    delay_ = Export(ordinals::KeDelayExecutionThread);
  }
  ~Kernel() {
    std::error_code error;
    std::filesystem::remove_all(root_, error);
  }

  KernelState* state() { return emulator_.kernel_state(); }
  Memory* memory() { return emulator_.memory(); }

  object_ref<XHostThread> Start(int cpu, bool on_fiber,
                                std::function<void(cpu::ppc::PPCContext*)> run,
                                int priority = 0) {
    auto thread = object_ref<XHostThread>(new XHostThread(
        state(), 64 * 1024, (uint32_t(1) << cpu) << 24,
        [run = std::move(run), priority]() {
          XThread* self = XThread::GetCurrentThread();
          if (priority) {
            self->SetPriority(priority);
          }
          run(self->thread_state()->context());
          return 0;
        },
        state()->GetSystemProcess(), on_fiber));
    REQUIRE(thread->Create() == X_STATUS_SUCCESS);
    return thread;
  }

  uint32_t NewLock() {
    const uint32_t address =
        memory()->SystemHeapAlloc(sizeof(X_RTL_CRITICAL_SECTION));
    xboxkrnl::xeRtlInitializeCriticalSection(Lock(address), address);
    return address;
  }
  X_RTL_CRITICAL_SECTION* Lock(uint32_t address) {
    return memory()->TranslateVirtual<X_RTL_CRITICAL_SECTION*>(address);
  }

  void Enter(cpu::ppc::PPCContext* context, uint32_t lock) {
    context->r[3] = lock;
    enter_(context);
  }
  bool TryEnter(cpu::ppc::PPCContext* context, uint32_t lock) {
    context->r[3] = lock;
    try_enter_(context);
    return uint32_t(context->r[3]) != 0;
  }
  void Leave(cpu::ppc::PPCContext* context, uint32_t lock) {
    context->r[3] = lock;
    leave_(context);
  }
  // |interval| is a guest address holding the time to wait.
  void Delay(cpu::ppc::PPCContext* context, uint32_t interval) {
    context->r[3] = 0;
    context->r[4] = 0;
    context->r[5] = interval;
    delay_(context);
  }

 private:
  cpu::ExportTrampoline Export(uint16_t ordinal) {
    return emulator_.export_resolver()
        ->GetExportByOrdinal("xboxkrnl.exe", ordinal)
        ->function_data.trampoline;
  }

  std::filesystem::path root_;
  Emulator emulator_;
  cpu::ExportTrampoline enter_, try_enter_, leave_, delay_;
};

// What a lock guards. Plain memory on purpose, an atomic access would order
// what the lock itself must order.
struct alignas(128) Guarded {
  volatile uint64_t entries = 0;
  volatile uint64_t mirror = 0;
  volatile uint32_t holder = 0;
};

struct Totals {
  std::atomic<uint64_t> rounds{0};
  std::atomic<uint64_t> entries{0};
  std::atomic<uint64_t> two_inside{0};
  std::atomic<uint32_t> running{0};
};

struct Shape {
  int fibers_per_cpu;
  int host_threads;
  int locks;
  uint32_t rounds;
  bool disturb;
};

// Runs the threads of |shape| to the end, false if they stop getting anywhere.
bool Stress(Kernel& kernel, const Shape& shape, Totals& totals,
            std::vector<uint32_t>& locks, std::vector<Guarded>& guarded) {
  const uint32_t interval = kernel.memory()->SystemHeapAlloc(8);
  xe::store_and_swap<int64_t>(kernel.memory()->TranslateVirtual(interval),
                              -2000);

  auto work = [&](cpu::ppc::PPCContext* context, uint32_t id, uint32_t rounds,
                  bool on_fiber) {
    Random random{0x9E3779B97F4A7C15ull * (id + 1)};
    uint64_t entries = 0;
    for (uint32_t round = 0; round < rounds; ++round) {
      const uint32_t which = random(uint32_t(locks.size()));
      const uint32_t lock = locks[which];
      Guarded& data = guarded[which];
      if (random(8)) {
        kernel.Enter(context, lock);
      } else if (!kernel.TryEnter(context, lock)) {
        continue;
      }
      const uint64_t seen = data.entries;
      if (data.mirror != seen || data.holder) {
        totals.two_inside.fetch_add(1);
      }
      data.holder = id;
      data.entries = seen + 1;
      const uint32_t depth = random(4) ? 0 : 1 + random(3);
      for (uint32_t i = 0; i < depth; ++i) {
        kernel.Enter(context, lock);
      }
      const uint32_t kind = random(4096);
      if (kind >= 3000) {
        Busy(kind < 3900 ? 20 : kind < 4080 ? 300 : 3000);
      } else if (kind < 8 && on_fiber) {
        kernel.Delay(context, interval);  // Asleep with the lock held.
      }
      if (on_fiber) {
        Safepoint(context);
      }
      for (uint32_t i = 0; i < depth; ++i) {
        kernel.Leave(context, lock);
      }
      if (data.holder != id || data.entries != seen + 1) {
        totals.two_inside.fetch_add(1);
      }
      data.mirror = seen + 1;
      data.holder = 0;
      kernel.Leave(context, lock);
      ++entries;
      totals.rounds.fetch_add(1, std::memory_order_relaxed);
      if (on_fiber) {
        Safepoint(context);
      }
      if (!random(4)) {
        Busy(random(200));
      }
    }
    totals.entries.fetch_add(entries);
    totals.running.fetch_sub(1);
  };

  std::vector<object_ref<XHostThread>> threads;
  uint32_t id = 0;
  auto start = [&](int cpu, bool on_fiber, uint32_t rounds, int priority) {
    ++id;
    totals.running.fetch_add(1);
    return kernel.Start(
        cpu, on_fiber,
        [&work, id, rounds, on_fiber](cpu::ppc::PPCContext* context) {
          work(context, id, rounds, on_fiber);
        },
        priority);
  };
  for (int i = 0; i < shape.fibers_per_cpu; ++i) {
    for (int cpu = 0; cpu < kCpus; ++cpu) {
      threads.push_back(start(cpu, true, shape.rounds, i));
    }
  }
  const size_t fibers = threads.size();
  for (int i = 0; i < shape.host_threads; ++i) {
    threads.push_back(start(i % kCpus, false, shape.rounds, 0));
  }

  Random random{12345};
  uint64_t last = 0;
  auto moved = std::chrono::steady_clock::now();
  bool stuck = false;
  while (totals.running.load()) {
    xe::threading::Sleep(std::chrono::milliseconds(1));
    const auto now = std::chrono::steady_clock::now();
    const uint64_t rounds = totals.rounds.load();
    if (rounds != last) {
      last = rounds;
      moved = now;
    } else if (now - moved > std::chrono::seconds(15)) {
      stuck = true;
      break;
    }
    if (!shape.disturb) {
      continue;
    }
    switch (random(4)) {
      case 0: {
        // Stopped wherever it is, also with a lock or on its way to one.
        auto& thread = threads[random(uint32_t(fibers))];
        if (thread->is_running() && !thread->Suspend()) {
          Busy(random(3000));
          thread->Resume();
        }
        break;
      }
      case 1:
        threads[random(uint32_t(fibers))]->SetPriority(int(random(5)) - 2);
        break;
      case 2: {
        auto* scheduler = kernel.state()->guest_scheduler();
        scheduler->PauseDispatch(std::chrono::milliseconds(50));
        scheduler->ResumeDispatch();
        break;
      }
      case 3:
        // Gone soon after it last owned a lock, its memory too.
        start(int(random(kCpus)), true, 1 + random(40), int(random(3)))
            ->ReleaseHandle();
        break;
    }
  }
  if (stuck) {
    for (uint32_t address : locks) {
      auto* lock = kernel.Lock(address);
      std::fprintf(
          stderr, "stuck: lock %08X count %d recursion %d owner %08X\n",
          address, xe::byte_swap(lock->lock_count),
          int32_t(lock->recursion_count), uint32_t(lock->owning_thread.m_ptr));
    }
    return false;
  }
  for (auto& thread : threads) {
    thread->Wait(0, 0, 0, nullptr);
  }
  return true;
}

void RunStress(const Shape& shape) {
  Kernel kernel;
  std::vector<uint32_t> locks;
  for (int i = 0; i < shape.locks; ++i) {
    locks.push_back(kernel.NewLock());
  }
  std::vector<Guarded> guarded(shape.locks);
  Totals totals;
  CAPTURE(shape.fibers_per_cpu, shape.host_threads, shape.locks, shape.disturb);
  if (!Stress(kernel, shape, totals, locks, guarded)) {
    std::fprintf(stderr, "a waiter was never woken\n");
    std::fflush(stderr);
    std::_Exit(1);  // The threads left behind can't be ended.
  }
  uint64_t entries = 0;
  for (int i = 0; i < shape.locks; ++i) {
    auto* lock = kernel.Lock(locks[i]);
    CHECK(lock->lock_count == -1);
    CHECK(int32_t(lock->recursion_count) == 0);
    CHECK(uint32_t(lock->owning_thread.m_ptr) == 0);
    entries += guarded[i].entries;
  }
  CHECK(totals.two_inside.load() == 0);
  CHECK(entries == totals.entries.load());
}

}  // namespace

TEST_CASE("A critical section has one owner and wakes every waiter",
          "[critical_section]") {
  constexpr uint32_t kRounds = 15000;
  RunStress({1, 0, 1, kRounds, false});
  RunStress({1, 2, 2, kRounds, false});
  RunStress({3, 2, 3, kRounds, true});
}

}  // namespace test
}  // namespace kernel
}  // namespace xe
