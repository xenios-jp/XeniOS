/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/metal/metal_resolve_encoder.h"
#include "xenia/gpu/metal/deferred_resolve.h"

#include <dispatch/dispatch.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "xenia/base/assert.h"
#include "xenia/base/logging.h"
#include "xenia/base/math.h"
#include "xenia/base/profiling.h"
#include "xenia/gpu/metal/metal_buffer_hazards.h"
#include "xenia/gpu/metal/metal_command_processor.h"
#include "xenia/gpu/metal/metal_render_target_cache.h"
#include "xenia/gpu/metal/metal_shared_memory.h"
#include "xenia/gpu/metal/metal_texture_cache.h"
#include "xenia/gpu/metal/metal_transfer_encoder.h"
#include "xenia/gpu/metal/metal_util.h"
#include "xenia/gpu/shaders/bytecode/metal/metal_tile_resolve_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_from_rt_128bpp_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_from_rt_16bpp_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_from_rt_16bpp_refresh_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_from_rt_32bpp_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_from_rt_32bpp_refresh_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_from_rt_64bpp_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_from_rt_64bpp_refresh_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_from_rt_8bpp_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_from_rt_8bpp_refresh_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_from_rt_bits_32bpp_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_from_rt_bits_32bpp_refresh_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_from_rt_bits_64bpp_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_from_rt_bits_64bpp_refresh_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/resolve_from_rt_edram_cs.h"
#include "xenia/gpu/xenos.h"

