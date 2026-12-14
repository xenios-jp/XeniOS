/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/ui/ios/gpu_lab/metal_trace_viewer.h"

#include <time.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <thread>

#include "third_party/fmt/include/fmt/format.h"
#include "third_party/metal-cpp/QuartzCore/QuartzCore.hpp"
#include "xenia/base/cvar.h"
#include "xenia/base/logging.h"
#include "xenia/base/threading.h"
#include "xenia/gpu/graphics_system.h"
#include "xenia/gpu/metal/metal_command_processor.h"
#include "xenia/gpu/trace_player.h"
#include "xenia/ui/ios/gpu_lab/metal_pass_formats.h"
#include "xenia/ui/presenter.h"

namespace xe {
namespace gpu {
namespace metal {

namespace {

// Full-speed frames Trace Bench averages a pass time over.
constexpr size_t kMeasuredRuns = 8;
// Whole-frame runs GPU Lab's headline is the median of.
constexpr size_t kHeadlineRuns = 16;
// Runs with counter samples on every pass, which the pass breakdown averages.
constexpr size_t kBreakdownRuns = 8;
// Runs before the first one counted, at the fewest and the most; warming up
// ends once the last few rounds agree.
constexpr int kMinWarmRounds = 4;
constexpr int kMaxWarmRounds = 48;
constexpr double kMaxWarmSeconds = 6.0;
constexpr int kAttachmentFinal = 5;
// Counter samples a pass takes: start and end of its vertex and fragment work.
constexpr uint32_t kSamplesPerPass = 4;
// Metal caps a counter sample buffer at 32 KB, 4096 timestamps.
constexpr uint32_t kTimedPassCapacity = 1024;
constexpr int kAttachmentDepth = 4;

TraceViewer::Load ToLoad(MTL::LoadAction action) {
  switch (action) {
    case MTL::LoadActionLoad:
      return TraceViewer::Load::kLoad;
    case MTL::LoadActionClear:
      return TraceViewer::Load::kClear;
    default:
      return TraceViewer::Load::kDontCare;
  }
}

TraceViewer::Store ToStore(MTL::StoreAction action) {
  switch (action) {
    case MTL::StoreActionStore:
      return TraceViewer::Store::kStore;
    case MTL::StoreActionMultisampleResolve:
    case MTL::StoreActionStoreAndMultisampleResolve:
      return TraceViewer::Store::kResolve;
    case MTL::StoreActionDontCare:
      return TraceViewer::Store::kDontCare;
    default:
      return TraceViewer::Store::kNone;
  }
}

// A texture the view can draw: written by the pass and readable by shaders.
bool Viewable(MTL::Texture* texture) {
  return texture && (texture->usage() & MTL::TextureUsageShaderRead) &&
         texture->storageMode() != MTL::StorageModeMemoryless &&
         texture->pixelFormat() != MTL::PixelFormatStencil8;
}

enum class ViewKind { kFloat, kUint, kDepth, kCount };

ViewKind KindOf(MTL::PixelFormat format) {
  switch (format) {
    case MTL::PixelFormatDepth32Float:
    case MTL::PixelFormatDepth32Float_Stencil8:
    case MTL::PixelFormatDepth16Unorm:
      return ViewKind::kDepth;
    case MTL::PixelFormatR32Uint:
    case MTL::PixelFormatRG32Uint:
    case MTL::PixelFormatRGBA32Uint:
    case MTL::PixelFormatRGBA16Uint:
    case MTL::PixelFormatRG16Uint:
    case MTL::PixelFormatR16Uint:
    case MTL::PixelFormatRGBA8Uint:
      return ViewKind::kUint;
    default:
      return ViewKind::kFloat;
  }
}

// Draws a render target into the view, aspect fitted. Integer targets hold
// packed guest formats, shown as their low bytes; depth is spread out so near
// and far differ.
const char kViewShaders[] = R"(
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 position [[position]]; float2 uv; };
struct Params { float2 size; uint wide; };
vertex VOut view_vs(uint id [[vertex_id]]) {
  float2 p = float2((id << 1) & 2, id & 2);
  VOut o;
  o.position = float4(p * 2.0 - 1.0, 0.0, 1.0);
  o.uv = float2(p.x, 1.0 - p.y);
  return o;
}
static uint2 texel(float2 uv, float2 size) {
  return uint2(clamp(uv * size, float2(0.0), size - 1.0));
}
static float4 show_uint(uint4 v, bool wide) {
  if (wide) {
    return float4(float3(v.rgb & 0xFFFF) / 65535.0, 1.0);
  }
  uint x = v.r;
  return float4(float((x) & 0xFF) / 255.0, float((x >> 8) & 0xFF) / 255.0,
                float((x >> 16) & 0xFF) / 255.0, 1.0);
}
// Depth is stretched over the range the target holds (found by
// view_depth_range), so detail shows whatever the depth layout.
static float4 show_depth(float d, device const uint* range) {
  float lo = as_type<float>(range[0]), hi = as_type<float>(range[1]);
  float g = hi > lo ? saturate((d - lo) / (hi - lo)) : 0.5;
  return float4(g, g, g, 1.0);
}
kernel void view_depth_range(depth2d<float> t [[texture(0)]],
                             device atomic_uint* range [[buffer(0)]],
                             uint2 id [[thread_position_in_grid]]) {
  if (id.x >= t.get_width() || id.y >= t.get_height()) return;
  uint d = as_type<uint>(saturate(t.read(id)));
  atomic_fetch_min_explicit(&range[0], d, memory_order_relaxed);
  atomic_fetch_max_explicit(&range[1], d, memory_order_relaxed);
}
kernel void view_depth_range_ms(depth2d_ms<float> t [[texture(0)]],
                                device atomic_uint* range [[buffer(0)]],
                                uint2 id [[thread_position_in_grid]]) {
  if (id.x >= t.get_width() || id.y >= t.get_height()) return;
  uint d = as_type<uint>(saturate(t.read(id, 0)));
  atomic_fetch_min_explicit(&range[0], d, memory_order_relaxed);
  atomic_fetch_max_explicit(&range[1], d, memory_order_relaxed);
}
fragment float4 view_float(VOut in [[stage_in]], texture2d<float> t [[texture(0)]],
                           constant Params& p [[buffer(0)]]) {
  return float4(saturate(t.read(texel(in.uv, p.size)).rgb), 1.0);
}
fragment float4 view_float_ms(VOut in [[stage_in]], texture2d_ms<float> t [[texture(0)]],
                              constant Params& p [[buffer(0)]]) {
  return float4(saturate(t.read(texel(in.uv, p.size), 0).rgb), 1.0);
}
fragment float4 view_uint(VOut in [[stage_in]], texture2d<uint> t [[texture(0)]],
                          constant Params& p [[buffer(0)]]) {
  return show_uint(t.read(texel(in.uv, p.size)), p.wide != 0);
}
fragment float4 view_uint_ms(VOut in [[stage_in]], texture2d_ms<uint> t [[texture(0)]],
                             constant Params& p [[buffer(0)]]) {
  return show_uint(t.read(texel(in.uv, p.size), 0), p.wide != 0);
}
fragment float4 view_depth(VOut in [[stage_in]], depth2d<float> t [[texture(0)]],
                           constant Params& p [[buffer(0)]],
                           device const uint* range [[buffer(1)]]) {
  return show_depth(t.read(texel(in.uv, p.size)), range);
}
fragment float4 view_depth_ms(VOut in [[stage_in]], depth2d_ms<float> t [[texture(0)]],
                              constant Params& p [[buffer(0)]],
                              device const uint* range [[buffer(1)]]) {
  return show_depth(t.read(texel(in.uv, p.size), 0), range);
}
)";

}  // namespace

class TraceViewer::Impl : public MetalPassObserver {
 public:
  ~Impl() override {
    ReleaseTextures(view_textures_);
    ReleaseTextures(pass_textures_);
    if (final_texture_) {
      final_texture_->release();
    }
    for (auto* pipeline : pipelines_) {
      if (pipeline) {
        pipeline->release();
      }
    }
    for (auto* pipeline : depth_range_) {
      if (pipeline) {
        pipeline->release();
      }
    }
    if (depth_range_buffer_) {
      depth_range_buffer_->release();
    }
    if (samples_) {
      samples_->release();
    }
    if (queue_) {
      queue_->release();
    }
    if (layer_) {
      layer_->release();
    }
  }

