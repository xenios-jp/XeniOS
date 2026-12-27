/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */
#include "xenia/gpu/metal/metal_frame_effects.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <string_view>
#include <thread>

#include "xenia/base/logging.h"
#include "xenia/base/math.h"
#include "xenia/gpu/metal/metal_command_processor.h"
#include "xenia/gpu/metal/metal_texture_cache.h"
#include "xenia/gpu/registers.h"
#include "xenia/gpu/scene_matrix.h"

namespace xe {
namespace gpu {
namespace metal {

namespace {

// Before what's in the patch file. Frame is MetalFrameEffects::Constants.
constexpr char kPrelude[] = R"(
#include <metal_stdlib>
using namespace metal;

struct Frame {
  float4x4 view;         // world to view: x right, y up, z towards the camera
  float4 eye;            // in the world
  float4 scale;
  float2 size;           // of the picture
  float2 distance;
  uint index;            // of the frame
  float held_depth;      // depth from which on it's what's held, such as a gun
  float held_distance;
  float depth_target_scale;  // "depth_target" times this is as "depth"
  float2 texture_size;   // of the first texture the step writes
  float4 constants[16];  // the title's
};

static inline bool frame_is_held(constant Frame& frame, float depth) {
  return frame.held_depth > 0.0f && depth >= frame.held_depth;
}
// How far in front of the camera a depth is, 0 for the sky.
static inline float frame_distance(constant Frame& frame, float depth) {
  if (frame_is_held(frame, depth)) {
    return frame.held_distance / depth;
  }
  float from_far = (depth - frame.distance.x) * sign(frame.distance.y);
  return from_far > 1.0e-7f ? abs(frame.distance.y) / from_far : 0.0f;
}
// From a place in the picture, 0 to 1 from the top left, to the view.
static inline float3 frame_to_view(constant Frame& frame, float2 at, float distance) {
  float2 screen = float2(at.x * 2.0f - 1.0f, 1.0f - at.y * 2.0f);
  return float3((screen - frame.scale.zw) / frame.scale.xy, -1.0f) * distance;
}
static inline float2 frame_from_view(constant Frame& frame, float3 view) {
  float2 screen = view.xy / -view.z * frame.scale.xy + frame.scale.zw;
  return float2(screen.x * 0.5f + 0.5f, 0.5f - screen.y * 0.5f);
}
// The console's 8-bit gamma.
static inline float3 gamma_to_linear(float3 gamma) {
  float3 c = gamma * 255.0f;
  return select(select(select(c * 8.0f - 1024.0f, c * 4.0f - 256.0f, c < 192.0f),
                       c * 2.0f - 64.0f, c < 96.0f), c, c < 64.0f) / 1023.0f;
}
static inline float3 linear_to_gamma(float3 linear) {
  float3 c = saturate(linear) * 1023.0f;
  return select(select(select((c + 1024.0f) / 8.0f, (c + 256.0f) / 4.0f, c < 512.0f),
                       (c + 64.0f) / 2.0f, c < 128.0f), c, c < 64.0f) / 255.0f;
}

struct FrameEffectsVertex {
  float4 position [[position]];
};
vertex FrameEffectsVertex frame_effects_screen(uint index [[vertex_id]]) {
  return {float4(index == 1 ? 3.0f : -1.0f, index == 2 ? 3.0f : -1.0f, 0.0f, 1.0f)};
}
)";

MTL::PixelFormat GetFormat(std::string_view name) {
  static constexpr std::pair<std::string_view, MTL::PixelFormat> kFormats[] = {
      {"r8", MTL::PixelFormatR8Unorm},
      {"rg8", MTL::PixelFormatRG8Unorm},
      {"rgba8", MTL::PixelFormatRGBA8Unorm},
      {"rgb10a2", MTL::PixelFormatRGB10A2Unorm},
      {"rg11b10f", MTL::PixelFormatRG11B10Float},
      {"r16f", MTL::PixelFormatR16Float},
      {"rg16f", MTL::PixelFormatRG16Float},
      {"rgba16f", MTL::PixelFormatRGBA16Float},
      {"r32f", MTL::PixelFormatR32Float},
      {"r32u", MTL::PixelFormatR32Uint}};
  const auto* const entry = std::ranges::find(
      kFormats, name, &std::pair<std::string_view, MTL::PixelFormat>::first);
  return entry != std::end(kFormats) ? entry->second : MTL::PixelFormatInvalid;
}

NS::String* ToString(const std::string& text) {
  return NS::String::string(text.c_str(), NS::UTF8StringEncoding);
}

}  // namespace

// The compiled steps, made on a thread of its own.
struct MetalFrameEffects::Library {
  std::atomic<bool> is_ready = false;
  NS::SharedPtr<MTL::Function> screen;
  NS::SharedPtr<MTL::DepthStencilState> no_depth;
  // Of each step, one or the other.
  std::vector<NS::SharedPtr<MTL::ComputePipelineState>> kernels;
  std::vector<NS::SharedPtr<MTL::Function>> fragments;
  struct Draw {
    const MTL::Function* fragment;
    MetalRenderTargetCache::PassFormats formats;
    NS::SharedPtr<MTL::RenderPipelineState> pipeline;
  };
  // Only used by the command processor.
  std::vector<Draw> draws;

