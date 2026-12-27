/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_METAL_EDRAM_MODEL_H_
#define XENIA_GPU_METAL_EDRAM_MODEL_H_

#include <cstdint>
#include <span>
#include <vector>

namespace xe {
namespace gpu {
namespace metal {

// What the textures of the render targets hold of the EDRAM tiles they own.
// Clears and copies between render targets wait here until a pass needs them.
//
// 1. Whatever writes a render target replaces what was known of the pixels.
// 2. A copy of a value is the value, a copy of a copy one of the first source.
// 3. Copies out of a texture are made before anything is written to it.
// 4. A pass is planned for all its attachments together, before it begins and
//    again before a draw if they took or cleared anything since, or another
//    render target took anything from them.
// 5. A draw is noted before the next take. What it is sure to overwrite is only
//    undefined if it is really drawn.
// 6. Whatever else reads a texture, such as a resolve or a snapshot, has what
//    waits in it made first. Whatever else writes to it is noted like a draw.
// 7. Tiles count as owned by a render target until every take of them from it,
//    or with its host depth, is told, though RenderTargetCache::Update changes
//    the owners before. What isn't owned is given up, and a take would get
//    nothing.
namespace edram_model {

// Half open, in guest pixels.
struct Rect {
  uint32_t left = 0, top = 0, right = 0, bottom = 0;
  bool IsEmpty() const { return left >= right || top >= bottom; }
  uint64_t Area() const {
    return IsEmpty() ? 0 : uint64_t(right - left) * (bottom - top);
  }
  Rect Intersect(const Rect& other) const;
  bool operator==(const Rect& other) const = default;
};

enum Planes : uint8_t {
  kPlaneColor = 1 << 0,
  kPlaneDepth = 1 << 1,
  kPlaneStencil = 1 << 2,
};

// How the tiles of a render target, counted from its first one, lie in its
// texture.
struct Layout {
  uint32_t pitch_tiles = 0;
  uint32_t tile_width = 0;
  uint32_t tile_height = 0;
  bool is_64bpp = false;
  // The texture has room for.
  uint32_t tile_count = 0;
  Rect GetBounds() const;
  // A run of tiles as rectangles, returning how many. It doesn't wrap.
  static constexpr uint32_t kMaxRects = 3;
  uint32_t GetRects(uint32_t first_tile, uint32_t run_tiles,
                    Rect* rects_out) const;
};

// The two 32-bit halves of a 64bpp pixel, or twice a 32bpp one. The depth is
// what a host depth texture gets if the bits aren't exact enough.
struct Value {
  uint64_t bits = 0;
  float host_depth = 0.0f;
  bool has_host_depth = false;
  bool operator==(const Value& other) const = default;
};

class Target;

// The same tiles of another render target's texture, tile_offset further on in
// it, as they were after this write to it. Once a copy is in the texture, the
// render target may be gone, and another one be at its address.
struct Source {
  Target* target = nullptr;
  int32_t tile_offset = 0;
  uint64_t write = 0;
  bool operator==(const Source& other) const = default;
  bool IsUnchanged() const;
};

struct Piece {
  enum class Content : uint8_t { kUndefined, kValue, kCopy };
  Rect rect;
  uint8_t planes = 0;
  Content content = Content::kUndefined;
  // The texture has it already. It is still known to be this.
  bool in_texture = false;
  // The copy has all bits of its source, and the host depth beyond them.
  bool keeps_bits = false;
  bool keeps_host_depth = false;
  // The copy is of the colors rather than of the bits.
  bool converts_values = false;
  // The copy in the texture has only the depth of its source still.
  bool is_stencil_changed = false;
  Value value;
  Source source;
  // A copy into depth keeps this one's where its bits are those of the source.
  Source host_depth_source;
  bool IsWaiting() const {
    return !in_texture && content != Content::kUndefined;
  }
};

class Target {
 public:
  // Nothing is in the texture of a new one yet. Tiles it takes that no render
  // target has had need a value.
  Target(const Layout& layout, uint8_t planes);
  Target(const Target&) = delete;
  Target& operator=(const Target&) = delete;
  ~Target();

  const Layout& layout() const { return layout_; }
  // The last one, by a number no other write to any render target has.
  uint64_t write() const { return write_; }
  // Disjoint in each plane. Pixels in none are in the texture.
  const std::vector<Piece>& pieces() const { return pieces_; }
  // Those with copies waiting for this one's texture.
  const std::vector<Target*>& readers() const { return readers_; }

  // The texture has room for more tiles. Nothing is in those yet.
  void Grow(uint32_t tile_count);

  // A clear that waits.
  void SetValue(const Rect& rect, uint8_t planes, const Value& value);
  // Nothing reads the pixels before they are overwritten.
  void SetUndefined(const Rect& rect, uint8_t planes);
  // The texture was written there, with the value if it is known. False if
  // something that is lost now still waited, there or in the readers. Of color,
  // the stencil is the bits that are the stencil in depth.
  bool NoteWritten(const Rect& rect, uint8_t planes,
                   const Value* value = nullptr);

