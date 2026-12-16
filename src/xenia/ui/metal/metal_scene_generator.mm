/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/ui/metal/metal_scene_generator.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <simd/simd.h>

#include "xenia/base/logging.h"
#include "xenia/ui/metal/metal_frame_shaders.h"
#include "xenia/ui/metal/metal_scene_upscaler.h"

namespace xe {
namespace ui {
namespace metal {

namespace {

// A camera that turns more than this between pictures was cut.
constexpr double kMaxTurnCosine = 0.8;

struct TakeConstants {
  uint32_t depth_pitch;
  uint32_t depth_is_float;
  uint32_t depth_endian;
  uint32_t packed_float;
  // Texels of it per pixel.
  simd_float2 depth_scale;
  uint32_t depth_is_reverse;
  // From the surface's colors to those its copy gets.
  float color_scale;
};

struct SceneConstants {
  // From a pixel and the depth there in the new picture to those in the last:
  // of the world, and of what's held.
  simd_float4x4 world_to_last;
  simd_float4x4 held_to_last;
  float held_depth;
  float world_alpha;
  uint32_t packed_float;
  // How far what's in the depths was moved, and how large the enlarged picture
  // is to them.
  simd_float2 last_jitter;
  simd_float2 new_jitter;
  simd_float2 scale;
  float color_scale;
};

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
  // Divided through, as only ratios matter and the halves of these can be far
  // from 1.
  const double scale = 1.0 / std::max(std::abs(matrix.columns[3][3]), 1.0e-30);
  simd_float4x4 result;
  for (int column = 0; column < 4; ++column) {
    result.columns[column] = simd_float(matrix.columns[column] * scale);
  }
  return result;
}

// Where a camera stands.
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

// Between the ways two cameras look.
double CosineOf(const MetalSceneGenerator::View& a, const MetalSceneGenerator::View& b) {
  const double* forward = a.camera + 12;
  const double* other = b.camera + 12;
  return (forward[0] * other[0] + forward[1] * other[1] + forward[2] * other[2]) /
         (LengthOfRow(forward) * LengthOfRow(other));
}

// Whether the lens has other proportions, as after a change of screen shape. A
// zoom keeps them.
bool HasNewShape(const MetalSceneGenerator::View& a, const MetalSceneGenerator::View& b) {
  const double shape = LengthOfRow(a.camera) * LengthOfRow(b.camera + 4);
  const double other = LengthOfRow(b.camera) * LengthOfRow(a.camera + 4);
  return !(std::abs(shape - other) <= 0.005 * other);
}

bool IsCut(double cosine, double moved, double cut_distance) {
  return !(cosine > kMaxTurnCosine) || (cut_distance > 0.0 && moved > cut_distance);
}

SceneConstants GetSceneConstants(const MetalSceneGenerator::View& view,
                                 const MetalSceneGenerator::View& last, uint32_t width,
                                 uint32_t height, bool packed_float) {
  SceneConstants constants = {};
  const simd_double4x4 world = simd_mul(FromRows(last.camera), simd_inverse(FromRows(view.camera)));
  simd_double4x4 held = matrix_identity_double4x4;
  if (view.has_held && last.has_held) {
    held = simd_mul(simd_mul(FromRows(last.held_camera), FromPlace(last.held_place)),
                    simd_mul(simd_inverse(FromPlace(view.held_place)),
                             simd_inverse(FromRows(view.held_camera))));
  }
  // Of clip space until here.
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

}  // namespace

// The textures of one of the last two pictures.
struct MetalSceneGenerator::Scene {
  id<MTLTexture> scene = nil;
  id<MTLTexture> depth = nil;
  // The 2D over it.
  id<MTLTexture> layer = nil;
  // Whether the layer is of this picture.
  bool has_layer = false;

  ~Scene() {
    [scene release];
    [depth release];
    [layer release];
  }
};

struct MetalSceneGenerator::State {
  id<MTLDevice> device = nil;
  id<MTLComputePipelineState> take = nil;
  id<MTLComputePipelineState> take_surface = nil;
  id<MTLComputePipelineState> take_kept = nil;
  id<MTLComputePipelineState> keep = nil;
  id<MTLComputePipelineState> keep_multisampled = nil;
  id<MTLTexture> kept_depth = nil;
  id<MTLComputePipelineState> split = nil;
  id<MTLComputePipelineState> finish = nil;
  bool failed = false;

  uint32_t width = 0;
  uint32_t height = 0;
  bool packed_float = false;
  float color_scale = 1.0f;
  Scene scenes[2];

