/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/touch/touch_control_shell_view_ios.h"

#include <algorithm>
#include <cmath>

#import "xenia/ui/ios/shared/ios_theme.h"
#import "xenia/ui/ios/shared/ios_theme_controls.h"
#include "xenia/ui/ios/touch/touch_overlay_style_ios.h"

namespace {

xe::hid::touch::IOSTouchAnalogOutput EffectiveShellDragOutput(
    const xe::hid::touch::IOSTouchControlDefinition& control) {
  if (control.drag_output != xe::hid::touch::IOSTouchAnalogOutput::kNone) {
    return control.drag_output;
  }
  if (control.enables_relative_look) {
    return xe::hid::touch::IOSTouchAnalogOutput::kLook;
  }
  if (control.type == xe::hid::touch::IOSTouchControlType::kLookSwipeZone) {
    return control.action == xe::hid::touch::IOSTouchAction::kMove
               ? xe::hid::touch::IOSTouchAnalogOutput::kMove
               : xe::hid::touch::IOSTouchAnalogOutput::kLook;
  }
  return xe::hid::touch::IOSTouchAnalogOutput::kNone;
}

xe::hid::touch::IOSTouchAnalogOutput EffectiveShellBehaviorAnalogOutput(
    const xe::hid::touch::IOSTouchInteractionBehavior& behavior) {
  if (behavior.analog_output != xe::hid::touch::IOSTouchAnalogOutput::kNone) {
    return behavior.analog_output;
  }
  return behavior.enables_relative_look ? xe::hid::touch::IOSTouchAnalogOutput::kLook
                                        : xe::hid::touch::IOSTouchAnalogOutput::kNone;
}

NSString* XeniaTouchShortActionName(xe::hid::touch::IOSTouchAction action) {
  using xe::hid::touch::IOSTouchAction;
  switch (action) {
    case IOSTouchAction::kNone:
      return NSLocalizedString(@"Off", @"Very short badge on a touch control: action is off");
    case IOSTouchAction::kMove:
      return NSLocalizedString(@"Mv", @"Very short badge on a touch control: Move");
    case IOSTouchAction::kLook:
      return NSLocalizedString(@"Lk", @"Very short badge on a touch control: Look");
    case IOSTouchAction::kPauseMenu:
      return NSLocalizedString(@"P", @"Very short badge on a touch control: Pause");
    case IOSTouchAction::kButtonA:
      return @"A";
    case IOSTouchAction::kButtonB:
      return @"B";
    case IOSTouchAction::kButtonX:
      return @"X";
    case IOSTouchAction::kButtonY:
      return @"Y";
    case IOSTouchAction::kLeftBumper:
      return @"LB";
    case IOSTouchAction::kRightBumper:
      return @"RB";
    case IOSTouchAction::kLeftTrigger:
      return @"LT";
    case IOSTouchAction::kRightTrigger:
      return @"RT";
    case IOSTouchAction::kBack:
      return NSLocalizedString(@"Bk", @"Very short badge on a touch control: Back button");
    case IOSTouchAction::kStart:
      return NSLocalizedString(@"St", @"Very short badge on a touch control: Start button");
    case IOSTouchAction::kLeftThumb:
      return @"LS";
    case IOSTouchAction::kRightThumb:
      return @"RS";
    case IOSTouchAction::kDpadUp:
      return @"DU";
    case IOSTouchAction::kDpadDown:
      return @"DD";
    case IOSTouchAction::kDpadLeft:
      return @"DL";
    case IOSTouchAction::kDpadRight:
      return @"DR";
  }
  return NSLocalizedString(@"Ctrl",
                           @"Very short badge on a touch control: generic controller input");
}

NSString* XeniaTouchShortAnalogOutputName(
    xe::hid::touch::IOSTouchAnalogOutput output) {
  using xe::hid::touch::IOSTouchAnalogOutput;
  switch (output) {
    case IOSTouchAnalogOutput::kNone:
      return NSLocalizedString(@"Off",
                               @"Very short badge on a touch control: analog output is off");
    case IOSTouchAnalogOutput::kLook:
      return NSLocalizedString(@"Lk", @"Very short badge on a touch control: Look");
    case IOSTouchAnalogOutput::kMove:
      return NSLocalizedString(@"Mv", @"Very short badge on a touch control: Move");
  }
  return NSLocalizedString(@"Off", @"Very short badge on a touch control: analog output is off");
}

NSString* XeniaTouchBehaviorBadgeText(
    const xe::hid::touch::IOSTouchControlDefinition& control) {
  NSMutableArray<NSString*>* chips = [NSMutableArray arrayWithCapacity:3];
  const xe::hid::touch::IOSTouchAnalogOutput primary_output =
      EffectiveShellDragOutput(control);
  if (primary_output != xe::hid::touch::IOSTouchAnalogOutput::kNone &&
      control.type != xe::hid::touch::IOSTouchControlType::kMoveStick) {
    [chips addObject:[NSString stringWithFormat:@"D:%@",
                                                XeniaTouchShortAnalogOutputName(primary_output)]];
  }
  // The D-pad ring is visible on the stick itself; show hidden sprint-style
  // behavior first so the badge explains what users cannot otherwise see.
  const auto& behavior = control.secondary_behavior;
  if (behavior.trigger != xe::hid::touch::IOSTouchInteractionTrigger::kNone) {
    NSString* trigger = @"G";
    switch (behavior.trigger) {
      case xe::hid::touch::IOSTouchInteractionTrigger::kHold:
        trigger = @"H";
        break;
      case xe::hid::touch::IOSTouchInteractionTrigger::kHoldDrag:
        trigger = @"HD";
        break;
      case xe::hid::touch::IOSTouchInteractionTrigger::kDoubleTap:
        trigger = @"2x";
        break;
      case xe::hid::touch::IOSTouchInteractionTrigger::kDoubleTapForward:
        trigger = @"2xF";
        break;
      case xe::hid::touch::IOSTouchInteractionTrigger::kNone:
        trigger = @"";
        break;
    }
    if (behavior.action != xe::hid::touch::IOSTouchAction::kNone) {
      [chips addObject:[NSString stringWithFormat:@"%@:%@", trigger,
                                                  XeniaTouchShortActionName(behavior.action)]];
    }
    const xe::hid::touch::IOSTouchAnalogOutput secondary_output =
        EffectiveShellBehaviorAnalogOutput(behavior);
    if (secondary_output != xe::hid::touch::IOSTouchAnalogOutput::kNone) {
      [chips addObject:[NSString stringWithFormat:@"%@:%@", trigger,
                                                  XeniaTouchShortAnalogOutputName(
                                                      secondary_output)]];
    }
  }

  if (control.type == xe::hid::touch::IOSTouchControlType::kMoveStick &&
      control.move_with_dpad_ring) {
    [chips
        addObject:NSLocalizedString(@"DPad", @"Very short badge on a touch control: D-pad ring")];
  }

  if (!chips.count) {
    return @"";
  }
  if (chips.count > 1) {
    return [NSString stringWithFormat:@"%@+%lu", [chips objectAtIndex:0],
                                      static_cast<unsigned long>(chips.count - 1)];
  }
  return [chips firstObject];
}

// The look: each control an outline in its own colour (the pad's A, B, X and Y, mint and coral
// triggers, an amber Pause) round a piece of glass, a white word or letter in it, and the colour
// filling the piece under a finger. The glass is the system's live glass, which bends and shines
// with the game behind it; switched off, a painted piece stands in.
bool ShellUsesGlassLook(const xe::hid::touch::IOSTouchControlDefinition& control) {
  return control.type != xe::hid::touch::IOSTouchControlType::kLookSwipeZone;
}

BOOL g_shell_live_glass = YES;

// D-pad buttons read as arrows while the player has not named them (the built-in D-pads name
// theirs Up, Down, Left and Right).
NSString* ShellSymbolName(const xe::hid::touch::IOSTouchControlDefinition& control) {
  const std::string& label = control.label;
  const bool direction_word =
      label == "Up" || label == "Down" || label == "Left" || label == "Right";
  if ((!control.label_uses_default && !direction_word) || control.label_hidden ||
      control.type != xe::hid::touch::IOSTouchControlType::kActionButton) {
    return nil;
  }
  switch (control.action) {
    case xe::hid::touch::IOSTouchAction::kDpadUp:
      return @"chevron.up";
    case xe::hid::touch::IOSTouchAction::kDpadDown:
      return @"chevron.down";
    case xe::hid::touch::IOSTouchAction::kDpadLeft:
      return @"chevron.left";
    case xe::hid::touch::IOSTouchAction::kDpadRight:
      return @"chevron.right";
    default:
      return nil;
  }
}

// The control's own colour, or nil for plain white.
UIColor* ShellTint(const xe::hid::touch::IOSTouchControlDefinition& control) {
  if (control.tint_style == xe::hid::touch::IOSTouchTintStyle::kAuto &&
      control.type != xe::hid::touch::IOSTouchControlType::kPauseButton) {
    return nil;
  }
  return xe::ui::XeniaTouchOverlayAccentColor(control.tint_style, control.type);
}

bool ShellIsDpadKey(const xe::hid::touch::IOSTouchControlDefinition& control) {
  if (control.type != xe::hid::touch::IOSTouchControlType::kActionButton ||
      control.shape != xe::hid::touch::IOSTouchControlShape::kRoundedRect) {
    return false;
  }
  switch (control.action) {
    case xe::hid::touch::IOSTouchAction::kDpadUp:
    case xe::hid::touch::IOSTouchAction::kDpadDown:
    case xe::hid::touch::IOSTouchAction::kDpadLeft:
    case xe::hid::touch::IOSTouchAction::kDpadRight:
      return true;
    default:
      return false;
  }
}

UIColor* ShellMix(UIColor* color, UIColor* with, CGFloat amount) {
  CGFloat r0, g0, b0, a0, r1, g1, b1, a1;
  if (![color getRed:&r0 green:&g0 blue:&b0 alpha:&a0] || ![with getRed:&r1
                                                                  green:&g1
                                                                   blue:&b1
                                                                  alpha:&a1]) {
    return color;
  }
  return [UIColor colorWithRed:r0 + (r1 - r0) * amount
                         green:g0 + (g1 - g0) * amount
                          blue:b0 + (b1 - b0) * amount
                         alpha:1.0];
}

}  // namespace

