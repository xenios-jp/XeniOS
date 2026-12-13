/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_TRACE_WRITER_H_
#define XENIA_GPU_TRACE_WRITER_H_

#include <filesystem>
#include <set>
#include <string>

#include "xenia/base/platform.h"
#include "xenia/gpu/registers.h"
#include "xenia/gpu/trace_protocol.h"

// only enable trace writer in debug builds, measured hit from the trace
// function calls (even if they just immediately return) is 0.40-0.60% cpu time
// total. with inlining they just bloat the caller and negatively impact
// register allocation for the caller
// XENIA_ENABLE_GPU_TRACE enables it in Release too, where each call while no
// trace is open costs one inlined check of the file pointer and the writing
// itself stays out of line.
#if defined(NDEBUG) && !defined(XE_OPTION_GPU_TRACE)
#define XE_ENABLE_TRACE_WRITER_INSTRUMENTATION 0
#else
#define XE_ENABLE_TRACE_WRITER_INSTRUMENTATION 1
#endif

namespace xe {
namespace gpu {

class TraceWriter {
 public:
#if XE_ENABLE_TRACE_WRITER_INSTRUMENTATION == 1
  explicit TraceWriter(uint8_t* membase);
  ~TraceWriter();

  bool is_open() const { return file_ != nullptr; }

  bool Open(const std::filesystem::path& path, uint32_t title_id);
  void Flush();
  void Close();

  void WritePrimaryBufferStart(uint32_t base_ptr, uint32_t count) {
    XE_UNLIKELY_IF(file_) { WritePrimaryBufferStartToFile(base_ptr, count); }
  }
  void WritePrimaryBufferEnd() {
    XE_UNLIKELY_IF(file_) { WritePrimaryBufferEndToFile(); }
  }
  void WriteIndirectBufferStart(uint32_t base_ptr, uint32_t count) {
    XE_UNLIKELY_IF(file_) { WriteIndirectBufferStartToFile(base_ptr, count); }
  }
  void WriteIndirectBufferEnd() {
    XE_UNLIKELY_IF(file_) { WriteIndirectBufferEndToFile(); }
  }
  void WritePacketStart(uint32_t base_ptr, uint32_t count) {
    XE_UNLIKELY_IF(file_) { WritePacketStartToFile(base_ptr, count); }
  }
  void WritePacketEnd() {
    XE_UNLIKELY_IF(file_) { WritePacketEndToFile(); }
  }
  void WriteMemoryRead(uint32_t base_ptr, size_t length,
                       const void* host_ptr = nullptr) {
    XE_UNLIKELY_IF(file_) { WriteMemoryReadToFile(base_ptr, length, host_ptr); }
  }
  void WriteMemoryReadCached(uint32_t base_ptr, size_t length) {
    XE_UNLIKELY_IF(file_) { WriteMemoryReadCachedToFile(base_ptr, length); }
  }
  void WriteMemoryReadCachedNop(uint32_t base_ptr, size_t length) {
    XE_UNLIKELY_IF(file_) { WriteMemoryReadCachedNopToFile(base_ptr, length); }
  }
  void WriteMemoryWrite(uint32_t base_ptr, size_t length,
                        const void* host_ptr = nullptr) {
    XE_UNLIKELY_IF(file_) {
      WriteMemoryWriteToFile(base_ptr, length, host_ptr);
    }
  }
  void WriteEdramSnapshot(const void* snapshot, size_t size_bytes);
  void WriteEvent(EventCommand::Type event_type) {
    XE_UNLIKELY_IF(file_) { WriteEventToFile(event_type); }
  }
  void WriteRegisters(uint32_t first_register, const uint32_t* register_values,
                      uint32_t register_count, bool execute_callbacks_on_play);
  void WriteGammaRamp(const reg::DC_LUT_30_COLOR* gamma_ramp_256_entry_table,
                      const reg::DC_LUT_PWL_DATA* gamma_ramp_pwl_rgb,
                      uint32_t gamma_ramp_rw_component);

