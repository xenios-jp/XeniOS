/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/shared/ios_host_capabilities.h"

#import <GameController/GameController.h>
#import <UIKit/UIKit.h>

bool xe_host_is_mac(void) {
  static const bool is_mac = NSProcessInfo.processInfo.isMacCatalystApp;
  return is_mac;
}

bool xe_host_has_touch_screen(void) { return !xe_host_is_mac(); }

bool xe_host_needs_jit_helper(void) { return !xe_host_is_mac(); }

bool xe_host_has_hardware_keyboard(void) {
  return xe_host_is_mac() || GCKeyboard.coalescedKeyboard != nil;
}

NSString* xe_host_device_noun(void) {
  if (xe_host_is_mac()) {
    return NSLocalizedString(@"Mac", @"This device's kind");
  }
  return UIDevice.currentDevice.userInterfaceIdiom == UIUserInterfaceIdiomPad
             ? NSLocalizedString(@"iPad", @"This device's kind")
             : NSLocalizedString(@"iPhone", @"This device's kind");
}

void xe_host_reveal_in_finder(NSURL* url) {
#if TARGET_OS_MACCATALYST  // NSWorkspace is AppKit's; a Catalyst app reaches it by name.
  id workspace = [NSClassFromString(@"NSWorkspace")
      performSelector:NSSelectorFromString(@"sharedWorkspace")];
  [workspace performSelector:NSSelectorFromString(@"activateFileViewerSelectingURLs:")
                  withObject:@[ url ]];
#endif
}

void xe_host_hide_pointer_until_moved(BOOL hide) {
#if TARGET_OS_MACCATALYST  // NSCursor is AppKit's.
  Class cursor = NSClassFromString(@"NSCursor");
  using SetHidden = void (*)(id, SEL, BOOL);
  reinterpret_cast<SetHidden>([cursor methodForSelector:NSSelectorFromString(
      @"setHiddenUntilMouseMoves:")])(cursor, NSSelectorFromString(@"setHiddenUntilMouseMoves:"),
                                      hide);
#endif
}
