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
#include <cstdlib>
#include <cstring>
#include <thread>

#include "xenia/base/logging.h"
#include "xenia/base/math.h"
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
  float4x4 camera;       // world to screen
  float4x4 inverse;      // screen to world
  float4x4 last_camera;  // of the last frame
  float4x4 view;         // world to view: x right, y up, z towards the camera
  float4x4 last_view;
  float4 eye;            // in the world
  float4 scale;
  float2 size;           // of the picture
  float2 distance;
  uint index;            // of the frame
  uint has_last;         // whether there's a last frame, with what was kept of it
  float held_depth;      // depth from which on it's what's held, such as a gun
  float held_distance;
  float2 texture_size;   // of the first texture the step writes
  float depth_target_scale;  // "depth_target" times this is as "depth"
  uint padding;
  float4 constants[16];  // the title's
};

// How far in front of the camera a depth is, 0 for the sky.
static inline float frame_distance(constant Frame& frame, float depth) {
  if (frame.held_depth > 0.0f && depth >= frame.held_depth) {
    return frame.held_distance / depth;
  }
  float from_far = (depth - frame.distance.x) * sign(frame.distance.y);
  return from_far > 1.0e-7f ? abs(frame.distance.y) / from_far : 0.0f;
}
static inline bool frame_is_held(constant Frame& frame, float depth) {
  return frame.held_depth > 0.0f && depth >= frame.held_depth;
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

struct FrameEffectsRead {
  uint pitch;
  uint endian;
  uint kind;
  uint swap;
};
static inline uint frame_effects_tiled(uint2 at, uint pitch) {
  uint macro = ((at.x >> 5) + (at.y >> 5) * ((pitch + 31) >> 5)) << 9;
  uint micro = ((at.x & 7) + ((at.y & 6) << 2)) << 2;
  uint offset = macro + ((micro & ~15u) << 1) + (micro & 15) + ((at.y & 8) << 5) +
                ((at.y & 1) << 4);
  return (((offset & ~511u) << 3) + ((offset & 448) << 2) + (offset & 63) +
          ((at.y & 16) << 7) + (((((at.y & 8) >> 2) + (at.x >> 3)) & 3) << 6)) >> 2;
}
// Of 8-byte texels, in bytes (texture_util GetTiledOffset2D).
static inline uint frame_effects_tiled_64(uint2 at, uint pitch) {
  uint macro = ((at.x >> 5) + (at.y >> 5) * ((pitch + 31) >> 5)) << 10;
  uint micro = ((at.x & 7) + ((at.y & 14) << 2)) << 3;
  uint offset = macro + ((micro & ~15u) << 1) + (micro & 15) + ((at.y & 1) << 4);
  return ((offset & ~511u) << 3) + ((at.y & 16) << 7) + ((offset & 448) << 2) +
         (((((at.y & 8) >> 2) + (at.x >> 3)) & 3) << 6) + (offset & 63);
}
static inline uint frame_effects_swap(uint bits, uint endian) {
  if (endian == 1 || endian == 2) {
    bits = ((bits & 0x00FF00FF) << 8) | ((bits >> 8) & 0x00FF00FF);
  }
  if (endian == 2 || endian == 3) {
    bits = (bits << 16) | (bits >> 16);
  }
  return bits;
}
kernel void frame_effects_read(const device uint* memory [[buffer(0)]],
                               constant FrameEffectsRead& constants [[buffer(1)]],
                               texture2d<float, access::write> out [[texture(0)]],
                               uint2 at [[thread_position_in_grid]]) {
  if (constants.kind == 4) {  // 16_16_16_16_FLOAT
    uint index = frame_effects_tiled_64(at, constants.pitch) >> 2;
    uint2 words = uint2(frame_effects_swap(memory[index], constants.endian),
                        frame_effects_swap(memory[index + 1], constants.endian));
    float4 value = float4(float2(as_type<half2>(words.x)), float2(as_type<half2>(words.y)));
    out.write(constants.swap ? value.bgra : value, at);
    return;
  }
  uint bits = frame_effects_swap(memory[frame_effects_tiled(at, constants.pitch)],
                                 constants.endian);
  float4 value;
  if (constants.kind == 0) {  // D24S8
    value = float4(float(bits >> 8) * (1.0f / 16777215.0f));
  } else if (constants.kind == 1) {  // D24FS8
    uint exponent = bits >> 28;
    uint mantissa = (bits >> 8) & 0xFFFFF;
    value = float4(exponent ? as_type<float>(((exponent + 112) << 23) | (mantissa << 3))
                            : float(mantissa) * 0x1.0p-34f);
  } else if (constants.kind == 2) {
    value = unpack_unorm4x8_to_float(bits);
  } else {
    value = unpack_unorm10a2_to_float(bits);
  }
  out.write(constants.swap ? value.bgra : value, at);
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
  for (const auto& entry : kFormats) {
    if (entry.first == name) {
      return entry.second;
    }
  }
  return MTL::PixelFormatInvalid;
}

NS::String* ToString(std::string_view text) {
  return NS::String::string(std::string(text).c_str(), NS::UTF8StringEncoding);
}

// To a float4x4: its columns.
void Transpose(const double* rows, float* columns) {
  for (int i = 0; i < 16; ++i) {
    columns[i] = float(rows[(i & 3) * 4 + (i >> 2)]);
  }
}

bool Invert(const double* m, double* out) {
  double a[4][8];
  for (int i = 0; i < 4; ++i) {
    for (int j = 0; j < 4; ++j) {
      a[i][j] = m[i * 4 + j];
      a[i][4 + j] = i == j;
    }
  }
  for (int i = 0; i < 4; ++i) {
    int pivot = i;
    for (int k = i + 1; k < 4; ++k) {
      if (std::abs(a[k][i]) > std::abs(a[pivot][i])) {
        pivot = k;
      }
    }
    if (std::abs(a[pivot][i]) < 1.0e-12) {
      return false;
    }
    std::swap_ranges(a[i], a[i] + 8, a[pivot]);
    const double by = 1.0 / a[i][i];
    for (double& value : a[i]) {
      value *= by;
    }
    for (int k = 0; k < 4; ++k) {
      if (k != i) {
        const double of = a[k][i];
        for (int j = 0; j < 8; ++j) {
          a[k][j] -= of * a[i][j];
        }
      }
    }
  }
  for (int i = 0; i < 16; ++i) {
    out[i] = a[i / 4][4 + i % 4];
  }
  return true;
}

}  // namespace

