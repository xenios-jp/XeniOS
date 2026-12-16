/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/hid/touch/touch_input_resolver.h"

#include <cmath>
#include <vector>

#include "third_party/catch/include/catch.hpp"
#include "xenia/hid/input.h"

namespace xe::hid::touch::test {
namespace {

// The mean look deflection per second of a finger moving at `speed` points a
// second, sampled every `sample_seconds`, each sample held and faded over
// `hold_seconds` until the next.
float MeanLookOutput(float speed, float sample_seconds, float hold_seconds) {
  const float move = speed * sample_seconds *
                     TouchLookSampleScale(sample_seconds, hold_seconds);
  constexpr int kSteps = 1000;
  float sum = 0.0f;
  for (int i = 0; i < kSteps; ++i) {
    const float age = sample_seconds * (i + 0.5f) / kSteps;
    sum += move * std::max(0.0f, 1.0f - age / hold_seconds);
  }
  return sum / kSteps;
}

}  // namespace

TEST_CASE("Touch look turns as fast at any touch rate") {
  constexpr float kHold = 0.10f;
  // 120 Hz is the reference: unchanged.
  REQUIRE(TouchLookSampleScale(1.0f / 120.0f, kHold) == Approx(1.0f));
  const float at_120 = MeanLookOutput(500.0f, 1.0f / 120.0f, kHold);
  REQUIRE(MeanLookOutput(500.0f, 1.0f / 60.0f, kHold) ==
          Approx(at_120).epsilon(0.005));
  REQUIRE(MeanLookOutput(500.0f, 1.0f / 240.0f, kHold) ==
          Approx(at_120).epsilon(0.005));
  // A hold shorter than the sample gap.
  REQUIRE(MeanLookOutput(500.0f, 1.0f / 60.0f, 0.012f) ==
          Approx(MeanLookOutput(500.0f, 1.0f / 120.0f, 0.012f)).epsilon(0.005));
  // A finger that rested before moving: one sample's worth, not less.
  REQUIRE(TouchLookSampleScale(0.5f, kHold) ==
          Approx(TouchLookSampleScale(1.0f / 30.0f, kHold)));
}

namespace {

IOSTouchControlDefinition Button(
    IOSTouchAction action, uint8_t priority,
    IOSTouchControlShape shape = IOSTouchControlShape::kCircle) {
  IOSTouchControlDefinition control;
  control.type = IOSTouchControlType::kActionButton;
  control.shape = shape;
  control.capture_priority = priority;
  ConfigureIOSTouchControlAction(action, &control);
  return control;
}

}  // namespace

TEST_CASE("Touch buttons have an invisible hit margin") {
  const IOSTouchControlDefinition a = Button(IOSTouchAction::kButtonA, 245);
  const IOSTouchRect frame{100.0f, 100.0f, 60.0f, 60.0f};
  // Drawn circle radius 30 about (130, 130).
  REQUIRE(TouchControlDistanceOutside(a, frame, {130.0f, 130.0f}) == 0.0f);
  REQUIRE(TouchControlDistanceOutside(a, frame, {130.0f, 60.0f}) ==
          Approx(40.0f));
  // A corner of the frame is outside the circle.
  REQUIRE_FALSE(TouchControlContainsPoint(a, frame, {102.0f, 102.0f}));
  REQUIRE(TouchControlHitContainsPoint(a, frame, {130.0f, 92.0f}));
  REQUIRE_FALSE(TouchControlHitContainsPoint(a, frame, {130.0f, 88.0f}));
  // A capsule grows evenly.
  const IOSTouchRect capsule{0.0f, 0.0f, 120.0f, 40.0f};
  REQUIRE(TouchControlDistanceOutside(a, capsule, {60.0f, 50.0f}) ==
          Approx(10.0f));
  REQUIRE(TouchControlDistanceOutside(a, capsule, {-10.0f, 20.0f}) ==
          Approx(10.0f));
  // Rounded rectangles too.
  const IOSTouchControlDefinition back =
      Button(IOSTouchAction::kBack, 250, IOSTouchControlShape::kRoundedRect);
  REQUIRE(TouchControlHitContainsPoint(back, capsule, {125.0f, 20.0f}));
  REQUIRE_FALSE(TouchControlHitContainsPoint(back, capsule, {135.0f, 20.0f}));

  // None for the stick, the look zone or Pause.
  IOSTouchControlDefinition stick;
  stick.type = IOSTouchControlType::kMoveStick;
  REQUIRE(TouchControlHitMargin(stick) == 0.0f);
  IOSTouchControlDefinition look;
  look.type = IOSTouchControlType::kLookSwipeZone;
  REQUIRE(TouchControlHitMargin(look) == 0.0f);
  IOSTouchControlDefinition pause;
  pause.type = IOSTouchControlType::kPauseButton;
  REQUIRE(TouchControlHitMargin(pause) == 0.0f);
}

TEST_CASE("Touch input resolver picks the control a touch lands on") {
  IOSTouchControlDefinition look;
  look.type = IOSTouchControlType::kLookSwipeZone;
  look.shape = IOSTouchControlShape::kRoundedRect;
  look.capture_priority = 8;
  IOSTouchControlDefinition stick;
  stick.type = IOSTouchControlType::kMoveStick;
  stick.shape = IOSTouchControlShape::kCircle;
  stick.capture_priority = 220;
  const std::vector<IOSTouchControlDefinition> controls = {
      look, stick, Button(IOSTouchAction::kButtonA, 245),
      Button(IOSTouchAction::kButtonB, 246)};
  const std::vector<IOSTouchRect> frames = {
      {0.0f, 0.0f, 800.0f, 400.0f},     // the whole screen
      {20.0f, 200.0f, 160.0f, 160.0f},  // stick, centre (100, 280)
      {600.0f, 300.0f, 60.0f, 60.0f},   // A, centre (630, 330)
      {676.0f, 300.0f, 60.0f, 60.0f},   // B, centre (706, 330), 16 apart
  };
  const std::vector<bool> none(controls.size(), false);
  auto at = [&](float x, float y) {
    return ResolveTouchControlAtPoint(controls, frames, {x, y}, none);
  };
  REQUIRE(at(630.0f, 330.0f) == 2);
  REQUIRE(at(400.0f, 100.0f) == 0);  // only the look zone
  // Just past A's edge: A's margin, not the look zone.
  REQUIRE(at(630.0f, 296.0f) == 2);
  // In the gap between A and B: the nearer one.
  REQUIRE(at(664.0f, 330.0f) == 2);
  REQUIRE(at(672.0f, 330.0f) == 3);
  // Margins never take the stick's own area.
  IOSTouchRect near_stick = frames[2];
  near_stick.x = 186.0f;  // A 6 points right of the stick's frame
  near_stick.y = 250.0f;
  std::vector<IOSTouchRect> crowded = frames;
  crowded[2] = near_stick;
  REQUIRE(ResolveTouchControlAtPoint(controls, crowded, {178.0f, 280.0f},
                                     none) == 1);
  // A held control is left out.
  std::vector<bool> skip_a(controls.size(), false);
  skip_a[2] = true;
  REQUIRE(ResolveTouchControlAtPoint(controls, frames, {630.0f, 330.0f},
                                     skip_a) == 0);
}

TEST_CASE("Touch thumbs slide between face buttons and D-pad arrows") {
  IOSTouchControlDefinition lb = Button(IOSTouchAction::kLeftBumper, 242);
  IOSTouchControlDefinition held_y = Button(IOSTouchAction::kButtonY, 244);
  held_y.secondary_behavior.trigger = IOSTouchInteractionTrigger::kHold;
  held_y.secondary_behavior.action = IOSTouchAction::kButtonX;
  REQUIRE(TouchControlSlides(Button(IOSTouchAction::kButtonA, 245)));
  REQUIRE(TouchControlSlides(Button(IOSTouchAction::kDpadUp, 245)));
  REQUIRE_FALSE(TouchControlSlides(lb));
  REQUIRE_FALSE(TouchControlSlides(Button(IOSTouchAction::kRightTrigger, 245)));
  REQUIRE_FALSE(TouchControlSlides(Button(IOSTouchAction::kStart, 245)));
  REQUIRE_FALSE(TouchControlSlides(held_y));

  const std::vector<IOSTouchControlDefinition> controls = {
      Button(IOSTouchAction::kButtonA, 245),
      Button(IOSTouchAction::kButtonB, 246), lb,
      Button(IOSTouchAction::kDpadUp, 240),
      Button(IOSTouchAction::kDpadRight, 240)};
  const std::vector<IOSTouchRect> frames = {
      {600.0f, 300.0f, 60.0f, 60.0f},  // A
      {676.0f, 300.0f, 60.0f, 60.0f},  // B, 16 points right of A
      {744.0f, 300.0f, 60.0f, 60.0f},  // LB, 8 points right of B
      {100.0f, 100.0f, 50.0f, 50.0f},  // up
      {150.0f, 140.0f, 50.0f, 50.0f},  // right
  };
  const std::vector<bool> none(controls.size(), false);
  auto at = [&](float x, float y) {
    return ResolveTouchSlideTarget(controls, frames, {x, y}, none);
  };
  // On A: A alone.
  IOSTouchSlideTarget t = at(630.0f, 330.0f);
  REQUIRE(t.primary == 0);
  REQUIRE(t.chord == -1);
  // Slid onto B.
  REQUIRE(at(706.0f, 330.0f).primary == 1);
  // Resting between A and B: both.
  t = at(667.0f, 330.0f);
  REQUIRE(t.primary == 0);
  REQUIRE(t.chord == 1);
  t = at(670.0f, 330.0f);
  REQUIRE(t.primary == 1);
  REQUIRE(t.chord == 0);
  // Never onto the bumper, nor a chord with it.
  t = at(740.0f, 330.0f);
  REQUIRE(t.primary == 1);
  REQUIRE(t.chord == -1);
  REQUIRE(at(774.0f, 330.0f).primary == -1);
  // D-pad arrows hand over but don't chord (diagonals are the D-pad's own).
  REQUIRE(at(175.0f, 165.0f).primary == 4);
  t = at(148.0f, 145.0f);
  REQUIRE(t.primary == 3);
  REQUIRE(t.chord == -1);
  // Off everything: none.
  REQUIRE(at(400.0f, 30.0f).primary == -1);
  // A button another touch holds is left out.
  std::vector<bool> skip_b(controls.size(), false);
  skip_b[1] = true;
  REQUIRE(ResolveTouchSlideTarget(controls, frames, {706.0f, 330.0f}, skip_b)
              .primary == -1);
}

TEST_CASE("Touch D-pads play eight ways and follow the thumb") {
  const IOSTouchPoint c{100.0f, 100.0f};
  auto dir = [&](float degrees, uint8_t previous = 0) {
    const float r = degrees * 3.14159265f / 180.0f;
    return ResolveTouchDpadDirections(
        c, {c.x + 50.0f * std::cos(r), c.y + 50.0f * std::sin(r)}, 20.0f,
        previous);
  };
  REQUIRE(dir(0.0f) == kIOSTouchDpadRight);
  REQUIRE(dir(20.0f) == kIOSTouchDpadRight);
  REQUIRE(dir(25.0f) == (kIOSTouchDpadRight | kIOSTouchDpadDown));
  REQUIRE(dir(45.0f) == (kIOSTouchDpadRight | kIOSTouchDpadDown));
  REQUIRE(dir(70.0f) == kIOSTouchDpadDown);
  REQUIRE(dir(135.0f) == (kIOSTouchDpadDown | kIOSTouchDpadLeft));
  REQUIRE(dir(180.0f) == kIOSTouchDpadLeft);
  REQUIRE(dir(-135.0f) == (kIOSTouchDpadLeft | kIOSTouchDpadUp));
  REQUIRE(dir(-90.0f) == kIOSTouchDpadUp);
  REQUIRE(dir(-45.0f) == (kIOSTouchDpadUp | kIOSTouchDpadRight));
  // In the middle the last directions hold.
  REQUIRE(ResolveTouchDpadDirections(c, {105.0f, 95.0f}, 20.0f,
                                     kIOSTouchDpadLeft) == kIOSTouchDpadLeft);
  REQUIRE(TouchDpadButtons(kIOSTouchDpadUp | kIOSTouchDpadLeft) ==
          (X_INPUT_GAMEPAD_DPAD_UP | X_INPUT_GAMEPAD_DPAD_LEFT));

  // The Move + D-pad ring keeps its stick: inside it, a ring touch holds.
  const IOSTouchRect ring{0.0f, 0.0f, 200.0f, 200.0f};
  REQUIRE(TouchComboStickRadius(ring) == Approx(72.0f));

  // Four arrows as one D-pad.
  const std::vector<IOSTouchControlDefinition> controls = {
      Button(IOSTouchAction::kDpadUp, 240),
      Button(IOSTouchAction::kDpadDown, 240),
      Button(IOSTouchAction::kDpadLeft, 240),
      Button(IOSTouchAction::kDpadRight, 240),
      Button(IOSTouchAction::kButtonA, 245)};
  const std::vector<IOSTouchRect> frames = {
      {125.0f, 50.0f, 50.0f, 50.0f},   // up, centre (150, 75)
      {125.0f, 200.0f, 50.0f, 50.0f},  // down, centre (150, 225)
      {50.0f, 125.0f, 50.0f, 50.0f},   // left, centre (75, 150)
      {200.0f, 125.0f, 50.0f, 50.0f},  // right, centre (225, 150)
      {600.0f, 300.0f, 60.0f, 60.0f}};
  const IOSTouchDpadCross cross = FindTouchDpadCross(controls, frames);
  REQUIRE(cross.valid);
  REQUIRE(cross.centre.x == Approx(150.0f));
  REQUIRE(cross.centre.y == Approx(150.0f));
  REQUIRE(cross.arrows[3] == 3);
  REQUIRE(ResolveTouchDpadCrossDirections(cross, {150.0f, 75.0f}, 0) ==
          kIOSTouchDpadUp);
  // The corner between up and right: both.
  REQUIRE(ResolveTouchDpadCrossDirections(cross, {200.0f, 100.0f}, 0) ==
          (kIOSTouchDpadUp | kIOSTouchDpadRight));
  // The middle keeps what was held; far off lets go.
  REQUIRE(ResolveTouchDpadCrossDirections(
              cross, {155.0f, 150.0f}, kIOSTouchDpadDown) == kIOSTouchDpadDown);
  REQUIRE(ResolveTouchDpadCrossDirections(cross, {400.0f, 150.0f},
                                          kIOSTouchDpadRight) == 0);
  // Missing an arrow: not a D-pad.
  std::vector<IOSTouchControlDefinition> three = controls;
  three[3] = Button(IOSTouchAction::kButtonB, 245);
  REQUIRE_FALSE(FindTouchDpadCross(three, frames).valid);
}

}  // namespace xe::hid::touch::test
