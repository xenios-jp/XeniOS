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
#include "xenia/gpu/metal/metal_command_processor.h"
#include "xenia/ui/ios/gpu_lab/metal_pass_formats.h"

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
// Metal caps a counter sample buffer at 4096 timestamps.
constexpr uint32_t kTimedPassCapacity = 1024;
// Swaps after the timed frame before its timestamps are read: completion lands
// a frame or two behind.
constexpr uint32_t kFramesToWait = 8;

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
  NS::Array* sets = device_->counterSets();
  for (NS::UInteger i = 0; sets && i < sets->count(); ++i) {
    auto* set = sets->object<MTL::CounterSet>(i);
    if (!set->name()->isEqualToString(MTL::CommonCounterSetTimestamp)) {
      continue;
    }
    auto* desc = MTL::CounterSampleBufferDescriptor::alloc()->init();
    desc->setCounterSet(set);
    desc->setSampleCount(kTimedPassCapacity * kSamplesPerPass);
    desc->setStorageMode(MTL::StorageModeShared);
    NS::Error* error = nullptr;
    samples_ = device_->newCounterSampleBuffer(desc, &error);
    desc->release();
    break;
  }
}

MetalPassMetrics::~MetalPassMetrics() {
  if (phase_ == Phase::kTiming) {
    Finish();
  }
  if (samples_) {
    samples_->release();
  }
}

void MetalPassMetrics::OnSwap(double frame_gpu_ms) {
  switch (phase_) {
    case Phase::kIdle:
      if (std::chrono::steady_clock::now() >= next_) {
        Start();
      }
      break;
    case Phase::kTiming:
      frame_gpu_ms_ = frame_gpu_ms;
      Finish();
      break;
    case Phase::kWaiting:
      if (++frames_waited_ >= kFramesToWait) {
        Write();
        phase_ = Phase::kIdle;
        next_ = std::chrono::steady_clock::now() + interval_;
      }
      break;
  }
}

void MetalPassMetrics::Start() {
  // Another observer (a replay viewer) has the passes.
  if (!command_processor_.SetPassObserverIfNone(this)) {
    next_ = std::chrono::steady_clock::now() + interval_;
    return;
  }
  passes_.clear();
  MetalRenderTargetCache* cache = command_processor_.render_target_cache();
  events_at_start_ = cache ? CountEvents(cache->pass_stats()) : Events{};
  events_before_first_pass_ = {};
  device_->sampleTimestamps(&cpu0_, &gpu0_);
  wall0_ = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
  frame_start_ = std::chrono::steady_clock::now();
  phase_ = Phase::kTiming;
}

void MetalPassMetrics::Finish() {
  command_processor_.SetPassObserver(nullptr);
  frame_wall_ms_ = std::chrono::duration<double, std::milli>(
                       std::chrono::steady_clock::now() - frame_start_)
                       .count();
  // The events after the last pass's start belong to it.
  MetalRenderTargetCache* cache = command_processor_.render_target_cache();
  if (cache) {
    Events now = CountEvents(cache->pass_stats());
    Events& into =
        passes_.empty() ? events_before_first_pass_ : passes_.back().events;
    for (size_t i = 0; i < kEventCount; ++i) {
      into[i] += now[i] - events_at_start_[i];
    }
  }
  for (MTL::RenderPassDescriptor* descriptor : sampled_descriptors_) {
    descriptor->sampleBufferAttachments()->object(0)->setSampleBuffer(nullptr);
    descriptor->release();
  }
  sampled_descriptors_.clear();
  frames_waited_ = 0;
  phase_ = Phase::kWaiting;
}

void MetalPassMetrics::BeginPass(MTL::RenderPassDescriptor* descriptor) {
  // What happened since the previous pass began is that pass's.
  MetalRenderTargetCache* cache = command_processor_.render_target_cache();
  if (cache) {
    Events now = CountEvents(cache->pass_stats());
    Events& into =
        passes_.empty() ? events_before_first_pass_ : passes_.back().events;
    for (size_t i = 0; i < kEventCount; ++i) {
      into[i] += now[i] - events_at_start_[i];
    }
    events_at_start_ = now;
  }
  Pass pass;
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
  auto* attachment = descriptor->sampleBufferAttachments()->object(0);
  if (samples_ && passes_.size() < kTimedPassCapacity) {
    NS::UInteger base = NS::UInteger(passes_.size()) * kSamplesPerPass;
    attachment->setSampleBuffer(samples_);
    attachment->setStartOfVertexSampleIndex(base);
    attachment->setEndOfVertexSampleIndex(base + 1);
    attachment->setStartOfFragmentSampleIndex(base + 2);
    attachment->setEndOfFragmentSampleIndex(base + 3);
    pass.slot = int(passes_.size());
    if (std::find(sampled_descriptors_.begin(), sampled_descriptors_.end(),
                  descriptor) == sampled_descriptors_.end()) {
      descriptor->retain();
      sampled_descriptors_.push_back(descriptor);
    }
  } else {
    attachment->setSampleBuffer(nullptr);
  }
  passes_.push_back(std::move(pass));
}

void MetalPassMetrics::Draw(uint32_t host_vertices) {
  if (!passes_.empty()) {
    ++passes_.back().draws;
    passes_.back().vertices += host_vertices;
  }
}