// The compiled steps, made on a thread of its own.
struct MetalFrameEffects::Library {
  std::atomic<bool> is_ready = false;
  NS::SharedPtr<MTL::ComputePipelineState> read;
  std::vector<NS::SharedPtr<MTL::ComputePipelineState>> kernels;
  NS::SharedPtr<MTL::Function> screen;
  std::vector<NS::SharedPtr<MTL::Function>> fragments;
  struct Draw {
    size_t step;
    std::array<MTL::PixelFormat, 6> formats;
    NS::SharedPtr<MTL::RenderPipelineState> pipeline;
  };
  // Only used by the command processor.
  std::vector<Draw> draws;
  NS::SharedPtr<MTL::DepthStencilState> no_depth;

  void Make(MTL::Device* device, const std::string& source,
            const std::vector<FrameEffects::Step>& steps) {
    NS::AutoreleasePool* const pool = NS::AutoreleasePool::alloc()->init();
    NS::Error* error = nullptr;
    const auto options = NS::TransferPtr(MTL::CompileOptions::alloc()->init());
    const auto library = NS::TransferPtr(
        device->newLibrary(ToString(source), options.get(), &error));
    bool is_complete = library.get() != nullptr;
    if (!library) {
      XELOGE("Effects: {}", error ? error->localizedDescription()->utf8String()
                                  : "no library");
    } else {
      const auto get_kernel = [&](std::string_view name) {
        NS::SharedPtr<MTL::ComputePipelineState> pipeline;
        const auto function =
            NS::TransferPtr(library->newFunction(ToString(name)));
        if (function) {
          pipeline = NS::TransferPtr(
              device->newComputePipelineState(function.get(), &error));
        }
        if (!pipeline) {
          XELOGE("Effects: unable to make {}: {}", name,
                 error ? error->localizedDescription()->utf8String() : "");
          is_complete = false;
        }
        return pipeline;
      };
      read = get_kernel("frame_effects_read");
      screen = NS::TransferPtr(
          library->newFunction(ToString("frame_effects_screen")));
      for (const FrameEffects::Step& step : steps) {
        kernels.emplace_back();
        fragments.emplace_back();
        if (!step.is_draw) {
          kernels.back() = get_kernel(step.function);
          continue;
        }
        fragments.back() =
            NS::TransferPtr(library->newFunction(ToString(step.function)));
        is_complete &= fragments.back().get() != nullptr;
      }
      const auto depth =
          NS::TransferPtr(MTL::DepthStencilDescriptor::alloc()->init());
      no_depth = NS::TransferPtr(device->newDepthStencilState(depth.get()));
    }
    pool->release();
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
      replace_frames_(effects_.replaces.size()),
      replace_seen_(effects_.replaces.size()),
      replace_textures_(effects_.replaces.size()),
      replace_titles_(effects_.replaces.size()) {
  for (const FrameEffects::Picture& picture : effects_.pictures) {
    for (const bool is_hdr : {false, true}) {
      (is_hdr ? is_picture_read_for_hdr_ : is_picture_read_)
          .push_back(std::any_of(effects_.steps.begin(), effects_.steps.end(),
                                 [&](const FrameEffects::Step& step) {
                                   return step.is_hdr == is_hdr &&
                                          std::ranges::find(step.reads,
                                                            picture.name) !=
                                              step.reads.end();
                                 }));
    }
  }
  for (size_t i = 0; i < effects_.textures.size(); ++i) {
    if (!effects_.hdr.empty() && effects_.textures[i].name == effects_.hdr) {
      hdr_texture_ = int(i);
    }
  }
  std::thread([library = library_, device = NS::RetainPtr(device),
               source = std::string(kPrelude) + effects_.source,
               steps = effects_.steps]() {
    library->Make(device.get(), source, steps);
  }).detach();
}

MetalFrameEffects::~MetalFrameEffects() = default;

void MetalFrameEffects::AddDue(int picture, FrameEffects::Step::When when) {
  if (when != FrameEffects::Step::When::kAfter) {
    uint32_t& done = done_[size_t(when)];
    if (done & (1u << picture)) {
      return;
    }
    done |= 1u << picture;
  }
  if (!has_view_ || !library_->is_ready.load(std::memory_order_acquire)) {
    return;
  }
  for (const FrameEffects::Step& step : effects_.steps) {
    if (step.is_hdr && !wants_hdr_) {
      continue;
    }
    if (!step.replaces.empty() &&
        std::ranges::none_of(step.replaces, [&](uint32_t replace) {
          return replace_seen_[replace] + 1 >= frame_;
        })) {
      continue;
    }
    if (step.when == when && step.picture == effects_.pictures[picture].name) {
      due_.push_back(&step);
    }
  }
}

bool MetalFrameEffects::HasKernelsDue() const {
  if (due_.empty()) {
    return false;
  }
  if (!due_.front()->is_draw) {
    return true;
  }
  // A picture a draw needs is read first.
  for (size_t i = 0; i < sources_.size(); ++i) {
    if (sources_[i].is_wanted &&
        std::ranges::find(due_.front()->reads, effects_.pictures[i].name) !=
            due_.front()->reads.end()) {
      return true;
    }
  }
  return false;
}

void MetalFrameEffects::FindCamera(const RegisterFile& regs) {
  if (!regs.Get<reg::RB_DEPTHCONTROL>().z_enable) {
    return;
  }
  const auto transform = regs.Get<reg::PA_CL_VTE_CNTL>();
  if (!transform.vport_x_scale_ena || !transform.vport_y_scale_ena) {
    return;
  }
  Camera camera;
  for (int i = 0; i < 6; ++i) {
    camera.viewport[i] = regs.Get<float>(XE_GPU_REG_PA_CL_VPORT_XSCALE + i);
  }
  if (!transform.vport_z_scale_ena) {
    camera.viewport[4] = 1.0f;
  }
  if (!transform.vport_z_offset_ena) {
    camera.viewport[5] = 0.0f;
  }
  camera.width = uint32_t(std::lround(std::abs(camera.viewport[0]) * 2.0f));
  camera.height = uint32_t(std::lround(std::abs(camera.viewport[2]) * 2.0f));
  if (camera.width < 160 || camera.height < 160) {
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
  double m[16], a, b;
  scene_matrix::Read4x4(constants, scene_.camera.columns, m);
  if (!scene_matrix::IsPerspective(m, a, b)) {
    return;
  }
  const double near_plane = scene_matrix::GetNearPlane(a, b);
  if (!(std::abs(near_plane - scene_.near_plane) < scene_.near_plane * 0.01)) {
    return;
  }
  for (int i = 0; i < 16; ++i) {
    camera.rows[i] = float(m[i]);
  }
  camera_ = camera;
  has_camera_ = true;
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
  if (after_ >= 0) {
    if (regs.Get<reg::RB_COPY_CONTROL>().copy_src_select ==
            effects_.pictures[after_].source &&
        address == sources_[after_].address) {
      // Another strip of it.
      return false;
    }
    AddDue(std::exchange(after_, -1), FrameEffects::Step::When::kAfter);
  }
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
  if (!picture) {
    done_ = {};
  }
  current_ = after_ = picture;
  const auto info = regs.Get<reg::RB_COPY_DEST_INFO>();
  const auto pitch = regs.Get<reg::RB_COPY_DEST_PITCH>();
  Source source;
  source.address = address;
  source.pitch = pitch.copy_dest_pitch;
  source.height = pitch.copy_dest_height;
  source.constants.pitch = source.pitch;
  source.constants.endian = uint32_t(info.copy_dest_endian) & 3;
  if (effects_.pictures[picture].source == FrameEffects::Picture::kDepth) {
    source.constants.kind = regs.Get<reg::RB_DEPTH_INFO>().depth_format ==
                            xenos::DepthRenderTargetFormat::kD24FS8;
    source.format = MTL::PixelFormatR32Float;
  } else {
    source.constants.swap = info.copy_dest_swap;
    if (info.copy_dest_format == xenos::ColorFormat::k_2_10_10_10) {
      source.constants.kind = 3;
      source.format = MTL::PixelFormatRGB10A2Unorm;
    } else if (info.copy_dest_format == xenos::ColorFormat::k_8_8_8_8) {
      source.constants.kind = 2;
      source.format = MTL::PixelFormatRGBA8Unorm;
    } else if (info.copy_dest_format ==
               xenos::ColorFormat::k_16_16_16_16_FLOAT) {
      source.constants.kind = 4;
      source.format = MTL::PixelFormatRGBA16Float;
    }
  }
  source.is_wanted = (is_picture_read_[picture] ||
                      (wants_hdr_ && is_picture_read_for_hdr_[picture])) &&
                     source.format != MTL::PixelFormatInvalid;
  sources_[picture] = source;
  if (!picture) {
    has_view_ = view_index_ < views_.size() && SetUpView();
    if (!has_view_) {
      // Steps of the view before can still be due.
      due_.clear();
    }
  }
  AddDue(picture, FrameEffects::Step::When::kBefore);
  for (size_t i = 0; i < sources_.size(); ++i) {
    // The title puts this where another was.
    if (int(i) != picture && sources_[i].address == address && due_.empty()) {
      sources_[i].is_wanted = false;
    }
  }
  return !due_.empty();
}

bool MetalFrameEffects::SetUpView() {
  View& view = views_[view_index_];
  if (view.width == camera_.width && view.height == camera_.height) {
    return SetUpConstants(view);
  }
  view = {};
  view.width = camera_.width;
  view.height = camera_.height;
  view.pictures.resize(effects_.pictures.size());
  const auto descriptor =
      NS::TransferPtr(MTL::TextureDescriptor::alloc()->init());
  descriptor->setStorageMode(MTL::StorageModePrivate);
  descriptor->setUsage(
      MTL::TextureUsageShaderRead | MTL::TextureUsageShaderWrite |
      MTL::TextureUsageRenderTarget | MTL::TextureUsagePixelFormatView);
  for (const FrameEffects::Texture& texture : effects_.textures) {
    descriptor->setPixelFormat(GetFormat(texture.format));
    if (descriptor->pixelFormat() == MTL::PixelFormatInvalid) {
      XELOGE("Effects: texture {} has the format \"{}\"", texture.name,
             texture.format);
      view = {};
      return false;
    }
    descriptor->setTextureType(texture.cube ? MTL::TextureTypeCube
                                            : MTL::TextureType2D);
    descriptor->setWidth(
        texture.cube
            ? texture.cube
            : std::max(uint32_t(std::ceil(view.width * texture.scale)), 1u));
    descriptor->setHeight(
        texture.cube
            ? texture.cube
            : std::max(uint32_t(std::ceil(view.height * texture.scale)), 1u));
    auto& made = view.textures.emplace_back(
        NS::TransferPtr(device_->newTexture(descriptor.get())));
    if (!made) {
      view = {};
      return false;
    }
    made->setLabel(ToString(texture.name));
  }
  view.needs_clear = !view.textures.empty();
  return SetUpConstants(view);
}

void MetalFrameEffects::ClearNewTextures(MTL::CommandBuffer* command_buffer) {
  View& view = views_[view_index_];
  view.needs_clear = false;
  for (const auto& texture : view.textures) {
    const NS::UInteger faces =
        texture->textureType() == MTL::TextureTypeCube ? 6 : 1;
    for (NS::UInteger face = 0; face < faces; ++face) {
      MTL::RenderPassDescriptor* const pass =
          MTL::RenderPassDescriptor::renderPassDescriptor();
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

bool MetalFrameEffects::SetUpConstants(View& view) {
  double m[16], inverse[16];
  for (int i = 0; i < 16; ++i) {
    m[i] = camera_.rows[i];
  }
  // The corners of the picture at -1 and 1, and the depth as it's in memory.
  const float* const viewport = camera_.viewport;
  for (int i = 0; i < 4; ++i) {
    const double w = m[12 + i];
    m[i] = m[i] * viewport[0] * 2.0 / view.width +
           w * (viewport[1] * 2.0 / view.width - 1.0);
    m[4 + i] = -m[4 + i] * viewport[2] * 2.0 / view.height +
               w * (1.0 - viewport[3] * 2.0 / view.height);
    m[8 + i] = m[8 + i] * viewport[4] + w * viewport[5];
  }
  double a, b;
  if (!scene_matrix::GetDepth(m, a, b) || !Invert(m, inverse)) {
    return false;
  }
  Constants& constants = view.constants;
  constants.has_last = view.last_frame + 1 == frame_;
  std::memcpy(constants.last_camera, constants.camera,
              sizeof(constants.camera));
  std::memcpy(constants.last_view, constants.view, sizeof(constants.view));
  Transpose(m, constants.camera);
  Transpose(inverse, constants.inverse);
  double rows[16] = {};
  const double w = std::sqrt(scene_matrix::Dot(m + 12, m + 12));
  double eye[3] = {};
  // Where x, y and w are 0.
  for (int i = 0; i < 3; ++i) {
    eye[i] = inverse[i * 4 + 2] / inverse[14];
  }
  for (int axis = 0; axis < 2; ++axis) {
    const double* const row = m + axis * 4;
    const double middle = scene_matrix::Dot(row, m + 12) / (w * w);
    double length = 0.0;
    for (int i = 0; i < 3; ++i) {
      rows[axis * 4 + i] = row[i] - middle * m[12 + i];
      length += rows[axis * 4 + i] * rows[axis * 4 + i];
    }
    length = std::sqrt(length);
    if (length < 1.0e-9) {
      return false;
    }
    for (int i = 0; i < 3; ++i) {
      rows[axis * 4 + i] /= length;
    }
    constants.scale[axis] = float(length / w);
    constants.scale[2 + axis] = float(middle);
  }
  for (int i = 0; i < 3; ++i) {
    rows[8 + i] = -m[12 + i] / w;
    constants.eye[i] = float(eye[i]);
  }
  for (int axis = 0; axis < 3; ++axis) {
    rows[axis * 4 + 3] = -scene_matrix::Dot(rows + axis * 4, eye);
  }
  rows[15] = 1.0;
  constants.eye[3] = 1.0f;
  Transpose(rows, constants.view);
  constants.size[0] = float(view.width);
  constants.size[1] = float(view.height);
  constants.distance[0] = float(a);
  constants.distance[1] = float(b / w);
  constants.index = frame_;
  constants.held_depth = scene_.held_depth;
  constants.held_distance = scene_.held_near_plane > 0.0f
                                ? scene_.held_near_plane
                                : float(std::abs(b / w));
  if (!constants.has_last) {
    std::memcpy(constants.last_camera, constants.camera,
                sizeof(constants.camera));
    std::memcpy(constants.last_view, constants.view, sizeof(constants.view));
  }
  view.last_frame = frame_;
  view.has_constants = false;
  return true;
}

void MetalFrameEffects::TakeConstants(View& view, const RegisterFile& regs) {
  // What the title draws later, such as the sky, can have its own.
  if (std::exchange(view.has_constants, true)) {
    return;
  }
  for (size_t i = 0; i < effects_.constants.size(); ++i) {
    std::memcpy(view.constants.constants[i],
                &regs.values[XE_GPU_REG_SHADER_CONSTANT_000_X +
                             effects_.constants[i] * 4],
                sizeof(view.constants.constants[i]));
  }
}

MTL::Texture* MetalFrameEffects::GetTexture(std::string_view name,
                                            MTL::Texture* const* colors) {
  View& view = views_[view_index_];
  if (colors && name.size() == 6 && name.starts_with("color")) {
    return colors[name[5] & 3];
  }
  if (name == "ramp") {
    return ramp_.get();
  }
  if (name == "depth_target") {
    return colors ? colors[4] : nullptr;
  }
  for (size_t i = 0; i < effects_.replaces.size(); ++i) {
    if (effects_.replaces[i].title == name) {
      return replace_titles_[i].get();
    }
  }
  for (size_t i = 0; i < effects_.pictures.size(); ++i) {
    if (effects_.pictures[i].name == name) {
      return view.pictures[i].get();
    }
  }
  for (size_t i = 0; i < effects_.textures.size(); ++i) {
    if (effects_.textures[i].name == name) {
      return view.textures[i].get();
    }
  }
  XELOGE("Effects: there's no {}", name);
  return nullptr;
}

void MetalFrameEffects::EncodeKernels(MTL::ComputeCommandEncoder* encoder,
                                      MTL::Buffer* guest_memory,
                                      MTL::Texture* const* colors,
                                      const RegisterFile& regs) {
  View& view = views_[view_index_];
  TakeConstants(view, regs);
  for (size_t i = 0; i < sources_.size(); ++i) {
    Source& source = sources_[i];
    if (!std::exchange(source.is_wanted, false)) {
      continue;
    }
    NS::SharedPtr<MTL::Texture>& texture = view.pictures[i];
    const uint32_t divisor = effects_.pictures[i].divisor;
    const MTL::Size picture_size(std::max(view.width / divisor, 1u),
                                 std::max(view.height / divisor, 1u), 1);
    if (!texture || texture->pixelFormat() != source.format ||
        texture->width() != picture_size.width) {
      MTL::TextureDescriptor* const descriptor =
          MTL::TextureDescriptor::texture2DDescriptor(
              source.format, picture_size.width, picture_size.height, false);
      descriptor->setStorageMode(MTL::StorageModePrivate);
      descriptor->setUsage(MTL::TextureUsageShaderRead |
                           MTL::TextureUsageShaderWrite);
      texture = NS::TransferPtr(device_->newTexture(descriptor));
      if (!texture) {
        continue;
      }
      texture->setLabel(ToString(effects_.pictures[i].name));
    }
    encoder->setComputePipelineState(library_->read.get());
    encoder->setBuffer(guest_memory, source.address, 0);
    encoder->setBytes(&source.constants, sizeof(source.constants), 1);
    encoder->setTexture(texture.get(), 0);
    encoder->dispatchThreads(picture_size, MTL::Size(8, 8, 1));
  }
  while (!due_.empty() && !due_.front()->is_draw) {
    const FrameEffects::Step& step = *due_.front();
    due_.erase(due_.begin());
    MTL::ComputePipelineState* const pipeline =
        library_->kernels[&step - effects_.steps.data()].get();
    encoder->setComputePipelineState(pipeline);
    NS::UInteger slot = 0;
    MTL::Texture* first = nullptr;
    bool is_complete = true;
    for (const auto* const names : {&step.reads, &step.writes}) {
      for (const std::string& name : *names) {
        MTL::Texture* const texture = GetTexture(name, colors);
        if (names == &step.writes && !first) {
          first = texture;
        }
        is_complete &= texture != nullptr;
        encoder->setTexture(texture, slot++);
      }
    }
    if (!first || !is_complete) {
      continue;
    }
    if (step.is_hdr && hdr_texture_ >= 0) {
      for (const std::string& name : step.writes) {
        if (name == effects_.hdr || name == effects_.hdr + ":0") {
          has_hdr_ = view_index_ == 0;
        }
      }
    }
    view.constants.depth_target_scale = depth_target_scale_;
    view.constants.texture_size[0] = float(first->width());
    view.constants.texture_size[1] = float(first->height());
    encoder->setBytes(&view.constants, sizeof(view.constants), 0);
    // A cube's faces are z.
    const NS::UInteger faces =
        first->textureType() == MTL::TextureTypeCube ? 6 : 1;
    if (step.group) {
      encoder->dispatchThreadgroups(
          MTL::Size((first->width() + step.group - 1) / step.group,
                    (first->height() + step.group - 1) / step.group, faces),
          MTL::Size(step.group, step.group, 1));
    } else {
      encoder->dispatchThreads(
          MTL::Size(first->width(), first->height(), faces),
          MTL::Size(8, 8, 1));
    }
    NoteReplaced(step);
  }
}

void MetalFrameEffects::NoteReplaced(const FrameEffects::Step& step) {
  // Draws of other views would need theirs: only one view is replaced.
  if (view_index_ || has_views_) {
    return;
  }
  for (size_t i = 0; i < effects_.replaces.size(); ++i) {
    const std::string& name = effects_.replaces[i].texture;
    if (std::ranges::find(step.writes, name) == step.writes.end()) {
      continue;
    }
    MTL::Texture* const texture = GetTexture(name, nullptr);
    if (!texture || texture->textureType() != MTL::TextureTypeCube) {
      continue;
    }
    replace_textures_[i] = NS::RetainPtr(texture);
    replace_frames_[i] = frame_;
    ++replace_generation_;
  }
}

bool MetalFrameEffects::EncodeDraw(MTL::RenderCommandEncoder* encoder,
                                   MTL::RenderPassDescriptor* pass,
                                   const RegisterFile& regs) {
  const FrameEffects::Step& step = *due_.front();
  due_.erase(due_.begin());
  const size_t index = size_t(&step - effects_.steps.data());
  if (!encoder) {
    return false;
  }
  std::array<MTL::PixelFormat, 6> formats;
  NS::UInteger samples = 1;
  for (NS::UInteger i = 0; i < 6; ++i) {
    MTL::Texture* const texture =
        i < 4    ? pass->colorAttachments()->object(i)->texture()
        : i == 4 ? pass->depthAttachment()->texture()
                 : pass->stencilAttachment()->texture();
    formats[i] = texture ? texture->pixelFormat() : MTL::PixelFormatInvalid;
    if (texture) {
      samples = texture->sampleCount();
    }
  }
  if (samples != 1) {
    return false;
  }
  MTL::RenderPipelineState* pipeline = nullptr;
  for (const Library::Draw& draw : library_->draws) {
    if (draw.step == index && draw.formats == formats) {
      pipeline = draw.pipeline.get();
    }
  }
  if (!pipeline) {
    const auto descriptor =
        NS::TransferPtr(MTL::RenderPipelineDescriptor::alloc()->init());
    descriptor->setVertexFunction(library_->screen.get());
    descriptor->setFragmentFunction(library_->fragments[index].get());
    for (NS::UInteger i = 0; i < 4; ++i) {
      descriptor->colorAttachments()->object(i)->setPixelFormat(formats[i]);
    }
    descriptor->setDepthAttachmentPixelFormat(formats[4]);
    descriptor->setStencilAttachmentPixelFormat(formats[5]);
    NS::Error* error = nullptr;
    auto made = NS::TransferPtr(
        device_->newRenderPipelineState(descriptor.get(), &error));
    if (!made) {
      XELOGE("Effects: {}: {}", step.function,
             error ? error->localizedDescription()->utf8String() : "");
    }
    pipeline = made.get();
    library_->draws.push_back({index, formats, std::move(made)});
  }
  if (!pipeline) {
    return false;
  }
  for (size_t i = 0; i < step.reads.size(); ++i) {
    MTL::Texture* const texture = GetTexture(step.reads[i], nullptr);
    if (!texture) {
      return false;
    }
    encoder->setFragmentTexture(texture, i);
  }
  View& view = views_[view_index_];
  TakeConstants(view, regs);
  encoder->setRenderPipelineState(pipeline);
  encoder->setDepthStencilState(library_->no_depth.get());
  encoder->setCullMode(MTL::CullModeNone);
  encoder->setTriangleFillMode(MTL::TriangleFillModeFill);
  encoder->setDepthBias(0.0f, 0.0f, 0.0f);
  uint32_t divisor = 1;
  for (const FrameEffects::Picture& picture : effects_.pictures) {
    if (picture.name == step.picture) {
      divisor = picture.divisor;
    }
  }
  const uint32_t width = view.width / divisor, height = view.height / divisor;
  encoder->setViewport({0.0, 0.0, double(width), double(height), 0.0, 1.0});
  encoder->setScissorRect({0, 0, width, height});
  encoder->setFragmentBytes(&view.constants, sizeof(view.constants), 0);
  encoder->drawPrimitives(MTL::PrimitiveTypeTriangle, NS::UInteger(0),
                          NS::UInteger(3));
  return true;
}

void MetalFrameEffects::SetRamp(const reg::DC_LUT_PWL_DATA* pwl) {
  if (ramp_ && !std::memcmp(ramp_data_.data(), pwl, sizeof(ramp_data_))) {
    return;
  }
  std::memcpy(ramp_data_.data(), pwl, sizeof(ramp_data_));
  if (!ramp_) {
    MTL::TextureDescriptor* const descriptor =
        MTL::TextureDescriptor::texture2DDescriptor(MTL::PixelFormatRGBA32Float,
                                                    1024, 1, false);
    descriptor->setStorageMode(MTL::StorageModeShared);
    descriptor->setUsage(MTL::TextureUsageShaderRead);
    ramp_ = NS::TransferPtr(device_->newTexture(descriptor));
    if (!ramp_) {
      return;
    }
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
  ramp_->replaceRegion(MTL::Region(0, 0, 1024, 1), 0, texels.data(),
                       1024 * 4 * sizeof(float));
}

MTL::Texture* MetalFrameEffects::TakeHdr() {
  // Not for split screen, where the picture has the views side by side.
  if (!std::exchange(has_hdr_, false) || view_index_ || hdr_texture_ < 0 ||
      !views_[0].textures.size()) {
    return nullptr;
  }
  return views_[0].textures[size_t(hdr_texture_)].get();
}

void MetalFrameEffects::OnSwap() {
  has_hdr_ = false;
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
  if (!effects_.replaces.empty()) {
    ++replace_generation_;
  }
}

}  // namespace metal
}  // namespace gpu
}  // namespace xe
