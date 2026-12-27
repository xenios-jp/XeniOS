// Open-pass TBDR tile resolve kernels (Apple4+ imageblock reads).
// Matches TileResolveConstants in src/xenia/gpu/metal/metal_resolve_encoder.h.
// The dump shader's direct resolve per pixel (edram_dump_shader.cc), reading
// the render target from the pass's tiles: the render target's bits packed as
// the dump packs them, the red/blue swap of the resolve's format, the endian
// swap, and the store at XeResolveDestPixelAddress. One thread per pixel, one
// threadgroup per tile.

#include <metal_stdlib>
using namespace metal;

struct XeTileResolveConstants {
  uint2 origin;
  uint2 size;
  uint2 dest_offset;
  uint dest_pitch_macro_tiles;
  uint dest_slice_pitch_macro_tiles;
  uint dest_base;
  uint dest_array;
  uint dest_slice;
  uint swap;
  uint swap_bytes_in_16;
  uint swap_halves_in_32;
  uint exchange_dwords;
  uint bytes_per_block_log2;
  uint2 refresh_size;
  uint2 refresh_offset;
  uint exp_bias_factor_bits;
  uint sample;
  uint skip_guest_store;
};

// XenosTextureTiledAddressCombine.
static uint XeTileResolveCombine(uint outer_inner_bytes, uint bank, uint pipe,
                                 uint y_lsb) {
  return (y_lsb << 4) | (pipe << 6) | (bank << 11) |
         (outer_inner_bytes & 0xFu) | (((outer_inner_bytes >> 4) & 0x1u) << 5) |
         (((outer_inner_bytes >> 5) & 0x7u) << 8) |
         (outer_inner_bytes >> 8 << 12);
}

// XenosTextureTiledAddress2D / 3D.
static uint XeTileResolveTiledAddress(uint2 p,
                                      constant XeTileResolveConstants& c) {
  if (c.dest_array != 0u) {
    uint outer = ((((c.dest_slice >> 2) * c.dest_slice_pitch_macro_tiles +
                    (p.y >> 4)) * c.dest_pitch_macro_tiles) + (p.x >> 5)) << 7;
    uint inner = ((c.dest_slice & 0x3u) << 5) | (((p.y >> 1) & 0x3u) << 3) |
                 (p.x & 0x7u);
    uint bank = ((p.y >> 3) ^ (c.dest_slice >> 2)) & 0x1u;
    return XeTileResolveCombine((outer | inner) << c.bytes_per_block_log2,
                                bank,
                                ((p.x >> 3) & 0x3u) ^ (bank << 1), p.y & 1u);
  }
  uint outer = ((p.y >> 5) * c.dest_pitch_macro_tiles + (p.x >> 5)) << 6;
  uint inner = (((p.y >> 1) & 0x7u) << 3) | (p.x & 0x7u);
  return XeTileResolveCombine((outer | inner) << c.bytes_per_block_log2,
                              (p.y >> 4) & 0x1u,
                              ((p.x >> 3) & 0x3u) ^ (((p.y >> 3) & 0x1u) << 1),
                              p.y & 1u);
}

// What the pipeline does, known when it's made.
// How many texture-cache textures the resolve refreshes, 0 to 4: the first
// and its aliases, 2D array views of a uint format as wide as the output.
constant uint xe_tile_resolve_refresh_count [[function_constant(0)]];
constant bool xe_tile_resolve_refresh_0 = xe_tile_resolve_refresh_count > 0u;
constant bool xe_tile_resolve_refresh_1 = xe_tile_resolve_refresh_count > 1u;
constant bool xe_tile_resolve_refresh_2 = xe_tile_resolve_refresh_count > 2u;
constant bool xe_tile_resolve_refresh_3 = xe_tile_resolve_refresh_count > 3u;
// xenos::ColorRenderTargetFormat of the render target, with the "as
// 10_10_10_10" and "as 16_16_16_16" ones replaced by the ones they equal.
constant uint xe_tile_resolve_source_format [[function_constant(1)]];
// xenos::ColorFormat of the destination the pixels are converted to, or
// XE_TILE_RESOLVE_BITS to store the render target's own bits.
constant uint xe_tile_resolve_dest_format [[function_constant(2)]];
#define XE_TILE_RESOLVE_BITS 63u
// How many samples are averaged, 1, 2 or 4 (the guest 4x sample numbering
// matches the host one). With 1, constants.sample is taken.
constant uint xe_tile_resolve_samples [[function_constant(3)]];
// The number format of a fixed-point destination of a conversion: 0 for
// unsigned fractions, 1 for signed ones, 2 for unsigned integers, 3 for signed.
constant uint xe_tile_resolve_num_format [[function_constant(4)]];

