/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_PASS_RESOLVE_H_
#define XENIA_GPU_PASS_RESOLVE_H_

#include <cstdint>

#include "xenia/base/ring_buffer.h"
#include "xenia/gpu/register_file.h"

namespace xe {
namespace gpu {

// Where a resolve writes, by the size of its destination. No length if not
// known.
struct ResolveDestination {
  uint32_t address = 0;
  uint32_t length = 0;
};

// Reads on in the command buffer after a draw, for the resolve of the color
// target with the EDRAM base. Never reads what the CPU hasn't submitted, and
// gives up where the commands to come aren't certain: at the end of the buffer,
// at a wait, a conditional packet, another indirect buffer or a swap.
ResolveDestination FindPassResolve(RingBuffer reader, const RegisterFile& regs,
                                   uint64_t bin_mask, uint64_t bin_select,
                                   uint32_t edram_base);

}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_PASS_RESOLVE_H_