  // The UI side.
  std::mutex mutex_;
  std::condition_variable wake_;
  std::deque<std::function<void()>> requests_;
  // The latest seek asked for: dragging asks faster than seeks play.
  std::function<void()> seek_;
  State state_;
  std::function<void()> on_change_;
  bool quit_ = false;
  CA::MetalLayer* layer_ = nullptr;

  bool Quitting() {
    std::lock_guard<std::mutex> lock(mutex_);
    return quit_;
  }

  void Request(std::function<void()> request) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      requests_.push_back(std::move(request));
    }
    wake_.notify_all();
  }

  void RequestSeek(std::function<void()> seek) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      seek_ = std::move(seek);
    }
    wake_.notify_all();
  }

  // MetalPassObserver, on the command processor's thread.
  void BeginPass(MTL::RenderPassDescriptor* descriptor) override {
    std::array<MTL::Texture*, 5> textures{};
    for (uint32_t i = 0; i < 4; ++i) {
      textures[i] = descriptor->colorAttachments()->object(i)->texture();
    }
    textures[kAttachmentDepth] = descriptor->depthAttachment()->texture();
    std::lock_guard<std::mutex> lock(observer_mutex_);
    {
      Pass pass;
      pass.first_command = current_command_;
      pass.first_draw = frame_draws_;
      pass.area_height = uint32_t(descriptor->renderTargetHeight());
      MTL::Texture* first = nullptr;
      for (uint32_t i = 0; i < 4; ++i) {
        MTL::Texture* texture = textures[i];
        if (!texture) {
          continue;
        }
        ++pass.color_count;
        if (!pass.formats.empty()) {
          pass.formats += " · ";
        }
        pass.formats += PassFormatName(texture->pixelFormat());
        if (!first) {
          first = texture;
          pass.color_load =
              ToLoad(descriptor->colorAttachments()->object(i)->loadAction());
        }
      }
      if (MTL::Texture* depth = textures[kAttachmentDepth]) {
        pass.depth = true;
        if (!pass.formats.empty()) {
          pass.formats += " · ";
        }
        pass.formats += PassFormatName(depth->pixelFormat());
        pass.depth_load = ToLoad(descriptor->depthAttachment()->loadAction());
        if (!first) {
          first = depth;
        }
      }
      if (first) {
        pass.width = uint32_t(first->width());
        pass.height = uint32_t(first->height());
        pass.samples = uint32_t(first->sampleCount());
      }
      live_.push_back(std::move(pass));
      live_slots_.emplace_back();
    }
    MTL::RenderPassSampleBufferAttachmentDescriptor* attachment =
        descriptor->sampleBufferAttachments()->object(0);
    if (timing_ && samples_ && samples_used_ < kTimedPassCapacity) {
      NS::UInteger base = NS::UInteger(samples_used_) * kSamplesPerPass;
      attachment->setSampleBuffer(samples_);
      attachment->setStartOfVertexSampleIndex(base);
      attachment->setEndOfVertexSampleIndex(base + 1);
      attachment->setStartOfFragmentSampleIndex(base + 2);
      attachment->setEndOfFragmentSampleIndex(base + 3);
      live_slots_.back().push_back(samples_used_++);
    } else {
      attachment->setSampleBuffer(nullptr);
    }
  }

  void Draw(uint32_t) override {
    std::lock_guard<std::mutex> lock(observer_mutex_);
    ++frame_draws_;
    if (!live_.empty()) {
      ++live_.back().draws;
    }
  }

  void EndPass(MTL::RenderPassDescriptor* descriptor) override {
    std::lock_guard<std::mutex> lock(observer_mutex_);
    if (!live_.empty()) {
      Pass& pass = live_.back();
      // What the render target cache will decide for the undecided ones.
      auto store = [&](MTL::RenderPassAttachmentDescriptor* attachment) {
        MTL::StoreAction action = attachment->storeAction();
        if (action == MTL::StoreActionUnknown) {
          MetalRenderTargetCache* cache = cp_->render_target_cache();
          action = cache && cache->IsStoreDead(attachment->texture())
                       ? MTL::StoreActionDontCare
                       : MTL::StoreActionStore;
        }
        return ToStore(action);
      };
      for (uint32_t i = 0; i < 4; ++i) {
        auto* color = descriptor->colorAttachments()->object(i);
        if (color->texture()) {
          pass.color_store = store(color);
          break;
        }
      }
      if (descriptor->depthAttachment()->texture()) {
        pass.depth_store = store(descriptor->depthAttachment());
      }
    }
    // The targets of the pass that ended last are the ones the view shows.
    ReleaseTextures(pass_textures_);
    for (uint32_t i = 0; i < 4; ++i) {
      pass_textures_[i] = descriptor->colorAttachments()->object(i)->texture();
    }
    pass_textures_[kAttachmentDepth] = descriptor->depthAttachment()->texture();
    pass_area_height_ = uint32_t(descriptor->renderTargetHeight());
    for (MTL::Texture* texture : pass_textures_) {
      if (texture) {
        texture->retain();
      }
    }
  }

  // The replay side.
  MetalCommandProcessor* cp_ = nullptr;
  TracePlayer* player_ = nullptr;
  MTL::Device* device_ = nullptr;
  MTL::CommandQueue* queue_ = nullptr;
  std::array<MTL::RenderPipelineState*, 6> pipelines_{};
  std::array<MTL::ComputePipelineState*, 2> depth_range_{};
  MTL::Buffer* depth_range_buffer_ = nullptr;
  MTL::CounterSampleBuffer* samples_ = nullptr;
  double gpu_tick_ns_ = 1.0;

  // Guarded by observer_mutex_; written on the command processor's thread.
  std::mutex observer_mutex_;
  std::vector<Pass> live_;
  std::vector<std::vector<uint32_t>> live_slots_;
  std::array<MTL::Texture*, 5> pass_textures_{};
  uint32_t pass_area_height_ = 0;
  uint32_t frame_draws_ = 0;
  uint32_t samples_used_ = 0;
  bool timing_ = false;
  // The command playing, in a full-frame replay.
  int current_command_ = -1;
  // The draws played before the pass the step replay is in.
  uint32_t step_pass_draw0_ = 0;

  // Replay thread only.
  int frame_ = 0;
  int command_ = -1;
  Mode mode_ = Mode::kStep;
  bool playing_ = false;
  float step_rate_ = 30.0f;
  int attachment_ = -1;
  std::array<MTL::Texture*, 5> view_textures_{};
  uint32_t view_area_height_ = 0;
  // Per frame: the command each pass starts at, from an indexing replay.
  // Per frame, the command each pass starts in. Passes come from full-frame
  // replays only: the command processor ends the open encoder whenever it
  // idles, so a stepped replay splits them.
  std::vector<std::vector<int>> pass_starts_;
  // What a full-frame run is for.
  enum class RunKind {
    kIndex,      // finds the passes and builds every pipeline; not timed
    kLegacy,     // Trace Bench's: counter samples on every pass, all counted
    kWarm,       // not counted
    kHeadline,   // whole frame, no counter samples
    kBreakdown,  // counter samples on every pass
    kView,       // full-speed play, drawn after; not counted
  };
  struct Measured {
    std::vector<Pass> passes;
    // Breakdown runs: per pass busy, vertex and fragment time.
    std::deque<std::vector<double>> runs;
    std::deque<double> breakdown_frame_runs;
    // Headline runs (Trace Bench: the same runs as the breakdown's).
    std::deque<double> frame_runs;
  };
  std::vector<Measured> measured_;
  uint64_t last_gpu_ns_ = 0;
  // GPU Lab's way of measuring and showing (TraceViewer::SetGpuLab).
  bool gpu_lab_ = false;
  // The presenter's picture of the frame, as the player showed it last.
  MTL::Texture* final_texture_ = nullptr;
  int final_frame_ = -1;
  std::string status_;
  std::string trace_name_;
  bool timing_supported_ = false;

  static void ReleaseTextures(std::array<MTL::Texture*, 5>& textures) {
    for (MTL::Texture*& texture : textures) {
      if (texture) {
        texture->release();
      }
      texture = nullptr;
    }
  }

  int CommandCount(int frame) const {
    return int(player_->frame(frame)->commands.size());
  }

  template <typename F>
  void OnGpuThread(F&& f) {
    threading::Fence fence;
    cp_->CallInThread([&]() {
      f();
      fence.Signal();
    });
    fence.Wait();
  }

  bool Setup() {
    device_ = cp_->GetMetalDevice();
    queue_ = device_->newCommandQueue();
    NS::Error* error = nullptr;
    NS::String* source =
        NS::String::string(kViewShaders, NS::UTF8StringEncoding);
    MTL::Library* library = device_->newLibrary(source, nullptr, &error);
    if (!library) {
      XELOGE("Trace viewer: view shaders failed to compile: {}",
             error ? error->localizedDescription()->utf8String() : "");
      return false;
    }
    MTL::Function* vs = library->newFunction(
        NS::String::string("view_vs", NS::UTF8StringEncoding));
    const char* fragments[] = {"view_float", "view_float_ms",
                               "view_uint",  "view_uint_ms",
                               "view_depth", "view_depth_ms"};
    for (size_t i = 0; i < pipelines_.size(); ++i) {
      MTL::Function* fs = library->newFunction(
          NS::String::string(fragments[i], NS::UTF8StringEncoding));
      auto* desc = MTL::RenderPipelineDescriptor::alloc()->init();
      desc->setVertexFunction(vs);
      desc->setFragmentFunction(fs);
      desc->colorAttachments()->object(0)->setPixelFormat(
          MTL::PixelFormatBGRA8Unorm);
      pipelines_[i] = device_->newRenderPipelineState(desc, &error);
      desc->release();
      if (fs) {
        fs->release();
      }
    }
    for (size_t i = 0; i < depth_range_.size(); ++i) {
      MTL::Function* cs = library->newFunction(
          NS::String::string(i ? "view_depth_range_ms" : "view_depth_range",
                             NS::UTF8StringEncoding));
      depth_range_[i] =
          cs ? device_->newComputePipelineState(cs, &error) : nullptr;
      if (cs) {
        cs->release();
      }
    }
    depth_range_buffer_ = device_->newBuffer(2 * sizeof(uint32_t),
                                             MTL::ResourceStorageModeShared);
    if (vs) {
      vs->release();
    }
    library->release();

    if (device_->supportsCounterSampling(
            MTL::CounterSamplingPointAtStageBoundary)) {
      MTL::CounterSet* timestamps = nullptr;
      NS::Array* sets = device_->counterSets();
      for (NS::UInteger i = 0; sets && i < sets->count(); ++i) {
        auto* set = sets->object<MTL::CounterSet>(i);
        if (set->name()->isEqualToString(MTL::CommonCounterSetTimestamp)) {
          timestamps = set;
        }
      }
      if (timestamps) {
        auto* desc = MTL::CounterSampleBufferDescriptor::alloc()->init();
        desc->setCounterSet(timestamps);
        desc->setSampleCount(kTimedPassCapacity * kSamplesPerPass);
        desc->setStorageMode(MTL::StorageModeShared);
        samples_ = device_->newCounterSampleBuffer(desc, &error);
        desc->release();
      }
    }
    timing_supported_ = samples_ != nullptr;
    return true;
  }

  void ResetFrameObservation() {
    std::lock_guard<std::mutex> lock(observer_mutex_);
    live_.clear();
    live_slots_.clear();
    frame_draws_ = 0;
    step_pass_draw0_ = 0;
    samples_used_ = 0;
  }

  // Plays command of the current frame; the one before it was the last
  // played, or it is the first.
  void PlayCommand(int command) {
    if (size_t(frame_) < pass_starts_.size()) {
      const std::vector<int>& starts = pass_starts_[frame_];
      if (std::find(starts.begin(), starts.end(), command) != starts.end()) {
        std::lock_guard<std::mutex> lock(observer_mutex_);
        step_pass_draw0_ = frame_draws_;
      }
    }
    if (command == 0) {
      player_->PlayFramePrefix(frame_, 0);
    } else {
      player_->SeekCommand(command);
    }
    player_->WaitOnPlayback();
    command_ = command;
  }

  // Starts frame over (it replays from its start, like later trace_dump
  // passes do).
  void BeginFrame(int frame) {
    if (frame <= frame_ || command_ < 0) {
      // Earlier frames' guest memory writes land before any replays over.
      OnGpuThread([&]() { cp_->AwaitAllQueueOperationsCompletion(); });
    }
    frame_ = frame;
    command_ = -1;
    ResetFrameObservation();
  }

  int NextFrame(int frame) const {
    int count = player_->frame_count();
    for (int i = 1; i <= count; ++i) {
      int next = (frame + i) % count;
      if (CommandCount(next)) {
        return next;
      }
    }
    return frame;
  }

  // One command forward, into the next frame after the last.
  void StepCommand() {
    if (command_ + 1 >= CommandCount(frame_)) {
      BeginFrame(NextFrame(frame_));
    }
    PlayCommand(command_ + 1);
  }

  // Ends the open pass, so what it drew so far can be shown, and waits for
  // the GPU.
  void Settle() {
    OnGpuThread([&]() { cp_->AwaitAllQueueOperationsCompletion(); });
    if (gpu_lab_ && command_ >= 0 && command_ + 1 >= CommandCount(frame_)) {
      CaptureFinal();
    }
    std::lock_guard<std::mutex> lock(observer_mutex_);
    ReleaseTextures(view_textures_);
    view_textures_ = pass_textures_;
    view_area_height_ = pass_area_height_;
    for (MTL::Texture* texture : view_textures_) {
      if (texture) {
        texture->retain();
      }
    }
  }

  // Plays the commands up to target at once.
  void PlayTo(int target) {
    if (target <= command_) {
      return;
    }
    if (command_ < 0) {
      player_->PlayFramePrefix(frame_, target);
    } else {
      player_->SeekCommand(target);
    }
    player_->WaitOnPlayback();
    command_ = target;
  }

  void SeekCommandImpl(int target) {
    int count = CommandCount(frame_);
    target = std::clamp(target, -1, count - 1);
    if (target < command_) {
      BeginFrame(frame_);
    }
    // To the start of target's pass first, for the draws before it.
    int pass = PassOfCommand(target);
    if (pass >= 0) {
      int start = pass_starts_[frame_][pass];
      if (command_ < start) {
        PlayTo(start - 1);
        std::lock_guard<std::mutex> lock(observer_mutex_);
        step_pass_draw0_ = frame_draws_;
      }
    }
    PlayTo(target);
    Settle();
  }

  int PassOfCommand(int command) const {
    if (size_t(frame_) >= pass_starts_.size()) {
      return -1;
    }
    const std::vector<int>& starts = pass_starts_[frame_];
    int pass = -1;
    for (size_t i = 0; i < starts.size(); ++i) {
      if (starts[i] <= command) {
        pass = int(i);
      }
    }
    return pass;
  }

  void SeekPassEndImpl(int pass) {
    if (size_t(frame_) >= pass_starts_.size()) {
      return;
    }
    const std::vector<int>& starts = pass_starts_[frame_];
    if (pass < 0 || size_t(pass) >= starts.size()) {
      return;
    }
    int end = size_t(pass + 1) < starts.size() ? starts[pass + 1] - 1
                                               : CommandCount(frame_) - 1;
    SeekCommandImpl(end);
  }

  void StepPassImpl() {
    if (command_ + 1 >= CommandCount(frame_)) {
      BeginFrame(NextFrame(frame_));
    }
    int pass = std::max(PassOfCommand(command_ + 1), 0);
    SeekPassEndImpl(pass);
  }

  // Plays the next frame whole, command by command with every command queued
  // before the command processor starts, so it never idles in the frame.
  // Returns the frame's GPU time in ms; < 0 if not
  // measured.
  double PlayFullFrame(RunKind kind) {
    const bool index = kind == RunKind::kIndex;
    int frame = NextFrame(frame_);
    BeginFrame(frame);
    {
      std::lock_guard<std::mutex> lock(observer_mutex_);
      timing_ =
          (kind == RunKind::kBreakdown || kind == RunKind::kLegacy) && samples_;
    }
    MTL::Timestamp cpu0 = 0, gpu0 = 0, cpu1 = 0, gpu1 = 0;
    device_->sampleTimestamps(&cpu0, &gpu0);
    uint64_t wall0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    int last = CommandCount(frame) - 1;
    {
      // Command by command, each after a note of which it is, so every pass
      // learns where it starts. All of it is queued before the command
      // processor may start, so it never idles in the frame.
      threading::Fence gate;
      cp_->CallInThread([&gate]() { gate.Wait(); });
      for (int c = 0; c <= last; ++c) {
        cp_->CallInThread([this, c]() {
          std::lock_guard<std::mutex> lock(observer_mutex_);
          current_command_ = c;
        });
        if (c) {
          player_->SeekCommand(c);
        } else {
          player_->PlayFramePrefix(frame, 0);
        }
      }
      gate.Signal();
      OnGpuThread([]() {});
      // Every playback has ended; this takes the event they set.
      player_->WaitOnPlayback();
      command_ = last;
    }
    uint64_t gpu_ns = 0, command_buffers = 0;
    OnGpuThread(
        [&]() { gpu_ns = cp_->AwaitCompletedGpuTimeNs(&command_buffers); });
    device_->sampleTimestamps(&cpu1, &gpu1);
    uint64_t wall1 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    // GPU ticks against a clock known to count nanoseconds (the CPU stamp's
    // unit differs between devices).
    if (gpu1 > gpu0 && wall1 > wall0) {
      gpu_tick_ns_ = double(wall1 - wall0) / double(gpu1 - gpu0);
    }
    double frame_ms = (gpu_ns - last_gpu_ns_) * 1e-6;
    last_gpu_ns_ = gpu_ns;
    // What the frame came out as, now that it is done.
    if (gpu_lab_ && kind != RunKind::kWarm && kind != RunKind::kHeadline) {
      CaptureFinal();
    }

    std::lock_guard<std::mutex> lock(observer_mutex_);
    timing_ = false;
    if (kind != RunKind::kWarm && kind != RunKind::kHeadline) {
      ReleaseTextures(view_textures_);
      view_textures_ = pass_textures_;
      view_area_height_ = pass_area_height_;
      for (MTL::Texture* texture : view_textures_) {
        if (texture) {
          texture->retain();
        }
      }
    }
    if (size_t(frame) >= pass_starts_.size()) {
      pass_starts_.resize(frame + 1);
      measured_.resize(frame + 1);
    }
    std::vector<int>& starts = pass_starts_[frame];
    starts.clear();
    for (const Pass& pass : live_) {
      starts.push_back(pass.first_command);
    }
    if (index) {
      return -1.0;
    }
    Measured& measured = measured_[frame];
    if (kind == RunKind::kHeadline) {
      measured.frame_runs.push_back(frame_ms);
      while (measured.frame_runs.size() > kHeadlineRuns) {
        measured.frame_runs.pop_front();
      }
    }
    if (kind != RunKind::kBreakdown && kind != RunKind::kLegacy) {
      samples_used_ = 0;
      return frame_ms;
    }
    // Per pass: busy time, vertex stage, fragment stage.
    std::vector<double> times(live_.size() * 3, -1.0);
    if (samples_ && samples_used_) {
      NS::Data* data = samples_->resolveCounterRange(
          NS::Range(0, samples_used_ * kSamplesPerPass));
      if (data) {
        auto* t = static_cast<const MTL::CounterResultTimestamp*>(
            data->mutableBytes());
        // A stage a pass didn't run leaves its slot as an earlier frame wrote
        // it, so only the timestamps taken during this frame count.
        auto valid = [&](uint64_t x) {
          return x && x != MTL::CounterErrorValue && x >= gpu0 && x <= gpu1;
        };
        // Passes overlap on a tile GPU: one's vertex work runs while an
        // earlier one's fragments do. Each pass gets the busy time from its
        // start, or the end of the passes that finished before it, to its end,
        // so the passes add up to the time the GPU was busy with them.
        struct Span {
          uint64_t begin, end;
          size_t pass;
        };
        std::vector<Span> spans;
        for (size_t p = 0; p < live_.size(); ++p) {
          for (uint32_t slot : live_slots_[p]) {
            uint64_t begin = 0, end = 0;
            for (uint32_t s : {0u, 2u}) {
              uint64_t x = t[slot * kSamplesPerPass + s].timestamp;
              if (valid(x) && (!begin || x < begin)) {
                begin = x;
              }
            }
            for (uint32_t s : {1u, 3u}) {
              uint64_t x = t[slot * kSamplesPerPass + s].timestamp;
              if (valid(x) && x > end) {
                end = x;
              }
            }
            if (begin && end >= begin) {
              spans.push_back({begin, end, p});
            }
            // Each stage from its own start to its end; they overlap each
            // other and other passes' stages.
            for (uint32_t stage = 0; stage < 2; ++stage) {
              uint64_t from = t[slot * kSamplesPerPass + stage * 2].timestamp;
              uint64_t to = t[slot * kSamplesPerPass + stage * 2 + 1].timestamp;
              if (valid(from) && valid(to) && to >= from) {
                double& ms = times[p * 3 + 1 + stage];
                ms =
                    std::max(ms, 0.0) + double(to - from) * gpu_tick_ns_ * 1e-6;
              }
            }
          }
        }
        std::sort(spans.begin(), spans.end(),
                  [](const Span& a, const Span& b) { return a.end < b.end; });
        uint64_t covered = 0;
        for (const Span& span : spans) {
          uint64_t from = std::max(span.begin, covered);
          double ms = span.end > from
                          ? double(span.end - from) * gpu_tick_ns_ * 1e-6
                          : 0.0;
          double& busy = times[span.pass * 3];
          busy = std::max(busy, 0.0) + ms;
          covered = std::max(covered, span.end);
        }
      }
    }
    double passes_ms = 0.0;
    for (size_t p = 0; p < live_.size(); ++p) {
      passes_ms += std::max(times[p * 3], 0.0);
    }
    XELOGI("Trace viewer: frame {} GPU {:.2f} ms, {} passes {:.2f} ms", frame,
           frame_ms, live_.size(), passes_ms);
    samples_used_ = 0;
    const size_t kept =
        kind == RunKind::kLegacy ? kMeasuredRuns : kBreakdownRuns;
    if (measured.passes.size() != live_.size()) {
      measured.runs.clear();
      measured.breakdown_frame_runs.clear();
      if (kind == RunKind::kLegacy) {
        measured.frame_runs.clear();
      }
    }
    measured.passes = live_;
    measured.runs.push_back(std::move(times));
    measured.breakdown_frame_runs.push_back(frame_ms);
    if (kind == RunKind::kLegacy) {
      measured.frame_runs.push_back(frame_ms);
    }
    while (measured.runs.size() > kept) {
      measured.runs.pop_front();
    }
    while (measured.breakdown_frame_runs.size() > kept) {
      measured.breakdown_frame_runs.pop_front();
    }
    while (measured.frame_runs.size() > kept && kind == RunKind::kLegacy) {
      measured.frame_runs.pop_front();
    }
    return frame_ms;
  }

  // The presenter's picture of the frame the player just played: the guest
  // front buffer through the gamma ramp and the presenter's output
  // conversion, as the swap made it.
  void CaptureFinal() {
    GraphicsSystem* graphics = cp_->graphics_system();
    ui::Presenter* presenter = graphics ? graphics->presenter() : nullptr;
    if (!presenter) {
      return;
    }
    if (!cp_->HasSeenSwap()) {
      // A frame without a swap would leave nothing to show.
      OnGpuThread([&]() { cp_->ForceIssueSwap(); });
    }
    ui::RawImage image;
    if (!presenter->CaptureGuestOutput(image) || !image.width ||
        !image.height) {
      return;
    }
    auto* desc = MTL::TextureDescriptor::texture2DDescriptor(
        MTL::PixelFormatRGBA8Unorm, image.width, image.height, false);
    desc->setUsage(MTL::TextureUsageShaderRead);
    desc->setStorageMode(MTL::StorageModeShared);
    MTL::Texture* texture = device_->newTexture(desc);
    if (!texture) {
      return;
    }
    texture->replaceRegion(MTL::Region(0, 0, image.width, image.height), 0,
                           image.data.data(), image.stride);
    std::lock_guard<std::mutex> lock(observer_mutex_);
    if (final_texture_) {
      final_texture_->release();
    }
    final_texture_ = texture;
    final_frame_ = frame_;
  }

  // The texture on show and its attachment number; the final image once the
  // frame is played to its end, or when asked for, else the first target the
  // pass drew.
  MTL::Texture* ShownTexture(int* attachment, uint32_t* mask) {
    *mask = 0;
    for (int i = 0; i < 5; ++i) {
      if (Viewable(view_textures_[i])) {
        *mask |= 1u << i;
      }
    }
    if (final_texture_) {
      *mask |= 1u << kAttachmentFinal;
    }
    int shown = attachment_;
    if (shown < 0 && final_texture_ && command_ >= 0 &&
        command_ + 1 >= CommandCount(frame_)) {
      shown = kAttachmentFinal;
    }
    if (shown < 0 || !(*mask & (1u << shown))) {
      shown = -1;
      for (int i = 0; i < 5; ++i) {
        // Depth only when no color target shows anything.
        if (*mask & (1u << i)) {
          shown = i;
          break;
        }
      }
      if (shown < 0 && final_texture_) {
        shown = kAttachmentFinal;
      }
    }
    *attachment = shown;
    if (shown == kAttachmentFinal) {
      return final_texture_;
    }
    return shown >= 0 ? view_textures_[shown] : nullptr;
  }

  // The part of texture that is picture: the rows a pass could touch, when
  // it says, and not the padding of a pitch rounded up to whole 80-pixel
  // EDRAM tiles (the columns the guest's picture doesn't reach were never
  // drawn): GPU Lab crops it to the width of the picture the presenter showed.
  // The final image is whole.
  void ShownSize(MTL::Texture* texture, int attachment, uint32_t* width,
                 uint32_t* height) {
    *width = uint32_t(texture->width());
    *height = uint32_t(texture->height());
    if (attachment == kAttachmentFinal) {
      return;
    }
    if (view_area_height_ && view_area_height_ < *height) {
      *height = view_area_height_;
    }
    if (gpu_lab_ && final_texture_) {
      uint32_t final_width = uint32_t(final_texture_->width());
      if (*width > final_width && *width - final_width < 80) {
        *width = final_width;
      }
    }
  }

  // Draws texture into target, fitted; the same for the screen and for the
  // bench's read-back.
  void EncodeView(MTL::CommandBuffer* cb, MTL::Texture* target,
                  MTL::Texture* texture, int attachment) {
    bool ms =
        texture && texture->textureType() == MTL::TextureType2DMultisample;
    if (texture && KindOf(texture->pixelFormat()) == ViewKind::kDepth &&
        depth_range_[ms] && depth_range_buffer_) {
      auto* range = static_cast<uint32_t*>(depth_range_buffer_->contents());
      range[0] = 0x7F800000u;  // +inf
      range[1] = 0;
      MTL::ComputeCommandEncoder* compute = cb->computeCommandEncoder();
      compute->setComputePipelineState(depth_range_[ms]);
      compute->setTexture(texture, 0);
      compute->setBuffer(depth_range_buffer_, 0, 0);
      compute->dispatchThreads(
          MTL::Size(texture->width(), texture->height(), 1),
          MTL::Size(16, 16, 1));
      compute->endEncoding();
    }
    auto* pass = MTL::RenderPassDescriptor::renderPassDescriptor();
    auto* color = pass->colorAttachments()->object(0);
    color->setTexture(target);
    color->setLoadAction(MTL::LoadActionClear);
    color->setClearColor(MTL::ClearColor(0.035, 0.035, 0.043, 1.0));
    color->setStoreAction(MTL::StoreActionStore);
    MTL::RenderCommandEncoder* encoder = cb->renderCommandEncoder(pass);
    if (texture) {
      double dw = double(target->width());
      double dh = double(target->height());
      uint32_t shown_w, shown_h;
      ShownSize(texture, attachment, &shown_w, &shown_h);
      double tw = double(shown_w), th = double(shown_h);
      double scale = std::min(dw / tw, dh / th);
      double w = tw * scale, h = th * scale;
      encoder->setViewport(
          MTL::Viewport{(dw - w) * 0.5, (dh - h) * 0.5, w, h, 0.0, 1.0});
      ViewKind kind = KindOf(texture->pixelFormat());
      MTL::RenderPipelineState* pipeline =
          pipelines_[size_t(kind) * 2 + (ms ? 1 : 0)];
      if (pipeline) {
        MTL::PixelFormat format = texture->pixelFormat();
        struct {
          float size[2];
          uint32_t wide;
        } params = {{float(tw), float(th)},
                    format == MTL::PixelFormatRGBA16Uint ||
                        format == MTL::PixelFormatRG16Uint};
        encoder->setRenderPipelineState(pipeline);
        encoder->setFragmentTexture(texture, 0);
        encoder->setFragmentBytes(&params, sizeof(params), 0);
        encoder->setFragmentBuffer(depth_range_buffer_, 0, 1);
        encoder->drawPrimitives(MTL::PrimitiveTypeTriangle, NS::UInteger(0),
                                NS::UInteger(3));
      }
    }
    encoder->endEncoding();
  }

  // The image on show at the size of its attachment, for the bench.
  bool ReadShown(uint32_t* width, uint32_t* height,
                 std::vector<uint8_t>* rgba) {
    NS::AutoreleasePool* pool = NS::AutoreleasePool::alloc()->init();
    int attachment;
    uint32_t mask;
    MTL::Texture* texture = ShownTexture(&attachment, &mask);
    bool ok = false;
    if (texture) {
      uint32_t w, h;
      ShownSize(texture, attachment, &w, &h);
      auto* desc = MTL::TextureDescriptor::texture2DDescriptor(
          MTL::PixelFormatBGRA8Unorm, w, h, false);
      desc->setUsage(MTL::TextureUsageRenderTarget);
      desc->setStorageMode(MTL::StorageModeShared);
      MTL::Texture* target = device_->newTexture(desc);
      if (target) {
        MTL::CommandBuffer* cb = queue_->commandBuffer();
        EncodeView(cb, target, texture, attachment);
        cb->commit();
        cb->waitUntilCompleted();
        rgba->resize(size_t(w) * h * 4);
        target->getBytes(rgba->data(), size_t(w) * 4, MTL::Region(0, 0, w, h),
                         0);
        for (size_t i = 0; i < rgba->size(); i += 4) {
          std::swap((*rgba)[i], (*rgba)[i + 2]);
        }
        *width = w;
        *height = h;
        target->release();
        ok = true;
      }
    }
    pool->release();
    return ok;
  }

  void Display() {
    CA::MetalLayer* layer;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      layer = layer_;
      if (layer) {
        layer->retain();
      }
    }
    if (!layer) {
      return;
    }
    NS::AutoreleasePool* pool = NS::AutoreleasePool::alloc()->init();
    int attachment;
    uint32_t mask;
    MTL::Texture* texture = ShownTexture(&attachment, &mask);
    CA::MetalDrawable* drawable = layer->nextDrawable();
    if (drawable) {
      MTL::CommandBuffer* cb = queue_->commandBuffer();
      EncodeView(cb, drawable->texture(), texture, attachment);
      cb->presentDrawable(drawable);
      cb->commit();
      cb->waitUntilCompleted();
    }
    pool->release();
    layer->release();
  }

  void Publish() {
    State s;
    s.trace_name = trace_name_;
    s.status = status_;
    s.loaded = !pass_starts_.empty();
    s.mode = mode_;
    s.playing = playing_;
    s.step_rate = step_rate_;
    s.frame = frame_;
    s.frame_count = player_ ? player_->frame_count() : 0;
    s.command = command_;
    s.command_count = player_ ? CommandCount(frame_) : 0;
    s.timing_supported = timing_supported_;
    {
      std::lock_guard<std::mutex> lock(observer_mutex_);
      s.frame_draws = frame_draws_;
      std::vector<Pass> passes;
      if (size_t(frame_) < measured_.size() &&
          !measured_[frame_].passes.empty()) {
        const Measured& m = measured_[frame_];
        passes = m.passes;
        double total = 0.0;
        bool any = false;
        auto mean = [&](size_t i) {
          double sum = 0.0;
          int n = 0;
          for (const auto& run : m.runs) {
            if (i < run.size() && run[i] >= 0.0) {
              sum += run[i];
              ++n;
            }
          }
          return n ? sum / n : -1.0;
        };
        for (size_t p = 0; p < passes.size(); ++p) {
          passes[p].gpu_ms = mean(p * 3);
          passes[p].vertex_ms = mean(p * 3 + 1);
          passes[p].fragment_ms = mean(p * 3 + 2);
          if (passes[p].gpu_ms >= 0.0) {
            total += passes[p].gpu_ms;
            any = true;
          }
        }
        if (any) {
          s.passes_gpu_ms = total;
        }
        auto median = [](std::vector<double> v) {
          std::sort(v.begin(), v.end());
          size_t n = v.size();
          return n % 2 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
        };
        if (!gpu_lab_) {
          // Trace Bench: the mean over the runs that timed the passes.
          if (!m.frame_runs.empty()) {
            double sum = 0.0;
            for (double ms : m.frame_runs) {
              sum += ms;
            }
            s.frame_gpu_ms = sum / m.frame_runs.size();
          }
          s.measured_frames = uint32_t(m.runs.size());
        } else {
          if (!m.frame_runs.empty()) {
            std::vector<double> runs(m.frame_runs.begin(), m.frame_runs.end());
            s.frame_gpu_ms = median(runs);
            s.frame_gpu_min_ms = *std::min_element(runs.begin(), runs.end());
            s.frame_gpu_max_ms = *std::max_element(runs.begin(), runs.end());
          }
          if (!m.breakdown_frame_runs.empty()) {
            s.breakdown_frame_ms = median(std::vector<double>(
                m.breakdown_frame_runs.begin(), m.breakdown_frame_runs.end()));
          }
          s.measured_frames = uint32_t(m.frame_runs.size());
          s.breakdown_runs = uint32_t(m.runs.size());
        }
        // Where the step replay is, in the measured passes.
        if (mode_ == Mode::kStep && command_ >= 0) {
          s.current_pass =
              std::min(PassOfCommand(command_), int(passes.size()) - 1);
          // Draws so far in the pass the step replay is in.
          if (s.current_pass >= 0) {
            Pass& pass = passes[s.current_pass];
            pass.draws = std::min(
                pass.draws,
                frame_draws_ - std::min(frame_draws_, step_pass_draw0_));
          }
        } else {
          s.current_pass = int(passes.size()) - 1;
        }
      } else {
        passes = live_;
        s.current_pass = int(live_.size()) - 1;
      }
      s.passes = std::move(passes);
    }
    int attachment;
    uint32_t mask;
    MTL::Texture* texture = ShownTexture(&attachment, &mask);
    s.attachment = attachment;
    s.attachments_mask = mask;
    if (texture) {
      s.attachment_format = PassFormatName(texture->pixelFormat());
      ShownSize(texture, attachment, &s.view_width, &s.view_height);
      s.view_samples = uint32_t(texture->sampleCount());
    }
    std::function<void()> callback;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      s.version = state_.version + 1;
      s.finished = quit_;
      state_ = std::move(s);
      callback = on_change_;
    }
    if (callback) {
      callback();
    }
  }

  void Show() {
    Display();
    Publish();
  }
};

