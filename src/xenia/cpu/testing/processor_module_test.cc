/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/cpu/testing/util.h"

#include <algorithm>
#include <bit>
#include <cmath>

#include "xenia/base/memory.h"
#if XE_ARCH_ARM64
#include "xenia/cpu/backend/interpreter_backend.h"
#include "xenia/cpu/raw_module.h"

DECLARE_bool(interp_pieces);
#endif
#include "xenia/cpu/backend/interpreter_imports.h"

using namespace xe;
using namespace xe::cpu;
using namespace xe::cpu::testing;

TEST_CASE("REMOVE_MODULE_KEEPS_MODULE_WITH_SAME_NAME", "[processor]") {
  auto memory = std::make_unique<Memory>();
  memory->Initialize();
  auto processor = std::make_unique<Processor>(memory.get(), nullptr);
  processor->Setup(CreateBackend());
  auto add = [&] {
    auto module = std::make_unique<TestModule>(
        processor.get(), "Patched", [](uint32_t) { return false; },
        [](hir::HIRBuilder&) { return false; });
    Module* added = module.get();
    REQUIRE(processor->AddModule(std::move(module)));
    return added;
  };
  Module* kept = add();
  Module* removed = add();
  processor->RemoveModule(removed);
  auto modules = processor->GetModules();
  CHECK(std::ranges::find(modules, kept) != modules.end());
  CHECK(std::ranges::find(modules, removed) == modules.end());
}

TEST_CASE("Interpreter import lookups track removed code", "[processor]") {
  backend::InterpreterImports cache;
  constexpr uint32_t pc = 0x82000100;
  auto handler = +[](ppc::PPCContext*, xe::kernel::KernelState*) {};
  CHECK_FALSE(cache.Lookup(pc));
  const auto before = cache.Epoch();
  cache.Remember(pc, before, handler);
  CHECK(cache.Lookup(pc) == handler);
  CHECK_FALSE(cache.Lookup(pc + 4));

  EntryTable table;
  table.Delete(pc);
  CHECK_FALSE(cache.Lookup(pc));
  cache.Remember(pc, before, handler);
  CHECK_FALSE(cache.Lookup(pc));

  Entry* entry = nullptr;
  REQUIRE(table.GetOrCreate(pc, &entry) == Entry::STATUS_NEW);
  table.MarkReady(entry, nullptr, pc + 4);
  cache.Remember(pc, cache.Epoch(), handler);
  CHECK(cache.Lookup(pc) == handler);
  table.DeleteRange(pc + 4, pc + 4);
  CHECK_FALSE(cache.Lookup(pc));
}

