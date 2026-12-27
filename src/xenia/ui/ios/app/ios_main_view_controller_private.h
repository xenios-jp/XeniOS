/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_APP_IOS_MAIN_VIEW_CONTROLLER_PRIVATE_H_
#define XENIA_UI_IOS_APP_IOS_MAIN_VIEW_CONTROLLER_PRIVATE_H_

#import <UIKit/UIKit.h>

#include <cstdint>
#include <filesystem>
#include <vector>

#import "xenia/ui/ios/app/ios_controller_navigation_coordinator.h"
#import "xenia/ui/ios/app/ios_frame_rate_counter.h"
#import "xenia/ui/ios/app/ios_in_game_menu_overlay.h"
#import "xenia/ui/ios/app/ios_landscape_navigation_controller.h"
#import "xenia/ui/ios/app/ios_main_keyboard.h"
#import "xenia/ui/ios/app/ios_main_view_controller.h"
#import "xenia/ui/ios/app/ios_window_position_overlay.h"
#import "xenia/ui/ios/game/ios_achievement_notification_presenter.h"
#import "xenia/ui/ios/game/ios_launch_status.h"
#import "xenia/ui/ios/game/ios_shader_compile_indicator.h"
#import "xenia/ui/ios/launcher/ios_document_import_coordinator.h"
#import "xenia/ui/ios/launcher/ios_game_actions_view_controller.h"
#import "xenia/ui/ios/launcher/ios_game_content_view_controller.h"
#import "xenia/ui/ios/launcher/ios_game_library.h"
#import "xenia/ui/ios/launcher/ios_game_library_store.h"
#import "xenia/ui/ios/launcher/ios_launcher_overlay_view.h"
#import "xenia/ui/ios/launcher/ios_zar_conversion_coordinator.h"
#import "xenia/ui/ios/settings/ios_settings_hub_view_controller.h"
#import "xenia/ui/ios/shared/ios_status_toast.h"
#import "xenia/ui/ios/touch/touch_controls_overlay_ios.h"
#import "xenia/ui/ios/touch/touch_layout_ui_coordinator_ios.h"

@class XeniaLiveFriend;
@class XeniaLiveInvite;
@class XeniaPatchChips;

// What the main screen's own helpers use of it; the app delegate sees only the public header.
@interface XeniaViewController () <XeniaIOSTouchLayoutUICoordinatorHost,
                                   XeniaGameContentHost,
                                   UIDropInteractionDelegate,
                                   UIAdaptivePresentationControllerDelegate>
@property(nonatomic, strong) XeniaIOSLauncherOverlayView* launcherOverlayView;
@property(nonatomic, strong) XeniaMainKeyboard* mainKeyboard;
@property(nonatomic, strong) XeniaIOSInGameMenuOverlay* inGameMenuOverlay;
@property(nonatomic, strong) XeniaIOSWindowPositionOverlay* windowPositionOverlay;
@property(nonatomic, strong)
    XeniaIOSControllerNavigationCoordinator* controllerNavigationCoordinator;
@property(nonatomic, strong) XeniaIOSDocumentImportCoordinator* documentImportCoordinator;
@property(nonatomic, strong) XeniaIOSZarConversionCoordinator* zarConversionCoordinator;
@property(nonatomic, strong) XeniaIOSTouchLayoutUICoordinator* touchLayoutCoordinator;
@property(nonatomic, strong)
    XeniaIOSAchievementNotificationPresenter* achievementNotificationPresenter;
