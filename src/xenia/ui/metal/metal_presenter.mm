/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/ui/metal/metal_presenter.h"

#include <mach/mach_time.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>

#include "third_party/metal-cpp/Metal/Metal.hpp"

#include "xenia/base/cvar.h"
#include "xenia/base/logging.h"
#include "xenia/gpu/shaders/bytecode/metal/apply_gamma_pwl_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/apply_gamma_pwl_fxaa_luma_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/apply_gamma_table_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/apply_gamma_table_fxaa_luma_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/fxaa_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/fxaa_extreme_cs.h"
#include "xenia/ui/metal/metal_provider.h"
#include "xenia/ui/metal/metal_scene_upscaler.h"
#include "xenia/ui/metal/metal_touch_glass.h"
#include "xenia/ui/shaders/bytecode/metal/guest_output_bilinear_dither_ps.h"
#include "xenia/ui/shaders/bytecode/metal/guest_output_bilinear_ps.h"
#include "xenia/ui/shaders/bytecode/metal/guest_output_triangle_strip_rect_vs.h"
#if !XE_PLATFORM_IOS
#include "xenia/ui/surface_mac.h"
#endif

#if XE_PLATFORM_IOS
#import <UIKit/UIKit.h>
#else
#import <Cocoa/Cocoa.h>
#endif
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#include <TargetConditionals.h>
#import <dispatch/dispatch.h>
#if __has_include(<MetalFX/MetalFX.h>)
#import <MetalFX/MetalFX.h>
#define XE_METALFX_AVAILABLE 1
#else
#define XE_METALFX_AVAILABLE 0
#endif

DEFINE_bool(metal_presenter_force_10bpc, true,
            "Force RGB10A2 guest output for presenter (reduces gamma conversion cost).", "Metal");
DEFINE_bool(metal_presenter_use_metalfx, false,
            "Use MetalFX spatial scaling when upscaling guest output.", "Metal");
DEFINE_bool(metal_presenter_metalfx_jitter, true,
            "With patch_metalfx: move the game's camera by a part of a pixel, "
            "another one in each picture, for detail where nothing moves.",
            "Metal");
DEFINE_int32(metal_presenter_metalfx_color_processing, 0,
             "MetalFX color processing mode: 0=perceptual, 1=linear.", "Metal");
DEFINE_int32(metal_presenter_metalfx_scale_x, 0,
             "MetalFX scale factor X (1=1x, 2=2x, etc). 0 = Fit Window.", "Metal");
DEFINE_int32(metal_presenter_metalfx_scale_y, 0,
             "MetalFX scale factor Y (1=1x, 2=2x, etc). 0 = Fit Window.", "Metal");
DEFINE_bool(metal_presenter_use_backing_scale, false,
            "Use macOS backing scale (Retina) for CAMetalLayer drawable size. "
            "If false, drawable size equals logical window size (lower GPU cost, "
            "less sharp).",
            "Metal");
DEFINE_bool(metal_presenter_debug_markers, false,
            "Add Metal debug markers for presenter passes and conversions.", "Metal");
DEFINE_bool(metal_allow_tearing, true,
            "Disable CAMetalLayer vsync so presents are not gated by the compositor. "
            "Required for framerate_limit to behave as the authoritative pacer on "
            "macOS; may introduce visible tearing if framerate_limit is disabled or "
            "set above the display refresh rate.",
            "Metal");

namespace xe {
namespace ui {
namespace metal {

// Enlarges pictures to their size on the screen with MetalFX's spatial scaler.
// For one thread.
struct MetalPresenter::Enlarger {
  ~Enlarger() { Release(); }

  // The enlarged picture, or the same one when MetalFX is off, can't, or has
  // nothing to enlarge.
  id<MTLTexture> Encode(id<MTLCommandBuffer> command_buffer, id<MTLTexture> picture,
                        uint32_t input_width, uint32_t input_height, uint32_t output_width,
                        uint32_t output_height) {
#if XE_METALFX_AVAILABLE
    if (!IsMetalFXOn()) {
      return picture;
    }
    // Allow manual override of MetalFX output size
    if (cvars::metal_presenter_metalfx_scale_x > 0) {
      output_width = input_width * cvars::metal_presenter_metalfx_scale_x;
    }
    if (cvars::metal_presenter_metalfx_scale_y > 0) {
      output_height = input_height * cvars::metal_presenter_metalfx_scale_y;
    }
    // It only enlarges: a frame wider or taller than its place on the screen is
    // left to the bilinear pass.
    if (output_width < input_width || output_height < input_height ||
        (output_width == input_width && output_height == input_height)) {
      return picture;
    }
    if (@available(macOS 13.0, iOS 16.0, *)) {
      const bool linear = cvars::metal_presenter_metalfx_color_processing == 1;
      const std::array<uint64_t, 6> made_for = {
          input_width, input_height, output_width, output_height, uint64_t(picture.pixelFormat),
          linear};
      if (made_for != made_for_) {
        Release();
        made_for_ = made_for;
        if (![MTLFXSpatialScalerDescriptor supportsDevice:picture.device]) {
          return picture;
        }
        MTLFXSpatialScalerDescriptor* scaler_descriptor =
            [[MTLFXSpatialScalerDescriptor new] autorelease];
        scaler_descriptor.inputWidth = input_width;
        scaler_descriptor.inputHeight = input_height;
        scaler_descriptor.outputWidth = output_width;
        scaler_descriptor.outputHeight = output_height;
        scaler_descriptor.colorTextureFormat = picture.pixelFormat;
        scaler_descriptor.outputTextureFormat = picture.pixelFormat;
        scaler_descriptor.colorProcessingMode =
            linear ? MTLFXSpatialScalerColorProcessingModeLinear
                   : MTLFXSpatialScalerColorProcessingModePerceptual;
        id<MTLFXSpatialScaler> scaler =
            [scaler_descriptor newSpatialScalerWithDevice:picture.device];
        scaler_ = scaler;
        if (!scaler) {
          XELOGW("MetalFX can't enlarge {}x{} to {}x{}", input_width, input_height, output_width,
                 output_height);
          return picture;
        }
        MTLTextureDescriptor* descriptor =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:picture.pixelFormat
                                                               width:output_width
                                                              height:output_height
                                                           mipmapped:NO];
        descriptor.usage = scaler.outputTextureUsage | MTLTextureUsageShaderRead;
        descriptor.storageMode = MTLStorageModePrivate;
        output_ = [picture.device newTextureWithDescriptor:descriptor];
        XELOGI("MetalFX enlarges {}x{} to {}x{}", input_width, input_height, output_width,
               output_height);
      }
      if (scaler_ && output_) {
        id<MTLFXSpatialScaler> scaler = (id<MTLFXSpatialScaler>)scaler_;
        scaler.colorTexture = picture;
        scaler.outputTexture = output_;
        scaler.inputContentWidth = input_width;
        scaler.inputContentHeight = input_height;
        [scaler encodeToCommandBuffer:command_buffer];
        return output_;
      }
    }
#endif
    return picture;
  }

 private:
  void Release() {
    [scaler_ release];
    scaler_ = nil;
    [output_ release];
    output_ = nil;
  }

