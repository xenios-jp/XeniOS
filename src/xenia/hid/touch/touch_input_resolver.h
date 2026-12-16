/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_HID_TOUCH_TOUCH_INPUT_RESOLVER_H_
#define XENIA_HID_TOUCH_TOUCH_INPUT_RESOLVER_H_

#include <cstdint>
#include <vector>

#include "xenia/hid/touch/touch_layout_ios.h"

namespace xe::hid::touch {

enum class IOSTouchComboSubzone : uint8_t {
  kNone = 0,
  kStick,
  kDpadUp,
  kDpadDown,
  kDpadLeft,
  kDpadRight,
};

struct IOSTouchInputCapture {
  IOSTouchPoint anchor_point;
  IOSTouchPoint current_point;
  double began_time = 0.0;
  bool secondary_behavior_triggered = false;
  IOSTouchComboSubzone combo_subzone = IOSTouchComboSubzone::kNone;
};

struct IOSTouchInteractionBehaviorState {
  bool active = false;
  IOSTouchAnalogOutput analog_output = IOSTouchAnalogOutput::kNone;
  IOSTouchAnalogTuning analog_tuning;
  bool enables_relative_look = false;
  float relative_look_scale = 1.0f;
};

IOSTouchPoint ClampTouchLookVector(IOSTouchPoint value);
IOSTouchPoint ApplyTouchAnalogTuning(IOSTouchPoint value,
                                     const IOSTouchAnalogTuning& tuning);
IOSTouchPoint ApplyTouchAnalogTuningWithVelocity(
    IOSTouchPoint value, const IOSTouchAnalogTuning& tuning,
    float velocity_full_scales_per_second);
IOSTouchPoint TouchSwipeLookVectorForDelta(IOSTouchPoint delta,
                                           float look_scale,
                                           float points_per_full_scale,
                                           float vertical_scale);
// Swipe look turns the move of each touch sample into a stick deflection, held
// and faded over `hold_seconds` after the sample. This scales a sample's move
// so the turn per second is the same at any touch rate (60 Hz screens, 120 Hz
// ProMotion ones, an iPad's 240 Hz), as it is at 120 Hz.
constexpr float kTouchLookReferenceSampleSeconds = 1.0f / 120.0f;
float TouchLookSampleScale(float sample_seconds, float hold_seconds);

// Eight-way D-pad directions, as bits.
enum IOSTouchDpadDirection : uint8_t {
  kIOSTouchDpadUp = 1,
  kIOSTouchDpadDown = 2,
  kIOSTouchDpadLeft = 4,
  kIOSTouchDpadRight = 8,
};
// The directions a thumb at `point` presses around `centre`: eight wedges,
// each diagonal 45 degrees wide (22.5 either side). Within `inner_radius` of
// the centre `previous` is kept, so a thumb crossing the middle neither
// flickers nor drifts into anything there (the Move + D-pad ring's stick).
uint8_t ResolveTouchDpadDirections(IOSTouchPoint centre, IOSTouchPoint point,
                                   float inner_radius, uint8_t previous);
// The XInput buttons for `directions`.
uint16_t TouchDpadButtons(uint8_t directions);
// The Move + D-pad ring's stick in the middle, by its radius.
float TouchComboStickRadius(const IOSTouchRect& resolved_frame);

// Four D-pad arrow buttons, one for each direction, played as one eight-way
// D-pad.
struct IOSTouchDpadCross {
  bool valid = false;
  IOSTouchPoint centre;
  // Within this the last directions are kept; beyond the outer one, none.
  float inner_radius = 0.0f;
  float outer_radius = 0.0f;
  // Up, down, left, right.
  int arrows[4] = {-1, -1, -1, -1};
};
IOSTouchDpadCross FindTouchDpadCross(
    const std::vector<IOSTouchControlDefinition>& controls,
    const std::vector<IOSTouchRect>& resolved_frames);
uint8_t ResolveTouchDpadCrossDirections(const IOSTouchDpadCross& cross,
                                        IOSTouchPoint point, uint8_t previous);

IOSTouchComboSubzone ResolveTouchComboSubzone(
    const IOSTouchControlDefinition& control,
    const IOSTouchRect& resolved_frame, IOSTouchPoint point);
bool TouchControlContainsPoint(const IOSTouchControlDefinition& control,
                               const IOSTouchRect& resolved_frame,
                               IOSTouchPoint point);
// How far `point` is outside the control's drawn shape, in points; 0 inside.
float TouchControlDistanceOutside(const IOSTouchControlDefinition& control,
                                  const IOSTouchRect& resolved_frame,
                                  IOSTouchPoint point);

// Invisible room around a button's drawn shape that still hits it, so a thumb
// a little off still presses it. None for the stick (its feel depends on its
// size), the look zone and Pause.
constexpr float kTouchHitMarginPoints = 10.0f;
float TouchControlHitMargin(const IOSTouchControlDefinition& control);
// In the drawn shape or its hit margin.
bool TouchControlHitContainsPoint(const IOSTouchControlDefinition& control,
                                  const IOSTouchRect& resolved_frame,
                                  IOSTouchPoint point);

// Which control a touch landing on `point` takes, or -1: one whose drawn
// shape has it (higher capture priority first, then the nearest centre);
// else the button whose hit margin has it nearest its shape; else a look
// zone. Controls with `skip[i]` set (already held, or Pause) are left out.
int ResolveTouchControlAtPoint(
    const std::vector<IOSTouchControlDefinition>& controls,
    const std::vector<IOSTouchRect>& resolved_frames, IOSTouchPoint point,
    const std::vector<bool>& skip);

// Face buttons (A, B, X, Y) and D-pad arrows: a thumb pressing one can slide
// onto its neighbour. Not triggers, bumpers, Back, Start, Pause, the sticks or
// a button with a second behaviour (hold, double tap) of its own.
bool TouchControlIsFaceButton(const IOSTouchControlDefinition& control);
bool TouchControlSlides(const IOSTouchControlDefinition& control);

struct IOSTouchSlideTarget {
  int primary = -1;
  // A second face button pressed with it: the thumb rests between the two.
  int chord = -1;
};
// The sliding buttons a thumb at `point` presses: the one whose drawn shape
// has it; else the nearest whose hit margin has it, with a second face button
// when its margin has it too. Controls with `skip[i]` set are left out.
IOSTouchSlideTarget ResolveTouchSlideTarget(
    const std::vector<IOSTouchControlDefinition>& controls,
    const std::vector<IOSTouchRect>& resolved_frames, IOSTouchPoint point,
    const std::vector<bool>& skip);

int16_t TouchAxisFromUnit(float unit_value);
bool TouchStatesEqualIgnoringPacket(const IOSTouchResolvedState& left,
                                    const IOSTouchResolvedState& right);
void ApplyTouchActionMapping(const IOSTouchControlDefinition& control,
                             IOSTouchResolvedState* state);
void ApplyTouchActionMappingForAction(IOSTouchAction action,
                                      IOSTouchResolvedState* state);
bool TouchInteractionBehaviorConfigured(
    const IOSTouchInteractionBehavior& behavior);
IOSTouchInteractionBehaviorState ResolveTouchInteractionBehaviorState(
    const IOSTouchInteractionBehavior& behavior,
    const IOSTouchInputCapture& capture, double current_time);
bool TouchControlUsesDeferredPrimaryTap(
    const IOSTouchControlDefinition& control);
IOSTouchPoint MoveStickUnitVectorForCapture(
    const IOSTouchControlDefinition& control, const IOSTouchRect& frame,
    const IOSTouchInputCapture& capture);
bool MoveStickCaptureQualifiesForDoubleTapForward(
    const IOSTouchControlDefinition& control, const IOSTouchRect& frame,
    const IOSTouchInputCapture& capture, double current_time);

}  // namespace xe::hid::touch

#endif  // XENIA_HID_TOUCH_TOUCH_INPUT_RESOLVER_H_
