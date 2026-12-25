/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_KERNEL_XAM_USER_PROFILE_H_
#define XENIA_KERNEL_XAM_USER_PROFILE_H_

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "xenia/kernel/xam/user_property.h"
#include "xenia/kernel/xam/xam.h"
#include "xenia/kernel/xam/xdbf/gpd_info_profile.h"
#include "xenia/kernel/xam/xdbf/gpd_info_title.h"
#include "xenia/kernel/xam/xdbf/xdbf_io.h"

namespace xe {
namespace vfs {
class Entry;
}  // namespace vfs
}  // namespace xe

namespace xe {
namespace kernel {
namespace xam {

enum class X_USER_PROFILE_SETTING_SOURCE : uint32_t {
  NO_VALUE = 0,
  DEFAULT = 1,  // Default value taken from default OS values.
  TITLE = 2,    // Value written by title or OS.
  PERMISSION_DENIED = 3,
};

struct X_USER_PROFILE_SETTING {
  xe::be<X_USER_PROFILE_SETTING_SOURCE> source;
  union {
    xe::be<uint32_t> user_index;
    xe::be<uint64_t> xuid;
  };
  xe::be<uint32_t> setting_id;
  union {
    uint8_t data_bytes[sizeof(X_USER_DATA)];
    X_USER_DATA data;
  };
};
static_assert_size(X_USER_PROFILE_SETTING, 40);

enum class X_USER_PROFILE_GAMERCARD_ZONE_OPTIONS {
  GAMERCARD_ZONE_NONE,
  GAMERCARD_ZONE_RR,
  GAMERCARD_ZONE_PRO,
  GAMERCARD_ZONE_FAMILY,
  GAMERCARD_ZONE_UNDERGROUND
};

enum class XTileType {
  kAchievement,
  kGameIcon,
  kGamerTile,
  kGamerTileSmall,
  kLocalGamerTile,
  kLocalGamerTileSmall,
  kBkgnd,
  kAwardedGamerTile,
  kAwardedGamerTileSmall,
  kGamerTileByImageId,
  kPersonalGamerTile,
  kPersonalGamerTileSmall,
  kGamerTileByKey,
  kAvatarGamerTile,
  kAvatarGamerTileSmall,
  kAvatarFullBody
};

// TODO: find filenames of other tile types that are stored in profile
inline const std::map<XTileType, std::string> kTileFileNames = {
    {XTileType::kGamerTile, "tile_64.png"},
    {XTileType::kGamerTileSmall, "tile_32.png"},
    {XTileType::kLocalGamerTile, "tile_64.png"},
    {XTileType::kLocalGamerTileSmall, "tile_32.png"},
    {XTileType::kAwardedGamerTile, "64_{:08x}{:08x}{:08x}.png"},
    {XTileType::kAwardedGamerTileSmall, "32_{:08x}{:08x}{:08x}.png"},
    {XTileType::kGamerTileByImageId, "{:d}_{:08x}{:08x}{:08x}.png"},
    {XTileType::kPersonalGamerTile, "pp_64.png"},
    {XTileType::kPersonalGamerTileSmall, "pp_32.png"},
    {XTileType::kAvatarGamerTile, "avtr_64.png"},
    {XTileType::kAvatarGamerTileSmall, "avtr_32.png"},
};

static constexpr std::pair<uint16_t, uint16_t> kProfileIconSize = {64, 64};
static constexpr std::pair<uint16_t, uint16_t> kProfileIconSizeSmall = {32, 32};

enum class SignInState : uint32_t {
  NotSignedIn,
  SignedInLocally,  // Offline
  SignedInToLive,   // Online
};

class UserProfile {
 public:
  UserProfile(const uint64_t xuid, const X_XAMACCOUNTINFO* account_info);
  ~UserProfile();

  uint64_t xuid() const { return xuid_; }
  uint64_t GetOnlineXUID() const {
    return IsLiveEnabled() ? static_cast<uint64_t>(account_info_.xuid_online)
                           : 0;
  }
  // Titles know a user signed in to Live by the online XUID.
  uint64_t GetLogonXUID() const {
    return signin_state() == static_cast<uint32_t>(SignInState::SignedInToLive)
               ? GetOnlineXUID()
               : xuid_;
  }

  std::string name() const { return account_info_.GetGamertagString(); }
  // With no Live service to sign in to, a Live-enabled profile counts as
  // signed in to Live.
  uint32_t signin_state() const {
    return static_cast<uint32_t>(IsLiveEnabled()
                                     ? SignInState::SignedInToLive
                                     : SignInState::SignedInLocally);
  };

  uint32_t GetReservedFlags() const {
    return account_info_.GetReservedFlags();
  };
  uint32_t GetCachedFlags() const { return account_info_.GetCachedFlags(); };
  uint32_t GetCountry() const {
    return static_cast<uint32_t>(account_info_.GetCountry());
  };
  uint32_t GetSubscriptionTier() const {
    return account_info_.GetSubscriptionTier();
  }
  uint32_t GetLanguage() const {
    return static_cast<uint32_t>(account_info_.GetLanguage());
  };

  bool IsParentalControlled() const {
    return account_info_.IsParentalControlled();
  };
  bool IsLiveEnabled() const { return account_info_.IsLiveEnabled(); }

