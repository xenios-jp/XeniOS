/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_COMMAND_PROCESSOR_H_
#define XENIA_GPU_COMMAND_PROCESSOR_H_

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <string>
#include <unordered_map>
#include <vector>

#include "xenia/base/math.h"
#include "xenia/base/ring_buffer.h"
#include "xenia/gpu/frame_effects.h"
#include "xenia/gpu/register_file.h"
#include "xenia/gpu/scene_info.h"
#include "xenia/gpu/strip_merge.h"
#include "xenia/gpu/trace_writer.h"
#include "xenia/gpu/xenos.h"
#include "xenia/gpu/xenos_zpd_report.h"
#include "xenia/kernel/xthread.h"
#include "xenia/memory.h"
#include "xenia/ui/presenter.h"

namespace xe {

class ByteStream;

namespace gpu {

enum class GPUSetting {
  ClearMemoryPageState,
  MemexportEnable,
  MemexportAwaitPixelExports,
  MemexportAwaitVertexExports,
  OcclusionQueryVIZ,
};

// Occlusion queries - ZPD report mode.
enum class ZPDMode {
  kFake,     // Fake counter walk, no real GPU queries (fake)
  kFast,     // Real queries, speculative writes biased visible (fast)
  kFastAlt,  // Fast, but replays cached zero deltas too (fast-alt)
  kStrict,   // Real queries, waits before writeback (strict)
};

void SaveGPUSetting(GPUSetting setting, uint64_t value);
bool GetGPUSetting(GPUSetting setting);

// Whether fences, interrupts and coherency requests wait for memory export from
// these shader stages. Other output holds back fences and interrupts where the
// backend can hold them.
bool IsMemexportAwaited(bool used_vertex, bool used_pixel);

// Shared pool capacity for D3D12 and Vulkan.
constexpr uint32_t kQueryPoolCapacity = 8192;

// Contiguous range of query indices for batched resolve/copy operations.
struct ResolveRange {
  uint32_t start;
  uint32_t count;
};

// Clock backstop for strict retire, triggered on the first failed guest wait.
constexpr uint64_t kStrictZPDRetireDeadlineMs = 2;
// The fast modes only need to keep queue growth in check.
constexpr uint64_t kFastZPDRetireDeadlineMs = 250;

// Cap for the fast-mode cached delta map.  Games reuse a small set of report
// addresses so this should never be hit, but prevents unbounded growth if a
// title cycles through unique addresses.  Clearing the cache has no
// correctness impact — it only removes speculative writeback hints.
constexpr size_t kFastZPDCacheMaxEntries = 1024;

class GraphicsSystem;
class RenderTargetCache;
class Shader;

struct SwapState {
  // Lock must be held when changing data in this structure.
  std::mutex mutex;
  // Dimensions of the framebuffer textures. Should match window size.
  uint32_t width = 0;
  uint32_t height = 0;
  // Current front buffer, being drawn to the screen.
  uintptr_t front_buffer_texture = 0;
  // Current back buffer, being updated by the CP.
  uintptr_t back_buffer_texture = 0;
  // Backend data
  void* backend_data = nullptr;
  // Whether the back buffer is dirty and a swap is pending.
  bool pending = false;
};

enum class SwapMode {
  kNormal,
  kIgnored,
};

enum class GammaRampType {
  kUnknown = 0,
  kTable,
  kPWL,
};

class CommandProcessor {
 public:
  using ReportHandle = uint32_t;
  static constexpr ReportHandle kInvalidReportHandle = 0;

 protected:
  RingBuffer
      reader_;  // chrispy: instead of having ringbuffer on stack, have it near
                // the start of the class so we can access it via rel8. This
                // also reduces the number of params we need to pass
  // Converts the reader's host pointer (+ offset) to a guest physical address.
  uint32_t GuestReadPtrOffset(int32_t offset = 0) const;

  // The reader has already consumed the packet header. Its guest address
  // is needed only for tracing. Avoid computing it for every packet when
  // the backend and the address helper are compiled separately.
  void TracePacketStart(uint32_t count) {
    XE_UNLIKELY_IF(trace_writer_.is_open()) {
      trace_writer_.WritePacketStart(GuestReadPtrOffset(-4), count);
    }
  }

 public:
  enum class SwapPostEffect {
    kNone,
    kFxaa,
    kFxaaExtreme,
  };

  CommandProcessor(GraphicsSystem* graphics_system,
                   kernel::KernelState* kernel_state);
  virtual ~CommandProcessor();
  uint32_t counter() const { return counter_; }
  void increment_counter() { counter_++; }

  Shader* active_vertex_shader() const { return active_vertex_shader_; }
  Shader* active_pixel_shader() const { return active_pixel_shader_; }
  uint32_t active_vertex_shader_ucode_address() const {
    return active_vertex_shader_ucode_address_;
  }

  virtual bool Initialize();
  virtual void Shutdown();

  GraphicsSystem* graphics_system() const { return graphics_system_; }

  // Safe from any thread, even while the context is being torn down.
  std::string GetTitleStateSuffix() const;

  // Runs fn on the worker thread, right away if already on it with nothing
  // queued. Callable from any thread.
  void CallInThread(std::function<void()> fn);

  // Dumps the EDRAM contents to a raw file.
  virtual bool DumpEdramSnapshotToFile(const std::filesystem::path& path) {
    return false;
  }

