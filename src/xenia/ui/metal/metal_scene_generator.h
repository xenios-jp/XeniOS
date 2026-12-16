/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_METAL_METAL_SCENE_GENERATOR_H_
#define XENIA_UI_METAL_METAL_SCENE_GENERATOR_H_

#include <cstdint>
#include <memory>

#include "xenia/ui/metal/metal_api.h"

namespace xe {
namespace ui {
namespace metal {

// Takes the world of the guest's picture, with its depth, apart from the 2D
// drawn over it, such as a HUD, so that the world can be enlarged over time
// with MetalFX (MetalSceneUpscaler) from what the depth and the camera say of
// the pictures before, and the 2D put back on top, sharp.
//
// Everything is encoded into the guest's own command buffers, on its thread.
class MetalSceneGenerator {
 public:
  // The camera of a picture. Matrices are row by row: a position's clip
  // coordinate i is dot(row i, position). The picture's corners are at -1 and
  // 1, and the depth is 1 at the near end and 0 or just above far away.
  struct View {
    double camera[16];
    // What's held in front of the camera has a projection of its own, and moves
    // with neither the world nor the screen: its camera, and the 4x3 matrix
    // that places it in the world.
    bool has_held = false;
    double held_camera[16];
    double held_place[12];
    // Depth from which on a pixel belongs to it.
    float held_depth = 0.0f;
    // A camera that jumps further than this between pictures has been cut to
    // another place (0 = any distance is movement).
    float cut_distance = 0.0f;
    // How far the guest's projection was moved right and down for this picture,
    // in its pixels. It's not in the cameras.
    float jitter[2] = {};
  };

  // The guest's copy of the depth, a tiled 32 bits per pixel surface with the
  // depth in the upper 24 bits.
  struct Depth {
    // The guest's depth surface itself, for a title that makes no copy of it.
    // Then |buffer| and what says how it's laid out there don't count.
    MTL::Texture* texture;
    MTL::Buffer* buffer;
    uint32_t offset;
    uint32_t pitch;
    // 20e4 floating point rather than fixed point.
    bool is_float;
    // xenos::Endian.
    uint32_t endian;
    // Instead of either, what KeepDepth kept.
    bool is_kept;
    // Of the picture in it, which can be smaller than the one it belongs to.
    uint32_t width;
    uint32_t height;
    // Whether it's 0 at the near plane and 1 far away, not the other way.
    bool is_reverse;
  };

  explicit MetalSceneGenerator(MTL::Device* device);
  ~MetalSceneGenerator();

  // Keeps a part of the depth that the guest is about to lose, for TakeScene:
  // all of this surface, which has its corner there in a picture of this size.
  void KeepDepth(MTL::ComputeCommandEncoder* encoder, MTL::Texture* surface,
                 bool is_float, uint32_t left, uint32_t top, uint32_t width,
                 uint32_t height);

  // With the world drawn and the 2D not yet: takes the picture from the
  // surface's top left corner. packed_float is for a surface of 7e3 floats
  // whose bits the guest shows as they are, as fixed point. Otherwise
  // color_scale is what the guest multiplies the colors by as it copies them
  // out (5454082B draws them 16 times as bright as they're shown). The encoder
  // reads the depth and is created by the caller, which orders that.
  bool TakeScene(MTL::ComputeCommandEncoder* encoder, MTL::Texture* surface,
                 uint32_t width, uint32_t height, bool packed_float,
                 float color_scale, const Depth& depth, const View& view);

  // With the same surface finished. With an output size, the picture is
  // enlarged to about that with what the ones before it show of the world
  // (MetalSceneUpscaler).
  void FinishScene(MTL::CommandBuffer* command_buffer, MTL::Texture* surface,
                   uint32_t output_width = 0, uint32_t output_height = 0);
  // The enlarged picture of the last call, or nullptr.
  MTL::Texture* enlarged() const;

  // The next picture doesn't follow the last one taken.
  void Forget();

 private:
  struct Scene;
  struct State;
  std::unique_ptr<State> state_;
};

}  // namespace metal
}  // namespace ui
}  // namespace xe

#endif  // XENIA_UI_METAL_METAL_SCENE_GENERATOR_H_
