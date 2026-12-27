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
#include <system_error>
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

// Private touch-overlay/library methods and internal UI state. Kept out of the
// public header so the app delegate sees only the bridge surface it needs.
@interface XeniaViewController () <XeniaIOSControllerNavigationHost,
                                   XeniaIOSDocumentImportCoordinatorHost,
                                   XeniaIOSTouchLayoutUICoordinatorHost,
                                   XeniaGameContentHost,
                                   XeniaIOSZarConversionCoordinatorHost,
                                   UIDropInteractionDelegate,
                                   UIAdaptivePresentationControllerDelegate>
@property(nonatomic, strong) XeniaIOSLauncherOverlayView* launcherOverlayView;
@property(nonatomic, strong) XeniaMainKeyboard* mainKeyboard;
@property(nonatomic, strong) UILabel* signedInProfileLabel;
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
- (BOOL)shouldShowTouchControlsOverlay;
- (void)refreshLauncherGameSnapshots;
- (void)refreshImportedGamesAsync;
- (void)refreshImportedGamesAsyncWithCompletion:(void (^)(void))completion;
- (void)refreshImportedGamesAsyncWithScannedGamesCompletion:
    (void (^)(const std::vector<xe::ui::IOSDiscoveredGame>& games))completion;
- (void)finishImportedGamesRefresh;
- (void)presentJITRequiredAlertForLaunchPath:(const std::filesystem::path&)gamePath
                                 displayName:(NSString*)displayName;
- (void)presentJITRequiredAlertForLaunchPath:(const std::filesystem::path&)gamePath
                                 displayName:(NSString*)displayName
                                startPairing:(BOOL)startPairing;
- (void)presentJITTurnedOffAlertForLaunchPath:(const std::filesystem::path&)gamePath
                                  displayName:(NSString*)displayName;
- (void)updateMemoryEntitlementStatusUI;
- (void)presentMemoryEntitlementWarningForLaunchPath:(const std::filesystem::path&)gamePath
                                         displayName:(NSString*)displayName;
- (void)launchGameAtPath:(const std::filesystem::path&)gamePath
                     displayName:(NSString*)displayName
    skipMemoryEntitlementWarning:(BOOL)skipMemoryEntitlementWarning;
- (BOOL)requestStikDebugJITHandoffForPendingLaunchPath:(const std::filesystem::path*)launchPath
                                     requirePreference:(BOOL)requirePreference
                          promptForAutomationOnSuccess:(BOOL)promptForAutomation;
- (BOOL)requestBuiltInJITForPendingLaunchPath:(const std::filesystem::path*)launchPath;
- (void)builtInJITFinishedWithError:(NSError*)error;
- (void)finishJITAcquiredPendingLaunchWithQueuedPath:(const std::filesystem::path&)queuedPath
                                       persistedPath:(const std::filesystem::path&)persistedPath;
- (BOOL)consumePendingStikDebugAutomationPrompt;
- (void)presentStikDebugAutomationPromptWithCompletion:(void (^)(void))completion;
- (void)setTouchLayoutEditModeActive:(BOOL)active animated:(BOOL)animated;
- (void)finishTouchLayoutEditMode;
- (void)updateTouchControlsOverlayVisibilityAnimated:(BOOL)animated;
- (void)showStatusToast:(NSString*)message style:(XeniaIOSStatusToastStyle)style;
- (void)showSignedOut:(NSString*)message removed:(BOOL)removed deleted:(BOOL)deleted;
- (void)showPersistentStatusToast:(NSString*)message style:(XeniaIOSStatusToastStyle)style;
- (void)updateStatusToast:(NSString*)message;
- (void)dismissStatusToast;
- (void)showStatusToastForMessage:(NSString*)message;
- (void)presentLaunchProblemAlertWithMessage:(NSString*)message;
- (void)presentSystemLinkOffPromptForTitleId:(uint32_t)title_id;
- (void)presentLinkCouldNotBeOpenedAlert;
- (void)presentGameActionsSheetForIndex:(size_t)game_index;
- (void)presentTouchLayoutGamePicker;
- (void)performGameAction:(XeniaIOSGameAction)action forIndex:(size_t)game_index;
- (void)presentGameSettingsSheetForIndex:(size_t)game_index;
- (void)confirmResetGameSettingsForIndex:(size_t)game_index;
- (void)presentGameTouchLayoutSheetForIndex:(size_t)game_index;
- (void)presentCompatibilitySheetForIndex:(size_t)game_index;
- (void)presentManageContentSheetForIndex:(size_t)game_index;
- (void)presentDiscSelectionSheetForIndex:(size_t)game_index;
- (void)presentPatchesSheetForIndex:(size_t)game_index;
- (void)scheduleNextJITPoll;
- (void)pauseButtonTapped:(id)sender;
- (void)resumeGameTapped:(UIButton*)sender;
- (void)inGameEditControlsTapped:(UIButton*)sender;
- (void)inGameAchievementsTapped:(UIButton*)sender;
- (void)inGameSettingsTapped:(UIButton*)sender;
- (void)inGameLiveLogTapped:(UIButton*)sender;
- (void)exitGameTapped:(UIButton*)sender;
- (void)exitGameToDashboard;
- (void)handleSettingsHubAction:(XeniaSettingsHubAction)action;
- (void)confirmClearCurrentGameShaderCache;
- (void)confirmClearAllShaderCaches;
- (void)clearCurrentGameShaderCache;
- (void)clearAllShaderCaches;
- (void)presentShaderCacheResultWithTitle:(NSString*)title
                                  success:(BOOL)success
                                  removed:(uintmax_t)removed
                                    error:(const std::error_code&)error;
