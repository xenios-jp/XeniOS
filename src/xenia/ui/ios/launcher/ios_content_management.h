/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_CONTENT_MANAGEMENT_H_
#define XENIA_UI_IOS_CONTENT_MANAGEMENT_H_

#import <UIKit/UIKit.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <set>
#include <string>
#include <vector>

#include "xenia/ui/ios/launcher/ios_file_transfer.h"
#include "xenia/xbox.h"

// Title-update / DLC discovery and installation utilities.
//
// On disk content lives under
//   {documents}/content/0000000000000000/{title_id_hex_upper}/{type_id}/{pkg}
// where type_id is "000B0000" for title updates and "00000002" for DLC. A title
// update {pkg} is an extracted folder; a DLC {pkg} is the package file itself
// (with its {pkg}.data sidecar folder, if any), or a link to it. This module
// enumerates installed content packages, copies new ones into place and reads
// top-level metadata.

enum class IOSInstalledContentKind {
  kTitleUpdate,
  kDlc,
};

struct IOSInstalledContentEntry {
  IOSInstalledContentKind kind = IOSInstalledContentKind::kTitleUpdate;
  std::string name;
  std::filesystem::path path;
  bool linked = false;
  std::filesystem::path linked_source_path;
  std::filesystem::path linked_relative_path;

  // From the package header, when it could be read: a DLC's own file, or the
  // header kept for a title update when it was installed. Empty otherwise.
  std::string display_name;
  std::string description;
  std::string publisher;
  // Packed XEX version, the form XexVersion::FromValue() takes; 0 if unknown.
  uint32_t version = 0;
  // PNG bytes: the package's own thumbnail, else its title's.
  std::vector<uint8_t> thumbnail_data;
};

// Available updates are read-only source files, never uninstall targets.
struct IOSGameContent {
  std::vector<IOSInstalledContentEntry> installed;
  std::vector<IOSInstalledContentEntry> available;
};

// Reads linked package headers. Call off the main thread.
IOSGameContent xe_game_content(uint32_t title_id, uint32_t media_id);

struct IOSSelectedContentPackage {
  uint32_t title_id = 0;
  xe::XContentType content_type = xe::XContentType::kSavedGame;
  std::filesystem::path path;
  uint32_t media_id = 0;
  std::string display_name;
  uint32_t version = 0;

  bool MatchesUpdate(uint32_t title, uint32_t media) const {
    return title && title_id == title && content_type == xe::XContentType::kInstaller &&
           (!media_id || media_id == media);
  }
};

// True when {path}.data exists and is a directory. Many .gpd / xex container
// packages keep their data in a sibling directory; this helper centralises
// the check used by both the content installer and the importer.
bool HasContentSidecarDataDirectory(const std::filesystem::path& path);

// Disk locations.
std::filesystem::path xe_title_content_root(uint32_t title_id);
std::filesystem::path xe_title_update_content_root(uint32_t title_id);
std::filesystem::path xe_dlc_content_root(uint32_t title_id);

// User-visible labels.
NSString* xe_installed_content_kind_label(IOSInstalledContentKind kind);
// The package's display name, else its file name.
NSString* xe_installed_content_display_name(const IOSInstalledContentEntry& entry);
// "Title Update · v1.0.2.0 · Linked": the kind, then what is known of it.
NSString* xe_installed_content_detail(const IOSInstalledContentEntry& entry);
// The thumbnail as an image; nil when there is none or it does not decode.
UIImage* xe_installed_content_thumbnail(const IOSInstalledContentEntry& entry);

// Package metadata + I/O.
std::string xe_content_package_directory_name(const std::filesystem::path& package_path);
bool xe_read_selected_content_package(const std::filesystem::path& path,
                                      IOSSelectedContentPackage* package_out,
                                      NSString** error_message_out);
bool xe_copy_directory_recursive(const std::filesystem::path& source,
                                 const std::filesystem::path& destination,
                                 std::string* error_message_out);