  virtual void ClearCaches();
  virtual void InvalidateGpuMemory();

  // The extended EDRAM (cvar edram_tile_count), for titles patched to draw
  // frames larger than 10 MB holds. Switching drops what the EDRAM holds, so
  // it's for before the title draws anything.
  virtual bool SupportsExtendedEdram() const { return false; }
  virtual void SetExtendedEdram(bool extended) {}
  virtual void SetSceneInfo(const std::optional<SceneInfo>& scene) {}
  // After it: the drawing steps the title's patches add to its frame.
  virtual void SetFrameEffects(const FrameEffects& effects) {}
  virtual void ClearReadbackBuffers();

  TraceWriter& trace_writer() { return trace_writer_; }

  // Whether resolve output reaches guest RAM when the CPU accesses it.
  bool IsReadbackResolveEnabled() const;

  // Get cached ZPD mode (avoids string parsing every frame).
  ZPDMode GetZPDMode() const { return cached_zpd_mode_; }
  // Set ZPD mode (updates both cvar and cached value). Callable from any
  // thread, the query state switches over on the command processor thread.
  void SetZPDMode(ZPDMode mode);
  // Switches to the mode the occlusion_query cvar names, on the worker thread,
  // so a changed setting applies to the running game. Call it from the thread
  // that changed the cvar.
  void ReloadZPDMode();

  // "Desired" is for the external thread managing the post-processing effect.
  SwapPostEffect GetDesiredSwapPostEffect() const {
    return swap_post_effect_desired_;
  }
  void SetDesiredSwapPostEffect(SwapPostEffect swap_post_effect);
  // Implementations must not make assumptions that the front buffer will
  // necessarily be a resolve destination - it may be a texture generated by any
  // means like written to by the CPU or loaded from a file (the disclaimer
  // screen right in the beginning of 4D530AA4 is not a resolved render target,
  // for instance).
  virtual void IssueSwap(uint32_t frontbuffer_ptr, uint32_t frontbuffer_width,
                         uint32_t frontbuffer_height) {}

  // Throttle presentation based on framerate_limit cvar.
  // Called before IssueSwap to hold a frame until it's due under the host
  // frame rate limit.
  void ThrottlePresentation();
  // framerate_limit, lowered to the screen's rate with framerate_limit_screen;
  // 0 for none.
  uint32_t GetFramerateLimit();

  // May be called not only from the command processor thread when the command
  // processor is paused, and the termination of this function may be explicitly
  // awaited.
  virtual void InitializeShaderStorage(
      const std::filesystem::path& cache_root, uint32_t title_id, bool blocking,
      std::function<void()> completion_callback = nullptr);

  virtual void RequestFrameTrace(const std::filesystem::path& root_path);
  // Sets the frame numbers to capture as frame traces, counted by the swaps
  // before them. Must be called before Initialize.
  void SetTraceFrameNumbers(const std::filesystem::path& root_path,
                            std::vector<uint32_t> frame_numbers);
  virtual void BeginTracing(const std::filesystem::path& root_path);
  virtual void EndTracing();
  // Safe from any thread, the writer is closed on the next swap.
  void RequestEndTracing() { trace_state_ = TraceState::kDisabled; }
  bool is_tracing_stream() const {
    return trace_state_ == TraceState::kStreaming;
  }

  // Complete queued accesses before playback overwrites aliased guest RAM.
  virtual void TracePlaybackWillWriteMemory(uint32_t base_ptr,
                                            uint32_t length) {}
  virtual void TracePlaybackWroteMemory(uint32_t base_ptr, uint32_t length) = 0;
  // Whether playback may leave guest RAM it would rewrite with the same data
  // as it is: nothing queued on the GPU writes there.
  virtual bool TracePlaybackCanSkipUnchangedWrite(uint32_t base_ptr,
                                                  uint32_t length) {
    return false;
  }

  // Shadowed by backends that route memory export through guest RAM (see
  // command_processor_memexport.inc). A no-op where export output never
  // reaches the CPU.
  void AwaitMemexportForCoherency(uint32_t base_bytes, uint32_t size_bytes) {}
  // Called before the command processor lets the guest see that the GPU got
  // past earlier commands - a fence, memory write, interrupt or scratch
  // register write-back - by backends that must have submitted what the guest
  // may then touch (see command_processor_resolve_readwatch.inc).
  // Guest code that may write what a WAIT_REG_MEM memory poll waits for has
  // run (a graphics interrupt callback returned), from any thread.
  void NotifyGuestCallbackRan();
  virtual void SubmitResolvesForGuestSync() {}
  // Called at every guest sync point, before SubmitResolvesForGuestSync
  // submits (or finds nothing to submit).
  virtual void OnResolveGuestSync() {}
  // Called at a shader-done fence, which doesn't submit watched resolves
  // itself, before it is encoded: the backend may still submit them.
  virtual void SubmitResolvesAtGpuFence() {}
  // Called before a conditional write reads guest memory, which may be GPU
  // output, by backends whose GPU output reaches guest RAM only once its
  // submission completes: the command processor can't be held back like the
  // guest, so this waits.
  virtual void AwaitGpuWritesBeforeGuestRead() {}
  // Called on the command processor thread before it reads or writes guest
  // memory itself (through the physical view, which no access watch guards):
  // waits for GPU output recorded into these pages that hasn't reached guest
  // RAM yet, where signals aren't held behind it (output under a read watch).
  // The read then sees it, and the write lands over it.
  virtual void AwaitGpuWritesTo(uint32_t physical_address, uint32_t length) {}
  // The submission whose GPU output other than export output - which
  // TakeMemexportSignalSubmission covers - fences and interrupts are held back
  // behind, or 0 if it has completed.
  virtual uint64_t GetHeldGpuWritesSubmission() { return 0; }
  // Shadowed by backends that publish shader-done writes on the GPU timeline.
  // False leaves publication to the existing CPU store below the packet hook.
  bool TryWriteShaderDoneFence(uint32_t address, uint32_t value) {
    return false;
  }

