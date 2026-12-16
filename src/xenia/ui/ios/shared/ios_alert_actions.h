/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_SHARED_IOS_ALERT_ACTIONS_H_
#define XENIA_UI_IOS_SHARED_IOS_ALERT_ACTIONS_H_

#ifdef __OBJC__

#import <UIKit/UIKit.h>

// Lets a controller answer an alert the way a tap does, running the handler of
// the action it picks rather than dismissing the alert bare, which strands
// whoever waits on that handler. UIAlertAction keeps its handler private, so
// every action records its own when it is created.

// What B runs, for an alert without a cancel-style action.
void XeniaAlertSetCancelHandler(UIAlertController* alert, void (^handler)(void));
// Marks an alert a guest thread waits on, so leaving the game cancels it.
void XeniaAlertMarkGuestPrompt(UIAlertController* alert);

// Dismisses the alert, then runs the action's handler, as a tap does.
void XeniaAlertPerformAction(UIAlertController* alert, UIAlertAction* action);
// A: the preferred action, else the first enabled one that does not cancel.
void XeniaAlertAccept(UIAlertController* alert);
// B: the cancel handler, else the cancel-style action, else a bare dismiss.
void XeniaAlertCancel(UIAlertController* alert);
// Moves the preferred action by delta through the enabled actions, wrapping.
void XeniaAlertMoveSelection(UIAlertController* alert, NSInteger delta);

// A menu as an alert a controller can answer: a Mac's pop-up and pull-down menus are AppKit menus
// a controller can't move through. One button per choice, the current one ticked, the choices'
// subtitles in the message under the menu's title; a submenu opens as an alert of its own. |title|
// heads the alert (the menu's own title when nil); |sender| is what the choices run from.
void XeniaPresentMenuAsAlert(UIMenu* menu, NSString* title, UIViewController* presenter, id sender);
// A controller's A on a control, as a click: a switch flips, a field takes the keyboard, a button
// whose click opens a menu opens it as an alert (above), any other control is pressed.
void XeniaActivateControlForController(UIControl* control, UIViewController* presenter);

// The view controller on top of root's presentation chain.
UIViewController* XeniaTopPresenter(UIViewController* root);
// Presents a prompt a guest thread waits on, from the top of root's chain, and
// marks it a guest prompt if it is an alert. When UIKit doesn't show it (no
// window, or another presentation still in flight), runs failed instead, so
// the waiting thread isn't left waiting for an answer that can't come.
void XeniaPresentGuestPrompt(UIViewController* root, UIViewController* prompt,
                             void (^failed)(void));

// Cancels every guest prompt presented above root. Main thread only.
void XeniaCancelGuestAlerts(UIViewController* root);

// Keeps the field's text to at most max_length UTF-16 units, the guest buffer
// it goes into, rather than cutting it off silently on the way in.
void XeniaLimitTextFieldLength(UITextField* field, NSUInteger max_length);

#endif  // __OBJC__

#endif  // XENIA_UI_IOS_SHARED_IOS_ALERT_ACTIONS_H_
