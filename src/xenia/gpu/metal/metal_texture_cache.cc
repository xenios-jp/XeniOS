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
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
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
#include "xenia/gpu/shaders/bytecode/metal/texture_load_128bpb_scaled_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_16bpb_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_16bpb_scaled_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_16bpb_vs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_32bpb_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_32bpb_scaled_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_32bpb_vs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_64bpb_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_64bpb_scaled_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_64bpb_vs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_8bpb_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_8bpb_scaled_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_8bpb_vs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_bgrg8_rgb8_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_bgrg8_rgbg8_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_ctx1_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_depth_float_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_depth_float_scaled_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_depth_unorm_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_depth_unorm_scaled_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_dxn_rg8_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_dxt1_rgba8_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_dxt3_rgba8_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_dxt3a_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_dxt3aas1111_argb4_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_dxt5_rgba8_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_dxt5a_r8_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_f16_direct_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_gbgr8_grgb8_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_gbgr8_rgb8_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_r10g11b11_rgba16_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_r10g11b11_rgba16_scaled_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_r10g11b11_rgba16_snorm_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_r10g11b11_rgba16_snorm_scaled_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_r11g11b10_rgba16_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_r11g11b10_rgba16_scaled_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_r11g11b10_rgba16_snorm_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_r11g11b10_rgba16_snorm_scaled_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_r16_snorm_float_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_r16_snorm_float_scaled_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_r16_unorm_float_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_r16_unorm_float_scaled_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_r4g4b4a4_a4r4g4b4_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_r4g4b4a4_a4r4g4b4_scaled_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_r5g5b5a1_b5g5r5a1_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_r5g5b5a1_b5g5r5a1_scaled_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_r5g5b6_b5g6r5_swizzle_rbga_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_r5g5b6_b5g6r5_swizzle_rbga_scaled_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_r5g6b5_b5g6r5_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_r5g6b5_b5g6r5_scaled_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_rg16_snorm_float_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_rg16_snorm_float_scaled_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_rg16_unorm_float_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_rg16_unorm_float_scaled_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_rgb10_direct_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_rgba16_snorm_float_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_rgba16_snorm_float_scaled_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_rgba16_unorm_float_cs.h"
#include "xenia/gpu/shaders/bytecode/metal/texture_load_rgba16_unorm_float_scaled_cs.h"
#include "xenia/gpu/texture_info.h"
#include "xenia/gpu/texture_util.h"
#include "xenia/gpu/xenos.h"

DEFINE_bool(metal_force_bc_decompress, false,
            "Force BC1/2/3/4/5 decompression to RGBA8/R8/RG8 (debug).",
            "Metal");
DEFINE_bool(metal_texture_cache_use_private, true,
            "Use MTLStorageModePrivate for Metal texture cache textures when "
            "GPU upload paths support it.",
            "Metal");
DEFINE_bool(metal_texture_upload_via_blit, true,
            "Upload textures via staging buffers and GPU blit copies instead "
            "of CPU replaceRegion.",
            "Metal");

DEFINE_bool(metal_use_heaps, true,
            "Use MTLHeap-backed allocations for guest textures in Metal to "
            "reduce allocation overhead and fragmentation.",
            "Metal");
DEFINE_int32(metal_heap_min_bytes, 33554432,
             "Minimum heap size (bytes) for Metal heap allocations.", "Metal");
namespace xe {
namespace gpu {
namespace metal {
namespace {

// Formats whose cache textures' views never reinterpret the component layout,
// from a conservative list, so private 2D cache images of them don't need
// MTLTextureUsagePixelFormatView. Writable resolve refresh textures keep it
// for their integer view regardless (CreateTexture2D).
bool CanOmitCachePixelFormatView(xenos::TextureFormat format) {
  switch (format) {
    case xenos::TextureFormat::k_1_5_5_5:
    case xenos::TextureFormat::k_5_6_5:
    case xenos::TextureFormat::k_6_5_5:
    case xenos::TextureFormat::k_4_4_4_4:
    case xenos::TextureFormat::k_2_10_10_10:
    case xenos::TextureFormat::k_10_11_11:
    case xenos::TextureFormat::k_11_11_10:
    case xenos::TextureFormat::k_16_EXPAND:
    case xenos::TextureFormat::k_16_FLOAT:
    case xenos::TextureFormat::k_16_16_EXPAND:
    case xenos::TextureFormat::k_16_16_FLOAT:
    case xenos::TextureFormat::k_16_16_16_16_EXPAND:
    case xenos::TextureFormat::k_16_16_16_16_FLOAT:
    case xenos::TextureFormat::k_DXT3A:
    case xenos::TextureFormat::k_DXT5A:
    case xenos::TextureFormat::k_DXT3A_AS_1_1_1_1:
    case xenos::TextureFormat::k_CTX1:
    case xenos::TextureFormat::k_24_8:
    case xenos::TextureFormat::k_24_8_FLOAT:
    case xenos::TextureFormat::k_32_FLOAT:
    case xenos::TextureFormat::k_32_32_FLOAT:
    case xenos::TextureFormat::k_32_32_32_32_FLOAT:
      return true;
    default:
      return false;
  }
}

// Formats whose tiled 2D base level may be loaded straight into the texture
// through its resolve refresh write view by a raw-word loader, rather than
// through a scratch buffer and a blit. The texture already has that view, and
// the loader's output words are the texel bits of the host format.
const struct DirectRawLoadFormat {
  xenos::TextureFormat format;
  MTL::PixelFormat host_format;
  xenos::Endian endianness;
  // 64bpb rather than 32bpb.
  bool is_64bpb;
} kDirectRawLoadFormats[] = {
    {xenos::TextureFormat::k_2_10_10_10, MTL::PixelFormatRGB10A2Unorm,
     xenos::Endian::k8in32, false},
    {xenos::TextureFormat::k_8_8_8_8, MTL::PixelFormatRGBA8Unorm,
     xenos::Endian::k8in32, false},
    {xenos::TextureFormat::k_32_FLOAT, MTL::PixelFormatR32Float,
     xenos::Endian::k8in32, false},
    {xenos::TextureFormat::k_16_16_16_16_FLOAT, MTL::PixelFormatRGBA16Float,
     xenos::Endian::k8in16, true},
};

#if XE_PLATFORM_IOS && !XE_PLATFORM_MACCATALYST
constexpr uint64_t kUploadBufferPoolMaxBytes = 128ull * 1024ull * 1024ull;
constexpr uint64_t kScaledResolveRetiredMaxBytes = 64ull * 1024ull * 1024ull;
#else
constexpr uint64_t kUploadBufferPoolMaxBytes = 512ull * 1024ull * 1024ull;
constexpr uint64_t kScaledResolveRetiredMaxBytes = 256ull * 1024ull * 1024ull;
#endif

struct MetalLoadConstants {
  uint32_t is_tiled_3d_endian_scale;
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

uint32_t GetMaxMipmapLevelCount(const MTL::TextureDescriptor* descriptor) {
  uint32_t width = static_cast<uint32_t>(descriptor->width());
  uint32_t height = static_cast<uint32_t>(descriptor->height());
  uint32_t depth = static_cast<uint32_t>(descriptor->depth());
  if (!width || !height || !depth) {
    return 0;
  }

  MTL::TextureType texture_type = descriptor->textureType();
  if (descriptor->sampleCount() > 1 ||
      texture_type == MTL::TextureTypeTextureBuffer) {
    return 1;
  }

  uint32_t max_extent = width;
  switch (texture_type) {
    case MTL::TextureType1D:
    case MTL::TextureType1DArray:
      break;
    case MTL::TextureType3D:
      max_extent = std::max(max_extent, depth);
      [[fallthrough]];
    default:
      max_extent = std::max(max_extent, height);
      break;
  }
  return xe::log2_floor(max_extent) + 1;
}

bool ValidateTextureDescriptorBeforeCreation(
    const MTL::TextureDescriptor* descriptor) {
  uint32_t requested_mip_levels =
      static_cast<uint32_t>(descriptor->mipmapLevelCount());
  uint32_t max_mip_levels = GetMaxMipmapLevelCount(descriptor);
  if (!requested_mip_levels || !max_mip_levels ||
      requested_mip_levels > max_mip_levels) {
    XELOGE(
        "Metal texture cache: refusing invalid texture descriptor "
        "{}x{}x{} type={} format={} mips={} max_mips={} samples={}",
        static_cast<uint32_t>(descriptor->width()),
        static_cast<uint32_t>(descriptor->height()),
        static_cast<uint32_t>(descriptor->depth()),
        static_cast<uint32_t>(descriptor->textureType()),
        static_cast<uint32_t>(descriptor->pixelFormat()), requested_mip_levels,
        max_mip_levels, static_cast<uint32_t>(descriptor->sampleCount()));
    return false;
  }
  return true;
}

bool SupportsPixelFormat(MTL::Device* device, MTL::PixelFormat format) {
  if (!device || format == MTL::PixelFormatInvalid) {
    return false;
  }
  MTL::TextureDescriptor* descriptor = MTL::TextureDescriptor::alloc()->init();
  descriptor->setTextureType(MTL::TextureType2D);
  descriptor->setPixelFormat(format);
  descriptor->setWidth(1);
  descriptor->setHeight(1);
  descriptor->setDepth(1);
  descriptor->setArrayLength(1);
  descriptor->setMipmapLevelCount(1);
  descriptor->setSampleCount(1);
  descriptor->setUsage(MTL::TextureUsageShaderRead |
                       MTL::TextureUsagePixelFormatView);
  descriptor->setStorageMode(MTL::StorageModeShared);
  MTL::Texture* texture = device->newTexture(descriptor);
  descriptor->release();
  if (texture) {
    texture->release();
  }
  return texture != nullptr;
}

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

// The texture whose image a view (or a view of a view) shares.
MTL::Texture* GetRootTexture(MTL::Texture* texture) {
  while (MTL::Texture* parent = texture->parentTexture()) {
    texture = parent;
  }
  return texture;
}

}  // namespace

class MetalTextureCache::UploadBufferPool
    : public std::enable_shared_from_this<UploadBufferPool> {
 public:
  explicit UploadBufferPool(MTL::Device* device, uint64_t max_pooled_bytes)
      : device_(device), max_pooled_bytes_(max_pooled_bytes) {}

  MTL::Buffer* Acquire(size_t size) {
    if (!device_) {
      return nullptr;
    }
    size = xe::round_up(size, size_t(256));
    bool can_pool = false;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      ++usage_tick_;
      size_t best_index = entries_.size();
      size_t best_size = std::numeric_limits<size_t>::max();
      for (size_t i = 0; i < entries_.size(); ++i) {
        Entry& entry = entries_[i];
        if (entry.in_use || entry.size < size) {
          continue;
        }
        if (entry.size < best_size) {
          best_index = i;
          best_size = entry.size;
        }
      }
      if (best_index < entries_.size()) {
        entries_[best_index].in_use = true;
        entries_[best_index].last_used_tick = usage_tick_;
        return entries_[best_index].buffer;
      }
      can_pool = pooled_bytes_ + size <= max_pooled_bytes_;
    }
    MTL::Buffer* buffer =
        device_->newBuffer(size, MTL::ResourceStorageModeShared);
    if (!buffer) {
      return nullptr;
    }
    {
      std::lock_guard<std::mutex> lock(mutex_);
      ++usage_tick_;
      if (can_pool && pooled_bytes_ + size <= max_pooled_bytes_) {
        pooled_bytes_ += size;
        entries_.push_back({buffer, size, true, true, usage_tick_});
        return buffer;
      }
      ++transient_allocations_;
    }
    return buffer;
  }

  void ReleaseImmediate(MTL::Buffer* buffer) {
    if (!buffer) {
      return;
    }
    bool release_transient = true;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      ++usage_tick_;
      for (Entry& entry : entries_) {
        if (entry.buffer == buffer) {
          entry.in_use = false;
          entry.last_used_tick = usage_tick_;
          release_transient = false;
          break;
        }
      }
    }
    if (release_transient) {
      buffer->release();
    }
  }

  void ReleaseAfter(MTL::CommandBuffer* cmd, MTL::Buffer* buffer) {
    if (!buffer) {
      return;
    }
    if (!cmd) {
      ReleaseImmediate(buffer);
      return;
    }
    bool add_handler = false;
    {
      std::lock_guard<std::mutex> lock(PendingReleasesMutex());
      auto& pending = PendingReleasesMap()[cmd];
      add_handler = pending.empty();
      pending.push_back({shared_from_this(), buffer});
    }
    if (add_handler) {
      cmd->addCompletedHandler(^(MTL::CommandBuffer* completed_cmd) {
        UploadBufferPool::HandleCommandBufferCompleted(completed_cmd);
      });
    }
  }

  void Shutdown() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (Entry& entry : entries_) {
      if (!entry.buffer) {
        continue;
      }
      if (entry.in_use) {
        // Still owned by a pending completion handler. Once entries_ is
        // cleared, its ReleaseImmediate finds no match and releases it as a
        // transient buffer - releasing here too would be a double release.
        entry.buffer = nullptr;
        continue;
      }
      entry.buffer->release();
      entry.buffer = nullptr;
    }
    pooled_bytes_ = 0;
    entries_.clear();
  }

  size_t GetEntryCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_.size();
  }

  uint64_t GetTotalBytes() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return pooled_bytes_;
  }

 private:
  struct Entry {
    MTL::Buffer* buffer = nullptr;
    size_t size = 0;
    bool pooled = false;
    bool in_use = false;
    uint64_t last_used_tick = 0;
  };

  struct PendingRelease {
    std::shared_ptr<UploadBufferPool> pool;
    MTL::Buffer* buffer = nullptr;
  };

  using PendingReleasesByCommandBuffer =
      std::unordered_map<MTL::CommandBuffer*, std::vector<PendingRelease>>;

  static std::mutex& PendingReleasesMutex() {
    // Heap-allocated and intentionally leaked to avoid static destruction order
    // issues on macOS/POSIX where threads may outlive static destructors.
    static std::mutex* pending_releases_mutex = new std::mutex();
    return *pending_releases_mutex;
  }

  static PendingReleasesByCommandBuffer& PendingReleasesMap() {
    // Heap-allocated and intentionally leaked for the same reason as the mutex.
    static PendingReleasesByCommandBuffer* pending_releases =
        new PendingReleasesByCommandBuffer();
    return *pending_releases;
  }

  static void HandleCommandBufferCompleted(MTL::CommandBuffer* cmd);

  mutable std::mutex mutex_;
  std::vector<Entry> entries_;
  MTL::Device* device_ = nullptr;
  uint64_t max_pooled_bytes_ = 0;
  uint64_t pooled_bytes_ = 0;
  uint64_t usage_tick_ = 0;
  uint64_t transient_allocations_ = 0;
};

void MetalTextureCache::UploadBufferPool::HandleCommandBufferCompleted(
    MTL::CommandBuffer* cmd) {
  std::vector<PendingRelease> releases;
  {
    std::lock_guard<std::mutex> lock(PendingReleasesMutex());
    auto& pending_releases = PendingReleasesMap();
    auto it = pending_releases.find(cmd);
    if (it == pending_releases.end()) {
      return;
    }
    releases = std::move(it->second);
    pending_releases.erase(it);
  }
  for (auto& release : releases) {
    release.pool->ReleaseImmediate(release.buffer);
  }
}

MetalTextureCache::MetalTextureCache(MetalCommandProcessor* command_processor,
                                     const RegisterFile& register_file,
                                     MetalSharedMemory& shared_memory,
                                     uint32_t draw_resolution_scale_x,
                                     uint32_t draw_resolution_scale_y)
    : TextureCache(register_file, shared_memory, draw_resolution_scale_x,
                   draw_resolution_scale_y, /*tracks_load_completion=*/true),
      command_processor_(command_processor) {}

MetalTextureCache::~MetalTextureCache() { Shutdown(); }

MTL::StorageMode MetalTextureCache::GetCacheTextureStorageMode() const {
  if (!::cvars::metal_texture_upload_via_blit ||
      !::cvars::metal_texture_cache_use_private) {
    return MTL::StorageModeShared;
  }
  return MTL::StorageModePrivate;
}

bool MetalTextureCache::ShouldUploadViaBlit() const {
  return ::cvars::metal_texture_upload_via_blit;
}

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
      key.mip_max_level || key.signed_separate || key.scaled_resolve ||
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

void MetalTextureCache::RefreshFireGlobalWatchCallbackThunk(
    const global_unique_lock_type& global_lock, void* context,
    uint32_t address_first, uint32_t address_last, bool invalidated_by_gpu) {
  auto& cache = *static_cast<MetalTextureCache*>(context);
  cache.refresh_fire_log_.Add(cache.shared_memory().fire_sequence(global_lock),
                              address_first, address_last, invalidated_by_gpu);
}

