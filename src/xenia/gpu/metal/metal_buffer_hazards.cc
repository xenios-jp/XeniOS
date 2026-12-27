/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/metal/metal_buffer_hazards.h"
#include "xenia/gpu/metal/deferred_resolve.h"

#include <algorithm>

#include "xenia/base/assert.h"

namespace xe {
namespace gpu {
namespace metal {

void MetalBufferHazards::Encoder::RangeSet::Clear() {
  sorted_.clear();
  added_.clear();
}

void MetalBufferHazards::Encoder::RangeSet::Add(uint32_t start, uint32_t end) {
  if (!added_.empty()) {
    // Draws often access the same range or the next one again.
    Range& last = added_.back();
    if (start <= last.end && end >= last.start) {
      last.start = std::min(start, last.start);
      last.end = std::max(end, last.end);
      return;
    }
  }
  added_.push_back(Range{start, end});
}

bool MetalBufferHazards::Encoder::RangeSet::OverlapsAny(uint32_t start,
                                                        uint32_t length) const {
  const std::vector<Range>& ranges = Get();
  // The first range ending after the start.
  auto it = std::upper_bound(
      ranges.begin(), ranges.end(), start,
      [](uint32_t value, const Range& range) { return value < range.end; });
  return it != ranges.end() && it->start < uint64_t(start) + length;
}

const std::vector<MetalBufferHazards::Encoder::Range>&
MetalBufferHazards::Encoder::RangeSet::Get() const {
  if (added_.empty()) {
    return sorted_;
  }
  if (added_.size() <= kMaxInsertedRanges) {
    for (Range range : added_) {
      // Merge with every range overlapping or adjacent to the new one.
      auto first = std::lower_bound(
          sorted_.begin(), sorted_.end(), range.start,
          [](const Range& other, uint32_t value) { return other.end < value; });
      auto last = first;
      while (last != sorted_.end() && last->start <= range.end) {
        range.start = std::min(range.start, last->start);
        range.end = std::max(range.end, last->end);
        ++last;
      }
      if (first == last) {
        sorted_.insert(first, range);
        continue;
      }
      *first = range;
      sorted_.erase(first + 1, last);
    }
  } else {
    auto starts_before = [](const Range& a, const Range& b) {
      return a.start < b.start;
    };
    std::sort(added_.begin(), added_.end(), starts_before);
    ptrdiff_t sorted_count = ptrdiff_t(sorted_.size());
    sorted_.insert(sorted_.end(), added_.begin(), added_.end());
    std::inplace_merge(sorted_.begin(), sorted_.begin() + sorted_count,
                       sorted_.end(), starts_before);
    // Merge the overlapping and adjacent ones.
    size_t count = 1;
    for (size_t i = 1; i < sorted_.size(); ++i) {
      Range& last = sorted_[count - 1];
      if (sorted_[i].start <= last.end) {
        last.end = std::max(last.end, sorted_[i].end);
      } else {
        sorted_[count++] = sorted_[i];
      }
    }
    sorted_.resize(count);
  }
  added_.clear();
  return sorted_;
}

void MetalBufferHazards::Encoder::Wait(MTL::Fence* fence,
                                       MTL::RenderStages stages) {
  if (std::any_of(waited_fences_.begin(), waited_fences_.end(),
                  [&](const auto& waited) {
                    return waited.first == fence &&
                           (waited.second & stages) == stages;
                  })) {
    return;
  }
  waited_fences_.emplace_back(fence, stages);
  std::visit(
      [fence, stages](auto* encoder) {
        if constexpr (requires { encoder->waitForFence(fence, stages); }) {
          encoder->waitForFence(fence, stages);
        } else {
          encoder->waitForFence(fence);
        }
      },
      encoder_);
}

bool MetalBufferHazards::Encoder::Access(uint32_t start, uint32_t length,
                                         bool write, MTL::RenderStages stages) {
  assert_not_null(hazards_);
  MetalBufferHazards& hazards = *hazards_;
  if (!write) {
    hazards.resolve_writes_.Read(start, length);
  }
  uint32_t end = hazards.GetEnd(start, length);
  if (!end) {
    return false;
  }

  bool conflict_within =
      write ? HasAccess(start, length) : HasWriteAccess(start, length);
  (write ? writes_ : reads_).Add(start, end);

  // A read waits for the earlier writes, a write for the earlier reads too.
  bool check_writes = AnyBlock(hazards.write_blocks_, start, end);
  bool check_reads = write && AnyBlock(hazards.read_blocks_, start, end);
  if (!check_writes && !check_reads) {
    return conflict_within;
  }
  auto wait = [&](const std::vector<Record>& records) {
    for (const Record& record : records) {
      if (record.start < end && start < record.end) {
        Wait(record.fence, stages);
      }
    }
  };
  for (const std::unique_ptr<Group>& group : hazards.groups_) {
    if (!hazards.IsVisible(*group, command_buffer_)) {
      continue;
    }
    if (check_writes) {
      wait(group->writes);
    }
    if (check_reads) {
      wait(group->reads);
    }
  }
  return conflict_within;
}

void MetalBufferHazards::Encoder::OrderPreviousAccesses() {
  assert_not_null(hazards_);
  for (const std::unique_ptr<Group>& group : hazards_->groups_) {
    if (hazards_->IsVisible(*group, command_buffer_)) {
      for (const NS::SharedPtr<MTL::Fence>& fence : group->fences) {
        Wait(fence.get(), kRenderStages);
      }
    }
  }
}

void MetalBufferHazards::Encoder::End() {
  if (!hazards_) {
    return;
  }
  MetalBufferHazards& hazards = *hazards_;
  if (!reads_.empty() || !writes_.empty()) {
    // Give this encoder a separate output fence from the producers it waits on.
    auto free_fence = std::find_if(
        hazards.free_fences_.rbegin(), hazards.free_fences_.rend(),
        [this](const NS::SharedPtr<MTL::Fence>& fence) {
          return std::none_of(
              waited_fences_.begin(), waited_fences_.end(),
              [&](const auto& waited) { return waited.first == fence.get(); });
        });
    NS::SharedPtr<MTL::Fence> fence;
    if (free_fence != hazards.free_fences_.rend()) {
      fence = std::move(*free_fence);
      hazards.free_fences_.erase(std::next(free_fence).base());
    } else {
      fence = NS::TransferPtr(hazards.device_->newFence());
    }
    std::visit(
        [&fence](auto* encoder) {
          if constexpr (requires {
                          encoder->updateFence(fence.get(), kRenderStages);
                        }) {
            encoder->updateFence(fence.get(), kRenderStages);
          } else {
            encoder->updateFence(fence.get());
          }
        },
        encoder_);
    Group& group = hazards.GetGroup(command_buffer_);
    auto record = [&](const RangeSet& ranges, std::vector<Record>& records,
                      std::vector<uint32_t>& blocks) {
      for (const Range& range : ranges.Get()) {
        records.push_back(Record{range.start, range.end, fence.get()});
        hazards.CountBlocks(blocks, range.start, range.end, 1);
      }
    };
    record(reads_, group.reads, hazards.read_blocks_);
    record(writes_, group.writes, hazards.write_blocks_);
    group.fences.push_back(std::move(fence));
  }
  hazards_ = nullptr;
  reads_.Clear();
  writes_.Clear();
  waited_fences_.clear();
}

void MetalBufferHazards::Encoder::assert_ended() const {
  assert_null(hazards_);
}

MetalBufferHazards::MetalBufferHazards(MTL::Device* device,
                                       uint32_t buffer_size,
                                       DeferredResolveWrites& resolve_writes)
    : device_(device),
      buffer_size_(buffer_size),
      resolve_writes_(resolve_writes) {
  uint32_t block_count =
      uint32_t((uint64_t(buffer_size) + (UINT32_C(1) << kBlockSizeLog2) - 1) >>
               kBlockSizeLog2);
  read_blocks_.resize(block_count);
  write_blocks_.resize(block_count);
}

bool MetalBufferHazards::TryCollectPendingAccesses(
    uint32_t start, uint32_t length,
    std::vector<MTL::CommandBuffer*>& out) const {
  out.clear();
  uint32_t end = GetEnd(start, length);
  if (!end || (!AnyBlock(read_blocks_, start, end) &&
               !AnyBlock(write_blocks_, start, end))) {
    return true;
  }
  for (const auto& group : groups_) {
    auto status = group->command_buffer->status();
    if (status < MTL::CommandBufferStatusCompleted &&
        (Overlaps(group->reads, start, end) ||
         Overlaps(group->writes, start, end))) {
      if (status < MTL::CommandBufferStatusCommitted) {
        return false;
      }
      out.push_back(group->command_buffer.get());
    }
  }
  return true;
}

bool MetalBufferHazards::HasWriteBefore(MTL::CommandBufferStatus status,
                                        uint32_t start, uint32_t length) const {
  uint32_t end = GetEnd(start, length);
  return end && AnyBlock(write_blocks_, start, end) &&
         std::any_of(groups_.begin(), groups_.end(), [&](const auto& group) {
           return group->command_buffer->status() < status &&
                  Overlaps(group->writes, start, end);
         });
}

bool MetalBufferHazards::Overlaps(const std::vector<Record>& records,
                                  uint32_t start, uint32_t end) {
  return std::any_of(records.begin(), records.end(),
                     [start, end](const Record& record) {
                       return record.start < end && start < record.end;
                     });
}

void MetalBufferHazards::GetCommittedUnfinished(
    std::vector<MTL::CommandBuffer*>& out) const {
  for (const auto& group : groups_) {
    auto status = group->command_buffer->status();
    if (status >= MTL::CommandBufferStatusCommitted &&
        status < MTL::CommandBufferStatusCompleted) {
      out.push_back(group->command_buffer.get());
    }
  }
}

MetalBufferHazards::Group& MetalBufferHazards::GetGroup(
    MTL::CommandBuffer* command_buffer) {
  // Mostly the newest one.
  for (auto it = groups_.rbegin(); it != groups_.rend(); ++it) {
    if ((*it)->command_buffer.get() == command_buffer) {
      return **it;
    }
  }
  groups_.push_back(std::make_unique<Group>());
  groups_.back()->command_buffer = NS::RetainPtr(command_buffer);
  return *groups_.back();
}

bool MetalBufferHazards::IsVisible(Group& group,
                                   MTL::CommandBuffer* command_buffer) {
  if (group.command_buffer.get() == command_buffer) {
    return true;
  }
  if (!group.committed) {
    group.committed =
        group.command_buffer->status() >= MTL::CommandBufferStatusCommitted;
  }
  return group.committed;
}

bool MetalBufferHazards::AnyBlock(const std::vector<uint32_t>& blocks,
                                  uint32_t start, uint32_t end) {
  uint32_t block_last = (end - 1) >> kBlockSizeLog2;
  for (uint32_t block = start >> kBlockSizeLog2; block <= block_last; ++block) {
    if (blocks[block]) {
      return true;
    }
  }
  return false;
}

void MetalBufferHazards::CountBlocks(std::vector<uint32_t>& blocks,
                                     uint32_t start, uint32_t end,
                                     int32_t delta) {
  uint32_t block_last = (end - 1) >> kBlockSizeLog2;
  for (uint32_t block = start >> kBlockSizeLog2; block <= block_last; ++block) {
    assert_true(delta > 0 || blocks[block]);
    blocks[block] += uint32_t(delta);
  }
}

void MetalBufferHazards::ReleaseGroup(Group& group) {
  for (const Record& record : group.reads) {
    CountBlocks(read_blocks_, record.start, record.end, -1);
  }
  for (const Record& record : group.writes) {
    CountBlocks(write_blocks_, record.start, record.end, -1);
  }
  std::move(group.fences.begin(), group.fences.end(),
            std::back_inserter(free_fences_));
}

void MetalBufferHazards::Retire() {
  std::erase_if(groups_, [this](const std::unique_ptr<Group>& group) {
    if (group->command_buffer->status() < MTL::CommandBufferStatusCompleted) {
      return false;
    }
    ReleaseGroup(*group);
    return true;
  });
}

void MetalBufferHazards::Discard(MTL::CommandBuffer* command_buffer) {
  std::erase_if(groups_, [&](const std::unique_ptr<Group>& group) {
    if (group->command_buffer.get() != command_buffer) {
      return false;
    }
    ReleaseGroup(*group);
    return true;
  });
}

}  // namespace metal
}  // namespace gpu
}  // namespace xe
