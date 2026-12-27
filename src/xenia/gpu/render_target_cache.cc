/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/render_target_cache.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "xenia/base/assert.h"
#include "xenia/base/cvar.h"
#include "xenia/base/filesystem.h"
#include "xenia/base/logging.h"
#include "xenia/base/math.h"
#include "xenia/gpu/draw_util.h"
#include "xenia/gpu/gpu_flags.h"
#include "xenia/gpu/register_file.h"
#include "xenia/gpu/registers.h"
#include "xenia/gpu/trace_writer.h"
#include "xenia/gpu/xenos.h"

DECLARE_bool(strip_merge_log);

DEFINE_bool(
    depth_clear_retarget_4x, true,
    "When the guest clears depth, stencil or both by drawing one rectangle "
    "that writes a constant (depth 0 or 1 with depth function always, "
    "stencil replaced with function always, no color, no pixel shader, whole "
    "pixels) through a 4x MSAA view of EDRAM tiles that a 1x or 2x depth "
    "render target of the same format, base and pitch owns, write the "
    "constant into the owner instead of transferring ownership to the 4x view "
    "and "
    "back.",
    "GPU");

DEFINE_bool(log_transfers, false,
            "Log every EDRAM ownership transfer with its source and "
            "destination render target and tile range.",
            "GPU.Debug");
DEFINE_bool(
    debug_msaa_2x_as_4x, false,
    "Use 4x MSAA with 2 samples instead of native 2x MSAA when available. "
    "For scalability testing on host GPU APIs where 2x is not mandatory. MSAA "
    "will be of a similar or worse quality and use more memory.",
    "GPU.Debug");
DEFINE_bool(
    depth_transfer_not_equal_test, true,
    "When transferring data between depth render targets, use the \"not "
    "equal\" test to avoid writing rewriting depth via shader depth output if "
    "it's the same as the one currently in the depth buffer in case of round "
    "trips of the data.\n"
    "Settings this to true may make transfer round trips more friendly to "
    "depth compression depending on how the GPU implements it (as arbitrary "
    "depth output may result in it being disabled completely), which is "
    "beneficial to subsequent rendering, while setting this to false may "
    "reduce bandwidth usage during transfers as the previous depth won't need "
    "to be read.",
    "GPU.Debug");
// Lossless round trip: 545407F2.
// Lossy round trip with the "greater or equal" test afterwards: 4D530919.
// Lossy round trip with the "equal" test afterwards: 535107F5, 565507EF.
DEFINE_bool(
    depth_float24_round, false,
    "Whether to round to the nearest even, rather than truncating (rounding "
    "towards zero), the depth when converting it to 24-bit floating-point "
    "(20e4) from the host precision (32-bit floating point) when using a host "
    "depth buffer.\n"
    "false:\n"
    " Recommended.\n"
    " The conversion may move the depth values farther away from the camera.\n"
    " Without depth_float24_convert_in_pixel_shader:\n"
    "  The \"greater or equal\" depth test function continues to work fine if "
    "the full host precision depth data is lost, it's still possible to draw "
    "another pass of the same geometry with it.\n"
    "  (See the description of depth_float24_convert_in_pixel_shader for more "
    "information about full precision depth data loss.)\n"
    " With depth_float24_convert_in_pixel_shader:\n"
    "  Faster - the pixel shader for hidden surfaces may still be skipped "
    "(using conservative depth output).\n"
    "true:\n"
    " Only for special cases of issues caused by minor 32-bit floating-point "
    "rounding errors, for instance, when the game tries to draw something at "
    "the camera plane by setting Z of the vertex position to W.\n"
    " The conversion may move the depth values closer or farther.\n"
    " Using the same rounding mode as in the Direct3D 9 reference rasterizer.\n"
    " Without depth_float24_convert_in_pixel_shader:\n"
    "  Not possible to recover from a full host precision depth data loss - in "
    "subsequent passes of rendering the same geometry, half of the samples "
    "will be failing the depth test with the \"greater or equal\" depth test "
    "function.\n"
    " With depth_float24_convert_in_pixel_shader:\n"
    "  Slower - depth rejection before the pixel shader is not possible.\n"
    "When the depth buffer is emulated in software (via the fragment shader "
    "interlock / rasterizer-ordered view), this is ignored, and rounding to "
    "the nearest even is always done.",
    "GPU");
// With MSAA, when converting the depth in pixel shaders, they must run at
// sample frequency - otherwise, if the depth is the same for the entire pixel,
// intersections of polygons cannot be antialiased.
//
// Important usage note: When using this mode, bounds of the fixed-function
// viewport must be converted to and back from float24 too (preferably using
// rounding to the nearest even regardless of whether truncation was requested
// for the values, to reduce the error already caused by truncation rather than
// to amplify it). This ensures that clamping to the viewport bounds, which
// happens after the pixel shader even if it overwrites the resulting depth, is
// never done to a value not representable as float24 (for example, if the
// minimum Z is a number too small to be represented as float24, but not zero,
// it won't be possible to write what should become 0x000000 to the depth
// buffer). Note that this may add some error to the depth values from the
// rasterizer; however, modifying Z in the vertex shader to make interpolated
// depth values would cause clipping to be done to different bounds, which may
// be more undesirable, especially in cases when Z is explicitly set to a value
// like 0 or W (in such cases, the adjusted polygon may go outside 0...W in clip
// space and disappear).
//
// If false, doing the depth test at the host precision, converting to 20e4 to
// support reinterpretation, but keeping track of both the last color (or
// non-20e4 depth) value (let's call it stored_f24) and the last host depth
// value (stored_host) for each EDRAM pixel, reloading the last host depth value
// if stored_f24 == to_f24(stored_host) (otherwise it was overwritten by
// something else, like clearing, or an actually used color buffer; this is
// inexact though, and will incorrectly load pixels that were overwritten by
// something else in the EDRAM, but turned out to have the same value on the
// guest as before - an outdated host-precision value will be loaded in these
// cases instead).
DEFINE_bool(
    depth_float24_convert_in_pixel_shader, false,
    "Whether to convert the depth values to 24-bit floating-point (20e4) from "
    "the host precision (32-bit floating point) directly in the pixel shaders "
    "of guest draws when using a host depth buffer.\n"
    "This prevents visual artifacts (interleaved stripes of parts of surfaces "
    "rendered and parts not rendered, having either the same width in case of "
    "the \"greater or equal\" depth test function, or the former being much "
    "thinner than the latter with the \"equal\" function) if the full host "
    "precision depth data is lost.\n"
    "This issue may happen if the game reloads the depth data previously "
    "evicted from the EDRAM to the RAM back to the EDRAM, but the EDRAM region "
    "that previously contained that depth buffer was overwritten by another "
    "depth buffer, or the game loads it to a different location in the EDRAM "
    "than it was previously placed at, thus Xenia is unable to restore the "
    "depth data with the original precision, and instead falls back to "
    "converting the lower-precision values, so in subsequent rendering passes "
    "for the same geometry, the actual depth values of the surfaces don't "
    "match those stored in the depth buffer anymore.\n"
    "This is a costly option because it makes the GPU unable to use depth "
    "buffer compression, and also with MSAA, forces the pixel shader to run "
    "for every subpixel sample rather than for the entire pixel, making pixel "
    "shading 2 or 4 times heavier depending on the MSAA sample count.\n"
    "The rounding direction is controlled by the depth_float24_round "
    "configuration variable.\n"
    "Note that with depth_float24_round = true, this becomes even more costly "
    "because pixel shaders must be executed regardless of whether the surface "
    "is behind the previously drawn surfaces. With depth_float24_round = "
    "false, conservative depth output is used, however, so depth rejection "
    "before the pixel shader may still work.\n"
    "If sample-rate shading is not supported by the host GPU, the conversion "
    "in the pixel shader is done only when MSAA is not used.\n"
    "When the depth buffer is emulated in software (via the fragment shader "
    "interlock / rasterizer-ordered view), this is ignored because 24-bit "
    "depth is always used directly.",
    "GPU");
DEFINE_bool(
    draw_resolution_scaled_texture_offsets, true,
    "Apply offsets from texture fetch instructions taking resolution scale "
    "into account for render-to-texture, for more correct shadow filtering, "
    "bloom, etc., in some cases.",
    "GPU");
DEFINE_uint32(
    draw_resolution_scale_threshold, 0,
    "Surface pitch in pixels at or below render targets skip being upscaled "
    "by draw_resolution_scale_x/y. 0 disables it.\n"
    "Small offscreen surfaces like bloom or depth of field buffers often "
    "break when upscaled and keeping them native avoids that. The pitch "
    "is compared after alignment to 80 pixel EDRAM tiles, so prefer "
    "conservative values, only as high as the broken effects need.\n"
    "Host render targets only.",
    "GPU");
DEFINE_bool(
    gamma_render_target_as_unorm16, true,
    "When the host can't write 8 bits per component pixels with piecewise "
    "linear gamma encoding directly with correct blending, use the 16-bit "
    "unsigned normalized format, if supported, for conceptually correct "
    "8_8_8_8_GAMMA render target format blending in linear color space. "
    "Greatly increases accuracy for this format, but may result in render "
    "target copying costs if the game switches between 8_8_8_8_GAMMA and "
    "8_8_8_8 views for the same EDRAM render target.",
    "GPU.Debug");
DEFINE_bool(
    mrt_edram_used_range_clamp_to_min, true,
    "With host render targets, if multiple render targets are bound, estimate "
    "the EDRAM range modified in any of them to be not bigger than the "
    "distance between any two render targets in the EDRAM, rather than "
    "allowing the last one claim the rest of the EDRAM.\n"
    "Has effect primarily on draws without viewport clipping.\n"
    "Setting this to false results in higher accuracy in rare cases, but may "
    "increase the amount of copying that needs to be done sometimes.",
    "GPU.Debug");
DEFINE_bool(
    native_stencil_value_output, true,
    "Use pixel shader stencil reference output where available for purposes "
    "like copying between render targets. Can be disabled for scalability "
    "testing, in this case, much more expensive drawing of 8 quads will be "
    "done.",
    "GPU");
DEFINE_bool(
    snorm16_render_target_full_range, true,
    "When the host can only support 16_16 and 16_16_16_16 render targets as "
    "-1...1, remap -32...32 to -1...1 to use the full possible range of "
    "values, at the expense of multiplicative blending correctness.",
    "GPU.Debug");
DEFINE_bool(
    value_convert_7e3_8888_reuse, true,
    "Decode (HDR float to LDR unorm) instead of bit-reinterpreting when a 7e3 "
    "(2_10_10_10_FLOAT) EDRAM tile is reused in place as 8_8_8_8 and the "
    "reusing draw blends over it, so the background is not colored garbage "
    "(e.g. Deadly Premonition foliage).\n"
    "On by default. Set to false to force bit-exact reinterpretation if a "
    "title regresses.",
    "GPU");
UPDATE_from_bool(value_convert_7e3_8888_reuse, 2026, 6, 28, 12, false);
// Enabled by default as the GPU is overall usually the bottleneck when the
// pixel shader interlock render backend implementation is used, anything that
// may improve GPU performance is favorable.
DEFINE_bool(
    execute_unclipped_draw_vs_on_cpu_for_psi_render_backend, true,
    "If execute_unclipped_draw_vs_on_cpu is enabled, execute the vertex shader "
    "for unclipped draws on the CPU even when using the pixel shader interlock "
    "(rasterizer-ordered view) implementation of the render backend on the "
    "host, for which no expensive copying between host render targets is "
    "needed when the ownership of a EDRAM range is changed.\n"
    "If this is enabled, excessive barriers may be eliminated when switching "
    "between different render targets in separate EDRAM locations.",
    "GPU.Debug");
DEFINE_bool(
    direct_host_resolve, true,
    "Resolve host render targets straight into shared memory where the copy "
    "needs no format conversion, instead of dumping them into the EDRAM buffer "
    "and copying back out of it. Saves a compute pass and its barrier per "
    "resolve.\n"
    "Set to false to always take the EDRAM path.",
    "GPU");
DEFINE_bool(
    aliased_depth_read_only, true,
    "Matches interlock behavior by handling disjoint color and depth aliases "
    "for host render targets, keeping read-only depth bound when color writes "
    "only the unused stencil bits. May slightly increase overhead from keeping "
    "both host targets live and bound.",
    "GPU.Debug");
DEFINE_string(
    edram_tile_count, "auto",
    "EDRAM size the guest renders into.\n"
    " auto: standard, or extended for a title with a patch that asks for it "
    "(default).\n"
    " standard: 10 MB in 2048 tiles like real hardware.\n"
    " extended: 40 MB in 8192 tiles, room for patches that render at "
    "resolutions 10 MB can't hold without resolution scaling. Unpatched titles "
    "may use more host memory for render targets and the EDRAM buffer. Metal "
    "only.",
    "GPU");

