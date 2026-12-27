/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_TOUCH_TOUCH_OVERLAY_EDIT_CHROME_IOS_H_
#define XENIA_UI_IOS_TOUCH_TOUCH_OVERLAY_EDIT_CHROME_IOS_H_

#ifdef __OBJC__

#import <UIKit/UIKit.h>

#include "xenia/hid/touch/touch_layout_ios.h"
#import "xenia/ui/ios/touch/touch_edit_panel_ios.h"

@class XeniaTouchLayoutLibraryItem;
@class XeniaIOSTouchLayoutUICoordinator;

namespace xe::ui::ios::touch_overlay {

struct TouchOverlayEditChromeState {
  bool editing_enabled = false;
  bool showing_layout_library = false;
  bool has_selected_control = false;
  bool can_duplicate_selected_control = false;
  xe::hid::touch::IOSTouchControlDefinition selected_control;
};

}  // namespace xe::ui::ios::touch_overlay

@interface XeniaTouchOverlayEditChromeIOS : UIView

@property(nonatomic, readonly) XeniaTouchEditPanel* editPanel;

- (instancetype)initWithActions:(id<XeniaTouchEditActions>)actions
              layoutCoordinator:(XeniaIOSTouchLayoutUICoordinator*)coordinator;
- (void)applyState:(const xe::ui::ios::touch_overlay::TouchOverlayEditChromeState&)state;
- (CGFloat)preferredHeightForWidth:(CGFloat)width
                   availableHeight:(CGFloat)availableHeight
                            margin:(CGFloat)margin;
- (UIView*)interactiveHitTestForOverlayPoint:(CGPoint)point
                                       event:(UIEvent*)event
                                      inView:(UIView*)overlayView;
- (void)setLayoutLibraryItems:(NSArray<XeniaTouchLayoutLibraryItem*>*)items
         currentLayoutLocalID:(NSString*)currentLayoutLocalID;

@end

#endif  // __OBJC__

#endif  // XENIA_UI_IOS_TOUCH_TOUCH_OVERLAY_EDIT_CHROME_IOS_H_
