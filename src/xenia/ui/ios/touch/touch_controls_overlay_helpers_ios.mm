/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/touch/touch_controls_overlay_helpers_ios.h"

#include <algorithm>

#include "xenia/base/cvar.h"
#include "xenia/hid/input.h"
#include "xenia/hid/touch/touch_layout_editor.h"
#include "xenia/ui/ios/touch/touch_overlay_style_ios.h"

using namespace xe::hid::touch;

DEFINE_bool(ios_touch_haptics, true,
            "Play haptic feedback (UIImpactFeedbackGenerator / "
            "UISelectionFeedbackGenerator) on touch button presses, control selection, and snap "
            "engagement. Disable for silent / accessibility setups.",
            "iOS");
DEFINE_bool(ios_touch_overlay, true,
            "Show the on-screen iOS touch controls during gameplay when no hardware controller is "
            "connected. Disable to remove the gameplay overlay while leaving the editor available.",
            "iOS");
DEFINE_bool(ios_touch_live_glass, true,
            "Draw the on-screen touch buttons as pieces of the system's live glass. Disable to "
            "draw painted pieces instead, which cost the GPU nothing while a game runs.",
            "iOS");
DEFINE_bool(
    ios_touch_glass_drawn, true,
    "With ios_touch_live_glass: draw the glass under the on-screen buttons into the game's own "
    "picture, from that picture, instead of having the system blur the game under every button "
    "on every frame. The system's glass is still used in the layout editor and over the "
    "controls' own ground below an upright picture.",
    "iOS");
DEFINE_double(ios_touch_look_points_per_full_scale, 4.0,
              "Points of swipe motion needed to drive the touch look zone to full stick output. "
              "Lower values make the camera swipe more sensitive.",
              "iOS");
DEFINE_double(ios_touch_look_vertical_scale, 1.20,
              "Extra multiplier for vertical swipe-look motion. Touch aiming often feels slower "
              "vertically because many games apply lower pitch sensitivity than yaw.",
              "iOS");
DEFINE_double(ios_touch_look_hold_seconds, 0.10,
              "How long touch look motion should persist so low-FPS gameplay polls can observe it. "
              "Lower values reduce camera tail; higher values improve capture at low frame rates.",
              "iOS");
DEFINE_double(ios_touch_button_tap_hold_seconds, 0.10,
              "How long tap-style touch buttons stay active so low-FPS gameplay polls can observe "
              "quick presses like jump or reload.",
              "iOS");