namespace xe {
namespace gpu {

void RenderTargetCache::GetPSIColorFormatInfo(
    xenos::ColorRenderTargetFormat format, uint32_t write_mask,
    float& clamp_rgb_low, float& clamp_alpha_low, float& clamp_rgb_high,
    float& clamp_alpha_high, uint32_t& keep_mask_low,
    uint32_t& keep_mask_high) {
  keep_mask_low = keep_mask_high = 0;
  switch (format) {
    case xenos::ColorRenderTargetFormat::k_8_8_8_8:
    case xenos::ColorRenderTargetFormat::k_8_8_8_8_GAMMA: {
      clamp_rgb_low = clamp_alpha_low = 0.0f;
      clamp_rgb_high = clamp_alpha_high = 1.0f;
      for (uint32_t i = 0; i < 4; ++i) {
        if (!(write_mask & (1 << i))) {
          keep_mask_low |= uint32_t(0xFF) << (i * 8);
        }
      }
    } break;
    case xenos::ColorRenderTargetFormat::k_2_10_10_10:
    case xenos::ColorRenderTargetFormat::k_2_10_10_10_AS_10_10_10_10: {
      clamp_rgb_low = clamp_alpha_low = 0.0f;
      clamp_rgb_high = clamp_alpha_high = 1.0f;
      for (uint32_t i = 0; i < 3; ++i) {
        if (!(write_mask & (1 << i))) {
          keep_mask_low |= uint32_t(0x3FF) << (i * 10);
        }
      }
      if (!(write_mask & 0b1000)) {
        keep_mask_low |= uint32_t(3) << 30;
      }
    } break;
    case xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT:
    case xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT_AS_16_16_16_16: {
      clamp_rgb_low = clamp_alpha_low = 0.0f;
      clamp_rgb_high = 31.875f;
      clamp_alpha_high = 1.0f;
      for (uint32_t i = 0; i < 3; ++i) {
        if (!(write_mask & (1 << i))) {
          keep_mask_low |= uint32_t(0x3FF) << (i * 10);
        }
      }
      if (!(write_mask & 0b1000)) {
        keep_mask_low |= uint32_t(3) << 30;
      }
    } break;
    case xenos::ColorRenderTargetFormat::k_16_16:
    case xenos::ColorRenderTargetFormat::k_16_16_16_16:
      // Alpha clamping affects blending source, so it's non-zero for alpha for
      // k_16_16 (the render target is fixed-point). There's one deviation from
      // how Direct3D 11.3 functional specification defines SNorm conversion
      // (NaN should be 0, not the lowest negative number), and that needs to be
      // handled separately. -32 is 0x8000 on real hardware.
      clamp_rgb_low = clamp_alpha_low = -32.0f;
      clamp_rgb_high = clamp_alpha_high = 32767.0f / 1024.0f;
      if (!(write_mask & 0b0001)) {
        keep_mask_low |= 0xFFFFu;
      }
      if (!(write_mask & 0b0010)) {
        keep_mask_low |= 0xFFFF0000u;
      }
      if (format == xenos::ColorRenderTargetFormat::k_16_16_16_16) {
        if (!(write_mask & 0b0100)) {
          keep_mask_high |= 0xFFFFu;
        }
        if (!(write_mask & 0b1000)) {
          keep_mask_high |= 0xFFFF0000u;
        }
      } else {
        write_mask &= 0b0011;
      }
      break;
    case xenos::ColorRenderTargetFormat::k_16_16_FLOAT:
    case xenos::ColorRenderTargetFormat::k_16_16_16_16_FLOAT:
      // No NaNs on the Xbox 360 GPU, though can't use the extended range with
      // Direct3D and Vulkan conversions.
      // TODO(Triang3l): Use the extended-range encoding in all implementations.
      clamp_rgb_low = clamp_alpha_low = -65504.0f;
      clamp_rgb_high = clamp_alpha_high = 65504.0f;
      if (!(write_mask & 0b0001)) {
        keep_mask_low |= 0xFFFFu;
      }
      if (!(write_mask & 0b0010)) {
        keep_mask_low |= 0xFFFF0000u;
      }
      if (format == xenos::ColorRenderTargetFormat::k_16_16_16_16_FLOAT) {
        if (!(write_mask & 0b0100)) {
          keep_mask_high |= 0xFFFFu;
        }
        if (!(write_mask & 0b1000)) {
          keep_mask_high |= 0xFFFF0000u;
        }
      } else {
        write_mask &= 0b0011;
      }
      break;
    case xenos::ColorRenderTargetFormat::k_32_FLOAT:
      // No clamping - let min/max always pick the original value.
      clamp_rgb_low = clamp_alpha_low = clamp_rgb_high = clamp_alpha_high =
          std::nanf("");
      write_mask &= 0b0001;
      if (!(write_mask & 0b0001)) {
        keep_mask_low = ~uint32_t(0);
      }
      break;
    case xenos::ColorRenderTargetFormat::k_32_32_FLOAT:
      // No clamping - let min/max always pick the original value.
      clamp_rgb_low = clamp_alpha_low = clamp_rgb_high = clamp_alpha_high =
          std::nanf("");
      write_mask &= 0b0011;
      if (!(write_mask & 0b0001)) {
        keep_mask_low = ~uint32_t(0);
      }
      if (!(write_mask & 0b0010)) {
        keep_mask_high = ~uint32_t(0);
      }
      break;
    default:
      assert_unhandled_case(format);
      // Disable invalid render targets.
      write_mask = 0;
      break;
  }
  // Special case handled in the shaders for empty write mask to completely skip
  // a disabled render target: all keep bits are set.
  if (!write_mask) {
    keep_mask_low = keep_mask_high = ~uint32_t(0);
  }
}

bool RenderTargetCache::ColorOverlapsDepthStencil(
    xenos::ColorRenderTargetFormat color_format, uint32_t color_keep_mask_low,
    uint32_t color_keep_mask_high,
    reg::RB_DEPTHCONTROL normalized_depth_control) {
  uint32_t depth_stencil_used_bits = 0;
  if (normalized_depth_control.z_enable) {
    depth_stencil_used_bits |= 0xFFFFFF00u;
  }
  if (normalized_depth_control.stencil_enable) {
    depth_stencil_used_bits |= 0x000000FFu;
  }
  uint32_t color_written_bits = ~color_keep_mask_low;
  if (xenos::IsColorRenderTargetFormat64bpp(color_format)) {
    // Conservatively treat either half as overlapping a 32bpp depth sample.
    color_written_bits |= ~color_keep_mask_high;
  }
  return (color_written_bits & depth_stencil_used_bits) != 0;
}

uint32_t RenderTargetCache::Transfer::GetRangeRectangles(
    uint32_t start_tiles, uint32_t end_tiles, RenderTargetKey key,
    bool is_64bpp, uint32_t edram_tile_count, Rectangle* rectangles_out,
    const Rectangle* cutout) {
  uint32_t base_tiles = key.base_tiles;
  uint32_t pitch_tiles = key.GetPitchTiles();
  xenos::MsaaSamples msaa_samples = key.msaa_samples;
  // EDRAM addressing wrapping must be handled by doing GetRangeRectangles for
  // two clamped ranges, in this case start_tiles == end_tiles will also
  // unambiguously mean an empty range rather than the entire EDRAM.
  assert_true(start_tiles < edram_tile_count);
  assert_true(end_tiles <= edram_tile_count);
  assert_true(start_tiles <= end_tiles);
  // If start_tiles < base_tiles, this is the tail after EDRAM addressing
  // wrapping.
  assert_true(start_tiles >= base_tiles || end_tiles <= base_tiles);
  assert_not_zero(pitch_tiles);
  if (start_tiles == end_tiles) {
    return 0;
  }
  uint32_t tile_width =
      xenos::kEdramTileWidthSamples >>
      (uint32_t(msaa_samples >= xenos::MsaaSamples::k4X) + uint32_t(is_64bpp));
  uint32_t tile_height = xenos::kEdramTileHeightSamples >>
                         uint32_t(msaa_samples >= xenos::MsaaSamples::k2X);
  // If the first and / or the last rows have the same X spans as the middle
  // part, merge them with it.
  uint32_t rectangle_count = 0;
  uint32_t local_start =
      key.GetNonWrappedTileIndex(start_tiles, edram_tile_count) - base_tiles;
  uint32_t local_end = local_start + (end_tiles - start_tiles);
  // Inclusive.
  uint32_t rows_start = local_start / pitch_tiles;
  // Exclusive.
  uint32_t rows_end = (local_end + (pitch_tiles - 1)) / pitch_tiles;
  uint32_t row_first_start = local_start - rows_start * pitch_tiles;
  uint32_t row_last_end = pitch_tiles - (rows_end * pitch_tiles - local_end);
  uint32_t rows = rows_end - rows_start;
  if (rows == 1 || row_first_start) {
    Rectangle rectangle_first;
    rectangle_first.x_pixels = row_first_start * tile_width;
    rectangle_first.y_pixels = rows_start * tile_height;
    rectangle_first.width_pixels =
        ((rows == 1 ? row_last_end : pitch_tiles) - row_first_start) *
        tile_width;
    rectangle_first.height_pixels = tile_height;
    rectangle_count += AddRectangle(
        rectangle_first,
        rectangles_out ? rectangles_out + rectangle_count : nullptr, cutout);
    if (rows == 1) {
      return rectangle_count;
    }
  }
  uint32_t mid_rows_start = rows_start + 1;
  uint32_t mid_rows = rows - 2;
  if (!row_first_start) {
    --mid_rows_start;
    ++mid_rows;
  }
  if (row_last_end == pitch_tiles) {
    ++mid_rows;
  }
  if (mid_rows) {
    Rectangle rectangle_mid;
    rectangle_mid.x_pixels = 0;
    rectangle_mid.y_pixels = mid_rows_start * tile_height;
    rectangle_mid.width_pixels = pitch_tiles * tile_width;
    rectangle_mid.height_pixels = mid_rows * tile_height;
    rectangle_count += AddRectangle(
        rectangle_mid,
        rectangles_out ? rectangles_out + rectangle_count : nullptr, cutout);
  }
  if (row_last_end != pitch_tiles) {
    Rectangle rectangle_last;
    rectangle_last.x_pixels = 0;
    rectangle_last.y_pixels = (rows_end - 1) * tile_height;
    rectangle_last.width_pixels = row_last_end * tile_width;
    rectangle_last.height_pixels = tile_height;
    rectangle_count += AddRectangle(
        rectangle_last,
        rectangles_out ? rectangles_out + rectangle_count : nullptr, cutout);
  }
  assert_true(rectangle_count <= (cutout ? kMaxRectanglesWithCutout
                                         : kMaxRectanglesWithoutCutout));
  return rectangle_count;
}

uint32_t RenderTargetCache::Transfer::AddRectangle(const Rectangle& rectangle,
                                                   Rectangle* rectangles_out,
                                                   const Rectangle* cutout) {
  uint32_t rectangle_right = rectangle.x_pixels + rectangle.width_pixels;
  uint32_t rectangle_bottom = rectangle.y_pixels + rectangle.height_pixels;
  // If nothing to cut out (no region specified, or no intersection - if the
  // cutout region is in the middle on Y, but completely to the left / right on
  // X, don't split), add the whole rectangle.
  if (!cutout || !cutout->width_pixels || !cutout->height_pixels ||
      cutout->x_pixels >= rectangle_right ||
      cutout->x_pixels + cutout->width_pixels <= rectangle.x_pixels ||
      cutout->y_pixels >= rectangle_bottom ||
      cutout->y_pixels + cutout->height_pixels <= rectangle.y_pixels) {
    if (rectangles_out) {
      rectangles_out[0] = rectangle;
    }
    return 1;
  }
  uint32_t rectangle_count = 0;
  uint32_t cutout_right = cutout->x_pixels + cutout->width_pixels;
  uint32_t cutout_bottom = cutout->y_pixels + cutout->height_pixels;
  // Upper part after cutout.
  if (cutout->y_pixels > rectangle.y_pixels) {
    // The completely outside case has already been checked.
    assert_true(cutout->y_pixels < rectangle_bottom);
    if (rectangles_out) {
      Rectangle& rectangle_upper = rectangles_out[rectangle_count];
      rectangle_upper.x_pixels = rectangle.x_pixels;
      rectangle_upper.y_pixels = rectangle.y_pixels;
      rectangle_upper.width_pixels = rectangle.width_pixels;
      // cutout->y_pixels is already known to be < rectangle_bottom, no need for
      // min(cutout->y_pixels - rectangle.y_pixels, rectangle.height_pixels).
      rectangle_upper.height_pixels = cutout->y_pixels - rectangle.y_pixels;
    }
    ++rectangle_count;
  }
  // Middle part after cutout.
  uint32_t middle_top = std::max(cutout->y_pixels, rectangle.y_pixels);
  uint32_t middle_height =
      std::min(cutout_bottom, rectangle_bottom) - middle_top;
  // Middle left.
  if (cutout->x_pixels > rectangle.x_pixels) {
    assert_true(cutout->x_pixels < rectangle_right);
    if (rectangles_out) {
      Rectangle& rectangle_middle_left = rectangles_out[rectangle_count];
      rectangle_middle_left.x_pixels = rectangle.x_pixels;
      rectangle_middle_left.y_pixels = middle_top;
      rectangle_middle_left.width_pixels =
          cutout->x_pixels - rectangle.x_pixels;
      rectangle_middle_left.height_pixels = middle_height;
    }
    ++rectangle_count;
  }
  // Middle right.
  if (cutout_right < rectangle_right) {
    assert_true(cutout_right > rectangle.x_pixels);
    if (rectangles_out) {
      Rectangle& rectangle_middle_right = rectangles_out[rectangle_count];
      rectangle_middle_right.x_pixels = cutout_right;
      rectangle_middle_right.y_pixels = middle_top;
      rectangle_middle_right.width_pixels = rectangle_right - cutout_right;
      rectangle_middle_right.height_pixels = middle_height;
    }
    ++rectangle_count;
  }
  // Lower part after cutout.
  if (cutout_bottom < rectangle_bottom) {
    assert_true(cutout_bottom > rectangle.y_pixels);
    if (rectangles_out) {
      Rectangle& rectangle_upper = rectangles_out[rectangle_count];
      rectangle_upper.x_pixels = rectangle.x_pixels;
      rectangle_upper.y_pixels = cutout_bottom;
      rectangle_upper.width_pixels = rectangle.width_pixels;
      rectangle_upper.height_pixels = rectangle_bottom - cutout_bottom;
    }
    ++rectangle_count;
  }
  assert_true(rectangle_count <= kMaxCutoutBorderRectangles);
  return rectangle_count;
}

RenderTargetCache::~RenderTargetCache() { ShutdownCommon(); }

void RenderTargetCache::InitializeCommon() {
  assert_true(ownership_ranges_.empty());
  ++ownership_changes_;
  ownership_ranges_.emplace(
      std::piecewise_construct, std::forward_as_tuple(uint32_t(0)),
      std::forward_as_tuple(edram_tile_count_, RenderTargetKey(),
                            RenderTargetKey(), RenderTargetKey()));

  if (cvars::draw_resolution_scale_threshold) {
    if (GetPath() != Path::kHostRenderTargets) {
      XELOGW(
          "draw_resolution_scale_threshold is only supported by the host "
          "render target path - ignoring");
    } else if (!IsDrawResolutionScaled()) {
      XELOGW(
          "draw_resolution_scale_threshold has no effect without "
          "draw_resolution_scale_x/y above 1 - ignoring");
    }
  }
}

void RenderTargetCache::DestroyAllRenderTargets(bool shutting_down) {
  ++ownership_changes_;
  ownership_ranges_.clear();
  strip_merge_pending_.clear();
  if (!shutting_down) {
    ownership_ranges_.emplace(
        std::piecewise_construct, std::forward_as_tuple(uint32_t(0)),
        std::forward_as_tuple(edram_tile_count_, RenderTargetKey(),
                              RenderTargetKey(), RenderTargetKey()));
  }

  for (const auto& render_target_pair : render_targets_) {
    if (render_target_pair.second) {
      delete render_target_pair.second;
    }
  }
  render_targets_.clear();
}

void RenderTargetCache::ShutdownCommon() { DestroyAllRenderTargets(true); }

void RenderTargetCache::SetEdramTileCount(uint32_t edram_tile_count) {
  edram_tile_count_ = edram_tile_count;
  ResetAccumulatedRenderTargets();
  depth_clear_retarget_last_ = RenderTargetKey();
  depth_clear_retarget_stay_.clear();
  DropStripMergeCarries();
  DestroyAllRenderTargets(false);
  if (strip_merge_) {
    strip_merge_->set_edram_tile_count(edram_tile_count);
  }
}

void RenderTargetCache::ClearCache() {
  depth_clear_retarget_last_ = RenderTargetKey();
  depth_clear_retarget_stay_.clear();
  // Keep only render targets currently owning any EDRAM data.
  if (!render_targets_.empty()) {
    std::unordered_set<RenderTargetKey, RenderTargetKey::Hasher>
        used_render_targets;
    ForEachEdramOwner([&used_render_targets](RenderTargetKey owner) {
      used_render_targets.emplace(owner);
    });
    if (render_targets_.size() != used_render_targets.size()) {
      typename decltype(render_targets_)::iterator it_next;
      for (auto it = render_targets_.begin(); it != render_targets_.end();
           it = it_next) {
        it_next = std::next(it);
        if (!it->second) {
          render_targets_.erase(it);
          continue;
        }
        if (used_render_targets.find(it->second->key()) ==
            used_render_targets.end()) {
          delete it->second;
          render_targets_.erase(it);
        }
      }
    }
  }
}

void RenderTargetCache::BeginFrame() { ResetAccumulatedRenderTargets(); }

int32_t RenderTargetCache::GetWindowOffsetTiles(
    const RegisterFile& regs, reg::RB_DEPTHCONTROL normalized_depth_control,
    uint32_t normalized_color_mask, uint64_t frame) {
  bool kept_in_viewport;
  int32_t window_offset_tiles = draw_util::GetWindowOffsetTiles(
      regs, normalized_depth_control, normalized_color_mask,
      GetPath() == Path::kHostRenderTargets, edram_tile_count_,
      kept_in_viewport);
  if (!window_offset_tiles && !kept_in_viewport) {
    return 0;
  }

  window_offsets_kept_in_viewport_.erase(
      std::remove_if(window_offsets_kept_in_viewport_.begin(),
                     window_offsets_kept_in_viewport_.end(),
                     [frame](const WindowOffsetKeptInViewport& kept) {
                       return kept.frame + 1 < frame;
                     }),
      window_offsets_kept_in_viewport_.end());
  auto pa_sc_window_offset = regs.Get<reg::PA_SC_WINDOW_OFFSET>();
  auto rb_surface_info = regs.Get<reg::RB_SURFACE_INFO>();
  auto kept_it = std::find_if(
      window_offsets_kept_in_viewport_.begin(),
      window_offsets_kept_in_viewport_.end(),
      [&pa_sc_window_offset,
       &rb_surface_info](const WindowOffsetKeptInViewport& kept) {
        return kept.window_offset == pa_sc_window_offset.value &&
               kept.surface_pitch == rb_surface_info.surface_pitch &&
               kept.msaa_samples == rb_surface_info.msaa_samples;
      });

  if (kept_it != window_offsets_kept_in_viewport_.end()) {
    // Refresh on every draw of the tile, not just the ones kept in the
    // viewport, so a reason that comes and goes doesn't flip the tile between
    // the paths.
    kept_it->frame = frame;
    return 0;
  }

  if (kept_in_viewport) {
    window_offsets_kept_in_viewport_.push_back(
        {pa_sc_window_offset.value, rb_surface_info.surface_pitch,
         rb_surface_info.msaa_samples, frame});
    return 0;
  }

  return window_offset_tiles;
}

bool RenderTargetCache::IsScaleNativeForPitch(
    uint32_t pitch_tiles_at_32bpp, xenos::MsaaSamples msaa_samples) const {
  uint32_t threshold = cvars::draw_resolution_scale_threshold;
  if (!threshold || !IsDrawResolutionScaled() ||
      GetPath() != Path::kHostRenderTargets) {
    return false;
  }
  // Pitch is the only guest surface dimension that's reliably known since host
  // render target heights are overestimated to cover all EDRAM, and draw height
  // estimates would flip the same surface between classes and churn transfers.
  // Pitch and MSAA are also shared by every surface of a draw so depth and
  // color always land in the same class.
  uint32_t pitch_pixels_tile_aligned =
      RenderTargetKey::GetWidth(pitch_tiles_at_32bpp, msaa_samples);
  return pitch_pixels_tile_aligned != 0 &&
         pitch_pixels_tile_aligned <= threshold;
}

bool RenderTargetCache::IsDrawScaleNative() const {
  auto rb_surface_info = register_file().Get<reg::RB_SURFACE_INFO>();
  // Same pitch normalization as in Update.
  uint32_t msaa_samples_x_log2 =
      uint32_t(rb_surface_info.msaa_samples >= xenos::MsaaSamples::k4X);
  uint32_t pitch_tiles_at_32bpp =
      ((rb_surface_info.surface_pitch << msaa_samples_x_log2) +
       (xenos::kEdramTileWidthSamples - 1)) /
      xenos::kEdramTileWidthSamples;
  return IsScaleNativeForPitch(pitch_tiles_at_32bpp,
                               rb_surface_info.msaa_samples);
}

// Whether blending reads the render target's current contents. A channel the
// draw doesn't write can't store a blend result, so its factor says nothing.
// The operation doesn't matter, the Xenos applies the factors to MIN and MAX
// too unlike hosts.
static bool DoesBlendReadDestination(reg::RB_BLENDCONTROL blend_control,
                                     uint32_t write_mask) {
  return ((write_mask & 0b0111) &&
          blend_control.color_destblend != xenos::BlendFactor::kZero) ||
         ((write_mask & 0b1000) &&
          blend_control.alpha_destblend != xenos::BlendFactor::kZero);
}

bool RenderTargetCache::Update(bool is_rasterization_done,
                               reg::RB_DEPTHCONTROL normalized_depth_control,
                               uint32_t normalized_color_mask,
                               const Shader& vertex_shader,
                               int32_t window_offset_tiles) {
  const RegisterFile& regs = register_file();
  bool interlock_barrier_only = GetPath() == Path::kPixelShaderInterlock;
  const bool depth_clear_retarget_candidate = depth_clear_retarget_candidate_;
  depth_clear_retarget_candidate_ = false;
  last_update_depth_clear_owner_ = nullptr;
  const RenderTargetKey depth_clear_retarget_draw_target_before =
      last_update_draw_target_;
  last_update_draw_target_ = RenderTargetKey();
  last_update_height_used_ = UINT32_MAX;

  auto rb_surface_info = regs.Get<reg::RB_SURFACE_INFO>();
  xenos::MsaaSamples msaa_samples = rb_surface_info.msaa_samples;
  assert_true(msaa_samples <= xenos::MsaaSamples::k4X);
  if (msaa_samples > xenos::MsaaSamples::k4X) {
    // Safety check because a lot of code assumes up to 4x.
    assert_always();
    XELOGE("{}x MSAA requested by the guest, Xenos only supports up to 4x",
           uint32_t(1) << uint32_t(msaa_samples));
    return false;
  }
  uint32_t msaa_samples_x_log2 =
      uint32_t(msaa_samples >= xenos::MsaaSamples::k4X);
  uint32_t pitch_pixels = rb_surface_info.surface_pitch;
  // surface_pitch 0 should be handled in disabling rasterization (hopefully
  // it's safe to assume that).
  assert_true(pitch_pixels || !is_rasterization_done);
  if (!pitch_pixels) {
    is_rasterization_done = false;
  } else if (pitch_pixels > xenos::kTexture2DCubeMaxWidthHeight) {
    XELOGE(
        "Surface pitch {} larger than the maximum texture width {} specified "
        "by the guest",
        pitch_pixels, xenos::kTexture2DCubeMaxWidthHeight);
    return false;
  }
  uint32_t pitch_tiles_at_32bpp = ((pitch_pixels << msaa_samples_x_log2) +
                                   (xenos::kEdramTileWidthSamples - 1)) /
                                  xenos::kEdramTileWidthSamples;
  // Scale class of all the surfaces of this draw.
  bool scale_native = IsScaleNativeForPitch(pitch_tiles_at_32bpp, msaa_samples);
  if (!interlock_barrier_only) {
    uint32_t pitch_pixels_tile_aligned_scaled =
        pitch_tiles_at_32bpp *
        (xenos::kEdramTileWidthSamples >> msaa_samples_x_log2) *
        (scale_native ? 1 : draw_resolution_scale_x());
    uint32_t max_render_target_width = GetMaxRenderTargetWidth();
    if (pitch_pixels_tile_aligned_scaled > max_render_target_width) {
      // TODO(Triang3l): If really needed for some game on some device, clamp
      // the pitch and generate multiple ranges (each for every row of tiles)
      // with gaps for padding. Very few PowerVR GPUs have 4096, not 8192, as
      // the limit, though with 8192 (on Mali) the actual limit for Xenia is
      // 8160 because tile padding is stored - but 8192 should be extremely rare
      // anyway.
      XELOGE(
          "Surface pitch aligned to EDRAM tiles and resolution-scaled {} "
          "larger than the maximum host render target width {}",
          pitch_pixels_tile_aligned_scaled, max_render_target_width);
      return false;
    }
  }

  // Get used render targets.
  // [0] is depth / stencil where relevant, [1...4] is color.
  // Depth / stencil testing / writing is before color in the pipeline.
  uint32_t depth_and_color_rts_used_bits = 0;
  // depth_and_color_rts_used_bits -> EDRAM base.
  uint32_t edram_bases[1 + xenos::kMaxColorRenderTargets];
  // Guest bases for the aliasing tests, the window offset in the bases moves
  // 64bpp ones twice as far and can bring render targets that don't overlap to
  // one base.
  uint32_t guest_bases[1 + xenos::kMaxColorRenderTargets];
  uint32_t resource_formats[1 + xenos::kMaxColorRenderTargets];
  uint32_t rts_are_64bpp = 0;
  // One bit per color render target, unshifted unlike the used bits.
  uint32_t color_rts_blend_reading_dest = 0;
  // Color targets that leave the depth bits untouched.
  bool rts_keep_depth_bits[1 + xenos::kMaxColorRenderTargets] = {};
  if (is_rasterization_done) {
    if (normalized_depth_control.z_enable ||
        normalized_depth_control.stencil_enable) {
      depth_and_color_rts_used_bits |= 1;
      auto rb_depth_info = regs.Get<reg::RB_DEPTH_INFO>();
      guest_bases[0] = WrapEdramBase(rb_depth_info.depth_base);
      edram_bases[0] = draw_util::AddWindowOffsetToEdramBase(
          guest_bases[0], window_offset_tiles, false, edram_tile_count_);
      // With pixel shader interlock, always the same addressing disregarding
      // the format.
      resource_formats[0] =
          interlock_barrier_only ? 0 : uint32_t(rb_depth_info.depth_format);
    }
    for (uint32_t i = 0; i < xenos::kMaxColorRenderTargets; ++i) {
      if (!(normalized_color_mask & (uint32_t(0b1111) << (4 * i)))) {
        continue;
      }
      auto color_info = regs.Get<reg::RB_COLOR_INFO>(
          reg::RB_COLOR_INFO::rt_register_indices[i]);
      uint32_t rt_bit_index = 1 + i;
      depth_and_color_rts_used_bits |= uint32_t(1) << rt_bit_index;
      if (DoesBlendReadDestination(
              regs.Get<reg::RB_BLENDCONTROL>(
                  reg::RB_BLENDCONTROL::rt_register_indices[i]),
              (normalized_color_mask >> (4 * i)) & 0b1111)) {
        color_rts_blend_reading_dest |= uint32_t(1) << i;
      }
      xenos::ColorRenderTargetFormat color_format = color_info.color_format;
      bool is_64bpp = xenos::IsColorRenderTargetFormat64bpp(color_format);
      guest_bases[rt_bit_index] = WrapEdramBase(color_info.color_base);
      edram_bases[rt_bit_index] = draw_util::AddWindowOffsetToEdramBase(
          guest_bases[rt_bit_index], window_offset_tiles, is_64bpp,
          edram_tile_count_);
      if (is_64bpp) {
        rts_are_64bpp |= uint32_t(1) << rt_bit_index;
      }
      xenos::ColorRenderTargetFormat color_resource_format;
      if (interlock_barrier_only) {
        // Only changes in mapping between coordinates and addresses are
        // interesting (along with access overlap between draw calls), thus only
        // pixel size is relevant.
        color_resource_format =
            is_64bpp ? xenos::ColorRenderTargetFormat::k_16_16_16_16
                     : xenos::ColorRenderTargetFormat::k_8_8_8_8;
      } else {
        color_resource_format =
            GetColorResourceFormat(xenos::GetStorageColorFormat(color_format));
      }
      resource_formats[rt_bit_index] = uint32_t(color_resource_format);
      if (!interlock_barrier_only && !is_64bpp) {
        float unused_clamp[4];
        uint32_t keep_mask_low, keep_mask_high;
        GetPSIColorFormatInfo(color_format,
                              (normalized_color_mask >> (i * 4)) & 0b1111,
                              unused_clamp[0], unused_clamp[1], unused_clamp[2],
                              unused_clamp[3], keep_mask_low, keep_mask_high);
        rts_keep_depth_bits[rt_bit_index] = !(~keep_mask_low & 0xFFFFFF00u);
      }
    }
  }

  uint32_t rts_remaining;
  uint32_t rt_index;

  // A shared EDRAM base address doesn't necessarily mean the targets conflict
  // with each other. 4D530A26 writes post-process data into the stencil byte
  // of a 8_8_8_8 color target while simultaneously reading depth. Other MRT
  // setups probably use similar aliasing tricks.
  //
  // To handle this, color target is given ownership of the range, but the
  // current depth target is kept bound as read-only as long as the write ranges
  // don't overlap.
  bool keep_aliased_depth = false;
  if (!interlock_barrier_only && cvars::aliased_depth_read_only &&
      (depth_and_color_rts_used_bits & 1) &&
      normalized_depth_control.z_enable &&
      !normalized_depth_control.z_write_enable &&
      !normalized_depth_control.stencil_enable) {
    uint32_t depth_base = guest_bases[0];
    for (uint32_t i = 1; i < 1 + xenos::kMaxColorRenderTargets; ++i) {
      if (!(depth_and_color_rts_used_bits & (uint32_t(1) << i)) ||
          guest_bases[i] != depth_base) {
        continue;
      }
      if (!rts_keep_depth_bits[i]) {
        keep_aliased_depth = false;
        break;
      }
      keep_aliased_depth = true;
    }
  }

  // The color owner can't preserve depth if this draw also writes it.
  if (!interlock_barrier_only && (depth_and_color_rts_used_bits & 1) &&
      normalized_depth_control.z_write_enable) {
    uint32_t depth_base = guest_bases[0];
    for (uint32_t i = 1; i < 1 + xenos::kMaxColorRenderTargets; ++i) {
      if ((depth_and_color_rts_used_bits & (uint32_t(1) << i)) &&
          guest_bases[i] == depth_base) {
        rts_keep_depth_bits[i] = false;
      }
    }
  }

  // Eliminate other bound render targets if their EDRAM base conflicts with
  // another render target - it's an error in most host implementations to bind
  // the same render target into multiple slots, also the behavior would be
  // unpredictable if that happens.
  // Depth is considered the least important as it's earlier in the pipeline
  // (issues caused by color and depth render target collisions haven't been
  // found yet), but render targets with smaller index are considered more
  // important - specifically, because of the usage in the lighting pass of
  // 4D5307E6, which can be checked in the vertical look calibration sequence in
  // the beginning of the game: if render target 0 is removed in favor of 1, the
  // characters and the world will be too dark, like fully in shadow -
  // especially prominent on the helmet. This happens because the shader picks
  // between two render targets to write dynamically (though with a static, bool
  // constant condition), but all other state is set up in a way that implies
  // the same render target being bound twice. On Direct3D 9, if you don't write
  // to a color pixel shader output on the control flow that was taken, the
  // render target will not be written to. However, this has been relaxed in
  // Direct3D 10, where if the shader declares an output, it's assumed to be
  // always written (or with an undefined value otherwise).
  rts_remaining = depth_and_color_rts_used_bits & ~(uint32_t(1));
  while (xe::bit_scan_forward(rts_remaining, &rt_index)) {
    rts_remaining &= ~(uint32_t(1) << rt_index);
    uint32_t guest_base = guest_bases[rt_index];
    uint32_t rts_other_remaining =
        depth_and_color_rts_used_bits &
        (~((uint32_t(1) << (rt_index + 1)) - 1) | uint32_t(1));
    uint32_t rt_other_index;
    while (xe::bit_scan_forward(rts_other_remaining, &rt_other_index)) {
      rts_other_remaining &= ~(uint32_t(1) << rt_other_index);
      if (guest_bases[rt_other_index] == guest_base) {
        if (rt_other_index == 0 && keep_aliased_depth) {
          continue;
        }
        depth_and_color_rts_used_bits &= ~(uint32_t(1) << rt_other_index);
      }
    }
  }

  // Clear ownership transfers before adding any.
  if (!interlock_barrier_only) {
    for (size_t i = 0; i < xe::countof(last_update_transfers_); ++i) {
      last_update_transfers_[i].clear();
    }
  }

  if (!depth_and_color_rts_used_bits) {
    // Nothing to bind, don't waste time on things like memexport-only draws -
    // just check if old bindings can still be used.
    std::memset(last_update_used_render_targets_, 0,
                sizeof(last_update_used_render_targets_));
    std::memset(last_update_blend_reading_color_rts_, 0,
                sizeof(last_update_blend_reading_color_rts_));
    if (are_accumulated_render_targets_valid_) {
      for (size_t i = 0;
           i < xe::countof(last_update_accumulated_render_targets_); ++i) {
        const RenderTarget* render_target =
            last_update_accumulated_render_targets_[i];
        if (!render_target) {
          continue;
        }
        RenderTargetKey rt_key = render_target->key();
        if (rt_key.pitch_tiles_at_32bpp != pitch_tiles_at_32bpp ||
            rt_key.msaa_samples != msaa_samples) {
          are_accumulated_render_targets_valid_ = false;
          break;
        }
      }
    }
    if (!are_accumulated_render_targets_valid_) {
      std::memset(last_update_accumulated_render_targets_, 0,
                  sizeof(last_update_accumulated_render_targets_));
    }
    return true;
  }

  // The rows strip merge (strip_merge.h) learns from are those of the strip's
  // band, the ones the draw has with the window offset in the viewport. Before
  // the draw's own estimate, the estimator keeps the last one's vertices.
  uint32_t strip_height_used = 0;
  if (strip_merge_ && !interlock_barrier_only && window_offset_tiles &&
      strip_merge_->learning()) {
    strip_height_used = std::min(
        draw_extent_estimator_.EstimateMaxY(true, vertex_shader, false),
        GetRenderTargetHeight(pitch_tiles_at_32bpp, msaa_samples));
  }

  // Estimate height used by render targets (for color for writes, for depth /
  // stencil for both reads and writes) from various sources.
  uint32_t height_used = draw_extent_estimator_.EstimateMaxY(
      interlock_barrier_only
          ? cvars::execute_unclipped_draw_vs_on_cpu_for_psi_render_backend
          : true,
      vertex_shader, window_offset_tiles != 0);
  if (!(interlock_barrier_only && window_offset_tiles)) {
    // Don't clamp an interlock range with the window offset in the bases to
    // the period, it runs on into the next one and the shader wraps the
    // addresses, the third tile of 1280x720 4x ends 832 tiles into it. Host
    // render targets keep the offset in the viewport past the period.
    height_used = std::min(
        height_used, GetRenderTargetHeight(pitch_tiles_at_32bpp, msaa_samples));
  }
  if (!window_offset_tiles) {
    strip_height_used = height_used;
  }

  // Strip merge (strip_merge.h): render targets at the strip surface own the
  // first strip's rows, holding each strip in a band of their own.
  bool strip_merged = false, strip_banded = false;
  if (strip_merge_ && !interlock_barrier_only &&
      (strip_merge_active_ || strip_merge_->learning()) &&
      strip_merge_->IsBanded(pitch_tiles_at_32bpp, msaa_samples)) {
    uint32_t band_rows = strip_merge_->layout().band_rows;
    if (strip_merge_active_) {
      strip_banded = true;
      assert_zero(window_offset_tiles);
      // Also for a render target that can't be strip-merged, so the frame
      // rows it gets drawn don't take the EDRAM of other surfaces.
      height_used = std::min(height_used, band_rows);
      if (rts_are_64bpp & depth_and_color_rts_used_bits) {
        strip_merge_->Fail("a 64bpp render target at the strip surface");
      } else {
        strip_merged = true;
        uint32_t rts_remaining_fit = depth_and_color_rts_used_bits;
        uint32_t rt_index_fit;
        while (xe::bit_scan_forward(rts_remaining_fit, &rt_index_fit)) {
          rts_remaining_fit &= ~(uint32_t(1) << rt_index_fit);
          strip_merged &=
              strip_merge_->CheckBandFitsEdram(guest_bases[rt_index_fit]);
        }
      }
    } else if (strip_height_used > band_rows) {
      strip_merge_->Fail("a draw reaching past the strip's rows");
    }
  }
  // The strip surface's render targets hold the other strips' rows in bands
  // below the rows the draw has, but one off it only the first strip draws, in
  // the rows it has.
  if (!strip_banded && draw_extent_estimator_.is_last_max_y_certain()) {
    last_update_height_used_ = height_used;
  }
  if (strip_merge_ && !interlock_barrier_only &&
      strip_merge_->checking_draw_tiles()) {
    // The tiles each render target claims for the draw's rows (the strip
    // surface's rows past the frame are the last strip's to leave alone).
    bool banded = strip_merge_->IsBanded(pitch_tiles_at_32bpp, msaa_samples);
    uint32_t tile_rows = (strip_height_used +
                          (xenos::kEdramTileHeightSamples >>
                           uint32_t(msaa_samples >= xenos::MsaaSamples::k2X)) -
                          1) /
                         (xenos::kEdramTileHeightSamples >>
                          uint32_t(msaa_samples >= xenos::MsaaSamples::k2X));
    uint32_t rts_remaining_tiles = depth_and_color_rts_used_bits;
    uint32_t rt_index_tiles;
    while (xe::bit_scan_forward(rts_remaining_tiles, &rt_index_tiles)) {
      rts_remaining_tiles &= ~(uint32_t(1) << rt_index_tiles);
      uint32_t rt_pitch_tiles = pitch_tiles_at_32bpp << uint32_t(
                                    (rts_are_64bpp >> rt_index_tiles) & 1);
      strip_merge_->NoteDrawTiles(guest_bases[rt_index_tiles],
                                  tile_rows * rt_pitch_tiles, banded);
    }
  }

  RenderTargetKey rt_keys[1 + xenos::kMaxColorRenderTargets] = {};
  RenderTarget* rts[1 + xenos::kMaxColorRenderTargets] = {};

  // Read-only aliased depth doesn't participate in the ownership layout.
  uint32_t ownership_rts_used_bits = depth_and_color_rts_used_bits;
  if (keep_aliased_depth) {
    ownership_rts_used_bits &= ~uint32_t(1);
    RenderTargetKey& depth_key = rt_keys[0];
    depth_key.base_tiles = edram_bases[0];
    depth_key.pitch_tiles_at_32bpp = pitch_tiles_at_32bpp;
    depth_key.msaa_samples = msaa_samples;
    depth_key.is_depth = 1;
    depth_key.resource_format = resource_formats[0];
    depth_key.scale_native = uint32_t(scale_native);
    depth_key.strip_merged = uint32_t(strip_merged);
    if (strip_merged) {
      depth_key = GetStripMergeSessionKey(depth_key);
    }
  }

  // Sorted by EDRAM base and then by index in the pipeline - for simplicity,
  // treat render targets placed closer to the end of the EDRAM as truncating
  // the previous one (and in case multiple render targets are placed at the
  // same EDRAM base, though normally this shouldn't happen, treat the color
  // ones as more important than the depth one, which may be not needed and just
  // a leftover if the draw, for instance, has depth / stencil happening to be
  // always passing and never writing with the current state, and also because
  // depth testing has to happen before the color is written). Overall it's
  // normal for estimated EDRAM ranges of render targets to intersect if drawing
  // without a viewport (as there's nothing to clamp the estimated height) and
  // multiple render targets are bound.
  std::pair<uint32_t, uint32_t>
      edram_bases_sorted[1 + xenos::kMaxColorRenderTargets];
  uint32_t edram_bases_sorted_count = 0;
  rts_remaining = ownership_rts_used_bits;
  while (xe::bit_scan_forward(rts_remaining, &rt_index)) {
    rts_remaining &= ~(uint32_t(1) << rt_index);
    edram_bases_sorted[edram_bases_sorted_count++] =
        std::make_pair(edram_bases[rt_index], rt_index);
  }
  std::sort(edram_bases_sorted, edram_bases_sorted + edram_bases_sorted_count);
  // "As if it was 64bpp" (contribution of 32bpp render targets multiplied by 2,
  // and clamping for 32bpp render targets divides this by 2) because 32bpp
  // render targets can be combined with twice as long 64bpp render targets. An
  // example is the 4541099D menu background (1-sample 1152x720, or 1200x720
  // after rounding to tiles, with a 32bpp depth buffer at 0 requiring 675
  // tiles, and a 64bpp color buffer at 675 requiring 1350 tiles, but the
  // smallest distance between two render target bases is 675 tiles).
  uint32_t rt_max_distance_tiles_at_64bpp = edram_tile_count_ * 2;
  if (!window_offset_tiles && cvars::mrt_edram_used_range_clamp_to_min &&
      edram_bases_sorted_count >= 2) {
    for (uint32_t i = 1; i < edram_bases_sorted_count; ++i) {
      const std::pair<uint32_t, uint32_t>& rt_base_prev =
          edram_bases_sorted[i - 1];
      rt_max_distance_tiles_at_64bpp =
          std::min(rt_max_distance_tiles_at_64bpp,
                   (edram_bases_sorted[i].first - rt_base_prev.first)
                       << (((rts_are_64bpp >> rt_base_prev.second) & 1) ^ 1));
    }
    // Clamp to the distance from the last render target to the first with
    // EDRAM addressing wrapping.
    const std::pair<uint32_t, uint32_t>& rt_base_last =
        edram_bases_sorted[edram_bases_sorted_count - 1];
    rt_max_distance_tiles_at_64bpp = std::min(
        rt_max_distance_tiles_at_64bpp,
        (edram_tile_count_ + edram_bases_sorted[0].first - rt_base_last.first)
            << (((rts_are_64bpp >> rt_base_last.second) & 1) ^ 1));
  }

  // Make sure all the needed render targets are created, and gather lengths of
  // ranges used by each render target.
  uint32_t rt_lengths_tiles[1 + xenos::kMaxColorRenderTargets];
  uint32_t rt_starts_tiles[1 + xenos::kMaxColorRenderTargets];
  uint32_t length_used_tiles_at_32bpp =
      ((height_used << uint32_t(msaa_samples >= xenos::MsaaSamples::k2X)) +
       (xenos::kEdramTileHeightSamples - 1)) /
      xenos::kEdramTileHeightSamples * pitch_tiles_at_32bpp;
  // Start the ranges at the scissor with the window offset in the bases,
  // without clamping between the bases. The draw touches nothing between a
  // base and the scissor top, and a range starting past the base distance
  // would be cut to nothing. An x offset shifts the whole range by its tiles,
  // the scissor's left tile is past the pitch in the next row and the last
  // row runs that far past it.
  uint32_t start_used_tiles_at_32bpp = 0;
  if (window_offset_tiles) {
    draw_util::Scissor scissor;
    draw_util::GetScissor(regs, scissor, true, true);
    uint32_t msaa_samples_x_log2 =
        uint32_t(msaa_samples >= xenos::MsaaSamples::k4X);
    start_used_tiles_at_32bpp =
        (scissor.offset[1] << uint32_t(msaa_samples >=
                                       xenos::MsaaSamples::k2X)) /
            xenos::kEdramTileHeightSamples * pitch_tiles_at_32bpp +
        (scissor.offset[0] << msaa_samples_x_log2) /
            xenos::kEdramTileWidthSamples;
    uint32_t right_tiles_at_32bpp =
        (((scissor.offset[0] + scissor.extent[0]) << msaa_samples_x_log2) +
         (xenos::kEdramTileWidthSamples - 1)) /
        xenos::kEdramTileWidthSamples;
    if (right_tiles_at_32bpp > pitch_tiles_at_32bpp) {
      length_used_tiles_at_32bpp += right_tiles_at_32bpp - pitch_tiles_at_32bpp;
    }
  }
  // A depth clear through a 4x view of tiles a 1x or 2x depth render target
  // owns goes to the owner, before anything of this update exists: no render
  // target is created, no ownership changes, and the last update's transfers
  // and render targets stay as the draw before left them.
  if (!depth_clear_retarget_last_.IsEmpty() &&
      (depth_and_color_rts_used_bits & 1) && !interlock_barrier_only) {
    // The first draw with depth after a retargeted clear: if it is on the 4x
    // view, that view takes the tiles anyway and the retarget saved nothing,
    // so clears through it are drawn as usual from now on. Either way is
    // exact; this only picks the one with less work.
    RenderTargetKey depth_key;
    depth_key.base_tiles = edram_bases[0];
    depth_key.pitch_tiles_at_32bpp = pitch_tiles_at_32bpp;
    depth_key.msaa_samples = msaa_samples;
    depth_key.is_depth = 1;
    depth_key.resource_format = resource_formats[0];
    depth_key.scale_native = uint32_t(scale_native);
    if (depth_key == depth_clear_retarget_last_ &&
        std::find(depth_clear_retarget_stay_.cbegin(),
                  depth_clear_retarget_stay_.cend(),
                  depth_key) == depth_clear_retarget_stay_.cend()) {
      depth_clear_retarget_stay_.push_back(depth_key);
    }
    depth_clear_retarget_last_ = RenderTargetKey();
  }
  if (cvars::depth_clear_retarget_4x && depth_clear_retarget_candidate &&
      !interlock_barrier_only && !window_offset_tiles &&
      depth_and_color_rts_used_bits == 1 && !keep_aliased_depth &&
      !strip_merged && msaa_samples == xenos::MsaaSamples::k4X) {
    RenderTargetKey draw_key;
    draw_key.base_tiles = edram_bases[0];
    draw_key.pitch_tiles_at_32bpp = pitch_tiles_at_32bpp;
    draw_key.msaa_samples = msaa_samples;
    draw_key.is_depth = 1;
    draw_key.resource_format = resource_formats[0];
    draw_key.scale_native = uint32_t(scale_native);
    // The estimate leaves out draws in a window smaller than Direct3D 9's open
    // one, and merging strips has to know what a clear of theirs covers.
    if (strip_merge_active_ && !strip_merge_carries_.empty() &&
        !draw_extent_estimator_.last_vertex_positions().valid &&
        strip_merge_->current_packet_own() &&
        regs.Get<reg::VGT_DRAW_INITIATOR>().num_indices == 3) {
      draw_extent_estimator_.EstimateVertexMaxY(vertex_shader, false);
    }
    DepthClearRetarget retarget;
    const bool retargeted =
        std::find(depth_clear_retarget_stay_.cbegin(),
                  depth_clear_retarget_stay_.cend(),
                  draw_key) == depth_clear_retarget_stay_.cend() &&
        GetDepthClearRetarget(normalized_depth_control, draw_key,
                              length_used_tiles_at_32bpp, height_used,
                              retarget) &&
        PerformDepthClearRetarget(retarget);
    if (retargeted) {
      last_update_draw_target_ = depth_clear_retarget_draw_target_before;
      last_update_depth_clear_owner_ = retarget.owner;
      depth_clear_retarget_last_ = draw_key;
      return true;
    }
  }
  for (uint32_t i = 0; i < edram_bases_sorted_count; ++i) {
    const std::pair<uint32_t, uint32_t>& rt_base_index = edram_bases_sorted[i];
    uint32_t rt_base = rt_base_index.first;
    uint32_t rt_bit_index = rt_base_index.second;
    RenderTargetKey& rt_key = rt_keys[rt_bit_index];
    rt_key.base_tiles = rt_base;
    rt_key.pitch_tiles_at_32bpp = pitch_tiles_at_32bpp;
    rt_key.msaa_samples = msaa_samples;
    rt_key.is_depth = rt_bit_index == 0;
    rt_key.resource_format = resource_formats[rt_bit_index];
    rt_key.scale_native = uint32_t(scale_native);
    rt_key.strip_merged = uint32_t(strip_merged);
    if (strip_merged) {
      rt_key = GetStripMergeSessionKey(rt_key);
    }
    uint32_t rt_is_64bpp = (rts_are_64bpp >> rt_bit_index) & 1;
    uint32_t range_start_tiles = 0;
    uint32_t range_end_tiles = 0;
    if (window_offset_tiles) {
      range_start_tiles = start_used_tiles_at_32bpp << rt_is_64bpp;
      range_end_tiles = length_used_tiles_at_32bpp << rt_is_64bpp;
      if (!interlock_barrier_only) {
        // Take the render target of the period the scissor top is in and end
        // the range with it, 64bpp color rows span two.
        rt_key.next_period =
            std::min(range_start_tiles / edram_tile_count_, uint32_t(1));
        range_end_tiles =
            std::min(range_end_tiles,
                     (uint32_t(rt_key.next_period) + 1) * edram_tile_count_);
      }
    }
    if (!interlock_barrier_only) {
      RenderTarget* render_target = GetOrCreateRenderTarget(rt_key);
      if (!render_target) {
        return false;
      }
      rts[rt_bit_index] = render_target;
    }
    if (window_offset_tiles) {
      // Wrap the start into the period and take at most one period from it.
      // ChangeOwnership wraps a range crossing the end of EDRAM, like the last
      // render target wrapping to the first base below.
      rt_starts_tiles[i] = range_start_tiles & (edram_tile_count_ - 1);
      rt_lengths_tiles[i] = std::min(range_end_tiles > range_start_tiles
                                         ? range_end_tiles - range_start_tiles
                                         : uint32_t(0),
                                     edram_tile_count_);
    } else {
      rt_starts_tiles[i] = 0;
      // The last render target can occupy the EDRAM until the base of the
      // first render target (itself in case of 1 render target) with EDRAM
      // addressing wrapping.
      rt_lengths_tiles[i] = std::min(
          std::min(length_used_tiles_at_32bpp << rt_is_64bpp,
                   rt_max_distance_tiles_at_64bpp >> (rt_is_64bpp ^ 1)),
          ((i + 1 < edram_bases_sorted_count)
               ? edram_bases_sorted[i + 1].first
               : (edram_tile_count_ + edram_bases_sorted[0].first)) -
              rt_base);
    }
  }

  if (keep_aliased_depth) {
    // The host depth must be current for the color owner's whole range.
    uint32_t alias_start_tiles = 0;
    uint32_t alias_length_tiles = 0;
    for (uint32_t i = 0; i < edram_bases_sorted_count; ++i) {
      if (edram_bases_sorted[i].first == edram_bases[0]) {
        alias_start_tiles = rt_starts_tiles[i];
        alias_length_tiles = rt_lengths_tiles[i];
        break;
      }
    }
    if (IsHostDepthCurrent(rt_keys[0], alias_start_tiles, alias_length_tiles)) {
      rts[0] = GetOrCreateRenderTarget(rt_keys[0]);
      if (!rts[0]) {
        return false;
      }
    } else {
      keep_aliased_depth = false;
      depth_and_color_rts_used_bits &= ~uint32_t(1);
      // Don't leave stale accumulated depth bound.
      are_accumulated_render_targets_valid_ = false;
    }
  }

  if (interlock_barrier_only) {
    // Because a full pixel shader interlock barrier may clear the ownership map
    // (since it flushes all previous writes, and there's no need for another
    // barrier if an overlap is encountered later between pre-barrier and
    // post-barrier usages), check if any overlap requiring a barrier happens,
    // and then insert the barrier if needed.
    // Take a barrier when the offset in the bases differs from the last
    // draw's. Two pixels can reach one word under one key then, an x offset
    // past the pitch or y offsets a period apart, and the interlock only
    // orders a pixel against itself.
    uint32_t interlock_window_offset =
        window_offset_tiles ? regs.Get<reg::PA_SC_WINDOW_OFFSET>().value : 0;
    bool interlock_barrier_needed =
        interlock_last_window_offset_ != UINT32_MAX &&
        interlock_window_offset != interlock_last_window_offset_;
    if (!interlock_barrier_needed) {
      for (uint32_t i = 0; i < edram_bases_sorted_count; ++i) {
        const std::pair<uint32_t, uint32_t>& rt_base_index =
            edram_bases_sorted[i];
        if (WouldOwnershipChangeRequireTransfers(rt_keys[rt_base_index.second],
                                                 rt_starts_tiles[i],
                                                 rt_lengths_tiles[i])) {
          interlock_barrier_needed = true;
          break;
        }
      }
    }
    if (interlock_barrier_needed) {
      RequestPixelShaderInterlockBarrier();
    }
    interlock_last_window_offset_ = interlock_window_offset;
  }

  // From now on ownership transfers should succeed for simplicity and
  // consistency, even if they fail in the implementation (just ignore that and
  // draw with whatever contents currently are in the render target in this
  // case).

  uint32_t draw_target_index;
  if (xe::bit_scan_forward(depth_and_color_rts_used_bits & ~uint32_t(1),
                           &draw_target_index) ||
      xe::bit_scan_forward(depth_and_color_rts_used_bits, &draw_target_index)) {
    last_update_draw_target_ = rt_keys[draw_target_index];
  }

  // Slots dropped by the EDRAM base conflict elimination aren't drawn to.
  uint32_t color_rts_blend_reading_dest_used =
      color_rts_blend_reading_dest & (depth_and_color_rts_used_bits >> 1);
  for (uint32_t i = 0; i < xenos::kMaxColorRenderTargets; ++i) {
    last_update_blend_reading_color_rts_[i] =
        (color_rts_blend_reading_dest_used & (uint32_t(1) << i))
            ? rt_keys[1 + i]
            : RenderTargetKey();
  }

  // TODO(xenios-jp): claim only the tiles the draw's box or scissor touches.
  for (uint32_t i = 0; i < edram_bases_sorted_count; ++i) {
    const std::pair<uint32_t, uint32_t>& rt_base_index = edram_bases_sorted[i];
    uint32_t rt_bit_index = rt_base_index.second;
    RenderTargetKey rt_key = rt_keys[rt_bit_index];
    bool keep_depth_bits = rts_keep_depth_bits[rt_bit_index];
    OwnershipClaim& claim = last_update_claims_[rt_bit_index];
    // A claim also uses up the carries of the merged strips, so with any left
    // it's made even if the tiles are owned already.
    if (claim.ownership_changes == ownership_changes_ &&
        !(strip_merge_active_ && !strip_merge_carries_.empty()) &&
        claim.render_target == rt_key &&
        claim.start_tiles == rt_starts_tiles[i] &&
        claim.length_tiles == rt_lengths_tiles[i] &&
        claim.keep_depth_bits == keep_depth_bits) {
      continue;
    }
    ChangeOwnership(rt_key, rt_starts_tiles[i], rt_lengths_tiles[i],
                    interlock_barrier_only
                        ? nullptr
                        : &last_update_transfers_[rt_bit_index],
                    nullptr, keep_depth_bits);
    claim.render_target = rt_key;
    claim.start_tiles = rt_starts_tiles[i];
    claim.length_tiles = rt_lengths_tiles[i];
    claim.keep_depth_bits = keep_depth_bits;
    claim.ownership_changes = ownership_changes_;
  }

  if (interlock_barrier_only) {
    // No copying transfers or render target bindings - only needed the barrier.
    return true;
  }

  // If everything succeeded, update the used render targets.
  for (uint32_t i = 0; i < 1 + xenos::kMaxColorRenderTargets; ++i) {
    last_update_used_render_targets_[i] =
        (depth_and_color_rts_used_bits & (uint32_t(1) << i)) ? rts[i] : nullptr;
  }
  if (are_accumulated_render_targets_valid_) {
    // Check if the only re-enabling a previously bound render target.
    for (uint32_t i = 0; i < 1 + xenos::kMaxColorRenderTargets; ++i) {
      RenderTarget* current_rt =
          (depth_and_color_rts_used_bits & (uint32_t(1) << i)) ? rts[i]
                                                               : nullptr;
      const RenderTarget* accumulated_rt =
          last_update_accumulated_render_targets_[i];
      if (!accumulated_rt) {
        if (current_rt) {
          // Binding a totally new render target - won't keep the existing
          // render pass anyway, no much need to try to re-enable previously
          // disabled render targets in other slots as well, even though that
          // would be valid.
          // TODO(xenios-jp): bind the render targets a pass grew into from
          // its start the next frame, once each draw's
          // pipeline variant with them attached compiles with its own.
          are_accumulated_render_targets_valid_ = false;
          break;
        }
        // Append the new render target.
        last_update_accumulated_render_targets_[i] = current_rt;
        continue;
      }
      if (current_rt) {
        if (current_rt != accumulated_rt) {
          // Changing a render target in a slot.
          are_accumulated_render_targets_valid_ = false;
          break;
        }
      } else {
        RenderTargetKey accumulated_rt_key = accumulated_rt->key();
        if (accumulated_rt_key.pitch_tiles_at_32bpp != pitch_tiles_at_32bpp ||
            accumulated_rt_key.msaa_samples != msaa_samples) {
          // The previously bound render target is incompatible with the
          // current surface info.
          are_accumulated_render_targets_valid_ = false;
          break;
        }
      }
    }
    // Make sure the same render target isn't bound into two different slots
    // over time.
    // chrispy: this needs optimization!
    if (are_accumulated_render_targets_valid_) {
      for (uint32_t i = 1; i < 1 + xenos::kMaxColorRenderTargets; ++i) {
        const RenderTarget* render_target =
            last_update_accumulated_render_targets_[i];
        if (!render_target) {
          continue;
        }
        for (uint32_t j = 0; j < i; ++j) {
          if (last_update_accumulated_render_targets_[j] == render_target) {
            are_accumulated_render_targets_valid_ = false;
            goto exit_slot_check_loop;
          }
        }
      }
    exit_slot_check_loop:;
    }
  }
  if (!are_accumulated_render_targets_valid_) {
    std::memcpy(last_update_accumulated_render_targets_,
                last_update_used_render_targets_,
                sizeof(last_update_accumulated_render_targets_));
    are_accumulated_render_targets_valid_ = true;
  }

  return true;
}

bool RenderTargetCache::GetDepthClearRetarget(
    reg::RB_DEPTHCONTROL normalized_depth_control, RenderTargetKey draw_key,
    uint32_t length_tiles, uint32_t height_used,
    DepthClearRetarget& retarget_out) {
  // What makes the retarget exact:
  // - The draw writes one depth value, one stencil value under the write
  //   mask, or both, and nothing else, to every sample of whole pixels of the
  //   4x view: a rectangle is the same set of samples as
  //   the rectangle of doubled coordinates in a 1x render target of the same
  //   base and pitch (doubled in X only, both samples of each pixel, in a 2x
  //   one), whatever the order of the samples in a pixel.
  // - The owner holds all the tiles the 4x view would take, as their render
  //   target, depth bits and host depth, so the transfer into the 4x view and
  //   the one back out (raw copies of host depth and stencil between depth
  //   render targets of one format) would leave every other sample, and the
  //   ownership once the 1x view is drawn to again, as they are.
  const RegisterFile& regs = register_file();
  const reg::RB_DEPTHCONTROL dc = normalized_depth_control;
  if (GetPath() != Path::kHostRenderTargets || IsDrawResolutionScaled() ||
      draw_key.scale_native) {
    return false;
  }
  if (strip_merge_ && (strip_merge_active_ || strip_merge_->learning()) &&
      strip_merge_->IsBanded(draw_key.pitch_tiles_at_32bpp,
                             draw_key.msaa_samples)) {
    return false;
  }
  // Nothing fails a test, depth is written or left alone, and stencil is
  // replaced under its write mask or left alone, the same for both faces.
  const bool write_depth = dc.z_enable && dc.z_write_enable;
  if (dc.z_enable && dc.zfunc != xenos::CompareFunction::kAlways) {
    return false;
  }
  auto stencil_ref_mask = regs.Get<reg::RB_STENCILREFMASK>();
  bool write_stencil = false;
  uint32_t stencil_value = 0;
  if (dc.stencil_enable) {
    if (dc.stencilfunc != xenos::CompareFunction::kAlways ||
        (dc.stencilzpass != xenos::StencilOp::kKeep &&
         dc.stencilzpass != xenos::StencilOp::kReplace &&
         dc.stencilzpass != xenos::StencilOp::kZero)) {
      return false;
    }
    if (dc.backface_enable) {
      auto stencil_ref_mask_bf =
          regs.Get<reg::RB_STENCILREFMASK>(XE_GPU_REG_RB_STENCILREFMASK_BF);
      if (dc.stencilfunc_bf != dc.stencilfunc ||
          dc.stencilzpass_bf != dc.stencilzpass ||
          stencil_ref_mask_bf.stencilref != stencil_ref_mask.stencilref ||
          stencil_ref_mask_bf.stencilwritemask !=
              stencil_ref_mask.stencilwritemask) {
        return false;
      }
    }
    write_stencil = dc.stencilzpass != xenos::StencilOp::kKeep &&
                    stencil_ref_mask.stencilwritemask != 0;
    stencil_value = dc.stencilzpass == xenos::StencilOp::kReplace
                        ? stencil_ref_mask.stencilref
                        : 0;
  }
  if (!write_depth && !write_stencil) {
    return false;
  }
  auto draw_initiator = regs.Get<reg::VGT_DRAW_INITIATOR>();
  if (draw_initiator.prim_type != xenos::PrimitiveType::kRectangleList ||
      draw_initiator.num_indices != 3) {
    return false;
  }
  // Window-space positions: no viewport, clipping or perspective divide.
  auto clip_cntl = regs.Get<reg::PA_CL_CLIP_CNTL>();
  auto vte = regs.Get<reg::PA_CL_VTE_CNTL>();
  if (!clip_cntl.clip_disable || vte.vport_x_scale_ena ||
      vte.vport_x_offset_ena || vte.vport_y_scale_ena ||
      vte.vport_y_offset_ena || vte.vport_z_scale_ena ||
      vte.vport_z_offset_ena || !vte.vtx_xy_fmt || !vte.vtx_z_fmt) {
    return false;
  }
  auto sc_mode = regs.Get<reg::PA_SU_SC_MODE_CNTL>();
  if (sc_mode.poly_offset_front_enable || sc_mode.poly_offset_back_enable ||
      sc_mode.poly_offset_para_enable || sc_mode.cull_front ||
      sc_mode.cull_back ||
      sc_mode.poly_mode == xenos::PolygonModeEnable::kDualMode) {
    // Filled only: a quad drawn as lines or points doesn't cover the
    // rectangle.
    return false;
  }
  // Every sample of a covered pixel.
  auto color_control = regs.Get<reg::RB_COLORCONTROL>();
  if ((regs[XE_GPU_REG_PA_SC_AA_MASK] & 0xF) != 0xF ||
      color_control.alpha_to_mask_enable) {
    return false;
  }
  const DrawExtentEstimator::LastVertexPositions& positions =
      draw_extent_estimator_.last_vertex_positions();
  if (!positions.valid || positions.count != 3) {
    return false;
  }
  // Depth 0 and 1 are exact in both depth formats on the host and the guest.
  // Window-space Z is clamped, not clipped (clip_disable), to the viewport's
  // 0...1 (no viewport Z scale or offset): a constant below 0 is stored as 0
  // and one above 1 as 1. The same Z at the three vertices is the Z of the
  // fourth.
  float z = positions.z[0];
  if (write_depth) {
    if (positions.z[1] != z || positions.z[2] != z || !std::isfinite(z) ||
        (z > 0.0f && z < 1.0f)) {
      return false;
    }
    z = z >= 1.0f ? 1.0f : 0.0f;
  }
  // Three distinct corners of an axis-aligned box.
  const float x_lo = std::min({positions.x[0], positions.x[1], positions.x[2]});
  const float x_hi = std::max({positions.x[0], positions.x[1], positions.x[2]});
  const float y_lo = std::min({positions.y[0], positions.y[1], positions.y[2]});
  const float y_hi = std::max({positions.y[0], positions.y[1], positions.y[2]});
  if (!(x_lo < x_hi) || !(y_lo < y_hi)) {
    return false;
  }
  bool corners[4] = {};
  for (uint32_t i = 0; i < 3; ++i) {
    const float x = positions.x[i], y = positions.y[i];
    if ((x != x_lo && x != x_hi) || (y != y_lo && y != y_hi)) {
      return false;
    }
    const uint32_t corner = uint32_t(x == x_hi) | (uint32_t(y == y_hi) << 1);
    if (corners[corner]) {
      return false;
    }
    corners[corner] = true;
  }
  float offset_x = 0.0f, offset_y = 0.0f;
  if (sc_mode.vtx_window_offset_enable) {
    auto window_offset = regs.Get<reg::PA_SC_WINDOW_OFFSET>();
    offset_x += float(window_offset.window_x_offset);
    offset_y += float(window_offset.window_y_offset);
  }
  if (cvars::half_pixel_offset && regs.Get<reg::PA_SU_VTX_CNTL>().pix_center ==
                                      xenos::PixelCenter::kD3DZero) {
    offset_x += 0.5f;
    offset_y += 0.5f;
  }
  // Whole pixels only: each edge of the box is on a pixel boundary or outside
  // the scissor, so no pixel has some of its samples covered and others not.
  draw_util::Scissor scissor;
  draw_util::GetScissor(regs, scissor, true, false);
  const float scissor_left = float(scissor.offset[0]);
  const float scissor_top = float(scissor.offset[1]);
  const float scissor_right = float(scissor.offset[0] + scissor.extent[0]);
  const float scissor_bottom = float(scissor.offset[1] + scissor.extent[1]);
  const float box_left = x_lo + offset_x, box_right = x_hi + offset_x;
  const float box_top = y_lo + offset_y, box_bottom = y_hi + offset_y;
  auto is_edge_whole = [](float edge) {
    return edge >= 0.0f && edge <= 16384.0f && edge == std::floor(edge);
  };
  if (!(box_left <= scissor_left || is_edge_whole(box_left)) ||
      !(box_top <= scissor_top || is_edge_whole(box_top)) ||
      !(box_right >= scissor_right || is_edge_whole(box_right)) ||
      !(box_bottom >= scissor_bottom || is_edge_whole(box_bottom))) {
    return false;
  }
  const float left = std::max(box_left, scissor_left);
  const float top = std::max(box_top, scissor_top);
  const float right = std::min(box_right, scissor_right);
  const float bottom = std::min(box_bottom, scissor_bottom);
  const uint32_t view_width =
      draw_key.pitch_tiles_at_32bpp * (xenos::kEdramTileWidthSamples >> 1);
  if (!(left < right) || !(top < bottom) || right > float(view_width) ||
      bottom > float(height_used)) {
    return false;
  }
  // The tiles the 4x view would take, all of them the owner's.
  if (!length_tiles || draw_key.base_tiles + length_tiles > edram_tile_count_) {
    return false;
  }
  // The tiles the rectangle touches through the 4x view (2x2 samples in a
  // pixel, 80x16 samples in a tile): a 1x or 2x view of the same tiles,
  // whichever holds the first of them, has to hold them all. The other tiles
  // of the view's range are not touched and may be anyone's.
  const uint32_t pitch_tiles = draw_key.pitch_tiles_at_32bpp;
  const uint32_t column_first =
      uint32_t(left) * 2 / xenos::kEdramTileWidthSamples;
  const uint32_t column_end =
      std::min((uint32_t(right) * 2 + (xenos::kEdramTileWidthSamples - 1)) /
                   xenos::kEdramTileWidthSamples,
               pitch_tiles);
  const uint32_t row_first = uint32_t(top) * 2 / xenos::kEdramTileHeightSamples;
  const uint32_t row_end =
      (uint32_t(bottom) * 2 + (xenos::kEdramTileHeightSamples - 1)) /
      xenos::kEdramTileHeightSamples;
  if (column_first >= column_end || row_first >= row_end ||
      row_end * pitch_tiles > length_tiles) {
    return false;
  }
  RenderTargetKey owner_key = draw_key;
  {
    auto first_it = ownership_ranges_.upper_bound(
        draw_key.base_tiles + row_first * pitch_tiles + column_first);
    if (first_it == ownership_ranges_.begin()) {
      return false;
    }
    owner_key.msaa_samples =
        std::prev(first_it)->second.render_target.msaa_samples;
    // In the merged first strip, the strip surface's depth is every strip's,
    // whoever has the tiles before the strips' first draw to it.
    if (strip_merge_ && strip_merge_active_ &&
        strip_merge_->IsBanded(owner_key.pitch_tiles_at_32bpp,
                               strip_merge_->layout().msaa_samples)) {
      owner_key.msaa_samples = strip_merge_->layout().msaa_samples;
    }
    if (strip_merge_ && strip_merge_active_ &&
        strip_merge_->IsBanded(owner_key.pitch_tiles_at_32bpp,
                               owner_key.msaa_samples)) {
      // The clear goes into every band at the same rows. That's right for one
      // in the strips' own packets that their windows don't cut: DeriveLayout
      // compares those. One in a packet every strip runs can be anywhere in the
      // frame, by the strips' window offsets and windows, or in every band:
      // nothing tells which.
      if (!strip_merge_->current_packet_own() || strip_merge_->IsFrameSpace()) {
        return false;
      }
      owner_key.strip_merged = 1;
      owner_key = GetStripMergeSessionKey(owner_key);
    }
    if (owner_key.msaa_samples != xenos::MsaaSamples::k1X &&
        owner_key.msaa_samples != xenos::MsaaSamples::k2X) {
      return false;
    }
  }
  const bool host_depth_encoding_different =
      IsHostDepthEncodingDifferent(draw_key.GetDepthFormat());
  auto is_owned = [&](uint32_t start_tiles, uint32_t end_tiles) -> bool {
    uint32_t owned_until = start_tiles;
    auto it = ownership_ranges_.upper_bound(start_tiles);
    if (it != ownership_ranges_.begin()) {
      --it;
    }
    for (; it != ownership_ranges_.end() && it->first < end_tiles; ++it) {
      const OwnershipRange& range = it->second;
      if (range.end_tiles <= start_tiles) {
        continue;
      }
      if (it->first > owned_until || range.render_target != owner_key) {
        return false;
      }
      if (range.depth_bits_target != owner_key) {
        return false;
      }
      if (host_depth_encoding_different &&
          range.GetHostDepthRenderTarget(draw_key.GetDepthFormat()) !=
              owner_key) {
        return false;
      }
      owned_until = range.end_tiles;
    }
    if (owned_until < end_tiles) {
      return false;
    }
    return true;
  };
  // A guest that writes the stencil of its depth through an 8_8_8_8 view of
  // the same tiles (stencil in red, as both depth formats keep it in the low
  // byte) and then clears the depth through the 4x view leaves the 8_8_8_8
  // render target owning the tiles. The 1x depth render target may take them
  // back with the stencil only if the rectangle rewrites every depth sample
  // of them: whole rows of tiles, each tile whole.
  const uint32_t take_start = draw_key.base_tiles + row_first * pitch_tiles;
  const uint32_t take_end = draw_key.base_tiles + row_end * pitch_tiles;
  auto is_alias_owned = [&]() -> bool {
    if (!write_depth || owner_key.msaa_samples != xenos::MsaaSamples::k1X ||
        owner_key.strip_merged || column_first || column_end != pitch_tiles ||
        left > 0.0f ||
        uint32_t(right) * 2 != pitch_tiles * xenos::kEdramTileWidthSamples ||
        (uint32_t(top) * 2) % xenos::kEdramTileHeightSamples ||
        (uint32_t(bottom) * 2) % xenos::kEdramTileHeightSamples) {
      return false;
    }
    RenderTargetKey alias_key = owner_key;
    alias_key.is_depth = 0;
    alias_key.resource_format =
        uint32_t(xenos::ColorRenderTargetFormat::k_8_8_8_8);
    uint32_t owned_until = take_start;
    auto it = ownership_ranges_.upper_bound(take_start);
    if (it != ownership_ranges_.begin()) {
      --it;
    }
    for (; it != ownership_ranges_.end() && it->first < take_end; ++it) {
      const OwnershipRange& range = it->second;
      if (range.end_tiles <= take_start) {
        continue;
      }
      if (it->first > owned_until || range.render_target != alias_key) {
        return false;
      }
      owned_until = range.end_tiles;
    }
    return owned_until >= take_end;
  };
  bool owned = true;
  if (!column_first && column_end == pitch_tiles) {
    owned = is_owned(take_start, take_end);
  } else {
    for (uint32_t row = row_first; owned && row < row_end; ++row) {
      const uint32_t row_tiles = draw_key.base_tiles + row * pitch_tiles;
      owned = is_owned(row_tiles + column_first, row_tiles + column_end);
    }
  }
  if (!owned && owner_key.strip_merged) {
    // The clear is the first the strips do with the tiles. Through the 4x view,
    // only the first strip's band would get right what the clear leaves of
    // them: other rows, other columns or the stencil. Nothing is left if it
    // writes all of every tile of the view, which then takes them without a
    // copy.
    const bool writes_all =
        write_depth && write_stencil &&
        (stencil_ref_mask.stencilwritemask & 0xFF) == 0xFF && left == 0.0f &&
        uint32_t(right) * 2 == pitch_tiles * xenos::kEdramTileWidthSamples &&
        top == 0.0f &&
        !((uint32_t(bottom) * 2) % xenos::kEdramTileHeightSamples) &&
        row_end * pitch_tiles == length_tiles;
    if (writes_all ||
        !CanTakeStripMergeTiles(owner_key, take_start, take_end) ||
        !GetOrCreateRenderTarget(owner_key, false)) {
      return false;
    }
  } else if (!owned && !is_alias_owned()) {
    return false;
  }
  auto owner_it = render_targets_.find(owner_key);
  if (owner_it == render_targets_.end() || !owner_it->second) {
    return false;
  }
  if (!strip_merge_pending_.empty() &&
      (GetStripMergePending(owner_key) || GetStripMergePending(draw_key))) {
    return false;
  }
  retarget_out.owner = owner_it->second;
  // 4x has 2x2 samples in a pixel; 2x has them one above the other, so its
  // pixels are the 4x view's columns of samples.
  const uint32_t owner_y_shift =
      uint32_t(owner_key.msaa_samples == xenos::MsaaSamples::k1X);
  retarget_out.rectangle.x_pixels = uint32_t(left) * 2;
  retarget_out.rectangle.y_pixels = uint32_t(top) << owner_y_shift;
  retarget_out.rectangle.width_pixels = uint32_t(right - left) * 2;
  retarget_out.rectangle.height_pixels = uint32_t(bottom - top)
                                         << owner_y_shift;
  if (owner_key.strip_merged) {
    retarget_out.band_count =
        strip_merge_->first_strip_only_draw() ? 1 : strip_merge_bands_.count;
    retarget_out.band_rows = GetStripMergeBandRows(owner_key);
  }
  retarget_out.write_depth = write_depth;
  retarget_out.write_stencil = write_stencil;
  retarget_out.stencil_value = stencil_value & 0xFF;
  retarget_out.stencil_write_mask = stencil_ref_mask.stencilwritemask & 0xFF;
  retarget_out.take_start_tiles = owned ? 0 : take_start - draw_key.base_tiles;
  retarget_out.take_length_tiles = owned ? 0 : take_end - take_start;
  retarget_out.guest_depth =
      !write_depth || z == 0.0f
          ? 0
          : (draw_key.GetDepthFormat() == xenos::DepthRenderTargetFormat::kD24S8
                 ? 0xFFFFFF
                 : xenos::Float32To20e4(1.0f, true));
  return true;
}

void RenderTargetCache::TakeDepthClearRetargetTiles(
    const DepthClearRetarget& retarget, std::vector<Transfer>& transfers_out) {
  ChangeOwnership(retarget.owner->key(), retarget.take_start_tiles,
                  retarget.take_length_tiles, &transfers_out);
}

bool RenderTargetCache::TrackLastUpdateDrawTarget(uint64_t frame) {
  if (last_update_draw_target_.IsEmpty()) {
    return true;
  }
  std::pair<uint64_t, uint64_t>& frames =
      draw_target_last_frames_[last_update_draw_target_];
  if (frames.first != frame) {
    frames.second = frames.first;
    frames.first = frame;
  }
  // Frame 0 is never. A pass drawn every frame may still miss one (4E4D083A).
  return frames.second && frame - frames.second <= kDrawTargetRecurringFrames;
}

static bool IsAsyncShaderInlineHash(uint64_t hash) {
  const char* list = cvars::async_shader_inline_hashes.c_str();
  while (*list) {
    char* end;
    uint64_t list_hash = std::strtoull(list, &end, 16);
    if (end == list) {
      ++list;
      continue;
    }
    if (list_hash == hash) {
      return true;
    }
    list = end;
  }
  return false;
}

const char* RenderTargetCache::GetPipelineStandInWaitReason(
    uint64_t frame, Shader& vertex_shader, const Shader* pixel_shader,
    bool vertex_memexport_used, bool pixel_memexport_used,
    bool storage_warm_up_running) {
  bool draw_target_recurring = TrackLastUpdateDrawTarget(frame);
  bool vertex_shader_drawn = vertex_shader.is_drawn();
  vertex_shader.set_drawn();
  if (IsAsyncShaderInlineHash(vertex_shader.ucode_data_hash()) ||
      (pixel_shader &&
       IsAsyncShaderInlineHash(pixel_shader->ucode_data_hash()))) {
    return "async_shader_inline_hashes";
  }
  if (storage_warm_up_running) {
    return "storage warm-up";
  }
  if (IsLastUpdateDrawTargetSmall()) {
    return "small render target";
  }
  if (pixel_memexport_used) {
    return "pixel memexport";
  }
  // A recurring render target says nothing about memexport output.
  if (vertex_memexport_used && !vertex_shader_drawn) {
    return "new memexport VS";
  }
  if (!draw_target_recurring && !vertex_shader_drawn) {
    return "new VS, not drawn recently";
  }
  return nullptr;
}

const char* RenderTargetCache::GetOneOffPassWaitReason(
    uint64_t frame, reg::RB_DEPTHCONTROL normalized_depth_control,
    uint32_t normalized_color_mask, const RingBuffer& reader, uint64_t bin_mask,
    uint64_t bin_select) {
  uint32_t color_target;
  if (normalized_depth_control.z_enable ||
      normalized_depth_control.z_write_enable ||
      normalized_depth_control.stencil_enable ||
      !xe::bit_scan_forward(normalized_color_mask, &color_target) ||
      !TrackLastUpdateDrawTarget(frame)) {
    return nullptr;
  }
  // The base the guest gave, not the render target's, which may have the window
  // offset in it.
  ResolveDestination destination = FindPassResolve(
      reader, register_file(), bin_mask, bin_select,
      register_file()
          .Get<reg::RB_COLOR_INFO>(
              reg::RB_COLOR_INFO::rt_register_indices[color_target / 4])
          .color_base);
  if (!destination.length) {
    return nullptr;
  }
  for (const auto& [resolve_frame, written] : recent_resolves_) {
    if (frame - resolve_frame <= kDrawTargetRecurringFrames &&
        written.address < destination.address + destination.length &&
        destination.address < written.address + written.length) {
      return nullptr;
    }
  }
  return "resolved to memory not written recently";
}

void RenderTargetCache::NoteResolveWritten(uint64_t frame, uint32_t address,
                                           uint32_t length) {
  while (!recent_resolves_.empty() &&
         frame - recent_resolves_.front().first > kDrawTargetRecurringFrames) {
    recent_resolves_.pop_front();
  }
  if (length) {
    recent_resolves_.push_back({frame, {address, length}});
  }
}

std::string RenderTargetCache::GetLastUpdateDrawTargetName() const {
  return last_update_draw_target_.IsEmpty()
             ? std::string("no RT")
             : last_update_draw_target_.GetDebugName();
}

uint32_t RenderTargetCache::GetLastUpdateBoundRenderTargets(
    uint32_t* depth_and_color_formats_out) const {
  if (GetPath() != Path::kHostRenderTargets) {
    if (depth_and_color_formats_out) {
      std::memset(depth_and_color_formats_out, 0,
                  sizeof(uint32_t) * (1 + xenos::kMaxColorRenderTargets));
    }
    return 0;
  }
  uint32_t rts_used = 0;
  for (uint32_t i = 0; i < 1 + xenos::kMaxColorRenderTargets; ++i) {
    const RenderTarget* render_target =
        last_update_accumulated_render_targets_[i];
    if (!render_target) {
      if (depth_and_color_formats_out) {
        depth_and_color_formats_out[i] = 0;
      }
      continue;
    }
    rts_used |= uint32_t(1) << i;
    if (depth_and_color_formats_out) {
      depth_and_color_formats_out[i] = render_target->key().resource_format;
    }
  }
  return rts_used;
}

uint32_t RenderTargetCache::GetRenderTargetHeight(
    uint32_t pitch_tiles_at_32bpp, xenos::MsaaSamples msaa_samples) const {
  if (!pitch_tiles_at_32bpp) {
    return 0;
  }
  // Down to the beginning of the render target in the next EDRAM addressing
  // period, or less with the extended edram_tile_count.
  uint32_t tile_rows = (draw_util::GetHostRenderTargetTileCount(
                            edram_tile_count_, msaa_samples) +
                        (pitch_tiles_at_32bpp - 1)) /
                       pitch_tiles_at_32bpp;
  // Clamp to the guest limit (tile padding should exceed it) and to the host
  // limit (tile padding mustn't exceed it).
  static_assert(
      !(xenos::kTexture2DCubeMaxWidthHeight % xenos::kEdramTileHeightSamples),
      "Maximum guest render target height is assumed to always be a multiple "
      "of an EDRAM tile height");
  uint32_t max_height_scaled =
      std::min(xenos::kTexture2DCubeMaxWidthHeight * draw_resolution_scale_y(),
               GetMaxRenderTargetHeight());
  uint32_t msaa_samples_y_log2 =
      uint32_t(msaa_samples >= xenos::MsaaSamples::k2X);
  uint32_t tile_height_samples_scaled =
      xenos::kEdramTileHeightSamples * draw_resolution_scale_y();
  tile_rows = std::min(tile_rows, (max_height_scaled << msaa_samples_y_log2) /
                                      tile_height_samples_scaled);
  assert_not_zero(tile_rows);
  return tile_rows * (xenos::kEdramTileHeightSamples >> msaa_samples_y_log2);
}

void RenderTargetCache::GetHostDepthStoreRectangleInfo(
    const Transfer::Rectangle& transfer_rectangle,
    xenos::MsaaSamples msaa_samples,
    HostDepthStoreRectangleConstant& rectangle_constant_out,
    uint32_t& group_count_x_out, uint32_t& group_count_y_out) const {
  // Initialize to all bits zeroed.
  HostDepthStoreRectangleConstant rectangle_constant;
  // 8 pixels is the resolve granularity, both clearing and tile size are
  // aligned to 8.
  assert_zero(transfer_rectangle.x_pixels & 7);
  assert_zero(transfer_rectangle.y_pixels & 7);
  assert_zero(transfer_rectangle.width_pixels & 7);
  assert_zero(transfer_rectangle.height_pixels & 7);
  assert_not_zero(transfer_rectangle.width_pixels);
  rectangle_constant.x_pixels_div_8 = transfer_rectangle.x_pixels >> 3;
  rectangle_constant.y_pixels_div_8 = transfer_rectangle.y_pixels >> 3;
  rectangle_constant.width_pixels_div_8_minus_1 =
      (transfer_rectangle.width_pixels >> 3) - 1;
  rectangle_constant_out = rectangle_constant;
  // 1 thread group = 64x8 host samples.
  uint32_t pixel_size_x = draw_resolution_scale_x()
                          << uint32_t(msaa_samples >= xenos::MsaaSamples::k4X);
  uint32_t pixel_size_y = draw_resolution_scale_y()
                          << uint32_t(msaa_samples >= xenos::MsaaSamples::k2X);
  group_count_x_out =
      (transfer_rectangle.width_pixels * pixel_size_x + 63) >> 6;
  group_count_y_out = (transfer_rectangle.height_pixels * pixel_size_y) >> 3;
}

uint32_t RenderTargetCache::ResolveCopyDumpRectangle::GetSourceDispatches(
    uint32_t base_tiles, uint32_t pitch_tiles, uint32_t row_length_used,
    uint32_t edram_tile_count, SourceDispatch* dispatches_out) const {
  const RenderTargetKey key = render_target->key();
  uint32_t count = 0;
  auto add = [&](uint32_t offset, uint32_t width_tiles, uint32_t height_tiles) {
    if (!width_tiles || !height_tiles) {
      return;
    }
    assert_true(count < kMaxSourceDispatches);
    SourceDispatch& dispatch = dispatches_out[count++];
    dispatch.offset = offset;
    dispatch.width_tiles = width_tiles;
    dispatch.height_tiles = height_tiles;
    // The bands of a strip-merged render target really are past the EDRAM size.
    const uint32_t tile = base_tiles + offset;
    dispatch.source_first_tile = key.GetNonWrappedTileIndex(
        key.strip_merged ? tile : tile & (edram_tile_count - 1),
        edram_tile_count);
  };
  Dispatch dispatches[kMaxDispatches];
  const uint32_t dispatch_count =
      GetDispatches(pitch_tiles, row_length_used, dispatches);
  for (uint32_t i = 0; i < dispatch_count; ++i) {
    const Dispatch& dispatch = dispatches[i];
    // How many tiles after the first the render target's base comes.
    const uint32_t to_base =
        edram_tile_count - ((base_tiles + dispatch.offset - key.base_tiles) &
                            (edram_tile_count - 1));
    uint32_t row = to_base / pitch_tiles;
    const uint32_t column = to_base % pitch_tiles;
    if (key.strip_merged || row >= dispatch.height_tiles ||
        (row + 1 == dispatch.height_tiles && column >= dispatch.width_tiles)) {
      add(dispatch.offset, dispatch.width_tiles, dispatch.height_tiles);
      continue;
    }
    if (column >= dispatch.width_tiles) {
      // Between two rows of the dispatch.
      ++row;
    }
    add(dispatch.offset, dispatch.width_tiles, row);
    if (column && column < dispatch.width_tiles) {
      const uint32_t row_offset = dispatch.offset + row * pitch_tiles;
      add(row_offset, column, 1);
      add(row_offset + column, dispatch.width_tiles - column, 1);
      ++row;
    }
    add(dispatch.offset + row * pitch_tiles, dispatch.width_tiles,
        dispatch.height_tiles - row);
  }
  return count;
}

void RenderTargetCache::GetResolveCopyRectanglesToDump(
    uint32_t base, uint32_t row_length, uint32_t rows, uint32_t pitch,
    std::vector<ResolveCopyDumpRectangle>& rectangles_out) const {
  rectangles_out.clear();
  assert_true(row_length <= pitch);
  row_length = std::min(row_length, pitch);
  if (!row_length || !rows) {
    return;
  }
  if (strip_merge_resolve_bottom_ && strip_merge_bands_.count >= 2) {
    // A strip-own resolve of the merged first strip, every strip's rows: the
    // bands of the strip-merged render target owning the first strip's tiles,
    // past the EDRAM size.
    if (GetStripMergedResolveRectangle(base, row_length, rows, pitch,
                                       rectangles_out)) {
      return;
    }
    if (strip_merge_) {
      if (cvars::strip_merge_log) {
        // What the resolve reads, to tell the cases apart in logs.
        uint32_t first_tile = base & (edram_tile_count_ - 1);
        auto owner_it = ownership_ranges_.upper_bound(first_tile);
        std::string owner = "nothing";
        if (owner_it != ownership_ranges_.cbegin()) {
          --owner_it;
          if (owner_it->second.end_tiles > first_tile) {
            RenderTargetKey owner_key = owner_it->second.render_target;
            owner = fmt::format("{}{} (tiles {}-{})", owner_key.GetDebugName(),
                                owner_key.strip_merged ? " strip-merged" : "",
                                owner_it->first, owner_it->second.end_tiles);
          }
        }
        XELOGI(
            "Strip merge: the resolve reads tiles {} for {} rows of {} (pitch "
            "{}, band rows {}); its first tile belongs to {}",
            base, rows, row_length, pitch, strip_merge_bands_.tile_rows, owner);
      }
      strip_merge_->Fail(
          "a strip-own resolve not from one strip-merged render target");
    }
  } else if (strip_merge_ && strip_merge_->learning() &&
             strip_merge_->resolve_own()) {
    // Merged, the resolve would read the strip-merged render target owning its
    // first tile, so that has to be at the resolve's surface, the strip
    // surface, while learning (555308AE resolves a 4x depth target through a
    // 1x strip surface).
    uint32_t first_tile = base & (edram_tile_count_ - 1);
    auto owner_it = ownership_ranges_.upper_bound(first_tile);
    RenderTargetKey owner_key;
    if (owner_it != ownership_ranges_.cbegin() &&
        std::prev(owner_it)->second.end_tiles > first_tile) {
      owner_key = std::prev(owner_it)->second.render_target;
    }
    auto surface_info = register_file().Get<reg::RB_SURFACE_INFO>();
    if (owner_key.IsEmpty() ||
        owner_key.pitch_tiles_at_32bpp !=
            StripMerge::SurfacePitchTiles(surface_info) ||
        owner_key.msaa_samples != surface_info.msaa_samples) {
      strip_merge_->Fail(
          "a strip-own resolve not from one strip-merged render target");
    }
  }
  auto get_rectangles_in_extent = [&](uint32_t extent_start,
                                      uint32_t extent_end,
                                      uint32_t range_local_offset) {
    // Collect render targets owning ranges within the specified rectangle. The
    // first render target in the range may be before the lower_bound, only
    // being in the range with its tail.
    auto it = ownership_ranges_.lower_bound(extent_start);
    if (it != ownership_ranges_.cbegin()) {
      auto it_pre = std::prev(it);
      if (it_pre->second.end_tiles > extent_start) {
        it = it_pre;
      }
    }
    for (; it != ownership_ranges_.cend(); ++it) {
      uint32_t range_global_start = std::max(it->first, extent_start);
      if (range_global_start >= extent_end) {
        break;
      }
      RenderTargetKey rt_key = it->second.render_target;
      if (rt_key.IsEmpty()) {
        continue;
      }
      // Merge with other render target ranges with the same current ownership,
      // but different depth ownership, since it's not relevant to resolving.
      while (it != ownership_ranges_.cend()) {
        auto it_next = std::next(it);
        if (it_next == ownership_ranges_.cend() ||
            it_next->first >= extent_end ||
            it_next->second.render_target != rt_key) {
          break;
        }
        it = it_next;
      }

      uint32_t range_local_start = range_local_offset +
                                   std::max(range_global_start, extent_start) -
                                   base;
      uint32_t range_local_end = range_local_offset +
                                 std::min(it->second.end_tiles, extent_end) -
                                 base;
      assert_true(range_local_start < range_local_end);

      uint32_t rows_start = range_local_start / pitch;
      uint32_t rows_end = (range_local_end + (pitch - 1)) / pitch;
      uint32_t row_first_start = range_local_start - rows_start * pitch;
      if (row_first_start >= row_length) {
        // The first row starts within the pitch padding.
        if (rows_start + 1 < rows_end) {
          // Multiple rows - start at the second.
          ++rows_start;
          row_first_start = 0;
        } else {
          // Single row - nothing to dump.
          continue;
        }
      }

      auto it_rt = render_targets_.find(rt_key);
      assert_true(it_rt != render_targets_.cend());
      assert_not_null(it_rt->second);
      // Don't include pitch padding in the last row.
      rectangles_out.emplace_back(
          it_rt->second, rows_start, rows_end - rows_start, row_first_start,
          std::min(pitch - (rows_end * pitch - range_local_end), row_length));
    }
  };
  uint32_t resolve_area_end = base + (rows - 1) * pitch + row_length;
  get_rectangles_in_extent(base, std::min(resolve_area_end, edram_tile_count_),
                           0);
  if (resolve_area_end > edram_tile_count_) {
    // The resolve area goes to the next EDRAM addressing period.
    get_rectangles_in_extent(
        0, std::min(resolve_area_end & (edram_tile_count_ - 1), base),
        edram_tile_count_);
  }
}

bool RenderTargetCache::IsResolveSourceNativeOnly(uint32_t base,
                                                  uint32_t row_length,
                                                  uint32_t rows,
                                                  uint32_t pitch) const {
  if (!IsDrawResolutionScaled() || GetPath() != Path::kHostRenderTargets) {
    return false;
  }
  std::vector<ResolveCopyDumpRectangle> rectangles;
  GetResolveCopyRectanglesToDump(base, row_length, rows, pitch, rectangles);
  if (rectangles.empty()) {
    return false;
  }
  for (const ResolveCopyDumpRectangle& rectangle : rectangles) {
    assert_not_null(rectangle.render_target);
    if (!rectangle.render_target->key().scale_native) {
      return false;
    }
  }
  return true;
}

RenderTargetCache::DirectResolveEligibility
RenderTargetCache::GetDirectResolveEligibility(
    const draw_util::ResolveInfo& resolve_info,
    draw_util::ResolveCopyShaderIndex copy_shader, bool metal_paths,
    bool allow_from_render_targets) const {
  if (GetPath() != Path::kHostRenderTargets) {
    return DirectResolveEligibility::kNotHostRenderTargets;
  }
  // The generic copies can read the samples of the render targets owning all
  // of the source, other than 8_8_8_8_GAMMA ones, wherever the EDRAM layout
  // places them, rather than their dump.
  if (allow_from_render_targets) {
    uint32_t base, row_length_used, rows, pitch;
    resolve_info.GetCopyEdramTileSpan(base, row_length_used, rows, pitch);
    std::vector<ResolveCopyDumpRectangle> rectangles;
    GetResolveCopyRectanglesToDump(base, row_length_used, rows, pitch,
                                   rectangles);
    uint64_t owned_tiles = 0;
    bool owned = !rectangles.empty() && rectangles.size() <= 4;
    for (const ResolveCopyDumpRectangle& rectangle : rectangles) {
      // A strip-merged render target's bands are past the EDRAM size, which
      // the copies' EDRAM addresses don't reach.
      if (!rectangle.render_target ||
          rectangle.render_target->key().strip_merged ||
          (!rectangle.render_target->key().is_depth &&
           rectangle.render_target->key().GetColorFormat() ==
               xenos::ColorRenderTargetFormat::k_8_8_8_8_GAMMA)) {
        owned = false;
        break;
      }
      owned_tiles += rectangle.GetTileCount(row_length_used);
    }
    if (owned && owned_tiles == uint64_t(row_length_used) * rows) {
      return DirectResolveEligibility::kEligible;
    }
  }
  switch (copy_shader) {
    case draw_util::ResolveCopyShaderIndex::kFast32bpp1x2xMSAA:
    case draw_util::ResolveCopyShaderIndex::kFast32bpp4xMSAA:
    case draw_util::ResolveCopyShaderIndex::kFast64bpp1x2xMSAA:
    case draw_util::ResolveCopyShaderIndex::kFast64bpp4xMSAA:
      break;
    case draw_util::ResolveCopyShaderIndex::kFull32bpp: {
      if (resolve_info.IsCopyingDepth()) {
        return DirectResolveEligibility::kConvertingCopyShader;
      }
      bool dest_unsigned_fraction =
          resolve_info.copy_dest_info.copy_dest_number ==
          xenos::SurfaceNumberFormat::kUnsignedRepeatingFraction;
      auto source_format =
          xenos::ColorRenderTargetFormat(resolve_info.color_edram_info.format);
      xenos::ColorFormat dest_format =
          resolve_info.copy_dest_info.copy_dest_format;
      xenos::MsaaSamples msaa_samples =
          resolve_info.color_edram_info.msaa_samples;
      xenos::CopySampleSelect sample_select =
          resolve_info.copy_dest_coordinate_info.copy_sample_select;
      // The four-sample average of an unsigned normalized 8_8_8_8 or
      // 2_10_10_10 source into a destination of the same layout, or the
      // two-sample one of an 8_8_8_8 source.
      bool full32_4x_average =
          metal_paths && dest_unsigned_fraction &&
          !resolve_info.copy_dest_info.copy_dest_exp_bias &&
          ((msaa_samples == xenos::MsaaSamples::k4X &&
            sample_select == xenos::CopySampleSelect::k0123 &&
            ((source_format == xenos::ColorRenderTargetFormat::k_8_8_8_8 &&
              dest_format == xenos::ColorFormat::k_8_8_8_8) ||
             ((source_format == xenos::ColorRenderTargetFormat::k_2_10_10_10 ||
               source_format == xenos::ColorRenderTargetFormat::
                                    k_2_10_10_10_AS_10_10_10_10) &&
              dest_format == xenos::ColorFormat::k_2_10_10_10))) ||
           (msaa_samples == xenos::MsaaSamples::k2X &&
            sample_select == xenos::CopySampleSelect::k01 &&
            source_format == xenos::ColorRenderTargetFormat::k_8_8_8_8 &&
            dest_format == xenos::ColorFormat::k_8_8_8_8));
      // The single-sample conversion of a 2_10_10_10_FLOAT source into an
      // unsigned normalized 2_10_10_10 destination, exponent bias included.
      bool full32_rgb10f_1x =
          metal_paths && dest_unsigned_fraction &&
          msaa_samples == xenos::MsaaSamples::k1X &&
          sample_select == xenos::CopySampleSelect::k0 &&
          (source_format ==
               xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT ||
           source_format == xenos::ColorRenderTargetFormat::
                                k_2_10_10_10_FLOAT_AS_16_16_16_16) &&
          dest_format == xenos::ColorFormat::k_2_10_10_10;
      // The single-sample conversion of an unsigned normalized 8_8_8_8 or
      // 2_10_10_10, or a 2_10_10_10_FLOAT, source into any 32bpp destination,
      // exponent bias and number format included.
      bool full32_1x_conversion =
          metal_paths && msaa_samples == xenos::MsaaSamples::k1X &&
          sample_select == xenos::CopySampleSelect::k0 &&
          (source_format == xenos::ColorRenderTargetFormat::k_8_8_8_8 ||
           source_format == xenos::ColorRenderTargetFormat::k_2_10_10_10 ||
           source_format ==
               xenos::ColorRenderTargetFormat::k_2_10_10_10_AS_10_10_10_10 ||
           source_format ==
               xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT ||
           source_format == xenos::ColorRenderTargetFormat::
                                k_2_10_10_10_FLOAT_AS_16_16_16_16);
      if (!full32_4x_average && !full32_rgb10f_1x && !full32_1x_conversion) {
        return DirectResolveEligibility::kConvertingCopyShader;
      }
    } break;
    case draw_util::ResolveCopyShaderIndex::kFull64bpp: {
      // The single-sample conversion of a 16_16_16_16 source into a
      // 16_16_16_16 destination, or of a 2_10_10_10_FLOAT source into a
      // 16_16_16_16 or 16_16_16_16_FLOAT one, exponent bias and number format
      // included - for 2_10_10_10_FLOAT, also the average of all samples of a
      // 2x or 4x source.
      auto source_format =
          xenos::ColorRenderTargetFormat(resolve_info.color_edram_info.format);
      xenos::MsaaSamples msaa_samples =
          resolve_info.color_edram_info.msaa_samples;
      xenos::CopySampleSelect sample_select =
          resolve_info.copy_dest_coordinate_info.copy_sample_select;
      bool one_sample = msaa_samples == xenos::MsaaSamples::k1X &&
                        sample_select == xenos::CopySampleSelect::k0;
      bool average = (msaa_samples == xenos::MsaaSamples::k2X &&
                      sample_select == xenos::CopySampleSelect::k01) ||
                     (msaa_samples == xenos::MsaaSamples::k4X &&
                      sample_select == xenos::CopySampleSelect::k0123);
      bool rgba16 =
          metal_paths && one_sample &&
          source_format == xenos::ColorRenderTargetFormat::k_16_16_16_16;
      bool rgb10f = metal_paths && (one_sample || average) &&
                    (source_format ==
                         xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT ||
                     source_format == xenos::ColorRenderTargetFormat::
                                          k_2_10_10_10_FLOAT_AS_16_16_16_16);
      if ((!rgba16 && !rgb10f) || resolve_info.IsCopyingDepth() ||
          (resolve_info.copy_dest_info.copy_dest_format !=
               xenos::ColorFormat::k_16_16_16_16 &&
           (!rgb10f || resolve_info.copy_dest_info.copy_dest_format !=
                           xenos::ColorFormat::k_16_16_16_16_FLOAT))) {
        return DirectResolveEligibility::kConvertingCopyShader;
      }
    } break;
    default:
      return DirectResolveEligibility::kConvertingCopyShader;
  }
  uint32_t base, row_length_used, rows, pitch;
  resolve_info.GetCopyEdramTileSpan(base, row_length_used, rows, pitch);
  std::vector<ResolveCopyDumpRectangle> rectangles;
  GetResolveCopyRectanglesToDump(base, row_length_used, rows, pitch,
                                 rectangles);
  if (rectangles.empty()) {
    return DirectResolveEligibility::kNoOwnership;
  }

  bool is_depth = resolve_info.IsCopyingDepth();
  const draw_util::ResolveEdramInfo& edram_info =
      is_depth ? resolve_info.depth_edram_info : resolve_info.color_edram_info;
  uint64_t owned_tiles = 0;
  for (const ResolveCopyDumpRectangle& rectangle : rectangles) {
    assert_not_null(rectangle.render_target);
    RenderTargetKey rt_key = rectangle.render_target->key();
    // The dump packs samples in the render target's own layout and the copy
    // reads them back in the resolve's, so only matching layouts can drop the
    // buffer in between. Formats within a layout may still differ - the fast
    // copy is bitwise and only picks a red/blue swap from the format.
    // A tile holds 80x16 samples at any sample count, so a bitwise 1x copy
    // can also read a 4x render target, one sample per resolve pixel.
    bool samples_as_pixels =
        metal_paths &&
        (copy_shader == draw_util::ResolveCopyShaderIndex::kFast32bpp1x2xMSAA ||
         copy_shader ==
             draw_util::ResolveCopyShaderIndex::kFast64bpp1x2xMSAA) &&
        edram_info.msaa_samples == xenos::MsaaSamples::k1X &&
        rt_key.msaa_samples == xenos::MsaaSamples::k4X;
    // And the 64bpp copy's 2_10_10_10_FLOAT four-sample average can read a 1x
    // render target's pixels as the samples the layout places them at.
    bool pixels_as_samples =
        metal_paths &&
        copy_shader == draw_util::ResolveCopyShaderIndex::kFull64bpp &&
        edram_info.msaa_samples == xenos::MsaaSamples::k4X &&
        rt_key.msaa_samples == xenos::MsaaSamples::k1X;
    if ((rt_key.msaa_samples != edram_info.msaa_samples && !samples_as_pixels &&
         !pixels_as_samples) ||
        uint32_t(rt_key.Is64bpp()) != edram_info.format_is_64bpp) {
      return DirectResolveEligibility::kSourceLayoutMismatch;
    }
    if (rt_key.is_depth != uint32_t(is_depth) &&
        (!metal_paths || rt_key.Is64bpp() ||
         copy_shader == draw_util::ResolveCopyShaderIndex::kFull32bpp)) {
      return DirectResolveEligibility::kSourceLayoutMismatch;
    }
    owned_tiles += rectangle.GetTileCount(row_length_used);
  }
  if (owned_tiles != uint64_t(row_length_used) * rows) {
    return DirectResolveEligibility::kPartialOwnership;
  }

  return DirectResolveEligibility::kEligible;
}

bool RenderTargetCache::IsRenderTargetDataOnlyInRectangle(
    RenderTargetKey key, bool is_64bpp,
    const Transfer::Rectangle& rectangle) const {
  Transfer::Rectangle outside[kMaxBandedRectanglesWithCutout];
  for (const auto& range_pair : ownership_ranges_) {
    const OwnershipRange& range = range_pair.second;
    if (range.render_target != key && range.depth_bits_target != key &&
        range.host_depth_render_target_unorm24 != key &&
        range.host_depth_render_target_float24 != key) {
      continue;
    }
    // GetRangeRectangles takes the parts before and after the base, where the
    // render target's EDRAM addressing wraps, separately.
    uint32_t start_tiles = range_pair.first;
    uint32_t end_tiles = range.end_tiles;
    uint32_t split_tiles =
        start_tiles < key.base_tiles && end_tiles > key.base_tiles
            ? key.base_tiles
            : end_tiles;
    if (DropRectanglesWithoutData(
            key, outside,
            GetRangeRectangles(start_tiles, split_tiles, key, is_64bpp, outside,
                               &rectangle)) ||
        (split_tiles < end_tiles &&
         DropRectanglesWithoutData(
             key, outside,
             GetRangeRectangles(split_tiles, end_tiles, key, is_64bpp, outside,
                                &rectangle)))) {
      return false;
    }
  }
  return true;
}

bool RenderTargetCache::AreTilesOwnedOnlyBy(RenderTargetKey key,
                                            uint32_t start_tiles_base_relative,
                                            uint32_t length_tiles) const {
  if (GetStripMergePendingBand(key) >= 0) {
    return false;
  }
  if (!length_tiles) {
    return true;
  }
  // As ChangeOwnership addresses them, wrapping once at the tile count.
  uint32_t start_tiles =
      (key.base_tiles + start_tiles_base_relative) & (edram_tile_count_ - 1);
  uint32_t end_tiles = start_tiles + std::min(length_tiles, edram_tile_count_);
  auto owned_only = [&](uint32_t extent_start, uint32_t extent_end) {
    return ForEachOwnershipRangeInExtent(
        extent_start, extent_end, [&](uint32_t, const OwnershipRange& range) {
          return range.render_target.IsEmpty() || range.render_target == key;
        });
  };
  return owned_only(start_tiles, std::min(end_tiles, edram_tile_count_)) &&
         (end_tiles <= edram_tile_count_ ||
          owned_only(
              0, std::min(end_tiles & (edram_tile_count_ - 1), start_tiles)));
}

uint32_t RenderTargetCache::GetRenderTargetOwnedHeight(
    RenderTargetKey key) const {
  uint32_t height = 0;
  Transfer::Rectangle rectangles[kMaxBandedRectanglesWithoutCutout];
  auto add_range = [&](uint32_t start_tiles, uint32_t end_tiles) {
    uint32_t rectangle_count = GetRangeRectangles(start_tiles, end_tiles, key,
                                                  key.Is64bpp(), rectangles);
    for (uint32_t i = 0; i < rectangle_count; ++i) {
      height = std::max(height,
                        rectangles[i].y_pixels + rectangles[i].height_pixels);
    }
  };
  for (const auto& range_pair : ownership_ranges_) {
    const OwnershipRange& range = range_pair.second;
    if (range.render_target != key && range.depth_bits_target != key &&
        range.host_depth_render_target_unorm24 != key &&
        range.host_depth_render_target_float24 != key) {
      continue;
    }
    // The parts before and after the base, where the render target's EDRAM
    // addressing wraps, separately, as GetRangeRectangles takes them.
    uint32_t start_tiles = range_pair.first;
    uint32_t end_tiles = range.end_tiles;
    uint32_t split_tiles =
        start_tiles < key.base_tiles && end_tiles > key.base_tiles
            ? key.base_tiles
            : end_tiles;
    add_range(start_tiles, split_tiles);
    if (split_tiles < end_tiles) {
      add_range(split_tiles, end_tiles);
    }
  }
  return height;
}

bool RenderTargetCache::GetHostRenderTargetsResolveClearPlan(
    const draw_util::ResolveInfo& resolve_info,
    ResolveClearPlan& plan_out) const {
  uint32_t pitch_tiles_at_32bpp;
  uint32_t base_offset_tiles_at_32bpp;
  xenos::MsaaSamples msaa_samples;
  if (resolve_info.IsClearingDepth()) {
    pitch_tiles_at_32bpp = resolve_info.depth_edram_info.pitch_tiles;
    base_offset_tiles_at_32bpp = resolve_info.depth_edram_info.base_tiles -
                                 resolve_info.depth_original_base;
    msaa_samples = resolve_info.depth_edram_info.msaa_samples;
  } else if (resolve_info.IsClearingColor()) {
    pitch_tiles_at_32bpp = resolve_info.color_edram_info.pitch_tiles;
    base_offset_tiles_at_32bpp = resolve_info.color_edram_info.base_tiles -
                                 resolve_info.color_original_base;
    if (resolve_info.color_edram_info.format_is_64bpp) {
      assert_zero(pitch_tiles_at_32bpp & 1);
      pitch_tiles_at_32bpp >>= 1;
      assert_zero(base_offset_tiles_at_32bpp & 1);
      base_offset_tiles_at_32bpp >>= 1;
    }
    msaa_samples = resolve_info.color_edram_info.msaa_samples;
  } else {
    return false;
  }
  assert_true(msaa_samples <= xenos::MsaaSamples::k4X);
  if (msaa_samples > xenos::MsaaSamples::k4X) {
    // Safety check because a lot of code assumes up to 4x, including arrays
    // indexed by the sample count.
    XELOGE(
        "{}x MSAA requested by the guest in a resolve clear, Xenos only "
        "supports up to 4x",
        uint32_t(1) << uint32_t(msaa_samples));
    return false;
  }
  if (!pitch_tiles_at_32bpp) {
    return false;
  }
  uint32_t msaa_samples_x_log2 =
      uint32_t(msaa_samples >= xenos::MsaaSamples::k4X);
  uint32_t msaa_samples_y_log2 =
      uint32_t(msaa_samples >= xenos::MsaaSamples::k2X);
  if (pitch_tiles_at_32bpp >
      ((xenos::kTexture2DCubeMaxWidthHeight << msaa_samples_x_log2) +
       (xenos::kEdramTileWidthSamples - 1)) /
          xenos::kEdramTileWidthSamples) {
    XELOGE(
        "Surface pitch in 80-sample groups {} at {}x MSAA larger than the "
        "maximum texture width {} specified by the guest in a resolve",
        pitch_tiles_at_32bpp, uint32_t(1) << uint32_t(msaa_samples),
        xenos::kTexture2DCubeMaxWidthHeight);
    return false;
  }
  uint32_t pitch_pixels =
      pitch_tiles_at_32bpp *
      (xenos::kEdramTileWidthSamples >> msaa_samples_x_log2);
  bool scale_native = IsScaleNativeForPitch(pitch_tiles_at_32bpp, msaa_samples);
  uint32_t pitch_pixels_scaled =
      pitch_pixels * (scale_native ? 1 : draw_resolution_scale_x());
  uint32_t max_render_target_width = GetMaxRenderTargetWidth();
  if (pitch_pixels_scaled > max_render_target_width) {
    // TODO(Triang3l): If really needed for some game on some device, clamp the
    // pitch the same way as explained in the comment in Update.
    XELOGE(
        "Surface pitch aligned to EDRAM tiles and resolution-scaled {} larger "
        "than the maximum host render target width {} in a resolve",
        pitch_pixels_scaled, max_render_target_width);
    return false;
  }

  uint32_t render_target_height_pixels =
      GetRenderTargetHeight(pitch_tiles_at_32bpp, msaa_samples);
  // Strip merge (strip_merge.h): a strip-own resolve of a merged session's
  // first strip clears the strip-merged render targets, the first band's
  // tiles in the EDRAM model, every band down to strip_merge_clear_bottom.
  uint32_t strip_merge_band_rows = 0;
  if (resolve_info.strip_merge_clear_bottom) {
    if (strip_merge_bands_.count < 2) {
      return false;
    }
    strip_merge_band_rows =
        strip_merge_bands_.tile_rows *
        (xenos::kEdramTileHeightSamples >> msaa_samples_y_log2);
    render_target_height_pixels =
        strip_merge_bands_.count * strip_merge_band_rows;
  }
  uint32_t base_offset_rows_at_32bpp =
      base_offset_tiles_at_32bpp / pitch_tiles_at_32bpp;
  Transfer::Rectangle clear_rectangle;
  clear_rectangle.x_pixels = std::min(
      (base_offset_tiles_at_32bpp -
       base_offset_rows_at_32bpp * pitch_tiles_at_32bpp) *
              (xenos::kEdramTileWidthSamples >> msaa_samples_x_log2) +
          (uint32_t(resolve_info.coordinate_info.edram_offset_x_div_8) << 3),
      pitch_pixels);
  clear_rectangle.y_pixels = std::min(
      base_offset_rows_at_32bpp *
              (xenos::kEdramTileHeightSamples >> msaa_samples_y_log2) +
          (uint32_t(resolve_info.coordinate_info.edram_offset_y_div_8) << 3),
      render_target_height_pixels);
  clear_rectangle.width_pixels =
      std::min(uint32_t(resolve_info.coordinate_info.width_div_8) << 3,
               pitch_pixels - clear_rectangle.x_pixels);
  clear_rectangle.height_pixels =
      std::min(uint32_t(resolve_info.height_div_8) << 3,
               render_target_height_pixels - clear_rectangle.y_pixels);
  if (strip_merge_band_rows) {
    // The first band's tiles change ownership, the rectangle covers the
    // bands.
    if (clear_rectangle.y_pixels >= strip_merge_band_rows ||
        resolve_info.strip_merge_clear_bottom <= clear_rectangle.y_pixels) {
      return false;
    }
    clear_rectangle.height_pixels =
        std::min(clear_rectangle.height_pixels,
                 strip_merge_band_rows - clear_rectangle.y_pixels);
  }
  if (!clear_rectangle.width_pixels || !clear_rectangle.height_pixels) {
    // Outside the pitch / height (or initially specified as 0).
    return false;
  }

  // Change ownership of the tiles containing the area to be cleared, so the
  // up-to-date host render target for the cleared range will be the cleared
  // one.
  uint32_t clear_start_tiles_at_32bpp =
      ((clear_rectangle.y_pixels << msaa_samples_y_log2) /
       xenos::kEdramTileHeightSamples) *
          pitch_tiles_at_32bpp +
      (clear_rectangle.x_pixels << msaa_samples_x_log2) /
          xenos::kEdramTileWidthSamples;
  uint32_t clear_length_tiles_at_32bpp =
      (((clear_rectangle.y_pixels + clear_rectangle.height_pixels - 1)
        << msaa_samples_y_log2) /
       xenos::kEdramTileHeightSamples) *
          pitch_tiles_at_32bpp +
      ((clear_rectangle.x_pixels + clear_rectangle.width_pixels - 1)
       << msaa_samples_x_log2) /
          xenos::kEdramTileWidthSamples +
      1 - clear_start_tiles_at_32bpp;
  // Up to the range from the base in the current 11 tile index bits to the base
  // in the next 11 tile index bits after wrapping can be cleared.
  uint32_t depth_clear_start_tiles_base_relative = 0;
  uint32_t depth_clear_length_tiles = 0;
  if (resolve_info.IsClearingDepth()) {
    depth_clear_start_tiles_base_relative =
        std::min(clear_start_tiles_at_32bpp, edram_tile_count_);
    depth_clear_length_tiles =
        std::min(clear_start_tiles_at_32bpp + clear_length_tiles_at_32bpp,
                 edram_tile_count_) -
        depth_clear_start_tiles_base_relative;
  }
  uint32_t color_clear_start_tiles_base_relative = 0;
  uint32_t color_clear_length_tiles = 0;
  if (resolve_info.IsClearingColor()) {
    color_clear_start_tiles_base_relative =
        std::min(clear_start_tiles_at_32bpp
                     << resolve_info.color_edram_info.format_is_64bpp,
                 edram_tile_count_);
    color_clear_length_tiles =
        std::min((clear_start_tiles_at_32bpp + clear_length_tiles_at_32bpp)
                     << resolve_info.color_edram_info.format_is_64bpp,
                 edram_tile_count_) -
        color_clear_start_tiles_base_relative;
  }
  if (depth_clear_length_tiles && color_clear_length_tiles) {
    // Prevent overlap - clear the depth only until the color, the color only
    // until the depth, in the current or the next period of the tile index.
    uint32_t depth_clear_start_tiles_wrapped =
        (resolve_info.depth_original_base +
         depth_clear_start_tiles_base_relative) &
        (edram_tile_count_ - 1);
    uint32_t color_clear_start_tiles_wrapped =
        (resolve_info.color_original_base +
         color_clear_start_tiles_base_relative) &
        (edram_tile_count_ - 1);
    depth_clear_length_tiles = std::min(
        depth_clear_length_tiles,
        ((color_clear_start_tiles_wrapped < depth_clear_start_tiles_wrapped)
             ? edram_tile_count_
             : 0) +
            color_clear_start_tiles_wrapped - depth_clear_start_tiles_wrapped);
    color_clear_length_tiles = std::min(
        color_clear_length_tiles,
        ((depth_clear_start_tiles_wrapped < color_clear_start_tiles_wrapped)
             ? edram_tile_count_
             : 0) +
            depth_clear_start_tiles_wrapped - color_clear_start_tiles_wrapped);
  }

  if (strip_merge_band_rows) {
    clear_rectangle.height_pixels =
        std::min(resolve_info.strip_merge_clear_bottom,
                 render_target_height_pixels) -
        clear_rectangle.y_pixels;
  }
  plan_out.clear_rectangle = clear_rectangle;
  plan_out.depth_render_target_key = RenderTargetKey();
  plan_out.depth_clear_start_tiles_base_relative =
      depth_clear_start_tiles_base_relative;
  plan_out.depth_clear_length_tiles = depth_clear_length_tiles;
  if (depth_clear_length_tiles) {
    RenderTargetKey& depth_key = plan_out.depth_render_target_key;
    depth_key.base_tiles = resolve_info.depth_original_base;
    depth_key.pitch_tiles_at_32bpp = pitch_tiles_at_32bpp;
    depth_key.msaa_samples = msaa_samples;
    depth_key.is_depth = 1;
    depth_key.resource_format = resolve_info.depth_edram_info.format;
    depth_key.scale_native = uint32_t(scale_native);
    depth_key.strip_merged = uint32_t(strip_merge_band_rows != 0);
    if (strip_merge_band_rows) {
      // The one the session draws to: the clear going to its twin would move
      // every band there first (GetStripMergeSessionKey).
      depth_key = GetStripMergeSessionKey(depth_key);
    }
  }
  plan_out.color_render_target_key = RenderTargetKey();
  plan_out.color_clear_start_tiles_base_relative =
      color_clear_start_tiles_base_relative;
  plan_out.color_clear_length_tiles = color_clear_length_tiles;
  if (color_clear_length_tiles) {
    RenderTargetKey& color_key = plan_out.color_render_target_key;
    color_key.base_tiles = resolve_info.color_original_base;
    color_key.pitch_tiles_at_32bpp = pitch_tiles_at_32bpp;
    color_key.msaa_samples = msaa_samples;
    color_key.is_depth = 0;
    color_key.resource_format = uint32_t(GetColorResourceFormat(
        xenos::ColorRenderTargetFormat(resolve_info.color_edram_info.format)));
    color_key.scale_native = uint32_t(scale_native);
    color_key.strip_merged = uint32_t(strip_merge_band_rows != 0);
    if (strip_merge_band_rows) {
      // The one the session draws to: the clear going to its twin would move
      // every band there first (GetStripMergeSessionKey).
      color_key = GetStripMergeSessionKey(color_key);
    }
  }
  return true;
}

bool RenderTargetCache::PrepareHostRenderTargetsResolveClear(
    const draw_util::ResolveInfo& resolve_info,
    Transfer::Rectangle& clear_rectangle_out,
    RenderTarget*& depth_render_target_out,
    std::vector<Transfer>& depth_transfers_out,
    RenderTarget*& color_render_target_out,
    std::vector<Transfer>& color_transfers_out) {
  assert_true(GetPath() == Path::kHostRenderTargets);

  // These transfers precede a clear rather than a draw, so drop the last
  // draw's blending and keep IsTransferValueConverted7e3And8888 bit-exact.
  std::memset(last_update_blend_reading_color_rts_, 0,
              sizeof(last_update_blend_reading_color_rts_));

  ResolveClearPlan plan;
  if (!GetHostRenderTargetsResolveClearPlan(resolve_info, plan)) {
    return false;
  }
  const Transfer::Rectangle& clear_rectangle = plan.clear_rectangle;
  uint32_t depth_clear_length_tiles = plan.depth_clear_length_tiles;
  uint32_t color_clear_length_tiles = plan.color_clear_length_tiles;
  RenderTargetKey depth_render_target_key;
  RenderTarget* depth_render_target = nullptr;
  if (depth_clear_length_tiles) {
    depth_render_target_key = plan.depth_render_target_key;
    depth_render_target = GetOrCreateRenderTarget(depth_render_target_key);
    if (!depth_render_target) {
      // Failed to create the depth render target, don't clear it.
      depth_render_target_key = RenderTargetKey();
      depth_clear_length_tiles = 0;
    }
  }
  RenderTargetKey color_render_target_key;
  RenderTarget* color_render_target = nullptr;
  if (color_clear_length_tiles) {
    color_render_target_key = plan.color_render_target_key;
    color_render_target = GetOrCreateRenderTarget(color_render_target_key);
    if (!color_render_target) {
      // Failed to create the color render target, don't clear it.
      color_render_target_key = RenderTargetKey();
      color_clear_length_tiles = 0;
    }
  }
  if (!depth_clear_length_tiles && !color_clear_length_tiles) {
    // Complete overlap, or failed to create all the render targets.
    return false;
  }

  clear_rectangle_out = clear_rectangle;
  depth_render_target_out = depth_render_target;
  depth_transfers_out.clear();
  if (depth_render_target) {
    ChangeOwnership(
        depth_render_target_key, plan.depth_clear_start_tiles_base_relative,
        depth_clear_length_tiles, &depth_transfers_out, &clear_rectangle);
  }
  color_render_target_out = color_render_target;
  color_transfers_out.clear();
  if (color_render_target) {
    ChangeOwnership(
        color_render_target_key, plan.color_clear_start_tiles_base_relative,
        color_clear_length_tiles, &color_transfers_out, &clear_rectangle);
  }
  return true;
}

bool RenderTargetCache::InitializeTraceSubmitDownloads() {
  if (IsDrawResolutionScaled()) {
    // Scaled EDRAM has no 1:1 mapping to a guest snapshot.
    return false;
  }
  if (GetPath() == Path::kHostRenderTargets) {
    // The dump reads the EDRAM's rows of every owner.
    MaterializeStripMergeTwins("the EDRAM snapshot");
    DumpAllRenderTargetsToEdram();
  }
  return BeginEdramSnapshotReadback();
}

void RenderTargetCache::InitializeTraceCompleteDownloads() {
  const void* snapshot = MapEdramSnapshotReadback();
  if (snapshot) {
    assert_not_null(trace_writer_);
    trace_writer_->WriteEdramSnapshot(snapshot, edram_size_bytes());
  } else {
    XELOGE("Failed to map the EDRAM snapshot readback for frame tracing");
  }
  EndEdramSnapshotReadback();
}

bool RenderTargetCache::WriteEdramSnapshotToFile(
    const std::filesystem::path& path) {
  const void* snapshot = MapEdramSnapshotReadback();
  bool written = false;
  if (snapshot) {
    FILE* file = xe::filesystem::OpenFile(path, "wb");
    if (file) {
      written =
          fwrite(snapshot, 1, edram_size_bytes(), file) == edram_size_bytes();
      fclose(file);
    }
  }
  if (!written) {
    XELOGE("Failed to write the EDRAM snapshot to {}",
           xe::strip_pii(xe::path_to_utf8(path)));
  }
  EndEdramSnapshotReadback();
  return written;
}

RenderTargetCache::RenderTarget*
RenderTargetCache::PrepareFullEdram1280xRenderTargetForSnapshotRestoration(
    xenos::ColorRenderTargetFormat color_format) {
  assert_true(GetPath() == Path::kHostRenderTargets);
  constexpr uint32_t kPitchTilesAt32bpp = 16;
  constexpr uint32_t kWidth =
      kPitchTilesAt32bpp * xenos::kEdramTileWidthSamples;
  if (kWidth * draw_resolution_scale_x() > GetMaxRenderTargetWidth()) {
    return nullptr;
  }
  // Same render target height is used for 32bpp and 64bpp to allow mixing them.
  constexpr uint32_t kHeightTileRows =
      xenos::kEdramTileCount / kPitchTilesAt32bpp;
  static_assert(
      kPitchTilesAt32bpp * kHeightTileRows == xenos::kEdramTileCount,
      "Using width of the render target for EDRAM snapshot restoration that is "
      "expected to result in the last row being fully utilized.");
  constexpr uint32_t kHeight = kHeightTileRows * xenos::kEdramTileHeightSamples;
  static_assert(
      kHeight <= xenos::kTexture2DCubeMaxWidthHeight,
      "Using width of the render target for EDRAM snapshot restoration that is "
      "expect to fully cover the EDRAM without exceeding the maximum guest "
      "render target height.");
  if (kHeight * draw_resolution_scale_y() > GetMaxRenderTargetHeight()) {
    return nullptr;
  }
  RenderTargetKey render_target_key;
  render_target_key.pitch_tiles_at_32bpp = kPitchTilesAt32bpp;
  render_target_key.resource_format =
      uint32_t(GetColorResourceFormat(color_format));
  RenderTarget* render_target = GetOrCreateRenderTarget(render_target_key);
  if (!render_target) {
    return nullptr;
  }
  // Change ownership, but don't transfer the contents - they will be replaced
  // anyway.
  ++ownership_changes_;
  ownership_ranges_.clear();
  ownership_ranges_.emplace(
      std::piecewise_construct, std::forward_as_tuple(uint32_t(0)),
      std::forward_as_tuple(uint32_t(xenos::kEdramTileCount), render_target_key,
                            RenderTargetKey(), RenderTargetKey()));
  // TODO(xenios-jp): Restore the rest of a snapshot of the extended EDRAM, a
  // render target is only as tall as the EDRAM of the console.
  if (edram_tile_count_ > xenos::kEdramTileCount) {
    ownership_ranges_.emplace(
        std::piecewise_construct,
        std::forward_as_tuple(uint32_t(xenos::kEdramTileCount)),
        std::forward_as_tuple(edram_tile_count_, RenderTargetKey(),
                              RenderTargetKey(), RenderTargetKey()));
  }
  return render_target;
}

void RenderTargetCache::PixelShaderInterlockFullEdramBarrierPlaced() {
  assert_true(GetPath() == Path::kPixelShaderInterlock);
  interlock_last_window_offset_ = UINT32_MAX;
  ++ownership_changes_;
  // Clear ownership - any overlap of data written before the barrier is safe.
  OwnershipRange empty_range(edram_tile_count_, RenderTargetKey(),
                             RenderTargetKey(), RenderTargetKey());
  if (ownership_ranges_.size() == 1) {
    // Do not reallocate map elements if not needed (either nothing drawn since
    // the last barrier, or all of the EDRAM is owned by one render target).
    // The ownership map contains no gaps - the first element should always be
    // at 0.
    assert_true(!ownership_ranges_.begin()->first);
    OwnershipRange& all_edram_range = ownership_ranges_.begin()->second;
    assert_true(all_edram_range.end_tiles == edram_tile_count_);
    all_edram_range = empty_range;
    return;
  }
  ownership_ranges_.clear();
  ownership_ranges_.emplace(0, empty_range);
}

RenderTargetCache::RenderTarget* RenderTargetCache::GetOrCreateRenderTarget(
    RenderTargetKey key, bool allow_reuse) {
  assert_true(GetPath() == Path::kHostRenderTargets);
  auto it_rt = render_targets_.find(key);
  RenderTarget* render_target;
  RenderTarget* reused_render_target = nullptr;
  if (it_rt != render_targets_.end()) {
    render_target = it_rt->second;
  } else if (allow_reuse &&
             (reused_render_target = ReuseRenderTarget(key)) != nullptr) {
    render_target = reused_render_target;
    render_targets_.emplace(key, render_target);
  } else {
    render_target = CreateRenderTarget(key);
    uint32_t width = key.GetWidth();
    uint32_t height =
        GetRenderTargetHeight(key.pitch_tiles_at_32bpp, key.msaa_samples);
    if (render_target) {
      XELOGGPU(
          "Created a {}x{} {}xMSAA {} render target with guest format {} at "
          "EDRAM base {}",
          width, height, uint32_t(1) << uint32_t(key.msaa_samples),
          key.is_depth ? "depth" : "color", key.resource_format,
          key.base_tiles);
    } else {
      XELOGE(
          "Failed to create a {}x{} {}xMSAA {} render target with guest format "
          "{} at EDRAM base {}",
          width, height, uint32_t(1) << uint32_t(key.msaa_samples),
          key.is_depth ? "depth" : "color", key.resource_format,
          key.base_tiles);
    }
    // Insert even if failed to create, not to try to create again.
    render_targets_.emplace(key, render_target);
  }
  if (render_target) {
    render_target->SetLastUseFrame(render_target_use_frame_);
  }
  return render_target;
}

RenderTargetCache::RenderTarget* RenderTargetCache::ReuseRenderTarget(
    RenderTargetKey key) {
  // The host size and format don't depend on the base.
  auto GetShape = [](RenderTargetKey shape_key) {
    shape_key.base_tiles = 0;
    shape_key.next_period = 0;
    return shape_key;
  };
  RenderTargetKey shape = GetShape(key);
  bool owners_gathered = false;
  auto it_reuse = render_targets_.end();
  for (auto it = render_targets_.begin(); it != render_targets_.end(); ++it) {
    const RenderTarget* render_target = it->second;
    if (!render_target || GetShape(it->first) != shape ||
        render_target_use_frame_ - render_target->last_use_frame() <
            kRenderTargetReuseUnusedFrames ||
        (it_reuse != render_targets_.end() &&
         it_reuse->second->last_use_frame() <=
             render_target->last_use_frame())) {
      continue;
    }
    bool used_by_last_update = false;
    for (uint32_t i = 0; i < 1 + xenos::kMaxColorRenderTargets; ++i) {
      if (last_update_used_render_targets_[i] == render_target ||
          last_update_accumulated_render_targets_[i] == render_target) {
        used_by_last_update = true;
        break;
      }
    }
    if (used_by_last_update) {
      continue;
    }
    if (!owners_gathered) {
      owners_gathered = true;
      reuse_owners_.clear();
      ForEachEdramOwner(
          [this](RenderTargetKey owner) { reuse_owners_.push_back(owner); });
    }
    if (std::find(reuse_owners_.cbegin(), reuse_owners_.cend(), it->first) !=
            reuse_owners_.cend() ||
        !CanReuseRenderTarget(*render_target)) {
      continue;
    }
    it_reuse = it;
  }
  if (it_reuse == render_targets_.end()) {
    return nullptr;
  }
  RenderTarget* render_target = it_reuse->second;
  RenderTargetKey old_key = it_reuse->first;
  render_targets_.erase(it_reuse);
  render_target->SetKey(key);
  XELOGGPU("Reusing render target {} as {}", old_key.GetDebugName(),
           key.GetDebugName());
  RenderTargetReused(*render_target, old_key);
  return render_target;
}

bool RenderTargetCache::IsTransferValueConverted7e3And8888(
    RenderTargetKey source, RenderTargetKey dest) const {
  // Matched in-place reuse only.
  if (!cvars::value_convert_7e3_8888_reuse || source.is_depth ||
      dest.is_depth || source.base_tiles != dest.base_tiles ||
      source.pitch_tiles_at_32bpp != dest.pitch_tiles_at_32bpp ||
      source.msaa_samples != dest.msaa_samples) {
    return false;
  }
  // 7e3 to plain 8_8_8_8 only. The reverse, and a gamma dest wherever its
  // resource format is distinct, stay bit-exact.
  if (xenos::GetStorageColorFormat(source.GetColorFormat()) !=
          xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT ||
      dest.GetColorFormat() != xenos::ColorRenderTargetFormat::k_8_8_8_8) {
    return false;
  }
  // Only if the draw blends over the dest, so the bytes are actually read.
  // Matching the whole key, as the blending of a slot that isn't drawn to
  // says nothing about this dest.
  for (RenderTargetKey blend_reading_rt :
       last_update_blend_reading_color_rts_) {
    if (blend_reading_rt == dest) {
      return true;
    }
  }
  return false;
}

void RenderTargetCache::LogTransfers(
    uint32_t render_target_count, RenderTarget* const* render_targets,
    const std::vector<Transfer>* render_target_transfers,
    const Transfer::Rectangle* resolve_clear_rectangle) const {
  if (!cvars::log_transfers) {
    return;
  }
  if (resolve_clear_rectangle) {
    XELOGI("log_transfers: resolve clear {}x{} at {},{}",
           resolve_clear_rectangle->width_pixels,
           resolve_clear_rectangle->height_pixels,
           resolve_clear_rectangle->x_pixels,
           resolve_clear_rectangle->y_pixels);
  }
  for (uint32_t i = 0; i < render_target_count; ++i) {
    const RenderTarget* dest = render_targets[i];
    if (!dest) {
      continue;
    }
    std::string dest_name = dest->key().GetDebugName();
    for (const Transfer& transfer : render_target_transfers[i]) {
      std::string host_depth_name;
      if (transfer.host_depth_source) {
        host_depth_name = ", host depth from " +
                          transfer.host_depth_source->key().GetDebugName();
      }
      XELOGI("log_transfers: slot {}, {} <= {}, tiles [{}, {}){}", i, dest_name,
             transfer.source->key().GetDebugName(), transfer.start_tiles,
             transfer.end_tiles, host_depth_name);
    }
  }
}

bool RenderTargetCache::WouldOwnershipChangeRequireTransfers(
    RenderTargetKey dest, uint32_t start_tiles_base_relative,
    uint32_t length_tiles) const {
  // The tile count with length 0 is fine if both the start and the end are
  // clamped to the tile count.
  assert_true(start_tiles_base_relative <=
              (edram_tile_count_ - uint32_t(length_tiles != 0)));
  assert_true(length_tiles <= edram_tile_count_);
  if (length_tiles == 0) {
    return false;
  }
  bool host_depth_encoding_different =
      dest.is_depth && GetPath() == Path::kHostRenderTargets &&
      IsHostDepthEncodingDifferent(dest.GetDepthFormat());
  auto would_require_transfers_in_extent = [&](uint32_t extent_start,
                                               uint32_t extent_end) -> bool {
    // The map contains consecutive ranges, merged if the adjacent ones are the
    // same. Find the range starting at >= the start. A portion of the range
    // preceding it may be intersecting the render target's range (or even fully
    // contain it).
    auto it = ownership_ranges_.lower_bound(extent_start);
    if (it != ownership_ranges_.begin()) {
      auto it_pre = std::prev(it);
      if (it_pre->second.end_tiles > extent_start) {
        it = it_pre;
      }
    }
    for (; it != ownership_ranges_.end(); ++it) {
      if (it->first >= extent_end) {
        // Outside the touched extent already.
        break;
      }
      if (it->second.IsOwnedBy(dest, host_depth_encoding_different)) {
        // Already owned by the needed render target - no need to transfer
        // anything.
        continue;
      }
      RenderTargetKey transfer_source = it->second.render_target;
      // Only perform the transfer when actually changing the latest owner, not
      // just the latest host depth owner - the transfer source is expected to
      // be different than the destination.
      if (!transfer_source.IsEmpty() && transfer_source != dest) {
        return true;
      }
    }
    return false;
  };
  // start_tiles_base_relative may already be in the next period - wrap the
  // start tile index to use the same code as if that was not the case.
  uint32_t start_tiles =
      (dest.base_tiles + start_tiles_base_relative) & (edram_tile_count_ - 1);
  uint32_t end_tiles = start_tiles + length_tiles;
  if (would_require_transfers_in_extent(
          start_tiles, std::min(end_tiles, edram_tile_count_))) {
    return true;
  }
  if (end_tiles > edram_tile_count_) {
    // The check extent goes to the next EDRAM addressing period.
    if (would_require_transfers_in_extent(
            0, std::min(end_tiles & (edram_tile_count_ - 1), start_tiles))) {
      return true;
    }
  }
  return false;
}

bool RenderTargetCache::IsHostDepthCurrent(RenderTargetKey depth_target,
                                           uint32_t start_tiles_base_relative,
                                           uint32_t length_tiles) const {
  assert_true(GetPath() == Path::kHostRenderTargets);
  assert_true(depth_target.is_depth);
  assert_true(length_tiles <= edram_tile_count_);
  if (!length_tiles) {
    return true;
  }
  auto is_current_in_extent = [&](uint32_t extent_start,
                                  uint32_t extent_end) -> bool {
    auto it = ownership_ranges_.lower_bound(extent_start);
    if (it != ownership_ranges_.cbegin()) {
      auto it_pre = std::prev(it);
      if (it_pre->second.end_tiles > extent_start) {
        it = it_pre;
      }
    }
    for (; it != ownership_ranges_.cend() && it->first < extent_end; ++it) {
      // Empty and invalidated ranges are stale too.
      if (it->second.depth_bits_target != depth_target) {
        return false;
      }
    }
    return true;
  };
  uint32_t start_tiles = (depth_target.base_tiles + start_tiles_base_relative) &
                         (edram_tile_count_ - 1);
  uint32_t end_tiles = start_tiles + length_tiles;
  if (!is_current_in_extent(start_tiles,
                            std::min(end_tiles, edram_tile_count_))) {
    return false;
  }
  return end_tiles <= edram_tile_count_ ||
         is_current_in_extent(0, end_tiles & (edram_tile_count_ - 1));
}

bool RenderTargetCache::IsRenderTargetOwnershipFullyCoveredByTransfer(
    RenderTargetKey key, uint32_t transfer_start_tiles,
    uint32_t transfer_end_tiles) const {
  if (key.IsEmpty() || transfer_start_tiles >= transfer_end_tiles ||
      transfer_end_tiles > edram_tile_count_) {
    return false;
  }
  bool has_owned_tiles = false;
  for (const auto& ownership_range_pair : ownership_ranges_) {
    const OwnershipRange& range = ownership_range_pair.second;
    if (range.render_target != key && range.depth_bits_target != key &&
        range.host_depth_render_target_unorm24 != key &&
        range.host_depth_render_target_float24 != key) {
      continue;
    }
    has_owned_tiles = true;
    if (ownership_range_pair.first < transfer_start_tiles ||
        range.end_tiles > transfer_end_tiles) {
      return false;
    }
  }
  return has_owned_tiles;
}

void RenderTargetCache::ChangeOwnership(
    RenderTargetKey dest, uint32_t start_tiles_base_relative,
    uint32_t length_tiles, std::vector<Transfer>* transfers_append_out,
    const Transfer::Rectangle* resolve_clear_cutout, bool keep_depth_bits) {
  // edram_tile_count_ with length 0 is fine if both the start and the end
  // are clamped to edram_tile_count_.
  assert_true(start_tiles_base_relative <=
              (edram_tile_count_ - uint32_t(length_tiles != 0)));
  assert_true(length_tiles <= edram_tile_count_);
  if (length_tiles == 0) {
    return;
  }
  // Native scale render targets are kept out of host depth tracking entirely
  // so the host depth buffer region only ever holds data at the global scale
  // and transfers never read host depth across scale classes. Ranges keep
  // their old scaled host owners, which is fine. Host depth is only used where
  // it still round trips to guest depth. Sub threshold depth just loses
  // float32 precision on round trips anyways.
  bool host_depth_encoding_different =
      dest.is_depth && !dest.scale_native &&
      GetPath() == Path::kHostRenderTargets &&
      IsHostDepthEncodingDifferent(dest.GetDepthFormat());
  // Depth targets and ordinary color writes replace the tracked depth bits.
  bool dest_writes_depth_bits = GetPath() == Path::kHostRenderTargets &&
                                (dest.is_depth || !keep_depth_bits);
  // Split even an already-owned range if its depth bits must be refreshed.
  auto is_claim_needed = [&](const OwnershipRange& range) -> bool {
    if (!range.IsOwnedBy(dest, host_depth_encoding_different)) {
      return true;
    }
    return dest_writes_depth_bits && range.depth_bits_target != dest;
  };
  auto change_ownership_in_extent = [&](uint32_t extent_start,
                                        uint32_t extent_end) {
    // The map contains consecutive ranges, merged if the adjacent ones are the
    // same. Find the range starting at >= the start. A portion of the range
    // preceding it may be intersecting the render target's range (or even fully
    // contain it) - split it into the untouched head and the claimed tail if
    // needed.
    auto it = ownership_ranges_.lower_bound(extent_start);
    if (it != ownership_ranges_.begin()) {
      auto it_pre = std::prev(it);
      if (it_pre->second.end_tiles > extent_start &&
          is_claim_needed(it_pre->second)) {
        // Different render target overlapping the range - split the head.
        ownership_ranges_.emplace_hint(it, extent_start, it_pre->second);
        it_pre->second.end_tiles = extent_start;
        // Let the next loop do the transfer and needed merging and splitting
        // starting from the added tail.
        it = std::next(it_pre);
      }
    }
    while (it != ownership_ranges_.end()) {
      if (it->first >= extent_end) {
        // Outside the touched extent already.
        break;
      }
      if (!is_claim_needed(it->second)) {
        // Already owned by the needed render target - no need to transfer
        // anything.
        ++it;
        continue;
      }
      // Take over the current range. Handle the tail - may be outside the range
      // (split in this case) or within it.
      if (it->second.end_tiles > extent_end) {
        // Split the tail.
        ownership_ranges_.emplace_hint(std::next(it), extent_end, it->second);
        it->second.end_tiles = extent_end;
      }
      if (transfers_append_out) {
        RenderTargetKey transfer_source = it->second.render_target;
        // Only perform the copying when actually changing the latest owner, not
        // just the latest host depth owner - the transfer source is expected to
        // be different than the destination.
        if (!transfer_source.IsEmpty() && transfer_source != dest) {
          uint32_t transfer_end_tiles =
              std::min(it->second.end_tiles, extent_end);
          if (!resolve_clear_cutout ||
              GetRangeRectangles(it->first, transfer_end_tiles, dest,
                                 dest.Is64bpp(), nullptr,
                                 resolve_clear_cutout)) {
            RenderTargetKey transfer_host_depth_source =
                host_depth_encoding_different
                    ? it->second.GetHostDepthRenderTarget(dest.GetDepthFormat())
                    : RenderTargetKey();
            if (transfer_host_depth_source == transfer_source) {
              // Same render target, don't provide a separate host depth source.
              transfer_host_depth_source = RenderTargetKey();
            }
            // A strip-merged render target of an ended session holds the
            // EDRAM in one band, or in two by row (EndStripMerge): one
            // transfer per band.
            const StripMergePending* transfer_pending =
                GetStripMergePending(transfer_source);
            if (!transfer_pending && !transfer_host_depth_source.IsEmpty()) {
              transfer_pending =
                  GetStripMergePending(transfer_host_depth_source);
            }
            StripMergePendingPiece transfer_pieces[kMaxStripMergePendingPieces];
            uint32_t transfer_piece_count = 1;
            if (transfer_pending) {
              transfer_piece_count = GetStripMergePendingPieces(
                  *transfer_pending, it->first, transfer_end_tiles,
                  transfer_pieces);
            } else {
              transfer_pieces[0] = {it->first, transfer_end_tiles, 0};
            }
            if (!dest.strip_merged && transfer_piece_count == 1 &&
                !transfers_append_out->empty() &&
                transfers_append_out->back().source_band_shift ==
                    int8_t(transfer_pieces[0].band) &&
                transfers_append_out->back().end_tiles == it->first &&
                transfers_append_out->back().source->key() == transfer_source &&
                ((transfers_append_out->back().host_depth_source == nullptr) ==
                 transfer_host_depth_source.IsEmpty()) &&
                (transfer_host_depth_source.IsEmpty() ||
                 transfers_append_out->back().host_depth_source->key() ==
                     transfer_host_depth_source)) {
              // Extend the last transfer if, for example, transferring color,
              // but host depth is different.
              transfers_append_out->back().end_tiles = transfer_end_tiles;
            } else {
              auto transfer_source_rt_it =
                  render_targets_.find(transfer_source);
              if (transfer_source_rt_it != render_targets_.end()) {
                assert_not_null(transfer_source_rt_it->second);
                auto transfer_host_depth_source_rt_it =
                    !transfer_host_depth_source.IsEmpty()
                        ? render_targets_.find(transfer_host_depth_source)
                        : render_targets_.end();
                if (transfer_host_depth_source.IsEmpty() ||
                    transfer_host_depth_source_rt_it != render_targets_.end()) {
                  assert_false(transfer_host_depth_source_rt_it !=
                                   render_targets_.end() &&
                               !transfer_host_depth_source_rt_it->second);
                  RenderTarget* transfer_host_depth_source_rt =
                      transfer_host_depth_source_rt_it != render_targets_.end()
                          ? transfer_host_depth_source_rt_it->second
                          : nullptr;
                  if (dest.strip_merged) {
                    AppendStripMergeTransfers(*transfers_append_out, it->first,
                                              transfer_end_tiles, dest,
                                              transfer_source_rt_it->second,
                                              transfer_host_depth_source_rt);
                  } else {
                    for (uint32_t piece_index = 0;
                         piece_index < transfer_piece_count; ++piece_index) {
                      const StripMergePendingPiece& piece =
                          transfer_pieces[piece_index];
                      Transfer& transfer = transfers_append_out->emplace_back(
                          piece.start_tiles, piece.end_tiles,
                          transfer_source_rt_it->second,
                          transfer_host_depth_source_rt);
                      transfer.source_band_shift = int8_t(piece.band);
                    }
                  }
                }
              }
            }
          }
        }
      }
      // Claim the current range.
      ++ownership_changes_;
      it->second.render_target = dest;
      if (dest_writes_depth_bits) {
        it->second.depth_bits_target = dest;
      }
      if (host_depth_encoding_different) {
        it->second.GetHostDepthRenderTarget(dest.GetDepthFormat()) = dest;
      }
      // Check if can merge with the next range after claiming.
      std::map<uint32_t, OwnershipRange>::iterator it_next;
      if (it != ownership_ranges_.end()) {
        it_next = std::next(it);
        if (it_next != ownership_ranges_.end() &&
            it_next->second.AreOwnersSame(it->second)) {
          // Merge with the next range.
          it->second.end_tiles = it_next->second.end_tiles;
          auto it_after = std::next(it_next);
          ownership_ranges_.erase(it_next);
          it_next = it_after;
        }
      } else {
        it_next = ownership_ranges_.end();
      }
      // Check if can merge with the previous range after claiming and merging
      // with the next (thus obtaining the correct end pointer).
      if (it != ownership_ranges_.begin()) {
        auto it_prev = std::prev(it);
        if (it_prev->second.AreOwnersSame(it->second)) {
          it_prev->second.end_tiles = it->second.end_tiles;
          ownership_ranges_.erase(it);
        }
      }
      it = it_next;
    }
  };
  // start_tiles_base_relative may already be in the next period - wrap the
  // start tile index to use the same code as if that was not the case.
  uint32_t start_tiles =
      (dest.base_tiles + start_tiles_base_relative) & (edram_tile_count_ - 1);
  uint32_t end_tiles = start_tiles + length_tiles;
  if (!strip_merge_pending_.empty() && transfers_append_out) {
    // A transfer reads a strip-merged render target of an ended session in the
    // band holding the EDRAM, but with one band shift for its source and its
    // host depth source. Where those would need different ones, the ended
    // session's one moves into its twin first, before anything here is
    // gathered.
    std::vector<RenderTargetKey> twins_needed;
    auto need_twin = [&](RenderTargetKey key) {
      if (std::find(twins_needed.cbegin(), twins_needed.cend(), key) ==
          twins_needed.cend()) {
        twins_needed.push_back(key);
      }
    };
    auto check_extent = [&](uint32_t extent_start, uint32_t extent_end) {
      ForEachOwnershipRangeInExtent(
          extent_start, extent_end, [&](uint32_t, const OwnershipRange& range) {
            RenderTargetKey source = range.render_target;
            if (!is_claim_needed(range) || source.IsEmpty() || source == dest) {
              return true;
            }
            RenderTargetKey host_depth_source =
                host_depth_encoding_different
                    ? range.GetHostDepthRenderTarget(dest.GetDepthFormat())
                    : RenderTargetKey();
            if (host_depth_source == source) {
              host_depth_source = RenderTargetKey();
            }
            const StripMergePending* source_pending =
                GetStripMergePending(source);
            const StripMergePending* host_depth_pending =
                host_depth_source.IsEmpty()
                    ? nullptr
                    : GetStripMergePending(host_depth_source);
            int32_t source_band =
                source_pending ? int32_t(source_pending->band) : -1;
            int32_t host_depth_band =
                host_depth_pending ? int32_t(host_depth_pending->band) : -1;
            bool source_active = source.strip_merged && source_band < 0;
            bool host_depth_active =
                host_depth_source.strip_merged && host_depth_band < 0;
            if (host_depth_band >= 0 &&
                (source_active ||
                 (source_band >= 0 &&
                  !AreStripMergePendingBandsSame(*source_pending,
                                                 *host_depth_pending)))) {
              need_twin(host_depth_source);
            } else if (source_band >= 0 && host_depth_active) {
              need_twin(source);
            }
            return true;
          });
    };
    check_extent(start_tiles, std::min(end_tiles, edram_tile_count_));
    if (end_tiles > edram_tile_count_) {
      check_extent(0,
                   std::min(end_tiles & (edram_tile_count_ - 1), start_tiles));
    }
    // Never drawn to (BeginStripMerge), but not to read its own old bands.
    if (GetStripMergePendingBand(dest) >= 0) {
      need_twin(dest);
    }
    for (RenderTargetKey key : twins_needed) {
      MaterializeStripMergeTwin(key, "a transfer");
    }
  }
  change_ownership_in_extent(start_tiles,
                             std::min(end_tiles, edram_tile_count_));
  if (end_tiles > edram_tile_count_) {
    // The ownership change extent goes to the next EDRAM addressing period.
    change_ownership_in_extent(
        0, std::min(end_tiles & (edram_tile_count_ - 1), start_tiles));
  }
  if (strip_merge_active_ && !strip_merge_carries_.empty() &&
      !(strip_merge_keep_carries_ && !dest.strip_merged)) {
    ConsumeStripMergeCarries(dest, start_tiles,
                             std::min(end_tiles, edram_tile_count_),
                             resolve_clear_cutout);
    if (end_tiles > edram_tile_count_) {
      ConsumeStripMergeCarries(
          dest, 0, std::min(end_tiles & (edram_tile_count_ - 1), start_tiles),
          resolve_clear_cutout);
    }
  }
}

}  // namespace gpu
}  // namespace xe
