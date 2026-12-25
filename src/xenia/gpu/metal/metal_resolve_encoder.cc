/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/metal/metal_resolve_encoder.h"
#include "xenia/gpu/metal/deferred_resolve.h"

#include <dispatch/dispatch.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "xenia/base/assert.h"
#include "xenia/base/logging.h"
#include "xenia/base/math.h"
#include "xenia/base/profiling.h"
#include "xenia/gpu/edram_dump_shader.h"
#include "xenia/gpu/metal/metal_buffer_hazards.h"
#include "xenia/gpu/metal/metal_command_processor.h"
#include "xenia/gpu/metal/metal_render_target_cache.h"
#include "xenia/gpu/metal/metal_shared_memory.h"
#include "xenia/gpu/metal/metal_texture_cache.h"
#include "xenia/gpu/metal/metal_transfer_encoder.h"
#include "xenia/gpu/metal/metal_util.h"
#include "xenia/gpu/shaders/bytecode/metal/metal_tile_resolve_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_fast_32bpp_1x2xmsaa_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_fast_32bpp_1x2xmsaa_scaled_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_fast_32bpp_4xmsaa_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_fast_32bpp_4xmsaa_scaled_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_fast_64bpp_1x2xmsaa_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_fast_64bpp_1x2xmsaa_scaled_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_fast_64bpp_4xmsaa_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_fast_64bpp_4xmsaa_scaled_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_from_rt_128bpp_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_from_rt_16bpp_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_from_rt_16bpp_refresh_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_from_rt_32bpp_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_from_rt_32bpp_refresh_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_from_rt_64bpp_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_from_rt_64bpp_refresh_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_from_rt_8bpp_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_from_rt_8bpp_refresh_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_from_rt_fast_32bpp_1x2xmsaa_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_from_rt_fast_32bpp_4xmsaa_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_from_rt_fast_64bpp_1x2xmsaa_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_from_rt_fast_64bpp_4xmsaa_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_full_128bpp_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_full_128bpp_scaled_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_full_16bpp_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_full_16bpp_scaled_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_full_32bpp_1x_direct_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_full_32bpp_1x_direct_refresh_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_full_32bpp_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_full_32bpp_rgb10_4x_direct_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_full_32bpp_rgb10_4x_direct_refresh_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_full_32bpp_rgb10f_1x_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_full_32bpp_rgb10f_1x_direct_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_full_32bpp_rgb10f_1x_direct_refresh_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_full_32bpp_rgb10f_rgba8_2x_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_full_32bpp_rgba8_2x_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_full_32bpp_rgba8_4x_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_full_32bpp_scaled_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_full_64bpp_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_full_64bpp_rgb10f_as_rgba16_rgba16f_1x_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_full_64bpp_rgb10f_rgba16_1x_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_full_64bpp_rgb10f_rgba16_1x_direct_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_full_64bpp_rgb10f_rgba16_1x_direct_refresh_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_full_64bpp_rgb10f_rgba16_4x_1x_direct_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_full_64bpp_rgb10f_rgba16_4x_1x_direct_refresh_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_full_64bpp_rgb10f_rgba16_msaa_direct_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_full_64bpp_rgb10f_rgba16_msaa_direct_refresh_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_full_64bpp_rgb10f_rgba16f_1x_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_full_64bpp_rgba16_1x_direct_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_full_64bpp_rgba16_1x_direct_refresh_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_full_64bpp_scaled_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_full_8bpp_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_full_8bpp_scaled_cs.h"
#include "xenia/gpu/xenos.h"

