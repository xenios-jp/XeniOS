/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/metal/metal_shader.h"

#include <algorithm>
#include <string_view>
#include <utility>

#include "xenia/base/logging.h"
#include "xenia/gpu/spirv_shader_translator.h"

#include "spirv2air.h"

namespace xe {
namespace gpu {
namespace metal {

// The first with the perspective barycentrics that centroids need.
static_assert(std::string_view(spirv2air::kVersion) >= "spirv2air 1.1.0");

Shader::Translation* MetalShader::CreateTranslationInstance(
    uint64_t modification) {
  return new MetalTranslation(*this, modification);
}

bool MetalShader::Compile(const std::vector<uint8_t>& spirv,
                          const std::vector<uint32_t>& states,
                          uint32_t color_fetch_mask,
                          std::vector<uint8_t>& metallib_out) {
  spirv2air::Options options;
  options.halfPackingRounding = spirv2air::HalfPackingRounding::TowardZero;
  options.graphics.functionConstantSet =
      SpirvShaderTranslator::kDescriptorSetFetchState;
  options.graphics.framebufferFetchMask = color_fetch_mask;
  for (uint32_t i = 0; i < states.size() / 4; ++i) {
    std::copy_n(&states[4 * i], 4,
                options.graphics.functionConstantValues[i].begin());
  }
  spirv2air::Result result =
      spirv2air::translate(reinterpret_cast<const uint32_t*>(spirv.data()),
                           spirv.size() / sizeof(uint32_t), options);
  if (!result.ok()) {
    XELOGE("Metal: spirv2air rejected a shader: {}", result.error);
    return false;
  }
  metallib_out = std::move(result.metallib);
  return true;
}

}  // namespace metal
}  // namespace gpu
}  // namespace xe
