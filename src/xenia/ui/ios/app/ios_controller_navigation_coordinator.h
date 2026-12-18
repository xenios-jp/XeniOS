/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_APP_IOS_CONTROLLER_NAVIGATION_COORDINATOR_H_
#define XENIA_UI_IOS_APP_IOS_CONTROLLER_NAVIGATION_COORDINATOR_H_

#ifdef __OBJC__

#import <UIKit/UIKit.h>

#include "xenia/hid/input.h"
#include "xenia/ui/ios/shared/apple_ui_navigation.h"

#import "xenia/ui/ios/app/ios_in_game_menu_overlay.h"
#import "xenia/ui/ios/launcher/ios_launcher_overlay_view.h"

@protocol XeniaIOSControllerNavigationHost <NSObject>

- (BOOL)controllerNavigationLauncherVisible;
- (BOOL)controllerNavigationLauncherActionsEnabled;
- (NSInteger)controllerNavigationGameCount;
- (NSInteger)controllerNavigationLauncherColumnCount;
- (NSInteger)controllerNavigationLauncherPageStep;
- (BOOL)controllerNavigationGameRunning;
- (BOOL)controllerNavigationInGameMenuVisible;
// The pause menu's shown buttons and where they are (see the overlay's focusItems).
- (NSArray<NSDictionary*>*)controllerNavigationInGameMenuFocusItems;
// A page in the in-game menu takes the controller: the Display page, or the Online panel.
- (BOOL)controllerNavigationDisplayPageVisible;
- (void)controllerNavigationDisplayPageInput:(XeniaIOSDisplayPageInput)input;
- (BOOL)controllerNavigationInGameMenuActionEnabled:(XeniaIOSInGameMenuAction)action;
// The topmost sheet or alert, or nil when nothing is presented.
- (UIViewController*)controllerNavigationPresentedController;
// The game's page shown in place of the Library grid, or nil.
- (UIViewController*)controllerNavigationGameDetailController;
- (void)controllerNavigationCloseGameDetail;
- (void)controllerNavigationPlayGameDetail;
// The page in the Mac Library's game panel, or nil (always nil on iPhone and iPad).
- (UIViewController*)controllerNavigationLibraryInspectorController;
// Moves the game panel's tabs by |delta|, wrapping.
- (void)controllerNavigationSwitchInspectorTab:(NSInteger)delta;
- (BOOL)controllerNavigationHasConnectedController;
// The app's window is the one in front: presses made in another app aren't the app's.
- (BOOL)controllerNavigationWindowInFront;
- (BOOL)controllerNavigationReadEmulatorControllerState:(xe::hid::X_INPUT_STATE*)outState;

- (void)controllerNavigationApplyFocusedGameIndex:(NSInteger)index scroll:(BOOL)scroll;
- (void)controllerNavigationApplyLauncherFocusEnabled:(BOOL)enabled
                                          focusTarget:(XeniaIOSLauncherFocusTarget)target;
// Continue Playing and the Search row, when they're on screen; the art beside the games.
- (BOOL)controllerNavigationLauncherShowsHero;
- (BOOL)controllerNavigationLauncherShowsSearch;
- (BOOL)controllerNavigationLauncherSideLayout;
- (BOOL)controllerNavigationLauncherSearchEditing;
- (void)controllerNavigationEndLauncherSearch;
// A on Search, Sort, Online or the hero's Play and ⋯.
- (void)controllerNavigationActivateLauncherTarget:(XeniaIOSLauncherFocusTarget)target;
// A game's page: Play, its round buttons, ⋯ and the capsule, left to right.
- (NSUInteger)controllerNavigationGameDetailButtonCount;
- (void)controllerNavigationApplyGameDetailButtonFocus:(NSUInteger)index;
- (void)controllerNavigationActivateGameDetailButton:(NSUInteger)index;
- (void)controllerNavigationApplyInGameMenuFocusEnabled:(BOOL)enabled
                                          focusedAction:(XeniaIOSInGameMenuAction)focusedAction;

- (void)controllerNavigationOpenSettings;
- (void)controllerNavigationOpenProfile;
- (void)controllerNavigationImportGame;
- (void)controllerNavigationManageGameAtIndex:(NSInteger)index;
- (void)controllerNavigationLaunchGameAtIndex:(NSInteger)index;
- (void)controllerNavigationShowInGameMenu;
- (void)controllerNavigationHideInGameMenu;
- (void)controllerNavigationPerformInGameMenuAction:(XeniaIOSInGameMenuAction)action;

@end

@interface XeniaIOSControllerNavigationCoordinator : NSObject

@property(nonatomic, readonly) NSInteger focusedGameIndex;

- (instancetype)initWithHost:(id<XeniaIOSControllerNavigationHost>)host;
- (void)start;
- (void)invalidate;
- (void)setFocusedGameIndex:(NSInteger)index scroll:(BOOL)scroll;
// A tile picked with the pointer: the keyboard and controller go on from it, not from a ring left
// on another tile or a header button.
- (void)focusLibraryGameAtIndex:(NSInteger)index;
- (void)refreshLauncherFocus;
- (void)refreshInGameFocus;
- (void)focusDefaultInGameAction;
// Whether a key the game has is held: its keys can be the guest's Guide (keybind_guide), which
// opens the game menu as a controller's does, so presses are read while one is down.
- (void)setGameKeysHeld:(BOOL)held;
// The controller buttons the hardware keyboard holds while the game doesn't have it. The first
// key turns navigation on, as connecting a controller does.
- (void)setKeyboardButtons:(uint16_t)buttons;

@end

#endif  // __OBJC__

#endif  // XENIA_UI_IOS_APP_IOS_CONTROLLER_NAVIGATION_COORDINATOR_H_
