/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_METAL_METAL_SCENE_UPSCALE_H_
#define XENIA_GPU_METAL_METAL_SCENE_UPSCALE_H_

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>

#include "xenia/gpu/frame_effects.h"
#include "xenia/gpu/metal/metal_frame_effects.h"
#include "xenia/gpu/register_file.h"
#include "xenia/gpu/scene_info.h"
#include "xenia/gpu/shader.h"
#include "xenia/gpu/xenos.h"
#include "xenia/ui/metal/metal_scene_generator.h"

#include "third_party/metal-cpp/Metal/Metal.hpp"

namespace xe {
namespace ui {
namespace metal {
class MetalPresenter;
}  // namespace metal
}  // namespace ui
namespace gpu {
namespace metal {

class MetalCommandProcessor;

// MetalFX temporal upscaling of the world from the title's own depth and
// camera (SceneInfo), and the frame effects its patch adds (FrameEffects).
//
// While upscaling is wanted (MetalPresenter::WantsEnlarged), the frame is
// followed: the camera is found among the vertex constants, the depth in the
// title's copies of it, and the point between the world and the 2D over it by
// the surface that ends up on the screen. The world arrives there as
// rectangles covering all of it, and the first blended draw after the last of
// them (how many is known from the frame before) starts the 2D.
class MetalSceneUpscale {
 public:
  explicit MetalSceneUpscale(MetalCommandProcessor& command_processor)
      : command_processor_(command_processor) {}

  void SetSceneInfo(const std::optional<SceneInfo>& scene);
  void SetFrameEffects(const FrameEffects& effects);
  void DropFrameEffects();
  MetalFrameEffects* frame_effects() const { return frame_effects_.get(); }

  void OnDraw(const RegisterFile& regs, xenos::PrimitiveType primitive_type,
              uint32_t index_count, Shader* vertex_shader) {
    if (frame_effects_ || info_) {
      FollowDraw(regs, primitive_type, index_count, vertex_shader);
    }
  }
  // A constant may still have three rows of a camera from before, with
  // something else in the first (45410950), so only a vertex shader reading
  // all four is jittered.
  void OnVertexShader(const Shader& vertex_shader);
  void OnTargets(const RegisterFile& regs, uint32_t normalized_color_mask) {
    if (info_) {
      FollowTargets(regs, normalized_color_mask);
    }
  }
  void OnCopy(const RegisterFile& regs);
  void BeforeSwap();
  struct Swapped {
    MTL::Texture* enlarged = nullptr;
    MTL::Texture* hdr_gain = nullptr;
  };
  Swapped OnSwap(uint32_t frontbuffer_ptr, uint32_t frontbuffer_width,
                 uint32_t frontbuffer_height,
                 ui::metal::MetalPresenter* presenter);
  void Forget();

  // Whether the packed vertex constants need the camera jittered, and doing it.
  const MetalSceneTracker::DrawJitter& draw_jitter() const {
    return tracker_.draw_jitter();
  }
  void JitterPackedCamera(const Shader& vertex_shader, const RegisterFile& regs,
                          float* packed, size_t packed_size,
                          const DrawJitter& jitter) const;
  // For a pass that works out from a pixel's place and depth where in the
  // world it is, to light it: how far the jitter moved the depth it reads, in
  // pixels right and down. Otherwise its shadows come and go with the jitter
  // (545408A7). Such a pass point-samples a copy of the world's depth at the
  // picture's size; one that does so only for a pattern is jittered too
  // (4D5307D5).
  // TODO(xenios-jp): a pass that interpolates the view direction between the
  // corners of the picture still looks beside it.
  std::pair<float, float> GetDepthJitter(const RegisterFile& regs,
                                         const Shader* pixel_shader);

 private:
  // Frames the picture and screen sizes have to stay the same before the
  // picture is enlarged.
  static constexpr uint32_t kUpscaleSettleFrames = 8;

  // Starts or stops following the scene, from nothing either way.
  void SetTemporal(bool on);
  void ResetTracking();
  void FollowDraw(const RegisterFile& regs, xenos::PrimitiveType primitive_type,
                  uint32_t index_count, Shader* vertex_shader);
  void FollowTargets(const RegisterFile& regs, uint32_t normalized_color_mask);
  void TakeScene();
  void KeepSceneDepth();
  void FinishScene();
  // Encodes the steps of frame_effects_ that are due.
  void RunFrameEffects();
  // Moves the world in the next frame by a part of a pixel, if the last one
  // was enlarged.
  void JitterNextFrame(bool enlarged);

  MetalCommandProcessor& command_processor_;
  std::unique_ptr<MetalFrameEffects> frame_effects_;
  // The patch file's, and given to info_ while the scene is followed.
  std::optional<SceneInfo> scene_;
  // Given scene_ while it's followed.
  MetalSceneTracker tracker_;
  std::unique_ptr<ui::metal::MetalSceneGenerator> generator_;
  // The size to enlarge to, once it and that of the picture have been the
  // same for a few frames, and the picture about to be shown, enlarged.
  struct UpscaleSize {
    uint32_t width, height, output_width, output_height;
    bool operator==(const UpscaleSize&) const = default;
  };
  UpscaleSize upscale_size_ = {};
  uint32_t upscale_size_frames_ = 0;
  MTL::Texture* enlarged_picture_ = nullptr;
  uint32_t jitter_index_ = 0;
  // This frame: what's drawn to of the surface that ends up on the screen.
  MTL::Texture* picture_surface_ = nullptr;
  // The depth of a title that puts something else in its place before the 2D.
  NS::SharedPtr<MTL::Buffer> scene_depth_;
  bool has_scene_ = false;
};

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_METAL_METAL_SCENE_UPSCALE_H_