@interface XeniaTouchControlShellView ()
@end

@implementation XeniaTouchControlShellView {
  CAGradientLayer* glass_fill_;
  CAShapeLayer* glass_fill_mask_;
  CAGradientLayer* glass_rim_;
  CAShapeLayer* glass_rim_mask_;
  CAGradientLayer* held_fill_;
  CAShapeLayer* held_fill_mask_;
  UIImageView* symbol_view_;
  // The live glass behind a control; nil while live glass is off.
  UIVisualEffectView* glass_view_;
  UILabel* label_;
  UILabel* behavior_badge_;
  xe::hid::touch::IOSTouchControlDefinition control_;
  BOOL touch_active_;
  BOOL conflict_highlighted_;
  CGFloat glass_radius_;
  // The glass is drawn into the game's picture (setDrawnGlass:).
  BOOL drawn_glass_;
  BOOL chrome_suppressed_;
  BOOL behavior_annotations_visible_;
  UIImageView* dpad_arrow_up_;
  UIImageView* dpad_arrow_down_;
  UIImageView* dpad_arrow_left_;
  UIImageView* dpad_arrow_right_;
}

- (instancetype)initWithControl:
    (const xe::hid::touch::IOSTouchControlDefinition&)control {
  if (!(self = [super initWithFrame:CGRectZero])) {
    return nil;
  }

  self.backgroundColor = [UIColor clearColor];
  self.userInteractionEnabled = NO;
  self.layer.borderWidth = 1.5;

  label_ = [[UILabel alloc] initWithFrame:CGRectZero];
  label_.backgroundColor = [UIColor clearColor];
  label_.textAlignment = NSTextAlignmentCenter;
  xe_apply_label_font(label_, UIFontTextStyleCaption1, 12.0,
                      UIFontWeightSemibold);
  label_.textColor = [[UIColor whiteColor] colorWithAlphaComponent:0.92];
  label_.adjustsFontSizeToFitWidth = YES;
  label_.minimumScaleFactor = 0.6f;
  [self addSubview:label_];

  behavior_badge_ = [[UILabel alloc] initWithFrame:CGRectZero];
  behavior_badge_.backgroundColor = [UIColor colorWithWhite:0.32f alpha:1.0f];
  behavior_badge_.textColor = [UIColor whiteColor];
  behavior_badge_.textAlignment = NSTextAlignmentCenter;
  behavior_badge_.numberOfLines = 1;
  behavior_badge_.adjustsFontSizeToFitWidth = YES;
  behavior_badge_.minimumScaleFactor = 0.45f;
  behavior_badge_.hidden = YES;
  behavior_badge_.userInteractionEnabled = NO;
  behavior_badge_.layer.cornerRadius = 9.0f;
  behavior_badge_.clipsToBounds = YES;
  xe_apply_label_font(behavior_badge_, UIFontTextStyleCaption2, 6.5,
                      UIFontWeightSemibold);
  [self addSubview:behavior_badge_];

  glass_fill_ = [[CAGradientLayer alloc] init];
  glass_fill_mask_ = [[CAShapeLayer alloc] init];
  glass_fill_.mask = glass_fill_mask_;
  held_fill_ = [[CAGradientLayer alloc] init];
  held_fill_mask_ = [[CAShapeLayer alloc] init];
  held_fill_.mask = held_fill_mask_;
  held_fill_.startPoint = CGPointMake(0.0, 0.0);
  held_fill_.endPoint = CGPointMake(1.0, 1.0);
  held_fill_.opacity = 0.0f;
  glass_rim_ = [[CAGradientLayer alloc] init];
  glass_rim_mask_ = [[CAShapeLayer alloc] init];
  glass_rim_mask_.fillColor = nil;
  glass_rim_mask_.strokeColor = [UIColor blackColor].CGColor;
  glass_rim_.mask = glass_rim_mask_;
  for (CALayer* layer in @[ glass_fill_, held_fill_, glass_rim_ ]) {
    layer.hidden = YES;
    [self.layer insertSublayer:layer atIndex:0];
  }
  // Fill under the held glow, the rim over both.
  [self.layer insertSublayer:held_fill_ above:glass_fill_];
  [self.layer insertSublayer:glass_rim_ above:held_fill_];

  symbol_view_ = [[UIImageView alloc] initWithFrame:CGRectZero];
  symbol_view_.contentMode = UIViewContentModeCenter;
  symbol_view_.userInteractionEnabled = NO;
  symbol_view_.hidden = YES;
  [self addSubview:symbol_view_];

  [self applyControlDefinition:control];
  return self;
}

