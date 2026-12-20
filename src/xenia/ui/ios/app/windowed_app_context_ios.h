/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2025 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_WINDOWED_APP_CONTEXT_IOS_H_
#define XENIA_UI_WINDOWED_APP_CONTEXT_IOS_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "xenia/ui/ios/game/achievement_notification_payload.h"
#include "xenia/ui/windowed_app_context.h"

#ifdef __OBJC__
@class UIView;
@class UIViewController;
#else
typedef struct objc_object UIView;
typedef struct objc_object UIViewController;
#endif

namespace xe {
namespace hid {
class InputDriver;
struct X_INPUT_STATE;
namespace touch {
class IOSTouchRuntimeModel;
}  // namespace touch
}  // namespace hid
namespace ui {

enum class IOSGameSystem : uint8_t {
  kXbox360 = 0,
};

struct IOSProfileSummary {
  uint64_t xuid = 0;
  std::string gamertag;
  bool signed_in = false;
  uint8_t signed_in_slot = 0xFF;
  std::vector<uint8_t> picture;  // PNG, empty for none
};

// A gamer picture the system software comes with.
struct IOSGamerPicture {
  std::string key;
  std::vector<uint8_t> png;  // 64x64
};

struct IOSAchievementEntry {
  uint32_t achievement_id = 0;
  uint32_t gamerscore = 0;
  uint32_t flags = 0;
  bool unlocked = false;
  bool unlocked_online = false;
  bool show_unachieved = false;
  std::string title;
  std::string unlocked_description;
  std::string locked_description;
  std::vector<uint8_t> icon_data;
};

struct IOSAchievementsSnapshot {
  uint32_t title_id = 0;
  std::string title_name;
  uint32_t achievements_total = 0;
  uint32_t achievements_unlocked = 0;
  uint32_t gamerscore_total = 0;
  uint32_t gamerscore_earned = 0;
  std::vector<IOSAchievementEntry> achievements;
};

struct IOSPatchEntrySummary {
  size_t patch_index = 0;
  std::string name;
  std::string description;
  std::string author;
  bool is_enabled = false;
  // Last known outcome for the running build, when available.
  std::string apply_status;
  std::string apply_reason;
  // The same patch for the title's other modules or versions (file name and
  // index), which is switched along with it.
  std::vector<std::pair<std::string, size_t>> others;
  // What the patch is, from its file, whatever its switch says: it fits the picture to the screen
  // (it has aspect_auto), it lets the game run past the console's rate (refresh_cap = false), it
  // draws frames larger than the console's EDRAM holds (edram = "extended").
  bool fills_screen = false;
  bool lifts_refresh_cap = false;
  bool extended_edram = false;
  // Part of the game's Picture setting ([picture_setting]): its Screen (no switch of its own), or
  // an alternative that sets the size itself, never on with it.
  bool picture_screen = false;
  bool picture_alternative = false;
  // The file's builds ([builds]) the patch is for; empty: every build.
  std::vector<std::string> builds;
};

struct IOSPatchFileSummary {
  uint32_t title_id = 0;
  std::string filename;
  std::string display_name;
  std::string title_name;
  std::vector<IOSPatchEntrySummary> patches;
  bool from_patches_folder = false;  // Used in place of the built-in file.
  // The version the patches were last applied to: its module hash, and its
  // name in the file's [builds] if the file knows it. 0 before a run.
  uint64_t module_hash = 0;
  std::string build;
  // The names of the file's [builds] that are the game's executable, not a DLL it loads.
  std::vector<std::string> executable_builds;
};

struct IOSPatchDiscoverySummary {
  std::string directory_path;
  bool directory_exists = false;
  size_t bundled_files = 0;
  // The title's files: the bundled ones and the user's.
  size_t files = 0;
};

// A device a player can play with: a controller or the keyboard.
struct IOSInputDevice {
  hid::InputDriver* driver = nullptr;
  uint8_t driver_slot = 0;
  std::string stable_id;
  std::string name;
  // The player it plays as, 0 to 3, or -1 for none.
  int player = -1;
};

class IOSWindowedAppContext final : public WindowedAppContext {
 public:
  IOSWindowedAppContext();
  ~IOSWindowedAppContext();

  void NotifyUILoopOfPendingFunctions() override;
  void PlatformQuitFromUIThread() override;

  // The Metal-backed rendering view, set by the app delegate after UIKit
  // hierarchy creation.
  UIView* metal_view() const { return metal_view_; }
  void set_metal_view(UIView* view) { metal_view_ = view; }