TraceViewer::TraceViewer() : impl_(std::make_unique<Impl>()) {}

TraceViewer::~TraceViewer() = default;

void TraceViewer::SetGpuLab(bool gpu_lab) { impl_->gpu_lab_ = gpu_lab; }

void TraceViewer::SetLayer(void* layer) {
  auto* metal_layer = static_cast<CA::MetalLayer*>(layer);
  if (metal_layer) {
    metal_layer->retain();
  }
  {
    std::lock_guard<std::mutex> lock(impl_->mutex_);
    if (impl_->layer_) {
      impl_->layer_->release();
    }
    impl_->layer_ = metal_layer;
  }
  Redraw();
}

void TraceViewer::SetChangeCallback(std::function<void()> callback) {
  std::lock_guard<std::mutex> lock(impl_->mutex_);
  impl_->on_change_ = std::move(callback);
}

TraceViewer::State TraceViewer::GetState() {
  std::lock_guard<std::mutex> lock(impl_->mutex_);
  return impl_->state_;
}

void TraceViewer::SetMode(Mode mode) {
  Impl* impl = impl_.get();
  impl->Request([impl, mode]() {
    impl->mode_ = mode;
    impl->playing_ = mode == Mode::kFullSpeed;
    impl->Publish();
  });
}

void TraceViewer::SetPlaying(bool playing) {
  Impl* impl = impl_.get();
  impl->Request([impl, playing]() {
    impl->playing_ = playing;
    impl->Publish();
  });
}

