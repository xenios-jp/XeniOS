/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/cpu/backend/a64/a64_condition_register.h"

#include <algorithm>
#include <cstddef>
#include <vector>

#include "xenia/cpu/backend/a64/a64_emitter.h"
#include "xenia/cpu/backend/a64/a64_op.h"
#include "xenia/cpu/backend/a64/a64_seq_util.h"
#include "xenia/cpu/backend/a64/a64_sequences.h"
#include "xenia/cpu/ppc/ppc_context.h"

namespace xe {
namespace cpu {
namespace backend {
namespace a64 {

using namespace xe::cpu::hir;
using namespace Xbyak_aarch64;
using ppc::PPCContext;

volatile int anchor_condition_register = 0;

namespace {

constexpr uint32_t kFields = 8;
constexpr uint32_t kFieldsBegin = offsetof(PPCContext, cr0);
constexpr uint32_t kFieldsEnd = kFieldsBegin + kFields * 4;
constexpr uint32_t kSummaryOverflow = offsetof(PPCContext, xer_so);
constexpr uint32_t kResultBit = 29;
static_assert(PPCContext::kConditionResult == 1u << kResultBit);

// Instr::backend_flags of a LOAD_CONTEXT or STORE_CONTEXT.
enum : uint16_t {
  // The field's bits are bytes here.
  kAccessPlain = 0,
  // The bits go to bytes first.
  kAccessExpands = 1,
  // Reads the bit out of either form.
  kAccessReadsEither = 2,
};

// Instr::flags of a STORE_CONDITION.
enum : uint16_t {
  kConditionFieldMask = 7,
  kConditionSigned = 1 << 3,
};

bool IsField(uint32_t offset) {
  return offset >= kFieldsBegin && offset < kFieldsEnd;
}

class Planner {
 public:
  void PlanBlock(Block* block) {
    for (Field& field : fields_) {
      field = Field();
    }
    summary_overflow_.clear();
    uint32_t ordinal = 0;
    last_observer_ = 0;
    Instr* next;
    for (Instr* i = block->instr_head; i; i = next) {
      next = i->next;
      i->ordinal = ++ordinal;
      switch (i->GetOpcodeNum()) {
        case OPCODE_LOAD_CONTEXT:
          Load(i);
          continue;
        case OPCODE_STORE_CONTEXT:
          Store(i);
          continue;
        case OPCODE_ASSIGN:
          if (HoldsSummaryOverflow(i->src1.value)) {
            summary_overflow_.push_back(i->dest);
          }
          continue;
        default:
          break;
      }
      // A guest access can fault, and the guest's handlers see the fields as
      // they were before it. They may only leave bytes in them.
      const uint32_t flags = i->opcode->flags;
      if (flags &
          (OPCODE_FLAG_MEMORY | OPCODE_FLAG_VOLATILE | OPCODE_FLAG_BRANCH)) {
        CloseAll(ordinal);
      }
      if (flags & OPCODE_FLAG_VOLATILE) {
        for (Field& field : fields_) {
          field = Field();
        }
        summary_overflow_.clear();
      }
    }
    CloseAll(ordinal);
  }

 private:
  struct Field {
    // The stores since anything else could see the field.
    std::vector<Instr*> stores;
    // Whether the bits are known to be bytes.
    bool expanded = false;
    // The only load so far that reads either form.
    Instr* first_load = nullptr;
    // The last instruction a store of the whole field may not move above.
    uint32_t last_access = 0;
  };

  bool HoldsSummaryOverflow(const Value* value) const {
    return std::find(summary_overflow_.begin(), summary_overflow_.end(),
                     value) != summary_overflow_.end();
  }

  // Ends the run of stores to a field, which left some of its bits alone.
  void Close(Field& field) {
    if (field.stores.empty()) {
      return;
    }
    if (!field.expanded) {
      field.stores.front()->backend_flags = kAccessExpands;
      field.expanded = true;
    }
    field.stores.clear();
  }

  void CloseAll(uint32_t ordinal) {
    for (Field& field : fields_) {
      Close(field);
    }
    last_observer_ = ordinal;
  }

