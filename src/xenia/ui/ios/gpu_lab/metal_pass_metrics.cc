/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/ui/ios/gpu_lab/metal_pass_metrics.h"

#include <sys/sysctl.h>
#include <time.h>
#include <algorithm>
#include <cstdio>

#include "third_party/fmt/include/fmt/format.h"
#include "third_party/metal-cpp/Metal/Metal.hpp"
#include "xenia/base/cvar.h"
#include "xenia/base/filesystem.h"
#include "xenia/base/logging.h"
#include "xenia/emulator.h"
#include "xenia/gpu/gpu_flags.h"
#include "xenia/gpu/graphics_system.h"
#include "xenia/gpu/metal/metal_command_processor.h"
#include "xenia/kernel/kernel_state.h"
#include "xenia/patcher/patcher.h"
#include "xenia/ui/ios/gpu_lab/metal_pass_formats.h"
#include "xenia/ui/ios/shared/ios_session_cpu.h"
#include "xenia/ui/metal/metal_presenter.h"

// Transient: the app that offers them sets them per launch, and a config file
// never keeps them on.
DEFINE_CVar(metal_pass_metrics_interval, 0,
            "Seconds between frames whose draw passes are timed and written to "
            "metal_pass_metrics_file: render target shapes, load and store "
            "actions, draw counts and GPU time, never frame content. 0 times "
            "none.",
            "GPU", true, int32_t);
DEFINE_transient_path(
    metal_pass_metrics_file, "",
    "Where metal_pass_metrics_interval appends its frames, as JSON Lines. "
    "GPU Lab sets it to its folder.",
    "GPU");

