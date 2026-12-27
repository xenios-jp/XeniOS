/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_CPU_BACKEND_INTERPRETER_STREAMS_H_
#define XENIA_CPU_BACKEND_INTERPRETER_STREAMS_H_

#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <vector>

#include "xenia/cpu/ppc/ppc_block_loops.h"
#include "xenia/cpu/ppc/ppc_context.h"

namespace xe::cpu::backend {

// Runs one instruction that has no piece. Returns false without having changed
// anything if only InterpreterBackend::ExecuteAny can run it.
bool InterpretPlain(ppc::PPCContext* context, uint32_t pc, uint32_t word);

// Runs the consecutive db16cyc or low thread priority hints from `pc` to
// `last`, which are one delay.
void RunDelays(ppc::PPCContext* context, uint32_t pc, uint32_t last);
// Calls the kernel function of the import with its `sc` at `pc`. Returns false
// without having changed anything if ExecuteAny has to find it first.
bool CallImport(ppc::PPCContext* context, uint32_t pc);

// lwarx and ldarx, and stwcx. and stdcx., for the pieces.
uint64_t LoadReserved(ppc::PPCContext* context, uint32_t address, bool wide);
bool StoreConditional(ppc::PPCContext* context, uint32_t address,
                      uint64_t value, bool wide);

// Guest code from 80000000 to 9FFFFFFF as streams of pieces: see
// interpreter_pieces.h. A function is translated when it is first reached.
class InterpreterStreams {
 public:
  // Returns null if there isn't enough address space.
  static std::unique_ptr<InterpreterStreams> Create();
  ~InterpreterStreams();

  // Runs guest code until it returns to `return_address`, leaves the range or
  // has to stop. Returns the guest address to go on from. Bit 0 is set if the
  // instruction there has to run in the interpreter.
  uint32_t Run(ppc::PPCContext* context, uint32_t pc, uint32_t return_address);

  // Forgets the code in the range, which may be running.
  void Invalidate(uint32_t begin, uint32_t end);

  // The opcode that a piece for the instruction has, and its flags << 32.
  static uint64_t Identify(uint32_t word);

 private:
  // Guest code that was read to translate the function.
  struct Region {
    uint32_t begin, end;
    uint32_t function_begin, function_end;
  };

  InterpreterStreams() = default;
  // Returns false if there is no space left.
  bool Make(ppc::PPCContext* context, uint32_t pc);

  // For each guest instruction, the offset of its stream or 0.
  uint32_t* entries_ = nullptr;
  uint8_t* streams_ = nullptr;
  // For every 8 bytes of streams, the guest address of the item that starts
  // there. If its instructions are not in a row, bit 0 is set and it is the
  // offset in the streams of a list of their addresses.
  uint32_t* addresses_ = nullptr;
  uint32_t used_ = 0;
  std::mutex mutex_;
  std::atomic<uint32_t> generation_{0};
  // No space was left. New code runs without pieces, unplanned.
  std::atomic<bool> full_{false};
  // By the 64 KB of guest memory they begin in.
  std::array<std::vector<Region>, 8192> regions_;
  std::deque<ppc::BlockLoop> loops_;  // Those in the streams.
};

}  // namespace xe::cpu::backend

#endif  // XENIA_CPU_BACKEND_INTERPRETER_STREAMS_H_
