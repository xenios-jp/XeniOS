/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_CPU_BACKEND_A64_A64_CONDITION_REGISTER_H_
#define XENIA_CPU_BACKEND_A64_A64_CONDITION_REGISTER_H_

#include "xenia/cpu/hir/hir_builder.h"

#include "xbyak_aarch64.h"

namespace xe {
namespace cpu {
namespace backend {
namespace a64 {

class A64Emitter;

// Few of the bits a guest compare sets are ever read, so the four stores of a
// compare become one OPCODE_STORE_CONDITION, which leaves the compare's result
// in the field (see PPCContext::kConditionResult). Marks what other code has to
// do before it reads or writes a single bit of a field that may hold one.
// Planned after register allocation.
void PlanConditionRegister(hir::HIRBuilder* builder);

// Emits all of a LOAD_CONTEXT that reads a bit of a field in either form, or
// what has to come before a LOAD_CONTEXT or STORE_CONTEXT, and returns whether
// it was all. Leaves NZCV alone.
bool EmitConditionAccess(A64Emitter& e, const hir::Instr* instr,
                         const Xbyak_aarch64::WReg& reg);

}  // namespace a64
}  // namespace backend
}  // namespace cpu
}  // namespace xe

#endif  // XENIA_CPU_BACKEND_A64_A64_CONDITION_REGISTER_H_
