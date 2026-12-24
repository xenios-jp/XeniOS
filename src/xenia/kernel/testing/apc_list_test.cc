/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/cpu/testing/util.h"

#include "xenia/kernel/kernel_state.h"
#include "xenia/kernel/xboxkrnl/xboxkrnl_threading.h"
#include "xenia/kernel/xthread.h"

using namespace xe;
using namespace xe::kernel;

// A game can write over an APC while it is queued. Its links then belong to
// something else, and taking it off the list leaves it there.
TEST_CASE("APCS_WITH_OVERWRITTEN_LINKS_ARE_DROPPED", "[kernel]") {
  Memory memory;
  REQUIRE(memory.Initialize());
  cpu::Processor processor(&memory, nullptr);
  REQUIRE(processor.Setup(cpu::testing::CreateBackend()));
  const uint32_t stack = memory.SystemHeapAlloc(0x1000);
  cpu::ThreadState thread_state(&processor, 0x100, stack + 0x1000);
  auto* context = thread_state.context();
  context->r[1] = stack + 0x800;

  const uint32_t pcr_address = memory.SystemHeapAlloc(sizeof(X_KPCR));
  const uint32_t thread_address = memory.SystemHeapAlloc(sizeof(X_KTHREAD));
  const uint32_t apcs_address = memory.SystemHeapAlloc(XAPC::kSize * 2);
  const uint32_t other_address = memory.SystemHeapAlloc(sizeof(X_LIST_ENTRY));
  auto* pcr = memory.TranslateVirtual<X_KPCR*>(pcr_address);
  auto* thread = memory.TranslateVirtual<X_KTHREAD*>(thread_address);
  auto* apcs = memory.TranslateVirtual<XAPC*>(apcs_address);
  auto* other = memory.TranslateVirtual<X_LIST_ENTRY*>(other_address);
  context->r[13] = pcr_address;
  pcr->prcb_data.current_thread.m_ptr = thread_address;
  auto& queue = thread->apc_lists[1];
  queue.Initialize(context);
  for (uint32_t i = 0; i < 2; i++) {
    apcs[i].kernel_routine = XAPC::kOwnedKernelRoutine;
    apcs[i].enqueued = 1;
    queue.InsertTail(&apcs[i], context);
  }
  REQUIRE(queue.flink_ptr == context->HostToGuestVirtual(&apcs[0].list_entry));

  other->flink_ptr = other->blink_ptr = other_address;
  apcs[0].list_entry = *other;
  CHECK(xboxkrnl::xeProcessUserApcs(context) == X_STATUS_SUCCESS);
  CHECK(queue.empty(context));
  CHECK(context->r[1] == stack + 0x800);
  CHECK(thread->apc_lock.prcb_of_owner == 0u);
  CHECK(pcr->current_irql == 0);
}