  // Removes the picture from the profile on disk and from memory.
  void ClearProfileIcon(XTileType icon_type);

  std::span<const uint8_t> GetProfileIcon(XTileType icon_type) {
    // First check if the requested type exists
    if (profile_images_.find(icon_type) != profile_images_.cend()) {
      return {profile_images_[icon_type].data(),
              profile_images_[icon_type].size()};
    }

    // If personal/local tile requested but not found, fall back to regular tile
    if (icon_type == XTileType::kPersonalGamerTile ||
        icon_type == XTileType::kLocalGamerTile) {
      icon_type = XTileType::kGamerTile;
    } else if (icon_type == XTileType::kPersonalGamerTileSmall ||
               icon_type == XTileType::kLocalGamerTileSmall) {
      icon_type = XTileType::kGamerTileSmall;
    }

    // Try again with the fallback type
    if (!profile_images_.contains(icon_type)) {
      return {};
    }

    return {profile_images_[icon_type].data(),
            profile_images_[icon_type].size()};
  }

  void GetPasscode(uint16_t* passcode) const {
    std::memcpy(passcode, account_info_.passcode,
                sizeof(account_info_.passcode));
  };

  // Returns once the files have what was saved so far, or after 20 seconds. For
  // when the title or the process ends.
  void WaitForSaves() const;
  // Writes what was saved so far. No file is written while the lock is held.
  [[nodiscard]] std::unique_lock<std::mutex> FinishSaves();

  // Public accessor for dashboard GPD (for getting title paths)
  const GpdInfoProfile& dashboard_gpd() const { return dashboard_gpd_; }

  // Public accessor for getting achievement stats from title GPD
  struct TitleAchievementStats {
    uint32_t achievements_total = 0;
    uint32_t achievements_unlocked = 0;
    uint32_t gamerscore_total = 0;
    uint32_t gamerscore_earned = 0;
  };

  TitleAchievementStats GetTitleAchievementStats(uint32_t title_id) const {
    TitleAchievementStats stats;
    std::lock_guard gpd_lock(gpd_mutex);

    // Get the GPD for this title
    auto it = games_gpd_.find(title_id);
    if (it == games_gpd_.end()) {
      return stats;
    }

    const GpdInfoTitle& title_gpd = it->second;
    if (!title_gpd.IsValid()) {
      return stats;
    }

    stats.achievements_total = title_gpd.GetAchievementCount();
    stats.achievements_unlocked = title_gpd.GetUnlockedAchievementCount();
    stats.gamerscore_total = title_gpd.GetTotalGamerscore();
    stats.gamerscore_earned = title_gpd.GetGamerscore();

    return stats;
  }

  friend class UserTracker;
  friend class GpdAchievementBackend;
  friend class ProfileManager;
  friend class XamState;

 private:
  uint64_t xuid_;
  X_XAMACCOUNTINFO account_info_;

  GpdInfoProfile dashboard_gpd_;
  std::map<uint32_t, GpdInfoTitle> games_gpd_;
  // Files that are there but couldn't be read, which no save may replace.
  std::set<uint32_t> read_only_gpds_;
  std::set<uint32_t> unsaved_gpds_;
  // Tried again with the next save.
  std::set<uint32_t> failed_gpds_;
  // Runs while there is something to write.
  std::thread save_thread_;
  std::atomic<bool> saving_ = false;
  // Held while files are written. Don't wait for it with gpd_mutex or the
  // global critical region held, as both are taken under it.
  std::mutex write_mutex_;
  // Held while the above are used, one for all profiles, as a title is added to
  // every signed-in one. Files take the global critical region, so don't wait
  // for this with that held.
  static inline std::recursive_mutex gpd_mutex;
  std::vector<Property> properties_;  // Includes contexts!
  std::mutex prop_mutex;              // 5841089C

  std::map<XTileType, std::vector<uint8_t>> profile_images_;

  GpdInfo* GetGpd(const uint32_t title_id);
  const GpdInfo* GetGpd(const uint32_t title_id) const;

  void LoadProfileGpds();
  void LoadProfileIcon(XTileType tile_type);
  void AddMissingIconSize(XTileType large_type, XTileType small_type);
  void WriteProfileIcon(XTileType tile_type,
                        std::span<const uint8_t> icon_data);
  std::vector<uint8_t> LoadGpd(const uint32_t title_id);
  // Whether there is a file for the title that can be used.
  bool LoadTitleGpd(const uint32_t title_id);
  // Whether what was loaded from the file can be used. The original of a
  // damaged one is kept, so that no save replaces it.
  bool CheckGpd(const uint32_t title_id, const GpdInfo& gpd,
                std::span<const uint8_t> file);
  // Has the file written by save_thread_, once for all the saves until then.
  void SaveGpd(const uint32_t title_id);
  void RunSaveThread();
  void WriteGpds();
  // Writes name.tmp, which can then replace the file whole.
  X_STATUS WriteTemporary(const std::string& name,
                          std::span<const uint8_t> data, vfs::Entry** entry);
  bool RemoveGpd(const uint32_t title_id);
};

}  // namespace xam
}  // namespace kernel
}  // namespace xe

#endif  // XENIA_KERNEL_XAM_USER_PROFILE_H_
