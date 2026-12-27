/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_CPU_PPC_PPC_BLOCK_LOOPS_H_
#define XENIA_CPU_PPC_PPC_BLOCK_LOOPS_H_

#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "xenia/cpu/ppc/ppc_context.h"

namespace xe {
namespace cpu {
namespace ppc {

// A loop that does nothing but copy consecutive memory or fill it with a
// register, as in memcpy and memset. All of its rounds but the last ones can
// run as one copy: the usual code of the last round then sets every register
// that a round sets, and only those that go on from round to round have to be
// advanced before it.
//
// Registers are offsets in PPCContext.
struct BlockLoop {
  static constexpr uint32_t kNone = ~0u;

  // The sum of up to two registers and a number, in 32 bits.
  struct Sum {
    uint32_t registers[2] = {kNone, kNone};
    uint32_t offset = 0;
  };

  uint32_t instructions = 0;  // Of a round.
  // What a round writes: [target, target + stride) in the first one.
  uint32_t stride = 0;
  Sum target;
  Sum source;  // Of a copy.
  // The size of the value a fill repeats, or 0 for a copy. The value is the end
  // of the register, or zero without one.
  uint32_t fill_size = 0;
  uint32_t fill_register = kNone;
  // Bits that must be clear in the first addresses.
  uint32_t target_alignment = 0;
  uint32_t source_alignment = 0;
  // Rounds before the last one that also have to run as usual, because a round
  // clears cache lines that later ones write.
  uint32_t kept_rounds = 0;

  // The loop goes on after a round while the counter, which changes by `step`,
  // compares with the limit like this. A negative step counts down.
  enum class Until : uint32_t { kPastLimit, kAtLimit, kEqualsLimit };
  Sum counter;  // After the first round.
  Sum limit;
  int32_t step = 0;
  Until until = Until::kPastLimit;
  bool is_signed = false;

  // Registers that must have these values.
  std::vector<std::pair<uint32_t, int32_t>> expected;
  // Registers a round adds to, and those it shifts left.
  std::vector<std::pair<uint32_t, int32_t>> added;
  std::vector<std::pair<uint32_t, uint32_t>> shifted;
};

// Recognizes a loop from its instructions, the last of which branches back to
// the first. `before` are those in front of it, to guess constants from.
std::optional<BlockLoop> FindBlockLoop(std::span<const uint32_t> before,
                                       std::span<const uint32_t> loop);

// Does the first rounds of the loop as one copy if the registers have what it
// takes for that. The usual code does the others. Returns true if it stopped
// early for a preemption.
bool RunBlockLoop(const BlockLoop& loop, PPCContext* context);

}  // namespace ppc
}  // namespace cpu
}  // namespace xe

#endif  // XENIA_CPU_PPC_PPC_BLOCK_LOOPS_H_
