/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_CPU_BACKEND_A64_A64_FUNCTION_H_
#define XENIA_CPU_BACKEND_A64_A64_FUNCTION_H_

#include <atomic>
#include <vector>

#include "xenia/base/host_thread_context.h"
#include "xenia/cpu/function.h"
#include "xenia/cpu/thread_state.h"

namespace xe {
namespace cpu {
namespace backend {
namespace a64 {

// Guest registers that a stretch of the code keeps in host registers.
struct HeldRegisters {
  struct Register {
    uint16_t context_offset;
    uint8_t size;
    uint8_t host_index;  // x or, with 16 bytes, v.
  };
  uint32_t code_begin;
  uint32_t code_end;
  std::vector<Register> registers;
};

class A64Function : public GuestFunction {
 public:
  A64Function(Module* module, uint32_t address);
  ~A64Function() override;

  uint8_t* machine_code() const override {
    return machine_code_.load(std::memory_order_acquire);
  }
  size_t machine_code_length() const override {
    return machine_code_length_.load(std::memory_order_acquire);
  }

  // The bytes its frame takes, which the prolog subtracts from sp.
  size_t stack_size() const { return stack_size_; }

  // Brings the guest registers that the code at the host pc holds in host
  // registers to the context.
  void StoreHeldRegisters(const HostThreadContext& host_context,
                          ppc::PPCContext* context) const;

  void Setup(uint8_t* machine_code, size_t machine_code_length,
             size_t stack_size, std::vector<HeldRegisters> held_registers);

 protected:
  bool CallImpl(ThreadState* thread_state, uint32_t return_address) override;

 private:
  std::atomic<uint8_t*> machine_code_{nullptr};
  std::atomic<size_t> machine_code_length_{0};
  size_t stack_size_ = 0;
  std::vector<HeldRegisters> held_registers_;  // By code_begin.
};

}  // namespace a64
}  // namespace backend
}  // namespace cpu
}  // namespace xe

#endif  // XENIA_CPU_BACKEND_A64_A64_FUNCTION_H_
