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

DECLARE_bool(strip_merge_log);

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
    std::vector<Transfer>& transfers, uint32_t start_tiles, uint32_t end_tiles,
    RenderTargetKey dest, RenderTarget* source,
    RenderTarget* host_depth_source) {
  uint32_t band_count = strip_merge_bands_.count;
  // A strip-merged render target of an ended session is the EDRAM as that
  // session left it, in one band, the same for every strip as anything not
  // strip-merged (ChangeOwnership has given the source and the host depth
  // source one such band or none).
  const StripMergePending* pending = GetStripMergePending(source->key());
  if (!pending && host_depth_source) {
    pending = GetStripMergePending(host_depth_source->key());
  }
  // One band, or two by row (EndStripMerge): one transfer per band.
  StripMergePendingPiece pieces[kMaxStripMergePendingPieces];
  auto get_pieces = [&](uint32_t pieces_start_tiles,
                        uint32_t pieces_end_tiles) {
    if (pending) {
      return GetStripMergePendingPieces(*pending, pieces_start_tiles,
                                        pieces_end_tiles, pieces);
    }
    pieces[0] = {pieces_start_tiles, pieces_end_tiles, 0};
    return uint32_t(1);
  };
  bool source_merged =
      source->key().strip_merged && GetStripMergePendingBand(source->key()) < 0;
  if (source_merged &&
      (!host_depth_source || host_depth_source->key().strip_merged)) {
    // Each band from the same band.
    transfers.emplace_back(start_tiles, end_tiles, source, host_depth_source);
    return;
  }
  // Anything not strip-merged is the same for every strip, but its addressing
  // wraps around the EDRAM, so it fills one band per transfer.
  auto append_bands = [&](uint32_t band_start_tiles, uint32_t band_end_tiles) {
    uint32_t piece_count = get_pieces(band_start_tiles, band_end_tiles);
    for (uint32_t band = 0; band < band_count; ++band) {
      for (uint32_t piece_index = 0; piece_index < piece_count; ++piece_index) {
        const StripMergePendingPiece& piece = pieces[piece_index];
        Transfer& transfer = transfers.emplace_back(
            piece.start_tiles, piece.end_tiles, source, host_depth_source);
        transfer.band_first = uint8_t(band);
        transfer.band_count = 1;
        if (pending) {
          transfer.source_band_shift =
              int8_t(int32_t(piece.band) - int32_t(band));
        }
      }
    }
  };
  if (source_merged) {
    append_bands(start_tiles, end_tiles);
    return;
  }
  // The first claim of the tiles in a merged session takes the EDRAM as it
  // was before the session, which is what the first strip starts with. The
  // later strips start with what the strip before leaves: the carry of the
  // previous merged session, where there is one, band k - 1 of its
  // strip-merged owner, unwritten since (strip_merge_alt).
  uint32_t position = start_tiles;
  auto append_without_carry = [&](uint32_t range_end_tiles) {
    append_bands(position, range_end_tiles);
    strip_merge_starts_without_carry_.emplace_back(position, range_end_tiles);
    position = range_end_tiles;
  };
  for (const StripMergeCarry& carry : strip_merge_carries_) {
    if (carry.end_tiles <= position || carry.start_tiles >= end_tiles) {
      continue;
    }
    if (carry.start_tiles > position) {
      append_without_carry(carry.start_tiles);
    }
    uint32_t piece_end_tiles = std::min(carry.end_tiles, end_tiles);
    auto carry_it = render_targets_.find(carry.owner);
    if (carry.owner != dest && carry_it != render_targets_.end() &&
        carry_it->second && carry_it->second == carry.render_target) {
      uint32_t piece_count = get_pieces(position, piece_end_tiles);
      for (uint32_t piece_index = 0; piece_index < piece_count; ++piece_index) {
        const StripMergePendingPiece& piece = pieces[piece_index];
        Transfer& first_band = transfers.emplace_back(
            piece.start_tiles, piece.end_tiles, source, host_depth_source);
        first_band.band_first = 0;
        first_band.band_count = 1;
        first_band.source_band_shift = int8_t(piece.band);
      }
      // A depth carry into a depth render target is its own host depth, not
      // to lose the host precision. Into color, the guest bits are the same
      // without, and the transfer can be drawn in the destination's pass.
      RenderTarget* carry_rt = carry_it->second;
      Transfer& later_bands = transfers.emplace_back(
          position, piece_end_tiles, carry_rt,
          carry.owner.is_depth && dest.is_depth ? carry_rt : nullptr);
      later_bands.band_first = 1;
      later_bands.band_count = uint8_t(band_count - 1);
      later_bands.source_band_shift = -1;
      position = piece_end_tiles;
    } else {
      append_without_carry(piece_end_tiles);
    }
  }
  if (position < end_tiles) {
    append_without_carry(end_tiles);
  }
}