- (void)dealloc {
  [glass_fill_ release];
  [glass_fill_mask_ release];
  [glass_rim_ release];
  [glass_rim_mask_ release];
  [held_fill_ release];
  [held_fill_mask_ release];
  [symbol_view_ release];
  [glass_view_ release];
  [dpad_arrow_right_ release];
  [dpad_arrow_left_ release];
  [dpad_arrow_down_ release];
  [dpad_arrow_up_ release];
  [behavior_badge_ release];
  [label_ release];
  [super dealloc];
}

- (void)ensureDpadArrowViews {
  if (dpad_arrow_up_) {
    return;
  }
  UIImageSymbolConfiguration* arrow_config =
      [UIImageSymbolConfiguration configurationWithPointSize:18.0
                                                      weight:UIImageSymbolWeightBold];
  UIImage* up_image =
      [UIImage systemImageNamed:@"chevron.up" withConfiguration:arrow_config];
  UIImage* down_image =
      [UIImage systemImageNamed:@"chevron.down" withConfiguration:arrow_config];
  UIImage* left_image =
      [UIImage systemImageNamed:@"chevron.left" withConfiguration:arrow_config];
  UIImage* right_image =
      [UIImage systemImageNamed:@"chevron.right" withConfiguration:arrow_config];
  dpad_arrow_up_ = [[UIImageView alloc] initWithImage:up_image];
  dpad_arrow_down_ = [[UIImageView alloc] initWithImage:down_image];
  dpad_arrow_left_ = [[UIImageView alloc] initWithImage:left_image];
  dpad_arrow_right_ = [[UIImageView alloc] initWithImage:right_image];
  for (UIImageView* arrow in
       @[ dpad_arrow_up_, dpad_arrow_down_, dpad_arrow_left_, dpad_arrow_right_ ]) {
    arrow.contentMode = UIViewContentModeCenter;
    arrow.userInteractionEnabled = NO;
    arrow.alpha = 0.85f;
    arrow.tintColor = [[UIColor whiteColor] colorWithAlphaComponent:0.92];
    arrow.hidden = YES;
    [self addSubview:arrow];
  }
}

