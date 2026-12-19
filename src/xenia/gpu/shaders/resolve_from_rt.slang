/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_SHADERS_RESOLVE_FROM_RT_SLANG_
#define XENIA_GPU_SHADERS_RESOLVE_FROM_RT_SLANG_

// The generic resolve copies, with each dword they would read from the EDRAM
// buffer read instead from the render target owning its tile, packed as the
// dump would have stored it there. Sample addressing, conversion and
// arithmetic are the generic copy's.
//
// Constants in the EDRAM binding (dwords):
// 0: the resolve's first EDRAM tile, and the EDRAM's tile count above it.
// 1: the source count (up to XE_RESOLVE_FROM_RT_MAX_SOURCES), whether the
//    20e4 depth packing rounds at bit 8, and the host samples of guest 2x
//    samples 0 and 1 at bits 16 and 20.
// 2, 3: the texture-cache refresh constants of resolve_direct.slang.
// 4 + 3 * i, for source i: the tiles it owns from the resolve's first tile,
//    [begin, end), end in the upper half; its render target's base tile, and
//    its pitch in tiles in the upper half; its packing
//    (XE_RESOLVE_FROM_RT_PACK_*), xenos::MsaaSamples << 8, and which of the
//    two textures of its kind it reads (bit 12).
// Textures: two each of float, integer, multisampled float and multisampled
// integer color, and depth with its stencil, 1x and multisampled.

#define XE_RESOLVE_FROM_RT_MAX_SOURCES 4u

#define XE_RESOLVE_FROM_RT_PACK_32 0u
#define XE_RESOLVE_FROM_RT_PACK_16_16 1u
#define XE_RESOLVE_FROM_RT_PACK_16_16_16_16 2u
#define XE_RESOLVE_FROM_RT_PACK_32_32 3u
#define XE_RESOLVE_FROM_RT_PACK_8_8_8_8 4u
#define XE_RESOLVE_FROM_RT_PACK_2_10_10_10 5u
#define XE_RESOLVE_FROM_RT_PACK_2_10_10_10_FLOAT 6u
#define XE_RESOLVE_FROM_RT_PACK_D24S8 7u
#define XE_RESOLVE_FROM_RT_PACK_D24FS8 8u

#include "../../ui/shaders/xesl.xesli"

// For a single source: its info dword (constants 6) | 1 << 16, so
// the source's format, sample count and view are known when compiling. 0 for
// the source table.
[vk::constant_id(0)] const uint kXeResolveFromRTSingleSource = 0u;

uint XeResolveFromRTLoad(uint byte_address);
uint2 XeResolveFromRTLoad2(uint byte_address);
uint4 XeResolveFromRTLoad4(uint byte_address);

// The generic copy's loads go to the render target.
#undef byte_buffer_align4_load4_xe
#define byte_buffer_align4_load4_xe(name, byte_address) \
    XeResolveFromRTLoad(uint(byte_address))
#undef byte_buffer_align4_load8u_xe
#define byte_buffer_align4_load8u_xe(name, byte_address) \
    XeResolveFromRTLoad2(uint(byte_address))
#undef byte_buffer_align4_load16u_xe
#define byte_buffer_align4_load16u_xe(name, byte_address) \
    XeResolveFromRTLoad4(uint(byte_address))

#include "resolve_direct.slang"

Texture2D<float4> xe_resolve_source_float_0 : register(t0);
Texture2D<float4> xe_resolve_source_float_1 : register(t1);
Texture2D<uint4> xe_resolve_source_uint_0 : register(t2);
Texture2D<uint4> xe_resolve_source_uint_1 : register(t3);
Texture2DMS<float4> xe_resolve_source_float_ms_0 : register(t4);
Texture2DMS<float4> xe_resolve_source_float_ms_1 : register(t5);
Texture2DMS<uint4> xe_resolve_source_uint_ms_0 : register(t6);
Texture2DMS<uint4> xe_resolve_source_uint_ms_1 : register(t7);
Texture2D<float4> xe_resolve_source_depth : register(t8);
Texture2D<uint4> xe_resolve_source_stencil : register(t9);
Texture2DMS<float4> xe_resolve_source_depth_ms : register(t10);
Texture2DMS<uint4> xe_resolve_source_stencil_ms : register(t11);

