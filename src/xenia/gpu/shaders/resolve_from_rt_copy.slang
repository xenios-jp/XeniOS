/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// The generic resolve copies (resolve_full_*bpp.xesli) of tiles one color
// render target owns, read from the render target instead of the EDRAM buffer
// (resolve_from_rt.slang). XE_RESOLVE_FROM_RT_BPP selects the destination
// size; with XE_RESOLVE_DIRECT_REFRESH (not for 128bpp), the destination's
// texture-cache image is refreshed too.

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
#ifdef XE_RESOLVE_DIRECT_REFRESH
  if ((XeResolveFromRTConstant(12u) & 0x400000u) != 0u) return;
#else
  // Without a refresh this dispatch has no other output.
  if ((XeResolveFromRTConstant(12u) & 0x800000u) != 0u) return;
#endif
  XeResolveInfo resolve_info = XeResolveGetInfo(pass_push_consts_xe);
#if XE_RESOLVE_FROM_RT_BPP == 8
  dont_flatten_xe
  if (in_global_thread_id_xe.x >= resolve_info.width_div_8_scaled) {
    return;
  }
  uint2_xe pixel_index = in_global_thread_id_xe.xy << uint2_xe(3u, 0u);
  float4_xe pixels_0123, pixels_4567;
  XeResolveLoad8ScalarColors(
      pass_byte_buffer_xe(xe_resolve_edram) pass_next_after_byte_buffer_xe
      resolve_info, pixel_index, pixels_0123, pixels_4567);
  dont_flatten_xe
  if (pixel_index.x == 0u &&
      resolve_info.half_pixel_offset_fill_source.x != 0u) {
    if (resolve_info.half_pixel_offset_fill_source.x >= 2u) {
      if (resolve_info.half_pixel_offset_fill_source.x >= 3u) {
        pixels_0123.z = pixels_0123.w;
      }
      pixels_0123.y = pixels_0123.z;
    }
    pixels_0123.x = pixels_0123.y;
  }
  uint2_xe packed =
      uint2_xe(XePackR8G8B8A8(pixels_0123, resolve_info.dest_num_format),
               XePackR8G8B8A8(pixels_4567, resolve_info.dest_num_format));
#ifdef XE_RESOLVE_DIRECT_REFRESH
  for (uint i = 0u; i < 8u; ++i) {
    XeResolveFromRTRefreshWrite(
        pixel_index, i, (packed[i >> 2u] >> ((i & 3u) * 8u)) & 0xFFu);
  }
  if ((XeResolveFromRTConstant(12u) & 0x800000u) != 0u) return;
#endif
  byte_buffer_align8_store8_xe(
      xe_resolve_dest, XeResolveDestPixelAddress(resolve_info, pixel_index, 0u),
      packed);
#elif XE_RESOLVE_FROM_RT_BPP == 128
  uint2_xe pixel_index = in_global_thread_id_xe.xy << uint2_xe(1u, 0u);
  dont_flatten_xe
  if (pixel_index.x >= resolve_info.width_div_8_scaled << 3u) {
    return;
  }
  float4_xe pixel_0, pixel_1;
  XeResolveLoad2RGBAColors(
      pass_byte_buffer_xe(xe_resolve_edram) pass_next_after_byte_buffer_xe
      resolve_info,
      uint2_xe(max(pixel_index.x, resolve_info.half_pixel_offset_fill_source.x),
               pixel_index.y), pixel_0, pixel_1);
  dont_flatten_xe
  if (pixel_index.x < resolve_info.half_pixel_offset_fill_source.x) {
    pixel_1 = pixel_0;
  }
  uint dest_address = XeResolveDestPixelAddress(resolve_info, pixel_index, 4u);
  byte_buffer_align16_store16_xe(
      xe_resolve_dest, dest_address,
      XeEndianSwap128(float_bits_to_uint_xe(pixel_0),
                      resolve_info.dest_endian_128));
  dest_address += XeResolveLocalXAddressXor(1u, 4u);
  byte_buffer_align16_store16_xe(
      xe_resolve_dest, dest_address,
      XeEndianSwap128(float_bits_to_uint_xe(pixel_1),
                      resolve_info.dest_endian_128));
#else
  uint2_xe pixel_index = in_global_thread_id_xe.xy << uint2_xe(2u, 0u);
  dont_flatten_xe
  if (pixel_index.x >= resolve_info.width_div_8_scaled << 3u) {
    return;
  }
  float4_xe pixel_0, pixel_1, pixel_2, pixel_3;
  XeResolveLoad4RGBAColors(
      pass_byte_buffer_xe(xe_resolve_edram) pass_next_after_byte_buffer_xe
      resolve_info, pixel_index, pixel_0, pixel_1, pixel_2, pixel_3);