  void RestoreRegisters(uint32_t first_register,
                        const uint32_t* register_values,
                        uint32_t register_count, bool execute_callbacks);
  void RestoreGammaRamp(
      const reg::DC_LUT_30_COLOR* new_gamma_ramp_256_entry_table,
      const reg::DC_LUT_PWL_DATA* new_gamma_ramp_pwl_rgb,
      uint32_t new_gamma_ramp_rw_component);
  virtual void RestoreEdramSnapshot(const void* snapshot,
                                    size_t size_bytes) = 0;

  void InitializeRingBuffer(uint32_t ptr, uint32_t size_log2);
  void EnableReadPointerWriteBack(uint32_t ptr, uint32_t block_size_log2);

  void UpdateWritePointer(uint32_t value);

  // From a CPU thread of the guest that changed a register itself.
  void OnRegisterWrittenByCpu() {
    registers_written_by_cpu_.store(true, std::memory_order_release);
  }

  void LogRegisterSet(uint32_t register_index, uint32_t value);
  void LogRegisterSets(uint32_t base_register_index, const uint32_t* values,
                       uint32_t n_values);

  bool is_paused() const { return paused_; }
  void Pause();
  void Resume();

  bool Save(ByteStream* stream);
  bool Restore(ByteStream* stream);

 protected:
  struct IndexBufferInfo {
    xenos::IndexFormat format = xenos::IndexFormat::kInt16;
    xenos::Endian endianness = xenos::Endian::kNone;
    uint32_t count = 0;
    uint32_t guest_base = 0;
    size_t length = 0;
  };

  // RenderTargetCache::GetOneOffPassWaitReason for the draw being executed.
  const char* GetOneOffPassWaitReason(
      RenderTargetCache& render_target_cache, uint64_t frame,
      reg::RB_DEPTHCONTROL normalized_depth_control,
      uint32_t normalized_color_mask) const;

  static constexpr uint32_t kReadbackBufferSizeIncrement = 16 * 1024 * 1024;

  // A staging buffer unused for this many frames is released.
  static constexpr uint64_t kReadbackBufferEvictionAgeFrames = 60;

  // Progressive alignment for readback buffers to avoid wasting memory
  static inline uint32_t AlignReadbackBufferSize(uint32_t size) {
    if (size < 1 * 1024 * 1024) {
      return xe::align(size, 256u * 1024u);  // 256KB for < 1MB
    } else if (size < 4 * 1024 * 1024) {
      return xe::align(size, 1u * 1024u * 1024u);  // 1MB for < 4MB
    } else {
      return xe::align(size, kReadbackBufferSizeIncrement);  // 16MB for >= 4MB
    }
  }

  // Generate a cache key for a specific resolve operation
  static inline uint64_t MakeReadbackResolveKey(uint32_t address,
                                                uint32_t length) {
    return (uint64_t(address) << 32) | uint64_t(length);
  }

  // Constants for the shared resolve-downscale compute shader (used by the
  // D3D12 and Vulkan backends to downscale a scaled resolve back to 1x).
  struct ResolveDownscaleConstants {
    uint32_t scale_x;          // 1 to kMaxDrawResolutionScaleAlongAxis
    uint32_t scale_y;          // 1 to kMaxDrawResolutionScaleAlongAxis
    uint32_t pixel_size_log2;  // 0=8bit, 1=16bit, 2=32bit, 3=64bit
    uint32_t tile_count;       // Number of 32x32 tiles to process
    // Byte offset into the source buffer. On D3D12 this is 0 (the offset is
    // baked into the source SRV); on Vulkan it is the real byte offset.
    uint32_t source_offset_bytes;
    // When non-zero, apply half-pixel offset correction by sampling from
    // (scale/2, scale/2) within each scaled block instead of (0, 0).
    uint32_t half_pixel_offset;
  };

  void WorkerThreadMain();
  bool HasPendingFunctions() const;
  void RunPendingFunctions();
  virtual bool SetupContext() = 0;
  virtual void ShutdownContext() = 0;
  // Built once the context is set up, and kept until it shuts down.
  virtual std::string MakeTitleStateSuffix() const { return {}; }
  // rarely needed, most register writes have no special logic here
  XE_NOINLINE
  void HandleSpecialRegisterWrite(uint32_t index, uint32_t value);

  virtual void WriteRegister(uint32_t index, uint32_t value);
  // After register values were replaced without WriteRegister (a trace's
  // register snapshot restored without callbacks).
  virtual void OnRegistersReplaced() {}
  // Whether a CPU thread of the guest has changed registers without
  // WriteRegister since the last call (OnRegisterWrittenByCpu).
  bool TakeRegistersWrittenByCpu() {
    return registers_written_by_cpu_.load(std::memory_order_relaxed) &&
           registers_written_by_cpu_.exchange(false, std::memory_order_acquire);
  }

