/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/app/ios_lifecycle_observer.h"

#import <UIKit/UIKit.h>

#include "xenia/base/logging.h"
#include "xenia/ui/ios/app/ios_lifecycle_audio_session.h"
#include "xenia/ui/ios/app/windowed_app_context_ios.h"
#import "xenia/ui/ios/shared/ios_background_refresh.h"
#import "xenia/ui/ios/shared/ios_host_capabilities.h"
#import "xenia/ui/ios/shared/ios_system_link.h"

namespace {

using xe::ui::IOSWindowedAppContext;
using Reason = IOSWindowedAppContext::EmulationPauseReason;

// How long the background task waits for the pause to settle. iOS gives a
// background task roughly 30 s, but the GPU should drain in milliseconds; a
// wedged emulator must not keep the app alive any longer than this.
constexpr int64_t kSettleTimeoutNs = 4 * NSEC_PER_SEC;

}  // namespace

@interface XeniaLifecycleObserver : NSObject {
  IOSWindowedAppContext* _context;
  UIBackgroundTaskIdentifier _task;
}
- (instancetype)initWithContext:(IOSWindowedAppContext*)context;
- (void)stop;
@end

@implementation XeniaLifecycleObserver

- (instancetype)initWithContext:(IOSWindowedAppContext*)context {
  if ((self = [super init])) {
    _context = context;
    _task = UIBackgroundTaskInvalid;
    NSNotificationCenter* center = [NSNotificationCenter defaultCenter];
    [center addObserver:self
               selector:@selector(sceneWillDeactivate:)
                   name:UISceneWillDeactivateNotification
                 object:nil];
    [center addObserver:self
               selector:@selector(sceneDidEnterBackground:)
                   name:UISceneDidEnterBackgroundNotification
                 object:nil];
    [center addObserver:self
               selector:@selector(sceneWillEnterForeground:)
                   name:UISceneWillEnterForegroundNotification
                 object:nil];
    [center addObserver:self
               selector:@selector(sceneDidActivate:)
                   name:UISceneDidActivateNotification
                 object:nil];
    if (xe_host_is_mac()) {
      // AppKit's own notifications, by name, as a Catalyst app doesn't link AppKit.
      for (NSString* name in @[
             @"NSApplicationDidHideNotification", @"NSApplicationDidUnhideNotification",
             @"NSApplicationDidChangeOcclusionStateNotification",
             @"NSWindowDidMiniaturizeNotification", @"NSWindowDidDeminiaturizeNotification"
           ]) {
        [center addObserver:self selector:@selector(macVisibilityChanged:) name:name object:nil];
      }
    }
  }
  return self;
}

// A Mac's app is out of sight when hidden, when its windows are all covered or off the screen
// (occlusion), or when every window is minimized. Not when it is merely inactive: macOS puts the
// scene in the background as soon as another app is clicked, with the window still in view.
- (BOOL)macAppVisible {
  id app = [NSClassFromString(@"NSApplication") valueForKey:@"sharedApplication"];
  if (!app) {
    return YES;
  }
  if ([[app valueForKey:@"hidden"] boolValue]) {
    return NO;
  }
  // NSApplicationOcclusionStateVisible.
  constexpr NSUInteger kOcclusionStateVisible = 1u << 1;
  if (!([[app valueForKey:@"occlusionState"] unsignedIntegerValue] & kOcclusionStateVisible)) {
    return NO;
  }
  for (id window in [app valueForKey:@"windows"]) {
    if ([[window valueForKey:@"visible"] boolValue] &&
        ![[window valueForKey:@"miniaturized"] boolValue]) {
      return YES;
    }
  }
  return NO;
}

- (void)macVisibilityChanged:(NSNotification*)notification {
  if (!_context) {
    return;
  }
  const BOOL visible = [self macAppVisible];
  // A game playing System Link with others keeps running out of sight: paused, it stops answering
  // them, and their games drop it (Halo: Reach while readying a map).
  const BOOL linked = !visible && xe_ios_system_link_snapshot().others > 0;
  XELOGI("Mac lifecycle: {} ({}){}", visible ? "visible" : "out of sight",
         notification.name.UTF8String, linked ? ", kept running for System Link" : "");
  _context->SetEmulationPaused(Reason::kBackground, !visible && !linked);
}

