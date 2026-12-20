/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#pragma once

namespace xe::ui {

enum class IOSLaunchCPU { kJit, kTurnOnJit, kOfferInterpreter, kInterpreter };

// Startup and foreground checks must stay quiet. A failed automatic
// attachment waits for an explicit retry instead of delaying each launch.
constexpr bool TryIOSJITAutomatically(bool paired, bool enabled,
                                      bool interpreter_requested, bool failed,
                                      bool cellular_only) {
  return paired && enabled && !interpreter_requested && !failed &&
         !cellular_only;
}

enum class IOSJITFailure { kStayInLibrary, kResumeLaunch, kShowError };

constexpr IOSJITFailure HandleIOSJITFailure(bool explicit_request,
                                            bool game_waiting,
                                            bool can_interpret) {
  if (explicit_request || !can_interpret) {
    return IOSJITFailure::kShowError;
  }
  return game_waiting ? IOSJITFailure::kResumeLaunch
                      : IOSJITFailure::kStayInLibrary;
}

// Decide once per launch. A late JIT attachment must not replace the CPU
// underneath a running guest. A paired helper gets the first chance unless
// the player chose to continue after a failed attachment.
constexpr IOSLaunchCPU ChooseIOSLaunchCPU(bool interpreter_requested,
                                          bool jit_usable, bool can_interpret,
                                          bool try_built_in,
                                          bool notice_accepted) {
  if (interpreter_requested) {
    return IOSLaunchCPU::kInterpreter;
  }
  if (jit_usable) {
    return IOSLaunchCPU::kJit;
  }
  if (!can_interpret || try_built_in) {
    return IOSLaunchCPU::kTurnOnJit;
  }
  return notice_accepted ? IOSLaunchCPU::kInterpreter
                         : IOSLaunchCPU::kOfferInterpreter;
}

}  // namespace xe::ui
