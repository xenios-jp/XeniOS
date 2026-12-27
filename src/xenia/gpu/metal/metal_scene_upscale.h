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
#include <vector>

#include "xenia/base/math.h"
#include "xenia/gpu/frame_effects.h"
#include "xenia/gpu/metal/metal_frame_effects.h"
#include "xenia/gpu/metal/metal_render_target_cache.h"
#include "xenia/gpu/register_file.h"
#include "xenia/gpu/scene_info.h"
#include "xenia/gpu/shader.h"
#include "xenia/gpu/xenos.h"
#include "xenia/ui/metal/metal_scene_upscaler.h"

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
  MetalFrameEffects* frame_effects() const { return frame_effects_.get(); }

  void OnDraw(const RegisterFile& regs, xenos::PrimitiveType primitive_type,
              uint32_t index_count, Shader* vertex_shader) {
    if (follow_draws_) {
      FollowDraw(regs, primitive_type, index_count, vertex_shader);
    }
  }
  // A constant may still have three rows of a camera from before, with
  // something else in the first (45410950), so only a vertex shader reading
  // all four is jittered.
  void OnVertexShader(const Shader& vertex_shader) {
    if (draw_jitter_) {
      draw_jitter_.cameras = ReadCameras(vertex_shader, draw_jitter_.cameras);
      if (!draw_jitter_) {
        draw_jitter_ = {};
      }
    }
  }
  void OnTargets(const RegisterFile& regs, uint32_t normalized_color_mask) {
    if (active_) {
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

  // Of the current draw of the world: what to add to the first two rows of
  // its camera, times the fourth.
  struct DrawJitter {
    float x = 0.0f;
    float y = 0.0f;
    // Bit 0 for SceneInfo::camera, then one for each of more_cameras.
    uint32_t cameras = 0;
    bool operator==(const DrawJitter&) const = default;
    explicit operator bool() const { return cameras != 0; }
  };
  const DrawJitter& draw_jitter() const { return draw_jitter_; }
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
                                         const Shader* pixel_shader) {
    if (!active_ || !pixel_shader || picture_.scene_taken || !IsJittered()) {
      return {};
    }
    return DepthJitter(regs, *pixel_shader);
  }

 private:
  // Frames the picture and screen sizes have to stay the same before the
  // picture is enlarged.
  static constexpr uint32_t kUpscaleSettleFrames = 8;

  struct Copy {
    uint32_t address;
    uint32_t color_base;
    uint32_t surface_pitch;
    xenos::ColorRenderTargetFormat format;
    float scale = 1.0f;
  };
  // Of the depth, at the size of the picture or of a smaller one.
  struct DepthCopy {
    uint32_t address;
    uint32_t pitch;
    // As copied, and from the top of the texture if that's one of its parts.
    uint32_t height;
    uint32_t parts_height;
    bool is_float;
    uint32_t endian;
    // Whether the title has put something else there since.
    bool is_gone;

    uint32_t length() const {
      return xe::align(pitch, 32u) * xe::align(height, 32u) * 4;
    }
  };
  struct Place {
    float constants[16];
    uint32_t draws;
  };
  // A camera in the constants, by its near plane.
  struct Projection {
    double rows[16];
    double b;
    bool is_near;
    bool is_held_near;
  };
  // In the form the upscaler takes, the mean of what the draws had.
  struct Camera {
    double rows[16];
    double sum[16];
    uint32_t draws;
    uint32_t width;
    uint32_t height;
    bool near_is_one;
  };
  // What's followed from one swap to the next.
  struct Picture {
    std::vector<Copy> copies;
    std::vector<DepthCopy> depth_copies;
    std::vector<Camera> cameras;
    double held_camera[16];
    std::vector<Place> places;
    // What's drawn to of the surface that ends up on the screen.
    MetalRenderTargetCache::MetalRenderTarget* surface = nullptr;
    // How many times it was copied to each of frontbuffers_, and to the one
    // shown (434307D3 copies it 10 times for effects).
    std::array<uint32_t, 4> frontbuffer_copies = {};
    uint32_t shown_copies = 0;
    // The rectangles the world arrived with, those of them that cover what was
    // there (titles with none blend the world in), and how many there were when
    // the last 2D was drawn.
    uint32_t arrivals = 0;
    uint32_t opaque_arrivals = 0;
    uint32_t last_2d_arrival = 0;
    bool is_begun = false;
    // The picture came in strips, and something was drawn over them.
    bool are_strips_last = false;
    bool drawn_over_strips = false;
    bool packed_float = false;
    bool world_drawn = false;
    bool scene_taken = false;
    bool has_scene = false;
    bool is_finished = false;
    // At its end: the world's camera, and whether the world was drawn in two
    // halves (45410950).
    std::optional<Camera> world;
    bool has_halves = false;

    // Some titles finish the picture with one more pass after the 2D
    // (434307D3). Then what's there after it has the 2D in it, and the world is
    // taken before.
    bool is_finished_after_2d() const {
      return last_2d_arrival && last_2d_arrival + 1 == arrivals;
    }
  };

  void SetTemporal(bool on);
  void FollowDraw(const RegisterFile& regs, xenos::PrimitiveType primitive_type,
                  uint32_t index_count, Shader* vertex_shader);
  void FollowTargets(const RegisterFile& regs, uint32_t normalized_color_mask);
  void JitterNextFrame(bool enlarged);
  bool IsJittered() const { return jitter_[0] || jitter_[1]; }

  // Whether the picture was finished.
  bool TrackSwap(uint32_t frontbuffer_ptr, uint32_t width, uint32_t height);
  bool IsPictureSurface(const RegisterFile& regs) const;
  std::pair<float, float> DepthJitter(const RegisterFile& regs,
                                      const Shader& pixel_shader) const;
  bool ReadProjection(const RegisterFile& regs, uint32_t camera,
                      Projection& projection) const;
  // Whether the draw is one of the world, by its camera.
  bool FindCamera(const RegisterFile& regs);
  void AddCamera(const double* rows, uint32_t width, uint32_t height,
                 bool near_is_one);
  // The last copy of the world's depth, and the world's camera.
  const Camera* FindDepth(DepthCopy& depth) const;
  const Camera* GetWorld() const;
  // Whether there's one for a picture twice as wide.
  bool IsHalf(const Camera& camera) const;
  // The constants still have the world's while 2D is drawn (434307D3).
  uint32_t ReadCameras(const Shader& shader, uint32_t mask) const;
  uint32_t CameraConstant(uint32_t index) const {
    return index ? scene_->more_cameras[index - 1] : scene_->camera.constant;
  }
  ui::metal::MetalSceneUpscaler::View GetView(const Camera& world) const;
  ui::metal::MetalPresenter* presenter() const;

  // Encoding.
  void TakeScene();
  void KeepSceneDepth(const DepthCopy& depth);
  void FinishScene();

  MetalCommandProcessor& command_processor_;
  std::unique_ptr<MetalFrameEffects> frame_effects_;
  bool follow_draws_ = false;
  std::optional<SceneInfo> scene_;
  uint32_t camera_mask_ = 0;
  std::unique_ptr<ui::metal::MetalSceneUpscaler> upscaler_;

  struct UpscaleSize {
    uint32_t width, height, output_width, output_height;
    bool operator==(const UpscaleSize&) const = default;
  };
  UpscaleSize upscale_size_ = {};
  uint32_t upscale_size_frames_ = 0;
  uint32_t jitter_index_ = 0;
  float jitter_[2] = {};
  DrawJitter draw_jitter_;
  // The depth of a title that puts something else in its place before the 2D.
  NS::SharedPtr<MTL::Buffer> scene_depth_;

  // Whether the last picture's surface is known, and that and its size.
  bool active_ = false;
  Copy surface_ = {};
  uint32_t width_ = 0;
  uint32_t height_ = 0;
  // Where the pictures for the screen go, which titles do in turns.
  std::array<uint32_t, 4> frontbuffers_ = {};
  uint32_t frontbuffer_count_ = 0;
  Picture picture_;
  Picture last_;
};

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_METAL_METAL_SCENE_UPSCALE_H_