namespace xe {
namespace gpu {
namespace metal {

namespace {

constexpr uint32_t kInternalComputeSliceAlignment = 256;

using Format = xenos::ColorRenderTargetFormat;
using Samples = xenos::MsaaSamples;

struct ResolveKernel {
  const uint8_t* metallib;
  size_t metallib_size;
  const char* name;
};
#define XE_RESOLVE_KERNEL(name) \
  {name##_cs_metallib, sizeof(name##_cs_metallib), #name}
// Without and with a refresh of the destination's textures.
#define XE_RESOLVE_KERNELS(name) \
  XE_RESOLVE_KERNEL(name), XE_RESOLVE_KERNEL(name##_refresh)
constexpr ResolveKernel kResolveKernels[] = {
    XE_RESOLVE_KERNELS(resolve_from_rt_bits_32bpp),
    XE_RESOLVE_KERNELS(resolve_from_rt_bits_64bpp),
    XE_RESOLVE_KERNELS(resolve_from_rt_8bpp),
    XE_RESOLVE_KERNELS(resolve_from_rt_16bpp),
    XE_RESOLVE_KERNELS(resolve_from_rt_32bpp),
    XE_RESOLVE_KERNELS(resolve_from_rt_64bpp),
    // No texture a resolve refreshes has 128 bits per texel.
    XE_RESOLVE_KERNEL(resolve_from_rt_128bpp),
    {},
};
#undef XE_RESOLVE_KERNELS
#undef XE_RESOLVE_KERNEL
// By draw_util::ResolveCopyShaderIndex: which of the copies out of render
// targets does it, and how many pixels each of its threads.
struct FromRenderTargetCopy {
  uint8_t index;
  uint8_t pixels_log2;
};
constexpr FromRenderTargetCopy kFromRenderTargetCopies[] = {
    {0, 2}, {0, 2}, {1, 1}, {1, 1}, {2, 3}, {3, 2}, {4, 2}, {5, 2}, {6, 1}};
constexpr size_t kCopyShaderCount = std::size(kFromRenderTargetCopies);
static_assert(kCopyShaderCount ==
              size_t(draw_util::ResolveCopyShaderIndex::kFull128bpp) + 1);

// XE_RESOLVE_FROM_RT_PACK_*, and whether the copies read the render target's
// integers rather than its floats or depth.
struct FromRenderTargetSource {
  uint32_t pack;
  bool is_integer;
};
FromRenderTargetSource GetFromRenderTargetSource(const auto& key) {
  if (key.is_depth) {
    return {key.GetDepthFormat() == xenos::DepthRenderTargetFormat::kD24FS8
                ? 8u
                : 7u,
            false};
  }
  switch (key.GetColorFormat()) {
    case Format::k_2_10_10_10:
    case Format::k_2_10_10_10_AS_10_10_10_10:
      return {5, false};
    case Format::k_2_10_10_10_FLOAT:
    case Format::k_2_10_10_10_FLOAT_AS_16_16_16_16:
      return {6, false};
    case Format::k_16_16:
    case Format::k_16_16_FLOAT:
      return {1, true};
    case Format::k_16_16_16_16:
    case Format::k_16_16_16_16_FLOAT:
      return {2, true};
    case Format::k_32_FLOAT:
      return {0, true};
    case Format::k_32_32_FLOAT:
      return {3, true};
    default:
      // 8_8_8_8 and 8_8_8_8_GAMMA, which is stored the same.
      return {4, false};
  }
}

}  // namespace

MetalResolveEncoder::MetalResolveEncoder(
    MetalRenderTargetCache& render_target_cache,
    MetalCommandProcessor& command_processor)
    : render_target_cache_(render_target_cache),
      command_processor_(command_processor) {}

MetalResolveEncoder::~MetalResolveEncoder() {
  // The compiles store into the map's values.
  while (specialized_compiles_.load()) {
    std::this_thread::yield();
  }
  for (auto& [key, pipeline] : specialized_pipelines_) {
    if (MTL::ComputePipelineState* pso = pipeline->load()) {
      pso->release();
    }
  }
}

bool MetalResolveEncoder::Initialize(MTL::Device* device) {
  static_assert(std::size(kResolveKernels) == kKernelCount);
  device_ = device;
  // The compiler takes a while for each, so all at once.
  dispatch_apply(kKernelCount, DISPATCH_APPLY_AUTO, ^(size_t index) {
    const ResolveKernel& kernel = kResolveKernels[index];
    if (!kernel.metallib) {
      return;
    }
    ScopedAutoreleasePool pool;
    // Undefined, the function constants leave the formats and the source to the
    // constants of the resolve.
    const auto any =
        NS::TransferPtr(MTL::FunctionConstantValues::alloc()->init());
    pipelines_[index] =
        NS::TransferPtr(CreateComputePipelineFromEmbeddedLibrary(
            device_, kernel.metallib, kernel.metallib_size, kernel.name,
            "entry_xe", any.get()));
  });
  for (size_t i = 0; i < kKernelCount; ++i) {
    if (kResolveKernels[i].metallib && !pipelines_[i]) {
      XELOGE("Metal: failed to initialize resolve compute pipelines");
      return false;
    }
  }
  tile_resolve_library_ = NS::TransferPtr(CreateLibraryFromEmbeddedMetallib(
      device_, metal_tile_resolve_cs_metallib,
      sizeof(metal_tile_resolve_cs_metallib), "metal_tile_resolve"));
  staged_copy_pipeline_ =
      NS::TransferPtr(CreateComputePipelineFromEmbeddedLibrary(
          device_, metal_tile_resolve_cs_metallib,
          sizeof(metal_tile_resolve_cs_metallib), "metal_tile_resolve",
          "xe_tile_resolve_copy_staged"));
  return true;
}

MetalResolveEncoder::Copy::Copy(const draw_util::ResolveInfo& resolve_info)
    : info(resolve_info) {
  uint32_t group_count_x, group_count_y;
  shader = info.GetCopyShader(1, 1, constants, group_count_x, group_count_y);
  if (!info.IsCopyingDepth()) {
    constants.dest_relative.coordinate_info.exact_unorm8_average = 1;
  }
  info.GetCopyEdramTileSpan(base, row_length_used, rows, pitch);
  first = base - constants.dest_relative.edram_info.base_tiles;
}

MTL::ComputePipelineState* MetalResolveEncoder::GetPipeline(
    size_t kernel_index, uint32_t single_source,
    const draw_util::ResolveCopyShaderConstants& constants) {
  MTL::ComputePipelineState* general_pipeline = pipelines_[kernel_index].get();
  if (!general_pipeline) {
    return nullptr;
  }
  // As resolve.xesli takes them apart: the destination's endianness, array
  // flag, format, number format and swap with the sample selection, and the
  // source's sample count, depth flag, format and gamma decoding. Bit 27, which
  // none of them uses, tells the formats from an undefined constant.
  const auto& dest_relative = constants.dest_relative;
  const SpecializedPipelineKey key = {
      uint32_t(kernel_index), single_source,
      (dest_relative.dest_info.value & 0x0100FF8Fu) |
          (dest_relative.dest_coordinate_info.packed & 0x70000000u) |
          (UINT32_C(1) << 27),
      dest_relative.edram_info.packed & 0xFC001C00u};
  auto [it, inserted] = specialized_pipelines_.emplace(key, nullptr);
  if (!inserted) {
    MTL::ComputePipelineState* pipeline = it->second->load();
    return pipeline ? pipeline : general_pipeline;
  }
  it->second =
      std::make_unique<std::atomic<MTL::ComputePipelineState*>>(nullptr);
  const ResolveKernel& kernel = kResolveKernels[kernel_index];
  const auto library = NS::TransferPtr(CreateLibraryFromEmbeddedMetallib(
      device_, kernel.metallib, kernel.metallib_size, kernel.name));
  if (!library) {
    return general_pipeline;
  }
  // Compiled for the formats, and with a single source for its format, sample
  // count and view, without the others' branches and the source table lookup -
  // in the background, the general pipeline doing the copies until it's ready.
  const auto constant_values =
      NS::TransferPtr(MTL::FunctionConstantValues::alloc()->init());
  if (single_source) {
    constant_values->setConstantValue(&key.single_source, MTL::DataTypeUInt,
                                      NS::UInteger(0));
  }
  constant_values->setConstantValue(&key.formats, MTL::DataTypeUInt,
                                    NS::UInteger(1));
  constant_values->setConstantValue(&key.edram_format, MTL::DataTypeUInt,
                                    NS::UInteger(2));
  NS::Error* error = nullptr;
  if (const auto function = NS::TransferPtr(library->newFunction(
          NS::String::string("entry_xe", NS::UTF8StringEncoding),
          constant_values.get(), &error))) {
    std::atomic<MTL::ComputePipelineState*>* result = it->second.get();
    specialized_compiles_.fetch_add(1);
    device_->newComputePipelineState(
        function.get(),
        [this, result](MTL::ComputePipelineState* pipeline, NS::Error*) {
          if (pipeline) {
            pipeline->retain();
          }
          result->store(pipeline);
          specialized_compiles_.fetch_sub(1);
        });
  }
  return general_pipeline;
}

// Tiles following each other both in what is read and in a render target.
struct MetalResolveEncoder::Source {
  MetalRenderTargetCache::MetalRenderTarget* render_target;
  uint32_t begin;
  uint32_t end;
  // In the render target.
  uint32_t rt_begin;
};

std::vector<MetalResolveEncoder::Source> MetalResolveEncoder::GetSources(
    const Tiles& tiles) const {
  const uint32_t tile_count = render_target_cache_.edram_tile_count();
  std::vector<Source> sources;
  for (const RenderTargetCache::ResolveCopyDumpRectangle& rectangle :
       tiles.rectangles) {
    auto* const rt = static_cast<MetalRenderTargetCache::MetalRenderTarget*>(
        rectangle.render_target);
    const MetalRenderTargetCache::RenderTargetKey rt_key = rt->key();
    uint32_t begin = tiles.first + rectangle.row_first * tiles.pitch +
                     rectangle.row_first_start;
    const uint32_t end =
        tiles.first + (rectangle.row_first + rectangle.rows - 1) * tiles.pitch +
        rectangle.row_last_end;
    while (begin < end) {
      // The bands of a strip-merged one really are past the EDRAM size.
      const uint32_t tile = tiles.base - tiles.first + begin;
      const uint32_t rt_begin =
          rt_key.GetNonWrappedTileIndex(
              rt_key.strip_merged ? tile : tile & (tile_count - 1),
              tile_count) -
          rt_key.base_tiles;
      const uint32_t part_end =
          rt_key.strip_merged
              ? end
              : std::min(end, begin + tile_count - rt_begin % tile_count);
      sources.push_back({rt, begin, part_end, rt_begin});
      begin = part_end;
    }
  }
  return sources;
}

MetalResolveEncoder::SourceTable MetalResolveEncoder::GetSourceTable(
    const Tiles& tiles, std::span<const Source>& sources) const {
  SourceTable table;
  auto& [constants, textures] = table;
  uint32_t source_count = 0;
  for (; !sources.empty() && source_count < kFromRenderTargetMaxSources;
       sources = sources.subspan(1)) {
    const auto [rt, begin, end, rt_begin] = sources.front();
    const MetalRenderTargetCache::RenderTargetKey rt_key = rt->key();
    const uint32_t rt_pitch = rt_key.GetPitchTiles();
    const FromRenderTargetSource source = GetFromRenderTargetSource(rt_key);
    MTL::Texture* texture =
        source.is_integer ? rt->transfer_texture() : rt->texture();
    // Two slots for each kind of texture, depth taking a float one and the
    // integer one with the same number, the same render target sharing them.
    MTL::Texture* const of_kind[] = {source.is_integer ? nullptr : texture,
                                     source.is_integer ? texture
                                     : rt_key.is_depth ? rt->stencil_texture()
                                                       : nullptr};
    if (!texture || end > 0xFFFF || (rt_key.is_depth && !of_kind[1])) {
      XELOGE("MetalResolve: no texture of a render target to resolve");
      continue;
    }
    MTL::Texture** const slots =
        &textures[rt_key.msaa_samples != xenos::MsaaSamples::k1X ? 4 : 0];
    auto fits = [&](uint32_t slot) {
      for (uint32_t kind = 0; kind < 2; ++kind) {
        MTL::Texture* const bound = slots[kind * 2 + slot];
        if (bound && of_kind[kind] && bound != of_kind[kind]) {
          return false;
        }
      }
      return true;
    };
    const uint32_t slot = fits(0) ? 0 : 1;
    if (!fits(slot)) {
      break;
    }
    for (uint32_t kind = 0; kind < 2; ++kind) {
      if (of_kind[kind]) {
        slots[kind * 2 + slot] = of_kind[kind];
      }
    }

    uint32_t* source_constants = &constants[4 + 4 * source_count++];
    source_constants[0] = begin | (end << 16);
    source_constants[1] = ((rt_begin - begin) & 0xFFFF) | (rt_pitch << 16);
    source_constants[2] =
        source.pack | (uint32_t(rt_key.msaa_samples) << 8) | (slot << 12);
    // With the resolve's pitch, and its rows of tiles inside the render
    // target's, the pixels only differ by an offset.
    const uint32_t first_column = tiles.first % tiles.pitch;
    const int32_t columns_off =
        int32_t(rt_begin % rt_pitch) -
        int32_t(first_column + (begin - tiles.first) % tiles.pitch);
    const int32_t rows_off = int32_t(rt_begin / rt_pitch) -
                             int32_t(tiles.first / tiles.pitch +
                                     (begin - tiles.first) / tiles.pitch);
    if (rt_pitch == tiles.pitch && int32_t(first_column) + columns_off >= 0 &&
        int32_t(first_column + tiles.row_length_used) + columns_off <=
            int32_t(rt_pitch) &&
        rows_off > -0x800 && rows_off < 0x800) {
      const int32_t x =
          columns_off *
          int32_t(xenos::kEdramTileWidthSamples >>
                  (uint32_t(rt_key.Is64bpp()) +
                   uint32_t(rt_key.msaa_samples >= xenos::MsaaSamples::k4X)));
      const int32_t y = rows_off * int32_t(xenos::kEdramTileHeightSamples >>
                                           uint32_t(rt_key.msaa_samples >=
                                                    xenos::MsaaSamples::k2X));
      source_constants[1] = (uint32_t(x) & 0xFFFF) | (uint32_t(y) << 16);
      source_constants[2] |= UINT32_C(1) << 13;
    }
  }
  constants[1] = source_count |
                 (uint32_t(!::cvars::depth_float24_convert_in_pixel_shader &&
                           ::cvars::depth_float24_round)
                  << 8) |
                 (draw_util::GetD3D10SampleIndexForGuest2xMSAA(0, true) << 16) |
                 (draw_util::GetD3D10SampleIndexForGuest2xMSAA(1, true) << 20);
  return table;
}

void MetalResolveEncoder::StoreEdram(MTL::Buffer* edram,
                                     MTL::CommandBuffer* command_buffer) {
  ScopedAutoreleasePool autorelease_pool;
  const auto any =
      NS::TransferPtr(MTL::FunctionConstantValues::alloc()->init());
  const auto pipeline =
      NS::TransferPtr(CreateComputePipelineFromEmbeddedLibrary(
          device_, resolve_from_rt_edram_cs_metallib,
          sizeof(resolve_from_rt_edram_cs_metallib), "resolve_from_rt_edram",
          "entry_xe", any.get()));
  MTL::ComputeCommandEncoder* const encoder =
      pipeline ? command_processor_.NewComputeEncoder(command_buffer,
                                                      MetalWork::kTransfer)
               : nullptr;
  if (!encoder) {
    XELOGE("MetalResolveEncoder: can't store the EDRAM");
    return;
  }
  // The rows of resolve_from_rt_edram.slang.
  constexpr uint32_t kPitch = 128;
  Tiles tiles;
  tiles.row_length_used = kPitch;
  tiles.rows = render_target_cache_.edram_tile_count() / kPitch;
  tiles.pitch = kPitch;
  render_target_cache_.GetResolveCopyRectanglesToDump(
      tiles.base, tiles.row_length_used, tiles.rows, tiles.pitch,
      tiles.rectangles);
  const std::vector<Source> sources = GetSources(tiles);
  encoder->setComputePipelineState(pipeline.get());
  encoder->setBuffer(edram, 0, 1);
  for (std::span<const Source> next = sources; !next.empty();) {
    const SourceTable table = GetSourceTable(tiles, next);
    encoder->setBytes(table.constants.data(), sizeof(table.constants), 2);
    encoder->setTextures(table.textures.data(),
                         NS::Range::Make(0, kFromRenderTargetTextureCount));
    encoder->dispatchThreads(
        MTL::Size::Make(kPitch * xenos::kEdramTileWidthSamples / 4,
                        tiles.rows * xenos::kEdramTileHeightSamples, 1),
        MTL::Size::Make(8, 8, 1));
  }
  encoder->endEncoding();
}

bool MetalResolveEncoder::DirectResolveRenderTargets(const Copy& copy) {
  SCOPE_profile_cpu_f("gpu");
  const draw_util::ResolveInfo& resolve_info = copy.info;
  const auto& refresh_target = copy.refresh_target;
  auto* shared = command_processor_.shared_memory();
  MTL::Buffer* dest_buffer = shared ? shared->GetBuffer() : nullptr;
  // The copies' sample addresses have 15 bits for the dword in a row.
  if (!dest_buffer || size_t(copy.shader) >= kCopyShaderCount ||
      copy.row_length_used * xenos::kEdramTileWidthSamples > 0x8000) {
    return false;
  }
  // The GPU is about to overwrite this range, so any CPU-side data has to be
  // uploaded first.
  if (!shared->RequestRangeForWrite(resolve_info.copy_dest_extent_start,
                                    resolve_info.copy_dest_extent_length)) {
    return false;
  }

  const std::vector<Source> sources = GetSources(copy);
  ScopedAutoreleasePool autorelease_pool;
  MetalBufferHazards::Encoder* hazards;
  MTL::ComputeCommandEncoder* const encoder =
      command_processor_.BeginSharedComputeEncoder(&hazards,
                                                   MetalWork::kResolve);
  if (!encoder) {
    return false;
  }
  bool needs_barrier =
      hazards->Access(resolve_info.copy_dest_extent_start,
                      resolve_info.copy_dest_extent_length, true);
  const uint32_t height = resolve_info.height_div_8 * 8;
  // The console resolves rows in order: where some land on the same bytes
  // (CopyDestRowsAlias), each row of the destination's macro tiles goes after
  // the ones above it.
  const uint32_t band_height =
      resolve_info.CopyDestRowsAlias()
          ? resolve_info.GetCopyDestMacroTileRowHeight()
          : UINT32_MAX;
  const uint32_t dest_offset_y =
      resolve_info.copy_dest_coordinate_info.offset_y_div_8 * 8;
  const FromRenderTargetCopy kernel =
      kFromRenderTargetCopies[size_t(copy.shader)];
  const uint32_t threads_x =
      resolve_info.coordinate_info.width_div_8 * 8 >> kernel.pixels_log2;
  for (uint32_t row = 0, row_end; row < height; row = row_end) {
    row_end = uint32_t(std::min(
        uint64_t(height),
        (uint64_t(dest_offset_y + row) / band_height + 1) * band_height -
            dest_offset_y));
    // Mostly once. The first time copies all of the tiles, those without a
    // source as zeros, and each time after it only those of the next sources.
    std::span<const Source> next_sources = sources;
    bool is_again = false;
    do {
      SourceTable table = GetSourceTable(copy, next_sources);
      auto& [constants, textures] = table;
      constants[2] = uint32_t(is_again) | (row << 16);
      NS::UInteger texture_count = kFromRenderTargetTextureCount;
      if (refresh_target) {
        using Transform =
            MetalTextureCache::ResolveTextureRefreshTarget::Transform;
        const uint32_t alias_count = refresh_target.count - 1;
        constants[1] |=
            (uint32_t(refresh_target.transform == Transform::kDepthFloat24)
             << 24) |
            ((alias_count - refresh_target.raw_count) << 28);
        constants[0] = refresh_target.destinations[0].offset_x |
                       (refresh_target.destinations[0].offset_y << 16);
        constants[3] = alias_count << 16;
        // The kernels declare all of them, also those the count leaves out.
        for (size_t i = 0; i < refresh_target.destinations.size(); ++i) {
          textures[texture_count++] =
              refresh_target.destinations[i < refresh_target.count ? i : 0]
                  .write_texture.get();
        }
      }
      MTL::ComputePipelineState* const pipeline =
          GetPipeline(kernel.index * 2 + (refresh_target ? 1 : 0),
                      copy.is_owned && sources.size() == 1
                          ? constants[6] | (UINT32_C(1) << 16)
                          : 0,
                      copy.constants);
      MTL::Buffer* constants_buffer;
      NS::UInteger constants_offset;
      uint8_t* mapping;
      if (!pipeline ||
          !command_processor_.AcquireSpirvArgumentBufferSlice(
              sizeof(constants), kInternalComputeSliceAlignment,
              &constants_buffer, &constants_offset, false, &mapping)) {
        return false;
      }
      std::memcpy(mapping, constants.data(), sizeof(constants));
      if (needs_barrier) {
        encoder->memoryBarrier(MTL::BarrierScopeBuffers |
                               MTL::BarrierScopeTextures);
      }
      needs_barrier = true;
      encoder->setComputePipelineState(pipeline);
      encoder->setBytes(&copy.constants, sizeof(copy.constants), 0);
      encoder->setBuffer(dest_buffer, 0, 1);
      encoder->setBuffer(constants_buffer, constants_offset, 2);
      encoder->setTextures(textures.data(), NS::Range::Make(0, texture_count));
      if (command_processor_.resolve_writes().CanTrack()) {
        command_processor_.resolve_writes().SetFlag(
            reinterpret_cast<uint32_t*>(mapping) + 3,
            DeferredResolveWrites::kSkipStore);
      }
      encoder->dispatchThreadgroups(
          MTL::Size::Make((threads_x + 7) / 8, (row_end - row) / 8, 1),
          MTL::Size::Make(8, 8, 1));
      is_again = true;
    } while (!next_sources.empty());
  }
  return true;
}

std::optional<MetalResolveEncoder::TileResolveKernel>
MetalResolveEncoder::GetTileResolveKernel(
    draw_util::ResolveCopyShaderIndex copy_shader,
    const draw_util::ResolveCopyShaderConstants& constants,
    xenos::MsaaSamples msaa_samples, Format owner) const {
  using xenos::ColorFormat;
  const draw_util::ResolveEdramInfo& edram_info =
      constants.dest_relative.edram_info;
  const reg::RB_COPY_DEST_INFO& dest_info = constants.dest_relative.dest_info;
  const xenos::CopySampleSelect sample_select =
      constants.dest_relative.dest_coordinate_info.copy_sample_select;
  const Format source = xenos::GetStorageColorFormat(Format(edram_info.format));
  owner = xenos::GetStorageColorFormat(owner);
  if (msaa_samples != edram_info.msaa_samples ||
      xenos::IsColorRenderTargetFormat64bpp(owner) !=
          xenos::IsColorRenderTargetFormat64bpp(source)) {
    return std::nullopt;
  }
  TileResolveKernel kernel;
  kernel.source = owner;
  switch (copy_shader) {
    case draw_util::ResolveCopyShaderIndex::kFast32bpp1x2xMSAA:
    case draw_util::ResolveCopyShaderIndex::kFast64bpp1x2xMSAA:
      // The bits, as the dump packs them, of an owner in whatever format. Not
      // ported for the gamma and the signed fixed-point formats.
      if (owner == Format::k_8_8_8_8_GAMMA || owner == Format::k_16_16 ||
          owner == Format::k_16_16_16_16 ||
          (msaa_samples == Samples::k2X &&
           sample_select > xenos::CopySampleSelect::k1)) {
        return std::nullopt;
      }
      return kernel;
    case draw_util::ResolveCopyShaderIndex::kFast32bpp4xMSAA:
    case draw_util::ResolveCopyShaderIndex::kFast64bpp4xMSAA:
      return std::nullopt;
    default:
      break;
  }

  const ColorFormat dest = dest_info.copy_dest_format;
  const uint32_t dest_number = uint32_t(dest_info.copy_dest_number);
  const int32_t exp_bias = dest_info.copy_dest_exp_bias;
  kernel.samples = 1 << uint32_t(msaa_samples);
  const bool four = kernel.samples == 4;
  if (sample_select != (four                  ? xenos::CopySampleSelect::k0123
                        : kernel.samples == 2 ? xenos::CopySampleSelect::k01
                                              : xenos::CopySampleSelect::k0)) {
    return std::nullopt;
  }
  if (kernel.samples > 1) {
    // The averages of the bits alone are the copies' only into an unsigned
    // destination without exponent bias (XeResolveAveragesUnorm8Exactly).
    if (!dest_number && !exp_bias &&
        ((source == Format::k_8_8_8_8 && dest == ColorFormat::k_8_8_8_8) ||
         (source == Format::k_2_10_10_10 && dest == ColorFormat::k_2_10_10_10 &&
          (four || Format(edram_info.format) == source)))) {
      return owner == source || (four && source == Format::k_2_10_10_10 &&
                                 owner == Format::k_2_10_10_10_FLOAT)
                 ? std::optional(kernel)
                 : std::nullopt;
    }
    if (source != Format::k_2_10_10_10_FLOAT ||
        (dest != ColorFormat::k_16_16_16_16_FLOAT &&
         (!four || dest_number || dest != ColorFormat::k_2_10_10_10))) {
      return std::nullopt;
    }
  }
  // A conversion is of the format it converts from.
  if (owner != source) {
    return std::nullopt;
  }
  kernel.dest = dest;
  if (dest != ColorFormat::k_16_FLOAT &&
      dest != ColorFormat::k_16_16_16_16_FLOAT && dest_number <= 3) {
    kernel.num_format = dest_number;
  }
  const bool is_signed =
      source == Format::k_16_16 || source == Format::k_16_16_16_16;
  switch (source) {
    case Format::k_8_8_8_8:
    case Format::k_2_10_10_10:
    case Format::k_2_10_10_10_FLOAT:
      break;
    case Format::k_16_16:
      if (dest == ColorFormat::k_16_FLOAT) {
        return exp_bias || dest_info.copy_dest_swap ||
                       uint32_t(dest_info.copy_dest_endian) > 1
                   ? std::nullopt
                   : std::optional(kernel);
      }
      break;
    case Format::k_16_16_16_16:
      if (dest == ColorFormat::k_16_16_16_16) {
        // An untouched tile may hold 0x8000, which the copies read as -32768
        // and the tile as 0x8001 (-32767). Both convert to the same output
        // except for these.
        return (dest_number == 1 && (exp_bias == -6 || exp_bias == -5)) ||
                       (dest_number == 3 && (exp_bias == -6 || exp_bias == 10))
                   ? std::nullopt
                   : std::optional(kernel);
      }
      break;
    case Format::k_16_16_16_16_FLOAT:
      return dest == ColorFormat::k_16_16_16_16 ? std::optional(kernel)
                                                : std::nullopt;
    default:
      return std::nullopt;
  }
  switch (dest) {
    case ColorFormat::k_16_16_16_16_FLOAT: {
      // Scaled within the normal 16-bit floats only, as denormals aren't shown
      // to round alike in the two conversions. 7e3 values are below 32 with 8
      // significant bits, and an average can divide a single one by two or
      // four.
      const bool is_7e3 = source == Format::k_2_10_10_10_FLOAT;
      return exp_bias < (is_7e3 ? -5 + int32_t(kernel.samples >> 1) : -4) ||
                     exp_bias > (is_7e3 ? 11 : 10)
                 ? std::nullopt
                 : std::optional(kernel);
    }
    case ColorFormat::k_8:
    case ColorFormat::k_8_8_8_8:
    case ColorFormat::k_2_10_10_10:
    case ColorFormat::k_10_11_11:
    case ColorFormat::k_16_16:
    case ColorFormat::k_16_16_16_16:
      // Signed destinations can tell 0x8000 and 0x8001 apart.
      return is_signed && (dest_number & 0b101) == 0b001
                 ? std::nullopt
                 : std::optional(kernel);
    default:
      return std::nullopt;
  }
}

MTL::RenderPipelineState* MetalResolveEncoder::GetTileResolvePipeline(
    MTL::RenderCommandEncoder* encoder, uint32_t color_index,
    const TileResolveKernel& kernel, uint32_t sample_count,
    uint32_t refresh_count) {
  const auto& formats = render_target_cache_.pass_formats().color;
  const auto [it, is_new] = tile_resolve_pipelines_.try_emplace(
      {formats, color_index, kernel, sample_count, refresh_count});
  NS::SharedPtr<MTL::RenderPipelineState>& pipeline = it->second;
  if (is_new && tile_resolve_library_) {
    const std::string name = std::string("xe_tile_resolve_") +
                             (kernel.pair             ? "8888Pair_"
                              : kernel.IsHalfMember() ? "half_"
                                                      : "float_") +
                             std::to_string(color_index);
    const uint32_t constants[] = {refresh_count, uint32_t(kernel.source),
                                  uint32_t(kernel.dest), kernel.samples,
                                  kernel.num_format};
    auto constant_values =
        NS::TransferPtr(MTL::FunctionConstantValues::alloc()->init());
    for (NS::UInteger i = 0; i < std::size(constants); ++i) {
      constant_values->setConstantValue(&constants[i], MTL::DataTypeUInt, i);
    }
    NS::Error* error = nullptr;
    auto function = NS::TransferPtr(tile_resolve_library_->newFunction(
        NS::String::string(name.c_str(), NS::UTF8StringEncoding),
        constant_values.get(), &error));
    if (function) {
      auto descriptor =
          NS::TransferPtr(MTL::TileRenderPipelineDescriptor::alloc()->init());
      descriptor->setTileFunction(function.get());
      descriptor->setRasterSampleCount(sample_count);
      descriptor->setThreadgroupSizeMatchesTileSize(true);
      for (uint32_t i = 0; i < xenos::kMaxColorRenderTargets; ++i) {
        descriptor->colorAttachments()->object(i)->setPixelFormat(formats[i]);
      }
      pipeline = NS::TransferPtr(device_->newRenderPipelineState(
          descriptor.get(), MTL::PipelineOptionNone, nullptr, &error));
    }
    if (!pipeline) {
      XELOGE("tresolve: failed to create {}: {}", name,
             error ? error->localizedDescription()->utf8String() : "unknown");
    }
  }
  if (!pipeline) {
    return nullptr;
  }
  // The tile size is the pass's own. The largest area Metal allows at each
  // sample count (Metal feature set tables) is 32x32 up to 2x, 32x16 at 4x and
  // 16x16 at 8x - a 4x pass with 32x32 tiles hung the GPU without validation.
  const MTL::Size tile =
      MTL::Size::Make(encoder->tileWidth(), encoder->tileHeight(), 1);
  const NS::UInteger tile_area = tile.width * tile.height;
  return tile_area && tile_area * std::max(sample_count, 2u) <= 2048 &&
                 tile_area <= pipeline->maxTotalThreadsPerThreadgroup() &&
                 std::max(pipeline->imageblockSampleLength() * tile_area,
                          pipeline->imageblockMemoryLength(tile)) *
                         sample_count <=
                     device_->maxThreadgroupMemoryLength()
             ? pipeline.get()
             : nullptr;
}

void MetalResolveEncoder::DispatchTileResolve(
    MTL::RenderCommandEncoder* encoder) {
  encoder->dispatchThreadsPerTile(
      MTL::Size::Make(encoder->tileWidth(), encoder->tileHeight(), 1));
  held_tile_resolve_.reset();
}

void MetalResolveEncoder::FlushTileResolve(MTL::RenderCommandEncoder* encoder) {
  if (held_tile_resolve_) {
    DispatchTileResolve(encoder);
  }
}

bool MetalResolveEncoder::TileResolveInOpenPass(const Copy& copy) {
  const draw_util::ResolveInfo& resolve_info = copy.info;
  if (resolve_info.IsCopyingDepth()) {
    return false;
  }
  // One color target of the pass owning every tile of the resolve.
  if (copy.rectangles.size() != 1 || !copy.is_owned) {
    return false;
  }
  const auto* const render_target =
      static_cast<MetalRenderTargetCache::MetalRenderTarget*>(
          copy.rectangles[0].render_target);
  const MetalRenderTargetCache::RenderTargetKey key = render_target->key();
  MTL::Texture* const source = render_target->texture();
  const MetalRenderTargetCache::RenderPassTextures& textures =
      render_target_cache_.pass_textures();
  const uint32_t color_index = uint32_t(
      std::find(std::begin(textures.color), std::end(textures.color), source) -
      std::begin(textures.color));
  if (key.is_depth || color_index == xenos::kMaxColorRenderTargets) {
    return false;
  }
  const std::optional<TileResolveKernel> kernel = GetTileResolveKernel(
      copy.shader, copy.constants, key.msaa_samples, key.GetColorFormat());
  if (!kernel) {
    return false;
  }
  // Every tile dispatch of a pass declares the same imageblock member type.
  uint32_t& pass_member_class = render_target_cache_.pass_.tile_member_class;
  const uint32_t member_class = 1 + uint32_t(kernel->IsHalfMember());
  if (pass_member_class && pass_member_class != member_class) {
    return false;
  }
  const uint32_t sample_count = uint32_t(source->sampleCount());
  const bool is_64bpp = key.Is64bpp();
  const bool bits = kernel->dest == kTileResolveBits;

  const draw_util::ResolveEdramInfo& edram_info =
      copy.constants.dest_relative.edram_info;
  const draw_util::ResolveCoordinateInfo& coordinate_info =
      copy.constants.dest_relative.coordinate_info;
  const draw_util::ResolveCopyDestCoordinateInfo& dest_coordinate_info =
      copy.constants.dest_relative.dest_coordinate_info;
  const reg::RB_COPY_DEST_INFO dest_info =
      copy.constants.dest_relative.dest_info;
  // Resolve pixel p is render target pixel p + origin while the resolve's rows
  // are the render target's. The resolve's base is below the render target's
  // when the window offset of a strip is in the render target's base. 64bpp
  // tiles are half as wide in pixels, 2x ones half as tall, and 4x ones half as
  // wide and half as tall.
  const uint32_t base_delta =
      key.GetNonWrappedTileIndex(edram_info.base_tiles,
                                 render_target_cache_.edram_tile_count()) -
      key.base_tiles;
  const uint32_t edram_tile_width =
      xenos::kEdramTileWidthSamples >>
      (uint32_t(is_64bpp) + uint32_t(key.msaa_samples == Samples::k4X));
  const uint32_t edram_tile_height = xenos::kEdramTileHeightSamples >>
                                     uint32_t(key.msaa_samples != Samples::k1X);
  const uint32_t pitch_tiles = key.GetPitchTiles();
  TileResolveConstants constants = {};
  constants.origin[0] = base_delta % pitch_tiles * edram_tile_width +
                        coordinate_info.edram_offset_x_div_8 * 8;
  constants.origin[1] = base_delta / pitch_tiles * edram_tile_height +
                        coordinate_info.edram_offset_y_div_8 * 8;
  constants.size[0] = coordinate_info.width_div_8 * 8;
  constants.size[1] = resolve_info.height_div_8 * 8;
  constants.dest_offset[0] = dest_coordinate_info.offset_x_div_8 * 8;
  constants.dest_offset[1] = dest_coordinate_info.offset_y_div_8 * 8;
  constants.dest_pitch_macro_tiles = dest_coordinate_info.pitch_aligned_div_32;
  constants.dest_slice_pitch_macro_tiles =
      dest_coordinate_info.height_aligned_div_32 << 1;
  constants.dest_base = copy.constants.dest_base;
  constants.dest_array = dest_info.copy_dest_array;
  constants.dest_slice = dest_info.copy_dest_slice;
  const uint32_t right = constants.origin[0] + constants.size[0];
  const uint32_t bottom = constants.origin[1] + constants.size[1];
  // Rows wider than the destination pitch wrap onto the next rows' words, and
  // which pixel lands there depends on write order, which per-tile dispatch
  // order doesn't match. The dump shader stores whole 16-byte blocks from the
  // destination base.
  if (edram_info.pitch_tiles != pitch_tiles ||
      right > pitch_tiles * edram_tile_width ||
      constants.dest_offset[0] + constants.size[0] >
          constants.dest_pitch_macro_tiles * 32 ||
      (constants.dest_base & 0xF)) {
    return false;
  }
  if (right > render_target_cache_.pass_width() ||
      bottom > render_target_cache_.pass_height()) {
    return false;
  }
  render_target_cache_.NoteRenderAreaReach(bottom);

  if (kernel->samples == 1 && key.msaa_samples == Samples::k2X) {
    constants.sample = draw_util::GetD3D10SampleIndexForGuest2xMSAA(
        uint32_t(dest_coordinate_info.copy_sample_select), true);
  }
  if (dest_info.copy_dest_swap) {
    switch (xenos::GetStorageColorFormat(Format(edram_info.format))) {
      case Format::k_8_8_8_8:
      case Format::k_8_8_8_8_GAMMA:
        constants.swap = 1;
        break;
      case Format::k_2_10_10_10:
      case Format::k_2_10_10_10_FLOAT:
        constants.swap = 2;
        break;
      case Format::k_16_16_16_16:
      case Format::k_16_16_16_16_FLOAT:
        constants.swap = 3;
        break;
      default:
        break;
    }
    // A conversion exchanges the components before packing them.
    if (!bits) {
      constants.swap = 4;
    }
  }
  // What the resolve writes, which a conversion may make wider or narrower
  // than the render target.
  constants.bytes_per_block_log2 =
      bits ? 2 + uint32_t(is_64bpp)
           : xe::log2_floor(FormatInfo::Get(xenos::TextureFormat(kernel->dest))
                                ->bits_per_pixel >>
                            3);
  // XeEndianSwap64 exchanges the dwords for 8in64, then swaps as 8in32.
  xenos::Endian128 endian = dest_info.copy_dest_endian;
  if (constants.bytes_per_block_log2 == 3 &&
      endian == xenos::Endian128::k8in64) {
    constants.exchange_dwords = 1;
    endian = xenos::Endian128::k8in32;
  }
  constants.swap_bytes_in_16 =
      endian == xenos::Endian128::k8in16 || endian == xenos::Endian128::k8in32;
  constants.swap_halves_in_32 =
      endian == xenos::Endian128::k8in32 || endian == xenos::Endian128::k16in32;
  // XeResolveGetInfo's dest_exp_bias_factor.
  constants.exp_bias_factor_bits =
      uint32_t((int32_t(dest_info.value << 10) >> 26 << 23) + 0x3F800000);

  MetalBufferHazards::Encoder* hazards;
  MTL::RenderCommandEncoder* const encoder =
      command_processor_.GetOpenRenderPass(hazards);
  // Earlier commands of this pass that touched the destination may run after
  // the dispatch in other tiles, so then the output goes to a staging buffer,
  // stored to the destination after the pass - in full dwords, and not past
  // another resolve writing there.
  const uint32_t dest_start = resolve_info.copy_dest_extent_start;
  const uint32_t dest_length = resolve_info.copy_dest_extent_length;
  const bool stage = hazards->HasAccess(dest_start, dest_length);
  if (render_target_cache_.PassResolvesWrite(dest_start, dest_length) ||
      (stage &&
       (constants.bytes_per_block_log2 < 2 || !staged_copy_pipeline_))) {
    return false;
  }

  // The refresh views are uint ones as wide as the output, all of the shape of
  // the first. An earlier draw of this pass may sample them in a tile the
  // dispatch reaches first. Those get what was written for them when the pass
  // ends - after every draw of the pass, as the compute resolve after ending
  // the pass would write them: another image, which each takes as its own if
  // the dispatch writes every texel, or which is copied into all of them.
  const std::span destinations = copy.refresh_target.textures();
  std::array<MTL::Texture*,
             MetalTextureCache::ResolveTextureRefreshTarget::kMaxAliases + 1>
      refreshes;
  uint32_t refresh_count = 0;
  TileResolveRest rest;
  for (const auto& destination : destinations) {
    MTL::Texture* const view = destination.write_texture.get();
    if (command_processor_.RenderEncoderUsesAnyTexture({&view, 1})) {
      rest.refreshes.push_back({destination.write_texture, {}});
    } else {
      refreshes[refresh_count++] = view;
    }
  }
  if (!destinations.empty()) {
    MTL::Texture* const view = destinations[0].write_texture.get();
    constants.refresh_size[0] = uint32_t(view->width());
    constants.refresh_size[1] = uint32_t(view->height());
    constants.refresh_offset[0] = destinations[0].offset_x;
    constants.refresh_offset[1] = destinations[0].offset_y;
  }
  rest.constants = constants;
  rest.is_whole = !constants.refresh_offset[0] &&
                  !constants.refresh_offset[1] &&
                  constants.size[0] >= constants.refresh_size[0] &&
                  constants.size[1] >= constants.refresh_size[1];
  const size_t image_count = rest.is_whole
                                 ? rest.refreshes.size()
                                 : std::min(rest.refreshes.size(), size_t(1));
  MTL::RenderPipelineState* pipeline =
      GetTileResolvePipeline(encoder, color_index, *kernel, sample_count,
                             refresh_count + uint32_t(image_count));
  if (!pipeline) {
    return false;
  }

  // The GPU is about to overwrite this range, so any CPU-side data has to be
  // uploaded first.
  auto* const shared = command_processor_.shared_memory();
  if (!shared->RequestRangeForWrite(dest_start, dest_length)) {
    return false;
  }
  MetalTextureCache& texture_cache = *command_processor_.texture_cache();
  bool is_ready = true;
  for (size_t i = 0; i < image_count && is_ready; ++i) {
    TileResolveRest::Refresh& refresh = rest.refreshes[i];
    refresh.image =
        texture_cache.AcquireResolveRefreshStorage(refresh.view.get());
    is_ready = bool(refresh.image);
    if (is_ready) {
      refreshes[refresh_count++] = refresh.image.write_view.get();
    }
  }
  MTL::Buffer* dest_buffer = shared->GetBuffer();
  if (stage) {
    rest.staging_start = dest_start;
    rest.staging_length = dest_length;
    is_ready &= command_processor_.AcquireSpirvArgumentBufferSlice(
        dest_length, kInternalComputeSliceAlignment, &rest.staging,
        &rest.staging_offset, /*gpu_written=*/true);
    dest_buffer = rest.staging;
    // The kernel stores at the same offsets from the slice's start.
    constants.dest_base -= dest_start;
  }
  if (!is_ready) {
    for (TileResolveRest::Refresh& refresh : rest.refreshes) {
      texture_cache.ReleaseResolveRefreshStorage(std::move(refresh.image));
    }
    return false;
  }

  // The bits of two 8_8_8_8 targets of a 2x pass are read in one dispatch: that
  // of the first, all of it but the dispatch encoded, is held back for the
  // second. Whatever is drawn into the pass after it, such as the clear of its
  // source, encodes it first. Two resolves of a pass never write the same guest
  // memory.
  const bool may_pair = bits && kernel->samples == 1 &&
                        kernel->source == Format::k_8_8_8_8 &&
                        sample_count == 2 && !stage && !constants.dest_array &&
                        resolve_info.IsClearingColor() &&
                        !resolve_info.IsClearingDepth() && refresh_count <= 1;
  bool is_second = false;
  if (held_tile_resolve_) {
    const TileResolveConstants& a = held_tile_resolve_->constants;
    MTL::Texture* const first = held_tile_resolve_->refresh.get();
    if (may_pair && color_index == 2 && refresh_count &&
        constants.sample == a.sample &&
        std::equal(constants.origin, constants.origin + 2, a.origin) &&
        std::equal(constants.size, constants.size + 2, a.size) &&
        (!first || GetRootTexture(first) != GetRootTexture(refreshes[0]))) {
      TileResolveKernel pair = *kernel;
      pair.pair = true;
      if (MTL::RenderPipelineState* const both = GetTileResolvePipeline(
              encoder, 1, pair, sample_count, first ? 2 : 1)) {
        pipeline = both;
        is_second = true;
      }
    }
    if (!is_second) {
      FlushTileResolve(encoder);
    }
  }

  encoder->setRenderPipelineState(pipeline);
  command_processor_.InvalidateRenderEncoderPipeline();
  DeferredResolveWrites& writes = command_processor_.resolve_writes();
  const NS::UInteger constants_index = is_second ? 2 : 0;
  MTL::Buffer* constants_buffer;
  NS::UInteger constants_offset;
  uint8_t* mapping;
  if (writes.CanTrack() && !stage &&
      command_processor_.AcquireSpirvArgumentBufferSlice(
          sizeof(constants), kInternalComputeSliceAlignment, &constants_buffer,
          &constants_offset, false, &mapping)) {
    std::memcpy(mapping, &constants, sizeof(constants));
    writes.SetFlag(
        reinterpret_cast<uint32_t*>(
            mapping + offsetof(TileResolveConstants, skip_guest_store)),
        1, rest.refreshes.empty());
    encoder->setTileBuffer(constants_buffer, constants_offset, constants_index);
  } else {
    encoder->setTileBytes(&constants, sizeof(constants), constants_index);
  }
  bool& writes_guest_memory =
      render_target_cache_.pass_.tile_resolves_write_guest_memory;
  if (!is_second && (stage || !writes_guest_memory)) {
    encoder->setTileBuffer(dest_buffer, rest.staging_offset, 1);
    writes_guest_memory = !stage;
  }
  for (uint32_t i = 0; i < refresh_count; ++i) {
    encoder->setTileTexture(refreshes[i], is_second ? 1 : i);
    command_processor_.UseRenderEncoderResource(
        refreshes[i], MTL::ResourceUsageWrite, MTL::RenderStageTile);
  }
  if (!stage) {
    // The wait goes before the dispatch, also one held back.
    hazards->Access(dest_start, dest_length, true, MTL::RenderStageTile);
    command_processor_.DrainEncodeQueue();
  }
  if (may_pair && color_index == 1 && rest.refreshes.empty() &&
      textures.color[2] &&
      textures.color[2]->pixelFormat() == source->pixelFormat()) {
    held_tile_resolve_ = {
        constants, NS::RetainPtr(refresh_count ? refreshes[0] : nullptr)};
  } else {
    DispatchTileResolve(encoder);
  }

  render_target_cache_.NotePassResolveWrite(resolve_info);
  pass_member_class = member_class;
  if (stage || !rest.refreshes.empty()) {
    tile_resolve_rests_.push_back(std::move(rest));
  }
  return true;
}

void MetalResolveEncoder::FinishTileResolves() {
  // None of them writes what another one or a resolve left to the end of the
  // pass does.
  std::vector<TileResolveRest> rests = std::exchange(tile_resolve_rests_, {});
  bool any_copy = false;
  for (const TileResolveRest& rest : rests) {
    any_copy |= !rest.is_whole && !rest.refreshes.empty();
    if (!rest.staging) {
      continue;
    }
    MetalBufferHazards::Encoder* hazards;
    MTL::ComputeCommandEncoder* const encoder =
        command_processor_.BeginSharedComputeEncoder(&hazards,
                                                     MetalWork::kResolve);
    if (!encoder) {
      XELOGE("MetalResolveEncoder: no encoder to store a staged tile resolve");
      continue;
    }
    if (hazards->Access(rest.staging_start, rest.staging_length, true)) {
      encoder->memoryBarrier(MTL::BarrierScopeBuffers);
    }
    encoder->setComputePipelineState(staged_copy_pipeline_.get());
    encoder->setBytes(&rest.constants, sizeof(rest.constants), 0);
    encoder->setBytes(&rest.staging_start, sizeof(rest.staging_start), 1);
    encoder->setBuffer(rest.staging, rest.staging_offset, 2);
    encoder->setBuffer(command_processor_.shared_memory()->GetBuffer(), 0, 3);
    encoder->dispatchThreads(
        MTL::Size::Make(rest.constants.size[0], rest.constants.size[1], 1),
        MTL::Size::Make(8, 8, 1));
  }
  MTL::BlitCommandEncoder* blit = nullptr;
  if (any_copy) {
    blit = command_processor_.NewBlitEncoder(
        command_processor_.EnsureCommandBuffer(), MetalWork::kTransfer);
    if (!blit) {
      XELOGE("MetalResolveEncoder: no encoder to refresh sampled textures");
    }
  }
  MetalTextureCache& texture_cache = *command_processor_.texture_cache();
  for (TileResolveRest& rest : rests) {
    const TileResolveConstants& c = rest.constants;
    for (TileResolveRest::Refresh& refresh : rest.refreshes) {
      if (rest.is_whole) {
        // The commands encoded from here on use the new image. If the texture
        // is gone, nothing reads what was written for it.
        texture_cache.SwapResolveRefreshStorage(refresh.view.get(),
                                                refresh.image);
      } else if (blit && c.refresh_offset[0] < c.refresh_size[0] &&
                 c.refresh_offset[1] < c.refresh_size[1]) {
        const MTL::Origin origin =
            MTL::Origin::Make(c.refresh_offset[0], c.refresh_offset[1], 0);
        blit->copyFromTexture(
            rest.refreshes[0].image.write_view.get(), 0, 0, origin,
            MTL::Size::Make(
                std::min(c.size[0], c.refresh_size[0] - c.refresh_offset[0]),
                std::min(c.size[1], c.refresh_size[1] - c.refresh_offset[1]),
                1),
            refresh.view.get(), 0, 0, origin);
      }
    }
    for (TileResolveRest::Refresh& refresh : rest.refreshes) {
      texture_cache.ReleaseResolveRefreshStorage(std::move(refresh.image));
    }
  }
  if (blit) {
    blit->endEncoding();
  }
}

}  // namespace metal
}  // namespace gpu
}  // namespace xe
