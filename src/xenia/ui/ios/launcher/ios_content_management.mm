/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/launcher/ios_content_management.h"

#include "xenia/ui/ios/shared/ios_edge_adapter.h"

#include <copyfile.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <string_view>
#include <system_error>

#include "xenia/base/filesystem.h"
#include "xenia/base/logging.h"
#include "xenia/base/string.h"
#include "xenia/base/utf8.h"
#include "xenia/kernel/title_id_utils.h"
#include "xenia/kernel/xam/content_manager.h"
#include "xenia/ui/ios/launcher/ios_game_library_store.h"
#import "xenia/ui/ios/shared/ios_host_capabilities.h"
#import "xenia/ui/ios/shared/ios_system_utils.h"
#import "xenia/ui/ios/shared/ios_view_helpers.h"
#include "xenia/ui/system_files_source_ios.h"
#include "xenia/vfs/devices/xcontent_container_device.h"
#include "xenia/vfs/stfs_metadata.h"
#include "xenia/vfs/virtual_file_system.h"
#include "xenia/vfs/xex_metadata.h"

namespace {

constexpr const char* kLinkedContentMarkerSuffix = ".xenia-ios-link";
// Where the DLC layout migration sets a package's old folder while it works.
constexpr const char* kMigrateAsideSuffix = ".xenios-migrate";

// A title update's package header, kept beside the emulator's own header
// file for it: {title}/Headers/000B0000/{pkg}.xenios-metadata.
constexpr const char* kTitleUpdateMetadataSuffix = ".xenios-metadata";

constexpr const char* kLinkedContentMarkerVersion = "version=1";
constexpr std::string_view kLinkedContentSourcePrefix = "source_path=";
constexpr std::string_view kLinkedContentRelativePrefix = "relative_path=";

// Package installs hold it shared; the layout migration needs it exclusively,
// as it briefly renames a folder over the name an install writes its file to.
std::shared_mutex g_dlc_install_mutex;

// The name a package is installed under.
std::string StoredPackageName(const std::filesystem::path& package_path) {
  return xe::kernel::xam::ContentManager::StoredPackageFileName(package_path.filename().string());
}

// The marker sits beside the package, named after it.
std::filesystem::path LinkedContentMarkerPathForPackage(const std::filesystem::path& package_path) {
  return package_path.parent_path() /
         (package_path.filename().string() + kLinkedContentMarkerSuffix);
}

std::filesystem::path ContentSidecarPath(const std::filesystem::path& package_path) {
  std::filesystem::path sidecar_path = package_path;
  sidecar_path += ".data";
  return sidecar_path;
}

bool EndsWith(std::string_view text, std::string_view suffix) {
  return text.size() >= suffix.size() &&
         text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool ReadLinkedContentMarker(const std::filesystem::path& package_path,
                             std::filesystem::path* source_path_out,
                             std::filesystem::path* relative_path_out) {
  if (source_path_out) {
    source_path_out->clear();
  }
  if (relative_path_out) {
    relative_path_out->clear();
  }

  std::ifstream marker(LinkedContentMarkerPathForPackage(package_path), std::ios::binary);
  if (!marker) {
    return false;
  }

  std::string line;
  std::filesystem::path source_path;
  std::filesystem::path relative_path;
  while (std::getline(marker, line)) {
    if (line.rfind(kLinkedContentSourcePrefix, 0) == 0) {
      source_path = std::filesystem::path(line.substr(kLinkedContentSourcePrefix.size()));
    } else if (line.rfind(kLinkedContentRelativePrefix, 0) == 0) {
      relative_path = std::filesystem::path(line.substr(kLinkedContentRelativePrefix.size()));
    }
  }

  if (source_path.empty()) {
    return false;
  }
  if (source_path_out) {
    *source_path_out = std::move(source_path);
  }
  if (relative_path_out) {
    *relative_path_out = std::move(relative_path);
  }
  return true;
}

bool WriteLinkedContentMarker(const std::filesystem::path& package_path,
                              const std::filesystem::path& source_path,
                              const std::filesystem::path& relative_path,
                              std::string* error_message_out) {
  std::ofstream marker(LinkedContentMarkerPathForPackage(package_path),
                       std::ios::binary | std::ios::trunc);
  if (!marker) {
    if (error_message_out) {
      *error_message_out = "Failed writing linked content marker.";
    }
    return false;
  }

  marker << kLinkedContentMarkerVersion << '\n';
  marker << kLinkedContentSourcePrefix << source_path.string() << '\n';
  marker << kLinkedContentRelativePrefix << relative_path.string() << '\n';
  if (!marker.good()) {
    if (error_message_out) {
      *error_message_out = "Failed writing linked content marker.";
    }
    return false;
  }
  return true;
}

bool LinkFileReplacing(const std::filesystem::path& source,
                       const std::filesystem::path& destination, std::string* error_message_out) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(source, ec) || ec) {
    if (error_message_out) {
      *error_message_out = "Linked content source file is unavailable.";
    }
    return false;
  }

  ec.clear();
  std::filesystem::remove(destination, ec);
  ec.clear();
  std::filesystem::create_directories(destination.parent_path(), ec);
  if (ec) {
    if (error_message_out) {
      *error_message_out = "Failed creating linked content folder: " + ec.message();
    }
    return false;
  }

  ec.clear();
  std::filesystem::create_symlink(source, destination, ec);
  if (ec) {
    if (error_message_out) {
      *error_message_out = "Failed linking content file: " + ec.message();
    }
    return false;
  }
  return true;
}

