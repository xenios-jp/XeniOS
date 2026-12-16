/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/ui/metal/metal_hdr_output.h"

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#if TARGET_OS_IPHONE
#import <UIKit/UIKit.h>
#else
#import <AppKit/AppKit.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "xenia/base/cvar.h"
#include "xenia/base/logging.h"

DEFINE_bool(metal_presenter_hdr, true,
            "Show a game brighter than white where its patch makes an HDR picture and the "
            "screen can (EDR).",
            "Metal");
DEFINE_double(metal_presenter_hdr_minimum, 1.2,
              "The least headroom of the screen with which HDR is shown.", "Metal");

namespace xe {
namespace ui {
namespace metal {

namespace {

constexpr char kSource[] = R"(
#include <metal_stdlib>
using namespace metal;

struct HdrVertex {
  float2 offset;
  float2 size;
};
struct HdrFragment {
  int2 output_offset;
  float2 output_size_inv;
  float headroom;
  float reference;
  float offset;
  uint has_gain;
};

vertex float4 xe_hdr_vs(uint id [[vertex_id]], constant HdrVertex& c [[buffer(0)]]) {
  return float4(c.offset + float2((uint2(id) >> uint2(0u, 1u)) & 1u) * c.size, 0.0f, 1.0f);
}

static float3 xe_hdr_linear(float3 coded) {
  return select(pow((coded + 0.055f) / 1.055f, 2.4f), coded / 12.92f, coded <= 0.04045f);
}

fragment float4 xe_hdr_ps(float4 position [[position]], texture2d<float> picture [[texture(0)]],
                          texture2d<half> gain [[texture(1)]], sampler s [[sampler(0)]],
                          constant HdrFragment& c [[buffer(0)]]) {
  // As guest_output_bilinear: mixed as coded, as a normal screen gets it.
  float2 at = (floor(position.xy) - float2(c.output_offset) + 0.5f) * c.output_size_inv;
  float3 coded = saturate(picture.sample(s, at, level(0.0f)).rgb);
  float3 sdr = xe_hdr_linear(coded);
  if (!c.has_gain) {
    return float4(sdr, 1.0f);
  }
  // Most of the picture has none: one filtered read says so.
  float3 nearby = float3(gain.sample(s, at, level(0.0f)).rgb);
  if (dot(abs(nearby), float3(1.0f)) < 1.0e-4f) {
    return float4(sdr, 1.0f);
  }
  // The gain's four texels around, each as much as its picture was like this
  // one: the gain of a bright sky stays off the dark edge of a tree in front of
  // it when the picture is larger than the gain, or has moved since.
  float guide = dot(coded, float3(0.2126f, 0.7152f, 0.0722f));
  int2 size = int2(gain.get_width(), gain.get_height());
  float2 texel = at * float2(size) - 0.5f;
  int2 base = int2(floor(texel));
  float2 part = texel - floor(texel);
  float3 sum = 0.0f;
  float weights = 0.0f, closest = 1.0e9f;
  float3 closest_gain = 0.0f;
  for (int i = 0; i < 4; ++i) {
    int2 o = int2(i & 1, i >> 1);
    float4 t = float4(gain.read(uint2(clamp(base + o, int2(0), size - 1))));
    float d = t.a - guide;
    float w = (o.x ? part.x : 1.0f - part.x) * (o.y ? part.y : 1.0f - part.y) *
              exp(-d * d * 150.0f);
    sum += t.rgb * w;
    weights += w;
    if (abs(d) < closest) {
      closest = abs(d);
      closest_gain = t.rgb;
    }
  }
  float3 log_gain = weights > 0.02f ? sum / weights : (closest < 0.1f ? closest_gain : 0.0f);
  float3 light = max((sdr + c.offset) * exp2(log_gain) - c.offset, 0.0f);
  // What's above white, up to the reference, into what the screen has: the
  // same way for the three, which keeps the hue, and only above white.
  float most = max(max(light.r, light.g), light.b);
  if (most > 1.0f) {
    float room = c.headroom - 1.0f, top = c.reference - 1.0f, over = most - 1.0f;
    float fitted = room >= top ? over
                   : room <= 0.0f
                       ? 0.0f
                       : min(over * (1.0f + over * room / (top * top)) / (1.0f + over / room), room);
    light *= (1.0f + fitted) / most;
  }
  return float4(light, 1.0f);
}
)";

struct FragmentConstants {
  int32_t output_offset[2];
  float output_size_inv[2];
  float headroom;
  float reference;
  float offset;
  uint32_t has_gain;
};

void Release(void* object) { [(id)object release]; }

}  // namespace

MetalHdrOutput::MetalHdrOutput(MTL::Device* device) : device_(device) {}

MetalHdrOutput::~MetalHdrOutput() {
  [(id)pipeline_ release];
  [(id)sampler_ release];
  [view_ release];
}

void MetalHdrOutput::SetView(id view) {
  if (view_ != view) {
    [view_ release];
    view_ = [view retain];
  }
  last_poll_ = 0.0;
}

void MetalHdrOutput::Poll() {
  const double now = CACurrentMediaTime();
  // The headroom changes with the brightness and the heat, with no notice on
  // iOS, so it's asked for a few times a second.
  if (now - last_poll_ < 0.2 || is_polling_.exchange(true)) {
    return;
  }
  last_poll_ = now;
  id view = [view_ retain];
  dispatch_async(dispatch_get_main_queue(), ^{
    float potential = 1.0f, current = 1.0f;
#if TARGET_OS_IPHONE
    UIScreen* screen = ((UIView*)view).window.screen ?: UIScreen.mainScreen;
    if (@available(iOS 16.0, *)) {
      potential = float(screen.potentialEDRHeadroom);
      current = float(screen.currentEDRHeadroom);
    }
#else
    NSScreen* screen = ((NSView*)view).window.screen ?: NSScreen.mainScreen;
    potential = float(screen.maximumPotentialExtendedDynamicRangeColorComponentValue);
    current = float(screen.maximumExtendedDynamicRangeColorComponentValue);
#endif
    potential = std::max(potential, 1.0f);
    current = std::max(current, 1.0f);
    // Once per screen, and when the brightness or the heat change what it gives by a quarter.
    const float logged_potential = potential_.exchange(potential, std::memory_order_relaxed);
    if (potential != logged_potential || current > logged_current_ * 1.25f ||
        current < logged_current_ / 1.25f) {
      logged_current_ = current;
      XELOGI("HDR output: the screen shows up to {:.2f} times white, {:.2f} now", potential,
             current);
    }
    current_.store(current, std::memory_order_relaxed);
    is_polling_.store(false);
    [view release];
  });
}

bool MetalHdrOutput::EnsurePipeline() {
  if (is_pipeline_ready_.load(std::memory_order_acquire)) {
    return true;
  }
  if (is_pipeline_started_) {
    return false;
  }
  is_pipeline_started_ = true;
  // Made away from the paint thread; SDR until it's there.
  id<MTLDevice> device = (__bridge id<MTLDevice>)device_;
  [device retain];
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
    NSError* error = nil;
    MTLCompileOptions* options = [[MTLCompileOptions alloc] init];
    id<MTLLibrary> library = [device newLibraryWithSource:@(kSource) options:options error:&error];
    [options release];
    id<MTLRenderPipelineState> pipeline = nil;
    if (library) {
      MTLRenderPipelineDescriptor* descriptor = [[MTLRenderPipelineDescriptor alloc] init];
      id<MTLFunction> vs = [library newFunctionWithName:@"xe_hdr_vs"];
      id<MTLFunction> ps = [library newFunctionWithName:@"xe_hdr_ps"];
      descriptor.vertexFunction = vs;
      descriptor.fragmentFunction = ps;
      descriptor.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA16Float;
      pipeline = [device newRenderPipelineStateWithDescriptor:descriptor error:&error];
      [vs release];
      [ps release];
      [descriptor release];
      [library release];
    }
    MTLSamplerDescriptor* sampler_descriptor = [[MTLSamplerDescriptor alloc] init];
    sampler_descriptor.minFilter = MTLSamplerMinMagFilterLinear;
    sampler_descriptor.magFilter = MTLSamplerMinMagFilterLinear;
    sampler_descriptor.sAddressMode = MTLSamplerAddressModeClampToEdge;
    sampler_descriptor.tAddressMode = MTLSamplerAddressModeClampToEdge;
    id<MTLSamplerState> sampler = [device newSamplerStateWithDescriptor:sampler_descriptor];
    [sampler_descriptor release];
    if (!pipeline || !sampler) {
      XELOGE("HDR output: {}", error ? error.localizedDescription.UTF8String : "no pipeline");
      [pipeline release];
      [sampler release];
    } else {
      std::lock_guard<std::mutex> lock(pipeline_mutex_);
      pipeline_ = pipeline;
      sampler_ = sampler;
      is_pipeline_ready_.store(true, std::memory_order_release);
    }
    [device release];
  });
  return false;
}