  std::array<uint64_t, 6> made_for_{};
  id scaler_ = nil;  // id<MTLFXSpatialScaler>
  id<MTLTexture> output_ = nil;
};

MetalPresenter::MetalPresenter(MetalProvider* provider, HostGpuLossCallback host_gpu_loss_callback)
    : Presenter(host_gpu_loss_callback), provider_(provider) {
  device_ = provider_->GetDevice();
  guest_output_textures_.fill(nil);
  guest_output_submissions_.fill(0);
  guest_output_waited_submission_ = 0;
}

MetalPresenter::~MetalPresenter() { Shutdown(); }

bool MetalPresenter::Initialize() {
  // Use the shared MetalProvider command queue so presenter work is serialized
  // after GPU backend rendering and resolves.
  command_queue_ = (__bridge id<MTLCommandQueue>)provider_->GetCommandQueue();
  if (!command_queue_) {
    XELOGE("Metal presenter failed to get command queue");
    return false;
  }

  id<MTLDevice> mtl_device = (__bridge id<MTLDevice>)device_;
  if (!mtl_device) {
    XELOGE("Metal presenter failed to get Metal device");
    return false;
  }
  shared_event_ = [mtl_device newSharedEvent];
  if (!shared_event_) {
    XELOGE("Metal presenter requires MTLSharedEvent for D3D12 parity");
    return false;
  }

  hdr_ = std::make_unique<MetalHdrOutput>(device_);
  XELOGI("Metal presenter initialized with shared command queue");
  return true;
}

void MetalPresenter::Shutdown() {
  uint64_t last_submission = guest_output_submission_counter_.load(std::memory_order_acquire);
  if (shared_event_ && last_submission) {
    [(id<MTLSharedEvent>)shared_event_ waitUntilSignaledValue:last_submission timeoutMS:UINT64_MAX];
  }
  if (command_queue_) {
    command_queue_ = nullptr;
  }
  if (shared_event_) {
    [shared_event_ release];
    shared_event_ = nullptr;
  }
  if (copy_texture_convert_pipeline_2d_) {
    [copy_texture_convert_pipeline_2d_ release];
    copy_texture_convert_pipeline_2d_ = nullptr;
  }
  if (copy_texture_convert_pipeline_2d_array_) {
    [copy_texture_convert_pipeline_2d_array_ release];
    copy_texture_convert_pipeline_2d_array_ = nullptr;
  }
  if (apply_gamma_table_pipeline_) {
    [apply_gamma_table_pipeline_ release];
    apply_gamma_table_pipeline_ = nullptr;
  }
  if (apply_gamma_pwl_pipeline_) {
    [apply_gamma_pwl_pipeline_ release];
    apply_gamma_pwl_pipeline_ = nullptr;
  }
  for (id* fxaa_object :
       {&apply_gamma_table_fxaa_luma_pipeline_, &apply_gamma_pwl_fxaa_luma_pipeline_,
        &fxaa_pipeline_, &fxaa_extreme_pipeline_, &fxaa_sampler_, &fxaa_source_texture_}) {
    [*fxaa_object release];
    *fxaa_object = nullptr;
  }
  if (gamma_output_texture_) {
    [gamma_output_texture_ release];
    gamma_output_texture_ = nullptr;
  }
  gamma_output_width_ = 0;
  gamma_output_height_ = 0;
  if (gamma_ramp_table_texture_) {
    [gamma_ramp_table_texture_ release];
    gamma_ramp_table_texture_ = nullptr;
  }
  if (gamma_ramp_pwl_texture_) {
    [gamma_ramp_pwl_texture_ release];
    gamma_ramp_pwl_texture_ = nullptr;
  }
  if (gamma_ramp_buffer_) {
    [gamma_ramp_buffer_ release];
    gamma_ramp_buffer_ = nullptr;
  }
  if (guest_output_pipeline_bilinear_) {
    [guest_output_pipeline_bilinear_ release];
    guest_output_pipeline_bilinear_ = nullptr;
  }
  if (guest_output_pipeline_bilinear_dither_) {
    [guest_output_pipeline_bilinear_dither_ release];
    guest_output_pipeline_bilinear_dither_ = nullptr;
  }
  if (guest_output_sampler_) {
    [guest_output_sampler_ release];
    guest_output_sampler_ = nullptr;
  }
  guest_output_pipeline_format_ = 0;
  if (frame_rate_overlay_pipeline_) {
    [frame_rate_overlay_pipeline_ release];
    frame_rate_overlay_pipeline_ = nullptr;
  }
  frame_rate_overlay_pipeline_format_ = 0;
  if (touch_glass_pipeline_) {
    [touch_glass_pipeline_ release];
    touch_glass_pipeline_ = nullptr;
  }
  touch_glass_pipeline_format_ = 0;
  enlarger_.reset();
  for (id& guest_output_texture : guest_output_textures_) {
    if (guest_output_texture) {
      [guest_output_texture release];
      guest_output_texture = nil;
    }
  }
  guest_output_submissions_.fill(0);
  guest_output_waited_submission_ = 0;
  last_guest_output_mailbox_index_.store(UINT32_MAX, std::memory_order_relaxed);
  guest_output_submission_counter_.store(0, std::memory_order_relaxed);
  surface_scale_ = 1.0f;
  surface_width_in_points_ = 0;
  surface_height_in_points_ = 0;
  if (hdr_ && metal_layer_) {
    hdr_->Reset(metal_layer_);
  }
  metal_layer_ = nullptr;
  XELOGD("Metal presenter shut down");
}

#if !XE_PLATFORM_IOS
Surface::TypeFlags MetalPresenter::GetSupportedSurfaceTypes() const {
  return Surface::kTypeFlag_MacNSView;
}

#endif  // !XE_PLATFORM_IOS

bool MetalPresenter::CaptureGuestOutput(RawImage& image_out) {
  uint32_t guest_output_mailbox_index;
  id<MTLTexture> guest_output_texture = nil;
  {
    std::unique_lock<std::mutex> guest_output_consumer_lock(
        ConsumeGuestOutput(guest_output_mailbox_index, nullptr, nullptr));
    if (guest_output_mailbox_index != UINT32_MAX) {
      // Once the lock is released, a refresh with another size may release the
      // mailbox's texture.
      guest_output_texture =
          [[guest_output_textures_[guest_output_mailbox_index] retain] autorelease];
    }
  }
  if (!guest_output_texture) {
    return false;
  }

  uint32_t width = static_cast<uint32_t>(guest_output_texture.width);
  uint32_t height = static_cast<uint32_t>(guest_output_texture.height);
  size_t stride = width * 4;  // 4 bytes per pixel

  XELOGD("Metal CaptureGuestOutput: Reading real texture data {}x{} from mailbox index {}", width,
         height, guest_output_mailbox_index);

  image_out.width = width;
  image_out.height = height;
  image_out.stride = stride;
  image_out.data.resize(height * stride);

  MTLResourceOptions options = MTLResourceStorageModeShared | MTLResourceCPUCacheModeWriteCombined;
  id<MTLBuffer> readback_buffer =
      [(__bridge id<MTLDevice>)device_ newBufferWithLength:height * stride options:options];

  if (!readback_buffer) {
    XELOGE("Metal CaptureGuestOutput: Failed to create readback buffer");
    return false;
  }

  id<MTLCommandBuffer> copy_command_buffer = [command_queue_ commandBuffer];
  if (!copy_command_buffer) {
    XELOGE("Metal CaptureGuestOutput: Failed to create command buffer for texture readback");
    [readback_buffer release];
    return false;
  }

  id<MTLBlitCommandEncoder> blit_encoder = [copy_command_buffer blitCommandEncoder];
  if (!blit_encoder) {
    XELOGE("Metal CaptureGuestOutput: Failed to create blit encoder for texture readback");
    [readback_buffer release];
    return false;
  }

  [blit_encoder copyFromTexture:guest_output_texture
                    sourceSlice:0
                    sourceLevel:0
                   sourceOrigin:MTLOriginMake(0, 0, 0)
                     sourceSize:MTLSizeMake(width, height, 1)
                       toBuffer:readback_buffer
              destinationOffset:0
         destinationBytesPerRow:stride
       destinationBytesPerImage:height * stride];

  [blit_encoder endEncoding];

  [copy_command_buffer commit];
  [copy_command_buffer waitUntilCompleted];

  void* buffer_contents = [readback_buffer contents];
  if (!buffer_contents) {
    XELOGE("Metal CaptureGuestOutput: Failed to get readback buffer contents");
    [readback_buffer release];
    return false;
  }

  std::memcpy(image_out.data.data(), buffer_contents, height * stride);

  [readback_buffer release];

  // `stbi_write_png` expects RGBA8. Convert packed 10bpc and BGRA8 to RGBA8
  // and force alpha to 255 (matches D3D12/Vulkan behavior).
  uint8_t* pixel_data = image_out.data.data();
  size_t pixel_count = width * height;
  MTLPixelFormat pixel_format = guest_output_texture.pixelFormat;
  bool is_rgb10a2 = pixel_format == MTLPixelFormatRGB10A2Unorm
#ifdef MTLPixelFormatRGB10A2Unorm_sRGB
                    || pixel_format == MTLPixelFormatRGB10A2Unorm_sRGB
#endif
      ;
  bool is_bgr10a2 = false;
#ifdef MTLPixelFormatBGR10A2Unorm
  if (pixel_format == MTLPixelFormatBGR10A2Unorm) {
    is_bgr10a2 = true;
  }
#endif
#ifdef MTLPixelFormatBGR10A2Unorm_sRGB
  if (pixel_format == MTLPixelFormatBGR10A2Unorm_sRGB) {
    is_bgr10a2 = true;
  }
#endif
  if (is_rgb10a2 || is_bgr10a2) {
    auto to_8bpc = [](uint32_t value) -> uint8_t {
      return static_cast<uint8_t>((value * 255u + 511u) / 1023u);
    };
    std::vector<uint8_t> rgba8(pixel_count * 4);
    const uint32_t* packed = reinterpret_cast<const uint32_t*>(pixel_data);
    for (size_t i = 0; i < pixel_count; ++i) {
      uint32_t value = packed[i];
      uint32_t r = value & 0x3FFu;
      uint32_t g = (value >> 10) & 0x3FFu;
      uint32_t b = (value >> 20) & 0x3FFu;
      if (is_bgr10a2) {
        std::swap(r, b);
      }
      size_t out_offset = i * 4;
      rgba8[out_offset + 0] = to_8bpc(r);
      rgba8[out_offset + 1] = to_8bpc(g);
      rgba8[out_offset + 2] = to_8bpc(b);
      rgba8[out_offset + 3] = 255;
    }
    image_out.data.swap(rgba8);
  } else {
    bool needs_bgra_to_rgba =
        pixel_format == MTLPixelFormatBGRA8Unorm || pixel_format == MTLPixelFormatBGRA8Unorm_sRGB;
    for (size_t i = 0; i < pixel_count; ++i) {
      uint8_t* pixel = pixel_data + i * 4;
      if (needs_bgra_to_rgba) {
        std::swap(pixel[0], pixel[2]);
      }
      pixel[3] = 255;
    }
  }

  XELOGD("Metal CaptureGuestOutput: Successfully read real texture data from "
         "Metal (forced alpha=255)");
  return true;
}

bool MetalPresenter::LayOutGuestOutput(const GuestOutputProperties& guest_output_properties,
                                       const GuestOutputPaintConfig& guest_output_paint_config,
                                       uint32_t drawable_width, uint32_t drawable_height,
                                       uint32_t drawable_format, GuestOutputDraw& draw) {
  GuestOutputPaintFlow guest_output_flow =
      GetGuestOutputPaintFlow(guest_output_properties, drawable_width, drawable_height,
                              drawable_width, drawable_height, guest_output_paint_config);
  if (!guest_output_flow.effect_count || !EnsureGuestOutputPaintResources(drawable_format)) {
    return false;
  }
  size_t effect_index = guest_output_flow.effect_count - 1;
  GuestOutputPaintEffect effect = guest_output_flow.effects[effect_index];
  draw.dither = effect == GuestOutputPaintEffect::kBilinearDither;
  if (effect != GuestOutputPaintEffect::kBilinear &&
      effect != GuestOutputPaintEffect::kBilinearDither) {
    static bool logged_unsupported_effect = false;
    if (!logged_unsupported_effect) {
      logged_unsupported_effect = true;
      XELOGW("Metal presenter: guest output effect {} not supported; "
             "falling back to bilinear",
             static_cast<int>(effect));
    }
    draw.dither = false;
    effect_index = guest_output_flow.effect_count - 1;
  }

  int32_t output_x = 0;
  int32_t output_y = 0;
  guest_output_flow.GetEffectOutputOffset(effect_index, output_x, output_y);
  const std::pair<uint32_t, uint32_t>& output_size =
      guest_output_flow.effect_output_sizes[effect_index];

  float x_to_ndc = 2.0f / float(drawable_width);
  float y_to_ndc = 2.0f / float(drawable_height);
  draw.constants.rect_offset[0] = -1.0f + float(output_x) * x_to_ndc;
  draw.constants.rect_offset[1] = 1.0f - float(output_y) * y_to_ndc;
  draw.output_width = output_size.first;
  draw.output_height = output_size.second;
  draw.output_x = output_x;
  draw.output_y = output_y;
  guest_output_drawn_size_.store(uint64_t(output_size.first) << 32 | output_size.second,
                                 std::memory_order_relaxed);
  draw.constants.rect_size[0] = float(output_size.first) * x_to_ndc;
  draw.constants.rect_size[1] = -float(output_size.second) * y_to_ndc;

  BilinearConstants bilinear_constants;
  bilinear_constants.Initialize(guest_output_flow, effect_index);
  draw.constants.output_offset[0] = bilinear_constants.output_offset[0];
  draw.constants.output_offset[1] = bilinear_constants.output_offset[1];
  draw.constants.output_size_inv[0] = bilinear_constants.output_size_inv[0];
  draw.constants.output_size_inv[1] = bilinear_constants.output_size_inv[1];
  draw.fragment_constants.output_offset[0] = bilinear_constants.output_offset[0];
  draw.fragment_constants.output_offset[1] = bilinear_constants.output_offset[1];
  draw.fragment_constants.output_size_inv[0] = bilinear_constants.output_size_inv[0];
  draw.fragment_constants.output_size_inv[1] = bilinear_constants.output_size_inv[1];
  return true;
}

MetalHdrOutput::Draw MetalPresenter::GetHdrDraw(const GuestOutputDraw& draw) {
  return {{draw.constants.rect_offset[0], draw.constants.rect_offset[1]},
          {draw.constants.rect_size[0], draw.constants.rect_size[1]},
          {draw.fragment_constants.output_offset[0], draw.fragment_constants.output_offset[1]},
          {draw.fragment_constants.output_size_inv[0], draw.fragment_constants.output_size_inv[1]}};
}

void MetalPresenter::SetGuestOutputHdr(MetalGuestOutputRefreshContext& context,
                                       MTL::Texture* gain) {
  if (hdr_) {
    hdr_->TakeGain(context.mailbox_index(), (__bridge MTL::CommandQueue*)command_queue_, gain);
  }
}

void MetalPresenter::EncodeGuestOutputDraw(id render_encoder_id, const GuestOutputDraw& draw,
                                           id picture, uint32_t drawable_width,
                                           uint32_t drawable_height, uint32_t drawable_format,
                                           id hdr_gain) const {
  id<MTLRenderCommandEncoder> render_encoder = render_encoder_id;
  const bool is_hdr = drawable_format == uint32_t(MTLPixelFormatRGBA16Float);
  if (!is_hdr && drawable_format != guest_output_pipeline_format_) {
    // Taken just as the layer changed: the next is right.
    return;
  }
  MTLViewport viewport;
  viewport.originX = 0.0;
  viewport.originY = 0.0;
  viewport.width = double(drawable_width);
  viewport.height = double(drawable_height);
  viewport.znear = 0.0;
  viewport.zfar = 1.0;
  [render_encoder setViewport:viewport];

  MTLScissorRect scissor;
  scissor.x = 0;
  scissor.y = 0;
  scissor.width = drawable_width;
  scissor.height = drawable_height;
  [render_encoder setScissorRect:scissor];

  if (is_hdr) {
    if (hdr_) {
      hdr_->EncodeDraw(render_encoder, GetHdrDraw(draw), picture, hdr_gain);
    }
    return;
  }

  [render_encoder setRenderPipelineState:draw.dither ? guest_output_pipeline_bilinear_dither_
                                                     : guest_output_pipeline_bilinear_];
  [render_encoder setVertexBytes:&draw.constants length:sizeof(draw.constants) atIndex:0];
  [render_encoder setFragmentBytes:&draw.fragment_constants
                            length:sizeof(draw.fragment_constants)
                           atIndex:0];
  [render_encoder setFragmentTexture:picture atIndex:0];
  if (guest_output_sampler_) {
    [render_encoder setFragmentSamplerState:guest_output_sampler_ atIndex:0];
  }
  [render_encoder drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
}

// How many pictures a second the screen showing a layer can show, looked up on
// the main thread about once a second. 0 until the first time.
static double GetLayerRefreshRate(CAMetalLayer* layer) {
  static std::atomic<double> rate{0.0};
  static double next_look = 0.0;
  const double now = CACurrentMediaTime();
  if (now < next_look) {
    return rate.load(std::memory_order_relaxed);
  }
  next_look = now + 1.0;
  [layer retain];
  dispatch_async(dispatch_get_main_queue(), ^{
    double found = 0.0;
    for (CALayer* around = layer; around && !found; around = around.superlayer) {
      id view = around.delegate;
#if TARGET_OS_IPHONE
      if ([view isKindOfClass:[UIView class]]) {
        found = ((UIView*)view).window.windowScene.screen.maximumFramesPerSecond;
      }
#else
      if ([view isKindOfClass:[NSView class]]) {
        found = ((NSView*)view).window.screen.maximumFramesPerSecond;
      }
#endif
    }
#if TARGET_OS_IPHONE
    if (NSProcessInfo.processInfo.lowPowerModeEnabled) {
      found = std::min(found, 60.0);
    }
#endif
    if (found && found != rate.load(std::memory_order_relaxed)) {
      XELOGI("Metal presenter: on a {:.0f} Hz screen", found);
      rate.store(found, std::memory_order_relaxed);
    }
    [layer release];
  });
  return rate.load(std::memory_order_relaxed);
}

double MetalPresenter::GetScreenHighestRefreshRate() {
  return metal_layer_ ? GetLayerRefreshRate(metal_layer_) : 0.0;
}

void MetalPresenter::EncodeFrameRateOverlay(
    id render_encoder_id, const std::vector<GuestOutputPaintFlow::ClearRectangle>& overlay,
    size_t shadow_count, uint32_t drawable_width, uint32_t drawable_height) const {
  id<MTLRenderCommandEncoder> render_encoder = render_encoder_id;
  MTLViewport viewport = {0.0, 0.0, double(drawable_width), double(drawable_height), 0.0, 1.0};
  [render_encoder setViewport:viewport];
  MTLScissorRect scissor = {0, 0, drawable_width, drawable_height};
  [render_encoder setScissorRect:scissor];
  [render_encoder setRenderPipelineState:frame_rate_overlay_pipeline_];
  const float drawable_size[] = {float(drawable_width), float(drawable_height)};
  [render_encoder setVertexBytes:drawable_size length:sizeof(drawable_size) atIndex:1];
  // setVertexBytes is for data under 4 KB.
  constexpr size_t kRectanglesPerDraw = 128;
  size_t i = 0;
  while (i < overlay.size()) {
    const float shade = i < shadow_count ? 0.0f : 1.0f;
    const float color[] = {shade, shade, shade, 1.0f};
    const size_t end =
        std::min(i < shadow_count ? shadow_count : overlay.size(), i + kRectanglesPerDraw);
    [render_encoder setVertexBytes:overlay.data() + i
                            length:(end - i) * sizeof(GuestOutputPaintFlow::ClearRectangle)
                           atIndex:0];
    [render_encoder setFragmentBytes:color length:sizeof(color) atIndex:0];
    [render_encoder drawPrimitives:MTLPrimitiveTypeTriangle
                       vertexStart:0
                       vertexCount:(end - i) * 6];
    i = end;
  }
}

bool MetalPresenter::IsMetalFXOn() {
  return cvars::metal_presenter_use_metalfx || TitleWantsMetalFX();
}

bool MetalPresenter::SupportsMetalFX() const {
#if XE_METALFX_AVAILABLE
  if (@available(macOS 13.0, iOS 16.0, *)) {
    return [MTLFXSpatialScalerDescriptor supportsDevice:(__bridge id<MTLDevice>)device_];
  }
#endif
  return false;
}

bool MetalPresenter::WantsEnlarged() const {
  return TitleWantsMetalFX() && MetalSceneUpscaler::IsSupported(device_);
}

void MetalPresenter::GetUpscaleSize(uint32_t& width, uint32_t& height) const {
  const uint64_t size =
      WantsEnlarged() ? guest_output_drawn_size_.load(std::memory_order_relaxed) : 0;
  width = uint32_t(size >> 32);
  height = uint32_t(size);
}

Presenter::PaintResult MetalPresenter::PaintAndPresentImpl(bool execute_ui_drawers) {
  if (!metal_layer_) {
    XELOGW("Metal PaintAndPresentImpl called without connected surface");
    return PaintResult::kNotPresented;
  }

  if (!command_queue_) {
    XELOGW("Metal PaintAndPresentImpl called without command queue");
    return PaintResult::kNotPresented;
  }

#if !XE_PLATFORM_IOS
  // The game's patch is known only after the window is.
  surface_scale_ =
      cvars::metal_presenter_use_backing_scale || IsMetalFXOn() ? surface_backing_scale_ : 1.0f;
#endif
  if (surface_width_in_points_ && surface_height_in_points_) {
    CGFloat drawable_width = CGFloat(surface_width_in_points_) * surface_scale_;
    CGFloat drawable_height = CGFloat(surface_height_in_points_) * surface_scale_;
    if (drawable_width < 1.0) {
      drawable_width = 1.0;
    }
    if (drawable_height < 1.0) {
      drawable_height = 1.0;
    }
    CGSize drawable_size = CGSizeMake(drawable_width, drawable_height);
    if (!CGSizeEqualToSize(metal_layer_.drawableSize, drawable_size)) {
      metal_layer_.drawableSize = drawable_size;
    }
    if (metal_layer_.contentsScale != surface_scale_) {
      metal_layer_.contentsScale = surface_scale_;
    }
  }

  // The 2D of the app's own UI is drawn for a normal screen.
  if (hdr_) {
    hdr_->Update(metal_layer_, hdr_wanted_.load(std::memory_order_relaxed) && !execute_ui_drawers);
  }

  const uint64_t drawable_wait_start = mach_absolute_time();
  id<CAMetalDrawable> drawable = [metal_layer_ nextDrawable];
  drawable_wait_ticks.fetch_add(mach_absolute_time() - drawable_wait_start,
                                std::memory_order_relaxed);
  if (!drawable) {
    XELOGW("Metal PaintAndPresentImpl failed to get drawable");
    return PaintResult::kNotPresented;
  }
  id<MTLTexture> drawable_texture = drawable.texture;
  if (!drawable_texture) {
    XELOGW("Metal PaintAndPresentImpl failed to get drawable texture");
    return PaintResult::kNotPresented;
  }

  id<MTLCommandBuffer> command_buffer = [command_queue_ commandBuffer];
  if (cvars::metal_presenter_debug_markers && command_buffer) {
    command_buffer.label = @"XeniaPresenter";
  }

  // Draw the guest output to the drawable (bilinear/dither only for now).
  uint32_t guest_output_mailbox_index = UINT32_MAX;
  GuestOutputProperties guest_output_properties;
  GuestOutputPaintConfig guest_output_paint_config;
  id<MTLTexture> guest_output_texture = nil;
  std::shared_ptr<void> hdr_gain;
  {
    std::unique_lock<std::mutex> guest_output_consumer_lock(ConsumeGuestOutput(
        guest_output_mailbox_index, &guest_output_properties, &guest_output_paint_config));
    if (guest_output_mailbox_index != UINT32_MAX) {
      uint64_t await_submission = guest_output_submissions_[guest_output_mailbox_index];
      // The presenter uses one serialized Metal queue. Once a wait for
      // submission N has been encoded in this queue, later presenter command
      // buffers don't need to re-check/re-encode waits for <= N.
      if (await_submission > guest_output_waited_submission_ && shared_event_) {
        id<MTLSharedEvent> shared_event = (id<MTLSharedEvent>)shared_event_;
        uint64_t completed_submission = [shared_event signaledValue];
        if (await_submission > completed_submission) {
          [command_buffer encodeWaitForEvent:shared_event value:await_submission];
        }
        guest_output_waited_submission_ = await_submission;
      }
      guest_output_texture = guest_output_textures_[guest_output_mailbox_index];
      if (hdr_ && hdr_->is_on()) {
        hdr_gain = hdr_->GetGain(guest_output_mailbox_index);
      }
    }
  }

  uint32_t drawable_width = static_cast<uint32_t>(drawable_texture.width);
  uint32_t drawable_height = static_cast<uint32_t>(drawable_texture.height);

  GuestOutputDraw draw;
  bool draw_guest_output = false;
  id<MTLTexture> paint_texture = nil;

  if (guest_output_texture) {
    if (LayOutGuestOutput(guest_output_properties, guest_output_paint_config, drawable_width,
                          drawable_height, uint32_t(drawable_texture.pixelFormat), draw)) {
      if (!enlarger_) {
        enlarger_ = std::make_unique<Enlarger>();
      }
      paint_texture = enlarger_->Encode(
          command_buffer, guest_output_texture, guest_output_properties.frontbuffer_width,
          guest_output_properties.frontbuffer_height, draw.output_width, draw.output_height);
      draw_guest_output = true;
    }
  }

  MTLRenderPassDescriptor* render_pass_desc = [MTLRenderPassDescriptor renderPassDescriptor];
  render_pass_desc.colorAttachments[0].texture = drawable_texture;
  render_pass_desc.colorAttachments[0].loadAction = MTLLoadActionClear;
  render_pass_desc.colorAttachments[0].storeAction = MTLStoreActionStore;
  render_pass_desc.colorAttachments[0].clearColor =
      MTLClearColorMake(0.0, 0.0, 0.0, 1.0);  // Black background

  id<MTLRenderCommandEncoder> render_encoder =
      [command_buffer renderCommandEncoderWithDescriptor:render_pass_desc];
  if (!render_encoder) {
    XELOGW("Metal PaintAndPresentImpl failed to create render encoder");
    return PaintResult::kNotPresented;
  }
  if (cvars::metal_presenter_debug_markers) {
    render_encoder.label = @"XeniaPresenterRender";
  }

  if (draw_guest_output && paint_texture) {
    if (cvars::metal_presenter_debug_markers) {
      [render_encoder pushDebugGroup:@"GuestOutput"];
    }
    EncodeGuestOutputDraw(render_encoder, draw, paint_texture, drawable_width, drawable_height,
                          uint32_t(drawable_texture.pixelFormat), (id)hdr_gain.get());
    if (cvars::metal_presenter_debug_markers) {
      [render_encoder popDebugGroup];
    }
  }

  // The touch controls' glass, made from the picture under it.
  if (draw_guest_output && paint_texture) {
    EncodeTouchGlass(render_encoder, draw, paint_texture, drawable_width, drawable_height,
                     uint32_t(drawable_texture.pixelFormat));
  }

  // The frame rate overlay goes over the guest output, under the UI.
  if (draw_guest_output && paint_texture) {
    size_t shadow_count;
    const std::vector<GuestOutputPaintFlow::ClearRectangle>& overlay =
        LayOutFrameRateOverlay(drawable_width, drawable_height, shadow_count);
    if (!overlay.empty() &&
        EnsureFrameRateOverlayPipeline(uint32_t(drawable_texture.pixelFormat))) {
      EncodeFrameRateOverlay(render_encoder, overlay, shadow_count, drawable_width,
                             drawable_height);
    }
  }

  // Execute UI drawers if requested
  if (execute_ui_drawers) {
    if (cvars::metal_presenter_debug_markers) {
      [render_encoder pushDebugGroup:@"UI"];
    }

    MetalUIDrawContext metal_ui_draw_context(*this, static_cast<uint32_t>(drawable_texture.width),
                                             static_cast<uint32_t>(drawable_texture.height),
                                             command_buffer, render_encoder);
    ExecuteUIDrawersFromUIThread(metal_ui_draw_context);

    if (cvars::metal_presenter_debug_markers) {
      [render_encoder popDebugGroup];
    }
  }

  [render_encoder endEncoding];

  if (hdr_gain && draw_guest_output && paint_texture) {
    // Kept until the GPU is done with it.
    [command_buffer addCompletedHandler:^(id<MTLCommandBuffer>) {
      (void)hdr_gain;
    }];
  }

  const double minimum_frame_duration = GetMinimumFrameDuration();
#if TARGET_OS_SIMULATOR
  // The Simulator SDK has no presentDrawable:afterMinimumDuration:.
  (void)minimum_frame_duration;
  [command_buffer presentDrawable:drawable];
#else
  if (minimum_frame_duration > 0.0) {
    [command_buffer presentDrawable:drawable afterMinimumDuration:minimum_frame_duration];
  } else {
    [command_buffer presentDrawable:drawable];
  }
#endif
  [command_buffer commit];

  return PaintResult::kPresented;
}

#if !XE_PLATFORM_IOS
Presenter::SurfacePaintConnectResult
MetalPresenter::ConnectOrReconnectPaintingToSurfaceFromUIThread(Surface& new_surface,
                                                                uint32_t new_surface_width,
                                                                uint32_t new_surface_height,
                                                                bool was_paintable,
                                                                bool& is_vsync_implicit_out) {
  Surface::TypeIndex surface_type = new_surface.GetType();
  if (!(GetSupportedSurfaceTypes() & (Surface::TypeFlags(1) << surface_type))) {
    XELOGE("Metal surface type not supported: {}", static_cast<int>(surface_type));
    return SurfacePaintConnectResult::kFailure;
  }

  // Obtain a CAMetalLayer from the platform surface.
  CAMetalLayer* metal_layer = nullptr;
  CGFloat surface_scale = 1.0;

  if (surface_type != Surface::kTypeIndex_MacNSView) {
    XELOGE("Metal presenter requires MacNSView surface, got: {}", static_cast<int>(surface_type));
    return SurfacePaintConnectResult::kFailure;
  }
  MacNSViewSurface& mac_ns_view_surface = static_cast<MacNSViewSurface&>(new_surface);
  metal_layer = mac_ns_view_surface.GetOrCreateMetalLayer();
  NSView* view = mac_ns_view_surface.view();
  if (hdr_) {
    hdr_->SetView(view);
    hdr_->Reset(metal_layer);
  }
  if (view) {
    NSRect bounds = [view bounds];
    if (bounds.size.width > 0.0 && bounds.size.height > 0.0) {
      NSRect backing_bounds = [view convertRectToBacking:bounds];
      if (backing_bounds.size.width > 0.0) {
        surface_scale = backing_bounds.size.width / bounds.size.width;
      }
    } else if (view.window) {
      surface_scale = view.window.backingScaleFactor;
    }
  }

  if (!metal_layer) {
    XELOGE("Metal presenter failed to get CAMetalLayer from surface");
    return SurfacePaintConnectResult::kFailure;
  }

  metal_layer.device = (__bridge id<MTLDevice>)device_;
  metal_layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
  if (surface_scale <= 0.0) {
    surface_scale = 1.0;
  }
  surface_backing_scale_ = static_cast<float>(surface_scale);
  // MetalFX has the screen's own pixels to enlarge a game's picture to.
  if (!cvars::metal_presenter_use_backing_scale && !IsMetalFXOn()) {
    surface_scale = 1.0;
  }
  surface_scale_ = static_cast<float>(surface_scale);
  surface_width_in_points_ = new_surface_width;
  surface_height_in_points_ = new_surface_height;
  metal_layer.contentsScale = surface_scale;
  metal_layer.drawableSize =
      CGSizeMake(new_surface_width * surface_scale, new_surface_height * surface_scale);

  const bool tearing_allowed = cvars::metal_allow_tearing;
  metal_layer.displaySyncEnabled = tearing_allowed ? NO : YES;

  metal_layer_ = metal_layer;

  // When displaySyncEnabled is YES, CAMetalLayer blocks nextDrawable on the
  // compositor vsync; when NO, the framerate_limit throttle is authoritative.
  is_vsync_implicit_out = !tearing_allowed;

  XELOGI("Metal surface connected successfully: {}x{} (scale={}, drawable={}x{})",
         new_surface_width, new_surface_height, surface_scale,
         uint32_t(metal_layer.drawableSize.width), uint32_t(metal_layer.drawableSize.height));
  return SurfacePaintConnectResult::kSuccess;
}

#endif  // !XE_PLATFORM_IOS

void MetalPresenter::DisconnectPaintingFromSurfaceFromUIThreadImpl() {
  if (metal_layer_) {
    // The next title's presenter may take the same layer.
    if (hdr_) {
      hdr_->Reset(metal_layer_);
    }
    metal_layer_ = nullptr;
  }
  XELOGI("Metal surface disconnected successfully");
}

bool MetalPresenter::RefreshGuestOutputImpl(
    uint32_t mailbox_index, uint32_t frontbuffer_width, uint32_t frontbuffer_height,
    std::function<bool(GuestOutputRefreshContext& context)> refresher, bool& is_8bpc_out_ref) {
  // Validate mailbox index
  if (mailbox_index >= kGuestOutputMailboxSize) {
    XELOGE("Metal RefreshGuestOutputImpl: Invalid mailbox index {}", mailbox_index);
    is_8bpc_out_ref = false;
    return false;
  }

  id<MTLTexture> guest_output_texture = guest_output_textures_[mailbox_index];
  MTLPixelFormat guest_output_format =
      ::cvars::metal_presenter_force_10bpc ? MTLPixelFormatRGB10A2Unorm : MTLPixelFormatRGBA8Unorm;

  if (!guest_output_texture || guest_output_texture.width != frontbuffer_width ||
      guest_output_texture.height != frontbuffer_height ||
      guest_output_texture.pixelFormat != guest_output_format) {
    id<MTLTexture> previous_texture = guest_output_texture;
    MTLTextureDescriptor* descriptor =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:guest_output_format
                                                           width:frontbuffer_width
                                                          height:frontbuffer_height
                                                       mipmapped:NO];

    descriptor.usage = MTLTextureUsageShaderWrite | MTLTextureUsageShaderRead;
    descriptor.storageMode = MTLStorageModePrivate;

    guest_output_texture = [(__bridge id<MTLDevice>)device_ newTextureWithDescriptor:descriptor];
    if (!guest_output_texture) {
      XELOGE("Metal RefreshGuestOutputImpl: Failed to create guest output texture");
      is_8bpc_out_ref = false;
      return false;
    }

    if (previous_texture && previous_texture != guest_output_texture) {
      [previous_texture release];
    }

    guest_output_textures_[mailbox_index] = guest_output_texture;
  }

  MetalGuestOutputRefreshContext context(is_8bpc_out_ref, guest_output_texture, mailbox_index);
  bool success = refresher(context);

  if (!success) {
    XELOGW("Metal RefreshGuestOutputImpl: Refresher callback failed");
    return false;
  }

  guest_output_textures_[mailbox_index] = guest_output_texture;
  last_guest_output_mailbox_index_.store(mailbox_index, std::memory_order_relaxed);
  guest_output_submissions_[mailbox_index] = context.submission_id();
  return true;
}

bool MetalPresenter::UpdateGammaRamp(const void* table_data, size_t table_bytes,
                                     const void* pwl_data, size_t pwl_bytes) {
  constexpr uint32_t kTableWidth = 256;
  constexpr uint32_t kPwlWidth = 384;
  if (!table_data || !pwl_data || table_bytes != kTableWidth * sizeof(uint32_t) ||
      pwl_bytes != kPwlWidth * sizeof(uint32_t)) {
    XELOGW("MetalPresenter::UpdateGammaRamp: invalid gamma ramp data");
    return false;
  }
  id<MTLDevice> mtl_device = (__bridge id<MTLDevice>)device_;
  if (!mtl_device) {
    return false;
  }

  // Each update publishes immutable storage. Previously submitted copies may
  // still be reading the old generation; retaining its object is not a snapshot.
  @autoreleasepool {
    const size_t total_bytes = table_bytes + pwl_bytes;
    id<MTLBuffer> buffer = [mtl_device newBufferWithLength:total_bytes
                                                   options:MTLResourceStorageModeShared];
    if (!buffer || ![buffer contents]) {
      [buffer release];
      return false;
    }
    std::memcpy([buffer contents], table_data, table_bytes);
    std::memcpy(static_cast<uint8_t*>([buffer contents]) + table_bytes, pwl_data, pwl_bytes);
    MTLTextureDescriptor* table_desc =
        [MTLTextureDescriptor textureBufferDescriptorWithPixelFormat:MTLPixelFormatRGB10A2Unorm
                                                               width:kTableWidth
                                                     resourceOptions:MTLResourceStorageModeShared
                                                               usage:MTLTextureUsageShaderRead];
    id<MTLTexture> table_texture = [buffer newTextureWithDescriptor:table_desc
                                                             offset:0
                                                        bytesPerRow:table_bytes];
    MTLTextureDescriptor* pwl_desc =
        [MTLTextureDescriptor textureBufferDescriptorWithPixelFormat:MTLPixelFormatRG16Uint
                                                               width:kPwlWidth
                                                     resourceOptions:MTLResourceStorageModeShared
                                                               usage:MTLTextureUsageShaderRead];
    id<MTLTexture> pwl_texture = [buffer newTextureWithDescriptor:pwl_desc
                                                           offset:table_bytes
                                                      bytesPerRow:pwl_bytes];
    if (!table_texture || !pwl_texture) {
      [table_texture release];
      [pwl_texture release];
      [buffer release];
      return false;
    }

    // Preserve the previous valid generation on any construction failure.
    // Ordinary Metal command buffers retain resources used by earlier copies.
    [gamma_ramp_table_texture_ release];
    [gamma_ramp_pwl_texture_ release];
    [gamma_ramp_buffer_ release];
    gamma_ramp_buffer_ = buffer;
    gamma_ramp_table_texture_ = table_texture;
    gamma_ramp_pwl_texture_ = pwl_texture;
    return true;
  }
}

bool MetalPresenter::EnsureCopyTextureConvertPipelines() {
  if (copy_texture_convert_pipeline_2d_ && copy_texture_convert_pipeline_2d_array_) {
    return true;
  }

  id<MTLDevice> mtl_device = (__bridge id<MTLDevice>)device_;
  if (!mtl_device) {
    XELOGE("MetalPresenter::EnsureCopyTextureConvertPipelines: No Metal device");
    return false;
  }

  static const char kCopyTextureConvertShaderSource[] = R"METAL(
#include <metal_stdlib>
using namespace metal;

struct CopyConstants {
  uint width;
  uint height;
  uint slice;
  uint flags;
};

constant uint kCopyFlagSwapRB = 1u;
constant uint kCopyFlagDecodeSRGB = 2u;
constant uint kCopyFlagEncodeSRGB = 4u;

float3 SrgbToLinear(float3 c) {
  float3 lo = c / 12.92;
  float3 hi = pow((c + 0.055) / 1.055, float3(2.4));
  return select(hi, lo, c <= 0.04045);
}

float3 LinearToSrgb(float3 c) {
  c = clamp(c, 0.0, 1.0);
  float3 lo = c * 12.92;
  float3 hi = 1.055 * pow(c, float3(1.0 / 2.4)) - 0.055;
  return select(hi, lo, c <= 0.0031308);
}

kernel void xe_copy_texture_convert_2d(
    texture2d<float, access::read> src [[texture(0)]],
    texture2d<half, access::write> dst [[texture(1)]],
    constant CopyConstants& c [[buffer(0)]],
    uint2 gid [[thread_position_in_grid]]) {
  if (gid.x >= c.width || gid.y >= c.height) {
    return;
  }
  float4 v = src.read(gid);
  if (c.flags & kCopyFlagSwapRB) {
    v = v.bgra;
  }
  if (c.flags & kCopyFlagDecodeSRGB) {
    v.rgb = SrgbToLinear(v.rgb);
  }
  if (c.flags & kCopyFlagEncodeSRGB) {
    v.rgb = LinearToSrgb(v.rgb);
  }
  dst.write(half4(v), gid);
}

kernel void xe_copy_texture_convert_2d_array(
    texture2d_array<float, access::read> src [[texture(0)]],
    texture2d<half, access::write> dst [[texture(1)]],
    constant CopyConstants& c [[buffer(0)]],
    uint2 gid [[thread_position_in_grid]]) {
  if (gid.x >= c.width || gid.y >= c.height) {
    return;
  }
  float4 v = src.read(gid, c.slice);
  if (c.flags & kCopyFlagSwapRB) {
    v = v.bgra;
  }
  if (c.flags & kCopyFlagDecodeSRGB) {
    v.rgb = SrgbToLinear(v.rgb);
  }
  if (c.flags & kCopyFlagEncodeSRGB) {
    v.rgb = LinearToSrgb(v.rgb);
  }
  dst.write(half4(v), gid);
}
)METAL";

