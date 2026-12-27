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

// The resolve copies, with each dword they would read from the EDRAM buffer
// read instead from the render target owning its tile, packed as the dump would
// have stored it there. Sample addressing, conversion and arithmetic are the
// copies' own.
//
// Constants in the EDRAM binding, xe_resolve_from_rt_constants:
// [0]: x: with XE_RESOLVE_FROM_RT_REFRESH, the column and, above it, the row of
//         the refreshed texture the resolve starts at.
//      y: the source count (up to XE_RESOLVE_FROM_RT_MAX_SOURCES), whether the
//         20e4 depth packing rounds at bit 8, the host samples of guest 2x
//         samples 0 and 1 at bits 16 and 20, and for a refresh by a depth
//         resolve, XE_RESOLVE_FROM_RT_DEPTH_FLOAT and the first alias that takes
//         the depth and stencil as they are, not converted, at
//         XE_RESOLVE_FROM_RT_FIRST_RAW_SHIFT.
//      z: XE_RESOLVE_FROM_RT_ONLY_OWNED, and the first row to copy above it.
//      w: the number of the texture's aliases at bit 16, and
//         XE_RESOLVE_FROM_RT_SKIP_*.
// [1 + i], for source i:
//      x: the tiles it owns, counted from the one at the resolve's EDRAM base,
//         [begin, end), end in the upper half.
//      y: which tile of its render target that one would be, modulo 2^16, and
//         its pitch in tiles above it, or with XE_RESOLVE_FROM_RT_SAME_PITCH,
//         the column and, above it, the row of the pixel that one would start
//         at, signed.
//      z: its packing (XE_RESOLVE_FROM_RT_PACK_*), xenos::MsaaSamples << 8,
//         which of the two textures of its kind it reads (bit 12), and
//         XE_RESOLVE_FROM_RT_SAME_PITCH.
// Textures: two each of float, integer, multisampled float and multisampled
// integer ones. Depth is in a float one, and its stencil in the integer one
// with the same number.

#define XE_RESOLVE_FROM_RT_MAX_SOURCES 4u

// Leaves out the tiles without a source, which otherwise are copied as zeros.
#define XE_RESOLVE_FROM_RT_ONLY_OWNED 1u

// The refreshed depth texture has 20e4 rather than unorm24 depth.
#define XE_RESOLVE_FROM_RT_DEPTH_FLOAT (1u << 24u)
#define XE_RESOLVE_FROM_RT_FIRST_RAW_SHIFT 28u
// Set between encoding and commit, for a copy a later one covers.
#define XE_RESOLVE_FROM_RT_SKIP_REFRESH (1u << 22u)
#define XE_RESOLVE_FROM_RT_SKIP_STORE (1u << 23u)

#define XE_RESOLVE_FROM_RT_PACK_32 0u
#define XE_RESOLVE_FROM_RT_PACK_16_16 1u
#define XE_RESOLVE_FROM_RT_PACK_16_16_16_16 2u
#define XE_RESOLVE_FROM_RT_PACK_32_32 3u
#define XE_RESOLVE_FROM_RT_PACK_8_8_8_8 4u
#define XE_RESOLVE_FROM_RT_PACK_2_10_10_10 5u
#define XE_RESOLVE_FROM_RT_PACK_2_10_10_10_FLOAT 6u
#define XE_RESOLVE_FROM_RT_PACK_D24S8 7u
#define XE_RESOLVE_FROM_RT_PACK_D24FS8 8u

// The render target has the pitch the resolve reads the EDRAM with, and the
// resolve's rows of tiles are parts of its rows.
#define XE_RESOLVE_FROM_RT_SAME_PITCH (1u << 13u)

#include "../../ui/shaders/xesl.xesli"
#include "edram.xesli"

