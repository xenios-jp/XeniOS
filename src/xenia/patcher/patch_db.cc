/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */
#include "xenia/patcher/patch_db.h"

#include <algorithm>
#include <bit>
#include <cctype>
#include <fstream>
#include <map>
#include <memory>
#include <regex>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include "xenia/base/cvar.h"
#include "xenia/base/embedded_bundle.h"
#include "xenia/base/filesystem.h"
#include "xenia/base/logging.h"
#include "xenia/base/platform.h"
#include "xenia/base/xxhash.h"
#include "xenia/patcher/patch_code.h"

#include "embedded_bundle_patches.h"

DEFINE_path(patches_dir, "",
            "Folder of loose patch files, used instead of the storage "
            "folder's patches folder when set. Its files are used as written, "
            "in place of the app's own file of the same name.",
            "General");

DEFINE_bool(apply_patches, true, "Enables custom patching functionality",
            "General");

namespace xe {
namespace patcher {

namespace {

// A game's patches are one file in a folder of its own,
// <game>/<game>.patch.toml, with the code it links.
constexpr std::string_view kPatchSuffix = ".patch.toml";

// A name that stays inside the folder it's in on every platform: letters,
// digits, '_', '-' and '.', not starting with a dot, and not a Windows device.
bool IsPlainFileName(std::string_view name) {
  if (name.empty() || name.front() == '.' ||
      !std::ranges::all_of(name, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
               (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
      })) {
    return false;
  }
  std::string stem(name.substr(0, name.find('.')));
  std::ranges::transform(stem, stem.begin(),
                         [](char c) { return char(std::toupper(c)); });
  constexpr std::string_view kDevices[] = {"CON", "PRN", "AUX", "NUL"};
  if (std::ranges::find(kDevices, stem) != std::end(kDevices)) {
    return false;
  }
  return !(stem.size() == 4 &&
           (stem.starts_with("COM") || stem.starts_with("LPT")) &&
           stem[3] >= '0' && stem[3] <= '9');
}

// The game folder |name| is in ("halo_3" for "halo_3/halo_3.patch.toml"), or
// empty for a file at the top of the patches folder.
std::string_view GameFolderOf(std::string_view name) {
  const size_t slash = name.find('/');
  return slash == std::string_view::npos ? std::string_view()
                                         : name.substr(0, slash);
}

// A game's file: *.patch.toml in a game folder, such as
// "halo_3/halo_3.patch.toml", or at the top of the patches folder, such as one
// of Canary's "<title id> - <title>.patch.toml".
bool IsGamePatchFile(std::string_view name) {
  const std::string_view folder = GameFolderOf(name);
  const std::string_view file =
      folder.empty() ? name : name.substr(folder.size() + 1);
  return (folder.empty() || IsPlainFileName(folder)) &&
         file.find('/') == std::string_view::npos &&
         file.size() > kPatchSuffix.size() && file.ends_with(kPatchSuffix);
}

// Hands every readable game patch file in dir and in its game folders to
// visit as (filename, contents), the filename relative to dir
// ("halo_3/halo_3.patch.toml").
template <typename Fn>
void ForEachPatchFileInDir(const std::filesystem::path& dir, Fn&& visit,
                           std::string_view folder = {}) {
  if (!std::filesystem::exists(dir) || !std::filesystem::is_directory(dir)) {
    return;
  }
  for (const auto& fi : xe::filesystem::ListFiles(dir)) {
    std::string name = xe::path_to_utf8(fi.name);
    std::filesystem::path path = fi.path / fi.name;
    if (fi.type == xe::filesystem::FileInfo::Type::kDirectory) {
      // A game folder: one a file in it may be in.
      if (folder.empty() &&
          IsGamePatchFile(fmt::format("{}/{}{}", name, name, kPatchSuffix))) {
        ForEachPatchFileInDir(path, visit, name);
      }
      continue;
    }
    if (!folder.empty()) {
      name = fmt::format("{}/{}", folder, name);
    }
    if (!IsGamePatchFile(name)) {
      continue;
    }
    std::string contents = xe::filesystem::ReadAllText(path);
    if (contents.empty()) {
      continue;
    }
    visit(std::move(name), std::move(contents));
  }
}

}  // namespace

PatchDB::PatchDB(std::filesystem::path patches_dir)
    : patches_dir_(std::move(patches_dir)) {}

PatchDB::~PatchDB() {}

namespace {
std::optional<std::array<uint8_t, 32>> ParseSha256(std::string_view text) {
  std::vector<uint8_t> bytes, mask;
  if (text.size() != 64 || !ParseExpectBytes(text, bytes, mask) ||
      std::ranges::find(mask, 0) != mask.end()) {
    return std::nullopt;
  }
  std::array<uint8_t, 32> out;
  std::ranges::copy(bytes, out.begin());
  return out;
}

// The file's Picture setting (below).
void ReadPicture(const toml::table* table, PatchFileEntry& file);
}  // namespace

// A [code] block's file, as the repository's tools write it beside the patch
// file: from the game folder in |patches_dir_|, else in the bundled patches.
// Its size, its symbols and the entries that fill it, each inside it.
bool PatchDB::ReadCode(std::string_view filename, const std::string& file,
                       const std::string& name, PatchCode& code) const {
  const std::string_view folder =
      IsGamePatchFile(filename) ? GameFolderOf(filename) : "";
  if (folder.empty() || !IsPlainFileName(file)) {
    return false;
  }
  std::string text;
  if (std::ifstream in{patches_dir_ / xe::to_path(folder) / xe::to_path(file),
                       std::ios::binary};
      !patches_dir_.empty() && in) {
    text.assign(std::istreambuf_iterator<char>(in), {});
  }
  if (text.empty()) {
    text = ReadBundledPatchFile(fmt::format("{}/{}", folder, file));
  }
  toml::table table;
  try {
    table = toml::parse(text);
  } catch (const toml::parse_error&) {
    return false;
  }
  const int64_t size = table["size"].value_or(int64_t(0));
  bool good = size > 0 && size <= kMaxCodeSize;
  code.size = uint32_t(size);
  if (const toml::table* symbols = table["symbols"].as_table()) {
    for (auto&& [symbol, offset] : *symbols) {
      const int64_t at = offset.value_or(int64_t(-1));
      good &= at >= 0 && at < size;
      code.symbols[std::string(symbol.str())] = uint32_t(at);
    }
  }
  for (const auto& type : patch_data_types_size_) {
    good = good && ReadPatchData(code.entries, type, &table);
  }
  for (const PatchDataEntry& entry : code.entries) {
    good &= entry.symbol == name || entry.symbol.starts_with(name + "+");
  }
  return good;
}

PatchFileEntry PatchDB::ReadPatchFromString(
    const std::string& filename, std::string_view toml_content) const {
  PatchFileEntry patch_file;
  // A file that can't be used belongs to no title.
  const auto invalid = [&patch_file]() {
    patch_file.title_id = -1;
    patch_file.title_ids.clear();
    return patch_file;
  };
  toml::parse_result patch_toml_fields;

  try {
    patch_toml_fields = toml::parse(toml_content);
  } catch (...) {
    XELOGE("PatchDB: Cannot parse patch file: {}", filename);
    return invalid();
  }

  auto title_name = patch_toml_fields.get_as<std::string>("title_name");
  auto title_id = patch_toml_fields.get_as<std::string>("title_id");
  const auto* title_ids_node =
      patch_toml_fields.get_as<toml::array>("title_ids");
  auto hashes_node = patch_toml_fields.get("hash");
  const toml::table* builds_node =
      patch_toml_fields.get_as<toml::table>("builds");

  const toml::table* symbols = patch_toml_fields.get_as<toml::table>("symbols");
  // A file that finds its places by pattern needs no module hash.
  if (!title_name || (!title_id && !title_ids_node) ||
      (!hashes_node && !symbols && !builds_node)) {
    XELOGE("PatchDB: Cannot load patch file: {}", filename);
    return invalid();
  }

  if (title_id) {
    patch_file.title_ids.push_back(strtoul(title_id->get().c_str(), NULL, 16));
  }
  if (title_ids_node) {
    for (const toml::node& node : *title_ids_node) {
      if (auto text = node.value<std::string>()) {
        const uint32_t id = strtoul(text->c_str(), NULL, 16);
        if (std::ranges::find(patch_file.title_ids, id) ==
            patch_file.title_ids.end()) {
          patch_file.title_ids.push_back(id);
        }
      }
    }
  }
  if (patch_file.title_ids.empty()) {
    XELOGE("PatchDB: No title id in patch file: {}", filename);
    return invalid();
  }
  patch_file.title_id = patch_file.title_ids.front();
  patch_file.title_name = title_name->get();
  if (hashes_node) {
    ReadHashes(patch_file, hashes_node);
  }
  if (builds_node) {
    for (const auto& [name, node] : *builds_node) {
      const toml::table* build = node.as_table();
      if (!build) {
        continue;
      }
      PatchFileEntry holder;
      if (const toml::node* hash = build->get("hash")) {
        ReadHashes(holder, hash);
      }
      if (const toml::node* more = build->get("hashes")) {
        ReadHashes(holder, more);
      }
      if (holder.hashes.empty()) {
        XELOGW("PatchDB: build {} of {} has no hash", name.str(), filename);
      }
      for (uint64_t hash : holder.hashes) {
        patch_file.hashes.push_back(hash);
      }
      if (const auto module = build->get_as<std::string>("module")) {
        // These names are also used to look up files in a game folder.
        std::string path = module->get();
        std::ranges::replace(path, '\\', '/');
        std::string_view rest(path);
        for (;;) {
          const size_t slash = rest.find('/');
          if (!IsPlainFileName(rest.substr(0, slash))) {
            XELOGW("PatchDB: invalid module path in {}", filename);
            return invalid();
          }
          if (slash == std::string_view::npos) {
            break;
          }
          rest.remove_prefix(slash + 1);
        }
        patch_file.build_modules[std::string(name.str())] = std::move(path);
      }
      patch_file.builds[std::string(name.str())] = std::move(holder.hashes);
    }
  }
  if (symbols && !ReadSymbols(patch_file, *symbols)) {
    XELOGE("PatchDB: Bad [symbols] in {}", filename);
    return invalid();
  }
  if (auto code = patch_toml_fields.get_as<toml::table>("code")) {
    for (auto&& [name, node] : *code) {
      // Not read: the patches that use it are refused as they apply.
      const auto file = node.as_table()
                            ? (*node.as_table())["file"].value<std::string>()
                            : std::nullopt;
      PatchCode& block = patch_file.code[std::string(name.str())];
      if (!file || !ReadCode(filename, *file, std::string(name.str()), block)) {
        XELOGE("PatchDB: Cannot read [code] {} of {}", name.str(), filename);
        block = {};
      }
    }
  }
  if (const auto* const scene =
          patch_toml_fields.get_as<toml::table>("scene")) {
    std::ostringstream text;
    text << *scene;
    patch_file.scene_toml = text.str();
  }
  if (const auto* const hud = patch_toml_fields.get_as<toml::table>("hud")) {
    static constexpr const char* kCorners[] = {"top_left", "top_right",
                                               "bottom_left", "bottom_right"};
    for (size_t i = 0; i < std::size(kCorners); ++i) {
      const auto* const size = hud->get_as<toml::array>(kCorners[i]);
      if (size && size->size() == 2) {
        patch_file.hud[i] = {float((*size)[0].value_or(0.0)),
                             float((*size)[1].value_or(0.0))};
      }
    }
  }
  if (patch_toml_fields.get_as<toml::array>("effect")) {
    toml::table effects;
    for (const char* key : {"picture", "effect"}) {
      if (const auto* const array =
              patch_toml_fields.get_as<toml::array>(key)) {
        effects.insert(key, *array);
      }
    }
    std::ostringstream text;
    text << effects;
    patch_file.effects_toml = text.str();
  }

  const auto patch_array = patch_toml_fields.get_as<toml::array>("patch");
  if (!patch_array) {
    return patch_file;
  }

  for (const auto& patch_entry : *patch_array) {
    if (!patch_entry.is_table()) {
      continue;
    }

    PatchInfoEntry patch = PatchInfoEntry();
    ReadPatchHeader(patch, patch_entry.as_table());
    // A patch's code is written before its own entries, which may enter it.
    std::vector<PatchDataEntry> data;
    for (const std::string& name : patch.code) {
      if (auto it = patch_file.code.find(name); it != patch_file.code.end()) {
        std::ranges::copy(it->second.entries, std::back_inserter(data));
      }
    }
    patch.code_entry_count = data.size();
    std::ranges::copy(patch.patch_data, std::back_inserter(data));
    patch.patch_data = std::move(data);
    patch_file.patch_info.push_back(patch);
  }
  ReadPicture(patch_toml_fields.get_as<toml::table>("picture_setting"),
              patch_file);
  return patch_file;
}

namespace {
// Fills in the aspect fields of |entry|, an f32, f64, be16 or be32 value.
bool ReadAspectEntry(PatchDataEntry& entry, PatchDataType type,
                     std::string_view kind, const toml::table* table) {
  static const std::pair<std::string_view, PatchAspectKind> kKinds[] = {
      {"ratio", PatchAspectKind::kRatio},
      {"scale", PatchAspectKind::kScale},
      {"inverse", PatchAspectKind::kInverse},
  };
  auto it = std::ranges::find(
      kKinds, kind, &std::pair<std::string_view, PatchAspectKind>::first);
  if (it == std::end(kKinds)) {
    return false;
  }
  bool is_float;
  switch (type) {
    case PatchDataType::kF32:
    case PatchDataType::kF64:
      is_float = true;
      break;
    case PatchDataType::kBE16:
    case PatchDataType::kBE32:
      is_float = false;
      break;
    default:
      return false;
  }
  entry.aspect_kind = it->second;
  entry.aspect_value = (*table)["value"].value<double>().value_or(0.0);
  entry.aspect_is_float = is_float;
  for (const auto& [key, field] : {std::pair{"aspect_add", &entry.aspect_add},
                                   std::pair{"aspect_lo", &entry.aspect_lo},
                                   std::pair{"aspect_hi", &entry.aspect_hi}}) {
    if (const auto value = (*table)[key].value<double>()) {
      *field = *value;
    }
  }
  return true;
}

// The bytes of a number |node| holds for an entry of |type|, or none.
std::vector<uint8_t> NumberBytes(const toml::node& node, PatchDataType type) {
  const auto bytes = [](auto value) {
    value = xe::byte_swap(value);
    std::vector<uint8_t> out(sizeof(value));
    std::memcpy(out.data(), &value, sizeof(value));
    return out;
  };
  if (type == PatchDataType::kF32) {
    if (const auto value = node.value<double>()) {
      return bytes(static_cast<float>(*value));
    }
  } else if (type == PatchDataType::kBE32) {
    if (const auto value = node.value_exact<int64_t>()) {
      return bytes(static_cast<uint32_t>(*value));
    }
  }
  return {};
}
}  // namespace

namespace {
std::vector<std::string> ReadStringList(const toml::table& table,
                                        std::string_view key) {
  std::vector<std::string> out;
  if (const toml::node* node = table.get(key)) {
    if (auto text = node->value<std::string>()) {
      out.push_back(*text);
    } else if (const toml::array* list = node->as_array()) {
      for (const toml::node& element : *list) {
        if (auto name = element.value<std::string>()) {
          out.push_back(*name);
        }
      }
    }
  }
  return out;
}

// [picture_setting], or an older file's Fill Screen as one, and what it gives
// its screen patch: the 40 MB EDRAM, MetalFX, and each level's pixels over the
// console's: the middle two of its sizes over the console's, multiplied.
void ReadPicture(const toml::table* table, PatchFileEntry& file) {
  constexpr std::string_view kLevels[] = {"high", "medium", "original"};
  auto bits = [&](std::string_view key) {
    uint8_t out = 0;
    for (const std::string& name : ReadStringList(*table, key)) {
      const auto it = std::ranges::find(kLevels, name);
      out |= it != std::end(kLevels) ? 1u << (it - std::begin(kLevels)) : 0u;
    }
    return out;
  };
  if (table) {
    file.picture = {.screen = (*table)["screen"].value_or(std::string()),
                    .levels = uint8_t(bits("levels") | 0b100),
                    .edram = uint8_t(bits("edram") & 0b011),
                    .metalfx = (*table)["metalfx"].value_or(false),
                    .alternatives = ReadStringList(*table, "alternatives")};
  }
  auto size = [](const std::vector<uint8_t>& bytes) {
    uint32_t word = 0;
    if (bytes.size() == 4) {
      std::memcpy(&word, bytes.data(), 4);
      word = xe::byte_swap(word);
    }
    const double v = word <= 8192 ? word : std::bit_cast<float>(word);
    return v >= 200 && v <= 8192 ? v : 0.0;
  };
  for (PatchInfoEntry& patch : file.patch_info) {
    if (!file.picture && patch.aspect_auto) {
      file.picture = {.screen = patch.patch_name,
                      .levels = 0b111,
                      .edram = uint8_t(patch.extended_edram ? 0b011 : 0),
                      .metalfx = patch.metalfx};
    }
    if (!file.picture || patch.patch_name != file.picture->screen) {
      continue;
    }
    patch.extended_edram = file.picture->edram != 0;
    patch.metalfx = file.picture->metalfx;
    file.picture->pixels[2] = 1.0f;
    for (int level : {0, 1}) {
      std::vector<double> ratios;
      for (const PatchDataEntry& entry : patch.patch_data) {
        const double from = size(entry.original);
        const double to = size(entry.ForSize(PatchPictureSize(level)));
        if (from && to) {
          ratios.push_back(to / from);
        }
      }
      if (!ratios.empty()) {
        std::ranges::sort(ratios);
        file.picture->pixels[level] =
            float(ratios[(ratios.size() - 1) / 2] * ratios[ratios.size() / 2]);
      }
    }
  }
}

// `expect = 0x4E800020` (as many bytes as |size|) or `expect = "4E 80 ?? 20"`,
// where ?? is a byte that may be anything (|mask| 0 there; |mask| is left
// empty when every byte counts). Returns false for a form that isn't one.
bool ReadExpect(const toml::table& table, size_t size,
                std::vector<uint8_t>& out, std::vector<uint8_t>& mask) {
  const toml::node* node = table.get("expect");
  if (!node) {
    return true;
  }
  if (auto number = node->value_exact<int64_t>()) {
    if (size < 1 || size > 8) {
      return false;
    }
    // Signed or unsigned, it fits the entry.
    if (size < 8) {
      const int64_t bits = int64_t(size) * 8;
      if (*number < -(int64_t(1) << (bits - 1)) ||
          *number >= (int64_t(1) << bits)) {
        return false;
      }
    }
    for (size_t i = size; i-- > 0;) {
      out.push_back(uint8_t(uint64_t(*number) >> (i * 8)));
    }
    return true;
  }
  if (auto text = node->value_exact<std::string>()) {
    if (!ParseExpectBytes(*text, out, mask)) {
      return false;
    }
    if (std::ranges::find(mask, 0) == mask.end()) {
      mask.clear();
    }
    return true;
  }
  return false;
}
}  // namespace

bool PatchDB::ReadPatchData(std::vector<PatchDataEntry>& patch_data,
                            const std::pair<std::string, PatchData> data_type,
                            const toml::table* patch_fields) const {
  const toml::node* const patch_data_node = patch_fields->get(data_type.first);
  if (!patch_data_node) {
    return true;
  }
  const toml::array* const patch_data_fields = patch_data_node->as_array();
  if (!patch_data_fields) {
    XELOGW("PatchDB: {} isn't a list of entries", data_type.first);
    return false;
  }

  for (const auto& patch_data_table : *patch_data_fields) {
    if (!patch_data_table.is_table()) {
      XELOGW("PatchDB: {} entry isn't a table", data_type.first);
      return false;
    }

    const auto table = patch_data_table.as_table();
    // A number, or a symbol of the file's [symbols] with an optional offset:
    // "name+0x10", found in each build's module.
    uint32_t address = 0;
    std::string symbol;
    if (const auto address_field = table->get_as<int64_t>("address")) {
      address = static_cast<uint32_t>(address_field->get());
    } else if (const auto symbol_field = table->get_as<std::string>("address");
               symbol_field && !symbol_field->get().empty()) {
      symbol = symbol_field->get();
    } else {
      XELOGW("PatchDB: {} entry has no integer or symbol address! Skipping",
             data_type.first);
      return false;
    }
    size_t alloc_size = (size_t)data_type.second.size;

    const auto value_field = table->get("value");
    if (!value_field) {
      XELOGW("PatchDB: {} entry for address {:08X} has no value! Skipping",
             data_type.first, address);
      return false;
    }

    const auto int_value = value_field->value_exact<int64_t>();
    auto string_value = value_field->value_exact<std::string>();
    const auto type = data_type.second.type;
    if (const auto* flag = table->get("null_terminated")) {
      if (!flag->is_boolean() || !string_value ||
          (type != PatchDataType::kString &&
           type != PatchDataType::kU16String)) {
        XELOGW("PatchDB: null_terminated requires a string and a boolean flag");
        return false;
      }
      if (flag->as_boolean()->get() &&
          (string_value->empty() || string_value->back() != 0)) {
        string_value->push_back(0);
      }
    }
    const bool symbolic = alloc_size && string_value.has_value();
    if (symbolic) {
      if (string_value->empty() ||
          (!std::isalpha(uint8_t(string_value->front())) &&
           string_value->front() != '_') ||
          table->contains("aspect") || table->contains("value_medium") ||
          table->contains("value_original")) {
        XELOGW("PatchDB: invalid symbolic value in {}", data_type.first);
        return false;
      }
    }

    switch (data_type.second.type) {
      case PatchDataType::kBE8:
      case PatchDataType::kBE16:
      case PatchDataType::kBE32:
      case PatchDataType::kBE64:
        if (!int_value && !symbolic) {
          XELOGW(
              "PatchDB: {} value for address {:08X} is not an integer! "
              "Skipping",
              data_type.first, address);
          return false;
        }
        break;
      case PatchDataType::kString:
      case PatchDataType::kU16String:
      case PatchDataType::kByteArray:
        if (!string_value) {
          XELOGW(
              "PatchDB: {} value for address {:08X} is not a string! Skipping",
              data_type.first, address);
          return false;
        }
        break;
      default:
        break;
    }

    switch (data_type.second.type) {
      case PatchDataType::kBE8: {
        uint16_t value = static_cast<uint16_t>(int_value.value_or(0));
        patch_data.push_back({address, PatchDataValue(alloc_size, value)});
        break;
      }
      case PatchDataType::kBE16: {
        uint16_t value = static_cast<uint16_t>(int_value.value_or(0));
        patch_data.push_back(
            {address, PatchDataValue(alloc_size, xe::byte_swap(value))});
        break;
      }
      case PatchDataType::kBE32: {
        uint32_t value = static_cast<uint32_t>(int_value.value_or(0));
        patch_data.push_back(
            {address, PatchDataValue(alloc_size, xe::byte_swap(value))});
        break;
      }
      case PatchDataType::kBE64: {
        uint64_t value = static_cast<uint64_t>(int_value.value_or(0));
        patch_data.push_back(
            {address, PatchDataValue(alloc_size, xe::byte_swap(value))});
        break;
      }
      case PatchDataType::kF64: {
        double value = 0.0;
        if (value_field->is_floating_point()) {
          value = value_field->as_floating_point()->get();
        }
        if (value_field->is_integer()) {
          value = static_cast<double>(value_field->as_integer()->get());
        }

        patch_data.push_back(
            {address, PatchDataValue(alloc_size, xe::byte_swap(value))});
        break;
      }
      case PatchDataType::kF32: {
        float value = 0.0f;
        if (value_field->is_floating_point()) {
          value = static_cast<float>(value_field->as_floating_point()->get());
        }
        if (value_field->is_integer()) {
          value = static_cast<float>(value_field->as_integer()->get());
        }

        patch_data.push_back(
            {address, PatchDataValue(alloc_size, xe::byte_swap(value))});
        break;
      }
      case PatchDataType::kString: {
        patch_data.push_back({address, PatchDataValue(*string_value)});
        break;
      }
      case PatchDataType::kU16String: {
        std::u16string value = xe::to_utf16(*string_value);
        patch_data.push_back({address, PatchDataValue(value)});
        break;
      }
      case PatchDataType::kByteArray: {
        std::vector<uint8_t> data;
        const std::string& value = *string_value;

        bool success = string_util::hex_string_to_array(data, value);
        if (!success) {
          XELOGW("PatchDB: Cannot convert hex string to byte array! Skipping",
                 address);
          return false;
        }
        patch_data.push_back({address, PatchDataValue(data)});
        break;
      }
      default: {
        XELOGW("PatchDB: Unknown patch data type for address {:08X}! Skipping",
               address);
        return false;
      }
    }
    // Each table is one entry.
    PatchDataEntry& entry = patch_data.back();
    entry.symbol = symbol;
    entry.builds = ReadStringList(*table, "builds");
    auto bad = [&](std::string_view key) {
      XELOGW("PatchDB: Bad {} at {} in {}", key,
             symbol.empty() ? fmt::format("address {:08X}", address) : symbol,
             data_type.first);
      patch_data.pop_back();
      return false;
    };
    // A text key that must be one of |choices|.
    auto choose = [&](const char* key, auto& out, auto choices) {
      const auto text = table->get_as<std::string>(key);
      for (const auto& [name, value] : choices) {
        if (text && text->get() == name) {
          out = value;
          return true;
        }
      }
      return !text;
    };
    if (!ReadExpect(*table, entry.data.alloc_size, entry.expect,
                    entry.expect_mask) ||
        ((*table)["null_terminated"].value_or(false) &&
         table->contains("expect") &&
         entry.expect.size() != entry.data.alloc_size)) {
      return bad("expect");
    }
    // b, bl, ha, lo or addr32: the value comes from a symbol of the build.
    int kinds = 0;
    for (auto [key, kind] : {std::pair{"b", PatchValueKind::kBranch},
                             std::pair{"bl", PatchValueKind::kBranchLink},
                             std::pair{"ha", PatchValueKind::kHigh},
                             std::pair{"lo", PatchValueKind::kLow},
                             std::pair{"addr32", PatchValueKind::kAddress}}) {
      if (auto text = table->get_as<std::string>(key)) {
        entry.value_kind = kind;
        entry.value_symbol = text->get();
        ++kinds;
      }
    }
    const size_t size = entry.data.alloc_size;
    const bool branch = entry.value_kind == PatchValueKind::kBranch ||
                        entry.value_kind == PatchValueKind::kBranchLink ||
                        entry.value_kind == PatchValueKind::kAddress;
    if (kinds > 1 || (kinds && entry.value_symbol.empty()) ||
        (branch && size != 4) || (kinds && size != 2 && size != 4)) {
      return bad("b, bl, ha, lo or addr32");
    }
    if (symbolic) {
      if (kinds) {
        return bad("symbolic value with relocation");
      }
      entry.value_kind =
          type == PatchDataType::kF32 || type == PatchDataType::kF64
              ? PatchValueKind::kFloat
              : PatchValueKind::kInteger;
      entry.value_symbol = *string_value;
    }
    if (auto aspect = table->get_as<std::string>("aspect");
        aspect &&
        !ReadAspectEntry(entry, data_type.second.type, aspect->get(), table)) {
      return bad("aspect");
    }
    bool at_start = false;
    if (!choose("aspect_at", at_start, std::array{std::pair{"start", true}})) {
      return bad("aspect_at");
    }
    entry.aspect_at_start = at_start;
    for (auto [key, bytes] : {std::pair{"value_medium", &entry.medium},
                              std::pair{"value_original", &entry.original}}) {
      if (const toml::node* node = table->get(key)) {
        *bytes = NumberBytes(*node, data_type.second.type);
        if (bytes->empty()) {
          return bad(key);
        }
      }
    }
    if (!choose("edram", entry.edram,
                std::array{std::pair{"extended", PatchEdram::kExtended},
                           std::pair{"standard", PatchEdram::kStandard}})) {
      return bad("edram");
    }
    if (!choose("aspect_side", entry.aspect_side,
                std::array{std::pair{"fit", PatchAspectSide::kFit},
                           std::pair{"native", PatchAspectSide::kNative}})) {
      return bad("aspect_side");
    }
  }
  return true;
}

std::vector<PatchFileEntry> PatchDB::GetTitleFiles(const uint32_t title_id) {
  std::vector<PatchFileEntry> files;
  if (!cvars::apply_patches) {
    return files;
  }
  for (auto& file : EnumeratePatchesForTitle(patches_dir_, title_id)) {
    file.entry.filename = std::move(file.filename);
    file.entry.bundled = !file.in_folder;
    files.push_back(std::move(file.entry));
  }
  // A size patch the player turned on leaves Fill Screen out: never both.
  for (PatchFileEntry& file : files) {
    const auto on = [&](const PatchInfoEntry& p) {
      return p.is_enabled &&
             std::ranges::count(file.picture->alternatives, p.patch_name);
    };
    if (file.picture && std::ranges::any_of(file.patch_info, on)) {
      for (PatchInfoEntry& patch : file.patch_info) {
        if (patch.patch_name == file.picture->screen) {
          patch.is_enabled = patch.aspect_auto = false;
        }
      }
    }
  }
  return files;
}

std::vector<PatchFileEntry> PatchDB::GetTitlePatches(
    const uint32_t title_id, const std::optional<uint64_t> hash) {
  std::vector<PatchFileEntry> title_patches = GetTitleFiles(title_id);
  for (PatchFileEntry& file : title_patches) {
    if (std::ranges::find(file.hashes, hash) != file.hashes.cend()) {
      continue;
    }
    // Another build or region: what is found by pattern may still fit it, what
    // is at a fixed address doesn't. A patch is tried only if it says what it
    // expects at every place, so a version whose code differs anywhere is
    // left alone; the patcher checks when it resolves the symbols.
    std::erase_if(file.patch_info, [&file](const PatchInfoEntry& patch) {
      if (patch.is_unreadable) {
        // Kept for the patcher to say so.
        return false;
      }
      // A host effect has no guest writes to check. It may opt in with
      // explicit patterns, checked against the image before SetEffects.
      if (patch.patch_data.empty() && !patch.effects.empty() &&
          !patch.effect_requires.empty() && patch.code.empty() &&
          patch.expect_hashes.empty() && !patch.size_request &&
          !patch.aspect_auto && !patch.extended_edram && !patch.metalfx &&
          !patch.lifts_refresh_cap) {
        return false;
      }
      // An entry for some builds can't be known to fit, nor left out.
      const bool gone =
          patch.patch_data.empty() || HasFixedAddresses(patch) ||
          !ChecksEveryPlace(patch) ||
          std::ranges::any_of(patch.patch_data, [](const PatchDataEntry& e) {
            return !e.builds.empty();
          });
      // Another module's patch (a DLL's) isn't missing from this one.
      if (gone && !patch.patch_data.empty() && !file.IsForOtherModule(patch)) {
        file.unavailable.push_back(
            {patch.patch_name, patch.is_enabled || patch.aspect_auto});
      }
      return gone;
    });
    // A name is missing once, and not while another variant of it may fit.
    std::vector<PatchUnavailable> missing;
    for (const PatchUnavailable& gone : file.unavailable) {
      if (std::ranges::find(missing, gone.name, &PatchUnavailable::name) ==
              missing.end() &&
          std::ranges::find(file.patch_info, gone.name,
                            &PatchInfoEntry::patch_name) ==
              file.patch_info.end()) {
        missing.push_back(gone);
      }
    }
    file.unavailable = std::move(missing);
  }
  std::erase_if(title_patches, [](const PatchFileEntry& file) {
    return file.patch_info.empty() && file.unavailable.empty();
  });
  return title_patches;
}

void PatchDB::ReadHashes(PatchFileEntry& patch_entry,
                         const toml::node* hashes_node) const {
  auto add_hash = [&patch_entry](const toml::node* hash_node) {
    if (!hash_node->is_string()) {
      return;
    }

    const auto string_hash = hash_node->as_string()->get();
    if (string_hash.empty()) {
      return;
    }

    patch_entry.hashes.push_back(
        xe::string_util::from_string<uint64_t>(string_hash, true));
  };

  if (hashes_node->is_value()) {
    add_hash(hashes_node);
  }

  if (hashes_node->is_array()) {
    for (const auto& hash_entry : *hashes_node->as_array()) {
      add_hash(&hash_entry);
    }
  }
}

bool PatchDB::ReadSymbols(PatchFileEntry& patch_file,
                          const toml::table& symbols) const {
  for (auto&& [key, node] : symbols) {
    PatchSymbolDef def;
    def.name = std::string(key.str());
    if (auto table = node.as_table()) {
      if (auto pattern = (*table)["pattern"].value<std::string>()) {
        if (!ParsePattern(*pattern, def.pattern, def.mask)) {
          XELOGE("PatchDB: symbol {}: bad pattern", def.name);
          return false;
        }
      }
      if ((table->contains("at") && !(*table)["at"].is_integer()) ||
          (table->contains("pattern") && !(*table)["pattern"].is_string())) {
        XELOGE("PatchDB: symbol {}: invalid pattern or offset", def.name);
        return false;
      }
      if (table->contains("read")) {
        auto name = (*table)["read"].value_exact<std::string>().value_or("");
        const bool sign = name.starts_with("s");
        if (sign) {
          name = "be" + name.substr(1);
        }
        const auto it = patch_data_types_size_.find(name);
        const bool fp = name == "f32" || name == "f64";
        if (it == patch_data_types_size_.end() || !it->second.size ||
            table->contains("ea")) {
          XELOGE("PatchDB: symbol {}: invalid read", def.name);
          return false;
        }
        def.read = {fp     ? PatchReadKind::kFloat
                    : sign ? PatchReadKind::kSigned
                           : PatchReadKind::kUnsigned,
                    it->second.size};
      }
      // An integer named "base" is an address for a build named base.
      if (table->contains("base") && !(*table)["base"].is_integer()) {
        def.base = (*table)["base"].value_exact<std::string>().value_or("");
        if (def.base.empty() || table->contains("pattern") ||
            (table->contains("ea") && !(*table)["ea"].is_boolean())) {
          XELOGE("PatchDB: symbol {}: invalid base", def.name);
          return false;
        }
      }
      // An address for a named build: any other integer key.
      for (const auto& [build, value] : *table) {
        const std::string_view name = build.str();
        if (name == "at") {
          continue;
        }
        if (auto address = value.value_exact<int64_t>()) {
          if (*address < 0 || *address > 0xFFFFFFFFll) {
            XELOGE("PatchDB: symbol {}: bad address for {}", def.name, name);
            return false;
          }
          def.per_build[std::string(name)] = uint32_t(*address);
        }
      }
      if (!def.base.empty() && !def.per_build.empty()) {
        XELOGE("PatchDB: symbol {}: base with build addresses", def.name);
        return false;
      }
      if (def.base.empty() && def.pattern.empty() && def.per_build.empty()) {
        XELOGE("PatchDB: symbol {}: needs a pattern or an address per build",
               def.name);
        return false;
      }
      def.offset = (*table)["at"].value_exact<int64_t>().value_or(0);
      if (def.offset < -0xFFFFFFFFll || def.offset > 0xFFFFFFFFll) {
        XELOGE("PatchDB: symbol {}: offset out of range", def.name);
        return false;
      }
      def.ea = (*table)["ea"].value<bool>().value_or(false);
    } else {
      XELOGE("PatchDB: symbol {}: needs a table", def.name);
      return false;
    }
    patch_file.symbols.push_back(std::move(def));
  }
  return true;
}

namespace {
// A value by build, `value = { stock = 1, tu1 = 2 }`, is one entry a build (of
// the entry's builds, if it names them), as the game-patches tools read it.
void SplitBuildValues(toml::table& patch) {
  for (auto&& [type, node] : patch) {
    toml::array* entries = node.as_array();
    for (size_t i = 0; entries && i < entries->size(); ++i) {
      const toml::table* entry = (*entries)[i].as_table();
      if (!entry || !(*entry)["value"].is_table()) {
        continue;
      }
      const toml::table original = *entry;
      const toml::array* only = original["builds"].as_array();
      entries->erase(entries->begin() + i);
      for (auto&& [build, value] : *original["value"].as_table()) {
        if (only && std::ranges::none_of(*only, [&](const toml::node& b) {
              return b.value<std::string>() == build.str();
            })) {
          continue;
        }
        toml::table copy = original;
        copy.insert_or_assign("builds", toml::array{std::string(build.str())});
        copy.insert_or_assign("value", value);
        entries->insert(entries->begin() + i++, std::move(copy));
      }
      --i;
    }
  }
}

// One [[patch.expect_hash]] entry: at, size, sha256, and builds.
std::optional<PatchExpectHash> ReadExpectHash(const toml::table& table) {
  PatchExpectHash hash;
  if (auto at = table["at"].value_exact<std::string>(); at && !at->empty()) {
    hash.symbol = *at;
  } else if (auto number = table["at"].value_exact<int64_t>()) {
    hash.address = uint32_t(*number);
  } else {
    return std::nullopt;
  }
  const auto size = table["size"].value_exact<int64_t>();
  if (!size || *size <= 0 || *size > 0x1000000) {
    return std::nullopt;
  }
  hash.size = uint32_t(*size);
  // One hash, or a list of them.
  if (const toml::array* list = table["sha256"].as_array()) {
    for (const toml::node& node : *list) {
      auto sha256 = ParseSha256(node.value_or(std::string()));
      if (!sha256) {
        return std::nullopt;
      }
      hash.sha256s.push_back(*sha256);
    }
  } else if (auto sha256 =
                 ParseSha256(table["sha256"].value_or(std::string()))) {
    hash.sha256s.push_back(*sha256);
  }
  if (hash.sha256s.empty()) {
    return std::nullopt;
  }
  hash.builds = ReadStringList(table, "builds");
  return hash;
}
}  // namespace

void PatchDB::ReadPatchHeader(PatchInfoEntry& patch_info,
                              const toml::table* patch_fields) const {
  const toml::table& fields = *patch_fields;

  patch_info.id = 0;  // Todo(Gliniak): Implement id for future GUI stuff
  patch_info.patch_name =
      fields["name"].value_exact<std::string>().value_or("");
  patch_info.patch_desc =
      fields["desc"].value_exact<std::string>().value_or("");
  patch_info.patch_author =
      fields["author"].value_exact<std::string>().value_or("");
  patch_info.is_enabled =
      fields["is_enabled"].value_exact<bool>().value_or(false);
  patch_info.builds = ReadStringList(fields, "builds");
  if (auto edram = patch_fields->get_as<std::string>("edram")) {
    patch_info.extended_edram = edram->get() == "extended";
    if (!patch_info.extended_edram) {
      XELOGW("PatchDB: Bad edram \"{}\" in patch {}", edram->get(),
             patch_info.patch_name);
    }
  }
  if (auto aspect_auto = patch_fields->get_as<bool>("aspect_auto")) {
    patch_info.aspect_auto = aspect_auto->get();
  }
  if (auto refresh_cap = patch_fields->get_as<bool>("refresh_cap")) {
    patch_info.lifts_refresh_cap = !refresh_cap->get();
  }
  if (auto metalfx = patch_fields->get_as<bool>("metalfx")) {
    patch_info.metalfx = metalfx->get();
  }
  if (const auto effect = fields["effect"].value<std::string>()) {
    patch_info.effects.push_back(*effect);
  } else if (const auto* const effects = fields["effect"].as_array()) {
    for (const toml::node& node : *effects) {
      patch_info.effects.push_back(node.value<std::string>().value_or(""));
    }
  }
  if (const auto* names = fields["effect_requires"].as_array()) {
    // A malformed list must never turn into a weaker requirement.
    patch_info.effect_requires = ReadStringList(fields, "effect_requires");
    if (patch_info.effect_requires.size() != names->size()) {
      patch_info.effect_requires.clear();
    }
  }
  if (auto request = patch_fields->get_as<int64_t>("size_request")) {
    patch_info.size_request = static_cast<uint32_t>(request->get());
  } else if (auto request_symbol =
                 patch_fields->get_as<std::string>("size_request")) {
    patch_info.size_request_symbol = request_symbol->get();
    // Nonzero until resolved, so the patch counts as one with a size request.
    patch_info.size_request = patch_info.size_request_symbol.empty() ? 0 : 1;
  }
  for (auto [key, out] :
       {std::pair{"aspect_base", &patch_info.aspect_base},
        std::pair{"aspect_max", &patch_info.aspect_max},
        std::pair{"aspect_min", &patch_info.aspect_min},
        std::pair{"aspect_fit_base", &patch_info.aspect_fit_base},
        std::pair{"aspect_native_min", &patch_info.aspect_native_min}}) {
    if (const auto value = (*patch_fields)[key].value<double>()) {
      *out = *value;
    }
  }

  if (const toml::node* code = patch_fields->get("code")) {
    if (auto name = code->value<std::string>()) {
      patch_info.code.push_back(*name);
    } else if (auto names = code->as_array()) {
      for (const toml::node& entry : *names) {
        if (auto name = entry.value<std::string>()) {
          patch_info.code.push_back(*name);
        }
      }
    }
  }
  // Values by build and [[patch.asm]] blocks are read as the entries they
  // stand for.
  toml::table assembled = *patch_fields;
  SplitBuildValues(assembled);
  std::string error;
  if (!assembled.contains("asm") || ExpandAsmBlocks(assembled, &error)) {
    patch_fields = &assembled;
  } else {
    XELOGE("PatchDB: Cannot read patch {}: {}", patch_info.patch_name, error);
    patch_info.is_unreadable = true;
  }
  patch_info.is_unreadable |= patch_fields->contains("edits");
  if (const toml::node* hashes = patch_fields->get("expect_hash")) {
    const toml::array* list = hashes->as_array();
    for (size_t i = 0; !patch_info.is_unreadable && list && i < list->size();
         ++i) {
      const toml::table* table = (*list)[i].as_table();
      auto hash = table ? ReadExpectHash(*table) : std::nullopt;
      if (!hash) {
        break;
      }
      patch_info.expect_hashes.push_back(std::move(*hash));
    }
    if (!list || patch_info.expect_hashes.size() != list->size()) {
      XELOGE("PatchDB: Bad expect_hash in patch {}: needs at, size and sha256",
             patch_info.patch_name);
      patch_info.is_unreadable = true;
    }
  }

  // Iterate through all available data sizes
  for (const auto& patch_data_type : patch_data_types_size_) {
    if (patch_info.is_unreadable) {
      break;
    }
    if (!ReadPatchData(patch_info.patch_data, patch_data_type, patch_fields)) {
      XELOGE("PatchDB: Cannot read patch {}", patch_info.patch_name);
      patch_info.is_unreadable = true;
      break;
    }
  }
  if (patch_info.is_unreadable) {
    patch_info.patch_data.clear();
    patch_info.expect_hashes.clear();
    patch_info.code.clear();
  }
}

namespace {

// Never destroyed, as the bundled index below: patch files are read on other
// threads, which may still run while the app exits.
const std::regex& kPatchHeaderRegex =
    *new std::regex(R"(^\s*\[\[\s*patch\s*\]\]\s*(#[^\n]*)?$)");
const std::regex& kTableHeaderRegex = *new std::regex(R"(^\s*\[)");
const std::regex& kEnabledRegex =
    *new std::regex(R"((^\s*is_enabled\s*=\s*)(true|false)([^\n]*)$)");

// A patch file's lines before its first [[patch]], then each patch's lines.
struct PatchFileText {
  std::vector<std::string> header;
  std::vector<std::vector<std::string>> patches;
};

PatchFileText SplitPatchFile(std::string_view text) {
  PatchFileText file;
  std::stringstream stream{std::string(text)};
  std::string line;
  while (std::getline(stream, line)) {
    if (std::regex_match(line, kPatchHeaderRegex)) {
      file.patches.emplace_back();
    }
    (file.patches.empty() ? file.header : file.patches.back())
        .push_back(std::move(line));
  }
  return file;
}

// Sets is_enabled in the patch's own table, adding it when the patch has none.
void SetPatchEnabled(std::vector<std::string>& patch, bool enabled) {
  const std::string value = enabled ? "true" : "false";
  for (size_t i = 1; i < patch.size(); ++i) {
    if (std::regex_search(patch[i], kTableHeaderRegex)) {
      break;
    }
    std::smatch match;
    if (std::regex_match(patch[i], match, kEnabledRegex)) {
      patch[i] = match[1].str() + value + match[3].str();
      return;
    }
  }
  const bool crlf = patch[0].ends_with('\r');
  patch.insert(patch.begin() + 1,
               "    is_enabled = " + value + (crlf ? "\r" : ""));
}

// The title ids a patch file names, read from its top-level keys alone: they
// come before the first table, so only that part is parsed.
std::vector<uint32_t> HeaderTitleIds(std::string_view text) {
  size_t end = 0;
  while (end < text.size() &&
         !(text[end] == '[' && end + 1 < text.size() &&
           (text[end + 1] == '[' || std::isalpha(uint8_t(text[end + 1]))))) {
    end = text.find('\n', end);
    end = end == std::string_view::npos ? text.size() : end + 1;
  }
  std::vector<uint32_t> ids;
  try {
    const toml::table header = toml::parse(text.substr(0, end));
    if (const auto id = header.get_as<std::string>("title_id")) {
      ids.push_back(strtoul(id->get().c_str(), nullptr, 16));
    }
    if (const auto* list = header.get_as<toml::array>("title_ids")) {
      for (const toml::node& node : *list) {
        if (const auto id = node.as_string()) {
          ids.push_back(strtoul(id->get().c_str(), nullptr, 16));
        }
      }
    }
  } catch (...) {
  }
  return ids;
}

// The embedded patch bundle (the game-patches repository at the commit pinned
// in xenia-build.py), decompressed once and indexed by the title ids in each
// file's header. Files are parsed when their game is asked for.
struct BundledIndex {
  std::vector<std::pair<std::string, std::string>> files;
  std::unordered_map<uint32_t, std::vector<size_t>> by_title;
};

const BundledIndex& GetBundledIndex() {
  static const BundledIndex& index = *new BundledIndex([]() {
    BundledIndex idx;
    EmbeddedBundle bundle(xe::embedded_bundle_patches::kBundleData,
                          xe::embedded_bundle_patches::kBundleSize);
    if (!bundle.ok()) {
      XELOGE("BundledIndex: bundle decompress failed");
    }
    bundle.ForEach([&](std::string_view name, std::string_view data) {
      if (IsGamePatchFile(std::string(name))) {
        idx.files.emplace_back(name, data);
      }
    });
    std::ranges::sort(idx.files);
    for (size_t i = 0; i < idx.files.size(); ++i) {
      for (uint32_t id : HeaderTitleIds(idx.files[i].second)) {
        idx.by_title[id].push_back(i);
      }
    }
    return idx;
  }());
  return index;
}

// "halo_3.patch.toml" of "halo_3/halo_3.patch.toml".
std::string_view FileName(std::string_view path) {
  return path.substr(path.rfind('/') + 1);
}

void ApplySwitches(const std::filesystem::path& patches_dir,
                   std::vector<PatchSourceFile>& files);

std::vector<PatchSourceFile> EnumerateBundledPatchesForTitle(
    const std::filesystem::path& patches_dir, uint32_t title_id) {
  std::vector<PatchSourceFile> out;
  const auto& idx = GetBundledIndex();
  auto it = idx.by_title.find(title_id);
  if (it == idx.by_title.end()) {
    return out;
  }
  const PatchDB scratch{patches_dir};
  for (size_t i : it->second) {
    const auto& [filename, data] = idx.files[i];
    PatchSourceFile file;
    file.entry = scratch.ReadPatchFromString(filename, data);
    if (std::ranges::find(file.entry.title_ids, title_id) ==
        file.entry.title_ids.end()) {
      continue;
    }
    file.filename = filename;
    file.toml_content = data;
    out.push_back(std::move(file));
  }
  return out;
}

std::vector<PatchSourceFile> EnumerateLocalPatchesForTitle(
    const std::filesystem::path& patches_dir, uint32_t title_id) {
  std::vector<PatchSourceFile> out;
  // The title id inside the file decides ownership, not the filename prefix.
  const PatchDB scratch{patches_dir};
  ForEachPatchFileInDir(patches_dir, [&](std::string filename,
                                         std::string contents) {
    PatchFileEntry entry = scratch.ReadPatchFromString(filename, contents);
    if (std::ranges::find(entry.title_ids, title_id) == entry.title_ids.end()) {
      return;
    }
    PatchSourceFile file;
    file.filename = std::move(filename);
    file.toml_content = std::move(contents);
    file.entry = std::move(entry);
    file.in_folder = true;
    out.push_back(std::move(file));
  });
  std::sort(out.begin(), out.end(),
            [](const PatchSourceFile& a, const PatchSourceFile& b) {
              return a.filename < b.filename;
            });
  return out;
}

}  // namespace

std::vector<PatchSourceFile> EnumeratePatchesForTitle(
    const std::filesystem::path& patches_dir, uint32_t title_id) {
  std::vector<PatchSourceFile> files =
      EnumerateBundledPatchesForTitle(patches_dir, title_id);
  const size_t bundled_count = files.size();
  for (auto& local : EnumerateLocalPatchesForTitle(patches_dir, title_id)) {
    const auto bundled_end = files.begin() + bundled_count;
    auto bundled = std::find_if(
        files.begin(), bundled_end, [&](const PatchSourceFile& file) {
          return FileName(file.filename) == FileName(local.filename);
        });
    if (bundled == bundled_end && bundled_count) {
      // Another name for a game the app has a file of, such as a copy an
      // earlier version saved ("<title id> - <title>.patch.toml"): left where
      // it is and not read, so no patch is there twice.
      XELOGI(
          "PatchDB: {} isn't read: the app's {} is this game's file; a "
          "file of that name in the patches folder takes its place",
          local.filename, FileName(files.front().filename));
      continue;
    }
    if (bundled == bundled_end) {
      files.push_back(std::move(local));
      continue;
    }
    XELOGI("PatchDB: {} in the patches folder is used in place of the app's",
           local.filename);
    *bundled = std::move(local);
  }
  ApplySwitches(patches_dir, files);
  return files;
}

namespace {

const std::regex& kAspectAutoRegex =
    *new std::regex(R"((^\s*aspect_auto\s*=\s*)(true|false)([^\n]*)$)");

// Sets a true/false key in the patch's own table (before its first subtable),
// adding it after the [[patch]] line when the patch has none.
void SetPatchKey(std::vector<std::string>& patch, const std::regex& key_regex,
                 std::string_view key, bool value) {
  const std::string text = value ? "true" : "false";
  for (size_t i = 1; i < patch.size(); ++i) {
    if (std::regex_search(patch[i], kTableHeaderRegex)) {
      break;
    }
    std::smatch match;
    if (std::regex_match(patch[i], match, key_regex)) {
      patch[i] = match[1].str() + text + match[3].str();
      return;
    }
  }
  const bool crlf = !patch.empty() && patch[0].ends_with('\r');
  patch.insert(patch.begin() + 1,
               "    " + std::string(key) + " = " + text + (crlf ? "\r" : ""));
}

// The value of a true/false key in the patch's own table, if it has the key.
std::optional<bool> FindPatchKey(const std::vector<std::string>& patch,
                                 const std::regex& key_regex) {
  for (size_t i = 1; i < patch.size(); ++i) {
    if (std::regex_search(patch[i], kTableHeaderRegex)) {
      break;
    }
    std::smatch match;
    if (std::regex_match(patch[i], match, key_regex)) {
      return match[2].str() == "true";
    }
  }
  return std::nullopt;
}

}  // namespace

namespace {
// Turns one patch's switch on or off: aspect_auto for a patch that has it,
// else is_enabled.
void SetSwitchOfPatch(std::vector<std::string>& patch, bool on) {
  if (FindPatchKey(patch, kAspectAutoRegex)) {
    SetPatchKey(patch, kAspectAutoRegex, "aspect_auto", on);
    if (!on && FindPatchKey(patch, kEnabledRegex).value_or(false)) {
      SetPatchKey(patch, kEnabledRegex, "is_enabled", false);
    }
  } else {
    SetPatchKey(patch, kEnabledRegex, "is_enabled", on);
  }
}

constexpr std::string_view kSwitchesFile = "switches.toml";

toml::table ReadSwitches(const std::filesystem::path& patches_dir) {
  try {
    if (!patches_dir.empty() &&
        std::filesystem::exists(patches_dir / kSwitchesFile)) {
      return toml::parse_file(xe::path_to_utf8(patches_dir / kSwitchesFile));
    }
  } catch (const std::exception& e) {
    XELOGE("PatchDB: {} can't be read: {}", kSwitchesFile, e.what());
  }
  return {};
}

// The user's switches, by file and patch name, over whichever file is used.
void ApplySwitches(const std::filesystem::path& patches_dir,
                   std::vector<PatchSourceFile>& files) {
  const toml::table switches = ReadSwitches(patches_dir);
  for (PatchSourceFile& file : files) {
    const toml::table* mine = switches[FileName(file.filename)].as_table();
    PatchFileText text = SplitPatchFile(file.toml_content);
    if (!mine || text.patches.size() != file.entry.patch_info.size()) {
      continue;
    }
    std::string merged;
    for (size_t i = 0; i < text.patches.size(); ++i) {
      if (auto on =
              (*mine)[file.entry.patch_info[i].patch_name].value<bool>()) {
        SetSwitchOfPatch(text.patches[i], *on);
      }
    }
    for (const auto& line : text.header) {
      merged += line + '\n';
    }
    for (const auto& patch : text.patches) {
      for (const auto& line : patch) {
        merged += line + '\n';
      }
    }
    file.toml_content = std::move(merged);
    file.entry = PatchDB(patches_dir)
                     .ReadPatchFromString(file.filename, file.toml_content);
  }
}
}  // namespace

bool SaveSwitch(const std::filesystem::path& patches_dir, std::string_view file,
                std::string_view patch, bool on) {
  toml::table switches = ReadSwitches(patches_dir);
  if (!switches[file].is_table()) {
    switches.insert_or_assign(file, toml::table());
  }
  switches[file].as_table()->insert_or_assign(patch, on);
  const std::filesystem::path path = patches_dir / kSwitchesFile;
  std::filesystem::path temp = path;
  temp += ".tmp";
  std::error_code ec;
  std::filesystem::create_directories(patches_dir, ec);
  std::ofstream(temp, std::ios::binary | std::ios::trunc) << switches << '\n';
  std::filesystem::rename(temp, path, ec);
  if (ec) {
    XELOGE("PatchDB: {} can't be written: {}", kSwitchesFile, ec.message());
  }
  return !ec;
}

std::optional<std::string> MergePatchFiles(std::string_view base,
                                           std::string_view extra,
                                           bool keep_extra_enabled) {
  PatchDB scratch{std::filesystem::path()};
  const PatchFileEntry base_entry =
      scratch.ReadPatchFromString(std::string(), base);
  const PatchFileEntry extra_entry =
      scratch.ReadPatchFromString(std::string(), extra);
  PatchFileText base_text = SplitPatchFile(base);
  const PatchFileText extra_text = SplitPatchFile(extra);
  // Pairing goes by the parsed patches so each has to be one [[patch]] block.
  auto lines_up = [](const PatchFileEntry& entry, const PatchFileText& text) {
    return entry.title_id != static_cast<uint32_t>(-1) &&
           entry.patch_info.size() == text.patches.size();
  };
  if (!lines_up(base_entry, base_text) || !lines_up(extra_entry, extra_text)) {
    return std::nullopt;
  }

  // The nth patch of a name pairs with the nth patch of that name in extra.
  std::map<std::string, std::vector<size_t>> extra_by_name;
  for (size_t i = 0; i < extra_entry.patch_info.size(); ++i) {
    extra_by_name[extra_entry.patch_info[i].patch_name].push_back(i);
  }
  std::vector<bool> paired(extra_entry.patch_info.size());
  std::map<std::string, size_t> seen;
  std::vector<std::string> lines = std::move(base_text.header);
  for (size_t i = 0; i < base_text.patches.size(); ++i) {
    const PatchInfoEntry& patch = base_entry.patch_info[i];
    auto& patch_lines = base_text.patches[i];
    const size_t nth = seen[patch.patch_name]++;
    if (auto it = extra_by_name.find(patch.patch_name);
        it != extra_by_name.end() && nth < it->second.size()) {
      const size_t j = it->second[nth];
      paired[j] = true;
      if (keep_extra_enabled) {
        SetPatchEnabled(patch_lines, extra_entry.patch_info[j].is_enabled);
      }
    }
    lines.insert(lines.end(), patch_lines.begin(), patch_lines.end());
  }
  for (size_t j = 0; j < extra_text.patches.size(); ++j) {
    if (!paired[j]) {
      lines.insert(lines.end(), extra_text.patches[j].begin(),
                   extra_text.patches[j].end());
    }
  }

  std::string merged;
  for (const auto& line : lines) {
    merged += line;
    merged += '\n';
  }
  return merged;
}

bool HasFixedAddresses(const PatchInfoEntry& patch) {
  for (const PatchDataEntry& entry : patch.patch_data) {
    if (entry.symbol.empty()) {
      return true;
    }
  }
  return patch.size_request != 0 && patch.size_request_symbol.empty();
}

bool ChecksEveryPlace(const PatchInfoEntry& patch) {
  // "name+0x10" as {name, 0x10}, a plain address as {"", address}.
  auto place = [](const std::string& symbol, uint32_t address) {
    std::string base = symbol.substr(0, symbol.find_first_of("+-", 1));
    while (!base.empty() && base.back() == ' ') {
      base.pop_back();
    }
    const auto at = EvaluateAddress(symbol, {{base, 0x80000000u}});
    return symbol.empty()
               ? std::pair{std::string(), int64_t(address)}
               : std::pair{base,
                           at ? int64_t(*at) - int64_t(0x80000000) : INT64_MIN};
  };
  // Inside a range an expect_hash checks: same base symbol (or both plain
  // addresses) and the same builds.
  auto hashed = [&](const PatchDataEntry& entry) {
    const auto [base, offset] = place(entry.symbol, entry.address);
    return offset != INT64_MIN &&
           std::ranges::any_of(patch.expect_hashes, [&](const auto& hash) {
             const auto [range_base, start] = place(hash.symbol, hash.address);
             return start != INT64_MIN && range_base == base &&
                    (hash.builds.empty() || hash.builds == entry.builds) &&
                    offset >= start &&
                    offset + int64_t(entry.data.alloc_size) <=
                        start + int64_t(hash.size);
           });
  };
  // Only the entries from the linked object go into fresh memory. The
  // patcher's InsideCode checks their bounds. Require a checked hook in
  // the game itself, even when all the patch's code is in that object.
  if (patch.code_entry_count >= patch.patch_data.size()) {
    return false;
  }
  const auto entries =
      std::span(patch.patch_data).subspan(patch.code_entry_count);
  return std::ranges::all_of(entries, [&](const auto& entry) {
    // An expect of only "??" checks nothing.
    const bool checked =
        !entry.expect.empty() &&
        (entry.expect_mask.empty() ||
         std::ranges::any_of(entry.expect_mask, [](uint8_t m) { return m; }));
    return checked || hashed(entry);
  });
}

bool HasSymbolicAddresses(const PatchInfoEntry& patch) {
  for (const PatchDataEntry& entry : patch.patch_data) {
    if (!entry.symbol.empty() || entry.value_kind != PatchValueKind::kNone) {
      return true;
    }
  }
  return !patch.size_request_symbol.empty();
}

std::string PatchFileEntry::BuildName(std::optional<uint64_t> hash) const {
  if (hash) {
    for (const auto& [name, hashes_of_build] : builds) {
      if (std::ranges::find(hashes_of_build, *hash) != hashes_of_build.end()) {
        return name;
      }
    }
  }
  return {};
}

bool IsPatchSwitchOn(const PatchInfoEntry& patch) {
  return patch.is_enabled || patch.aspect_auto;
}

std::string ReadBundledPatchFile(std::string_view name) {
  std::string text;
  EmbeddedBundle bundle(xe::embedded_bundle_patches::kBundleData,
                        xe::embedded_bundle_patches::kBundleSize);
  bundle.ForEach([&](std::string_view file, std::string_view data) {
    if (file == name) {
      text = std::string(data);
    }
  });
  return text;
}

namespace {
constexpr std::string_view kFailureNames[] = {
    "", "build", "symbol", "ambiguous", "value", "expect", "edit", "entry"};
}  // namespace

std::string_view PatchFailureName(PatchFailure failure) {
  return kFailureNames[size_t(failure)];
}

PatchFailure PatchFailureFromName(std::string_view name) {
  const auto it = std::ranges::find(kFailureNames, name);
  return it == std::end(kFailureNames)
             ? PatchFailure::kNone
             : PatchFailure(it - std::begin(kFailureNames));
}

namespace {
std::string UrlEncode(std::string_view text) {
  std::string out;
  for (const unsigned char c : text) {
    if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
      out += char(c);
    } else {
      out += fmt::format("%{:02X}", c);
    }
  }
  return out;
}
}  // namespace

std::string VersionSupportURL(std::string_view title_name, uint32_t title_id,
                              uint64_t module_hash, std::string_view build,
                              const std::vector<std::string>& patches) {
  const std::string id = fmt::format("{:08X}", title_id);
  const std::string hash = fmt::format("{:016X}", module_hash);
  std::string list;
  for (const std::string& patch : patches) {
    list += fmt::format("- {}\n", patch);
  }
  const std::string version = build.empty() ? hash : std::string(build);
  const std::string title =
      fmt::format("Version support: {} ({}, {})", title_name, id, version);
  const std::string body = fmt::format(
      "Game: {}\nTitle ID: {}\nModule hash: {}\nVersion: {}\n\n"
      "Patches not for this version:\n{}",
      title_name, id, hash, build.empty() ? "unknown" : build, list);
  // The issue form's fields by their ids, and the body for a page without
  // the form.
  return fmt::format(
      "https://github.com/xenios-jp/game-patches/issues/new?template=version_"
      "support.yml&title={}&title_name={}&title_id={}&module_hash={}&build={}&"
      "patches={}&body={}",
      UrlEncode(title), UrlEncode(title_name), id, hash,
      UrlEncode(build.empty() ? "unknown" : build), UrlEncode(list),
      UrlEncode(body));
}

std::string PatchDisplayName(const PatchSourceFile& file) {
  if (!file.entry.title_name.empty()) {
    return file.entry.title_name;
  }
  std::string display = file.filename.substr(file.filename.rfind('/') + 1);
  if (auto dash = display.find(" - "); dash != std::string::npos) {
    display = display.substr(dash + 3);
  }
  if (auto suffix = display.rfind(".patch.toml"); suffix != std::string::npos) {
    display = display.substr(0, suffix);
  }
  return display;
}

}  // namespace patcher
}  // namespace xe