  void Load(Instr* i) {
    const uint32_t offset = static_cast<uint32_t>(i->src1.offset);
    if (offset == kSummaryOverflow) {
      summary_overflow_.push_back(i->dest);
      return;
    }
    if (!IsField(offset)) {
      return;
    }
    assert_true(i->dest->type == INT8_TYPE);
    Field& field = fields_[(offset - kFieldsBegin) / 4];
    Close(field);
    field.last_access = i->ordinal;
    if (field.expanded) {
      return;
    }
    if (field.first_load) {
      // Another one: expanding costs less than telling the forms apart twice.
      field.first_load->backend_flags = kAccessExpands;
      field.expanded = true;
      return;
    }
    i->backend_flags = kAccessReadsEither;
    field.first_load = i;
  }

  void Store(Instr* i) {
    const uint32_t offset = static_cast<uint32_t>(i->src1.offset);
    if (offset == kSummaryOverflow) {
      // Results take SO from there, so they are expanded first.
      CloseAll(i->ordinal);
      i->backend_flags = kAccessExpands;
      summary_overflow_.assign(1, i->src2.value);
      return;
    }
    if (!IsField(offset)) {
      return;
    }
    assert_true(i->src2.value->type == INT8_TYPE);
    Field& field = fields_[(offset - kFieldsBegin) / 4];
    Instr* bits[4] = {};
    field.stores.push_back(i);
    for (Instr* store : field.stores) {
      bits[(store->src1.offset - kFieldsBegin) % 4] = store;
    }
    if (!bits[0] || !bits[1] || !bits[2] || !bits[3]) {
      return;
    }
    const uint32_t last_access = i->ordinal;
    // Four stores leave bytes whatever was there before.
    const bool result =
        field.stores.size() == 4 && StoreResult(field, offset, bits);
    field = Field();
    field.expanded = !result;
    field.last_access = last_access;
  }

  // Turns the four stores of a compare into one of its result.
  bool StoreResult(const Field& field, uint32_t offset, Instr* const bits[4]) {
    Value* const lt = bits[0]->src2.value;
    Value* const gt = bits[1]->src2.value;
    Value* const eq = bits[2]->src2.value;
    if (!HoldsSummaryOverflow(bits[3]->src2.value) || gt->IsConstant() ||
        eq->IsConstant() || !gt->def || !eq->def) {
      return false;
    }
    uint16_t flags = (offset - kFieldsBegin) / 4;
    Value* lhs = nullptr;
    Value* rhs = nullptr;
    Instr* first = eq->def;
    const Opcode gt_opcode = gt->def->GetOpcodeNum();
    const Opcode eq_opcode = eq->def->GetOpcodeNum();
    if (lt->IsConstant()) {
      if (!lt->IsConstantZero()) {
        return false;
      }
      if (eq_opcode == OPCODE_COMPARE_EQ && gt_opcode == OPCODE_COMPARE_NE) {
        // Unsigned against zero.
        lhs = eq->def->src1.value;
        rhs = eq->def->src2.value;
        if (!rhs->IsConstantZero() || !IsSameOperands(gt->def, lhs, rhs)) {
          return false;
        }
        first = Earlier(first, gt->def);
      } else if (eq_opcode == OPCODE_XOR && eq->def->src1.value == gt &&
                 eq->def->src2.value->IsConstant() &&
                 eq->def->src2.value->constant.u8 == 1) {
        // The same of a truth.
        lhs = gt;
        rhs = eq->def->src2.value;
      } else {
        return false;
      }
    } else {
      if (!lt->def || eq_opcode != OPCODE_COMPARE_EQ) {
        return false;
      }
      const Opcode lt_opcode = lt->def->GetOpcodeNum();
      if (lt_opcode == OPCODE_COMPARE_SLT && gt_opcode == OPCODE_COMPARE_SGT) {
        flags |= kConditionSigned;
      } else if (lt_opcode != OPCODE_COMPARE_ULT ||
                 gt_opcode != OPCODE_COMPARE_UGT) {
        return false;
      }
      lhs = eq->def->src1.value;
      rhs = eq->def->src2.value;
      if (!IsSameOperands(lt->def, lhs, rhs) ||
          !IsSameOperands(gt->def, lhs, rhs)) {
        return false;
      }
      first = Earlier(first, Earlier(lt->def, gt->def));
    }
    if (lhs->IsConstant() ||
        (lhs != gt && lhs->type != INT32_TYPE && lhs->type != INT64_TYPE)) {
      return false;
    }
    // The operands are only sure to be in their registers up to the compare.
    if (first->block != bits[0]->block || first->ordinal <= last_observer_ ||
        first->ordinal <= field.last_access) {
      return false;
    }
    Value* const values[] = {eq, gt, lt, bits[3]->src2.value};
    Instr* store = field.stores.back();
    for (Instr* bit : field.stores) {
      if (bit != store) {
        bit->UnlinkAndNOP();
      }
    }
    store->Replace(&OPCODE_STORE_CONDITION_info, flags);
    store->set_src1(lhs);
    store->set_src2(rhs);
    store->MoveBefore(first);
    store->ordinal = first->ordinal;
    for (Value* value : values) {
      if (!value->IsConstant() && !value->use_head && value->def) {
        value->def->UnlinkAndNOP();
      }
    }
    return true;
  }

