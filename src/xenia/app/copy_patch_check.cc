/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/app/copy_patch_check.h"

#include <algorithm>
#include <cstdio>
#include <memory>
#include <optional>

#include "third_party/fmt/include/fmt/format.h"
#include "xenia/base/byte_order.h"
#include "xenia/base/filesystem.h"
#if XE_PLATFORM_APPLE
#include "xenia/base/filesystem_mac.h"
#endif
#include "xenia/base/string.h"
#include "xenia/base/utf8.h"
#include "xenia/cpu/xex_module.h"
#include "xenia/kernel/util/xex2_info.h"
#include "xenia/patcher/patcher.h"
#include "xenia/vfs/devices/disc_image_device.h"
#include "xenia/vfs/devices/disc_image_entry.h"
#include "xenia/vfs/devices/disc_zarchive_device.h"
#include "xenia/vfs/devices/xcontent_container_device.h"
#include "xenia/vfs/entry.h"
#include "xenia/vfs/file.h"

#include "xenia/base/xxhash.h"

namespace xe {
namespace app {

namespace {

// Larger than any executable or update: a file this size isn't one.
constexpr uint64_t kMaxExecutableSize = 512ull * 1024 * 1024;
// Headers past this are broken (the largest known are a few hundred KB).
constexpr uint32_t kMaxHeaderSize = 16 * 1024 * 1024;
// Bound the search when default.xex is a launcher. The Orange Box alone
// has eleven secondary modules spread across five directories.
constexpr size_t kMaxModules = 16;

bool IsXexName(std::string_view name) {
  return name.size() > 4 &&
         xe::utf8::equal_case(name.substr(name.size() - 4), ".xex");
}

// A file of the copy, read whole; empty if it can't be.
std::vector<uint8_t> ReadEntry(vfs::Entry* entry) {
  std::vector<uint8_t> data;
  vfs::File* file = nullptr;
  if (!entry || !entry->size() || entry->size() > kMaxExecutableSize ||
      XFAILED(entry->Open(xe::filesystem::FileAccess::kGenericRead, &file)) ||
      !file) {
    return data;
  }
  data.resize(entry->size());
  size_t read = 0;
  if (XFAILED(file->ReadSync(std::span<uint8_t>(data), 0, &read)) ||
      read != data.size()) {
    data.clear();
  }
  file->Destroy();
  return data;
}

std::vector<uint8_t> ReadHostFile(const std::filesystem::path& path) {
  std::vector<uint8_t> data;
  const auto info = xe::filesystem::GetInfo(path);
  if (!info || info->type != xe::filesystem::FileInfo::Type::kFile ||
      !info->total_size || info->total_size > kMaxExecutableSize) {
    return data;
  }
  FILE* file = xe::filesystem::OpenFile(path, "rb");
  if (!file) {
    return data;
  }
  data.resize(info->total_size);
  if (std::fread(data.data(), 1, data.size(), file) != data.size()) {
    data.clear();
  }
  std::fclose(file);
  return data;
}

// A folder's child by name, whatever its case.
std::optional<std::filesystem::path> ChildOf(const std::filesystem::path& dir,
                                             std::string_view name) {
  for (const auto& info : xe::filesystem::ListFiles(dir)) {
    if (xe::utf8::equal_case(xe::path_to_utf8(info.name), name)) {
      return dir / info.name;
    }
  }
  return std::nullopt;
}

}  // namespace

// The files of a copy or an update package: a folder on the host, or a device.
class CopyFiles {
 public:
  static std::unique_ptr<CopyFiles> Open(const std::filesystem::path& path,
                                         bool* is_folder_xex) {
    auto files = std::unique_ptr<CopyFiles>(new CopyFiles);
    if (xe::filesystem::IsDirectory(path)) {
      files->folder_ = path;
      return files;
    }
    FILE* file = xe::filesystem::OpenFile(path, "rb");
    if (!file) {
      return nullptr;
    }
    uint8_t magic[4] = {};
    const bool has_magic = std::fread(magic, 1, 4, file) == 4;
    std::fclose(file);
    if (!has_magic) {
      return nullptr;
    }
    const fourcc_t fourcc = make_fourcc(magic[0], magic[1], magic[2], magic[3]);
    if (fourcc == cpu::kXEX2Signature) {
      // A folder copy given by its executable.
      files->folder_ = path.parent_path();
      if (is_folder_xex) {
        *is_folder_xex = true;
      }
      return files;
    }
    if (vfs::XContentContainerDevice::IsContainerFile(path)) {
      files->device_ =
          vfs::XContentContainerDevice::CreateContentDevice("", path);
    } else if (xe::utf8::equal_case(xe::path_to_utf8(path.extension()),
                                    ".zar")) {
      files->device_ = std::make_unique<vfs::DiscZarchiveDevice>("", path);
    } else {
      files->device_ = std::make_unique<vfs::DiscImageDevice>("", path);
    }
    if (!files->device_ || !files->device_->Initialize()) {
      return nullptr;
    }
    return files;
  }