  NSString* source = [NSString stringWithUTF8String:kCopyTextureConvertShaderSource];
  NSError* error = nil;
  id<MTLLibrary> library = [mtl_device newLibraryWithSource:source options:nil error:&error];
  if (!library) {
    XELOGE("MetalPresenter::EnsureCopyTextureConvertPipelines: Failed to compile "
           "library: {}",
           error ? error.localizedDescription.UTF8String : "unknown error");
    return false;
  }

  id<MTLFunction> function_2d = [library newFunctionWithName:@"xe_copy_texture_convert_2d"];
  if (!function_2d) {
    XELOGE("MetalPresenter::EnsureCopyTextureConvertPipelines: Missing "
           "xe_copy_texture_convert_2d function");
    [library release];
    return false;
  }
  id<MTLFunction> function_2d_array =
      [library newFunctionWithName:@"xe_copy_texture_convert_2d_array"];
  if (!function_2d_array) {
    XELOGE("MetalPresenter::EnsureCopyTextureConvertPipelines: Missing "
           "xe_copy_texture_convert_2d_array function");
    [function_2d release];
    [library release];
    return false;
  }

  id<MTLComputePipelineState> pipeline_2d =
      [mtl_device newComputePipelineStateWithFunction:function_2d error:&error];
  if (!pipeline_2d) {
    XELOGE("MetalPresenter::EnsureCopyTextureConvertPipelines: Failed to create "
           "compute pipeline: {}",
           error ? error.localizedDescription.UTF8String : "unknown error");
    [function_2d_array release];
    [function_2d release];
    [library release];
    return false;
  }
  id<MTLComputePipelineState> pipeline_2d_array =
      [mtl_device newComputePipelineStateWithFunction:function_2d_array error:&error];
  if (!pipeline_2d_array) {
    XELOGE("MetalPresenter::EnsureCopyTextureConvertPipelines: Failed to create "
           "compute pipeline (2d array): {}",
           error ? error.localizedDescription.UTF8String : "unknown error");
    [pipeline_2d release];
    [function_2d_array release];
    [function_2d release];
    [library release];
    return false;
  }

