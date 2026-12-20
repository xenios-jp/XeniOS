/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// Guest data only. A separate stream cache belongs to each guest thread.
struct WholeStream {
  struct Address {
    uint8_t base, index, reg;
    uint32_t bias, stride;
    uint32_t start(const uint64_t* r) const {
      return uint32_t((base ? r[base] : 0) + r[index]) + bias;
    }
  };
  struct Increment {
    uint8_t reg;
    int16_t amount;
  };
  uint32_t pc, size, words[12];
  uint8_t src, dst, value;
  int16_t src_disp, dst_disp, src_step, dst_step;
  Address inputs[2], output;
  Increment adds[3];
  uint8_t num_adds, vd, va, vb, vc, factor, delta;
  bool ramp;
};