bool LinkDirectoryFilesRecursive(const std::filesystem::path& source,
                                 const std::filesystem::path& destination,
                                 std::string* error_message_out) {
  std::error_code ec;
  std::filesystem::remove_all(destination, ec);
  ec.clear();
  std::filesystem::create_directories(destination, ec);
  if (ec) {
    if (error_message_out) {
      *error_message_out = "Failed creating linked content data folder: " + ec.message();
    }
    return false;
  }

  std::filesystem::recursive_directory_iterator it(source, ec);
  std::filesystem::recursive_directory_iterator end;
  for (; !ec && it != end; it.increment(ec)) {
    const std::filesystem::path source_entry = it->path();
    const std::filesystem::path relative_path = std::filesystem::relative(source_entry, source, ec);
    if (ec) {
      break;
    }
    const std::filesystem::path destination_entry = destination / relative_path;

    const std::filesystem::file_status link_status = it->symlink_status(ec);
    if (ec) {
      break;
    }
    if (std::filesystem::is_symlink(link_status)) {
      if (error_message_out) {
        *error_message_out = "Linked content data folder contains an unsupported symlink.";
      }
      return false;
    }
    if (std::filesystem::is_directory(link_status)) {
      std::filesystem::create_directories(destination_entry, ec);
      if (ec) {
        break;
      }
      continue;
    }
    if (std::filesystem::is_regular_file(link_status)) {
      if (!LinkFileReplacing(source_entry, destination_entry, error_message_out)) {
        return false;
      }
      continue;
    }

    if (error_message_out) {
      *error_message_out = "Linked content data folder contains an unsupported file type.";
    }
    return false;
  }

  if (ec) {
    if (error_message_out) {
      *error_message_out = "Failed linking content data folder: " + ec.message();
    }
    return false;
  }
  return true;
}

// Links the package file itself at |package_path| (and its ".data" sidecar
// beside it), which is how the content manager finds a package kept as a file.
bool RebuildLinkedContentProjection(const std::filesystem::path& package_path,
                                    const std::filesystem::path& source_package_path,
                                    std::string* error_message_out) {
  if (error_message_out) {
    *error_message_out = "";
  }

  std::error_code ec;
  std::filesystem::remove_all(package_path, ec);
  ec.clear();
  std::filesystem::remove_all(ContentSidecarPath(package_path), ec);

  if (!LinkFileReplacing(source_package_path, package_path, error_message_out)) {
    return false;
  }

  if (HasContentSidecarDataDirectory(source_package_path)) {
    if (!LinkDirectoryFilesRecursive(ContentSidecarPath(source_package_path),
                                     ContentSidecarPath(package_path), error_message_out)) {
      return false;
    }
  }

  return true;
}

// XeniOS 2.3.1 and older installed DLC as {root}/{stem}/{file} (plus
// {file}.data). The content manager mounts that folder as an extracted package
// holding one file, so titles found no DLC in it. Moves such a package up to
// {root}/{file}. Only touches a folder holding exactly that one package file
// and its sidecar.
void MigrateNestedDlcPackage(const std::filesystem::path& root,
                             const std::filesystem::path& folder) {
  std::error_code ec;
  std::filesystem::path package_name;
  bool has_sidecar = false;
  size_t child_count = 0;
  std::filesystem::directory_iterator it(folder, ec);
  std::filesystem::directory_iterator end;
  for (; !ec && it != end; it.increment(ec)) {
    ++child_count;
    std::error_code type_ec;
    const auto status = it->symlink_status(type_ec);
    if (type_ec) {
      return;
    }
    const std::string name = it->path().filename().string();
    if (std::filesystem::is_directory(status) && EndsWith(name, ".data")) {
      has_sidecar = true;
    } else if (std::filesystem::is_regular_file(status) || std::filesystem::is_symlink(status)) {
      if (!package_name.empty()) {
        return;
      }
      package_name = it->path().filename();
    } else {
      return;
    }
  }
  if (ec || package_name.empty() || child_count != (has_sidecar ? 2u : 1u) ||
      EndsWith(package_name.string(), ".part")) {
    return;
  }
  // A title that listed the folder before may have given it the name it can be opened by.
  const std::string folder_name = xe_content_package_directory_name(package_name);
  if (folder.filename() != folder_name && folder.filename() != StoredPackageName(folder_name)) {
    return;
  }
  if (has_sidecar &&
      !std::filesystem::is_directory(ContentSidecarPath(folder / package_name), ec)) {
    return;
  }
  const std::filesystem::path target = root / package_name;
  if (has_sidecar &&
      std::filesystem::exists(std::filesystem::symlink_status(ContentSidecarPath(target), ec))) {
    return;
  }
  const std::filesystem::path old_marker = LinkedContentMarkerPathForPackage(folder);
  const bool linked = std::filesystem::exists(old_marker, ec);
  // A linked package's source can be outside the sandbox scope during the
  // scan, so trust the marker for it.
  if (!linked && !xe::vfs::ExtractStfsMetadata(folder / package_name).has_value()) {
    return;
  }

  std::filesystem::path source_folder = folder;
  if (target == folder) {
    // The usual case: package files have no extension, so the folder already
    // has the package's name.
    source_folder = root / (folder.filename().string() + kMigrateAsideSuffix);
    std::filesystem::rename(folder, source_folder, ec);
    if (ec) {
      XELOGW("DLC layout migration: could not move aside {}: {}", xe::strip_pii(folder.string()),
             ec.message());
      return;
    }
  } else if (std::filesystem::exists(std::filesystem::symlink_status(target, ec))) {
    return;
  }

  std::filesystem::rename(source_folder / package_name, target, ec);
  if (ec) {
    XELOGW("DLC layout migration: could not move {}: {}",
           xe::strip_pii((source_folder / package_name).string()), ec.message());
    if (source_folder != folder) {
      std::error_code undo_ec;
      std::filesystem::rename(source_folder, folder, undo_ec);
    }
    return;
  }
  if (has_sidecar) {
    std::filesystem::rename(ContentSidecarPath(source_folder / package_name),
                            ContentSidecarPath(target), ec);
    if (ec) {
      XELOGW("DLC layout migration: could not move the data of {}: {}",
             xe::strip_pii(target.string()), ec.message());
    }
  }
  if (linked) {
    std::error_code marker_ec;
    std::filesystem::rename(old_marker, LinkedContentMarkerPathForPackage(target), marker_ec);
  }
  std::error_code remove_ec;
  std::filesystem::remove(source_folder, remove_ec);
  XELOGI("DLC layout migration: moved {} out of its folder", xe::strip_pii(target.string()));
}

