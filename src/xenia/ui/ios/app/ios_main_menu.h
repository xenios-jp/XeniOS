/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_APP_IOS_MAIN_MENU_H_
#define XENIA_UI_IOS_APP_IOS_MAIN_MENU_H_

// Sets up the main menu: the menu bar on a Mac and an iPad, and the shortcuts a hardware
// keyboard lists. Once, as the app launches. Its commands are handled by XeniaViewController.
void XeniaInstallMainMenu();

#ifdef __OBJC__
#import <UIKit/UIKit.h>
// The running game's players and the controllers (and keyboard) each one plays with: Game ▸
// Controllers in the menu bar and the in-game menu's Controllers button. Read when it opens.
UIMenuElement* XeniaControllersMenuElement();
NSArray<UIMenuElement*>* XeniaControllersMenuChildren();
// The same, read now: for a button whose menu is set as it shows.
UIMenu* XeniaControllersMenu();
#endif

#endif  // XENIA_UI_IOS_APP_IOS_MAIN_MENU_H_
