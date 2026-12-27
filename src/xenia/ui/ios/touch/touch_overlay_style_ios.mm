/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/ui/ios/touch/touch_overlay_style_ios.h"

#include <algorithm>

#import "xenia/ui/ios/shared/ios_theme.h"

using namespace xe::hid::touch;

namespace xe {
namespace ui {

UIColor* XeniaTouchOverlayAccentColor(IOSTouchTintStyle tint_style, IOSTouchControlType type) {
  switch (tint_style) {
    case IOSTouchTintStyle::kAmber:
      return [XeniaTheme touchTintAmber];
    case IOSTouchTintStyle::kSky:
      return [XeniaTheme touchTintSky];
    case IOSTouchTintStyle::kMint:
      return [XeniaTheme touchTintMint];
    case IOSTouchTintStyle::kRose:
      return [XeniaTheme touchTintRose];
    case IOSTouchTintStyle::kLime:
      return [XeniaTheme touchTintLime];
    case IOSTouchTintStyle::kCoral:
      return [XeniaTheme touchTintCoral];
    case IOSTouchTintStyle::kSlate:
      return [XeniaTheme touchTintSlate];
    case IOSTouchTintStyle::kAuto:
    default:
      if (type == IOSTouchControlType::kPauseButton) {
        return [XeniaTheme touchTintAmber];
      }
      return [UIColor colorWithWhite:1.0 alpha:1.0];
  }
}

UIColor* XeniaTouchOverlayBorderColorForControl(const IOSTouchControlDefinition& control) {
  UIColor* accent_color =
      XeniaTouchOverlayAccentColor(control.tint_style, control.type);
  switch (control.type) {
    case IOSTouchControlType::kPauseButton:
      return [accent_color colorWithAlphaComponent:0.95];
    case IOSTouchControlType::kMoveStick:
      return [accent_color colorWithAlphaComponent:0.38];
    case IOSTouchControlType::kLookSwipeZone:
      return [accent_color colorWithAlphaComponent:0.12];
    case IOSTouchControlType::kActionButton:
    default:
      return [accent_color colorWithAlphaComponent:0.32];
  }
}

UIColor* XeniaTouchOverlayFillColorForControl(const IOSTouchControlDefinition& control,
                                              float opacity) {
  const CGFloat alpha =
      static_cast<CGFloat>(std::clamp(opacity, 0.0f, 1.0f));
  UIColor* accent_color =
      XeniaTouchOverlayAccentColor(control.tint_style, control.type);
  switch (control.type) {
    case IOSTouchControlType::kPauseButton:
      return [accent_color colorWithAlphaComponent:0.18f * alpha];
    case IOSTouchControlType::kMoveStick:
      return [accent_color colorWithAlphaComponent:0.10f * alpha];
    case IOSTouchControlType::kLookSwipeZone:
      return [UIColor clearColor];
    case IOSTouchControlType::kActionButton:
    default:
      return [accent_color colorWithAlphaComponent:0.08f * alpha];
  }
}

NSString* XeniaTouchNSStringFromStdString(const std::string& value) {
  return value.empty() ? @"" : [NSString stringWithUTF8String:value.c_str()];
}

// The built-in look area was labelled "Look Background", which reads like a setting. Layouts saved
// with that label show plain words instead; a label the player typed is left alone.
static NSString* XeniaTouchDisplayLabel(const IOSTouchControlDefinition& control,
                                        const std::string& label) {
  if (control.type == IOSTouchControlType::kLookSwipeZone &&
      (label == "Look Background" || label == control.identifier)) {
    return NSLocalizedString(@"Swipe to Look", @"Touch editor: the screen-wide look area");
  }
  return XeniaTouchNSStringFromStdString(label);
}

NSString* XeniaTouchConfiguredControlLabelText(const IOSTouchControlDefinition& control,
                                               BOOL fallback_to_identifier) {
  std::string label = IOSTouchConfiguredControlLabel(control);
  if (label.empty() && fallback_to_identifier) {
    label = control.identifier;
  }
  return XeniaTouchDisplayLabel(control, label);
}

NSString* XeniaTouchVisibleControlLabelText(const IOSTouchControlDefinition& control,
                                            BOOL fallback_to_identifier) {
  std::string label = IOSTouchVisibleControlLabel(control);
  if (label.empty() && fallback_to_identifier) {
    label = control.identifier;
  }
  return XeniaTouchDisplayLabel(control, label);
}

CALayer* XeniaTouchNewDeckGroundLayer() {
  CALayer* ground = [[CALayer alloc] init];
  ground.backgroundColor = [UIColor colorWithRed:0.020 green:0.030 blue:0.040 alpha:1.0].CGColor;
  UIColor* low = [XeniaTheme accent];
  UIColor* high = [XeniaTheme accentHover];
  for (NSArray* colours : @[
         @[
           (id)[low colorWithAlphaComponent:0.09].CGColor,
           (id)[low colorWithAlphaComponent:0.0].CGColor
         ],
         @[
           (id)[high colorWithAlphaComponent:0.06].CGColor,
           (id)[high colorWithAlphaComponent:0.0].CGColor
         ]
       ]) {
    CAGradientLayer* glow = [CAGradientLayer layer];
    glow.type = kCAGradientLayerRadial;
    glow.colors = colours;
    [ground addSublayer:glow];
  }
  CALayer* hairline = [CALayer layer];
  hairline.backgroundColor = [[UIColor whiteColor] colorWithAlphaComponent:0.10].CGColor;
  [ground addSublayer:hairline];
  return ground;
}

void XeniaTouchStyleMoveKnob(UIView* knob) {
  // A faint lit thumb on the glass: a breath of the app's colour, a light rim and a soft shadow.
  knob.backgroundColor = [[XeniaTheme accent] colorWithAlphaComponent:0.30];
  knob.layer.borderWidth = 1.5;
  knob.layer.borderColor = [[UIColor whiteColor] colorWithAlphaComponent:0.55].CGColor;
  knob.layer.shadowColor = [UIColor blackColor].CGColor;
  knob.layer.shadowOpacity = 0.28f;
  knob.layer.shadowRadius = 6.0;
  knob.layer.shadowOffset = CGSizeZero;
}

void XeniaTouchLayoutDeckGroundLayer(CALayer* ground, CGRect deck, CGFloat display_scale) {
  NSArray<CALayer*>* parts = ground.sublayers;
  if (parts.count < 3 || deck.size.width <= 0.0 || deck.size.height <= 0.0) {
    return;
  }
  ground.frame = deck;
  const CGSize size = deck.size;
  // Centre and reach of each glow, the reach a circle of so many points.
  const CGFloat glows[2][3] = {{0.08, 0.92, 320.0}, {0.94, 0.72, 290.0}};
  for (int i = 0; i < 2; ++i) {
    CAGradientLayer* glow = (CAGradientLayer*)parts[i];
    glow.frame = CGRectMake(0.0, 0.0, size.width, size.height);
    glow.startPoint = CGPointMake(glows[i][0], glows[i][1]);
    glow.endPoint = CGPointMake(glows[i][0] + glows[i][2] / size.width,
                                glows[i][1] + glows[i][2] / size.height);
  }
  parts[2].frame = CGRectMake(0.0, 0.0, size.width, 1.0 / std::max<CGFloat>(display_scale, 1.0));
}

}  // namespace ui
}  // namespace xe
