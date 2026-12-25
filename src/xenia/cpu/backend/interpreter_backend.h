/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#pragma once

#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <unordered_map>

#include "xenia/cpu/backend/backend.h"
#include "xenia/cpu/backend/interpreter_streams.h"
#include "xenia/cpu/ppc/ppc_context.h"

namespace xe::cpu::backend {
// Data-only PowerPC execution. No code cache, executable arena or native
// thunks.
class InterpreterBackend final : public Backend {
 public:
  std::string name() const override { return "interp"; }
  bool Initialize(Processor* processor) override;
  void CommitExecutableRange(uint32_t begin, uint32_t end) override;
  void InvalidateDynamicCalls(uint32_t begin, uint32_t last) override;
  std::unique_ptr<Assembler> CreateAssembler() override;
  std::unique_ptr<GuestFunction> CreateGuestFunction(Module*,
                                                     uint32_t) override;
  uint64_t CalculateNextHostInstruction(ThreadDebugInfo*,
                                        uint64_t pc) override {
    return pc;
  }
  uint32_t CreateGuestTrampoline(GuestTrampolineProc, void*, void*,
                                 bool) override;
  void FreeGuestTrampoline(uint32_t) override;
  void InitializeBackendContext(void*) override;
  void DeinitializeBackendContext(void*) override;
  uint32_t ReservedLoad32(ppc::PPCContext*, uint32_t) override;
  uint64_t ReservedLoad64(ppc::PPCContext*, uint32_t) override;
  bool ReservedStore32(ppc::PPCContext*, uint32_t, uint32_t) override;
  bool ReservedStore64(ppc::PPCContext*, uint32_t, uint64_t) override;
  bool Execute(ppc::PPCContext* context, uint32_t pc, uint32_t return_address) {
    if (streams_ && (pc & 0xE0000003) == 0x80000000 && pc != return_address &&
        !context->preempt_requested) {
      pc = streams_->Run(context, pc, return_address) & ~1u;
      if (pc == return_address) {
        return true;
      }
    }
    return ExecuteAny(context, pc, return_address);
  }

 private:
  struct Callback {
    GuestTrampolineProc proc;
    void *arg0, *arg1;
  };
  std::mutex callback_mutex_;
  std::unordered_map<uint32_t, Callback> callbacks_;
  bool InvokeCallback(ppc::PPCContext*, uint32_t);
  // Runs code anywhere, and instructions that have no piece.
  bool ExecuteAny(ppc::PPCContext*, uint32_t pc, uint32_t return_address);
  template <typename T>
  T Reserve(ppc::PPCContext*, uint32_t);
  template <typename T>
  bool ConditionalStore(ppc::PPCContext*, uint32_t, T);
  std::array<std::atomic<uint32_t>, 16384> generations_{};
  std::unique_ptr<InterpreterStreams> streams_;
};
}  // namespace xe::cpu::backend
