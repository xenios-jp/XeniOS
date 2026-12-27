/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_METAL_GRAPHICS_SYSTEM_H
#define XENIA_GPU_METAL_GRAPHICS_SYSTEM_H

#include <atomic>
#include <memory>

#include "xenia/gpu/command_processor.h"
#include "xenia/gpu/graphics_system.h"

namespace xe {
namespace gpu {
namespace metal {
class MetalGraphicsSystem : public GraphicsSystem {
 public:
  static bool IsAvailable();

  // Completion callbacks cannot tear down their own queue. Let the title
  // owner handle loss of Metal access on its normal stop path.
  void NotifyAccessRevoked() {
    access_revoked_.store(true, std::memory_order_relaxed);
  }
  bool access_revoked() const {
    return access_revoked_.load(std::memory_order_relaxed);
  }

  std::string name() const override { return "Metal"; }

  X_STATUS Setup(cpu::Processor* processor, kernel::KernelState* kernel_state,
                 ui::WindowedAppContext* app_context,
                 bool is_surface_required) override;

 protected:
  std::unique_ptr<CommandProcessor> CreateCommandProcessor() override;

 private:
  std::atomic<bool> access_revoked_{false};
};

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_METAL_GRAPHICS_SYSTEM_H
