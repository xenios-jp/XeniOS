/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

#include "third_party/catch/include/catch.hpp"

#include "xenia/gpu/draw_util.h"
#include "xenia/gpu/metal/metal_util.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_from_rt_128bpp_cs.h"

namespace xe {
namespace gpu {
namespace metal {
namespace test {

// One tile of 4x samples.
constexpr uint32_t kWidth = 40;
constexpr uint32_t kHeight = 8;
constexpr uint32_t kOutputDwords = 32 * 2 * 32 * 4;

// Averages all combinations of the 2-bit alpha of four samples with the
// pipeline for all formats and with the one for this copy.
TEST_CASE("Resolve pipeline for one kind of copy averages like the general one",
          "[metal_resolve]") {
  const auto format = GENERATE(
      xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT,
      xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT_AS_16_16_16_16);
  const int32_t exp_bias = GENERATE(0, -2);
  auto* pool = NS::AutoreleasePool::alloc()->init();
  MTL::Device* device = MTL::CreateSystemDefaultDevice();
  REQUIRE(device);

  draw_util::ResolveCopyShaderConstants constants = {};
  auto& dest_relative = constants.dest_relative;
  dest_relative.edram_info.pitch_tiles = 1;
  dest_relative.edram_info.msaa_samples = xenos::MsaaSamples::k4X;
  dest_relative.edram_info.format = uint32_t(format);
  dest_relative.coordinate_info.width_div_8 = kWidth / 8;
  dest_relative.coordinate_info.draw_resolution_scale_x = 1;
  dest_relative.coordinate_info.draw_resolution_scale_y = 1;
  dest_relative.coordinate_info.edram_tile_count_log2 = 11;
  dest_relative.dest_info.copy_dest_format =
      xenos::ColorFormat::k_32_32_32_32_FLOAT;
  dest_relative.dest_info.copy_dest_exp_bias = exp_bias;
  dest_relative.dest_coordinate_info.pitch_aligned_div_32 = 2;
  dest_relative.dest_coordinate_info.height_aligned_div_32 = 1;
  dest_relative.dest_coordinate_info.copy_sample_select =
      xenos::CopySampleSelect::k0123;
  // resolve_from_rt.slang: one source owning the tile, packed as 7e3.
  constexpr uint32_t kSourceInfo = 6;
  const std::array<uint32_t, 16> source_constants = {
      2048 << 16, 1 | (1 << 20), 0, 0, 1 << 16, 1 << 16, kSourceInfo};

  auto* desc = MTL::TextureDescriptor::texture2DDescriptor(
      MTL::PixelFormatRGBA32Float, kWidth * 2, kHeight * 2, false);
  desc->setUsage(MTL::TextureUsageShaderRead);
  desc->setStorageMode(MTL::StorageModeShared);
  auto* source = device->newTexture(desc);
  std::vector<std::array<float, 4>> samples(kWidth * 2 * kHeight * 2);
  for (uint32_t y = 0; y < kHeight * 2; ++y) {
    for (uint32_t x = 0; x < kWidth * 2; ++x) {
      const uint32_t pixel = (y >> 1) * kWidth + (x >> 1);
      const uint32_t sample = (x & 1) | ((y & 1) << 1);
      const float color = float((pixel + sample * 5) & 127) / 8.0f;
      samples[y * kWidth * 2 + x] = {color, color * 0.5f, color * 0.25f,
                                     float((pixel >> (sample * 2)) & 3) / 3.0f};
    }
  }
  source->replaceRegion(MTL::Region::Make2D(0, 0, kWidth * 2, kHeight * 2), 0,
                        samples.data(), kWidth * 2 * sizeof(samples[0]));

  // As MetalResolveEncoder::GetSpecializedPipeline.
  const uint32_t values[] = {
      kSourceInfo | (1 << 16),
      (dest_relative.dest_info.value & 0x0100FF8F) |
          (dest_relative.dest_coordinate_info.packed & 0x70000000) | (1 << 27),
      dest_relative.edram_info.packed & 0xFC001C00};
  MTL::CommandQueue* queue = device->newCommandQueue();
  MTL::Buffer* source_buffer =
      device->newBuffer(source_constants.data(), sizeof(source_constants),
                        MTL::ResourceStorageModeShared);
  MTL::Buffer* outputs[2];
  for (uint32_t i = 0; i < 2; ++i) {
    auto* function_constants = MTL::FunctionConstantValues::alloc()->init();
    if (i) {
      function_constants->setConstantValues(values, MTL::DataTypeUInt,
                                            NS::Range::Make(0, 3));
    }
    auto* pipeline = CreateComputePipelineFromEmbeddedLibrary(
        device, resolve_from_rt_128bpp_cs_metallib,
        sizeof(resolve_from_rt_128bpp_cs_metallib), "resolve_from_rt_128bpp",
        "entry_xe", function_constants);
    function_constants->release();
    REQUIRE(pipeline);
    outputs[i] = device->newBuffer(kOutputDwords * sizeof(uint32_t),
                                   MTL::ResourceStorageModeShared);
    std::memset(outputs[i]->contents(), 0xFF, outputs[i]->length());
    auto* command_buffer = queue->commandBuffer();
    auto* encoder = command_buffer->computeCommandEncoder();
    encoder->setComputePipelineState(pipeline);
    encoder->setBytes(&constants, sizeof(constants), 0);
    encoder->setBuffer(outputs[i], 0, 1);
    encoder->setBuffer(source_buffer, 0, 2);
    encoder->setTexture(source, 0);
    encoder->dispatchThreadgroups(MTL::Size::Make(3, 1, 1),
                                  MTL::Size::Make(8, 8, 1));
    encoder->endEncoding();
    command_buffer->commit();
    command_buffer->waitUntilCompleted();
    REQUIRE(command_buffer->status() == MTL::CommandBufferStatusCompleted);
    pipeline->release();
  }

  const auto* general = static_cast<const uint32_t*>(outputs[0]->contents());
  const auto* specialized =
      static_cast<const uint32_t*>(outputs[1]->contents());
  uint32_t written = 0, different = 0;
  for (uint32_t i = 0; i < kOutputDwords; ++i) {
    written += general[i] != UINT32_MAX;
    different += general[i] != specialized[i];
  }
  CHECK(written >= kWidth * kHeight * 4);
  CHECK(different == 0);

  outputs[0]->release();
  outputs[1]->release();
  source_buffer->release();
  queue->release();
  source->release();
  device->release();
  pool->release();
}

}  // namespace test
}  // namespace metal
}  // namespace gpu
}  // namespace xe
