/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// What metal_scene_upscaler.mm prepares the pictures for MetalFX with.

#include <metal_stdlib>
using namespace metal;

struct MotionConstants {
  float4x4 world_to_last;
  float4x4 held_to_last;
  float2 jitter;
  float2 last_jitter;
  float held_depth;
  uint frame;
};

constexpr sampler linear(coord::pixel, address::clamp_to_edge, filter::linear);

// Where what's at a place with a depth was in the last picture, by the camera.
float2 in_last(constant MotionConstants& constants, float2 at, float depth) {
  float4 last = (depth >= constants.held_depth ? constants.held_to_last
                                               : constants.world_to_last) *
                float4(at, depth, 1.0f);
  return last.xy / last.w;
}

float difference(float3 a, float3 b, float most) {
  float3 off = abs(a - b);
  return min(off.x + off.y + off.z, most);
}

// The picture without the jitter and a little softer, to compare two of them.
kernel void xe_upscale_soften(texture2d<float> scene [[texture(0)]],
                              texture2d<float, access::write> soft [[texture(1)]],
                              constant MotionConstants& constants [[buffer(0)]],
                              uint2 at [[thread_position_in_grid]]) {
  float2 place = float2(at) + 0.5f + constants.jitter;
  float3 sum = 0.0f;
  for (int i = 0; i < 4; ++i) {
    sum += scene.sample(linear, place + (float2(i & 1, i >> 1) - 0.5f) * 1.2f).rgb;
  }
  soft.write(float4(sum * 0.25f, 1.0f), at);
}

// Looked at in each block.
constant int kSamples = 25;

// Whether the block was this far from where it is now, as well as any looked at.
void look(thread const float3* colors, thread const float2* places, texture2d<float> last,
          float2 off, thread float& least, thread float2& best) {
  float cost = 0.0005f * length(off);
  for (int i = 0; i < kSamples && cost < least; ++i) {
    cost += difference(colors[i], last.sample(linear, places[i] + off).rgb, 0.4f) / kSamples;
  }
  if (cost < least) {
    least = cost;
    best = off;
  }
}

// What moves by itself, which the camera doesn't tell: for each block, how much
// further from where the camera says it was it's found in the last picture (xy).
// Sampling the same still thing at other points because of the jitter also looks
// like movement, but in another direction each time, so only what has kept its
// direction for a while counts: zw is the mean of the directions found. One block
// of four looks everywhere, the others where what's around them was found.
kernel void xe_upscale_find(texture2d<float, access::read> depths [[texture(0)]],
                            texture2d<float, access::read> now [[texture(1)]],
                            texture2d<float> last [[texture(2)]],
                            texture2d<float, access::read> before [[texture(3)]],
                            texture2d<float, access::write> found [[texture(4)]],
                            constant MotionConstants& constants [[buffer(0)]],
                            uint2 block [[thread_position_in_grid]]) {
  float3 colors[kSamples];
  float2 places[kSamples];
  int2 end = int2(now.get_width(), now.get_height()) - 1;
  float still = 0.0f;
  for (int i = 0; i < kSamples; ++i) {
    int2 in_block = int2(i % 5, i / 5);
    uint2 at = uint2(clamp(int2(block) * 8 + in_block * 2 + (in_block.yx & 1) - 1, 0, end));
    colors[i] = now.read(at).rgb;
    places[i] = in_last(constants, float2(at) + 0.5f, depths.read(at).r);
    still += difference(colors[i], last.sample(linear, places[i]).rgb, 0.4f);
  }
  still /= kSamples;
  if (still < 0.02f) {
    found.write(float4(0.0f, 0.0f, before.read(block).zw * 0.8f), block);
    return;
  }

  float2 best = 0.0f;
  float least = still;
  int2 last_block = int2(before.get_width(), before.get_height()) - 1;
  float2 way = 0.0f;
  for (int y = -1; y <= 1; ++y) {
    for (int x = -1; x <= 1; ++x) {
      float4 beside = before.read(uint2(clamp(int2(block) + int2(x, y), 0, last_block)));
      look(colors, places, last, beside.xy, least, best);
      way += beside.zw * float((2 - abs(x)) * (2 - abs(y))) / 16.0f;
    }
  }
  if (least > still * 0.5f && ((block.x & 1) | (block.y & 1) << 1) == (constants.frame & 3)) {
    for (int y = -4; y <= 4; ++y) {
      for (int x = -4; x <= 4; ++x) {
        look(colors, places, last, float2(x, y) * 2.0f, least, best);
      }
    }
  }
  for (float size = 1.0f; size >= 0.25f; size *= 0.5f) {
    float2 from = best;
    look(colors, places, last, from + float2(size, 0.0f), least, best);
    look(colors, places, last, from - float2(size, 0.0f), least, best);
    look(colors, places, last, from + float2(0.0f, size), least, best);
    look(colors, places, last, from - float2(0.0f, size), least, best);
  }
  bool moved = least < still * 0.65f && length(best) > 0.5f;
  float2 direction = moved ? normalize(best) : 0.0f;
  way = mix(way, direction, 0.2f);
  found.write(float4(moved && dot(way, direction) > 0.35f ? best : 0.0f, way), block);
}

