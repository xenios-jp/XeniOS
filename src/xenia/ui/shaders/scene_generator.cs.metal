/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// What metal_scene_upscaler.mm takes the world of the guest's picture apart from its
// 2D with, and puts the 2D back over the enlarged world with.

#include <metal_stdlib>
using namespace metal;

// The colour a 7e3 float's bits are when taken for fixed point, and back.
float3 pack_7e3(float3 value) {
  value = clamp(value, 0.0f, 31.875f);
  float3 power = clamp(floor(log2(max(value, 1.0e-6f))), -2.0f, 4.0f);
  return select((power + 3.0f + (value * exp2(-power) - 1.0f)) * 128.0f, value * 512.0f,
                value < 0.25f) * (1.0f / 1023.0f);
}
float3 unpack_7e3(float3 color) {
  float3 bits = color * (1023.0f / 128.0f);
  float3 power = floor(bits);
  return select(exp2(power - 3.0f) * (1.0f + bits - power), bits * 0.25f, power < 1.0f);
}

// The index of a texel in a tiled surface of 32 bits per texel.
uint tiled_index(uint2 at, uint pitch) {
  uint macro = ((at.x >> 5) + (at.y >> 5) * ((pitch + 31) >> 5)) << 9;
  uint micro = ((at.x & 7) + ((at.y & 6) << 2)) << 2;
  uint offset = macro + ((micro & ~15u) << 1) + (micro & 15) + ((at.y & 8) << 5) +
                ((at.y & 1) << 4);
  return (((offset & ~511u) << 3) + ((offset & 448) << 2) + (offset & 63) +
          ((at.y & 16) << 7) + (((((at.y & 8) >> 2) + (at.x >> 3)) & 3) << 6)) >> 2;
}

struct TakeConstants {
  uint depth_pitch;
  uint depth_is_float;
  uint depth_endian;
  uint packed_float;
  float2 depth_scale;
  uint depth_is_reverse;
  float color_scale;
};

kernel void xe_scene_take(texture2d<float, access::read> surface [[texture(0)]],
                          texture2d<float, access::write> scene [[texture(1)]],
                          texture2d<float, access::write> depth_out [[texture(2)]],
                          const device uint* depth_in [[buffer(0)]],
                          constant TakeConstants& constants [[buffer(1)]],
                          uint2 at [[thread_position_in_grid]]) {
  float3 color = surface.read(at).rgb;
  scene.write(float4(constants.packed_float ? pack_7e3(color) : color * constants.color_scale,
                     1.0f), at);

  uint bits = depth_in[tiled_index(
      uint2((float2(at) + 0.5f) * constants.depth_scale), constants.depth_pitch)];
  if (constants.depth_endian == 1 || constants.depth_endian == 2) {
    bits = ((bits & 0x00FF00FF) << 8) | ((bits >> 8) & 0x00FF00FF);
  }
  if (constants.depth_endian == 2 || constants.depth_endian == 3) {
    bits = (bits << 16) | (bits >> 16);
  }
  bits >>= 8;
  float depth;
  if (constants.depth_is_float) {
    uint exponent = bits >> 20;
    uint mantissa = bits & 0xFFFFF;
    depth = exponent ? as_type<float>(((exponent + 112) << 23) | (mantissa << 3))
                     : float(mantissa) * 0x1.0p-34f;
  } else {
    depth = float(bits) * (1.0f / 16777215.0f);
  }
  depth_out.write(float4(constants.depth_is_reverse ? 1.0f - depth : depth), at);
}

struct SceneConstants {
  float4x4 world_to_last;
  float4x4 held_to_last;
  float held_depth;
  float world_alpha;
  uint packed_float;
  float2 last_jitter;
  float2 new_jitter;
  float2 scale;
  float color_scale;
};

// How much of the world shows through the 2D, from the alpha they left. The blend that
// covers the world by a leaves a * a + (1 - a) * the world's alpha behind, which tells
// a when that alpha is large. Otherwise the world is taken to show through all of it.
float shown_through(float alpha, float world_alpha) {
  if (world_alpha < 4.0f) {
    return 1.0f;
  }
  float half_alpha = world_alpha * 0.5f;
  return saturate(1.0f - half_alpha +
                  sqrt(max(half_alpha * half_alpha - world_alpha + alpha, 0.0f)));
}

bool has_2d(float4 layer) { return any(layer != float4(0.0f, 0.0f, 0.0f, 1.0f)); }

