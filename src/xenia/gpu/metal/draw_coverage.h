/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_METAL_DRAW_COVERAGE_H_
#define XENIA_GPU_METAL_DRAW_COVERAGE_H_

#include <cstdint>
#include <optional>

#include "xenia/gpu/draw_extent_estimator.h"
#include "xenia/gpu/metal/edram_model.h"
#include "xenia/gpu/register_file.h"
#include "xenia/gpu/registers.h"
#include "xenia/gpu/xenos.h"

namespace xe {
namespace gpu {
namespace metal {

// The vertices of a draw that may be a quad: three corners of a rectangle list,
// four of a triangle strip, fan or quad list, six of a triangle list. 0 for
// other primitive types.
inline uint32_t QuadVertexCount(xenos::PrimitiveType type) {
  using xenos::PrimitiveType;
  return type == PrimitiveType::kRectangleList  ? 3
         : type == PrimitiveType::kTriangleList ? 6
         : type == PrimitiveType::kTriangleStrip ||
                 type == PrimitiveType::kTriangleFan ||
                 type == PrimitiveType::kQuadList
             ? 4
             : 0;
}

// What decides which pixels a draw is sure to overwrite, besides its vertices.
// In the masks of render targets, bit 0 is depth and stencil, 1 + i color i.
struct DrawCoverageState {
  const RegisterFile& regs;
  // Normalized, as given to RenderTargetCache::Update.
  reg::RB_DEPTHCONTROL depth_control;
  uint32_t color_write_mask = 0;
  uint32_t bound_targets = 0;
  uint32_t single_sample_targets = 0;
  uint32_t strip_merged_targets = 0;
  bool depth_is_d24s8 = false;
  bool has_pixel_shader = false;
  bool pixel_shader_kills = false;
  bool half_pixel_offset = false;
  // The window offset is in the EDRAM bases, not in the viewport and scissor.
  bool window_offset_in_edram = false;
  // Drawn into each of band_count bands of band_rows rows of strip-merged
  // render targets, clamped to the band. 0 for other draws.
  uint32_t band_count = 0;
  uint32_t band_rows = 0;
};

struct DrawCoverage {
  // Whole guest pixels, half open. Every sample of them is overwritten.
  uint32_t left, top, right, bottom;
  // No sample outside these edges, in pixels, is written.
  float touched_left, touched_top, touched_right, touched_bottom;
  // Of the depth target if it is among the overwritten ones.
  uint8_t depth_planes = 0;
  // Those where every sample gets these guest depth and stencil bits, and this
  // depth.
  uint8_t constant_planes = 0;
  uint32_t depth_stencil = 0;
  float host_depth = 0.0f;
};

// The render targets of which the draw overwrites all of every sample it
// covers, if it is one rectangle. 0 if it may keep a part of any color it
// writes. Of the depth target, depth or stencil may be all it overwrites.
// For draws that are rasterized, without tessellation and memory export, and
// not dropped later: what they are noted to overwrite is gone.
uint32_t GetOverwrittenTargets(const DrawCoverageState& state);

// The pixels it does that to, given what GetOverwrittenTargets returned.
// Nothing if its vertices aren't sure to cover any.
std::optional<DrawCoverage> GetDrawCoverage(
    const DrawCoverageState& state, uint32_t overwritten_targets,
    DrawExtentEstimator::LastVertexPositions positions);

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_METAL_DRAW_COVERAGE_H_