void RenderTargetCache::ConsumeStripMergeCarries(
    RenderTargetKey dest, uint32_t start_tiles, uint32_t end_tiles,
    const Transfer::Rectangle* clear_cutout) {
  if (start_tiles >= end_tiles) {
    return;
  }
  std::vector<StripMergeCarry> remaining;
  remaining.reserve(strip_merge_carries_.size() + 1);
  for (const StripMergeCarry& carry : strip_merge_carries_) {
    if (carry.end_tiles <= start_tiles || carry.start_tiles >= end_tiles) {
      remaining.push_back(carry);
      continue;
    }
    if (!dest.strip_merged) {
      const uint32_t taken_start = std::max(carry.start_tiles, start_tiles);
      const uint32_t taken_end = std::min(carry.end_tiles, end_tiles);
      if (!clear_cutout ||
          GetRangeRectangles(taken_start, taken_end, dest, dest.Is64bpp(),
                             nullptr, clear_cutout)) {
        strip_merge_first_strip_starts_.push_back(
            {dest, taken_start, taken_end});
      }
    }
    if (carry.start_tiles < start_tiles) {
      remaining.push_back(
          {carry.start_tiles, start_tiles, carry.owner, carry.render_target});
    }
    if (carry.end_tiles > end_tiles) {
      remaining.push_back(
          {end_tiles, carry.end_tiles, carry.owner, carry.render_target});
    }
  }
  strip_merge_carries_ = std::move(remaining);
}

const char* RenderTargetCache::BeginStripMerge(uint32_t band_count,
                                               uint32_t band_tile_rows,
                                               uint32_t last_band_tile_rows) {
  if (GetPath() != Path::kHostRenderTargets) {
    return "the render targets aren't host ones";
  }
  if (IsDrawResolutionScaled()) {
    return "the draw resolution is scaled";
  }
  if (band_count < 2 || !band_tile_rows) {
    return "no bands";
  }
  if (band_count > StripMerge::kMaxStrips) {
    return "more strips than merged render targets have bands";
  }
  if (!SetStripMergeBands(band_count, band_tile_rows)) {
    return "bands of another shape than the render targets in use";
  }
  strip_merge_first_strip_copies_.clear();
  strip_merge_placed_targets_.clear();
  strip_merge_first_strip_starts_.clear();
  strip_merge_starts_without_carry_.clear();
  // The keys whose previous render target holds a carry draw to their other
  // one in this session.
  strip_merge_alt_keys_.clear();
  for (const StripMergeCarry& carry : strip_merge_carries_) {
    RenderTargetKey session_key = carry.owner;
    session_key.strip_merge_alt ^= 1;
    if (std::find(strip_merge_alt_keys_.cbegin(), strip_merge_alt_keys_.cend(),
                  session_key) == strip_merge_alt_keys_.cend()) {
      strip_merge_alt_keys_.push_back(session_key);
    }
  }
  // A render target an ended session left in the ownership, that this one
  // would draw to, moves into its twin first.
  PruneStripMergePending();
  std::vector<RenderTargetKey> drawn_again;
  for (const StripMergePending& pending : strip_merge_pending_) {
    if (GetStripMergeSessionKey(pending.key) == pending.key) {
      drawn_again.push_back(pending.key);
    }
  }
  for (RenderTargetKey key : drawn_again) {
    MaterializeStripMergeTwin(key, "drawn again");
  }
  strip_merge_active_ = true;
  strip_merge_last_band_tile_rows_ =
      last_band_tile_rows < band_tile_rows ? last_band_tile_rows : 0;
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
    if (!strip_merge_carries_.empty()) {
      return false;
    }
    PruneStripMergePending();
    while (!strip_merge_pending_.empty()) {
      MaterializeStripMergeTwin(strip_merge_pending_.front().key,
                                "bands of another shape");
    }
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
    strip_merge_first_strip_copies_.clear();
    strip_merge_placed_targets_.clear();
    strip_merge_first_strip_starts_.clear();
    strip_merge_starts_without_carry_.clear();
  }
  strip_merge_bands_.count = band_count;
  strip_merge_bands_.tile_rows = band_tile_rows;
  return true;
}

