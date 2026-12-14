/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_GPU_LAB_METAL_TRACE_VIEWER_H_
#define XENIA_UI_IOS_GPU_LAB_METAL_TRACE_VIEWER_H_

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace xe {
namespace gpu {
class TracePlayer;
namespace metal {

class MetalCommandProcessor;

// Trace Bench's live view: replays a trace draw by draw or at full speed,
// shows the render target of the current pass and times every draw pass with
// GPU counter samples. Only the app's viewer creates one; scripted replays
// never do, so they run exactly as without it.
//
// Trace Bench's method, the default: the frame's runs carry counter samples on
// every pass, and the frame time is their mean, as it always was.
// GPU Lab (SetGpuLab) measures the frame time like a running game does instead:
// whole frames back to back, no counter samples, once the GPU has warmed up and
// every pipeline is built. The pass times come from separate runs with counter
// samples on every pass, which cost time themselves, so they are a breakdown,
// not a second frame time. GPU Lab also shows the final image the presenter
// made, and replays a trace on the EDRAM size it was recorded with.
class TraceViewer {
 public:
  enum class Mode { kStep, kFullSpeed };

  // Attachment load and store actions, as shown.
  enum class Load : uint8_t { kNone, kLoad, kClear, kDontCare };
  enum class Store : uint8_t { kNone, kStore, kDontCare, kResolve };

  struct Pass {
    uint32_t width = 0;
    uint32_t height = 0;
    // Rows the pass may touch, when its render area is narrower than the
    // target; 0 for the whole target.
    uint32_t area_height = 0;
    uint32_t samples = 1;
    uint32_t color_count = 0;
    bool depth = false;
    std::string formats;  // e.g. "RGBA8 · D32F"
    Load color_load = Load::kNone;
    Store color_store = Store::kNone;
    Load depth_load = Load::kNone;
    Store depth_store = Store::kNone;
    uint32_t draws = 0;
    // Where the pass starts in its frame.
    int first_command = -1;
    uint32_t first_draw = 0;
    // Mean GPU time of the pass over the breakdown runs: the time
    // from its first vertex to its last fragment that no pass ending earlier
    // covers, so passes overlapping on the GPU aren't counted twice; < 0 when
    // not measured.
    double gpu_ms = -1.0;
    // Mean time from the start to the end of each of its stages, which
    // overlap each other; < 0 when not measured.
    double vertex_ms = -1.0;
    double fragment_ms = -1.0;
  };

  struct State {
    uint64_t version = 0;
    std::string trace_name;
    std::string status;
    bool loaded = false;
    bool finished = false;
    Mode mode = Mode::kStep;
    bool playing = false;
    float step_rate = 30.0f;  // draws a second while playing in step mode
    int frame = 0;
    int frame_count = 0;
    int command = -1;  // last command played in the frame, -1 for none
    int command_count = 0;
    uint32_t frame_draws = 0;
    int current_pass = -1;  // into passes
    // The passes of the frame: the full-speed measurements, with the live
    // pass of a step replay highlighted by current_pass.
    std::vector<Pass> passes;
    // The frame's GPU time (command buffers' GPUEndTime - GPUStartTime,
    // summed): Trace Bench's mean over the runs that timed the passes, GPU
    // Lab's median over measured_frames whole-frame runs without counter
    // samples, with their range; < 0 when not measured.
    double frame_gpu_ms = -1.0;
    double frame_gpu_min_ms = -1.0;
    double frame_gpu_max_ms = -1.0;
    uint32_t measured_frames = 0;
    // The breakdown (GPU Lab): the passes' summed time and the frame time of
    // the runs that took it, which counter samples make longer than
    // frame_gpu_ms.
    double passes_gpu_ms = -1.0;
    double breakdown_frame_ms = -1.0;
    uint32_t breakdown_runs = 0;
    bool timing_supported = false;
    // The attachment on screen: 0-3 a color target, 4 depth, 5 the frame's
    // final image, what the presenter showed.
    int attachment = -1;
    uint32_t attachments_mask = 0;  // bit i: attachment i can be shown
    std::string attachment_format;
    uint32_t view_width = 0, view_height = 0, view_samples = 0;
  };

  TraceViewer();
  ~TraceViewer();

  // GPU Lab's way (see above) instead of Trace Bench's. Before Run.
  void SetGpuLab(bool gpu_lab);

  // UI thread. layer is the CAMetalLayer (BGRA8, drawable size kept by the UI)
  // the render target is drawn into.
  void SetLayer(void* layer);
  void SetChangeCallback(std::function<void()> callback);
  State GetState();

  void SetMode(Mode mode);
  void SetPlaying(bool playing);
  void SetStepRate(float draws_per_second);
  void StepDraw();
  void StepPass();
  void StepBack();
  // Shows the frame as it is after command (-1: before the first).
  void SeekCommand(int command);
  // Shows the frame as it is when the pass ends.
  void SeekPassEnd(int pass);
  void ShowAttachment(int attachment);
  void Redraw();
  void Quit();
  // When the replay stopped before Run, with the dumper's exit status.
  void ReportFailure(int exit_code);

  // For the Mac bench: what the current frame's timing is made of, as JSON,
  // and the image the viewer shows, as RGBA8 at the size of the attachment
  // (false if there is none).
  std::string DescribeMeasurement();
  bool ReadView(uint32_t* width, uint32_t* height, std::vector<uint8_t>* rgba);

  // The replay thread, from the trace dumper once the trace is loaded.
  // Returns when Quit is called.
  int Run(MetalCommandProcessor* command_processor, TracePlayer* player,
          const std::string& trace_name);

 private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XENIA_UI_IOS_GPU_LAB_METAL_TRACE_VIEWER_H_
