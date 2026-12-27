/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// The resolve copies of tiles render targets own, read from the render targets
// instead of the EDRAM buffer (resolve_from_rt.slang). XE_RESOLVE_FROM_RT_BPP is
// the destination's size. With XE_RESOLVE_FROM_RT_BITS (32 and 64bpp), the
// source's bits are copied, as by resolve_fast_*.xesli, or else converted, as by
// resolve_full_*.xesli. With XE_RESOLVE_FROM_RT_REFRESH (not for 128bpp), the
// destination's texture-cache image is refreshed too.

#if XE_RESOLVE_FROM_RT_BPP == 8
#define XE_RESOLVE_FROM_RT_PIXELS_LOG2 3u
#elif XE_RESOLVE_FROM_RT_BPP == 128 || \
    (XE_RESOLVE_FROM_RT_BPP == 64 && defined(XE_RESOLVE_FROM_RT_BITS))
#define XE_RESOLVE_FROM_RT_PIXELS_LOG2 1u
#else
#define XE_RESOLVE_FROM_RT_PIXELS_LOG2 2u
#endif
#define XE_RESOLVE_FROM_RT_PIXELS (1u << XE_RESOLVE_FROM_RT_PIXELS_LOG2)

// The up to four pixels of a thread are in one EDRAM tile. Eight pixels of a
// 64bpp source with four samples may not be.
#if XE_RESOLVE_FROM_RT_BPP != 8
#define XE_RESOLVE_FROM_RT_ONE_TILE 1
#endif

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
  uint skip = xe_resolve_from_rt_constants[0].w;
#ifdef XE_RESOLVE_FROM_RT_REFRESH
  if ((skip & XE_RESOLVE_FROM_RT_SKIP_REFRESH) != 0u) return;
#else
  // Without a refresh this dispatch has no other output.
  if ((skip & XE_RESOLVE_FROM_RT_SKIP_STORE) != 0u) return;
#endif
  XeResolveInfo resolve_info = XeResolveGetInfo(pass_push_consts_xe);
  uint2 pixel_index =
      in_global_thread_id_xe.xy << uint2(XE_RESOLVE_FROM_RT_PIXELS_LOG2, 0u);
  if (pixel_index.x >= resolve_info.width_div_8_scaled << 3u) {
    return;
  }
  pixel_index.y += xe_resolve_from_rt_constants[0].z >> 16u;

  // The destination's dwords, before the endian swap.
#ifdef XE_RESOLVE_FROM_RT_BITS
  uint addresses[XE_RESOLVE_FROM_RT_PIXELS];
  [unroll] for (uint i = 0u; i < XE_RESOLVE_FROM_RT_PIXELS; ++i) {
    addresses[i] = XeResolveCopySourceFirstSampleAddressBytes(
        resolve_info, pixel_index + uint2(i, 0u));
  }
  XeResolveFromRTSelectTile(addresses[0]);
#if XE_RESOLVE_FROM_RT_BPP == 64
  uint4 packed = uint4(XeResolveFromRTLoad2(addresses[0]),
                       XeResolveFromRTLoad2(addresses[1]));
  uint4 unused = 0u;
  XeResolveSwap4PixelsRedBlue64bpp(resolve_info, packed, unused);
#else
  uint4 packed = uint4(
      XeResolveFromRTLoad(addresses[0]), XeResolveFromRTLoad(addresses[1]),
      XeResolveFromRTLoad(addresses[2]), XeResolveFromRTLoad(addresses[3]));
  uint4 unused = 0u;
  XeResolveSwap8PixelsRedBlue32bpp(resolve_info, packed, unused);
#endif
#else
#ifdef XE_RESOLVE_FROM_RT_ONE_TILE
  XeResolveFromRTSelectTile(XeResolveColorCopySourceSampleAddressBytes(
      resolve_info, pixel_index, 0u));
#endif
#if XE_RESOLVE_FROM_RT_BPP == 8
  float4 pixels_0123, pixels_4567;
  XeResolveLoad8ScalarColors(
      pass_byte_buffer_xe(xe_resolve_edram) pass_next_after_byte_buffer_xe
      resolve_info, pixel_index, pixels_0123, pixels_4567);
  uint2 packed = uint2(XePackR8G8B8A8(pixels_0123, resolve_info.dest_num_format),
                       XePackR8G8B8A8(pixels_4567, resolve_info.dest_num_format));
#elif XE_RESOLVE_FROM_RT_BPP == 128
  float4 pixel_0, pixel_1;
  XeResolveLoad2RGBAColors(
      pass_byte_buffer_xe(xe_resolve_edram) pass_next_after_byte_buffer_xe
      resolve_info, pixel_index, pixel_0, pixel_1);
  uint4 packed = asuint(pixel_0), packed_1 = asuint(pixel_1);
