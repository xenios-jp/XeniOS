/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/ui/ios/shared/ios_cpu_mode.h"

#include "third_party/catch/include/catch.hpp"

namespace xe::ui {
TEST_CASE("An iOS player can start without JIT", "[ios][cpu]") {
  using Mode = IOSLaunchCPU;
  CHECK(ChooseIOSLaunchCPU(false, false, true, false, false) ==
        Mode::kOfferInterpreter);
  CHECK(ChooseIOSLaunchCPU(false, false, true, false, true) ==
        Mode::kInterpreter);
  CHECK(ChooseIOSLaunchCPU(false, true, true, false, true) == Mode::kJit);
  CHECK(ChooseIOSLaunchCPU(true, true, true, true, false) ==
        Mode::kInterpreter);
}

TEST_CASE("Usable JIT takes priority over automatic fallback", "[ios][cpu]") {
  using Mode = IOSLaunchCPU;
  for (bool accepted : {false, true}) {
    CHECK(ChooseIOSLaunchCPU(false, true, true, true, accepted) == Mode::kJit);
    CHECK(ChooseIOSLaunchCPU(false, false, true, true, accepted) ==
          Mode::kTurnOnJit);
    CHECK(ChooseIOSLaunchCPU(false, false, false, false, accepted) ==
          Mode::kTurnOnJit);
  }
}
TEST_CASE("Only a manual helper request presents a JIT error", "[ios][cpu]") {
  using Failure = IOSJITFailure;
  CHECK(HandleIOSJITFailure(false, false, true) == Failure::kStayInLibrary);
  CHECK(HandleIOSJITFailure(false, true, true) == Failure::kResumeLaunch);
  CHECK(HandleIOSJITFailure(true, false, true) == Failure::kShowError);
  CHECK(HandleIOSJITFailure(true, true, true) == Failure::kShowError);
  CHECK(HandleIOSJITFailure(false, true, false) == Failure::kShowError);
}

TEST_CASE("A paired device can stay in interpreter mode", "[ios][cpu]") {
  CHECK(TryIOSJITAutomatically(true, true, false, false, false));
  CHECK_FALSE(TryIOSJITAutomatically(false, true, false, false, false));
  CHECK_FALSE(TryIOSJITAutomatically(true, false, false, false, false));
  CHECK_FALSE(TryIOSJITAutomatically(true, true, true, false, false));
  CHECK_FALSE(TryIOSJITAutomatically(true, true, false, true, false));
  CHECK_FALSE(TryIOSJITAutomatically(true, true, false, false, true));
  for (bool accepted : {false, true}) {
    const bool retry = TryIOSJITAutomatically(true, true, false, true, false);
    CHECK(ChooseIOSLaunchCPU(false, false, true, retry, accepted) ==
          (accepted ? IOSLaunchCPU::kInterpreter
                    : IOSLaunchCPU::kOfferInterpreter));
    CHECK(ChooseIOSLaunchCPU(false, true, true, retry, accepted) ==
          IOSLaunchCPU::kJit);
  }
}
}  // namespace xe::ui