- (BOOL)isMoveDpadComboControl {
  return control_.type == xe::hid::touch::IOSTouchControlType::kMoveStick &&
         control_.move_with_dpad_ring;
}

- (void)applyControlDefinition:
    (const xe::hid::touch::IOSTouchControlDefinition&)control {
  control_ = control;

  NSString* label_text = xe::ui::XeniaTouchVisibleControlLabelText(control_, NO);
  NSString* symbol_name = ShellSymbolName(control_);
  if (symbol_name) {
    label_text = @"";
  }
  symbol_view_.image = symbol_name ? [UIImage systemImageNamed:symbol_name] : nil;
  symbol_view_.hidden = chrome_suppressed_ || !symbol_name;
  label_.text = label_text;
  label_.hidden = chrome_suppressed_ || label_text.length == 0;
  // A control that also does something on hold, double tap or drag carries one small mark; the
  // inspector says what. Coded chips like "2xF:LS+1" meant nothing to players.
  if (control_.type != xe::hid::touch::IOSTouchControlType::kLookSwipeZone &&
      XeniaTouchBehaviorBadgeText(control_).length) {
    UIImage* glyph = [UIImage
        systemImageNamed:@"hand.tap.fill"
        withConfiguration:[UIImageSymbolConfiguration
                              configurationWithPointSize:9.0
                                                  weight:UIImageSymbolWeightSemibold]];
    NSTextAttachment* attachment = [NSTextAttachment
        textAttachmentWithImage:[glyph imageWithTintColor:[UIColor whiteColor]
                                            renderingMode:UIImageRenderingModeAlwaysOriginal]];
    behavior_badge_.attributedText = [NSAttributedString attributedStringWithAttachment:attachment];
  } else {
    behavior_badge_.text = @"";
  }
  [self updateBehaviorBadgeVisibility];

  if ([self isMoveDpadComboControl]) {
    [self ensureDpadArrowViews];
    for (UIImageView* arrow in
         @[ dpad_arrow_up_, dpad_arrow_down_, dpad_arrow_left_, dpad_arrow_right_ ]) {
      arrow.hidden = chrome_suppressed_;
    }
  } else {
    dpad_arrow_up_.hidden = YES;
    dpad_arrow_down_.hidden = YES;
    dpad_arrow_left_.hidden = YES;
    dpad_arrow_right_.hidden = YES;
  }

  touch_active_ = NO;
  [self updateLiveGlass];
  [self refreshVisualState];
  [self setNeedsLayout];
}

+ (void)setLiveGlassEnabled:(BOOL)enabled {
  g_shell_live_glass = enabled;
}
- (void)setDrawnGlass:(BOOL)drawn {
  if (drawn_glass_ == drawn) {
    return;
  }
  drawn_glass_ = drawn;
  [self updateLiveGlass];
  [self refreshVisualState];
}

// Tells the overlay to hand the presenter the glass again.
- (void)noteDrawnGlassChanged {
  if (!drawn_glass_) {
    return;
  }
  for (UIView* view = self.superview; view; view = view.superview) {
    if ([view respondsToSelector:@selector(touchGlassChanged)]) {
      [view performSelector:@selector(touchGlassChanged)];
      return;
    }
  }
}

