/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_METAL_METAL_TRANSFER_ENCODER_H_
#define XENIA_GPU_METAL_METAL_TRANSFER_ENCODER_H_

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <unordered_map>
#include <vector>

#include "third_party/metal-cpp/Metal/Metal.hpp"
#include "xenia/gpu/edram_transfer_shader.h"
#include "xenia/gpu/metal/edram_model.h"
#include "xenia/gpu/metal/metal_render_target_cache.h"
#include "xenia/gpu/xenos.h"

namespace xe {
namespace gpu {
namespace metal {

class MetalCommandProcessor;

// The transfer emitter numbers its descriptor sets densely and puts at most two
// textures in each.
constexpr uint32_t kTransferDescriptorSetCount = 2;
constexpr uint32_t kTransferBindingsPerSet = 2;

// Direct Metal binding slots for the spirv2air-compiled transfer fragment
// shaders.
constexpr uint32_t kTransferMslPushConstantBufferIndex = 0;
constexpr uint32_t TransferMslTextureIndex(uint32_t set, uint32_t binding) {
  return set * kTransferBindingsPerSet + binding;
}

// Matches TransferVertexConstants in the transfer library's MSL.
struct TransferVertexConstants {
  float pixel_to_ndc_x;
  float pixel_to_ndc_y;
};

// Draws what waits in the render targets (edram_model.h).
class MetalTransferEncoder {
 public:
  using RenderTargetKey = MetalRenderTargetCache::RenderTargetKey;
  using MetalRenderTarget = MetalRenderTargetCache::MetalRenderTarget;
  using Piece = edram_model::Piece;
  using PieceDraw = MetalRenderTargetCache::PieceDraw;

  using PassFormats = MetalRenderTargetCache::PassFormats;

  // What a pipeline writes to one attachment.
  enum class Content : uint8_t { kCopy, kColor, kColorUint, kDepth };
  struct PipelineKey {
    // For a copy, otherwise empty.
    EdramTransferShaderKey shader_key;
    Content content = Content::kCopy;
    uint32_t color_index = 0;
    PassFormats formats;
    std::strong_ordering operator<=>(const PipelineKey&) const = default;
  };

  MetalTransferEncoder(MTL::Device* device,
                       MetalRenderTargetCache& render_target_cache,
                       MetalCommandProcessor& command_processor);

  // The host depth of guest depth and stencil bits.
  static float GetHostDepth(xenos::DepthRenderTargetFormat format,
                            uint32_t depth_stencil);
  // The color of guest bits in the view the guest's draws write. False if
  // writing it isn't known to give the same bits again.
  static bool GetColor(xenos::ColorRenderTargetFormat format, uint64_t bits,
                       float color_out[4]);

  // Whether the piece can be drawn through the view the guest's draws write,
  // with the render target at the index. If not, it needs a pass of its own.
  bool CanDrawInGuestPass(RenderTargetKey key, const Piece& piece,
                          uint32_t color_index) const;
  // Makes the draws of the pieces, all but encoding them. The color is written
  // through the guest's view in its pass, and the transfer one otherwise. The
  // render target's own depth is read from its spare texture.
  bool GetPieceDraws(MetalRenderTarget& render_target,
                     std::span<const Piece> pieces, bool in_guest_pass,
                     uint32_t color_index, const PassFormats& formats,
                     std::vector<PieceDraw>& draws_out);
  // Changes the encoder's state, which has to be what a pass begins with for
  // culling, filling, depth bias, depth clipping and the stencil reference. The
  // texture gives the size of the render target, and the pass may end above its
  // bottom.
  static void EncodePieceDraws(MTL::RenderCommandEncoder* encoder,
                               std::span<const PieceDraw> draws,
                               MTL::Texture* texture, uint32_t area_height);

  MTL::RenderPipelineState* GetPipeline(const PipelineKey& key);

 private:
  bool TransferDrawsSamplesSeparately(EdramTransferShaderKey key) const;
  EdramTransferShaderKey GetTransferShaderKey(
      RenderTargetKey source_key, RenderTargetKey dest_key,
      const RenderTargetKey* host_depth_source_key,
      uint32_t dest_color_rt_index, int32_t tile_offset,
      bool converts_values) const;
  bool GetCopyDraw(const MetalRenderTarget& render_target, const Piece& piece,
                   bool in_guest_pass, PipelineKey& pipeline_key,
                   PieceDraw& draw_out);
  bool GetValueDraw(const MetalRenderTarget& render_target, const Piece& piece,
                    bool in_guest_pass, PipelineKey& pipeline_key,
                    PieceDraw& draw_out) const;
  MTL::DepthStencilState* GetDepthStencilState(uint8_t planes, bool is_copy);

  MTL::Function* GetOrCreateTransferFragmentFunction(
      EdramTransferShaderKey key);

  MetalRenderTargetCache& render_target_cache_;
  MetalCommandProcessor& command_processor_;
  MTL::Device* device_;

  std::map<PipelineKey, NS::SharedPtr<MTL::RenderPipelineState>> pipelines_;
  std::unordered_map<EdramTransferShaderKey, NS::SharedPtr<MTL::Function>,
                     EdramTransferShaderKey::Hasher>
      transfer_fragment_functions_;
  NS::SharedPtr<MTL::Library> transfer_library_;
  // By the planes and whether they are copied.
  std::unordered_map<uint32_t, NS::SharedPtr<MTL::DepthStencilState>>
      depth_stencil_states_;
};

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_METAL_METAL_TRANSFER_ENCODER_H_
