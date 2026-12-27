/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2025 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/metal/metal_command_processor.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <utility>
#include <vector>

#include "xenia/base/assert.h"
#include "xenia/base/cvar.h"
#include "xenia/base/logging.h"
#include "xenia/base/math.h"
#include "xenia/base/memory.h"
#include "xenia/base/profiling.h"
#include "xenia/emulator.h"
#include "xenia/gpu/async_pipeline.h"
#include "xenia/gpu/draw_util.h"
#include "xenia/gpu/gpu_flags.h"
#include "xenia/gpu/graphics_system.h"
#include "xenia/gpu/metal/metal_compile_activity.h"
#include "xenia/gpu/metal/metal_graphics_system.h"
#include "xenia/gpu/metal/metal_pipeline_cache.h"
#include "xenia/gpu/metal/metal_util.h"
#include "xenia/gpu/packet_disassembler.h"
#include "xenia/gpu/registers.h"
#include "xenia/gpu/shaders/bytecode/metal/metal_tessellation_prep_cs.h"
#include "xenia/gpu/xenos.h"
#include "xenia/kernel/kernel_state.h"
#include "xenia/kernel/user_module.h"
#include "xenia/ui/metal/metal_presenter.h"

DECLARE_bool(clear_memory_page_state);
DECLARE_bool(submit_on_primary_buffer_end);


