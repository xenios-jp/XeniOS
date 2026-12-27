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

@class XeniaViewController;

@interface XeniaIOSControllerNavigationCoordinator : NSObject

@property(nonatomic, readonly) NSInteger focusedGameIndex;

- (instancetype)initWithHost:(XeniaViewController*)host;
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
