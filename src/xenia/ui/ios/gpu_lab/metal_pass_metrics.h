/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_GPU_LAB_METAL_PASS_METRICS_H_
#define XENIA_UI_IOS_GPU_LAB_METAL_PASS_METRICS_H_

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "xenia/gpu/metal/metal_pass_observer.h"
#include "xenia/gpu/metal/metal_render_target_cache.h"

namespace MTL {
class CounterSampleBuffer;
class Device;
}  // namespace MTL

namespace xe {
namespace gpu {
namespace metal {

class MetalCommandProcessor;

// Times the draw passes of one frame every interval and appends what it saw
// to a JSON Lines file: per pass the render target shape, load and store
// actions, draws, vertices, the resolves and transfers around it and its GPU
// time. Numbers only: nothing of the frame's content (no textures, shaders,
// memory or trace data) is kept. Off unless metal_pass_metrics_interval is
// set; while off the command processor has no instance.
class MetalPassMetrics : public MetalPassObserver, public MetalSwapObserver {
 public:
  // The factory for MetalCommandProcessor::SetSwapObserverFactory: one for the
  // title, or none while metal_pass_metrics_interval is 0.
  static std::unique_ptr<MetalSwapObserver> Make(
      MetalCommandProcessor& command_processor, uint32_t title_id);

  MetalPassMetrics(MetalCommandProcessor& command_processor,
                   MTL::Device* device, uint32_t title_id,
                   std::filesystem::path file, std::chrono::seconds interval);
  ~MetalPassMetrics() override;

  // At every guest frame swap, on the command processor's thread: starts the
  // next timed frame when it's due, ends the one being timed, and writes a
  // timed frame out once the GPU has finished it.
  void OnSwap(double frame_gpu_ms) override;

  void BeginPass(MTL::RenderPassDescriptor* descriptor) override;
  void Draw(uint32_t host_vertices) override;
  void EndPass(MTL::RenderPassDescriptor* descriptor) override;

 private:
  using PassStats = MetalRenderTargetCache::PassStats;
  // Events counted by the render target cache, from the pass's start to the
  // next pass's.
  static constexpr size_t kEventCount = 13;
  using Events = std::array<uint64_t, kEventCount>;
  static Events CountEvents(const PassStats& stats);

  struct Attachment {
    MTL::PixelFormat format;
    uint8_t load;   // 'L'oad, 'C'lear, 'D'ont care
    uint8_t store;  // 'S'tore, 'R'esolve, 'D'ont care
  };
  struct Pass {
    uint32_t width = 0, height = 0, area_height = 0, samples = 1;
    std::vector<Attachment> attachments;  // colors, then depth
    uint32_t draws = 0;
    uint64_t vertices = 0;
    Events events{};
    int slot = -1;  // in the counter sample buffer
  };

  void Start();
  void Finish();
  void Write();

  MetalCommandProcessor& command_processor_;
  MTL::Device* device_;
  uint32_t title_id_;
  std::filesystem::path file_;
  std::chrono::seconds interval_;
  MTL::CounterSampleBuffer* samples_ = nullptr;

  enum class Phase { kIdle, kTiming, kWaiting } phase_ = Phase::kIdle;
  std::chrono::steady_clock::time_point next_ =
      std::chrono::steady_clock::now();
  uint32_t frames_waited_ = 0;
  std::vector<Pass> passes_;
  // Descriptors given the sample buffer, cleared when the frame ends: the
  // render target cache reuses them for later passes.
  std::vector<MTL::RenderPassDescriptor*> sampled_descriptors_;
  Events events_at_start_{};
  Events events_before_first_pass_{};
  uint64_t cpu0_ = 0, gpu0_ = 0, wall0_ = 0;
  std::chrono::steady_clock::time_point frame_start_;
  double frame_wall_ms_ = 0.0;
  double frame_gpu_ms_ = -1.0;
  std::string device_model_;
};

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_UI_IOS_GPU_LAB_METAL_PASS_METRICS_H_
