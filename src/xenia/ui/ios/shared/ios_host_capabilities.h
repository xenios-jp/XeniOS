/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_SHARED_IOS_HOST_CAPABILITIES_H_
#define XENIA_UI_IOS_SHARED_IOS_HOST_CAPABILITIES_H_

#import <Foundation/Foundation.h>

// What the device the app runs on can do, for the places where an iPhone or iPad assumption is
// wrong on a Mac. Not for layout, which follows size classes on every host. Runtime checks, so a
// call site reads as a plain if; compile-time checks are only for APIs one side lacks.

// The app runs on a Mac (Mac Catalyst).
bool xe_host_is_mac(void);
// The device's screen takes touches, so touch controls can stand in for a controller.
bool xe_host_has_touch_screen(void);
// JIT needs a helper (StikDebug, SideStore) to enable it; a Mac app has it through its entitlement.
bool xe_host_needs_jit_helper(void);
// A hardware keyboard is there to play with: always on a Mac, and on an iPhone or iPad while one
// is connected (GCKeyboard; GCKeyboardDidConnectNotification and ...Disconnect... tell of changes).
bool xe_host_has_hardware_keyboard(void);
// The device's kind as people call it in text: "iPhone", "iPad" or "Mac".
NSString* xe_host_device_noun(void);

// Opens a Finder window with |url| selected. Mac only; does nothing elsewhere.
void xe_host_reveal_in_finder(NSURL* url);

// Hides the Mac's pointer until the mouse next moves (YES), or shows it now (NO). Mac only.
void xe_host_hide_pointer_until_moved(BOOL hide);

#endif  // XENIA_UI_IOS_SHARED_IOS_HOST_CAPABILITIES_H_
