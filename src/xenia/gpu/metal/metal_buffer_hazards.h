/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_METAL_METAL_BUFFER_HAZARDS_H_
#define XENIA_GPU_METAL_METAL_BUFFER_HAZARDS_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <variant>
#include <vector>

#include "third_party/metal-cpp/Metal/Metal.hpp"
#include "xenia/gpu/metal/metal_render_encoder_proxy.h"

namespace xe {
namespace gpu {
namespace metal {

class DeferredResolveWrites;

// Orders the GPU accesses to a buffer created without Metal hazard tracking.
// Metal tracks a whole buffer as one resource, so with tracking, any encoder
// writing any part of it waits for every earlier encoder accessing any other
// part, and the other way around. Here every encoder reports the ranges it
// accesses, and waits, with fences, only for the earlier encoders whose
// accesses overlap them.
//
// Encoders are ordered as the queue runs them: earlier encoders of the same
// command buffer, and those of command buffers already committed. An encoder
// can't wait for one in another command buffer that isn't committed yet - if
// that command buffer is committed later, it runs later, as with tracking.
// TODO(xenios-jp): without tracking, a pass of a later command buffer may start
// while an earlier one runs, so a side command buffer committed ahead of the
// open one is ordered against it only by the queue.
class MetalBufferHazards {
 public:
  // The object and mesh stages are the emulated tessellation's, the tile stage
  // that of resolves dispatched inside the guest's render pass.
  // TODO(xenios-jp): object, mesh and tile stages are named on every encoder;
  // not checked with the validation layer on a device without mesh shaders.
  static constexpr MTL::RenderStages kVertexStages =
      MTL::RenderStageVertex | MTL::RenderStageObject | MTL::RenderStageMesh;
  static constexpr MTL::RenderStages kRenderStages =
      kVertexStages | MTL::RenderStageFragment | MTL::RenderStageTile;

  class Encoder {
   public:
    Encoder() = default;
    Encoder(const Encoder&) = delete;
    Encoder& operator=(const Encoder&) = delete;
    ~Encoder() { assert_ended(); }

    // A render, compute or blit command encoder.
    template <typename CommandEncoder>
    void Begin(MetalBufferHazards& hazards, MTL::CommandBuffer* command_buffer,
               CommandEncoder* encoder) {
      assert_ended();
      hazards_ = &hazards;
      command_buffer_ = command_buffer;
      encoder_ = encoder;
    }
    // Fences of a render encoder go through the draw calls' proxy, in order
    // with the draws.
    void SetRenderProxy(MetalRenderEncoderProxy* proxy) { encoder_ = proxy; }
    // Accesses already encoded in this still-open encoder.
    bool HasAccess(uint32_t start, uint32_t length) const {
      return HasReadAccess(start, length) || HasWriteAccess(start, length);
    }
    // Writes already encoded in this still-open encoder.
    bool HasWriteAccess(uint32_t start, uint32_t length) const {
      return writes_.Overlaps(start, length);
    }
    // Reads already encoded in this still-open encoder.
    bool HasReadAccess(uint32_t start, uint32_t length) const {
      return reads_.Overlaps(start, length);
    }

    // Encodes the waits for the earlier encoders whose accesses conflict with
    // this one. Returns whether it conflicts with an earlier access by this
    // encoder, which only a barrier within the encoder can order.
    // Of a render encoder, only the stages given wait.
    bool Access(uint32_t start, uint32_t length, bool write,
                MTL::RenderStages stages = kRenderStages);
    // Orders a fence publication after the preceding buffer accesses without
    // recording a fictitious whole-buffer access. Report its actual write with
    // Access afterwards so unrelated future ranges may proceed independently.
    void OrderPreviousAccesses();
    // Encodes the fence update for the encoders after this one. Call right
    // before ending the encoder.
    void End();

   private:
    struct Range {
      uint32_t start;
      uint32_t end;
    };
    // Most ranges of an encoder are only looked at when it ends, so they're
    // kept as they come and put in order when something reads them.
    class RangeSet {
     public:
      bool empty() const { return sorted_.empty() && added_.empty(); }
      void Clear();
      void Add(uint32_t start, uint32_t end);
      bool Overlaps(uint32_t start, uint32_t length) const {
        return length && !empty() && OverlapsAny(start, length);
      }
      // Sorted and disjoint.
      const std::vector<Range>& Get() const;