  // The file at |path| ('/'-separated, any case), read whole.
  std::vector<uint8_t> Read(std::string_view path) const {
    if (device_) {
      return ReadEntry(device_->ResolvePath(path));
    }
    const auto at = HostPath(path);
    return at ? ReadHostFile(*at) : std::vector<uint8_t>();
  }

  // The file at |path| read again past the host's file cache, where it can be
  // (a folder's file or a disc image's, on Apple hosts); empty otherwise.
  std::vector<uint8_t> ReadUncached(std::string_view path) const {
    std::vector<uint8_t> data;
#if XE_PLATFORM_APPLE
    std::filesystem::path file;
    uint64_t offset = 0;
    if (device_) {
      auto* disc = dynamic_cast<vfs::DiscImageDevice*>(device_.get());
      auto* entry =
          dynamic_cast<vfs::DiscImageEntry*>(device_->ResolvePath(path));
      if (!disc || !entry || entry->size() > kMaxExecutableSize) {
        return data;
      }
      file = disc->host_path();
      offset = entry->data_offset();
      data.resize(entry->size());
    } else if (const auto at = HostPath(path)) {
      const auto info = xe::filesystem::GetInfo(*at);
      if (!info || info->total_size > kMaxExecutableSize) {
        return data;
      }
      file = *at;
      data.resize(info->total_size);
    }
    if (data.empty() || !xe::filesystem::ReadFileUncached(file, offset, data)) {
      data.clear();
    }
#endif
    return data;
  }

  // The first |size| bytes of the file at |path|, or fewer if it's shorter;
  // empty if it can't be read.
  std::vector<uint8_t> ReadHead(std::string_view path, size_t size) const {
    std::vector<uint8_t> data;
    if (device_) {
      vfs::Entry* entry = device_->ResolvePath(path);
      vfs::File* file = nullptr;
      if (!entry || !entry->size() ||
          XFAILED(
              entry->Open(xe::filesystem::FileAccess::kGenericRead, &file)) ||
          !file) {
        return data;
      }
      data.resize(std::min<size_t>(size, entry->size()));
      size_t read = 0;
      if (XFAILED(file->ReadSync(std::span<uint8_t>(data), 0, &read))) {
        read = 0;
      }
      data.resize(read);
      file->Destroy();
      return data;
    }
    const auto at = HostPath(path);
    FILE* file = at ? xe::filesystem::OpenFile(*at, "rb") : nullptr;
    if (!file) {
      return data;
    }
    data.resize(size);
    data.resize(std::fread(data.data(), 1, data.size(), file));
    std::fclose(file);
    return data;
  }

  bool Has(std::string_view path) const {
    if (device_) {
      return device_->ResolvePath(path) != nullptr;
    }
    return HostPath(path).has_value();
  }

