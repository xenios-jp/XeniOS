/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// A backwards branch can reuse this thread-local, non-executable plan.
// Segments start at branch destinations and page boundaries. The interpreter
// checks the instructions of each segment when control actually reaches it.
struct WholeLoop {
  static constexpr unsigned kLimit = 1536;
  static constexpr unsigned kSegments = 24;
  struct Segment {
    uint32_t first, end, inputs, first_math;
    uint16_t start;
    uint8_t taken, fallthrough, sense, bit;
    bool branch;
  };
  uint32_t pc, last, count;
  Segment segments[kSegments];
  uint32_t words[kLimit];
  ScalarRegion::Pair ops[kLimit + kSegments];
};