  [function_2d_array release];
  [function_2d release];
  [library release];

  copy_texture_convert_pipeline_2d_ = pipeline_2d;
  copy_texture_convert_pipeline_2d_array_ = pipeline_2d_array;
  return true;
}

namespace {

id<MTLComputePipelineState> CreateComputePipeline(id<MTLDevice> mtl_device, const uint8_t* data,
                                                  size_t size, const char* label) {
  if (!data || !size) {
    XELOGE("Metal presenter: {} data missing", label);
    return nil;
  }
  dispatch_data_t dispatch_data =
      dispatch_data_create(data, size, dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0),
                           DISPATCH_DATA_DESTRUCTOR_DEFAULT);
  NSError* error = nil;
  id<MTLLibrary> library = [mtl_device newLibraryWithData:dispatch_data error:&error];
  dispatch_release(dispatch_data);
  if (!library) {
    XELOGE("Metal presenter: failed to create {} "
           "library: {}",
           label, error ? error.localizedDescription.UTF8String : "unknown");
    return nil;
  }
  // Slang's MSL emitter renames `main` to `main_0`; xcrun metal preserves
  // the source function name (`entry_xe` for our xesl-derived sources).
  // Try both so this site works regardless of which path produced the
  // metallib.
  id<MTLFunction> function = [library newFunctionWithName:@"entry_xe"];
  if (!function) {
    function = [library newFunctionWithName:@"main_0"];
  }
  if (!function) {
    XELOGE("Metal presenter: missing entry_xe / "
           "main_0 for {}",
           label);
    [library release];
    return nil;
  }
  id<MTLComputePipelineState> pipeline = [mtl_device newComputePipelineStateWithFunction:function
                                                                                   error:&error];
  if (!pipeline) {
    XELOGE("Metal presenter: failed to create {} "
           "pipeline: {}",
           label, error ? error.localizedDescription.UTF8String : "unknown");
  }
  [function release];
  [library release];
  return pipeline;
}

}  // namespace

