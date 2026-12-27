/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/metal/metal_pipeline_archive.h"

#if XE_PLATFORM_IOS && !XE_PLATFORM_MACCATALYST

#include <CoreFoundation/CoreFoundation.h>
#include <os/proc.h>
#include <sys/mman.h>
#include <sys/sysctl.h>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "xenia/base/clock.h"
#include "xenia/base/filesystem.h"
#include "xenia/base/logging.h"

#include "third_party/fmt/include/fmt/format.h"

namespace xe {
namespace gpu {
namespace metal {

namespace {

NS::URL* FileUrl(const std::filesystem::path& path) {
  return NS::URL::fileURLWithPath(
      NS::String::string(path.c_str(), NS::UTF8StringEncoding));
}

// Whole before anything in it is deleted, which may make an iterator skip
// entries.
std::vector<std::filesystem::path> ListDirectory(
    const std::filesystem::path& dir) {
  std::error_code ec;
  std::vector<std::filesystem::path> paths;
  for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
    paths.push_back(entry.path());
  }
  return paths;
}

// Saving an archive leaves a staging copy of it (up to gigabytes) in the
// archiver's directory in the app's cache, which nothing deletes. It's in the
// directory of the bundle there, or at its top. Returns how many it removed.
size_t RemoveStagingCopies() {
  // The container's Library/Caches, where the archiver writes. Looking under
  // confstr's per-user cache directory left 229 copies (1.2 GB) in
  // Library/Caches/<bundle id>/com.apple.gpuarchiver on an iPhone.
  const char* home = std::getenv("HOME");
  if (!home || !*home) {
    return 0;
  }
  const std::filesystem::path cache =
      std::filesystem::path(home) / "Library" / "Caches";
  std::filesystem::path bundle;
  if (CFStringRef identifier = CFBundleGetIdentifier(CFBundleGetMainBundle())) {
    char name[256];
    if (CFStringGetCString(identifier, name, sizeof(name),
                           kCFStringEncodingUTF8)) {
      bundle = name;
    }
  }
  size_t removed = 0;
  std::error_code ec;
  for (const std::filesystem::path& dir :
       {cache / bundle / "com.apple.gpuarchiver",
        cache / "com.apple.gpuarchiver"}) {
    for (const std::filesystem::path& entry : ListDirectory(dir)) {
      removed += std::filesystem::remove_all(entry, ec) ? 1 : 0;
    }
  }
  return removed;
}

std::string ErrorText(NS::Error* error) {
  return error && error->localizedDescription()
             ? error->localizedDescription()->utf8String()
             : "unknown";
}

// An archive is only usable on the OS build it was made on.
std::string OsBuild() {
  char build[64] = {};
  size_t size = sizeof(build) - 1;
  if (sysctlbyname("kern.osversion", build, &size, nullptr, 0)) {
    return "unknown";
  }
  return build;
}

// Opening a part maps it and reads its pipelines script, and Metal ends the app
// when an allocation for that fails. A part holding only pipelines took no
// measurable memory to open (iPad M5, 26 MB part), so this is a margin.
bool HasRoomToOpen(const std::filesystem::path& path) {
  std::error_code ec;
  const uintmax_t size = std::filesystem::file_size(path, ec);
  if (ec) {
    return true;
  }
  const size_t needed = size_t(size) * 2 + (size_t(64) << 20);
  if (os_proc_available_memory() < needed) {
    return false;
  }
  void* probe = mmap(nullptr, needed, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if (probe == MAP_FAILED) {
    return false;
  }
  munmap(probe, needed);
  return true;
}

std::string ReadFile(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

constexpr char kPartExtension[] = ".metalarchive";
// More parts than this (a title whose pipelines keep changing) and they're
// discarded, to start over with fewer.
constexpr size_t kMaxParts = 64;
// Holds the name of the part being opened, while Metal reads it.
constexpr char kOpeningMarker[] = "opening";

}  // namespace

void MetalPipelineArchive::UpdateArchivesArray() {
  archives_.reset();
  if (!parts_.empty()) {
    // Newest first: the parts don't overlap, but a later one is likelier to
    // hold what's being looked up.
    std::vector<const NS::Object*> objects;
    for (auto it = parts_.rbegin(); it != parts_.rend(); ++it) {
      objects.push_back(it->get());
    }
    archives_ = NS::TransferPtr(
        NS::Array::alloc()->init(objects.data(), objects.size()));
  }
}

NS::SharedPtr<MTL::BinaryArchive> MetalPipelineArchive::OpenPart(
    const std::filesystem::path& path) {
  // Metal can end the app while it reads a part (std::bad_alloc on its own
  // queue, which nothing can catch), and it would again on every launch.
  const std::filesystem::path marker_path = dir_ / kOpeningMarker;
  std::ofstream(marker_path) << xe::path_to_utf8(path.filename());
  auto desc = NS::TransferPtr(MTL::BinaryArchiveDescriptor::alloc()->init());
  desc->setUrl(FileUrl(path));
  NS::Error* error = nullptr;
  auto part = NS::TransferPtr(device_->newBinaryArchive(desc.get(), &error));
  std::error_code ec;
  std::filesystem::remove(marker_path, ec);
  if (!part) {
    XELOGW("Metal pipeline archive: dropping an unusable part: {}",
           ErrorText(error));
    std::filesystem::remove(path, ec);
  }
  return part;
}

void MetalPipelineArchive::Open(MTL::Device* device,
                                const std::filesystem::path& dir,
                                const std::string& fingerprint) {
  CancelSave();
  saving_.wait(true);
  Close();
  if (!device) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  device_ = NS::RetainPtr(device);
  dir_ = dir;
  cancel_save_ = false;

  const std::string full_fingerprint = fingerprint + " os=" + OsBuild();
  const std::filesystem::path id_path = dir / "archive.id";
  bool discard = ReadFile(id_path) != full_fingerprint;
  // A part that ended the app while it was being opened. The marker itself is
  // removed below with the other leftovers.
  const std::string opening = ReadFile(dir / kOpeningMarker);
  if (!opening.empty() &&
      std::filesystem::path(opening).filename() == opening) {
    XELOGW(
        "Metal pipeline archive: dropping {}, which ended the app while it "
        "was being opened",
        opening);
    std::filesystem::remove(dir / opening, ec);
  }
  std::vector<std::filesystem::path> files;
  for (const std::filesystem::path& path : ListDirectory(dir)) {
    if (path.extension() == kPartExtension) {
      files.push_back(path);
    } else if (path != id_path) {
      // A part a save was writing when the app stopped.
      std::filesystem::remove_all(path, ec);
    }
  }
  if (files.size() > kMaxParts) {
    XELOGI("Metal pipeline archive: {} parts, starting over", files.size());
    discard = true;
  }
  if (discard) {
    for (const std::filesystem::path& path : files) {
      std::filesystem::remove(path, ec);
    }
    files.clear();
    std::ofstream(id_path, std::ios::binary) << full_fingerprint;
  }
  // The names are numbers of the same length.
  std::sort(files.begin(), files.end());
  if (!files.empty()) {
    // Past every part on disk, including any not opened below, so a save never
    // writes over one.
    next_part_ =
        uint32_t(std::strtoul(files.back().stem().c_str(), nullptr, 10)) + 1;
  }
  for (const std::filesystem::path& path : files) {
    if (!HasRoomToOpen(path)) {
      XELOGW("Metal pipeline archive: not enough memory to open {} of {} parts",
             files.size() - parts_.size(), files.size());
      break;
    }
    if (auto part = OpenPart(path)) {
      parts_.push_back(std::move(part));
    }
  }
  UpdateArchivesArray();

  // What runs that ended without closing left.
  if (const size_t leftovers = RemoveStagingCopies()) {
    XELOGI("Metal pipeline archive: removed {} leftover archiver copies",
           leftovers);
  }
  XELOGI("Metal pipeline archive: {} saved parts loaded", parts_.size());
}

size_t MetalPipelineArchive::WriteParts(
    std::span<const NS::SharedPtr<MTL::RenderPipelineDescriptor>> pipelines) {
  NS::Error* error = nullptr;
  auto desc = NS::TransferPtr(MTL::BinaryArchiveDescriptor::alloc()->init());
  auto archive = NS::TransferPtr(device_->newBinaryArchive(desc.get(), &error));
  if (!archive) {
    XELOGW("Metal pipeline archive: can't create one: {}", ErrorText(error));
    return pipelines.size();
  }
  size_t added = 0;
  for (const auto& pipeline : pipelines) {
    if (cancel_save_.load(std::memory_order_relaxed)) {
      return pipelines.size();
    }
    added += archive->addRenderPipelineFunctions(pipeline.get(), &error);
  }
  // Written elsewhere and renamed: a part is never left half written. In a
  // directory, as Metal keeps files of its own beside the one it's writing, and
  // ends the app when they're deleted.
  const std::filesystem::path temp_dir = dir_ / "saving";
  const std::filesystem::path temp_path = temp_dir / "part";
  std::error_code ec;
  std::filesystem::create_directories(temp_dir, ec);
  bool written = added && archive->serializeToURL(FileUrl(temp_path), &error);
  // The collecting archive holds what it compiled in memory; the part reopened
  // from its file is mapped instead.
  archive.reset();
  if (written) {
    const std::filesystem::path path =
        dir_ / fmt::format("{:05}{}", next_part_, kPartExtension);
    std::filesystem::rename(temp_path, path, ec);
    written = !ec;
    if (written) {
      ++next_part_;
      // Otherwise it's saved for the next launch.
      if (!cancel_save_.load(std::memory_order_relaxed) &&
          HasRoomToOpen(path)) {
        auto part = OpenPart(path);
        written = bool(part);
        if (part) {
          std::lock_guard<std::mutex> lock(mutex_);
          parts_.push_back(std::move(part));
          UpdateArchivesArray();
        }
      }
    }
  }
  std::filesystem::remove_all(temp_dir, ec);
  if (written) {
    return pipelines.size() - added;
  }
  // Some pipelines make the archive holding them fail to serialize (seen:
  // "expecting 'fragment' stage", "missing 'vertex' stage in pipeline no. N")
  // with nothing in their descriptors to tell them apart.
  if (!added || pipelines.size() == 1) {
    return pipelines.size();
  }
  const size_t middle = pipelines.size() / 2;
  return WriteParts(pipelines.first(middle)) +
         WriteParts(pipelines.subspan(middle));
}

void MetalPipelineArchive::Save() {
  saving_ = true;
  std::thread([archive = shared_from_this()]() mutable {
    archive->SavePending();
    // Closes it if its game is gone, before another one can be opened.
    archive.reset();
    saving_ = false;
    saving_.notify_all();
  }).detach();
}

void MetalPipelineArchive::SavePending() {
  std::vector<NS::SharedPtr<MTL::RenderPipelineDescriptor>> pipelines;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!device_ || pending_pipelines_.empty()) {
      return;
    }
    pipelines.swap(pending_pipelines_);
  }
  const uint64_t start_ticks = xe::Clock::QueryHostTickCount();
  const size_t parts_before = parts_.size();
  const size_t left_out = WriteParts(pipelines);
  const uint64_t ms = (xe::Clock::QueryHostTickCount() - start_ticks) * 1000 /
                      xe::Clock::QueryHostTickFrequency();
  XELOGI(
      "Metal pipeline archive: saved {} of {} in {} part(s) in {} ms ({} "
      "parts)",
      pipelines.size() - left_out, pipelines.size(),
      parts_.size() - parts_before, ms, parts_.size());
}

void MetalPipelineArchive::Close() {
  std::lock_guard<std::mutex> lock(mutex_);
  pending_pipelines_.clear();
  if (hits_ || misses_) {
    XELOGI("Metal pipeline archive: {} found, {} not in it", hits_, misses_);
  }
  hits_ = 0;
  misses_ = 0;
  parts_.clear();
  UpdateArchivesArray();
  if (device_) {
    // Saving leaves them behind.
    RemoveStagingCopies();
    device_.reset();
  }
  dir_.clear();
  next_part_ = 0;
}

NS::SharedPtr<MTL::RenderPipelineState>
MetalPipelineArchive::NewRenderPipelineState(
    MTL::Device* device, MTL::RenderPipelineDescriptor* desc,
    NS::Error** error) {
  NS::SharedPtr<NS::Array> archives;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    archives = archives_;
  }
  if (archives) {
    desc->setBinaryArchives(archives.get());
    // A hit isn't saved again.
    NS::Error* miss = nullptr;
    auto pipeline = NS::TransferPtr(device->newRenderPipelineState(
        desc, MTL::PipelineOptionFailOnBinaryArchiveMiss, nullptr, &miss));
    desc->setBinaryArchives(nullptr);
    if (pipeline) {
      std::lock_guard<std::mutex> lock(mutex_);
      ++hits_;
      return pipeline;
    }
  }
  auto pipeline = NS::TransferPtr(device->newRenderPipelineState(desc, error));
  // An archive holding a pipeline without a fragment stage fails to serialize
  // ("expecting 'fragment' stage").
  if (pipeline && desc->fragmentFunction()) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (device_) {
      ++misses_;
      pending_pipelines_.push_back(NS::TransferPtr(desc->copy()));
    }
  }
  return pipeline;
}

}  // namespace metal
}  // namespace gpu
}  // namespace xe

#endif  // XE_PLATFORM_IOS
