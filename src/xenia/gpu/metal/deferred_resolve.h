/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_METAL_DEFERRED_RESOLVE_H_
#define XENIA_GPU_METAL_DEFERRED_RESOLVE_H_

#include <array>
#include <atomic>
#include <cstdint>

namespace MTL {
class CommandBuffer;
class Texture;
}  // namespace MTL
namespace xe::gpu::metal {

// A resolve may refresh textures and write tiled guest memory. Until commit,
// its constant slice can still tell the GPU to omit a dead store or refresh.
// The command processor owns the list. Guest faults may only change the epoch.
class DeferredResolveWrites {
 public:
  // The high bit of the alias count in the compute refresh constants.
  static constexpr uint32_t kSkipStore = 1u << 23;

  struct Destination {
    uint32_t start, length;
    uint32_t base, pitch;
    uint32_t x, y, width, height;
    uint32_t format, endian;
    bool depth;

    bool Overlaps(uint32_t address, uint32_t size) const {
      return uint64_t(start) + length > address &&
             uint64_t(address) + size > start;
    }

    // Byte extent alone includes holes between rows. Require the same
    // tiled mapping and prove containment in pixel coordinates as well.
    bool Covers(const Destination& old) const {
      return base == old.base && pitch == old.pitch && format == old.format &&
             endian == old.endian && depth == old.depth && start <= old.start &&
             uint64_t(start) + length >= uint64_t(old.start) + old.length &&
             x <= old.x && y <= old.y && x + width >= old.x + old.width &&
             y + height >= old.y + old.height;
    }
  };

  // A texture refresh may be read even when its guest-memory copy isn't.
  // Only a direct, single-view replacement at the same texture offset
  // can supersede it. Views are held by the unsubmitted command buffer.
  struct Refresh {
    MTL::Texture* view = nullptr;
    uint32_t x = 0, y = 0;
    bool operator==(const Refresh&) const = default;
  };
  bool MayReadRefresh() const { return unread_count_ != 0; }
  void TextureRead(uint32_t start, uint32_t length) {
    for (uint32_t i = 0; i < count_; ++i) {
      auto& entry = pending_[i];
      if (entry.refresh.view && entry.dest.Overlaps(start, length)) {
        entry.refresh.view = nullptr;
        --unread_count_;
      }
    }
  }
  void RefreshTarget(MTL::Texture* view, uint32_t x, uint32_t y) {
    if (flag_ && direct_) {
      refresh_ = {view, x, y};
    }
  }

  void Reset() {
    unread_count_ = 0;
    count_ = 0;
    buffer_ = nullptr;
    flag_ = nullptr;
  }

  void GuestAccess() { epoch_.fetch_add(1, std::memory_order_relaxed); }

  void Read(uint32_t start, uint32_t length) {
    if (!count_ || !length) {
      return;
    }
    start &= 0x1FFFFFFFu;
    for (uint32_t i = count_; i--;) {
      if (pending_[i].dest.Overlaps(start, length)) {
        if (pending_[i].refresh.view) {
          --unread_count_;
        }
        pending_[i] = pending_[--count_];
      }
    }
  }

  // Begin before encoding. A failed attempt never cancels a pending store.
  void Begin(MTL::CommandBuffer* buffer) {
    refresh_ = {};
    direct_ = false;
    buffer_ = buffer;
    flag_ = nullptr;
    if (buffer) {
      encoding_epoch_ = epoch_.load(std::memory_order_relaxed);
    }
  }

  bool CanTrack() const { return buffer_ != nullptr; }

  void SetFlag(uint32_t* flag, uint32_t mask, bool direct = true) {
    direct_ = direct;
    flag_ = flag;
    mask_ = mask;
  }

  // Only after the complete replacement has been encoded into the same
  // unsubmitted buffer. A partial overlap makes us forget the old store.
  void Encoded(MTL::CommandBuffer* buffer, const Destination& dest,
               bool track_store) {
    if (!buffer) {
      Read(dest.start, dest.length);
      Begin(nullptr);
      return;
    }
    for (uint32_t i = count_; i--;) {
      const Store& old = pending_[i];
      if (!dest.Overlaps(old.dest.start, old.dest.length)) {
        continue;
      }
      if (old.watched && old.buffer == buffer && dest.Covers(old.dest) &&
          epoch_.load(std::memory_order_relaxed) == old.epoch) {
        *old.flag |= old.mask;
        if (old.refresh.view && old.refresh == refresh_ &&
            old.dest.x == dest.x && old.dest.y == dest.y &&
            old.dest.width == dest.width && old.dest.height == dest.height) {
          // Bit one of the tile flag, or bit six of the compute alias
          // count, skips the source read, conversion and texture writes.
          *old.flag |= old.mask == kSkipStore ? 1u << 22 : 2u;
        }
      }
      if (pending_[i].refresh.view) {
        --unread_count_;
      }
      pending_[i] = pending_[--count_];
    }
    if (track_store && buffer == buffer_ && flag_ && count_ < pending_.size()) {
      pending_[count_++] = {dest,  buffer,  flag_, mask_, encoding_epoch_,
                            false, refresh_};
      if (refresh_.view) {
        ++unread_count_;
      }
    }
    Begin(nullptr);
  }

  // IssueCopy installed the read watch over the entire destination. A
  // nonresident or unwatched write is never a cancellation candidate.
  void Watch(uint32_t start, uint32_t length) {
    if (count_) {
      Store& last = pending_[count_ - 1];
      if (last.dest.start == start && last.dest.length == length) {
        last.watched = true;
      }
    }
  }

 private:
  struct Store {
    Destination dest;
    MTL::CommandBuffer* buffer;
    uint32_t* flag;
    uint32_t mask;
    uint64_t epoch;
    bool watched;
    Refresh refresh;
  };
  uint32_t unread_count_ = 0;
  Refresh refresh_{};
  bool direct_ = false;
  std::array<Store, 32> pending_;
  uint32_t count_ = 0;
  std::atomic<uint64_t> epoch_{0};
  MTL::CommandBuffer* buffer_ = nullptr;
  uint32_t* flag_ = nullptr;
  uint32_t mask_ = 0;
  uint64_t encoding_epoch_ = 0;
};

}  // namespace xe::gpu::metal

#endif  // XENIA_GPU_METAL_DEFERRED_RESOLVE_H_