constant bool xe_tile_resolve_bits =
    xe_tile_resolve_dest_format == XE_TILE_RESOLVE_BITS;
constant uint xe_tile_resolve_dest_bytes =
    xe_tile_resolve_bits ? (xe_tile_resolve_source_format == 5u ||
                                    xe_tile_resolve_source_format == 7u ||
                                    xe_tile_resolve_source_format == 15u
                                ? 8u
                                : 4u)
    : xe_tile_resolve_dest_format == 2u  ? 1u
    : xe_tile_resolve_dest_format == 30u ? 2u
    : xe_tile_resolve_dest_format == 26u ||
            xe_tile_resolve_dest_format == 32u
        ? 8u
        : 4u;

// XeResolveSwapRedBlue_8_8_8_8, XeResolveSwapRedBlue_2_10_10_10 and
// XeResolveSwap4PixelsRedBlue64bpp, keyed on the resolve's format as in the
// dump shader.
static uint2 XeTileResolveSwapRedBlue(constant XeTileResolveConstants& c,
                                      uint2 value) {
  if (xe_tile_resolve_dest_bytes == 8u) {
    if (c.swap == 3u) {
      value = uint2((value.x & ~0xFFFFu) | (value.y & 0xFFFFu),
                    (value.y & ~0xFFFFu) | (value.x & 0xFFFFu));
    }
  } else if (c.swap == 1u) {
    value.x = (value.x & ~0xFF00FFu) | ((value.x & 0xFFu) << 16) |
              ((value.x >> 16) & 0xFFu);
  } else if (c.swap == 2u) {
    value.x = (value.x & ~0x3FF003FFu) | ((value.x & 0x3FFu) << 20) |
              ((value.x >> 20) & 0x3FFu);
  }
  return value;
}

// XeEndianSwap64 - the dword exchange for 8in64, then XeEndianSwap32 on each
// dword - and the store at XeResolveDestPixelAddress.
static void XeTileResolveStore(constant XeTileResolveConstants& c,
                               device uint* dest, uint2 p, uint2 value) {
  uint address = c.dest_base + XeTileResolveTiledAddress(p + c.dest_offset, c);
  if (xe_tile_resolve_dest_bytes == 1u) {
    reinterpret_cast<device uchar*>(dest)[address] = uchar(value.x);
    return;
  }
  if (xe_tile_resolve_dest_bytes == 8u && c.exchange_dwords != 0u) {
    value = value.yx;
  }
  if (c.swap_bytes_in_16 != 0u) {
    value = ((value & 0x00FF00FFu) << 8) | ((value & 0xFF00FF00u) >> 8);
  }
  if (xe_tile_resolve_dest_bytes == 2u) {
    reinterpret_cast<device ushort*>(dest)[address >> 1] = ushort(value.x);
    return;
  }
  if (c.swap_halves_in_32 != 0u) {
    value = (value << 16) | (value >> 16);
  }
  dest[address >> 2] = value.x;
  if (xe_tile_resolve_dest_bytes == 8u) {
    dest[(address >> 2) + 1] = value.y;
  }
}

