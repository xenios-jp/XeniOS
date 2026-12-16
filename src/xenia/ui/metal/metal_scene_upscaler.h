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

#include "xenia/ui/metal/metal_api.h"

namespace xe {
namespace ui {
namespace metal {

// Takes the world of the guest's picture, with its depth, apart from the 2D
// drawn over it, enlarges the world with MetalFX's temporal scaler from it and
// the pictures before, and puts the 2D back on top with its own filter.
// Everything is encoded into the guest's command buffers, on its thread.
class MetalSceneUpscaler {
 public:
  // Matrices are row by row: clip coordinate i is dot(row i, position). The
  // picture's corners are at -1 and 1, and the depth is 1 at the near end.
  struct View {
    double camera[16];
    // What's held in front of the camera has a projection of its own: its
    // camera, and the 4x3 matrix that places it in the world.
    bool has_held = false;
    double held_camera[16];
    double held_place[12];
    // Depth from which on a pixel belongs to it.
    float held_depth = 0.0f;
    // A camera that jumps further than this was cut (0 = any distance).
    float cut_distance = 0.0f;
    // How far the projection was moved right and down, in pixels.
    float jitter[2] = {};
  };
  // The guest's depth: a tiled 32bpp copy in memory with the depth in the upper
  // 24 bits.
  struct Depth {
    MTL::Buffer* buffer;
    uint32_t offset;
    uint32_t pitch;
    // 20e4 rather than fixed point.
    bool is_float;
    // xenos::Endian.
    uint32_t endian;
    // Of the picture in it, which can be smaller than the one it belongs to.
    uint32_t width;
    uint32_t height;
    // 0 at the near plane.
    bool is_reverse;
  };

  explicit MetalSceneUpscaler(MTL::Device* device);
  ~MetalSceneUpscaler();

  static bool IsSupported(MTL::Device* device);

  // With the world drawn and the 2D not yet. packed_float is for a 7e3
  // surface the guest shows as fixed point; otherwise color_scale is what the
  // guest multiplies the colors by as it copies them out (5454082B).
  bool TakeScene(MTL::ComputeCommandEncoder* encoder, MTL::Texture* surface,
                 uint32_t width, uint32_t height, bool packed_float,
                 float color_scale, const Depth& depth, const View& view);
  // With the surface finished: enlarges it to about the output size, if any.
  void FinishScene(MTL::CommandBuffer* command_buffer, MTL::Texture* surface,
                   uint32_t output_width = 0, uint32_t output_height = 0);
  // The enlarged picture of the last FinishScene, or nullptr.
  MTL::Texture* enlarged() const;
  // The next picture doesn't follow the last one taken.
  void Forget();

 private:
  struct State;
  std::unique_ptr<State> state_;
};

}  // namespace metal
}  // namespace ui
}  // namespace xe

#endif  // XENIA_UI_METAL_METAL_SCENE_UPSCALER_H_
