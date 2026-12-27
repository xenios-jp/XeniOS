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
#include <cmath>
#include <optional>
#include <unordered_set>
#include <utility>

namespace xe {
namespace hid {
namespace touch {

namespace {

constexpr float kMinControlSize = 0.05f;
constexpr float kMaxControlSize = 0.98f;
constexpr float kLegacyTouchBehaviorHoldSeconds = 0.18f;
constexpr int64_t kCurrentTouchLayoutSchemaVersion = 5;
constexpr size_t kMaxTouchControlIdentifierLength = 64;

bool UsesLegacyTouchBehaviorHoldDefault(float hold_seconds) {
  return std::abs(hold_seconds - kLegacyTouchBehaviorHoldSeconds) < 0.001f;
}

// The first name of a value is the one written; the others were written by
// older versions.
constexpr IOSTouchName<IOSTouchControlType> kTypeNames[] = {
    {IOSTouchControlType::kActionButton, "action_button"},
    {IOSTouchControlType::kMoveStick, "move_stick"},
    {IOSTouchControlType::kLookSwipeZone, "look_zone"},
    {IOSTouchControlType::kPauseButton, "pause_button"},
};

constexpr IOSTouchName<IOSTouchControlShape> kShapeNames[] = {
    {IOSTouchControlShape::kCircle, "circle"},
    {IOSTouchControlShape::kRoundedRect, "rounded_rect"},
};

constexpr IOSTouchName<IOSTouchInteractionTrigger> kTriggerNames[] = {
    {IOSTouchInteractionTrigger::kNone, "none"},
    {IOSTouchInteractionTrigger::kHold, "hold"},
    {IOSTouchInteractionTrigger::kHoldDrag, "hold_drag"},
    {IOSTouchInteractionTrigger::kDoubleTap, "double_tap"},
    {IOSTouchInteractionTrigger::kDoubleTapForward, "double_tap_forward"},
};

constexpr IOSTouchName<IOSTouchAnalogOutput> kAnalogOutputNames[] = {
    {IOSTouchAnalogOutput::kNone, "none"},
    {IOSTouchAnalogOutput::kLook, "look"},
    {IOSTouchAnalogOutput::kMove, "move"},
    {IOSTouchAnalogOutput::kNone, "off"},
};

constexpr IOSTouchName<IOSTouchTintStyle> kTintStyleNames[] = {
    {IOSTouchTintStyle::kAuto, "auto"},   {IOSTouchTintStyle::kAmber, "amber"},
    {IOSTouchTintStyle::kSky, "sky"},     {IOSTouchTintStyle::kMint, "mint"},
    {IOSTouchTintStyle::kRose, "rose"},   {IOSTouchTintStyle::kLime, "lime"},
    {IOSTouchTintStyle::kCoral, "coral"}, {IOSTouchTintStyle::kSlate, "slate"},
};

constexpr IOSTouchName<IOSTouchAction> kOldActionNames[] = {
    {IOSTouchAction::kButtonA, "jump"},
    {IOSTouchAction::kButtonX, "reload_interact"},
    {IOSTouchAction::kLeftTrigger, "aim"},
    {IOSTouchAction::kRightTrigger, "fire"},
};

// These leave `out` alone, and return false, where `table` has no `key` of the
// type or no such name.
template <typename T, size_t N>
bool ReadName(const toml::table& table, std::string_view key,
              const IOSTouchName<T> (&names)[N], T* out) {
  const auto value = table[key].value<std::string>();
  for (const auto& entry : names) {
    if (value && *value == entry.name) {
      *out = entry.value;
      return true;
    }
  }
  return false;
}

bool ReadAction(const toml::table& table, IOSTouchAction* out) {
  const auto value = table["action"].value<std::string>();
  for (const auto& info : kIOSTouchActions) {
    if (value && *value == info.config_name) {
      *out = info.action;
      return true;
    }
  }
  return ReadName(table, "action", kOldActionNames, out);
}

void ReadBool(const toml::table& table, std::string_view key, bool* out) {
  *out = table[key].value<bool>().value_or(*out);
}

bool ReadFloat(const toml::table& table, std::string_view key, float min_value,
               float max_value, float* out) {
  const auto value = table[key].value<double>();
  if (value) {
    *out = std::clamp(static_cast<float>(*value), min_value, max_value);
  }
  return value.has_value();
}

void ApplyDerivedTouchControlDefaults(IOSTouchControlDefinition* control) {
  if (!control) {
    return;
  }

  if (control->type == IOSTouchControlType::kMoveStick &&
      control->secondary_behavior.trigger ==
          IOSTouchInteractionTrigger::kDoubleTapForward &&
      control->secondary_behavior.action == IOSTouchAction::kNone) {
    control->secondary_behavior.action = IOSTouchAction::kLeftThumb;
  }
}

bool ValidateIOSTouchControlDefinitions(
    const std::vector<IOSTouchControlDefinition>& controls) {
  if (controls.empty() || controls.size() > kMaxIOSTouchControls) {
    return false;
  }

  std::unordered_set<std::string> identifiers;
  size_t move_stick_count = 0;
  size_t look_stick_count = 0;
  size_t look_zone_count = 0;
  size_t pause_button_count = 0;
  for (const auto& control : controls) {
    if (control.identifier.empty() ||
        control.identifier.size() > kMaxTouchControlIdentifierLength ||
        !identifiers.insert(control.identifier).second) {
      return false;
    }

    switch (control.type) {
      case IOSTouchControlType::kMoveStick:
        if (control.action == IOSTouchAction::kLook) {
          ++look_stick_count;
        } else {
          ++move_stick_count;
        }
        break;
      case IOSTouchControlType::kLookSwipeZone:
        ++look_zone_count;
        break;
      case IOSTouchControlType::kPauseButton:
        ++pause_button_count;
        break;
      case IOSTouchControlType::kActionButton:
        break;
    }
  }

  return move_stick_count <= 1 && look_stick_count <= 1 &&
         look_zone_count <= 1 && pause_button_count <= 1;
}

IOSTouchRect ClampNormalizedRect(const IOSTouchRect& rect,
                                 IOSTouchControlType control_type) {
  IOSTouchRect result = rect;
  const float max_control_size =
      control_type == IOSTouchControlType::kLookSwipeZone ? 1.0f
                                                          : kMaxControlSize;
  result.width = std::clamp(result.width, kMinControlSize, max_control_size);
  result.height = std::clamp(result.height, kMinControlSize, max_control_size);
  result.x = std::clamp(result.x, 0.0f, 1.0f - result.width);
  result.y = std::clamp(result.y, 0.0f, 1.0f - result.height);
  return result;
}

void EncodeControlFrame(const IOSTouchRect& rect, toml::table* table) {
  if (!table) {
    return;
  }
  table->insert_or_assign("x", rect.x);
  table->insert_or_assign("y", rect.y);
  table->insert_or_assign("width", rect.width);
  table->insert_or_assign("height", rect.height);
  if (rect.anchor_x || rect.anchor_y) {
    table->insert_or_assign("anchor_x", static_cast<int64_t>(rect.anchor_x));
    table->insert_or_assign("anchor_y", static_cast<int64_t>(rect.anchor_y));
  }
}

void ApplyControlFrame(const toml::table& table, IOSTouchRect* rect,
                       IOSTouchControlType control_type) {
  if (!rect) {
    return;
  }

  IOSTouchRect next_rect = *rect;
  if (auto value = table["x"].value<double>()) {
    next_rect.x = static_cast<float>(*value);
  }
  if (auto value = table["y"].value<double>()) {
    next_rect.y = static_cast<float>(*value);
  }
  if (auto value = table["width"].value<double>()) {
    next_rect.width = static_cast<float>(*value);
  }
  if (auto value = table["height"].value<double>()) {
    next_rect.height = static_cast<float>(*value);
  }
  if (auto value = table["anchor_x"].value<int64_t>()) {
    next_rect.anchor_x =
        static_cast<int8_t>(std::clamp<int64_t>(*value, -1, 1));
  }
  if (auto value = table["anchor_y"].value<int64_t>()) {
    next_rect.anchor_y =
        static_cast<int8_t>(std::clamp<int64_t>(*value, -1, 1));
  }
  *rect = ClampNormalizedRect(next_rect, control_type);
}

void EncodeAnalogTuning(const IOSTouchAnalogTuning& tuning,
                        toml::table* table) {
  if (!table) {
    return;
  }
  table->insert_or_assign("deadzone", tuning.deadzone);
  table->insert_or_assign("activation_radius", tuning.activation_radius);
  table->insert_or_assign("horizontal_scale", tuning.horizontal_scale);
  table->insert_or_assign("vertical_scale", tuning.vertical_scale);
  table->insert_or_assign("diagonal_scale", tuning.diagonal_scale);
  table->insert_or_assign("response_curve", tuning.response_curve);
  table->insert_or_assign("acceleration_scale", tuning.acceleration_scale);
  table->insert_or_assign("smoothing", tuning.smoothing);
  table->insert_or_assign("max_output", tuning.max_output);
  table->insert_or_assign("invert_x", tuning.invert_x);
  table->insert_or_assign("invert_y", tuning.invert_y);
}

void ApplyAnalogTuning(const toml::table& table, IOSTouchAnalogTuning* tuning) {
  ReadFloat(table, "deadzone", 0.0f, 0.95f, &tuning->deadzone);
  ReadFloat(table, "activation_radius", 0.05f, 1.0f,
            &tuning->activation_radius);
  ReadFloat(table, "horizontal_scale", 0.1f, 4.0f, &tuning->horizontal_scale);
  ReadFloat(table, "vertical_scale", 0.1f, 4.0f, &tuning->vertical_scale);
  ReadFloat(table, "diagonal_scale", 0.1f, 4.0f, &tuning->diagonal_scale);
  ReadFloat(table, "response_curve", 0.1f, 4.0f, &tuning->response_curve);
  ReadFloat(table, "acceleration_scale", 0.0f, 2.0f,
            &tuning->acceleration_scale);
  ReadFloat(table, "smoothing", 0.0f, 0.95f, &tuning->smoothing);
  ReadFloat(table, "max_output", 0.1f, 1.0f, &tuning->max_output);
  ReadBool(table, "invert_x", &tuning->invert_x);
  ReadBool(table, "invert_y", &tuning->invert_y);
}

void SyncLegacyLookScaleToAnalogTuning(float relative_look_scale,
                                       IOSTouchAnalogTuning* tuning) {
  if (!tuning) {
    return;
  }
  const float clamped_scale = std::clamp(relative_look_scale, 0.25f, 4.0f);
  tuning->horizontal_scale = clamped_scale;
  tuning->vertical_scale = clamped_scale;
}

void FinalizeAnalogBehaviorFromLegacyFields(
    bool analog_output_overridden, bool analog_tuning_overridden,
    IOSTouchInteractionBehavior* behavior) {
  if (!behavior) {
    return;
  }
  if (!analog_output_overridden && behavior->enables_relative_look) {
    behavior->analog_output = IOSTouchAnalogOutput::kLook;
  }
  if (!analog_tuning_overridden &&
      behavior->analog_output == IOSTouchAnalogOutput::kLook) {
    SyncLegacyLookScaleToAnalogTuning(behavior->relative_look_scale,
                                      &behavior->analog_tuning);
  }
  behavior->enables_relative_look =
      behavior->analog_output == IOSTouchAnalogOutput::kLook;
  if (behavior->enables_relative_look) {
    behavior->relative_look_scale = behavior->analog_tuning.horizontal_scale;
  }
}

void FinalizeAnalogControlFromLegacyFields(bool drag_output_overridden,
                                           bool analog_tuning_overridden,
                                           IOSTouchControlDefinition* control) {
  if (!control) {
    return;
  }
  if (!drag_output_overridden) {
    if (control->enables_relative_look) {
      control->drag_output = IOSTouchAnalogOutput::kLook;
    } else if (control->type == IOSTouchControlType::kLookSwipeZone) {
      control->drag_output = control->action == IOSTouchAction::kMove
                                 ? IOSTouchAnalogOutput::kMove
                                 : IOSTouchAnalogOutput::kLook;
    }
  }
  if (!analog_tuning_overridden) {
    if (control->drag_output == IOSTouchAnalogOutput::kLook ||
        control->type == IOSTouchControlType::kLookSwipeZone) {
      SyncLegacyLookScaleToAnalogTuning(control->relative_look_scale,
                                        &control->analog_tuning);
    }
    control->analog_tuning.deadzone = control->deadzone;
    if (control->activation_radius > 0.0f) {
      control->analog_tuning.activation_radius = control->activation_radius;
    }
  } else {
    control->deadzone = control->analog_tuning.deadzone;
    control->activation_radius = control->analog_tuning.activation_radius;
  }
  control->enables_relative_look =
      control->drag_output == IOSTouchAnalogOutput::kLook;
  if (control->enables_relative_look ||
      control->type == IOSTouchControlType::kLookSwipeZone) {
    control->relative_look_scale = control->analog_tuning.horizontal_scale;
  }
}

void EncodeInteractionBehavior(const IOSTouchInteractionBehavior& behavior,
                               toml::table* table) {
  if (!table) {
    return;
  }
  table->insert_or_assign(
      "trigger", std::string(IOSTouchNameOf(kTriggerNames, behavior.trigger)));
  table->insert_or_assign(
      "action",
      std::string(GetIOSTouchActionInfo(behavior.action).config_name));
  table->insert_or_assign(
      "analog_output",
      std::string(IOSTouchNameOf(kAnalogOutputNames, behavior.analog_output)));
  toml::table tuning_table;
  EncodeAnalogTuning(behavior.analog_tuning, &tuning_table);
  table->insert_or_assign("analog_tuning", std::move(tuning_table));
  table->insert_or_assign("enables_relative_look",
                          behavior.enables_relative_look);
  table->insert_or_assign("relative_look_scale", behavior.relative_look_scale);
  table->insert_or_assign("hold_seconds", behavior.hold_seconds);
  table->insert_or_assign("drag_threshold_points",
                          behavior.drag_threshold_points);
}

void ApplyInteractionBehavior(const toml::table& table,
                              IOSTouchInteractionBehavior* behavior) {
  if (!behavior) {
    return;
  }

  ReadName(table, "trigger", kTriggerNames, &behavior->trigger);
  ReadAction(table, &behavior->action);
  const bool analog_output_overridden = ReadName(
      table, "analog_output", kAnalogOutputNames, &behavior->analog_output);
  const toml::table* tuning_table = table["analog_tuning"].as_table();
  if (tuning_table) {
    ApplyAnalogTuning(*tuning_table, &behavior->analog_tuning);
  }
  ReadBool(table, "enables_relative_look", &behavior->enables_relative_look);
  ReadFloat(table, "relative_look_scale", 0.1f, 2.0f,
            &behavior->relative_look_scale);
  const bool hold_seconds_overridden =
      ReadFloat(table, "hold_seconds", 0.05f, 1.0f, &behavior->hold_seconds);
  ReadFloat(table, "drag_threshold_points", 2.0f, 96.0f,
            &behavior->drag_threshold_points);
  if (!hold_seconds_overridden ||
      UsesLegacyTouchBehaviorHoldDefault(behavior->hold_seconds)) {
    // Older layouts stored trigger-specific defaults directly, so preserve the
    // effective duration when migrating from those legacy values.
    behavior->hold_seconds =
        DefaultIOSTouchHoldSecondsForInteractionTrigger(behavior->trigger);
  }
  if (behavior->trigger == IOSTouchInteractionTrigger::kNone) {
    behavior->enables_relative_look = false;
    behavior->analog_output = IOSTouchAnalogOutput::kNone;
  } else if (behavior->trigger == IOSTouchInteractionTrigger::kHoldDrag &&
             !analog_output_overridden &&
             !table["enables_relative_look"].value<bool>().has_value()) {
    behavior->enables_relative_look = true;
    behavior->analog_output = IOSTouchAnalogOutput::kLook;
  }
  FinalizeAnalogBehaviorFromLegacyFields(analog_output_overridden,
                                         tuning_table != nullptr, behavior);
}

void ApplyStoredControlLabelState(const toml::table& control_table,
                                  IOSTouchControlDefinition* control) {
  if (!control) {
    return;
  }

  std::optional<std::string> stored_label;
  if (auto value = control_table["label"].value<std::string>()) {
    stored_label = TrimIOSTouchLabel(*value);
  }
  std::optional<bool> label_uses_default =
      control_table["label_uses_default"].value<bool>();
  std::optional<bool> label_hidden =
      control_table["label_hidden"].value<bool>();

  if (label_uses_default.has_value()) {
    if (*label_uses_default) {
      ResetIOSTouchControlLabel(control);
    } else if (stored_label.has_value()) {
      SetIOSTouchControlCustomLabel(*stored_label, control);
    } else if (!IOSTouchControlHasCustomLabel(*control)) {
      ResetIOSTouchControlLabel(control);
    }
  } else if (stored_label.has_value()) {
    if (stored_label->empty()) {
      ResetIOSTouchControlLabel(control);
      if (!label_hidden.has_value()) {
        control->label_hidden = true;
      }
    } else if (*stored_label == DefaultIOSTouchControlLabel(*control)) {
      ResetIOSTouchControlLabel(control);
    } else {
      SetIOSTouchControlCustomLabel(*stored_label, control);
    }
  }

  if (label_hidden.has_value()) {
    control->label_hidden = *label_hidden;
  }
}

// Applies what `table` says about a control and leaves the rest as it is.
void ApplyControlTable(const toml::table& table,
                       IOSTouchControlDefinition* control) {
  ReadName(table, "shape", kShapeNames, &control->shape);
  ReadName(table, "tint_style", kTintStyleNames, &control->tint_style);
  IOSTouchAction action = control->action;
  if (ReadAction(table, &action) &&
      IsSupportedIOSTouchPrimaryAction(control->type, action)) {
    ConfigureIOSTouchControlAction(action, control);
  }
  ApplyStoredControlLabelState(table, control);
  ApplyControlFrame(table, &control->normalized_frame, control->type);
  ReadBool(table, "has_portrait_frame", &control->has_portrait_frame);
  if (control->has_portrait_frame) {
    const toml::table* portrait_frame = table["portrait_frame"].as_table();
    // Without its frame the override means nothing.
    control->has_portrait_frame = portrait_frame != nullptr;
    if (portrait_frame) {
      // What the frame leaves out is as in landscape, not zero, as in
      // MutableActiveControlFrameForOrientation.
      control->portrait_normalized_frame = control->normalized_frame;
      ApplyControlFrame(*portrait_frame, &control->portrait_normalized_frame,
                        control->type);
    }
  }
  ReadFloat(table, "deadzone", 0.0f, 1.0f, &control->deadzone);
  ReadFloat(table, "activation_radius", 0.0f, 1.0f,
            &control->activation_radius);
  ReadFloat(table, "visual_opacity", 0.0f, 1.0f, &control->visual_opacity);
  ReadBool(table, "hold_while_captured", &control->hold_while_captured);
  ReadBool(table, "enables_relative_look", &control->enables_relative_look);
  const bool drag_output_overridden =
      ReadName(table, "drag_output", kAnalogOutputNames, &control->drag_output);
  const toml::table* tuning_table = table["analog_tuning"].as_table();
  if (tuning_table) {
    ApplyAnalogTuning(*tuning_table, &control->analog_tuning);
  }
  ReadFloat(table, "relative_look_scale", 0.25f, 4.0f,
            &control->relative_look_scale);
  ReadFloat(table, "held_look_scale", 0.25f, 4.0f, &control->held_look_scale);
  ReadFloat(table, "held_move_scale", 0.25f, 4.0f, &control->held_move_scale);
  ReadBool(table, "move_with_dpad_ring", &control->move_with_dpad_ring);
  if (const toml::table* behavior = table["secondary_behavior"].as_table()) {
    ApplyInteractionBehavior(*behavior, &control->secondary_behavior);
  }
  if (auto value = table["capture_priority"].value<int64_t>()) {
    control->capture_priority =
        static_cast<uint8_t>(std::clamp<int64_t>(*value, 0, 255));
  }
  FinalizeAnalogControlFromLegacyFields(drag_output_overridden,
                                        tuning_table != nullptr, control);
  ApplyDerivedTouchControlDefaults(control);
}

IOSTouchControlDefinition DecodeIOSTouchControlDefinition(
    const toml::table& control_table, size_t control_index) {
  IOSTouchControlType control_type = IOSTouchControlType::kActionButton;
  ReadName(control_table, "type", kTypeNames, &control_type);
  IOSTouchControlDefinition control =
      MakeDefaultIOSTouchControlDefinitionImpl(control_type);
  if (auto value = control_table["id"].value<std::string>()) {
    control.identifier = *value;
  } else {
    control.identifier = std::string(IOSTouchNameOf(kTypeNames, control_type)) +
                         "_" + std::to_string(control_index + 1);
  }
  ApplyControlTable(control_table, &control);
  return control;
}
}  // namespace

toml::table EncodeIOSTouchLayoutModel(const IOSTouchLayoutModel& layout) {
  toml::table table;
  table.insert_or_assign("schema_version", kCurrentTouchLayoutSchemaVersion);
  table.insert_or_assign("layout_id", layout.layout_id);
  table.insert_or_assign("display_name", layout.display_name);
  table.insert_or_assign("author", layout.author);
  table.insert_or_assign("base_template", layout.base_template);
  if (layout.anchored_placement) {
    table.insert_or_assign("anchored_placement", true);
  }

  toml::array controls_array;
  for (const auto& control : layout.controls) {
    toml::table control_table;
    control_table.insert_or_assign("id", control.identifier);
    control_table.insert_or_assign(
        "type", std::string(IOSTouchNameOf(kTypeNames, control.type)));
    control_table.insert_or_assign(
        "shape", std::string(IOSTouchNameOf(kShapeNames, control.shape)));
    control_table.insert_or_assign("label",
                                   IOSTouchConfiguredControlLabel(control));
    control_table.insert_or_assign("label_uses_default",
                                   control.label_uses_default);
    control_table.insert_or_assign("label_hidden", control.label_hidden);
    EncodeControlFrame(control.normalized_frame, &control_table);
    control_table.insert_or_assign("has_portrait_frame",
                                   control.has_portrait_frame);
    if (control.has_portrait_frame) {
      toml::table portrait_frame_table;
      EncodeControlFrame(control.portrait_normalized_frame,
                         &portrait_frame_table);
      control_table.insert_or_assign("portrait_frame",
                                     std::move(portrait_frame_table));
    }
    control_table.insert_or_assign(
        "action",
        std::string(GetIOSTouchActionInfo(control.action).config_name));
    control_table.insert_or_assign("deadzone", control.deadzone);
    control_table.insert_or_assign("activation_radius",
                                   control.activation_radius);
    control_table.insert_or_assign(
        "tint_style",
        std::string(IOSTouchNameOf(kTintStyleNames, control.tint_style)));
    control_table.insert_or_assign("visual_opacity", control.visual_opacity);
    control_table.insert_or_assign("hold_while_captured",
                                   control.hold_while_captured);
    control_table.insert_or_assign("enables_relative_look",
                                   control.enables_relative_look);
    control_table.insert_or_assign(
        "drag_output",
        std::string(IOSTouchNameOf(kAnalogOutputNames, control.drag_output)));
    toml::table analog_tuning_table;
    EncodeAnalogTuning(control.analog_tuning, &analog_tuning_table);
    control_table.insert_or_assign("analog_tuning",
                                   std::move(analog_tuning_table));
    control_table.insert_or_assign("relative_look_scale",
                                   control.relative_look_scale);
    control_table.insert_or_assign("held_look_scale", control.held_look_scale);
    control_table.insert_or_assign("held_move_scale", control.held_move_scale);
    control_table.insert_or_assign("move_with_dpad_ring",
                                   control.move_with_dpad_ring);
    toml::table secondary_behavior_table;
    EncodeInteractionBehavior(control.secondary_behavior,
                              &secondary_behavior_table);
    control_table.insert_or_assign("secondary_behavior",
                                   std::move(secondary_behavior_table));
    control_table.insert_or_assign(
        "capture_priority", static_cast<int64_t>(control.capture_priority));
    controls_array.push_back(std::move(control_table));
  }

  table.insert_or_assign("controls", std::move(controls_array));
  return table;
}

bool ApplyIOSTouchLayoutModel(const toml::table& table,
                              IOSTouchLayoutModel* layout) {
  if (!layout) {
    return false;
  }

  if (auto schema_version = table["schema_version"].value<int64_t>()) {
    if (*schema_version <= 0 ||
        *schema_version > kCurrentTouchLayoutSchemaVersion) {
      return false;
    }
  }

  if (auto value = table["layout_id"].value<std::string>()) {
    layout->layout_id = *value;
  }
  if (auto value = table["display_name"].value<std::string>()) {
    layout->display_name = *value;
  }
  if (auto value = table["author"].value<std::string>()) {
    layout->author = *value;
  }
  if (auto value = table["base_template"].value<std::string>()) {
    layout->base_template = *value;
  }
  // A layout that brings its own controls brings their meaning too; without
  // the key, they were saved before the controls area existed.
  if (auto value = table["anchored_placement"].value<bool>()) {
    layout->anchored_placement = *value;
  } else if (table["controls"].as_array()) {
    layout->anchored_placement = false;
  }

  const toml::array* controls_array = table["controls"].as_array();
  if (controls_array) {
    if (controls_array->size() > kMaxIOSTouchControls) {
      return false;
    }
    std::vector<IOSTouchControlDefinition> controls;
    controls.reserve(controls_array->size());
    size_t control_index = 0;
    for (const auto& control_node : *controls_array) {
      const toml::table* control_table = control_node.as_table();
      if (control_table) {
        controls.push_back(
            DecodeIOSTouchControlDefinition(*control_table, control_index));
        ++control_index;
      }
    }
    if (!ValidateIOSTouchControlDefinitions(controls)) {
      return false;
    }
    layout->controls = std::move(controls);
    return true;
  }

  const toml::table* controls_table = table["controls"].as_table();
  if (!controls_table) {
    return true;
  }

  // Mutate a copy of the seed controls, then swap on validation success.
  // The previous implementation mutated layout->controls in place and only
  // validated after the loop — a malformed override could leave the live
  // layout half-applied and fail validation, leaving partial damage behind.
  std::vector<IOSTouchControlDefinition> controls = layout->controls;
  for (auto& control : controls) {
    if (const toml::table* control_table =
            (*controls_table)[control.identifier].as_table()) {
      ApplyControlTable(*control_table, &control);
    }
  }

  if (!ValidateIOSTouchControlDefinitions(controls)) {
    return false;
  }
  layout->controls = std::move(controls);
  return true;
}

bool IsValidIOSTouchLayoutModel(const IOSTouchLayoutModel& layout) {
  return ValidateIOSTouchControlDefinitions(layout.controls);
}

}  // namespace touch
}  // namespace hid
}  // namespace xe