  // Counted from the first tile of each render target, and split where one of
  // them wraps around the EDRAM.
  struct TileRun {
    uint32_t first_tile = 0;
    uint32_t tile_count = 0;
    uint32_t source_first_tile = 0;
    uint32_t host_depth_first_tile = 0;
  };
  // Tiles change their owner to this render target.
  struct Taking {
    // All from the one source. Several may take the same tiles of it, as the
    // bands of a strip-merged render target do.
    std::span<const TileRun> runs;
    Target* source = nullptr;
    Target* host_depth_source = nullptr;
    // The texture can hold all the source's has besides the host depth, with
    // the precision and resolution it has there, and the host depth.
    bool keeps_bits = false;
    bool keeps_host_depth = false;
    // Known only now, as it depends on the blending of the draw
    // (IsTransferValueConverted7e3And8888). Doesn't keep the bits then.
    bool converts_values = false;
    // Its tiles are taken once more later (StripMergeCarry).
    bool source_is_taken_again = false;
  };
  // Returns the render target whose waiting content has to be made first, all
  // of it, and nothing changes. Null if taken.
  Target* Take(const Taking& taking);

  // Nobody asks for the pixels outside.
  void KeepOnly(const Rect& owned);
  // Up to the last pixel that waits, for a pass that makes all of them.
  Rect GetWaitingArea() const;
  // At the end of a pass, whether nothing reads what is in the texture then, as
  // nobody owns it or something else waits there. A clear that follows the pass
  // is noted before. If so, it must not be stored, as copies made of it no
  // longer match. What is owned is as for an attachment.
  bool DropDeadStore(const Rect& owned);

 private:
  friend struct PassPlan;

  void Cut(const Rect& rect, uint8_t planes);
  void Add(Piece piece);
  void UpdateSources();
  // Whether making the copy gives what it was noted for.
  bool IsValid(const Piece& piece) const;
  bool IsWaitingFor(const Target* target) const;
  // The content all the pixels of the run have in common, or null.
  const Piece* FindCommon(const Rect* rects, uint32_t rect_count) const;
  bool IsAnyWaiting(const Rect* rects, uint32_t rect_count) const;

  Layout layout_;
  const uint8_t planes_;
  static uint64_t last_write_;
  uint64_t write_ = ++last_write_;
  // Of the pieces, to notice a plan made before the last one.
  uint64_t changes_ = 0;
  std::vector<Piece> pieces_;
  // Those whose readers this one is among.
  std::vector<Target*> sources_;
  std::vector<Target*> readers_;
};

// What a pass that loads and stores the area does with what waits in its
// attachments. Nothing changes before it begins, so one that can't be encoded
// may be planned in another way.
struct PassPlan {
  // Without a load all of the texture is lost, also outside the area.
  enum class Load : uint8_t { kLoad, kClear, kDontCare };
  struct PlaneLoad {
    Load load = Load::kLoad;
    Value clear_value;
  };
  struct Attachment {
    Attachment(Target& target, const Rect& owned, const Rect& owned_bits)
        : target(&target), owned(owned), owned_bits(owned_bits), kept(owned) {}

    Target* target;
    // All the pixels it owns are in here, and those it may be asked for the
    // host depth of, though the bits are another one's (see rule 7). The pass
    // doesn't keep what is outside.
    Rect owned;
    // Without those with the host depth alone. A clear at the load may take it,
    // as it is only more exact where the bits still agree with it.
    Rect owned_bits;
    // Whether a load can clear to the bits that wait. If not, they are drawn.
    bool can_clear_at_load = true;

    PlaneLoad color_or_depth;
    PlaneLoad stencil;
    // What is owned, or only the bits if the load clears the rest.
    Rect kept;
    // What is drawn ahead of the guest's draws.
    std::vector<Piece> draws;
    // One of them has the depth from before the pass as its host depth, which
    // was put elsewhere then, or stays in a texture this pass replaces.
    bool draws_read_own_depth = false;
    // Everything the render target owns is drawn or waits after the beginning.
    bool can_replace_texture = false;
    // Set by who does it, before the pass begins.
    bool replaces_texture = false;
    // Of the target when it was planned, 0 if it isn't.
    uint64_t changes = 0;
  };

  Rect area;
  // It has begun, so nothing is left to the loads.
  bool is_open = false;
  std::vector<Attachment> attachments;

  // Returns the render target whose waiting content has to be made first, in a
  // pass that isn't this one: it reads a texture this one writes. Null if
  // planned.
  Target* Plan();
  // What waited in the area is in the textures then. False if something was
  // written to a source since its copy was noted, or the plan is an old one or
  // of another area.
  bool Begin() const;

 private:
  static PlaneLoad GetLoad(const Attachment& attachment, const Rect& area,
                           uint8_t planes);

  Rect planned_area_;
};

}  // namespace edram_model
}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_METAL_EDRAM_MODEL_H_
