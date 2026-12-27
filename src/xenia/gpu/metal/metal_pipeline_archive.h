/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_METAL_METAL_PIPELINE_ARCHIVE_H_
#define XENIA_GPU_METAL_METAL_PIPELINE_ARCHIVE_H_

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

#include "xenia/base/platform.h"
#include "xenia/ui/metal/metal_api.h"

#if XE_PLATFORM_IOS && !XE_PLATFORM_MACCATALYST

namespace xe {
namespace gpu {
namespace metal {

// A title's compiled render pipelines, in Metal binary archives kept on disk,
// so a later launch loads them instead of compiling them. The system shader
// cache does the same for a while, but iOS empties it when the app is
// installed or updated and after a restart.
//
// Not on the Mac, where Metal saves archives from Mac Catalyst in a form it
// finds nothing in (macOS 27.4), and its own cache outlives app updates.
//
// Only pipelines are added. A pipeline's entry records the specialized
// functions it uses (as specialized function libraries in the archive's
// pipelines script, see metal-pipelines-script(5)), and its lookup hits with a
// function specialized again at launch. Specialized functions aren't added on
// their own: addFunctionWithDescriptor is for visible and intersection
// functions (MTLBinaryArchive.h), an archive of nothing else fails to
// serialize, and opening a part that holds them takes memory that grows with
// the square of their count (iPad M5: 256 of them, 1.4 GB for a 6 MB part;
// 707 in a Halo 3 part ended the app on an iPhone).
//
// Done as Apple describes for binary archives (WWDC20 "Build GPU binaries with
// Metal"): what's compiled is collected into a new, empty archive, which is
// serialized once and then reopened from its file only to look pipelines up;
// a reopened archive is mapped, so it doesn't count against the app's memory.
// Each save makes one more such part, and lookups search them all. An archive
// is only usable on the GPU and OS build it was made on: made elsewhere, or by
// another build of the app, the parts are discarded.
class MetalPipelineArchive
    : public std::enable_shared_from_this<MetalPipelineArchive> {
 public:
  ~MetalPipelineArchive() { Close(); }

  // Loads the parts in |dir|, discarding them when they were made with another
  // |fingerprint| (to which the OS build is added) or are unusable. Waits for
  // a save that outlived its game.
  void Open(MTL::Device* device, const std::filesystem::path& dir,
            const std::string& fingerprint);
  // Writes what was compiled since the last save as a new part. Slow (each
  // addition is compiled again for the archive), so on a thread of its own,
  // which keeps the archive until it ends. Not while saving().
  void Save();
  static bool saving() { return saving_.load(std::memory_order_acquire); }
  // Makes a save in progress stop at its next pipeline.
  void CancelSave() { cancel_save_.store(true, std::memory_order_relaxed); }

  // Thread-safe. Looks the pipeline up in the parts first; on a miss, compiles
  // it and keeps it for the next save. Never waits for a save.
  NS::SharedPtr<MTL::RenderPipelineState> NewRenderPipelineState(
      MTL::Device* device, MTL::RenderPipelineDescriptor* desc,
      NS::Error** error);

  bool has_unsaved() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return !pending_pipelines_.empty();
  }

 private:
  void Close();
  void SavePending();
  // Opens the part at |path|, or deletes it when it is unusable. Its name is
  // kept in the opening marker while Metal reads it, so a part that ends the
  // app is dropped at the next Open instead of ending every launch.
  NS::SharedPtr<MTL::BinaryArchive> OpenPart(const std::filesystem::path& path);
  // With mutex_ held.
  void UpdateArchivesArray();
  // Writes |pipelines| as one part, or, when that fails, halves them until what
  // fails is found and left out. Returns how many were left out.
  size_t WriteParts(
      std::span<const NS::SharedPtr<MTL::RenderPipelineDescriptor>> pipelines);

  // Of any archive: a save can still be writing when the next game opens the
  // same directory.
  static inline std::atomic<bool> saving_{false};
  // Held briefly; guards the rest.
  mutable std::mutex mutex_;
  NS::SharedPtr<MTL::Device> device_;
  std::filesystem::path dir_;
  std::vector<NS::SharedPtr<MTL::BinaryArchive>> parts_;
  // The parts, null when there are none.
  NS::SharedPtr<NS::Array> archives_;
  uint32_t next_part_ = 0;
  // Copies of what was compiled since the last save.
  std::vector<NS::SharedPtr<MTL::RenderPipelineDescriptor>> pending_pipelines_;
  std::atomic<bool> cancel_save_{false};
  uint32_t hits_ = 0;
  uint32_t misses_ = 0;
};

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XE_PLATFORM_IOS

#endif  // XENIA_GPU_METAL_METAL_PIPELINE_ARCHIVE_H_