static uint XeTileResolvePack8888(uint4 n) {
  return n.x | (n.y << 8u) | (n.z << 16u) | (n.w << 24u);
}
static uint XeTileResolvePack2101010(uint4 n) {
  return n.x | (n.y << 10u) | (n.z << 20u) | (n.w << 30u);
}
static uint4 XeTileResolveUnpack2101010(uint packed) {
  return uint4(packed, packed >> 10u, packed >> 20u, packed >> 30u) &
         uint4(1023u, 1023u, 1023u, 3u);
}
// Each component of a host RGB10A2Unorm color converted with
// OpConvertFToU(c * 1023 + 0.5), alpha with 3.
static uint4 XeTileResolveUnorm2101010(float4 color) {
  return uint4(color * float4(1023.0f, 1023.0f, 1023.0f, 3.0f) + 0.5f) &
         uint4(1023u, 1023u, 1023u, 3u);
}
// The dump's 7e3 packing of a host color component, on the bits
// (XeResolveDirectFloat32To7e3): NaNs and everything with the sign bit become
// 0, the rest is clamped to 31.875 and rounded to the nearest even.
static uint XeTileResolveFloat32To7e3(float value) {
  uint f32 = as_type<uint>(value);
  if (f32 > 0x7F800000u) {
    f32 = 0u;
  }
  f32 = min(f32, 0x41FF0000u);
  uint biased_f32;
  if (f32 < 0x3E800000u) {
    biased_f32 = ((f32 & 0x7FFFFFu) | 0x800000u) >>
                 min(125u - (f32 >> 23u), 24u);
  } else {
    biased_f32 = f32 - (124u << 23u);
  }
  return ((biased_f32 + 0x7FFFu + ((biased_f32 >> 16u) & 1u)) >> 16u) &
         0x3FFu;
}
// A 2_10_10_10_FLOAT render target's pixel (RGBA16Float, read as float like the
// compute copies read it), as the dump packs it
// (XeResolveDirectPackRGB10A2Float): 7e3 RGB, and alpha clamped to [0, 1] the
// same way as a 2-bit unsigned fraction. Half denormals are below half the
// smallest 7e3 step, so they pack to 0 whether or not they are flushed.
static uint XeTileResolvePackRGB10Float(float4 color) {
  uint alpha_bits = as_type<uint>(color.w);
  if (alpha_bits > 0x7F800000u) {
    alpha_bits = 0u;
  }
  float alpha = as_type<float>(min(alpha_bits, 0x3F800000u));
  return XeTileResolvePack2101010(uint4(XeTileResolveFloat32To7e3(color.x),
                                        XeTileResolveFloat32To7e3(color.y),
                                        XeTileResolveFloat32To7e3(color.z),
                                        uint(alpha * 3.0f + 0.5f)));
}
// XeUnpackR10G10B10A2Float's 7e3 component.
static float XeTileResolve7e3To32(uint f10) {
  uint mantissa = f10 & 0x7Fu;
  uint exponent = f10 >> 7u;
  if (exponent == 0u) {
    uint mantissa_lzcnt = 7u - (31u - clz(mantissa));
    exponent = 1u - mantissa_lzcnt;
    mantissa = (mantissa << mantissa_lzcnt) & 0x7Fu;
  }
  return as_type<float>(f10 != 0u ? ((exponent + 124u) << 23u) |
                                        (mantissa << 16u)
                                  : 0u);
}

// The render target's bits as the dump shader packs them. Every tile dispatch
// of a pass has to declare the same imageblock member type, so the attachments
// are read as half4 (the 16-bit float formats, exact, denormals included) or
// float4 (the rest; a 32-bit float is exact either way).
static uint2 XeTileResolveBits(half4 color) {
  return xe_tile_resolve_source_format == 6u
             ? uint2(as_type<uint>(color.xy), 0u)
             : as_type<uint2>(color);
}
static uint2 XeTileResolveBits(float4 color) {
  switch (xe_tile_resolve_source_format) {
    case 0u:
      return uint2(XeTileResolvePack8888(uint4(color * 255.0f + 0.5f)), 0u);
    case 2u:
      return uint2(XeTileResolvePack2101010(XeTileResolveUnorm2101010(color)),
                   0u);
    case 3u:
      return uint2(XeTileResolvePackRGB10Float(color), 0u);
    case 14u:
      return uint2(as_type<uint>(color.x), 0u);
    default:
      return as_type<uint2>(color.xy);
  }
}

// The console's average of 8-bit unorm samples, as resolve.xesli does it: each
// byte widened to 10 bits by replication, the sum divided by the sample count
// truncating, then truncated to 8 bits.
// Or resolve.xesli's average of 2_10_10_10 bits, in its operation order: each
// sample unpacked as XeUnpackR10G10B10A2UNorm, with 1/1023 and 1/3's exact
// bits, summed in sample order, scaled, and packed as XePackFixed packs
// unsigned fractions. Each multiply and add is rounded on its own (fma with a
// zero or unit operand), as the compute shader rounds them, so the output
// matches it bit for bit.
static uint XeTileResolveAverageBits(thread const float4* samples) {
  if (xe_tile_resolve_source_format == 0u) {
    uint4 sum = 0u;
    for (uint i = 0u; i < xe_tile_resolve_samples; ++i) {
      uint4 bytes = uint4(samples[i] * 255.0f + 0.5f);
      sum += (bytes << 2u) | (bytes >> 6u);
    }
    return XeTileResolvePack8888(sum >>
                                 (xe_tile_resolve_samples == 4u ? 4u : 3u));
  }
  const float4 scale =
      float4(as_type<float>(0x3A802008u), as_type<float>(0x3A802008u),
             as_type<float>(0x3A802008u), as_type<float>(0x3EAAAAABu));
  float4 sum;
  for (uint i = 0u; i < xe_tile_resolve_samples; ++i) {
    float4 sample = fma(float4(XeTileResolveUnpack2101010(
                            XeTileResolveBits(samples[i]).x)),
                        scale, float4(0.0f));
    sum = i ? fma(float4(1.0f), sum, sample) : sample;
  }
  return XeTileResolvePack2101010(XeTileResolveUnorm2101010(
      saturate(sum * (xe_tile_resolve_samples == 4u ? 0.25f : 0.5f))));
}

