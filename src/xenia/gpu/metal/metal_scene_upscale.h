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

  // Of the current draw of the world: what to add to the first two rows of
  // its camera, times the fourth.
  struct DrawJitter {
    float x = 0.0f;
    float y = 0.0f;
    // Bit 0 for SceneInfo::camera, then one for each of more_cameras.
    uint32_t cameras = 0;
    bool operator==(const DrawJitter&) const = default;
    explicit operator bool() const { return x || y; }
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
                                         const Shader* pixel_shader);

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
    xenos::Endian endian;
    // Whether the title has put something else there since.
    bool is_gone;
  };
  struct Place {
    float constants[16];
    uint32_t draws;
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

  enum class AtCopy { kNothing, kTakeScene, kKeepDepth, kFinished };

  void SetTemporal(bool on);
  void ResetTracking();
  void FollowDraw(const RegisterFile& regs, xenos::PrimitiveType primitive_type,
                  uint32_t index_count, Shader* vertex_shader);
  void FollowTargets(const RegisterFile& regs, uint32_t normalized_color_mask);
  void RunFrameEffects();
  void JitterNextFrame(bool enlarged);

  // Whether the scene has to be taken before this draw.
  bool TrackDraw(const RegisterFile& regs, xenos::PrimitiveType primitive_type,
                 uint32_t index_count,
                 const Shader::ConstantRegisterMap* constants);
  AtCopy TrackCopy(const RegisterFile& regs);
  void TrackSwap(uint32_t frontbuffer_ptr, uint32_t width, uint32_t height);
  bool IsPictureSurface(const RegisterFile& regs) const;
  bool IsOverDepth(const RegisterFile& regs, uint32_t address);
  bool FindCamera(const RegisterFile& regs);
  bool FindDepth();
  bool FindDepthCopy(const Camera& world);
  const Camera* GetWorld() const;
  // Whether there's one for a picture twice as wide.
  bool IsHalf(const Camera& camera) const;
  // The constants still have the world's while 2D is drawn (434307D3).
  bool ReadsCamera(const Shader::ConstantRegisterMap& constants) const;
  uint32_t depth_length() const;
  ui::metal::MetalSceneUpscaler::View GetView() const;

  // Encoding.
  void TakeScene();
  void KeepSceneDepth();
  void FinishScene();

  MetalCommandProcessor& command_processor_;
  std::unique_ptr<MetalFrameEffects> frame_effects_;
  // The patch file's, and given to info_ while the scene is followed.
  std::optional<SceneInfo> scene_;
  std::optional<SceneInfo> info_;
  std::unique_ptr<ui::metal::MetalSceneUpscaler> upscaler_;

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

  // Tracking.
  bool active_ = false;
  // The surface the last picture came from, and its size.
  bool has_surface_ = false;
  Copy surface_ = {};
  uint32_t width_ = 0;
  uint32_t height_ = 0;
  // Where the pictures for the screen go, which titles do in turns, and how
  // many times the picture's surface was copied to each in this frame and to
  // the one shown in the last (434307D3 copies it 10 times for effects).
  std::array<uint32_t, 4> frontbuffers_ = {};
  std::array<uint32_t, 4> frontbuffer_copies_ = {};
  uint32_t last_frontbuffer_copies_ = 0;
  uint32_t frontbuffer_count_ = 0;
  bool was_finished_last_ = false;
  // The world of the last frame was drawn in two halves (45410950).
  bool has_halves_ = false;
  float jitter_[2] = {};
  DrawJitter draw_jitter_;
  bool has_last_world_ = false;
  double last_world_[16] = {};
  std::array<Copy, 8> copies_;
  uint32_t copy_count_ = 0;
  std::array<DepthCopy, 8> depth_copies_;
  uint32_t depth_copy_count_ = 0;
  bool world_drawn_ = false;
  bool scene_taken_ = false;
  bool is_finished_ = false;
  bool is_world_draw_ = false;
  // The rectangles the world arrived with in this picture and the last, how
  // many there were when the last 2D was drawn, and whether the last picture
  // had exactly one more after its 2D.
  uint32_t arrivals_ = 0;
  uint32_t last_arrivals_ = 0;
  uint32_t last_2d_arrival_ = 0;
  bool is_finished_after_2d_ = false;
  // Those that cover what was there. Titles with none blend the world in.
  uint32_t opaque_arrivals_ = 0;
  uint32_t last_opaque_arrivals_ = 0;
  bool is_picture_begun_ = false;
  // The picture came in strips, and something was drawn over them.
  bool are_strips_last_ = false;
  bool drawn_over_strips_ = false;
  bool are_strips_drawn_over_ = false;
  bool packed_float_ = false;
  std::array<Camera, 12> cameras_;
  uint32_t camera_count_ = 0;
  bool near_is_one_ = true;
  bool has_held_camera_ = false;
  double held_camera_[16];
  std::array<Place, 8> places_;
  uint32_t place_count_ = 0;
  uint32_t depth_address_ = 0;
  bool depth_is_gone_ = false;
  uint32_t depth_pitch_ = 0;
  uint32_t depth_height_ = 0;
  uint32_t depth_width_ = 0;
  uint32_t depth_picture_height_ = 0;
  bool depth_is_float_ = false;
  xenos::Endian depth_endian_ = xenos::Endian::kNone;
};

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_METAL_METAL_SCENE_UPSCALE_H_