- (void)setCenter:(CGPoint)center {
  [super setCenter:center];
  [self noteDrawnGlassChanged];
}

- (void)setBounds:(CGRect)bounds {
  [super setBounds:bounds];
  [self noteDrawnGlassChanged];
}

- (void)setTransform:(CGAffineTransform)transform {
  [super setTransform:transform];
  [self noteDrawnGlassChanged];
}

- (void)setAlpha:(CGFloat)alpha {
  [super setAlpha:alpha];
  [self noteDrawnGlassChanged];
}

- (void)setHidden:(BOOL)hidden {
  [super setHidden:hidden];
  [self noteDrawnGlassChanged];
}

- (BOOL)drawnGlassRect:(CGRect*)rect
                radius:(CGFloat*)radius
                 shade:(CGFloat*)shade
                inView:(UIView*)view {
  if (!g_shell_live_glass || !drawn_glass_ || !ShellUsesGlassLook(control_) || chrome_suppressed_ ||
      self.hidden || self.bounds.size.width <= 0.0) {
    return NO;
  }
  // The frame as shown, the press's smaller scale included.
  *rect = [self convertRect:self.bounds toView:view];
  const CGFloat scale =
      self.bounds.size.width > 0.0 ? rect->size.width / self.bounds.size.width : 1.0;
  *radius = glass_radius_ * scale;
  *shade = control_.type == xe::hid::touch::IOSTouchControlType::kMoveStick ? 0.04 : 0.12;
  return YES;
}

// The piece of live glass behind a button, in a breath of the control's colour (a breath of
// shade for a white one, so its word reads over a bright picture). Sticks have none: a lens
// that size over the picture is too much, and their ring is enough.
- (void)updateLiveGlass {
  const BOOL stick = control_.type == xe::hid::touch::IOSTouchControlType::kMoveStick;
  const BOOL live = g_shell_live_glass && !drawn_glass_ && ShellUsesGlassLook(control_);
  if (!live) {
    glass_view_.hidden = YES;
    return;
  }
  UIColor* tint = ShellTint(control_);
  UIGlassEffect* effect = [UIGlassEffect effectWithStyle:UIGlassEffectStyleClear];
  // The glass itself stays neutral, a little smoked so a label reads on a bright picture; the
  // control's colour is in its outline and under a finger. (Colour in the glass turns the warm
  // ones, coral and amber, to brown over a dark picture.) A stick's wide base stays the clearest.
  effect.tintColor = [UIColor colorWithWhite:0.0 alpha:stick ? 0.04 : 0.12];
  if (!glass_view_) {
    glass_view_ = [[UIVisualEffectView alloc] initWithEffect:effect];
    glass_view_.userInteractionEnabled = NO;
    // Under the outline, the light of a held control, and the label.
    glass_view_.layer.zPosition = -1.0;
    [self insertSubview:glass_view_ atIndex:0];
  } else {
    glass_view_.effect = effect;
  }
  glass_view_.hidden = chrome_suppressed_;
}

- (void)updateBehaviorBadgeVisibility {
  behavior_badge_.hidden = chrome_suppressed_ || !behavior_annotations_visible_ ||
                           behavior_badge_.attributedText.length == 0;
}

- (void)setBehaviorAnnotationsVisible:(BOOL)visible {
  if (behavior_annotations_visible_ == visible) {
    return;
  }
  behavior_annotations_visible_ = visible;
  [self updateBehaviorBadgeVisibility];
}

- (CGFloat)baseVisualAlpha {
  return static_cast<CGFloat>(
      control_.type == xe::hid::touch::IOSTouchControlType::kLookSwipeZone
          ? 1.0f
          : std::clamp(control_.visual_opacity, 0.0f, 1.0f));
}