// XePackFixed.
static uint XeTileResolvePackFixed(float value, uint bits) {
  uint unsigned_max = (1u << bits) - 1u;
  uint packed = 0u;
  if (xe_tile_resolve_num_format == 1u) {
    float positive_max = float((1u << (bits - 1u)) - 1u);
    packed = uint(int(min(max(value, -1.0f), 1.0f) * positive_max +
                      (value >= 0.0f ? 0.5f : -0.5f)));
  } else if (xe_tile_resolve_num_format == 2u) {
    packed = uint(min(max(value, 0.0f), float(unsigned_max)) + 0.5f);
  } else if (xe_tile_resolve_num_format == 3u) {
    int signed_min = -int(1u << (bits - 1u));
    int signed_max = int((1u << (bits - 1u)) - 1u);
    packed = uint(int(min(max(value, float(signed_min)), float(signed_max)) +
                      (value >= 0.0f ? 0.5f : -0.5f)));
  } else {
    packed = uint(saturate(value) * float(unsigned_max) + 0.5f);
  }
  return packed & unsigned_max;
}

// The pixel as the dump packs it and the copy unpacks it.
static float4 XeTileResolveUnpacked(half4 color) { return float4(color); }
static float4 XeTileResolveUnpacked(float4 color) {
  switch (xe_tile_resolve_source_format) {
    case 0u:
      return float4(uint4(color * 255.0f + 0.5f)) * (1.0f / 255.0f);
    case 2u:
      return float4(XeTileResolveUnorm2101010(color)) *
             float4(1.0f / 1023.0f, 1.0f / 1023.0f, 1.0f / 1023.0f,
                    1.0f / 3.0f);
    case 3u: {
      uint4 n = XeTileResolveUnpack2101010(XeTileResolvePackRGB10Float(color));
      return float4(XeTileResolve7e3To32(n.x), XeTileResolve7e3To32(n.y),
                    XeTileResolve7e3To32(n.z), float(n.w) * (1.0f / 3.0f));
    }
    case 4u:
      // RG16Snorm aliases -32768 and -32767.
      return float4(rint(color.xy * 32767.0f) * (1.0f / 1024.0f), 0.0f, 0.0f);
    default:
      return rint(color * 32767.0f) * (1.0f / 1024.0f);
  }
}

