/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/cpu/compiler/passes/unaligned_vector_combination_pass.h"

#include <utility>

namespace xe {
namespace cpu {
namespace compiler {
namespace passes {

using namespace xe::cpu::hir;

namespace {

constexpr int64_t kVectorSize = 16;

// |size| bytes at |base| + |offset|. A constant address has no base.
struct Range {
  const Value* base;
  int64_t offset;
  int64_t size;

  // Views of the same physical memory are further apart than this.
  static constexpr int64_t kMaxDistance = 0x1000000;

  bool IsApartFrom(const Range& other) const {
    const int64_t distance = other.offset - offset;
    return base == other.base &&
           (distance >= size
                ? distance < kMaxDistance
                : -distance >= other.size && -distance < kMaxDistance);
  }
};

Range GetRange(const Value* address, int64_t size) {
  int64_t offset = 0;
  while (!address->IsConstant() && address->def &&
         address->def->GetOpcodeNum() == OPCODE_ADD) {
    const Value* a = address->def->src1.value;
    const Value* b = address->def->src2.value;
    if (a->IsConstant()) {
      std::swap(a, b);
    }
    if (!b->IsConstant()) {
      break;
    }
    offset += b->constant.i64;
    address = a;
  }
  if (address->IsConstant()) {
    return {nullptr, offset + address->constant.i64, size};
  }
  return {address, offset, size};
}

// The 16 bytes that a half belongs to.
Range GetVectorRange(const Instr* half) {
  Range range = GetRange(half->src1.value, kVectorSize);
  if (half->GetOpcodeNum() == OPCODE_LVR ||
      half->GetOpcodeNum() == OPCODE_STVR) {
    range.offset -= kVectorSize;
  }
  return range;
}

bool IsSameVector(const Instr* a, const Instr* b) {
  const Range range = GetVectorRange(a), other = GetVectorRange(b);
  return range.base == other.base && range.offset == other.offset;
}

// Whether a load, or with |is_store| a store, of |range| can move across |i|.
bool CanCross(const Instr* i, const Range& range, bool is_store) {
  if (i->GetOpcodeInfo()->flags & OPCODE_FLAG_VOLATILE) {
    return false;
  }
  switch (i->GetOpcodeNum()) {
    case OPCODE_LOAD:
      return !is_store || GetRange(i->src1.value, GetTypeSize(i->dest->type))
                              .IsApartFrom(range);
    case OPCODE_LVL:
    case OPCODE_LVR:
      return !is_store || GetVectorRange(i).IsApartFrom(range);
    case OPCODE_STORE:
      return GetRange(i->src1.value, GetTypeSize(i->src2.value->type))
          .IsApartFrom(range);
    case OPCODE_STVL:
    case OPCODE_STVR:
      return GetVectorRange(i).IsApartFrom(range);
    case OPCODE_LOAD_OFFSET:
      return !is_store;
    default:
      return !(i->GetOpcodeInfo()->flags & OPCODE_FLAG_MEMORY);
  }
}

// Whether nothing uses |value|, or only |except|. Context promotion leaves
// assignments that nothing reads, which go.
bool IsUnused(Value* value, const Instr* except) {
  Value::Use* next;
  for (Value::Use* use = value->use_head; use; use = next) {
    next = use->next;
    Instr* user = use->instr;
    if (user->GetOpcodeNum() == OPCODE_ASSIGN && !user->dest->use_head) {
      user->Replace(&OPCODE_NOP_info, 0);
    } else if (user != except) {
      return false;
    }
  }
  return true;
}

// v2 = loadv_left v1
// v3 = loadv_right v1 + 16
// v4 = or v2, v3
void CombineLoad(Instr* i) {
  Instr* left = i->src1.value->def;
  Instr* right = i->src2.value->def;
  if (!left || !right) {
    return;
  }
  if (left->GetOpcodeNum() == OPCODE_LVR) {
    std::swap(left, right);
  }
  if (left->GetOpcodeNum() != OPCODE_LVL ||
      right->GetOpcodeNum() != OPCODE_LVR || left->block != i->block ||
      right->block != i->block || !IsSameVector(left, right) ||
      (!IsUnused(left->dest, i) && !IsUnused(right->dest, i))) {
    return;
  }
  Instr* second = i->prev;
  while (second != left && second != right) {
    second = second->prev;
  }
  const Instr* first = second == left ? right : left;
  const Range range = GetVectorRange(left);
  for (const Instr* between = second->prev; between != first;
       between = between->prev) {
    if (!CanCross(between, range, false)) {
      return;
    }
  }
  Value* address = left->src1.value;
  i->Replace(&OPCODE_LOAD_info, LOAD_STORE_BYTE_SWAP);
  i->set_src1(address);
  i->MoveBefore(second);
  // A load that nothing uses stays for its fault, which this one has too.
  for (Instr* half : {left, right}) {
    if (IsUnused(half->dest, nullptr)) {
      half->UnlinkAndNOP();
    }
  }
}

// storev_left v1, v2
// storev_right v1 + 16, v2
void CombineStore(Instr* i) {
  const Opcode other =
      i->GetOpcodeNum() == OPCODE_STVL ? OPCODE_STVR : OPCODE_STVL;
  const Range range = GetVectorRange(i);
  for (Instr* first = i->prev; first; first = first->prev) {
    if (first->GetOpcodeNum() == other && first->src2.value == i->src2.value &&
        IsSameVector(first, i)) {
      Value* address = (other == OPCODE_STVL ? first : i)->src1.value;
      Value* value = i->src2.value;
      i->Replace(&OPCODE_STORE_info, LOAD_STORE_BYTE_SWAP);
      i->set_src1(address);
      i->set_src2(value);
      first->UnlinkAndNOP();
      return;
    }
    if (!CanCross(first, range, true)) {
      return;
    }
  }
}

}  // namespace

bool UnalignedVectorCombinationPass::Run(HIRBuilder* builder) {
  for (Block* block = builder->first_block(); block; block = block->next) {
    Instr* next;
    for (Instr* i = block->instr_head; i; i = next) {
      next = i->next;
      switch (i->GetOpcodeNum()) {
        case OPCODE_OR:
          if (i->dest->type == VEC128_TYPE) {
            CombineLoad(i);
          }
          break;
        case OPCODE_STVL:
        case OPCODE_STVR:
          CombineStore(i);
          break;
        default:
          break;
      }
    }
  }
  return true;
}

}  // namespace passes
}  // namespace compiler
}  // namespace cpu
}  // namespace xe
