/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/metal/metal_scene_upscale.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <ranges>
#include <utility>
#include <vector>

#include <simd/simd.h>

#include "xenia/base/math.h"
#include "xenia/gpu/metal/metal_command_processor.h"
#include "xenia/gpu/metal/metal_graphics_system.h"
#include "xenia/gpu/registers.h"
#include "xenia/gpu/scene_matrix.h"
#include "xenia/ui/metal/metal_presenter.h"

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
  // Where x, y and w are 0.
  const auto eye_of = [](const double* m) {
    const simd_double3x3 axes =
        simd_matrix_from_rows(simd_make_double3(m[0], m[1], m[2]),
                              simd_make_double3(m[4], m[5], m[6]),
                              simd_make_double3(m[12], m[13], m[14]));
    return simd_mul(simd_inverse(axes),
                    simd_make_double3(-m[3], -m[7], -m[15]));
  };
  const double turned =
      simd_distance_squared(simd_make_double3(rows[12], rows[13], rows[14]),
                            simd_make_double3(last[12], last[13], last[14]));
  return std::sqrt(turned / scene_matrix::Dot(last + 12, last + 12)) +
         0.05 * simd_distance(eye_of(rows), eye_of(last)) / near_plane;
}

// Only the last few are of use.
template <typename T>
void PushRecent(std::vector<T>& list, const T& item) {
  if (list.size() == 8) {
    list.erase(list.begin());
  }
  list.push_back(item);
}

}  // namespace

bool MetalSceneUpscale::IsPictureSurface(const RegisterFile& regs) const {
  const auto surface_info = regs.Get<reg::RB_SURFACE_INFO>();
  return active_ &&
         regs.Get<reg::RB_COLOR_INFO>().color_base == surface_.color_base &&
         surface_info.surface_pitch == surface_.surface_pitch &&
         surface_info.msaa_samples == xenos::MsaaSamples::k1X;
}

bool MetalSceneUpscale::ReadProjection(const RegisterFile& regs,
                                       uint32_t camera,
                                       Projection& projection) const {
  scene_matrix::Read4x4(GetVertexConstants(regs, CameraConstant(camera)),
                        scene_->camera.columns, projection.rows);
  double a;
  if (!scene_matrix::GetDepth(projection.rows, a, projection.b)) {
    return false;
  }
  const double plane = scene_matrix::GetNearPlane(a, projection.b);
  projection.is_near = IsNear(plane, scene_->near_plane);
  projection.is_held_near = IsNear(plane, scene_->held_near_plane);
  return projection.is_near || projection.is_held_near;
}

