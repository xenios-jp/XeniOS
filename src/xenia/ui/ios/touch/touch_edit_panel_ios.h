/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_TOUCH_TOUCH_EDIT_PANEL_IOS_H_
#define XENIA_UI_IOS_TOUCH_TOUCH_EDIT_PANEL_IOS_H_

#ifdef __OBJC__

#import <UIKit/UIKit.h>

#include "xenia/hid/touch/touch_layout_ios.h"

// What the editor's panels and bar can do with the selected control and the layout.
@protocol XeniaTouchEditActions <NSObject>
- (void)editPanelDidToggleExpansion;
- (void)beginSelectedControlOpacityChange;
- (void)setSelectedControlOpacity:(float)opacity;
- (void)endSelectedControlOpacityChange;
- (void)setSelectedControlTintStyle:(xe::hid::touch::IOSTouchTintStyle)tint_style;
- (void)setSelectedControlShape:(xe::hid::touch::IOSTouchControlShape)shape;
- (void)presentLabelRenameAlert;
- (void)setSelectedControlLabelHidden:(BOOL)hidden;
- (void)resetSelectedControlLabel;
- (void)setSelectedControlAction:(xe::hid::touch::IOSTouchAction)action;
- (void)setSelectedControlDragOutput:(xe::hid::touch::IOSTouchAnalogOutput)output;
- (void)setSelectedControlBehaviorTrigger:(xe::hid::touch::IOSTouchInteractionTrigger)trigger;
- (void)setSelectedControlBehaviorAction:(xe::hid::touch::IOSTouchAction)action;
- (void)setSelectedControlBehaviorAnalogOutput:(xe::hid::touch::IOSTouchAnalogOutput)output;
- (void)setSelectedControlSecondaryBehaviorTrigger:
            (xe::hid::touch::IOSTouchInteractionTrigger)trigger
                                            action:(xe::hid::touch::IOSTouchAction)action
                                      analogOutput:(xe::hid::touch::IOSTouchAnalogOutput)output;
- (void)clearSelectedControlExtras;
- (void)toggleSelectedControlMoveDpadRing;
- (void)presentAnalogTuningPanel;
- (void)adjustSelectedControlSizeByScale:(float)scale;
- (void)mirrorSelectedControlHorizontally;
- (void)beginMatchSizePicker;
- (void)duplicateSelectedControl;
- (void)deleteSelectedControl;
- (void)undoEditLayoutChange;
- (void)redoEditLayoutChange;
- (void)toggleEditGrid;
- (void)hideLayoutLibrary;
- (void)finishEditing;
@end

// The selected control's panel: a pill with the common actions beside the control, and a page of
// its appearance, behavior and feel when expanded.
@interface XeniaTouchEditPanel : UIView

@property(nonatomic, assign) id<XeniaTouchEditActions> actions;
@property(nonatomic, readonly, getter=isExpanded) BOOL expanded;

- (instancetype)initWithActions:(id<XeniaTouchEditActions>)actions;
- (void)applyControl:(const xe::hid::touch::IOSTouchControlDefinition&)control;
- (void)clearControl;
- (void)setDuplicateAvailable:(BOOL)available;

// Height the host should give the panel at the current width / expansion state.
- (CGFloat)preferredHeightForWidth:(CGFloat)width;

@end

#endif  // __OBJC__

#endif  // XENIA_UI_IOS_TOUCH_TOUCH_EDIT_PANEL_IOS_H_