bool MetalPresenter::EnsureApplyGammaPipelines() {
  if (apply_gamma_table_pipeline_ && apply_gamma_pwl_pipeline_) {
    return true;
  }

  id<MTLDevice> mtl_device = (__bridge id<MTLDevice>)device_;
  if (!mtl_device) {
    XELOGE("MetalPresenter::EnsureApplyGammaPipelines: No Metal device");
    return false;
  }

  if (!apply_gamma_table_pipeline_) {
    apply_gamma_table_pipeline_ =
        CreateComputePipeline(mtl_device, apply_gamma_table_cs_metallib,
                              sizeof(apply_gamma_table_cs_metallib), "apply_gamma_table_cs");
  }
  if (!apply_gamma_pwl_pipeline_) {
    apply_gamma_pwl_pipeline_ =
        CreateComputePipeline(mtl_device, apply_gamma_pwl_cs_metallib,
                              sizeof(apply_gamma_pwl_cs_metallib), "apply_gamma_pwl_cs");
  }
  return apply_gamma_table_pipeline_ && apply_gamma_pwl_pipeline_;
}

bool MetalPresenter::EnsureFxaa(uint32_t width, uint32_t height) {
  id<MTLDevice> mtl_device = (__bridge id<MTLDevice>)device_;
  if (!fxaa_sampler_) {
    apply_gamma_table_fxaa_luma_pipeline_ = CreateComputePipeline(
        mtl_device, apply_gamma_table_fxaa_luma_cs_metallib,
        sizeof(apply_gamma_table_fxaa_luma_cs_metallib), "apply_gamma_table_fxaa_luma_cs");
    apply_gamma_pwl_fxaa_luma_pipeline_ = CreateComputePipeline(
        mtl_device, apply_gamma_pwl_fxaa_luma_cs_metallib,
        sizeof(apply_gamma_pwl_fxaa_luma_cs_metallib), "apply_gamma_pwl_fxaa_luma_cs");
    fxaa_pipeline_ =
        CreateComputePipeline(mtl_device, fxaa_cs_metallib, sizeof(fxaa_cs_metallib), "fxaa_cs");
    fxaa_extreme_pipeline_ = CreateComputePipeline(
        mtl_device, fxaa_extreme_cs_metallib, sizeof(fxaa_extreme_cs_metallib), "fxaa_extreme_cs");
    // Clamped to the edge by default.
    MTLSamplerDescriptor* descriptor = [[MTLSamplerDescriptor new] autorelease];
    descriptor.minFilter = MTLSamplerMinMagFilterLinear;
    descriptor.magFilter = MTLSamplerMinMagFilterLinear;
    fxaa_sampler_ = [mtl_device newSamplerStateWithDescriptor:descriptor];
  }
  if (!apply_gamma_table_fxaa_luma_pipeline_ || !apply_gamma_pwl_fxaa_luma_pipeline_ ||
      !fxaa_pipeline_ || !fxaa_extreme_pipeline_ || !fxaa_sampler_) {
    return false;
  }
  id<MTLTexture> source = (id<MTLTexture>)fxaa_source_texture_;
  if (!source || source.width != width || source.height != height) {
    [fxaa_source_texture_ release];
    MTLTextureDescriptor* descriptor =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
                                                           width:width
                                                          height:height
                                                       mipmapped:NO];
    descriptor.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
    descriptor.storageMode = MTLStorageModePrivate;
    fxaa_source_texture_ = [mtl_device newTextureWithDescriptor:descriptor];
    if (!fxaa_source_texture_) {
      XELOGE("Metal presenter: failed to create the {}x{} FXAA input texture", width, height);
    }
  }
  return fxaa_source_texture_ != nullptr;
}

namespace {

id<MTLFunction> CreateGuestOutputFunction(id<MTLDevice> device, const uint8_t* data, size_t size,
                                          const char* label) {
  if (!device || !data || !size) {
    return nil;
  }
  dispatch_data_t dispatch_data =
      dispatch_data_create(data, size, dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0),
                           DISPATCH_DATA_DESTRUCTOR_DEFAULT);
  NSError* error = nil;
  id<MTLLibrary> library = [device newLibraryWithData:dispatch_data error:&error];
  dispatch_release(dispatch_data);
  if (!library) {
    XELOGE("Metal presenter: failed to create guest output library {}: {}", label,
           error ? error.localizedDescription.UTF8String : "unknown");
    return nil;
  }
  id<MTLFunction> function = [library newFunctionWithName:@"entry_xe"];
  if (!function) {
    XELOGE("Metal presenter: missing guest output entrypoint for {}", label);
  }
  [library release];
  return function;
}

id<MTLRenderPipelineState> CreateGuestOutputPipeline(id<MTLDevice> device,
                                                     id<MTLFunction> vertex_function,
                                                     id<MTLFunction> fragment_function,
                                                     MTLPixelFormat pixel_format,
                                                     const char* label, bool blend = false) {
  if (!device || !vertex_function || !fragment_function) {
    return nil;
  }
  MTLRenderPipelineDescriptor* desc = [[MTLRenderPipelineDescriptor alloc] init];
  desc.vertexFunction = vertex_function;
  desc.fragmentFunction = fragment_function;
  MTLRenderPipelineColorAttachmentDescriptor* color = desc.colorAttachments[0];
  color.pixelFormat = pixel_format;
  if (blend) {
    color.blendingEnabled = YES;
    color.sourceRGBBlendFactor = MTLBlendFactorSourceAlpha;
    color.destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
    color.sourceAlphaBlendFactor = MTLBlendFactorOne;
    color.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
  }

  NSError* error = nil;
  id<MTLRenderPipelineState> pipeline = [device newRenderPipelineStateWithDescriptor:desc
                                                                               error:&error];
  if (!pipeline) {
    XELOGE("Metal presenter: failed to create {} pipeline: {}", label,
           error ? error.localizedDescription.UTF8String : "unknown");
  }
  [desc release];
  return pipeline;
}

// From MSL source with the functions <name>_vs and <name>_ps.
id<MTLRenderPipelineState> CreateSourcePipeline(void* device_ptr, const char* source,
                                                const char* name, uint32_t pixel_format,
                                                bool blend) {
  id<MTLDevice> device = (__bridge id<MTLDevice>)device_ptr;
  if (!device) {
    return nil;
  }
  NSError* error = nil;
  id<MTLLibrary> library = [device newLibraryWithSource:@(source) options:nil error:&error];
  if (!library) {
    XELOGE("Metal presenter: failed to compile {}: {}", name,
           error ? error.localizedDescription.UTF8String : "unknown");
    return nil;
  }
  id<MTLFunction> vs = [library newFunctionWithName:[NSString stringWithFormat:@"%s_vs", name]];
  id<MTLFunction> ps = [library newFunctionWithName:[NSString stringWithFormat:@"%s_ps", name]];
  [library release];
  id<MTLRenderPipelineState> pipeline =
      CreateGuestOutputPipeline(device, vs, ps, MTLPixelFormat(pixel_format), name, blend);
  [vs release];
  [ps release];
  return pipeline;
}

}  // namespace

