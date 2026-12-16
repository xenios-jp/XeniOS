/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_METAL_METAL_SCENE_TRACKER_H_
#define XENIA_GPU_METAL_METAL_SCENE_TRACKER_H_

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <utility>

#include "xenia/gpu/register_file.h"
#include "xenia/gpu/scene_info.h"
#include "xenia/gpu/shader.h"
#include "xenia/gpu/xenos.h"
#include "xenia/ui/metal/metal_scene_generator.h"

namespace xe {
namespace gpu {
namespace metal {

// Follows a title's frame for upscaling it over time: finds its camera among
// the vertex constants, its copy of the depth, and the point between the world
// and the 2D over it. That point is told by the surface that ends up on the
// screen: the world arrives there as rectangles covering all of it, and the
// first blended draw after the last of them starts the 2D. How many there are
// is known from the frame before.
class MetalSceneTracker {
 public:
  void SetInfo(const std::optional<SceneInfo>& info);
  bool has_info() const { return info_.has_value(); }
  const SceneInfo& info() const { return *info_; }

  enum class AtCopy {
    kNothing,
    // The scene has to be taken now: the title copies the surface for an
    // effect, and draws to others before the 2D.
    kTakeScene,
    // The copy goes over the depth, which is still needed.
    kKeepDepth,
    // The surface the world was drawn to is copied. What's drawn there next, as
    // the other parts of the world, can go over its depth.
    kKeepFarDepth,
    // The surface going to the screen is finished.
    kFinished,
  };

  // Whether this frame is followed.
  bool is_active() const { return active_; }
  // Before a draw. Whether the scene has to be taken now. The constants are
  // those its vertex shader reads, if that's known.
  bool OnDraw(const RegisterFile& regs, xenos::PrimitiveType primitive_type,
              uint32_t index_count,
              const Shader::ConstantRegisterMap* constants);
  // Before a copy.
  AtCopy OnCopy(const RegisterFile& regs);
  // Whether there was no 2D, so the scene is still to be taken.
  bool TakePending() {
    const bool pending = world_drawn_ || !scene_taken_ || is_stale_;
    is_stale_ = false;
    world_drawn_ = false;
    scene_taken_ = true;
    return pending;
  }
  // After the frame. Whether the next one is worth following.
  void OnSwap(uint32_t frontbuffer_ptr, uint32_t width, uint32_t height);

  uint32_t width() const { return width_; }
  uint32_t height() const { return height_; }
  // Whether draws go to the surface that ends up on the screen.
  bool IsPictureSurface(const RegisterFile& regs) const;
  // Whether the title makes no copy of its depth and draws the world to the
  // picture's surface, so the depth is to be read from the surface beside it.
  bool uses_depth_surface() const { return uses_depth_surface_; }
  // Whether the draw OnDraw was last called for is one of the world, there.
  bool is_world_draw() const { return is_world_draw_; }
  // Or one of the world on another surface, as with multisampling or with
  // effects on all of it, in a title that makes no copy of its depth.
  bool is_far_world_draw() const { return is_far_world_draw_; }
  // For AtCopy::kKeepFarDepth: where in the picture the surface's corner is. A
  // world larger than the EDRAM is drawn in parts.
  uint32_t far_left() const { return far_left_; }
  uint32_t far_top() const { return far_top_; }
  // Once FindDepth has said true: whether it's what was kept from there.
  bool depth_is_far() const { return depth_is_far_; }
  // Once the scene has been asked for: whether all of it is known.
  bool FindDepth();
  // Says the depth found was kept.
  void OnDepthKept();
  bool packed_float() const { return packed_float_; }
  // What the picture's colors are multiplied by as it's copied out.
  float color_scale() const { return surface_.scale; }
  uint32_t depth_address() const { return depth_address_; }
  uint32_t depth_length() const;
  // Whether it's no longer in memory, but in what was kept of it.
  bool depth_is_kept() const { return depth_is_gone_; }
  uint32_t depth_pitch() const { return depth_pitch_; }
  // Of the picture in it, which can be smaller than the one on the screen.
  uint32_t depth_width() const { return depth_width_; }
  uint32_t depth_picture_height() const { return depth_picture_height_; }
  // Whether it's smaller the nearer.
  bool depth_is_reverse() const { return !near_is_one_; }
  bool depth_is_float() const { return depth_is_float_; }
  xenos::Endian depth_endian() const { return depth_endian_; }
  ui::metal::MetalSceneGenerator::View GetView() const;