namespace xe {
namespace gpu {
namespace metal {

namespace {

// Counts the time until its end as waiting for the GPU.
struct GpuWaitTimer {
  uint64_t start = xe::Clock::QueryHostTickCount();
  ~GpuWaitTimer() {
    gpu_timing.wait_ticks.fetch_add(xe::Clock::QueryHostTickCount() - start,
                                    std::memory_order_relaxed);
  }
};

// Direct vertex buffer slot where spirv2air reads tessellation control point
// floats (controlPointBuffer=6, element p * N + k).
constexpr NS::UInteger kSpirv2airControlPointBufferIndex = 6;

}  // namespace

MetalCommandProcessor::MetalCommandProcessor(
    MetalGraphicsSystem* graphics_system, kernel::KernelState* kernel_state)
    : CommandProcessor(graphics_system, kernel_state),
      pipeline_cache_(std::make_unique<MetalPipelineCache>(*this)),
      argument_binder_(*this) {}

bool MetalCommandProcessor::primitive_fragment_helpers_enabled() const {
  return pipeline_cache_->spirv_translator_features()
      .primitive_fragment_helpers;
}

void MetalCommandProcessor::SetCompileThreadBoost(bool boost) {
  pipeline_cache_->SetCompileThreadBoost(boost);
}

void MetalCommandProcessor::SetCompileThreadBoostAllowed(bool allowed) {
  pipeline_cache_->SetCompileThreadBoostAllowed(allowed);
}

void MetalCommandProcessor::InitializeShaderStorage(
    const std::filesystem::path& cache_root, uint32_t title_id, bool blocking,
    std::function<void()> completion_callback) {
  CommandProcessor::InitializeShaderStorage(cache_root, title_id, blocking,
                                            nullptr);
  pipeline_cache_->InitializeShaderStorage(cache_root, title_id, blocking);
  if (completion_callback) {
    completion_callback();
  }
}

#if XE_PLATFORM_IOS
void MetalCommandProcessor::UpdateSwapObserver() {
  const SwapObserverFactory factory =
      swap_observer_factory_.load(std::memory_order_relaxed);
  if (!factory) {
    swap_observer_.reset();
    return;
  }
  const uint32_t title_id = kernel_state_ ? kernel_state_->title_id() : 0;
  if (!swap_observer_ || swap_observer_title_id_ != title_id) {
    // The old one is gone before the next is made: one watches at a time.
    swap_observer_.reset();
    swap_observer_title_id_ = title_id;
    swap_observer_ = factory(*this, title_id);
  }
  if (swap_observer_) {
    swap_observer_->OnSwap();
  }
}
#endif

Shader* MetalCommandProcessor::LoadShader(xenos::ShaderType shader_type,
                                          const uint32_t* host_address,
                                          uint32_t dword_count) {
  return pipeline_cache_->LoadShader(shader_type, host_address, dword_count);
}

Shader* MetalCommandProcessor::LoadShaderAtAddress(
    xenos::ShaderType shader_type, uint32_t guest_address,
    uint32_t dword_count) {
  return pipeline_cache_->LoadShaderAtAddress(shader_type, guest_address,
                                              dword_count);
}

std::string MetalCommandProcessor::MakeTitleStateSuffix() const {
  return " - spirv2air";
}

MetalCommandProcessor::~MetalCommandProcessor() = default;

bool MetalCommandProcessor::CanKeepPassForTraceRestore(uint32_t start,
                                                       uint32_t length) const {
  // Keep this optimization to short passes. Removing a store and reload
  // in long multisampled passes can change individual samples. The draw
  // limit is a conservative replay heuristic, not a Metal hardware limit.
  constexpr uint32_t kMaxDraws = 256;
  if (!current_render_encoder_ ||
      frame_draw_index_ - render_encoder_frame_draw_index_ > kMaxDraws) {
    return false;
  }
  return !HasPendingFence(start, length);
}

void MetalCommandProcessor::TracePlaybackWillWriteMemory(uint32_t base_ptr,
                                                         uint32_t length) {
  resolve_writes_.Read(base_ptr, length);
  if (!length) {
    return;
  }
  // An earlier submission may still be using the recorded bytes while an
  // unrelated pass is open. Wait for the buffers that touch those bytes.
  // Open encoders publish their accesses to the tracker only when they end,
  // so check them separately and submit any work we still need to wait for.
  const bool submit =
      render_target_cache_->PassResolvesWrite(base_ptr, length) ||
      render_encoder_shared_memory_hazards_.HasAccess(base_ptr, length) ||
      shared_compute_hazards_.HasAccess(base_ptr, length) ||
      !shared_memory_->hazards().TryCollectPendingAccesses(
          base_ptr, length, trace_restore_buffers_);
  if (!submit && trace_restore_buffers_.empty()) {
    return;
  }
  if (submit || !CanKeepPassForTraceRestore(base_ptr, length)) {
    AwaitAllQueueOperationsCompletion();
    // Texture uploads can use side command buffers without a submission
    // number. Collect them after the submission has committed those loads.
    trace_restore_buffers_.clear();
    shared_memory_->hazards().GetCommittedUnfinished(trace_restore_buffers_);
  }
  for (MTL::CommandBuffer* command_buffer : trace_restore_buffers_) {
    command_buffer->waitUntilCompleted();
  }
}

bool MetalCommandProcessor::TracePlaybackCanSkipUnchangedWrite(
    uint32_t base_ptr, uint32_t length) {
  // GPU reads of the range see the same data either way.
  return !OpenCommandBufferWritesMemory(base_ptr, length) &&
         !shared_memory_->hazards().HasPendingWrite(base_ptr, length);
}

void MetalCommandProcessor::TracePlaybackWroteMemory(uint32_t base_ptr,
                                                     uint32_t length) {
  shared_memory_->MemoryInvalidationCallback(base_ptr, length, true);
  primitive_processor_->MemoryInvalidationCallback(base_ptr, length, true);
}

void MetalCommandProcessor::InitializeTrace() {
  CommandProcessor::InitializeTrace();

  if (!DownloadEdramSnapshot()) {
    XELOGE("Metal: abandoning frame trace: no snapshot of the EDRAM");
    trace_writer_.Close();
    trace_state_ = TraceState::kDisabled;
    trace_frame_file_path_.clear();
    return;
  }
  render_target_cache_->InitializeTraceCompleteDownloads();
  shared_memory_->InitializeTraceDownloads();
}

bool MetalCommandProcessor::DownloadEdramSnapshot() {
  // The resolve work left to the end of an open pass changes ownership too,
  // and comes first.
  if (render_target_cache_->pass_takes_only_resolves()) {
    EndRenderEncoder();
  }
  // The snapshot reads the EDRAM's rows of every owner. The copies into the
  // twins have to land with the rest below.
  render_target_cache_->MaterializeStripMergeTwins();
  // The download has no submission of its own, so everything in flight has to
  // have landed before it reads what the GPU wrote.
  AwaitAllQueueOperationsCompletion();
  // The dump takes its arguments from pages of the open submission, though it
  // is submitted separately.
  return EnsureCommandBuffer() &&
         render_target_cache_->InitializeTraceSubmitDownloads();
}

bool MetalCommandProcessor::DumpEdramSnapshotToFile(
    const std::filesystem::path& path) {
  return DownloadEdramSnapshot() &&
         render_target_cache_->WriteEdramSnapshotToFile(path);
}

void MetalCommandProcessor::RestoreEdramSnapshot(const void* snapshot,
                                                 size_t size_bytes) {
  // Restore the guest EDRAM snapshot captured in the trace into the Metal
  // render-target cache so that subsequent host render targets created from
  // EDRAM (via LoadTiledData) see the same initial contents as other
  // backends like D3D12.
  if (!snapshot) {
    XELOGW(
        "MetalCommandProcessor::RestoreEdramSnapshot called with null "
        "snapshot");
    return;
  }
  // Restoring the snapshot also dumps its bootstrap render target. The dump's
  // descriptor allocations require a live submission, just like capture.
  if (!EnsureCommandBuffer()) {
    XELOGE("Metal: unable to begin submission for EDRAM snapshot restore");
    return;
  }
  render_target_cache_->RestoreEdramSnapshot(snapshot, size_bytes);
}

void MetalCommandProcessor::SetExtendedEdram(bool extended) {
  if (extended ==
      (render_target_cache_->edram_tile_count() > xenos::kEdramTileCount)) {
    return;
  }
  AwaitAllQueueOperationsCompletion();
  render_target_cache_->SetExtendedEdram(extended);
  XELOGI("Metal: EDRAM is now {} MB",
         render_target_cache_->edram_size_bytes() >> 20);
}

void MetalCommandProcessor::SetSceneInfo(
    const std::optional<SceneInfo>& scene) {
  scene_upscale_.SetSceneInfo(scene);
}

void MetalCommandProcessor::SetFrameEffects(const FrameEffects& effects) {
  scene_upscale_.SetFrameEffects(effects);
}

void MetalCommandProcessor::InvalidateGpuMemory() {
  shared_memory_->InvalidateAllPages();
}

ui::metal::MetalProvider& MetalCommandProcessor::GetMetalProvider() const {
  return *static_cast<ui::metal::MetalProvider*>(graphics_system_->provider());
}

uint64_t MetalCommandProcessor::GetCurrentSubmission() const {
  return submission_current_ ? submission_current_ : 1;
}

uint64_t MetalCommandProcessor::GetCompletedSubmission() const {
  return completed_command_buffers_.load(std::memory_order_acquire);
}

bool MetalCommandProcessor::TryWriteShaderDoneFence(uint32_t address,
                                                    uint32_t value) {
  if (!trace_writer_.is_open() && !(address & 3) && EnsureCommandBuffer()) {
    // An ordered copy would end an open render pass. Nothing in the pass sees
    // the fence before the pass ends except a later draw of it accessing the
    // address, which ends the pass first (IssueDraw), so the copy is encoded
    // when the pass ends, still after the work the fence follows.
    // With no pass open, the fence is copied before whatever is encoded next,
    // together with any fences that follow it before that. The guest's fences
    // come in runs with nothing encoded between them, as Halo 3 writes them
    // before a frame's first draw. Fences already queued mean nothing was
    // encoded since the first of them; that one ends the shared compute encoder
    // and encodes the resolves a pass left to its end.
    if (!current_render_encoder_ && !shader_done_fences_outside_pass_) {
      EndRenderEncoder();
    }
    if (shared_memory_->RequestRange(address, sizeof(value))) {
      shader_done_fences_outside_pass_ = !current_render_encoder_;
      command_buffer_fences_.emplace_back(address, value);
      const uint32_t end = address + uint32_t(sizeof(value));
      pending_fence_bounds_ =
          pending_fence_count_++
              ? MemoryRange{std::min(pending_fence_bounds_.start, address),
                            std::max(pending_fence_bounds_.end, end)}
              : MemoryRange{address, end};
      shared_memory_->RangeWrittenByGpu(address, sizeof(value));
      // The guest may stop submitting commands while polling this fence. The
      // pending resolve write makes OnPrimaryBufferEnd commit this submission,
      // and a ring-empty stall commits it in PrepareForWait, so the fence is
      // published without a submission of its own.
      copy_resolve_writes_pending_ = true;
      return true;
    }
  }
  // Trace records read guest RAM immediately. Allocation failure also needs a
  // safe CPU fallback: never report completion while the GPU still uses RAM.
  AwaitAllQueueOperationsCompletion();
  return false;
}

void MetalCommandProcessor::CompleteFences(uint64_t submission,
                                           bool succeeded) {
  std::lock_guard<std::mutex> lock(submitted_fences_mutex_);
  const auto submitted =
      std::find_if(submitted_fences_.begin(), submitted_fences_.end(),
                   [&](const SubmittedFences& fences) {
                     return fences.first == submission;
                   });
  if (submitted == submitted_fences_.end()) {
    return;
  }
  if (!succeeded) {
    for (const auto& [address, value] : submitted->second) {
      // Unless a later command buffer has written its own there already. Not
      // all of them count up: titles also keep their place in a ring this way.
      std::atomic_ref<uint32_t> destination(
          *memory_->TranslatePhysical<uint32_t*>(address));
      uint32_t current = destination.load();
      const bool is_later = std::any_of(
          submitted + 1, submitted_fences_.end(),
          [&](const SubmittedFences& later) {
            return std::find(later.second.begin(), later.second.end(),
                             std::make_pair(address, current)) !=
                   later.second.end();
          });
      if (!is_later) {
        destination.compare_exchange_strong(current, value);
      }
    }
  }
  submitted_fences_.erase(submitted);
}

bool MetalCommandProcessor::HasPendingFence(uint32_t start,
                                            uint32_t length) const {
  // A pass may hold many, usually far from what its draws read.
  if (!pending_fence_count_ || start >= pending_fence_bounds_.end ||
      uint64_t(start) + length <= pending_fence_bounds_.start) {
    return false;
  }
  return std::any_of(command_buffer_fences_.cend() - pending_fence_count_,
                     command_buffer_fences_.cend(), [&](const auto& fence) {
                       return start < fence.first + sizeof(uint32_t) &&
                              fence.first < uint64_t(start) + length;
                     });
}

void MetalCommandProcessor::EncodeDeferredShaderDoneFences() {
  DrainEncodeQueue();
  // Cleared first: the new encoder below would encode them again.
  shader_done_fences_outside_pass_ = false;
  if (!pending_fence_count_) {
    return;
  }
  const std::vector<std::pair<uint32_t, uint32_t>> fences(
      command_buffer_fences_.cend() - pending_fence_count_,
      command_buffer_fences_.cend());
  pending_fence_count_ = 0;
  MTL::Buffer* source = nullptr;
  NS::UInteger source_offset = 0;
  uint8_t* source_mapping = nullptr;
  MTL::BlitCommandEncoder* encoder = nullptr;
  if (AcquireSpirvArgumentBufferSlice(
          uint32_t(fences.size() * sizeof(uint32_t)), 16, &source,
          &source_offset, false, &source_mapping)) {
    encoder = NewBlitEncoder(current_command_buffer_, MetalWork::kOther);
  }
  if (encoder) {
    MetalBufferHazards::Encoder hazards;
    hazards.Begin(shared_memory_->hazards(), current_command_buffer_, encoder);
    // Keep shader-done publication ordered after all preceding buffer uses.
    hazards.OrderPreviousAccesses();
    for (const auto& [address, value] : fences) {
      std::memcpy(source_mapping, &value, sizeof(value));
      source_mapping += sizeof(value);
      hazards.Access(address, sizeof(value), true);
      encoder->copyFromBuffer(source, source_offset,
                              shared_memory_->GetBuffer(), address,
                              sizeof(value));
      source_offset += sizeof(value);
    }
    hazards.End();
    encoder->endEncoding();
  } else {
    // EndRenderEncoder has already cleared the active encoder. Submit and
    // finish its work before publishing completion on the CPU.
    XELOGE("Metal: couldn't encode shader-done fence writes, waiting for GPU");
    assert_null(current_render_encoder_);
    AwaitAllQueueOperationsCompletion();
    for (const auto& [address, value] : fences) {
      std::memcpy(memory_->TranslatePhysical(address), &value, sizeof(value));
    }
  }
}

void MetalCommandProcessor::NoteMemexportRangesWritten() {
  if (draw_memory_.exports.empty()) {
    return;
  }
  // Awaited output can go under the resolve read watch instead of being
  // waited for at coherency requests and signals (FlushMemexportWatchRanges).
  bool watch = draw_memory_.exports_awaited &&
               !memexport_watch_holdoff_frames_ && ResolveReadWatchActive();
  for (const draw_util::MemExportRange& memexport_range :
       draw_memory_.exports) {
    uint32_t base_bytes = memexport_range.base_address_dwords << 2;
    shared_memory_->RangeWrittenByGpu(base_bytes, memexport_range.size_bytes);
    if (watch && memexport_range.size_bytes &&
        base_bytes < SharedMemory::kBufferSize) {
      memexport_watch_pending_.emplace_back(
          base_bytes, std::min(memexport_range.size_bytes,
                               SharedMemory::kBufferSize - base_bytes));
      NoteWatchedGpuWrite(base_bytes, memexport_range.size_bytes);
    } else {
      MarkMemexportPagesWritten(base_bytes, memexport_range.size_bytes,
                                draw_memory_.exports_awaited);
    }
  }
  if (watch) {
    // A guest sync point submits this command buffer first
    // (SubmitResolvesForGuestSync), which arms the watch before the commit.
    resolve_unsubmitted_owner_ = true;
  }
  copy_resolve_writes_pending_ = true;
}

void MetalCommandProcessor::FlushMemexportWatchRanges() {
  if (memexport_watch_pending_.empty()) {
    return;
  }
  // One owner and one arm per run of ranges sharing pages, not per export
  // draw. Still in the command buffer that holds the draws, so the owners
  // name its submission.
  std::sort(memexport_watch_pending_.begin(), memexport_watch_pending_.end());
  bool active = ResolveReadWatchActive();
  size_t i = 0;
  while (i < memexport_watch_pending_.size()) {
    uint32_t address = memexport_watch_pending_[i].first;
    uint64_t end = uint64_t(address) + memexport_watch_pending_[i].second;
    for (++i;
         i < memexport_watch_pending_.size() &&
         memexport_watch_pending_[i].first <= ((end + 4095) & ~uint64_t(4095));
         ++i) {
      end = std::max(end, uint64_t(memexport_watch_pending_[i].first) +
                              memexport_watch_pending_[i].second);
    }
    uint32_t length = uint32_t(end - address);
    if (active && IsResolveDestinationResident(address, length)) {
      NoteResolveForReadback(address, length, false, true);
    } else {
      // Not watchable after all: awaited as without the watch.
      MarkMemexportPagesWritten(address, length, true);
    }
  }
  memexport_watch_pending_.clear();
}

void MetalCommandProcessor::EndMemexportWatchFrame() {
  uint32_t faults =
      memexport_watch_frame_faults_.exchange(0, std::memory_order_relaxed);
  uint32_t waits =
      memexport_watch_frame_waits_.exchange(0, std::memory_order_relaxed);
  if (memexport_watch_holdoff_frames_) {
    --memexport_watch_holdoff_frames_;
  } else if (faults > kMemexportWatchMaxFrameFaults ||
             waits > kMemexportWatchMaxFrameWaits) {
    // The CPU works in the export pages every frame: each access faults and
    // may wait for the GPU, which costs guest threads more than the await it
    // replaces costs this one. Awaited as before for a while.
    memexport_watch_holdoff_frames_ = kMemexportWatchHoldoffFrames;
    XELOGW(
        "Metal: export output read watch took {} faults and {} waits in a "
        "frame; export output is awaited again for {} frames",
        faults, waits, kMemexportWatchHoldoffFrames);
  }
  // Merged export ranges need not recur, so their read marks may never be
  // taken; forgetting them only forgets which destinations were read.
  std::lock_guard<std::mutex> lock(resolve_read_mutex_);
  if (resolve_read_keys_.size() > 8192) {
    resolve_read_keys_.clear();
  }
}

bool MetalCommandProcessor::OpenCommandBufferWritesMemory(
    uint32_t start, uint32_t length) const {
  return shared_memory_->hazards().HasUncommittedWrite(start, length) ||
         render_encoder_shared_memory_hazards_.HasWriteAccess(start, length) ||
         render_target_cache_->PassResolvesWrite(start, length) ||
         shared_compute_hazards_.HasWriteAccess(start, length);
}

bool MetalCommandProcessor::OpenRenderPassWritesMemory(uint32_t start,
                                                       uint32_t length) const {
  if (!current_render_encoder_) {
    return false;
  }
  return render_encoder_shared_memory_hazards_.HasWriteAccess(start, length) ||
         render_target_cache_->PassResolvesWrite(start, length);
}

const MetalRenderTargetCache::PassFormats*
MetalCommandProcessor::GetRenderPassFormatsForLoad(
    uint32_t source_start, uint32_t source_length) const {
  // What the pass writes to guest memory lands only as or after it ends.
  if (!current_render_encoder_ ||
      render_target_cache_->pass_takes_only_resolves() ||
      OpenRenderPassWritesMemory(source_start, source_length)) {
    return nullptr;
  }
  return &render_target_cache_->pass_formats();
}

void MetalCommandProcessor::EncodeLoadInRenderPass(
    MTL::RenderPipelineState* pipeline, MTL::Buffer* constants,
    size_t constants_offset, MTL::Buffer* dest, MTL::Buffer* source,
    size_t source_offset, uint32_t source_start, uint32_t source_length,
    uint32_t threads_x, uint32_t threads_y) {
  if (source_length) {
    render_encoder_shared_memory_hazards_.Access(
        source_start, source_length, false, MetalBufferHazards::kVertexStages);
  }
  render_enc_.setRenderPipelineState(pipeline);
  ++render_encoder_state_changes_;
  render_enc_.setVertexBuffer(constants, constants_offset, 0);
  render_enc_.setVertexBuffer(dest, 0, 1);
  render_enc_.setVertexBuffer(source, source_offset, 2);
  render_enc_.drawPrimitives(MTL::PrimitiveTypePoint, 0, threads_x, threads_y,
                             0);
  // Vertex functions of the pass run before the fragments of any of its
  // draws, in every tile, so the draws after this one see the image.
  render_enc_.memoryBarrier(
      MTL::BarrierScopeBuffers | MTL::BarrierScopeTextures,
      MTL::RenderStageVertex,
      MTL::RenderStageVertex | MTL::RenderStageFragment);
}

bool MetalCommandProcessor::GatherDrawMemory(const Shader& vertex_shader,
                                             const Shader* pixel_shader,
                                             uint32_t index_count,
                                             bool pure_memexport) {
  const RegisterFile& regs = *register_file_;
  DrawMemory& memory = draw_memory_;
  const bool vertex_exports = vertex_shader.memexport_eM_written() != 0;
  const bool pixel_exports =
      pixel_shader && pixel_shader->memexport_eM_written() != 0;
  if (pass_memory_.has_draw_reads && !vertex_exports && !pixel_exports &&
      memory.vertex_shader == &vertex_shader &&
      memory.pixel_shader == pixel_shader &&
      memory.fetch_constant_changes == fetch_constant_changes_) {
    return true;
  }
  pass_memory_.has_draw_reads = false;
  memory.vertex_shader = &vertex_shader;
  memory.pixel_shader = pixel_shader;
  memory.fetch_constant_changes = fetch_constant_changes_;
  memory.reads.clear();
  memory.exports.clear();
  memory.exports_awaited = false;
  memory.unordered_vertices = UINT32_MAX;
  // Auto-indexed guest vertex indices are VGT_INDX_OFFSET plus 0 to below the
  // index count.
  draw_util::VertexIndexRange vertex_indices;
  vertex_indices.first = regs.Get<reg::VGT_INDX_OFFSET>().indx_offset;
  vertex_indices.last = vertex_indices.first + index_count - 1;
  const bool narrow =
      pure_memexport && index_count &&
      uint64_t(vertex_indices.first) + index_count <= (uint64_t(1) << 24);
  if (vertex_exports || pixel_exports) {
    const bool narrowed =
        vertex_exports &&
        draw_util::AddMemExportRanges(regs, vertex_shader, memory.exports,
                                      narrow ? &vertex_indices : nullptr);
    if (pixel_exports) {
      draw_util::AddMemExportRanges(regs, *pixel_shader, memory.exports);
    }
    memory.exports_awaited = IsMemexportAwaited(vertex_exports, pixel_exports);
    // Watch the pages of a single export to a part of its stream for guest
    // accesses instead of holding later signals behind it. Leave the normal
    // fence path in place if the bound or read watch is unavailable.
    memory.exports_awaited |= narrowed && !memexport_watch_holdoff_frames_ &&
                              memory.exports.size() == 1 &&
                              ResolveReadWatchActive();
    if (narrow && index_count > 1) {
      memory.unordered_vertices = draw_util::GetMemExportUnorderedVertexCount(
          regs, vertex_shader, memory.exports, vertex_indices.first);
    }
  }
  memory.pure_memexport = pure_memexport;

  for (const Shader* shader : {&vertex_shader, pixel_shader}) {
    if (!shader) {
      continue;
    }
    const auto& bitmap = shader->constant_register_map().vertex_fetch_bitmap;
    for (uint32_t i = 0; i < xe::countof(bitmap); ++i) {
      uint32_t bits = bitmap[i], bit;
      while (xe::bit_scan_forward(bits, &bit)) {
        bits &= ~(uint32_t(1) << bit);
        const auto fetch = regs.GetVertexFetch(i * 32 + bit);
        // Mask to physical like the shader - the guest may use a mirror window.
        const uint32_t start = xenos::CpuToGpu(fetch.address << 2);
        const uint32_t end = start + (fetch.size << 2);
        if (shader == &vertex_shader &&
            ((fetch.type != xenos::FetchConstantType::kVertex &&
              !(fetch.type == xenos::FetchConstantType::kInvalidVertex &&
                ::cvars::gpu_allow_invalid_fetch_constants)) ||
             end > SharedMemory::kBufferSize)) {
          XELOGW(
              "Metal: Vertex fetch constant {} ({:08X} {:08X}) is invalid. Use "
              "--gpu_allow_invalid_fetch_constants to bypass an \"invalid\" "
              "type.",
              i * 32 + bit, fetch.dword_0, fetch.dword_1);
          return false;
        }
        memory.reads.push_back({start, end});
      }
    }
    if (shader == &vertex_shader) {
      memory.vertex_read_count = memory.reads.size();
    }
  }
  if (!narrow || !vertex_shader.vertex_fetches_vertex_indexed()) {
    return true;
  }
  // A pure memexport draw has no pixel shader.
  memory.reads.clear();
  for (const Shader::VertexFetchStride& stride :
       vertex_shader.vertex_fetch_strides()) {
    const auto fetch = regs.GetVertexFetch(stride.fetch_constant);
    const int64_t first =
        std::max(int64_t(vertex_indices.first) * stride.stride_words +
                     vertex_shader.vertex_fetch_min_word_offset(),
                 int64_t(0));
    const int64_t end =
        std::min(int64_t(vertex_indices.last) * stride.stride_words +
                     vertex_shader.vertex_fetch_end_word_offset(),
                 int64_t(fetch.size));
    if (first < end) {
      const uint64_t start = xenos::CpuToGpu(fetch.address << 2);
      constexpr uint64_t kEnd = SharedMemory::kBufferSize;
      memory.reads.push_back(
          {uint32_t(std::min(start + (uint64_t(first) << 2), kEnd)),
           uint32_t(std::min(start + (uint64_t(end) << 2), kEnd))});
    }
  }
  memory.vertex_read_count = memory.reads.size();
  return true;
}

void MetalCommandProcessor::OrderDrawInPass(
    const IndexBufferInfo* index_buffer_info) {
  const DrawMemory& draw = draw_memory_;
  const MetalBufferHazards::Encoder& pass =
      render_encoder_shared_memory_hazards_;
  if (!current_render_encoder_ ||
      (!pending_fence_count_ && draw.exports.empty() &&
       render_target_cache_->pass_resolve_writes().empty() &&
       !pass.HasWriteAccess(0, SharedMemory::kBufferSize))) {
    return;
  }
  bool after_pass_end = false, after_exports = false, after_reads = false;
  auto touch = [&](uint32_t start, uint32_t length, bool write) {
    if (!length) {
      return;
    }
    // Tile resolves earlier in the pass may not have run in every tile yet, and
    // fences written while it is open are only stored when it ends.
    after_pass_end |= render_target_cache_->PassResolvesWrite(start, length) ||
                      HasPendingFence(start, length);
    // Overlapping exports also require ordering, including partial-word RMW.
    after_exports |= pass.HasWriteAccess(start, length);
    // The shared memory buffer is not hazard-tracked.
    after_reads |= write && pass.HasReadAccess(start, length);
  };
  for (const MemoryRange& read : draw.reads) {
    touch(read.start, read.end - read.start, false);
  }
  if (index_buffer_info) {
    touch(xenos::CpuToGpu(index_buffer_info->guest_base),
          uint32_t(index_buffer_info->length), false);
  }
  for (const draw_util::MemExportRange& range : draw.exports) {
    touch(range.base_address_dwords << 2, range.size_bytes, true);
  }
  // Within a chain of pure vertex memexport draws, which can only overlap
  // through vertex fetches and exports, a vertex-to-vertex barrier orders them.
  // It orders one after every earlier fetch but a pixel shader's too.
  if (after_pass_end ||
      (after_exports &&
       !(draw.pure_memexport && pass_memory_.only_pure_memexports)) ||
      (after_reads &&
       !(draw.pure_memexport && !pass_memory_.pixel_stage_fetches))) {
    EndRenderEncoder();
  } else if (after_exports || after_reads) {
    render_enc_.memoryBarrier(MTL::BarrierScopeBuffers, MTL::RenderStageVertex,
                              MTL::RenderStageVertex);
  }
}

void MetalCommandProcessor::NoteDrawInPass(
    const PrimitiveProcessor::ProcessingResult& primitive_processing_result) {
  using IndexBufferType = PrimitiveProcessor::ProcessedIndexBufferType;
  const DrawMemory& draw = draw_memory_;
  // Ordering within the pass is up to OrderDrawInPass, so the results aren't
  // used.
  MetalBufferHazards::Encoder& hazards = render_encoder_shared_memory_hazards_;
  for (size_t i = 0; i < draw.reads.size() && !pass_memory_.has_draw_reads;
       ++i) {
    const bool is_vertex = i < draw.vertex_read_count;
    hazards.Access(draw.reads[i].start, draw.reads[i].end - draw.reads[i].start,
                   false,
                   is_vertex ? MetalBufferHazards::kVertexStages
                             : MTL::RenderStageFragment);
  }
  pass_memory_.has_draw_reads = draw.exports.empty();
  pass_memory_.pixel_stage_fetches |=
      draw.reads.size() > draw.vertex_read_count;
  // Vertex shaders expanding primitives load the guest indices themselves.
  if (primitive_processing_result.index_buffer_type ==
          IndexBufferType::kGuestDMA ||
      primitive_processing_result.index_buffer_type ==
          IndexBufferType::kHostBuiltinForDMA) {
    hazards.Access(
        primitive_processing_result.guest_index_base,
        primitive_processing_result.guest_draw_vertex_count *
            (register_file_->Get<reg::VGT_DRAW_INITIATOR>().index_size ==
                     xenos::IndexFormat::kInt32
                 ? uint32_t(sizeof(uint32_t))
                 : uint32_t(sizeof(uint16_t))),
        false, MetalBufferHazards::kVertexStages);
  }
  for (const draw_util::MemExportRange& range : draw.exports) {
    hazards.Access(range.base_address_dwords << 2, range.size_bytes, true);
  }
  pass_memory_.only_pure_memexports &= draw.pure_memexport;
}

void MetalCommandProcessor::ForceIssueSwap() {
  // Force a swap to push any pending render target to presenter
  // This is used by trace dumps to capture output when there's no explicit swap
  if (saw_swap_) {
    return;
  }
  IssueSwap(0, 1280, 720);
}

void MetalCommandProcessor::SetSwapDestSwap(uint32_t dest_base, bool swap) {
  if (!dest_base) {
    return;
  }
  if (swap_dest_swaps_by_base_.size() > 256) {
    swap_dest_swaps_by_base_.clear();
  }
  swap_dest_swaps_by_base_[dest_base] = swap;
}

bool MetalCommandProcessor::SetupContext() {
  saw_swap_ = false;
  last_swap_width_ = 0;
  last_swap_height_ = 0;
  swap_dest_swaps_by_base_.clear();
  gamma_ramp_up_to_date_ = false;
  if (!CommandProcessor::SetupContext()) {
    XELOGE("Failed to initialize base command processor context");
    return false;
  }

  const ui::metal::MetalProvider& provider = GetMetalProvider();
  device_ = provider.GetDevice();
  command_queue_ = provider.GetCommandQueue();

  if (!device_ || !command_queue_) {
    XELOGE("MetalCommandProcessor: No Metal device or command queue available");
    return false;
  }

  MTL::CaptureManager* capture_manager =
      MTL::CaptureManager::sharedCaptureManager();
  debug_labels_ =
      (capture_manager && (capture_manager->supportsDestination(
                               MTL::CaptureDestinationDeveloperTools) ||
                           capture_manager->supportsDestination(
                               MTL::CaptureDestinationGPUTraceDocument))) ||
      std::getenv("MTL_DEBUG_LAYER");

  // Initialize shared memory
  shared_memory_ =
      std::make_unique<MetalSharedMemory>(*this, *memory_, trace_writer_);
  if (!shared_memory_->Initialize()) {
    XELOGE("Failed to initialize shared memory");
    return false;
  }

  // Resolve read watch (ResolveReadWatchActive decides whether it is used).
  InitResolveReadWatch();
  resolve_read_callback_ = memory_->RegisterPhysicalMemoryReadCallback(
      ResolveReadCallbackThunk, this);

  // Initialize primitive processor (index/primitive conversion like D3D12).
  primitive_processor_ = std::make_unique<MetalPrimitiveProcessor>(
      *this, *register_file_, *memory_, trace_writer_, *shared_memory_);
  if (!primitive_processor_->Initialize()) {
    XELOGE("Failed to initialize Metal primitive processor");
    return false;
  }

  texture_cache_ = std::make_unique<MetalTextureCache>(this, *register_file_,
                                                       *shared_memory_);
  if (!texture_cache_->Initialize()) {
    XELOGE("Failed to initialize Metal texture cache");
    return false;
  }

  // Initialize render target cache
  render_target_cache_ = std::make_unique<MetalRenderTargetCache>(
      *register_file_, *memory_, &trace_writer_, *this);
  if (!render_target_cache_->Initialize()) {
    XELOGE("Failed to initialize Metal render target cache");
    return false;
  }
  render_target_cache_->SetStripMerge(&strip_merge_);
  strip_merge_.SetBackend(this);
  render_target_cache_->SetUnfinishedGpuWritesQuery(
      [this](uint32_t address, uint32_t length) {
        return UnfinishedGpuWriteSubmission(address, length) != 0;
      });

  EnsureQueryResources();

  // Initialize shader translation pipeline
  if (!pipeline_cache_->InitializeShaderTranslation()) {
    XELOGE("Failed to initialize shader translation");
    return false;
  }
  // For unbound sampler slots, clamped to the edges by default.
  auto null_sampler_desc =
      NS::TransferPtr(MTL::SamplerDescriptor::alloc()->init());
  null_sampler_desc->setMinFilter(MTL::SamplerMinMagFilterLinear);
  null_sampler_desc->setMagFilter(MTL::SamplerMinMagFilterLinear);
  null_sampler_desc->setMipFilter(MTL::SamplerMipFilterLinear);
  null_sampler_desc->setSupportArgumentBuffers(true);
  null_sampler_ =
      NS::TransferPtr(device_->newSamplerState(null_sampler_desc.get()));
  if (!null_sampler_) {
    XELOGE("Failed to create null sampler");
    return false;
  }

  pipeline_cache_->InitializeAsyncCompilation();

  return true;
}

void MetalCommandProcessor::OnGuestWaitBegin() {
  // Only this thread writes it.
  const int64_t guest_waits =
      gpu_timing.guest_waits.load(std::memory_order_relaxed);
  if (guest_waits & 1) {
    return;
  }
  guest_wait_start_ = mach_absolute_time();
  guest_wait_gpu_wait_start_ =
      gpu_timing.wait_ticks.load(std::memory_order_relaxed);
  gpu_timing.guest_waits.store(guest_waits - 2 * int64_t(guest_wait_start_) + 1,
                               std::memory_order_relaxed);
}

void MetalCommandProcessor::OnGuestWaitEnd() {
  const int64_t guest_waits =
      gpu_timing.guest_waits.load(std::memory_order_relaxed);
  if (!(guest_waits & 1)) {
    return;
  }
  // GPU waits inside, such as for strict occlusion query results, are GPU wait.
  const uint64_t elapsed = mach_absolute_time() - guest_wait_start_;
  const uint64_t gpu_wait =
      gpu_timing.wait_ticks.load(std::memory_order_relaxed) -
      guest_wait_gpu_wait_start_;
  const int64_t ended = guest_waits - 1 + 2 * int64_t(guest_wait_start_);
  gpu_timing.guest_waits.store(
      ended + 2 * int64_t(elapsed - std::min(elapsed, gpu_wait)),
      std::memory_order_relaxed);
}

void MetalCommandProcessor::PrepareForWait() {
  // Runs on every ring-empty stall, so it must not block on the GPU.
  EndCommandBuffer(CommandBufferKind::kSubmissionWait);

  CommandProcessor::PrepareForWait();
}

uint64_t MetalCommandProcessor::GetHeldGpuWritesSubmission() {
  // Resolve output. Command processor stores aren't held: a late held store
  // could overwrite a newer guest write (a read-through variant hung BF4 on a
  // spin at 0x1FC1B002).
  // Output a read watch guards makes a CPU access of it wait instead: held
  // behind the rest only (not watchable), and behind all of it again once the
  // watch has given up.
  uint64_t submission =
      !resolve_read_watch_disabled_.load(std::memory_order_relaxed)
          ? resolve_unwatched_last_submission_
          : resolve_last_submission_;
  return submission > GetCompletedSubmission() ? submission : 0;
}

bool MetalCommandProcessor::ResolveReadWatchActive() const {
  return resolve_page_owners_ &&
         !resolve_read_watch_disabled_.load(std::memory_order_relaxed);
}

bool MetalCommandProcessor::EndResolveSubmission() {
  if (current_command_buffer_) {
    EndCommandBuffer(CommandBufferKind::kSubmissionOther);
  }
  return true;
}

bool MetalCommandProcessor::FaultCopyResolveToGuestRam(
    const std::vector<std::pair<uint32_t, uint32_t>>& ranges) {
  if (ranges.empty()) {
    return false;
  }
  // Under resolve_read_mutex_. The ranges are pages the owner still owns.
  uint64_t submission = GetResolveSubmittedThrough();
  auto owner_it = resolve_owners_.find(
      resolve_page_owners_[ranges.front().first >> 12].load(
          std::memory_order_relaxed));
  if (owner_it != resolve_owners_.end()) {
    submission = std::min(submission, owner_it->second.submission);
  }
  // Export output is never submitted ahead.
  bool adaptive = owner_it != resolve_owners_.end() &&
                  !IsMemexportWatchPage(ranges.front().first);
  if (completed_command_buffers_.load(std::memory_order_acquire) >=
      submission) {
    if (adaptive) {
      AdaptiveNoteAccess(owner_it->first, owner_it->second.submission, false,
                         0);
    }
    return true;
  }
  // Not the GPU thread's AwaitSubmissionCompletion: this may be any thread,
  // with or without the global lock. Completion handlers take only
  // completion_mutex_, so they never wait for this.
  auto wait_start = std::chrono::steady_clock::now();
  bool completed;
  {
    std::unique_lock<std::mutex> lock(completion_mutex_);
    completed = completion_cond_.wait_for(
        lock, kResolveFaultWaitBound, [this, submission]() {
          return completed_command_buffers_.load(std::memory_order_acquire) >=
                 submission;
        });
  }
  uint64_t wait_ns =
      uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                   std::chrono::steady_clock::now() - wait_start)
                   .count());
  if (adaptive) {
    AdaptiveNoteAccess(owner_it->first, owner_it->second.submission, true,
                       wait_ns);
  }
  if (IsMemexportWatchPage(ranges.front().first)) {
    memexport_watch_frame_waits_.fetch_add(1, std::memory_order_relaxed);
  }
  if (!completed) {
    uint32_t hits =
        resolve_fault_bound_hits_.fetch_add(1, std::memory_order_relaxed) + 1;
    XELOGW(
        "Metal: a CPU access of resolve output at 0x{:08X} waited {} ms for "
        "submission {} (completed {}) and goes ahead without it",
        ranges.front().first, kResolveFaultWaitBound.count(), submission,
        completed_command_buffers_.load(std::memory_order_relaxed));
    if (hits >= kResolveFaultMaxBoundHits &&
        !resolve_read_watch_disabled_.exchange(true,
                                               std::memory_order_relaxed)) {
      XELOGE(
          "Metal: resolve read watch waits ran out {} times, so guest signals "
          "are held behind resolve output again for the rest of the run",
          hits);
    }
  }
  // Either way the watch is done with: after a bound hit the access goes
  // ahead rather than faulting again into another wait.
  // TODO(xenios-jp): for a write (or kDiscard) the GPU output then lands over
  // what the guest wrote. Needs counts of how often the bound is hit by writes
  // before changing it for them.
  return true;
}

void MetalCommandProcessor::WantResolveSubmitted(uint32_t physical_address) {
  if (!resolve_page_owners_ || physical_address >= SharedMemory::kBufferSize) {
    return;
  }
  uint64_t owner_key = resolve_page_owners_[physical_address >> 12].load(
      std::memory_order_relaxed);
  if (!owner_key) {
    return;
  }
  std::lock_guard<std::mutex> lock(resolve_read_mutex_);
  auto owner_it = resolve_owners_.find(owner_key);
  // rearm_pending: an earlier callback of this or another fault counted it.
  if (owner_it == resolve_owners_.end() || !owner_it->second.copyable ||
      owner_it->second.submission <= GetResolveSubmittedThrough() ||
      owner_it->second.in_guest_ram || owner_it->second.rearm_pending) {
    return;
  }
  resolve_submit_wanted_.store(true, std::memory_order_relaxed);
  if (!IsMemexportWatchPage(physical_address)) {
    AdaptivePromote(owner_key, kAdaptiveUnsubmittedCredit);
  }
}

void MetalCommandProcessor::SubmitWantedResolve() {
  if (!resolve_unsubmitted_owner_) {
    resolve_submit_wanted_.store(false, std::memory_order_relaxed);
    return;
  }
  // Strip merging keeps its passes in one command buffer; asked again at the
  // next draw.
  if (strip_merge_.recording()) {
    return;
  }
  resolve_submit_wanted_.store(false, std::memory_order_relaxed);
  EndResolveSubmission();
}

void MetalCommandProcessor::AdaptivePromote(uint64_t resolve_key,
                                            uint32_t credit) {
  auto it = adaptive_destinations_.find(resolve_key);
  if (it == adaptive_destinations_.end()) {
    if (adaptive_destinations_.size() >= kMaxAdaptiveDestinations) {
      adaptive_destinations_.clear();
    }
    it = adaptive_destinations_.emplace(resolve_key, AdaptiveDestination())
             .first;
  }
  it->second.credit = std::max(it->second.credit, credit);
}

void MetalCommandProcessor::AdaptiveNoteAccess(uint64_t resolve_key,
                                               uint64_t owner_submission,
                                               bool waited,
                                               uint64_t waited_ns) {
  auto it = adaptive_destinations_.find(resolve_key);
  if (it == adaptive_destinations_.end() ||
      it->second.early_submission != owner_submission) {
    // Submitted lazily.
    if (waited && waited_ns >= kAdaptiveMinWaitNs) {
      AdaptivePromote(
          resolve_key,
          uint32_t(std::min(
              uint64_t(kAdaptiveMaxCredit),
              std::max(uint64_t(2), waited_ns / kAdaptiveSubmitCostNs))));
    }
    return;
  }
  // Submitted early: would the access have waited for a lazy submission?
  AdaptiveDestination& destination = it->second;
  destination.early_submission = 0;
  bool used = waited;
  if (!used) {
    size_t slot = size_t(owner_submission & (kAdaptiveRingSize - 1));
    if (adaptive_sync_submission_[slot].load(std::memory_order_acquire) !=
        owner_submission) {
      // No guest sync point would have submitted it yet.
      used = true;
    } else {
      // A lazy submission would have been committed at the sync point and
      // could not have completed sooner than its GPU time after that.
      uint64_t lazy_done_ns =
          adaptive_sync_ns_[slot].load(std::memory_order_relaxed);
      if (adaptive_gpu_submission_[slot].load(std::memory_order_acquire) ==
          owner_submission) {
        lazy_done_ns += adaptive_gpu_ns_[slot].load(std::memory_order_relaxed);
      }
      used = uint64_t(GetSteadyTimeNs()) < lazy_done_ns;
    }
  }
  if (used) {
    destination.credit = std::max(destination.credit, kAdaptiveUsedCredit);
    return;
  }
  if (destination.credit <= 1) {
    adaptive_destinations_.erase(it);
  } else {
    --destination.credit;
  }
}

bool MetalCommandProcessor::AdaptiveResolveSubmitsEarly(uint64_t resolve_key) {
  {
    std::lock_guard<std::mutex> lock(resolve_read_mutex_);
    auto it = adaptive_destinations_.find(resolve_key);
    if (it == adaptive_destinations_.end()) {
      return false;
    }
    AdaptiveDestination& destination = it->second;
    if (destination.early_submission) {
      // Resolved again with no access of the last output.
      destination.early_submission = 0;
      if (destination.credit <= 1) {
        adaptive_destinations_.erase(it);
        return false;
      }
      --destination.credit;
    }
    adaptive_early_frame_ = resolve_frame_index_;
    // Strip merging keeps its passes in one command buffer.
    if (strip_merge_.recording() || !current_command_buffer_) {
      return false;
    }
    destination.early_submission = submission_current_;
  }
  adaptive_awaiting_sync_.push_back(submission_current_);
  return true;
}

void MetalCommandProcessor::OnResolveGuestSync() {
  resolve_writes_.Reset();
  constexpr size_t kMaxGuestSyncPasses = 64;
  if (current_render_encoder_ &&
      guest_sync_pass_draws_.size() < kMaxGuestSyncPasses &&
      (guest_sync_pass_draws_.empty() ||
       guest_sync_pass_draws_.back() != render_encoder_frame_draw_index_)) {
    guest_sync_pass_draws_.push_back(render_encoder_frame_draw_index_);
  }
  if (adaptive_awaiting_sync_.empty()) {
    return;
  }
  uint64_t now_ns = uint64_t(GetSteadyTimeNs());
  for (uint64_t submission : adaptive_awaiting_sync_) {
    size_t slot = size_t(submission & (kAdaptiveRingSize - 1));
    adaptive_sync_ns_[slot].store(now_ns, std::memory_order_relaxed);
    adaptive_sync_submission_[slot].store(submission,
                                          std::memory_order_release);
  }
  adaptive_awaiting_sync_.clear();
}

void MetalCommandProcessor::SubmitResolvesAtGpuFence() {
  if (!resolve_unsubmitted_owner_ || !current_command_buffer_ ||
      !ResolveReadWatchActive()) {
    return;
  }
  // Worth it only while an access of resolve output waits for the GPU (an
  // early destination was resolved this frame or the last), and while the GPU
  // has been running dry at these points.
  bool submit = adaptive_early_frame_ != UINT32_MAX &&
                resolve_frame_index_ - adaptive_early_frame_ <= 1 &&
                adaptive_fence_score_ >= kAdaptiveFenceScoreSubmit &&
                !strip_merge_.recording();
  if (!submit) {
    // One test per command buffer.
    if (!adaptive_fence_tests_.empty() &&
        adaptive_fence_tests_.back().submission == submission_current_) {
      return;
    }
    adaptive_fence_tests_.push_back(
        {submission_current_, submission_current_ - 1});
    return;
  }
  // Judged when the next command buffer ends, which is when this one's work
  // would have been submitted.
  adaptive_fence_tests_.push_back(
      {submission_current_ + 1, submission_current_ - 1});
  EndResolveSubmission();
}

void MetalCommandProcessor::AdaptiveJudgeFenceTests() {
  uint64_t completed =
      completed_command_buffers_.load(std::memory_order_acquire);
  size_t kept = 0;
  for (const AdaptiveFenceTest& test : adaptive_fence_tests_) {
    if (test.submission > submission_current_) {
      adaptive_fence_tests_[kept++] = test;
      continue;
    }
    bool dry = completed >= test.prior_submission;
    if (dry) {
      // A dry GPU loses the time to the next submission; a submit it didn't
      // need costs one command buffer. So one dry point outweighs two that
      // weren't.
      adaptive_fence_score_ =
          std::min(adaptive_fence_score_ + 2, kAdaptiveFenceScoreMax);
    } else {
      adaptive_fence_score_ -= adaptive_fence_score_ ? 1 : 0;
    }
  }
  adaptive_fence_tests_.resize(kept);
}

void MetalCommandProcessor::ResolveReadCallbackThunk(
    void* context, uint32_t physical_address, uint32_t length,
    Memory::PhysicalAccess access) {
  auto command_processor = static_cast<MetalCommandProcessor*>(context);
  command_processor->resolve_writes_.GuestAccess();
  if (access == Memory::PhysicalAccess::kRead) {
    command_processor->WantResolveSubmitted(physical_address);
  }
  if (command_processor->IsMemexportWatchPage(physical_address)) {
    command_processor->memexport_watch_frame_faults_.fetch_add(
        1, std::memory_order_relaxed);
  }
  switch (access) {
    case Memory::PhysicalAccess::kRead:
      command_processor->MarkResolvePagesRead(physical_address, length);
      break;
    case Memory::PhysicalAccess::kWrite:
      command_processor->PrepareResolvePagesForWrite(physical_address, length);
      break;
    case Memory::PhysicalAccess::kDiscard:
      // The GPU writes guest RAM itself, so dropping the owners doesn't stop a
      // submitted resolve from landing over what the pages hold next: wait for
      // it as a write would first.
      command_processor->PrepareResolvePagesForWrite(physical_address, length);
      command_processor->DiscardResolvePages(physical_address, length);
      break;
  }
}

void MetalCommandProcessor::AwaitGpuWritesBeforeGuestRead() {
  // Export output that isn't awaited is left unordered here, as in D3D12 and
  // Vulkan.
  AwaitSubmissionCompletion(resolve_last_submission_);
}

void MetalCommandProcessor::NoteWatchedGpuWrite(uint32_t address,
                                                uint32_t length) {
  const uint32_t end = std::min(address + length, SharedMemory::kBufferSize);
  if (watched_gpu_writes_last_submission_ <= GetCompletedSubmission()) {
    watched_gpu_writes_bounds_ = {address, end};
  } else {
    watched_gpu_writes_bounds_ = {
        std::min(watched_gpu_writes_bounds_.start, address),
        std::max(watched_gpu_writes_bounds_.end, end)};
  }
  watched_gpu_writes_last_submission_ = GetCurrentSubmission();
}

uint64_t MetalCommandProcessor::UnfinishedGpuWriteSubmission(uint32_t address,
                                                             uint32_t length) {
  // As TranslatePhysical masks.
  address &= 0x1FFFFFFF;
  const uint32_t start = std::max(address, watched_gpu_writes_bounds_.start);
  const uint32_t end =
      std::min(address + length, watched_gpu_writes_bounds_.end);
  if (start >= end) {
    return 0;
  }
  const uint64_t completed = GetCompletedSubmission();
  if (watched_gpu_writes_last_submission_ <= completed) {
    watched_gpu_writes_bounds_ = {};
    return 0;
  }
  // Export output of the open command buffer has no owners yet.
  FlushMemexportWatchRanges();
  const uint32_t last_page = (end - 1) >> 12;
  uint64_t submission = 0;
  uint64_t last_owner_key = 0;
  std::unique_lock<std::mutex> lock(resolve_read_mutex_, std::defer_lock);
  for (uint32_t page = start >> 12; page <= last_page; ++page) {
    uint64_t owner_key =
        resolve_page_owners_[page].load(std::memory_order_relaxed);
    if (!owner_key || owner_key == last_owner_key) {
      continue;
    }
    last_owner_key = owner_key;
    if (!lock.owns_lock()) {
      lock.lock();
    }
    auto owner_it = resolve_owners_.find(owner_key);
    // Not in_guest_ram: a fault's bounded wait sets it without completion.
    if (owner_it != resolve_owners_.end() && owner_it->second.copyable &&
        owner_it->second.submission > completed) {
      submission = std::max(submission, owner_it->second.submission);
    }
  }
  return submission;
}

void MetalCommandProcessor::AwaitGpuWritesTo(uint32_t physical_address,
                                             uint32_t length) {
  resolve_writes_.Read(physical_address, length);
  AwaitSubmissionCompletion(
      UnfinishedGpuWriteSubmission(physical_address, length));
}

void MetalCommandProcessor::PollCompletedSubmission() {
  ProcessCompletedSubmissions();
  PumpQueryResolves();
}

void MetalCommandProcessor::WaitForPendingCompletionHandlers() {
  constexpr auto kMaxWait = std::chrono::seconds(5);
  auto wait_start = std::chrono::steady_clock::now();
  while (pending_completion_handlers_.load(std::memory_order_acquire) != 0) {
    if (std::chrono::steady_clock::now() - wait_start >= kMaxWait) {
      XELOGW(
          "MetalCommandProcessor: timed out waiting for {} completion "
          "handler(s) during shutdown",
          pending_completion_handlers_.load(std::memory_order_relaxed));
      // A timeout is diagnostic, not permission to destroy callback owners.
      wait_start = std::chrono::steady_clock::now();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

void MetalCommandProcessor::ShutdownContext() {
#if XE_PLATFORM_IOS && !XE_PLATFORM_MACCATALYST
  // Ending the submission may start a save.
  pipeline_cache_->CancelPipelineArchiveSave();
#endif  // XE_PLATFORM_IOS
  EndCommandBuffer(CommandBufferKind::kSubmissionWait);
  // After everything else in the queue, the presenter's work too.
  EnsureCommandBufferAutoreleasePool();
  if (MTL::CommandBuffer* command_buffer =
          CreateAccountedCommandBuffer(CommandBufferKind::kSubmissionWait)) {
    command_buffer->commit();
  }
  // The only wait, as it logs when the GPU doesn't finish.
  WaitForPendingCompletionHandlers();
  command_buffer_autorelease_pool_.reset();

  strip_merge_.SetBackend(nullptr);
  scene_upscale_.SetFrameEffects({});
#if XE_PLATFORM_IOS
  swap_observer_.reset();
#endif
  // Nothing is in flight now, so no fault can still be waiting for a
  // submission.
  ResetResolveReadWatch();

  if (uint64_t failed =
          failed_command_buffers_.load(std::memory_order_relaxed)) {
    XELOGW("MetalCommandProcessor: {} command buffer(s) didn't complete",
           failed);
  }

  XELOGI("Metal: {} command buffer(s) executed",
         gpu_time_command_buffers_.load(std::memory_order_relaxed));

  ShutdownQueryResources();

  texture_cache_.reset();

  primitive_processor_.reset();
  ResetMemexportPages();

  pipeline_cache_->Shutdown();

  shared_memory_.reset();
  CommandProcessor::ShutdownContext();
}

void MetalCommandProcessor::IssueSwap(uint32_t frontbuffer_ptr,
                                      uint32_t frontbuffer_width,
                                      uint32_t frontbuffer_height) {
  SCOPE_profile_cpu_f("gpu");
  EndZPDFrame();
  ProcessCompletedSubmissions();

  saw_swap_ = true;
  last_swap_width_ = frontbuffer_width;
  last_swap_height_ = frontbuffer_height;

  // Steps after the last copy of the frame.
  scene_upscale_.BeforeSwap();
  // Its load is submitted with the frame, before the presenter's copy, and
  // doesn't have to go into the last pass.
  EndRenderEncoder();
  uint32_t output_width = 0;
  uint32_t output_height = 0;
  xenos::TextureFormat swap_format = xenos::TextureFormat::k_8_8_8_8;
  MTL::Texture* source_texture = texture_cache_->RequestSwapTexture(
      output_width, output_height, swap_format);
  // Submit the frame the way every other submission ends, including the
  // argument-buffer reuse cache reset (the cached slices belong to this
  // submission's pages, which may be recycled once it retires) and the
  // autorelease pool drain.
  EndCommandBuffer();
  // What the swap still does (the presenter's copy) autoreleases too, into the
  // pool the next submission drains rather than the thread's own, which never
  // does.
  EnsureCommandBufferAutoreleasePool();
#if XE_PLATFORM_IOS
  // After the frame's last pass and effects, so they're the frame's.
  UpdateSwapObserver();
#endif
  resolve_writes_.Reset();
  NoteResolveFrame();
  EndMemexportWatchFrame();

  if (frame_open_) {
    primitive_processor_->EndFrame();
    closed_frames_.push_back({frame_current_, submission_current_});
    ++frame_current_;
    frame_draw_index_ = 0;
    frame_open_ = false;
    guest_sync_pass_draws_last_frame_.swap(guest_sync_pass_draws_);
    guest_sync_pass_draws_.clear();
  }
  if (::cvars::clear_memory_page_state) {
    shared_memory_->SetSystemPageBlocksValidWithGpuDataWritten();
  }

  // Push the rendered frame to the presenter's guest output mailbox
  // This is required for trace dumps to capture the output.
  auto* presenter =
      static_cast<ui::metal::MetalPresenter*>(graphics_system_->presenter());
  const MetalSceneUpscale::Swapped swapped = scene_upscale_.OnSwap(
      frontbuffer_ptr, frontbuffer_width, frontbuffer_height, presenter);
  if (!presenter) {
    return;
  }
  if (source_texture && !gamma_ramp_up_to_date_) {
    gamma_ramp_up_to_date_ = presenter->UpdateGammaRamp(
        gamma_ramp_256_entry_table(), sizeof(reg::DC_LUT_30_COLOR) * 256,
        gamma_ramp_pwl_rgb(), sizeof(reg::DC_LUT_PWL_DATA) * 128 * 3);
    if (!gamma_ramp_up_to_date_) {
      XELOGW("Metal IssueSwap: gamma ramp upload failed");
    }
  }
  const auto swap_dest_swap = swap_dest_swaps_by_base_.extract(frontbuffer_ptr);
  bool force_swap_rb = swap_dest_swap && swap_dest_swap.mapped();

  if (!source_texture) {
    static bool missing_swap_logged = false;
    if (!missing_swap_logged) {
      missing_swap_logged = true;
      XELOGW(
          "MetalCommandProcessor::IssueSwap: swap texture unavailable; "
          "presenting inactive (black) output");
    }
    presenter->RefreshGuestOutput(
        0, 0, 0, 0,
        [](ui::Presenter::GuestOutputRefreshContext&) { return false; });
    return;
  }

  auto aspect = graphics_system_->GetScaledAspectRatio();
  if (!graphics_system_->ShowSwappedFrame(output_width, output_height)) {
    // A frame from a change of screen shape: the one shown stays up. Nothing
    // of this one goes into the next, and the size it's shown at isn't known
    // until one is.
    scene_upscale_.Forget();
    return;
  }

  if (swapped.enlarged) {
    // The same picture, as the ones in between are.
    source_texture = swapped.enlarged;
    output_width = uint32_t(source_texture->width());
    output_height = uint32_t(source_texture->height());
    force_swap_rb = false;
  }

  const bool use_pwl_gamma_ramp =
      swap_format == xenos::TextureFormat::k_2_10_10_10 ||
      swap_format == xenos::TextureFormat::k_2_10_10_10_AS_16_16_16_16;
  using Fxaa = ui::metal::MetalPresenter::Fxaa;
  const SwapPostEffect post_effect = GetActualSwapPostEffect();
  Fxaa fxaa = post_effect == SwapPostEffect::kFxaa          ? Fxaa::kNormal
              : post_effect == SwapPostEffect::kFxaaExtreme ? Fxaa::kExtreme
                                                            : Fxaa::kOff;
  // Upscaling over time has smoothed the edges already. Decided for each
  // picture, so it's back as soon as one isn't made that way.
  if (fxaa != Fxaa::kOff && swapped.enlarged) {
    fxaa = Fxaa::kOff;
    if (!std::exchange(fxaa_skip_logged_, true)) {
      XELOGI("FXAA is skipped while MetalFX enlarges the picture over time");
    }
  }
  guest_frames_presented.fetch_add(1, std::memory_order_relaxed);
  presenter->RefreshGuestOutput(
      output_width, output_height, aspect.first, aspect.second,
      [&](ui::Presenter::GuestOutputRefreshContext& context) {
        auto& metal_context =
            static_cast<ui::metal::MetalGuestOutputRefreshContext&>(context);
        context.SetIs8bpc(!use_pwl_gamma_ramp && fxaa == Fxaa::kOff);
        presenter->SetGuestOutputHdr(metal_context, swapped.hdr_gain);
        uint64_t submission_id = 0;
        bool copy_success = presenter->CopyTextureToGuestOutput(
            source_texture, metal_context.resource_uav_capable(), output_width,
            output_height, force_swap_rb, use_pwl_gamma_ramp, swap_color_space_,
            fxaa, &submission_id);
        if (copy_success && submission_id) {
          metal_context.SetSubmissionId(submission_id);
        }
        return copy_success;
      });
}

void MetalCommandProcessor::OnPrimaryBufferEnd() {
  // Pump any completed resolves now since the guest is likely about to poll.
  PumpQueryResolves();
  PumpPendingRetire();

  if (!current_command_buffer_) {
    return;
  }

  // Keep command buffers open across primary-buffer boundaries unless a
  // copy->draw visibility boundary is pending.
  if (!copy_resolve_writes_pending_) {
    return;
  }

  if (!cvars::submit_on_primary_buffer_end) {
    return;
  }
  // Ending an open pass here stores and reloads its attachments, and nothing
  // waits at this point: a ring-empty stall and every wait commit at once.
  // The pass is left to end, and the draw beginning the next one commits.
  if (current_render_encoder_) {
    primary_end_commit_at_pass_end_ = true;
    return;
  }
  EndCommandBuffer(CommandBufferKind::kSubmissionPrimaryBufferEnd);
}

void MetalCommandProcessor::CommitBetweenRenderPasses() {
  if (!current_command_buffer_ || current_render_encoder_) {
    return;
  }
  if (command_buffer_render_passes_ >= kMaxRenderPassesPerCommandBuffer) {
    EndCommandBuffer(CommandBufferKind::kSubmissionPassLimit);
  } else if (primary_end_commit_at_pass_end_) {
    EndCommandBuffer(CommandBufferKind::kSubmissionPrimaryBufferEnd);
  } else if (commit_after_drain_armed_ && command_buffer_render_passes_ &&
             GetCompletedSubmission() + 1 >= submission_current_) {
    // Committed submissions run in order, so the GPU is idle once the one
    // before the open submission has completed.
    EndCommandBuffer(CommandBufferKind::kSubmissionAfterDrain);
  } else if (IsGuestSyncSubmissionDue()) {
    EndResolveSubmission();
  }
}

bool MetalCommandProcessor::IsGuestSyncSubmissionDue() const {
  return resolve_unsubmitted_owner_ && !strip_merge_.recording() &&
         std::binary_search(guest_sync_pass_draws_last_frame_.begin(),
                            guest_sync_pass_draws_last_frame_.end(),
                            frame_draw_index_);
}

MTL::CommandBuffer* MetalCommandProcessor::CreateAccountedCommandBuffer(
    CommandBufferKind kind, uint64_t submission) {
  SCOPE_profile_cpu_f("gpu");
  MTL::CommandBuffer* command_buffer;
  {
    // Blocks once the queue's in-flight command buffers are all outstanding,
    // so this reads as GPU backpressure rather than allocation cost.
    GpuWaitTimer timer;
    command_buffer = command_queue_->commandBuffer();
  }
  if (!command_buffer) {
    return nullptr;
  }
#if XE_PLATFORM_IOS
  if (pass_observer_) {
    pass_observer_->AddCommandBuffer(command_buffer);
  }
#endif
  pending_completion_handlers_.fetch_add(1, std::memory_order_relaxed);
  command_buffer->addCompletedHandler(
      [this, kind, submission](MTL::CommandBuffer* completed) {
        OnCommandBufferCompleted(completed, kind);
        if (submission) {
          OnSubmissionCompleted(completed, submission);
        }
        // After the last access of the command processor.
        pending_completion_handlers_.fetch_sub(1, std::memory_order_release);
      });
  return command_buffer;
}

void MetalCommandProcessor::DiscardAccountedCommandBuffer(
    MTL::CommandBuffer* command_buffer) {
  if (command_buffer) {
    shared_memory_->hazards().Discard(command_buffer);
    pending_completion_handlers_.fetch_sub(1, std::memory_order_release);
#if XE_PLATFORM_IOS
    if (pass_observer_) {
      pass_observer_->DiscardCommandBuffer(command_buffer);
    }
#endif
  }
}

void MetalCommandProcessor::OnCommandBufferCompleted(
    MTL::CommandBuffer* command_buffer, CommandBufferKind kind) {
  MTL::CommandBufferStatus status = command_buffer->status();
  if (status != MTL::CommandBufferStatusCompleted) {
    LogCommandBufferFailure(command_buffer, status, kind);
  }
  double gpu_start = command_buffer->GPUStartTime();
  double gpu_end = command_buffer->GPUEndTime();
  if (gpu_end > gpu_start) {
    completed_gpu_time_ns_.fetch_add(uint64_t((gpu_end - gpu_start) * 1e9),
                                     std::memory_order_relaxed);
    // Union: only the part past the latest end already counted. Exact when
    // command buffers complete in the order they started; one that finishes
    // inside a still-running earlier one loses the earlier one's head.
    uint64_t start_ns = uint64_t(gpu_start * 1e9);
    uint64_t end_ns = uint64_t(gpu_end * 1e9);
    uint64_t counted_end_ns =
        gpu_timing.busy_end_ns.load(std::memory_order_relaxed);
    while (end_ns > counted_end_ns &&
           !gpu_timing.busy_end_ns.compare_exchange_weak(
               counted_end_ns, end_ns, std::memory_order_relaxed)) {
    }
    if (end_ns > counted_end_ns) {
      gpu_timing.busy_ns.fetch_add(end_ns - std::max(start_ns, counted_end_ns),
                                   std::memory_order_relaxed);
    }
  }
  gpu_time_command_buffers_.fetch_add(1, std::memory_order_relaxed);
}

void MetalCommandProcessor::OnSubmissionCompleted(
    MTL::CommandBuffer* command_buffer, uint64_t submission) {
  CompleteFences(submission,
                 command_buffer->status() == MTL::CommandBufferStatusCompleted);
  // For the adaptive early submit, before the submission counts as complete.
  double gpu_time =
      command_buffer->GPUEndTime() - command_buffer->GPUStartTime();
  size_t adaptive_slot = size_t(submission & (kAdaptiveRingSize - 1));
  adaptive_gpu_ns_[adaptive_slot].store(
      gpu_time > 0.0 ? uint64_t(gpu_time * 1e9) : 0, std::memory_order_relaxed);
  adaptive_gpu_submission_[adaptive_slot].store(submission,
                                                std::memory_order_release);
  std::lock_guard<std::mutex> lock(completion_mutex_);
  // Handlers of different command buffers may run in any order (one that fails
  // is finished at once, ahead of earlier ones still running), so the front
  // only moves over submissions that have all finished.
  completed_out_of_order_.insert(submission);
  uint64_t front = completed_command_buffers_.load(std::memory_order_relaxed);
  while (completed_out_of_order_.erase(front + 1)) {
    ++front;
  }
  completed_command_buffers_.store(front, std::memory_order_release);
  completion_cond_.notify_all();
}

void MetalCommandProcessor::LogCommandBufferFailure(
    MTL::CommandBuffer* command_buffer, MTL::CommandBufferStatus status,
    CommandBufferKind kind) {
  failed_command_buffers_.fetch_add(1, std::memory_order_relaxed);
  // A buffer aborted by the GPU (for example, work submitted from the
  // background) was silent before; its output is lost.
  NS::Error* error = command_buffer->error();
  // Work submitted from the background is refused by design, not a GPU fault,
  // so diagnostics don't count it.
  if (!(status == MTL::CommandBufferStatusError && error &&
        error->code() == MTL::CommandBufferErrorNotPermitted)) {
    // 255 represents a missing or unknown numeric error code.
    const uint64_t code = status == MTL::CommandBufferStatusError && error
                              ? uint64_t(error->code())
                              : 255;
    if (code == MTL::CommandBufferErrorAccessRevoked) {
      static_cast<MetalGraphicsSystem*>(graphics_system())
          ->NotifyAccessRevoked();
    }
    RecordGpuFailure(
        code < 255 ? uint32_t(code) : 255, uint32_t(kind),
        command_buffer->GPUEndTime() > command_buffer->GPUStartTime());
  }
  uint64_t kind_bit = status == MTL::CommandBufferStatusError && error
                          ? uint64_t(1) << (uint64_t(error->code()) & 31)
                          : uint64_t(1) << (32 + (uint64_t(status) & 31));
  if (logged_command_buffer_failures_.fetch_or(kind_bit,
                                               std::memory_order_relaxed) &
      kind_bit) {
    return;
  }
  // Metal's completion queue may have no pool of its own.
  ScopedAutoreleasePool autorelease_pool;
  NS::String* description = error ? error->localizedDescription() : nullptr;
  XELOGE(
      "MetalCommandProcessor: a command buffer finished with status {}, error "
      "{}: {}. Further failures of this kind are only counted.",
      uint32_t(status), error ? int64_t(error->code()) : int64_t(0),
      description ? description->utf8String() : "no description");
}

void MetalCommandProcessor::AwaitSubmissionCompletion(uint64_t submission) {
  // submission_current_ is committed once there's no command buffer open, and
  // the completed submission is a front over every earlier one.
  if (submission >= submission_current_ && current_command_buffer_) {
    EndCommandBuffer(CommandBufferKind::kSubmissionWait);
  }
  if (completed_command_buffers_.load(std::memory_order_acquire) >=
      submission) {
    return;
  }
  GpuWaitTimer timer;
  std::unique_lock<std::mutex> lock(completion_mutex_);
  completion_cond_.wait(lock, [this, submission]() {
    return completed_command_buffers_.load(std::memory_order_acquire) >=
           submission;
  });
}

void MetalCommandProcessor::CommitAndAwait(MTL::CommandBuffer* command_buffer) {
  command_buffer->commit();
  GpuWaitTimer timer;
  command_buffer->waitUntilCompleted();
}

void MetalCommandProcessor::AwaitAllQueueOperationsCompletion() {
  // Ending first, so a memexport draw that is still only recorded gets
  // submitted rather than waited past.
  EndCommandBuffer(CommandBufferKind::kSubmissionWait);
  AwaitSubmissionCompletion(submission_current_);
}

uint64_t MetalCommandProcessor::AwaitCompletedGpuTimeNs(
    uint64_t* command_buffers) {
  AwaitAllQueueOperationsCompletion();
  WaitForPendingCompletionHandlers();
  *command_buffers = gpu_time_command_buffers_.load(std::memory_order_acquire);
  return completed_gpu_time_ns_.load(std::memory_order_acquire);
}

// ============================================================================
// ZPD (occlusion query) backend overrides.
// ============================================================================

void MetalCommandProcessor::EnsureQueryResources() {
  if (zpd_mode_ == ZPDMode::kFake || zpd_visibility_pool_) {
    return;
  }
  zpd_visibility_pool_ =
      MetalZPDVisibilityPool::Create(device_, kQueryPoolCapacity);
  if (!zpd_visibility_pool_) {
    // CanOpenQuery gates on the pool, so OpenQuerySegment returns before
    // reaching the base class's own pool-readiness check that arms this. Left
    // unset, every report would resolve to zero samples - fully occluded -
    // instead of falling back to fake counts.
    zpd_force_fake_fallback_ = true;
  }
}

void MetalCommandProcessor::ShutdownQueryResources() {
  zpd_resolves_in_flight_.clear();
  zpd_active_query_.reset();
  zpd_visibility_pool_.reset();
}

bool MetalCommandProcessor::IsQueryPoolReady() const {
  return zpd_visibility_pool_ != nullptr;
}

bool MetalCommandProcessor::CanOpenQuery() const {
  // Metal visibility queries can only be enabled on a render encoder whose
  // descriptor had visibilityResultBuffer set before the encoder was created.
  return current_command_buffer_ != nullptr &&
         current_render_encoder_ != nullptr &&
         render_encoder_has_zpd_visibility_;
}

CommandProcessor::QueryOpenResult MetalCommandProcessor::OpenQuery(
    bool can_close_submission) {
  if (!IsQueryPoolReady()) {
    return QueryOpenResult::kFailed;
  }
  if (!CanOpenQuery()) {
    return QueryOpenResult::kDeferred;
  }

  if (!zpd_visibility_pool_->has_free_indices()) {
    PumpQueryResolves();
  }
  if (!zpd_visibility_pool_->has_free_indices()) {
    if (zpd_mode_ != ZPDMode::kStrict) {
      return QueryOpenResult::kPoolExhausted;
    }
    // Strict mode can't guess, so wait for the oldest slot. One held by the
    // submission being recorded is committed so it can retire, and the next
    // draw retries the segment.
    const uint64_t oldest = zpd_resolves_in_flight_.front().submission;
    if (oldest >= GetCurrentSubmission()) {
      if (can_close_submission) {
        EndCommandBuffer(CommandBufferKind::kSubmissionZpdQuery);
      }
      return QueryOpenResult::kDeferred;
    }
    if (cvars::occlusion_query_log) {
      XELOGI("ZPD: Stall awaiting submission={} completed_before={}", oldest,
             GetCompletedSubmission());
    }
    AwaitSubmissionCompletion(oldest);
    PumpQueryResolves();
  }

  zpd_active_query_ = zpd_visibility_pool_->Acquire();
  render_enc_.setVisibilityResultMode(
      MTL::VisibilityResultModeCounting,
      MetalZPDVisibilityPool::GetOffset(*zpd_active_query_));
  return QueryOpenResult::kOpened;
}

bool MetalCommandProcessor::CloseQuery(ReportHandle report_handle,
                                       const VIZQueryHandle& viz,
                                       uint64_t& out_submission) {
  if (!current_render_encoder_ || !render_encoder_has_zpd_visibility_ ||
      !zpd_active_query_) {
    return false;
  }

  // Disable at this segment's own offset. The offset passed alongside Disabled
  // is still touched by the pass, so a hardcoded 0 would zero pool slot 0 and
  // make whatever segment owns it resolve as fully occluded.
  render_enc_.setVisibilityResultMode(
      MTL::VisibilityResultModeDisabled,
      MetalZPDVisibilityPool::GetOffset(*zpd_active_query_));
  out_submission = GetCurrentSubmission();
  zpd_resolves_in_flight_.push_back({out_submission, *zpd_active_query_,
                                     GetZPDScaleArea(), report_handle, viz});
  zpd_active_query_.reset();
  return true;
}

void MetalCommandProcessor::PumpQueryResolves() {
  const uint64_t completed = GetCompletedSubmission();
  while (!zpd_resolves_in_flight_.empty() &&
         zpd_resolves_in_flight_.front().submission <= completed) {
    const MetalZPDResolve resolve = zpd_resolves_in_flight_.front();
    zpd_resolves_in_flight_.pop_front();
    const uint64_t raw_samples = zpd_visibility_pool_->Read(resolve.index);
    zpd_visibility_pool_->Release(resolve.index);
    if (resolve.report_handle != kInvalidReportHandle) {
      // Metal has no in-shader counter path, so only ZPass is ever counted.
      OnZPDQueryResolved(resolve.report_handle,
                         XenosZPDReport::FromNativeQuery(raw_samples),
                         resolve.scale_area);
    }
    if (resolve.viz.generation != kInvalidVIZGeneration) {
      OnVIZQueryResolved(resolve.viz.id, resolve.viz.generation,
                         raw_samples != 0);
    }
  }
}

bool MetalCommandProcessor::AwaitQueryResolve(ReportHandle report_handle,
                                              uint64_t wait_for_submission) {
  if (zpd_mode_ == ZPDMode::kFake) {
    return false;
  }

  PumpQueryResolves();

  const ZPDReport* report = FindZPDReport(report_handle);
  if (!report || !report->pending_segments) {
    return true;
  }
  if (wait_for_submission == 0) {
    return false;
  }

  // The segment may still be in the submission being recorded. No wait on the
  // compile threads: a counted draw already resolved its own shaders, and Metal
  // records concrete pipeline states, so a compile in flight for some other
  // draw has no bearing on committing this one.
  AwaitSubmissionCompletion(wait_for_submission);

  PumpQueryResolves();

  report = FindZPDReport(report_handle);
  return !report || !report->pending_segments;
}

bool MetalCommandProcessor::IssueDraw(xenos::PrimitiveType primitive_type,
                                      uint32_t index_count,
                                      IndexBufferInfo* index_buffer_info,
                                      bool major_mode_explicit) {
  SCOPE_profile_cpu_f("gpu");
  const RegisterFile& regs = *register_file_;

  // Retiring submissions can evict textures and reset all bindings.
  // Do this before draw or copy preparation. EnsureCommandBuffer may be
  // called again after RequestTextures and before the draw binds them.
  ProcessCompletedSubmissions();

  // What is kept from draw to draw goes by the count of the changes.
  if (TakeRegistersWrittenByCpu()) {
    OnRegistersReplaced();
  }

  // VIZ surveys aren't measured on Metal yet, so every ID stays visible.
  OnVIZSurveyDraw(false);

  // A CPU read arrived before the submission of the resolve it reads.
  if (resolve_submit_wanted_.load(std::memory_order_relaxed)) {
    SubmitWantedResolve();
  }
  // Guest indices (or adaptive tessellation factors in their place) are read
  // on this thread: by the primitive processor, the draw extent estimator and
  // the tessellation factor copy.
  if (index_buffer_info) {
    AwaitGpuWritesTo(index_buffer_info->guest_base,
                     uint32_t(index_buffer_info->length));
  }

  // Check for copy mode
  xenos::EdramMode edram_mode = regs.Get<reg::RB_MODECONTROL>().edram_mode;
  if (edram_mode == xenos::EdramMode::kCopy) {
    if (draw_util::IsVIZSurveyDraw(regs)) {
      return true;
    }
    return IssueCopy();
  }
  // A pass kept open for resolves only ends before anything draws, with the
  // resolve work left to its end.
  if (render_target_cache_->pass_takes_only_resolves()) {
    EndRenderEncoder();
  }
  scene_upscale_.OnDraw(regs, primitive_type, index_count,
                        active_vertex_shader());

  // The tessellation prep dispatch reads the indices (edge factors if adaptive)
  // ahead of the open command buffer. If that one writes them, commit it, so
  // this draw's dispatch and those of the draws after it can run ahead of the
  // next one, instead of each ending the render pass.
  if (index_buffer_info && current_command_buffer_ &&
      draw_util::IsTessellated(regs) &&
      OpenCommandBufferWritesMemory(index_buffer_info->guest_base & 0x1FFFFFFF,
                                    uint32_t(index_buffer_info->length))) {
    EndCommandBuffer();
  }

  auto* vertex_shader = static_cast<MetalShader*>(active_vertex_shader());
  if (!vertex_shader) {
    XELOGW("IssueDraw: No vertex shader");
    return false;
  }
  if (!vertex_shader->is_ucode_analyzed()) {
    vertex_shader->AnalyzeUcode(ucode_disasm_buffer_);
  }
  scene_upscale_.OnVertexShader(*vertex_shader);
  bool memexport_used_vertex = vertex_shader->memexport_eM_written() != 0;

  // Pixel shader analysis.
  bool primitive_polygonal = draw_util::IsPrimitivePolygonal(regs);
  bool is_rasterization_done =
      draw_util::IsRasterizationPotentiallyDone(regs, primitive_polygonal);
  MetalShader* pixel_shader = nullptr;
  if (is_rasterization_done) {
    if (edram_mode == xenos::EdramMode::kColorDepth) {
      pixel_shader = static_cast<MetalShader*>(active_pixel_shader());
      if (pixel_shader) {
        if (!pixel_shader->is_ucode_analyzed()) {
          pixel_shader->AnalyzeUcode(ucode_disasm_buffer_);
        }
        if (!draw_util::IsPixelShaderNeededWithRasterization(*pixel_shader,
                                                             regs)) {
          pixel_shader = nullptr;
        }
      }
    }
  } else {
    if (!memexport_used_vertex) {
      return true;
    }
  }
  TrackFloatConstants(vertex_shader);
  if (pixel_shader) {
    TrackFloatConstants(pixel_shader);
  }
  bool memexport_used_pixel =
      pixel_shader && (pixel_shader->memexport_eM_written() != 0);
  bool memexport_used = memexport_used_vertex || memexport_used_pixel;
  // Tessellation moves the guest's vertex shader out of the vertex stage, which
  // the barriers between memory exports name.
  const bool pure_memexport = !is_rasterization_done && !index_buffer_info &&
                              !draw_util::IsTessellated(regs);
  if (!GatherDrawMemory(*vertex_shader, pixel_shader, index_count,
                        pure_memexport)) {
    return false;
  }
  OrderDrawInPass(index_buffer_info);
  PrimitiveProcessor::ProcessingResult primitive_processing_result;
  // Converted indices are tagged with the current frame, which must be open.
  if (!EnsureCommandBuffer()) {
    return true;
  }
  if (!primitive_processor_->Process(primitive_processing_result)) {
    XELOGE("IssueDraw: primitive processing failed");
    return false;
  }
  if (!primitive_processing_result.host_draw_vertex_count) {
    return true;
  }
  pipeline_cache_->UpdateDrawExactness(*vertex_shader,
                                       primitive_processing_result);
  const Shader::HostVertexShaderType host_vertex_shader_type =
      primitive_processing_result.host_vertex_shader_type;
  const bool is_tessellated = primitive_processing_result.IsTessellated();

  draw_vertex_shader_ = vertex_shader;
  draw_vertex_bottom_.reset();
  // A rectangle, a quad of four vertices or two triangles that may form one, or
  // a single triangle (draw_coverage.h).
  const uint32_t quad_vertices = QuadVertexCount(primitive_type);
  const uint32_t initiator_indices =
      regs.Get<reg::VGT_DRAW_INITIATOR>().num_indices;
  const bool may_be_quad =
      is_rasterization_done && !memexport_used && quad_vertices &&
      (primitive_type == xenos::PrimitiveType::kRectangleList ||
       initiator_indices == quad_vertices ||
       (primitive_type == xenos::PrimitiveType::kTriangleList &&
        initiator_indices == 3)) &&
      !is_tessellated;

  if (strip_merge_.recording()) {
    strip_merge_.CheckDraw({.vertex_shader = vertex_shader,
                            .pixel_shader = pixel_shader,
                            .is_rasterization_done = is_rasterization_done,
                            .memexport = memexport_used,
                            .tessellated = is_tessellated,
                            .counted_by_query = IsDrawCountedByQuery()});
  }

  const DrawStateKey state_key = {
      .state_register_changes = state_register_changes_,
      .render_encoder_state_changes = render_encoder_state_changes_,
      .ownership_changes = render_target_cache_->ownership_changes(),
      .frame = frame_current_,
      .vertex_shader = vertex_shader,
      .pixel_shader = pixel_shader,
      .draw_initiator = regs[XE_GPU_REG_VGT_DRAW_INITIATOR] & 0xFFFF,
      .host_vertex_shader_type = host_vertex_shader_type,
      .host_primitive_type = primitive_processing_result.host_primitive_type,
      .index_buffer_type = primitive_processing_result.index_buffer_type,
      .window_scissor_tl = regs[XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL],
      .window_scissor_br = regs[XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR],
      .strip_merge_role = strip_merge_.draw_role(),
  };
  // The pass of a report still waiting for its segment may have to be begun
  // again to count it.
  const bool zpd_segment_pending =
      zpd_mode_ != ZPDMode::kFake &&
      zpd_current_report_.handle != kInvalidReportHandle &&
      active_segment_.segment_pending_begin;
  // Whether the render targets, the pass, the shaders and the stand-in policy
  // are those the draw before left.
  const bool same_state = last_draw_.valid && current_render_encoder_ &&
                          last_draw_.state_key == state_key && !may_be_quad &&
                          !zpd_segment_pending;
  if (!same_state) {
    last_draw_ = {};
  }
  uint32_t normalized_color_mask = last_draw_.normalized_color_mask;
  reg::RB_DEPTHCONTROL normalized_depth_control =
      last_draw_.normalized_depth_control;
  bool depth_stencil_written = false;
  // What the passes beginning with the draw are known by.
  const uint64_t draw_key =
      vertex_shader->ucode_data_hash() * 31 +
      (pixel_shader ? pixel_shader->ucode_data_hash() : 0) + 1;

  if (!same_state) {
    draw_stand_in_wait_reason_ = nullptr;
    draw_skip_until_ready_ = false;
    draw_window_offset_tiles_ = 0;
    normalized_depth_control = draw_util::GetNormalizedDepthControl(regs);
    normalized_color_mask =
        pixel_shader ? draw_util::GetNormalizedColorMask(regs, *pixel_shader)
                     : 0;
    depth_stencil_written = RenderTargetCache::DoesDepthControlWrite(
        normalized_depth_control, regs.Get<reg::RB_STENCILREFMASK>(),
        regs.Get<reg::RB_STENCILREFMASK>(XE_GPU_REG_RB_STENCILREFMASK_BF));
    // Put the window offset into the EDRAM bases when possible. The strips of
    // a merged session are drawn in their bands of one render target.
    if (!strip_merge_.NeedsStripBands()) {
      draw_window_offset_tiles_ = render_target_cache_->GetWindowOffsetTiles(
          regs, normalized_depth_control, normalized_color_mask,
          frame_current_);
    }
    // A draw that writes no color, depth or stencil, exports nothing to
    // memory and is counted by no query has no effect; issuing it would only
    // move the ownership of the EDRAM tiles its surface covers.
    if (is_rasterization_done && !memexport_used && !normalized_color_mask &&
        !draw_util::IsVIZSurveyDraw(regs) && !IsDrawCountedByQuery() &&
        !depth_stencil_written) {
      // Drawn, it would have been a draw of the open pass that is not a pure
      // vertex memexport draw: the next export read in that pass then ends
      // it instead of chaining behind a vertex stage memory barrier. Keep
      // that, or every memexport draw of the frame chains in one pass.
      if (current_render_encoder_) {
        pass_memory_.only_pure_memexports = false;
      }
      return true;
    }
    MetalRenderTargetCache::DrawInfo draw_info;
    draw_info.may_be_quad = may_be_quad;
    draw_info.has_pixel_shader = pixel_shader != nullptr;
    draw_info.pixel_shader_kills = pixel_shader && pixel_shader->kills_pixels();
    draw_info.window_offset_in_edram = draw_window_offset_tiles_ != 0;
    render_target_cache_->SetDrawInfo(draw_info);
    render_target_cache_->SetDepthClearRetargetCandidate(
        may_be_quad && primitive_type == xenos::PrimitiveType::kRectangleList &&
        !pixel_shader && !strip_merge_.draw_plan().band_count &&
        !draw_util::IsVIZSurveyDraw(regs));
    if (!render_target_cache_->Update(
            is_rasterization_done, normalized_depth_control,
            normalized_color_mask, *vertex_shader, draw_window_offset_tiles_)) {
      XELOGE(
          "MetalCommandProcessor::IssueDraw - RenderTargetCache::Update "
          "failed");
      return false;
    }
    render_target_cache_->KeepUsedRenderTargets(normalized_depth_control,
                                                normalized_color_mask);
  }
  // The render targets may not be possible to merge: only the first strip's own
  // rows are drawn then, the later strips draw theirs.
  strip_merge_.TakeBackFailedDraw();
  scene_upscale_.OnTargets(regs, normalized_color_mask);

  if (!same_state) {
    if (render_target_cache_->is_draw_left_out()) {
      return true;
    }
    // A stand-in (the placeholder, or skipping the draw) only suits a pass
    // redrawn every frame. A one-off render to a texture or generated data in
    // a small render target waits for its real pipeline, as on D3D12 and
    // Vulkan. Metal has no storage warm-up to wait out.
    draw_stand_in_wait_reason_ =
        render_target_cache_->GetPipelineStandInWaitReason(
            frame_current_, *vertex_shader, pixel_shader, memexport_used_vertex,
            memexport_used_pixel, false);
    // What a stand-in may leave behind is missing color in a pass redrawn
    // every frame, nothing else. A draw whose pixel shader decides which
    // samples get depth or stencil (kill, alpha test, alpha to coverage, depth
    // output) leaves more: the placeholder has no pixel shader and would write
    // depth and stencil the draw doesn't, rejecting later draws and staying in
    // what the game keeps. Skipping it writes nothing at all, as for a draw
    // whose vertex shader is pending, so it is skipped instead of waited for
    // unless something else makes it wait.
    if (!draw_stand_in_wait_reason_) {
      const auto color_control = regs.Get<reg::RB_COLORCONTROL>();
      reg::RB_STENCILREFMASK any_stencil_mask{};
      any_stencil_mask.stencilwritemask = 0xFF;
      if (pixel_shader &&
          RenderTargetCache::DoesDepthControlWrite(
              normalized_depth_control, any_stencil_mask, any_stencil_mask) &&
          (pixel_shader->kills_pixels() || pixel_shader->writes_depth() ||
           color_control.alpha_to_mask_enable ||
           (color_control.alpha_test_enable &&
            color_control.alpha_func != xenos::CompareFunction::kAlways))) {
        draw_skip_until_ready_ = true;
      }
    }

    // End a pass the draw can't continue before anything of the draw is taken
    // from the submission, which can still be committed here. One begun before
    // the visibility buffer existed can never count a report's draws.
    if (current_render_encoder_ && zpd_segment_pending &&
        !render_encoder_has_zpd_visibility_) {
      EnsureQueryResources();
      if (IsQueryPoolReady()) {
        EndRenderEncoder();
      }
    }
    draw_scissor_ = {};
    if (is_rasterization_done) {
      draw_util::GetScissor(regs, draw_scissor_, true,
                            draw_window_offset_tiles_ != 0);
    }
    if (current_render_encoder_ &&
        render_target_cache_->NeedsNewPass(GetDrawScissorBottom(), [this]() {
          return GetDrawVertexBottom();
        })) {
      EndRenderEncoder();
    }
    if (!current_render_encoder_) {
      render_target_cache_->BindLearnedTargets(draw_key);
    }
    CommitBetweenRenderPasses();
    if (!EnsureCommandBuffer()) {
      return true;
    }
  }
  // The shaders of a draw in the same state are translated for it already.
  MetalShader::MetalTranslation* vertex_translation =
      last_draw_.vertex_translation;
  MetalShader::MetalTranslation* pixel_translation =
      last_draw_.pixel_translation;
  // Memory exports are guest-visible writes. A pending generic pipeline,
  // including after a profile guard miss, must never skip the export draw.
  // Counted draws also require the guest's exact kills and alpha test.
  bool exact_shaders_required = ExactShadersRequired(memexport_used);
  uint64_t inline_work_start =
      BeginInlinePipelineWork(draw_stand_in_wait_reason_);
  using ShaderStatus = MetalPipelineCache::ShaderCompileStatus;
  using PipelineStatus = MetalPipelineCache::PipelineCompileStatus;
  // Asked once something the draw needs isn't ready.
  bool one_off_pass_checked = false;
  auto waits_in_one_off_pass = [&]() {
    if (!exact_shaders_required && !one_off_pass_checked &&
        cvars::async_shader_compilation) {
      one_off_pass_checked = true;
      draw_stand_in_wait_reason_ = GetOneOffPassWaitReason(
          *render_target_cache_, frame_current_, normalized_depth_control,
          normalized_color_mask);
      if (draw_stand_in_wait_reason_) {
        exact_shaders_required = true;
        inline_work_start = BeginInlinePipelineWork(draw_stand_in_wait_reason_);
      }
    }
    return exact_shaders_required;
  };
  auto get_translation =
      [&](MetalShader& shader, uint64_t modification, bool allow_async,
          ShaderStatus& status,
          const std::shared_ptr<const Shader::Specialization>& specialization) {
        MetalShader::MetalTranslation* translation =
            pipeline_cache_->GetOrCreateHostTranslation(
                shader, modification, allow_async && !exact_shaders_required,
                &status, specialization, false);
        if (status == ShaderStatus::kNotQueued ||
            status == ShaderStatus::kPending) {
          translation = pipeline_cache_->GetOrCreateHostTranslation(
              shader, modification, allow_async && !waits_in_one_off_pass(),
              &status, specialization);
        }
        return translation;
      };
  ShaderStatus vertex_status = ShaderStatus::kReady;
  ShaderStatus pixel_status = ShaderStatus::kReady;
  SpirvShaderTranslator::Modification vertex_shader_modification(0);
  // A memory export format profile is speculative. If the compiler rejects
  // the specialized translation, or its pipeline fails to link, use the
  // generic translation, which always exists, rather than failing this draw
  // on every frame for the rest of the session or handing it to a
  // placeholder that cannot export.
  auto use_generic_vertex_translation = [&]() {
    if (!vertex_shader_modification.vertex.memexport_format_specialized) {
      return false;
    }
    vertex_shader_modification.vertex.memexport_format_specialized = 0;
    vertex_shader_modification.vertex.memexport_format_slot = 0;
    vertex_translation = pipeline_cache_->GetOrCreateHostTranslation(
        *vertex_shader, vertex_shader_modification.value,
        /*allow_async=*/false, &vertex_status);
    return vertex_status == ShaderStatus::kReady;
  };
  if (!same_state) {
    SpirvShaderTranslator::Modification pixel_shader_modification(0);
    std::shared_ptr<const Shader::Specialization> vertex_specialization;
    uint32_t ps_param_gen_pos = UINT32_MAX;
    uint32_t interpolator_mask = 0;
    if (pixel_shader) {
      interpolator_mask =
          vertex_shader->writes_interpolators() &
          pixel_shader->GetInterpolatorInputMask(
              regs.Get<reg::SQ_PROGRAM_CNTL>(),
              regs.Get<reg::SQ_CONTEXT_MISC>(), ps_param_gen_pos);
    }
    vertex_shader_modification =
        pipeline_cache_->GetCurrentSpirvVertexShaderModification(
            *vertex_shader, host_vertex_shader_type, interpolator_mask,
            ps_param_gen_pos != UINT32_MAX);
    uint32_t color_targets_written = 0;
    if (pixel_shader) {
      pixel_shader_modification =
          pipeline_cache_->GetCurrentSpirvPixelShaderModification(
              *pixel_shader, interpolator_mask, ps_param_gen_pos,
              normalized_depth_control, normalized_color_mask,
              color_targets_written);
    } else if (!is_tessellated) {
      // Specialize eligible streams only on non-tessellated export-only draws.
      // Tessellation uses a separate compilation path without profile retry.
      // Excluding pixel shaders also guarantees the synchronous pipeline
      // fallback has no pending pixel translation to consume.
      const uint32_t slot = memexport_format_profile::SelectSlot(
          pipeline_cache_->memexport_format_profiles(), vertex_shader, regs,
          vertex_specialization);
      vertex_shader_modification.vertex.memexport_format_specialized =
          slot != 0;
      vertex_shader_modification.vertex.memexport_format_slot = slot;
    }
    if (pixel_shader) {
      auto translate_pixel_shader = [&]() {
        pixel_translation =
            get_translation(*pixel_shader, pixel_shader_modification.value,
                            true, pixel_status, {});
      };
      translate_pixel_shader();
      // Only spirv2air reads render targets. If it can't translate the shader,
      // blend the targets with fixed-function blending (gamma in gamma space)
      // rather than dropping the draw.
      if (pixel_status == ShaderStatus::kFailed &&
          pixel_shader_modification.pixel.host_render_target_feedback) {
        pixel_shader_modification.pixel.host_render_target_feedback = 0;
        pixel_shader_modification.pixel.color_targets_used =
            color_targets_written;
        translate_pixel_shader();
      }
      if (pixel_status == ShaderStatus::kFailed) {
        return false;
      }
    }
    vertex_translation = get_translation(
        *vertex_shader, vertex_shader_modification.value,
        cvars::async_shader_skip_draws, vertex_status, vertex_specialization);
    // Nothing can stand in for the vertex/domain shader, so its draws wait.
    if (vertex_status == ShaderStatus::kPending) {
      pipeline_cache_->NoteInexactDraw(
          MetalPipelineCache::InexactDraw::kSkippedForShader,
          vertex_translation, pixel_translation);
      return true;
    }
    if (vertex_status != ShaderStatus::kReady &&
        !use_generic_vertex_translation()) {
      return false;
    }
  }

  MTL::RenderPipelineState* pipeline = nullptr;
  PipelineStatus pipeline_status = PipelineStatus::kReady;
  auto get_pipeline = [&](bool always_await) {
    pipeline = pipeline_cache_->GetOrCreatePipelineState(
        vertex_translation, pixel_translation, regs, &pipeline_status);
    if (!pipeline && pipeline_status == PipelineStatus::kPending &&
        render_target_cache_->UnbindUnusedTargets()) {
      // It may be built without the render targets only later draws need.
      EndRenderEncoder();
      pipeline = pipeline_cache_->GetOrCreatePipelineState(
          vertex_translation, pixel_translation, regs, &pipeline_status);
    }
    if (!pipeline && pipeline_status == PipelineStatus::kPending &&
        (always_await || waits_in_one_off_pass())) {
      pipeline_cache_->AwaitPendingPipeline();
      pipeline = pipeline_cache_->GetOrCreatePipelineState(
          vertex_translation, pixel_translation, regs, &pipeline_status);
    }
  };
  if (pixel_status == ShaderStatus::kReady) {
    get_pipeline(false);
    if (!pipeline && use_generic_vertex_translation()) {
      get_pipeline(true);
    }
  }
  const MetalRenderTargetCache::RenderPassTextures* const textures_to_learn =
      same_state ? nullptr : render_target_cache_->GetTexturesToLearn();
  if (textures_to_learn &&
      (!pipeline ||
       !pipeline_cache_->BuildPipelineForPass(
           vertex_translation, pixel_translation, regs, *textures_to_learn))) {
    render_target_cache_->KeepLearning();
  }
  bool bound_placeholder = false;
  if (!pipeline) {
    if (vertex_status != ShaderStatus::kReady ||
        (pixel_status == ShaderStatus::kReady &&
         pipeline_status != PipelineStatus::kPending)) {
      return false;
    }
    if (!exact_shaders_required && !draw_skip_until_ready_) {
      pipeline = pipeline_cache_->GetOrCreatePipelineState(
          vertex_translation, nullptr, regs, &pipeline_status);
    }
    if (!pipeline) {
      pipeline_cache_->NoteInexactDraw(
          MetalPipelineCache::InexactDraw::kSkippedForPipeline,
          vertex_translation, pixel_translation);
      return true;
    }
    bound_placeholder = true;
    pipeline_cache_->NoteInexactDraw(
        MetalPipelineCache::InexactDraw::kPlaceholder, vertex_translation,
        pixel_translation);
  }
  EndInlinePipelineWork(inline_work_start, *render_target_cache_,
                        draw_stand_in_wait_reason_, *vertex_shader,
                        pixel_shader);
  // The placeholder has no fragment function, so the pixel stage's resources
  // must not be bound to it.
  MetalShader* bind_pixel_shader = bound_placeholder ? nullptr : pixel_shader;

  // A placeholder samples none of the pixel shader's textures, and their
  // binding list may still be being filled.
  uint32_t used_texture_mask =
      vertex_shader->GetUsedTextureMaskAfterTranslation();
  if (bind_pixel_shader) {
    used_texture_mask |=
        bind_pixel_shader->GetUsedTextureMaskAfterTranslation();
  }
  if (texture_cache_->AnyUsedTextureRequestWorkPending(used_texture_mask)) {
    // Loads go into the command buffer of the draw.
    if (!EnsureCommandBuffer()) {
      return true;
    }
    texture_cache_->RequestTextures(used_texture_mask);
  }
  if (used_texture_mask && resolve_writes_.MayReadRefresh()) {
    texture_cache_->ActiveTexturesOverlap(
        used_texture_mask, [this](uint32_t a, uint32_t n) {
          resolve_writes_.TextureRead(a, n);
          return !resolve_writes_.MayReadRefresh();
        });
  }
  // Textures refreshed by the pass's tile resolves get their texels when it
  // ends: a draw sampling them, or other memory the resolves wrote, begins a
  // new one.
  if (!render_target_cache_->pass_resolve_writes().empty() &&
      texture_cache_->ActiveTexturesOverlap(
          used_texture_mask, [this](uint32_t start, uint32_t length) {
            return render_target_cache_->PassResolvesWrite(start, length);
          })) {
    EndRenderEncoder();
  }
  texture_cache_->Load3DAs2DViews(*vertex_shader, bind_pixel_shader);

  if (!RequestDrawMemory()) {
    return false;
  }
  DrawIndexBuffer draw_index_buffer;
  if (!ResolveDrawIndexBuffer(primitive_processing_result, draw_index_buffer)) {
    return false;
  }
  NativeTessellationDraw native_tess;
  if (is_tessellated) {
    if (!PrepareNativeTessellationDraw(primitive_processing_result,
                                       draw_index_buffer, regs, native_tess)) {
      return false;
    }
    if (!native_tess.patch_count) {
      return true;
    }
  }
  // Still in the pass the last draw left, with the state it set: nothing above
  // ended it.
  const bool same_pass = same_state && current_render_encoder_ &&
                         render_encoder_state_changes_ ==
                             last_draw_.state_key.render_encoder_state_changes;
  if (!same_pass) {
    // Whether the draw is drawn with its own shaders, so that it overwrites
    // what it covers.
    const bool draw_as_translated = !bound_placeholder;
    if (!current_render_encoder_ &&
        !BeginRenderPass(draw_key, draw_as_translated)) {
      XELOGE("IssueDraw: failed to begin a render encoder");
      return false;
    }
    EncodePassHead(draw_as_translated);
  }

  // Nothing is drawn at a resolution scale, and Metal has no in-shader counter
  // path, so a segment never counts Total.
  UpdateQuerySegment(1, false,
                     // Like a survey, a recovered strip's draw isn't counted by
                     // the report: the merged first strip's draw into its band
                     // was.
                     draw_util::IsVIZSurveyDraw(regs) ||
                         strip_merge_.DrawCountedInFirstStrip());

  render_enc_.setRenderPipelineState(pipeline);

  UpdateDrawSystemConstants(primitive_processing_result, used_texture_mask);
  if (!same_pass) {
    draw_util::ViewportInfo viewport_info;
    ComputeDrawViewportInfo(regs, pixel_shader, normalized_depth_control,
                            viewport_info);
    ApplyViewportAndScissor(viewport_info);
    ApplyRasterizerState(primitive_polygonal);
    ApplyDepthStencilState(primitive_polygonal, normalized_depth_control);
    UpdateStateSystemConstants(primitive_processing_result, primitive_polygonal,
                               viewport_info);
  }

  if (packed_jitter_ != scene_upscale_.draw_jitter()) {
    packed_jitter_ = scene_upscale_.draw_jitter();
    ++float_constant_changes_[0];
  }
  auto float_constants = [&](const MetalShader* shader, uint32_t stage) {
    return MetalArgumentBinder::ConstantBlock{
        &regs.values[stage ? XE_GPU_REG_SHADER_CONSTANT_256_X
                           : XE_GPU_REG_SHADER_CONSTANT_000_X],
        shader ? shader->constant_register_map().float_count * 16 : 0,
        float_constant_changes_[stage], shader};
  };
  MetalArgumentBinder::Constants constants;
  constants[MetalArgumentBinder::kSystemConstants] = {
      &spirv_system_constants_, uint32_t(sizeof(spirv_system_constants_)),
      system_constants_version_};
  MetalArgumentBinder::ConstantBlock& float_vertex =
      constants[MetalArgumentBinder::kFloatConstantsVertex];
  float_vertex = float_constants(vertex_shader, 0);
  if (packed_jitter_) {
    // The jitter goes into the packed constants, not into the registers.
    if (jittered_float_constant_changes_ != float_constant_changes_[0]) {
      jittered_float_constant_changes_ = float_constant_changes_[0];
      MetalArgumentBinder::PackFloatConstants(float_vertex,
                                              jittered_float_constants_.data());
      scene_upscale_.JitterPackedCamera(
          *vertex_shader, regs,
          reinterpret_cast<float*>(jittered_float_constants_.data()),
          jittered_float_constants_.size(), packed_jitter_);
    }
    float_vertex.data = jittered_float_constants_.data();
    float_vertex.packed_for = nullptr;
  }
  // The placeholder binds no pixel stage, so it declares no float constants.
  constants[MetalArgumentBinder::kFloatConstantsPixel] =
      float_constants(bind_pixel_shader, 1);
  constants[MetalArgumentBinder::kBoolLoopConstants] = {
      &regs.values[XE_GPU_REG_SHADER_CONSTANT_BOOL_000_031],
      uint32_t(kBoolLoopConstantsSize), bool_loop_constant_changes_};
  constants[MetalArgumentBinder::kFetchConstants] = {
      &regs.values[XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0],
      uint32_t(kFetchConstantsSize), fetch_constant_changes_};
  if (!argument_binder_.Bind(vertex_shader, bind_pixel_shader, constants,
                             memexport_used, same_pass)) {
    return false;
  }

  NoteDrawInPass(primitive_processing_result);

  // Resume a ZPD segment waiting on a render encoder so this draw is counted.
  OpenQuerySegment(false);

  if (is_tessellated) {
    render_enc_.setVertexBuffer(native_tess.cp_buffer, native_tess.cp_offset,
                                kSpirv2airControlPointBufferIndex);
    UseRenderEncoderResource(native_tess.cp_buffer, MTL::ResourceUsageRead,
                             MTL::RenderStageVertex);
    render_enc_.setTessellationFactorBuffer(native_tess.factor_buffer,
                                            native_tess.factor_offset, 0);
    UseRenderEncoderResource(native_tess.factor_buffer, MTL::ResourceUsageRead,
                             MTL::RenderStageVertex);
    DrawStripMergeBands([&]() {
      render_enc_.drawPatches(NS::UInteger(native_tess.cp_per_patch),
                              NS::UInteger(0),
                              NS::UInteger(native_tess.patch_count),
                              NS::UInteger(1), NS::UInteger(0));
    });
  } else {
    if (draw_index_buffer.buffer) {
      UseRenderEncoderResource(draw_index_buffer.buffer, MTL::ResourceUsageRead,
                               MTL::RenderStageVertex);
    }
    const uint32_t point_count =
        primitive_processing_result.guest_draw_vertex_count;
    if (draw_memory_.unordered_vertices < point_count &&
        host_vertex_shader_type ==
            Shader::HostVertexShaderType::kPointListAsTriangleStrip) {
      // Points moving memory over itself: each has to fetch before a later one
      // exports there.
      // Four vertices and a restart index, none after the last point.
      constexpr uint32_t kPointIndices = 5;
      const uint32_t index_size =
          draw_index_buffer.index_type == MTL::IndexTypeUInt16
              ? sizeof(uint16_t)
              : sizeof(uint32_t);
      for (uint32_t point = 0; point < point_count;
           point += draw_memory_.unordered_vertices) {
        if (point) {
          render_enc_.memoryBarrier(MTL::BarrierScopeBuffers,
                                    MTL::RenderStageVertex,
                                    MTL::RenderStageVertex);
        }
        render_enc_.drawIndexedPrimitives(
            draw_index_buffer.primitive_type,
            NS::UInteger(std::min(
                draw_memory_.unordered_vertices * kPointIndices,
                draw_index_buffer.index_count - point * kPointIndices)),
            draw_index_buffer.index_type, draw_index_buffer.buffer,
            NS::UInteger(draw_index_buffer.offset +
                         uint64_t(point) * kPointIndices * index_size),
            NS::UInteger(1), NS::Integer(0), NS::UInteger(0));
      }
    } else {
      DrawStripMergeBands([&]() {
        if (draw_index_buffer.buffer) {
          render_enc_.drawIndexedPrimitives(
              draw_index_buffer.primitive_type,
              NS::UInteger(draw_index_buffer.index_count),
              draw_index_buffer.index_type, draw_index_buffer.buffer,
              NS::UInteger(draw_index_buffer.offset), NS::UInteger(1),
              NS::Integer(0), NS::UInteger(0));
        } else {
          render_enc_.drawPrimitives(
              draw_index_buffer.primitive_type, NS::UInteger(0),
              NS::UInteger(draw_index_buffer.index_count), NS::UInteger(1),
              NS::UInteger(0));
        }
      });
    }
  }
#if XE_PLATFORM_IOS
  if (pass_observer_) {
    pass_observer_->Draw(primitive_processing_result.host_draw_vertex_count);
  }
#endif

  if (memexport_used) {
    NoteMemexportRangesWritten();
  }
  render_target_cache_->NoteDrawWrites(index_count, same_pass);
  ++frame_draw_index_;
  // Remember the draw for the next one unless the work skipped for that one
  // would depend on more than the key:
  // - Tiles taken from other render targets.
  // - Memory exports and tessellation, prepared for each draw.
  // - Clear quads, and draws without clipping, whose extent is read from their
  //   vertices.
  // - Draws writing nothing, which may be dropped depending on the queries.
  // And a draw that took tiles or began a pass is not the last to do so if the
  // next one has to again.
  if (!same_state) {
    last_draw_ = {state_key, normalized_color_mask, normalized_depth_control,
                  vertex_translation, pixel_translation};
    last_draw_.valid =
        !bound_placeholder && render_target_cache_->IsLastUpdateRepeatable() &&
        is_rasterization_done && !memexport_used && !may_be_quad &&
        !is_tessellated && !regs.Get<reg::PA_CL_CLIP_CNTL>().clip_disable &&
        (normalized_color_mask || depth_stencil_written) &&
        state_key.strip_merge_role == strip_merge_.draw_role() &&
        state_key.render_encoder_state_changes ==
            render_encoder_state_changes_ &&
        state_key.ownership_changes ==
            render_target_cache_->ownership_changes();
  }
  // The encode thread starts on this draw while the next one is prepared.
  render_enc_.queue().Publish();
  return true;
}

bool MetalCommandProcessor::RequestDrawMemory() {
  SCOPE_profile_cpu_f("gpu");
  bool requested = true;
  for (size_t i = 0; i < draw_memory_.vertex_read_count; ++i) {
    const MemoryRange& range = draw_memory_.reads[i];
    requested &= shared_memory_->RequestRangeForGpuRead(
        range.start, range.end - range.start);
  }
  for (const draw_util::MemExportRange& range : draw_memory_.exports) {
    requested &= shared_memory_->RequestRange(range.base_address_dwords << 2,
                                              range.size_bytes);
  }
  if (!requested) {
    XELOGE("Metal: Failed to request the vertex buffers or exports of a draw");
  }
  return requested;
}

void MetalCommandProcessor::ComputeDrawViewportInfo(
    const RegisterFile& regs, const Shader* pixel_shader,
    reg::RB_DEPTHCONTROL normalized_depth_control,
    draw_util::ViewportInfo& viewport_info_out) {
  constexpr uint32_t kViewportBoundsMax = 32767;
  bool convert_z_to_float24 = ::cvars::depth_float24_convert_in_pixel_shader;
  draw_util::GetViewportInfoArgs gviargs{};
  gviargs.Setup(1, 1, texture_cache_->draw_resolution_scale_x_divisor(),
                texture_cache_->draw_resolution_scale_y_divisor(), true,
                kViewportBoundsMax, kViewportBoundsMax, false,
                normalized_depth_control, convert_z_to_float24, true,
                pixel_shader && pixel_shader->writes_depth(), true);
  gviargs.SetupRegisterValues(regs, draw_window_offset_tiles_ != 0);
  if (gviargs == previous_viewport_info_args_) {
    viewport_info_out = previous_viewport_info_;
  } else {
    draw_util::GetHostViewportInfo(&gviargs, viewport_info_out);
    previous_viewport_info_args_ = gviargs;
    previous_viewport_info_ = viewport_info_out;
  }
}

uint32_t MetalCommandProcessor::GetDrawScissorBottom() const {
  const uint32_t bottom = draw_scissor_.offset[1] + draw_scissor_.extent[1];
  // Clears often leave the scissor open to 8192 rows, and the render area
  // would be the whole render target, as tall as the EDRAM.
  return std::min(
      bottom,
      xe::round_up(
          std::min(bottom, render_target_cache_->last_update_height_used()),
          uint32_t(xenos::kEdramTileHeightSamples)));
}

uint32_t MetalCommandProcessor::GetDrawVertexBottom() {
  if (!draw_vertex_bottom_) {
    draw_vertex_bottom_ = UINT32_MAX;
    if (draw_vertex_shader_ && !strip_merge_.NeedsStripBands()) {
      draw_vertex_bottom_ = render_target_cache_->GetDrawVertexBottom(
          *draw_vertex_shader_, draw_window_offset_tiles_ != 0);
    }
  }
  return *draw_vertex_bottom_;
}

void MetalCommandProcessor::ApplyViewportAndScissor(
    const draw_util::ViewportInfo& viewport_info) {
  SCOPE_profile_cpu_f("gpu");
  MTL::Viewport viewport;
  viewport.originX = viewport_info.xy_offset[0];
  viewport.originY = viewport_info.xy_offset[1];
  viewport.width = viewport_info.xy_extent[0];
  viewport.height = viewport_info.xy_extent[1];
  viewport.znear = viewport_info.z_min;
  viewport.zfar = viewport_info.z_max;
  render_enc_.setViewport(viewport);

  // The guest's may reach out of the render area.
  const uint32_t width = render_target_cache_->pass_width();
  const uint32_t height = render_target_cache_->pass_height();
  MTL::ScissorRect scissor;
  scissor.x = std::min(draw_scissor_.offset[0], width);
  scissor.y = std::min(draw_scissor_.offset[1], height);
  scissor.width =
      std::min(draw_scissor_.extent[0], width - uint32_t(scissor.x));
  scissor.height =
      std::min(draw_scissor_.extent[1], height - uint32_t(scissor.y));
  render_enc_.setScissorRect(scissor);
}

void MetalCommandProcessor::TrackFloatConstants(const Shader* shader) {
  const uint32_t stage = shader->type() == xenos::ShaderType::kPixel;
  uint64_t* const map = &float_constant_map_[stage * 4];
  const auto& bitmap = shader->constant_register_map().float_bitmap;
  if (std::memcmp(map, bitmap, sizeof(bitmap))) {
    std::memcpy(map, bitmap, sizeof(bitmap));
    ++float_constant_changes_[stage];
  }
}

bool MetalCommandProcessor::ResolveDrawIndexBuffer(
    const PrimitiveProcessor::ProcessingResult& primitive_processing_result,
    DrawIndexBuffer& index_buffer_out) {
  using IndexBufferType = PrimitiveProcessor::ProcessedIndexBufferType;
  index_buffer_out = DrawIndexBuffer();
  // MetalPrimitiveProcessor::Initialize has everything else converted to these.
  // Patches are fed to the tessellator and need no type.
  switch (primitive_processing_result.host_primitive_type) {
    case xenos::PrimitiveType::kLineList:
      index_buffer_out.primitive_type = MTL::PrimitiveTypeLine;
      break;
    case xenos::PrimitiveType::kLineStrip:
      index_buffer_out.primitive_type = MTL::PrimitiveTypeLineStrip;
      break;
    case xenos::PrimitiveType::kTriangleStrip:
      index_buffer_out.primitive_type = MTL::PrimitiveTypeTriangleStrip;
      break;
    default:
      index_buffer_out.primitive_type = MTL::PrimitiveTypeTriangle;
      break;
  }
  index_buffer_out.index_count =
      primitive_processing_result.host_draw_vertex_count;
  index_buffer_out.index_type = primitive_processing_result.host_index_format ==
                                        xenos::IndexFormat::kInt16
                                    ? MTL::IndexTypeUInt16
                                    : MTL::IndexTypeUInt32;
  // PrimitiveProcessor::Process has checked and requested the guest's range.
  switch (primitive_processing_result.index_buffer_type) {
    case IndexBufferType::kNone:
      return true;
    case IndexBufferType::kGuestDMA:
      index_buffer_out.buffer = shared_memory_->GetBuffer();
      index_buffer_out.offset = primitive_processing_result.guest_index_base;
      break;
    case IndexBufferType::kHostConverted:
      index_buffer_out.buffer = primitive_processor_->GetConvertedIndexBuffer(
          primitive_processing_result.host_index_buffer_handle,
          index_buffer_out.offset);
      break;
    case IndexBufferType::kHostBuiltinForAuto:
    case IndexBufferType::kHostBuiltinForDMA:
      index_buffer_out.buffer = primitive_processor_->GetBuiltinIndexBuffer();
      index_buffer_out.offset =
          primitive_processing_result.host_index_buffer_handle;
      break;
  }
  return index_buffer_out.buffer != nullptr;
}

void MetalCommandProcessor::CommitTessPrepAhead() {
  if (!tess_prep_encoder_) {
    return;
  }
  tess_prep_hazards_.End();
  tess_prep_encoder_->endEncoding();
  tess_prep_encoder_.reset();
  tess_prep_command_buffer_->commit();
  tess_prep_command_buffer_.reset();
}

bool MetalCommandProcessor::PrepareNativeTessellationDraw(
    const PrimitiveProcessor::ProcessingResult& primitive_processing_result,
    const DrawIndexBuffer& draw_index_buffer, const RegisterFile& regs,
    NativeTessellationDraw& tess_out) {
  tess_out = {};
  if (!tess_prep_pipeline_) {
    tess_prep_pipeline_ =
        NS::TransferPtr(CreateComputePipelineFromEmbeddedLibrary(
            device_, metal_tessellation_prep_cs_metallib,
            sizeof(metal_tessellation_prep_cs_metallib), "tessellation prep"));
    if (!tess_prep_pipeline_) {
      return false;
    }
  }

  using HVS = Shader::HostVertexShaderType;
  const HVS hvs = primitive_processing_result.host_vertex_shader_type;
  const bool is_quad =
      hvs == HVS::kQuadDomainCPIndexed || hvs == HVS::kQuadDomainPatchIndexed;
  const bool is_cp_indexed =
      hvs == HVS::kTriangleDomainCPIndexed || hvs == HVS::kQuadDomainCPIndexed;
  const bool is_adaptive = primitive_processing_result.tessellation_mode ==
                           xenos::TessellationMode::kAdaptive;
  const uint32_t cp_per_patch = is_cp_indexed ? (is_quad ? 4u : 3u) : 1u;
  const uint32_t input_elements_per_patch =
      is_adaptive ? (is_quad ? 4u : 3u) : cp_per_patch;
  const uint32_t patch_count =
      draw_index_buffer.index_count / input_elements_per_patch;
  if (!patch_count) {
    return true;
  }

  const uint32_t total_control_points =
      is_adaptive ? patch_count : patch_count * cp_per_patch;
  const uint32_t cp_bytes = total_control_points * sizeof(float);
  // Auto-indexed control points need no guest memory, so the CPU writes them.
  const bool cp_from_cpu = !is_adaptive && !draw_index_buffer.buffer;
  if (!AcquireSpirvArgumentBufferSlice(cp_bytes, 4, &tess_out.cp_buffer,
                                       &tess_out.cp_offset, !cp_from_cpu)) {
    XELOGE("Metal: failed to allocate {}B tessellation control point buffer",
           cp_bytes);
    return false;
  }

  const float factor_min =
      regs.Get<float>(XE_GPU_REG_VGT_HOS_MIN_TESS_LEVEL) + 1.0f;
  const float factor_max =
      regs.Get<float>(XE_GPU_REG_VGT_HOS_MAX_TESS_LEVEL) + 1.0f;
  const float clamped_factor_max =
      factor_max > 0.0f ? std::min(factor_max, float(kMaxTessellationFactor))
                        : factor_max;
  const uint32_t factor_struct_bytes = is_quad ? 12u : 8u;
  const uint32_t factor_bytes =
      is_adaptive ? patch_count * factor_struct_bytes : factor_struct_bytes;
  if (!AcquireSpirvArgumentBufferSlice(factor_bytes, 4, &tess_out.factor_buffer,
                                       &tess_out.factor_offset, is_adaptive)) {
    XELOGE("Metal: failed to allocate {}B tessellation factor buffer",
           factor_bytes);
    return false;
  }

  if (!is_adaptive) {
    // Discrete and continuous modes use TessellationFactorStepFunctionConstant
    // with one half-float struct shared by all patches.
    const _Float16 factor_half = _Float16(clamped_factor_max);
    auto* dst = reinterpret_cast<_Float16*>(
        static_cast<uint8_t*>(tess_out.factor_buffer->contents()) +
        tess_out.factor_offset);
    const uint32_t half_count = is_quad ? 6u : 4u;
    for (uint32_t i = 0; i < half_count; ++i) {
      dst[i] = factor_half;
    }
  }

  tess_out.patch_count = patch_count;
  tess_out.cp_per_patch = cp_per_patch;

  if (cp_from_cpu) {
    // Matches the auto-index path of metal_tessellation_prep.cs.metal.
    const uint32_t index_offset = regs[XE_GPU_REG_VGT_INDX_OFFSET];
    const uint32_t min_index = regs[XE_GPU_REG_VGT_MIN_VTX_INDX];
    const uint32_t max_index = regs[XE_GPU_REG_VGT_MAX_VTX_INDX];
    // The shader's endian swap of the raw index.
    const xenos::Endian endian =
        primitive_processing_result.host_shader_index_endian;
    auto* dst = reinterpret_cast<float*>(
        static_cast<uint8_t*>(tess_out.cp_buffer->contents()) +
        tess_out.cp_offset);
    for (uint32_t i = 0; i < total_control_points; ++i) {
      const uint32_t index =
          (xenos::GpuSwap(i, endian) + index_offset) & 0xFFFFFFu;
      dst[i] = float(std::min(std::max(index, min_index), max_index));
    }
    return true;
  }

  TessPrepConstants constants;
  constants.count = total_control_points;
  constants.mode_flags =
      ((uint32_t(primitive_processing_result.host_shader_index_endian) & 3u)
       << 2u) |
      (is_adaptive ? (1u << 4u) : 0u) | (is_quad ? (1u << 5u) : 0u);
  constants.index_offset = regs[XE_GPU_REG_VGT_INDX_OFFSET];
  constants.min_index = regs[XE_GPU_REG_VGT_MIN_VTX_INDX];
  constants.max_index = regs[XE_GPU_REG_VGT_MAX_VTX_INDX];
  constants.factor_min = factor_min;
  constants.factor_max = clamped_factor_max;
  // What the dispatch doesn't read or write is bound to its output.
  MTL::Buffer* source = tess_out.cp_buffer;
  NS::UInteger source_offset = tess_out.cp_offset;
  // The indices it reads from the shared memory, if any.
  uint32_t shared_memory_length = 0;
  if (draw_index_buffer.buffer) {
    const bool is_16bit = draw_index_buffer.index_type == MTL::IndexTypeUInt16;
    constants.mode_flags |= is_16bit ? 1u : 2u;
    constants.src_byte_offset = uint32_t(draw_index_buffer.offset & 3);
    source = draw_index_buffer.buffer;
    source_offset = draw_index_buffer.offset - constants.src_byte_offset;
    if (source == shared_memory_->GetBuffer()) {
      shared_memory_length =
          draw_index_buffer.index_count *
          uint32_t(is_16bit ? sizeof(uint16_t) : sizeof(uint32_t));
    }
  }

  // The dispatch goes into a command buffer committed right before the open
  // one, so that it doesn't end the render pass. Nothing in the open one writes
  // the indices (IssueDraw). A later write there waits for this draw's pass,
  // which waits for the dispatch.
  if (!tess_prep_encoder_) {
    MTL::CommandBuffer* command_buffer =
        CreateAccountedCommandBuffer(CommandBufferKind::kTessellationPrep);
    // Every dispatch writes its own ranges and none reads another's output.
    MTL::ComputeCommandEncoder* encoder =
        command_buffer
            ? NewComputeEncoder(command_buffer, MetalWork::kTessellation, true)
            : nullptr;
    if (!encoder) {
      DiscardAccountedCommandBuffer(command_buffer);
      XELOGE("Metal: failed to open compute encoder for tessellation prep");
      return false;
    }
    tess_prep_command_buffer_ = NS::RetainPtr(command_buffer);
    tess_prep_encoder_ = NS::RetainPtr(encoder);
    tess_prep_hazards_.Begin(shared_memory_->hazards(), command_buffer,
                             encoder);
  }
  MTL::ComputeCommandEncoder* encoder = tess_prep_encoder_.get();
  if (shared_memory_length) {
    tess_prep_hazards_.Access(uint32_t(draw_index_buffer.offset),
                              shared_memory_length, false);
  }
  encoder->setComputePipelineState(tess_prep_pipeline_.get());
  encoder->setBytes(&constants, sizeof(constants), 0);
  encoder->setBuffer(tess_out.cp_buffer, tess_out.cp_offset, 1);
  encoder->setBuffer(source, source_offset, 2);
  encoder->setBuffer(is_adaptive ? tess_out.factor_buffer : tess_out.cp_buffer,
                     is_adaptive ? tess_out.factor_offset : tess_out.cp_offset,
                     3);
  encoder->dispatchThreadgroups(
      MTL::Size::Make((total_control_points + 63) / 64, 1, 1),
      MTL::Size::Make(64, 1, 1));
  return true;
}

const char* MetalCommandProcessor::StripMergeBegin(
    const StripMerge::Layout& layout) {
  // EdramTransferShaderOptions::unwrapped_tile_offsets. 64bpp render targets
  // have twice the tiles.
  if (uint64_t(layout.strip_count) * layout.band_tile_rows() *
          layout.pitch_tiles_at_32bpp >
      xenos::kEdramTileCountMax) {
    return "the last band is farther from the first than transfers address";
  }
  // The merged render targets start in a pass of their own.
  EndRenderEncoder();
  strip_merge_save_count_ = 0;
  return render_target_cache_->BeginStripMerge(layout);
}

bool MetalCommandProcessor::StripMergeSeedCarry(
    const StripMerge::Layout& layout, uint32_t band) {
  // The copies read what the pass wrote.
  EndRenderEncoder();
  return render_target_cache_->SeedStripMergeCarry(layout, band);
}

void MetalCommandProcessor::StripMergeDropCarry() {
  render_target_cache_->DropStripMergeCarries();
}

bool MetalCommandProcessor::StripMergeSaveMemory(uint32_t address,
                                                 uint32_t length) {
  if (!shared_memory_->RequestRange(address, length)) {
    return false;
  }
  if (strip_merge_save_count_ == strip_merge_saves_.size()) {
    strip_merge_saves_.emplace_back();
  }
  StripMergeSave& save = strip_merge_saves_[strip_merge_save_count_];
  if (!save.buffer || save.buffer->length() < length) {
    save.buffer = NS::TransferPtr(
        device_->newBuffer(length, MTL::ResourceStorageModePrivate));
  }
  if (!save.buffer || !EnsureCommandBuffer()) {
    return false;
  }
  // In a command buffer committed right before the open one, so the pass isn't
  // ended for it, unless something in the open one writes the memory or uses
  // the copy's buffer.
  const bool ahead = save.submission != submission_current_ &&
                     !OpenCommandBufferWritesMemory(address, length) &&
                     !HasPendingFence(address, length);
  MTL::CommandBuffer* command_buffer;
  if (ahead) {
    command_buffer =
        CreateAccountedCommandBuffer(CommandBufferKind::kRenderTargetResolve);
    if (!command_buffer) {
      return false;
    }
  } else {
    EndRenderEncoder();
    if (strip_merge_.failed()) {
      // By a resolve of the pass: every copy has been put back.
      return false;
    }
    command_buffer = EnsureCommandBuffer();
    save.submission = submission_current_;
  }
  MTL::BlitCommandEncoder* encoder =
      NewBlitEncoder(command_buffer, MetalWork::kResolve);
  if (!encoder) {
    if (ahead) {
      DiscardAccountedCommandBuffer(command_buffer);
    }
    return false;
  }
  MetalBufferHazards::Encoder hazards;
  hazards.Begin(shared_memory_->hazards(), command_buffer, encoder);
  hazards.Access(address, length, false);
  encoder->copyFromBuffer(shared_memory_->GetBuffer(), address,
                          save.buffer.get(), 0, length);
  hazards.End();
  encoder->endEncoding();
  if (ahead) {
    command_buffer->commit();
  }
  save.address = address;
  save.length = length;
  ++strip_merge_save_count_;
  return true;
}

void MetalCommandProcessor::StripMergeRestoreMemory() {
  // The resolves to undo may be waiting for the end of the pass.
  EndRenderEncoder();
  MTL::CommandBuffer* command_buffer = EnsureCommandBuffer();
  MTL::BlitCommandEncoder* encoder =
      command_buffer ? NewBlitEncoder(command_buffer, MetalWork::kResolve)
                     : nullptr;
  if (!encoder) {
    XELOGE(
        "Strip merge: no encoder to give the memory back with, the frame may "
        "be wrong");
    strip_merge_save_count_ = 0;
    return;
  }
  MetalBufferHazards::Encoder hazards;
  hazards.Begin(shared_memory_->hazards(), command_buffer, encoder);
  for (size_t i = 0; i < strip_merge_save_count_; ++i) {
    StripMergeSave& save = strip_merge_saves_[i];
    save.submission = submission_current_;
    hazards.Access(save.address, save.length, true);
    encoder->copyFromBuffer(save.buffer.get(), 0, shared_memory_->GetBuffer(),
                            save.address, save.length);
  }
  hazards.End();
  encoder->endEncoding();
  for (size_t i = 0; i < strip_merge_save_count_; ++i) {
    // As the resolves did: textures are loaded from it again.
    texture_cache_->MarkRangeAsResolved(strip_merge_saves_[i].address,
                                        strip_merge_saves_[i].length, false);
  }
  strip_merge_save_count_ = 0;
  // Guest memory was written, so guest signals wait for it (IssueCopy).
  resolve_last_submission_ = submission_current_;
  resolve_unwatched_last_submission_ = submission_current_;
  copy_resolve_writes_pending_ = true;
}

void MetalCommandProcessor::StripMergeFinishResolves() {
  EndRenderEncoder();
  render_target_cache_->CheckStripMergeEnd();
}

void MetalCommandProcessor::StripMergeEnd(uint32_t band, bool carry) {
  // The transfers out of the merged render targets read what the pass wrote.
  EndRenderEncoder();
  render_target_cache_->EndStripMerge(band, carry);
}

template <typename Draw>
void MetalCommandProcessor::DrawStripMergeBands(const Draw& draw) {
  const uint32_t band_count = strip_merge_.draw_plan().band_count;
  if (!band_count) {
    draw();
    return;
  }
  // A draw addressing the strip's band (window offset 0, a window scissor
  // other than the strip's), in each band of the merged render targets: the
  // viewport moved down by the band's top and the scissor clamped to the band.
  // Drawing resolution scaling is off while merging.
  const StripMerge::Layout& layout = strip_merge_.layout();
  const MTL::Viewport viewport = *render_enc_.state().viewport;
  const MTL::ScissorRect scissor = *render_enc_.state().scissor;
  for (uint32_t band = 0; band < band_count; ++band) {
    uint64_t band_top = uint64_t(band) * layout.band_rows;
    uint64_t band_bottom =
        std::min(band_top + layout.band_rows,
                 uint64_t(render_target_cache_->pass_height()));
    uint64_t top = std::max(uint64_t(scissor.y) + band_top, band_top);
    uint64_t bottom = std::min(
        uint64_t(scissor.y) + uint64_t(scissor.height) + band_top, band_bottom);
    if (bottom <= top) {
      continue;
    }
    MTL::Viewport band_viewport = viewport;
    band_viewport.originY += double(band_top);
    MTL::ScissorRect band_scissor = scissor;
    band_scissor.y = NS::UInteger(top);
    band_scissor.height = NS::UInteger(bottom - top);
    render_enc_.setViewport(band_viewport);
    render_enc_.setScissorRect(band_scissor);
    draw();
  }
  render_enc_.setViewport(viewport);
  render_enc_.setScissorRect(scissor);
}

bool MetalCommandProcessor::IssueCopy() {
  SCOPE_profile_cpu_f("gpu");
  scene_upscale_.OnCopy(*register_file_);
  // The resolve's clears wait in the render targets for the next draw.
  last_draw_ = {};
  // Finish any in-flight rendering so render target contents are visible to
  // resolve logic. The render target cache ends the pass itself, once it
  // knows which of its attachments the resolve reads and clears, unless it
  // reads them from the open pass with a tile dispatch.
  {
    // The resolve rectangle is read from vertex buffer 0 on this thread
    // (draw_util::GetResolveInfo).
    xenos::xe_gpu_vertex_fetch_t resolve_vertices =
        register_file_->GetVertexFetch(0);
    AwaitGpuWritesTo(resolve_vertices.address << 2, resolve_vertices.size << 2);
  }
  if (!EnsureCommandBuffer()) {
    XELOGE("MetalCommandProcessor::IssueCopy: failed to get command buffer");
    EndRenderEncoder();
    return false;
  }

  uint32_t written_address = 0;
  uint32_t written_length = 0;

  // Strip merge (strip_merge.h): a strip-own resolve of the merged first strip
  // resolves every strip's rows. Its source is the strip-merged render target
  // as one rectangle (GetStripMergedResolveRectangle), so the tile resolve
  // can read every band from the open merged pass.
  uint32_t strip_merge_resolve_clear_bottom = 0;
  uint32_t strip_merge_resolve_bottom =
      strip_merge_.recording()
          ? strip_merge_.NoteResolve(trace_writer_,
                                     strip_merge_resolve_clear_bottom)
          : 0;
  render_target_cache_->SetStripMergeResolveBottom(
      strip_merge_resolve_bottom, strip_merge_resolve_clear_bottom);
  bool resolved =
      render_target_cache_->Resolve(*memory_, written_address, written_length);
  render_target_cache_->SetStripMergeResolveBottom(0);
  if (!resolved) {
    XELOGE("MetalCommandProcessor::IssueCopy - Resolve failed");
    return false;
  }

  if (!written_length) {
    // Keep the submission open for no-op copies and let primary-buffer end,
    // swap, or explicit sync points choose the commit boundary.
    return true;
  }

  // The resolve overwrote any export output here, so no fence need await it.
  ClearMemexportPages(written_address, written_length);
  render_target_cache_->NoteResolveWritten(frame_current_, written_address,
                                           written_length);
  // The resolve writes guest RAM itself, which the guest may read once a fence
  // or interrupt tells it the GPU got past the resolve.
  resolve_last_submission_ = submission_current_;
  // With the read watch, a CPU access of the output waits for this submission
  // instead, so guest signals needn't (GetHeldGpuWritesSubmission).
  if (ResolveReadWatchActive() &&
      IsResolveDestinationResident(written_address, written_length)) {
    NoteResolveForReadback(written_address, written_length, false);
    resolve_writes_.Watch(written_address, written_length);
    NoteWatchedGpuWrite(written_address, written_length);
    // A destination read recently is submitted only once a read really
    // arrives before its submission (SubmitWantedResolve), or now if its
    // accesses would wait for a lazy submission.
    if (AdaptiveResolveSubmitsEarly(
            MakeReadbackResolveKey(written_address, written_length))) {
      EndResolveSubmission();
    }
  } else {
    resolve_unwatched_last_submission_ = submission_current_;
  }

  // Later work in the submission that reads the output (draws, texture loads
  // encoded into the same command buffer) is ordered after the resolve on the
  // GPU, so the submission stays open. The pending output only makes the end
  // of the primary buffer commit it.
  copy_resolve_writes_pending_ = true;
  return true;
}

bool MetalCommandProcessor::IsRegisterRangeUniform(uint32_t start_index,
                                                   uint32_t num_registers) {
  const uint32_t end = start_index + num_registers;
  if (end < start_index || end > RegisterFile::kRegisterCount) {
    return false;
  }
  auto overlaps = [&](uint32_t first, uint32_t last) {
    return start_index <= last && first < end;
  };
  constexpr std::pair<uint32_t, uint32_t> kConstantClasses[] = {
      {XE_GPU_REG_SHADER_CONSTANT_000_X, XE_GPU_REG_SHADER_CONSTANT_511_W},
      {XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0,
       XE_GPU_REG_SHADER_CONSTANT_FETCH_31_5},
      {XE_GPU_REG_SHADER_CONSTANT_BOOL_000_031,
       XE_GPU_REG_SHADER_CONSTANT_LOOP_31}};
  for (const auto& [first, last] : kConstantClasses) {
    if (overlaps(first, last)) {
      return start_index >= first && end <= last + 1;
    }
  }
  // HandleSpecialRegisterWrite runs for the scratch, coherency and gamma ramp
  // registers.
  return !overlaps(XE_GPU_REG_SCRATCH_REG0, XE_GPU_REG_SCRATCH_REG7) &&
         !overlaps(XE_GPU_REG_COHER_STATUS_HOST,
                   XE_GPU_REG_COHER_STATUS_HOST) &&
         !overlaps(XE_GPU_REG_DC_LUT_RW_INDEX, XE_GPU_REG_DC_LUT_30_COLOR);
}

namespace {
// Registers that change from draw to draw without changing the draw's
// pipeline: the index range and offset (the draw's own analysis reads them,
// and the pipeline lookup compares what it made of them), and the event,
// coherency, scratch and fetch flush registers.
bool IsPerDrawRegister(uint32_t index) {
  return (index >= XE_GPU_REG_VGT_MAX_VTX_INDX &&
          index <= XE_GPU_REG_VGT_INDX_OFFSET) ||
         (index >= XE_GPU_REG_COHER_DEST_BASE_0 &&
          index <= XE_GPU_REG_COHER_DEST_BASE_7) ||
         (index >= XE_GPU_REG_COHER_SIZE_HOST &&
          index <= XE_GPU_REG_COHER_STATUS_HOST) ||
         (index >= XE_GPU_REG_SCRATCH_REG0 &&
          index <= XE_GPU_REG_SCRATCH_REG7) ||
         index >= XE_GPU_REG_SHADER_CONSTANT_FLUSH_FETCH_0;
}
}  // namespace

void MetalCommandProcessor::WriteRegistersFromMem(uint32_t start_index,
                                                  uint32_t* base,
                                                  uint32_t num_registers) {
  if (!IsRegisterRangeUniform(start_index, num_registers)) {
    CommandProcessor::WriteRegistersFromMem(start_index, base, num_registers);
    return;
  }
  WriteRegisterRangeFromMem(start_index, base, num_registers);
}

void MetalCommandProcessor::WriteRegisterRangeFromRing(xe::RingBuffer* ring,
                                                       uint32_t base,
                                                       uint32_t num_registers) {
  if (!IsRegisterRangeUniform(base, num_registers)) {
    CommandProcessor::WriteRegisterRangeFromRing(ring, base, num_registers);
    return;
  }
  // A range wrapping around the end of the ring is read in two parts.
  RingBuffer::ReadRange range =
      ring->BeginRead(num_registers * sizeof(uint32_t));
  const uint32_t first_registers =
      uint32_t(range.first_length / sizeof(uint32_t));
  WriteRegisterRangeFromMem(
      base, reinterpret_cast<uint32_t*>(const_cast<uint8_t*>(range.first)),
      first_registers);
  if (range.second) {
    WriteRegisterRangeFromMem(
        base + first_registers,
        reinterpret_cast<uint32_t*>(const_cast<uint8_t*>(range.second)),
        num_registers - first_registers);
  }
  ring->EndRead(range);
}

void MetalCommandProcessor::WriteRegisterRangeFromMem(uint32_t start_index,
                                                      uint32_t* base,
                                                      uint32_t num_registers) {
  uint32_t unchanged = 0;
  while (unchanged < num_registers &&
         (register_file_->values[start_index + unchanged] ==
              xe::load_and_swap<uint32_t>(base + unchanged) ||
          IsPerDrawRegister(start_index + unchanged))) {
    ++unchanged;
  }
  xe::copy_and_swap_32_unaligned(&register_file_->values[start_index], base,
                                 num_registers);
  if (unchanged < num_registers) {
    NoteRegistersChanged(start_index + unchanged, num_registers - unchanged);
  }
}

void MetalCommandProcessor::WriteRegister(uint32_t index, uint32_t value) {
  const bool changed = index < RegisterFile::kRegisterCount &&
                       register_file_->values[index] != value &&
                       !IsPerDrawRegister(index);
  CommandProcessor::WriteRegister(index, value);
  if (changed) {
    NoteRegistersChanged(index, 1);
  }
}

void MetalCommandProcessor::NoteRegistersChanged(uint32_t start_index,
                                                 uint32_t num_registers) {
  const uint32_t last_index = start_index + num_registers - 1;
  if (start_index >= XE_GPU_REG_SHADER_CONSTANT_000_X &&
      start_index <= XE_GPU_REG_SHADER_CONSTANT_511_W) {
    const uint32_t first =
        (start_index - XE_GPU_REG_SHADER_CONSTANT_000_X) >> 2;
    const uint32_t last = (last_index - XE_GPU_REG_SHADER_CONSTANT_000_X) >> 2;
    for (uint32_t word = first >> 6; word <= last >> 6; ++word) {
      uint64_t written = ~uint64_t(0);
      if (word == first >> 6) {
        written <<= first & 63;
      }
      if (word == last >> 6) {
        written &= ~uint64_t(0) >> (63 - (last & 63));
      }
      float_constant_changes_[word >> 2] +=
          (float_constant_map_[word] & written) != 0;
    }
  } else if (start_index >= XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0 &&
             start_index <= XE_GPU_REG_SHADER_CONSTANT_FETCH_31_5) {
    ++fetch_constant_changes_;
    texture_cache_->TextureFetchConstantsWrittenIfChanged(
        (start_index - XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0) / 6,
        (last_index - XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0) / 6);
  } else {
    ++state_register_changes_;
    if (start_index >= XE_GPU_REG_SHADER_CONSTANT_BOOL_000_031 &&
        start_index <= XE_GPU_REG_SHADER_CONSTANT_LOOP_31) {
      ++bool_loop_constant_changes_;
    }
  }
}

MTL::CommandBuffer* MetalCommandProcessor::EnsureCommandBuffer() {
  SCOPE_profile_cpu_f("gpu");
  if (current_command_buffer_) {
    return current_command_buffer_;
  }
  EnsureCommandBufferAutoreleasePool();
  current_command_buffer_ = CreateAccountedCommandBuffer(
      next_submission_kind_, submission_current_ + 1);
  if (!current_command_buffer_) {
    XELOGE("EnsureCommandBuffer: failed to create command buffer");
    command_buffer_autorelease_pool_.reset();
    return nullptr;
  }
  // The command queue returns it autoreleased.
  current_command_buffer_->retain();
  if (debug_labels_) {
    current_command_buffer_->setLabel(
        NS::String::string("XeniaCommandBuffer", NS::UTF8StringEncoding));
  }
  command_buffer_render_passes_ = 0;
  ++submission_current_;
  next_submission_kind_ = CommandBufferKind::kSubmissionOther;

  texture_cache_->BeginSubmission(submission_current_);
  if (!frame_open_) {
    primitive_processor_->BeginFrame();
    render_target_cache_->BeginFrame();
    render_target_cache_->AdvanceRenderTargetUseFrame();
    texture_cache_->BeginFrame();
    frame_open_ = true;
  }

  return current_command_buffer_;
}

void MetalCommandProcessor::ProcessCompletedSubmissions() {
  const uint64_t completed =
      completed_command_buffers_.load(std::memory_order_relaxed);
  while (!closed_frames_.empty() &&
         closed_frames_.front().last_submission <= completed) {
    frame_completed_ = closed_frames_.front().frame;
    closed_frames_.pop_front();
  }
  if (completed <= submission_completed_processed_) {
    return;
  }
  submission_completed_processed_ = completed;
  texture_cache_->CompletedSubmissionUpdated(completed);
}

void MetalCommandProcessor::EnsureCommandBufferAutoreleasePool() {
  if (!command_buffer_autorelease_pool_) {
    command_buffer_autorelease_pool_.emplace();
  }
}

void MetalCommandProcessor::ResetMslRenderEncoderStateCache() {
  ++render_encoder_state_changes_;
  render_enc_.state() = {};
  render_encoder_resource_usage_.clear();
  ++render_encoder_resource_epoch_;
  render_encoder_textures_.clear();
  render_encoder_texture_roots_.clear();
}

MTL::ComputeCommandEncoder* MetalCommandProcessor::BeginSharedComputeEncoder(
    MetalBufferHazards::Encoder** hazards_out, MetalWork work) {
  DrainEncodeQueue();
  MTL::CommandBuffer* const command_buffer = EnsureCommandBuffer();
  if (!command_buffer) {
    return nullptr;
  }
  if (!shared_compute_encoder_) {
    shared_compute_encoder_ = NewComputeEncoder(command_buffer, work);
    if (!shared_compute_encoder_) {
      return nullptr;
    }
    shared_compute_encoder_->retain();
    shared_compute_hazards_.Begin(shared_memory_->hazards(), command_buffer,
                                  shared_compute_encoder_);
  }
  *hazards_out = &shared_compute_hazards_;
  return shared_compute_encoder_;
}

namespace {
// With debug labels, encoders of work outside the draw passes are named by it.
template <typename Encoder>
Encoder* LabelWork(Encoder* encoder, MetalWork work, bool label) {
  if (label && encoder) {
    encoder->setLabel(NS::String::string(kMetalWorkNames[size_t(work)],
                                         NS::UTF8StringEncoding));
  }
  return encoder;
}
}  // namespace

void MetalCommandProcessor::EndEncodersOn(MTL::CommandBuffer* command_buffer) {
  if (command_buffer != current_command_buffer_) {
    return;
  }
  if (current_render_encoder_) {
    EndRenderEncoder();
  } else {
    EndSharedComputeEncoder();
  }
}

MTL::ComputeCommandEncoder* MetalCommandProcessor::NewComputeEncoder(
    MTL::CommandBuffer* command_buffer, MetalWork work, bool concurrent) {
  EndEncodersOn(command_buffer);
  const MTL::DispatchType type =
      concurrent ? MTL::DispatchTypeConcurrent : MTL::DispatchTypeSerial;
  uint32_t first;
  MTL::CounterSampleBuffer* samples = SampleWork(work, 2, first);
  if (!samples) {
    return LabelWork(concurrent ? command_buffer->computeCommandEncoder(type)
                                : command_buffer->computeCommandEncoder(),
                     work, debug_labels_);
  }
  auto* descriptor = MTL::ComputePassDescriptor::alloc()->init();
  descriptor->setDispatchType(type);
  auto* attachment = descriptor->sampleBufferAttachments()->object(0);
  attachment->setSampleBuffer(samples);
  attachment->setStartOfEncoderSampleIndex(first);
  attachment->setEndOfEncoderSampleIndex(first + 1);
  MTL::ComputeCommandEncoder* encoder =
      command_buffer->computeCommandEncoder(descriptor);
  descriptor->release();
  return LabelWork(encoder, work, debug_labels_);
}

MTL::BlitCommandEncoder* MetalCommandProcessor::NewBlitEncoder(
    MTL::CommandBuffer* command_buffer, MetalWork work) {
  EndEncodersOn(command_buffer);
  uint32_t first;
  MTL::CounterSampleBuffer* samples = SampleWork(work, 2, first);
  if (!samples) {
    return LabelWork(command_buffer->blitCommandEncoder(), work, debug_labels_);
  }
  auto* descriptor = MTL::BlitPassDescriptor::alloc()->init();
  auto* attachment = descriptor->sampleBufferAttachments()->object(0);
  attachment->setSampleBuffer(samples);
  attachment->setStartOfEncoderSampleIndex(first);
  attachment->setEndOfEncoderSampleIndex(first + 1);
  MTL::BlitCommandEncoder* encoder =
      command_buffer->blitCommandEncoder(descriptor);
  descriptor->release();
  return LabelWork(encoder, work, debug_labels_);
}

MTL::RenderCommandEncoder* MetalCommandProcessor::NewRenderEncoder(
    MTL::CommandBuffer* command_buffer, MTL::RenderPassDescriptor* descriptor,
    MetalWork work) {
  EndEncodersOn(command_buffer);
  uint32_t first;
  MTL::CounterSampleBuffer* samples = SampleWork(work, 4, first);
  if (!samples) {
    return LabelWork(command_buffer->renderCommandEncoder(descriptor), work,
                     debug_labels_);
  }
  // The encoder copies the descriptor, which is given back as it was.
  auto* attachment = descriptor->sampleBufferAttachments()->object(0);
  attachment->setSampleBuffer(samples);
  attachment->setStartOfVertexSampleIndex(first);
  attachment->setEndOfVertexSampleIndex(first + 1);
  attachment->setStartOfFragmentSampleIndex(first + 2);
  attachment->setEndOfFragmentSampleIndex(first + 3);
  MTL::RenderCommandEncoder* encoder =
      command_buffer->renderCommandEncoder(descriptor);
  attachment->setSampleBuffer(nullptr);
  return LabelWork(encoder, work, debug_labels_);
}

void MetalCommandProcessor::EndSharedComputeEncoder() {
  if (shared_compute_encoder_) {
    shared_compute_hazards_.End();
    shared_compute_encoder_->endEncoding();
    shared_compute_encoder_->release();
    shared_compute_encoder_ = nullptr;
  }
  // Fences written with no pass open go before the next encoder. A pass
  // begins only after this, so no pass is open while they're pending.
  if (shader_done_fences_outside_pass_) {
    assert_null(current_render_encoder_);
    EncodeDeferredShaderDoneFences();
  }
}

bool MetalCommandProcessor::ExactShadersRequired(bool memexport_used) const {
  return memexport_used || draw_stand_in_wait_reason_ ||
         (zpd_mode_ == ZPDMode::kStrict && !zpd_force_fake_fallback_ &&
          zpd_current_report_.handle != kInvalidReportHandle);
}

bool MetalCommandProcessor::IsDrawCountedByQuery() const {
  const reg::PA_SC_VIZ_QUERY viz_query =
      register_file_->Get<reg::PA_SC_VIZ_QUERY>();
  // A report measures only from its event (QueueZPDReport) to the end of the
  // frame (EndZPDFrame); a draw outside that opens no segment
  // (UpdateQuerySegment).
  return active_segment_.report_measuring() || active_segment_.segment_active ||
         viz_query.viz_query_ena;
}

bool MetalCommandProcessor::IsDrawCountedByVIZQuery() const {
  return active_segment_.viz.generation != kInvalidVIZGeneration ||
         register_file_->Get<reg::PA_SC_VIZ_QUERY>().viz_query_ena;
}

void MetalCommandProcessor::CountDepthClearSamples(uint64_t samples) {
  if (strip_merge_.DrawCountedInFirstStrip()) {
    return;
  }
  AddZPDPassedSamples(samples);
}

void MetalCommandProcessor::EndRenderEncoder() {
  SCOPE_profile_cpu_f("gpu");
  EndSharedComputeEncoder();
  pass_memory_ = {};
  if (!current_render_encoder_) {
    return;
  }
  // Visibility results are scoped to the render encoder and an offset can't be
  // selected again after it ends, so the segment closes here. The logical
  // report stays open and resumes on the next encoder.
  if (zpd_mode_ != ZPDMode::kFake) {
    CloseQuerySegment();
  }
  // Everything recorded for the pass is encoded before the pass is touched
  // here and ended.
  DrainEncodeQueue();
  [[maybe_unused]] const auto pass_descriptor =
      NS::RetainPtr(render_target_cache_->pass_descriptor());
  [[maybe_unused]] const uint32_t stored_targets =
      render_target_cache_->EndPass(current_render_encoder_);
  // It may have encoded a tile resolve held back until now.
  render_encoder_shared_memory_hazards_.End();
  DrainEncodeQueue();
#if XE_PLATFORM_IOS
  if (pass_observer_) {
    pass_observer_->EndPass(pass_descriptor.get(), stored_targets);
  }
#endif
  current_render_encoder_->endEncoding();
  current_render_encoder_->release();
  current_render_encoder_ = nullptr;
  if (render_encoder_has_zpd_visibility_ &&
      zpd_visibility_pool_->HasRenderPassResults()) {
    zpd_visibility_pool_->EndRenderPass(
        current_command_buffer_
            ? NewBlitEncoder(current_command_buffer_, MetalWork::kOther)
            : nullptr);
  }
  ++command_buffer_render_passes_;
  render_encoder_has_zpd_visibility_ = false;
  ResetMslRenderEncoderStateCache();
  // The resolve work left to the pass end comes before anything else after
  // the pass, including the shader-done fences of commands that followed it.
  if (render_target_cache_->HasPostPassResolves()) {
    render_target_cache_->FlushPostPassResolves();
    // Whoever ended the pass expects no encoder open.
    EndSharedComputeEncoder();
  }
  EncodeDeferredShaderDoneFences();
}

void MetalCommandProcessor::UseRenderEncoderResource(MTL::Texture* texture,
                                                     MTL::ResourceUsage usage,
                                                     MTL::RenderStages stages) {
  if (UseRenderEncoderResource(static_cast<MTL::Resource*>(texture), usage,
                               stages)) {
    render_encoder_textures_.push_back(texture);
  }
}

bool MetalCommandProcessor::RenderEncoderUsesAnyTexture(
    std::span<MTL::Texture* const> textures) const {
  // The roots of the pass's textures are found once each, when first asked.
  for (size_t i = render_encoder_texture_roots_.size();
       i < render_encoder_textures_.size(); ++i) {
    render_encoder_texture_roots_.push_back(
        GetRootTexture(render_encoder_textures_[i]));
  }
  for (MTL::Texture* texture : textures) {
    if (texture && std::find(render_encoder_texture_roots_.cbegin(),
                             render_encoder_texture_roots_.cend(),
                             GetRootTexture(texture)) !=
                       render_encoder_texture_roots_.cend()) {
      return true;
    }
  }
  return false;
}

bool MetalCommandProcessor::UseRenderEncoderResource(MTL::Resource* resource,
                                                     MTL::ResourceUsage usage,
                                                     MTL::RenderStages stages) {
  if (!current_render_encoder_ || !resource) {
    return false;
  }
  // No useHeap: tracking on a tracked heap is heap-granular, so declaring the
  // heap would make this encoder depend on every write to anything in it.
  constexpr uint32_t kStagesShift = 16;
  const uint32_t bits = uint32_t(usage) | uint32_t(stages) << kStagesShift;
  uint32_t& declared = render_encoder_resource_usage_.FindOrInsert(resource);
  if ((declared & bits) == bits) {
    return false;
  }
  const bool is_new = !declared;
  // Another call replaces what the last one declared.
  declared |= bits;
  render_enc_.useResource(
      resource,
      MTL::ResourceUsage(declared & ((uint32_t(1) << kStagesShift) - 1)),
      MTL::RenderStages(declared >> kStagesShift));
  return is_new;
}

bool MetalCommandProcessor::BeginRenderPass(uint64_t draw_key,
                                            bool draw_as_translated) {
  SCOPE_profile_cpu_f("gpu");
  if (!EnsureCommandBuffer()) {
    return false;
  }
  texture_cache_->LoadPassSplittingTexturesBeforePass();
  MTL::RenderPassDescriptor* const pass_descriptor =
      render_target_cache_->BeginPass(
          GetDrawScissorBottom(), [this]() { return GetDrawVertexBottom(); },
          draw_key, draw_as_translated);
  if (!pass_descriptor) {
    return false;
  }

  // Any draw of the pass may be the first that a query counts, and the
  // visibility buffer has to be on the descriptor before the encoder is
  // created.
  render_encoder_has_zpd_visibility_ = false;
  if (zpd_mode_ != ZPDMode::kFake && !zpd_force_fake_fallback_) {
    EnsureQueryResources();
    if (IsQueryPoolReady()) {
      render_encoder_has_zpd_visibility_ = true;
      pass_descriptor->setVisibilityResultBuffer(
          zpd_visibility_pool_->visibility_buffer());
      // Slots from earlier passes may still await CPU readback. The accumulate
      // result type keeps them across passes; otherwise the pool copies each
      // pass's slots to readback storage when EndRenderEncoder ends the pass.
      if (__builtin_available(macOS 26.0, iOS 26.0, *)) {
        pass_descriptor->setVisibilityResultType(
            zpd_visibility_pool_->uses_accumulation()
                ? MTL::VisibilityResultTypeAccumulate
                : MTL::VisibilityResultTypeReset);
      }
    }
  }

  EndSharedComputeEncoder();
  DrainEncodeQueue();
#if XE_PLATFORM_IOS
  if (pass_observer_) {
    pass_observer_->BeginPass(pass_descriptor);
  }
#endif
  // Note: renderCommandEncoder() returns an autoreleased object, we must
  // retain it.
  current_render_encoder_ =
      current_command_buffer_->renderCommandEncoder(pass_descriptor);
  render_encoder_frame_draw_index_ = frame_draw_index_;
  if (!current_render_encoder_) {
    render_encoder_has_zpd_visibility_ = false;
    render_target_cache_->AbandonPass();
    return false;
  }
  current_render_encoder_->retain();
  render_enc_.Attach(current_render_encoder_);
  render_encoder_shared_memory_hazards_.Begin(shared_memory_->hazards(),
                                              current_command_buffer_,
                                              current_render_encoder_);
  render_encoder_shared_memory_hazards_.SetRenderProxy(&render_enc_);
  if (debug_labels_) {
    current_render_encoder_->setLabel(
        NS::String::string("XeniaRenderEncoder", NS::UTF8StringEncoding));
  }
  return true;
}

void MetalCommandProcessor::EncodePassHead(bool draw_as_translated) {
  if (!render_target_cache_->PreparePassHead(draw_as_translated)) {
    return;
  }
  // An occlusion query already counting on this encoder would count these draws
  // too. Closing the segment makes the next draw reopen it on a fresh pool
  // slot, the only legal way to resume counting mid-encoder.
  CloseQuerySegment();
  render_enc_.setCullMode(MTL::CullModeNone);
  render_enc_.setTriangleFillMode(MTL::TriangleFillModeFill);
  render_enc_.setDepthBias(0.0f, 0.0f, 0.0f);
  render_enc_.setDepthClipMode(MTL::DepthClipModeClip);
  render_enc_.setStencilReferenceValues(0, 0);
  DrainEncodeQueue();
  render_target_cache_->EncodePassHead(current_render_encoder_);
  ++render_encoder_state_changes_;
  MetalRenderEncoderProxy::State& state = render_enc_.state();
  state.viewport.reset();
  state.scissor.reset();
  state.pipeline.reset();
  state.depth_stencil.reset();
  state.stencil_references.reset();
  state.vertex_buffers = {};
  state.fragment_buffers = {};
}

bool MetalCommandProcessor::AcquireSpirvArgumentBufferSlice(
    uint32_t bytes, uint32_t alignment, MTL::Buffer** buffer_out,
    NS::UInteger* offset_out, bool gpu_written, uint8_t** mapping_out,
    uint64_t* gpu_address_out) {
  *buffer_out = nullptr;
  *offset_out = 0;
  if (!current_command_buffer_ || bytes == 0) {
    return false;
  }

  // In the order of use, the last one is being filled.
  std::vector<SubmissionPage>& pages = submission_pages_[gpu_written];
  size_t slice_offset =
      pages.empty() ? 0
                    : xe::round_up(pages.back().used, size_t(alignment), false);
  if (pages.empty() || pages.back().submission != submission_current_ ||
      slice_offset + bytes > pages.back().bytes) {
    constexpr size_t kMinPageBytes = 1024 * 1024;
    const size_t page_bytes = std::max(kMinPageBytes, size_t(bytes));
    const uint64_t completed = GetCompletedSubmission();
    auto it = std::find_if(
        pages.begin(), pages.end(), [&](const SubmissionPage& page) {
          return page.submission <= completed && page.bytes >= page_bytes;
        });
    if (it != pages.end()) {
      std::rotate(it, it + 1, pages.end());
    } else {
      auto buffer = NS::TransferPtr(
          device_->newBuffer(page_bytes, MTL::ResourceStorageModeShared));
      if (!buffer) {
        return false;
      }
      pages.push_back({buffer, static_cast<uint8_t*>(buffer->contents()),
                       uint64_t(buffer->gpuAddress()), page_bytes});
    }
    pages.back().submission = submission_current_;
    slice_offset = 0;
  }
  SubmissionPage& page = pages.back();
  page.used = slice_offset + bytes;
  *buffer_out = page.buffer.get();
  *offset_out = NS::UInteger(slice_offset);
  if (mapping_out) {
    *mapping_out = page.contents + slice_offset;
  }
  if (gpu_address_out) {
    *gpu_address_out = page.gpu_address + slice_offset;
  }
  return true;
}

void MetalCommandProcessor::EndCommandBuffer(CommandBufferKind next_kind) {
  DrainEncodeQueue();
  // Before the commit: export output of this command buffer goes under the
  // read watch while its owners can still name this submission.
  FlushMemexportWatchRanges();
  pipeline_cache_->FlushStorageIfNeeded();
#if XE_PLATFORM_IOS && !XE_PLATFORM_MACCATALYST
  pipeline_cache_->MaybeSavePipelineArchive();
#endif  // XE_PLATFORM_IOS
  if (current_command_buffer_) {
    next_submission_kind_ = next_kind;
  }
  primary_end_commit_at_pass_end_ = false;
  if (next_kind == CommandBufferKind::kSubmissionWait) {
    commit_after_drain_armed_ = true;
  } else if (current_command_buffer_) {
    commit_after_drain_armed_ = false;
  }
  texture_cache_->FlushDeferredLoads();
  EndRenderEncoder();

  if (current_command_buffer_) {
    // Texture loads that need nothing from this command buffer run before it.
    texture_cache_->CommitLoadsAhead();
    CommitTessPrepAhead();
    // What it caches is in pages of this submission.
    argument_binder_.ResetUploadCaches();
    if (!adaptive_fence_tests_.empty()) {
      AdaptiveJudgeFenceTests();
    }
    if (!command_buffer_fences_.empty()) {
      std::lock_guard<std::mutex> lock(submitted_fences_mutex_);
      submitted_fences_.emplace_back(submission_current_,
                                     std::exchange(command_buffer_fences_, {}));
    }
    resolve_writes_.Reset();
    current_command_buffer_->commit();
    current_command_buffer_->release();
    current_command_buffer_ = nullptr;
    shared_memory_->hazards().Retire();
    // Resolves recorded into it can now be waited for from a fault, so the
    // watches reads racing them used up are armed again.
    resolve_submitted_through_.store(submission_current_,
                                     std::memory_order_release);
    OnResolveSubmissionEnded();
  }
  copy_resolve_writes_pending_ = false;
  command_buffer_autorelease_pool_.reset();
}

void MetalCommandProcessor::ApplyDepthStencilState(
    bool primitive_polygonal, reg::RB_DEPTHCONTROL normalized_depth_control) {
  SCOPE_profile_cpu_f("gpu");
  const RegisterFile& regs = *register_file_;
  // Only what the pass has the attachments for and the draw uses, so that
  // draws testing the same share a state.
  reg::RB_DEPTHCONTROL control{};
  reg::RB_STENCILREFMASK front{}, back{};
  const MetalRenderTargetCache::RenderPassTextures& textures =
      render_target_cache_->pass_textures();
  if (textures.depth && normalized_depth_control.z_enable) {
    control.z_enable = 1;
    control.z_write_enable = normalized_depth_control.z_write_enable;
    control.zfunc = normalized_depth_control.zfunc;
  }
  if (textures.stencil && normalized_depth_control.stencil_enable) {
    control.stencil_enable = 1;
    front = regs.Get<reg::RB_STENCILREFMASK>();
    // The test of front faces, and in the bits after it that of back faces.
    constexpr uint32_t kFrontMask = 0xFFF << 8, kBackShift = 12;
    control.value |= normalized_depth_control.value & kFrontMask;
    if (primitive_polygonal && normalized_depth_control.backface_enable) {
      control.value |=
          normalized_depth_control.value & (kFrontMask << kBackShift);
      back = regs.Get<reg::RB_STENCILREFMASK>(XE_GPU_REG_RB_STENCILREFMASK_BF);
    } else {
      control.value |= (normalized_depth_control.value & kFrontMask)
                       << kBackShift;
      back = front;
    }
  }

  NS::SharedPtr<MTL::DepthStencilState>& state =
      depth_stencil_state_cache_[std::array{
          control.value,
          uint32_t(front.stencilmask | (front.stencilwritemask << 8) |
                   (back.stencilmask << 16) | (back.stencilwritemask << 24))}];
  if (!state) {
    auto descriptor =
        NS::TransferPtr(MTL::DepthStencilDescriptor::alloc()->init());
    // The guest's values of the functions and operations are Metal's.
    descriptor->setDepthCompareFunction(
        control.z_enable ? MTL::CompareFunction(control.zfunc)
                         : MTL::CompareFunctionAlways);
    descriptor->setDepthWriteEnabled(control.z_write_enable != 0);
    if (control.stencil_enable) {
      auto describe = [](reg::RB_STENCILREFMASK masks,
                         xenos::CompareFunction func, xenos::StencilOp fail,
                         xenos::StencilOp depth_fail, xenos::StencilOp pass) {
        NS::SharedPtr<MTL::StencilDescriptor> face =
            NS::TransferPtr(MTL::StencilDescriptor::alloc()->init());
        face->setStencilCompareFunction(MTL::CompareFunction(func));
        face->setStencilFailureOperation(MTL::StencilOperation(fail));
        face->setDepthFailureOperation(MTL::StencilOperation(depth_fail));
        face->setDepthStencilPassOperation(MTL::StencilOperation(pass));
        face->setReadMask(masks.stencilmask);
        face->setWriteMask(masks.stencilwritemask);
        return face;
      };
      descriptor->setFrontFaceStencil(
          describe(front, control.stencilfunc, control.stencilfail,
                   control.stencilzfail, control.stencilzpass)
              .get());
      descriptor->setBackFaceStencil(
          describe(back, control.stencilfunc_bf, control.stencilfail_bf,
                   control.stencilzfail_bf, control.stencilzpass_bf)
              .get());
    }
    state = NS::TransferPtr(device_->newDepthStencilState(descriptor.get()));
    if (!state) {
      XELOGE("Failed to create Metal depth/stencil state");
      return;
    }
  }
  render_enc_.setDepthStencilState(state.get());
  if (control.stencil_enable) {
    render_enc_.setStencilReferenceValues(front.stencilref, back.stencilref);
  }
}

void MetalCommandProcessor::ApplyRasterizerState(bool primitive_polygonal) {
  SCOPE_profile_cpu_f("gpu");
  const RegisterFile& regs = *register_file_;
  auto pa_su_sc_mode_cntl = regs.Get<reg::PA_SU_SC_MODE_CNTL>();

  MTL::CullMode cull_mode = MTL::CullModeNone;
  if (primitive_polygonal) {
    bool cull_front = pa_su_sc_mode_cntl.cull_front;
    bool cull_back = pa_su_sc_mode_cntl.cull_back;
    if (cull_front && !cull_back) {
      cull_mode = MTL::CullModeFront;
    } else if (cull_back && !cull_front) {
      cull_mode = MTL::CullModeBack;
    }
  }
  MTL::Winding winding = pa_su_sc_mode_cntl.face ? MTL::WindingClockwise
                                                 : MTL::WindingCounterClockwise;

  MTL::TriangleFillMode fill_mode = MTL::TriangleFillModeFill;
  if (primitive_polygonal &&
      pa_su_sc_mode_cntl.poly_mode == xenos::PolygonModeEnable::kDualMode) {
    xenos::PolygonType polygon_type = xenos::PolygonType::kTriangles;
    if (!pa_su_sc_mode_cntl.cull_front) {
      polygon_type =
          std::min(polygon_type, pa_su_sc_mode_cntl.polymode_front_ptype);
    }
    if (!pa_su_sc_mode_cntl.cull_back) {
      polygon_type =
          std::min(polygon_type, pa_su_sc_mode_cntl.polymode_back_ptype);
    }
    if (polygon_type != xenos::PolygonType::kTriangles) {
      fill_mode = MTL::TriangleFillModeLines;
    }
  }

  float polygon_offset_scale = 0.0f;
  float polygon_offset = 0.0f;
  draw_util::GetPreferredFacePolygonOffset(
      regs, primitive_polygonal, polygon_offset_scale, polygon_offset);
  float depth_bias_constant =
      static_cast<float>(draw_util::GetD3D10IntegerPolygonOffset(
          regs.Get<reg::RB_DEPTH_INFO>().depth_format, polygon_offset));
  float depth_bias_slope =
      polygon_offset_scale * xenos::kPolygonOffsetScaleSubpixelUnit;
  if (MetalPipelineCache::NeedsExactFloatDepthBias(regs)) {
    depth_bias_constant = depth_bias_slope = 0.0f;
  }

  MTL::DepthClipMode depth_clip_mode = draw_util::IsDepthClampedAtZPlanes(regs)
                                           ? MTL::DepthClipModeClamp
                                           : MTL::DepthClipModeClip;

  render_enc_.setCullMode(cull_mode);
  render_enc_.setFrontFacingWinding(winding);
  render_enc_.setTriangleFillMode(fill_mode);
  render_enc_.setDepthBias(depth_bias_constant, depth_bias_slope, 0.0f);
  render_enc_.setDepthClipMode(depth_clip_mode);
}

template <typename T>
void MetalCommandProcessor::SetSystemConstant(T& constant, const T& value) {
  static_assert(std::is_trivially_copyable_v<T>);
  if (std::memcmp(&constant, &value, sizeof(T))) {
    std::memcpy(&constant, &value, sizeof(T));
    ++system_constants_version_;
  }
}

void MetalCommandProcessor::UpdateDrawSystemConstants(
    const PrimitiveProcessor::ProcessingResult& primitive_processing_result,
    uint32_t used_texture_mask) {
  SCOPE_profile_cpu_f("gpu");
  const RegisterFile& regs = *register_file_;
  auto& consts = spirv_system_constants_;

  UpdateTextureSystemConstants(used_texture_mask);

  // Window offset carried in the EDRAM bases.
  float window_offset[2] = {};
  if (draw_window_offset_tiles_) {
    auto pa_sc_window_offset = regs.Get<reg::PA_SC_WINDOW_OFFSET>();
    window_offset[0] = float(pa_sc_window_offset.window_x_offset);
    window_offset[1] = float(pa_sc_window_offset.window_y_offset);
  }
  // A pass that takes from a pixel's place and depth where in the world it is,
  // with the camera jittered.
  const auto [jitter_right, jitter_down] =
      scene_upscale_.GetDepthJitter(regs, active_pixel_shader());
  window_offset[0] -= jitter_right;
  window_offset[1] -= jitter_down;
  SetSystemConstant(consts.param_gen_window_offset, window_offset);

  // Vertex index.
  SetSystemConstant(consts.vertex_index_endian,
                    primitive_processing_result.host_shader_index_endian);
  SetSystemConstant(consts.vertex_base_index,
                    int32_t(regs.Get<reg::VGT_INDX_OFFSET>().indx_offset));
  // The count bounds the index loads of the expanded primitives only. Leaving
  // it out of the other draws keeps the constants of draws that differ in
  // nothing but their length.
  const bool is_vs_expansion_draw =
      primitive_processing_result.host_vertex_shader_type ==
          Shader::HostVertexShaderType::kPointListAsTriangleStrip ||
      primitive_processing_result.host_vertex_shader_type ==
          Shader::HostVertexShaderType::kRectangleListAsTriangleStrip;
  SetSystemConstant(consts.vertex_index_count,
                    is_vs_expansion_draw
                        ? primitive_processing_result.guest_draw_vertex_count
                        : uint32_t(0));
  // Vertex index load address (for VS-based primitive expansion).
  SetSystemConstant(
      consts.vertex_index_load_address,
      primitive_processing_result.index_buffer_type ==
              PrimitiveProcessor::ProcessedIndexBufferType::kHostBuiltinForDMA
          ? primitive_processing_result.guest_index_base
          : uint32_t(0));

  static_assert(sizeof(consts.draw_exact_estimates) ==
                MetalPipelineCache::kDrawExactEstimatesSize);
  SetSystemConstant(consts.draw_exact_estimates,
                    *reinterpret_cast<const float (*)[4]>(
                        pipeline_cache_->draw_exact_estimates()));
}

void MetalCommandProcessor::UpdateTextureSystemConstants(
    uint32_t used_texture_mask) {
  // Everything below is made of the fetch constants and of the bindings the
  // texture cache made of them.
  if (texture_constants_mask_ == used_texture_mask &&
      texture_constants_fetch_changes_ == fetch_constant_changes_ &&
      texture_constants_binding_updates_ ==
          texture_cache_->binding_update_count()) {
    return;
  }
  const RegisterFile& regs = *register_file_;
  auto& consts = spirv_system_constants_;
  // Textures no longer used go back to zero.
  uint32_t textures_remaining = texture_constants_mask_ | used_texture_mask;
  texture_constants_mask_ = used_texture_mask;
  texture_constants_fetch_changes_ = fetch_constant_changes_;
  texture_constants_binding_updates_ = texture_cache_->binding_update_count();

  uint32_t i;
  while (xe::bit_scan_forward(textures_remaining, &i)) {
    textures_remaining &= ~(UINT32_C(1) << i);
    uint32_t swizzled_signs = 0;
    uint32_t host_swizzle = 0;
    uint32_t integer_scale_bits = 0;
    float epsilon_over_size[2] = {};
    float lod_gradient[4] = {};
    if (used_texture_mask & (UINT32_C(1) << i)) {
      swizzled_signs = texture_cache_->GetActiveTextureSwizzledSigns(i);
      host_swizzle = texture_cache_->GetActiveTextureHostSwizzle(i) & 0xFFF;
      // Integer num_format scale, plus bit 24 for normalized rounding.
      integer_scale_bits = texture_cache_->GetActiveIntegerScaleBits(i);
      // Epsilon over width and height for the normalized 2D and cube fetches.
      const xenos::xe_gpu_texture_fetch_t fetch = regs.GetTextureFetch(i);
      epsilon_over_size[0] =
          kTextureCoordEpsilon / float(fetch.size_2d.width + 1);
      epsilon_over_size[1] =
          kTextureCoordEpsilon / float(fetch.size_2d.height + 1);
      // Fetch constant LOD bias and gradient exponent biases, decoded from
      // the word 4 the way the shader would (exact conversions).
      lod_gradient[0] = float(fetch.lod_bias) * (1.0f / 32.0f);
      lod_gradient[1] = float(fetch.grad_exp_adjust_h);
      lod_gradient[2] = float(fetch.grad_exp_adjust_v);
    }

    // Swizzled signs: 8 bits per texture, 4 textures per uint32.
    const uint32_t signs_shift = 8 * (i & 3);
    uint32_t& signs_word = consts.texture_swizzled_signs[i >> 2];
    SetSystemConstant(signs_word,
                      (signs_word & ~(UINT32_C(0xFF) << signs_shift)) |
                          (swizzled_signs << signs_shift));
    // Host swizzles: 12 bits per texture, 2 textures per uint32.
    const uint32_t swizzle_shift = 12 * (i & 1);
    uint32_t& swizzle_word = consts.texture_swizzles[i >> 1];
    SetSystemConstant(swizzle_word,
                      (swizzle_word & ~(UINT32_C(0xFFF) << swizzle_shift)) |
                          (host_swizzle << swizzle_shift));
    SetSystemConstant(consts.texture_integer_scale_bits[i], integer_scale_bits);
    float* const epsilon_constants =
        &consts.texture_coord_epsilon_over_size[i >> 1][(i & 1) * 2];
    SetSystemConstant(epsilon_constants[0], epsilon_over_size[0]);
    SetSystemConstant(epsilon_constants[1], epsilon_over_size[1]);
    SetSystemConstant(consts.texture_fetch_lod_gradient[i], lod_gradient);
  }
}

void MetalCommandProcessor::UpdateStateSystemConstants(
    const PrimitiveProcessor::ProcessingResult& primitive_processing_result,
    bool primitive_polygonal, const draw_util::ViewportInfo& viewport_info) {
  SCOPE_profile_cpu_f("gpu");
  const RegisterFile& regs = *register_file_;
  auto pa_cl_vte_cntl = regs.Get<reg::PA_CL_VTE_CNTL>();
  auto rb_colorcontrol = regs.Get<reg::RB_COLORCONTROL>();
  auto rb_depth_info = regs.Get<reg::RB_DEPTH_INFO>();
  auto rb_surface_info = regs.Get<reg::RB_SURFACE_INFO>();
  auto vgt_draw_initiator = regs.Get<reg::VGT_DRAW_INITIATOR>();
  auto& consts = spirv_system_constants_;

  const auto pa_su_sc_mode_cntl = regs.Get<reg::PA_SU_SC_MODE_CNTL>();
  const bool exact_polygon_offset =
      MetalPipelineCache::NeedsExactFloatDepthBias(regs);
  auto set_polygon_offset = [&](float& constant, bool face_enable,
                                uint32_t register_index, float factor) {
    SetSystemConstant(constant, exact_polygon_offset && face_enable
                                    ? regs.Get<float>(register_index) * factor
                                    : 0.0f);
  };
  set_polygon_offset(consts.edram_poly_offset_front_scale,
                     pa_su_sc_mode_cntl.poly_offset_front_enable,
                     XE_GPU_REG_PA_SU_POLY_OFFSET_FRONT_SCALE,
                     xenos::kPolygonOffsetScaleSubpixelUnit);
  set_polygon_offset(consts.edram_poly_offset_front_offset,
                     pa_su_sc_mode_cntl.poly_offset_front_enable,
                     XE_GPU_REG_PA_SU_POLY_OFFSET_FRONT_OFFSET, 0.5f);
  set_polygon_offset(consts.edram_poly_offset_back_scale,
                     pa_su_sc_mode_cntl.poly_offset_back_enable,
                     XE_GPU_REG_PA_SU_POLY_OFFSET_BACK_SCALE,
                     xenos::kPolygonOffsetScaleSubpixelUnit);
  set_polygon_offset(consts.edram_poly_offset_back_offset,
                     pa_su_sc_mode_cntl.poly_offset_back_enable,
                     XE_GPU_REG_PA_SU_POLY_OFFSET_BACK_OFFSET, 0.5f);

  uint32_t flags = 0;

  // Coordinate format.
  if (pa_cl_vte_cntl.vtx_xy_fmt) {
    flags |= SpirvShaderTranslator::kSysFlag_XYDividedByW;
  }
  if (pa_cl_vte_cntl.vtx_z_fmt) {
    flags |= SpirvShaderTranslator::kSysFlag_ZDividedByW;
  }
  if (pa_cl_vte_cntl.vtx_w0_fmt) {
    flags |= SpirvShaderTranslator::kSysFlag_WNotReciprocal;
  }

  // Primitive type.
  if (primitive_polygonal) {
    flags |= SpirvShaderTranslator::kSysFlag_PrimitivePolygonal;
  }
  if (draw_util::IsPrimitiveLine(regs)) {
    flags |= SpirvShaderTranslator::kSysFlag_PrimitiveLine;
  }

  // MSAA sample count.
  flags |= uint32_t(rb_surface_info.msaa_samples)
           << SpirvShaderTranslator::kSysFlag_MsaaSamples_Shift;

  // Depth format.
  if (rb_depth_info.depth_format == xenos::DepthRenderTargetFormat::kD24FS8) {
    flags |= SpirvShaderTranslator::kSysFlag_DepthFloat24;
  }

  // The flags are the bits of the comparison function.
  xenos::CompareFunction alpha_test_function =
      rb_colorcontrol.alpha_test_enable ? rb_colorcontrol.alpha_func
                                        : xenos::CompareFunction::kAlways;
  flags |= uint32_t(alpha_test_function)
           << SpirvShaderTranslator::kSysFlag_AlphaPassIfLess_Shift;

  for (uint32_t i = 0; i < xenos::kMaxColorRenderTargets; ++i) {
    const auto color_info = regs.Get<reg::RB_COLOR_INFO>(
        reg::RB_COLOR_INFO::rt_register_indices[i]);
    // 8_8_8_8_GAMMA is encoded by the shader.
    if (color_info.color_format ==
        xenos::ColorRenderTargetFormat::k_8_8_8_8_GAMMA) {
      flags |= SpirvShaderTranslator::kSysFlag_ConvertColor0ToGamma << i;
    }
    float exp_bias_scale = std::bit_cast<float>(
        INT32_C(0x3F800000) + (int32_t(color_info.color_exp_bias) << 23));
    if (MetalRenderTargetCache::IsFixed16Format(color_info.color_format)) {
      // The shader encodes the EDRAM's bits itself: a negative scale marks the
      // target (SpirvShaderTranslator::Features::host_render_target_fixed16).
      exp_bias_scale = -exp_bias_scale;
    }
    SetSystemConstant(consts.color_exp_bias[i], exp_bias_scale);
  }

  // Vertex index loading for VS-based primitive expansion (point sprites,
  // rectangle lists).  When the primitive processor builds a host-side
  // index buffer for DMA-based VS expansion the shader must load the
  // original guest vertex index from shared memory.
  if (primitive_processing_result.index_buffer_type ==
      PrimitiveProcessor::ProcessedIndexBufferType::kHostBuiltinForDMA) {
    flags |= SpirvShaderTranslator::kSysFlag_ComputeOrPrimitiveVertexIndexLoad;
    if (vgt_draw_initiator.index_size == xenos::IndexFormat::kInt32) {
      flags |= SpirvShaderTranslator::
          kSysFlag_ComputeOrPrimitiveVertexIndexLoad32Bit;
    }
  }

  SetSystemConstant(consts.flags, flags);

  // NDC scale/offset.
  static_assert(sizeof(consts.ndc_scale) == sizeof(viewport_info.ndc_scale) &&
                sizeof(consts.ndc_offset) == sizeof(viewport_info.ndc_offset));
  SetSystemConstant(consts.ndc_scale, viewport_info.ndc_scale);
  SetSystemConstant(consts.ndc_offset, viewport_info.ndc_offset);

  auto pa_su_point_size = regs.Get<reg::PA_SU_POINT_SIZE>();
  auto pa_su_point_minmax = regs.Get<reg::PA_SU_POINT_MINMAX>();
  SetSystemConstant(consts.point_vertex_diameter_min,
                    float(pa_su_point_minmax.min_size) * (2.0f / 16.0f));
  SetSystemConstant(consts.point_vertex_diameter_max,
                    float(pa_su_point_minmax.max_size) * (2.0f / 16.0f));
  SetSystemConstant(consts.point_constant_diameter[0],
                    float(pa_su_point_size.width) * (2.0f / 16.0f));
  SetSystemConstant(consts.point_constant_diameter[1],
                    float(pa_su_point_size.height) * (2.0f / 16.0f));
  // The NDC is two units across the viewport, and a radius half a diameter.
  SetSystemConstant(
      consts.point_screen_diameter_to_ndc_radius[0],
      1.0f / float(std::max(viewport_info.xy_extent[0], uint32_t(1))));
  // Metal NDC Y increases upward; point T increases downward.
  SetSystemConstant(
      consts.point_screen_diameter_to_ndc_radius[1],
      -1.0f / float(std::max(viewport_info.xy_extent[1], uint32_t(1))));

  // Alpha test reference.
  SetSystemConstant(consts.alpha_test_reference,
                    regs.Get<float>(XE_GPU_REG_RB_ALPHA_REF));

  // Alpha to mask — if enabled, bits 0:7 are sample offsets, bit 8 = 1.
  SetSystemConstant(consts.alpha_to_mask,
                    rb_colorcontrol.alpha_to_mask_enable
                        ? (rb_colorcontrol.value >> 24) | (1 << 8)
                        : uint32_t(0));

  // Targets are blended with it by the encoder or in the pixel shader.
  const float blend_constant[] = {regs.Get<float>(XE_GPU_REG_RB_BLEND_RED),
                                  regs.Get<float>(XE_GPU_REG_RB_BLEND_GREEN),
                                  regs.Get<float>(XE_GPU_REG_RB_BLEND_BLUE),
                                  regs.Get<float>(XE_GPU_REG_RB_BLEND_ALPHA)};
  render_enc_.setBlendColor(blend_constant[0], blend_constant[1],
                            blend_constant[2], blend_constant[3]);
  SetSystemConstant(consts.edram_blend_constant, blend_constant);

  // User clip planes and tessellation constants in the system constants.
  auto pa_cl_clip_cntl = regs.Get<reg::PA_CL_CLIP_CNTL>();
  float user_clip_planes[6][4] = {};
  if (!pa_cl_clip_cntl.clip_disable && pa_cl_clip_cntl.ucp_ena) {
    float* clip_plane_write_ptr = user_clip_planes[0];
    uint32_t clip_planes_remaining = pa_cl_clip_cntl.ucp_ena;
    uint32_t clip_plane_index;
    while (xe::bit_scan_forward(clip_planes_remaining, &clip_plane_index)) {
      clip_planes_remaining &= ~(UINT32_C(1) << clip_plane_index);
      const float* clip_plane_regs = reinterpret_cast<const float*>(
          &regs.values[XE_GPU_REG_PA_CL_UCP_0_X + clip_plane_index * 4]);
      std::memcpy(clip_plane_write_ptr, clip_plane_regs, 4 * sizeof(float));
      clip_plane_write_ptr += 4;
    }
  }
  SetSystemConstant(consts.user_clip_planes, user_clip_planes);
}

#define COMMAND_PROCESSOR MetalCommandProcessor
#include "../pm4_command_processor_implement.h"
#undef COMMAND_PROCESSOR

}  // namespace metal
}  // namespace gpu
}  // namespace xe