namespace xe {
namespace gpu {
namespace metal {

namespace {

constexpr uint32_t kInternalComputeSliceAlignment = 256;

// The parts of the resolve copy constants that pick a copy specialized for one
// format combination: the source format, sample count and depth bits of the
// EDRAM info, the destination format and number of the destination info, and
// the sample selection.
struct ResolveCopyKey {
  uint32_t edram;
  uint32_t dest;
  uint32_t sample;
};

// The value of ResolveCopyKey::edram for a color source.
constexpr uint32_t kResolveKeyMsaaShift = xenos::kEdramPitchTilesBits;
constexpr uint32_t kResolveKeyIsDepthShift =
    kResolveKeyMsaaShift + xenos::kMsaaSamplesBits;
constexpr uint32_t kResolveKeyFormatShift =
    kResolveKeyIsDepthShift + 1 + xenos::kEdramBaseTilesBits;
constexpr uint32_t kResolveKeyIs64bppShift =
    kResolveKeyFormatShift + xenos::kRenderTargetFormatBits;
using Format = xenos::ColorRenderTargetFormat;
using Samples = xenos::MsaaSamples;
constexpr uint32_t EdramKey(Format format, Samples samples = Samples::k1X) {
  return (uint32_t(samples) << kResolveKeyMsaaShift) |
         (uint32_t(format) << kResolveKeyFormatShift) |
         (uint32_t(xenos::IsColorRenderTargetFormat64bpp(format))
          << kResolveKeyIs64bppShift);
}
constexpr uint32_t kResolveKeyEdramMask =
    (((uint32_t(1) << xenos::kMsaaSamplesBits) - 1) << kResolveKeyMsaaShift) |
    (uint32_t(1) << kResolveKeyIsDepthShift) |
    (((uint32_t(1) << xenos::kRenderTargetFormatBits) - 1)
     << kResolveKeyFormatShift) |
    (uint32_t(1) << kResolveKeyIs64bppShift);

ResolveCopyKey GetResolveCopyKey(
    const draw_util::ResolveCopyShaderConstants& constants) {
  const auto& dest_relative = constants.dest_relative;
  return {dest_relative.edram_info.packed & kResolveKeyEdramMask,
          dest_relative.dest_info.value & 0x0000FF80u,
          (dest_relative.dest_coordinate_info.packed >> 28) & 7u};
}

// Copies with a resolve shader specialized for them. The shaders only admit
// non-gamma source formats, so the gamma decoding bit that GetResolveInfo sets
// for all color resolves makes no difference to them.
const struct ResolveSpecialization {
  draw_util::ResolveCopyShaderIndex copy_shader;
  ResolveCopyKey key;
  const uint8_t* metallib;
  size_t metallib_size;
  const char* name;
} kResolveSpecializations[] = {
    // 8_8_8_8, averaging four samples, to 8_8_8_8.
    {draw_util::ResolveCopyShaderIndex::kFull32bpp,
     {EdramKey(Format::k_8_8_8_8, Samples::k4X), 6u << 7, 6},
     resolve_full_32bpp_rgba8_4x_cs_metallib,
     sizeof(resolve_full_32bpp_rgba8_4x_cs_metallib),
     "resolve_full_32bpp_rgba8_4x"},
    // 8_8_8_8, averaging two samples, to 8_8_8_8.
    {draw_util::ResolveCopyShaderIndex::kFull32bpp,
     {EdramKey(Format::k_8_8_8_8, Samples::k2X), 6u << 7, 4},
     resolve_full_32bpp_rgba8_2x_cs_metallib,
     sizeof(resolve_full_32bpp_rgba8_2x_cs_metallib),
     "resolve_full_32bpp_rgba8_2x"},
    // 2_10_10_10_FLOAT, averaging two samples, to 8_8_8_8.
    {draw_util::ResolveCopyShaderIndex::kFull32bpp,
     {EdramKey(Format::k_2_10_10_10_FLOAT, Samples::k2X), 6u << 7, 4},
     resolve_full_32bpp_rgb10f_rgba8_2x_cs_metallib,
     sizeof(resolve_full_32bpp_rgb10f_rgba8_2x_cs_metallib),
     "resolve_full_32bpp_rgb10f_rgba8_2x"},
    // 2_10_10_10_FLOAT_AS_16_16_16_16, one sample, to 2_10_10_10.
    {draw_util::ResolveCopyShaderIndex::kFull32bpp,
     {EdramKey(Format::k_2_10_10_10_FLOAT_AS_16_16_16_16), 7u << 7, 0},
     resolve_full_32bpp_rgb10f_1x_cs_metallib,
     sizeof(resolve_full_32bpp_rgb10f_1x_cs_metallib),
     "resolve_full_32bpp_rgb10f_1x"},
    // 2_10_10_10_FLOAT, one sample, to 16_16_16_16_FLOAT.
    {draw_util::ResolveCopyShaderIndex::kFull64bpp,
     {EdramKey(Format::k_2_10_10_10_FLOAT), 0x0000F000u, 0},
     resolve_full_64bpp_rgb10f_rgba16f_1x_cs_metallib,
     sizeof(resolve_full_64bpp_rgb10f_rgba16f_1x_cs_metallib),
     "resolve_full_64bpp_rgb10f_rgba16f_1x"},
    // 2_10_10_10_FLOAT, one sample, to 16_16_16_16.
    {draw_util::ResolveCopyShaderIndex::kFull64bpp,
     {EdramKey(Format::k_2_10_10_10_FLOAT), 0x00000D00u, 0},
     resolve_full_64bpp_rgb10f_rgba16_1x_cs_metallib,
     sizeof(resolve_full_64bpp_rgb10f_rgba16_1x_cs_metallib),
     "resolve_full_64bpp_rgb10f_rgba16_1x"},
    // 2_10_10_10_FLOAT_AS_16_16_16_16, one sample, to 16_16_16_16_FLOAT.
    {draw_util::ResolveCopyShaderIndex::kFull64bpp,
     {EdramKey(Format::k_2_10_10_10_FLOAT_AS_16_16_16_16), 0x0000F000u, 0},
     resolve_full_64bpp_rgb10f_as_rgba16_rgba16f_1x_cs_metallib,
     sizeof(resolve_full_64bpp_rgb10f_as_rgba16_rgba16f_1x_cs_metallib),
     "resolve_full_64bpp_rgb10f_as_rgba16_rgba16f_1x"},
};

// An 8_8_8_8 four-sample average into 8_8_8_8, which the direct resolve can do
// reading the render target itself.
bool IsFull32RGBA8FourSampleAverage(
    draw_util::ResolveCopyShaderIndex copy_shader,
    const draw_util::ResolveCopyShaderConstants& constants) {
  if (copy_shader != draw_util::ResolveCopyShaderIndex::kFull32bpp) {
    return false;
  }
  const ResolveCopyKey key = GetResolveCopyKey(constants);
  return key.edram == EdramKey(Format::k_8_8_8_8, Samples::k4X) &&
         key.dest == (6u << 7) && key.sample == 6;
}

// An 8_8_8_8 two-sample average into 8_8_8_8, which the direct resolve does
// like the four-sample one.
bool IsFull32RGBA8TwoSampleAverage(
    draw_util::ResolveCopyShaderIndex copy_shader,
    const draw_util::ResolveCopyShaderConstants& constants) {
  if (copy_shader != draw_util::ResolveCopyShaderIndex::kFull32bpp) {
    return false;
  }
  const ResolveCopyKey key = GetResolveCopyKey(constants);
  return key.edram == EdramKey(Format::k_8_8_8_8, Samples::k2X) &&
         key.dest == (6u << 7) && key.sample == 4;
}

// A native two-sample RGB10A2 average into unsigned RGB10A2.
bool IsFull32RGB10TwoSampleAverage(
    draw_util::ResolveCopyShaderIndex copy_shader,
    const draw_util::ResolveCopyShaderConstants& constants) {
  if (copy_shader != draw_util::ResolveCopyShaderIndex::kFull32bpp) {
    return false;
  }
  const ResolveCopyKey key = GetResolveCopyKey(constants);
  return key.edram == EdramKey(Format::k_2_10_10_10, Samples::k2X) &&
         key.dest == (7u << 7) && key.sample == 4;
}

// A 2_10_10_10 (or 2_10_10_10_AS_10_10_10_10) four-sample average into
// 2_10_10_10 as an unsigned fraction without exponent bias.
bool IsFull32RGB10FourSampleAverage(
    draw_util::ResolveCopyShaderIndex copy_shader,
    const draw_util::ResolveCopyShaderConstants& constants) {
  if (copy_shader != draw_util::ResolveCopyShaderIndex::kFull32bpp) {
    return false;
  }
  const ResolveCopyKey key = GetResolveCopyKey(constants);
  return (key.edram == EdramKey(Format::k_2_10_10_10, Samples::k4X) ||
          key.edram ==
              EdramKey(Format::k_2_10_10_10_AS_10_10_10_10, Samples::k4X)) &&
         key.dest == (7u << 7) && key.sample == 6;
}

// A 2_10_10_10_FLOAT (or 2_10_10_10_FLOAT_AS_16_16_16_16) four-sample average
// into 2_10_10_10 as an unsigned fraction, which the generic copy does from the
// unpacked 7e3 values.
bool IsFull32RGB10FloatFourSampleAverage(
    draw_util::ResolveCopyShaderIndex copy_shader,
    const draw_util::ResolveCopyShaderConstants& constants) {
  if (copy_shader != draw_util::ResolveCopyShaderIndex::kFull32bpp) {
    return false;
  }
  const ResolveCopyKey key = GetResolveCopyKey(constants);
  return (key.edram == EdramKey(Format::k_2_10_10_10_FLOAT, Samples::k4X) ||
          key.edram == EdramKey(Format::k_2_10_10_10_FLOAT_AS_16_16_16_16,
                                Samples::k4X)) &&
         key.dest == (7u << 7) && key.sample == 6;
}

// A one-sample copy the tile kernels that convert between formats do, for the
// copies none of the other predicates admits: the source format as the kernels
// number it in the low 3 bits and the destination format above them, or 0 if
// there is no kernel for it.
uint32_t GetTileResolveConversion(
    draw_util::ResolveCopyShaderIndex copy_shader,
    const draw_util::ResolveCopyShaderConstants& constants) {
  const ResolveCopyKey key = GetResolveCopyKey(constants);
  if (key.sample) {
    return 0;
  }
  uint32_t source;
  bool source_signed = false;
  if (key.edram == EdramKey(Format::k_8_8_8_8)) {
    source = 0;
  } else if (key.edram == EdramKey(Format::k_2_10_10_10) ||
             key.edram == EdramKey(Format::k_2_10_10_10_AS_10_10_10_10)) {
    source = 2;
  } else if (key.edram == EdramKey(Format::k_2_10_10_10_FLOAT) ||
             key.edram == EdramKey(Format::k_2_10_10_10_FLOAT_AS_16_16_16_16)) {
    source = 3;
  } else if (key.edram == EdramKey(Format::k_16_16)) {
    source = 4;
    source_signed = true;
  } else if (key.edram == EdramKey(Format::k_16_16_16_16)) {
    source = 5;
    source_signed = true;
  } else {
    return 0;
  }
  const uint32_t dest_format = (key.dest >> 7) & 0x3F;
  switch (xenos::ColorFormat(dest_format)) {
    case xenos::ColorFormat::k_8:
      if (copy_shader != draw_util::ResolveCopyShaderIndex::kFull8bpp) {
        return 0;
      }
      break;
    case xenos::ColorFormat::k_8_8_8_8:
    case xenos::ColorFormat::k_2_10_10_10:
    case xenos::ColorFormat::k_10_11_11:
    case xenos::ColorFormat::k_16_16:
      if (copy_shader != draw_util::ResolveCopyShaderIndex::kFull32bpp) {
        return 0;
      }
      break;
    case xenos::ColorFormat::k_16_16_16_16:
    case xenos::ColorFormat::k_16_16_16_16_FLOAT:
      if (copy_shader != draw_util::ResolveCopyShaderIndex::kFull64bpp) {
        return 0;
      }
      break;
    default:
      return 0;
  }
  if (xenos::ColorFormat(dest_format) ==
      xenos::ColorFormat::k_16_16_16_16_FLOAT) {
    // Scaled within the normal 16-bit floats only, as denormals aren't shown to
    // round alike in the two conversions.
    const int32_t exp_bias =
        int32_t(constants.dest_relative.dest_info.value << 10) >> 26;
    if (exp_bias < -4 || exp_bias > 10) {
      return 0;
    }
  } else if (source_signed && ((key.dest >> 13) & 0b101) == 0b001) {
    // An untouched tile may hold 0x8000, which is read as 0x8001 here. Signed
    // destinations can tell the two apart.
    return 0;
  }
  return source | (dest_format << 3);
}

// A one-sample 2_10_10_10_FLOAT (or 2_10_10_10_FLOAT_AS_16_16_16_16) copy into
// 2_10_10_10 as an unsigned fraction, with any exponent bias.
bool IsFull32RGB10FloatOneSample(
    draw_util::ResolveCopyShaderIndex copy_shader,
    const draw_util::ResolveCopyShaderConstants& constants) {
  if (copy_shader != draw_util::ResolveCopyShaderIndex::kFull32bpp) {
    return false;
  }
  const ResolveCopyKey key = GetResolveCopyKey(constants);
  return (key.edram == EdramKey(Format::k_2_10_10_10_FLOAT) ||
          key.edram == EdramKey(Format::k_2_10_10_10_FLOAT_AS_16_16_16_16)) &&
         key.dest == (7u << 7) && key.sample == 0;
}

// A one-sample 2_10_10_10_FLOAT (or 2_10_10_10_FLOAT_AS_16_16_16_16) copy into
// 16_16_16_16 or 16_16_16_16_FLOAT, with any exponent bias and number format.
bool IsFull64RGB10FloatToRGBA16OneSample(
    draw_util::ResolveCopyShaderIndex copy_shader,
    const draw_util::ResolveCopyShaderConstants& constants) {
  if (copy_shader != draw_util::ResolveCopyShaderIndex::kFull64bpp) {
    return false;
  }
  const ResolveCopyKey key = GetResolveCopyKey(constants);
  return (key.edram == EdramKey(Format::k_2_10_10_10_FLOAT) ||
          key.edram == EdramKey(Format::k_2_10_10_10_FLOAT_AS_16_16_16_16)) &&
         ((key.dest & 0x1F80u) == (26u << 7) ||
          (key.dest & 0x1F80u) == (32u << 7)) &&
         key.sample == 0;
}

// Any other one-sample copy of an 8_8_8_8, 2_10_10_10 (or
// 2_10_10_10_AS_10_10_10_10) or 2_10_10_10_FLOAT (or
// 2_10_10_10_FLOAT_AS_16_16_16_16) source into a 32bpp destination, with any
// exponent bias and number format.
bool IsFull32OneSampleConversion(
    draw_util::ResolveCopyShaderIndex copy_shader,
    const draw_util::ResolveCopyShaderConstants& constants) {
  if (copy_shader != draw_util::ResolveCopyShaderIndex::kFull32bpp ||
      IsFull32RGB10FloatOneSample(copy_shader, constants)) {
    return false;
  }
  const ResolveCopyKey key = GetResolveCopyKey(constants);
  return (key.edram == EdramKey(Format::k_8_8_8_8) ||
          key.edram == EdramKey(Format::k_2_10_10_10) ||
          key.edram == EdramKey(Format::k_2_10_10_10_AS_10_10_10_10) ||
          key.edram == EdramKey(Format::k_2_10_10_10_FLOAT) ||
          key.edram == EdramKey(Format::k_2_10_10_10_FLOAT_AS_16_16_16_16)) &&
         key.sample == 0;
}

// The two-sample average of a 2x or the four-sample one of a 4x
// 2_10_10_10_FLOAT (or 2_10_10_10_FLOAT_AS_16_16_16_16) source into
// 16_16_16_16 or 16_16_16_16_FLOAT, with any exponent bias and number format.
bool IsFull64RGB10FloatToRGBA16Average(
    draw_util::ResolveCopyShaderIndex copy_shader,
    const draw_util::ResolveCopyShaderConstants& constants) {
  if (copy_shader != draw_util::ResolveCopyShaderIndex::kFull64bpp) {
    return false;
  }
  const ResolveCopyKey key = GetResolveCopyKey(constants);
  return (((key.edram == EdramKey(Format::k_2_10_10_10_FLOAT, Samples::k2X) ||
            key.edram == EdramKey(Format::k_2_10_10_10_FLOAT_AS_16_16_16_16,
                                  Samples::k2X)) &&
           key.sample == 4) ||
          ((key.edram == EdramKey(Format::k_2_10_10_10_FLOAT, Samples::k4X) ||
            key.edram == EdramKey(Format::k_2_10_10_10_FLOAT_AS_16_16_16_16,
                                  Samples::k4X)) &&
           key.sample == 6)) &&
         ((key.dest & 0x1F80u) == (26u << 7) ||
          (key.dest & 0x1F80u) == (32u << 7));
}

// The tile shader applies the bias and packs each half-float component
// according to the destination number format.
bool IsFull64RGBA16FloatToFixed(
    draw_util::ResolveCopyShaderIndex copy_shader,
    const draw_util::ResolveCopyShaderConstants& constants) {
  if (copy_shader != draw_util::ResolveCopyShaderIndex::kFull64bpp) {
    return false;
  }
  const ResolveCopyKey key = GetResolveCopyKey(constants);
  return key.edram == EdramKey(Format::k_16_16_16_16_FLOAT, Samples::k1X) &&
         (key.dest & 0x1F80u) == (26u << 7) && key.sample == 0;
}

// A one-sample 16_16_16_16 copy into 16_16_16_16, with any exponent bias and
// number format.
bool IsFull64RGBA16OneSample(
    draw_util::ResolveCopyShaderIndex copy_shader,
    const draw_util::ResolveCopyShaderConstants& constants) {
  if (copy_shader != draw_util::ResolveCopyShaderIndex::kFull64bpp) {
    return false;
  }
  const ResolveCopyKey key = GetResolveCopyKey(constants);
  // 16_16_16_16, 64bpp, one sample per pixel.
  return key.edram == EdramKey(Format::k_16_16_16_16, Samples::k1X) &&
         (key.dest & 0x1F80u) == (26u << 7) && key.sample == 0;
}

struct ResolvePipelineEntry {
  draw_util::ResolveCopyShaderIndex index;
  const uint8_t* metallib;
  size_t metallib_size;
  const char* name;
  const uint8_t* scaled_metallib;
  size_t scaled_metallib_size;
  const char* scaled_name;
};

constexpr ResolvePipelineEntry kResolvePipelineEntries[] = {
    {draw_util::ResolveCopyShaderIndex::kFast32bpp1x2xMSAA,
     resolve_fast_32bpp_1x2xmsaa_cs_metallib,
     sizeof(resolve_fast_32bpp_1x2xmsaa_cs_metallib),
     "resolve_fast_32bpp_1x2xmsaa",
     resolve_fast_32bpp_1x2xmsaa_scaled_cs_metallib,
     sizeof(resolve_fast_32bpp_1x2xmsaa_scaled_cs_metallib),
     "resolve_fast_32bpp_1x2xmsaa_scaled"},
    {draw_util::ResolveCopyShaderIndex::kFast32bpp4xMSAA,
     resolve_fast_32bpp_4xmsaa_cs_metallib,
     sizeof(resolve_fast_32bpp_4xmsaa_cs_metallib), "resolve_fast_32bpp_4xmsaa",
     resolve_fast_32bpp_4xmsaa_scaled_cs_metallib,
     sizeof(resolve_fast_32bpp_4xmsaa_scaled_cs_metallib),
     "resolve_fast_32bpp_4xmsaa_scaled"},
    {draw_util::ResolveCopyShaderIndex::kFast64bpp1x2xMSAA,
     resolve_fast_64bpp_1x2xmsaa_cs_metallib,
     sizeof(resolve_fast_64bpp_1x2xmsaa_cs_metallib),
     "resolve_fast_64bpp_1x2xmsaa",
     resolve_fast_64bpp_1x2xmsaa_scaled_cs_metallib,
     sizeof(resolve_fast_64bpp_1x2xmsaa_scaled_cs_metallib),
     "resolve_fast_64bpp_1x2xmsaa_scaled"},
    {draw_util::ResolveCopyShaderIndex::kFast64bpp4xMSAA,
     resolve_fast_64bpp_4xmsaa_cs_metallib,
     sizeof(resolve_fast_64bpp_4xmsaa_cs_metallib), "resolve_fast_64bpp_4xmsaa",
     resolve_fast_64bpp_4xmsaa_scaled_cs_metallib,
     sizeof(resolve_fast_64bpp_4xmsaa_scaled_cs_metallib),
     "resolve_fast_64bpp_4xmsaa_scaled"},
    {draw_util::ResolveCopyShaderIndex::kFull8bpp,
     resolve_full_8bpp_cs_metallib, sizeof(resolve_full_8bpp_cs_metallib),
     "resolve_full_8bpp", resolve_full_8bpp_scaled_cs_metallib,
     sizeof(resolve_full_8bpp_scaled_cs_metallib), "resolve_full_8bpp_scaled"},
    {draw_util::ResolveCopyShaderIndex::kFull16bpp,
     resolve_full_16bpp_cs_metallib, sizeof(resolve_full_16bpp_cs_metallib),
     "resolve_full_16bpp", resolve_full_16bpp_scaled_cs_metallib,
     sizeof(resolve_full_16bpp_scaled_cs_metallib),
     "resolve_full_16bpp_scaled"},
    {draw_util::ResolveCopyShaderIndex::kFull32bpp,
     resolve_full_32bpp_cs_metallib, sizeof(resolve_full_32bpp_cs_metallib),
     "resolve_full_32bpp", resolve_full_32bpp_scaled_cs_metallib,
     sizeof(resolve_full_32bpp_scaled_cs_metallib),
     "resolve_full_32bpp_scaled"},
    {draw_util::ResolveCopyShaderIndex::kFull64bpp,
     resolve_full_64bpp_cs_metallib, sizeof(resolve_full_64bpp_cs_metallib),
     "resolve_full_64bpp", resolve_full_64bpp_scaled_cs_metallib,
     sizeof(resolve_full_64bpp_scaled_cs_metallib),
     "resolve_full_64bpp_scaled"},
    {draw_util::ResolveCopyShaderIndex::kFull128bpp,
     resolve_full_128bpp_cs_metallib, sizeof(resolve_full_128bpp_cs_metallib),
     "resolve_full_128bpp", resolve_full_128bpp_scaled_cs_metallib,
     sizeof(resolve_full_128bpp_scaled_cs_metallib),
     "resolve_full_128bpp_scaled"},
};

struct DirectResolvePipelineEntry {
  const uint8_t* metallib;
  size_t metallib_size;
  const char* name;
  const uint8_t* refresh_metallib;
  size_t refresh_metallib_size;
  const char* refresh_name;
};

// Order matches MetalResolveEncoder::DirectResolveKind.
constexpr DirectResolvePipelineEntry kDirectResolvePipelineEntries[] = {
    {resolve_full_32bpp_rgb10_4x_direct_cs_metallib,
     sizeof(resolve_full_32bpp_rgb10_4x_direct_cs_metallib),
     "resolve_full_32bpp_rgb10_4x_direct",
     resolve_full_32bpp_rgb10_4x_direct_refresh_cs_metallib,
     sizeof(resolve_full_32bpp_rgb10_4x_direct_refresh_cs_metallib),
     "resolve_full_32bpp_rgb10_4x_direct_refresh"},
    {resolve_full_32bpp_1x_direct_cs_metallib,
     sizeof(resolve_full_32bpp_1x_direct_cs_metallib),
     "resolve_full_32bpp_1x_direct",
     resolve_full_32bpp_1x_direct_refresh_cs_metallib,
     sizeof(resolve_full_32bpp_1x_direct_refresh_cs_metallib),
     "resolve_full_32bpp_1x_direct_refresh"},
    {resolve_full_32bpp_rgb10f_1x_direct_cs_metallib,
     sizeof(resolve_full_32bpp_rgb10f_1x_direct_cs_metallib),
     "resolve_full_32bpp_rgb10f_1x_direct",
     resolve_full_32bpp_rgb10f_1x_direct_refresh_cs_metallib,
     sizeof(resolve_full_32bpp_rgb10f_1x_direct_refresh_cs_metallib),
     "resolve_full_32bpp_rgb10f_1x_direct_refresh"},
    {resolve_full_64bpp_rgba16_1x_direct_cs_metallib,
     sizeof(resolve_full_64bpp_rgba16_1x_direct_cs_metallib),
     "resolve_full_64bpp_rgba16_1x_direct",
     resolve_full_64bpp_rgba16_1x_direct_refresh_cs_metallib,
     sizeof(resolve_full_64bpp_rgba16_1x_direct_refresh_cs_metallib),
     "resolve_full_64bpp_rgba16_1x_direct_refresh"},
    {resolve_full_64bpp_rgb10f_rgba16_1x_direct_cs_metallib,
     sizeof(resolve_full_64bpp_rgb10f_rgba16_1x_direct_cs_metallib),
     "resolve_full_64bpp_rgb10f_rgba16_1x_direct",
     resolve_full_64bpp_rgb10f_rgba16_1x_direct_refresh_cs_metallib,
     sizeof(resolve_full_64bpp_rgb10f_rgba16_1x_direct_refresh_cs_metallib),
     "resolve_full_64bpp_rgb10f_rgba16_1x_direct_refresh"},
    {resolve_full_64bpp_rgb10f_rgba16_msaa_direct_cs_metallib,
     sizeof(resolve_full_64bpp_rgb10f_rgba16_msaa_direct_cs_metallib),
     "resolve_full_64bpp_rgb10f_rgba16_msaa_direct",
     resolve_full_64bpp_rgb10f_rgba16_msaa_direct_refresh_cs_metallib,
     sizeof(resolve_full_64bpp_rgb10f_rgba16_msaa_direct_refresh_cs_metallib),
     "resolve_full_64bpp_rgb10f_rgba16_msaa_direct_refresh"},
    {resolve_full_64bpp_rgb10f_rgba16_4x_1x_direct_cs_metallib,
     sizeof(resolve_full_64bpp_rgb10f_rgba16_4x_1x_direct_cs_metallib),
     "resolve_full_64bpp_rgb10f_rgba16_4x_1x_direct",
     resolve_full_64bpp_rgb10f_rgba16_4x_1x_direct_refresh_cs_metallib,
     sizeof(resolve_full_64bpp_rgb10f_rgba16_4x_1x_direct_refresh_cs_metallib),
     "resolve_full_64bpp_rgb10f_rgba16_4x_1x_direct_refresh"},
};

// Order matches MetalResolveEncoder::FromRenderTargetPipeline.
struct FromRenderTargetPipelineEntry {
  const uint8_t* metallib;
  size_t metallib_size;
  const char* name;
};
#define XE_FROM_RT_ENTRY(name) \
  {name##_cs_metallib, sizeof(name##_cs_metallib), #name}
constexpr FromRenderTargetPipelineEntry kFromRenderTargetPipelineEntries[] = {
    XE_FROM_RT_ENTRY(resolve_from_rt_8bpp),
    XE_FROM_RT_ENTRY(resolve_from_rt_16bpp),
    XE_FROM_RT_ENTRY(resolve_from_rt_32bpp),
    XE_FROM_RT_ENTRY(resolve_from_rt_32bpp_refresh),
    XE_FROM_RT_ENTRY(resolve_from_rt_64bpp),
    XE_FROM_RT_ENTRY(resolve_from_rt_64bpp_refresh),
    XE_FROM_RT_ENTRY(resolve_from_rt_128bpp),
    XE_FROM_RT_ENTRY(resolve_from_rt_fast_32bpp_1x2xmsaa),
    XE_FROM_RT_ENTRY(resolve_from_rt_fast_32bpp_4xmsaa),
    XE_FROM_RT_ENTRY(resolve_from_rt_fast_64bpp_1x2xmsaa),
    XE_FROM_RT_ENTRY(resolve_from_rt_fast_64bpp_4xmsaa),
    XE_FROM_RT_ENTRY(resolve_from_rt_8bpp_refresh),
    XE_FROM_RT_ENTRY(resolve_from_rt_16bpp_refresh),
};
#undef XE_FROM_RT_ENTRY

}  // namespace

// One worker per encoder, in observed order. A request can claim a queued
// compile before it starts, so it never waits behind an unrelated pipeline.
// Only the command thread touches the pipeline map or the prediction order.
struct MetalResolveEncoder::Preparation {
  struct Slot {
    MTL::Device* device = nullptr;
    size_t index = 0;
    dispatch_group_t group = nullptr;
    std::atomic_flag claimed = ATOMIC_FLAG_INIT;
    MTL::ComputePipelineState* result = nullptr;
  };
  std::array<Slot, kFromRenderTargetPipelineCount> slots;
  dispatch_queue_t queue = dispatch_queue_create_with_target(
      "xenia.resolve", DISPATCH_QUEUE_SERIAL,
      dispatch_get_global_queue(QOS_CLASS_UTILITY, 0));
  std::filesystem::path history;
  std::vector<uint8_t> order;

  ~Preparation() {
    for (auto& slot : slots) {
      slot.claimed.test_and_set();
    }
    // Also drain any outstanding writes to this title's hint file.
    dispatch_sync_f(queue, nullptr, [](void*) {});
    for (auto& slot : slots) {
      if (slot.result) {
        slot.result->release();
      }
      if (slot.group) {
        dispatch_release(slot.group);
      }
    }
    dispatch_release(queue);
  }

  void Start(MTL::Device* device, size_t index) {
    Slot& slot = slots[index];
    if (slot.group) {
      return;
    }
    slot.device = device;
    slot.index = index;
    slot.group = dispatch_group_create();
    dispatch_group_async_f(slot.group, queue, &slot, [](void* context) {
      Slot& work = *static_cast<Slot*>(context);
      if (work.claimed.test_and_set()) {
        return;
      }
      ScopedAutoreleasePool pool;
      const auto& entry = kFromRenderTargetPipelineEntries[work.index];
      auto* constants = MTL::FunctionConstantValues::alloc()->init();
      work.result = CreateComputePipelineFromEmbeddedLibrary(
          work.device, entry.metallib, entry.metallib_size, entry.name,
          "entry_xe", constants);
      constants->release();
    });
  }

