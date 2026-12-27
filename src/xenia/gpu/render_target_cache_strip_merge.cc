/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// RenderTargetCache's side of strip merge (strip_merge.h): strip-merged render
// targets, their bands, carries and twins in the EDRAM ownership.

#include "xenia/gpu/render_target_cache.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include "xenia/base/cvar.h"
#include "xenia/base/logging.h"
#include "xenia/gpu/xenos.h"

namespace xe {
namespace gpu {

bool RenderTargetCache::GetStripMergedResolveRectangle(
    uint32_t base, uint32_t row_length, uint32_t rows, uint32_t pitch,
    std::vector<ResolveCopyDumpRectangle>& rectangles_out) const {
  // The owner of the first tile has to be a strip-merged render target owning
  // every tile of the resolve area in its first band, which is the one in the
  // EDRAM model; its other bands are past the EDRAM size.
  base &= edram_tile_count_ - 1;
  auto it = ownership_ranges_.upper_bound(base);
  if (it == ownership_ranges_.cbegin()) {
    return false;
  }
  --it;
  if (it->second.end_tiles <= base) {
    return false;
  }
  RenderTargetKey key = it->second.render_target;
  if (!key.strip_merged || pitch != key.GetPitchTiles()) {
    return false;
  }
  uint32_t band_tile_rows = strip_merge_bands_.tile_rows;
  uint32_t row_first =
      ((base - key.base_tiles) & (edram_tile_count_ - 1)) / pitch;
  if (row_first >= band_tile_rows ||
      row_first + rows > strip_merge_bands_.count * band_tile_rows) {
    return false;
  }
  // The first band's part of the resolve area.
  uint32_t band_rows_used = std::min(rows, band_tile_rows - row_first);
  uint32_t check_end = base + (band_rows_used - 1) * pitch + row_length;
  auto owned = [&](uint32_t extent_start, uint32_t extent_end) {
    uint32_t position = extent_start;
    return ForEachOwnershipRangeInExtent(
               extent_start, extent_end,
               [&](uint32_t start_tiles, const OwnershipRange& range) {
                 if (start_tiles > position || range.render_target != key) {
                   return false;
                 }
                 position = range.end_tiles;
                 return true;
               }) &&
           position >= extent_end;
  };
  if (!owned(base, std::min(check_end, edram_tile_count_)) ||
      (check_end > edram_tile_count_ &&
       !owned(0, check_end - edram_tile_count_))) {
    return false;
  }
  auto rt_it = render_targets_.find(key);
  if (rt_it == render_targets_.cend() || !rt_it->second) {
    return false;
  }
  rectangles_out.emplace_back(rt_it->second, 0, rows, 0, row_length);
  return true;
}

void RenderTargetCache::AppendStripMergeTransfers(
    std::vector<Transfer>& transfers, const Transfer& transfer,
    RenderTargetKey carry) {
  auto has_bands = [this](const RenderTarget* render_target) {
    return render_target->key().strip_merged &&
           !IsStripMergeEnded(render_target->key());
  };
  const bool source_has_bands = has_bands(transfer.source);
  if (source_has_bands &&
      (!transfer.host_depth_source || has_bands(transfer.host_depth_source))) {
    // Each band from the same band.
    Transfer::Append(transfers, transfer);
    return;
  }
  // Anything not strip-merged is the same for every strip. So is a strip-merged
  // render target of an ended session, in the one band that is the EDRAM as
  // that session left it. The first claim of the tiles in a session takes the
  // EDRAM as it was before, which is what the first strip starts with. The
  // later ones start with what the strip before leaves: where there is a carry,
  // band k - 1 of it, unwritten since (strip_merge_alt).
  const auto carry_it =
      source_has_bands ? render_targets_.end() : render_targets_.find(carry);
  const bool is_carried = carry_it != render_targets_.end();
  for (uint32_t i = 0; i < (is_carried ? 1 : strip_merge_bands_.count); ++i) {
    Transfer band = transfer;
    band.band_first = uint8_t(i);
    band.band_count = 1;
    if (IsStripMergeEnded(transfer.source->key())) {
      band.source_band_shift -= int8_t(i);
    }
    if (transfer.host_depth_source &&
        IsStripMergeEnded(transfer.host_depth_source->key())) {
      band.host_depth_source_band_shift -= int8_t(i);
    }
    Transfer::Append(transfers, band);
  }
  if (is_carried) {
    Transfer later_bands(transfer.start_tiles, transfer.end_tiles,
                         carry_it->second, nullptr);
    later_bands.band_first = 1;
    later_bands.band_count = uint8_t(strip_merge_bands_.count - 1);
    later_bands.source_band_shift = -1;
    Transfer::Append(transfers, later_bands);
  }
}

void RenderTargetCache::ClaimStripMergeTiles(OwnershipRange& range,
                                             RenderTargetKey dest,
                                             bool is_overwritten) {
  const RenderTargetKey source = range.render_target;
  const bool source_has_bands =
      source.strip_merged && !IsStripMergeEnded(source);
  if (dest.strip_merged || is_overwritten) {
    range.strip_differences &= kStripDifferenceNoCarry;
  }
  if (is_overwritten) {
    // Nothing of what was there is left.
  } else if (dest.strip_merged) {
    if (!source.IsEmpty() && !source_has_bands &&
        range.strip_merge_carry.IsEmpty()) {
      range.strip_differences |= kStripDifferenceNoCarry;
    }
  } else {
    if (source_has_bands) {
      range.strip_differences |= kStripDifferenceFirstRows;
    }
    if (IsStripMergeCarryTaken(range, dest)) {
      range.strip_differences |= kStripDifferenceFirstStart;
    }
  }
  if (IsStripMergeCarryTaken(range, dest)) {
    range.strip_merge_carry = RenderTargetKey();
  }
}

const char* RenderTargetCache::BeginStripMerge(
    const StripMerge::Layout& layout) {
  if (GetPath() != Path::kHostRenderTargets) {
    return "the render targets aren't host ones";
  }
  if (IsDrawResolutionScaled()) {
    return "the draw resolution is scaled";
  }
  if (!SetStripMergeBands(layout.strip_count, layout.band_tile_rows())) {
    return "bands of another shape than the render targets in use";
  }
  // The keys whose previous render target holds a carry draw to their other
  // one in this session.
  strip_merge_alt_keys_.clear();
  for (auto& [start_tiles, range] : ownership_ranges_) {
    RenderTargetKey session_key = range.strip_merge_carry;
    session_key.strip_merge_alt ^= 1;
    if (!range.strip_merge_carry.IsEmpty() &&
        std::find(strip_merge_alt_keys_.cbegin(), strip_merge_alt_keys_.cend(),
                  session_key) == strip_merge_alt_keys_.cend()) {
      strip_merge_alt_keys_.push_back(session_key);
    }
  }
  // A render target an ended session left in the ownership, that this one
  // would draw to, moves into its twin first.
  for (RenderTargetKey key : GetStripMergeEnded()) {
    if (GetStripMergeSessionKey(key) == key) {
      MaterializeStripMergeTwin(key);
    }
  }
  strip_merge_active_ = true;
  strip_merge_last_band_tile_rows_ =
      layout.last_band_rows() / layout.tile_height();
  ++ownership_changes_;
  are_accumulated_render_targets_valid_ = false;
  return nullptr;
}

bool RenderTargetCache::SetStripMergeBands(uint32_t band_count,
                                           uint32_t band_tile_rows) {
  if (strip_merge_bands_.count == band_count &&
      strip_merge_bands_.tile_rows == band_tile_rows) {
    return true;
  }
  if (strip_merge_bands_.count) {
    // The render targets there are were created with the old shape, so none of
    // them may stay: not as the next session's carry, not in the EDRAM
    // ownership, and not in anything the backend still references.
    if (HasStripMergeCarries()) {
      return false;
    }
    MaterializeStripMergeTwins();
    for (const auto& render_target_pair : render_targets_) {
      if (render_target_pair.first.strip_merged && render_target_pair.second &&
          !CanReuseRenderTarget(*render_target_pair.second)) {
        return false;
      }
    }
    for (auto it = render_targets_.begin(); it != render_targets_.end();) {
      if (!it->first.strip_merged) {
        ++it;
        continue;
      }
      if (it->second) {
        RenderTargetRemoved(*it->second);
        delete it->second;
      }
      it = render_targets_.erase(it);
    }
  }
  strip_merge_bands_.count = band_count;
  strip_merge_bands_.tile_rows = band_tile_rows;
  return true;
}

bool RenderTargetCache::SeedStripMergeCarry(const StripMerge::Layout& layout,
                                            uint32_t band) {
  if (!band) {
    DropStripMergeCarries();
  }
  auto fail = [this]() {
    DropStripMergeCarries();
    return false;
  };
  // As BeginStripMerge refuses.
  if (strip_merge_active_ || GetPath() != Path::kHostRenderTargets ||
      IsDrawResolutionScaled() ||
      !SetStripMergeBands(layout.strip_count, layout.band_tile_rows())) {
    return fail();
  }
  if (!band) {
    // None of the carry's render targets may be the EDRAM of an ended session.
    MaterializeStripMergeTwins();
  }
  ++ownership_changes_;
  for (auto& [start_tiles, range] : ownership_ranges_) {
    // The strip leaves it to a render target of the strips' surface.
    RenderTargetKey carry_key = range.render_target;
    const auto source_it = render_targets_.find(carry_key);
    if (carry_key.strip_merged ||
        carry_key.pitch_tiles_at_32bpp != layout.pitch_tiles_at_32bpp ||
        carry_key.msaa_samples != layout.msaa_samples || carry_key.Is64bpp() ||
        source_it == render_targets_.end() || !source_it->second) {
      carry_key = RenderTargetKey();
    } else {
      carry_key.strip_merged = 1;
    }
    RenderTarget* const source =
        carry_key.IsEmpty() ? nullptr : source_it->second;
    if (!band) {
      range.strip_merge_carry = carry_key;
    } else if (!carry_key.IsEmpty()) {
      // A later strip draws with its window offset in the EDRAM base, so its
      // render targets differ in the base. The transfers take the tiles
      // wherever they are in them.
      carry_key.base_tiles = range.strip_merge_carry.base_tiles;
      carry_key.next_period = range.strip_merge_carry.next_period;
    }
    // Every strip leaves the same ranges to the same render targets, or the
    // bands aren't one strip's each.
    if (carry_key != range.strip_merge_carry) {
      return fail();
    }
    if (carry_key.IsEmpty()) {
      continue;
    }
    RenderTarget* const dest = GetOrCreateRenderTarget(carry_key, 0, false);
    if (!dest) {
      return fail();
    }
    // A band is the first rows from the base, the strip may leave more.
    const uint32_t first =
        std::max(start_tiles, uint32_t(carry_key.base_tiles));
    const uint32_t end =
        std::min(range.end_tiles,
                 carry_key.base_tiles + GetStripMergeBandTiles(carry_key));
    if (first < end) {
      Transfer transfer(first, end, source, nullptr);
      transfer.band_first = uint8_t(band);
      transfer.band_count = 1;
      PerformStripMergeTransfers(dest, {transfer});
    }
  }
  return true;
}

void RenderTargetCache::NoteStripMergePlacedDraw(
    const RenderTarget& render_target) {
  const StripMerge::DrawPlan& plan = strip_merge_->draw_plan();
  if (!plan.is_placed || render_target.key().strip_merged) {
    return;
  }
  for (auto& [start_tiles, range] : ownership_ranges_) {
    if (range.render_target == render_target.key()) {
      range.strip_differences |= plan.keeps_carries ? kStripDifferenceFirstRows
                                                    : kStripDifferencePlaced;
    }
  }
}

bool RenderTargetCache::CanTakeStripMergeTiles(RenderTargetKey key,
                                               uint32_t start_tiles,
                                               uint32_t end_tiles) const {
  if (!strip_merge_active_ || GetStripMergeSessionKey(key) != key) {
    return false;
  }
  RenderTargetKey carry_key = key;
  carry_key.strip_merge_alt ^= 1;
  return ForEachOwnershipRangeInExtent(
      start_tiles, end_tiles, [&](uint32_t, const OwnershipRange& range) {
        return range.render_target == key ||
               range.strip_merge_carry == carry_key;
      });
}

bool RenderTargetCache::TookStripMergeFirstStripStart(
    RenderTarget* const* render_targets) const {
  return strip_merge_active_ &&
         std::any_of(
             ownership_ranges_.cbegin(), ownership_ranges_.cend(),
             [&](const auto& range_pair) {
               const OwnershipRange& range = range_pair.second;
               return (range.strip_differences & kStripDifferenceFirstStart) &&
                      std::any_of(
                          render_targets,
                          render_targets + 1 + xenos::kMaxColorRenderTargets,
                          [&](const RenderTarget* render_target) {
                            return render_target &&
                                   range.render_target == render_target->key();
                          });
             });
}

void RenderTargetCache::CheckStripMergeTransfers(
    uint32_t overwritten_mask, const Transfer::Rectangle& overwritten) {
  if (!strip_merge_active_) {
    return;
  }
  for (uint32_t i = 0; i < 1 + xenos::kMaxColorRenderTargets; ++i) {
    const RenderTarget* dest = last_update_accumulated_render_targets_[i];
    if (!dest) {
      continue;
    }
    if (!dest->key().strip_merged) {
      // Drawn over all of a range, nothing of what differs is left. A draw that
      // isn't every strip's is noted after this.
      if (overwritten_mask & (uint32_t(1) << i)) {
        for (auto& [start_tiles, range] : ownership_ranges_) {
          if (range.strip_differences && range.render_target == dest->key() &&
              !IsRangeOutside(start_tiles, range.end_tiles, dest->key(),
                              overwritten)) {
            range.strip_differences &= kStripDifferenceNoCarry;
          }
        }
      }
      continue;
    }
    // The first strip's band may take back what the first strip drew through
    // another surface. The other strips drew their own rows there, which
    // nothing has, unless they are the same.
    std::vector<Transfer>& transfers = last_update_transfers_[i];
    std::vector<Transfer> taken;
    for (const Transfer& transfer : transfers) {
      const uint8_t differences =
          transfer.source_strip_differences & ~kStripDifferenceNoCarry;
      if (!differences || (!transfer.band_first && transfer.band_count == 1)) {
        taken.push_back(transfer);
        continue;
      }
      if (differences & kStripDifferenceFirstStart) {
        strip_merge_->Fail(
            "what the first strip starts with, around a draw through another "
            "surface");
        return;
      }
      const StripMergeClear* clear =
          differences & kStripDifferencePlaced
              ? nullptr
              : FindStripMergeClear(*transfer.source);
      if (!clear || !TakeStripMergeClear(*clear, transfer.source->key(), dest,
                                         edram_tile_count_, transfer, taken)) {
        strip_merge_->Fail(
            "a draw over the strip's rows through another surface");
        return;
      }
    }
    transfers = std::move(taken);
  }
  for (const RenderTarget* render_target : last_update_used_render_targets_) {
    if (render_target) {
      NoteStripMergePlacedDraw(*render_target);
    }
  }
}

RenderTargetCache::Transfer::Rectangle RenderTargetCache::GetTouchedRectangle(
    float left, float top, float right, float bottom) {
  // A pixel the edge is inside of may have samples on either side of it.
  const uint32_t x = uint32_t(std::floor(left)), y = uint32_t(std::floor(top));
  return {x, y, uint32_t(std::ceil(right)) - x,
          uint32_t(std::ceil(bottom)) - y};
}

RenderTargetCache::StripMergeClear RenderTargetCache::GetStripMergeClear(
    const RenderTarget& render_target, const std::vector<Transfer>& transfers,
    const Transfer::Rectangle& covered,
    const Transfer::Rectangle& touched) const {
  StripMergeClear clear;
  clear.covered = covered;
  clear.touched = touched;
  for (const Transfer& transfer : transfers) {
    // Through another surface and back, a tile is as it was if only the
    // samples in a pixel differ.
    RenderTargetKey source_key = transfer.source->key();
    const bool merged =
        source_key.strip_merged && !IsStripMergeEnded(source_key);
    source_key.msaa_samples = render_target.key().msaa_samples;
    source_key.strip_merged = 0;
    source_key.strip_merge_alt = 0;
    if (!merged || source_key != render_target.key() ||
        transfer.host_depth_source ||
        (!clear.taken.empty() && clear.taken_from != transfer.source->key())) {
      continue;
    }
    clear.taken_from = transfer.source->key();
    clear.taken.emplace_back(transfer.start_tiles, transfer.end_tiles);
  }
  return clear;
}

bool RenderTargetCache::TakeStripMergeClear(
    const StripMergeClear& clear, RenderTargetKey source_key,
    const RenderTarget* dest, uint32_t edram_tile_count,
    const Transfer& transfer, std::vector<Transfer>& transfers_out) {
  const uint32_t pitch_tiles = source_key.GetPitchTiles();
  if (!transfer.band_first || !transfer.band_count ||
      transfer.host_depth_source || !pitch_tiles) {
    return false;
  }
  const uint32_t tile_width =
      xenos::kEdramTileWidthSamples >>
      (uint32_t(source_key.msaa_samples >= xenos::MsaaSamples::k4X) +
       uint32_t(source_key.Is64bpp()));
  const uint32_t tile_height =
      xenos::kEdramTileHeightSamples >>
      uint32_t(source_key.msaa_samples >= xenos::MsaaSamples::k2X);
  const Transfer::Rectangle& covered = clear.covered;
  const uint32_t covered_right = covered.x_pixels + covered.width_pixels;
  const uint32_t covered_bottom = covered.y_pixels + covered.height_pixels;
  const Transfer::Rectangle& touched = clear.touched;
  const uint32_t touched_right = touched.x_pixels + touched.width_pixels;
  const uint32_t touched_bottom = touched.y_pixels + touched.height_pixels;
  size_t first_out = transfers_out.size();
  for (uint32_t tile = transfer.start_tiles; tile < transfer.end_tiles;
       ++tile) {
    const uint32_t local_tile =
        source_key.GetNonWrappedTileIndex(tile, edram_tile_count) -
        source_key.base_tiles;
    const uint32_t left = local_tile % pitch_tiles * tile_width;
    const uint32_t top = local_tile / pitch_tiles * tile_height;
    const uint32_t right = left + tile_width, bottom = top + tile_height;
    if (left >= covered.x_pixels && right <= covered_right &&
        top >= covered.y_pixels && bottom <= covered_bottom) {
      if (transfers_out.size() > first_out &&
          transfers_out.back().end_tiles == tile) {
        ++transfers_out.back().end_tiles;
      } else {
        Transfer& piece = transfers_out.emplace_back(transfer);
        piece.start_tiles = tile;
        piece.end_tiles = tile + 1;
      }
      continue;
    }
    const bool untouched = right <= touched.x_pixels || left >= touched_right ||
                           bottom <= touched.y_pixels || top >= touched_bottom;
    if (!untouched || dest->key() != clear.taken_from ||
        std::none_of(clear.taken.cbegin(), clear.taken.cend(),
                     [tile](const std::pair<uint32_t, uint32_t>& range) {
                       return tile >= range.first && tile < range.second;
                     })) {
      return false;
    }
  }
  return true;
}

void RenderTargetCache::CheckStripMergeSharedResolve(uint32_t base,
                                                     uint32_t row_length,
                                                     uint32_t rows,
                                                     uint32_t pitch) const {
  if (!strip_merge_ || strip_merge_->failed() || strip_merge_->resolve_own() ||
      !(strip_merge_->merging() || strip_merge_->learning())) {
    return;
  }
  auto is_read = [&](uint32_t start_tiles, uint32_t end_tiles) {
    for (uint32_t row = 0; row < rows; ++row) {
      const uint32_t row_start = (base + row * pitch) & (edram_tile_count_ - 1);
      const uint32_t row_end = row_start + row_length;
      if ((start_tiles < row_end && end_tiles > row_start) ||
          start_tiles + edram_tile_count_ < row_end) {
        return true;
      }
    }
    return false;
  };
  // Tiles still in the carry are what the strip before left for the later ones.
  const bool own_rows = std::any_of(
      ownership_ranges_.cbegin(), ownership_ranges_.cend(),
      [&](const auto& range_pair) {
        const OwnershipRange& range = range_pair.second;
        const RenderTargetKey key = range.render_target;
        return (strip_merge_->IsBanded(key.pitch_tiles_at_32bpp,
                                       key.msaa_samples) ||
                (range.strip_differences & ~kStripDifferenceNoCarry) ||
                (strip_merge_active_ && !range.strip_merge_carry.IsEmpty())) &&
               is_read(range_pair.first, range.end_tiles);
      });
  if (own_rows) {
    strip_merge_->Fail(
        "a resolve in every strip of what the strips draw, through another "
        "surface");
  }
}

RenderTargetCache::RenderTargetKey RenderTargetCache::GetStripMergeSessionKey(
    RenderTargetKey key) const {
  key.strip_merge_alt = 0;
  for (RenderTargetKey alt_key : strip_merge_alt_keys_) {
    RenderTargetKey alt_key_cleared = alt_key;
    alt_key_cleared.strip_merge_alt = 0;
    if (alt_key_cleared == key) {
      return alt_key;
    }
  }
  return key;
}

void RenderTargetCache::CheckStripMergeEnd() {
  for (const auto& [start_tiles, range] : ownership_ranges_) {
    const RenderTargetKey key = range.render_target;
    if (key.IsEmpty() || key.strip_merged) {
      continue;
    }
    if (range.strip_differences) {
      strip_merge_->Fail(range.strip_differences == kStripDifferenceNoCarry
                             ? "what the later strips find of another surface"
                             : "what the strips leave in another surface");
      return;
    }
  }
}

void RenderTargetCache::EndStripMerge(uint32_t band, bool carry) {
  if (!strip_merge_active_) {
    return;
  }
  strip_merge_active_ = false;
  ++ownership_changes_;
  carry = carry && band + 1 == strip_merge_bands_.count;
  // The ones of earlier sessions keep their bands.
  std::vector<RenderTargetKey> merged_keys;
  for (auto& range_pair : ownership_ranges_) {
    for (const RangeOwner* owner : range_pair.second.GetOwners()) {
      if (owner->key.strip_merged && owner->ended_band < 0 &&
          std::find(merged_keys.cbegin(), merged_keys.cend(), owner->key) ==
              merged_keys.cend()) {
        merged_keys.push_back(owner->key);
      }
    }
  }
  for (RenderTargetKey key : merged_keys) {
    const auto it = render_targets_.find(key);
    if (it == render_targets_.end() || !it->second) {
      // Nothing to read.
      ReplaceOwnershipKey(key, RenderTargetKey());
    } else if (carry) {
      const uint32_t pitch_tiles = key.GetPitchTiles();
      SplitOwnershipRange(key.base_tiles +
                          strip_merge_last_band_tile_rows_ * pitch_tiles);
      SplitOwnershipRange(key.base_tiles +
                          strip_merge_bands_.tile_rows * pitch_tiles);
    }
  }
  for (auto& [start_tiles, range] : ownership_ranges_) {
    range.strip_differences = 0;
    // The next session reads the bands of what this one owns in place.
    const RangeOwner& last_owner = range.render_target;
    range.strip_merge_carry =
        carry && last_owner.key.strip_merged && last_owner.ended_band < 0
            ? last_owner.key
            : RenderTargetKey();
    for (RangeOwner* owner : range.GetOwners()) {
      if (!owner->key.strip_merged || owner->ended_band >= 0) {
        continue;
      }
      const uint32_t tile_row =
          ((start_tiles - owner->key.base_tiles) & (edram_tile_count_ - 1)) /
          owner->key.GetPitchTiles();
      owner->ended_band =
          int8_t(band - uint32_t(carry &&
                                 tile_row >= strip_merge_last_band_tile_rows_));
    }
  }
  MergeSameOwnershipRanges();
  // Nothing bound may still refer to a strip-merged render target.
  are_accumulated_render_targets_valid_ = false;
  std::memset(last_update_accumulated_render_targets_, 0,
              sizeof(last_update_accumulated_render_targets_));
  std::memset(last_update_used_render_targets_, 0,
              sizeof(last_update_used_render_targets_));
}

std::vector<RenderTargetCache::RenderTargetKey>
RenderTargetCache::GetStripMergeEnded() const {
  std::vector<RenderTargetKey> keys;
  ForEachEdramOwner([&](RenderTargetKey key) {
    if (IsStripMergeEnded(key) &&
        std::find(keys.cbegin(), keys.cend(), key) == keys.cend()) {
      keys.push_back(key);
    }
  });
  return keys;
}

void RenderTargetCache::MaterializeStripMergeTwin(RenderTargetKey key) {
  auto source_it = render_targets_.find(key);
  RenderTarget* source =
      source_it != render_targets_.end() ? source_it->second : nullptr;
  // Every range the strip-merged render target is in, as the owner or as the
  // holder of depth, moves to the twin.
  std::vector<Transfer> transfers;
  for (auto& range_pair : ownership_ranges_) {
    for (const RangeOwner* owner : range_pair.second.GetOwners()) {
      if (*owner == key) {
        Transfer transfer(range_pair.first, range_pair.second.end_tiles, source,
                          nullptr);
        transfer.source_band_shift = owner->ended_band;
        Transfer::Append(transfers, transfer);
        break;
      }
    }
  }
  if (transfers.empty()) {
    return;
  }
  RenderTargetKey twin_key = key;
  twin_key.strip_merged = 0;
  twin_key.strip_merge_alt = 0;
  // A band doesn't wrap around the EDRAM.
  const uint32_t tile_rows =
      (transfers.back().end_tiles - key.base_tiles + key.GetPitchTiles() - 1) /
      key.GetPitchTiles();
  RenderTarget* twin =
      source ? GetOrCreateRenderTarget(
                   twin_key,
                   tile_rows *
                       (xenos::kEdramTileHeightSamples >>
                        uint32_t(key.msaa_samples >= xenos::MsaaSamples::k2X)),
                   false)
             : nullptr;
  if (twin) {
    PerformStripMergeTransfers(twin, transfers);
  }
  // The twin takes the strip-merged render target's place.
  ReplaceOwnershipKey(key, twin ? twin_key : RenderTargetKey());
  MergeSameOwnershipRanges();
}

void RenderTargetCache::MaterializeStripMergeTwins() {
  for (RenderTargetKey key : GetStripMergeEnded()) {
    MaterializeStripMergeTwin(key);
  }
}

void RenderTargetCache::ReplaceOwnershipKey(RenderTargetKey key,
                                            RenderTargetKey replacement) {
  for (auto& range_pair : ownership_ranges_) {
    for (RangeOwner* owner : range_pair.second.GetOwners()) {
      if (*owner == key) {
        *owner = replacement;
        ++ownership_changes_;
      }
    }
  }
}

uint32_t RenderTargetCache::GetStripMergedOwnedRows(RenderTargetKey key) const {
  const uint32_t band_tile_rows = strip_merge_bands_.tile_rows;
  const uint32_t last_band_tile_row =
      (strip_merge_bands_.count - 1) * band_tile_rows;
  uint32_t tile_rows = 0;
  if (!IsStripMergeEnded(key)) {
    tile_rows = last_band_tile_row + strip_merge_last_band_tile_rows_;
  } else {
    for (const auto& [start_tiles, range] : ownership_ranges_) {
      bool is_held = range.strip_merge_carry == key;
      for (const RangeOwner& owner :
           {range.render_target, range.depth_bits_target,
            range.host_depth_render_target_unorm24,
            range.host_depth_render_target_float24}) {
        if (owner == key) {
          is_held = true;
          tile_rows =
              std::max(tile_rows, owner.ended_band * band_tile_rows +
                                      (range.end_tiles - key.base_tiles - 1) /
                                          key.GetPitchTiles() +
                                      1);
        }
      }
      // The bands before the last one are what the later strips start with,
      // also after another surface took the tiles
      // (StripMerge::DrawPlan::keeps_carries).
      if (is_held) {
        tile_rows = std::max(tile_rows, last_band_tile_row);
      }
    }
  }
  return tile_rows * (GetStripMergeBandRows(key) / band_tile_rows);
}

bool RenderTargetCache::IsRangeOutside(
    uint32_t start_tiles, uint32_t end_tiles, RenderTargetKey key,
    const Transfer::Rectangle& cutout) const {
  if (start_tiles < key.base_tiles && end_tiles > key.base_tiles) {
    // The render target's EDRAM addressing wraps at its base.
    return IsRangeOutside(start_tiles, key.base_tiles, key, cutout) ||
           IsRangeOutside(key.base_tiles, end_tiles, key, cutout);
  }
  Transfer::Rectangle rectangles[Transfer::kMaxRectanglesWithoutCutout];
  const uint32_t rectangle_count = Transfer::GetRangeRectangles(
      start_tiles, end_tiles, key, edram_tile_count_, rectangles);
  const uint32_t band_count = key.strip_merged ? strip_merge_bands_.count : 1;
  for (uint32_t band = 0; band < band_count; ++band) {
    for (uint32_t i = 0; i < rectangle_count; ++i) {
      Transfer::Rectangle rectangle = rectangles[i];
      rectangle.y_pixels += band * GetStripMergeBandRows(key);
      if (Transfer::AddRectangle(rectangle, nullptr, &cutout)) {
        return true;
      }
    }
  }
  return false;
}

void RenderTargetCache::SplitOwnershipRange(uint32_t tile) {
  tile &= edram_tile_count_ - 1;
  auto it = std::prev(ownership_ranges_.upper_bound(tile));
  if (it->first != tile) {
    ownership_ranges_.emplace_hint(std::next(it), tile, it->second);
    it->second.end_tiles = tile;
  }
}

void RenderTargetCache::MergeSameOwnershipRanges() {
  for (auto it = ownership_ranges_.begin(); it != ownership_ranges_.end();) {
    auto it_next = std::next(it);
    if (it_next != ownership_ranges_.end() &&
        it->second.end_tiles == it_next->first &&
        it_next->second.AreOwnersSame(it->second)) {
      it->second.end_tiles = it_next->second.end_tiles;
      ownership_ranges_.erase(it_next);
      continue;
    }
    it = it_next;
  }
}

void RenderTargetCache::MaterializeStripMergeTwinsInResolve(uint32_t base,
                                                            uint32_t row_length,
                                                            uint32_t rows,
                                                            uint32_t pitch) {
  if (!row_length || !rows) {
    return;
  }
  base &= edram_tile_count_ - 1;
  uint32_t end = base + (rows - 1) * pitch + std::min(row_length, pitch);
  std::vector<RenderTargetKey> keys;
  auto collect = [&](uint32_t extent_start, uint32_t extent_end) {
    ForEachOwnershipRangeInExtent(
        extent_start, extent_end, [&](uint32_t, const OwnershipRange& range) {
          if (IsStripMergeEnded(range.render_target)) {
            keys.push_back(range.render_target);
          }
          return true;
        });
  };
  collect(base, std::min(end, edram_tile_count_));
  if (end > edram_tile_count_) {
    collect(0, std::min(end - edram_tile_count_, base));
  }
  for (RenderTargetKey key : keys) {
    MaterializeStripMergeTwin(key);
  }
}

}  // namespace gpu
}  // namespace xe