- (void)refreshInGameDisplayMenu;
- (void)showInGameMenuOverlayAnimated:(BOOL)animated;
- (void)hideInGameMenuOverlay;
- (void)openSettingsTapped:(UIButton*)sender;
// Settings opened at one of its pages (a Mac's sheet; the first page elsewhere it isn't one).
- (void)openSettingsAtSection:(XeniaSettingsInitialSection)section;
- (void)openProfileTapped:(UIButton*)sender;
// The Dashboard at |dashboard_path|; nil: the first installed one, or its setup.
- (void)openDashboardAtPath:(NSString*)dashboard_path;
- (void)copyDashboardLaunchURL;
- (void)openSystemSoftware;
- (void)applyDefaultTouchLayoutModel;
- (void)applyTouchLayoutModelForTitleID:(uint32_t)title_id;
- (void)presentTouchLayoutLibrarySheet;
- (void)presentRenameTouchLayoutSheet;
- (void)presentDeleteTouchLayoutSheet;
- (void)saveCurrentTouchLayoutCopy;
- (UIViewController*)topPresentedControllerForModalPresentation;
- (void)importTouchLayoutFromFile;
- (void)exportCurrentTouchLayout;
- (void)resetToOfficialTouchLayoutPreset;
- (void)saveTouchLayoutModelForTitleID:(uint32_t)title_id;
- (uint32_t)titleIDForGamePath:(const std::filesystem::path&)game_path;
- (uint32_t)knownTitleIDForGamePath:(const std::filesystem::path&)game_path;
- (BOOL)isKnownOriginalXboxGamePath:(const std::filesystem::path&)game_path;
- (void)presentMissingXboxEmulatorAlert;
- (BOOL)handleExternalTouchLayoutFileURL:(NSURL*)url;
- (void)presentURLConfirmation:(UIAlertController*)alert;
- (void)clearURLConfirmation;
- (void)proceedWithExternalLaunchPath:(const std::filesystem::path&)launch_path
                          displayName:(NSString*)display_name;
- (void)sendGameInfoToCallbackScheme:(NSString*)callback_scheme requestURL:(NSURL*)url;
- (NSString*)runningGameDisplayName;
- (BOOL)handleExternalTouchLayoutSchemeURL:(NSURL*)url;
- (void)presentPendingTouchLayoutInstallIfReady;
- (void)handleAppDidBecomeActive:(NSNotification*)note;
- (void)handleBuiltInJITPairingFileChanged:(NSNotification*)note;
- (void)handleControllerConnectionChanged:(NSNotification*)note;
- (BOOL)isGuestDisplayUncapped;
- (void)setGuestDisplayUncapped:(BOOL)uncapped;
- (BOOL)isPresentLetterboxEnabled;
- (void)setPresentLetterboxEnabled:(BOOL)enabled;
- (void)presentLibraryAddSheetFromView:(UIView*)sourceView;
- (void)presentExternalFoldersSheet;
- (BOOL)appendLinkedContentAccessesForTitleID:(uint32_t)title_id
                                     accesses:
                                         (NSMutableArray<XeniaIOSExternalLibraryAccess*>*)accesses
                                 errorMessage:(NSString**)errorMessage;
- (void)retainExternalGameAccessForLaunch:(XeniaIOSExternalLibraryAccess*)access
                          replaceExisting:(BOOL)replaceExisting;
- (void)retainExternalGameAccessesForLaunch:(NSArray<XeniaIOSExternalLibraryAccess*>*)accesses
                            replaceExisting:(BOOL)replaceExisting;
- (void)clearActiveExternalGameAccesses;

// Presents `rootController` as the standardized in-game/settings sheet: wraps it
// in a XeniaLandscapeNavigationController, applies the shared task-sheet chrome,
// suppresses the gameplay touch overlay while presented, and clears that
// suppression on both completion and interactive dismissal. Centralizes the
// boilerplate previously duplicated across the quick settings, live log and
// achievements presenters. Returns the autoreleased wrapping controller.
- (XeniaLandscapeNavigationController*)
    presentPauseSheetWithRootController:(UIViewController*)rootController
                          preferredSize:(CGSize)preferredSize
            preventInteractiveDismissal:(BOOL)preventInteractiveDismissal
                             completion:(void (^)(void))completion;
@end

#endif  // XENIA_UI_IOS_APP_IOS_MAIN_VIEW_CONTROLLER_PRIVATE_H_
