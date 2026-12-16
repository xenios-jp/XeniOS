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

// A camera that turns more than this between pictures was cut.
constexpr double kMaxTurnCosine = 0.8;
// Pixels of a side of the blocks what moves by itself is looked for in.
constexpr uint32_t kBlockSize = 8;

struct TakeConstants {
  uint32_t depth_pitch;
  uint32_t depth_is_float;
  uint32_t depth_endian;
  uint32_t packed_float;
  // Texels of it per pixel.
  simd_float2 depth_scale;
  uint32_t depth_is_reverse;
  float color_scale;
};

struct SceneConstants {
  // From a pixel and its depth to those in the last picture, of the world and
  // of what's held.
  simd_float4x4 world_to_last;
  simd_float4x4 held_to_last;
  float held_depth;
  float world_alpha;
  uint32_t packed_float;
  simd_float2 last_jitter;
  simd_float2 new_jitter;
  // Of the enlarged picture to the taken one.
  simd_float2 scale;
  float color_scale;
};

struct MotionConstants {
  simd_float4x4 world_to_last;
  simd_float4x4 held_to_last;
  simd_float2 jitter;
  simd_float2 last_jitter;
  float held_depth;
  uint32_t frame;
};

id<MTLTexture> NewTexture(id<MTLDevice> device, MTLPixelFormat format,
                          NSUInteger width, NSUInteger height,
                          MTLTextureUsage usage) {
  MTLTextureDescriptor* descriptor =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format
                                                         width:width
                                                        height:height
                                                     mipmapped:NO];
  descriptor.usage = usage;
  descriptor.storageMode = MTLStorageModePrivate;
  return [device newTextureWithDescriptor:descriptor];
}
constexpr MTLTextureUsage kReadWrite =
    MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;

simd_double4x4 FromRows(const double* rows) {
  simd_double4x4 matrix;
  for (int row = 0; row < 4; ++row) {
    for (int column = 0; column < 4; ++column) {
      matrix.columns[column][row] = rows[row * 4 + column];
    }
  }
  return matrix;
}

simd_double4x4 FromPlace(const double* rows) {
  double all[16] = {};
  std::memcpy(all, rows, 12 * sizeof(double));
  all[15] = 1.0;
  return FromRows(all);
}

simd_float4x4 ToFloat(simd_double4x4 matrix) {
  // Only ratios matter, and the halves of these can be far from 1.
  const double scale = 1.0 / std::max(std::abs(matrix.columns[3][3]), 1.0e-30);
  simd_float4x4 result;
  for (int column = 0; column < 4; ++column) {
    result.columns[column] = simd_float(matrix.columns[column] * scale);
  }
  return result;
}

simd_double3 EyeOf(const double* rows) {
  simd_double3x3 axes;
  simd_double3 offsets;
  const int kRows[] = {0, 1, 3};
  for (int i = 0; i < 3; ++i) {
    const double* row = rows + kRows[i] * 4;
    axes.columns[0][i] = row[0];
    axes.columns[1][i] = row[1];
    axes.columns[2][i] = row[2];
    offsets[i] = -row[3];
  }
  return simd_mul(simd_inverse(axes), offsets);
}

double LengthOfRow(const double* row) {
  return std::sqrt(row[0] * row[0] + row[1] * row[1] + row[2] * row[2]);
}

// Whether the camera was cut to another place, or the lens has other
// proportions, as after a change of screen shape (a zoom keeps them).
bool IsCut(const MetalSceneUpscaler::View& a,
           const MetalSceneUpscaler::View& b) {
  const double shape = LengthOfRow(a.camera) * LengthOfRow(b.camera + 4);
  const double other = LengthOfRow(b.camera) * LengthOfRow(a.camera + 4);
  if (!(std::abs(shape - other) <= 0.005 * other)) {
    return true;
  }
  const double* forward = a.camera + 12;
  const double* last = b.camera + 12;
  const double cosine =
      (forward[0] * last[0] + forward[1] * last[1] + forward[2] * last[2]) /
      (LengthOfRow(forward) * LengthOfRow(last));
  const double moved = simd_distance(EyeOf(a.camera), EyeOf(b.camera));
  return !(cosine > kMaxTurnCosine) ||
         (a.cut_distance > 0.0 && moved > a.cut_distance);
}