#if XE_ARCH_ARM64
TEST_CASE("Interpreter blocks check live code and precise exits",
          "[processor][interp]") {
  auto memory = std::make_unique<Memory>();
  REQUIRE(memory->Initialize());
  auto processor = std::make_unique<Processor>(memory.get(), nullptr);
  auto engine = std::make_unique<backend::InterpreterBackend>();
  auto* interp = engine.get();
  // The blocks read the code each time they run and stop at any return address.
  // The pieces, like the JIT, are told about changed code and return where a
  // branch goes: see interpreter_pieces_test.cc.
  const bool pieces = cvars::interp_pieces;
  cvars::interp_pieces = false;
  const bool ready = processor->Setup(std::move(engine));
  cvars::interp_pieces = pieces;
  REQUIRE(ready);
  ThreadState thread(processor.get(), 0x100);
  auto* ctx = thread.context();
  constexpr uint32_t pc = 0x82000000;
  REQUIRE(memory->LookupHeap(pc)->AllocFixed(
      pc, 0x50000, 0, kMemoryAllocationReserve | kMemoryAllocationCommit,
      kMemoryProtectRead | kMemoryProtectWrite));
  auto put = [&](uint32_t addr, uint32_t word) {
    xe::store_and_swap<uint32_t>(memory->TranslateVirtual(addr), word);
  };
  auto addi = [](uint32_t d, uint32_t a, int16_t imm) {
    return (14u << 26) | (d << 21) | (a << 16) | uint16_t(imm);
  };
  auto sequence = [&](uint32_t addr, int16_t step) {
    put(addr, addi(3, 0, 1));
    put(addr + 4, addi(4, 3, step));
    put(addr + 8, addi(5, 4, -1));
    put(addr + 12, addi(6, 5, 1));
  };

  SECTION("only declared externs may return without a handler") {
    auto module = std::make_unique<RawModule>(processor.get());
    module->SetAddressRange(pc, 16);
    Function* function = nullptr;
    REQUIRE(module->DeclareFunction(pc, &function) == Symbol::Status::kNew);
    auto* guest = static_cast<GuestFunction*>(function);
    guest->set_end_address(pc + 4);
    guest->set_status(Symbol::Status::kDefined);
    REQUIRE(processor->AddModule(std::move(module)));
    put(pc, 0x44000042);      // sc 2
    put(pc + 4, 0x4e800020);  // blr
    ctx->lr = pc + 12;
    ctx->r[3] = 42;
    REQUIRE_FALSE(interp->Execute(ctx, pc, pc + 12));

    guest->SetupExtern(nullptr);
    REQUIRE(interp->Execute(ctx, pc, pc + 12));
    CHECK(ctx->r[3] == 42);
    guest->SetupExtern(
        [](ppc::PPCContext* c, xe::kernel::KernelState*) { ++c->r[3]; });
    REQUIRE(interp->Execute(ctx, pc, pc + 12));
    CHECK(ctx->r[3] == 43);
    guest->SetupExtern(nullptr);
    REQUIRE(interp->Execute(ctx, pc, pc + 12));
    CHECK(ctx->r[3] == 43);
  }

  SECTION("patches and same-index blocks cannot execute stale operands") {
    sequence(pc, 8);
    REQUIRE(interp->Execute(ctx, pc, pc + 16));
    CHECK(ctx->r[6] == 9);
    put(pc + 8, addi(5, 4, 17));
    REQUIRE(interp->Execute(ctx, pc, pc + 16));
    CHECK(ctx->r[6] == 27);
    for (uint32_t other : {pc + 16384, pc + 262144}) {
      sequence(other, 13);
      REQUIRE(interp->Execute(ctx, other, other + 16));
      CHECK(ctx->r[6] == 14);
      REQUIRE(interp->Execute(ctx, pc, pc + 16));
      CHECK(ctx->r[6] == 27);
    }
  }

  SECTION("an earlier return stops inside a previously decoded block") {
    sequence(pc, 10);
    REQUIRE(interp->Execute(ctx, pc, pc + 16));
    ctx->r[5] = ctx->r[6] = 99;
    REQUIRE(interp->Execute(ctx, pc, pc + 8));
    CHECK(ctx->r[4] == 11);
    CHECK(ctx->r[5] == 99);
    CHECK(ctx->r[6] == 99);
    // Register zero is a literal base for addi, even after a write to r0.
    put(pc, addi(0, 0, -9));
    put(pc + 4, addi(4, 0, -1));
    REQUIRE(interp->Execute(ctx, pc, pc + 16));
    CHECK(ctx->r[4] == UINT64_MAX);
    CHECK(ctx->r[6] == UINT64_MAX);
  }

  SECTION(
      "a linked comparison observes either successor and a changed target") {
    put(pc, addi(4, 3, 1));
    put(pc + 4, addi(5, 4, 1));
    put(pc + 8, 0x2c050003);   // cmpwi r5, 3
    put(pc + 12, 0x41820008);  // beq +8
    put(pc + 16, addi(6, 0, 1));
    put(pc + 20, addi(6, 6, 1));
    for (unsigned i = 0; i < 4; ++i) {
      ctx->r[3] = i & 1;
      ctx->r[6] = 10;
      REQUIRE(interp->Execute(ctx, pc, pc + 24));
      CHECK(ctx->r[6] == ((i & 1) ? 11 : 2));
      CHECK(ctx->cr0.cr0_eq == (i & 1));
    }
    put(pc + 12, 0x4182000c);  // beq +12 to the sentinel
    ctx->r[6] = 10;
    REQUIRE(interp->Execute(ctx, pc, pc + 24));
    CHECK(ctx->r[6] == 10);
    // A backwards branch must evaluate the comparison after each update.
    put(pc, addi(3, 3, 1));
    put(pc + 4, addi(5, 3, 0));
    put(pc + 12, 0x4180fff4);  // blt -12
    ctx->r[3] = 0;
    REQUIRE(interp->Execute(ctx, pc, pc + 16));
    CHECK(ctx->r[3] == 3);
  }

  SECTION("a fused counted branch observes CTR and a patched call target") {
    ctx->r[4] = 1;
    ctx->ctr = 0x100000003ull;
    put(pc, addi(4, 4, 2));
    put(pc + 4, 0x4200fffc);  // bdnz -4
    REQUIRE(interp->Execute(ctx, pc, pc + 8));
    CHECK(ctx->r[4] == 7);
    CHECK(ctx->ctr == 0x100000000ull);
    // Let a new head select the direct branch pair.
    put(pc, addi(4, 4, 3));
    put(pc + 4, 0x4800000d);  // bl +12
    put(pc + 8, addi(4, 4, 20));
    put(pc + 12, addi(4, 4, 1));
    REQUIRE(interp->Execute(ctx, pc, pc + 16));
    CHECK(ctx->lr == pc + 8);
    CHECK(ctx->r[4] == 10);
    put(pc + 4, 0x48000008);  // b +8
    REQUIRE(interp->Execute(ctx, pc, pc + 16));
    CHECK(ctx->r[4] == 14);
    put(pc + 4, addi(4, 4, -4));
    REQUIRE(interp->Execute(ctx, pc, pc + 8));
    CHECK(ctx->r[4] == 13);
  }

  SECTION("a load and register comparison recheck width, sign and exits") {
    ctx->r[3] = pc + 128;
    ctx->r[5] = 7;
    put(pc + 128, 0xffffffff);
    put(pc, 0x80830000);      // lwz r4,0(r3)
    put(pc + 4, 0x7c042800);  // cmpw r4,r5
    put(pc + 8, 0x41800008);  // blt +8
    put(pc + 12, addi(6, 6, 1));
    ctx->r[6] = 0;
    REQUIRE(interp->Execute(ctx, pc, pc + 16));
    CHECK(ctx->r[6] == 0);
    put(pc + 4, 0x7c042840);  // cmplw r4,r5
    REQUIRE(interp->Execute(ctx, pc, pc + 16));
    CHECK(ctx->r[6] == 1);
    put(pc + 4, 0x7c242800);  // cmpd r4,r5
    REQUIRE(interp->Execute(ctx, pc, pc + 16));
    CHECK(ctx->r[6] == 2);
    put(pc + 4, 0x7c8803a6);  // mtlr r4
    put(pc + 8, 0x4e800020);  // blr
    put(pc + 128, pc + 16);
    ctx->lr = 0;
    REQUIRE(interp->Execute(ctx, pc, pc + 4));
    CHECK(ctx->lr == 0);
    REQUIRE(interp->Execute(ctx, pc, pc + 8));
    CHECK(ctx->lr == pc + 16);
    REQUIRE(interp->Execute(ctx, pc, pc + 16));
    CHECK(ctx->r[6] == 2);
    put(pc + 8, addi(6, 6, 2));
    REQUIRE(interp->Execute(ctx, pc, pc + 16));
    CHECK(ctx->r[6] == 5);
  }

  SECTION("a store can overwrite its own paired return") {
    ctx->r[4] = pc + 128;
    ctx->r[3] = addi(7, 0, 42);
    ctx->r[7] = 0;
    ctx->lr = pc + 8;
    put(pc, 0x90640000);      // stw r3,0(r4)
    put(pc + 4, 0x4e800020);  // blr
    REQUIRE(interp->Execute(ctx, pc, pc + 8));
    CHECK(ctx->r[7] == 0);
    ctx->r[4] = pc + 4;
    REQUIRE(interp->Execute(ctx, pc, pc + 8));
    CHECK(ctx->r[7] == 42);
  }

  SECTION("recorded OR and carry additions preserve CR0 at branch exits") {
    put(pc, 0x7c642b79);      // or. r4,r3,r5
    put(pc + 4, 0x41820008);  // beq +8
    put(pc + 8, addi(6, 0, 1));
    ctx->xer_so = 1;
    for (uint32_t bits : {0u, 1u, 0x80000000u, 0xffffffffu}) {
      ctx->r[3] = 0x100000000ull;
      ctx->r[5] = bits;
      ctx->r[6] = 0;
      REQUIRE(interp->Execute(ctx, pc, pc + 12));
      CHECK(ctx->r[4] == (0x100000000ull | bits));
      CHECK(ctx->r[6] == uint64_t(bits != 0));
      CHECK(ctx->cr0.cr0_eq == (bits == 0));
      CHECK(ctx->cr0.cr0_lt == (int32_t(bits) < 0));
      CHECK(ctx->cr0.cr0_gt == (int32_t(bits) > 0));
      CHECK(ctx->cr0.cr0_so == 1);
    }
    // The fallthrough changes after the hot path is installed.
    put(pc + 4, 0x41800008);  // blt +8
    ctx->r[6] = 0;
    REQUIRE(interp->Execute(ctx, pc, pc + 12));
    CHECK(ctx->r[6] == 0);
    put(pc, 0x34a4ffff);  // addic. r5,r4,-1
    for (uint32_t value : {0u, 1u, 2u}) {
      ctx->r[4] = value;
      ctx->r[6] = 0;
      REQUIRE(interp->Execute(ctx, pc, pc + 12));
      CHECK(ctx->r[5] == uint64_t(value) - 1);
      CHECK(ctx->r[6] == uint64_t(value != 0));
      CHECK(ctx->xer_ca == (value != 0));
      CHECK(ctx->cr0.cr0_eq == (value == 1));
    }
    REQUIRE(interp->Execute(ctx, pc, pc + 4));
    CHECK(ctx->r[5] == 1);
  }

  SECTION("signed indexed loads honor a zero base and aliased index") {
    put(pc, 0x7c8022ae);  // lhax r4,0,r4
    put(pc + 64, 0x80017fff);
    ctx->r[0] = 16;
    for (uint32_t offset : {0u, 2u, 0u}) {
      ctx->r[4] = pc + 64 + offset;
      REQUIRE(interp->Execute(ctx, pc, pc + 4));
      CHECK(ctx->r[4] == (offset ? 0x7fffull : 0xffffffffffff8001ull));
    }
    put(pc, 0x7c842aae);  // lhax r4,r4,r5
    ctx->r[4] = pc + 64;
    ctx->r[5] = 2;
    REQUIRE(interp->Execute(ctx, pc, pc + 4));
    CHECK(ctx->r[4] == 0x7fffull);
  }

  SECTION("two loads and a floating-point test revalidate both exits") {
    ctx->r[4] = pc + 128;
    put(pc, 0xc0240000);       // lfs f1,0(r4)
    put(pc + 4, 0xc0440004);   // lfs f2,4(r4)
    put(pc + 8, 0xfc011000);   // fcmpu cr0,f1,f2
    put(pc + 12, 0x41800008);  // blt +8
    put(pc + 16, addi(8, 8, 10));
    put(pc + 20, addi(8, 8, 1));
    put(pc + 128, std::bit_cast<uint32_t>(1.0f));
    for (float input : {2.0f, -2.0f, 2.0f}) {
      put(pc + 132, std::bit_cast<uint32_t>(input));
      ctx->r[8] = 0;
      REQUIRE(interp->Execute(ctx, pc, pc + 24));
      CHECK(ctx->r[8] == (input > 1 ? 1 : 11));
    }
    put(pc + 20, addi(8, 8, 2));
    REQUIRE(interp->Execute(ctx, pc, pc + 24));
    CHECK(ctx->r[8] == 3);
    put(pc + 4, 0xc0240004);  // second load replaces the first
    ctx->f[2] = -10.0;
    REQUIRE(interp->Execute(ctx, pc, pc + 24));
    CHECK(ctx->f[1] == 2.0);
    CHECK(ctx->r[8] == 15);
    ctx->cr0.value = 0;
    REQUIRE(interp->Execute(ctx, pc, pc + 8));
    CHECK(ctx->cr0.value == 0);
  }

  SECTION("mixed arithmetic takes either exit and rechecks the link") {
    put(pc, 0xec6100b2);  // fmuls f3,f1,f2
    put(pc + 4, addi(7, 6, 1));
    put(pc + 8, 0x2c070003);   // cmpwi r7,3
    put(pc + 12, 0x4182000c);  // beq +12
    put(pc + 16, addi(8, 7, 4));
    put(pc + 20, 0xec8300b2);  // fmuls f4,f3,f2
    put(pc + 24, addi(9, 8, 1));
    put(pc + 28, addi(10, 9, 1));
    ctx->f[1] = 1.5;
    ctx->f[2] = 2.0;
    ctx->xer_so = 1;
    for (int i = 0; i < 4; ++i) {
      bool taken = (i & 1) != 0;
      ctx->r[6] = taken ? 2 : 3;
      ctx->r[8] = 12;
      ctx->f[4] = -7.0;
      ctx->fpscr_summary = 8;
      REQUIRE(interp->Execute(ctx, pc, pc + 32));
      CHECK(ctx->cr0.cr0_eq == taken);
      CHECK(ctx->cr0.cr0_so == 1);
      CHECK(ctx->fpscr_summary == 0);
      CHECK(ctx->f[3] == 3.0);
      CHECK(ctx->f[4] == (taken ? -7.0 : 6.0));
      CHECK(ctx->r[10] == (taken ? 14 : 10));
    }
    put(pc + 24, addi(9, 8, -2));
    REQUIRE(interp->Execute(ctx, pc, pc + 32));
    CHECK(ctx->r[10] == 11);
    put(pc + 12, 0x41820014);  // beq to the return address
    ctx->r[10] = 0;
    REQUIRE(interp->Execute(ctx, pc, pc + 32));
    CHECK(ctx->r[10] == 0);
    ctx->cr0.cr0_eq = 0;
    REQUIRE(interp->Execute(ctx, pc, pc + 8));
    CHECK(ctx->cr0.cr0_eq == 0);
  }

  SECTION("forwarded addresses survive updates and literal zero bases") {
    constexpr uint32_t data = 0x30000000;
    REQUIRE(memory->LookupHeap(data)->AllocFixed(
        data, 0x4000, 0, kMemoryAllocationReserve | kMemoryAllocationCommit,
        kMemoryProtectRead | kMemoryProtectWrite));
    put(data, std::bit_cast<uint32_t>(1.0f));
    put(data + 4, std::bit_cast<uint32_t>(2.0f));
    put(pc, 0xec6100b2);  // fmuls f3,f1,f2
    put(pc + 4, addi(5, 4, 0));
    put(pc + 8, 0xc4850004);   // lfsu f4,4(r5)
    put(pc + 12, 0x80c50000);  // lwz r6,0(r5)
    put(pc + 16, addi(7, 6, 1));
    put(pc + 20, addi(0, 7, 0));
    put(pc + 24, addi(8, 0, -8));
    put(pc + 28, addi(9, 8, 2));
    put(pc + 32, 0xec8400f2);  // fmuls f4,f4,f3
    put(pc + 36, 0xd0850004);  // stfs f4,4(r5)
    put(pc + 40, addi(6, 5, 4));
    put(pc + 44, 0xc0a60000);  // lfs f5,0(r6)
    ctx->r[4] = data;
    ctx->f[1] = 2.0;
    ctx->f[2] = 3.0;
    for (int pass = 0; pass < 2; ++pass) {
      REQUIRE(interp->Execute(ctx, pc, pc + 48));
      CHECK(ctx->r[5] == data + 4);
      CHECK(ctx->r[7] == 0x40000001);
      CHECK(ctx->r[9] == uint64_t(-6));
      CHECK(ctx->f[5] == 12.0);
    }
  }

  SECTION("non-record fused subtract preserves cancellation and NaN signs") {
    ctx->f[1] = ctx->f[2] = ctx->f[3] = 1.0;
    put(pc, 0xec8110f8);      // fmsubs f4,f1,f3,f2
    put(pc + 4, 0xeca110fc);  // fnmsubs f5,f1,f3,f2
    put(pc + 8, 0xecc110fe);  // fnmadds f6,f1,f3,f2
    REQUIRE(interp->Execute(ctx, pc, pc + 12));
    CHECK(std::bit_cast<uint64_t>(ctx->f[4]) == 0);
    CHECK(std::bit_cast<uint64_t>(ctx->f[5]) == 0x8000000000000000ull);
    CHECK(ctx->f[6] == -2.0);
    ctx->f[1] = std::bit_cast<double>(0xfff8000000000042ull);
    REQUIRE(interp->Execute(ctx, pc, pc + 12));
    CHECK(std::bit_cast<uint64_t>(ctx->f[5]) == 0xfff8000000000042ull);
  }

  SECTION("VMX permutation and selection handle aliased destinations") {
    for (unsigned i = 0; i < 16; ++i) {
      ctx->v[1].u8[i] = uint8_t(i);
      ctx->v[2].u8[i] = uint8_t(i + 16);
      ctx->v[3].u8[i] = uint8_t(0xe0 | (2 * i));
      ctx->v[4].u8[i] = 0xf0;
    }
    put(pc, 0x102110eb);      // vperm v1,v1,v2,v3
    put(pc + 4, 0x1041112a);  // vsel v2,v1,v2,v4
    REQUIRE(interp->Execute(ctx, pc, pc + 8));
    for (unsigned i = 0; i < 16; ++i) {
      CHECK(ctx->v[1].u8[i] == ((2 * i) ^ 3));
      CHECK(ctx->v[2].u8[i] == (16 | (((2 * i) ^ 3) & 15)));
    }
  }

  SECTION("vector comparison uses live denormal mode and updates CR6") {
    put(pc, 0x186114ca);  // vcmpgefp128. v67,v65,v66
    for (unsigned i = 0; i < 4; ++i) {
      ctx->v[65].u32[i] = 0x80000001u;
      ctx->v[66].u32[i] = 0;
    }
    for (uint32_t mode : {0u, 0x10000u, 0u}) {
      ctx->vscr_vec.u32[3] = mode;
      REQUIRE(interp->Execute(ctx, pc, pc + 4));
      CHECK(ctx->v[67].u32[0] == (mode ? UINT32_MAX : 0u));
      CHECK(ctx->cr6.cr6_all_equal == bool(mode));
      CHECK(ctx->cr6.cr6_none_equal == !mode);
    }
    ctx->v[65].u32[0] = 0x7fc00123u;
    ctx->v[65].f32[1] = 1.0f;
    REQUIRE(interp->Execute(ctx, pc, pc + 4));
    CHECK(ctx->v[67].u32[0] == 0u);
    CHECK(ctx->v[67].u32[1] == UINT32_MAX);
    CHECK(ctx->cr6.value == 0);
  }

  SECTION("VMX128 rotate and insert reads aliased lanes before writing") {
    constexpr unsigned reg = 71;
    auto vmx = [](unsigned d, unsigned a, unsigned b, unsigned form) {
      return 0x18000000u | ((d & 31) << 21) | (a << 16) | ((b & 31) << 11) |
             ((d >> 5) << 2) | (b >> 5) | form;
    };
    for (unsigned shift = 0; shift < 4; ++shift) {
      for (unsigned mask = 0; mask < 16; ++mask) {
        for (unsigned i = 0; i < 4; ++i) {
          ctx->v[reg].u32[i] = i + 17;
        }
        put(pc, vmx(reg, mask, reg, 0x710 | (shift << 6)));
        REQUIRE(interp->Execute(ctx, pc, pc + 4));
        for (unsigned i = 0; i < 4; ++i) {
          auto lane = (mask & (8 >> i)) ? (i + shift) & 3 : i;
          CHECK(ctx->v[reg].u32[i] == lane + 17);
        }
      }
    }
    // Signed conversion uses an exact power of two, clamps overflows,
    // and converts NaN to zero without setting the sticky saturation bit.
    put(pc, vmx(reg, 1, reg, 0x230));
    ctx->vscr_sat = 0;
    auto& lanes = ctx->v[reg];
    lanes.u32[0] = 0x7fc00042;
    lanes.f32[1] = -1.75f;
    lanes.f32[2] = -0x1p30f;
    lanes.f32[3] = 1.75f;
    REQUIRE(interp->Execute(ctx, pc, pc + 4));
    CHECK(lanes.i32[0] == 0);
    CHECK(lanes.i32[1] == -3);
    CHECK(lanes.i32[2] == INT32_MIN);
    CHECK(lanes.i32[3] == 3);
    CHECK(ctx->vscr_sat == 0);
    lanes.f32[1] = 0x1p30f;
    REQUIRE(interp->Execute(ctx, pc, pc + 4));
    CHECK(lanes.i32[1] == INT32_MAX);
    CHECK(ctx->vscr_sat == 1);
  }

  SECTION("both vector store fragments preserve their untouched bytes") {
    constexpr uint32_t data = 0x30000000;
    REQUIRE(memory->LookupHeap(data)->AllocFixed(
        data, 0x4000, 0, kMemoryAllocationReserve | kMemoryAllocationCommit,
        kMemoryProtectRead | kMemoryProtectWrite));
    auto bytes = memory->TranslateVirtual(data);
    put(pc, 0x7c232d0e);      // stvlx v1,r3,r5
    put(pc + 4, 0x7c242d4e);  // stvrx v1,r4,r5
    ctx->r[3] = data;
    ctx->r[4] = data + 16;
    for (unsigned i = 0; i < 16; ++i) {
      ctx->v[1].u8[i ^ 3] = uint8_t(i);
    }
    for (unsigned off = 0; off < 16; ++off) {
      std::fill_n(bytes, 32, 0xff);
      ctx->r[5] = off;
      REQUIRE(interp->Execute(ctx, pc, pc + 8));
      for (unsigned i = 0; i < 32; ++i) {
        CHECK(bytes[i] == (i >= off && i < off + 16 ? i - off : 0xffu));
      }
    }
  }

  SECTION("scalar floating-point groups respect counted exits and live code") {
    constexpr uint32_t data = 0x30000000;
    REQUIRE(memory->LookupHeap(data)->AllocFixed(
        data, 0x4000, 0, kMemoryAllocationReserve | kMemoryAllocationCommit,
        kMemoryProtectRead | kMemoryProtectWrite));
    auto move = [&](uint32_t at, uint32_t op, uint32_t dest, uint32_t addr) {
      put(at, (op << 26) | (dest << 21) | (addr << 16) | 4);
    };
    auto mul = [&](uint32_t at, uint32_t dest, uint32_t x, uint32_t y) {
      put(at, 0xec000032 | (dest << 21) | (x << 16) | (y << 6));
    };
    auto reset = [&] {
      for (uint32_t i = 0; i < 12; ++i) {
        put(data + i * 4, std::bit_cast<uint32_t>(float(i + 1)));
      }
      ctx->f[1] = 2.0;
      ctx->f[2] = 0.5;
      ctx->r[3] = data - 4;
      ctx->r[4] = data;
      ctx->r[5] = 0;
      ctx->ctr = 0x100000003ull;
    };
    auto read = [&](unsigned i) {
      return std::bit_cast<float>(
          xe::load_and_swap<uint32_t>(memory->TranslateVirtual(data + 4 * i)));
    };
    // Overlap source and destination by one float. Each subsequent load
    // must see the store from the previous step, including across back edges.
    mul(pc, 6, 1, 2);
    for (unsigned i = 0; i < 3; ++i) {
      uint32_t at = pc + 4 + i * 12;
      move(at, 49, 7, 3);  // lfsu
      mul(at + 4, 8, 7, 1);
      move(at + 8, 53, 8, 4);  // stfsu
    }
    put(pc + 40, addi(5, 5, 1));
    mul(pc + 44, 9, 8, 2);
    put(pc + 48, 0x4200ffd0);  // bdnz -48
    for (int repeat = 0; repeat < 3; ++repeat) {
      reset();
      REQUIRE(interp->Execute(ctx, pc, pc + 52));
      CHECK(ctx->ctr == 0x100000000ull);
      CHECK(ctx->r[5] == 3);
      CHECK(ctx->f[9] == 256.0);
      CHECK(read(9) == 512.0f);
    }
    reset();
    REQUIRE(interp->Execute(ctx, pc, pc + 20));
    CHECK(read(1) == 2.0f);
    CHECK(read(2) == 3.0f);
    CHECK(ctx->r[3] == data + 4);
    CHECK(ctx->r[4] == data + 4);
    CHECK(ctx->ctr == 0x100000003ull);
    reset();
    mul(pc + 20, 8, 7, 2);
    REQUIRE(interp->Execute(ctx, pc, pc + 52));
    CHECK(read(2) == 1.0f);
    CHECK(read(9) == 8.0f);
    // A live double outside the single range needs the scalar FPSCR path.
    reset();
    ctx->f[2] = 0x1p-160;
    REQUIRE(interp->Execute(ctx, pc, pc + 52));
    CHECK(std::isnan(ctx->f[6]));
    CHECK(ctx->r[5] == 3);
  }

  SECTION("decoded scalar inputs expire when an address base changes") {
    constexpr uint32_t data = 0x30000000;
    REQUIRE(memory->LookupHeap(data)->AllocFixed(
        data, 0x4000, 0, kMemoryAllocationReserve | kMemoryAllocationCommit,
        kMemoryProtectRead | kMemoryProtectWrite));
    // Two integer operations establish a region. Then each pair loads a
    // pointer from r4 and uses it immediately, with r4 shared across pairs.
    put(pc, (7u << 26) | (4 << 21) | (7 << 16) | 4);  // mulli r4, r7, 4
    put(pc + 4, addi(8, 8, 1));
    ctx->r[7] = data / 4;
    ctx->r[8] = 0;
    for (uint32_t i = 0; i < 4; ++i) {
      put(data + i * 4, data + 0x100 + i * 4);
      put(data + 0x100 + i * 4, std::bit_cast<uint32_t>(float(i + 1)));
      put(pc + 8 + i * 8, 0x80640000 | (i * 4));  // lwz r3, offset(r4)
      put(pc + 12 + i * 8, 0xc0030000 | ((i + 1) << 21));
    }
    put(pc + 40, addi(9, 3, 4));
    put(pc + 44, addi(10, 9, 4));
    for (int pass = 0; pass < 3; ++pass) {
      REQUIRE(interp->Execute(ctx, pc, pc + 48));
      CHECK(ctx->f[1] == 1.0);
      CHECK(ctx->f[2] == 2.0);
      CHECK(ctx->f[3] == 3.0);
      CHECK(ctx->f[4] == 4.0);
      CHECK(ctx->r[10] == data + 0x114);
    }
    // Rewrite only the middle pair to replace the old live-in r4. The
    // following loads must look through the new base, even after a rejoin.
    put(pc + 16, 0x80840004);  // lwz r4, 4(r4)
    put(pc + 20, 0xc0440000);  // lfs f2, 0(r4)
    put(data + 0x10c, data + 0x100);
    put(data + 0x110, data + 0x108);
    for (int pass = 0; pass < 3; ++pass) {
      REQUIRE(interp->Execute(ctx, pc, pc + 48));
      CHECK(ctx->r[4] == data + 0x104);
      CHECK(ctx->f[2] == 2.0);
      CHECK(ctx->f[3] == 1.0);
      CHECK(ctx->f[4] == 3.0);
      CHECK(ctx->r[10] == data + 0x110);
    }
    ctx->f[3] = -1.0;
    REQUIRE(interp->Execute(ctx, pc, pc + 24));
    CHECK(ctx->f[3] == -1.0);
    CHECK(ctx->r[8] == 7);
  }

  SECTION("a store can modify a later instruction in a floating-point group") {
    ctx->f[1] = 2.0;
    ctx->f[2] = 3.0;
    put(pc, 0xec6100b2);  // fmuls f3,f1,f2
    put(pc + 4, addi(5, 5, 1));
    put(pc + 8, 0x90640000);  // stw r3,0(r4)
    for (unsigned i = 3; i < 14; ++i) {
      put(pc + 4 * i, 0xec6100b2);
    }
    ctx->r[3] = addi(6, 0, 42);
    ctx->r[4] = pc + 256;
    ctx->r[5] = ctx->r[6] = 0;
    REQUIRE(interp->Execute(ctx, pc, pc + 56));
    CHECK(ctx->f[3] == 6.0);
    CHECK(ctx->r[6] == 0);
    ctx->r[4] = pc + 44;
    REQUIRE(interp->Execute(ctx, pc, pc + 56));
    CHECK(ctx->r[5] == 2);
    CHECK(ctx->r[6] == 42);
  }

  SECTION("vector transfer runs preserve live register and memory order") {
    constexpr uint32_t data = 0x30000000, dst = data + 0x2000;
    REQUIRE(memory->LookupHeap(data)->AllocFixed(
        data, 0x5000, 0, kMemoryAllocationReserve | kMemoryAllocationCommit,
        kMemoryProtectRead | kMemoryProtectWrite));
    auto read = [&](uint32_t addr) {
      return xe::load_and_swap<uint32_t>(memory->TranslateVirtual(addr));
    };
    auto line = [&](uint32_t base, bool load, unsigned first, unsigned addr) {
      for (unsigned j = 0; j < 8; ++j) {
        unsigned reg = (first + j) % 32;
        put(base + 4 * j, (load ? 0x100000c3 : 0x10000503) | (reg << 21) |
                              ((j ? j + 9 : 0) << 16) | (addr << 11));
      }
    };
    for (unsigned j = 0; j < 7; ++j) {
      ctx->r[10 + j] = 16 * (j + 1);
    }
    auto reset = [&] {
      ctx->r[3] = data;
      ctx->r[4] = dst;
      ctx->r[18] = 0x55;
      ctx->r[19] = 256;
      for (unsigned i = 0; i < 768; i += 4) {
        put(data + i, 0x12340000u + i);
        put(dst + i, 0xaabbee00u + i);
      }
    };
    unsigned at = pc;
    uint32_t store = 0;
    for (unsigned i = 0; i < 8; ++i) {
      if (i == 4) {
        store = at;
      }
      line(at, i < 4, 1 + 8 * (i % 4), i < 4 ? 3 : 4);
      at += 32;
      if (i >= 2 && i < 6) {
        put(at, 0x7c2007ec | (4 << 16) | ((i < 4 ? 18 : 19) << 11));  // dcbz128
        at += 4;
      }
      if (i == 2) {
        put(at, addi(18, 18, 128));
        at += 4;
      }
      unsigned reg = i < 4 ? 3 : 4;
      put(at, addi(reg, reg, 128));
      at += 4;
      if (i == 1) {
        put(at, 0x7c000278 | (18 << 21) | (18 << 16) |
                    (18 << 11));  // xor r18,r18,r18
        at += 4;
      }
    }
    reset();
    REQUIRE(interp->Execute(ctx, pc, at));
    for (unsigned i = 0; i < 512; i += 4) {
      CHECK(read(dst + i) == 0x12340000u + i);
    }
    CHECK(ctx->r[3] == data + 512);
    CHECK(ctx->r[4] == dst + 512);
    CHECK(ctx->r[18] == 128);
    CHECK(ctx->v[0].u32[0] == 0x123401f0u);

    // Data at the last load is cleared before the load by an earlier
    // zero operation. A memcpy or hoisting all reads would be wrong.
    reset();
    ctx->r[4] = data + 384;
    REQUIRE(interp->Execute(ctx, pc, at));
    CHECK(read(data + 384) == 0x12340000u);
    CHECK(read(data + 768) == 0);
    CHECK(ctx->v[0].u32[0] == 0);

    // A changed zero displacement requires the ordered general path.
    reset();
    ctx->r[19] = 512;
    REQUIRE(interp->Execute(ctx, pc, at));
    CHECK(read(dst + 512) == 0);
    CHECK(read(dst + 640) == 0);

    // Bail before the first store outside a guest page. No prior update
    // may be repeated and the offset registers must be read each time.
    reset();
    ctx->r[4] = dst + 4096 - 64;
    REQUIRE(interp->Execute(ctx, pc, at));
    CHECK(ctx->r[4] == dst + 4096 - 64 + 512);
    CHECK(read(dst + 4096 - 64) == 0x12340000u);
    reset();
    ctx->r[10] = 32;
    REQUIRE(interp->Execute(ctx, pc, at));
    CHECK(ctx->v[2].u32[0] == 0x12340020u);
    ctx->r[10] = 16;

    reset();
    REQUIRE(interp->Execute(ctx, pc, at));
    reset();
    REQUIRE(interp->Execute(ctx, pc, store));
    CHECK(ctx->r[3] == data + 512);
    CHECK(ctx->r[4] == dst);
    CHECK(read(dst) == 0);

    // Change a word in the second half of a cached run.
    reset();
    REQUIRE(interp->Execute(ctx, pc, at));
    reset();
    put(store, 0x10000503 | (2 << 21) | (4 << 11));
    REQUIRE(interp->Execute(ctx, pc, at));
    CHECK(read(dst) == 0x12340010u);
  }

  SECTION("load and test uses live input, width and branch destination") {
    constexpr uint32_t data = pc + 0x1000;
    ctx->r[8] = data;
    ctx->xer_so = 1;
    put(pc, 0x80680000);      // lwz r3, 0(r8)
    put(pc + 4, 0x2c03ffff);  // cmpwi r3,-1
    put(pc + 8, 0x41820008);  // beq +8
    put(pc + 12, addi(7, 7, 1));
    ctx->r[7] = 0;
    put(data, UINT32_MAX);
    REQUIRE(interp->Execute(ctx, pc, pc + 16));
    CHECK(ctx->r[3] == UINT32_MAX);
    CHECK(ctx->r[7] == 0);
    CHECK(ctx->cr0.value == 0x01010000);
    put(data, 0);
    REQUIRE(interp->Execute(ctx, pc, pc + 16));
    CHECK(ctx->r[7] == 1);
    put(data, UINT32_MAX);
    put(pc + 4, 0x2c23ffff);  // cmpdi r3,-1
    REQUIRE(interp->Execute(ctx, pc, pc + 16));
    CHECK(ctx->r[7] == 2);
    put(pc + 4, 0x7c2004ac);   // lwsync
    put(pc + 8, 0x28030000);   // cmplwi r3,0
    put(pc + 12, 0x4c820020);  // bnelr
    put(pc + 16, addi(7, 7, 1));
    ctx->lr = pc + 20;
    REQUIRE(interp->Execute(ctx, pc, pc + 20));
    CHECK(ctx->r[7] == 2);
    ctx->lr = pc + 16;
    REQUIRE(interp->Execute(ctx, pc, pc + 20));
    CHECK(ctx->r[7] == 3);
    ctx->cr0.value = 0;
    REQUIRE(interp->Execute(ctx, pc, pc + 8));
    CHECK(ctx->cr0.value == 0);
  }

  SECTION("scalar reduction checks code, counter and return sentinel") {
    constexpr uint32_t data = pc + 0x1000;
    auto set_double = [&](uint32_t addr, double value) {
      xe::store_and_swap<uint64_t>(memory->TranslateVirtual(addr),
                                   std::bit_cast<uint64_t>(value));
    };
    for (unsigned i = 0; i < 3; ++i) {
      set_double(data + 8 * i, i + 1);
      set_double(data + 64 + 8 * i, i + 2);
    }
    put(pc, (21u << 26) | (5 << 21) | (6 << 16) | (3 << 11) |
                (28 << 1));                                // slwi r6,r5,3
    put(pc + 4, (51u << 26) | (2 << 21) | (7 << 16) | 8);  // lfdu f2,8(r7)
    put(pc + 8, addi(5, 5, 1));
    put(pc + 12, (31u << 26) | (3 << 21) | (6 << 16) | (8 << 11) |
                     (599 << 1));  // lfdx f3,r6,r8
    put(pc + 16, (63u << 26) | (4 << 21) | (3 << 16) | (4 << 11) | (2 << 6) |
                     (29 << 1));  // fmadd f4,f3,f2,f4
    put(pc + 20, 0x4200ffec);     // bdnz -20
    auto reset = [&] {
      ctx->ctr = 0x100000003ull;
      ctx->r[5] = 0;
      ctx->r[7] = data - 8;
      ctx->r[8] = data + 64;
      ctx->f[4] = 1;
    };
    reset();
    REQUIRE(interp->Execute(ctx, pc, pc + 24));
    CHECK(ctx->f[4] == 21);
    CHECK(ctx->r[7] == data + 16);
    CHECK(ctx->r[5] == 3);
    CHECK(ctx->ctr == 0x100000000ull);
    reset();
    REQUIRE(interp->Execute(ctx, pc, pc + 12));
    CHECK(ctx->f[4] == 1);
    CHECK(ctx->r[5] == 1);
    CHECK(ctx->ctr == 0x100000003ull);
    reset();
    put(pc + 8, addi(5, 5, 0));
    REQUIRE(interp->Execute(ctx, pc, pc + 24));
    CHECK(ctx->f[4] == 13);
    CHECK(ctx->r[5] == 0);
    reset();
    put(pc + 4, (50u << 26) | (2 << 21) | (7 << 16) | 8);  // lfd f2,8(r7)
    put(pc + 8,
        (13u << 26) | (9 << 21) | (9 << 16) | 0xffff);  // addic. r9,r9,-1
    put(pc + 12, addi(5, 5, 1));
    put(pc + 16, addi(7, 7, 8));
    put(pc + 20, (31u << 26) | (3 << 21) | (6 << 16) | (8 << 11) | (599 << 1));
    put(pc + 24,
        (63u << 26) | (4 << 21) | (3 << 16) | (4 << 11) | (2 << 6) | (29 << 1));
    put(pc + 28, 0x4082ffe4);  // bne -28
    ctx->r[9] = 3;
    REQUIRE(interp->Execute(ctx, pc, pc + 32));
    CHECK(ctx->f[4] == 21);
    CHECK(ctx->r[9] == 0);
    CHECK(ctx->cr0.cr0_eq == 1);
    CHECK(ctx->xer_ca == 1);
    CHECK(ctx->ctr == 0x100000003ull);
  }

  SECTION("a store rewrites the next linked block") {
    sequence(pc, 4);
    sequence(pc + 16, 3);
    ctx->r[7] = pc + 16;
    // stw r8, 4(r7)
    put(pc + 12, (36u << 26) | (8 << 21) | (7 << 16) | 4);
    for (int16_t value : {3, 42, -1}) {
      ctx->r[8] = addi(4, 3, value);
      REQUIRE(interp->Execute(ctx, pc, pc + 32));
      CHECK(ctx->r[6] == uint64_t(1 + value));
    }
    put(pc + 0x1fffc, addi(4, 0, 123));
    REQUIRE(interp->Execute(ctx, pc + 0x1fffc, pc + 0x20000));
    CHECK(ctx->r[4] == 123);
  }

  SECTION(
      "a hot conditional loop preserves live values across calls and exits") {
    constexpr uint32_t first = pc + 0x100;
    constexpr uint32_t callee = pc + 0x240;
    constexpr uint32_t call = first + 172;
    constexpr uint32_t fadds =
        (59u << 26) | (3 << 21) | (3 << 16) | (5 << 11) | 42;  // f3 += f5
    for (uint32_t off = 0; off < 160; off += 8) {
      put(first + off, addi(8, 8, 1));
      put(first + off + 4, fadds);
    }
    put(first + 160, 0x2c0b0000);  // cmpwi r11,0
    put(first + 164, 0x40820008);  // bne past the extra addition
    put(first + 168, addi(8, 8, 3));
    put(call, 0x48000001u | (callee - call));
    put(call + 4, 0x42000000u | uint16_t(first - (call + 4)));
    put(callee, addi(8, 8, 2));
    put(callee + 4, fadds);
    put(callee + 8, 0x4e800020);  // blr
    auto run = [&](unsigned trips, bool skip, uint64_t increment) {
      ctx->r[8] = 0;
      ctx->r[11] = skip;
      ctx->f[3] = 0.0;
      ctx->f[5] = 0.5;
      ctx->ctr = 0x100000000ull + trips;
      REQUIRE(interp->Execute(ctx, first, call + 8));
      CHECK(ctx->r[8] == trips * increment);
      CHECK(ctx->f[3] == 10.5 * trips);
      CHECK(ctx->lr == call + 4);
      CHECK(ctx->ctr == 0x100000000ull);
    };
    run(96, false, 25);
    run(5, true, 22);
    put(callee, addi(8, 8, 6));
    run(96, false, 29);
    ctx->ctr = 4;
    ctx->r[8] = 0;
    ctx->f[3] = 0.0;
    REQUIRE(interp->Execute(ctx, first, callee + 4));
    CHECK(ctx->r[8] == 29);
    CHECK(ctx->f[3] == 10.0);
    CHECK(ctx->ctr == 4);
    CHECK(ctx->lr == call + 4);
  }

  SECTION("short hot loops honor changed code and transfers during recording") {
    constexpr uint32_t first = pc + 0x100;
    constexpr uint32_t data = pc + 0x800;
    for (unsigned i = 0; i < 16; ++i) {
      put(first + 4 * i, addi(8, 8, 1));
    }
    put(first + 64, 0x4200ffc0);  // bdnz first
    auto run = [&](unsigned trips) {
      ctx->r[8] = 0;
      ctx->ctr = trips;
      REQUIRE(interp->Execute(ctx, first, first + 68));
      CHECK(ctx->ctr == 0);
    };
    run(72);
    CHECK(ctx->r[8] == 72 * 16);
    // Replace the last four adds with adjacent vector loads. If the recorder
    // yields to the coalescer it must resume at the first unexecuted word.
    for (unsigned i = 0; i < 4; ++i) {
      ctx->r[12 + i] = data + i * 16;
      put(first + 48 + 4 * i, 0x100000c3u | ((4 + i) << 21) | ((12 + i) << 11));
      for (unsigned j = 0; j < 4; ++j) {
        put(data + 16 * i + 4 * j, 0x12340000u + i * 4 + j);
      }
    }
    run(72);
    CHECK(ctx->r[8] == 72 * 12);
    for (unsigned i = 0; i < 4; ++i) {
      for (unsigned j = 0; j < 4; ++j) {
        CHECK(ctx->v[4 + i].u32[j] == 0x12340000u + i * 4 + j);
      }
    }
    ctx->r[8] = 0;
    ctx->ctr = 48;
    ctx->v[7].u32[0] = 0;
    REQUIRE(interp->Execute(ctx, first, first + 60));
    CHECK(ctx->r[8] == 12);
    CHECK(ctx->ctr == 48);
    CHECK(ctx->v[7].u32[0] == 0);
  }

  SECTION("hot forward and CTR calls honor live targets and interior returns") {
    constexpr uint32_t caller = pc + 0x100;
    constexpr uint32_t direct = pc + 0x400;
    constexpr uint32_t indirect = pc + 0x40400;
    constexpr uint32_t alternate = pc + 0x700;
    put(caller, addi(10, 10, 1));
    put(caller + 4, 0x48000001u | (direct - (caller + 4)));  // bl
    put(caller + 8, 0x4e800421u);                            // bctrl
    put(caller + 12, addi(10, 10, 4));
    auto function = [&](uint32_t addr, int16_t step) {
      for (unsigned i = 0; i < 32; ++i) {
        put(addr + 4 * i, addi(8, 8, i == 0 ? 1 : step));
      }
      put(addr + 128, 0x4e800020u);  // blr
    };
    // These two callees have the same first word and dispatch index.
    function(direct, 1);
    function(indirect, 2);
    function(alternate, 3);
    auto run = [&](uint32_t target, unsigned sum) {
      ctx->r[8] = ctx->r[10] = 0;
      const uint64_t ctr = 0x123400000000ull | target | 3u;
      ctx->ctr = ctr;
      REQUIRE(interp->Execute(ctx, caller, caller + 16));
      CHECK(ctx->r[8] == sum);
      CHECK(ctx->r[10] == 5);
      CHECK(ctx->lr == caller + 12);
      CHECK(ctx->ctr == ctr);
    };
    for (unsigned i = 0; i < 160; ++i) {
      run(indirect, 32 + 63);
    }
    run(alternate, 32 + 94);
    put(direct + 64, addi(8, 8, 5));
    run(indirect, 36 + 63);
    run(alternate, 36 + 94);
    ctx->r[8] = ctx->r[10] = 0;
    REQUIRE(interp->Execute(ctx, caller, direct + 60));
    CHECK(ctx->r[8] == 15);
    CHECK(ctx->r[10] == 1);
    CHECK(ctx->lr == caller + 8);
  }

  SECTION(
      "hot loop guards see interior edits through the last word of a page") {
    for (uint32_t words : {33u, 36u, 40u, 47u, 64u}) {
      const uint32_t end = pc + 0x1000;
      const uint32_t start = end - 4 * words;
      const uint32_t branch = end - 4;
      for (uint32_t pos = start; pos < branch; pos += 4) {
        put(pos, addi(8, 8, 1));
      }
      put(branch, 0x42000000u | uint16_t(start - branch));  // bdnz
      auto run = [&](unsigned trips, unsigned increment) {
        ctx->ctr = 0x100000000ull + trips;
        ctx->r[8] = 0;
        REQUIRE(interp->Execute(ctx, start, end));
        CHECK(ctx->r[8] == trips * increment);
        CHECK(ctx->ctr == 0x100000000ull);
      };
      run(128, words - 1);
      put(branch - 4, addi(8, 8, 7));
      run(128, words + 5);
      put(start + 32, addi(8, 8, -2));
      run(128, words + 2);
      ctx->r[8] = 0;
      ctx->ctr = 19;
      REQUIRE(interp->Execute(ctx, start, start + 36));
      CHECK(ctx->r[8] == 6);
      CHECK(ctx->ctr == 19);
      put(branch, addi(8, 8, 9));
      REQUIRE(interp->Execute(ctx, start, end));
      CHECK(ctx->r[8] == words + 17);
      CHECK(ctx->ctr == 19);
    }
  }

  SECTION("linked integer paths forward values and recheck successor code") {
    constexpr uint32_t data = pc + 0x3000;
    // addi, lwz, addi, lwz, mr, addi, cmplwi, beq
    auto install = [&](uint32_t start, int16_t delta) {
      put(start, addi(4, 3, 8));
      put(start + 4, 0x80a40000u);
      put(start + 8, addi(6, 5, 4));
      put(start + 12, 0x80e60000u);
      put(start + 16, 0x7ce83b78u);
      put(start + 20, addi(9, 8, delta));
      put(start + 24, 0x28090011u);
      put(start + 28, 0x41820008u);
      put(start + 32, addi(10, 10, 1));
      put(start + 36, addi(10, 10, 4));
    };
    put(data + 8, data + 16);
    put(data + 20, 14);
    ctx->r[3] = data;
    constexpr uint32_t other = pc + 0x40000;
    install(pc, 3);
    install(other, 6);
    for (unsigned i = 0; i < 40; ++i) {
      const uint32_t start = i % 4 ? pc : other;
      ctx->r[10] = 0;
      REQUIRE(interp->Execute(ctx, start, start + 40));
      CHECK(ctx->r[9] == (start == pc ? 17 : 20));
      CHECK(ctx->r[10] == (start == pc ? 4 : 5));
    }
    put(pc + 20, addi(9, 8, 9));
    ctx->r[10] = 0;
    REQUIRE(interp->Execute(ctx, pc, pc + 40));
    CHECK(ctx->r[9] == 23);
    CHECK(ctx->r[10] == 5);
    ctx->r[9] = 123;
    REQUIRE(interp->Execute(ctx, pc, pc + 20));
    CHECK(ctx->r[8] == 14);
    CHECK(ctx->r[9] == 123);
    put(pc + 28, 0x40820008u);
    put(pc + 36, addi(10, 10, 7));
    ctx->r[10] = 0;
    REQUIRE(interp->Execute(ctx, pc, pc + 40));
    CHECK(ctx->r[10] == 7);
  }

  SECTION("linked calls check page edges and stores use forwarded sources") {
    constexpr uint32_t start = pc + 0xff4;
    put(start, addi(4, 3, 9));
    put(start + 4, 0x7c852378u);  // mr r5,r4
    put(start + 8, 0x48000011u);  // bl to start + 24
    put(start + 24, addi(6, 5, 1));
    ctx->r[3] = 12;
    REQUIRE(interp->Execute(ctx, start, start + 28));
    CHECK(ctx->lr == start + 12);
    CHECK(ctx->r[6] == 22);
    put(pc, addi(4, 0, -1));
    put(pc + 4, addi(5, 4, 8));
    put(pc + 8, 0x90a30000u);  // stw r5,0(r3)
    ctx->r[3] = pc + 0x3000;
    REQUIRE(interp->Execute(ctx, pc, pc + 12));
    CHECK(xe::load_and_swap<uint32_t>(memory->TranslateVirtual(pc + 0x3000)) ==
          7);
    put(start + 24, addi(6, 5, -4));
    ctx->r[3] = 12;
    REQUIRE(interp->Execute(ctx, start, start + 28));
    CHECK(ctx->r[6] == 17);
  }

  SECTION("long loops recheck both sides of a page and stop at the caller") {
    constexpr uint32_t entry = pc + 0xF80;
    constexpr uint32_t end = entry + 4 * 96;
    constexpr uint32_t input = pc + 0x3000;
    ctx->r[3] = input;
    put(input, 37);
    put(entry, 0x81030000);  // lwz r8,0(r3)
    for (uint32_t at = entry + 4; at < end; at += 4) {
      put(at, addi(9, 9, 1));
    }
    put(entry + 30 * 4, 0x2c080025);  // cmpwi r8,37
    put(entry + 31 * 4, 0x4082000c);  // bne over two increments
    put(end, 0x42000000u | uint16_t(entry - end));
    auto run = [&](unsigned trips, uint64_t expected) {
      ctx->ctr = (uint64_t(1) << 32) | trips;
      ctx->r[9] = 0;
      REQUIRE(interp->Execute(ctx, entry, end + 4));
      CHECK(ctx->r[9] == expected);
      CHECK(ctx->ctr == (uint64_t(1) << 32));
    };
    run(1, 93);
    run(5, 465);
    put(input, 0);
    run(3, 273);
    put(entry + 46 * 4, addi(9, 9, -4));
    run(4, 344);
    ctx->r[9] = 0;
    ctx->ctr = 5;
    REQUIRE(interp->Execute(ctx, entry, entry + 24));
    CHECK(ctx->r[9] == 5);
    CHECK(ctx->ctr == 5);
  }

  SECTION("counted copies preserve sequential overlap and changed strides") {
    constexpr uint32_t data = 0x30000000;
    REQUIRE(memory->LookupHeap(data)->AllocFixed(
        data, 0x1000, 0, kMemoryAllocationReserve | kMemoryAllocationCommit,
        kMemoryProtectRead | kMemoryProtectWrite));
    put(pc, 0x81030000);  // lwz r8,0(r3)
    put(pc + 4, addi(3, 3, 4));
    put(pc + 8, 0x91040000);  // stw r8,0(r4)
    put(pc + 12, addi(4, 4, 4));
    put(pc + 16, 0x4200fff0);  // bdnz -16
    for (unsigned step : {4u, 8u}) {
      put(pc + 12, addi(4, 4, int16_t(step)));
      ctx->r[3] = data;
      ctx->r[4] = data + 4;
      ctx->ctr = 0x100000004ull;
      for (unsigned i = 0; i < 9; ++i) {
        put(data + 4 * i, 17 + i);
      }
      REQUIRE(interp->Execute(ctx, pc, pc + 20));
      CHECK(ctx->r[3] == data + 16);
      CHECK(ctx->r[4] == data + 4 + step * 4);
      CHECK(ctx->ctr == 0x100000000ull);
      CHECK(xe::load_and_swap<uint32_t>(memory->TranslateVirtual(
                data + 4 + 2 * step)) == (step == 4 ? 17 : 19));
    }
  }

  SECTION("counted vector products snapshot aliases and update live state") {
    constexpr uint32_t data = 0x30000000;
    REQUIRE(memory->LookupHeap(data)->AllocFixed(
        data, 0x1000, 0, kMemoryAllocationReserve | kMemoryAllocationCommit,
        kMemoryProtectRead | kMemoryProtectWrite));
    put(pc, 0x100000c3 | (1 << 21) | (4 << 11));      // lvx128 v1,0,r4
    put(pc + 4, 0x100000c3 | (2 << 21) | (5 << 11));  // lvx128 v2,0,r5
    auto multiply = [&](uint32_t factor) {
      put(pc + 8, 0x1000002e | (3 << 21) | (1 << 16) | (2 << 11) |
                      (factor << 6));  // vmaddfp v3,v1,v(factor),v2
    };
    multiply(6);
    put(pc + 12, 0x14000010 | (6 << 21) | (6 << 16) | (7 << 11));
    put(pc + 16, 0x100001c3 | (3 << 21) | (8 << 11));  // stvx128 v3,0,r8
    put(pc + 20, addi(4, 4, 16));
    put(pc + 24, addi(5, 5, 16));
    put(pc + 28, addi(8, 8, 16));
    put(pc + 32, 0x4200ffe0);  // bdnz -32
    auto reset = [&] {
      ctx->r[4] = ctx->r[8] = data;
      ctx->r[5] = data + 128;
      ctx->ctr = 0x100000003ull;
      for (unsigned i = 0; i < 12; ++i) {
        put(data + 4 * i, std::bit_cast<uint32_t>(float(1 + i)));
        put(data + 128 + 4 * i, std::bit_cast<uint32_t>(3.0f));
        ctx->v[6].f32[i & 3] = 2.0f;
        ctx->v[7].f32[i & 3] = 1.0f;
      }
    };
    auto read = [&](unsigned i) {
      return std::bit_cast<float>(
          xe::load_and_swap<uint32_t>(memory->TranslateVirtual(data + i * 4)));
    };
    reset();
    REQUIRE(interp->Execute(ctx, pc, pc + 36));
    CHECK(ctx->ctr == 0x100000000ull);
    CHECK(ctx->r[4] == data + 48);
    CHECK(ctx->r[5] == data + 176);
    CHECK(ctx->r[8] == data + 48);
    CHECK(ctx->v[6].f32[0] == 5.0f);
    for (unsigned i = 0; i < 12; ++i) {
      CHECK(read(i) == float((1 + i) * (2 + i / 4) + 3));
    }
    reset();
    multiply(7);
    REQUIRE(interp->Execute(ctx, pc, pc + 36));
    CHECK(read(11) == 15.0f);
    reset();
    multiply(6);
    REQUIRE(interp->Execute(ctx, pc, pc + 36));
    reset();
    REQUIRE(interp->Execute(ctx, pc, pc + 16));
    CHECK(ctx->ctr == 0x100000003ull);
    CHECK(ctx->v[3].f32[0] == 5.0f);
    CHECK(read(0) == 1.0f);
  }

  SECTION("a vector run crosses banks and rechecks dynamic offsets") {
    uint32_t data = pc + 0x2000;
    ctx->r[4] = data;
    for (unsigned i = 0; i < 8; ++i) {
      unsigned reg = 25 + i;
      unsigned index = i ? 5 + i : 0;
      ctx->r[index] = i * 16;
      put(data + 16 * i, 100 + i);
      // lvx128 v(25+i), index, r4
      put(pc + 4 * i, 0x100000c3 | ((reg & 31) << 21) | (index << 16) |
                          (4 << 11) | ((reg >> 5) << 2));
    }
    REQUIRE(interp->Execute(ctx, pc, pc + 32));
    for (unsigned i = 0; i < 8; ++i) {
      CHECK(ctx->v[25 + i].u32[0] == 100 + i);
    }
    ctx->r[12] = 16;
    REQUIRE(interp->Execute(ctx, pc, pc + 32));
    CHECK(ctx->v[32].u32[0] == 101);
    ctx->v[31].u32[0] = 99;
    REQUIRE(interp->Execute(ctx, pc, pc + 24));
    CHECK(ctx->v[31].u32[0] == 99);
  }
}
#endif