- (void)stop {
  [[NSNotificationCenter defaultCenter] removeObserver:self];
  _context = nullptr;
  [self endTask];
}

- (void)dealloc {
  [self stop];
  [super dealloc];
}

- (void)endTask {
  if (_task != UIBackgroundTaskInvalid) {
    UIBackgroundTaskIdentifier task = _task;
    _task = UIBackgroundTaskInvalid;
    [[UIApplication sharedApplication] endBackgroundTask:task];
  }
}

// Keeps the app running until the pause requested just before this call has
// taken effect (or the timeout passes).
- (void)holdBackgroundTaskUntilSettled {
  if (!_context) {
    return;
  }
  if (_task == UIBackgroundTaskInvalid) {
    _task = [[UIApplication sharedApplication]
        beginBackgroundTaskWithName:@"xenia.pause-emulation"
                  expirationHandler:^{
                    [self endTask];
                  }];
  }
  if (_task == UIBackgroundTaskInvalid) {
    return;
  }
  const UIBackgroundTaskIdentifier task = _task;
  [self retain];
  _context->RunWhenEmulationPauseSettled([self, task]() {
    if (_task == task) {
      [self endTask];
    }
    [self release];
  });
  [self retain];
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, kSettleTimeoutNs), dispatch_get_main_queue(), ^{
    if (_task == task) {
      XELOGW("iOS lifecycle: emulation pause did not settle in time; ending background task");
      [self endTask];
    }
    [self release];
  });
}

- (void)sceneWillDeactivate:(NSNotification*)notification {
  if (!_context) {
    return;
  }
  XELOGI("iOS lifecycle: scene will deactivate");
  // A Mac window deactivates whenever another app is clicked, and a game there keeps running
  // beside other windows; it pauses when out of sight (macVisibilityChanged:).
  if (xe_host_is_mac()) {
    return;
  }
  _context->SetEmulationPaused(Reason::kInactive, true);
  [self holdBackgroundTaskUntilSettled];
}

- (void)sceneDidEnterBackground:(NSNotification*)notification {
  if (!_context) {
    return;
  }
  XELOGI("iOS lifecycle: scene entered background");
  xe_ios_background_refresh_schedule();
  xe::ui::IOSAudioSessionNoteBackgrounded();
  if (xe_host_is_mac()) {
    // Also on plain deactivation, window still in view; what is out of sight pauses instead.
    [self macVisibilityChanged:notification];
    return;
  }
  _context->SetEmulationPaused(Reason::kBackground, true);
  [self holdBackgroundTaskUntilSettled];
}

- (void)sceneWillEnterForeground:(NSNotification*)notification {
  if (!_context) {
    return;
  }
  XELOGI("iOS lifecycle: scene will enter foreground");
  if (xe_host_is_mac()) {
    [self macVisibilityChanged:notification];
    return;
  }
  _context->SetEmulationPaused(Reason::kBackground, false);
}

- (void)sceneDidActivate:(NSNotification*)notification {
  if (!_context) {
    return;
  }
  XELOGI("iOS lifecycle: scene did activate");
  xe::ui::IOSAudioSessionRestoreIfNeeded("scene became active");
  _context->SetEmulationPaused(Reason::kInactive, false);
}

@end

namespace xe {
namespace ui {

namespace {
XeniaLifecycleObserver* g_observer = nil;
}  // namespace

void IOSLifecycleObserverInstall(IOSWindowedAppContext* context) {
  if (g_observer || !context) {
    return;
  }
  g_observer = [[XeniaLifecycleObserver alloc] initWithContext:context];
}

void IOSLifecycleObserverRemove() {
  if (!g_observer) {
    return;
  }
  [g_observer stop];
  [g_observer release];
  g_observer = nil;
}

}  // namespace ui
}  // namespace xe
