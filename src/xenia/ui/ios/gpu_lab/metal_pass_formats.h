/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_GPU_LAB_METAL_PASS_FORMATS_H_
#define XENIA_UI_IOS_GPU_LAB_METAL_PASS_FORMATS_H_

#include <cstdint>

#include "third_party/metal-cpp/Metal/MTLPixelFormat.hpp"

namespace xe {
namespace gpu {
namespace metal {

// A short name for a render target format, such as "RGBA8" or "D32FS8".
const char* PassFormatName(MTL::PixelFormat format);
// Bytes a pixel of a render target format takes in memory, per sample.
uint32_t PassFormatBytes(MTL::PixelFormat format);

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_UI_IOS_GPU_LAB_METAL_PASS_FORMATS_H_
