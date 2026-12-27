/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_TOUCH_TOUCH_EDIT_COMMAND_BAR_IOS_H_
#define XENIA_UI_IOS_TOUCH_TOUCH_EDIT_COMMAND_BAR_IOS_H_

#ifdef __OBJC__

#import <UIKit/UIKit.h>

#import "xenia/ui/ios/touch/touch_edit_panel_ios.h"

@class XeniaIOSTouchLayoutUICoordinator;

// The editor's bar: layouts, undo and redo, the grid, adding a control and Done.
@interface XeniaTouchEditCommandBar : UIView

- (instancetype)initWithActions:(id<XeniaTouchEditActions>)actions
              layoutCoordinator:(XeniaIOSTouchLayoutUICoordinator*)coordinator;

// Suggested fixed height for a manual-frame host.
+ (CGFloat)preferredHeight;
- (CGFloat)preferredWidth;

// State the host pushes in from the active overlay/editor model.
- (void)setLayoutName:(NSString*)name;
- (void)setCanUndo:(BOOL)canUndo canRedo:(BOOL)canRedo;
- (void)setGridActive:(BOOL)active;
- (void)setAddMenu:(UIMenu*)menu;

@end

#endif  // __OBJC__

#endif  // XENIA_UI_IOS_TOUCH_TOUCH_EDIT_COMMAND_BAR_IOS_H_
