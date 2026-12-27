/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/ui/ios/touch/touch_layout_library_ios.h"

#include <algorithm>
#include <cctype>
#include <initializer_list>
#include <iterator>
#include <sstream>
#include <utility>
#include <vector>

#include "xenia/config.h"
#include "xenia/ui/ios/touch/touch_overlay_geometry_ios.h"
#include "xenia/ui/ios/touch/touch_overlay_style_ios.h"

using namespace xe::hid::touch;

namespace xe {
namespace ui {
namespace {

struct IOSTouchOfficialLayoutPreset {
  const char* local_id;
  const char* display_name;
  void (*add_controls)(IOSTouchLayoutModel* layout);
};

// A button of a built-in layout; PlaceOfficialTouchLayout gives every control its frames.
struct OfficialButton {
  const char* identifier;
  IOSTouchAction action;
  uint8_t capture_priority;
  IOSTouchTintStyle tint_style;
  IOSTouchControlShape shape = IOSTouchControlShape::kRoundedRect;
  bool keep_held_slide_look = false;
  const char* label = nullptr;
};

void ClearHeldSlide(IOSTouchControlDefinition* control) {
  control->enables_relative_look = false;
  control->drag_output = IOSTouchAnalogOutput::kNone;
  control->relative_look_scale = 1.0f;
  control->analog_tuning.horizontal_scale = 1.0f;
  control->analog_tuning.vertical_scale = 1.0f;
}

IOSTouchInteractionBehavior MakeSecondaryAction(IOSTouchInteractionTrigger trigger,
                                                IOSTouchAction action) {
  IOSTouchInteractionBehavior behavior;
  behavior.trigger = trigger;
  behavior.action = action;
  behavior.hold_seconds = DefaultIOSTouchHoldSecondsForInteractionTrigger(trigger);
  return behavior;
}

void AddMoveStick(IOSTouchLayoutModel* layout, bool move_with_dpad_ring,
                  IOSTouchInteractionBehavior secondary_behavior = {}) {
  IOSTouchControlDefinition control =
      CreateDefaultIOSTouchControlDefinition(IOSTouchControlType::kMoveStick);
  control.visual_opacity = 0.78f;
  control.move_with_dpad_ring = move_with_dpad_ring;
  control.secondary_behavior = secondary_behavior;
  layout->controls.push_back(std::move(control));
}

void AddLookBackdrop(IOSTouchLayoutModel* layout) {
  IOSTouchControlDefinition control =
      CreateDefaultIOSTouchControlDefinition(IOSTouchControlType::kLookSwipeZone);
  control.identifier = "look_background";
  control.has_portrait_frame = true;
  control.portrait_normalized_frame = control.normalized_frame;
  layout->controls.push_back(std::move(control));
}

void AddButtons(IOSTouchLayoutModel* layout, std::initializer_list<OfficialButton> buttons) {
  for (const OfficialButton& button : buttons) {
    IOSTouchControlDefinition control;
    control.identifier = button.identifier;
    control.type = IOSTouchControlType::kActionButton;
    control.shape = button.shape;
    control.activation_radius = 0.5f;
    control.analog_tuning.activation_radius = control.activation_radius;
    control.visual_opacity = 0.92f;
    control.capture_priority = button.capture_priority;
    control.tint_style = button.tint_style;
    ConfigureIOSTouchControlAction(button.action, &control);
    if (!button.keep_held_slide_look) {
      ClearHeldSlide(&control);
    }
    if (button.label) {
      SetIOSTouchControlCustomLabel(button.label, &control);
    }
    layout->controls.push_back(std::move(control));
  }
}

void AddPauseButton(IOSTouchLayoutModel* layout) {
  layout->controls.push_back(
      CreateDefaultIOSTouchControlDefinition(IOSTouchControlType::kPauseButton));
}

void AddSystemButtons(IOSTouchLayoutModel* layout) {
  AddPauseButton(layout);
  AddButtons(layout, {{"back_button", IOSTouchAction::kBack, 250, IOSTouchTintStyle::kSlate},
                      {"start_button", IOSTouchAction::kStart, 250, IOSTouchTintStyle::kSlate}});
}

void AddShoulderPair(IOSTouchLayoutModel* layout) {
  AddButtons(layout,
             {{"left_bumper_button", IOSTouchAction::kLeftBumper, 242, IOSTouchTintStyle::kSky},
              {"right_bumper_button", IOSTouchAction::kRightBumper, 243, IOSTouchTintStyle::kSky}});
}

void AddTriggers(IOSTouchLayoutModel* layout, uint8_t aim_priority, uint8_t fire_priority,
                 bool keep_held_slide_look) {
  constexpr auto kShape = IOSTouchControlShape::kRoundedRect;
  AddButtons(layout, {{"aim_button", IOSTouchAction::kLeftTrigger, aim_priority,
                       IOSTouchTintStyle::kMint, kShape, keep_held_slide_look},
                      {"fire_button", IOSTouchAction::kRightTrigger, fire_priority,
                       IOSTouchTintStyle::kCoral, kShape, keep_held_slide_look}});
}

void AddFaceDiamond(IOSTouchLayoutModel* layout, uint8_t priority = 236) {
  constexpr auto kShape = IOSTouchControlShape::kCircle;
  AddButtons(layout, {{"swap_button", IOSTouchAction::kButtonY, priority, IOSTouchTintStyle::kAmber,
                       kShape},
                      {"reload_button", IOSTouchAction::kButtonX, uint8_t(priority + 1),
                       IOSTouchTintStyle::kSky, kShape},
                      {"melee_button", IOSTouchAction::kButtonB, uint8_t(priority + 2),
                       IOSTouchTintStyle::kRose, kShape},
                      {"jump_button", IOSTouchAction::kButtonA, uint8_t(priority + 3),
                       IOSTouchTintStyle::kMint, kShape}});
}

void AddDpadCross(IOSTouchLayoutModel* layout) {
  constexpr auto kTint = IOSTouchTintStyle::kSlate;
  constexpr auto kShape = IOSTouchControlShape::kRoundedRect;
  AddButtons(layout,
             {{"dpad_up_button", IOSTouchAction::kDpadUp, 232, kTint, kShape, false, "Up"},
              {"dpad_left_button", IOSTouchAction::kDpadLeft, 232, kTint, kShape, false, "Left"},
              {"dpad_right_button", IOSTouchAction::kDpadRight, 232, kTint, kShape, false, "Right"},
              {"dpad_down_button", IOSTouchAction::kDpadDown, 232, kTint, kShape, false, "Down"}});
}

void AddFPSCompactControls(IOSTouchLayoutModel* layout) {
  AddMoveStick(layout, true,
               MakeSecondaryAction(IOSTouchInteractionTrigger::kDoubleTapForward,
                                   IOSTouchAction::kLeftThumb));
  AddLookBackdrop(layout);
  AddSystemButtons(layout);
  AddShoulderPair(layout);
  AddTriggers(layout, 240, 244, true);
  AddFaceDiamond(layout);
  for (auto& control : layout->controls) {
    if (control.identifier == "melee_button") {
      control.secondary_behavior =
          MakeSecondaryAction(IOSTouchInteractionTrigger::kHold, IOSTouchAction::kRightThumb);
    }
  }
}

void AddFPSFullControls(IOSTouchLayoutModel* layout) {
  AddMoveStick(layout, false,
               MakeSecondaryAction(IOSTouchInteractionTrigger::kDoubleTapForward,
                                   IOSTouchAction::kLeftThumb));
  AddLookBackdrop(layout);
  AddSystemButtons(layout);
  AddDpadCross(layout);
  AddShoulderPair(layout);
  AddButtons(layout,
             {{"left_thumb_button", IOSTouchAction::kLeftThumb, 235, IOSTouchTintStyle::kSlate},
              {"right_thumb_button", IOSTouchAction::kRightThumb, 235, IOSTouchTintStyle::kSlate}});
  AddTriggers(layout, 240, 244, true);
  AddFaceDiamond(layout);
}

void AddActionAdventureControls(IOSTouchLayoutModel* layout) {
  AddMoveStick(layout, true);
  AddLookBackdrop(layout);
  AddSystemButtons(layout);
  AddShoulderPair(layout);
  AddTriggers(layout, 238, 239, false);
  AddFaceDiamond(layout);
}

void AddArcadeDpadControls(IOSTouchLayoutModel* layout) {
  AddMoveStick(layout, true);
  AddSystemButtons(layout);
  AddShoulderPair(layout);
  AddTriggers(layout, 236, 237, false);
  AddFaceDiamond(layout);
}

void AddDrivingControls(IOSTouchLayoutModel* layout) {
  AddMoveStick(layout, false);
  SetIOSTouchControlCustomLabel("Steer", &layout->controls.back());
  AddSystemButtons(layout);
  AddShoulderPair(layout);
  AddButtons(layout,
             {{"brake_button", IOSTouchAction::kLeftTrigger, 240, IOSTouchTintStyle::kMint},
              {"throttle_button", IOSTouchAction::kRightTrigger, 244, IOSTouchTintStyle::kCoral}});
  AddFaceDiamond(layout, 232);
}

void AddMinimalStarterControls(IOSTouchLayoutModel* layout) {
  constexpr auto kRounded = IOSTouchControlShape::kRoundedRect;
  constexpr auto kCircle = IOSTouchControlShape::kCircle;
  AddMoveStick(layout, true);
  AddLookBackdrop(layout);
  AddPauseButton(layout);
  AddButtons(
      layout,
      {{"aim_button", IOSTouchAction::kLeftTrigger, 240, IOSTouchTintStyle::kMint, kRounded, true},
       {"reload_button", IOSTouchAction::kButtonX, 236, IOSTouchTintStyle::kSky, kCircle},
       {"jump_button", IOSTouchAction::kButtonA, 238, IOSTouchTintStyle::kMint, kCircle},
       {"fire_button", IOSTouchAction::kRightTrigger, 244, IOSTouchTintStyle::kCoral, kRounded,
        true}});
}

// Where the built-in layouts put their controls, the PlayStation app's way: each control's centre
// so many units (about a face button across) from the corner, edge or middle it keeps to, and its
// size in units. Upright the units are of the controls area under the picture, 7.7 across; sideways
// of the safe area, 6.2 high. (anchor x: -1 left, 0 middle, 1 right; anchor y: -1 top, 1 bottom.)
struct AnchoredPlace {
  const char* identifier;
  int anchor_x;
  int anchor_y;
  float x;
  float y;
  float width;
  float height;
};

using AnchoredPlaces = std::vector<AnchoredPlace>;

void AppendPlaces(AnchoredPlaces* places, const AnchoredPlaces& more) {
  places->insert(places->end(), more.begin(), more.end());
}

// The face buttons in their diamond about a centre measured from the bottom right corner.
AnchoredPlaces FaceDiamond(float x, float y, float reach = 0.97f, float size = 1.0f) {
  return {
      {"swap_button", 1, 1, x, y - reach, size, size},
      {"reload_button", 1, 1, x - reach, y, size, size},
      {"melee_button", 1, 1, x + reach, y, size, size},
      {"jump_button", 1, 1, x, y + reach, size, size},
  };
}

// The D-pad as a cross of four squared keys about a centre measured from the bottom left corner:
// 2.7 units across upright, 2.4 sideways, where it has to fit between the bumper and the stick.
AnchoredPlaces DpadCross(float x, float y, bool portrait) {
  const float across = portrait ? 0.92f : 0.82f, along = portrait ? 0.86f : 0.76f;
  const float reach = across * 0.5f + along * 0.5f + 0.05f;
  return {
      {"dpad_up_button", -1, 1, x, y - reach, across, along},
      {"dpad_left_button", -1, 1, x - reach, y, along, across},
      {"dpad_right_button", -1, 1, x + reach, y, along, across},
      {"dpad_down_button", -1, 1, x, y + reach, across, along},
  };
}

// Bumpers in the top corners, Pause between them, Back and Start beside Pause: for layouts that
// keep the triggers by the thumbs.
AnchoredPlaces BumperRow(bool portrait) {
  if (portrait) {
    constexpr float y = -7.3f;
    return {
        {"left_bumper_button", -1, 1, 1.0f, y, 1.5f, 0.9f},
        {"right_bumper_button", 1, 1, -1.0f, y, 1.5f, 0.9f},
        {"back_button", 0, 1, -1.33f, y, 1.1f, 0.78f},
        {"pause_button", 0, 1, 0.0f, y, 1.25f, 0.82f},
        {"start_button", 0, 1, 1.33f, y, 1.1f, 0.78f},
    };
  }
  return {
      {"left_bumper_button", -1, -1, 1.1f, 0.68f, 1.6f, 0.9f},
      {"right_bumper_button", 1, -1, -1.1f, 0.68f, 1.6f, 0.9f},
      {"pause_button", 0, -1, 0.0f, 0.66f, 1.3f, 0.82f},
      {"back_button", 0, 1, -0.75f, -0.64f, 1.15f, 0.78f},
      {"start_button", 0, 1, 0.75f, -0.64f, 1.15f, 0.78f},
  };
}

// Triggers outside, bumpers inside, in the top corners; Pause between, Back and Start under it.
AnchoredPlaces ShoulderRow(bool portrait) {
  if (portrait) {
    constexpr float y = -7.3f;
    return {
        {"aim_button", -1, 1, 0.9f, y, 1.3f, 0.9f},
        {"left_bumper_button", -1, 1, 2.3f, y, 1.3f, 0.9f},
        {"right_bumper_button", 1, 1, -2.3f, y, 1.3f, 0.9f},
        {"fire_button", 1, 1, -0.9f, y, 1.3f, 0.9f},
        {"pause_button", 0, 1, 0.0f, y, 1.25f, 0.82f},
        {"back_button", 0, 1, -0.7f, -6.2f, 1.1f, 0.78f},
        {"start_button", 0, 1, 0.7f, -6.2f, 1.1f, 0.78f},
    };
  }
  return {
      {"aim_button", -1, -1, 1.05f, 0.68f, 1.5f, 0.9f},
      {"left_bumper_button", -1, -1, 2.7f, 0.68f, 1.5f, 0.9f},
      {"right_bumper_button", 1, -1, -2.7f, 0.68f, 1.5f, 0.9f},
      {"fire_button", 1, -1, -1.05f, 0.68f, 1.5f, 0.9f},
      {"pause_button", 0, -1, 0.0f, 0.66f, 1.3f, 0.82f},
      {"back_button", 0, 1, -0.75f, -0.64f, 1.15f, 0.78f},
      {"start_button", 0, 1, 0.75f, -0.64f, 1.15f, 0.78f},
  };
}

AnchoredPlaces OfficialPlaces(const std::string& id, bool portrait) {
  AnchoredPlaces places;
  // Sideways the stick is larger and nearer the corner, where the thumb rests.
  const AnchoredPlace move = portrait
                                 ? AnchoredPlace{"move_stick", -1, 1, 1.75f, -1.75f, 2.8f, 2.8f}
                                 : AnchoredPlace{"move_stick", -1, 1, 1.85f, -1.85f, 3.2f, 3.2f};
  if (id == kOfficialTouchLayoutFPSCompactLocalID || id == kOfficialTouchLayoutFPSFullLocalID) {
    // Shooters, as the PlayStation app lays out a pad: the stick and Fire under the thumbs, the
    // face buttons above Fire, Aim above the stick (or beside it, under the D-pad). Fire and Aim
    // are upright rounded keys, the shape of a trigger. Sideways Fire sits in the corner and the
    // face buttons up and in from it, where the thumb reaches them, under the bumper.
    AppendPlaces(&places, BumperRow(portrait));
    places.push_back(move);
    if (portrait) {
      places.push_back({"fire_button", 1, 1, -1.85f, -1.6f, 1.5f, 1.8f});
      AppendPlaces(&places, FaceDiamond(-1.85f, -4.45f, 1.05f, 1.12f));
    } else {
      places.push_back({"fire_button", 1, 1, -1.2f, -1.3f, 1.5f, 1.8f});
      AppendPlaces(&places, FaceDiamond(-2.6f, -3.3f, 1.0f, 1.08f));
    }
    if (id == kOfficialTouchLayoutFPSFullLocalID) {
      if (portrait) {
        places.push_back({"aim_button", -1, 1, 3.6f, -3.15f, 1.1f, 1.3f});
        AppendPlaces(&places, DpadCross(1.75f, -4.8f, portrait));
        places.push_back({"left_thumb_button", 0, 1, -0.55f, -0.62f, 0.8f, 0.8f});
        places.push_back({"right_thumb_button", 0, 1, 0.55f, -0.62f, 0.8f, 0.8f});
      } else {
        // Aim above the stick, the D-pad beside it; the left stick click beside Aim, the right one
        // under RB, clear of Back and Start on a narrow screen.
        places.push_back({"aim_button", -1, 1, 1.85f, -4.35f, 1.3f, 1.5f});
        AppendPlaces(&places, DpadCross(4.55f, -2.45f, portrait));
        places.push_back({"left_thumb_button", -1, 1, 3.6f, -4.3f, 0.8f, 0.8f});
        places.push_back({"right_thumb_button", 1, -1, -1.1f, 1.75f, 0.8f, 0.8f});
      }
    } else {
      places.push_back({"aim_button", -1, 1, portrait ? 1.75f : 1.85f, portrait ? -4.4f : -4.35f,
                        1.3f, portrait ? 1.55f : 1.5f});
    }
  } else if (id == kOfficialTouchLayoutDrivingLocalID) {
    AppendPlaces(&places, BumperRow(portrait));
    places.push_back(move);
    places.push_back({"brake_button", 1, 1, -3.1f, -1.6f, 1.4f, 2.2f});
    places.push_back({"throttle_button", 1, 1, -1.25f, -1.85f, 1.6f, 2.7f});
    if (portrait) {
      AppendPlaces(&places, FaceDiamond(-1.95f, -4.9f, 0.86f, 0.9f));
    } else {
      AppendPlaces(&places, FaceDiamond(-2.6f, -4.1f, 0.72f, 0.75f));
    }
  } else if (id == kOfficialTouchLayoutMinimalStarterLocalID) {
    if (portrait) {
      places.push_back({"aim_button", -1, 1, 1.05f, -6.3f, 1.5f, 0.9f});
      places.push_back({"fire_button", 1, 1, -1.05f, -6.3f, 1.5f, 0.9f});
      places.push_back({"pause_button", 0, 1, 0.0f, -6.3f, 1.25f, 0.82f});
    } else {
      places.push_back({"aim_button", -1, -1, 1.1f, 0.68f, 1.6f, 0.9f});
      places.push_back({"fire_button", 1, -1, -1.1f, 0.68f, 1.6f, 0.9f});
      places.push_back({"pause_button", 0, -1, 0.0f, 0.66f, 1.3f, 0.82f});
    }
    places.push_back(move);
    places.push_back({"reload_button", 1, 1, -2.95f, -2.75f, 1.2f, 1.2f});
    places.push_back({"jump_button", 1, 1, -1.8f, -1.65f, 1.3f, 1.3f});
  } else {
    // Action / Adventure and Arcade / D-Pad: the shoulders in the corners as on a pad.
    AppendPlaces(&places, ShoulderRow(portrait));
    places.push_back(move);
    if (portrait) {
      AppendPlaces(&places, FaceDiamond(-1.85f, -2.2f, 1.05f, 1.12f));
    } else {
      AppendPlaces(&places, FaceDiamond(-2.1f, -2.15f, 1.05f, 1.1f));
    }
  }
  return places;
}

void PlaceOfficialTouchLayout(IOSTouchLayoutModel* layout) {
  const std::string id = layout->base_template;
  for (bool portrait : {false, true}) {
    for (const AnchoredPlace& place : OfficialPlaces(id, portrait)) {
      for (auto& control : layout->controls) {
        if (control.identifier != place.identifier) {
          continue;
        }
        const IOSTouchRect frame = TouchAnchoredReferenceFrame(
            portrait, place.anchor_x, place.anchor_y, place.x, place.y, place.width, place.height);
        if (portrait) {
          control.portrait_normalized_frame = frame;
          control.has_portrait_frame = true;
        } else {
          control.normalized_frame = frame;
        }
      }
    }
  }
  // Every control keeps its own shape and colour: the pad's A, B, X and Y round, the triggers
  // squared like triggers in mint and coral, an amber Pause.
  layout->anchored_placement = true;
}

const IOSTouchOfficialLayoutPreset kOfficialTouchLayoutPresets[] = {
    {kOfficialTouchLayoutFPSCompactLocalID, "FPS Compact", &AddFPSCompactControls},
    {kOfficialTouchLayoutFPSFullLocalID, "FPS Full", &AddFPSFullControls},
    {kOfficialTouchLayoutActionAdventureLocalID, "Action / Adventure", &AddActionAdventureControls},
    {kOfficialTouchLayoutArcadeDpadLocalID, "Arcade / D-Pad", &AddArcadeDpadControls},
    {kOfficialTouchLayoutDrivingLocalID, "Driving", &AddDrivingControls},
    {kOfficialTouchLayoutMinimalStarterLocalID, "Minimal Starter", &AddMinimalStarterControls},
};

NSString* const kXeniaTouchLayoutGlobalDefaultLocalIDKey =
    @"XeniaTouchLayoutGlobalDefaultLocalID";
NSString* const kXeniaTouchLayoutFavoriteLocalIDsKey =
    @"XeniaTouchLayoutFavoriteLocalIDs";

const IOSTouchOfficialLayoutPreset* FindOfficialTouchLayoutPreset(
    const std::string& local_id) {
  for (const auto& preset : kOfficialTouchLayoutPresets) {
    if (local_id == preset.local_id) {
      return &preset;
    }
  }
  return nullptr;
}

bool IsObsoleteOfficialTouchLayoutLocalID(const std::string& local_id) {
  return local_id == "fps_standard" || local_id == "fps_ipad" ||
         local_id == "fps_expanded" || local_id == "fps_mirrored";
}

}  // namespace

bool IsOfficialTouchLayoutLocalID(const std::string& local_id) {
  return FindOfficialTouchLayoutPreset(local_id) != nullptr;
}

size_t OfficialTouchLayoutPresetSortOrder(const std::string& local_id) {
  for (size_t index = 0; index < std::size(kOfficialTouchLayoutPresets);
       ++index) {
    if (local_id == kOfficialTouchLayoutPresets[index].local_id) {
      return index;
    }
  }
  return std::size(kOfficialTouchLayoutPresets);
}

std::string NormalizeOfficialTouchLayoutBaseTemplate(
    std::string base_template) {
  if (FindOfficialTouchLayoutPreset(base_template)) {
    return base_template;
  }
  return DefaultOfficialTouchLayoutLocalID();
}

std::string MakeTouchLayoutSlug(std::string value) {
  std::string slug;
  slug.reserve(value.size());
  bool last_was_separator = false;
  for (char c : value) {
    if (std::isalnum(static_cast<unsigned char>(c))) {
      slug.push_back(
          static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
      last_was_separator = false;
      continue;
    }
    if (!last_was_separator && !slug.empty()) {
      slug.push_back('_');
      last_was_separator = true;
    }
  }
  while (!slug.empty() && slug.back() == '_') {
    slug.pop_back();
  }
  return slug.empty() ? "touch_layout" : slug;
}

bool TryNormalizeConfiguredTouchLayoutLocalID(
    const std::string& configured_local_id,
    std::string* normalized_local_id_out) {
  if (!normalized_local_id_out || configured_local_id.empty()) {
    return false;
  }
  if (configured_local_id.find('/') != std::string::npos ||
      configured_local_id.find('\\') != std::string::npos ||
      configured_local_id.find("..") != std::string::npos) {
    return false;
  }
  std::string normalized_local_id = MakeTouchLayoutSlug(configured_local_id);
  if (normalized_local_id.empty() ||
      normalized_local_id != configured_local_id) {
    return false;
  }
  if (IsObsoleteOfficialTouchLayoutLocalID(normalized_local_id)) {
    return false;
  }
  *normalized_local_id_out = std::move(normalized_local_id);
  return true;
}

std::string TouchLayoutBaseTemplateForTable(const toml::table& table) {
  if (auto base_template = table["base_template"].value<std::string>()) {
    return NormalizeOfficialTouchLayoutBaseTemplate(*base_template);
  }
  if (auto layout_id = table["layout_id"].value<std::string>()) {
    return NormalizeOfficialTouchLayoutBaseTemplate(*layout_id);
  }
  return DefaultOfficialTouchLayoutLocalID();
}

std::string DefaultOfficialTouchLayoutLocalID() {
  return UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad
             ? kOfficialTouchLayoutFPSFullLocalID
             : kOfficialTouchLayoutFPSCompactLocalID;
}

IOSTouchLayoutModel MakeTouchLayoutSeedModelForTable(const toml::table& table) {
  return MakeOfficialIOSTouchLayoutModelForLocalID(
      TouchLayoutBaseTemplateForTable(table));
}

IOSTouchLayoutModel MakeOfficialIOSTouchLayoutModelForLocalID(const std::string& local_id) {
  const auto* preset = FindOfficialTouchLayoutPreset(local_id);
  if (!preset) {
    preset = &kOfficialTouchLayoutPresets[0];
  }
  IOSTouchLayoutModel layout;
  layout.layout_id = preset->local_id;
  layout.display_name = preset->display_name;
  layout.author = "XeniOS";
  layout.base_template = preset->local_id;
  preset->add_controls(&layout);
  PlaceOfficialTouchLayout(&layout);
  return layout;
}

UIImage* RenderTouchLayoutThumbnail(const IOSTouchLayoutModel& layout, CGSize size) {
  if (size.width <= 0.0 || size.height <= 0.0) {
    return nil;
  }
  UIGraphicsImageRendererFormat* format =
      [UIGraphicsImageRendererFormat preferredFormat];
  format.opaque = NO;
  format.scale = 0.0;
  UIGraphicsImageRenderer* renderer =
      [[[UIGraphicsImageRenderer alloc] initWithSize:size format:format]
          autorelease];
  return [renderer imageWithActions:^(UIGraphicsImageRendererContext* ctx) {
    CGContextRef cg = ctx.CGContext;
    CGContextSetFillColorWithColor(
        cg, [UIColor colorWithWhite:0.10 alpha:0.95].CGColor);
    CGContextFillRect(cg, CGRectMake(0, 0, size.width, size.height));

    auto draw_control = ^(const IOSTouchControlDefinition& control, CGFloat fill_alpha,
                          CGFloat stroke_alpha) {
      const CGRect frame = CGRectMake(
          control.normalized_frame.x * size.width,
          control.normalized_frame.y * size.height,
          MAX(control.normalized_frame.width * size.width, 2.0),
          MAX(control.normalized_frame.height * size.height, 2.0));
      UIColor* tint =
          XeniaTouchOverlayAccentColor(control.tint_style, control.type);
      CGContextSetFillColorWithColor(
          cg, [tint colorWithAlphaComponent:fill_alpha].CGColor);
      CGContextSetStrokeColorWithColor(
          cg, [tint colorWithAlphaComponent:stroke_alpha].CGColor);
      CGContextSetLineWidth(cg, 0.5);
      const CGFloat corner = control.shape == IOSTouchControlShape::kCircle
                                 ? MIN(frame.size.width, frame.size.height) * 0.5
                                 : MIN(MIN(frame.size.width, frame.size.height) * 0.30, 4.0);
      UIBezierPath* path =
          [UIBezierPath bezierPathWithRoundedRect:frame cornerRadius:corner];
      [path fill];
      [path stroke];
    };

    for (const auto& control : layout.controls) {
      if (control.type == IOSTouchControlType::kLookSwipeZone && control.visual_opacity <= 0.01f) {
        draw_control(control, 0.08, 0.20);
      }
    }

    for (const auto& control : layout.controls) {
      if (control.type == IOSTouchControlType::kLookSwipeZone && control.visual_opacity <= 0.01f) {
        continue;
      }
      const CGFloat opacity =
          static_cast<CGFloat>(std::clamp(control.visual_opacity, 0.15f, 1.0f));
      draw_control(control, 0.18 + 0.40 * opacity, 0.40 + 0.55 * opacity);
    }
  }];
}

std::string ReadGlobalTouchLayoutAssignment() {
  NSString* value = [[NSUserDefaults standardUserDefaults]
      stringForKey:kXeniaTouchLayoutGlobalDefaultLocalIDKey];
  if (!value.length) {
    return std::string();
  }
  std::string normalized;
  if (!TryNormalizeConfiguredTouchLayoutLocalID(std::string([value UTF8String]),
                                                &normalized)) {
    return std::string();
  }
  return normalized;
}

void WriteGlobalTouchLayoutAssignment(const std::string& local_id) {
  NSUserDefaults* defaults = [NSUserDefaults standardUserDefaults];
  if (local_id.empty()) {
    [defaults removeObjectForKey:kXeniaTouchLayoutGlobalDefaultLocalIDKey];
    return;
  }
  std::string normalized;
  if (!TryNormalizeConfiguredTouchLayoutLocalID(local_id, &normalized)) {
    return;
  }
  [defaults setObject:[NSString stringWithUTF8String:normalized.c_str()]
               forKey:kXeniaTouchLayoutGlobalDefaultLocalIDKey];
}

std::string ReadTitleTouchLayoutAssignment(uint32_t title_id) {
  if (!title_id) {
    return std::string();
  }
  toml::table config = config::LoadGameConfig(title_id);
  const toml::table* assignment =
      config[kTouchLayoutAssignmentSection].as_table();
  if (!assignment) {
    return std::string();
  }
  auto local_layout_id = (*assignment)["local_layout_id"].value<std::string>();
  if (!local_layout_id) {
    return std::string();
  }
  std::string normalized;
  if (!TryNormalizeConfiguredTouchLayoutLocalID(*local_layout_id,
                                                &normalized)) {
    return std::string();
  }
  return normalized;
}

bool IsFavoriteTouchLayoutLocalID(const std::string& local_id) {
  std::string normalized;
  if (!TryNormalizeConfiguredTouchLayoutLocalID(local_id, &normalized)) {
    return false;
  }
  NSArray<NSString*>* favorites = [[NSUserDefaults standardUserDefaults]
      stringArrayForKey:kXeniaTouchLayoutFavoriteLocalIDsKey];
  for (NSString* favorite in favorites) {
    if ([favorite isEqualToString:[NSString stringWithUTF8String:normalized.c_str()]]) {
      return true;
    }
  }
  return false;
}

void SetFavoriteTouchLayoutLocalID(const std::string& local_id, bool favorite) {
  std::string normalized;
  if (!TryNormalizeConfiguredTouchLayoutLocalID(local_id, &normalized)) {
    return;
  }
  NSString* favorite_id = [NSString stringWithUTF8String:normalized.c_str()];
  NSArray<NSString*>* stored_favorites = [[NSUserDefaults standardUserDefaults]
      stringArrayForKey:kXeniaTouchLayoutFavoriteLocalIDsKey];
  NSArray<NSString*>* favorite_source =
      stored_favorites ? stored_favorites : [NSArray array];
  NSMutableOrderedSet<NSString*>* favorites =
      [NSMutableOrderedSet orderedSetWithArray:favorite_source];
  if (favorite) {
    [favorites addObject:favorite_id];
  } else {
    [favorites removeObject:favorite_id];
  }
  [[NSUserDefaults standardUserDefaults] setObject:favorites.array
                                            forKey:kXeniaTouchLayoutFavoriteLocalIDsKey];
}

bool TouchLayoutContentMatches(const IOSTouchLayoutModel& a, const IOSTouchLayoutModel& b) {
  std::ostringstream stream_a;
  std::ostringstream stream_b;
  stream_a << EncodeIOSTouchLayoutModel(a);
  stream_b << EncodeIOSTouchLayoutModel(b);
  return stream_a.str() == stream_b.str();
}

}  // namespace ui
}  // namespace xe