  UIViewController* view_controller() const { return view_controller_; }
  void set_view_controller(UIViewController* vc) { view_controller_ = vc; }

  // Callback invoked when the user selects a game file to launch.
  using GameLaunchCallback = std::function<void(const std::string&, bool)>;
  void set_game_launch_callback(GameLaunchCallback callback) {
    game_launch_callback_ = std::move(callback);
  }
  void LaunchGame(const std::string& path, bool use_interpreter = false) {
    if (game_launch_callback_) {
      game_launch_callback_(path, use_interpreter);
    }
  }

  void set_interpreter_requested(bool value) { interpreter_requested_ = value; }
  bool interpreter_requested() const { return interpreter_requested_; }

  using ProfilesListCallback = std::function<std::vector<IOSProfileSummary>()>;
  using ProfileCreateCallback = std::function<uint64_t(const std::string&)>;
  // |user_index| is the player a game's sign-in prompt asked for, or kSignInFromMenu.
  using ProfileSignInCallback = std::function<bool(uint64_t xuid, uint32_t user_index)>;
  using ProfileDeleteCallback = std::function<bool(uint64_t xuid)>;
  using TitleOpenCallback = std::function<bool()>;
  using GamerPicturesListCallback = std::function<std::vector<IOSGamerPicture>()>;
  using GamerPictureSetCallback = std::function<bool(uint64_t xuid, const std::string& key)>;
  static constexpr uint32_t kSignInFromMenu = UINT32_MAX;
  using GameTerminateCallback = std::function<bool()>;
  using TitleUpdateInstallCallback = std::function<bool(const std::string&, std::string*, bool*)>;
  using GameExitedCallback = std::function<void()>;
  using ProfileServicesReadyCallback = std::function<void()>;
  using ProfileServicesPrepareCallback = std::function<void()>;
  using SignInUIPromptCallback = std::function<bool(uint32_t, uint32_t)>;
  using AchievementsSnapshotCallback = std::function<IOSAchievementsSnapshot(uint32_t, uint32_t)>;
  using AchievementsUIPromptCallback = std::function<bool(uint32_t, uint32_t)>;
  // A player's gamer card (user index, the player's online XUID, 0 for the user's own); returns
  // once it's closed.
  using GamerCardUIPromptCallback = std::function<bool(uint32_t, uint64_t)>;
  // The Online panel (friends, invites, the party) for a user; returns once it's closed.
  using OnlinePanelPromptCallback = std::function<bool(uint32_t)>;
  using AchievementNotificationCallback =
      std::function<bool(const AchievementNotificationPayload&)>;
  // The title's patch files; with a copy's path, its version and patch states are that copy's
  // patch check (CheckCopyPatches), when it has one.
  using PatchFilesListCallback =
      std::function<std::vector<IOSPatchFileSummary>(uint32_t, const std::string&)>;
  // Checks a copy's patches off the calling thread; |done| runs on the main queue with whether
  // what ListPatchFiles gives for it changed. Never blocks.
  using CopyPatchCheckCallback =
      std::function<void(const std::string& copy, std::function<void(bool changed)> done)>;
  // Why a copy's last check couldn't check it (a CopyCheckFailure name), or empty.
  using CopyPatchFailureCallback = std::function<std::string(const std::string& copy)>;
  // After a library scan: checks every copy in the background, one at a time; |changed| runs on
  // the main queue for each title whose result changed.
  using LibraryPatchCheckCallback =
      std::function<void(std::vector<std::string> copies, std::function<void(uint32_t)> changed)>;
  using LibraryScanRunningCallback = std::function<void(bool)>;
  using PatchDiscoverySummaryCallback = std::function<IOSPatchDiscoverySummary(uint32_t)>;
  using PatchSetEnabledCallback =
      std::function<bool(uint32_t, const std::string&, size_t, bool, std::string*)>;
  using ControllerStateCallback = std::function<bool(uint32_t, hid::X_INPUT_STATE*)>;
  using InputDevicesCallback = std::function<std::vector<IOSInputDevice>()>;
  using SetInputDevicePlayerCallback = std::function<void(const IOSInputDevice&, int)>;
  using MessageBoxPromptCallback =
      std::function<bool(const std::string&, const std::string&, const std::vector<std::string>&,
                         uint32_t, uint32_t*)>;
  // The text is at most max_length UTF-16 units, 0 for no limit.
  using KeyboardPromptCallback = std::function<bool(
      const std::string&, const std::string&, const std::string&, size_t, std::string*, bool*)>;
  using GameplayInputBlockedCallback = std::function<void(bool)>;
  using GuestDisplayAspectRatioCallback = std::function<std::pair<uint32_t, uint32_t>()>;
  using DisplayAspectCallback = std::function<void(double aspect)>;
  using GuestDisplayRefreshCapGetter = std::function<bool()>;
  using GuestDisplayRefreshCapSetter = std::function<void(bool)>;
  using PresentLetterboxGetter = std::function<bool()>;
  using PresentLetterboxSetter = std::function<void(bool)>;

