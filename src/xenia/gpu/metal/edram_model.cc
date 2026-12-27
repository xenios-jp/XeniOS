/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/metal/edram_model.h"

#include <algorithm>

#include "xenia/base/assert.h"
#include "xenia/base/math.h"

namespace xe {
namespace gpu {
namespace metal {
namespace edram_model {

namespace {

// More than this, and what the textures already have is forgotten.
constexpr size_t kMaxPieces = 32;

bool IsSameContent(const Piece& a, const Piece& b) {
  return a.content == b.content && a.in_texture == b.in_texture &&
         a.keeps_bits == b.keeps_bits &&
         a.keeps_host_depth == b.keeps_host_depth &&
         a.converts_values == b.converts_values &&
         a.is_stencil_changed == b.is_stencil_changed && a.value == b.value &&
         a.source == b.source && a.host_depth_source == b.host_depth_source;
}

// The same samples in the pixels of another layout with the same tiles in each
// row. False if they aren't whole pixels there.
bool ToLayout(const Rect& rect, const Layout& from, const Layout& to,
              Rect& rect_out) {
  auto scale = [](uint32_t& edge, uint32_t from_size, uint32_t to_size) {
    const bool is_whole = !(edge * to_size % from_size);
    edge = edge * to_size / from_size;
    return is_whole;
  };
  rect_out = rect;
  return scale(rect_out.left, from.tile_width, to.tile_width) &&
         scale(rect_out.right, from.tile_width, to.tile_width) &&
         scale(rect_out.top, from.tile_height, to.tile_height) &&
         scale(rect_out.bottom, from.tile_height, to.tile_height);
}

// Whether two disjoint rectangles are one, returned in a.
bool Join(Rect& a, const Rect& b) {
  const Rect bounds = {std::min(a.left, b.left), std::min(a.top, b.top),
                       std::max(a.right, b.right),
                       std::max(a.bottom, b.bottom)};
  if (bounds.Area() != a.Area() + b.Area()) {
    return false;
  }
  a = bounds;
  return true;
}

}  // namespace

Rect Rect::Intersect(const Rect& other) const {
  return {std::max(left, other.left), std::max(top, other.top),
          std::min(right, other.right), std::min(bottom, other.bottom)};
}

Rect Layout::GetBounds() const {
  return {0, 0, pitch_tiles * tile_width,
          (tile_count + pitch_tiles - 1) / pitch_tiles * tile_height};
}

uint32_t Layout::GetRects(uint32_t first_tile, uint32_t run_tiles,
                          Rect* rects_out) const {
  uint32_t count = 0;
  const uint32_t end_tile = first_tile + run_tiles;
  assert_true(end_tile <= tile_count);
  while (first_tile < end_tile) {
    const uint32_t row = first_tile / pitch_tiles;
    const uint32_t x = first_tile % pitch_tiles;
    // A part of a row, or all the whole rows that follow.
    const uint32_t rows =
        x ? 1 : std::max((end_tile - first_tile) / pitch_tiles, uint32_t(1));
    const uint32_t width = std::min(end_tile - first_tile, pitch_tiles - x);
    rects_out[count++] = {x * tile_width, row * tile_height,
                          (x + width) * tile_width, (row + rows) * tile_height};
    first_tile += rows > 1 ? rows * pitch_tiles : width;
  }
  return count;
}

uint64_t Target::last_write_ = 0;

bool Source::IsUnchanged() const { return target->write() == write; }

bool Target::IsValid(const Piece& piece) const {
  // Its own depth below a waiting copy isn't written before the copy is made.
  return piece.content != Piece::Content::kCopy ||
         (piece.source.IsUnchanged() &&
          (!piece.host_depth_source.target ||
           piece.host_depth_source.target == this ||
           piece.host_depth_source.IsUnchanged()));
}

Target::Target(const Layout& layout, uint8_t planes)
    : layout_(layout), planes_(planes) {
  SetUndefined(layout.GetBounds(), planes);
}

Target::~Target() {
  assert_true(readers_.empty());
  pieces_.clear();
  UpdateSources();
}

void Target::Grow(uint32_t tile_count) {
  Rect rows = layout_.GetBounds();
  rows.top = rows.bottom;
  layout_.tile_count = tile_count;
  rows.bottom = layout_.GetBounds().bottom;
  SetUndefined(rows, planes_);
}

void Target::SetValue(const Rect& rect, uint8_t planes, const Value& value) {
  Cut(rect, planes);
  Piece piece;
  piece.rect = rect;
  piece.planes = planes;
  piece.content = Piece::Content::kValue;
  piece.value = value;
  Add(piece);
  UpdateSources();
}

void Target::SetUndefined(const Rect& rect, uint8_t planes) {
  Cut(rect, planes);
  Piece piece;
  piece.rect = rect;
  piece.planes = planes;
  Add(piece);
  UpdateSources();
}

bool Target::NoteWritten(const Rect& rect, uint8_t planes, const Value* value) {
  write_ = ++last_write_;
  bool is_known = false, was_waiting = false;
  for (const Piece& piece : pieces_) {
    if ((piece.planes & (planes_ & planes ? planes : planes_)) &&
        !piece.rect.Intersect(rect).IsEmpty()) {
      is_known = true;
      was_waiting |= piece.IsWaiting();
    }
  }
  if (!is_known && !value) {
    return readers_.empty();
  }
  std::vector<Piece> kept;
  if (planes == kPlaneStencil && !(planes_ & kPlaneStencil)) {
    assert_null(value);
    planes = planes_;
    for (Piece piece : pieces_) {
      if (piece.content == Piece::Content::kCopy && piece.in_texture &&
          piece.keeps_bits) {
        piece.rect = piece.rect.Intersect(rect);
        piece.is_stencil_changed = true;
        kept.push_back(piece);
      }
    }
  }
  Cut(rect, planes);
  for (const Piece& piece : kept) {
    Add(piece);
  }
  if (value) {
    Piece piece;
    piece.rect = rect;
    piece.planes = planes;
    piece.content = Piece::Content::kValue;
    piece.in_texture = true;
    piece.value = *value;
    Add(piece);
  }
  UpdateSources();
  return !was_waiting && readers_.empty();
}

bool Target::IsWaitingFor(const Target* target) const {
  return std::any_of(sources_.cbegin(), sources_.cend(),
                     [&](const Target* source) {
                       return source == target || source->IsWaitingFor(target);
                     });
}

Target* Target::Take(const Taking& taking) {
  Target& source = *taking.source;
  assert_true(&source != this);
  assert_false(taking.converts_values && taking.keeps_bits);
  Target* host_depth_source = taking.host_depth_source;
  if (host_depth_source == &source) {
    host_depth_source = nullptr;
  }

  std::vector<Piece> copies, carried;
  for (const TileRun& run : taking.runs) {
    Rect rects[Layout::kMaxRects], source_rects[Layout::kMaxRects];
    const uint32_t rect_count =
        layout_.GetRects(run.first_tile, run.tile_count, rects);
    const uint32_t source_rect_count = source.layout_.GetRects(
        run.source_first_tile, run.tile_count, source_rects);
    const int32_t tile_offset =
        int32_t(run.source_first_tile) - int32_t(run.first_tile);
    // Whole rows apart, the pieces only move. With MSAA, a pixel is a block of
    // those without.
    const bool same_rows = layout_.pitch_tiles == source.layout_.pitch_tiles &&
                           layout_.is_64bpp == source.layout_.is_64bpp &&
                           !(tile_offset % int32_t(layout_.pitch_tiles));

    Source host_depth;
    if (host_depth_source) {
      host_depth = {
          host_depth_source,
          int32_t(run.host_depth_first_tile) - int32_t(run.first_tile),
          host_depth_source->write_};
      assert_true(host_depth_source != this || !host_depth.tile_offset);
      Rect host_depth_rects[Layout::kMaxRects];
      const uint32_t host_depth_rect_count =
          host_depth_source->layout_.GetRects(run.host_depth_first_tile,
                                              run.tile_count, host_depth_rects);
      if (host_depth_source->IsAnyWaiting(host_depth_rects,
                                          host_depth_rect_count)) {
        return host_depth_source;
      }
    }

    // What this one gets of a piece of the source, or false for whatever the
    // source's texture has.
    auto carry = [&](const Piece& from, Piece& to) {
      to = from;
      to.in_texture = false;
      if (from.planes == source.planes_) {
        to.planes = planes_;
      } else if (source.planes_ != planes_) {
        return false;
      }
      if (from.content == Piece::Content::kUndefined) {
        return true;
      }
      // The conversion is of the source's format, whatever was copied into it.
      if (taking.converts_values) {
        return false;
      }
      if (from.content == Piece::Content::kValue) {
        to.value.has_host_depth &= taking.keeps_host_depth;
        // Where the bits agree, the depth of the other source is more exact.
        return !host_depth_source &&
               (layout_.is_64bpp == source.layout_.is_64bpp ||
                uint32_t(from.value.bits) == uint32_t(from.value.bits >> 32));
      }
      if (!from.keeps_bits) {
        return false;
      }
      to.source.tile_offset += tile_offset;
      to.keeps_bits = taking.keeps_bits;
      to.keeps_host_depth &= taking.keeps_host_depth;
      if (from.source.target == this) {
        // Back to where it came from, with the host depth it still has.
        to.host_depth_source = Source();
        if (from.is_stencil_changed) {
          to.planes &= kPlaneDepth;
        }
        const bool is_same_tile = !to.source.tile_offset;
        // A copy of the stencil, drawn since, reads the depth with it. The one
        // in the texture would only have to be loaded.
        const bool is_stencil_copied =
            from.in_texture && from.planes == kPlaneDepth &&
            !host_depth_source &&
            std::none_of(source.pieces_.cbegin(), source.pieces_.cend(),
                         [&](const Piece& piece) {
                           return (piece.planes & kPlaneStencil) &&
                                  !piece.rect.Intersect(from.rect).IsEmpty();
                         });
        // Both textures have it now if the copy was made.
        to.in_texture = from.in_texture;
        to.source = {&source, tile_offset, source.write_};
        return to.planes && is_same_tile && !is_stencil_copied &&
               from.source.write == write_ &&
               (from.in_texture || source.IsValid(from)) &&
               (!(planes_ & kPlaneDepth) || host_depth_source == this ||
                (!host_depth_source && to.keeps_host_depth));
      }
      if (from.in_texture) {
        return false;
      }
      // A copy from depth to depth has the host depth too, which was lost here.
      if ((planes_ & from.source.target->planes_ & kPlaneDepth) &&
          !to.keeps_host_depth) {
        return false;
      }
      if (!taking.keeps_host_depth) {
        to.host_depth_source = Source();
      } else if (to.host_depth_source.target) {
        to.host_depth_source.tile_offset += tile_offset;
        if (to.host_depth_source.target == &source) {
          to.host_depth_source.write = source.write_;
        }
      }
      if (host_depth_source) {
        to.host_depth_source = host_depth;
      }
      // Its own is only safe below the copy that replaces it.
      return to.host_depth_source.target != this ||
             !to.host_depth_source.tile_offset;
    };

    // Depth and color have the halves of a tile swapped, so only whole tiles in
    // width are the same pixels in both.
    const bool swaps_halves = (source.planes_ ^ planes_) & kPlaneColor;
    auto is_same = [&](const Rect& rect) {
      return !swaps_halves || !(rect.left % layout_.tile_width ||
                                rect.right % layout_.tile_width);
    };

    for (uint32_t i = 0; i < rect_count; ++i) {
      Piece& copy = copies.emplace_back();
      copy.rect = rects[i];
      copy.planes = planes_;
      copy.content = Piece::Content::kCopy;
      copy.keeps_bits = taking.keeps_bits;
      copy.keeps_host_depth = taking.keeps_host_depth;
      copy.converts_values = taking.converts_values;
      copy.source = {&source, tile_offset, source.write_};
      copy.host_depth_source = host_depth;
    }
    if (same_rows) {
      for (const Piece& from : source.pieces_) {
        for (uint32_t i = 0; i < rect_count; ++i) {
          const Rect source_rect = from.rect.Intersect(source_rects[i]);
          if (source_rect.IsEmpty()) {
            continue;
          }
          Rect rect;
          Piece to;
          const bool is_whole =
              ToLayout(source_rect, source.layout_, layout_, rect);
          const uint32_t moved = rects[i].top - source_rects[i].top /
                                                    source.layout_.tile_height *
                                                    layout_.tile_height;
          rect.top += moved;
          rect.bottom += moved;
          if (is_whole && is_same(rect) && carry(from, to)) {
            to.rect = rect;
            carried.push_back(to);
          } else if (from.IsWaiting()) {
            return &source;
          }
        }
      }
    } else if (!source.pieces_.empty()) {
      const uint32_t source_pitch = source.layout_.pitch_tiles;
      Rect part[Layout::kMaxRects];
      uint32_t part_count = 0;
      auto find_common = [&](uint32_t first, uint32_t count) {
        part_count =
            source.layout_.GetRects(run.source_first_tile + first, count, part);
        return source.FindCommon(part, part_count);
      };
      for (uint32_t first = 0; first < run.tile_count;) {
        uint32_t count = run.tile_count - first;
        const Piece* common = find_common(first, count);
        if (!common) {
          // Not all of it, but maybe whole rows of the source.
          count =
              std::min(count, source_pitch - (run.source_first_tile + first) %
                                                 source_pitch);
          common = find_common(first, count);
          while (common && first + count < run.tile_count) {
            const uint32_t row =
                std::min(run.tile_count - first - count, source_pitch);
            const Piece* const next = find_common(first + count, row);
            if (!next || !IsSameContent(*common, *next)) {
              break;
            }
            count += row;
          }
        }
        Piece to;
        if (common && carry(*common, to)) {
          const uint32_t to_count =
              layout_.GetRects(run.first_tile + first, count, part);
          for (uint32_t i = 0; i < to_count; ++i) {
            to.rect = part[i];
            carried.push_back(to);
          }
        } else {
          part_count = source.layout_.GetRects(run.source_first_tile + first,
                                               count, part);
          if (source.IsAnyWaiting(part, part_count)) {
            return &source;
          }
        }
        first += count;
      }
    }
  }

  // Two waiting for each other could never be made.
  auto is_circle = [&](const Target* target) {
    return target && target != this && target->IsWaitingFor(this);
  };
  uint64_t copied = 0;
  for (const Piece& copy : copies) {
    copied += copy.rect.Area() * xe::bit_count(copy.planes);
  }
  for (const Piece& piece : carried) {
    copied -= piece.rect.Area() * xe::bit_count(piece.planes);
    if (piece.source.target != &source &&
        (is_circle(piece.source.target) ||
         is_circle(piece.host_depth_source.target))) {
      return &source;
    }
  }
  if (copied && is_circle(&source)) {
    return &source;
  }
  if (is_circle(host_depth_source)) {
    return host_depth_source;
  }

  for (const Piece& copy : copies) {
    Cut(copy.rect, copy.planes);
    Add(copy);
  }
  for (const Piece& piece : carried) {
    Cut(piece.rect, piece.planes);
    if (piece.source.target != &source || piece.in_texture) {
      Add(piece);
    }
  }
  UpdateSources();
  // Color, or depth of another format, leaves the host depth with the depth
  // texture that had it. Depth of the same format has it from now on.
  if (!taking.source_is_taken_again &&
      ((source.planes_ & kPlaneColor) || taking.keeps_host_depth)) {
    for (const TileRun& run : taking.runs) {
      Rect rects[Layout::kMaxRects];
      const uint32_t rect_count =
          source.layout_.GetRects(run.source_first_tile, run.tile_count, rects);
      for (uint32_t i = 0; i < rect_count; ++i) {
        source.SetUndefined(rects[i], source.planes_);
      }
    }
  }
  return nullptr;
}

Target* PassPlan::Plan() {
  for (Attachment& attachment : attachments) {
    attachment.changes = 0;
    // Also one that is attached itself: it would read what the pass draws to.
    if (!attachment.target->readers_.empty()) {
      return attachment.target->readers_.front();
    }
  }
  for (Attachment& attachment : attachments) {
    const Target& target = *attachment.target;
    attachment.color_or_depth = attachment.stencil = PlaneLoad();
    attachment.draws.clear();
    attachment.draws_read_own_depth = false;
    auto loads = [&](uint8_t planes, const PlaneLoad& plane) {
      return (target.planes_ & planes) && plane.load == Load::kLoad;
    };
    auto get_loads = [&]() {
      attachment.color_or_depth =
          GetLoad(attachment, area, target.planes_ & ~kPlaneStencil);
      attachment.stencil =
          GetLoad(attachment, area, target.planes_ & kPlaneStencil);
    };
    attachment.kept = attachment.owned;
    if (!is_open) {
      get_loads();
      if (attachment.color_or_depth.load == Load::kLoad &&
          attachment.owned != attachment.owned_bits) {
        attachment.kept = attachment.owned_bits;
        get_loads();
        if (attachment.color_or_depth.load != Load::kClear) {
          attachment.kept = attachment.owned;
          get_loads();
        }
      }
    }
    attachment.can_replace_texture =
        !is_open && !loads(kPlaneStencil, attachment.stencil) &&
        !loads(uint8_t(~kPlaneStencil), attachment.color_or_depth);
    for (const Piece& piece : target.pieces_) {
      const bool is_waiting = piece.IsWaiting();
      const bool reads_own_depth =
          is_waiting && piece.host_depth_source.target == &target;
      const Rect in_area =
          piece.rect.Intersect(attachment.kept).Intersect(area);
      if (in_area.IsEmpty()) {
        continue;
      }
      // A clear at the load is also over what the texture had.
      auto is_drawn = [&](const PlaneLoad& load) {
        return load.load == Load::kClear &&
                       piece.content == Piece::Content::kValue
                   ? !(piece.value == load.clear_value)
                   : is_waiting;
      };
      Piece draw = piece;
      draw.rect = in_area;
      draw.planes =
          (is_drawn(attachment.color_or_depth) ? piece.planes & ~kPlaneStencil
                                               : 0) |
          (is_drawn(attachment.stencil) ? piece.planes & kPlaneStencil : 0);
      if (draw.planes) {
        if (reads_own_depth && is_open) {
          return attachment.target;
        }
        attachment.draws_read_own_depth |= reads_own_depth;
        attachment.draws.push_back(draw);
      }
    }
  }
  for (Attachment& attachment : attachments) {
    attachment.changes = attachment.target->changes_;
  }
  planned_area_ = area;
  return nullptr;
}

bool PassPlan::Begin() const {
  bool is_valid = area == planned_area_;
  for (const Attachment& attachment : attachments) {
    Target& target = *attachment.target;
    is_valid &=
        target.readers_.empty() && target.changes_ == attachment.changes;
    assert_true(attachment.can_replace_texture || !attachment.replaces_texture);
    target.KeepOnly(attachment.kept);
    std::vector<Piece> made;
    for (const Piece& piece : target.pieces_) {
      Piece in_area = piece;
      in_area.rect = piece.rect.Intersect(area);
      if (!in_area.rect.IsEmpty()) {
        is_valid &= !piece.IsWaiting() || target.IsValid(piece);
        in_area.in_texture |= piece.IsWaiting();
        made.push_back(in_area);
      }
    }
    if (attachment.replaces_texture) {
      // Besides what waits, the new texture only has what this pass draws.
      std::vector<Piece> waiting;
      for (const Piece& piece : target.pieces_) {
        if (piece.IsWaiting()) {
          waiting.push_back(piece);
        }
      }
      target.pieces_.clear();
      target.SetUndefined(target.layout_.GetBounds(), target.planes_);
      for (const Piece& piece : waiting) {
        target.Cut(piece.rect, piece.planes);
        target.Add(piece);
      }
    }
    target.Cut(area, target.planes_);
    for (const Piece& piece : made) {
      target.Add(piece);
    }
    target.UpdateSources();
    if (attachment.kept != attachment.owned) {
      const Rect all = target.layout_.GetBounds();
      for (const Rect& cleared :
           {Rect{0, 0, all.right, attachment.kept.top},
            Rect{0, attachment.kept.bottom, all.right, all.bottom}}) {
        if (!cleared.IsEmpty()) {
          // Nobody owns the stencil, so it is what the texture has.
          target.NoteWritten(cleared, target.planes_);
          target.NoteWritten(cleared, kPlaneDepth,
                             &attachment.color_or_depth.clear_value);
        }
      }
    }
    if (!attachment.draws.empty() || attachment.replaces_texture ||
        attachment.color_or_depth.load != Load::kLoad ||
        attachment.stencil.load != Load::kLoad) {
      target.write_ = ++Target::last_write_;
    }
  }
  return is_valid;
}

Rect Target::GetWaitingArea() const {
  Rect area;
  for (const Piece& piece : pieces_) {
    if (piece.IsWaiting()) {
      area.right = std::max(area.right, piece.rect.right);
      area.bottom = std::max(area.bottom, piece.rect.bottom);
    }
  }
  return area;
}

bool Target::DropDeadStore(const Rect& owned) {
  KeepOnly(owned);
  if (!readers_.empty()) {
    return false;
  }
  for (uint8_t plane : {kPlaneColor, kPlaneDepth, kPlaneStencil}) {
    if (!(planes_ & plane)) {
      continue;
    }
    uint64_t replaced = 0;
    for (const Piece& piece : pieces_) {
      if ((piece.planes & plane) && !piece.in_texture &&
          piece.host_depth_source.target != this) {
        replaced += piece.rect.Area();
      }
    }
    if (replaced != layout_.GetBounds().Area()) {
      return false;
    }
  }
  write_ = ++last_write_;
  return true;
}

void Target::KeepOnly(const Rect& owned) {
  const Rect all = layout_.GetBounds();
  const Rect kept = owned.Intersect(all);
  if (kept.IsEmpty()) {
    SetUndefined(all, planes_);
    return;
  }
  for (const Rect& outside :
       {Rect{0, 0, all.right, kept.top},
        Rect{0, kept.bottom, all.right, all.bottom},
        Rect{0, kept.top, kept.left, kept.bottom},
        Rect{kept.right, kept.top, all.right, kept.bottom}}) {
    if (!outside.IsEmpty()) {
      SetUndefined(outside, planes_);
    }
  }
}

void Target::Cut(const Rect& rect, uint8_t planes) {
  ++changes_;
  const size_t count = pieces_.size();
  size_t kept = 0;
  for (size_t i = 0; i < count; ++i) {
    const Piece piece = pieces_[i];
    const Rect cut = piece.rect.Intersect(rect);
    if (cut.IsEmpty() || !(piece.planes & planes)) {
      pieces_[kept++] = piece;
      continue;
    }
    auto keep = [&](const Rect& rest, uint8_t rest_planes) {
      if (!rest.IsEmpty() && rest_planes) {
        pieces_.push_back(piece);
        pieces_.back().rect = rest;
        pieces_.back().planes = rest_planes;
        if (!(rest_planes & kPlaneDepth)) {
          pieces_.back().host_depth_source = Source();
        }
      }
    };
    const Rect& all = piece.rect;
    keep({all.left, all.top, all.right, cut.top}, piece.planes);
    keep({all.left, cut.bottom, all.right, all.bottom}, piece.planes);
    keep({all.left, cut.top, cut.left, cut.bottom}, piece.planes);
    keep({cut.right, cut.top, all.right, cut.bottom}, piece.planes);
    keep(cut, piece.planes & ~planes);
  }
  pieces_.erase(pieces_.begin() + kept, pieces_.begin() + count);
}

void Target::Add(Piece piece) {
  if (piece.rect.IsEmpty() || !piece.planes) {
    return;
  }
  for (size_t i = 0; i < pieces_.size();) {
    if (pieces_[i].planes == piece.planes && IsSameContent(pieces_[i], piece) &&
        Join(piece.rect, pieces_[i].rect)) {
      pieces_.erase(pieces_.begin() + i);
      i = 0;
    } else {
      ++i;
    }
  }
  if (pieces_.size() >= kMaxPieces) {
    std::erase_if(pieces_,
                  [](const Piece& known) { return !known.IsWaiting(); });
  }
  pieces_.push_back(piece);
}

void Target::UpdateSources() {
  std::vector<Target*> sources;
  auto add = [&](Target* target) {
    if (target && target != this &&
        std::find(sources.cbegin(), sources.cend(), target) == sources.cend()) {
      sources.push_back(target);
    }
  };
  for (const Piece& piece : pieces_) {
    if (piece.IsWaiting() && piece.content == Piece::Content::kCopy) {
      add(piece.source.target);
      add(piece.host_depth_source.target);
    }
  }
  for (Target* target : sources_) {
    if (std::find(sources.cbegin(), sources.cend(), target) == sources.cend()) {
      std::erase(target->readers_, this);
    }
  }
  for (Target* target : sources) {
    if (std::find(sources_.cbegin(), sources_.cend(), target) ==
        sources_.cend()) {
      target->readers_.push_back(this);
    }
  }
  sources_ = std::move(sources);
}

const Piece* Target::FindCommon(const Rect* rects, uint32_t rect_count) const {
  const Piece* common = nullptr;
  for (uint32_t i = 0; i < rect_count; ++i) {
    uint64_t covered = 0;
    for (const Piece& piece : pieces_) {
      const Rect rect = piece.rect.Intersect(rects[i]);
      if (rect.IsEmpty()) {
        continue;
      }
      if (piece.planes != planes_ ||
          (common && !IsSameContent(*common, piece))) {
        return nullptr;
      }
      common = &piece;
      covered += rect.Area();
    }
    if (covered != rects[i].Area()) {
      return nullptr;
    }
  }
  return common;
}

bool Target::IsAnyWaiting(const Rect* rects, uint32_t rect_count) const {
  for (const Piece& piece : pieces_) {
    for (uint32_t i = 0; piece.IsWaiting() && i < rect_count; ++i) {
      if (!piece.rect.Intersect(rects[i]).IsEmpty()) {
        return true;
      }
    }
  }
  return false;
}

PassPlan::PlaneLoad PassPlan::GetLoad(const Attachment& attachment,
                                      const Rect& area, uint8_t planes) {
  PlaneLoad load;
  uint64_t not_loaded = 0, largest_value = 0;
  for (const Piece& piece : attachment.target->pieces_) {
    if (!(piece.planes & planes)) {
      continue;
    }
    const Rect owned = piece.rect.Intersect(attachment.kept);
    const uint64_t size = owned.Intersect(area).Area();
    const bool is_cleared =
        attachment.can_clear_at_load && piece.content == Piece::Content::kValue;
    if (!piece.in_texture || is_cleared) {
      not_loaded += size;
    }
    if (!piece.in_texture &&
        piece.host_depth_source.target != attachment.target) {
      not_loaded += owned.Area() - size;
    }
    if (is_cleared && size > largest_value) {
      largest_value = size;
      load.clear_value = piece.value;
    }
  }
  if (not_loaded == attachment.kept.Area()) {
    load.load = largest_value ? Load::kClear : Load::kDontCare;
  }
  return load;
}

}  // namespace edram_model
}  // namespace metal
}  // namespace gpu
}  // namespace xe
