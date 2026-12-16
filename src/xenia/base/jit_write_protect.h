/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_BASE_JIT_WRITE_PROTECT_H_
#define XENIA_BASE_JIT_WRITE_PROTECT_H_

#include "xenia/base/platform.h"

// For the code that switches MAP_JIT memory between writable and executable
// with pthread_jit_write_protect_np: include this instead of <pthread.h>.
#if XE_PLATFORM_MAC || XE_PLATFORM_MACCATALYST
#include <pthread.h>
#endif

#if XE_PLATFORM_MACCATALYST
// The SDK marks the Mac's per-thread MAP_JIT write switch unavailable to
// Catalyst, as iOS API, yet the process has the Mac's libsystem_pthread, which
// exports it (and pthread_jit_write_protect_supported_np, available to
// Catalyst, reports it supported). Call it through another name.
extern "C" void xe_pthread_jit_write_protect_np(int enabled) __asm__(
    "_pthread_jit_write_protect_np");
#define pthread_jit_write_protect_np xe_pthread_jit_write_protect_np
#endif  // XE_PLATFORM_MACCATALYST

#endif  // XENIA_BASE_JIT_WRITE_PROTECT_H_