  void set_profiles_list_callback(ProfilesListCallback callback) {
    profiles_list_callback_ = std::move(callback);
  }
  std::vector<IOSProfileSummary> ListProfiles() const {
    if (!ProfileServicesReady()) {
      PrepareProfileServices();
    }
    if (!profiles_list_callback_) {
      return {};
    }
    return profiles_list_callback_();
  }

  void set_profile_create_callback(ProfileCreateCallback callback) {
    profile_create_callback_ = std::move(callback);
  }
  uint64_t CreateProfile(const std::string& gamertag) const {
    if (!profile_create_callback_) {
      return 0;
    }
    return profile_create_callback_(gamertag);
  }

  void set_profile_sign_in_callback(ProfileSignInCallback callback) {
    profile_sign_in_callback_ = std::move(callback);
  }
  bool SignInProfile(uint64_t xuid, uint32_t user_index = kSignInFromMenu) const {
    if (!profile_sign_in_callback_) {
      return false;
    }
    return profile_sign_in_callback_(xuid, user_index);
  }

  // Signs the profile out if it needs to and deletes it and its data. Fails while a title is open.
  void set_profile_delete_callback(ProfileDeleteCallback callback) {
    profile_delete_callback_ = std::move(callback);
  }
  bool DeleteProfile(uint64_t xuid) const {
    return profile_delete_callback_ && profile_delete_callback_(xuid);
  }

  void set_title_open_callback(TitleOpenCallback callback) {
    title_open_callback_ = std::move(callback);
  }
  bool IsTitleOpen() const { return title_open_callback_ && title_open_callback_(); }

  // Empty when the system software isn't installed.
  void set_gamer_pictures_list_callback(GamerPicturesListCallback callback) {
    gamer_pictures_list_callback_ = std::move(callback);
  }
  std::vector<IOSGamerPicture> ListGamerPictures() const {
    return gamer_pictures_list_callback_ ? gamer_pictures_list_callback_()
                                         : std::vector<IOSGamerPicture>();
  }
  // The profile has to be signed in.
  void set_gamer_picture_set_callback(GamerPictureSetCallback callback) {
    gamer_picture_set_callback_ = std::move(callback);
  }
  bool SetGamerPicture(uint64_t xuid, const std::string& key) const {
    return gamer_picture_set_callback_ && gamer_picture_set_callback_(xuid, key);
  }

  void set_profile_services_ready_callback(ProfileServicesReadyCallback callback) {
    profile_services_ready_callback_ = std::move(callback);
  }
  bool ProfileServicesReady() const {
    return profile_services_ready_.load(std::memory_order_acquire);
  }
  void SetProfileServicesReady(bool ready) const {
    profile_services_ready_.store(ready, std::memory_order_release);
  }
  void NotifyProfileServicesReady() const {
    SetProfileServicesReady(true);
    if (profile_services_ready_callback_) {
      profile_services_ready_callback_();
    }
  }

  // Asks the app to begin bringing up profile/content services (a lightweight
  // headless emulator init) without blocking, so they are ready by the time the
  // user acts -- e.g. opening Manage Content well before picking a package.
  void set_profile_services_prepare_callback(ProfileServicesPrepareCallback callback) {
    profile_services_prepare_callback_ = std::move(callback);
  }
  void PrepareProfileServices() const {
    if (profile_services_prepare_callback_) {
      profile_services_prepare_callback_();
    }
  }

  void set_game_terminate_callback(GameTerminateCallback callback) {
    game_terminate_callback_ = std::move(callback);
  }
  bool TerminateCurrentGame() const {
    if (!game_terminate_callback_) {
      return false;
    }
    // A guest thread waiting on a prompt would hold up the teardown.
    CancelGuestPrompts();
    return game_terminate_callback_();
  }
  // Answers every open guest prompt as cancelled.
  void CancelGuestPrompts() const;

  void set_title_update_install_callback(TitleUpdateInstallCallback callback) {
    title_update_install_callback_ = std::move(callback);
  }
  bool InstallTitleUpdate(const std::string& path, std::string* status_out,
                          bool* not_title_update_out) const {
    if (not_title_update_out) {
      *not_title_update_out = false;
    }
    if (!title_update_install_callback_) {
      if (status_out) {
        *status_out = "Title update installation is unavailable.";
      }
      return false;
    }
    return title_update_install_callback_(path, status_out, not_title_update_out);
  }

