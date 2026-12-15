/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_GPU_LAB_GPU_LAB_IOS_H_
#define XENIA_UI_IOS_GPU_LAB_GPU_LAB_IOS_H_

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

#ifdef __OBJC__
@class NSURL, UIViewController;
#endif

namespace xe {
class Emulator;
namespace app {

// GPU Lab: frames captured from the in-game menu, replayed pass by pass with
// Trace Bench's viewer, and the per-pass metrics (metal_pass_metrics_interval),
// on by default while Share Diagnostics is on and off with GPU Lab's own
// switch. Captures and the metrics file stay in Documents/GPU Lab; at the end
// of each session the new metrics records (at most 12 per title a UTC day) are
// queued for upload with the diagnostics outbox as kind "passes".
std::filesystem::path GpuLabFolder();

// Set by the app: runs replay on the emulator's thread in place of a game, with
// the app's emulator shut down. False while a game runs.
void SetGpuLabReplayRunner(std::function<bool(std::function<void()>)> runner);

// Before a game starts: points frame captures at GPU Lab's folder, and times a
// frame every 5 minutes while the GPU Lab switch (on unless turned off) and
// Share Diagnostics are both on, and never otherwise.
void ApplyGpuLabSettings();

// Captures the next frame of |emulator|'s game into GPU Lab, with the title
// beside it so the frame list can name the game even when the trace is moved.
// Returns where the trace goes, or nothing, with plain text for the in-game
// menu in |refusal| when the device has less than 1 GB available.
std::string CaptureGpuLabFrame(Emulator* emulator, std::string* refusal);

// Imports an opened .xtr file into GPU Lab and presents the frame list.
bool GpuLabImportOpenedFrame(NSURL* url, UIViewController* presenter);

}  // namespace app
}  // namespace xe

#endif  // XENIA_UI_IOS_GPU_LAB_GPU_LAB_IOS_H_
