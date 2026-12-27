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
#include <mutex>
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

// Times up to three frames in a row every interval and appends to a JSON Lines
// file: per pass the render target shape, load and store actions, draws,
// vertices, the resolves and transfers around it and its GPU time; the work
// between passes by kind; the settings that change the GPU work. Numbers only,
// nothing of the frame's content (textures, shaders, memory, trace data). Off,
// with no instance, unless metal_pass_metrics_interval is set.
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
  void OnSwap() override;

  void BeginPass(MTL::RenderPassDescriptor* descriptor) override;
  void Draw(uint32_t host_vertices) override;
  void EndPass(MTL::RenderPassDescriptor* descriptor,
               uint32_t stored_targets) override;
  void AddCommandBuffer(MTL::CommandBuffer* command_buffer) override;
  void DiscardCommandBuffer(MTL::CommandBuffer* command_buffer) override;
  MTL::CounterSampleBuffer* SampleWork(MetalWork work, uint32_t count,
                                       uint32_t* first) override;

 private:
  using PassStats = MetalRenderTargetCache::PassStats;
  // Events counted by the render target cache, from the pass's start to the
  // next pass's.
  static constexpr size_t kEventCount = 6;
  using Events = std::array<uint64_t, kEventCount>;
  static Events CountEvents(const PassStats& stats);

  struct Attachment {
    MTL::PixelFormat format;
    uint8_t load;   // 'L'oad, 'C'lear, 'D'ont care
    uint8_t store;  // 'S'tore, 'D'ont care
  };
  struct Pass {
    uint32_t width = 0, height = 0, samples = 1;
    uint32_t area_width = 0, area_height = 0;  // 0: the whole attachment
    std::vector<Attachment> attachments;       // colors, then depth
    uint32_t draws = 0;
    uint64_t vertices = 0;
    Events events{};
    int first_sample = -1;  // of its 4 in samples_
    // GPU time: its share of the frame, its vertex and fragment stages.
    double ms = -1.0, vs_ms = -1.0, fs_ms = -1.0;
    uint32_t frame = 0;
  };
  // An encoder of work between the passes, and its timestamps in samples_.
  struct Work {
    uint32_t frame, first, count;
    MetalWork kind;
  };
  // When a frame's command buffers ran, from handlers that may outlive this.
  struct CommandBufferTimes {
    std::mutex mutex;
    std::vector<std::pair<uint64_t, uint64_t>> spans;
    uint32_t pending = 0;
    bool failed = false;
  };
  struct Frame {
    size_t first_pass = 0;
    std::shared_ptr<CommandBufferTimes> command_buffers =
        std::make_shared<CommandBufferTimes>();
    Events events_before_first_pass{};
    std::chrono::steady_clock::time_point start =
        std::chrono::steady_clock::now();
    double wall_ms = 0.0;
    bool hitch = false;
    bool full = false;  // Work went untimed for want of timestamp room.
  };

  void Start();
  // Ends the frame being timed; false when it hitched.
  bool EndFrame();
  void Finish();
  bool FrameHasPass() const {
    return passes_.size() > frames_.back().first_pass;
  }
  // The render target cache's events since the last call, to the open pass.
  void AddEvents();
  // Room in samples_ for |count| timestamps.
  bool TakeSamples(uint32_t count, uint32_t& first);
  // The settings that change the frame's GPU work, as the record's "cfg".
  std::string Settings();
  // Writes the frames before the first that can't be, and returns how many.
  uint32_t Write();

  MetalCommandProcessor& command_processor_;
  MTL::Device* device_;
  uint32_t title_id_;
  const char* cpu_backend_;
  std::filesystem::path file_;
  std::chrono::seconds interval_;
  MTL::CounterSampleBuffer* samples_ = nullptr;

  enum class Phase { kIdle, kTiming, kWaiting } phase_ = Phase::kIdle;
  std::chrono::steady_clock::time_point next_ =
      std::chrono::steady_clock::now();
  uint32_t frames_waited_ = 0;
  uint32_t retries_ = 0;  // Samples retried at once: their first frame hitched.
  // A usual frame's time on the CPU between swaps.
  std::chrono::steady_clock::time_point last_swap_;
  double typical_frame_ms_ = 0.0;
  std::vector<Frame> frames_;
  std::vector<Pass> passes_;
  std::vector<Work> works_;
  uint32_t samples_used_ = 0;
  Events events_at_start_{};
  uint64_t gpu0_ = 0, wall0_ = 0;
  std::string settings_;
  std::string device_model_;
};

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_UI_IOS_GPU_LAB_METAL_PASS_METRICS_H_