  // For upscaling over time: moves the world in the next pictures by this many
  // pixels right and down, until set again.
  void SetJitter(float right, float down) {
    jitter_[0] = right;
    jitter_[1] = down;
  }
  // Of the draw OnDraw was last called for, if it's one of the world: what to
  // add to the first two rows of its camera, of the fourth.
  struct DrawJitter {
    float x = 0.0f;
    float y = 0.0f;
    // Which constants have it: the first bit the camera's, then those of
    // more_cameras.
    uint32_t cameras = 0;
    bool operator==(const DrawJitter&) const = default;
    explicit operator bool() const { return x || y; }
  };
  const DrawJitter& draw_jitter() const { return draw_jitter_; }
  // After OnDraw, once the shader is known. A constant may still have three
  // rows of a camera from before, with something else in the first (45410950:
  // the size of a pixel, for the rectangles of effects). Only a shader reading
  // all four takes it as a camera.
  void OnVertexShader(const Shader::ConstantRegisterMap& constants);
  // How far the depth a pass over the picture reads was moved by the jitter, in
  // pixels right and down, if the pass works out from a pixel's place and depth
  // where in the world it is, to light it. That has to go from the place the
  // depth was drawn at. Otherwise what it finds is beside the surface, and the
  // shadows on it come and go with the jitter (545408A7). A pass that uses the
  // pixel's place for something else, as a pattern on its shadows, keeps it
  // (4D5307D5).
  // TODO(xenios-jp): a pass that interpolates the direction to look in between
  // the corners of the picture, rather than taking it from the pixel's place,
  // still looks beside it.
  std::pair<float, float> GetDepthJitter(const RegisterFile& regs,
                                         const Shader& pixel_shader);
  // After OnSwap: whether the copy kFinished was returned for was the last one
  // to what's shown.
  bool was_finished_last() const { return was_finished_last_; }

 private:
  struct Copy {
    uint32_t address;
    uint32_t color_base;
    uint32_t surface_pitch;
    xenos::ColorRenderTargetFormat format;
    float scale = 1.0f;
  };
  // Of the depth, the size of the picture or that of a smaller one it's made
  // from.
  struct DepthCopy {
    uint32_t address;
    uint32_t pitch;
    // What the copy says it is, and from the top of the texture if that's only
    // the height of a part.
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
  // A camera as the generator wants it, the mean of what the draws had.
  struct Camera {
    double rows[16];
    double sum[16];
    uint32_t draws;
    uint32_t width;
    uint32_t height;
    bool near_is_one;
  };

  // Whether the copy being made goes over the depth.
  bool IsOverDepth(const RegisterFile& regs, uint32_t address);
  // Whether the draw is made with one, of the world or of what's held.
  bool FindCamera(const RegisterFile& regs);
  // Looks for the world's depth in the title's own copies.
  bool FindDepthCopy(const Camera& world);
  // OnDraw where uses_depth_surface().
  bool OnDrawBesideDepth(const RegisterFile& regs,
                         xenos::PrimitiveType primitive_type,
                         uint32_t index_count);
  const Camera* GetWorld() const;
  // Whether a shader reads one of the cameras. The constants still have the
  // world's while 2D is drawn (434307D3).
  bool ReadsCamera(const Shader::ConstantRegisterMap& constants) const;
  // Whether there's one for a picture twice as wide.
  bool IsHalf(const Camera& camera) const;

  std::optional<SceneInfo> info_;
  bool active_ = false;

  // The surface the last picture came from, and its size.
  bool has_surface_ = false;
  Copy surface_ = {};
  uint32_t width_ = 0;
  uint32_t height_ = 0;
  // Where the last pictures for the screen were copied to, which titles do in
  // turns.
  std::array<uint32_t, 4> frontbuffers_ = {};
  // How many times the picture's surface was copied to each in this frame, and
  // to the one shown in the last.
  std::array<uint32_t, 4> frontbuffer_copies_ = {};
  uint32_t last_frontbuffer_copies_ = 0;
  bool was_finished_last_ = false;
  // Whether the world of the last frame was drawn in two halves.
  bool has_halves_ = false;
  uint32_t frontbuffer_count_ = 0;

  float jitter_[2] = {};
  DrawJitter draw_jitter_;
  // By the shader and the register of the pixel's place.
  std::map<std::pair<uint64_t, uint32_t>, uint32_t> textures_scaling_place_;

  // This frame.
  // The camera of the last one.
  bool has_last_world_ = false;
  double last_world_[16] = {};
  std::array<Copy, 8> copies_;
  uint32_t copy_count_ = 0;
  std::array<DepthCopy, 8> depth_copies_;
  uint32_t depth_copy_count_ = 0;
  bool world_drawn_ = false;
  bool scene_taken_ = false;
  bool is_finished_ = false;
  // For uses_depth_surface().
  bool uses_depth_surface_ = false;
  bool is_world_draw_ = false;
  // Whether the world was drawn on, or came again as a rectangle, since the
  // scene was taken.
  bool is_stale_ = false;
  uint32_t takes_ = 0;
  uint32_t world_draws_ = 0;
  uint32_t last_world_draws_ = 0;
  // For is_far_world_draw().
  bool uses_far_depth_ = false;
  bool is_far_world_draw_ = false;
  uint32_t far_draws_ = 0;
  // Since the surface was last copied.
  uint32_t new_far_draws_ = 0;
  bool has_far_depth_ = false;
  uint32_t far_left_ = 0;
  uint32_t far_top_ = 0;
  bool depth_is_far_ = false;
  // The rectangles the world arrived with, in this picture and the last.
  uint32_t arrivals_ = 0;
  uint32_t last_arrivals_ = 0;
  // How many there were when the last of the 2D was drawn.
  uint32_t last_2d_arrival_ = 0;
  // Whether the last picture had exactly one more after its 2D.
  bool is_finished_after_2d_ = false;
  // Those that cover what was there. Titles with none blend the world in.
  uint32_t opaque_arrivals_ = 0;
  uint32_t last_opaque_arrivals_ = 0;
  bool is_picture_begun_ = false;
  // The picture came in strips in this frame, and something has been drawn over
  // them, in this frame and in the last one.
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

#endif  // XENIA_GPU_METAL_METAL_SCENE_TRACKER_H_