// A migration stopped part way (the app was closed) leaves its folder set
// aside: put it back if the package hadn't moved yet, else move what's left.
void ResumeNestedDlcMigration(const std::filesystem::path& root,
                              const std::filesystem::path& aside) {
  std::string name = aside.filename().string();
  name.resize(name.size() - std::strlen(kMigrateAsideSuffix));
  const std::filesystem::path target = root / name;
  std::error_code ec;
  const auto target_status = std::filesystem::symlink_status(target, ec);
  if (!std::filesystem::exists(target_status)) {
    std::filesystem::rename(aside, target, ec);
    if (!ec) {
      MigrateNestedDlcPackage(root, target);
    }
    return;
  }
  if (std::filesystem::is_directory(target_status)) {
    return;
  }
  const std::filesystem::path sidecar = ContentSidecarPath(aside / name);
  if (std::filesystem::is_directory(sidecar, ec) &&
      !std::filesystem::exists(std::filesystem::symlink_status(ContentSidecarPath(target), ec))) {
    std::filesystem::rename(sidecar, ContentSidecarPath(target), ec);
  }
  std::filesystem::remove(aside, ec);
  if (ec) {
    XELOGW("DLC layout migration: could not finish {}: {}", xe::strip_pii(target.string()),
           ec.message());
  }
}

// {title}/Headers/000B0000/{pkg}{suffix}, where the emulator keeps the header
// of an installed title update ({suffix} ".header") and this module its own
// copy of the package header.
std::filesystem::path TitleUpdateHeaderPath(const std::filesystem::path& package_path,
                                            const char* suffix) {
  const std::filesystem::path type_root = package_path.parent_path();
  return type_root.parent_path() / "Headers" / type_root.filename() /
         (package_path.filename().string() + suffix);
}

bool ApplyStfsMetadata(const std::filesystem::path& path, IOSInstalledContentEntry* entry) {
  auto metadata = xe::vfs::ExtractStfsMetadata(path);
  if (!metadata.has_value()) {
    return false;
  }
  entry->display_name = std::move(metadata->display_name);
  entry->description = std::move(metadata->description);
  entry->publisher = std::move(metadata->publisher);
  entry->version = metadata->version;
  entry->thumbnail_data = !metadata->thumbnail_data.empty() ? std::move(metadata->thumbnail_data)
                                                            : std::move(metadata->icon_data);
  return true;
}

// The display name out of the emulator's own title update header: an
// XCONTENT_AGGREGATE_DATA, its name 128 big-endian UTF-16 units at offset 8.
std::string ReadAggregateHeaderDisplayName(const std::filesystem::path& header_path) {
  std::ifstream file(header_path, std::ios::binary);
  if (!file) {
    return {};
  }
  uint8_t raw[8 + 256] = {};
  if (!file.read(reinterpret_cast<char*>(raw), sizeof(raw))) {
    return {};
  }
  std::u16string name;
  for (size_t i = 0; i < 128; ++i) {
    const char16_t unit = char16_t((raw[8 + i * 2] << 8) | raw[8 + i * 2 + 1]);
    if (!unit) {
      break;
    }
    name.push_back(unit);
  }
  return name.empty() ? std::string() : xe::to_utf8_lossy(name);
}

void ReadInstalledContentMetadata(IOSInstalledContentEntry* entry) {
  if (entry->kind == IOSInstalledContentKind::kDlc) {
    // A linked package's source may be out of reach; it shows its file name.
    ApplyStfsMetadata(entry->path, entry);
    return;
  }
  if (ApplyStfsMetadata(TitleUpdateHeaderPath(entry->path, kTitleUpdateMetadataSuffix), entry)) {
    return;
  }
  // Installed before this module kept the package header: the emulator's
  // header is the whole package header in upstream's layout, else has its name.
  const std::filesystem::path header_path = TitleUpdateHeaderPath(entry->path, ".header");
  if (!ApplyStfsMetadata(header_path, entry)) {
    entry->display_name = ReadAggregateHeaderDisplayName(header_path);
  }
}

}  // namespace

bool HasContentSidecarDataDirectory(const std::filesystem::path& path) {
  std::filesystem::path sidecar_path = path;
  sidecar_path += ".data";
  return xe::filesystem::IsDirectory(sidecar_path);
}

std::filesystem::path xe_title_content_root(uint32_t title_id) {
  char title_id_buffer[9] = {};
  std::snprintf(title_id_buffer, sizeof(title_id_buffer), "%08X", title_id);
  return xe_get_ios_storage_root() / "content" / "0000000000000000" / title_id_buffer;
}

std::filesystem::path xe_title_update_content_root(uint32_t title_id) {
  return xe_title_content_root(title_id) / "000B0000";
}

