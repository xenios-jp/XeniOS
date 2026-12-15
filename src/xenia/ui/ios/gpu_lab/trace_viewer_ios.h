/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_GPU_LAB_TRACE_VIEWER_IOS_H_
#define XENIA_UI_IOS_GPU_LAB_TRACE_VIEWER_IOS_H_

#import <UIKit/UIKit.h>

#include <string>

#include "xenia/ui/ios/gpu_lab/metal_trace_viewer.h"

// The view of a replay (Trace Bench, XeniOS's GPU Lab). Without a trace, the
// traces in XeniaTraceViewerFolder() to pick one from.
UIViewController* XeniaTraceViewerRootController(NSString* trace_path);
// Ends the replay viewer (from XeniaTraceViewerRootController) shows; for an
// app that goes on after it.
void XeniaTraceViewerQuit(UIViewController* viewer);
// The traces in XeniaTraceViewerFolder(), newest first, as full paths.
NSArray<NSString*>* XeniaTraceViewerTraces();

// Defined by the app that shows the viewer:
// The folder its traces are in.
NSString* XeniaTraceViewerFolder();
// Whether the viewer is GPU Lab's (XeniOS), which measures the frame time like
// a running game and shows the final image, or Trace Bench's, which keeps its
// method.
bool XeniaTraceViewerIsGpuLab();
// The name to show for the trace at path: the game's, where the app knows it.
NSString* XeniaTraceViewerTitle(NSString* trace_path);
// Opens the trace at path in place of the one viewer shows.
void XeniaTraceViewerOpenTrace(NSString* path, UIViewController* viewer);
// Starts the replay of the trace at path on a thread of its own, driven by
// viewer. finished, if the replay ends while the app runs on, is called on the
// main queue once viewer is no longer used.
void XeniaTraceViewerStart(const std::string& path, xe::gpu::metal::TraceViewer* viewer,
                           void (^finished)(void));

#endif  // XENIA_UI_IOS_GPU_LAB_TRACE_VIEWER_IOS_H_