bool MetalPresenter::EnsureFrameRateOverlayPipeline(uint32_t pixel_format) {
  // A failed pipeline is only retried for another format.
  if (frame_rate_overlay_pipeline_format_ == pixel_format) {
    return frame_rate_overlay_pipeline_ != nullptr;
  }
  if (frame_rate_overlay_pipeline_) {
    [frame_rate_overlay_pipeline_ release];
    frame_rate_overlay_pipeline_ = nullptr;
  }
  frame_rate_overlay_pipeline_format_ = pixel_format;

  id<MTLDevice> mtl_device = (__bridge id<MTLDevice>)device_;
  if (!mtl_device) {
    return false;
  }

  // Fills rectangles given in drawable pixels with one color.
  static const char kFrameRateOverlayShaderSource[] = R"METAL(
#include <metal_stdlib>
using namespace metal;

struct VertexOut {
  float4 position [[position]];
};

vertex VertexOut xe_frame_rate_overlay_vs(
    uint vertex_id [[vertex_id]],
    constant uint4* rectangles [[buffer(0)]],
    constant float2& drawable_size [[buffer(1)]]) {
  uint4 rectangle = rectangles[vertex_id / 6];
  uint corner = vertex_id % 6;
  float2 offset = float2(corner == 1 || corner >= 4 ? 1.0 : 0.0,
                         corner == 2 || corner == 3 || corner == 5 ? 1.0 : 0.0);
  float2 pixel = float2(rectangle.xy) + offset * float2(rectangle.zw);
  VertexOut out;
  out.position = float4(pixel / drawable_size * float2(2.0, -2.0) +
                            float2(-1.0, 1.0),
                        0.0, 1.0);
  return out;
}

fragment float4 xe_frame_rate_overlay_ps(constant float4& color [[buffer(0)]]) {
  return color;
}
)METAL";

  NSString* source = [[NSString alloc] initWithUTF8String:kFrameRateOverlayShaderSource];
  NSError* error = nil;
  id<MTLLibrary> library = [mtl_device newLibraryWithSource:source options:nil error:&error];
  [source release];
  if (!library) {
    XELOGE("Metal presenter: failed to compile the frame rate overlay: {}",
           error ? error.localizedDescription.UTF8String : "unknown");
    return false;
  }
  id<MTLFunction> vs = [library newFunctionWithName:@"xe_frame_rate_overlay_vs"];
  id<MTLFunction> ps = [library newFunctionWithName:@"xe_frame_rate_overlay_ps"];
  [library release];
  frame_rate_overlay_pipeline_ = CreateGuestOutputPipeline(
      mtl_device, vs, ps, MTLPixelFormat(pixel_format), "frame rate overlay");
  if (vs) {
    [vs release];
  }
  if (ps) {
    [ps release];
  }
  return frame_rate_overlay_pipeline_ != nullptr;
}

bool MetalPresenter::EnsureTouchGlassPipeline(uint32_t pixel_format) {
  // A failed pipeline is only retried for another format.
  if (touch_glass_pipeline_format_ == pixel_format) {
    return touch_glass_pipeline_ != nullptr;
  }
  if (touch_glass_pipeline_) {
    [touch_glass_pipeline_ release];
    touch_glass_pipeline_ = nullptr;
  }
  touch_glass_pipeline_format_ = pixel_format;

  // One rounded piece of clear glass per instance, in drawable pixels: the picture under it, bent
  // in towards the middle near the edge as a lens does, a little softened and shaded, with a thin
  // rim of light that is brightest at the top.
  static const char kTouchGlassShaderSource[] = R"METAL(
#include <metal_stdlib>
using namespace metal;

struct Piece {
  float4 rect;    // x, y, width, height
  float4 params;  // corner radius, alpha, shade
};
struct Frame {
  float4 picture;  // where the picture is: x, y, width, height
  float2 drawable;
};
struct VertexOut {
  float4 position [[position]];
  float2 pixel;
  float4 rect [[flat]];
  float4 params [[flat]];
};

vertex VertexOut xe_touch_glass_vs(uint vertex_id [[vertex_id]], uint instance [[instance_id]],
                                   constant Piece* pieces [[buffer(0)]],
                                   constant Frame& frame [[buffer(1)]]) {
  Piece piece = pieces[instance];
  uint corner = vertex_id % 6;
  float2 offset = float2(corner == 1 || corner >= 4 ? 1.0 : 0.0,
                         corner == 2 || corner == 3 || corner == 5 ? 1.0 : 0.0);
  float2 pixel = piece.rect.xy - 1.0 + offset * (piece.rect.zw + 2.0);
  VertexOut out;
  out.position = float4(pixel / frame.drawable * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
  out.pixel = pixel;
  out.rect = piece.rect;
  out.params = piece.params;
  return out;
}

float3 xe_touch_glass_picture(texture2d<float> picture, sampler s, constant Frame& frame,
                              float2 pixel) {
  float2 uv = (pixel - frame.picture.xy) / frame.picture.zw;
  float inside = all(uv >= 0.0) && all(uv <= 1.0) ? 1.0 : 0.0;
  return picture.sample(s, saturate(uv)).rgb * inside;
}

fragment float4 xe_touch_glass_ps(VertexOut in [[stage_in]], texture2d<float> picture [[texture(0)]],
                                  sampler s [[sampler(0)]], constant Frame& frame [[buffer(0)]]) {
  float2 half_size = in.rect.zw * 0.5;
  float2 centre = in.rect.xy + half_size;
  float radius = min(in.params.x, min(half_size.x, half_size.y));
  float2 from_centre = in.pixel - centre;
  float2 q = abs(from_centre) - (half_size - radius);
  float distance = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - radius;
  float cover = saturate(0.5 - distance);
  if (cover <= 0.0) {
    discard_fragment();
  }
  // Outward direction of the nearest edge.
  float2 normal = q.x > 0.0 || q.y > 0.0 ? max(q, 0.0) : (q.x > q.y ? float2(1.0, 0.0) : float2(0.0, 1.0));
  normal = normalize(normal + 1e-5) * sign(from_centre + 1e-5);
  float depth = -distance;
  float band = max(min(half_size.x, half_size.y) * 0.4, 2.0);
  float bend = pow(1.0 - saturate(depth / band), 2.0);
  float2 at = in.pixel - normal * bend * band * 0.5;
  float3 color = xe_touch_glass_picture(picture, s, frame, at) * 0.4;
  color += xe_touch_glass_picture(picture, s, frame, at + float2(1.5, 0.0)) * 0.15;
  color += xe_touch_glass_picture(picture, s, frame, at - float2(1.5, 0.0)) * 0.15;
  color += xe_touch_glass_picture(picture, s, frame, at + float2(0.0, 1.5)) * 0.15;
  color += xe_touch_glass_picture(picture, s, frame, at - float2(0.0, 1.5)) * 0.15;
  color = color * (1.0 - in.params.z) + 0.025;
  float lit = 0.3 + 0.7 * saturate(-normal.y);
  float rim = saturate(1.0 - abs(depth - 0.8));
  color += rim * lit * 0.5;
  color += 0.07 * bend * saturate(-normal.y);
  return float4(color, cover * in.params.y);
}
)METAL";

  NSString* source = [[NSString alloc] initWithUTF8String:kTouchGlassShaderSource];
  NSError* error = nil;
  id<MTLLibrary> library = [mtl_device newLibraryWithSource:source options:nil error:&error];
  [source release];
  if (!library) {
    XELOGE("Metal presenter: failed to compile the touch glass: {}",
           error ? error.localizedDescription.UTF8String : "unknown");
    return false;
  }
  id<MTLFunction> vs = [library newFunctionWithName:@"xe_touch_glass_vs"];
  id<MTLFunction> ps = [library newFunctionWithName:@"xe_touch_glass_ps"];
  [library release];
  if (vs && ps) {
    MTLRenderPipelineDescriptor* desc = [[MTLRenderPipelineDescriptor alloc] init];
    desc.vertexFunction = vs;
    desc.fragmentFunction = ps;
    MTLRenderPipelineColorAttachmentDescriptor* color = desc.colorAttachments[0];
    color.pixelFormat = MTLPixelFormat(pixel_format);
    color.blendingEnabled = YES;
    color.sourceRGBBlendFactor = MTLBlendFactorSourceAlpha;
    color.destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
    color.sourceAlphaBlendFactor = MTLBlendFactorOne;
    color.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
    touch_glass_pipeline_ = [mtl_device newRenderPipelineStateWithDescriptor:desc error:&error];
    [desc release];
    if (!touch_glass_pipeline_) {
      XELOGE("Metal presenter: failed to create the touch glass pipeline: {}",
             error ? error.localizedDescription.UTF8String : "unknown");
    }
  }
  if (vs) {
    [vs release];
  }
  if (ps) {
    [ps release];
  }
  return touch_glass_pipeline_ != nullptr;
}

void MetalPresenter::EncodeTouchGlass(id render_encoder_id, const GuestOutputDraw& draw, id picture,
                                      uint32_t drawable_width, uint32_t drawable_height,
                                      uint32_t drawable_format) {
  float view_width, view_height;
  std::vector<TouchGlassPiece> pieces;
  TouchGlass::Get().Take(view_width, view_height, pieces);
  if (pieces.empty() || view_width <= 0.0f || view_height <= 0.0f || !guest_output_sampler_ ||
      !EnsureTouchGlassPipeline(drawable_format)) {
    return;
  }
  struct Piece {
    float rect[4];
    float params[4];
  };
  struct Frame {
    float picture[4];
    float drawable[2];
    float padding[2];
  };
  const float to_x = float(drawable_width) / view_width;
  const float to_y = float(drawable_height) / view_height;
  constexpr size_t kMostPieces = 96;  // setVertexBytes takes under 4 KB.
  Piece gpu[kMostPieces];
  size_t count = 0;
  for (const TouchGlassPiece& piece : pieces) {
    if (count == kMostPieces || piece.alpha <= 0.0f || piece.width <= 0.0f ||
        piece.height <= 0.0f) {
      continue;
    }
    gpu[count++] = {{piece.x * to_x, piece.y * to_y, piece.width * to_x, piece.height * to_y},
                    {piece.corner_radius * std::min(to_x, to_y), std::min(piece.alpha, 1.0f),
                     piece.shade, 0.0f}};
  }
  if (!count) {
    return;
  }
  const Frame frame = {{float(draw.output_x), float(draw.output_y), float(draw.output_width),
                        float(draw.output_height)},
                       {float(drawable_width), float(drawable_height)},
                       {0.0f, 0.0f}};
  id<MTLRenderCommandEncoder> render_encoder = render_encoder_id;
  if (cvars::metal_presenter_debug_markers) {
    [render_encoder pushDebugGroup:@"TouchGlass"];
  }
  MTLViewport viewport = {0.0, 0.0, double(drawable_width), double(drawable_height), 0.0, 1.0};
  [render_encoder setViewport:viewport];
  MTLScissorRect scissor = {0, 0, drawable_width, drawable_height};
  [render_encoder setScissorRect:scissor];
  [render_encoder setRenderPipelineState:touch_glass_pipeline_];
  [render_encoder setVertexBytes:gpu length:count * sizeof(Piece) atIndex:0];
  [render_encoder setVertexBytes:&frame length:sizeof(frame) atIndex:1];
  [render_encoder setFragmentBytes:&frame length:sizeof(frame) atIndex:0];
  [render_encoder setFragmentTexture:(id<MTLTexture>)picture atIndex:0];
  [render_encoder setFragmentSamplerState:(id<MTLSamplerState>)guest_output_sampler_ atIndex:0];
  [render_encoder drawPrimitives:MTLPrimitiveTypeTriangle
                     vertexStart:0
                     vertexCount:6
                   instanceCount:count];
  if (cvars::metal_presenter_debug_markers) {
    [render_encoder popDebugGroup];
  }
}

