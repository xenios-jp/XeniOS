/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/ui/ios/gpu_lab/metal_pass_formats.h"

namespace xe {
namespace gpu {
namespace metal {

const char* PassFormatName(MTL::PixelFormat format) {
  switch (format) {
    case MTL::PixelFormatRGBA8Unorm:
      return "RGBA8";
    case MTL::PixelFormatRGBA8Unorm_sRGB:
      return "sRGBA8";
    case MTL::PixelFormatBGRA8Unorm:
      return "BGRA8";
    case MTL::PixelFormatRGB10A2Unorm:
      return "RGB10A2";
    case MTL::PixelFormatRG11B10Float:
      return "RG11B10F";
    case MTL::PixelFormatRGBA16Float:
      return "RGBA16F";
    case MTL::PixelFormatRGBA16Unorm:
      return "RGBA16";
    case MTL::PixelFormatRGBA16Snorm:
      return "RGBA16S";
    case MTL::PixelFormatRGBA16Uint:
      return "RGBA16U";
    case MTL::PixelFormatRG16Float:
      return "RG16F";
    case MTL::PixelFormatRG16Snorm:
      return "RG16S";
    case MTL::PixelFormatRG16Uint:
      return "RG16U";
    case MTL::PixelFormatR32Float:
      return "R32F";
    case MTL::PixelFormatR32Uint:
      return "R32U";
    case MTL::PixelFormatRG32Float:
      return "RG32F";
    case MTL::PixelFormatRG32Uint:
      return "RG32U";
    case MTL::PixelFormatR8Unorm:
      return "R8";
    case MTL::PixelFormatDepth32Float:
      return "D32F";
    case MTL::PixelFormatDepth32Float_Stencil8:
      return "D32FS8";
    case MTL::PixelFormatDepth16Unorm:
      return "D16";
    case MTL::PixelFormatStencil8:
      return "S8";
    default:
      return "other";
  }
}

uint32_t PassFormatBytes(MTL::PixelFormat format) {
  switch (format) {
    case MTL::PixelFormatR8Unorm:
    case MTL::PixelFormatStencil8:
      return 1;
    case MTL::PixelFormatDepth16Unorm:
      return 2;
    case MTL::PixelFormatRGBA16Float:
    case MTL::PixelFormatRGBA16Unorm:
    case MTL::PixelFormatRGBA16Snorm:
    case MTL::PixelFormatRGBA16Uint:
    case MTL::PixelFormatRG32Float:
    case MTL::PixelFormatRG32Uint:
    case MTL::PixelFormatDepth32Float_Stencil8:
      return 8;
    case MTL::PixelFormatRGBA32Float:
    case MTL::PixelFormatRGBA32Uint:
      return 16;
    default:
      return 4;
  }
}

}  // namespace metal
}  // namespace gpu
}  // namespace xe