#else
  float4 pixel_0, pixel_1, pixel_2, pixel_3;
  XeResolveLoad4RGBAColors(
      pass_byte_buffer_xe(xe_resolve_edram) pass_next_after_byte_buffer_xe
      resolve_info, pixel_index, pixel_0, pixel_1, pixel_2, pixel_3);
#if XE_RESOLVE_FROM_RT_BPP == 16
  uint2 packed = XePack16bpp4PixelsInUInt2(
      pixel_0, pixel_1, pixel_2, pixel_3, resolve_info.dest_format,
      resolve_info.dest_num_format);
#elif XE_RESOLVE_FROM_RT_BPP == 32
  uint4 packed = XePack32bpp4Pixels(pixel_0, pixel_1, pixel_2, pixel_3,
                                    resolve_info.dest_format,
                                    resolve_info.dest_num_format);
#elif XE_RESOLVE_FROM_RT_BPP == 64
  uint4 packed, packed_1;
  XePack64bpp4Pixels(pixel_0, pixel_1, pixel_2, pixel_3,
                     resolve_info.dest_format, resolve_info.dest_num_format,
                     packed, packed_1);
#else
#error Unsupported XE_RESOLVE_FROM_RT_BPP
#endif
#endif
#endif  // XE_RESOLVE_FROM_RT_BITS
  if (!xe_resolve_from_rt_any_owned &&
      (xe_resolve_from_rt_constants[0].z & XE_RESOLVE_FROM_RT_ONLY_OWNED) !=
          0u) {
    return;
  }

#ifdef XE_RESOLVE_FROM_RT_REFRESH
  XeResolveFromRTTexel texels[XE_RESOLVE_FROM_RT_PIXELS];
#if XE_RESOLVE_FROM_RT_BPP == 64
  texels[0] = packed.xy;
  texels[1] = packed.zw;
#ifndef XE_RESOLVE_FROM_RT_BITS
  texels[2] = packed_1.xy;
  texels[3] = packed_1.zw;
#endif
#else
  [unroll] for (uint j = 0u; j < XE_RESOLVE_FROM_RT_PIXELS; ++j) {
#if XE_RESOLVE_FROM_RT_BPP == 32
    texels[j] = packed[j];
#elif XE_RESOLVE_FROM_RT_BPP == 16
    texels[j] = (packed[j >> 1u] >> ((j & 1u) * 16u)) & 0xFFFFu;
#else
    texels[j] = (packed[j >> 2u] >> ((j & 3u) * 8u)) & 0xFFu;
#endif
  }
#endif
  XeResolveFromRTRefresh(resolve_info, pixel_index, texels);
  if ((skip & XE_RESOLVE_FROM_RT_SKIP_STORE) != 0u) return;
#endif  // XE_RESOLVE_FROM_RT_REFRESH

#if XE_RESOLVE_FROM_RT_BPP == 8
  byte_buffer_align8_store8_xe(
      xe_resolve_dest, XeResolveDestPixelAddress(resolve_info, pixel_index, 0u),
      packed);
#elif XE_RESOLVE_FROM_RT_BPP == 16
  byte_buffer_align8_store8_xe(
      xe_resolve_dest, XeResolveDestPixelAddress(resolve_info, pixel_index, 1u),
      XeEndianSwap16(packed, resolve_info.dest_endian_128));
#elif XE_RESOLVE_FROM_RT_BPP == 32
  byte_buffer_align16_store16_xe(
      xe_resolve_dest, XeResolveDestPixelAddress(resolve_info, pixel_index, 2u),
      XeEndianSwap32(packed, resolve_info.dest_endian_128));
#else
#if XE_RESOLVE_FROM_RT_BPP == 64
#define XE_RESOLVE_FROM_RT_ENDIAN_SWAP XeEndianSwap64
  const uint bytes_log2 = 3u;
#else
#define XE_RESOLVE_FROM_RT_ENDIAN_SWAP XeEndianSwap128
  const uint bytes_log2 = 4u;
#endif
  uint dest_address =
      XeResolveDestPixelAddress(resolve_info, pixel_index, bytes_log2);
  byte_buffer_align16_store16_xe(
      xe_resolve_dest, dest_address,
      XE_RESOLVE_FROM_RT_ENDIAN_SWAP(packed, resolve_info.dest_endian_128));
#ifndef XE_RESOLVE_FROM_RT_BITS
  byte_buffer_align16_store16_xe(
      xe_resolve_dest,
      dest_address +
          XeResolveLocalXAddressXor(XE_RESOLVE_FROM_RT_PIXELS >> 1u, bytes_log2),
      XE_RESOLVE_FROM_RT_ENDIAN_SWAP(packed_1, resolve_info.dest_endian_128));
#endif
#endif
}
entry_code_end_compute_xe