  void set_game_exited_callback(GameExitedCallback callback) {
    game_exited_callback_ = std::move(callback);
  }
  void NotifyGameExited() {
    if (game_exited_callback_) {
      game_exited_callback_();
    }
  }

  void set_signin_ui_prompt_callback(SignInUIPromptCallback callback) {
    signin_ui_prompt_callback_ = std::move(callback);
  }
  bool PromptSignInUI(uint32_t user_index, uint32_t users_needed) const {
    if (!signin_ui_prompt_callback_) {
      return false;
    }
    return signin_ui_prompt_callback_(user_index, users_needed);
  }

  void set_achievements_snapshot_callback(AchievementsSnapshotCallback callback) {
    achievements_snapshot_callback_ = std::move(callback);
  }
  IOSAchievementsSnapshot LoadAchievementsSnapshot(uint32_t user_index, uint32_t title_id) const {
    if (!achievements_snapshot_callback_) {
      return {};
    }
    return achievements_snapshot_callback_(user_index, title_id);
  }

  void set_achievements_ui_prompt_callback(AchievementsUIPromptCallback callback) {
    achievements_ui_prompt_callback_ = std::move(callback);
  }
  bool PromptAchievementsUI(uint32_t user_index, uint32_t title_id) const {
    if (!achievements_ui_prompt_callback_) {
      return false;
    }
    return achievements_ui_prompt_callback_(user_index, title_id);
  }

  void set_gamer_card_ui_prompt_callback(GamerCardUIPromptCallback callback) {
    gamer_card_ui_prompt_callback_ = std::move(callback);
  }
  bool PromptGamerCardUI(uint32_t user_index, uint64_t xuid) const {
    if (!gamer_card_ui_prompt_callback_) {
      return false;
    }
    return gamer_card_ui_prompt_callback_(user_index, xuid);
  }

  void set_online_panel_prompt_callback(OnlinePanelPromptCallback callback) {
    online_panel_prompt_callback_ = std::move(callback);
  }
  bool PromptOnlinePanel(uint32_t user_index) const {
    if (!online_panel_prompt_callback_) {
      return false;
    }
    return online_panel_prompt_callback_(user_index);
  }

  void set_achievement_notification_callback(AchievementNotificationCallback callback) {
    achievement_notification_callback_ = std::move(callback);
  }
  bool PresentAchievementNotification(const AchievementNotificationPayload& payload) const {
    if (!achievement_notification_callback_) {
      return false;
    }
    return achievement_notification_callback_(payload);
  }

  void set_patch_files_list_callback(PatchFilesListCallback callback) {
    patch_files_list_callback_ = std::move(callback);
  }
  // False until the app has set up patch reading (ListPatchFiles returns nothing before then).
  bool CanListPatchFiles() const { return bool(patch_files_list_callback_); }
  std::vector<IOSPatchFileSummary> ListPatchFiles(uint32_t title_id,
                                                  const std::string& copy = {}) const {
    if (!patch_files_list_callback_) {
      return {};
    }
    return patch_files_list_callback_(title_id, copy);
  }

  void set_copy_patch_callbacks(CopyPatchCheckCallback check, CopyPatchFailureCallback failure,
                                LibraryPatchCheckCallback library,
                                LibraryScanRunningCallback scan_running) {
    copy_patch_check_callback_ = std::move(check);
    copy_patch_failure_callback_ = std::move(failure);
    library_patch_check_callback_ = std::move(library);
    library_scan_running_callback_ = std::move(scan_running);
  }
  void CheckCopyPatches(const std::string& copy, std::function<void(bool)> done) const {
    if (copy_patch_check_callback_ && !copy.empty()) {
      copy_patch_check_callback_(copy, std::move(done));
    }
  }
  std::string CopyPatchFailure(const std::string& copy) const {
    return copy_patch_failure_callback_ && !copy.empty() ? copy_patch_failure_callback_(copy)
                                                         : std::string();
  }
  void CheckLibraryPatches(std::vector<std::string> copies,
                           std::function<void(uint32_t)> changed) const {
    if (library_patch_check_callback_) {
      library_patch_check_callback_(std::move(copies), std::move(changed));
    }
  }
  void SetLibraryScanRunning(bool running) const {
    if (library_scan_running_callback_) {
      library_scan_running_callback_(running);
    }
  }