SceneConstants GetSceneConstants(const MetalSceneUpscaler::View& view,
                                 const MetalSceneUpscaler::View& last,
                                 uint32_t width, uint32_t height,
                                 bool packed_float) {
  SceneConstants constants = {};
  const simd_double4x4 world = simd_mul(FromRows(last.camera),
                                        simd_inverse(FromRows(view.camera)));
  simd_double4x4 held = matrix_identity_double4x4;
  if (view.has_held && last.has_held) {
    held = simd_mul(
        simd_mul(FromRows(last.held_camera), FromPlace(last.held_place)),
        simd_mul(simd_inverse(FromPlace(view.held_place)),
                 simd_inverse(FromRows(view.held_camera))));
  }
  // From clip space to pixels.
  const double half_width = width * 0.5;
  const double half_height = height * 0.5;
  const simd_double4x4 to_pixels = {{{half_width, 0.0, 0.0, 0.0},
                                     {0.0, -half_height, 0.0, 0.0},
                                     {0.0, 0.0, 1.0, 0.0},
                                     {half_width, half_height, 0.0, 1.0}}};
  const simd_double4x4 to_clip = simd_inverse(to_pixels);
  const auto of_pixels = [&](const simd_double4x4& matrix) {
    return ToFloat(simd_mul(simd_mul(to_pixels, matrix), to_clip));
  };
  constants.world_to_last = of_pixels(world);
  constants.held_to_last = of_pixels(held);
  constants.held_depth = view.has_held ? view.held_depth : INFINITY;
  // What the guest leaves in the alpha of a 7e3 surface it clears the picture
  // to, 1 with the surface's exponent bias.
  constants.world_alpha = packed_float ? 32.0f : 1.0f;
  constants.packed_float = packed_float;
  constants.last_jitter = simd_make_float2(last.jitter[0], last.jitter[1]);
  constants.new_jitter = simd_make_float2(view.jitter[0], view.jitter[1]);
  constants.scale = simd_make_float2(1.0f, 1.0f);
  constants.color_scale = 1.0f;
  return constants;
}

// What MetalFX needs for one size, made in the background (a second or more),
// and only used by the guest's renderer once done.
struct Scaler {
  // Of the guest's pictures, then of the enlarged ones.
  std::array<uint32_t, 4> size = {};
  id scaler = nil;  // id<MTLFXTemporalScaler>
  id<MTLTexture> motion = nil;
  // Where the picture doesn't look like the last one (the reactive mask).
  id<MTLTexture> changed = nil;
  // Of this picture and the last, in turns.
  id<MTLTexture> soft[2] = {};
  id<MTLTexture> found[2] = {};
  id<MTLTexture> outputs[4] = {};
  bool is_usable = false;
  bool is_reported = false;
  std::atomic<bool> is_done = false;

  ~Scaler() {
    [scaler release];
    [motion release];
    [changed release];
    for (id<MTLTexture> texture :
         {soft[0], soft[1], found[0], found[1], outputs[0], outputs[1],
          outputs[2], outputs[3]}) {
      [texture release];
    }
  }

  bool Create(id<MTLDevice> device) {
#if XE_METALFX_AVAILABLE
    const auto [width, height, output_width, output_height] = size;
    const MTLTextureUsage usage = kReadWrite | MTLTextureUsageRenderTarget;
    if (@available(macOS 14.0, iOS 17.0, *)) {
      MTLFXTemporalScalerDescriptor* descriptor =
          [[MTLFXTemporalScalerDescriptor new] autorelease];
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
      id<MTLFXTemporalScaler> new_scaler =
          [descriptor newTemporalScalerWithDevice:device];
      scaler = new_scaler;
      if (new_scaler) {
        new_scaler.depthReversed = YES;
        new_scaler.motionVectorScaleX = 1.0f;
        new_scaler.motionVectorScaleY = 1.0f;
        motion = NewTexture(device, MTLPixelFormatRG16Float, width, height,
                            usage | new_scaler.motionTextureUsage);
        changed = NewTexture(device, MTLPixelFormatR8Unorm, width, height, usage);
        for (int i = 0; i < 2; ++i) {
          soft[i] = NewTexture(device, MTLPixelFormatRGB10A2Unorm, width,
                               height, usage);
          found[i] = NewTexture(device, MTLPixelFormatRGBA16Float,
                                (width + kBlockSize - 1) / kBlockSize,
                                (height + kBlockSize - 1) / kBlockSize, usage);
        }
        for (id<MTLTexture>& output : outputs) {
          output = NewTexture(device, MTLPixelFormatRGB10A2Unorm, output_width,
                              output_height,
                              usage | new_scaler.outputTextureUsage);
        }
      }
    }
    return scaler && motion && changed && soft[0] && soft[1] && found[0] &&
           found[1] && outputs[0] && outputs[1] && outputs[2] && outputs[3];
#else
    return false;
#endif
  }
};

}  // namespace