// The addresses hold the row and, in the lower 17 bits, the byte in the row the
// sample would have if the resolve's rows of tiles were laid out as an image.
#define XE_RESOLVE_EDRAM_ROW_BYTES (1u << 17u)
// What the resolve reads the EDRAM with.
static uint xe_resolve_from_rt_pitch_tiles;
static bool xe_resolve_from_rt_is_depth;
uint XeResolveFromRTSampleAddress(uint2 pixel, uint base_tiles, uint wrap_tiles,
                                  uint pitch_tiles, uint msaa_samples,
                                  bool is_depth, uint format_ints_log2,
                                  uint sample_index, uint2 resolution_scale) {
  xe_resolve_from_rt_pitch_tiles = pitch_tiles;
  xe_resolve_from_rt_is_depth = is_depth;
  // The sample coordinates of XeEdramOffsetBytes.
  uint2 sample = pixel;
  if (msaa_samples >= kXenosMsaaSamples_4X) {
    sample = ((pixel & ~1u) << 1u) | (pixel & 1u) |
             (((uint2(sample_index) >> uint2(0u, 1u)) & 1u) << 1u);
  } else if (msaa_samples == kXenosMsaaSamples_2X) {
    sample.x = (pixel.x & ~2u) | ((sample_index & 1u) << 1u);
    sample.y = ((pixel.y & ~1u) << 1u) | (pixel.y & 1u) | (pixel.x & 2u);
  }
  return sample.y * XE_RESOLVE_EDRAM_ROW_BYTES +
         (sample.x << (format_ints_log2 + 2u));
}
#define XeEdramOffsetBytes XeResolveFromRTSampleAddress

// For a single source: z of its constants | 1 << 16, so the source's
// format, sample count and view are known when compiling. 0 for the source
// table.
[vk::constant_id(0)] const uint kXeResolveFromRTSingleSource = 0u;

uint XeResolveFromRTLoad(uint byte_address);
uint2 XeResolveFromRTLoad2(uint byte_address);
uint4 XeResolveFromRTLoad4(uint byte_address);

// The generic copy's loads go to the render target.
#undef byte_buffer_align4_declare_xe
#define byte_buffer_align4_declare_xe(name, glsl_set, glsl_binding, hlsl_t, hlsl_t_space, msl_index)
#undef byte_buffer_align4_load4_xe
#define byte_buffer_align4_load4_xe(name, byte_address) \
    XeResolveFromRTLoad(uint(byte_address))
#undef byte_buffer_align4_load8u_xe
#define byte_buffer_align4_load8u_xe(name, byte_address) \
    XeResolveFromRTLoad2(uint(byte_address))
#undef byte_buffer_align4_load16u_xe
#define byte_buffer_align4_load16u_xe(name, byte_address) \
    XeResolveFromRTLoad4(uint(byte_address))

cbuffer xe_resolve_from_rt : register(b2) {
  uint4 xe_resolve_from_rt_constants[1u + XE_RESOLVE_FROM_RT_MAX_SOURCES];
};

// Metal assigns texture slots in declaration order. Keep the source table
// ahead of the optional refresh textures.
Texture2D<float4> xe_resolve_source_float_0;
Texture2D<float4> xe_resolve_source_float_1;
Texture2D<uint4> xe_resolve_source_uint_0;
Texture2D<uint4> xe_resolve_source_uint_1;
Texture2DMS<float4> xe_resolve_source_float_ms_0;
Texture2DMS<float4> xe_resolve_source_float_ms_1;
Texture2DMS<uint4> xe_resolve_source_uint_ms_0;
Texture2DMS<uint4> xe_resolve_source_uint_ms_1;

#include "endian.xesli"
#include "pixel_formats.xesli"
#define XE_RESOLVE_COPY_EDRAM_BYTE_BUFFER_ALIGNMENT 4
#include "resolve.xesli"

byte_buffer_align16_wo_declare_xe(xe_resolve_dest, 1, 0, u0, space0, 1)

#define LOCAL_SIZE_X_XE 8
#define LOCAL_SIZE_Y_XE 8
#define LOCAL_SIZE_Z_XE 1