     private:
      // Up to this many added ranges are inserted one by one.
      static constexpr size_t kMaxInsertedRanges = 8;

      bool OverlapsAny(uint32_t start, uint32_t length) const;

      mutable std::vector<Range> sorted_;
      mutable std::vector<Range> added_;
    };
    void Wait(MTL::Fence* fence, MTL::RenderStages stages);
    void assert_ended() const;

    MetalBufferHazards* hazards_ = nullptr;
    MTL::CommandBuffer* command_buffer_ = nullptr;
    std::variant<MetalRenderEncoderProxy*, MTL::RenderCommandEncoder*,
                 MTL::ComputeCommandEncoder*, MTL::BlitCommandEncoder*>
        encoder_;
    RangeSet reads_;
    RangeSet writes_;
    std::vector<std::pair<MTL::Fence*, MTL::RenderStages>> waited_fences_;
  };

  MetalBufferHazards(MTL::Device* device, uint32_t buffer_size,
                     DeferredResolveWrites& resolve_writes);
  MetalBufferHazards(const MetalBufferHazards&) = delete;
  MetalBufferHazards& operator=(const MetalBufferHazards&) = delete;

  // Forgets the accesses of the command buffers the GPU has completed.
  void Retire();
  // Collect unfinished command buffers accessing the range. Return false if
  // an overlapping access hasn't been submitted yet. The buffers stay
  // retained until Retire.
  bool TryCollectPendingAccesses(uint32_t start, uint32_t length,
                                 std::vector<MTL::CommandBuffer*>& out) const;
  // Includes writes in command buffers that have not been committed.
  bool HasPendingWrite(uint32_t start, uint32_t length) const {
    return HasWriteBefore(MTL::CommandBufferStatusCompleted, start, length);
  }
  // Writes by ended encoders of command buffers not committed yet. A command
  // buffer committed before them would read the range too early; writes of
  // committed ones are waited for with their fences.
  bool HasUncommittedWrite(uint32_t start, uint32_t length) const {
    return HasWriteBefore(MTL::CommandBufferStatusCommitted, start, length);
  }
  // The command buffers with recorded accesses that are committed and not
  // finished. They stay retained until Retire.
  void GetCommittedUnfinished(std::vector<MTL::CommandBuffer*>& out) const;

  // For a command buffer released without a commit - nothing in it will run.
  void Discard(MTL::CommandBuffer* command_buffer);

 private:
  static constexpr uint32_t kBlockSizeLog2 = 16;

  struct Record {
    uint32_t start;
    uint32_t end;
    MTL::Fence* fence;
  };
  struct Group {
    NS::SharedPtr<MTL::CommandBuffer> command_buffer;
    bool committed = false;
    std::vector<Record> reads;
    std::vector<Record> writes;
    std::vector<NS::SharedPtr<MTL::Fence>> fences;
  };

  Group& GetGroup(MTL::CommandBuffer* command_buffer);
  bool IsVisible(Group& group, MTL::CommandBuffer* command_buffer);
  // The end of the part of the range within the buffer, 0 if there is none.
  uint32_t GetEnd(uint32_t start, uint32_t length) const {
    return length && start < buffer_size_
               ? start + std::min(length, buffer_size_ - start)
               : 0;
  }
  // In a command buffer that hasn't reached the status yet.
  bool HasWriteBefore(MTL::CommandBufferStatus status, uint32_t start,
                      uint32_t length) const;
  static bool Overlaps(const std::vector<Record>& records, uint32_t start,
                       uint32_t end);
  static bool AnyBlock(const std::vector<uint32_t>& blocks, uint32_t start,
                       uint32_t end);
  void CountBlocks(std::vector<uint32_t>& blocks, uint32_t start, uint32_t end,
                   int32_t delta);
  void ReleaseGroup(Group& group);

  MTL::Device* device_;
  uint32_t buffer_size_;
  DeferredResolveWrites& resolve_writes_;
  std::vector<std::unique_ptr<Group>> groups_;
  // Recorded accesses touching each block, to skip the scans of the records
  // for the ranges nothing has accessed recently.
  std::vector<uint32_t> read_blocks_;
  std::vector<uint32_t> write_blocks_;
  std::vector<NS::SharedPtr<MTL::Fence>> free_fences_;
};

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_METAL_METAL_BUFFER_HAZARDS_H_