void MetalHdrOutput::SetLayer(CAMetalLayer* layer, bool hdr) {
  if (hdr) {
    layer.pixelFormat = MTLPixelFormatRGBA16Float;
    // Display P3 as the screens of Apple's devices: what's within white looks
    // as with the 8-bit layer, which isn't color-matched.
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceExtendedLinearDisplayP3);
    layer.colorspace = space;
    CGColorSpaceRelease(space);
    if (@available(iOS 16.0, macOS 10.11, *)) {
      layer.wantsExtendedDynamicRangeContent = YES;
    }
  } else {
    if (@available(iOS 16.0, macOS 10.11, *)) {
      layer.wantsExtendedDynamicRangeContent = NO;
    }
    layer.colorspace = nil;
    layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
  }
  XELOGI("HDR output: {}", hdr ? "on" : "off");
}

void MetalHdrOutput::Reset(CAMetalLayer* layer) {
  bool is_hdr = layer && (layer == hdr_layer_ || layer.pixelFormat == MTLPixelFormatRGBA16Float);
  if (@available(iOS 16.0, macOS 10.11, *)) {
    is_hdr |= layer && layer.wantsExtendedDynamicRangeContent;
  }
  if (is_hdr) {
    SetLayer(layer, false);
  }
  hdr_layer_ = nullptr;
  headroom_ = 1.0f;
  is_on_.store(false, std::memory_order_relaxed);
}

