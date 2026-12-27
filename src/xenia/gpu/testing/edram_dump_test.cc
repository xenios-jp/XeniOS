/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <algorithm>
#include <cstdint>
#include <vector>

#include "third_party/catch/include/catch.hpp"

#include "xenia/gpu/render_target_cache.h"

namespace xe {
namespace gpu {
namespace test {

// The parts of the render target cache that need no backend.
class EdramDumpRenderTargetCache : public RenderTargetCache {
 public:
  using RenderTargetCache::RenderTargetKey;
  using RenderTargetCache::ResolveCopyDumpRectangle;
  using RenderTargetCache::Transfer;
  class TestRenderTarget : public RenderTarget {
   public:
    TestRenderTarget(RenderTargetKey key) : RenderTarget(key) {}
  };
};

using Cache = EdramDumpRenderTargetCache;
using Rectangle = Cache::ResolveCopyDumpRectangle;

// Every tile of the rectangle in dispatch order, as EDRAM tiles from the dump's
// base and as tiles of the render target.
static void CheckRectangle(const Rectangle& rectangle, uint32_t base_tiles,
                           uint32_t pitch_tiles, uint32_t row_length_used,
                           uint32_t edram_tile_count) {
  const Cache::RenderTargetKey key = rectangle.render_target->key();
  CAPTURE(base_tiles, pitch_tiles, row_length_used, edram_tile_count,
          uint32_t(key.base_tiles), uint32_t(key.next_period),
          rectangle.row_first, rectangle.rows, rectangle.row_first_start,
          rectangle.row_last_end);
  std::vector<uint32_t> expected, dumped;
  Rectangle::Dispatch whole[Rectangle::kMaxDispatches];
  const uint32_t whole_count =
      rectangle.GetDispatches(pitch_tiles, row_length_used, whole);
  for (uint32_t i = 0; i < whole_count; ++i) {
    for (uint32_t y = 0; y < whole[i].height_tiles; ++y) {
      for (uint32_t x = 0; x < whole[i].width_tiles; ++x) {
        expected.push_back(whole[i].offset + y * pitch_tiles + x);
      }
    }
  }
  Rectangle::SourceDispatch parts[Rectangle::kMaxSourceDispatches];
  const uint32_t part_count = rectangle.GetSourceDispatches(
      base_tiles, pitch_tiles, row_length_used, edram_tile_count, parts);
  REQUIRE(part_count <= Rectangle::kMaxSourceDispatches);
  bool sources_right = true;
  for (uint32_t i = 0; i < part_count; ++i) {
    REQUIRE(parts[i].width_tiles);
    REQUIRE(parts[i].height_tiles);
    for (uint32_t y = 0; y < parts[i].height_tiles; ++y) {
      for (uint32_t x = 0; x < parts[i].width_tiles; ++x) {
        const uint32_t offset = parts[i].offset + y * pitch_tiles + x;
        dumped.push_back(offset);
        // As the dump shaders address the source.
        const uint32_t source =
            parts[i].source_first_tile + y * pitch_tiles + x - key.base_tiles;
        const uint32_t in_period =
            (base_tiles + offset + edram_tile_count - key.base_tiles) %
            edram_tile_count;
        sources_right &=
            source == in_period + key.next_period * edram_tile_count;
      }
    }
  }
  REQUIRE(sources_right);
  // Nothing twice, nothing left out.
  REQUIRE(dumped == expected);
  // Only the tile at the base splits a dispatch.
  bool crosses = false;
  for (uint32_t i = 0; i < whole_count; ++i) {
    const uint32_t length =
        (whole[i].height_tiles - 1) * pitch_tiles + whole[i].width_tiles;
    for (uint32_t tile = 1; tile < length; ++tile) {
      crosses |= (base_tiles + whole[i].offset + tile) % edram_tile_count ==
                 key.base_tiles;
    }
  }
  if (!crosses) {
    REQUIRE(part_count == whole_count);
  }
}

TEST_CASE("edram_dump_past_the_end", "[edram_dump]") {
  // 1600x1152 in 10 MB: the color copied from tile 1440 goes on in the depth
  // buffer at tile 0.
  Cache::RenderTargetKey key;
  key.pitch_tiles_at_32bpp = 20;
  key.is_depth = 1;
  Cache::TestRenderTarget depth(key);
  const Rectangle rectangle(&depth, 30, 31, 8, 16);
  Rectangle::SourceDispatch parts[Rectangle::kMaxSourceDispatches];
  REQUIRE(rectangle.GetSourceDispatches(1440, 20, 20, xenos::kEdramTileCount,
                                        parts) == 3);
  REQUIRE(parts[0].offset == 608);
  REQUIRE(parts[0].source_first_tile == 0);
  REQUIRE(parts[1].source_first_tile == 12);
  REQUIRE(parts[2].source_first_tile == 592);
  CheckRectangle(rectangle, 1440, 20, 20, xenos::kEdramTileCount);
}

TEST_CASE("edram_dump_every_tile", "[edram_dump]") {
  for (uint32_t edram_tile_count :
       {xenos::kEdramTileCount, xenos::kEdramTileCountMax}) {
    for (uint32_t next_period = 0; next_period < 2; ++next_period) {
      for (uint32_t target_base :
           {0u, 1u, 19u, 20u, 224u, 1440u, edram_tile_count - 1}) {
        Cache::RenderTargetKey key;
        key.base_tiles = target_base;
        key.pitch_tiles_at_32bpp = 20;
        key.next_period = next_period;
        Cache::TestRenderTarget target(key);
        for (uint32_t base : {0u, 7u, 224u, 1440u, edram_tile_count - 608,
                              edram_tile_count - 1}) {
          for (uint32_t row_length_used : {1u, 13u, 20u}) {
            for (uint32_t rows : {1u, 2u, 3u, 36u, 72u}) {
              for (uint32_t start : {0u, row_length_used / 2}) {
                for (uint32_t end :
                     {row_length_used, row_length_used / 2 + 1}) {
                  CheckRectangle(Rectangle(&target, 1, rows, start, end), base,
                                 20, row_length_used, edram_tile_count);
                }
              }
            }
          }
        }
      }
    }
  }
}

TEST_CASE("transfer_rectangles_every_tile", "[edram_dump]") {
  // Each tile of a range is in one rectangle, at its place in the target.
  using Transfer = Cache::Transfer;
  for (uint32_t base : {0, 7, 2000}) {
    for (uint32_t pitch : {1, 2, 5}) {
      Cache::RenderTargetKey key;
      key.base_tiles = base;
      key.pitch_tiles_at_32bpp = pitch;
      key.msaa_samples = xenos::MsaaSamples::k4X;
      for (uint32_t local_start = 0; local_start < 60; ++local_start) {
        for (uint32_t length = 1; length <= 3 * pitch + 1; ++length) {
          const uint32_t start = (base + local_start) % xenos::kEdramTileCount;
          if (start + length > xenos::kEdramTileCount) {
            continue;
          }
          CAPTURE(base, pitch, local_start, length);
          Transfer::Rectangle parts[Transfer::kMaxRectanglesWithoutCutout];
          const uint32_t count = Transfer::GetRangeRectangles(
              start, start + length, key, xenos::kEdramTileCount, parts);
          std::vector<uint32_t> tiles(local_start + length), expected = tiles;
          std::fill(expected.begin() + local_start, expected.end(), 1);
          for (uint32_t i = 0; i < count; ++i) {
            for (uint32_t y = 0; y < parts[i].height_pixels; y += 8) {
              for (uint32_t x = 0; x < parts[i].width_pixels; x += 40) {
                const uint32_t tile = (parts[i].y_pixels + y) / 8 * pitch +
                                      (parts[i].x_pixels + x) / 40;
                REQUIRE(tile < tiles.size());
                ++tiles[tile];
              }
            }
          }
          REQUIRE(tiles == expected);
        }
      }
    }
  }
}

TEST_CASE("edram_dump_strip_merged", "[edram_dump]") {
  // The bands of a strip-merged render target are past the EDRAM size.
  Cache::RenderTargetKey key;
  key.pitch_tiles_at_32bpp = 16;
  key.strip_merged = 1;
  Cache::TestRenderTarget target(key);
  Rectangle::SourceDispatch parts[Rectangle::kMaxSourceDispatches];
  for (uint32_t row_first : {0u, 130u}) {
    REQUIRE(Rectangle(&target, row_first, 180 - row_first, 0, 16)
                .GetSourceDispatches(0, 16, 16, xenos::kEdramTileCount,
                                     parts) == 1);
    REQUIRE(parts[0].source_first_tile == row_first * 16);
    REQUIRE(parts[0].height_tiles == 180 - row_first);
  }
}

}  // namespace test
}  // namespace gpu
}  // namespace xe
