/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/hid/touch/touch_layout_ios_internal.h"

#include <algorithm>
#include <cctype>
#include <utility>

namespace xe {
namespace hid {
namespace touch {

namespace {

constexpr IOSTouchName<IOSTouchInteractionTrigger> kTriggerLabels[] = {
    {IOSTouchInteractionTrigger::kNone, "Off"},
    {IOSTouchInteractionTrigger::kHold, "Hold"},
    {IOSTouchInteractionTrigger::kHoldDrag, "Hold + Drag"},
    {IOSTouchInteractionTrigger::kDoubleTap, "Double Tap"},
    {IOSTouchInteractionTrigger::kDoubleTapForward, "Double Tap Forward"},
};

constexpr IOSTouchName<IOSTouchAnalogOutput> kAnalogOutputLabels[] = {
    {IOSTouchAnalogOutput::kNone, "Off"},
    {IOSTouchAnalogOutput::kLook, "Look"},
    {IOSTouchAnalogOutput::kMove, "Move"},
};

constexpr IOSTouchName<IOSTouchTintStyle> kTintStyleLabels[] = {
    {IOSTouchTintStyle::kAuto, "Auto"},   {IOSTouchTintStyle::kAmber, "Amber"},
    {IOSTouchTintStyle::kSky, "Sky"},     {IOSTouchTintStyle::kMint, "Mint"},
    {IOSTouchTintStyle::kRose, "Rose"},   {IOSTouchTintStyle::kLime, "Lime"},
    {IOSTouchTintStyle::kCoral, "Coral"}, {IOSTouchTintStyle::kSlate, "Slate"},
};

}  // namespace

std::string TrimIOSTouchLabel(std::string value) {
  auto not_space = [](char c) {
    return !std::isspace(static_cast<unsigned char>(c));
  };
  auto begin = std::find_if(value.begin(), value.end(), not_space);
  if (begin == value.end()) {
    return {};
  }
  auto end = std::find_if(value.rbegin(), value.rend(), not_space).base();
  return std::string(begin, end);
}

std::string DefaultIOSTouchControlLabel(
    const IOSTouchControlDefinition& control) {
  return std::string(IOSTouchActionDisplayName(control.action));
}

bool IsSupportedIOSTouchPrimaryAction(IOSTouchControlType control_type,
                                      IOSTouchAction action) {
  switch (control_type) {
    case IOSTouchControlType::kMoveStick:
      return action == IOSTouchAction::kMove || action == IOSTouchAction::kLook;
    case IOSTouchControlType::kLookSwipeZone:
      return action == IOSTouchAction::kLook || action == IOSTouchAction::kMove;
    case IOSTouchControlType::kPauseButton:
      return action == IOSTouchAction::kPauseMenu;
    case IOSTouchControlType::kActionButton:
      return IsEditableIOSTouchAction(action);
  }
  return false;
}

bool IsEditableIOSTouchAction(IOSTouchAction action) {
  return std::find(kIOSTouchEditableActions.begin(),
                   kIOSTouchEditableActions.end(),
                   action) != kIOSTouchEditableActions.end();
}

const char* IOSTouchActionDisplayName(IOSTouchAction action) {
  return GetIOSTouchActionInfo(action).display_name;
}

const char* IOSTouchInteractionTriggerDisplayName(
    IOSTouchInteractionTrigger trigger) {
  return IOSTouchNameOf(kTriggerLabels, trigger);
}

const char* IOSTouchAnalogOutputDisplayName(IOSTouchAnalogOutput output) {
  return IOSTouchNameOf(kAnalogOutputLabels, output);
}

const char* IOSTouchTintStyleDisplayName(IOSTouchTintStyle tint_style) {
  return IOSTouchNameOf(kTintStyleLabels, tint_style);
}

float DefaultIOSTouchHoldSecondsForInteractionTrigger(
    IOSTouchInteractionTrigger trigger) {
  switch (trigger) {
    case IOSTouchInteractionTrigger::kHoldDrag:
      return 0.16f;
    case IOSTouchInteractionTrigger::kDoubleTap:
    case IOSTouchInteractionTrigger::kDoubleTapForward:
      return 0.24f;
    default:
      return 0.30f;
  }
}

bool IOSTouchControlHasCustomLabel(const IOSTouchControlDefinition& control) {
  return !control.label_uses_default && !control.label.empty();
}

std::string IOSTouchConfiguredControlLabel(
    const IOSTouchControlDefinition& control) {
  if (!control.label_uses_default && !control.label.empty()) {
    return control.label;
  }
  return DefaultIOSTouchControlLabel(control);
}

std::string IOSTouchVisibleControlLabel(
    const IOSTouchControlDefinition& control) {
  if (control.label_hidden) {
    return {};
  }
  return IOSTouchConfiguredControlLabel(control);
}

void SetIOSTouchControlCustomLabel(std::string label,
                                   IOSTouchControlDefinition* control) {
  if (!control) {
    return;
  }

  label = TrimIOSTouchLabel(std::move(label));
  if (label.empty()) {
    ResetIOSTouchControlLabel(control);
    return;
  }

  control->label = std::move(label);
  control->label_uses_default = false;
}

void ResetIOSTouchControlLabel(IOSTouchControlDefinition* control) {
  if (!control) {
    return;
  }

  control->label.clear();
  control->label_uses_default = true;
}

bool ConfigureIOSTouchControlAction(IOSTouchAction action,
                                    IOSTouchControlDefinition* control) {
  if (!control) {
    return false;
  }

  IOSTouchControlDefinition updated = *control;
  const bool keep_custom_label = IOSTouchControlHasCustomLabel(updated);
  updated.action = action;
  if (!keep_custom_label) {
    ResetIOSTouchControlLabel(&updated);
  }
  updated.mapped_buttons = GetIOSTouchActionInfo(action).buttons;
  updated.mapped_left_trigger = 0;
  updated.mapped_right_trigger = 0;
  updated.hold_while_captured = false;
  updated.enables_relative_look = false;
  updated.drag_output = IOSTouchAnalogOutput::kNone;
  updated.analog_tuning.horizontal_scale = 1.0f;
  updated.analog_tuning.vertical_scale = 1.0f;
  updated.relative_look_scale = 1.0f;
  updated.held_look_scale = 1.0f;
  updated.held_move_scale = 1.0f;

  if (action == IOSTouchAction::kLeftTrigger ||
      action == IOSTouchAction::kRightTrigger) {
    const bool left = action == IOSTouchAction::kLeftTrigger;
    (left ? updated.mapped_left_trigger : updated.mapped_right_trigger) = 255;
    updated.hold_while_captured = true;
    updated.enables_relative_look = true;
    updated.drag_output = IOSTouchAnalogOutput::kLook;
    updated.relative_look_scale = left ? 0.80f : 0.92f;
    updated.analog_tuning.horizontal_scale = updated.relative_look_scale;
    updated.analog_tuning.vertical_scale = updated.relative_look_scale;
  }

  *control = std::move(updated);
  return true;
}

}  // namespace touch
}  // namespace hid
}  // namespace xe