namespace xe {
namespace gpu {
namespace metal {

namespace {

// Counter samples a pass takes: start and end of its vertex and fragment work.
constexpr uint32_t kSamplesPerPass = 4;
// Metal caps a counter sample buffer at 4096 timestamps. The encoders of work
// between the passes take 2, or 4 a render encoder.
constexpr uint32_t kSampleCapacity = 4096;
static_assert(std::size(kMetalWorkNames) == size_t(MetalWork::kCount));
// Consecutive frames timed for a sample.
constexpr uint32_t kFramesPerSample = 3;
// The most passes of a frame the diagnostics worker takes.
constexpr size_t kMaxPasses = 256;
// Swaps before the timestamps are read (completion lands a frame or two
// behind), and before a sample whose GPU work hasn't finished is dropped.
constexpr uint32_t kFramesToWait = 8;
constexpr uint32_t kFramesToGiveUp = 120;
// A frame this many times, and kHitchMinMs more than, a usual one on the CPU
// hitched (a shader compiling, a load); a first frame is retried that often.
constexpr double kHitchFactor = 3.0;
constexpr double kHitchMinMs = 20.0;
constexpr uint32_t kHitchRetries = 3;

// Length of the parts of [begin, end) inside the sorted, disjoint spans.
uint64_t Overlap(const std::vector<std::pair<uint64_t, uint64_t>>& spans,
                 uint64_t begin, uint64_t end) {
  uint64_t length = 0;
  for (const auto& span : spans) {
    uint64_t from = std::max(begin, span.first),
             to = std::min(end, span.second);
    if (to > from) {
      length += to - from;
    }
  }
  return length;
}

// Host uptime nanoseconds at the same moment as a GPU timestamp.
uint64_t SampleTimestamps(MTL::Device* device, uint64_t& gpu) {
  uint64_t cpu = 0, before = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
  device->sampleTimestamps(&cpu, &gpu);
  return before + (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - before) / 2;
}

// Short keys for PassStats counters, in CountEvents order.
constexpr const char* kEventKeys[] = {
    "tileResolves",          "tileResolvesKeptPass",  "directResolves",
    "edramResolves",         "depthResolvesDeferred", "transfersElided",
    "stencilKeptDepth",      "inPassTransfers",       "standaloneTransfers",
    "deferredResolveClears", "bandConstantClears",    "areaDrawsOnly",
    "areaVertexRows"};

uint8_t LoadCode(MTL::LoadAction action) {
  switch (action) {
    case MTL::LoadActionLoad:
      return 'L';
    case MTL::LoadActionClear:
      return 'C';
    default:
      return 'D';
  }
}

uint8_t StoreCode(MTL::StoreAction action) {
  switch (action) {
    case MTL::StoreActionStore:
      return 'S';
    case MTL::StoreActionMultisampleResolve:
    case MTL::StoreActionStoreAndMultisampleResolve:
      return 'R';
    default:
      return 'D';
  }
}

}  // namespace

static_assert(std::size(kEventKeys) == 13);

MetalPassMetrics::Events MetalPassMetrics::CountEvents(const PassStats& s) {
  return {s.tile_resolves,
          s.tile_resolves_kept_pass,
          s.direct_resolves,
          s.edram_resolves,
          s.depth_resolves_deferred,
          s.transfers_elided,
          s.stencil_round_trips_kept_depth,
          s.in_pass_transfer_flushes,
          s.standalone_transfer_flushes,
          s.deferred_resolve_clears,
          s.strip_merge_constant_band_clears,
          s.render_area_draws_only,
          s.render_area_vertex_rows};
}

std::unique_ptr<MetalSwapObserver> MetalPassMetrics::Make(
    MetalCommandProcessor& command_processor, uint32_t title_id) {
  if (cvars::metal_pass_metrics_interval <= 0 ||
      cvars::metal_pass_metrics_file.empty()) {
    return nullptr;
  }
  return std::make_unique<MetalPassMetrics>(
      command_processor, command_processor.GetMetalDevice(), title_id,
      cvars::metal_pass_metrics_file,
      std::chrono::seconds(cvars::metal_pass_metrics_interval));
}

MetalPassMetrics::MetalPassMetrics(MetalCommandProcessor& command_processor,
                                   MTL::Device* device, uint32_t title_id,
                                   std::filesystem::path file,
                                   std::chrono::seconds interval)
    : command_processor_(command_processor),
      device_(device),
      title_id_(title_id),
      cpu_backend_(xe::ui::CurrentSessionCPUName()),
      file_(std::move(file)),
      interval_(interval) {
  // The first frame is timed after one interval, past loading.
  next_ = std::chrono::steady_clock::now() + interval_;
  char model[64] = {};
  size_t size = sizeof(model) - 1;
  if (!sysctlbyname("hw.machine", model, &size, nullptr, 0)) {
    device_model_ = model;
  }
  if (!device_->supportsCounterSampling(
          MTL::CounterSamplingPointAtStageBoundary)) {
    return;
  }
  NS::AutoreleasePool* pool = NS::AutoreleasePool::alloc()->init();
  NS::Array* sets = device_->counterSets();
  for (NS::UInteger i = 0; sets && i < sets->count(); ++i) {
    auto* set = sets->object<MTL::CounterSet>(i);
    if (!set->name()->isEqualToString(MTL::CommonCounterSetTimestamp)) {
      continue;
    }
    auto* desc = MTL::CounterSampleBufferDescriptor::alloc()->init();
    desc->setCounterSet(set);
    desc->setSampleCount(kSampleCapacity);
    desc->setStorageMode(MTL::StorageModeShared);
    NS::Error* error = nullptr;
    samples_ = device_->newCounterSampleBuffer(desc, &error);
    desc->release();
    break;
  }
  pool->release();
}

MetalPassMetrics::~MetalPassMetrics() {
  if (phase_ == Phase::kTiming) {
    command_processor_.SetPassObserver(nullptr);
  }
  if (samples_) {
    samples_->release();
  }
}

void MetalPassMetrics::OnSwap() {
  auto now = std::chrono::steady_clock::now();
  switch (phase_) {
    case Phase::kIdle: {
      // The usual frame, averaged over about 16 frames.
      double frame_ms =
          std::chrono::duration<double, std::milli>(now - last_swap_).count();
      last_swap_ = now;
      if (frame_ms > 0.0 && frame_ms < 1000.0) {
        typical_frame_ms_ =
            typical_frame_ms_ > 0.0
                ? typical_frame_ms_ + (frame_ms - typical_frame_ms_) / 16.0
                : frame_ms;
      }
      if (now >= next_) {
        Start();
      }
      break;
    }
    case Phase::kTiming:
      // The next frame too while this one was clean and the next likely fits.
      if (EndFrame() && samples_ && frames_.size() < kFramesPerSample &&
          samples_used_ + samples_used_ / frames_.size() <= kSampleCapacity) {
        frames_.emplace_back().first_pass = passes_.size();
      } else {
        Finish();
      }
      break;
    case Phase::kWaiting: {
      if (++frames_waited_ < kFramesToWait) {
        break;
      }
      bool pending = false;
      for (const Frame& frame : frames_) {
        std::lock_guard<std::mutex> lock(frame.command_buffers->mutex);
        pending |= frame.command_buffers->pending != 0;
      }
      if (pending && frames_waited_ < kFramesToGiveUp) {
        break;
      }
      // Dropped while GPU work may still write the sample buffer.
      uint32_t written = 0;
      if (!pending && !frames_[0].hitch) {
        NS::AutoreleasePool* pool = NS::AutoreleasePool::alloc()->init();
        written = Write();
        pool->release();
      }
      phase_ = Phase::kIdle;
      last_swap_ = now;
      // A first frame that hitched is timed again on the next.
      if (written || pending || !frames_[0].hitch ||
          ++retries_ > kHitchRetries) {
        retries_ = 0;
        next_ = now + interval_;
      } else {
        next_ = now;
      }
      break;
    }
  }
}

void MetalPassMetrics::Start() {
  // Another observer (a replay viewer) has the passes.
  if (!command_processor_.SetPassObserverIfNone(this)) {
    next_ = std::chrono::steady_clock::now() + interval_;
    return;
  }
  frames_.clear();
  passes_.clear();
  works_.clear();
  samples_used_ = 0;
  MetalRenderTargetCache* cache = command_processor_.render_target_cache();
  events_at_start_ = cache ? CountEvents(cache->pass_stats()) : Events{};
  wall0_ = SampleTimestamps(device_, gpu0_);
  frames_.emplace_back();
  phase_ = Phase::kTiming;
}

bool MetalPassMetrics::EndFrame() {
  Frame& frame = frames_.back();
  frame.wall_ms = std::chrono::duration<double, std::milli>(
                      std::chrono::steady_clock::now() - frame.start)
                      .count();
  frame.hitch = typical_frame_ms_ > 0.0 &&
                frame.wall_ms > typical_frame_ms_ * kHitchFactor &&
                frame.wall_ms > typical_frame_ms_ + kHitchMinMs;
  // The events after the frame's last pass's start belong to it.
  AddEvents();
  return !frame.hitch;
}

void MetalPassMetrics::Finish() {
  command_processor_.SetPassObserver(nullptr);
  settings_ = Settings();
  frames_waited_ = 0;
  phase_ = Phase::kWaiting;
}

void MetalPassMetrics::AddEvents() {
  MetalRenderTargetCache* cache = command_processor_.render_target_cache();
  if (!cache) {
    return;
  }
  Events now = CountEvents(cache->pass_stats());
  Events& into = FrameHasPass() ? passes_.back().events
                                : frames_.back().events_before_first_pass;
  for (size_t i = 0; i < kEventCount; ++i) {
    // The counts start over when the render target cache is made again.
    into[i] +=
        now[i] >= events_at_start_[i] ? now[i] - events_at_start_[i] : now[i];
  }
  events_at_start_ = now;
}

std::string MetalPassMetrics::Settings() {
  fmt::memory_buffer out;
  auto it = std::back_inserter(out);
  GraphicsSystem* graphics_system = command_processor_.graphics_system();
  // The guest's frame buffer: the console's size, or larger with a patch.
  fmt::format_to(it, "{{\"guest\":[{},{}]",
                 command_processor_.last_swap_width(),
                 command_processor_.last_swap_height());
  kernel::KernelState* kernel_state =
      graphics_system ? graphics_system->kernel_state() : nullptr;
  patcher::Patcher* patcher = kernel_state && kernel_state->emulator()
                                  ? kernel_state->emulator()->patcher()
                                  : nullptr;
  if (patcher) {
    // Fill Screen: the shape the game draws at, and the picture size.
    if (patcher->HasFillPatches() && graphics_system) {
      auto [x, y] = graphics_system->GetScaledAspectRatio();
      static constexpr const char* kSizes[] = {"high", "medium", "original"};
      fmt::format_to(it, ",\"fill\":{:.2f},\"size\":\"{}\"",
                     y ? double(x) / y : 0.0,
                     kSizes[size_t(patcher->PictureSize())]);
    }
    fmt::format_to(it, ",\"xedram\":{},\"patches\":[",
                   patcher->UsesExtendedEdram() ? 1 : 0);
    // Applied patches from the app's own files by name; users' own aren't sent.
    std::vector<std::string> names;
    auto plain = [](char c) {
      return uint8_t(c) >= 0x20 && c != '"' && c != '\\';
    };
    for (const patcher::PatchApplyState& state : patcher->PatchStates()) {
      const std::string& name = state.patch_name;
      if (state.status == patcher::PatchStatus::kApplied && state.bundled &&
          names.size() < 8 && !name.empty() &&
          std::ranges::all_of(name, plain) &&
          std::ranges::find(names, name) == names.end()) {
        fmt::format_to(it, "{}\"{}\"", names.empty() ? "" : ",", name);
        names.push_back(name);
      }
    }
    fmt::format_to(it, "]");
  }
  // How the picture is shown: MetalFX, its size on the screen, HDR.
  if (auto* presenter = graphics_system
                            ? static_cast<ui::metal::MetalPresenter*>(
                                  graphics_system->presenter())
                            : nullptr) {
    uint32_t width = 0, height = 0;
    presenter->GetDrawnSize(width, height);
    fmt::format_to(it, ",\"mfx\":{},\"out\":[{},{}],\"hdr\":{}",
                   ui::metal::MetalPresenter::IsMetalFXOn() ? 1 : 0, width,
                   height, presenter->IsHdrOn() ? 1 : 0);
  }
  // The frame rate limit (0 none); whether guest vblanks keep the console's.
  fmt::format_to(it, ",\"fpsLimit\":{},\"vblank\":{}}}", cvars::framerate_limit,
                 IsGuestDisplayRefreshCapped() ? 1 : 0);
  return fmt::to_string(out);
}

void MetalPassMetrics::BeginPass(MTL::RenderPassDescriptor* descriptor) {
  // What happened since the previous pass began is that pass's.
  AddEvents();
  Pass pass;
  pass.frame = uint32_t(frames_.size() - 1);
  pass.area_width = uint32_t(descriptor->renderTargetWidth());
  pass.area_height = uint32_t(descriptor->renderTargetHeight());
  MTL::Texture* first = nullptr;
  for (uint32_t i = 0; i < 4; ++i) {
    auto* color = descriptor->colorAttachments()->object(i);
    if (MTL::Texture* texture = color->texture()) {
      pass.attachments.push_back(
          {texture->pixelFormat(), LoadCode(color->loadAction()), 'D'});
      if (!first) {
        first = texture;
      }
    }
  }
  if (MTL::Texture* depth = descriptor->depthAttachment()->texture()) {
    pass.attachments.push_back(
        {depth->pixelFormat(),
         LoadCode(descriptor->depthAttachment()->loadAction()), 'D'});
    if (!first) {
      first = depth;
    }
  }
  if (first) {
    pass.width = uint32_t(first->width());
    pass.height = uint32_t(first->height());
    pass.samples = uint32_t(first->sampleCount());
  }
  if (passes_.size() - frames_.back().first_pass >= kMaxPasses) {
    frames_.back().full = true;
  }
  uint32_t first_sample;
  if (TakeSamples(kSamplesPerPass, first_sample)) {
    auto* attachment = descriptor->sampleBufferAttachments()->object(0);
    attachment->setSampleBuffer(samples_);
    attachment->setStartOfVertexSampleIndex(first_sample);
    attachment->setEndOfVertexSampleIndex(first_sample + 1);
    attachment->setStartOfFragmentSampleIndex(first_sample + 2);
    attachment->setEndOfFragmentSampleIndex(first_sample + 3);
    pass.first_sample = int(first_sample);
  }
  passes_.push_back(std::move(pass));
}

void MetalPassMetrics::Draw(uint32_t host_vertices) {
  if (FrameHasPass()) {
    ++passes_.back().draws;
    passes_.back().vertices += host_vertices;
  }
}

void MetalPassMetrics::EndPass(MTL::RenderPassDescriptor* descriptor) {
  // The descriptor is reused for passes that aren't timed.
  descriptor->sampleBufferAttachments()->object(0)->setSampleBuffer(nullptr);
  if (!FrameHasPass()) {
    return;
  }
  Pass& pass = passes_.back();
  MetalRenderTargetCache* cache = command_processor_.render_target_cache();
  // What the render target cache will decide for the undecided ones.
  auto store = [&](MTL::RenderPassAttachmentDescriptor* attachment) {
    MTL::StoreAction action = attachment->storeAction();
    if (action == MTL::StoreActionUnknown) {
      action = cache && cache->IsStoreDead(attachment->texture())
                   ? MTL::StoreActionDontCare
                   : MTL::StoreActionStore;
    }
    return StoreCode(action);
  };
  size_t a = 0;
  for (uint32_t i = 0; i < 4 && a < pass.attachments.size(); ++i) {
    auto* color = descriptor->colorAttachments()->object(i);
    if (color->texture()) {
      pass.attachments[a++].store = store(color);
    }
  }
  if (descriptor->depthAttachment()->texture() && a < pass.attachments.size()) {
    pass.attachments[a].store = store(descriptor->depthAttachment());
  }
}

void MetalPassMetrics::AddCommandBuffer(MTL::CommandBuffer* command_buffer) {
  const std::shared_ptr<CommandBufferTimes>& times =
      frames_.back().command_buffers;
  {
    std::lock_guard<std::mutex> lock(times->mutex);
    ++times->pending;
  }
  command_buffer->addCompletedHandler([times](MTL::CommandBuffer* completed) {
    std::lock_guard<std::mutex> lock(times->mutex);
    --times->pending;
    double start = completed->GPUStartTime(), end = completed->GPUEndTime();
    if (completed->status() != MTL::CommandBufferStatusCompleted) {
      times->failed = true;
    } else if (end > start) {
      // CFTimeInterval of the host's uptime clock.
      times->spans.emplace_back(uint64_t(start * 1e9), uint64_t(end * 1e9));
    }
  });
}

void MetalPassMetrics::DiscardCommandBuffer(MTL::CommandBuffer*) {
  // Made and discarded within the frame: its handler will never run.
  const std::shared_ptr<CommandBufferTimes>& times =
      frames_.back().command_buffers;
  std::lock_guard<std::mutex> lock(times->mutex);
  --times->pending;
}

bool MetalPassMetrics::TakeSamples(uint32_t count, uint32_t& first) {
  if (!samples_) {
    return false;
  }
  if (samples_used_ + count > kSampleCapacity) {
    frames_.back().full = true;
    return false;
  }
  first = samples_used_;
  samples_used_ += count;
  return true;
}

MTL::CounterSampleBuffer* MetalPassMetrics::SampleWork(MetalWork work,
                                                       uint32_t count,
                                                       uint32_t* first) {
  if (!TakeSamples(count, *first)) {
    return nullptr;
  }
  works_.push_back({uint32_t(frames_.size() - 1), *first, count, work});
  return samples_;
}

uint32_t MetalPassMetrics::Write() {
  // GPU ticks to host uptime nanoseconds, from timestamp pairs then and now.
  uint64_t gpu1 = 0;
  uint64_t wall1 = SampleTimestamps(device_, gpu1);
  double tick_ns = gpu1 > gpu0_ && wall1 > wall0_
                       ? double(wall1 - wall0_) / double(gpu1 - gpu0_)
                       : 1.0;
  NS::Data* data =
      samples_used_ ? samples_->resolveCounterRange(NS::Range(0, samples_used_))
                    : nullptr;
  auto* t = data ? static_cast<const MTL::CounterResultTimestamp*>(
                       data->mutableBytes())
                 : nullptr;
  auto valid = [&](uint64_t x) {
    return x && x != MTL::CounterErrorValue && x >= gpu0_ && x <= gpu1;
  };
  // A pass's or other encoder's first to last timestamp, in host nanoseconds.
  struct Span {
    uint64_t begin = UINT64_MAX, end = 0;
    size_t item;
  };
  auto span = [&](uint32_t first, uint32_t count, size_t item) {
    Span span{.item = item};
    for (uint32_t i = first; i < first + count; ++i) {
      if (valid(t[i].timestamp)) {
        span.begin = std::min(span.begin, t[i].timestamp);
        span.end = std::max(span.end, t[i].timestamp);
      }
    }
    if (span.end) {
      span.begin = wall0_ + uint64_t(double(span.begin - gpu0_) * tick_ns);
      span.end = wall0_ + uint64_t(double(span.end - gpu0_) * tick_ns);
    }
    return span;
  };
  auto frame_passes = [&](size_t f) {
    return std::pair<size_t, size_t>(
        frames_[f].first_pass,
        f + 1 < frames_.size() ? frames_[f + 1].first_pass : passes_.size());
  };

  // Each frame on the GPU while its command buffers ran. Each span gets the
  // busy time from its start, or the end of the spans that finished before it
  // (tile GPUs overlap passes), so passes, other work and the gap add up to it.
  struct FrameTimes {
    double gpu_ms = -1.0, gap_ms = 0.0;
    // GPU time and encoders of the work between the passes, by kind.
    std::array<std::pair<double, uint32_t>, size_t(MetalWork::kCount)> work{};
  };
  std::vector<FrameTimes> frame_times;
  for (size_t f = 0; f < frames_.size(); ++f) {
    const Frame& frame = frames_[f];
    std::vector<std::pair<uint64_t, uint64_t>> busy;
    {
      std::lock_guard<std::mutex> lock(frame.command_buffers->mutex);
      if (!frame.command_buffers->failed) {
        busy = frame.command_buffers->spans;
      }
    }
    if (busy.empty() || frame.hitch || frame.full) {
      XELOGI("Pass metrics: frame {} of a sample {}", f + 1,
             frame.hitch  ? "hitched"
             : frame.full ? "had too much work to time"
                          : "failed on the GPU");
      break;
    }
    FrameTimes& out = frame_times.emplace_back();
    // GPUs without counter samples send the first frame's passes, untimed.
    if (!t) {
      break;
    }
    // The command buffers' spans, disjoint and in order.
    std::sort(busy.begin(), busy.end());
    size_t merged = 0;
    for (const auto& b : busy) {
      if (merged && b.first <= busy[merged - 1].second) {
        busy[merged - 1].second = std::max(busy[merged - 1].second, b.second);
      } else {
        busy[merged++] = b;
      }
    }
    busy.resize(merged);
    std::vector<Span> spans;
    auto [first_pass, end_pass] = frame_passes(f);
    for (size_t p = first_pass; p < end_pass; ++p) {
      int first = passes_[p].first_sample;
      if (first < 0) {
        continue;
      }
      spans.push_back(span(first, kSamplesPerPass, p));
      for (uint32_t stage = 0; stage < 2; ++stage) {
        uint64_t from = t[first + stage * 2].timestamp,
                 to = t[first + stage * 2 + 1].timestamp;
        if (valid(from) && valid(to) && to >= from) {
          (stage ? passes_[p].fs_ms : passes_[p].vs_ms) =
              double(to - from) * tick_ns * 1e-6;
        }
      }
    }
    for (size_t w = 0; w < works_.size(); ++w) {
      if (works_[w].frame == f) {
        spans.push_back(
            span(works_[w].first, works_[w].count, passes_.size() + w));
      }
    }
    std::erase_if(spans, [](const Span& s) { return s.end < s.begin; });
    if (spans.empty()) {
      XELOGI("Pass metrics: frame {} of a sample has no GPU timestamps", f + 1);
      frame_times.pop_back();
      break;
    }
    uint64_t frame_begin = UINT64_MAX, frame_end = 0;
    for (const Span& s : spans) {
      frame_begin = std::min(frame_begin, s.begin);
      frame_end = std::max(frame_end, s.end);
    }
    // Unsampled work at the end of its command buffer (MetalFX) is the frame's.
    for (const auto& b : busy) {
      if (b.first <= frame_end && frame_end < b.second) {
        frame_end = b.second;
      }
    }
    out.gpu_ms = out.gap_ms = Overlap(busy, frame_begin, frame_end) * 1e-6;
    std::sort(spans.begin(), spans.end(),
              [](const Span& a, const Span& b) { return a.end < b.end; });
    uint64_t covered = 0;
    for (const Span& s : spans) {
      uint64_t from = std::max(s.begin, covered);
      double ms = s.end > from ? Overlap(busy, from, s.end) * 1e-6 : 0.0;
      covered = std::max(covered, s.end);
      out.gap_ms -= ms;
      if (s.item < passes_.size()) {
        passes_[s.item].ms = ms;
      } else {
        auto& work = out.work[size_t(works_[s.item - passes_.size()].kind)];
        work.first += ms;
        ++work.second;
      }
    }
    out.gap_ms = std::max(0.0, out.gap_ms);
  }
  size_t frame_count = frame_times.size();
  if (!frame_count) {
    return 0;
  }
  MetalRenderTargetCache* cache = command_processor_.render_target_cache();
  fmt::memory_buffer out;
  auto it = std::back_inserter(out);
  // A frame's totals; the gap is GPU time in neither passes nor sampled work.
  auto write_frame = [&](size_t f) {
    fmt::format_to(it, "\"frameWallMs\":{:.3f},\"frameGpuMs\":{:.3f}",
                   frames_[f].wall_ms, frame_times[f].gpu_ms);
    if (frame_times[f].gpu_ms < 0.0) {
      return;
    }
    fmt::format_to(it, ",\"other\":[");
    bool first = true;
    for (size_t k = 0; k < frame_times[f].work.size(); ++k) {
      const auto& [ms, n] = frame_times[f].work[k];
      if (n) {
        fmt::format_to(it, "{}{{\"kind\":\"{}\",\"ms\":{:.4f},\"n\":{}}}",
                       first ? "" : ",", kMetalWorkNames[k], ms, n);
        first = false;
      }
    }
    fmt::format_to(it, "],\"gapMs\":{:.4f}", frame_times[f].gap_ms);
  };
  fmt::format_to(it,
                 "{{\"schema\":2,\"kind\":\"passes\",\"titleId\":\"{:08X}\","
                 "\"cpuBackend\":\"{}\","
                 "\"time\":{},\"device\":\"{}\",\"scale\":[{},{}],"
                 "\"timing\":{},",
                 title_id_, cpu_backend_, int64_t(::time(nullptr)),
                 device_model_, cache ? cache->draw_resolution_scale_x() : 1,
                 cache ? cache->draw_resolution_scale_y() : 1,
                 samples_ ? "true" : "false");
  write_frame(0);
  fmt::format_to(it, ",\"cfg\":{},\"before\":{{", settings_);
  auto write_events = [&](const Events& events) {
    bool first = true;
    for (size_t i = 0; i < kEventCount; ++i) {
      if (!events[i]) {
        continue;
      }
      fmt::format_to(it, "{}\"{}\":{}", first ? "" : ",", kEventKeys[i],
                     events[i]);
      first = false;
    }
  };
  write_events(frames_[0].events_before_first_pass);
  fmt::format_to(it, "}},\"passes\":[");
  auto [first_pass, end_pass] = frame_passes(0);
  for (size_t p = first_pass; p < end_pass; ++p) {
    const Pass& pass = passes_[p];
    // Bytes the pass moves between tile memory and memory: loads and stores
    // of every sample of its render area (the whole attachment when it has
    // none); a resolve writes one sample.
    uint64_t pixels = uint64_t(pass.area_width ? pass.area_width : pass.width) *
                      (pass.area_height ? pass.area_height : pass.height);
    uint64_t load_bytes = 0, store_bytes = 0;
    fmt::format_to(it,
                   "{}{{\"w\":{},\"h\":{},\"areaH\":{},\"samples\":{},"
                   "\"draws\":{},\"vertices\":{},\"ms\":{:.4f},\"vsMs\":{:.4f},"
                   "\"fsMs\":{:.4f},\"att\":[",
                   p ? "," : "", pass.width, pass.height, pass.area_height,
                   pass.samples, pass.draws, pass.vertices, pass.ms, pass.vs_ms,
                   pass.fs_ms);
    for (size_t a = 0; a < pass.attachments.size(); ++a) {
      const Attachment& att = pass.attachments[a];
      uint64_t bytes = pixels * PassFormatBytes(att.format);
      if (att.load == 'L') {
        load_bytes += bytes * pass.samples;
      }
      if (att.store == 'S') {
        store_bytes += bytes * pass.samples;
      }
      if (att.store == 'R') {
        store_bytes += bytes;
      }
      fmt::format_to(it, "{}\"{}:{}{}\"", a ? "," : "",
                     PassFormatName(att.format), char(att.load),
                     char(att.store));
    }
    fmt::format_to(it, "],\"loadKB\":{},\"storeKB\":{},\"ev\":{{",
                   load_bytes >> 10, store_bytes >> 10);
    write_events(pass.events);
    fmt::format_to(it, "}}}}");
  }
  fmt::format_to(it, "]");
  // The frames after it: their totals.
  if (frame_count > 1) {
    fmt::format_to(it, ",\"more\":[");
    for (size_t f = 1; f < frame_count; ++f) {
      fmt::format_to(it, "{}{{", f > 1 ? "," : "");
      write_frame(f);
      fmt::format_to(it, "}}");
    }
    fmt::format_to(it, "]");
  }
  fmt::format_to(it, "}}\n");

  std::error_code error;
  std::filesystem::create_directories(file_.parent_path(), error);
  FILE* f = filesystem::OpenFile(file_, "ab");
  if (!f) {
    XELOGW("Pass metrics: can't write {}",
           xe::strip_pii(xe::path_to_utf8(file_)));
    return 0;
  }
  fwrite(out.data(), 1, out.size(), f);
  fclose(f);
  XELOGI(
      "Pass metrics: timed {} frames, the first {} passes, {:.2f} ms GPU, "
      "{:.2f} ms CPU against a usual {:.2f} ms",
      frame_count, end_pass - first_pass, frame_times[0].gpu_ms,
      frames_[0].wall_ms, typical_frame_ms_);
  return uint32_t(frame_count);
}

}  // namespace metal
}  // namespace gpu
}  // namespace xe
