/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_METAL_METAL_FRAME_RATE_READOUT_H_
#define XENIA_UI_METAL_METAL_FRAME_RATE_READOUT_H_

#include <atomic>
#include <chrono>
#include <cstdint>

namespace xe {
namespace ui {
namespace metal {

// iOS: the frame rate the presenter painted the game at, while the frame rate
// overlay is on, for the app to show in its own counter (ui/ios).
class FrameRateReadout {
 public:
  static FrameRateReadout& Get() {
    static FrameRateReadout readout;
    return readout;
  }
  // On the painting thread, with each painted frame of the game.
  void Set(float frames_per_second) {
    frames_per_second_.store(frames_per_second, std::memory_order_relaxed);
    set_at_.store(Now(), std::memory_order_release);
  }
  // False when no frame of the game was painted with the overlay on within
  // `within_seconds`.
  bool Read(float& frames_per_second, double within_seconds) const {
    const int64_t at = set_at_.load(std::memory_order_acquire);
    if (!at || double(Now() - at) > within_seconds * 1e9) {
      return false;
    }
    frames_per_second = frames_per_second_.load(std::memory_order_relaxed);
    return true;
  }

 private:
  static int64_t Now() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
  }
  std::atomic<float> frames_per_second_{0.0f};
  std::atomic<int64_t> set_at_{0};
};

}  // namespace metal
}  // namespace ui
}  // namespace xe

#endif  // XENIA_UI_METAL_METAL_FRAME_RATE_READOUT_H_
