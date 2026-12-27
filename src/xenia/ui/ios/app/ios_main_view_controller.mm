/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/app/ios_main_view_controller.h"
#import "xenia/ui/ios/app/ios_main_view_controller_private.h"

#import <GameController/GameController.h>
#import <Network/Network.h>
#import <PhotosUI/PhotosUI.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#import "xenia/ui/ios/settings/ios_profile_import.h"
#import "xenia/ui/ios/shared/ios_background_refresh.h"
#include "xenia/app/game_title_db.h"
#include "xenia/ui/ios/shared/ios_edge_adapter.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "xenia/base/cvar.h"
#include "xenia/base/filesystem.h"
#include "xenia/base/logging.h"
#include "xenia/base/string.h"
#include "xenia/config.h"
#include "xenia/cpu/backend/jit_memory_ios.h"
#include "xenia/gpu/shader_storage.h"
#include "xenia/hid/input.h"
#include "xenia/vfs/stfs_metadata.h"
#include "xenia/xbox.h"

#import "xenia/hid/touch/touch_layout_ios.h"
#import "xenia/ui/ios/app/ios_controller_navigation_coordinator.h"
#import "xenia/ui/ios/app/ios_display_page.h"
#import "xenia/ui/ios/app/ios_external_display.h"
#import "xenia/ui/ios/app/ios_frame_rate_counter.h"
#import "xenia/ui/ios/app/ios_in_game_menu_overlay.h"
#import "xenia/ui/ios/app/ios_landscape_navigation_controller.h"
#import "xenia/ui/ios/app/ios_online_panel.h"
#import "xenia/ui/ios/app/ios_picture.h"
#import "xenia/ui/ios/app/ios_main_window.h"
#import "xenia/ui/ios/app/ios_window_layout.h"
#import "xenia/ui/ios/app/ios_window_position_overlay.h"
#import "xenia/ui/ios/app/windowed_app_context_ios.h"
#import "xenia/ui/ios/game/ios_achievement_notification_presenter.h"
#import "xenia/ui/ios/game/ios_achievements_view_controller.h"
#import "xenia/ui/ios/game/ios_launch_status.h"
#import "xenia/ui/ios/game/ios_metal_view.h"
#import "xenia/ui/ios/game/ios_shader_compile_indicator.h"
#import "xenia/ui/ios/launcher/ios_builtin_jit.h"
#import "xenia/ui/ios/launcher/ios_compat_data.h"
#import "xenia/ui/ios/launcher/ios_compat_report_view_controller.h"
#import "xenia/ui/ios/launcher/ios_content_management.h"
#import "xenia/ui/ios/launcher/ios_dashboard.h"
#import "xenia/ui/ios/launcher/ios_dashboard_setup_view_controller.h"
#import "xenia/ui/ios/launcher/ios_document_import_coordinator.h"
#import "xenia/ui/ios/launcher/ios_external_folders_view_controller.h"
#import "xenia/ui/ios/launcher/ios_external_url.h"
#import "xenia/ui/ios/launcher/ios_game_actions_view_controller.h"
#import "xenia/ui/ios/launcher/ios_library_inspector_view.h"
#import "xenia/ui/ios/launcher/ios_patch_kinds.h"
#import "xenia/ui/ios/launcher/ios_game_art.h"
#import "xenia/ui/ios/launcher/ios_game_compatibility_view_controller.h"
#import "xenia/ui/ios/launcher/ios_game_content_view_controller.h"
#import "xenia/ui/ios/launcher/ios_game_disc_view_controller.h"
#import "xenia/ui/ios/launcher/ios_game_library.h"
#import "xenia/ui/ios/launcher/ios_game_library_store.h"
#import "xenia/ui/ios/launcher/ios_game_patches_view_controller.h"
#import "xenia/ui/ios/launcher/ios_game_picker_view_controller.h"
#import "xenia/ui/ios/launcher/ios_game_tile_cell.h"
#import "xenia/ui/ios/launcher/ios_jit_sheet_view_controller.h"
#import "xenia/ui/ios/launcher/ios_launcher_overlay_view.h"
#import "xenia/ui/ios/launcher/ios_storage.h"
#import "xenia/ui/ios/launcher/ios_system_link_view_controller.h"
#include "xenia/ui/ios/launcher/ios_xefu.h"
#import "xenia/ui/ios/launcher/ios_zar_conversion_coordinator.h"
#import "xenia/ui/ios/settings/ios_choice_list_view_controller.h"
#import "xenia/ui/ios/settings/ios_config_builder.h"
#import "xenia/ui/ios/settings/ios_config_models.h"
#import "xenia/ui/ios/settings/ios_config_view_controller.h"
#import "xenia/ui/ios/settings/ios_gpu_lab.h"
#import "xenia/ui/ios/settings/ios_live_account_view_controllers.h"
#import "xenia/ui/ios/settings/ios_log_view_controller.h"
#import "xenia/ui/ios/settings/ios_profile_view_controller.h"
#import "xenia/ui/ios/settings/ios_quick_settings_view_controller.h"
#import "xenia/ui/ios/settings/ios_settings_hub_view_controller.h"
#import "xenia/ui/ios/settings/ios_system_software_view_controller.h"
#import "xenia/ui/ios/shared/ios_alert_actions.h"
#import "xenia/ui/ios/shared/ios_crash_reporting.h"
#import "xenia/ui/ios/shared/ios_diagnostics.h"
#import "xenia/ui/ios/shared/ios_glass_card.h"
#include "xenia/ui/ios/shared/ios_cpu_mode.h"
#import "xenia/ui/ios/shared/ios_host_capabilities.h"
#import "xenia/ui/ios/shared/ios_live_account.h"
#import "xenia/ui/ios/shared/ios_live_invite_banner.h"
#import "xenia/ui/ios/shared/ios_live_social_bridge.h"
#import "xenia/ui/ios/shared/ios_online_features.h"
#import "xenia/ui/ios/shared/ios_page_push.h"
#import "xenia/ui/ios/shared/ios_resource_pressure.h"
#import "xenia/ui/ios/shared/ios_status_toast.h"
#import "xenia/ui/ios/shared/ios_system_link.h"
#import "xenia/ui/ios/shared/ios_system_utils.h"
#import "xenia/ui/ios/shared/ios_theme.h"
#import "xenia/ui/ios/shared/ios_theme_controls.h"
#import "xenia/ui/ios/shared/ios_update_check.h"
#import "xenia/ui/ios/shared/ios_view_helpers.h"
#import "xenia/ui/ios/touch/touch_control_shell_view_ios.h"
#import "xenia/ui/ios/touch/touch_controls_overlay_ios.h"
#import "xenia/ui/ios/touch/touch_layout_editor_view_controller_ios.h"
#import "xenia/ui/ios/touch/touch_layout_library_ios.h"
#import "xenia/ui/ios/touch/touch_layout_store_ios.h"
#import "xenia/ui/ios/touch/touch_layout_ui_coordinator_ios.h"
#import "xenia/ui/ios/touch/touch_overlay_geometry_ios.h"
#include "xenia/ui/metal/metal_presenter.h"

DECLARE_bool(ios_touch_overlay);
DECLARE_bool(present_letterbox);
DECLARE_path(cache_root);

using xe::ui::ApplyIOSCompatibilityDataToDiscoveredGames;
using xe::ui::BuildDiscoveredGameFromPath;
using xe::ui::ExtractLaunchPathFromExternalURL;
using xe::ui::ExtractLaunchTitleIDFromExternalURL;
using xe::ui::FormatTitleID;
using xe::ui::ImportGameIntoIOSLibrary;
using xe::ui::IOSDiscoveredGame;
using xe::ui::IOSImportedGamesDirectory;
using xe::ui::IsExternalGameInfoRequestURL;
using xe::ui::IsLikelyGodContainerFile;
using xe::ui::IsZarPath;
using xe::ui::NormalizeURLToken;
using xe::ui::ScanIOSGameLibrary;
using xe::ui::SortDiscoveredGames;
using xe::ui::xe_game_info_callback_provider;
using xe::ui::xe_launch_url_for_title_id;
using xe::ui::xe_stikdebug_enable_jit_url_for_bundle_identifier;

namespace {

constexpr NSTimeInterval kXeniaAutoStikDebugCooldownSeconds = 10.0;
NSString* const kXeniaPendingStikDebugAutomationPromptPreferenceKey =
    @"ios_pending_stikdebug_automation_prompt";

NSTimeInterval GetUnixTimeSeconds() { return [[NSDate date] timeIntervalSince1970]; }

// How long the app has run, for the library's timing log; -1 if unknown.
static int64_t xe_ms_since_launch() {
  struct kinfo_proc info = {};
  size_t size = sizeof(info);
  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, getpid()};
  if (sysctl(mib, 4, &info, &size, nullptr, 0) != 0 || size == 0) {
    return -1;
  }
  struct timeval now = {};
  gettimeofday(&now, nullptr);
  const struct timeval& start = info.kp_proc.p_starttime;
  return (static_cast<int64_t>(now.tv_sec) - start.tv_sec) * 1000 +
         (static_cast<int64_t>(now.tv_usec) - start.tv_usec) / 1000;
}

static BOOL xe_game_system_supports_compatibility(xe::ui::IOSGameSystem system) {
  return system == xe::ui::IOSGameSystem::kXbox360;
}

static BOOL xe_game_system_supports_manage_content(xe::ui::IOSGameSystem system) {
  return system == xe::ui::IOSGameSystem::kXbox360;
}

static BOOL xe_game_system_supports_remote_art(xe::ui::IOSGameSystem system) {
  return system == xe::ui::IOSGameSystem::kXbox360;
}

// A content package's file is named by its 40-digit hash and sits in folders named by the title
// ID and content type (8 digits): names that say nothing to the user.
static bool xe_is_content_hash_name(const std::string& name) {
  return (name.size() == 40 || name.size() == 8) &&
         std::all_of(name.begin(), name.end(), [](unsigned char c) { return std::isxdigit(c); });
}

static bool xe_game_supports_zar_conversion(const IOSDiscoveredGame& game) {
  const auto supports = [](const std::filesystem::path& path) {
    return !IsZarPath(path) && (xe_host_is_mac() || !xe::ui::IsIOSNetworkSharePath(path));
  };
  if (game.discs.empty()) {
    return supports(game.path);
  }
  for (const IOSDiscoveredGame::Disc& disc : game.discs) {
    if (supports(disc.path)) {
      return true;
    }
  }
  return false;
}

// False when every disc is in a linked folder, so removing the game deletes nothing.
static bool XeniaGameHasImportedDisc(const IOSDiscoveredGame& game) {
  if (game.discs.empty()) {
    return !game.is_external;
  }
  return std::any_of(game.discs.begin(), game.discs.end(),
                     [](const IOSDiscoveredGame::Disc& disc) { return !disc.is_external; });
}

// Deletes one copy of a game. A linked one is taken out of the library, or with
// `delete_linked_files` its files are deleted from the linked folder. Blocking:
// call from a background queue.
static bool XeniaRemoveGameCopy(const std::filesystem::path& path, bool is_external,
                                bool delete_linked_files, std::string* error_out) {
  if (!is_external) {
    return XeniaDeleteGameFiles(path, error_out);
  }
  if (delete_linked_files) {
    @autoreleasepool {
      NSError* access_error = nil;
      BOOL matched = NO;
      XeniaIOSExternalLibraryAccess* access =
          xe::ui::StartIOSExternalLibraryAccessForPath(path, &matched, &access_error);
      if (matched && !access) {
        *error_out =
            access_error.localizedDescription.UTF8String ?: "The linked folder isn’t available.";
        return false;
      }
      // Refuses a linked folder itself or anything containing one.
      const bool deleted = XeniaDeleteGameFiles(path, error_out);
      (void)access;  // Held until the pool drains.
      return deleted;
    }
  }
  NSError* error = nil;
  if (xe::ui::HideIOSExternalLibraryGameAtPath(path, nil, &error)) {
    return true;
  }
  *error_out = error.localizedDescription.UTF8String ?: "";
  return false;
}

// Removes a library game: each of its copies, then what was asked to go with
// it, and with its last copy its shaders and art. Blocking: call from a
// background queue. `error_out` is what failed first.
static bool XeniaRemoveLibraryGame(const IOSDiscoveredGame& game, bool content, bool saves,
                                   bool delete_linked_files, bool last_copy,
                                   std::string* error_out) {
  std::string error;
  bool ok = true;
  // Each copy with its own message: a copy that is removed leaves a note in it too.
  auto remove_copy = [&](const std::filesystem::path& path, bool is_external) {
    std::string copy_error;
    if (!XeniaRemoveGameCopy(path, is_external, delete_linked_files, &copy_error)) {
      if (ok) {
        error = copy_error;
      }
      ok = false;
    }
  };
  if (game.discs.empty()) {
    remove_copy(game.path, game.is_external);
  }
  for (const auto& disc : game.discs) {
    remove_copy(disc.path, disc.is_external);
  }
  if (ok && content && game.title_id) {
    ok = xe_remove_title_content(game.title_id, &error);
  }
  if (ok && saves && game.title_id) {
    ok = xe_remove_title_saves(game.title_id, &error);
  }
  if (ok && last_copy) {
    uintmax_t removed = 0;
    std::error_code cache_error;
    xe_ios_clear_title_shaders(game.title_id, &removed, &cache_error);
    xe_ios_remove_title_art(game.title_id);
  }
  if (!ok) {
    *error_out = error;
  }
  return ok;
}

// One entry of a Storage screen's batch: a library game, or the data left of a
// game that isn't in the library.
struct StorageRemoval {
  std::string name;
  bool in_library = false;
  IOSDiscoveredGame game;  // in_library
  bool last_copy = false;  // in_library
  uint32_t title_id = 0;
  // Set before anything runs: the entry can't be removed, and why.
  std::string refusal;
};

// Whether two paths name one file: the library saves /private/var/... where
// Foundation says /var/...
static bool XeniaSameFilePath(const std::filesystem::path& a, const std::filesystem::path& b) {
  auto spelled = [](const std::filesystem::path& path) {
    std::string text = path.lexically_normal().string();
    if (text.rfind("/private/var/", 0) == 0) {
      text.erase(0, sizeof("/private") - 1);
    }
    return text;
  };
  return spelled(a) == spelled(b);
}

// What a launch needs from the file system and linked folders, gathered off the
// main thread: resolving a folder's bookmark can block on a slow or unreachable
// share.
struct LaunchPreparation {
  NSString* problem = nil;  // retained; the launch can't go ahead
  bool refresh_library = false;
  bool missing_god_data = false;
  // An original Xbox game, which needs the Xbox emulator.
  bool original_xbox = false;
  uint32_t title_id = 0;
  NSMutableArray<XeniaIOSExternalLibraryAccess*>* accesses = [[NSMutableArray alloc] init];
  ~LaunchPreparation() {
    [problem release];
    [accesses release];
  }
};

}  // namespace

// Under 2 GB isn't worth a notice. One the person closed stays closed until the library could
// save 5 GB more than it could then.
namespace {
constexpr uint64_t kZarSuggestionMinimumBytes = 2ull << 30;
constexpr uint64_t kZarSuggestionRegrowBytes = 5ull << 30;
NSString* const kZarSuggestionDismissedBytesKey = @"XeniaZarSuggestionDismissedBytes";
}  // namespace

static bool XeJITUsable();


static bool XeCanInterpret() {
#if XE_ARCH_ARM64
  return !xe_host_is_mac();
#else
  return false;
#endif
}

@implementation XeniaViewController {
  std::vector<IOSDiscoveredGame> discovered_games_;
  // The Picture setting's banners: a second's tick while a game runs, the level last told, when
  // the view last changed size (a level change is told once that settles), and the slow watch.
  NSTimer* picture_timer_;
  int picture_told_level_;
  NSUInteger picture_ticks_;
  CFTimeInterval picture_resized_at_;
  CGSize picture_view_size_;
  XeniaIOSPictureSlowWatch picture_slow_;
  uint32_t picture_suggested_;
  // The page in the Mac Library's game panel: a tab of the game page, or its settings.
  UIViewController* mac_inspector_controller_;
  // The next page, made out of sight until its rows are in, then swapped in for the shown one;
  // and the game (its path) and tab the shown page is for.
  UIViewController* mac_inspector_pending_;
  NSString* mac_inspector_game_;
  NSInteger mac_inspector_tab_;
  NSUInteger mac_inspector_generation_;
  // Watches whether the device is online only over cellular, where built-in JIT can't attach.
  nw_path_monitor_t network_path_monitor_;
  BOOL on_cellular_only_;
  // Built-in JIT waits for Wi-Fi or Airplane Mode; the alert that asks for it.
  BOOL built_in_jit_waits_off_cellular_;
  UIAlertController* off_cellular_alert_;
  // JIT was turned on once by itself at launch.
  BOOL tried_built_in_jit_at_launch_;
  BOOL automatic_jit_failed_;
  // The built-in helper was attached again after it lost the device in the library; once until
  // the app is next left.
  BOOL reattached_built_in_jit_;
  BOOL explicit_jit_request_;
  // StikDebug was opened, and JIT hasn't been usable since.
  BOOL handed_off_to_tool_;
  // What converting the library to ZAR would save, by the last estimate.
  uint64_t zar_suggestion_bytes_;
  // The game page's rows while the Library shows them in place of its grid.
  XeniaIOSGameActionsViewController* in_place_actions_controller_;
  NSDictionary* compat_data_;
  // Icon bytes already wrapped for the launcher, by game path, and the last snapshot set pushed to
  // it. A refresh that finds nothing changed leaves the grid (and any scroll or menu) alone.
  NSMutableDictionary<NSString*, NSData*>* launcher_icon_cache_;
  NSArray<NSString*>* launcher_snapshot_signature_;
  CGSize last_collection_layout_size_;
  // Ends the library scans asked for so far early.
  std::shared_ptr<std::atomic<bool>> library_scan_stop_;
  // Title ID to the path of its copy in the library (copyPathForTitleId:).
  std::mutex title_copies_mutex_;
  std::shared_ptr<const std::map<uint32_t, std::string>> title_copies_;
  // Ends the reading of game names after a scan (fillLibraryNames).
  std::shared_ptr<std::atomic<bool>> library_names_stop_;
  // The saved list shown at launch: how many games, how long after the launch (for the log).
  size_t library_saved_shown_count_;
  int64_t library_saved_shown_ms_;
  int64_t library_saved_read_from_ms_;
  // The app went to the background since the last library scan began: what is in the folders
  // may have changed (games added in Files), so the next return scans them again.
  BOOL library_left_since_scan_;
  // A scan that couldn't read a network folder is tried again after this long, longer each
  // time it fails (0: none waiting), so a server that answers again is read without a restart.
  NSTimeInterval library_retry_delay_;
  BOOL library_retry_pending_;
  BOOL pruned_game_art_;
  BOOL compat_fetch_started_;
  BOOL update_check_started_;
  BOOL online_features_notice_presented_;
  BOOL dashboard_setup_pending_;
  BOOL home_dashboard_started_;
  BOOL external_title_launch_rescanned_;
  UIAlertController* pending_url_confirmation_;  // retained
  std::filesystem::path pending_external_launch_path_;
  std::filesystem::path deferred_jit_prompt_queued_launch_path_;
  std::filesystem::path deferred_jit_prompt_persisted_launch_path_;
  std::unique_ptr<xe::hid::touch::IOSTouchRuntimeModel> touch_runtime_model_;
  BOOL touch_layout_edit_mode_active_;
  // Whether the upright picture was last sized to stop above the touch controls.
  BOOL upright_picture_above_touch_controls_;
  // A text field or view is editing: it has the keyboard.
  BOOL text_input_editing_;
  BOOL gameplay_modal_presentation_pending_;
  // The next delete confirmation was asked for by the Storage screen, which
  // stays open after it.
  BOOL delete_from_storage_;
  // The user paused the game with the in-game menu's Pause Emulator button.
  BOOL emulation_paused_by_user_;
  BOOL presenting_stikdebug_automation_prompt_;
  uint32_t active_game_title_id_;
  // The title an invite (or a friend's game) is being started for; 0 for other launches.
  uint32_t live_invite_launch_title_;
  // The dashboard was launched from the library; the games it starts exit back to it.
  BOOL dashboard_session_;
  // That dashboard: the one of the system software games use, or another version's.
  std::filesystem::path dashboard_session_path_;
  std::string active_touch_layout_local_id_;
  UITapGestureRecognizer* in_game_menu_tap_recognizer_;  // owned by self.view
  NSMutableArray<XeniaIOSExternalLibraryAccess*>* active_external_game_accesses_;
  // Shown on the device, under the touch controls, while the game is on an
  // external display. Owned by self.view.
  UIView* external_display_status_view_;
  UILabel* external_display_status_hint_;
  NSObject* external_display_accessory_registration_;
  // A launch is gathering its folders off the main thread; another waits for it.
  BOOL launch_preparing_;
  // The last library launch and the folders it holds, so the title's start
  // needn't resolve them again on the main thread.
  std::filesystem::path launched_path_;
  NSArray<XeniaIOSExternalLibraryAccess*>* launched_accesses_;
}

- (void)viewDidLoad {
  [super viewDidLoad];
  self.view.backgroundColor = [UIColor blackColor];
  self.jitAcquired = NO;
  self.memoryEntitlementEnabled = YES;
  self.gameRunning = NO;
  self.gameStopInProgress = NO;
  last_collection_layout_size_ = CGSizeZero;
  compat_fetch_started_ = NO;
  update_check_started_ = NO;
  touch_layout_edit_mode_active_ = NO;
  gameplay_modal_presentation_pending_ = NO;
  presenting_stikdebug_automation_prompt_ = NO;
  active_game_title_id_ = 0;
  active_touch_layout_local_id_.clear();
  active_external_game_accesses_ = [[NSMutableArray alloc] init];
  XeniaIOSControllerNavigationCoordinator* controller_navigation =
      [[XeniaIOSControllerNavigationCoordinator alloc] initWithHost:self];
  self.controllerNavigationCoordinator = controller_navigation;
  [controller_navigation release];
  XeniaMainKeyboard* main_keyboard = [[XeniaMainKeyboard alloc] initWithViewController:self];
  self.mainKeyboard = main_keyboard;
  [main_keyboard release];
  XeniaIOSDocumentImportCoordinator* document_import =
      [[XeniaIOSDocumentImportCoordinator alloc] initWithHost:self];
  self.documentImportCoordinator = document_import;
  [document_import release];
  XeniaIOSZarConversionCoordinator* zar_conversion =
      [[XeniaIOSZarConversionCoordinator alloc] initWithHost:self];
  self.zarConversionCoordinator = zar_conversion;
  [zar_conversion release];
  XeniaIOSTouchLayoutUICoordinator* touch_layout =
      [[XeniaIOSTouchLayoutUICoordinator alloc] initWithHost:self];
  self.touchLayoutCoordinator = touch_layout;
  [touch_layout release];
  XeniaIOSAchievementNotificationPresenter* achievement_notifications =
      [[XeniaIOSAchievementNotificationPresenter alloc] init];
  self.achievementNotificationPresenter = achievement_notifications;
  [achievement_notifications release];
  XeniaIOSStatusToastPresenter* status_toasts = [[XeniaIOSStatusToastPresenter alloc] init];
  self.statusToastPresenter = status_toasts;
  [status_toasts release];
  // The controller lives for the whole app run, so the blocks may hold it unretained.
  __unsafe_unretained XeniaViewController* resource_pressure_owner = self;
  xe_ios_resource_pressure_install(
      ^BOOL {
        return resource_pressure_owner.gameRunning;
      },
      ^(NSString* message) {
        [resource_pressure_owner showStatusToast:message style:XeniaIOSStatusToastStyleWarning];
      });
  __unsafe_unretained XeniaViewController* system_link_owner = self;
  xe_ios_system_link_install(
      ^(NSString* message, XeniaIOSStatusToastStyle style) {
        [system_link_owner showStatusToast:message style:style];
      },
      ^(uint32_t title_id) {
        [system_link_owner presentSystemLinkOffPromptForTitleId:title_id];
      });
  xe_ios_system_link_watch_online(
      ^BOOL {
        return !system_link_owner.gameRunning && system_link_owner.launcherOverlayView &&
               !system_link_owner.launcherOverlayView.hidden;
      },
      ^{
        [system_link_owner.launcherOverlayView reloadGames];
      });
  // The library's Online button: friends, invites, the party, and the games online.
  xe_ios_system_link_set_online_menu(^{
    [system_link_owner presentOnlineSheet];
  });
  // The globe: everyone on XeniOS, as a full page.
  xe_ios_system_link_set_globe_action(^{
    [system_link_owner presentPublicGames];
  });
  [self installLiveSocial];
  // A game played through the profile's account (an invite, a friend's game): the in-game pill
  // reads "Online · <who's in it>" and pops out the Online panel beside the menu, instead of the
  // System Link room.
  xe_ios_system_link_set_live_game(
      ^BOOL {
        return [XeniaLiveSocial shared].runningGameOnline;
      },
      ^NSString* {
        return [[XeniaLiveSocial shared] playersWithYouText];
      },
      ^{
        [system_link_owner.inGameMenuOverlay toggleOnlinePanel];
      });
  // Create the Metal-backed rendering view. The frame is set explicitly via
  // -applyMetalViewLayout in -viewDidLayoutSubviews so the user-chosen
  // window scaling mode (Fit / Stretch / Zoom) and portrait position offset
  // can be applied. autoresizingMask is intentionally NOT set — we manage
  // the frame on every layout pass instead. clipsToBounds keeps the Zoom
  // mode (which may extend the metal view past the parent in one dimension
  // to maintain aspect) from leaking outside our view controller's view.
  self.view.clipsToBounds = YES;
  self.metalView = [[[XeniaMetalView alloc] initWithFrame:self.view.bounds] autorelease];
  self.metalView.contentScaleFactor = [UIScreen mainScreen].scale;
  [self.view addSubview:self.metalView];
  // A Mac window moved to a display of another scale keeps its size in points, so no layout pass
  // follows: the drawable's pixel height is recomputed here.
  [self registerForTraitChanges:@[ UITraitDisplayScale.class ]
                    withHandler:^(XeniaViewController* controller, UITraitCollection* previous) {
                      if (controller.traitCollection.displayScale != previous.displayScale) {
                        [controller applyMetalViewLayout];
                      }
                    }];

  // Above the game, below the touch controls and every menu.
  XeniaShaderCompileIndicator* compile_indicator =
      [[[XeniaShaderCompileIndicator alloc] initWithFrame:self.view.bounds] autorelease];
  compile_indicator.autoresizingMask =
      UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
  self.shaderCompileIndicator = compile_indicator;
  [self.view insertSubview:compile_indicator aboveSubview:self.metalView];
  [self createExternalDisplayStatusView];

  // Create the iOS touch overlay above the Metal view. Hidden by default;
  // visibility is driven by -updateTouchControlsOverlayVisibilityAnimated:.
  touch_runtime_model_ = std::make_unique<xe::hid::touch::IOSTouchRuntimeModel>();
  // Over the game, clear of the touch controls (the fps_overlay setting).
  XeniaFrameRateCounter* frame_rate_counter =
      [[[XeniaFrameRateCounter alloc] initWithPictureView:self.metalView] autorelease];
  self.frameRateCounter = frame_rate_counter;
  __block XeniaViewController* block_self = self;
  // A screen without touch has no use for touch controls.
  if (xe_host_has_touch_screen()) {
    XeniaTouchControlsOverlayView* touch_overlay =
        [[XeniaTouchControlsOverlayView alloc] initWithRuntimeModel:touch_runtime_model_.get()];
    touch_overlay.frame = self.view.bounds;
    touch_overlay.autoresizingMask =
        UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    self.touchControlsOverlay = touch_overlay;
    touch_overlay.glassTargetView = self.metalView;
    frame_rate_counter.controls = touch_overlay;
    self.touchControlsOverlay.pauseHandler = ^{
      [block_self pauseButtonTapped:nil];
    };
    self.touchControlsOverlay.doneEditingHandler = ^{
      [block_self finishTouchLayoutEditMode];
    };
    self.touchControlsOverlay.layoutLibraryHandler = ^{
      [block_self presentTouchLayoutLibrarySheet];
    };
    self.touchControlsOverlay.layoutLibraryLoadHandler = ^(NSString* local_id) {
      [block_self.touchLayoutCoordinator applyLayoutWithLocalID:local_id];
    };
    self.touchControlsOverlay.layoutLibrarySaveCopyHandler = ^{
      [block_self saveCurrentTouchLayoutCopy];
    };
    self.touchControlsOverlay.layoutLibraryRenameHandler = ^{
      [block_self presentRenameTouchLayoutSheet];
    };
    self.touchControlsOverlay.layoutLibraryDeleteHandler = ^{
      [block_self presentDeleteTouchLayoutSheet];
    };
    self.touchControlsOverlay.layoutLibraryImportHandler = ^{
      [block_self importTouchLayoutFromFile];
    };
    self.touchControlsOverlay.layoutLibraryExportHandler = ^{
      [block_self exportCurrentTouchLayout];
    };
    self.touchControlsOverlay.layoutLibraryResetHandler = ^{
      [block_self resetToOfficialTouchLayoutPreset];
    };
    self.touchControlsOverlay.layoutLibraryRenameLayoutHandler = ^(NSString* local_id) {
      [block_self.touchLayoutCoordinator renameLayoutWithLocalID:local_id];
    };
    self.touchControlsOverlay.layoutLibraryDeleteLayoutHandler = ^(NSString* local_id) {
      [block_self.touchLayoutCoordinator deleteLayoutWithLocalID:local_id];
    };
    self.touchControlsOverlay.layoutLibraryExportLayoutHandler = ^(NSString* local_id) {
      [block_self.touchLayoutCoordinator exportLayoutWithLocalID:local_id];
    };
    self.touchControlsOverlay.layoutLibrarySetTitleDefaultHandler = ^(NSString* local_id) {
      [block_self.touchLayoutCoordinator setLayoutDefaultForCurrentTitleWithLocalID:local_id];
    };
    self.touchControlsOverlay.layoutLibrarySetGlobalDefaultHandler = ^(NSString* local_id) {
      [block_self.touchLayoutCoordinator setLayoutDefaultForAllGamesWithLocalID:local_id];
    };
    self.touchControlsOverlay.layoutLibraryFavoriteHandler =
        ^(NSString* local_id, BOOL favorite) {
          [block_self.touchLayoutCoordinator setLayoutFavoriteWithLocalID:local_id
                                                                 favorite:favorite];
        };
    [self.view addSubview:self.touchControlsOverlay];
    [touch_overlay release];
  }

  // Covers the game and its touch controls from a launch until the first frame.
  XeniaLaunchStatusView* launch_status =
      [[[XeniaLaunchStatusView alloc] initWithFrame:self.view.bounds] autorelease];
  launch_status.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
  launch_status.cancelHandler = ^{
    [block_self exitGameTapped:nil];
  };
  self.launchStatusView = launch_status;
  [self.view addSubview:launch_status];

  // Create the launcher overlay UI immediately. When JIT is missing, keep
  // settings/navigation available but gate game launch with status.
  [self setupLauncherOverlay];
  // A Mac's Library window: the title, search and buttons in the toolbar.
  [self.launcherOverlayView installMacToolbarInNavigationItem:self.navigationItem];
  if (xe_host_is_mac()) {
    // Game folders dragged in from Finder are linked where they are, as Add Games… does.
    [self.view addInteraction:[[[UIDropInteraction alloc] initWithDelegate:self] autorelease]];
    // Over a running game the pointer hides after two still seconds, as in a video player.
    [self.view addGestureRecognizer:[[[UIHoverGestureRecognizer alloc]
                                        initWithTarget:self
                                                action:@selector(pointerMoved:)] autorelease]];
  }
  [self setupInGameMenuOverlay];
  UITapGestureRecognizer* tap =
      [[UITapGestureRecognizer alloc] initWithTarget:self
                                              action:@selector(toggleInGameMenuTapped:)];
  tap.numberOfTapsRequired = 1;
  tap.cancelsTouchesInView = NO;
  [self.view addGestureRecognizer:tap];
  if (xe_host_is_mac()) {
    // A right-click over the game opens and closes its menu, as in Xenia Edge. The mouse is the
    // app's, never the game's: a secondary click only reaches this recognizer (no context menu).
    UITapGestureRecognizer* secondary =
        [[[UITapGestureRecognizer alloc] initWithTarget:self
                                                 action:@selector(toggleInGameMenuTapped:)]
            autorelease];
    secondary.buttonMaskRequired = UIEventButtonMaskSecondary;
    secondary.cancelsTouchesInView = NO;
    [self.view addGestureRecognizer:secondary];
  }
  in_game_menu_tap_recognizer_ = tap;
  [tap release];
  [self updateJITStatusIndicator];
  [self updateJITAvailabilityUI];
  [self updateMemoryEntitlementStatusUI];
  [self refreshSignedInProfileUI];
  NSDictionary* cached_compat_data = xe_load_cached_compat_data();
  if (cached_compat_data) {
    [compat_data_ release];
    compat_data_ = [cached_compat_data retain];
  }
  [[NSNotificationCenter defaultCenter] addObserver:self
                                           selector:@selector(onCompatDataDidUpdate:)
                                               name:kXeniaCompatDataDidUpdateNotification
                                             object:nil];
  [[NSNotificationCenter defaultCenter] addObserver:self
                                           selector:@selector(onExternalLibraryDidChange:)
                                               name:kXeniaIOSExternalLibraryDidChangeNotification
                                             object:nil];
  [[NSNotificationCenter defaultCenter] addObserver:self
                                           selector:@selector(onSystemSoftwareDidChange:)
                                               name:XeniaIOSSystemSoftwareDidChangeNotification
                                             object:nil];
  [[NSNotificationCenter defaultCenter] addObserver:self
                                           selector:@selector(onTitleWillStart:)
                                               name:XeniaIOSTitleWillStartNotification
                                             object:nil];
  for (NSNotificationName name in @[
         UITextFieldTextDidBeginEditingNotification, UITextViewTextDidBeginEditingNotification
       ]) {
    [[NSNotificationCenter defaultCenter] addObserver:self
                                             selector:@selector(onTextInputDidBeginEditing:)
                                                 name:name
                                               object:nil];
  }
  for (NSNotificationName name in @[
         UITextFieldTextDidEndEditingNotification, UITextViewTextDidEndEditingNotification
       ]) {
    [[NSNotificationCenter defaultCenter] addObserver:self
                                             selector:@selector(onTextInputDidEndEditing:)
                                                 name:name
                                               object:nil];
  }
  [[NSNotificationCenter defaultCenter] addObserver:self
                                           selector:@selector(onStorageDeleteGameRequest:)
                                               name:XeniaStorageDeleteGameRequestNotification
                                             object:nil];
  [[NSNotificationCenter defaultCenter] addObserver:self
                                           selector:@selector(onStorageDeleteDiscRequest:)
                                               name:XeniaStorageDeleteDiscRequestNotification
                                             object:nil];
  [[NSNotificationCenter defaultCenter] addObserver:self
                                           selector:@selector(onStorageDeleteEntriesRequest:)
                                               name:XeniaStorageDeleteEntriesRequestNotification
                                             object:nil];
  // Show the last scan's result at once (read from disk, no folder walk), then
  // rescan in the background.
  library_saved_read_from_ms_ = xe_ms_since_launch();
  discovered_games_ = xe::ui::LoadCachedIOSGameLibrary();
  xe::ui::DropIOSGamesOfDisconnectedFolders(&discovered_games_);
  [self finishImportedGamesRefresh];
  // Logged with the first scan's result: the log isn't open yet.
  library_saved_shown_ms_ = xe_ms_since_launch();
  library_saved_shown_count_ = discovered_games_.size();
  xe::ui::InstallIOSNetworkFileRecovery();
  xe::ui::StartIOSMainThreadWatchdogForTest();
  [self refreshImportedGamesAsync];

  // Start polling for JIT.
  [self startJITPoll];
  [self startNetworkPathMonitor];
  [self.controllerNavigationCoordinator start];

  // Cold-launch "Open in XeniOS" with auto-StikDebug enabled backgrounds the
  // app right after the URL is dispatched, killing any in-flight modal.
  // Listening for the foreground transition lets us present the install
  // confirm once we're back on screen.
  [[NSNotificationCenter defaultCenter] addObserver:self
                                           selector:@selector(handleAppDidBecomeActive:)
                                               name:UIApplicationDidBecomeActiveNotification
                                             object:nil];
  [[NSNotificationCenter defaultCenter] addObserver:self
                                           selector:@selector(handleAppDidEnterBackground:)
                                               name:UIApplicationDidEnterBackgroundNotification
                                             object:nil];
  [[NSNotificationCenter defaultCenter]
      addObserver:self
         selector:@selector(handleBuiltInJITPairingFileChanged:)
             name:XeniaIOSBuiltInJITPairingFileDidChangeNotification
           object:nil];
  [[NSNotificationCenter defaultCenter] addObserver:self
                                           selector:@selector(handleControllerConnectionChanged:)
                                               name:GCControllerDidConnectNotification
                                             object:nil];
  [[NSNotificationCenter defaultCenter] addObserver:self
                                           selector:@selector(handleControllerConnectionChanged:)
                                               name:GCControllerDidDisconnectNotification
                                             object:nil];
  [[NSNotificationCenter defaultCenter] addObserver:self
                                           selector:@selector(handleExternalDisplayHostChanged:)
                                               name:XeniaExternalDisplayHostDidChangeNotification
                                             object:nil];
  external_display_accessory_registration_ = XeniaExternalDisplayRegisterSceneAccessory(self);
  // A display may have connected before this view loaded.
  [self updateExternalDisplayPresentation];
}

- (void)handleExternalDisplayHostChanged:(NSNotification* __unused)note {
  [self updateExternalDisplayPresentation];
}

- (void)onTextInputDidBeginEditing:(NSNotification* __unused)note {
  text_input_editing_ = YES;
}

// After the run loop turn: moving from one field to the next ends one editing before the next
// begins.
- (void)onTextInputDidEndEditing:(NSNotification* __unused)note {
  text_input_editing_ = NO;
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  dispatch_async(dispatch_get_main_queue(), ^{
    [unsafe_self reclaimFirstResponder];
  });
}

- (void)onExternalLibraryDidChange:(NSNotification* __unused)note {
  [self refreshImportedGamesAsync];
}

- (void)onSystemSoftwareDidChange:(NSNotification* __unused)note {
  [self refreshDashboardTiles];
}

// One Dashboard tile for each installed system software version that has a dashboard, the one
// games use first.
- (void)refreshDashboardTiles {
  NSMutableArray<XeniaIOSDashboardTile*>* tiles = [NSMutableArray array];
  for (const auto& version : xe::ui::ListIOSSystemVersions()) {
    if (!version.has_dashboard) {
      continue;
    }
    XeniaIOSDashboardTile* tile = [[[XeniaIOSDashboardTile alloc] init] autorelease];
    tile.dashboardPath = ToNSString(version.dashboard_path().string());
    tile.version = version.version.empty() ? nil : ToNSString(version.version);
    tile.build = version.build;
    [tiles addObject:tile];
  }
  [self.launcherOverlayView setDashboardTiles:tiles];
}

// |path| is the dashboard of an installed system software version.
- (void)launchDashboardAtPath:(const std::filesystem::path&)path {
  [self launchGameAtPath:path
             displayName:NSLocalizedString(@"Xbox 360 Dashboard", @"main view controller: title")];
}

// The dashboard of the system software games use.
- (void)launchDashboard {
  [self launchDashboardAtPath:xe::ui::IOSInstalledDashboardPath()];
}

// A Dashboard tile of the library starts its system software version's
// dashboard, given by its path. The tile there is before there is system
// software (nil) sets it up.
- (void)openDashboardAtPath:(NSString*)dashboard_path {
  if (dashboard_path.length) {
    const std::filesystem::path path(dashboard_path.fileSystemRepresentation);
    if (xe::ui::IsIOSInstalledDashboardPath(path)) {
      [self launchDashboardAtPath:path];
    } else {
      // Its version was removed since the tiles were made.
      [self refreshDashboardTiles];
    }
    return;
  }
  if (xe::ui::IsIOSDashboardInstalled()) {
    [self launchDashboard];
    return;
  }
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  XeniaDashboardSetupViewController* setup =
      [[[XeniaDashboardSetupViewController alloc] initWithStartHandler:^{
        [unsafe_self launchDashboard];
      }] autorelease];
  [self presentLauncherSheetWithRoot:setup];
}

// The System Software page from Settings, on its own: the Dashboard tile's
// menu opens it.
- (void)openSystemSoftware {
  [self openSystemSoftwareAtOriginalXboxGames:NO];
}

// The same, scrolled to where the Xbox emulator original Xbox games need is installed.
- (void)openSystemSoftwareAtOriginalXboxGames {
  [self openSystemSoftwareAtOriginalXboxGames:YES];
}

- (void)openSystemSoftwareAtOriginalXboxGames:(BOOL)scrolls {
  XeniaSystemSoftwareViewController* page = [[[XeniaSystemSoftwareViewController alloc]
      initWithGameRunning:self.gameRunning] autorelease];
  page.showsDoneButton = YES;
  page.showsOriginalXboxGames = scrolls;
  [self presentLauncherSheetWithRoot:page];
}

- (void)presentLauncherSheetWithRoot:(UIViewController*)root {
  XeniaLandscapeNavigationController* sheet =
      [[[XeniaLandscapeNavigationController alloc] initWithRootViewController:root] autorelease];
  // A page on the wash (rule 2): full screen on iPhone, the page size on iPad. Not a sheet.
  XEConfigureDestinationPresentation(sheet, self.view, CGSizeMake(620.0, 760.0), NO);
  UIViewController* presenter = [self topPresentedControllerForModalPresentation] ?: self;
  [presenter presentViewController:sheet animated:YES completion:nil];
}

// A title the emulator starts itself, like a game the dashboard launches, gets
// what a launch from the library sets up: its touch layout and access to the
// folder it is in and to every linked folder. A game the dashboard starts exits
// back to it.
- (void)onTitleWillStart:(NSNotification*)note {
  NSString* path_ns = note.userInfo[XeniaIOSTitlePathKey];
  if (![path_ns isKindOfClass:[NSString class]] || !path_ns.length) {
    return;
  }
  const std::filesystem::path path([path_ns fileSystemRepresentation]);
  const BOOL starts_dashboard = xe::ui::IsIOSInstalledDashboardPath(path);
  self.inGameMenuOverlay.exitsToDashboard =
      (dashboard_session_ || xe::ui::IsIOSDashboardHome()) && !starts_dashboard;
  self.inGameMenuOverlay.sessionStartDate = [NSDate date];
  active_game_title_id_ = [self titleIDForGamePath:path];
  xe_ios_system_link_set_playing(active_game_title_id_);
  if (launched_accesses_ && path == launched_path_) {
    // Started from the library: its launch already holds the folders.
    [self retainExternalGameAccessesForLaunch:launched_accesses_ replaceExisting:YES];
    [launched_accesses_ release];
    launched_accesses_ = nil;
    launched_path_.clear();
    [self applyTouchLayoutModelForTitleID:active_game_title_id_];
    return;
  }
  // Started by the dashboard. The emulator starts once this returns, so the
  // folders are resolved here; the ones the last scan couldn't reach are skipped.
  NSMutableArray<XeniaIOSExternalLibraryAccess*>* accesses = [NSMutableArray array];
  BOOL matched_external_location = NO;
  if (XeniaIOSExternalLibraryAccess* access = xe::ui::StartIOSExternalLibraryAccessForPath(
          path, &matched_external_location, nil)) {
    [accesses addObject:access];
  }
  // Every linked folder, as at a launch from the library, so a disc swap in a
  // game the dashboard starts can reach the other folders too.
  [accesses addObjectsFromArray:xe::ui::StartIOSExternalLibraryAccessForAllLocations()];
  [self appendLinkedContentAccessesForTitleID:active_game_title_id_
                                     accesses:accesses
                                 errorMessage:nil];
  [self retainExternalGameAccessesForLaunch:accesses replaceExisting:YES];
  [self applyTouchLayoutModelForTitleID:active_game_title_id_];
}

- (void)handleBuiltInJITPairingFileChanged:(NSNotification* __unused)note {
  [self.launcherOverlayView setJITTurnsOnInApp:[XeniaIOSBuiltInJIT isReadyToUse]];
  [self updateJITStatusIndicator];
}

- (void)handleAppDidBecomeActive:(NSNotification* __unused)note {
  [XeniaIOSBuiltInJIT adoptPlacedPairingFile];
  [self updateMemoryEntitlementStatusUI];
  // A trip to the background can cost the built-in helper its connection to the device; attach
  // again before a game is picked. Each return gets a new try, whatever failed before it.
  reattached_built_in_jit_ = NO;
  automatic_jit_failed_ = NO;
  if (!self.gameRunning) {
    [self noteJITTurnedOff];
    if (tried_built_in_jit_at_launch_ && !XeJITUsable() &&
        [self shouldTryBuiltInJITAutomatically]) {
      [self requestBuiltInJITForPendingLaunchPath:nullptr automatic:YES];
    }
  }
  if (!self.jitAcquired && !self.jitPollTimer) {
    [self startJITPoll];
  }
  // Only after a trip to the background (the Files app, say) can the folders have changed; a
  // pulled-down Control Center or a system alert also ends here. A Mac's window comes back to
  // the front without going to the background.
  if (!self.gameRunning && self.launcherOverlayView.hidden == NO &&
      library_left_since_scan_) {
    [self refreshImportedGamesAsync];
  }
  [self presentPendingTouchLayoutInstallIfReady];
}

// A scan doesn't go on while the library isn't on screen: on a network folder it would hold the
// connection for nothing. The return scans again (handleAppDidBecomeActive).
- (void)handleAppDidEnterBackground:(NSNotification* __unused)note {
  // The app may end in the background without another call.
  if (touch_layout_edit_mode_active_) {
    [self.touchLayoutCoordinator saveCurrentLayoutForTitleID:active_game_title_id_];
  }
  library_left_since_scan_ = YES;
  [self stopFillingLibraryNames];
  if (library_scan_stop_ && !*library_scan_stop_) {
    XELOGI("iOS library: stopping the scan, the app went to the background");
    *library_scan_stop_ = true;
  }
}

- (void)handleControllerConnectionChanged:(NSNotification*)note {
  [self.controllerNavigationCoordinator refreshLauncherFocus];
  [self.controllerNavigationCoordinator refreshInGameFocus];
  [self updateTouchControlsOverlayVisibilityAnimated:YES];
  // Losing the last controller mid-game opens the menu and pauses the game, instead of leaving
  // the player under fire (the menu blocks input but doesn't pause). Closing the menu resumes it.
  // Also with a keyboard attached: the player may have had only the controller in hand.
  if ([note.name isEqualToString:GCControllerDidDisconnectNotification] && self.gameRunning &&
      self.launcherOverlayView.hidden && ![self hasConnectedGameplayController]) {
    const BOOL menu_was_hidden = self.inGameMenuOverlay.hidden;
    [self showInGameMenuOverlayAnimated:YES];
    if (menu_was_hidden) {
      [self setEmulationPausedByUser:YES];
    }
  }
}

// The controller takes key presses and menu commands, so it is the first responder whenever no
// text field is editing. Its menu validation (canPerformAction:withSender:, validateCommand:)
// lives in ios_main_menu.mm: don't define either here.
- (BOOL)canBecomeFirstResponder {
  return YES;
}

// Whatever took first responder in this window (a text field, the touch layout editor) leaves
// none when it lets go: the controller takes it back, so keys and the menu bar keep working.
// Sheets are UIKit's: closing one gives first responder back to what had it.
- (void)reclaimFirstResponder {
  if (!self.view.window || self.presentedViewController || text_input_editing_ ||
      self.isFirstResponder) {
    return;
  }
  [self becomeFirstResponder];
}

// While a text field edits, the keys it doesn't use (arrows past its ends, Return) are its, not
// the library's or the game's.
- (void)pressesBegan:(NSSet<UIPress*>*)presses withEvent:(UIPressesEvent*)event {
  NSSet<UIPress*>* unused =
      text_input_editing_ ? presses : [self.mainKeyboard pressesBegan:presses];
  if (unused.count) {
    [super pressesBegan:unused withEvent:event];
  }
}

- (void)pressesEnded:(NSSet<UIPress*>*)presses withEvent:(UIPressesEvent*)event {
  NSSet<UIPress*>* unused = [self.mainKeyboard pressesEnded:presses];
  if (unused.count) {
    [super pressesEnded:unused withEvent:event];
  }
}

// A cancelled press is over too: the key comes up where it went down.
- (void)pressesCancelled:(NSSet<UIPress*>*)presses withEvent:(UIPressesEvent*)event {
  NSSet<UIPress*>* unused = [self.mainKeyboard pressesEnded:presses];
  if (unused.count) {
    [super pressesCancelled:unused withEvent:event];
  }
}

- (void)viewDidAppear:(BOOL)animated {
  [super viewDidAppear:animated];
  [self reclaimFirstResponder];
  xe_request_current_orientation(self);
  if ([self presentOnlineFeaturesNoticeIfNeeded]) {
    return;
  }
  [self runAppearanceTasks];
}

- (void)runAppearanceTasks {
  if ([self presentConfigRecoveryIfNeeded]) {
    return;
  }
  [self startHomeDashboardIfNeeded];
  [self startCompatFetchIfNeeded];
  [self startUpdateCheckIfNeeded];
  [self presentPendingTouchLayoutInstallIfReady];
  [self.zarConversionCoordinator checkPendingConversionOnLaunch];
  xe_ios_offer_previous_session_report_if_needed(self);
  [self runLiveAccountTasks];
  XeniaGpuLabOpenFromLaunch(self);
  [self turnOnBuiltInJITAtLaunchIfPaired];
  if (dashboard_setup_pending_) {
    dashboard_setup_pending_ = NO;
    [self openDashboardAtPath:nil];
  }
}

- (BOOL)shouldTryBuiltInJITAutomatically {
  return xe::ui::TryIOSJITAutomatically(
      [XeniaIOSBuiltInJIT isReadyToUse],
      GetUserDefaultBool(kXeniaAutoBuiltInJITPreferenceKey, true),
      self.appContext && self.appContext->interpreter_requested(),
      automatic_jit_failed_ || xe::cpu::backend::IOSJitMemory::MappingRefused(), on_cellular_only_);
}

- (void)turnOnBuiltInJITAtLaunchIfPaired {
  if (tried_built_in_jit_at_launch_ || ![self shouldTryBuiltInJITAutomatically]) {
    return;
  }
  tried_built_in_jit_at_launch_ = YES;
  if (self.jitAcquired || XeJITUsable()) {
    return;
  }
  XELOGI("iOS: paired for built-in JIT; turning JIT on at launch");
  [self requestBuiltInJITForPendingLaunchPath:nullptr automatic:YES];
}

- (void)startNetworkPathMonitor {
  if (network_path_monitor_) {
    return;
  }
  network_path_monitor_ = nw_path_monitor_create();
  nw_path_monitor_set_queue(network_path_monitor_, dispatch_get_main_queue());
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  nw_path_monitor_set_update_handler(network_path_monitor_, ^(nw_path_t path) {
    const bool cellular_only = nw_path_get_status(path) == nw_path_status_satisfied &&
                               nw_path_uses_interface_type(path, nw_interface_type_cellular) &&
                               !nw_path_uses_interface_type(path, nw_interface_type_wifi) &&
                               !nw_path_uses_interface_type(path, nw_interface_type_wired);
    [unsafe_self networkPathChangedToCellularOnly:cellular_only];
  });
  nw_path_monitor_start(network_path_monitor_);
}

- (void)networkPathChangedToCellularOnly:(BOOL)cellular_only {
  if (on_cellular_only_ != cellular_only) {
    XELOGI("iOS: network is {}", cellular_only ? "cellular only" : "not cellular only");
  }
  on_cellular_only_ = cellular_only;
  if (cellular_only || !built_in_jit_waits_off_cellular_) {
    return;
  }
  // Wi-Fi or Airplane Mode is on now: carry on with what was waiting.
  built_in_jit_waits_off_cellular_ = NO;
  if (off_cellular_alert_) {
    UIAlertController* alert = off_cellular_alert_;
    off_cellular_alert_ = nil;
    [alert.presentingViewController dismissViewControllerAnimated:YES completion:nil];
    [alert release];
  }
  [self requestBuiltInJITForPendingLaunchPath:nullptr];
}

// Built-in JIT can't attach over cellular data. Asks for Wi-Fi or Airplane Mode and goes on by
// itself once either is on. Returns NO when the device isn't on cellular only.
- (BOOL)waitOffCellularForBuiltInJIT {
  if (!on_cellular_only_) {
    return NO;
  }
  built_in_jit_waits_off_cellular_ = YES;
  if (off_cellular_alert_) {
    return YES;
  }
  XELOGI("iOS: built-in JIT waits for Wi-Fi or Airplane Mode (cellular only)");
  UIAlertController* alert = [UIAlertController
      alertControllerWithTitle:NSLocalizedString(@"Turn On Wi-Fi or Airplane Mode",
                                                 @"Alert title: JIT can't turn on over cellular")
                       message:NSLocalizedString(
                                   @"JIT can't turn on over cellular data. Connect to Wi-Fi or "
                                   @"turn on Airplane Mode, and XeniOS turns JIT on right away.\n\n"
                                   @"Once JIT is on, you can turn cellular data back on.",
                                   @"Alert message: switch off cellular so built-in JIT can attach")
                preferredStyle:UIAlertControllerStyleAlert];
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  [alert addAction:[UIAlertAction actionWithTitle:NSLocalizedString(@"Cancel", @"Button")
                                            style:UIAlertActionStyleCancel
                                          handler:^(__unused UIAlertAction* action) {
                                            [unsafe_self cancelWaitingOffCellular];
                                          }]];
  off_cellular_alert_ = [alert retain];
  UIViewController* presenter = self;
  while (presenter.presentedViewController && !presenter.presentedViewController.isBeingDismissed) {
    presenter = presenter.presentedViewController;
  }
  [presenter presentViewController:alert animated:YES completion:nil];
  return YES;
}

- (void)cancelWaitingOffCellular {
  explicit_jit_request_ = NO;
  built_in_jit_waits_off_cellular_ = NO;
  [off_cellular_alert_ release];
  off_cellular_alert_ = nil;
  pending_external_launch_path_.clear();
  ClearPendingExternalLaunchPathPreference();
}

// The settings file didn't parse at launch (config::SetupConfig kept it, loaded the backup or
// the defaults, and wrote nothing). Asks which to keep; each choice writes a valid config.
// Returns YES if the alert was presented (the remaining appearance tasks run afterwards).
- (BOOL)presentConfigRecoveryIfNeeded {
  const config::ConfigLoadProblem* problem = config::GetConfigLoadProblem();
  if (!problem || !self.view.window || self.presentedViewController) {
    return NO;
  }
  // Short enough to fit without scrolling: the parser's own description, then what XeniOS did.
  // (The file names are in the log.)
  NSString* error_text = [NSString stringWithUTF8String:problem->error.c_str()] ?: @"";
  NSMutableString* message = [NSMutableString string];
  if (problem->line) {
    [message appendFormat:@"Line %u: %@", problem->line, error_text];
  } else if (error_text.length) {
    [message appendString:[[error_text substringToIndex:1].uppercaseString
                              stringByAppendingString:[error_text substringFromIndex:1]]];
  }
  [message appendString:@"."];
  [message appendString:problem->backup_available
                            ? NSLocalizedString(@"\n\nXeniOS is using your last working settings.",
                                                @"Config recovery alert: backup loaded")
                            : NSLocalizedString(@"\n\nXeniOS is using default settings.",
                                                @"Config recovery alert: defaults loaded")];
  if (!problem->kept_copy.empty()) {
    [message appendString:NSLocalizedString(@" A copy of the broken file was kept.",
                                            @"Config recovery alert: broken file kept")];
  }
  UIAlertController* alert = [UIAlertController
      alertControllerWithTitle:NSLocalizedString(@"Your settings file couldn't be read",
                                                 @"Config recovery alert title")
                       message:message
                preferredStyle:UIAlertControllerStyleAlert];
  // Words wrap whole (no hyphenation), and Dynamic Type stops at the size where the title, the
  // text and both buttons still fit an iPhone without scrolling.
  // The fonts below are set by hand, so apply the same cap to them.
  UIContentSizeCategory category = self.traitCollection.preferredContentSizeCategory;
  if (UIContentSizeCategoryCompareToCategory(category, UIContentSizeCategoryAccessibilityMedium) ==
      NSOrderedDescending) {
    category = UIContentSizeCategoryAccessibilityMedium;
  }
  UITraitCollection* capped_traits =
      [UITraitCollection traitCollectionWithPreferredContentSizeCategory:category];
  NSMutableParagraphStyle* title_style = [[[NSMutableParagraphStyle alloc] init] autorelease];
  title_style.alignment = NSTextAlignmentCenter;
  title_style.hyphenationFactor = 0;
  title_style.lineBreakMode = NSLineBreakByWordWrapping;
  NSMutableParagraphStyle* body_style = [[title_style mutableCopy] autorelease];
  // attributedTitle and attributedMessage are not public API. If a later iOS drops them, keep
  // the plain title and message rather than throw on the launch meant to recover.
  @try {
    [alert setValue:[[[NSAttributedString alloc]
                        initWithString:[alert.title stringByReplacingOccurrencesOfString:@"be read"
                                                                        withString:@"be\u00a0read"]
                            attributes:@{
                              NSParagraphStyleAttributeName : title_style,
                              NSFontAttributeName :
                                  [UIFont preferredFontForTextStyle:UIFontTextStyleHeadline
                                      compatibleWithTraitCollection:capped_traits],
                            }] autorelease]
             forKey:@"attributedTitle"];
    [alert setValue:[[[NSAttributedString alloc]
                        initWithString:message
                            attributes:@{
                              NSParagraphStyleAttributeName : body_style,
                              NSFontAttributeName :
                                  [UIFont preferredFontForTextStyle:UIFontTextStyleFootnote
                                      compatibleWithTraitCollection:capped_traits],
                              NSForegroundColorAttributeName : UIColor.secondaryLabelColor,
                            }] autorelease]
             forKey:@"attributedMessage"];
  } @catch (NSException* exception) {
    XELOGW("Config recovery alert: styled text unavailable ({})",
           exception.reason ? [exception.reason UTF8String] : "unknown");
  }
  alert.view.maximumContentSizeCategory = UIContentSizeCategoryAccessibilityMedium;
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  void (^done)(void) = ^{
    // The alert doesn't bring this view back, so run what it held up.
    [unsafe_self runAppearanceTasks];
  };
  if (problem->backup_available) {
    [alert addAction:[UIAlertAction
                         actionWithTitle:NSLocalizedString(@"Restore Backup",
                                                           @"Config recovery button: use the backup")
                                   style:UIAlertActionStyleDefault
                                 handler:^(UIAlertAction* __unused action) {
                                   if (!config::RestoreConfigBackup()) {
                                     config::ResetConfigToDefaults();
                                   }
                                   done();
                                 }]];
  }
  [alert addAction:[UIAlertAction
                       actionWithTitle:NSLocalizedString(@"Reset to Defaults",
                                                         @"Config recovery button: use the defaults")
                                 style:problem->backup_available ? UIAlertActionStyleDestructive
                                                                 : UIAlertActionStyleDefault
                               handler:^(UIAlertAction* __unused action) {
                                 config::ResetConfigToDefaults();
                                 done();
                               }]];
  alert.preferredAction = alert.actions.firstObject;
  [self presentViewController:alert
                     animated:YES
                   completion:^{
                     [XeniaViewController cueHiddenTextInAlert:alert];
                   }];
  return YES;
}

// If an alert's text still overflows (a small screen, a long parse error), the text scrolls:
// fade the bottom edge and flash the scroll indicators so a cut line never looks like clipping.
+ (void)cueHiddenTextInAlert:(UIAlertController*)alert {
  NSMutableArray<UIView*>* queue = [NSMutableArray arrayWithObject:alert.view];
  while (queue.count) {
    UIView* view = queue.firstObject;
    [queue removeObjectAtIndex:0];
    [queue addObjectsFromArray:view.subviews];
    UIScrollView* scroll = [view isKindOfClass:[UIScrollView class]] ? (UIScrollView*)view : nil;
    if (!scroll || scroll.contentSize.height <= scroll.bounds.size.height + 1) {
      continue;
    }
    CAGradientLayer* fade = [CAGradientLayer layer];
    fade.frame = scroll.bounds;
    fade.colors = @[ (id)UIColor.blackColor.CGColor, (id)UIColor.blackColor.CGColor,
                     (id)UIColor.clearColor.CGColor ];
    const CGFloat height = MAX(scroll.bounds.size.height, 1);
    fade.locations = @[ @0, @(MAX(0, 1 - 28 / height)), @1 ];
    scroll.layer.mask = fade;
    scroll.showsVerticalScrollIndicator = YES;
    [scroll flashScrollIndicators];
  }
}

// Sign-ins another device is waiting on, and "pick a new gamertag" for a flagged account.
- (void)runLiveAccountTasks {
  if (!xe_ios_live_account_ui_enabled()) {
    return;
  }
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  xe_ios_observe_incoming_approvals(^UIViewController* {
    return unsafe_self;
  });
  xe_ios_present_incoming_approval_if_any(self);
  xe_ios_present_flagged_rename_if_needed(self);
}

// Once, before the first launch fetches anything: what goes over the network and that
// reports are public. Then, in a build that can send diagnostics and with Online Features
// on, the Share Diagnostics question on a sheet of its own; an install from before
// diagnostics were opt-in is asked that once too. The appearance tasks run when both are
// done.
- (BOOL)presentOnlineFeaturesNoticeIfNeeded {
  const BOOL first_launch = xe_ios_online_features_notice_pending();
  if (!first_launch && !xe_ios_diagnostics_question_pending()) {
    return NO;
  }
  if (online_features_notice_presented_) {
    return YES;
  }
  // Only when nothing else is presented from the root: an alert shown over another one is
  // dismissed with it and would never be answered. Alerts don't trigger viewDidAppear, so
  // retry until the screen is free.
  if (self.presentedViewController || !self.view.window) {
    online_features_notice_presented_ = YES;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.5 * NSEC_PER_SEC)),
                   dispatch_get_main_queue(), ^{
                     online_features_notice_presented_ = NO;
                     if (![self presentOnlineFeaturesNoticeIfNeeded]) {
                       [self runAppearanceTasks];
                     }
                   });
    return YES;
  }
  online_features_notice_presented_ = YES;
  UIViewController* presenter = [self topPresentedControllerForModalPresentation] ?: self;
  if (!first_launch) {
    [presenter presentViewController:xe_ios_diagnostics_make_question_controller(^{
                 online_features_notice_presented_ = NO;
                 [self runAppearanceTasks];
               })
                            animated:YES
                          completion:nil];
    return YES;
  }
  UIAlertController* alert = [UIAlertController
      alertControllerWithTitle:NSLocalizedString(@"Online Features",
                                                 @"Alert title: first-run online features notice")
                       message:NSLocalizedString(
                                   @"XeniOS checks for updates, downloads compatibility "
                                   @"information and cover art, and links System Link games "
                                   @"with other players over the internet, who can see your IP "
                                   @"address and a profile ID. Compatibility reports you submit "
                                   @"are public.\n\nYou can change this in Settings > Privacy.",
                                   @"Alert message: first-run online features notice")
                preferredStyle:UIAlertControllerStyleAlert];
  void (^answer)(BOOL) = ^(BOOL online) {
    xe_ios_set_online_features_enabled(online);
    xe_ios_set_online_features_notice_answered();
    xe_ios_diagnostics_settings_changed();
    // Next, with Online Features on, the Share Diagnostics question.
    online_features_notice_presented_ = NO;
    if (![self presentOnlineFeaturesNoticeIfNeeded]) {
      [self runAppearanceTasks];
    }
  };
  [alert addAction:[UIAlertAction
                       actionWithTitle:NSLocalizedString(@"Turn Off",
                                                         @"Alert button: disables online features")
                                 style:UIAlertActionStyleDefault
                               handler:^(__unused UIAlertAction* action) {
                                 answer(NO);
                               }]];
  UIAlertAction* keep_on = [UIAlertAction
      actionWithTitle:NSLocalizedString(@"Continue", @"Alert button: keeps online features on")
                style:UIAlertActionStyleDefault
              handler:^(__unused UIAlertAction* action) {
                answer(YES);
              }];
  [alert addAction:keep_on];
  alert.preferredAction = keep_on;
  [presenter presentViewController:alert animated:YES completion:nil];
  return YES;
}

- (void)startUpdateCheckIfNeeded {
  if (update_check_started_) {
    return;
  }
  if (!xe_ios_online_features_enabled()) {
    return;
  }
  update_check_started_ = YES;
  // Throttled to once per day inside xe_check_for_update. The block retains self
  // for the duration of the request.
  xe_check_for_update(NO, ^(XeniaUpdateInfo* info) {
    if (!info || info.status != XeniaUpdateStatusUpdateAvailable) {
      return;
    }
    if (!info.latestVersionString.length && info.latestBuild <= 0) {
      return;
    }
    // Notify at most once per newer build so we don't nag every launch.
    NSUserDefaults* defaults = [NSUserDefaults standardUserDefaults];
    long long notified_build = (long long)[defaults integerForKey:@"XeniaUpdateLastNotifiedBuild"];
    if (info.latestBuild > 0 && notified_build == info.latestBuild) {
      return;
    }
    [defaults setInteger:(NSInteger)info.latestBuild forKey:@"XeniaUpdateLastNotifiedBuild"];
    [self presentUpdateAvailableNotificationForInfo:info];
  });
}

- (void)presentUpdateAvailableNotificationForInfo:(XeniaUpdateInfo*)info {
  NSString* latest =
      info.latestVersionText.length
          ? info.latestVersionText
          : NSLocalizedString(@"a new version", @"Fallback version text in the update notice");
  UIViewController* presenter = [self topPresentedControllerForModalPresentation] ?: self;
  // Avoid stacking on a launch-time alert (JIT/entitlement prompts); fall back
  // to a toast and let Settings › About carry the actionable link.
  if ([presenter isKindOfClass:[UIAlertController class]]) {
    [self
        showStatusToast:[NSString
                            stringWithFormat:NSLocalizedString(
                                                 @"Update available: %@",
                                                 @"Toast: an update is available; %@ is a version"),
                                             latest]
                  style:XeniaIOSStatusToastStyleInfo];
    return;
  }

  UIAlertController* alert = [UIAlertController
      alertControllerWithTitle:NSLocalizedString(@"Update Available",
                                                 @"Alert title: update available")
                       message:[NSString
                                   stringWithFormat:
                                       NSLocalizedString(
                                           @"XeniOS %1$@ is available. You're on %2$@.",
                                           @"Alert message: update available; %1$@ is the new "
                                           @"version, %2$@ the current one"),
                                       latest,
                                       info.currentVersionText
                                           ?: NSLocalizedString(@"this build",
                                                                @"Fallback for the current version "
                                                                @"text in the update notice")]
                preferredStyle:UIAlertControllerStyleAlert];
  NSURL* download_target = [NSURL URLWithString:info.downloadURLString ?: @""];
  if (!xe_ios_is_trusted_release_url(download_target)) {
    download_target = [NSURL URLWithString:@"https://xenios.jp/downloads"];
  }
  [alert addAction:[UIAlertAction
                       actionWithTitle:NSLocalizedString(@"Download",
                                                         @"Alert button: opens the download page")
                                 style:UIAlertActionStyleDefault
                               handler:^(__unused UIAlertAction* action) {
                                 [[UIApplication sharedApplication] openURL:download_target
                                                                    options:@{}
                                                          completionHandler:nil];
                               }]];
  [alert addAction:[UIAlertAction
                       actionWithTitle:NSLocalizedString(
                                           @"Later", @"Alert button: dismisses the update notice")
                                 style:UIAlertActionStyleCancel
                               handler:nil]];
  [presenter presentViewController:alert animated:YES completion:nil];
}

- (void)startCompatFetchIfNeeded {
  if (compat_fetch_started_) {
    return;
  }
  // Online features off: the cached list still loads, and turning them on later starts the
  // fetch on the next appearance.
  if (xe_ios_online_features_enabled()) {
    compat_fetch_started_ = YES;
  }
  xe_fetch_compat_data(^(NSDictionary* data) {
    if (!data) {
      return;
    }
    if (self->compat_data_ && [self->compat_data_ isEqualToDictionary:data]) {
      return;
    }
    std::filesystem::path focused_path;
    const NSInteger focused_game_index = [self.launcherOverlayView
        gameIndexForItem:self.controllerNavigationCoordinator.focusedGameIndex];
    const BOOL has_focused_path =
        focused_game_index >= 0 &&
        focused_game_index < static_cast<NSInteger>(self->discovered_games_.size());
    if (has_focused_path) {
      focused_path = self->discovered_games_[static_cast<size_t>(focused_game_index)].path;
    }
    [self->compat_data_ release];
    self->compat_data_ = [data retain];
    [self applyCompatDataToDiscoveredGames];
    SortDiscoveredGames(&self->discovered_games_);
    // The grid's order comes from the launcher (search and sort), so find the item after it
    // has the new games.
    [self refreshLauncherGameSnapshots];
    if (has_focused_path) {
      auto focused_it = std::find_if(
          self->discovered_games_.begin(), self->discovered_games_.end(),
          [&focused_path](const IOSDiscoveredGame& game) { return game.path == focused_path; });
      const NSInteger item =
          focused_it == self->discovered_games_.end()
              ? -1
              : [self.launcherOverlayView
                    itemForGameIndex:std::distance(self->discovered_games_.begin(), focused_it)];
      if (item >= 0) {
        [self.controllerNavigationCoordinator setFocusedGameIndex:item scroll:NO];
      }
    }
    [self.controllerNavigationCoordinator refreshLauncherFocus];
  });
}

- (void)onCompatDataDidUpdate:(NSNotification*)__unused notification {
  NSDictionary* cached_compat_data = xe_load_cached_compat_data();
  if (!cached_compat_data) {
    return;
  }
  std::filesystem::path focused_path;
  const NSInteger focused_game_index = [self.launcherOverlayView
      gameIndexForItem:self.controllerNavigationCoordinator.focusedGameIndex];
  const BOOL has_focused_path =
      focused_game_index >= 0 &&
      focused_game_index < static_cast<NSInteger>(discovered_games_.size());
  if (has_focused_path) {
    focused_path = discovered_games_[static_cast<size_t>(focused_game_index)].path;
  }
  [compat_data_ release];
  compat_data_ = [cached_compat_data retain];
  [self applyCompatDataToDiscoveredGames];
  SortDiscoveredGames(&discovered_games_);
  [self refreshLauncherGameSnapshots];
  if (has_focused_path) {
    auto focused_it = std::find_if(
        discovered_games_.begin(), discovered_games_.end(),
        [&focused_path](const IOSDiscoveredGame& game) { return game.path == focused_path; });
    const NSInteger item =
        focused_it == discovered_games_.end()
            ? -1
            : [self.launcherOverlayView
                  itemForGameIndex:std::distance(discovered_games_.begin(), focused_it)];
    if (item >= 0) {
      [self.controllerNavigationCoordinator setFocusedGameIndex:item scroll:NO];
    }
  }
  [self.controllerNavigationCoordinator refreshLauncherFocus];
}

#pragma mark - Controller navigation host

- (BOOL)controllerNavigationLauncherVisible {
  return self.launcherOverlayView && !self.launcherOverlayView.hidden;
}

- (BOOL)controllerNavigationLauncherActionsEnabled {
  return self.launcherOverlayView.actionsEnabled;
}

- (NSInteger)controllerNavigationGameCount {
  return [self.launcherOverlayView libraryItemCount];
}

- (NSInteger)controllerNavigationLauncherColumnCount {
  return [self.launcherOverlayView columnCount];
}

- (NSInteger)controllerNavigationLauncherPageStep {
  return [self.launcherOverlayView pageStep];
}

- (BOOL)controllerNavigationGameRunning {
  return self.gameRunning;
}

- (BOOL)controllerNavigationInGameMenuVisible {
  return self.inGameMenuOverlay && !self.inGameMenuOverlay.hidden;
}

- (NSArray<NSDictionary*>*)controllerNavigationInGameMenuFocusItems {
  return [self.inGameMenuOverlay focusItems];
}

- (BOOL)controllerNavigationDisplayPageVisible {
  return self.inGameMenuOverlay && self.inGameMenuOverlay.controllerPageActive;
}

- (void)controllerNavigationDisplayPageInput:(XeniaIOSDisplayPageInput)input {
  [self.inGameMenuOverlay handleControllerPageInput:input];
}

- (BOOL)controllerNavigationInGameMenuActionEnabled:(XeniaIOSInGameMenuAction)action {
  return [self.inGameMenuOverlay isActionEnabled:action];
}

- (UIViewController*)controllerNavigationPresentedController {
  // The top of the stack: an alert or sheet over a sheet takes the controller, not the one under
  // it. One on its way out is skipped.
  UIViewController* top = nil;
  for (UIViewController* presented = self.presentedViewController; presented;
       presented = presented.presentedViewController) {
    if (presented.isBeingDismissed) {
      break;
    }
    top = presented;
  }
  return top;
}

- (UIViewController*)controllerNavigationGameDetailController {
  return self.launcherOverlayView.showsGameDetail ? in_place_actions_controller_ : nil;
}

- (UIViewController*)controllerNavigationLibraryInspectorController {
  XeniaIOSLauncherOverlayView* library = self.launcherOverlayView;
  return library.inspectorShown && !library.hidden ? mac_inspector_controller_ : nil;
}

- (void)controllerNavigationSwitchInspectorTab:(NSInteger)delta {
  XeniaIOSLauncherOverlayView* library = self.launcherOverlayView;
  if (!library.inspectorShown) {
    return;
  }
  const NSInteger count = XeniaLibraryInspectorTabCount;
  [library selectInspectorTab:((library.inspectorTab + delta) % count + count) % count];
}

- (void)controllerNavigationCloseGameDetail {
  [self.launcherOverlayView hideGameDetailAnimated:YES];
}

- (void)controllerNavigationPlayGameDetail {
  XeniaIOSGameActionsViewController* page = in_place_actions_controller_;
  if (page.actionHandler) {
    page.actionHandler(XeniaIOSGameActionPlay);
  }
}

- (BOOL)controllerNavigationHasConnectedController {
  return [self hasConnectedGameplayController];
}

- (BOOL)controllerNavigationWindowInFront {
  return self.view.window.windowScene.activationState == UISceneActivationStateForegroundActive;
}

- (BOOL)controllerNavigationReadEmulatorControllerState:(xe::hid::X_INPUT_STATE*)outState {
  if (!self.appContext || !outState) {
    return NO;
  }
  for (uint32_t user_index = 0; user_index < xe::XUserMaxUserCount; ++user_index) {
    if (self.appContext->GetControllerState(user_index, outState)) {
      return YES;
    }
  }
  return NO;
}

- (void)controllerNavigationApplyFocusedGameIndex:(NSInteger)index scroll:(BOOL)scroll {
  [self.launcherOverlayView setFocusedGameIndex:index scroll:scroll];
}

- (void)controllerNavigationApplyLauncherFocusEnabled:(BOOL)enabled
                                          focusTarget:(XeniaIOSLauncherFocusTarget)target {
  [self.launcherOverlayView setControllerNavigationEnabled:enabled focusTarget:target];
}

- (BOOL)controllerNavigationLauncherShowsHero {
  return self.launcherOverlayView.controllerShowsHero;
}

- (BOOL)controllerNavigationLauncherShowsSearch {
  return self.launcherOverlayView.controllerShowsSearch;
}

- (BOOL)controllerNavigationLauncherSideLayout {
  return self.launcherOverlayView.controllerSideLayout;
}

- (BOOL)controllerNavigationLauncherSearchEditing {
  return self.launcherOverlayView.controllerSearchEditing;
}

- (void)controllerNavigationEndLauncherSearch {
  [self.launcherOverlayView endControllerSearch];
}

- (NSUInteger)controllerNavigationGameDetailButtonCount {
  return self.launcherOverlayView.controllerDetailButtonCount;
}

- (void)controllerNavigationApplyGameDetailButtonFocus:(NSUInteger)index {
  [self.launcherOverlayView setControllerDetailButtonFocus:index];
}

- (void)controllerNavigationActivateGameDetailButton:(NSUInteger)index {
  UIAlertController* sheet = [self.launcherOverlayView activateControllerDetailButton:index];
  if (sheet && !self.presentedViewController) {
    [self presentViewController:sheet animated:YES completion:nil];
  }
}

- (void)controllerNavigationActivateLauncherTarget:(XeniaIOSLauncherFocusTarget)target {
  UIAlertController* sheet = [self.launcherOverlayView activateControllerFocusTarget:target];
  if (sheet && !self.presentedViewController) {
    [self presentViewController:sheet animated:YES completion:nil];
  }
}

- (void)controllerNavigationApplyInGameMenuFocusEnabled:(BOOL)enabled
                                          focusedAction:(XeniaIOSInGameMenuAction)focusedAction {
  [self.inGameMenuOverlay setControllerNavigationEnabled:enabled focusedAction:focusedAction];
}

- (void)controllerNavigationOpenSettings {
  [self openSettingsTapped:nil];
}

- (void)controllerNavigationOpenProfile {
  [self openProfileTapped:nil];
}

- (void)controllerNavigationImportGame {
  [self openGameTapped:nil];
}

- (void)controllerNavigationManageGameAtIndex:(NSInteger)index {
  if ([self.launcherOverlayView isDashboardItem:index]) {
    [self openSystemSoftware];
    return;
  }
  index = [self.launcherOverlayView gameIndexForItem:index];
  if (index < 0 || index >= static_cast<NSInteger>(discovered_games_.size())) {
    return;
  }
  [self presentGameActionsSheetForIndex:static_cast<size_t>(index)];
}

- (void)controllerNavigationLaunchGameAtIndex:(NSInteger)index {
  if ([self.launcherOverlayView isDashboardItem:index]) {
    [self openDashboardAtPath:[self.launcherOverlayView dashboardPathForItem:index]];
    return;
  }
  index = [self.launcherOverlayView gameIndexForItem:index];
  if (index < 0 || index >= static_cast<NSInteger>(discovered_games_.size())) {
    return;
  }
  const IOSDiscoveredGame& game = discovered_games_[static_cast<size_t>(index)];
  [self launchGameAtPath:game.path displayName:ToNSString(game.title)];
}

- (void)controllerNavigationShowInGameMenu {
  [self showInGameMenuOverlayAnimated:YES];
}

- (void)controllerNavigationHideInGameMenu {
  [self hideInGameMenuOverlay];
}

- (void)controllerNavigationPerformInGameMenuAction:(XeniaIOSInGameMenuAction)action {
  [self.inGameMenuOverlay performControllerAction:action];
}

// ---------------------------------------------------------------------------
// JIT polling -- starts responsive, then backs off to avoid burning battery
// forever when StikDebug / JIT is unavailable.
// ---------------------------------------------------------------------------
// Where the JIT tool prepares the code region, it does so when the first game starts and must
// still be attached then. CS_DEBUGGED stays set after it detaches, which
// xe_check_jit_available can't tell apart.
// The launch screen's note for a game at |path|: a game read from a network folder loads more
// slowly than one on the device.
static NSString* XeniaLaunchNoteForGamePath(const std::filesystem::path& path,
                                             bool use_interpreter) {
  if (use_interpreter) {
    return NSLocalizedString(@"Using the interpreter. Games run more slowly without JIT.",
                             @"Launch screen note for PowerPC interpreter mode");
  }
  if (path.empty() || !xe::ui::IsIOSNetworkSharePath(path)) {
    return nil;
  }
  return NSLocalizedString(@"This game is on a network folder, so it may take a little longer "
                           @"to load.",
                           @"Launch screen note: the game is read over the network");
}

// The built-in helper ended while no game ran. The process can still look traced after it lost
// the device, but nothing answers a game's prepare request until a new helper attaches.
static bool built_in_jit_tool_ended = false;

static bool XeJITUsable() {
  using xe::cpu::backend::IOSJitMemory;
  return xe_check_jit_available() &&
         (!IOSJitMemory::NeedsAttachedTool() ||
          (IOSJitMemory::ToolAttached() && !built_in_jit_tool_ended));
}

// Notices that JIT was turned on but its tool has detached before a game could start, and waits
// for it again. Returns YES when it has.
- (BOOL)noteJITTurnedOff {
  if (!xe_check_jit_available() || XeJITUsable()) {
    return NO;
  }
  if (!self.jitTurnedOff) {
    XELOGW("iOS: the JIT tool detached before a game started");
  }
  self.jitAcquired = NO;
  self.jitTurnedOff = YES;
  [self updateJITStatusIndicator];
  [self updateJITAvailabilityUI];
  if (!self.jitPollTimer) {
    [self startJITPoll];
  }
  return YES;
}

- (void)startJITPoll {
  // Check immediately first.
  if (XeJITUsable()) {
    [self onJITAcquired];
    return;
  }

  XELOGI("iOS: JIT not yet available, polling...");
  self.jitPollInterval = 0.5;
  self.jitPollStartedAt = [NSDate timeIntervalSinceReferenceDate];
  self.jitPollTimedOut = NO;
  [self scheduleNextJITPoll];
}

- (void)pollJIT:(NSTimer*)timer {
  if (timer != self.jitPollTimer) {
    return;
  }
  self.jitPollTimer = nil;
  if (XeJITUsable()) {
    [self onJITAcquired];
    return;
  }
  if (!self.jitTurnedOff && xe_check_jit_available()) {
    // Turned on, but the tool detached again before it was noticed.
    self.jitTurnedOff = YES;
    [self updateJITStatusIndicator];
  }

  const NSTimeInterval elapsed = [NSDate timeIntervalSinceReferenceDate] - self.jitPollStartedAt;
  // Not while the helper works: a first run downloads the disk image, and the game it is for
  // starts from this poll.
  if (elapsed >= 300.0 && ![XeniaIOSBuiltInJIT shared].running) {
    self.jitPollTimedOut = YES;
    [self updateJITStatusIndicator];
    // The JIT card on the launcher carries the timed-out state and its retry action; a toast
    // would vanish before the user could act on it.
    return;
  }

  // The helper is about to attach: notice it at once, so the game it is for starts.
  self.jitPollInterval = [XeniaIOSBuiltInJIT shared].running
                             ? 0.2
                             : std::min<NSTimeInterval>(self.jitPollInterval * 2.0, 10.0);
  [self scheduleNextJITPoll];
}

- (void)scheduleNextJITPoll {
  [self.jitPollTimer invalidate];
  self.jitPollTimer = [NSTimer scheduledTimerWithTimeInterval:self.jitPollInterval
                                                       target:self
                                                     selector:@selector(pollJIT:)
                                                     userInfo:nil
                                                      repeats:NO];
}

- (void)onJITAcquired {
  [self.jitPollTimer invalidate];
  self.jitPollTimer = nil;
  self.jitPollTimedOut = NO;
  self.jitAcquired = YES;
  automatic_jit_failed_ = NO;
  explicit_jit_request_ = NO;
  handed_off_to_tool_ = NO;
  self.jitTurnedOff = NO;
  XELOGI("iOS: JIT acquired!");
  [self updateJITStatusIndicator];
  [self updateJITAvailabilityUI];

  std::filesystem::path queued_path = pending_external_launch_path_;
  std::filesystem::path persisted_path = TakePendingExternalLaunchPathPreference();
  pending_external_launch_path_.clear();

  if ([self consumePendingStikDebugAutomationPrompt]) {
    deferred_jit_prompt_queued_launch_path_ = queued_path;
    deferred_jit_prompt_persisted_launch_path_ = persisted_path;
    [self presentStikDebugAutomationPromptWithCompletion:^{
      std::filesystem::path deferred_queued = self->deferred_jit_prompt_queued_launch_path_;
      std::filesystem::path deferred_persisted = self->deferred_jit_prompt_persisted_launch_path_;
      self->deferred_jit_prompt_queued_launch_path_.clear();
      self->deferred_jit_prompt_persisted_launch_path_.clear();
      [self finishJITAcquiredPendingLaunchWithQueuedPath:deferred_queued
                                           persistedPath:deferred_persisted];
    }];
    return;
  }

  [self finishJITAcquiredPendingLaunchWithQueuedPath:queued_path persistedPath:persisted_path];
}

- (void)finishJITAcquiredPendingLaunchWithQueuedPath:(const std::filesystem::path&)queuedPath
                                       persistedPath:(const std::filesystem::path&)persistedPath {
  if (queuedPath.empty() && persistedPath.empty()) {
    return;
  }

  std::filesystem::path path_to_launch = !queuedPath.empty() ? queuedPath : persistedPath;
  NSString* display_name = [self launchNameForGamePath:path_to_launch];
  XELOGI("iOS: Launching queued external request: {}", path_to_launch.string());
  [self launchGameAtPath:path_to_launch displayName:display_name];
}

- (BOOL)consumePendingStikDebugAutomationPrompt {
  if (!GetUserDefaultBool(kXeniaPendingStikDebugAutomationPromptPreferenceKey, false)) {
    return NO;
  }
  SetUserDefaultBool(kXeniaPendingStikDebugAutomationPromptPreferenceKey, false);
  if ([XeniaIOSBuiltInJIT isReadyToUse]) {
    // XeniOS turns JIT on itself; there is no StikDebug step to automate.
    return NO;
  }
  // Offered once: whoever said Not Now has the switch on the JIT sheet and in Settings.
  return !GetUserDefaultBool(kXeniaAutoOpenStikDebugOnLaunchPreferenceKey, false) &&
         !GetUserDefaultBool(kXeniaStikDebugAutomationPromptAnsweredPreferenceKey, false);
}

- (void)presentStikDebugAutomationPromptWithCompletion:(void (^)(void))completion {
  if (presenting_stikdebug_automation_prompt_) {
    if (completion) {
      completion();
    }
    return;
  }

  presenting_stikdebug_automation_prompt_ = YES;
  UIAlertController* alert = [UIAlertController
      alertControllerWithTitle:
          NSLocalizedString(@"Always Auto-Enable JIT?",
                            @"Alert title: offers to enable JIT through StikDebug automatically")
                       message:NSLocalizedString(
                                   @"StikDebug turned JIT on. XeniOS can open it for you each "
                                   @"time it starts without JIT. You can change this in Settings, "
                                   @"under Startup.",
                                   @"Alert message: offers to enable JIT through StikDebug "
                                   @"automatically")
                preferredStyle:UIAlertControllerStyleAlert];

  void (^finish)(void) = ^{
    self->presenting_stikdebug_automation_prompt_ = NO;
    if (completion) {
      completion();
    }
  };

  [alert addAction:
             [UIAlertAction
                 actionWithTitle:NSLocalizedString(@"Always Enable",
                                                   @"Alert button: turn on automatic StikDebug JIT")
                           style:UIAlertActionStyleDefault
                         handler:^(__unused UIAlertAction* action) {
                           SetUserDefaultBool(kXeniaAutoOpenStikDebugOnLaunchPreferenceKey, true);
                           [self
                               showStatusToast:NSLocalizedString(
                                                   @"Auto-enable JIT is on.",
                                                   @"Toast: automatic StikDebug JIT was turned on")
                                         style:XeniaIOSStatusToastStyleSuccess];
                           finish();
                         }]];
  [alert addAction:[UIAlertAction
                       actionWithTitle:NSLocalizedString(@"Not Now",
                                                         @"Alert button: dismiss without enabling")
                                 style:UIAlertActionStyleCancel
                               handler:^(__unused UIAlertAction* action) {
                                 SetUserDefaultBool(
                                     kXeniaStikDebugAutomationPromptAnsweredPreferenceKey, true);
                                 finish();
                               }]];
  [self presentViewController:alert animated:YES completion:nil];
}

// ---------------------------------------------------------------------------
// Launcher overlay — delegated to XeniaIOSLauncherOverlayView.
// ---------------------------------------------------------------------------
- (void)setupLauncherOverlay {
  XeniaIOSLauncherOverlayView* launcher_overlay =
      [[XeniaIOSLauncherOverlayView alloc] initWithFrame:self.view.bounds];
  self.launcherOverlayView = launcher_overlay;
  [launcher_overlay release];
  [self.view addSubview:self.launcherOverlayView];

  __unsafe_unretained XeniaViewController* unsafe_self = self;
  self.launcherOverlayView.settingsHandler = ^{
    [unsafe_self openSettingsTapped:nil];
  };
  self.launcherOverlayView.profileHandler = ^{
    [unsafe_self openProfileTapped:nil];
  };
  self.launcherOverlayView.importHandler = ^{
    // A Mac's empty library offers Add Games…, the one way games are added there.
    if (xe_host_is_mac()) {
      [unsafe_self.documentImportCoordinator presentExternalLibraryFolderPicker];
      return;
    }
    [unsafe_self presentLibraryAddSheetFromView:unsafe_self.launcherOverlayView];
  };
  self.launcherOverlayView.dashboardHandler = ^(NSString* dashboardPath) {
    [unsafe_self openDashboardAtPath:dashboardPath];
  };
  self.launcherOverlayView.dashboardSystemSoftwareHandler = ^{
    [unsafe_self openSystemSoftware];
  };
  [self refreshDashboardTiles];
  [self.launcherOverlayView setJITTurnsOnInApp:[XeniaIOSBuiltInJIT isReadyToUse]];
  self.launcherOverlayView.openStikDebugHandler = ^{
    NSURL* stikdebug_url =
        xe_stikdebug_enable_jit_url_for_bundle_identifier(NSBundle.mainBundle.bundleIdentifier);
    if ([XeniaIOSBuiltInJIT isReadyToUse]) {
      [unsafe_self requestBuiltInJITForPendingLaunchPath:nullptr];
    } else if ([XeniaIOSBuiltInJIT isAvailable] &&
               ([XeniaIOSBuiltInJIT canPairInApp] ||
                !(stikdebug_url && [UIApplication.sharedApplication canOpenURL:stikdebug_url]))) {
      // Built-in JIT not set up yet, and either XeniOS can pair by itself or StikDebug isn't
      // here: the sheet has the one-time steps, and StikDebug one tap away.
      [unsafe_self presentJITRequiredAlertForLaunchPath:std::filesystem::path() displayName:nil];
    } else {
      [unsafe_self requestStikDebugJITHandoffForPendingLaunchPath:nullptr
                                                requirePreference:NO
                                     promptForAutomationOnSuccess:YES];
    }
  };
  self.launcherOverlayView.headerOverArtChangedHandler = ^{
    [unsafe_self setNeedsStatusBarAppearanceUpdate];
  };
  self.launcherOverlayView.addMenu = [self libraryAddMenu];
  self.launcherOverlayView.zarSuggestionHandler = ^{
    [unsafe_self.zarConversionCoordinator
        presentBulkConversionOptionsForGames:unsafe_self->discovered_games_];
  };
  self.launcherOverlayView.zarSuggestionDismissHandler = ^{
    [[NSUserDefaults standardUserDefaults]
        setObject:@(unsafe_self->zar_suggestion_bytes_)
           forKey:kZarSuggestionDismissedBytesKey];
  };
  self.launcherOverlayView.gameLaunchedHandler = ^(NSUInteger gameIndex) {
    if (gameIndex >= unsafe_self->discovered_games_.size()) {
      return;
    }
    const IOSDiscoveredGame& game = unsafe_self->discovered_games_[gameIndex];
    [unsafe_self launchGameAtPath:game.path displayName:ToNSString(game.title)];
  };
  self.launcherOverlayView.gameActionsHandler = ^(NSUInteger gameIndex) {
    if (gameIndex < unsafe_self->discovered_games_.size()) {
      [unsafe_self presentGameActionsSheetForIndex:gameIndex];
    }
  };
  self.launcherOverlayView.gameMenuProvider = ^UIMenu*(NSUInteger gameIndex) {
    return [unsafe_self libraryTileMenuForIndex:gameIndex];
  };
  if (xe_host_is_mac()) {
    // The Mac Library's game panel: its page, its ⋯ menu, and the patch chips on the covers.
    self.launcherOverlayView.inspectorContentHandler =
        ^(NSUInteger gameIndex, NSInteger tab, UIView* container) {
          [unsafe_self showLibraryInspectorPageForIndex:gameIndex tab:tab inView:container];
        };
    self.launcherOverlayView.inspectorMenuProvider = ^UIMenu*(NSUInteger gameIndex) {
      return [unsafe_self libraryInspectorMenuForIndex:gameIndex];
    };
    // Made when it opens: finding where each disc really is reads the disk.
    self.launcherOverlayView.inspectorDiscMenuProvider = ^UIMenu*(NSUInteger gameIndex) {
      return [UIMenu menuWithChildren:@[ [UIDeferredMenuElement
                                          elementWithUncachedProvider:^(
                                              void (^completion)(NSArray<UIMenuElement*>*)) {
                                            completion([unsafe_self
                                                playDiscActionsForIndex:gameIndex]);
                                          }] ]];
    };
  }
  // The patch chips on the covers, on every device. Called off the main thread: reads only the
  // app context's patch files, which take locks, and lists the game's installed title updates.
  self.launcherOverlayView.patchChipsLoader = ^XeniaPatchChips*(uint32_t titleId) {
    xe::ui::IOSWindowedAppContext* app_context = unsafe_self.appContext;
    // Nil, not "no chips", while the app is still starting: the Library asks again.
    if (!app_context || !titleId || !app_context->CanListPatchFiles()) {
      return nil;
    }
    BOOL title_update = NO;
    for (const IOSInstalledContentEntry& entry : xe_list_installed_content(titleId)) {
      title_update |= entry.kind == IOSInstalledContentKind::kTitleUpdate;
    }
    const std::string copy = [unsafe_self copyPathForTitleId:titleId];
    XeniaPatchChips* chips =
        [XeniaPatchChips chipsForFiles:app_context->ListPatchFiles(titleId, copy)
                  titleUpdateInstalled:title_update];
    chips.copyDamaged = app_context->CopyPatchFailure(copy) == "executable_damaged";
    return chips;
  };
  self.launcherOverlayView.tilePickedHandler = ^(NSInteger item) {
    [unsafe_self.controllerNavigationCoordinator focusLibraryGameAtIndex:item];
  };
  self.launcherOverlayView.compatibilityHandler = ^(NSUInteger gameIndex) {
    [unsafe_self presentCompatibilitySheetForIndex:gameIndex];
  };
  self.launcherOverlayView.gameSettingsHandler = ^(NSUInteger gameIndex) {
    [unsafe_self presentGameSettingsSheetForIndex:gameIndex];
  };
  self.launcherOverlayView.touchLayoutHandler = ^(NSUInteger gameIndex) {
    [unsafe_self presentGameTouchLayoutSheetForIndex:gameIndex];
  };
  // Patches, Updates & Add-ons, discs, Convert to ZAR and the launch URL live on the game
  // page.

  // Allocated but off-screen — existing code can set .text without crashing.
  UILabel* signed_in_profile_label = [[UILabel alloc] init];
  self.signedInProfileLabel = signed_in_profile_label;
  [signed_in_profile_label release];
}

#pragma mark - Mac pointer

- (void)pointerMoved:(UIHoverGestureRecognizer*)hover {
  [NSObject cancelPreviousPerformRequestsWithTarget:self
                                           selector:@selector(hidePointerOverGame)
                                             object:nil];
  if (hover.state == UIGestureRecognizerStateBegan ||
      hover.state == UIGestureRecognizerStateChanged) {
    [self performSelector:@selector(hidePointerOverGame) withObject:nil afterDelay:2.0];
  }
}

- (void)hidePointerOverGame {
  if (self.gameRunning && self.inGameMenuOverlay.hidden && self.launcherOverlayView.hidden &&
      !self.presentedViewController) {
    xe_host_hide_pointer_until_moved(YES);
  }
}

#pragma mark - Drop from Finder

// What is dropped is added as from Add Games… (see addGamesAtURLs).
- (BOOL)dropInteraction:(UIDropInteraction*)__unused interaction
       canHandleSession:(id<UIDropSession>)session {
  return !self.gameRunning && !self.presentedViewController &&
         [session hasItemsConformingToTypeIdentifiers:@[
           UTTypeFolder.identifier, UTTypeData.identifier
         ]];
}

- (UIDropProposal*)dropInteraction:(UIDropInteraction*)__unused interaction
                  sessionDidUpdate:(id<UIDropSession>)__unused session {
  return [[[UIDropProposal alloc] initWithDropOperation:UIDropOperationCopy] autorelease];
}

- (void)dropInteraction:(UIDropInteraction*)__unused interaction
            performDrop:(id<UIDropSession>)session {
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  NSMutableArray<NSURL*>* urls = [NSMutableArray array];
  dispatch_group_t group = dispatch_group_create();
  for (UIDragItem* item in session.items) {
    const BOOL folder =
        [item.itemProvider hasItemConformingToTypeIdentifier:UTTypeFolder.identifier];
    NSString* name = item.itemProvider.suggestedName;
    dispatch_group_enter(group);
    // In place: what Finder dragged, where it is.
    [item.itemProvider
        loadInPlaceFileRepresentationForTypeIdentifier:(folder ? UTTypeFolder : UTTypeData)
                                                           .identifier
                                     completionHandler:^(NSURL* url, BOOL __unused in_place,
                                                         NSError* error) {
                                       // A drive or share that went away, say.
                                       dispatch_async(dispatch_get_main_queue(), ^{
                                         if (url) {
                                           [urls addObject:url];
                                         } else {
                                           XELOGW("iOS: a dropped item couldn't be opened: {}",
                                                  error.localizedDescription.UTF8String ?: "");
                                           [unsafe_self showCouldNotAdd:name];
                                         }
                                         dispatch_group_leave(group);
                                       });
                                     }];
  }
  dispatch_group_notify(group, dispatch_get_main_queue(), ^{
    [unsafe_self.documentImportCoordinator addGamesAtURLs:urls];
  });
  dispatch_release(group);
}

- (void)showCouldNotAdd:(NSString*)name {
  [self showStatusToastForMessage:
            name.length
                ? [NSString stringWithFormat:NSLocalizedString(
                                                 @"“%@” couldn’t be added.",
                                                 @"Library: a dropped folder couldn't be opened; "
                                                 @"%@ is its name"),
                                             name]
                : NSLocalizedString(@"The folder couldn’t be added.",
                                    @"Library: a dropped folder couldn't be opened")];
}

// A tile's right-click menu: the tile's own actions, through the paths its page uses.
- (UIMenu*)libraryTileMenuForIndex:(NSUInteger)game_index {
  if (game_index >= discovered_games_.size()) {
    return nil;
  }
  const IOSDiscoveredGame& game = discovered_games_[game_index];
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  NSMutableArray<UIMenuElement*>* items = [NSMutableArray array];
  // Named so a menu beside its own Play and Game Page buttons (a Mac's banner) can leave them out.
  [items addObject:[UIAction actionWithTitle:NSLocalizedString(@"Play", @"Library tile menu")
                                       image:[UIImage systemImageNamed:@"play.fill"]
                                  identifier:XeniaLibraryTileMenuPlayIdentifier
                                     handler:^(__kindof UIAction* __unused action) {
                                       unsafe_self.launcherOverlayView.gameLaunchedHandler(
                                           game_index);
                                     }]];
  // A Mac: Play Disc 1, Play Disc 2… for a game on more than one disc.
  if (xe_host_is_mac()) {
    [items addObjectsFromArray:[self playDiscActionsForIndex:game_index]];
  }
  [items addObject:[UIAction actionWithTitle:NSLocalizedString(@"Game Page", @"Library tile menu")
                                       image:[UIImage systemImageNamed:@"info.circle"]
                                  identifier:XeniaLibraryTileMenuGamePageIdentifier
                                     handler:^(__kindof UIAction* __unused action) {
                                       // A Mac's game page is the panel beside the grid.
                                       if (xe_host_is_mac()) {
                                         [unsafe_self.launcherOverlayView
                                             showGameInPanelAtIndex:game_index];
                                         return;
                                       }
                                       [unsafe_self presentGameActionsSheetForIndex:game_index];
                                     }]];
  if (xe_host_is_mac()) {
    NSURL* url = [NSURL fileURLWithPath:ToNSString(game.path.string())];
    [items addObject:[UIAction actionWithTitle:NSLocalizedString(@"Show in Finder",
                                                                 @"Library tile menu")
                                         image:[UIImage systemImageNamed:@"folder"]
                                    identifier:nil
                                       handler:^(__kindof UIAction* __unused action) {
                                         xe_host_reveal_in_finder(url);
                                       }]];
  }
  UIAction* remove = [UIAction
      actionWithTitle:XeniaGameHasImportedDisc(game)
                          ? NSLocalizedString(@"Delete Game…", @"Library tile menu")
                          : NSLocalizedString(@"Remove from Library…", @"Library tile menu")
                image:[UIImage systemImageNamed:@"trash"]
           identifier:nil
              handler:^(__kindof UIAction* __unused action) {
                [unsafe_self confirmDeleteGameAtIndex:game_index];
              }];
  remove.attributes = UIMenuElementAttributesDestructive;
  return [UIMenu menuWithChildren:@[
    [UIMenu menuWithTitle:@"" image:nil identifier:nil options:UIMenuOptionsDisplayInline
                 children:items],
    [UIMenu menuWithTitle:@"" image:nil identifier:nil options:UIMenuOptionsDisplayInline
                 children:@[ remove ]],
  ]];
}

- (void)refreshLauncherGameSnapshots {
  NSMutableArray<XeniaIOSLauncherGameSnapshot*>* snapshots =
      [NSMutableArray arrayWithCapacity:discovered_games_.size()];
  NSMutableArray<NSString*>* signature =
      [NSMutableArray arrayWithCapacity:discovered_games_.size()];
  NSMutableDictionary<NSString*, NSData*>* next_icon_cache =
      [NSMutableDictionary dictionaryWithCapacity:discovered_games_.size()];
  for (const IOSDiscoveredGame& game : discovered_games_) {
    XeniaIOSLauncherGameSnapshot* snapshot = [[XeniaIOSLauncherGameSnapshot alloc] init];
    snapshot.title =
        game.title.empty() ? ToNSString(game.path.stem().string()) : ToNSString(game.title);
    snapshot.titleId = game.title_id;
    snapshot.lastPlayed = XeniaIOSLastPlayedDate(game.title_id);
    snapshot.hasCompatInfo = game.has_compat_info;
    snapshot.compatStatus = ToNSString(game.compat_status);
    snapshot.compatPerf = ToNSString(game.compat_perf);
    snapshot.compatNotes = ToNSString(game.compat_notes);
    NSMutableArray<NSString*>* detail_parts = [NSMutableArray array];
    bool has_imported_source = false;
    bool has_external_source = false;
    if (!game.discs.empty()) {
      for (const IOSDiscoveredGame::Disc& disc : game.discs) {
        if (disc.has_external_source || disc.is_external) {
          has_external_source = true;
        }
        if (disc.has_imported_source || (!disc.is_external && disc.source_label.empty())) {
          has_imported_source = true;
        }
      }
    } else if (game.is_external) {
      has_external_source = true;
    } else {
      has_imported_source = true;
    }
    snapshot.onNetworkFolder =
        !has_imported_source &&
        (game.discs.empty() ? xe::ui::IsIOSNetworkSharePath(game.path)
                            : std::all_of(game.discs.begin(), game.discs.end(),
                                          [](const IOSDiscoveredGame::Disc& disc) {
                                            return xe::ui::IsIOSNetworkSharePath(disc.path);
                                          }));
    if (snapshot.onNetworkFolder) {
      // The tile's network mark says so.
    } else if (has_imported_source && has_external_source) {
      [detail_parts
          addObject:NSLocalizedString(@"Imported + External",
                                      @"Game source label: file is both imported and external")];
    } else if (has_external_source) {
      [detail_parts
          addObject:NSLocalizedString(@"External", @"Game source label: file is external")];
    }
    // Imported is how most games get here, so the tile only says where a game is otherwise.
    if (!game.content_type_name.empty() &&
        (game.content_type == xe::XContentType::kArcadeTitle ||
         game.content_type == xe::XContentType::kGameDemo ||
         game.content_type == xe::XContentType::kMarketplaceContent ||
         game.content_type == xe::XContentType::kCommunityGame)) {
      [detail_parts addObject:ToNSString(game.content_type_name)];
    }
    // The disc count is a badge on the cover (discCount), not part of this line.
    if (detail_parts.count > 0) {
      snapshot.contentTypeName = [detail_parts componentsJoinedByString:@" · "];
    }
    snapshot.supportsCompatibility =
        game.title_id != 0 && xe_game_system_supports_compatibility(game.system);
    snapshot.supportsManageContent =
        game.title_id != 0 && xe_game_system_supports_manage_content(game.system);
    snapshot.supportsDiscSelection = game.discs.size() > 1;
    snapshot.discCount = xe::ui::IOSDiscCount(game);
    snapshot.supportsPatches = self.appContext && game.title_id != 0;
    snapshot.supportsZarConversion = xe_game_supports_zar_conversion(game);
    snapshot.supportsRemoteArt = xe_game_system_supports_remote_art(game.system);
    if (!game.icon_data.empty()) {
      // Reuse the NSData from the last refresh when the bytes are identical, instead of copying
      // every icon again on each refresh.
      NSString* icon_key = ToNSString(game.path.string());
      NSData* icon = [launcher_icon_cache_ objectForKey:icon_key];
      if (!icon || icon.length != game.icon_data.size() ||
          memcmp(icon.bytes, game.icon_data.data(), icon.length) != 0) {
        icon = [NSData dataWithBytes:game.icon_data.data() length:game.icon_data.size()];
      }
      snapshot.iconData = icon;
      [next_icon_cache setObject:icon forKey:icon_key];
    }
    [signature addObject:[NSString stringWithFormat:@"%@|%@|%u|%d|%@|%@|%lu|%@|%d%d%d%d%d%d|%zu|%lu|%.0f",
                                                    ToNSString(game.path.string()), snapshot.title,
                                                    snapshot.titleId, (int)snapshot.hasCompatInfo,
                                                    snapshot.compatStatus, snapshot.compatPerf,
                                                    (unsigned long)snapshot.compatNotes.hash,
                                                    snapshot.contentTypeName ?: @"",
                                                    (int)snapshot.supportsCompatibility,
                                                    (int)snapshot.supportsManageContent,
                                                    (int)snapshot.supportsDiscSelection,
                                                    (int)snapshot.supportsPatches,
                                                    (int)snapshot.supportsZarConversion,
                                                    (int)snapshot.supportsRemoteArt,
                                                    snapshot.discCount,
                                                    (unsigned long)snapshot.iconData.length,
                                                    snapshot.lastPlayed.timeIntervalSince1970]];
    [snapshots addObject:snapshot];
    [snapshot release];
  }
  [launcher_icon_cache_ release];
  launcher_icon_cache_ = [next_icon_cache retain];
  if (launcher_snapshot_signature_ && [launcher_snapshot_signature_ isEqualToArray:signature]) {
    // Nothing the grid shows has changed (a foreground return, a no-op rescan): keep the cells,
    // their decoded covers and any scroll or context menu in progress.
    return;
  }
  [launcher_snapshot_signature_ release];
  launcher_snapshot_signature_ = [signature copy];
  [self.launcherOverlayView setGames:snapshots];
  [self updateZarSuggestion];
  [self.launcherOverlayView
      setFocusedGameIndex:self.controllerNavigationCoordinator.focusedGameIndex
                   scroll:NO];
}

- (void)updateZarSuggestion {
  // A Mac plays linked games where they are: no "Save N GB" suggestion, and so no estimate that
  // reads every game on the linked drives. Converting stays in the + menu and Settings.
  if (xe_host_is_mac()) {
    return;
  }
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  [self.zarConversionCoordinator
      estimateLibrarySavingsForGames:discovered_games_
                          completion:^(uint64_t saved_bytes, NSUInteger __unused games) {
                            unsafe_self->zar_suggestion_bytes_ = saved_bytes;
                            const uint64_t dismissed = [[[NSUserDefaults standardUserDefaults]
                                objectForKey:kZarSuggestionDismissedBytesKey] unsignedLongLongValue];
                            const BOOL show =
                                saved_bytes >= kZarSuggestionMinimumBytes &&
                                (!dismissed || saved_bytes >= dismissed + kZarSuggestionRegrowBytes);
                            if (!show) {
                              [unsafe_self.launcherOverlayView setZarSuggestionTitle:nil detail:nil];
                              return;
                            }
                            NSString* size = [NSByteCountFormatter
                                stringFromByteCount:static_cast<long long>(saved_bytes)
                                         countStyle:NSByteCountFormatterCountStyleFile];
                            // No detail: beside Convert, any more text is
                            // clipped on an iPhone.
                            [unsafe_self.launcherOverlayView
                                setZarSuggestionTitle:
                                    [NSString stringWithFormat:NSLocalizedString(
                                                                   @"Save %@",
                                                                   @"Library: ZAR suggestion; %@ "
                                                                   @"is a size, like 18 GB"),
                                                               size]
                                               detail:nil];
                          }];
}

- (void)setupInGameMenuOverlay {
  XeniaIOSInGameMenuOverlay* overlay =
      [[XeniaIOSInGameMenuOverlay alloc] initWithFrame:self.view.bounds];
  self.inGameMenuOverlay = overlay;
  [overlay release];
  [self.view addSubview:self.inGameMenuOverlay];

  __unsafe_unretained XeniaViewController* unsafe_self = self;
  self.inGameMenuOverlay.resumeHandler = ^{
    [unsafe_self resumeGameTapped:nil];
  };
  self.inGameMenuOverlay.editControlsHandler = ^{
    [unsafe_self inGameEditControlsTapped:nil];
  };
  self.inGameMenuOverlay.achievementsHandler = ^{
    [unsafe_self inGameAchievementsTapped:nil];
  };
  self.inGameMenuOverlay.settingsHandler = ^{
    [unsafe_self inGameSettingsTapped:nil];
  };
  self.inGameMenuOverlay.liveLogHandler = ^{
    [unsafe_self inGameLiveLogTapped:nil];
  };
  self.inGameMenuOverlay.exitHandler = ^{
    [unsafe_self exitGameTapped:nil];
  };
  self.inGameMenuOverlay.exitToDashboardHandler = ^{
    [unsafe_self exitGameToDashboard];
  };
  self.inGameMenuOverlay.graphicsHandler = ^{
    [unsafe_self presentQuickSettings];
  };
  // The Display page's rows are built as it opens, and again at each change.
  self.inGameMenuOverlay.displayHandler = ^{
    [unsafe_self refreshInGameDisplayMenu];
  };
  self.inGameMenuOverlay.pictureHandler = ^{
    [unsafe_self refreshInGameDisplayMenu];
  };
  self.inGameMenuOverlay.pauseEmulatorHandler = ^{
    [unsafe_self setEmulationPausedByUser:!unsafe_self.inGameMenuOverlay.emulatorPaused];
  };
  self.inGameMenuOverlay.friendsAttentionCount = [XeniaLiveSocial shared].attentionCount;
  self.inGameMenuOverlay.onlineAcceptInviteHandler = ^(XeniaLiveInvite* invite) {
    [unsafe_self hideInGameMenuOverlay];
    [unsafe_self acceptLiveInvite:invite];
  };
  self.inGameMenuOverlay.onlineJoinFriendHandler = ^(XeniaLiveFriend* peer) {
    [unsafe_self hideInGameMenuOverlay];
    [unsafe_self joinLiveFriend:peer];
  };
  [self refreshInGameDisplayMenu];
}

- (void)refreshInGameDisplayMenu {
  XeniaIOSInGameMenuOverlay* menu = self.inGameMenuOverlay;
  menu.displayRows = menu.picturePageVisible ? [self buildPictureRows] : [self buildDisplayRows];
  const XeniaIOSPicture picture = self.appContext ? self.appContext->GetPicture() : XeniaIOSPicture();
  const BOOL shown = [self hasPictureSetting:picture];
  [menu setPictureTitle:shown ? XeniaIOSPictureRowTitle(picture, [self pictureFill:picture] > 0,
                                                        [self pictureMetalFX:picture] > 0)
                              : nil
               subtitle:shown ? XeniaIOSPictureRowLine(picture) : nil];
}

#pragma mark - Picture

// The game has a Picture setting: its [picture_setting], or at least a Fill Screen.
- (BOOL)hasPictureSetting:(const XeniaIOSPicture&)picture {
  return picture.available || [self pictureFill:picture] >= 0;
}

// The game's Screen: -1 without a Fill Screen, else whether it fills now.
- (int)pictureFill:(const XeniaIOSPicture&)picture {
  if (!self.appContext || !self.appContext->IsScreenFillAvailable()) {
    return -1;
  }
  return picture.alternative.empty() && XeniaIOSScreenFillEnabled([self isGameAreaPortrait]);
}

// MetalFX: -1 where the game's setting or the device doesn't offer it, else whether it is on.
- (int)pictureMetalFX:(const XeniaIOSPicture&)picture {
  if (!picture.metalfx || !self.appContext || !self.appContext->IsUpscalingAvailable()) {
    return -1;
  }
  return self.appContext->GetUpscalingMode() != 0;
}

// The Picture page (XeniaIOSPictureRows), each choice applied at once.
- (NSArray<XeniaIOSDisplayRow*>*)buildPictureRows {
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  const XeniaIOSPicture picture = self.appContext ? self.appContext->GetPicture() : XeniaIOSPicture();
  const BOOL temporal = self.appContext && self.appContext->IsTemporalUpscalingAvailable();
  return XeniaIOSPictureRows(
      picture, [self pictureFill:picture], [self pictureMetalFX:picture],
      ^(BOOL fill) {
        if (fill != XeniaIOSScreenFillEnabled([unsafe_self isGameAreaPortrait])) {
          [unsafe_self toggleScreenFill];
        }
        [unsafe_self refreshInGameDisplayMenu];
      },
      ^(const char* quality) {
        [unsafe_self setPictureQuality:quality];
      },
      ^(BOOL on) {
        if (unsafe_self.appContext) {
          unsafe_self.appContext->SetUpscalingMode(on ? (temporal ? 2 : 1) : 0);
        }
        [unsafe_self applyMetalViewLayout];
        [unsafe_self refreshInGameDisplayMenu];
      });
}

- (void)setPictureQuality:(const char*)quality {
  if (self.appContext) {
    self.appContext->SetPictureQuality(quality);
  }
  [self refreshInGameDisplayMenu];
}

- (void)openPicturePage {
  if (!self.inGameMenuOverlay.isOverlayVisible) {
    [self showInGameMenuOverlayAnimated:YES];
  }
  [self.inGameMenuOverlay showPicturePage];
}

// A second's tick while a game runs: a 2 s banner when the game starts above Original, when its
// level changed once a resize, turn or fold settled, and when a lower level would provably run
// smoother. None over the menu.
- (void)pictureTick {
  if (!self.gameRunning || !self.appContext || emulation_paused_by_user_) {
    return;
  }
  const XeniaIOSPicture picture = self.appContext->GetPicture();
  if (!picture.available || !picture.width) {
    return;  // Nothing drawn yet.
  }
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  const BOOL menu = self.inGameMenuOverlay.isOverlayVisible;
  const BOOL fill = [self pictureFill:picture] > 0;
  auto banner = ^(XeniaIOSPictureBannerKind kind, void (^tap)(void)) {
    if (!menu) {
      [unsafe_self.statusToastPresenter presentMessage:XeniaIOSPictureBanner(picture, kind, fill)
                                                 style:XeniaIOSStatusToastStyleInfo
                                                inView:unsafe_self.view
                                              duration:2.0
                                                   tap:tap];
    }
  };
  const BOOL start = picture_told_level_ < 0;
  if (start || (picture.level != picture_told_level_ &&
                CACurrentMediaTime() - picture_resized_at_ >= 1.0)) {
    picture_told_level_ = picture.level;
    if (!start || picture.level < 2) {
      banner(start ? XeniaIOSPictureBannerKind::kStart : XeniaIOSPictureBannerKind::kChange, ^{
        [unsafe_self openPicturePage];
      });
    }
  }
  if (++picture_ticks_ % 5 || menu) {
    return;
  }
  if (picture_slow_.Sample(picture.frames_per_second, picture.gpu_busy_ns, 5.0) &&
      picture.level < 2 && picture.live && !(picture_suggested_ & (1u << picture.level))) {
    picture_suggested_ |= 1u << picture.level;
    static const char* const kQuality[] = {"high", "medium", "original"};
    const char* lower = kQuality[XeniaIOSPictureLower(picture)];
    banner(XeniaIOSPictureBannerKind::kSlow, ^{
      [unsafe_self setPictureQuality:lower];
    });
  }
}

- (void)setPictureWatchRunning:(BOOL)running {
  [picture_timer_ invalidate];
  [picture_timer_ release];
  picture_timer_ = nil;
  picture_told_level_ = -1;
  picture_ticks_ = picture_suggested_ = 0;
  picture_slow_ = {};
  if (running) {
    __unsafe_unretained XeniaViewController* unsafe_self = self;
    picture_timer_ = [[NSTimer scheduledTimerWithTimeInterval:1.0
                                                      repeats:YES
                                                        block:^(__unused NSTimer* timer) {
                                                          [unsafe_self pictureTick];
                                                        }] retain];
  }
}

// The rows of the in-game menu's Display page, in the order they are shown. Each applies at once
// and the page is rebuilt from what is set then.
- (NSArray<XeniaIOSDisplayRow*>*)buildDisplayRows {
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  auto refresh = ^{
    [unsafe_self refreshInGameDisplayMenu];
  };
  NSMutableArray<XeniaIOSDisplayRow*>* rows = [NSMutableArray array];
  const BOOL fill_available = self.appContext && self.appContext->IsScreenFillAvailable();
  const XeniaIOSWindowScalingMode mode = [self currentWindowScalingMode];
  // A game with a Picture setting has its screen, quality and MetalFX there, on their own page.
  const BOOL picture_setting =
      self.appContext && [self hasPictureSetting:self.appContext->GetPicture()];

  if (!picture_setting) {
    [rows addObject:[XeniaIOSDisplayRow
                        headingWithTitle:NSLocalizedString(@"Picture", @"Display page")]];
  }
  if (picture_setting) {
    // On the Picture page.
  } else if (fill_available) {
    // A game that fills the screen by itself: its own 16:9 picture, or the whole screen.
    const BOOL fill = XeniaIOSScreenFillEnabled([self isGameAreaPortrait]);
    [rows
        addObject:[XeniaIOSDisplayRow
                      choiceWithTitle:NSLocalizedString(@"Screen", @"Display page row")
                               symbol:@"rectangle.ratio.16.to.9"
                              options:@[
                                NSLocalizedString(@"Fill", @"Display page: Screen choice"), @"16:9"
                              ]
                             selected:fill ? 0 : 1
                              handler:^(NSInteger index) {
                                if ((index == 0) !=
                                    XeniaIOSScreenFillEnabled([unsafe_self isGameAreaPortrait])) {
                                  [unsafe_self toggleScreenFill];
                                }
                                refresh();
                              }]];
  } else {
    [rows addObject:[XeniaIOSDisplayRow
                        choiceWithTitle:NSLocalizedString(@"Scaling", @"Display page row")
                                 symbol:@"rectangle.on.rectangle"
                                options:@[
                                  NSLocalizedString(@"Fit", @"Display page: Scaling choice"),
                                  NSLocalizedString(@"Stretch", @"Display page: Scaling choice"),
                                  NSLocalizedString(@"Zoom", @"Display page: Scaling choice")
                                ]
                               selected:mode == XeniaIOSWindowScalingModeFit
                                            ? 0
                                            : (mode == XeniaIOSWindowScalingModeStretch ? 1 : 2)
                                handler:^(NSInteger index) {
                                  [unsafe_self setCurrentWindowScalingMode:
                                                   index == 0   ? XeniaIOSWindowScalingModeFit
                                                   : index == 1 ? XeniaIOSWindowScalingModeStretch
                                                                : XeniaIOSWindowScalingModeZoom];
                                  refresh();
                                }]];
  }

  [rows addObject:[XeniaIOSDisplayRow
                      headingWithTitle:NSLocalizedString(@"Position", @"Display page")]];
  // Portrait position: only where there is a position to set.
  const BOOL portrait = [self isGameAreaPortrait];
  XeniaIOSDisplayRow* position_row = [XeniaIOSDisplayRow
      actionWithTitle:fill_available
                          ? NSLocalizedString(@"Size and Position in Portrait...",
                                              @"Display page row")
                          : NSLocalizedString(@"Position in Portrait...", @"Display page row")
               symbol:@"hand.draw"
              enabled:portrait
              handler:^{
                [unsafe_self enterWindowPositionMode];
              }];
  if (!portrait) {
    position_row.subtitle = NSLocalizedString(@"Turn the phone upright to change",
                                              @"Display page: why Position is off");
  }
  [rows addObject:position_row];
  [rows addObject:[XeniaIOSDisplayRow
                      actionWithTitle:NSLocalizedString(@"Reset Position", @"Display page row")
                               symbol:@"arrow.counterclockwise"
                              enabled:YES
                              handler:^{
                                [unsafe_self resetWindowPosition];
                                refresh();
                              }]];

  [rows addObject:[XeniaIOSDisplayRow
                      headingWithTitle:NSLocalizedString(@"Performance", @"Display page")]];
  if (self.appContext && self.appContext->IsFrameRateLimitAvailable()) {
    // The screen's own, or a lower limit, cooler and longer on battery. Kept for this game.
    const uint32_t current = self.appContext->GetFrameRateLimit();
    UIScreen* screen_object = self.view.window.windowScene.screen ?: UIScreen.mainScreen;
    const NSInteger screen = screen_object.maximumFramesPerSecond ?: 60;
    NSMutableArray<NSString*>* titles = [NSMutableArray array];
    std::vector<uint32_t> limits;
    for (const uint32_t limit : {0u, 120u, 60u, 30u}) {
      if (limit && limit > uint32_t(screen)) {
        continue;
      }
      limits.push_back(limit);
      [titles addObject:limit
                            ? [NSString stringWithFormat:@"%u", limit]
                            : NSLocalizedString(@"Screen", @"Frame rate limit: the screen's own")];
    }
    NSInteger selected = -1;
    for (size_t i = 0; i < limits.size(); ++i) {
      if (limits[i] == current) {
        selected = NSInteger(i);
      }
    }
    if (selected < 0) {
      // A limit set elsewhere (the config file, an older version's 45 or 90).
      limits.push_back(current);
      [titles addObject:[NSString stringWithFormat:@"%u", current]];
      selected = NSInteger(limits.size()) - 1;
    }
    [rows addObject:[XeniaIOSDisplayRow
                        choiceWithTitle:NSLocalizedString(@"Frame Rate Limit (FPS)",
                                                          @"Display page row")
                                 symbol:@"speedometer"
                                options:titles
                               selected:selected
                                handler:^(NSInteger index) {
                                  if (unsafe_self.appContext && index >= 0 &&
                                      index < NSInteger(limits.size())) {
                                    unsafe_self.appContext->SetFrameRateLimit(limits[index]);
                                  }
                                  refresh();
                                }]];
  }

  const BOOL counter_on = xe::ui::Presenter::IsFrameRateOverlayOn();
  [rows addObject:[XeniaIOSDisplayRow
                      switchWithTitle:NSLocalizedString(@"FPS Counter", @"Display page row")
                               symbol:@"speedometer"
                             subtitle:nil
                                   on:counter_on
                              enabled:YES
                              handler:^(BOOL on) {
                                xe::ui::Presenter::SetFrameRateOverlay(on);
                                refresh();
                              }]];
  if (counter_on) {
    using Corner = xe::ui::Presenter::FrameRateOverlayCorner;
    const std::vector<Corner> corners = {Corner::kTopLeft, Corner::kTopRight, Corner::kBottomLeft,
                                         Corner::kBottomRight};
    const Corner now = xe::ui::Presenter::GetFrameRateOverlayCorner();
    NSInteger selected = 0;
    for (NSInteger i = 0; i < 4; ++i) {
      if (corners[i] == now) {
        selected = i;
      }
    }
    [rows addObject:[XeniaIOSDisplayRow
                        choiceWithTitle:NSLocalizedString(@"FPS Counter Position",
                                                          @"Display page row")
                                 symbol:@"rectangle.inset.topleft.filled"
                                options:@[
                                  NSLocalizedString(@"Top Left", @"FPS counter position"),
                                  NSLocalizedString(@"Top Right", @"FPS counter position"),
                                  NSLocalizedString(@"Bottom Left", @"FPS counter position"),
                                  NSLocalizedString(@"Bottom Right", @"FPS counter position")
                                ]
                               selected:selected
                                handler:^(NSInteger index) {
                                  xe::ui::Presenter::SetFrameRateOverlayCorner(corners[index]);
                                  refresh();
                                }]];
  }

  if (self.appContext && self.appContext->IsUpscalingAvailable() && !picture_setting) {
    // Off, MetalFX (one picture at a time) and, where the game's patch supports it, MetalFX
    // Temporal (over several frames). Each sets its own settings, for this game.
    const BOOL temporal = self.appContext->IsTemporalUpscalingAvailable();
    NSMutableArray<NSString*>* titles = [NSMutableArray
        arrayWithObjects:NSLocalizedString(@"Off", @"Upscaling choice"), @"MetalFX", nil];
    if (temporal) {
      [titles addObject:NSLocalizedString(@"Temporal", @"Upscaling choice")];
    }
    const int mode = self.appContext->GetUpscalingMode();
    NSString* note =
        NSLocalizedString(@"MetalFX: sharper picture from one frame. Light on battery.",
                          @"Display page: note under Upscaling");
    if (temporal) {
      note = [note
          stringByAppendingFormat:@"\n%@",
                                  NSLocalizedString(
                                      @"MetalFX Temporal: sharpest picture, built up over "
                                      @"several frames. Costs more battery and heat; may show "
                                      @"trails or glitches in some games.",
                                      @"Display page: note under Upscaling")];
    }
    [rows addObject:[XeniaIOSDisplayRow
                        choiceWithTitle:NSLocalizedString(@"Upscaling", @"Display page row")
                                 symbol:@"arrow.up.left.and.arrow.down.right"
                                options:titles
                               selected:MIN(mode, NSInteger(titles.count) - 1)
                                handler:^(NSInteger index) {
                                  if (unsafe_self.appContext) {
                                    unsafe_self.appContext->SetUpscalingMode(int(index));
                                  }
                                  [unsafe_self applyMetalViewLayout];
                                  refresh();
                                }]];
    [rows.lastObject setSubtitle:note];
  }

  [rows
      addObject:[XeniaIOSDisplayRow headingWithTitle:NSLocalizedString(@"More", @"Display page")]];
  const BOOL letterbox_available = mode != XeniaIOSWindowScalingModeStretch;
  [rows addObject:[XeniaIOSDisplayRow
                      switchWithTitle:NSLocalizedString(@"Letterbox", @"Display page row")
                               symbol:@"rectangle.center.inset.filled"
                             subtitle:letterbox_available
                                          ? nil
                                          : NSLocalizedString(@"Not while Stretch is on",
                                                              @"Display page: note under Letterbox")
                                   on:letterbox_available && [self isPresentLetterboxEnabled]
                              enabled:letterbox_available
                              handler:^(BOOL on) {
                                [unsafe_self setPresentLetterboxEnabled:on];
                                refresh();
                              }]];
  [rows
      addObject:[XeniaIOSDisplayRow switchWithTitle:NSLocalizedString(@"Emulated Display Uncapped",
                                                                      @"Display page row")
                                             symbol:@"speedometer"
                                           subtitle:nil
                                                 on:[self isGuestDisplayUncapped]
                                            enabled:YES
                                            handler:^(BOOL on) {
                                              [unsafe_self setGuestDisplayUncapped:on];
                                              refresh();
                                            }]];

  // Builds with the GPU trace writer only (XENIA_ENABLE_GPU_TRACE, on for iOS).
  if (self.appContext && self.appContext->CanCaptureFrameTrace()) {
    [rows addObject:[XeniaIOSDisplayRow headingWithTitle:@"GPU Lab"]];
    [rows addObject:[XeniaIOSDisplayRow actionWithTitle:@"Capture Frame for GPU Lab"
                                                 symbol:@"film.stack"
                                                enabled:YES
                                                handler:^{
                                                  [unsafe_self captureFrameTrace];
                                                }]];
  }
  return rows;
}

// The game area on the device's own screen is upright.
- (BOOL)isGameAreaPortrait {
  return self.view.bounds.size.height >= self.view.bounds.size.width;
}

// Fill the screen, or the game's own 16:9 picture. Remembered for upright and for sideways
// screens separately.
- (void)toggleScreenFill {
  const BOOL portrait = [self isGameAreaPortrait];
  XeniaIOSSetScreenFillEnabled(portrait, !XeniaIOSScreenFillEnabled(portrait));
  [self applyMetalViewLayout];
  [self refreshInGameDisplayMenu];
}

- (void)toggleInGameMenuTapped:(UITapGestureRecognizer*)recognizer {
  if (recognizer.state != UIGestureRecognizerStateRecognized) {
    return;
  }
  if (self.launcherOverlayView.hidden == NO || !self.gameRunning || self.presentedViewController) {
    return;
  }

  // If the in-game menu is showing AND the tap landed on one of its buttons,
  // do NOT toggle the menu — let the button handle its own action. Without
  // this guard, opening the Display button's UIMenu (or any other menu-button
  // in the panel) would also dismiss the surrounding in-game menu overlay,
  // leaving the user with a floating UIMenu over empty space and forcing
  // them to tap-to-reopen afterwards. Tap recognizer was originally added
  // with cancelsTouchesInView=NO so the button still receives the tap.
  if (!self.inGameMenuOverlay.hidden) {
    CGPoint tap_in_overlay = [recognizer locationInView:self.inGameMenuOverlay];
    UIView* hit = [self.inGameMenuOverlay hitTest:tap_in_overlay withEvent:nil];
    if (hit && hit != self.inGameMenuOverlay) {
      return;
    }
  }

  // A Mac's click on the game is the game's, as in any Mac window: it never opens the menu (a
  // right-click, Esc or Game ▸ Show Game Menu does) but closes it and gives the keyboard back.
  const BOOL opens = !xe_host_is_mac() || recognizer.buttonMaskRequired == UIEventButtonMaskSecondary;
  if (self.inGameMenuOverlay.hidden) {
    if (opens) {
      [self showInGameMenuOverlayAnimated:YES];
    } else {
      [self reclaimFirstResponder];
    }
  } else {
    [self hideInGameMenuOverlay];
  }
}

- (void)showInGameMenuOverlayAnimated:(BOOL)animated {
  if (!self.inGameMenuOverlay.hidden) {
    return;
  }

  if (touch_layout_edit_mode_active_) {
    [self saveTouchLayoutModelForTitleID:active_game_title_id_];
    [self setTouchLayoutEditModeActive:NO animated:NO];
  }

  [self refreshInGameDisplayMenu];
  // The header names the running game and shows its cover.
  NSString* game_title = [self runningGameDisplayName];
  for (const IOSDiscoveredGame& game : discovered_games_) {
    if (game_title) {
      break;
    }
    if (active_game_title_id_ && game.title_id == active_game_title_id_) {
      game_title =
          game.title.empty() ? ToNSString(game.path.stem().string()) : ToNSString(game.title);
      break;
    }
  }
  if (game_title) {
    self.inGameMenuOverlay.gameTitle = game_title;
  }
  self.inGameMenuOverlay.titleID = active_game_title_id_;
  xe_host_hide_pointer_until_moved(NO);
  [self.inGameMenuOverlay setOverlayVisible:YES animated:animated completion:nil];
  [self.controllerNavigationCoordinator focusDefaultInGameAction];
  [self updateTouchControlsOverlayVisibilityAnimated:NO];
}

- (void)hideInGameMenuOverlay {
  if (self.inGameMenuOverlay.hidden) {
    return;
  }
  [self.inGameMenuOverlay setOverlayVisible:NO
                                   animated:YES
                                 completion:^(__unused BOOL finished) {
                                   // The game has the keys again.
                                   [self reclaimFirstResponder];
                                   [self.controllerNavigationCoordinator refreshInGameFocus];
                                   [self updateTouchControlsOverlayVisibilityAnimated:YES];
                                 }];
}

- (void)setEmulationPausedByUser:(BOOL)paused {
  emulation_paused_by_user_ = paused;
  self.inGameMenuOverlay.emulatorPaused = paused;
  if (self.appContext) {
    self.appContext->SetEmulationPaused(xe::ui::IOSWindowedAppContext::EmulationPauseReason::kUser,
                                        paused ? true : false);
  }
}

- (void)resumeGameTapped:(UIButton*)sender {
  [self hideInGameMenuOverlay];
}

- (void)inGameEditControlsTapped:(UIButton*)sender {
  [self hideInGameMenuOverlay];
  [self setTouchLayoutEditModeActive:YES animated:YES];
}

- (void)inGameAchievementsTapped:(UIButton*)sender {
  [self hideInGameMenuOverlay];
  [self presentAchievementsForUserIndex:0 titleID:active_game_title_id_ completion:nil];
}

- (void)inGameSettingsTapped:(UIButton*)sender {
  [self hideInGameMenuOverlay];
  [self openSettingsTapped:nil];
}

- (XeniaLandscapeNavigationController*)
    presentPauseSheetWithRootController:(UIViewController*)rootController
                          preferredSize:(CGSize)preferredSize
            preventInteractiveDismissal:(BOOL)preventInteractiveDismissal
                             completion:(void (^)(void))completion {
  if (self.gameRunning) {
    gameplay_modal_presentation_pending_ = YES;
    [self updateTouchControlsOverlayVisibilityAnimated:YES];
  }
  XeniaLandscapeNavigationController* nav =
      [[XeniaLandscapeNavigationController alloc] initWithRootViewController:rootController];
  XEConfigureTaskSheet(nav, self.view, preferredSize, preventInteractiveDismissal);
  nav.presentationController.delegate = self;
  UIViewController* presenter = [self topPresentedControllerForModalPresentation] ?: self;
  [presenter presentViewController:nav
                          animated:YES
                        completion:^{
                          gameplay_modal_presentation_pending_ = NO;
                          [self updateTouchControlsOverlayVisibilityAnimated:YES];
                          if (completion) {
                            completion();
                          }
                        }];
  return [nav autorelease];
}

- (void)presentQuickSettings {
  [self hideInGameMenuOverlay];
  // Name the running game so the sheet says which game its changes are saved for.
  NSString* quick_game_title = nil;
  for (const IOSDiscoveredGame& game : discovered_games_) {
    if (game.title_id == active_game_title_id_ && active_game_title_id_ != 0) {
      quick_game_title =
          game.title.empty() ? ToNSString(game.path.stem().string()) : ToNSString(game.title);
      break;
    }
  }
  XeniaIOSQuickSettingsViewController* quickVC =
      [[XeniaIOSQuickSettingsViewController alloc] initWithGameTitleID:active_game_title_id_
                                                             gameTitle:quick_game_title];
  quickVC.appContext = self.appContext;
  [self presentPauseSheetWithRootController:quickVC
                              preferredSize:CGSizeMake(480.0, 560.0)
                preventInteractiveDismissal:NO
                                 completion:nil];
  [quickVC release];
}

- (void)inGameLiveLogTapped:(UIButton*)sender {
  [self hideInGameMenuOverlay];
  XeniaLogViewController* log_vc = [[XeniaLogViewController alloc] init];
  // Log lines are long: a Mac window has the room to keep them on one line.
  [self presentPauseSheetWithRootController:log_vc
                              preferredSize:xe_host_is_mac() ? CGSizeMake(920.0, 640.0)
                                                             : CGSizeMake(560.0, 620.0)
                preventInteractiveDismissal:NO
                                 completion:nil];
  [log_vc release];
}

// With the dashboard as home (boot_to_dashboard), XeniOS opens on it, once.
- (void)startHomeDashboardIfNeeded {
  if (home_dashboard_started_) {
    return;
  }
  home_dashboard_started_ = YES;
  if (!xe::ui::IsIOSDashboardHome() || self.gameRunning || self.gameStopInProgress) {
    return;
  }
  [self launchDashboardAtPath:xe::ui::IOSHomeDashboardPath()];
}

// A game the dashboard started goes back to it, as the game's own exit does.
- (void)exitGameToDashboard {
  [self hideInGameMenuOverlay];
  if (self.gameStopInProgress) {
    return;
  }
  // The one the session started on, or else the home dashboard.
  if (dashboard_session_ && !dashboard_session_path_.empty()) {
    [self launchDashboardAtPath:dashboard_session_path_];
  } else {
    [self launchDashboardAtPath:xe::ui::IOSHomeDashboardPath()];
  }
}

- (void)exitGameTapped:(UIButton*)sender {
  [self hideInGameMenuOverlay];
  if (self.gameStopInProgress) {
    // The "Stopping game..." state is already on screen until teardown finishes.
    return;
  }
  if (!self.appContext) {
    return;
  }

  self.gameStopInProgress = YES;
  self.gameRunning = NO;
  // A guest thread waiting on a message box or a sheet (achievements) would hold up the title's
  // teardown. Answer the prompts first: dismissing one unanswered leaves its thread waiting.
  XeniaCancelGuestAlerts(self);
  if (self.presentedViewController) {
    [self dismissViewControllerAnimated:NO completion:nil];
  }
  self.launcherOverlayView.hidden = NO;
  self.launcherOverlayView.alpha = 1.0;
  [self updateTouchControlsOverlayVisibilityAnimated:YES];
  xe_request_current_orientation(self);
  // Stays up until teardown finishes (showLauncherOverlay or the failure path dismisses it), so
  // the user is not left guessing while the game winds down.
  [self showPersistentStatusToast:NSLocalizedString(@"Stopping game...",
                                                    @"Status while the game is being stopped")
                            style:XeniaIOSStatusToastStyleInfo];

  xe::ui::IOSWindowedAppContext* app_context = self.appContext;
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    BOOL requested_stop = app_context->TerminateCurrentGame() ? YES : NO;
    if (requested_stop) {
      return;
    }
    dispatch_async(dispatch_get_main_queue(), ^{
      self.gameStopInProgress = NO;
      [self dismissStatusToast];
    });
  });
}

- (void)refreshSignedInProfileUI {
  if (!self.appContext) {
    self.launcherOverlayView.actionsEnabled = NO;
    self.launcherOverlayView.alpha = 0.5;
    self.signedInProfileLabel.text = NSLocalizedString(
        @"Profile system unavailable", @"Launcher label: profile services unavailable");
    return;
  }

  self.launcherOverlayView.actionsEnabled = YES;
  self.launcherOverlayView.alpha = 1.0;

  const auto profiles = self.appContext->ListProfiles();
  const xe::ui::IOSProfileSummary* signed_in_profile = nullptr;
  for (const auto& profile : profiles) {
    if (profile.signed_in) {
      signed_in_profile = &profile;
      break;
    }
  }

  [self.launcherOverlayView
      setProfileGamertag:signed_in_profile ? ToNSString(signed_in_profile->gamertag) : nil];
  if (signed_in_profile) {
    self.signedInProfileLabel.text = [NSString
        stringWithFormat:NSLocalizedString(@"Signed in: %@",
                                           @"Launcher label; %@ is the signed-in gamertag"),
                         ToNSString(signed_in_profile->gamertag)];
  } else if (profiles.empty()) {
    self.signedInProfileLabel.text =
        NSLocalizedString(@"No local profile yet", @"Launcher label: no profile exists");
  } else {
    self.signedInProfileLabel.text = NSLocalizedString(
        @"No profile signed in", @"Launcher label: a profile exists but none is signed in");
  }
}

- (void)presentProfileCreateAlert {
  // Under MRC, `__weak` is unavailable; rely on block strong captures.
  // Use `__block` for the alert to avoid a retain-cycle: alert -> action -> handler -> alert.
  __block UIAlertController* create_alert = [UIAlertController
      alertControllerWithTitle:NSLocalizedString(@"Create Profile",
                                                 @"Alert title: create a profile")
                       message:NSLocalizedString(@"Enter a gamertag (1-15 characters).",
                                                 @"Alert message: gamertag rules")
                preferredStyle:UIAlertControllerStyleAlert];
  [create_alert addTextFieldWithConfigurationHandler:^(UITextField* text_field) {
    text_field.placeholder =
        NSLocalizedString(@"Gamertag", @"Placeholder of the gamertag text field");
    text_field.autocapitalizationType = UITextAutocapitalizationTypeWords;
    text_field.autocorrectionType = UITextAutocorrectionTypeNo;
    text_field.clearButtonMode = UITextFieldViewModeWhileEditing;
  }];
  [create_alert
      addAction:[UIAlertAction actionWithTitle:NSLocalizedString(@"Cancel", @"Alert button: cancel")
                                         style:UIAlertActionStyleCancel
                                       handler:nil]];
  [create_alert
      addAction:
          [UIAlertAction
              actionWithTitle:NSLocalizedString(@"Create", @"Alert button: create the profile")
                        style:UIAlertActionStyleDefault
                      handler:^(__unused UIAlertAction* action) {
                        if (!self.appContext) {
                          return;
                        }
                        UITextField* text_field = create_alert.textFields.firstObject;
                        NSString* raw_text = text_field.text ?: @"";
                        NSString* trimmed = [raw_text
                            stringByTrimmingCharactersInSet:[NSCharacterSet
                                                                whitespaceAndNewlineCharacterSet]];
                        if (trimmed.length == 0 || !self.appContext) {
                          return;
                        }
                        auto* app_context = self.appContext;
                        if (!app_context) {
                          return;
                        }
                        NSString* gamertag = [[trimmed copy] autorelease];
                        create_alert = nil;
                        uint64_t xuid =
                            app_context->CreateProfile(std::string([gamertag UTF8String]));
                        if (!xuid) {
                          UIAlertController* failure = [UIAlertController
                              alertControllerWithTitle:NSLocalizedString(
                                                           @"Profile Not Created",
                                                           @"Alert title: profile creation failed")
                                               message:
                                                   NSLocalizedString(
                                                       @"Profile could not be created. Please try "
                                                       @"again.",
                                                       @"Alert message: profile creation failed")
                                        preferredStyle:UIAlertControllerStyleAlert];
                          [failure
                              addAction:[UIAlertAction
                                            actionWithTitle:NSLocalizedString(
                                                                @"OK", @"Alert button: dismiss")
                                                      style:UIAlertActionStyleCancel
                                                    handler:nil]];
                          [self presentViewController:failure animated:YES completion:nil];
                          return;
                        }
                        BOOL signed_in = app_context->SignInProfile(xuid);
                        if (!signed_in) {
                          [self showStatusToast:NSLocalizedString(
                                                    @"Failed to sign in with the new profile.",
                                                    @"Toast: signing in to the new profile failed")
                                          style:XeniaIOSStatusToastStyleError];
                          return;
                        }
                        [self refreshSignedInProfileUI];
                        [self
                            showStatusToast:[NSString
                                                stringWithFormat:NSLocalizedString(
                                                                     @"Signed in as %@.",
                                                                     @"Toast; %@ is the gamertag"),
                                                                 gamertag]
                                      style:XeniaIOSStatusToastStyleSuccess];
                      }]];
  [self presentViewController:create_alert animated:YES completion:nil];
}

- (void)presentSettingsDestinationWithInitialSection:(XeniaSettingsInitialSection)initial_section
                         preventInteractiveDismissal:(BOOL)prevent_interactive_dismissal {
  if (!self.appContext) {
    return;
  }

  if (self.gameRunning) {
    gameplay_modal_presentation_pending_ = YES;
    [self updateTouchControlsOverlayVisibilityAnimated:YES];
  }

  __block XeniaViewController* unsafe_self = self;
  XeniaSettingsStatusHandler status_handler = ^(NSString* status_message) {
    [unsafe_self refreshSignedInProfileUI];
    if (status_message.length > 0) {
      [unsafe_self showStatusToastForMessage:status_message];
    }
  };
  void (^dismissal_handler)(void) = ^{
    gameplay_modal_presentation_pending_ = NO;
    [unsafe_self updateTouchControlsOverlayVisibilityAnimated:YES];
  };
  XeniaSettingsHubActionHandler action_handler = ^(XeniaSettingsHubAction action) {
    [unsafe_self handleSettingsHubAction:action];
  };

  // iPad and Mac: sections and page side by side.
  const BOOL use_workspace =
      UI_USER_INTERFACE_IDIOM() != UIUserInterfaceIdiomPhone &&
      self.traitCollection.horizontalSizeClass != UIUserInterfaceSizeClassCompact;

  UIViewController* destination = nil;
  if (use_workspace) {
    XeniaSettingsWorkspaceViewController* workspace =
        [[XeniaSettingsWorkspaceViewController alloc] initWithAppContext:self.appContext
                                                                onStatus:status_handler
                                                          initialSection:initial_section];
    workspace.dismissalHandler = dismissal_handler;
    workspace.actionHandler = action_handler;
    workspace.noGameRunning = !self.gameRunning;
    destination = workspace;
  } else {
    XeniaSettingsHubViewController* hub =
        [[XeniaSettingsHubViewController alloc] initWithAppContext:self.appContext
                                                          onStatus:status_handler
                                                    initialSection:initial_section];
    hub.showsCloseButton = YES;
    hub.dismissalHandler = dismissal_handler;
    hub.actionHandler = action_handler;
    hub.noGameRunning = !self.gameRunning;
    XeniaLandscapeNavigationController* nav =
        [[XeniaLandscapeNavigationController alloc] initWithRootViewController:hub];
    [hub release];
    // Dark glass whatever the system appearance, as the workspace on iPad.
    nav.overrideUserInterfaceStyle = UIUserInterfaceStyleDark;
    nav.view.backgroundColor = [XeniaTheme bgPrimary];
    destination = nav;
  }

  // A Mac's Settings is a fixed 780 x 520 sheet on the Library window.
  XEConfigureDestinationControllerPresentation(
      destination, self.view,
      xe_host_is_mac()  ? CGSizeMake(780.0, 520.0)
      : use_workspace ? CGSizeMake(920.0, 760.0)
                      : CGSizeMake(620.0, 760.0),
      prevent_interactive_dismissal);
  destination.presentationController.delegate = self;

  UIViewController* presenter = [self topPresentedControllerForModalPresentation] ?: self;
  [presenter presentViewController:destination
                          animated:YES
                        completion:^{
                          gameplay_modal_presentation_pending_ = NO;
                          [self updateTouchControlsOverlayVisibilityAnimated:YES];
                        }];
  [destination release];
}

- (void)openProfileTapped:(UIButton*)sender {
  (void)sender;
  if (!self.appContext) {
    return;
  }

  if (self.gameRunning) {
    gameplay_modal_presentation_pending_ = YES;
    [self updateTouchControlsOverlayVisibilityAnimated:YES];
  }

  __block XeniaViewController* unsafe_self = self;
  IOSProfileStatusHandler status_handler = ^(NSString* status_message) {
    [unsafe_self refreshSignedInProfileUI];
    if (status_message.length > 0) {
      [unsafe_self showStatusToastForMessage:status_message];
    }
  };

  XeniaProfileViewController* profile =
      [[XeniaProfileViewController alloc] initWithAppContext:self.appContext
                                                    onStatus:status_handler];
  profile.showsDismissButton = YES;
  XeniaLandscapeNavigationController* navigation_controller =
      [[XeniaLandscapeNavigationController alloc] initWithRootViewController:profile];
  if (xe_host_is_mac()) {
    // A Mac sheet with its title, Add Profile pull-down and Done inside it: the card's bar
    // would go into the Library window's title bar, away from the card, over a dimmed window.
    XEConfigureDestinationPresentation(navigation_controller, self.view, CGSizeMake(480.0, 520.0),
                                       NO);
    navigation_controller.navigationBar.prefersLargeTitles = NO;
  } else {
    // A glass card from the avatar, like Friends from its pill.
    XEPrepareGlassCard(navigation_controller);
  }
  navigation_controller.presentationController.delegate = self;

  UIViewController* presenter = [self topPresentedControllerForModalPresentation] ?: self;
  [presenter presentViewController:navigation_controller
                          animated:YES
                        completion:^{
                          gameplay_modal_presentation_pending_ = NO;
                          [unsafe_self updateTouchControlsOverlayVisibilityAnimated:YES];
                        }];
  [navigation_controller release];
  [profile release];
}

- (void)dismissPresentedDestinationForSettingsAction:(void (^)(void))completion {
  void (^finish)(void) = ^{
    gameplay_modal_presentation_pending_ = NO;
    [self updateTouchControlsOverlayVisibilityAnimated:YES];
    if (completion) {
      completion();
    }
  };

  if (self.presentedViewController) {
    [self dismissViewControllerAnimated:YES completion:finish];
  } else {
    finish();
  }
}

- (void)handleSettingsHubAction:(XeniaSettingsHubAction)action {
  switch (action) {
    case XeniaSettingsHubActionOpenTouchLayoutLibrary:
      [self presentTouchLayoutLibrarySheet];
      break;
    case XeniaSettingsHubActionChooseGameTouchLayout: {
      __block XeniaViewController* unsafe_self = self;
      [self dismissPresentedDestinationForSettingsAction:^{
        [unsafe_self presentTouchLayoutGamePicker];
      }];
    } break;
    case XeniaSettingsHubActionEditTouchControls: {
      if (!self.gameRunning) {
        XEPresentOKAlert(
            [self topPresentedControllerForModalPresentation] ?: self,
            NSLocalizedString(@"Game Required", @"Alert title: no game running"),
            NSLocalizedString(@"Launch a game before editing the running touch layout.",
                              @"Alert message: touch layout editing needs a running game"));
        return;
      }
      __block XeniaViewController* unsafe_self = self;
      [self dismissPresentedDestinationForSettingsAction:^{
        [unsafe_self inGameEditControlsTapped:nil];
      }];
    } break;
    case XeniaSettingsHubActionImportTouchLayout:
      [self importTouchLayoutFromFile];
      break;
    case XeniaSettingsHubActionExportTouchLayout:
      [self exportCurrentTouchLayout];
      break;
    case XeniaSettingsHubActionResetTouchLayout:
      [self resetToOfficialTouchLayoutPreset];
      break;
    case XeniaSettingsHubActionImportGame:
      // Straight to Files: External Folders is the next row on the same page. A Mac adds games
      // where they are (Add Games…).
      if (xe_host_is_mac()) {
        [self.documentImportCoordinator presentExternalLibraryFolderPicker];
      } else {
        [self.documentImportCoordinator presentGameImportPicker];
      }
      break;
    case XeniaSettingsHubActionRefreshLibrary:
      // Asked for: every folder is listed, not only those whose dates changed.
      xe::ui::RequestIOSLibraryFullListing();
      [self refreshImportedGamesAsync];
      break;
    case XeniaSettingsHubActionConvertLibraryToZar:
      [self.zarConversionCoordinator presentBulkConversionOptionsForGames:discovered_games_];
      break;
    case XeniaSettingsHubActionClearCurrentGameShaderCache:
      [self confirmClearCurrentGameShaderCache];
      break;
    case XeniaSettingsHubActionClearAllShaderCaches:
      [self confirmClearAllShaderCaches];
      break;
    case XeniaSettingsHubActionExportAllSaves: {
      UIViewController* presenter = [self topPresentedControllerForModalPresentation] ?: self;
      xe_present_saves_export(presenter, 0, @"XeniOS", presenter.view);
    } break;
    case XeniaSettingsHubActionNone:
    default:
      break;
  }
}

- (void)confirmClearCurrentGameShaderCache {
  if (!active_game_title_id_) {
    XEPresentOKAlert(
        [self topPresentedControllerForModalPresentation] ?: self,
        NSLocalizedString(@"No Running Game", @"Alert title: no game running"),
        NSLocalizedString(@"Launch a game before clearing the current game's shader cache.",
                          @"Alert message: clearing the shader cache needs a running game"));
    return;
  }

  UIAlertController* confirm = [UIAlertController
      alertControllerWithTitle:NSLocalizedString(
                                   @"Clear Shader Cache?",
                                   @"Alert title: confirm clearing the current game's shader cache")
                       message:
                           NSLocalizedString(
                               @"Delete persistent shaders for the running title. Relaunch the "
                               @"game before testing.",
                               @"Alert message: confirm clearing the current game's shader cache")
                preferredStyle:UIAlertControllerStyleAlert];
  [confirm
      addAction:[UIAlertAction actionWithTitle:NSLocalizedString(@"Cancel", @"Alert button: cancel")
                                         style:UIAlertActionStyleCancel
                                       handler:nil]];
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  [confirm addAction:[UIAlertAction
                         actionWithTitle:NSLocalizedString(
                                             @"Clear",
                                             @"Alert button: confirm clearing the shader cache")
                                   style:UIAlertActionStyleDestructive
                                 handler:^(__unused UIAlertAction* action) {
                                   [unsafe_self clearCurrentGameShaderCache];
                                 }]];
  UIViewController* presenter = [self topPresentedControllerForModalPresentation] ?: self;
  [presenter presentViewController:confirm animated:YES completion:nil];
}

- (void)confirmClearAllShaderCaches {
  UIAlertController* confirm = [UIAlertController
      alertControllerWithTitle:NSLocalizedString(@"Clear All Shader Caches?",
                                                 @"Alert title: confirm clearing all shader caches")
                       message:NSLocalizedString(
                                   @"Delete persistent shader storage for every title. Games, "
                                   @"saves, content, and settings are not removed.",
                                   @"Alert message: confirm clearing all shader caches")
                preferredStyle:UIAlertControllerStyleAlert];
  [confirm
      addAction:[UIAlertAction actionWithTitle:NSLocalizedString(@"Cancel", @"Alert button: cancel")
                                         style:UIAlertActionStyleCancel
                                       handler:nil]];
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  [confirm addAction:[UIAlertAction
                         actionWithTitle:NSLocalizedString(
                                             @"Clear All",
                                             @"Alert button: confirm clearing all shader caches")
                                   style:UIAlertActionStyleDestructive
                                 handler:^(__unused UIAlertAction* action) {
                                   [unsafe_self clearAllShaderCaches];
                                 }]];
  UIViewController* presenter = [self topPresentedControllerForModalPresentation] ?: self;
  [presenter presentViewController:confirm animated:YES completion:nil];
}

- (void)presentShaderCacheResultWithTitle:(NSString*)title
                                  success:(BOOL)success
                                  removed:(uintmax_t)removed
                                    error:(const std::error_code&)error {
  NSString* message = nil;
  if (success) {
    message =
        removed == 0
            ? NSLocalizedString(@"No matching shader cache files were found.",
                                @"Result message: no shader cache files found")
            : [NSString
                  stringWithFormat:NSLocalizedString(
                                       @"Removed %llu cached item(s). Relaunch before testing.",
                                       @"Result message; %llu is the number of items removed"),
                                   static_cast<unsigned long long>(removed)];
  } else {
    message =
        [NSString stringWithFormat:NSLocalizedString(@"Failed to clear shader cache: %s",
                                                     @"Result message; %s is an error description"),
                                   error.message().c_str()];
  }
  XEPresentOKAlert([self topPresentedControllerForModalPresentation] ?: self, title, message);
  [self showStatusToast:message
                  style:(success ? XeniaIOSStatusToastStyleInfo : XeniaIOSStatusToastStyleError)];
}

- (void)clearCurrentGameShaderCache {
  uintmax_t removed = 0;
  std::error_code error;
  BOOL success = xe_ios_clear_title_shaders(active_game_title_id_, &removed, &error) ? YES : NO;
  [self presentShaderCacheResultWithTitle:(success ? NSLocalizedString(
                                                         @"Shader Cache Cleared",
                                                         @"Alert title: shader cache clear result")
                                                   : NSLocalizedString(
                                                         @"Shader Cache Not Cleared",
                                                         @"Alert title: shader cache clear result"))
                                  success:success
                                  removed:removed
                                    error:error];
}

- (void)clearAllShaderCaches {
  uintmax_t removed = 0;
  std::error_code error;
  BOOL success = xe_ios_clear_all_shaders(&removed, &error) ? YES : NO;
  [self
      presentShaderCacheResultWithTitle:(success
                                             ? NSLocalizedString(
                                                   @"Shader Caches Cleared",
                                                   @"Alert title: all shader caches clear result")
                                             : NSLocalizedString(
                                                   @"Shader Caches Not Cleared",
                                                   @"Alert title: all shader caches clear result"))
                                success:success
                                removed:removed
                                  error:error];
}

- (void)presentSystemSigninPromptForUserIndex:(uint32_t)user_index
                                  usersNeeded:(uint32_t)users_needed
                                   completion:(void (^)(BOOL success))completion {
  if (!self.appContext) {
    if (completion) {
      completion(NO);
    }
    return;
  }

  __block BOOL finished = NO;
  void (^finish)(BOOL) = ^(BOOL success) {
    if (finished) {
      return;
    }
    finished = YES;
    [self refreshSignedInProfileUI];
    if (completion) {
      completion(success);
    }
  };

  auto profiles = self.appContext->ListProfiles();
  void (^present_create_alert)(void) = ^{
    if (!self.appContext) {
      finish(NO);
      return;
    }

    // Under MRC, use `__block` to avoid a retain-cycle: alert -> action -> handler -> alert.
    __block UIAlertController* create_alert = [UIAlertController
        alertControllerWithTitle:NSLocalizedString(@"Create Profile",
                                                   @"Alert title: create a profile")
                         message:NSLocalizedString(@"Enter a gamertag (1-15 characters).",
                                                   @"Alert message: gamertag rules")
                  preferredStyle:UIAlertControllerStyleAlert];
    [create_alert addTextFieldWithConfigurationHandler:^(UITextField* text_field) {
      text_field.placeholder =
          NSLocalizedString(@"Gamertag", @"Placeholder of the gamertag text field");
      text_field.autocapitalizationType = UITextAutocapitalizationTypeWords;
      text_field.autocorrectionType = UITextAutocorrectionTypeNo;
      text_field.clearButtonMode = UITextFieldViewModeWhileEditing;
    }];
    [create_alert addAction:[UIAlertAction actionWithTitle:NSLocalizedString(
                                                               @"Cancel", @"Alert button: cancel")
                                                     style:UIAlertActionStyleCancel
                                                   handler:^(__unused UIAlertAction* action) {
                                                     finish(NO);
                                                   }]];
    [create_alert
        addAction:
            [UIAlertAction
                actionWithTitle:NSLocalizedString(@"Create", @"Alert button: create the profile")
                          style:UIAlertActionStyleDefault
                        handler:^(__unused UIAlertAction* action) {
                          UITextField* text_field = create_alert.textFields.firstObject;
                          NSString* raw_text = text_field.text ?: @"";
                          NSString* trimmed =
                              [raw_text stringByTrimmingCharactersInSet:
                                            [NSCharacterSet whitespaceAndNewlineCharacterSet]];
                          if (trimmed.length == 0 || !self.appContext) {
                            finish(NO);
                            return;
                          }
                          auto* app_context = self.appContext;
                          if (!app_context) {
                            finish(NO);
                            return;
                          }
                          NSString* gamertag = [[trimmed copy] autorelease];
                          create_alert = nil;
                          uint64_t xuid =
                              app_context->CreateProfile(std::string([gamertag UTF8String]));
                          if (!xuid) {
                            [self showStatusToast:
                                      NSLocalizedString(
                                          @"Profile could not be created. Please try again.",
                                          @"Toast: profile creation failed")
                                            style:XeniaIOSStatusToastStyleError];
                            finish(NO);
                            return;
                          }
                          BOOL signed_in = app_context->SignInProfile(xuid, user_index);
                          if (signed_in) {
                            [self showStatusToast:
                                      [NSString stringWithFormat:NSLocalizedString(
                                                                     @"Signed in as %@.",
                                                                     @"Toast; %@ is the gamertag"),
                                                                 gamertag]
                                            style:XeniaIOSStatusToastStyleSuccess];
                          } else {
                            [self
                                showStatusToast:NSLocalizedString(
                                                    @"Failed to sign in with the new profile.",
                                                    @"Toast: signing in to the new profile failed")
                                          style:XeniaIOSStatusToastStyleError];
                          }
                          finish(signed_in);
                        }]];

    XeniaPresentGuestPrompt(self, create_alert, ^{
      finish(NO);
    });
  };

  if (profiles.empty()) {
    present_create_alert();
    return;
  }

  NSString* message =
      users_needed == 1
          ? NSLocalizedString(@"Select profile (needs 1 user).",
                              @"Profile picker message when exactly one user is needed")
          : [NSString stringWithFormat:NSLocalizedString(@"Select profile (needs %u users).",
                                                         @"Profile picker message; %u is the "
                                                         @"number of users needed (2 or more)"),
                                       users_needed];
  UIAlertController* sheet = [UIAlertController
      alertControllerWithTitle:NSLocalizedString(@"Select Profile",
                                                 @"Action sheet title: choose a profile")
                       message:message
                preferredStyle:XEActionSheetStyle()];

  [sheet addAction:[UIAlertAction
                       actionWithTitle:NSLocalizedString(@"Create Profile",
                                                         @"Action sheet button: create a profile")
                                 style:UIAlertActionStyleDefault
                               handler:^(__unused UIAlertAction* action) {
                                 present_create_alert();
                               }]];

  for (const auto& profile : profiles) {
    NSString* gamertag = ToNSString(profile.gamertag);
    NSString* title = gamertag;
    if (profile.signed_in) {
      title =
          [NSString stringWithFormat:NSLocalizedString(@"%@ (Signed In)",
                                                       @"Profile picker row; %@ is the gamertag"),
                                     title];
    }
    uint64_t xuid = profile.xuid;
    [sheet addAction:[UIAlertAction actionWithTitle:title
                                              style:UIAlertActionStyleDefault
                                            handler:^(__unused UIAlertAction* action) {
                                              if (!self.appContext) {
                                                finish(NO);
                                                return;
                                              }
                                              BOOL signed_in = self.appContext->SignInProfile(xuid, user_index);
                                              finish(signed_in);
                                            }]];
  }

  [sheet addAction:[UIAlertAction
                       actionWithTitle:NSLocalizedString(@"Cancel", @"Action sheet button: cancel")
                                 style:UIAlertActionStyleCancel
                               handler:^(__unused UIAlertAction* action) {
                                 finish(NO);
                               }]];

  UIPopoverPresentationController* popover = sheet.popoverPresentationController;
  if (popover) {
    popover.sourceView = self.view;
    popover.sourceRect =
        CGRectMake(CGRectGetMidX(self.view.bounds), CGRectGetMidY(self.view.bounds), 1.0, 1.0);
    popover.permittedArrowDirections = 0;
  }

  XeniaPresentGuestPrompt(self, sheet, ^{
    finish(NO);
  });
}

- (void)presentAchievementsForUserIndex:(uint32_t)user_index
                                titleID:(uint32_t)title_id
                             completion:(void (^)(BOOL success))completion {
  if (!self.appContext) {
    if (completion) {
      completion(NO);
    }
    return;
  }

  XeniaAchievementsViewController* achievements_vc =
      [[XeniaAchievementsViewController alloc] initWithAppContext:self.appContext
                                                        userIndex:user_index
                                                          titleID:title_id];
  __block XeniaViewController* unsafe_self = self;
  // A guest showing the achievements UI waits until the player closes it. Answer it once: when
  // the sheet closes, or as failed if UIKit never shows it.
  __block BOOL answered = NO;
  void (^answer)(BOOL) = [[^(BOOL closed) {
    if (!answered) {
      answered = YES;
      if (completion) {
        completion(closed);
      }
    }
  } copy] autorelease];
  achievements_vc.dismissalHandler = ^{
    [unsafe_self updateTouchControlsOverlayVisibilityAnimated:YES];
    answer(YES);
  };
  UINavigationController* nav = [self presentPauseSheetWithRootController:achievements_vc
                                                            preferredSize:CGSizeMake(560.0, 620.0)
                                              preventInteractiveDismissal:NO
                                                               completion:nil];
  [achievements_vc release];
  [nav retain];
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, int64_t(1.5 * NSEC_PER_SEC)),
                 dispatch_get_main_queue(), ^{
                   if (!nav.presentingViewController) {
                     answer(NO);
                   }
                   [nav release];
                 });
}

- (void)presentAchievementNotification:(const xe::ui::AchievementNotificationPayload&)payload {
  [self.achievementNotificationPresenter presentPayload:payload inView:self.view];
}

- (void)presentSystemKeyboardPromptWithTitle:(NSString*)title
                                 description:(NSString*)description
                                 defaultText:(NSString*)default_text
                                  completion:(void (^)(BOOL cancelled, NSString* text))completion {
  [self presentSystemKeyboardPromptWithTitle:title
                                 description:description
                                 defaultText:default_text
                                   maxLength:0
                                  completion:completion];
}

- (void)presentSystemKeyboardPromptWithTitle:(NSString*)title
                                 description:(NSString*)description
                                 defaultText:(NSString*)default_text
                                   maxLength:(NSUInteger)max_length
                                  completion:(void (^)(BOOL cancelled, NSString* text))completion {
  __block UIAlertController* alert = [UIAlertController
      alertControllerWithTitle:title.length ? title
                                            : NSLocalizedString(
                                                  @"Input Required",
                                                  @"Fallback alert title for a guest text prompt")
                       message:description
                preferredStyle:UIAlertControllerStyleAlert];
  [alert addTextFieldWithConfigurationHandler:^(UITextField* text_field) {
    text_field.text = default_text ?: @"";
    text_field.autocapitalizationType = UITextAutocapitalizationTypeNone;
    text_field.autocorrectionType = UITextAutocorrectionTypeNo;
    text_field.clearButtonMode = UITextFieldViewModeWhileEditing;
    if (max_length) {
      XeniaLimitTextFieldLength(text_field, max_length);
    }
  }];

  [alert
      addAction:[UIAlertAction actionWithTitle:NSLocalizedString(@"Cancel", @"Alert button: cancel")
                                         style:UIAlertActionStyleCancel
                                       handler:^(__unused UIAlertAction* action) {
                                         if (completion) {
                                           completion(YES, @"");
                                         }
                                       }]];
  UIAlertAction* ok_action =
      [UIAlertAction actionWithTitle:NSLocalizedString(@"OK", @"Alert button: confirm")
                               style:UIAlertActionStyleDefault
                             handler:^(__unused UIAlertAction* action) {
                               UITextField* text_field = alert.textFields.firstObject;
                               NSString* text = text_field.text ?: @"";
                               if (completion) {
                                 completion(NO, text);
                               }
                             }];
  [alert addAction:ok_action];
  // So Return submits.
  alert.preferredAction = ok_action;

  XeniaPresentGuestPrompt(self, alert, ^{
    if (completion) {
      completion(YES, @"");
    }
  });
}

- (void)updateJITStatusIndicator {
  [self.launcherOverlayView setJITAcquired:self.jitAcquired];
  if (self.jitAcquired) {
    [self.launcherOverlayView
        setJITStatusText:NSLocalizedString(@"JIT Enabled", @"Launcher status: JIT is enabled")];
  } else if ([XeniaIOSBuiltInJIT shared].running && self.builtInJITStatusText.length) {
    [self.launcherOverlayView setJITStatusText:self.builtInJITStatusText];
  } else if ([self shouldTryBuiltInJITAutomatically]) {
    [self.launcherOverlayView
        setJITStatusText:NSLocalizedString(
                             @"Turns on when you start a game.",
                             @"Launcher status: built-in JIT is set up and JIT is not on yet")];
  } else if (XeCanInterpret()) {
    [self.launcherOverlayView setJITStatusText:xe_jit_waiting_status_message()];
  } else if (self.jitTurnedOff) {
    [self.launcherOverlayView
        setJITStatusText:NSLocalizedString(
                             @"Reconnect StikDebug.",
                             @"Launcher status: the JIT tool detached after JIT was turned on")];
  } else if (self.jitPollTimedOut) {
    [self.launcherOverlayView
        setJITStatusText:NSLocalizedString(
                             @"Try again in StikDebug.",
                             @"Launcher status: JIT is unavailable")];
  } else {
    [self.launcherOverlayView setJITStatusText:xe_jit_waiting_status_message()];
  }
}

- (void)updateJITAvailabilityUI {
  [self.launcherOverlayView setJITAcquired:self.jitAcquired];
}

- (void)updateMemoryEntitlementStatusUI {
  BOOL enabled = xe_has_increased_memory_limit_entitlement();
  BOOL previous_enabled = self.memoryEntitlementEnabled;
  self.memoryEntitlementEnabled = enabled;
  [self.launcherOverlayView
      setMemoryEntitlementStatusText:enabled ? @""
                                             : xe_memory_entitlement_missing_status_message()];
  [self.launcherOverlayView setMemoryEntitlementEnabled:enabled];
  if (previous_enabled != enabled) {
    XELOGI("iOS signing: runtime increased-memory-limit entitlement {}", enabled);
  }
}

- (std::filesystem::path)importedGamesDirectory {
  return IOSImportedGamesDirectory();
}

- (std::filesystem::path)importGameIntoLibrary:(NSURL*)source_url error:(NSError**)error {
  return ImportGameIntoIOSLibrary(source_url, error);
}

- (void)refreshImportedGamesAsync {
  [self refreshImportedGamesAsyncWithCompletion:nil];
}

- (void)refreshImportedGamesAsyncWithCompletion:(void (^)(void))completion {
  if (!completion) {
    [self refreshImportedGamesAsyncWithScannedGamesCompletion:nil];
    return;
  }
  void (^completion_copy)(void) = [completion copy];
  [self refreshImportedGamesAsyncWithScannedGamesCompletion:^(
            const std::vector<IOSDiscoveredGame>& games) {
    (void)games;
    if (completion_copy) {
      completion_copy();
      [completion_copy release];
    }
  }];
}

- (void)refreshImportedGamesAsyncWithScannedGamesCompletion:
    (void (^)(const std::vector<IOSDiscoveredGame>& games))completion {
  if (self.gameRunning && !completion) {
    // It would take the network link from the game. One runs when the game ends.
    return;
  }
  static std::atomic<uint64_t> newest_refresh = 0;
  const uint64_t refresh = ++newest_refresh;
  library_left_since_scan_ = NO;
  // The scan names what it can without reading; the names it can't are read after it.
  [self stopFillingLibraryNames];
  if (!library_scan_stop_ || *library_scan_stop_) {
    library_scan_stop_ = std::make_shared<std::atomic<bool>>(false);
  }
  const std::shared_ptr<std::atomic<bool>> stop = library_scan_stop_;
  // One scan at a time: two take twice as long on a network folder.
  static dispatch_queue_t scan_queue = dispatch_queue_create(
      "jp.xenios.library-scan",
      dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INITIATED, 0));
  NSString* names_path = @((xe_get_ios_caches_path() / "title-names.plist").c_str());
  // Parsed on the scan queue below, not here: the plist read must stay off the main thread.
  NSString* names_path_copy = [names_path copy];
  void (^completion_copy)(const std::vector<IOSDiscoveredGame>&) = [completion copy];

  __unsafe_unretained XeniaViewController* unsafe_self = self;
  xe::ui::IOSWindowedAppContext* app_context = self.appContext;
  dispatch_async(scan_queue, ^{
    if (refresh != newest_refresh && !completion_copy) {
      // The refresh asked for after this one, while another scan ran, covers it.
      [names_path_copy release];
      return;
    }
    // The library's patch checks wait while a scan reads the drives.
    if (app_context) {
      app_context->SetLibraryScanRunning(true);
    }
    NSDictionary* title_name_cache =
        [[NSDictionary dictionaryWithContentsOfFile:names_path_copy] retain];
    [names_path_copy release];
    const auto progress = [unsafe_self](const std::vector<IOSDiscoveredGame>& games,
                                        bool partial) {
      auto* found_games = new std::vector<IOSDiscoveredGame>(games);
      dispatch_async(dispatch_get_main_queue(), ^{
        std::unique_ptr<std::vector<IOSDiscoveredGame>> found_games_owner(found_games);
        if (partial) {
          // Only the games not shown yet: the ones shown keep their names and discs until the
          // scan is done.
          const size_t shown = unsafe_self->discovered_games_.size();
          std::set<uint32_t> shown_title_ids;
          std::set<std::filesystem::path> shown_paths;
          for (const IOSDiscoveredGame& game : unsafe_self->discovered_games_) {
            shown_title_ids.insert(game.title_id);
            shown_paths.insert(game.path);
          }
          for (IOSDiscoveredGame& game : *found_games) {
            if (!shown_paths.contains(game.path) &&
                !(game.title_id && shown_title_ids.contains(game.title_id))) {
              shown_title_ids.insert(game.title_id);
              unsafe_self->discovered_games_.push_back(std::move(game));
            }
          }
          if (unsafe_self->discovered_games_.size() != shown) {
            [unsafe_self finishImportedGamesRefresh];
          }
          return;
        }
        xe::ui::AddMissingIOSGames(unsafe_self->discovered_games_, found_games);
        unsafe_self->discovered_games_ = std::move(*found_games);
        [unsafe_self finishImportedGamesRefresh];
      });
    };
    bool complete = false;
    auto* scanned_games = new std::vector<IOSDiscoveredGame>(
        ScanIOSGameLibrary(title_name_cache, *stop, &complete, progress));
    [title_name_cache release];
    // Scans end in the order they were asked for, so each is the newest result.
    dispatch_async(dispatch_get_main_queue(), ^{
      unsafe_self->discovered_games_ = std::move(*scanned_games);
      delete scanned_games;
      [unsafe_self finishImportedGamesRefresh];
      if (app_context) {
        app_context->SetLibraryScanRunning(false);
      }
      // The scan at launch starts before the view controller has its app context; the check
      // asks for the context now.
      if (complete && !*stop) {
        [unsafe_self checkLibraryPatches];
      }
      XELOGI("iOS library: showing {} games", unsafe_self->discovered_games_.size());
      if (unsafe_self->library_saved_shown_count_ != SIZE_MAX) {
        XELOGI("iOS library: showed {} saved games {} ms after launch (read from {} ms)",
               unsafe_self->library_saved_shown_count_, unsafe_self->library_saved_shown_ms_,
               unsafe_self->library_saved_read_from_ms_);
        unsafe_self->library_saved_shown_count_ = SIZE_MAX;
      }
      // The Storage screen reads the saved list, which the scan updated.
      [[NSNotificationCenter defaultCenter] postNotificationName:XeniaStorageDidChangeNotification
                                                          object:nil];
      [unsafe_self scheduleLibraryRetryAfterScanComplete:complete stopped:*stop];
      if (!*stop) {
        [unsafe_self fillLibraryNames];
      }
      // Prune covers against a finished scan only. The saved list shown at launch can be
      // missing games, and their covers would be deleted.
      if (!unsafe_self->pruned_game_art_ && complete) {
        unsafe_self->pruned_game_art_ = YES;
        NSMutableSet<NSNumber*>* keep = [NSMutableSet set];
        for (const IOSDiscoveredGame& game : unsafe_self->discovered_games_) {
          [keep addObject:@(game.title_id)];
        }
        xe_prune_game_art_cache(keep);
      }
      if (completion_copy) {
        completion_copy(unsafe_self->discovered_games_);
      }
      [completion_copy release];
    });
    // Refresh the cached folder availability while still off the main thread, and after the games
    // are shown: a server that doesn't answer holds this up.
    xe::ui::ListIOSExternalLibraryLocations();
  });
}

// After a scan that couldn't read a folder (not one that was stopped), scans again in
// 20 s, then 40 s, up to 5 minutes, while the library is on screen. Each costs at most a quick
// check of the server (ScanIOSGameLibrary) until the server answers.
- (void)scheduleLibraryRetryAfterScanComplete:(bool)complete stopped:(bool)stopped {
  if (complete) {
    library_retry_delay_ = 0;
    return;
  }
  if (stopped || library_retry_pending_) {
    return;
  }
  library_retry_delay_ = library_retry_delay_ > 0 ? MIN(library_retry_delay_ * 2, 300.0) : 20.0;
  library_retry_pending_ = YES;
  XELOGI("LibraryScan: retry in {} s (a folder couldn't be read)",
         static_cast<int>(library_retry_delay_));
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW,
                               static_cast<int64_t>(library_retry_delay_ * NSEC_PER_SEC)),
                 dispatch_get_main_queue(), ^{
                   unsafe_self->library_retry_pending_ = NO;
                   // A Mac's window can show the library while another app is in front.
                   if (!unsafe_self.gameRunning && !unsafe_self.launcherOverlayView.hidden &&
                       (xe_host_is_mac() || UIApplication.sharedApplication.applicationState ==
                                                UIApplicationStateActive)) {
                     [unsafe_self refreshImportedGamesAsync];
                   }
                 });
}

- (void)stopFillingLibraryNames {
  if (library_names_stop_) {
    *library_names_stop_ = true;
    library_names_stop_.reset();
  }
}

// Reads, behind everything else, the names games give themselves (on a server only for those
// the title database doesn't know), and renames their tiles where they are. Never while a game runs: a launch, the
// app going to the background and the next scan stop it; the next scan's end starts it again,
// and what it read is kept (FillIOSGameNames).
- (void)fillLibraryNames {
  [self stopFillingLibraryNames];
  if (self.gameRunning ||
      UIApplication.sharedApplication.applicationState != UIApplicationStateActive) {
    return;
  }
  library_names_stop_ = std::make_shared<std::atomic<bool>>(false);
  const std::shared_ptr<std::atomic<bool>> stop = library_names_stop_;
  auto* games = new std::vector<IOSDiscoveredGame>(discovered_games_);
  static dispatch_queue_t names_queue = dispatch_queue_create(
      "jp.xenios.library-names",
      dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_BACKGROUND, 0));
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  dispatch_async(names_queue, ^{
    std::unique_ptr<std::vector<IOSDiscoveredGame>> games_owner(games);
    xe::ui::FillIOSGameNames(*games, *stop, [unsafe_self, stop](const IOSDiscoveredGame& named) {
      auto* renamed = new IOSDiscoveredGame(named);
      dispatch_async(dispatch_get_main_queue(), ^{
        std::unique_ptr<IOSDiscoveredGame> renamed_owner(renamed);
        if (*stop) {
          return;
        }
        for (IOSDiscoveredGame& game : unsafe_self->discovered_games_) {
          if (game.path == renamed->path) {
            game.title = renamed->title;
            game.title_source = renamed->title_source;
            // In place: the list is sorted again by the next scan.
            [unsafe_self refreshLauncherGameSnapshots];
            break;
          }
        }
      });
    });
  });
}

// The copy each title's cover stands for (its first in the library), for its chips: read off the
// main thread, so swapped whole.
- (std::string)copyPathForTitleId:(uint32_t)title_id {
  std::lock_guard<std::mutex> lock(title_copies_mutex_);
  if (!title_copies_) {
    return {};
  }
  const auto it = title_copies_->find(title_id);
  return it != title_copies_->end() ? it->second : std::string();
}

- (void)updateTitleCopies {
  auto copies = std::make_shared<std::map<uint32_t, std::string>>();
  for (const IOSDiscoveredGame& game : discovered_games_) {
    if (game.title_id) {
      copies->emplace(game.title_id, game.path.string());
    }
  }
  std::lock_guard<std::mutex> lock(title_copies_mutex_);
  title_copies_ = std::move(copies);
}

// Checks every copy of the library against its patches in the background (a few at a time, while
// no game runs and no scan reads), and gives a title new chips when its result changes.
- (void)checkLibraryPatches {
  if (!self.appContext) {
    return;
  }
  std::vector<std::string> copies;
  for (const IOSDiscoveredGame& game : discovered_games_) {
    if (game.title_id) {
      copies.push_back(game.path.string());
    }
  }
  self.appContext->CheckLibraryPatches(std::move(copies), [](uint32_t title_id) {
    [[NSNotificationCenter defaultCenter] postNotificationName:XeniaGamePatchesDidChangeNotification
                                                        object:@(title_id)];
  });
}

- (void)finishImportedGamesRefresh {
  [self applyCompatDataToDiscoveredGames];
  SortDiscoveredGames(&discovered_games_);
  [self updateTitleCopies];
  // The dashboard lists the library as its games.
  xe::ui::PublishIOSLibraryToDashboard(discovered_games_);

  [self refreshLauncherGameSnapshots];
  NSInteger focused_game_index = self.controllerNavigationCoordinator.focusedGameIndex;
  if (discovered_games_.empty()) {
    focused_game_index = -1;
  } else if (focused_game_index < 0 ||
             focused_game_index >= [self.launcherOverlayView libraryItemCount]) {
    focused_game_index = 0;
  }
  [self.controllerNavigationCoordinator setFocusedGameIndex:focused_game_index scroll:NO];
  [self.controllerNavigationCoordinator refreshLauncherFocus];
}

- (void)applyCompatDataToDiscoveredGames {
  ApplyIOSCompatibilityDataToDiscoveredGames(compat_data_, &discovered_games_);
}

- (void)playWithoutJITAtPath:(const std::filesystem::path&)path
                  displayName:(NSString*)displayName {
  // A JIT handoff that completes later must not launch the same title again.
  pending_external_launch_path_.clear();
  ClearPendingExternalLaunchPathPreference();
  // A paired device can still be used without a helper. Don't interrupt
  // the next launch with an attachment or a trip to another app.
  SetUserDefaultBool(kXeniaAutoBuiltInJITPreferenceKey, false);
  SetUserDefaultBool(kXeniaAutoOpenStikDebugOnLaunchPreferenceKey, false);
  SetUserDefaultBool(kXeniaPendingStikDebugAutomationPromptPreferenceKey, false);
  SetUserDefaultBool(kXeniaInterpreterNoticeAccepted, true);
  [self updateJITStatusIndicator];
  [self launchGameAtPath:path displayName:displayName];
}

- (void)offerInterpreterForLaunchPath:(const std::filesystem::path&)path
                          displayName:(NSString*)displayName {
  const std::filesystem::path launch_path = path;
  UIAlertController* alert = [UIAlertController
      alertControllerWithTitle:NSLocalizedString(@"Play Without JIT?", @"Interpreter choice title")
                       message:NSLocalizedString(
                                   @"Games run more slowly with the interpreter, and some may not "
                                   @"work. You can turn on JIT later from the library.",
                                   @"Interpreter performance and compatibility warning")
                preferredStyle:UIAlertControllerStyleAlert];
  UIAlertAction* play = [UIAlertAction
      actionWithTitle:NSLocalizedString(@"Play with Interpreter", @"Start without JIT")
                style:UIAlertActionStyleDefault
              handler:^(__unused UIAlertAction* action) {
                [self playWithoutJITAtPath:launch_path displayName:displayName];
              }];
  [alert addAction:play];
  alert.preferredAction = play;
  [alert addAction:[UIAlertAction
                       actionWithTitle:NSLocalizedString(@"Set Up JIT", @"Open the JIT setup sheet")
                                 style:UIAlertActionStyleDefault
                               handler:^(__unused UIAlertAction* action) {
                                 [self presentJITRequiredAlertForLaunchPath:launch_path
                                                                displayName:displayName];
                               }]];
  [alert addAction:[UIAlertAction actionWithTitle:NSLocalizedString(@"Cancel", @"Cancel launch")
                                            style:UIAlertActionStyleCancel
                                          handler:nil]];
  UIViewController* presenter = [self topPresentedControllerForModalPresentation] ?: self;
  [presenter presentViewController:alert animated:YES completion:nil];
}

- (void)presentJITRequiredAlertForLaunchPath:(const std::filesystem::path&)gamePath
                                 displayName:(NSString*)displayName {
  [self presentJITRequiredAlertForLaunchPath:gamePath displayName:displayName startPairing:NO];
}

- (void)presentJITRequiredAlertForLaunchPath:(const std::filesystem::path&)gamePath
                                 displayName:(NSString*)displayName
                                startPairing:(BOOL)startPairing {
  NSString* launch_path_string = gamePath.empty() ? nil : ToNSString(gamePath.string());
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  XeniaIOSJITSheetViewController* sheet =
      [[XeniaIOSJITSheetViewController alloc] initWithGameTitle:displayName
          openStikDebug:^{
            std::filesystem::path launch_path;
            if (launch_path_string.length > 0) {
              launch_path = std::filesystem::path(launch_path_string.UTF8String);
            }
            const std::filesystem::path* launch_path_ptr =
                launch_path.empty() ? nullptr : &launch_path;
            if ([unsafe_self requestStikDebugJITHandoffForPendingLaunchPath:launch_path_ptr
                                                          requirePreference:NO
                                               promptForAutomationOnSuccess:YES]) {
              unsafe_self->pending_external_launch_path_ = launch_path;
            }
          }
          turnOnBuiltIn:^{
            std::filesystem::path launch_path;
            if (launch_path_string.length > 0) {
              launch_path = std::filesystem::path(launch_path_string.UTF8String);
            }
            [unsafe_self
                requestBuiltInJITForPendingLaunchPath:launch_path.empty() ? nullptr : &launch_path];
          }];
  UIViewController* presenter = [self topPresentedControllerForModalPresentation] ?: self;
  [presenter presentViewController:sheet
                          animated:YES
                        completion:^{
                          if (startPairing) {
                            [sheet beginPairingIfNeeded];
                          }
                        }];
  [sheet release];
}

- (void)presentJITTurnedOffAlertForLaunchPath:(const std::filesystem::path&)gamePath
                                  displayName:(NSString*)displayName {
  const BOOL built_in = [XeniaIOSBuiltInJIT isReadyToUse];
  if (!built_in) {
    // Once JIT is back, however the user turns it on, offer to open StikDebug automatically.
    SetUserDefaultBool(kXeniaPendingStikDebugAutomationPromptPreferenceKey, true);
  }
  NSString* launch_path_string = gamePath.empty() ? nil : ToNSString(gamePath.string());
  UIAlertController* alert = [UIAlertController
      alertControllerWithTitle:NSLocalizedString(
                                   @"JIT Was Turned Off",
                                   @"Alert title: the JIT tool detached before the game started")
                       message:built_in
                                   ? NSLocalizedString(
                                         @"JIT was turned off before the game started. Check "
                                         @"that LocalDevVPN is connected, then start the game "
                                         @"again.",
                                         @"Alert message: built-in JIT detached before the game "
                                         @"started")
                                   : NSLocalizedString(
                                         @"JIT was turned off before the game started. Open "
                                         @"StikDebug, enable JIT for XeniOS again, and keep it "
                                         @"connected until the game is running. If it happens "
                                         @"again, update StikDebug or turn on Always Run Scripts "
                                         @"in its settings.",
                                         @"Alert message: the JIT tool detached before the game "
                                         @"started")
                preferredStyle:UIAlertControllerStyleAlert];
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  [alert addAction:[UIAlertAction
                       actionWithTitle:NSLocalizedString(@"Set Up JIT",
                                                         @"Alert button: opens the JIT setup sheet")
                                 style:UIAlertActionStyleDefault
                               handler:^(__unused UIAlertAction* action) {
                                 std::filesystem::path launch_path;
                                 if (launch_path_string.length > 0) {
                                   launch_path =
                                       std::filesystem::path(launch_path_string.UTF8String);
                                 }
                                 [unsafe_self presentJITRequiredAlertForLaunchPath:launch_path
                                                                       displayName:displayName];
                               }]];
  [alert addAction:[UIAlertAction actionWithTitle:NSLocalizedString(@"OK", @"Alert button: dismiss")
                                            style:UIAlertActionStyleCancel
                                          handler:nil]];
  UIViewController* presenter = [self topPresentedControllerForModalPresentation] ?: self;
  [presenter presentViewController:alert animated:YES completion:nil];
}

- (void)presentMemoryEntitlementWarningForLaunchPath:(const std::filesystem::path&)gamePath
                                         displayName:(NSString*)displayName {
  NSString* launch_path_string = gamePath.empty() ? nil : ToNSString(gamePath.string());
  NSString* message = xe_memory_entitlement_not_detected_guidance_message();
  if (displayName.length > 0) {
    message = [NSString
        stringWithFormat:NSLocalizedString(
                             @"%1$@\n\nYou can still try launching %2$@, but it may crash.",
                             @"Alert message; %1$@ is the guidance text, %2$@ the game title"),
                         message, displayName];
  }

  UIAlertController* alert = [UIAlertController
      alertControllerWithTitle:NSLocalizedString(
                                   @"Memory Entitlement Missing",
                                   @"Alert title: the increased memory entitlement is missing")
                       message:message
                preferredStyle:UIAlertControllerStyleAlert];
  [alert addAction:[UIAlertAction actionWithTitle:NSLocalizedString(
                                                      @"Launch Anyway",
                                                      @"Alert button: launch despite the warning")
                                            style:UIAlertActionStyleDefault
                                          handler:^(__unused UIAlertAction* action) {
                                            std::filesystem::path launch_path;
                                            if (launch_path_string.length > 0) {
                                              launch_path = std::filesystem::path(
                                                  launch_path_string.UTF8String);
                                            }
                                            [self launchGameAtPath:launch_path
                                                                 displayName:displayName
                                                skipMemoryEntitlementWarning:YES];
                                          }]];
  [alert addAction:[UIAlertAction actionWithTitle:NSLocalizedString(@"OK", @"Alert button: dismiss")
                                            style:UIAlertActionStyleCancel
                                          handler:nil]];
  [self presentViewController:alert animated:YES completion:nil];
}

- (void)launchGameAtStartupPath:(NSString*)path {
  const std::filesystem::path game_path([path UTF8String]);
  [self launchGameAtPath:game_path displayName:[self launchNameForGamePath:game_path]];
}

// The name the game menu shows: the library's, else the title database's, else the folder's for
// a bare executable ("default.xex" names nothing).
- (NSString*)menuTitleForDisplayName:(NSString*)display_name
                             titleID:(uint32_t)title_id
                                path:(const std::filesystem::path&)path {
  const BOOL bare_file =
      !display_name.length || [display_name.pathExtension.lowercaseString isEqualToString:@"xex"];
  if (!bare_file) {
    return display_name;
  }
  if (const xe::app::GameTitleInfo* info = xe::app::GetGameTitleInfo(title_id)) {
    if (!info->name.empty()) {
      return ToNSString(info->name);
    }
  }
  const std::string folder = path.parent_path().filename().string();
  return folder.empty() || xe_is_content_hash_name(folder) ? display_name : ToNSString(folder);
}

- (NSString*)displayNameForGamePath:(const std::filesystem::path&)game_path {
  for (const IOSDiscoveredGame& game : discovered_games_) {
    if (game.path == game_path) {
      return ToNSString(game.title);
    }
    for (const auto& disc : game.discs) {
      if (disc.path == game_path) {
        return ToNSString(game.title);
      }
    }
  }
  return nil;
}

// The name a launch shows for a path: the library's; else the game's own (its package header or
// executable, the title database); else the file's name, unless that is a content package's hash,
// which shows no name.
- (NSString*)launchNameForGamePath:(const std::filesystem::path&)game_path {
  if (NSString* name = [self displayNameForGamePath:game_path]; name.length) {
    return name;
  }
  IOSDiscoveredGame game;
  if (BuildDiscoveredGameFromPath(game_path, &game) && !game.title.empty() &&
      game.title_source != xe::app::GameTitleSource::kFileName) {
    return ToNSString(game.title);
  }
  const std::string file_name = game_path.filename().string();
  return xe_is_content_hash_name(file_name) ? @"" : ToNSString(file_name);
}

- (BOOL)findDiscoveredGameWithTitleID:(uint32_t)title_id
                               system:(const xe::ui::IOSGameSystem*)system_filter
                                 path:(std::filesystem::path*)path_out
                          displayName:(NSString**)display_name_out {
  if (!title_id || !path_out) {
    return NO;
  }

  auto find_match = [&]() -> const IOSDiscoveredGame* {
    for (const IOSDiscoveredGame& game : discovered_games_) {
      if (game.title_id == title_id && (!system_filter || game.system == *system_filter)) {
        return &game;
      }
    }
    return nullptr;
  };

  const IOSDiscoveredGame* match = find_match();
  if (!match) {
    return NO;
  }

  *path_out = match->path;
  if (display_name_out) {
    *display_name_out = ToNSString(match->title);
  }
  return YES;
}

- (BOOL)requestStikDebugJITHandoffForPendingLaunchPath:(const std::filesystem::path*)launch_path
                                     requirePreference:(BOOL)require_preference
                          promptForAutomationOnSuccess:(BOOL)prompt_for_automation {
  if (require_preference &&
      !GetUserDefaultBool(kXeniaAutoOpenStikDebugOnLaunchPreferenceKey, false)) {
    XELOGI("iOS: Automatic StikDebug handoff skipped (disabled)");
    return NO;
  }
  if (self.gameRunning || self.gameStopInProgress) {
    XELOGI("iOS: Automatic StikDebug handoff skipped (game already running)");
    return NO;
  }
  // Don't bounce through StikDebug while a touch layout install confirm is
  // pending. Layouts don't need JIT, and the app-switch round-trip kills the
  // modal before the user can act on it. The handoff gets re-evaluated once
  // the install confirm is dismissed.
  if ([self.touchLayoutCoordinator hasPendingInstall]) {
    XELOGI("iOS: Automatic StikDebug handoff deferred (touch layout install pending)");
    return NO;
  }
  const BOOL has_pending_launch = launch_path && !launch_path->empty();
  // A tool that detached leaves JIT acquired but unusable; hand off again, but
  // unless a game waits, not to one that left without preparing the code region.
  if ([self noteJITTurnedOff] && require_preference && !has_pending_launch && handed_off_to_tool_) {
    XELOGI("iOS: Automatic StikDebug handoff skipped (the tool left before JIT could be used)");
    return NO;
  }
  if (self.jitAcquired || XeJITUsable()) {
    if (!self.jitAcquired) {
      [self onJITAcquired];
    }
    XELOGI("iOS: Automatic StikDebug handoff skipped (JIT already available)");
    return NO;
  }

  const double now = GetUnixTimeSeconds();
  const double last_attempt =
      GetUserDefaultDouble(kXeniaLastAutoStikDebugAttemptTimestampPreferenceKey, 0.0);
  if (require_preference && last_attempt > 0.0 &&
      (now - last_attempt) < kXeniaAutoStikDebugCooldownSeconds) {
    XELOGI("iOS: Skipping automatic StikDebug handoff (cooldown active)");
    return NO;
  }

  NSString* bundle_identifier = NSBundle.mainBundle.bundleIdentifier;
  NSURL* stikdebug_url = xe_stikdebug_enable_jit_url_for_bundle_identifier(bundle_identifier);
  if (!stikdebug_url) {
    XELOGW("iOS: Unable to build StikDebug JIT handoff URL");
    return NO;
  }

  UIApplication* application = [UIApplication sharedApplication];
  if (![application canOpenURL:stikdebug_url]) {
    XELOGW("iOS: StikDebug URL scheme unavailable");
    if (!require_preference || !XeCanInterpret()) {
      [self presentLaunchProblemAlertWithMessage:NSLocalizedString(
          @"StikDebug is not installed or unavailable.",
          @"Alert message: StikDebug is unavailable")];
    }
    if (launch_path && !launch_path->empty()) {
      ClearPendingExternalLaunchPathPreference();
    }
    return NO;
  }

  if (launch_path && !launch_path->empty()) {
    StorePendingExternalLaunchPathPreference(*launch_path);
  }
  if (prompt_for_automation) {
    SetUserDefaultBool(kXeniaPendingStikDebugAutomationPromptPreferenceKey, true);
  }

  SetUserDefaultDouble(kXeniaLastAutoStikDebugAttemptTimestampPreferenceKey, now);
  [self showStatusToast:has_pending_launch
                            ? NSLocalizedString(@"Opening StikDebug to enable JIT...",
                                                @"Toast: opening StikDebug before a launch")
                            : NSLocalizedString(@"Opening StikDebug for JIT...",
                                                @"Toast: opening StikDebug")
                  style:XeniaIOSStatusToastStyleInfo];
  handed_off_to_tool_ = YES;
  XELOGI("iOS: Opening StikDebug handoff URL {}", stikdebug_url.absoluteString.UTF8String);

  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.15 * NSEC_PER_SEC)),
                 dispatch_get_main_queue(), ^{
                   [application openURL:stikdebug_url
                       options:@{}
                       completionHandler:^(BOOL success) {
                         if (!success) {
                           XELOGW("iOS: Failed to open StikDebug handoff URL");
                           if (!require_preference || !XeCanInterpret()) {
                             [self presentLaunchProblemAlertWithMessage:NSLocalizedString(
                                 @"Failed to open StikDebug.",
                                 @"Alert message: could not open StikDebug")];
                           }
                           if (has_pending_launch) {
                             ClearPendingExternalLaunchPathPreference();
                           }
                           if (prompt_for_automation) {
                             SetUserDefaultBool(kXeniaPendingStikDebugAutomationPromptPreferenceKey,
                                                false);
                           }
                         }
                       }];
                 });
  return YES;
}

// Turns JIT on through the helper XeniOS carries, and starts `launch_path` once it is on.
// Returns YES when the helper is working on it.
- (BOOL)requestBuiltInJITForPendingLaunchPath:(const std::filesystem::path*)launch_path {
  return [self requestBuiltInJITForPendingLaunchPath:launch_path automatic:NO];
}

- (BOOL)requestBuiltInJITForPendingLaunchPath:(const std::filesystem::path*)launch_path
                                   automatic:(BOOL)automatic {
  if (self.gameRunning || self.gameStopInProgress ||
      (automatic && ![self shouldTryBuiltInJITAutomatically])) {
    return NO;
  }
  // An explicit tap can join a pending automatic attempt. Keep its errors
  // visible to the person who requested help.
  if (!automatic) {
    explicit_jit_request_ = YES;
  }
  if (launch_path && !launch_path->empty()) {
    pending_external_launch_path_ = *launch_path;
  }
  // A tool that detached leaves JIT acquired but unusable; attach again.
  const BOOL turned_off = [self noteJITTurnedOff];
  if (self.jitAcquired || XeJITUsable()) {
    // On already, or just noticed: the game needs nothing more.
    if (!self.jitAcquired) {
      [self onJITAcquired];
    } else if (!pending_external_launch_path_.empty()) {
      const std::filesystem::path path = pending_external_launch_path_;
      pending_external_launch_path_.clear();
      [self finishJITAcquiredPendingLaunchWithQueuedPath:path
                                           persistedPath:std::filesystem::path()];
    }
    return YES;
  }
  XeniaIOSBuiltInJIT* built_in = [XeniaIOSBuiltInJIT shared];
  if (built_in.running && turned_off) {
    // The helper had attached and has lost the device since; it won't finish by itself.
    XELOGW("iOS: the built-in JIT helper lost its attachment; starting it again");
    [built_in cancel];
  }
  if (built_in.running) {
    if (!self.jitPollTimer) {
      [self startJITPoll];
    }
    return YES;
  }
  if ([self waitOffCellularForBuiltInJIT]) {
    return YES;
  }
  XELOGI("iOS: turning JIT on with the built-in helper");
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  [built_in
      enableWithStageHandler:^(XeniaIOSBuiltInJITStage stage, double fraction) {
        if (stage == XeniaIOSBuiltInJITStageAttaching) {
          built_in_jit_tool_ended = false;
        }
        unsafe_self.builtInJITStatusText = [XeniaIOSBuiltInJIT statusTextForStage:stage
                                                                         fraction:fraction];
        [unsafe_self updateJITStatusIndicator];
      }
      completion:^(NSError* error) {
        [unsafe_self builtInJITFinishedWithError:error];
      }];
  if (!automatic) {
    [self showStatusToast:NSLocalizedString(@"Turning on JIT...",
                                            @"Toast: built-in JIT has started attaching")
                    style:XeniaIOSStatusToastStyleInfo];
  }
  // The poll is what sees JIT come on, and starts the game that waits for it.
  [self startJITPoll];
  return YES;
}

- (void)builtInJITFinishedWithError:(NSError*)error {
  const bool explicit_request = explicit_jit_request_;
  explicit_jit_request_ = NO;
  self.builtInJITStatusText = nil;
  if (!self.gameRunning) {
    built_in_jit_tool_ended = true;
  }
  if (!error) {
    // Where the tool only has to attach, it is done; elsewhere it has stayed until a game
    // prepared its code, and JIT was noticed long before.
    if (!self.jitAcquired && XeJITUsable()) {
      [self onJITAcquired];
    }
    [self updateJITStatusIndicator];
    return;
  }
  [self updateJITStatusIndicator];
  if (XeJITUsable()) {
    // The helper ended badly after it had done its work.
    if (!self.jitAcquired) {
      [self onJITAcquired];
    }
    return;
  }
  if (self.gameRunning) {
    // The game has its JIT memory already; nothing to tell the player.
    XELOGW("iOS: the built-in JIT helper ended with an error after the game started");
    return;
  }
  if (self.jitAcquired) {
    // It had attached and lost the device while the library was open. Attach again, once until the
    // app is next left, without telling the player: no game waits for it.
    [self noteJITTurnedOff];
    if (!reattached_built_in_jit_ &&
        UIApplication.sharedApplication.applicationState == UIApplicationStateActive) {
      reattached_built_in_jit_ = YES;
      [self requestBuiltInJITForPendingLaunchPath:nullptr automatic:YES];
    }
    return;
  }
  automatic_jit_failed_ = YES;
  [self noteJITTurnedOff];
  [self updateJITStatusIndicator];
  const auto action = xe::ui::HandleIOSJITFailure(
      explicit_request, !pending_external_launch_path_.empty(), XeCanInterpret());
  if (action == xe::ui::IOSJITFailure::kStayInLibrary) {
    return;
  }
  const std::filesystem::path launch_path = pending_external_launch_path_;
  pending_external_launch_path_.clear();
  ClearPendingExternalLaunchPathPreference();
  NSString* launch_path_string = launch_path.empty() ? nil : ToNSString(launch_path.string());
  NSString* display_name = launch_path.empty() ? nil : [self displayNameForGamePath:launch_path];
  if (action == xe::ui::IOSJITFailure::kResumeLaunch) {
    // Re-enter normal launch selection once, with the helper suppressed.
    [self launchGameAtPath:launch_path displayName:display_name];
    return;
  }
  UIAlertController* alert = [UIAlertController
      alertControllerWithTitle:NSLocalizedString(@"Couldn't Turn On JIT",
                                                 @"Alert title: built-in JIT failed")
                       message:[NSString
                                   stringWithFormat:NSLocalizedString(
                                                        @"%@\n\nCheck that LocalDevVPN is "
                                                        @"connected, then try again.",
                                                        @"Alert message: built-in JIT failed; %@ "
                                                        @"is the reason"),
                                                    error.localizedDescription ?: @""]
                preferredStyle:UIAlertControllerStyleAlert];
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  if (XeCanInterpret() && !launch_path.empty()) {
    alert.message = [alert.message stringByAppendingFormat:@"\n\n%@",
        NSLocalizedString(@"You can also play with the slower interpreter.",
                          @"Fallback after JIT setup fails")];
    [alert addAction:[UIAlertAction
                         actionWithTitle:NSLocalizedString(@"Play with Interpreter", @"Start without JIT")
                                   style:UIAlertActionStyleDefault
                                 handler:^(__unused UIAlertAction* action) {
                                   [self playWithoutJITAtPath:launch_path displayName:display_name];
                                 }]];
  }
  [alert addAction:[UIAlertAction
                       actionWithTitle:NSLocalizedString(@"Try Again",
                                                         @"Alert button: retry built-in JIT")
                                 style:UIAlertActionStyleDefault
                               handler:^(__unused UIAlertAction* action) {
                                 std::filesystem::path path;
                                 if (launch_path_string.length > 0) {
                                   path = std::filesystem::path(launch_path_string.UTF8String);
                                 }
                                 [unsafe_self requestBuiltInJITForPendingLaunchPath:path.empty()
                                                                                        ? nullptr
                                                                                        : &path];
                               }]];
  [alert addAction:[UIAlertAction
                       actionWithTitle:NSLocalizedString(@"Set Up JIT",
                                                         @"Alert button: opens the JIT setup sheet")
                                 style:UIAlertActionStyleDefault
                               handler:^(__unused UIAlertAction* action) {
                                 std::filesystem::path path;
                                 if (launch_path_string.length > 0) {
                                   path = std::filesystem::path(launch_path_string.UTF8String);
                                 }
                                 [unsafe_self presentJITRequiredAlertForLaunchPath:path
                                                                       displayName:display_name];
                               }]];
  [alert addAction:[UIAlertAction actionWithTitle:NSLocalizedString(@"OK", @"Alert button: dismiss")
                                            style:UIAlertActionStyleCancel
                                          handler:nil]];
  UIViewController* presenter = [self topPresentedControllerForModalPresentation] ?: self;
  [presenter presentViewController:alert animated:YES completion:nil];
}

- (BOOL)requestAutomaticStikDebugJITHandoffForPendingLaunchPath:
    (const std::filesystem::path*)launch_path {
  if ([XeniaIOSBuiltInJIT isReadyToUse]) {
    // XeniOS attaches by itself when a game is started; there is nothing to do before one is.
    return launch_path && !launch_path->empty() &&
           [self requestBuiltInJITForPendingLaunchPath:launch_path automatic:YES];
  }
  return [self requestStikDebugJITHandoffForPendingLaunchPath:launch_path
                                            requirePreference:YES
                                 promptForAutomationOnSuccess:NO];
}

- (void)evaluateAutomaticStikDebugJITHandoffIfNeeded {
  if (!self.gameRunning && !(self.appContext && self.appContext->interpreter_requested())) {
    [self requestAutomaticStikDebugJITHandoffForPendingLaunchPath:nullptr];
  }
}

- (void)copyLaunchURLForGameAtIndex:(size_t)game_index {
  if (game_index >= discovered_games_.size()) {
    return;
  }
  const IOSDiscoveredGame& game = discovered_games_[game_index];
  if (!game.title_id) {
    [self presentLaunchProblemAlertWithMessage:NSLocalizedString(
        @"Launch URL unavailable for this game.",
        @"Alert message: no launch URL exists for the game")];
    return;
  }

  NSString* launch_url = xe_launch_url_for_title_id(game.title_id, game.system);
  if (!launch_url || launch_url.length == 0) {
    [self presentLaunchProblemAlertWithMessage:NSLocalizedString(
        @"Failed to build launch URL.",
        @"Alert message: building the launch URL failed")];
    return;
  }

  [self copyLaunchURL:launch_url title:ToNSString(game.title)];
}

- (void)copyDashboardLaunchURL {
  [self copyLaunchURL:@"xenios://dashboard"
                title:NSLocalizedString(@"Xbox 360 Dashboard", @"main view controller: title")];
}

- (void)copyLaunchURL:(NSString*)launch_url title:(NSString*)game_title {
  [UIPasteboard generalPasteboard].string = launch_url;
  NSString* message =
      game_title.length > 0
          ? [NSString stringWithFormat:NSLocalizedString(@"Copied launch URL for %@.",
                                                         @"Toast; %@ is the game title"),
                                       game_title]
          : NSLocalizedString(@"Copied launch URL.", @"Toast: launch URL copied");
  [self showStatusToast:message style:XeniaIOSStatusToastStyleSuccess];
  XELOGI("iOS: Copied launch URL {}", [launch_url UTF8String]);
}

- (BOOL)respondToExternalGameInfoRequestURL:(NSURL*)url {
  NSString* callback_scheme = nil;
  if (!IsExternalGameInfoRequestURL(url, &callback_scheme)) {
    return NO;
  }

  if (!callback_scheme || callback_scheme.length == 0) {
    XELOGW("iOS: gameInfo request is missing callback scheme");
    [self presentLinkCouldNotBeOpenedAlert];
    return YES;
  }

  NSString* request_scheme = NormalizeURLToken(url.scheme);
  if (request_scheme && [callback_scheme caseInsensitiveCompare:request_scheme] == NSOrderedSame) {
    XELOGW("iOS: gameInfo callback scheme {} would loop back into XeniOS",
           [callback_scheme UTF8String]);
    [self presentLinkCouldNotBeOpenedAlert];
    return YES;
  }

  // Any app can send this URL: the library's titles and icons leave only after the
  // user agrees.
  UIAlertController* alert = [UIAlertController
      alertControllerWithTitle:NSLocalizedString(
                                   @"Share Game Library?",
                                   @"Alert title: another app asks for the game library")
                       message:[NSString
                                   stringWithFormat:
                                       NSLocalizedString(
                                           @"The app \"%@\" is asking for the titles and icons of "
                                           @"your game library.",
                                           @"Alert message; %@ is the name of the requesting app"),
                                       callback_scheme]
                preferredStyle:UIAlertControllerStyleAlert];
  [alert
      addAction:[UIAlertAction actionWithTitle:NSLocalizedString(@"Cancel", @"Alert button: cancel")
                                         style:UIAlertActionStyleCancel
                                       handler:^(__unused UIAlertAction* action) {
                                         [self clearURLConfirmation];
                                       }]];
  [alert addAction:[UIAlertAction
                       actionWithTitle:NSLocalizedString(@"Share",
                                                         @"Alert button: share the game library")
                                 style:UIAlertActionStyleDefault
                               handler:^(__unused UIAlertAction* action) {
                                 [self clearURLConfirmation];
                                 [self sendGameInfoToCallbackScheme:callback_scheme requestURL:url];
                               }]];
  [self presentURLConfirmation:alert];
  return YES;
}

- (void)sendGameInfoToCallbackScheme:(NSString*)callback_scheme requestURL:(NSURL*)url {
  // discovered_games_ is kept current by the async refreshes (launch, foreground,
  // after every import); a synchronous rescan here would block the main thread.
  NSMutableArray* exported_games = [NSMutableArray array];
  size_t skipped_without_title_id = 0;
  for (const IOSDiscoveredGame& game : discovered_games_) {
    if (!game.title_id) {
      ++skipped_without_title_id;
      continue;
    }

    NSString* title_id = ToNSString(FormatTitleID(game.title_id));
    NSString* title_name =
        game.title.empty() ? ToNSString(game.path.stem().string()) : ToNSString(game.title);
    NSString* icon_base64 = @"";
    if (!game.icon_data.empty()) {
      NSData* icon_data = [NSData dataWithBytes:game.icon_data.data() length:game.icon_data.size()];
      if (icon_data.length > 0) {
        icon_base64 = [icon_data base64EncodedStringWithOptions:0] ?: @"";
      }
    }

    NSDictionary* entry = @{
      @"titleName" : title_name ?: @"",
      @"version" : @"",
      @"iconData" : icon_base64 ?: @"",
      @"titleId" : title_id ?: @"",
      @"id" : title_id ?: @"",
      @"developer" : @"",
    };
    [exported_games addObject:entry];
  }

  NSError* json_error = nil;
  NSData* json_data = [NSJSONSerialization dataWithJSONObject:exported_games
                                                      options:0
                                                        error:&json_error];
  if (!json_data || json_error) {
    XELOGE("iOS: Failed serializing gameInfo payload: {}",
           json_error.localizedDescription.UTF8String);
    [self presentLinkCouldNotBeOpenedAlert];
    return;
  }

  NSString* games_payload = [json_data base64EncodedStringWithOptions:0];
  if (!games_payload || games_payload.length == 0) {
    XELOGW("iOS: gameInfo payload encoding produced empty data");
    [self presentLinkCouldNotBeOpenedAlert];
    return;
  }

  NSURLComponents* callback_components = [[[NSURLComponents alloc] init] autorelease];
  callback_components.scheme = callback_scheme;
  callback_components.host = xe_game_info_callback_provider(url);
  callback_components.queryItems = @[ [NSURLQueryItem queryItemWithName:@"games"
                                                                  value:games_payload] ];
  NSURL* callback_url = callback_components.URL;
  if (!callback_url) {
    XELOGE("iOS: Failed building gameInfo callback URL for scheme {}",
           [callback_scheme UTF8String]);
    [self presentLinkCouldNotBeOpenedAlert];
    return;
  }

  const NSUInteger exported_count = exported_games.count;
  NSString* callback_app = callback_scheme;
  XELOGI(
      "iOS: Returning {} games via {}:// (skipped {} without title IDs, payload {} bytes, URL "
      "chars {})",
      static_cast<uint32_t>(exported_count), [callback_scheme UTF8String],
      static_cast<uint32_t>(skipped_without_title_id), static_cast<uint32_t>(json_data.length),
      static_cast<uint32_t>(callback_url.absoluteString.length));

  [[UIApplication sharedApplication]
                openURL:callback_url
                options:@{}
      completionHandler:^(BOOL success) {
        if (success) {
          [self showStatusToast:[NSString stringWithFormat:NSLocalizedString(
                                                               @"Sent %1$lu games to %2$@.",
                                                               @"Toast; %1$lu is the number of "
                                                               @"games, %2$@ the receiving app"),
                                                           (unsigned long)exported_count,
                                                           callback_app]
                          style:XeniaIOSStatusToastStyleSuccess];
          return;
        }
        XELOGW("iOS: Failed opening gameInfo callback URL {}://", [callback_app UTF8String]);
        [self presentLaunchProblemAlertWithMessage:[NSString
            stringWithFormat:NSLocalizedString(@"Failed to return library to %@.",
                                               @"Toast; %@ is the name of the app"),
            callback_app]];
      }];
}

- (BOOL)handleExternalLaunchURL:(NSURL*)url {
  if ([self respondToExternalGameInfoRequestURL:url]) {
    return YES;
  }

  // Add a Device's QR code (xenios://link?c=…), opened by the Camera app: sign this device in.
  if (xe_ios_handle_link_url(url, self)) {
    return YES;
  }
  // Add Friend's QR code or a shared friend link (xenios://friend?c=…).
  if (xe_ios_handle_friend_url(url, self)) {
    return YES;
  }

  // The website's Set Up JIT button (xenios://jit-setup): the JIT sheet, with the
  // pairing started when there is none. Nothing is paired until the person picks
  // XeniOS in Settings and types its code.
  if ([url.scheme.lowercaseString isEqualToString:@"xenios"] &&
      [url.host.lowercaseString isEqualToString:@"jit-setup"]) {
    if (!self.gameRunning && !self.jitAcquired &&
        ![self.presentedViewController isKindOfClass:[XeniaIOSJITSheetViewController class]]) {
      XELOGI("iOS: JIT setup link");
      [self presentJITRequiredAlertForLaunchPath:std::filesystem::path()
                                     displayName:nil
                                    startPairing:YES];
    }
    return YES;
  }

  // The Dashboard tile's Copy Launch Link (xenios://dashboard): the dashboard of the system
  // software games use, or setting it up when there is none.
  if ([url.scheme.lowercaseString isEqualToString:@"xenios"] &&
      [url.host.lowercaseString isEqualToString:@"dashboard"]) {
    XELOGI("iOS: Dashboard link");
    if (xe::ui::IsIOSDashboardInstalled()) {
      [self proceedWithExternalLaunchPath:xe::ui::IOSInstalledDashboardPath()
                              displayName:NSLocalizedString(@"Xbox 360 Dashboard",
                                                            @"main view controller: title")];
    } else if (!self.gameRunning) {
      // On the first start it opens after the questions asked then.
      dashboard_setup_pending_ = [self presentOnlineFeaturesNoticeIfNeeded];
      if (!dashboard_setup_pending_) {
        [self openDashboardAtPath:nil];
      }
    }
    return YES;
  }

  // Touch-layout file URLs and xenios://touchlayout?... drops share the
  // launch URL surface, so handle them before the game-launch branches.
  if ([self handleExternalTouchLayoutFileURL:url]) {
    return YES;
  }
  if ([self handleExternalTouchLayoutSchemeURL:url]) {
    return YES;
  }

  // A System Link invite launches its game by title ID, joining the room it names.
  uint32_t invite_title_id = 0;
  NSString* invite_room = xe_ios_system_link_invite_room(url, &invite_title_id);
  NSURL* launch_url =
      invite_room ? [NSURL URLWithString:xe_launch_url_for_title_id(
                                             invite_title_id, xe::ui::IOSGameSystem::kXbox360)]
                  : url;

  std::filesystem::path launch_path;
  NSString* display_name = nil;
  uint32_t title_id = 0;
  xe::ui::IOSGameSystem title_system = xe::ui::IOSGameSystem::kXbox360;
  bool title_system_present = false;
  if (ExtractLaunchPathFromExternalURL(launch_url, &launch_path) && !launch_path.empty()) {
    display_name = [self launchNameForGamePath:launch_path];
  } else if (ExtractLaunchTitleIDFromExternalURL(launch_url, &title_id, &title_system,
                                                 &title_system_present) &&
             title_id) {
    if (![self findDiscoveredGameWithTitleID:title_id
                                      system:title_system_present ? &title_system : nullptr
                                        path:&launch_path
                                 displayName:&display_name]) {
      // The library may still show the cached list from the last launch: rescan once
      // in the background, then look again.
      if (!external_title_launch_rescanned_) {
        external_title_launch_rescanned_ = YES;
        [self refreshImportedGamesAsyncWithCompletion:^{
          [self handleExternalLaunchURL:url];
          external_title_launch_rescanned_ = NO;
        }];
        return YES;
      }
      XELOGW("iOS: External launch title ID {:08X} was not found in Library", title_id);
      [self presentLaunchProblemAlertWithMessage:[NSString
          stringWithFormat:NSLocalizedString(@"Title ID %08X was not found in Library.",
                                             @"Alert message; %08X is the title ID in hexadecimal"),
          title_id]];
      return NO;
    }
  }

  if (launch_path.empty()) {
    XELOGW("iOS: External launch URL missing valid game target (scheme={} host={})",
           url.scheme ? [url.scheme UTF8String] : "", url.host ? [url.host UTF8String] : "");
    [self presentLinkCouldNotBeOpenedAlert];
    return NO;
  }

  if (!display_name || display_name.length == 0) {
    display_name = [self launchNameForGamePath:launch_path];
  }

  if (title_id) {
    XELOGI("iOS: External game launch requested by title ID {:08X}: {}", title_id,
           xe::strip_pii(launch_path.string()));
  } else {
    XELOGI("iOS: External game launch requested: {}", xe::strip_pii(launch_path.string()));
  }

  if (invite_room) {
    xe_ios_join_system_link_room(invite_title_id, invite_room);
  }
  [self proceedWithExternalLaunchPath:launch_path displayName:display_name];
  return YES;
}

#pragma mark - Friends and game invites

- (void)installLiveSocial {
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  XeniaLiveSocial* social = [XeniaLiveSocial shared];
  social.runningTitleProvider = ^uint32_t {
    return unsafe_self.gameRunning ? unsafe_self->active_game_title_id_ : 0;
  };
  social.titleNameProvider = ^NSString*(uint32_t title_id) {
    for (const IOSDiscoveredGame& game : unsafe_self->discovered_games_) {
      if (game.title_id == title_id && !game.title.empty()) {
        return ToNSString(game.title);
      }
    }
    return nil;
  };
  NSNotificationCenter* center = [NSNotificationCenter defaultCenter];
  [center addObserverForName:XeniaLiveSocialDidChangeNotification
                      object:nil
                       queue:[NSOperationQueue mainQueue]
                  usingBlock:^(NSNotification* __unused note) {
                    XeniaLiveSocial* live = [XeniaLiveSocial shared];
                    xe_ios_system_link_set_social_counts(live.onlineFriendCount,
                                                         live.attentionCount);
                    xe_ios_system_link_live_game_changed();
                    unsafe_self.inGameMenuOverlay.friendsAttentionCount = live.attentionCount;
                    // Online at last: friend requests and invites are now worth notifying
                    // while XeniOS is closed. Asks once.
                    if (live.state == XeniaLiveSocialStateOnline &&
                        [UIApplication sharedApplication].applicationState ==
                            UIApplicationStateActive) {
                      xe_ios_request_notification_permission();
                    }
                  }];
  [center addObserverForName:XeniaLiveSocialInviteReceivedNotification
                      object:nil
                       queue:[NSOperationQueue mainQueue]
                  usingBlock:^(NSNotification* note) {
                    [unsafe_self showLiveInviteBanner:note.object];
                  }];
  // The running game accepted an invite to another game: start that one, as the console does.
  [center addObserverForName:XeniaLiveSocialInviteForOtherGameNotification
                      object:nil
                       queue:[NSOperationQueue mainQueue]
                  usingBlock:^(NSNotification* note) {
                    const uint32_t title_id =
                        [note.userInfo[XeniaLiveSocialTitleKey] unsignedIntValue];
                    NSString* inviter = note.userInfo[XeniaLiveSocialGamertagKey];
                    if (!inviter.length) {
                      inviter = NSLocalizedString(@"Your friend",
                                                  @"A friend whose gamertag isn't known");
                    }
                    [unsafe_self launchTitleForLiveInvite:title_id
                                                  inviter:inviter
                                                  prepare:^{
                                                    [[XeniaLiveSocial shared]
                                                        acceptHeldInviteForLaunch];
                                                  }];
                  }];
  [center addObserverForName:XeniaLiveSocialSystemLinkJoinNotification
                      object:nil
                       queue:[NSOperationQueue mainQueue]
                  usingBlock:^(NSNotification* note) {
                    NSString* text = note.userInfo[XeniaLiveSocialMessageKey];
                    if (text.length) {
                      [unsafe_self showStatusToast:text style:XeniaIOSStatusToastStyleInfo];
                    }
                  }];
  [center addObserverForName:XeniaLiveSocialJoinFailedNotification
                      object:nil
                       queue:[NSOperationQueue mainQueue]
                  usingBlock:^(NSNotification* note) {
                    NSString* text = note.userInfo[XeniaLiveSocialMessageKey];
                    if (text.length) {
                      [unsafe_self showStatusToast:text style:XeniaIOSStatusToastStyleWarning];
                    }
                  }];
  // A report's answer comes after its form closed, wherever the player is by then: a toast.
  [center addObserverForName:XeniaLiveSocialNoticeNotification
                      object:nil
                       queue:[NSOperationQueue mainQueue]
                  usingBlock:^(NSNotification* note) {
                    NSString* message = note.userInfo[XeniaLiveSocialMessageKey];
                    if (message.length) {
                      [unsafe_self showStatusToast:message style:XeniaIOSStatusToastStyleSuccess];
                    }
                  }];
  // Signed out by the lobby (signed in elsewhere, or removed): offline here now, wherever the
  // player is, told what happened and how to come back.
  [center addObserverForName:XeniaLiveSocialSignedOutNotification
                      object:nil
                       queue:[NSOperationQueue mainQueue]
                  usingBlock:^(NSNotification* note) {
                    NSString* message = note.userInfo[XeniaLiveSocialMessageKey];
                    if (message.length) {
                      NSString* reason = note.userInfo[XeniaLiveSocialSignedOutReasonKey];
                      const BOOL deleted = [reason isEqualToString:@"deleted"];
                      [unsafe_self showSignedOut:message
                                         removed:deleted || [reason isEqualToString:@"removed"]
                                         deleted:deleted];
                    }
                  }];
  [center addObserverForName:XeniaLiveSocialRequestFailedNotification
                      object:nil
                       queue:[NSOperationQueue mainQueue]
                  usingBlock:^(NSNotification* note) {
                    NSString* message = note.userInfo[XeniaLiveSocialMessageKey];
                    // A friend request a player refused (they take requests by code only)
                    // comes after the button that sent it, from any list.
                    if (note.userInfo[XeniaLiveSocialPlayerKey] && message.length) {
                      [unsafe_self showStatusToast:message style:XeniaIOSStatusToastStyleError];
                    }
                  }];
  [center addObserverForName:XeniaLiveSocialReportFailedNotification
                      object:nil
                       queue:[NSOperationQueue mainQueue]
                  usingBlock:^(NSNotification* note) {
                    NSString* message = note.userInfo[XeniaLiveSocialMessageKey];
                    if (message.length) {
                      [unsafe_self showStatusToast:message style:XeniaIOSStatusToastStyleError];
                    }
                  }];
}

- (void)showLiveInviteBanner:(XeniaLiveInvite*)invite {
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  // Over whatever is up: the library, the game, or a sheet.
  UIView* host = self.view.window ?: self.view;
  [XeniaIOSLiveInviteBanner showInvite:invite
                                inView:host
                              overGame:self.gameRunning && self.launcherOverlayView.hidden
                                accept:^(XeniaLiveInvite* accepted) {
                                  if (accepted.party) {
                                    [[XeniaLiveSocial shared] acceptPartyInvite:accepted];
                                    return;
                                  }
                                  [unsafe_self acceptLiveInvite:accepted];
                                }
                               decline:^(XeniaLiveInvite* declined) {
                                 [[XeniaLiveSocial shared] declineInvite:declined];
                               }];
}

// Public Games, from the library's globe: the games with players in them, live, as a glass card.
- (void)presentPublicGames {
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  NSMutableDictionary<NSNumber*, NSString*>* names = [NSMutableDictionary dictionary];
  for (const IOSDiscoveredGame& game : discovered_games_) {
    names[@(game.title_id)] = ToNSString(game.title);
  }
  XeniaIOSPublicGamesViewController* page = [[[XeniaIOSPublicGamesViewController alloc]
      initWithLibraryNames:names
                  openGame:^(uint32_t title_id) {
                    const std::vector<IOSDiscoveredGame>& games = unsafe_self->discovered_games_;
                    for (size_t i = 0; i < games.size(); ++i) {
                      if (games[i].title_id == title_id) {
                        [unsafe_self performGameAction:XeniaIOSGameActionSystemLink forIndex:i];
                        return;
                      }
                    }
                  }] autorelease];
  page.openFriendsHandler = ^{
    [unsafe_self presentOnlineSheet];
  };
  UINavigationController* navigation =
      [[[XeniaLandscapeNavigationController alloc] initWithRootViewController:page] autorelease];
  XEPrepareGlassCard(navigation);
  navigation.presentationController.delegate = self;
  UIViewController* presenter = [self topPresentedControllerForModalPresentation] ?: self;
  [presenter presentViewController:navigation animated:YES completion:nil];
}

// The library's Online button: the same Online panel as the in-game menu, as a glass card over
// the library. Signed out, it says why and how to go online.
- (void)presentOnlineSheet {
  [self presentOnlineSheetWithCompletion:nil];
}

- (void)presentOnlineSheetWithCompletion:(void (^)(void))completion {
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  XeniaIOSOnlineSheetViewController* sheet =
      [[[XeniaIOSOnlineSheetViewController alloc] init] autorelease];
  sheet.acceptInviteHandler = ^(XeniaLiveInvite* invite) {
    [unsafe_self acceptLiveInvite:invite];
  };
  sheet.joinFriendHandler = ^(XeniaLiveFriend* peer) {
    [unsafe_self joinLiveFriend:peer];
  };
  sheet.dismissedHandler = completion;
  // From the library's Online button it grows out of the button; asked for by a game, it fades in.
  sheet.sourceRect = completion ? CGRectZero : xe_ios_system_link_online_button_rect();
  UINavigationController* sheet_navigation =
      [[[XeniaLandscapeNavigationController alloc] initWithRootViewController:sheet] autorelease];
  sheet_navigation.navigationBarHidden = YES;
  if (xe_host_is_mac()) {
    // Mac: a sheet like any other, sized to the panel; its heading names it (no bar above).
    sheet.sourceRect = CGRectZero;
    XEConfigureDestinationPresentation(sheet_navigation, nil,
                                       CGSizeMake(kXEMacSheetWidthRegular, 400.0), NO);
    sheet_navigation.presentationController.delegate = self;
    UIViewController* presenter = [self topPresentedControllerForModalPresentation] ?: self;
    [presenter presentViewController:sheet_navigation animated:YES completion:nil];
    return;
  }
  // Over the library, which stays visible and dimmed: the panel floats as a glass card.
  sheet_navigation.view.backgroundColor = [UIColor clearColor];
  sheet_navigation.modalPresentationStyle = UIModalPresentationOverFullScreen;
  sheet_navigation.modalTransitionStyle = UIModalTransitionStyleCrossDissolve;
  sheet_navigation.presentationController.delegate = self;
  UIViewController* presenter = [self topPresentedControllerForModalPresentation] ?: self;
  // The card grows out of the button itself, so there is no cross-fade under it.
  [presenter presentViewController:sheet_navigation
                          animated:CGRectIsEmpty(sheet.sourceRect) ||
                                   UIAccessibilityIsReduceMotionEnabled()
                        completion:nil];
}

// Accept from the banner or Friends: in the running game when it's the invite's, else start the
// invite's game from the library, which reads the invite as it starts.
- (void)acceptLiveInvite:(XeniaLiveInvite*)invite {
  if (self.gameRunning && !self.gameStopInProgress && active_game_title_id_ == invite.titleId) {
    if ([[XeniaLiveSocial shared] acceptInviteInRunningGame:invite]) {
      [self showStatusToast:[NSString stringWithFormat:NSLocalizedString(
                                                           @"Joining %@'s game…",
                                                           @"Toast; %@ is the gamertag"),
                                                       invite.gamertag]
                      style:XeniaIOSStatusToastStyleInfo];
    }
    return;
  }
  XeniaLiveInvite* held = [[invite retain] autorelease];
  [self launchTitleForLiveInvite:invite.titleId
                         inviter:invite.gamertag
                         prepare:^{
                           [[XeniaLiveSocial shared] acceptInviteForLaunch:held];
                         }];
}

- (void)presentGamerCardForXuid:(uint64_t)xuid completion:(void (^)(void))completion {
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  UIView* host = self.view.window ?: self.view;
  xe_ios_present_gamer_card(
      host, xuid,
      ^(XeniaLiveFriend* peer) {
        [unsafe_self joinLiveFriend:peer];
      },
      completion);
}

- (void)joinLiveFriend:(XeniaLiveFriend*)peer {
  if (self.gameRunning && !self.gameStopInProgress && active_game_title_id_ == peer.titleId) {
    if ([[XeniaLiveSocial shared] joinFriendInRunningGame:peer]) {
      [self showStatusToast:[NSString stringWithFormat:NSLocalizedString(
                                                           @"Joining %@'s game…",
                                                           @"Toast; %@ is the gamertag"),
                                                       peer.gamertag]
                      style:XeniaIOSStatusToastStyleInfo];
    }
    return;
  }
  XeniaLiveFriend* held = [[peer retain] autorelease];
  [self launchTitleForLiveInvite:peer.titleId
                         inviter:peer.gamertag
                         prepare:^{
                           if (![[XeniaLiveSocial shared] joinFriendForLaunch:held]) {
                             XELOGW("iOS: the friend's game can't be joined any more");
                           }
                         }];
}

// Finds |title_id| in the library and starts it, asking first when it replaces a running game.
// |prepare| runs just before the launch: it leaves the invite for the title.
- (void)launchTitleForLiveInvite:(uint32_t)title_id
                         inviter:(NSString*)inviter
                         prepare:(void (^)(void))prepare {
  std::filesystem::path launch_path;
  NSString* display_name = nil;
  if (![self findDiscoveredGameWithTitleID:title_id
                                    system:nullptr
                                      path:&launch_path
                               displayName:&display_name]) {
    XELOGW("iOS: Live invite for title {:08X}, which isn't in the library", title_id);
    XEPresentOKAlert([self topPresentedControllerForModalPresentation] ?: self,
                     NSLocalizedString(@"Game Not in Library",
                                       @"Alert title: an invite's game isn't in the library"),
                     [NSString stringWithFormat:NSLocalizedString(
                                                    @"%@ invited you to a game that isn't in "
                                                    @"your library. Add the game, then accept "
                                                    @"from Friends within 10 minutes.",
                                                    @"Alert message; %@ is the gamertag"),
                                                inviter]);
    return;
  }
  if (!display_name.length) {
    display_name = [self launchNameForGamePath:launch_path];
  }
  void (^prepare_copy)(void) = [[prepare copy] autorelease];
  const std::filesystem::path confirmed_path = launch_path;
  NSString* name = [[display_name retain] autorelease];
  void (^launch)(void) = ^{
    prepare_copy();
    live_invite_launch_title_ = title_id;
    [self proceedWithExternalLaunchPath:confirmed_path displayName:name];
  };
  if (!self.gameRunning && !self.gameStopInProgress) {
    launch();
    return;
  }
  NSString* running_name = [self runningGameDisplayName];
  if (!running_name.length) {
    running_name = NSLocalizedString(@"the running game", @"Alert text: the game that runs now");
  }
  UIAlertController* alert = [UIAlertController
      alertControllerWithTitle:[NSString stringWithFormat:NSLocalizedString(
                                                              @"Quit %@ and Join?",
                                                              @"Alert title: an invite or Join "
                                                              @"for another game; %@ is the "
                                                              @"running game"),
                                                          running_name]
                       message:[NSString stringWithFormat:
                                             NSLocalizedString(
                                                 @"%1$@ is playing %2$@. Unsaved progress in "
                                                 @"%3$@ will be lost.",
                                                 @"Alert message; %1$@ is the gamertag, %2$@ "
                                                 @"the invite's game, %3$@ the running game"),
                                             inviter, display_name, running_name]
                preferredStyle:UIAlertControllerStyleAlert];
  [alert addAction:[UIAlertAction
                       actionWithTitle:NSLocalizedString(@"Cancel", @"Alert button: cancel")
                                 style:UIAlertActionStyleCancel
                               handler:nil]];
  [alert addAction:[UIAlertAction
                       actionWithTitle:NSLocalizedString(@"Quit and Join",
                                                         @"Alert button: stop the running game "
                                                         @"and join a friend's")
                                 style:UIAlertActionStyleDestructive
                               handler:^(UIAlertAction* __unused action) {
                                 launch();
                               }]];
  UIViewController* presenter = [self topPresentedControllerForModalPresentation] ?: self;
  [presenter presentViewController:alert animated:YES completion:nil];
}

// A launch that isn't for the invite accepted last drops it, so another game doesn't read it.
- (void)noteLaunchForLiveInvite:(uint32_t)title_id {
  if (!live_invite_launch_title_ || live_invite_launch_title_ != title_id) {
    [[XeniaLiveSocial shared] forgetAcceptedInvite];
  }
  live_invite_launch_title_ = 0;
}

- (void)proceedWithExternalLaunchPath:(const std::filesystem::path&)launch_path
                          displayName:(NSString*)display_name {
  if (!XeCanInterpret() && !self.jitAcquired) {
    pending_external_launch_path_ = launch_path;
    if (![self requestAutomaticStikDebugJITHandoffForPendingLaunchPath:&launch_path]) {
      [self showStatusToast:display_name.length
                                ? [NSString stringWithFormat:NSLocalizedString(
                                                                 @"Waiting for JIT to launch: %@",
                                                                 @"Toast; %@ is the game title"),
                                                             display_name]
                                : NSLocalizedString(@"Waiting for JIT to launch the game.",
                                                    @"Toast: a game waits for JIT")
                      style:XeniaIOSStatusToastStyleInfo];
    }
    return;
  }

  [self launchGameAtPath:launch_path displayName:display_name];
}

// Link-driven prompts (launch, gameInfo) show one at a time: a newer link replaces
// the older prompt instead of stacking on it.
- (void)presentURLConfirmation:(UIAlertController*)alert {
  UIAlertController* older = pending_url_confirmation_;
  pending_url_confirmation_ = [alert retain];
  // An older prompt's queued present must not show once a newer one has replaced it.
  void (^present)(void) = ^{
    if (pending_url_confirmation_ != alert) {
      return;
    }
    UIViewController* presenter = [self topPresentedControllerForModalPresentation] ?: self;
    [presenter presentViewController:alert animated:YES completion:nil];
  };
  if (older.presentingViewController && !older.isBeingDismissed) {
    [older.presentingViewController dismissViewControllerAnimated:NO completion:present];
  } else {
    present();
  }
  [older release];
}

- (void)clearURLConfirmation {
  [pending_url_confirmation_ release];
  pending_url_confirmation_ = nil;
}

// The running game's name as the game itself reports it (noted at launch), else its library name.
- (NSString*)runningGameDisplayName {
  if (!active_game_title_id_) {
    return nil;
  }
  NSDictionary* reported = [NSDictionary
      dictionaryWithContentsOfFile:@((xe_get_ios_caches_path() / "title-names.plist").c_str())];
  if (NSString* name = reported[[NSString stringWithFormat:@"%08x", active_game_title_id_]]) {
    return name;
  }
  for (const IOSDiscoveredGame& game : discovered_games_) {
    if (game.title_id == active_game_title_id_ && !game.title.empty()) {
      return ToNSString(game.title);
    }
  }
  return nil;
}

// A file opened from Files or AirDrop. Not a launch: route it through the import flow.
- (BOOL)handleOpenedFileURL:(NSURL*)url {
  if (xe_ios_profile_import_handle_url(url, self)) {
    return YES;
  }
  if ([self handleExternalTouchLayoutFileURL:url]) {
    return YES;
  }
  const BOOL in_place =
      !xe::ui::IsPathInIOSDocumentsInbox(std::filesystem::path([url.path UTF8String]));
  [self.documentImportCoordinator handleOpenedDocumentURL:url openInPlace:in_place];
  return YES;
}

// The library leads with the game played last (Continue Playing).
- (void)recordGamePlayed:(uint32_t)title_id dashboard:(BOOL)dashboard {
  if (dashboard || !title_id) {
    return;
  }
  XeniaIOSRecordGamePlayed(title_id);
  [self refreshLauncherGameSnapshots];
}

- (void)launchGameAtPath:(const std::filesystem::path&)game_path
             displayName:(NSString*)display_name {
  [self launchGameAtPath:game_path displayName:display_name skipMemoryEntitlementWarning:NO];
}

- (void)launchGameAtPath:(const std::filesystem::path&)game_path
                     displayName:(NSString*)display_name
    skipMemoryEntitlementWarning:(BOOL)skipMemoryEntitlementWarning {
  if (launch_preparing_) {
    return;
  }
  launch_preparing_ = YES;
  const std::filesystem::path launch_path = game_path;
  const uint32_t known_title_id = [self knownTitleIDForGamePath:launch_path];
  auto preparation = std::make_shared<LaunchPreparation>();
  preparation->original_xbox = [self isKnownOriginalXboxGamePath:launch_path];
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    @autoreleasepool {
      [self prepareLaunchAtPath:launch_path
                 knownTitleID:known_title_id
                  preparation:preparation.get()];
    }
    dispatch_async(dispatch_get_main_queue(), ^{
      launch_preparing_ = NO;
      [self finishLaunchGameAtPath:launch_path
                       displayName:display_name
      skipMemoryEntitlementWarning:skipMemoryEntitlementWarning
                       preparation:*preparation];
    });
  });
}

// Any thread: touches only the file system and the saved folder list.
- (void)prepareLaunchAtPath:(const std::filesystem::path&)launch_path
               knownTitleID:(uint32_t)known_title_id
                preparation:(LaunchPreparation*)preparation {
  NSError* external_access_error = nil;
  BOOL matched_external_location = NO;
  XeniaIOSExternalLibraryAccess* external_access = xe::ui::StartIOSExternalLibraryAccessForPath(
      launch_path, &matched_external_location, &external_access_error);
  if (matched_external_location && !external_access) {
    preparation->problem =
        [external_access_error.localizedDescription
                ?: NSLocalizedString(@"External library folder is unavailable.",
                                     @"Error text: the external library folder cannot be reached")
            retain];
    preparation->refresh_library = true;
    return;
  }

  // Games copied directly into Documents (including subfolders like
  // Documents/<Game>/default.xex and GOD packages) are launched in place. We no
  // longer move them into games/ on launch: relocating a folder/GOD game by its
  // launchable file alone orphaned it from its companion data and broke booting.
  // The library scan already covers Documents, so in-place launch just works.

  if (!xe::filesystem::PathExists(launch_path)) {
    XELOGW("iOS: Game file can't be found: errno {}", errno);
    preparation->problem = [NSLocalizedString(@"Game file is no longer available.",
                                              @"Alert message: the game file is gone") retain];
    preparation->refresh_library = true;
    return;
  }

  if (IsLikelyGodContainerFile(launch_path)) {
    auto metadata = xe::vfs::ExtractStfsMetadata(launch_path);
    if (metadata.has_value() && xe::ui::IOSContentDataFileCount(launch_path) > 0 &&
        !HasContentSidecarDataDirectory(launch_path)) {
      preparation->missing_god_data = true;
      return;
    }
  }

  uint32_t title_id = known_title_id;
  if (!title_id) {
    IOSDiscoveredGame discovered_game;
    if (BuildDiscoveredGameFromPath(launch_path, &discovered_game)) {
      title_id = discovered_game.title_id;
      preparation->original_xbox = preparation->original_xbox || discovered_game.original_xbox;
    }
  }
  preparation->title_id = title_id;
  if (external_access) {
    [preparation->accesses addObject:external_access];
  }
  // Hold every linked folder for the session: the dashboard starts the games in
  // them, and a disc swap can pick a disc from a folder other than this game's.
  [preparation->accesses addObjectsFromArray:xe::ui::StartIOSExternalLibraryAccessForAllLocations()];
  NSString* linked_content_access_error = nil;
  if (![self appendLinkedContentAccessesForTitleID:title_id
                                          accesses:preparation->accesses
                                      errorMessage:&linked_content_access_error]) {
    preparation->problem =
        [linked_content_access_error
                ?: NSLocalizedString(@"Linked content is unavailable.",
                                     @"Error text: linked content cannot be reached") retain];
    preparation->refresh_library = true;
  }
}

- (void)finishLaunchGameAtPath:(const std::filesystem::path&)launch_path
                     displayName:(NSString*)display_name
    skipMemoryEntitlementWarning:(BOOL)skipMemoryEntitlementWarning
                     preparation:(const LaunchPreparation&)preparation {
  NSString* path_ns = ToNSString(launch_path.string());
  if (preparation.missing_god_data) {
    XEPresentOKAlert(
        self,
        NSLocalizedString(@"Missing Game Data",
                          @"Alert title: GOD package lacks its .data folder"),
        NSLocalizedString(
            @"This GOD package needs its matching .data folder in the same directory. Transfer "
            @"both the GOD file and its .data folder, then try again.",
            @"Alert message: GOD package lacks its .data folder"));
    // The library's last look at that folder may be out of date: list it again.
    xe::ui::ListIOSLibraryFolderAgain(launch_path.parent_path());
    [self refreshImportedGamesAsync];
    return;
  }
  if (preparation.problem) {
    [self presentLaunchProblemAlertWithMessage:preparation.problem];
    if (preparation.refresh_library) {
      // A game file gone or changed: the scan lists its folder again, whatever its date says.
      xe::ui::ListIOSLibraryFolderAgain(launch_path.parent_path());
      [self refreshImportedGamesAsync];
    }
    return;
  }
  // An original Xbox game runs through the Xbox emulator, which the user brings. Said here,
  // before the game starts, so the launch doesn't fail for it later.
  if (preparation.original_xbox && !xe::ui::IsIOSXeFuReady(preparation.title_id)) {
    [self presentMissingXboxEmulatorAlert];
    return;
  }

  // Check the actual attachment at launch. The poll may not have seen
  // the tool connect or disconnect yet.
  const bool configured = self.appContext && self.appContext->interpreter_requested();
  const bool usable = XeJITUsable() && !xe::cpu::backend::IOSJitMemory::MappingRefused();
  if (!usable && !configured) {
    [self noteJITTurnedOff];
  }
  const bool paired = [self shouldTryBuiltInJITAutomatically];
  const auto mode = xe::ui::ChooseIOSLaunchCPU(
      configured, usable, XeCanInterpret(), paired,
      GetUserDefaultBool(kXeniaInterpreterNoticeAccepted, false));
  if (mode == xe::ui::IOSLaunchCPU::kTurnOnJit) {
    if (paired && [self requestBuiltInJITForPendingLaunchPath:&launch_path automatic:YES]) {
      return;
    }
    [self presentJITRequiredAlertForLaunchPath:launch_path displayName:display_name];
    return;
  }
  if (mode == xe::ui::IOSLaunchCPU::kOfferInterpreter) {
    [self offerInterpreterForLaunchPath:launch_path displayName:display_name];
    return;
  }
  const bool use_interpreter = mode == xe::ui::IOSLaunchCPU::kInterpreter;
  if (use_interpreter) {
    pending_external_launch_path_.clear();
    ClearPendingExternalLaunchPathPreference();
  }

  if (!skipMemoryEntitlementWarning) {
    [self updateMemoryEntitlementStatusUI];
    if (!self.memoryEntitlementEnabled) {
      [self presentMemoryEntitlementWarningForLaunchPath:launch_path displayName:display_name];
      return;
    }
  }

  const uint32_t launch_title_id = preparation.title_id;
  NSMutableArray<XeniaIOSExternalLibraryAccess*>* launch_external_accesses = preparation.accesses;
  const BOOL launches_dashboard = xe::ui::IsIOSInstalledDashboardPath(launch_path);
  launched_path_ = launch_path;
  [launched_accesses_ release];
  launched_accesses_ = [launch_external_accesses copy];
  dashboard_session_ = launches_dashboard;
  if (library_scan_stop_ && !*library_scan_stop_) {
    // Its connection is the game's now. No harm if the scan is already done.
    *library_scan_stop_ = true;
  }
  dashboard_session_path_ = launches_dashboard ? launch_path : std::filesystem::path();
  self.inGameMenuOverlay.exitsToDashboard = NO;

  if (self.gameStopInProgress || self.gameRunning) {
    if (self.appContext) {
      // The new game must not start under the old one's menu or user pause, and a guest thread
      // waiting on a prompt would hold up the old game's teardown.
      XeniaCancelGuestAlerts(self);
      [self hideInGameMenuOverlay];
      if (emulation_paused_by_user_) {
        [self setEmulationPausedByUser:NO];
      }
      self.gameRunning = YES;
      [self.launchStatusView beginLaunchWithTitle:display_name
                                             note:XeniaLaunchNoteForGamePath(launch_path, use_interpreter)];
      if (self.gameStopInProgress) {
        [self dismissStatusToast];
      }
      self.gameStopInProgress = NO;
      active_game_title_id_ = launch_title_id;
      xe_ios_system_link_set_playing(active_game_title_id_);
      [self applyTouchLayoutModelForTitleID:active_game_title_id_];
      xe_request_landscape_orientation(self);
      [UIView animateWithDuration:0.3
          animations:^{
            self.launcherOverlayView.alpha = 0.0;
          }
          completion:^(__unused BOOL finished) {
            self.launcherOverlayView.hidden = YES;
            [self updateTouchControlsOverlayVisibilityAnimated:YES];
          }];
      [self retainExternalGameAccessesForLaunch:launch_external_accesses replaceExisting:NO];
      self.inGameMenuOverlay.gameTitle =
        [self menuTitleForDisplayName:display_name titleID:launch_title_id path:launch_path];
      self.inGameMenuOverlay.sessionStartDate = [NSDate date];
      [self recordGamePlayed:launch_title_id dashboard:launches_dashboard];
      [self noteLaunchForLiveInvite:launch_title_id];
      self.appContext->LaunchGame(std::string([path_ns UTF8String]), use_interpreter);
    } else {
      [self presentLaunchProblemAlertWithMessage:NSLocalizedString(
          @"XeniOS isn't ready yet. Try again.",
          @"Alert message: launch could not be queued")];
    }
    return;
  }

  self.gameRunning = YES;
  [self.launchStatusView beginLaunchWithTitle:display_name
                                         note:XeniaLaunchNoteForGamePath(launch_path, use_interpreter)];
  active_game_title_id_ = launch_title_id;
  xe_ios_system_link_set_playing(active_game_title_id_);
  [self applyTouchLayoutModelForTitleID:active_game_title_id_];

  xe_request_landscape_orientation(self);
  [UIView animateWithDuration:0.3
      animations:^{
        self.launcherOverlayView.alpha = 0.0;
      }
      completion:^(__unused BOOL finished) {
        self.launcherOverlayView.hidden = YES;
        [self updateTouchControlsOverlayVisibilityAnimated:YES];
      }];

  if (self.appContext) {
    [self retainExternalGameAccessesForLaunch:launch_external_accesses replaceExisting:YES];
    self.inGameMenuOverlay.gameTitle =
        [self menuTitleForDisplayName:display_name titleID:launch_title_id path:launch_path];
    self.inGameMenuOverlay.sessionStartDate = [NSDate date];
    [self recordGamePlayed:launch_title_id dashboard:launches_dashboard];
    [self noteLaunchForLiveInvite:launch_title_id];
    self.appContext->LaunchGame(std::string([path_ns UTF8String]), use_interpreter);
  } else {
    [self presentLaunchProblemAlertWithMessage:NSLocalizedString(
        @"XeniOS isn't ready yet. Try again.",
        @"Alert message: launch failed")];
    self.launcherOverlayView.hidden = NO;
    self.launcherOverlayView.alpha = 1.0;
    [self updateTouchControlsOverlayVisibilityAnimated:YES];
  }
}

- (BOOL)installTitleUpdateAtPath:(NSString*)path
                          status:(NSString**)status_out
                  notTitleUpdate:(BOOL*)not_title_update_out {
  if (status_out) {
    *status_out = nil;
  }
  if (not_title_update_out) {
    *not_title_update_out = NO;
  }
  if (!self.appContext) {
    if (status_out) {
      *status_out =
          NSLocalizedString(@"App context unavailable.", @"Error text: app context is unavailable");
    }
    return NO;
  }

  std::string status;
  bool not_title_update = false;
  BOOL success = self.appContext->InstallTitleUpdate(std::string([path UTF8String]), &status,
                                                     &not_title_update);
  if (status_out && !status.empty()) {
    *status_out = ToNSString(status);
  }
  if (not_title_update_out) {
    *not_title_update_out = not_title_update;
  }
  if (success) {
    // Its description and thumbnail, for Updates & Add-ons.
    xe_save_title_update_metadata(std::filesystem::path([path UTF8String]));
  }
  return success;
}

- (void)presentGameActionsSheetForIndex:(size_t)game_index {
  XeniaIOSGameActionsViewController* actions_controller =
      [self newGameActionsControllerForIndex:game_index];
  if (!actions_controller) {
    return;
  }

  // A phone: the Library turns into the game's page where it stands.
  XeniaIOSLauncherOverlayView* library = self.launcherOverlayView;
  const BOOL in_place = !self.presentedViewController && library.canShowGameDetailInPlace;
  [self wireLeavingRowsOf:actions_controller forIndex:game_index inPlace:in_place];
  if (in_place) {
    [self showGameActionsInPlace:actions_controller forIndex:game_index];
    [actions_controller release];
    return;
  }

  __unsafe_unretained XeniaViewController* unsafe_self = self;
  actions_controller.actionHandler = ^(XeniaIOSGameAction action) {
    // Play and Convert leave the game page; every other sheet opens over it, so closing that
    // sheet comes back to the game.
    if (action != XeniaIOSGameActionPlay && action != XeniaIOSGameActionConvertToZar) {
      [unsafe_self performGameAction:action forIndex:game_index];
      return;
    }
    [unsafe_self dismissViewControllerAnimated:YES
                                    completion:^{
                                      [unsafe_self performGameAction:action forIndex:game_index];
                                    }];
  };

  XeniaLandscapeNavigationController* navigation_controller =
      [[XeniaLandscapeNavigationController alloc] initWithRootViewController:actions_controller];
  XEConfigureDestinationPresentation(navigation_controller, self.view, CGSizeMake(520.0, 620.0),
                                     NO);
  [self presentViewController:navigation_controller animated:YES completion:nil];
  [navigation_controller release];
  [actions_controller release];
}

// The game page for a game, not yet shown or wired to leave; the caller owns it.
- (XeniaIOSGameActionsViewController*)newGameActionsControllerForIndex:(size_t)game_index {
  if (game_index >= discovered_games_.size()) {
    return nil;
  }

  const IOSDiscoveredGame& game = discovered_games_[game_index];
  NSString* game_title =
      game.title.empty() ? ToNSString(game.path.stem().string()) : ToNSString(game.title);
  XeniaIOSGameActionsViewController* actions_controller = [[XeniaIOSGameActionsViewController alloc]
          initWithGameTitle:game_title
                    titleID:game.title_id
      supportsCompatibility:game.title_id != 0 && xe_game_system_supports_compatibility(game.system)
      supportsManageContent:game.title_id != 0 &&
                            xe_game_system_supports_manage_content(game.system)
      supportsDiscSelection:game.discs.size() > 1
            supportsPatches:self.appContext && game.title_id != 0
      supportsZarConversion:xe_game_supports_zar_conversion(game)];
  actions_controller.discCount = xe::ui::IOSDiscCount(game);
  if (!game.icon_data.empty()) {
    actions_controller.fallbackIcon = [UIImage
        imageWithData:[NSData dataWithBytes:game.icon_data.data() length:game.icon_data.size()]];
  }
  if (game.has_compat_info) {
    NSString* status = ToNSString(game.compat_status);
    actions_controller.statusText = xe_compat_status_label(status);
    actions_controller.statusColor = xe_compat_status_color(status);
  }
  actions_controller.appContext = self.appContext;
  actions_controller.copyPath = game.path.string();
  actions_controller.mediaID = game.media_id;
  actions_controller.contentTitleID = game.content_title_id();
  actions_controller.contentHost = self;
  actions_controller.deleteTitle =
      XeniaGameHasImportedDisc(game)
          ? NSLocalizedString(@"Delete Game", @"game page: more menu")
          : NSLocalizedString(@"Remove or Delete", @"game page: more menu");
  if (game.discs.size() > 1) {
    NSMutableArray<NSString*>* labels = [NSMutableArray array];
    NSMutableArray<NSString*>* details = [NSMutableArray array];
    for (const auto& disc : game.discs) {
      [labels addObject:ToNSString(disc.label)];
      [details addObject:XeniaGameDiscDetail(disc) ?: @""];
    }
    actions_controller.discLabels = labels;
    actions_controller.discDetails = details;
  }
  if (game.has_compat_info) {
    actions_controller.compatibilityStatus = ToNSString(game.compat_status);
    actions_controller.compatibilityPerformance = ToNSString(game.compat_perf);
    actions_controller.compatibilityNotes = ToNSString(game.compat_notes);
  }
  return actions_controller;
}

#pragma mark - The Mac Library's game panel

// Puts the page for |tab| of the game at |game_index| in the panel, in place of the one there;
// NSNotFound takes the page out.
- (void)showLibraryInspectorPageForIndex:(NSUInteger)game_index
                                     tab:(NSInteger)tab
                                  inView:(UIView*)container {
  // A page still being made for an earlier pick is dropped; the shown one stays until the new
  // one is ready, so the panel never shows an empty or half-filled page between games.
  [self dropMacInspectorPage:&mac_inspector_pending_];
  if (game_index == NSNotFound || game_index >= discovered_games_.size() || !container) {
    [self dropMacInspectorPage:&mac_inspector_controller_];
    return;
  }
  const IOSDiscoveredGame& game = discovered_games_[game_index];
  UIViewController* page = nil;
  if (tab == XeniaLibraryInspectorTabSettings) {
    if (!game.title_id) {
      [self dropMacInspectorPage:&mac_inspector_controller_];
      return;
    }
    NSString* game_title =
        game.title.empty() ? ToNSString(game.path.stem().string()) : ToNSString(game.title);
    XeniaConfigViewController* config_controller =
        [[XeniaConfigViewController alloc] initWithCatalogKind:IOSConfigCatalogKind::kPerGame
                                                         style:UITableViewStyleInsetGrouped
                                                   gameTitleID:game.title_id
                                                     gameTitle:game_title];
    config_controller.appContext = self.appContext;
    config_controller.gameRunning = self.gameRunning;
    config_controller.originalXbox = game.original_xbox;
    page = config_controller;
  } else {
    XeniaIOSGameActionsViewController* actions_controller =
        [self newGameActionsControllerForIndex:game_index];
    if (!actions_controller) {
      [self dropMacInspectorPage:&mac_inspector_controller_];
      return;
    }
    actions_controller.showsRowsOnly = YES;
    actions_controller.pagePart = tab == XeniaLibraryInspectorTabContent ? XeniaGamePagePartContent
                                  : tab == XeniaLibraryInspectorTabOnline
                                      ? XeniaGamePagePartOnline
                                      : XeniaGamePagePartPatches;
    [self wireLeavingRowsOf:actions_controller forIndex:game_index inPlace:YES];
    __unsafe_unretained XeniaViewController* unsafe_self = self;
    actions_controller.actionHandler = ^(XeniaIOSGameAction action) {
      [unsafe_self performGameAction:action forIndex:game_index];
    };
    page = actions_controller;
  }
  NSString* game_key = ToNSString(game.path.string());
  const BOOL same_page = mac_inspector_controller_ && tab == mac_inspector_tab_ &&
                         [game_key isEqualToString:mac_inspector_game_];
  mac_inspector_pending_ = page;
  const NSUInteger generation = ++mac_inspector_generation_;
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  void (^reveal)(void) = ^{
    [unsafe_self revealMacInspectorPageOfGeneration:generation
                                               game:game_key
                                                tab:tab
                                         keepScroll:same_page];
  };
  // Before the page loads: a part says when its rows are in.
  if ([page isKindOfClass:[XeniaIOSGameActionsViewController class]]) {
    ((XeniaIOSGameActionsViewController*)page).partReadyHandler = reveal;
  }
  [self addChildViewController:page];
  page.view.frame = container.bounds;
  page.view.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
  page.view.backgroundColor = UIColor.clearColor;
  page.view.hidden = YES;
  [container insertSubview:page.view atIndex:0];
  [page didMoveToParentViewController:self];
  if ([page isKindOfClass:[UITableViewController class]]) {
    // Settings' groups start under the panel's tabs as the other tabs' do, whatever insets the
    // window's bars would give a table.
    UITableView* table = ((UITableViewController*)page).tableView;
    table.contentInsetAdjustmentBehavior = UIScrollViewContentInsetAdjustmentNever;
    table.contentInset = UIEdgeInsetsMake(8.0, 0.0, 12.0, 0.0);
    table.contentOffset = CGPointMake(0.0, -8.0);
    dispatch_async(dispatch_get_main_queue(), reveal);
  }
  // Shown anyway if its rows are slow to come (a patch file on a slow disk).
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, int64_t(0.5 * NSEC_PER_SEC)),
                 dispatch_get_main_queue(), reveal);
}

// Takes a page of the panel out.
- (void)dropMacInspectorPage:(UIViewController**)slot {
  UIViewController* old = *slot;
  if (!old) {
    return;
  }
  *slot = nil;
  [old willMoveToParentViewController:nil];
  [old.view removeFromSuperview];
  [old removeFromParentViewController];
  [old release];
}

static UIScrollView* XeniaFirstScrollView(UIView* view) {
  if ([view isKindOfClass:[UIScrollView class]]) {
    return (UIScrollView*)view;
  }
  for (UIView* subview in view.subviews) {
    if (UIScrollView* found = XeniaFirstScrollView(subview)) {
      return found;
    }
  }
  return nil;
}

// Swaps the made page in for the shown one in one frame, with no animation. The same game's
// page, made again, keeps where it was scrolled to; another game's starts at the top.
- (void)revealMacInspectorPageOfGeneration:(NSUInteger)generation
                                      game:(NSString*)game
                                       tab:(NSInteger)tab
                                keepScroll:(BOOL)keep_scroll {
  UIViewController* page = mac_inspector_pending_;
  if (!page || generation != mac_inspector_generation_) {
    return;
  }
  mac_inspector_pending_ = nil;
  UIViewController* old = mac_inspector_controller_;
  mac_inspector_controller_ = page;
  [mac_inspector_game_ release];
  mac_inspector_game_ = [game copy];
  mac_inspector_tab_ = tab;
  [UIView performWithoutAnimation:^{
    [page.view layoutIfNeeded];
    UIScrollView* old_scroll = keep_scroll && old ? XeniaFirstScrollView(old.view) : nil;
    UIScrollView* new_scroll = old_scroll ? XeniaFirstScrollView(page.view) : nil;
    if (new_scroll) {
      const CGFloat top = -new_scroll.adjustedContentInset.top;
      const CGFloat bottom = MAX(top, new_scroll.contentSize.height -
                                          CGRectGetHeight(new_scroll.bounds) +
                                          new_scroll.adjustedContentInset.bottom);
      new_scroll.contentOffset =
          CGPointMake(0.0, MIN(MAX(old_scroll.contentOffset.y, top), bottom));
    }
    page.view.hidden = NO;
    UIViewController* dropped = old;
    [self dropMacInspectorPage:&dropped];
  }];
}

// For a game on more than one disc, an item per disc that plays it ("Play Disc 2", with the
// disc's own label under it); none for a game on one disc.
- (NSArray<UIMenuElement*>*)playDiscActionsForIndex:(NSUInteger)game_index {
  NSMutableArray<UIMenuElement*>* actions = [NSMutableArray array];
  if (game_index >= discovered_games_.size() || discovered_games_[game_index].discs.size() < 2) {
    return actions;
  }
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  const auto& discs = discovered_games_[game_index].discs;
  // Each disc once, by where it really is; two copies of one disc in different folders are both
  // kept, and told apart by their folder.
  std::vector<NSUInteger> shown;
  std::vector<std::filesystem::path> places;
  NSCountedSet* labels = [[[NSCountedSet alloc] init] autorelease];
  for (NSUInteger disc_index = 0; disc_index < discs.size(); ++disc_index) {
    std::error_code ec;
    std::filesystem::path place = std::filesystem::weakly_canonical(discs[disc_index].path, ec);
    if (ec) {
      place = discs[disc_index].path.lexically_normal();
    }
    if (std::find(places.begin(), places.end(), place) != places.end()) {
      continue;
    }
    places.push_back(place);
    shown.push_back(disc_index);
    [labels addObject:ToNSString(discs[disc_index].label)];
  }
  for (NSUInteger disc_index : shown) {
    const auto& disc = discs[disc_index];
    NSString* title =
        disc.disc_number
            ? [NSString stringWithFormat:NSLocalizedString(@"Play Disc %u",
                                                           @"Library: plays one disc of a game "
                                                           @"on several; %u is the disc's "
                                                           @"number"),
                                         unsigned(disc.disc_number)]
            : [NSString stringWithFormat:NSLocalizedString(@"Play %@",
                                                           @"Library: plays one disc of a game "
                                                           @"on several; %@ is the disc's name"),
                                         ToNSString(disc.label)];
    UIAction* action = [UIAction actionWithTitle:title
                                           image:[UIImage systemImageNamed:@"opticaldisc"]
                                      identifier:nil
                                         handler:^(__kindof UIAction* __unused a) {
                                           [unsafe_self launchDisc:disc_index
                                                       ofGameIndex:game_index];
                                         }];
    NSString* label = ToNSString(disc.label);
    // A disc found twice, in two folders, shows the folder each copy is in.
    action.subtitle = [labels countForObject:label] > 1
                          ? ToNSString(disc.path.parent_path().filename().string())
                          : (label.length ? label : XeniaGameDiscDetail(disc));
    [actions addObject:action];
  }
  return actions;
}

// The panel's ⋯ menu: what the game page's own menu has, for the selected game.
- (UIMenu*)libraryInspectorMenuForIndex:(NSUInteger)game_index {
  if (game_index >= discovered_games_.size()) {
    return nil;
  }
  const IOSDiscoveredGame& game = discovered_games_[game_index];
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  NSMutableArray<UIMenuElement*>* items = [NSMutableArray array];
  NSURL* url = [NSURL fileURLWithPath:ToNSString(game.path.string())];
  [items addObject:[UIAction actionWithTitle:NSLocalizedString(@"Show in Finder",
                                                               @"Library tile menu")
                                       image:[UIImage systemImageNamed:@"folder"]
                                  identifier:nil
                                     handler:^(__kindof UIAction* __unused action) {
                                       xe_host_reveal_in_finder(url);
                                     }]];
  [items addObject:[UIAction actionWithTitle:NSLocalizedString(@"Copy Launch Link",
                                                               @"Library game panel: more menu")
                                       image:[UIImage systemImageNamed:@"link"]
                                  identifier:nil
                                     handler:^(__kindof UIAction* __unused action) {
                                       [unsafe_self copyLaunchURLForGameAtIndex:game_index];
                                     }]];
  NSMutableArray<UIMenuElement*>* settings = [NSMutableArray array];
  if (game.title_id) {
    [settings addObject:[UIAction actionWithTitle:NSLocalizedString(
                                                      @"Reset Game Settings…",
                                                      @"Library game panel: more menu")
                                            image:[UIImage systemImageNamed:@"arrow.counterclockwise"]
                                       identifier:nil
                                          handler:^(__kindof UIAction* __unused action) {
                                            [unsafe_self
                                                confirmResetGameSettingsForIndex:game_index];
                                          }]];
  }
  UIAction* remove = [UIAction
      actionWithTitle:XeniaGameHasImportedDisc(game)
                          ? NSLocalizedString(@"Delete Game…", @"Library tile menu")
                          : NSLocalizedString(@"Remove from Library…", @"Library tile menu")
                image:[UIImage systemImageNamed:@"trash"]
           identifier:nil
              handler:^(__kindof UIAction* __unused action) {
                [unsafe_self confirmDeleteGameAtIndex:game_index];
              }];
  remove.attributes = UIMenuElementAttributesDestructive;
  [settings addObject:remove];
  return [UIMenu menuWithChildren:@[
    [UIMenu menuWithTitle:@"" image:nil identifier:nil options:UIMenuOptionsDisplayInline
                 children:items],
    [UIMenu menuWithTitle:@"" image:nil identifier:nil options:UIMenuOptionsDisplayInline
                 children:settings],
  ]];
}

// Rows on the game page that leave it: a disc to play, a way to convert. In place the page goes
// once the game is starting; as a sheet it goes first.
- (void)wireLeavingRowsOf:(XeniaIOSGameActionsViewController*)actions_controller
                 forIndex:(size_t)game_index
                  inPlace:(BOOL)in_place {
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  void (^leave)(void (^)(void)) = ^(void (^then)(void)) {
    if (in_place) {
      then();
      dispatch_async(dispatch_get_main_queue(), ^{
        [unsafe_self.launcherOverlayView hideGameDetailAnimated:NO];
      });
    } else {
      [unsafe_self dismissViewControllerAnimated:YES completion:then];
    }
  };
  void (^leave_copy)(void (^)(void)) = [[leave copy] autorelease];
  actions_controller.discHandler = ^(NSUInteger disc_index) {
    leave_copy(^{
      [unsafe_self launchDisc:disc_index ofGameIndex:game_index];
    });
  };
  if (game_index < discovered_games_.size() &&
      xe_game_supports_zar_conversion(discovered_games_[game_index])) {
    actions_controller.conversionChoicesLoader =
        ^(void (^update)(NSString*, BOOL, NSArray<XeniaIOSZarConversionChoice*>*)) {
          void (^update_copy)(NSString*, BOOL, NSArray<XeniaIOSZarConversionChoice*>*) =
              [[update copy] autorelease];
          [unsafe_self.zarConversionCoordinator
              loadConversionChoicesForGames:unsafe_self->discovered_games_
                                      index:game_index
                                     update:^(NSString* summary, BOOL estimating,
                                              NSArray<XeniaIOSZarConversionChoice*>* choices) {
                                       // Choosing one leaves the page for the conversion's sheet.
                                       NSMutableArray<XeniaIOSZarConversionChoice*>* leaving =
                                           [NSMutableArray array];
                                       for (XeniaIOSZarConversionChoice* choice in choices) {
                                         XeniaIOSZarConversionChoice* copy =
                                             [[[XeniaIOSZarConversionChoice alloc] init]
                                                 autorelease];
                                         copy.title = choice.title;
                                         copy.detail = choice.detail;
                                         copy.destructive = choice.destructive;
                                         void (^start)(void) = choice.handler;
                                         copy.handler = ^{
                                           leave_copy(start);
                                         };
                                         [leaving addObject:copy];
                                       }
                                       update_copy(summary, estimating, leaving);
                                     }];
        };
  }
}

// The library game a Storage request names (XeniaStorageTitleIdKey,
// XeniaStorageGamePathKey). NO when it is no longer in the library.
- (BOOL)findStorageGame:(NSDictionary*)request index:(size_t*)index_out {
  const uint32_t title_id = [request[XeniaStorageTitleIdKey] unsignedIntValue];
  // A game without a title ID is found by its library path.
  NSString* game_path = request[XeniaStorageGamePathKey];
  // By title ID first; by path for a game the scan read no title ID from, also
  // when the Storage screen knows its ID from the data it saved.
  for (int by_path = 0; by_path < 2; ++by_path) {
    for (size_t i = 0; i < discovered_games_.size(); ++i) {
      const IOSDiscoveredGame& game = discovered_games_[i];
      if (by_path ? game_path.length && !game.title_id &&
                        XeniaSameFilePath(game.path,
                                          std::filesystem::path(game_path.UTF8String))
                  : title_id && game.title_id == title_id) {
        *index_out = i;
        return YES;
      }
    }
  }
  return NO;
}

- (void)onStorageDeleteGameRequest:(NSNotification*)notification {
  size_t game_index = 0;
  if ([self findStorageGame:notification.userInfo index:&game_index]) {
    delete_from_storage_ = YES;
    [self confirmDeleteGameAtIndex:game_index];
  }
}

// Deletes one disc file of a game that has several. The Storage screen has
// asked; the game's other discs, updates, add-ons and saves stay.
- (void)onStorageDeleteDiscRequest:(NSNotification*)notification {
  UIViewController* presenter = [self topPresentedControllerForModalPresentation] ?: self;
  if (self.gameRunning) {
    XEPresentOKAlert(presenter,
                     NSLocalizedString(@"Couldn’t Delete Game", @"Delete game: alert title"),
                     NSLocalizedString(@"Close the game first.", @"Delete game: alert message"));
    return;
  }
  NSString* failure_title =
      NSLocalizedString(@"Couldn’t Delete Disc", @"Delete disc: alert title");
  NSString* requested_path = notification.userInfo[XeniaStorageDiscPathKey];
  size_t game_index = 0;
  const IOSDiscoveredGame::Disc* found = nullptr;
  if (requested_path.length && [self findStorageGame:notification.userInfo index:&game_index]) {
    const std::filesystem::path requested(requested_path.UTF8String);
    for (const IOSDiscoveredGame::Disc& disc : discovered_games_[game_index].discs) {
      if (XeniaSameFilePath(disc.path, requested)) {
        found = &disc;
        break;
      }
    }
  }
  if (!found || discovered_games_[game_index].discs.size() < 2) {
    // The library changed since the Storage screen measured: nothing is
    // deleted, and the scan has it measure again.
    XEPresentOKAlert(presenter, failure_title,
                     found ? NSLocalizedString(@"It is the game’s only disc. Delete the game to "
                                               @"remove it.",
                                               @"Delete disc: alert message")
                           : NSLocalizedString(@"The disc is no longer in the library.",
                                               @"Delete disc: alert message"));
    [self refreshImportedGamesAsync];
    return;
  }
  const std::filesystem::path disc_path = found->path;
  const bool is_external = found->is_external;
  UIAlertController* busy =
      [UIAlertController alertControllerWithTitle:NSLocalizedString(@"Deleting…",
                                                                    @"Delete game: progress")
                                          message:nil
                                   preferredStyle:UIAlertControllerStyleAlert];
  [presenter presentViewController:busy animated:YES completion:nil];
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    std::string error;
    // A disc in a linked folder is deleted there, with the folder's access held.
    const bool ok = XeniaRemoveGameCopy(disc_path, is_external, true, &error);
    NSString* failure = nil;
    if (!ok) {
      failure = error.empty() ? NSLocalizedString(@"The disc couldn’t be deleted.",
                                                  @"Delete disc: alert message")
                              : ToNSString(error);
    }
    dispatch_async(dispatch_get_main_queue(), ^{
      [unsafe_self finishDeleteGameWithBusy:busy
                               failureTitle:failure_title
                                    failure:failure
                                       from:presenter
                              keepPresenter:YES];
    });
  });
}

// Offers what can go with the game. Add-ons and saves stay unless asked for.
- (void)confirmDeleteGameAtIndex:(size_t)game_index {
  const BOOL from_storage = delete_from_storage_;
  delete_from_storage_ = NO;
  UIViewController* presenter = [self topPresentedControllerForModalPresentation] ?: self;
  if (self.gameRunning) {
    XEPresentOKAlert(presenter,
                     NSLocalizedString(@"Couldn’t Delete Game", @"Delete game: alert title"),
                     NSLocalizedString(@"Close the game first.", @"Delete game: alert message"));
    return;
  }
  const IOSDiscoveredGame game = discovered_games_[game_index];
  const BOOL imported = XeniaGameHasImportedDisc(game);
  const BOOL has_content = game.title_id != 0 && game.has_installed_content;
  const BOOL has_saves = game.title_id != 0 && xe_title_has_saves(game.title_id);
  NSString* game_title =
      game.title.empty() ? ToNSString(game.path.stem().string()) : ToNSString(game.title);
  NSString* title =
      imported
          ? [NSString stringWithFormat:NSLocalizedString(@"Delete %@?",
                                                         @"Delete game: title; %@ is the game"),
                                       game_title]
          : [NSString stringWithFormat:NSLocalizedString(@"Remove or Delete %@?",
                                                         @"Delete game: title; %@ is the game"),
                                       game_title];
  bool files_to_trash = XeniaGameFilesGoToTrash(game.path);
  for (const IOSDiscoveredGame::Disc& disc : game.discs) {
    files_to_trash = files_to_trash && XeniaGameFilesGoToTrash(disc.path);
  }
  NSString* message =
      imported ? [NSString stringWithFormat:NSLocalizedString(
                                                @"Its files are deleted from this %@. This can’t "
                                                @"be undone.",
                                                @"Delete game: message; %@ is the device's kind"),
                                            xe_host_device_noun()]
      : files_to_trash
          ? NSLocalizedString(@"Removing it from the library leaves its files where they are. "
                              @"Deleting its files moves them to the Trash.",
                              @"Delete game: message")
          : NSLocalizedString(@"Removing it from the library leaves its files in the linked "
                              @"folder. Deleting its files from the folder can’t be undone.",
                              @"Delete game: message");
  if (has_content || has_saves) {
    message = [message
        stringByAppendingFormat:
            @" %@", NSLocalizedString(@"Updates, add-ons and saves are kept unless you choose "
                                      @"otherwise. Achievements stay on their profile.",
                                      @"Delete game: message")];
  }
  UIAlertController* confirm =
      [UIAlertController alertControllerWithTitle:title
                                          message:message
                                   preferredStyle:XEActionSheetStyle()];
  // Reached from a menu, so there is no row to point at on iPad.
  confirm.popoverPresentationController.sourceView = presenter.view;
  confirm.popoverPresentationController.sourceRect =
      CGRectMake(CGRectGetMidX(presenter.view.bounds), CGRectGetMidY(presenter.view.bounds), 0, 0);
  confirm.popoverPresentationController.permittedArrowDirections = 0;
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  void (^add_choice)(NSString*, BOOL, BOOL, BOOL) =
      ^(NSString* action_title, BOOL content, BOOL saves, BOOL linked_files) {
        [confirm addAction:[UIAlertAction actionWithTitle:action_title
                                                    style:UIAlertActionStyleDestructive
                                                  handler:^(UIAlertAction* __unused action) {
                                                    [unsafe_self deleteGame:game
                                                                withContent:content
                                                                      saves:saves
                                                          deleteLinkedFiles:linked_files
                                                                       from:presenter
                                                              keepPresenter:from_storage];
                                                  }]];
      };
  void (^add)(NSString*, BOOL, BOOL) = ^(NSString* action_title, BOOL content, BOOL saves) {
    add_choice(action_title, content, saves, NO);
  };
  NSString* game_only = imported ? NSLocalizedString(@"Delete Game", @"Delete game: button")
                                 : NSLocalizedString(@"Remove from Library", @"Delete game: button");
  add(game_only, NO, NO);
  if (!imported) {
    add_choice(files_to_trash
                   ? NSLocalizedString(@"Move Files to Trash", @"Delete game: button")
                   : NSLocalizedString(@"Delete Files from Folder", @"Delete game: button"),
               NO, NO, YES);
  }
  if (has_content) {
    add(NSLocalizedString(@"Also Delete Updates & Add-ons", @"Delete game: button"), YES, NO);
  }
  if (has_saves) {
    add(has_content ? NSLocalizedString(@"Also Delete Updates, Add-ons & Saves", @"Delete game: button")
                    : NSLocalizedString(@"Also Delete Saves", @"Delete game: button"),
        has_content, YES);
  }
  [confirm addAction:[UIAlertAction actionWithTitle:NSLocalizedString(@"Cancel",
                                                                      @"Delete game: button")
                                              style:UIAlertActionStyleCancel
                                            handler:nil]];
  [presenter presentViewController:confirm animated:YES completion:nil];
}

- (void)deleteGame:(const IOSDiscoveredGame&)game
          withContent:(BOOL)content
                saves:(BOOL)saves
    deleteLinkedFiles:(BOOL)delete_linked_files
                 from:(UIViewController*)presenter
        keepPresenter:(BOOL)keep_presenter {
  // Another copy of the title in the library still uses its shader cache.
  const BOOL last_copy = game.title_id != 0 &&
                         std::count_if(discovered_games_.begin(), discovered_games_.end(),
                                       [&game](const IOSDiscoveredGame& other) {
                                         return other.title_id == game.title_id;
                                       }) <= 1;
  UIAlertController* busy =
      [UIAlertController alertControllerWithTitle:NSLocalizedString(@"Deleting…",
                                                                    @"Delete game: progress")
                                          message:nil
                                   preferredStyle:UIAlertControllerStyleAlert];
  [presenter presentViewController:busy animated:YES completion:nil];
  const IOSDiscoveredGame game_copy = game;
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    std::string error;
    const bool ok = XeniaRemoveLibraryGame(game_copy, content, saves, delete_linked_files,
                                           last_copy, &error);
    NSString* failure = nil;
    if (!ok) {
      failure = error.empty() ? NSLocalizedString(@"The game couldn’t be removed.",
                                                  @"Delete game: alert message")
                              : ToNSString(error);
    }
    dispatch_async(dispatch_get_main_queue(), ^{
      [unsafe_self finishDeleteGameWithBusy:busy
                               failureTitle:NSLocalizedString(@"Couldn’t Delete Game",
                                                              @"Delete game: alert title")
                                    failure:failure
                                       from:presenter
                              keepPresenter:keep_presenter];
    });
  });
}

// Deletes what the Storage screen's Select mode chose, already confirmed there:
// library games as Delete Game does, and the data of games that aren't in the
// library. One busy alert, one list of what failed, one scan.
- (void)onStorageDeleteEntriesRequest:(NSNotification*)notification {
  UIViewController* presenter = [self topPresentedControllerForModalPresentation] ?: self;
  if (self.gameRunning) {
    XEPresentOKAlert(presenter,
                     NSLocalizedString(@"Couldn’t Delete Game", @"Delete game: alert title"),
                     NSLocalizedString(@"Close the game first.", @"Delete game: alert message"));
    return;
  }
  NSDictionary* request = notification.userInfo;
  const bool content = [request[XeniaStorageDeleteContentKey] boolValue];
  const bool saves = [request[XeniaStorageDeleteSavesKey] boolValue];
  const bool delete_linked_files = [request[XeniaStorageDeleteLinkedFilesKey] boolValue];
  // Each entry is found again by title ID and path: the library can have changed
  // since the Storage screen measured.
  auto removals = std::make_shared<std::vector<StorageRemoval>>();
  std::vector<size_t> game_indexes;
  for (NSDictionary* entry in request[XeniaStorageEntriesKey]) {
    StorageRemoval removal;
    NSString* name = entry[XeniaStorageNameKey];
    removal.name = name.UTF8String ?: "";
    removal.in_library = [entry[XeniaStorageInLibraryKey] boolValue];
    removal.title_id = [entry[XeniaStorageTitleIdKey] unsignedIntValue];
    if (removal.in_library) {
      size_t game_index = 0;
      if (![self findStorageGame:entry index:&game_index]) {
        removal.refusal =
            NSLocalizedString(@"It is no longer in the library.", @"Delete selected: reason")
                .UTF8String;
      } else if (std::find(game_indexes.begin(), game_indexes.end(), game_index) !=
                 game_indexes.end()) {
        continue;  // Named twice.
      } else {
        game_indexes.push_back(game_index);
        removal.game = discovered_games_[game_index];
      }
    } else if (!removal.title_id) {
      continue;  // Nothing is kept without a title ID.
    } else if (std::any_of(discovered_games_.begin(), discovered_games_.end(),
                           [&removal](const IOSDiscoveredGame& game) {
                             return game.title_id == removal.title_id;
                           })) {
      // Its updates and saves belong to a game again.
      removal.refusal =
          NSLocalizedString(@"It is in your library now.", @"Delete selected: reason").UTF8String;
    }
    removals->push_back(std::move(removal));
  }
  if (removals->empty()) {
    return;
  }
  // Another copy of a title that stays in the library still uses its shader
  // cache.
  for (StorageRemoval& removal : *removals) {
    if (!removal.in_library || !removal.refusal.empty() || !removal.game.title_id) {
      continue;
    }
    const uint32_t title_id = removal.game.title_id;
    const auto copies = std::count_if(
        discovered_games_.begin(), discovered_games_.end(),
        [title_id](const IOSDiscoveredGame& other) { return other.title_id == title_id; });
    const auto going =
        std::count_if(removals->begin(), removals->end(), [title_id](const StorageRemoval& other) {
          return other.in_library && other.refusal.empty() && other.game.title_id == title_id;
        });
    removal.last_copy = copies <= going;
  }
  // A library entry, found or not, means the list on screen is out of date.
  const BOOL rescan =
      std::any_of(removals->begin(), removals->end(),
                  [](const StorageRemoval& removal) { return removal.in_library; });
  UIAlertController* busy =
      [UIAlertController alertControllerWithTitle:NSLocalizedString(@"Deleting…",
                                                                    @"Delete game: progress")
                                          message:nil
                                   preferredStyle:UIAlertControllerStyleAlert];
  [presenter presentViewController:busy animated:YES completion:nil];
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    // "Name: why", one line for each entry that couldn't be removed.
    NSMutableArray<NSString*>* failed = [[NSMutableArray alloc] init];
    for (const StorageRemoval& removal : *removals) {
      @autoreleasepool {
        std::string error = removal.refusal;
        bool ok = error.empty();
        if (ok && removal.in_library) {
          ok = XeniaRemoveLibraryGame(removal.game, content, saves, delete_linked_files,
                                      removal.last_copy, &error);
        } else if (ok) {
          ok = xe_ios_remove_title_data(removal.title_id, &error);
        }
        if (!ok) {
          NSString* why = error.empty() ? NSLocalizedString(@"It couldn’t be removed.",
                                                            @"Delete selected: reason")
                                        : ToNSString(error);
          [failed addObject:[NSString stringWithFormat:@"%@: %@", ToNSString(removal.name), why]];
        }
      }
    }
    dispatch_async(dispatch_get_main_queue(), ^{
      NSString* failure_title = nil;
      NSString* failure = nil;
      if (failed.count) {
        failure_title =
            failed.count == 1
                ? NSLocalizedString(@"Couldn’t Delete 1 Item", @"Delete selected: alert title")
                : [NSString stringWithFormat:NSLocalizedString(@"Couldn’t Delete %lu Items",
                                                               @"Delete selected: alert title"),
                                             (unsigned long)failed.count];
        failure = [failed componentsJoinedByString:@"\n"];
      }
      [failed release];
      if (!rescan) {
        // Nothing left the library: the Storage screen only measures again.
        [busy dismissViewControllerAnimated:YES
                                 completion:^{
                                   if (failure) {
                                     XEPresentOKAlert(presenter, failure_title, failure);
                                   }
                                   [[NSNotificationCenter defaultCenter]
                                       postNotificationName:XeniaStorageDidChangeNotification
                                                     object:nil];
                                 }];
        return;
      }
      [unsafe_self finishDeleteGameWithBusy:busy
                               failureTitle:failure_title
                                    failure:failure
                                       from:presenter
                              keepPresenter:YES];
    });
  });
}

- (void)finishDeleteGameWithBusy:(UIAlertController*)busy
                    failureTitle:(NSString*)failure_title
                         failure:(NSString*)failure
                            from:(UIViewController*)presenter
                   keepPresenter:(BOOL)keep_presenter {
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  [busy dismissViewControllerAnimated:YES
                           completion:^{
                             if (failure) {
                               XEPresentOKAlert(presenter, failure_title, failure);
                             } else if (keep_presenter) {
                               // The Storage screen measures again once the
                               // library is refreshed.
                             } else if (unsafe_self.launcherOverlayView.showsGameDetail) {
                               [unsafe_self.launcherOverlayView hideGameDetailAnimated:YES];
                             } else if (presenter != unsafe_self) {
                               [presenter dismissViewControllerAnimated:YES completion:nil];
                             }
                             [unsafe_self refreshImportedGamesAsync];
                           }];
}

- (void)launchDisc:(NSUInteger)disc_index ofGameIndex:(size_t)game_index {
  if (game_index >= discovered_games_.size() ||
      disc_index >= discovered_games_[game_index].discs.size()) {
    return;
  }
  const IOSDiscoveredGame& game = discovered_games_[game_index];
  const auto& disc = game.discs[disc_index];
  NSString* game_title =
      game.title.empty() ? ToNSString(game.path.stem().string()) : ToNSString(game.title);
  NSString* label = ToNSString(disc.label);
  NSString* display_name =
      label.length
          ? [NSString stringWithFormat:NSLocalizedString(@"%1$@ (%2$@)",
                                                         @"Disc picker title; %1$@ is the game "
                                                         @"title, %2$@ the disc label"),
                                       game_title, label]
          : game_title;
  [self launchGameAtPath:disc.path displayName:display_name];
}

- (void)showGameActionsInPlace:(XeniaIOSGameActionsViewController*)actions_controller
                      forIndex:(size_t)game_index {
  XeniaIOSLauncherOverlayView* library = self.launcherOverlayView;
  [self releaseInPlaceGameActions];
  actions_controller.showsRowsOnly = YES;
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  actions_controller.actionHandler = ^(XeniaIOSGameAction action) {
    [unsafe_self performGameAction:action forIndex:game_index];
    // Play and Convert leave the page; the rest open sheets over it. Closing it lets go of the
    // controller that owns this block, so that waits until the block has returned.
    if (action == XeniaIOSGameActionPlay || action == XeniaIOSGameActionConvertToZar) {
      dispatch_async(dispatch_get_main_queue(), ^{
        [unsafe_self.launcherOverlayView hideGameDetailAnimated:NO];
      });
    }
  };
  in_place_actions_controller_ = [actions_controller retain];
  [self addChildViewController:actions_controller];
  library.gameDetailClosedHandler = ^{
    [unsafe_self releaseInPlaceGameActions];
  };
  [library showGameDetailForGameIndex:game_index
                             rowsView:actions_controller.view
                             moreMenu:[actions_controller moreMenu]];
  [actions_controller didMoveToParentViewController:self];
}

- (void)releaseInPlaceGameActions {
  XeniaIOSGameActionsViewController* controller = in_place_actions_controller_;
  if (!controller) {
    return;
  }
  in_place_actions_controller_ = nil;
  [controller willMoveToParentViewController:nil];
  if (controller.view.superview && !self.launcherOverlayView.showsGameDetail) {
    [controller.view removeFromSuperview];
  }
  [controller removeFromParentViewController];
  [controller release];
}

- (void)performGameAction:(XeniaIOSGameAction)action forIndex:(size_t)game_index {
  if (game_index >= discovered_games_.size()) {
    return;
  }

  switch (action) {
    case XeniaIOSGameActionPlay: {
      const IOSDiscoveredGame& game = discovered_games_[game_index];
      [self launchGameAtPath:game.path displayName:ToNSString(game.title)];
    } break;
    case XeniaIOSGameActionGameSettings:
      [self presentGameSettingsSheetForIndex:game_index];
      break;
    case XeniaIOSGameActionResetGameSettings:
      [self confirmResetGameSettingsForIndex:game_index];
      break;
    case XeniaIOSGameActionTouchLayout:
      [self presentGameTouchLayoutSheetForIndex:game_index];
      break;
    case XeniaIOSGameActionCompatibility:
      [self presentCompatibilitySheetForIndex:game_index];
      break;
    case XeniaIOSGameActionManageContent:
      [self presentManageContentSheetForIndex:game_index];
      break;
    case XeniaIOSGameActionLaunchDisc:
      [self presentDiscSelectionSheetForIndex:game_index];
      break;
    case XeniaIOSGameActionPatches:
      [self presentPatchesSheetForIndex:game_index];
      break;
    case XeniaIOSGameActionConvertToZar:
      [self.zarConversionCoordinator presentConversionOptionsForGames:discovered_games_
                                                                index:game_index];
      break;
    case XeniaIOSGameActionDeleteGame:
      [self confirmDeleteGameAtIndex:game_index];
      break;
    case XeniaIOSGameActionCopyLaunchURL:
      [self copyLaunchURLForGameAtIndex:game_index];
      break;
    case XeniaIOSGameActionSystemLink: {
      const IOSDiscoveredGame& game = discovered_games_[game_index];
      const std::filesystem::path game_path = game.path;
      NSString* display_name = ToNSString(game.title);
      xe_ios_present_system_link_sheet([self topPresentedControllerForModalPresentation],
                                       display_name, game.title_id, ^{
        // The game page may still be open under the sheet.
        if (self.presentedViewController) {
          [self dismissViewControllerAnimated:YES
                                   completion:^{
                                     [self launchGameAtPath:game_path displayName:display_name];
                                   }];
        } else {
          [self launchGameAtPath:game_path displayName:display_name];
        }
      });
    } break;
  }
}

- (void)presentTouchLayoutGamePicker {
  NSMutableArray<XeniaIOSGamePickerItem*>* items =
      [NSMutableArray arrayWithCapacity:discovered_games_.size()];
  for (size_t i = 0; i < discovered_games_.size(); ++i) {
    const IOSDiscoveredGame& game = discovered_games_[i];
    if (!game.title_id) {
      continue;
    }

    NSString* title =
        game.title.empty() ? ToNSString(game.path.stem().string()) : ToNSString(game.title);
    NSMutableArray<NSString*>* details = [NSMutableArray array];
    [details
        addObject:[NSString
                      stringWithFormat:NSLocalizedString(
                                           @"Title ID %@",
                                           @"Picker row detail; %@ is a title ID in hexadecimal"),
                                       ToNSString(FormatTitleID(game.title_id))]];
    if (!game.content_type_name.empty()) {
      [details addObject:ToNSString(game.content_type_name)];
    } else if (game.discs.size() > 1) {
      [details addObject:[NSString
                             stringWithFormat:NSLocalizedString(
                                                  @"%zu discs",
                                                  @"Picker row detail; %zu is the number of discs"),
                                              game.discs.size()]];
    }

    [items addObject:[XeniaIOSGamePickerItem itemWithTitle:title
                                                  subtitle:[details componentsJoinedByString:@" · "]
                                                   titleID:game.title_id
                                                 gameIndex:static_cast<NSUInteger>(i)]];
  }

  if (items.count == 0) {
    XEPresentOKAlert(
        self,
        NSLocalizedString(@"No Games Available",
                          @"Alert title: no games for the touch layout picker"),
        NSLocalizedString(@"Import a game with a title ID before editing a per-game touch layout.",
                          @"Alert message: no games for the touch layout picker"));
    return;
  }

  XeniaIOSGamePickerViewController* picker = [[XeniaIOSGamePickerViewController alloc]
      initWithTitle:NSLocalizedString(@"Game Touch Layout",
                                      @"Title of the per-game touch layout picker")
             prompt:NSLocalizedString(@"Choose a title to edit before launch.",
                                      @"Prompt of the per-game touch layout picker")
              items:items];
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  picker.selectionHandler = ^(NSUInteger gameIndex) {
    [unsafe_self dismissViewControllerAnimated:YES
                                    completion:^{
                                      [unsafe_self presentGameTouchLayoutSheetForIndex:gameIndex];
                                    }];
  };

  XeniaLandscapeNavigationController* navigation_controller =
      [[XeniaLandscapeNavigationController alloc] initWithRootViewController:picker];
  XEConfigureDestinationPresentation(navigation_controller, self.view, CGSizeMake(560.0, 700.0),
                                     NO);
  UIViewController* presenter = [self topPresentedControllerForModalPresentation] ?: self;
  [presenter presentViewController:navigation_controller animated:YES completion:nil];
  [navigation_controller release];
  [picker release];
}

// A screen about one game. Over the phone's in-place game page it is pushed inside the page,
// on the game's own art; anywhere else (the iPad's game sheet, the in-game menu) it is a page of
// its own.
- (void)presentGameScreen:(UINavigationController*)navigation_controller
            preferredSize:(CGSize)preferred_size {
  UIViewController* presenter = [self topPresentedControllerForModalPresentation] ?: self;
  if (presenter == self && !self.gameRunning && self.launcherOverlayView.showsGameDetail) {
    __unsafe_unretained XeniaViewController* unsafe_self = self;
    XEPreparePagePush(navigation_controller,
                      [self.launcherOverlayView gameDetailForegroundViews], ^{
                        [unsafe_self.launcherOverlayView hideGameDetailAnimated:YES];
                      });
  } else {
    XEConfigureDestinationPresentation(navigation_controller, self.view, preferred_size, NO);
  }
  [presenter presentViewController:navigation_controller animated:YES completion:nil];
}

- (void)presentGameSettingsSheetForIndex:(size_t)game_index {
  if (game_index >= discovered_games_.size()) {
    return;
  }

  const IOSDiscoveredGame& game = discovered_games_[game_index];
  if (!game.title_id) {
    XEPresentOKAlert(self,
                     NSLocalizedString(@"Unavailable", @"Alert title: item cannot be configured"),
                     NSLocalizedString(
                         @"This item does not expose a title ID, so game settings cannot be saved.",
                         @"Alert message: game settings need a title ID"));
    return;
  }

  NSString* game_title =
      game.title.empty() ? ToNSString(game.path.stem().string()) : ToNSString(game.title);
  XeniaConfigViewController* config_controller =
      [[XeniaConfigViewController alloc] initWithCatalogKind:IOSConfigCatalogKind::kPerGame
                                                       style:UITableViewStyleInsetGrouped
                                                 gameTitleID:game.title_id
                                                   gameTitle:game_title];
  config_controller.appContext = self.appContext;
  config_controller.gameRunning = self.gameRunning;
  config_controller.originalXbox = game.original_xbox;
  XeniaLandscapeNavigationController* navigation_controller =
      [[XeniaLandscapeNavigationController alloc] initWithRootViewController:config_controller];
  [self presentGameScreen:navigation_controller preferredSize:CGSizeMake(640.0, 760.0)];
  [navigation_controller release];
  [config_controller release];
}

- (void)confirmResetGameSettingsForIndex:(size_t)game_index {
  if (game_index >= discovered_games_.size()) {
    return;
  }

  const IOSDiscoveredGame& game = discovered_games_[game_index];
  if (!game.title_id) {
    XEPresentOKAlert(self,
                     NSLocalizedString(@"Unavailable", @"Alert title: item cannot be configured"),
                     NSLocalizedString(
                         @"This item does not expose a title ID, so game settings cannot be reset.",
                         @"Alert message: game settings need a title ID"));
    return;
  }

  NSString* game_title =
      game.title.empty() ? ToNSString(game.path.stem().string()) : ToNSString(game.title);
  UIAlertController* confirm = [UIAlertController
      alertControllerWithTitle:NSLocalizedString(@"Reset Game Settings?",
                                                 @"Alert title: confirm resetting game settings")
                       message:[NSString
                                   stringWithFormat:NSLocalizedString(
                                                        @"Delete saved overrides for %@ and return "
                                                        @"this title to defaults.",
                                                        @"Alert message; %@ is the game title"),
                                                    game_title]
                preferredStyle:UIAlertControllerStyleAlert];
  [confirm
      addAction:[UIAlertAction actionWithTitle:NSLocalizedString(@"Cancel", @"Alert button: cancel")
                                         style:UIAlertActionStyleCancel
                                       handler:nil]];

  const uint32_t title_id = game.title_id;
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  [confirm
      addAction:
          [UIAlertAction
              actionWithTitle:NSLocalizedString(@"Reset",
                                                @"Alert button: confirm resetting game settings")
                        style:UIAlertActionStyleDestructive
                      handler:^(__unused UIAlertAction* action) {
                        const bool deleted = xe::ui::DeleteIOSGameConfig(title_id);
                        NSString* title =
                            deleted ? NSLocalizedString(
                                          @"Game Settings Reset",
                                          @"Alert title: result of resetting game settings")
                                    : NSLocalizedString(
                                          @"Game Settings Not Reset",
                                          @"Alert title: result of resetting game settings");
                        NSString* message =
                            deleted
                                ? NSLocalizedString(
                                      @"Deleted title-specific overrides. Relaunch before testing.",
                                      @"Alert message: game settings were reset")
                                : NSLocalizedString(
                                      @"Failed to delete title-specific overrides. Check "
                                      @"xenia.log.",
                                      @"Alert message: game settings could not be reset");
                        UIViewController* top_presenter =
                            [unsafe_self topPresentedControllerForModalPresentation];
                        UIViewController* presenter = top_presenter ?: unsafe_self;
                        XEPresentOKAlert(presenter, title, message);
                        [unsafe_self showStatusToast:message
                                               style:(deleted ? XeniaIOSStatusToastStyleSuccess
                                                              : XeniaIOSStatusToastStyleError)];
                      }]];
  UIViewController* presenter = [self topPresentedControllerForModalPresentation] ?: self;
  [presenter presentViewController:confirm animated:YES completion:nil];
}

- (void)presentGameTouchLayoutSheetForIndex:(size_t)game_index {
  if (game_index >= discovered_games_.size()) {
    return;
  }

  const IOSDiscoveredGame& game = discovered_games_[game_index];
  if (!game.title_id) {
    XEPresentOKAlert(self,
                     NSLocalizedString(@"Unavailable", @"Alert title: item cannot be configured"),
                     NSLocalizedString(@"This item does not expose a title ID, so a title-specific "
                                       @"touch layout cannot be saved.",
                                       @"Alert message: touch layout needs a title ID"));
    return;
  }

  NSString* game_title =
      game.title.empty() ? ToNSString(game.path.stem().string()) : ToNSString(game.title);
  XeniaIOSTouchLayoutEditorViewController* editor_controller =
      [[XeniaIOSTouchLayoutEditorViewController alloc] initWithTitleID:game.title_id
                                                                 title:game_title];
  XeniaLandscapeNavigationController* navigation_controller =
      [[XeniaLandscapeNavigationController alloc] initWithRootViewController:editor_controller];
  navigation_controller.landscapeOnly = YES;
  navigation_controller.modalPresentationStyle = UIModalPresentationFullScreen;
  navigation_controller.navigationBarHidden = YES;
  [[self topPresentedControllerForModalPresentation] presentViewController:navigation_controller animated:YES completion:nil];
  [navigation_controller release];
  [editor_controller release];
}

- (void)presentCompatibilitySheetForIndex:(size_t)game_index {
  if (game_index >= discovered_games_.size()) {
    return;
  }

  const IOSDiscoveredGame& game = discovered_games_[game_index];
  if (!game.title_id) {
    XEPresentOKAlert(
        self, NSLocalizedString(@"Unavailable", @"Alert title: item cannot be configured"),
        NSLocalizedString(
            @"This item does not expose a title ID, so compatibility details cannot be loaded.",
            @"Alert message: compatibility details need a title ID"));
    return;
  }

  NSDictionary* compat_data = [compat_data_ objectForKey:XEFormatTitleIDHexUpper(game.title_id)];
  NSString* game_title =
      game.title.empty() ? ToNSString(game.path.stem().string()) : ToNSString(game.title);
  XeniaGameCompatibilityViewController* compatibility_controller =
      [[XeniaGameCompatibilityViewController alloc] initWithTitleID:game.title_id
                                                              title:game_title
                                                         compatData:compat_data];
  XeniaLandscapeNavigationController* navigation_controller =
      [[XeniaLandscapeNavigationController alloc]
          initWithRootViewController:compatibility_controller];
  navigation_controller.view.backgroundColor = [XeniaTheme bgPrimary];
  [self presentGameScreen:navigation_controller preferredSize:CGSizeMake(620.0, 720.0)];
  [navigation_controller release];
  [compatibility_controller release];
}

- (void)presentManageContentSheetForIndex:(size_t)game_index {
  if (game_index >= discovered_games_.size()) {
    return;
  }

  const IOSDiscoveredGame& game = discovered_games_[game_index];
  if (!game.title_id) {
    XEPresentOKAlert(
        self, NSLocalizedString(@"Unavailable", @"Alert title: item cannot be configured"),
        NSLocalizedString(
            @"This item does not expose a title ID, so installed content cannot be managed.",
            @"Alert message: installed content needs a title ID"));
    return;
  }

  // Warm up profile/content services now so installing a title update from this
  // sheet does not fail its first attempt while the emulator is still coming up.
  if (self.appContext) {
    self.appContext->PrepareProfileServices();
  }

  XeniaGameContentViewController* content_controller = [[XeniaGameContentViewController alloc]
      initWithTitleID:game.content_title_id()
                title:(game.title.empty() ? ToNSString(game.path.stem().string())
                                          : ToNSString(game.title))host:self];
  XeniaLandscapeNavigationController* navigation_controller =
      [[XeniaLandscapeNavigationController alloc] initWithRootViewController:content_controller];
  content_controller.mediaID = game.media_id;
  [self presentGameScreen:navigation_controller preferredSize:CGSizeMake(600.0, 680.0)];
  [navigation_controller release];
  [content_controller release];
}

- (void)presentDiscSelectionSheetForIndex:(size_t)game_index {
  if (game_index >= discovered_games_.size()) {
    return;
  }

  const IOSDiscoveredGame& game = discovered_games_[game_index];
  if (game.discs.size() <= 1) {
    [self launchGameAtPath:game.path displayName:ToNSString(game.title)];
    return;
  }

  NSString* game_title =
      game.title.empty() ? ToNSString(game.path.stem().string()) : ToNSString(game.title);
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  XeniaGameDiscViewController* disc_controller = [[XeniaGameDiscViewController alloc]
         initWithTitle:game_title
                 discs:game.discs
      selectionHandler:^(NSString* path, NSString* label) {
        if (!path.length) {
          return;
        }
        NSString* display_name =
            label.length
                ? [NSString
                      stringWithFormat:
                          NSLocalizedString(
                              @"%1$@ (%2$@)",
                              @"Disc picker title; %1$@ is the game title, %2$@ the disc label"),
                          game_title, label]
                : game_title;
        [unsafe_self launchGameAtPath:std::filesystem::path([path UTF8String])
                          displayName:display_name];
      }];
  XeniaLandscapeNavigationController* navigation_controller =
      [[XeniaLandscapeNavigationController alloc] initWithRootViewController:disc_controller];
  [self presentGameScreen:navigation_controller preferredSize:CGSizeMake(520.0, 560.0)];
  [navigation_controller release];
  [disc_controller release];
}

- (void)presentPatchesSheetForIndex:(size_t)game_index {
  if (game_index >= discovered_games_.size()) {
    return;
  }

  const IOSDiscoveredGame& game = discovered_games_[game_index];
  if (!game.title_id) {
    XEPresentOKAlert(
        self, NSLocalizedString(@"Unavailable", @"Alert title: item cannot be configured"),
        NSLocalizedString(@"This item does not expose a title ID, so patches cannot be loaded.",
                          @"Alert message: patches need a title ID"));
    return;
  }
  if (!self.appContext) {
    XEPresentOKAlert(
        self, NSLocalizedString(@"Unavailable", @"Alert title and message: patches unavailable"),
        NSLocalizedString(@"Patch management is unavailable.",
                          @"Alert title and message: patches unavailable"));
    return;
  }

  NSString* game_title =
      game.title.empty() ? ToNSString(game.path.stem().string()) : ToNSString(game.title);
  XeniaGamePatchesViewController* patches_controller =
      [[XeniaGamePatchesViewController alloc] initWithTitleID:game.title_id
                                                        title:game_title
                                                   appContext:self.appContext];
  patches_controller.copyPath = game.path.string();
  XeniaLandscapeNavigationController* navigation_controller =
      [[XeniaLandscapeNavigationController alloc] initWithRootViewController:patches_controller];
  [self presentGameScreen:navigation_controller preferredSize:CGSizeMake(600.0, 680.0)];
  [navigation_controller release];
  [patches_controller release];
}

- (void)viewDidLayoutSubviews {
  [super viewDidLayoutSubviews];
  CGSize collection_size = self.launcherOverlayView.gamesCollectionView.bounds.size;
  if (!CGSizeEqualToSize(collection_size, last_collection_layout_size_)) {
    last_collection_layout_size_ = collection_size;
    [self.launcherOverlayView.gamesCollectionView.collectionViewLayout invalidateLayout];
  }
  // Keep scrollable content above the home indicator. The collection view's
  // visual frame extends to the screen bottom (so the launcher background
  // doesn't leave a white bar there), but cells should stop scrolling at the
  // safe area to keep the bottom row clear of the home gesture zone.
  CGFloat home_inset = self.view.safeAreaInsets.bottom;
  UIEdgeInsets current = self.launcherOverlayView.gamesCollectionView.contentInset;
  if (current.bottom != home_inset) {
    current.bottom = home_inset;
    self.launcherOverlayView.gamesCollectionView.contentInset = current;
    UIEdgeInsets indicator = self.launcherOverlayView.gamesCollectionView.scrollIndicatorInsets;
    indicator.bottom = home_inset;
    self.launcherOverlayView.gamesCollectionView.scrollIndicatorInsets = indicator;
  }
  [self applyMetalViewLayout];
  if (!CGSizeEqualToSize(self.view.bounds.size, picture_view_size_)) {
    picture_view_size_ = self.view.bounds.size;
    picture_resized_at_ = CACurrentMediaTime();
  }
  // Notify the app context that the layout changed, so the window and
  // presenter can update for rotation, split-view, or safe-area changes.
  if (self.appContext) {
    self.appContext->NotifyLayoutChanged();
  }
}

- (void)refreshLauncherChromeForCurrentTraits {
  [self.launcherOverlayView refreshChromeForCurrentTraits];
  [self.controllerNavigationCoordinator refreshLauncherFocus];
}

- (void)traitCollectionDidChange:(UITraitCollection*)previousTraitCollection {
  [super traitCollectionDidChange:previousTraitCollection];
  if ([self.traitCollection
          hasDifferentColorAppearanceComparedToTraitCollection:previousTraitCollection]) {
    [self refreshLauncherChromeForCurrentTraits];
  }
}

// External touch-layout install URL safety limits. 64 KB is well over the
// largest official preset and still small enough to reject hostile TOML drops
// before they can spend meaningful CPU time in the parser.
static constexpr NSUInteger kXeniaIOSTouchLayoutMaxBytes = 64 * 1024;
static constexpr NSUInteger kXeniaIOSTouchLayoutURLMaxLength = 2048;

#pragma mark - Window scaling

- (XeniaIOSWindowScalingMode)currentWindowScalingMode {
  return XeniaIOSCurrentWindowScalingMode();
}

- (void)setCurrentWindowScalingMode:(XeniaIOSWindowScalingMode)mode {
  if (mode == XeniaIOSWindowScalingModeStretch && [self isPresentLetterboxEnabled]) {
    [self setPresentLetterboxEnabled:NO];
  }
  XeniaIOSSetCurrentWindowScalingMode(mode);
  [self.view setNeedsLayout];
  [self.view layoutIfNeeded];
}

- (BOOL)isGuestDisplayUncapped {
  if (!self.appContext) {
    return NO;
  }
  return !self.appContext->GetGuestDisplayRefreshCap();
}

- (void)setGuestDisplayUncapped:(BOOL)uncapped {
  if (!self.appContext) {
    return;
  }
  self.appContext->SetGuestDisplayRefreshCap(!uncapped);
}

- (BOOL)isPresentLetterboxEnabled {
  if (!self.appContext) {
    return cvars::present_letterbox;
  }
  return self.appContext->GetPresentLetterbox();
}

- (void)setPresentLetterboxEnabled:(BOOL)enabled {
  if (enabled && [self currentWindowScalingMode] == XeniaIOSWindowScalingModeStretch) {
    enabled = NO;
  }
  if (!self.appContext) {
    cvars::present_letterbox = enabled;
    return;
  }
  self.appContext->SetPresentLetterbox(enabled);
}

- (CGFloat)currentGuestDisplayAspectRatio {
  std::pair<uint32_t, uint32_t> aspect = {16, 9};
  if (self.appContext) {
    aspect = self.appContext->GetGuestDisplayAspectRatio();
  }
  if (!aspect.first || !aspect.second) {
    return 16.0 / 9.0;
  }
  const CGFloat aspect_ratio =
      static_cast<CGFloat>(aspect.first) / static_cast<CGFloat>(aspect.second);
  return std::isfinite(static_cast<double>(aspect_ratio)) && aspect_ratio > 0.0 ? aspect_ratio
                                                                                : 16.0 / 9.0;
}

// Upright, with no height chosen by the user: whether the built-in style of touch layout is in
// use, so that the picture stops above its controls. Not whether the controls show right now:
// the in-game menu hides them, and the picture must not change shape for that.
- (BOOL)uprightPictureKeepsAboveTouchControls {
  return !XeniaIOSUprightFillHeightChosen() && cvars::ios_touch_overlay &&
         ![self hasConnectedGameplayController] && self.touchControlsOverlay &&
         [(id<XeniaTouchUprightAreaProvider>)
                 self.touchControlsOverlay xeniaTouchUsesAnchoredPlacement];
}

- (void)applyMetalViewLayout {
  if (!self.metalView) {
    return;
  }
  upright_picture_above_touch_controls_ = [self uprightPictureKeepsAboveTouchControls];
  UIView* host = self.metalView.superview;
  const BOOL on_external_display = host && host != self.view;
  const CGRect parent = on_external_display ? host.bounds : self.view.bounds;
  if (CGRectIsEmpty(parent)) {
    return;
  }
  const CGFloat guest_aspect = [self currentGuestDisplayAspectRatio];
  const CGFloat parent_aspect = parent.size.width / MAX(parent.size.height, 1.0);
  const BOOL upright_device = !on_external_display && parent.size.height >= parent.size.width;
  if (self.appContext) {
    // Screen-fill patches fit the game to this area, unless the user chose the game's own
    // 16:9 picture for this way of holding the device. Upright, to the height the user chose.
    const BOOL fill =
        on_external_display || XeniaIOSScreenFillEnabled(parent.size.height >= parent.size.width);
    CGFloat fill_aspect = parent_aspect;
    if (upright_device) {
      // Until the user drags the picture to a height of their own: down to the touch controls
      // while they are in use and the screen has room for a 16:9 picture above them, so the
      // picture is as big as it can be with nothing over it; the whole screen otherwise.
      CGFloat height = XeniaIOSUprightFillHeight();
      if (upright_picture_above_touch_controls_) {
        const CGFloat above =
            xe::ui::TouchUprightPictureHeightAboveControls(parent, self.view.safeAreaInsets);
        if (above >= parent.size.width * 9.0 / 16.0) {
          height = XeniaIOSUprightFillHeightForPictureHeight(parent.size, above);
        }
      }
      fill_aspect = XeniaIOSUprightFillAspect(parent.size, height);
    }
    self.appContext->NotifyDisplayAspect(fill ? double(fill_aspect) : 16.0 / 9.0);
  }
  // The Display tile shows the choice for the way the device is held now.
  [self refreshInGameDisplayMenu];
  XeniaIOSWindowScalingMode mode = [self currentWindowScalingMode];
  // The picture keeps its shape, whatever the Scaling choice, where stretching or cropping it
  // to the screen has no use: on an upright screen, where a 16:9 picture would be stretched to
  // two and a half times its height or cropped to a strip, and for a game that fills the
  // screen by itself, whose Fill / 16:9 switch decides.
  if (upright_device || (self.appContext && self.appContext->IsScreenFillAvailable())) {
    mode = XeniaIOSWindowScalingModeFit;
  }
  if (mode == XeniaIOSWindowScalingModeStretch && [self isPresentLetterboxEnabled]) {
    [self setPresentLetterboxEnabled:NO];
  }
  self.metalView.xeniaDrawableAspectRatio =
      mode == XeniaIOSWindowScalingModeStretch ? parent_aspect : guest_aspect;
  // Upright, a picture that does not fill the screen sits at the top, under the status area:
  // the built-in touch layouts keep their upright controls in the lower half. The user's own
  // placement of the picture wins. For the device screen only.
  if (!on_external_display && mode == XeniaIOSWindowScalingModeFit &&
      parent.size.height >= parent.size.width) {
    const CGRect centred = XeniaIOSMetalViewFrameForParent(parent, guest_aspect, mode, CGPointZero);
    const CGFloat slack_y = parent.size.height - centred.size.height;
    CGPoint default_offset = CGPointZero;
    if (slack_y > 1.0) {
      default_offset.y = -1.0 + 2.0 * self.view.safeAreaInsets.top / slack_y;
    }
    XeniaIOSSetDefaultPortraitWindowOffset(default_offset);
  }
  CGRect frame = XeniaIOSMetalViewFrameForParent(
      parent, guest_aspect, mode,
      on_external_display ? CGPointZero : XeniaIOSCurrentPortraitWindowOffset());

  if (!CGRectEqualToRect(self.metalView.frame, frame)) {
    self.metalView.frame = frame;
  }
  // The built-in touch layouts keep their upright controls below the picture.
  if (self.touchControlsOverlay) {
    self.touchControlsOverlay.pictureFrame =
        on_external_display ? CGRectZero
                            : [self.touchControlsOverlay convertRect:frame fromView:self.view];
    [self.touchControlsOverlay layoutIfNeeded];
  }
  // The frame rate counter, clear of the touch controls where they now are.
  [self.frameRateCounter setNeedsPlacement];
  [self.windowPositionOverlay setNeedsLayout];
  // On an external display, and in a Mac window of any size, draw at the pixel
  // height shown (720 to 2160 rows) rather than the 720-row default, so the
  // picture isn't upscaled.
  CGFloat drawable_height = 0.0;
  const CGFloat visible_height = MIN(frame.size.height, parent.size.height);
  if (on_external_display) {
    UIScreen* screen = host.window.windowScene.screen;
    const CGFloat scale = screen ? screen.nativeScale : 1.0;
    drawable_height = MIN(MAX(std::round(visible_height * scale), 720.0), 2160.0);
  } else if (xe::ui::metal::MetalPresenter::IsMetalFXOn()) {
    // The picture's place in the screen's own pixels, for MetalFX to enlarge to.
    UIScreen* screen = self.view.window.windowScene.screen;
    drawable_height = MIN(
        MAX(std::round(frame.size.height * (screen ? screen.nativeScale : 1.0)), 720.0), 2160.0);
  } else if (guest_aspect < 16.0 / 9.0 && self.appContext && self.appContext->IsGuestFrameLarge()) {
    // A 1080p-class view (1920 wide, or what the screen has) for a patch that draws more
    // pixels than the 720-row default can show. Wider shapes keep 640 to 720 rows.
    drawable_height = 1080.0;
  }
  else if (xe_host_is_mac()) {
    // A Mac window's points are Mac points (the Mac idiom).
    const CGFloat scale = self.view.traitCollection.displayScale;
    drawable_height = MIN(MAX(std::round(visible_height * MAX(scale, 1.0)), 720.0), 2160.0);
  }
  self.metalView.xeniaDrawableHeight = drawable_height;
}

#pragma mark - External display

- (void)createExternalDisplayStatusView {
  UIView* status = [[[UIView alloc] initWithFrame:self.view.bounds] autorelease];
  status.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
  status.backgroundColor = [UIColor systemGroupedBackgroundColor];
  // Taps go through to the in-game menu recognizer on self.view.
  status.userInteractionEnabled = NO;
  status.hidden = YES;

  UIImageSymbolConfiguration* symbol_config =
      [UIImageSymbolConfiguration configurationWithPointSize:56.0
                                                      weight:UIImageSymbolWeightRegular];
  UIImageView* icon =
      [[[UIImageView alloc] initWithImage:[UIImage systemImageNamed:@"tv"
                                                  withConfiguration:symbol_config]] autorelease];
  icon.tintColor = [UIColor secondaryLabelColor];
  icon.contentMode = UIViewContentModeScaleAspectFit;

  UILabel* title = [[[UILabel alloc] initWithFrame:CGRectZero] autorelease];
  title.text = NSLocalizedString(@"Playing on External Display",
                                 @"Device screen while the game is shown on a TV or monitor");
  title.font = [UIFont preferredFontForTextStyle:UIFontTextStyleTitle3];
  title.adjustsFontForContentSizeCategory = YES;
  title.textColor = [UIColor labelColor];
  title.textAlignment = NSTextAlignmentCenter;
  title.numberOfLines = 0;

  UILabel* hint = [[[UILabel alloc] initWithFrame:CGRectZero] autorelease];
  hint.text = NSLocalizedString(@"Tap anywhere to open the menu.",
                                @"Device screen hint while the game is on an external display "
                                @"and a controller is connected");
  hint.font = xe_text_style_font(UIFontTextStyleSubheadline);
  hint.adjustsFontForContentSizeCategory = YES;
  hint.textColor = [UIColor secondaryLabelColor];
  hint.textAlignment = NSTextAlignmentCenter;
  hint.numberOfLines = 0;

  UIStackView* stack =
      [[[UIStackView alloc] initWithArrangedSubviews:@[ icon, title, hint ]] autorelease];
  stack.axis = UILayoutConstraintAxisVertical;
  stack.alignment = UIStackViewAlignmentCenter;
  stack.spacing = 12.0;
  stack.translatesAutoresizingMaskIntoConstraints = NO;
  [status addSubview:stack];
  [NSLayoutConstraint activateConstraints:@[
    [stack.centerXAnchor constraintEqualToAnchor:status.centerXAnchor],
    [stack.centerYAnchor constraintEqualToAnchor:status.centerYAnchor],
    [stack.leadingAnchor
        constraintGreaterThanOrEqualToAnchor:status.layoutMarginsGuide.leadingAnchor],
    [stack.trailingAnchor
        constraintLessThanOrEqualToAnchor:status.layoutMarginsGuide.trailingAnchor],
  ]];

  [self.view insertSubview:status belowSubview:self.shaderCompileIndicator];
  external_display_status_view_ = status;
  external_display_status_hint_ = hint;
}

- (void)updateExternalDisplayStatusView {
  if (!external_display_status_view_ || external_display_status_view_.hidden) {
    return;
  }
  // With a controller the touch controls are hidden and the device screen is
  // only for the menu, so dim it.
  const BOOL controller = [self hasConnectedGameplayController];
  external_display_status_hint_.hidden = !controller;
  external_display_status_view_.backgroundColor =
      controller ? [UIColor blackColor] : [UIColor systemGroupedBackgroundColor];
  for (UIView* subview in external_display_status_view_.subviews) {
    subview.alpha = controller ? 0.45 : 1.0;
  }
  if (controller) {
    external_display_status_view_.overrideUserInterfaceStyle = UIUserInterfaceStyleDark;
  } else {
    external_display_status_view_.overrideUserInterfaceStyle = UIUserInterfaceStyleUnspecified;
  }
}

// Puts the game on the external display while one is connected and a game is
// running, and back on the device otherwise (including when the display goes
// away mid-game). The Metal layer and its presenter stay connected throughout;
// the next layout pass resizes the drawable and the display link follows the
// view's screen.
- (void)updateExternalDisplayPresentation {
  if (!self.isViewLoaded || !self.metalView) {
    return;
  }
  UIView* external_host = self.gameRunning ? XeniaExternalDisplayHostView() : nil;
  // With Stage Manager the app's own window may already be on the external
  // screen, with no separate external display scene; then nothing moves.
  if (external_host &&
      external_host.window.windowScene.screen == self.view.window.windowScene.screen) {
    external_host = nil;
  }
  UIView* target = external_host ? external_host : self.view;
  if (self.metalView.superview != target) {
    if (external_host) {
      [external_host addSubview:self.metalView];
      XELOGI("iOS: showing the game on the external display");
    } else {
      // Back to its place under the status view, compile indicator and touch controls.
      [self.view insertSubview:self.metalView belowSubview:external_display_status_view_];
      XELOGI("iOS: showing the game on the device screen");
    }
    UIScreen* screen = target.window.windowScene.screen;
    self.metalView.contentScaleFactor = screen ? screen.scale : 1.0;
  }
  XeniaExternalDisplaySetHostingGame(external_host != nil);
  if (external_display_status_view_) {
    external_display_status_view_.hidden = external_host == nil;
    [self updateExternalDisplayStatusView];
  }
  [self applyMetalViewLayout];
  if (self.appContext) {
    self.appContext->NotifyLayoutChanged();
  }
}

// Traces the next frame into GPU Lab's folder, then says where it is.
- (void)captureFrameTrace {
  if (!self.appContext) {
    return;
  }
  [self hideInGameMenuOverlay];
  NSString* directory =
      [NSString stringWithUTF8String:self.appContext->CaptureFrameTrace().c_str()];
  if (!directory.length) {
    return;
  }
  NSDate* started = [NSDate date];
  __block unsigned long long last_size = 0;
  __block int polls = 0;
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  // The trace is written as the next frame plays and closed at its end: done when its size holds.
  [NSTimer
      scheduledTimerWithTimeInterval:0.5
                             repeats:YES
                               block:^(NSTimer* timer) {
                                 NSURL* trace = nil;
                                 NSFileManager* files = [NSFileManager defaultManager];
                                 for (NSString* name in [files contentsOfDirectoryAtPath:directory
                                                                                   error:nil]) {
                                   if (![name.pathExtension isEqualToString:@"xtr"]) {
                                     continue;
                                   }
                                   NSString* path = [directory stringByAppendingPathComponent:name];
                                   NSDictionary* attributes = [files attributesOfItemAtPath:path
                                                                                      error:nil];
                                   if ([attributes.fileModificationDate compare:started] !=
                                       NSOrderedAscending) {
                                     trace = [NSURL fileURLWithPath:path];
                                     unsigned long long size = attributes.fileSize;
                                     if (!size || size != last_size) {
                                       last_size = size;
                                       trace = nil;
                                     }
                                     break;
                                   }
                                 }
                                 if (trace) {
                                   [timer invalidate];
                                   [unsafe_self frameTraceCaptured:trace];
                                 } else if (++polls > 120) {
                                   [timer invalidate];
                                 }
                               }];
}

- (void)frameTraceCaptured:(NSURL* __unused)trace {
  UIAlertController* alert = [UIAlertController
      alertControllerWithTitle:@"Frame Captured"
                       message:@"It's in the GPU Lab: replay it there once the "
                               @"game has stopped, or share it from its menu."
                preferredStyle:UIAlertControllerStyleAlert];
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  UIAlertAction* open = [UIAlertAction actionWithTitle:@"Open in GPU Lab"
                                                 style:UIAlertActionStyleDefault
                                               handler:^(__unused UIAlertAction* action) {
                                                 [unsafe_self openSettingsAtSection:
                                                                  XeniaSettingsInitialSectionGpuLab];
                                               }];
  [alert addAction:open];
  [alert addAction:[UIAlertAction actionWithTitle:@"OK"
                                            style:UIAlertActionStyleCancel
                                          handler:nil]];
  alert.preferredAction = open;
  [self presentViewController:alert animated:YES completion:nil];
}

#pragma mark - Window position drag mode (portrait, Fit only)

- (void)resetWindowPosition {
  XeniaIOSResetPortraitWindowOffset();
  XeniaIOSSetUprightFillHeight(1.0);
  [self.view setNeedsLayout];
  [self.view layoutIfNeeded];
}

- (void)enterWindowPositionMode {
  if (self.windowPositionOverlay) {
    return;
  }
  if (!self.gameRunning) {
    return;
  }
  [self hideInGameMenuOverlay];

  // Hide the touch overlay so its buttons don't compete for the pan gesture.
  // Will be restored on exit.
  if (self.touchControlsOverlay) {
    [self.touchControlsOverlay setGameplayOverlayVisible:NO animated:NO];
  }

  XeniaIOSWindowPositionOverlay* overlay =
      [[XeniaIOSWindowPositionOverlay alloc] initWithFrame:self.view.bounds];
  self.windowPositionOverlay = overlay;
  [overlay release];

  __unsafe_unretained XeniaViewController* unsafe_self = self;
  // A game that fills the screen by itself can be shown at any height between its 16:9
  // picture and the whole screen; it draws at exactly that shape.
  self.windowPositionOverlay.allowsResize =
      self.appContext && self.appContext->IsScreenFillAvailable() && [self isGameAreaPortrait];
  self.windowPositionOverlay.resizeHandler = ^(CGFloat picture_height) {
    XeniaIOSSetUprightFillHeight(
        XeniaIOSUprightFillHeightForPictureHeight(unsafe_self.view.bounds.size, picture_height));
    XeniaIOSSetScreenFillEnabled(YES, YES);
    [unsafe_self applyMetalViewLayout];
    [unsafe_self refreshInGameDisplayMenu];
  };
  [self.windowPositionOverlay beginInView:self.view
                                metalView:self.metalView
                               completion:^{
                                 unsafe_self.windowPositionOverlay = nil;
                                 [unsafe_self updateTouchControlsOverlayVisibilityAnimated:YES];
                               }];
}

- (void)exitWindowPositionMode {
  if (!self.windowPositionOverlay) {
    return;
  }
  [self.windowPositionOverlay endAnimated:NO];
}

- (void)openGameTapped:(UIButton*)sender {
  [self presentLibraryAddSheetFromView:sender ?: self.launcherOverlayView];
}

// The + menu: the ways to add games, each with a line on what it does, then converting the
// library when it has games that can be converted.
- (UIMenu*)libraryAddMenu {
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  UIAction* import_copy = [UIAction
      actionWithTitle:NSLocalizedString(@"Import Copy", @"Add menu: copies a game into the app")
                image:[UIImage systemImageNamed:@"doc.badge.plus"]
           identifier:nil
              handler:^(__unused UIAction* action) {
                XELOGI("iOS library action: Import Copy selected");
                [unsafe_self.documentImportCoordinator presentGameImportPicker];
              }];
  import_copy.subtitle =
      NSLocalizedString(@"Copies the game into XeniOS.", @"Add menu: subtitle of Import Copy");
  UIAction* link_folder = [UIAction
      actionWithTitle:xe_host_is_mac()
                          ? NSLocalizedString(@"Add Games…",
                                              @"Add menu: adds games and folders of games (Mac)")
                          : NSLocalizedString(@"Link Folder", @"Add menu: links a folder in place")
                image:[UIImage systemImageNamed:@"folder.badge.plus"]
           identifier:nil
              handler:^(__unused UIAction* action) {
                XELOGI("iOS library action: Link External Folder selected");
                [unsafe_self.documentImportCoordinator presentExternalLibraryFolderPicker];
              }];
  link_folder.subtitle = xe_host_is_mac()
                             ? NSLocalizedString(@"Plays them where they are, without copying.",
                                                 @"Add menu: subtitle of Add Games (Mac)")
                             : NSLocalizedString(@"Plays large games in place, without copying.",
                                                 @"Add menu: subtitle of Link Folder");
  UIAction* manage_folders =
      [UIAction actionWithTitle:xe_host_is_mac()
                                    ? NSLocalizedString(@"Manage Folders…",
                                                        @"Add menu: manages linked folders (Mac)")
                                    : NSLocalizedString(@"Manage Folders",
                                                        @"Add menu: manages linked folders")
                          image:[UIImage systemImageNamed:@"folder"]
                     identifier:nil
                        handler:^(__unused UIAction* action) {
                          [unsafe_self presentExternalFoldersSheet];
                        }];
  UIMenu* add_section =
      [UIMenu menuWithTitle:@""
                      image:nil
                 identifier:nil
                    options:UIMenuOptionsDisplayInline
                   children:xe_host_is_mac() ? @[ link_folder, manage_folders ]
                                             : @[ import_copy, link_folder, manage_folders ]];
  // Built each time the menu opens, so Convert shows only while some game can be converted.
  UIDeferredMenuElement* convert = [UIDeferredMenuElement
      elementWithUncachedProvider:^(void (^completion)(NSArray<UIMenuElement*>*)) {
        bool any_convertible = false;
        for (const auto& game : unsafe_self->discovered_games_) {
          if (xe_game_supports_zar_conversion(game)) {
            any_convertible = true;
            break;
          }
        }
        if (!any_convertible) {
          completion(@[]);
          return;
        }
        UIAction* convert_action = [UIAction
            actionWithTitle:NSLocalizedString(@"Convert Library to ZAR",
                                              @"Add menu: converts disc images to ZAR")
                      image:[UIImage systemImageNamed:@"opticaldisc"]
                 identifier:nil
                    handler:^(__unused UIAction* action) {
                      [unsafe_self.zarConversionCoordinator
                          presentBulkConversionOptionsForGames:unsafe_self->discovered_games_];
                    }];
        convert_action.subtitle = NSLocalizedString(@"Makes disc images smaller.",
                                                    @"Add menu: subtitle of Convert Library");
        completion(@[ [UIMenu menuWithTitle:@""
                                      image:nil
                                 identifier:nil
                                    options:UIMenuOptionsDisplayInline
                                   children:@[ convert_action ]] ]);
      }];
  return [UIMenu menuWithTitle:@"" children:@[ add_section, convert ]];
}

- (void)presentLibraryAddSheetFromView:(UIView*)sourceView {
  XELOGI("iOS library action: presenting Add to Library sheet games={}", discovered_games_.size());
  UIViewController* presenter = [self topPresentedControllerForModalPresentation] ?: self;
  UIAlertController* alert = [UIAlertController
      alertControllerWithTitle:NSLocalizedString(@"Add to Library",
                                                 @"Action sheet title: add games to the library")
                       message:nil
                preferredStyle:XEActionSheetStyle()];

  __unsafe_unretained XeniaViewController* unsafe_self = self;
  // A Mac plays games where they are.
  if (!xe_host_is_mac()) {
    [alert addAction:[UIAlertAction
                         actionWithTitle:NSLocalizedString(
                                             @"Import Copy",
                                             @"Action sheet button: copies a game into the app")
                                   style:UIAlertActionStyleDefault
                                 handler:^(__unused UIAlertAction* action) {
                                   XELOGI("iOS library action: Import Copy selected");
                                   [unsafe_self.documentImportCoordinator presentGameImportPicker];
                                 }]];
  }
  [alert
      addAction:[UIAlertAction actionWithTitle:xe_host_is_mac()
                                                   ? NSLocalizedString(
                                                         @"Add Games…",
                                                         @"Action sheet button: adds games and "
                                                         @"folders of games (Mac)")
                                                   : NSLocalizedString(
                                                         @"Link Folder",
                                                         @"Action sheet button: links a folder in "
                                                         @"place")
                                         style:UIAlertActionStyleDefault
                                       handler:^(__unused UIAlertAction* action) {
                                         XELOGI("iOS library action: Link External Folder "
                                                "selected");
                                         [unsafe_self.documentImportCoordinator
                                                 presentExternalLibraryFolderPicker];
                                       }]];
  [alert
      addAction:[UIAlertAction actionWithTitle:NSLocalizedString(
                                                   @"Manage Folders",
                                                   @"Action sheet button: manages linked folders")
                                         style:UIAlertActionStyleDefault
                                       handler:^(__unused UIAlertAction* action) {
                                         XELOGI("iOS library action: Manage External Folders "
                                                "selected");
                                         [unsafe_self presentExternalFoldersSheet];
                                       }]];
  [alert addAction:[UIAlertAction
                       actionWithTitle:NSLocalizedString(@"Cancel", @"Action sheet button: cancel")
                                 style:UIAlertActionStyleCancel
                               handler:nil]];

  UIPopoverPresentationController* popover = alert.popoverPresentationController;
  if (popover) {
    UIView* anchor = sourceView ?: presenter.view;
    popover.sourceView = anchor;
    popover.sourceRect = anchor ? anchor.bounds : CGRectZero;
    popover.permittedArrowDirections = UIPopoverArrowDirectionAny;
  }
  [presenter presentViewController:alert animated:YES completion:nil];
}

- (void)presentExternalFoldersSheet {
  XeniaIOSExternalFoldersViewController* folders_controller =
      [[XeniaIOSExternalFoldersViewController alloc] init];
  XeniaLandscapeNavigationController* navigation_controller =
      [[XeniaLandscapeNavigationController alloc] initWithRootViewController:folders_controller];
  XEConfigureDestinationPresentation(navigation_controller, self.view, CGSizeMake(600.0, 680.0),
                                     NO);
  UIViewController* presenter = [self topPresentedControllerForModalPresentation] ?: self;
  [presenter presentViewController:navigation_controller animated:YES completion:nil];
  [navigation_controller release];
  [folders_controller release];
}

- (BOOL)appendLinkedContentAccessesForTitleID:(uint32_t)title_id
                                     accesses:
                                         (NSMutableArray<XeniaIOSExternalLibraryAccess*>*)accesses
                                 errorMessage:(NSString**)errorMessage {
  if (errorMessage) {
    *errorMessage = nil;
  }
  if (!title_id) {
    return YES;
  }

  for (IOSInstalledContentEntry& entry : xe_list_linked_content(title_id)) {
    BOOL matched_external_location = NO;
    NSError* external_access_error = nil;
    std::filesystem::path resolved_relative_path;
    XeniaIOSExternalLibraryAccess* access = xe::ui::StartIOSExternalLibraryAccessForPath(
        entry.linked_source_path, &matched_external_location, &resolved_relative_path,
        &external_access_error);
    if (!matched_external_location || !access) {
      if (errorMessage) {
        *errorMessage = external_access_error.localizedDescription
                            ?: NSLocalizedString(@"Linked content external folder is unavailable.",
                                                 @"Error text: linked content cannot be reached");
      }
      return NO;
    }

    std::filesystem::path relative_path =
        entry.linked_relative_path.empty() ? resolved_relative_path : entry.linked_relative_path;
    NSString* access_root_path = access.url.path;
    if (!relative_path.empty() && access_root_path.length == 0) {
      if (errorMessage) {
        *errorMessage = NSLocalizedString(@"Linked content external folder path is unavailable.",
                                          @"Error text: linked content cannot be reached");
      }
      return NO;
    }
    std::filesystem::path current_source_path =
        relative_path.empty()
            ? entry.linked_source_path
            : std::filesystem::path(std::string([access_root_path UTF8String])) / relative_path;

    if (!xe::filesystem::PathExists(current_source_path) ||
        xe::filesystem::IsDirectory(current_source_path)) {
      if (errorMessage) {
        *errorMessage = NSLocalizedString(@"Linked content source file is no longer available.",
                                          @"Error text: linked content source is gone");
      }
      return NO;
    }

    if (current_source_path != entry.linked_source_path) {
      entry.linked_relative_path = relative_path;
      std::string refresh_error;
      if (!xe_refresh_linked_content_entry(entry, current_source_path, &refresh_error)) {
        if (errorMessage) {
          *errorMessage =
              ToNSString(refresh_error.empty() ? "Linked content refresh failed." : refresh_error);
        }
        return NO;
      }
    }

    if (accesses) {
      [accesses addObject:access];
    }
  }
  return YES;
}

- (void)retainExternalGameAccessForLaunch:(XeniaIOSExternalLibraryAccess*)access
                          replaceExisting:(BOOL)replaceExisting {
  NSArray<XeniaIOSExternalLibraryAccess*>* accesses = access ? @[ access ] : @[];
  [self retainExternalGameAccessesForLaunch:accesses replaceExisting:replaceExisting];
}

- (void)retainExternalGameAccessesForLaunch:(NSArray<XeniaIOSExternalLibraryAccess*>*)accesses
                            replaceExisting:(BOOL)replaceExisting {
  if (!active_external_game_accesses_) {
    active_external_game_accesses_ = [[NSMutableArray alloc] init];
  }
  if (replaceExisting) {
    [active_external_game_accesses_ removeAllObjects];
  }
  for (XeniaIOSExternalLibraryAccess* access in accesses) {
    if (access) {
      [active_external_game_accesses_ addObject:access];
    }
  }
}

- (void)clearActiveExternalGameAccesses {
  [active_external_game_accesses_ removeAllObjects];
}

- (void)openSettingsTapped:(UIButton*)sender {
  (void)sender;
  [self openSettingsAtSection:XeniaSettingsInitialSectionMain];
}

- (void)openSettingsAtSection:(XeniaSettingsInitialSection)section {
  [self presentSettingsDestinationWithInitialSection:section preventInteractiveDismissal:YES];
}

- (void)presentationControllerDidDismiss:(UIPresentationController*)presentationController {
  (void)presentationController;
  gameplay_modal_presentation_pending_ = NO;
  [self updateTouchControlsOverlayVisibilityAnimated:YES];
}

#pragma mark - Document import coordinator host

- (UIViewController*)documentImportCoordinatorPresenter {
  return [self topPresentedControllerForModalPresentation] ?: self;
}

- (BOOL)documentImportCoordinatorGameStopInProgress {
  return self.gameStopInProgress;
}

- (BOOL)documentImportCoordinatorGameRunning {
  return self.gameRunning;
}

- (BOOL)documentImportCoordinatorCanLaunchGame {
  return XeCanInterpret() || self.jitAcquired;
}

- (void)documentImportCoordinatorSetStatusText:(NSString*)text {
  if (text.length > 0) {
    [self showStatusToastForMessage:text];
  }
}

- (std::filesystem::path)documentImportCoordinatorImportGameAtURL:(NSURL*)sourceURL
                                                            error:(NSError**)error {
  return [self importGameIntoLibrary:sourceURL error:error];
}

- (void)documentImportCoordinatorRefreshImportedGames {
  [self refreshImportedGamesAsync];
}

- (void)documentImportCoordinatorRefreshImportedGamesWithCompletion:(void (^)(void))completion {
  [self refreshImportedGamesAsyncWithCompletion:completion];
}

- (void)documentImportCoordinatorRefreshImportedGamesWithScannedGamesCompletion:
    (void (^)(const std::vector<IOSDiscoveredGame>& games))completion {
  [self refreshImportedGamesAsyncWithScannedGamesCompletion:completion];
}

- (void)documentImportCoordinatorPromptForZarConversionAfterAddingPath:
            (const std::filesystem::path&)path
                                                          scannedGames:
                                                              (const std::vector<
                                                                  IOSDiscoveredGame>&)games
                                                       externalLibrary:(BOOL)externalLibrary
                                                            completion:
                                                                (void (^)(BOOL conversionChosen))
                                                                    completion {
  [self.zarConversionCoordinator presentPostImportConversionPromptForGames:games
                                                                 addedPath:path
                                                           externalLibrary:externalLibrary
                                                                completion:completion];
}

- (void)documentImportCoordinatorLaunchGameAtPath:(const std::filesystem::path&)gamePath
                                      displayName:(NSString*)displayName {
  [self launchGameAtPath:gamePath displayName:displayName];
}

- (BOOL)documentImportCoordinatorCanInstallTitleUpdates {
  return self.appContext != nullptr;
}

- (BOOL)documentImportCoordinatorInstallTitleUpdateAtPath:(const std::filesystem::path&)path
                                                   status:(std::string*)statusOut
                                           notTitleUpdate:(bool*)notTitleUpdateOut {
  if (!self.appContext) {
    if (statusOut) {
      *statusOut = "Title update installation is unavailable.";
    }
    if (notTitleUpdateOut) {
      *notTitleUpdateOut = false;
    }
    return NO;
  }
  if (!self.appContext->InstallTitleUpdate(path.string(), statusOut, notTitleUpdateOut)) {
    return NO;
  }
  // Its description and thumbnail, for Updates & Add-ons.
  xe_save_title_update_metadata(path);
  return YES;
}

- (void)documentImportCoordinatorPresentAlertWithTitle:(NSString*)title message:(NSString*)message {
  XEPresentOKAlert([self topPresentedControllerForModalPresentation] ?: self, title, message);
}

- (void)documentImportCoordinatorImportTouchLayoutAtURL:(NSURL*)url {
  [self.touchLayoutCoordinator importLayoutAtURL:url];
}

- (void)documentImportCoordinatorTouchLayoutImportCancelled {
  if (gameplay_modal_presentation_pending_) {
    gameplay_modal_presentation_pending_ = NO;
    [self updateTouchControlsOverlayVisibilityAnimated:YES];
  }
}

#pragma mark - ZAR conversion coordinator host

- (UIViewController*)zarConversionCoordinatorPresenter {
  return [self topPresentedControllerForModalPresentation] ?: self;
}

- (void)zarConversionCoordinatorShowStatusToast:(NSString*)message
                                          style:(XeniaIOSStatusToastStyle)style {
  [self showStatusToast:message style:style];
}

- (void)zarConversionCoordinatorRefreshImportedGames {
  [self refreshImportedGamesAsync];
}

- (void)zarConversionCoordinatorRefreshImportedGamesWithCompletion:(void (^)(void))completion {
  [self refreshImportedGamesAsyncWithCompletion:completion];
}

#pragma mark - Status bar / home indicator

- (BOOL)prefersStatusBarHidden {
  // The library shows the time and battery like any app; a game gets the whole screen.
  return self.gameRunning;
}

- (UIStatusBarStyle)preferredStatusBarStyle {
  // Light over the hero art; over the library's own background it follows the appearance.
  XeniaIOSLauncherOverlayView* launcher = self.launcherOverlayView;
  return !launcher || launcher.hidden || launcher.headerOverArt ? UIStatusBarStyleLightContent
                                                                : UIStatusBarStyleDefault;
}

- (UIInterfaceOrientationMask)supportedInterfaceOrientations {
  // Always permit portrait and landscape, including during gameplay.
  // The previous gameplay-only landscape lock conflicted with the window
  // scaling modes; the portrait drag-to-position UX is meaningless if the user
  // can never rotate the device to portrait after launching a game.
  return UIInterfaceOrientationMaskAll;
}

- (UIInterfaceOrientation)preferredInterfaceOrientationForPresentation {
  return xe_current_interface_orientation(self.view);
}

- (BOOL)shouldAutorotate {
  return YES;
}

// Only a running game defers the system edge gestures and hides the home indicator,
// so the launcher's home swipe works on the first try.
- (BOOL)prefersHomeIndicatorAutoHidden {
  return self.gameRunning;
}

- (UIRectEdge)preferredScreenEdgesDeferringSystemGestures {
  return self.gameRunning ? UIRectEdgeAll : UIRectEdgeNone;
}

- (void)setGameRunning:(BOOL)gameRunning {
  if (_gameRunning == gameRunning) {
    return;
  }
  _gameRunning = gameRunning;
  if (!gameRunning && emulation_paused_by_user_) {
    [self setEmulationPausedByUser:NO];
  }
  self.shaderCompileIndicator.active = gameRunning;
  [self setPictureWatchRunning:gameRunning];
  self.launchStatusView.active = gameRunning;
  if (gameRunning) {
    xe_ios_resource_pressure_game_started();
    [self stopFillingLibraryNames];
  }
  [self setNeedsUpdateOfHomeIndicatorAutoHidden];
  [self setNeedsUpdateOfScreenEdgesDeferringSystemGestures];
  [self setNeedsStatusBarAppearanceUpdate];
  [self updateExternalDisplayPresentation];
  XeniaMainWindowSetGameRunning(self, gameRunning);
}

#pragma mark - Public API

- (void)leaveGame {
  if (touch_layout_edit_mode_active_) {
    [self saveTouchLayoutModelForTitleID:active_game_title_id_];
    [self setTouchLayoutEditModeActive:NO animated:NO];
  }
  [self saveTouchLayoutModelForTitleID:active_game_title_id_];
  active_game_title_id_ = 0;
  xe_ios_system_link_set_playing(active_game_title_id_);
  active_touch_layout_local_id_.clear();
  gameplay_modal_presentation_pending_ = NO;
  [self clearActiveExternalGameAccesses];
  self.gameRunning = NO;
  if (self.gameStopInProgress) {
    [self dismissStatusToast];  // The "Stopping game..." state is over.
  }
  self.gameStopInProgress = NO;
  // A sheet or alert left up by the game that ended: the "Game Isn't Responding" alert, or the
  // achievements sheet a guest thread is still waiting on (its dismissal reports completion).
  // The launch-failure alert is presented after this runs. Guest prompts are answered before
  // anything is dismissed, so no thread is left waiting on one.
  XeniaCancelGuestAlerts(self);
  if (self.presentedViewController) {
    [self dismissViewControllerAnimated:NO completion:nil];
  }
  [self hideInGameMenuOverlay];
}

- (void)showLauncherOverlay {
  [self leaveGame];
  self.launcherOverlayView.hidden = NO;
  [self refreshSignedInProfileUI];
  [self updateJITStatusIndicator];
  [self updateJITAvailabilityUI];
  [self updateMemoryEntitlementStatusUI];
  [self refreshImportedGamesAsync];
  [self.controllerNavigationCoordinator refreshLauncherFocus];
  xe_request_current_orientation(self);
  [UIView animateWithDuration:0.3
                   animations:^{
                     self.launcherOverlayView.alpha = 1.0;
                   }];
  [self updateTouchControlsOverlayVisibilityAnimated:YES];
}

- (void)presentGameLaunchFailureAlertWithMessage:(NSString*)message {
  if (!xe::cpu::backend::IOSJitMemory::MappingRefused() && [self noteJITTurnedOff]) {
    // The setup failed because the JIT tool detached; say how to fix that instead.
    [self presentJITTurnedOffAlertForLaunchPath:std::filesystem::path() displayName:nil];
    return;
  }
  UIAlertController* alert = [UIAlertController
      alertControllerWithTitle:NSLocalizedString(@"Couldn't Start Game",
                                                 @"Alert title: the game failed to start")
                       message:message
                preferredStyle:UIAlertControllerStyleAlert];
  [alert addAction:[UIAlertAction
                       actionWithTitle:NSLocalizedString(@"Share Log",
                                                         @"Alert button: shares the log file")
                                 style:UIAlertActionStyleDefault
                               handler:^(__unused UIAlertAction* action) {
                                 xe_ios_present_log_share(self, nil, NO);
                               }]];
  [alert addAction:[UIAlertAction actionWithTitle:NSLocalizedString(@"OK", @"Alert button: dismiss")
                                            style:UIAlertActionStyleCancel
                                          handler:nil]];
  UIViewController* presenter = [self topPresentedControllerForModalPresentation] ?: self;
  [presenter presentViewController:alert animated:YES completion:nil];
}

- (void)presentGameStopStuckAlert {
  UIAlertController* alert = [UIAlertController
      alertControllerWithTitle:NSLocalizedString(@"Game Isn't Responding",
                                                 @"Alert title: the game is not stopping")
                       message:xe_host_is_mac()
                                   ? NSLocalizedString(
                                         @"The game is taking too long to stop. You can wait a "
                                         @"little longer, or quit XeniOS and open it again.",
                                         @"Alert message: the game is not stopping (Mac)")
                                   : NSLocalizedString(
                                         @"The game is taking too long to stop. You can wait a "
                                         @"little longer, or force-quit XeniOS from the app "
                                         @"switcher and open it again.",
                                         @"Alert message: the game is not stopping")
                preferredStyle:UIAlertControllerStyleAlert];
  [alert addAction:[UIAlertAction
                       actionWithTitle:NSLocalizedString(@"Share Log",
                                                         @"Alert button: shares the log file")
                                 style:UIAlertActionStyleDefault
                               handler:^(__unused UIAlertAction* action) {
                                 xe_ios_present_log_share(self, nil, NO);
                               }]];
  [alert addAction:[UIAlertAction
                       actionWithTitle:NSLocalizedString(
                                           @"Keep Waiting",
                                           @"Alert button: keep waiting for the game to stop")
                                 style:UIAlertActionStyleCancel
                               handler:nil]];
  UIViewController* presenter = [self topPresentedControllerForModalPresentation] ?: self;
  [presenter presentViewController:alert animated:YES completion:nil];
}

- (void)presentGuestCrashAlertWithReport:(NSString*)report {
  if (!self.gameRunning || self.gameStopInProgress) {
    return;
  }
  // One notice for the game, however many of its threads go down with it.
  UIViewController* presenter = [self topPresentedControllerForModalPresentation] ?: self;
  if ([presenter.view.accessibilityIdentifier isEqualToString:@"xe.guestCrash"]) {
    return;
  }
  // The report's first line says what happened and where.
  NSString* summary = [report componentsSeparatedByString:@"\n"].firstObject ?: @"";
  UIAlertController* alert = [UIAlertController
      alertControllerWithTitle:NSLocalizedString(@"The Game Crashed",
                                                 @"Alert title: a guest thread crashed")
                       message:[NSString stringWithFormat:@"%@\n\n%@", summary,
                                                          NSLocalizedString(
                                                              @"It can't go on. Copy the crash "
                                                              @"report to include it in a bug "
                                                              @"report.",
                                                              @"Alert message: a guest thread "
                                                              @"crashed")]
                preferredStyle:UIAlertControllerStyleAlert];
  alert.view.accessibilityIdentifier = @"xe.guestCrash";
  UIAlertAction* stop = [UIAlertAction
      actionWithTitle:NSLocalizedString(@"Stop Game", @"Alert button: stops the crashed game")
                style:UIAlertActionStyleDefault
              handler:^(__unused UIAlertAction* action) {
                [self exitGameTapped:nil];
              }];
  NSString* copied = [[report copy] autorelease];
  UIAlertAction* copy = [UIAlertAction
                       actionWithTitle:NSLocalizedString(
                                           @"Copy Report and Stop",
                                           @"Alert button: copies the crash report, stops the game")
                                 style:UIAlertActionStyleDefault
                               handler:^(__unused UIAlertAction* action) {
                                 UIPasteboard.generalPasteboard.string = copied;
                                 [self exitGameTapped:nil];
                               }];
  [alert addAction:copy];
  [alert addAction:stop];
  [alert addAction:[UIAlertAction
                       actionWithTitle:NSLocalizedString(
                                           @"Keep Open",
                                           @"Alert button: leaves the crashed game on screen")
                                 style:UIAlertActionStyleCancel
                               handler:nil]];
  alert.preferredAction = copy;
  [presenter presentViewController:alert animated:YES completion:nil];
}

- (void)dealloc {
  [self setPictureWatchRunning:NO];
  [self.jitPollTimer invalidate];
  [self.frameRateCounter stop];
  [_builtInJITStatusText release];
  [self.controllerNavigationCoordinator invalidate];
  [[NSNotificationCenter defaultCenter] removeObserver:self];
  [compat_data_ release];
  [in_place_actions_controller_ release];
  [mac_inspector_controller_ release];
  [mac_inspector_pending_ release];
  [mac_inspector_game_ release];
  [launcher_icon_cache_ release];
  [launcher_snapshot_signature_ release];
  [_controllerNavigationCoordinator release];
  [_documentImportCoordinator release];
  [_mainKeyboard release];
  [_zarConversionCoordinator release];
  [_touchLayoutCoordinator release];
  [_windowPositionOverlay release];
  [_touchControlsOverlay release];
  [_shaderCompileIndicator release];
  [_frameRateCounter release];
  [_launchStatusView release];
  [_achievementNotificationPresenter release];
  [_statusToastPresenter release];
  [active_external_game_accesses_ release];
  [external_display_accessory_registration_ release];
  [launched_accesses_ release];
  [pending_url_confirmation_ release];
  [_metalView release];
  [super dealloc];
}

#pragma mark - Touch overlay state

- (xe::hid::touch::IOSTouchRuntimeModel*)touchRuntimeModel {
  return touch_runtime_model_.get();
}

- (uint32_t)knownTitleIDForGamePath:(const std::filesystem::path&)game_path {
  for (const IOSDiscoveredGame& game : discovered_games_) {
    if (game.path == game_path && game.title_id) {
      return game.title_id;
    }
    for (const auto& disc : game.discs) {
      if (disc.path == game_path && game.title_id) {
        return game.title_id;
      }
    }
  }
  return 0;
}

// Whether the library lists the game at |game_path| as an original Xbox game.
- (BOOL)isKnownOriginalXboxGamePath:(const std::filesystem::path&)game_path {
  for (const IOSDiscoveredGame& game : discovered_games_) {
    if (game.original_xbox) {
      if (game.path == game_path) {
        return YES;
      }
      for (const auto& disc : game.discs) {
        if (disc.path == game_path) {
          return YES;
        }
      }
    }
  }
  return NO;
}

// Original Xbox games need the Xbox 360's Xbox emulator, which XeniOS doesn't include: the
// System Software page installs it.
- (void)presentMissingXboxEmulatorAlert {
  UIAlertController* alert = [UIAlertController
      alertControllerWithTitle:NSLocalizedString(@"Xbox Emulator Needed",
                                                 @"Alert title: original Xbox games need the "
                                                 @"Xbox 360's Xbox emulator")
                       message:NSLocalizedString(
                                   @"Original Xbox games need the Xbox 360's Xbox emulator. XeniOS "
                                   @"doesn't include it. Install it from Files in System "
                                   @"Software.",
                                   @"Alert message: original Xbox games need the Xbox emulator")
                preferredStyle:UIAlertControllerStyleAlert];
  [alert addAction:[UIAlertAction actionWithTitle:NSLocalizedString(@"Cancel", @"Alert button: cancel")
                                            style:UIAlertActionStyleCancel
                                          handler:nil]];
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  [alert addAction:[UIAlertAction
                       actionWithTitle:NSLocalizedString(@"Open System Software",
                                                         @"Alert button: opens the System "
                                                         @"Software page")
                                 style:UIAlertActionStyleDefault
                               handler:^(UIAlertAction* __unused action) {
                                 [unsafe_self openSystemSoftwareAtOriginalXboxGames];
                               }]];
  UIViewController* presenter = [self topPresentedControllerForModalPresentation] ?: self;
  [presenter presentViewController:alert animated:YES completion:nil];
}

- (uint32_t)titleIDForGamePath:(const std::filesystem::path&)game_path {
  if (const uint32_t title_id = [self knownTitleIDForGamePath:game_path]) {
    return title_id;
  }
  IOSDiscoveredGame discovered_game;
  if (BuildDiscoveredGameFromPath(game_path, &discovered_game)) {
    return discovered_game.title_id;
  }
  return 0;
}

- (BOOL)hasConnectedGameplayController {
  for (GCController* controller in GCController.controllers) {
    if (controller.extendedGamepad || controller.microGamepad) {
      return YES;
    }
  }
  return NO;
}

- (BOOL)shouldBlockGameplayInput {
  return self.gameRunning &&
         (touch_layout_edit_mode_active_ || gameplay_modal_presentation_pending_ ||
          !self.inGameMenuOverlay.hidden || self.presentedViewController != nil);
}

- (BOOL)shouldShowTouchControlsOverlay {
  // No touch controls without a touch screen.
  if (!xe_host_has_touch_screen()) {
    return NO;
  }
  if (touch_layout_edit_mode_active_) {
    return self.gameRunning && self.launcherOverlayView.hidden && self.inGameMenuOverlay.hidden &&
           self.presentedViewController == nil;
  }

  if (!cvars::ios_touch_overlay) {
    return NO;
  }

  return self.gameRunning && self.launcherOverlayView.hidden && self.inGameMenuOverlay.hidden &&
         self.presentedViewController == nil && !gameplay_modal_presentation_pending_ &&
         ![self hasConnectedGameplayController];
}

- (void)setTouchLayoutEditModeActive:(BOOL)active animated:(BOOL)animated {
  touch_layout_edit_mode_active_ = active;
  if (self.touchControlsOverlay) {
    [self.touchControlsOverlay setEditingControlsEnabled:active animated:animated];
  }
  if (!active) {
    // The editor held first responder for its key commands.
    [self reclaimFirstResponder];
  }
  [self updateTouchControlsOverlayVisibilityAnimated:animated];
}

- (void)finishTouchLayoutEditMode {
  [self saveTouchLayoutModelForTitleID:active_game_title_id_];
  [self setTouchLayoutEditModeActive:NO animated:YES];
}

- (void)updateTouchControlsOverlayVisibilityAnimated:(BOOL)animated {
  // A controller connecting or leaving changes where the upright picture ends.
  if ([self uprightPictureKeepsAboveTouchControls] != upright_picture_above_touch_controls_) {
    [self applyMetalViewLayout];
  }
  const BOOL overlay_visible = [self shouldShowTouchControlsOverlay];
  if (self.touchControlsOverlay) {
    [self.touchControlsOverlay setGameplayOverlayVisible:overlay_visible animated:animated];
  }
  if (self.appContext) {
    const bool covered = [self shouldBlockGameplayInput] ? true : false;
    self.appContext->SetGameplayInputBlocked(covered);
    // The menu and sheets leave the game running, so a System Link game keeps going for the
    // other players. A pause the user chose in the menu ends when the game is uncovered.
    if (!covered && emulation_paused_by_user_) {
      [self setEmulationPausedByUser:NO];
    }
  }
  // The screen-wide tap recognizer used to toggle the in-game menu would
  // otherwise fire every time the user presses a touch overlay button (the
  // recognizer's cancelsTouchesInView is NO so the button still fires too).
  // While the overlay is the active input surface the user opens the menu via
  // its dedicated pause button; the tap-anywhere fallback only matters when
  // the overlay is hidden (e.g. hardware controller connected) or when the
  // in-game menu is up and a tap-outside should dismiss it.
  in_game_menu_tap_recognizer_.enabled = !overlay_visible;
  [self updateExternalDisplayStatusView];
}

- (void)showStatusToast:(NSString*)message style:(XeniaIOSStatusToastStyle)style {
  [self.statusToastPresenter presentMessage:message style:style inView:self.view];
}

- (void)showPersistentStatusToast:(NSString*)message style:(XeniaIOSStatusToastStyle)style {
  [self.statusToastPresenter presentMessage:message style:style inView:self.view duration:0.0];
}

- (void)updateStatusToast:(NSString*)message {
  [self.statusToastPresenter updateMessage:message];
}

- (void)dismissStatusToast {
  [self.statusToastPresenter dismiss];
}

// Some games, such as Black Ops 2, stop with an error when they find no network. Turning System
// Link on tells the running game, as a console does when its network cable is plugged in.
- (void)presentSystemLinkOffPromptForTitleId:(uint32_t)title_id {
  if (!self.gameRunning || active_game_title_id_ != title_id) {
    return;
  }
  UIViewController* presenter = [self topPresentedControllerForModalPresentation] ?: self;
  NSString* reason =
      NSLocalizedString(@"This game looks for a network, and some games stop with an error "
                        @"without one. System Link gives it one.",
                        @"Alert message: a game looked for a network while System Link is off");
  void (^turned_on)(void) = ^{
    [self showStatusToast:NSLocalizedString(@"System Link is on. If the game showed an error, "
                                            @"try again.",
                                            @"Toast: System Link was turned on mid-game")
                    style:XeniaIOSStatusToastStyleSuccess];
  };
  if (xe_ios_online_features_enabled()) {
    // Online features are on, so the config file has System Link off. Turn On sets it back to
    // playing over the internet, as it is by default.
    UIAlertController* alert = [UIAlertController
        alertControllerWithTitle:NSLocalizedString(@"Turn On System Link?",
                                                   @"Alert title: a game looked for a "
                                                   @"network while System Link is off")
                         message:reason
                  preferredStyle:UIAlertControllerStyleAlert];
    [alert addAction:[UIAlertAction
                         actionWithTitle:NSLocalizedString(@"Not Now", @"Alert button: dismiss")
                                   style:UIAlertActionStyleCancel
                                 handler:nil]];
    [alert addAction:[UIAlertAction
                         actionWithTitle:NSLocalizedString(@"Turn On",
                                                           @"Alert button: turn on System Link")
                                   style:UIAlertActionStyleDefault
                                 handler:^(__unused UIAlertAction* action) {
                                   xe_ios_system_link_use_relay();
                                   turned_on();
                                 }]];
    [presenter presentViewController:alert animated:YES completion:nil];
    return;
  }
  // One tap: the reason and the Online features consent share one alert.
  xe_ios_confirm_turn_on_system_link(presenter, reason, ^{
    if (!xe_ios_system_link_uses_relay()) {
      xe_ios_system_link_use_relay();
    }
    xe_ios_set_online_features_enabled(YES);
    turned_on();
  });
}

// Errors and states with a next step are never toasts: a toast vanishes in a few seconds and has
// nothing to tap, so a failed launch or link gets an alert with a button instead.
- (void)presentLaunchProblemAlertWithMessage:(NSString*)message {
  XEPresentOKAlert(
      self, NSLocalizedString(@"Something Went Wrong", @"Alert title: a game or link failed"),
      message);
}

- (void)presentLinkCouldNotBeOpenedAlert {
  XEPresentOKAlert(self, NSLocalizedString(@"Can't Open Link", @"Alert title: a link failed"),
                   NSLocalizedString(@"That link could not be opened.",
                                     @"Alert message: an incoming link was not usable"));
}

- (void)showStatusToastForMessage:(NSString*)message {
  if (message.length == 0) {
    return;
  }
  NSString* lower = [message lowercaseString];
  XeniaIOSStatusToastStyle style = XeniaIOSStatusToastStyleInfo;
  if ([lower rangeOfString:@"failed"].location != NSNotFound ||
      [lower rangeOfString:@"unable"].location != NSNotFound ||
      [lower rangeOfString:@"missing"].location != NSNotFound ||
      [lower rangeOfString:@"not found"].location != NSNotFound ||
      [lower rangeOfString:@"unavailable"].location != NSNotFound ||
      [lower rangeOfString:@"could not"].location != NSNotFound ||
      [lower rangeOfString:@"rejected"].location != NSNotFound) {
    style = XeniaIOSStatusToastStyleError;
  } else if ([lower rangeOfString:@"signed in"].location != NSNotFound ||
             [lower rangeOfString:@"copied"].location != NSNotFound ||
             [lower rangeOfString:@"imported"].location != NSNotFound ||
             [lower rangeOfString:@"installed"].location != NSNotFound ||
             [lower rangeOfString:@"applied"].location != NSNotFound ||
             [lower rangeOfString:@"renamed"].location != NSNotFound ||
             [lower rangeOfString:@"deleted"].location != NSNotFound ||
             [lower rangeOfString:@"saved copy"].location != NSNotFound ||
             [lower rangeOfString:@"restored"].location != NSNotFound ||
             [lower rangeOfString:@"sent"].location != NSNotFound) {
    style = XeniaIOSStatusToastStyleSuccess;
  }
  [self showStatusToast:message style:style];
}

- (void)pauseButtonTapped:(id)__unused sender {
  if (self.launcherOverlayView.hidden == NO || !self.gameRunning || self.presentedViewController) {
    return;
  }

  [self showInGameMenuOverlayAnimated:YES];
}

#pragma mark - Touch layout UI coordinator host

// What signed this device out, and the way back. Signed in elsewhere: signing in here again,
// which signs the other device out. Removed: signing in with a code from another device. A game
// keeps playing without Live, so over one it's a toast that says where to sign in.
- (void)showSignedOut:(NSString*)message removed:(BOOL)removed deleted:(BOOL)deleted {
  if (self.gameRunning) {
    // The removed notice says its way back (a code) already.
    [self
        showStatusToast:removed ? message
                                : [NSString stringWithFormat:NSLocalizedString(
                                                                 @"%@ Sign in again from Friends.",
                                                                 @"Toast during a game, after "
                                                                 @"the signed-in-elsewhere "
                                                                 @"notice (%@)"),
                                                             message]
                  style:XeniaIOSStatusToastStyleInfo];
    return;
  }
  // A sheet on its way in or out can't present: UIKit drops the alert. Wait for it to settle.
  UIViewController* presenter = [self topPresentedControllerForModalPresentation];
  if (presenter.isBeingDismissed || presenter.isBeingPresented) {
    NSString* held = [[message copy] autorelease];
    __unsafe_unretained XeniaViewController* unsafe_retry = self;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, int64_t(0.4 * NSEC_PER_SEC)),
                   dispatch_get_main_queue(), ^{
                     [unsafe_retry showSignedOut:held removed:removed deleted:deleted];
                   });
    return;
  }
  if (deleted) {
    // There's no account left to sign in to.
    XEPresentOKAlert(presenter,
                     NSLocalizedString(@"Account Deleted", @"Alert title: another device deleted "
                                                           @"the account"),
                     message);
    return;
  }
  UIAlertController* alert = [UIAlertController
      alertControllerWithTitle:removed ? NSLocalizedString(@"Removed from the Account",
                                                           @"Alert title: another device removed "
                                                           @"this one")
                                       : NSLocalizedString(@"Signed In on Another Device",
                                                           @"Alert title: the account signed in "
                                                           @"elsewhere")
                       message:message
                preferredStyle:UIAlertControllerStyleAlert];
  [alert addAction:[UIAlertAction actionWithTitle:NSLocalizedString(@"Not Now", @"Alert button")
                                            style:UIAlertActionStyleCancel
                                          handler:nil]];
  __unsafe_unretained XeniaViewController* unsafe_self = self;
  UIAlertAction* back = [UIAlertAction
      actionWithTitle:removed ? NSLocalizedString(@"Sign In…", @"Removed from the account: "
                                                               @"open sign-in")
                              : NSLocalizedString(@"Sign In Here",
                                                  @"Signed in elsewhere: take the account back "
                                                  @"on this device")
                style:UIAlertActionStyleDefault
              handler:^(UIAlertAction* __unused action) {
                if (removed) {
                  xe_ios_present_sign_in([unsafe_self topPresentedControllerForModalPresentation],
                                         nil);
                } else if (![[XeniaLiveSocial shared] turnOnOnlineForProfile]) {
                  [unsafe_self showStatusToast:NSLocalizedString(
                                                   @"Couldn’t sign in. Try again from Friends.",
                                                   @"Toast: Sign In Here failed")
                                         style:XeniaIOSStatusToastStyleError];
                }
              }];
  [alert addAction:back];
  alert.preferredAction = back;
  [presenter presentViewController:alert animated:YES completion:nil];
}

- (UIViewController*)topPresentedControllerForModalPresentation {
  return XETopPresenterAbove(self);
}

- (xe::hid::touch::IOSTouchRuntimeModel*)touchLayoutCoordinatorRuntimeModel {
  return touch_runtime_model_.get();
}

- (uint32_t)touchLayoutCoordinatorActiveTitleID {
  return active_game_title_id_;
}

- (std::string)touchLayoutCoordinatorActiveLocalID {
  return active_touch_layout_local_id_;
}

- (void)touchLayoutCoordinatorSetActiveLocalID:(const std::string&)localID {
  active_touch_layout_local_id_ = localID;
}

- (BOOL)touchLayoutCoordinatorGameRunning {
  return self.gameRunning;
}

- (BOOL)touchLayoutCoordinatorCanPresentPendingInstall {
  return self.view.window &&
         [UIApplication sharedApplication].applicationState == UIApplicationStateActive &&
         !self.presentedViewController;
}

- (UIViewController*)touchLayoutCoordinatorTopPresenter {
  return [self topPresentedControllerForModalPresentation];
}

- (void)touchLayoutCoordinatorSetGameplayModalPresentationPending:(BOOL)pending {
  gameplay_modal_presentation_pending_ = pending;
}

- (void)touchLayoutCoordinatorUpdateTouchOverlayVisibilityAnimated:(BOOL)animated {
  [self updateTouchControlsOverlayVisibilityAnimated:animated];
}

- (void)touchLayoutCoordinatorRefreshTouchOverlayLayoutModel {
  [self.touchControlsOverlay refreshLayoutModel];
}

- (BOOL)touchLayoutCoordinatorIsShowingLayoutLibrary {
  return self.touchControlsOverlay && self.touchControlsOverlay.isShowingLayoutLibrary;
}

- (void)touchLayoutCoordinatorShowLayoutLibraryWithItems:
            (NSArray<XeniaTouchLayoutLibraryItem*>*)items
                                    currentLayoutLocalID:(NSString*)currentLayoutLocalID {
  [self.touchControlsOverlay showLayoutLibraryWithItems:items
                                   currentLayoutLocalID:currentLayoutLocalID];
}

- (void)touchLayoutCoordinatorSetStatusText:(NSString*)text style:(XeniaIOSStatusToastStyle)style {
  if (text.length > 0) {
    [self showStatusToast:text style:style];
  }
}

- (void)touchLayoutCoordinatorPresentAlertWithTitle:(NSString*)title message:(NSString*)message {
  XEPresentOKAlert(self, title, message);
}

- (void)touchLayoutCoordinatorPresentKeyboardPromptWithTitle:(NSString*)title
                                                 description:(NSString*)description
                                                 defaultText:(NSString*)defaultText
                                                  completion:(void (^)(BOOL cancelled,
                                                                       NSString* text))completion {
  [self presentSystemKeyboardPromptWithTitle:title
                                 description:description
                                 defaultText:defaultText
                                  completion:completion];
}

- (void)touchLayoutCoordinatorOpenTouchLayoutFileImportPicker {
  UIViewController* presenter = [self topPresentedControllerForModalPresentation];
  [self.documentImportCoordinator presentTouchLayoutImportPickerFromViewController:presenter];
}

- (void)touchLayoutCoordinatorEvaluateAutomaticStikDebugJITHandoffIfNeeded {
  [self evaluateAutomaticStikDebugJITHandoffIfNeeded];
}

#pragma mark - Touch layout coordination

- (void)applyDefaultTouchLayoutModel {
  [self.touchLayoutCoordinator applyDefaultLayoutModel];
}

- (void)applyTouchLayoutModelForTitleID:(uint32_t)title_id {
  [self.touchLayoutCoordinator applyLayoutModelForTitleID:title_id];
}

- (void)saveTouchLayoutModelForTitleID:(uint32_t)title_id {
  [self.touchLayoutCoordinator saveCurrentLayoutForTitleID:title_id];
}

- (void)presentTouchLayoutLibrarySheet {
  if (self.gameRunning && self.touchControlsOverlay) {
    [self.touchLayoutCoordinator presentLibrary];
    return;
  }

  // The library lives in the touch overlay, which only exists in game. Outside a game, open the
  // standalone editor straight into its library; title 0 edits the shared default layouts.
  XeniaIOSTouchLayoutEditorViewController* editor_controller =
      [[XeniaIOSTouchLayoutEditorViewController alloc]
          initWithTitleID:0
                    title:NSLocalizedString(@"Touch Layouts",
                                            @"Touch layout editor prompt when no game is chosen")];
  editor_controller.opensLayoutLibraryOnAppear = YES;
  XeniaLandscapeNavigationController* navigation_controller =
      [[XeniaLandscapeNavigationController alloc] initWithRootViewController:editor_controller];
  navigation_controller.landscapeOnly = YES;
  navigation_controller.modalPresentationStyle = UIModalPresentationFullScreen;
  navigation_controller.navigationBarHidden = YES;
  UIViewController* presenter = [self topPresentedControllerForModalPresentation] ?: self;
  [presenter presentViewController:navigation_controller animated:YES completion:nil];
  [navigation_controller release];
  [editor_controller release];
}

- (void)presentRenameTouchLayoutSheet {
  [self.touchLayoutCoordinator presentRenameSheet];
}

- (void)presentDeleteTouchLayoutSheet {
  [self.touchLayoutCoordinator presentDeleteSheet];
}

- (void)saveCurrentTouchLayoutCopy {
  [self.touchLayoutCoordinator saveCurrentLayoutCopy];
}

- (void)importTouchLayoutFromFile {
  [self.touchLayoutCoordinator importFromFile];
}

- (void)exportCurrentTouchLayout {
  [self.touchLayoutCoordinator exportCurrentLayout];
}

- (void)resetToOfficialTouchLayoutPreset {
  [self.touchLayoutCoordinator resetToOfficialPreset];
}

- (BOOL)handleExternalTouchLayoutFileURL:(NSURL*)url {
  return [self.touchLayoutCoordinator handleExternalFileURL:url];
}

- (BOOL)handleExternalTouchLayoutSchemeURL:(NSURL*)url {
  return [self.touchLayoutCoordinator handleExternalSchemeURL:url];
}

- (void)presentPendingTouchLayoutInstallIfReady {
  [self.touchLayoutCoordinator presentPendingInstallIfReady];
}

@end
