/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/shared/ios_idle_timer.h"

#import <UIKit/UIKit.h>

#import "xenia/ui/ios/shared/ios_host_capabilities.h"

namespace {

// Main thread only.
NSMutableSet<NSString*>* IdleTimerHolders() {
  static NSMutableSet<NSString*>* holders = [[NSMutableSet alloc] init];
  return holders;
}

void UpdateIdleTimerHolder(NSString* holder, BOOL hold) {
  if (!holder) {
    return;
  }
  NSString* holder_copy = [holder copy];
  void (^update)(void) = ^{
    NSMutableSet<NSString*>* holders = IdleTimerHolders();
    if (hold) {
      [holders addObject:holder_copy];
    } else {
      [holders removeObject:holder_copy];
    }
    const BOOL held = holders.count != 0;
    [UIApplication sharedApplication].idleTimerDisabled = held;
    // A Mac app's idleTimerDisabled keeps nothing awake (pmset shows no assertion), so a Mac holds
    // a display-sleep activity instead, as desktop apps do.
    static id<NSObject> mac_activity = nil;
    if (xe_host_is_mac() && held != (mac_activity != nil)) {
      if (held) {
        mac_activity = [[NSProcessInfo.processInfo
            beginActivityWithOptions:NSActivityIdleDisplaySleepDisabled
                              reason:@"A game or a long task is running"] retain];
      } else {
        [NSProcessInfo.processInfo endActivity:mac_activity];
        [mac_activity release];
        mac_activity = nil;
      }
    }
    [holder_copy release];
  };
  if ([NSThread isMainThread]) {
    update();
  } else {
    dispatch_async(dispatch_get_main_queue(), update);
  }
}

}  // namespace

void xe_ios_idle_timer_hold(NSString* holder) { UpdateIdleTimerHolder(holder, YES); }

void xe_ios_idle_timer_release(NSString* holder) { UpdateIdleTimerHolder(holder, NO); }