bool MetalSceneUpscale::FindCamera(const RegisterFile& regs) {
  const bool has_depth = regs.Get<reg::RB_DEPTHCONTROL>().z_enable;
  if (!has_depth && !IsJittered()) {
    return false;
  }
  Projection projection;
  uint32_t left = camera_mask_;
  while (left && !ReadProjection(regs, std::countr_zero(left), projection)) {
    left &= left - 1;
  }
  SceneViewport port;
  if (!left || !port.Read(regs)) {
    return false;
  }
  auto& [viewport, width, height] = port;
  if (width == width_ && height > height_ && height < height_ + 32) {
    // Rounded up to whole tiles: it's cut off at the picture's height, and so
    // is its depth (545407F2 at 1440x1008).
    height = height_;
  }
  if (width * 4 < width_ ||
      !scene_matrix::IsWholePicture(width, height, width_, height_)) {
    return false;
  }
  if (IsJittered()) {
    // The same part of a pixel of the whole picture for a smaller one, and of
    // what's drawn without depth. A half beside another has all the pixels of
    // it.
    const bool is_half =
        last_.has_halves && width * 3 < width_ * 2 && height * 3 > height_ * 2;
    draw_jitter_.x = std::copysign(is_half ? 4.0f : 2.0f, viewport[0]) *
                     jitter_[0] / float(width_);
    draw_jitter_.y =
        std::copysign(2.0f, viewport[2]) * jitter_[1] / float(height_);
    // Other constants may still have a camera from before. Only the shader
    // knows which it reads.
    draw_jitter_.cameras = left & -left;
    while ((left &= left - 1)) {
      Projection other;
      if (ReadProjection(regs, std::countr_zero(left), other)) {
        draw_jitter_.cameras |= left & -left;
      }
    }
  }
  if (!has_depth) {
    return false;
  }

  double* const m = projection.rows;
  const bool is_place = scene_->place.is_set();
  if (const SceneInfo::Matrix& matrix = is_place ? scene_->place : scene_->view;
      matrix.is_set()) {
    double rows[12], inverse[12], product[16], scale;
    scene_matrix::Read4x3(GetVertexConstants(regs, matrix.constant),
                          matrix.columns, rows);
    if (!scene_matrix::IsPlacing(rows, scale)) {
      return true;
    }
    if (is_place) {
      scene_matrix::InvertPlacing(rows, scale, inverse);
    }
    scene_matrix::Multiply(m, is_place ? inverse : rows, product);
    std::copy_n(product, 16, m);
  }

  port.Apply(m);
  // The upscaler takes depth with 1 at the near plane.
  const bool near_is_one = viewport[4] * projection.b > 0.0;
  if (!near_is_one) {
    for (int i = 0; i < 4; ++i) {
      m[8 + i] = m[12 + i] - m[8 + i];
    }
  }

  // What's held can have the near plane of the world, but the near end of the
  // depth to itself.
  const double range_end =
      near_is_one ? std::min(viewport[5], viewport[4] + viewport[5])
                  : 1.0 - std::max(viewport[5], viewport[4] + viewport[5]);
  if (projection.is_near && range_end <= 0.5) {
    AddCamera(m, width, height, near_is_one);
  } else if (projection.is_held_near) {
    std::copy_n(m, 16, picture_.held_camera);
    Place place = {};
    if (scene_->held_place.is_set()) {
      std::memcpy(place.constants,
                  GetVertexConstants(regs, scene_->held_place.constant),
                  sizeof(float) * (scene_->held_place.columns ? 16 : 12));
    }
    auto& places = picture_.places;
    const auto found = std::ranges::find_if(places, [&](const Place& other) {
      return !std::memcmp(other.constants, place.constants,
                          sizeof(place.constants));
    });
    if (found != places.end()) {
      ++found->draws;
    } else if (places.size() < 8) {
      place.draws = 1;
      places.push_back(place);
    }
  }
  return true;
}

void MetalSceneUpscale::AddCamera(const double* rows, uint32_t width,
                                  uint32_t height, bool near_is_one) {
  auto& cameras = picture_.cameras;
  for (Camera& camera : cameras) {
    if (camera.width == width && camera.height == height &&
        camera.near_is_one == near_is_one &&
        scene_matrix::Same(camera.rows, rows)) {
      ++camera.draws;
      for (int i = 0; i < 16; ++i) {
        camera.sum[i] += rows[i];
      }
      return;
    }
  }
  if (cameras.size() == 12) {
    // Makes room for another by what the fewest draws had.
    const Camera* const world = GetWorld();
    Camera* least = nullptr;
    for (Camera& camera : cameras) {
      if (&camera != world && (!least || camera.draws <= least->draws)) {
        least = &camera;
      }
    }
    *least = cameras.back();
    cameras.pop_back();
  }
  Camera& camera = cameras.emplace_back();
  std::copy_n(rows, 16, camera.rows);
  std::copy_n(rows, 16, camera.sum);
  camera.draws = 1;
  camera.width = width;
  camera.height = height;
  camera.near_is_one = near_is_one;
}

bool MetalSceneUpscale::IsHalf(const Camera& camera) const {
  return std::ranges::any_of(picture_.cameras, [&](const Camera& other) {
    return other.height == camera.height && other.width == camera.width * 2;
  });
}

const MetalSceneUpscale::Camera* MetalSceneUpscale::GetWorld() const {
  // The one most draws have. What's held can also have some at the world's near
  // plane, with its own field of view: of those with many, the widest.
  // A world drawn in two halves beside each other (45410950) has a camera for
  // each, and one for what's drawn to both at once.
  const auto& cameras = picture_.cameras;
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
  if (!last_.world || cameras.size() < kObjects ||
      std::ranges::count_if(cameras, [&](const Camera& camera) {
        const double zoom = ZoomOf(camera.rows) / ZoomOf(world->rows);
        return zoom > 0.99 && zoom < 1.01;
      }) < kObjects) {
    return world;
  }
  double least = 1.0;
  for (const Camera& camera : cameras) {
    if (camera.draws * 64 < most || IsHalf(camera)) {
      continue;
    }
    const double change =
        ChangeOf(camera.rows, last_.world->rows, scene_->near_plane);
    if (change < least) {
      least = change;
      world = &camera;
    }
  }
  return world;
}

