/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#pragma once

#include <array>
#include <atomic>
#include <cstdint>

#include "xenia/cpu/function.h"

namespace xe::cpu::backend {

// The interpreter may reach the same import millions of times per second.
// Cache only the native kernel handler, never a pointer into an unloadable
// module. Slots are private to one guest thread. The epoch is shared because
// the thread replacing a binding may differ from the one calling it.
class InterpreterImports {
 public:
  using Handler = GuestFunction::ExternHandler;
  static uint64_t Epoch() { return epoch_.load(std::memory_order_acquire); }
  static void Invalidate() { epoch_.fetch_add(1, std::memory_order_release); }

  Handler Lookup(uint32_t pc) const {
    const auto& slot = slots_[Index(pc)];
    return slot.pc == pc && slot.epoch == Epoch() ? slot.handler : nullptr;
  }

  // Use the epoch from BEFORE resolution. A concurrent replacement must
  // never tag an old handler with the new epoch.
  void Remember(uint32_t pc, uint64_t epoch, Handler handler) {
    slots_[Index(pc)] = {handler, epoch, pc};
  }

 private:
  struct Slot {
    Handler handler;
    uint64_t epoch;
    uint32_t pc;
  };
  static constexpr uint32_t Index(uint32_t pc) {
    return ((pc >> 3) ^ (pc >> 15)) & 255;
  }
  inline static std::atomic<uint64_t> epoch_{1};
  std::array<Slot, 256> slots_{};
};

}  // namespace xe::cpu::backend