// The dump's 7e3 packing of a host color component (UnclampedFloat32To7e3):
// NClamp to [0, 31.875], then PreClampedFloat32To7e3, rounding to the nearest
// even. Done on the bits so fast math can't change the clamp: as unsigned,
// everything above +infinity is a NaN or has the sign bit set, -0.0 included,
// and those all become 0. Above 0, the order of the bits is that of the values.
uint XeResolveFromRTFloat32To7e3(float value) {
  uint f32 = asuint(value);
  if (f32 > 0x7F800000u) {
    f32 = 0u;
  }
  // 31.875.
  f32 = min(f32, 0x41FF0000u);
  uint biased_f32;
  if (f32 < 0x3E800000u) {
    // Denormal 7e3, below 0.25. The shift is at least 1 here.
    biased_f32 = ((f32 & 0x7FFFFFu) | 0x800000u) >>
                 min(125u - (f32 >> 23u), 24u);
  } else {
    biased_f32 = f32 - (124u << 23u);
  }
  return ((biased_f32 + 0x7FFFu + ((biased_f32 >> 16u) & 1u)) >> 16u) &
         0x3FFu;
}

// The dump's 2_10_10_10_FLOAT packing of a host RGBA16Float sample: 7e3 RGB,
// and alpha NClamped to [0, 1] (with the same handling of NaN and the sign) as
// a 2-bit unsigned fraction.
uint XeResolveFromRTPackRGB10A2Float(float4 sample) {
  uint alpha_bits = asuint(sample.a);
  if (alpha_bits > 0x7F800000u) {
    alpha_bits = 0u;
  }
  float alpha = asfloat(min(alpha_bits, 0x3F800000u));
  return XeResolveFromRTFloat32To7e3(sample.r) |
         (XeResolveFromRTFloat32To7e3(sample.g) << 10u) |
         (XeResolveFromRTFloat32To7e3(sample.b) << 20u) |
         (uint(alpha * 3.0f + 0.5f) << 30u);
}

// The dump's 8_8_8_8 packing of a host RGBA8Unorm sample.
uint XeResolveFromRTPackRGBA8(float4 sample) {
  return uint(sample.r * 255.0f + 0.5f) |
         (uint(sample.g * 255.0f + 0.5f) << 8u) |
         (uint(sample.b * 255.0f + 0.5f) << 16u) |
         (uint(sample.a * 255.0f + 0.5f) << 24u);
}

// The dump's 2_10_10_10 packing of a host RGB10A2Unorm sample.
uint XeResolveFromRTPackRGB10A2(float4 sample) {
  return uint(sample.r * 1023.0f + 0.5f) |
         (uint(sample.g * 1023.0f + 0.5f) << 10u) |
         (uint(sample.b * 1023.0f + 0.5f) << 20u) |
         (uint(sample.a * 3.0f + 0.5f) << 30u);
}

