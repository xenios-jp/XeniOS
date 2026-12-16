/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_APP_IOS_MAIN_KEYBOARD_H_
#define XENIA_UI_IOS_APP_IOS_MAIN_KEYBOARD_H_

#import <UIKit/UIKit.h>

@class XeniaViewController;

// The hardware keyboard presses that reach the main view controller. While the game has the
// keyboard (running, shown and not covered by a menu or sheet) every key goes to the game's
// keyboard driver. Otherwise, on a Mac, the arrows, Return, Space and Esc move through the
// Library and the in-game menu as the D-pad, A and B do. A key always goes up where it went down.
@interface XeniaMainKeyboard : NSObject

- (instancetype)initWithViewController:(XeniaViewController*)viewController;

// Each returns the presses it didn't use, for the rest of the responder chain.
- (NSSet<UIPress*>*)pressesBegan:(NSSet<UIPress*>*)presses;
- (NSSet<UIPress*>*)pressesEnded:(NSSet<UIPress*>*)presses;

@end

#endif  // XENIA_UI_IOS_APP_IOS_MAIN_KEYBOARD_H_
