/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/metal/metal_scene_tracker.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

#include "xenia/base/math.h"
#include "xenia/gpu/registers.h"
#include "xenia/gpu/scene_matrix.h"

namespace xe {
namespace gpu {
namespace metal {

namespace {

const float* GetVertexConstants(const RegisterFile& regs, uint32_t index) {
  index += regs.Get<reg::SQ_VS_CONST>().base;
  return reinterpret_cast<const float*>(
      &regs.values[XE_GPU_REG_SHADER_CONSTANT_000_X +
                   std::min(index, uint32_t(508)) * 4]);
}

bool IsNear(double value, float plane) {
  return plane > 0.0f && std::abs(value - plane) < plane * 0.02f;
}

// How much of the world fits in: the larger, the less.
double ZoomOf(const double* rows) {
  return scene_matrix::Dot(rows, rows) /
         scene_matrix::Dot(rows + 12, rows + 12);
}

// How far a camera is from the one of the picture before: under 1 for one that
// can have turned and moved there.
double ChangeOf(const double* rows, const double* last, double near_plane) {
  const double* const matrices[] = {rows, last};
  double eyes[2][3];
  for (int i = 0; i < 2; ++i) {
    const double* const x = matrices[i];
    const double* const y = x + 4;
    const double* const w = x + 12;
    double det = 0.0;
    for (int j = 0; j < 3; ++j) {
      const int k = (j + 1) % 3, l = (j + 2) % 3;
      det += x[j] * (y[k] * w[l] - y[l] * w[k]);
      eyes[i][j] = -(x[3] * (y[k] * w[l] - y[l] * w[k]) +
                     y[3] * (w[k] * x[l] - w[l] * x[k]) +
                     w[3] * (x[k] * y[l] - x[l] * y[k]));
    }
    for (double& part : eyes[i]) {
      part /= det;
    }
  }
  double turned = 0.0, moved = 0.0;
  for (int j = 0; j < 3; ++j) {
    turned += (rows[12 + j] - last[12 + j]) * (rows[12 + j] - last[12 + j]);
    moved += (eyes[0][j] - eyes[1][j]) * (eyes[0][j] - eyes[1][j]);
  }
  return std::sqrt(turned / scene_matrix::Dot(last + 12, last + 12)) +
         0.05 * std::sqrt(moved) / near_plane;
}

}  // namespace

void MetalSceneTracker::SetInfo(const std::optional<SceneInfo>& info) {
  info_ = info;
  last_arrivals_ = last_opaque_arrivals_ = 0;
  last_2d_arrival_ = 0;
  is_finished_after_2d_ = false;
  last_frontbuffer_copies_ = 0;
  frontbuffer_copies_ = {};
  active_ = has_surface_ = false;
  SetJitter(0.0f, 0.0f);
  draw_jitter_ = {};
}

bool MetalSceneTracker::IsPictureSurface(const RegisterFile& regs) const {
  const auto surface_info = regs.Get<reg::RB_SURFACE_INFO>();
  return has_surface_ &&
         regs.Get<reg::RB_COLOR_INFO>().color_base == surface_.color_base &&
         surface_info.surface_pitch == surface_.surface_pitch &&
         surface_info.msaa_samples == xenos::MsaaSamples::k1X;
}

bool MetalSceneTracker::FindCamera(const RegisterFile& regs) {
  const bool has_depth = regs.Get<reg::RB_DEPTHCONTROL>().z_enable;
  if (!has_depth && !jitter_[0] && !jitter_[1]) {
    return false;
  }
  double m[16];
  double b = 0.0;
  bool is_near = false, is_held_near = false;
  const auto find = [&](uint32_t constant) {
    if (constant == SceneInfo::kNone) {
      return false;
    }
    scene_matrix::Read4x4(GetVertexConstants(regs, constant),
                          info_->camera.columns, m);
    double a;
    if (!scene_matrix::GetDepth(m, a, b)) {
      return false;
    }
    const double near_plane = scene_matrix::GetNearPlane(a, b);
    is_near = IsNear(near_plane, info_->near_plane) ||
              std::any_of(info_->more_near_planes.begin(),
                          info_->more_near_planes.end(), [&](float other) {
                            return IsNear(near_plane, other);
                          });
    is_held_near = IsNear(near_plane, info_->held_near_plane);
    return is_near || is_held_near;
  };
  if (!find(info_->camera.constant) &&
      std::none_of(info_->more_cameras.begin(), info_->more_cameras.end(),
                   find)) {
    return false;
  }
  const auto transform = regs.Get<reg::PA_CL_VTE_CNTL>();
  if (!transform.vport_x_scale_ena || !transform.vport_y_scale_ena) {
    return false;
  }
  float viewport[6];
  for (int i = 0; i < 6; ++i) {
    viewport[i] = regs.Get<float>(XE_GPU_REG_PA_CL_VPORT_XSCALE + i);
  }
  if (!transform.vport_z_scale_ena) {
    viewport[4] = 1.0f;
  }
  if (!transform.vport_z_offset_ena) {
    viewport[5] = 0.0f;
  }
  const uint32_t width = uint32_t(std::lround(std::abs(viewport[0]) * 2.0f));
  uint32_t height = uint32_t(std::lround(std::abs(viewport[2]) * 2.0f));
  if (width == width_ && height > height_ && height < height_ + 32) {
    // Rounded up to whole tiles: it's cut off at the picture's height, and so
    // is its depth (545407F2 at 1440x1008).
    height = height_;
  }
  if (width * 4 < width_ ||
      !scene_matrix::IsWholePicture(width, height, width_, height_)) {
    return false;
  }
  if (jitter_[0] || jitter_[1]) {
    // The same part of a pixel of the whole picture for a smaller one, and of
    // what's drawn without depth. A half beside another has all the
    // pixels of it.
    const bool is_half =
        has_halves_ && width * 3 < width_ * 2 && height * 3 > height_ * 2;
    draw_jitter_.x = std::copysign(is_half ? 4.0f : 2.0f, viewport[0]) *
                     jitter_[0] / float(width_);
    draw_jitter_.y =
        std::copysign(2.0f, viewport[2]) * jitter_[1] / float(height_);
    // Other constants may still have a camera from before. Only the shader
    // knows which it reads.
    double found[16];
    std::copy(std::begin(m), std::end(m), found);
    const auto found_with = std::make_tuple(b, is_near, is_held_near);
    if (find(info_->camera.constant)) {
      draw_jitter_.cameras |= 1;
    }
    for (size_t i = 0; i < info_->more_cameras.size(); ++i) {
      if (find(info_->more_cameras[i])) {
        draw_jitter_.cameras |= 2 << i;
      }
    }
    std::copy(std::begin(found), std::end(found), m);
    std::tie(b, is_near, is_held_near) = found_with;
  }
  if (!has_depth) {
    return false;
  }

  double other[12], product[16];
  if (info_->view.is_set() || info_->place.is_set()) {
    const bool is_place = info_->place.is_set();
    const SceneInfo::Matrix& matrix = is_place ? info_->place : info_->view;
    double rows[12], scale;
    scene_matrix::Read4x3(GetVertexConstants(regs, matrix.constant),
                          matrix.columns, rows);
    if (!scene_matrix::IsPlacing(rows, scale)) {
      return true;
    }
    if (is_place) {
      scene_matrix::InvertPlacing(rows, scale, other);
    } else {
      std::memcpy(other, rows, sizeof(other));
    }
    scene_matrix::Multiply(m, other, product);
    std::memcpy(m, product, sizeof(m));
  }

  // To what the generator takes: the corners of the picture at -1 and 1, and
  // the depth as it's in the surface, but 1 at the near plane's end of it.
  const bool near_is_one = viewport[4] * b > 0.0;
  for (int i = 0; i < 4; ++i) {
    const double w = m[12 + i];
    m[i] = m[i] * viewport[0] * 2.0 / width +
           w * (viewport[1] * 2.0 / width - 1.0);
    m[4 + i] = -m[4 + i] * viewport[2] * 2.0 / height +
               w * (1.0 - viewport[3] * 2.0 / height);
    m[8 + i] = m[8 + i] * viewport[4] + w * viewport[5];
    if (!near_is_one) {
      m[8 + i] = w - m[8 + i];
    }
  }

  // What's held can have the near plane of the world, but the near end of the
  // depth to itself.
  const double range_end =
      near_is_one ? std::min(viewport[5], viewport[4] + viewport[5])
                  : 1.0 - std::max(viewport[5], viewport[4] + viewport[5]);
  if (is_held_near && (!is_near || range_end > 0.5)) {
    std::memcpy(held_camera_, m, sizeof(held_camera_));
    has_held_camera_ = true;
    Place place = {};
    if (info_->held_place.is_set()) {
      std::memcpy(place.constants,
                  GetVertexConstants(regs, info_->held_place.constant),
                  sizeof(float) * (info_->held_place.columns ? 16 : 12));
    }
    uint32_t i = 0;
    while (i < place_count_ &&
           std::memcmp(places_[i].constants, place.constants,
                       sizeof(place.constants))) {
      ++i;
    }
    if (i < place_count_) {
      ++places_[i].draws;
    } else if (i < places_.size()) {
      place.draws = 1;
      places_[place_count_++] = place;
    }
    return true;
  }
  if (!is_near || range_end > 0.5) {
    return true;
  }
  for (uint32_t i = 0; i < camera_count_; ++i) {
    Camera& camera = cameras_[i];
    if (camera.width == width && camera.height == height &&
        camera.near_is_one == near_is_one &&
        scene_matrix::Same(camera.rows, m)) {
      ++camera.draws;
      for (int j = 0; j < 16; ++j) {
        camera.sum[j] += m[j];
      }
      return true;
    }
  }
  if (camera_count_ == cameras_.size()) {
    // Makes room for another by what the fewest draws had.
    const uint32_t world = uint32_t(GetWorld() - cameras_.data());
    uint32_t least = world ? 0 : 1;
    for (uint32_t i = least + 1; i < camera_count_; ++i) {
      if (i != world && cameras_[i].draws <= cameras_[least].draws) {
        least = i;
      }
    }
    cameras_[least] = cameras_[--camera_count_];
  }
  Camera& camera = cameras_[camera_count_++];
  std::memcpy(camera.rows, m, sizeof(camera.rows));
  std::memcpy(camera.sum, m, sizeof(camera.sum));
  camera.draws = 1;
  camera.width = width;
  camera.height = height;
  camera.near_is_one = near_is_one;
  return true;
}

bool MetalSceneTracker::IsHalf(const Camera& camera) const {
  return std::any_of(cameras_.begin(), cameras_.begin() + camera_count_,
                     [&camera](const Camera& other) {
                       return other.height == camera.height &&
                              other.width == camera.width * 2;
                     });
}

const MetalSceneTracker::Camera* MetalSceneTracker::GetWorld() const {
  // The one most draws have. What's held can also have some at the world's near
  // plane, with its own field of view: of those with many, the widest.
  // A world drawn in two halves beside each other (45410950) has a camera for
  // each, and one for what's drawn to both at once.
  const std::span<const Camera> cameras(cameras_.data(), camera_count_);
  uint32_t most = 0;
  for (const Camera& camera : cameras) {
    if (!IsHalf(camera)) {
      most = std::max(most, camera.draws);
    }
  }
  const Camera* world = nullptr;
  for (const Camera& camera : cameras) {
    if (camera.draws * 4 < most || IsHalf(camera)) {
      continue;
    }
    const double zoom = world ? ZoomOf(camera.rows) / ZoomOf(world->rows) : 0.0;
    if (!world || zoom < 0.99 || (zoom < 1.01 && camera.draws > world->draws)) {
      world = &camera;
    }
  }
  // Where every object has a matrix of its own, with its place in it
  // (54540861), any of them shows how the world moves, but only next to the
  // same one's in the last picture.
  constexpr std::ptrdiff_t kObjects = 4;
  if (!world || !has_last_world_ ||
      std::count_if(cameras.begin(), cameras.end(), [&](const Camera& camera) {
        const double zoom = ZoomOf(camera.rows) / ZoomOf(world->rows);
        return zoom > 0.99 && zoom < 1.01;
      }) < kObjects) {
    return world;
  }
  double least = 1.0;
  for (const Camera& camera : cameras) {
    const double change = ChangeOf(camera.rows, last_world_, info_->near_plane);
    if (change < least && camera.draws * 64 >= most && !IsHalf(camera)) {
      least = change;
      world = &camera;
    }
  }
  return world;
}

bool MetalSceneTracker::OnDraw(const RegisterFile& regs,
                               xenos::PrimitiveType primitive_type,
                               uint32_t index_count,
                               const Shader::ConstantRegisterMap* constants) {
  draw_jitter_ = {};
  if (!active_) {
    return false;
  }
  is_world_draw_ = is_far_world_draw_ = false;
  if (!scene_taken_ || uses_depth_surface_) {
    if (FindCamera(regs) && regs.Get<reg::RB_DEPTHCONTROL>().z_enable) {
      if (IsPictureSurface(regs)) {
        is_world_draw_ = true;
        ++world_draws_;
      } else {
        ++far_draws_;
        ++new_far_draws_;
        is_far_world_draw_ = uses_far_depth_;
      }
    }
  }
  if (uses_depth_surface_) {
    return OnDrawBesideDepth(regs, primitive_type, index_count);
  }
  if (!camera_count_ || !(depth_copy_count_ || has_far_depth_) ||
      !IsPictureSurface(regs) || !(regs[XE_GPU_REG_RB_COLOR_MASK] & 0b0111)) {
    return false;
  }
  const auto blend =
      regs.Get<reg::RB_BLENDCONTROL>(XE_GPU_REG_RB_BLENDCONTROL0);
  const bool opaque = blend.color_srcblend == xenos::BlendFactor::kOne &&
                      blend.color_destblend == xenos::BlendFactor::kZero &&
                      blend.color_comb_fcn == xenos::BlendOp::kAdd;
  const bool is_first = !std::exchange(is_picture_begun_, true);
  // Assassin's Creed has the test on for its last pass over the picture, but as
  // one that always passes (555307D4). A sky can be drawn so too, with more.
  const auto depth_control = regs.Get<reg::RB_DEPTHCONTROL>();
  const bool uses_depth =
      depth_control.z_enable &&
      (index_count > 6 || depth_control.z_write_enable ||
       depth_control.zfunc != xenos::CompareFunction::kAlways);
  if (opaque ||
      (is_first && !last_opaque_arrivals_ && index_count <= 6 && !uses_depth)) {
    // Titles also draw the rectangle as a few triangles, as a few strips of
    // them (4 in Source), or as a fine mesh to bend the picture with. Strips
    // nothing is drawn over have the 2D in them already (4E4D07DC).
    const bool is_strips = is_first && index_count > 6 && index_count <= 24;
    are_strips_last_ |= is_strips;
    if (primitive_type == xenos::PrimitiveType::kRectangleList ||
        ((index_count <= 6 || index_count >= 1024 ||
          (is_strips && are_strips_drawn_over_)) &&
         !uses_depth)) {
      // The last pass over what was taken before the 2D isn't the world again.
      world_drawn_ = !scene_taken_ || !is_finished_after_2d_;
      ++arrivals_;
      opaque_arrivals_ += opaque;
      const auto format = regs.Get<reg::RB_COLOR_INFO>().color_format;
      packed_float_ =
          (format == xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT ||
           format == xenos::ColorRenderTargetFormat::
                         k_2_10_10_10_FLOAT_AS_16_16_16_16) &&
          (surface_.format == xenos::ColorRenderTargetFormat::k_2_10_10_10 ||
           surface_.format ==
               xenos::ColorRenderTargetFormat::k_2_10_10_10_AS_10_10_10_10);
    }
    return false;
  }
  drawn_over_strips_ |= are_strips_last_;
  // Not the fog and the light of the world, which can come before the last pass
  // too (4D5308AB).
  const bool is_2d = !is_world_draw_ || (constants && !ReadsCamera(*constants));
  // One rectangle alone is an effect on the world, such as rays of light.
  if (is_2d && !(is_first && index_count <= 6)) {
    last_2d_arrival_ = arrivals_;
  }
  if (!world_drawn_ ||
      arrivals_ + uint32_t(is_2d && is_finished_after_2d_) < last_arrivals_) {
    return false;
  }
  world_drawn_ = false;
  scene_taken_ = true;
  return true;
}

bool MetalSceneTracker::OnDrawBesideDepth(const RegisterFile& regs,
                                          xenos::PrimitiveType primitive_type,
                                          uint32_t index_count) {
  if (!IsPictureSurface(regs) || !(regs[XE_GPU_REG_RB_COLOR_MASK] & 0b0111)) {
    return false;
  }
  if (is_world_draw_) {
    is_stale_ = true;
    return false;
  }
  if (regs.Get<reg::RB_DEPTHCONTROL>().z_enable) {
    return false;
  }
  // The first thing without depth after the world starts the 2D, unless more of
  // the world follows: then it's taken again.
  const auto blend =
      regs.Get<reg::RB_BLENDCONTROL>(XE_GPU_REG_RB_BLENDCONTROL0);
  const bool take =
      is_stale_ && takes_ < 4 && world_draws_ * 2 >= last_world_draws_;
  if (take) {
    is_stale_ = false;
    scene_taken_ = true;
    ++takes_;
  }
  if (scene_taken_ && blend.color_srcblend == xenos::BlendFactor::kOne &&
      blend.color_destblend == xenos::BlendFactor::kZero &&
      blend.color_comb_fcn == xenos::BlendOp::kAdd &&
      (primitive_type == xenos::PrimitiveType::kRectangleList ||
       index_count <= 6)) {
    // TODO(xenios-jp): only one covering the picture is the world again, with
    // an effect on it. Small opaque rectangles of the 2D take it again too.
    is_stale_ = true;
  }
  return take;
}

MetalSceneTracker::AtCopy MetalSceneTracker::OnCopy(const RegisterFile& regs) {
  if (!info_) {
    return AtCopy::kNothing;
  }
  const uint32_t source = regs.Get<reg::RB_COPY_CONTROL>().copy_src_select;
  const uint32_t address = regs[XE_GPU_REG_RB_COPY_DEST_BASE] & 0x1FFFFFFF;
  const bool is_over_depth = IsOverDepth(regs, address);
  // What comes to the picture's surface next may be the world, from the copy.
  is_picture_begun_ = false;
  are_strips_last_ = false;
  if (source < xenos::kMaxColorRenderTargets) {
    if (source == 0) {
      const auto color_info = regs.Get<reg::RB_COLOR_INFO>();
      Copy& copy = copies_[copy_count_++ % copies_.size()];
      copy.address = address;
      copy.color_base = color_info.color_base;
      copy.surface_pitch = regs.Get<reg::RB_SURFACE_INFO>().surface_pitch;
      copy.format = color_info.color_format;
      copy.scale = std::ldexp(
          1.0f, regs.Get<reg::RB_COPY_DEST_INFO>().copy_dest_exp_bias);
    }
    const auto frontbuffer =
        std::find(frontbuffers_.begin(), frontbuffers_.end(), address);
    bool is_finished = false;
    if (source == 0 && frontbuffer != frontbuffers_.end() &&
        IsPictureSurface(regs) &&
        regs.Get<reg::RB_COPY_CONTROL>().copy_command !=
            xenos::CopyCommand::kNull) {
      // Some titles copy it there for effects too, before it's finished
      // (434307D3: 10 times a frame).
      const uint32_t copies =
          ++frontbuffer_copies_[frontbuffer - frontbuffers_.begin()];
      is_finished = copies == std::max(last_frontbuffer_copies_, 1u);
    }
    if (std::exchange(new_far_draws_, 0) && active_ && uses_far_depth_ &&
        !scene_taken_ && !IsPictureSurface(regs) &&
        regs.Get<reg::RB_COPY_CONTROL>().copy_command !=
            xenos::CopyCommand::kNull) {
      const auto offset = regs.Get<reg::PA_SC_WINDOW_OFFSET>();
      far_left_ = uint32_t(std::max(-offset.window_x_offset, 0));
      far_top_ = uint32_t(std::max(-offset.window_y_offset, 0));
      has_far_depth_ = true;
      return AtCopy::kKeepFarDepth;
    }
    if (source || !active_ ||
        !(depth_copy_count_ || uses_depth_surface_ || has_far_depth_) ||
        !camera_count_ || !IsPictureSurface(regs)) {
      return is_over_depth ? AtCopy::kKeepDepth : AtCopy::kNothing;
    }
    if (is_finished) {
      return std::exchange(is_finished_, true) ? AtCopy::kNothing
                                               : AtCopy::kFinished;
    }
    if (is_finished_) {
      return AtCopy::kNothing;
    }
    if (!world_drawn_ || arrivals_ < last_arrivals_) {
      return is_over_depth ? AtCopy::kKeepDepth : AtCopy::kNothing;
    }
    world_drawn_ = false;
    scene_taken_ = true;
    return AtCopy::kTakeScene;
  }
  // One drawn in several parts is copied in as many, each to its place in the
  // same texture.
  const uint32_t top = uint32_t(
      std::max(-regs.Get<reg::PA_SC_WINDOW_OFFSET>().window_y_offset, 0));
  if (active_ && (!scene_taken_ || uses_depth_surface_) && !(top & 31) &&
      regs.Get<reg::RB_COPY_CONTROL>().copy_command !=
          xenos::CopyCommand::kNull) {
    const auto pitch = regs.Get<reg::RB_COPY_DEST_PITCH>();
    const uint32_t row =
        xe::align(uint32_t(pitch.copy_dest_pitch), uint32_t(32)) * 4;
    DepthCopy copy;
    copy.address = address - top * row;
    copy.pitch = pitch.copy_dest_pitch;
    copy.height = pitch.copy_dest_height;
    copy.parts_height = pitch.copy_dest_height + top;
    copy.is_float = regs.Get<reg::RB_DEPTH_INFO>().depth_format ==
                    xenos::DepthRenderTargetFormat::kD24FS8;
    copy.endian = xenos::Endian(
        uint32_t(regs.Get<reg::RB_COPY_DEST_INFO>().copy_dest_endian) & 3);
    copy.is_gone = false;
    const AtCopy at_copy =
        is_over_depth ? AtCopy::kKeepDepth : AtCopy::kNothing;
    if (copy.pitch * 4 < width_) {
      return at_copy;
    }
    if (depth_copy_count_) {
      // Parts beside each other are less than a row of tiles apart.
      DepthCopy& last =
          depth_copies_[(depth_copy_count_ - 1) % depth_copies_.size()];
      if (last.pitch == copy.pitch &&
          std::max(last.address, copy.address) -
                  std::min(last.address, copy.address) <
              row * 32) {
        copy.address = std::min(last.address, copy.address);
        copy.height = std::max(last.height, copy.height);
        copy.parts_height = std::max(last.parts_height, copy.parts_height);
        last = copy;
        return at_copy;
      }
    }
    depth_copies_[depth_copy_count_++ % depth_copies_.size()] = copy;
    return at_copy;
  }
  return AtCopy::kNothing;
}

bool MetalSceneTracker::IsOverDepth(const RegisterFile& regs,
                                    uint32_t address) {
  if (!active_ || scene_taken_ || !depth_copy_count_ || !camera_count_ ||
      regs.Get<reg::RB_COPY_CONTROL>().copy_command ==
          xenos::CopyCommand::kNull ||
      !FindDepth() || depth_is_gone_) {
    return false;
  }
  const auto pitch = regs.Get<reg::RB_COPY_DEST_PITCH>();
  const uint32_t length =
      xe::align(uint32_t(pitch.copy_dest_pitch), uint32_t(32)) *
      xe::align(uint32_t(pitch.copy_dest_height), uint32_t(32)) * 4;
  if (address >= depth_address_ + depth_length() ||
      depth_address_ >= address + length) {
    return false;
  }
  // Another copy of the depth to the same place takes over from it.
  return regs.Get<reg::RB_COPY_CONTROL>().copy_src_select <
             xenos::kMaxColorRenderTargets ||
         pitch.copy_dest_pitch != depth_pitch_;
}

namespace {
bool ReadsMatrix(const Shader::ConstantRegisterMap& constants,
                 uint32_t constant) {
  for (uint32_t i = 0; i < 4; ++i) {
    if (constants.GetPackedFloatConstantIndex(constant + i) == UINT32_MAX) {
      return false;
    }
  }
  return true;
}
}  // namespace

bool MetalSceneTracker::ReadsCamera(
    const Shader::ConstantRegisterMap& constants) const {
  return ReadsMatrix(constants, info_->camera.constant) ||
         std::any_of(info_->more_cameras.begin(), info_->more_cameras.end(),
                     [&constants](uint32_t constant) {
                       return ReadsMatrix(constants, constant);
                     });
}

void MetalSceneTracker::OnVertexShader(
    const Shader::ConstantRegisterMap& constants) {
  if (!draw_jitter_.cameras) {
    draw_jitter_ = {};
    return;
  }
  if (!ReadsMatrix(constants, info_->camera.constant)) {
    draw_jitter_.cameras &= ~uint32_t(1);
  }
  for (size_t i = 0; i < info_->more_cameras.size(); ++i) {
    if (!ReadsMatrix(constants, info_->more_cameras[i])) {
      draw_jitter_.cameras &= ~(uint32_t(2) << i);
    }
  }
  if (!draw_jitter_.cameras) {
    draw_jitter_ = {};
  }
}

namespace {

// Which textures a pixel shader multiplies with something made of the pixel's
// place (PsParamGen, in the register), as fetch constants. A pass that finds
// where in the world a pixel is multiplies the direction to its place with its
// depth, while one may use the place just to pick from a pattern. Goes through
// the code once from the beginning to the end, without following jumps.
uint32_t GetTexturesScalingPixelPlace(const Shader& shader,
                                      uint32_t param_gen_register) {
  // What a value is made of: the fetch constants, and the pixel's place.
  constexpr uint64_t kPlace = uint64_t(1) << 32;
  uint64_t registers[xenos::kMaxShaderTempRegisters][4] = {};
  if (param_gen_register >= std::size(registers)) {
    return 0;
  }
  registers[param_gen_register][0] = kPlace;
  registers[param_gen_register][1] = kPlace;
  uint64_t previous_scalar = 0;
  uint64_t scaling = 0;

  const auto read = [&](const InstructionOperand& operand, uint32_t component) {
    const SwizzleSource source = operand.GetComponent(component);
    if (operand.storage_source != InstructionStorageSource::kRegister ||
        operand.storage_addressing_mode !=
            InstructionStorageAddressingMode::kAbsolute ||
        operand.storage_index >= std::size(registers) ||
        source > SwizzleSource::kW) {
      return uint64_t(0);
    }
    return registers[operand.storage_index]
                    [uint32_t(source) - uint32_t(SwizzleSource::kX)];
  };
  const auto write = [&](const InstructionResult& result, const uint64_t* made,
                         bool is_predicated) {
    if (result.storage_target != InstructionStorageTarget::kRegister ||
        result.storage_addressing_mode !=
            InstructionStorageAddressingMode::kAbsolute ||
        result.storage_index >= std::size(registers)) {
      return;
    }
    for (uint32_t i = 0; i < 4; ++i) {
      if (!(result.GetUsedWriteMask() & (1 << i))) {
        continue;
      }
      const SwizzleSource source = result.components[i];
      uint64_t& to = registers[result.storage_index][i];
      to = (is_predicated ? to : 0) |
           (source <= SwizzleSource::kW
                ? made[uint32_t(source) - uint32_t(SwizzleSource::kX)]
                : 0);
    }
  };
  const auto multiply = [&](uint64_t a, uint64_t b) {
    scaling |= (a & kPlace ? b : 0) | (b & kPlace ? a : 0);
  };

  const uint32_t* const ucode = shader.ucode_data().data();
  for (uint32_t i = 0; i < shader.cf_pair_index_bound(); ++i) {
    ucode::ControlFlowInstruction cf_ab[2];
    ucode::UnpackControlFlowInstructions(ucode + i * 3, cf_ab);
    for (const ucode::ControlFlowInstruction& cf : cf_ab) {
      if (!ucode::IsControlFlowOpcodeExec(cf.opcode())) {
        continue;
      }
      uint32_t sequence = cf.exec.sequence();
      for (uint32_t j = 0; j < cf.exec.count(); ++j, sequence >>= 2) {
        const uint32_t* const op = ucode + (cf.exec.address() + j) * 3;
        if (sequence & 0b01) {
          const auto& fetch_op =
              *reinterpret_cast<const ucode::FetchInstruction*>(op);
          if (fetch_op.opcode() == ucode::FetchOpcode::kVertexFetch) {
            continue;
          }
          ParsedTextureFetchInstruction fetch;
          ParseTextureFetchInstruction(fetch_op.texture_fetch(), fetch);
          uint64_t made[4] = {};
          if (fetch_op.opcode() == ucode::FetchOpcode::kTextureFetch) {
            std::ranges::fill(
                made, uint64_t(1) << (fetch.operands[1].storage_index & 31));
          }
          write(fetch.result, made, fetch.is_predicated);
          continue;
        }

        ParsedAluInstruction alu;
        ParseAluInstruction(*reinterpret_cast<const ucode::AluInstruction*>(op),
                            shader.type(), alu);
        uint64_t operands[3][4] = {};
        for (uint32_t k = 0; k < alu.vector_operand_count; ++k) {
          for (uint32_t l = 0; l < 4; ++l) {
            operands[k][l] = read(alu.vector_operands[k], l);
          }
        }
        uint64_t vector[4];
        for (uint32_t k = 0; k < 4; ++k) {
          vector[k] = operands[0][k] | operands[1][k] | operands[2][k];
        }
        bool is_dot = false;
        switch (alu.vector_opcode) {
          case ucode::AluVectorOpcode::kDp4:
          case ucode::AluVectorOpcode::kDp3:
          case ucode::AluVectorOpcode::kDp2Add:
            is_dot = true;
            [[fallthrough]];
          case ucode::AluVectorOpcode::kMul:
          case ucode::AluVectorOpcode::kMad:
            for (uint32_t k = 0; k < 4; ++k) {
              multiply(operands[0][k], operands[1][k]);
            }
            break;
          case ucode::AluVectorOpcode::kCube:
          case ucode::AluVectorOpcode::kMax4:
            is_dot = true;
            break;
          default:
            break;
        }
        if (is_dot) {
          std::ranges::fill(vector,
                            vector[0] | vector[1] | vector[2] | vector[3]);
        }

        uint64_t scalar = 0;
        uint64_t factors[4] = {};
        uint32_t factor_count = 0;
        for (uint32_t k = 0; k < alu.scalar_operand_count; ++k) {
          for (uint32_t l = 0; l < alu.scalar_operands[k].component_count;
               ++l) {
            const uint64_t factor = read(alu.scalar_operands[k], l);
            scalar |= factor;
            if (factor_count < std::size(factors)) {
              factors[factor_count++] = factor;
            }
          }
        }
        switch (alu.scalar_opcode) {
          case ucode::AluScalarOpcode::kMulsPrev:
          case ucode::AluScalarOpcode::kMulsPrev2:
            multiply(factors[0], previous_scalar);
            scalar |= previous_scalar;
            break;
          case ucode::AluScalarOpcode::kAddsPrev:
          case ucode::AluScalarOpcode::kSubsPrev:
          case ucode::AluScalarOpcode::kRetainPrev:
            scalar |= previous_scalar;
            break;
          case ucode::AluScalarOpcode::kMuls:
          case ucode::AluScalarOpcode::kMulsc0:
          case ucode::AluScalarOpcode::kMulsc1:
            multiply(factors[0], factors[1]);
            break;
          default:
            break;
        }
        previous_scalar = scalar;

        write(alu.vector_and_constant_result, vector, alu.is_predicated);
        const uint64_t scalars[4] = {scalar, scalar, scalar, scalar};
        write(alu.scalar_result, scalars, alu.is_predicated);
      }
    }
  }
  return uint32_t(scaling);
}

}  // namespace

std::pair<float, float> MetalSceneTracker::GetDepthJitter(
    const RegisterFile& regs, const Shader& pixel_shader) {
  if (!active_ || !(jitter_[0] || jitter_[1]) || !depth_copy_count_ ||
      scene_taken_ || !regs.Get<reg::SQ_PROGRAM_CNTL>().param_gen) {
    return {};
  }
  const auto transform = regs.Get<reg::PA_CL_VTE_CNTL>();
  if (!transform.vport_x_scale_ena || !transform.vport_y_scale_ena ||
      std::lround(std::abs(regs.Get<float>(XE_GPU_REG_PA_CL_VPORT_XSCALE)) *
                  2.0f) != long(width_) ||
      std::lround(std::abs(regs.Get<float>(XE_GPU_REG_PA_CL_VPORT_YSCALE)) *
                  2.0f) != long(height_)) {
    return {};
  }
  const std::span<const DepthCopy> depth_copies(
      depth_copies_.data(),
      std::min(depth_copy_count_, uint32_t(depth_copies_.size())));
  uint32_t depth_constants = 0;
  for (const Shader::TextureBinding& binding :
       pixel_shader.texture_bindings()) {
    const xenos::xe_gpu_texture_fetch_t fetch =
        regs.GetTextureFetch(binding.fetch_constant);
    if (fetch.dimension != xenos::DataDimension::k2DOrStacked ||
        fetch.size_2d.width + 1 != width_ ||
        fetch.size_2d.height + 1 != height_) {
      continue;
    }
    const ParsedTextureFetchInstruction::Attributes& attributes =
        binding.fetch_instr.attributes;
    const auto is_point = [](xenos::TextureFilter in_shader,
                             xenos::TextureFilter in_constant) {
      return (in_shader == xenos::TextureFilter::kUseFetchConst
                  ? in_constant
                  : in_shader) == xenos::TextureFilter::kPoint;
    };
    // One addressed in pixels may be by the pixel's place itself.
    if (!is_point(attributes.mag_filter, fetch.mag_filter) ||
        !is_point(attributes.min_filter, fetch.min_filter) ||
        attributes.unnormalized_coordinates) {
      return {};
    }
    // Read as a color, it's only copied.
    if (fetch.format != xenos::TextureFormat::k_24_8 &&
        fetch.format != xenos::TextureFormat::k_24_8_FLOAT) {
      continue;
    }
    if (std::ranges::any_of(depth_copies,
                            [address = uint32_t(fetch.base_address)
                                       << 12](const DepthCopy& copy) {
                              return !copy.is_gone && copy.address == address;
                            })) {
      depth_constants |= uint32_t(1) << binding.fetch_constant;
    }
  }
  if (!depth_constants) {
    return {};
  }
  const uint32_t param_gen_register =
      regs.Get<reg::SQ_CONTEXT_MISC>().param_gen_pos;
  const auto [scaling, is_new] = textures_scaling_place_.try_emplace(
      std::pair(pixel_shader.ucode_data_hash(), param_gen_register), 0);
  if (is_new) {
    scaling->second =
        GetTexturesScalingPixelPlace(pixel_shader, param_gen_register);
  }
  return scaling->second & depth_constants ? std::pair(jitter_[0], jitter_[1])
                                           : std::pair(0.0f, 0.0f);
}

void MetalSceneTracker::OnDepthKept() {
  for (DepthCopy& copy : depth_copies_) {
    copy.is_gone |= copy.address == depth_address_;
  }
}

bool MetalSceneTracker::FindDepth() {
  depth_is_far_ = false;
  const Camera* const world = GetWorld();
  if (!world) {
    return false;
  }
  if (uses_depth_surface_) {
    depth_width_ = world->width;
    depth_picture_height_ = world->height;
    near_is_one_ = world->near_is_one;
    return true;
  }
  if (FindDepthCopy(*world)) {
    return true;
  }
  if (!has_far_depth_) {
    return false;
  }
  depth_is_far_ = true;
  depth_width_ = world->width;
  depth_picture_height_ = world->height;
  near_is_one_ = world->near_is_one;
  return true;
}

bool MetalSceneTracker::FindDepthCopy(const Camera& world) {
  for (uint32_t i = 0;
       i < std::min(depth_copy_count_, uint32_t(depth_copies_.size())); ++i) {
    const DepthCopy& copy =
        depth_copies_[(depth_copy_count_ - 1 - i) % depth_copies_.size()];
    // A world a little lower than the picture can have a depth texture of the
    // picture's height (4D530919: 672 lines in 720).
    const auto is_height = [&world](uint32_t height) {
      return height >= world.height &&
             height < world.height + std::max(32u, world.height / 8);
    };
    if (copy.pitch >= world.width && copy.pitch < world.width + 32 &&
        (is_height(copy.height) || is_height(copy.parts_height))) {
      depth_address_ = copy.address;
      depth_is_gone_ = copy.is_gone;
      depth_pitch_ = copy.pitch;
      depth_height_ = is_height(copy.height) ? copy.height : copy.parts_height;
      depth_width_ = world.width;
      depth_picture_height_ = world.height;
      near_is_one_ = world.near_is_one;
      depth_is_float_ = copy.is_float;
      depth_endian_ = copy.endian;
      return true;
    }
  }
  return false;
}

void MetalSceneTracker::OnSwap(uint32_t frontbuffer_ptr, uint32_t width,
                               uint32_t height) {
  if (!info_) {
    return;
  }
  has_surface_ = false;
  const uint32_t address = frontbuffer_ptr & 0x1FFFFFFF;
  // The last of them, where several go to the same place in turns.
  const uint32_t kept_copies = std::min(copy_count_, uint32_t(copies_.size()));
  for (uint32_t i = copy_count_ - kept_copies; i < copy_count_; ++i) {
    const Copy& copy = copies_[i % copies_.size()];
    if (copy.address == address) {
      surface_ = copy;
      has_surface_ = true;
    }
  }
  const auto frontbuffer =
      std::find(frontbuffers_.begin(), frontbuffers_.end(), address);
  uint32_t copies = 0;
  if (frontbuffer == frontbuffers_.end()) {
    frontbuffers_[frontbuffer_count_++ % frontbuffers_.size()] = address;
    // Not followed yet, so this counts those that aren't of its surface too. If
    // that's wrong, it's right a frame later.
    for (uint32_t i = 0; i < std::min(copy_count_, uint32_t(copies_.size()));
         ++i) {
      copies += copies_[i].address == address;
    }
  } else {
    copies = frontbuffer_copies_[frontbuffer - frontbuffers_.begin()];
  }
  was_finished_last_ =
      is_finished_ && copies == std::max(last_frontbuffer_copies_, 1u);
  last_frontbuffer_copies_ = copies;
  frontbuffer_copies_ = {};
  width_ = width;
  height_ = height;
  active_ = has_surface_;
  // Counted again from nothing if the frame had no world.
  uses_far_depth_ = false;
  const Camera* const world = GetWorld();
  has_last_world_ = world != nullptr;
  if (world) {
    uses_far_depth_ = far_draws_ > world_draws_ && !FindDepthCopy(*world);
    std::copy_n(world->rows, 16, last_world_);
  }
  // Some titles finish the picture with one more pass after the 2D (434307D3).
  // Then what's there after it has the 2D in it, and the world is taken before.
  is_finished_after_2d_ = last_2d_arrival_ && last_2d_arrival_ + 1 == arrivals_;
  last_2d_arrival_ = 0;
  last_arrivals_ = arrivals_;
  arrivals_ = 0;
  last_opaque_arrivals_ = opaque_arrivals_;
  opaque_arrivals_ = 0;
  is_picture_begun_ = false;
  are_strips_last_ = false;
  are_strips_drawn_over_ = std::exchange(drawn_over_strips_, false);
  has_halves_ =
      std::any_of(cameras_.begin(), cameras_.begin() + camera_count_,
                  [this](const Camera& camera) { return IsHalf(camera); });
  copy_count_ = 0;
  place_count_ = 0;
  camera_count_ = 0;
  has_held_camera_ = false;
  far_draws_ = new_far_draws_ = 0;
  has_far_depth_ = false;
  uses_depth_surface_ = !depth_copy_count_ && world_draws_ && !uses_far_depth_;
  last_world_draws_ = world_draws_;
  world_draws_ = 0;
  takes_ = 0;
  is_stale_ = false;
  depth_copy_count_ = 0;
  world_drawn_ = scene_taken_ = is_finished_ = false;
}

uint32_t MetalSceneTracker::depth_length() const {
  return xe::align(depth_pitch_, uint32_t(32)) *
         xe::align(depth_height_, uint32_t(32)) * 4;
}

ui::metal::MetalSceneGenerator::View MetalSceneTracker::GetView() const {
  ui::metal::MetalSceneGenerator::View view = {};
  const Camera* const world = GetWorld();
  for (int i = 0; world && i < 16; ++i) {
    view.camera[i] = world->sum[i] / world->draws;
  }
  view.cut_distance = info_->cut_distance;
  view.jitter[0] = jitter_[0];
  view.jitter[1] = jitter_[1];
  if (has_held_camera_ && place_count_) {
    // Several parts can be held, such as the arms too. Most draws are of the
    // thing itself.
    uint32_t most = 0;
    for (uint32_t i = 1; i < place_count_; ++i) {
      if (places_[i].draws > places_[most].draws) {
        most = i;
      }
    }
    view.has_held = true;
    std::memcpy(view.held_camera, held_camera_, sizeof(view.held_camera));
    if (info_->held_place.is_set()) {
      scene_matrix::Read4x3(places_[most].constants, info_->held_place.columns,
                            view.held_place);
    } else {
      view.held_place[0] = view.held_place[5] = view.held_place[10] = 1.0;
    }
    view.held_depth = info_->held_depth;
  }
  return view;
}

}  // namespace metal
}  // namespace gpu
}  // namespace xe