@property(nonatomic, strong) XeniaIOSStatusToastPresenter* statusToastPresenter;
@property(nonatomic, strong) XeniaTouchControlsOverlayView* touchControlsOverlay;
@property(nonatomic, strong) XeniaShaderCompileIndicator* shaderCompileIndicator;
@property(nonatomic, strong) XeniaFrameRateCounter* frameRateCounter;
@property(nonatomic, strong) XeniaLaunchStatusView* launchStatusView;
@property(nonatomic, assign) BOOL gameRunning;
@property(nonatomic, assign) BOOL gameStopInProgress;
@property(nonatomic, strong) NSTimer* jitPollTimer;
@property(nonatomic, assign) NSTimeInterval jitPollInterval;
@property(nonatomic, assign) NSTimeInterval jitPollStartedAt;
@property(nonatomic, assign) BOOL jitPollTimedOut;
@property(nonatomic, assign) BOOL jitAcquired;
// JIT was turned on, but its tool detached before a game could start (see XeJITUsable).
@property(nonatomic, assign) BOOL jitTurnedOff;
// What built-in JIT is doing, for the launcher's JIT card while its helper works.
@property(nonatomic, copy) NSString* builtInJITStatusText;
@property(nonatomic, assign) BOOL memoryEntitlementEnabled;
- (BOOL)hasConnectedGameplayController;
- (BOOL)shouldBlockGameplayInput;
- (void)refreshImportedGamesAsync;
- (void)refreshImportedGamesAsyncWithCompletion:(void (^)(void))completion;
- (void)refreshImportedGamesAsyncWithScannedGamesCompletion:
    (void (^)(const std::vector<xe::ui::IOSDiscoveredGame>& games))completion;
- (void)launchGameAtPath:(const std::filesystem::path&)game_path
             displayName:(NSString*)display_name;
- (void)showStatusToastForMessage:(NSString*)message;
- (void)showInGameMenuOverlayAnimated:(BOOL)animated;
- (void)hideInGameMenuOverlay;
// What the pause menu's buttons and pages do.
- (void)inGameEditControlsTapped;
- (void)inGameAchievementsTapped;
- (void)inGameSettingsTapped;
- (void)inGameLiveLogTapped;
- (void)inGamePauseTapped;
- (void)presentQuickSettings;
- (void)refreshInGameDisplayMenu;
- (void)exitGameTapped:(UIButton*)sender;
- (void)exitGameToDashboard;
- (void)acceptLiveInvite:(XeniaLiveInvite*)invite;
- (void)joinLiveFriend:(XeniaLiveFriend*)peer;
- (void)openSettingsTapped:(UIButton*)sender;
- (void)openProfileTapped:(UIButton*)sender;
// The Dashboard at |dashboard_path|; nil: the first installed one, or its setup.
- (void)openDashboardAtPath:(NSString*)dashboard_path;
- (void)copyDashboardLaunchURL;
- (void)openSystemSoftware;
- (UIViewController*)topPresenter;
- (void)presentExternalFoldersSheet;
- (BOOL)canLaunchGame;
- (void)openGameTapped:(UIButton*)sender;
- (void)touchLayoutImportCancelled;
// The game's page shown in place of the Library grid, or nil.
- (XeniaIOSGameActionsViewController*)gameDetailController;
// The page in the Mac Library's game panel, or nil (always nil on iPhone and iPad).
- (UIViewController*)libraryInspectorController;
- (void)manageLibraryItem:(NSInteger)index;
- (void)launchLibraryItem:(NSInteger)index;
// What the Library's own buttons, tiles and game panel do; an index past the last game does
// nothing, and a menu for it is nil.
- (void)addGamesTapped;
- (void)turnOnJITTapped;
- (void)convertSuggestedGames;
- (void)dismissZarSuggestion;
- (void)launchGameAtIndex:(NSUInteger)index;
- (void)presentGameActionsSheetForIndex:(size_t)game_index;
- (void)presentGameSettingsSheetForIndex:(size_t)game_index;
- (void)presentGameTouchLayoutSheetForIndex:(size_t)game_index;
- (void)presentCompatibilitySheetForIndex:(size_t)game_index;
- (void)releaseInPlaceGameActions;
- (UIMenu*)libraryTileMenuForIndex:(NSUInteger)game_index;
- (UIMenu*)libraryInspectorMenuForIndex:(NSUInteger)game_index;
- (UIMenu*)libraryInspectorDiscMenuForIndex:(NSUInteger)index;
// Puts the tab's page in |container|; an index of NSNotFound takes it out.
- (void)showLibraryInspectorPageForIndex:(NSUInteger)game_index
                                     tab:(NSInteger)tab
                                  inView:(UIView*)container;
// The game's cover chips (ios_patch_kinds.h), or nil while they can't be read yet.
- (XeniaPatchChips*)patchChipsForTitleId:(uint32_t)title_id;
@end

#endif  // XENIA_UI_IOS_APP_IOS_MAIN_VIEW_CONTROLLER_PRIVATE_H_
