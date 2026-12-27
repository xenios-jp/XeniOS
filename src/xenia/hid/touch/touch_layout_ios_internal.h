/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_HID_TOUCH_LAYOUT_IOS_INTERNAL_H_
#define XENIA_HID_TOUCH_LAYOUT_IOS_INTERNAL_H_

#include <cstddef>
#include <cstdint>
#include <string>

#include "xenia/hid/touch/touch_layout_ios.h"

namespace xe {
namespace hid {
namespace touch {

struct IOSTouchActionInfo {
  IOSTouchAction action;
  const char* config_name;
  const char* display_name;
  uint16_t buttons;  // The XInput buttons it holds.
};
inline constexpr IOSTouchActionInfo kIOSTouchActions[] = {
    {IOSTouchAction::kNone, "none", "Unused", 0},
    {IOSTouchAction::kMove, "move", "Move", 0},
    {IOSTouchAction::kLook, "look", "Look", 0},
    {IOSTouchAction::kPauseMenu, "pause", "Pause", 0},
    {IOSTouchAction::kButtonA, "a", "A", hid::X_INPUT_GAMEPAD_A},
    {IOSTouchAction::kButtonB, "b", "B", hid::X_INPUT_GAMEPAD_B},
    {IOSTouchAction::kButtonX, "x", "X", hid::X_INPUT_GAMEPAD_X},
    {IOSTouchAction::kButtonY, "y", "Y", hid::X_INPUT_GAMEPAD_Y},
    {IOSTouchAction::kLeftBumper, "lb", "LB",
     hid::X_INPUT_GAMEPAD_LEFT_SHOULDER},
    {IOSTouchAction::kRightBumper, "rb", "RB",
     hid::X_INPUT_GAMEPAD_RIGHT_SHOULDER},
    {IOSTouchAction::kLeftTrigger, "lt", "LT", 0},
    {IOSTouchAction::kRightTrigger, "rt", "RT", 0},
    {IOSTouchAction::kBack, "back", "Back", hid::X_INPUT_GAMEPAD_BACK},
    {IOSTouchAction::kStart, "start", "Start", hid::X_INPUT_GAMEPAD_START},
    {IOSTouchAction::kLeftThumb, "ls", "LS", hid::X_INPUT_GAMEPAD_LEFT_THUMB},
    {IOSTouchAction::kRightThumb, "rs", "RS", hid::X_INPUT_GAMEPAD_RIGHT_THUMB},
    {IOSTouchAction::kDpadUp, "dpad_up", "D-Pad Up",
     hid::X_INPUT_GAMEPAD_DPAD_UP},
    {IOSTouchAction::kDpadDown, "dpad_down", "D-Pad Down",
     hid::X_INPUT_GAMEPAD_DPAD_DOWN},
    {IOSTouchAction::kDpadLeft, "dpad_left", "D-Pad Left",
     hid::X_INPUT_GAMEPAD_DPAD_LEFT},
    {IOSTouchAction::kDpadRight, "dpad_right", "D-Pad Right",
     hid::X_INPUT_GAMEPAD_DPAD_RIGHT},
};
constexpr const IOSTouchActionInfo& GetIOSTouchActionInfo(
    IOSTouchAction action) {
  for (const auto& info : kIOSTouchActions) {
    if (info.action == action) {
      return info;
    }
  }
  return kIOSTouchActions[0];
}

template <typename T>
struct IOSTouchName {
  T value;
  const char* name;
};
// The first name of `value` in `names`.
template <typename T, size_t N>
const char* IOSTouchNameOf(const IOSTouchName<T> (&names)[N], T value) {
  for (const auto& entry : names) {
    if (entry.value == value) {
      return entry.name;
    }
  }
  return names[0].name;
}

std::string TrimIOSTouchLabel(std::string value);
std::string DefaultIOSTouchControlLabel(
    const IOSTouchControlDefinition& control);
IOSTouchControlDefinition MakeDefaultIOSTouchControlDefinitionImpl(
    IOSTouchControlType type);

}  // namespace touch
}  // namespace hid
}  // namespace xe

#endif  // XENIA_HID_TOUCH_LAYOUT_IOS_INTERNAL_H_
