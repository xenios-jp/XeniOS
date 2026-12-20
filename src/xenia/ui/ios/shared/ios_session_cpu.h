/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#pragma once

#include <atomic>
#include <cstdint>
#include <string_view>

namespace xe::ui {

// These values are also read by the crash reporter extension. An idle
// launcher has no guest CPU, even when a JIT helper is attached.
enum class IOSSessionCPU : uint32_t {
  kUnknown = 0,
  kJit = 1,
  kInterpreter = 2
};

constexpr IOSSessionCPU SessionCPUForBackend(std::string_view name) {
  if (name == "interp") {
    return IOSSessionCPU::kInterpreter;
  }
  return name == "a64" || name == "x64" ? IOSSessionCPU::kJit
                                        : IOSSessionCPU::kUnknown;
}

constexpr const char* SessionCPUName(IOSSessionCPU mode) {
  switch (mode) {
    case IOSSessionCPU::kInterpreter:
      return "interpreter";
    case IOSSessionCPU::kJit:
      return "jit";
    default:
      return "unknown";
  }
}

// The emulator worker publishes the installed backend before the session
// starts and clears it after the final snapshot. Read on the reporting queues.
inline std::atomic<IOSSessionCPU> ios_session_cpu{IOSSessionCPU::kUnknown};

inline const char* CurrentSessionCPUName() {
  return SessionCPUName(ios_session_cpu.load(std::memory_order_acquire));
}

}  // namespace xe::ui
