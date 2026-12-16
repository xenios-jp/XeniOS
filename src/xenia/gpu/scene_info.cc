/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/scene_info.h"

#include <algorithm>
#include <string>

#include "third_party/tomlplusplus/include/toml++/toml.hpp"
#include "xenia/base/cvar.h"
#include "xenia/base/logging.h"

namespace xe {
namespace gpu {

bool SceneInfo::Set(std::string_view name, double value) {
  if (name == "camera" && camera.is_set()) {
    for (uint32_t& constant : more_cameras) {
      if (constant == kNone) {
        constant = uint32_t(std::max(value, 0.0));
        return true;
      }
    }
    return false;
  }
  if (name == "near" && near_plane > 0.0f) {
    // Only the first is followed.
    return true;
  }
  const struct {
    std::string_view name;
    Matrix& matrix;
  } kMatrices[] = {{"camera", camera},
                   {"place", place},
                   {"view", view},
                   {"held_place", held_place}};
  for (const auto& entry : kMatrices) {
    if (name == entry.name) {
      entry.matrix.constant = value >= 0.0 ? uint32_t(value) : kNone;
      return true;
    }
    if (name.size() == entry.name.size() + 8 &&
        name.substr(0, entry.name.size()) == entry.name &&
        name.substr(entry.name.size()) == "_columns") {
      entry.matrix.columns = value != 0.0;
      return true;
    }
  }
  const struct {
    std::string_view name;
    float& value;
  } kValues[] = {{"near", near_plane},
                 {"held_near", held_near_plane},
                 {"held_depth", held_depth},
                 {"cut_distance", cut_distance}};
  for (const auto& entry : kValues) {
    if (name == entry.name) {
      entry.value = float(value);
      return true;
    }
  }
  return false;
}

bool SceneInfo::is_complete() const {
  for (const Matrix& matrix : {camera, place, view, held_place}) {
    if (matrix.is_set() && matrix.constant > 252) {
      return false;
    }
  }
  return camera.is_set() && near_plane > 0.0f;
}

std::optional<SceneInfo> SceneInfo::Read(std::string_view toml) {
  if (toml.empty()) {
    return std::nullopt;
  }
  toml::table table;
  try {
    table = toml::parse(toml);
  } catch (const toml::parse_error& error) {
    XELOGE("[scene]: {}", error.description());
    return std::nullopt;
  }
  SceneInfo info;
  const auto set = [&info](std::string_view name, const toml::node& node) {
    const auto number = node.value<double>();
    const auto flag = node.value<bool>();
    if ((number || flag) && !info.Set(name, number ? *number : double(*flag))) {
      XELOGW("[scene] has no field {}", name);
    }
  };
  for (const auto& [key, node] : table) {
    if (const toml::array* const array = node.as_array()) {
      for (const toml::node& element : *array) {
        set(key.str(), element);
      }
    } else {
      set(key.str(), node);
    }
  }
  return info.is_complete() ? std::optional(info) : std::nullopt;
}

}  // namespace gpu
}  // namespace xe
