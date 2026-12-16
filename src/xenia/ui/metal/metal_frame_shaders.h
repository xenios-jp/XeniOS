/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_METAL_METAL_FRAME_SHADERS_H_
#define XENIA_UI_METAL_METAL_FRAME_SHADERS_H_

#ifdef __OBJC__
#import <Metal/Metal.h>
#endif

namespace xe {
namespace ui {
namespace metal {

// The shaders of MetalSceneUpscaler. They are the same for every title,
// compiled with the app, and their pipelines
// are all made when it starts, so that nothing is when a game first uses them.
class MetalFrameShaders {
 public:
  // Starts making them, off this thread. Again does nothing.
  static void Prepare();

#ifdef __OBJC__
  // Waits if they're still being made. Nil if there's none.
  static id<MTLComputePipelineState> Get(id<MTLDevice> device, NSString* name);
#endif
};

}  // namespace metal
}  // namespace ui
}  // namespace xe

#endif  // XENIA_UI_METAL_METAL_FRAME_SHADERS_H_
