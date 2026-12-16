/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_TOUCH_CONTROL_SHELL_VIEW_IOS_H_
#define XENIA_UI_IOS_TOUCH_CONTROL_SHELL_VIEW_IOS_H_

#import <UIKit/UIKit.h>

#include "xenia/hid/touch/touch_layout_ios.h"

@interface XeniaTouchControlShellView : UIView

// Whether buttons are pieces of the system's live glass (the default) or painted stand-ins.
// Set before controls are made, or apply their definitions again after.
+ (void)setLiveGlassEnabled:(BOOL)enabled;
// With it on, the glass is drawn by the presenter into the game's own picture
// (metal_touch_glass.h) and the shells only keep their outlines and marks.
- (void)setDrawnGlass:(BOOL)drawn;
// The glass under this control, in |view|'s points; NO when it has none.
- (BOOL)drawnGlassRect:(CGRect*)rect
                radius:(CGFloat*)radius
                 shade:(CGFloat*)shade
                inView:(UIView*)view;
- (void)updateLiveGlass;
- (instancetype)initWithControl:(const xe::hid::touch::IOSTouchControlDefinition&)control;
- (void)applyControlDefinition:(const xe::hid::touch::IOSTouchControlDefinition&)control;
- (void)setBehaviorAnnotationsVisible:(BOOL)visible;
- (void)setTouchActive:(BOOL)active;
- (void)setConflictHighlighted:(BOOL)highlighted;
// When YES, the shell suppresses all visible chrome (fill, border, label).
// Used for full-screen Look swipe zones during gameplay so the player's view
// of the game isn't obscured. The shell still receives touches.
- (void)setChromeSuppressed:(BOOL)suppressed;

@end

#endif  // XENIA_UI_IOS_TOUCH_CONTROL_SHELL_VIEW_IOS_H_