  // mem has big-endian register values
  XE_FORCEINLINE
  virtual void WriteRegistersFromMem(uint32_t start_index, uint32_t* base,
                                     uint32_t num_registers);

  XE_FORCEINLINE
  virtual void WriteRegisterRangeFromRing(xe::RingBuffer* ring, uint32_t base,
                                          uint32_t num_registers);

  XE_NOINLINE
  void WriteOneRegisterFromRing(
      uint32_t base,
      uint32_t
          num_times);  // repeatedly write a value to one register, presumably a
                       // register with special handling for writes

  void WriteALURangeFromRing(xe::RingBuffer* ring, uint32_t base,
                             uint32_t num_times);

  void WriteFetchRangeFromRing(xe::RingBuffer* ring, uint32_t base,
                               uint32_t num_times);

  void WriteBoolRangeFromRing(xe::RingBuffer* ring, uint32_t base,
                              uint32_t num_times);

  void WriteLoopRangeFromRing(xe::RingBuffer* ring, uint32_t base,
                              uint32_t num_times);

  void WriteREGISTERSRangeFromRing(xe::RingBuffer* ring, uint32_t base,
                                   uint32_t num_times);

  void WriteALURangeFromMem(uint32_t start_index, uint32_t* base,
                            uint32_t num_registers);

  void WriteFetchRangeFromMem(uint32_t start_index, uint32_t* base,
                              uint32_t num_registers);

  void WriteBoolRangeFromMem(uint32_t start_index, uint32_t* base,
                             uint32_t num_registers);

  void WriteLoopRangeFromMem(uint32_t start_index, uint32_t* base,
                             uint32_t num_registers);

  void WriteREGISTERSRangeFromMem(uint32_t start_index, uint32_t* base,
                                  uint32_t num_registers);

  const reg::DC_LUT_30_COLOR* gamma_ramp_256_entry_table() const {
    return gamma_ramp_256_entry_table_;
  }
  const reg::DC_LUT_PWL_DATA* gamma_ramp_pwl_rgb() const {
    return gamma_ramp_pwl_rgb_[0];
  }
  virtual void OnGammaRamp256EntryTableValueWritten() {}
  virtual void OnGammaRampPWLValueWritten() {}

  virtual void MakeCoherent();
  virtual void PrepareForWait();
  virtual void ReturnFromWait();
  // Around one wait of the command processor thread on the guest: with the
  // ring empty, or in a WAIT_REG_MEM from its first unsatisfied poll to the
  // poll that's satisfied. Never per draw.
  virtual void OnGuestWaitBegin() {}
  virtual void OnGuestWaitEnd() {}
  // Before the first poll of an unsatisfied short-delay WAIT_REG_MEM on
  // memory, for backends that hold GPU work that may produce the value in an
  // unsubmitted batch.
  virtual void SubmitBeforeShortMemoryPoll() {}
  // For a WAIT_REG_MEM memory poll that has to wait: blocks until a guest
  // callback has run since guest_callback_seq() returned seen, or for the
  // timeout. Returns whether a callback ended the wait.
  uint64_t guest_callback_seq() const {
    return guest_callback_seq_.load(std::memory_order_acquire);
  }
  bool WaitForGuestCallback(uint64_t seen, std::chrono::microseconds timeout);
  std::mutex guest_callback_mutex_;
  std::condition_variable guest_callback_cond_;
  std::atomic<uint64_t> guest_callback_seq_{0};
  // Waited memory polls in a row that a timeout ended, not a callback: the
  // writer is then a guest thread, and the poll checks more often.
  uint32_t poll_wake_misses_ = 0;

  virtual void PollCompletedSubmission() {}

  // Used by strict ZPD to distinguish normal in flight latency from a
  // genuinely stuck report.
  virtual uint64_t GetCompletedSubmission() const { return 0; }

  // At a fence, interrupt or wait for idle: the submission whose completion
  // puts the export output ahead of it in guest RAM, or 0 once it is there,
  // which may take a wait. See command_processor_memexport.inc.
  virtual uint64_t TakeMemexportSignalSubmission() { return 0; }
  // Ends a submission held-back signals wait for if it is still being
  // recorded.
  virtual void EndSubmissionForHeldSignals(uint64_t submission) {}
  // Waits for a submission held-back signals wait for, ending it first if it is
  // still being recorded.
  virtual void AwaitSubmissionForHeldSignals(uint64_t submission) {}

  // Fences and interrupts, which the guest takes as the GPU being past the
  // commands before them. One is held back until export output ahead of it is
  // in guest RAM. Later ones wait behind it so the guest sees them in order.
  // value is in guest byte order. physical_address is where the fence lands,
  // whichever view destination points through.
  void WriteGuestFence(uint8_t* destination, uint32_t physical_address,
                       uint32_t value);
  void DispatchGuestInterrupt(uint32_t cpu_mask);
  // Performs held-back signals whose submission has completed, awaiting any
  // held for too long.
  void PerformCompletedHeldSignals();
  // Same, first ending the submission they wait for if it is still being
  // recorded, for when something may be waiting for one.
  void SubmitHeldSignals();
  // Performs held-back signals up to the last one writing physical_address,
  // waiting for the GPU so the command processor can read it.
  void AwaitHeldSignalsWriting(uint32_t physical_address);
  // Waits for export output and performs all held-back signals.
  void AwaitHeldSignalsAndMemexport();