struct MetalSceneUpscaler::State {
  id<MTLDevice> device = nil;
  id<MTLComputePipelineState> take = nil;
  id<MTLComputePipelineState> split = nil, finish = nil;
  id<MTLComputePipelineState> soften = nil, find = nil, motion = nil;
  bool failed = false;

  uint32_t width = 0;
  uint32_t height = 0;
  bool packed_float = false;
  float color_scale = 1.0f;
  // The last two pictures: the world, its depth, and the 2D over it, and
  // whether that's of this picture.
  struct Scene {
    id<MTLTexture> scene = nil;
    id<MTLTexture> depth = nil;
    id<MTLTexture> layer = nil;
    bool has_layer = false;
  };
  Scene scenes[2];
  uint32_t taken = 0;
  // Of the last picture, and of the one being worked on.
  View view = {};
  View pending_view = {};
  bool has_last = false;
  bool has_scene = false;

  std::shared_ptr<Scaler> made;
  // The next one, while it's being made, or if it can't be.
  std::shared_ptr<Scaler> next;
  uint32_t upscaled = 0;
  // Nothing has gone through the scaler yet.
  bool is_new = false;
  // The finished picture at the enlarged size.
  id<MTLTexture> finished = nil;
  // The number of the last scene that went through the scaler.
  uint32_t enlarged_taken = 0;
  bool is_enlarged = false;
  uint32_t large_width = 0;
  uint32_t large_height = 0;

  ~State() {
    ReleaseSized();
    for (id object : {take, split, finish, soften, find, motion}) {
      [object release];
    }
    [device release];
  }

  void ReleaseSized() {
    for (Scene& scene : scenes) {
      [scene.scene release];
      [scene.depth release];
      [scene.layer release];
      scene = {};
    }
    ReleaseLarge();
    width = height = 0;
    has_last = has_scene = false;
  }

  void ReleaseLarge() {
    [finished release];
    finished = nil;
    is_enlarged = false;
    large_width = large_height = 0;
  }

  bool CreatePipelines() {
    if (take && finish) {
      return true;
    }
    const auto get = [&](NSString* name) {
      return [MetalFrameShaders::Get(device, name) retain];
    };
    take = get(@"xe_scene_take");
    split = get(@"xe_scene_2d");
    finish = get(@"xe_scene_finish");
    if (!take || !split || !finish) {
      XELOGE("Scene upscaler: no pipelines");
      return false;
    }
    return true;
  }

  bool SetSize(uint32_t new_width, uint32_t new_height) {
    if (width == new_width && height == new_height) {
      return true;
    }
    ReleaseSized();
    width = new_width;
    height = new_height;
    for (Scene& scene : scenes) {
      scene.scene = NewTexture(device, MTLPixelFormatRGB10A2Unorm, width,
                               height, kReadWrite);
      scene.depth =
          NewTexture(device, MTLPixelFormatR32Float, width, height, kReadWrite);
      if (!scene.scene || !scene.depth) {
        XELOGE("Scene upscaler: no memory for {}x{}", width, height);
        ReleaseSized();
        return false;
      }
    }
    XELOGI("Scene upscaler: ready for {}x{}", width, height);
    return true;
  }