bool MetalHdrOutput::Update(CAMetalLayer* layer, bool wanted) {
  const double now = CACurrentMediaTime();
  const double elapsed = std::clamp(now - last_update_, 0.0, 1.0);
  last_update_ = now;
  bool on = false;
  if (wanted && cvars::metal_presenter_hdr && layer) {
    Poll();
    const float potential = potential_.load(std::memory_order_relaxed);
    on = potential >= float(cvars::metal_presenter_hdr_minimum) && EnsurePipeline();
    if (on) {
      // The screen gives more only once something asks for it.
      const float target = std::max(current_.load(std::memory_order_relaxed), 1.0f);
      // Eased over about a quarter of a second, not to pump with each change.
      headroom_ += (target - headroom_) * float(1.0 - std::exp(-elapsed / 0.25));
    }
  }
  if (!on) {
    headroom_ = 1.0f;
  }
  if (layer && (layer != hdr_layer_) == on) {
    SetLayer(layer, on);
    hdr_layer_ = on ? layer : nullptr;
  }
  is_on_.store(on, std::memory_order_relaxed);
  return on;
}

void MetalHdrOutput::TakeGain(uint32_t slot, MTL::CommandQueue* queue, MTL::Texture* gain) {
  if (slot >= kSlots) {
    return;
  }
  std::shared_ptr<void> copy;
  if (gain && is_on()) {
    std::shared_ptr<void> old;
    {
      std::lock_guard<std::mutex> lock(gains_mutex_);
      old = gains_[slot];
    }
    id<MTLTexture> source = (__bridge id<MTLTexture>)gain;
    id<MTLTexture> texture = (id<MTLTexture>)old.get();
    // A new one when another frame still could be using this, or the size changed.
    if (!texture || old.use_count() > 2 || texture.width != source.width ||
        texture.height != source.height) {
      MTLTextureDescriptor* descriptor =
          [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:source.pixelFormat
                                                             width:source.width
                                                            height:source.height
                                                         mipmapped:NO];
      descriptor.usage = MTLTextureUsageShaderRead;
      descriptor.storageMode = MTLStorageModePrivate;
      texture = [(__bridge id<MTLDevice>)device_ newTextureWithDescriptor:descriptor];
      if (!texture) {
        return;
      }
      texture.label = @"HDR gain";
      copy = std::shared_ptr<void>(texture, Release);
    } else {
      copy = old;
    }
    id<MTLCommandBuffer> command_buffer = [(__bridge id<MTLCommandQueue>)queue commandBuffer];
    command_buffer.label = @"HDR gain";
    id<MTLBlitCommandEncoder> blit = [command_buffer blitCommandEncoder];
    [blit copyFromTexture:source toTexture:texture];
    [blit endEncoding];
    [command_buffer commit];
  }
  std::lock_guard<std::mutex> lock(gains_mutex_);
  gains_[slot] = std::move(copy);
}

std::shared_ptr<void> MetalHdrOutput::GetGain(uint32_t slot) {
  if (slot >= kSlots) {
    return nullptr;
  }
  std::lock_guard<std::mutex> lock(gains_mutex_);
  return gains_[slot];
}

bool MetalHdrOutput::EncodeDraw(id render_encoder, const Draw& draw, id picture, id gain) {
  id<MTLRenderCommandEncoder> encoder = render_encoder;
  id<MTLRenderPipelineState> pipeline;
  id<MTLSamplerState> sampler;
  {
    std::lock_guard<std::mutex> lock(pipeline_mutex_);
    pipeline = pipeline_;
    sampler = sampler_;
  }
  if (!pipeline || !picture) {
    return false;
  }
  const float vertex[4] = {draw.rect_offset[0], draw.rect_offset[1], draw.rect_size[0],
                           draw.rect_size[1]};
  FragmentConstants fragment = {{draw.output_offset[0], draw.output_offset[1]},
                                {draw.output_size_inv[0], draw.output_size_inv[1]},
                                std::max(headroom_, 1.0f),
                                kReference,
                                kOffset,
                                gain ? 1u : 0u};
  [encoder setRenderPipelineState:pipeline];
  [encoder setVertexBytes:vertex length:sizeof(vertex) atIndex:0];
  [encoder setFragmentBytes:&fragment length:sizeof(fragment) atIndex:0];
  [encoder setFragmentTexture:picture atIndex:0];
  [encoder setFragmentTexture:gain atIndex:1];
  [encoder setFragmentSamplerState:sampler atIndex:0];
  [encoder drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
  return true;
}

}  // namespace metal
}  // namespace ui
}  // namespace xe
