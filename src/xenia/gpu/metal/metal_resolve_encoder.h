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
#include <filesystem>
#include <map>
#include <memory>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include "third_party/metal-cpp/Metal/Metal.hpp"
#include "xenia/gpu/draw_util.h"
#include "xenia/gpu/metal/metal_texture_cache.h"

namespace xe {
namespace gpu {
namespace metal {

class MetalCommandProcessor;
class MetalRenderTargetCache;

// Laid out as XeTileResolveConstants in shaders/metal_tile_resolve.cs.metal.
struct TileResolveConstants {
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
  // XeResolveSwapRedBlue_2_10_10_10, 3 for XeResolveSwap4PixelsRedBlue64bpp.
  uint32_t swap;
  // XeEndianSwap32, of each dword at 64bpp.
  uint32_t swap_bytes_in_16;
  uint32_t swap_halves_in_32;
  // XeEndianSwap64's dword exchange for 8in64, before the 32-bit swaps.
  uint32_t exchange_dwords;
  // 2 for 32bpp, 3 for 64bpp.
  uint32_t bytes_per_block_log2;
  // The refreshed texture-cache textures' size, and the texel of resolve
  // pixel (0, 0).
  uint32_t refresh_size[2];
  uint32_t refresh_offset[2];
  // The 16_16_16_16 conversion: the destination's number format, and the
  // exponent bias factor's float bits, as XeResolveGetInfo decodes them.
  uint32_t num_format;
  uint32_t exp_bias_factor_bits;
  // The host sample a one-sample copy reads: 0 at 1x, the guest sample's
  // host index at 2x.
  uint32_t sample;
  uint32_t skip_guest_store;
};
// The shader struct's size, a multiple of its uint2 alignment.
static_assert(sizeof(TileResolveConstants) == 96);

// What a tile resolve leaves to the end of the pass. Its refresh of textures an
// earlier draw of the pass sampled, written to a scratch texture of their shape
// in the pass and copied into them when it ends (or swapped in directly when
// every texel was written), and its output, when draws of the pass read the
// destination.
struct PostPassTileResolveCopy {
  // Retained, back to refresh_scratch_pool_ after the copy is encoded.
  MTL::Texture* scratch = nullptr;
  std::vector<NS::SharedPtr<MTL::Texture>> destinations;
  uint32_t origin_x = 0;
  uint32_t origin_y = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  struct Swap {
    // The texture's refresh write view, by which it is found.
    NS::SharedPtr<MTL::Texture> write_view;
    std::unique_ptr<MetalTextureCache::ResolveRefreshStorage> storage;
  };
  std::vector<Swap> swaps;
  // A tile resolve whose destination draws of the pass read writes its output
  // to this buffer (retained, back to the encoder's pool after the copy), at
  // its offsets from staging_start, and it is stored to the destination when
  // the pass ends, with the tile kernel's constants.
  MTL::Buffer* staging = nullptr;
  uint32_t staging_start = 0;
  uint32_t staging_length = 0;
  TileResolveConstants staging_constants{};
  // The resolves left to the pass end before it, which run first.
  size_t post_pass_resolves_before = 0;
};

// Stateless-with-respect-to-pass-state encoder for Metal EDRAM resolves:
//   - Direct compute resolves reading host render targets directly.
//   - Open-pass tile-shader resolves reading on-chip tile memory via
//     imageblocks.
//   - EDRAM buffer compute resolves (generic + specialized pipelines).
class MetalResolveEncoder {
 public:
  MetalResolveEncoder(MetalRenderTargetCache& render_target_cache,
                      MetalCommandProcessor& command_processor);
  ~MetalResolveEncoder();

  bool Initialize(MTL::Device* device, bool draw_resolution_scaled);
  void Shutdown();
  void InitializeResolveHistory(const std::filesystem::path& directory);

  // Read the render targets directly into shared memory (and optional texture
  // cache refresh views) without dumping to the EDRAM buffer. Returns false if
  // the caller should fall back to the EDRAM round trip.
  bool DirectResolveRenderTargets(
      const draw_util::ResolveInfo& resolve_info,
      draw_util::ResolveCopyShaderIndex copy_shader,
      const draw_util::ResolveCopyShaderConstants& copy_shader_constants,
      uint32_t dump_base, uint32_t dump_row_length_used, uint32_t dump_rows,
      uint32_t dump_pitch, uint32_t group_count_x, uint32_t group_count_y,
      MTL::CommandBuffer* command_buffer,
      std::span<MTL::Texture* const> refresh_textures = {},
      uint32_t refresh_offset_x = 0, uint32_t refresh_offset_y = 0,
      bool refresh_depth_float = false, uint32_t refresh_raw_count = 0);

