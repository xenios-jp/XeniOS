/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_SETTINGS_IOS_GPU_LAB_H_
#define XENIA_UI_IOS_SETTINGS_IOS_GPU_LAB_H_

#import <UIKit/UIKit.h>

// Settings > GPU Lab: captured frames to replay, and the per-pass metrics.
// Defined by the app (ui/ios/gpu_lab/gpu_lab_ios.mm), which owns the replay.
UIViewController* XeniaGpuLabViewController(BOOL game_running);

// Once per launch: with --gpu_lab_open=NAME, opens that captured frame from
// GPU Lab's folder in the viewer over presenter (scripted checks, no touch).
void XeniaGpuLabOpenFromLaunch(UIViewController* presenter);

// Per-pass timing controls live in Settings > Privacy. Metrics are collected
// only while this switch and Share Diagnostics are both on.
NSInteger XeniaGpuLabMetricsFrameCount(void);
NSString* XeniaGpuLabMetricsFilePath(void);
BOOL XeniaGpuLabPerPassMetricsEnabled(void);
void XeniaGpuLabSetPerPassMetricsEnabled(BOOL enabled);
void XeniaGpuLabDeleteMetrics(void);

#endif  // XENIA_UI_IOS_SETTINGS_IOS_GPU_LAB_H_