void TraceViewer::SetStepRate(float draws_per_second) {
  Impl* impl = impl_.get();
  impl->Request([impl, draws_per_second]() {
    impl->step_rate_ = std::clamp(draws_per_second, 1.0f, 240.0f);
    impl->Publish();
  });
}

void TraceViewer::StepDraw() {
  Impl* impl = impl_.get();
  impl->Request([impl]() {
    impl->mode_ = Mode::kStep;
    impl->playing_ = false;
    impl->StepCommand();
    impl->Settle();
    impl->Show();
  });
}

void TraceViewer::StepPass() {
  Impl* impl = impl_.get();
  impl->Request([impl]() {
    impl->mode_ = Mode::kStep;
    impl->playing_ = false;
    impl->StepPassImpl();
    impl->Show();
  });
}

void TraceViewer::StepBack() {
  Impl* impl = impl_.get();
  impl->Request([impl]() {
    impl->mode_ = Mode::kStep;
    impl->playing_ = false;
    impl->SeekCommandImpl(impl->command_ - 1);
    impl->Show();
  });
}

void TraceViewer::SeekCommand(int command) {
  Impl* impl = impl_.get();
  impl->RequestSeek([impl, command]() {
    impl->mode_ = Mode::kStep;
    impl->playing_ = false;
    impl->SeekCommandImpl(command);
    impl->Show();
  });
}

