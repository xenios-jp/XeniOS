/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/metal/draw_coverage.h"

#include <algorithm>
#include <cmath>

#include "xenia/base/math.h"
#include "xenia/gpu/draw_util.h"
#include "xenia/gpu/xenos.h"

namespace xe {
namespace gpu {
namespace metal {

namespace {

using Positions = DrawExtentEstimator::LastVertexPositions;

struct Box {
  float left, top, right, bottom;
  bool IsEmpty() const { return !(left < right) || !(top < bottom); }
};

int64_t ToPixel(float edge) {
  return int64_t(std::clamp(edge, 0.0f, 65536.0f));
}

struct Viewport {
  float x_scale, x_offset, y_scale, y_offset;
};

// Positions already in pixels, and depth clamped rather than clipped.
bool IsWindowSpace(const RegisterFile& regs) {
  auto vte = regs.Get<reg::PA_CL_VTE_CNTL>();
  return regs.Get<reg::PA_CL_CLIP_CNTL>().clip_disable &&
         !vte.vport_x_scale_ena && !vte.vport_x_offset_ena &&
         !vte.vport_y_scale_ena && !vte.vport_y_offset_ena &&
         !vte.vport_z_scale_ena && !vte.vport_z_offset_ena && vte.vtx_xy_fmt &&
         vte.vtx_z_fmt;
}

Viewport GetViewport(const RegisterFile& regs) {
  auto vte = regs.Get<reg::PA_CL_VTE_CNTL>();
  return {
      vte.vport_x_scale_ena ? regs.Get<float>(XE_GPU_REG_PA_CL_VPORT_XSCALE)
                            : 1.0f,
      vte.vport_x_offset_ena ? regs.Get<float>(XE_GPU_REG_PA_CL_VPORT_XOFFSET)
                             : 0.0f,
      vte.vport_y_scale_ena ? regs.Get<float>(XE_GPU_REG_PA_CL_VPORT_YSCALE)
                            : 1.0f,
      vte.vport_y_offset_ena ? regs.Get<float>(XE_GPU_REG_PA_CL_VPORT_YOFFSET)
                             : 0.0f};
}

bool AlwaysPassesDepthStencil(reg::RB_DEPTHCONTROL dc) {
  using xenos::CompareFunction;
  return (!dc.z_enable || dc.zfunc == CompareFunction::kAlways) &&
         (!dc.stencil_enable ||
          (dc.stencilfunc == CompareFunction::kAlways &&
           (!dc.backface_enable ||
            dc.stencilfunc_bf == CompareFunction::kAlways)));
}

// Those of which it overwrites every bit, whichever way the draw faces.
uint8_t GetOverwrittenDepthPlanes(const DrawCoverageState& state) {
  using xenos::StencilOp;
  const reg::RB_DEPTHCONTROL dc = state.depth_control;
  if (!(state.bound_targets & 1) || !AlwaysPassesDepthStencil(dc)) {
    return 0;
  }
  auto front = state.regs.Get<reg::RB_STENCILREFMASK>();
  auto back =
      state.regs.Get<reg::RB_STENCILREFMASK>(XE_GPU_REG_RB_STENCILREFMASK_BF);
  uint8_t planes = 0;
  if (dc.z_enable && dc.z_write_enable) {
    planes |= edram_model::kPlaneDepth;
  }
  if (dc.stencil_enable &&
      (dc.stencilzpass == StencilOp::kReplace ||
       dc.stencilzpass == StencilOp::kZero) &&
      front.stencilwritemask == 0xFF &&
      (!dc.backface_enable || (dc.stencilzpass_bf == dc.stencilzpass &&
                               back.stencilwritemask == 0xFF &&
                               back.stencilref == front.stencilref))) {
    planes |= edram_model::kPlaneStencil;
  }
  return planes;
}

bool ReplacesColor(const RegisterFile& regs, uint32_t index) {
  auto blend = regs.Get<reg::RB_BLENDCONTROL>(
      reg::RB_BLENDCONTROL::rt_register_indices[index]);
  return blend.color_srcblend == xenos::BlendFactor::kOne &&
         blend.color_destblend == xenos::BlendFactor::kZero &&
         blend.color_comb_fcn == xenos::BlendOp::kAdd &&
         blend.alpha_srcblend == xenos::BlendFactor::kOne &&
         blend.alpha_destblend == xenos::BlendFactor::kZero &&
         blend.alpha_comb_fcn == xenos::BlendOp::kAdd;
}

// False if a vertex may be clipped.
bool ApplyViewport(const RegisterFile& regs, const Viewport& viewport,
                   Positions& positions) {
  auto clip_cntl = regs.Get<reg::PA_CL_CLIP_CNTL>();
  const float z_near = clip_cntl.dx_clip_space_def ? 0.0f : -1.0f;
  const float z = positions.z[0];
  if (!clip_cntl.clip_disable && !(z >= z_near && z <= 1.0f)) {
    return false;
  }
  for (uint32_t i = 0; i < positions.count; ++i) {
    // The fourth corner of a rectangle isn't given, so its Z is only known if
    // the others are equal.
    if (!clip_cntl.clip_disable && positions.z[i] != z) {
      return false;
    }
    positions.x[i] = positions.x[i] * viewport.x_scale + viewport.x_offset;
    positions.y[i] = positions.y[i] * viewport.y_scale + viewport.y_offset;
  }
  return true;
}

Box GetBounds(const Positions& positions) {
  Box box = {positions.x[0], positions.y[0], positions.x[0], positions.y[0]};
  for (uint32_t i = 1; i < positions.count; ++i) {
    box.left = std::min(box.left, positions.x[i]);
    box.top = std::min(box.top, positions.y[i]);
    box.right = std::max(box.right, positions.x[i]);
    box.bottom = std::max(box.bottom, positions.y[i]);
  }
  return box;
}

// Whether a rectangle list, or two triangles, cover the whole of their bounds.
bool FillsBounds(xenos::PrimitiveType type, const Positions& positions,
                 const Box& bounds) {
  const uint32_t count = positions.count;
  if (!count || count != QuadVertexCount(type)) {
    return false;
  }
  // Bit 0 for the top left corner, 1 top right, 2 bottom left, 3 bottom right.
  uint32_t corners[DrawExtentEstimator::kMaxLastVertices];
  uint32_t seen[2] = {};
  for (uint32_t i = 0; i < count; ++i) {
    const float x = positions.x[i], y = positions.y[i];
    if ((x != bounds.left && x != bounds.right) ||
        (y != bounds.top && y != bounds.bottom)) {
      return false;
    }
    corners[i] = uint32_t(1) << (uint32_t(x == bounds.right) |
                                 (uint32_t(y == bounds.bottom) << 1));
    seen[i / 3] |= corners[i];
  }
  if (count == 3) {
    return xe::bit_count(seen[0]) == 3;
  }
  if (count == 4 ? (seen[0] | seen[1]) != 0xF
                 : xe::bit_count(seen[0]) != 3 || xe::bit_count(seen[1]) != 3) {
    return false;
  }
  // The edge the triangles share has to join opposite corners.
  const uint32_t edge = count == 6 ? seen[0] & seen[1]
                        : type == xenos::PrimitiveType::kTriangleStrip
                            ? corners[1] | corners[2]
                            : corners[0] | corners[2];
  return edge == 0b1001 || edge == 0b0110;
}

// Whether the triangle covers every sample of the pixels in the box. They are
// at least 1/16 of a pixel inside it. 1/64 is left for the rounding.
bool TriangleCovers(const Positions& positions, const Box& box) {
  const float* x = positions.x;
  const float* y = positions.y;
  const double area = (double(x[1]) - x[0]) * (double(y[2]) - y[0]) -
                      (double(y[1]) - y[0]) * (double(x[2]) - x[0]);
  if (!area) {
    return false;
  }
  for (uint32_t i = 0; i < 3; ++i) {
    const double dx = x[(i + 1) % 3] - double(x[i]);
    const double dy = y[(i + 1) % 3] - double(y[i]);
    const double min_distance = std::sqrt(dx * dx + dy * dy) / 64.0;
    for (uint32_t corner = 0; corner < 4; ++corner) {
      const double px =
          (corner & 1) ? box.right - 1.0 / 16.0 : box.left + 1.0 / 16.0;
      const double py =
          (corner & 2) ? box.bottom - 1.0 / 16.0 : box.top + 1.0 / 16.0;
      if (std::copysign(1.0, area) * (dx * (py - y[i]) - dy * (px - x[i])) <
          min_distance) {
        return false;
      }
    }
  }
  return true;
}

void SetConstantDepth(const DrawCoverageState& state,
                      const Positions& positions, DrawCoverage& coverage) {
  if (coverage.depth_planes & edram_model::kPlaneStencil) {
    coverage.constant_planes = edram_model::kPlaneStencil;
    coverage.depth_stencil =
        state.depth_control.stencilzpass == xenos::StencilOp::kReplace
            ? state.regs.Get<reg::RB_STENCILREFMASK>().stencilref
            : 0;
  }
  if (!(coverage.depth_planes & edram_model::kPlaneDepth)) {
    return;
  }
  // As the draw has it, which depends on the primitive type.
  float offset_scale, offset;
  draw_util::GetPreferredFacePolygonOffset(
      state.regs, draw_util::IsPrimitivePolygonal(state.regs), offset_scale,
      offset);
  if (offset_scale || offset) {
    return;
  }
  bool z_zero = true, z_same = true;
  for (uint32_t i = 0; i < positions.count; ++i) {
    z_zero &= positions.z[i] <= 0.0f;
    z_same &= positions.z[i] == positions.z[0];
  }
  // 0 and 1 are exact in both formats. In D24S8, transfers round any other
  // depth to the nearest even of the depth times 0xFFFFFF in float32.
  const float z = z_zero ? 0.0f : positions.z[0];
  if (!z_zero && !(z_same && (z == 1.0f || (state.depth_is_d24s8 && z >= 0.0f &&
                                            z <= 1.0f)))) {
    return;
  }
  const uint32_t guest_depth =
      state.depth_is_d24s8 ? uint32_t(std::nearbyint(z * float(0xFFFFFF)))
                           : xenos::Float32To20e4(z, true);
  coverage.constant_planes |= edram_model::kPlaneDepth;
  coverage.depth_stencil |= guest_depth << 8;
  // As the viewport of a draw has it (full_float24_in_0_to_1).
  coverage.host_depth = state.depth_is_d24s8 ? z : z * 0.5f;
}

}  // namespace

uint32_t GetOverwrittenTargets(const DrawCoverageState& state) {
  const RegisterFile& regs = state.regs;
  if (!IsWindowSpace(regs) &&
      (!state.color_write_mask || regs.Get<reg::PA_CL_CLIP_CNTL>().ucp_ena)) {
    return 0;
  }
  // Which way a rectangle faces isn't worked out, so any culling may drop it.
  auto sc_mode = regs.Get<reg::PA_SU_SC_MODE_CNTL>();
  auto color_control = regs.Get<reg::RB_COLORCONTROL>();
  if (sc_mode.poly_mode == xenos::PolygonModeEnable::kDualMode ||
      sc_mode.cull_front || sc_mode.cull_back ||
      (regs[XE_GPU_REG_PA_SC_AA_MASK] & 0xF) != 0xF ||
      color_control.alpha_to_mask_enable ||
      (color_control.alpha_test_enable &&
       color_control.alpha_func != xenos::CompareFunction::kAlways)) {
    return 0;
  }
  const bool depth = GetOverwrittenDepthPlanes(state) != 0;
  if (!state.color_write_mask) {
    return depth && !state.has_pixel_shader ? 1 : 0;
  }
  if (!state.has_pixel_shader || state.pixel_shader_kills ||
      ((state.bound_targets & 1) &&
       !AlwaysPassesDepthStencil(state.depth_control))) {
    return 0;
  }
  uint32_t targets = depth ? 1 : 0;
  for (uint32_t i = 0; i < xenos::kMaxColorRenderTargets; ++i) {
    const uint32_t components = (state.color_write_mask >> (i * 4)) & 0xF;
    if (!components) {
      continue;
    }
    const uint32_t target = uint32_t(2) << i;
    if (components != 0xF || !(state.bound_targets & target) ||
        !ReplacesColor(regs, i)) {
      return 0;
    }
    targets |= target;
  }
  return targets;
}

std::optional<DrawCoverage> GetDrawCoverage(const DrawCoverageState& state,
                                            uint32_t overwritten_targets,
                                            Positions positions) {
  const RegisterFile& regs = state.regs;
  if (!overwritten_targets || !positions.valid) {
    return std::nullopt;
  }
  for (uint32_t i = 0; i < positions.count; ++i) {
    // Another may clip a vertex, or move it in the perspective divide.
    if (positions.w[i] != 1.0f) {
      return std::nullopt;
    }
  }
  const bool through_viewport = !IsWindowSpace(regs);
  const Viewport viewport = GetViewport(regs);
  if (through_viewport && !ApplyViewport(regs, viewport, positions)) {
    return std::nullopt;
  }

  float offset_x = 0.0f, offset_y = 0.0f;
  if (regs.Get<reg::PA_SU_SC_MODE_CNTL>().vtx_window_offset_enable &&
      !state.window_offset_in_edram) {
    auto window_offset = regs.Get<reg::PA_SC_WINDOW_OFFSET>();
    offset_x += float(window_offset.window_x_offset);
    offset_y += float(window_offset.window_y_offset);
  }
  if (state.half_pixel_offset && regs.Get<reg::PA_SU_VTX_CNTL>().pix_center ==
                                     xenos::PixelCenter::kD3DZero) {
    offset_x += 0.5f;
    offset_y += 0.5f;
  }

  // The scissor, and the host viewport where it clips.
  draw_util::Scissor scissor;
  draw_util::GetScissor(regs, scissor, true, state.window_offset_in_edram);
  int64_t left = scissor.offset[0];
  int64_t top = scissor.offset[1];
  int64_t right = left + scissor.extent[0];
  int64_t bottom = top + scissor.extent[1];
  const float scissor_left = float(left), scissor_top = float(top);
  const float scissor_right = float(right), scissor_bottom = float(bottom);
  if (through_viewport && !regs.Get<reg::PA_CL_CLIP_CNTL>().clip_disable) {
    // Snapped to whole pixels like in draw_util::GetHostViewportInfo.
    const float x = viewport.x_offset + offset_x;
    const float y = viewport.y_offset + offset_y;
    const float x_extent = std::abs(viewport.x_scale);
    const float y_extent = std::abs(viewport.y_scale);
    if (!(x_extent < 8192.0f && y_extent < 8192.0f && std::abs(x) < 8192.0f &&
          std::abs(y) < 8192.0f)) {
      return std::nullopt;
    }
    left = std::max(left, int64_t(std::floor(x - x_extent)));
    top = std::max(top, int64_t(std::floor(y - y_extent)));
    right = std::min(right, int64_t(std::floor(x + x_extent)));
    bottom = std::min(bottom, int64_t(std::floor(y + y_extent)));
  }

  Box box = GetBounds(positions);
  const xenos::PrimitiveType primitive_type =
      regs.Get<reg::VGT_DRAW_INITIATOR>().prim_type;
  const bool triangle = primitive_type == xenos::PrimitiveType::kTriangleList &&
                        positions.count == 3;
  if (triangle) {
    box.left = std::max(box.left, float(left) - offset_x);
    box.top = std::max(box.top, float(top) - offset_y);
    box.right = std::min(box.right, float(right) - offset_x);
    box.bottom = std::min(box.bottom, float(bottom) - offset_y);
  }
  if (box.IsEmpty() ||
      !(triangle ? TriangleCovers(positions, box)
                 : FillsBounds(primitive_type, positions, box))) {
    return std::nullopt;
  }
  box.left += offset_x;
  box.top += offset_y;
  box.right += offset_x;
  box.bottom += offset_y;

  // The viewport's float rounding moves the edges. Every sample is at least
  // 1/8 of a pixel inside its pixel, so 1/16 of it may be missing.
  const float margin = through_viewport ? 1.0f / 16.0f : 0.0f;
  float pixels_left = std::ceil(box.left - margin);
  float pixels_top = std::ceil(box.top - margin);
  float pixels_right = std::floor(box.right + margin);
  float pixels_bottom = std::floor(box.bottom + margin);
  if (!triangle && !(overwritten_targets & ~state.single_sample_targets)) {
    // The only sample is the center, drawn if inside, or on the left or top
    // edge. The rasterizer snaps the corners to a grid finer than 1/256 of a
    // pixel, so 1/4096 off a center still is on it.
    constexpr float kOnEdge = 1.0f / 4096.0f, kInside = 1.0f / 256.0f;
    pixels_left = std::min(pixels_left, std::ceil(box.left - 0.5f - kOnEdge));
    pixels_top = std::min(pixels_top, std::ceil(box.top - 0.5f - kOnEdge));
    pixels_right =
        std::max(pixels_right, std::floor(box.right - 0.5f - kInside) + 1.0f);
    pixels_bottom =
        std::max(pixels_bottom, std::floor(box.bottom - 0.5f - kInside) + 1.0f);
  }
  left = std::max(left, ToPixel(pixels_left));
  top = std::max(top, ToPixel(pixels_top));
  right = std::min(right, ToPixel(pixels_right));
  bottom = std::min(bottom, ToPixel(pixels_bottom));
  if (right <= left || bottom <= top || right > 16384 || bottom > 16384) {
    return std::nullopt;
  }

  if (state.band_count) {
    // A copy in every band is one rectangle only if it fills the bands.
    if ((overwritten_targets & ~state.strip_merged_targets) || top ||
        bottom < int64_t(state.band_rows)) {
      return std::nullopt;
    }
    bottom = int64_t(state.band_rows) * state.band_count;
  }

  DrawCoverage coverage = {
      uint32_t(left),
      uint32_t(top),
      uint32_t(right),
      uint32_t(bottom),
      std::max(box.left + margin, scissor_left),
      std::max(box.top + margin, scissor_top),
      std::min(box.right - margin, scissor_right),
      std::min(box.bottom - margin, scissor_bottom),
  };
  if (overwritten_targets & 1) {
    coverage.depth_planes = GetOverwrittenDepthPlanes(state);
  }
  if (!state.color_write_mask) {
    SetConstantDepth(state, positions, coverage);
  }
  return coverage;
}

}  // namespace metal
}  // namespace gpu
}  // namespace xe