  std::unique_ptr<MetalSceneUpscaler> upscaler;
  // The finished picture at the enlarged size.
  id<MTLTexture> finished = nil;
  // The number of the last scene that went through the upscaler.
  uint32_t enlarged_taken = 0;
  bool is_enlarged = false;
  uint32_t large_width = 0;
  uint32_t large_height = 0;
  // Enlarges the picture being worked on.
  bool Enlarge(id<MTLCommandBuffer> command_buffer, id<MTLTexture> surface, uint32_t output_width,
               uint32_t output_height);

  uint32_t taken = 0;
  // Of the last picture, and of the scene being worked on.
  View view = {};
  View pending_view = {};
  bool has_last = false;
  bool has_scene = false;

  ~State() {
    ReleaseSized();
    [take release];
    [take_surface release];
    [take_kept release];
    [keep release];
    [keep_multisampled release];
    [kept_depth release];
    [split release];
    [finish release];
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

  // What has the enlarged size, for another or none.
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
    const auto pipeline = [&](NSString* name) -> id<MTLComputePipelineState> {
      return [MetalFrameShaders::Get(device, name) retain];
    };
    take = pipeline(@"xe_scene_take");
    take_surface = pipeline(@"xe_scene_take_surface");
    take_kept = pipeline(@"xe_scene_take_kept");
    keep = pipeline(@"xe_scene_keep");
    keep_multisampled = pipeline(@"xe_scene_keep_multisampled");
    split = pipeline(@"xe_scene_2d");
    finish = pipeline(@"xe_scene_finish");
    if (!take || !take_surface || !take_kept || !keep || !keep_multisampled || !split || !finish) {
      XELOGE("Scene generator: no pipelines");
      return false;
    }
    return true;
  }

  id<MTLTexture> CreateTexture(MTLPixelFormat format) {
    return CreateTexture(format, width, height);
  }
  id<MTLTexture> CreateTexture(MTLPixelFormat format, uint32_t texture_width,
                               uint32_t texture_height) {
    MTLTextureDescriptor* descriptor =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format
                                                           width:texture_width
                                                          height:texture_height
                                                       mipmapped:NO];
    descriptor.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
    descriptor.storageMode = MTLStorageModePrivate;
    return [device newTextureWithDescriptor:descriptor];
  }

