/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/cpu/testing/util.h"

#if XE_ARCH_ARM64

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <random>
#include <span>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "xenia/base/cvar.h"
#include "xenia/base/memory.h"
#include "xenia/cpu/backend/interpreter_backend.h"
#include "xenia/cpu/backend/interpreter_loops.h"
#include "xenia/cpu/backend/interpreter_pieces.h"
#include "xenia/cpu/raw_module.h"

DECLARE_bool(interp_pieces);

using namespace xe;
using namespace xe::cpu;
using xe::cpu::ppc::PPCContext;

// =============================================================================
// Guest code that the interpreter runs from its pieces. What holds for the
// interpreter without them too is checked both ways.
// =============================================================================

namespace {

constexpr uint32_t kCode = 0x82000000;
constexpr uint32_t kData = 0x82040000;
constexpr uint32_t kReturn = 0xBCBCBCBC;
constexpr uint32_t kBlr = 0x4E800020;

constexpr uint32_t DForm(uint32_t primary, uint32_t d, uint32_t a,
                         int32_t immediate) {
  return primary << 26 | d << 21 | a << 16 | uint16_t(immediate);
}
constexpr uint32_t XForm(uint32_t d, uint32_t a, uint32_t b, uint32_t extended,
                         uint32_t record = 0) {
  return 31u << 26 | d << 21 | a << 16 | b << 11 | extended << 1 | record;
}
constexpr uint32_t Addi(uint32_t d, uint32_t a, int32_t immediate) {
  return DForm(14, d, a, immediate);
}
constexpr uint32_t Fsubs(uint32_t d, uint32_t a, uint32_t b) {
  return 59u << 26 | d << 21 | a << 16 | b << 11 | 20u << 1;
}
constexpr uint32_t Branch(uint32_t from, uint32_t to, bool link = false) {
  return 18u << 26 | ((to - from) & 0x3FFFFFC) | uint32_t(link);
}
constexpr uint32_t Bdnz(int32_t offset) {
  return 0x42000000 | (uint32_t(offset) & 0xFFFC);
}
// mtlr, mflr and mtctr.
constexpr uint32_t Mtlr(uint32_t s) { return 0x7C0803A6 | s << 21; }
constexpr uint32_t Mflr(uint32_t d) { return 0x7C0802A6 | d << 21; }
constexpr uint32_t Mtctr(uint32_t s) { return 0x7C0903A6 | s << 21; }

class Machine {
 public:
  explicit Machine(bool pieces) {
    const bool saved = cvars::interp_pieces;
    cvars::interp_pieces = pieces;
    REQUIRE(memory.Initialize());
    processor = std::make_unique<Processor>(&memory, nullptr);
    auto engine = std::make_unique<backend::InterpreterBackend>();
    interp = engine.get();
    const bool ready = processor->Setup(std::move(engine));
    cvars::interp_pieces = saved;
    REQUIRE(ready);
    REQUIRE(memory.LookupHeap(kCode)->AllocFixed(
        kCode, 0x50000, 0, kMemoryAllocationReserve | kMemoryAllocationCommit,
        kMemoryProtectRead | kMemoryProtectWrite));
    thread = std::make_unique<ThreadState>(processor.get(), 0x100);
    c = thread->context();
  }

  void Put(uint32_t address, uint32_t word) {
    __atomic_store_n(memory.TranslateVirtual<uint32_t*>(address),
                     xe::byte_swap(word), __ATOMIC_RELEASE);
  }
  void Put(uint32_t address, std::initializer_list<uint32_t> words) {
    for (uint32_t word : words) {
      Put(address, word);
      address += 4;
    }
  }
  // Writes code and reports it.
  void Load(uint32_t address, std::initializer_list<uint32_t> words) {
    Put(address, words);
    interp->CommitExecutableRange(address,
                                  address + uint32_t(words.size()) * 4);
  }
  template <typename T>
  T Read(uint32_t address) {
    return xe::load_and_swap<T>(memory.TranslateVirtual(address));
  }
  template <typename T>
  void Write(uint32_t address, T value) {
    xe::store_and_swap<T>(memory.TranslateVirtual(address), value);
  }

  bool Run(PPCContext* context, uint32_t pc = kCode) {
    context->lr = kReturn;
    return interp->Execute(context, pc, kReturn);
  }
  bool Run(uint32_t pc = kCode) { return Run(c, pc); }

  // Makes "sc 2, blr" at the address call the handler.
  void AddHostFunction(uint32_t address, GuestFunction::ExternHandler handler) {
    auto module = std::make_unique<RawModule>(processor.get());
    module->SetAddressRange(address, 8);
    Function* function = nullptr;
    REQUIRE(module->DeclareFunction(address, &function) ==
            Symbol::Status::kNew);
    auto* guest = static_cast<GuestFunction*>(function);
    guest->set_end_address(address + 4);
    guest->set_status(Symbol::Status::kDefined);
    guest->SetupExtern(handler);
    REQUIRE(processor->AddModule(std::move(module)));
    Load(address, {0x44000042, kBlr});
  }

  Memory memory;
  std::unique_ptr<Processor> processor;
  backend::InterpreterBackend* interp = nullptr;
  std::unique_ptr<ThreadState> thread;
  PPCContext* c = nullptr;
};

// Registers of a device, a word each.
struct Device {
  static constexpr uint32_t kBase = 0x7FEA0000;

  explicit Device(Memory& memory) {
    REQUIRE(memory.AddVirtualMappedRange(
        kBase, 0xFFFF0000, 0xFFFF, this,
        [](void*, void* device, uint32_t address) {
          return static_cast<Device*>(device)->Word(address);
        },
        [](void*, void* device, uint32_t address, uint32_t value) {
          static_cast<Device*>(device)->Word(address) = value;
        }));
  }
  uint32_t& Word(uint32_t address) {
    if ((address & 3) || address - kBase >= sizeof(words)) {
      wrong_address = true;
      return words[0];
    }
    return words[(address - kBase) / 4];
  }
  // As bytes, in the order in which the guest addresses them.
  void Set(const uint8_t* bytes) {
    for (size_t i = 0; i < std::size(words); i++) {
      words[i] = xe::load_and_swap<uint32_t>(bytes + i * 4);
    }
  }
  void Get(uint8_t* bytes) const {
    for (size_t i = 0; i < std::size(words); i++) {
      xe::store_and_swap<uint32_t>(bytes + i * 4, words[i]);
    }
  }

  uint32_t words[8] = {};
  bool wrong_address = false;
};

}  // namespace

TEST_CASE("PIECES_LFSUX_THEN_STD_OF_ITS_ADDRESS", "[interp]") {
  Machine m(GENERATE(true, false));
  m.Load(kCode, {
                    XForm(3, 3, 4, 567),    // lfsux f3, r3, r4
                    DForm(62, 3, 3, 0x30),  // std r3, 0x30(r3)
                    Mtlr(31),  // With blr here, std would join that instead.
                    kBlr,
                });
  m.Write<float>(kData + 0x10, 1.5f);
  m.Write<uint64_t>(kData + 0x40, 0);
  m.c->r[3] = kData;
  m.c->r[4] = 0x10;
  m.c->r[31] = kReturn;
  REQUIRE(m.Run());
  CHECK(m.c->f[3] == 1.5);
  CHECK(m.c->r[3] == kData + 0x10);
  CHECK(m.Read<uint64_t>(kData + 0x40) == kData + 0x10);
}

