/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2021 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_TRACE_DUMP_H_
#define XENIA_GPU_TRACE_DUMP_H_

#include <string>

#include "xenia/emulator.h"
#include "xenia/gpu/shader.h"
#include "xenia/gpu/trace_player.h"
#include "xenia/gpu/trace_protocol.h"
#include "xenia/gpu/xenos.h"
#include "xenia/memory.h"

namespace xe {
namespace gpu {

struct SamplerInfo;
struct TextureInfo;

class TraceDump {
 public:
  virtual ~TraceDump();

  int Main(const std::vector<std::string>& args);

 protected:
  TraceDump();

  virtual std::unique_ptr<gpu::GraphicsSystem> CreateGraphicsSystem() = 0;

  virtual void BeginHostCapture() = 0;
  virtual void EndHostCapture() = 0;
  // Makes the guest memory the replayed GPU work wrote in [base, base + size)
  // visible to the host.
  virtual void AwaitGuestMemoryWrites(uint32_t base, uint32_t size) {}
  // Called after each replayed frame's playback, and once after the last one,
  // with the root path for output files.
  virtual void EndFrame(int pass, int frame) {}
  virtual void EndReplay(const std::filesystem::path& base_output_path) {}
  // Replays the loaded trace and returns the exit status. Run() by default; a
  // tool that drives the replay itself (the Trace Bench viewer) overrides it.
  virtual int Replay() { return Run(); }
  // Plays every frame in order (trace_dump_passes times), writes the dumps,
  // then releases the player and the emulator.
  int Run();

  std::unique_ptr<Emulator> emulator_;
  GraphicsSystem* graphics_system_ = nullptr;
  std::unique_ptr<TracePlayer> player_;

 private:
  bool Setup();
  bool CaptureToPng(const std::filesystem::path& png_path);
  bool Load(const std::filesystem::path& trace_file_path);

  std::filesystem::path trace_file_path_;
  std::filesystem::path base_output_path_;
};

}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_TRACE_DUMP_H_