- (void)refreshVisualState {
  if (chrome_suppressed_) {
    [UIView animateWithDuration:0.10
        delay:0.0
        options:(UIViewAnimationOptions)(UIViewAnimationOptionCurveEaseOut |
                                         UIViewAnimationOptionAllowUserInteraction |
                                         UIViewAnimationOptionBeginFromCurrentState)
        animations:^{
          self.alpha = 0.0;
          self.backgroundColor = [UIColor clearColor];
          self.transform = CGAffineTransformIdentity;
        }
        completion:nil];
    [CATransaction begin];
    [CATransaction setAnimationDuration:0.10];
    [CATransaction setAnimationTimingFunction:
                       [CAMediaTimingFunction functionWithName:
                                                 kCAMediaTimingFunctionEaseOut]];
    self.layer.borderColor = [UIColor clearColor].CGColor;
    self.layer.borderWidth = 0.0;
    [CATransaction commit];
    return;
  }

  if (ShellUsesGlassLook(control_)) {
    [self refreshGlassState];
    return;
  }

  const CGFloat base_alpha = [self baseVisualAlpha];
  const CGFloat active_alpha = MIN(base_alpha + 0.18f, 1.0f);
  const CGFloat target_alpha = touch_active_ ? active_alpha : base_alpha;
  CGFloat fill_alpha = touch_active_ ? MIN(base_alpha + 0.45f, 1.0f) : base_alpha;
  if (control_.type == xe::hid::touch::IOSTouchControlType::kLookSwipeZone) {
    fill_alpha = touch_active_ ? 0.55f : 0.18f;
  }
  UIColor* target_fill =
      xe::ui::XeniaTouchOverlayFillColorForControl(control_, fill_alpha);
  UIColor* target_border =
      xe::ui::XeniaTouchOverlayBorderColorForControl(control_);
  if (conflict_highlighted_) {
    target_border = [[XeniaTheme statusError] colorWithAlphaComponent:0.95];
  }
  if (touch_active_) {
    target_border =
        control_.type == xe::hid::touch::IOSTouchControlType::kLookSwipeZone
            ? xe::ui::XeniaTouchOverlayAccentColor(control_.tint_style,
                                                   control_.type)
            : [[UIColor whiteColor] colorWithAlphaComponent:0.78];
  }
  const CGFloat target_border_width =
      control_.type == xe::hid::touch::IOSTouchControlType::kLookSwipeZone
          ? (touch_active_ ? 1.8f : 1.0f)
          : (touch_active_ ? 2.0f : 1.5f);
  const CGAffineTransform target_transform =
      touch_active_ ? CGAffineTransformMakeScale(1.03f, 1.03f)
                    : CGAffineTransformIdentity;

  [UIView animateWithDuration:0.08
      delay:0.0
      options:(UIViewAnimationOptions)(UIViewAnimationOptionCurveEaseOut |
                                       UIViewAnimationOptionAllowUserInteraction |
                                       UIViewAnimationOptionBeginFromCurrentState)
      animations:^{
        self.alpha = target_alpha;
        self.backgroundColor = target_fill;
        self.transform = target_transform;
      }
      completion:nil];

  [CATransaction begin];
  [CATransaction setAnimationDuration:0.08];
  [CATransaction setAnimationTimingFunction:
                     [CAMediaTimingFunction functionWithName:
                                               kCAMediaTimingFunctionEaseOut]];
  self.layer.borderColor = target_border.CGColor;
  self.layer.borderWidth = target_border_width;
  [CATransaction commit];
}

- (void)refreshGlassState {
  UIColor* tint = ShellTint(control_);
  UIColor* white = [UIColor whiteColor];
  const BOOL held = touch_active_;
  const BOOL stick = control_.type == xe::hid::touch::IOSTouchControlType::kMoveStick;
  // Glass under it, the system's or the one drawn into the game's picture.
  const BOOL live = (glass_view_ && !glass_view_.hidden) ||
                    (g_shell_live_glass && drawn_glass_ && !chrome_suppressed_);

  self.backgroundColor = [UIColor clearColor];
  self.layer.borderWidth = 0.0;
  for (CALayer* layer in @[ glass_fill_, held_fill_, glass_rim_ ]) {
    layer.hidden = NO;
  }
  glass_fill_.hidden = live;

  // Over live glass the change is immediate. Every step of an animation has the system draw the
  // whole screen again, the glass over the running game included, and at 120 steps a second that
  // takes more GPU time than the game has to spare: a press held the game up.
  const BOOL ease = !live;
  [self noteDrawnGlassChanged];
  [CATransaction begin];
  [CATransaction setDisableActions:!ease];
  [CATransaction setAnimationDuration:0.09];
  [CATransaction setAnimationTimingFunction:[CAMediaTimingFunction
                                                functionWithName:kCAMediaTimingFunctionEaseOut]];
  // Without live glass: a faint painted piece, lighter at the top, over a breath of shade that
  // keeps the label readable on a bright picture. A stick's base is fainter still.
  glass_fill_.colors = @[
    (id)[white colorWithAlphaComponent:stick ? 0.07 : 0.14].CGColor,
    (id)[white colorWithAlphaComponent:stick ? 0.02 : 0.05].CGColor
  ];
  glass_fill_.backgroundColor =
      [[UIColor blackColor] colorWithAlphaComponent:stick ? 0.08 : 0.18].CGColor;
  // The outline: the control's colour, strong at the top and easing down.
  UIColor* edge = tint ?: white;
  glass_rim_.colors = @[
    (id)[edge colorWithAlphaComponent:tint ? 0.95 : 0.7].CGColor,
    (id)[edge colorWithAlphaComponent:tint ? 0.6 : 0.32].CGColor
  ];
  if (conflict_highlighted_) {
    glass_rim_.colors = @[
      (id)[XeniaTheme statusError].CGColor,
      (id)[[XeniaTheme statusError] colorWithAlphaComponent:0.6].CGColor
    ];
  }
  // Under a finger: light, in the control's colour or the app's.
  UIColor* glow = tint ?: [XeniaTheme accent];
  UIColor* glow_top = tint ? ShellMix(tint, white, 0.3) : [XeniaTheme accentHover];
  held_fill_.colors = @[ (id)glow_top.CGColor, (id)glow.CGColor ];
  // A stick is large: its glow stays a hint, or it washes the corner of the picture in colour.
  held_fill_.opacity = held ? (stick ? 0.07f : 0.78f) : 0.0f;
  self.layer.shadowColor = glow.CGColor;
  self.layer.shadowOpacity = held ? (stick ? 0.18f : 0.8f) : 0.0f;
  [CATransaction commit];

  label_.textColor = [white colorWithAlphaComponent:held ? 1.0 : 0.96];
  symbol_view_.tintColor = [white colorWithAlphaComponent:held ? 1.0 : 0.96];
  if ([self isMoveDpadComboControl] && dpad_arrow_up_) {
    for (UIImageView* arrow in
         @[ dpad_arrow_up_, dpad_arrow_down_, dpad_arrow_left_, dpad_arrow_right_ ]) {
      arrow.tintColor = white;
      arrow.alpha = 0.85;
    }
  }

  const CGFloat base_alpha = [self baseVisualAlpha];
  const CGAffineTransform target_transform =
      held && !stick ? CGAffineTransformMakeScale(0.93, 0.93) : CGAffineTransformIdentity;
  void (^apply)(void) = ^{
    self.alpha = held ? MIN(base_alpha + 0.1, 1.0) : base_alpha;
    self.transform = target_transform;
  };
  if (!ease) {
    [UIView performWithoutAnimation:apply];
    return;
  }
  [UIView animateWithDuration:0.09
                        delay:0.0
                      options:(UIViewAnimationOptions)(UIViewAnimationOptionCurveEaseOut |
                                                       UIViewAnimationOptionAllowUserInteraction |
                                                       UIViewAnimationOptionBeginFromCurrentState)
                   animations:apply
                   completion:nil];
}

