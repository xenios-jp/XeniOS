/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/cpu/backend/a64/a64_code_cache.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <vector>

#include "xenia/base/assert.h"
#include "xenia/base/logging.h"
#include "xenia/base/math.h"
#include "xenia/base/platform.h"

// libgcc/libunwind APIs for registering DWARF .eh_frame unwind info.
// libgcc takes a pointer to a [CIE | FDEs | terminator] section and walks it.
// Apple/LLVM libunwind takes a single FDE pointer and must be called once
// per FDE, so on XE_PLATFORM_APPLE we walk the buffer ourselves.
extern "C" void __register_frame(void*);
extern "C" void __deregister_frame(void*);

#if XE_PLATFORM_APPLE
#include <dlfcn.h>

// From LLVM's libunwind, not in Apple's headers, so looked up at run time.
struct unw_dynamic_unwind_sections {
  uintptr_t dso_base;
  uintptr_t dwarf_section;
  size_t dwarf_section_length;
  uintptr_t compact_unwind_section;
  size_t compact_unwind_section_length;
};
using FindUnwindSections = int (*)(uintptr_t pc,
                                   unw_dynamic_unwind_sections* info);
#endif

namespace xe {
namespace cpu {
namespace backend {
namespace a64 {

// Maximum size of DWARF .eh_frame data per function (CIE + FDE + terminator).
static constexpr uint32_t kMaxUnwindInfoSize = 128;

// DWARF register numbers for AArch64.
static constexpr uint8_t kDwarfRegX19 = 19;
static constexpr uint8_t kDwarfRegX20 = 20;
static constexpr uint8_t kDwarfRegX21 = 21;
static constexpr uint8_t kDwarfRegX22 = 22;
static constexpr uint8_t kDwarfRegX23 = 23;
static constexpr uint8_t kDwarfRegX24 = 24;
static constexpr uint8_t kDwarfRegX25 = 25;
static constexpr uint8_t kDwarfRegX26 = 26;
static constexpr uint8_t kDwarfRegX27 = 27;
static constexpr uint8_t kDwarfRegX28 = 28;
static constexpr uint8_t kDwarfRegFP = 29;  // x29 / frame pointer
static constexpr uint8_t kDwarfRegLR = 30;  // x30 / link register
static constexpr uint8_t kDwarfRegSP = 31;  // stack pointer
static constexpr uint8_t kDwarfRegD8 = 72;  // d8-d15 are callee-saved
static constexpr uint8_t kDwarfRegD9 = 73;
static constexpr uint8_t kDwarfRegD10 = 74;
static constexpr uint8_t kDwarfRegD11 = 75;
static constexpr uint8_t kDwarfRegD12 = 76;
static constexpr uint8_t kDwarfRegD13 = 77;
static constexpr uint8_t kDwarfRegD14 = 78;
static constexpr uint8_t kDwarfRegD15 = 79;

// DWARF CFA opcodes.
static constexpr uint8_t kDW_CFA_advance_loc1 = 0x02;
static constexpr uint8_t kDW_CFA_advance_loc2 = 0x03;
static constexpr uint8_t kDW_CFA_offset_extended = 0x05;
static constexpr uint8_t kDW_CFA_def_cfa = 0x0c;
static constexpr uint8_t kDW_CFA_def_cfa_offset = 0x0e;
static constexpr uint8_t kDW_CFA_nop = 0x00;

// DWARF pointer encoding constants.
static constexpr uint8_t kDW_EH_PE_pcrel = 0x10;
static constexpr uint8_t kDW_EH_PE_sdata4 = 0x0b;

static size_t WriteULEB128(uint8_t* p, uint64_t value) {
  size_t count = 0;
  do {
    uint8_t byte = value & 0x7F;
    value >>= 7;
    if (value) {
      byte |= 0x80;
    }
    p[count++] = byte;
  } while (value);
  return count;
}

static size_t WriteSLEB128(uint8_t* p, int64_t value) {
  size_t count = 0;
  bool more = true;
  while (more) {
    uint8_t byte = value & 0x7F;
    value >>= 7;
    if ((value == 0 && !(byte & 0x40)) || (value == -1 && (byte & 0x40))) {
      more = false;
    } else {
      byte |= 0x80;
    }
    p[count++] = byte;
  }
  return count;
}

class PosixA64CodeCache : public A64CodeCache {
 public:
  PosixA64CodeCache();
  ~PosixA64CodeCache() override;

