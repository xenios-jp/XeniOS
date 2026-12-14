/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_METAL_METAL_PASS_OBSERVER_H_
#define XENIA_GPU_METAL_METAL_PASS_OBSERVER_H_

#include "xenia/base/platform.h"

#if XE_PLATFORM_IOS

#include <cstdint>

namespace MTL {
class RenderPassDescriptor;
}  // namespace MTL

namespace xe {
namespace gpu {
namespace metal {

// GPU Lab's hooks (ui/ios/gpu_lab), iOS only. Watches the draw passes of a
// MetalCommandProcessor, for tools that show a replay as it runs (the Trace
// Bench viewer) or time one frame of a game (the per-pass metrics). Every call
// comes from the command processor's thread. Nothing is observed unless one is
// installed with MetalCommandProcessor::SetPassObserver, so emulation never
// pays for it.
class MetalPassObserver {
 public:
  virtual ~MetalPassObserver() = default;
  // Right before a draw pass's render encoder is created from descriptor. The
  // observer may attach counter sample buffers to it; the descriptor is reused
  // by later passes, so it has to set or clear them every time.
  virtual void BeginPass(MTL::RenderPassDescriptor* descriptor) = 0;
  // After a draw call of host_vertices vertices has been recorded into the
  // open pass.
  virtual void Draw(uint32_t host_vertices) = 0;
  // When the pass ends, right before its undecided store actions are set (see
  // MetalRenderTargetCache::IsStoreDead).
  virtual void EndPass(MTL::RenderPassDescriptor* descriptor) = 0;
};

// Watches the guest frame swaps of a MetalCommandProcessor, one for each title,
// made by the factory given to MetalCommandProcessor::SetSwapObserverFactory.
class MetalSwapObserver {
 public:
  virtual ~MetalSwapObserver() = default;
  // At every guest frame swap, on the command processor's thread, with the GPU
  // time of a recent frame.
  virtual void OnSwap(double frame_gpu_ms) = 0;
};

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XE_PLATFORM_IOS

#endif  // XENIA_GPU_METAL_METAL_PASS_OBSERVER_H_
