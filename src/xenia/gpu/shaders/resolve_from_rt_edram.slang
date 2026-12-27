/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// The EDRAM's own bytes, for a snapshot of it, of the tiles the render targets
// of the source table own. The table counts them in rows of 128.

#define XE_RESOLVE_FROM_RT_ONE_TILE 1
#include "resolve_from_rt.slang"

entry_bindings_begin_compute_xe
  XE_RESOLVE_PUSH_CONST_BINDING
  entry_binding_next_xe
  byte_buffer_wo_binding_xe(xe_resolve_dest, buffer(1))
  entry_binding_next_xe
  XE_RESOLVE_COPY_EDRAM_BINDING
entry_bindings_end_inputs_begin_compute_xe
  entry_in_global_thread_id_xe
entry_inputs_end_code_begin_compute_xe
{
  // Four dwords of a tile's 80x16.
  uint2 dword = in_global_thread_id_xe.xy << uint2(2u, 0u);
  xe_resolve_from_rt_pitch_tiles = 128u;
  xe_resolve_from_rt_is_depth = false;
  uint source_address = dword.y * XE_RESOLVE_EDRAM_ROW_BYTES + (dword.x << 2u);
  XeResolveFromRTSelectTile(source_address);
  if (!xe_resolve_from_rt_owned) {
    return;
  }
  uint tile = (dword.y >> 4u) * 128u + dword.x / 80u;
  byte_buffer_align16_store16_xe(
      xe_resolve_dest,
      ((tile * 16u + (dword.y & 15u)) * 80u + dword.x % 80u) << 2u,
      XeResolveFromRTLoad4(source_address));
}
entry_code_end_compute_xe