bool RenderTargetCache::SeedStripMergeCarry(uint32_t band, uint32_t band_count,
                                            uint32_t band_tile_rows,
                                            uint32_t pitch_tiles_at_32bpp,
                                            xenos::MsaaSamples msaa_samples) {
  if (!band) {
    strip_merge_carries_.clear();
  }
  auto fail = [this]() {
    strip_merge_carries_.clear();
    return false;
  };
  // As BeginStripMerge refuses.
  if (strip_merge_active_ || GetPath() != Path::kHostRenderTargets ||
      IsDrawResolutionScaled() || band_count < 2 || !band_tile_rows ||
      band_count > StripMerge::kMaxStrips || band + 1 >= band_count ||
      !SetStripMergeBands(band_count, band_tile_rows)) {
    return fail();
  }
  PruneStripMergePending();
  // The ranges the strip leaves to the strip surface's render targets.
  std::vector<StripMergeCarry> seeds;
  for (const auto& range_pair : ownership_ranges_) {
    RenderTargetKey key = range_pair.second.render_target;
    if (key.IsEmpty() || key.strip_merged ||
        key.pitch_tiles_at_32bpp != pitch_tiles_at_32bpp ||
        key.msaa_samples != msaa_samples || key.Is64bpp()) {
      continue;
    }
    auto source_it = render_targets_.find(key);
    if (source_it == render_targets_.end() || !source_it->second) {
      continue;
    }
    if (!seeds.empty() && seeds.back().owner == key &&
        seeds.back().end_tiles == range_pair.first) {
      seeds.back().end_tiles = range_pair.second.end_tiles;
    } else {
      seeds.push_back({range_pair.first, range_pair.second.end_tiles, key,
                       source_it->second});
    }
  }
  if (!band) {
    // The strip-merged render target of each key that isn't the EDRAM of an
    // ended session takes the carry.
    for (const StripMergeCarry& seed : seeds) {
      RenderTargetKey carry_key = seed.owner;
      carry_key.strip_merged = 1;
      carry_key.strip_merge_alt = 0;
      if (GetStripMergePendingBand(carry_key) >= 0) {
        carry_key.strip_merge_alt = 1;
        if (GetStripMergePendingBand(carry_key) >= 0) {
          MaterializeStripMergeTwin(carry_key, "a carry");
        }
      }
      RenderTarget* carry_rt = GetOrCreateRenderTarget(carry_key, false);
      if (!carry_rt) {
        return fail();
      }
      strip_merge_carries_.push_back(
          {seed.start_tiles, seed.end_tiles, carry_key, carry_rt});
    }
  } else {
    // Every strip leaves the same ranges to the same render targets, or the
    // bands aren't one strip's each. A later strip draws with its window
    // offset in the EDRAM base, so its render targets differ in the base
    // only; the transfers take the tiles wherever they are in them.
    if (seeds.size() != strip_merge_carries_.size()) {
      return fail();
    }
    for (size_t i = 0; i < seeds.size(); ++i) {
      const StripMergeCarry& carry = strip_merge_carries_[i];
      RenderTargetKey carry_key = seeds[i].owner;
      carry_key.base_tiles = carry.owner.base_tiles;
      carry_key.next_period = carry.owner.next_period;
      carry_key.strip_merged = 1;
      carry_key.strip_merge_alt = carry.owner.strip_merge_alt;
      auto carry_it = render_targets_.find(carry.owner);
      if (seeds[i].start_tiles != carry.start_tiles ||
          seeds[i].end_tiles != carry.end_tiles || carry_key != carry.owner ||
          carry_it == render_targets_.end() ||
          carry_it->second != carry.render_target) {
        return fail();
      }
    }
  }
  // One set of transfers per destination. Depth takes the host depth of the
  // same render target, as a twin does (MaterializeStripMergeTwin).
  std::vector<Transfer> transfers;
  std::vector<bool> done(seeds.size(), false);
  for (size_t i = 0; i < seeds.size(); ++i) {
    if (done[i]) {
      continue;
    }
    RenderTarget* dest = strip_merge_carries_[i].render_target;
    transfers.clear();
    for (size_t j = i; j < seeds.size(); ++j) {
      if (done[j] || strip_merge_carries_[j].render_target != dest) {
        continue;
      }
      done[j] = true;
      RenderTarget* source = seeds[j].render_target;
      Transfer& transfer = transfers.emplace_back(
          seeds[j].start_tiles, seeds[j].end_tiles, source,
          seeds[j].owner.is_depth ? source : nullptr);
      transfer.band_first = uint8_t(band);
      transfer.band_count = 1;
    }
    if (!PerformStripMergeTransfers(dest, transfers)) {
      XELOGE("Strip merge: failed to seed the carry in {}",
             dest->key().GetDebugName());
      return fail();
    }
  }
  return true;
}

