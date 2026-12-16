/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_SCENE_INFO_H_
#define XENIA_GPU_SCENE_INFO_H_

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

namespace xe {
namespace gpu {

// Where a title keeps the camera of the world it draws, from its patch file's
// [scene] table. With it, the world can be enlarged over time from its depth
// and camera (MetalFX temporal upscaling). The game patches' authoring tool
// scene_finder.py finds what goes into the table, from a GPU trace.
struct SceneInfo {
  static constexpr uint32_t kNone = UINT32_MAX;

  // A matrix in the vertex shader constants.
  struct Matrix {
    // The first constant.
    uint32_t constant = kNone;
    // Whether the constants are its columns, not its rows: the position is
    // multiplied as the row vector of D3D.
    bool columns = false;

    bool is_set() const { return constant != kNone; }
  };

  // From the world to the screen, 4x4.
  Matrix camera;
  // The other constants it's at in some of the shaders.
  std::array<uint32_t, 7> more_cameras = {kNone, kNone, kNone, kNone,
                                          kNone, kNone, kNone};
  // If it's from each object to the screen instead, what places the object in
  // the world, which is taken out again.
  Matrix place;
  // If it's only the projection instead, what turns the world into the view.
  Matrix view;
  // The near plane, which tells the draws of the world from others.
  float near_plane = 0.0f;
  // The same for what's held in front of the camera, if it's drawn with a
  // projection of its own, or to a part of the depth range of its own (0 = it
  // isn't).
  float held_near_plane = 0.0f;
  // Depth from which on a pixel belongs to it, 1 being the nearest and 0 the
  // furthest whichever way the title has it.
  float held_depth = 0.0f;
  // The matrix placing it in the world. If there's none, it moves with the
  // screen.
  Matrix held_place;
  // How far the camera can move between pictures without being cut to another
  // place (0 = any distance).
  float cut_distance = 0.0f;

  // Sets a field by its name in the [scene] table, true being 1. The camera set
  // again is another constant of it. False if there is none of that name.
  bool Set(std::string_view name, double value);
  // Whether it says enough to find the world with, in matrices that fit in the
  // 256 constants.
  bool is_complete() const;

  // Reads a patch file's [scene] table, given as TOML without its header.
  // None if it doesn't say enough.
  static std::optional<SceneInfo> Read(std::string_view toml);
};

}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_SCENE_INFO_H_
