/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2013 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/cpu/ppc/ppc_frontend.h"

#include "xenia/base/atomic.h"
#include "xenia/base/logging.h"
#include "xenia/base/mutex.h"
#include "xenia/cpu/backend/backend.h"
#include "xenia/cpu/cpu_flags.h"
#include "xenia/cpu/function.h"
#include "xenia/cpu/ppc/ppc_context.h"
#include "xenia/cpu/ppc/ppc_emit.h"
#include "xenia/cpu/ppc/ppc_opcode_info.h"
#include "xenia/cpu/ppc/ppc_translator.h"
#include "xenia/cpu/processor.h"

namespace xe {
namespace cpu {
namespace ppc {

void InitializeIfNeeded();
void CleanupOnShutdown();

void InitializeIfNeeded() {
  static bool has_initialized = false;
  if (has_initialized) {
    return;
  }
  has_initialized = true;

  RegisterEmitCategoryAltivec();
  RegisterEmitCategoryALU();
  RegisterEmitCategoryControl();
  RegisterEmitCategoryFPU();
  RegisterEmitCategoryMemory();

  atexit(CleanupOnShutdown);
}

void CleanupOnShutdown() {}

PPCFrontend::PPCFrontend(Processor* processor) : processor_(processor) {
  InitializeIfNeeded();
}

PPCFrontend::~PPCFrontend() {
  // Force cleanup now before we deinit.
  translator_pool_.Reset();
}

// Checks the state of the global lock and sets scratch to the current MSR
// value.
void CheckGlobalLock(PPCContext* ppc_context, void* arg0, void* arg1) {
  auto global_mutex = reinterpret_cast<global_mutex_type*>(arg0);
  auto global_lock_count = reinterpret_cast<int32_t*>(arg1);
  std::lock_guard<global_mutex_type> lock(*global_mutex);
  ppc_context->scratch = *global_lock_count ? 0 : 0x8000;
}

// Enters the global lock. Safe to recursion.
void EnterGlobalLock(PPCContext* ppc_context, void* arg0, void* arg1) {
  auto global_mutex = reinterpret_cast<global_mutex_type*>(arg0);
  auto global_lock_count = reinterpret_cast<int32_t*>(arg1);
  global_mutex->lock();
  xe::atomic_inc(global_lock_count);
}

// Leaves the global lock. Safe to recursion.
void LeaveGlobalLock(PPCContext* ppc_context, void* arg0, void* arg1) {
  auto global_mutex = reinterpret_cast<global_mutex_type*>(arg0);
  auto global_lock_count = reinterpret_cast<int32_t*>(arg1);
  auto new_lock_count = xe::atomic_dec(global_lock_count);
  assert_true(new_lock_count >= 0);
  global_mutex->unlock();
}

// Each frame stores the caller's sp at [sp] and its return address 8 bytes
// below that.
static std::string GuestBacktrace(PPCContext* ppc_context) {
  auto readable = [&](uint32_t address) {
    if (address < 0x1000 || address >= 0xFFFFF000 || (address & 3)) {
      return false;
    }
    auto* heap = ppc_context->processor->memory()->LookupHeap(address);
    uint32_t protect = 0;
    return heap && heap->QueryProtect(address, &protect) &&
           (protect & kMemoryProtectRead);
  };
  auto load = [&](uint32_t address) {
    return xe::load_and_swap<uint32_t>(
        ppc_context->TranslateVirtual<uint8_t*>(address));
  };

  std::string out;
  uint32_t sp = uint32_t(ppc_context->r[1]);
  for (int depth = 0; depth < 16; ++depth) {
    if (!readable(sp)) {
      break;
    }
    const uint32_t next_sp = load(sp);
    if (next_sp <= sp || !readable(next_sp - 8)) {
      break;
    }
    out += fmt::format(" {:08X}", load(next_sp - 8));
    sp = next_sp;
  }
  return out;
}

void LogLrHandler(PPCContext* ppc_context, void* arg0, void* arg1) {
  const int32_t gpr = cvars::log_lr_condition_gpr;
  if (gpr >= 0 &&
      (gpr > 31 || ppc_context->r[gpr] != cvars::log_lr_condition_value)) {
    return;
  }
  XELOGI(
      "log_lr_at_instruction: lr={:08X} r3={:X} r4={:X} r5={:X} r6={:X} "
      "r7={:X} r8={:X} backtrace:{}",
      uint32_t(ppc_context->lr), ppc_context->r[3], ppc_context->r[4],
      ppc_context->r[5], ppc_context->r[6], ppc_context->r[7],
      ppc_context->r[8], GuestBacktrace(ppc_context));
}

void SyscallHandler(PPCContext* ppc_context, void* arg0, void* arg1) {
  if (auto hook = ppc_context->processor->syscall_hook();
      hook && hook(ppc_context)) {
    return;
  }
  uint64_t syscall_number = ppc_context->r[0];
  switch (syscall_number) {
    default:
      assert_unhandled_case(syscall_number);
      XELOGE("Unhandled syscall {}!", syscall_number);
      break;
#pragma warning(suppress : 4065)
  }
}

void RunBlockLoopHandler(PPCContext* ppc_context, void* arg0, void* arg1) {
  const auto& loop = *reinterpret_cast<const BlockLoop*>(ppc_context->scratch);
  while (RunBlockLoop(loop, ppc_context)) {
    ppc_context->preempt_requested = 0;
    if (auto yield = backend::preempt_yield_handler) {
      yield(ppc_context);
    }
  }
}

bool PPCFrontend::Initialize() {
  void* arg0 = reinterpret_cast<void*>(&xe::global_critical_region::mutex());
  void* arg1 = reinterpret_cast<void*>(&builtins_.global_lock_count);
  builtins_.check_global_lock =
      processor_->DefineBuiltin("CheckGlobalLock", CheckGlobalLock, arg0, arg1);
  builtins_.enter_global_lock =
      processor_->DefineBuiltin("EnterGlobalLock", EnterGlobalLock, arg0, arg1);
  builtins_.leave_global_lock =
      processor_->DefineBuiltin("LeaveGlobalLock", LeaveGlobalLock, arg0, arg1);
  builtins_.syscall_handler = processor_->DefineBuiltin(
      "SyscallHandler", SyscallHandler, nullptr, nullptr);
  builtins_.log_lr_handler =
      processor_->DefineBuiltin("LogLr", LogLrHandler, nullptr, nullptr);
  builtins_.run_block_loop = processor_->DefineBuiltin(
      "RunBlockLoop", RunBlockLoopHandler, nullptr, nullptr);
  return true;
}

bool PPCFrontend::DeclareFunction(GuestFunction* function) {
  // chrispy: make sure we aren't declaring a function that is actually padding
  // data, this will mess up PPCScanner and is hard to debug wow, this halo
  // reach actually has branches into 0 opcodes, look into further
  // xenia_assert(*reinterpret_cast<const uint32_t*>(
  //                  this->memory()->TranslateVirtual(function->address())) !=
  //                  0);
  //  Could scan or something here.
  //  Could also check to see if it's a well-known function type and classify
  //  for later.
  //  Could also kick off a precompiler, since we know it's likely the function
  //  will be demanded soon.
  return true;
}

void PPCFrontend::ReleaseIdleTranslators() { translator_pool_.Reset(); }

bool PPCFrontend::DefineFunction(GuestFunction* function,
                                 uint32_t debug_info_flags) {
  if (processor_->backend()->name() == "interp") {
    if (!function->has_end_address()) {
      function->set_end_address(function->address());
    }
    return true;
  }
  auto translator = translator_pool_.Allocate(this);
  bool result = translator->Translate(function, debug_info_flags);
  translator->Reset();
  translator_pool_.Release(translator);
  return result;
}

}  // namespace ppc
}  // namespace cpu
}  // namespace xe
