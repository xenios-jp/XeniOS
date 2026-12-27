/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_CPU_BACKEND_JIT_MEMORY_IOS_H_
#define XENIA_CPU_BACKEND_JIT_MEMORY_IOS_H_

#include <cstddef>
#include <cstdint>
#include <memory>

namespace xe::cpu::backend {

// Owns the iOS JIT region: an executable view and a separate writable one.
// The code cache retains Edge's allocation, dispatch and unwind algorithms.
class IOSJitMemory {
 public:
  IOSJitMemory();
  ~IOSJitMemory();
  IOSJitMemory(const IOSJitMemory&) = delete;
  IOSJitMemory& operator=(const IOSJitMemory&) = delete;

  // How much address space below 8 GB is held for the code region while the
  // process loads (see jit_memory_ios.cc). The code cache's generated-code
  // size, page rounded, must fit.
  static constexpr size_t kExecuteRegionReserveSize = size_t(1) << 29;

  bool Initialize(size_t size, uint8_t*& execute_base, uint8_t*& write_base);

  // The space held for the code region, as zeroed memory for the interpreter,
  // which has no such region, or null. ReturnHeldRegion holds it again, for a
  // later start of the JIT, and returns false for any other memory.
  static void* BorrowHeldRegion();
  static bool ReturnHeldRegion(void* region);

  // Called with true just before the app asks the JIT tool to prepare the code
  // region, which stops every thread until the tool answers, and with false
  // after. Set once, before the first Initialize.
  using ExternalPrepareHook = void (*)(bool preparing);
  static void SetExternalPrepareHook(ExternalPrepareHook hook);

  // Whether a game can only start while the JIT tool is attached: before the
  // one-time prepare of the code region in this process. ToolAttached says
  // whether it still is.
  static bool NeedsAttachedTool();
  static bool ToolAttached();
  // Whether iOS refused the code region: JIT doesn't work in this process.
  static bool MappingRefused();
  // Whether the JIT tool has to prepare the code region (devices with TXM,
  // and every device since iOS 27). Elsewhere having been debugged is enough.
  static bool NeedsToolPreparation();
  static bool HasTXM();
  // Whether [address, address + size) is in the writable view.
  bool Contains(const void* address, size_t size) const;
  // Makes code written at address in the writable view visible to execution.
  void Flush(void* address, size_t size);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// The scope must include both machine code and unwind-data writes.
class IOSJitWriteScope {
 public:
  IOSJitWriteScope(IOSJitMemory& memory, void* address, size_t size);
  ~IOSJitWriteScope();
  IOSJitWriteScope(const IOSJitWriteScope&) = delete;
  IOSJitWriteScope& operator=(const IOSJitWriteScope&) = delete;

 private:
  IOSJitMemory& memory_;
  void* address_;
  size_t size_;
};

}  // namespace xe::cpu::backend
#endif  // XENIA_CPU_BACKEND_JIT_MEMORY_IOS_H_
