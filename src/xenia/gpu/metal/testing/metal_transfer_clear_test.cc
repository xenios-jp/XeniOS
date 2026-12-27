/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "third_party/catch/include/catch.hpp"

#include "xenia/gpu/metal/metal_command_processor.h"
#include "xenia/gpu/metal/metal_render_target_cache.h"
#include "xenia/gpu/metal/metal_transfer_encoder.h"

namespace xe {
namespace gpu {
namespace metal {
namespace test {

constexpr uint32_t kSize = 8;

// Bytes counting up from the first one.
constexpr uint32_t Pixel(uint32_t first) {
  return first * 0x01010101 + 0x03020100;
}

static MTL::Texture* NewTexture(MTL::Device* device, MTL::PixelFormat format,
                                uint32_t sample_count) {
  auto* desc = MTL::TextureDescriptor::alloc()->init();
  desc->setTextureType(sample_count > 1 ? MTL::TextureType2DMultisample
                                        : MTL::TextureType2D);
  desc->setPixelFormat(format);
  desc->setWidth(kSize);
  desc->setHeight(kSize);
  desc->setSampleCount(sample_count);
  desc->setStorageMode(sample_count > 1 ? MTL::StorageModePrivate
                                        : MTL::StorageModeShared);
  desc->setUsage(MTL::TextureUsageRenderTarget);
  auto* texture = device->newTexture(desc);
  desc->release();
  return texture;
}

// Draws a clear of all but the last row and column of one attachment in a pass
// with the attachments of the mask, each filled with a color of its own, and
// looks at all of them.
static void CheckClear(MTL::CommandQueue* queue, MetalTransferEncoder& encoder,
                       uint32_t attachments, uint32_t cleared, bool is_uint,
                       uint32_t sample_count) {
  CAPTURE(attachments, cleared, is_uint, sample_count);
  auto* pool = NS::AutoreleasePool::alloc()->init();
  MTL::Device* device = queue->device();
  const MTL::PixelFormat format =
      is_uint ? MTL::PixelFormatRGBA8Uint : MTL::PixelFormatRGBA8Unorm;
  const double scale = is_uint ? 1.0 : 1.0 / 255.0;
  constexpr uint32_t kClearFirst = 201;

  MetalTransferEncoder::PipelineKey key;
  key.content = is_uint ? MetalTransferEncoder::Content::kColorUint
                        : MetalTransferEncoder::Content::kColor;
  key.color_index = cleared;
  key.formats.sample_count = sample_count;
  std::array<MTL::Texture*, 4> drawn = {};
  std::array<MTL::Texture*, 4> read = {};
  auto* pass = MTL::RenderPassDescriptor::renderPassDescriptor();
  for (uint32_t i = 0; i < 4; ++i) {
    if (!(attachments & (1u << i))) {
      continue;
    }
    key.formats.color[i] = format;
    drawn[i] = NewTexture(device, format, sample_count);
    REQUIRE(drawn[i]);
    auto* attachment = pass->colorAttachments()->object(i);
    attachment->setTexture(drawn[i]);
    attachment->setLoadAction(MTL::LoadActionClear);
    attachment->setClearColor(
        MTL::ClearColor::Make((10 * i + 1) * scale, (10 * i + 2) * scale,
                              (10 * i + 3) * scale, (10 * i + 4) * scale));
    if (sample_count > 1) {
      read[i] = NewTexture(device, format, 1);
      REQUIRE(read[i]);
      attachment->setResolveTexture(read[i]);
      attachment->setStoreAction(MTL::StoreActionMultisampleResolve);
    } else {
      read[i] = drawn[i]->retain();
      attachment->setStoreAction(MTL::StoreActionStore);
    }
  }

  auto* depth_stencil_desc = MTL::DepthStencilDescriptor::alloc()->init();
  std::vector<MetalTransferEncoder::PieceDraw> draws(1);
  MetalTransferEncoder::PieceDraw& draw = draws[0];
  draw.pipeline = encoder.GetPipeline(key);
  REQUIRE(draw.pipeline);
  draw.depth_stencil_state = device->newDepthStencilState(depth_stencil_desc);
  depth_stencil_desc->release();
  for (uint32_t i = 0; i < 4; ++i) {
    draw.constants[i] =
        is_uint ? kClearFirst + i
                : std::bit_cast<uint32_t>((kClearFirst + i) / 255.0f);
  }
  draw.constant_count = 4;
  draw.rectangles = {{0.0f, 0.0f, kSize - 1.0f, kSize - 1.0f}};
  MTL::CommandBuffer* command_buffer = queue->commandBuffer();
  auto* render_encoder = command_buffer->renderCommandEncoder(pass);
  MetalTransferEncoder::EncodePieceDraws(render_encoder, draws, drawn[cleared],
                                         kSize);
  render_encoder->endEncoding();
  command_buffer->commit();
  command_buffer->waitUntilCompleted();
  REQUIRE(command_buffer->status() == MTL::CommandBufferStatusCompleted);

  for (uint32_t i = 0; i < 4; ++i) {
    if (!read[i]) {
      continue;
    }
    std::array<uint32_t, kSize * kSize> pixels = {};
    read[i]->getBytes(pixels.data(), kSize * sizeof(uint32_t),
                      MTL::Region::Make2D(0, 0, kSize, kSize), 0);
    std::array<uint32_t, kSize * kSize> expected;
    for (uint32_t pixel = 0; pixel < expected.size(); ++pixel) {
      const bool is_inside =
          pixel % kSize < kSize - 1 && pixel / kSize < kSize - 1;
      expected[pixel] =
          Pixel(i == cleared && is_inside ? kClearFirst : 10 * i + 1);
    }
    CAPTURE(i);
    CHECK(pixels == expected);
    read[i]->release();
    drawn[i]->release();
  }
  draw.depth_stencil_state->release();
  pool->release();
}

TEST_CASE("Clear draw writes only the color attachment asked for",
          "[metal_transfer]") {
  MTL::Device* device = MTL::CreateSystemDefaultDevice();
  REQUIRE(device);
  MTL::CommandQueue* queue = device->newCommandQueue();
  REQUIRE(queue);
  {
    // Only kept by the encoder, clear pipelines take nothing from the two.
    alignas(MetalRenderTargetCache) static std::byte
        render_target_cache[sizeof(MetalRenderTargetCache)];
    alignas(MetalCommandProcessor) static std::byte
        command_processor[sizeof(MetalCommandProcessor)];
    MetalTransferEncoder encoder(
        device, reinterpret_cast<MetalRenderTargetCache&>(render_target_cache),
        reinterpret_cast<MetalCommandProcessor&>(command_processor));
    for (uint32_t attachments = 1; attachments < 16; ++attachments) {
      for (uint32_t cleared = 0; cleared < 4; ++cleared) {
        if (!(attachments & (1u << cleared))) {
          continue;
        }
        CheckClear(queue, encoder, attachments, cleared, false, 1);
        CheckClear(queue, encoder, attachments, cleared, false, 4);
        CheckClear(queue, encoder, attachments, cleared, true, 1);
      }
    }
  }
  queue->release();
  device->release();
}

}  // namespace test
}  // namespace metal
}  // namespace gpu
}  // namespace xe
