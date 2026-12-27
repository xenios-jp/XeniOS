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

#include "xenia/base/clock.h"
#include "xenia/gpu/metal/metal_util.h"

namespace xe {
namespace gpu {
namespace metal {

namespace {

void CpuRelax() {
#if defined(__aarch64__)
  __asm__ __volatile__("yield");
#endif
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
  thread_ = std::thread([this]() { ThreadMain(); });
}

MetalEncodeQueue::~MetalEncodeQueue() {
  Drain();
  quit_.store(true, std::memory_order_seq_cst);
  // Signal shutdown without advancing the tail. A worker about to take
  // busy_ could otherwise encode an extra packet after the drain.
  WakeConsumer();
  thread_.join();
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
  uint64_t spin_end = 0;
  while (true) {
    head_cached_ = head_.load(std::memory_order_acquire);
    if (head_cached_ == local_tail_) {
      return;
    }
    // When the encode thread isn't at it, encoding the rest here is quicker
    // than waking it and waiting.
    uint32_t idle = 0;
    if (busy_.compare_exchange_strong(idle, 1, std::memory_order_acquire)) {
      head_cached_ = ExecuteLocked(local_tail_);
      busy_.store(0, std::memory_order_release);
      return;
    }
    // Only a contended drain needs a clock. Spin for one millisecond
    // before sleeping, without yielding the core to another thread.
    const uint64_t now = mach_absolute_time();
    if (!spin_end) {
      static const uint64_t spin_ticks =
          Clock::host_tick_frequency_platform() / 1000;
      spin_end = now + spin_ticks;
    }
    if (now < spin_end) {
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
  if (head == tail) {
    return head;
  }
  ScopedAutoreleasePool pool;
  while (head != tail) {
    const Packet& packet = ring_[head & (kCapacity - 1)];
    packet.execute(packet.call, encoder_);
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
  while (!quit_.load(std::memory_order_acquire)) {
    uint32_t tail = tail_.load(std::memory_order_acquire);
    if (tail == head_.load(std::memory_order_acquire)) {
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
    uint32_t idle = 0;
    if (!busy_.compare_exchange_strong(idle, 1, std::memory_order_acquire)) {
      // The command thread is encoding the rest itself at a drain.
      CpuRelax();
      continue;
    }
    ExecuteLocked(tail_.load(std::memory_order_acquire));
    busy_.store(0, std::memory_order_seq_cst);
    if (producer_waiting_.load(std::memory_order_seq_cst)) {
      Wake(head_);
    }
  }
}

}  // namespace metal
}  // namespace gpu
}  // namespace xe
