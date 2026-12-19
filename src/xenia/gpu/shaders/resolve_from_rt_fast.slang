/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "resolve_from_rt.slang"

// Each fast copy supplies its own alignment and group size. Keep the
// destination already declared by resolve_direct.slang.
#undef XE_RESOLVE_COPY_EDRAM_BYTE_BUFFER_ALIGNMENT
#undef LOCAL_SIZE_X_XE
#undef LOCAL_SIZE_Y_XE
#undef LOCAL_SIZE_Z_XE
#undef byte_buffer_align16_wo_declare_xe
#define byte_buffer_align16_wo_declare_xe(name, glsl_set, glsl_binding, hlsl_t, hlsl_t_space, msl_index)
