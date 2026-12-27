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
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "xenia/base/assert.h"
#include "xenia/base/cvar.h"
#include "xenia/base/logging.h"
#include "xenia/base/math.h"
#include "xenia/base/profiling.h"
#include "xenia/gpu/draw_util.h"
#include "xenia/gpu/gpu_flags.h"
#include "xenia/gpu/metal/deferred_resolve.h"
#include "xenia/gpu/metal/metal_command_processor.h"
#include "xenia/gpu/metal/metal_texture_cache.h"
#include "xenia/gpu/metal/metal_transfer_encoder.h"
#include "xenia/gpu/metal/metal_util.h"
#include "xenia/gpu/strip_merge.h"
#include "xenia/gpu/xenos.h"

namespace xe {
namespace gpu {
namespace metal {

bool MetalRenderTargetCache::Resolve(Memory& memory, uint32_t& written_address,
                                     uint32_t& written_length) {
  SCOPE_profile_cpu_f("gpu");
  written_address = 0;
  written_length = 0;
  draw_util::ResolveInfo resolve_info;
  // Fixed16 formats may be truncated to -1..1 when backed by SNORM.
  if (!trace_writer_ ||
      !draw_util::GetResolveInfo(
          register_file(), memory, *trace_writer_, 1, 1, edram_tile_count(),
          IsFixedRG16TruncatedToMinus1To1(),
          IsFixedRGBA16TruncatedToMinus1To1(), resolve_info,
          strip_merge_resolve_bottom(), strip_merge_resolve_clear_bottom())) {
    XELOGE("MetalRenderTargetCache::Resolve: GetResolveInfo failed");
    command_processor_.EndRenderEncoder();
    return false;
  }
  // Past this many guest indices in one pass, the tiler's parameter buffer may
  // overflow and split the pass into partial renders anyway (assumed from the
  // measured knee of 1-1.5 M small triangles). The budget is for draws still
  // to come: a pass that takes only resolves from here on bins no more
  // geometry, and its resolves read its tiles whether or not it was split.
  constexpr uint64_t kTileResolvePassIndexBudget = 1000000;
  pass_.takes_only_resolves |= pass_.index_count > kTileResolvePassIndexBudget;
  // A resolve of no pixels copies and clears nothing (its destination extent
  // isn't even meaningful).
  if (!resolve_info.coordinate_info.width_div_8 || !resolve_info.height_div_8) {
    return true;
  }
  if (resolve_info.copy_dest_extent_length &&
      resolve_info.rb_copy_control.copy_command ==
          xenos::CopyCommand::kConvertTo1111) {
    // TODO(xenios-jp): D3D12 performs it (resolve_dxt3aas1111). Not ported: no
    // trace or log seen uses it.
    XELOGW("MetalResolve: resolve copy command 2 is not supported");
    resolve_info.copy_dest_extent_length = 0;
  }
  if (!resolve_info.copy_dest_extent_length) {
    // A malformed or entirely clipped copy destination drops only the copy.
    // The guest's post-resolve EDRAM clear is independent and must still run.
    TellResolveClear(resolve_info);
    return true;
  }

  std::optional<MetalResolveEncoder::Copy> copy;
  while (true) {
    copy.emplace(resolve_info);
    // Strip-merged render targets an ended session left owning tiles it reads
    // move into their twins first.
    MaterializeStripMergeTwinsInResolve(copy->base, copy->row_length_used,
                                        copy->rows, copy->pitch);
    CheckStripMergeSharedResolve(copy->base, copy->row_length_used, copy->rows,
                                 copy->pitch);
    // With strip_merge_resolve_bottom, fails the merge unless one strip-merged
    // render target has all of it.
    GetResolveCopyRectanglesToDump(copy->base, copy->row_length_used,
                                   copy->rows, copy->pitch, copy->rectangles);
    const bool is_every_strip = strip_merge_resolve_bottom() != 0;
    if (!strip_merge() || !strip_merge()->failed() ||
        !(is_every_strip || strip_merge()->HasFailedResolves())) {
      break;
    }
    // The merge failed before this resolve wrote anything: what the ones before
    // it wrote for the later strips is undone first. Of every strip's rows,
    // only the first strip's are resolved, as the later strips run normally.
    command_processor_.EndRenderEncoder();
    strip_merge()->UndoFailedResolves();
    if (is_every_strip) {
      resolve_info.LimitToFirstStrip(strip_merge()->layout().band_rows);
      SetStripMergeResolveBottom(0);
    }
  }
  uint64_t owned_tiles = 0;
  std::vector<MetalRenderTarget*> sources;
  for (const ResolveCopyDumpRectangle& rectangle : copy->rectangles) {
    owned_tiles += rectangle.GetTileCount(copy->row_length_used);
    sources.push_back(static_cast<MetalRenderTarget*>(rectangle.render_target));
  }
  copy->is_owned = owned_tiles == uint64_t(copy->row_length_used) * copy->rows;

  // IssueCopy leaves the guest's pass before the resolve open, so the resolve
  // can read its attachments with a tile dispatch. What it can't read there, it
  // reads from the textures once the pass has ended. Whatever changes them
  // later only waits until then, the resolve's own clear too, so that the pass
  // needn't store what is cleared and not read.
  if (command_processor_.HasActiveRenderEncoder() &&
      !DrawWaitingInPass(sources)) {
    command_processor_.EndRenderEncoder();
  }
  const bool is_in_pass = command_processor_.HasActiveRenderEncoder();
  bool is_copied = true;
  if (!is_in_pass) {
    for (MetalRenderTarget* const source : sources) {
      MakeContent(*source);
    }
    is_copied = CopyFromTextures(*copy, strip_merge_resolve_bottom());
    resolve_info = copy->info;
  }
  if (!is_in_pass || TryResolveInTiles(*copy)) {
    TellResolveClear(resolve_info);
    pass_stats_.tile_resolves += is_in_pass;
    pass_stats_.tile_resolves_kept_pass +=
        command_processor_.HasActiveRenderEncoder();
  } else {
    pass_.reads_after.insert(pass_.reads_after.end(), sources.begin(),
                             sources.end());
    // Color resolves may follow a depth resolve in the tiles of the pass. A
    // trace being recorded reads guest memory right away.
    const bool is_left =
        resolve_info.IsCopyingDepth() && !trace_writer_->is_open() &&
        std::any_of(
            pass_.targets.cbegin() + 1, pass_.targets.cend(),
            [](const MetalRenderTarget* color) { return color != nullptr; });
    if (is_left) {
      ++pass_stats_.depth_resolves_deferred;
      NotePassResolveWrite(resolve_info);
      pass_.takes_only_resolves = true;
      post_pass_resolves_.push_back(
          {std::move(*copy), strip_merge_resolve_bottom()});
    }
    TellResolveClear(resolve_info);
    if (!is_left) {
      command_processor_.EndRenderEncoder();
      is_copied = CopyFromTextures(*copy, strip_merge_resolve_bottom());
      resolve_info = copy->info;
    }
  }

  command_processor_.SetSwapDestSwap(
      resolve_info.copy_dest_base, resolve_info.copy_dest_info.copy_dest_swap);
  if (!is_copied) {
    return false;
  }
  written_address = resolve_info.copy_dest_extent_start;
  written_length = resolve_info.copy_dest_extent_length;
  return true;
}

void MetalRenderTargetCache::BeginResolveCopy(MetalResolveEncoder::Copy& copy) {
  const draw_util::ResolveInfo& resolve_info = copy.info;
  const auto& dest_info = resolve_info.copy_dest_info;
  const auto& dest_coordinates = resolve_info.copy_dest_coordinate_info;
  auto& refresh_target = copy.refresh_target;
  // Four-sample cache reuse exposes helper-lane derivative differences unless
  // guest fragments keep their helpers within each primitive.
  const bool needs_fragment_helpers =
      copy.shader == draw_util::ResolveCopyShaderIndex::kFull32bpp &&
      xenos::GetStorageColorFormat(xenos::ColorRenderTargetFormat(
          resolve_info.color_edram_info.format)) ==
          xenos::ColorRenderTargetFormat::k_2_10_10_10 &&
      dest_info.copy_dest_format == xenos::ColorFormat::k_2_10_10_10 &&
      dest_coordinates.copy_sample_select == xenos::CopySampleSelect::k0123;
  if (!resolve_info.CopyDestRowsAlias() &&
      (!needs_fragment_helpers ||
       command_processor_.primitive_fragment_helpers_enabled()) &&
      uint32_t(dest_info.copy_dest_endian) <=
          uint32_t(xenos::Endian::k16in32)) {
    command_processor_.texture_cache()->PrepareDirectResolveTextureRefresh(
        dest_info.copy_dest_format, resolve_info.copy_dest_extent_start,
        resolve_info.copy_dest_extent_length, resolve_info.copy_dest_base,
        dest_coordinates.offset_x_div_8 * 8,
        dest_coordinates.offset_y_div_8 * 8,
        resolve_info.coordinate_info.width_div_8 * 8,
        resolve_info.height_div_8 * 8,
        dest_coordinates.pitch_aligned_div_32 << 5,
        xenos::Endian(dest_info.copy_dest_endian),
        resolve_info.IsCopyingDepth(), refresh_target);
  }
  // Only single, complete guest writes may become discardable. Texture
  // refreshes are checked independently for possible intermediate readers.
  // Never infer coverage from byte extents for array slices or aliased rows.
  copy.is_complete =
      command_processor_.ResolveReadWatchActive() &&
      !resolve_info.CopyDestRowsAlias() && !dest_info.copy_dest_array &&
      !refresh_target.shared_count && !refresh_target.HasPartial();
  command_processor_.resolve_writes().Begin(copy.is_complete);
}

void MetalRenderTargetCache::EndResolveCopy(
    const MetalResolveEncoder::Copy& copy) {
  const draw_util::ResolveInfo& resolve_info = copy.info;
  const auto& refresh_target = copy.refresh_target;
  const uint32_t address = resolve_info.copy_dest_extent_start;
  const uint32_t length = resolve_info.copy_dest_extent_length;
  const auto& dest = resolve_info.copy_dest_info;
  const auto& coords = resolve_info.copy_dest_coordinate_info;
  auto& writes = command_processor_.resolve_writes();
  if (refresh_target.count == 1) {
    const auto& r = refresh_target.destinations[0];
    writes.RefreshTarget(r.write_texture.get(), r.offset_x, r.offset_y);
  }
  writes.Encoded(
      copy.is_complete,
      {address, length, resolve_info.copy_dest_base,
       coords.pitch_aligned_div_32 * 32u, coords.offset_x_div_8 * 8u,
       coords.offset_y_div_8 * 8u,
       resolve_info.coordinate_info.width_div_8 * 8u,
       resolve_info.height_div_8 * 8u, uint32_t(dest.copy_dest_format),
       uint32_t(dest.copy_dest_endian), resolve_info.IsCopyingDepth()});

  MetalTextureCache& texture_cache = *command_processor_.texture_cache();
  auto refresh_lock = xe::global_critical_region::AcquireDeferred();
  if (refresh_target && refresh_target.HasPartial()) {
    refresh_lock.lock();
  }
  texture_cache.MarkRangeAsResolved(address, length, false);
  if (refresh_target) {
    texture_cache.PublishDirectResolveTextureRefresh(refresh_target);
  }
}

bool MetalRenderTargetCache::TryResolveInTiles(
    MetalResolveEncoder::Copy& copy) {
  if (copy.info.IsCopyingDepth()) {
    return false;
  }
  BeginResolveCopy(copy);
  if (!resolve_encoder_.TileResolveInOpenPass(copy)) {
    return false;
  }
  EndResolveCopy(copy);
  return true;
}

bool MetalRenderTargetCache::CopyFromTextures(MetalResolveEncoder::Copy& copy,
                                              uint32_t strip_merge_bottom) {
  if (!strip_merge_bottom || !strip_merge()->failed()) {
    BeginResolveCopy(copy);
    if (resolve_encoder_.DirectResolveRenderTargets(copy)) {
      ++pass_stats_.direct_resolves;
      EndResolveCopy(copy);
      return true;
    }
    if (!strip_merge_bottom) {
      XELOGE(
          "MetalRenderTargetCache::Resolve: copy to 0x{:08X} ({} bytes) not "
          "performed, the destination keeps its old contents",
          copy.info.copy_dest_extent_start, copy.info.copy_dest_extent_length);
      return false;
    }
    strip_merge()->Fail("a resolve of every strip not done");
  }
  // As in Resolve, but the merge failed after the resolve took its tiles.
  strip_merge()->UndoFailedResolves();
  draw_util::ResolveInfo resolve_info = copy.info;
  resolve_info.LimitToFirstStrip(strip_merge()->layout().band_rows);
  MetalResolveEncoder::Copy first_strip(resolve_info);
  first_strip.rectangles.emplace_back(copy.rectangles[0].render_target, 0,
                                      first_strip.rows, 0,
                                      first_strip.row_length_used);
  copy = std::move(first_strip);
  return CopyFromTextures(copy, 0);
}

void MetalRenderTargetCache::TellResolveClear(
    const draw_util::ResolveInfo& resolve_info) {
  if (!resolve_info.IsClearingDepth() && !resolve_info.IsClearingColor()) {
    return;
  }
  Transfer::Rectangle rectangle;
  RenderTarget* targets[2] = {};
  std::vector<Transfer> transfers[2];
  is_taking_ = true;
  const bool is_planned = PrepareHostRenderTargetsResolveClear(
      resolve_info, rectangle, targets[0], transfers[0], targets[1],
      transfers[1]);
  for (uint32_t i = 0; i < 2; ++i) {
    if (is_planned && targets[i]) {
      TakeTiles(static_cast<MetalRenderTarget&>(*targets[i]), transfers[i]);
    }
  }
  is_taking_ = false;
  if (!is_planned) {
    return;
  }
  const edram_model::Rect rect = {rectangle.x_pixels, rectangle.y_pixels,
                                  rectangle.x_pixels + rectangle.width_pixels,
                                  rectangle.y_pixels + rectangle.height_pixels};
  // The one copied last: once its own clear waits, nothing can be drawn in a
  // pass it's copied after.
  const uint32_t copied = resolve_info.IsCopyingDepth() ? 0 : 1;
  for (const uint32_t i : {copied ^ 1, copied}) {
    auto* const render_target = static_cast<MetalRenderTarget*>(targets[i]);
    if (!render_target) {
      continue;
    }
    // For 64bpp formats, RB_COLOR_CLEAR_LO is the lower 32 bits of the packed
    // clear value. RB_COLOR_CLEAR is the upper 32 bits and, for 32bpp formats,
    // the whole value.
    const uint32_t high =
        i ? resolve_info.rb_color_clear : resolve_info.rb_depth_clear;
    edram_model::Value value;
    value.bits = uint64_t(high) << 32 |
                 (i && resolve_info.color_edram_info.format_is_64bpp
                      ? resolve_info.rb_color_clear_lo
                      : high);
    if (!i) {
      value.has_host_depth = true;
      value.host_depth = MetalTransferEncoder::GetHostDepth(
          render_target->key().GetDepthFormat(), high);
    }
    SetClear(*render_target, rect, GetPlanes(*render_target), value);
    const edram_model::Rect owned = GetOwned(*render_target);
    if (command_processor_.HasActiveRenderEncoder() &&
        rect.Intersect(owned) != owned) {
      // It wouldn't save a load, and might need a pass of its own.
      DrawWaitingInPass({&render_target, 1});
    }
  }
}

bool MetalRenderTargetCache::DrawWaitingInPass(
    std::span<MetalRenderTarget* const> sources) {
  bool is_waiting = false;
  for (MetalRenderTarget* source : sources) {
    edram_model::Rect owned = GetOwned(*source);
    SetInitialValues(*source, owned);
    is_waiting |= IsWaiting(*source, owned);
    if (std::find(pass_.targets.cbegin(), pass_.targets.cend(), source) !=
        pass_.targets.cend()) {
      owned.top = std::max(owned.top, pass_.plan.area.bottom);
    }
    if (IsWaiting(*source, owned)) {
      return false;
    }
  }
  if (is_waiting) {
    // What is copied after the pass is what it has before.
    if (std::any_of(pass_.reads_after.cbegin(), pass_.reads_after.cend(),
                    [this](MetalRenderTarget* read) {
                      return IsWaiting(*read, GetOwned(*read));
                    }) ||
        IsPassBlocked()) {
      return false;
    }
    command_processor_.EncodePassHead(false);
  }
  return true;
}

void MetalRenderTargetCache::NotePassResolveWrite(
    const draw_util::ResolveInfo& resolve_info) {
  const uint32_t start = resolve_info.copy_dest_extent_start;
  pass_.resolve_writes.emplace_back(
      start >> 2, (start & 3) + resolve_info.copy_dest_extent_length);
}

bool MetalRenderTargetCache::PassResolvesWrite(uint32_t start,
                                               uint32_t length) const {
  return std::any_of(pass_.resolve_writes.cbegin(), pass_.resolve_writes.cend(),
                     [&](const draw_util::MemExportRange& write) {
                       const uint64_t address =
                           uint64_t(write.base_address_dwords) << 2;
                       return start < address + write.size_bytes &&
                              address < uint64_t(start) + length;
                     });
}

void MetalRenderTargetCache::FlushPostPassResolves() {
  assert_false(command_processor_.HasActiveRenderEncoder());
  resolve_encoder_.FinishTileResolves();
  for (PostPassResolve& resolve : std::exchange(post_pass_resolves_, {})) {
    CopyFromTextures(resolve.copy, resolve.strip_merge_bottom);
  }
}

}  // namespace metal
}  // namespace gpu
}  // namespace xe
