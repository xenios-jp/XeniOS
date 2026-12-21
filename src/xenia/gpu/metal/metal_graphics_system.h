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
  MetalGraphicsSystem();
  ~MetalGraphicsSystem();

  static bool IsAvailable();

  // Completion callbacks cannot tear down their own queue. Let the title
  // owner handle loss of Metal access on its normal stop path.
  void NotifyAccessRevoked() {
    access_revoked_.store(true, std::memory_order_relaxed);
  }
  bool access_revoked() const {
    return access_revoked_.load(std::memory_order_relaxed);
  }

  // Commits the open command buffer and blocks until every submitted command
  // buffer has completed. Call only on |command_processor|'s worker thread
  // (from CallInThread). Used to drain the GPU before the app backgrounds.
  static void AwaitGpuIdleOnWorkerThread(CommandProcessor* command_processor);
  // Lets the compile threads use every core while the guest is held waiting for
  // a shader rebuild. Any thread.
  static void SetShaderWaitCompileBoost(CommandProcessor* command_processor,
                                        bool waiting);
  // Whether that boost may use more than the configured compile threads; off
  // while the device is hot. Any thread.
  static void SetCompileBoostAllowed(CommandProcessor* command_processor,
                                     bool allowed);

  std::string name() const override;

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