  // Executes a color resolve as a tile dispatch in the guest's open render
  // pass, reading pixels from tile memory instead of ending the pass.
  // Returns nullptr on success, or a static reason string on fallback (having
  // encoded nothing). If the dispatch requires a post-pass refresh copy/swap,
  // it is returned via |refresh_copy_out| and |has_refresh_copy_out|.
  const char* TileResolveInOpenPass(
      const draw_util::ResolveInfo& resolve_info,
      draw_util::ResolveCopyShaderIndex copy_shader,
      const draw_util::ResolveCopyShaderConstants& copy_shader_constants,
      uint32_t dump_base, uint32_t dump_row_length_used, uint32_t dump_rows,
      uint32_t dump_pitch, std::span<MTL::Texture* const> refresh_textures,
      uint32_t refresh_offset_x, uint32_t refresh_offset_y,
      size_t post_pass_resolves_count,
      PostPassTileResolveCopy* refresh_copy_out, bool* has_refresh_copy_out,
      bool& keep_source_out);

  // Stores the output of a tile resolve left in a staging buffer to its
  // destination, and gives the buffer back.
  void CopyStagedTileResolve(MTL::CommandBuffer* command_buffer,
                             PostPassTileResolveCopy& copy);
  void ReleaseTileResolveStaging(MTL::Buffer* staging);
  // Frees the staging buffers no tile resolve took in the last frame.
  void TrimTileResolveStaging();
  void FlushTileResolve(MTL::RenderCommandEncoder* encoder);

  // Selects the compute pipeline for resolving out of the EDRAM buffer.
  MTL::ComputePipelineState* GetEdramResolvePipeline(
      draw_util::ResolveCopyShaderIndex copy_shader,
      const draw_util::ResolveCopyShaderConstants& copy_constants,
      bool draw_resolution_scaled) const;

  static bool SupportsDirectResolveRefreshExpBias(
      draw_util::ResolveCopyShaderIndex copy_shader,
      const draw_util::ResolveCopyShaderConstants& copy_constants);
  static bool IsFull32RGB10FourSampleAverage(
      draw_util::ResolveCopyShaderIndex copy_shader,
      const draw_util::ResolveCopyShaderConstants& copy_constants);

 private:
  MTL::Library* GetTileResolveLibrary();
  MTL::ComputePipelineState* GetStagedCopyPipeline();
  // A private buffer of at least the length, from the free ones if one fits.
  MTL::Buffer* AcquireTileResolveStaging(uint32_t length);
  enum class TileResolveKernel : uint32_t {
    // Bit copies of one sample, as the dump shader packs them, last of
    // 8_8_8_8_GAMMA (RGBA16Unorm), 2_10_10_10 (RGB10A2Unorm) and
    // 2_10_10_10_FLOAT (RGBA16Float) render targets.
    k8888,
    k16_16Float,
    k32Float,
    k16_16_16_16Float,
    k32_32Float,
    k8888Gamma,
    kRGB10,
    kRGB10Float,
    // The conversions, from kFirstConversion, each for one copy only.
    // IsFull64RGBA16OneSample's.
    k16_16_16_16,
    // IsFull32RGBA8FourSampleAverage's average, of an 8_8_8_8 or an
    // 8_8_8_8_GAMMA (RGBA16Unorm) render target.
    k8888Average4,
    k8888GammaAverage4,
    // IsFull32RGB10FourSampleAverage's average, of a 2_10_10_10 render target
    // (RGB10A2Unorm).
    kRGB10Average4,
    // IsFull32RGB10FloatOneSample's, of a 2_10_10_10_FLOAT render target into
    // 2_10_10_10.
    kRGB10FloatToRGB10,
    // IsFull32RGB10FourSampleAverage's average of a 2_10_10_10_FLOAT render
    // target (RGBA16Float) resolved as 2_10_10_10: each sample's 7e3 bits, as
    // the dump packs them, read as unsigned fractions.
    kRGB10FloatAsRGB10Average4,
    // IsFull32RGBA8TwoSampleAverage's average, of an 8_8_8_8 render target.
    k8888Average2,
    // IsFull64RGB10FloatToRGBA16OneSample's conversion of a 2_10_10_10_FLOAT
    // render target into 16_16_16_16_FLOAT.
    kRGB10FloatToRGBA16Float,
    // IsFull32RGB10FloatFourSampleAverage's average of a 2_10_10_10_FLOAT
    // render target (RGBA16Float) into 2_10_10_10, of the unpacked 7e3 values.
    kRGB10FloatAverage4,
    kRGBA16FloatToFixed,
    kRGB10Average2,
    kFloatToHalf2,
    kRG16ToR16F,
    kFloatToHalf4,
    k8888Pair,
    // Any other one-sample copy of a color format into an 8, 32 or 64bpp one,
    // with the arithmetic of the generic copies, compiled for its formats.
    kConvertTo8,
    kConvertTo32,
    kConvertTo64,
    kCount,
    kFirstConversion = k16_16_16_16,
  };

