/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/app/ios_main_window.h"

#if TARGET_OS_MACCATALYST
// The Library's window on a Mac: a navigation controller only so that its one page's navigation
// item is the window's toolbar. Everything a root controller is asked goes to that page.
@interface XeniaMainNavigationController : UINavigationController
@end

@implementation XeniaMainNavigationController
- (UIViewController*)childViewControllerForStatusBarStyle {
  return self.topViewController;
}
- (UIViewController*)childViewControllerForStatusBarHidden {
  return self.topViewController;
}
- (UIViewController*)childViewControllerForHomeIndicatorAutoHidden {
  return self.topViewController;
}
- (UIViewController*)childViewControllerForScreenEdgesDeferringSystemGestures {
  return self.topViewController;
}
- (UIViewController*)childViewControllerForPointerLock {
  return self.topViewController;
}
- (UIInterfaceOrientationMask)supportedInterfaceOrientations {
  return self.topViewController ? self.topViewController.supportedInterfaceOrientations
                                : UIInterfaceOrientationMaskAll;
}
@end

namespace {

// Mac points. The minimum still fits the library header on one line; the first size shows a 720p
// game with room to spare.
constexpr CGFloat kMinimumWidth = 900.0;
constexpr CGFloat kMinimumHeight = 600.0;
constexpr CGFloat kFirstWidth = 1280.0;
constexpr CGFloat kFirstHeight = 800.0;

// The window remembers its own frame after the first launch; this only places it once.
NSString* const kMainWindowSizedKey = @"XeniaMacMainWindowSized";

}  // namespace
#endif

void XeniaConfigureMainWindowScene(UIWindowScene* scene) {
  // At compile time: the titlebar and the window's system frame exist only in Mac Catalyst.
#if TARGET_OS_MACCATALYST
  scene.sizeRestrictions.minimumSize = CGSizeMake(kMinimumWidth, kMinimumHeight);

  // The Library's unified toolbar comes from its navigation item
  // (XeniaNewMainWindowRootController); a running game hides it (XeniaMainWindowSetGameRunning).
  UITitlebar* titlebar = scene.titlebar;
  titlebar.titleVisibility = UITitlebarTitleVisibilityVisible;
  titlebar.toolbarStyle = UITitlebarToolbarStyleUnified;
  titlebar.toolbar = nil;
  titlebar.separatorStyle = UITitlebarSeparatorStyleNone;

  NSUserDefaults* defaults = [NSUserDefaults standardUserDefaults];
  if (![defaults boolForKey:kMainWindowSizedKey]) {
    // AppKit places the new window itself, after the scene connects; the first size is asked for
    // once the scene is active.
    NSNotificationCenter* center = [NSNotificationCenter defaultCenter];
    __block id observer = [center
        addObserverForName:UISceneDidActivateNotification
                    object:scene
                     queue:[NSOperationQueue mainQueue]
                usingBlock:^(NSNotification* notification) {
                  [center removeObserver:observer];
                  UIWindowScene* active_scene = (UIWindowScene*)notification.object;
                  CGRect frame = active_scene.effectiveGeometry.systemFrame;
                  frame.origin.x += (frame.size.width - kFirstWidth) * 0.5;
                  frame.origin.y += (frame.size.height - kFirstHeight) * 0.5;
                  frame.size = CGSizeMake(kFirstWidth, kFirstHeight);
                  UIWindowSceneGeometryPreferencesMac* preferences =
                      [[[UIWindowSceneGeometryPreferencesMac alloc] initWithSystemFrame:frame]
                          autorelease];
                  [active_scene requestGeometryUpdateWithPreferences:preferences errorHandler:nil];
                  [defaults setBool:YES forKey:kMainWindowSizedKey];
                }];
  }
#else
  (void)scene;
#endif
}

UIViewController* XeniaNewMainWindowRootController(UIViewController* library) {
#if TARGET_OS_MACCATALYST
  return [[[XeniaMainNavigationController alloc] initWithRootViewController:library] autorelease];
#else
  return library;
#endif
}

UIViewController* XeniaMainWindowLibraryController(UIViewController* root) {
  if ([root isKindOfClass:[UINavigationController class]]) {
    return ((UINavigationController*)root).viewControllers.firstObject;
  }
  return root;
}

void XeniaMainWindowSetGameRunning(UIViewController* library, BOOL game_running) {
#if TARGET_OS_MACCATALYST
  UITitlebar* titlebar = library.view.window.windowScene.titlebar;
  if (!titlebar) {
    return;
  }
  // Catalyst bridges the navigation bar to a native toolbar. Removing the bar
  // during launch can tear down hosted views in the middle of layout. Leave
  // the library's navigation hierarchy intact and override the toolbar for
  // the duration of the game. A nil toolbar restores UIKit's automatic one.
  if (game_running) {
    // A toolbar search field lives in a separate window. End the search
    // presentation before switching toolbars so it cannot take game input.
    UISearchController* search = library.navigationItem.searchController;
    [search.searchBar.searchTextField resignFirstResponder];
    search.active = NO;
    NSToolbar* toolbar = [[[NSToolbar alloc] initWithIdentifier:@"XeniaGameToolbar"] autorelease];
    titlebar.toolbar = toolbar;
    toolbar.visible = NO;
    titlebar.titleVisibility = UITitlebarTitleVisibilityHidden;
  } else {
    titlebar.titleVisibility = UITitlebarTitleVisibilityVisible;
    titlebar.toolbar = nil;
  }
#else
  (void)library;
  (void)game_running;
#endif
}