  // The enclosing file already covers disc images and packages. Folder
  // copies also need the stamps of explicitly named secondary modules.
  void StampModule(std::string_view name,
                   std::vector<FileStamp>& stamps) const {
    if (device_ || (IsXexName(name) && name.find('/') == name.npos)) {
      return;
    }
    if (const auto path = HostPath(name)) {
      if (const auto info = xe::filesystem::GetInfo(*path)) {
        stamps.push_back(
            {std::string(name), info->total_size, info->write_timestamp});
      }
    }
  }

  // The names of the executables at the root.
  std::vector<std::string> RootExecutables() const {
    std::vector<std::string> names;
    if (device_) {
      if (vfs::Entry* root = device_->ResolvePath("")) {
        for (const auto& child : root->children()) {
          if (IsXexName(child->name())) {
            names.push_back(child->name());
          }
        }
      }
    } else {
      for (const auto& info : xe::filesystem::ListFiles(folder_)) {
        const std::string name = xe::path_to_utf8(info.name);
        if (info.type == xe::filesystem::FileInfo::Type::kFile &&
            IsXexName(name)) {
          names.push_back(name);
        }
      }
    }
    std::ranges::sort(names);
    return names;
  }

 private:
  // The host file at |path| in the folder, by its parts in any case.
  std::optional<std::filesystem::path> HostPath(std::string_view path) const {
    std::filesystem::path at = folder_;
    for (std::string_view part : xe::utf8::split(path, "/\\")) {
      const auto child = ChildOf(at, part);
      if (!child) {
        return std::nullopt;
      }
      at = *child;
    }
    return at;
  }

