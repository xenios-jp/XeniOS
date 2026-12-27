/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/metal/metal_transfer_encoder.h"

#include <dispatch/dispatch.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "spirv2air.h"
#include "xenia/base/assert.h"
#include "xenia/base/cvar.h"
#include "xenia/base/logging.h"
#include "xenia/base/math.h"
#include "xenia/base/profiling.h"
#include "xenia/gpu/gpu_flags.h"
#include "xenia/gpu/metal/metal_command_processor.h"
#include "xenia/gpu/metal/metal_util.h"
#include "xenia/gpu/shaders/bytecode/metal/metal_transfer_vs.h"
#include "xenia/gpu/xenos.h"

namespace xe {
namespace gpu {
namespace metal {

namespace {

NS::SharedPtr<MTL::Function> CompileDirectSpirvFunction(
    MTL::Device* device, const std::vector<uint32_t>& spirv,
    std::string* error_out) {
  spirv2air::Options options;
  options.directBindings = true;
  options.pushConstantBuffer = int(kTransferMslPushConstantBufferIndex);
  for (uint32_t set = 0; set < kTransferDescriptorSetCount; ++set) {
    for (uint32_t binding = 0; binding < kTransferBindingsPerSet; ++binding) {
      spirv2air::ResourceBinding rb;
      rb.set = set;
      rb.binding = binding;
      rb.texture = TransferMslTextureIndex(set, binding);
      options.bindings.push_back(rb);
    }
  }
  spirv2air::Result translated =
      spirv2air::translate(spirv.data(), spirv.size(), options);
  if (!translated.ok()) {
    *error_out = "spirv2air: " + translated.error;
    return nullptr;
  }

  ScopedAutoreleasePool pool;
  dispatch_data_t data = dispatch_data_create(
      translated.metallib.data(), translated.metallib.size(), nullptr,
      DISPATCH_DATA_DESTRUCTOR_DEFAULT);
  NS::Error* error = nullptr;
  const auto library = NS::TransferPtr(device->newLibrary(data, &error));
  dispatch_release(data);
  if (!library) {
    *error_out = error && error->localizedDescription()
                     ? error->localizedDescription()->utf8String()
                     : "unknown Metal library error";
    return nullptr;
  }
  auto function = NS::TransferPtr(
      library->newFunction(NS::String::string("main", NS::UTF8StringEncoding)));
  if (!function) {
    *error_out = "no function named main";
  }
  return function;
}

MetalRenderTargetCache::MetalRenderTarget& GetRenderTarget(
    const edram_model::Target* target) {
  return *static_cast<
              const MetalRenderTargetCache::MetalRenderTarget::Content*>(target)
              ->render_target;
}

}  // namespace

MetalTransferEncoder::MetalTransferEncoder(
    MTL::Device* device, MetalRenderTargetCache& render_target_cache,
    MetalCommandProcessor& command_processor)
    : render_target_cache_(render_target_cache),
      command_processor_(command_processor),
      device_(device) {}

float MetalTransferEncoder::GetHostDepth(xenos::DepthRenderTargetFormat format,
                                         uint32_t depth_stencil) {
  const uint32_t guest_depth = depth_stencil >> 8;
  return format == xenos::DepthRenderTargetFormat::kD24S8
             ? xenos::UNorm24To32(guest_depth)
             : xenos::Float20e4To32(guest_depth) * 0.5f;
}

bool MetalTransferEncoder::GetColor(xenos::ColorRenderTargetFormat format,
                                    uint64_t bits, float color_out[4]) {
  std::fill_n(color_out, 4, 0.0f);
  switch (format) {
    case xenos::ColorRenderTargetFormat::k_8_8_8_8:
    case xenos::ColorRenderTargetFormat::k_8_8_8_8_GAMMA:
      for (uint32_t i = 0; i < 4; ++i) {
        color_out[i] = ((bits >> (i * 8)) & 0xFF) * (1.0f / 0xFF);
      }
      return true;
    case xenos::ColorRenderTargetFormat::k_2_10_10_10:
    case xenos::ColorRenderTargetFormat::k_2_10_10_10_AS_10_10_10_10:
      for (uint32_t i = 0; i < 3; ++i) {
        color_out[i] = ((bits >> (i * 10)) & 0x3FF) * (1.0f / 0x3FF);
      }
      color_out[3] = ((bits >> 30) & 0x3) * (1.0f / 0x3);
      return true;
    case xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT:
    case xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT_AS_16_16_16_16:
      for (uint32_t i = 0; i < 3; ++i) {
        color_out[i] = xenos::Float7e3To32((bits >> (i * 10)) & 0x3FF);
      }
      color_out[3] = ((bits >> 30) & 0x3) * (1.0f / 0x3);
      return true;
    case xenos::ColorRenderTargetFormat::k_16_16:
      return !uint32_t(bits);
    case xenos::ColorRenderTargetFormat::k_16_16_16_16:
      return !bits;
    case xenos::ColorRenderTargetFormat::k_16_16_FLOAT:
    case xenos::ColorRenderTargetFormat::k_16_16_16_16_FLOAT: {
      const uint32_t count =
          format == xenos::ColorRenderTargetFormat::k_16_16_FLOAT ? 2 : 4;
      for (uint32_t i = 0; i < count; ++i) {
        const uint16_t half = uint16_t(bits >> (i * 16));
        const uint32_t exponent = (half >> 10) & 0x1F;
        if (exponent == 0x1F || (!exponent && (half & 0x3FF))) {
          return false;
        }
        color_out[i] = xe::xenos_half_to_float(half);
      }
      return true;
    }
    case xenos::ColorRenderTargetFormat::k_32_FLOAT:
    case xenos::ColorRenderTargetFormat::k_32_32_FLOAT: {
      const uint32_t count =
          format == xenos::ColorRenderTargetFormat::k_32_FLOAT ? 1 : 2;
      for (uint32_t i = 0; i < count; ++i) {
        const uint32_t dword = uint32_t(bits >> (i * 32));
        const uint32_t exponent = (dword >> 23) & 0xFF;
        if (exponent == 0xFF || (!exponent && (dword & 0x7FFFFF))) {
          return false;
        }
        color_out[i] = xe::memory::Reinterpret<float>(dword);
      }
      return true;
    }
  }
  return false;
}

bool MetalTransferEncoder::CanDrawInGuestPass(RenderTargetKey key,
                                              const Piece& piece,
                                              uint32_t color_index) const {
  if (key.is_depth) {
    return true;
  }
  if (piece.content == Piece::Content::kValue) {
    float color[4];
    return GetColor(key.GetColorFormat(), piece.value.bits, color);
  }
  // Halo 3 (and possibly other games) drops 8x4 pixel blocks stochastically
  // when depth-to-color transfers run at the head of a draw pass targeting
  // color attachment 1+. Keep the exact narrow workaround so color attachment 0
  // doesn't pay extra passes until root-caused.
  if (color_index && GetRenderTarget(piece.source.target).key().is_depth) {
    return false;
  }
  // The float views keep all bits when each component is bit-reinterpreted.
  // Measured on an M-series GPU, 1x and 4x, every half pattern and every
  // float32 exponent with NaN payloads and denormals: float32 bitcasts keep
  // every pattern, and so do halves written as half, but not halves written as
  // float, which quiets NaNs.
  return key.GetColorFormat() != xenos::ColorRenderTargetFormat::k_16_16 &&
         key.GetColorFormat() != xenos::ColorRenderTargetFormat::k_16_16_16_16;
}

EdramTransferShaderKey MetalTransferEncoder::GetTransferShaderKey(
    RenderTargetKey source_key, RenderTargetKey dest_key,
    const RenderTargetKey* host_depth_source_key, uint32_t dest_color_rt_index,
    int32_t tile_offset, bool converts_values) const {
  EdramTransferShaderKey shader_key;
  shader_key.extended_edram =
      render_target_cache_.edram_tile_count() > xenos::kEdramTileCount;
  shader_key.source_msaa_samples = source_key.msaa_samples;
  shader_key.dest_msaa_samples = dest_key.msaa_samples;
  shader_key.source_resource_format = source_key.resource_format;
  shader_key.dest_resource_format = dest_key.resource_format;
  shader_key.host_depth_source_msaa_samples = xenos::MsaaSamples::k1X;
  shader_key.dest_color_rt_index = dest_color_rt_index;

  if (dest_key.is_depth) {
    if (host_depth_source_key) {
      shader_key.mode = source_key.is_depth
                            ? EdramTransferMode::kDepthAndHostDepthToDepth
                            : EdramTransferMode::kColorAndHostDepthToDepth;
      shader_key.host_depth_source_msaa_samples =
          host_depth_source_key->msaa_samples;
    } else {
      shader_key.mode = source_key.is_depth ? EdramTransferMode::kDepthToDepth
                                            : EdramTransferMode::kColorToDepth;
    }
  } else {
    shader_key.mode = source_key.is_depth ? EdramTransferMode::kDepthToColor
                                          : EdramTransferMode::kColorToColor;
  }

  shader_key.value_convert = converts_values ? 1 : 0;

  // The identity layouts address the source at the destination's own sample
  // coordinates.
  const bool same_layout_no_wrap =
      !tile_offset && source_key.GetPitchTiles() == dest_key.GetPitchTiles();
  shader_key.depth_identity_layout =
      same_layout_no_wrap &&
      shader_key.mode == EdramTransferMode::kDepthToDepth &&
      source_key.resource_format == dest_key.resource_format &&
      ((source_key.msaa_samples == xenos::MsaaSamples::k1X &&
        dest_key.msaa_samples == xenos::MsaaSamples::k4X) ||
       (source_key.msaa_samples == xenos::MsaaSamples::k4X &&
        dest_key.msaa_samples == xenos::MsaaSamples::k1X));
  shader_key.color_identity_layout =
      same_layout_no_wrap &&
      shader_key.mode == EdramTransferMode::kColorToColor &&
      !source_key.Is64bpp() && !dest_key.Is64bpp() &&
      source_key.msaa_samples == dest_key.msaa_samples;
  // The identity layouts don't divide by the source pitch.
  shader_key.source_pitch_16 = !shader_key.depth_identity_layout &&
                               !shader_key.color_identity_layout &&
                               source_key.GetPitchTiles() == 16;
  return shader_key;
}

bool MetalTransferEncoder::GetCopyDraw(const MetalRenderTarget& render_target,
                                       const Piece& piece, bool in_guest_pass,
                                       PipelineKey& pipeline_key,
                                       PieceDraw& draw_out) {
  const RenderTargetKey key = render_target.key();
  MetalRenderTarget& source = GetRenderTarget(piece.source.target);
  const RenderTargetKey source_key = source.key();
  const MetalRenderTarget* host_depth =
      piece.host_depth_source.target
          ? &GetRenderTarget(piece.host_depth_source.target)
          : nullptr;
  RenderTargetKey host_depth_key;
  if (host_depth) {
    host_depth_key = host_depth->key();
  }
  EdramTransferShaderKey& shader_key = pipeline_key.shader_key;
  shader_key = GetTransferShaderKey(
      source_key, key, host_depth ? &host_depth_key : nullptr,
      pipeline_key.color_index, piece.source.tile_offset,
      piece.converts_values);
  shader_key.dest_float_bits =
      in_guest_pass && !key.is_depth &&
      MetalRenderTargetCache::GetColorFormats(key.GetColorFormat()).uint_view;
  pipeline_key.content = Content::kCopy;

  // The host depth set is declared before the source one.
  const bool uses_host_depth = EdramTransferUsesHostDepth(shader_key.mode);
  const uint32_t source_set = uses_host_depth ? 1 : 0;
  draw_out.textures[TransferMslTextureIndex(source_set, 0)] =
      source.transfer_texture();
  if (source_key.is_depth) {
    draw_out.textures[TransferMslTextureIndex(source_set, 1)] =
        source.stencil_texture();
  }
  auto add_address = [&](RenderTargetKey from_key, int32_t tile_offset) {
    EdramTransferAddressConstant address;
    address.dest_pitch = key.GetPitchTiles();
    address.source_pitch = from_key.GetPitchTiles();
    address.source_to_dest = tile_offset & (xenos::kEdramTileCountMax - 1);
    address.source_next_period = tile_offset >> xenos::kEdramBaseTilesBits;
    draw_out.constants[draw_out.constant_count++] = address.constant;
  };
  if (uses_host_depth) {
    MTL::Texture* const host_depth_texture =
        host_depth == &render_target ? host_depth->spare_depth_texture()
                                     : host_depth->texture();
    if (!host_depth_texture) {
      return false;
    }
    draw_out.textures[TransferMslTextureIndex(0, 0)] = host_depth_texture;
    add_address(host_depth_key, piece.host_depth_source.tile_offset);
  }
  add_address(source_key, piece.source.tile_offset);

  if (TransferDrawsSamplesSeparately(shader_key)) {
    draw_out.sample_draw_count =
        MetalRenderTargetCache::MsaaSamplesToCount(key.msaa_samples);
  }
  return true;
}

bool MetalTransferEncoder::GetValueDraw(const MetalRenderTarget& render_target,
                                        const Piece& piece, bool in_guest_pass,
                                        PipelineKey& pipeline_key,
                                        PieceDraw& draw_out) const {
  const RenderTargetKey key = render_target.key();
  const uint64_t bits = piece.value.bits;
  draw_out.constant_count = 4;
  if (key.is_depth) {
    pipeline_key.content = Content::kDepth;
    const float depth =
        piece.value.has_host_depth
            ? piece.value.host_depth
            : GetHostDepth(key.GetDepthFormat(), uint32_t(bits));
    draw_out.constants[0] = xe::memory::Reinterpret<uint32_t>(depth);
    draw_out.stencil_reference = uint32_t(bits) & 0xFF;
    return true;
  }
  if (in_guest_pass ||
      !MetalRenderTargetCache::GetColorFormats(key.GetColorFormat())
           .uint_view) {
    pipeline_key.content = Content::kColor;
    float color[4];
    const bool is_exact = GetColor(key.GetColorFormat(), bits, color);
    std::memcpy(draw_out.constants.data(), color, sizeof(color));
    return is_exact;
  }
  pipeline_key.content = Content::kColorUint;
  const bool is_32bpc =
      key.GetColorFormat() == xenos::ColorRenderTargetFormat::k_32_FLOAT ||
      key.GetColorFormat() == xenos::ColorRenderTargetFormat::k_32_32_FLOAT;
  for (uint32_t i = 0; i < (is_32bpc ? 2 : 4); ++i) {
    draw_out.constants[i] = is_32bpc ? uint32_t(bits >> (i * 32))
                                     : uint32_t(bits >> (i * 16)) & 0xFFFF;
  }
  return true;
}

bool MetalTransferEncoder::GetPieceDraws(MetalRenderTarget& render_target,
                                         std::span<const Piece> pieces,
                                         bool in_guest_pass,
                                         uint32_t color_index,
                                         const PassFormats& formats,
                                         std::vector<PieceDraw>& draws_out) {
  const RenderTargetKey key = render_target.key();
  const uint32_t width = uint32_t(render_target.texture()->width());
  const uint32_t height = uint32_t(render_target.texture()->height());
  const size_t first_draw = draws_out.size();
  for (const Piece& piece : pieces) {
    const uint32_t left = piece.rect.left;
    const uint32_t top = piece.rect.top;
    const uint32_t right = std::min(piece.rect.right, width);
    const uint32_t bottom = std::min(piece.rect.bottom, height);
    if (left >= right || top >= bottom) {
      continue;
    }
    PipelineKey pipeline_key;
    pipeline_key.color_index = color_index;
    pipeline_key.formats = formats;
    PieceDraw draw;
    const bool is_copy = piece.content == Piece::Content::kCopy;
    if (!(is_copy ? GetCopyDraw(render_target, piece, in_guest_pass,
                                pipeline_key, draw)
                  : GetValueDraw(render_target, piece, in_guest_pass,
                                 pipeline_key, draw))) {
      XELOGE("MetalTransferEncoder: can't draw into {}", key.GetDebugName());
      return false;
    }
    draw.pipeline = GetPipeline(pipeline_key);
    draw.depth_stencil_state = GetDepthStencilState(piece.planes, is_copy);
    if (!draw.pipeline || !draw.depth_stencil_state) {
      return false;
    }
    auto same = std::find_if(
        draws_out.begin() + first_draw, draws_out.end(),
        [&](const PieceDraw& other) {
          return draw.pipeline == other.pipeline &&
                 draw.depth_stencil_state == other.depth_stencil_state &&
                 draw.textures == other.textures &&
                 draw.constants == other.constants &&
                 draw.stencil_reference == other.stencil_reference;
        });
    if (same == draws_out.end()) {
      same = draws_out.insert(same, std::move(draw));
    }
    same->rectangles.push_back(
        {float(left), float(top), float(right - left), float(bottom - top)});
  }
  return true;
}

void MetalTransferEncoder::EncodePieceDraws(MTL::RenderCommandEncoder* encoder,
                                            std::span<const PieceDraw> draws,
                                            MTL::Texture* texture,
                                            uint32_t area_height) {
  if (draws.empty()) {
    return;
  }
  const uint32_t width = uint32_t(texture->width());
  const uint32_t height = uint32_t(texture->height());
  encoder->setViewport({0.0, 0.0, double(width), double(height), 0.0, 1.0});
  encoder->setScissorRect({0, 0, width, std::min(height, area_height)});
  const TransferVertexConstants vertex_constants = {2.0f / float(width),
                                                    2.0f / float(height)};
  encoder->setVertexBytes(&vertex_constants, sizeof(vertex_constants), 0);
  const PieceDraw at_begin;
  const PieceDraw* last = &at_begin;
  for (const PieceDraw& draw : draws) {
    encoder->setRenderPipelineState(draw.pipeline);
    if (draw.depth_stencil_state != last->depth_stencil_state) {
      encoder->setDepthStencilState(draw.depth_stencil_state);
    }
    if (draw.stencil_reference != last->stencil_reference) {
      encoder->setStencilReferenceValue(draw.stencil_reference);
    }
    if (draw.textures != last->textures) {
      encoder->setFragmentTextures(draw.textures.data(),
                                   NS::Range::Make(0, draw.textures.size()));
    }
    last = &draw;
    for (uint32_t i = 0; i < std::max(draw.sample_draw_count, 1u); ++i) {
      std::array<uint32_t, 4> constants = draw.constants;
      uint32_t constant_count = draw.constant_count;
      if (draw.sample_draw_count) {
        constants[constant_count++] = i;
      }
      encoder->setFragmentBytes(constants.data(),
                                sizeof(uint32_t) * constant_count,
                                kTransferMslPushConstantBufferIndex);
      constexpr size_t kMaxInlineRectangles = 240;
      for (size_t first = 0; first < draw.rectangles.size();
           first += kMaxInlineRectangles) {
        const size_t count =
            std::min(draw.rectangles.size() - first, kMaxInlineRectangles);
        encoder->setVertexBytes(&draw.rectangles[first],
                                count * sizeof(PieceDraw::Rectangle), 1);
        encoder->drawPrimitives(MTL::PrimitiveTypeTriangleStrip,
                                NS::UInteger(0), NS::UInteger(4),
                                NS::UInteger(count));
      }
    }
  }
}

bool MetalTransferEncoder::TransferDrawsSamplesSeparately(
    EdramTransferShaderKey key) const {
  if (key.dest_msaa_samples == xenos::MsaaSamples::k1X) {
    return false;
  }
  if (key.source_msaa_samples != xenos::MsaaSamples::k1X) {
    return false;
  }
  // Observed on Apple GPUs with the depth-and-stencil output state (not-equal
  // depth test, stencil replace on depth failure): the fragment sample mask
  // confines the depth write to the covered sample, but the stencil replace
  // still reaches the masked samples, so the last sample draw's stencil lands
  // in every sample of the pixel. Per-sample shading writes each sample's own
  // stencil.
  return kEdramTransferModes[size_t(key.mode)].output !=
         EdramTransferOutput::kDepth;
}

MTL::Function* MetalTransferEncoder::GetOrCreateTransferFragmentFunction(
    EdramTransferShaderKey key) {
  auto it = transfer_fragment_functions_.find(key);
  if (it != transfer_fragment_functions_.end()) {
    return it->second.get();
  }

  const EdramTransferModeInfo& mode_info =
      kEdramTransferModes[size_t(key.mode)];

  EdramTransferShaderOptions options;
  options.msaa_2x_attachments_supported = true;
  if (EdramTransferSourceIsColor(key.mode)) {
    options.source_color_is_uint =
        MetalRenderTargetCache::GetColorFormats(
            xenos::ColorRenderTargetFormat(key.source_resource_format))
            .uint_view != MTL::PixelFormatInvalid;
  }
  if (mode_info.output == EdramTransferOutput::kColor) {
    options.dest_color_is_uint =
        MetalRenderTargetCache::GetColorFormats(
            xenos::ColorRenderTargetFormat(key.dest_resource_format))
            .uint_view != MTL::PixelFormatInvalid;
  }
  options.dest_color_float_bits = key.dest_float_bits;
  options.unwrapped_tile_offsets = true;
  options.stencil_reference_output_supported = true;
  const bool draws_samples_separately = TransferDrawsSamplesSeparately(key);
  options.sample_rate_shading_supported = !draws_samples_separately;
  // Metal has no pipeline-level sample mask, so the shader has to write the
  // one sample its draw covers, and the index rides in the push constants so
  // that one pipeline serves every sample.
  options.sample_mask_output = draws_samples_separately;
  options.sample_index_push_constant = draws_samples_separately;
  options.depth_float24_round = ::cvars::depth_float24_round;
  options.depth_float24_convert_in_pixel_shader =
      ::cvars::depth_float24_convert_in_pixel_shader;
  options.fast_pitch_divmod = true;
  options.branchless_d24_host_depth = true;
  options.optimize_integer_addressing = true;

  NS::SharedPtr<MTL::Function> function;
  std::vector<uint32_t> spirv = BuildEdramTransferShaderSpirv(key, options);
  if (spirv.empty()) {
    XELOGE(
        "MetalRenderTargetCache: failed to emit the transfer shader 0x{:08X}",
        key.key);
  } else {
    std::string error;
    function = CompileDirectSpirvFunction(device_, spirv, &error);
    if (!function) {
      XELOGE(
          "MetalRenderTargetCache: failed to compile the MSL transfer shader "
          "0x{:08X}: {}",
          key.key, error);
    }
  }
  // A failed key is cached as null so it is not retried on every transfer.
  return transfer_fragment_functions_.emplace(key, std::move(function))
      .first->second.get();
}

MTL::RenderPipelineState* MetalTransferEncoder::GetPipeline(
    const PipelineKey& key) {
  auto it = pipelines_.find(key);
  if (it != pipelines_.end()) {
    return it->second.get();
  }
  ScopedAutoreleasePool pool;
  if (!transfer_library_) {
    transfer_library_ = NS::TransferPtr(CreateLibraryFromEmbeddedMetallib(
        device_, metal_transfer_vs_metallib, sizeof(metal_transfer_vs_metallib),
        "metal_transfer"));
  }
  auto get_library_function = [&](const std::string& name) {
    return NS::TransferPtr(
        transfer_library_ ? transfer_library_->newFunction(NS::String::string(
                                name.c_str(), NS::UTF8StringEncoding))
                          : nullptr);
  };
  const auto vertex_function = get_library_function("transfer_rect_vs");
  NS::SharedPtr<MTL::Function> fragment_function;
  switch (key.content) {
    case Content::kCopy:
      fragment_function =
          NS::RetainPtr(GetOrCreateTransferFragmentFunction(key.shader_key));
      break;
    case Content::kColor:
      fragment_function = get_library_function(
          "transfer_clear_color_float_ps_" + std::to_string(key.color_index));
      break;
    case Content::kColorUint:
      fragment_function = get_library_function("transfer_clear_color_uint_ps_" +
                                               std::to_string(key.color_index));
      break;
    case Content::kDepth:
      fragment_function = get_library_function("transfer_clear_depth_ps");
      break;
  }
  const bool writes_depth =
      key.content == Content::kDepth ||
      (key.content == Content::kCopy &&
       kEdramTransferModes[size_t(key.shader_key.mode)].output !=
           EdramTransferOutput::kColor);
  NS::SharedPtr<MTL::RenderPipelineState> pipeline;
  if (vertex_function && fragment_function) {
    const auto desc =
        NS::TransferPtr(MTL::RenderPipelineDescriptor::alloc()->init());
    desc->setVertexFunction(vertex_function.get());
    desc->setFragmentFunction(fragment_function.get());
    desc->setSampleCount(key.formats.sample_count);
    for (uint32_t i = 0; i < xenos::kMaxColorRenderTargets; ++i) {
      auto* color_attachment = desc->colorAttachments()->object(i);
      color_attachment->setPixelFormat(key.formats.color[i]);
      color_attachment->setWriteMask(!writes_depth && i == key.color_index
                                         ? MTL::ColorWriteMaskAll
                                         : MTL::ColorWriteMaskNone);
    }
    desc->setDepthAttachmentPixelFormat(key.formats.depth);
    desc->setStencilAttachmentPixelFormat(key.formats.stencil);
    NS::Error* error = nullptr;
    pipeline =
        NS::TransferPtr(device_->newRenderPipelineState(desc.get(), &error));
    if (!pipeline) {
      XELOGE("MetalTransferEncoder: no pipeline for 0x{:08X}, content {}: {}",
             key.shader_key.key, uint32_t(key.content),
             error && error->localizedDescription()
                 ? error->localizedDescription()->utf8String()
                 : "unknown error");
    }
  }
  // A failed one is kept as null, so it is not made again for every pass.
  return pipelines_.emplace(key, std::move(pipeline)).first->second.get();
}

MTL::DepthStencilState* MetalTransferEncoder::GetDepthStencilState(
    uint8_t planes, bool is_copy) {
  NS::SharedPtr<MTL::DepthStencilState>& state =
      depth_stencil_states_[uint32_t(planes) << 1 | uint32_t(is_copy)];
  if (state) {
    return state.get();
  }
  const bool depth = (planes & edram_model::kPlaneDepth) != 0;
  const bool not_equal_test =
      is_copy && depth && ::cvars::depth_transfer_not_equal_test;
  const auto desc =
      NS::TransferPtr(MTL::DepthStencilDescriptor::alloc()->init());
  desc->setDepthCompareFunction(not_equal_test ? MTL::CompareFunctionNotEqual
                                               : MTL::CompareFunctionAlways);
  desc->setDepthWriteEnabled(depth);
  if (planes & edram_model::kPlaneStencil) {
    const auto stencil =
        NS::TransferPtr(MTL::StencilDescriptor::alloc()->init());
    // With the not-equal test, the stencil is replaced on depth failure too, so
    // that matching depth still gets its stencil written.
    stencil->setDepthFailureOperation(not_equal_test
                                          ? MTL::StencilOperationReplace
                                          : MTL::StencilOperationKeep);
    stencil->setDepthStencilPassOperation(MTL::StencilOperationReplace);
    desc->setFrontFaceStencil(stencil.get());
    desc->setBackFaceStencil(stencil.get());
  }
  state = NS::TransferPtr(device_->newDepthStencilState(desc.get()));
  return state.get();
}

}  // namespace metal
}  // namespace gpu
}  // namespace xe