std::filesystem::path xe_dlc_content_root(uint32_t title_id) {
  return xe_title_content_root(title_id) / "00000002";
}

NSString* xe_installed_content_kind_label(IOSInstalledContentKind kind) {
  switch (kind) {
    case IOSInstalledContentKind::kTitleUpdate:
      return NSLocalizedString(@"Title Update", @"content management: title");
    case IOSInstalledContentKind::kDlc:
      return NSLocalizedString(@"DLC", @"content management: user-visible text");
  }
  return NSLocalizedString(@"Content", @"content management: user-visible text");
}

NSString* xe_installed_content_display_name(const IOSInstalledContentEntry& entry) {
  return ToNSString(entry.display_name.empty() ? entry.name : entry.display_name);
}

NSString* xe_installed_content_detail(const IOSInstalledContentEntry& entry) {
  NSMutableArray<NSString*>* parts =
      [NSMutableArray arrayWithObject:xe_installed_content_kind_label(entry.kind)];
  if (entry.kind == IOSInstalledContentKind::kTitleUpdate && entry.version) {
    [parts addObject:[NSString
                         stringWithFormat:NSLocalizedString(
                                              @"v%@", @"content management: a title update's "
                                                      @"version; %@ is like 1.0.2.0"),
                                          ToNSString(
                                              xe::vfs::XexVersion::FromValue(entry.version)
                                                  .ToString())]];
  }
  if (entry.linked) {
    [parts addObject:NSLocalizedString(@"Linked",
                                       @"content management: an add-on linked from a folder")];
  }
  return [parts componentsJoinedByString:@" · "];
}

UIImage* xe_installed_content_thumbnail(const IOSInstalledContentEntry& entry) {
  if (entry.thumbnail_data.empty()) {
    return nil;
  }
  NSData* data = [NSData dataWithBytes:entry.thumbnail_data.data()
                                length:entry.thumbnail_data.size()];
  return [UIImage imageWithData:data];
}

std::string xe_content_package_directory_name(const std::filesystem::path& package_path) {
  std::string name = package_path.stem().string();
  if (name.empty()) {
    name = package_path.filename().string();
  }
  return name;
}

bool xe_read_selected_content_package(const std::filesystem::path& path,
                                      IOSSelectedContentPackage* package_out,
                                      NSString** error_message_out) {
  if (error_message_out) {
    *error_message_out = nil;
  }

  auto metadata = xe::vfs::ExtractStfsMetadata(path);
  if (!metadata.has_value()) {
    if (error_message_out) {
      *error_message_out = NSLocalizedString(@"Could not read the content package header.",
                                             @"content management: error message");
    }
    return false;
  }

  if (xe::ui::IOSContentDataFileCount(path) > 0 && !HasContentSidecarDataDirectory(path)) {
    if (error_message_out) {
      *error_message_out =
          NSLocalizedString(@"This content package is missing its required .data sidecar folder.",
                            @"content management: error message");
    }
    return false;
  }

  if (package_out) {
    package_out->title_id = metadata->title_id;
    package_out->media_id = metadata->media_id;
    package_out->display_name = std::move(metadata->display_name);
    package_out->version = metadata->version;
    package_out->content_type = static_cast<xe::XContentType>(metadata->content_type);
    package_out->path = path;
  }
  return true;
}

bool xe_copy_directory_recursive(const std::filesystem::path& source,
                                 const std::filesystem::path& destination,
                                 std::string* error_message_out) {
  std::error_code ec;
  std::filesystem::remove_all(destination, ec);
  ec.clear();
  std::filesystem::copy(
      source, destination,
      std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing,
      ec);
  if (ec) {
    if (error_message_out) {
      *error_message_out = ec.message();
    }
    return false;
  }
  return true;
}

bool xe_copy_content_package_into_root(const IOSSelectedContentPackage& package_info,
                                       const std::filesystem::path& destination_root,
                                       XeniaIOSFileTransfer* transfer,
                                       XeniaIOSFileTransferProgress progress,
                                       std::string* error_message_out) {
  if (error_message_out) {
    *error_message_out = "";
  }

  std::shared_lock<std::shared_mutex> install_lock(g_dlc_install_mutex);
  std::error_code ec;
  std::filesystem::create_directories(destination_root, ec);
  if (ec) {
    if (error_message_out) {
      *error_message_out = "Failed creating content folder: " + ec.message();
    }
    return false;
  }
  XeniaIOSExcludeFromBackup([NSString stringWithUTF8String:destination_root.c_str()]);

  // The package file goes straight into the content type folder: the content
  // manager mounts a file there as the package and a folder as its extracted
  // contents.
  const std::filesystem::path destination_file =
      destination_root / StoredPackageName(package_info.path);
  // The package file is first so it is renamed into place last, after its
  // ".data" sidecar folder.
  NSMutableArray<NSArray<NSString*>*>* pairs = [NSMutableArray
      arrayWithObject:@[
        [NSString stringWithUTF8String:package_info.path.c_str()],
        [NSString stringWithUTF8String:destination_file.c_str()]
      ]];
  if (HasContentSidecarDataDirectory(package_info.path)) {
    std::filesystem::path source_sidecar = package_info.path;
    source_sidecar += ".data";
    std::filesystem::path destination_sidecar = destination_file;
    destination_sidecar += ".data";
    [pairs addObject:@[
      [NSString stringWithUTF8String:source_sidecar.c_str()],
      [NSString stringWithUTF8String:destination_sidecar.c_str()]
    ]];
  }

  transfer.replacesExisting = YES;
  NSError* copy_error = nil;
  if (![transfer copyPairs:pairs progress:progress error:&copy_error]) {
    if (error_message_out) {
      *error_message_out = copy_error.localizedDescription
                               ? std::string([copy_error.localizedDescription UTF8String])
                               : std::string("Failed copying package.");
    }
    return false;
  }
  if (transfer.skippedItemCount > 0 && error_message_out) {
    // Success with a warning: callers show it when the text is not empty.
    *error_message_out = "Copied, but " + std::to_string(transfer.skippedItemCount) +
                         " item(s) (links or special files) were skipped.";
  }
  return true;
}