void TraceViewer::SeekPassEnd(int pass) {
  Impl* impl = impl_.get();
  impl->RequestSeek([impl, pass]() {
    impl->mode_ = Mode::kStep;
    impl->playing_ = false;
    impl->SeekPassEndImpl(pass);
    impl->Show();
  });
}

void TraceViewer::ShowAttachment(int attachment) {
  Impl* impl = impl_.get();
  impl->Request([impl, attachment]() {
    impl->attachment_ = attachment;
    impl->Show();
  });
}

std::string TraceViewer::DescribeMeasurement() {
  Impl* impl = impl_.get();
  std::lock_guard<std::mutex> lock(impl->observer_mutex_);
  auto list = [](const std::deque<double>& values) {
    std::string text;
    for (double ms : values) {
      text += fmt::format("{}{:.3f}", text.empty() ? "" : ", ", ms);
    }
    return text;
  };
  if (size_t(impl->frame_) >= impl->measured_.size()) {
    return "{}";
  }
  const Impl::Measured& m = impl->measured_[impl->frame_];
  return fmt::format(
      "{{\"frame_runs_ms\": [{}], \"breakdown_frame_runs_ms\": [{}]}}",
      list(m.frame_runs), list(m.breakdown_frame_runs));
}

bool TraceViewer::ReadView(uint32_t* width, uint32_t* height,
                           std::vector<uint8_t>* rgba) {
  Impl* impl = impl_.get();
  std::mutex done_mutex;
  std::condition_variable done_cv;
  bool done = false, ok = false;
  impl->Request([&]() {
    ok = impl->ReadShown(width, height, rgba);
    std::lock_guard<std::mutex> lock(done_mutex);
    done = true;
    done_cv.notify_all();
  });
  std::unique_lock<std::mutex> lock(done_mutex);
  done_cv.wait(lock, [&]() { return done; });
  return ok;
}

