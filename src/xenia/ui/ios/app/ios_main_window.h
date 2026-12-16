/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_APP_IOS_MAIN_WINDOW_H_
#define XENIA_UI_IOS_APP_IOS_MAIN_WINDOW_H_

#import <UIKit/UIKit.h>

// The app's one window as a Mac window: its first size, its smallest size and a
// unified title bar whose toolbar UIKit builds from the Library's navigation
// item (its title, search and buttons). Nothing changes on iPhone and iPad.
void XeniaConfigureMainWindowScene(UIWindowScene* scene);

// The window's root view controller for |library| (the app's main view
// controller): on a Mac a navigation controller holding it, so its navigation
// item becomes the window's toolbar; on iPhone and iPad |library| itself.
// Autoreleased (|library| when it is returned).
UIViewController* XeniaNewMainWindowRootController(UIViewController* library);

// The main view controller inside |root| (the window's root view controller).
UIViewController* XeniaMainWindowLibraryController(UIViewController* root);

// A game fills the Mac window without a title bar or toolbar over it; the
// Library's come back when it ends. Nothing on iPhone and iPad.
void XeniaMainWindowSetGameRunning(UIViewController* library,
                                   BOOL game_running);

#endif  // XENIA_UI_IOS_APP_IOS_MAIN_WINDOW_H_