  void set_patch_discovery_summary_callback(PatchDiscoverySummaryCallback callback) {
    patch_discovery_summary_callback_ = std::move(callback);
  }
  IOSPatchDiscoverySummary GetPatchDiscoverySummary(uint32_t title_id) const {
    if (!patch_discovery_summary_callback_) {
      return {};
    }
    return patch_discovery_summary_callback_(title_id);
  }

  void set_patch_set_enabled_callback(PatchSetEnabledCallback callback) {
    patch_set_enabled_callback_ = std::move(callback);
  }
  bool SetPatchEnabled(uint32_t title_id, const std::string& filename,
                       const IOSPatchEntrySummary& patch, bool enabled,
                       std::string* status_out) const {
    bool is_saved = SetPatchEnabled(title_id, filename, patch.patch_index, enabled, status_out);
    for (const auto& [other_file, other_index] : patch.others) {
      is_saved =
          is_saved && SetPatchEnabled(title_id, other_file, other_index, enabled, status_out);
    }
    return is_saved;
  }
  bool SetPatchEnabled(uint32_t title_id, const std::string& filename, size_t patch_index,
                       bool enabled, std::string* status_out) const {
    if (!patch_set_enabled_callback_) {
      if (status_out) {
        *status_out = "Patch management is unavailable.";
      }
      return false;
    }
    return patch_set_enabled_callback_(title_id, filename, patch_index, enabled, status_out);
  }

  void set_controller_state_callback(ControllerStateCallback callback) {
    controller_state_callback_ = std::move(callback);
  }
  bool GetControllerState(uint32_t user_index, hid::X_INPUT_STATE* out_state) const {
    if (!controller_state_callback_) {
      return false;
    }
    return controller_state_callback_(user_index, out_state);
  }

  // The running game's input devices, and which player each one is.
  void set_input_devices_callbacks(InputDevicesCallback devices,
                                   SetInputDevicePlayerCallback set_player) {
    input_devices_callback_ = std::move(devices);
    set_input_device_player_callback_ = std::move(set_player);
  }
  std::vector<IOSInputDevice> InputDevices() const {
    return input_devices_callback_ ? input_devices_callback_() : std::vector<IOSInputDevice>();
  }
  // Player -1 disconnects the device from its player.
  void SetInputDevicePlayer(const IOSInputDevice& device, int player) const {
    if (set_input_device_player_callback_) {
      set_input_device_player_callback_(device, player);
    }
  }

  void set_message_box_prompt_callback(MessageBoxPromptCallback callback) {
    message_box_prompt_callback_ = std::move(callback);
  }
  bool PromptMessageBoxUI(const std::string& title, const std::string& text,
                          const std::vector<std::string>& buttons, uint32_t default_button,
                          uint32_t* selected_button_out) const;

  void set_keyboard_prompt_callback(KeyboardPromptCallback callback) {
    keyboard_prompt_callback_ = std::move(callback);
  }
  bool PromptKeyboardUI(const std::string& title, const std::string& description,
                        const std::string& default_text, size_t max_length, std::string* text_out,
                        bool* cancelled_out) const {
    if (!keyboard_prompt_callback_) {
      return false;
    }
    return keyboard_prompt_callback_(title, description, default_text, max_length, text_out,
                                     cancelled_out);
  }

  void set_gameplay_input_blocked_callback(GameplayInputBlockedCallback callback) {
    gameplay_input_blocked_callback_ = std::move(callback);
  }
  void SetGameplayInputBlocked(bool blocked) const {
    if (gameplay_input_blocked_callback_) {
      gameplay_input_blocked_callback_(blocked);
    }
  }

  void set_guest_display_refresh_cap_getter(GuestDisplayRefreshCapGetter callback) {
    guest_display_refresh_cap_getter_ = std::move(callback);
  }
  bool GetGuestDisplayRefreshCap() const {
    if (!guest_display_refresh_cap_getter_) {
      return true;
    }
    return guest_display_refresh_cap_getter_();
  }
  void set_guest_display_refresh_cap_setter(GuestDisplayRefreshCapSetter callback) {
    guest_display_refresh_cap_setter_ = std::move(callback);
  }
  void SetGuestDisplayRefreshCap(bool capped) const {
    if (guest_display_refresh_cap_setter_) {
      guest_display_refresh_cap_setter_(capped);
    }
  }

  void set_present_letterbox_getter(PresentLetterboxGetter callback) {
    present_letterbox_getter_ = std::move(callback);
  }
  bool GetPresentLetterbox() const {
    if (!present_letterbox_getter_) {
      return true;
    }
    return present_letterbox_getter_();
  }
  void set_present_letterbox_setter(PresentLetterboxSetter callback) {
    present_letterbox_setter_ = std::move(callback);
  }
  void SetPresentLetterbox(bool enabled) const {
    if (present_letterbox_setter_) {
      present_letterbox_setter_(enabled);
    }
  }

