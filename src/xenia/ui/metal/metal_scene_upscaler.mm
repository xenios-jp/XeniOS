/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/ui/metal/metal_scene_upscaler.h"

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <simd/simd.h>
#if __has_include(<MetalFX/MetalFX.h>)
#import <MetalFX/MetalFX.h>
#define XE_METALFX_AVAILABLE 1
#else
#define XE_METALFX_AVAILABLE 0
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <memory>
#include <utility>

#include "xenia/base/logging.h"
#include "xenia/ui/metal/metal_frame_shaders.h"

namespace xe {
namespace ui {
namespace metal {

namespace {

struct MotionConstants {
  simd_float4x4 world_to_last;
  simd_float4x4 held_to_last;
  simd_float2 jitter;
  simd_float2 last_jitter;
  float held_depth;
  uint32_t frame;
};

// Pixels of a side of the blocks what moves by itself is looked for in.
constexpr uint32_t kBlockSize = 8;

}  // namespace

struct MetalSceneUpscaler::State {
  // What doesn't depend on the size.
  struct Pipelines {
    id<MTLComputePipelineState> soften = nil;
    id<MTLComputePipelineState> find = nil;
    id<MTLComputePipelineState> motion = nil;

    ~Pipelines() {
      [soften release];
      [find release];
      [motion release];
    }

    bool Create(id<MTLDevice> device) {
      const auto pipeline = [&](NSString* name) -> id<MTLComputePipelineState> {
        return [MetalFrameShaders::Get(device, name) retain];
      };
      soften = pipeline(@"xe_upscale_soften");
      find = pipeline(@"xe_upscale_find");
      motion = pipeline(@"xe_upscale_motion");
      if (!soften || !find || !motion) {
        XELOGE("Scene upscaler: no pipelines");
        return false;
      }
      return true;
    }
  };

  // Those of the guest's pictures and of the ones made.
  using Size = std::array<uint32_t, 4>;

  // Made in the background, and only used by the guest's renderer once done.
  struct Made {
    Size size = {};
    std::shared_ptr<Pipelines> pipelines;
    id scaler = nil;  // id<MTLFXTemporalScaler>
    id<MTLTexture> motion = nil;
    // Where the picture doesn't look like the last one, if the scaler can be told.
    id<MTLTexture> changed = nil;
    // Of this picture and the last, in turns.
    id<MTLTexture> soft[2] = {};
    id<MTLTexture> found[2] = {};
    // Written in turns.
    id<MTLTexture> outputs[4] = {};
    bool is_usable = false;
    bool is_reported = false;
    std::atomic<bool> is_done = false;

    ~Made() {
      [scaler release];
      [motion release];
      [changed release];
      for (std::span<id<MTLTexture>> textures :
           {std::span<id<MTLTexture>>(soft), std::span<id<MTLTexture>>(found),
            std::span<id<MTLTexture>>(outputs)}) {
        for (id<MTLTexture> texture : textures) {
          [texture release];
        }
      }
    }

    bool Create(id<MTLDevice> device);
  };

  id<MTLDevice> device = nil;
  std::shared_ptr<Made> made;
  // The next one, while it's being made, or if it can't be.
  std::shared_ptr<Scaler> next;
  uint32_t upscaled = 0;
  // Nothing has gone through the scaler yet.
  bool is_new = false;