  void Make(MTL::Device* device, const std::string& source,
            const std::vector<FrameEffects::Step>& steps) {
    const auto pool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
    NS::Error* error = nullptr;
    const auto library =
        NS::TransferPtr(device->newLibrary(ToString(source), nullptr, &error));
    if (!library) {
      XELOGE("Effects: {}", error->localizedDescription()->utf8String());
      return;
    }
    bool is_complete = true;
    const auto get = [&](const std::string& name) {
      auto function = NS::TransferPtr(library->newFunction(ToString(name)));
      if (!function) {
        XELOGE("Effects: there's no {}", name);
        is_complete = false;
      }
      return function;
    };
    const auto get_kernel = [&](const std::string& name) {
      NS::SharedPtr<MTL::ComputePipelineState> pipeline;
      if (const auto function = get(name)) {
        pipeline = NS::TransferPtr(
            device->newComputePipelineState(function.get(), &error));
        if (!pipeline) {
          XELOGE("Effects: {}: {}", name,
                 error->localizedDescription()->utf8String());
          is_complete = false;
        }
      }
      return pipeline;
    };
    screen = get("frame_effects_screen");
    no_depth = NS::TransferPtr(device->newDepthStencilState(
        NS::TransferPtr(MTL::DepthStencilDescriptor::alloc()->init()).get()));
    kernels.resize(steps.size());
    fragments.resize(steps.size());
    for (size_t i = 0; i < steps.size(); ++i) {
      if (steps[i].is_draw) {
        fragments[i] = get(steps[i].function);
      } else {
        kernels[i] = get_kernel(steps[i].function);
      }
    }
    if (is_complete) {
      XELOGI("Effects: {} steps ready", steps.size());
      is_ready.store(true, std::memory_order_release);
    }
  }
};

MetalFrameEffects::MetalFrameEffects(MTL::Device* device, FrameEffects effects,
                                     const SceneInfo& scene)
    : device_(device),
      effects_(std::move(effects)),
      scene_(scene),
      library_(std::make_shared<Library>()),
      sources_(effects_.pictures.size()),
      shared_(effects_.replaces.size() + 1),
      replaced_(effects_.replaces.size()) {
  // In the order of GetTexture.
  std::vector<std::string_view> names;
  for (const FrameEffects::Picture& picture : effects_.pictures) {
    names.push_back(picture.name);
  }
  for (const FrameEffects::Texture& texture : effects_.textures) {
    if (GetFormat(texture.format) == MTL::PixelFormatInvalid) {
      XELOGE("Effects: texture {} has the format \"{}\"", texture.name,
             texture.format);
      return;
    }
    if (texture.name == effects_.hdr) {
      hdr_slot_ = names.size();
    }
    for (size_t i = 0; i < replaced_.size(); ++i) {
      if (texture.cube && effects_.replaces[i].texture == texture.name) {
        replaced_[i].slot = names.size();
      }
    }
    names.push_back(texture.name);
  }
  for (const FrameEffects::Replace& replace : effects_.replaces) {
    names.push_back(replace.title);
  }
  names.insert(names.end(), {"ramp", "color0", "color1", "color2", "color3",
                             "depth_target"});
  for (const FrameEffects::Step& info : effects_.steps) {
    Step& step = steps_.emplace_back(&info);
    step.picture = int(std::ranges::find(names, info.picture) - names.begin());
    for (const auto* const list : {&info.reads, &info.writes}) {
      for (const std::string& name : *list) {
        const auto found = std::ranges::find(names, name);
        if (found == names.end()) {
          XELOGE("Effects: there's no {}", name);
        }
        uses_ramp_ |= name == "ramp";
        step.slots.push_back(size_t(found - names.begin()));
      }
    }
  }
  std::thread([library = library_, device = NS::RetainPtr(device),
               source = std::string(kPrelude) + effects_.source,
               steps = effects_.steps]() {
    library->Make(device.get(), source, steps);
  }).detach();
}

void MetalFrameEffects::AddDue(int picture, FrameEffects::Step::When when) {
  if (!has_view_ || !library_->is_ready.load(std::memory_order_acquire)) {
    return;
  }
  for (const Step& step : steps_) {
    const std::vector<uint32_t>& replaces = step.info->replaces;
    if (step.picture == picture && step.info->when == when &&
        (!step.info->is_hdr || wants_hdr_) &&
        (replaces.empty() ||
         std::ranges::any_of(replaces, [&](uint32_t replace) {
           return replaced_[replace].seen + 1 >= frame_;
         }))) {
      due_.push_back(&step);
    }
  }
}

void MetalFrameEffects::FindCamera(const RegisterFile& regs) {
  if (!regs.Get<reg::RB_DEPTHCONTROL>().z_enable) {
    return;
  }
  Camera camera;
  if (!camera.Read(regs) || camera.width < 160 || camera.height < 160) {
    return;
  }
  // A title can draw smaller views of its world first, such as a reflection.
  if (has_camera_ && !has_views_ &&
      (camera.width <= camera_.width || camera.height <= camera_.height)) {
    return;
  }
  const float* const constants = reinterpret_cast<const float*>(
      &regs.values[XE_GPU_REG_SHADER_CONSTANT_000_X +
                   scene_.camera.constant * 4]);
  double a, b;
  scene_matrix::Read4x4(constants, scene_.camera.columns, camera.rows);
  if (scene_matrix::IsPerspective(camera.rows, a, b) &&
      std::abs(scene_matrix::GetNearPlane(a, b) - scene_.near_plane) <
          scene_.near_plane * 0.01) {
    camera_ = camera;
    has_camera_ = true;
  }
}

bool MetalFrameEffects::Matches(const RegisterFile& regs,
                                size_t picture) const {
  const FrameEffects::Picture& wanted = effects_.pictures[picture];
  const auto control = regs.Get<reg::RB_COPY_CONTROL>();
  if (control.copy_src_select != wanted.source ||
      control.copy_command == xenos::CopyCommand::kNull) {
    return false;
  }
  const auto pitch = regs.Get<reg::RB_COPY_DEST_PITCH>();
  if (wanted.divisor > 1) {
    if (!has_view_) {
      return false;
    }
    // Their memory can be up to a tile larger.
    const uint32_t width = views_[view_index_].width / wanted.divisor;
    const uint32_t height = views_[view_index_].height / wanted.divisor;
    return pitch.copy_dest_pitch >= width &&
           pitch.copy_dest_pitch < width + 64 &&
           pitch.copy_dest_height >= height &&
           pitch.copy_dest_height < height + 64;
  }
  if (picture) {
    return pitch.copy_dest_pitch == sources_[0].pitch &&
           pitch.copy_dest_height == sources_[0].height;
  }
  // The depth of the world the camera has been seen of.
  return has_camera_ &&
         xe::align(uint32_t(pitch.copy_dest_pitch), uint32_t(32)) ==
             xe::align(camera_.width, uint32_t(32)) &&
         pitch.copy_dest_height >= camera_.height;
}

bool MetalFrameEffects::OnCopy(const RegisterFile& regs) {
  const uint32_t address = regs[XE_GPU_REG_RB_COPY_DEST_BASE] & 0x1FFFFFFF;
  if (after_ >= 0 &&
      regs.Get<reg::RB_COPY_CONTROL>().copy_src_select ==
          effects_.pictures[after_].source &&
      address == sources_[after_].address) {
    // Another strip of it.
    return false;
  }
  OnSwapDue();
  const size_t next = size_t(current_ + 1);
  int picture = -1;
  if (current_ >= 0 && next < effects_.pictures.size()) {
    if (Matches(regs, next)) {
      picture = int(next);
    } else if (current_ > 0 && Matches(regs, size_t(current_))) {
      // The title copies it once more, with more in it.
      picture = current_;
    } else if (effects_.pictures[next].follows) {
      // These weren't the copies that are looked for.
      current_ = -1;
      has_view_ = false;
      due_.clear();
    }
  }
  if (picture < 0 && Matches(regs, 0)) {
    // Of another view, if there has been one.
    if (has_view_) {
      ++view_index_;
    }
    picture = 0;
  }
  if (picture < 0) {
    return !due_.empty();
  }
  // Within a view only the current picture can be copied again.
  const bool is_first = !picture || picture != current_;
  current_ = after_ = picture;
  const auto info = regs.Get<reg::RB_COPY_DEST_INFO>();
  const auto pitch = regs.Get<reg::RB_COPY_DEST_PITCH>();
  Source& source = sources_[picture];
  source.address = address;
  source.pitch = pitch.copy_dest_pitch;
  source.height = pitch.copy_dest_height;
  source.endianness = xenos::Endian(uint32_t(info.copy_dest_endian) & 3);
  source.is_wanted = std::ranges::any_of(steps_, [&](const Step& step) {
    return (!step.info->is_hdr || wants_hdr_) && Reads(step, size_t(picture));
  });
  if (effects_.pictures[picture].source == FrameEffects::Picture::kDepth) {
    source.format = regs.Get<reg::RB_DEPTH_INFO>().depth_format ==
                            xenos::DepthRenderTargetFormat::kD24FS8
                        ? xenos::TextureFormat::k_24_8_FLOAT
                        : xenos::TextureFormat::k_24_8;
    source.is_swapped = false;
  } else {
    source.format = xenos::TextureFormat(info.copy_dest_format);
    source.is_swapped = info.copy_dest_swap;
  }
  if (!picture) {
    has_view_ = view_index_ < views_.size() && SetUpView();
    if (!has_view_) {
      // Steps of the view before can still be due.
      due_.clear();
    }
  }
  if (is_first) {
    AddDue(picture, FrameEffects::Step::When::kBefore);
  }
  if (!due_.empty()) {
    return true;
  }
  for (Source& other : sources_) {
    // The title puts this where another was.
    if (&other != &source && other.address == address) {
      other.is_wanted = false;
    }
  }
  return false;
}

NS::SharedPtr<MTL::Texture> MetalFrameEffects::NewTexture(
    const std::string& name, MTL::PixelFormat format, uint32_t width,
    uint32_t height, bool is_cube) const {
  const auto descriptor =
      NS::TransferPtr(MTL::TextureDescriptor::alloc()->init());
  descriptor->setTextureType(is_cube ? MTL::TextureTypeCube
                                     : MTL::TextureType2D);
  descriptor->setPixelFormat(format);
  descriptor->setWidth(width);
  descriptor->setHeight(height);
  descriptor->setStorageMode(MTL::StorageModePrivate);
  descriptor->setUsage(MTL::TextureUsageShaderRead |
                       MTL::TextureUsageShaderWrite |
                       MTL::TextureUsageRenderTarget);
  auto texture = NS::TransferPtr(device_->newTexture(descriptor.get()));
  if (texture) {
    texture->setLabel(ToString(name));
  }
  return texture;
}

bool MetalFrameEffects::SetUpView() {
  View& view = views_[view_index_];
  double m[16], a, b;
  std::copy_n(camera_.rows, 16, m);
  camera_.Apply(m);
  if (!scene_matrix::GetDepth(m, a, b)) {
    return false;
  }
  if (view.width != camera_.width || view.height != camera_.height) {
    view = {};
    view.width = camera_.width;
    view.height = camera_.height;
    view.textures.resize(effects_.pictures.size());
    for (const FrameEffects::Texture& texture : effects_.textures) {
      const auto size = [&texture](uint32_t of) {
        return texture.cube
                   ? texture.cube
                   : std::max(uint32_t(std::ceil(of * texture.scale)), 1u);
      };
      view.textures.push_back(
          NewTexture(texture.name, GetFormat(texture.format), size(view.width),
                     size(view.height), texture.cube != 0));
    }
    view.needs_clear = true;
  }

  Constants& constants = view.constants;
  const auto row = [&m](int i) {
    return simd_make_double3(m[i * 4], m[i * 4 + 1], m[i * 4 + 2]);
  };
  const double w = simd_length(row(3));
  // Where x, y and w are 0.
  const simd_double3 eye =
      simd_mul(simd_inverse(simd_matrix_from_rows(row(0), row(1), row(3))),
               simd_make_double3(-m[3], -m[7], -m[15]));
  simd_float4 view_rows[4] = {{}, {}, {}, {0.0f, 0.0f, 0.0f, 1.0f}};
  for (int i = 0; i < 3; ++i) {
    simd_double3 axis = -row(3) / w;
    if (i < 2) {
      const double middle = simd_dot(row(i), row(3)) / (w * w);
      const simd_double3 across = row(i) - middle * row(3);
      const double length = simd_length(across);
      axis = across / length;
      constants.scale[i] = float(length / w);
      constants.scale[2 + i] = float(middle);
    }
    view_rows[i] = simd_float(simd_make_double4(axis, -simd_dot(axis, eye)));
  }
  constants.view = simd_matrix_from_rows(view_rows[0], view_rows[1],
                                         view_rows[2], view_rows[3]);
  constants.eye = simd_make_float4(simd_float(eye), 1.0f);
  constants.size = simd_make_float2(float(view.width), float(view.height));
  constants.distance = simd_make_float2(float(a), float(b / w));
  constants.index = frame_;
  constants.held_depth = scene_.held_depth;
  constants.held_distance = scene_.held_near_plane > 0.0f
                                ? scene_.held_near_plane
                                : float(std::abs(b / w));
  view.has_constants = false;
  return true;
}

MTL::Texture* MetalFrameEffects::GetTexture(
    size_t slot, MTL::Texture* const* targets) const {
  const auto& own = views_[view_index_].textures;
  if (slot < own.size()) {
    return own[slot].get();
  }
  slot -= own.size();
  if (slot < shared_.size()) {
    return shared_[slot].get();
  }
  slot -= shared_.size();
  return targets && slot < 5 ? targets[slot] : nullptr;
}

void MetalFrameEffects::Run(MetalCommandProcessor& command_processor) {
  View& view = views_[view_index_];
  // What the title draws later, such as the sky, can have its own.
  if (!std::exchange(view.has_constants, true)) {
    for (size_t i = 0; i < effects_.constants.size(); ++i) {
      std::memcpy(&view.constants.constants[i],
                  &command_processor.register_file_
                       ->values[XE_GPU_REG_SHADER_CONSTANT_000_X +
                                effects_.constants[i] * 4],
                  sizeof(view.constants.constants[i]));
    }
  }
  if (std::exchange(view.needs_clear, false)) {
    command_processor.EndRenderEncoder();
    auto* const command_buffer = command_processor.EnsureCommandBuffer();
    for (const auto& texture : view.textures) {
      const NS::UInteger faces =
          !texture                                         ? 0
          : texture->textureType() == MTL::TextureTypeCube ? 6
                                                           : 1;
      for (NS::UInteger face = 0; face < faces; ++face) {
        auto* const pass = MTL::RenderPassDescriptor::renderPassDescriptor();
        auto* const color = pass->colorAttachments()->object(0);
        color->setTexture(texture.get());
        color->setSlice(face);
        color->setLoadAction(MTL::LoadActionClear);
        color->setClearColor(MTL::ClearColor(0.0, 0.0, 0.0, 0.0));
        color->setStoreAction(MTL::StoreActionStore);
        command_buffer->renderCommandEncoder(pass)->endEncoding();
      }
    }
  }
  while (!due_.empty()) {
    command_processor.render_target_cache_->MakeCurrentContents();
    const Step& step = *due_.front();
    // A draw only needs those it reads, and may still go into the title's pass.
    for (size_t i = 0; i < sources_.size(); ++i) {
      if (sources_[i].is_wanted && (!step.info->is_draw || Reads(step, i))) {
        CopyPicture(command_processor, i);
      }
    }
    if (step.info->is_draw) {
      due_.erase(due_.begin());
      EncodeDraw(command_processor, step);
    } else {
      EncodeKernels(command_processor);
    }
  }
}

// The title may put something else there before the steps read it.
void MetalFrameEffects::CopyPicture(MetalCommandProcessor& command_processor,
                                    size_t index) {
  Source& source = sources_[index];
  source.is_wanted = false;
  View& view = views_[view_index_];
  const uint32_t divisor = effects_.pictures[index].divisor;
  const uint32_t width = std::max(view.width / divisor, 1u);
  const uint32_t height = std::max(view.height / divisor, 1u);
  xenos::xe_gpu_texture_fetch_t fetch = {};
  fetch.type = xenos::FetchConstantType::kTexture;
  fetch.dimension = xenos::DataDimension::k2DOrStacked;
  fetch.tiled = true;
  fetch.base_address = source.address >> 12;
  fetch.pitch = xe::align(source.pitch, 32u) >> 5;
  fetch.format = source.format;
  fetch.endianness = source.endianness;
  fetch.size_2d.width = width - 1;
  fetch.size_2d.height = height - 1;
  command_processor.EndRenderEncoder();
  auto* const command_buffer = command_processor.EnsureCommandBuffer();
  const auto* const read =
      command_processor.texture_cache_->RequestTexture(fetch);
  if (!read) {
    return;
  }
  const MTL::Texture* const picture = read->metal_texture();
  NS::SharedPtr<MTL::Texture>& texture = view.textures[index];
  if (!texture || texture->pixelFormat() != picture->pixelFormat() ||
      (texture->swizzle().red == MTL::TextureSwizzleBlue) !=
          source.is_swapped) {
    MTL::TextureDescriptor* const descriptor =
        MTL::TextureDescriptor::texture2DDescriptor(picture->pixelFormat(),
                                                    width, height, false);
    descriptor->setStorageMode(MTL::StorageModePrivate);
    if (source.is_swapped) {
      descriptor->setSwizzle({MTL::TextureSwizzleBlue, MTL::TextureSwizzleGreen,
                              MTL::TextureSwizzleRed,
                              MTL::TextureSwizzleAlpha});
    }
    texture = NS::TransferPtr(device_->newTexture(descriptor));
    if (!texture) {
      return;
    }
    texture->setLabel(ToString(effects_.pictures[index].name));
  }
  auto* const encoder =
      command_processor.NewBlitEncoder(command_buffer, MetalWork::kEffects);
  encoder->copyFromTexture(picture, 0, 0, MTL::Origin(0, 0, 0),
                           MTL::Size(width, height, 1), texture.get(), 0, 0,
                           MTL::Origin(0, 0, 0));
  encoder->endEncoding();
}

void MetalFrameEffects::EncodeKernels(
    MetalCommandProcessor& command_processor) {
  // The title's targets as the last draw left them, and the depth after them.
  const auto& cache = *command_processor.render_target_cache_;
  MTL::Texture* targets[5] = {};
  for (uint32_t i = 0; i < 4; ++i) {
    if (const auto* const target = cache.GetColorRenderTarget(i)) {
      targets[i] = target->texture();
    }
  }
  View& view = views_[view_index_];
  view.constants.depth_target_scale = 1.0f;
  if (const auto* const depth = cache.GetDepthRenderTarget()) {
    if (depth->texture()->textureType() == MTL::TextureType2D) {
      targets[4] = depth->texture();
    }
    // 20e4 depth is kept as 0 to 0.5.
    if (depth->key().GetDepthFormat() ==
        xenos::DepthRenderTargetFormat::kD24FS8) {
      view.constants.depth_target_scale = 2.0f;
    }
  }

  command_processor.EndRenderEncoder();
  auto* const command_buffer = command_processor.EnsureCommandBuffer();
  auto* const encoder =
      command_processor.NewComputeEncoder(command_buffer, MetalWork::kEffects);
  while (!due_.empty() && !due_.front()->info->is_draw) {
    const Step& step = *due_.front();
    due_.erase(due_.begin());
    const size_t reads = step.info->reads.size();
    MTL::Texture* first = nullptr;
    bool is_complete = true;
    for (size_t i = 0; i < step.slots.size(); ++i) {
      MTL::Texture* const texture = GetTexture(step.slots[i], targets);
      is_complete &= texture != nullptr;
      encoder->setTexture(texture, i);
      if (i == reads) {
        first = texture;
      }
    }
    if (!first || !is_complete) {
      continue;
    }
    view.constants.texture_size =
        simd_make_float2(float(first->width()), float(first->height()));
    encoder->setComputePipelineState(
        library_->kernels[step.info - effects_.steps.data()].get());
    encoder->setBytes(&view.constants, sizeof(view.constants), 0);
    const uint32_t group = step.info->group;
    // A cube's faces are z.
    MTL::Size size(first->width(), first->height(),
                   first->textureType() == MTL::TextureTypeCube ? 6 : 1);
    if (group) {
      size.width = (size.width + group - 1) / group;
      size.height = (size.height + group - 1) / group;
      encoder->dispatchThreadgroups(size, MTL::Size(group, group, 1));
    } else {
      encoder->dispatchThreads(size, MTL::Size(8, 8, 1));
    }
    if (step.Writes(hdr_slot_)) {
      has_hdr_ = !view_index_;
    }
    // Draws of other views would need theirs: only one view is replaced.
    for (Replaced& replaced : replaced_) {
      if (!view_index_ && !has_views_ && step.Writes(replaced.slot)) {
        replaced.texture = view.textures[replaced.slot];
        replaced.written = frame_;
        ++replace_generation_;
      }
    }
  }
  encoder->endEncoding();
}

void MetalFrameEffects::EncodeDraw(MetalCommandProcessor& command_processor,
                                   const Step& step) {
  auto& cache = *command_processor.render_target_cache_;
  const auto* const first = cache.GetColorRenderTarget(0);
  if (!first || !first->texture() ||
      first->key().base_tiles !=
          command_processor.register_file_->Get<reg::RB_COLOR_INFO>()
              .color_base ||
      std::ranges::any_of(step.slots, [this](size_t slot) {
        return !GetTexture(slot, nullptr);
      })) {
    return;
  }
  // In the title's own pass if it's still open, so the GPU doesn't have to
  // store and load the targets for it.
  MTL::RenderCommandEncoder* encoder =
      command_processor.current_render_encoder_;
  const bool reuse =
      encoder && !cache.pass_takes_only_resolves() &&
      cache.pass_textures().color[0] == first->texture();
  MTL::RenderPassDescriptor* pass = nullptr;
  auto formats = cache.pass_formats();
  if (!reuse) {
    command_processor.EndRenderEncoder();
    pass = MTL::RenderPassDescriptor::renderPassDescriptor();
    MetalRenderTargetCache::RenderPassTextures textures;
    for (uint32_t i = 0; i < 4; ++i) {
      const auto* const target = cache.GetColorRenderTarget(i);
      if (target && target->texture()) {
        textures.color[i] = target->texture();
        auto* const attachment = pass->colorAttachments()->object(i);
        attachment->setTexture(textures.color[i]);
        attachment->setLoadAction(MTL::LoadActionLoad);
        attachment->setStoreAction(MTL::StoreActionStore);
      }
    }
    formats = MetalRenderTargetCache::PassFormats(textures);
  }
  if (formats.sample_count != 1) {
    return;
  }
  const MTL::Function* const fragment =
      library_->fragments[step.info - effects_.steps.data()].get();
  auto draw =
      std::ranges::find_if(library_->draws, [&](const Library::Draw& made) {
        return made.fragment == fragment && made.formats == formats;
      });
  if (draw == library_->draws.end()) {
    const auto descriptor =
        NS::TransferPtr(MTL::RenderPipelineDescriptor::alloc()->init());
    descriptor->setVertexFunction(library_->screen.get());
    descriptor->setFragmentFunction(fragment);
    for (uint32_t i = 0; i < 4; ++i) {
      descriptor->colorAttachments()->object(i)->setPixelFormat(
          formats.color[i]);
    }
    descriptor->setDepthAttachmentPixelFormat(formats.depth);
    descriptor->setStencilAttachmentPixelFormat(formats.stencil);
    NS::Error* error = nullptr;
    draw = library_->draws.insert(
        draw, {fragment, formats,
               NS::TransferPtr(
                   device_->newRenderPipelineState(descriptor.get(), &error))});
    if (!draw->pipeline) {
      XELOGE("Effects: {}: {}", step.info->function,
             error->localizedDescription()->utf8String());
    }
  }
  if (!draw->pipeline) {
    return;
  }
  if (reuse) {
    // The encode thread may still be encoding the title's draws into it.
    command_processor.DrainEncodeQueue();
  } else {
    encoder = command_processor.NewRenderEncoder(
        command_processor.EnsureCommandBuffer(), pass, MetalWork::kEffects);
  }
  for (size_t i = 0; i < step.info->reads.size(); ++i) {
    encoder->setFragmentTexture(GetTexture(step.slots[i], nullptr), i);
  }
  encoder->setRenderPipelineState(draw->pipeline.get());
  encoder->setDepthStencilState(library_->no_depth.get());
  encoder->setCullMode(MTL::CullModeNone);
  encoder->setTriangleFillMode(MTL::TriangleFillModeFill);
  encoder->setDepthBias(0.0f, 0.0f, 0.0f);
  const View& view = views_[view_index_];
  const uint32_t divisor = effects_.pictures[step.picture].divisor;
  const uint32_t width = view.width / divisor, height = view.height / divisor;
  encoder->setViewport({0.0, 0.0, double(width), double(height), 0.0, 1.0});
  encoder->setScissorRect({0, 0, width, height});
  encoder->setFragmentBytes(&view.constants, sizeof(view.constants), 0);
  encoder->drawPrimitives(MTL::PrimitiveTypeTriangle, NS::UInteger(0),
                          NS::UInteger(3));
  if (reuse) {
    command_processor.ResetMslRenderEncoderStateCache();
  } else {
    encoder->endEncoding();
  }
  for (uint32_t i = 0; i < 4; ++i) {
    if (auto* const target = cache.GetColorRenderTarget(i)) {
      cache.NoteContentChanged(*target);
    }
  }
}

void MetalFrameEffects::SetRamp(const reg::DC_LUT_PWL_DATA* pwl) {
  NS::SharedPtr<MTL::Texture>& ramp = shared_.back();
  if (!uses_ramp_ ||
      (ramp && !std::memcmp(ramp_data_.data(), pwl, sizeof(ramp_data_)))) {
    return;
  }
  std::memcpy(ramp_data_.data(), pwl, sizeof(ramp_data_));
  if (!ramp) {
    MTL::TextureDescriptor* const descriptor =
        MTL::TextureDescriptor::texture2DDescriptor(MTL::PixelFormatRGBA32Float,
                                                    1024, 1, false);
    descriptor->setStorageMode(MTL::StorageModeShared);
    ramp = NS::TransferPtr(device_->newTexture(descriptor));
  }
  // As apply_gamma_pwl: 8 values for each entry.
  std::vector<float> texels(1024 * 4, 1.0f);
  for (uint32_t i = 0; i < 1024; ++i) {
    for (uint32_t c = 0; c < 3; ++c) {
      const reg::DC_LUT_PWL_DATA entry = pwl[(i >> 3) * 3 + c];
      texels[i * 4 + c] = std::min(
          (float(entry.base) + float((i & 7) * entry.delta) * (1.0f / 8.0f)) *
              (1.0f / (64.0f * 1023.0f)),
          1.0f);
    }
  }
  ramp->replaceRegion(MTL::Region(0, 0, 1024, 1), 0, texels.data(),
                      1024 * 4 * sizeof(float));
}

MTL::Texture* MetalFrameEffects::OnSwap(bool wants_hdr) {
  // Not for split screen, where the picture has the views side by side.
  MTL::Texture* const hdr = std::exchange(has_hdr_, false) && !view_index_
                                ? views_[0].textures[hdr_slot_].get()
                                : nullptr;
  wants_hdr_ = wants_hdr && MakesHdr();
  has_views_ = view_index_ > 0;
  view_index_ = 0;
  has_view_ = false;
  has_camera_ = false;
  current_ = after_ = -1;
  due_.clear();
  for (Source& source : sources_) {
    source.is_wanted = false;
  }
  ++frame_;
  replace_generation_ += !replaced_.empty();
  return hdr;
}

}  // namespace metal
}  // namespace gpu
}  // namespace xe