  MTL::ComputePipelineState* Take(size_t index) {
    Slot& slot = slots[index];
    if (!slot.group || !slot.claimed.test_and_set()) {
      return nullptr;
    }
    dispatch_group_wait(slot.group, DISPATCH_TIME_FOREVER);
    return std::exchange(slot.result, nullptr);
  }

  // Save only actual requests. The file is a bounded list of indices, never
  // executable data. Missing or partial history can only change preparation.
  void Remember(size_t index) {
    if (history.empty() ||
        std::find(order.begin(), order.end(), index) != order.end()) {
      return;
    }
    order.push_back(uint8_t(index));
    struct Write {
      std::filesystem::path path;
      std::vector<uint8_t> bytes;
    };
    dispatch_async_f(queue, new Write{history, order}, [](void* context) {
      std::unique_ptr<Write> write(static_cast<Write*>(context));
      std::ofstream out(write->path, std::ios::binary);
      out.write(reinterpret_cast<const char*>(write->bytes.data()),
                write->bytes.size());
    });
  }
};

void MetalResolveEncoder::InitializeResolveHistory(
    const std::filesystem::path& directory) {
  preparation_.reset();
  if (!device_ || directory.empty()) {
    return;
  }
  preparation_ = std::make_unique<Preparation>();
  Preparation& prep = *preparation_;
  prep.history = directory / "resolve-tables-v1";
  std::ifstream file(prep.history, std::ios::binary);
  for (size_t i = 0; i < kFromRenderTargetPipelineCount; ++i) {
    const int index = file.get();
    if (index < 0 || index >= kFromRenderTargetPipelineCount ||
        std::find(prep.order.begin(), prep.order.end(), index) !=
            prep.order.end()) {
      break;
    }
    prep.order.push_back(uint8_t(index));
    if (!from_render_target_pipelines_.contains(index)) {
      prep.Start(device_, index);
    }
  }
}

MetalResolveEncoder::MetalResolveEncoder(
    MetalRenderTargetCache& render_target_cache,
    MetalCommandProcessor& command_processor)
    : render_target_cache_(render_target_cache),
      command_processor_(command_processor) {}

MetalResolveEncoder::~MetalResolveEncoder() { Shutdown(); }

bool MetalResolveEncoder::Initialize(MTL::Device* device,
                                     bool draw_resolution_scaled) {
  static_assert(std::size(kDirectResolvePipelineEntries) ==
                size_t(DirectResolveKind::kCount));
  static_assert(std::size(kFromRenderTargetPipelineEntries) ==
                size_t(kFromRenderTargetPipelineCount));
  device_ = device;
  resolve_pipelines_.fill(nullptr);
  resolve_scaled_pipelines_.fill(nullptr);
  direct_resolve_pipelines_.fill(nullptr);

  for (const ResolvePipelineEntry& entry : kResolvePipelineEntries) {
    auto* pso = CreateComputePipelineFromEmbeddedLibrary(
        device_, entry.metallib, entry.metallib_size, entry.name);
    resolve_pipelines_[size_t(entry.index)] = pso;
    if (!pso) {
      XELOGE("Metal: failed to initialize resolve compute pipelines");
      return false;
    }
  }

  // Undefined, the constants leave the formats to the resolve constants.
  MTL::FunctionConstantValues* any_formats =
      MTL::FunctionConstantValues::alloc()->init();
  for (size_t i = 0; i < std::size(kDirectResolvePipelineEntries); ++i) {
    const DirectResolvePipelineEntry& entry = kDirectResolvePipelineEntries[i];
    direct_resolve_pipelines_[i * 2] = CreateComputePipelineFromEmbeddedLibrary(
        device_, entry.metallib, entry.metallib_size, entry.name, "entry_xe",
        any_formats);
    direct_resolve_pipelines_[i * 2 + 1] =
        CreateComputePipelineFromEmbeddedLibrary(
            device_, entry.refresh_metallib, entry.refresh_metallib_size,
            entry.refresh_name, "entry_xe", any_formats);
  }
  any_formats->release();

  resolve_specialized_pipelines_.clear();
  resolve_specialized_pipelines_.reserve(std::size(kResolveSpecializations));
  for (const ResolveSpecialization& specialization : kResolveSpecializations) {
    resolve_specialized_pipelines_.push_back(
        CreateComputePipelineFromEmbeddedLibrary(
            device_, specialization.metallib, specialization.metallib_size,
            specialization.name));
  }

  if (draw_resolution_scaled) {
    for (const ResolvePipelineEntry& entry : kResolvePipelineEntries) {
      auto* pso = CreateComputePipelineFromEmbeddedLibrary(
          device_, entry.scaled_metallib, entry.scaled_metallib_size,
          entry.scaled_name);
      resolve_scaled_pipelines_[size_t(entry.index)] = pso;
      if (!pso) {
        XELOGE("Metal: failed to initialize scaled resolve compute pipelines");
        return false;
      }
    }
  }

  return true;
}

void MetalResolveEncoder::Shutdown() {
  for (auto& staging : staging_pool_) {
    staging.first->release();
  }
  staging_pool_.clear();
  if (staged_copy_pipeline_) {
    staged_copy_pipeline_->release();
    staged_copy_pipeline_ = nullptr;
  }
  staged_copy_pipeline_failed_ = false;
  for (auto& it : tile_resolve_pipelines_) {
    if (it.second) {
      it.second->release();
    }
  }
  tile_resolve_pipelines_.clear();
  if (tile_resolve_library_) {
    tile_resolve_library_->release();
    tile_resolve_library_ = nullptr;
  }
  tile_resolve_library_failed_ = false;
  auto release_all = [](auto& pipelines) {
    for (MTL::ComputePipelineState*& pipeline : pipelines) {
      if (pipeline) {
        pipeline->release();
        pipeline = nullptr;
      }
    }
  };
  release_all(resolve_pipelines_);
  release_all(resolve_scaled_pipelines_);
  release_all(direct_resolve_pipelines_);
  preparation_.reset();
  resolve_tables_created_ = 0;
  for (auto& [index, pipeline] : from_render_target_pipelines_) {
    pipeline->release();
  }
  from_render_target_pipelines_.clear();
  // The compiles store into the map's values.
  while (specialized_compiles_.load()) {
    std::this_thread::yield();
  }
  for (auto& [key, pipeline] : specialized_pipelines_) {
    if (MTL::ComputePipelineState* pso = pipeline->load()) {
      pso->release();
    }
  }
  specialized_pipelines_.clear();
  release_all(resolve_specialized_pipelines_);
  resolve_specialized_pipelines_.clear();

  device_ = nullptr;
}

bool MetalResolveEncoder::SupportsDirectResolveRefreshExpBias(
    draw_util::ResolveCopyShaderIndex copy_shader,
    const draw_util::ResolveCopyShaderConstants& copy_constants) {
  return IsFull32RGB10FloatOneSample(copy_shader, copy_constants) ||
         IsFull32OneSampleConversion(copy_shader, copy_constants) ||
         IsFull64RGBA16OneSample(copy_shader, copy_constants) ||
         IsFull64RGB10FloatToRGBA16OneSample(copy_shader, copy_constants) ||
         IsFull64RGB10FloatToRGBA16Average(copy_shader, copy_constants);
}

bool MetalResolveEncoder::IsFull32RGB10FourSampleAverage(
    draw_util::ResolveCopyShaderIndex copy_shader,
    const draw_util::ResolveCopyShaderConstants& copy_constants) {
  if (copy_shader != draw_util::ResolveCopyShaderIndex::kFull32bpp) {
    return false;
  }
  const ResolveCopyKey key = GetResolveCopyKey(copy_constants);
  return (key.edram == EdramKey(Format::k_2_10_10_10, Samples::k4X) ||
          key.edram ==
              EdramKey(Format::k_2_10_10_10_AS_10_10_10_10, Samples::k4X)) &&
         key.dest == (7u << 7) && key.sample == 6;
}

MTL::ComputePipelineState* MetalResolveEncoder::GetEdramResolvePipeline(
    draw_util::ResolveCopyShaderIndex copy_shader,
    const draw_util::ResolveCopyShaderConstants& copy_constants,
    bool draw_resolution_scaled) const {
  const size_t shader_index = size_t(copy_shader);
  if (shader_index >= resolve_pipelines_.size()) {
    return nullptr;
  }
  if (draw_resolution_scaled) {
    return resolve_scaled_pipelines_[shader_index];
  }
  MTL::ComputePipelineState* pipeline = resolve_pipelines_[shader_index];
  const ResolveCopyKey key = GetResolveCopyKey(copy_constants);
  for (size_t i = 0; i < resolve_specialized_pipelines_.size(); ++i) {
    const ResolveSpecialization& specialization = kResolveSpecializations[i];
    if (specialization.copy_shader == copy_shader &&
        specialization.key.edram == key.edram &&
        specialization.key.dest == key.dest &&
        specialization.key.sample == key.sample &&
        resolve_specialized_pipelines_[i]) {
      return resolve_specialized_pipelines_[i];
    }
  }
  return pipeline;
}

MTL::ComputePipelineState* MetalResolveEncoder::GetFromRenderTargetPipeline(
    size_t index) {
  if (index >= kFromRenderTargetPipelineCount) {
    return nullptr;
  }
  auto it = from_render_target_pipelines_.find(uint32_t(index));
  if (it != from_render_target_pipelines_.end()) {
    return it->second;
  }
  MTL::ComputePipelineState* pipeline = nullptr;
  if (preparation_) {
    preparation_->Remember(index);
    pipeline = preparation_->Take(index);
  }
  if (!pipeline) {
    // Unprepared, still queued, or failed. Use the normal synchronous path.
    const FromRenderTargetPipelineEntry& entry =
        kFromRenderTargetPipelineEntries[index];
    // Undefined, the constants select the source table and leave the formats to
    // the resolve constants.
    MTL::FunctionConstantValues* constant_values =
        MTL::FunctionConstantValues::alloc()->init();
    pipeline = CreateComputePipelineFromEmbeddedLibrary(
        device_, entry.metallib, entry.metallib_size, entry.name, "entry_xe",
        constant_values);
    constant_values->release();
    if (!pipeline) {
      // Tried again the next time.
      return nullptr;
    }
  }
  from_render_target_pipelines_.emplace(uint32_t(index), pipeline);
  // Only predict when the first three distinct generic tables form
  // this prefix. Mixed resolve paths can use the same narrow tables
  // later without ever needing a wide resolve.
  if (++resolve_tables_created_ == 3 &&
      from_render_target_pipelines_.contains(kFromRenderTargetFull8bpp) &&
      from_render_target_pipelines_.contains(kFromRenderTargetFull32bpp) &&
      from_render_target_pipelines_.contains(
          kFromRenderTargetFull32bppRefresh)) {
    if (!preparation_) {
      preparation_ = std::make_unique<Preparation>();
    }
    preparation_->Start(device_, kFromRenderTargetFull64bpp);
  }
  return pipeline;
}

MTL::ComputePipelineState* MetalResolveEncoder::GetSpecializedPipeline(
    size_t index, uint32_t single_source,
    const draw_util::ResolveCopyShaderConstants& constants) {
  // As resolve.xesli takes them apart: the destination's endianness, array
  // flag, format, number format and swap with the sample selection, and the
  // source's sample count, depth flag, format and gamma decoding. Bit 27, which
  // none of them uses, tells the formats from an undefined constant.
  const auto& dest_relative = constants.dest_relative;
  const SpecializedPipelineKey key = {
      uint32_t(index), single_source,
      (dest_relative.dest_info.value & 0x0100FF8Fu) |
          (dest_relative.dest_coordinate_info.packed & 0x70000000u) |
          (UINT32_C(1) << 27),
      dest_relative.edram_info.packed & 0xFC001C00u};
  auto [it, inserted] = specialized_pipelines_.emplace(key, nullptr);
  if (!inserted) {
    return it->second->load();
  }
  it->second =
      std::make_unique<std::atomic<MTL::ComputePipelineState*>>(nullptr);
  const uint8_t* metallib;
  size_t metallib_size;
  const char* name;
  if (index < kFromRenderTargetPipelineCount) {
    const FromRenderTargetPipelineEntry& entry =
        kFromRenderTargetPipelineEntries[index];
    metallib = entry.metallib;
    metallib_size = entry.metallib_size;
    name = entry.name;
  } else {
    const size_t direct_index = index - kFromRenderTargetPipelineCount;
    const DirectResolvePipelineEntry& entry =
        kDirectResolvePipelineEntries[direct_index / 2];
    const bool refresh = (direct_index & 1) != 0;
    metallib = refresh ? entry.refresh_metallib : entry.metallib;
    metallib_size = refresh ? entry.refresh_metallib_size : entry.metallib_size;
    name = refresh ? entry.refresh_name : entry.name;
  }
  MTL::Library* library =
      CreateLibraryFromEmbeddedMetallib(device_, metallib, metallib_size, name);
  if (!library) {
    return nullptr;
  }
  // Compiled for the formats, and with a single source for its format, sample
  // count and view, without the others' branches and the source table lookup -
  // in the background, the general pipeline doing the copies until it's ready.
  MTL::FunctionConstantValues* constant_values =
      MTL::FunctionConstantValues::alloc()->init();
  if (single_source) {
    constant_values->setConstantValue(&key.single_source, MTL::DataTypeUInt,
                                      NS::UInteger(0));
  }
  constant_values->setConstantValue(&key.formats, MTL::DataTypeUInt,
                                    NS::UInteger(1));
  constant_values->setConstantValue(&key.edram_format, MTL::DataTypeUInt,
                                    NS::UInteger(2));
  NS::Error* error = nullptr;
  MTL::Function* function = library->newFunction(
      NS::String::string("entry_xe", NS::UTF8StringEncoding), constant_values,
      &error);
  library->release();
  constant_values->release();
  if (function) {
    std::atomic<MTL::ComputePipelineState*>* result = it->second.get();
    specialized_compiles_.fetch_add(1);
    device_->newComputePipelineState(
        function,
        [this, result](MTL::ComputePipelineState* pipeline, NS::Error*) {
          if (pipeline) {
            pipeline->retain();
          }
          result->store(pipeline);
          specialized_compiles_.fetch_sub(1);
        });
    function->release();
  }
  return nullptr;
}

bool MetalResolveEncoder::DirectResolveRenderTargets(
    const draw_util::ResolveInfo& resolve_info,
    draw_util::ResolveCopyShaderIndex copy_shader,
    const draw_util::ResolveCopyShaderConstants& copy_shader_constants,
    uint32_t dump_base, uint32_t dump_row_length_used, uint32_t dump_rows,
    uint32_t dump_pitch, uint32_t group_count_x, uint32_t group_count_y,
    MTL::CommandBuffer* command_buffer,
    std::span<MTL::Texture* const> refresh_textures, uint32_t refresh_offset_x,
    uint32_t refresh_offset_y, bool refresh_depth_float,
    uint32_t refresh_raw_count) {
  MTL::Texture* refresh_texture =
      refresh_textures.empty() ? nullptr : refresh_textures.front();
  const uint32_t refresh_alias_count =
      refresh_textures.empty() ? 0 : uint32_t(refresh_textures.size() - 1);
  SCOPE_profile_cpu_f("gpu");
  auto* shared = command_processor_.shared_memory();
  MTL::Buffer* dest_buffer = shared ? shared->GetBuffer() : nullptr;
  MTL::CommandQueue* queue = command_processor_.GetMetalCommandQueue();
  if (!dest_buffer || !queue) {
    return false;
  }

  using ResolveCopyDumpRectangle =
      MetalRenderTargetCache::ResolveCopyDumpRectangle;
  using RenderTargetKey = MetalRenderTargetCache::RenderTargetKey;
  std::vector<ResolveCopyDumpRectangle> rectangles;
  render_target_cache_.GetResolveCopyRectanglesToDump(
      dump_base, dump_row_length_used, dump_rows, dump_pitch, rectangles);
  if (rectangles.empty()) {
    return false;
  }
  const xenos::MsaaSamples resolve_msaa_samples =
      resolve_info.IsCopyingDepth()
          ? resolve_info.depth_edram_info.msaa_samples
          : resolve_info.color_edram_info.msaa_samples;

  // The 2_10_10_10 four-sample average reads the samples from the one 4x
  // render target owning the whole source with the exact arithmetic of the
  // rgb10-4x copy, and the 2_10_10_10_FLOAT to 2_10_10_10 conversion the pixels
  // of the one 1x render target with that of the rgb10f-1x copy, rather than
  // through the dump shader.
  const bool rgb10_4x_average =
      IsFull32RGB10FourSampleAverage(copy_shader, copy_shader_constants);
  // The same 2_10_10_10_FLOAT pixels also go into 16_16_16_16 with the
  // arithmetic of the generic 64bpp copy.
  const bool rgb10f_rgba16_1x =
      IsFull64RGB10FloatToRGBA16OneSample(copy_shader, copy_shader_constants);
  // And so are their 2x and 4x averages, from the multisampled render target.
  const bool rgb10f_rgba16_average =
      IsFull64RGB10FloatToRGBA16Average(copy_shader, copy_shader_constants);
  const bool rgb10f_1x =
      !rgb10_4x_average &&
      (rgb10f_rgba16_1x ||
       IsFull32RGB10FloatOneSample(copy_shader, copy_shader_constants));
  // Any other conversion of one 8_8_8_8, 2_10_10_10 or 2_10_10_10_FLOAT sample
  // into a 32bpp destination goes the same way, with the arithmetic of the
  // generic 32bpp copy.
  const bool full32_1x =
      !rgb10_4x_average && !rgb10f_1x &&
      IsFull32OneSampleConversion(copy_shader, copy_shader_constants);
  // So is the 16_16_16_16 to 16_16_16_16 conversion, with that of the generic
  // 64bpp copy, from the render target's integer ownership transfer view.
  const bool rgba16_1x =
      IsFull64RGBA16OneSample(copy_shader, copy_shader_constants);
  // The 8_8_8_8 two- and four-sample averages, which the dump shader does.
  const bool resolve_average =
      IsFull32RGBA8FourSampleAverage(copy_shader, copy_shader_constants) ||
      IsFull32RGBA8TwoSampleAverage(copy_shader, copy_shader_constants);
  // Any other generic copy of tiles render targets own reads their samples,
  // packed as the dump packs them, where it would read the dump - whatever
  // sample count, pitch and format the resolve reads the EDRAM with
  // (resolve_from_rt.slang).
  // By copy shader, in draw_util::ResolveCopyShaderIndex order.
  static constexpr int32_t kFromRenderTargetIndex[] = {
      kFromRenderTargetFast32bpp1x2x, kFromRenderTargetFast32bpp4x,
      kFromRenderTargetFast64bpp1x2x, kFromRenderTargetFast64bpp4x,
      kFromRenderTargetFull8bpp,      kFromRenderTargetFull16bpp,
      kFromRenderTargetFull32bpp,     kFromRenderTargetFull64bpp,
      kFromRenderTargetFull128bpp,    -1,
  };
  static_assert(std::size(kFromRenderTargetIndex) ==
                size_t(draw_util::ResolveCopyShaderIndex::kCount));
  int32_t from_rt_pipeline_index =
      size_t(copy_shader) < std::size(kFromRenderTargetIndex)
          ? kFromRenderTargetIndex[size_t(copy_shader)]
          : -1;
  // The others have no variant that writes the texture too.
  bool from_rt_refreshes = true;
  if (refresh_texture) {
    switch (from_rt_pipeline_index) {
      case kFromRenderTargetFull8bpp:
        from_rt_pipeline_index = kFromRenderTargetFull8bppRefresh;
        break;
      case kFromRenderTargetFull16bpp:
        from_rt_pipeline_index = kFromRenderTargetFull16bppRefresh;
        break;
      case kFromRenderTargetFull32bpp:
        from_rt_pipeline_index = kFromRenderTargetFull32bppRefresh;
        break;
      case kFromRenderTargetFull64bpp:
        from_rt_pipeline_index = kFromRenderTargetFull64bppRefresh;
        break;
      default:
        from_rt_refreshes = false;
        break;
    }
  }
  const bool direct_kind = rgb10_4x_average || rgb10f_1x || rgba16_1x ||
                           rgb10f_rgba16_average || full32_1x;
  // Only where one of the kernels above doesn't take the render target - a
  // different format or pitch, say - or the dump shader's direct resolve
  // couldn't read the source.
  bool from_render_target_candidate =
      from_rt_pipeline_index >= 0 && from_rt_refreshes && !refresh_raw_count &&
      !(refresh_texture && resolve_info.IsCopyingDepth()) &&
      rectangles.size() <= kFromRenderTargetMaxSources;
  for (const ResolveCopyDumpRectangle& rectangle : rectangles) {
    if (!rectangle.render_target ||
        rectangle.render_target->key().strip_merged) {
      from_render_target_candidate = false;
    }
  }
  if (from_render_target_candidate && !direct_kind &&
      render_target_cache_.GetDirectResolveEligibility(
          resolve_info, copy_shader,
          /*metal_paths=*/true,
          /*allow_from_render_targets=*/false) ==
          MetalRenderTargetCache::DirectResolveEligibility::kEligible) {
    from_render_target_candidate = false;
  }
  const bool copy_from_render_target =
      direct_kind || from_render_target_candidate;
  // Only the dump shader writes raw aliases of a depth refresh.
  if (refresh_raw_count &&
      (copy_from_render_target || !resolve_info.IsCopyingDepth() ||
       refresh_raw_count > refresh_alias_count)) {
    return false;
  }
  // The dump shader's direct resolve only copies bits.
  if (copy_shader == draw_util::ResolveCopyShaderIndex::kFull64bpp &&
      !from_render_target_candidate && !rgba16_1x && !rgb10f_rgba16_1x &&
      !rgb10f_rgba16_average) {
    return false;
  }
  MTL::ComputePipelineState* rgb10_pipeline = nullptr;
  MTL::Texture* rgb10_source = nullptr;
  uint32_t rgb10_origin[2] = {};
  // For the 2x and 4x averages, the host sample of each guest sample in the
  // order the copy adds them, a byte each.
  uint32_t rgb10_host_samples = 0;
  // The source table and textures of resolve_from_rt.slang.
  std::array<uint32_t, 4 + 3 * kFromRenderTargetMaxSources> from_rt_constants{};
  std::array<MTL::Texture*, kFromRenderTargetTextureCount> from_rt_textures{};
  auto set_up_from_render_target = [&]() -> bool {
    rgb10_pipeline =
        GetFromRenderTargetPipeline(size_t(from_rt_pipeline_index));
    const uint32_t tile_count = render_target_cache_.edram_tile_count();
    if (!rgb10_pipeline || !group_count_x || !group_count_y ||
        tile_count > 0xFFFFu || dump_base >= tile_count) {
      return false;
    }
    from_rt_constants[0] = dump_base | (tile_count << 16);
    from_rt_constants[1] =
        uint32_t(rectangles.size()) |
        (uint32_t(!::cvars::depth_float24_convert_in_pixel_shader &&
                  ::cvars::depth_float24_round)
         << 8) |
        (draw_util::GetD3D10SampleIndexForGuest2xMSAA(
             0, render_target_cache_.msaa_2x_supported_)
         << 16) |
        (draw_util::GetD3D10SampleIndexForGuest2xMSAA(
             1, render_target_cache_.msaa_2x_supported_)
         << 20);
    for (size_t i = 0; i < rectangles.size(); ++i) {
      const ResolveCopyDumpRectangle& rectangle = rectangles[i];
      auto* rt = static_cast<MetalRenderTargetCache::MetalRenderTarget*>(
          rectangle.render_target);
      const RenderTargetKey rt_key = rt->key();
      // The packing (XE_RESOLVE_FROM_RT_PACK_*) of the view as the dump
      // shader packs it, and the view's kind: float, integer, depth.
      uint32_t pack;
      enum class ViewKind { kFloat, kUint, kDepth } view_kind = ViewKind::kUint;
      MTL::Texture* texture;
      MTL::Texture* stencil_texture = nullptr;
      if (rt_key.is_depth) {
        pack =
            rt_key.GetDepthFormat() == xenos::DepthRenderTargetFormat::kD24FS8
                ? 8
                : 7;
        view_kind = ViewKind::kDepth;
        texture = rt->texture();
        stencil_texture = render_target_cache_.GetStencilTextureView(rt);
        if (!stencil_texture) {
          return false;
        }
      } else {
        switch (rt_key.GetColorFormat()) {
          case xenos::ColorRenderTargetFormat::k_8_8_8_8:
            pack = 4;
            view_kind = ViewKind::kFloat;
            break;
          case xenos::ColorRenderTargetFormat::k_2_10_10_10:
          case xenos::ColorRenderTargetFormat::k_2_10_10_10_AS_10_10_10_10:
            pack = 5;
            view_kind = ViewKind::kFloat;
            break;
          case xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT:
          case xenos::ColorRenderTargetFormat::
              k_2_10_10_10_FLOAT_AS_16_16_16_16:
            pack = 6;
            view_kind = ViewKind::kFloat;
            break;
          case xenos::ColorRenderTargetFormat::k_16_16:
          case xenos::ColorRenderTargetFormat::k_16_16_FLOAT:
            pack = 1;
            break;
          case xenos::ColorRenderTargetFormat::k_16_16_16_16:
          case xenos::ColorRenderTargetFormat::k_16_16_16_16_FLOAT:
            pack = 2;
            break;
          case xenos::ColorRenderTargetFormat::k_32_FLOAT:
            pack = 0;
            break;
          case xenos::ColorRenderTargetFormat::k_32_32_FLOAT:
            pack = 3;
            break;
          default:
            // 8_8_8_8_GAMMA's dump packing isn't reproduced.
            return false;
        }
        texture = view_kind == ViewKind::kFloat ? rt->texture()
                                                : rt->transfer_texture();
      }
      // The textures have the format and sample count the cache made them
      // with for the key.
      const bool multisampled = rt_key.msaa_samples != xenos::MsaaSamples::k1X;
      if (!texture || !rt_key.GetPitchTiles() ||
          rt_key.GetPitchTiles() > 0xFFFFu ||
          texture->width() < rt_key.GetWidth()) {
        return false;
      }
      // The tiles of the resolve's span the render target owns, from the
      // span's first tile.
      const uint32_t begin =
          rectangle.row_first * dump_pitch + rectangle.row_first_start;
      const uint32_t end =
          (rectangle.row_first + rectangle.rows - 1) * dump_pitch +
          rectangle.row_last_end;
      if (!rectangle.rows || begin >= end || end > 0xFFFFu) {
        return false;
      }
      // The last of them has to be in the texture.
      const uint32_t last_tile =
          (dump_base + end - 1 + tile_count - rt_key.base_tiles) % tile_count;
      if (texture->height() < ((last_tile / rt_key.GetPitchTiles() + 1) *
                               xenos::kEdramTileHeightSamples) >>
          uint32_t(rt_key.msaa_samples >= xenos::MsaaSamples::k2X)) {
        return false;
      }
      // Its texture slot: two of each color kind, one depth of each sample
      // count, the same render target sharing one.
      uint32_t slot;
      if (view_kind == ViewKind::kDepth) {
        slot = kFromRenderTargetTextureDepth + (multisampled ? 2 : 0);
        if (from_rt_textures[slot] && from_rt_textures[slot] != texture) {
          return false;
        }
        from_rt_textures[slot + 1] = stencil_texture;
      } else {
        slot = (view_kind == ViewKind::kUint ? 2 : 0) + (multisampled ? 4 : 0);
        if (from_rt_textures[slot] && from_rt_textures[slot] != texture) {
          ++slot;
          if (from_rt_textures[slot] && from_rt_textures[slot] != texture) {
            return false;
          }
        }
      }
      from_rt_textures[slot] = texture;
      from_rt_constants[4 + 3 * i] = begin | (end << 16);
      from_rt_constants[5 + 3 * i] =
          rt_key.base_tiles | (rt_key.GetPitchTiles() << 16);
      from_rt_constants[6 + 3 * i] =
          pack | (uint32_t(rt_key.msaa_samples) << 8) |
          (view_kind != ViewKind::kDepth ? (slot & 1) << 12 : 0);
    }
    if (MTL::ComputePipelineState* specialized_pipeline =
            GetSpecializedPipeline(
                size_t(from_rt_pipeline_index),
                rectangles.size() == 1 ? from_rt_constants[6] | (1u << 16) : 0,
                copy_shader_constants)) {
      rgb10_pipeline = specialized_pipeline;
    }
    return true;
  };
  auto set_up_direct_kind = [&]() -> bool {
    const DirectResolveKind direct_kind =
        rgba16_1x               ? DirectResolveKind::kRgba16_1x
        : rgb10f_rgba16_average ? DirectResolveKind::kRgb10fRgba16_Msaa
        : rgb10f_rgba16_1x      ? DirectResolveKind::kRgb10fRgba16_1x
        : rgb10_4x_average      ? DirectResolveKind::kRgb10_4x
        : full32_1x             ? DirectResolveKind::kFull32_1x
                                : DirectResolveKind::kRgb10f_1x;
    size_t direct_index = size_t(direct_kind) * 2 + (refresh_texture ? 1 : 0);
    rgb10_pipeline = direct_resolve_pipelines_[direct_index];
    if (rectangles.size() != 1 || !rectangles[0].render_target ||
        !rgb10_pipeline || !group_count_x || !group_count_y) {
      return false;
    }
    auto* rt = static_cast<MetalRenderTargetCache::MetalRenderTarget*>(
        rectangles[0].render_target);
    const RenderTargetKey rt_key = rt->key();
    rgb10_source = rgba16_1x ? rt->transfer_texture() : rt->texture();
    const draw_util::ResolveEdramInfo& edram_info =
        resolve_info.color_edram_info;
    // A 4x average of tiles a 1x render target owns reads the 4x view's
    // samples as the 1x pixels the EDRAM layout places them at.
    const bool rgb10f_rgba16_4x_from_1x =
        rgb10f_rgba16_average &&
        edram_info.msaa_samples == xenos::MsaaSamples::k4X &&
        rt_key.msaa_samples == xenos::MsaaSamples::k1X;
    if (rgb10f_rgba16_4x_from_1x) {
      direct_index = size_t(DirectResolveKind::kRgb10fRgba16_4xFrom1x) * 2 +
                     (refresh_texture ? 1 : 0);
      rgb10_pipeline = direct_resolve_pipelines_[direct_index];
      if (!rgb10_pipeline) {
        return false;
      }
    }
    // The shader reads resolve pixel p at render target texel p + origin,
    // which holds while the resolve's rows are the render target's rows: the
    // same pitch, a base at or after the render target's, not wrapping around
    // EDRAM. The rgb10f-1x copy converts the floats of an RGBA16Float render
    // target the way the dump does, which needs the render target to hold the
    // source format, not just its layout.
    const xenos::MsaaSamples source_msaa_samples =
        rgb10_4x_average ? xenos::MsaaSamples::k4X
        : rgb10f_rgba16_average && !rgb10f_rgba16_4x_from_1x
            ? edram_info.msaa_samples
            : xenos::MsaaSamples::k1X;
    // 2x render targets are 4x where the device has no 2x.
    const NS::UInteger source_sample_count =
        source_msaa_samples == xenos::MsaaSamples::k1X ? 1
        : source_msaa_samples == xenos::MsaaSamples::k2X
            ? (render_target_cache_.msaa_2x_supported_ ? 2 : 4)
            : 4;
    if (source_msaa_samples == xenos::MsaaSamples::k2X) {
      rgb10_host_samples = draw_util::GetD3D10SampleIndexForGuest2xMSAA(
                               0, render_target_cache_.msaa_2x_supported_) |
                           (draw_util::GetD3D10SampleIndexForGuest2xMSAA(
                                1, render_target_cache_.msaa_2x_supported_)
                            << 8);
    } else if (source_msaa_samples == xenos::MsaaSamples::k4X) {
      // The guest 4x sample numbering matches the host one.
      rgb10_host_samples = 0x03020100u;
    }
    // The generic 1x conversion packs the pixels as the resolve's source
    // format, so the render target has to hold that format, apart from the
    // variants with the same packing.
    const auto source_format =
        xenos::ColorRenderTargetFormat(edram_info.format);
    const xenos::ColorRenderTargetFormat rt_format = rt_key.GetColorFormat();
    auto is_rgb10 = [](xenos::ColorRenderTargetFormat format) {
      return format == xenos::ColorRenderTargetFormat::k_2_10_10_10 ||
             format ==
                 xenos::ColorRenderTargetFormat::k_2_10_10_10_AS_10_10_10_10;
    };
    auto is_rgb10f = [](xenos::ColorRenderTargetFormat format) {
      return format == xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT ||
             format == xenos::ColorRenderTargetFormat::
                           k_2_10_10_10_FLOAT_AS_16_16_16_16;
    };
    const bool full32_1x_format_matches =
        source_format == xenos::ColorRenderTargetFormat::k_8_8_8_8
            ? rt_format == xenos::ColorRenderTargetFormat::k_8_8_8_8
        : is_rgb10(source_format) ? is_rgb10(rt_format)
                                  : is_rgb10f(rt_format);
    const MTL::PixelFormat source_pixel_format =
        rgba16_1x ? MTL::PixelFormatRGBA16Uint
        : rgb10_4x_average || (full32_1x && is_rgb10(source_format))
            ? MTL::PixelFormatRGB10A2Unorm
        : full32_1x &&
                source_format == xenos::ColorRenderTargetFormat::k_8_8_8_8
            ? MTL::PixelFormatRGBA8Unorm
            : MTL::PixelFormatRGBA16Float;
    if (!rgb10_source || rt_key.is_depth ||
        rt_key.msaa_samples != source_msaa_samples ||
        rt_key.Is64bpp() != rgba16_1x ||
        rgb10_source->pixelFormat() != source_pixel_format ||
        rgb10_source->sampleCount() != source_sample_count ||
        ((rgb10f_1x || rgb10f_rgba16_average) &&
         rt_key.GetColorFormat() !=
             xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT &&
         rt_key.GetColorFormat() != xenos::ColorRenderTargetFormat::
                                        k_2_10_10_10_FLOAT_AS_16_16_16_16) ||
        (full32_1x && !full32_1x_format_matches) ||
        (rgba16_1x && rt_key.GetColorFormat() !=
                          xenos::ColorRenderTargetFormat::k_16_16_16_16) ||
        !edram_info.pitch_tiles ||
        rt_key.GetPitchTiles() != edram_info.pitch_tiles) {
      return false;
    }
    // 64bpp tiles are half as wide in pixels, and so are 4x ones, which are
    // also half as tall as 1x ones, like 2x ones.
    // The origin is in the resolve's pixels, which are the 4x view's when
    // its samples are read from a 1x render target.
    const xenos::MsaaSamples origin_msaa_samples = rgb10f_rgba16_4x_from_1x
                                                       ? xenos::MsaaSamples::k4X
                                                       : source_msaa_samples;
    const uint32_t tile_width =
        xenos::kEdramTileWidthSamples >>
        uint32_t(origin_msaa_samples >= xenos::MsaaSamples::k4X || rgba16_1x);
    const uint32_t tile_height =
        xenos::kEdramTileHeightSamples >>
        uint32_t(origin_msaa_samples >= xenos::MsaaSamples::k2X);
    // The resolve's base is below the render target's when the window offset
    // of a strip is in the render target's base.
    const uint32_t base_delta =
        rt_key.GetNonWrappedTileIndex(edram_info.base_tiles,
                                      render_target_cache_.edram_tile_count()) -
        rt_key.base_tiles;
    rgb10_origin[0] = base_delta % edram_info.pitch_tiles * tile_width +
                      resolve_info.coordinate_info.edram_offset_x_div_8 * 8;
    rgb10_origin[1] = base_delta / edram_info.pitch_tiles * tile_height +
                      resolve_info.coordinate_info.edram_offset_y_div_8 * 8;
    const uint32_t width = resolve_info.coordinate_info.width_div_8 * 8;
    const uint32_t height = resolve_info.height_div_8 * 8;
    // A 4x view's pixel covers 2x2 1x pixels.
    const uint32_t source_scale = rgb10f_rgba16_4x_from_1x ? 2 : 1;
    if (rgb10_origin[0] + width > edram_info.pitch_tiles * tile_width ||
        (rgb10_origin[0] + width) * source_scale > rgb10_source->width() ||
        (rgb10_origin[1] + height) * source_scale > rgb10_source->height()) {
      return false;
    }
    if (MTL::ComputePipelineState* specialized_pipeline =
            GetSpecializedPipeline(
                kFromRenderTargetPipelineCount + direct_index, 0,
                copy_shader_constants)) {
      rgb10_pipeline = specialized_pipeline;
    }
    return true;
  };
  bool full_from_render_target = false;
  if (copy_from_render_target && !(direct_kind && set_up_direct_kind())) {
    if (!from_render_target_candidate || !set_up_from_render_target()) {
      return false;
    }
    full_from_render_target = true;
  }

  // Every pipeline and source has to resolve before anything is encoded -
  // skipping a rectangle partway through would leave its part of the
  // destination stale, with nothing to say so.
  struct Source {
    MTL::ComputePipelineState* pipeline;
    MTL::Texture* texture;
    MTL::Texture* stencil_texture;
  };
  std::vector<Source> sources;
  sources.reserve(rectangles.size());
  for (const ResolveCopyDumpRectangle& rectangle : rectangles) {
    if (copy_from_render_target) {
      break;
    }
    auto* rt = static_cast<MetalRenderTargetCache::MetalRenderTarget*>(
        rectangle.render_target);
    if (!rt) {
      return false;
    }
    RenderTargetKey rt_key = rt->key();
    EdramDumpShaderKey shader_key;
    shader_key.is_depth = rt_key.is_depth;
    shader_key.resource_format = rt_key.resource_format;
    shader_key.msaa_samples = rt_key.msaa_samples;
    shader_key.direct_resolve = 1;
    shader_key.conditional_guest_store = true;
    shader_key.direct_resolve_texture = refresh_texture != nullptr;
    shader_key.direct_resolve_texture_aliases = refresh_alias_count;
    shader_key.direct_resolve_cross_depth_color =
        rt_key.is_depth != uint32_t(resolve_info.IsCopyingDepth());
    shader_key.direct_resolve_texture_depth_float =
        refresh_texture && resolve_info.IsCopyingDepth() && refresh_depth_float;
    shader_key.direct_resolve_texture_raw_aliases = refresh_raw_count;
    shader_key.direct_resolve_average = resolve_average;
    shader_key.direct_resolve_samples_as_pixels =
        rt_key.msaa_samples != resolve_msaa_samples;
    Source source;
    source.pipeline = render_target_cache_.GetOrCreateDumpPipeline(shader_key);
    // The source is the ownership transfer view, whose format the shader was
    // emitted against - an integer one for the formats where exact bits matter.
    source.stencil_texture = nullptr;
    if (rt_key.is_depth) {
      source.texture = rt->texture();
      source.stencil_texture = render_target_cache_.GetStencilTextureView(rt);
      if (!source.stencil_texture) {
        return false;
      }
    } else {
      bool source_is_uint = false;
      render_target_cache_.GetColorOwnershipTransferPixelFormat(
          rt_key.GetColorFormat(), &source_is_uint);
      source.texture = source_is_uint ? rt->transfer_texture() : rt->texture();
    }
    if (!source.pipeline || !source.texture) {
      return false;
    }
    sources.push_back(source);
  }

  // The GPU is about to overwrite this range, so any CPU-side data has to be
  // uploaded first, as it is for the resolve copy.
  if (!shared->RequestRangeForWrite(resolve_info.copy_dest_extent_start,
                                    resolve_info.copy_dest_extent_length)) {
    XELOGE(
        "MetalRenderTargetCache::DirectResolveRenderTargets: RequestRange "
        "failed for 0x{:08X} len {}",
        resolve_info.copy_dest_extent_start,
        resolve_info.copy_dest_extent_length);
    return false;
  }

  ScopedAutoreleasePool autorelease_pool;
  bool owns_command_buffer = false;
  MTL::CommandBuffer* cmd = command_buffer;
  if (!cmd) {
    cmd = command_processor_.CreateAccountedCommandBuffer(
        MetalCommandProcessor::CommandBufferKind::kRenderTargetResolve);
    if (!cmd) {
      return false;
    }
    owns_command_buffer = true;
  }
  // In the current command buffer, share the compute encoder with the
  // resolves and texture loads around this one.
  MetalBufferHazards::Encoder own_hazards;
  MetalBufferHazards::Encoder* hazards = &own_hazards;
  MTL::ComputeCommandEncoder* encoder =
      command_processor_.BeginSharedComputeEncoder(cmd, &hazards,
                                                   MetalWork::kResolve);
  bool shared_encoder = encoder != nullptr;
  if (!shared_encoder) {
    command_processor_.EndSharedComputeEncoder(cmd);
    encoder = command_processor_.NewComputeEncoder(cmd, MetalWork::kResolve);
  }
  if (!encoder) {
    if (owns_command_buffer) {
      command_processor_.DiscardAccountedCommandBuffer(
          cmd, MetalCommandProcessor::CommandBufferKind::kRenderTargetResolve);
    }
    return false;
  }

  if (shared->hazards()) {
    if (!shared_encoder) {
      own_hazards.Begin(*shared->hazards(), cmd, encoder);
    }
    if (hazards->Access(resolve_info.copy_dest_extent_start,
                        resolve_info.copy_dest_extent_length, true)) {
      encoder->memoryBarrier(MTL::BarrierScopeBuffers);
    }
  }

  bool encode_failed = false;
  if (copy_from_render_target) {
    // The kernel declares the origin binding as a writable device buffer, so
    // it is passed in a buffer slice like the other internal compute
    // constants.
    // The origin, then, for the refresh, the texture's width with the row
    // offset above it, and its logical height with the alias count and, in
    // the top byte, the column offset in 32-texel tiles - after the host
    // sample indices for the 64bpp averages, which the 32bpp four-sample one
    // doesn't read.
    const uint32_t refresh_constants[2] = {
        refresh_texture
            ? uint32_t(refresh_texture->width()) | (refresh_offset_y << 16)
            : 0,
        refresh_texture
            ? uint32_t(refresh_texture->height()) |
                  (refresh_alias_count << 16) | (refresh_offset_x >> 5 << 24)
            : 0};
    uint32_t rgb10_constants[5] = {rgb10_origin[0], rgb10_origin[1]};
    if (rgb10f_rgba16_average) {
      rgb10_constants[2] = rgb10_host_samples;
      rgb10_constants[3] = refresh_constants[0];
      rgb10_constants[4] = refresh_constants[1];
    } else if (refresh_texture) {
      rgb10_constants[2] = refresh_constants[0];
      rgb10_constants[3] = refresh_constants[1];
    } else {
      rgb10_constants[2] = rgb10_host_samples;
    }
    from_rt_constants[2] = refresh_constants[0];
    from_rt_constants[3] = refresh_constants[1];
    const void* constants =
        full_from_render_target
            ? static_cast<const void*>(from_rt_constants.data())
            : static_cast<const void*>(rgb10_constants);
    const size_t constants_size = full_from_render_target
                                      ? sizeof(from_rt_constants)
                                      : sizeof(rgb10_constants);
    MTL::Buffer* origin_buffer = nullptr;
    NS::UInteger origin_offset = 0;
    if (command_processor_.AcquireSpirvArgumentBufferSlice(
            constants_size, kInternalComputeSliceAlignment, &origin_buffer,
            &origin_offset)) {
      std::memcpy(
          static_cast<uint8_t*>(origin_buffer->contents()) + origin_offset,
          constants, constants_size);
      encoder->setComputePipelineState(rgb10_pipeline);
      encoder->setBytes(&copy_shader_constants, sizeof(copy_shader_constants),
                        0);
      encoder->setBuffer(dest_buffer, 0, 1);
      encoder->setBuffer(origin_buffer, origin_offset, 2);
      if (command_processor_.resolve_writes().CanTrack() &&
          (refresh_texture || full_from_render_target) &&
          !owns_command_buffer) {
        auto* words = reinterpret_cast<uint32_t*>(
            static_cast<uint8_t*>(origin_buffer->contents()) + origin_offset);
        // Only the specialized multisample conversion has a sample
        // index word between its origin and its refresh constants.
        uint32_t height_index =
            rgb10f_rgba16_average && !full_from_render_target ? 4 : 3;
        command_processor_.resolve_writes().SetFlag(
            words + height_index, DeferredResolveWrites::kSkipStore);
      }
      // The source textures, then the refresh ones.
      uint32_t refresh_first_texture = 1;
      if (full_from_render_target) {
        for (uint32_t i = 0; i < kFromRenderTargetTextureCount; ++i) {
          // Slots the resolve doesn't read stay unbound.
          MTL::Texture* texture = from_rt_textures[i];
          if (texture) {
            encoder->useResource(texture, MTL::ResourceUsageRead);
          }
          encoder->setTexture(texture, i);
        }
        refresh_first_texture = kFromRenderTargetTextureCount;
      } else {
        encoder->setTexture(rgb10_source, 0);
        encoder->useResource(rgb10_source, MTL::ResourceUsageRead);
      }
      if (refresh_texture) {
        encoder->setTexture(refresh_texture, refresh_first_texture);
        // The Slang kernels declare all slots, even when their count is zero.
        for (uint32_t i = 0;
             i < MetalTextureCache::ResolveTextureRefreshTarget::kMaxAliases;
             ++i) {
          encoder->setTexture(i < refresh_alias_count ? refresh_textures[1 + i]
                                                      : refresh_texture,
                              refresh_first_texture + 1 + i);
        }
      }
      encoder->dispatchThreadgroups(
          MTL::Size::Make(group_count_x, group_count_y, 1),
          MTL::Size::Make(8, 8, 1));
    } else {
      encode_failed = true;
    }
  }
  EdramDumpShaderPitches pitches;
  pitches.dest_pitch = dump_pitch;

  // Constant across the resolve, unlike the pitches and offsets.
  uint32_t push_constants[kEdramDumpShaderPushConstantCount] = {};
  push_constants[kEdramDumpShaderPushConstantResolveEdramInfo] =
      copy_shader_constants.dest_relative.edram_info.packed;
  push_constants[kEdramDumpShaderPushConstantResolveCoordinateInfo] =
      copy_shader_constants.dest_relative.coordinate_info.packed;
  push_constants[kEdramDumpShaderPushConstantResolveDestInfo] =
      copy_shader_constants.dest_relative.dest_info.value;
  push_constants[kEdramDumpShaderPushConstantResolveDestCoordinateInfo] =
      copy_shader_constants.dest_relative.dest_coordinate_info.packed;
  push_constants[kEdramDumpShaderPushConstantResolveDestBase] =
      copy_shader_constants.dest_base;
  push_constants[kEdramDumpShaderPushConstantResolveHeightDiv8] =
      resolve_info.height_div_8;
  if (refresh_texture) {
    push_constants[kEdramDumpShaderPushConstantResolveTextureWidth] =
        uint32_t(refresh_texture->width()) | (refresh_offset_y << 16);
    push_constants[kEdramDumpShaderPushConstantResolveTextureHeight] =
        uint32_t(refresh_texture->height()) | (refresh_offset_x >> 5 << 24);
    encoder->setTexture(refresh_texture, 1);
    encoder->useResource(refresh_texture, MTL::ResourceUsageWrite);
    for (uint32_t i = 0; i < refresh_alias_count; ++i) {
      encoder->useResource(refresh_textures[1 + i], MTL::ResourceUsageWrite);
      // The Slang paths bound 2..4 above; generic refresh reserves 2 for
      // stencil.
      if (!copy_from_render_target) {
        encoder->setTexture(refresh_textures[1 + i],
                            kResolveRefreshMslFirstAliasTexture + i);
      }
    }
  }

  for (size_t rectangle_index = 0;
       !copy_from_render_target && rectangle_index < rectangles.size() &&
       !encode_failed;
       ++rectangle_index) {
    const ResolveCopyDumpRectangle& rect = rectangles[rectangle_index];
    RenderTargetKey rt_key =
        static_cast<MetalRenderTargetCache::MetalRenderTarget*>(
            rect.render_target)
            ->key();
    MTL::Texture* source_texture = sources[rectangle_index].texture;
    MTL::Texture* stencil_texture = sources[rectangle_index].stencil_texture;

    encoder->setComputePipelineState(sources[rectangle_index].pipeline);
    encoder->setTexture(source_texture, 0);
    if (stencil_texture) {
      encoder->setTexture(stencil_texture, 2);
    }
    encoder->setBuffer(dest_buffer, 0, 1);

    pitches.source_pitch = rt_key.GetPitchTiles();
    push_constants[kEdramDumpShaderPushConstantPitches] = pitches.pitches;

    // Tiles cover this many destination pixels, which is what the dispatch is
    // sized in - in the resolve's layout, which differs from the render
    // target's when a 1x resolve reads a 4x one's samples as pixels.
    uint32_t tile_pixels_x =
        (xenos::kEdramTileWidthSamples >> uint32_t(rt_key.Is64bpp())) >>
        uint32_t(resolve_msaa_samples >= xenos::MsaaSamples::k4X);
    uint32_t tile_pixels_y =
        xenos::kEdramTileHeightSamples >>
        uint32_t(resolve_msaa_samples >= xenos::MsaaSamples::k2X);
    uint32_t pixels_per_thread = GetEdramDumpShaderResolvePixelsPerThread(
        rt_key.Is64bpp(), resolve_average, true);

    ResolveCopyDumpRectangle::SourceDispatch
        dispatches[ResolveCopyDumpRectangle::kMaxSourceDispatches];
    uint32_t dispatch_count = rect.GetSourceDispatches(
        dump_base, dump_pitch, dump_row_length_used,
        render_target_cache_.edram_tile_count(), dispatches);
    for (uint32_t i = 0; i < dispatch_count; ++i) {
      const ResolveCopyDumpRectangle::SourceDispatch& dispatch = dispatches[i];
      uint32_t dispatch_first_tile = dump_base + dispatch.offset;
      EdramDumpShaderOffsets offsets;
      offsets.dispatch_first_tile = dispatch.source_first_tile;
      offsets.source_base_tiles = rt_key.base_tiles;
      push_constants[kEdramDumpShaderPushConstantOffsets] = offsets.offsets;

      // Where the dispatch starts in the resolve's tile grid, which the
      // threads place themselves against.
      uint32_t dispatch_tile_relative =
          dispatch_first_tile -
          copy_shader_constants.dest_relative.edram_info.base_tiles;
      EdramDumpShaderResolveDispatchTile dispatch_tile;
      dispatch_tile.tile_x = dispatch_tile_relative % dump_pitch;
      dispatch_tile.tile_y = dispatch_tile_relative / dump_pitch;
      push_constants[kEdramDumpShaderPushConstantResolveDispatchTile] =
          dispatch_tile.packed;

      // One flag can cancel exactly one complete dispatch. Multiple owners
      // or multiple boundary dispatches take the normal path.
      MTL::Buffer* late_buffer = nullptr;
      NS::UInteger late_offset = 0;
      if (command_processor_.resolve_writes().CanTrack() &&
          !owns_command_buffer && rectangles.size() == 1 &&
          dispatch_count == 1 &&
          command_processor_.AcquireSpirvArgumentBufferSlice(
              sizeof(push_constants), kInternalComputeSliceAlignment,
              &late_buffer, &late_offset)) {
        auto* words = reinterpret_cast<uint32_t*>(
            static_cast<uint8_t*>(late_buffer->contents()) + late_offset);
        std::memcpy(words, push_constants, sizeof(push_constants));
        command_processor_.resolve_writes().SetFlag(
            words + kEdramDumpShaderPushConstantResolveTextureHeight,
            DeferredResolveWrites::kSkipStore);
        encoder->setBuffer(late_buffer, late_offset, 0);
      } else {
        encoder->setBytes(push_constants, sizeof(push_constants), 0);
      }

      uint32_t threads_x =
          (dispatch.width_tiles * tile_pixels_x + (pixels_per_thread - 1)) /
          pixels_per_thread;
      encoder->dispatchThreadgroups(
          MTL::Size::Make(
              (threads_x + (kEdramDumpShaderResolveThreadsPerGroupX - 1)) /
                  kEdramDumpShaderResolveThreadsPerGroupX,
              (dispatch.height_tiles * tile_pixels_y +
               (kEdramDumpShaderResolveThreadsPerGroupY - 1)) /
                  kEdramDumpShaderResolveThreadsPerGroupY,
              1),
          MTL::Size::Make(kEdramDumpShaderResolveThreadsPerGroupX,
                          kEdramDumpShaderResolveThreadsPerGroupY, 1));
    }
  }

  if (!shared_encoder) {
    own_hazards.End();
    encoder->endEncoding();
  }
  if (owns_command_buffer) {
    command_processor_.CommitAndAwait(
        cmd, MetalCommandProcessor::GpuWaitReason::kResolve);
  }
  // cmd is autoreleased from commandBuffer() - do not release
  if (encode_failed) {
    // Whatever was encoded wrote part of the destination, but the round trip
    // the caller falls back to rewrites all of it, and later encoders in this
    // command buffer run after these.
    XELOGE(
        "MetalRenderTargetCache::DirectResolveRenderTargets: out of shader "
        "argument space, falling back to the EDRAM round trip");
    return false;
  }
  return true;
}

namespace {

const char* const kTileResolveKernelNames[] = {"8888",
                                               "16_16Float",
                                               "32Float",
                                               "16_16_16_16Float",
                                               "32_32Float",
                                               "8888Gamma",
                                               "RGB10",
                                               "RGB10Float",
                                               "16_16_16_16",
                                               "8888Average4",
                                               "8888GammaAverage4",
                                               "RGB10Average4",
                                               "RGB10FloatToRGB10",
                                               "RGB10FloatAsRGB10Average4",
                                               "8888Average2",
                                               "RGB10FloatToRGBA16Float",
                                               "RGB10FloatAverage4",
                                               "RGBA16FloatToFixed",
                                               "RGB10Average2",
                                               "FloatToHalf2",
                                               "RG16ToR16F",
                                               "FloatToHalf4",
                                               "8888Pair",
                                               "ConvertTo8",
                                               "ConvertTo32",
                                               "ConvertTo64"};

// The largest tile area Metal allows at each sample count (Metal feature set
// tables) - a 4x pass with 32x32 tiles hung the GPU without validation.
uint32_t GetMaxTileArea(uint32_t sample_count) {
  switch (sample_count) {
    case 1:
    case 2:
      return 32 * 32;
    case 4:
      return 32 * 16;
    case 8:
      return 16 * 16;
    default:
      return 0;
  }
}

}  // namespace

MTL::RenderPipelineState* MetalResolveEncoder::GetOrCreateTileResolvePipeline(
    MTL::RenderPassDescriptor* pass_descriptor, uint32_t color_index,
    TileResolveKernel kernel, uint32_t sample_count, uint32_t refresh_count,
    uint32_t conversion) {
  // The pass's color formats, 10 bits each, then the color index (2 bits),
  // the kernel (5 bits), the samples (4 bits), the refresh count (3 bits) and
  // the formats of a conversion.
  uint64_t key = 0;
  MTL::PixelFormat formats[xenos::kMaxColorRenderTargets];
  const MetalRenderTargetCache::RenderPassTextures textures =
      render_target_cache_.GetRenderPassTextures(pass_descriptor);
  for (uint32_t i = 0; i < xenos::kMaxColorRenderTargets; ++i) {
    MTL::Texture* texture = textures.color[i];
    formats[i] = texture ? texture->pixelFormat() : MTL::PixelFormatInvalid;
    if (uint32_t(formats[i]) >= 1024) {
      return nullptr;
    }
    key |= uint64_t(formats[i]) << (10 * i);
  }
  static_assert(uint32_t(TileResolveKernel::kCount) <= 32);
  key |= uint64_t(color_index) << 40 | uint64_t(kernel) << 42 |
         uint64_t(sample_count) << 47 | uint64_t(refresh_count) << 51 |
         uint64_t(conversion) << 54;
  auto it = tile_resolve_pipelines_.find(key);
  if (it != tile_resolve_pipelines_.end()) {
    return it->second;
  }

  MTL::RenderPipelineState* pipeline = nullptr;
  if (GetTileResolveLibrary()) {
    std::string function_name = std::string("xe_tile_resolve_") +
                                kTileResolveKernelNames[uint32_t(kernel)] +
                                "_" + std::to_string(color_index);
    MTL::FunctionConstantValues* constant_values =
        MTL::FunctionConstantValues::alloc()->init();
    const uint32_t source_format = conversion & 7;
    const uint32_t dest_format = conversion >> 3;
    constant_values->setConstantValue(&refresh_count, MTL::DataTypeUInt,
                                      NS::UInteger(0));
    constant_values->setConstantValue(&source_format, MTL::DataTypeUInt,
                                      NS::UInteger(1));
    constant_values->setConstantValue(&dest_format, MTL::DataTypeUInt,
                                      NS::UInteger(2));
    NS::Error* function_error = nullptr;
    MTL::Function* function = tile_resolve_library_->newFunction(
        NS::String::string(function_name.c_str(), NS::UTF8StringEncoding),
        constant_values, &function_error);
    constant_values->release();
    if (!function) {
      XELOGE("tresolve: failed to specialize {}: {}", function_name,
             function_error && function_error->localizedDescription()
                 ? function_error->localizedDescription()->utf8String()
                 : "unknown error");
    }
    MTL::TileRenderPipelineDescriptor* descriptor =
        MTL::TileRenderPipelineDescriptor::alloc()->init();
    if (function && descriptor) {
      descriptor->setTileFunction(function);
      descriptor->setRasterSampleCount(sample_count);
      descriptor->setThreadgroupSizeMatchesTileSize(true);
      for (uint32_t i = 0; i < xenos::kMaxColorRenderTargets; ++i) {
        descriptor->colorAttachments()->object(i)->setPixelFormat(formats[i]);
      }
      NS::Error* error = nullptr;
      pipeline = device_->newRenderPipelineState(
          descriptor, MTL::PipelineOptionNone, nullptr, &error);
      if (!pipeline) {
        XELOGE("tresolve: failed to create {}: {}", function_name,
               error && error->localizedDescription()
                   ? error->localizedDescription()->utf8String()
                   : "unknown error");
      }
    }
    if (descriptor) {
      descriptor->release();
    }
    if (function) {
      function->release();
    }
  }
  tile_resolve_pipelines_.emplace(key, pipeline);
  return pipeline;
}

void MetalResolveEncoder::FlushTileResolve(MTL::RenderCommandEncoder* encoder) {
  if (pending_tile_.encoder) {
    assert_true(encoder == pending_tile_.encoder);
    encoder->dispatchThreadsPerTile(
        MTL::Size::Make(encoder->tileWidth(), encoder->tileHeight(), 1));
    pending_tile_ = {};
  }
}

const char* MetalResolveEncoder::TileResolveInOpenPass(
    const draw_util::ResolveInfo& resolve_info,
    draw_util::ResolveCopyShaderIndex copy_shader,
    const draw_util::ResolveCopyShaderConstants& copy_shader_constants,
    uint32_t dump_base, uint32_t dump_row_length_used, uint32_t dump_rows,
    uint32_t dump_pitch, std::span<MTL::Texture* const> refresh_textures,
    uint32_t refresh_offset_x, uint32_t refresh_offset_y,
    size_t post_pass_resolves_count, PostPassTileResolveCopy* refresh_copy_out,
    bool* has_refresh_copy_out, bool& keep_source_out) {
  if (has_refresh_copy_out) {
    *has_refresh_copy_out = false;
  }
  if (!device_->supportsFamily(MTL::GPUFamilyApple4)) {
    return "family";
  }
  if (resolve_info.IsCopyingDepth()) {
    return "depth";
  }
  // Only set under resolution scaling, which takes the EDRAM path, but the
  // tile kernels don't fill.
  if (copy_shader_constants.dest_relative.coordinate_info
          .fill_half_pixel_offset) {
    return "half_pixel_fill";
  }
  // A single signed fixed-point sample converted to a half.
  const auto copy_key = GetResolveCopyKey(copy_shader_constants);
  const auto& copy_dest = copy_shader_constants.dest_relative.dest_info;
  const bool rg16_to_r16f =
      copy_shader == draw_util::ResolveCopyShaderIndex::kFull16bpp &&
      copy_key.edram == EdramKey(Format::k_16_16) && copy_key.sample == 0 &&
      copy_dest.copy_dest_format == xenos::ColorFormat::k_16_FLOAT &&
      !copy_dest.copy_dest_exp_bias && !copy_dest.copy_dest_swap &&
      uint32_t(copy_dest.copy_dest_endian) <= 1;
  // Each supported conversion has a tile kernel. Fall back for other
  // combinations of format, sample count and sample selection.
  const bool rgba16_1x =
      IsFull64RGBA16OneSample(copy_shader, copy_shader_constants);
  const bool average_4x =
      IsFull32RGBA8FourSampleAverage(copy_shader, copy_shader_constants);
  const bool rgb10_4x =
      IsFull32RGB10FourSampleAverage(copy_shader, copy_shader_constants);
  const bool rgb10f_4x =
      IsFull32RGB10FloatFourSampleAverage(copy_shader, copy_shader_constants);
  const bool to_half =
      IsFull64RGB10FloatToRGBA16Average(copy_shader, copy_shader_constants) &&
      xenos::ColorFormat(
          copy_shader_constants.dest_relative.dest_info.copy_dest_format) ==
          xenos::ColorFormat::k_16_16_16_16_FLOAT;
  const bool half_4x =
      to_half && GetResolveCopyKey(copy_shader_constants).sample == 6;
  const bool four_samples = average_4x || rgb10_4x || rgb10f_4x || half_4x;
  const bool rgb10_2x =
      IsFull32RGB10TwoSampleAverage(copy_shader, copy_shader_constants);
  const bool average_2x =
      (to_half && !half_4x) || rgb10_2x ||
      IsFull32RGBA8TwoSampleAverage(copy_shader, copy_shader_constants);
  const bool rgb10f_1x =
      IsFull32RGB10FloatOneSample(copy_shader, copy_shader_constants);
  const bool rgb10f_rgba16f_1x =
      IsFull64RGB10FloatToRGBA16OneSample(copy_shader, copy_shader_constants) &&
      xenos::ColorFormat(
          copy_shader_constants.dest_relative.dest_info.copy_dest_format) ==
          xenos::ColorFormat::k_16_16_16_16_FLOAT;
  const bool float_to_fixed =
      IsFull64RGBA16FloatToFixed(copy_shader, copy_shader_constants);
  const bool own_kernel = rg16_to_r16f || float_to_fixed || rgba16_1x ||
                          four_samples || average_2x || rgb10f_1x ||
                          rgb10f_rgba16f_1x;
  const uint32_t conversion =
      own_kernel ? 0
                 : GetTileResolveConversion(copy_shader, copy_shader_constants);
  const bool converts = own_kernel || conversion;
  switch (copy_shader) {
    case draw_util::ResolveCopyShaderIndex::kFast32bpp1x2xMSAA:
    case draw_util::ResolveCopyShaderIndex::kFast32bpp4xMSAA:
    case draw_util::ResolveCopyShaderIndex::kFast64bpp1x2xMSAA:
    case draw_util::ResolveCopyShaderIndex::kFast64bpp4xMSAA:
      break;
    default:
      if (!converts) {
        return "kernel";
      }
      break;
  }

  // One render target owning every tile of the resolve.
  using ResolveCopyDumpRectangle =
      MetalRenderTargetCache::ResolveCopyDumpRectangle;
  using RenderTargetKey = MetalRenderTargetCache::RenderTargetKey;
  std::vector<ResolveCopyDumpRectangle> rectangles;
  render_target_cache_.GetResolveCopyRectanglesToDump(
      dump_base, dump_row_length_used, dump_rows, dump_pitch, rectangles);
  if (rectangles.size() != 1 || !rectangles[0].render_target) {
    return "rectangles";
  }
  const ResolveCopyDumpRectangle& rectangle = rectangles[0];
  if (rectangle.row_first || rectangle.rows != dump_rows ||
      rectangle.row_first_start ||
      rectangle.row_last_end != dump_row_length_used) {
    return "partial_owner";
  }
  auto* rt = static_cast<MetalRenderTargetCache::MetalRenderTarget*>(
      rectangle.render_target);
  const RenderTargetKey rt_key = rt->key();
  if (rt_key.is_depth) {
    return "depth";
  }
  // The fast copies of a 2x render target copy one of its samples, which the
  // bit copy kernels read at sample rate.
  const bool fast_copy =
      copy_shader == draw_util::ResolveCopyShaderIndex::kFast32bpp1x2xMSAA ||
      copy_shader == draw_util::ResolveCopyShaderIndex::kFast64bpp1x2xMSAA;
  const bool two_samples = fast_copy && !rgba16_1x && !rgb10f_1x &&
                           rt_key.msaa_samples == xenos::MsaaSamples::k2X;
  const xenos::MsaaSamples msaa_samples = four_samples ? xenos::MsaaSamples::k4X
                                          : two_samples || average_2x
                                              ? xenos::MsaaSamples::k2X
                                              : xenos::MsaaSamples::k1X;
  // The two-sample average reads both host samples, which are the guest's two
  // only where the device has 2x.
  if (rt_key.msaa_samples != msaa_samples ||
      (average_2x && !render_target_cache_.msaa_2x_supported_)) {
    return "msaa";
  }
  uint32_t host_sample = 0;
  if (two_samples) {
    const xenos::CopySampleSelect sample_select =
        copy_shader_constants.dest_relative.dest_coordinate_info
            .copy_sample_select;
    if (sample_select != xenos::CopySampleSelect::k0 &&
        sample_select != xenos::CopySampleSelect::k1) {
      return "msaa";
    }
    host_sample = draw_util::GetD3D10SampleIndexForGuest2xMSAA(
        sample_select == xenos::CopySampleSelect::k1 ? 1 : 0,
        render_target_cache_.msaa_2x_supported_);
  }
  TileResolveKernel kernel;
  MTL::PixelFormat source_format;
  // An aliased owner may have a different format from the resolve source.
  if (rg16_to_r16f && rt_key.GetColorFormat() != Format::k_16_16) {
    return "format";
  }
  switch (rt_key.GetColorFormat()) {
    case xenos::ColorRenderTargetFormat::k_8_8_8_8:
      kernel = average_4x   ? TileResolveKernel::k8888Average4
               : average_2x ? TileResolveKernel::k8888Average2
                            : TileResolveKernel::k8888;
      source_format = MTL::PixelFormatRGBA8Unorm;
      break;
    case xenos::ColorRenderTargetFormat::k_8_8_8_8_GAMMA:
      // Linear in RGBA16Unorm (gamma_render_target_as_unorm16), which the
      // PWL encoding expects: the average, or the bit copy of one sample.
      kernel = average_4x ? TileResolveKernel::k8888GammaAverage4
                          : TileResolveKernel::k8888Gamma;
      source_format = MTL::PixelFormatRGBA16Unorm;
      break;
    case xenos::ColorRenderTargetFormat::k_2_10_10_10:
    case xenos::ColorRenderTargetFormat::k_2_10_10_10_AS_10_10_10_10:
      // A two- or four-sample average, or a bit copy of one sample.
      kernel = rgb10_4x   ? TileResolveKernel::kRGB10Average4
               : rgb10_2x ? TileResolveKernel::kRGB10Average2
                          : TileResolveKernel::kRGB10;
      source_format = MTL::PixelFormatRGB10A2Unorm;
      break;
    case xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT:
    case xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT_AS_16_16_16_16:
      // The bit copy of one sample, the rgb10f-1x conversion, the rgb10-4x
      // average of the bits as the guest resolves them, as 2_10_10_10, or the
      // average of the 7e3 values into 2_10_10_10 or 16_16_16_16_FLOAT.
      kernel = half_4x     ? TileResolveKernel::kFloatToHalf4
               : to_half   ? TileResolveKernel::kFloatToHalf2
               : rgb10_4x  ? TileResolveKernel::kRGB10FloatAsRGB10Average4
               : rgb10f_4x ? TileResolveKernel::kRGB10FloatAverage4
               : rgb10f_1x ? TileResolveKernel::kRGB10FloatToRGB10
               : rgb10f_rgba16f_1x ? TileResolveKernel::kRGB10FloatToRGBA16Float
                                   : TileResolveKernel::kRGB10Float;
      source_format = MTL::PixelFormatRGBA16Float;
      break;
    case xenos::ColorRenderTargetFormat::k_16_16:
      if (!rg16_to_r16f && !conversion) {
        return "format";
      }
      kernel = TileResolveKernel::kRG16ToR16F;
      source_format = MTL::PixelFormatRG16Snorm;
      break;
    case xenos::ColorRenderTargetFormat::k_16_16_FLOAT:
      kernel = TileResolveKernel::k16_16Float;
      source_format = MTL::PixelFormatRG16Float;
      break;
    case xenos::ColorRenderTargetFormat::k_32_FLOAT:
      kernel = TileResolveKernel::k32Float;
      source_format = MTL::PixelFormatR32Float;
      break;
    case xenos::ColorRenderTargetFormat::k_16_16_16_16_FLOAT:
      kernel = float_to_fixed ? TileResolveKernel::kRGBA16FloatToFixed
                              : TileResolveKernel::k16_16_16_16Float;
      source_format = MTL::PixelFormatRGBA16Float;
      break;
    case xenos::ColorRenderTargetFormat::k_32_32_FLOAT:
      kernel = TileResolveKernel::k32_32Float;
      source_format = MTL::PixelFormatRG32Float;
      break;
    case xenos::ColorRenderTargetFormat::k_16_16_16_16:
      // Only the conversion: the bit copy of the raw bits isn't ported.
      if (!rgba16_1x && !conversion) {
        return "format";
      }
      kernel = TileResolveKernel::k16_16_16_16;
      source_format = MTL::PixelFormatRGBA16Snorm;
      break;
    default:
      return "format";
  }
  if (conversion) {
    // By the source format of the conversion.
    static constexpr Format kConversionFormats[] = {
        Format::k_8_8_8_8,          Format::k_8_8_8_8, Format::k_2_10_10_10,
        Format::k_2_10_10_10_FLOAT, Format::k_16_16,   Format::k_16_16_16_16};
    Format format = rt_key.GetColorFormat();
    if (format == Format::k_2_10_10_10_AS_10_10_10_10) {
      format = Format::k_2_10_10_10;
    } else if (format == Format::k_2_10_10_10_FLOAT_AS_16_16_16_16) {
      format = Format::k_2_10_10_10_FLOAT;
    }
    if (format != kConversionFormats[conversion & 7]) {
      return "format";
    }
    switch (xenos::ColorFormat(conversion >> 3)) {
      case xenos::ColorFormat::k_8:
        kernel = TileResolveKernel::kConvertTo8;
        break;
      case xenos::ColorFormat::k_16_16_16_16:
      case xenos::ColorFormat::k_16_16_16_16_FLOAT:
        kernel = TileResolveKernel::kConvertTo64;
        break;
      default:
        kernel = TileResolveKernel::kConvertTo32;
        break;
    }
  }
  // Each conversion kernel is chosen above only for its own copy, and a copy
  // that converts can't be a bit copy.
  if ((to_half && kernel != TileResolveKernel::kFloatToHalf2 &&
       kernel != TileResolveKernel::kFloatToHalf4) ||
      (rgb10_2x && kernel != TileResolveKernel::kRGB10Average2) ||
      (float_to_fixed && kernel != TileResolveKernel::kRGBA16FloatToFixed)) {
    return "format";
  }
  if (converts != (kernel >= TileResolveKernel::kFirstConversion)) {
    return "kernel";
  }
  const bool is_64bpp = rt_key.Is64bpp();
  // What the resolve writes, which a conversion may make wider or narrower
  // than the render target.
  const bool dest_64bpp =
      conversion ? kernel == TileResolveKernel::kConvertTo64
                 : is_64bpp || to_half ||
                       kernel == TileResolveKernel::kRGB10FloatToRGBA16Float;
  // Less than the dwords the post-pass copy stores.
  const bool narrow = rg16_to_r16f || kernel == TileResolveKernel::kConvertTo8;
  // 2x render targets are 4x where the device has no 2x.
  const uint32_t sample_count =
      two_samples && !render_target_cache_.msaa_2x_supported_
          ? 4
          : MetalRenderTargetCache::MsaaSamplesToCount(msaa_samples);
  MTL::Texture* source = rt->texture();
  if (!source || source->pixelFormat() != source_format ||
      source->sampleCount() != sample_count) {
    return "host_format";
  }

  // Resolve pixel p is render target pixel p + origin while the resolve's
  // rows are the render target's rows, as in DirectResolveRenderTargets'
  // rgb10 copies - which with one owner covering the whole span is also where
  // the dump shader reads it.
  const draw_util::ResolveEdramInfo& edram_info =
      copy_shader_constants.dest_relative.edram_info;
  const draw_util::ResolveCoordinateInfo& coordinate_info =
      copy_shader_constants.dest_relative.coordinate_info;
  if (!edram_info.pitch_tiles || dump_pitch != edram_info.pitch_tiles ||
      rt_key.GetPitchTiles() != edram_info.pitch_tiles) {
    return "layout";
  }
  if (xenos::IsColorRenderTargetFormat64bpp(
          xenos::ColorRenderTargetFormat(edram_info.format)) != is_64bpp) {
    return "format";
  }
  // The resolve's base is below the render target's when the window offset
  // of a strip is in the render target's base.
  const uint32_t base_delta =
      rt_key.GetNonWrappedTileIndex(edram_info.base_tiles,
                                    render_target_cache_.edram_tile_count()) -
      rt_key.base_tiles;
  // 64bpp tiles are half as wide in pixels, 2x ones half as tall, and 4x ones
  // half as wide and half as tall.
  const uint32_t edram_tile_width =
      xenos::kEdramTileWidthSamples >>
      (uint32_t(is_64bpp) + uint32_t(four_samples));
  const uint32_t edram_tile_height =
      xenos::kEdramTileHeightSamples >>
      uint32_t(msaa_samples != xenos::MsaaSamples::k1X);
  TileResolveConstants constants = {};
  constants.origin[0] = base_delta % edram_info.pitch_tiles * edram_tile_width +
                        coordinate_info.edram_offset_x_div_8 * 8;
  constants.origin[1] =
      base_delta / edram_info.pitch_tiles * edram_tile_height +
      coordinate_info.edram_offset_y_div_8 * 8;
  constants.sample = host_sample;
  constants.size[0] = coordinate_info.width_div_8 * 8;
  constants.size[1] = resolve_info.height_div_8 * 8;
  if (constants.origin[0] + constants.size[0] >
          edram_info.pitch_tiles * edram_tile_width ||
      constants.origin[0] + constants.size[0] > source->width() ||
      constants.origin[1] + constants.size[1] > source->height()) {
    return "layout";
  }
  const reg::RB_COPY_DEST_INFO dest_info =
      copy_shader_constants.dest_relative.dest_info;
  const draw_util::ResolveCopyDestCoordinateInfo& dest_coordinate_info =
      copy_shader_constants.dest_relative.dest_coordinate_info;
  constants.dest_offset[0] = dest_coordinate_info.offset_x_div_8 * 8;
  constants.dest_offset[1] = dest_coordinate_info.offset_y_div_8 * 8;
  constants.dest_pitch_macro_tiles = dest_coordinate_info.pitch_aligned_div_32;
  // Rows wider than the destination pitch wrap onto the next rows' words, and
  // which pixel lands there depends on write order, which per-tile dispatch
  // order doesn't match.
  if (constants.dest_offset[0] + constants.size[0] >
      constants.dest_pitch_macro_tiles * 32) {
    return "dest_pitch";
  }
  constants.dest_slice_pitch_macro_tiles =
      dest_coordinate_info.height_aligned_div_32 << 1;
  constants.dest_base = copy_shader_constants.dest_base;
  constants.dest_array = dest_info.copy_dest_array;
  constants.dest_slice = dest_info.copy_dest_slice;
  if (dest_info.copy_dest_swap) {
    switch (xenos::ColorRenderTargetFormat(edram_info.format)) {
      case xenos::ColorRenderTargetFormat::k_8_8_8_8:
      case xenos::ColorRenderTargetFormat::k_8_8_8_8_GAMMA:
        constants.swap = 1;
        break;
      case xenos::ColorRenderTargetFormat::k_2_10_10_10:
      case xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT:
      case xenos::ColorRenderTargetFormat::k_2_10_10_10_AS_10_10_10_10:
      case xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT_AS_16_16_16_16:
        constants.swap = 2;
        break;
      case xenos::ColorRenderTargetFormat::k_16_16_16_16:
      case xenos::ColorRenderTargetFormat::k_16_16_16_16_FLOAT:
        constants.swap = 3;
        break;
      default:
        break;
    }
    // The conversion swaps red and blue as 16-bit halves of its 64bpp pixel.
    if (to_half || kernel == TileResolveKernel::kRGB10FloatToRGBA16Float) {
      constants.swap = 3;
    }
    // Any other conversion exchanges the components before packing them.
    if (conversion) {
      constants.swap = 4;
    }
  }
  xenos::Endian128 endian = dest_info.copy_dest_endian;
  // XeEndianSwap64 exchanges the dwords for 8in64, then swaps as 8in32.
  if (dest_64bpp && endian == xenos::Endian128::k8in64) {
    constants.exchange_dwords = 1;
    endian = xenos::Endian128::k8in32;
  }
  constants.bytes_per_block_log2 = kernel == TileResolveKernel::kConvertTo8 ? 0u
                                   : rg16_to_r16f ? 1u
                                                  : 2u + uint32_t(dest_64bpp);
  // XeResolveGetInfo's dest_num_format and dest_exp_bias_factor.
  constants.num_format = (dest_info.value >> 13) & 0x7;
  constants.exp_bias_factor_bits =
      uint32_t((int32_t(dest_info.value << 10) >> 26 << 23) + 0x3F800000);
  // The copy of a strip-merged target goes through the EDRAM dump, whose
  // average of these bits rounds differently.
  if (kernel == TileResolveKernel::kRGB10FloatAsRGB10Average4 &&
      rt_key.strip_merged) {
    return "strip_merged";
  }
  // The average kernels sum and shift the bits alone, as the copies they stand
  // in for do into an unsigned destination (all their predicates admit)
  // without exponent bias (XeResolveAveragesUnorm8Exactly). The average of the
  // 7e3 values scales by the bias as the generic copy does.
  if ((four_samples || average_2x) && !to_half &&
      kernel != TileResolveKernel::kRGB10FloatAverage4 &&
      constants.exp_bias_factor_bits != 0x3F800000u) {
    return "exp_bias";
  }
  if (to_half || kernel == TileResolveKernel::kRGB10FloatToRGBA16Float) {
    // With a bias from -5 to 11, every 7e3 color value (below 32, 8
    // significant bits) scaled is a normal 16-bit float, and so is alpha's
    // third, rounded as the compute conversion rounds it. Lower biases give
    // denormals, which the two conversions aren't shown to round alike.
    const int32_t exp_bias = int32_t(dest_info.value << 10) >> 26;
    // An average can divide a single nonzero value by two or four.
    const int32_t min_bias = half_4x ? -3 : to_half ? -4 : -5;
    if (exp_bias < min_bias || exp_bias > 11) {
      return "rgb10f_bias";
    }
  }
  if (kernel == TileResolveKernel::k16_16_16_16) {
    // An RGBA16Snorm tile no draw of the pass touched may hold 0x8000, which
    // today's compute reads raw (-32768) and the tile read sees as -1.0, like
    // 0x8001 (-32767). Both convert to the same output except for these.
    const int32_t exp_bias = int32_t(dest_info.value << 10) >> 26;
    if ((constants.num_format == 1 && (exp_bias == -6 || exp_bias == -5)) ||
        (constants.num_format == 3 && (exp_bias == -6 || exp_bias == 10))) {
      return "rgba16_bias";
    }
  }
  constants.swap_bytes_in_16 =
      endian == xenos::Endian128::k8in16 || endian == xenos::Endian128::k8in32;
  constants.swap_halves_in_32 =
      endian == xenos::Endian128::k8in32 || endian == xenos::Endian128::k16in32;
  // The dump shader stores whole 16-byte blocks from this base.
  if (constants.dest_base & 0xF) {
    return "dest_align";
  }

  // The render target has to be an attachment of the open pass, and the
  // resolve inside the area its tiles cover.
  MTL::RenderPassDescriptor* pass_descriptor = nullptr;
  uint32_t pass_width = 0, pass_height = 0;
  MetalBufferHazards::Encoder* hazards = nullptr;
  MTL::RenderCommandEncoder* encoder = command_processor_.GetOpenRenderPass(
      pass_descriptor, pass_width, pass_height, hazards);
  if (!encoder) {
    return "no_pass";
  }
  // Passes attach only level 0, slice 0, below kMaxColorRenderTargets.
  uint32_t color_index = UINT32_MAX;
  const MetalRenderTargetCache::RenderPassTextures textures =
      render_target_cache_.GetRenderPassTextures(pass_descriptor);
  for (uint32_t i = 0; i < xenos::kMaxColorRenderTargets; ++i) {
    if (textures.color[i] == source) {
      color_index = i;
    }
  }
  if (color_index == UINT32_MAX) {
    return "not_attached";
  }
  if (constants.origin[0] + constants.size[0] > pass_width ||
      constants.origin[1] + constants.size[1] > pass_height) {
    return "render_area";
  }
  render_target_cache_.NoteRenderAreaReach(constants.origin[1] +
                                           constants.size[1]);
  // Every tile dispatch of a pass declares the same imageblock member type:
  // half4 for the 16-bit float formats, float4 for the rest.
  const uint32_t member_class =
      1 + uint32_t(kernel == TileResolveKernel::k16_16Float ||
                   kernel == TileResolveKernel::k16_16_16_16Float ||
                   kernel == TileResolveKernel::kRGBA16FloatToFixed);
  const uint32_t pass_member_class =
      command_processor_.GetRenderEncoderTileMemberClass();
  if (pass_member_class && pass_member_class != member_class) {
    return "member_class";
  }

  // The tile size is the pass's own, checked against the limits rather than
  // assumed.
  const uint32_t tile_width = uint32_t(encoder->tileWidth());
  const uint32_t tile_height = uint32_t(encoder->tileHeight());
  if (!tile_width || !tile_height ||
      tile_width * tile_height > GetMaxTileArea(sample_count)) {
    return "tile_size";
  }
  // The refresh views are R8Uint at 8bpp, R16Uint at 16bpp, R32Uint at 32bpp
  // and RG32Uint at 64bpp, all of the shape of the first.
  const uint32_t refresh_count = uint32_t(refresh_textures.size());
  // What the dispatch writes, and what is copied from its scratch texture
  // after the pass.
  std::array<MTL::Texture*, 4> kernel_refresh{};
  uint32_t kernel_refresh_count = 0;
  std::array<MTL::Texture*, 4> sampled_refresh{};
  uint32_t sampled_refresh_count = 0;
  bool refresh_swap = false;
  // Back to the pool on every return before they're handed to the pass end.
  MetalTextureCache* texture_cache = command_processor_.texture_cache();
  std::array<std::unique_ptr<MetalTextureCache::ResolveRefreshStorage>, 4>
      refresh_storage;
  auto release_refresh_storage = [&]() {
    for (auto& storage : refresh_storage) {
      if (storage) {
        texture_cache->ReleaseResolveRefreshStorage(std::move(storage));
      }
    }
  };
  struct ReleaseOnReturn {
    decltype(release_refresh_storage)& release;
    ~ReleaseOnReturn() { release(); }
  } release_on_return{release_refresh_storage};
  if (refresh_count) {
    if (refresh_count > 4) {
      return "refresh_count";
    }
    const MTL::PixelFormat refresh_format =
        rg16_to_r16f ? MTL::PixelFormatR16Uint
        : narrow     ? MTL::PixelFormatR8Uint
        : dest_64bpp ? MTL::PixelFormatRG32Uint
                     : MTL::PixelFormatR32Uint;
    for (MTL::Texture* refresh_texture : refresh_textures) {
      if (!refresh_texture ||
          refresh_texture->textureType() != MTL::TextureType2DArray ||
          refresh_texture->pixelFormat() != refresh_format) {
        return "refresh_format";
      }
    }
    // An earlier draw of this pass may sample them in a tile the dispatch
    // reaches first. Those get a scratch texture of their shape instead,
    // copied into them when the pass ends - after every draw of the pass, as
    // the compute resolve after ending the pass would write them.
    for (uint32_t i = 0; i < refresh_count; ++i) {
      if (command_processor_.RenderEncoderUsesAnyTexture(
              refresh_textures.subspan(i, 1))) {
        sampled_refresh[sampled_refresh_count++] = refresh_textures[i];
      } else {
        kernel_refresh[kernel_refresh_count++] = refresh_textures[i];
      }
    }
    if (sampled_refresh_count) {
      // Where the dispatch writes every texel of them, each gets an image of
      // its own instead, which it takes as its image when the pass ends.
      // Otherwise the scratch texture, bound last, is copied into all.
      refresh_swap = texture_cache && !refresh_offset_x && !refresh_offset_y &&
                     constants.size[0] >= refresh_textures[0]->width() &&
                     constants.size[1] >= refresh_textures[0]->height();
      for (uint32_t i = 0; refresh_swap && i < sampled_refresh_count; ++i) {
        refresh_storage[i] =
            texture_cache->AcquireResolveRefreshStorage(sampled_refresh[i]);
        refresh_swap = refresh_storage[i] != nullptr;
      }
      if (!refresh_swap) {
        release_refresh_storage();
      }
      kernel_refresh_count += refresh_swap ? sampled_refresh_count : 1;
    }
    constants.refresh_size[0] = uint32_t(refresh_textures[0]->width());
    constants.refresh_size[1] = uint32_t(refresh_textures[0]->height());
    constants.refresh_offset[0] = refresh_offset_x;
    constants.refresh_offset[1] = refresh_offset_y;
  }
  MTL::RenderPipelineState* pipeline = GetOrCreateTileResolvePipeline(
      pass_descriptor, color_index, kernel, sample_count, kernel_refresh_count,
      conversion);
  if (!pipeline) {
    return "pipeline";
  }
  if (tile_width * tile_height > pipeline->maxTotalThreadsPerThreadgroup()) {
    return "threads";
  }
  const NS::UInteger imageblock_bytes =
      std::max<NS::UInteger>(
          pipeline->imageblockSampleLength() * tile_width * tile_height,
          pipeline->imageblockMemoryLength(
              MTL::Size::Make(tile_width, tile_height, 1))) *
      sample_count;
  if (imageblock_bytes > device_->maxThreadgroupMemoryLength()) {
    return "imageblock";
  }

  auto* shared = command_processor_.shared_memory();
  MTL::Buffer* dest_buffer = shared ? shared->GetBuffer() : nullptr;
  if (!dest_buffer) {
    return "shared_memory";
  }
  // Earlier commands of this pass that touched the destination may run after
  // the dispatch in other tiles, so then the output goes to a staging buffer,
  // stored to the destination after the pass. Not past another tile resolve
  // writing there, which stores in the pass.
  const uint32_t dest_start = resolve_info.copy_dest_extent_start;
  const uint32_t dest_length = resolve_info.copy_dest_extent_length;
  if (command_processor_.TileResolveWritesOverlap(dest_start, dest_length)) {
    return "dest_in_pass";
  }
  const bool stage = hazards && hazards->HasAccess(dest_start, dest_length);
  // The post-pass copy always writes full dwords.
  if (stage && narrow) {
    return "narrow_staged";
  }
  if (stage && (!refresh_copy_out || !GetStagedCopyPipeline())) {
    return "dest_in_pass";
  }
  // The GPU is about to overwrite this range, so any CPU-side data has to be
  // uploaded first. Without zero-copy that is a blit, which ends the pass.
  if (!shared->RequestRangeForWrite(resolve_info.copy_dest_extent_start,
                                    resolve_info.copy_dest_extent_length)) {
    return "request_range";
  }
  if (!command_processor_.HasActiveRenderEncoder()) {
    return "upload_ended_pass";
  }
  MTL::Texture* refresh_scratch = nullptr;
  if (refresh_swap) {
    for (uint32_t i = 0; i < sampled_refresh_count; ++i) {
      kernel_refresh[kernel_refresh_count - sampled_refresh_count + i] =
          refresh_storage[i]->write_view;
    }
  } else if (sampled_refresh_count) {
    refresh_scratch =
        render_target_cache_.AcquireRefreshScratch(refresh_textures[0]);
    if (!refresh_scratch) {
      return "refresh_scratch";
    }
    kernel_refresh[kernel_refresh_count - 1] = refresh_scratch;
  }
  // After the last rejection, as nothing gives it back on those.
  MTL::Buffer* staging =
      stage ? AcquireTileResolveStaging(dest_length) : nullptr;
  if (stage && !staging) {
    if (refresh_scratch) {
      render_target_cache_.ReleaseRefreshScratch(refresh_scratch);
    }
    return "staging";
  }
  PostPassTileResolveCopy copy;
  if (staging) {
    copy.staging = staging;
    copy.staging_start = dest_start;
    copy.staging_length = dest_length;
    copy.staging_constants = constants;
    // The tile kernel stores at the same offsets from the buffer's start.
    constants.dest_base -= dest_start;
  } else if (hazards) {
    hazards->Access(dest_start, dest_length, true);
  }

  // A color clear either ends the pass or leaves it resolve-only. In the
  // latter case there can be no more draws or texture loads. Its clear stays
  // queued until after our dispatch. The planner has checked the second
  // resolve against that queued clear and TileResolveWritesOverlap above
  // has ruled out overlapping guest destinations.
  const bool eligible =
      kernel == TileResolveKernel::k8888 && sample_count == 2 && !stage &&
      !constants.dest_array && resolve_info.IsClearingColor() &&
      !resolve_info.IsClearingDepth() && kernel_refresh_count <= 1;
  const bool hold =
      eligible && color_index == 1 && !post_pass_resolves_count &&
      !command_processor_.RenderEncoderResolveOnly() &&
      !sampled_refresh_count && textures.color[2] &&
      textures.color[2]->pixelFormat() == source_format &&
      command_processor_.frame_draw_index() ==
          command_processor_.render_encoder_frame_draw_index() + 1;
  bool paired = false;
  if (pending_tile_.encoder) {
    auto& a = pending_tile_.constants;
    auto* first = pending_tile_.refresh.get();
    auto* second = kernel_refresh[0];
    if (eligible && color_index == 2 && post_pass_resolves_count == 1 &&
        command_processor_.RenderEncoderResolveOnly() &&
        encoder == pending_tile_.encoder && dest_buffer == pending_tile_.dest &&
        constants.sample == a.sample && constants.origin[0] == a.origin[0] &&
        constants.origin[1] == a.origin[1] && constants.size[0] == a.size[0] &&
        constants.size[1] == a.size[1] && second &&
        (!first || first->rootResource() != second->rootResource())) {
      auto* combined = GetOrCreateTileResolvePipeline(
          pass_descriptor, 1, TileResolveKernel::k8888Pair, sample_count,
          first ? 2 : 1, 0);
      if (combined &&
          tile_width * tile_height <=
              combined->maxTotalThreadsPerThreadgroup() &&
          std::max<NS::UInteger>(
              combined->imageblockSampleLength() * tile_width * tile_height,
              combined->imageblockMemoryLength(
                  MTL::Size::Make(tile_width, tile_height, 1))) *
                  sample_count <=
              device_->maxThreadgroupMemoryLength()) {
        pipeline = combined;
        paired = true;
      }
    }
    if (!paired) {
      FlushTileResolve(encoder);
    }
  }
  encoder->setRenderPipelineState(pipeline);
  command_processor_.InvalidateRenderEncoderPipeline();
  MTL::Buffer* deferred = nullptr;
  NS::UInteger offset = 0;
  if (command_processor_.resolve_writes().CanTrack() && !stage &&
      command_processor_.AcquireSpirvArgumentBufferSlice(
          sizeof(constants), kInternalComputeSliceAlignment, &deferred,
          &offset)) {
    auto* mem = static_cast<uint8_t*>(deferred->contents()) + offset;
    std::memcpy(mem, &constants, sizeof(constants));
    auto* word = reinterpret_cast<uint32_t*>(
        mem + offsetof(TileResolveConstants, skip_guest_store));
    command_processor_.resolve_writes().SetFlag(
        word, 1, !refresh_scratch && !refresh_swap);
    encoder->setTileBuffer(deferred, offset, paired ? 2 : 0);
  } else {
    encoder->setTileBytes(&constants, sizeof(constants), paired ? 2 : 0);
  }
  if (!paired) {
    command_processor_.SetTileResolveDestination(staging ? staging
                                                         : dest_buffer);
  }
  for (uint32_t i = 0; i < kernel_refresh_count; ++i) {
    encoder->setTileTexture(kernel_refresh[i], paired ? 1 : i);
    command_processor_.UseRenderEncoderResource(kernel_refresh[i],
                                                MTL::ResourceUsageWrite);
  }
  bool has_copy = staging != nullptr;
  if (refresh_scratch) {
    // The texels the dispatch writes: resolve pixel p at p + the refresh
    // offset, inside the texture.
    has_copy = true;
    copy.scratch = refresh_scratch;
    copy.origin_x = refresh_offset_x;
    copy.origin_y = refresh_offset_y;
    copy.width = refresh_offset_x < constants.refresh_size[0]
                     ? std::min(constants.size[0],
                                constants.refresh_size[0] - refresh_offset_x)
                     : 0;
    copy.height = refresh_offset_y < constants.refresh_size[1]
                      ? std::min(constants.size[1],
                                 constants.refresh_size[1] - refresh_offset_y)
                      : 0;
    for (uint32_t i = 0; i < sampled_refresh_count; ++i) {
      copy.destinations.push_back(NS::RetainPtr(sampled_refresh[i]));
    }
  } else if (refresh_swap) {
    has_copy = true;
    for (uint32_t i = 0; i < sampled_refresh_count; ++i) {
      PostPassTileResolveCopy::Swap& swap = copy.swaps.emplace_back();
      swap.write_view = NS::RetainPtr(sampled_refresh[i]);
      swap.storage = std::move(refresh_storage[i]);
    }
  }
  if (has_copy) {
    copy.post_pass_resolves_before = post_pass_resolves_count;
    if (refresh_copy_out) {
      *refresh_copy_out = std::move(copy);
    }
    if (has_refresh_copy_out) {
      *has_refresh_copy_out = true;
    }
  }
  if (hold) {
    pending_tile_.encoder = encoder;
    pending_tile_.dest = dest_buffer;
    if (kernel_refresh_count) {
      pending_tile_.refresh = NS::RetainPtr(kernel_refresh[0]);
    }
    pending_tile_.constants = constants;
  } else {
    encoder->dispatchThreadsPerTile(
        MTL::Size::Make(tile_width, tile_height, 1));
    if (paired) {
      pending_tile_ = {};
    }
  }
  keep_source_out = rg16_to_r16f || float_to_fixed || conversion;
  command_processor_.SetRenderEncoderTileMemberClass(member_class);
  return nullptr;
}

MTL::Library* MetalResolveEncoder::GetTileResolveLibrary() {
  if (!tile_resolve_library_ && !tile_resolve_library_failed_) {
    tile_resolve_library_ = CreateLibraryFromEmbeddedMetallib(
        device_, metal_tile_resolve_cs_metallib,
        sizeof(metal_tile_resolve_cs_metallib), "metal_tile_resolve");
    tile_resolve_library_failed_ = !tile_resolve_library_;
  }
  return tile_resolve_library_;
}

MTL::ComputePipelineState* MetalResolveEncoder::GetStagedCopyPipeline() {
  if (staged_copy_pipeline_ || staged_copy_pipeline_failed_) {
    return staged_copy_pipeline_;
  }
  if (GetTileResolveLibrary()) {
    if (MTL::Function* function =
            tile_resolve_library_->newFunction(NS::String::string(
                "xe_tile_resolve_copy_staged", NS::UTF8StringEncoding))) {
      NS::Error* error = nullptr;
      staged_copy_pipeline_ =
          device_->newComputePipelineState(function, &error);
      function->release();
    }
  }
  staged_copy_pipeline_failed_ = !staged_copy_pipeline_;
  return staged_copy_pipeline_;
}

void MetalResolveEncoder::CopyStagedTileResolve(
    MTL::CommandBuffer* command_buffer, PostPassTileResolveCopy& copy) {
  MTL::Buffer* staging = copy.staging;
  copy.staging = nullptr;
  auto* shared = command_processor_.shared_memory();
  MTL::Buffer* dest_buffer = shared ? shared->GetBuffer() : nullptr;
  MetalBufferHazards::Encoder own_hazards;
  MetalBufferHazards::Encoder* hazards = &own_hazards;
  MTL::ComputeCommandEncoder* encoder =
      dest_buffer ? command_processor_.BeginSharedComputeEncoder(
                        command_buffer, &hazards, MetalWork::kResolve)
                  : nullptr;
  const bool shared_encoder = encoder != nullptr;
  if (dest_buffer && !shared_encoder) {
    command_processor_.EndSharedComputeEncoder(command_buffer);
    encoder = command_processor_.NewComputeEncoder(command_buffer,
                                                   MetalWork::kResolve);
  }
  if (!encoder) {
    XELOGE(
        "MetalResolveEncoder: no encoder to store a staged tile resolve to its "
        "destination");
    ReleaseTileResolveStaging(staging);
    return;
  }
  if (shared->hazards()) {
    if (!shared_encoder) {
      own_hazards.Begin(*shared->hazards(), command_buffer, encoder);
    }
    if (hazards->Access(copy.staging_start, copy.staging_length, true)) {
      encoder->memoryBarrier(MTL::BarrierScopeBuffers);
    }
  }
  const TileResolveConstants& constants = copy.staging_constants;
  encoder->setComputePipelineState(staged_copy_pipeline_);
  encoder->setBytes(&constants, sizeof(constants), 0);
  encoder->setBytes(&copy.staging_start, sizeof(copy.staging_start), 1);
  encoder->setBuffer(staging, 0, 2);
  encoder->setBuffer(dest_buffer, 0, 3);
  encoder->dispatchThreads(
      MTL::Size::Make(constants.size[0], constants.size[1], 1),
      MTL::Size::Make(8, 8, 1));
  if (!shared_encoder) {
    own_hazards.End();
    encoder->endEncoding();
  }
  ReleaseTileResolveStaging(staging);
}

MTL::Buffer* MetalResolveEncoder::AcquireTileResolveStaging(uint32_t length) {
  // The smallest free buffer that fits.
  auto best = staging_pool_.end();
  for (auto it = staging_pool_.begin(); it != staging_pool_.end(); ++it) {
    if (it->first->length() >= length &&
        (best == staging_pool_.end() ||
         it->first->length() < best->first->length())) {
      best = it;
    }
  }
  if (best == staging_pool_.end()) {
    return device_->newBuffer(length, MTL::ResourceStorageModePrivate);
  }
  MTL::Buffer* staging = best->first;
  staging_pool_.erase(best);
  return staging;
}

void MetalResolveEncoder::ReleaseTileResolveStaging(MTL::Buffer* staging) {
  // Commands encoded later reuse it after the copy reading it, which Metal
  // orders (tracked). At most kMaxFreeStaging buffers stay free, each as
  // large as one resolve destination extent; the smallest goes when one more
  // comes back, and TrimTileResolveStaging frees those left unused.
  constexpr size_t kMaxFreeStaging = 4;
  staging_pool_.emplace_back(staging, staging_frame_);
  if (staging_pool_.size() > kMaxFreeStaging) {
    auto smallest = std::min_element(
        staging_pool_.begin(), staging_pool_.end(),
        [](auto& a, auto& b) { return a.first->length() < b.first->length(); });
    smallest->first->release();
    staging_pool_.erase(smallest);
  }
}

void MetalResolveEncoder::TrimTileResolveStaging() {
  ++staging_frame_;
  auto unused = std::remove_if(staging_pool_.begin(), staging_pool_.end(),
                               [&](auto& staging) {
                                 if (staging.second + 1 >= staging_frame_) {
                                   return false;
                                 }
                                 staging.first->release();
                                 return true;
                               });
  staging_pool_.erase(unused, staging_pool_.end());
}

}  // namespace metal
}  // namespace gpu
}  // namespace xe