bool MetalTextureCache::RefreshFiresWithin(
    const global_unique_lock_type& global_lock, uint64_t first_sequence,
    uint32_t range_first, uint32_t range_last, uint32_t cpu_first,
    uint32_t cpu_last, uint32_t gpu_first, uint32_t gpu_last) const {
  return refresh_fire_log_.FiresWithin(
      first_sequence, shared_memory().fire_sequence(global_lock), range_first,
      range_last, cpu_first, cpu_last, gpu_first, gpu_last);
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
  if (IsDrawResolutionScaled() || !length || address < base_address ||
      (address != base_address && !dest_offset_x && !dest_offset_y) || !width ||
      !height || !pitch) {
    return;
  }

  // The inventory only holds keys that passed IsResolveRefreshKey.
  const uint32_t bytes_per_block =
      depth ? 4 : FormatInfo::Get(format)->bytes_per_block();
  // At 8 and 16bpp the tiled layout interleaves the bytes of neighboring 32x32
  // tiles, so a base inside the texture isn't the start of a tile's rectangle,
  // and a range of its memory may not be a band of whole rows.
  const bool whole_tiles = bytes_per_block >= 4;
  // Do not issue concurrent writes through two views of the same storage.
  auto shares_storage = [&](MTL::Texture* write_view) {
    auto* root = GetRootTexture(write_view);
    for (const auto& destination : target_out.textures()) {
      if (root == GetRootTexture(destination.write_texture.get())) {
        return true;
      }
    }
    return false;
  };
  using Transform = ResolveTextureRefreshTarget::Transform;
  // Raw interpretations of a depth resolve, appended after the depth ones.
  std::array<ResolveTextureRefreshTarget::Alias,
             ResolveTextureRefreshTarget::kMaxAliases>
      raw_candidates{};
  uint32_t raw_candidate_count = 0;
  for (MetalTexture* texture = resolve_refresh_first_; texture;
       texture = texture->resolve_refresh_next_) {
    const TextureKey& key = texture->key();
    Transform transform = Transform::kNone;
    const auto loader = GetLoadShaderIndexForKey(key);
    if (loader == kLoadShaderIndexDepthUnorm) {
      transform = Transform::kDepthUnorm24;
    } else if (loader == kLoadShaderIndexDepthFloat) {
      transform = Transform::kDepthFloat24;
    }
    // The resolve stores the packed depth and stencil dwords, which a 32bpb
    // loader copies unchanged.
    const bool raw = depth && transform == Transform::kNone &&
                     loader == kLoadShaderIndex32bpb;
    const uint32_t texture_base = key.base_page << 12;
    const uint32_t aligned_width = xe::align(key.GetWidth(), uint32_t(8));
    if (!key.is_valid || ((transform != Transform::kNone) != depth && !raw) ||
        FormatInfo::Get(key.format)->bytes_per_block() != bytes_per_block ||
        texture_base > base_address || key.endianness != endianness ||
        (key.pitch << 5) != pitch || width > aligned_width ||
        key.GetWidth() > UINT16_MAX) {
      continue;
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
        continue;
      }
      const uint64_t offset_x =
          delta / tile_bytes % (pitch >> 5) * 32 + dest_offset_x;
      const uint64_t offset_y = delta / (row_bytes * 32) * 32 + dest_offset_y;
      if (offset_y > UINT16_MAX || offset_x + width > aligned_width ||
          offset_y + height > key.GetHeight() ||
          address - texture_base + uint64_t(length) > texture_length) {
        continue;
      }
      current.partial = true;
      current.offset_x = uint32_t(offset_x);
      current.offset_y = uint32_t(offset_y);
      auto global_lock = xe::global_critical_region::Acquire();
      if (texture->base_outdated(global_lock)) {
        const uint64_t outdated_sequence =
            texture->base_outdated_fire_sequence(global_lock);
        if (whole_tiles && !offset_x && width == aligned_width &&
            !(height & 31) &&
            uint64_t(length) == uint64_t(height) * row_bytes &&
            outdated_sequence != UINT64_MAX &&
            RefreshFiresWithin(global_lock, outdated_sequence, texture_base,
                               texture_base + texture->GetGuestBaseSize() - 1,
                               address, address + length - 1, address,
                               address + length - 1)) {
          current.outdated_within_band = true;
          current.fire_sequence = shared_memory().fire_sequence(global_lock);
        } else {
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
            continue;
          }
          current.accumulate = true;
        }
      } else {
        current.invalidation_count =
            texture->base_invalidation_count(global_lock);
      }
    }
    auto* write_view = texture->GetOrCreateResolveWriteView();
    if (!write_view || write_view->width() != key.GetWidth() ||
        write_view->height() != key.GetHeight() ||
        write_view->arrayLength() != 1 || write_view->sampleCount() != 1) {
      continue;
    }
    current.cache_texture = texture;
    if (raw) {
      if (write_view->pixelFormat() == MTL::PixelFormatR32Uint &&
          raw_candidate_count < raw_candidates.size()) {
        current.write_texture = NS::RetainPtr(write_view);
        raw_candidates[raw_candidate_count++] = std::move(current);
      }
      continue;
    }
    if (!target_out) {
      current.write_texture = NS::RetainPtr(write_view);
      target_out.destinations[target_out.count++] = std::move(current);
      target_out.length = length;
      target_out.address = address;
      target_out.width = width;
      target_out.height = height;
      target_out.transform = transform;
      continue;
    }
    // The shader broadcasts one texel at one coordinate to all destinations.
    // Other shapes or conversions retain their normal reload path.
    if (transform != target_out.transform ||
        current.offset_x != primary.offset_x ||
        current.offset_y != primary.offset_y ||
        write_view->width() != primary.write_texture->width() ||
        write_view->height() != primary.write_texture->height() ||
        write_view->pixelFormat() != primary.write_texture->pixelFormat()) {
      continue;
    }
    if (shares_storage(write_view)) {
      // An image shared with a destination is written with it.
      if (target_out.shared_count < target_out.shared.size()) {
        current.write_texture = NS::RetainPtr(write_view);
        target_out.shared[target_out.shared_count++] = std::move(current);
      }
      continue;
    }
    if (target_out.count == target_out.destinations.size()) {
      break;
    }
    current.write_texture = NS::RetainPtr(write_view);
    target_out.destinations[target_out.count++] = std::move(current);
  }
  if (target_out && target_out.transform != Transform::kNone) {
    for (uint32_t i = 0; i < raw_candidate_count &&
                         target_out.count < target_out.destinations.size();
         ++i) {
      auto& candidate = raw_candidates[i];
      auto* write_view = candidate.write_texture.get();
      if (candidate.offset_x != primary.offset_x ||
          candidate.offset_y != primary.offset_y ||
          write_view->width() != primary.write_texture->width() ||
          write_view->height() != primary.write_texture->height()) {
        continue;
      }
      if (shares_storage(write_view)) {
        // Another raw interpretation's image, written through it.
        bool raw_shared = false;
        auto* root = GetRootTexture(write_view);
        for (uint32_t j = target_out.count - target_out.raw_count;
             j < target_out.count; ++j) {
          raw_shared |=
              root ==
              GetRootTexture(target_out.destinations[j].write_texture.get());
        }
        if (raw_shared && target_out.shared_count < target_out.shared.size()) {
          target_out.shared[target_out.shared_count++] = std::move(candidate);
        }
        continue;
      }
      target_out.destinations[target_out.count++] = std::move(candidate);
      ++target_out.raw_count;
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
  if (!target) {
    return;
  }
  for (uint32_t refreshed_index = 0;
       refreshed_index < target.count + target.shared_count;
       ++refreshed_index) {
    const auto& refreshed = refreshed_index < target.count
                                ? target.destinations[refreshed_index]
                                : target.shared[refreshed_index - target.count];
    auto* texture = static_cast<MetalTexture*>(refreshed.cache_texture);
    bool found = false;
    for (MetalTexture* current = resolve_refresh_first_; current;
         current = current->resolve_refresh_next_) {
      if (current == texture) {
        found = true;
        break;
      }
    }
    if (!found || texture->GetOrCreateResolveWriteView() !=
                      refreshed.write_texture.get()) {
      continue;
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
        continue;
      }
      if (joined && !x0 && !y0 && x1 >= texture->key().GetWidth() &&
          y1 >= texture->key().GetHeight()) {
        texture->MakeUpToDateAndWatch(global_lock);
        continue;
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
      continue;
    }
    if (refreshed.outdated_within_band) {
      // Recheck every intervening firing. The resolve marks complete watch
      // pages GPU-written; CPU writes must still stay within the actual
      // band.
      const uint32_t band_first = target.address;
      const uint32_t band_last = band_first + target.length - 1;
      const uint32_t page_mask =
          (UINT32_C(1) << shared_memory().watch_page_size_log2()) - 1;
      const uint32_t texture_base = texture->key().base_page << 12;
      if (!texture->base_outdated(global_lock) ||
          !RefreshFiresWithin(
              global_lock, refreshed.fire_sequence + 1, texture_base,
              texture_base + texture->GetGuestBaseSize() - 1, band_first,
              band_last, band_first & ~page_mask, band_last | page_mask)) {
        continue;
      }
      texture->MakeUpToDateAndWatch(global_lock);
      continue;
    }
    if (refreshed.partial &&
        (texture->base_invalidation_count(global_lock) !=
             refreshed.invalidation_count + 1 ||
         !texture->base_last_invalidated_by_gpu(global_lock))) {
      continue;
    }
    if (texture->base_outdated(global_lock)) {
      texture->MakeUpToDateAndWatch(global_lock);
    }
  }
}

MetalTextureCache::ResolveRefreshStorage::~ResolveRefreshStorage() {
  for (auto& view : views) {
    if (view.second) {
      view.second->release();
    }
  }
  if (write_view) {
    write_view->release();
  }
  if (texture) {
    texture->release();
  }
}

std::unique_ptr<MetalTextureCache::ResolveRefreshStorage>
MetalTextureCache::AcquireResolveRefreshStorage(MTL::Texture* write_view) {
  MTL::Texture* like = write_view ? write_view->parentTexture() : nullptr;
  if (!like) {
    return nullptr;
  }
  for (auto it = resolve_refresh_storage_pool_.begin();
       it != resolve_refresh_storage_pool_.end(); ++it) {
    const MTL::Texture* texture = (*it)->texture;
    const MTL::TextureSwizzleChannels swizzle = texture->swizzle();
    const MTL::TextureSwizzleChannels like_swizzle = like->swizzle();
    if (texture->pixelFormat() == like->pixelFormat() &&
        texture->textureType() == like->textureType() &&
        texture->width() == like->width() &&
        texture->height() == like->height() &&
        texture->arrayLength() == like->arrayLength() &&
        texture->mipmapLevelCount() == like->mipmapLevelCount() &&
        texture->usage() == like->usage() &&
        texture->storageMode() == like->storageMode() &&
        swizzle.red == like_swizzle.red &&
        swizzle.green == like_swizzle.green &&
        swizzle.blue == like_swizzle.blue &&
        swizzle.alpha == like_swizzle.alpha &&
        (*it)->write_view->pixelFormat() == write_view->pixelFormat()) {
      std::unique_ptr<ResolveRefreshStorage> storage = std::move(*it);
      resolve_refresh_storage_pool_.erase(it);
      return storage;
    }
  }
  // As the texture was created.
  if (like->textureType() != MTL::TextureType2DArray ||
      !(like->usage() & MTL::TextureUsageShaderWrite) ||
      like->storageMode() != GetCacheTextureStorageMode()) {
    return nullptr;
  }
  MTL::Texture* texture =
      CreateTexture2D(uint32_t(like->width()), uint32_t(like->height()),
                      uint32_t(like->arrayLength()), like->pixelFormat(),
                      like->swizzle(), uint32_t(like->mipmapLevelCount()), true,
                      (like->usage() & MTL::TextureUsagePixelFormatView) != 0);
  if (!texture) {
    return nullptr;
  }
  if (texture->usage() != like->usage()) {
    texture->release();
    return nullptr;
  }
  auto storage = std::make_unique<ResolveRefreshStorage>();
  storage->texture = texture;
  storage->write_view = texture->newTextureView(write_view->pixelFormat());
  if (!storage->write_view) {
    return nullptr;
  }
  return storage;
}

MetalTextureCache::MetalTexture* MetalTextureCache::FindResolveAliasImageOwner(
    const TextureKey& key, MTL::PixelFormat pixel_format) {
  const LoadShaderIndex load_shader = GetLoadShaderIndexForKey(key);
  if (load_shader != kLoadShaderIndex32bpb &&
      load_shader != kLoadShaderIndex64bpb) {
    return nullptr;
  }
  for (MetalTexture* texture = resolve_refresh_first_; texture;
       texture = texture->resolve_refresh_next_) {
    const TextureKey& other = texture->key();
    // Everything but the format: IsResolveRefreshKey fixes the rest of the
    // shape (one tiled 2D level, no mips, unsigned, unscaled).
    if (!other.is_valid || other.base_page != key.base_page ||
        other.dimension != key.dimension ||
        other.width_minus_1 != key.width_minus_1 ||
        other.height_minus_1 != key.height_minus_1 ||
        other.depth_or_array_size_minus_1 != key.depth_or_array_size_minus_1 ||
        other.pitch != key.pitch || other.endianness != key.endianness ||
        other.format == key.format ||
        GetLoadShaderIndexForKey(other) != load_shader) {
      continue;
    }
    if (!texture->metal_texture_) {
      continue;
    }
    MTL::Texture* root = GetRootTexture(texture->metal_texture_);
    if (root->textureType() != MTL::TextureType2DArray ||
        root->arrayLength() != 1 || root->mipmapLevelCount() != 1 ||
        root->width() != key.GetWidth() || root->height() != key.GetHeight() ||
        !(root->usage() & MTL::TextureUsageShaderWrite) ||
        root->storageMode() != GetCacheTextureStorageMode() ||
        (root->pixelFormat() != pixel_format &&
         !(root->usage() & MTL::TextureUsagePixelFormatView))) {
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
  for (MetalTexture* texture = resolve_refresh_first_; texture;
       texture = texture->resolve_refresh_next_) {
    if (texture == except || !texture->metal_texture_) {
      continue;
    }
    if (GetRootTexture(texture->metal_texture_) != old_root) {
      continue;
    }
    MTL::Texture* view = new_root->newTextureView(
        texture->metal_pixel_format_, MTL::TextureType2DArray,
        NS::Range::Make(0, new_root->mipmapLevelCount()),
        NS::Range::Make(0, new_root->arrayLength()));
    if (!view) {
      // newTextureView allocates no image memory, so this isn't expected.
      XELOGE("Texture 0x{:08X}: no view of its moved shared image",
             texture->key().base_page << 12);
      assert_always();
      continue;
    }
    // Commands encoded so far may still use the old view and its views.
    auto retired = std::make_unique<ResolveRefreshStorage>();
    retired->texture = texture->metal_texture_;
    retired->write_view = texture->resolve_write_view_;
    retired->views = std::move(texture->swizzled_view_cache_);
    texture->swizzled_view_cache_.clear();
    resolve_refresh_storage_retired_.emplace_back(
        command_processor_ ? command_processor_->GetCurrentSubmission() : 0,
        std::move(retired));
    texture->metal_texture_ = view;
    texture->resolve_write_view_ = nullptr;
  }
}

MTL::RenderPipelineState* MetalTextureCache::GetRenderPassLoadPipeline(
    LoadShaderIndex load_shader, MTL::RenderPassDescriptor* pass) {
  MTL::Function* function = load_vertex_functions_[load_shader];
  if (!function || !pass) {
    return nullptr;
  }
  RenderPassLoadPipelineKey key = {};
  key.load_shader = uint32_t(load_shader);
  key.sample_count = 1;
  auto note_attachment = [&](MTL::Texture* attachment, uint32_t& format) {
    if (attachment) {
      format = uint32_t(attachment->pixelFormat());
      key.sample_count = uint32_t(attachment->sampleCount());
    }
  };
  for (uint32_t i = 0; i < 4; ++i) {
    note_attachment(pass->colorAttachments()->object(i)->texture(),
                    key.color_formats[i]);
  }
  note_attachment(pass->depthAttachment()->texture(), key.depth_format);
  note_attachment(pass->stencilAttachment()->texture(), key.stencil_format);
  auto it = render_pass_load_pipelines_.find(key);
  if (it != render_pass_load_pipelines_.end()) {
    return it->second;
  }
  MTL::RenderPipelineDescriptor* descriptor =
      MTL::RenderPipelineDescriptor::alloc()->init();
  descriptor->setVertexFunction(function);
  descriptor->setRasterizationEnabled(false);
  for (uint32_t i = 0; i < 4; ++i) {
    descriptor->colorAttachments()->object(i)->setPixelFormat(
        MTL::PixelFormat(key.color_formats[i]));
  }
  descriptor->setDepthAttachmentPixelFormat(MTL::PixelFormat(key.depth_format));
  descriptor->setStencilAttachmentPixelFormat(
      MTL::PixelFormat(key.stencil_format));
  descriptor->setRasterSampleCount(key.sample_count);
  NS::Error* error = nullptr;
  MTL::RenderPipelineState* pipeline =
      command_processor_->GetMetalDevice()->newRenderPipelineState(descriptor,
                                                                   &error);
  descriptor->release();
  if (!pipeline) {
    XELOGE("Metal: failed to create a render pass load pipeline: {}",
           error ? error->localizedDescription()->utf8String() : "unknown");
  }
  // A failure is remembered too, so it's not retried at every load.
  render_pass_load_pipelines_.emplace(key, pipeline);
  return pipeline;
}

bool MetalTextureCache::LoadInRenderPass(
    MetalTexture& texture, LoadShaderIndex load_shader,
    const LoadDispatch& dispatch, uint32_t row_pitch_bytes, uint32_t size_bytes,
    uint32_t source_start, uint32_t source_length, LoadCommands& commands) {
  MTL::Texture* old_image = texture.metal_texture_;
  MTL::Texture* old_root = old_image ? GetRootTexture(old_image) : nullptr;
  // The texture's own image, or the one an earlier load in a pass gave it (a
  // view of a buffer's image); a view of another texture's image keeps it.
  if (!load_vertex_functions_[load_shader] || !old_image ||
      texture.texture_3d_as_2d_ ||
      (old_root != old_image &&
       (old_image->parentTexture() != old_root || !old_root->buffer())) ||
      old_image->textureType() != MTL::TextureType2DArray ||
      old_image->arrayLength() != 1 || old_image->mipmapLevelCount() != 1 ||
      old_image->sampleCount() != 1) {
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
  MTL::RenderPassDescriptor* pass =
      command_processor_->GetRenderPassForLoad(source_start, source_length);
  MTL::RenderPipelineState* pipeline =
      pass ? GetRenderPassLoadPipeline(load_shader, pass) : nullptr;
  if (!pipeline) {
    return false;
  }
  MTL::Buffer* image_buffer =
      device->newBuffer(size_bytes, MTL::ResourceStorageModePrivate);
  if (!image_buffer) {
    return false;
  }
  MTL::TextureDescriptor* descriptor =
      MTL::TextureDescriptor::texture2DDescriptor(format, old_image->width(),
                                                  old_image->height(), false);
  descriptor->setStorageMode(MTL::StorageModePrivate);
  // Resolves refreshing the texture write it through a view.
  descriptor->setUsage(MTL::TextureUsageShaderRead |
                       MTL::TextureUsagePixelFormatView |
                       (old_image->usage() & MTL::TextureUsageShaderWrite));
  MTL::Texture* linear =
      image_buffer->newTexture(descriptor, 0, row_pitch_bytes);
  // The view keeps the linear image, which keeps the buffer.
  MTL::Texture* image =
      linear
          ? linear->newTextureView(format, MTL::TextureType2DArray,
                                   NS::Range::Make(0, 1), NS::Range::Make(0, 1))
          : nullptr;
  if (linear) {
    linear->release();
  }
  image_buffer->release();
  if (!image) {
    return false;
  }
  command_processor_->EncodeLoadInRenderPass(
      pipeline, dispatch.constants, dispatch.constants_offset, image_buffer,
      dispatch.source, dispatch.source_offset, source_start, source_length,
      uint32_t(dispatch.threadgroups.width * dispatch.threads_per_group.width),
      uint32_t(dispatch.threadgroups.height *
               dispatch.threads_per_group.height));
  // The draws before the load keep sampling the former image and its views.
  auto retired = std::make_unique<ResolveRefreshStorage>();
  retired->texture = old_image;
  retired->write_view = texture.resolve_write_view_;
  retired->views = std::move(texture.swizzled_view_cache_);
  texture.swizzled_view_cache_.clear();
  resolve_refresh_storage_retired_.emplace_back(
      command_processor_->GetCurrentSubmission(), std::move(retired));
  texture.metal_texture_ = image;
  texture.resolve_write_view_ = nullptr;
  // Textures sharing the former image get the new one, of the same data.
  MoveResolveAliasViews(old_root, image, &texture);
  OnGatherInputsChanged();
  if (!commands.done_flags.empty()) {
    auto done_flags =
        std::make_shared<std::vector<std::shared_ptr<std::atomic<bool>>>>(
            std::move(commands.done_flags));
    command_processor_->GetCurrentCommandBuffer()->addCompletedHandler(
        ^(MTL::CommandBuffer*) {
          for (const std::shared_ptr<std::atomic<bool>>& done : *done_flags) {
            done->store(true, std::memory_order_release);
          }
        });
  }
  return true;
}

bool MetalTextureCache::SwapResolveRefreshStorage(
    MTL::Texture* write_view, std::unique_ptr<ResolveRefreshStorage>& storage) {
  if (!write_view || !storage) {
    return false;
  }
  // The caller holds write_view, so a texture created since can't have it.
  MetalTexture* texture = resolve_refresh_first_;
  while (texture && texture->resolve_write_view_ != write_view) {
    texture = texture->resolve_refresh_next_;
  }
  if (!texture || texture->texture_3d_as_2d_) {
    return false;
  }
  std::swap(texture->metal_texture_, storage->texture);
  std::swap(texture->resolve_write_view_, storage->write_view);
  // A view is of the image, and keyed by everything it's created from, so
  // the views move along with it.
  std::swap(texture->swizzled_view_cache_, storage->views);
  // Textures sharing the former image move to the new one, which holds what
  // the resolve wrote for them.
  MoveResolveAliasViews(GetRootTexture(storage->texture),
                        texture->metal_texture_, texture);
  // The draws after this bind the new image.
  OnGatherInputsChanged();
  return true;
}

void MetalTextureCache::ReleaseResolveRefreshStorage(
    std::unique_ptr<ResolveRefreshStorage> storage) {
  if (!storage) {
    return;
  }
  constexpr size_t kMaxFreeStorage = 16;
  if (resolve_refresh_storage_pool_.size() < kMaxFreeStorage) {
    resolve_refresh_storage_pool_.push_back(std::move(storage));
    return;
  }
  resolve_refresh_storage_retired_.emplace_back(
      command_processor_ ? command_processor_->GetCurrentSubmission() : 0,
      std::move(storage));
}

void MetalTextureCache::BeginUploadCommandBufferBatch() {
  ++upload_batch_depth_;
}

MTL::CommandBuffer* MetalTextureCache::EnsureUploadCommandBufferBatch() {
  SCOPE_profile_cpu_f("gpu");
  if (upload_batch_command_buffer_) {
    return upload_batch_command_buffer_;
  }
  if (!upload_batch_depth_ || !ShouldUploadViaBlit() || !command_processor_) {
    return nullptr;
  }
  // Committed ahead of the still-open draw command buffer, the same ordering a
  // per-upload buffer gets - resolve writes the uploads read are already behind
  // a queue boundary by the time RequestTextures runs, discharged either by the
  // copy->draw split or by the resolve committing its own submission.
  //
  // The pool is required: commandBuffer() is autoreleased, and without a scope
  // here it lands in the command processor's pool, which drains only when the
  // draw command buffer ends - holding a queue slot until then, and the queue
  // has 64.
  MTL::CommandBuffer* cmd = nullptr;
  {
    ScopedAutoreleasePool autorelease_pool;
    cmd = command_processor_->CreateAccountedCommandBuffer(
        MetalCommandProcessor::CommandBufferKind::kTextureUploadBatch);
    if (cmd) {
      cmd->retain();
    }
  }
  if (!cmd) {
    return nullptr;
  }
  if (command_processor_->debug_labels()) {
    cmd->setLabel(
        NS::String::string("XeniaTextureUploadBatch", NS::UTF8StringEncoding));
  }
  upload_batch_command_buffer_ = cmd;
  upload_batch_command_buffer_has_work_ = false;
  return cmd;
}

void MetalTextureCache::EndUploadCommandBufferBatch() {
  if (!upload_batch_depth_) {
    return;
  }
  --upload_batch_depth_;
  if (upload_batch_depth_ != 0) {
    return;
  }
  FlushDeferredLoads();
  MTL::CommandBuffer* cmd = upload_batch_command_buffer_;
  upload_batch_command_buffer_ = nullptr;
  bool has_work = upload_batch_command_buffer_has_work_;
  upload_batch_command_buffer_has_work_ = false;
  if (!cmd) {
    return;
  }
  if (!has_work) {
    command_processor_->DiscardAccountedCommandBuffer(
        cmd, MetalCommandProcessor::CommandBufferKind::kTextureUploadBatch);
    cmd->release();
    return;
  }
  cmd->addCompletedHandler(^(MTL::CommandBuffer* completed_cmd) {
    completed_cmd->release();
  });
  cmd->commit();
}

void MetalTextureCache::AbortUploadCommandBufferBatch(bool commit_if_has_work) {
  // Encoded into the batch while it's still open, or, if the batch is
  // discarded, into a command buffer of their own.
  if (commit_if_has_work) {
    FlushDeferredLoads(deferred_batch_loads_);
  }
  MTL::CommandBuffer* cmd = upload_batch_command_buffer_;
  upload_batch_command_buffer_ = nullptr;
  bool has_work = upload_batch_command_buffer_has_work_;
  upload_batch_command_buffer_has_work_ = false;
  if (!cmd) {
    return;
  }
  if (!has_work || !commit_if_has_work) {
    command_processor_->DiscardAccountedCommandBuffer(
        cmd, MetalCommandProcessor::CommandBufferKind::kTextureUploadBatch);
    cmd->release();
    FlushDeferredLoads(deferred_batch_loads_);
    return;
  }
  cmd->addCompletedHandler(^(MTL::CommandBuffer* completed_cmd) {
    completed_cmd->release();
  });
  cmd->commit();
}

bool MetalTextureCache::EncodeLoadCommands(MTL::CommandBuffer* cmd,
                                           LoadCommands& commands) {
  SCOPE_profile_cpu_f("gpu");
  bool encoded = true;
  if (!commands.dispatches.empty()) {
    // In the current command buffer, share the compute encoder with the
    // resolves and loads around these.
    MetalBufferHazards::Encoder own_hazards;
    MetalBufferHazards::Encoder* hazards = &own_hazards;
    MTL::ComputeCommandEncoder* encoder =
        command_processor_->BeginSharedComputeEncoder(cmd, &hazards,
                                                      MetalWork::kUpload);
    bool shared_encoder = encoder != nullptr;
    if (!shared_encoder) {
      command_processor_->EndEncodersForCommandBuffer(cmd);
      encoder = command_processor_->NewComputeEncoder(cmd, MetalWork::kUpload);
    }
    if (encoder) {
      MetalSharedMemory& metal_shared_memory =
          static_cast<MetalSharedMemory&>(shared_memory());
      if (metal_shared_memory.hazards()) {
        if (!shared_encoder) {
          own_hazards.Begin(*metal_shared_memory.hazards(), cmd, encoder);
        }
        bool conflict = false;
        for (const std::pair<uint32_t, uint32_t>& read :
             commands.shared_memory_reads) {
          conflict |= hazards->Access(read.first, read.second, false);
        }
        if (conflict) {
          encoder->memoryBarrier(MTL::BarrierScopeBuffers);
        }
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
          // Slang packs Metal texture arguments separately from HLSL
          // registers.
          encoder->setTexture(dispatch.dest_texture, 0);
        }
        encoder->dispatchThreadgroups(dispatch.threadgroups,
                                      dispatch.threads_per_group);
      }
      if (!shared_encoder) {
        own_hazards.End();
        encoder->endEncoding();
      }
    } else {
      encoded = false;
    }
  }
  if (encoded && !commands.copies.empty()) {
    command_processor_->EndEncodersForCommandBuffer(cmd);
    MTL::BlitCommandEncoder* blit =
        command_processor_->NewBlitEncoder(cmd, MetalWork::kUpload);
    if (blit) {
      for (const LoadCopy& copy : commands.copies) {
        if (copy.dest_texture) {
          blit->copyFromBuffer(
              copy.source, copy.source_offset, copy.source_bytes_per_row,
              copy.source_bytes_per_image, copy.size, copy.dest_texture,
              copy.dest_slice, copy.dest_level, MTL::Origin::Make(0, 0, 0));
        } else {
          blit->copyFromBuffer(copy.source, copy.source_offset,
                               copy.dest_buffer, copy.dest_offset,
                               copy.source_bytes_per_row);
        }
      }
      blit->endEncoding();
    } else {
      encoded = false;
    }
  }
  // The buffers may be in use by what was encoded, so they wait for cmd even
  // if encoding failed.
  std::shared_ptr<UploadBufferPool> buffer_pool;
  {
    std::lock_guard<std::mutex> lock(upload_buffer_pool_mutex_);
    buffer_pool = upload_buffer_pool_;
  }
  for (MTL::Buffer* buffer : commands.buffers) {
    if (buffer_pool) {
      buffer_pool->ReleaseAfter(cmd, buffer);
    } else {
      cmd->addCompletedHandler(^(MTL::CommandBuffer*) {
        buffer->release();
      });
    }
  }
  for (MTL::Texture* texture : commands.textures) {
    texture->release();
  }
  if (encoded && !commands.done_flags.empty()) {
    auto done_flags =
        std::make_shared<std::vector<std::shared_ptr<std::atomic<bool>>>>(
            std::move(commands.done_flags));
    cmd->addCompletedHandler(^(MTL::CommandBuffer*) {
      for (const std::shared_ptr<std::atomic<bool>>& done : *done_flags) {
        done->store(true, std::memory_order_release);
      }
    });
  }
  commands.done_flags.clear();
  commands.dispatches.clear();
  commands.shared_memory_reads.clear();
  commands.copies.clear();
  commands.buffers.clear();
  commands.textures.clear();
  return encoded;
}

void MetalTextureCache::FlushDeferredLoads(DeferredLoads& deferred) {
  MTL::CommandBuffer* cmd = deferred.command_buffer;
  if (!cmd) {
    return;
  }
  deferred.command_buffer = nullptr;
  ScopedAutoreleasePool autorelease_pool;
  if (cmd == command_processor_->GetCurrentCommandBuffer() ||
      cmd == upload_batch_command_buffer_) {
    if (!EncodeLoadCommands(cmd, deferred.commands)) {
      XELOGE("MetalTextureCache: failed to encode deferred texture loads");
    }
  } else {
    // The command buffer was submitted while the request was recorded. A
    // command buffer committed now still runs before the one the draw is in.
    EncodeLoadCommandsAlone(deferred.commands);
  }
  cmd->release();
}

void MetalTextureCache::EncodeLoadCommandsAlone(LoadCommands& commands) {
  MTL::CommandBuffer* private_cmd =
      command_processor_->CreateAccountedCommandBuffer(
          MetalCommandProcessor::CommandBufferKind::kTextureUploadPrivate);
  if (private_cmd) {
    if (!EncodeLoadCommands(private_cmd, commands)) {
      XELOGE("MetalTextureCache: failed to encode texture loads");
    }
    private_cmd->retain();
    private_cmd->addCompletedHandler(^(MTL::CommandBuffer* cb) {
      cb->release();
    });
    private_cmd->commit();
  } else {
    XELOGE("MetalTextureCache: no command buffer for texture loads");
    // Nothing uses the buffers anymore.
    std::shared_ptr<UploadBufferPool> buffer_pool;
    {
      std::lock_guard<std::mutex> lock(upload_buffer_pool_mutex_);
      buffer_pool = upload_buffer_pool_;
    }
    for (MTL::Buffer* buffer : commands.buffers) {
      if (buffer_pool) {
        buffer_pool->ReleaseImmediate(buffer);
      } else {
        buffer->release();
      }
    }
    for (MTL::Texture* texture : commands.textures) {
      texture->release();
    }
    commands = LoadCommands();
  }
}

void MetalTextureCache::SetPassSplittingTexture(MetalTexture* texture,
                                                uint32_t draw_index) {
  std::vector<uint32_t>& draw_indices = texture->pass_splitting_draw_indices_;
  if (std::find(draw_indices.begin(), draw_indices.end(), draw_index) !=
      draw_indices.end()) {
    return;
  }
  if (draw_indices.size() >= kMaxPassSplittingDrawIndices) {
    ErasePassSplittingTexture(texture, draw_indices.front());
  }
  pass_splitting_textures_.emplace(draw_index, texture);
  draw_indices.push_back(draw_index);
}

void MetalTextureCache::ErasePassSplittingTexture(MetalTexture* texture,
                                                  uint32_t draw_index) {
  std::vector<uint32_t>& draw_indices = texture->pass_splitting_draw_indices_;
  auto index_it =
      std::find(draw_indices.begin(), draw_indices.end(), draw_index);
  if (index_it == draw_indices.end()) {
    return;
  }
  draw_indices.erase(index_it);
  auto range = pass_splitting_textures_.equal_range(draw_index);
  for (auto it = range.first; it != range.second; ++it) {
    if (it->second == texture) {
      pass_splitting_textures_.erase(it);
      return;
    }
  }
}

void MetalTextureCache::ErasePassSplittingTexture(MetalTexture* texture) {
  while (!texture->pass_splitting_draw_indices_.empty()) {
    ErasePassSplittingTexture(texture,
                              texture->pass_splitting_draw_indices_.back());
  }
}

void MetalTextureCache::LoadPassSplittingTexturesBeforePass() {
  if (pass_splitting_textures_.empty() || !command_processor_ ||
      command_processor_->HasActiveRenderEncoder()) {
    return;
  }
  Texture* outdated[64];
  uint32_t outdated_count = 0;
  const uint32_t pass_draw_index = command_processor_->frame_draw_index();
  // Copied, as entries are erased below, under other keys too.
  pass_splitting_candidates_.clear();
  auto range = pass_splitting_textures_.equal_range(pass_draw_index);
  for (auto it = range.first; it != range.second; ++it) {
    pass_splitting_candidates_.push_back(it->second);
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
    if (!texture->metal_texture()) {
      XELOGE(
          "MetalTextureCache: dropping pass-splitting texture without a "
          "Metal texture");
      ErasePassSplittingTexture(texture, pass_draw_index);
      continue;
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
  ++loads_ahead_generation_;
  ScopedAutoreleasePool autorelease_pool;
  EncodeLoadCommandsAlone(loads_ahead_);
}

bool MetalTextureCache::IsDecompressionNeededForKey(TextureKey key) const {
  switch (key.format) {
    case xenos::TextureFormat::k_DXT1:
    case xenos::TextureFormat::k_DXT2_3:
    case xenos::TextureFormat::k_DXT4_5:
    case xenos::TextureFormat::k_DXT5A:
    case xenos::TextureFormat::k_DXN: {
      if (::cvars::metal_force_bc_decompress) {
        return true;
      }
      // BC support is GPU-family dependent on iOS. Creating BC textures on a
      // device that doesn't support them may trip Metal validation and abort.
      if (!supports_bc_texture_compression_) {
        return true;
      }
      const FormatInfo* format_info = FormatInfo::Get(key.format);
      if (!format_info) {
        return false;
      }
      if (!(key.GetWidth() & (format_info->block_width - 1)) &&
          !(key.GetHeight() & (format_info->block_height - 1))) {
        return false;
      }
      return true;
    }
    case xenos::TextureFormat::k_CTX1:
      // CTX1 must be decompressed (no hardware support on Metal).
      return true;
    default:
      return false;
  }
}

TextureCache::LoadShaderIndex MetalTextureCache::GetLoadShaderIndexForKey(
    TextureKey key) const {
  bool decompress = IsDecompressionNeededForKey(key);
  switch (key.format) {
    case xenos::TextureFormat::k_8:
    case xenos::TextureFormat::k_8_A:
      return kLoadShaderIndex8bpb;
    case xenos::TextureFormat::k_8_8:
      return kLoadShaderIndex16bpb;
    case xenos::TextureFormat::k_1_5_5_5:
      return kLoadShaderIndexR5G5B5A1ToB5G5R5A1;
    case xenos::TextureFormat::k_5_6_5:
      return kLoadShaderIndexR5G6B5ToB5G6R5;
    case xenos::TextureFormat::k_6_5_5:
      return kLoadShaderIndexR5G5B6ToB5G6R5WithRBGASwizzle;
    case xenos::TextureFormat::k_8_8_8_8:
      return kLoadShaderIndex32bpb;
    case xenos::TextureFormat::k_2_10_10_10:
      return kLoadShaderIndex32bpb;
    case xenos::TextureFormat::k_4_4_4_4:
      return kLoadShaderIndexRGBA4ToARGB4;
    case xenos::TextureFormat::k_10_11_11:
      return key.signed_separate ? kLoadShaderIndexR11G11B10ToRGBA16SNorm
                                 : kLoadShaderIndexR11G11B10ToRGBA16;
    case xenos::TextureFormat::k_11_11_10:
      return key.signed_separate ? kLoadShaderIndexR10G11B11ToRGBA16SNorm
                                 : kLoadShaderIndexR10G11B11ToRGBA16;

    case xenos::TextureFormat::k_DXT1:
      return decompress ? kLoadShaderIndexDXT1ToRGBA8 : kLoadShaderIndex64bpb;
    case xenos::TextureFormat::k_DXT2_3:
      return decompress ? kLoadShaderIndexDXT3ToRGBA8 : kLoadShaderIndex128bpb;
    case xenos::TextureFormat::k_DXT4_5:
      return decompress ? kLoadShaderIndexDXT5ToRGBA8 : kLoadShaderIndex128bpb;
    case xenos::TextureFormat::k_DXN:
      return decompress ? kLoadShaderIndexDXNToRG8 : kLoadShaderIndex128bpb;
    case xenos::TextureFormat::k_DXT3A:
      return kLoadShaderIndexDXT3A;
    case xenos::TextureFormat::k_DXT5A:
      if (!decompress) {
        return kLoadShaderIndex64bpb;
      }
      return kLoadShaderIndexDXT5AToR8;
    case xenos::TextureFormat::k_DXT3A_AS_1_1_1_1:
      return kLoadShaderIndexDXT3AAs1111ToARGB4;
    case xenos::TextureFormat::k_CTX1:
      return kLoadShaderIndexCTX1;

    case xenos::TextureFormat::k_24_8:
      return kLoadShaderIndexDepthUnorm;
    case xenos::TextureFormat::k_24_8_FLOAT:
      return kLoadShaderIndexDepthFloat;

    case xenos::TextureFormat::k_16:
      if (key.signed_separate) {
        return r16_selection_.signed_uses_float
                   ? kLoadShaderIndexR16SNormToFloat
                   : kLoadShaderIndex16bpb;
      }
      return r16_selection_.unsigned_uses_float
                 ? kLoadShaderIndexR16UNormToFloat
                 : kLoadShaderIndex16bpb;
    case xenos::TextureFormat::k_16_EXPAND:
    case xenos::TextureFormat::k_16_FLOAT:
      return kLoadShaderIndex16bpb;
    case xenos::TextureFormat::k_16_16:
      if (key.signed_separate) {
        return rg16_selection_.signed_uses_float
                   ? kLoadShaderIndexRG16SNormToFloat
                   : kLoadShaderIndex32bpb;
      }
      return rg16_selection_.unsigned_uses_float
                 ? kLoadShaderIndexRG16UNormToFloat
                 : kLoadShaderIndex32bpb;
    case xenos::TextureFormat::k_16_16_EXPAND:
    case xenos::TextureFormat::k_16_16_FLOAT:
      return kLoadShaderIndex32bpb;
    case xenos::TextureFormat::k_16_16_16_16:
      if (key.signed_separate) {
        return rgba16_selection_.signed_uses_float
                   ? kLoadShaderIndexRGBA16SNormToFloat
                   : kLoadShaderIndex64bpb;
      }
      return rgba16_selection_.unsigned_uses_float
                 ? kLoadShaderIndexRGBA16UNormToFloat
                 : kLoadShaderIndex64bpb;
    case xenos::TextureFormat::k_16_16_16_16_EXPAND:
    case xenos::TextureFormat::k_16_16_16_16_FLOAT:
      return kLoadShaderIndex64bpb;

    case xenos::TextureFormat::k_32:
    case xenos::TextureFormat::k_32_FLOAT:
      return kLoadShaderIndex32bpb;
    case xenos::TextureFormat::k_32_32:
    case xenos::TextureFormat::k_32_32_FLOAT:
      return kLoadShaderIndex64bpb;
    case xenos::TextureFormat::k_32_32_32_32:
    case xenos::TextureFormat::k_32_32_32_32_FLOAT:
      return kLoadShaderIndex128bpb;

    case xenos::TextureFormat::k_8_B:
      return kLoadShaderIndex8bpb;
    case xenos::TextureFormat::k_8_8_8_8_A:
      return kLoadShaderIndex32bpb;

    default:
      return kLoadShaderIndexUnknown;
  }
}

MTL::PixelFormat MetalTextureCache::GetPixelFormatForKey(TextureKey key) const {
  bool decompress = IsDecompressionNeededForKey(key);
  switch (key.format) {
    case xenos::TextureFormat::k_8:
    case xenos::TextureFormat::k_8_A:
      return MTL::PixelFormatR8Unorm;
    case xenos::TextureFormat::k_8_8:
      return MTL::PixelFormatRG8Unorm;
    case xenos::TextureFormat::k_1_5_5_5:
      // The R5G5B5A1ToB5G5R5A1 load shader outputs the layout D3D12 pairs
      // with DXGI_FORMAT_B5G5R5A1_UNORM and Vulkan with
      // VK_FORMAT_A1R5G5B5_UNORM_PACK16, which is BGR5A1Unorm, not
      // A1BGR5Unorm.
      return MTL::PixelFormatBGR5A1Unorm;
    case xenos::TextureFormat::k_5_6_5:
    case xenos::TextureFormat::k_6_5_5:
      return MTL::PixelFormatB5G6R5Unorm;
    case xenos::TextureFormat::k_4_4_4_4:
      // Metal's only 4444 format. It reads the RGBA4ToARGB4 load shader output
      // with red and blue exchanged - compensated in GetHostFormatSwizzle.
      return MTL::PixelFormatABGR4Unorm;
    case xenos::TextureFormat::k_8_8_8_8:
      return MTL::PixelFormatRGBA8Unorm;
    case xenos::TextureFormat::k_2_10_10_10:
      return MTL::PixelFormatRGB10A2Unorm;
    case xenos::TextureFormat::k_10_11_11:
    case xenos::TextureFormat::k_11_11_10:
      return key.signed_separate ? MTL::PixelFormatRGBA16Snorm
                                 : MTL::PixelFormatRGBA16Unorm;

    case xenos::TextureFormat::k_16:
      if (key.signed_separate) {
        return r16_selection_.signed_uses_float ? MTL::PixelFormatR16Float
                                                : MTL::PixelFormatR16Snorm;
      }
      return r16_selection_.unsigned_uses_float ? MTL::PixelFormatR16Float
                                                : MTL::PixelFormatR16Unorm;
    case xenos::TextureFormat::k_16_16:
      if (key.signed_separate) {
        return rg16_selection_.signed_uses_float ? MTL::PixelFormatRG16Float
                                                 : MTL::PixelFormatRG16Snorm;
      }
      return rg16_selection_.unsigned_uses_float ? MTL::PixelFormatRG16Float
                                                 : MTL::PixelFormatRG16Unorm;
    case xenos::TextureFormat::k_16_16_16_16:
      if (key.signed_separate) {
        return rgba16_selection_.signed_uses_float
                   ? MTL::PixelFormatRGBA16Float
                   : MTL::PixelFormatRGBA16Snorm;
      }
      return rgba16_selection_.unsigned_uses_float
                 ? MTL::PixelFormatRGBA16Float
                 : MTL::PixelFormatRGBA16Unorm;
    case xenos::TextureFormat::k_16_EXPAND:
    case xenos::TextureFormat::k_16_FLOAT:
      return MTL::PixelFormatR16Float;
    case xenos::TextureFormat::k_16_16_EXPAND:
    case xenos::TextureFormat::k_16_16_FLOAT:
      return MTL::PixelFormatRG16Float;
    case xenos::TextureFormat::k_16_16_16_16_EXPAND:
    case xenos::TextureFormat::k_16_16_16_16_FLOAT:
      return MTL::PixelFormatRGBA16Float;

    case xenos::TextureFormat::k_DXT1:
      return decompress ? MTL::PixelFormatRGBA8Unorm : MTL::PixelFormatBC1_RGBA;
    case xenos::TextureFormat::k_DXT2_3:
      return decompress ? MTL::PixelFormatRGBA8Unorm : MTL::PixelFormatBC2_RGBA;
    case xenos::TextureFormat::k_DXT4_5:
      return decompress ? MTL::PixelFormatRGBA8Unorm : MTL::PixelFormatBC3_RGBA;
    case xenos::TextureFormat::k_DXN:
      return decompress ? MTL::PixelFormatRG8Unorm
                        : MTL::PixelFormatBC5_RGUnorm;
    case xenos::TextureFormat::k_DXT5A:
      return decompress ? MTL::PixelFormatR8Unorm : MTL::PixelFormatBC4_RUnorm;
    case xenos::TextureFormat::k_DXT3A:
      return MTL::PixelFormatR8Unorm;
    case xenos::TextureFormat::k_DXT3A_AS_1_1_1_1:
      // Metal's only 4444 format. It reads the DXT3AAs1111ToARGB4 load shader
      // output with red and blue exchanged - compensated in
      // GetHostFormatSwizzle.
      return MTL::PixelFormatABGR4Unorm;
    case xenos::TextureFormat::k_CTX1:
      // CTX1 is always decoded via the texture load shader to RG8.
      return MTL::PixelFormatRG8Unorm;

    case xenos::TextureFormat::k_24_8:
    case xenos::TextureFormat::k_24_8_FLOAT:
      return MTL::PixelFormatR32Float;

    case xenos::TextureFormat::k_8_B:
      return MTL::PixelFormatR8Unorm;
    case xenos::TextureFormat::k_8_8_8_8_A:
      return MTL::PixelFormatRGBA8Unorm;

    case xenos::TextureFormat::k_32_FLOAT:
      return MTL::PixelFormatR32Float;
    case xenos::TextureFormat::k_32_32_FLOAT:
      return MTL::PixelFormatRG32Float;
    case xenos::TextureFormat::k_32_32_32_32_FLOAT:
      return MTL::PixelFormatRGBA32Float;

    default:
      return MTL::PixelFormatInvalid;
  }
}

bool MetalTextureCache::TryGpuLoadTexture(Texture& texture, bool load_base,
                                          bool load_mips) {
  SCOPE_profile_cpu_f("gpu");
  MetalTexture* metal_texture = static_cast<MetalTexture*>(&texture);
  if (!metal_texture || !metal_texture->metal_texture()) {
    return false;
  }

  const TextureKey& key = texture.key();
  bool texture_resolution_scaled =
      key.scaled_resolve && IsDrawResolutionScaled();
  uint32_t texture_resolution_scale_x =
      texture_resolution_scaled ? draw_resolution_scale_x() : 1;
  uint32_t texture_resolution_scale_y =
      texture_resolution_scaled ? draw_resolution_scale_y() : 1;
  uint32_t texture_resolution_scale_area =
      texture_resolution_scale_x * texture_resolution_scale_y;

  const texture_util::TextureGuestLayout& guest_layout = texture.guest_layout();
  xenos::DataDimension dimension = key.dimension;
  bool is_3d = dimension == xenos::DataDimension::k3D;
  bool is_3d_tiling = is_3d || texture.force_load_3d_tiling();

  uint32_t width = key.GetWidth();
  uint32_t height = key.GetHeight();
  uint32_t depth_or_array_size = key.GetDepthOrArraySize();
  uint32_t depth = is_3d ? depth_or_array_size : 1;
  uint32_t array_size = is_3d ? 1 : depth_or_array_size;

  const FormatInfo* guest_format_info = FormatInfo::Get(key.format);
  if (!guest_format_info) {
    return false;
  }
  uint32_t block_width = guest_format_info->block_width;
  uint32_t block_height = guest_format_info->block_height;
  uint32_t bytes_per_block = guest_format_info->bytes_per_block();

  uint32_t level_first = load_base ? 0 : 1;
  uint32_t level_last = load_mips ? key.mip_max_level : 0;
  if (level_first > level_last) {
    return false;
  }

  bool decompress = IsDecompressionNeededForKey(key);
  TextureCache::LoadShaderIndex load_shader = GetLoadShaderIndexForKey(key);
  if (load_shader == TextureCache::kLoadShaderIndexUnknown) {
    return false;
  }

  MTL::ComputePipelineState* pipeline =
      texture_resolution_scaled
          ? load_pipelines_scaled_[static_cast<size_t>(load_shader)]
          : load_pipelines_[static_cast<size_t>(load_shader)];
  if (!pipeline) {
    return false;
  }

  const TextureCache::LoadShaderInfo& load_shader_info =
      GetLoadShaderInfo(load_shader);
  if (texture_resolution_scaled) {
    static uint32_t scaled_load_log_count = 0;
    if (scaled_load_log_count < 8) {
      ++scaled_load_log_count;
    }
  }

  bool is_block_compressed_format =
      key.format == xenos::TextureFormat::k_DXT1 ||
      key.format == xenos::TextureFormat::k_DXT2_3 ||
      key.format == xenos::TextureFormat::k_DXT4_5 ||
      key.format == xenos::TextureFormat::k_DXT5A ||
      key.format == xenos::TextureFormat::k_DXN;
  bool host_block_compressed = is_block_compressed_format && !decompress;
  uint32_t host_block_width = host_block_compressed ? block_width : 1;
  uint32_t host_block_height = host_block_compressed ? block_height : 1;
  uint32_t host_x_blocks_per_thread =
      UINT32_C(1) << load_shader_info.guest_x_blocks_per_thread_log2;
  if (!host_block_compressed) {
    host_x_blocks_per_thread *= block_width;
  }

  struct StoredLevelHostLayout {
    bool is_base;
    uint32_t level;
    uint32_t dest_offset_bytes;
    uint32_t slice_size_bytes;
    uint32_t row_pitch_bytes;
    uint32_t height_blocks;
    uint32_t depth_slices;
    uint32_t width_texels;
    uint32_t height_texels;
  };

  uint32_t level_packed = guest_layout.packed_level;
  uint32_t level_stored_first = std::min(level_first, level_packed);
  uint32_t level_stored_last = std::min(level_last, level_packed);

  uint32_t loop_level_first, loop_level_last;
  if (level_packed == 0) {
    loop_level_first = uint32_t(level_first != 0);
    loop_level_last = uint32_t(level_last != 0);
  } else {
    loop_level_first = level_stored_first;
    loop_level_last = level_stored_last;
  }

  std::vector<StoredLevelHostLayout> stored_levels;
  stored_levels.reserve(loop_level_last - loop_level_first + 1);
  uint64_t dest_buffer_size = 0;

  for (uint32_t loop_level = loop_level_first; loop_level <= loop_level_last;
       ++loop_level) {
    SCOPE_profile_cpu_i("gpu", "MetalTextureCache::BuildStoredLevels");
    bool is_base = loop_level == 0;
    uint32_t level = (level_packed == 0) ? 0 : loop_level;
    const texture_util::TextureGuestLayout::Level& level_guest_layout =
        is_base ? guest_layout.base : guest_layout.mips[level];
    if (!level_guest_layout.level_data_extent_bytes) {
      continue;
    }

    uint32_t level_width_unscaled, level_height_unscaled, level_depth;
    if (level == level_packed) {
      level_width_unscaled = level_guest_layout.x_extent_blocks * block_width;
      level_height_unscaled = level_guest_layout.y_extent_blocks * block_height;
      level_depth = level_guest_layout.z_extent;
    } else {
      level_width_unscaled = std::max(width >> level, uint32_t(1));
      level_height_unscaled = std::max(height >> level, uint32_t(1));
      level_depth = std::max(depth >> level, uint32_t(1));
    }

    uint32_t width_texels_scaled = xe::round_up(
        level_width_unscaled * texture_resolution_scale_x, host_block_width);
    uint32_t height_texels_scaled = xe::round_up(
        level_height_unscaled * texture_resolution_scale_y, host_block_height);
    uint32_t width_blocks = width_texels_scaled / host_block_width;
    uint32_t height_blocks = height_texels_scaled / host_block_height;

    const uint32_t row_pitch_alignment =
        ShouldUploadViaBlit() ? uint32_t(256) : uint32_t(16);
    uint32_t row_pitch_bytes =
        xe::align(xe::round_up(width_blocks, host_x_blocks_per_thread) *
                      load_shader_info.bytes_per_host_block,
                  row_pitch_alignment);
    uint32_t slice_size_bytes = xe::align(
        row_pitch_bytes * height_blocks * level_depth, row_pitch_alignment);

    StoredLevelHostLayout host_layout = {};
    host_layout.is_base = is_base;
    host_layout.level = level;
    host_layout.dest_offset_bytes = uint32_t(dest_buffer_size);
    host_layout.slice_size_bytes = slice_size_bytes;
    host_layout.row_pitch_bytes = row_pitch_bytes;
    host_layout.height_blocks = height_blocks;
    host_layout.depth_slices = level_depth;
    host_layout.width_texels = level_width_unscaled;
    host_layout.height_texels = level_height_unscaled;
    stored_levels.push_back(host_layout);

    dest_buffer_size += uint64_t(slice_size_bytes) * uint64_t(array_size);
  }

  if (stored_levels.empty()) {
    return false;
  }
  if (dest_buffer_size > SIZE_MAX) {
    return false;
  }

  MTL::Device* device = command_processor_->GetMetalDevice();
  if (!device) {
    return false;
  }
  MTL::CommandQueue* queue = command_processor_->GetMetalCommandQueue();
  if (!queue) {
    return false;
  }

  MetalSharedMemory& metal_shared_memory =
      static_cast<MetalSharedMemory&>(shared_memory());
  MTL::Buffer* shared_buffer = metal_shared_memory.GetBuffer();
  if (!shared_buffer) {
    return false;
  }

  std::shared_ptr<UploadBufferPool> buffer_pool;
  {
    std::lock_guard<std::mutex> lock(upload_buffer_pool_mutex_);
    buffer_pool = upload_buffer_pool_;
  }
  auto acquire_buffer = [&](size_t size) -> MTL::Buffer* {
    SCOPE_profile_cpu_i("gpu", "MetalTextureCache::AcquireUploadBuffer");
    if (buffer_pool) {
      return buffer_pool->Acquire(size);
    }
    MTL::Buffer* buffer =
        device->newBuffer(size, MTL::ResourceStorageModeShared);
    if (buffer) {
    }
    return buffer;
  };
  auto release_buffer_immediate = [&](MTL::Buffer* buffer, size_t size) {
    if (!buffer) {
      return;
    }
    if (buffer_pool) {
      buffer_pool->ReleaseImmediate(buffer);
      return;
    }
    buffer->release();
  };
  auto release_buffer_after = [&](MTL::CommandBuffer* cmd, MTL::Buffer* buffer,
                                  size_t size) {
    if (!buffer) {
      return;
    }
    if (buffer_pool) {
      buffer_pool->ReleaseAfter(cmd, buffer);
      return;
    }
    cmd->addCompletedHandler(^(MTL::CommandBuffer*) {
      buffer->release();
    });
  };

  // A tiled single-level 2D base of a format with a raw-word loader is written
  // straight into the texture through its resolve refresh write view, without
  // a scratch buffer and a blit.
  MTL::Texture* host_texture = metal_texture->metal_texture();
  MTL::ComputePipelineState* direct_raw_pipeline = nullptr;
  if (ShouldUploadViaBlit() && load_base && !load_mips &&
      !texture_resolution_scaled && key.tiled && !key.packed_mips &&
      !key.mip_max_level && dimension == xenos::DataDimension::k2DOrStacked &&
      !is_3d_tiling && array_size == 1 && stored_levels.size() == 1 &&
      stored_levels[0].is_base && !stored_levels[0].level && block_width == 1 &&
      block_height == 1 && IsResolveRefreshKey(key) &&
      host_texture->textureType() == MTL::TextureType2DArray &&
      host_texture->arrayLength() == 1 && host_texture->sampleCount() == 1 &&
      host_texture->width() == width && host_texture->height() == height) {
    for (const DirectRawLoadFormat& format : kDirectRawLoadFormats) {
      if (format.format != key.format ||
          format.host_format != host_texture->pixelFormat() ||
          format.endianness != key.endianness) {
        continue;
      }
      // The loaders write 8 32-bit or 4 64-bit texels per thread.
      if (format.is_64bpb
              ? load_shader == kLoadShaderIndex64bpb && bytes_per_block == 8 &&
                    load_shader_info.bytes_per_host_block == 8 && !(width & 3)
              : load_shader == kLoadShaderIndex32bpb && bytes_per_block == 4 &&
                    load_shader_info.bytes_per_host_block == 4 &&
                    !(width & 7)) {
        direct_raw_pipeline = format.is_64bpb ? load_direct_raw64_pipeline_
                                              : load_direct_raw32_pipeline_;
      }
      break;
    }
  }
  MTL::Texture* direct_raw_view =
      direct_raw_pipeline ? metal_texture->GetOrCreateResolveWriteView()
                          : nullptr;
  const bool use_direct_raw = direct_raw_view != nullptr;
  MTL::Buffer* dest_buffer =
      use_direct_raw ? nullptr : acquire_buffer(size_t(dest_buffer_size));
  if (!use_direct_raw && !dest_buffer) {
    return false;
  }

  uint32_t base_guest_address = key.base_page << 12;
  uint32_t mips_guest_address = key.mip_page << 12;

  size_t constants_size = xe::align(sizeof(MetalLoadConstants), size_t(16));
  size_t dispatch_count = stored_levels.size() * size_t(array_size);
  size_t constants_buffer_size = constants_size * dispatch_count;

  // Stage small CPU-only parts after the constants so the deferred GPU load
  // reads immutable bytes after this copy. This does not make concurrent guest
  // stores atomic; the ordinary texture validity and watch checks still apply.
  // GPU-written parts (resolves, memory exports) stay in shared memory, where
  // their pending writes are ordered before the load. The size limit bounds
  // staging allocation and CPU copy cost. A final 16-byte fetch may extend
  // past the part, so reserve 16 bytes of slack after each copy.
  constexpr uint32_t kSnapshotMaxBytes = UINT32_C(1) << 20;
  constexpr size_t kSnapshotAlignment = 256;
  const uint8_t* guest_ram = metal_shared_memory.GetXboxRamBase();
  const uint32_t part_guest_address[2] = {base_guest_address,
                                          mips_guest_address};
  uint32_t snapshot_length[2] = {};
  size_t snapshot_offset[2] = {};
  if (!texture_resolution_scaled && guest_ram) {
    auto global_lock = xe::global_critical_region::Acquire();
    for (uint32_t part = 0; part < 2; ++part) {
      if (!(part ? load_mips : load_base)) {
        continue;
      }
      uint32_t length = xe::align(
          part ? texture.GetGuestMipsSize() : texture.GetGuestBaseSize(),
          UINT32_C(16));
      if (!length || length > kSnapshotMaxBytes ||
          !shared_memory().IsRangeValid(part_guest_address[part], length,
                                        true)) {
        continue;
      }
      snapshot_offset[part] =
          xe::align(constants_buffer_size, kSnapshotAlignment);
      snapshot_length[part] = length;
      constants_buffer_size = snapshot_offset[part] + length + 16;
    }
  }

  MTL::Buffer* constants_buffer = acquire_buffer(constants_buffer_size);
  if (!constants_buffer) {
    release_buffer_immediate(dest_buffer, size_t(dest_buffer_size));
    return false;
  }
  for (uint32_t part = 0; part < 2; ++part) {
    if (snapshot_length[part]) {
      // With the slack: the buffer is pooled, and a load fetching past the
      // part must see what it would in shared memory, the guest bytes that
      // follow it, not what an earlier upload left there.
      uint8_t* snapshot = static_cast<uint8_t*>(constants_buffer->contents()) +
                          snapshot_offset[part];
      size_t slack_copy = size_t(std::min(
          uint64_t(16), uint64_t(SharedMemory::kBufferSize) -
                            std::min(uint64_t(SharedMemory::kBufferSize),
                                     uint64_t(part_guest_address[part]) +
                                         snapshot_length[part])));
      std::memcpy(snapshot, guest_ram + part_guest_address[part],
                  snapshot_length[part] + slack_copy);
      std::memset(snapshot + snapshot_length[part] + slack_copy, 0,
                  16 - slack_copy);
    }
  }

  const bool use_blit_upload = ShouldUploadViaBlit();

  auto find_stored_level =
      [&](bool is_base_storage,
          uint32_t stored_level) -> const StoredLevelHostLayout* {
    for (const StoredLevelHostLayout& layout : stored_levels) {
      if (layout.is_base == is_base_storage && layout.level == stored_level) {
        return &layout;
      }
    }
    return nullptr;
  };

  MTL::CommandBuffer* current_command_buffer =
      command_processor_ ? command_processor_->GetCurrentCommandBuffer()
                         : nullptr;
  bool use_upload_batch =
      use_blit_upload && upload_batch_depth_ && command_processor_;
  // Encode into the current command buffer if no render pass is open, or,
  // while a draw requests its textures (upload_batch_depth_), after ending the
  // pass, which the draw reopens after its requests. The earlier draws in it
  // then sample the old contents, and resolves earlier in it are ordered
  // before the load. A separate command buffer would be committed ahead of the
  // whole submission. Other loads during a pass (a 3D texture's 2D view created
  // while binding) keep the separate command buffer.
  bool use_current_command_buffer =
      use_blit_upload && command_processor_ && current_command_buffer &&
      (upload_batch_depth_ || !command_processor_->HasActiveRenderEncoder());
  if (use_upload_batch && texture_resolution_scaled) {
    bool needs_base_scaled_range = false;
    bool needs_mips_scaled_range = false;
    for (const StoredLevelHostLayout& stored_level : stored_levels) {
      if (stored_level.is_base) {
        needs_base_scaled_range = true;
      } else {
        needs_mips_scaled_range = true;
      }
    }
    if (needs_base_scaled_range &&
        !IsScaledResolveRangeResident(base_guest_address,
                                      texture.GetGuestBaseSize(), 4)) {
      use_upload_batch = false;
    }
    if (use_upload_batch && needs_mips_scaled_range &&
        !IsScaledResolveRangeResident(mips_guest_address,
                                      texture.GetGuestMipsSize(), 4)) {
      use_upload_batch = false;
    }
  }

  // Loading into the current command buffer while a draw requests its
  // textures ends the open render pass, which the draw has to reopen. A load
  // that needs nothing from the current command buffer is recorded instead for
  // a command buffer committed right before it, one per submission: nothing
  // earlier in it uses the texture, and the load reads only guest memory
  // copied now, not shared memory. A load writing the texture directly reads
  // the same copy, so it goes ahead too. Without an open pass, loading into the
  // current command buffer splits nothing, and the GPU can overlap the load
  // with the work around it.
  const uint64_t current_submission =
      command_processor_ ? command_processor_->GetCurrentSubmission() : 0;
  bool load_ahead = use_current_command_buffer && upload_batch_depth_ &&
                    command_processor_->HasActiveRenderEncoder() &&
                    !texture_resolution_scaled &&
                    metal_texture->used_submission_ != current_submission;
  for (uint32_t part = 0; part < 2 && load_ahead; ++part) {
    if ((part ? load_mips : load_base) && !snapshot_length[part]) {
      load_ahead = false;
    }
  }
  // A load of data the GPU wrote earlier in the command buffer ending an open
  // pass is done before the same pass in later frames instead. Loads of the
  // texture elsewhere in the frame, which end no pass, keep that: entries of
  // passes no longer reading it go once loaded before them for nothing. So do
  // those of a load repeated before any draw bound the texture; if the pass
  // itself writes the data, as a resolve in tile memory does, loading before it
  // doesn't help, and the texture isn't kept for such passes again. Until then
  // it is: a resolve can refresh a part of a texture that is up to date.
  const bool ends_pass = !load_ahead && use_current_command_buffer &&
                         command_processor_->HasActiveRenderEncoder() &&
                         ((load_base && !snapshot_length[0]) ||
                          (load_mips && !snapshot_length[1]));
  const bool repeated = !loading_pass_splitting_textures_ &&
                        metal_texture->loaded_before_pass_unused_;
  const bool pass_writes_data =
      ends_pass && (repeated || metal_texture->pass_writes_repeat_load_) &&
      ((load_base && command_processor_->OpenRenderPassWritesMemory(
                         base_guest_address, texture.GetGuestBaseSize())) ||
       (load_mips && command_processor_->OpenRenderPassWritesMemory(
                         mips_guest_address, texture.GetGuestMipsSize())));
  if (repeated) {
    metal_texture->loaded_before_pass_unused_ = false;
    metal_texture->pass_writes_repeat_load_ |= pass_writes_data;
    ErasePassSplittingTexture(metal_texture,
                              metal_texture->loaded_before_pass_draw_index_);
  }
  if (ends_pass && !pass_writes_data) {
    SetPassSplittingTexture(
        metal_texture, command_processor_->render_encoder_frame_draw_index());
  }
  if (load_ahead) {
    metal_texture->loads_ahead_generation_ = loads_ahead_generation_;
  } else {
    if (use_current_command_buffer) {
      metal_texture->used_submission_ = current_submission;
    } else if (metal_texture->loads_ahead_generation_ ==
               loads_ahead_generation_) {
      // A separate command buffer would run before the recorded load ahead.
      CommitLoadsAhead();
    }
  }

  ScopedAutoreleasePool autorelease_pool;
  MTL::CommandBuffer* cmd = nullptr;
  // The current command buffer first - it needs no extra buffer at all. The
  // batch next, so a draw's uploads share one. Only then a private one.
  if (use_current_command_buffer) {
    use_upload_batch = false;
    cmd = current_command_buffer;
  } else if (use_upload_batch) {
    cmd = EnsureUploadCommandBufferBatch();
    use_upload_batch = cmd != nullptr;
  }
  if (!cmd) {
    cmd = command_processor_->CreateAccountedCommandBuffer(
        MetalCommandProcessor::CommandBufferKind::kTextureUploadPrivate);
  }
  if (!cmd) {
    release_buffer_immediate(constants_buffer, constants_buffer_size);
    release_buffer_immediate(dest_buffer, size_t(dest_buffer_size));
    return false;
  }
  bool command_buffer_has_work = false;
  auto handle_upload_failure = [&](bool abort_batch) {
    if ((use_upload_batch || use_current_command_buffer) &&
        command_buffer_has_work) {
      release_buffer_after(cmd, constants_buffer, constants_buffer_size);
      release_buffer_after(cmd, dest_buffer, size_t(dest_buffer_size));
      if (use_upload_batch) {
        upload_batch_command_buffer_has_work_ = true;
        AbortUploadCommandBufferBatch();
      }
      return;
    }
    release_buffer_immediate(constants_buffer, constants_buffer_size);
    release_buffer_immediate(dest_buffer, size_t(dest_buffer_size));
    if (use_upload_batch && abort_batch) {
      AbortUploadCommandBufferBatch();
    } else if (!use_upload_batch && !use_current_command_buffer &&
               command_processor_) {
      // A private command buffer abandoned without a commit - its completion
      // handler will never run.
      command_processor_->DiscardAccountedCommandBuffer(
          cmd, MetalCommandProcessor::CommandBufferKind::kTextureUploadPrivate);
    }
  };

  // While a draw requests its textures, its loads are recorded and encoded
  // together when the request ends. A load writing the texture directly, or
  // one into the separate command buffers, is encoded at once, after the
  // recorded ones, so loads stay in order, unless it goes ahead.
  const bool defer_load =
      (use_current_command_buffer || use_upload_batch) && upload_batch_depth_ &&
      (!use_direct_raw || load_ahead) && !texture_resolution_scaled;
  LoadCommands commands;
  for (uint32_t part = 0; part < 2; ++part) {
    if ((part ? load_mips : load_base) &&
        texture.loaded_guest_data[part].load_done) {
      commands.done_flags.push_back(texture.loaded_guest_data[part].load_done);
    }
  }
  if (!texture_resolution_scaled) {
    for (uint32_t part = 0; part < 2; ++part) {
      if (!(part ? load_mips : load_base) || snapshot_length[part]) {
        continue;
      }
      // A final 16-byte fetch may extend past the part.
      commands.shared_memory_reads.emplace_back(
          part_guest_address[part], xe::align(part ? texture.GetGuestMipsSize()
                                                   : texture.GetGuestBaseSize(),
                                              UINT32_C(16)) +
                                        16);
    }
  }

  uint32_t guest_x_blocks_per_group_log2 =
      load_shader_info.GetGuestXBlocksPerGroupLog2();
  MTL::Size threads_per_group =
      MTL::Size::Make(UINT32_C(1) << kLoadGuestXThreadsPerGroupLog2,
                      UINT32_C(1) << kLoadGuestYBlocksPerGroupLog2, 1);

  bool scaled_mips_source_set_up = false;
  MTL::Buffer* source_buffer = nullptr;
  size_t source_buffer_offset = 0;
  size_t source_buffer_length = 0;

  size_t dispatch_index = 0;
  for (const StoredLevelHostLayout& stored_level : stored_levels) {
    SCOPE_profile_cpu_i("gpu", "MetalTextureCache::EncodeLoadDispatch");
    bool is_base_storage = stored_level.is_base;
    const texture_util::TextureGuestLayout::Level& level_guest_layout =
        is_base_storage ? guest_layout.base
                        : guest_layout.mips[stored_level.level];

    if (texture_resolution_scaled &&
        (is_base_storage || !scaled_mips_source_set_up)) {
      uint32_t guest_address =
          is_base_storage ? base_guest_address : mips_guest_address;
      uint32_t guest_size_unscaled = is_base_storage
                                         ? texture.GetGuestBaseSize()
                                         : texture.GetGuestMipsSize();
      if (!MakeScaledResolveRangeCurrent(guest_address, guest_size_unscaled,
                                         4) ||
          !GetCurrentScaledResolveBuffer(source_buffer, source_buffer_offset,
                                         source_buffer_length)) {
        handle_upload_failure(false);
        return false;
      }
      if (!is_base_storage) {
        scaled_mips_source_set_up = true;
      }
    }

    uint32_t level_guest_offset = 0;
    if (!texture_resolution_scaled) {
      const uint32_t part = is_base_storage ? 0 : 1;
      MTL::Buffer* part_source_buffer = shared_buffer;
      size_t part_source_offset = 0;
      if (snapshot_length[part]) {
        part_source_buffer = constants_buffer;
        part_source_offset = snapshot_offset[part];
      } else {
        level_guest_offset = part_guest_address[part];
      }
      source_buffer = part_source_buffer;
      source_buffer_offset = part_source_offset;
    }
    if (!is_base_storage) {
      uint32_t mip_offset = guest_layout.mip_offsets_bytes[stored_level.level];
      if (texture_resolution_scaled) {
        mip_offset *= texture_resolution_scale_area;
      }
      level_guest_offset += mip_offset;
    }
    // Use guest layout pitch (blocks) - new XeSL expects blocks for both tiled
    // and linear
    uint32_t guest_pitch_aligned =
        level_guest_layout.row_pitch_bytes / bytes_per_block;

    uint32_t size_blocks_x =
        (stored_level.width_texels + (block_width - 1)) / block_width;
    uint32_t size_blocks_y =
        (stored_level.height_texels + (block_height - 1)) / block_height;
    size_blocks_x *= texture_resolution_scale_x;
    size_blocks_y *= texture_resolution_scale_y;

    uint32_t group_count_x =
        (size_blocks_x +
         ((UINT32_C(1) << guest_x_blocks_per_group_log2) - 1)) >>
        guest_x_blocks_per_group_log2;
    uint32_t group_count_y =
        (size_blocks_y +
         ((UINT32_C(1) << kLoadGuestYBlocksPerGroupLog2) - 1)) >>
        kLoadGuestYBlocksPerGroupLog2;
    MTL::Size threadgroups = MTL::Size::Make(group_count_x, group_count_y,
                                             stored_level.depth_slices);

    for (uint32_t slice = 0; slice < array_size; ++slice) {
      MetalLoadConstants constants = {};
      constants.is_tiled_3d_endian_scale =
          uint32_t(key.tiled) | (uint32_t(is_3d_tiling) << 1) |
          (uint32_t(key.endianness) << 2) | (texture_resolution_scale_x << 4) |
          (texture_resolution_scale_y << 7);
      constants.guest_offset = level_guest_offset;
      if (!is_3d) {
        uint32_t slice_stride = level_guest_layout.array_slice_stride_bytes;
        if (texture_resolution_scaled) {
          slice_stride *= texture_resolution_scale_area;
        }
        constants.guest_offset += slice * slice_stride;
      }
      constants.guest_pitch_aligned = guest_pitch_aligned;
      constants.guest_z_stride_block_rows_aligned =
          level_guest_layout.z_slice_stride_block_rows;
      constants.size_blocks[0] = size_blocks_x;
      constants.size_blocks[1] = size_blocks_y;
      constants.size_blocks[2] = stored_level.depth_slices;
      constants.padding0 = 0;
      constants.host_offset = 0;
      constants.host_pitch = stored_level.row_pitch_bytes;
      constants.height_texels = stored_level.height_texels;

      uint8_t* constants_ptr =
          static_cast<uint8_t*>(constants_buffer->contents()) +
          dispatch_index * constants_size;
      std::memcpy(constants_ptr, &constants, sizeof(constants));

      LoadDispatch& dispatch = commands.dispatches.emplace_back();
      dispatch.pipeline = use_direct_raw ? direct_raw_pipeline : pipeline;
      dispatch.constants = constants_buffer;
      dispatch.constants_offset = dispatch_index * constants_size;
      dispatch.dest = use_direct_raw ? nullptr : dest_buffer;
      dispatch.dest_offset = use_direct_raw
                                 ? 0
                                 : stored_level.dest_offset_bytes +
                                       slice * stored_level.slice_size_bytes;
      dispatch.dest_texture = use_direct_raw ? direct_raw_view : nullptr;
      dispatch.source = source_buffer;
      dispatch.source_offset = source_buffer_offset;
      dispatch.threadgroups = threadgroups;
      dispatch.threads_per_group = threads_per_group;
      ++dispatch_index;
    }
  }

  // The end of a GPU upload: encodes the commands unless they are deferred,
  // the buffers are released once the command buffer completes, and a
  // standalone command buffer is committed.
  auto finish_gpu_upload = [&]() -> bool {
    commands.buffers.push_back(constants_buffer);
    if (dest_buffer) {
      commands.buffers.push_back(dest_buffer);
    }
    if (defer_load) {
      LoadCommands* deferred_commands = &loads_ahead_;
      if (!load_ahead) {
        DeferredLoads& deferred_loads =
            use_upload_batch ? deferred_batch_loads_ : deferred_loads_;
        if (deferred_loads.command_buffer != cmd) {
          FlushDeferredLoads(deferred_loads);
          cmd->retain();
          deferred_loads.command_buffer = cmd;
        }
        if (use_upload_batch) {
          upload_batch_command_buffer_has_work_ = true;
        }
        deferred_commands = &deferred_loads.commands;
      }
      LoadCommands& deferred = *deferred_commands;
      deferred.dispatches.insert(deferred.dispatches.end(),
                                 commands.dispatches.begin(),
                                 commands.dispatches.end());
      deferred.shared_memory_reads.insert(deferred.shared_memory_reads.end(),
                                          commands.shared_memory_reads.begin(),
                                          commands.shared_memory_reads.end());
      deferred.copies.insert(deferred.copies.end(), commands.copies.begin(),
                             commands.copies.end());
      deferred.buffers.insert(deferred.buffers.end(), commands.buffers.begin(),
                              commands.buffers.end());
      deferred.textures.insert(deferred.textures.end(),
                               commands.textures.begin(),
                               commands.textures.end());
      deferred.done_flags.insert(deferred.done_flags.end(),
                                 commands.done_flags.begin(),
                                 commands.done_flags.end());
      return true;
    }
    FlushDeferredLoads();
    bool encoded = EncodeLoadCommands(cmd, commands);
    if (use_upload_batch) {
      upload_batch_command_buffer_has_work_ = true;
    } else if (!use_current_command_buffer) {
      cmd->retain();
      cmd->addCompletedHandler(^(MTL::CommandBuffer* cb) {
        cb->release();
      });
      cmd->commit();
    }
    return encoded;
  };
  // Rather than end the open pass, write a new image inside it.
  if (use_current_command_buffer && !load_ahead && !texture_resolution_scaled &&
      load_base && !load_mips && !snapshot_length[0] &&
      stored_levels.size() == 1 && commands.dispatches.size() == 1 &&
      command_processor_->HasActiveRenderEncoder() &&
      LoadInRenderPass(*metal_texture, load_shader, commands.dispatches[0],
                       stored_levels[0].row_pitch_bytes,
                       stored_levels[0].slice_size_bytes, part_guest_address[0],
                       xe::align(texture.GetGuestBaseSize(), UINT32_C(16)) + 16,
                       commands)) {
    release_buffer_after(cmd, constants_buffer, constants_buffer_size);
    release_buffer_immediate(dest_buffer, size_t(dest_buffer_size));
    return true;
  }
  if (use_direct_raw) {
    direct_raw_view->retain();
    commands.textures.push_back(direct_raw_view);
    return finish_gpu_upload();
  }

  MTL::Texture* mtl_texture = metal_texture->metal_texture();
  uint32_t bytes_per_host_block = load_shader_info.bytes_per_host_block;

  // Computes the byte offset within dest_buffer for a given mip level & slice
  // (accounting for packed mip offsets when level >= level_packed).
  auto compute_slice_source_offset =
      [&](const StoredLevelHostLayout& stored_layout, uint32_t level,
          uint32_t slice, uint32_t packed_offset_blocks_x,
          uint32_t packed_offset_blocks_y, uint32_t packed_offset_z,
          size_t bytes_per_image) -> size_t {
    size_t offset = stored_layout.dest_offset_bytes +
                    slice * stored_layout.slice_size_bytes;
    if (level >= level_packed) {
      offset += packed_offset_z * bytes_per_image;
      if (host_block_compressed) {
        offset += (packed_offset_blocks_y * texture_resolution_scale_y) *
                  stored_layout.row_pitch_bytes;
        offset += (packed_offset_blocks_x * texture_resolution_scale_x) *
                  bytes_per_block;
      } else {
        offset += (packed_offset_blocks_y * block_height *
                   texture_resolution_scale_y) *
                  stored_layout.row_pitch_bytes;
        offset += (packed_offset_blocks_x * block_width *
                   texture_resolution_scale_x) *
                  bytes_per_host_block;
      }
    }
    return offset;
  };

  uint8_t* dest_data = nullptr;
  if (use_blit_upload) {
    mtl_texture->retain();
    commands.textures.push_back(mtl_texture);
  } else {
    CommitLoadsAhead();
    FlushDeferredLoads();
    if (!EncodeLoadCommands(cmd, commands)) {
      handle_upload_failure(true);
      return false;
    }
    command_processor_->CommitAndAwait(
        cmd, MetalCommandProcessor::GpuWaitReason::kTextureUpload);

    dest_data = static_cast<uint8_t*>(dest_buffer->contents());
    if (!dest_data) {
      release_buffer_immediate(constants_buffer, constants_buffer_size);
      release_buffer_immediate(dest_buffer, size_t(dest_buffer_size));
      return false;
    }
  }

  const uint32_t blit_alignment = 256;
  for (uint32_t level = level_first; level <= level_last; ++level) {
    uint32_t stored_level = std::min(level, level_packed);
    bool is_base_storage =
        stored_level == 0 && (level_packed != 0 || level == 0);
    const StoredLevelHostLayout* stored_layout =
        find_stored_level(is_base_storage, stored_level);
    if (!stored_layout) {
      continue;
    }

    uint32_t level_width_scaled =
        std::max(width >> level, uint32_t(1)) * texture_resolution_scale_x;
    uint32_t level_height_scaled =
        std::max(height >> level, uint32_t(1)) * texture_resolution_scale_y;
    uint32_t level_depth = std::max(depth >> level, uint32_t(1));

    uint32_t packed_offset_blocks_x = 0;
    uint32_t packed_offset_blocks_y = 0;
    uint32_t packed_offset_z = 0;
    if (level >= level_packed) {
      texture_util::GetPackedMipOffset(width, height, depth, key.format, level,
                                       packed_offset_blocks_x,
                                       packed_offset_blocks_y, packed_offset_z);
    }

    size_t bytes_per_image =
        size_t(stored_layout->row_pitch_bytes) * stored_layout->height_blocks;

    if (use_blit_upload) {
      uint32_t upload_blocks_x =
          xe::round_up(level_width_scaled, host_block_width) / host_block_width;
      uint32_t upload_row_count =
          xe::round_up(level_height_scaled, host_block_height) /
          host_block_height;
      uint32_t upload_row_bytes = upload_blocks_x * bytes_per_host_block;
      uint32_t blit_row_pitch = xe::align(upload_row_bytes, blit_alignment);
      size_t blit_bytes_per_image = size_t(blit_row_pitch) * upload_row_count;

      for (uint32_t slice = 0; slice < array_size; ++slice) {
        size_t source_offset_bytes = compute_slice_source_offset(
            *stored_layout, level, slice, packed_offset_blocks_x,
            packed_offset_blocks_y, packed_offset_z, bytes_per_image);

        // A buffer-to-texture copy needs its source offset aligned only to
        // the texel or compressed block size, which packed mip offsets are
        // (whole blocks into rows of whole blocks). Staging each row to a
        // 256-byte boundary cost a blit command per row.
        bool requires_staging =
            (source_offset_bytes % bytes_per_host_block) != 0;
        if (requires_staging) {
          SCOPE_profile_cpu_i("gpu", "MetalTextureCache::StagingRowCopy");
          size_t staging_size = blit_bytes_per_image * level_depth;
          MTL::Buffer* staging_buffer = acquire_buffer(staging_size);
          if (!staging_buffer) {
            for (MTL::Texture* commands_texture : commands.textures) {
              commands_texture->release();
            }
            for (MTL::Buffer* commands_buffer : commands.buffers) {
              release_buffer_immediate(commands_buffer, 0);
            }
            handle_upload_failure(true);
            return false;
          }
          commands.buffers.push_back(staging_buffer);

          for (uint32_t z = 0; z < level_depth; ++z) {
            size_t src_z_offset =
                source_offset_bytes + size_t(z) * bytes_per_image;
            size_t dst_z_offset = size_t(z) * blit_bytes_per_image;
            for (uint32_t y = 0; y < upload_row_count; ++y) {
              LoadCopy& copy = commands.copies.emplace_back();
              copy.source = dest_buffer;
              copy.source_offset =
                  src_z_offset + size_t(y) * stored_layout->row_pitch_bytes;
              copy.source_bytes_per_row = upload_row_bytes;
              copy.dest_texture = nullptr;
              copy.dest_buffer = staging_buffer;
              copy.dest_offset = dst_z_offset + size_t(y) * blit_row_pitch;
            }
          }

          LoadCopy& copy = commands.copies.emplace_back();
          copy.source = staging_buffer;
          copy.source_offset = 0;
          copy.source_bytes_per_row = blit_row_pitch;
          copy.source_bytes_per_image = blit_bytes_per_image;
          copy.size = MTL::Size::Make(level_width_scaled, level_height_scaled,
                                      level_depth);
          copy.dest_texture = mtl_texture;
          copy.dest_slice = is_3d ? 0 : slice;
          copy.dest_level = level;
          copy.dest_buffer = nullptr;
        } else {
          LoadCopy& copy = commands.copies.emplace_back();
          copy.source = dest_buffer;
          copy.source_offset = source_offset_bytes;
          copy.source_bytes_per_row = stored_layout->row_pitch_bytes;
          copy.source_bytes_per_image = bytes_per_image;
          copy.size = MTL::Size::Make(level_width_scaled, level_height_scaled,
                                      level_depth);
          copy.dest_texture = mtl_texture;
          copy.dest_slice = is_3d ? 0 : slice;
          copy.dest_level = level;
          copy.dest_buffer = nullptr;
        }
      }
    } else {
      uint32_t upload_width =
          host_block_compressed
              ? xe::round_up(level_width_scaled, host_block_width)
              : level_width_scaled;
      uint32_t upload_height =
          host_block_compressed
              ? xe::round_up(level_height_scaled, host_block_height)
              : level_height_scaled;

      for (uint32_t slice = 0; slice < array_size; ++slice) {
        const uint8_t* source_ptr =
            dest_data + compute_slice_source_offset(
                            *stored_layout, level, slice,
                            packed_offset_blocks_x, packed_offset_blocks_y,
                            packed_offset_z, bytes_per_image);

        if (dimension == xenos::DataDimension::k3D) {
          MTL::Region region = MTL::Region::Make3D(0, 0, 0, upload_width,
                                                   upload_height, level_depth);
          mtl_texture->replaceRegion(region, level, 0, source_ptr,
                                     stored_layout->row_pitch_bytes,
                                     bytes_per_image);
        } else {
          MTL::Region region =
              MTL::Region::Make2D(0, 0, upload_width, upload_height);
          mtl_texture->replaceRegion(region, level, slice, source_ptr,
                                     stored_layout->row_pitch_bytes, 0);
        }
      }
    }
  }

  if (use_blit_upload) {
    return finish_gpu_upload();
  }
  release_buffer_immediate(constants_buffer, constants_buffer_size);
  release_buffer_immediate(dest_buffer, size_t(dest_buffer_size));
  return true;
}

bool MetalTextureCache::Initialize() {
  SCOPE_profile_cpu_f("gpu");
  XE_SCOPED_AUTORELEASE_POOL("MetalTextureCache::Initialize");

  MTL::Device* device = command_processor_->GetMetalDevice();
  if (!device) {
    XELOGE(
        "Metal texture cache: Failed to get Metal device from command "
        "processor");
    return false;
  }
  refresh_fire_watch_handle_ = shared_memory().RegisterGlobalWatch(
      RefreshFireGlobalWatchCallbackThunk, this);
  supports_bc_texture_compression_ = device->supportsBCTextureCompression();
  if (!supports_bc_texture_compression_) {
    XELOGW(
        "Metal: BC texture compression not supported by this device; forcing "
        "BCn decompression");
  }
  if (::cvars::metal_texture_cache_use_private &&
      !::cvars::metal_texture_upload_via_blit) {
    XELOGW(
        "Metal texture cache: private textures requested but blit uploads "
        "disabled; forcing shared textures");
  }

  {
    std::lock_guard<std::mutex> lock(upload_buffer_pool_mutex_);
    upload_buffer_pool_ =
        std::make_shared<UploadBufferPool>(device, kUploadBufferPoolMaxBytes);
  }
  if (::cvars::metal_use_heaps) {
    size_t min_heap_bytes = std::max<int32_t>(0, ::cvars::metal_heap_min_bytes);
    texture_heap_pool_ = std::make_unique<MetalHeapPool>(
        device, GetCacheTextureStorageMode(), min_heap_bytes, "XeniaTex");
  }

  InitializeNorm16Selection(device);

  // Create null textures following existing factory pattern
  null_texture_2d_ = CreateNullTexture2D();
  null_texture_3d_ = CreateNullTexture3D();
  null_texture_cube_ = CreateNullTextureCube();
  if (null_texture_cube_) {
    null_texture_cube_array_ = null_texture_cube_->newTextureView(
        null_texture_cube_->pixelFormat(), MTL::TextureTypeCubeArray,
        NS::Range::Make(0, 1), NS::Range::Make(0, 6));
  }

  if (!null_texture_2d_ || !null_texture_3d_ || !null_texture_cube_ ||
      !null_texture_cube_array_) {
    XELOGE("Failed to create null textures");
    return false;
  }

  if (!InitializeLoadPipelines()) {
    XELOGE("Metal texture cache: Failed to initialize texture_load pipelines");
    return false;
  }

  XELOGD(
      "Metal texture cache: Initialized successfully (null textures + GPU "
      "texture_load pipelines)");

  return true;
}

bool MetalTextureCache::InitializeLoadPipelines() {
  MTL::Device* device = command_processor_->GetMetalDevice();
  if (!device) {
    return false;
  }

  struct LoadPipelineEntry {
    TextureCache::LoadShaderIndex index;
    const uint8_t* data;
    size_t size;
    const uint8_t* scaled_data;
    size_t scaled_size;
  };
#define XE_TEX_LOAD_PAIR(idx, base)                      \
  {TextureCache::idx, texture_load_##base##_cs_metallib, \
   sizeof(texture_load_##base##_cs_metallib),            \
   texture_load_##base##_scaled_cs_metallib,             \
   sizeof(texture_load_##base##_scaled_cs_metallib)}
#define XE_TEX_LOAD_ONLY(idx, base)                      \
  {TextureCache::idx, texture_load_##base##_cs_metallib, \
   sizeof(texture_load_##base##_cs_metallib), nullptr, 0}

  static const LoadPipelineEntry kLoadPipelines[] = {
      XE_TEX_LOAD_PAIR(kLoadShaderIndex8bpb, 8bpb),
      XE_TEX_LOAD_PAIR(kLoadShaderIndex16bpb, 16bpb),
      XE_TEX_LOAD_PAIR(kLoadShaderIndex32bpb, 32bpb),
      XE_TEX_LOAD_PAIR(kLoadShaderIndex64bpb, 64bpb),
      XE_TEX_LOAD_PAIR(kLoadShaderIndex128bpb, 128bpb),
      XE_TEX_LOAD_PAIR(kLoadShaderIndexR5G5B5A1ToB5G5R5A1, r5g5b5a1_b5g5r5a1),
      XE_TEX_LOAD_PAIR(kLoadShaderIndexR5G6B5ToB5G6R5, r5g6b5_b5g6r5),
      XE_TEX_LOAD_PAIR(kLoadShaderIndexR5G5B6ToB5G6R5WithRBGASwizzle,
                       r5g5b6_b5g6r5_swizzle_rbga),
      XE_TEX_LOAD_PAIR(kLoadShaderIndexR10G11B11ToRGBA16, r10g11b11_rgba16),
      XE_TEX_LOAD_PAIR(kLoadShaderIndexR10G11B11ToRGBA16SNorm,
                       r10g11b11_rgba16_snorm),
      XE_TEX_LOAD_PAIR(kLoadShaderIndexR11G11B10ToRGBA16, r11g11b10_rgba16),
      XE_TEX_LOAD_PAIR(kLoadShaderIndexR11G11B10ToRGBA16SNorm,
                       r11g11b10_rgba16_snorm),
      XE_TEX_LOAD_PAIR(kLoadShaderIndexR16UNormToFloat, r16_unorm_float),
      XE_TEX_LOAD_PAIR(kLoadShaderIndexR16SNormToFloat, r16_snorm_float),
      XE_TEX_LOAD_PAIR(kLoadShaderIndexRG16UNormToFloat, rg16_unorm_float),
      XE_TEX_LOAD_PAIR(kLoadShaderIndexRG16SNormToFloat, rg16_snorm_float),
      XE_TEX_LOAD_PAIR(kLoadShaderIndexRGBA16UNormToFloat, rgba16_unorm_float),
      XE_TEX_LOAD_PAIR(kLoadShaderIndexRGBA16SNormToFloat, rgba16_snorm_float),
      XE_TEX_LOAD_PAIR(kLoadShaderIndexRGBA4ToARGB4, r4g4b4a4_a4r4g4b4),
      XE_TEX_LOAD_ONLY(kLoadShaderIndexGBGR8ToGRGB8, gbgr8_grgb8),
      XE_TEX_LOAD_ONLY(kLoadShaderIndexGBGR8ToRGB8, gbgr8_rgb8),
      XE_TEX_LOAD_ONLY(kLoadShaderIndexBGRG8ToRGBG8, bgrg8_rgbg8),
      XE_TEX_LOAD_ONLY(kLoadShaderIndexBGRG8ToRGB8, bgrg8_rgb8),
      XE_TEX_LOAD_ONLY(kLoadShaderIndexDXT1ToRGBA8, dxt1_rgba8),
      XE_TEX_LOAD_ONLY(kLoadShaderIndexDXT3A, dxt3a),
      XE_TEX_LOAD_ONLY(kLoadShaderIndexDXT3AAs1111ToARGB4, dxt3aas1111_argb4),
      XE_TEX_LOAD_ONLY(kLoadShaderIndexDXT3ToRGBA8, dxt3_rgba8),
      XE_TEX_LOAD_ONLY(kLoadShaderIndexDXT5ToRGBA8, dxt5_rgba8),
      XE_TEX_LOAD_ONLY(kLoadShaderIndexDXT5AToR8, dxt5a_r8),
      XE_TEX_LOAD_ONLY(kLoadShaderIndexDXNToRG8, dxn_rg8),
      XE_TEX_LOAD_ONLY(kLoadShaderIndexCTX1, ctx1),
      XE_TEX_LOAD_PAIR(kLoadShaderIndexDepthUnorm, depth_unorm),
      XE_TEX_LOAD_PAIR(kLoadShaderIndexDepthFloat, depth_float),
  };
#undef XE_TEX_LOAD_PAIR
#undef XE_TEX_LOAD_ONLY

  for (const LoadPipelineEntry& entry : kLoadPipelines) {
    load_pipelines_[entry.index] = CreateComputePipelineFromEmbeddedLibrary(
        device, entry.data, entry.size, "texture_load");
    if (entry.scaled_data) {
      load_pipelines_scaled_[entry.index] =
          CreateComputePipelineFromEmbeddedLibrary(device, entry.scaled_data,
                                                   entry.scaled_size,
                                                   "texture_load_scaled");
    }
  }

  // The raw 32-bit/64-bit loaders write the guest words, which are the texels
  // of each host format in kDirectRawLoadFormats.
  load_direct_raw32_pipeline_ = CreateComputePipelineFromEmbeddedLibrary(
      device, texture_load_rgb10_direct_cs_metallib,
      sizeof(texture_load_rgb10_direct_cs_metallib), "texture_load_raw32");
  load_direct_raw64_pipeline_ = CreateComputePipelineFromEmbeddedLibrary(
      device, texture_load_f16_direct_cs_metallib,
      sizeof(texture_load_f16_direct_cs_metallib), "texture_load_raw64");

  static const struct {
    TextureCache::LoadShaderIndex index;
    const uint8_t* data;
    size_t size;
  } kLoadVertexFunctions[] = {
      {TextureCache::kLoadShaderIndex8bpb, texture_load_8bpb_vs_metallib,
       sizeof(texture_load_8bpb_vs_metallib)},
      {TextureCache::kLoadShaderIndex16bpb, texture_load_16bpb_vs_metallib,
       sizeof(texture_load_16bpb_vs_metallib)},
      {TextureCache::kLoadShaderIndex32bpb, texture_load_32bpb_vs_metallib,
       sizeof(texture_load_32bpb_vs_metallib)},
      {TextureCache::kLoadShaderIndex64bpb, texture_load_64bpb_vs_metallib,
       sizeof(texture_load_64bpb_vs_metallib)},
  };
  for (const auto& entry : kLoadVertexFunctions) {
    if (MTL::Library* library = CreateLibraryFromEmbeddedMetallib(
            device, entry.data, entry.size, "texture_load_vertex")) {
      load_vertex_functions_[entry.index] = library->newFunction(
          NS::String::string("entry_xe", NS::UTF8StringEncoding));
      library->release();
    }
  }

  // Require at least the common loaders.
  return load_pipelines_[TextureCache::kLoadShaderIndex32bpb] != nullptr &&
         load_pipelines_[TextureCache::kLoadShaderIndex16bpb] != nullptr &&
         load_pipelines_[TextureCache::kLoadShaderIndex8bpb] != nullptr;
}

void MetalTextureCache::InitializeNorm16Selection(MTL::Device* device) {
  r16_selection_.unsigned_uses_float =
      !SupportsPixelFormat(device, MTL::PixelFormatR16Unorm);
  r16_selection_.signed_uses_float =
      !SupportsPixelFormat(device, MTL::PixelFormatR16Snorm);

  rg16_selection_.unsigned_uses_float =
      !SupportsPixelFormat(device, MTL::PixelFormatRG16Unorm);
  rg16_selection_.signed_uses_float =
      !SupportsPixelFormat(device, MTL::PixelFormatRG16Snorm);

  rgba16_selection_.unsigned_uses_float =
      !SupportsPixelFormat(device, MTL::PixelFormatRGBA16Unorm);
  rgba16_selection_.signed_uses_float =
      !SupportsPixelFormat(device, MTL::PixelFormatRGBA16Snorm);
}

void MetalTextureCache::Shutdown() {
  SCOPE_profile_cpu_f("gpu");

  if (refresh_fire_watch_handle_) {
    shared_memory().UnregisterGlobalWatch(refresh_fire_watch_handle_);
    refresh_fire_watch_handle_ = nullptr;
  }
  AbortUploadCommandBufferBatch(false);

  ClearCache();
  resolve_refresh_storage_pool_.clear();
  resolve_refresh_storage_retired_.clear();

  for (size_t i = 0; i < kLoadShaderCount; ++i) {
    if (load_pipelines_[i]) {
      load_pipelines_[i]->release();
      load_pipelines_[i] = nullptr;
    }
    if (load_pipelines_scaled_[i]) {
      load_pipelines_scaled_[i]->release();
      load_pipelines_scaled_[i] = nullptr;
    }
  }
  if (load_direct_raw32_pipeline_) {
    load_direct_raw32_pipeline_->release();
    load_direct_raw32_pipeline_ = nullptr;
  }
  if (load_direct_raw64_pipeline_) {
    load_direct_raw64_pipeline_->release();
    load_direct_raw64_pipeline_ = nullptr;
  }
  for (MTL::Function*& function : load_vertex_functions_) {
    if (function) {
      function->release();
      function = nullptr;
    }
  }
  for (auto& pipeline : render_pass_load_pipelines_) {
    if (pipeline.second) {
      pipeline.second->release();
    }
  }
  render_pass_load_pipelines_.clear();
  // Follow existing shutdown pattern - explicit null checks and release
  if (null_texture_2d_) {
    null_texture_2d_->release();
    null_texture_2d_ = nullptr;
  }
  if (null_texture_3d_) {
    null_texture_3d_->release();
    null_texture_3d_ = nullptr;
  }
  if (null_texture_cube_array_) {
    null_texture_cube_array_->release();
    null_texture_cube_array_ = nullptr;
  }
  if (null_texture_cube_) {
    null_texture_cube_->release();
    null_texture_cube_ = nullptr;
  }

  {
    std::shared_ptr<UploadBufferPool> buffer_pool;
    {
      std::lock_guard<std::mutex> lock(upload_buffer_pool_mutex_);
      buffer_pool = std::move(upload_buffer_pool_);
    }
    if (buffer_pool) {
      buffer_pool->Shutdown();
    }
  }
  if (texture_heap_pool_) {
    texture_heap_pool_->Shutdown();
    texture_heap_pool_.reset();
  }

  XELOGD("Metal texture cache: Shutdown complete");
}

void MetalTextureCache::ClearScaledResolveBuffers() {
  for (auto& buffer : scaled_resolve_buffers_) {
    if (buffer.buffer) {
      buffer.buffer->release();
      buffer.buffer = nullptr;
    }
  }
  scaled_resolve_buffers_.clear();
  for (auto& retired : scaled_resolve_retired_buffers_) {
    if (retired.buffer) {
      retired.buffer->release();
      retired.buffer = nullptr;
    }
  }
  scaled_resolve_retired_buffers_.clear();
  scaled_resolve_retired_bytes_ = 0;
  scaled_resolve_current_buffer_index_ = size_t(-1);
  scaled_resolve_current_range_start_scaled_ = 0;
  scaled_resolve_current_range_length_scaled_ = 0;
}

void MetalTextureCache::BeginFrame() {
  TextureCache::BeginFrame();
  // It can be changed while the game runs. What was made with the last value
  // is made again.
  if (anisotropic_override_ != cvars::anisotropic_override) {
    anisotropic_override_ = cvars::anisotropic_override;
    for (SamplerParametersMemo& memo : sampler_parameters_memo_) {
      memo.valid = false;
    }
    OnGatherInputsChanged();
  }
}

void MetalTextureCache::CompletedSubmissionUpdated(
    uint64_t completed_submission_index) {
  SCOPE_profile_cpu_f("gpu");
  TextureCache::CompletedSubmissionUpdated(completed_submission_index);
  // In-pass loads can replace images every frame without ever acquiring
  // resolve storage. Release their old images once the last user has finished.
  std::erase_if(resolve_refresh_storage_retired_, [&](const auto& retired) {
    return retired.first <= completed_submission_index;
  });
  if (scaled_resolve_retired_buffers_.empty()) {
    return;
  }
  for (auto it = scaled_resolve_retired_buffers_.begin();
       it != scaled_resolve_retired_buffers_.end();) {
    if (it->submission_id <= completed_submission_index) {
      if (it->buffer) {
        it->buffer->release();
      }
      scaled_resolve_retired_bytes_ =
          scaled_resolve_retired_bytes_ > it->length_scaled
              ? (scaled_resolve_retired_bytes_ - it->length_scaled)
              : 0;
      it = scaled_resolve_retired_buffers_.erase(it);
    } else {
      ++it;
    }
  }
}

void MetalTextureCache::ClearCache() {
  SCOPE_profile_cpu_f("gpu");

  // Destroy backend textures while the derived cache (including the intrusive
  // resolve-refresh inventory and heap pool) is still alive.
  TextureCache::ClearCache();
  assert_null(resolve_refresh_first_);
  assert_null(resolve_refresh_last_);

  for (auto& sampler_pair : sampler_cache_) {
    if (sampler_pair.second) {
      sampler_pair.second->release();
    }
  }
  sampler_cache_.clear();
  OnGatherInputsChanged();
  ClearScaledResolveBuffers();

  XELOGD("Metal texture cache: Cache cleared");
}

MTL::PixelFormat MetalTextureCache::ConvertXenosFormat(
    xenos::TextureFormat format, xenos::Endian endian) {
  // Convert Xbox 360 texture formats to Metal pixel formats
  // This is a simplified mapping - the full implementation would handle all
  // Xbox 360 formats
  switch (format) {
    case xenos::TextureFormat::k_8_8_8_8:
      // Xbox 360 k_8_8_8_8 is stored as ARGB in big-endian. After k_8in32
      // endian swap on little-endian, the byte order is BGRA, and we swizzle
      // to RGBA for Metal.
      return MTL::PixelFormatRGBA8Unorm;
    case xenos::TextureFormat::k_1_5_5_5:
      return MTL::PixelFormatA1BGR5Unorm;
    case xenos::TextureFormat::k_5_6_5:
      return MTL::PixelFormatB5G6R5Unorm;
    case xenos::TextureFormat::k_8:
      return MTL::PixelFormatR8Unorm;
    case xenos::TextureFormat::k_8_8:
      return MTL::PixelFormatRG8Unorm;
    case xenos::TextureFormat::k_DXT1:
      return MTL::PixelFormatBC1_RGBA;
    case xenos::TextureFormat::k_DXT2_3:
      return MTL::PixelFormatBC2_RGBA;
    case xenos::TextureFormat::k_DXT4_5:
      return MTL::PixelFormatBC3_RGBA;
    case xenos::TextureFormat::k_16_16_16_16:
      return MTL::PixelFormatRGBA16Unorm;
    case xenos::TextureFormat::k_2_10_10_10:
      return MTL::PixelFormatRGB10A2Unorm;
    case xenos::TextureFormat::k_16_FLOAT:
      return MTL::PixelFormatR16Float;
    case xenos::TextureFormat::k_16_16_FLOAT:
      return MTL::PixelFormatRG16Float;
    case xenos::TextureFormat::k_16_16_16_16_FLOAT:
      return MTL::PixelFormatRGBA16Float;
    case xenos::TextureFormat::k_32_FLOAT:
      return MTL::PixelFormatR32Float;
    case xenos::TextureFormat::k_32_32_FLOAT:
      return MTL::PixelFormatRG32Float;
    case xenos::TextureFormat::k_32_32_32_32_FLOAT:
      return MTL::PixelFormatRGBA32Float;
    case xenos::TextureFormat::k_DXN:  // BC5
      return MTL::PixelFormatBC5_RGUnorm;
    default:
      // Don't log here - caller will log the error with more context
      return MTL::PixelFormatInvalid;
  }
}

MTL::Texture* MetalTextureCache::CreateCacheTexture(
    MTL::TextureType type, uint32_t width, uint32_t height, uint32_t depth,
    uint32_t array_length, MTL::PixelFormat format,
    MTL::TextureSwizzleChannels swizzle, uint32_t mip_levels,
    MTL::TextureUsage usage, const char* debug_label) {
  MTL::Device* device = command_processor_->GetMetalDevice();
  if (!device) {
    XELOGE(
        "Metal texture cache: Failed to get Metal device from command "
        "processor");
    return nullptr;
  }

  MTL::TextureDescriptor* descriptor = MTL::TextureDescriptor::alloc()->init();
  descriptor->setTextureType(type);
  descriptor->setPixelFormat(format);
  descriptor->setWidth(width);
  descriptor->setHeight(std::max(height, 1u));
  descriptor->setDepth(std::max(depth, 1u));
  descriptor->setArrayLength(std::max(array_length, 1u));
  descriptor->setMipmapLevelCount(mip_levels);
  descriptor->setUsage(usage);
  descriptor->setStorageMode(GetCacheTextureStorageMode());
  descriptor->setSwizzle(swizzle);

  if (!ValidateTextureDescriptorBeforeCreation(descriptor)) {
    XELOGE(
        "Metal texture cache: Rejecting {} texture descriptor {}x{}x{} "
        "(arr {}, format {}, mips {}, type {}, usage {}, storage {})",
        debug_label, width, height, depth, array_length,
        static_cast<uint32_t>(format), mip_levels, static_cast<uint32_t>(type),
        static_cast<uint32_t>(usage),
        static_cast<uint32_t>(descriptor->storageMode()));
    descriptor->release();
    return nullptr;
  }

  MTL::Texture* texture = nullptr;
  if (texture_heap_pool_ &&
      descriptor->storageMode() == MTL::StorageModePrivate) {
    texture = texture_heap_pool_->CreateTexture(descriptor);
  }
  if (!texture) {
    texture = device->newTexture(descriptor);
  }
  const MTL::StorageMode storage_mode = descriptor->storageMode();
  descriptor->release();

  if (!texture) {
    XELOGE(
        "Metal texture cache: Failed to create {} texture {}x{}x{} (arr {}, "
        "format {}, mips {}, type {}, usage {}, storage {})",
        debug_label, width, height, depth, array_length,
        static_cast<uint32_t>(format), mip_levels, static_cast<uint32_t>(type),
        static_cast<uint32_t>(usage), static_cast<uint32_t>(storage_mode));
  }
  return texture;
}

MTL::Texture* MetalTextureCache::CreateTexture2D(
    uint32_t width, uint32_t height, uint32_t array_length,
    MTL::PixelFormat format, MTL::TextureSwizzleChannels swizzle,
    uint32_t mip_levels, bool shader_write, bool pixel_format_view) {
  // Always create 2D array textures (even with a single layer) so that the
  // Metal texture type matches the shader expectation of texture2d_array,
  // mirroring the D3D12 backend which uses TEXTURE2DARRAY SRVs for 1D/2D
  // textures.
  MTL::TextureUsage usage = MTL::TextureUsageShaderRead;
  if (pixel_format_view || shader_write) {
    usage |= MTL::TextureUsagePixelFormatView;
  }
  if (shader_write) {
    usage |= MTL::TextureUsageShaderWrite;
  }
  return CreateCacheTexture(MTL::TextureType2DArray, width, height, 1,
                            std::max(array_length, 1u), format, swizzle,
                            mip_levels, usage, "2D array");
}

MTL::Texture* MetalTextureCache::CreateTexture3D(
    uint32_t width, uint32_t height, uint32_t depth, MTL::PixelFormat format,
    MTL::TextureSwizzleChannels swizzle, uint32_t mip_levels) {
  return CreateCacheTexture(
      MTL::TextureType3D, width, height, std::max(depth, 1u), 1, format,
      swizzle, mip_levels,
      MTL::TextureUsageShaderRead | MTL::TextureUsagePixelFormatView, "3D");
}

MTL::Texture* MetalTextureCache::CreateTextureCube(
    uint32_t width, MTL::PixelFormat format,
    MTL::TextureSwizzleChannels swizzle, uint32_t mip_levels,
    uint32_t cube_count) {
  // Use cube for single-cube textures to match non-array cube bindings in the
  // translated shaders, and cube-array only when multiple cubes are present.
  return CreateCacheTexture(
      cube_count > 1 ? MTL::TextureTypeCubeArray : MTL::TextureTypeCube, width,
      width, 1, std::max(cube_count, 1u), format, swizzle, mip_levels,
      MTL::TextureUsageShaderRead | MTL::TextureUsagePixelFormatView, "Cube");
}

MTL::Texture* MetalTextureCache::CreateNullTexture(MTL::TextureType type,
                                                   const char* debug_label) {
  SCOPE_profile_cpu_f("gpu");
  MTL::Device* device = command_processor_->GetMetalDevice();
  if (!device) {
    XELOGE(
        "Metal texture cache: Failed to get Metal device for null {} texture",
        debug_label);
    return nullptr;
  }

  MTL::TextureDescriptor* descriptor = MTL::TextureDescriptor::alloc()->init();
  descriptor->setTextureType(type);
  descriptor->setPixelFormat(MTL::PixelFormatRGBA8Unorm);
  descriptor->setWidth(1);
  descriptor->setHeight(1);
  descriptor->setDepth(1);
  descriptor->setArrayLength(1);
  descriptor->setUsage(MTL::TextureUsageShaderRead |
                       MTL::TextureUsagePixelFormatView);
  descriptor->setStorageMode(MTL::StorageModeShared);

  MTL::Texture* texture = device->newTexture(descriptor);
  descriptor->release();

  if (!texture) {
    XELOGE("Failed to create null {} texture", debug_label);
    return nullptr;
  }

  const uint32_t default_color = 0xFF000000;
  if (type == MTL::TextureType3D) {
    texture->replaceRegion(MTL::Region::Make3D(0, 0, 0, 1, 1, 1), 0, 0,
                           &default_color, 4, 4);
  } else if (type == MTL::TextureTypeCube) {
    MTL::Region region = MTL::Region::Make2D(0, 0, 1, 1);
    for (uint32_t face = 0; face < 6; ++face) {
      texture->replaceRegion(region, 0, face, &default_color, 4, 0);
    }
  } else {
    texture->replaceRegion(MTL::Region::Make2D(0, 0, 1, 1), 0, &default_color,
                           4);
  }
  return texture;
}

MTL::Texture* MetalTextureCache::CreateNullTexture2D() {
  return CreateNullTexture(MTL::TextureType2DArray, "2D");
}

MTL::Texture* MetalTextureCache::CreateNullTexture3D() {
  return CreateNullTexture(MTL::TextureType3D, "3D");
}

MTL::Texture* MetalTextureCache::CreateNullTextureCube() {
  return CreateNullTexture(MTL::TextureTypeCube, "cube");
}

// RequestTextures override - integrates with standard texture binding pipeline
void MetalTextureCache::RequestTextures(uint32_t used_texture_mask) {
  SCOPE_profile_cpu_f("gpu");

  BeginUploadCommandBufferBatch();

  // Call base class implementation first
  TextureCache::RequestTextures(used_texture_mask);

  EndUploadCommandBufferBatch();

  // Intentionally no Metal-specific per-fetch logging here - invalid fetch
  // constants are already reported by the shared TextureCache logic.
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
  BeginUploadCommandBufferBatch();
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
  EndUploadCommandBufferBatch();
}

MTL::Texture* MetalTextureCache::GetTextureForBinding(
    uint32_t fetch_constant, xenos::FetchOpDimension dimension, bool is_signed,
    bool cube_as_array) {
  static std::array<bool, 32> logged_missing_binding{};
  static std::array<bool, 32> logged_missing_texture{};

  auto get_null_texture_for_dimension = [&]() -> MTL::Texture* {
    switch (dimension) {
      case xenos::FetchOpDimension::k1D:
      case xenos::FetchOpDimension::k2D:
        return null_texture_2d_;
      case xenos::FetchOpDimension::k3DOrStacked:
        return null_texture_3d_;
      case xenos::FetchOpDimension::kCube:
        return GetNullTextureCube(cube_as_array);
      default:
        return null_texture_2d_;
    }
  };

  const TextureBinding* binding = GetValidTextureBinding(fetch_constant);
  if (!binding) {
    if (fetch_constant < logged_missing_binding.size() &&
        !logged_missing_binding[fetch_constant]) {
      xenos::xe_gpu_texture_fetch_t fetch =
          register_file().GetTextureFetch(fetch_constant);
      TextureKey decoded_key;
      uint8_t swizzled_signs = 0;
      BindingInfoFromFetchConstant(fetch, decoded_key, &swizzled_signs);
      XELOGW(
          "GetTextureForBinding: No valid binding for fetch {} (type={}, "
          "format={}, swizzle=0x{:08X}, dwords={:08X} {:08X} {:08X} {:08X} "
          "{:08X} {:08X})",
          fetch_constant, uint32_t(fetch.type), uint32_t(fetch.format),
          fetch.swizzle, fetch.dword_0, fetch.dword_1, fetch.dword_2,
          fetch.dword_3, fetch.dword_4, fetch.dword_5);
      if (decoded_key.is_valid) {
        const char* format_name = FormatInfo::GetName(decoded_key.format);
        XELOGW(
            "GetTextureForBinding: Decoded fetch {} -> format={} ({}), "
            "size={}x{}x{}, pitch={}, mips={}, tiled={}, packed_mips={}, "
            "endian={}, swizzled_signs=0x{:02X}",
            fetch_constant, uint32_t(decoded_key.format), format_name,
            decoded_key.GetWidth(), decoded_key.GetHeight(),
            decoded_key.GetDepthOrArraySize(), decoded_key.pitch,
            decoded_key.mip_max_level + 1, decoded_key.tiled ? 1 : 0,
            decoded_key.packed_mips ? 1 : 0, uint32_t(decoded_key.endianness),
            swizzled_signs);
      }
      logged_missing_binding[fetch_constant] = true;
    }
    return get_null_texture_for_dimension();
  }

  if (!AreDimensionsCompatible(dimension, binding->key.dimension)) {
    return get_null_texture_for_dimension();
  }

  Texture* texture = nullptr;
  if (is_signed) {
    bool needs_signed_components =
        texture_util::IsAnySignSigned(binding->swizzled_signs);
    if (needs_signed_components &&
        IsSignedVersionSeparateForFormat(binding->key)) {
      texture =
          binding->texture_signed ? binding->texture_signed : binding->texture;
    } else {
      texture = binding->texture;
    }
  } else {
    bool has_unsigned_components =
        texture_util::IsAnySignNotSigned(binding->swizzled_signs);
    if (has_unsigned_components) {
      texture = binding->texture;
    } else if (!has_unsigned_components && binding->texture_signed != nullptr) {
      texture = binding->texture_signed;
    } else {
      texture = binding->texture;
    }
  }

  if (!texture) {
    if (fetch_constant < logged_missing_texture.size() &&
        !logged_missing_texture[fetch_constant]) {
      XELOGW("GetTextureForBinding: No texture object for fetch {}",
             fetch_constant);
      logged_missing_texture[fetch_constant] = true;
    }
    return get_null_texture_for_dimension();
  }

  texture->MarkAsUsed();
  auto* metal_texture = static_cast<MetalTexture*>(texture);
  metal_texture->used_submission_ = command_processor_->GetCurrentSubmission();
  metal_texture->loaded_before_pass_unused_ = false;
  MTL::Texture* result = nullptr;
  const bool use_3d_as_2d =
      binding->key.dimension == xenos::DataDimension::k3D &&
      (dimension == xenos::FetchOpDimension::k1D ||
       dimension == xenos::FetchOpDimension::k2D);
  if (metal_texture) {
    if (use_3d_as_2d) {
      result = metal_texture->GetOrCreate3DAs2DView(binding->host_swizzle,
                                                    dimension, is_signed);
      if (!result) {
        return get_null_texture_for_dimension();
      }
    } else {
      result = metal_texture->GetOrCreateView(binding->host_swizzle, dimension,
                                              is_signed, cube_as_array);
    }
  }
  return result ? result : get_null_texture_for_dimension();
}

MTL::Texture* MetalTextureCache::RequestSwapTexture(
    uint32_t& width_scaled_out, uint32_t& height_scaled_out,
    xenos::TextureFormat& format_out) {
  SCOPE_profile_cpu_f("gpu");
  static bool logged_valid = false;
  static bool logged_invalid = false;
  enum class SwapFailure : uint8_t {
    kCreateTexture = 0,
    kView = 1,
    kLoad = 2,
    kScaledResolve = 3,
    kInvalidPixelFormat = 4,
    kUnsupportedPixelFormat = 5,
    kMissingLoadShader = 6,
    kMissingPipeline = 7,
  };
  auto log_swap_failure_once =
      [&](SwapFailure reason, const TextureKey& log_key, const char* detail) {
        static std::unordered_set<uint64_t> logged_failures;
        uint64_t tag = (uint64_t(reason) << 56) |
                       (uint64_t(log_key.format) << 48) |
                       (uint64_t(log_key.dimension) << 40) |
                       (uint64_t(log_key.scaled_resolve) << 39) |
                       (uint64_t(log_key.endianness) << 37) |
                       (uint64_t(log_key.signed_separate) << 36);
        if (!logged_failures.insert(tag).second) {
          return;
        }
        XELOGW("MetalSwap: request failed: {}", detail);
        XELOGW(
            "MetalSwap: base=0x{:X} mip=0x{:X} {}x{} pitch={} mip_levels={} "
            "format={} dim={} scaled={} endian={} signed={}",
            log_key.base_page << 12, log_key.mip_page << 12, log_key.GetWidth(),
            log_key.GetHeight(), log_key.pitch, log_key.mip_max_level + 1,
            static_cast<uint32_t>(log_key.format),
            static_cast<uint32_t>(log_key.dimension),
            log_key.scaled_resolve ? 1 : 0,
            static_cast<uint32_t>(log_key.endianness),
            log_key.signed_separate ? 1 : 0);
      };

  const auto& regs = register_file();
  xenos::xe_gpu_texture_fetch_t fetch = regs.GetTextureFetch(0);
  TextureKey key;
  BindingInfoFromFetchConstant(fetch, key, nullptr);
  if (!key.is_valid || key.base_page == 0 ||
      key.dimension != xenos::DataDimension::k2DOrStacked) {
    if (!logged_invalid) {
      XELOGW("MetalSwap: fetch0 invalid (valid={}, base_page=0x{:X}, dim={})",
             key.is_valid ? 1 : 0, key.base_page,
             static_cast<uint32_t>(key.dimension));
      logged_invalid = true;
    }
    return nullptr;
  }

  auto* texture = static_cast<MetalTexture*>(FindOrCreateTexture(key));
  if (!texture) {
    log_swap_failure_once(SwapFailure::kCreateTexture, key,
                          "failed to create swap texture");
    return nullptr;
  }

  uint32_t host_swizzle =
      GuestToHostSwizzle(fetch.swizzle, GetHostFormatSwizzle(key));
  MTL::Texture* view = texture->GetOrCreateView(
      host_swizzle, xenos::FetchOpDimension::k2D, false);
  if (!view) {
    log_swap_failure_once(SwapFailure::kView, key,
                          "failed to create swap texture view");
    return nullptr;
  }

  if (!LoadTextureData(*texture)) {
    bool logged_reason = false;
    if (key.scaled_resolve && !IsScaledResolveSupportedForFormat(key)) {
      log_swap_failure_once(SwapFailure::kScaledResolve, key,
                            "scaled resolve not supported");
      logged_reason = true;
    }
    MTL::PixelFormat pixel_format = GetPixelFormatForKey(key);
    if (pixel_format == MTL::PixelFormatInvalid) {
      log_swap_failure_once(SwapFailure::kInvalidPixelFormat, key,
                            "invalid Metal pixel format");
      logged_reason = true;
    }
    MTL::Device* device =
        command_processor_ ? command_processor_->GetMetalDevice() : nullptr;
    if (device && !SupportsPixelFormat(device, pixel_format)) {
      log_swap_failure_once(SwapFailure::kUnsupportedPixelFormat, key,
                            "unsupported Metal pixel format");
      logged_reason = true;
    }
    TextureCache::LoadShaderIndex load_shader = GetLoadShaderIndexForKey(key);
    if (load_shader == TextureCache::kLoadShaderIndexUnknown) {
      log_swap_failure_once(SwapFailure::kMissingLoadShader, key,
                            "missing load shader");
      logged_reason = true;
    } else {
      MTL::ComputePipelineState* load_pipeline =
          key.scaled_resolve
              ? load_pipelines_scaled_[static_cast<size_t>(load_shader)]
              : load_pipelines_[static_cast<size_t>(load_shader)];
      if (!load_pipeline) {
        log_swap_failure_once(SwapFailure::kMissingPipeline, key,
                              "missing load pipeline");
        logged_reason = true;
      }
    }
    if (!logged_reason) {
      log_swap_failure_once(SwapFailure::kLoad, key, "LoadTextureData failed");
    }
    return nullptr;
  }

  texture->MarkAsUsed();
  static_cast<MetalTexture*>(texture)->used_submission_ =
      command_processor_->GetCurrentSubmission();
  key = texture->key();
  width_scaled_out =
      key.GetWidth() * (key.scaled_resolve ? draw_resolution_scale_x() : 1);
  height_scaled_out =
      key.GetHeight() * (key.scaled_resolve ? draw_resolution_scale_y() : 1);
  format_out = key.format;
  if (!logged_valid) {
    logged_valid = true;
  }
  return view;
}

// Normalize clamp modes to values Metal supports.
static xenos::ClampMode NormalizeClampModeStatic(xenos::ClampMode clamp_mode) {
  if (clamp_mode == xenos::ClampMode::kClampToHalfway) {
    return xenos::ClampMode::kClampToEdge;
  }
  if (clamp_mode == xenos::ClampMode::kMirrorClampToHalfway ||
      clamp_mode == xenos::ClampMode::kMirrorClampToBorder) {
    return xenos::ClampMode::kMirrorClampToEdge;
  }
  return clamp_mode;
}

// Shared helper: build SamplerParameters from fetch constant + filter
// overrides.
static MetalTextureCache::SamplerParameters BuildSamplerParametersFromFetch(
    const RegisterFile& regs, uint32_t fetch_constant,
    xenos::TextureFilter req_mag_filter, xenos::TextureFilter req_min_filter,
    xenos::TextureFilter req_mip_filter, xenos::AnisoFilter req_aniso_filter,
    int32_t anisotropic_override) {
  xenos::xe_gpu_texture_fetch_t fetch = regs.GetTextureFetch(fetch_constant);

  MetalTextureCache::SamplerParameters parameters;

  xenos::ClampMode fetch_clamp_x, fetch_clamp_y, fetch_clamp_z;
  texture_util::GetClampModesForDimension(fetch, fetch_clamp_x, fetch_clamp_y,
                                          fetch_clamp_z);
  parameters.clamp_x = NormalizeClampModeStatic(fetch_clamp_x);
  parameters.clamp_y = NormalizeClampModeStatic(fetch_clamp_y);
  parameters.clamp_z = NormalizeClampModeStatic(fetch_clamp_z);

  if (xenos::ClampModeUsesBorder(parameters.clamp_x) ||
      xenos::ClampModeUsesBorder(parameters.clamp_y) ||
      xenos::ClampModeUsesBorder(parameters.clamp_z)) {
    parameters.border_color = fetch.border_color;
    parameters.force_bc_w_to_max = fetch.force_bc_w_to_max;
  } else {
    parameters.border_color = xenos::BorderColor::k_ABGR_Black;
  }

  uint32_t base_page, mip_min_level, mip_max_level;
  texture_util::GetSubresourcesFromFetchConstant(
      fetch, nullptr, nullptr, nullptr, &base_page, nullptr, &mip_min_level,
      &mip_max_level);

  xenos::TextureFilter mag_filter =
      req_mag_filter == xenos::TextureFilter::kUseFetchConst ? fetch.mag_filter
                                                             : req_mag_filter;
  xenos::TextureFilter min_filter =
      req_min_filter == xenos::TextureFilter::kUseFetchConst ? fetch.min_filter
                                                             : req_min_filter;
  xenos::TextureFilter mip_filter =
      req_mip_filter == xenos::TextureFilter::kUseFetchConst ? fetch.mip_filter
                                                             : req_mip_filter;

  parameters.mip_base_map =
      mip_filter == xenos::TextureFilter::kBaseMap ? 1 : 0;

  // The base map is level 0 whenever a base page is present.
  if (parameters.mip_base_map && base_page != 0) {
    mip_min_level = 0;
  }
  parameters.mip_min_level = mip_min_level;

  xenos::AnisoFilter aniso_filter =
      req_aniso_filter == xenos::AnisoFilter::kUseFetchConst
          ? fetch.aniso_filter
          : req_aniso_filter;
  // Apply anisotropic override, but only for mipmapped textures that are
  // already using bilinear/trilinear filtering.
  if (anisotropic_override > -1 && anisotropic_override < 6 &&
      mip_max_level > mip_min_level &&
      mag_filter == xenos::TextureFilter::kLinear &&
      min_filter == xenos::TextureFilter::kLinear &&
      (mip_filter == xenos::TextureFilter::kPoint ||
       mip_filter == xenos::TextureFilter::kLinear)) {
    aniso_filter = xenos::AnisoFilter(anisotropic_override);
  }
  aniso_filter = std::min(aniso_filter, xenos::AnisoFilter::kMax_16_1);
  parameters.aniso_filter = aniso_filter;

  if (aniso_filter != xenos::AnisoFilter::kDisabled) {
    parameters.mag_linear = 1;
    parameters.min_linear = 1;
    // Metal supports mip filtering independently of anisotropy.
    parameters.mip_linear = mip_filter == xenos::TextureFilter::kLinear;
  } else {
    parameters.mag_linear = mag_filter == xenos::TextureFilter::kLinear;
    parameters.min_linear = min_filter == xenos::TextureFilter::kLinear;
    parameters.mip_linear = mip_filter == xenos::TextureFilter::kLinear;
  }

  return parameters;
}

MetalTextureCache::SamplerParameters MetalTextureCache::GetSamplerParameters(
    const SpirvShader::SamplerBinding& binding) const {
  SCOPE_profile_cpu_f("gpu");
  SamplerParametersMemo& memo =
      sampler_parameters_memo_[binding.fetch_constant];
  const uint32_t* fetch_words =
      &register_file().values[XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 +
                              binding.fetch_constant * 6];
  const uint32_t filters = uint32_t(binding.mag_filter) |
                           (uint32_t(binding.min_filter) << 8) |
                           (uint32_t(binding.mip_filter) << 16) |
                           (uint32_t(binding.aniso_filter) << 24);
  if (memo.valid && memo.filters == filters &&
      !std::memcmp(&memo.fetch, fetch_words, sizeof(memo.fetch))) {
    return memo.parameters;
  }
  std::memcpy(&memo.fetch, fetch_words, sizeof(memo.fetch));
  memo.filters = filters;
  memo.parameters = BuildSamplerParametersFromFetch(
      register_file(), binding.fetch_constant, binding.mag_filter,
      binding.min_filter, binding.mip_filter, binding.aniso_filter,
      anisotropic_override_);
  memo.valid = true;
  return memo.parameters;
}

MTL::SamplerState* MetalTextureCache::GetOrCreateSampler(
    SamplerParameters parameters) {
  auto it = sampler_cache_.find(parameters.value);
  if (it != sampler_cache_.end()) {
    return it->second;
  }

  MTL::SamplerDescriptor* desc = MTL::SamplerDescriptor::alloc()->init();
  if (!desc) {
    XELOGE("Failed to allocate Metal sampler descriptor");
    return nullptr;
  }

  auto convert_clamp = [](xenos::ClampMode mode) {
    switch (mode) {
      case xenos::ClampMode::kRepeat:
        return MTL::SamplerAddressModeRepeat;
      case xenos::ClampMode::kMirroredRepeat:
        return MTL::SamplerAddressModeMirrorRepeat;
      case xenos::ClampMode::kClampToEdge:
        return MTL::SamplerAddressModeClampToEdge;
      case xenos::ClampMode::kMirrorClampToEdge:
        return MTL::SamplerAddressModeMirrorClampToEdge;
      case xenos::ClampMode::kClampToBorder:
        return MTL::SamplerAddressModeClampToBorderColor;
      default:
        return MTL::SamplerAddressModeClampToEdge;
    }
  };

  if (parameters.aniso_filter != xenos::AnisoFilter::kDisabled) {
    desc->setMinFilter(MTL::SamplerMinMagFilterLinear);
    desc->setMagFilter(MTL::SamplerMinMagFilterLinear);
    desc->setMipFilter(parameters.mip_linear ? MTL::SamplerMipFilterLinear
                                             : MTL::SamplerMipFilterNearest);
    desc->setMaxAnisotropy(1u << (uint32_t(parameters.aniso_filter) - 1));
  } else {
    desc->setMinFilter(parameters.min_linear ? MTL::SamplerMinMagFilterLinear
                                             : MTL::SamplerMinMagFilterNearest);
    desc->setMagFilter(parameters.mag_linear ? MTL::SamplerMinMagFilterLinear
                                             : MTL::SamplerMinMagFilterNearest);
    desc->setMipFilter(parameters.mip_linear ? MTL::SamplerMipFilterLinear
                                             : MTL::SamplerMipFilterNearest);
    desc->setMaxAnisotropy(1);
  }

  desc->setSAddressMode(convert_clamp(xenos::ClampMode(parameters.clamp_x)));
  desc->setTAddressMode(convert_clamp(xenos::ClampMode(parameters.clamp_y)));
  desc->setRAddressMode(convert_clamp(xenos::ClampMode(parameters.clamp_z)));

  switch (parameters.border_color) {
    case xenos::BorderColor::k_ABGR_White:
      desc->setBorderColor(MTL::SamplerBorderColorOpaqueWhite);
      break;
    default:
      // Metal has three fixed border colors only. k_ABGR_Black is exact. The
      // two YCbCr blacks (0.5 in the chroma channels on Direct3D 12 and on
      // Vulkan with custom border colors) are not representable: like Vulkan
      // without custom border colors, use black with the right alpha.
      // TODO(xenios-jp): YCbCr border colors need the border applied in the
      // shader.
      desc->setBorderColor(parameters.force_bc_w_to_max
                               ? MTL::SamplerBorderColorOpaqueBlack
                               : MTL::SamplerBorderColorTransparentBlack);
      break;
  }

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

  MTL::SamplerState* sampler_state =
      command_processor_->GetMetalDevice()->newSamplerState(desc);
  desc->release();

  if (!sampler_state) {
    XELOGE("Failed to create Metal sampler state");
    return nullptr;
  }

  sampler_cache_.emplace(parameters.value, sampler_state);
  // A failed creation above is tried again on the next lookup.
  OnGatherInputsChanged();
  return sampler_state;
}

xenos::ClampMode MetalTextureCache::NormalizeClampMode(
    xenos::ClampMode clamp_mode) const {
  return NormalizeClampModeStatic(clamp_mode);
}

// GetHostFormatSwizzle implementation
uint32_t MetalTextureCache::GetHostFormatSwizzle(TextureKey key) const {
  switch (key.format) {
    case xenos::TextureFormat::k_8:
    case xenos::TextureFormat::k_8_A:
    case xenos::TextureFormat::k_8_B:
    case xenos::TextureFormat::k_DXT3A:
    case xenos::TextureFormat::k_DXT5A:
    case xenos::TextureFormat::k_16:
    case xenos::TextureFormat::k_16_EXPAND:
    case xenos::TextureFormat::k_16_FLOAT:
    case xenos::TextureFormat::k_24_8:
    case xenos::TextureFormat::k_24_8_FLOAT:
    case xenos::TextureFormat::k_32_FLOAT:
      return xenos::XE_GPU_TEXTURE_SWIZZLE_RRRR;

    case xenos::TextureFormat::k_8_8:
    case xenos::TextureFormat::k_16_16:
    case xenos::TextureFormat::k_16_16_EXPAND:
    case xenos::TextureFormat::k_16_16_FLOAT:
    case xenos::TextureFormat::k_DXN:
    case xenos::TextureFormat::k_32_32_FLOAT:
      return xenos::XE_GPU_TEXTURE_SWIZZLE_RGGG;

    case xenos::TextureFormat::k_5_6_5:
    case xenos::TextureFormat::k_10_11_11:
    case xenos::TextureFormat::k_11_11_10:
      return xenos::XE_GPU_TEXTURE_SWIZZLE_RGBB;

    case xenos::TextureFormat::k_6_5_5:
      // The load shader places guest green in host blue and guest blue in
      // host green.
      return XE_GPU_MAKE_TEXTURE_SWIZZLE(R, B, G, G);

    case xenos::TextureFormat::k_4_4_4_4:
    case xenos::TextureFormat::k_DXT3A_AS_1_1_1_1:
      // The ARGB4 load shaders output the layout Vulkan pairs with
      // VK_FORMAT_B4G4R4A4_UNORM_PACK16; ABGR4Unorm is
      // VK_FORMAT_R4G4B4A4_UNORM_PACK16, so red and blue arrive exchanged.
      // MoltenVK exposes the former on ABGR4Unorm with this same swizzle.
      return XE_GPU_MAKE_TEXTURE_SWIZZLE(B, G, R, A);

    case xenos::TextureFormat::k_8_8_8_8:
    case xenos::TextureFormat::k_8_8_8_8_A:
    case xenos::TextureFormat::k_2_10_10_10:
      // Stored as BGRA after endian swap; CPU path swaps to RGBA8.
      return xenos::XE_GPU_TEXTURE_SWIZZLE_RGBA;

    default:
      return xenos::XE_GPU_TEXTURE_SWIZZLE_RGBA;
  }
}

bool MetalTextureCache::IsSignedVersionSeparateForFormat(TextureKey key) const {
  switch (key.format) {
    case xenos::TextureFormat::k_16:
      return r16_selection_.unsigned_uses_float ||
             r16_selection_.signed_uses_float;
    case xenos::TextureFormat::k_16_16:
      return rg16_selection_.unsigned_uses_float ||
             rg16_selection_.signed_uses_float;
    case xenos::TextureFormat::k_16_16_16_16:
      return rgba16_selection_.unsigned_uses_float ||
             rgba16_selection_.signed_uses_float;
    case xenos::TextureFormat::k_10_11_11:
    case xenos::TextureFormat::k_11_11_10:
      return true;
    default:
      return false;
  }
}

bool MetalTextureCache::IsScaledResolveSupportedForFormat(
    TextureKey key) const {
  LoadShaderIndex load_shader = GetLoadShaderIndexForKey(key);
  return load_shader != kLoadShaderIndexUnknown &&
         load_pipelines_scaled_[load_shader] != nullptr;
}

bool MetalTextureCache::EnsureScaledResolveMemoryCommitted(
    uint32_t start_unscaled, uint32_t length_unscaled,
    uint32_t length_scaled_alignment_log2) {
  if (!IsDrawResolutionScaled()) {
    return false;
  }
  if (!length_unscaled) {
    return true;
  }

  uint64_t start_scaled = 0;
  uint64_t length_scaled = 0;
  if (!GetScaledResolveRange(start_unscaled, length_unscaled,
                             length_scaled_alignment_log2, start_scaled,
                             length_scaled)) {
    return false;
  }
  return EnsureScaledResolveBufferRange(start_scaled, length_scaled);
}

bool MetalTextureCache::MakeScaledResolveRangeCurrent(
    uint32_t start_unscaled, uint32_t length_unscaled,
    uint32_t length_scaled_alignment_log2) {
  if (!IsDrawResolutionScaled()) {
    return false;
  }
  if (!length_unscaled) {
    return false;
  }

  uint64_t start_scaled = 0;
  uint64_t length_scaled = 0;
  if (!GetScaledResolveRange(start_unscaled, length_unscaled,
                             length_scaled_alignment_log2, start_scaled,
                             length_scaled)) {
    return false;
  }
  if (!length_scaled) {
    return false;
  }

  uint64_t end_scaled = start_scaled + length_scaled - 1;
  for (size_t i = scaled_resolve_buffers_.size(); i-- > 0;) {
    const ScaledResolveBuffer& buffer = scaled_resolve_buffers_[i];
    uint64_t buffer_end = buffer.base_scaled + buffer.length_scaled - 1;
    if (start_scaled >= buffer.base_scaled && end_scaled <= buffer_end) {
      scaled_resolve_current_buffer_index_ = i;
      scaled_resolve_current_range_start_scaled_ = start_scaled;
      scaled_resolve_current_range_length_scaled_ = length_scaled;
      return true;
    }
  }
  return false;
}

bool MetalTextureCache::GetCurrentScaledResolveBuffer(
    MTL::Buffer*& buffer_out, size_t& buffer_offset_out,
    size_t& buffer_length_out) const {
  if (scaled_resolve_current_buffer_index_ == size_t(-1) ||
      scaled_resolve_current_buffer_index_ >= scaled_resolve_buffers_.size()) {
    return false;
  }
  const ScaledResolveBuffer& buffer =
      scaled_resolve_buffers_[scaled_resolve_current_buffer_index_];
  uint64_t offset =
      scaled_resolve_current_range_start_scaled_ - buffer.base_scaled;
  uint64_t end_offset = offset + scaled_resolve_current_range_length_scaled_;
  if (end_offset > buffer.length_scaled) {
    return false;
  }
  if (offset > std::numeric_limits<size_t>::max() ||
      scaled_resolve_current_range_length_scaled_ >
          std::numeric_limits<size_t>::max()) {
    return false;
  }
  buffer_out = buffer.buffer;
  buffer_offset_out = size_t(offset);
  buffer_length_out = size_t(scaled_resolve_current_range_length_scaled_);
  return buffer_out != nullptr;
}

bool MetalTextureCache::GetScaledResolveRange(
    uint32_t start_unscaled, uint32_t length_unscaled,
    uint32_t length_scaled_alignment_log2, uint64_t& start_scaled_out,
    uint64_t& length_scaled_out) const {
  if (!length_unscaled) {
    start_scaled_out = 0;
    length_scaled_out = 0;
    return true;
  }
  if (start_unscaled >= SharedMemory::kBufferSize ||
      (SharedMemory::kBufferSize - start_unscaled) < length_unscaled) {
    return false;
  }

  uint32_t scale_area = draw_resolution_scale_x() * draw_resolution_scale_y();
  uint64_t start_scaled = uint64_t(start_unscaled) * scale_area;
  // The last unscaled byte maps to scale_area scaled bytes; end_scaled must
  // cover all of them (i.e. last_unscaled * scale_area + scale_area - 1),
  // matching the D3D12 backend's rounding of length_unscaled * scale_area.
  uint64_t length_scaled = uint64_t(length_unscaled) * scale_area;
  if (length_scaled_alignment_log2) {
    uint64_t alignment_mask = (uint64_t(1) << length_scaled_alignment_log2) - 1;
    length_scaled = (length_scaled + alignment_mask) & ~alignment_mask;
  }
  start_scaled_out = start_scaled;
  length_scaled_out = length_scaled;
  return true;
}

bool MetalTextureCache::IsScaledResolveRangeResident(
    uint32_t start_unscaled, uint32_t length_unscaled,
    uint32_t length_scaled_alignment_log2) const {
  if (!IsDrawResolutionScaled() || !length_unscaled) {
    return false;
  }

  uint64_t start_scaled = 0;
  uint64_t length_scaled = 0;
  if (!GetScaledResolveRange(start_unscaled, length_unscaled,
                             length_scaled_alignment_log2, start_scaled,
                             length_scaled) ||
      !length_scaled) {
    return false;
  }

  for (const ScaledResolveBuffer& buffer : scaled_resolve_buffers_) {
    if (!buffer.buffer || !buffer.length_scaled ||
        start_scaled < buffer.base_scaled) {
      continue;
    }
    uint64_t buffer_offset = start_scaled - buffer.base_scaled;
    if (buffer_offset > buffer.length_scaled) {
      continue;
    }
    uint64_t buffer_remaining = buffer.length_scaled - buffer_offset;
    if (length_scaled <= buffer_remaining) {
      return true;
    }
  }
  return false;
}

bool MetalTextureCache::EnsureScaledResolveBufferRange(uint64_t start_scaled,
                                                       uint64_t length_scaled) {
  if (!length_scaled) {
    return true;
  }
  uint64_t end_scaled = start_scaled + length_scaled - 1;

  for (const ScaledResolveBuffer& buffer : scaled_resolve_buffers_) {
    uint64_t buffer_end = buffer.base_scaled + buffer.length_scaled - 1;
    if (start_scaled >= buffer.base_scaled && end_scaled <= buffer_end) {
      return true;
    }
  }

  uint64_t new_base_scaled = start_scaled;
  uint64_t new_end_scaled = end_scaled;
  std::vector<size_t> overlap_indices;
  overlap_indices.reserve(scaled_resolve_buffers_.size());

  for (size_t i = 0; i < scaled_resolve_buffers_.size(); ++i) {
    const ScaledResolveBuffer& buffer = scaled_resolve_buffers_[i];
    uint64_t buffer_end = buffer.base_scaled + buffer.length_scaled - 1;
    if (buffer.base_scaled <= end_scaled && buffer_end >= start_scaled) {
      overlap_indices.push_back(i);
      new_base_scaled = std::min(new_base_scaled, buffer.base_scaled);
      new_end_scaled = std::max(new_end_scaled, buffer_end);
    }
  }

  uint64_t new_length_scaled = new_end_scaled - new_base_scaled + 1;
  new_length_scaled = xe::align(new_length_scaled, uint64_t(16));
  if (new_length_scaled > std::numeric_limits<size_t>::max()) {
    XELOGE("Metal scaled resolve: buffer size too large ({} bytes)",
           new_length_scaled);
    return false;
  }

  MTL::Device* device = command_processor_->GetMetalDevice();
  if (!device) {
    XELOGE("Metal scaled resolve: missing Metal device");
    return false;
  }
  if (new_length_scaled > device->maxBufferLength()) {
    XELOGE("Metal scaled resolve: requested {} bytes exceeds maxBufferLength",
           new_length_scaled);
    return false;
  }

  MTL::Buffer* new_buffer = device->newBuffer(size_t(new_length_scaled),
                                              MTL::ResourceStorageModePrivate);
  if (!new_buffer) {
    XELOGE("Metal scaled resolve: failed to allocate {} bytes",
           new_length_scaled);
    return false;
  }
  new_buffer->setLabel(
      NS::String::string("XeniaScaledResolveBuffer", NS::UTF8StringEncoding));

  uint64_t overlap_total_bytes = 0;
  for (size_t overlap_index : overlap_indices) {
    overlap_total_bytes += scaled_resolve_buffers_[overlap_index].length_scaled;
  }
  MTL::CommandBuffer* current_cmd =
      command_processor_->GetCurrentCommandBuffer();
  bool retain_overlaps = current_cmd != nullptr;
  if (retain_overlaps) {
    bool exceeds_retired_budget =
        overlap_total_bytes > kScaledResolveRetiredMaxBytes ||
        scaled_resolve_retired_bytes_ >
            (kScaledResolveRetiredMaxBytes - overlap_total_bytes);
    if (exceeds_retired_budget) {
      retain_overlaps = false;
    }
  }

  if (!overlap_indices.empty()) {
    MTL::CommandBuffer* cmd = retain_overlaps ? current_cmd : nullptr;
    if (!cmd) {
      MTL::CommandQueue* queue = command_processor_->GetMetalCommandQueue();
      if (!queue) {
        new_buffer->release();
        return false;
      }
      cmd = command_processor_->CreateAccountedCommandBuffer(
          MetalCommandProcessor::CommandBufferKind::kTextureOther);
      if (!cmd) {
        new_buffer->release();
        return false;
      }
    }

    command_processor_->EndSharedComputeEncoder(cmd);
    MTL::BlitCommandEncoder* blit =
        command_processor_->NewBlitEncoder(cmd, MetalWork::kResolve);
    if (!blit) {
      new_buffer->release();
      return false;
    }

    for (size_t index : overlap_indices) {
      const ScaledResolveBuffer& old_buffer = scaled_resolve_buffers_[index];
      uint64_t dst_offset = old_buffer.base_scaled - new_base_scaled;
      if (dst_offset > std::numeric_limits<size_t>::max()) {
        continue;
      }
      blit->copyFromBuffer(old_buffer.buffer, 0, new_buffer, size_t(dst_offset),
                           size_t(old_buffer.length_scaled));
    }

    blit->endEncoding();
    if (cmd != current_cmd) {
      command_processor_->CommitAndAwait(
          cmd, MetalCommandProcessor::GpuWaitReason::kScaledResolveCopy);
    }
  }

  std::vector<ScaledResolveBuffer> new_buffers;
  new_buffers.reserve(scaled_resolve_buffers_.size() - overlap_indices.size() +
                      1);
  for (size_t i = 0; i < scaled_resolve_buffers_.size(); ++i) {
    bool overlapping = false;
    for (size_t overlap_index : overlap_indices) {
      if (overlap_index == i) {
        overlapping = true;
        break;
      }
    }
    if (overlapping) {
      if (retain_overlaps) {
        RetiredScaledResolveBuffer retired;
        retired.buffer = scaled_resolve_buffers_[i].buffer;
        retired.submission_id = command_processor_->GetCurrentSubmission();
        retired.length_scaled = scaled_resolve_buffers_[i].length_scaled;
        scaled_resolve_retired_buffers_.push_back(retired);
        if (std::numeric_limits<uint64_t>::max() -
                scaled_resolve_retired_bytes_ <
            retired.length_scaled) {
          scaled_resolve_retired_bytes_ = std::numeric_limits<uint64_t>::max();
        } else {
          scaled_resolve_retired_bytes_ += retired.length_scaled;
        }
      } else if (scaled_resolve_buffers_[i].buffer) {
        scaled_resolve_buffers_[i].buffer->release();
      }
      continue;
    }
    new_buffers.push_back(scaled_resolve_buffers_[i]);
  }

  ScaledResolveBuffer new_entry;
  new_entry.buffer = new_buffer;
  new_entry.base_scaled = new_base_scaled;
  new_entry.length_scaled = new_length_scaled;
  new_buffers.push_back(new_entry);

  scaled_resolve_buffers_.swap(new_buffers);
  scaled_resolve_current_buffer_index_ = size_t(-1);
  scaled_resolve_current_range_start_scaled_ = 0;
  scaled_resolve_current_range_length_scaled_ = 0;

  return true;
}

// GetMaxHostTextureWidthHeight implementation
uint32_t MetalTextureCache::GetMaxHostTextureWidthHeight(
    xenos::DataDimension dimension) const {
  // Metal supports up to 16384x16384 for 2D textures on most devices
  switch (dimension) {
    case xenos::DataDimension::k1D:
      return 16384;
    case xenos::DataDimension::k2DOrStacked:
      return 16384;
    case xenos::DataDimension::k3D:
      return 2048;  // 3D textures have lower limits
    case xenos::DataDimension::kCube:
      return 16384;
    default:
      return 16384;
  }
}

// GetMaxHostTextureDepthOrArraySize implementation
uint32_t MetalTextureCache::GetMaxHostTextureDepthOrArraySize(
    xenos::DataDimension dimension) const {
  // Metal array and 3D texture limits
  switch (dimension) {
    case xenos::DataDimension::k1D:
      return 2048;  // Array size limit
    case xenos::DataDimension::k2DOrStacked:
      return 2048;  // Array size limit
    case xenos::DataDimension::k3D:
      return 2048;  // Depth limit for 3D textures
    case xenos::DataDimension::kCube:
      return 2048;  // Array size for cube arrays
    default:
      return 2048;
  }
}

// CreateTexture implementation - creates MetalTexture from TextureKey
std::unique_ptr<TextureCache::Texture> MetalTextureCache::CreateTexture(
    TextureKey key) {
  SCOPE_profile_cpu_f("gpu");

  MTL::PixelFormat metal_format = GetPixelFormatForKey(key);
  if (metal_format == MTL::PixelFormatInvalid) {
    XELOGE(
        "CreateTexture: Unsupported texture descriptor {}x{}, depth or array "
        "{}, Xenos format {}, dimension {}, mips {}",
        key.GetWidth(), key.GetHeight(), key.GetDepthOrArraySize(),
        static_cast<uint32_t>(key.format), static_cast<uint32_t>(key.dimension),
        key.mip_max_level + 1);
    return nullptr;
  }

  MTL::TextureSwizzleChannels metal_swizzle =
      ToMetalTextureSwizzle(xenos::XE_GPU_TEXTURE_SWIZZLE_RGBA);

  MTL::Texture* metal_texture = nullptr;
  uint32_t width = key.GetWidth();
  uint32_t height = key.GetHeight();
  if (key.scaled_resolve) {
    width *= draw_resolution_scale_x();
    height *= draw_resolution_scale_y();
  }

  // Create Metal texture based on dimension
  switch (key.dimension) {
    case xenos::DataDimension::k1D: {
      metal_texture =
          CreateTexture2D(width, height, key.GetDepthOrArraySize(),
                          metal_format, metal_swizzle, key.mip_max_level + 1);
      break;
    }
    case xenos::DataDimension::k2DOrStacked: {
      const bool shader_write = IsResolveRefreshKey(key);
      if (shader_write) {
        if (MetalTexture* owner =
                FindResolveAliasImageOwner(key, metal_format)) {
          MTL::Texture* root = GetRootTexture(owner->metal_texture_);
          metal_texture =
              root->newTextureView(metal_format, MTL::TextureType2DArray,
                                   NS::Range::Make(0, root->mipmapLevelCount()),
                                   NS::Range::Make(0, root->arrayLength()));
          if (metal_texture) {
            break;
          }
        }
      }
      metal_texture = CreateTexture2D(
          width, height, key.GetDepthOrArraySize(), metal_format, metal_swizzle,
          key.mip_max_level + 1, shader_write,
          !(GetCacheTextureStorageMode() == MTL::StorageModePrivate &&
            CanOmitCachePixelFormatView(key.format)));
      break;
    }
    case xenos::DataDimension::k3D: {
      metal_texture =
          CreateTexture3D(width, height, key.GetDepthOrArraySize(),
                          metal_format, metal_swizzle, key.mip_max_level + 1);
      break;
    }
    case xenos::DataDimension::kCube: {
      uint32_t array_size = key.GetDepthOrArraySize();
      if (array_size % 6 != 0) {
        XELOGW(
            "CreateTexture: Cube texture array size {} is not divisible by 6",
            array_size);
      }
      uint32_t cube_count = std::max(1u, array_size / 6);
      metal_texture = CreateTextureCube(width, metal_format, metal_swizzle,
                                        key.mip_max_level + 1, cube_count);
      break;
    }
    default: {
      XELOGE(
          "CreateTexture: Unsupported texture descriptor {}x{}, depth or "
          "array {}, Metal format {}, dimension {}, mips {}",
          width, height, key.GetDepthOrArraySize(),
          static_cast<uint32_t>(metal_format),
          static_cast<uint32_t>(key.dimension), key.mip_max_level + 1);
      return nullptr;
    }
  }

  if (!metal_texture) {
    XELOGE("CreateTexture: Failed to create Metal texture");
    return nullptr;
  }

  // Create MetalTexture wrapper
  return std::make_unique<MetalTexture>(*this, key, metal_texture);
}

// LoadTextureDataFromResidentMemoryImpl implementation
bool MetalTextureCache::LoadTextureDataFromResidentMemoryImpl(Texture& texture,
                                                              bool load_base,
                                                              bool load_mips) {
  SCOPE_profile_cpu_f("gpu");

  MetalTexture* metal_texture = static_cast<MetalTexture*>(&texture);
  if (!metal_texture || !metal_texture->metal_texture()) {
    XELOGE("LoadTextureDataFromResidentMemoryImpl: Invalid Metal texture");
    return false;
  }

  // GPU-based loading path for Metal texture_load_* shaders only (parity with
  // D3D12/Vulkan; no CPU untile fallback).
  if (!TryGpuLoadTexture(texture, load_base, load_mips)) {
    return false;
  }

  // The 3D-as-2D wrapper holds a copy of the base texture's data, so a reload
  // leaves it stale. The next lookup loads it again. Only a base texture ever
  // owns one.
  if (texture.key().dimension == xenos::DataDimension::k3D &&
      metal_texture->texture_3d_as_2d_) {
    OnGatherInputsChanged();
  }
  return true;
}

// MetalTexture implementation
MetalTextureCache::MetalTexture::MetalTexture(MetalTextureCache& texture_cache,
                                              const TextureKey& key,
                                              MTL::Texture* metal_texture,
                                              bool track_usage)
    : Texture(texture_cache, key, track_usage),
      texture_cache_(texture_cache),
      metal_texture_(metal_texture) {
  if (metal_texture_) {
    SetHostMemoryUsage(metal_texture_->allocatedSize());
    metal_pixel_format_ = metal_texture_->pixelFormat();
    metal_texture_type_ = metal_texture_->textureType();
  }
  if (track_usage && texture_cache_.IsResolveRefreshKey(key)) {
    resolve_refresh_registered_ = true;
    resolve_refresh_previous_ = texture_cache_.resolve_refresh_last_;
    if (resolve_refresh_previous_) {
      resolve_refresh_previous_->resolve_refresh_next_ = this;
    } else {
      texture_cache_.resolve_refresh_first_ = this;
    }
    texture_cache_.resolve_refresh_last_ = this;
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
  texture_cache_.ErasePassSplittingTexture(this);
  DropResolveRefreshCover(xe::global_critical_region::Acquire());
  if (resolve_refresh_registered_) {
    if (resolve_refresh_previous_) {
      resolve_refresh_previous_->resolve_refresh_next_ = resolve_refresh_next_;
    } else {
      texture_cache_.resolve_refresh_first_ = resolve_refresh_next_;
    }
    if (resolve_refresh_next_) {
      resolve_refresh_next_->resolve_refresh_previous_ =
          resolve_refresh_previous_;
    } else {
      texture_cache_.resolve_refresh_last_ = resolve_refresh_previous_;
    }
    resolve_refresh_registered_ = false;
  }
  uint64_t views_released = 0;
  for (auto& entry : swizzled_view_cache_) {
    if (entry.second) {
      ++views_released;
      entry.second->release();
    }
  }
  if (resolve_write_view_) {
    resolve_write_view_->release();
    resolve_write_view_ = nullptr;
  }
  if (metal_texture_) {
    metal_texture_->release();
    metal_texture_ = nullptr;
  }
}

MTL::Texture* MetalTextureCache::MetalTexture::GetOrCreateResolveWriteView() {
  if (resolve_write_view_) {
    return resolve_write_view_;
  }
  if (!metal_texture_) {
    return nullptr;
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
      view_format = MTL::PixelFormatR32Uint;
      break;
    case kLoadShaderIndex64bpb:
      view_format = MTL::PixelFormatRG32Uint;
      break;
    case kLoadShaderIndexDepthUnorm:
    case kLoadShaderIndexDepthFloat:
      view_format = MTL::PixelFormatR32Float;
      break;
    default:
      return nullptr;
  }
  if (metal_texture_->textureType() != MTL::TextureType2DArray ||
      !(metal_texture_->usage() & MTL::TextureUsageShaderWrite) ||
      (view_format != metal_texture_->pixelFormat() &&
       !(metal_texture_->usage() & MTL::TextureUsagePixelFormatView))) {
    return nullptr;
  }
  resolve_write_view_ = metal_texture_->newTextureView(view_format);
  return resolve_write_view_;
}

MTL::Texture* MetalTextureCache::MetalTexture::GetOrCreateView(
    uint32_t host_swizzle, xenos::FetchOpDimension dimension, bool is_signed,
    bool cube_as_array) {
  if (!metal_texture_) {
    return nullptr;
  }

  auto get_view_pixel_format =
      [&](const TextureKey& key, bool view_signed,
          MTL::PixelFormat base_format) -> MTL::PixelFormat {
    if (!view_signed) {
      return base_format;
    }
    switch (key.format) {
      case xenos::TextureFormat::k_8:
      case xenos::TextureFormat::k_8_A:
      case xenos::TextureFormat::k_8_B:
        return MTL::PixelFormatR8Snorm;
      case xenos::TextureFormat::k_8_8:
        return MTL::PixelFormatRG8Snorm;
      case xenos::TextureFormat::k_8_8_8_8:
      case xenos::TextureFormat::k_8_8_8_8_A:
        return MTL::PixelFormatRGBA8Snorm;
      case xenos::TextureFormat::k_16:
        return MTL::PixelFormatR16Snorm;
      case xenos::TextureFormat::k_16_16:
        return MTL::PixelFormatRG16Snorm;
      case xenos::TextureFormat::k_16_16_16_16:
        return MTL::PixelFormatRGBA16Snorm;
      default:
        return base_format;
    }
  };

  MTL::PixelFormat view_format =
      get_view_pixel_format(key(), is_signed, metal_pixel_format_);

  MTL::TextureType view_type = metal_texture_type_;
  switch (dimension) {
    case xenos::FetchOpDimension::kCube:
      view_type =
          cube_as_array ? MTL::TextureTypeCubeArray : MTL::TextureTypeCube;
      break;
    case xenos::FetchOpDimension::k3DOrStacked:
      view_type = key().dimension == xenos::DataDimension::k3D
                      ? MTL::TextureType3D
                      : MTL::TextureType2DArray;
      break;
    default:
      view_type = MTL::TextureType2DArray;
      break;
  }

  if (host_swizzle == xenos::XE_GPU_TEXTURE_SWIZZLE_RGBA) {
    if ((!is_signed || view_format == metal_pixel_format_) &&
        metal_texture_type_ == view_type) {
      return metal_texture_;
    }
  }

  uint64_t view_key = uint64_t(host_swizzle) | (uint64_t(dimension) << 32) |
                      (uint64_t(is_signed) << 40) |
                      (uint64_t(cube_as_array) << 41) |
                      (uint64_t(view_format) << 48);
  auto found = swizzled_view_cache_.find(view_key);
  if (found != swizzled_view_cache_.end()) {
    return found->second;
  }

  uint32_t slice_count = 1;
  switch (view_type) {
    case MTL::TextureType2DArray:
      slice_count = metal_texture_->arrayLength();
      break;
    case MTL::TextureTypeCube:
      slice_count = 6;
      break;
    case MTL::TextureTypeCubeArray:
      slice_count = metal_texture_->arrayLength() * 6;
      break;
    case MTL::TextureType3D:
      // Metal requires a single slice range for 3D texture views.
      slice_count = 1;
      break;
    default:
      slice_count = 1;
      break;
  }

  NS::Range level_range =
      NS::Range::Make(0, metal_texture_->mipmapLevelCount());
  NS::Range slice_range = NS::Range::Make(0, slice_count);
  MTL::TextureSwizzleChannels swizzle = ToMetalTextureSwizzle(host_swizzle);
  MTL::Texture* view = metal_texture_->newTextureView(
      view_format, view_type, level_range, slice_range, swizzle);
  if (!view) {
    // Returning a mismatched base type can trigger Metal validation asserts.
    return metal_texture_type_ == view_type ? metal_texture_ : nullptr;
  }

  swizzled_view_cache_.emplace(view_key, view);
  // A failed creation above is tried again on the next lookup.
  texture_cache_.OnGatherInputsChanged();
  return view;
}

MTL::Texture* MetalTextureCache::MetalTexture::GetOrCreate3DAs2DView(
    uint32_t host_swizzle, xenos::FetchOpDimension dimension, bool is_signed) {
  if (!metal_texture_ || key().dimension != xenos::DataDimension::k3D) {
    return nullptr;
  }
  if (!::cvars::gpu_3d_to_2d_texture) {
    return nullptr;
  }

  if (!texture_3d_as_2d_) {
    TextureKey key_2d = key();
    key_2d.depth_or_array_size_minus_1 = 0;
    key_2d.mip_max_level = 0;

    uint32_t width = key_2d.GetWidth();
    uint32_t height = key_2d.GetHeight();
    if (key_2d.scaled_resolve && texture_cache_.IsDrawResolutionScaled()) {
      width *= texture_cache_.draw_resolution_scale_x();
      height *= texture_cache_.draw_resolution_scale_y();
    }

    MTL::TextureSwizzleChannels metal_swizzle =
        ToMetalTextureSwizzle(xenos::XE_GPU_TEXTURE_SWIZZLE_RGBA);
    MTL::Texture* texture_2d = texture_cache_.CreateTexture2D(
        width, height, 1, metal_texture_->pixelFormat(), metal_swizzle, 1);
    if (!texture_2d) {
      XELOGE("MetalTexture: Failed to create 3D-as-2D wrapper texture");
      return nullptr;
    }

    texture_3d_as_2d_ = std::make_unique<MetalTexture>(texture_cache_, key_2d,
                                                       texture_2d, false);
    texture_3d_as_2d_->SetForceLoad3DTiling(true);
    texture_3d_as_2d_loaded_ = false;
    texture_cache_.OnGatherInputsChanged();
  }

  // The wrapper watches the same guest memory as this texture and is loaded
  // again in place when it changes. It lives as long as this texture, because
  // draws already submitted may still read it.
  bool loaded;
  if (!texture_cache_.LoadTextureData(*texture_3d_as_2d_, &loaded)) {
    if (!loaded) {
      XELOGE("MetalTexture: Failed to load 3D-as-2D texture data");
      // Keep the last loaded data rather than sampling nothing. It's loaded
      // again on the next lookup.
      if (!texture_3d_as_2d_loaded_) {
        return nullptr;
      }
    } else {
      // The guest wrote to it during the load. Usable for this draw, like any
      // other texture then. Reloading this texture, not skipped as unchanged,
      // makes the next draw load the wrapper again.
      loaded_guest_data[0].hash_valid = false;
    }
  }
  if (loaded) {
    texture_3d_as_2d_loaded_ = true;
  }

  return texture_3d_as_2d_->GetOrCreateView(host_swizzle, dimension, is_signed);
}

}  // namespace metal
}  // namespace gpu
}  // namespace xe