  // The 2D over the picture being worked on, into its layer.
  bool Split(id<MTLComputeCommandEncoder> encoder, id<MTLTexture> surface) {
    Scene& scene = scenes[taken & 1];
    if (!scene.layer && !(scene.layer = CreateTexture(MTLPixelFormatRGBA16Float))) {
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

  bool SetSize(uint32_t new_width, uint32_t new_height) {
    if (width == new_width && height == new_height) {
      return true;
    }
    ReleaseSized();
    width = new_width;
    height = new_height;
    for (Scene& scene : scenes) {
      scene.scene = CreateTexture(MTLPixelFormatRGB10A2Unorm);
      scene.depth = CreateTexture(MTLPixelFormatR32Float);
      if (!scene.scene || !scene.depth) {
        XELOGE("Scene generator: no memory for {}x{}", width, height);
        ReleaseSized();
        return false;
      }
    }
    XELOGI("Scene generator: ready for {}x{}", width, height);
    return true;
  }
};

bool MetalSceneGenerator::State::Enlarge(id<MTLCommandBuffer> command_buffer,
                                         id<MTLTexture> surface, uint32_t output_width,
                                         uint32_t output_height) {
  if (!MetalSceneUpscaler::IsSupported(device)) {
    return false;
  }
  MetalSceneUpscaler::LimitSize(device, width, height, output_width, output_height);
  if (output_width == width && output_height == height) {
    return false;
  }
  if (!upscaler) {
    upscaler = std::make_unique<MetalSceneUpscaler>(device);
  }
  if (!upscaler->Prepare(width, height, output_width, output_height)) {
    return false;
  }
  if (output_width != large_width || output_height != large_height) {
    ReleaseLarge();
    large_width = output_width;
    large_height = output_height;
    finished = CreateTexture(MTLPixelFormatRGB10A2Unorm, output_width, output_height);
  }
  if (!finished) {
    return false;
  }
  // What the upscaler remembers is of the last picture it was given.
  const bool has_missed = std::exchange(enlarged_taken, taken) + 1 != taken;
  const bool reset = !has_last || has_missed || HasNewShape(pending_view, view) ||
                     IsCut(CosineOf(pending_view, view),
                           simd_distance(EyeOf(pending_view.camera), EyeOf(view.camera)),
                           pending_view.cut_distance);
  SceneConstants constants =
      GetSceneConstants(pending_view, reset ? pending_view : view, width, height, packed_float);
  constants.scale = simd_make_float2(float(output_width) / width, float(output_height) / height);
  const uint32_t now = taken & 1;
  id<MTLTexture> large = upscaler->Upscale(
      command_buffer, {scenes[now].scene, reset ? scenes[now].scene : scenes[now ^ 1].scene,
                       scenes[now].depth, constants.world_to_last, constants.held_to_last,
                       constants.held_depth, constants.new_jitter, constants.last_jitter, reset});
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
}

MetalSceneGenerator::MetalSceneGenerator(MTL::Device* device) : state_(std::make_unique<State>()) {
  state_->device = [(id<MTLDevice>)device retain];
}

MetalSceneGenerator::~MetalSceneGenerator() = default;

void MetalSceneGenerator::Forget() { state_->has_last = state_->has_scene = false; }

void MetalSceneGenerator::KeepDepth(MTL::ComputeCommandEncoder* encoder, MTL::Texture* surface,
                                    bool is_float, uint32_t left, uint32_t top, uint32_t width,
                                    uint32_t height) {
  State& state = *state_;
  if (state.failed || left >= width || top >= height) {
    return;
  }
  @autoreleasepool {
    if (!state.CreatePipelines()) {
      state.failed = true;
      return;
    }
    if (state.kept_depth.width != width || state.kept_depth.height != height) {
      [state.kept_depth release];
      MTLTextureDescriptor* const descriptor =
          [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR32Float
                                                             width:width
                                                            height:height
                                                         mipmapped:NO];
      descriptor.storageMode = MTLStorageModePrivate;
      descriptor.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
      state.kept_depth = [state.device newTextureWithDescriptor:descriptor];
    }
    id<MTLTexture> depth = (id<MTLTexture>)surface;
    struct {
      simd_uint2 corner;
      // A floating point depth goes to 2 and is at half of it in the texture.
      float scale;
    } constants = {simd_make_uint2(left, top), is_float ? 2.0f : 1.0f};
    id<MTLComputeCommandEncoder> keep = (id<MTLComputeCommandEncoder>)encoder;
    [keep setComputePipelineState:depth.sampleCount > 1 ? state.keep_multisampled : state.keep];
    [keep setTexture:depth atIndex:0];
    [keep setTexture:state.kept_depth atIndex:1];
    [keep setBytes:&constants length:sizeof(constants) atIndex:0];
    [keep dispatchThreads:MTLSizeMake(std::min<NSUInteger>(depth.width, width - left),
                                      std::min<NSUInteger>(depth.height, height - top), 1)
        threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
  }
}

bool MetalSceneGenerator::TakeScene(MTL::ComputeCommandEncoder* encoder, MTL::Texture* surface,
                                    uint32_t width, uint32_t height, bool packed_float,
                                    float color_scale, const Depth& depth, const View& view) {
  State& state = *state_;
  if (state.failed || (depth.is_kept && (state.kept_depth.width < depth.width ||
                                         state.kept_depth.height < depth.height))) {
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
        simd_make_float2(float(depth.width) / width, float(depth.height) / height),
        depth.is_reverse,
        color_scale};
    id<MTLComputeCommandEncoder> take = (id<MTLComputeCommandEncoder>)encoder;
    [take setComputePipelineState:depth.is_kept   ? state.take_kept
                                  : depth.texture ? state.take_surface
                                                  : state.take];
    [take setTexture:(id<MTLTexture>)surface atIndex:0];
    [take setTexture:state.scenes[state.taken & 1].scene atIndex:1];
    [take setTexture:state.scenes[state.taken & 1].depth atIndex:2];
    if (depth.is_kept) {
      [take setTexture:state.kept_depth atIndex:3];
    } else if (depth.texture) {
      [take setTexture:(id<MTLTexture>)depth.texture atIndex:3];
    } else {
      [take setBuffer:(id<MTLBuffer>)depth.buffer offset:depth.offset atIndex:0];
    }
    [take setBytes:&constants length:sizeof(constants) atIndex:1];
    [take dispatchThreads:MTLSizeMake(width, height, 1)
        threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
    state.pending_view = view;
  }
  return true;
}

void MetalSceneGenerator::FinishScene(MTL::CommandBuffer* command_buffer, MTL::Texture* surface,
                                      uint32_t output_width, uint32_t output_height) {
  State& state = *state_;
  state.is_enlarged = false;
  if (!state.has_scene) {
    return;
  }
  if (output_width && output_height) {
    @autoreleasepool {
      state.is_enlarged = state.Enlarge((id<MTLCommandBuffer>)command_buffer,
                                        (id<MTLTexture>)surface, output_width, output_height);
    }
  }
  if (!state.is_enlarged && state.large_width) {
    state.ReleaseLarge();
  }
  state.view = state.pending_view;
  state.has_last = true;
  state.has_scene = false;
}

MTL::Texture* MetalSceneGenerator::enlarged() const {
  return state_->is_enlarged ? reinterpret_cast<MTL::Texture*>(state_->finished) : nullptr;
}

}  // namespace metal
}  // namespace ui
}  // namespace xe