TEST_CASE("PIECES_ADDC_CARRY", "[interp]") {
  Machine m(GENERATE(true, false));
  m.Load(kCode, {
                    XForm(5, 3, 4, 10),   // addc r5, r3, r4
                    XForm(6, 7, 8, 138),  // adde r6, r7, r8
                    kBlr,
                });
  m.c->r[7] = 1;
  m.c->r[8] = 2;
  m.c->r[3] = UINT64_MAX;
  m.c->r[4] = 1;
  REQUIRE(m.Run());
  CHECK(m.c->r[5] == 0);
  CHECK(m.c->r[6] == 4);
  m.c->r[4] = 0;
  REQUIRE(m.Run());
  CHECK(m.c->r[5] == UINT64_MAX);
  CHECK(m.c->r[6] == 3);
}

// The second instruction replaces the result of the first one. The third one
// makes a NaN, which the interpreter has to do, so the piece stops before it.
TEST_CASE("PIECES_KEEP_RESULTS_WHEN_STOPPING_PARTWAY", "[interp]") {
  Machine m(GENERATE(true, false));
  m.Load(kCode, {
                    DForm(48, 1, 3, 0),  // lfs f1, 0(r3)
                    Fsubs(1, 1, 2),
                    Fsubs(3, 4, 5),
                    Mtlr(31),  // With blr here, fsubs would join that.
                    kBlr,
                });
  m.Write<float>(kData, 8.0f);
  m.c->r[3] = kData;
  m.c->r[31] = kReturn;
  m.c->f[2] = 2.0;
  m.c->f[4] = std::numeric_limits<double>::infinity();
  m.c->f[5] = std::numeric_limits<double>::infinity();
  REQUIRE(m.Run());
  CHECK(m.c->f[1] == 6.0);
  CHECK(std::isnan(m.c->f[3]));
}

TEST_CASE("PIECES_IGNORE_DATA_INSIDE_CODE", "[interp]") {
  // A table for bctr can stand between it and the code that a branch before it
  // goes to. As a branch this word goes to the first page, which nothing can
  // read.
  Machine m(GENERATE(true, false));
  m.Load(kCode, {
                    0x2C030000,  // cmpwi r3, 0
                    0x41820010,  // beq to the end
                    Mtctr(31),
                    0x4E800420,  // bctr
                    0x48000102,
                    Addi(4, 0, 7),
                    kBlr,
                });
  REQUIRE(m.Run());
  CHECK(m.c->r[4] == 7);
}

TEST_CASE("PIECES_SEE_REPORTED_CODE_CHANGES", "[interp]") {
  Machine m(GENERATE(true, false));
  constexpr uint32_t kFunction = kCode + 0x1000;

  SECTION("a word inside a function") {
    m.Load(kCode, {Addi(3, 0, 1), Addi(4, 3, 2), Addi(5, 4, 3), kBlr});
    REQUIRE(m.Run());
    CHECK(m.c->r[5] == 6);
    m.Put(kCode + 4, Addi(4, 3, 20));
    m.interp->CommitExecutableRange(kCode + 4, kCode + 8);
    REQUIRE(m.Run());
    CHECK(m.c->r[5] == 24);
    // Its last word, by the first and last address.
    m.Put(kCode + 8, Addi(5, 4, 30));
    m.interp->InvalidateDynamicCalls(kCode + 8, kCode + 8);
    REQUIRE(m.Run());
    CHECK(m.c->r[5] == 51);
    m.Put(kCode, Addi(3, 0, 100));
    m.interp->InvalidateDynamicCalls(0, UINT32_MAX);
    REQUIRE(m.Run());
    CHECK(m.c->r[5] == 150);
  }

  SECTION("a function copied to its caller") {
    m.Load(kFunction, {Addi(3, 3, 1), kBlr});
    m.Load(kCode, {Mflr(31), Branch(kCode + 4, kFunction, true), Mtlr(31),
                   Addi(4, 3, 0), kBlr});
    m.c->r[3] = 10;
    REQUIRE(m.Run());
    CHECK(m.c->r[4] == 11);
    m.Load(kFunction, {Addi(3, 3, 5)});
    m.c->r[3] = 10;
    REQUIRE(m.Run());
    CHECK(m.c->r[4] == 15);
    // It gets too long to be copied.
    for (uint32_t i = 0; i < 100; i++) {
      m.Put(kFunction + i * 4, Addi(3, 3, 2));
    }
    m.Put(kFunction + 400, kBlr);
    m.interp->CommitExecutableRange(kFunction, kFunction + 404);
    m.c->r[3] = 10;
    REQUIRE(m.Run());
    CHECK(m.c->r[4] == 210);
  }

  SECTION("a function that crosses 64 KB") {
    constexpr uint32_t kStart = kCode + 0xFFF8;
    m.Load(kStart,
           {Addi(3, 0, 1), Addi(3, 3, 1), Addi(3, 3, 1), Addi(3, 3, 1), kBlr});
    REQUIRE(m.Run(kStart));
    CHECK(m.c->r[3] == 4);
    m.Load(kStart + 12, {Addi(3, 3, 7)});
    REQUIRE(m.Run(kStart));
    CHECK(m.c->r[3] == 10);
    m.Load(kStart, {Addi(3, 0, 20)});
    REQUIRE(m.Run(kStart));
    CHECK(m.c->r[3] == 29);
  }

  SECTION("where no function was") {
    // An illegal instruction. It is an error, not an endless loop.
    m.Load(kCode, {0});
    CHECK_FALSE(m.Run());
    m.Load(kCode, {Addi(3, 0, 9), kBlr});
    REQUIRE(m.Run());
    CHECK(m.c->r[3] == 9);
  }
}

