/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/metal/metal_texture_cache.h"
#include "xenia/gpu/gpu_flags.h"
#include "xenia/gpu/metal/metal_heap_pool.h"

#include <algorithm>
#include <cfloat>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <unordered_map>
#include <vector>

#include "xenia/base/assert.h"
#include "xenia/base/autorelease_pool_mac.h"
#include "xenia/base/bit_stream.h"
#include "xenia/base/byte_order.h"
#include "xenia/base/cvar.h"
#include "xenia/base/logging.h"
#include "xenia/base/math.h"
#include "xenia/base/profiling.h"
#include "xenia/gpu/metal/metal_command_processor.h"
#include "xenia/gpu/metal/metal_shared_memory.h"
#include "xenia/gpu/metal/metal_util.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_128bpb_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_16bpb_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_16bpb_vs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_32bpb_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_32bpb_vs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_64bpb_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_64bpb_vs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_8bpb_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_8bpb_vs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_ctx1_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_depth_float_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_depth_unorm_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_dxn_rg8_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_dxt1_rgba8_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_dxt3_rgba8_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_dxt3a_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_dxt3aas1111_argb4_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_dxt5_rgba8_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_dxt5a_r8_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_f16_direct_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_r10g11b11_rgba16_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_r10g11b11_rgba16_snorm_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_r11g11b10_rgba16_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_r11g11b10_rgba16_snorm_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_r4g4b4a4_a4r4g4b4_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_r5g5b5a1_b5g5r5a1_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_r5g5b6_b5g6r5_swizzle_rbga_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_r5g6b5_b5g6r5_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_rgb10_direct_cs.h"
#include "xenia/gpu/texture_info.h"
#include "xenia/gpu/texture_util.h"
#include "xenia/gpu/xenos.h"