uint XeResolveFromRTConstant(uint byte_address) {
  return xe_resolve_edram.Load(byte_address);
}

// The dump's 20e4 packing of a host depth (PreClampedDepthTo20e4 remapping
// [0, 0.5) to [0, 1)).
uint XeResolveFromRTDepthTo20e4(uint f32, bool round_to_nearest_even) {
  uint denormalized =
      ((f32 & 0x7FFFFFu) | 0x800000u) >> min(112u - (f32 >> 23u), 24u);
  uint biased = (f32 < 0x38000000u) ? denormalized : (f32 - (111u << 23u));
  if (round_to_nearest_even) {
    biased += 3u + ((biased >> 3u) & 1u);
  }
  return (biased >> 3u) & 0xFFFFFFu;
}

// Where a dword of the resolve's EDRAM range lives: the source's info, the
// render target sample of the tile row's first column, and the column.
struct XeResolveFromRTLocation {
  uint info;
  uint globals;
  uint2 row_sample;
  uint tile_column;
};

XeResolveFromRTLocation XeResolveFromRTLocate(uint byte_address) {
  // 80x16 32bpp or 40x16 64bpp samples per tile (XeEdramOffsetBytes).
  uint dword_index = byte_address >> 2u;
  uint tile = dword_index / 1280u;
  uint tile_dword = dword_index - tile * 1280u;
  uint base_and_tile_count = XeResolveFromRTConstant(0u);
  uint tile_count = base_and_tile_count >> 16u;
  uint resolve_tile = tile + tile_count - (base_and_tile_count & 0xFFFFu);
  resolve_tile -= (resolve_tile >= tile_count ? tile_count : 0u);
  uint globals = XeResolveFromRTConstant(4u);
  uint source_count = globals & 0xFFu;
  // The source owning the tile. Every tile the resolve reads has one.
  uint source_offset = 16u;
  if (kXeResolveFromRTSingleSource == 0u) {
    for (uint i = 1u; i < source_count; ++i) {
      uint range = XeResolveFromRTConstant(16u + 12u * i);
      if (resolve_tile >= (range & 0xFFFFu) && resolve_tile < (range >> 16u)) {
        source_offset = 16u + 12u * i;
      }
    }
  }
  uint rt_base_and_pitch = XeResolveFromRTConstant(source_offset + 4u);
  uint info = kXeResolveFromRTSingleSource != 0u
                  ? (kXeResolveFromRTSingleSource & 0xFFFFu)
                  : XeResolveFromRTConstant(source_offset + 8u);
  uint pack = info & 0xFFu;
  bool is_64bpp = pack == XE_RESOLVE_FROM_RT_PACK_16_16_16_16 ||
                  pack == XE_RESOLVE_FROM_RT_PACK_32_32;
  uint rt_pitch_tiles = rt_base_and_pitch >> 16u;
  uint rt_tile = tile + tile_count - (rt_base_and_pitch & 0xFFFFu);
  rt_tile -= (rt_tile >= tile_count ? tile_count : 0u);
  // rt_tile / rt_pitch_tiles, both under 2^16, without an integer division:
  // the float quotient is within 1 of the exact one.
  uint rt_tile_row =
      uint(float(rt_tile) * (1.0 / float(rt_pitch_tiles)));
  int rt_tile_remainder = int(rt_tile) - int(rt_tile_row * rt_pitch_tiles);
  if (rt_tile_remainder < 0) {
    --rt_tile_row;
  } else if (rt_tile_remainder >= int(rt_pitch_tiles)) {
    ++rt_tile_row;
  }
  uint tile_row = tile_dword / 80u;
  XeResolveFromRTLocation location;
  location.info = info;
  location.globals = globals;
  location.row_sample =
      uint2((rt_tile - rt_tile_row * rt_pitch_tiles) * (is_64bpp ? 40u : 80u),
            rt_tile_row * 16u + tile_row);
  location.tile_column = tile_dword - tile_row * 80u;
  return location;
}

