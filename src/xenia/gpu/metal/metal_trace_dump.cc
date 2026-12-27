/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <chrono>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "third_party/fmt/include/fmt/format.h"
#include "xenia/base/cvar.h"
#include "xenia/base/filesystem.h"
#include "xenia/base/logging.h"
#include "xenia/base/threading.h"
#include "xenia/gpu/metal/metal_command_processor.h"
#include "xenia/gpu/metal/metal_graphics_system.h"
#include "xenia/gpu/metal/metal_trace_dump.h"
#include "xenia/gpu/metal/metal_util.h"
#include "xenia/gpu/trace_dump.h"

DEFINE_string(
    metal_trace_dump_capture, "",
    "Path of a .gputrace to write around the replayed frame. Empty takes no "
    "capture. Needs METAL_CAPTURE_ENABLED=1 in the environment.",
    "Metal");
DEFINE_bool(
    metal_trace_dump_timing, false,
    "Drain the GPU after every replayed frame and write its command-buffer GPU "
    "time and wall time to <trace>_timing.json. Draining stops the CPU and GPU "
    "from overlapping across frames.",
    "Metal");

namespace xe {
namespace gpu {
namespace metal {

class MetalTraceDump : public TraceDump {
 public:
  // replay, when given, replays the loaded trace in place of Run().
  using ReplayFunction =
      std::function<int(MetalCommandProcessor*, TracePlayer*)>;
  explicit MetalTraceDump(ReplayFunction replay = nullptr)
      : replay_(std::move(replay)) {}

  std::unique_ptr<gpu::GraphicsSystem> CreateGraphicsSystem() override {
    return std::unique_ptr<gpu::GraphicsSystem>(new MetalGraphicsSystem());
  }

  void BeginHostCapture() override {
    if (cvars::metal_trace_dump_capture.empty()) {
      return;
    }
    MTL::CaptureManager* manager = MTL::CaptureManager::sharedCaptureManager();
    if (!manager->supportsDestination(
            MTL::CaptureDestinationGPUTraceDocument)) {
      XELOGE(
          "Metal trace dump: GPU trace documents unavailable - run with "
          "METAL_CAPTURE_ENABLED=1");
      return;
    }

    // Metal refuses to overwrite, and a .gputrace is a directory.
    std::filesystem::path capture_path(cvars::metal_trace_dump_capture);
    std::error_code remove_error;
    std::filesystem::remove_all(capture_path, remove_error);

    ScopedAutoreleasePool pool;
    NS::String* path_string = NS::String::string(capture_path.string().c_str(),
                                                 NS::UTF8StringEncoding);
    auto descriptor = NS::TransferPtr(MTL::CaptureDescriptor::alloc()->init());
    descriptor->setCaptureObject(command_processor()->GetMetalDevice());
    descriptor->setDestination(MTL::CaptureDestinationGPUTraceDocument);
    descriptor->setOutputURL(NS::URL::fileURLWithPath(path_string));

    NS::Error* error = nullptr;
    if (manager->startCapture(descriptor.get(), &error)) {
      XELOGI("Metal trace dump: capturing to {}",
             xe::strip_pii(xe::path_to_utf8(capture_path)));
    } else {
      XELOGE("Metal trace dump: failed to start capture - {}",
             error->localizedDescription()->utf8String());
    }
  }

  void EndHostCapture() override {
    // A trace whose frame holds no swap never reaches the presenter, so there
    // would be nothing for the PNG.
    if (!command_processor()->HasSeenSwap()) {
      CallAndWait([this]() { command_processor()->ForceIssueSwap(); });
    }

    MTL::CaptureManager* manager = MTL::CaptureManager::sharedCaptureManager();
    if (!cvars::metal_trace_dump_capture.empty() && manager->isCapturing()) {
      manager->stopCapture();
      XELOGI("Metal trace dump: capture written to {}",
             cvars::metal_trace_dump_capture);
    }
  }

  void AwaitGuestMemoryWrites(uint32_t base, uint32_t size) override {
    // The GPU writes to guest memory itself, so completing the queue is enough.
    CallAndWait(
        [this]() { command_processor()->AwaitAllQueueOperationsCompletion(); });
  }

