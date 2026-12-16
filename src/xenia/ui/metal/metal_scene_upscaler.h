/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_METAL_METAL_SCENE_UPSCALER_H_
#define XENIA_UI_METAL_METAL_SCENE_UPSCALER_H_

#include <cstdint>
#include <memory>

namespace xe {
namespace ui {
namespace metal {

// Enlarges the world the guest draws to the size it has on the screen with
// MetalFX's temporal scaler: from this picture and those before it, which show
// other points of the same surfaces where the camera moves or the guest's
// projection is jittered. The 2D goes back on top afterwards, with its own
// filter, as it doesn't move with the world.
class MetalSceneUpscaler {
 public:
  struct Frame {
    id<MTLTexture> scene;
    // The one before, for what moves by itself.
    id<MTLTexture> last_scene;
    // 1 at the near end.
    id<MTLTexture> depth;
    // From a pixel and the depth there to those in the picture before, of the
    // world and of what's held, without the jitter.
    simd_float4x4 world_to_last;
    simd_float4x4 held_to_last;
    float held_depth;
    // How far the picture was moved right and down, in its pixels.
    simd_float2 jitter;
    simd_float2 last_jitter;
    // It doesn't follow the one before.
    bool reset;
  };

  explicit MetalSceneUpscaler(MTL::Device* device);
  ~MetalSceneUpscaler();

  static bool IsSupported(MTL::Device* device);

  // Whether pictures of this size can be enlarged now, and to what size. Making
  // what it takes for another size takes a second or more, so that happens in
  // the background. Until then, the size from before goes on if the guest's
  // pictures are still as large, and it's false if they aren't.
  bool Prepare(uint32_t width, uint32_t height, uint32_t& output_width,
               uint32_t& output_height);

  // The world at the size from Prepare, or nil if it can't. Two are used in
  // turns, so the one from the call before stays.
  id<MTLTexture> Upscale(id<MTLCommandBuffer> command_buffer,
                         const Frame& frame);

 private:
  struct State;
  std::unique_ptr<State> state_;
};

}  // namespace metal
}  // namespace ui
}  // namespace xe

#endif  // XENIA_UI_METAL_METAL_SCENE_UPSCALER_H_