// How far what's at each pixel has to go back to where it was in the last picture, and
// whether it looked different there. Where it did, such as under a menu that opens, the
// scaler would go on showing what it has from before for a second or more.
kernel void xe_upscale_motion(texture2d<float, access::read> depths [[texture(0)]],
                              texture2d<float, access::read> scene [[texture(1)]],
                              texture2d<float> last_scene [[texture(2)]],
                              texture2d<float, access::read> found [[texture(3)]],
                              texture2d<float, access::write> motion [[texture(4)]],
                              texture2d<float, access::read> now [[texture(5)]],
                              texture2d<float> last [[texture(6)]],
                              texture2d<float, access::write> changed [[texture(7)]],
                              constant MotionConstants& constants [[buffer(0)]],
                              uint2 at [[thread_position_in_grid]]) {
  float2 from = float2(at) + 0.5f - constants.jitter;
  float2 to = in_last(constants, from, depths.read(at).r);

  // With the camera, or with one of the blocks around, whichever looks the most
  // like it.
  float2 offs[5];
  int count = 1;
  offs[0] = 0.0f;
  int2 corner = int2(floor((float2(at) + 0.5f) * 0.125f - 0.5f));
  int2 last_block = int2(found.get_width(), found.get_height()) - 1;
  for (int i = 0; i < 4; ++i) {
    float2 off = found.read(uint2(clamp(corner + int2(i & 1, i >> 1), 0, last_block))).xy;
    if (any(off != 0.0f)) {
      offs[count++] = off;
    }
  }
  if (count > 1) {
    int2 end = int2(scene.get_width(), scene.get_height()) - 1;
    float3 colors[9];
    for (int i = 0; i < 9; ++i) {
      colors[i] = scene.read(uint2(clamp(int2(at) + int2(i % 3, i / 3) - 1, 0, end))).rgb;
    }
    float least = INFINITY;
    float2 best = 0.0f;
    for (int j = 0; j < count; ++j) {
      float cost = j ? 0.02f : 0.0f;
      for (int i = 0; i < 9 && cost < least; ++i) {
        cost += difference(colors[i],
                           last_scene.sample(linear, to + constants.last_jitter + offs[j] +
                                                         float2(i % 3, i / 3) - 1.0f).rgb,
                           0.5f);
      }
      if (cost < least) {
        least = cost;
        best = offs[j];
      }
    }
    to += best;
  }
  motion.write(float4(to - from, 0.0f, 0.0f), at);

  float3 low = INFINITY, high = -INFINITY;
  int2 end = int2(now.get_width(), now.get_height()) - 1;
  for (int i = 0; i < 9; ++i) {
    float3 near = now.read(uint2(clamp(int2(at) + int2(i % 3, i / 3) - 1, 0, end))).rgb;
    low = min(low, near);
    high = max(high, near);
  }
  float3 was = last.sample(linear, to).rgb;
  float3 off = max(max(was - high, low - was), 0.0f);
  changed.write(float4(smoothstep(0.03f, 0.1f, max3(off.r, off.g, off.b))), at);
}
