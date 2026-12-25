/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/kernel/xam/user_profile.h"

#include <utility>

#include "third_party/fmt/include/fmt/format.h"
#include "xenia/base/png_utils.h"
#include "xenia/base/threading.h"
#include "xenia/kernel/kernel_state.h"
#include "xenia/kernel/util/shim_utils.h"
#include "xenia/kernel/xam/xdbf/gpd_info.h"

namespace xe {
namespace kernel {
namespace xam {

UserProfile::UserProfile(const uint64_t xuid,
                         const X_XAMACCOUNTINFO* account_info)
    : xuid_(xuid), account_info_(*account_info), profile_images_() {
  // 58410A1F checks the user XUID against a mask of 0x00C0000000000000 (3<<54),
  // if non-zero, it prevents the user from playing the game.
  // "You do not have permissions to perform this operation."
  LoadProfileGpds();

  // Load default gamer tiles
  LoadProfileIcon(XTileType::kGamerTile);
  LoadProfileIcon(XTileType::kGamerTileSmall);

  // Also load personal gamer tiles (custom profile pictures)
  // Note: These use the same filenames as regular tiles, so if a personal
  // tile exists, it will overwrite the default tile file. We load both types
  // to maintain compatibility - the personal tile will be preferred when
  // present.
  LoadProfileIcon(XTileType::kPersonalGamerTile);
  LoadProfileIcon(XTileType::kPersonalGamerTileSmall);

  // A picture on disk in one size gets the other here, since titles can ask
  // for either.
  AddMissingIconSize(XTileType::kGamerTile, XTileType::kGamerTileSmall);
  AddMissingIconSize(XTileType::kPersonalGamerTile,
                     XTileType::kPersonalGamerTileSmall);
}

UserProfile::~UserProfile() {
  if (save_thread_.joinable()) {
    save_thread_.join();
  }
}

GpdInfo* UserProfile::GetGpd(const uint32_t title_id) {
  return const_cast<GpdInfo*>(
      const_cast<const UserProfile*>(this)->GetGpd(title_id));
}

const GpdInfo* UserProfile::GetGpd(const uint32_t title_id) const {
  if (title_id == kDashboardID) {
    return &dashboard_gpd_;
  }

  if (!games_gpd_.count(title_id)) {
    return nullptr;
  }

  return &games_gpd_.at(title_id);
}

void UserProfile::LoadProfileGpds() {
  std::lock_guard gpd_lock(gpd_mutex);
  read_only_gpds_.clear();
  // First load dashboard GPD because it stores all opened games
  const std::vector<uint8_t> file = LoadGpd(kDashboardID);
  dashboard_gpd_ = file;
  if (!CheckGpd(kDashboardID, dashboard_gpd_, file)) {
    dashboard_gpd_ = GpdInfoProfile();
  } else if (dashboard_gpd_.is_damaged()) {
    SaveGpd(kDashboardID);
  }

  const auto gpds_to_load = dashboard_gpd_.GetTitlesInfo();

  for (const auto& gpd : gpds_to_load) {
    LoadTitleGpd(gpd->title_id);
  }
}

bool UserProfile::LoadTitleGpd(const uint32_t title_id) {
  const std::vector<uint8_t> file = LoadGpd(title_id);
  GpdInfoTitle gpd(title_id, file);
  if (!CheckGpd(title_id, gpd, file)) {
    return false;
  }
  const bool damaged = gpd.is_damaged();
  // Use insert_or_assign to replace existing GPDs when reloading
  games_gpd_.insert_or_assign(title_id, std::move(gpd));
  if (damaged) {
    SaveGpd(title_id);
  }
  return true;
}

bool UserProfile::CheckGpd(const uint32_t title_id, const GpdInfo& gpd,
                           std::span<const uint8_t> file) {
  if (gpd.IsValid() && !gpd.is_damaged()) {
    return true;
  }
  vfs::Entry* entry = kernel_state()->file_system()->ResolvePath(
      fmt::format("User_{:016X}:\\{:08X}.gpd", xuid_, title_id));
  if (!entry || read_only_gpds_.contains(title_id)) {
    return false;
  }
  const std::string name = fmt::format("{:08X}.{:X}.damaged", title_id,
                                       Clock::QueryHostSystemTime());
  X_STATUS result = X_STATUS_SUCCESS;
  if (gpd.IsValid()) {
    result = WriteTemporary(name, file, &entry);
  }
  if (result == X_STATUS_SUCCESS) {
    result = entry->Rename(entry->parent(), name, false);
  }
  XELOGE(
      "{:08X}.gpd of profile {:016X} is damaged, {} of it can be used, kept "
      "as {}: {:08X}",
      title_id, xuid_, gpd.IsValid() ? "a part" : "nothing", name, result);
  if (result != X_STATUS_SUCCESS) {
    read_only_gpds_.insert(title_id);
  }
  return gpd.IsValid();
}

void UserProfile::LoadProfileIcon(XTileType tile_type) {
  if (!kTileFileNames.count(tile_type)) {
    return;
  }

  const std::string path =
      fmt::format("User_{:016X}:\\{}", xuid_, kTileFileNames.at(tile_type));

  vfs::File* file = nullptr;
  vfs::FileAction action;

  const X_STATUS result = kernel_state()->file_system()->OpenFile(
      nullptr, path, vfs::FileDisposition::kOpen, vfs::FileAccess::kGenericRead,
      false, true, &file, &action);

  if (result != X_STATUS_SUCCESS) {
    return;
  }

  std::vector<uint8_t> data(file->entry()->size());
  size_t written_bytes = 0;
  file->ReadSync(std::span<uint8_t>(data.data(), file->entry()->size()), 0,
                 &written_bytes);
  file->Destroy();

  profile_images_.insert_or_assign(tile_type, data);
}

void UserProfile::AddMissingIconSize(XTileType large_type,
                                     XTileType small_type) {
  const bool has_large = profile_images_.contains(large_type);
  if (has_large == profile_images_.contains(small_type)) {
    return;
  }
  const auto [width, height] =
      has_large ? kProfileIconSizeSmall : kProfileIconSize;
  auto resized = ResizePng(
      profile_images_.at(has_large ? large_type : small_type), width, height);
  if (!resized.empty()) {
    profile_images_.insert_or_assign(has_large ? small_type : large_type,
                                     std::move(resized));
  }
}

void UserProfile::ClearProfileIcon(XTileType icon_type) {
  profile_images_.erase(icon_type);
  if (kTileFileNames.contains(icon_type)) {
    kernel_state()->file_system()->DeletePath(
        fmt::format("User_{:016X}:\\{}", xuid_, kTileFileNames.at(icon_type)));
  }
}

void UserProfile::WriteProfileIcon(XTileType tile_type,
                                   std::span<const uint8_t> icon_data) {
  const std::string path =
      fmt::format("User_{:016X}:\\{}", xuid_, kTileFileNames.at(tile_type));

  vfs::File* file = nullptr;
  vfs::FileAction action;

  const X_STATUS result = kernel_state()->file_system()->OpenFile(
      nullptr, path, vfs::FileDisposition::kOverwriteIf,
      vfs::FileAccess::kGenericWrite | vfs::FileAccess::kFileWriteData, false,
      true, &file, &action);

  if (result != X_STATUS_SUCCESS) {
    return;
  }

  // Set the file length first to ensure we can write
  X_STATUS set_length_result = file->SetLength(icon_data.size());
  if (set_length_result != X_STATUS_SUCCESS &&
      set_length_result != X_STATUS_NOT_IMPLEMENTED) {
    XELOGW("WriteProfileIcon: SetLength failed with status {:08X}",
           set_length_result);
  }

  size_t written_bytes = 0;

  X_STATUS write_result =
      file->WriteSync({icon_data.data(), icon_data.size()}, 0, &written_bytes);
  if (write_result != X_STATUS_SUCCESS) {
    XELOGW("WriteProfileIcon: WriteSync failed with status {:08X}",
           write_result);
  } else {
    XELOGI("WriteProfileIcon: Successfully wrote {} bytes to {}", written_bytes,
           path);
  }

  file->Destroy();

  profile_images_.insert_or_assign(
      tile_type, std::vector<uint8_t>(icon_data.begin(), icon_data.end()));
}

std::vector<uint8_t> UserProfile::LoadGpd(const uint32_t title_id) {
  auto entry = kernel_state()->file_system()->ResolvePath(
      fmt::format("User_{:016X}:\\{:08X}.gpd", xuid_, title_id));

  if (!entry) {
    XELOGW("User {} (XUID: {:016X}) doesn't have profile GPD!", name(), xuid());
    return {};
  }

  X_STATUS result = X_STATUS_SUCCESS;
  // What keeps it from being read may only last a moment.
  for (int tries = 0; tries < 3; ++tries) {
    if (tries) {
      xe::threading::Sleep(std::chrono::milliseconds(100));
    }
    vfs::File* file;
    result = entry->Open(vfs::FileAccess::kFileReadData, &file);
    if (result != X_STATUS_SUCCESS) {
      continue;
    }
    entry->update();  // Its size may be from sign-in.
    std::vector<uint8_t> data(entry->size());
    size_t read_size = 0;
    result = file->ReadSync(data, 0, &read_size);
    file->Destroy();
    entry->update();  // Another program may be writing it.
    if (result == X_STATUS_SUCCESS &&
        (read_size != data.size() || entry->size() != data.size())) {
      result = X_STATUS_END_OF_FILE;
    }
    if (result == X_STATUS_SUCCESS) {
      return data;
    }
  }

  XELOGE(
      "User {} (XUID: {:016X}) cannot read {:08X}.gpd: {:08X}. It's left as it "
      "is, nothing is saved to it!",
      name(), xuid(), title_id, result);
  read_only_gpds_.insert(title_id);
  return {};
}

void UserProfile::SaveGpd(const uint32_t title_id) {
  std::lock_guard gpd_lock(gpd_mutex);
  unsaved_gpds_.insert(title_id);
  if (saving_) {
    return;
  }
  saving_ = true;
  if (save_thread_.joinable()) {
    save_thread_.join();  // It's done with its last file.
  }
  save_thread_ = std::thread(&UserProfile::RunSaveThread, this);
}

void UserProfile::WaitForSaves() const {
  // A drive may have to spin up first. A title that is stuck may never let the
  // files be written, though.
  for (int ms = 0; saving_ && ms < 20000; ++ms) {
    xe::threading::Sleep(std::chrono::milliseconds(1));
  }
}

std::unique_lock<std::mutex> UserProfile::FinishSaves() {
  std::unique_lock write_lock(write_mutex_);
  WriteGpds();
  return write_lock;
}

void UserProfile::RunSaveThread() {
  xe::threading::set_name("Profile Files");
  while (true) {
    {
      std::lock_guard write_lock(write_mutex_);
      WriteGpds();
    }
    {
      std::lock_guard gpd_lock(gpd_mutex);
      if (unsaved_gpds_.empty()) {
        saving_ = false;
        return;
      }
    }
    // FinishSaves gets its turn, however often the title saves.
    xe::threading::Sleep(std::chrono::milliseconds(1));
  }
}

void UserProfile::WriteGpds() {
  std::unique_lock gpd_lock(gpd_mutex);
  std::set<uint32_t> title_ids = std::exchange(unsaved_gpds_, {});
  title_ids.merge(failed_gpds_);
  failed_gpds_.clear();
  for (const uint32_t title_id : title_ids) {
    const GpdInfo* gpd = GetGpd(title_id);
    if (!gpd || read_only_gpds_.contains(title_id)) {
      continue;
    }
    const std::string name = fmt::format("{:08X}.gpd", title_id);
    const std::vector<uint8_t> data = gpd->Serialize();
    vfs::Entry* entry = nullptr;

    // Nobody waits for the drive, nor for the global critical region, which a
    // thread in a DLL's entry point has when it comes for gpd_mutex.
    gpd_lock.unlock();
    X_STATUS result = WriteTemporary(name, data, &entry);
    if (result == X_STATUS_SUCCESS) {
      result = entry->Rename(entry->parent(), name, true);
      if (result != X_STATUS_SUCCESS) {
        entry->Delete();
      }
    }
    gpd_lock.lock();

    if (result != X_STATUS_SUCCESS) {
      XELOGE("Cannot save {} of profile {:016X}: {:08X}", name, xuid_, result);
      failed_gpds_.insert(title_id);
    }
  }
}

X_STATUS UserProfile::WriteTemporary(const std::string& name,
                                     std::span<const uint8_t> data,
                                     vfs::Entry** entry) {
  vfs::File* file = nullptr;
  vfs::FileAction action;
  X_STATUS result = kernel_state()->file_system()->OpenFile(
      nullptr, fmt::format("User_{:016X}:\\{}.tmp", xuid_, name),
      vfs::FileDisposition::kOverwriteIf, vfs::FileAccess::kGenericWrite, false,
      true, &file, &action);
  if (result != X_STATUS_SUCCESS) {
    return result;
  }

  size_t written_bytes = 0;
  result = file->WriteSync(data, 0, &written_bytes);
  if (result == X_STATUS_SUCCESS) {
    // The drive can refuse what it seemed to take.
    result = file->Flush();
  }
  if (result == X_STATUS_SUCCESS && written_bytes != data.size()) {
    result = X_STATUS_DISK_FULL;
  }
  *entry = file->entry();
  file->Destroy();
  if (result != X_STATUS_SUCCESS) {
    (*entry)->Delete();
  }
  return result;
}

bool UserProfile::RemoveGpd(const uint32_t title_id) {
  auto it = games_gpd_.find(title_id);
  if (it == games_gpd_.end()) {
    return false;
  }

  const std::string mounted_path =
      fmt::format("User_{:016X}:\\{:08X}.gpd", xuid_, title_id);

  if (!kernel_state()->file_system()->DeletePath(mounted_path)) {
    return false;
  }

  games_gpd_.erase(it);
  return true;
}

}  // namespace xam
}  // namespace kernel
}  // namespace xe