void RenderTargetCache::NoteStripMergePlacedDraw(bool first_strip_only) {
  if (!strip_merge_active_) {
    return;
  }
  std::vector<RenderTarget*>& targets = first_strip_only
                                            ? strip_merge_first_strip_copies_
                                            : strip_merge_placed_targets_;
  auto note = [&](RenderTarget* render_target) {
    if (render_target && !render_target->key().strip_merged &&
        std::find(targets.cbegin(), targets.cend(), render_target) ==
            targets.cend()) {
      targets.push_back(render_target);
    }
  };
  if (last_update_depth_clear_owner_) {
    // The used ones are still those of the draw before.
    note(last_update_depth_clear_owner_);
    return;
  }
  for (RenderTarget* render_target : last_update_used_render_targets_) {
    note(render_target);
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
  auto carry_it = render_targets_.find(carry_key);
  auto is_carried = [&](uint32_t position, uint32_t carried_end_tiles) {
    // Sorted by the start.
    for (const StripMergeCarry& carry : strip_merge_carries_) {
      if (carry.end_tiles <= position) {
        continue;
      }
      if (carry.start_tiles > position || carry.owner != carry_key ||
          carry_it == render_targets_.end() || !carry_it->second ||
          carry_it->second != carry.render_target) {
        return false;
      }
      position = carry.end_tiles;
      if (position >= carried_end_tiles) {
        return true;
      }
    }
    return false;
  };
  return ForEachOwnershipRangeInExtent(
      start_tiles, end_tiles,
      [&](uint32_t range_start_tiles, const OwnershipRange& range) {
        return range.render_target == key ||
               is_carried(std::max(range_start_tiles, start_tiles),
                          std::min(range.end_tiles, end_tiles));
      });
}

bool RenderTargetCache::HasStripMergeFirstStripStart(RenderTargetKey key,
                                                     uint32_t start_tiles,
                                                     uint32_t end_tiles) const {
  return std::any_of(strip_merge_first_strip_starts_.cbegin(),
                     strip_merge_first_strip_starts_.cend(),
                     [&](const StripMergeFirstStripStart& start) {
                       return start.render_target == key &&
                              start.start_tiles < end_tiles &&
                              start.end_tiles > start_tiles;
                     });
}

bool RenderTargetCache::TookStripMergeFirstStripStart(
    RenderTarget* const* render_targets) const {
  if (!strip_merge_active_ || strip_merge_first_strip_starts_.empty()) {
    return false;
  }
  for (uint32_t i = 0; i < 1 + xenos::kMaxColorRenderTargets; ++i) {
    if (!render_targets[i]) {
      continue;
    }
    if (HasStripMergeFirstStripStart(render_targets[i]->key(), 0,
                                     edram_tile_count_)) {
      return true;
    }
    for (const Transfer& transfer : last_update_transfers_[i]) {
      if (HasStripMergeFirstStripStart(transfer.source->key(),
                                       transfer.start_tiles,
                                       transfer.end_tiles)) {
        return true;
      }
    }
  }
  return false;
}

void RenderTargetCache::CheckStripMergeTransfers(
    uint32_t overwritten_mask, const Transfer::Rectangle& overwritten) {
  if (!strip_merge_active_) {
    return;
  }
  auto is_placed = [this](const RenderTarget* render_target) {
    return std::find(strip_merge_placed_targets_.cbegin(),
                     strip_merge_placed_targets_.cend(),
                     render_target) != strip_merge_placed_targets_.cend();
  };
  auto is_first_strip_copy = [this](const RenderTarget* render_target) {
    return std::find(strip_merge_first_strip_copies_.cbegin(),
                     strip_merge_first_strip_copies_.cend(),
                     render_target) != strip_merge_first_strip_copies_.cend();
  };
  for (uint32_t i = 0; i < 1 + xenos::kMaxColorRenderTargets; ++i) {
    RenderTarget* dest = last_update_accumulated_render_targets_[i];
    if (!dest) {
      continue;
    }
    if (!dest->key().strip_merged && !strip_merge_first_strip_starts_.empty()) {
      // Another surface takes them on, and a draw over all of a range leaves
      // nothing of it.
      for (const Transfer& transfer : last_update_transfers_[i]) {
        const size_t start_count = strip_merge_first_strip_starts_.size();
        for (size_t j = 0; j < start_count; ++j) {
          const StripMergeFirstStripStart start =
              strip_merge_first_strip_starts_[j];
          if (start.render_target == transfer.source->key() &&
              start.start_tiles < transfer.end_tiles &&
              start.end_tiles > transfer.start_tiles) {
            const uint32_t start_tiles =
                std::max(start.start_tiles, transfer.start_tiles);
            const uint32_t end_tiles =
                std::min(start.end_tiles, transfer.end_tiles);
            // Once, however often two surfaces take them from each other.
            if (std::none_of(strip_merge_first_strip_starts_.cbegin(),
                             strip_merge_first_strip_starts_.cend(),
                             [&](const StripMergeFirstStripStart& known) {
                               return known.render_target == dest->key() &&
                                      known.start_tiles <= start_tiles &&
                                      known.end_tiles >= end_tiles;
                             })) {
              strip_merge_first_strip_starts_.push_back(
                  {dest->key(), start_tiles, end_tiles});
            }
          }
        }
      }
      if (overwritten_mask & (uint32_t(1) << i)) {
        std::erase_if(strip_merge_first_strip_starts_,
                      [&](const StripMergeFirstStripStart& start) {
                        return start.render_target == dest->key() &&
                               !GetRangeRectangles(
                                   start.start_tiles, start.end_tiles,
                                   start.render_target,
                                   start.render_target.Is64bpp(), nullptr,
                                   &overwritten);
                      });
      }
    }
    std::vector<Transfer>& transfers = last_update_transfers_[i];
    if (dest->key().strip_merged) {
      // The first strip's band may take back what the first strip drew through
      // another surface. The other strips drew their own rows there, which
      // nothing has, unless they are the same.
      auto is_later_band = [](const Transfer& transfer) {
        return transfer.band_first || transfer.band_count != 1;
      };
      if (std::none_of(transfers.cbegin(), transfers.cend(), is_later_band)) {
        continue;
      }
      std::vector<Transfer> taken;
      for (const Transfer& transfer : transfers) {
        if (!is_later_band(transfer)) {
          taken.push_back(transfer);
          continue;
        }
        if (HasStripMergeFirstStripStart(transfer.source->key(),
                                         transfer.start_tiles,
                                         transfer.end_tiles)) {
          strip_merge_->Fail(
              "what the first strip starts with, around a draw through another "
              "surface");
          return;
        }
        const bool placed = is_placed(transfer.source);
        if (!placed && !is_first_strip_copy(transfer.source)) {
          taken.push_back(transfer);
          continue;
        }
        const StripMergeClear* clear =
            placed ? nullptr : FindStripMergeClear(transfer.source);
        if (!clear ||
            !TakeStripMergeClear(*clear, transfer.source->key(), dest,
                                 edram_tile_count_, transfer, taken)) {
          strip_merge_->Fail(
              "a draw over the strip's rows through another surface");
          return;
        }
      }
      transfers = std::move(taken);
      continue;
    }
    for (const Transfer& transfer : transfers) {
      bool source_is_copy = is_first_strip_copy(transfer.source);
      if (is_placed(transfer.source) && !is_placed(dest)) {
        strip_merge_placed_targets_.push_back(dest);
      }
      // What an ended session left has every strip's rows as the EDRAM does.
      RenderTargetKey source_key = transfer.source->key();
      if ((source_is_copy || (source_key.strip_merged &&
                              GetStripMergePendingBand(source_key) < 0)) &&
          !is_first_strip_copy(dest)) {
        strip_merge_first_strip_copies_.push_back(dest);
      }
    }
    // Drawn over all of it, nothing of that is left. A draw that isn't every
    // strip's is noted after this (NoteStripMergePlacedDraw).
    if ((overwritten_mask & (uint32_t(1) << i)) &&
        (is_placed(dest) || is_first_strip_copy(dest)) &&
        std::none_of(ownership_ranges_.cbegin(), ownership_ranges_.cend(),
                     [&](const auto& range_pair) {
                       return range_pair.second.render_target == dest->key() &&
                              GetRangeRectangles(
                                  range_pair.first, range_pair.second.end_tiles,
                                  dest->key(), dest->key().Is64bpp(), nullptr,
                                  &overwritten);
                     })) {
      std::erase(strip_merge_placed_targets_, dest);
      std::erase(strip_merge_first_strip_copies_, dest);
    }
  }
}

RenderTargetCache::Transfer::Rectangle RenderTargetCache::GetTouchedRectangle(
    float left, float top, float right, float bottom,
    const draw_util::Scissor& scissor) {
  // A pixel the edge is inside of may have samples on either side of it.
  auto cut = [](float low, float high, uint32_t offset, uint32_t extent,
                uint32_t& start_out, uint32_t& length_out) {
    const float end = float(offset + extent);
    const float start = std::clamp(std::floor(low), float(offset), end);
    start_out = uint32_t(start);
    length_out = uint32_t(std::clamp(std::ceil(high), start, end) - start);
  };
  Transfer::Rectangle touched;
  cut(left, right, scissor.offset[0], scissor.extent[0], touched.x_pixels,
      touched.width_pixels);
  cut(top, bottom, scissor.offset[1], scissor.extent[1], touched.y_pixels,
      touched.height_pixels);
  return touched;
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
        source_key.strip_merged && GetStripMergePendingBand(source_key) < 0;
    source_key.msaa_samples = render_target.key().msaa_samples;
    source_key.strip_merged = 0;
    source_key.strip_merge_alt = 0;
    if (!merged || source_key != render_target.key() ||
        transfer.host_depth_source ||
        (clear.taken_from && clear.taken_from != transfer.source)) {
      continue;
    }
    clear.taken_from = transfer.source;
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
    if (!untouched || dest != clear.taken_from ||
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
  std::vector<ResolveCopyDumpRectangle> rectangles;
  GetResolveCopyRectanglesToDump(base, row_length, rows, pitch, rectangles);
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
  bool own_rows =
      strip_merge_active_ &&
      std::any_of(strip_merge_carries_.cbegin(), strip_merge_carries_.cend(),
                  [&](const StripMergeCarry& carry) {
                    return is_read(carry.start_tiles, carry.end_tiles);
                  });
  for (const ResolveCopyDumpRectangle& rectangle : rectangles) {
    RenderTargetKey key = rectangle.render_target->key();
    own_rows |=
        strip_merge_->IsBanded(key.pitch_tiles_at_32bpp, key.msaa_samples) ||
        std::any_of(strip_merge_first_strip_starts_.cbegin(),
                    strip_merge_first_strip_starts_.cend(),
                    [&](const StripMergeFirstStripStart& start) {
                      return start.render_target == key &&
                             is_read(start.start_tiles, start.end_tiles);
                    });
    for (const std::vector<RenderTarget*>* targets :
         {&strip_merge_first_strip_copies_, &strip_merge_placed_targets_}) {
      own_rows |= std::find(targets->cbegin(), targets->cend(),
                            rectangle.render_target) != targets->cend();
    }
  }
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
    const uint32_t first = start_tiles, end = range.end_tiles;
    auto is_target = [key](const RenderTarget* render_target) {
      return render_target->key() == key;
    };
    if (HasStripMergeFirstStripStart(key, first, end) ||
        std::any_of(strip_merge_first_strip_copies_.cbegin(),
                    strip_merge_first_strip_copies_.cend(), is_target) ||
        std::any_of(strip_merge_placed_targets_.cbegin(),
                    strip_merge_placed_targets_.cend(), is_target)) {
      strip_merge_->Fail("what the strips leave in another surface");
      return;
    }
    if (std::any_of(strip_merge_starts_without_carry_.cbegin(),
                    strip_merge_starts_without_carry_.cend(),
                    [&](const std::pair<uint32_t, uint32_t>& start) {
                      return start.first < end && start.second > first;
                    })) {
      strip_merge_->Fail("what the later strips find of another surface");
      return;
    }
  }
}

void RenderTargetCache::EndStripMerge(uint32_t band, bool carry,
                                      uint32_t band_tile_rows) {
  if (!strip_merge_active_) {
    return;
  }
  strip_merge_active_ = false;
  strip_merge_last_band_tile_rows_ = 0;
  uint32_t band_count = strip_merge_bands_.count;
  carry = carry && band + 1 == band_count;
  PruneStripMergePending();
  // The ones of earlier sessions keep their bands.
  std::vector<RenderTargetKey> merged_keys;
  auto note_key = [&](RenderTargetKey key) {
    if (key.strip_merged && GetStripMergePendingBand(key) < 0 &&
        std::find(merged_keys.cbegin(), merged_keys.cend(), key) ==
            merged_keys.cend()) {
      merged_keys.push_back(key);
    }
  };
  ForEachEdramOwner(note_key);
  std::vector<StripMergeCarry> carries;
  bool replaced = false;
  for (RenderTargetKey key : merged_keys) {
    auto source_it = render_targets_.find(key);
    RenderTarget* source =
        source_it != render_targets_.end() ? source_it->second : nullptr;
    if (!source) {
      // Nothing to read.
      replaced |= ReplaceOwnershipKey(key, RenderTargetKey());
      continue;
    }
    strip_merge_pending_.push_back(
        {key, band,
         band && band_tile_rows < strip_merge_bands_.tile_rows ? band_tile_rows
                                                               : 0});
    // The ranges it owns are carried: the next session reads its bands in
    // place.
    if (!carry) {
      continue;
    }
    for (const auto& range_pair : ownership_ranges_) {
      const OwnershipRange& range = range_pair.second;
      if (range.render_target != key) {
        continue;
      }
      if (!carries.empty() && carries.back().owner == key &&
          carries.back().end_tiles == range_pair.first) {
        carries.back().end_tiles = range.end_tiles;
      } else {
        carries.push_back({range_pair.first, range.end_tiles, key, source});
      }
    }
  }
  if (replaced) {
    MergeSameOwnershipRanges();
  }
  std::sort(carries.begin(), carries.end(),
            [](const StripMergeCarry& a, const StripMergeCarry& b) {
              return a.start_tiles < b.start_tiles;
            });
  strip_merge_carries_ = std::move(carries);
  // Nothing bound may still refer to a strip-merged render target.
  are_accumulated_render_targets_valid_ = false;
  std::memset(last_update_accumulated_render_targets_, 0,
              sizeof(last_update_accumulated_render_targets_));
  std::memset(last_update_used_render_targets_, 0,
              sizeof(last_update_used_render_targets_));
}

int32_t RenderTargetCache::GetStripMergePendingBand(RenderTargetKey key) const {
  if (!key.strip_merged) {
    return -1;
  }
  for (const StripMergePending& pending : strip_merge_pending_) {
    if (pending.key == key) {
      return int32_t(pending.band);
    }
  }
  return -1;
}

const RenderTargetCache::StripMergePending*
RenderTargetCache::GetStripMergePending(RenderTargetKey key) const {
  if (!key.strip_merged) {
    return nullptr;
  }
  for (const StripMergePending& pending : strip_merge_pending_) {
    if (pending.key == key) {
      return &pending;
    }
  }
  return nullptr;
}

uint32_t RenderTargetCache::GetStripMergePendingPieces(
    const StripMergePending& pending, uint32_t start_tiles, uint32_t end_tiles,
    StripMergePendingPiece* pieces_out) const {
  uint32_t count = 0;
  auto emit = [&](uint32_t piece_start, uint32_t piece_end, uint32_t band) {
    if (piece_start >= piece_end) {
      return;
    }
    if (count && pieces_out[count - 1].band == band &&
        pieces_out[count - 1].end_tiles == piece_start) {
      pieces_out[count - 1].end_tiles = piece_end;
      return;
    }
    assert_true(count < kMaxStripMergePendingPieces);
    pieces_out[count++] = {piece_start, piece_end, band};
  };
  if (!pending.band || !pending.band_tile_rows) {
    emit(start_tiles, end_tiles, pending.band);
    return count;
  }
  // The rows below the last strip's, of the key's first band (the tiles it
  // owns), may wrap around the EDRAM end.
  uint32_t pitch_tiles = pending.key.GetPitchTiles();
  uint32_t below_start =
      (pending.key.base_tiles + pending.band_tile_rows * pitch_tiles) &
      (edram_tile_count_ - 1);
  uint32_t below_length = std::min(
      (strip_merge_bands_.tile_rows - pending.band_tile_rows) * pitch_tiles,
      edram_tile_count_);
  uint32_t below_end = below_start + below_length;
  std::pair<uint32_t, uint32_t> below[2];
  uint32_t below_count = 0;
  if (below_end > edram_tile_count_) {
    below[below_count++] = {0, below_end - edram_tile_count_};
    below[below_count++] = {below_start, edram_tile_count_};
  } else {
    below[below_count++] = {below_start, below_end};
  }
  uint32_t position = start_tiles;
  for (uint32_t i = 0; i < below_count; ++i) {
    uint32_t piece_start = std::max(below[i].first, position);
    uint32_t piece_end = std::min(below[i].second, end_tiles);
    if (piece_start >= piece_end) {
      continue;
    }
    emit(position, piece_start, pending.band);
    emit(piece_start, piece_end, pending.band - 1);
    position = piece_end;
  }
  emit(position, end_tiles, pending.band);
  return count;
}

bool RenderTargetCache::AreStripMergePendingBandsSame(
    const StripMergePending& a, const StripMergePending& b) const {
  if (a.band != b.band) {
    return false;
  }
  bool a_split = a.band && a.band_tile_rows;
  bool b_split = b.band && b.band_tile_rows;
  if (!a_split && !b_split) {
    return true;
  }
  if (a_split != b_split) {
    return false;
  }
  auto below = [this](const StripMergePending& pending) {
    uint32_t pitch_tiles = pending.key.GetPitchTiles();
    return std::make_pair(
        (pending.key.base_tiles + pending.band_tile_rows * pitch_tiles) &
            (edram_tile_count_ - 1),
        pitch_tiles);
  };
  return a.band_tile_rows == b.band_tile_rows && below(a) == below(b);
}

void RenderTargetCache::PruneStripMergePending() {
  strip_merge_pending_.erase(
      std::remove_if(
          strip_merge_pending_.begin(), strip_merge_pending_.end(),
          [this](const StripMergePending& pending) {
            for (const auto& range_pair : ownership_ranges_) {
              const OwnershipRange& range = range_pair.second;
              if (range.render_target == pending.key ||
                  range.depth_bits_target == pending.key ||
                  range.host_depth_render_target_unorm24 == pending.key ||
                  range.host_depth_render_target_float24 == pending.key) {
                return false;
              }
            }
            return true;
          }),
      strip_merge_pending_.end());
}

void RenderTargetCache::MaterializeStripMergeTwin(RenderTargetKey key,
                                                  const char* reason) {
  auto pending_it = std::find_if(
      strip_merge_pending_.begin(), strip_merge_pending_.end(),
      [key](const StripMergePending& pending) { return pending.key == key; });
  if (pending_it == strip_merge_pending_.end()) {
    return;
  }
  StripMergePending pending = *pending_it;
  strip_merge_pending_.erase(pending_it);
  auto source_it = render_targets_.find(key);
  RenderTarget* source =
      source_it != render_targets_.end() ? source_it->second : nullptr;
  RenderTargetKey twin_key = key;
  twin_key.strip_merged = 0;
  twin_key.strip_merge_alt = 0;
  RenderTarget* twin =
      source ? GetOrCreateRenderTarget(twin_key, false) : nullptr;
  // Depth copies take the host depth from the same render target, so it
  // keeps its host precision.
  RenderTarget* host_depth_source = key.is_depth ? source : nullptr;
  // Every range the strip-merged render target is in, as the owner or as the
  // holder of depth, moves to the twin, from band `band`.
  std::vector<Transfer> transfers;
  uint32_t tile_count = 0;
  for (const auto& range_pair : ownership_ranges_) {
    const OwnershipRange& range = range_pair.second;
    if (!source ||
        (range.render_target != key && range.depth_bits_target != key &&
         range.host_depth_render_target_unorm24 != key &&
         range.host_depth_render_target_float24 != key)) {
      continue;
    }
    tile_count += range.end_tiles - range_pair.first;
    // One band, or two by row (EndStripMerge).
    StripMergePendingPiece pieces[kMaxStripMergePendingPieces];
    uint32_t piece_count = GetStripMergePendingPieces(pending, range_pair.first,
                                                      range.end_tiles, pieces);
    for (uint32_t piece_index = 0; piece_index < piece_count; ++piece_index) {
      const StripMergePendingPiece& piece = pieces[piece_index];
      if (!transfers.empty() &&
          transfers.back().end_tiles == piece.start_tiles &&
          transfers.back().source_band_shift == int8_t(piece.band)) {
        transfers.back().end_tiles = piece.end_tiles;
      } else {
        Transfer& transfer = transfers.emplace_back(
            piece.start_tiles, piece.end_tiles, source, host_depth_source);
        transfer.source_band_shift = int8_t(piece.band);
      }
    }
  }
  if (cvars::strip_merge_log) {
    XELOGI("Strip merge: {} moves into its twin for {}, {} tiles",
           key.GetDebugName(), reason, tile_count);
  }
  if (twin && !transfers.empty() &&
      !PerformStripMergeTransfers(twin, transfers)) {
    XELOGE("Strip merge: failed to move {} into its twin", key.GetDebugName());
  }
  // The twin takes the strip-merged render target's place.
  ReplaceOwnershipKey(key, twin ? twin_key : RenderTargetKey());
  MergeSameOwnershipRanges();
}

void RenderTargetCache::MaterializeStripMergeTwins(const char* reason) {
  PruneStripMergePending();
  while (!strip_merge_pending_.empty()) {
    MaterializeStripMergeTwin(strip_merge_pending_.front().key, reason);
  }
}

bool RenderTargetCache::ReplaceOwnershipKey(RenderTargetKey key,
                                            RenderTargetKey replacement) {
  bool replaced = false;
  for (auto& range_pair : ownership_ranges_) {
    OwnershipRange& range = range_pair.second;
    for (RenderTargetKey* range_key :
         {&range.render_target, &range.depth_bits_target,
          &range.host_depth_render_target_unorm24,
          &range.host_depth_render_target_float24}) {
      if (*range_key == key) {
        *range_key = replacement;
        ++ownership_changes_;
        replaced = true;
      }
    }
  }
  return replaced;
}

uint32_t RenderTargetCache::GetRangeRectangles(
    uint32_t start_tiles, uint32_t end_tiles, RenderTargetKey key,
    bool is_64bpp, Transfer::Rectangle* rectangles_out,
    const Transfer::Rectangle* cutout, uint32_t band_first,
    uint32_t band_count) const {
  if (!key.strip_merged || strip_merge_bands_.count < 2) {
    return Transfer::GetRangeRectangles(start_tiles, end_tiles, key, is_64bpp,
                                        edram_tile_count_, rectangles_out,
                                        cutout);
  }
  // A strip-merged render target owns the first band's tiles, the same tiles
  // in each band, the cutout being in the whole render target.
  Transfer::Rectangle band_rectangles[Transfer::kMaxRectanglesWithoutCutout];
  uint32_t band_rectangle_count =
      Transfer::GetRangeRectangles(start_tiles, end_tiles, key, is_64bpp,
                                   edram_tile_count_, band_rectangles);
  uint32_t band_end =
      band_count ? std::min(band_first + band_count, strip_merge_bands_.count)
                 : strip_merge_bands_.count;
  uint32_t band_rows = GetStripMergeBandRows(key);
  uint32_t rectangle_count = 0;
  for (uint32_t band = band_first; band < band_end; ++band) {
    for (uint32_t i = 0; i < band_rectangle_count; ++i) {
      Transfer::Rectangle rectangle = band_rectangles[i];
      rectangle.y_pixels += band * band_rows;
      rectangle_count += Transfer::AddRectangle(
          rectangle,
          rectangles_out ? rectangles_out + rectangle_count : nullptr, cutout);
    }
  }
  return rectangle_count;
}

uint32_t RenderTargetCache::DropRectanglesWithoutData(
    RenderTargetKey key, Transfer::Rectangle* rectangles,
    uint32_t rectangle_count) const {
  if (!strip_merge_active_ || !strip_merge_last_band_tile_rows_ ||
      !key.strip_merged || strip_merge_bands_.count < 2 ||
      GetStripMergePendingBand(key) >= 0) {
    return rectangle_count;
  }
  // Each banded rectangle is inside one band.
  const uint32_t band_rows = GetStripMergeBandRows(key);
  const uint32_t frame_bottom = (strip_merge_bands_.count - 1) * band_rows +
                                band_rows / strip_merge_bands_.tile_rows *
                                    strip_merge_last_band_tile_rows_;
  uint32_t kept = 0;
  for (uint32_t i = 0; i < rectangle_count; ++i) {
    if (rectangles[i].y_pixels < frame_bottom) {
      rectangles[kept++] = rectangles[i];
    }
  }
  if (kept < rectangle_count) {
    ++strip_merge_frame_clipped_drops_;
  }
  return kept;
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

bool RenderTargetCache::IsStripMergeTwinPendingInResolve(uint32_t base,
                                                         uint32_t row_length,
                                                         uint32_t rows,
                                                         uint32_t pitch) const {
  if (strip_merge_pending_.empty() || !row_length || !rows) {
    return false;
  }
  base &= edram_tile_count_ - 1;
  uint32_t end = base + (rows - 1) * pitch + std::min(row_length, pitch);
  auto pending_in = [&](uint32_t extent_start, uint32_t extent_end) {
    return !ForEachOwnershipRangeInExtent(
        extent_start, extent_end, [&](uint32_t, const OwnershipRange& range) {
          return GetStripMergePendingBand(range.render_target) < 0;
        });
  };
  return pending_in(base, std::min(end, edram_tile_count_)) ||
         (end > edram_tile_count_ &&
          pending_in(0, std::min(end - edram_tile_count_, base)));
}

void RenderTargetCache::MaterializeStripMergeTwinsInResolve(uint32_t base,
                                                            uint32_t row_length,
                                                            uint32_t rows,
                                                            uint32_t pitch) {
  if (strip_merge_pending_.empty() || !row_length || !rows) {
    return;
  }
  base &= edram_tile_count_ - 1;
  uint32_t end = base + (rows - 1) * pitch + std::min(row_length, pitch);
  std::vector<RenderTargetKey> keys;
  auto collect = [&](uint32_t extent_start, uint32_t extent_end) {
    ForEachOwnershipRangeInExtent(
        extent_start, extent_end, [&](uint32_t, const OwnershipRange& range) {
          RenderTargetKey key = range.render_target;
          if (GetStripMergePendingBand(key) >= 0 &&
              std::find(keys.cbegin(), keys.cend(), key) == keys.cend()) {
            keys.push_back(key);
          }
          return true;
        });
  };
  collect(base, std::min(end, edram_tile_count_));
  if (end > edram_tile_count_) {
    collect(0, std::min(end - edram_tile_count_, base));
  }
  for (RenderTargetKey key : keys) {
    MaterializeStripMergeTwin(key, "a resolve");
  }
}

}  // namespace gpu
}  // namespace xe