  enum class DirectResolveKind : uint32_t {
    kRgb10_4x,
    kFull32_1x,
    kRgb10f_1x,
    kRgba16_1x,
    kRgb10fRgba16_1x,
    kRgb10fRgba16_Msaa,
    kRgb10fRgba16_4xFrom1x,
    kCount,
  };

  MTL::RenderPipelineState* GetOrCreateTileResolvePipeline(
      MTL::RenderPassDescriptor* pass_descriptor, uint32_t color_index,
      TileResolveKernel kernel, uint32_t sample_count, uint32_t refresh_count,
      uint32_t conversion);

  // The first resolve has bound its resources. Only the dispatch is pending,
  // and only in a pass that must end before another draw.
  struct PendingTileResolve {
    MTL::RenderCommandEncoder* encoder = nullptr;
    MTL::Buffer* dest = nullptr;
    NS::SharedPtr<MTL::Texture> refresh;
    TileResolveConstants constants{};
  } pending_tile_;

  MetalRenderTargetCache& render_target_cache_;
  MetalCommandProcessor& command_processor_;
  MTL::Device* device_ = nullptr;

  // Generic EDRAM resolve compute pipelines indexed by ResolveCopyShaderIndex.
  std::array<MTL::ComputePipelineState*,
             size_t(draw_util::ResolveCopyShaderIndex::kCount)>
      resolve_pipelines_{};
  std::array<MTL::ComputePipelineState*,
             size_t(draw_util::ResolveCopyShaderIndex::kCount)>
      resolve_scaled_pipelines_{};
  // Direct render-target resolve pipelines: [kind * 2 + (refresh ? 1 : 0)].
  std::array<MTL::ComputePipelineState*, size_t(DirectResolveKind::kCount) * 2>
      direct_resolve_pipelines_{};
  // The generic copies reading render targets rather than their dump
  // (resolve_from_rt.slang), created on first use.
  enum FromRenderTargetPipeline : int32_t {
    kFromRenderTargetFull8bpp,
    kFromRenderTargetFull16bpp,
    kFromRenderTargetFull32bpp,
    kFromRenderTargetFull32bppRefresh,
    kFromRenderTargetFull64bpp,
    kFromRenderTargetFull64bppRefresh,
    kFromRenderTargetFull128bpp,
    kFromRenderTargetFast32bpp1x2x,
    kFromRenderTargetFast32bpp4x,
    kFromRenderTargetFast64bpp1x2x,
    kFromRenderTargetFast64bpp4x,
    // At the end, as the resolve history has the indices of the others.
    kFromRenderTargetFull8bppRefresh,
    kFromRenderTargetFull16bppRefresh,
    kFromRenderTargetPipelineCount,
  };
  static constexpr size_t kFromRenderTargetMaxSources = 4;
  // Two each of float, integer, multisampled float and multisampled integer
  // color, then depth and stencil, 1x and multisampled.
  static constexpr uint32_t kFromRenderTargetTextureDepth = 8;
  static constexpr uint32_t kFromRenderTargetTextureCount = 12;
  // The pipeline of the source table, for any formats.
  MTL::ComputePipelineState* GetFromRenderTargetPipeline(size_t index);
  // The pipeline compiled for the formats, swap and sample selection of the
  // copy, or null until it's ready, or if it can't be created - the general one
  // copies the same then.
  // index: a FromRenderTargetPipeline, or kFromRenderTargetPipelineCount + an
  // index in direct_resolve_pipelines_.
  // single_source: 0 for the source table, else the info dword of the only
  // source | 1 << 16.
  MTL::ComputePipelineState* GetSpecializedPipeline(
      size_t index, uint32_t single_source,
      const draw_util::ResolveCopyShaderConstants& constants);
  std::unordered_map<uint32_t, MTL::ComputePipelineState*>
      from_render_target_pipelines_;
  struct SpecializedPipelineKey {
    uint32_t index;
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
  size_t resolve_tables_created_ = 0;
  struct Preparation;
  std::unique_ptr<Preparation> preparation_;
  // One per kResolveSpecializations entry, in its order.
  std::vector<MTL::ComputePipelineState*> resolve_specialized_pipelines_;

  // Tile resolve library and pipelines (on-chip open-pass resolves).
  MTL::Library* tile_resolve_library_ = nullptr;
  bool tile_resolve_library_failed_ = false;
  MTL::ComputePipelineState* staged_copy_pipeline_ = nullptr;
  bool staged_copy_pipeline_failed_ = false;
  // Free staging buffers, with the frame each was given back in.
  std::vector<std::pair<MTL::Buffer*, uint64_t>> staging_pool_;
  uint64_t staging_frame_ = 0;
  std::unordered_map<uint64_t, MTL::RenderPipelineState*>
      tile_resolve_pipelines_;
};

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_METAL_METAL_RESOLVE_ENCODER_H_