// Blocking: call from a background queue with the source's security scope
// open. Copies through ".part" files (see ios_file_transfer.h) so a failed or
// cancelled copy leaves nothing behind, and keeps the package folder out of
// iCloud backup. Failure text goes to error_message_out; a cancel is reported
// as "Cancelled.". On success error_message_out is normally empty;
// non-empty means a warning (items skipped) to show with the result.
bool xe_copy_content_package_into_root(const IOSSelectedContentPackage& package_info,
                                       const std::filesystem::path& destination_root,
                                       XeniaIOSFileTransfer* transfer,
                                       XeniaIOSFileTransferProgress progress,
                                       std::string* error_message_out);
// Excludes the title-update ("000B0000") and DLC ("00000002") package folders
// of every title from iCloud backup; saves and profiles stay in backup.
// Idempotent and thread-safe.
void xe_exclude_installed_content_from_backup();
// Moves DLC that XeniOS 2.3.1 and older installed in a folder of its own
// ({pkg}/{pkg}) up into the DLC folder, where titles find it. Blocking and
// idempotent; call before titles run.
void xe_migrate_nested_dlc_packages();
// A title update is installed extracted, and the emulator keeps only its name
// and file name, so this keeps a copy of the package header of
// |package_path| to show its description and thumbnail later. Call after it
// was installed. Best effort.
void xe_save_title_update_metadata(const std::filesystem::path& package_path);
bool xe_link_content_package_into_root(const IOSSelectedContentPackage& package_info,
                                       const std::filesystem::path& destination_root,
                                       const std::filesystem::path& source_relative_path,
                                       std::string* error_message_out);
bool xe_refresh_linked_content_entry(const IOSInstalledContentEntry& entry,
                                     const std::filesystem::path& current_source_path,
                                     std::string* error_message_out);
void xe_remove_linked_content_marker(const IOSInstalledContentEntry& entry);
// Deletes an installed entry: a title update folder, a DLC package file with its
// ".data" sidecar, or a linked DLC's links and marker (its source stays).
bool xe_remove_installed_content(const IOSInstalledContentEntry& entry,
                                 std::string* error_message_out);

// Deletes a title's installed updates and add-ons. Linked ones keep their source.
bool xe_remove_title_content(uint32_t title_id, std::string* error_message_out);
// A title's saves on every profile on this device. Achievements stay with the profile.
bool xe_title_has_saves(uint32_t title_id);
bool xe_remove_title_saves(uint32_t title_id, std::string* error_message_out);

// Saves, moved between devices and emulators. An item is a console save package, a zip, or a
// folder holding saves as Xenia keeps them ({title}/00000001/{save}, as in a content folder).
struct IOSSaveImport {
  size_t saves = 0;
  size_t same = 0;  // Already there, byte for byte.
  size_t kept = 0;  // Newer saves of the same name, left as they were.
  std::set<uint32_t> titles;
  std::vector<std::string> skipped;  // "item: reason"
};
// Asks |stop| before each file and folder in |path|, with whether a save was found so far, and ends
// once it says so.
bool xe_has_saves(const std::filesystem::path& path,
                  const std::function<bool(const std::filesystem::path& next, bool found)>& stop);
// Blocking. Installs every save in |path| for profile |xuid|, each for the game it names.
void xe_import_saves(const std::filesystem::path& path, uint64_t xuid, IOSSaveImport* result);
// "<name> saves.zip" of every profile's saves of |title_id| (0: every game), made off the main
// thread and offered in a Mac's save panel or the share sheet. It imports back as it is.
void xe_present_saves_export(UIViewController* presenter, uint32_t title_id, NSString* name,
                             id<UIPopoverPresentationControllerSourceItem> source);

// Enumerators.
void xe_collect_installed_content(const std::filesystem::path& root, IOSInstalledContentKind kind,
                                  std::vector<IOSInstalledContentEntry>* content_out);
std::vector<IOSInstalledContentEntry> xe_list_installed_content(uint32_t title_id);
std::vector<IOSInstalledContentEntry> xe_list_linked_content(uint32_t title_id);

#endif  // XENIA_UI_IOS_CONTENT_MANAGEMENT_H_
