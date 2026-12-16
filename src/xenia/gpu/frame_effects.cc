/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/gpu/frame_effects.h"

#include <algorithm>
#include <cstdlib>

#include "third_party/fmt/include/fmt/format.h"
#include "third_party/tomlplusplus/include/toml++/toml.hpp"
#include "xenia/base/cvar.h"
#include "xenia/base/logging.h"

namespace xe {
namespace gpu {

namespace {

std::vector<std::string> ReadNames(const toml::table& table,
                                   std::string_view key) {
  std::vector<std::string> names;
  if (const auto* const array = table.get_as<toml::array>(key)) {
    for (const toml::node& node : *array) {
      names.push_back(node.value<std::string>().value_or(""));
    }
  } else if (const auto name = table[key].value<std::string>()) {
    names.push_back(*name);
  }
  return names;
}

}  // namespace

FrameEffects FrameEffects::Read(std::string_view text,
                                const std::vector<std::string>* wanted) {
  FrameEffects effects;
  toml::table file;
  try {
    file = toml::parse(text);
  } catch (const toml::parse_error& error) {
    XELOGE("Effects: {} at line {}", error.description(),
           uint32_t(error.source().begin.line));
    return effects;
  }
  const toml::array* const pictures = file.get_as<toml::array>("picture");
  const toml::array* const entries = file.get_as<toml::array>("effect");
  if (!pictures || !entries) {
    return effects;
  }
  for (const toml::node& node : *pictures) {
    if (!node.is_table()) {
      continue;
    }
    const toml::table& table = *node.as_table();
    Picture& picture = effects.pictures.emplace_back();
    picture.name = table["name"].value_or(std::string());
    picture.follows = table["follows"].value_or(false);
    picture.divisor =
        std::clamp(uint32_t(table["divisor"].value_or(int64_t(1))), 1u, 16u);
    const std::string from = table["from"].value_or(std::string());
    if (from == "depth") {
      picture.source = Picture::kDepth;
    } else if (from.size() == 6 && from.starts_with("color") &&
               from[5] >= '0' && from[5] <= '3') {
      picture.source = uint32_t(from[5] - '0');
    } else {
      XELOGE("Effects: picture {} is from \"{}\"", picture.name, from);
      return {};
    }
  }
  for (const toml::node& node : *entries) {
    if (!node.is_table()) {
      continue;
    }
    const toml::table& table = *node.as_table();
    const std::string name = table["name"].value_or(std::string());
    if (wanted && std::ranges::find(*wanted, name) == wanted->end()) {
      continue;
    }
    if (const toml::table* const values = table["values"].as_table()) {
      for (const auto& [key, value] : *values) {
        if (const auto number = value.value<double>()) {
          effects.source += fmt::format("constant float {} = {:e};\n",
                                        std::string_view(key.str()), *number);
        }
      }
    }
    for (const uint32_t stage : {0u, 1u}) {
      const toml::table* const constants =
          table[stage ? "pixel_constants" : "vertex_constants"].as_table();
      if (!constants) {
        continue;
      }
      for (const auto& [key, value] : *constants) {
        const int64_t index = value.value<int64_t>().value_or(-1);
        if (index < 0 || index > 255 ||
            effects.constants.size() >= kMaxConstants) {
          XELOGE("Effects: there can't be a constant {} in {}",
                 std::string_view(key.str()), name);
          return {};
        }
        effects.source +=
            fmt::format("#define {} (frame.constants[{}])\n",
                        std::string_view(key.str()), effects.constants.size());
        effects.constants.push_back(stage * 256 + uint32_t(index));
      }
    }
    effects.source += table["source"].value_or(std::string()) + "\n";
    if (const toml::array* const textures =
            table.get_as<toml::array>("texture")) {
      for (const toml::node& texture_node : *textures) {
        const toml::table& fields = *texture_node.as_table();
        Texture& texture = effects.textures.emplace_back();
        texture.name = fields["name"].value_or(std::string());
        texture.format = fields["format"].value_or(std::string());
        texture.scale = fields["scale"].value_or(1.0f);
        texture.cube = uint32_t(fields["cube"].value_or(int64_t(0)));
      }
    }
    const size_t first_replace = effects.replaces.size();
    if (const toml::array* const replaces =
            table.get_as<toml::array>("replace")) {
      for (const toml::node& replace_node : *replaces) {
        const toml::table& fields = *replace_node.as_table();
        Replace& replace = effects.replaces.emplace_back();
        for (const std::string& shader : ReadNames(fields, "shaders")) {
          replace.shaders.push_back(std::strtoull(shader.c_str(), nullptr, 16));
        }
        replace.fetch = uint32_t(fields["fetch"].value_or(int64_t(0)));
        replace.texture = fields["texture"].value_or(std::string());
        replace.title = fields["title"].value_or(std::string());
        if (replace.shaders.empty() || replace.fetch > 31 ||
            std::ranges::find(effects.textures, replace.texture,
                              &Texture::name) == effects.textures.end()) {
          XELOGE("Effects: {} replaces \"{}\" in no draw or with no texture",
                 name, replace.texture);
          return {};
        }
      }
    }
    const std::string hdr = table["hdr"].value_or(std::string());
    if (!hdr.empty()) {
      if (!effects.hdr.empty()) {
        XELOGE("Effects: {} makes a second HDR picture", name);
        return {};
      }
      effects.hdr = hdr;
    }
    if (const toml::array* const steps = table.get_as<toml::array>("step")) {
      for (const toml::node& step_node : *steps) {
        const toml::table& fields = *step_node.as_table();
        Step& step = effects.steps.emplace_back();
        step.is_hdr = !hdr.empty();
        for (size_t i = first_replace; i < effects.replaces.size(); ++i) {
          step.replaces.push_back(uint32_t(i));
        }
        step.function = fields["run"].value_or(std::string());
        step.is_draw = fields["draw"].value_or(false);
        step.group = uint32_t(fields["group"].value_or(int64_t(0)));
        step.reads = ReadNames(fields, "read");
        step.writes = ReadNames(fields, "write");
        const std::string at = fields["at"].value_or(std::string());
        const size_t space = at.find(' ');
        using When = FrameEffects::Step::When;
        step.when = at.starts_with("before ") ? When::kBefore : When::kAfter;
        if (space != std::string::npos) {
          step.picture = at.substr(space + 1);
        }
        if (std::ranges::find(effects.pictures, step.picture, &Picture::name) ==
                effects.pictures.end() ||
            (step.when == When::kAfter && !at.starts_with("after "))) {
          XELOGE("Effects: step {} is at \"{}\"", step.function, at);
          return {};
        }
      }
    }
  }
  return effects;
}

}  // namespace gpu
}  // namespace xe