void TraceViewer::Redraw() {
  Impl* impl = impl_.get();
  impl->Request([impl]() {
    if (impl->cp_) {
      impl->Show();
    }
  });
}

void TraceViewer::Quit() {
  {
    std::lock_guard<std::mutex> lock(impl_->mutex_);
    impl_->quit_ = true;
  }
  impl_->wake_.notify_all();
}

void TraceViewer::ReportFailure(int exit_code) {
  std::function<void()> callback;
  {
    std::lock_guard<std::mutex> lock(impl_->mutex_);
    impl_->state_.status = fmt::format("Replay failed (exit {})", exit_code);
    impl_->state_.finished = true;
    ++impl_->state_.version;
    callback = impl_->on_change_;
  }
  if (callback) {
    callback();
  }
}

int TraceViewer::Run(MetalCommandProcessor* command_processor,
                     TracePlayer* player, const std::string& trace_name) {
  Impl* impl = impl_.get();
  impl->cp_ = command_processor;
  impl->player_ = player;
  impl->trace_name_ = trace_name;
  if (!impl->Setup()) {
    return 1;
  }
  impl->OnGpuThread([&]() { command_processor->SetPassObserver(impl); });
  int frame_count = player->frame_count();
  impl->status_ = "Indexing passes";
  impl->Publish();
  impl->frame_ = frame_count - 1;
  if (impl->gpu_lab_) {
    player->set_follow_recorded_edram(true);
  }
  // Every frame once command by command, which also compiles the shaders and
  // finds the passes.
  for (int i = 0; i < frame_count && !impl->Quitting(); ++i) {
    impl->PlayFullFrame(Impl::RunKind::kIndex);
  }
  if (!impl->gpu_lab_) {
    // Trace Bench: then every frame twice more at full speed with counter
    // samples, as it always was.
    impl->status_ = "Measuring";
    impl->Publish();
    for (int i = 0; i < frame_count * 2; ++i) {
      impl->PlayFullFrame(Impl::RunKind::kLegacy);
    }
  }
  // GPU Lab: rounds of whole frames until the GPU has warmed up and the times
  // agree (the first runs on a cold GPU take several times as long); then the
  // headline, whole frames with no counter samples; last the breakdown, with
  // a counter sample on every pass.
  if (impl->gpu_lab_) {
    impl->status_ = "Warming up";
    impl->Publish();
    {
      std::deque<double> rounds;
      auto start = std::chrono::steady_clock::now();
      for (int round = 0; round < kMaxWarmRounds && !impl->Quitting();
           ++round) {
        double round_ms = 0.0;
        for (int i = 0; i < frame_count; ++i) {
          round_ms += impl->PlayFullFrame(Impl::RunKind::kWarm);
        }
        rounds.push_back(round_ms);
        if (rounds.size() > 3) {
          rounds.pop_front();
        }
        bool agree = rounds.size() == 3 && round + 1 >= kMinWarmRounds;
        if (agree) {
          double lo = *std::min_element(rounds.begin(), rounds.end());
          double hi = *std::max_element(rounds.begin(), rounds.end());
          agree = hi <= lo * 1.12;
        }
        if (agree || std::chrono::duration<double>(
                         std::chrono::steady_clock::now() - start)
                             .count() > kMaxWarmSeconds) {
          break;
        }
      }
    }
    impl->status_ = "Measuring";
    impl->Publish();
    for (size_t run = 0; run < kHeadlineRuns && !impl->Quitting(); ++run) {
      for (int i = 0; i < frame_count; ++i) {
        impl->PlayFullFrame(Impl::RunKind::kHeadline);
      }
    }
    impl->status_ = "Timing passes";
    impl->Publish();
    for (size_t run = 0; run < kBreakdownRuns && !impl->Quitting(); ++run) {
      for (int i = 0; i < frame_count; ++i) {
        impl->PlayFullFrame(Impl::RunKind::kBreakdown);
      }
    }
  }
  impl->status_.clear();
  impl->Show();

  auto last_step = std::chrono::steady_clock::now();
  while (true) {
    std::function<void()> request;
    {
      std::unique_lock<std::mutex> lock(impl->mutex_);
      if (impl->quit_) {
        break;
      }
      if (impl->requests_.empty() && impl->seek_) {
        request = std::move(impl->seek_);
        impl->seek_ = nullptr;
      } else if (impl->requests_.empty()) {
        if (!impl->playing_) {
          impl->wake_.wait(lock, [&]() {
            return impl->quit_ || !impl->requests_.empty() || impl->seek_;
          });
          continue;
        }
        if (impl->mode_ == Mode::kStep) {
          auto due =
              last_step + std::chrono::duration<double>(1.0 / impl->step_rate_);
          if (impl->wake_.wait_until(lock, due, [&]() {
                return impl->quit_ || !impl->requests_.empty() || impl->seek_;
              })) {
            continue;
          }
        }
      } else {
        request = std::move(impl->requests_.front());
        impl->requests_.pop_front();
      }
    }
    if (request) {
      request();
      continue;
    }
    if (impl->mode_ == Mode::kFullSpeed) {
      impl->PlayFullFrame(impl->gpu_lab_ ? Impl::RunKind::kView
                                         : Impl::RunKind::kLegacy);
      impl->Show();
    } else {
      last_step = std::chrono::steady_clock::now();
      impl->StepCommand();
      impl->Settle();
      impl->Show();
    }
  }
  impl->OnGpuThread([&]() {
    command_processor->AwaitAllQueueOperationsCompletion();
    command_processor->SetPassObserver(nullptr);
  });
  return 0;
}

}  // namespace metal
}  // namespace gpu
}  // namespace xe