- (void)layoutGlass {
  if (!ShellUsesGlassLook(control_)) {
    for (CALayer* layer in @[ glass_fill_, held_fill_, glass_rim_ ]) {
      layer.hidden = YES;
    }
    glass_view_.hidden = YES;
    return;
  }
  const CGRect bounds = self.bounds;
  const CGFloat side = MIN(bounds.size.width, bounds.size.height);
  const BOOL stick = control_.type == xe::hid::touch::IOSTouchControlType::kMoveStick;
  const BOOL round = control_.shape == xe::hid::touch::IOSTouchControlShape::kCircle || stick ||
                     control_.type == xe::hid::touch::IOSTouchControlType::kPauseButton ||
                     (control_.shape == xe::hid::touch::IOSTouchControlShape::kRoundedRect &&
                      MAX(bounds.size.width, bounds.size.height) < side * 1.1);
  // Round controls and wide ones (bumpers, Back, Start) are capsules; tall pedals and the D-pad's
  // keys keep squarer corners.
  const BOOL dpad_key = ShellIsDpadKey(control_);
  const BOOL capsule = !dpad_key && (round || bounds.size.width >= bounds.size.height);
  const CGFloat radius = capsule ? side * 0.5 : side * (dpad_key ? 0.3 : 0.28);
  UIBezierPath* path = [UIBezierPath bezierPathWithRoundedRect:bounds cornerRadius:radius];
  // A firm outline: two points, a little more on the big controls.
  const CGFloat line = side >= 80.0 ? 2.5 : 2.0;
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  for (CALayer* layer in @[ glass_fill_, held_fill_, glass_rim_ ]) {
    layer.frame = bounds;
  }
  glass_fill_mask_.frame = bounds;
  glass_fill_mask_.path = path.CGPath;
  held_fill_mask_.frame = bounds;
  held_fill_mask_.path = path.CGPath;
  glass_rim_mask_.frame = bounds;
  glass_rim_mask_.path =
      [UIBezierPath bezierPathWithRoundedRect:CGRectInset(bounds, line * 0.5, line * 0.5)
                                 cornerRadius:MAX(radius - line * 0.5, 0.0)]
          .CGPath;
  glass_rim_mask_.lineWidth = line;
  self.layer.shadowRadius = side * 0.3;
  self.layer.shadowOffset = CGSizeZero;
  self.layer.shadowPath = path.CGPath;
  [CATransaction commit];
  self.layer.cornerRadius = radius;
  glass_radius_ = radius;
  [self noteDrawnGlassChanged];
  if (glass_view_) {
    glass_view_.frame = bounds;
    glass_view_.cornerConfiguration =
        capsule ? [UICornerConfiguration capsuleConfiguration]
                : [UICornerConfiguration
                      configurationWithUniformRadius:[UICornerRadius fixedRadius:radius]];
  }

  // The word or letter: bold, as big as the piece takes. One or two letters fill a round
  // button; a word is set to the piece's height and shrinks to its width.
  const BOOL short_text = label_.text.length <= 2;
  CGFloat font_size = MAX(12.0, side * (short_text ? 0.42 : 0.4));
  if (stick) {
    font_size = MAX(12.0, side * 0.105);
  }
  label_.shadowColor = [[UIColor blackColor] colorWithAlphaComponent:0.45];
  label_.shadowOffset = CGSizeMake(0.0, 1.0);
  label_.font = [UIFont systemFontOfSize:font_size weight:UIFontWeightBold];
  label_.minimumScaleFactor = 0.5;
  label_.frame = CGRectInset(bounds, MAX(5.0, side * 0.14), 2.0);
  symbol_view_.preferredSymbolConfiguration =
      [UIImageSymbolConfiguration configurationWithPointSize:MAX(11.0, side * 0.42)
                                                      weight:UIImageSymbolWeightBold];
  symbol_view_.frame = bounds;
}