// The dword at a column of the located tile row.
uint XeResolveFromRTFetch(XeResolveFromRTLocation location,
                          uint tile_column) {
  uint info = location.info;
  uint globals = location.globals;
  uint pack = info & 0xFFu;
  bool is_64bpp = pack == XE_RESOLVE_FROM_RT_PACK_16_16_16_16 ||
                  pack == XE_RESOLVE_FROM_RT_PACK_32_32;
  // Depth tiles have their halves swapped (XeEdramOffsetBytes).
  if (pack >= XE_RESOLVE_FROM_RT_PACK_D24S8) {
    tile_column += tile_column >= 40u ? 0xFFFFFFD8u : 40u;
  }
  uint2 sample = location.row_sample;
  sample.x += is_64bpp ? tile_column >> 1u : tile_column;
  // The render target's pixel and sample at the sample coordinates.
  int2 pixel = int2(sample);
  int sample_index = 0;
  uint msaa_samples = (info >> 8u) & 3u;
  if (msaa_samples >= kXenosMsaaSamples_4X) {
    pixel = int2(((sample >> 2u) << 1u) | (sample & 1u));
    sample_index = int(((sample.x >> 1u) & 1u) | (sample.y & 2u));
  } else if (msaa_samples == kXenosMsaaSamples_2X) {
    pixel.x = int((sample.x & ~2u) | (sample.y & 2u));
    pixel.y = int(((sample.y >> 2u) << 1u) | (sample.y & 1u));
    sample_index = int((globals >> (16u + 4u * ((sample.x >> 1u) & 1u))) & 0xFu);
  }
  bool multisampled = msaa_samples != kXenosMsaaSamples_1X;
  bool second = ((info >> 12u) & 1u) != 0u;
  int3 pixel_lod = int3(pixel, 0);
  if (pack >= XE_RESOLVE_FROM_RT_PACK_D24S8) {
    float depth;
    uint stencil;
    if (multisampled) {
      depth = xe_resolve_source_depth_ms.Load(pixel, sample_index).x;
      stencil = xe_resolve_source_stencil_ms.Load(pixel, sample_index).x;
    } else {
      depth = xe_resolve_source_depth.Load(pixel_lod).x;
      stencil = xe_resolve_source_stencil.Load(pixel_lod).x;
    }
    uint packed_depth;
    if (pack == XE_RESOLVE_FROM_RT_PACK_D24S8) {
      // The dump's roundEven(depth * 0xFFFFFF), the fraction being exact.
      float depth_scaled = depth * 16777215.0;
      float depth_floor = floor(depth_scaled);
      float depth_fraction = depth_scaled - depth_floor;
      packed_depth = uint(depth_floor);
      if (depth_fraction > 0.5 ||
          (depth_fraction == 0.5 && (packed_depth & 1u) != 0u)) {
        ++packed_depth;
      }
    } else {
      packed_depth = XeResolveFromRTDepthTo20e4(asuint(depth),
                                                ((globals >> 8u) & 1u) != 0u);
    }
    return (packed_depth << 8u) | (stencil & 0xFFu);
  }
  if (pack >= XE_RESOLVE_FROM_RT_PACK_8_8_8_8) {
    float4 texel;
    if (multisampled) {
      texel = second ? xe_resolve_source_float_ms_1.Load(pixel, sample_index)
                     : xe_resolve_source_float_ms_0.Load(pixel, sample_index);
    } else {
      texel = second ? xe_resolve_source_float_1.Load(pixel_lod)
                     : xe_resolve_source_float_0.Load(pixel_lod);
    }
    if (pack == XE_RESOLVE_FROM_RT_PACK_8_8_8_8) {
      return XeResolveDirectPackRGBA8(texel);
    }
    if (pack == XE_RESOLVE_FROM_RT_PACK_2_10_10_10) {
      return XeResolveDirectPackRGB10A2(texel);
    }
    return XeResolveDirectPackRGB10A2Float(texel);
  }
  uint4 texel;
  if (multisampled) {
    texel = second ? xe_resolve_source_uint_ms_1.Load(pixel, sample_index)
                   : xe_resolve_source_uint_ms_0.Load(pixel, sample_index);
  } else {
    texel = second ? xe_resolve_source_uint_1.Load(pixel_lod)
                   : xe_resolve_source_uint_0.Load(pixel_lod);
  }
  bool high_dword = is_64bpp && (tile_column & 1u) != 0u;
  if (pack == XE_RESOLVE_FROM_RT_PACK_16_16) {
    return (texel.x & 0xFFFFu) | (texel.y << 16u);
  }
  if (pack == XE_RESOLVE_FROM_RT_PACK_16_16_16_16) {
    uint2 packed = XeResolveDirectPackRGBA16(texel);
    return high_dword ? packed.y : packed.x;
  }
  if (pack == XE_RESOLVE_FROM_RT_PACK_32_32) {
    return high_dword ? texel.y : texel.x;
  }
  return texel.x;
}