void MetalSceneUpscale::FollowDraw(const RegisterFile& regs,
                                   xenos::PrimitiveType primitive_type,
                                   uint32_t index_count,
                                   Shader* vertex_shader) {
  if (frame_effects_ && frame_effects_->OnDraw(regs)) {
    frame_effects_->Run(command_processor_);
  }
  if (!active_) {
    return;
  }
  draw_jitter_ = {};
  Picture& picture = picture_;
  const bool world = !picture.scene_taken && FindCamera(regs);
  if (picture.cameras.empty() || picture.depth_copies.empty() ||
      !IsPictureSurface(regs) || !(regs[XE_GPU_REG_RB_COLOR_MASK] & 0b0111)) {
    return;
  }
  const auto blend =
      regs.Get<reg::RB_BLENDCONTROL>(XE_GPU_REG_RB_BLENDCONTROL0);
  const bool opaque = blend.color_srcblend == xenos::BlendFactor::kOne &&
                      blend.color_destblend == xenos::BlendFactor::kZero &&
                      blend.color_comb_fcn == xenos::BlendOp::kAdd;
  const bool is_first = !std::exchange(picture.is_begun, true);
  // Assassin's Creed has the test on for its last pass over the picture, but as
  // one that always passes (555307D4). A sky can be drawn so too, with more.
  const auto depth_control = regs.Get<reg::RB_DEPTHCONTROL>();
  const bool uses_depth =
      depth_control.z_enable &&
      (index_count > 6 || depth_control.z_write_enable ||
       depth_control.zfunc != xenos::CompareFunction::kAlways);
  if (opaque ||
      (is_first && !last_.opaque_arrivals && index_count <= 6 && !uses_depth)) {
    // Titles also draw the rectangle as a few triangles, as a few strips of
    // them (4 in Source), or as a fine mesh to bend the picture with. Strips
    // nothing is drawn over have the 2D in them already (4E4D07DC).
    const bool is_strips = is_first && index_count > 6 && index_count <= 24;
    picture.are_strips_last |= is_strips;
    if (primitive_type == xenos::PrimitiveType::kRectangleList ||
        ((index_count <= 6 || index_count >= 1024 ||
          (is_strips && last_.drawn_over_strips)) &&
         !uses_depth)) {
      // The last pass over what was taken before the 2D isn't the world again.
      picture.world_drawn =
          !picture.scene_taken || !last_.is_finished_after_2d();
      ++picture.arrivals;
      picture.opaque_arrivals += opaque;
      using Format = xenos::ColorRenderTargetFormat;
      const Format format = regs.Get<reg::RB_COLOR_INFO>().color_format;
      picture.packed_float =
          (format == Format::k_2_10_10_10_FLOAT ||
           format == Format::k_2_10_10_10_FLOAT_AS_16_16_16_16) &&
          (surface_.format == Format::k_2_10_10_10 ||
           surface_.format == Format::k_2_10_10_10_AS_10_10_10_10);
    }
    return;
  }
  picture.drawn_over_strips |= picture.are_strips_last;
  // Not the fog and the light of the world, which can come before the last pass
  // too (4D5308AB).
  if (world && vertex_shader && !vertex_shader->is_ucode_analyzed()) {
    vertex_shader->AnalyzeUcode(command_processor_.ucode_disasm_buffer_);
  }
  const bool is_2d =
      !world || (vertex_shader && !ReadCameras(*vertex_shader, camera_mask_));
  // One rectangle alone is an effect on the world, such as rays of light.
  if (is_2d && !(is_first && index_count <= 6)) {
    picture.last_2d_arrival = picture.arrivals;
  }
  if (picture.world_drawn &&
      picture.arrivals + uint32_t(is_2d && last_.is_finished_after_2d()) >=
          last_.arrivals) {
    TakeScene();
  }
}