  std::filesystem::path folder_;
  std::unique_ptr<vfs::Device> device_;
};

namespace {

struct ExecutableInfo {
  uint32_t title_id = 0;
  uint32_t version = 0;
  uint8_t disc_number = 1;
  uint8_t disc_count = 1;
  bool is_dll = false;
};

std::optional<ExecutableInfo> ReadExecutableInfo(
    std::span<const uint8_t> headers) {
  if (headers.size() < sizeof(xex2_header)) {
    return std::nullopt;
  }
  ExecutableInfo info;
  info.is_dll =
      (uint32_t(
           reinterpret_cast<const xex2_header*>(headers.data())->module_flags) &
       XEX_MODULE_DLL_MODULE) != 0;
  const auto* execution =
      reinterpret_cast<const xex2_opt_execution_info*>(cpu::FindXexOptHeader(
          headers, XEX_HEADER_EXECUTION_INFO, sizeof(xex2_opt_execution_info)));
  if (!execution) {
    return std::nullopt;
  }
  info.title_id = execution->title_id;
  info.version = execution->version_value;
  info.disc_number = execution->disc_number;
  info.disc_count = execution->disc_count;
  return info;
}

// The title's installed updates for |module|, as ContentManager lists them
// and LoadTitleUpdate reads them: the module's path plus "p" in the package,
// under discNNN for a title of several discs.
std::vector<TitleUpdateData> ReadTitleUpdates(
    const std::filesystem::path& content_root, const ExecutableInfo& info,
    std::string_view module) {
  std::vector<TitleUpdateData> updates;
  if (content_root.empty()) {
    return updates;
  }
  const std::filesystem::path dir =
      content_root / fmt::format("{:08X}", info.title_id) / "000B0000";
  if (!xe::filesystem::IsDirectory(dir)) {
    return updates;
  }
  const std::string path =
      (info.disc_count > 1 ? fmt::format("disc{:03}/", info.disc_number)
                           : std::string()) +
      std::string(module) + "p";
  for (const auto& package : xe::filesystem::ListFiles(dir)) {
    const std::string name = xe::path_to_utf8(package.name);
    // ListContent's packages: not headers' folders or the .data of a file.
    if (name.starts_with('.') ||
        (package.type == xe::filesystem::FileInfo::Type::kDirectory &&
         xe::utf8::equal_case(xe::path_to_utf8(package.name.extension()),
                              ".data"))) {
      continue;
    }
    auto files = CopyFiles::Open(dir / package.name, nullptr);
    if (!files) {
      continue;
    }
    std::vector<uint8_t> xexp = files->Read(path);
    if (!xexp.empty()) {
      updates.push_back({name, std::move(xexp)});
    }
  }
  return updates;
}

// The stamps of the files under |dir| (|executables_only|: of its executables
// at the root), named by their path in it, in order. At most |limit| of them.
std::vector<FileStamp> StampsUnder(const std::filesystem::path& dir,
                                   bool executables_only) {
  constexpr size_t kLimit = 4096;
  std::vector<FileStamp> stamps;
  if (executables_only) {
    for (const auto& info : xe::filesystem::ListFiles(dir)) {
      const std::string name = xe::path_to_utf8(info.name);
      if (info.type == xe::filesystem::FileInfo::Type::kFile &&
          IsXexName(name)) {
        stamps.push_back({name, info.total_size, info.write_timestamp});
      }
    }
  } else {
    // Hidden files and folders are left out.
    std::vector<std::filesystem::path> folders = {dir};
    while (!folders.empty() && stamps.size() < kLimit) {
      const std::filesystem::path folder = std::move(folders.back());
      folders.pop_back();
      for (const auto& info : xe::filesystem::ListFiles(folder)) {
        if (stamps.size() >= kLimit) {
          break;
        }
        if (xe::path_to_utf8(info.name).starts_with('.')) {
          continue;
        }
        const std::filesystem::path path = folder / info.name;
        const bool is_file = info.type == xe::filesystem::FileInfo::Type::kFile;
        stamps.push_back({xe::path_to_utf8(path.lexically_relative(dir)),
                          is_file ? info.total_size : 0, info.write_timestamp});
        if (!is_file) {
          folders.push_back(path);
        }
      }
    }
  }
  std::ranges::sort(stamps, {}, &FileStamp::name);
  return stamps;
}

// The size the loader gives the module's image (XexModule::image_size): its
// pages in the heap's page size, within the image read.
uint32_t LoadedImageSize(const cpu::XexHostImage& image) {
  const xex2_security_info* security = cpu::FindXexSecurityInfo(image.headers);
  const auto heap = cpu::GetXexImageHeap(image.base_address);
  if (!security || !heap) {
    return 0;
  }
  const uint64_t page_size = heap->page_size;
  uint64_t size = 0;
  for (uint32_t i = 0; i < security->page_descriptor_count; ++i) {
    xex2_page_descriptor descriptor;
    descriptor.value = xe::byte_swap(security->page_descriptors[i].value);
    size += descriptor.page_count * page_size;
  }
  return uint32_t(std::min<uint64_t>(size, image.data.size()));
}

bool KnowsHash(patcher::Patcher& patcher, uint32_t title_id, uint64_t hash) {
  for (const auto& file : patcher.patch_db().GetTitleFiles(title_id)) {
    if (!file.BuildName(hash).empty() ||
        std::ranges::find(file.hashes, hash) != file.hashes.end()) {
      return true;
    }
  }
  return false;
}

// Whether the image's pages match the digests in its headers: not cut short,
// changed, or read wrong.
bool PagesMatch(const cpu::XexHostImage& image) {
  const xex2_security_info* security = cpu::FindXexSecurityInfo(image.headers);
  const auto heap = cpu::GetXexImageHeap(image.base_address);
  return security && heap &&
         cpu::XexModule::PageDigestsMatch(*security, image.data,
                                          heap->page_size);
}

// CheckExecutablePatches on the executable's image.
CopyPatchCheck CheckImagePatches(patcher::Patcher& patcher,
                                 std::string_view module,
                                 std::optional<cpu::XexHostImage> image,
                                 std::span<const TitleUpdateData> updates,
                                 const ExtendedEdramFn& extended_edram) {
  CopyPatchCheck check;
  check.module = module;
  if (!image) {
    check.failure = CopyCheckFailure::kExecutableUnreadable;
    return check;
  }
  const auto info = ReadExecutableInfo(image->headers);
  if (!info) {
    check.failure = CopyCheckFailure::kExecutableUnreadable;
    return check;
  }
  check.title_id = info->title_id;
  check.version = info->version;
  check.is_title_module = !info->is_dll;
  // Not cut short or changed: an image other than the headers' has a hash
  // no patch file names for a reason other than its version.
  if (!PagesMatch(*image)) {
    check.failure = CopyCheckFailure::kExecutableDamaged;
    return check;
  }

  // The update, as KernelState::ApplyTitleUpdate picks it.
  std::vector<cpu::TitleUpdateCandidate> candidates;
  for (const TitleUpdateData& update : updates) {
    std::span<const uint8_t> patch_headers(update.xexp);
    const auto* header =
        reinterpret_cast<const xex2_header*>(patch_headers.data());
    if (patch_headers.size() >= sizeof(xex2_header) &&
        header->header_size <= patch_headers.size()) {
      patch_headers = patch_headers.first(header->header_size);
    }
    const auto fit =
        cpu::GetTitleUpdateFit(image->headers, patch_headers, image->dev_kit);
    candidates.push_back({fit, fit != cpu::TitleUpdateFit::kNone
                                   ? cpu::GetPatchTargetVersion(patch_headers)
                                   : 0});
  }
  if (const auto best = cpu::PickTitleUpdate(candidates)) {
    if (cpu::XexModule::ApplyPatchToHostImage(*image, updates[*best].xexp)) {
      check.failure = CopyCheckFailure::kUpdateFails;
      return check;
    }
    check.update = updates[*best].name;
    if (const auto updated = ReadExecutableInfo(image->headers)) {
      check.version = updated->version;
    }
  }

  // Its code as loaded, which is what the patches' patterns and checks read.
  const auto hash = cpu::LoadXexHostImageCode(*image);
  if (!hash) {
    check.failure = CopyCheckFailure::kVersionUnknown;
    return check;
  }
  check.module_hash = *hash;
  const uint32_t size = LoadedImageSize(*image);
  const bool extended =
      extended_edram
          ? extended_edram(patcher.NeedsExtendedEdram(check.title_id))
          : false;
  check.patches = patcher.CheckPatches(
      check.title_id, check.module_hash,
      patcher::PatchImage{image->data.data(), image->base_address, size},
      check.is_title_module, extended, module);
  for (const auto& file : patcher.patch_db().GetTitleFiles(check.title_id)) {
    check.build = file.BuildName(check.module_hash);
    if (!check.build.empty()) {
      break;
    }
  }
  return check;
}

constexpr std::pair<CopyCheckFailure, std::string_view> kFailureNames[] = {
    {CopyCheckFailure::kNone, ""},
    {CopyCheckFailure::kMissing, "missing"},
    {CopyCheckFailure::kUnreadable, "unreadable"},
    {CopyCheckFailure::kExecutableUnreadable, "executable_unreadable"},
    {CopyCheckFailure::kExecutableDamaged, "executable_damaged"},
    {CopyCheckFailure::kUpdateFails, "update_fails"},
    {CopyCheckFailure::kVersionUnknown, "version_unknown"},
};
}  // namespace

std::string_view CopyCheckFailureName(CopyCheckFailure failure) {
  for (const auto& [value, name] : kFailureNames) {
    if (value == failure) {
      return name;
    }
  }
  return "unreadable";
}

CopyCheckFailure CopyCheckFailureFromName(std::string_view name) {
  for (const auto& [value, known] : kFailureNames) {
    if (known == name) {
      return value;
    }
  }
  return CopyCheckFailure::kUnreadable;
}

CopyPatchCheck CheckExecutablePatches(patcher::Patcher& patcher,
                                      std::string_view module,
                                      std::span<const uint8_t> xex,
                                      std::span<const TitleUpdateData> updates,
                                      const ExtendedEdramFn& extended_edram) {
  return CheckImagePatches(patcher, module, cpu::ReadXexHostImage(xex), updates,
                           extended_edram);
}

CopyPatchCheck CheckCopyPatches(patcher::Patcher& patcher,
                                const std::filesystem::path& copy,
                                const std::filesystem::path& content_root,
                                const ExtendedEdramFn& extended_edram,
                                const CopyCheckInputs* inputs) {
  CopyPatchCheck check;
  bool is_folder_xex = inputs && inputs->is_folder_xex;
  std::shared_ptr<const CopyFiles> files = inputs ? inputs->files : nullptr;
  if (!files) {
    if (!xe::filesystem::PathExists(copy)) {
      check.failure = CopyCheckFailure::kMissing;
      return check;
    }
    files = CopyFiles::Open(copy, &is_folder_xex);
  }
  if (!files) {
    check.failure = CopyCheckFailure::kUnreadable;
    return check;
  }
  const std::string default_name =
      is_folder_xex ? std::string(xe::path_to_utf8(copy.filename()))
                    : std::string("default.xex");

  auto check_module = [&](const std::string& name) {
    std::vector<uint8_t> xex = files->Read(name);
    if (xex.empty()) {
      CopyPatchCheck failed;
      failed.module = name;
      failed.failure = CopyCheckFailure::kExecutableUnreadable;
      return failed;
    }
    auto image = cpu::ReadXexHostImage(xex);
    // A file on a network share can read wrong, as UserModule::LoadFromFile
    // finds: an image whose pages don't match is read once more past the
    // file cache, so only a copy that is itself damaged says so.
    if (image && !PagesMatch(*image)) {
      const std::vector<uint8_t> again = files->ReadUncached(name);
      if (!again.empty() && again != xex) {
        if (auto reread = cpu::ReadXexHostImage(again)) {
          image = std::move(reread);
        }
      }
    }
    xex = {};
    // The title's updates for this module.
    std::vector<TitleUpdateData> updates;
    if (image) {
      if (const auto info = ReadExecutableInfo(image->headers)) {
        updates = ReadTitleUpdates(content_root, *info, name);
      }
    }
    return CheckImagePatches(patcher, name, std::move(image), updates,
                             extended_edram);
  };

  check = check_module(default_name);
  if (!check.checked() ||
      (KnowsHash(patcher, check.title_id, check.module_hash) &&
       !check.patches.empty()) ||
      patcher.patch_db().GetTitleFiles(check.title_id).empty()) {
    return check;
  }

  // default.xex can be a launcher, or load the game as a DLL: then the module
  // the title's files know may be in a subdirectory. Those the files
  // name for a build first.
  std::vector<std::string> names;
  for (const auto& file : patcher.patch_db().GetTitleFiles(check.title_id)) {
    for (const auto& [build, module] : file.build_modules) {
      if (files->Has(module)) {
        names.push_back(module);
      }
    }
  }
  for (std::string& name : files->RootExecutables()) {
    names.push_back(std::move(name));
  }
  // Prefer a known build, then the module with the most matching patches. A
  // game with a splash module and a main one is told by the main one.
  auto matches = [](const CopyPatchCheck& c) {
    return std::ranges::count_if(c.patches, [](const auto& state) {
      return state.failure == patcher::PatchFailure::kNone;
    });
  };
  std::optional<CopyPatchCheck> best;
  bool best_known = false;
  std::vector<std::string> tried = {default_name};
  for (const std::string& name : names) {
    if (std::ranges::any_of(tried, [&](const std::string& t) {
          return xe::utf8::equal_case(t, name);
        })) {
      continue;
    }
    if (tried.size() > kMaxModules) {
      break;
    }
    tried.push_back(name);
    CopyPatchCheck other = check_module(name);
    if (!other.checked() || other.title_id != check.title_id) {
      continue;
    }
    const bool known = KnowsHash(patcher, other.title_id, other.module_hash);
    if (!known && (other.is_title_module || !matches(other))) {
      continue;
    }
    if (!best || (known && !best_known) ||
        (known == best_known && matches(other) > matches(*best))) {
      best_known = known;
      best = std::move(other);
    }
  }
  if (best) {
    return std::move(*best);
  }
  return check;
}

CopyCheckInputs ReadCopyCheckInputs(const std::filesystem::path& copy,
                                    const std::filesystem::path& content_root,
                                    patcher::Patcher* patcher) {
  CopyCheckInputs inputs;
  bool is_folder_xex = false;
  const auto found = xe::filesystem::GetInfo(copy);
  if (!found) {
    return inputs;
  }
  if (found->type == xe::filesystem::FileInfo::Type::kDirectory) {
    inputs.copy = StampsUnder(copy, true);
  } else {
    inputs.copy.push_back({xe::path_to_utf8(copy.filename()), found->total_size,
                           found->write_timestamp});
    std::filesystem::path data = copy;
    data += ".data";
    if (xe::filesystem::IsDirectory(data)) {
      for (FileStamp& stamp : StampsUnder(data, false)) {
        stamp.name = ".data/" + stamp.name;
        inputs.copy.push_back(std::move(stamp));
      }
    }
  }
  std::shared_ptr<const CopyFiles> files =
      CopyFiles::Open(copy, &is_folder_xex);
  if (!files) {
    return inputs;
  }
  inputs.files = files;
  inputs.is_folder_xex = is_folder_xex;
  if (is_folder_xex) {
    inputs.copy = StampsUnder(copy.parent_path(), true);
  }
  const std::string name = is_folder_xex ? xe::path_to_utf8(copy.filename())
                                         : std::string("default.xex");
  // The headers: their size is in the first of them.
  std::vector<uint8_t> headers = files->ReadHead(name, sizeof(xex2_header));
  if (headers.size() < sizeof(xex2_header)) {
    return inputs;
  }
  const uint32_t header_size =
      reinterpret_cast<const xex2_header*>(headers.data())->header_size;
  if (header_size < sizeof(xex2_header) || header_size > kMaxHeaderSize) {
    return inputs;
  }
  headers = files->ReadHead(name, header_size);
  const auto* security = cpu::FindXexSecurityInfo(headers);
  const auto info = ReadExecutableInfo(headers);
  if (!security || !info) {
    return inputs;
  }
  const auto* begin = reinterpret_cast<const uint8_t*>(security);
  const auto* end = reinterpret_cast<const uint8_t*>(
      security->page_descriptors + security->page_descriptor_count);
  inputs.security = XXH3_64bits(begin, size_t(end - begin));
  inputs.title_id = info->title_id;
  inputs.disc_number = info->disc_number;
  inputs.disc_count = info->disc_count;
  if (patcher && (is_folder_xex ||
                  found->type == xe::filesystem::FileInfo::Type::kDirectory)) {
    for (const auto& file :
         patcher->patch_db().GetTitleFiles(inputs.title_id)) {
      for (const auto& [build, module] : file.build_modules) {
        files->StampModule(module, inputs.copy);
      }
    }
    std::ranges::sort(inputs.copy, {}, &FileStamp::name);
  }
  if (!content_root.empty() && inputs.title_id) {
    inputs.updates = StampsUnder(
        content_root / fmt::format("{:08X}", inputs.title_id) / "000B0000",
        false);
  }
  return inputs;
}

}  // namespace app
}  // namespace xe
