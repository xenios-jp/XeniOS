/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/app/title_update_db.h"

#include <charconv>
#include <optional>
#include <string_view>

#include "rapidjson/document.h"

#include "xenia/base/embedded_bundle.h"
#include "xenia/base/logging.h"

#include "embedded_bundle_title_update_db.h"

namespace xe {
namespace app {

namespace {

using UpdateIndex = std::unordered_map<uint32_t, KnownTitleUpdates>;

std::optional<uint32_t> ParseHex32(std::string_view hex) {
  uint32_t value = 0;
  const auto result =
      std::from_chars(hex.data(), hex.data() + hex.size(), value, 16);
  if (hex.size() != 8 || result.ec != std::errc() ||
      result.ptr != hex.data() + hex.size()) {
    return std::nullopt;
  }
  return value;
}

// "a.b.c.d" in xex2_version's bit layout.
std::optional<uint32_t> ParseVersion(std::string_view text) {
  constexpr uint32_t kLimits[] = {0xF, 0xF, 0xFFFF, 0xFF};
  constexpr uint32_t kShifts[] = {28, 24, 8, 0};
  uint32_t version = 0;
  const char* p = text.data();
  const char* end = text.data() + text.size();
  for (int i = 0; i < 4; ++i) {
    if (i && (p == end || *p++ != '.')) {
      return std::nullopt;
    }
    uint32_t part = 0;
    const auto result = std::from_chars(p, end, part);
    if (result.ec != std::errc() || part > kLimits[i]) {
      return std::nullopt;
    }
    version |= part << kShifts[i];
    p = result.ptr;
  }
  if (p != end) {
    return std::nullopt;
  }
  return version;
}

std::optional<KnownTitleUpdate> ParseUpdate(const rapidjson::Value& entry) {
  if (!entry.IsObject()) {
    return std::nullopt;
  }
  auto base_version = entry.FindMember("base_version");
  if (base_version == entry.MemberEnd() || !base_version->value.IsString()) {
    return std::nullopt;
  }
  KnownTitleUpdate update;
  const auto version = ParseVersion(std::string_view(
      base_version->value.GetString(), base_version->value.GetStringLength()));
  if (!version) {
    return std::nullopt;
  }
  update.base_version = *version;
  auto tu = entry.FindMember("tu");
  if (tu != entry.MemberEnd() && tu->value.IsUint()) {
    update.tu = tu->value.GetUint();
  }
  return update;
}

const UpdateIndex& GetUpdateIndex() {
  static const UpdateIndex index = []() {
    UpdateIndex idx;
    xe::EmbeddedBundle bundle(xe::embedded_bundle_title_update_db::kBundleData,
                              xe::embedded_bundle_title_update_db::kBundleSize);
    if (!bundle.ok()) {
      XELOGE("TitleUpdateDb: bundle decompress failed");
      return idx;
    }
    bundle.ForEach([&](std::string_view name, std::string_view data) {
      if (name != "title_updates.json") {
        return;
      }
      rapidjson::Document doc;
      doc.Parse(data.data(), data.size());
      if (doc.HasParseError() || !doc.IsObject()) {
        XELOGE("TitleUpdateDb: {} parse failed", name);
        return;
      }
      for (const auto& title : doc.GetObject()) {
        const auto title_id = ParseHex32(std::string_view(
            title.name.GetString(), title.name.GetStringLength()));
        if (!title_id || !title.value.IsObject()) {
          continue;
        }
        for (const auto& media : title.value.GetObject()) {
          const auto media_id = ParseHex32(std::string_view(
              media.name.GetString(), media.name.GetStringLength()));
          if (!media_id || !media.value.IsArray()) {
            continue;
          }
          for (const auto& entry : media.value.GetArray()) {
            if (auto update = ParseUpdate(entry)) {
              idx[*title_id][*media_id].push_back(std::move(*update));
            }
          }
        }
      }
    });
    return idx;
  }();
  return index;
}

}  // namespace

const KnownTitleUpdates& GetKnownTitleUpdates(uint32_t title_id) {
  static const KnownTitleUpdates none;
  const auto& index = GetUpdateIndex();
  const auto it = index.find(title_id);
  return it == index.end() ? none : it->second;
}

}  // namespace app
}  // namespace xe
