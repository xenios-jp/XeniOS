/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/metal/metal_render_target_cache.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <vector>

#include "xenia/base/assert.h"
#include "xenia/base/cvar.h"
#include "xenia/base/logging.h"
#include "xenia/base/math.h"
#include "xenia/base/profiling.h"
#include "xenia/gpu/gpu_flags.h"
#include "xenia/gpu/metal/metal_command_processor.h"
#include "xenia/gpu/metal/metal_transfer_encoder.h"
#include "xenia/gpu/metal/metal_util.h"
#include "xenia/gpu/xenos.h"

namespace xe {
namespace gpu {
namespace metal {

using edram_model::kPlaneColor;
using edram_model::kPlaneDepth;
using edram_model::kPlaneStencil;
using edram_model::PassPlan;
using edram_model::Piece;
using edram_model::Rect;
using edram_model::Target;
using edram_model::Value;

namespace {

constexpr uint32_t kPassRowAlignment = xenos::kResolveAlignmentPixels;

Rect GetCoveredRect(const DrawCoverage& coverage) {
  return {coverage.left, coverage.top, coverage.right, coverage.bottom};
}

// Of its constant planes.
Value GetConstantValue(const DrawCoverage& coverage) {
  Value value;
  value.bits = coverage.depth_stencil * UINT64_C(0x100000001);
  value.host_depth = coverage.host_depth;
  value.has_host_depth = true;
  return value;
}

Value GetDepthValue(xenos::DepthRenderTargetFormat format,
                    uint32_t depth_stencil) {
  Value value;
  value.bits = depth_stencil * UINT64_C(0x100000001);
  value.host_depth = MetalTransferEncoder::GetHostDepth(format, depth_stencil);
  value.has_host_depth = true;
  return value;
}

}  // namespace

void MetalRenderTargetCache::MetalRenderTarget::ResetContent() {
  const RenderTargetKey key = this->key();
  edram_model::Layout layout;
  layout.pitch_tiles = key.GetPitchTiles();
  layout.tile_width = key.GetWidth() / layout.pitch_tiles;
  layout.tile_height = xenos::kEdramTileHeightSamples >>
                       uint32_t(key.msaa_samples >= xenos::MsaaSamples::k2X);
  layout.is_64bpp = key.Is64bpp();
  layout.tile_count = height() / layout.tile_height * layout.pitch_tiles;
  content_ = std::make_unique<Content>(this, layout, GetPlanes(*this));
  owned_changes = UINT64_MAX;
}

void MetalRenderTargetCache::MetalRenderTarget::Grow(
    uint32_t height, NS::SharedPtr<MTL::Texture> texture,
    NS::SharedPtr<MTL::Texture> bits_or_stencil) {
  SetHeight(height);
  texture_ = std::move(texture);
  bits_or_stencil_ = std::move(bits_or_stencil);
  SetSpareDepth({}, {});
  const edram_model::Layout& layout = content_->layout();
  content_->Grow(height / layout.tile_height * layout.pitch_tiles);
  owned_changes = UINT64_MAX;
}

edram_model::Rect MetalRenderTargetCache::GetOwned(
    MetalRenderTarget& render_target, bool bits_only) {
  if (is_taking_) {
    return render_target.content().layout().GetBounds();
  }
  if (render_target.owned_changes != ownership_changes()) {
    const Rect all = render_target.content().layout().GetBounds();
    render_target.owned_changes = ownership_changes();
    Rect(&owned)[2] = render_target.owned;
    owned[0] = owned[1] = {0, all.bottom, all.right, 0};
    ForEachOwnedRectangle(
        render_target.key(),
        [&](const Transfer::Rectangle& rectangle, bool is_latest) {
          for (uint32_t i = 0; i <= uint32_t(is_latest); ++i) {
            owned[i].top = std::min(owned[i].top, rectangle.y_pixels);
            owned[i].bottom = std::max(
                owned[i].bottom, rectangle.y_pixels + rectangle.height_pixels);
          }
        });
    owned[0] = owned[0].Intersect(all);
    owned[1] = owned[1].Intersect(all);
  }
  return render_target.owned[bits_only];
}

void MetalRenderTargetCache::TakeTiles(MetalRenderTarget& dest,
                                       const std::vector<Transfer>& transfers,
                                       bool sources_are_taken_again) {
  if (transfers.empty()) {
    return;
  }
  dest.strip_merge_clear.reset();
  RenderTarget* const logged_dest = &dest;
  LogTransfers(1, &logged_dest, &transfers, nullptr);
  const RenderTargetKey dest_key = dest.key();
  // In the band of a strip-merged one.
  auto get_first_tile = [&](const MetalRenderTarget& render_target,
                            uint32_t tile, uint32_t band) {
    const RenderTargetKey key = render_target.key();
    return key.GetNonWrappedTileIndex(tile, edram_tile_count()) -
           key.base_tiles +
           (key.strip_merged ? band * GetStripMergeBandTiles(key) : 0);
  };
  // 7e3 is kept as half floats.
  auto is_kept_as_bits = [](RenderTargetKey key) {
    return key.is_depth ||
           key.GetColorFormat() !=
               xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT;
  };
  std::vector<Target::TileRun> runs;
  for (auto transfer = transfers.cbegin(); transfer != transfers.cend();) {
    if (!transfer->source) {
      ++transfer;
      continue;
    }
    auto& source = static_cast<MetalRenderTarget&>(*transfer->source);
    auto* const host_depth_source =
        static_cast<MetalRenderTarget*>(transfer->host_depth_source);
    const RenderTargetKey source_key = source.key();
    runs.clear();
    // All bands at once, as they may take the same tiles.
    do {
      const uint32_t band_count = !dest_key.strip_merged ? 1
                                  : transfer->band_count
                                      ? transfer->band_count
                                      : strip_merge_bands_.count;
      for (uint32_t tile = transfer->start_tiles; tile < transfer->end_tiles;) {
        uint32_t end = transfer->end_tiles;
        for (const MetalRenderTarget* render_target :
             {static_cast<const MetalRenderTarget*>(&dest),
              static_cast<const MetalRenderTarget*>(&source),
              static_cast<const MetalRenderTarget*>(host_depth_source)}) {
          if (render_target && render_target->key().base_tiles > tile) {
            end = std::min(end, uint32_t(render_target->key().base_tiles));
          }
        }
        for (uint32_t i = 0; i < band_count; ++i) {
          const uint32_t band = transfer->band_first + i;
          runs.push_back(
              {get_first_tile(dest, tile, band), end - tile,
               get_first_tile(source, tile, band + transfer->source_band_shift),
               host_depth_source
                   ? get_first_tile(
                         *host_depth_source, tile,
                         band + transfer->host_depth_source_band_shift)
                   : 0});
        }
        tile = end;
      }
      ++transfer;
    } while (dest_key.strip_merged && transfer != transfers.cend() &&
             transfer->source == &source &&
             transfer->host_depth_source == host_depth_source);
    // What nobody has written is the same for all who take it.
    for (const Target::TileRun& run : runs) {
      auto set_values = [&](MetalRenderTarget& render_target,
                            uint32_t first_tile) {
        Rect rects[edram_model::Layout::kMaxRects];
        const uint32_t rect_count = render_target.content().layout().GetRects(
            first_tile, run.tile_count, rects);
        for (uint32_t i = 0; i < rect_count; ++i) {
          SetUndefinedToInitial(render_target, rects[i]);
        }
      };
      set_values(source, run.source_first_tile);
      // Its own depth is only kept where it has the bits of the source.
      if (host_depth_source && host_depth_source != &dest) {
        set_values(*host_depth_source, run.host_depth_first_tile);
      }
    }
    Target::Taking taking;
    taking.runs = runs;
    taking.source = &source.content();
    taking.host_depth_source =
        host_depth_source ? &host_depth_source->content() : nullptr;
    taking.converts_values =
        IsTransferValueConverted7e3And8888(source_key, dest_key);
    taking.keeps_bits = !taking.converts_values &&
                        is_kept_as_bits(source_key) &&
                        is_kept_as_bits(dest_key);
    taking.keeps_host_depth =
        source_key.is_depth && dest_key.is_depth &&
        source_key.GetDepthFormat() == dest_key.GetDepthFormat();
    taking.source_is_taken_again =
        sources_are_taken_again || IsStripMergeCarried(source);
    while (Target* blocker = dest.content().Take(taking)) {
      MakeWaiting(GetRenderTarget(*blocker), nullptr);
    }
  }
}

void MetalRenderTargetCache::SetClear(MetalRenderTarget& render_target,
                                      const Rect& rect, uint8_t planes,
                                      const Value& value) {
  // The texture isn't written, which it would be compared by.
  render_target.strip_merge_clear.reset();
  render_target.content().SetValue(rect, planes, value);
}

void MetalRenderTargetCache::SetInitialValues(MetalRenderTarget& render_target,
                                              const Rect& area) {
  const std::vector<Piece>& pieces = render_target.content().pieces();
  const Rect owned = GetOwned(render_target).Intersect(area);
  if (std::none_of(pieces.cbegin(), pieces.cend(), [&](const Piece& piece) {
        return piece.content == Piece::Content::kUndefined &&
               !piece.rect.Intersect(owned).IsEmpty();
      })) {
    return;
  }
  ForEachOwnedRectangle(
      render_target.key(),
      [&](const Transfer::Rectangle& rectangle, bool is_latest) {
        if (is_latest) {
          const Rect rect = {rectangle.x_pixels, rectangle.y_pixels,
                             rectangle.x_pixels + rectangle.width_pixels,
                             rectangle.y_pixels + rectangle.height_pixels};
          SetUndefinedToInitial(render_target, rect.Intersect(owned));
        }
      });
}

void MetalRenderTargetCache::SetUndefinedToInitial(
    MetalRenderTarget& render_target, const Rect& area) {
  Content& content = render_target.content();
  std::vector<std::pair<Rect, uint8_t>> undefined;
  for (const Piece& piece : content.pieces()) {
    const Rect rect = piece.rect.Intersect(area);
    if (piece.content == Piece::Content::kUndefined && !rect.IsEmpty()) {
      undefined.emplace_back(rect, piece.planes);
    }
  }
  if (undefined.empty()) {
    return;
  }
  const RenderTargetKey key = render_target.key();
  Value value;
  if (key.is_depth) {
    value = GetDepthValue(key.GetDepthFormat(), 0xFFFFFF00);
    value.host_depth = 1.0f;
  }
  for (const auto& [rect, planes] : undefined) {
    content.SetValue(rect, planes, value);
  }
}

bool MetalRenderTargetCache::IsWaiting(const MetalRenderTarget& render_target,
                                       const Rect& area) {
  const std::vector<Piece>& pieces = render_target.content().pieces();
  return std::any_of(pieces.cbegin(), pieces.cend(), [&](const Piece& piece) {
    return piece.IsWaiting() && !piece.rect.Intersect(area).IsEmpty();
  });
}

bool MetalRenderTargetCache::CanDrawInGuestPass(
    const MetalRenderTarget& render_target, const Rect& area,
    uint32_t color_index) const {
  const std::vector<Piece>& pieces = render_target.content().pieces();
  return std::all_of(pieces.cbegin(), pieces.cend(), [&](const Piece& piece) {
    return !piece.IsWaiting() || piece.rect.Intersect(area).IsEmpty() ||
           transfer_encoder_->CanDrawInGuestPass(render_target.key(), piece,
                                                 color_index);
  });
}

bool MetalRenderTargetCache::CanClearAtLoad(
    const MetalRenderTarget& render_target) {
  const RenderTargetKey key = render_target.key();
  const std::vector<Piece>& pieces = render_target.content().pieces();
  float color[4];
  return key.is_depth ||
         std::all_of(pieces.cbegin(), pieces.cend(), [&](const Piece& piece) {
           return piece.content != Piece::Content::kValue ||
                  MetalTransferEncoder::GetColor(key.GetColorFormat(),
                                                 piece.value.bits, color);
         });
}

void MetalRenderTargetCache::KeepOwnDepth(PassPlan::Attachment& attachment,
                                          MTL::CommandBuffer* command_buffer) {
  MetalRenderTarget& render_target = GetRenderTarget(*attachment.target);
  MTL::Texture* const texture = render_target.texture();
  const uint32_t width = uint32_t(texture->width());
  const uint32_t height = uint32_t(texture->height());
  if (!render_target.spare_depth_texture()) {
    auto create = [&](MTL::PixelFormat format) {
      return CreateTexture(width, height, uint32_t(texture->sampleCount()),
                           format, texture->usage());
    };
    NS::SharedPtr<MTL::Texture> spare = create(kDepthFormat);
    NS::SharedPtr<MTL::Texture> spare_stencil = create(kStencilFormat);
    if (!spare || !spare_stencil) {
      return;
    }
    render_target.SetSpareDepth(std::move(spare), std::move(spare_stencil));
  }
  if (attachment.can_replace_texture) {
    render_target.SwapDepthBackings();
    attachment.replaces_texture = true;
    return;
  }
  if (!command_buffer) {
    command_buffer = command_processor_.EnsureCommandBuffer();
  }
  MTL::BlitCommandEncoder* const encoder =
      command_processor_.NewBlitEncoder(command_buffer, MetalWork::kTransfer);
  if (!encoder) {
    return;
  }
  for (const Piece& piece : attachment.draws) {
    if (piece.host_depth_source.target != attachment.target) {
      continue;
    }
    const MTL::Origin origin =
        MTL::Origin::Make(piece.rect.left, piece.rect.top, 0);
    const MTL::Size size =
        MTL::Size::Make(std::min(piece.rect.right, width) - origin.x,
                        std::min(piece.rect.bottom, height) - origin.y, 1);
    encoder->copyFromTexture(texture, 0, 0, origin, size,
                             render_target.spare_depth_texture(), 0, 0, origin);
  }
  encoder->endEncoding();
}

void MetalRenderTargetCache::SetLoadActions(
    MTL::RenderPassDescriptor* descriptor,
    const PassPlan::Attachment& attachment, uint32_t color_index) {
  auto get_action = [&](const PassPlan::PlaneLoad& plane) {
    switch (plane.load) {
      case PassPlan::Load::kClear:
        return MTL::LoadActionClear;
      case PassPlan::Load::kDontCare:
        return MTL::LoadActionDontCare;
      default:
        return MTL::LoadActionLoad;
    }
  };
  const RenderTargetKey key = GetRenderTarget(*attachment.target).key();
  const Value& value = attachment.color_or_depth.clear_value;
  if (key.is_depth) {
    MTL::RenderPassDepthAttachmentDescriptor* const depth =
        descriptor->depthAttachment();
    depth->setLoadAction(get_action(attachment.color_or_depth));
    depth->setClearDepth(value.has_host_depth
                             ? value.host_depth
                             : MetalTransferEncoder::GetHostDepth(
                                   key.GetDepthFormat(), uint32_t(value.bits)));
    MTL::RenderPassStencilAttachmentDescriptor* const stencil =
        descriptor->stencilAttachment();
    stencil->setLoadAction(get_action(attachment.stencil));
    stencil->setClearStencil(uint32_t(attachment.stencil.clear_value.bits) &
                             0xFF);
    return;
  }
  MTL::RenderPassColorAttachmentDescriptor* const color =
      descriptor->colorAttachments()->object(color_index);
  color->setLoadAction(get_action(attachment.color_or_depth));
  if (attachment.color_or_depth.load == PassPlan::Load::kClear) {
    float rgba[4];
    MetalTransferEncoder::GetColor(key.GetColorFormat(), value.bits, rgba);
    color->setClearColor(MTL::ClearColor(rgba[0], rgba[1], rgba[2], rgba[3]));
  }
}

void MetalRenderTargetCache::AttachTextures(
    MTL::RenderPassDescriptor* descriptor, const RenderPassTextures& textures,
    MTL::StoreAction store_action) {
  auto attach = [&](MTL::RenderPassAttachmentDescriptor* attachment,
                    MTL::Texture* texture) {
    attachment->setTexture(texture);
    attachment->setStoreAction(store_action);
  };
  if (textures.depth) {
    attach(descriptor->depthAttachment(), textures.depth);
    attach(descriptor->stencilAttachment(), textures.stencil);
  }
  for (uint32_t i = 0; i < xenos::kMaxColorRenderTargets; ++i) {
    if (textures.color[i]) {
      attach(descriptor->colorAttachments()->object(i), textures.color[i]);
    }
  }
}

void MetalRenderTargetCache::MakeWaiting(MetalRenderTarget& render_target,
                                         MTL::CommandBuffer* command_buffer) {
  Content& content = render_target.content();
  if (content.GetWaitingArea().IsEmpty()) {
    return;
  }
  if (command_processor_.HasActiveRenderEncoder()) {
    MetalRenderTarget* const target = &render_target;
    if (DrawWaitingInPass({&target, 1})) {
      return;
    }
    // The pass may have what is copied only in its tiles, and what is left to
    // its end may make this content.
    command_processor_.EndRenderEncoder();
  }
  if (!command_buffer) {
    command_buffer = command_processor_.EnsureCommandBuffer();
  }
  if (!command_buffer) {
    XELOGE("MetalRenderTargetCache: no command buffer to fill {}",
           render_target.key().GetDebugName());
  }

  const Rect owned = GetOwned(render_target);
  content.KeepOnly(owned);
  PassPlan plan;
  plan.attachments.emplace_back(content, owned, GetOwned(render_target, true));
  PassPlan::Attachment& attachment = plan.attachments[0];
  bool as_bits = false;
  while (true) {
    plan.area = content.GetWaitingArea();
    if (plan.area.IsEmpty()) {
      return;
    }
    plan.area.right = content.layout().GetBounds().right;
    plan.area.bottom =
        std::min(xe::round_up(plan.area.bottom, kPassRowAlignment),
                 content.layout().GetBounds().bottom);
    as_bits = !render_target.key().is_depth &&
              !CanDrawInGuestPass(render_target, plan.area, 0);
    attachment.can_clear_at_load = !as_bits && CanClearAtLoad(render_target);
    Target* const blocker = plan.Plan();
    if (!blocker) {
      break;
    }
    MakeWaiting(GetRenderTarget(*blocker), command_buffer);
  }

  ScopedAutoreleasePool autorelease_pool;
  if (attachment.draws_read_own_depth) {
    KeepOwnDepth(attachment, command_buffer);
  }
  // The depth may be in the other texture now.
  MTL::Texture* const texture = render_target.texture();
  RenderPassTextures textures;
  if (render_target.key().is_depth) {
    textures.depth = texture;
    textures.stencil = render_target.stencil_texture();
  } else {
    textures.color[0] = as_bits ? render_target.transfer_texture() : texture;
  }
  const PassFormats formats(textures);
  MTL::RenderPassDescriptor* const descriptor =
      MTL::RenderPassDescriptor::renderPassDescriptor();
  AttachTextures(descriptor, textures, MTL::StoreActionStore);
  SetLoadActions(descriptor, attachment, 0);
  SetRenderPassSamplePositions(descriptor, formats.sample_count);
  const uint32_t width = std::min(plan.area.right, uint32_t(texture->width()));
  const uint32_t height =
      std::min(plan.area.bottom, uint32_t(texture->height()));
  descriptor->setRenderTargetWidth(width);
  descriptor->setRenderTargetHeight(height);

  std::vector<PieceDraw> draws;
  transfer_encoder_->GetPieceDraws(render_target, attachment.draws, !as_bits, 0,
                                   formats, draws);
  if (command_buffer) {
    if (MTL::RenderCommandEncoder* const encoder =
            command_processor_.NewRenderEncoder(command_buffer, descriptor,
                                                MetalWork::kTransfer)) {
      MetalTransferEncoder::EncodePieceDraws(encoder, draws, texture, height);
      encoder->endEncoding();
    }
  }
  if (!plan.Begin()) {
    XELOGE("MetalRenderTargetCache: {} was filled with changed content",
           render_target.key().GetDebugName());
  }
  pass_stats_.standalone_transfers +=
      std::any_of(attachment.draws.cbegin(), attachment.draws.cend(),
                  [](const Piece& piece) {
                    return piece.content == Piece::Content::kCopy;
                  });
}

void MetalRenderTargetCache::MakeContent(MetalRenderTarget& render_target,
                                         MTL::CommandBuffer* command_buffer) {
  Content& content = render_target.content();
  SetInitialValues(render_target, content.layout().GetBounds());
  content.KeepOnly(GetOwned(render_target));
  while (!content.readers().empty()) {
    MakeWaiting(GetRenderTarget(*content.readers().front()), command_buffer);
  }
  MakeWaiting(render_target, command_buffer);
}

void MetalRenderTargetCache::DropContent(MetalRenderTarget& render_target) {
  Content& content = render_target.content();
  while (!content.readers().empty()) {
    MakeWaiting(GetRenderTarget(*content.readers().front()), nullptr);
  }
  content.SetUndefined(content.layout().GetBounds(), GetPlanes(render_target));
}

void MetalRenderTargetCache::MakeAllContents(
    MTL::CommandBuffer* command_buffer) {
  for (const auto& [key, render_target] : render_targets()) {
    if (render_target) {
      MakeContent(static_cast<MetalRenderTarget&>(*render_target),
                  command_buffer);
    }
  }
}

void MetalRenderTargetCache::MakeCurrentContents() {
  for (uint32_t i = 0; i <= xenos::kMaxColorRenderTargets; ++i) {
    if (MetalRenderTarget* const render_target = GetCurrentTarget(i)) {
      MakeContent(*render_target);
    }
  }
}

void MetalRenderTargetCache::NoteContentChanged(
    MetalRenderTarget& render_target) {
  if (!render_target.content().NoteWritten(GetOwned(render_target),
                                           GetPlanes(render_target))) {
    XELOGE("MetalRenderTargetCache: {} was written before it was filled",
           render_target.key().GetDebugName());
  }
}

bool MetalRenderTargetCache::Update(
    bool is_rasterization_done, reg::RB_DEPTHCONTROL normalized_depth_control,
    uint32_t normalized_color_mask, const Shader& vertex_shader,
    int32_t window_offset_tiles) {
  SCOPE_profile_cpu_f("gpu");
  draw_coverage_.reset();
  draw_overwritten_targets_ = 0;
  is_last_update_repeatable_ = false;
  is_draw_left_out_ = false;

  // The coverage is of the vertices this update's extent estimate saw.
  draw_extent_estimator().ResetLastDraw();

  RenderTarget* last_targets[1 + xenos::kMaxColorRenderTargets];
  std::copy_n(last_update_accumulated_render_targets(), std::size(last_targets),
              last_targets);
  is_taking_ = true;
  const bool updated = RenderTargetCache::Update(
      is_rasterization_done, normalized_depth_control, normalized_color_mask,
      vertex_shader, window_offset_tiles);
  if (!updated || last_update_depth_clear_retargeted()) {
    // The draw's depth is in the tiles' owner (PerformDepthClearRetarget) and
    // the draw is dropped: nothing of this update is bound or transferred.
    is_taking_ = false;
    is_draw_left_out_ = updated;
    draw_info_ = {};
    draw_may_write_depth_ = false;
    draw_may_write_stencil_ = false;
    draw_color_write_mask_ = 0;
    if (!updated) {
      XELOGE("MetalRenderTargetCache::Update - Base class Update failed");
    }
    return updated;
  }

  KeepUsedRenderTargets(normalized_depth_control, normalized_color_mask);
  // Record what this draw may write, for NoteDrawWrites after encoding.
  const RegisterFile& regs = register_file();
  draw_may_write_depth_ = normalized_depth_control.z_enable &&
                          normalized_depth_control.z_write_enable;
  reg::RB_DEPTHCONTROL stencil_control = normalized_depth_control;
  stencil_control.z_write_enable = 0;
  draw_may_write_stencil_ = DoesDepthControlWrite(
      stencil_control, regs.Get<reg::RB_STENCILREFMASK>(),
      regs.Get<reg::RB_STENCILREFMASK>(XE_GPU_REG_RB_STENCILREFMASK_BF));
  draw_color_write_mask_ = normalized_color_mask;
  draw_depth_planes_ =
      (normalized_depth_control.z_enable ? kPlaneDepth : 0) |
      (normalized_depth_control.stencil_enable ? kPlaneStencil : 0);

  const std::vector<Transfer>* const transfers = last_update_transfers();
  is_last_update_repeatable_ = true;
  for (uint32_t i = 0; i <= xenos::kMaxColorRenderTargets; ++i) {
    is_last_update_repeatable_ &=
        GetCurrentTarget(i) == last_targets[i] && transfers[i].empty();
  }
  if (unused_targets_) {
    for (uint32_t i = 0; i <= xenos::kMaxColorRenderTargets; ++i) {
      if (!GetCurrentTarget(i) ||
          (i ? (draw_color_write_mask_ >> ((i - 1) * 4)) & 0b1111
             : draw_depth_planes_ != 0)) {
        unused_targets_ &= ~(uint32_t(1) << i);
      }
    }
  }

  UpdateDrawCoverage(normalized_depth_control, vertex_shader);
  Transfer::Rectangle overwritten = {};
  if (draw_coverage_) {
    overwritten = {draw_coverage_->left, draw_coverage_->top,
                   draw_coverage_->right - draw_coverage_->left,
                   draw_coverage_->bottom - draw_coverage_->top};
  }
  // May leave out some of the transfers.
  CheckStripMergeTransfers(GetWhollyOverwrittenTargets(), overwritten);
  is_draw_left_out_ = IsDepthClear();
  if (is_draw_left_out_) {
    // What waits there isn't needed as the host depth of the tiles taken.
    GetCurrentTarget(0)->content().SetUndefined(
        GetCoveredRect(*draw_coverage_), draw_coverage_->constant_planes);
  }
  for (uint32_t i = 0; i <= xenos::kMaxColorRenderTargets; ++i) {
    if (MetalRenderTarget* const render_target = GetCurrentTarget(i)) {
      TakeTiles(*render_target, transfers[i]);
    }
  }
  is_taking_ = false;
  draw_info_ = {};
  if (is_draw_left_out_) {
    const Rect rect = GetCoveredRect(*draw_coverage_);
    SetClear(*GetCurrentTarget(0), rect, draw_coverage_->constant_planes,
             GetConstantValue(*draw_coverage_));
    NoteStripMergeClears();
    command_processor_.CountDepthClearSamples(
        rect.Area() *
        MsaaSamplesToCount(GetCurrentTarget(0)->key().msaa_samples));
  }
  return true;
}

void MetalRenderTargetCache::UpdateDrawCoverage(
    reg::RB_DEPTHCONTROL normalized_depth_control,
    const Shader& vertex_shader) {
  if (!draw_info_.may_be_quad) {
    return;
  }
  const RegisterFile& regs = register_file();
  DrawCoverageState state{regs, normalized_depth_control};
  state.color_write_mask = draw_color_write_mask_;
  // Whether knowing it may save anything: a copy, a clear or a load.
  bool is_needed = !pass_.plan.is_open;
  for (uint32_t i = 0; i <= xenos::kMaxColorRenderTargets; ++i) {
    const MetalRenderTarget* const render_target = GetCurrentTarget(i);
    if (!render_target) {
      continue;
    }
    const RenderTargetKey key = render_target->key();
    state.bound_targets |= uint32_t(1) << i;
    state.single_sample_targets |=
        uint32_t(key.msaa_samples == xenos::MsaaSamples::k1X) << i;
    state.strip_merged_targets |= uint32_t(key.strip_merged) << i;
    is_needed |= render_target != pass_.targets[i] ||
                 !last_update_transfers()[i].empty() ||
                 IsWaiting(*render_target,
                           render_target->content().layout().GetBounds());
  }
  state.depth_is_d24s8 =
      GetCurrentTarget(0) && GetCurrentTarget(0)->key().GetDepthFormat() ==
                                 xenos::DepthRenderTargetFormat::kD24S8;
  state.has_pixel_shader = draw_info_.has_pixel_shader;
  state.pixel_shader_kills = draw_info_.pixel_shader_kills;
  state.half_pixel_offset = ::cvars::half_pixel_offset;
  state.window_offset_in_edram = draw_info_.window_offset_in_edram;
  state.band_count = strip_merge()->draw_plan().band_count;
  state.band_rows = strip_merge()->layout().band_rows;
  const uint32_t targets = GetOverwrittenTargets(state);
  if (!targets) {
    return;
  }
  // The extent estimate leaves out draws with clipping, and in a window smaller
  // than Direct3D 9's open one.
  DrawExtentEstimator& estimator = draw_extent_estimator();
  if (!estimator.last_vertex_positions().valid &&
      regs.Get<reg::VGT_DRAW_INITIATOR>().num_indices <=
          DrawExtentEstimator::kMaxLastVertices &&
      (is_needed || TookStripMergeFirstStripStart(
                        last_update_accumulated_render_targets()))) {
    estimator.EstimateVertexMaxY(vertex_shader, false);
  }
  draw_coverage_ =
      GetDrawCoverage(state, targets, estimator.last_vertex_positions());
  draw_overwritten_targets_ = draw_coverage_ ? targets : 0;
}

uint32_t MetalRenderTargetCache::GetWhollyOverwrittenTargets() const {
  return draw_coverage_ &&
                 draw_coverage_->depth_planes == (kPlaneDepth | kPlaneStencil)
             ? draw_overwritten_targets_
             : draw_overwritten_targets_ & ~uint32_t(1);
}

bool MetalRenderTargetCache::IsDepthClear() const {
  const uint8_t planes = (draw_may_write_depth_ ? kPlaneDepth : 0) |
                         (draw_may_write_stencil_ ? kPlaneStencil : 0);
  // The samples it writes of pixels it doesn't cover would be lost.
  return draw_coverage_ && draw_overwritten_targets_ == 1 &&
         !draw_color_write_mask_ && draw_coverage_->constant_planes == planes &&
         draw_coverage_->touched_left >= float(draw_coverage_->left) &&
         draw_coverage_->touched_top >= float(draw_coverage_->top) &&
         draw_coverage_->touched_right <= float(draw_coverage_->right) &&
         draw_coverage_->touched_bottom <= float(draw_coverage_->bottom) &&
         !command_processor_.IsDrawCountedByVIZQuery();
}

void MetalRenderTargetCache::SetPassAttachments() {
  pass_.plan.attachments.clear();
  for (MetalRenderTarget* const render_target : pass_.targets) {
    if (render_target) {
      pass_.plan.attachments
          .emplace_back(render_target->content(), GetOwned(*render_target),
                        GetOwned(*render_target, true))
          .can_clear_at_load = CanClearAtLoad(*render_target);
    }
  }
}

Target* MetalRenderTargetCache::PlanPass(bool draw_as_translated) {
  for (uint32_t i = 0; i <= xenos::kMaxColorRenderTargets; ++i) {
    MetalRenderTarget* const render_target = pass_.targets[i];
    if (!render_target) {
      continue;
    }
    SetInitialValues(*render_target, pass_.plan.area);
    if (draw_as_translated &&
        (draw_overwritten_targets_ & (uint32_t(1) << i))) {
      render_target->content().SetUndefined(
          GetCoveredRect(*draw_coverage_).Intersect(pass_.plan.area),
          i ? GetPlanes(*render_target) : draw_coverage_->depth_planes);
    }
  }
  SetPassAttachments();
  return pass_.plan.Plan();
}

bool MetalRenderTargetCache::IsPassBlocked() {
  bool is_changed = false;
  for (uint32_t i = 0; i <= xenos::kMaxColorRenderTargets; ++i) {
    MetalRenderTarget* const render_target = pass_.targets[i];
    if (!render_target) {
      continue;
    }
    const Rect area = pass_.plan.area.Intersect(GetOwned(*render_target));
    if (!render_target->content().readers().empty()) {
      return true;
    }
    SetInitialValues(*render_target, area);
    if (IsWaiting(*render_target, area)) {
      is_changed = true;
      if (!i) {
        // They are drawn to both planes.
        pass_.used_depth_planes = kPlaneDepth | kPlaneStencil;
        if (pass_.stand_in_planes) {
          return true;
        }
      }
      if (!CanDrawInGuestPass(*render_target, area, i ? i - 1 : 0)) {
        return true;
      }
    }
  }
  if (!is_changed) {
    return false;
  }
  SetPassAttachments();
  return pass_.plan.Plan() != nullptr;
}

bool MetalRenderTargetCache::NeedsNewPass(
    uint32_t scissor_bottom, const std::function<uint32_t()>& vertex_bottom) {
  if (!pass_.plan.is_open) {
    return true;
  }
  continues_pass_ = false;
  bool is_same = true, is_any_same = false, is_any_replaced = false;
  for (uint32_t i = 0; i <= xenos::kMaxColorRenderTargets; ++i) {
    const MetalRenderTarget* const render_target = GetCurrentTarget(i);
    const MTL::Texture* const bound =
        render_target ? render_target->texture() : nullptr;
    const MTL::Texture* const attached =
        i ? pass_.textures.color[i - 1] : pass_.textures.depth;
    is_same &= bound == attached;
    is_any_same |= bound && bound == attached;
    is_any_replaced |= bound && attached && bound != attached;
  }
  if (!is_same) {
    if (is_any_same && !is_any_replaced) {
      NotePassGrowth();
      continues_pass_ = true;
    }
    return true;
  }
  pass_.used_depth_planes |= draw_depth_planes_;
  if (pass_.stand_in_planes & draw_depth_planes_) {
    return true;
  }

  uint32_t owned_rows = 0, tile_height = 1;
  if (pass_.textures.empty_sample_count) {
    const Rect area = GetAreaWithoutTargets();
    if (pass_.textures.empty_sample_count !=
            GetCurrentTextures().empty_sample_count ||
        pass_.plan.area.right < area.right) {
      return true;
    }
    owned_rows = area.bottom;
  }
  for (MetalRenderTarget* const render_target : pass_.targets) {
    if (render_target) {
      tile_height = render_target->content().layout().tile_height;
      owned_rows = std::max(owned_rows, GetOwned(*render_target).bottom);
    }
  }
  auto get_rows = [&](uint32_t bottom) {
    return owned_rows ? std::min(bottom, owned_rows) : bottom;
  };
  uint32_t rows = get_rows(scissor_bottom);
  if (rows > pass_.first_rows) {
    rows = std::min(rows, get_rows(vertex_bottom()));
  }
  // It takes whole tiles, and a resolve in the pass reads all of them.
  NoteRenderAreaReach(xe::round_up(rows, tile_height));
  continues_pass_ = rows > pass_.plan.area.bottom;
  return continues_pass_ || IsPassBlocked();
}

MetalRenderTargetCache::PassHistories& MetalRenderTargetCache::GetPassHistories(
    uint64_t draw_key) {
  draw_key += continues_pass_;
  for (uint32_t i = 0; i <= xenos::kMaxColorRenderTargets; ++i) {
    const MetalRenderTarget* const render_target =
        unused_targets_ & (uint32_t(1) << i) ? nullptr : GetCurrentTarget(i);
    draw_key = draw_key * 0x9E3779B97F4A7C15ull +
               (render_target ? render_target->key().key : 0);
  }
  // A bound keeps passes that don't come back from piling up.
  if (pass_histories_.size() >= 4096) {
    pass_histories_.clear();
  }
  PassHistories& histories = pass_histories_[draw_key];
  const uint64_t frame = command_processor_.GetCurrentFrame();
  if (histories.frame != frame) {
    histories.frame = frame;
    histories.pass_count = 0;
  }
  if (histories.passes.size() <= histories.pass_count) {
    histories.passes.emplace_back();
  }
  return histories;
}

void MetalRenderTargetCache::NotePassGrowth() {
  PassHistory& history = *pass_.history;
  const auto last_grown_targets = history.grown_targets;
  for (uint32_t i = 0; i <= xenos::kMaxColorRenderTargets; ++i) {
    const uint32_t bit = uint32_t(1) << i;
    const MetalRenderTarget* const render_target = GetCurrentTarget(i);
    const bool is_added =
        render_target && !(unused_targets_ & bit) &&
        ((pass_.learned_targets & bit) ||
         !(i ? pass_.textures.color[i - 1] : pass_.textures.depth));
    history.grown_targets[i] =
        is_added ? render_target->key() : RenderTargetKey();
  }
  history.repeats = history.grown_targets == last_grown_targets
                        ? history.repeats + 1
                        : 0;
  history.is_learned = textures_to_learn_ && !is_pipeline_missing_ &&
                       history.repeats >= history.needed_repeats;
  pass_.has_grown = true;
}

void MetalRenderTargetCache::BindLearnedTargets(uint64_t draw_key) {
  UnbindUnusedTargets();
  textures_to_learn_.reset();
  is_pipeline_missing_ = false;
  const PassHistories& histories = GetPassHistories(draw_key);
  const PassHistory& history = histories.passes[histories.pass_count];
  std::array<MetalRenderTarget*, 1 + xenos::kMaxColorRenderTargets> targets =
      {};
  RenderPassTextures textures;
  uint32_t added_targets = 0;
  for (uint32_t i = 0; i <= xenos::kMaxColorRenderTargets; ++i) {
    targets[i] = GetCurrentTarget(i);
    const RenderTargetKey key = history.grown_targets[i];
    if (!key.IsEmpty()) {
      const auto added = render_targets().find(key);
      if (added == render_targets().end() || targets[i]) {
        return;
      }
      targets[i] = static_cast<MetalRenderTarget*>(added->second);
      added_targets |= uint32_t(1) << i;
    }
    if (targets[i]) {
      (i ? textures.color[i - 1] : textures.depth) = targets[i]->texture();
      if (!i) {
        textures.stencil = targets[i]->stencil_texture();
      }
    }
  }
  if (!added_targets) {
    return;
  }
  if (!history.is_learned) {
    textures_to_learn_ = textures;
    return;
  }
  unused_targets_ = added_targets;
  for (uint32_t i = 0; i <= xenos::kMaxColorRenderTargets; ++i) {
    if (added_targets & (uint32_t(1) << i)) {
      SetAccumulatedRenderTarget(i, targets[i]);
    }
  }
}

bool MetalRenderTargetCache::UnbindUnusedTargets() {
  if (!unused_targets_) {
    return false;
  }
  for (uint32_t i = 0; i <= xenos::kMaxColorRenderTargets; ++i) {
    if (unused_targets_ & (uint32_t(1) << i)) {
      SetAccumulatedRenderTarget(i, nullptr);
    }
  }
  unused_targets_ = 0;
  return true;
}

uint32_t MetalRenderTargetCache::GetPassRows(
    uint32_t full_rows, uint32_t scissor_bottom,
    const std::function<uint32_t()>& vertex_bottom) {
  uint32_t owned_rows = 0, waiting_rows = 0;
  for (MetalRenderTarget* const render_target : pass_.targets) {
    if (!render_target) {
      continue;
    }
    const Rect owned = GetOwned(*render_target);
    owned_rows = std::max(owned_rows, owned.bottom);
    for (const Piece& piece : render_target->content().pieces()) {
      if (piece.IsWaiting()) {
        waiting_rows =
            std::max(waiting_rows, piece.rect.Intersect(owned).bottom);
      }
    }
  }
  // A scissor open to the bottom, as for screen-space draws, bounds nothing.
  uint32_t bottom = scissor_bottom ? scissor_bottom : UINT32_MAX;
  if (scissor_bottom >= full_rows) {
    bottom = std::min(bottom, vertex_bottom());
  }
  uint32_t rows = std::min(bottom, owned_rows ? owned_rows : full_rows);
  rows = xe::round_up(std::max(rows, waiting_rows), kPassRowAlignment);

  // Passes beginning with the same shaders and targets mostly come back each
  // frame. It starts as tall as a later draw of the last ones needed, loading
  // and storing rows it may not touch rather than ending for that draw. Only
  // draws after new tiles need rows below those owned.
  pass_.first_rows = std::min(rows, full_rows);
  if (uint32_t grown_rows = pass_.history->rows) {
    if (owned_rows && !waiting_rows) {
      grown_rows = std::min(grown_rows, owned_rows);
    }
    rows = std::max(rows, xe::round_up(grown_rows, kPassRowAlignment));
  }
  return std::min(rows, full_rows);
}

MTL::RenderPassDescriptor* MetalRenderTargetCache::BeginPass(
    uint32_t scissor_bottom, const std::function<uint32_t()>& vertex_bottom,
    uint64_t draw_key, bool draw_as_translated) {
  SCOPE_profile_cpu_f("gpu");
  assert_false(pass_.plan.is_open);
  pass_ = {};

  PassHistories& histories = GetPassHistories(draw_key);
  pass_.history = &histories.passes[histories.pass_count++];
  continues_pass_ = false;
  pass_.learned_targets = pass_.unused_targets = unused_targets_;
  // Stand-ins only for the planes no draw of the last such passes used.
  pass_.used_depth_planes = draw_depth_planes_;
  MTL::Texture* depth_stand_in = nullptr;
  MTL::Texture* stencil_stand_in = nullptr;
  if (GetCurrentTarget(0) && !(unused_targets_ & 1)) {
    const uint8_t used = pass_.history->used_depth_planes | draw_depth_planes_;
    if (!(used & kPlaneDepth)) {
      depth_stand_in = GetDepthStandIn(GetCurrentTarget(0)->texture());
    }
    if (!(used & kPlaneStencil)) {
      stencil_stand_in =
          GetDepthStandIn(GetCurrentTarget(0)->stencil_texture());
    }
    if (depth_stand_in && stencil_stand_in) {
      pass_.stand_in_planes = kPlaneDepth | kPlaneStencil;
    }
  }

  pass_.textures = GetCurrentTextures();
  for (uint32_t i = 0; i <= xenos::kMaxColorRenderTargets; ++i) {
    MetalRenderTarget* const render_target = GetCurrentTarget(i);
    if (!render_target) {
      continue;
    }
    if (!i && pass_.stand_in_planes) {
      continue;
    }
    pass_.targets[i] = render_target;
    if (!CanDrawInGuestPass(*render_target, GetOwned(*render_target),
                            i ? i - 1 : 0)) {
      MakeWaiting(*render_target, nullptr);
    }
  }

  PassPlan& plan = pass_.plan;
  plan.area = pass_.textures.empty_sample_count
                  ? GetAreaWithoutTargets()
                  : Rect{0, 0, UINT32_MAX, UINT32_MAX};
  for (uint32_t i = 0; i <= xenos::kMaxColorRenderTargets; ++i) {
    // Stand-ins have the size of the depth target.
    if (MetalRenderTarget* const render_target = GetCurrentTarget(i)) {
      plan.area = plan.area.Intersect(
          {0, 0, uint32_t(render_target->texture()->width()),
           uint32_t(render_target->texture()->height())});
    }
  }
  plan.area.bottom =
      GetPassRows(plan.area.bottom, scissor_bottom, vertex_bottom);

  while (Target* const blocker = PlanPass(draw_as_translated)) {
    MakeWaiting(GetRenderTarget(*blocker), nullptr);
  }
  for (PassPlan::Attachment& attachment : plan.attachments) {
    if (attachment.draws_read_own_depth) {
      KeepOwnDepth(attachment, nullptr);
    }
  }
  // The depth may be in the other texture now.
  pass_.textures = GetCurrentTextures();

  // Owned, not autoreleased: no command buffer, so none of its autorelease
  // pools, may be open yet, and the thread's own pool never drains, which would
  // keep the descriptor and its attachments alive.
  ScopedAutoreleasePool autorelease_pool;
  pass_.descriptor =
      NS::TransferPtr(MTL::RenderPassDescriptor::alloc()->init());
  MTL::RenderPassDescriptor* const descriptor = pass_.descriptor.get();
  // The store actions are chosen when the pass ends, once it's known whether
  // anything still needs the contents.
  AttachTextures(descriptor, pass_.textures, MTL::StoreActionUnknown);
  size_t attachment_index = 0;
  for (uint32_t i = 0; i <= xenos::kMaxColorRenderTargets; ++i) {
    if (pass_.targets[i]) {
      SetLoadActions(descriptor, plan.attachments[attachment_index++],
                     i ? i - 1 : 0);
    }
  }
  // One plane has a stand-in only if the pass would load it unchanged.
  const PassPlan::Attachment* const depth_plan =
      pass_.targets[0] ? &plan.attachments[0] : nullptr;
  auto attach_stand_in = [&](MTL::RenderPassAttachmentDescriptor* attachment,
                             MTL::Texture* stand_in, uint8_t plane) {
    if (!stand_in ||
        (depth_plan && (!depth_plan->draws.empty() ||
                        attachment->loadAction() != MTL::LoadActionLoad))) {
      return;
    }
    attachment->setTexture(stand_in);
    attachment->setLoadAction(MTL::LoadActionDontCare);
    attachment->setStoreAction(MTL::StoreActionDontCare);
    pass_.stand_in_planes |= plane;
  };
  attach_stand_in(descriptor->depthAttachment(), depth_stand_in, kPlaneDepth);
  attach_stand_in(descriptor->stencilAttachment(), stencil_stand_in,
                  kPlaneStencil);
  pass_.formats = PassFormats(pass_.textures);
  SetRenderPassSamplePositions(descriptor, pass_.formats.sample_count);
  pass_.width = plan.area.right;
  pass_.height = plan.area.bottom;
  if (pass_.textures.empty_sample_count) {
    descriptor->setDefaultRasterSampleCount(pass_.formats.sample_count);
  }
  descriptor->setRenderTargetWidth(pass_.width);
  descriptor->setRenderTargetHeight(pass_.height);
  GetPassHeadDraws();
  return descriptor;
}

void MetalRenderTargetCache::GetPassHeadDraws() {
  size_t attachment_index = 0;
  for (uint32_t i = 0; i <= xenos::kMaxColorRenderTargets; ++i) {
    pass_.head[i].clear();
    if (!pass_.targets[i]) {
      continue;
    }
    const std::vector<Piece>& draws =
        pass_.plan.attachments[attachment_index++].draws;
    if (!draws.empty()) {
      transfer_encoder_->GetPieceDraws(*pass_.targets[i], draws, true,
                                       i ? i - 1 : 0, pass_.formats,
                                       pass_.head[i]);
    }
  }
}

bool MetalRenderTargetCache::PreparePassHead(bool draw_as_translated) {
  if (pass_.plan.is_open) {
    bool is_changed = false;
    for (uint32_t i = 0; i <= xenos::kMaxColorRenderTargets; ++i) {
      pass_.head[i].clear();
      if (MetalRenderTarget* const render_target = pass_.targets[i]) {
        is_changed |=
            IsWaiting(*render_target,
                      pass_.plan.area.Intersect(GetOwned(*render_target)));
      }
    }
    if (!is_changed) {
      return resolve_encoder_.HasHeldTileResolve();
    }
    if (PlanPass(draw_as_translated)) {
      XELOGE("MetalRenderTargetCache: a draw needed another render pass");
      return false;
    }
    GetPassHeadDraws();
  }
  if (!pass_.plan.Begin()) {
    XELOGE("MetalRenderTargetCache: a render pass begins with changed content");
  }
  pass_.plan.is_open = true;
  return resolve_encoder_.HasHeldTileResolve() ||
         std::any_of(pass_.head.cbegin(), pass_.head.cend(),
                     [](const std::vector<PieceDraw>& draws) {
                       return !draws.empty();
                     });
}

void MetalRenderTargetCache::EncodePassHead(
    MTL::RenderCommandEncoder* encoder) {
  // It reads what the pass had before.
  resolve_encoder_.FlushTileResolve(encoder);
  bool has_copy = false;
  for (uint32_t i = 0; i <= xenos::kMaxColorRenderTargets; ++i) {
    if (MetalRenderTarget* const render_target = pass_.targets[i]) {
      has_copy |= std::any_of(
          pass_.head[i].cbegin(), pass_.head[i].cend(),
          [](const PieceDraw& draw) { return draw.textures[0] != nullptr; });
      MetalTransferEncoder::EncodePieceDraws(encoder, pass_.head[i],
                                             render_target->texture(),
                                             pass_.plan.area.bottom);
    }
  }
  pass_stats_.in_pass_transfers += has_copy;
}

void MetalRenderTargetCache::NoteDrawWrites(uint32_t index_count,
                                            bool same_as_last) {
  pass_.index_count += index_count;
  if (same_as_last) {
    return;
  }
  pass_.unused_targets &= unused_targets_;
  for (uint32_t i = 0; i <= xenos::kMaxColorRenderTargets; ++i) {
    MetalRenderTarget* const render_target = pass_.targets[i];
    uint8_t planes = 0;
    if (i) {
      const uint32_t components =
          (draw_color_write_mask_ >> ((i - 1) * 4)) & 0b1111;
      // Red is where both depth formats have the stencil.
      const bool is_stencil = components == 0b0001 && render_target &&
                              render_target->key().GetColorFormat() ==
                                  xenos::ColorRenderTargetFormat::k_8_8_8_8;
      planes = is_stencil ? kPlaneStencil : components ? kPlaneColor : 0;
    } else {
      planes = (draw_may_write_depth_ ? kPlaneDepth : 0) |
               (draw_may_write_stencil_ ? kPlaneStencil : 0);
    }
    if (!render_target || !planes) {
      continue;
    }
    // Rows it doesn't own may get other tiles later.
    const Rect area = pass_.plan.area.Intersect(GetOwned(*render_target, true));
    bool nothing_lost = render_target->content().NoteWritten(area, planes);
    if (!i && draw_coverage_ && draw_coverage_->constant_planes) {
      const Value value = GetConstantValue(*draw_coverage_);
      nothing_lost &= render_target->content().NoteWritten(
          GetCoveredRect(*draw_coverage_).Intersect(area),
          draw_coverage_->constant_planes, &value);
    }
    if (!nothing_lost) {
      XELOGE("MetalRenderTargetCache: a draw lost what waited for {}",
             render_target->key().GetDebugName());
    }
  }
  NoteStripMergeClears();
}

uint32_t MetalRenderTargetCache::EndPass(MTL::RenderCommandEncoder* encoder) {
  resolve_encoder_.FlushTileResolve(encoder);
  ++pass_stats_.draw_passes;
  uint32_t stored_targets = 0;
  for (uint32_t i = 0; i <= xenos::kMaxColorRenderTargets; ++i) {
    MetalRenderTarget* const render_target = pass_.targets[i];
    if (!render_target) {
      continue;
    }
    const bool is_read_after =
        std::find(pass_.reads_after.cbegin(), pass_.reads_after.cend(),
                  render_target) != pass_.reads_after.cend();
    const bool is_dead =
        !is_read_after &&
        render_target->content().DropDeadStore(GetOwned(*render_target));
    const MTL::StoreAction action =
        is_dead ? MTL::StoreActionDontCare : MTL::StoreActionStore;
    stored_targets |= uint32_t(!is_dead) << i;
    if (i) {
      encoder->setColorStoreAction(action, i - 1);
    } else {
      if (!(pass_.stand_in_planes & kPlaneDepth)) {
        encoder->setDepthStoreAction(action);
      }
      if (!(pass_.stand_in_planes & kPlaneStencil)) {
        encoder->setStencilStoreAction(action);
      }
    }
  }
  PassHistory& history = *pass_.history;
  history.used_depth_planes =
      pass_.used_depth_planes | history.last_used_depth_planes;
  history.last_used_depth_planes = pass_.used_depth_planes;
  history.rows = std::max(pass_.needed_rows, history.last_rows);
  history.last_rows = pass_.needed_rows;
  if (pass_.learned_targets) {
    history.needed_repeats =
        pass_.unused_targets ? std::min(history.needed_repeats * 2, 256u) : 1;
  }
  if (pass_.unused_targets || !(pass_.has_grown || pass_.learned_targets)) {
    history.grown_targets = {};
    history.is_learned = false;
  }
  textures_to_learn_.reset();
  pass_ = {};
  return stored_targets;
}

void MetalRenderTargetCache::AbandonPass() { pass_ = {}; }

MTL::Texture* MetalRenderTargetCache::GetDepthStandIn(MTL::Texture* like) {
  // The last one used is the last one in the list.
  const auto found = std::find_if(
      depth_stencil_stand_ins_.begin(), depth_stencil_stand_ins_.end(),
      [&](const NS::SharedPtr<MTL::Texture>& texture) {
        return texture->pixelFormat() == like->pixelFormat() &&
               texture->width() == like->width() &&
               texture->height() == like->height() &&
               texture->sampleCount() == like->sampleCount();
      });
  if (found != depth_stencil_stand_ins_.end()) {
    std::rotate(found, found + 1, depth_stencil_stand_ins_.end());
    return depth_stencil_stand_ins_.back().get();
  }
  NS::SharedPtr<MTL::Texture> texture =
      CreateTexture(uint32_t(like->width()), uint32_t(like->height()),
                    uint32_t(like->sampleCount()), like->pixelFormat(),
                    MTL::TextureUsageRenderTarget, MTL::StorageModeMemoryless);
  if (!texture) {
    return nullptr;
  }
  if (depth_stencil_stand_ins_.size() >= 8) {
    depth_stencil_stand_ins_.erase(depth_stencil_stand_ins_.begin());
  }
  return depth_stencil_stand_ins_.emplace_back(std::move(texture)).get();
}

Rect MetalRenderTargetCache::GetAreaWithoutTargets() const {
  const auto surface_info = register_file().Get<reg::RB_SURFACE_INFO>();
  const xenos::MsaaSamples samples = surface_info.msaa_samples;
  const uint32_t pitch_tiles = StripMerge::SurfacePitchTiles(surface_info);
  // In merged strips, all of the frame's rows.
  const StripMerge& strips = *strip_merge();
  const uint32_t height =
      strips.merging() && strips.IsBanded(pitch_tiles, samples)
          ? strips.layout().strip_count * strips.layout().band_rows
          : GetRenderTargetHeight(pitch_tiles, samples);
  return {0, 0, RenderTargetKey::GetWidth(pitch_tiles, samples), height};
}

bool MetalRenderTargetCache::PerformDepthClearRetarget(
    const DepthClearRetarget& retarget) {
  auto* const owner = static_cast<MetalRenderTarget*>(retarget.owner);
  const Transfer::Rectangle& rectangle = retarget.rectangle;
  // A VIZ query needs the draw itself. An occlusion report gets the samples of
  // the clear.
  if (!owner || !rectangle.width_pixels || !rectangle.height_pixels ||
      command_processor_.IsDrawCountedByVIZQuery()) {
    return false;
  }
  const RenderTargetKey key = owner->key();
  // One host sample for each guest sample: the draw covers whole pixels, so
  // it writes every sample of a 2x owner.
  if (key.msaa_samples == xenos::MsaaSamples::k4X ||
      (retarget.write_stencil &&
       (retarget.stencil_write_mask & 0xFF) != 0xFF)) {
    return false;
  }
  if (retarget.take_length_tiles) {
    std::vector<Transfer> transfers;
    TakeDepthClearRetargetTiles(retarget, transfers);
    if (key.strip_merged) {
      ResetAccumulatedRenderTargets();
    }
    TakeTiles(*owner, transfers);
  }
  const uint8_t planes = (retarget.write_depth ? kPlaneDepth : 0) |
                         (retarget.write_stencil ? kPlaneStencil : 0);
  const Value value =
      GetDepthValue(key.GetDepthFormat(), (retarget.guest_depth << 8) |
                                              (retarget.stencil_value & 0xFF));
  for (uint32_t band = 0; band < retarget.band_count; ++band) {
    const uint32_t top = rectangle.y_pixels + band * retarget.band_rows;
    SetClear(
        *owner,
        {rectangle.x_pixels, top, rectangle.x_pixels + rectangle.width_pixels,
         top + rectangle.height_pixels},
        planes, value);
  }
  // As many as the 4x view has in the rectangle.
  command_processor_.CountDepthClearSamples(
      uint64_t(MsaaSamplesToCount(key.msaa_samples)) * rectangle.width_pixels *
      rectangle.height_pixels * retarget.band_count);
  return true;
}

const RenderTargetCache::StripMergeClear*
MetalRenderTargetCache::FindStripMergeClear(
    const RenderTarget& render_target) const {
  const auto& metal_render_target =
      static_cast<const MetalRenderTarget&>(render_target);
  return metal_render_target.strip_merge_clear &&
                 metal_render_target.strip_merge_clear_write ==
                     metal_render_target.content().write()
             ? &*metal_render_target.strip_merge_clear
             : nullptr;
}

void MetalRenderTargetCache::NoteStripMergeClears() {
  if (!strip_merge()->draw_plan().is_every_strips || !draw_coverage_) {
    return;
  }
  const Transfer::Rectangle covered = {
      draw_coverage_->left, draw_coverage_->top,
      draw_coverage_->right - draw_coverage_->left,
      draw_coverage_->bottom - draw_coverage_->top};
  const Transfer::Rectangle touched = GetTouchedRectangle(
      draw_coverage_->touched_left, draw_coverage_->touched_top,
      draw_coverage_->touched_right, draw_coverage_->touched_bottom);
  for (uint32_t i = 0; i <= xenos::kMaxColorRenderTargets; ++i) {
    MetalRenderTarget* const render_target = GetCurrentTarget(i);
    if (render_target && (GetWhollyOverwrittenTargets() & (uint32_t(1) << i))) {
      render_target->strip_merge_clear = GetStripMergeClear(
          *render_target, last_update_transfers()[i], covered, touched);
      render_target->strip_merge_clear_write = render_target->content().write();
    }
  }
}

}  // namespace metal
}  // namespace gpu
}  // namespace xe