  virtual void OnPrimaryBufferEnd() {}

  // TODO(boma): Add tracking for VIZ & EXT queries.
  enum class QueryOpenResult {
    kOpened,
    kDeferred,
    kPoolExhausted,
    kFailed,
  };

  // One EVENT_WRITE_ZPD. Measures the host query segments since the previous
  // report and owes the guest one write of the running counter. Reports
  // retire strictly in stream order.
  struct ZPDReport {
    ReportHandle handle = kInvalidReportHandle;
    // Set by the event that ends the measurement.
    uint32_t address = 0;
    // Guest sample counts. Each segment is normalized by its own scale area
    // when it resolves.
    XenosZPDReport delta;
    // Submission containing the most recently closed segment's resolve.
    uint64_t last_segment_end_submission = 0;
    uint32_t pending_segments = 0;
    // Fast modes write a guess at event time and correct it on retire.
    // The guessed delta is kept so later guesses can be re-based.
    XenosZPDReport speculative_value;
    XenosZPDReport speculative_delta;
    bool speculative = false;
    // The next report ends the query this one starts. The guest subtracts this
    // value from that one, and it may already have read it.
    bool starts_query = false;
    // Fast modes: a draw it counts was skipped or drawn through a placeholder
    // while its shaders compiled, so the measured delta is wrong either way.
    // It retires with the guess written at event time.
    bool inexact = false;
    // For strict, when a report holds the D3D sentinel.
    // Only these are worth blocking a wait for.
    bool awaited = false;
  };

  static constexpr uint64_t kInvalidVIZGeneration = 0;
  struct VIZQueryHandle {
    uint32_t id = 0;
    uint64_t generation = kInvalidVIZGeneration;
  };

  // Host query segment open for the ZPD report and/or VIZ ID currently being
  // measured. Both read the same resolve.
  struct ActiveQuerySegment {
    uint32_t scale_area = 0;
    bool segment_active = false;
    bool segment_pending_begin = false;
    bool count_total = false;
    bool hybrid = false;
    bool report = false;
    VIZQueryHandle viz;
    bool survey = false;
    bool report_measuring() const {
      return segment_pending_begin || (segment_active && report);
    }
  };

  // Logged by the backend every 100 frames if ZPD logging cvar is true.
  struct ZPDStats {
    uint64_t reports_queued = 0;
    uint64_t reports_retired = 0;
    uint64_t segments_begun = 0;
    uint64_t segments_ended = 0;
    uint64_t pool_exhausted = 0;
    uint64_t failed = 0;
    // Speculative writes the real delta later disagreed with.
    uint64_t speculative_corrections = 0;
    // Reports force-retired on the backstop deadline with segments unresolved.
    uint64_t retires_abandoned = 0;
    // Strict GPU waits that the guest wrote new commands during, and their
    // total time.
    uint64_t strict_waits_delaying = 0;
    uint64_t strict_waits_delaying_us = 0;
    // Reports that kept their guess because a draw they count didn't draw
    // with its own shaders.
    uint64_t inexact_reports = 0;
    uint64_t last_log_frame = 0;

    void Reset(uint64_t current_frame) {
      *this = {};
      last_log_frame = current_frame;
    }
  };

  virtual void EnsureQueryResources() {}
  virtual void ShutdownQueryResources() {}

  virtual bool IsQueryPoolReady() const { return false; }
  virtual bool CanOpenQuery() const { return true; }

  // Backend acquires a pool slot for the consumers in active_segment_,
  // records BeginQuery, tracks it internally.
  virtual QueryOpenResult OpenQuery(bool can_close_submission) {
    return QueryOpenResult::kFailed;
  }
  // Backend records EndQuery, queues a resolve for the active slot and the
  // VIZ predicate if there's a VIZ consumer. report_handle is invalid without
  // a report consumer.
  virtual bool CloseQuery(ReportHandle report_handle, const VIZQueryHandle& viz,
                          uint64_t& out_submission) {
    return false;
  }
  // Backend drains completed resolves and calls OnZPDQueryResolved and
  // OnVIZQueryResolved for each.
  virtual void PumpQueryResolves() {}
  // Backend waits for all pending segments of report_handle to resolve.
  virtual bool AwaitQueryResolve(ReportHandle report_handle,
                                 uint64_t wait_for_submission) {
    return false;
  }

  // Queues the current interval at report_address and starts the next one.
  void QueueZPDReport(uint32_t report_address);
  // Opens a new host query segment when CanOpenQuery is true.
  void OpenQuerySegment(bool can_close_submission);
  // Closes the current segment at a submission or render pass boundary.
  // The report and VIZ ID stay open and a new segment will open at the next
  // opportunity.
  void CloseQuerySegment();
  void EndZPDFrame() {
    CloseQuerySegment();
    active_segment_.segment_pending_begin = false;
  }
  // Splits the open segment when the draw scale or hybrid query Total counting
  // changes so each segment normalizes with one scale and counts one set of
  // draws, and when the VIZ ID or survey state changes. Also opens a pending
  // segment, once per draw.
  void UpdateQuerySegment(uint32_t scale_area, bool count_total, bool survey);
  // Called by backends when a draw is skipped or drawn through a placeholder
  // while its shaders compile. Strict mode compiles such draws in place
  // instead, so only fast modes get here with a report to mark.
  void NoteZPDDrawInexact() {
    if ((zpd_mode_ == ZPDMode::kFast || zpd_mode_ == ZPDMode::kFastAlt) &&
        zpd_current_report_.handle != kInvalidReportHandle) {
      zpd_current_report_.inexact = true;
    }
  }