uint XeResolveFromRTLoad(uint byte_address) {
  XeResolveFromRTLocation location = XeResolveFromRTLocate(byte_address);
  return XeResolveFromRTFetch(location, location.tile_column);
}

// Consecutive dwords within one tile row share the location; the copies' loads
// are aligned so, but a row end is handled anyway.
uint2 XeResolveFromRTLoad2(uint byte_address) {
  XeResolveFromRTLocation location = XeResolveFromRTLocate(byte_address);
  if (location.tile_column > 78u) {
    return uint2(XeResolveFromRTFetch(location, location.tile_column),
                 XeResolveFromRTLoad(byte_address + 4u));
  }
  return uint2(XeResolveFromRTFetch(location, location.tile_column),
               XeResolveFromRTFetch(location, location.tile_column + 1u));
}

uint4 XeResolveFromRTLoad4(uint byte_address) {
  XeResolveFromRTLocation location = XeResolveFromRTLocate(byte_address);
  if (location.tile_column > 76u) {
    return uint4(XeResolveFromRTFetch(location, location.tile_column),
                 XeResolveFromRTLoad(byte_address + 4u),
                 XeResolveFromRTLoad(byte_address + 8u),
                 XeResolveFromRTLoad(byte_address + 12u));
  }
  return uint4(XeResolveFromRTFetch(location, location.tile_column),
               XeResolveFromRTFetch(location, location.tile_column + 1u),
               XeResolveFromRTFetch(location, location.tile_column + 2u),
               XeResolveFromRTFetch(location, location.tile_column + 3u));
}

#ifdef XE_RESOLVE_DIRECT_REFRESH
// XeResolveDirectRefreshWrite4 / 4x64 for one texel, with the constants read
// from the binding rather than through the redirected loads.
void XeResolveFromRTRefreshWrite(uint2 pixel_index, uint texel_x,
                                 XeResolveDirectRefreshTexel value) {
  uint texture_width_and_offset_y = XeResolveFromRTConstant(8u);
  uint texture_height_and_alias_count = XeResolveFromRTConstant(12u);
  uint texture_x = pixel_index.x + texel_x +
                   ((texture_height_and_alias_count >> 24u) << 5u);
  uint texture_y = pixel_index.y + (texture_width_and_offset_y >> 16u);
  if (texture_y < (texture_height_and_alias_count & 0xFFFFu) &&
      texture_x < (texture_width_and_offset_y & 0xFFFFu)) {
    XeResolveDirectRefreshWrite(uint2(texture_x, texture_y), value,
                                (texture_height_and_alias_count >> 16u) &
                                    0x7Fu);
  }
}
#endif  // XE_RESOLVE_DIRECT_REFRESH

#endif  // XENIA_GPU_SHADERS_RESOLVE_FROM_RT_SLANG_