  void set_guest_display_aspect_ratio_callback(GuestDisplayAspectRatioCallback callback) {
    guest_display_aspect_ratio_callback_ = std::move(callback);
  }
  std::pair<uint32_t, uint32_t> GetGuestDisplayAspectRatio() const {
    if (!guest_display_aspect_ratio_callback_) {
      return {16, 9};
    }
    return guest_display_aspect_ratio_callback_();
  }
  void NotifyGuestDisplayAspectRatioChanged() const;
  // The view controller reports the width / height of the area the game is
  // shown in on every layout (rotation, Split View, external display).
  void set_display_aspect_callback(DisplayAspectCallback callback) {
    display_aspect_callback_ = std::move(callback);
  }
  void NotifyDisplayAspect(double aspect) const {
    if (display_aspect_callback_) {
      display_aspect_callback_(aspect);
    }
  }
  // Whether the running game has a patch that fills the screen by itself.
  void set_screen_fill_available_callback(std::function<bool()> callback) {
    screen_fill_available_callback_ = std::move(callback);
  }
  bool IsScreenFillAvailable() const {
    return screen_fill_available_callback_ && screen_fill_available_callback_();
  }
  // The most frames a second the running game is shown at (framerate_limit, 0 for the screen's),
  // kept for this game.
  void set_frame_rate_limit_callbacks(std::function<uint32_t()> getter,
                                      std::function<void(uint32_t)> setter) {
    frame_rate_limit_getter_ = std::move(getter);
    frame_rate_limit_setter_ = std::move(setter);
  }
  bool IsFrameRateLimitAvailable() const { return bool(frame_rate_limit_setter_); }
  uint32_t GetFrameRateLimit() const {
    return frame_rate_limit_getter_ ? frame_rate_limit_getter_() : 0;
  }
  void SetFrameRateLimit(uint32_t limit) const {
    if (frame_rate_limit_setter_) {
      frame_rate_limit_setter_(limit);
    }
  }
  // The running game's Picture setting (patcher::Patcher::PictureState), with the size of the
  // frame it drew last. Levels are 0 High, 1 Medium, 2 Original.
  struct Picture {
    bool available = false;
    uint8_t levels = 0, edram = 0;  // Bits 1 << level.
    bool metalfx = false, live = false, extended_edram = false;
    std::string alternative;  // A size patch on in its place.
    int level = 2, automatic = 2, memory_max = 0;
    int why = 0;  // Of "auto": 0 the device's own, 1 its GPU, 2 its memory.
    bool chosen_auto = true;
    float pixels[3] = {};
    uint32_t width = 0, height = 0;  // Drawn now.
    double frames_per_second = 0.0;  // The game's own, now.
    uint64_t gpu_busy_ns = 0;        // The GPU's busy time so far.
  };
  void set_picture_callbacks(std::function<Picture()> getter,
                             std::function<void(const std::string&)> quality_setter) {
    picture_getter_ = std::move(getter);
    picture_quality_setter_ = std::move(quality_setter);
  }
  Picture GetPicture() const { return picture_getter_ ? picture_getter_() : Picture(); }
  // high, medium, original or auto, saved for this game.
  void SetPictureQuality(const std::string& quality) const {
    if (picture_quality_setter_) {
      picture_quality_setter_(quality);
    }
  }

  // Whether MetalFX enlarges the running game's picture to the screen.
  // Builds with the GPU trace writer only: traces the next frame into the
  // directory it returns.
  void set_frame_trace_callback(std::function<std::string()> capture) {
    frame_trace_ = std::move(capture);
  }
  bool CanCaptureFrameTrace() const { return bool(frame_trace_); }
  std::string CaptureFrameTrace() const { return frame_trace_ ? frame_trace_() : std::string(); }