  // Called by backends when a host query resolve completes.
  // Accumulates the normalized sample counts into the report.
  void OnZPDQueryResolved(ReportHandle report_handle,
                          const XenosZPDReport& raw_counts,
                          uint32_t scale_area);
  // Queued or current report, nullptr once retired. Handles are issued in
  // order, so the queue is indexed by the front handle.
  ZPDReport* FindZPDReport(ReportHandle report_handle);
  // Handles a strict report the guest is waiting on while the ring is empty.
  void PrepareZPDForWait();
  // Called from PrepareForWait and submission boundaries so retired reports
  // reach the guest before it loops again. Fast modes give up on a stuck front
  // report after kFastZPDRetireDeadlineMs.
  void PumpPendingRetire();
  // Changes the mode on the worker thread, retiring reports queued under the
  // old one.
  void ApplyZPDMode(ZPDMode mode);
  // Guest writeback.
  void WriteZPDReport(uint32_t report_address, const XenosZPDReport& value) {
    value.WriteTo(
        memory_->TranslatePhysical<xenos::xe_gpu_depth_sample_counts*>(
            report_address));
  }
  // Replaces the guess of a fast mode, unless the guest has written there since
  // to use the report again.
  void CorrectZPDReport(ZPDReport& report, const XenosZPDReport& value);
  void ResetZPDState() {
    zpd_mode_ = GetZPDMode();
    active_segment_ = {};
    zpd_next_report_handle_ = 1;
    zpd_current_report_ = {};
    zpd_reports_.clear();
    zpd_awaited_report_count_ = 0;
    fast_zpd_report_cached_deltas_.clear();
    zpd_sample_counter_ = {};
    zpd_speculative_sample_counter_ = {};
    fake_zpd_sample_count_ = 0;
    zpd_pending_retire_start_ms_ = 0;
    zpd_force_fake_fallback_ = false;
  }

  // VIZ_QUERY has the scan converter track 64 query IDs. An ID is visible when
  // its geometry is still potentially visible after hi-Z. Without any
  // hierarchical state, we get answers from the survey's query segment instead.
  // Draws carrying a VIZ token then get predicated on the GPU. Anything
  // unmeasured, for whatever reason, stays visible.
  struct VIZQuery {
    uint64_t generation = kInvalidVIZGeneration;
    uint32_t pending_segments = 0;
    bool resolved = true;
    bool visible = true;
    bool active = false;
    // Survey reached the backend during this generation.
    bool surveyed = false;
    // OR of the resolved segments for this generation.
    bool accumulated_visible = false;
    // Something went wrong while measuring; this doesn't mean not-visible.
    bool fallback = false;
    uint64_t last_segment_end_submission = 0;
    // The backend has a survey result ready to use for predication.
    bool predicate_armed = false;
    // Once the predicate no longer covers the full unresolved query,
    // later segments can't make it exact again.
    bool predicate_blocked = false;
  };

  // Surveys ride the query segments as a consumer, see ActiveQuerySegment.
  void BeginVIZQuery(uint32_t id);
  void EndVIZQuery(uint32_t id);
  // Backend calls this for every draw under an active ID. Measured only if it
  // ran inside a segment carrying the ID.
  void OnVIZSurveyDraw(bool measured);
  // Backend reports a resolved segment here.
  void OnVIZQueryResolved(uint32_t id, uint64_t generation, bool visible);
  // Whether a draw with a VIZ token runs. If it does, viz_draw_predicate_
  // is set when the backend has to predicate it. Memexport and copy draws
  // pass through untouched, since a cull or a predicate would lose their side
  // effects.
  bool PrepareVIZDraw(uint32_t token);
  // Drops every answer when occlusion_query_viz was switched since the last
  // call, since those from before the switch are stale either way.
  void SyncVIZEnabled();
  // Backend waits for the submission holding a VIZ segment's resolve.
  virtual void AwaitVIZQueryResolve(uint64_t wait_for_submission) {}

  // The backend stages a survey's result into its predicate buffer while the
  // generation can still use it, and arms or blocks the ID accordingly.
  bool CanArmVIZPredicate(uint32_t id, uint64_t generation) const {
    const VIZQuery& query = viz_queries_[id];
    return query.generation == generation && !query.predicate_armed &&
           !query.predicate_blocked;
  }
  void ArmVIZPredicate(uint32_t id, uint64_t generation) {
    VIZQuery& query = viz_queries_[id];
    assert_true(query.generation == generation);
    assert_false(query.predicate_armed);
    assert_false(query.predicate_blocked);
    query.predicate_armed = true;
  }
  void BlockVIZPredicate(uint32_t id, uint64_t generation) {
    VIZQuery& query = viz_queries_[id];
    assert_true(query.generation == generation);
    query.predicate_armed = false;
    query.predicate_blocked = true;
  }
  // Whether the draw being issued runs under an armed predicate.
  bool IsVIZPredicateArmed() const {
    return viz_draw_predicate_.generation != kInvalidVIZGeneration &&
           viz_queries_[viz_draw_predicate_.id].predicate_armed;
  }
  void ResetVIZState() {
    active_segment_.viz = {};
    viz_draw_predicate_ = {};
    viz_pending_resolves_ = 0;
    for (VIZQuery& query : viz_queries_) {
      query = {};
    }
  }

#include "pm4_command_processor_declare.h"