TEST_CASE("INTERPRETER_LOAD_AND_STORE_STRING", "[interp]") {
  Machine m(GENERATE(true, false));
  for (uint32_t i = 0; i < 64; i++) {
    m.Write<uint8_t>(kData + i, uint8_t(0x81 + i));
  }
  m.c->r[4] = kData;
  m.c->r[6] = 32;
  m.c->r[30] = m.c->r[31] = m.c->r[0] = m.c->r[1] = ~0ull;

  SECTION("7 bytes by the immediate, from r31 on to r0") {
    m.Load(kCode, {XForm(31, 4, 7, 597), XForm(31, 4, 6, 725), kBlr});
    m.c->r[4] = kData;
    REQUIRE(m.Run());
    CHECK(m.c->r[31] == 0x81828384);
    CHECK(m.c->r[0] == 0x85868700);
    CHECK(m.c->r[1] == ~0ull);
    // Stores 6 of them again, over the same bytes.
    CHECK(m.Read<uint32_t>(kData) == 0x81828384);
    CHECK(m.Read<uint32_t>(kData + 4) == 0x85868788);
  }
  SECTION("0 is 32 bytes") {
    m.Load(kCode, {XForm(8, 4, 0, 597), kBlr});
    REQUIRE(m.Run());
    CHECK(m.c->r[8] == 0x81828384);
    CHECK(m.c->r[15] == 0x9D9E9FA0);
  }
  SECTION("as many as XER says") {
    m.Load(kCode, {XForm(8, 4, 6, 533), XForm(8, 0, 4, 661), kBlr});
    m.c->xer_count = 5;
    REQUIRE(m.Run());
    CHECK(m.c->r[8] == 0xA1A2A3A4);
    CHECK(m.c->r[9] == 0xA5000000);
    CHECK(m.Read<uint32_t>(kData) == 0xA1A2A3A4);
    CHECK(m.Read<uint32_t>(kData + 4) == 0xA5868788);
  }
  SECTION("none by XER still loads one byte and stores none") {
    m.Load(kCode, {XForm(8, 4, 6, 533), XForm(8, 0, 4, 661), kBlr});
    m.c->xer_count = 0;
    REQUIRE(m.Run());
    CHECK(m.c->r[8] == 0xA1000000);
    CHECK(m.Read<uint32_t>(kData) == 0x81828384);
  }
}

// The caller is running, and goes on with the new code after the call.
TEST_CASE("PIECES_HOST_FUNCTION_CHANGES_ITS_CALLER", "[interp]") {
  Machine m(GENERATE(true, false));
  static Machine* machine;
  static int calls;
  machine = &m;
  calls = 0;
  constexpr uint32_t kHost = kCode + 0x2000;
  m.AddHostFunction(kHost, [](PPCContext*, kernel::KernelState*) {
    machine->Load(kCode + 8, {Addi(3, 3, 1 << calls++)});
  });
  m.Load(kCode, {
                    Mflr(31),
                    Branch(kCode + 4, kHost, true),
                    0,  // Written by the host function.
                    Bdnz(-8),
                    Mtlr(31),
                    kBlr,
                });
  m.c->r[3] = 0;
  m.c->ctr = 5;
  REQUIRE(m.Run());
  CHECK(calls == 5);
  CHECK(m.c->r[3] == 31);
}

// Each result has to be one that was in memory while the code ran: at least the
// last one reported before the start, at most the last one written.
TEST_CASE("PIECES_CODE_CHANGES_WHILE_OTHER_THREADS_RUN_IT", "[interp]") {
  Machine m(true);
  constexpr uint32_t kFunction = kCode + 0x1000;
  constexpr int kChanges = 4000;
  constexpr int kThreads = 3;
  const bool in_loop = GENERATE(false, true);
  // The number is in a function that is copied to its caller, or in the loop.
  constexpr uint32_t kLoop = kCode + 0xC;
  m.Load(kFunction, {Addi(5, 0, 0), kBlr});
  m.Load(kCode, {
                    Mflr(31),
                    Addi(4, 0, 50),
                    Mtctr(4),
                    in_loop ? Addi(5, 0, 0) : Branch(kLoop, kFunction, true),
                    XForm(6, 6, 5, 266),  // add r6, r6, r5
                    Bdnz(-8),
                    Mtlr(31),
                    kBlr,
                });
  const uint32_t changed = in_loop ? kLoop : kFunction;

  std::atomic<int> written{0}, reported{0}, running{0};
  std::atomic<uint64_t> runs{0}, wrong{0}, failed{0};
  std::vector<std::thread> threads;
  for (int i = 0; i < kThreads; i++) {
    threads.emplace_back([&, i] {
      ThreadState state(m.processor.get(), 0x200 + i);
      PPCContext* c = state.context();
      running++;
      for (bool last = false; !last;) {
        const int low = reported.load();
        last = low == kChanges;
        c->r[6] = 0;
        if (!m.Run(c)) {
          failed++;
          break;
        }
        const int high = written.load();
        const int64_t sum = int64_t(c->r[6]), value = int64_t(c->r[5]);
        if (value < low || value > high || sum < int64_t(low) * 50 ||
            sum > int64_t(high) * 50) {
          wrong++;
        }
        runs++;
      }
    });
  }
  while (running != kThreads) {
    std::this_thread::yield();
  }
  for (int i = 1; i <= kChanges; i++) {
    written = i;
    m.Put(changed, Addi(5, 0, i));
    m.interp->CommitExecutableRange(changed, changed + 4);
    reported = i;
    if (i % 8 == 0) {
      std::this_thread::yield();
    }
  }
  for (auto& thread : threads) {
    thread.join();
  }
  CHECK(failed == 0);
  CHECK(wrong == 0);
  CHECK(runs >= kThreads);
}

// A thread that calls a function finds its stream or none, also if there is an
// odd number of offsets to clear. Each function adds another number.
TEST_CASE("PIECES_FORGET_SHORT_FUNCTIONS_WHILE_OTHER_THREADS_CALL_THEM",
          "[interp]") {
  Machine m(true);
  constexpr uint32_t kFunctions = kCode + 0x1000, kCount = 3;
  constexpr uint32_t kAdd = kFunctions + kCount * 5 * 4;
  constexpr uint32_t kEnd = kAdd + kCount * 8;
  constexpr int kChanges = 60000, kThreads = 3;
  // Of a function, in instructions. The last one is a target of the first.
  const uint32_t size = GENERATE(1u, 3u, 5u);
  uint32_t sum = 0;
  for (uint32_t i = 0; i < kCount; i++) {
    const uint32_t begin = kFunctions + i * size * 4;
    const uint32_t last = begin + (size - 1) * 4, add = kAdd + i * 8;
    m.Put(begin, 0x419E0000 | (last - begin));  // beq cr7, last
    for (uint32_t at = begin + 4; at < last; at += 4) {
      m.Put(at, Addi(6, 6, 1));
    }
    m.Put(last, Branch(last, add));
    m.Put(add, {Addi(5, 5, int32_t(i) + 1), kBlr});
    sum += 2 * (i + 1);
  }
  const int32_t to_last = int32_t(size - 1) * 4;
  m.Load(kCode, {
                    Mflr(31),
                    Mtctr(8),
                    0x4E800421,  // bctrl
                    Addi(8, 8, to_last),
                    Mtctr(8),
                    0x4E800421,  // bctrl
                    Addi(8, 8, 4),
                    DForm(13, 4, 4, -1),  // addic. r4, r4, -1
                    0x4082FFE4,           // bne -28
                    Mtlr(31),
                    kBlr,
                });
  std::atomic<bool> stop{false};
  std::atomic<uint64_t> runs{0}, wrong{0};
  std::vector<std::thread> threads;
  for (int i = 0; i < kThreads; i++) {
    threads.emplace_back([&, i] {
      ThreadState state(m.processor.get(), 0x200 + i);
      PPCContext* c = state.context();
      while (!stop) {
        c->r[4] = kCount;
        c->r[5] = 0;
        c->r[8] = kFunctions;
        wrong += !m.Run(c) || c->r[5] != sum;
        runs++;
      }
    });
  }
  for (int i = 0; i < kChanges; i++) {
    // Until all functions have streams again.
    for (const uint64_t before = runs; runs <= before + kThreads;) {
    }
    m.interp->CommitExecutableRange(kFunctions, kEnd);
  }
  stop = true;
  for (auto& thread : threads) {
    thread.join();
  }
  CHECK(wrong == 0);
}