  void EndFrame(int pass, int frame) override {
    if (!cvars::metal_trace_dump_timing) {
      return;
    }
    uint64_t gpu_ns = 0, command_buffers = 0;
    CallAndWait([&]() {
      gpu_ns = command_processor()->AwaitCompletedGpuTimeNs(&command_buffers);
    });
    auto now = std::chrono::steady_clock::now();
    timing_frames_.push_back(
        {pass, frame, player_->frame(frame)->commands.size(),
         gpu_ns - timing_last_gpu_ns_,
         command_buffers - timing_last_command_buffers_,
         uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                      now - timing_last_wall_)
                      .count())});
    timing_last_gpu_ns_ = gpu_ns;
    timing_last_command_buffers_ = command_buffers;
    timing_last_wall_ = now;
  }

  void EndReplay(const std::filesystem::path& base_output_path) override {
    if (!cvars::metal_trace_dump_timing) {
      return;
    }
    std::filesystem::path path = base_output_path;
    path.replace_filename(path.stem().concat("_timing.json"));
    FILE* file = filesystem::OpenFile(path, "wb");
    if (!file) {
      XELOGE("Metal trace dump: could not write {}",
             xe::strip_pii(xe::path_to_utf8(path)));
      return;
    }
    // Frame 0's wall time includes setup and trace loading.
    fmt::print(file,
               "{{\"provenance\": \"measured\", \"gpu\": \"sum of "
               "GPUEndTime - GPUStartTime over the frame's command buffers\", "
               "\"wall\": \"steady clock from the previous frame's drain to "
               "this one's\", \"frames\": [");
    for (size_t i = 0; i < timing_frames_.size(); ++i) {
      const TimingFrame& f = timing_frames_[i];
      fmt::print(file,
                 "{}\n  {{\"pass\": {}, \"frame\": {}, \"commands\": {}, "
                 "\"gpu_ms\": {:.4f}, \"command_buffers\": {}, "
                 "\"wall_ms\": {:.4f}}}",
                 i ? "," : "", f.pass, f.frame, f.commands, f.gpu_ns * 1e-6,
                 f.command_buffers, f.wall_ns * 1e-6);
    }
    fmt::print(file, "\n]}}\n");
    fclose(file);
    XELOGI("Metal trace dump: timing written to {}",
           xe::strip_pii(xe::path_to_utf8(path)));
  }

 protected:
  int Replay() override {
    if (!replay_) {
      return Run();
    }
    int result = replay_(command_processor(), player_.get());
    player_.reset();
    emulator_.reset();
    return result;
  }

 private:
  MetalCommandProcessor* command_processor() const {
    return static_cast<MetalCommandProcessor*>(
        graphics_system_->command_processor());
  }
  // Only the command processor's own thread may touch its command buffer.
  void CallAndWait(const std::function<void()>& call) {
    threading::Fence fence;
    command_processor()->CallInThread([&]() {
      call();
      fence.Signal();
    });
    fence.Wait();
  }

  ReplayFunction replay_;
  struct TimingFrame {
    int pass;
    int frame;
    size_t commands;
    uint64_t gpu_ns;
    uint64_t command_buffers;
    uint64_t wall_ns;
  };

  std::vector<TimingFrame> timing_frames_;
  std::chrono::steady_clock::time_point timing_last_wall_ =
      std::chrono::steady_clock::now();
  uint64_t timing_last_gpu_ns_ = 0;
  uint64_t timing_last_command_buffers_ = 0;
};

int trace_dump_main(const std::vector<std::string>& args) {
  MetalTraceDump trace_dump;
  return trace_dump.Main(args);
}

// Trace Bench's viewer drives the replay itself.
int trace_view_main(
    const std::vector<std::string>& args,
    std::function<int(MetalCommandProcessor*, TracePlayer*)> replay) {
  MetalTraceDump trace_dump(std::move(replay));
  return trace_dump.Main(args);
}

}  // namespace metal
}  // namespace gpu
}  // namespace xe