  ~State() {
    ReleaseSized();
    for (id object : {take, split, finish, soften, find, motion}) {
      [object release];
    }
    // Both are kept until it's done, even if this is gone by then.
    const std::shared_ptr<Made> making = next;
    id<MTLDevice> making_device = device;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
      @autoreleasepool {
        making->is_usable = has_pipelines && making->Create(making_device);
      }
      making->is_done.store(true, std::memory_order_release);
    });
  }
  if (!made || made->size[0] != width || made->size[1] != height) {
    return false;
  }
  // One for a slightly smaller or larger screen does until the next is done.
  const double shape = double(made->size[2]) * output_height;
  const double wanted_shape = double(made->size[3]) * output_width;
  if (std::abs(shape - wanted_shape) > 0.02 * wanted_shape) {
    return false;
  }
  output_width = made->size[2];
  output_height = made->size[3];
  return true;
}

bool MetalSceneUpscaler::State::Made::Create(id<MTLDevice> device) {
#if XE_METALFX_AVAILABLE
  if (!pipelines) {
    pipelines = std::make_shared<Pipelines>();
    if (!pipelines->Create(device)) {
      return false;
    }
  }
  const auto [width, height, output_width, output_height] = size;
  const auto texture = [&](MTLPixelFormat format, uint32_t texture_width, uint32_t texture_height,
                           MTLTextureUsage usage) {
    MTLTextureDescriptor* descriptor =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format
                                                           width:texture_width
                                                          height:texture_height
                                                       mipmapped:NO];
    descriptor.usage = usage | MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead |
                       MTLTextureUsageShaderWrite;
    descriptor.storageMode = MTLStorageModePrivate;
    return [device newTextureWithDescriptor:descriptor];
  };
  if (@available(macOS 14.0, iOS 17.0, *)) {
    MTLFXTemporalScalerDescriptor* descriptor = [[MTLFXTemporalScalerDescriptor new] autorelease];
    descriptor.inputWidth = width;
    descriptor.inputHeight = height;
    descriptor.outputWidth = output_width;
    descriptor.outputHeight = output_height;
    descriptor.colorTextureFormat = MTLPixelFormatRGB10A2Unorm;
    descriptor.outputTextureFormat = MTLPixelFormatRGB10A2Unorm;
    descriptor.depthTextureFormat = MTLPixelFormatR32Float;
    descriptor.motionTextureFormat = MTLPixelFormatRG16Float;
    if (@available(macOS 14.4, iOS 17.4, *)) {
      descriptor.reactiveMaskTextureEnabled = YES;
      descriptor.reactiveMaskTextureFormat = MTLPixelFormatR8Unorm;
    }
    id<MTLFXTemporalScaler> new_scaler = [descriptor newTemporalScalerWithDevice:device];
    scaler = new_scaler;
    if (new_scaler) {
      new_scaler.depthReversed = YES;
      new_scaler.motionVectorScaleX = 1.0f;
      new_scaler.motionVectorScaleY = 1.0f;
      motion = texture(MTLPixelFormatRG16Float, width, height, new_scaler.motionTextureUsage);
      changed = texture(MTLPixelFormatR8Unorm, width, height, MTLTextureUsageUnknown);
      for (int i = 0; i < 2; ++i) {
        soft[i] = texture(MTLPixelFormatRGB10A2Unorm, width, height, MTLTextureUsageUnknown);
        found[i] = texture(MTLPixelFormatRGBA16Float, (width + kBlockSize - 1) / kBlockSize,
                           (height + kBlockSize - 1) / kBlockSize, MTLTextureUsageUnknown);
      }
      for (id<MTLTexture>& output : outputs) {
        output = texture(MTLPixelFormatRGB10A2Unorm, output_width, output_height,
                         new_scaler.outputTextureUsage);
      }
    }
  }
  return scaler && motion && changed && soft[0] && soft[1] && found[0] && found[1] && outputs[0] &&
         outputs[1] && outputs[2] && outputs[3];
#else
  return false;
#endif
}

MetalSceneUpscaler::MetalSceneUpscaler(id<MTLDevice> device) : state_(std::make_unique<State>()) {
  state_->device = [device retain];
}

MetalSceneUpscaler::~MetalSceneUpscaler() = default;

bool MetalSceneUpscaler::IsSupported(MTL::Device* device) {
#if XE_METALFX_AVAILABLE
  if (@available(macOS 14.0, iOS 17.0, *)) {
    static const bool supported = [MTLFXTemporalScalerDescriptor
        supportsDevice:(id<MTLDevice>)device];
    return supported;
  }
#endif
  return false;
}

void MetalSceneUpscaler::LimitSize(id<MTLDevice> device, uint32_t width, uint32_t height,
                                   uint32_t& output_width, uint32_t& output_height) {
  float most = 2.0f;
#if XE_METALFX_AVAILABLE
  if (@available(macOS 14.0, iOS 17.0, *)) {
    static const float supported =
        [MTLFXTemporalScalerDescriptor supportedInputContentMaxScaleForDevice:device];
    most = std::max(most, supported);
  }
#endif
  output_width = std::clamp(output_width, width, uint32_t(float(width) * most));
  output_height = std::clamp(output_height, height, uint32_t(float(height) * most));
}

bool MetalSceneUpscaler::Prepare(uint32_t width, uint32_t height, uint32_t& output_width,
                                 uint32_t& output_height) {
  State& state = *state_;
  const State::Size wanted = {width, height, output_width, output_height};
  if (state.next && state.next->is_done.load(std::memory_order_acquire)) {
    if (state.next->is_usable && state.next->size != wanted) {
      // The screen has changed again since.
      state.next = nullptr;
    } else if (state.next->is_usable) {
      const auto [from_width, from_height, to_width, to_height] = state.next->size;
      XELOGI("MetalFX enlarges {}x{} to {}x{} over time", from_width, from_height, to_width,
             to_height);
      state.made = std::exchange(state.next, nullptr);
      state.is_new = true;
    } else if (state.next->size != wanted) {
      state.next = nullptr;
    } else if (state.made || !state.next->is_reported) {
      XELOGW("MetalFX can't enlarge {}x{} to {}x{} over time", width, height, output_width,
             output_height);
      state.next->is_reported = true;
      state.made = nullptr;
    }
  }
  return true;
}

