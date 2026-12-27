/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/metal/metal_render_target_cache.h"
#include "xenia/gpu/gpu_flags.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "third_party/stb/stb_image_write.h"
#include "xenia/base/assert.h"
#include "xenia/base/byte_order.h"
#include "xenia/base/logging.h"
#include "xenia/base/math.h"
#include "xenia/base/profiling.h"
#include "xenia/base/xxhash.h"
#include "xenia/gpu/draw_util.h"
#include "xenia/gpu/gpu_flags.h"
#include "xenia/gpu/metal/metal_texture_cache.h"
#include "xenia/gpu/metal/metal_transfer_encoder.h"
#include "xenia/gpu/metal/metal_util.h"
#include "xenia/gpu/strip_merge.h"

#include "xenia/gpu/edram_transfer_shader.h"
#include "xenia/gpu/metal/metal_command_processor.h"
#include "xenia/gpu/texture_info.h"
#include "xenia/gpu/texture_util.h"
#include "xenia/gpu/xenos.h"

namespace xe {
namespace gpu {
namespace metal {

MetalRenderTargetCache::MetalRenderTargetCache(
    const RegisterFile& register_file, const Memory& memory,
    TraceWriter* trace_writer, MetalCommandProcessor& command_processor)
    : RenderTargetCache(register_file, memory, trace_writer, 1, 1,
                        /*extended_edram_supported=*/true),
      command_processor_(command_processor),
      trace_writer_(trace_writer),
      resolve_encoder_(*this, command_processor),
      transfer_encoder_(std::make_unique<MetalTransferEncoder>(
          command_processor.GetMetalDevice(), *this, command_processor)) {}

MetalRenderTargetCache::~MetalRenderTargetCache() {
  if (pass_stats_.draw_passes) {
    XELOGI("MetalTBDR: passes={}", pass_stats_.draw_passes);
  }
  ReleaseTransientTextures();
  GiveUpAllContents();
  ShutdownCommon();
}

RenderTargetCache::Path MetalRenderTargetCache::GetPath() const {
  return Path::kHostRenderTargets;
}

bool MetalRenderTargetCache::Initialize() {
  device_ = command_processor_.GetMetalDevice();
  if (!device_) {
    XELOGE("MetalRenderTargetCache: No Metal device available");
    return false;
  }

  if (!resolve_encoder_.Initialize(device_)) {
    return false;
  }

  InitializeCommon();

  return true;
}

void MetalRenderTargetCache::SetExtendedEdram(bool extended) {
  ClearCache();
  SetEdramTileCount(extended ? xenos::kEdramTileCountMax
                             : xenos::kEdramTileCount);
}

void MetalRenderTargetCache::GiveUpAllContents() {
  for (const auto& [key, render_target] : render_targets()) {
    if (render_target) {
      auto& metal_render_target =
          static_cast<MetalRenderTarget&>(*render_target);
      Content& content = metal_render_target.content();
      content.SetUndefined(content.layout().GetBounds(),
                           GetPlanes(metal_render_target));
    }
  }
}

void MetalRenderTargetCache::ReleaseTransientTextures() {
  pass_ = {};
  depth_stencil_stand_ins_.clear();
}

void MetalRenderTargetCache::ClearCache() {
  // It names render targets about to be destroyed.
  post_pass_resolves_.clear();

  for (uint32_t i = 0; i <= xenos::kMaxColorRenderTargets; ++i) {
    SetAccumulatedRenderTarget(i, nullptr);
  }
  ReleaseTransientTextures();
  GiveUpAllContents();

  // Call base implementation
  RenderTargetCache::ClearCache();
}

void MetalRenderTargetCache::RenderTargetReused(RenderTarget& render_target,
                                                RenderTargetKey old_key) {
  static_cast<MetalRenderTarget&>(render_target).ResetContent();
}

void MetalRenderTargetCache::RenderTargetRemoved(RenderTarget& render_target) {
  DropContent(static_cast<MetalRenderTarget&>(render_target));
  // Recorded packets may still name its textures.
  command_processor_.DrainEncodeQueue();
}

void MetalRenderTargetCache::PerformStripMergeTransfers(
    RenderTarget* dest, const std::vector<Transfer>& transfers) {
  is_taking_ = true;
  // A strip leaves its tiles to the next one as well as to the carry.
  TakeTiles(static_cast<MetalRenderTarget&>(*dest), transfers,
            dest->key().strip_merged);
  is_taking_ = false;
}

bool MetalRenderTargetCache::CanReuseRenderTarget(
    const RenderTarget& render_target) const {
  return static_cast<const MetalRenderTarget&>(render_target)
             .content()
             .readers()
             .empty() &&
         std::find(pass_.targets.begin(), pass_.targets.end(),
                   &render_target) == pass_.targets.end() &&
         std::find(pass_.reads_after.begin(), pass_.reads_after.end(),
                   &render_target) == pass_.reads_after.end();
}

uint32_t MetalRenderTargetCache::GetMaxRenderTargetWidth() const {
  // Metal maximum texture dimension
  return 16384;
}

uint32_t MetalRenderTargetCache::GetMaxRenderTargetHeight() const {
  // Metal maximum texture dimension
  return 16384;
}

RenderTargetCache::RenderTarget* MetalRenderTargetCache::CreateRenderTarget(
    RenderTargetKey key, uint32_t height) {
  SCOPE_profile_cpu_f("gpu");
  NS::SharedPtr<MTL::Texture> texture, bits_or_stencil;
  if (!CreateTextures(key, height, texture, bits_or_stencil)) {
    return nullptr;
  }
  auto* const render_target = new MetalRenderTarget(
      key, height, std::move(texture), std::move(bits_or_stencil));
  render_target->ResetContent();
  return render_target;
}

RenderTargetCache::RenderTarget* MetalRenderTargetCache::GrowRenderTarget(
    RenderTarget* source, uint32_t height,
    const std::vector<Transfer>& transfers) {
  SCOPE_profile_cpu_f("gpu");
  // In place, as others wait to copy from it.
  auto& render_target = static_cast<MetalRenderTarget&>(*source);
  const RenderTargetKey key = render_target.key();
  NS::SharedPtr<MTL::Texture> texture, bits_or_stencil;
  if (!CreateTextures(key, height, texture, bits_or_stencil)) {
    return nullptr;
  }
  // The open pass may draw to it, and recorded packets name its textures.
  command_processor_.EndRenderEncoder();
  command_processor_.DrainEncodeQueue();
  MTL::CommandBuffer* const command_buffer =
      command_processor_.EnsureCommandBuffer();
  MTL::BlitCommandEncoder* const encoder =
      command_buffer ? command_processor_.NewBlitEncoder(command_buffer,
                                                         MetalWork::kTransfer)
                     : nullptr;
  if (!encoder) {
    return nullptr;
  }
  // More than the transfers, which leave out what others still take from it.
  const MTL::Origin origin = MTL::Origin::Make(0, 0, 0);
  const MTL::Size size =
      MTL::Size::Make(key.GetWidth(), render_target.height(), 1);
  encoder->copyFromTexture(render_target.texture(), 0, 0, origin, size,
                           texture.get(), 0, 0, origin);
  if (key.is_depth) {
    encoder->copyFromTexture(render_target.stencil_texture(), 0, 0, origin,
                             size, bits_or_stencil.get(), 0, 0, origin);
  }
  encoder->endEncoding();
  render_target.Grow(height, std::move(texture), std::move(bits_or_stencil));
  return source;
}

bool MetalRenderTargetCache::CreateTextures(
    RenderTargetKey key, uint32_t height,
    NS::SharedPtr<MTL::Texture>& texture_out,
    NS::SharedPtr<MTL::Texture>& bits_or_stencil_out) const {
  const uint32_t width = key.GetWidth();
  const uint32_t sample_count = MsaaSamplesToCount(key.msaa_samples);
  const MTL::TextureUsage usage =
      MTL::TextureUsageRenderTarget | MTL::TextureUsageShaderRead;
  if (key.is_depth) {
    texture_out =
        CreateTexture(width, height, sample_count, kDepthFormat, usage);
    bits_or_stencil_out =
        CreateTexture(width, height, sample_count, kStencilFormat, usage);
    return texture_out && bits_or_stencil_out;
  }
  const ColorFormats formats = GetColorFormats(key.GetColorFormat());
  // PixelFormatView turns lossless compression off on Apple5+, so only the
  // formats with a separate transfer view get it.
  texture_out = CreateTexture(
      width, height, sample_count, formats.resource,
      formats.uint_view ? usage | MTL::TextureUsagePixelFormatView : usage);
  if (texture_out && formats.uint_view) {
    bits_or_stencil_out =
        NS::TransferPtr(texture_out->newTextureView(formats.uint_view));
  }
  return bool(texture_out);
}

bool MetalRenderTargetCache::IsHostDepthEncodingDifferent(
    xenos::DepthRenderTargetFormat format) const {
  // Metal uses different depth encoding than Xbox 360
  // D24S8 on Xbox 360 vs D32Float_S8 on Metal
  return format == xenos::DepthRenderTargetFormat::kD24S8 ||
         format == xenos::DepthRenderTargetFormat::kD24FS8;
}

void MetalRenderTargetCache::RestoreEdramSnapshot(const void* snapshot,
                                                  size_t size_bytes) {
  constexpr size_t kRestoredBytes =
      size_t(xenos::kEdramTileCount) * xenos::kEdramTileSizeBytes;
  if (!snapshot || size_bytes < kRestoredBytes) {
    return;
  }
  // TODO(xenios-jp): Restore the rest of the extended EDRAM as well. See
  // PrepareFullEdram1280xRenderTargetForSnapshotRestoration.
  if (size_bytes > kRestoredBytes) {
    XELOGW("Only the first {} of {} bytes of the EDRAM snapshot are restored",
           kRestoredBytes, size_bytes);
  }

  RenderTarget* full_edram_rt =
      PrepareFullEdram1280xRenderTargetForSnapshotRestoration(
          xenos::ColorRenderTargetFormat::k_32_FLOAT);
  if (!full_edram_rt) {
    return;
  }

  MetalRenderTarget* metal_rt = static_cast<MetalRenderTarget*>(full_edram_rt);
  MTL::Texture* texture = metal_rt->texture();
  // What the others still take from it comes from before the snapshot.
  DropContent(*metal_rt);

  constexpr uint32_t kPitchTilesAt32bpp = 16;
  constexpr uint32_t kWidth =
      kPitchTilesAt32bpp * xenos::kEdramTileWidthSamples;
  constexpr uint32_t kTileRows = xenos::kEdramTileCount / kPitchTilesAt32bpp;
  constexpr uint32_t kHeight = kTileRows * xenos::kEdramTileHeightSamples;

  const auto staging = NS::TransferPtr(
      device_->newBuffer(kRestoredBytes, MTL::ResourceStorageModeShared));
  if (!staging) {
    return;
  }
  auto* const dst = static_cast<uint8_t*>(staging->contents());
  const auto* const src = static_cast<const uint8_t*>(snapshot);
  constexpr uint32_t kTileRowBytes =
      xenos::kEdramTileWidthSamples * sizeof(uint32_t);
  constexpr uint32_t kBytesPerRow = kPitchTilesAt32bpp * kTileRowBytes;
  for (uint32_t i = 0;
       i < xenos::kEdramTileCount * xenos::kEdramTileHeightSamples; ++i) {
    const uint32_t tile = i / xenos::kEdramTileHeightSamples;
    const uint32_t y =
        tile / kPitchTilesAt32bpp * xenos::kEdramTileHeightSamples +
        i % xenos::kEdramTileHeightSamples;
    std::memcpy(
        dst + y * kBytesPerRow + tile % kPitchTilesAt32bpp * kTileRowBytes,
        src + i * kTileRowBytes, kTileRowBytes);
  }

  ScopedAutoreleasePool autorelease_pool;
  command_processor_.EndRenderEncoder();
  MTL::CommandBuffer* cmd = command_processor_.EnsureCommandBuffer();
  MTL::BlitCommandEncoder* blit =
      cmd ? command_processor_.NewBlitEncoder(cmd, MetalWork::kTransfer)
          : nullptr;
  if (!blit) {
    return;
  }
  blit->copyFromBuffer(staging.get(), 0, kBytesPerRow, 0,
                       MTL::Size::Make(kWidth, kHeight, 1), texture, 0, 0,
                       MTL::Origin::Make(0, 0, 0));
  blit->endEncoding();
  NoteContentChanged(*metal_rt);
}

NS::SharedPtr<MTL::Texture> MetalRenderTargetCache::CreateTexture(
    uint32_t width, uint32_t height, uint32_t sample_count,
    MTL::PixelFormat format, MTL::TextureUsage usage,
    MTL::StorageMode storage_mode) const {
  const auto desc = NS::TransferPtr(MTL::TextureDescriptor::alloc()->init());
  desc->setTextureType(sample_count > 1 ? MTL::TextureType2DMultisample
                                        : MTL::TextureType2D);
  desc->setPixelFormat(format);
  desc->setWidth(width);
  desc->setHeight(height);
  desc->setSampleCount(sample_count);
  desc->setUsage(usage);
  desc->setStorageMode(storage_mode);
  return NS::TransferPtr(device_->newTexture(desc.get()));
}

MetalRenderTargetCache::ColorFormats MetalRenderTargetCache::GetColorFormats(
    xenos::ColorRenderTargetFormat format) {
  switch (format) {
    case xenos::ColorRenderTargetFormat::k_8_8_8_8:
    case xenos::ColorRenderTargetFormat::k_8_8_8_8_GAMMA:
      return {MTL::PixelFormatRGBA8Unorm};
    case xenos::ColorRenderTargetFormat::k_2_10_10_10:
    case xenos::ColorRenderTargetFormat::k_2_10_10_10_AS_10_10_10_10:
      return {MTL::PixelFormatRGB10A2Unorm};
    case xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT:
    case xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT_AS_16_16_16_16:
      // Match D3D12 behavior: store as RGBA16F and pack to float10 on dump.
      return {MTL::PixelFormatRGBA16Float};
    case xenos::ColorRenderTargetFormat::k_16_16:
      return {MTL::PixelFormatRG16Snorm, MTL::PixelFormatRG16Uint};
    case xenos::ColorRenderTargetFormat::k_16_16_16_16:
      return {MTL::PixelFormatRGBA16Snorm, MTL::PixelFormatRGBA16Uint};
    case xenos::ColorRenderTargetFormat::k_16_16_FLOAT:
      return {MTL::PixelFormatRG16Float, MTL::PixelFormatRG16Uint};
    case xenos::ColorRenderTargetFormat::k_16_16_16_16_FLOAT:
      return {MTL::PixelFormatRGBA16Float, MTL::PixelFormatRGBA16Uint};
    case xenos::ColorRenderTargetFormat::k_32_FLOAT:
      return {MTL::PixelFormatR32Float, MTL::PixelFormatR32Uint};
    case xenos::ColorRenderTargetFormat::k_32_32_FLOAT:
      return {MTL::PixelFormatRG32Float, MTL::PixelFormatRG32Uint};
    default:
      XELOGE("MetalRenderTargetCache: Unsupported color format {}",
             static_cast<uint32_t>(format));
      return {MTL::PixelFormatRGBA8Unorm};
  }
}

void MetalRenderTargetCache::SetRenderPassSamplePositions(
    MTL::RenderPassDescriptor* pass_descriptor, uint32_t sample_count) {
  if (sample_count <= 1) {
    return;
  }
  int8_t xenos_positions[4][2];
  uint32_t position_count = draw_util::GetHostSampleXenosPositions(
      sample_count >= 4 ? xenos::MsaaSamples::k4X : xenos::MsaaSamples::k2X,
      true, false, xenos_positions);
  // Metal positions are from the pixel's top-left corner, the Xenos ones in
  // 1/16 of a pixel from its center.
  MTL::SamplePosition positions[4];
  for (uint32_t i = 0; i < position_count; ++i) {
    positions[i] =
        MTL::SamplePosition::Make(0.5f + float(xenos_positions[i][0]) / 16.0f,
                                  0.5f + float(xenos_positions[i][1]) / 16.0f);
  }
  pass_descriptor->setSamplePositions(positions, position_count);
}

uint32_t MetalRenderTargetCache::GetDrawVertexBottom(
    const Shader& vertex_shader, bool window_offset_in_edram) {
  const RegisterFile& regs = register_file();
  // Clipped draws are bounded by the viewport.
  if (!regs.Get<reg::PA_CL_CLIP_CNTL>().clip_disable ||
      regs.Get<reg::VGT_DRAW_INITIATOR>().num_indices >
          kMaxVertexBottomVertices) {
    return UINT32_MAX;
  }
  DrawExtentEstimator& estimator = draw_extent_estimator();
  const uint32_t max_y =
      estimator.EstimateVertexMaxY(vertex_shader, window_offset_in_edram);
  if (!estimator.is_vertex_max_y_certain()) {
    return UINT32_MAX;
  }
  // The estimate follows the guest's fixed-point positions, pixel centers and
  // top-left rule; one more row covers the host rasterizing the same positions
  // in floating point.
  return max_y + 1;
}

MetalRenderTargetCache::RenderPassTextures
MetalRenderTargetCache::GetCurrentTextures() const {
  RenderPassTextures textures;
  const MetalRenderTarget* const depth = GetCurrentTarget(0);
  bool is_empty = !depth;
  if (depth) {
    textures.depth = depth->texture();
    textures.stencil = depth->stencil_texture();
  }
  for (uint32_t i = 0; i < xenos::kMaxColorRenderTargets; ++i) {
    if (const MetalRenderTarget* const color = GetCurrentTarget(1 + i)) {
      textures.color[i] = color->texture();
      is_empty = false;
    }
  }
  if (is_empty) {
    textures.empty_sample_count = MsaaSamplesToCount(
        register_file().Get<reg::RB_SURFACE_INFO>().msaa_samples);
  }
  return textures;
}

MetalRenderTargetCache::PassFormats::PassFormats(
    const RenderPassTextures& textures) {
  if (textures.empty_sample_count) {
    sample_count = textures.empty_sample_count;
  }
  auto format_of = [this](MTL::Texture* texture) {
    if (!texture) {
      return MTL::PixelFormatInvalid;
    }
    sample_count = uint32_t(texture->sampleCount());
    return texture->pixelFormat();
  };
  for (uint32_t i = 0; i < xenos::kMaxColorRenderTargets; ++i) {
    color[i] = format_of(textures.color[i]);
  }
  depth = format_of(textures.depth);
  stencil = format_of(textures.stencil);
}

bool MetalRenderTargetCache::BeginEdramSnapshotReadback() {
  // Zeros for the tiles no render target owns.
  edram_snapshot_ = NS::TransferPtr(
      device_->newBuffer(edram_size_bytes(), MTL::ResourceStorageModeShared));
  // What waits goes into the command buffer of the dump, after all the work the
  // callers have awaited.
  ScopedAutoreleasePool autorelease_pool;
  MTL::CommandBuffer* cmd =
      edram_snapshot_
          ? command_processor_.CreateAccountedCommandBuffer(
                MetalCommandProcessor::CommandBufferKind::kRenderTargetDump)
          : nullptr;
  if (!cmd) {
    XELOGE("MetalRenderTargetCache: no command buffer for an EDRAM snapshot");
    return false;
  }
  MakeAllContents(cmd);
  resolve_encoder_.StoreEdram(edram_snapshot_.get(), cmd);
  command_processor_.CommitAndAwait(cmd);
  return true;
}

const void* MetalRenderTargetCache::MapEdramSnapshotReadback() {
  return edram_snapshot_ ? edram_snapshot_->contents() : nullptr;
}

void MetalRenderTargetCache::EndEdramSnapshotReadback() {
  edram_snapshot_.reset();
}

}  // namespace metal
}  // namespace gpu
}  // namespace xe