void MetalSceneUpscale::OnCopy(const RegisterFile& regs) {
  if (frame_effects_ && frame_effects_->OnCopy(regs)) {
    frame_effects_->Run(command_processor_);
  }
  if (!upscaler_) {
    return;
  }
  Picture& picture = picture_;
  const auto control = regs.Get<reg::RB_COPY_CONTROL>();
  const auto pitch = regs.Get<reg::RB_COPY_DEST_PITCH>();
  const auto info = regs.Get<reg::RB_COPY_DEST_INFO>();
  const uint32_t source = control.copy_src_select;
  const bool is_color = source < xenos::kMaxColorRenderTargets;
  const bool copies = control.copy_command != xenos::CopyCommand::kNull;
  DepthCopy copy = {regs[XE_GPU_REG_RB_COPY_DEST_BASE] & 0x1FFFFFFF,
                    pitch.copy_dest_pitch, pitch.copy_dest_height};
  // Another copy of the depth to the same place takes over from it.
  DepthCopy depth;
  const bool is_over_depth = active_ && !picture.scene_taken && copies &&
                             FindDepth(depth) && !depth.is_gone &&
                             copy.address < depth.address + depth.length() &&
                             depth.address < copy.address + copy.length() &&
                             (is_color || copy.pitch != depth.pitch);
  // What comes to the picture's surface next may be the world, from the copy.
  picture.is_begun = false;
  picture.are_strips_last = false;
  if (!source) {
    const auto color_info = regs.Get<reg::RB_COLOR_INFO>();
    PushRecent(picture.copies, {copy.address, color_info.color_base,
                                regs.Get<reg::RB_SURFACE_INFO>().surface_pitch,
                                color_info.color_format,
                                std::ldexp(1.0f, info.copy_dest_exp_bias)});
    if (IsPictureSurface(regs)) {
      // Some titles also copy here for effects before the picture is done.
      const auto front = std::ranges::find(frontbuffers_, copy.address);
      const bool finished =
          front != frontbuffers_.end() && copies &&
          ++picture.frontbuffer_copies[front - frontbuffers_.begin()] ==
              std::max(last_.shown_copies, 1u);
      if (!picture.depth_copies.empty() && !picture.cameras.empty()) {
        if (picture.is_finished) {
          return;
        }
        if (finished) {
          picture.is_finished = true;
          FinishScene();
          return;
        }
        if (picture.world_drawn && picture.arrivals >= last_.arrivals) {
          TakeScene();
          return;
        }
      }
    }
  } else if (!is_color) {
    // One drawn in several parts is copied in as many, each to its place in
    // the same texture.
    const uint32_t top = uint32_t(
        std::max(-regs.Get<reg::PA_SC_WINDOW_OFFSET>().window_y_offset, 0));
    if (!active_ || picture.scene_taken || (top & 31) || !copies) {
      return;
    }
    const uint32_t row = xe::align(copy.pitch, 32u) * 4;
    copy.address -= top * row;
    copy.parts_height = copy.height + top;
    copy.is_float = regs.Get<reg::RB_DEPTH_INFO>().depth_format ==
                    xenos::DepthRenderTargetFormat::kD24FS8;
    copy.endian = uint32_t(info.copy_dest_endian) & 3;
    if (copy.pitch * 4 >= width_) {
      auto& depth_copies = picture.depth_copies;
      // Parts beside each other are less than a row of tiles apart.
      if (!depth_copies.empty() && depth_copies.back().pitch == copy.pitch &&
          std::abs(int32_t(depth_copies.back().address - copy.address)) <
              int32_t(row * 32)) {
        const DepthCopy& last = depth_copies.back();
        copy.address = std::min(last.address, copy.address);
        copy.height = std::max(last.height, copy.height);
        copy.parts_height = std::max(last.parts_height, copy.parts_height);
        depth_copies.pop_back();
      }
      PushRecent(depth_copies, copy);
    }
  }
  if (is_over_depth) {
    KeepSceneDepth(depth);
  }
}

uint32_t MetalSceneUpscale::ReadCameras(const Shader& shader,
                                        uint32_t mask) const {
  const auto& constants = shader.constant_register_map();
  for (uint32_t left = mask; left; left &= left - 1) {
    const uint32_t index = std::countr_zero(left);
    const uint32_t constant = CameraConstant(index);
    for (uint32_t row = 0; row < 4; ++row) {
      if (constants.GetPackedFloatConstantIndex(constant + row) == UINT32_MAX) {
        mask &= ~(1u << index);
        break;
      }
    }
  }
  return mask;
}