 private:
  XE_NOINLINE XE_COLD void WritePrimaryBufferStartToFile(uint32_t base_ptr,
                                                         uint32_t count);
  XE_NOINLINE XE_COLD void WritePrimaryBufferEndToFile();
  XE_NOINLINE XE_COLD void WriteIndirectBufferStartToFile(uint32_t base_ptr,
                                                          uint32_t count);
  XE_NOINLINE XE_COLD void WriteIndirectBufferEndToFile();
  XE_NOINLINE XE_COLD void WritePacketStartToFile(uint32_t base_ptr,
                                                  uint32_t count);
  XE_NOINLINE XE_COLD void WritePacketEndToFile();
  XE_NOINLINE XE_COLD void WriteMemoryReadToFile(uint32_t base_ptr,
                                                 size_t length,
                                                 const void* host_ptr);
  XE_NOINLINE XE_COLD void WriteMemoryReadCachedToFile(uint32_t base_ptr,
                                                       size_t length);
  XE_NOINLINE XE_COLD void WriteMemoryReadCachedNopToFile(uint32_t base_ptr,
                                                          size_t length);
  XE_NOINLINE XE_COLD void WriteMemoryWriteToFile(uint32_t base_ptr,
                                                  size_t length,
                                                  const void* host_ptr);
  XE_NOINLINE XE_COLD void WriteEventToFile(EventCommand::Type event_type);
  void WriteMemoryCommand(TraceCommandType type, uint32_t base_ptr,
                          size_t length, const void* host_ptr = nullptr);

  std::set<uint64_t> cached_memory_reads_;
  uint8_t* membase_;
  FILE* file_;

  bool compress_output_ = true;
  size_t compression_threshold_ = 1024;  // Min. number of bytes to compress.

#else
  // this could be annoying to maintain if new methods are added or the
  // signatures change
  constexpr explicit TraceWriter(uint8_t* membase) {}

  static constexpr bool is_open() { return false; }

  static constexpr bool Open(const std::filesystem::path& path,
                             uint32_t title_id) {
    return false;
  }
  static constexpr void Flush() {}
  static constexpr void Close() {}

  static constexpr void WritePrimaryBufferStart(uint32_t base_ptr,
                                                uint32_t count) {}
  static constexpr void WritePrimaryBufferEnd() {}
  static constexpr void WriteIndirectBufferStart(uint32_t base_ptr,
                                                 uint32_t count) {}
  static constexpr void WriteIndirectBufferEnd() {}
  static constexpr void WritePacketStart(uint32_t base_ptr, uint32_t count) {}
  static constexpr void WritePacketEnd() {}
  static constexpr void WriteMemoryRead(uint32_t base_ptr, size_t length,
                                        const void* host_ptr = nullptr) {}
  static constexpr void WriteMemoryReadCached(uint32_t base_ptr,
                                              size_t length) {}
  static constexpr void WriteMemoryReadCachedNop(uint32_t base_ptr,
                                                 size_t length) {}
  static constexpr void WriteMemoryWrite(uint32_t base_ptr, size_t length,
                                         const void* host_ptr = nullptr) {}
  static constexpr void WriteEdramSnapshot(const void* snapshot,
                                           size_t size_bytes) {}
  static constexpr void WriteEvent(EventCommand::Type event_type) {}
  static constexpr void WriteRegisters(uint32_t first_register,
                                       const uint32_t* register_values,
                                       uint32_t register_count,
                                       bool execute_callbacks_on_play) {}
  static constexpr void WriteGammaRamp(
      const reg::DC_LUT_30_COLOR* gamma_ramp_256_entry_table,
      const reg::DC_LUT_PWL_DATA* gamma_ramp_pwl_rgb,
      uint32_t gamma_ramp_rw_component) {}

#endif
};

}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_TRACE_WRITER_H_