  static bool IsSameOperands(const Instr* i, const Value* lhs,
                             const Value* rhs) {
    return i->src1.value == lhs &&
           (i->src2.value == rhs ||
            (rhs->IsConstant() && i->src2.value->IsEqual(rhs)));
  }

  static Instr* Earlier(Instr* a, Instr* b) {
    return a->ordinal < b->ordinal ? a : b;
  }

  Field fields_[kFields];
  // Values that hold what XER[SO] holds.
  std::vector<const Value*> summary_overflow_;
  uint32_t last_observer_ = 0;
};

uint32_t ConditionField(uint32_t offset) { return offset & ~3u; }

// Turns the result in w0 into bytes in w1, with SO from `so`. Clobbers w2.
void EmitExpand(A64Emitter& e, const WReg& so) {
  e.mvn(e.w1, e.w0);
  e.lsr(e.w1, e.w1, 31);
  e.lsr(e.w2, e.w0, 31);
  e.bic(e.w2, e.w2, e.w0);
  e.bfi(e.w1, e.w2, 8, 1);
  e.bfi(e.w1, e.w0, 16, 1);
  e.bfi(e.w1, so, 24, 1);
}

// Turns the field into bytes if it holds a result.
void EmitExpandField(A64Emitter& e, uint32_t offset) {
  const uint32_t field = ConditionField(offset);
  Xbyak_aarch64::Label& after = e.NewCachedLabel();
  Xbyak_aarch64::Label& expand =
      e.AddToTail([field, &after](A64Emitter& e, Xbyak_aarch64::Label&) {
        e.ldrb(e.w3, ptr(e.GetContextReg(), kSummaryOverflow));
        EmitExpand(e, e.w3);
        e.str(e.w1, ptr(e.GetContextReg(), field));
        e.b(after);
      });
  e.ldr(e.w0, ptr(e.GetContextReg(), field));
  e.tbnz(e.w0, kResultBit, expand);
  e.L(after);
}

// Turns every result into bytes if XER[SO] is about to change.
void EmitExpandAll(A64Emitter& e, const Instr* instr, const WReg& value) {
  Xbyak_aarch64::Label& after = e.NewCachedLabel();
  Xbyak_aarch64::Label& expand =
      e.AddToTail([&after](A64Emitter& e, Xbyak_aarch64::Label&) {
        Xbyak_aarch64::Label next, skip;
        e.ldrb(e.w3, ptr(e.GetContextReg(), kSummaryOverflow));
        e.mov(e.w8, uint64_t(kFieldsEnd - 4));
        e.L(next);
        e.ldr(e.w0, ptr(e.GetContextReg(), e.x8));
        e.tbz(e.w0, kResultBit, skip);
        EmitExpand(e, e.w3);
        e.str(e.w1, ptr(e.GetContextReg(), e.x8));
        e.L(skip);
        static_assert(kFieldsBegin == 0);
        e.sub(e.x8, e.x8, 4);
        e.tbz(e.x8, 63, next);
        e.b(after);
      });
  e.ldrb(e.w0, ptr(e.GetContextReg(), kSummaryOverflow));
  const Value* stored = instr->src2.value;
  if (!stored->IsConstant()) {
    e.eor(e.w0, e.w0, value);
  } else if (stored->constant.u8) {
    e.eor(e.w0, e.w0, 1);
  }
  e.cbnz(e.w0, expand);
  e.L(after);
}

template <typename Src>
void EmitCompare(A64Emitter& e, const Src& lhs, const Src& rhs) {
  if (rhs.is_constant) {
    EmitCmpConstant(e, lhs, rhs.constant());
  } else {
    e.cmp(lhs, rhs);
  }
}

template <typename Src>
void EmitStoreCondition(A64Emitter& e, const Instr* instr, const Src& lhs,
                        const Src& rhs) {
  const uint32_t field =
      kFieldsBegin + (instr->flags & kConditionFieldMask) * 4;
  const bool is_signed = (instr->flags & kConditionSigned) != 0;
  static_assert(PPCContext::kConditionGreater == 0xE0000000);
  static_assert(PPCContext::kConditionEqual ==
                PPCContext::kConditionGreater + 1);
  static_assert(PPCContext::kConditionLess ==
                0u - PPCContext::kConditionGreater);
  EmitCompare(e, lhs, rhs);
  e.csinc(e.w0, e.w7, e.w7, NE);
  if (is_signed || !rhs.is_constant || rhs.constant()) {
    e.csneg(e.w0, e.w0, e.w7, is_signed ? GE : HS);
  }
  e.str(e.w0, ptr(e.GetContextReg(), field));
}

}  // namespace

void PlanConditionRegister(HIRBuilder* builder) {
  Planner planner;
  for (Block* block = builder->first_block(); block; block = block->next) {
    planner.PlanBlock(block);
  }
}

bool EmitConditionAccess(A64Emitter& e, const Instr* instr, const WReg& reg) {
  if (instr->backend_flags == kAccessPlain) {
    return false;
  }
  const uint32_t offset = static_cast<uint32_t>(instr->src1.offset);
  if (offset == kSummaryOverflow) {
    EmitExpandAll(e, instr, reg);
    return false;
  }
  if (instr->backend_flags == kAccessExpands) {
    EmitExpandField(e, offset);
    return false;
  }
  const uint32_t bit = offset % 4;
  Xbyak_aarch64::Label& after = e.NewCachedLabel();
  Xbyak_aarch64::Label& bytes =
      e.AddToTail([bit, reg, &after](A64Emitter& e, Xbyak_aarch64::Label&) {
        e.ubfx(reg, e.w0, bit * 8, 8);
        e.b(after);
      });
  e.ldr(e.w0, ptr(e.GetContextReg(), ConditionField(offset)));
  e.tbz(e.w0, kResultBit, bytes);
  switch (bit) {
    case 0:
      e.mvn(reg, e.w0);
      e.lsr(reg, reg, 31);
      break;
    case 1:
      e.lsr(reg, e.w0, 31);
      e.bic(reg, reg, e.w0);
      break;
    case 2:
      e.and_(reg, e.w0, 1);
      break;
    default:
      e.ldrb(reg, ptr(e.GetContextReg(), kSummaryOverflow));
      break;
  }
  e.L(after);
  return true;
}

// ============================================================================
// OPCODE_STORE_CONDITION
// ============================================================================
struct STORE_CONDITION_I8
    : Sequence<STORE_CONDITION_I8,
               I<OPCODE_STORE_CONDITION, VoidOp, I8Op, I8Op>> {
  // A truth, greater or equal.
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    e.tst(i.src1, 1);
    e.csinc(e.w0, e.w7, e.w7, NE);
    e.str(e.w0, ptr(e.GetContextReg(),
                    kFieldsBegin + (i.instr->flags & kConditionFieldMask) * 4));
  }
};
struct STORE_CONDITION_I32
    : Sequence<STORE_CONDITION_I32,
               I<OPCODE_STORE_CONDITION, VoidOp, I32Op, I32Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    EmitStoreCondition(e, i.instr, i.src1, i.src2);
  }
};
struct STORE_CONDITION_I64
    : Sequence<STORE_CONDITION_I64,
               I<OPCODE_STORE_CONDITION, VoidOp, I64Op, I64Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    EmitStoreCondition(e, i.instr, i.src1, i.src2);
  }
};
EMITTER_OPCODE_TABLE(OPCODE_STORE_CONDITION, STORE_CONDITION_I8,
                     STORE_CONDITION_I32, STORE_CONDITION_I64);

}  // namespace a64
}  // namespace backend
}  // namespace cpu
}  // namespace xe
