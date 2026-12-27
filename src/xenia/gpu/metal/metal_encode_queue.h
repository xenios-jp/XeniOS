/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Xenia Developers. All rights reserved.                      *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_METAL_METAL_ENCODE_QUEUE_H_
#define XENIA_GPU_METAL_METAL_ENCODE_QUEUE_H_

#include <atomic>
#include <cstdint>
#include <memory>
#include <new>
#include <thread>
#include <type_traits>

#include "third_party/metal-cpp/Metal/Metal.hpp"

namespace xe {
namespace gpu {
namespace metal {

// Render encoder calls of the guest's draws, recorded on the command thread
// and made on the encode thread, in order. The two threads never call the
// encoder at the same time: whichever holds busy_ encodes the queued packets,
// and Drain returns only once every recorded packet is encoded, so the
// command thread may then use the encoder and command buffer itself. A packet
// holds only values and Metal objects, never a pointer to memory the command
// thread changes later.
class MetalEncodeQueue {
 public:
  MetalEncodeQueue();
  ~MetalEncodeQueue();
  MetalEncodeQueue(const MetalEncodeQueue&) = delete;
  MetalEncodeQueue& operator=(const MetalEncodeQueue&) = delete;

  // Command thread only, from here on.

  // The encoder the packets go to; changed only with the queue drained.
  void SetEncoder(MTL::RenderCommandEncoder* encoder) {
    Drain();
    encoder_ = encoder;
  }
  // CALL is made on the encoder later. It captures values and Metal objects.
  template <typename Call>
  void Record(const Call& call) {
    static_assert(sizeof(Call) <= sizeof(Packet::call) &&
                  std::is_trivially_copyable_v<Call>);
    if (local_tail_ - head_cached_ >= kCapacity) {
      WaitForSpace();
    }
    Packet& packet = ring_[local_tail_ & (kCapacity - 1)];
    packet.execute = [](const void* call, MTL::RenderCommandEncoder* encoder) {
      (*static_cast<const Call*>(call))(encoder);
    };
    new (packet.call) Call(call);
    ++local_tail_;
  }
  // Hands the packets recorded so far to the encode thread.
  void Publish() {
    if (published_tail_ == local_tail_) {
      return;
    }
    published_tail_ = local_tail_;
    tail_.store(local_tail_, std::memory_order_seq_cst);
    // Waking the encode thread costs a system call, so it's woken only for a
    // run of packets worth it, counted from the last wake or drain. A short
    // pass is encoded by the drain ending it.
    if (local_tail_ - last_wake_tail_ >= kWakePackets &&
        consumer_sleeping_.load(std::memory_order_seq_cst)) {
      WakeConsumer();
    }
  }
  // Returns once every recorded packet is encoded.
  void Drain() {
    if (head_cached_ != local_tail_) {
      DrainSlow();
    }
    last_wake_tail_ = local_tail_;
  }

 private:
  struct Packet {
    void (*execute)(const void* call, MTL::RenderCommandEncoder* encoder);
    alignas(8) uint8_t call[56];
  };
  static constexpr uint32_t kCapacity = 16384;
  static constexpr uint32_t kWakePackets = 512;

  void WakeConsumer();
  void WaitForSpace();
  void DrainSlow();
  // With busy_ held.
  uint32_t ExecuteLocked(uint32_t tail);
  void ThreadMain();

  std::unique_ptr<Packet[]> ring_{new Packet[kCapacity]};
  MTL::RenderCommandEncoder* encoder_ = nullptr;
  // Command thread only.
  uint32_t local_tail_ = 0;
  uint32_t published_tail_ = 0;
  uint32_t head_cached_ = 0;
  uint32_t last_wake_tail_ = 0;
  alignas(64) std::atomic<uint32_t> tail_{0};
  std::atomic<uint32_t> consumer_sleeping_{0};
  alignas(64) std::atomic<uint32_t> head_{0};
  std::atomic<uint32_t> producer_waiting_{0};
  // Held by whichever thread is encoding queued packets.
  std::atomic<uint32_t> busy_{0};
  std::atomic<bool> quit_{false};
  std::thread thread_;
};

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_METAL_METAL_ENCODE_QUEUE_H_