  bool Initialize() override;

  void* LookupUnwindInfo(uint64_t host_pc) override { return nullptr; }

 private:
  UnwindReservation RequestUnwindReservation(uint8_t* entry_address) override;
  void PlaceCode(uint32_t guest_address, void* machine_code,
                 const EmitFunctionInfo& func_info, void* code_execute_address,
                 UnwindReservation unwind_reservation) override;

  void InitializeUnwindEntry(uint8_t* unwind_entry_address,
                             void* code_execute_address,
                             const EmitFunctionInfo& func_info);

#if XE_PLATFORM_APPLE
  // The unwinder goes through every registered frame for every step through
  // generated code, so it asks for the function by address instead where it
  // can. It calls this on any throwing thread, also while another one places
  // code, so nothing is locked: functions are only ever added, in address
  // order, and count once their unwind info is written.
  bool StartUnwindLookup();
  void StopUnwindLookup();
  static int FindUnwindInfo(uintptr_t pc, unw_dynamic_unwind_sections* info);
  static std::atomic<PosixA64CodeCache*> unwind_lookup_cache_;
  // The offset of each function's code in the high half, of its unwind info in
  // the low. Null while the frames are registered one by one.
  std::unique_ptr<uint64_t[]> unwind_lookup_;
  std::atomic<uint32_t> unwind_lookup_count_{0};
#endif
  std::vector<void*> registered_frames_;
  uint32_t unwind_table_count_ = 0;
};

std::unique_ptr<A64CodeCache> A64CodeCache::Create() {
  return std::make_unique<PosixA64CodeCache>();
}

PosixA64CodeCache::PosixA64CodeCache() = default;

PosixA64CodeCache::~PosixA64CodeCache() {
#if XE_PLATFORM_APPLE
  StopUnwindLookup();
#endif
  // Last first: on Apple's systems each call goes through all frames that are
  // left, and moves those registered after the one it removes.
  for (auto it = registered_frames_.rbegin(); it != registered_frames_.rend();
       ++it) {
    __deregister_frame(*it);
  }
}

bool PosixA64CodeCache::Initialize() {
  if (!A64CodeCache::Initialize()) {
    return false;
  }
#if XE_PLATFORM_APPLE
  if (StartUnwindLookup()) {
    return true;
  }
#endif
  registered_frames_.reserve(kMaximumFunctionCount);
  return true;
}

#if XE_PLATFORM_APPLE
std::atomic<PosixA64CodeCache*> PosixA64CodeCache::unwind_lookup_cache_;

bool PosixA64CodeCache::StartUnwindLookup() {
  auto add = reinterpret_cast<int (*)(FindUnwindSections)>(
      dlsym(RTLD_DEFAULT, "__unw_add_find_dynamic_unwind_sections"));
  // What StopUnwindLookup needs.
  if (!add ||
      !dlsym(RTLD_DEFAULT, "__unw_remove_find_dynamic_unwind_sections") ||
      !dlsym(RTLD_DEFAULT, "__unw_remove_dynamic_eh_frame_section")) {
    return false;
  }
  PosixA64CodeCache* none = nullptr;
  if (!unwind_lookup_cache_.compare_exchange_strong(none, this)) {
    return false;
  }
  if (add(FindUnwindInfo)) {
    unwind_lookup_cache_ = nullptr;
    return false;
  }
  unwind_lookup_ =
      std::make_unique_for_overwrite<uint64_t[]>(kMaximumFunctionCount);
  return true;
}

void PosixA64CodeCache::StopUnwindLookup() {
  if (!unwind_lookup_) {
    return;
  }
  reinterpret_cast<int (*)(FindUnwindSections)>(
      dlsym(RTLD_DEFAULT, "__unw_remove_find_dynamic_unwind_sections"))(
      FindUnwindInfo);
  // The unwinder keeps what it was told about this base, and the next cache can
  // get the same addresses.
  reinterpret_cast<void (*)(uintptr_t)>(
      dlsym(RTLD_DEFAULT, "__unw_remove_dynamic_eh_frame_section"))(
      reinterpret_cast<uintptr_t>(generated_code_execute_base_));
  unwind_lookup_cache_ = nullptr;
}

int PosixA64CodeCache::FindUnwindInfo(uintptr_t pc,
                                      unw_dynamic_unwind_sections* info) {
  const auto* cache = unwind_lookup_cache_.load(std::memory_order_acquire);
  if (!cache) {
    return 0;
  }
  const uintptr_t base =
      reinterpret_cast<uintptr_t>(cache->generated_code_execute_base_);
  const uint64_t* begin = cache->unwind_lookup_.get();
  const uint64_t* end =
      begin + cache->unwind_lookup_count_.load(std::memory_order_acquire);
  if (pc < base || pc - base >= kGeneratedCodeSize || begin == end) {
    return 0;
  }
  const uint32_t offset = uint32_t(pc - base);
  const uint64_t* next =
      std::upper_bound(begin, end, uint64_t(offset) << 32 | UINT32_MAX);
  if (next == begin || offset >= uint32_t(next[-1])) {
    return 0;
  }
  const uintptr_t unwind = base + uint32_t(next[-1]);
  // The CIE and the FDE, without the terminator.
  size_t length = 4 + *reinterpret_cast<const uint32_t*>(unwind);
  length += 4 + *reinterpret_cast<const uint32_t*>(unwind + length);
  *info = {base, unwind, length, 0, 0};
  return 1;
}
#endif

A64CodeCache::UnwindReservation PosixA64CodeCache::RequestUnwindReservation(
    uint8_t* entry_address) {
#if defined(NDEBUG)
  if (unwind_table_count_ >= kMaximumFunctionCount) {
    xe::FatalError(
        "Unwind table count exceeded maximum! Please report this to "
        "Xenia developers");
  }
#else
  assert_false(unwind_table_count_ >= kMaximumFunctionCount);
#endif
  UnwindReservation unwind_reservation;
  unwind_reservation.data_size = xe::round_up(kMaxUnwindInfoSize, 16);
  unwind_reservation.table_slot = unwind_table_count_++;
  unwind_reservation.entry_address = entry_address;
  return unwind_reservation;
}

void PosixA64CodeCache::PlaceCode(uint32_t guest_address, void* machine_code,
                                  const EmitFunctionInfo& func_info,
                                  void* code_execute_address,
                                  UnwindReservation unwind_reservation) {
  InitializeUnwindEntry(unwind_reservation.entry_address, code_execute_address,
                        func_info);

  uint8_t* unwind_execute_address = unwind_reservation.entry_address -
                                    generated_code_write_base_ +
                                    generated_code_execute_base_;
#if XE_PLATFORM_APPLE
  if (unwind_lookup_) {
    const uint32_t count = unwind_lookup_count_.load(std::memory_order_relaxed);
    unwind_lookup_[count] =
        uint64_t(static_cast<uint8_t*>(code_execute_address) -
                 generated_code_execute_base_)
            << 32 |
        uint32_t(unwind_execute_address - generated_code_execute_base_);
    unwind_lookup_count_.store(count + 1, std::memory_order_release);
    return;
  }
  // Walk [CIE | FDE | terminator] and register each FDE individually.
  const uint8_t* p = unwind_reservation.entry_address;
  uint8_t* p_execute = unwind_execute_address;
  while (true) {
    uint32_t length = *reinterpret_cast<const uint32_t*>(p);
    if (length == 0) {
      break;
    }
    uint32_t cie_id_or_ptr = *reinterpret_cast<const uint32_t*>(p + 4);
    if (cie_id_or_ptr != 0) {
      __register_frame(p_execute);
      registered_frames_.push_back(p_execute);
    }
    p += 4 + length;
    p_execute += 4 + length;
  }
#else
  __register_frame(unwind_execute_address);
  registered_frames_.push_back(unwind_execute_address);
#endif
}

void PosixA64CodeCache::InitializeUnwindEntry(
    uint8_t* unwind_entry_address, void* code_execute_address,
    const EmitFunctionInfo& func_info) {
  // Compute execute-side base address of the unwind buffer.
  uint8_t* unwind_execute_base = unwind_entry_address -
                                 generated_code_write_base_ +
                                 generated_code_execute_base_;

  uint8_t* p = unwind_entry_address;
  uint8_t* cie_start = p;

  // === CIE (Common Information Entry) ===
  uint8_t* cie_length_ptr = p;
  p += 4;

  uint8_t* cie_content_start = p;

  // CIE ID = 0.
  *reinterpret_cast<uint32_t*>(p) = 0;
  p += 4;

  // Version = 1.
  *p++ = 1;

  // Augmentation string "zR".
  *p++ = 'z';
  *p++ = 'R';
  *p++ = '\0';

  // Code alignment factor = 4 (ARM64 instructions are 4 bytes).
  p += WriteULEB128(p, 4);

  // Data alignment factor = -8.
  p += WriteSLEB128(p, -8);

  // Return address register = x30 (LR).
  p += WriteULEB128(p, kDwarfRegLR);

  // Augmentation data length = 1.
  p += WriteULEB128(p, 1);

  // FDE pointer encoding: pc-relative, signed 32-bit.
  *p++ = kDW_EH_PE_pcrel | kDW_EH_PE_sdata4;

  // Initial instructions:
  // DW_CFA_def_cfa SP, 0 — at function entry, CFA = SP.
  *p++ = kDW_CFA_def_cfa;
  p += WriteULEB128(p, kDwarfRegSP);
  p += WriteULEB128(p, 0);

  // Pad CIE to pointer-size (8-byte) alignment.
  size_t cie_content_len = static_cast<size_t>(p - cie_content_start);
  size_t cie_padded_len = xe::round_up(cie_content_len, sizeof(void*));
  while (p < cie_content_start + cie_padded_len) {
    *p++ = kDW_CFA_nop;
  }

  *reinterpret_cast<uint32_t*>(cie_length_ptr) =
      static_cast<uint32_t>(p - cie_content_start);

  // === FDE (Frame Description Entry) ===
  uint8_t* fde_length_ptr = p;
  p += 4;

  uint8_t* fde_content_start = p;

  // CIE pointer.
  *reinterpret_cast<uint32_t*>(p) = static_cast<uint32_t>(p - cie_start);
  p += 4;

  // PC begin (pc-relative).
  uint8_t* pc_begin_execute_addr =
      unwind_execute_base + (p - unwind_entry_address);
  *reinterpret_cast<int32_t*>(p) =
      static_cast<int32_t>(reinterpret_cast<intptr_t>(code_execute_address) -
                           reinterpret_cast<intptr_t>(pc_begin_execute_addr));
  p += 4;

  // PC range.
  *reinterpret_cast<uint32_t*>(p) =
      static_cast<uint32_t>(func_info.code_size.total);
  p += 4;

  // Augmentation data length = 0.
  p += WriteULEB128(p, 0);

  // FDE instructions.
  if (func_info.stack_size > 0) {
    // Advance to the instruction after the stack allocation.
    size_t alloc_offset = func_info.prolog_stack_alloc_offset;
    if (alloc_offset > 0) {
      // ARM64 code alignment factor is 4, so divide by 4.
      uint32_t factored_offset = static_cast<uint32_t>(alloc_offset / 4);
      if (factored_offset < 64) {
        *p++ = 0x40 | static_cast<uint8_t>(factored_offset);
      } else if (factored_offset < 256) {
        *p++ = kDW_CFA_advance_loc1;
        *p++ = static_cast<uint8_t>(factored_offset);
      } else {
        *p++ = kDW_CFA_advance_loc2;
        *reinterpret_cast<uint16_t*>(p) =
            static_cast<uint16_t>(factored_offset);
        p += 2;
      }
    }

    // DW_CFA_def_cfa_offset: CFA = SP + stack_size.
    *p++ = kDW_CFA_def_cfa_offset;
    p += WriteULEB128(p, func_info.stack_size);

    if (func_info.is_host_to_guest_thunk) {
      // HostToGuest thunk: encode all callee-saved register save locations.
      // See a64_stack_layout.h for the layout.
      size_t cfa = func_info.stack_size;

      // GPRs: x19-x28 saved as stp pairs at sp+0x00..0x48
      *p++ = 0x80 | kDwarfRegX19;
      p += WriteULEB128(p, (cfa - 0x000) / 8);
      *p++ = 0x80 | kDwarfRegX20;
      p += WriteULEB128(p, (cfa - 0x008) / 8);
      *p++ = 0x80 | kDwarfRegX21;
      p += WriteULEB128(p, (cfa - 0x010) / 8);
      *p++ = 0x80 | kDwarfRegX22;
      p += WriteULEB128(p, (cfa - 0x018) / 8);
      *p++ = 0x80 | kDwarfRegX23;
      p += WriteULEB128(p, (cfa - 0x020) / 8);
      *p++ = 0x80 | kDwarfRegX24;
      p += WriteULEB128(p, (cfa - 0x028) / 8);
      *p++ = 0x80 | kDwarfRegX25;
      p += WriteULEB128(p, (cfa - 0x030) / 8);
      *p++ = 0x80 | kDwarfRegX26;
      p += WriteULEB128(p, (cfa - 0x038) / 8);
      *p++ = 0x80 | kDwarfRegX27;
      p += WriteULEB128(p, (cfa - 0x040) / 8);
      *p++ = 0x80 | kDwarfRegX28;
      p += WriteULEB128(p, (cfa - 0x048) / 8);
      // x29 (FP) and x30 (LR) at sp+0x050, sp+0x058
      *p++ = 0x80 | kDwarfRegFP;
      p += WriteULEB128(p, (cfa - 0x050) / 8);
      *p++ = 0x80 | kDwarfRegLR;
      p += WriteULEB128(p, (cfa - 0x058) / 8);
      // NEON: d8-d15 saved as full q8-q15 via stp pairs at sp+0x060..0xDF.
      // Each Q is 16 bytes; d8-d15 are the low 64 bits of q8-q15.
      // stp q8,q9 at sp+0x060: d8=sp+0x060, d9=sp+0x070
      // stp q10,q11 at sp+0x080: d10=sp+0x080, d11=sp+0x090
      // stp q12,q13 at sp+0x0A0: d12=sp+0x0A0, d13=sp+0x0B0
      // stp q14,q15 at sp+0x0C0: d14=sp+0x0C0, d15=sp+0x0D0
      // d8-d15 are DWARF regs 72-79; the 0x80|reg shorthand only fits regs
      // < 64, so encode them with DW_CFA_offset_extended (op, regULEB,
      // offULEB).
      auto emit_offset_extended = [&p](uint8_t reg, uint64_t factored_offset) {
        *p++ = kDW_CFA_offset_extended;
        p += WriteULEB128(p, reg);
        p += WriteULEB128(p, factored_offset);
      };
      emit_offset_extended(kDwarfRegD8, (cfa - 0x060) / 8);
      emit_offset_extended(kDwarfRegD9, (cfa - 0x070) / 8);
      emit_offset_extended(kDwarfRegD10, (cfa - 0x080) / 8);
      emit_offset_extended(kDwarfRegD11, (cfa - 0x090) / 8);
      emit_offset_extended(kDwarfRegD12, (cfa - 0x0A0) / 8);
      emit_offset_extended(kDwarfRegD13, (cfa - 0x0B0) / 8);
      emit_offset_extended(kDwarfRegD14, (cfa - 0x0C0) / 8);
      emit_offset_extended(kDwarfRegD15, (cfa - 0x0D0) / 8);
    } else if (func_info.lr_save_offset > 0) {
      // Record where x30 (LR / return address) is saved.
      // Without this, the unwinder cannot find the return address.
      *p++ = 0x80 | kDwarfRegLR;
      p += WriteULEB128(p,
                        (func_info.stack_size - func_info.lr_save_offset) / 8);
    }
  }

  // Pad FDE.
  size_t fde_content_len = static_cast<size_t>(p - fde_content_start);
  size_t fde_padded_len = xe::round_up(fde_content_len, sizeof(void*));
  while (p < fde_content_start + fde_padded_len) {
    *p++ = kDW_CFA_nop;
  }

  *reinterpret_cast<uint32_t*>(fde_length_ptr) =
      static_cast<uint32_t>(p - fde_content_start);

  // === Terminator ===
  *reinterpret_cast<uint32_t*>(p) = 0;
  p += 4;

  assert_true(static_cast<size_t>(p - unwind_entry_address) <=
              kMaxUnwindInfoSize);
}

}  // namespace a64
}  // namespace backend
}  // namespace cpu
}  // namespace xe