namespace xe {
namespace gpu {
namespace metal {
namespace {

#if XE_PLATFORM_IOS && !XE_PLATFORM_MACCATALYST
constexpr uint64_t kUploadBuffersMaxBytes = 128ull * 1024ull * 1024ull;
#else
constexpr uint64_t kUploadBuffersMaxBytes = 512ull * 1024ull * 1024ull;
#endif

struct MetalLoadConstants {
  uint32_t is_tiled_3d_endian;
  uint32_t guest_offset;
  uint32_t guest_pitch_aligned;
  uint32_t guest_z_stride_block_rows_aligned;
  uint32_t size_blocks[3];
  uint32_t padding0;  // Pad to 16-byte boundary for uint3 in MSL.
  uint32_t host_offset;
  uint32_t host_pitch;
  uint32_t height_texels;
  uint32_t padding1[5];  // Pad to 64 bytes to match HLSL CB size.
};
static_assert(sizeof(MetalLoadConstants) == 64);

bool AreDimensionsCompatible(xenos::FetchOpDimension shader_dimension,
                             xenos::DataDimension texture_dimension) {
  switch (shader_dimension) {
    case xenos::FetchOpDimension::k1D:
    case xenos::FetchOpDimension::k2D:
      return texture_dimension == xenos::DataDimension::k1D ||
             texture_dimension == xenos::DataDimension::k2DOrStacked ||
             texture_dimension == xenos::DataDimension::k3D;
    case xenos::FetchOpDimension::k3DOrStacked:
      return texture_dimension == xenos::DataDimension::k3D;
    case xenos::FetchOpDimension::kCube:
      return texture_dimension == xenos::DataDimension::kCube;
    default:
      return false;
  }
}

MTL::TextureSwizzleChannels ToMetalTextureSwizzle(uint32_t xenos_swizzle) {
  MTL::TextureSwizzleChannels swizzle;
  // Xenos: R=0, G=1, B=2, A=3, 0=4, 1=5
  // Metal: Zero=0, One=1, Red=2, Green=3, Blue=4, Alpha=5
  static const MTL::TextureSwizzle kMap[] = {
      MTL::TextureSwizzleRed,    // 0
      MTL::TextureSwizzleGreen,  // 1
      MTL::TextureSwizzleBlue,   // 2
      MTL::TextureSwizzleAlpha,  // 3
      MTL::TextureSwizzleZero,   // 4
      MTL::TextureSwizzleOne,    // 5
      MTL::TextureSwizzleZero,   // 6 (Unused)
      MTL::TextureSwizzleZero,   // 7 (Unused)
  };
  swizzle.red = kMap[(xenos_swizzle >> 0) & 0x7];
  swizzle.green = kMap[(xenos_swizzle >> 3) & 0x7];
  swizzle.blue = kMap[(xenos_swizzle >> 6) & 0x7];
  swizzle.alpha = kMap[(xenos_swizzle >> 9) & 0x7];
  return swizzle;
}

}  // namespace

MTL::Texture* GetRootTexture(MTL::Texture* texture) {
  while (MTL::Texture* parent = texture->parentTexture()) {
    texture = parent;
  }
  return texture;
}

struct MetalTextureCache::RenderPassLoadPipeline {
  LoadShaderIndex load_shader;
  MetalRenderTargetCache::PassFormats formats;
  NS::SharedPtr<MTL::RenderPipelineState> pipeline;
};

MetalTextureCache::MetalTextureCache(MetalCommandProcessor* command_processor,
                                     const RegisterFile& register_file,
                                     MetalSharedMemory& shared_memory)
    : TextureCache(register_file, shared_memory, 1, 1,
                   /*tracks_load_completion=*/true),
      command_processor_(command_processor) {}

MetalTextureCache::~MetalTextureCache() { ClearCache(); }

bool MetalTextureCache::ActiveTexturesOverlap(
    uint32_t used_texture_mask,
    const std::function<bool(uint32_t start, uint32_t length)>& written) const {
  uint32_t index;
  while (xe::bit_scan_forward(used_texture_mask, &index)) {
    used_texture_mask &= ~(UINT32_C(1) << index);
    const TextureBinding* binding = GetValidTextureBinding(index);
    if (!binding) {
      continue;
    }
    for (const Texture* texture : {binding->texture, binding->texture_signed}) {
      if (!texture) {
        continue;
      }
      const TextureKey& key = texture->key();
      if ((key.base_page &&
           written(key.base_page << 12, texture->GetGuestBaseSize())) ||
          (key.mip_page &&
           written(key.mip_page << 12, texture->GetGuestMipsSize()))) {
        return true;
      }
    }
  }
  return false;
}

bool MetalTextureCache::IsResolveRefreshKey(const TextureKey& key) const {
  // A single level stored outside the packed mip tail has the same layout
  // with or without packed mips.
  if (key.dimension != xenos::DataDimension::k2DOrStacked ||
      key.GetDepthOrArraySize() != 1 || !key.tiled || key.mip_page ||
      key.mip_max_level || key.signed_separate ||
      (key.packed_mips &&
       !texture_util::GetPackedMipLevel(key.GetWidth(), key.GetHeight()))) {
    return false;
  }
  // The resolve writes its texels as raw bits, so only loaders that copy them
  // unchanged into the image qualify, along with the supported depth
  // conversions performed by the resolve shader itself.
  const LoadShaderIndex load_shader = GetLoadShaderIndexForKey(key);
  if (load_shader == kLoadShaderIndexDepthUnorm ||
      load_shader == kLoadShaderIndexDepthFloat) {
    return true;
  }
  return FormatInfo::Get(key.format)->type == FormatType::kResolvable &&
         (load_shader == kLoadShaderIndex8bpb ||
          load_shader == kLoadShaderIndex16bpb ||
          load_shader == kLoadShaderIndex32bpb ||
          load_shader == kLoadShaderIndex64bpb);
}

namespace {

// Grows the first rectangle by the second if together they are a rectangle.
bool ResolveRefreshCoverUnion(uint32_t ax0, uint32_t ay0, uint32_t ax1,
                              uint32_t ay1, uint32_t& bx0, uint32_t& by0,
                              uint32_t& bx1, uint32_t& by1) {
  const bool same_rows = ay0 == by0 && ay1 == by1;
  const bool same_columns = ax0 == bx0 && ax1 == bx1;
  if (!(same_rows && ax0 <= bx1 && bx0 <= ax1) &&
      !(same_columns && ay0 <= by1 && by0 <= ay1)) {
    return false;
  }
  bx0 = std::min(ax0, bx0);
  by0 = std::min(ay0, by0);
  bx1 = std::max(ax1, bx1);
  by1 = std::max(ay1, by1);
  return true;
}

}  // namespace

void MetalTextureCache::PrepareDirectResolveTextureRefresh(
    xenos::ColorFormat dest_format, uint32_t address, uint32_t length,
    uint32_t base_address, uint32_t dest_offset_x, uint32_t dest_offset_y,
    uint32_t width, uint32_t height, uint32_t pitch, xenos::Endian endianness,
    bool depth, ResolveTextureRefreshTarget& target_out) {
  target_out = {};
  const auto& primary = target_out.destinations[0];
  const xenos::TextureFormat format = ColorFormatToTextureFormat(dest_format);
  if (!length || address < base_address ||
      (address != base_address && !dest_offset_x && !dest_offset_y) || !width ||
      !height || !pitch) {
    return;
  }

  // The inventory only holds keys that passed IsResolveRefreshKey.
  const uint32_t bytes_per_block =
      depth ? 4 : FormatInfo::Get(format)->bytes_per_block();
  // At 8 and 16bpp the tiled layout interleaves the bytes of neighboring 32x32
  // tiles, so a base inside the texture isn't the start of a tile's rectangle.
  const bool whole_tiles = bytes_per_block >= 4;
  using Transform = ResolveTextureRefreshTarget::Transform;
  auto add_texture = [&](MetalTexture* texture, bool raw) {
    const TextureKey& key = texture->key();
    Transform transform = Transform::kNone;
    const auto loader = GetLoadShaderIndexForKey(key);
    if (loader == kLoadShaderIndexDepthUnorm) {
      transform = Transform::kDepthUnorm24;
    } else if (loader == kLoadShaderIndexDepthFloat) {
      transform = Transform::kDepthFloat24;
    }
    const uint32_t texture_base = key.base_page << 12;
    const uint32_t aligned_width = xe::align(key.GetWidth(), uint32_t(8));
    // The resolve stores the packed depth and stencil dwords, which a 32bpb
    // loader copies unchanged.
    if ((raw ? loader != kLoadShaderIndex32bpb
             : (transform != Transform::kNone) != depth) ||
        FormatInfo::Get(key.format)->bytes_per_block() != bytes_per_block ||
        texture_base > base_address || key.endianness != endianness ||
        (key.pitch << 5) != pitch || width > aligned_width) {
      return;
    }
    const uint32_t texture_length =
        xe::align(texture->GetGuestBaseSize(), UINT32_C(16));
    ResolveTextureRefreshTarget::Alias current;
    if (texture_base != base_address || dest_offset_x || dest_offset_y ||
        width != aligned_width ||
        xe::align(key.GetHeight(), uint32_t(8)) != height ||
        texture_length != length) {
      // The tiled layout stores whole 32x32 tiles one after another, row by
      // row of the pitch, and a resolve addresses its destination in them: a
      // base that many tiles into the texture puts the rectangle at that tile
      // of it. Keep all texels outside this rectangle, and require them
      // current now, or the texture covered by such rectangles alone.
      const uint64_t row_bytes =
          uint64_t(pitch) * FormatInfo::Get(key.format)->bytes_per_block();
      const uint64_t tile_bytes = uint64_t(32 * 32) * bytes_per_block;
      const uint64_t delta = base_address - texture_base;
      if (!row_bytes || (pitch & 31) || delta % tile_bytes ||
          (delta && !whole_tiles)) {
        return;
      }
      const uint64_t offset_x =
          delta / tile_bytes % (pitch >> 5) * 32 + dest_offset_x;
      const uint64_t offset_y = delta / (row_bytes * 32) * 32 + dest_offset_y;
      if (offset_x + width > aligned_width ||
          offset_y + height > key.GetHeight() ||
          address - texture_base + uint64_t(length) > texture_length) {
        return;
      }
      current.partial = true;
      current.offset_x = uint32_t(offset_x);
      current.offset_y = uint32_t(offset_y);
      auto global_lock = xe::global_critical_region::Acquire();
      if (texture->base_outdated(global_lock)) {
        // Texels outside the rectangle are stale. Writing it is still worth
        // it when it extends what earlier resolves rewrote, or is large
        // enough for the rest to follow in one more: the two halves of a
        // surface resolved side by side.
        const auto& cover = texture->resolve_refresh_cover_;
        uint32_t x0 = current.offset_x, y0 = current.offset_y;
        uint32_t x1 = x0 + width, y1 = y0 + height;
        if (!(cover.active && cover.watch &&
              ResolveRefreshCoverUnion(cover.x0, cover.y0, cover.x1, cover.y1,
                                       x0, y0, x1, y1)) &&
            uint64_t(width) * height * 2 <
                uint64_t(key.GetWidth()) * key.GetHeight()) {
          return;
        }
        current.accumulate = true;
      } else {
        current.invalidation_count =
            texture->base_invalidation_count(global_lock);
      }
    }
    auto* write_view = texture->GetOrCreateResolveWriteView();
    if (!write_view) {
      return;
    }
    // The shader broadcasts one texel at one coordinate to all destinations.
    // Other shapes or conversions retain their normal reload path.
    if (raw ? write_view->pixelFormat() != MTL::PixelFormatR32Uint
            : target_out && (transform != target_out.transform ||
                             write_view->pixelFormat() !=
                                 primary.write_texture->pixelFormat())) {
      return;
    }
    if (target_out &&
        (current.offset_x != primary.offset_x ||
         current.offset_y != primary.offset_y ||
         write_view->width() != primary.write_texture->width() ||
         write_view->height() != primary.write_texture->height())) {
      return;
    }
    current.cache_texture = texture;
    current.write_texture = NS::RetainPtr(write_view);
    // Do not issue concurrent writes through two views of the same storage: an
    // image shared with a destination that takes the same texels is written
    // with it.
    for (uint32_t i = 0; i < target_out.count; ++i) {
      if (GetRootTexture(target_out.destinations[i].write_texture.get()) !=
          GetRootTexture(write_view)) {
        continue;
      }
      if (raw == (i >= target_out.count - target_out.raw_count) &&
          target_out.shared_count < target_out.shared.size()) {
        target_out.shared[target_out.shared_count++] = std::move(current);
      }
      return;
    }
    if (target_out.count == target_out.destinations.size()) {
      return;
    }
    if (!target_out) {
      target_out.width = width;
      target_out.height = height;
      target_out.transform = transform;
    }
    target_out.destinations[target_out.count++] = std::move(current);
    target_out.raw_count += raw;
  };
  for (MetalTexture* texture : resolve_refresh_textures_) {
    add_texture(texture, false);
  }
  if (target_out && depth) {
    for (MetalTexture* texture : resolve_refresh_textures_) {
      add_texture(texture, true);
    }
  }
  target_out.ForEachTexture(
      [&](const ResolveTextureRefreshTarget::Alias& refreshed) {
        auto* texture = static_cast<MetalTexture*>(refreshed.cache_texture);
        // A resolve refreshes it after its load before a pass: that load was
        // not needed.
        if (texture->loaded_before_pass_unused_) {
          texture->loaded_before_pass_unused_ = false;
          ErasePassSplittingTexture(texture,
                                    texture->loaded_before_pass_draw_index_);
        }
        texture->MarkAsUsed();
        texture->used_submission_ = command_processor_->GetCurrentSubmission();
      });
}

void MetalTextureCache::PublishDirectResolveTextureRefresh(
    const ResolveTextureRefreshTarget& target) {
  target.ForEachTexture([&](const ResolveTextureRefreshTarget::Alias&
                                refreshed) {
    auto* texture = static_cast<MetalTexture*>(refreshed.cache_texture);
    if (std::find(resolve_refresh_textures_.begin(),
                  resolve_refresh_textures_.end(),
                  texture) == resolve_refresh_textures_.end() ||
        texture->GetOrCreateResolveWriteView() !=
            refreshed.write_texture.get()) {
      return;
    }

    // Called right after the resolve marked the range GPU-written, which
    // made every page of it valid and invalidated the texture. A CPU write
    // since then invalidated pages again, which MakeUpToDateAndWatch
    // refuses, so the texture reloads. A CPU write before that is
    // overwritten by the resolve, which covers the whole texture, in shared
    // memory and in the texture alike. Publishing installs the ordinary
    // watch under the same lock, so later writes take the normal path.
    auto global_lock = xe::global_critical_region::Acquire();
    if (refreshed.accumulate) {
      auto& cover = texture->resolve_refresh_cover_;
      uint32_t x0 = refreshed.offset_x, y0 = refreshed.offset_y;
      uint32_t x1 = x0 + target.width, y1 = y0 + target.height;
      // The rectangle joins what was rewritten before it only if this
      // resolve's own write, the latest, is the first to the texture's memory
      // since. Guest memory under the earlier rectangle is watched since its
      // resolve marked it valid, so a CPU write there fired too.
      const bool cover_holds =
          cover.active && !cover.watch &&
          cover.fired_sequence == shared_memory().fire_sequence(global_lock);
      const bool joined =
          cover_holds && ResolveRefreshCoverUnion(cover.x0, cover.y0, cover.x1,
                                                  cover.y1, x0, y0, x1, y1);
      texture->DropResolveRefreshCover(global_lock);
      if (!texture->base_outdated(global_lock)) {
        return;
      }
      if (joined && !x0 && !y0 && x1 >= texture->key().GetWidth() &&
          y1 >= texture->key().GetHeight()) {
        texture->MakeUpToDateAndWatch(global_lock);
        return;
      }
      cover.x0 = x0;
      cover.y0 = y0;
      cover.x1 = x1;
      cover.y1 = y1;
      cover.fired_sequence = 0;
      cover.watch = shared_memory().WatchMemoryRange(
          texture->key().base_page << 12, texture->GetGuestBaseSize(),
          MetalTexture::ResolveRefreshCoverWatchCallback, texture, nullptr, 0);
      cover.active = cover.watch != nullptr;
      return;
    }
    if (refreshed.partial &&
        (texture->base_invalidation_count(global_lock) !=
             refreshed.invalidation_count + 1 ||
         !texture->base_last_invalidated_by_gpu(global_lock))) {
      return;
    }
    if (texture->base_outdated(global_lock)) {
      texture->MakeUpToDateAndWatch(global_lock);
    }
  });
}

MetalTextureCache::TextureImage MetalTextureCache::AcquireResolveRefreshStorage(
    MTL::Texture* write_view) {
  MTL::Texture* like = write_view ? write_view->parentTexture() : nullptr;
  if (!like) {
    return {};
  }
  for (auto it = resolve_refresh_storage_pool_.begin();
       it != resolve_refresh_storage_pool_.end(); ++it) {
    if (it->texture->pixelFormat() == like->pixelFormat() &&
        it->texture->width() == like->width() &&
        it->texture->height() == like->height() &&
        it->write_view->pixelFormat() == write_view->pixelFormat()) {
      TextureImage image = std::move(*it);
      resolve_refresh_storage_pool_.erase(it);
      return image;
    }
  }
  TextureImage image;
  image.texture = CreateCacheTexture(
      MTL::TextureType2DArray, uint32_t(like->width()),
      uint32_t(like->height()), 1, like->pixelFormat(), 1, like->usage());
  if (image.texture) {
    image.write_view = NS::TransferPtr(
        image.texture->newTextureView(write_view->pixelFormat()));
  }
  return image.write_view ? std::move(image) : TextureImage();
}

void MetalTextureCache::RetireImage(TextureImage image) {
  retired_images_.emplace_back(command_processor_->GetCurrentSubmission(),
                               std::move(image));
}

MetalTextureCache::MetalTexture* MetalTextureCache::FindResolveAliasImageOwner(
    const TextureKey& key) {
  const LoadShaderIndex load_shader = GetLoadShaderIndexForKey(key);
  if (load_shader != kLoadShaderIndex32bpb &&
      load_shader != kLoadShaderIndex64bpb) {
    return nullptr;
  }
  for (MetalTexture* texture : resolve_refresh_textures_) {
    const TextureKey& other = texture->key();
    // Everything but the format: IsResolveRefreshKey fixes the rest of the
    // shape (one tiled 2D level and layer, no mips, unsigned).
    if (other.base_page != key.base_page ||
        other.width_minus_1 != key.width_minus_1 ||
        other.height_minus_1 != key.height_minus_1 ||
        other.pitch != key.pitch || other.endianness != key.endianness ||
        other.format == key.format ||
        GetLoadShaderIndexForKey(other) != load_shader) {
      continue;
    }
    return texture;
  }
  return nullptr;
}

void MetalTextureCache::MoveResolveAliasViews(MTL::Texture* old_root,
                                              MTL::Texture* new_root,
                                              const MetalTexture* except) {
  new_root = GetRootTexture(new_root);
  for (MetalTexture* texture : resolve_refresh_textures_) {
    if (texture == except ||
        GetRootTexture(texture->metal_texture()) != old_root) {
      continue;
    }
    TextureImage image;
    image.texture = NS::TransferPtr(new_root->newTextureView(
        texture->metal_pixel_format_, MTL::TextureType2DArray,
        NS::Range::Make(0, new_root->mipmapLevelCount()),
        NS::Range::Make(0, new_root->arrayLength())));
    if (!image.texture) {
      // newTextureView allocates no image memory, so this isn't expected.
      XELOGE("Texture 0x{:08X}: no view of its moved shared image",
             texture->key().base_page << 12);
      assert_always();
      continue;
    }
    // Commands encoded so far may still use the old view and its views.
    std::swap(texture->image_, image);
    RetireImage(std::move(image));
  }
}

MTL::RenderPipelineState* MetalTextureCache::GetRenderPassLoadPipeline(
    LoadShaderIndex load_shader, uint32_t source_start,
    uint32_t source_length) {
  const auto* const pass_formats =
      command_processor_->GetRenderPassFormatsForLoad(source_start,
                                                      source_length);
  if (!pass_formats) {
    return nullptr;
  }
  const auto& formats = *pass_formats;
  for (const RenderPassLoadPipeline& made : render_pass_load_pipelines_) {
    if (made.load_shader == load_shader && made.formats == formats) {
      return made.pipeline.get();
    }
  }
  auto descriptor =
      NS::TransferPtr(MTL::RenderPipelineDescriptor::alloc()->init());
  descriptor->setVertexFunction(load_vertex_functions_[load_shader].get());
  descriptor->setRasterizationEnabled(false);
  for (uint32_t i = 0; i < xenos::kMaxColorRenderTargets; ++i) {
    descriptor->colorAttachments()->object(i)->setPixelFormat(formats.color[i]);
  }
  descriptor->setDepthAttachmentPixelFormat(formats.depth);
  descriptor->setStencilAttachmentPixelFormat(formats.stencil);
  descriptor->setRasterSampleCount(formats.sample_count);
  NS::Error* error = nullptr;
  MTL::RenderPipelineState* pipeline =
      command_processor_->GetMetalDevice()->newRenderPipelineState(
          descriptor.get(), &error);
  if (!pipeline) {
    XELOGE("Metal: failed to create a render pass load pipeline: {}",
           error ? error->localizedDescription()->utf8String() : "unknown");
  }
  // A failure is remembered too, so it's not retried at every load.
  render_pass_load_pipelines_.push_back(
      {load_shader, formats, NS::TransferPtr(pipeline)});
  return pipeline;
}

bool MetalTextureCache::LoadInRenderPass(
    MetalTexture& texture, LoadShaderIndex load_shader,
    const LoadDispatch& dispatch, uint32_t row_pitch_bytes, uint32_t size_bytes,
    uint32_t source_start, uint32_t source_length) {
  MTL::Texture* old_image = texture.metal_texture();
  MTL::Texture* old_root = GetRootTexture(old_image);
  // The texture's own image, or the one an earlier load in a pass gave it (a
  // view of a buffer's image); a view of another texture's image keeps it.
  if (!load_vertex_functions_[load_shader] ||
      (old_root != old_image &&
       (old_image->parentTexture() != old_root || !old_root->buffer())) ||
      old_image->textureType() != MTL::TextureType2DArray ||
      old_image->arrayLength() != 1 || old_image->mipmapLevelCount() != 1) {
    return false;
  }
  // A linear image: uncompressed color formats only, rows aligned for it.
  MTL::Device* device = command_processor_->GetMetalDevice();
  const MTL::PixelFormat format = old_image->pixelFormat();
  if (uint32_t(format) >= uint32_t(MTL::PixelFormatBC1_RGBA)) {
    return false;
  }
  const NS::UInteger alignment =
      device->minimumLinearTextureAlignmentForPixelFormat(format);
  if (!alignment || row_pitch_bytes % alignment) {
    return false;
  }
  MTL::RenderPipelineState* pipeline =
      GetRenderPassLoadPipeline(load_shader, source_start, source_length);
  if (!pipeline) {
    return false;
  }
  auto image_buffer = NS::TransferPtr(
      device->newBuffer(size_bytes, MTL::ResourceStorageModePrivate));
  if (!image_buffer) {
    return false;
  }
  MTL::TextureDescriptor* descriptor =
      MTL::TextureDescriptor::texture2DDescriptor(format, old_image->width(),
                                                  old_image->height(), false);
  descriptor->setStorageMode(MTL::StorageModePrivate);
  descriptor->setUsage(old_image->usage());
  auto linear =
      NS::TransferPtr(image_buffer->newTexture(descriptor, 0, row_pitch_bytes));
  // The view keeps the linear image, which keeps the buffer.
  TextureImage image;
  if (linear) {
    image.texture = NS::TransferPtr(
        linear->newTextureView(format, MTL::TextureType2DArray,
                               NS::Range::Make(0, 1), NS::Range::Make(0, 1)));
  }
  if (!image.texture) {
    return false;
  }
  command_processor_->EncodeLoadInRenderPass(
      pipeline, dispatch.constants, dispatch.constants_offset,
      image_buffer.get(), dispatch.source, dispatch.source_offset, source_start,
      source_length,
      uint32_t(dispatch.threadgroups.width * dispatch.threads_per_group.width),
      uint32_t(dispatch.threadgroups.height *
               dispatch.threads_per_group.height));
  // The draws before the load keep sampling the former image and its views.
  std::swap(texture.image_, image);
  RetireImage(std::move(image));
  // Textures sharing the former image get the new one, of the same data.
  MoveResolveAliasViews(old_root, texture.metal_texture(), &texture);
  OnGatherInputsChanged();
  return true;
}

void MetalTextureCache::SwapResolveRefreshStorage(MTL::Texture* write_view,
                                                  TextureImage& storage) {
  // The caller holds write_view, so a texture created since can't have it.
  auto it = std::find_if(
      resolve_refresh_textures_.begin(), resolve_refresh_textures_.end(),
      [&](const MetalTexture* texture) {
        return texture->image_.write_view.get() == write_view;
      });
  if (it == resolve_refresh_textures_.end()) {
    return;
  }
  // A view is of the image, and keyed by everything it's created from, so
  // the views move along with it.
  std::swap((*it)->image_, storage);
  // Textures sharing the former image move to the new one, which holds what
  // the resolve wrote for them.
  MoveResolveAliasViews(GetRootTexture(storage.texture.get()),
                        (*it)->metal_texture(), *it);
  // The draws after this bind the new image.
  OnGatherInputsChanged();
}

void MetalTextureCache::ReleaseResolveRefreshStorage(TextureImage storage) {
  constexpr size_t kMaxFreeStorage = 16;
  if (!storage) {
    return;
  }
  if (resolve_refresh_storage_pool_.size() < kMaxFreeStorage) {
    resolve_refresh_storage_pool_.push_back(std::move(storage));
  } else {
    RetireImage(std::move(storage));
  }
}

MTL::Buffer* MetalTextureCache::AcquireUploadBuffer(size_t size) {
  size = xe::round_up(size, size_t(256));
  const uint64_t completed = command_processor_->GetCompletedSubmission();
  UploadBuffer* best = nullptr;
  for (UploadBuffer& buffer : upload_buffers_) {
    if (buffer.submission <= completed && buffer.size >= size &&
        (!best || buffer.size < best->size)) {
      best = &buffer;
    }
  }
  if (!best) {
    auto buffer =
        NS::TransferPtr(command_processor_->GetMetalDevice()->newBuffer(
            size, MTL::ResourceStorageModeShared));
    if (!buffer) {
      return nullptr;
    }
    upload_buffers_size_ += size;
    best = &upload_buffers_.emplace_back(std::move(buffer), size);
  }
  best->submission = command_processor_->GetCurrentSubmission();
  return best->buffer.get();
}

void MetalTextureCache::EncodeLoadCommands(LoadCommands& commands,
                                           MTL::CommandBuffer* ahead) {
  SCOPE_profile_cpu_f("gpu");
  if (!commands.dispatches.empty()) {
    MetalBufferHazards::Encoder* hazards = nullptr;
    MTL::ComputeCommandEncoder* const encoder =
        ahead ? command_processor_->NewComputeEncoder(ahead, MetalWork::kUpload)
              : command_processor_->BeginSharedComputeEncoder(
                    &hazards, MetalWork::kUpload);
    // The loads ahead read copies of guest memory only.
    assert_true(!ahead || commands.shared_memory_reads.empty());
    bool conflict = false;
    for (const auto& [start, length] : commands.shared_memory_reads) {
      conflict |= hazards->Access(start, length, false);
    }
    if (conflict) {
      encoder->memoryBarrier(MTL::BarrierScopeBuffers);
    }
    MTL::ComputePipelineState* bound_pipeline = nullptr;
    MTL::Buffer* bound_source = nullptr;
    size_t bound_source_offset = 0;
    for (const LoadDispatch& dispatch : commands.dispatches) {
      if (dispatch.pipeline != bound_pipeline) {
        encoder->setComputePipelineState(dispatch.pipeline);
        bound_pipeline = dispatch.pipeline;
      }
      if (dispatch.source != bound_source ||
          dispatch.source_offset != bound_source_offset) {
        encoder->setBuffer(dispatch.source, dispatch.source_offset, 2);
        bound_source = dispatch.source;
        bound_source_offset = dispatch.source_offset;
      }
      encoder->setBuffer(dispatch.constants, dispatch.constants_offset, 0);
      if (dispatch.dest) {
        encoder->setBuffer(dispatch.dest, dispatch.dest_offset, 1);
      } else {
        // Slang packs Metal texture arguments separately from HLSL registers.
        encoder->setTexture(dispatch.dest_texture, 0);
      }
      encoder->dispatchThreadgroups(dispatch.threadgroups,
                                    dispatch.threads_per_group);
    }
    if (ahead) {
      encoder->endEncoding();
    }
  }
  if (!commands.copies.empty()) {
    MTL::BlitCommandEncoder* const blit = command_processor_->NewBlitEncoder(
        ahead ? ahead : command_processor_->EnsureCommandBuffer(),
        MetalWork::kUpload);
    for (const LoadCopy& copy : commands.copies) {
      blit->copyFromBuffer(
          copy.source, copy.source_offset, copy.source_bytes_per_row,
          copy.source_bytes_per_image, copy.size, copy.dest_texture,
          copy.dest_slice, copy.dest_level, MTL::Origin::Make(0, 0, 0));
    }
    blit->endEncoding();
  }
  commands.dispatches.clear();
  commands.shared_memory_reads.clear();
  commands.copies.clear();
  commands.textures.clear();
}

void MetalTextureCache::FlushDeferredLoads() {
  if (deferred_loads_.empty()) {
    return;
  }
  ScopedAutoreleasePool autorelease_pool;
  EncodeLoadCommands(deferred_loads_);
}

void MetalTextureCache::SetPassSplittingTexture(MetalTexture* texture,
                                                uint32_t draw_index) {
  if (std::find(
          pass_splitting_textures_.begin(), pass_splitting_textures_.end(),
          std::pair(draw_index, texture)) != pass_splitting_textures_.end()) {
    return;
  }
  auto is_of_texture = [&](const auto& entry) {
    return entry.second == texture;
  };
  if (std::count_if(pass_splitting_textures_.begin(),
                    pass_splitting_textures_.end(),
                    is_of_texture) >= kMaxPassesSplitByTexture) {
    pass_splitting_textures_.erase(
        std::find_if(pass_splitting_textures_.begin(),
                     pass_splitting_textures_.end(), is_of_texture));
  }
  pass_splitting_textures_.emplace_back(draw_index, texture);
}

void MetalTextureCache::ErasePassSplittingTexture(MetalTexture* texture,
                                                  uint32_t draw_index) {
  std::erase(pass_splitting_textures_, std::pair(draw_index, texture));
}

void MetalTextureCache::LoadPassSplittingTexturesBeforePass() {
  if (pass_splitting_textures_.empty() ||
      command_processor_->HasActiveRenderEncoder()) {
    return;
  }
  Texture* outdated[64];
  uint32_t outdated_count = 0;
  const uint32_t pass_draw_index = command_processor_->frame_draw_index();
  // Copied, as entries are erased below, of other draws too.
  pass_splitting_candidates_.clear();
  for (const auto& [draw_index, texture] : pass_splitting_textures_) {
    if (draw_index == pass_draw_index) {
      pass_splitting_candidates_.push_back(texture);
    }
  }
  for (MetalTexture* texture : pass_splitting_candidates_) {
    // Not bound since its last load before a pass: that pass doesn't read it
    // anymore.
    if (texture->loaded_before_pass_unused_) {
      texture->loaded_before_pass_unused_ = false;
      ErasePassSplittingTexture(texture,
                                texture->loaded_before_pass_draw_index_);
      if (texture->loaded_before_pass_draw_index_ == pass_draw_index) {
        continue;
      }
    }
    // Only data the GPU wrote; a load of guest memory the CPU wrote runs ahead
    // of the command buffer anyway, and the texture may go unused.
    const TextureKey& key = texture->key();
    const bool base_gpu_written =
        texture->base_outdated_lockless() &&
        !shared_memory().IsRangeValid(key.base_page << 12,
                                      texture->GetGuestBaseSize(), true);
    const bool mips_gpu_written =
        texture->mips_outdated_lockless() &&
        !shared_memory().IsRangeValid(key.mip_page << 12,
                                      texture->GetGuestMipsSize(), true);
    if (base_gpu_written || mips_gpu_written) {
      texture->loaded_before_pass_unused_ = true;
      texture->loaded_before_pass_draw_index_ = pass_draw_index;
      // The loads upload guest memory, which ensures a command buffer, which
      // processes completed submissions and destroys unused textures over the
      // memory limit. A texture used in the current submission is kept, so
      // none in this batch is destroyed under its pointer.
      texture->MarkAsUsed();
      outdated[outdated_count++] = texture;
      if (outdated_count == xe::countof(outdated)) {
        break;
      }
    }
  }
  loading_pass_splitting_textures_ = true;
  LoadTexturesData(outdated, outdated_count);
  loading_pass_splitting_textures_ = false;
  // The gather marks the textures it returns as used and clears
  // loaded_before_pass_unused_. The argument binder gathers every binding at
  // least once per submission (ResetUploadCaches at each commit), then only
  // changed ones; a texture loaded here that stays bound must be seen in this
  // pass, so the next draw gathers every binding.
  if (outdated_count) {
    OnGatherInputsChanged();
  }
}

void MetalTextureCache::CommitLoadsAhead() {
  if (loads_ahead_.empty()) {
    return;
  }
  ScopedAutoreleasePool autorelease_pool;
  MTL::CommandBuffer* cmd = command_processor_->CreateAccountedCommandBuffer(
      MetalCommandProcessor::CommandBufferKind::kTextureUploadPrivate);
  if (!cmd) {
    XELOGE("MetalTextureCache: no command buffer for the texture loads ahead");
    loads_ahead_ = LoadCommands();
    return;
  }
  EncodeLoadCommands(loads_ahead_, cmd);
  cmd->commit();
}

constexpr std::array<MetalTextureCache::HostFormats, 64>
    MetalTextureCache::kHostFormats = [] {
      std::array<HostFormats, 64> formats;
      auto at = [&](xenos::TextureFormat format) -> HostFormats& {
        return formats[uint32_t(format)];
      };
      using F = xenos::TextureFormat;
      constexpr uint32_t kRRRR = xenos::XE_GPU_TEXTURE_SWIZZLE_RRRR;
      constexpr uint32_t kRGGG = xenos::XE_GPU_TEXTURE_SWIZZLE_RGGG;
      constexpr uint32_t kRGBB = xenos::XE_GPU_TEXTURE_SWIZZLE_RGBB;
      // ABGR4Unorm, Metal's only 4444 format, reads the output of the ARGB4
      // load shaders with red and blue exchanged.
      constexpr uint32_t kBGRA = XE_GPU_MAKE_TEXTURE_SWIZZLE(B, G, R, A);

      at(F::k_8) = at(F::k_8_A) = at(F::k_8_B) = {
          .host = {MTL::PixelFormatR8Unorm, kLoadShaderIndex8bpb},
          .swizzle = kRRRR,
          .signed_view = MTL::PixelFormatR8Snorm};
      at(F::k_8_8) = {.host = {MTL::PixelFormatRG8Unorm, kLoadShaderIndex16bpb},
                      .swizzle = kRGGG,
                      .signed_view = MTL::PixelFormatRG8Snorm};
      at(F::k_8_8_8_8) = at(F::k_8_8_8_8_A) = {
          .host = {MTL::PixelFormatRGBA8Unorm, kLoadShaderIndex32bpb},
          .signed_view = MTL::PixelFormatRGBA8Snorm};
      at(F::k_1_5_5_5) = {.host = {MTL::PixelFormatBGR5A1Unorm,
                                   kLoadShaderIndexR5G5B5A1ToB5G5R5A1}};
      at(F::k_5_6_5) = {
          .host = {MTL::PixelFormatB5G6R5Unorm, kLoadShaderIndexR5G6B5ToB5G6R5},
          .swizzle = kRGBB};
      // The load shader exchanges green and blue.
      at(F::k_6_5_5) = {.host = {MTL::PixelFormatB5G6R5Unorm,
                                 kLoadShaderIndexR5G5B6ToB5G6R5WithRBGASwizzle},
                        .swizzle = XE_GPU_MAKE_TEXTURE_SWIZZLE(R, B, G, G)};
      at(F::k_4_4_4_4) = {
          .host = {MTL::PixelFormatABGR4Unorm, kLoadShaderIndexRGBA4ToARGB4},
          .swizzle = kBGRA};
      at(F::k_2_10_10_10) = {
          .host = {MTL::PixelFormatRGB10A2Unorm, kLoadShaderIndex32bpb}};
      at(F::k_10_11_11) = {
          .host = {MTL::PixelFormatRGBA16Unorm,
                   kLoadShaderIndexR11G11B10ToRGBA16},
          .swizzle = kRGBB,
          .signed_separate = {MTL::PixelFormatRGBA16Snorm,
                              kLoadShaderIndexR11G11B10ToRGBA16SNorm}};
      at(F::k_11_11_10) = {
          .host = {MTL::PixelFormatRGBA16Unorm,
                   kLoadShaderIndexR10G11B11ToRGBA16},
          .swizzle = kRGBB,
          .signed_separate = {MTL::PixelFormatRGBA16Snorm,
                              kLoadShaderIndexR10G11B11ToRGBA16SNorm}};

      at(F::k_16) = {.host = {MTL::PixelFormatR16Unorm, kLoadShaderIndex16bpb},
                     .swizzle = kRRRR,
                     .signed_view = MTL::PixelFormatR16Snorm};
      at(F::k_16_16) = {
          .host = {MTL::PixelFormatRG16Unorm, kLoadShaderIndex32bpb},
          .swizzle = kRGGG,
          .signed_view = MTL::PixelFormatRG16Snorm};
      at(F::k_16_16_16_16) = {
          .host = {MTL::PixelFormatRGBA16Unorm, kLoadShaderIndex64bpb},
          .signed_view = MTL::PixelFormatRGBA16Snorm};
      at(F::k_16_EXPAND) = at(F::k_16_FLOAT) = {
          .host = {MTL::PixelFormatR16Float, kLoadShaderIndex16bpb},
          .swizzle = kRRRR};
      at(F::k_16_16_EXPAND) = at(F::k_16_16_FLOAT) = {
          .host = {MTL::PixelFormatRG16Float, kLoadShaderIndex32bpb},
          .swizzle = kRGGG};
      at(F::k_16_16_16_16_EXPAND) = at(F::k_16_16_16_16_FLOAT) = {
          .host = {MTL::PixelFormatRGBA16Float, kLoadShaderIndex64bpb}};
      at(F::k_32_FLOAT) = {
          .host = {MTL::PixelFormatR32Float, kLoadShaderIndex32bpb},
          .swizzle = kRRRR};
      at(F::k_32_32_FLOAT) = {
          .host = {MTL::PixelFormatRG32Float, kLoadShaderIndex64bpb},
          .swizzle = kRGGG};
      at(F::k_32_32_32_32_FLOAT) = {
          .host = {MTL::PixelFormatRGBA32Float, kLoadShaderIndex128bpb}};
      at(F::k_24_8) = {
          .host = {MTL::PixelFormatR32Float, kLoadShaderIndexDepthUnorm},
          .swizzle = kRRRR};
      at(F::k_24_8_FLOAT) = {
          .host = {MTL::PixelFormatR32Float, kLoadShaderIndexDepthFloat},
          .swizzle = kRRRR};

      at(F::k_DXT1) = {
          .host = {MTL::PixelFormatBC1_RGBA, kLoadShaderIndex64bpb},
          .decompressed = {MTL::PixelFormatRGBA8Unorm,
                           kLoadShaderIndexDXT1ToRGBA8}};
      at(F::k_DXT2_3) = {
          .host = {MTL::PixelFormatBC2_RGBA, kLoadShaderIndex128bpb},
          .decompressed = {MTL::PixelFormatRGBA8Unorm,
                           kLoadShaderIndexDXT3ToRGBA8}};
      at(F::k_DXT4_5) = {
          .host = {MTL::PixelFormatBC3_RGBA, kLoadShaderIndex128bpb},
          .decompressed = {MTL::PixelFormatRGBA8Unorm,
                           kLoadShaderIndexDXT5ToRGBA8}};
      at(F::k_DXN) = {
          .host = {MTL::PixelFormatBC5_RGUnorm, kLoadShaderIndex128bpb},
          .swizzle = kRGGG,
          .decompressed = {MTL::PixelFormatRG8Unorm, kLoadShaderIndexDXNToRG8}};
      at(F::k_DXT5A) = {
          .host = {MTL::PixelFormatBC4_RUnorm, kLoadShaderIndex64bpb},
          .swizzle = kRRRR,
          .decompressed = {MTL::PixelFormatR8Unorm, kLoadShaderIndexDXT5AToR8}};
      // No host counterpart, always decompressed.
      at(F::k_DXT3A) = {
          .host = {MTL::PixelFormatR8Unorm, kLoadShaderIndexDXT3A},
          .swizzle = kRRRR};
      at(F::k_DXT3A_AS_1_1_1_1) = {.host = {MTL::PixelFormatABGR4Unorm,
                                            kLoadShaderIndexDXT3AAs1111ToARGB4},
                                   .swizzle = kBGRA};
      at(F::k_CTX1) = {
          .host = {MTL::PixelFormatRG8Unorm, kLoadShaderIndexCTX1}};

      at(F::k_8_8_8_8).direct_load = at(F::k_2_10_10_10).direct_load =
          at(F::k_16_16_16_16_FLOAT).direct_load =
              at(F::k_32_FLOAT).direct_load = true;
      return formats;
    }();

bool MetalTextureCache::IsDecompressionNeededForKey(TextureKey key) const {
  if (GetHostFormats(key).decompressed.format == MTL::PixelFormatInvalid) {
    return false;
  }
  // BC support is GPU-family dependent on iOS. Creating BC textures on a
  // device that doesn't support them may trip Metal validation and abort.
  if (!supports_bc_texture_compression_) {
    return true;
  }
  const FormatInfo* format_info = FormatInfo::Get(key.format);
  return (key.GetWidth() & (format_info->block_width - 1)) ||
         (key.GetHeight() & (format_info->block_height - 1));
}

const MetalTextureCache::HostFormat& MetalTextureCache::GetHostFormatForKey(
    TextureKey key) const {
  const HostFormats& formats = GetHostFormats(key);
  if (key.signed_separate) {
    return formats.signed_separate;
  }
  return IsDecompressionNeededForKey(key) ? formats.decompressed : formats.host;
}

bool MetalTextureCache::LoadTextureDataFromResidentMemoryImpl(Texture& texture,
                                                              bool load_base,
                                                              bool load_mips) {
  SCOPE_profile_cpu_f("gpu");
  auto& metal_texture = static_cast<MetalTexture&>(texture);
  const TextureKey& key = texture.key();

  const texture_util::TextureGuestLayout& guest_layout = texture.guest_layout();
  const bool is_3d = key.dimension == xenos::DataDimension::k3D;
  const uint32_t width = key.GetWidth();
  const uint32_t height = key.GetHeight();
  const uint32_t depth = is_3d ? key.GetDepthOrArraySize() : 1;
  const uint32_t array_size = is_3d ? 1 : key.GetDepthOrArraySize();

  const uint32_t level_first = load_base ? 0 : 1;
  const uint32_t level_last = load_mips ? key.mip_max_level : 0;
  const LoadShaderIndex load_shader = GetLoadShaderIndexForKey(key);
  if (level_first > level_last || load_shader == kLoadShaderIndexUnknown) {
    return false;
  }
  MTL::ComputePipelineState* pipeline = load_pipelines_[load_shader].get();
  if (!pipeline) {
    return false;
  }
  const LoadShaderInfo& load_shader_info = GetLoadShaderInfo(load_shader);

  // Sizes in blocks of the guest and of the host, which has 1x1 ones unless its
  // format is compressed too.
  const FormatInfo* const format_info = FormatInfo::Get(key.format);
  const uint32_t block_width = format_info->block_width;
  const uint32_t block_height = format_info->block_height;
  const bool host_block_compressed =
      GetHostFormats(key).decompressed.format != MTL::PixelFormatInvalid &&
      !IsDecompressionNeededForKey(key);
  const uint32_t host_block_width = host_block_compressed ? block_width : 1;
  const uint32_t host_block_height = host_block_compressed ? block_height : 1;
  const uint32_t host_x_blocks_per_thread =
      (block_width / host_block_width)
      << load_shader_info.guest_x_blocks_per_thread_log2;

  // What is stored: the base at 0, then the mips, up to the packed tail, which
  // the levels from packed_level on are in. A tail starting at level 0 is
  // stored for the base and for the mips, at 0 and 1.
  struct StoredLevel {
    const texture_util::TextureGuestLayout::Level* guest;
    // In texels.
    uint32_t width;
    uint32_t height;
    uint32_t depth;
    size_t dest_offset;
    uint32_t row_pitch_bytes;
    uint32_t image_bytes;
  };
  StoredLevel stored_levels[1 + xenos::kTextureMaxMips];
  const uint32_t level_packed = guest_layout.packed_level;
  const uint32_t stored_max = std::max(level_packed, UINT32_C(1));
  const uint32_t stored_first = std::min(level_first, stored_max);
  const uint32_t stored_last = std::min(level_last, stored_max);
  uint32_t stored_count = 0;
  size_t dest_buffer_size = 0;
  for (uint32_t i = stored_first; i <= stored_last; ++i) {
    const uint32_t level = level_packed ? i : 0;
    StoredLevel& stored = stored_levels[i];
    stored.guest = i ? &guest_layout.mips[level] : &guest_layout.base;
    if (!stored.guest->level_data_extent_bytes) {
      stored.guest = nullptr;
      continue;
    }
    ++stored_count;
    if (level == level_packed) {
      stored.width = stored.guest->x_extent_blocks * block_width;
      stored.height = stored.guest->y_extent_blocks * block_height;
      stored.depth = stored.guest->z_extent;
    } else {
      stored.width = std::max(width >> level, uint32_t(1));
      stored.height = std::max(height >> level, uint32_t(1));
      stored.depth = std::max(depth >> level, uint32_t(1));
    }
    stored.dest_offset = dest_buffer_size;
    stored.row_pitch_bytes =
        xe::align(xe::round_up(xe::round_up(stored.width, host_block_width) /
                                   host_block_width,
                               host_x_blocks_per_thread) *
                      load_shader_info.bytes_per_host_block,
                  UINT32_C(256));
    stored.image_bytes =
        stored.row_pitch_bytes *
        (xe::round_up(stored.height, host_block_height) / host_block_height);
    dest_buffer_size += size_t(stored.image_bytes) * stored.depth * array_size;
  }
  if (!stored_count) {
    return false;
  }

  // The base and the mips, where they're loaded from.
  struct Part {
    bool load;
    uint32_t guest_address;
    uint32_t guest_size;
    // With what a final 16-byte fetch may extend past the part.
    uint32_t snapshot_length;
    size_t snapshot_offset;
    MTL::Buffer* source;
    size_t source_offset;
  };
  Part parts[2] = {
      {load_base, uint32_t(key.base_page) << 12, texture.GetGuestBaseSize()},
      {load_mips, uint32_t(key.mip_page) << 12, texture.GetGuestMipsSize()}};
  constexpr uint32_t kFetchSlack = 16;

  // Stage small CPU-only parts after the constants so the deferred GPU load
  // reads immutable bytes after this copy. This does not make concurrent guest
  // stores atomic; the ordinary texture validity and watch checks still apply.
  // GPU-written parts (resolves, memory exports) stay in shared memory, where
  // their pending writes are ordered before the load. The size limit bounds
  // staging allocation and CPU copy cost.
  constexpr uint32_t kSnapshotMaxBytes = UINT32_C(1) << 20;
  size_t constants_buffer_size =
      sizeof(MetalLoadConstants) * stored_count * array_size;
  // Whether anything is read from memory the GPU may have written.
  bool reads_gpu_memory = false;
  for (Part& part : parts) {
    if (!part.load) {
      continue;
    }
    const uint32_t length = xe::align(part.guest_size, UINT32_C(16));
    auto global_lock = xe::global_critical_region::Acquire();
    if (length && length <= kSnapshotMaxBytes &&
        shared_memory().IsRangeValid(part.guest_address, length, true)) {
      part.snapshot_length = length;
      part.snapshot_offset = xe::align(constants_buffer_size, size_t(256));
      constants_buffer_size = part.snapshot_offset + length + kFetchSlack;
    }
    reads_gpu_memory |= !part.snapshot_length;
  }

  // A tiled single-level 2D base of a format with a raw-word loader is written
  // straight into the texture through its resolve refresh write view, without
  // a scratch buffer and a blit. The loaders write 8 32-bit or 4 64-bit texels
  // per thread.
  MTL::Texture* direct_view = nullptr;
  const bool is_64bpb = load_shader == kLoadShaderIndex64bpb;
  if (GetHostFormats(key).direct_load && !key.packed_mips &&
      key.endianness ==
          (is_64bpb ? xenos::Endian::k8in16 : xenos::Endian::k8in32) &&
      !(width & (is_64bpb ? 3 : 7)) && IsResolveRefreshKey(key)) {
    MTL::ComputePipelineState* direct_pipeline =
        (is_64bpb ? load_direct_raw64_pipeline_ : load_direct_raw32_pipeline_)
            .get();
    direct_view =
        direct_pipeline ? metal_texture.GetOrCreateResolveWriteView() : nullptr;
    if (direct_view) {
      pipeline = direct_pipeline;
    }
  }
  // The upload buffers are used again once its submission completes.
  MTL::Buffer* const constants_buffer =
      command_processor_->EnsureCommandBuffer()
          ? AcquireUploadBuffer(constants_buffer_size)
          : nullptr;
  if (!constants_buffer) {
    return false;
  }
  auto* const constants_data =
      static_cast<uint8_t*>(constants_buffer->contents());
  const uint64_t current_submission =
      command_processor_->GetCurrentSubmission();

  LoadCommands commands;
  auto& metal_shared_memory = static_cast<MetalSharedMemory&>(shared_memory());
  for (uint32_t i = 0; i < 2; ++i) {
    Part& part = parts[i];
    if (!part.load) {
      continue;
    }
    texture.loaded_guest_data[i].read_submission =
        part.snapshot_length ? 0 : current_submission;
    if (part.snapshot_length) {
      // With the slack: the buffer is pooled, and a load fetching past the
      // part must see what it would in shared memory, the guest bytes that
      // follow it, not what an earlier upload left there.
      uint8_t* snapshot = constants_data + part.snapshot_offset;
      const uint32_t copied =
          std::min(part.snapshot_length + kFetchSlack,
                   SharedMemory::kBufferSize - part.guest_address);
      std::memcpy(snapshot,
                  metal_shared_memory.GetXboxRamBase() + part.guest_address,
                  copied);
      std::memset(snapshot + copied, 0,
                  part.snapshot_length + kFetchSlack - copied);
      part.source = constants_buffer;
      part.source_offset = part.snapshot_offset;
    } else {
      part.source = metal_shared_memory.GetBuffer();
      commands.shared_memory_reads.emplace_back(
          part.guest_address,
          xe::align(part.guest_size, UINT32_C(16)) + kFetchSlack);
    }
  }

  // Encode into the current command buffer after ending the render pass that
  // may be open there, which the draw requesting the texture reopens.
  // The earlier draws in it then sample the old contents, and resolves earlier
  // in it are ordered before the load.
  const bool in_pass = command_processor_->HasActiveRenderEncoder();

  // A load that needs nothing from the current command buffer doesn't end the
  // open pass but is recorded for a command buffer committed right before it,
  // one per submission: nothing earlier in it uses the texture, and the load
  // reads only guest memory copied now, not shared memory. A load writing the
  // texture directly reads the same copy, so it goes ahead too. Without an open
  // pass, loading into the current command buffer splits nothing, and the GPU
  // can overlap the load with the work around it.
  const bool load_ahead = in_pass && !reads_gpu_memory &&
                          metal_texture.used_submission_ != current_submission;
  // A load of data the GPU wrote earlier in the command buffer ending an open
  // pass is done before the same pass in later frames instead. Loads of the
  // texture elsewhere in the frame, which end no pass, keep that: entries of
  // passes no longer reading it go once loaded before them for nothing. So do
  // those of a load repeated before any draw bound the texture; if the pass
  // itself writes the data, as a resolve in tile memory does, loading before it
  // doesn't help, and the texture isn't kept for such passes again. Until then
  // it is: a resolve can refresh a part of a texture that is up to date.
  const bool ends_pass = in_pass && reads_gpu_memory;
  const bool repeated = !loading_pass_splitting_textures_ &&
                        metal_texture.loaded_before_pass_unused_;
  const bool pass_writes_data =
      ends_pass && (repeated || metal_texture.pass_writes_repeat_load_) &&
      std::any_of(std::begin(parts), std::end(parts), [&](const Part& part) {
        return part.load && command_processor_->OpenRenderPassWritesMemory(
                                part.guest_address, part.guest_size);
      });
  if (repeated) {
    metal_texture.loaded_before_pass_unused_ = false;
    metal_texture.pass_writes_repeat_load_ |= pass_writes_data;
    ErasePassSplittingTexture(&metal_texture,
                              metal_texture.loaded_before_pass_draw_index_);
  }
  if (ends_pass && !pass_writes_data) {
    SetPassSplittingTexture(
        &metal_texture, command_processor_->render_encoder_frame_draw_index());
  }
  if (!load_ahead) {
    metal_texture.used_submission_ = current_submission;
  }

  ScopedAutoreleasePool autorelease_pool;
  const uint32_t group_width_log2 =
      load_shader_info.GetGuestXBlocksPerGroupLog2();
  for (uint32_t i = stored_first; i <= stored_last; ++i) {
    const StoredLevel& stored = stored_levels[i];
    if (!stored.guest) {
      continue;
    }
    const Part& part = parts[i != 0];
    const uint32_t size_blocks_x =
        (stored.width + (block_width - 1)) / block_width;
    const uint32_t size_blocks_y =
        (stored.height + (block_height - 1)) / block_height;
    MetalLoadConstants constants = {};
    constants.is_tiled_3d_endian =
        uint32_t(key.tiled) |
        (uint32_t(is_3d || texture.force_load_3d_tiling()) << 1) |
        (uint32_t(key.endianness) << 2);
    // Shared memory is bound whole.
    constants.guest_offset = part.snapshot_length ? 0 : part.guest_address;
    if (i) {
      constants.guest_offset +=
          guest_layout.mip_offsets_bytes[level_packed ? i : 0];
    }
    constants.guest_pitch_aligned =
        stored.guest->row_pitch_bytes / format_info->bytes_per_block();
    constants.guest_z_stride_block_rows_aligned =
        stored.guest->z_slice_stride_block_rows;
    constants.size_blocks[0] = size_blocks_x;
    constants.size_blocks[1] = size_blocks_y;
    constants.size_blocks[2] = stored.depth;
    constants.host_pitch = stored.row_pitch_bytes;
    constants.height_texels = stored.height;
    for (uint32_t slice = 0; slice < array_size; ++slice) {
      const size_t constants_offset =
          commands.dispatches.size() * sizeof(constants);
      std::memcpy(constants_data + constants_offset, &constants,
                  sizeof(constants));
      constants.guest_offset += stored.guest->array_slice_stride_bytes;

      LoadDispatch& dispatch = commands.dispatches.emplace_back();
      dispatch.pipeline = pipeline;
      dispatch.constants = constants_buffer;
      dispatch.constants_offset = constants_offset;
      dispatch.dest_offset = stored.dest_offset +
                             size_t(stored.image_bytes) * stored.depth * slice;
      dispatch.dest_texture = direct_view;
      dispatch.source = part.source;
      dispatch.source_offset = part.source_offset;
      dispatch.threadgroups = MTL::Size::Make(
          (size_blocks_x + ((1u << group_width_log2) - 1)) >> group_width_log2,
          (size_blocks_y + ((1u << kLoadGuestYBlocksPerGroupLog2) - 1)) >>
              kLoadGuestYBlocksPerGroupLog2,
          stored.depth);
      dispatch.threads_per_group =
          MTL::Size::Make(1u << kLoadGuestXThreadsPerGroupLog2,
                          1u << kLoadGuestYBlocksPerGroupLog2, 1);
    }
  }

  // Rather than end the open pass, write a new image inside it.
  if (ends_pass && !load_mips && commands.dispatches.size() == 1 &&
      LoadInRenderPass(metal_texture, load_shader, commands.dispatches[0],
                       stored_levels[0].row_pitch_bytes,
                       stored_levels[0].image_bytes * stored_levels[0].depth,
                       commands.shared_memory_reads[0].first,
                       commands.shared_memory_reads[0].second)) {
    return true;
  }

  if (direct_view) {
    commands.textures.push_back(NS::RetainPtr(direct_view));
  } else {
    MTL::Buffer* const dest_buffer = AcquireUploadBuffer(dest_buffer_size);
    if (!dest_buffer) {
      return false;
    }
    for (LoadDispatch& dispatch : commands.dispatches) {
      dispatch.dest = dest_buffer;
    }
    MTL::Texture* const image = metal_texture.metal_texture();
    commands.textures.push_back(NS::RetainPtr(image));
    for (uint32_t level = level_first; level <= level_last; ++level) {
      const StoredLevel& stored = stored_levels[std::min(level, stored_max)];
      if (!stored.guest) {
        continue;
      }
      size_t source_offset = stored.dest_offset;
      if (level >= level_packed) {
        uint32_t x_blocks, y_blocks, z;
        texture_util::GetPackedMipOffset(width, height, depth, key.format,
                                         level, x_blocks, y_blocks, z);
        source_offset += size_t(stored.image_bytes) * z +
                         size_t(stored.row_pitch_bytes) * y_blocks *
                             (block_height / host_block_height) +
                         size_t(load_shader_info.bytes_per_host_block) *
                             x_blocks * (block_width / host_block_width);
      }
      for (uint32_t slice = 0; slice < array_size; ++slice) {
        LoadCopy& copy = commands.copies.emplace_back();
        copy.source = dest_buffer;
        // Whole blocks into rows of whole blocks.
        copy.source_offset =
            source_offset + size_t(stored.image_bytes) * stored.depth * slice;
        copy.source_bytes_per_row = stored.row_pitch_bytes;
        copy.source_bytes_per_image = stored.image_bytes;
        copy.size = MTL::Size::Make(std::max(width >> level, uint32_t(1)),
                                    std::max(height >> level, uint32_t(1)),
                                    std::max(depth >> level, uint32_t(1)));
        copy.dest_texture = image;
        copy.dest_slice = slice;
        copy.dest_level = level;
      }
    }
  }

  // The 3D-as-2D wrapper holds a copy of the texture's data, so a reload leaves
  // it stale. The next lookup loads it again.
  if (metal_texture.texture_3d_as_2d_) {
    OnGatherInputsChanged();
  }
  if (load_ahead) {
    loads_ahead_.Append(std::move(commands));
    return true;
  }
  // While a draw requests its textures, its loads are recorded and encoded
  // together when the request ends. A load writing the texture directly is
  // encoded at once, after the recorded ones, so loads stay in order.
  if (requesting_textures_ && !direct_view) {
    deferred_loads_.Append(std::move(commands));
    return true;
  }
  FlushDeferredLoads();
  EncodeLoadCommands(commands);
  return true;
}

bool MetalTextureCache::Initialize() {
  SCOPE_profile_cpu_f("gpu");
  XE_SCOPED_AUTORELEASE_POOL("MetalTextureCache::Initialize");

  MTL::Device* device = command_processor_->GetMetalDevice();
  supports_bc_texture_compression_ = device->supportsBCTextureCompression();
  if (!supports_bc_texture_compression_) {
    XELOGW(
        "Metal: BC texture compression not supported by this device; forcing "
        "BCn decompression");
  }
  texture_heap_pool_ = std::make_unique<MetalHeapPool>(device);

  null_texture_2d_ = CreateNullTexture(MTL::TextureType2DArray);
  null_texture_3d_ = CreateNullTexture(MTL::TextureType3D);
  null_texture_cube_ = CreateNullTexture(MTL::TextureTypeCube);
  if (!null_texture_2d_ || !null_texture_3d_ || !null_texture_cube_) {
    XELOGE("Failed to create null textures");
    return false;
  }

  if (!InitializeLoadPipelines()) {
    XELOGE("Metal texture cache: Failed to initialize texture_load pipelines");
    return false;
  }
  return true;
}

bool MetalTextureCache::InitializeLoadPipelines() {
  MTL::Device* const device = command_processor_->GetMetalDevice();
  // The compiler takes a while for each, so all at once.
  dispatch_group_t const group = dispatch_group_create();
  auto load = [&](NS::SharedPtr<MTL::ComputePipelineState>* pipeline,
                  const auto& metallib) {
    const uint8_t* const data = metallib;
    dispatch_group_async(
        group, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
          ScopedAutoreleasePool autorelease_pool;
          *pipeline = NS::TransferPtr(CreateComputePipelineFromEmbeddedLibrary(
              device, data, sizeof(metallib), "texture_load"));
        });
  };
#define XE_LOADER(index, name) \
  load(&load_pipelines_[index], texture_load_##name##_cs_metallib)
  XE_LOADER(kLoadShaderIndex8bpb, 8bpb);
  XE_LOADER(kLoadShaderIndex16bpb, 16bpb);
  XE_LOADER(kLoadShaderIndex32bpb, 32bpb);
  XE_LOADER(kLoadShaderIndex64bpb, 64bpb);
  XE_LOADER(kLoadShaderIndex128bpb, 128bpb);
  XE_LOADER(kLoadShaderIndexR5G5B5A1ToB5G5R5A1, r5g5b5a1_b5g5r5a1);
  XE_LOADER(kLoadShaderIndexR5G6B5ToB5G6R5, r5g6b5_b5g6r5);
  XE_LOADER(kLoadShaderIndexR5G5B6ToB5G6R5WithRBGASwizzle,
            r5g5b6_b5g6r5_swizzle_rbga);
  XE_LOADER(kLoadShaderIndexR10G11B11ToRGBA16, r10g11b11_rgba16);
  XE_LOADER(kLoadShaderIndexR10G11B11ToRGBA16SNorm, r10g11b11_rgba16_snorm);
  XE_LOADER(kLoadShaderIndexR11G11B10ToRGBA16, r11g11b10_rgba16);
  XE_LOADER(kLoadShaderIndexR11G11B10ToRGBA16SNorm, r11g11b10_rgba16_snorm);
  XE_LOADER(kLoadShaderIndexRGBA4ToARGB4, r4g4b4a4_a4r4g4b4);
  XE_LOADER(kLoadShaderIndexDepthUnorm, depth_unorm);
  XE_LOADER(kLoadShaderIndexDepthFloat, depth_float);
  XE_LOADER(kLoadShaderIndexDXT1ToRGBA8, dxt1_rgba8);
  XE_LOADER(kLoadShaderIndexDXT3A, dxt3a);
  XE_LOADER(kLoadShaderIndexDXT3AAs1111ToARGB4, dxt3aas1111_argb4);
  XE_LOADER(kLoadShaderIndexDXT3ToRGBA8, dxt3_rgba8);
  XE_LOADER(kLoadShaderIndexDXT5ToRGBA8, dxt5_rgba8);
  XE_LOADER(kLoadShaderIndexDXT5AToR8, dxt5a_r8);
  XE_LOADER(kLoadShaderIndexDXNToRG8, dxn_rg8);
  XE_LOADER(kLoadShaderIndexCTX1, ctx1);
#undef XE_LOADER
  // These write the guest words, which are the texels of each host format with
  // direct_load.
  load(&load_direct_raw32_pipeline_, texture_load_rgb10_direct_cs_metallib);
  load(&load_direct_raw64_pipeline_, texture_load_f16_direct_cs_metallib);

  auto load_vertex = [&](LoadShaderIndex index, const auto& metallib) {
    if (auto library = NS::TransferPtr(CreateLibraryFromEmbeddedMetallib(
            device, metallib, sizeof(metallib), "texture_load_vertex"))) {
      load_vertex_functions_[index] = NS::TransferPtr(library->newFunction(
          NS::String::string("entry_xe", NS::UTF8StringEncoding)));
    }
  };
  load_vertex(kLoadShaderIndex8bpb, texture_load_8bpb_vs_metallib);
  load_vertex(kLoadShaderIndex16bpb, texture_load_16bpb_vs_metallib);
  load_vertex(kLoadShaderIndex32bpb, texture_load_32bpb_vs_metallib);
  load_vertex(kLoadShaderIndex64bpb, texture_load_64bpb_vs_metallib);

  dispatch_group_wait(group, DISPATCH_TIME_FOREVER);
  dispatch_release(group);
  // Require at least the common loaders.
  return load_pipelines_[kLoadShaderIndex32bpb] &&
         load_pipelines_[kLoadShaderIndex16bpb] &&
         load_pipelines_[kLoadShaderIndex8bpb];
}

void MetalTextureCache::BeginFrame() {
  TextureCache::BeginFrame();
  // It can be changed while the game runs. What was made with the last value
  // is made again.
  if (anisotropic_override_ != cvars::anisotropic_override) {
    anisotropic_override_ = cvars::anisotropic_override;
    OnGatherInputsChanged();
  }
}

uint64_t MetalTextureCache::GetCompletedSubmission() const {
  return command_processor_->GetCompletedSubmission();
}

void MetalTextureCache::CompletedSubmissionUpdated(
    uint64_t completed_submission_index) {
  SCOPE_profile_cpu_f("gpu");
  TextureCache::CompletedSubmissionUpdated(completed_submission_index);
  // In-pass loads can replace images every frame without ever acquiring
  // resolve storage. Release their old images once the last user has finished.
  std::erase_if(retired_images_, [&](const auto& retired) {
    return retired.first <= completed_submission_index;
  });
  std::erase_if(upload_buffers_, [&](const UploadBuffer& buffer) {
    if (upload_buffers_size_ <= kUploadBuffersMaxBytes ||
        buffer.submission > completed_submission_index) {
      return false;
    }
    upload_buffers_size_ -= buffer.size;
    return true;
  });
}

void MetalTextureCache::ClearCache() {
  SCOPE_profile_cpu_f("gpu");

  // Destroy the textures while the derived cache, which they unlink from, is
  // still alive.
  TextureCache::ClearCache();
  assert_true(resolve_refresh_textures_.empty());

  sampler_cache_.clear();
  OnGatherInputsChanged();
}

NS::SharedPtr<MTL::Texture> MetalTextureCache::CreateCacheTexture(
    MTL::TextureType type, uint32_t width, uint32_t height,
    uint32_t depth_or_array_size, MTL::PixelFormat format, uint32_t mip_levels,
    MTL::TextureUsage usage) {
  auto descriptor = NS::TransferPtr(MTL::TextureDescriptor::alloc()->init());
  descriptor->setTextureType(type);
  descriptor->setPixelFormat(format);
  descriptor->setWidth(width);
  descriptor->setHeight(height);
  if (type == MTL::TextureType3D) {
    descriptor->setDepth(depth_or_array_size);
  } else if (type == MTL::TextureType2DArray) {
    descriptor->setArrayLength(depth_or_array_size);
  }
  descriptor->setMipmapLevelCount(mip_levels);
  descriptor->setUsage(usage);
  descriptor->setStorageMode(MTL::StorageModePrivate);
  auto texture =
      NS::TransferPtr(texture_heap_pool_->CreateTexture(descriptor.get()));
  if (!texture) {
    texture = NS::TransferPtr(
        command_processor_->GetMetalDevice()->newTexture(descriptor.get()));
  }
  return texture;
}

NS::SharedPtr<MTL::Texture> MetalTextureCache::CreateNullTexture(
    MTL::TextureType type) {
  auto descriptor = NS::TransferPtr(MTL::TextureDescriptor::alloc()->init());
  descriptor->setTextureType(type);
  descriptor->setPixelFormat(MTL::PixelFormatRGBA8Unorm);
  descriptor->setUsage(MTL::TextureUsageShaderRead);
  descriptor->setStorageMode(MTL::StorageModeShared);
  auto texture = NS::TransferPtr(
      command_processor_->GetMetalDevice()->newTexture(descriptor.get()));
  if (!texture) {
    return texture;
  }
  const uint32_t opaque_black = 0xFF000000;
  const uint32_t slice_count = type == MTL::TextureTypeCube ? 6 : 1;
  for (uint32_t slice = 0; slice < slice_count; ++slice) {
    texture->replaceRegion(
        MTL::Region::Make2D(0, 0, 1, 1), 0, slice, &opaque_black,
        sizeof(opaque_black),
        type == MTL::TextureType3D ? sizeof(opaque_black) : 0);
  }
  return texture;
}

void MetalTextureCache::RequestTextures(uint32_t used_texture_mask) {
  SCOPE_profile_cpu_f("gpu");

  requesting_textures_ = true;
  TextureCache::RequestTextures(used_texture_mask);
  requesting_textures_ = false;
  FlushDeferredLoads();
}

void MetalTextureCache::UpdateTextureBindingsImpl(
    uint32_t fetch_constant_mask) {
  // The textures, validity, dimension, swizzle or sign classes of these
  // bindings, everything GetTextureForBinding reads from them, changed, or the
  // bindings were reset (also before textures are destroyed).
  ++binding_update_count_;
  uint32_t index;
  while (xe::bit_scan_forward(fetch_constant_mask, &index)) {
    fetch_constant_mask = xe::clear_lowest_bit(fetch_constant_mask);
    binding_generations_[index] = binding_update_count_;
  }
}

void MetalTextureCache::Load3DAs2DViews(const SpirvShader& vertex_shader,
                                        const SpirvShader* pixel_shader) {
  if (!::cvars::gpu_3d_to_2d_texture) {
    return;
  }
  requesting_textures_ = true;
  for (const SpirvShader* shader : {&vertex_shader, pixel_shader}) {
    if (!shader) {
      continue;
    }
    for (const SpirvShader::TextureBinding& shader_binding :
         shader->GetTextureBindingsAfterTranslation()) {
      if (shader_binding.dimension != xenos::FetchOpDimension::k1D &&
          shader_binding.dimension != xenos::FetchOpDimension::k2D) {
        continue;
      }
      const TextureBinding* binding =
          GetValidTextureBinding(shader_binding.fetch_constant);
      if (binding && binding->key.dimension == xenos::DataDimension::k3D) {
        GetTextureForBinding(shader_binding.fetch_constant,
                             shader_binding.dimension,
                             shader_binding.is_signed != 0);
      }
    }
  }
  requesting_textures_ = false;
  FlushDeferredLoads();
}

const Bindless<MTL::Texture>& MetalTextureCache::GetTextureForBinding(
    uint32_t fetch_constant, xenos::FetchOpDimension dimension,
    bool is_signed) {
  const Bindless<MTL::Texture>& null_texture =
      dimension == xenos::FetchOpDimension::k3DOrStacked ? null_texture_3d_
      : dimension == xenos::FetchOpDimension::kCube      ? null_texture_cube_
                                                         : null_texture_2d_;

  const TextureBinding* binding = GetValidTextureBinding(fetch_constant);
  if (!binding || !AreDimensionsCompatible(dimension, binding->key.dimension)) {
    return null_texture;
  }

  const bool signed_image =
      is_signed ? texture_util::IsAnySignSigned(binding->swizzled_signs) &&
                      IsSignedVersionSeparateForFormat(binding->key)
                : !texture_util::IsAnySignNotSigned(binding->swizzled_signs);
  Texture* texture = signed_image && binding->texture_signed
                         ? binding->texture_signed
                         : binding->texture;
  if (!texture) {
    return null_texture;
  }

  texture->MarkAsUsed();
  auto* metal_texture = static_cast<MetalTexture*>(texture);
  metal_texture->used_submission_ = command_processor_->GetCurrentSubmission();
  metal_texture->loaded_before_pass_unused_ = false;
  const bool use_3d_as_2d =
      binding->key.dimension == xenos::DataDimension::k3D &&
      (dimension == xenos::FetchOpDimension::k1D ||
       dimension == xenos::FetchOpDimension::k2D);
  const Bindless<MTL::Texture>* result =
      use_3d_as_2d ? metal_texture->GetOrCreate3DAs2DView(binding->host_swizzle,
                                                          dimension, is_signed)
                   : metal_texture->GetOrCreateView(binding->host_swizzle,
                                                    dimension, is_signed);
  return result ? *result : null_texture;
}

MetalTextureCache::MetalTexture* MetalTextureCache::RequestTexture(
    const xenos::xe_gpu_texture_fetch_t& fetch) {
  TextureKey key;
  BindingInfoFromFetchConstant(fetch, key, nullptr);
  if (!key.is_valid || key.base_page == 0 ||
      key.dimension != xenos::DataDimension::k2DOrStacked) {
    return nullptr;
  }
  auto* const texture = static_cast<MetalTexture*>(FindOrCreateTexture(key));
  if (!texture || !LoadTextureData(*texture)) {
    return nullptr;
  }
  texture->MarkAsUsed();
  texture->used_submission_ = command_processor_->GetCurrentSubmission();
  return texture;
}

MTL::Texture* MetalTextureCache::RequestSwapTexture(
    uint32_t& width_out, uint32_t& height_out,
    xenos::TextureFormat& format_out) {
  SCOPE_profile_cpu_f("gpu");
  const xenos::xe_gpu_texture_fetch_t fetch =
      register_file().GetTextureFetch(0);
  MetalTexture* const texture = RequestTexture(fetch);
  if (!texture) {
    return nullptr;
  }
  const TextureKey key = texture->key();
  width_out = key.GetWidth();
  height_out = key.GetHeight();
  format_out = key.format;
  const Bindless<MTL::Texture>* const view = texture->GetOrCreateView(
      GuestToHostSwizzle(fetch.swizzle, GetHostFormatSwizzle(key)),
      xenos::FetchOpDimension::k2D, false);
  return view ? view->get() : nullptr;
}

// The nearest of Metal's to each xenos::ClampMode.
static constexpr MTL::SamplerAddressMode kAddressModes[] = {
    MTL::SamplerAddressModeRepeat,
    MTL::SamplerAddressModeMirrorRepeat,
    MTL::SamplerAddressModeClampToEdge,
    MTL::SamplerAddressModeMirrorClampToEdge,
    MTL::SamplerAddressModeClampToEdge,
    MTL::SamplerAddressModeMirrorClampToEdge,
    MTL::SamplerAddressModeClampToBorderColor,
    MTL::SamplerAddressModeMirrorClampToEdge,
};

MetalTextureCache::SamplerParameters MetalTextureCache::GetSamplerParameters(
    const SpirvShader::SamplerBinding& binding) const {
  SCOPE_profile_cpu_f("gpu");
  const xenos::xe_gpu_texture_fetch_t fetch =
      register_file().GetTextureFetch(binding.fetch_constant);
  SamplerParameters parameters;

  xenos::ClampMode fetch_clamp_x, fetch_clamp_y, fetch_clamp_z;
  texture_util::GetClampModesForDimension(fetch, fetch_clamp_x, fetch_clamp_y,
                                          fetch_clamp_z);
  parameters.address_x = kAddressModes[uint32_t(fetch_clamp_x)];
  parameters.address_y = kAddressModes[uint32_t(fetch_clamp_y)];
  parameters.address_z = kAddressModes[uint32_t(fetch_clamp_z)];

  if (parameters.address_x == MTL::SamplerAddressModeClampToBorderColor ||
      parameters.address_y == MTL::SamplerAddressModeClampToBorderColor ||
      parameters.address_z == MTL::SamplerAddressModeClampToBorderColor) {
    parameters.border_color = fetch.border_color;
    parameters.force_bc_w_to_max = fetch.force_bc_w_to_max;
  }

  uint32_t base_page, mip_min_level, mip_max_level;
  texture_util::GetSubresourcesFromFetchConstant(
      fetch, nullptr, nullptr, nullptr, &base_page, nullptr, &mip_min_level,
      &mip_max_level);

  xenos::TextureFilter mag_filter =
      binding.mag_filter == xenos::TextureFilter::kUseFetchConst
          ? fetch.mag_filter
          : binding.mag_filter;
  xenos::TextureFilter min_filter =
      binding.min_filter == xenos::TextureFilter::kUseFetchConst
          ? fetch.min_filter
          : binding.min_filter;
  xenos::TextureFilter mip_filter =
      binding.mip_filter == xenos::TextureFilter::kUseFetchConst
          ? fetch.mip_filter
          : binding.mip_filter;

  parameters.mip_base_map =
      mip_filter == xenos::TextureFilter::kBaseMap ? 1 : 0;

  // The base map is level 0 whenever a base page is present.
  if (parameters.mip_base_map && base_page != 0) {
    mip_min_level = 0;
  }
  parameters.mip_min_level = mip_min_level;

  xenos::AnisoFilter aniso_filter =
      binding.aniso_filter == xenos::AnisoFilter::kUseFetchConst
          ? fetch.aniso_filter
          : binding.aniso_filter;
  // Apply anisotropic override, but only for mipmapped textures that are
  // already using bilinear/trilinear filtering.
  if (anisotropic_override_ > -1 && anisotropic_override_ < 6 &&
      mip_max_level > mip_min_level &&
      mag_filter == xenos::TextureFilter::kLinear &&
      min_filter == xenos::TextureFilter::kLinear &&
      (mip_filter == xenos::TextureFilter::kPoint ||
       mip_filter == xenos::TextureFilter::kLinear)) {
    aniso_filter = xenos::AnisoFilter(anisotropic_override_);
  }
  aniso_filter = std::min(aniso_filter, xenos::AnisoFilter::kMax_16_1);
  parameters.aniso_filter = aniso_filter;

  // Anisotropic filtering is of linear samples, whatever the filter between
  // mips.
  const bool aniso = aniso_filter != xenos::AnisoFilter::kDisabled;
  parameters.mag_linear = aniso || mag_filter == xenos::TextureFilter::kLinear;
  parameters.min_linear = aniso || min_filter == xenos::TextureFilter::kLinear;
  parameters.mip_linear = mip_filter == xenos::TextureFilter::kLinear;
  return parameters;
}

uint64_t MetalTextureCache::GetSamplerId(SamplerParameters parameters) {
  auto it = sampler_cache_.find(parameters.value);
  if (it != sampler_cache_.end()) {
    return it->second.id();
  }

  auto desc = NS::TransferPtr(MTL::SamplerDescriptor::alloc()->init());

  desc->setMinFilter(parameters.min_linear ? MTL::SamplerMinMagFilterLinear
                                           : MTL::SamplerMinMagFilterNearest);
  desc->setMagFilter(parameters.mag_linear ? MTL::SamplerMinMagFilterLinear
                                           : MTL::SamplerMinMagFilterNearest);
  desc->setMipFilter(parameters.mip_linear ? MTL::SamplerMipFilterLinear
                                           : MTL::SamplerMipFilterNearest);
  desc->setMaxAnisotropy(parameters.aniso_filter !=
                                 xenos::AnisoFilter::kDisabled
                             ? 1u << (uint32_t(parameters.aniso_filter) - 1)
                             : 1);

  desc->setSAddressMode(MTL::SamplerAddressMode(parameters.address_x));
  desc->setTAddressMode(MTL::SamplerAddressMode(parameters.address_y));
  desc->setRAddressMode(MTL::SamplerAddressMode(parameters.address_z));

  // Metal has three fixed border colors only. The two YCbCr blacks (0.5 in the
  // chroma channels on Direct3D 12 and on Vulkan with custom border colors)
  // are not among them: like Vulkan without custom border colors, use black
  // with the right alpha.
  // TODO(xenios-jp): YCbCr border colors need the border applied in the shader.
  desc->setBorderColor(
      parameters.border_color == xenos::BorderColor::k_ABGR_White
          ? MTL::SamplerBorderColorOpaqueWhite
      : parameters.force_bc_w_to_max ? MTL::SamplerBorderColorOpaqueBlack
                                     : MTL::SamplerBorderColorTransparentBlack);

  desc->setLodMinClamp(static_cast<float>(parameters.mip_min_level));
  float max_lod = parameters.mip_base_map
                      ? static_cast<float>(parameters.mip_min_level)
                      : FLT_MAX;
  if (parameters.mip_base_map &&
      parameters.aniso_filter == xenos::AnisoFilter::kDisabled &&
      !parameters.mip_linear) {
    max_lod += 0.25f;
  }
  desc->setLodMaxClamp(max_lod);
  desc->setLodAverage(false);
  desc->setSupportArgumentBuffers(true);

  Bindless<MTL::SamplerState> sampler_state = NS::TransferPtr(
      command_processor_->GetMetalDevice()->newSamplerState(desc.get()));

  if (!sampler_state) {
    XELOGE("Failed to create Metal sampler state");
    return command_processor_->null_sampler_id();
  }

  // A failed creation above is tried again on the next lookup.
  OnGatherInputsChanged();
  return sampler_cache_.emplace(parameters.value, std::move(sampler_state))
      .first->second.id();
}

uint32_t MetalTextureCache::GetMaxHostTextureWidthHeight(
    xenos::DataDimension dimension) const {
  return dimension == xenos::DataDimension::k3D ? 2048 : 16384;
}

uint32_t MetalTextureCache::GetMaxHostTextureDepthOrArraySize(
    xenos::DataDimension dimension) const {
  return 2048;
}

std::unique_ptr<TextureCache::Texture> MetalTextureCache::CreateTexture(
    TextureKey key) {
  SCOPE_profile_cpu_f("gpu");
  const MTL::PixelFormat format = GetPixelFormatForKey(key);
  if (format == MTL::PixelFormatInvalid) {
    return nullptr;
  }
  // 1D and 2D textures are arrays even with a single layer, as the shaders
  // declare them.
  MTL::TextureType type = MTL::TextureType2DArray;
  // PixelFormatView turns lossless compression off on Apple5+ iOS devices.
  MTL::TextureUsage usage = MTL::TextureUsageShaderRead;
  if (GetHostFormats(key).signed_view != MTL::PixelFormatInvalid) {
    usage |= MTL::TextureUsagePixelFormatView;
  }
  NS::SharedPtr<MTL::Texture> texture;
  if (key.dimension == xenos::DataDimension::k3D) {
    type = MTL::TextureType3D;
  } else if (key.dimension == xenos::DataDimension::kCube) {
    // The faces of a Metal cube are square.
    if (key.width_minus_1 != key.height_minus_1) {
      return nullptr;
    }
    type = MTL::TextureTypeCube;
  } else if (IsResolveRefreshKey(key)) {
    // Written through an integer view.
    usage |= MTL::TextureUsageShaderWrite | MTL::TextureUsagePixelFormatView;
    if (MetalTexture* owner = FindResolveAliasImageOwner(key)) {
      texture = NS::TransferPtr(GetRootTexture(owner->metal_texture())
                                    ->newTextureView(format, type,
                                                     NS::Range::Make(0, 1),
                                                     NS::Range::Make(0, 1)));
    }
  }
  if (!texture) {
    texture = CreateCacheTexture(type, key.GetWidth(), key.GetHeight(),
                                 key.GetDepthOrArraySize(), format,
                                 key.mip_max_level + 1, usage);
    if (!texture) {
      return nullptr;
    }
  }
  return std::make_unique<MetalTexture>(*this, key, std::move(texture));
}

// MetalTexture implementation
MetalTextureCache::MetalTexture::MetalTexture(
    MetalTextureCache& texture_cache, const TextureKey& key,
    NS::SharedPtr<MTL::Texture> metal_texture, bool track_usage)
    : Texture(texture_cache, key, track_usage),
      texture_cache_(texture_cache),
      image_{std::move(metal_texture)},
      metal_pixel_format_(image_.texture->pixelFormat()),
      metal_texture_type_(image_.texture->textureType()) {
  SetHostMemoryUsage(image_.texture->allocatedSize());
  if (track_usage && texture_cache_.IsResolveRefreshKey(key)) {
    texture_cache_.resolve_refresh_textures_.push_back(this);
  }
}

void MetalTextureCache::MetalTexture::ResolveRefreshCoverWatchCallback(
    const global_unique_lock_type& global_lock, void* context, void* data,
    uint64_t argument, bool invalidated_by_gpu) {
  auto& texture = *static_cast<MetalTexture*>(context);
  // The range is unlinked once this returns.
  texture.resolve_refresh_cover_.watch = nullptr;
  texture.resolve_refresh_cover_.fired_sequence =
      texture.texture_cache_.shared_memory().fire_sequence(global_lock);
}

void MetalTextureCache::MetalTexture::DropResolveRefreshCover(
    const global_unique_lock_type& global_lock) {
  if (resolve_refresh_cover_.watch) {
    texture_cache_.shared_memory().UnwatchMemoryRange(
        resolve_refresh_cover_.watch);
  }
  resolve_refresh_cover_ = {};
}

MetalTextureCache::MetalTexture::~MetalTexture() {
  std::erase_if(texture_cache_.pass_splitting_textures_,
                [this](const auto& entry) { return entry.second == this; });
  DropResolveRefreshCover(xe::global_critical_region::Acquire());
  std::erase(texture_cache_.resolve_refresh_textures_, this);
}

MTL::Texture* MetalTextureCache::MetalTexture::GetOrCreateResolveWriteView() {
  if (image_.write_view) {
    return image_.write_view.get();
  }
  MTL::PixelFormat view_format;
  switch (texture_cache_.GetLoadShaderIndexForKey(key())) {
    case kLoadShaderIndex8bpb:
      view_format = MTL::PixelFormatR8Uint;
      break;
    case kLoadShaderIndex16bpb:
      view_format = MTL::PixelFormatR16Uint;
      break;
    case kLoadShaderIndex32bpb:
    // R32Float, written as the bits of the converted depth.
    case kLoadShaderIndexDepthUnorm:
    case kLoadShaderIndexDepthFloat:
      view_format = MTL::PixelFormatR32Uint;
      break;
    case kLoadShaderIndex64bpb:
      view_format = MTL::PixelFormatRG32Uint;
      break;
    default:
      return nullptr;
  }
  image_.write_view =
      NS::TransferPtr(image_.texture->newTextureView(view_format));
  return image_.write_view.get();
}

const Bindless<MTL::Texture>* MetalTextureCache::MetalTexture::GetOrCreateView(
    uint32_t host_swizzle, xenos::FetchOpDimension dimension, bool is_signed) {
  const MTL::PixelFormat signed_format = GetHostFormats(key()).signed_view;
  const MTL::PixelFormat view_format =
      is_signed && signed_format != MTL::PixelFormatInvalid
          ? signed_format
          : metal_pixel_format_;
  // The translated shaders declare cubes as such, not as arrays.
  const MTL::TextureType view_type =
      dimension == xenos::FetchOpDimension::kCube ? MTL::TextureTypeCube
      : dimension == xenos::FetchOpDimension::k3DOrStacked
          ? MTL::TextureType3D
          : MTL::TextureType2DArray;
  if (host_swizzle == xenos::XE_GPU_TEXTURE_SWIZZLE_RGBA &&
      view_format == metal_pixel_format_ && view_type == metal_texture_type_) {
    return &image_.texture;
  }

  const uint64_t view_key = uint64_t(host_swizzle) |
                            (uint64_t(view_type) << 32) |
                            (uint64_t(view_format) << 48);
  auto found = image_.views.find(view_key);
  if (found != image_.views.end()) {
    return &found->second;
  }

  Bindless<MTL::Texture> view = NS::TransferPtr(image_.texture->newTextureView(
      view_format, view_type,
      NS::Range::Make(0, image_.texture->mipmapLevelCount()),
      NS::Range::Make(0, view_type == MTL::TextureTypeCube
                             ? 6
                             : image_.texture->arrayLength()),
      ToMetalTextureSwizzle(host_swizzle)));
  if (!view) {
    // Returning a mismatched base type can trigger Metal validation asserts.
    return metal_texture_type_ == view_type ? &image_.texture : nullptr;
  }

  // A failed creation above is tried again on the next lookup.
  texture_cache_.OnGatherInputsChanged();
  return &image_.views.emplace(view_key, std::move(view)).first->second;
}

const Bindless<MTL::Texture>*
MetalTextureCache::MetalTexture::GetOrCreate3DAs2DView(
    uint32_t host_swizzle, xenos::FetchOpDimension dimension, bool is_signed) {
  if (!::cvars::gpu_3d_to_2d_texture) {
    return nullptr;
  }

  if (!texture_3d_as_2d_) {
    TextureKey key_2d = key();
    key_2d.depth_or_array_size_minus_1 = 0;
    key_2d.mip_max_level = 0;

    auto texture_2d = texture_cache_.CreateCacheTexture(
        MTL::TextureType2DArray, key_2d.GetWidth(), key_2d.GetHeight(), 1,
        metal_pixel_format_, 1, image_.texture->usage());
    if (!texture_2d) {
      XELOGE("MetalTexture: Failed to create 3D-as-2D wrapper texture");
      return nullptr;
    }

    texture_3d_as_2d_ = std::make_unique<MetalTexture>(
        texture_cache_, key_2d, std::move(texture_2d), false);
    texture_3d_as_2d_->SetForceLoad3DTiling(true);
    texture_3d_as_2d_loaded_ = false;
    texture_cache_.OnGatherInputsChanged();
  }

  // The wrapper watches the same guest memory as this texture and is loaded
  // again in place when it changes, by the request of a draw, not while its
  // textures are bound: that would end its render pass. It lives as long as
  // this texture, because draws already submitted may still read it.
  if (texture_cache_.requesting_textures_) {
    bool loaded;
    if (!texture_cache_.LoadTextureData(*texture_3d_as_2d_, &loaded)) {
      if (loaded) {
        // The guest wrote to it during the load. Usable for this draw, like any
        // other texture then. Reloading this texture, not skipped as unchanged,
        // makes the next draw load the wrapper again.
        loaded_guest_data[0].hash_valid = false;
      } else {
        XELOGE("MetalTexture: Failed to load 3D-as-2D texture data");
      }
    }
    texture_3d_as_2d_loaded_ |= loaded;
  }
  // The last loaded data is kept after a failure rather than sampling nothing.
  return texture_3d_as_2d_loaded_ ? texture_3d_as_2d_->GetOrCreateView(
                                        host_swizzle, dimension, is_signed)
                                  : nullptr;
}

}  // namespace metal
}  // namespace gpu
}  // namespace xe
