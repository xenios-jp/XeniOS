/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <memory>
#include <string>

#include "third_party/catch/include/catch.hpp"

#include "xenia/gpu/command_processor.h"
#include "xenia/gpu/graphics_system.h"
#include "xenia/gpu/registers.h"

namespace xe {
namespace gpu {
namespace test {

// As Shutdown leaves it: registers, but no command processor.
class ShutDownGraphicsSystem : public GraphicsSystem {
 public:
  std::string name() const override { return "test"; }
  using GraphicsSystem::ReadRegister;
  using GraphicsSystem::WriteRegister;

 protected:
  std::unique_ptr<CommandProcessor> CreateCommandProcessor() override {
    return nullptr;
  }
};

TEST_CASE("Register writes without a command processor", "[gpu]") {
  ShutDownGraphicsSystem graphics_system;
  REQUIRE_FALSE(graphics_system.command_processor());

  // CP_RB_WPTR goes to the command processor itself.
  constexpr uint32_t kWritePointer = 0x01C5;
  graphics_system.WriteRegister(kWritePointer * 4, 0x40);
  CHECK(graphics_system.register_file()->values[kWritePointer] == 0x40);

  // The others only tell it that they changed.
  constexpr uint32_t kColorMask = XE_GPU_REG_RB_COLOR_MASK;
  graphics_system.WriteRegister(kColorMask * 4, 0xF);
  CHECK(graphics_system.ReadRegister(kColorMask * 4) == 0xF);
  graphics_system.WriteRegister(kColorMask * 4, 0x7);
  CHECK(graphics_system.ReadRegister(kColorMask * 4) == 0x7);
}

}  // namespace test
}  // namespace gpu
}  // namespace xe