void xe_exclude_installed_content_from_backup() {
  @autoreleasepool {
    const std::filesystem::path user_root =
        xe_get_ios_storage_root() / "content" / "0000000000000000";
    std::error_code ec;
    std::filesystem::directory_iterator it(user_root, ec);
    std::filesystem::directory_iterator end;
    for (; !ec && it != end; it.increment(ec)) {
      if (!it->is_directory(ec)) {
        continue;
      }
      for (const char* type_directory : {"000B0000", "00000002"}) {
        const std::filesystem::path root = it->path() / type_directory;
        if (std::filesystem::is_directory(root, ec)) {
          XeniaIOSExcludeFromBackup([NSString stringWithUTF8String:root.c_str()]);
          if (std::string(type_directory) == "00000002") {
            // Partial DLC copies left by a killed app; live ones are registered and skipped.
            XeniaIOSSweepStalePartFiles(root);
            std::error_code package_ec;
            std::filesystem::directory_iterator package_it(root, package_ec);
            for (; !package_ec && package_it != end; package_it.increment(package_ec)) {
              std::error_code dir_ec;
              if (package_it->is_directory(dir_ec)) {
                XeniaIOSSweepStalePartFiles(package_it->path());
              }
            }
          }
        }
      }
    }
  }
}

void xe_migrate_nested_dlc_packages() {
  static std::mutex migration_mutex;
  std::lock_guard<std::mutex> lock(migration_mutex);
  // Skip while an install runs (it can take minutes); the next scan retries.
  std::unique_lock<std::shared_mutex> install_lock(g_dlc_install_mutex, std::try_to_lock);
  if (!install_lock.owns_lock()) {
    return;
  }
  const std::filesystem::path user_root =
      xe_get_ios_storage_root() / "content" / "0000000000000000";
  std::error_code ec;
  std::filesystem::directory_iterator it(user_root, ec);
  std::filesystem::directory_iterator end;
  for (; !ec && it != end; it.increment(ec)) {
    const std::filesystem::path root = it->path() / "00000002";
    std::vector<std::filesystem::path> folders;
    std::error_code root_ec;
    std::filesystem::directory_iterator package_it(root, root_ec);
    for (; !root_ec && package_it != end; package_it.increment(root_ec)) {
      std::error_code type_ec;
      if (package_it->symlink_status(type_ec).type() == std::filesystem::file_type::directory &&
          !EndsWith(package_it->path().filename().string(), ".data")) {
        folders.push_back(package_it->path());
      }
    }
    for (const auto& folder : folders) {
      if (EndsWith(folder.filename().string(), kMigrateAsideSuffix)) {
        ResumeNestedDlcMigration(root, folder);
      } else {
        MigrateNestedDlcPackage(root, folder);
      }
    }
  }
}

void xe_save_title_update_metadata(const std::filesystem::path& package_path) {
  auto header = xe::vfs::XContentContainerDevice::ReadContainerHeader(package_path);
  if (!header || !header->content_header.is_magic_valid() ||
      header->content_metadata.content_type != xe::XContentType::kInstaller) {
    return;
  }
  const std::filesystem::path installed_path =
      xe_title_update_content_root(header->content_metadata.execution_info.title_id) /
      StoredPackageName(package_path);
  const std::filesystem::path metadata_path =
      TitleUpdateHeaderPath(installed_path, kTitleUpdateMetadataSuffix);
  std::error_code ec;
  std::filesystem::create_directories(metadata_path.parent_path(), ec);
  std::filesystem::path part_path = metadata_path;
  part_path += ".part";
  {
    std::ofstream file(part_path, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(header.get()), sizeof(*header));
    if (!file.good()) {
      file.close();
      std::filesystem::remove(part_path, ec);
      XELOGW("Could not keep the header of title update {}",
             xe::strip_pii(package_path.string()));
      return;
    }
  }
  std::filesystem::rename(part_path, metadata_path, ec);
  if (ec) {
    std::filesystem::remove(part_path, ec);
  }
}

bool xe_link_content_package_into_root(const IOSSelectedContentPackage& package_info,
                                       const std::filesystem::path& destination_root,
                                       const std::filesystem::path& source_relative_path,
                                       std::string* error_message_out) {
  if (error_message_out) {
    *error_message_out = "";
  }

  const std::filesystem::path package_path =
      destination_root / StoredPackageName(package_info.path);
  const std::filesystem::path marker_path = LinkedContentMarkerPathForPackage(package_path);
  std::error_code ec;
  std::filesystem::remove(marker_path, ec);

  if (!RebuildLinkedContentProjection(package_path, package_info.path, error_message_out)) {
    std::filesystem::remove_all(package_path, ec);
    std::filesystem::remove_all(ContentSidecarPath(package_path), ec);
    return false;
  }

  if (!WriteLinkedContentMarker(package_path, package_info.path, source_relative_path,
                                error_message_out)) {
    std::filesystem::remove_all(package_path, ec);
    std::filesystem::remove_all(ContentSidecarPath(package_path), ec);
    std::filesystem::remove(marker_path, ec);
    return false;
  }

  XeniaIOSExcludeFromBackup([NSString stringWithUTF8String:destination_root.c_str()]);
  return true;
}

