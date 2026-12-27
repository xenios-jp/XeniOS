/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_METAL_METAL_RESOLVE_ENCODER_H_
#define XENIA_GPU_METAL_METAL_RESOLVE_ENCODER_H_

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include "third_party/metal-cpp/Metal/Metal.hpp"
#include "xenia/gpu/draw_util.h"
#include "xenia/gpu/metal/metal_texture_cache.h"
#include "xenia/gpu/render_target_cache.h"

namespace xe {
namespace gpu {
namespace metal {

class MetalCommandProcessor;
class MetalRenderTargetCache;

// Laid out as XeTileResolveConstants in shaders/metal_tile_resolve.cs.metal,
// with its uint2 alignment.
struct alignas(8) TileResolveConstants {
  // The render target pixel of resolve pixel (0, 0).
  uint32_t origin[2];
  // The resolve rectangle, in pixels.
  uint32_t size[2];
  // Where the rectangle starts in the destination, in pixels.
  uint32_t dest_offset[2];
  uint32_t dest_pitch_macro_tiles;
  uint32_t dest_slice_pitch_macro_tiles;
  uint32_t dest_base;
  uint32_t dest_array;
  uint32_t dest_slice;
  // 0 for none, 1 for XeResolveSwapRedBlue_8_8_8_8, 2 for
  // XeResolveSwapRedBlue_2_10_10_10, 3 for XeResolveSwap4PixelsRedBlue64bpp,
  // 4 for a conversion's exchange of red and blue before it packs them.
  uint32_t swap;
  // XeEndianSwap32, of each dword at 64bpp.
  uint32_t swap_bytes_in_16;
  uint32_t swap_halves_in_32;
  // XeEndianSwap64's dword exchange for 8in64, before the 32-bit swaps.
  uint32_t exchange_dwords;
  // Of the destination, 0 for 8bpp to 3 for 64bpp.
  uint32_t bytes_per_block_log2;
  // The refreshed texture-cache textures' size, and the texel of resolve
  // pixel (0, 0).
  uint32_t refresh_size[2];
  uint32_t refresh_offset[2];
  // For conversions: the exponent bias factor's float bits, as XeResolveGetInfo
  // decodes them.
  uint32_t exp_bias_factor_bits;
  // The host sample a one-sample copy reads: 0 at 1x, the guest sample's
  // host index at 2x.
  uint32_t sample;
  uint32_t skip_guest_store;
};
static_assert(sizeof(TileResolveConstants) == 96);

// What a tile resolve leaves to the end of the pass, as earlier draws of the
// pass sampled textures it refreshes or accessed the memory it writes.
struct TileResolveRest {
  TileResolveConstants constants;
  struct Refresh {
    // The texture's refresh write view, by which it is found.
    NS::SharedPtr<MTL::Texture> view;
    MetalTextureCache::TextureImage image;
  };
  // Each takes its image if the dispatch wrote all of it, otherwise the
  // rectangle of the first one's image, the only one, is copied into them.
  std::vector<Refresh> refreshes;
  bool is_whole = false;
  // The output, at its offsets from staging_start, of the open submission.
  MTL::Buffer* staging = nullptr;
  NS::UInteger staging_offset = 0;
  uint32_t staging_start = 0;
  uint32_t staging_length = 0;
};

// Stateless-with-respect-to-pass-state encoder for Metal EDRAM resolves:
//   - Direct compute resolves reading host render targets directly.
//   - Open-pass tile-shader resolves reading on-chip tile memory via
//     imageblocks.
class MetalResolveEncoder {
 public:
  MetalResolveEncoder(MetalRenderTargetCache& render_target_cache,
                      MetalCommandProcessor& command_processor);
  ~MetalResolveEncoder();

  bool Initialize(MTL::Device* device);

  // EDRAM tiles to read.
  struct Tiles {
    uint32_t base = 0;
    uint32_t row_length_used;
    uint32_t rows;
    uint32_t pitch;
    // What the kernel counts the one at the base as.
    uint32_t first = 0;
    // The render targets owning them.
    std::vector<RenderTargetCache::ResolveCopyDumpRectangle> rectangles;
  };
  // What a resolve copies, for each of the ways to do it.
  struct Copy : Tiles {
    explicit Copy(const draw_util::ResolveInfo& resolve_info);

    draw_util::ResolveInfo info;
    draw_util::ResolveCopyShaderConstants constants;
    draw_util::ResolveCopyShaderIndex shader;
    // Every tile has an owner.
    bool is_owned = false;
    // A later one may replace all it writes, so the GPU needn't store it then.
    bool is_complete = false;
    // The textures it writes along with guest memory.
    MetalTextureCache::ResolveTextureRefreshTarget refresh_target;
  };

  // Reads the render targets into shared memory (and optional texture cache
  // refresh views). Tiles none of them owns are read as zeros.
  bool DirectResolveRenderTargets(const Copy& copy);
  // Writes the contents of the render targets to where they are in the EDRAM.
  void StoreEdram(MTL::Buffer* edram, MTL::CommandBuffer* command_buffer);

  // Executes a color resolve as a tile dispatch in the guest's open render
  // pass, reading pixels from tile memory instead of ending the pass.
  // Returns false if it can't, having encoded nothing.
  bool TileResolveInOpenPass(const Copy& copy);
  // Encodes the dispatch held back, before anything else in the pass.
  void FlushTileResolve(MTL::RenderCommandEncoder* encoder);
  bool HasHeldTileResolve() const { return held_tile_resolve_.has_value(); }
  // After the pass, what its tile resolves left to its end.
  void FinishTileResolves();
  bool HasUnfinishedTileResolves() const {
    return !tile_resolve_rests_.empty();
  }