TEST_CASE("PIECES_YIELD_WHEN_ASKED", "[interp]") {
  Machine m(GENERATE(true, false));
  static uint32_t yields, wrong_places;
  yields = wrong_places = 0;
  constexpr uint32_t kHost = kCode + 0x2000;
  m.AddHostFunction(kHost, [](PPCContext* c, kernel::KernelState*) {
    __atomic_store_n(&c->preempt_requested, 1, __ATOMIC_RELAXED);
  });
  m.Load(kCode, {
                    Mflr(31),
                    Addi(3, 3, 1),
                    Branch(kCode + 8, kHost, true),
                    Addi(4, 4, 3),
                    Bdnz(-12),
                    Mtlr(31),
                    kBlr,
                });
  auto* saved = backend::preempt_yield_handler;
  backend::preempt_yield_handler = [](void* context) {
    auto* c = static_cast<PPCContext*>(context);
    yields++;
    wrong_places += c->preempt_requested || (c->last_safepoint_pc & 3) ||
                    c->last_safepoint_pc < kCode ||
                    c->last_safepoint_pc >= kHost + 8;
  };
  m.c->r[3] = m.c->r[4] = 0;
  m.c->ctr = 7;
  const bool ran = m.Run();
  backend::preempt_yield_handler = saved;
  REQUIRE(ran);
  CHECK(m.c->r[3] == 7);
  CHECK(m.c->r[4] == 21);
  CHECK(yields == 7);
  CHECK(wrong_places == 0);
}

namespace {

constexpr uint32_t kDcbz = 1014, kStwx = 151;
constexpr uint32_t VForm(uint32_t d, uint32_t a, uint32_t b,
                         uint32_t extended) {
  return 4u << 26 | (d & 31) << 21 | a << 16 | b << 11 | (d >> 5) << 2 |
         extended;
}
constexpr uint32_t Lvx128(uint32_t d, uint32_t a, uint32_t b) {
  return VForm(d, a, b, 0xC3);
}
constexpr uint32_t Stvx128(uint32_t s, uint32_t a, uint32_t b) {
  return VForm(s, a, b, 0x1C3);
}
constexpr uint32_t Cmplwi(uint32_t field, uint32_t a, uint32_t immediate) {
  return DForm(10, field << 2, a, int32_t(immediate));
}
constexpr uint32_t Bc(uint32_t bo, uint32_t bi, int32_t offset) {
  return 16u << 26 | bo << 21 | bi << 16 | (uint32_t(offset) & 0xFFFC);
}
constexpr uint32_t kIfNot = 4, kIf = 12;

// A loop with what is in front of it. r3 is the target, r4 the source, r5 and
// CTR the rounds, r7 what a fill writes.
struct TestLoop {
  std::vector<uint32_t> before;
  std::vector<uint32_t> loop;
  uint32_t bytes = 0;  // Of a round, or 0 if it should not be recognized.
};
const std::vector<TestLoop>& TestLoops() {
  static const std::vector<TestLoop> loops = {
      // memcpy by doublewords.
      {{Addi(3, 3, -8), Addi(4, 4, -8)},
       {DForm(58, 6, 4, 8 | 1), DForm(62, 6, 3, 8 | 1), Bdnz(-8)},
       8},
      // memset by words, counted by a register.
      {{},
       {DForm(36, 7, 3, 0), DForm(36, 7, 3, 4), DForm(36, 7, 3, 12),
        DForm(36, 7, 3, 8), Addi(3, 3, 16), Addi(5, 5, -1), Cmplwi(6, 5, 0),
        Bc(kIfNot, 26, -28)},
       16},
      // Bytes, with a mask that has a bit for each round.
      {{Addi(29, 0, 1)},
       {DForm(34, 6, 4, 0), DForm(13, 5, 5, -1),
        30u << 26 | 29u << 21 | 29u << 16 | 1u << 11 | 30u << 6 | 0x24,
        DForm(38, 6, 3, 0), Addi(4, 4, 1), Addi(3, 3, 1), Bc(kIfNot, 2, -24)},
       1},
      // Cache lines, which are cleared a round ahead except by the last ones.
      {{Addi(8, 0, 16), Addi(9, 0, 128), Addi(5, 5, 1)},
       {Addi(5, 5, -1),        Cmplwi(6, 5, 1),   Bc(kIfNot, 25, 8),
        XForm(0, 9, 3, kDcbz), Lvx128(33, 0, 4),  Lvx128(34, 8, 4),
        Addi(4, 4, 32),        Lvx128(1, 0, 4),   Lvx128(2, 8, 4),
        Addi(4, 4, 32),        Lvx128(35, 0, 4),  Lvx128(36, 8, 4),
        Addi(4, 4, 32),        Lvx128(3, 0, 4),   Lvx128(4, 8, 4),
        Addi(4, 4, 32),        Stvx128(33, 0, 3), Stvx128(34, 8, 3),
        Addi(3, 3, 32),        Stvx128(1, 0, 3),  Stvx128(2, 8, 3),
        Addi(3, 3, 32),        Stvx128(35, 0, 3), Stvx128(36, 8, 3),
        Addi(3, 3, 32),        Stvx128(3, 0, 3),  Stvx128(4, 8, 3),
        Addi(3, 3, 32),        Bdnz(-112)},
       128},
      // Lines of zeros.
      {{Addi(8, 0, 0)},
       {XForm(0, 8, 3, kDcbz), Addi(8, 8, 128), Bdnz(-8)},
       128},
      // It leaves out a word of each round.
      {{},
       {DForm(32, 6, 4, 0), DForm(36, 6, 3, 0), Addi(4, 4, 8), Addi(3, 3, 8),
        Bdnz(-16)}},
      // It stores what the round before loaded.
      {{},
       {DForm(36, 6, 3, 0), DForm(32, 6, 4, 0), Addi(4, 4, 4), Addi(3, 3, 4),
        Bdnz(-16)}},
      // It uses what it stores.
      {{},
       {DForm(32, 6, 4, 0), DForm(36, 6, 3, 0), Addi(4, 4, 4), Addi(3, 3, 4),
        XForm(7, 6, 7, 266), Bdnz(-20)}},
      // It loads something that it doesn't store.
      {{}, {DForm(32, 6, 4, 0), DForm(38, 7, 3, 0), Addi(3, 3, 1), Bdnz(-12)}},
      {{},
       {DForm(32, 6, 4, 0), DForm(32, 8, 4, 256), DForm(36, 6, 3, 0),
        Addi(4, 4, 4), Addi(3, 3, 4), Bdnz(-20)}},
      // It loads a word that it stores twice.
      {{},
       {DForm(58, 6, 4, 0), DForm(32, 8, 4, 4), DForm(62, 6, 3, 0),
        Addi(4, 4, 8), Addi(3, 3, 8), Bdnz(-20)},
       8},
      // Its constant changes on the way to it.
      {{Addi(8, 0, 4), Addi(8, 8, 4)},
       {XForm(7, 0, 3, kStwx), XForm(7, 8, 3, kStwx), Addi(3, 3, 8), Bdnz(-12)},
       8},
  };
  return loops;
}

}  // namespace