// The generic copies' conversion of one pixel between two color formats
// (resolve_full_8bpp, 16bpp, 32bpp and 64bpp), of one sample or of the average
// of several, and the exponent bias. The sums of 7e3 values and their scaling
// by a power of two are exact.
template <typename T>
static uint2 XeTileResolveConvert(thread const T* samples,
                                  constant XeTileResolveConstants& c) {
  float4 pixel = XeTileResolveUnpacked(samples[0]);
  for (uint i = 1u; i < xe_tile_resolve_samples; ++i) {
    pixel += XeTileResolveUnpacked(samples[i]);
  }
  if (xe_tile_resolve_source_format == 0u ||
      xe_tile_resolve_source_format == 2u) {
    // dest_array is 0 or 1, so this changes nothing, but it keeps fast math
    // from merging the unpacking with the bias and the packing, which would
    // round differently than the copies.
    pixel = as_type<float4>(as_type<uint4>(pixel) ^ (c.dest_array >> 1u));
  }
  if (xe_tile_resolve_dest_format == 30u) {
    // Only copied without a bias and a swap.
    return uint2(as_type<ushort>(half(pixel.x)), 0u);
  }
  float bias = as_type<float>(c.exp_bias_factor_bits);
  pixel *= bias * (xe_tile_resolve_samples == 4u   ? 0.25f
                   : xe_tile_resolve_samples == 2u ? 0.5f
                                                   : 1.0f);
  if (xe_tile_resolve_source_format == 4u &&
      xe_tile_resolve_dest_format == 2u) {
    // Missing alpha is 1.0 before the exponent bias.
    pixel.w = bias;
  }
  if (c.swap != 0u) {
    pixel = pixel.zyxw;
  }
  // The width of red, green and blue; alpha has the rest.
  uint3 bits;
  switch (xe_tile_resolve_dest_format) {
    case 2u:
      // k_8: red, or alpha with the swap (XeResolveUnpack32bpp8ScalarSamples).
      return uint2(XeTileResolvePackFixed(c.swap != 0u ? pixel.w : pixel.x, 8u),
                   0u);
    case 32u:
      return as_type<uint2>(half4(pixel));
    case 26u: {
      uint4 n = uint4(XeTileResolvePackFixed(pixel.x, 16u),
                      XeTileResolvePackFixed(pixel.y, 16u),
                      XeTileResolvePackFixed(pixel.z, 16u),
                      XeTileResolvePackFixed(pixel.w, 16u));
      return n.xz | (n.yw << 16u);
    }
    case 6u:
      bits = uint3(8u, 8u, 8u);
      break;
    case 7u:
      bits = uint3(10u, 10u, 10u);
      break;
    case 16u:
      bits = uint3(11u, 11u, 10u);
      break;
    default:
      bits = uint3(16u, 16u, 0u);
      break;
  }
  uint packed = XeTileResolvePackFixed(pixel.x, bits.x) |
                (XeTileResolvePackFixed(pixel.y, bits.y)
                 << bits.x);
  if (bits.z != 0u) {
    uint shift = bits.x + bits.y;
    packed |= XeTileResolvePackFixed(pixel.z, bits.z) << shift;
    shift += bits.z;
    if (shift < 32u) {
      packed |= XeTileResolvePackFixed(pixel.w, 32u - shift)
                << shift;
    }
  }
  return uint2(packed, 0u);
}

static uint2 XeTileResolvePixel(thread const half4* samples,
                                constant XeTileResolveConstants& c) {
  return xe_tile_resolve_bits
             ? XeTileResolveSwapRedBlue(c, XeTileResolveBits(samples[0]))
             : XeTileResolveConvert(samples, c);
}
static uint2 XeTileResolvePixel(thread const float4* samples,
                                constant XeTileResolveConstants& c) {
  if (!xe_tile_resolve_bits) {
    return XeTileResolveConvert(samples, c);
  }
  return XeTileResolveSwapRedBlue(
      c, xe_tile_resolve_samples > 1u
             ? uint2(XeTileResolveAverageBits(samples), 0u)
             : XeTileResolveBits(samples[0]));
}

// Both copies take the same sample at the same position. Each keeps its
// independent guest address, endian conversion and optional dead-store flag.
struct XeTileResolvePair {
  float4 first [[color(1)]];
  float4 second [[color(2)]];
};

kernel void xe_tile_resolve_8888Pair_1(
    imageblock<XeTileResolvePair, imageblock_layout_implicit> pixels,
    constant XeTileResolveConstants& a [[buffer(0)]],
    device uint* dest [[buffer(1)]],
    constant XeTileResolveConstants& b [[buffer(2)]],
    texture2d_array<uint, access::write> first
        [[texture(0), function_constant(xe_tile_resolve_refresh_1)]],
    texture2d_array<uint, access::write> second [[texture(1)]],
    ushort2 in_tile [[thread_position_in_threadgroup]],
    uint2 pixel [[thread_position_in_grid]]) {
  uint2 p = pixel - a.origin;
  if (any(p >= a.size)) {
    return;
  }
  auto data = pixels.read(in_tile, a.sample, imageblock_data_rate::sample);
  if (a.skip_guest_store <= uint(xe_tile_resolve_refresh_1)) {
    uint2 v = XeTileResolvePixel(&data.first, a);
    if (xe_tile_resolve_refresh_1) {
      uint2 texel = p + a.refresh_offset;
      if (all(texel < a.refresh_size)) {
        first.write(uint4(v, 0u, 0u), texel, 0);
      }
    }
    if (!a.skip_guest_store) XeTileResolveStore(a, dest, p, v);
  }
  if (b.skip_guest_store <= 1u) {
    uint2 v = XeTileResolvePixel(&data.second, b);
    uint2 texel = p + b.refresh_offset;
    if (all(texel < b.refresh_size)) {
      second.write(uint4(v, 0u, 0u), texel, 0);
    }
    if (!b.skip_guest_store) XeTileResolveStore(b, dest, p, v);
  }
}

