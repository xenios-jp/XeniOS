/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_TOUCH_OVERLAY_GEOMETRY_IOS_H_
#define XENIA_UI_IOS_TOUCH_OVERLAY_GEOMETRY_IOS_H_

#import <UIKit/UIKit.h>

#include <cstddef>
#include <cstdint>
#include <vector>

#include "xenia/hid/touch/touch_layout_ios.h"

// A view that shows a touch layout and knows where the game picture is.
@protocol XeniaTouchUprightAreaProvider <NSObject>
- (BOOL)xeniaTouchUsesAnchoredPlacement;
- (CGRect)xeniaTouchPictureFrame;
@end

namespace xe {
namespace ui {

struct AxisAlignmentSnapResult {
  float origin = 0.0f;
  float guide = 0.0f;
  float snapped_origin = 0.0f;
  bool active = false;
};

struct ScalarSnapResult {
  float value = 0.0f;
  float distance = 0.0f;
  float snapped_value = 0.0f;
  bool active = false;
};

enum class TouchEditGestureMode : uint8_t {
  kMove = 0,
  kResize,
};

struct TouchEditSnapOptions {
  bool grid_enabled = false;
  CGFloat grid_spacing = 0.0f;
  CGFloat move_snap_threshold = 0.0f;
  CGFloat resize_snap_threshold = 0.0f;
  const float* canonical_control_sizes = nullptr;
  size_t canonical_control_size_count = 0;
};

struct TouchEditSnapResult {
  xe::hid::touch::IOSTouchRect frame;
  std::vector<CGFloat> vertical_guides;
  std::vector<CGFloat> horizontal_guides;
};

CGRect CGRectFromTouchRect(const xe::hid::touch::IOSTouchRect& rect);

// Layouts marked `anchored_placement` are drawn for a reference phone (402 x 874 points) and placed
// on any screen the way the PlayStation app places its controls: each control keeps its distance to
// the corner, edge or middle it is anchored to, in units of about a face button's size, and is
// sized in that unit. Upright, the controls area is the space below the picture (the reference: 552
// points under a 16:9 picture); sideways, the safe area (the reference: 750 x 381).
constexpr CGFloat kTouchUprightRefWidth = 402.0;
constexpr CGFloat kTouchUprightRefHeight = 552.0;
constexpr CGFloat kTouchSidewaysRefWidth = 750.0;
constexpr CGFloat kTouchSidewaysRefHeight = 381.0;
struct TouchAnchoredSpace {
  // The controls area on this screen, and the view, which no control leaves.
  CGRect area = CGRectZero;
  CGRect bounds = CGRectZero;
  // Points per unit here and on the reference phone.
  CGFloat unit = 0.0;
  CGFloat ref_unit = 1.0;
  CGFloat ref_width = 1.0;
  CGFloat ref_height = 1.0;
  CGFloat scale() const { return unit / ref_unit; }
};
// The controls area and unit of a screen: `picture` is the game picture in `bounds`.
// Upright, how tall a picture starting under the status area can be while the anchored controls
// keep their full size below it; 0 when the screen has no room for that.
CGFloat TouchUprightPictureHeightAboveControls(CGRect bounds, UIEdgeInsets safe_insets);
TouchAnchoredSpace TouchAnchoredSpaceFor(CGRect bounds, UIEdgeInsets safe_insets, CGRect picture,
                                         bool portrait);
// For a view that shows an anchored layout (see XeniaTouchUprightAreaProvider); false otherwise,
// and for swipe-to-look zones, which keep the whole screen.
bool TouchAnchoredSpaceForView(UIView* view, xe::hid::touch::IOSTouchControlType control_type,
                               TouchAnchoredSpace* space);
xe::hid::touch::IOSTouchRect ResolveAnchoredControlFrame(const xe::hid::touch::IOSTouchRect& frame,
                                                         const TouchAnchoredSpace& space);
// The frame for a control placed at `resolved`, anchored to the nearest corner, edge or middle
// (by thirds of the area), or keeping the anchors of `keep_anchors_of` when given.
xe::hid::touch::IOSTouchRect AnchoredControlFrameFromResolvedFrame(
    const xe::hid::touch::IOSTouchRect& resolved, const TouchAnchoredSpace& space,
    xe::hid::touch::IOSTouchControlType control_type,
    const xe::hid::touch::IOSTouchRect* keep_anchors_of = nullptr);
// A built-in control authored the PlayStation app's way: centre `x`, `y` units from the anchor,
// `width` x `height` units, as a frame of the reference phone.
xe::hid::touch::IOSTouchRect TouchAnchoredReferenceFrame(bool portrait, int anchor_x, int anchor_y,
                                                         float x, float y, float width,
                                                         float height);
bool TouchOverlayIsPortraitForView(UIView* view);
xe::hid::touch::IOSTouchLayoutSpace TouchLayoutSpaceForView(UIView* view);
xe::hid::touch::IOSTouchLayoutSpace TouchSafeAreaSpaceForView(UIView* view);
xe::hid::touch::IOSTouchLayoutSpace TouchControlPositionSpaceForControlType(
    UIView* view, xe::hid::touch::IOSTouchControlType control_type);
xe::hid::touch::IOSTouchLayoutSpace TouchControlSizeSpaceForControlType(
    UIView* view, xe::hid::touch::IOSTouchControlType control_type);
xe::hid::touch::IOSTouchRect ClampNormalizedControlFrame(
    const xe::hid::touch::IOSTouchRect& rect, xe::hid::touch::IOSTouchControlType control_type);
xe::hid::touch::IOSTouchRect ResolveNormalizedControlFrame(
    const xe::hid::touch::IOSTouchRect& normalized_frame,
    const xe::hid::touch::IOSTouchLayoutSpace& position_space,
    const xe::hid::touch::IOSTouchLayoutSpace& size_space,
    xe::hid::touch::IOSTouchControlType control_type);
xe::hid::touch::IOSTouchRect ResolveNormalizedControlFrame(
    const xe::hid::touch::IOSTouchRect& normalized_frame,
    const xe::hid::touch::IOSTouchLayoutSpace& safe_area,
    xe::hid::touch::IOSTouchControlType control_type);
xe::hid::touch::IOSTouchRect NormalizedControlFrameFromResolvedFrame(
    const xe::hid::touch::IOSTouchRect& resolved_frame,
    const xe::hid::touch::IOSTouchLayoutSpace& position_space,
    const xe::hid::touch::IOSTouchLayoutSpace& size_space,
    xe::hid::touch::IOSTouchControlType control_type);
xe::hid::touch::IOSTouchRect NormalizedControlFrameFromResolvedFrame(
    const xe::hid::touch::IOSTouchRect& resolved_frame,
    const xe::hid::touch::IOSTouchLayoutSpace& safe_area,
    xe::hid::touch::IOSTouchControlType control_type);
AxisAlignmentSnapResult SoftSnapFrameOrigin(float origin, float extent,
                                            const std::vector<float>& targets, float threshold);
ScalarSnapResult SoftSnapScalar(float value, const std::vector<float>& targets, float threshold);
void AppendUniqueGuidePosition(std::vector<CGFloat>& guides, CGFloat guide);
TouchEditSnapResult SnapTouchEditResolvedFrame(
    size_t control_index, const std::vector<xe::hid::touch::IOSTouchControlDefinition>& controls,
    const std::vector<xe::hid::touch::IOSTouchRect>& resolved_control_frames,
    const xe::hid::touch::IOSTouchRect& candidate_frame,
    const xe::hid::touch::IOSTouchLayoutSpace& position_space,
    const xe::hid::touch::IOSTouchLayoutSpace& size_space, TouchEditGestureMode gesture_mode,
    bool preserve_aspect_ratio, bool preserve_center, const TouchEditSnapOptions& options);

}  // namespace ui
}  // namespace xe

#endif  // XENIA_UI_IOS_TOUCH_OVERLAY_GEOMETRY_IOS_H_
