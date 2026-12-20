/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/ui/ios/shared/ios_session_cpu.h"

#include "third_party/catch/include/catch.hpp"

namespace xe::ui {

TEST_CASE("Diagnostics name the installed guest CPU", "[ios][cpu]") {
  const auto label = [](std::string_view backend) {
    return std::string_view(SessionCPUName(SessionCPUForBackend(backend)));
  };
  CHECK(label("a64") == "jit");
  CHECK(label("x64") == "jit");
  CHECK(label("interp") == "interpreter");
  CHECK(label("any") == "unknown");
  CHECK(label("null") == "unknown");
  CHECK(label("") == "unknown");
}

}  // namespace xe::ui