  // Upscaling: 0 off, 1 MetalFX (one picture at a time), 2 MetalFX Temporal (over several
  // frames, only in games whose patch supports it).
  void set_upscaling_callbacks(std::function<bool()> available, std::function<bool()> temporal,
                               std::function<int()> mode, std::function<void(int)> setter) {
    upscaling_available_ = std::move(available);
    upscaling_temporal_ = std::move(temporal);
    upscaling_mode_ = std::move(mode);
    upscaling_setter_ = std::move(setter);
  }
  bool IsUpscalingAvailable() const { return upscaling_available_ && upscaling_available_(); }
  bool IsTemporalUpscalingAvailable() const { return upscaling_temporal_ && upscaling_temporal_(); }
  int GetUpscalingMode() const { return upscaling_mode_ ? upscaling_mode_() : 0; }
  void SetUpscalingMode(int mode) const {
    if (upscaling_setter_) {
      upscaling_setter_(mode);
    }
  }
  // Whether the running game draws a larger frame than the console could.
  void set_large_guest_frame_callback(std::function<bool()> callback) {
    large_guest_frame_callback_ = std::move(callback);
  }
  bool IsGuestFrameLarge() const {
    return large_guest_frame_callback_ && large_guest_frame_callback_();
  }

  // Callback invoked when the view layout changes (rotation, resize, etc.).
  using LayoutChangedCallback = std::function<void()>;
  void set_layout_changed_callback(LayoutChangedCallback callback) {
    layout_changed_callback_ = std::move(callback);
  }
  void NotifyLayoutChanged() {
    if (layout_changed_callback_) {
      layout_changed_callback_();
    }
  }

  // A hardware keyboard key for the game while it has the keyboard, as a USB HID usage
  // (UIKeyboardHIDUsage).
  using GameKeyCallback =
      std::function<void(uint16_t hid_usage, bool down, bool shift, bool ctrl, bool alt)>;
  void set_game_key_callback(GameKeyCallback callback) { game_key_callback_ = std::move(callback); }
  void NotifyGameKey(uint16_t hid_usage, bool down, bool shift, bool ctrl, bool alt) const {
    if (game_key_callback_) {
      game_key_callback_(hid_usage, down, shift, ctrl, alt);
    }
  }

  hid::touch::IOSTouchRuntimeModel* touch_runtime_model() const { return touch_runtime_model_; }
  void set_touch_runtime_model(hid::touch::IOSTouchRuntimeModel* runtime_model) {
    touch_runtime_model_ = runtime_model;
  }

  // Why the running game is paused. It runs only while no reason is active.
  enum class EmulationPauseReason : uint32_t {
    // The user paused the game from the in-game menu. The menu and the sheets over the game
    // don't pause it by themselves, so a System Link game keeps going for the other players.
    kUser = 1u << 0,
    // The scene resigned active (Control Center, Slide Over, an alert from the system).
    kInactive = 1u << 1,
    // The scene is in the background.
    kBackground = 1u << 2,
    // The user chose to wait for a long shader rebuild before playing.
    kShaderPreparation = 1u << 3,
  };
  using EmulationPauseCallback = std::function<void(EmulationPauseReason, bool)>;
  void set_emulation_pause_callback(EmulationPauseCallback callback) {
    emulation_pause_callback_ = std::move(callback);
  }
  // Main thread only. Adds (|paused|) or removes |reason|.
  void SetEmulationPaused(EmulationPauseReason reason, bool paused) {
    if (emulation_pause_callback_) {
      emulation_pause_callback_(reason, paused);
    }
  }

  // Runs |apply| where emulator threads don't read cvars: with the game paused while one runs,
  // directly otherwise. Main thread only.
  using LiveSettingsApplyCallback = std::function<void(const std::function<void()>&)>;
  void set_live_settings_apply_callback(LiveSettingsApplyCallback callback) {
    live_settings_apply_callback_ = std::move(callback);
  }
  void ApplyLiveSettings(const std::function<void()>& apply) {
    if (live_settings_apply_callback_) {
      live_settings_apply_callback_(apply);
    } else {
      apply();
    }
  }

  // Runs |done| on the main thread once every pause or resume requested so far
  // has taken effect (the GPU drained, audio and guest threads stopped). Used to
  // end a background task. |done| runs at once when no game is running; it may
  // never run if the emulator is wedged, so callers keep their own timeout.
  using EmulationPauseSettledCallback = std::function<void(std::function<void()>)>;
  void set_emulation_pause_settled_callback(EmulationPauseSettledCallback callback) {
    emulation_pause_settled_callback_ = std::move(callback);
  }
  void RunWhenEmulationPauseSettled(std::function<void()> done) {
    if (emulation_pause_settled_callback_) {
      emulation_pause_settled_callback_(std::move(done));
    } else {
      done();
    }
  }

  // Called on the main thread, just before NotifyGameExited, when a game failed
  // to start. |reason| is a short user-facing sentence without host paths.
  using GameLaunchFailedCallback = std::function<void(const std::string& reason)>;
  void set_game_launch_failed_callback(GameLaunchFailedCallback callback) {
    game_launch_failed_callback_ = std::move(callback);
  }
  void NotifyGameLaunchFailed(const std::string& reason) {
    if (game_launch_failed_callback_) {
      game_launch_failed_callback_(reason);
    }
  }

