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

uint32_t ProvenDrawFlags::Evaluate(
    const SpirvShaderTranslator::DrawExactAnalysis& analysis,
    const uint32_t* constants, double index_bound, float* estimates) {
  using Analysis = SpirvShaderTranslator::DrawExactAnalysis;
  const uint32_t all = (uint32_t(1) << analysis.flag_count) - 1;
  // A proof for every index in a range covers a smaller range. A negative
  // bound means the index is unknown, not that the range is smaller.
  if (index_bound <= proven_bound_ &&
      (index_bound >= 0 || !analysis.uses_vertex_index) &&
      std::all_of(inputs_.begin(), inputs_.end(), [&](const Input& input) {
        return constants[input.index] == input.bits;
      })) {
    std::fill_n(estimates, Analysis::kMaxEstimates, 0.0f);
    return all;
  }
  const uint32_t flags = SpirvShaderTranslator::EvaluateDrawExactness(
      analysis, constants, index_bound, estimates);
  // A smaller range could prove more flags. Only reuse the full set, with no
  // folded estimates to recompute.
  if (flags == all && !analysis.estimate_count) {
    inputs_.clear();
    for (const auto& node : analysis.nodes) {
      if (node.op == Analysis::Op::kConstant) {
        const uint32_t index = 4u * node.a + node.b;
        inputs_.push_back({index, constants[index]});
      }
    }
    proven_bound_ = index_bound;
  }
  return flags;
}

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