template <typename T, uint I>
struct XeTileResolveMember {
  T color [[color(I)]];
};
template <typename T, uint I>
kernel void xe_tile_resolve(
    imageblock<XeTileResolveMember<T, I>, imageblock_layout_implicit> pixels,
    constant XeTileResolveConstants& constants [[buffer(0)]],
    device uint* dest [[buffer(1)]],
    texture2d_array<uint, access::write> refresh_0
    [[texture(0), function_constant(xe_tile_resolve_refresh_0)]],
    texture2d_array<uint, access::write> refresh_1
    [[texture(1), function_constant(xe_tile_resolve_refresh_1)]],
    texture2d_array<uint, access::write> refresh_2
    [[texture(2), function_constant(xe_tile_resolve_refresh_2)]],
    texture2d_array<uint, access::write> refresh_3
    [[texture(3), function_constant(xe_tile_resolve_refresh_3)]],
    ushort2 pixel_in_tile [[thread_position_in_threadgroup]],
    uint2 pixel [[thread_position_in_grid]]) {
  if (constants.skip_guest_store > uint(xe_tile_resolve_refresh_0)) {
    return;
  }
  uint2 p = pixel - constants.origin;
  if (any(p >= constants.size)) {
    return;
  }
  T samples[4];
  for (uint i = 0u; i < xe_tile_resolve_samples; ++i) {
    samples[i] =
        pixels
            .read(pixel_in_tile,
                  ushort(xe_tile_resolve_samples > 1u ? i : constants.sample),
                  imageblock_data_rate::sample)
            .color;
  }
  uint2 value = XeTileResolvePixel(samples, constants);
  if (xe_tile_resolve_refresh_0) {
    // The texture-cache refresh texel: the swapped bits, not yet
    // endian-transformed, as the ordinary loader would copy them from the
    // resolved memory.
    uint2 texel = p + constants.refresh_offset;
    if (all(texel < constants.refresh_size)) {
      uint4 refresh = uint4(value, 0u, 0u);
      refresh_0.write(refresh, texel, 0);
      if (xe_tile_resolve_refresh_1) {
        refresh_1.write(refresh, texel, 0);
      }
      if (xe_tile_resolve_refresh_2) {
        refresh_2.write(refresh, texel, 0);
      }
      if (xe_tile_resolve_refresh_3) {
        refresh_3.write(refresh, texel, 0);
      }
    }
  }
  if (!constants.skip_guest_store) {
    XeTileResolveStore(constants, dest, p, value);
  }
}
#define XE_TILE_RESOLVE(type, index)                                        \
  template [[host_name("xe_tile_resolve_" #type "_" #index)]] kernel        \
      decltype(xe_tile_resolve<type##4, index>)                             \
          xe_tile_resolve<type##4, index>;
XE_TILE_RESOLVE(float, 0)
XE_TILE_RESOLVE(float, 1)
XE_TILE_RESOLVE(float, 2)
XE_TILE_RESOLVE(float, 3)
XE_TILE_RESOLVE(half, 0)
XE_TILE_RESOLVE(half, 1)
XE_TILE_RESOLVE(half, 2)
XE_TILE_RESOLVE(half, 3)

// After the pass, the output of a tile resolve that was written to a staging
// buffer, at its offsets from the start of the destination extent, because
// draws of the pass read the destination: the same stores, from the buffer.
kernel void xe_tile_resolve_copy_staged(
    constant XeTileResolveConstants& c [[buffer(0)]],
    constant uint& staging_start [[buffer(1)]],
    device const uint* staging [[buffer(2)]], device uint* dest [[buffer(3)]],
    uint2 p [[thread_position_in_grid]]) {
  if (any(p >= c.size)) {
    return;
  }
  uint address = c.dest_base + XeTileResolveTiledAddress(p + c.dest_offset, c);
  uint index = address >> 2;
  uint staged = (address - staging_start) >> 2;
  dest[index] = staging[staged];
  if (c.bytes_per_block_log2 > 2u) {
    dest[index + 1] = staging[staged + 1];
  }
}