bool xe_refresh_linked_content_entry(const IOSInstalledContentEntry& entry,
                                     const std::filesystem::path& current_source_path,
                                     std::string* error_message_out) {
  if (!entry.linked) {
    if (error_message_out) {
      *error_message_out = "Content entry is not linked.";
    }
    return false;
  }

  if (!RebuildLinkedContentProjection(entry.path, current_source_path, error_message_out)) {
    return false;
  }

  return WriteLinkedContentMarker(entry.path, current_source_path, entry.linked_relative_path,
                                  error_message_out);
}

void xe_remove_linked_content_marker(const IOSInstalledContentEntry& entry) {
  std::error_code ec;
  std::filesystem::remove(LinkedContentMarkerPathForPackage(entry.path), ec);
}

bool xe_remove_installed_content(const IOSInstalledContentEntry& entry,
                                 std::string* error_message_out) {
  std::error_code ec;
  std::filesystem::remove_all(entry.path, ec);
  // Only a DLC package file has a {name}.data folder of its own.
  if (!ec && entry.kind == IOSInstalledContentKind::kDlc) {
    std::filesystem::remove_all(ContentSidecarPath(entry.path), ec);
  }
  if (ec) {
    if (error_message_out) {
      *error_message_out = ec.message();
    }
    return false;
  }
  if (entry.kind == IOSInstalledContentKind::kTitleUpdate) {
    std::error_code metadata_ec;
    std::filesystem::remove(TitleUpdateHeaderPath(entry.path, kTitleUpdateMetadataSuffix),
                            metadata_ec);
  }
  xe_remove_linked_content_marker(entry);
  return true;
}

bool xe_remove_title_content(uint32_t title_id, std::string* error_message_out) {
  for (const IOSInstalledContentEntry& entry : xe_list_installed_content(title_id)) {
    if (!xe_remove_installed_content(entry, error_message_out)) {
      return false;
    }
  }
  return true;
}

// {content}/{xuid}/{title_id}/00000001: every profile, and the shared folder a title may use.
static std::vector<std::filesystem::path> TitleSaveRoots(uint32_t title_id) {
  std::vector<std::filesystem::path> roots;
  char title[9] = {};
  std::snprintf(title, sizeof(title), "%08X", title_id);
  char type[9] = {};
  std::snprintf(type, sizeof(type), "%08X", static_cast<uint32_t>(xe::XContentType::kSavedGame));
  std::error_code ec;
  for (const auto& owner :
       std::filesystem::directory_iterator(xe_get_ios_storage_root() / "content", ec)) {
    if (owner.path().filename().string().size() == 16) {
      const std::filesystem::path root = owner.path() / title / type;
      std::error_code exists_ec;
      if (std::filesystem::is_directory(root, exists_ec)) {
        roots.push_back(root);
      }
    }
  }
  return roots;
}

bool xe_title_has_saves(uint32_t title_id) { return !TitleSaveRoots(title_id).empty(); }

bool xe_remove_title_saves(uint32_t title_id, std::string* error_message_out) {
  for (const std::filesystem::path& root : TitleSaveRoots(title_id)) {
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    if (ec) {
      if (error_message_out) {
        *error_message_out = ec.message();
      }
      return false;
    }
  }
  return true;
}

void xe_collect_installed_content(const std::filesystem::path& root, IOSInstalledContentKind kind,
                                  std::vector<IOSInstalledContentEntry>* content_out) {
  if (!content_out) {
    return;
  }

  std::error_code ec;
  if (!std::filesystem::exists(root, ec)) {
    return;
  }

  std::filesystem::directory_iterator it(root, ec);
  std::filesystem::directory_iterator end;
  for (; !ec && it != end; it.increment(ec)) {
    const std::filesystem::path path = it->path();
    const std::string name = path.filename().string();
    if (EndsWith(name, kLinkedContentMarkerSuffix) || EndsWith(name, ".part")) {
      continue;
    }
    std::error_code type_ec;
    const auto link_status = it->symlink_status(type_ec);
    if (type_ec) {
      continue;
    }
    if (std::filesystem::is_directory(link_status)) {
      // A package file's ".data" sidecar is part of that package.
      if (EndsWith(name, ".data")) {
        std::filesystem::path package_path = path;
        package_path.replace_extension();
        std::error_code package_ec;
        if (std::filesystem::exists(std::filesystem::symlink_status(package_path, package_ec)) &&
            !std::filesystem::is_directory(package_path, package_ec)) {
          continue;
        }
      }
    } else if (kind != IOSInstalledContentKind::kDlc ||
               !(std::filesystem::is_regular_file(link_status) ||
                 std::filesystem::is_symlink(link_status))) {
      // DLC is a package file (or a link to one, which stays listed while its
      // external folder is away); title updates are installed extracted.
      continue;
    }

    IOSInstalledContentEntry entry;
    entry.kind = kind;
    entry.name = it->path().filename().string();
    entry.path = it->path();
    entry.linked =
        ReadLinkedContentMarker(entry.path, &entry.linked_source_path, &entry.linked_relative_path);
    ReadInstalledContentMetadata(&entry);
    content_out->push_back(std::move(entry));
  }
}

std::vector<IOSInstalledContentEntry> xe_list_installed_content(uint32_t title_id) {
  std::vector<IOSInstalledContentEntry> content;
  if (!title_id) {
    return content;
  }

  xe_collect_installed_content(xe_title_update_content_root(title_id),
                               IOSInstalledContentKind::kTitleUpdate, &content);
  xe_collect_installed_content(xe_dlc_content_root(title_id), IOSInstalledContentKind::kDlc,
                               &content);
  std::sort(content.begin(), content.end(),
            [](const IOSInstalledContentEntry& a, const IOSInstalledContentEntry& b) {
              if (a.kind != b.kind) {
                return a.kind < b.kind;
              }
              return a.name < b.name;
            });
  return content;
}

