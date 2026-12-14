/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_METAL_METAL_TRACE_VIEWER_IOS_H_
#define XENIA_GPU_METAL_METAL_TRACE_VIEWER_IOS_H_

#import <UIKit/UIKit.h>

#include <string>

#include "xenia/ui/ios/gpu_lab/metal_trace_viewer.h"

// Trace Bench's view of a replay. Without a trace, the traces in Documents to
// pick one from.
UIViewController* XeniaTraceViewerRootController(NSString* trace_path);

// Opening another trace: saves it for the next launch and offers to close the
// app (one trace per process).
void XeniaTraceBenchOpenNextLaunch(NSString* name, UIViewController* owner);
// The trace saved for this launch, if any; forgets it.
NSString* XeniaTraceBenchTakeNextTrace();

// Defined by the app: starts the replay of the trace at path on a thread of
// its own, driven by viewer.
void XeniaTraceBenchStartViewer(const std::string& path, xe::gpu::metal::TraceViewer* viewer);

#endif  // XENIA_GPU_METAL_METAL_TRACE_VIEWER_IOS_H_