  // Called on the main thread when stopping the game has taken too long (the
  // guest is wedged): tell the user to force-quit. Once per stop request.
  using GameStopStuckCallback = std::function<void()>;
  void set_game_stop_stuck_callback(GameStopStuckCallback callback) {
    game_stop_stuck_callback_ = std::move(callback);
  }
  void NotifyGameStopStuck() {
    if (game_stop_stuck_callback_) {
      game_stop_stuck_callback_();
    }
  }

 private:
  UIView* metal_view_ = nullptr;
  UIViewController* view_controller_ = nullptr;
  hid::touch::IOSTouchRuntimeModel* touch_runtime_model_ = nullptr;
  GameLaunchCallback game_launch_callback_;
  bool interpreter_requested_ = false;
  ProfilesListCallback profiles_list_callback_;
  ProfileCreateCallback profile_create_callback_;
  ProfileSignInCallback profile_sign_in_callback_;
  ProfileDeleteCallback profile_delete_callback_;
  TitleOpenCallback title_open_callback_;
  GamerPicturesListCallback gamer_pictures_list_callback_;
  GamerPictureSetCallback gamer_picture_set_callback_;
  GameTerminateCallback game_terminate_callback_;
  TitleUpdateInstallCallback title_update_install_callback_;
  GameExitedCallback game_exited_callback_;
  SignInUIPromptCallback signin_ui_prompt_callback_;
  AchievementsSnapshotCallback achievements_snapshot_callback_;
  AchievementsUIPromptCallback achievements_ui_prompt_callback_;
  GamerCardUIPromptCallback gamer_card_ui_prompt_callback_;
  OnlinePanelPromptCallback online_panel_prompt_callback_;
  AchievementNotificationCallback achievement_notification_callback_;
  PatchFilesListCallback patch_files_list_callback_;
  PatchDiscoverySummaryCallback patch_discovery_summary_callback_;
  PatchSetEnabledCallback patch_set_enabled_callback_;
  CopyPatchCheckCallback copy_patch_check_callback_;
  CopyPatchFailureCallback copy_patch_failure_callback_;
  LibraryPatchCheckCallback library_patch_check_callback_;
  LibraryScanRunningCallback library_scan_running_callback_;
  ControllerStateCallback controller_state_callback_;
  InputDevicesCallback input_devices_callback_;
  SetInputDevicePlayerCallback set_input_device_player_callback_;
  mutable std::atomic<bool> profile_services_ready_{false};
  ProfileServicesReadyCallback profile_services_ready_callback_;
  ProfileServicesPrepareCallback profile_services_prepare_callback_;
  MessageBoxPromptCallback message_box_prompt_callback_;
  KeyboardPromptCallback keyboard_prompt_callback_;
  GameplayInputBlockedCallback gameplay_input_blocked_callback_;
  GuestDisplayRefreshCapGetter guest_display_refresh_cap_getter_;
  GuestDisplayRefreshCapSetter guest_display_refresh_cap_setter_;
  PresentLetterboxGetter present_letterbox_getter_;
  PresentLetterboxSetter present_letterbox_setter_;
  GuestDisplayAspectRatioCallback guest_display_aspect_ratio_callback_;
  DisplayAspectCallback display_aspect_callback_;
  std::function<bool()> screen_fill_available_callback_;
  std::function<Picture()> picture_getter_;
  std::function<void(const std::string&)> picture_quality_setter_;
  std::function<uint32_t()> frame_rate_limit_getter_;
  std::function<void(uint32_t)> frame_rate_limit_setter_;
  std::function<std::string()> frame_trace_;
  std::function<bool()> upscaling_available_;
  std::function<bool()> upscaling_temporal_;
  std::function<int()> upscaling_mode_;
  std::function<void(int)> upscaling_setter_;
  std::function<bool()> large_guest_frame_callback_;
  LayoutChangedCallback layout_changed_callback_;
  GameKeyCallback game_key_callback_;
  EmulationPauseCallback emulation_pause_callback_;
  LiveSettingsApplyCallback live_settings_apply_callback_;
  EmulationPauseSettledCallback emulation_pause_settled_callback_;
  GameLaunchFailedCallback game_launch_failed_callback_;
  GameStopStuckCallback game_stop_stuck_callback_;
};

}  // namespace ui
}  // namespace xe

#endif  // XENIA_UI_WINDOWED_APP_CONTEXT_IOS_H_