std::pair<float, float> MetalSceneUpscale::DepthJitter(
    const RegisterFile& regs, const Shader& pixel_shader) const {
  SceneViewport port;
  if (!regs.Get<reg::SQ_PROGRAM_CNTL>().param_gen || !port.Read(regs) ||
      port.width != width_ || port.height != height_) {
    return {};
  }
  bool reads_depth = false;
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
    reads_depth |=
        (fetch.format == xenos::TextureFormat::k_24_8 ||
         fetch.format == xenos::TextureFormat::k_24_8_FLOAT) &&
        std::ranges::any_of(picture_.depth_copies, [&](const DepthCopy& copy) {
          return !copy.is_gone && copy.address == uint32_t(fetch.base_address)
                                                      << 12;
        });
  }
  if (!reads_depth) {
    return {};
  }
  return {jitter_[0], jitter_[1]};
}

const MetalSceneUpscale::Camera* MetalSceneUpscale::FindDepth(
    DepthCopy& depth) const {
  const Camera* const world = GetWorld();
  if (!world) {
    return nullptr;
  }
  const auto is_height = [world](uint32_t height) {
    return height >= world->height && height < world->height + 32;
  };
  for (const DepthCopy& copy : std::views::reverse(picture_.depth_copies)) {
    if (copy.pitch >= world->width && copy.pitch < world->width + 32 &&
        (is_height(copy.height) || is_height(copy.parts_height))) {
      depth = copy;
      if (!is_height(copy.height)) {
        depth.height = copy.parts_height;
      }
      return world;
    }
  }
  return nullptr;
}

bool MetalSceneUpscale::TrackSwap(uint32_t frontbuffer_ptr, uint32_t width,
                                  uint32_t height) {
  Picture& picture = picture_;
  active_ = false;
  draw_jitter_ = {};
  const uint32_t address = frontbuffer_ptr & 0x1FFFFFFF;
  // The last of them, where several go to the same place in turns.
  for (const Copy& copy : picture.copies) {
    if (copy.address == address) {
      surface_ = copy;
      active_ = true;
    }
  }
  const auto front = std::ranges::find(frontbuffers_, address);
  if (front == frontbuffers_.end()) {
    frontbuffers_[frontbuffer_count_++ % frontbuffers_.size()] = address;
    // Not followed yet, so this counts those that aren't of its surface too. If
    // that's wrong, it's right a frame later.
    picture.shown_copies =
        uint32_t(std::ranges::count(picture.copies, address, &Copy::address));
  } else {
    picture.shown_copies =
        picture.frontbuffer_copies[front - frontbuffers_.begin()];
  }
  const bool was_finished =
      picture.is_finished &&
      picture.shown_copies == std::max(last_.shown_copies, 1u);
  width_ = width;
  height_ = height;
  if (const Camera* const world = GetWorld()) {
    picture.world = *world;
  }
  picture.has_halves = std::ranges::any_of(
      picture.cameras, [this](const Camera& camera) { return IsHalf(camera); });
  last_ = std::exchange(picture_, {});
  return was_finished;
}

ui::metal::MetalSceneUpscaler::View MetalSceneUpscale::GetView(
    const Camera& world) const {
  ui::metal::MetalSceneUpscaler::View view = {};
  for (int i = 0; i < 16; ++i) {
    view.camera[i] = world.sum[i] / world.draws;
  }
  view.cut_distance = scene_->cut_distance;
  std::copy_n(jitter_, 2, view.jitter);
  if (!picture_.places.empty()) {
    // Several parts can be held, such as the arms too. Most draws are of the
    // thing itself.
    view.has_held = true;
    std::copy_n(picture_.held_camera, 16, view.held_camera);
    if (scene_->held_place.is_set()) {
      const auto most =
          std::ranges::max_element(picture_.places, {}, &Place::draws);
      scene_matrix::Read4x3(most->constants, scene_->held_place.columns,
                            view.held_place);
    } else {
      view.held_place[0] = view.held_place[5] = view.held_place[10] = 1.0;
    }
    view.held_depth = scene_->held_depth;
  }
  return view;
}

void MetalSceneUpscale::SetSceneInfo(const std::optional<SceneInfo>& scene) {
  scene_ = scene;
  camera_mask_ = 0;
  if (scene_) {
    for (uint32_t i = 0; i <= scene_->more_cameras.size(); ++i) {
      camera_mask_ |= uint32_t(CameraConstant(i) != SceneInfo::kNone) << i;
    }
  }
  // Followed from the next swap on, if it's wanted.
  SetTemporal(false);
}