// How much of the world shows through the 2D at a pixel, where the alpha doesn't tell.
// 2D mostly stands still while the world moves behind it: how much of the world's
// change came through is how much shows. Where the world didn't change, it's as in the
// last picture. Otherwise the most it can be with the colour there.
float seen_through(float3 full, float3 world, texture2d<float, access::read> surface,
                   texture2d<float, access::read> scene,
                   texture2d<float, access::read> last_scene,
                   texture2d<float, access::read> last_layer, float color_scale, int2 at) {
  float3 most = min((full + 0.01f) / (world + 0.01f), (1.01f - full) / (1.01f - world));
  // A small change can also be the title's finish of the world, such as a glow.
  float3 change = abs(full - world);
  float through = mix(1.0f, saturate(min3(most.r, most.g, most.b)),
                      smoothstep(0.1f, 0.3f, max3(change.r, change.g, change.b)));
  if (is_null_texture(last_layer)) {
    return through;
  }
  float most_through = through;
  float4 last = last_layer.read(uint2(at));
  if (has_2d(last) && all(abs(world * last.a + last.rgb - full) < 0.03f)) {
    through = last.a;
  }
  float product = 0.0f, square = 0.0f, full_square = 0.0f;
  int2 end = int2(scene.get_width(), scene.get_height()) - 1;
  for (int i = 0; i < 9; ++i) {
    uint2 there = uint2(clamp(at + int2(i % 3, i / 3) - 1, 0, end));
    float4 was = last_layer.read(there);
    if (!has_2d(was)) {
      continue;
    }
    float3 last_world = last_scene.read(there).rgb;
    float3 world_change = scene.read(there).rgb - last_world;
    float3 full_change = saturate(surface.read(there).rgb * color_scale) - (last_world * was.a + was.rgb);
    product += dot(world_change, full_change);
    square += dot(world_change, world_change);
    full_square += dot(full_change, full_change);
  }
  constexpr float kSure = 0.02f;
  float found = saturate((product + kSure * through) / (square + kSure));
  // What's left over is a change of the 2D itself, such as of a number.
  float left = full_square + found * (found * square - 2.0f * product);
  return left < 0.04f + 0.25f * square ? found : most_through;
}

// The 2D over the world, for putting it over another: what it added, and how much of
// the world it let through.
kernel void xe_scene_2d(texture2d<float, access::read> surface [[texture(0)]],
                        texture2d<float, access::read> scene [[texture(1)]],
                        texture2d<float, access::write> layer [[texture(2)]],
                        texture2d<float, access::read> last_scene [[texture(3)]],
                        texture2d<float, access::read> last_layer [[texture(4)]],
                        constant SceneConstants& constants [[buffer(0)]],
                        uint2 at [[thread_position_in_grid]]) {
  float4 full = surface.read(at);
  if (!constants.packed_float) {
    full.rgb = saturate(full.rgb * constants.color_scale);
  }
  float3 world = scene.read(at).rgb;
  if (all(abs((constants.packed_float ? pack_7e3(full.rgb) : full.rgb) - world) <
          0.75f / 1023.0f)) {
    layer.write(float4(0.0f, 0.0f, 0.0f, 1.0f), at);
    return;
  }
  float through;
  if (constants.packed_float) {
    world = unpack_7e3(world);
    through = shown_through(full.a, constants.world_alpha);
  } else {
    through = seen_through(full.rgb, world, surface, scene, last_scene, last_layer,
                           constants.color_scale, int2(at));
  }
  layer.write(float4(full.rgb - world * through, through), at);
}

// The 2D at a place in its own texels, with a Catmull-Rom filter that doesn't leave the
// range of the four around the place. False where there's none.
bool sample_2d(texture2d<float> layer, float2 at, thread float4& color) {
  constexpr sampler linear(coord::pixel, address::clamp_to_edge, filter::linear);
  constexpr sampler nearest(coord::pixel, address::clamp_to_edge, filter::nearest);
  float2 center = floor(at - 0.5f) + 0.5f;
  float4 low = INFINITY, high = -INFINITY;
  for (int i = 0; i < 4; ++i) {
    float4 one = layer.sample(nearest, center + float2(i & 1, i >> 1));
    low = min(low, one);
    high = max(high, one);
  }
  if (all(low == float4(0.0f, 0.0f, 0.0f, 1.0f)) && all(high == low)) {
    return false;
  }
  float2 f = at - center;
  float2 w0 = f * (-0.5f + f * (1.0f - 0.5f * f));
  float2 w1 = 1.0f + f * f * (-2.5f + 1.5f * f);
  float2 w2 = f * (0.5f + f * (2.0f - 1.5f * f));
  float2 w3 = f * f * (-0.5f + 0.5f * f);
  float2 places[3] = {center - 1.0f, center + w2 / (w1 + w2), center + 2.0f};
  float2 weights[3] = {w0, w1 + w2, w3};
  color = 0.0f;
  for (int y = 0; y < 3; ++y) {
    for (int x = 0; x < 3; ++x) {
      color += layer.sample(linear, float2(places[x].x, places[y].y)) * weights[x].x * weights[y].y;
    }
  }
  color = clamp(color, low, high);
  return true;
}

float3 with_2d(float3 world, texture2d<float> layer, float2 at, bool packed_float) {
  float4 over;
  if (!sample_2d(layer, at, over)) {
    return world;
  }
  if (packed_float) {
    return pack_7e3(max(unpack_7e3(world) * over.a + over.rgb, 0.0f));
  }
  return max(world * over.a + over.rgb, 0.0f);
}

// The finished picture at the size the world was enlarged to.
kernel void xe_scene_finish(texture2d<float, access::read> world [[texture(0)]],
                            texture2d<float> layer [[texture(1)]],
                            texture2d<float, access::write> picture [[texture(2)]],
                            constant SceneConstants& constants [[buffer(0)]],
                            uint2 at [[thread_position_in_grid]]) {
  float3 color = with_2d(world.read(at).rgb, layer, (float2(at) + 0.5f) / constants.scale,
                         constants.packed_float);
  picture.write(float4(color, 1.0f), at);
}