IOSGameContent xe_game_content(uint32_t title_id, uint32_t media_id) {
  IOSGameContent result;
  if (title_id == xe::kernel::kXN_2002) {
    // The launcher's DLC folder contains the games themselves.
    xe_collect_installed_content(xe_title_update_content_root(title_id),
                                 IOSInstalledContentKind::kTitleUpdate, &result.installed);
  } else {
    result.installed = xe_list_installed_content(title_id);
  }
  std::set<std::string> names;
  for (const auto& entry : result.installed) {
    if (entry.kind == IOSInstalledContentKind::kTitleUpdate) {
      names.insert(StoredPackageName(entry.name));
    }
  }
  for (const auto& path : xe::ui::IOSLibraryUpdatePaths(title_id)) {
    @autoreleasepool {
      const auto name = path.filename().string();
      const auto stored_name = StoredPackageName(path);
      if (names.contains(stored_name) ||
          !xe::ui::StartIOSExternalLibraryAccessForPath(path, nullptr, nullptr)) {
        continue;
      }
      IOSSelectedContentPackage package;
      if (!xe_read_selected_content_package(path, &package, nullptr) ||
          !package.MatchesUpdate(title_id, media_id)) {
        continue;
      }
      names.insert(stored_name);
      auto& entry = result.available.emplace_back();
      entry.path = path;
      entry.name = name;
      entry.display_name = std::move(package.display_name);
      entry.version = package.version;
    }
  }
  return result;
}

std::vector<IOSInstalledContentEntry> xe_list_linked_content(uint32_t title_id) {
  std::vector<IOSInstalledContentEntry> linked_content;
  for (IOSInstalledContentEntry& entry : xe_list_installed_content(title_id)) {
    if (entry.linked) {
      linked_content.push_back(std::move(entry));
    }
  }
  return linked_content;
}

// ---- Saves: {content}/{xuid}/{title}/00000001/{save}, headers in {title}/Headers/00000001 ----
namespace {
namespace fs = std::filesystem;

// Each save in |root| and its title: what a {title}/00000001 folder holds (as Xenia, a console's
// USB drive and an exported zip keep saves), or a console save package anywhere. Ends early once
// |stop| says so.
void ForEachSave(const fs::path& root, const std::function<void(const fs::path&, uint32_t)>& visit,
                 const std::function<bool(const fs::path& next)>& stop = {}) {
  const auto package_title = [](const fs::path& path) -> uint32_t {
    const auto header = xe::vfs::XContentContainerDevice::ReadContainerHeader(path);
    return header && header->content_header.is_magic_valid() &&
                   header->content_metadata.content_type == xe::XContentType::kSavedGame
               ? header->content_metadata.execution_info.title_id.get()
               : 0;
  };
  std::error_code ec, item_ec;
  uint32_t title = 0;
  if (!fs::is_directory(root, ec) && (title = package_title(root))) {
    visit(root, title);
  }
  for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec),
       end;
       !ec && it != end && !(stop && stop(it->path())); it.increment(ec)) {
    const fs::path& path = it->path();
    const std::string folder = path.parent_path().parent_path().filename().string();
    char* rest = nullptr;
    title = path.parent_path().filename() == "00000001" && folder.size() == 8
                ? std::strtoul(folder.c_str(), &rest, 16)
                : 0;
    if ((title && !*rest) || path.filename() == "Headers") {
      it.disable_recursion_pending();
      if (title && !*rest && path.extension() != ".part") {
        visit(path, title);
      }
    } else if (!it->is_directory(item_ec) && (title = package_title(path))) {
      visit(path, title);
    }
  }
}

// When a save was last written: its newest file.
fs::file_time_type Newest(const fs::path& path) {
  std::error_code ec;
  auto newest =
      fs::is_regular_file(path, ec) ? fs::last_write_time(path, ec) : fs::file_time_type::min();
  for (fs::recursive_directory_iterator it(path, ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code file_ec;
    if (it->is_regular_file(file_ec)) {
      newest = std::max(newest, it->last_write_time(file_ec));
    }
  }
  return newest;
}

fs::path Header(const fs::path& save) {
  return save.parent_path().parent_path() / "Headers/00000001" /
         (save.filename().string() + ".header");
}

// A file or folder with its times; a source that isn't there is no failure.
bool Copy(const fs::path& source, const fs::path& destination) {
  std::error_code ec;
  fs::create_directories(destination.parent_path(), ec);
  return !fs::exists(source, ec) || copyfile(source.c_str(), destination.c_str(), nullptr,
                                             COPYFILE_ALL | COPYFILE_RECURSIVE) == 0;
}

// Whether two folders hold the same files, byte for byte.
bool Same(const fs::path& a, const fs::path& b) {
  const auto files = [](const fs::path& root) {
    std::map<fs::path, std::vector<uint8_t>> all;
    std::error_code ec, file_ec;
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
      if (it->is_regular_file(file_ec)) {
        all[it->path().lexically_relative(root)] = xe::filesystem::ReadAllBytes(it->path());
      }
    }
    return all;
  };
  std::error_code ec;
  return fs::exists(b, ec) && files(a) == files(b);
}

bool IsZip(const fs::path& path) {
  return xe::utf8::lower_ascii(xe::path_to_utf8(path.extension())) == ".zip";
}
}  // namespace