  virtual Shader* LoadShader(xenos::ShaderType shader_type,
                             const uint32_t* host_address,
                             uint32_t dword_count) {
    return nullptr;
  }
  // IM_LOAD of the ucode at a guest physical address. A backend may hide this
  // with one that remembers what each address held until it's written.
  Shader* LoadShaderAtAddress(xenos::ShaderType shader_type,
                              uint32_t guest_address, uint32_t dword_count) {
    AwaitGpuWritesTo(guest_address, dword_count * sizeof(uint32_t));
    return LoadShader(
        shader_type, memory_->TranslatePhysical<const uint32_t*>(guest_address),
        dword_count);
  }

  virtual bool IssueDraw(xenos::PrimitiveType prim_type, uint32_t index_count,
                         IndexBufferInfo* index_buffer_info,
                         bool major_mode_explicit) {
    return false;
  }
  virtual bool IssueCopy() { return false; }

  // Strip merge (strip_merge.h) PM4 hooks, while strip_merge_.recording().
  void StripMergeNoteType3(uint32_t packet, uint32_t opcode, uint32_t count);
  void StripMergeNoteType01(uint32_t packet);
  void StripMergeOnBinSelect() {
    strip_merge_.OnBinSelect(bin_select_, trace_writer_.is_open());
  }

  // Debug marker stubs for base class (overridden by D3D12/Vulkan backends).
  bool debug_markers_enabled() const { return false; }
  void PushDebugMarker(const char* format, ...) {}
  void PopDebugMarker() {}
  void InsertDebugMarker(const char* format, ...) {}

  // "Actual" is for the command processor thread, to be read by the
  // implementations.
  SwapPostEffect GetActualSwapPostEffect() const {
    return swap_post_effect_actual_;
  }

  virtual void InitializeTrace();
  // Saves the guest output of the frame that was just traced next to the trace
  // itself, as ground truth for what a replay of it should produce.
  void WriteTraceFrameScreenshot();

  Memory* memory_ = nullptr;
  kernel::KernelState* kernel_state_ = nullptr;
  GraphicsSystem* graphics_system_ = nullptr;
  RegisterFile* XE_RESTRICT register_file_ = nullptr;

  struct HeldGuestSignal {
    // Has to complete before this is performed.
    uint64_t submission = 0;
    // Null for an interrupt.
    uint8_t* destination = nullptr;
    uint32_t physical_address = UINT32_MAX;
    // In guest byte order, or the CPU mask of an interrupt.
    uint32_t value = 0;
    std::chrono::steady_clock::time_point held_since;
  };
  std::deque<HeldGuestSignal> held_guest_signals_;
  // The latest submission a held-back signal waits for.
  uint64_t held_guest_signals_submission_ = 0;
  // Performs the signal now if nothing is held and its submission has
  // completed, otherwise holds it back behind the others.
  void HoldOrPerformGuestSignal(const HeldGuestSignal& signal);
  void PerformGuestSignal(const HeldGuestSignal& signal);
  // Performs the first await_count held-back signals, waiting for the GPU, and
  // any after them whose submission has completed or that were held for too
  // long, awaiting those.
  void PerformHeldSignals(size_t await_count);

  ZPDMode zpd_mode_ = ZPDMode::kFast;

  ReportHandle zpd_next_report_handle_ = 1;
  // The report the next event will end. No handle means nothing is measuring.
  ZPDReport zpd_current_report_;
  ActiveQuerySegment active_segment_{};
  bool query_segment_opening_ = false;
  // Reports owed to the guest, in stream order.
  std::deque<ZPDReport> zpd_reports_;
  // Strict reports containing the D3D sentinel the guest polls.
  uint32_t zpd_awaited_report_count_ = 0;

  // The retired counter advances as intervals retire. The speculative counter
  // tracks the latest queued report so fast modes can monotonically write
  // increasing values at EVENT_WRITE_ZPD, using each report's last retired
  // delta as its next speculative prediction.
  XenosZPDReport zpd_sample_counter_;
  XenosZPDReport zpd_speculative_sample_counter_;
  std::unordered_map<uint32_t, XenosZPDReport> fast_zpd_report_cached_deltas_;

  // Sticky after host pool init failure. Forces EVENT_WRITE_ZPD onto the fake
  // path so guests don't stall waiting on a pending sentinel that will never
  // be written. Cleared by ResetZPDState.
  bool zpd_force_fake_fallback_ = false;
  uint32_t fake_zpd_sample_count_ = 0;

  // Uptime in ms when the current retire backstop was armed.
  uint64_t zpd_pending_retire_start_ms_ = 0;

  // Set by the backend when resolution scale changes.
  uint32_t zpd_draw_resolution_scale_x_ = 1;
  uint32_t zpd_draw_resolution_scale_y_ = 1;

