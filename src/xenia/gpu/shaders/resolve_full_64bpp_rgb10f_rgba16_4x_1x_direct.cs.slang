// Exact format-3/12 source, four-sample average of a 4x resolve whose EDRAM
// tiles a 1x render target owns, 16_16_16_16 or 16_16_16_16_FLOAT destination,
// read straight from the 1x host render target instead of the EDRAM buffer.
// The 4x view's samples are the 1x view's pixels in the EDRAM's sample layout
// (XeEdramOffsetBytes), so sample s of pixel (x, y) is the 1x pixel
// (((x & ~1) << 1) | (x & 1) | ((s & 1) << 1),
//  ((y & ~1) << 1) | (y & 1) | (s & 2)). They're added in the order of the
// generic copy, as resolve_full_64bpp_rgb10f_rgba16_msaa_direct does.
// XE_MSL_ONLY
#define XE_RESOLVE_DIRECT_REFRESH_64BPP 1
#include "resolve_direct.slang"

// The 1x texel of sample s of the 4x view's pixel.
int2_xe XeResolveDirect4xSampleTexel(uint2_xe pixel, uint s) {
  return int2_xe(((pixel & ~1u) << 1u) | (pixel & 1u) |
                 (uint2_xe(s << 1u, s) & 2u));
}

// XeResolveLoad4RGBAUnswappedPixelSamplesFromRaw for one guest sample of four
// adjacent pixels of the 4x view, read from the 1x render target.
void XeResolveDirectLoad4RGB10FSamples(
    texture_2d_xe xe_resolve_source, uint2_xe pixel, uint s,
    XeResolveInfo resolve_info, out_param_xe(float4_xe, pixel_0),
    out_param_xe(float4_xe, pixel_1), out_param_xe(float4_xe, pixel_2),
    out_param_xe(float4_xe, pixel_3)) {
  uint4_xe packed;
  packed.x = XeResolveDirectPackRGB10A2Float(texel_fetch_2d_xe(
      xe_resolve_source, XeResolveDirect4xSampleTexel(pixel, s), 0));
  packed.y = XeResolveDirectPackRGB10A2Float(texel_fetch_2d_xe(
      xe_resolve_source,
      XeResolveDirect4xSampleTexel(pixel + uint2_xe(1u, 0u), s), 0));
  packed.z = XeResolveDirectPackRGB10A2Float(texel_fetch_2d_xe(
      xe_resolve_source,
      XeResolveDirect4xSampleTexel(pixel + uint2_xe(2u, 0u), s), 0));
  packed.w = XeResolveDirectPackRGB10A2Float(texel_fetch_2d_xe(
      xe_resolve_source,
      XeResolveDirect4xSampleTexel(pixel + uint2_xe(3u, 0u), s), 0));
  XeResolveUnpack32bpp4Samples(packed, resolve_info.edram_format, pixel_0,
                               pixel_1, pixel_2, pixel_3);
}

entry_bindings_begin_compute_xe
  XE_RESOLVE_PUSH_CONST_BINDING
  entry_binding_next_xe
  byte_buffer_wo_binding_xe(xe_resolve_dest, buffer(1))
  entry_binding_next_xe
  XE_RESOLVE_COPY_EDRAM_BINDING
  entry_binding_next_xe
  texture_xe(texture_2d_xe, xe_resolve_source, 1, 0, t0, space0, texture(0))
entry_bindings_end_inputs_begin_compute_xe
  entry_in_global_thread_id_xe
entry_inputs_end_code_begin_compute_xe
{
#ifdef XE_RESOLVE_DIRECT_REFRESH
  if ((byte_buffer_align4_load4_xe(xe_resolve_edram, 16u) & 0x400000u) != 0u) return;
#endif
  // 1 thread = 4 guest pixels.
  XeResolveInfo resolve_info = XeResolveGetInfo(pass_push_consts_xe);
  resolve_info.edram_format = kXenosColorRenderTargetFormat_2_10_10_10_FLOAT;
  resolve_info.edram_format_ints_log2 = 0u;
  resolve_info.edram_is_depth = false;
  resolve_info.decode_pwl_gamma = false;

  uint2_xe pixel_index = in_global_thread_id_xe.xy << uint2_xe(2u, 0u);
  // Group height can't cross resolve granularity, Y overflow check not needed.
  dont_flatten_xe
  if (pixel_index.x >= resolve_info.width_div_8_scaled << 3u) {
    return;
  }
  // In the 4x view's pixels.
  uint2_xe pixel =
      uint2_xe(XeResolveDirectSourceTexel(pixel_index, resolve_info, true));

  float4_xe pixel_0, pixel_1, pixel_2, pixel_3;
  XeResolveDirectLoad4RGB10FSamples(xe_resolve_source, pixel, 0u,
                                    resolve_info, pixel_0, pixel_1, pixel_2,
                                    pixel_3);
  float exp_bias = resolve_info.dest_exp_bias_factor * 0.25f;
  float4_xe msaa_resolve_pixel_0, msaa_resolve_pixel_1, msaa_resolve_pixel_2,
      msaa_resolve_pixel_3;
  [unroll]
  for (uint s = 1u; s < 4u; ++s) {
    XeResolveDirectLoad4RGB10FSamples(xe_resolve_source, pixel, s,
                                      resolve_info, msaa_resolve_pixel_0,
                                      msaa_resolve_pixel_1,
                                      msaa_resolve_pixel_2,
                                      msaa_resolve_pixel_3);
    pixel_0 += msaa_resolve_pixel_0;
    pixel_1 += msaa_resolve_pixel_1;
    pixel_2 += msaa_resolve_pixel_2;
    pixel_3 += msaa_resolve_pixel_3;
  }

  XeResolveDirectFinish64bpp(resolve_info, pixel_index, exp_bias, pixel_0,
                             pixel_1, pixel_2, pixel_3, 12u);
}
entry_code_end_compute_xe