void MetalPassMetrics::EndPass(MTL::RenderPassDescriptor* descriptor) {
  if (passes_.empty()) {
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

void MetalPassMetrics::Write() {
  // GPU ticks against a clock known to count nanoseconds.
  uint64_t cpu1 = 0, gpu1 = 0;
  device_->sampleTimestamps(&cpu1, &gpu1);
  uint64_t wall1 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
  double tick_ns = gpu1 > gpu0_ && wall1 > wall0_
                       ? double(wall1 - wall0_) / double(gpu1 - gpu0_)
                       : 1.0;
  // Per pass: busy time, vertex stage, fragment stage.
  std::vector<double> times(passes_.size() * 3, -1.0);
  uint32_t timed = 0;
  for (const Pass& pass : passes_) {
    timed += pass.slot >= 0;
  }
  if (samples_ && timed) {
    NS::Data* data =
        samples_->resolveCounterRange(NS::Range(0, timed * kSamplesPerPass));
    if (data) {
      auto* t =
          static_cast<const MTL::CounterResultTimestamp*>(data->mutableBytes());
      auto valid = [&](uint64_t x) {
        return x && x != MTL::CounterErrorValue && x >= gpu0_ && x <= gpu1;
      };
      // Passes overlap on a tile GPU; each gets the busy time from its start,
      // or the end of the passes that finished before it, to its end.
      struct Span {
        uint64_t begin, end;
        size_t pass;
      };
      std::vector<Span> spans;
      for (size_t p = 0; p < passes_.size(); ++p) {
        int slot = passes_[p].slot;
        if (slot < 0) {
          continue;
        }
        const MTL::CounterResultTimestamp* s = t + slot * kSamplesPerPass;
        uint64_t begin = 0, end = 0;
        for (uint32_t i : {0u, 2u}) {
          if (valid(s[i].timestamp) && (!begin || s[i].timestamp < begin)) {
            begin = s[i].timestamp;
          }
        }
        for (uint32_t i : {1u, 3u}) {
          if (valid(s[i].timestamp) && s[i].timestamp > end) {
            end = s[i].timestamp;
          }
        }
        if (begin && end >= begin) {
          spans.push_back({begin, end, p});
        }
        for (uint32_t stage = 0; stage < 2; ++stage) {
          uint64_t from = s[stage * 2].timestamp,
                   to = s[stage * 2 + 1].timestamp;
          if (valid(from) && valid(to) && to >= from) {
            times[p * 3 + 1 + stage] = double(to - from) * tick_ns * 1e-6;
          }
        }
      }
      std::sort(spans.begin(), spans.end(),
                [](const Span& a, const Span& b) { return a.end < b.end; });
      uint64_t covered = 0;
      for (const Span& span : spans) {
        uint64_t from = std::max(span.begin, covered);
        times[span.pass * 3] =
            span.end > from ? double(span.end - from) * tick_ns * 1e-6 : 0.0;
        covered = std::max(covered, span.end);
      }
    }
  }

  MetalRenderTargetCache* cache = command_processor_.render_target_cache();
  fmt::memory_buffer out;
  auto it = std::back_inserter(out);
  fmt::format_to(it,
                 "{{\"schema\":1,\"kind\":\"passes\",\"titleId\":\"{:08X}\","
                 "\"time\":{},\"device\":\"{}\",\"scale\":[{},{}],"
                 "\"frameWallMs\":{:.3f},\"frameGpuMs\":{:.3f},"
                 "\"timing\":{},\"before\":{{",
                 title_id_, int64_t(::time(nullptr)), device_model_,
                 cache ? cache->draw_resolution_scale_x() : 1,
                 cache ? cache->draw_resolution_scale_y() : 1, frame_wall_ms_,
                 frame_gpu_ms_, samples_ ? "true" : "false");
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
  write_events(events_before_first_pass_);
  fmt::format_to(it, "}},\"passes\":[");
  for (size_t p = 0; p < passes_.size(); ++p) {
    const Pass& pass = passes_[p];
    // Bytes the pass moves between tile memory and memory: loads and stores
    // of every sample of its render area; a resolve writes one sample.
    uint64_t pixels = uint64_t(pass.width) * pass.area_height;
    uint64_t load_bytes = 0, store_bytes = 0;
    fmt::format_to(it,
                   "{}{{\"w\":{},\"h\":{},\"areaH\":{},\"samples\":{},"
                   "\"draws\":{},\"vertices\":{},\"ms\":{:.4f},\"vsMs\":{:.4f},"
                   "\"fsMs\":{:.4f},\"att\":[",
                   p ? "," : "", pass.width, pass.height, pass.area_height,
                   pass.samples, pass.draws, pass.vertices, times[p * 3],
                   times[p * 3 + 1], times[p * 3 + 2]);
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
  fmt::format_to(it, "]}}\n");

  std::error_code error;
  std::filesystem::create_directories(file_.parent_path(), error);
  FILE* f = filesystem::OpenFile(file_, "ab");
  if (!f) {
    XELOGW("Pass metrics: can't write {}",
           xe::strip_pii(xe::path_to_utf8(file_)));
    return;
  }
  fwrite(out.data(), 1, out.size(), f);
  fclose(f);
  XELOGI("Pass metrics: timed {} passes, {:.2f} ms frame GPU", passes_.size(),
         frame_gpu_ms_);
}

}  // namespace metal
}  // namespace gpu
}  // namespace xe