TEST_CASE("PIECES_RECOGNIZE_LOOPS_THAT_MOVE_MEMORY", "[interp]") {
  for (const TestLoop& test : TestLoops()) {
    const auto found = backend::FindBlockLoop(test.before, test.loop);
    CAPTURE(&test - TestLoops().data());
    REQUIRE(found.has_value() == (test.bytes != 0));
    CHECK((!found || found->stride == test.bytes));
  }
}

// With ranges apart, that overlap either way, that are not aligned and that
// overlap in another view of physical memory. Everything has to be as without
// the pieces.
TEST_CASE("PIECES_RUN_LOOPS_THAT_MOVE_MEMORY", "[interp]") {
  constexpr uint32_t kSize = 0x8000, kPhysical = 0x10000;
  constexpr uint32_t kA = 0xA0000000 + kPhysical, kC = 0xC0000000 + kPhysical;
  struct Ranges {
    uint32_t target, source;
  };
  static constexpr Ranges kRanges[] = {
      {kData + 0x4000, kData},         {kData, kData + 0x4000},
      {kData + 0x1000, kData + 0xF80}, {kData + 0x1000, kData + 0x1080},
      {kData + 0x1000, kData + 0xFF0}, {kData + 0x1004, kData + 0x3008},
      {kA + 0x1000, kC + 0xF80},       {kC + 0x1000, kA + 0x1080},
      {kA + 0x1000, kC + 0x4000},      {kData + 0x1000, kA + 0x1000},
  };
  // The registers and the memory after each run, without the pieces and with.
  std::vector<std::vector<uint8_t>> results[2];
  for (const bool pieces : {false, true}) {
    Machine m(pieces);
    PPCContext* c = m.c;
    for (uint32_t view : {0xA0000000, 0xC0000000}) {
      REQUIRE(xe::memory::Protect(m.memory.TranslateVirtual(view + kPhysical),
                                  kSize, xe::memory::PageAccess::kReadWrite,
                                  nullptr));
    }
    uint32_t code = kCode;
    for (const TestLoop& test : TestLoops()) {
      std::vector<uint32_t> words = test.before;
      words.insert(words.end(), test.loop.begin(), test.loop.end());
      words.push_back(kBlr);
      for (size_t i = 0; i < words.size(); i++) {
        m.Put(code + uint32_t(i) * 4, words[i]);
      }
      m.interp->CommitExecutableRange(code, code + uint32_t(words.size()) * 4);
      for (const Ranges& ranges : kRanges) {
        for (uint32_t rounds : {1u, 2u, 3u, 4u, 5u, 9u, 17u, 60u}) {
          for (uint32_t i = 0; i < kSize; i += 4) {
            m.Write<uint32_t>(kData + i, i * 0x9E3779B1u);
            m.Write<uint32_t>(kA + i, i * 0x85EBCA6Bu);
          }
          for (int i = 1; i < 32; i++) {
            c->r[i] = 0x1234567800000000 + i;
          }
          for (int i = 0; i < 128; i++) {
            c->v[i].u64[0] = c->v[i].u64[1] = i * 0x0123456789ull;
          }
          c->r[3] = ranges.target;
          c->r[4] = ranges.source;
          c->r[5] = c->ctr = rounds;
          c->r[7] = 0xAABBCCDD11223344;
          REQUIRE(m.Run(code));
          auto& result = results[pieces].emplace_back();
          auto add = [&](const void* from, size_t size) {
            const auto* bytes = static_cast<const uint8_t*>(from);
            result.insert(result.end(), bytes, bytes + size);
          };
          add(c->r, sizeof(c->r));
          add(c->v, sizeof(c->v));
          add(&c->cr0, 32);
          add(&c->ctr, sizeof(c->ctr));
          add(&c->xer_ca, 1);
          add(m.memory.TranslateVirtual(kData), kSize);
          add(m.memory.TranslateVirtual(kA), kSize);
        }
      }
      code += 0x400;
    }
  }
  REQUIRE(results[0].size() == results[1].size());
  size_t wrong = 0;
  for (size_t i = 0; i < results[0].size(); i++) {
    wrong += results[0][i] != results[1][i];
  }
  CHECK(wrong == 0);
}

// The streams that were written so far. An explicit instantiation may name
// private members, so the classes need nothing for this.
std::span<const uint8_t> StreamsOf(const backend::InterpreterBackend& interp);
template <auto streams, auto begin, auto used>
struct Opened {
  friend std::span<const uint8_t> StreamsOf(
      const backend::InterpreterBackend& interp) {
    const backend::InterpreterStreams& opened = *(interp.*streams);
    return {opened.*begin, opened.*used};
  }
};
template struct Opened<&backend::InterpreterBackend::streams_,
                       &backend::InterpreterStreams::streams_,
                       &backend::InterpreterStreams::used_>;

struct ItemCount {
  size_t items = 0;
  size_t across = 0;  // Of them, those that lie across two 16 KB pages.
};
// Finds the items by the pieces they begin with, and takes their sizes from the
// instructions of those, not from what wrote them.
ItemCount CountItems(std::span<const uint8_t> streams) {
  using namespace xe::cpu::backend::pieces;
  std::unordered_map<Piece*, size_t> sizes;
  [&]<int... parts>(std::integer_sequence<int, parts...>) {
    auto add = [&](std::span<const Known> part) {
      for (const Known& known : part) {
        size_t size = 8;
        for (uint32_t i = 0; i < known.count; i++) {
          const Instruction one[1] = {known.instructions[i]};
          size += Layout<1>(one).size - 8;
        }
        sizes.emplace(known.piece, size);
      }
    };
    (add(Part<parts>()), ...);
  }(std::make_integer_sequence<int, kParts>());
  ItemCount count;
  for (size_t at = 0; at + sizeof(Piece*) <= streams.size();) {
    Piece* piece;
    std::memcpy(&piece, &streams[at], sizeof(piece));
    const auto known = sizes.find(piece);
    if (known == sizes.end()) {
      at += 4;
      continue;
    }
    const uintptr_t item = reinterpret_cast<uintptr_t>(&streams[at]);
    count.items++;
    count.across += item / 0x4000 != (item + known->second - 1) / 0x4000;
    at += known->second;
  }
  return count;
}