void MetalSceneUpscale::SetTemporal(bool on) {
  follow_draws_ = on || frame_effects_;
  active_ = false;
  jitter_[0] = jitter_[1] = 0.0f;
  draw_jitter_ = {};
  picture_ = {};
  last_ = {};
  upscale_size_ = {};
  scene_depth_.reset();
  upscaler_ = on ? std::make_unique<ui::metal::MetalSceneUpscaler>(
                       command_processor_.device_)
                 : nullptr;
}

ui::metal::MetalPresenter* MetalSceneUpscale::presenter() const {
  return static_cast<ui::metal::MetalPresenter*>(
      command_processor_.graphics_system_->presenter());
}

void MetalSceneUpscale::SetFrameEffects(const FrameEffects& effects) {
  frame_effects_.reset();
  if (!effects.empty() && scene_) {
    frame_effects_ = std::make_unique<MetalFrameEffects>(
        command_processor_.device_, effects, *scene_);
  }
  follow_draws_ = upscaler_ || frame_effects_;
  // HDR is wanted again by the swap only if new effects make it.
  if (presenter()) {
    presenter()->SetHdrWanted(false);
  }
}

void MetalSceneUpscale::TakeScene() {
  picture_.world_drawn = false;
  picture_.scene_taken = true;
  MTL::Texture* const surface =
      picture_.surface ? picture_.surface->texture() : nullptr;
  DepthCopy depth;
  const Camera* const world = surface ? FindDepth(depth) : nullptr;
  if (!world || surface->width() < width_ || surface->height() < height_) {
    return;
  }
  command_processor_.render_target_cache_->MakeContent(*picture_.surface);
  command_processor_.EndRenderEncoder();
  auto* const command_buffer = command_processor_.EnsureCommandBuffer();
  auto* const encoder =
      command_processor_.NewComputeEncoder(command_buffer, MetalWork::kEffects);
  auto& memory = *command_processor_.shared_memory_;
  MetalBufferHazards::Encoder hazards;
  if (!depth.is_gone) {
    hazards.Begin(memory.hazards(), command_buffer, encoder);
    hazards.Access(depth.address, depth.length(), false);
  }
  picture_.has_scene = upscaler_->TakeScene(
      encoder, surface, width_, height_, picture_.packed_float, surface_.scale,
      {depth.is_gone ? scene_depth_.get() : memory.GetBuffer(),
       depth.is_gone ? 0 : depth.address, depth.pitch, depth.is_float,
       depth.endian, world->width, world->height, !world->near_is_one},
      GetView(*world));
  hazards.End();
  encoder->endEncoding();
}

void MetalSceneUpscale::KeepSceneDepth(const DepthCopy& depth) {
  const uint32_t length = depth.length();
  if (!scene_depth_ || scene_depth_->length() < length) {
    scene_depth_ = NS::TransferPtr(command_processor_.device_->newBuffer(
        length, MTL::ResourceStorageModePrivate));
  }
  command_processor_.EndRenderEncoder();
  auto* const command_buffer = command_processor_.EnsureCommandBuffer();
  auto* const encoder =
      command_processor_.NewBlitEncoder(command_buffer, MetalWork::kEffects);
  auto& memory = *command_processor_.shared_memory_;
  MetalBufferHazards::Encoder hazards;
  hazards.Begin(memory.hazards(), command_buffer, encoder);
  hazards.Access(depth.address, length, false);
  encoder->copyFromBuffer(memory.GetBuffer(), depth.address, scene_depth_.get(),
                          0, length);
  hazards.End();
  encoder->endEncoding();
  for (DepthCopy& copy : picture_.depth_copies) {
    copy.is_gone |= copy.address == depth.address;
  }
}

void MetalSceneUpscale::FinishScene() {
  if (picture_.world_drawn || !picture_.scene_taken) {
    // No 2D was drawn over the world.
    TakeScene();
  }
  if (!picture_.surface) {
    return;
  }
  UpscaleSize size = {width_, height_};
  presenter()->GetUpscaleSize(size.output_width, size.output_height);
  if (size != upscale_size_) {
    upscale_size_ = size;
    upscale_size_frames_ = 0;
  } else {
    ++upscale_size_frames_;
  }
  if (upscale_size_frames_ < kUpscaleSettleFrames) {
    size.output_width = size.output_height = 0;
  }
  command_processor_.render_target_cache_->MakeContent(*picture_.surface);
  command_processor_.EndRenderEncoder();
  upscaler_->FinishScene(command_processor_.EnsureCommandBuffer(),
                         picture_.surface->texture(), size.output_width,
                         size.output_height);
}