- (void)setTouchActive:(BOOL)active {
  if (touch_active_ == active) {
    return;
  }
  touch_active_ = active;
  [self refreshVisualState];
}

- (void)setConflictHighlighted:(BOOL)highlighted {
  if (conflict_highlighted_ == highlighted) {
    return;
  }
  conflict_highlighted_ = highlighted;
  [self refreshVisualState];
}

- (void)setChromeSuppressed:(BOOL)suppressed {
  if (chrome_suppressed_ == suppressed) {
    return;
  }
  chrome_suppressed_ = suppressed;
  label_.hidden = suppressed || (label_.text.length == 0);
  symbol_view_.hidden = suppressed || !symbol_view_.image;
  [self updateLiveGlass];
  [self updateBehaviorBadgeVisibility];
  [self refreshVisualState];
  [self noteDrawnGlassChanged];
}

- (void)layoutSubviews {
  [super layoutSubviews];

  CGFloat corner_radius = 16.0f;
  if (control_.shape == xe::hid::touch::IOSTouchControlShape::kCircle) {
    corner_radius =
        MIN(CGRectGetWidth(self.bounds), CGRectGetHeight(self.bounds)) * 0.5f;
  } else if (control_.type ==
             xe::hid::touch::IOSTouchControlType::kLookSwipeZone) {
    corner_radius = 22.0f;
  }
  self.layer.cornerRadius = corner_radius;

  label_.frame = CGRectInset(self.bounds, 8.0f, 8.0f);
  if (ShellUsesGlassLook(control_)) {
    [self layoutGlass];
    corner_radius = self.layer.cornerRadius;
  } else if (control_.type == xe::hid::touch::IOSTouchControlType::kLookSwipeZone) {
    xe_apply_label_font(label_, UIFontTextStyleCaption2, 11.0,
                        UIFontWeightMedium);
    label_.textColor = [[UIColor whiteColor] colorWithAlphaComponent:0.30];
  } else {
    xe_apply_label_font(label_, UIFontTextStyleCaption1, 12.0,
                        UIFontWeightSemibold);
    label_.textColor = [[UIColor whiteColor] colorWithAlphaComponent:0.92];
    symbol_view_.frame = self.bounds;
    symbol_view_.tintColor = [[UIColor whiteColor] colorWithAlphaComponent:0.92];
    symbol_view_.preferredSymbolConfiguration = [UIImageSymbolConfiguration
        configurationWithPointSize:MAX(10.0,
                                       MIN(self.bounds.size.width, self.bounds.size.height) * 0.36)
                            weight:UIImageSymbolWeightSemibold];
  }

  if ([self isMoveDpadComboControl] && dpad_arrow_up_) {
    const CGFloat short_side =
        MIN(CGRectGetWidth(self.bounds), CGRectGetHeight(self.bounds));
    const CGFloat stick_radius =
        short_side * xe::ui::kXeniaTouchComboStickRadiusFraction;
    const CGFloat outer_radius = short_side * 0.5f;
    const CGFloat arrow_radius = (stick_radius + outer_radius) * 0.5f;
    const CGFloat arrow_size = MAX(short_side * 0.18f, 24.0f);
    const CGFloat centre_x = CGRectGetMidX(self.bounds);
    const CGFloat centre_y = CGRectGetMidY(self.bounds);
    dpad_arrow_up_.frame =
        CGRectMake(centre_x - arrow_size * 0.5f,
                   centre_y - arrow_radius - arrow_size * 0.5f, arrow_size,
                   arrow_size);
    dpad_arrow_down_.frame =
        CGRectMake(centre_x - arrow_size * 0.5f,
                   centre_y + arrow_radius - arrow_size * 0.5f, arrow_size,
                   arrow_size);
    dpad_arrow_left_.frame =
        CGRectMake(centre_x - arrow_radius - arrow_size * 0.5f,
                   centre_y - arrow_size * 0.5f, arrow_size, arrow_size);
    dpad_arrow_right_.frame =
        CGRectMake(centre_x + arrow_radius - arrow_size * 0.5f,
                   centre_y - arrow_size * 0.5f, arrow_size, arrow_size);
  }

  // The mark sits on the outline at the top-right, where the corner arc crosses 45 degrees, so it
  // reads as part of round and capsule controls instead of floating off their bounding box.
  const CGFloat badge_side = 18.0f;
  const CGFloat arc_inset = corner_radius * (1.0f - (CGFloat)M_SQRT1_2);
  behavior_badge_.frame = CGRectIntegral(
      CGRectMake(CGRectGetWidth(self.bounds) - arc_inset - badge_side * 0.5f,
                 arc_inset - badge_side * 0.5f, badge_side, badge_side));
}

@end
