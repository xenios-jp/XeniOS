/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2014 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_CPU_BACKEND_MACHINE_INFO_H_
#define XENIA_CPU_BACKEND_MACHINE_INFO_H_

#include <cstdint>

namespace xe {
namespace cpu {
namespace backend {

struct MachineInfo {
  bool supports_extended_load_store;
  // Acts on DELAY_EXECUTION_INJECTED (SpinWaitInjectionPass).
  bool supports_spin_wait_release;
  // COMPARE_EQ, COMPARE_SLT and COMPARE_SGT of floats are false when either
  // operand is a NaN, and IS_UNORDERED is implemented.
  bool supports_ordered_float_compare;
  // LOAD and STORE take a vector at any address.
  bool supports_unaligned_vectors;

  struct RegisterSet {
    enum Types {
      INT_TYPES = (1 << 1),
      FLOAT_TYPES = (1 << 2),
      VEC_TYPES = (1 << 3),
    };
    uint8_t id;
    char name[4];
    uint32_t types;
    uint32_t count;
  } register_sets[8];
};

}  // namespace backend
}  // namespace cpu
}  // namespace xe

#endif  // XENIA_CPU_BACKEND_MACHINE_INFO_H_