// A loop that fills memory has to do its loads too, which a device can count.
TEST_CASE("PIECES_LOAD_FROM_A_DEVICE_IN_A_LOOP_THAT_FILLS", "[interp]") {
  constexpr uint32_t kDevice = 0x7FEA0000, kRounds = 100;
  Machine m(GENERATE(true, false));
  uint32_t reads = 0;
  REQUIRE(m.memory.AddVirtualMappedRange(
      kDevice, 0xFFFF0000, 0xFFFF, &reads,
      [](void*, void* reads, uint32_t) {
        return ++*static_cast<uint32_t*>(reads);
      },
      [](void*, void*, uint32_t, uint32_t) {}));
  m.Load(kCode, {
                    DForm(32, 7, 8, 0),  // lwz r7, 0(r8)
                    DForm(38, 5, 3, 0),  // stb r5, 0(r3)
                    Addi(3, 3, 1),
                    Bdnz(-12),
                    kBlr,
                });
  m.c->r[3] = kData;
  m.c->r[5] = 0x5A;
  m.c->r[8] = kDevice;
  m.c->ctr = kRounds;
  REQUIRE(m.Run());
  CHECK(reads == kRounds);
  CHECK(m.c->r[7] == kRounds);
  const uint8_t* filled = m.memory.TranslateVirtual(kData);
  CHECK(std::count(filled, filled + kRounds, 0x5A) == kRounds);
}

TEST_CASE("PIECES_COPY_THE_KERNEL_PAGE_TABLE", "[interp]") {
  constexpr uint32_t kWords = 64;
  // The entries of the pages from kCode on.
  constexpr uint32_t kEntries =
      Memory::kKernelPageTableBase + (kCode >> 12) * 4;
  Machine m(GENERATE(true, false));
  // lwz r6, 0(r4) and its return, for the expected values.
  m.Load(kCode + 0x100, {DForm(32, 6, 4, 0), kBlr});
  m.Load(kCode, {DForm(32, 6, 4, 0), DForm(36, 6, 3, 0), Addi(4, 4, 4),
                 Addi(3, 3, 4), Bdnz(-16), kBlr});
  auto run = [&](uint32_t to, uint32_t from) {
    m.c->r[3] = to;
    m.c->r[4] = from;
    m.c->ctr = kWords;
    REQUIRE(m.Run());
  };
  run(kData, kEntries);
  for (uint32_t i = 0; i < kWords; i++) {
    m.c->r[4] = kEntries + i * 4;
    REQUIRE(m.Run(kCode + 0x100));
    CHECK(m.c->r[6] != 0);
    CHECK(m.Read<uint32_t>(kData + i * 4) == m.c->r[6]);
  }
  // Writes to it change nothing.
  run(kEntries, kData + 0x1000);
  run(kData + 0x2000, kEntries);
  CHECK(!std::memcmp(m.memory.TranslateVirtual(kData),
                     m.memory.TranslateVirtual(kData + 0x2000), kWords * 4));
}

// Functions whose streams take several pages. Their items move to the next page
// where they would lie across two: behind a branch, in the middle of a block
// that is longer than a page, and in a loop with copied rounds.
TEST_CASE("PIECES_RUN_FUNCTIONS_LONGER_THAN_A_PAGE", "[interp]") {
  constexpr int kFunctions = 48, kWords = 1300;
  std::vector<uint64_t> results[2];
  for (const bool pieces : {false, true}) {
    Machine m(pieces);
    std::minstd_rand random(1);
    auto below = [&](uint32_t n) { return uint32_t(random() >> 8) % n; };
    auto reg = [&] { return 14 + below(12); };
    uint32_t code = kCode;
    for (int function = 0; function < kFunctions; function++) {
      // One in three has no branch.
      const uint32_t kinds = function % 3 ? 8 : 4;
      std::vector<uint32_t> words;
      while (words.size() < kWords) {
        switch (below(kinds)) {
          case 0:
            words.push_back(Addi(reg(), reg(), int32_t(below(0x7FFF))));
            break;
          case 1:
            words.push_back(XForm(reg(), reg(), reg(), 266, below(2)));
            break;
          case 2:
            words.push_back(DForm(32, reg(), 31, int32_t(below(256) * 4)));
            break;
          case 3:
            words.push_back(DForm(36, reg(), 31, int32_t(below(256) * 4)));
            break;
          case 4:
            words.insert(words.end(),
                         {Cmplwi(6, reg(), below(0x7FFF)),
                          Bc(below(2) ? kIf : kIfNot, 24 + below(3), 12),
                          Addi(reg(), reg(), 1), Addi(reg(), reg(), 2)});
            break;
          case 5:
          case 6:
            words.insert(words.end(), {Branch(0, 8), Addi(reg(), reg(), 3)});
            break;
          default:
            // Copies up to eight words.
            words.insert(
                words.end(),
                {Addi(5, 0, int32_t(1 + below(8))), Mtctr(5),
                 Addi(3, 31, int32_t(below(256) * 4)),
                 Addi(4, 31, int32_t(below(256) * 4)), DForm(32, 6, 4, 0),
                 DForm(36, 6, 3, 0), Addi(4, 4, 4), Addi(3, 3, 4), Bdnz(-16)});
            break;
        }
      }
      words.push_back(kBlr);
      for (size_t i = 0; i < words.size(); i++) {
        m.Put(code + uint32_t(i) * 4, words[i]);
      }
      m.interp->CommitExecutableRange(code, code + uint32_t(words.size()) * 4);
      for (uint32_t i = 0; i < 0x1000; i += 4) {
        m.Write<uint32_t>(kData + i, i * 0x9E3779B1u);
      }
      for (int i = 3; i < 31; i++) {
        m.c->r[i] = i * 0x0123456789ABCDEFull;
      }
      m.c->r[31] = kData;
      REQUIRE(m.Run(code));
      auto& result = results[pieces];
      result.insert(result.end(), m.c->r, m.c->r + 32);
      for (uint32_t i = 0; i < 0x1000; i += 8) {
        result.push_back(m.Read<uint64_t>(kData + i));
      }
      code += uint32_t(words.size()) * 4;
    }
    REQUIRE(code <= kData);
    if (pieces) {
      const auto streams = StreamsOf(*m.interp);
      const ItemCount count = CountItems(streams);
      CHECK(streams.size() > 20 * 0x4000);
      CHECK(count.items > 20000);
      CHECK(count.across == 0);
    }
  }
  CHECK(results[0] == results[1]);
}