bool MetalPresenter::EnsureGuestOutputPaintResources(uint32_t pixel_format) {
  if (guest_output_pipeline_bilinear_ && guest_output_pipeline_bilinear_dither_ &&
      guest_output_sampler_ && guest_output_pipeline_format_ == pixel_format) {
    return true;
  }

  if (guest_output_pipeline_bilinear_) {
    [guest_output_pipeline_bilinear_ release];
    guest_output_pipeline_bilinear_ = nullptr;
  }
  if (guest_output_pipeline_bilinear_dither_) {
    [guest_output_pipeline_bilinear_dither_ release];
    guest_output_pipeline_bilinear_dither_ = nullptr;
  }
  if (guest_output_sampler_) {
    [guest_output_sampler_ release];
    guest_output_sampler_ = nullptr;
  }
  guest_output_pipeline_format_ = pixel_format;

  id<MTLDevice> mtl_device = (__bridge id<MTLDevice>)device_;
  if (!mtl_device) {
    XELOGE("Metal presenter: missing Metal device for guest output");
    return false;
  }

  MTLSamplerDescriptor* sampler_desc = [[MTLSamplerDescriptor alloc] init];
  sampler_desc.minFilter = MTLSamplerMinMagFilterLinear;
  sampler_desc.magFilter = MTLSamplerMinMagFilterLinear;
  sampler_desc.mipFilter = MTLSamplerMipFilterNotMipmapped;
  sampler_desc.sAddressMode = MTLSamplerAddressModeClampToEdge;
  sampler_desc.tAddressMode = MTLSamplerAddressModeClampToEdge;
  guest_output_sampler_ = [mtl_device newSamplerStateWithDescriptor:sampler_desc];
  [sampler_desc release];
  if (!guest_output_sampler_) {
    XELOGE("Metal presenter: failed to create guest output sampler");
    return false;
  }

  id<MTLFunction> vs = CreateGuestOutputFunction(
      mtl_device, guest_output_triangle_strip_rect_vs_metallib,
      sizeof(guest_output_triangle_strip_rect_vs_metallib), "guest_output_vs");
  id<MTLFunction> ps_bilinear = CreateGuestOutputFunction(
      mtl_device, guest_output_bilinear_ps_metallib, sizeof(guest_output_bilinear_ps_metallib),
      "guest_output_bilinear_ps");
  id<MTLFunction> ps_bilinear_dither = CreateGuestOutputFunction(
      mtl_device, guest_output_bilinear_dither_ps_metallib,
      sizeof(guest_output_bilinear_dither_ps_metallib), "guest_output_bilinear_dither_ps");

  if (!vs || !ps_bilinear || !ps_bilinear_dither) {
    if (vs) {
      [vs release];
    }
    if (ps_bilinear) {
      [ps_bilinear release];
    }
    if (ps_bilinear_dither) {
      [ps_bilinear_dither release];
    }
    return false;
  }

  MTLPixelFormat mtl_format = static_cast<MTLPixelFormat>(pixel_format);
  guest_output_pipeline_bilinear_ =
      CreateGuestOutputPipeline(mtl_device, vs, ps_bilinear, mtl_format, "guest_output_bilinear");
  guest_output_pipeline_bilinear_dither_ = CreateGuestOutputPipeline(
      mtl_device, vs, ps_bilinear_dither, mtl_format, "guest_output_bilinear_dither");

  [vs release];
  [ps_bilinear release];
  [ps_bilinear_dither release];

  return guest_output_pipeline_bilinear_ && guest_output_pipeline_bilinear_dither_;
}

