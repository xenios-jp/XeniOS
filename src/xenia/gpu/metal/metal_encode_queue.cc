/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Xenia Developers. All rights reserved.                      *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/metal/metal_encode_queue.h"

#include <mach/mach_time.h>
#include <os/os_sync_wait_on_address.h>
#include <pthread.h>
#include <pthread/qos.h>

#include "third_party/metal-cpp/Foundation/NSAutoreleasePool.hpp"

namespace xe {
namespace gpu {
namespace metal {

namespace {

void CpuRelax() {
#if defined(__aarch64__)
  __asm__ __volatile__("yield");
#endif
}

// How long the command thread spins at a drain while the encode thread
// finishes, before it sleeps. Spinning never yields the core: sched_yield on a
// busy system can lose it for milliseconds. The encode thread doesn't spin
// between packets: on an iPhone a 100 us spin kept it busy for the whole
// frame (17 ms of CPU a frame for 1.3 ms of encoding) to save 3% of the
// command thread's cycles.
constexpr uint64_t kDrainSpinNs = 1000000;

uint64_t NsToTicks(uint64_t ns) {
  static const mach_timebase_info_data_t timebase = []() {
    mach_timebase_info_data_t info;
    mach_timebase_info(&info);
    return info;
  }();
  return ns * timebase.denom / timebase.numer;
}

void WaitWhileEqual(std::atomic<uint32_t>& value, uint32_t current) {
  while (value.load(std::memory_order_seq_cst) == current) {
    os_sync_wait_on_address(&value, current, sizeof(uint32_t),
                            OS_SYNC_WAIT_ON_ADDRESS_NONE);
  }
}

void Wake(std::atomic<uint32_t>& value) {
  os_sync_wake_by_address_any(&value, sizeof(uint32_t),
                              OS_SYNC_WAKE_BY_ADDRESS_NONE);
}

}  // namespace

MetalEncodeQueue::MetalEncodeQueue() {
  ring_ = new Packet[kCapacity];
  thread_ = std::thread([this]() { ThreadMain(); });
}

MetalEncodeQueue::~MetalEncodeQueue() {
  Drain();
  quit_.store(true, std::memory_order_seq_cst);
  // Signal shutdown without advancing the tail. A worker about to take
  // busy_ could otherwise encode an extra packet after the drain.
  WakeConsumer();
  thread_.join();
  delete[] ring_;
}

void MetalEncodeQueue::WakeConsumer() {
  // Claim this sleep before notifying the worker. More packets may be
  // published before it runs again, but one notification is enough.
  if (!consumer_sleeping_.exchange(0, std::memory_order_seq_cst)) {
    return;
  }
  last_wake_tail_ = local_tail_;
  Wake(consumer_sleeping_);
}

void MetalEncodeQueue::WaitForSpace() {
  Publish();
  if (consumer_sleeping_.load(std::memory_order_seq_cst)) {
    WakeConsumer();
  }
  while (true) {
    head_cached_ = head_.load(std::memory_order_acquire);
    if (local_tail_ - head_cached_ < kCapacity) {
      return;
    }
    CpuRelax();
  }
}

void MetalEncodeQueue::DrainSlow() {
  Publish();
  const uint64_t spin_end = mach_absolute_time() + NsToTicks(kDrainSpinNs);
  while (true) {
    head_cached_ = head_.load(std::memory_order_acquire);
    if (head_cached_ == local_tail_) {
      return;
    }
    // When the encode thread isn't at it, encoding the rest here is quicker
    // than waking it and waiting.
    uint32_t idle = 0;
    if (busy_.compare_exchange_strong(idle, 1, std::memory_order_acquire)) {
      NS::AutoreleasePool* pool = NS::AutoreleasePool::alloc()->init();
      head_cached_ = ExecuteLocked(local_tail_);
      pool->release();
      busy_.store(0, std::memory_order_release);
      return;
    }
    if (mach_absolute_time() < spin_end) {
      for (uint32_t i = 0; i < 64; ++i) {
        CpuRelax();
      }
      continue;
    }
    producer_waiting_.store(1, std::memory_order_seq_cst);
    uint32_t head = head_.load(std::memory_order_seq_cst);
    if (head != local_tail_ && busy_.load(std::memory_order_seq_cst)) {
      WaitWhileEqual(head_, head);
    }
    producer_waiting_.store(0, std::memory_order_relaxed);
  }
}

uint32_t MetalEncodeQueue::ExecuteLocked(uint32_t tail) {
  // head_ is written only with busy_ held.
  uint32_t head = head_.load(std::memory_order_relaxed);
  while (head != tail) {
    Execute(encoder_, ring_[head & (kCapacity - 1)]);
    ++head;
    // Progress in steps, so a full ring frees up early.
    if (!(head & 63)) {
      head_.store(head, std::memory_order_release);
    }
  }
  head_.store(head, std::memory_order_seq_cst);
  return head;
}

void MetalEncodeQueue::ThreadMain() {
  pthread_setname_np("GPU Encode");
  pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
  while (true) {
    uint32_t tail = tail_.load(std::memory_order_acquire);
    if (tail == head_.load(std::memory_order_acquire)) {
      if (quit_.load(std::memory_order_acquire)) {
        return;
      }
      consumer_sleeping_.store(1, std::memory_order_seq_cst);
      tail = tail_.load(std::memory_order_seq_cst);
      if (tail == head_.load(std::memory_order_seq_cst) &&
          !quit_.load(std::memory_order_seq_cst)) {
        // A producer may already have woken us and drained its own packets
        // between the sleep announcement and the empty check. In that case
        // the sleep flag is clear and we must not wait for another publish.
        WaitWhileEqual(consumer_sleeping_, 1);
      }
      consumer_sleeping_.store(0, std::memory_order_relaxed);
      continue;
    }
    if (quit_.load(std::memory_order_acquire)) {
      return;
    }
    uint32_t idle = 0;
    if (!busy_.compare_exchange_strong(idle, 1, std::memory_order_acquire)) {
      // The command thread is encoding the rest itself at a drain.
      CpuRelax();
      continue;
    }
    NS::AutoreleasePool* pool = NS::AutoreleasePool::alloc()->init();
    ExecuteLocked(tail_.load(std::memory_order_acquire));
    pool->release();
    busy_.store(0, std::memory_order_seq_cst);
    if (producer_waiting_.load(std::memory_order_seq_cst)) {
      Wake(head_);
    }
  }
}

void MetalEncodeQueue::Execute(MTL::RenderCommandEncoder* e, const Packet& p) {
  switch (p.op) {
    case Op::kViewport:
      e->setViewport(p.viewport);
      break;
    case Op::kScissor:
      e->setScissorRect(p.scissor);
      break;
    case Op::kPipeline:
      e->setRenderPipelineState(
          static_cast<MTL::RenderPipelineState*>(p.o.object));
      break;
    case Op::kCullMode:
      e->setCullMode(MTL::CullMode(p.u32[0]));
      break;
    case Op::kWinding:
      e->setFrontFacingWinding(MTL::Winding(p.u32[0]));
      break;
    case Op::kFillMode:
      e->setTriangleFillMode(MTL::TriangleFillMode(p.u32[0]));
      break;
    case Op::kDepthClipMode:
      e->setDepthClipMode(MTL::DepthClipMode(p.u32[0]));
      break;
    case Op::kDepthBias:
      e->setDepthBias(p.f[0], p.f[1], p.f[2]);
      break;
    case Op::kDepthStencil:
      e->setDepthStencilState(static_cast<MTL::DepthStencilState*>(p.o.object));
      break;
    case Op::kStencilReferences:
      e->setStencilReferenceValues(p.u32[0], p.u32[1]);
      break;
    case Op::kBlendColor:
      e->setBlendColor(p.f[0], p.f[1], p.f[2], p.f[3]);
      break;
    case Op::kVertexBuffer:
      e->setVertexBuffer(static_cast<MTL::Buffer*>(p.o.object), p.o.a, p.o.b);
      break;
    case Op::kVertexBufferOffset:
      e->setVertexBufferOffset(p.o.a, p.o.b);
      break;
    case Op::kFragmentBuffer:
      e->setFragmentBuffer(static_cast<MTL::Buffer*>(p.o.object), p.o.a, p.o.b);
      break;
    case Op::kFragmentBufferOffset:
      e->setFragmentBufferOffset(p.o.a, p.o.b);
      break;
    case Op::kTessellationFactorBuffer:
      e->setTessellationFactorBuffer(static_cast<MTL::Buffer*>(p.o.object),
                                     p.o.a, p.o.b);
      break;
    case Op::kUseResource:
      e->useResource(static_cast<MTL::Resource*>(p.o.object),
                     MTL::ResourceUsage(p.o.a));
      break;
    case Op::kWaitForFence:
      e->waitForFence(static_cast<MTL::Fence*>(p.o.object),
                      MTL::RenderStages(p.o.a));
      break;
    case Op::kUpdateFence:
      e->updateFence(static_cast<MTL::Fence*>(p.o.object),
                     MTL::RenderStages(p.o.a));
      break;
    case Op::kMemoryBarrier:
      e->memoryBarrier(MTL::BarrierScope(p.o.a), MTL::RenderStages(p.o.b),
                       MTL::RenderStages(p.o.c));
      break;
    case Op::kVisibilityResultMode:
      e->setVisibilityResultMode(MTL::VisibilityResultMode(p.o.a), p.o.b);
      break;
    case Op::kDrawPrimitives:
      e->drawPrimitives(MTL::PrimitiveType(p.u32[0]), p.o.a, p.o.b, p.o.c,
                        p.o.d);
      break;
    case Op::kDrawIndexedPrimitives:
      e->drawIndexedPrimitives(
          MTL::PrimitiveType(p.u32[0]), p.o.a, MTL::IndexType(p.u32[1]),
          static_cast<MTL::Buffer*>(p.o.object), p.o.b, p.o.c,
          NS::Integer(int32_t(uint32_t(p.o.d >> 32))),
          NS::UInteger(uint32_t(p.o.d)));
      break;
    case Op::kDrawPatches:
      e->drawPatches(p.u32[0], p.o.a, p.o.b, nullptr, 0, p.o.c, p.o.d);
      break;
  }
}

}  // namespace metal
}  // namespace gpu
}  // namespace xe