// A long copy lets other threads run in between, and goes on where it was.
TEST_CASE("PIECES_YIELD_IN_A_LOOP_THAT_MOVES_MEMORY", "[interp]") {
  const bool pieces = GENERATE(true, false);
  Machine m(pieces);
  constexpr uint32_t kFrom = 0x82100000, kTo = 0x82200000, kSize = 0x80000;
  REQUIRE(m.memory.LookupHeap(kFrom)->AllocFixed(
      kFrom, 0x200000, 0, kMemoryAllocationReserve | kMemoryAllocationCommit,
      kMemoryProtectRead | kMemoryProtectWrite));
  for (uint32_t i = 0; i < kSize; i += 4) {
    m.Write<uint32_t>(kFrom + i, i * 0x9E3779B1u);
  }
  m.Load(kCode, {DForm(33, 6, 4, 4), DForm(37, 6, 3, 4), Bdnz(-8), kBlr});
  m.c->r[3] = kTo - 4;
  m.c->r[4] = kFrom - 4;
  m.c->ctr = kSize / 4;
  static uint32_t yields, wrong;
  yields = wrong = 0;
  auto* saved = backend::preempt_yield_handler;
  backend::preempt_yield_handler = [](void* context) {
    auto* c = static_cast<PPCContext*>(context);
    // The registers belong to a round that has not begun.
    wrong += uint32_t(c->r[3]) - kTo != uint32_t(c->r[4]) - kFrom ||
             uint32_t(c->r[3]) + 4 + uint32_t(c->ctr) * 4 != kTo + kSize;
    if (++yields < 5) {
      __atomic_store_n(&c->preempt_requested, 1, __ATOMIC_RELAXED);
    }
  };
  __atomic_store_n(&m.c->preempt_requested, 1, __ATOMIC_RELAXED);
  const bool ran = m.Run();
  backend::preempt_yield_handler = saved;
  REQUIRE(ran);
  CHECK(yields == 5);
  // Without the pieces it may be in the middle of a round.
  CHECK((wrong == 0 || !pieces));
  CHECK(m.c->ctr == 0);
  CHECK(!std::memcmp(m.memory.TranslateVirtual(kFrom),
                     m.memory.TranslateVirtual(kTo), kSize));
}

// However its branches go, such a loop looks for a preemption every few rounds,
// or every 32 KB while it is copied as a block.
TEST_CASE("PIECES_LOOK_FOR_PREEMPTION_IN_LOOPS_THAT_MOVE_MEMORY", "[interp]") {
  constexpr uint32_t kFrom = 0x82100000, kTo = 0x82200000;
  constexpr uint32_t kLoad = DForm(58, 6, 4, 0), kStore = DForm(62, 6, 3, 0);
  constexpr uint32_t kNext = Addi(4, 4, 8), kNextTarget = Addi(3, 3, 8);
  constexpr uint32_t kDcbt = XForm(0, 0, 4, 278);
  // cr7 is equal in each round, or in none.
  constexpr uint32_t kSkip = Bc(kIf, 30, 8), kSkipNot = Bc(kIfNot, 30, 8);
  struct Case {
    const char* name;
    std::vector<uint32_t> round;  // Without the branch back.
    uint32_t rounds = 20000;
    uint32_t times = 1;
    bool overlap = false;
  };
  const Case cases[] = {
      {"no branch", {kLoad, kNext, kStore, kNextTarget}},
      {"not taken", {kSkipNot, kDcbt, kLoad, kNext, kStore, kNextTarget}},
      {"taken", {kSkip, kDcbt, kLoad, kNext, kStore, kNextTarget}},
      {"both taken",
       {kSkip, kDcbt, kLoad, kNext, kSkip, kDcbt, kStore, kNextTarget}},
      {"first taken",
       {kSkip, kDcbt, kLoad, kNext, kSkipNot, kDcbt, kStore, kNextTarget}},
      {"second taken",
       {kSkipNot, kDcbt, kLoad, kNext, kSkip, kDcbt, kStore, kNextTarget}},
      {"to the branch back", {kLoad, kNext, kStore, kNextTarget, kSkip, kDcbt}},
      {"over three",
       {kLoad, kNext, Bc(kIf, 30, 16), kDcbt, kDcbt, kDcbt, kStore,
        kNextTarget}},
      {"taken, overlapping",
       {kSkip, kDcbt, kLoad, kNext, kStore, kNextTarget},
       20000,
       1,
       true},
      {"taken, 3 rounds at a time",
       {kSkip, kDcbt, kLoad, kNext, kStore, kNextTarget},
       3,
       5000},
      {"taken, 40 rounds at a time",
       {kSkip, kDcbt, kLoad, kNext, kStore, kNextTarget},
       40,
       500},
  };
  const bool pieces = GENERATE(true, false);
  Machine m(pieces);
  REQUIRE(m.memory.LookupHeap(kFrom)->AllocFixed(
      kFrom, 0x200000, 0, kMemoryAllocationReserve | kMemoryAllocationCommit,
      kMemoryProtectRead | kMemoryProtectWrite));
  static uint32_t start, last, longest;
  auto* saved = backend::preempt_yield_handler;
  backend::preempt_yield_handler = [](void* context) {
    auto* c = static_cast<PPCContext*>(context);
    const uint32_t done = (uint32_t(c->r[3]) - start) / 8;
    longest = std::max(longest, done - last);
    last = done;
    __atomic_store_n(&c->preempt_requested, 1, __ATOMIC_RELAXED);
  };
  uint32_t code = kCode;
  for (const Case& test : cases) {
    std::vector<uint32_t> loop = test.round;
    loop.push_back(Bdnz(-int32_t(loop.size() * 4)));
    CAPTURE(pieces, test.name);
    CHECK(backend::FindBlockLoop({}, loop).has_value());
    std::vector<uint32_t> words = {Mtctr(9)};
    words.insert(words.end(), loop.begin(), loop.end());
    words.push_back(DForm(13, 10, 10, -1));  // addic. r10, r10, -1
    words.push_back(Bc(kIfNot, 2, -int32_t(words.size() * 4)));
    words.push_back(kBlr);
    for (size_t i = 0; i < words.size(); i++) {
      m.Put(code + uint32_t(i) * 4, words[i]);
    }
    m.interp->CommitExecutableRange(code, code + uint32_t(words.size()) * 4);
    start = kTo;
    last = longest = 0;
    m.c->r[3] = kTo;
    m.c->r[4] = test.overlap ? kTo - 16 : kFrom;
    m.c->r[9] = test.rounds;
    m.c->r[10] = test.times;
    m.c->cr7.cr7_2 = 1;
    __atomic_store_n(&m.c->preempt_requested, 1, __ATOMIC_RELAXED);
    const bool ran = m.Run(code);
    const uint32_t all = test.rounds * test.times;
    CHECK(ran);
    CHECK(uint32_t(m.c->r[3]) == kTo + all * 8);
    longest = std::max(longest, all - last);
    CHECK(longest <= (pieces && !test.overlap ? 0x8000 / 8 + 5 : 5));
    code += 0x400;
  }
  backend::preempt_yield_handler = saved;
  __atomic_store_n(&m.c->preempt_requested, 0, __ATOMIC_RELAXED);
}