namespace xe::ui::ios::touch_overlay {

namespace {

IOSTouchPoint ToInputPoint(CGPoint point) {
  return IOSTouchPoint{static_cast<float>(point.x), static_cast<float>(point.y)};
}

CGPoint ToCGPoint(IOSTouchPoint point) { return CGPointMake(point.x, point.y); }

IOSTouchComboSubzone ToInputComboSubzone(TouchCaptureState::ComboSubzone subzone) {
  switch (subzone) {
    case TouchCaptureState::ComboSubzone::kStick:
      return IOSTouchComboSubzone::kStick;
    case TouchCaptureState::ComboSubzone::kDpadUp:
      return IOSTouchComboSubzone::kDpadUp;
    case TouchCaptureState::ComboSubzone::kDpadDown:
      return IOSTouchComboSubzone::kDpadDown;
    case TouchCaptureState::ComboSubzone::kDpadLeft:
      return IOSTouchComboSubzone::kDpadLeft;
    case TouchCaptureState::ComboSubzone::kDpadRight:
      return IOSTouchComboSubzone::kDpadRight;
    case TouchCaptureState::ComboSubzone::kNone:
    default:
      return IOSTouchComboSubzone::kNone;
  }
}

TouchCaptureState::ComboSubzone ToOverlayComboSubzone(IOSTouchComboSubzone subzone) {
  switch (subzone) {
    case IOSTouchComboSubzone::kStick:
      return TouchCaptureState::ComboSubzone::kStick;
    case IOSTouchComboSubzone::kDpadUp:
      return TouchCaptureState::ComboSubzone::kDpadUp;
    case IOSTouchComboSubzone::kDpadDown:
      return TouchCaptureState::ComboSubzone::kDpadDown;
    case IOSTouchComboSubzone::kDpadLeft:
      return TouchCaptureState::ComboSubzone::kDpadLeft;
    case IOSTouchComboSubzone::kDpadRight:
      return TouchCaptureState::ComboSubzone::kDpadRight;
    case IOSTouchComboSubzone::kNone:
    default:
      return TouchCaptureState::ComboSubzone::kNone;
  }
}

IOSTouchInputCapture ToInputCapture(const TouchCaptureState& capture) {
  IOSTouchInputCapture input_capture;
  input_capture.anchor_point = ToInputPoint(capture.anchor_point);
  input_capture.current_point = ToInputPoint(capture.current_point);
  input_capture.began_time = capture.began_time;
  input_capture.secondary_behavior_triggered = capture.secondary_behavior_triggered;
  input_capture.combo_subzone = ToInputComboSubzone(capture.combo_subzone);
  return input_capture;
}

}  // namespace

const float kEditCanonicalControlSizes[9] = {
    0.08f, 0.10f, 0.12f, 0.14f, 0.16f, 0.18f, 0.20f, 0.24f, 0.28f,
};

const float kLookZoneScaleChoices[8] = {
    0.25f, 0.50f, 0.75f, 1.00f, 1.50f, 2.00f, 3.00f, 4.00f,
};

const float kRelativeLookScaleChoices[8] = {
    0.50f, 0.66f, 0.80f, 0.92f, 1.05f, 1.25f, 1.50f, 2.00f,
};

const float kTouchAnalogScaleChoices[9] = {
    0.25f, 0.50f, 0.75f, 1.00f, 1.25f, 1.50f, 2.00f, 3.00f, 4.00f,
};

const float kTouchAnalogPercentChoices[8] = {
    0.00f, 0.05f, 0.10f, 0.14f, 0.18f, 0.24f, 0.32f, 0.48f,
};

const float kTouchAnalogRadiusChoices[7] = {
    0.24f, 0.33f, 0.40f, 0.48f, 0.56f, 0.70f, 1.00f,
};

const float kTouchAnalogCurveChoices[7] = {
    0.50f, 0.75f, 1.00f, 1.25f, 1.50f, 2.00f, 3.00f,
};

const float kTouchAnalogAccelerationChoices[6] = {
    0.00f, 0.25f, 0.50f, 0.75f, 1.00f, 2.00f,
};

const float kTouchAnalogSmoothingChoices[6] = {
    0.00f, 0.10f, 0.20f, 0.35f, 0.55f, 0.80f,
};

const float kTouchAnalogMaxOutputChoices[5] = {
    0.25f, 0.50f, 0.75f, 0.90f, 1.00f,
};

const IOSTouchControlShape kEditShapeChoices[2] = {
    IOSTouchControlShape::kCircle,
    IOSTouchControlShape::kRoundedRect,
};

float TouchLookPointsPerFullScale() {
  return std::clamp(static_cast<float>(::cvars::ios_touch_look_points_per_full_scale), 1.0f, 64.0f);
}

float TouchLookVerticalScale() {
  return std::clamp(static_cast<float>(::cvars::ios_touch_look_vertical_scale), 0.25f, 4.0f);
}

float TouchLookHoldSeconds() {
  return std::clamp(static_cast<float>(::cvars::ios_touch_look_hold_seconds), 0.016f, 0.25f);
}

float TouchButtonTapHoldSeconds() {
  return std::clamp(static_cast<float>(::cvars::ios_touch_button_tap_hold_seconds), 0.016f, 0.25f);
}

CGPoint SwipeLookVectorForDelta(CGPoint delta, float look_scale) {
  return ToCGPoint(TouchSwipeLookVectorForDelta(
      ToInputPoint(delta), look_scale, TouchLookPointsPerFullScale(), TouchLookVerticalScale()));
}

CGPoint ApplyTouchAnalogTuningWithVelocity(CGPoint value, const IOSTouchAnalogTuning& tuning,
                                           float velocity_full_scales_per_second) {
  return ToCGPoint(xe::hid::touch::ApplyTouchAnalogTuningWithVelocity(
      ToInputPoint(value), tuning, velocity_full_scales_per_second));
}

std::array<CGRect, kEditChromeDockCount> EditChromeDockCandidateFrames(
    const IOSTouchLayoutSpace& safe_area, CGFloat chrome_margin, CGFloat chrome_width,
    CGFloat chrome_height) {
  const CGFloat min_x = safe_area.origin_x + chrome_margin;
  const CGFloat max_x =
      MAX(min_x, safe_area.origin_x + safe_area.width - chrome_width - chrome_margin);
  const CGFloat min_y = safe_area.origin_y + chrome_margin;
  const CGFloat max_y =
      MAX(min_y, safe_area.origin_y + safe_area.height - chrome_height - chrome_margin);
  const CGFloat center_x =
      std::clamp(safe_area.origin_x + (safe_area.width - chrome_width) * 0.5f, min_x, max_x);
  const CGFloat center_y =
      std::clamp(safe_area.origin_y + (safe_area.height - chrome_height) * 0.5f, min_y, max_y);
  return {
      CGRectMake(min_x, min_y, chrome_width, chrome_height),
      CGRectMake(max_x, min_y, chrome_width, chrome_height),
      CGRectMake(min_x, max_y, chrome_width, chrome_height),
      CGRectMake(max_x, max_y, chrome_width, chrome_height),
      CGRectMake(center_x, min_y, chrome_width, chrome_height),
      CGRectMake(center_x, max_y, chrome_width, chrome_height),
      CGRectMake(min_x, center_y, chrome_width, chrome_height),
      CGRectMake(max_x, center_y, chrome_width, chrome_height),
  };
}

TouchCaptureState::ComboSubzone TouchComboSubzoneForPoint(const IOSTouchControlDefinition& control,
                                                          const IOSTouchRect& resolved_frame,
                                                          CGPoint point) {
  return ToOverlayComboSubzone(
      ResolveTouchComboSubzone(control, resolved_frame, ToInputPoint(point)));
}

bool TouchControlHitContainsPoint(const IOSTouchControlDefinition& control,
                                  const IOSTouchRect& resolved_frame, CGPoint point) {
  return xe::hid::touch::TouchControlHitContainsPoint(control, resolved_frame,
                                                      ToInputPoint(point));
}

bool TouchControlContainsPoint(const IOSTouchControlDefinition& control,
                               const IOSTouchRect& resolved_frame, CGPoint point) {
  return xe::hid::touch::TouchControlContainsPoint(control, resolved_frame, ToInputPoint(point));
}

TouchInteractionBehaviorState ResolveTouchInteractionBehaviorState(
    const IOSTouchInteractionBehavior& behavior, const TouchCaptureState& capture,
    CFTimeInterval current_time) {
  return xe::hid::touch::ResolveTouchInteractionBehaviorState(behavior, ToInputCapture(capture),
                                                              current_time);
}

CGPoint MoveStickUnitVectorForCapture(const IOSTouchControlDefinition& control,
                                      const IOSTouchRect& frame, const TouchCaptureState& capture) {
  return ToCGPoint(
      xe::hid::touch::MoveStickUnitVectorForCapture(control, frame, ToInputCapture(capture)));
}

bool MoveStickCaptureQualifiesForDoubleTapForward(const IOSTouchControlDefinition& control,
                                                  const IOSTouchRect& frame,
                                                  const TouchCaptureState& capture,
                                                  CFTimeInterval current_time) {
  return xe::hid::touch::MoveStickCaptureQualifiesForDoubleTapForward(
      control, frame, ToInputCapture(capture), current_time);
}

NSString* TouchControlShapeDisplayText(IOSTouchControlShape shape) {
  switch (shape) {
    case IOSTouchControlShape::kCircle:
      return NSLocalizedString(@"Circle", @"Name of a touch control shape");
    case IOSTouchControlShape::kRoundedRect:
      return NSLocalizedString(@"Rounded Rectangle", @"Name of a touch control shape");
  }
  return NSLocalizedString(@"Round", @"Name of a touch control shape");
}

CGFloat LayoutVisibleButtonsRow(CGFloat y, CGFloat x, CGFloat width, CGFloat height, CGFloat gap,
                                NSArray<UIButton*>* buttons) {
  NSMutableArray<UIButton*>* visible_buttons = [NSMutableArray arrayWithCapacity:buttons.count];
  for (UIButton* button in buttons) {
    if (button.hidden) {
      button.frame = CGRectZero;
      continue;
    }
    [visible_buttons addObject:button];
  }
  if (!visible_buttons.count) {
    return y;
  }

  const CGFloat available_width = width - gap * (visible_buttons.count - 1);
  const CGFloat base_width = floor(available_width / visible_buttons.count);
  CGFloat current_x = x;
  for (NSUInteger button_index = 0; button_index < visible_buttons.count; ++button_index) {
    UIButton* button = [visible_buttons objectAtIndex:button_index];
    const CGFloat button_width =
        button_index + 1 == visible_buttons.count ? x + width - current_x : base_width;
    button.frame = CGRectMake(current_x, y, button_width, height);
    current_x += button_width + gap;
  }
  return y + height + gap;
}

}  // namespace xe::ui::ios::touch_overlay