id<MTLTexture> MetalSceneUpscaler::Upscale(id<MTLCommandBuffer> command_buffer,
                                           const Frame& frame) {
  State& state = *state_;
  const uint32_t width = uint32_t(frame.scene.width);
  const uint32_t height = uint32_t(frame.scene.height);
  id<MTLTexture> output = nil;
#if XE_METALFX_AVAILABLE
  if (@available(macOS 14.0, iOS 17.0, *)) {
    @autoreleasepool {
      if (!state.made || state.made->size[0] != width || state.made->size[1] != height) {
        return nil;
      }
      State::Made& made = *state.made;
      const bool reset = std::exchange(state.is_new, false) || frame.reset;
      const uint32_t now = ++state.upscaled & 1;
      const MotionConstants constants = {frame.world_to_last, frame.held_to_last, frame.jitter,
                                         frame.last_jitter,   frame.held_depth,   state.upscaled};
      const MTLSize group = MTLSizeMake(8, 8, 1);
      if (reset) {
        // Nothing has moved yet.
        MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
        pass.colorAttachments[0].texture = made.found[now ^ 1];
        pass.colorAttachments[0].loadAction = MTLLoadActionClear;
        pass.colorAttachments[0].storeAction = MTLStoreActionStore;
        pass.colorAttachments[0].clearColor = MTLClearColorMake(0.0, 0.0, 0.0, 0.0);
        [[command_buffer renderCommandEncoderWithDescriptor:pass] endEncoding];
      }
      id<MTLComputeCommandEncoder> encoder = [command_buffer computeCommandEncoder];
      encoder.label = @"Motion for MetalFX";
      [encoder setBytes:&constants length:sizeof(constants) atIndex:0];
      [encoder setComputePipelineState:made.pipelines->soften];
      [encoder setTexture:frame.scene atIndex:0];
      [encoder setTexture:made.soft[now] atIndex:1];
      [encoder dispatchThreads:MTLSizeMake(width, height, 1) threadsPerThreadgroup:group];
      [encoder setComputePipelineState:made.pipelines->find];
      [encoder setTexture:frame.depth atIndex:0];
      [encoder setTexture:made.soft[now] atIndex:1];
      [encoder setTexture:made.soft[reset ? now : now ^ 1] atIndex:2];
      [encoder setTexture:made.found[now ^ 1] atIndex:3];
      [encoder setTexture:made.found[now] atIndex:4];
      [encoder dispatchThreads:MTLSizeMake(made.found[now].width, made.found[now].height, 1)
          threadsPerThreadgroup:group];
      [encoder setComputePipelineState:made.pipelines->motion];
      [encoder setTexture:frame.scene atIndex:1];
      [encoder setTexture:frame.last_scene atIndex:2];
      [encoder setTexture:made.found[now] atIndex:3];
      [encoder setTexture:made.motion atIndex:4];
      [encoder setTexture:made.soft[now] atIndex:5];
      [encoder setTexture:made.soft[reset ? now : now ^ 1] atIndex:6];
      [encoder setTexture:made.changed atIndex:7];
      [encoder dispatchThreads:MTLSizeMake(width, height, 1) threadsPerThreadgroup:group];
      [encoder endEncoding];

      output = made.outputs[state.upscaled & 3];
      id<MTLFXTemporalScaler> scaler = (id<MTLFXTemporalScaler>)made.scaler;
      scaler.colorTexture = frame.scene;
      scaler.depthTexture = frame.depth;
      scaler.motionTexture = made.motion;
      if (@available(macOS 14.4, iOS 17.4, *)) {
        scaler.reactiveMaskTexture = made.changed;
      }
      scaler.outputTexture = output;
      scaler.inputContentWidth = width;
      scaler.inputContentHeight = height;
      scaler.jitterOffsetX = frame.jitter.x;
      scaler.jitterOffsetY = frame.jitter.y;
      scaler.reset = reset;
      [scaler encodeToCommandBuffer:command_buffer];
    }
  }
#endif
  return output;
}

}  // namespace metal
}  // namespace ui
}  // namespace xe