  // Adds to the report measuring now, if any, samples that passed outside its
  // host query segments: in guest samples, whatever the draw resolution scale.
  void AddZPDPassedSamples(uint64_t samples) {
    if (active_segment_.report_measuring() &&
        zpd_current_report_.handle != kInvalidReportHandle) {
      zpd_current_report_.delta.z_pass += samples;
    }
  }

  // Scale area for the segment being closed.
  uint32_t GetZPDScaleArea() const {
    return active_segment_.scale_area
               ? active_segment_.scale_area
               : zpd_draw_resolution_scale_x_ * zpd_draw_resolution_scale_y_;
  }

  ZPDStats zpd_stats_;

  // Represents the 64 slots of SC_VIZ_QUERY_STATUS_0/1.
  std::array<VIZQuery, 64> viz_queries_{};
  // Predicate for the draw being issued, set by PM4.
  VIZQueryHandle viz_draw_predicate_{};
  // Segments with an unresolved VIZ consumer.
  uint32_t viz_pending_resolves_ = 0;
  // occlusion_query_viz as of the last SyncVIZEnabled.
  bool viz_enabled_ = false;

  TraceWriter trace_writer_;
  enum class TraceState {
    kDisabled,
    kStreaming,
    kSingleFrame,
  };
  TraceState trace_state_ = TraceState::kDisabled;
  std::filesystem::path trace_stream_path_;
  std::filesystem::path trace_frame_path_;
  // Full path of the frame trace currently being written, so the reference
  // screenshot can be saved beside it when the frame closes.
  std::filesystem::path trace_frame_file_path_;
  // Frame numbers passed to SetTraceFrameNumbers, and the number of swaps
  // executed so far that they are compared against (counter_ also counts
  // vblanks, so it skips numbers between swaps).
  std::vector<uint32_t> trace_frame_numbers_;
  uint32_t trace_swap_count_ = 0;

  // Front buffer region the display scaler scans out, 0 until set.
  uint32_t scaler_source_width_ = 0;
  uint32_t scaler_source_height_ = 0;
  // The last swap, presented again when a scaler change follows it before
  // anything is drawn.
  uint32_t swap_fetch_[6] = {};
  uint32_t swap_frontbuffer_ptr_ = 0;
  uint32_t swap_frontbuffer_width_ = 0;
  uint32_t swap_frontbuffer_height_ = 0;
  bool swap_representable_ = false;
  // VdSwap color space of the swap being issued, 0 for RGB.
  uint32_t swap_color_space_ = 0;

  std::atomic<bool> worker_running_;
  std::atomic<bool> registers_written_by_cpu_{false};
  kernel::object_ref<kernel::XHostThread> worker_thread_;

  // Pushed from any thread, run on the worker thread.
  mutable std::mutex pending_fns_mutex_;
  std::queue<std::function<void()>> pending_fns_;

  // MicroEngine binary from PM4_ME_INIT
  std::vector<uint32_t> me_bin_;

  uint32_t counter_ = 0;

  uint32_t primary_buffer_ptr_ = 0;
  uint32_t primary_buffer_size_ = 0;

  uint32_t read_ptr_index_ = 0;
  uint32_t read_ptr_update_freq_ = 0;
  uint32_t read_ptr_writeback_ptr_ = 0;

  std::unique_ptr<xe::threading::Event> write_ptr_index_event_;
  std::atomic<uint32_t> write_ptr_index_;

  uint64_t bin_select_ = 0xFFFFFFFFull;
  uint64_t bin_mask_ = 0xFFFFFFFFull;
  // Predicated tiling strips drawn as one; backends that can set its backend.
  StripMerge strip_merge_;

  Shader* active_vertex_shader_ = nullptr;
  Shader* active_pixel_shader_ = nullptr;
  // Guest physical address the active vertex shader's ucode was loaded from,
  // for reading it back from shared memory (the ucode interpreter placeholder).
  // 0 if unknown (loaded immediately, embedded in the command buffer).
  uint32_t active_vertex_shader_ucode_address_ = 0;

  bool paused_ = false;

  // By default (such as for tools), post-processing is disabled.
  // "Desired" is for the external thread managing the post-processing effect.
  SwapPostEffect swap_post_effect_desired_ = SwapPostEffect::kNone;
  SwapPostEffect swap_post_effect_actual_ = SwapPostEffect::kNone;

  // Cached ZPD occlusion query mode (defaults to fake). Set from the UI
  // thread, zpd_mode_ follows it on the command processor thread.
  std::atomic<ZPDMode> cached_zpd_mode_{ZPDMode::kFake};

  // For host frame rate limiting at IssueSwap
  uint64_t last_swap_time_ = 0;

 private:
  void SetTitleStateSuffix(std::string suffix);

  reg::DC_LUT_30_COLOR gamma_ramp_256_entry_table_[256] = {};
  reg::DC_LUT_PWL_DATA gamma_ramp_pwl_rgb_[128][3] = {};
  uint32_t gamma_ramp_rw_component_ = 0;

  mutable std::mutex title_state_suffix_mutex_;
  std::string title_state_suffix_;

  XE_NOINLINE XE_COLD void LogKickoffInitator(uint32_t value);
};

}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_COMMAND_PROCESSOR_H_