bool MetalPresenter::CopyTextureToGuestOutput(MTL::Texture* source_texture, id dest_texture,
                                              uint32_t source_width, uint32_t source_height,
                                              bool force_swap_rb, bool use_pwl_gamma_ramp,
                                              uint32_t color_space, Fxaa fxaa,
                                              uint64_t* submission_out) {
  if (!source_texture || !dest_texture) {
    XELOGE("MetalPresenter::CopyTextureToGuestOutput: Invalid textures");
    return false;
  }
  if (submission_out) {
    *submission_out = 0;
  }

  id<MTLCommandBuffer> copy_command_buffer = [command_queue_ commandBuffer];
  if (!copy_command_buffer) {
    XELOGE("MetalPresenter::CopyTextureToGuestOutput: Failed to create "
           "command buffer");
    return false;
  }
  if (cvars::metal_presenter_debug_markers) {
    copy_command_buffer.label = @"XeniaGuestOutputCopy";
  }

  auto commit_copy_command_buffer = [&]() {
    uint64_t submission_id =
        guest_output_submission_counter_.fetch_add(1, std::memory_order_relaxed) + 1;
    if (submission_out) {
      *submission_out = submission_id;
    }
    if (shared_event_) {
      id<MTLSharedEvent> shared_event = (id<MTLSharedEvent>)shared_event_;
      [copy_command_buffer encodeSignalEvent:shared_event value:submission_id];
      // One lost with a GPU hang, of any app's, never signals, and what waits
      // for it on this same queue would hold up everything after it forever.
      [copy_command_buffer addCompletedHandler:^(id<MTLCommandBuffer> completed) {
        if (completed.status != MTLCommandBufferStatusCompleted &&
            shared_event.signaledValue < submission_id) {
          XELOGW("MetalPresenter: a copy of the picture was lost");
          shared_event.signaledValue = submission_id;
        }
      }];
    }

    [copy_command_buffer commit];
  };

  // Cast dest_texture to proper Metal texture type
  id<MTLTexture> dest_metal_texture = (id<MTLTexture>)dest_texture;

  // Handle size differences by copying the minimum dimensions.
  uint32_t source_clamped_width =
      std::min(source_width, static_cast<uint32_t>(source_texture->width()));
  uint32_t source_clamped_height =
      std::min(source_height, static_cast<uint32_t>(source_texture->height()));
  uint32_t copy_width =
      std::min(source_clamped_width, static_cast<uint32_t>([dest_metal_texture width]));
  uint32_t copy_height =
      std::min(source_clamped_height, static_cast<uint32_t>([dest_metal_texture height]));
  if (!copy_width || !copy_height) {
    XELOGW("MetalPresenter::CopyTextureToGuestOutput: Empty copy region");
    return false;
  }

  MTLPixelFormat src_format = (MTLPixelFormat)source_texture->pixelFormat();
  MTLPixelFormat dst_format = dest_metal_texture.pixelFormat;
  static MTLPixelFormat last_src_format = MTLPixelFormatInvalid;
  static MTLPixelFormat last_dst_format = MTLPixelFormatInvalid;
  static bool last_swap_rb = false;
  static bool last_used_shader = false;
  auto is_srgb_format = [](MTLPixelFormat fmt) -> bool {
    switch (fmt) {
      case MTLPixelFormatRGBA8Unorm_sRGB:
      case MTLPixelFormatBGRA8Unorm_sRGB:
        return true;
      default:
        break;
    }
#ifdef MTLPixelFormatRGB10A2Unorm_sRGB
    if (fmt == MTLPixelFormatRGB10A2Unorm_sRGB) {
      return true;
    }
#endif
#ifdef MTLPixelFormatBGR10A2Unorm_sRGB
    if (fmt == MTLPixelFormatBGR10A2Unorm_sRGB) {
      return true;
    }
#endif
    return false;
  };
  auto linear_format_for_srgb = [](MTLPixelFormat fmt) -> MTLPixelFormat {
    switch (fmt) {
      case MTLPixelFormatRGBA8Unorm_sRGB:
        return MTLPixelFormatRGBA8Unorm;
      case MTLPixelFormatBGRA8Unorm_sRGB:
        return MTLPixelFormatBGRA8Unorm;
      default:
        break;
    }
#ifdef MTLPixelFormatRGB10A2Unorm_sRGB
    if (fmt == MTLPixelFormatRGB10A2Unorm_sRGB) {
      return MTLPixelFormatRGB10A2Unorm;
    }
#endif
#ifdef MTLPixelFormatBGR10A2Unorm_sRGB
    if (fmt == MTLPixelFormatBGR10A2Unorm_sRGB) {
      return MTLPixelFormatBGR10A2Unorm;
    }
#endif
    return fmt;
  };
  auto is_bgra_format = [](MTLPixelFormat fmt) -> bool {
    switch (fmt) {
      case MTLPixelFormatBGRA8Unorm:
      case MTLPixelFormatBGRA8Unorm_sRGB:
        return true;
      default:
        break;
    }
#ifdef MTLPixelFormatBGR10A2Unorm
    if (fmt == MTLPixelFormatBGR10A2Unorm) {
      return true;
    }
#endif
#ifdef MTLPixelFormatBGR10A2Unorm_sRGB
    if (fmt == MTLPixelFormatBGR10A2Unorm_sRGB) {
      return true;
    }
#endif
    return false;
  };
  auto is_rgb10a2_format = [](MTLPixelFormat fmt) -> bool {
    switch (fmt) {
      case MTLPixelFormatRGB10A2Unorm:
        return true;
      default:
        break;
    }
#ifdef MTLPixelFormatRGB10A2Unorm_sRGB
    if (fmt == MTLPixelFormatRGB10A2Unorm_sRGB) {
      return true;
    }
#endif
#ifdef MTLPixelFormatBGR10A2Unorm
    if (fmt == MTLPixelFormatBGR10A2Unorm) {
      return true;
    }
#endif
#ifdef MTLPixelFormatBGR10A2Unorm_sRGB
    if (fmt == MTLPixelFormatBGR10A2Unorm_sRGB) {
      return true;
    }
#endif
    return false;
  };
  bool decode_srgb = false;
  bool encode_srgb = false;
  MTL::Texture* sample_texture = source_texture;
  MTL::Texture* linear_view = nullptr;
  MTL::Texture* swizzle_view = nullptr;
  MTL::Texture* present_view = nullptr;
  if (is_srgb_format(src_format)) {
    MTLPixelFormat linear_format = linear_format_for_srgb(src_format);
    if (linear_format != src_format) {
      linear_view = source_texture->newTextureView(static_cast<MTL::PixelFormat>(linear_format));
      if (linear_view) {
        sample_texture = linear_view;
        src_format = linear_format;
      } else {
        decode_srgb = true;
      }
    }
  }

  if (sample_texture->textureType() == MTL::TextureType2DArray) {
    if (sample_texture->arrayLength() != 1) {
      XELOGW("MetalPresenter::CopyTextureToGuestOutput: array source has {} "
             "slices; using slice 0",
             sample_texture->arrayLength());
    }
    NS::Range level_range = NS::Range::Make(0, sample_texture->mipmapLevelCount());
    NS::Range slice_range = NS::Range::Make(0, 1);
    MTL::TextureSwizzleChannels swizzle = sample_texture->swizzle();
    present_view = sample_texture->newTextureView(sample_texture->pixelFormat(), MTL::TextureType2D,
                                                  level_range, slice_range, swizzle);
    if (present_view) {
      sample_texture = present_view;
    } else {
      XELOGW("MetalPresenter::CopyTextureToGuestOutput: failed to create 2D view "
             "for array source");
    }
  }

  bool swap_rb_in_shader = force_swap_rb;
  if (force_swap_rb) {
    NS::Range level_range = NS::Range::Make(0, sample_texture->mipmapLevelCount());
    NS::Range slice_range = NS::Range::Make(0, sample_texture->arrayLength());
    MTL::TextureSwizzleChannels swizzle = {MTL::TextureSwizzleBlue, MTL::TextureSwizzleGreen,
                                           MTL::TextureSwizzleRed, MTL::TextureSwizzleAlpha};
    swizzle_view =
        sample_texture->newTextureView(sample_texture->pixelFormat(), sample_texture->textureType(),
                                       level_range, slice_range, swizzle);
    if (swizzle_view) {
      sample_texture = swizzle_view;
      swap_rb_in_shader = false;
    }
  }

  auto release_views = [&]() {
    if (swizzle_view) {
      swizzle_view->release();
      swizzle_view = nullptr;
    }
    if (present_view) {
      present_view->release();
      present_view = nullptr;
    }
    if (linear_view) {
      linear_view->release();
      linear_view = nullptr;
    }
  };

  if (is_srgb_format(dst_format) && !is_srgb_format(src_format)) {
    encode_srgb = true;
  }

  bool apply_gamma =
      EnsureApplyGammaPipelines() && (use_pwl_gamma_ramp ? gamma_ramp_pwl_texture_ != nullptr
                                                         : gamma_ramp_table_texture_ != nullptr);
  if (apply_gamma) {
    id<MTLTexture> gamma_dest_texture = dest_metal_texture;
    bool needs_gamma_convert = false;
    if (!is_rgb10a2_format(dst_format)) {
      if (!gamma_output_texture_ || gamma_output_width_ != copy_width ||
          gamma_output_height_ != copy_height) {
        if (gamma_output_texture_) {
          [gamma_output_texture_ release];
          gamma_output_texture_ = nullptr;
        }
        MTLTextureDescriptor* gamma_desc =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGB10A2Unorm
                                                               width:copy_width
                                                              height:copy_height
                                                           mipmapped:NO];
        gamma_desc.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
        gamma_desc.storageMode = MTLStorageModePrivate;
        gamma_output_texture_ =
            [(__bridge id<MTLDevice>)device_ newTextureWithDescriptor:gamma_desc];
        if (!gamma_output_texture_) {
          XELOGE("MetalPresenter::CopyTextureToGuestOutput: Failed to create "
                 "gamma output texture {}x{}",
                 copy_width, copy_height);
          release_views();
          return false;
        }
        gamma_output_width_ = copy_width;
        gamma_output_height_ = copy_height;
      }
      gamma_dest_texture = gamma_output_texture_;
      needs_gamma_convert = true;
    }

    id<MTLComputeCommandEncoder> compute_encoder = [copy_command_buffer computeCommandEncoder];
    if (!compute_encoder) {
      XELOGE("MetalPresenter::CopyTextureToGuestOutput: Failed to create "
             "compute encoder for gamma");
      release_views();
      return false;
    }
    if (cvars::metal_presenter_debug_markers) {
      compute_encoder.label = @"ApplyGamma";
    }

    const bool use_fxaa = fxaa != Fxaa::kOff && EnsureFxaa(copy_width, copy_height);
    id<MTLComputePipelineState> pipeline =
        use_pwl_gamma_ramp
            ? (use_fxaa ? apply_gamma_pwl_fxaa_luma_pipeline_ : apply_gamma_pwl_pipeline_)
            : (use_fxaa ? apply_gamma_table_fxaa_luma_pipeline_ : apply_gamma_table_pipeline_);
    id<MTLTexture> ramp_texture =
        use_pwl_gamma_ramp ? gamma_ramp_pwl_texture_ : gamma_ramp_table_texture_;
    if (!pipeline || !ramp_texture) {
      XELOGE("MetalPresenter::CopyTextureToGuestOutput: missing gamma pipeline");
      release_views();
      return false;
    }

    // MSL rounds the shader's uint2 + uint block up to 16 bytes.
    struct ApplyGammaConstants {
      uint32_t width;
      uint32_t height;
      uint32_t color_space;
      uint32_t padding;
    } constants = {};
    constants.width = copy_width;
    constants.height = copy_height;
    constants.color_space = color_space;

    [compute_encoder setComputePipelineState:pipeline];
    [compute_encoder setTexture:ramp_texture atIndex:0];
    [compute_encoder setTexture:(__bridge id<MTLTexture>)sample_texture atIndex:1];
    [compute_encoder
        setTexture:(use_fxaa ? (id<MTLTexture>)fxaa_source_texture_ : gamma_dest_texture)
           atIndex:2];
    [compute_encoder setBytes:&constants length:sizeof(constants) atIndex:0];

    const MTLSize threads_per_threadgroup = MTLSizeMake(16, 8, 1);
    const MTLSize threads_per_grid = MTLSizeMake(copy_width, copy_height, 1);
    [compute_encoder dispatchThreads:threads_per_grid
               threadsPerThreadgroup:threads_per_threadgroup];
    if (use_fxaa) {
      struct FxaaConstants {
        uint32_t size[2];
        float size_inv[2];
      } fxaa_constants = {{copy_width, copy_height},
                          {1.0f / float(copy_width), 1.0f / float(copy_height)}};
      [compute_encoder setComputePipelineState:(fxaa == Fxaa::kExtreme ? fxaa_extreme_pipeline_
                                                                       : fxaa_pipeline_)];
      [compute_encoder setTexture:fxaa_source_texture_ atIndex:0];
      [compute_encoder setTexture:gamma_dest_texture atIndex:1];
      [compute_encoder setSamplerState:fxaa_sampler_ atIndex:0];
      [compute_encoder setBytes:&fxaa_constants length:sizeof(fxaa_constants) atIndex:0];
      [compute_encoder dispatchThreads:threads_per_grid
                 threadsPerThreadgroup:threads_per_threadgroup];
    }
    [compute_encoder endEncoding];

    if (last_src_format != src_format || last_dst_format != dst_format || last_swap_rb ||
        !last_used_shader) {
      XELOGD("MetalPresenter::CopyTextureToGuestOutput: present path=gamma "
             "src={} dst={} pwl={}",
             int(src_format), int(dst_format), use_pwl_gamma_ramp ? 1 : 0);
      last_src_format = src_format;
      last_dst_format = dst_format;
      last_swap_rb = false;
      last_used_shader = true;
    }

    bool swap_rb_after_gamma = force_swap_rb && (swizzle_view == nullptr);
    if (needs_gamma_convert || swap_rb_after_gamma) {
      if (!EnsureCopyTextureConvertPipelines()) {
        release_views();
        return false;
      }
      id<MTLComputeCommandEncoder> convert_encoder = [copy_command_buffer computeCommandEncoder];
      if (!convert_encoder) {
        XELOGE("MetalPresenter::CopyTextureToGuestOutput: Failed to create "
               "compute encoder for gamma conversion");
        release_views();
        return false;
      }
      if (cvars::metal_presenter_debug_markers) {
        convert_encoder.label = @"GammaConvert";
      }
      id<MTLComputePipelineState> pipeline =
          (gamma_dest_texture.textureType == MTLTextureType2DArray)
              ? (id<MTLComputePipelineState>)copy_texture_convert_pipeline_2d_array_
              : (id<MTLComputePipelineState>)copy_texture_convert_pipeline_2d_;
      [convert_encoder setComputePipelineState:pipeline];
      [convert_encoder setTexture:gamma_dest_texture atIndex:0];
      [convert_encoder setTexture:dest_metal_texture atIndex:1];

      constexpr uint32_t kCopyFlagSwapRB = 1u;
      struct CopyConstants {
        uint32_t width;
        uint32_t height;
        uint32_t slice;
        uint32_t flags;
      } constants;
      constants.width = copy_width;
      constants.height = copy_height;
      constants.slice = 0;
      constants.flags = swap_rb_after_gamma ? kCopyFlagSwapRB : 0u;
      [convert_encoder setBytes:&constants length:sizeof(constants) atIndex:0];

      const MTLSize threads_per_threadgroup = MTLSizeMake(16, 16, 1);
      const MTLSize threads_per_grid = MTLSizeMake(copy_width, copy_height, 1);
      [convert_encoder dispatchThreads:threads_per_grid
                 threadsPerThreadgroup:threads_per_threadgroup];
      [convert_encoder endEncoding];
    }

    commit_copy_command_buffer();
    release_views();
    return true;
  }

  // Metal blit encoder copies require identical pixel formats. If formats
  // differ (for example RGBA8 vs BGRA8), the result is undefined and may
  // manifest as diagonal splits / corrupted colors in captures.
  bool needs_shader = src_format != dst_format || swap_rb_in_shader || decode_srgb || encode_srgb;
  if (needs_shader) {
    XELOGW("MetalPresenter::CopyTextureToGuestOutput: {} src={} dst={} - using "
           "shader conversion",
           swap_rb_in_shader ? "forced swap_rb" : "pixel format mismatch", int(src_format),
           int(dst_format));

    if (!EnsureCopyTextureConvertPipelines()) {
      release_views();
      return false;
    }

    const auto src_type = sample_texture->textureType();
    if (src_type != MTL::TextureType::TextureType2D &&
        src_type != MTL::TextureType::TextureType2DArray) {
      XELOGE("MetalPresenter::CopyTextureToGuestOutput: Unsupported source "
             "texture type {} for conversion",
             int(src_type));
      release_views();
      return false;
    }

    id<MTLComputeCommandEncoder> compute_encoder = [copy_command_buffer computeCommandEncoder];
    if (!compute_encoder) {
      XELOGE("MetalPresenter::CopyTextureToGuestOutput: Failed to create "
             "compute encoder");
      release_views();
      return false;
    }
    if (cvars::metal_presenter_debug_markers) {
      compute_encoder.label = @"CopyConvert";
    }

    id<MTLComputePipelineState> pipeline =
        (src_type == MTL::TextureType::TextureType2DArray)
            ? (id<MTLComputePipelineState>)copy_texture_convert_pipeline_2d_array_
            : (id<MTLComputePipelineState>)copy_texture_convert_pipeline_2d_;
    [compute_encoder setComputePipelineState:pipeline];
    [compute_encoder setTexture:(__bridge id<MTLTexture>)sample_texture atIndex:0];
    [compute_encoder setTexture:dest_metal_texture atIndex:1];

    constexpr uint32_t kCopyFlagSwapRB = 1u;
    constexpr uint32_t kCopyFlagDecodeSRGB = 1u << 1;
    constexpr uint32_t kCopyFlagEncodeSRGB = 1u << 2;

    struct CopyConstants {
      uint32_t width;
      uint32_t height;
      uint32_t slice;
      uint32_t flags;
    } constants;
    constants.width = copy_width;
    constants.height = copy_height;
    constants.slice = 0;
    bool swap_rb = swap_rb_in_shader || (is_bgra_format(src_format) != is_bgra_format(dst_format));
    if (last_src_format != src_format || last_dst_format != dst_format || last_swap_rb != swap_rb ||
        !last_used_shader) {
      XELOGD("MetalPresenter::CopyTextureToGuestOutput: present path=shader "
             "src={} dst={} swap_rb={} srgb_decode={} srgb_encode={}",
             int(src_format), int(dst_format), swap_rb ? 1 : 0, decode_srgb ? 1 : 0,
             encode_srgb ? 1 : 0);
      last_src_format = src_format;
      last_dst_format = dst_format;
      last_swap_rb = swap_rb;
      last_used_shader = true;
    }
    constants.flags = (swap_rb ? kCopyFlagSwapRB : 0u) | (decode_srgb ? kCopyFlagDecodeSRGB : 0u) |
                      (encode_srgb ? kCopyFlagEncodeSRGB : 0u);
    [compute_encoder setBytes:&constants length:sizeof(constants) atIndex:0];

    const MTLSize threads_per_threadgroup = MTLSizeMake(16, 16, 1);
    const MTLSize threads_per_grid = MTLSizeMake(copy_width, copy_height, 1);
    [compute_encoder dispatchThreads:threads_per_grid
               threadsPerThreadgroup:threads_per_threadgroup];
    [compute_encoder endEncoding];

    commit_copy_command_buffer();
    XELOGD("MetalPresenter::CopyTextureToGuestOutput: Shader copy completed successfully");
    release_views();
    return true;
  }

  if (last_src_format != src_format || last_dst_format != dst_format || last_swap_rb ||
      last_used_shader) {
    XELOGD("MetalPresenter::CopyTextureToGuestOutput: present path=blit "
           "src={} dst={}",
           int(src_format), int(dst_format));
    last_src_format = src_format;
    last_dst_format = dst_format;
    last_swap_rb = false;
    last_used_shader = false;
  }

  id<MTLBlitCommandEncoder> blit_encoder = [copy_command_buffer blitCommandEncoder];
  if (!blit_encoder) {
    XELOGE("MetalPresenter::CopyTextureToGuestOutput: Failed to create blit encoder");
    release_views();
    return false;
  }

  XELOGD("MetalPresenter::CopyTextureToGuestOutput: Copying {}x{} (src {}x{}) → "
         "{}x{}",
         copy_width, copy_height, sample_texture->width(), sample_texture->height(),
         [dest_metal_texture width], [dest_metal_texture height]);

  [blit_encoder copyFromTexture:(__bridge id<MTLTexture>)sample_texture
                    sourceSlice:0
                    sourceLevel:0
                   sourceOrigin:MTLOriginMake(0, 0, 0)
                     sourceSize:MTLSizeMake(copy_width, copy_height, 1)
                      toTexture:dest_metal_texture
               destinationSlice:0
               destinationLevel:0
              destinationOrigin:MTLOriginMake(0, 0, 0)];

  [blit_encoder endEncoding];

  commit_copy_command_buffer();

  XELOGD("MetalPresenter::CopyTextureToGuestOutput: Copy completed successfully");
  release_views();
  return true;
}

}  // namespace metal
}  // namespace ui
}  // namespace xe