 private:
  // The destination format of a tile resolve storing the render target's own
  // bits, as the dump shader packs them.
  static constexpr xenos::ColorFormat kTileResolveBits = xenos::ColorFormat(63);
  // What a tile kernel is compiled for.
  struct TileResolveKernel {
    // The render target's format, without the "as" ones.
    xenos::ColorRenderTargetFormat source;
    // The format the pixels are converted to with the arithmetic of the generic
    // copies, or kTileResolveBits.
    xenos::ColorFormat dest = kTileResolveBits;
    // Averaged, 1, 2 or 4.
    uint32_t samples = 1;
    // Of a fixed-point destination of a conversion, 0 to 3, a
    // xenos::SurfaceNumberFormat. XePackFixed takes the others as 0.
    uint32_t num_format = 0;
    // The bits of two 8_8_8_8 render targets in one dispatch.
    bool pair = false;
    auto operator<=>(const TileResolveKernel&) const = default;

    // The imageblock member type is half4 for the 16-bit float formats, float4
    // for the rest.
    bool IsHalfMember() const {
      return source == xenos::ColorRenderTargetFormat::k_16_16_FLOAT ||
             source == xenos::ColorRenderTargetFormat::k_16_16_16_16_FLOAT;
    }
  };
  // The kernel for a copy from the render target, or nothing where no kernel
  // gives the bits of the copy.
  std::optional<TileResolveKernel> GetTileResolveKernel(
      draw_util::ResolveCopyShaderIndex copy_shader,
      const draw_util::ResolveCopyShaderConstants& constants,
      xenos::MsaaSamples msaa_samples,
      xenos::ColorRenderTargetFormat owner) const;

  // Null if it can't be created or run on the tiles of the pass.
  MTL::RenderPipelineState* GetTileResolvePipeline(
      MTL::RenderCommandEncoder* encoder, uint32_t color_index,
      const TileResolveKernel& kernel, uint32_t sample_count,
      uint32_t refresh_count);
  void DispatchTileResolve(MTL::RenderCommandEncoder* encoder);

  // A resolve with everything but its dispatch encoded, which the next one may
  // share.
  struct HeldTileResolve {
    TileResolveConstants constants;
    NS::SharedPtr<MTL::Texture> refresh;
  };
  std::optional<HeldTileResolve> held_tile_resolve_;
  std::vector<TileResolveRest> tile_resolve_rests_;

  MetalRenderTargetCache& render_target_cache_;
  MetalCommandProcessor& command_processor_;
  MTL::Device* device_ = nullptr;

  static constexpr size_t kFromRenderTargetMaxSources = 4;
  // Two each of float, integer, multisampled float and multisampled integer.
  static constexpr uint32_t kFromRenderTargetTextureCount = 8;
  struct Source;
  std::vector<Source> GetSources(const Tiles& tiles) const;
  // The constants and the textures of resolve_from_rt.slang.
  struct SourceTable {
    std::array<uint32_t, 4 + 4 * kFromRenderTargetMaxSources> constants{};
    // Those of the sources, then the ones to refresh.
    std::array<MTL::Texture*,
               kFromRenderTargetTextureCount +
                   MetalTextureCache::ResolveTextureRefreshTarget::kMaxAliases +
                   1>
        textures{};
  };
  // For as many of the sources as fit, which it takes from the front.
  SourceTable GetSourceTable(const Tiles& tiles,
                             std::span<const Source>& sources) const;
  // The pipelines of kResolveKernels for all formats, null for those not
  // needed.
  static constexpr size_t kKernelCount = 14;
  std::array<NS::SharedPtr<MTL::ComputePipelineState>, kKernelCount> pipelines_;
  // A kernel's pipeline compiled for the formats, swap and sample selection of
  // the copy, or until that is ready, the one for all formats.
  // single_source: 0 for the source table, else the info dword of the only
  // source | 1 << 16.
  MTL::ComputePipelineState* GetPipeline(
      size_t kernel_index, uint32_t single_source,
      const draw_util::ResolveCopyShaderConstants& constants);
  struct SpecializedPipelineKey {
    uint32_t kernel_index;
    uint32_t single_source;
    // The function constants 1 and 2 of resolve.xesli.
    uint32_t formats;
    uint32_t edram_format;
    auto operator<=>(const SpecializedPipelineKey&) const = default;
  };
  // Compiled asynchronously, null until done.
  std::map<SpecializedPipelineKey,
           std::unique_ptr<std::atomic<MTL::ComputePipelineState*>>>
      specialized_pipelines_;
  std::atomic<uint32_t> specialized_compiles_{0};

  // Tile resolve library and pipelines (on-chip open-pass resolves).
  NS::SharedPtr<MTL::Library> tile_resolve_library_;
  NS::SharedPtr<MTL::ComputePipelineState> staged_copy_pipeline_;
  struct TileResolvePipelineKey {
    std::array<MTL::PixelFormat, xenos::kMaxColorRenderTargets> color_formats;
    uint32_t color_index;
    TileResolveKernel kernel;
    uint32_t sample_count;
    uint32_t refresh_count;
    auto operator<=>(const TileResolvePipelineKey&) const = default;
  };
  std::map<TileResolvePipelineKey, NS::SharedPtr<MTL::RenderPipelineState>>
      tile_resolve_pipelines_;
};

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_METAL_METAL_RESOLVE_ENCODER_H_