TEST_CASE("PIECES_RESERVATIONS", "[interp]") {
  Machine m(GENERATE(true, false));
  const bool wide = GENERATE(false, true);
  const bool changed = GENERATE(false, true);
  constexpr uint32_t kNop = 0x60000000;
  m.Load(kCode, {
                    XForm(5, 0, 3, wide ? 84 : 20),       // ldarx, lwarx
                    changed ? DForm(36, 7, 3, 0) : kNop,  // stw r7, 0(r3)
                    Addi(6, 5, 1),
                    XForm(6, 0, 3, wide ? 214 : 150, 1),  // stdcx., stwcx.
                    kBlr,
                });
  m.Write<uint64_t>(kData, 0x1122334455667788);
  m.c->r[3] = kData;
  m.c->r[7] = 0xAABBCCDD;
  REQUIRE(m.Run());
  CHECK(m.c->r[5] == (wide ? 0x1122334455667788 : 0x11223344));
  CHECK(bool(m.c->cr0.cr0_eq) == !changed);
  CHECK(m.Read<uint64_t>(kData) == (changed ? 0xAABBCCDD55667788
                                    : wide  ? 0x1122334455667789
                                            : 0x1122334555667788));
  // There is no reservation any more.
  m.Load(kCode, {XForm(6, 0, 3, wide ? 214 : 150, 1), kBlr});
  REQUIRE(m.Run());
  CHECK_FALSE(bool(m.c->cr0.cr0_eq));
}

TEST_CASE("PIECES_DEVICE_ACCESSES", "[interp]") {
  const bool pieces = GENERATE(true, false);
  Machine m(pieces);
  Device device(m.memory);
  uint8_t bytes[sizeof(device.words)], expected[sizeof(device.words)],
      actual[sizeof(device.words)];
  for (size_t i = 0; i < sizeof(bytes); i++) {
    bytes[i] = uint8_t(0x81 + i * 7);
  }
  constexpr uint64_t kStored = 0x0123456789ABCDEF;
  struct Access {
    const char* name;
    uint32_t word;  // Of register 5 at r3 + r4.
    uint32_t size;
    char kind;  // x: zero extended, s: sign extended, r: reversed, f, d.
    bool stores;
  };
  static constexpr Access kAccesses[] = {
      {"lbzx", XForm(5, 3, 4, 87), 1, 'x', false},
      {"lhzx", XForm(5, 3, 4, 279), 2, 'x', false},
      {"lhax", XForm(5, 3, 4, 343), 2, 's', false},
      {"lwzx", XForm(5, 3, 4, 23), 4, 'x', false},
      {"lwax", XForm(5, 3, 4, 341), 4, 's', false},
      {"ldx", XForm(5, 3, 4, 21), 8, 'x', false},
      {"lhbrx", XForm(5, 3, 4, 790), 2, 'r', false},
      {"lwbrx", XForm(5, 3, 4, 534), 4, 'r', false},
      {"ldbrx", XForm(5, 3, 4, 532), 8, 'r', false},
      {"lfsx", XForm(5, 3, 4, 535), 4, 'f', false},
      {"lfdx", XForm(5, 3, 4, 599), 8, 'd', false},
      {"stbx", XForm(5, 3, 4, 215), 1, 'x', true},
      {"sthx", XForm(5, 3, 4, 407), 2, 'x', true},
      {"stwx", XForm(5, 3, 4, 151), 4, 'x', true},
      {"stdx", XForm(5, 3, 4, 149), 8, 'x', true},
      {"sthbrx", XForm(5, 3, 4, 918), 2, 'r', true},
      {"stwbrx", XForm(5, 3, 4, 662), 4, 'r', true},
      {"stdbrx", XForm(5, 3, 4, 660), 8, 'r', true},
      {"stfsx", XForm(5, 3, 4, 663), 4, 'f', true},
      {"stfdx", XForm(5, 3, 4, 727), 8, 'd', true},
  };
  for (const Access& access : kAccesses) {
    m.Load(kCode, {access.word, kBlr});
    for (uint32_t offset = 0; offset < 12; offset++) {
      if (!pieces && access.size == 4 && (offset & 3)) {
        // The interpreter hands the address of a word to the device as it is.
        continue;
      }
      INFO(access.name << " at " << offset << ", pieces " << pieces);
      device.Set(bytes);
      std::memcpy(expected, bytes, sizeof(bytes));
      m.c->r[3] = Device::kBase;
      m.c->r[4] = offset;
      m.c->r[5] = kStored;
      m.c->f[5] = access.kind == 'f' ? -1.25 : std::bit_cast<double>(kStored);
      if (access.stores) {
        const uint64_t value =
            access.kind == 'f' ? std::bit_cast<uint32_t>(-1.25f) : kStored;
        for (uint32_t i = 0; i < access.size; i++) {
          const uint32_t shift =
              access.kind == 'r' ? i * 8 : (access.size - 1 - i) * 8;
          expected[offset + i] = uint8_t(value >> shift);
        }
      }
      REQUIRE(m.Run());
      device.Get(actual);
      CHECK(!std::memcmp(actual, expected, sizeof(actual)));
      if (!access.stores) {
        uint64_t value = 0;
        for (uint32_t i = 0; i < access.size; i++) {
          const uint32_t shift =
              access.kind == 'r' ? i * 8 : (access.size - 1 - i) * 8;
          value |= uint64_t(bytes[offset + i]) << shift;
        }
        const uint32_t unused = 64 - access.size * 8;
        if (access.kind == 's') {
          value = uint64_t(int64_t(value << unused) >> unused);
        }
        if (access.kind == 'f') {
          CHECK(m.c->f[5] == double(std::bit_cast<float>(uint32_t(value))));
        } else if (access.kind == 'd') {
          CHECK(std::bit_cast<uint64_t>(m.c->f[5]) == value);
        } else {
          CHECK(m.c->r[5] == value);
        }
      }
    }
  }
  CHECK_FALSE(device.wrong_address);
}

// Neighbours that are loaded and stored together.
TEST_CASE("PIECES_JOINED_DEVICE_ACCESSES", "[interp]") {
  Machine m(GENERATE(true, false));
  Device device(m.memory);
  for (uint32_t i = 0; i < 4; i++) {
    device.words[i] = 0x11111111 * (i + 1);
  }
  m.Load(kCode, {
                    DForm(32, 5, 3, 0),   // lwz r5, 0(r3)
                    DForm(32, 6, 3, 4),   // lwz r6, 4(r3)
                    DForm(58, 7, 3, 8),   // ld r7, 8(r3)
                    DForm(36, 5, 3, 16),  // stw r5, 16(r3)
                    DForm(36, 6, 3, 20),  // stw r6, 20(r3)
                    DForm(62, 7, 3, 24),  // std r7, 24(r3)
                    kBlr,
                });
  m.c->r[3] = Device::kBase;
  REQUIRE(m.Run());
  CHECK(m.c->r[5] == 0x11111111);
  CHECK(m.c->r[6] == 0x22222222);
  CHECK(m.c->r[7] == 0x3333333344444444);
  CHECK(std::equal(device.words, device.words + 4, device.words + 4));
  CHECK_FALSE(device.wrong_address);
}

#endif  // XE_ARCH_ARM64
