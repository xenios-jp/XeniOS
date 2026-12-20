/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// A guest thread owns its traces. A plan holds data and pointers to ordinary
// precompiled handlers. No executable memory is allocated or modified.
struct TracePlan;
using TraceSlots = TracePlan;
struct TracePlan {
  struct Gprs {
    uint64_t a, b;
  };
  struct Fprs {
    double a, b;
  };
  struct Node;
  using Step = uint64_t(XE_INTERP_TAIL*)(Context*, DispatchCache*, const Node*,
                                         uint32_t, Gprs, Fprs, Mapping);
  struct Node {
    Step fn;
    const TraceSlots* plan;
    // Only trace guards and trace control-flow handlers call this accessor.
    const TracePlan* trace() const {
      return static_cast<const TracePlan*>(plan);
    }
    uint32_t pc, word, imm;
    uint8_t x, y, d, z;
  };
  static_assert(sizeof(Node) == 32);
  static constexpr uint8_t none = 64;
  static constexpr unsigned limit = 768;
  static constexpr unsigned branches = 32;
  uint32_t head, count, origin;
  uint8_t gi[2], fi[2];
  uint8_t publish;
  mutable bool invalid = false;
  uint32_t code[limit];
  Node steps[limit + branches + 2];
};