#if XE_RESOLVE_FROM_RT_BPP == 16
  uint2_xe packed = XePack16bpp4PixelsInUInt2(
      pixel_0, pixel_1, pixel_2, pixel_3, resolve_info.dest_format,
      resolve_info.dest_num_format);
  dont_flatten_xe
  if (pixel_index.x == 0u &&
      resolve_info.half_pixel_offset_fill_source.x != 0u) {
    if (resolve_info.half_pixel_offset_fill_source.x >= 2u) {
      if (resolve_info.half_pixel_offset_fill_source.x >= 3u) {
        packed.y = (packed.y >> 16u) | (packed.y & 0xFFFF0000u);
      }
      packed.x = (packed.x & 0xFFFFu) | (packed.y << 16u);
    }
    packed.x = (packed.x >> 16u) | (packed.x & 0xFFFF0000u);
  }
#ifdef XE_RESOLVE_DIRECT_REFRESH
  XeResolveFromRTRefreshWrite(pixel_index, 0u, packed.x & 0xFFFFu);
  XeResolveFromRTRefreshWrite(pixel_index, 1u, packed.x >> 16u);
  XeResolveFromRTRefreshWrite(pixel_index, 2u, packed.y & 0xFFFFu);
  XeResolveFromRTRefreshWrite(pixel_index, 3u, packed.y >> 16u);
  if ((XeResolveFromRTConstant(12u) & 0x800000u) != 0u) return;
#endif
  byte_buffer_align8_store8_xe(
      xe_resolve_dest, XeResolveDestPixelAddress(resolve_info, pixel_index, 1u),
      XeEndianSwap16(packed, resolve_info.dest_endian_128));
#elif XE_RESOLVE_FROM_RT_BPP == 32
  uint4_xe packed = XePack32bpp4Pixels(pixel_0, pixel_1, pixel_2, pixel_3,
                                       resolve_info.dest_format,
                                       resolve_info.dest_num_format);
  dont_flatten_xe
  if (pixel_index.x == 0u &&
      resolve_info.half_pixel_offset_fill_source.x != 0u) {
    if (resolve_info.half_pixel_offset_fill_source.x >= 2u) {
      if (resolve_info.half_pixel_offset_fill_source.x >= 3u) {
        packed.z = packed.w;
      }
      packed.y = packed.z;
    }
    packed.x = packed.y;
  }
#ifdef XE_RESOLVE_DIRECT_REFRESH
  XeResolveFromRTRefreshWrite(pixel_index, 0u, packed.x);
  XeResolveFromRTRefreshWrite(pixel_index, 1u, packed.y);
  XeResolveFromRTRefreshWrite(pixel_index, 2u, packed.z);
  XeResolveFromRTRefreshWrite(pixel_index, 3u, packed.w);
  if ((XeResolveFromRTConstant(12u) & 0x800000u) != 0u) return;
#endif
  byte_buffer_align16_store16_xe(
      xe_resolve_dest, XeResolveDestPixelAddress(resolve_info, pixel_index, 2u),
      XeEndianSwap32(packed, resolve_info.dest_endian_128));
#elif XE_RESOLVE_FROM_RT_BPP == 64
  uint4_xe packed_01, packed_23;
  XePack64bpp4Pixels(pixel_0, pixel_1, pixel_2, pixel_3,
                     resolve_info.dest_format,
                     resolve_info.dest_num_format, packed_01, packed_23);
  dont_flatten_xe
  if (pixel_index.x == 0u &&
      resolve_info.half_pixel_offset_fill_source.x != 0u) {
    if (resolve_info.half_pixel_offset_fill_source.x >= 2u) {
      if (resolve_info.half_pixel_offset_fill_source.x >= 3u) {
        packed_23.xy = packed_23.zw;
      }
      packed_01.zw = packed_23.xy;
    }
    packed_01.xy = packed_01.zw;
  }
#ifdef XE_RESOLVE_DIRECT_REFRESH
  XeResolveFromRTRefreshWrite(pixel_index, 0u, packed_01.xy);
  XeResolveFromRTRefreshWrite(pixel_index, 1u, packed_01.zw);
  XeResolveFromRTRefreshWrite(pixel_index, 2u, packed_23.xy);
  XeResolveFromRTRefreshWrite(pixel_index, 3u, packed_23.zw);
  if ((XeResolveFromRTConstant(12u) & 0x800000u) != 0u) return;
#endif
  uint dest_address = XeResolveDestPixelAddress(resolve_info, pixel_index, 3u);
  byte_buffer_align16_store16_xe(
      xe_resolve_dest, dest_address,
      XeEndianSwap64(packed_01, resolve_info.dest_endian_128));
  dest_address += XeResolveLocalXAddressXor(2u, 3u);
  byte_buffer_align16_store16_xe(
      xe_resolve_dest, dest_address,
      XeEndianSwap64(packed_23, resolve_info.dest_endian_128));
#else
#error Unsupported XE_RESOLVE_FROM_RT_BPP
#endif
#endif
}
entry_code_end_compute_xe