void MetalSceneUpscale::JitterNextFrame(bool enlarged) {
  if (!enlarged) {
    jitter_[0] = jitter_[1] = 0.0f;
    return;
  }
  // As many places as it takes to have about 8 in each pixel on the screen.
  const float scale =
      float(upscale_size_.output_width) * upscale_size_.output_height /
      std::max(float(upscale_size_.width) * upscale_size_.height, 1.0f);
  const uint32_t count = std::clamp(uint32_t(8.0f * scale + 0.5f), 8u, 72u);
  jitter_index_ = jitter_index_ % count + 1;
  const auto halton = [](uint32_t index, uint32_t base) {
    float result = 0.0f, part = 1.0f;
    for (; index; index /= base) {
      part /= base;
      result += part * (index % base);
    }
    return result;
  };
  jitter_[0] = halton(jitter_index_, 2) - 0.5f;
  jitter_[1] = halton(jitter_index_, 3) - 0.5f;
}

void MetalSceneUpscale::JitterPackedCamera(const Shader& vertex_shader,
                                           const RegisterFile& regs,
                                           float* packed, size_t packed_size,
                                           const DrawJitter& jitter) const {
  const float by[2] = {jitter.x, jitter.y};
  for (uint32_t left = jitter.cameras; left; left &= left - 1) {
    const uint32_t constant = CameraConstant(std::countr_zero(left));
    const float* const in = reinterpret_cast<const float*>(
        &regs.values[XE_GPU_REG_SHADER_CONSTANT_000_X + constant * 4]);
    for (uint32_t i = 0; i < 4; ++i) {
      const uint32_t index =
          vertex_shader.constant_register_map().GetPackedFloatConstantIndex(
              constant + i);
      if (index == UINT32_MAX || (index + 1) * 16 > packed_size) {
        continue;
      }
      if (scene_->camera.columns) {
        for (uint32_t j = 0; j < 2; ++j) {
          packed[index * 4 + j] = in[i * 4 + j] + by[j] * in[i * 4 + 3];
        }
      } else if (i < 2) {
        for (uint32_t j = 0; j < 4; ++j) {
          packed[index * 4 + j] = in[i * 4 + j] + by[i] * in[12 + j];
        }
      }
    }
  }
}

void MetalSceneUpscale::FollowTargets(const RegisterFile& regs,
                                      uint32_t normalized_color_mask) {
  if (normalized_color_mask && IsPictureSurface(regs)) {
    if (auto* const target =
            command_processor_.render_target_cache_->GetColorRenderTarget(0)) {
      picture_.surface = target;
    }
  }
}

void MetalSceneUpscale::BeforeSwap() {
  if (frame_effects_) {
    frame_effects_->SetRamp(command_processor_.gamma_ramp_pwl_rgb());
    if (frame_effects_->OnSwapDue()) {
      frame_effects_->Run(command_processor_);
    }
  }
}

MetalSceneUpscale::Swapped MetalSceneUpscale::OnSwap(
    uint32_t frontbuffer_ptr, uint32_t frontbuffer_width,
    uint32_t frontbuffer_height, ui::metal::MetalPresenter* presenter) {
  Swapped swapped;
  if (frame_effects_) {
    swapped.hdr_gain =
        frame_effects_->OnSwap(presenter && presenter->IsHdrOn());
  }
  if (presenter) {
    presenter->SetHdrWanted(frame_effects_ && frame_effects_->MakesHdr());
  }
  const bool temporal = scene_ && presenter && presenter->WantsEnlarged();
  if (temporal != bool(upscaler_)) {
    SetTemporal(temporal);
  }
  if (upscaler_) {
    const bool has_scene = picture_.has_scene;
    if (TrackSwap(frontbuffer_ptr, frontbuffer_width, frontbuffer_height)) {
      swapped.enlarged = upscaler_->enlarged();
    } else if (has_scene) {
      // Made from a picture that wasn't finished.
      upscaler_->Forget();
    }
    JitterNextFrame(swapped.enlarged != nullptr);
  }
  return swapped;
}

void MetalSceneUpscale::Forget() {
  if (upscaler_) {
    upscaler_->Forget();
  }
  upscale_size_frames_ = 0;
}

}  // namespace metal
}  // namespace gpu
}  // namespace xe
