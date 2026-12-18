/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/app/ios_main_keyboard.h"

#include <unordered_map>
#include <unordered_set>

#include "xenia/hid/input.h"

#import "xenia/ui/ios/app/ios_main_view_controller_private.h"
#import "xenia/ui/ios/app/windowed_app_context_ios.h"
#import "xenia/ui/ios/shared/ios_host_capabilities.h"

namespace {

uint16_t NavigationButtonForKey(UIKeyboardHIDUsage usage) {
  switch (usage) {
    case UIKeyboardHIDUsageKeyboardUpArrow:
      return xe::hid::X_INPUT_GAMEPAD_DPAD_UP;
    case UIKeyboardHIDUsageKeyboardDownArrow:
      return xe::hid::X_INPUT_GAMEPAD_DPAD_DOWN;
    case UIKeyboardHIDUsageKeyboardLeftArrow:
      return xe::hid::X_INPUT_GAMEPAD_DPAD_LEFT;
    case UIKeyboardHIDUsageKeyboardRightArrow:
      return xe::hid::X_INPUT_GAMEPAD_DPAD_RIGHT;
    case UIKeyboardHIDUsageKeyboardReturnOrEnter:
    case UIKeyboardHIDUsageKeypadEnter:
    case UIKeyboardHIDUsageKeyboardSpacebar:
      return xe::hid::X_INPUT_GAMEPAD_A;
    case UIKeyboardHIDUsageKeyboardEscape:
      return xe::hid::X_INPUT_GAMEPAD_B;
    default:
      return 0;
  }
}

}  // namespace

@implementation XeniaMainKeyboard {
  XeniaViewController* _viewController;  // Owns this.
  std::unordered_set<UIKeyboardHIDUsage> _gameKeys;
  std::unordered_map<UIKeyboardHIDUsage, uint16_t> _navigationKeys;
  // A Mac's Esc that opened the game menu: its key-up is this one's too.
  BOOL _menuKeyDown;
}

- (instancetype)initWithViewController:(XeniaViewController*)viewController {
  self = [super init];
  if (self) {
    _viewController = viewController;
  }
  return self;
}

- (BOOL)gameHasKeyboard {
  XeniaViewController* vc = _viewController;
  return vc.gameRunning && !vc.gameStopInProgress && vc.launcherOverlayView.hidden &&
         ![vc shouldBlockGameplayInput];
}

- (void)sendGameKey:(UIKey*)key down:(BOOL)down {
  xe::ui::IOSWindowedAppContext* app_context = _viewController.appContext;
  if (!app_context) {
    return;
  }
  const UIKeyModifierFlags flags = key.modifierFlags;
  app_context->NotifyGameKey(uint16_t(key.keyCode), down, (flags & UIKeyModifierShift) != 0,
                             (flags & UIKeyModifierControl) != 0,
                             (flags & UIKeyModifierAlternate) != 0);
}

- (void)updateNavigationButtons {
  uint16_t buttons = 0;
  for (const auto& [usage, button] : _navigationKeys) {
    buttons |= button;
  }
  [_viewController.controllerNavigationCoordinator setKeyboardButtons:buttons];
}

- (NSSet<UIPress*>*)pressesBegan:(NSSet<UIPress*>*)presses {
  NSMutableSet<UIPress*>* unused = [NSMutableSet set];
  const BOOL to_game = [self gameHasKeyboard];
  BOOL navigation_changed = NO;
  for (UIPress* press in presses) {
    UIKey* key = press.key;
    // Command shortcuts belong to the menus, also when no menu item takes them.
    if (!key || (key.modifierFlags & UIKeyModifierCommand)) {
      [unused addObject:press];
      continue;
    }
    // A Mac's Esc opens the game menu (Game ▸ Show Game Menu), as in Xenia Edge: it never
    // reaches the game. With the menu up the game doesn't have the keyboard, and Esc is B below,
    // which closes the menu.
    if (to_game && xe_host_is_mac() && key.keyCode == UIKeyboardHIDUsageKeyboardEscape &&
        !(key.modifierFlags &
          (UIKeyModifierShift | UIKeyModifierControl | UIKeyModifierAlternate))) {
      _menuKeyDown = YES;
      [_viewController showInGameMenuOverlayAnimated:YES];
      continue;
    }
    if (to_game) {
      _gameKeys.insert(key.keyCode);
      [self sendGameKey:key down:YES];
      [_viewController.controllerNavigationCoordinator setGameKeysHeld:YES];
      continue;
    }
    // Outside a game the keys move the app's focus on a Mac only. An iPad keeps iPadOS's own
    // keyboard focus, as in 2.4.
    // TODO(xenios-jp): try them on an iPad with a keyboard before turning them on there.
    uint16_t button = xe_host_is_mac() ? NavigationButtonForKey(key.keyCode) : 0;
    // Delete, the keyboard's Guide (keybind_guide's default), closes the game menu it opened.
    if (xe_host_is_mac() && _viewController.gameRunning &&
        key.keyCode == UIKeyboardHIDUsageKeyboardDeleteOrBackspace) {
      button = xe::hid::X_INPUT_GAMEPAD_GUIDE;
    }
    if (!button) {
      // A Mac's open game menu takes every key: the ones it doesn't use do nothing rather than beep.
      if (!(xe_host_is_mac() && _viewController.gameRunning &&
            !_viewController.inGameMenuOverlay.hidden &&
            !_viewController.presentedViewController)) {
        [unused addObject:press];
      }
      continue;
    }
    _navigationKeys[key.keyCode] = button;
    navigation_changed = YES;
  }
  if (navigation_changed) {
    [self updateNavigationButtons];
  }
  return unused;
}

- (NSSet<UIPress*>*)pressesEnded:(NSSet<UIPress*>*)presses {
  NSMutableSet<UIPress*>* unused = [NSMutableSet set];
  BOOL navigation_changed = NO;
  for (UIPress* press in presses) {
    UIKey* key = press.key;
    if (key && _menuKeyDown && key.keyCode == UIKeyboardHIDUsageKeyboardEscape) {
      _menuKeyDown = NO;
      continue;
    }
    if (key && _gameKeys.erase(key.keyCode)) {
      [self sendGameKey:key down:NO];
      [_viewController.controllerNavigationCoordinator setGameKeysHeld:!_gameKeys.empty()];
    } else if (key && _navigationKeys.erase(key.keyCode)) {
      navigation_changed = YES;
    } else {
      [unused addObject:press];
    }
  }
  if (navigation_changed) {
    [self updateNavigationButtons];
  }
  return unused;
}

@end
