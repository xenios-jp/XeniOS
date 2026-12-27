/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_BASE_XXHASH_H_
#define XENIA_BASE_XXHASH_H_

#define XXH_INLINE_ALL
// Read with memcpy. By default, xxHash 0.8.3 reads through a uint64_t pointer,
// and an inlined hash may then read 32-bit data before it is stored.
#define XXH_FORCE_MEMORY_ACCESS 0

// Can't use XXH_X86DISPATCH because XXH is calculated on multiple threads,
// while the dispatch writes the result (multiple pointers without any
// synchronization) to XXH_g_dispatch at the first call.

#include "third_party/xxhash/xxhash.h"

#endif  // XENIA_BASE_XXHASH_H_
