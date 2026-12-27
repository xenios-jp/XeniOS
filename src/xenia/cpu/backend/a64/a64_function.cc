/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/cpu/backend/a64/a64_function.h"

#include <cstring>

#include "xenia/cpu/backend/a64/a64_backend.h"
#include "xenia/cpu/processor.h"
#include "xenia/cpu/thread_state.h"

namespace xe {
namespace cpu {
namespace backend {
namespace a64 {

A64Function::A64Function(Module* module, uint32_t address)
    : GuestFunction(module, address) {}

A64Function::~A64Function() {
  // machine_code_ is freed by code cache.
}

void A64Function::Setup(uint8_t* machine_code, size_t machine_code_length,
                        size_t stack_size,
                        std::vector<HeldRegisters> held_registers) {
  stack_size_ = stack_size;
  held_registers_ = std::move(held_registers);
  machine_code_length_.store(machine_code_length, std::memory_order_relaxed);
  machine_code_.store(machine_code, std::memory_order_release);
}

void A64Function::StoreHeldRegisters(const HostThreadContext& host_context,
                                     ppc::PPCContext* context) const {
  const uint64_t offset =
      host_context.pc - reinterpret_cast<uint64_t>(machine_code());
  for (const HeldRegisters& held : held_registers_) {
    if (offset < held.code_begin || offset >= held.code_end) {
      continue;
    }
    for (const HeldRegisters::Register& reg : held.registers) {
      const void* from =
          reg.size == sizeof(vec128_t)
              ? static_cast<const void*>(&host_context.v[reg.host_index])
              : &host_context.x[reg.host_index];
      std::memcpy(reinterpret_cast<uint8_t*>(context) + reg.context_offset,
                  from, reg.size);
    }
  }
}

bool A64Function::CallImpl(ThreadState* thread_state, uint32_t return_address) {
  auto backend =
      reinterpret_cast<A64Backend*>(thread_state->processor()->backend());
  auto thunk = backend->host_to_guest_thunk();
  auto* code = machine_code_.load(std::memory_order_acquire);
  if (!thunk || !code) {
    return false;
  }
  thunk(code, thread_state->context(),
        reinterpret_cast<void*>(uintptr_t(return_address)));
  return true;
}

}  // namespace a64
}  // namespace backend
}  // namespace cpu
}  // namespace xe