// The dump's 16_16_16_16 packing of a host RGBA16Uint texel: the components'
// bits, red and blue in the low halves of the two dwords.
uint2 XeResolveFromRTPackRGBA16(uint4 texel) {
  return (texel.xz & 0xFFFFu) | (texel.yw << 16u);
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

// The EDRAM tile being read, in the render target owning it.
struct XeResolveFromRTTile {
  uint info;
  uint globals;
  // From the pixel at the same place in the resolve's layout to the render
  // target's.
  uint2 to_pixel;
};
static XeResolveFromRTTile xe_resolve_from_rt_tile;
// Whether the tile has a source, and whether any selected one had.
static bool xe_resolve_from_rt_owned;
static bool xe_resolve_from_rt_any_owned = false;

uint XeResolveFromRTTileInfo() {
  return kXeResolveFromRTSingleSource != 0u
             ? (kXeResolveFromRTSingleSource & 0xFFFFu)
             : xe_resolve_from_rt_tile.info;
}

bool XeResolveFromRTTileIs64bpp() {
  uint pack = XeResolveFromRTTileInfo() & 0xFFu;
  return pack == XE_RESOLVE_FROM_RT_PACK_16_16_16_16 ||
         pack == XE_RESOLVE_FROM_RT_PACK_32_32;
}

// Selects the tile of an address.
void XeResolveFromRTSelectTile(uint byte_address) {
  uint2 tile_xy = uint2((byte_address & 0x1FFFFu) / 320u, byte_address >> 21u);
  uint tile = tile_xy.y * xe_resolve_from_rt_pitch_tiles + tile_xy.x;
  xe_resolve_from_rt_tile.globals = xe_resolve_from_rt_constants[0].y;
  // The source owning the tile. A single one has all of them.
  uint source_index = 1u;
  xe_resolve_from_rt_owned = kXeResolveFromRTSingleSource != 0u;
  if (kXeResolveFromRTSingleSource == 0u) {
    uint source_count = xe_resolve_from_rt_tile.globals & 0xFFu;
    for (uint i = 1u; i <= source_count; ++i) {
      uint range = xe_resolve_from_rt_constants[i].x;
      if (tile >= (range & 0xFFFFu) && tile < (range >> 16u)) {
        source_index = i;
        xe_resolve_from_rt_owned = true;
      }
    }
  }
  xe_resolve_from_rt_any_owned |= xe_resolve_from_rt_owned;
  uint rt_place = xe_resolve_from_rt_constants[source_index].y;
  xe_resolve_from_rt_tile.info = xe_resolve_from_rt_constants[source_index].z;
  uint info = XeResolveFromRTTileInfo();
  if ((info & XE_RESOLVE_FROM_RT_SAME_PITCH) != 0u) {
    xe_resolve_from_rt_tile.to_pixel =
        uint2(int2(int(rt_place << 16u), int(rt_place)) >> 16);
    return;
  }
  uint rt_pitch_tiles = rt_place >> 16u;
  uint rt_tile = (tile + rt_place) & 0xFFFFu;
  // rt_tile / rt_pitch_tiles, both under 2^16, without an integer division: the
  // float quotient is within 1 of the exact one.
  uint rt_row = uint(float(rt_tile) * (1.0 / float(rt_pitch_tiles)));
  int rt_tile_remainder = int(rt_tile) - int(rt_row * rt_pitch_tiles);
  if (rt_tile_remainder < 0) {
    --rt_row;
  } else if (rt_tile_remainder >= int(rt_pitch_tiles)) {
    ++rt_row;
  }
  uint msaa_samples = (info >> 8u) & 3u;
  xe_resolve_from_rt_tile.to_pixel =
      (uint2(rt_tile - rt_row * rt_pitch_tiles, rt_row) - tile_xy) *
      (uint2(XeResolveFromRTTileIs64bpp() ? 40u : 80u, 16u) >>
       uint2(msaa_samples >= kXenosMsaaSamples_4X,
             msaa_samples >= kXenosMsaaSamples_2X));
}

// The one or two dwords of the sample that has a row and a column of the
// resolve, in the selected tile.
uint2 XeResolveFromRTFetch(uint row, uint column) {
  if (!xe_resolve_from_rt_owned) {
    return 0u;
  }
  uint info = XeResolveFromRTTileInfo();
  uint globals = xe_resolve_from_rt_tile.globals;
  uint pack = info & 0xFFu;
  // Depth tiles have their halves swapped (XeEdramOffsetBytes), which shows
  // where the resolve reads color from them, or depth from color.
  if ((pack >= XE_RESOLVE_FROM_RT_PACK_D24S8) != xe_resolve_from_rt_is_depth) {
    column += column % 80u >= 40u ? 0xFFFFFFD8u : 40u;
  }
  uint2 sample =
      uint2(XeResolveFromRTTileIs64bpp() ? column >> 1u : column, row);
  // The pixel and the sample at the sample coordinates.
  uint2 pixel = sample;
  int sample_index = 0;
  uint msaa_samples = (info >> 8u) & 3u;
  if (msaa_samples >= kXenosMsaaSamples_4X) {
    pixel = ((sample >> 2u) << 1u) | (sample & 1u);
    sample_index = int(((sample.x >> 1u) & 1u) | (sample.y & 2u));
  } else if (msaa_samples == kXenosMsaaSamples_2X) {
    pixel.x = (sample.x & ~2u) | (sample.y & 2u);
    pixel.y = ((sample.y >> 2u) << 1u) | (sample.y & 1u);
    sample_index = int((globals >> (16u + 4u * ((sample.x >> 1u) & 1u))) & 0xFu);
  }
  bool multisampled = msaa_samples != kXenosMsaaSamples_1X;
  bool second = ((info >> 12u) & 1u) != 0u;
  // Tiles are whole groups of the pixels rearranged above.
  int2 texel_index = int2(pixel + xe_resolve_from_rt_tile.to_pixel);
  int3 texel_index_lod = int3(texel_index, 0);
  float4 texel_float = 0.0;
  if (pack >= XE_RESOLVE_FROM_RT_PACK_8_8_8_8) {
    if (multisampled) {
      texel_float =
          second ? xe_resolve_source_float_ms_1.Load(texel_index, sample_index)
                 : xe_resolve_source_float_ms_0.Load(texel_index, sample_index);
    } else {
      texel_float = second ? xe_resolve_source_float_1.Load(texel_index_lod)
                           : xe_resolve_source_float_0.Load(texel_index_lod);
    }
    if (pack == XE_RESOLVE_FROM_RT_PACK_8_8_8_8) {
      return XeResolveFromRTPackRGBA8(texel_float);
    }
    if (pack == XE_RESOLVE_FROM_RT_PACK_2_10_10_10) {
      return XeResolveFromRTPackRGB10A2(texel_float);
    }
    if (pack == XE_RESOLVE_FROM_RT_PACK_2_10_10_10_FLOAT) {
      return XeResolveFromRTPackRGB10A2Float(texel_float);
    }
  }
  uint4 texel;
  if (multisampled) {
    texel = second ? xe_resolve_source_uint_ms_1.Load(texel_index, sample_index)
                   : xe_resolve_source_uint_ms_0.Load(texel_index, sample_index);
  } else {
    texel = second ? xe_resolve_source_uint_1.Load(texel_index_lod)
                   : xe_resolve_source_uint_0.Load(texel_index_lod);
  }
  if (pack >= XE_RESOLVE_FROM_RT_PACK_D24S8) {
    uint packed_depth;
    if (pack == XE_RESOLVE_FROM_RT_PACK_D24S8) {
      // The dump's roundEven(depth * 0xFFFFFF), the fraction being exact.
      float depth_scaled = texel_float.x * 16777215.0;
      float depth_floor = floor(depth_scaled);
      float depth_fraction = depth_scaled - depth_floor;
      packed_depth = uint(depth_floor);
      if (depth_fraction > 0.5 ||
          (depth_fraction == 0.5 && (packed_depth & 1u) != 0u)) {
        ++packed_depth;
      }
    } else {
      packed_depth = XeResolveFromRTDepthTo20e4(asuint(texel_float.x),
                                                ((globals >> 8u) & 1u) != 0u);
    }
    return (packed_depth << 8u) | (texel.x & 0xFFu);
  }
  if (pack == XE_RESOLVE_FROM_RT_PACK_16_16) {
    return (texel.x & 0xFFFFu) | (texel.y << 16u);
  }
  if (pack == XE_RESOLVE_FROM_RT_PACK_16_16_16_16) {
    return XeResolveFromRTPackRGBA16(texel);
  }
  return texel.xy;
}

// The row and the column of an address.
uint2 XeResolveFromRTDword(uint byte_address) {
#ifndef XE_RESOLVE_FROM_RT_ONE_TILE
  XeResolveFromRTSelectTile(byte_address);
#endif
  return uint2(byte_address >> 17u, (byte_address & 0x1FFFFu) >> 2u);
}

uint XeResolveFromRTLoad(uint byte_address) {
  uint2 dword = XeResolveFromRTDword(byte_address);
  uint2 value = XeResolveFromRTFetch(dword.x, dword.y);
  return XeResolveFromRTTileIs64bpp() && (dword.y & 1u) != 0u ? value.y
                                                              : value.x;
}

// The copies' vector loads are aligned to their size.
uint2 XeResolveFromRTLoad2(uint byte_address) {
  uint2 dword = XeResolveFromRTDword(byte_address);
  uint2 value = XeResolveFromRTFetch(dword.x, dword.y);
  if (!XeResolveFromRTTileIs64bpp()) {
    value.y = XeResolveFromRTFetch(dword.x, dword.y + 1u).x;
  }
  return value;
}

uint4 XeResolveFromRTLoad4(uint byte_address) {
  return uint4(XeResolveFromRTLoad2(byte_address),
               XeResolveFromRTLoad2(byte_address + 8u));
}

// The texture-cache images of the destination, the primary one and up to three
// aliases.
#ifdef XE_RESOLVE_FROM_RT_REFRESH
#if XE_RESOLVE_FROM_RT_BPP == 64
typedef uint2 XeResolveFromRTTexel;
#else
typedef uint XeResolveFromRTTexel;
#endif
WTexture2DArray<XeResolveFromRTTexel> xe_resolve_refresh_texture;
WTexture2DArray<XeResolveFromRTTexel> xe_resolve_refresh_alias_0;
WTexture2DArray<XeResolveFromRTTexel> xe_resolve_refresh_alias_1;
WTexture2DArray<XeResolveFromRTTexel> xe_resolve_refresh_alias_2;

// The bits a depth texture has for the resolved dword, as loading it would give
// (texture_load_depth_*).
XeResolveFromRTTexel XeResolveFromRTDepthTexel(XeResolveFromRTTexel packed) {
#if XE_RESOLVE_FROM_RT_BPP == 32
  uint4 depth = uint4(packed >> 8u);
  return (xe_resolve_from_rt_constants[0].y & XE_RESOLVE_FROM_RT_DEPTH_FLOAT) !=
                 0u
             ? XeFloat20e4To32(depth).x
             : asuint(XeUNorm24To32(depth).x);
#else
  return packed;
#endif
}

void XeResolveFromRTRefreshWrite(uint3 texel, XeResolveFromRTTexel value,
                                 XeResolveFromRTTexel raw) {
  uint alias_count = (xe_resolve_from_rt_constants[0].w >> 16u) & 3u;
  // The aliases before the first with the raw bits have the first one's.
  uint first_raw =
      (xe_resolve_from_rt_constants[0].y >> XE_RESOLVE_FROM_RT_FIRST_RAW_SHIFT) &
      3u;
  xe_resolve_refresh_texture.Store(texel, value);
  if (alias_count >= 1u) {
    xe_resolve_refresh_alias_0.Store(texel, first_raw <= 0u ? raw : value);
  }
  if (alias_count >= 2u) {
    xe_resolve_refresh_alias_1.Store(texel, first_raw <= 1u ? raw : value);
  }
  if (alias_count >= 3u) {
    xe_resolve_refresh_alias_2.Store(texel, first_raw <= 2u ? raw : value);
  }
}

// Metal ignores the writes outside the textures.
void XeResolveFromRTRefresh(
    XeResolveInfo resolve_info, uint2 pixel_index,
    XeResolveFromRTTexel raw[XE_RESOLVE_FROM_RT_PIXELS]) {
  uint offset = xe_resolve_from_rt_constants[0].x;
  uint3 texel = uint3(pixel_index + uint2(offset & 0xFFFFu, offset >> 16u), 0u);
  XeResolveFromRTTexel values[XE_RESOLVE_FROM_RT_PIXELS];
  [unroll] for (uint i = 0u; i < XE_RESOLVE_FROM_RT_PIXELS; ++i) {
    values[i] = resolve_info.edram_is_depth ? XeResolveFromRTDepthTexel(raw[i])
                                            : raw[i];
  }
  [unroll] for (uint i = 0u; i < XE_RESOLVE_FROM_RT_PIXELS; ++i) {
    XeResolveFromRTRefreshWrite(texel + uint3(i, 0u, 0u), values[i], raw[i]);
  }
}
#endif  // XE_RESOLVE_FROM_RT_REFRESH

#endif  // XENIA_GPU_SHADERS_RESOLVE_FROM_RT_SLANG_