bool xe_has_saves(const std::filesystem::path& path,
                  const std::function<bool(const std::filesystem::path& next, bool found)>& stop) {
  bool found = IsZip(path);
  if (!found) {
    ForEachSave(
        path, [&](const fs::path&, uint32_t) { found = true; },
        [&](const fs::path& next) { return stop(next, found); });
  }
  return found;
}

void xe_import_saves(const std::filesystem::path& path, uint64_t xuid, IOSSaveImport* result) {
  const size_t before = result->saves + result->same + result->kept + result->skipped.size();
  const std::string item = path.filename().string();
  fs::path root = path;
  std::error_code ec;
  if (IsZip(path)) {
    root = fs::temp_directory_path(ec) /
           ("saves-import-" + std::string(NSUUID.UUID.UUIDString.UTF8String));
    if (!xe::ui::UnzipFolder(path, root)) {
      result->skipped.push_back(item + ": the zip couldn’t be read");
    }
  }
  ForEachSave(root, [&](const fs::path& source, uint32_t title) {
    // Same-name saves: the newer one stays, as with Copy Game Saves To. A folder has the name
    // the game gave the save, a console package may have any.
    const fs::path save =
        xe_get_ios_storage_root() / "content" / fmt::format("{:016X}", xuid) /
        fmt::format("{:08X}", title) / "00000001" /
        (fs::is_directory(source, ec) ? source.filename().string() : StoredPackageName(source));
    const fs::path part = save.string() + ".part";
    result->titles.insert(title);
    if (fs::exists(save, ec) && Newest(save) > Newest(source)) {
      ++result->kept;
      return;
    }
    fs::remove_all(part, ec);
    bool copied;
    if (fs::is_directory(source, ec)) {
      copied = Copy(source, part) && Copy(Header(source), Header(save));
    } else {  // A console package: its files, and its header for the game's save list.
      const auto device = xe::vfs::XContentContainerDevice::CreateContentDevice("", source);
      std::atomic<uint64_t> progress = 0;
      copied =
          fs::create_directories(part, ec) && device && device->Initialize() &&
          XSUCCEEDED(xe::vfs::VirtualFileSystem::ExtractContentFiles(device.get(), part, progress));
      if (copied) {
        xe::vfs::VirtualFileSystem::ExtractContentHeader(device.get(),
                                                         Header(save).replace_extension());
      }
    }
    const bool same = copied && Same(part, save);
    fs::remove_all(copied && !same ? save : part, ec);
    fs::rename(part, save, ec);
    if (same) {
      ++result->same;
    } else if (copied) {
      ++result->saves;
    } else {
      result->skipped.push_back(source.filename().string() + ": couldn’t be copied");
    }
  });
  if (before == result->saves + result->same + result->kept + result->skipped.size()) {
    result->skipped.push_back(item + ": no saves in it");
  }
  if (root != path) {
    fs::remove_all(root, ec);
  }
}

// "<name>.zip" of every profile's saves of |title_id| (0: every game), or nil.
static NSURL* ZipSaves(uint32_t title_id, NSString* name) {
  std::error_code ec;
  const fs::path folder = fs::temp_directory_path(ec) / "saves-export";
  const fs::path stage =
      folder / [name stringByReplacingOccurrencesOfString:@"/" withString:@"-"].UTF8String;
  fs::remove_all(folder, ec);  // The last export's.
  bool any = false;
  // Every profile's, merged: of two with one name, the newer.
  ForEachSave(xe_get_ios_storage_root() / "content", [&](const fs::path& save, uint32_t title) {
    const fs::path copy = stage / fmt::format("{:08X}", title) / "00000001" / save.filename();
    if ((!title_id || title == title_id) &&
        (!fs::exists(copy, ec) || Newest(save) > Newest(copy))) {
      fs::remove_all(copy, ec);
      any |= Copy(save, copy) && Copy(Header(save), Header(copy));
    }
  });
  __block NSURL* zip = nil;
  NSURL* out = [NSURL fileURLWithPath:@((stage.string() + ".zip").c_str())];
  [[[[NSFileCoordinator alloc] initWithFilePresenter:nil] autorelease]
      coordinateReadingItemAtURL:[NSURL fileURLWithPath:@(stage.c_str())]
                         options:NSFileCoordinatorReadingForUploading
                           error:nil
                      byAccessor:^(NSURL* zipped) {
                        if (any && [NSFileManager.defaultManager copyItemAtURL:zipped
                                                                         toURL:out
                                                                         error:nil]) {
                          zip = out;
                        }
                      }];
  fs::remove_all(stage, ec);
  return zip;
}

void xe_present_saves_export(UIViewController* presenter, uint32_t title_id, NSString* name,
                             id<UIPopoverPresentationControllerSourceItem> source) {
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    NSURL* zip = [ZipSaves(title_id, [NSString stringWithFormat:@"%@ saves", name]) retain];
    dispatch_async(dispatch_get_main_queue(), ^{
      if (!zip) {
        XEPresentOKAlert(
            presenter, NSLocalizedString(@"No Saves", @"saves export: alert title"),
            NSLocalizedString(@"There are no saves to export.", @"saves export: alert message"));
        return;
      }
      // A Mac's save panel, or the share sheet.
      UIViewController* sheet =
          xe_host_is_mac()
              ? [[UIDocumentPickerViewController alloc] initForExportingURLs:@[ zip ] asCopy:YES]
              : [[UIActivityViewController alloc] initWithActivityItems:@[ zip ]
                                                  applicationActivities:nil];
      sheet.popoverPresentationController.sourceItem = source;
      [presenter presentViewController:sheet animated:YES completion:nil];
      [sheet release];
      [zip release];
    });
  });
}
