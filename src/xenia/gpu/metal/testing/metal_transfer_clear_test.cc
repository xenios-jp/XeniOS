/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <array>
#include <cstddef>
#include <cstdint>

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

// Clears one attachment by a draw in a pass with the attachments of the mask,
// each filled with a color of its own, and looks at all of them.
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

  MetalTransferEncoder::TransferColorAttachmentFormats formats = {};
  std::array<MTL::Texture*, 4> drawn = {};
  std::array<MTL::Texture*, 4> read = {};
  auto* pass = MTL::RenderPassDescriptor::renderPassDescriptor();
  for (uint32_t i = 0; i < 4; ++i) {
    if (!(attachments & (1u << i))) {
      continue;
    }
    formats[i] = format;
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

  MTL::RenderPipelineState* pipeline = encoder.GetOrCreateTransferClearPipeline(
      format, is_uint, false, sample_count, cleared, &formats);
  REQUIRE(pipeline);
  MTL::CommandBuffer* command_buffer = queue->commandBuffer();
  auto* render_encoder = command_buffer->renderCommandEncoder(pass);
  render_encoder->setRenderPipelineState(pipeline);
  if (is_uint) {
    const uint32_t color[4] = {kClearFirst, kClearFirst + 1, kClearFirst + 2,
                               kClearFirst + 3};
    render_encoder->setFragmentBytes(color, sizeof(color), 0);
  } else {
    const float color[4] = {kClearFirst / 255.0f, (kClearFirst + 1) / 255.0f,
                            (kClearFirst + 2) / 255.0f,
                            (kClearFirst + 3) / 255.0f};
    render_encoder->setFragmentBytes(color, sizeof(color), 0);
  }
  render_encoder->drawPrimitives(MTL::PrimitiveTypeTriangle, NS::UInteger(0),
                                 NS::UInteger(3));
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
    expected.fill(Pixel(i == cleared ? kClearFirst : 10 * i + 1));
    CAPTURE(i);
    CHECK(pixels == expected);
    read[i]->release();
    drawn[i]->release();
  }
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
        reinterpret_cast<MetalRenderTargetCache&>(render_target_cache),
        reinterpret_cast<MetalCommandProcessor&>(command_processor));
    REQUIRE(encoder.Initialize(device));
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

TEST_CASE("The first clear of a new render target has to reach all of it",
          "[metal_transfer]") {
  MetalRenderTargetCache::MetalRenderTarget target({});
  CHECK(target.needs_initial_clear());
  CHECK(target.contents_undefined());
  // Also when the first clear is a guest one left for the next pass.
  target.DeferDepthClear(0.0f, 0);
  CHECK(target.contents_undefined());
  target.SetNeedsInitialClear(false);
  CHECK_FALSE(target.needs_initial_clear());
  CHECK_FALSE(target.contents_undefined());
}

}  // namespace test
}  // namespace metal
}  // namespace gpu
}  // namespace xe
