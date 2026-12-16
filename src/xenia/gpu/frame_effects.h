/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_GPU_FRAME_EFFECTS_H_
#define XENIA_GPU_FRAME_EFFECTS_H_

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace xe {
namespace gpu {

// Drawing steps a title's patch file adds to its frame: what the title itself
// draws is in [[picture]], each set of steps in an [[effect]], which a
// [[patch]] turns on by name.
struct FrameEffects {
  // A copy the title makes of what it has drawn. They're listed in the order it
  // makes them in, and the first is of the depth of the world.
  struct Picture {
    static constexpr uint32_t kDepth = 4;
    std::string name;
    // A color target, or kDepth.
    uint32_t source = 0;
    // Whether the title makes no other copy between the one before and this.
    bool follows = false;
    // It's this many times smaller than the first.
    uint32_t divisor = 1;
  };
  // Made by the steps.
  struct Texture {
    std::string name;
    std::string format;
    // Of the picture's size.
    float scale = 1.0f;
    // A cube of this many texels a side instead, of 6 faces (texturecube).
    uint32_t cube = 0;
  };
  // In the title's draws with one of these pixel shaders, its texture fetch
  // `fetch` reads `texture` instead, in frames in which a step has written it.
  // The steps can read the title's own as `title`, as the last such draw had
  // it.
  struct Replace {
    std::vector<uint64_t> shaders;
    uint32_t fetch = 0;
    std::string texture;
    std::string title;
  };
  struct Step {
    // When a step is done, of the copy to its picture.
    enum class When {
      kBefore,
      kAfter,
    };
    std::string picture;
    When when = When::kAfter;
    std::string function;
    // Pictures, textures, or the title's targets as they are: "color0",
    // "color1".
    std::vector<std::string> reads;
    // Textures.
    std::vector<std::string> writes;
    // Runs in groups of this many threads, or one thread per texel of the first
    // texture written if 0.
    uint32_t group = 0;
    // A fragment function over the title's targets instead of a kernel.
    bool is_draw = false;
    // Of an effect that makes the HDR picture: done only while the screen
    // shows one.
    bool is_hdr = false;
    // Of an effect that has the title's draws read its textures (Replace):
    // done only while there are such draws, in this frame or the last.
    std::vector<uint32_t> replaces;
  };

  // Constants of the title's shaders the steps use, as they are when a step is
  // encoded: those of the pixel shaders come after the 256 of the vertex ones.
  static constexpr size_t kMaxConstants = 16;

  std::vector<Picture> pictures;
  std::vector<uint32_t> constants;
  std::vector<Texture> textures;
  std::vector<Step> steps;
  std::vector<Replace> replaces;
  std::string source;
  // The texture of the effect `hdr` names: for each pixel of the finished
  // picture, how much brighter the screen shows it than white, if it can
  // (MetalPresenter::SetGuestOutputHdr has the format). Empty for none.
  std::string hdr;

  bool empty() const { return steps.empty(); }

  // Reads a patch file: the pictures, and the effects `wanted` accepts (all if
  // null). A description that can't be used is logged, and left out.
  static FrameEffects Read(std::string_view toml,
                           const std::vector<std::string>* wanted);
};

}  // namespace gpu
}  // namespace xe

#endif  // XENIA_GPU_FRAME_EFFECTS_H_