  // The 2D over the picture being worked on, into its layer.
  bool Split(id<MTLComputeCommandEncoder> encoder, id<MTLTexture> surface) {
    Scene& scene = scenes[taken & 1];
    if (!scene.layer &&
        !(scene.layer = NewTexture(device, MTLPixelFormatRGBA16Float, width,
                                   height, kReadWrite))) {
      return false;
    }
    const Scene& last = scenes[(taken & 1) ^ 1];
    const bool knows_last = has_last && last.has_layer;
    SceneConstants constants = {};
    constants.world_alpha = packed_float ? 32.0f : 1.0f;
    constants.packed_float = packed_float;
    constants.color_scale = color_scale;
    [encoder setComputePipelineState:split];
    [encoder setTexture:surface atIndex:0];
    [encoder setTexture:scene.scene atIndex:1];
    [encoder setTexture:scene.layer atIndex:2];
    [encoder setTexture:knows_last ? last.scene : nil atIndex:3];
    [encoder setTexture:knows_last ? last.layer : nil atIndex:4];
    [encoder setBytes:&constants length:sizeof(constants) atIndex:0];
    [encoder dispatchThreads:MTLSizeMake(width, height, 1)
        threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
    scene.has_layer = true;
    return true;
  }

  // Whether pictures of this size can be enlarged now, and to what size. Until
  // the scaler for a new size is made, the one before goes on if the guest's
  // pictures are still as large and the screen has the same shape.
  bool Prepare(uint32_t& output_width, uint32_t& output_height);
  bool Enlarge(id<MTLCommandBuffer> command_buffer, id<MTLTexture> surface,
               uint32_t output_width, uint32_t output_height);
};

bool MetalSceneUpscaler::State::Prepare(uint32_t& output_width,
                                        uint32_t& output_height) {
  const std::array<uint32_t, 4> wanted = {width, height, output_width,
                                          output_height};
  if (next && next->is_done.load(std::memory_order_acquire)) {
    if (next->is_usable && next->size != wanted) {
      // The screen has changed again since.
      next = nullptr;
    } else if (next->is_usable) {
      XELOGI("MetalFX enlarges {}x{} to {}x{} over time", next->size[0],
             next->size[1], next->size[2], next->size[3]);
      made = std::exchange(next, nullptr);
      is_new = true;
    } else if (next->size != wanted) {
      next = nullptr;
    } else if (made || !next->is_reported) {
      XELOGW("MetalFX can't enlarge {}x{} to {}x{} over time", width, height,
             output_width, output_height);
      next->is_reported = true;
      made = nullptr;
    }
  }
  if (!next && (!made || made->size != wanted)) {
    next = std::make_shared<Scaler>();
    next->size = wanted;
    if (!soften) {
      soften = [MetalFrameShaders::Get(device, @"xe_upscale_soften") retain];
      find = [MetalFrameShaders::Get(device, @"xe_upscale_find") retain];
      motion = [MetalFrameShaders::Get(device, @"xe_upscale_motion") retain];
    }
    // Kept until it's done, even if this is gone by then.
    const std::shared_ptr<Scaler> making = next;
    id<MTLDevice> making_device = device;
    const bool has_pipelines = soften && find && motion;
    if (!has_pipelines) {
      XELOGE("Scene upscaler: no pipelines");
    }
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

bool MetalSceneUpscaler::State::Enlarge(id<MTLCommandBuffer> command_buffer,
                                        id<MTLTexture> surface,
                                        uint32_t output_width,
                                        uint32_t output_height) {
#if XE_METALFX_AVAILABLE
  if (!IsSupported((MTL::Device*)device)) {
    return false;
  }
  // Not smaller in any direction, and not too many times larger.
  float most = 2.0f;
  if (@available(macOS 14.0, iOS 17.0, *)) {
    static const float supported = [MTLFXTemporalScalerDescriptor
        supportedInputContentMaxScaleForDevice:device];
    most = std::max(most, supported);
  }
  output_width = std::clamp(output_width, width, uint32_t(float(width) * most));
  output_height =
      std::clamp(output_height, height, uint32_t(float(height) * most));
  if ((output_width == width && output_height == height) ||
      !Prepare(output_width, output_height)) {
    return false;
  }
  if (output_width != large_width || output_height != large_height) {
    ReleaseLarge();
    large_width = output_width;
    large_height = output_height;
    finished = NewTexture(device, MTLPixelFormatRGB10A2Unorm, output_width,
                          output_height, kReadWrite);
  }
  if (!finished) {
    return false;
  }
  // What the scaler remembers is of the last picture it was given.
  const bool has_missed = std::exchange(enlarged_taken, taken) + 1 != taken;
  const bool reset = !has_last || has_missed || IsCut(pending_view, view);
  SceneConstants constants = GetSceneConstants(
      pending_view, reset ? pending_view : view, width, height, packed_float);
  constants.scale = simd_make_float2(float(output_width) / width,
                                     float(output_height) / height);
  const uint32_t now = taken & 1;
  id<MTLTexture> scene = scenes[now].scene;
  id<MTLTexture> last_scene = reset ? scene : scenes[now ^ 1].scene;
  id<MTLTexture> depth = scenes[now].depth;
  id<MTLTexture> large = nil;
  if (@available(macOS 14.0, iOS 17.0, *)) {
    if (made->size[0] != width || made->size[1] != height) {
      return false;
    }
    Scaler& s = *made;
    const bool scaler_reset = std::exchange(is_new, false) || reset;
    const uint32_t turn = ++upscaled & 1;
    const MotionConstants motion_constants = {
        constants.world_to_last, constants.held_to_last, constants.new_jitter,
        constants.last_jitter,   constants.held_depth,   upscaled};
    const MTLSize group = MTLSizeMake(8, 8, 1);
    if (scaler_reset) {
      // Nothing has moved yet.
      MTLRenderPassDescriptor* pass =
          [MTLRenderPassDescriptor renderPassDescriptor];
      pass.colorAttachments[0].texture = s.found[turn ^ 1];
      pass.colorAttachments[0].loadAction = MTLLoadActionClear;
      pass.colorAttachments[0].storeAction = MTLStoreActionStore;
      pass.colorAttachments[0].clearColor = MTLClearColorMake(0.0, 0.0, 0.0, 0.0);
      [[command_buffer renderCommandEncoderWithDescriptor:pass] endEncoding];
    }
    id<MTLTexture> last_soft = s.soft[scaler_reset ? turn : turn ^ 1];
    id<MTLComputeCommandEncoder> encoder = [command_buffer computeCommandEncoder];
    encoder.label = @"Motion for MetalFX";
    [encoder setBytes:&motion_constants
               length:sizeof(motion_constants)
              atIndex:0];
    [encoder setComputePipelineState:soften];
    [encoder setTexture:scene atIndex:0];
    [encoder setTexture:s.soft[turn] atIndex:1];
    [encoder dispatchThreads:MTLSizeMake(width, height, 1)
        threadsPerThreadgroup:group];
    [encoder setComputePipelineState:find];
    [encoder setTexture:depth atIndex:0];
    [encoder setTexture:s.soft[turn] atIndex:1];
    [encoder setTexture:last_soft atIndex:2];
    [encoder setTexture:s.found[turn ^ 1] atIndex:3];
    [encoder setTexture:s.found[turn] atIndex:4];
    [encoder dispatchThreads:MTLSizeMake(s.found[turn].width,
                                         s.found[turn].height, 1)
        threadsPerThreadgroup:group];
    [encoder setComputePipelineState:motion];
    [encoder setTexture:scene atIndex:1];
    [encoder setTexture:last_scene atIndex:2];
    [encoder setTexture:s.found[turn] atIndex:3];
    [encoder setTexture:s.motion atIndex:4];
    [encoder setTexture:s.soft[turn] atIndex:5];
    [encoder setTexture:last_soft atIndex:6];
    [encoder setTexture:s.changed atIndex:7];
    [encoder dispatchThreads:MTLSizeMake(width, height, 1)
        threadsPerThreadgroup:group];
    [encoder endEncoding];

    large = s.outputs[upscaled & 3];
    id<MTLFXTemporalScaler> scaler = (id<MTLFXTemporalScaler>)s.scaler;
    scaler.colorTexture = scene;
    scaler.depthTexture = depth;
    scaler.motionTexture = s.motion;
    if (@available(macOS 14.4, iOS 17.4, *)) {
      scaler.reactiveMaskTexture = s.changed;
    }
    scaler.outputTexture = large;
    scaler.inputContentWidth = width;
    scaler.inputContentHeight = height;
    scaler.jitterOffsetX = constants.new_jitter.x;
    scaler.jitterOffsetY = constants.new_jitter.y;
    scaler.reset = scaler_reset;
    [scaler encodeToCommandBuffer:command_buffer];
  }
  if (!large) {
    return false;
  }

  id<MTLComputeCommandEncoder> encoder = [command_buffer computeCommandEncoder];
  encoder.label = @"2D over the enlarged world";
  if (!Split(encoder, surface)) {
    [encoder endEncoding];
    return false;
  }
  [encoder setComputePipelineState:finish];
  [encoder setBytes:&constants length:sizeof(constants) atIndex:0];
  [encoder setTexture:large atIndex:0];
  [encoder setTexture:scenes[now].layer atIndex:1];
  [encoder setTexture:finished atIndex:2];
  [encoder dispatchThreads:MTLSizeMake(output_width, output_height, 1)
      threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
  [encoder endEncoding];
  return true;
#else
  return false;
#endif
}

MetalSceneUpscaler::MetalSceneUpscaler(MTL::Device* device)
    : state_(std::make_unique<State>()) {
  state_->device = [(id<MTLDevice>)device retain];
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

void MetalSceneUpscaler::Forget() {
  state_->has_last = state_->has_scene = false;
}

bool MetalSceneUpscaler::TakeScene(MTL::ComputeCommandEncoder* encoder,
                                   MTL::Texture* surface, uint32_t width,
                                   uint32_t height, bool packed_float,
                                   float color_scale, const Depth& depth,
                                   const View& view) {
  State& state = *state_;
  if (state.failed) {
    return false;
  }
  @autoreleasepool {
    if (!state.CreatePipelines() || !state.SetSize(width, height)) {
      state.failed = true;
      return false;
    }
    // Taken again in one picture, as when the guest starts over on it.
    if (!state.has_scene) {
      state.scenes[++state.taken & 1].has_layer = false;
    }
    state.packed_float = packed_float;
    state.color_scale = color_scale;
    state.has_scene = true;

    const TakeConstants constants = {
        depth.pitch,
        depth.is_float,
        depth.endian,
        packed_float,
        simd_make_float2(float(depth.width) / width,
                         float(depth.height) / height),
        depth.is_reverse,
        color_scale};
    id<MTLComputeCommandEncoder> take = (id<MTLComputeCommandEncoder>)encoder;
    [take setComputePipelineState:state.take];
    [take setTexture:(id<MTLTexture>)surface atIndex:0];
    [take setTexture:state.scenes[state.taken & 1].scene atIndex:1];
    [take setTexture:state.scenes[state.taken & 1].depth atIndex:2];
    [take setBuffer:(id<MTLBuffer>)depth.buffer offset:depth.offset atIndex:0];
    [take setBytes:&constants length:sizeof(constants) atIndex:1];
    [take dispatchThreads:MTLSizeMake(width, height, 1)
        threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
    state.pending_view = view;
  }
  return true;
}

void MetalSceneUpscaler::FinishScene(MTL::CommandBuffer* command_buffer,
                                     MTL::Texture* surface,
                                     uint32_t output_width,
                                     uint32_t output_height) {
  State& state = *state_;
  state.is_enlarged = false;
  if (!state.has_scene) {
    return;
  }
  if (output_width && output_height) {
    @autoreleasepool {
      state.is_enlarged = state.Enlarge((id<MTLCommandBuffer>)command_buffer,
                                        (id<MTLTexture>)surface, output_width,
                                        output_height);
    }
  }
  if (!state.is_enlarged && state.large_width) {
    state.ReleaseLarge();
  }
  state.view = state.pending_view;
  state.has_last = true;
  state.has_scene = false;
}

MTL::Texture* MetalSceneUpscaler::enlarged() const {
  return state_->is_enlarged ? (MTL::Texture*)state_->finished : nullptr;
}

}  // namespace metal
}  // namespace ui
}  // namespace xe
