/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_METAL_METAL_TOUCH_GLASS_H_
#define XENIA_UI_METAL_METAL_TOUCH_GLASS_H_

#include <cstdint>
#include <mutex>
#include <vector>

namespace xe {
namespace ui {
namespace metal {

// The glass pieces under the on-screen touch controls, drawn by the presenter
// into its own picture instead of the system's live glass over the game view
// (which has the compositor blur the game under every piece on every frame).
// Rectangles are in the game view's points, with that view's size, so the
// presenter can map them to its drawable.
struct TouchGlassPiece {
  float x, y, width, height;
  float corner_radius;
  // The control's opacity (the editor's setting and the overlay's own).
  float alpha;
  // How much the glass is darkened, so a white mark reads on a bright picture.
  float shade;
};

class TouchGlass {
 public:
  static TouchGlass& Get() {
    static TouchGlass glass;
    return glass;
  }
  void Set(float view_width, float view_height,
           std::vector<TouchGlassPiece> pieces) {
    std::lock_guard<std::mutex> lock(mutex_);
    view_width_ = view_width;
    view_height_ = view_height;
    pieces_ = std::move(pieces);
  }
  // Empty when there is nothing to draw.
  void Take(float& view_width, float& view_height,
            std::vector<TouchGlassPiece>& pieces) {
    std::lock_guard<std::mutex> lock(mutex_);
    view_width = view_width_;
    view_height = view_height_;
    pieces = pieces_;
  }

 private:
  std::mutex mutex_;
  float view_width_ = 0.0f;
  float view_height_ = 0.0f;
  std::vector<TouchGlassPiece> pieces_;
};

}  // namespace metal
}  // namespace ui
}  // namespace xe

#endif  // XENIA_UI_METAL_METAL_TOUCH_GLASS_H_
