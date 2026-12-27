/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "config.h"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <fstream>
#include <iterator>
#include <optional>
#include <sstream>
#include <string_view>

#include "third_party/fmt/include/fmt/format.h"
#include "xenia/base/assert.h"
#include "xenia/base/cvar.h"
#include "xenia/base/filesystem.h"
#include "xenia/base/logging.h"
#include "xenia/base/platform.h"
#include "xenia/base/string.h"
#include "xenia/base/string_buffer.h"
#include "xenia/base/system.h"
#include "xenia/emulator.h"
#include "xenia/kernel/xam/indie_game.h"
#include "xenia/ui/config_helpers.h"
#include "xenia/vfs/iso_metadata.h"
#include "xenia/vfs/stfs_metadata.h"
#include "xenia/vfs/xbe_metadata.h"
#include "xenia/vfs/xex_metadata.h"
#include "xenia/vfs/zar_metadata.h"

#if XE_PLATFORM_WIN32
#include "xenia/base/platform_win.h"
#else
#include <unistd.h>
#endif

toml::parse_result ParseFile(const std::filesystem::path& filename) {
  return toml::parse_file(xe::path_to_utf8(filename));
}

CmdVar(config, "", "Specifies the target config to load.");

DEFINE_uint32(
    defaults_date, 0,
    "Do not modify - internal version of the default values in the config, for "
    "seamless updates if default value of any option is changed.",
    "Config");

namespace config {
std::string config_name = "xenia-edge.config.toml";
std::filesystem::path config_folder;
std::filesystem::path config_path;
std::string game_config_suffix = ".config.toml";
std::function<void()> config_saved_callback;
std::function<bool(const cvar::IConfigVar&)> config_omit_default;

// Empty for none, and for XeFu's, which every original Xbox game would
// otherwise share.
std::filesystem::path GetGameConfigPath(uint32_t title_id) {
  if (!title_id || title_id == xe::kXeFuTitleId) {
    return {};
  }
  return config_folder / "config" /
         (fmt::format("{:08X}", title_id) + game_config_suffix);
}

std::filesystem::path GetBundledDataPath(const std::string& subdirectory) {
  return xe::filesystem::GetExecutablePath().parent_path() / subdirectory;
}

bool sortCvar(cvar::IConfigVar* a, cvar::IConfigVar* b) {
  if (a->category() < b->category()) {
    return true;
  }
  if (a->category() > b->category()) {
    return false;
  }
  if (a->name() < b->name()) {
    return true;
  }
  return false;
}

// Parses a config file. A file that can't be read or parsed leaves |out|
// alone and fills |error|; it never ends the process.
struct ConfigParseError {
  std::string description;
  uint32_t line = 0;
  uint32_t column = 0;
};

// The toml++ message as one plain sentence fragment: "Error while parsing
// key-value pair: cannot redefine existing boolean 'x'" -> "'x' is set twice".
// Messages that aren't recognized keep the parser's own words (shortened).
static std::string PlainParseError(std::string text) {
  if (text.starts_with("Error while parsing")) {
    if (auto colon = text.find(": "); colon != std::string::npos) {
      text.erase(0, colon + 2);
    }
  }
  constexpr std::string_view kRedefine = "cannot redefine existing ";
  if (text.starts_with(kRedefine) && text.find("' as ") == std::string::npos) {
    auto open = text.find('\'');
    auto close = text.rfind('\'');
    if (open != std::string::npos && close > open) {
      const bool is_table = text.compare(kRedefine.size(), 5, "table") == 0;
      return text.substr(open, close - open + 1) +
             (is_table ? " is defined twice" : " is set twice");
    }
  }
  if (text.find("end-of-file") != std::string::npos ||
      text.find("end-of-line") != std::string::npos) {
    return "a value is cut off";
  }
  if (text.starts_with("expected ")) {
    if (auto saw = text.rfind(", saw "); saw != std::string::npos) {
      return "unexpected " + text.substr(saw + 6);
    }
  }
  constexpr size_t kMaxChars = 90;
  if (text.size() > kMaxChars) {
    text.resize(kMaxChars - 3);
    text += "...";
  }
  return text;
}

bool ParseConfig(const std::filesystem::path& config_path, toml::table& out,
                 ConfigParseError& error) {
  try {
    out = ParseFile(config_path);
    return true;
  } catch (const toml::parse_error& e) {
    error.description = std::string(e.description());
    error.description = PlainParseError(error.description);
    error.line = e.source().begin.line;
    error.column = e.source().begin.column;
  } catch (const std::exception& e) {
    error.description = e.what();
  }
  return false;
}

std::string DescribeParseError(const ConfigParseError& error) {
  if (!error.line) {
    return error.description;
  }
  return fmt::format("line {}, column {}: {}", error.line, error.column,
                     error.description);
}

// The last config that parsed, kept next to it. Never written in place, so a
// crash mid-copy can't damage it.
std::filesystem::path BackupPath(std::filesystem::path config_path) {
  return config_path += ".bak";
}

// A broken config problem waiting for the user's choice, see
// GetConfigLoadProblem.
ConfigLoadProblem pending_problem;
bool choice_pending = false;

void PrintConfigToLog(const std::filesystem::path& file_path) {
  std::ifstream file(file_path);
  if (!file.is_open()) {
    return;
  }

  std::string config_dump = "----------- CONFIG DUMP -----------\n";
  std::string config_line = "";
  while (std::getline(file, config_line)) {
    if (config_line.empty()) {
      continue;
    }

    // Find place where comment begins and cut that part.
    const size_t comment_mark_position = config_line.find_first_of("#");
    if (comment_mark_position != std::string::npos) {
      config_line.erase(comment_mark_position, config_line.length());
    }

    // Check if remaining part of line is empty.
    if (std::ranges::all_of(std::as_const(config_line), isspace)) {
      continue;
    }
    // Check if line is a category mark. If it is add new line on start for
    // improved visibility.
    const bool category_mark = config_line.at(0) == '[';
    config_dump += (category_mark ? "\n" : "") + config_line + "\n";
  }
  config_dump += "----------- END OF CONFIG DUMP ----";
  XELOGI("{}", xe::strip_pii(config_dump));

  file.close();
}

// Loads an old value a same-name alias maps to one of the cvar's new type into
// a game config. True if an alias applied.
static bool LoadAliasedGameConfigValue(cvar::IConfigVar* config_var,
                                       const toml::node& node) {
  std::optional<std::string_view> value = node.value<std::string_view>();
  if (!value) {
    return false;
  }
  for (const auto& alias : xe::ui::GetCvarAliases()) {
    if (alias.old_name != config_var->name() ||
        alias.new_name != alias.old_name || alias.old_value != *value) {
      continue;
    }
    if (dynamic_cast<cvar::ConfigVar<bool>*>(config_var)) {
      toml::value new_value(alias.new_value == "true");
      config_var->LoadGameConfigValue(&new_value);
    } else {
      toml::value new_value(alias.new_value);
      config_var->LoadGameConfigValue(&new_value);
    }
    return true;
  }
  return false;
}

void MigrateLegacyCvars(const toml::table& config) {
  if (!cvar::ConfigVars) {
    return;
  }

  for (const auto& [category_name, category_table] : config) {
    if (!category_table.is_table()) {
      continue;
    }

    for (const auto& [key, value] : *category_table.as_table()) {
      std::string var_name = std::string(key);
      std::string var_value = value.value_or("");

      if (var_value.length() >= 2 && var_value.front() == '"' &&
          var_value.back() == '"') {
        var_value = var_value.substr(1, var_value.length() - 2);
      }

      // Legacy: the removed "mute" bool now just means volume = 0.
      if (var_name == "mute") {
        if (value.value<bool>().value_or(var_value == "true")) {
          auto volume_var = cvar::ConfigVars->find("volume");
          if (volume_var != cvar::ConfigVars->end()) {
            toml::value<int64_t> zero(0);
            static_cast<cvar::IConfigVar*>(volume_var->second)
                ->LoadConfigValue(&zero);
          }
        }
        continue;
      }

      // String values for integer cvars presented as UI dropdowns
      // (user_language, user_country, video_standard,
      // internal_display_resolution) -> integer ids.
      if (const auto* options = xe::ui::FindIntCvarEnumOptions(var_name)) {
        for (const auto& option : *options) {
          if (option.name == var_value) {
            auto config_var = (*cvar::ConfigVars).find(var_name);
            if (config_var != (*cvar::ConfigVars).end()) {
              toml::value<int64_t> int_value(option.value);
              static_cast<cvar::IConfigVar*>(config_var->second)
                  ->LoadConfigValue(&int_value);
            }
            break;
          }
        }
      }

      for (const auto& alias : xe::ui::GetCvarAliases()) {
        // Support wildcard "*" to match any value and copy it as-is
        bool name_matches = (var_name == alias.old_name);
        bool value_matches =
            (alias.old_value == "*") || (var_value == alias.old_value);

        if (name_matches && value_matches) {
          auto new_cvar = (*cvar::ConfigVars).find(alias.new_name);
          if (new_cvar != (*cvar::ConfigVars).end()) {
            auto config_var = static_cast<cvar::IConfigVar*>(new_cvar->second);
            // If new_value is "*", copy the original value as-is
            std::string final_value =
                (alias.new_value == "*") ? var_value : alias.new_value;
            // A bool doesn't load from a string node.
            if (dynamic_cast<cvar::ConfigVar<bool>*>(config_var)) {
              toml::value new_value(final_value == "true");
              config_var->LoadConfigValue(&new_value);
            } else {
              toml::value new_value(final_value);
              config_var->LoadConfigValue(&new_value);
            }
            // Loading the old value under the same name, now of another type,
            // failed before this migrated it.
            if (alias.old_name == alias.new_name &&
                cvar::config_type_mismatch_warnings) {
              std::erase(*cvar::config_type_mismatch_warnings, alias.new_name);
            }
          }
          break;
        }
      }
    }
  }
}

// Finds a cvar's value in a parsed config. Besides its current "category.name",
// this looks where older files kept it: in a table stored under the literal
// dotted key ("GPU.Debug", which toml::path never walks; XeniOS wrote per-game
// files that way before 2.2), and in [GPU] for the cvars that moved from there
// to [GPU.Debug] or [Logging] (cvar names are unique, so no other key matches).
const toml::node* FindConfigNode(const toml::table& root,
                                 const cvar::IConfigVar& var) {
  const std::string& category = var.category();
  const std::string& name = var.name();
  if (const auto node = root.at_path(toml::path(category + "." + name))) {
    return node.node();
  }
  if (category.find('.') != std::string::npos) {
    if (const auto* table = root.get_as<toml::table>(category)) {
      if (const auto* node = table->get(name)) {
        return node;
      }
    }
  }
  if (category == "GPU.Debug" || category == "Logging") {
    if (const auto* table = root.get_as<toml::table>("GPU")) {
      return table->get(name);
    }
  }
  return nullptr;
}

// Returns false, leaving every value as it was, if the file doesn't parse.
bool ReadConfig(const std::filesystem::path& file_path,
                bool update_if_no_version_stored,
                ConfigParseError* parse_error = nullptr) {
  if (!cvar::ConfigVars) {
    return false;
  }

  toml::table config;
  ConfigParseError error;
  if (!ParseConfig(file_path, config, error)) {
    XELOGE("Failed to parse config file '{}': {}",
           xe::strip_pii(xe::path_to_utf8(file_path)),
           xe::strip_pii(DescribeParseError(error)));
    if (parse_error) {
      *parse_error = error;
    }
    return false;
  }

  PrintConfigToLog(file_path);

  // Loading an actual global config file that exists - if there's no
  // defaults_date in it, it's very old (before updating was added at all, thus
  // all defaults need to be updated).
  auto defaults_date_cvar =
      dynamic_cast<cvar::ConfigVar<uint32_t>*>(cv::cv_defaults_date);
  assert_not_null(defaults_date_cvar);
  defaults_date_cvar->SetConfigValue(0);
  for (auto& it : *cvar::ConfigVars) {
    auto config_var = static_cast<cvar::IConfigVar*>(it.second);
    if (const toml::node* config_key_node =
            FindConfigNode(config, *config_var)) {
      config_var->LoadConfigValue(config_key_node);
    }
  }

  // Log command line overrides (after config values are loaded)
  bool has_overrides = false;
  for (const auto& it : *cvar::ConfigVars) {
    auto config_var = static_cast<cvar::IConfigVar*>(it.second);
    if (config_var->commandline_value() != config_var->config_value()) {
      if (!has_overrides) {
        XELOGI("Command line overrides:");
        has_overrides = true;
      }
      // An accepted invite carries its session's key and maybe a private
      // System Link room's code: neither goes in the log.
      XELOGI("  {} = {}", config_var->name(),
             config_var->name() == "live_accepted_invite"
                 ? std::string("(an invite)")
                 : xe::strip_pii(config_var->commandline_value()));
    }
  }

  MigrateLegacyCvars(config);
  uint32_t config_defaults_date = defaults_date_cvar->GetTypedConfigValue();
  if (update_if_no_version_stored || config_defaults_date) {
    cvar::IConfigVarUpdate::ApplyUpdates(config_defaults_date);
  }

  // Check for type mismatch warnings
  if (cvar::config_type_mismatch_warnings &&
      !cvar::config_type_mismatch_warnings->empty()) {
    std::string warning_message =
        "The following config values had invalid types and have been reset to "
        "defaults:\n\n";
    for (const auto& name : *cvar::config_type_mismatch_warnings) {
      warning_message += "  - " + name + "\n";
    }
    warning_message +=
        "\nPlease check your config file. The config will be saved with the "
        "correct types.";

    xe::ShowSimpleMessageBox(xe::SimpleMessageBoxType::Warning,
                             warning_message);

    // Clear warnings
    cvar::config_type_mismatch_warnings->clear();
  }

  XELOGI("Loaded config: {}", xe::strip_pii(xe::path_to_utf8(file_path)));
  return true;
}

uint32_t LoadGameConfigForFile(const std::filesystem::path& game_path) {
  if (game_path.empty() || !xe::filesystem::PathExists(game_path)) {
    return 0;
  }

  std::string ext = xe::path_to_utf8(game_path.extension());
  std::transform(ext.begin(), ext.end(), ext.begin(),
                 [](unsigned char c) { return std::tolower(c); });

  uint32_t title_id = 0;

  // An installed indie game is configured as itself.
  if (auto game = xe::kernel::xam::ReadIndieGame(game_path)) {
    title_id = game->title_id;
  } else if (ext == ".iso") {
    if (auto metadata = xe::vfs::ExtractIsoMetadata(game_path)) {
      title_id = metadata->title_id;
    } else if (auto xbe = xe::vfs::ExtractXbeMetadata(game_path)) {
      // An original Xbox disc.
      title_id = xbe->title_id;
    }
  } else if (ext == ".xbe") {
    if (auto metadata = xe::vfs::ExtractXbeMetadata(game_path)) {
      title_id = metadata->title_id;
    }
  } else if (ext == ".zar") {
    if (auto metadata = xe::vfs::ExtractZarMetadata(game_path)) {
      title_id = metadata->title_id;
    }
  } else if (ext == ".xex") {
    if (auto metadata = xe::vfs::ExtractXexMetadata(game_path)) {
      title_id = metadata->title_id;
    }
  } else {
    // Unknown extension - try all formats.
    if (auto metadata = xe::vfs::ExtractStfsMetadata(game_path)) {
      title_id = metadata->title_id;
      // An Xbox Original package is configured as the game its executable
      // names, as the library lists it, or not at all.
      if (metadata->content_type == uint32_t(xe::XContentType::kXboxTitle)) {
        const auto xbe = xe::vfs::ExtractXbeMetadata(game_path);
        title_id = xbe ? xbe->title_id : 0;
      }
    } else if (auto metadata = xe::vfs::ExtractXexMetadata(game_path)) {
      title_id = metadata->title_id;
    } else if (auto metadata = xe::vfs::ExtractZarMetadata(game_path)) {
      title_id = metadata->title_id;
    } else if (auto metadata = xe::vfs::ExtractIsoMetadata(game_path)) {
      title_id = metadata->title_id;
    } else if (auto metadata = xe::vfs::ExtractXbeMetadata(game_path)) {
      // An original Xbox disc, which launches whatever its extension.
      title_id = metadata->title_id;
    }
  }

  if (!cvar::ConfigVars) {
    return title_id;
  }

  // Drop the previous title's overrides so cvars revert to base config + the
  // new title's overrides only.
  for (auto& it : *cvar::ConfigVars) {
    static_cast<cvar::IConfigVar*>(it.second)->ClearGameConfigValue();
  }

  if (title_id == 0) {
    XELOGI("Could not extract title_id from: {}",
           xe::strip_pii(xe::path_to_utf8(game_path)));
    return 0;
  }

  XELOGI("Extracted title_id {:08X} from: {}", title_id,
         xe::strip_pii(xe::path_to_utf8(game_path)));

  // Load the game config directly into cvars.
  const auto game_config_path = GetGameConfigPath(title_id);
  if (game_config_path.empty() || !std::filesystem::exists(game_config_path)) {
    return title_id;
  }

  try {
    toml::table config;
    ConfigParseError parse_error;
    if (!ParseConfig(game_config_path, config, parse_error)) {
      XELOGW("Skipping game config {}: {}",
             xe::strip_pii(xe::path_to_utf8(game_config_path)),
             xe::strip_pii(DescribeParseError(parse_error)));
      return title_id;
    }
    XELOGI("Loading game config: {}",
           xe::strip_pii(xe::path_to_utf8(game_config_path)));

    size_t override_count = 0;
    for (auto& it : *cvar::ConfigVars) {
      auto config_var = static_cast<cvar::IConfigVar*>(it.second);
      if (const toml::node* config_key_node =
              FindConfigNode(config, *config_var)) {
        if (!LoadAliasedGameConfigValue(config_var, *config_key_node)) {
          config_var->LoadGameConfigValue(config_key_node);
        }
        override_count++;

        std::stringstream ss;
        ss << toml::default_formatter{*config_key_node};
        XELOGI("  {} = {}", config_var->name(), ss.str());
      }
    }

    XELOGI("Applied {} game config override(s)", override_count);
  } catch (const std::exception& e) {
    XELOGE("Failed to parse game config {}: {}",
           xe::strip_pii(xe::path_to_utf8(game_config_path)),
           xe::strip_pii(e.what()));
  }

  return title_id;
}

// Where this process writes a file that replaces |path| when complete.
static std::filesystem::path TempPath(std::filesystem::path path) {
#if XE_PLATFORM_WIN32
  path += fmt::format(".{}.tmp", GetCurrentProcessId());
#else
  path += fmt::format(".{}.tmp", getpid());
#endif
  return path;
}

// Writes |path| through a file of this process's own, so that copies of the app
// saving at once, or one that ends here, never leave a mix or a part of it.
static bool WriteFileAtomically(const std::filesystem::path& path,
                                std::string_view text) {
  std::error_code ec;
  std::filesystem::path target = std::filesystem::canonical(path, ec);
  if (ec) {
    target = path;
  }
  const std::filesystem::path temp = TempPath(target);
  bool written = false;
  if (auto handle = xe::filesystem::OpenFile(temp, "wb")) {
    written = fwrite(text.data(), 1, text.size(), handle) == text.size();
    written &= fclose(handle) == 0;
  }
  if (written) {
    std::filesystem::rename(temp, target, ec);
    written = !ec;
  }
  if (!written) {
    std::filesystem::remove(temp, ec);
  }
  return written;
}

void SaveGameConfig(uint32_t title_id, const toml::table& config_table) {
  const auto game_config_path = GetGameConfigPath(title_id);
  if (game_config_path.empty()) {
    XELOGW("Not saving a game config for title {:08X}", title_id);
    return;
  }

  try {
    xe::filesystem::CreateParentFolder(game_config_path);
    std::ostringstream text;
    text << "# Game-specific config overrides\n";
    text << "# Title ID: " << fmt::format("{:08X}", title_id) << "\n\n";
    text << config_table << "\n";
    if (!WriteFileAtomically(game_config_path, text.str())) {
      throw std::runtime_error("Failed to write file");
    }

    XELOGI("Saved game config for title {:08X}", title_id);
  } catch (const std::exception& e) {
    XELOGE("Failed to save game config {}: {}",
           xe::strip_pii(xe::path_to_utf8(game_config_path)),
           xe::strip_pii(e.what()));
    throw;
  }
}

// Resolves a possibly dotted category ("GPU.Debug") to a nested table, creating
// intermediates. toml::path splits on '.', so a table stored under the literal
// key "GPU.Debug" would never be found on load.
toml::table* ResolveSectionTable(toml::table& root, std::string_view section) {
  toml::table* table = &root;
  size_t start = 0;
  while (true) {
    size_t dot = section.find('.', start);
    std::string key(section.substr(
        start, dot == std::string_view::npos ? dot : dot - start));
    if (key.empty()) {
      return nullptr;
    }
    if (!table->contains(key)) {
      table->insert(key, toml::table{});
    }
    table = (*table)[key].as_table();
    if (!table || dot == std::string_view::npos) {
      return table;
    }
    start = dot + 1;
  }
}

void SaveGameConfigSetting(xe::Emulator* emulator, const char* section,
                           const char* cvar_name, const std::string& value) {
  const uint32_t title_id = emulator ? emulator->game_config_title_id() : 0;
  if (!title_id) {
    return;
  }

  toml::table config_table = LoadGameConfig(title_id);

  auto* section_table = ResolveSectionTable(config_table, section);
  if (section_table) {
    section_table->insert_or_assign(cvar_name, value);
  }

  SaveGameConfig(title_id, config_table);
}

void SaveGameConfigSetting(xe::Emulator* emulator, const char* section,
                           const char* cvar_name, bool value) {
  const uint32_t title_id = emulator ? emulator->game_config_title_id() : 0;
  if (!title_id) {
    return;
  }

  toml::table config_table = LoadGameConfig(title_id);

  auto* section_table = ResolveSectionTable(config_table, section);
  if (section_table) {
    section_table->insert_or_assign(cvar_name, value);
  }

  SaveGameConfig(title_id, config_table);
}

void SaveGameConfigSetting(xe::Emulator* emulator, const char* section,
                           const char* cvar_name, int32_t value) {
  const uint32_t title_id = emulator ? emulator->game_config_title_id() : 0;
  if (!title_id) {
    return;
  }

  toml::table config_table = LoadGameConfig(title_id);

  auto* section_table = ResolveSectionTable(config_table, section);
  if (section_table) {
    section_table->insert_or_assign(cvar_name, value);
  }

  SaveGameConfig(title_id, config_table);
}

void SaveGameConfigSetting(xe::Emulator* emulator, const char* section,
                           const char* cvar_name, uint32_t value) {
  const uint32_t title_id = emulator ? emulator->game_config_title_id() : 0;
  if (!title_id) {
    return;
  }

  toml::table config_table = LoadGameConfig(title_id);

  auto* section_table = ResolveSectionTable(config_table, section);
  if (section_table) {
    section_table->insert_or_assign(cvar_name, value);
  }

  SaveGameConfig(title_id, config_table);
}

void SaveGameConfigSetting(xe::Emulator* emulator, const char* section,
                           const char* cvar_name, double value) {
  const uint32_t title_id = emulator ? emulator->game_config_title_id() : 0;
  if (!title_id) {
    return;
  }

  toml::table config_table = LoadGameConfig(title_id);

  auto* section_table = ResolveSectionTable(config_table, section);
  if (section_table) {
    section_table->insert_or_assign(cvar_name, value);
  }

  SaveGameConfig(title_id, config_table);
}

toml::table LoadGameConfig(uint32_t title_id) {
  const auto game_config_path = GetGameConfigPath(title_id);

  toml::table config_table;
  if (!game_config_path.empty() && std::filesystem::exists(game_config_path)) {
    try {
      config_table = toml::parse_file(xe::path_to_utf8(game_config_path));
    } catch (const std::exception& e) {
      XELOGE("Failed to parse game config {}: {}",
             xe::strip_pii(xe::path_to_utf8(game_config_path)),
             xe::strip_pii(e.what()));
    }
  }
  return config_table;
}

void ReloadConfig() {
  if (config_path.empty()) {
    return;
  }

  if (std::filesystem::exists(config_path)) {
    ReadConfig(config_path, false);
    XELOGI("Reloaded config from: {}",
           xe::strip_pii(xe::path_to_utf8(config_path)));
  }
}

// Writes every non-transient cvar to the config file, with the value
// |value_of| gives for it.
static void WriteConfig(
    const std::function<std::string(const cvar::IConfigVar&)>& value_of) {
  std::vector<cvar::IConfigVar*> vars;
  if (cvar::ConfigVars) {
    for (const auto& s : *cvar::ConfigVars) {
      vars.push_back(s.second);
    }
  }
  std::ranges::sort(vars, [](auto a, auto b) {
    if (a->category() < b->category()) {
      return true;
    }
    if (a->category() > b->category()) {
      return false;
    }
    if (a->name() < b->name()) {
      return true;
    }
    return false;
  });

  // we use our own write logic because cpptoml doesn't
  // allow us to specify comments :(
  std::string last_category;
  bool last_multiline_description = false;
  xe::StringBuffer sb;
  for (auto config_var : vars) {
    if (config_var->is_transient()) {
      continue;
    }
    if (config_omit_default && config_omit_default(*config_var) &&
        value_of(*config_var) == config_var->default_value()) {
      continue;
    }

    if (last_category != config_var->category()) {
      if (!last_category.empty()) {
        sb.Append('\n', 2);
      }
      last_category = config_var->category();
      last_multiline_description = false;
      sb.AppendFormat("[{}]\n", last_category);
    } else if (last_multiline_description) {
      last_multiline_description = false;
      sb.Append('\n');
    }

    auto value = value_of(*config_var);
    size_t line_count;
    if (xe::utf8::find_any_of(value, "\n") == std::string_view::npos) {
      auto line = fmt::format("{} = {}", config_var->name(), value);
      sb.Append(line);
      line_count = xe::utf8::count(line);
    } else {
      auto lines = xe::utf8::split(value, "\n");
      auto first = lines.cbegin();
      sb.AppendFormat("{} = {}\n", config_var->name(), *first);
      auto last = std::prev(lines.cend());
      for (auto it = std::next(first); it != last; ++it) {
        sb.Append(*it);
        sb.Append('\n');
      }
      sb.Append(*last);
      line_count = xe::utf8::count(*last);
    }

    constexpr size_t value_alignment = 50;
    const auto& description = config_var->description();
    if (!description.empty()) {
      if (line_count < value_alignment) {
        sb.Append(' ', value_alignment - line_count);
      }
      if (xe::utf8::find_any_of(description, "\n") == std::string_view::npos) {
        sb.AppendFormat("\t# {}\n", config_var->description());
      } else {
        auto lines = xe::utf8::split(description, "\n");
        auto first = lines.cbegin();
        sb.Append("\t# ");
        sb.Append(*first);
        sb.Append('\n');
        for (auto it = std::next(first); it != lines.cend(); ++it) {
          sb.Append(' ', value_alignment);
          sb.Append("\t# ");
          sb.Append(*it);
          sb.Append('\n');
        }
        last_multiline_description = true;
      }
    }
  }

  // save the config file
  xe::filesystem::CreateParentFolder(config_path);
  if (!WriteFileAtomically(config_path, {sb.buffer(), sb.length()})) {
    XELOGE("Failed to write '{}'.",
           xe::strip_pii(xe::path_to_utf8(config_path)));
  }

  // Notify that config was saved
  if (config_saved_callback) {
    config_saved_callback();
  }
}

void SetConfigOmitDefaultFilter(
    std::function<bool(const cvar::IConfigVar&)> omit) {
  config_omit_default = std::move(omit);
}

void SaveConfig() {
  if (config_path.empty()) {
    return;
  }
  if (choice_pending) {
    XELOGW("Config: not saving until the broken settings file is resolved");
    return;
  }

  // All cvar defaults have been updated on loading - store the current date.
  auto defaults_date_cvar =
      dynamic_cast<cvar::ConfigVar<uint32_t>*>(cv::cv_defaults_date);
  assert_not_null(defaults_date_cvar);
  defaults_date_cvar->SetConfigValue(
      cvar::IConfigVarUpdate::GetLastUpdateDate());

  WriteConfig([](const cvar::IConfigVar& var) { return var.config_value(); });
}

void SaveConfigValues(const std::set<std::string>& names) {
  if (config_path.empty() || choice_pending) {
    return;
  }
  toml::table on_disk;
  if (std::filesystem::exists(config_path)) {
    try {
      on_disk = ParseFile(config_path);
    } catch (const toml::parse_error& e) {
      XELOGW("Config: '{}' can't be read ({}); writing every value",
             xe::strip_pii(xe::path_to_utf8(config_path)),
             xe::strip_pii(e.what()));
      SaveConfig();
      return;
    }
  } else {
    SaveConfig();
    return;
  }
  WriteConfig([&names, &on_disk](const cvar::IConfigVar& var) {
    if (names.find(var.name()) == names.end()) {
      if (const toml::node* node = FindConfigNode(on_disk, var)) {
        if (auto value = var.FormatConfigValue(node)) {
          return *value;
        }
      }
    }
    return var.config_value();
  });
}

void SetConfigSavedCallback(std::function<void()> callback) {
  config_saved_callback = callback;
}

// Copies |from| to |to| through a temporary file, so |to| is always either the
// old file or the complete new one.
static bool CopyFileAtomically(const std::filesystem::path& from,
                               const std::filesystem::path& to) {
  std::error_code ec;
  const auto temp = TempPath(to);
  std::filesystem::copy_file(
      from, temp, std::filesystem::copy_options::overwrite_existing, ec);
  if (!ec) {
    std::filesystem::rename(temp, to, ec);
  }
  if (ec) {
    std::filesystem::remove(temp, ec);
    return false;
  }
  return true;
}

// Saves a config that parsed as the last known good one. An empty file (an
// interrupted write) doesn't replace a backup that has settings.
static void BackupConfig(const std::filesystem::path& path) {
  const auto backup_path = BackupPath(path);
  std::error_code ec;
  if (std::filesystem::file_size(path, ec) == 0 &&
      std::filesystem::exists(backup_path)) {
    return;
  }
  if (!CopyFileAtomically(path, backup_path)) {
    XELOGW("Config: couldn't update the backup '{}'",
           xe::strip_pii(xe::path_to_utf8(backup_path)));
  }
}

static bool SameContents(const std::filesystem::path& a,
                         const std::filesystem::path& b) {
  std::error_code ec;
  if (std::filesystem::file_size(a, ec) != std::filesystem::file_size(b, ec) ||
      ec) {
    return false;
  }
  std::ifstream file_a(a, std::ios::binary);
  std::ifstream file_b(b, std::ios::binary);
  return file_a && file_b &&
         std::equal(std::istreambuf_iterator<char>(file_a),
                    std::istreambuf_iterator<char>(),
                    std::istreambuf_iterator<char>(file_b));
}

// Copies a file that doesn't parse to <name>.invalid-<yyyymmdd-HHMMSS>, so
// nothing the user wrote is lost. Launching again with the same broken file
// reuses the newest copy. Empty if the copy failed.
static std::filesystem::path KeepInvalidConfig(
    const std::filesystem::path& path) {
  {
    const std::string prefix = xe::path_to_utf8(path.filename()) + ".invalid-";
    std::filesystem::path newest;
    std::error_code ec;
    for (const auto& entry :
         std::filesystem::directory_iterator(path.parent_path(), ec)) {
      const auto name = xe::path_to_utf8(entry.path().filename());
      if (name.starts_with(prefix) &&
          (newest.empty() || entry.path().filename() > newest.filename())) {
        newest = entry.path();
      }
    }
    if (!newest.empty() && SameContents(path, newest)) {
      return newest;
    }
  }
  const std::time_t now =
      std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
  std::tm local_time = {};
  localtime_r(&now, &local_time);
  char stamp[32];
  std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &local_time);
  auto kept = path;
  kept += std::string(".invalid-") + stamp;
  std::error_code ec;
  for (int n = 2; std::filesystem::exists(kept, ec) && n < 100; ++n) {
    kept = path;
    kept += fmt::format(".invalid-{}-{}", stamp, n);
  }
  std::filesystem::copy_file(path, kept, std::filesystem::copy_options::none,
                             ec);
  if (ec) {
    XELOGE("Config: couldn't keep a copy of the broken file: {}", ec.message());
    return {};
  }
  return kept;
}

const ConfigLoadProblem* GetConfigLoadProblem() {
  return choice_pending ? &pending_problem : nullptr;
}

bool RestoreConfigBackup() {
  if (!choice_pending || !pending_problem.backup_available ||
      !ReadConfig(BackupPath(config_path), true)) {
    return false;
  }
  choice_pending = false;
  SaveConfig();
  return true;
}

bool ResetConfigToDefaults() {
  if (!choice_pending || !cvar::ConfigVars) {
    return false;
  }
  for (const auto& it : *cvar::ConfigVars) {
    auto* config_var = static_cast<cvar::IConfigVar*>(it.second);
    if (!config_var->is_transient()) {
      config_var->ResetConfigValueToDefault();
    }
  }
  choice_pending = false;
  SaveConfig();
  return true;
}

// The global config doesn't parse. Keeps the file, loads the backup if there is
// a good one (else the cvars stay at their defaults), and holds off writing the
// config until the choice is made.
static void RecoverFromBrokenConfig(const std::filesystem::path& path,
                                    const ConfigParseError& error) {
  ConfigLoadProblem problem;
  problem.file = path;
  problem.error = error.description;
  problem.line = error.line;
  problem.column = error.column;
  problem.kept_copy = KeepInvalidConfig(path);
  const auto backup_path = BackupPath(path);
  problem.backup_available =
      std::filesystem::exists(backup_path) && ReadConfig(backup_path, true);
  pending_problem = problem;
  choice_pending = true;

  XELOGW(
      "Config: '{}' can't be read ({}); using {}. The broken file is kept as "
      "'{}'.",
      xe::strip_pii(xe::path_to_utf8(path)),
      xe::strip_pii(DescribeParseError(error)),
      problem.backup_available ? "the backup" : "defaults",
      xe::strip_pii(xe::path_to_utf8(problem.kept_copy)));

#if !XE_PLATFORM_IOS
  // No choice to offer here: take the backup, or the defaults, and say so.
  xe::ShowSimpleMessageBox(
      xe::SimpleMessageBoxType::Warning,
      fmt::format(
          "Your settings file couldn't be read.\n\n{}: {}\n\n"
          "Xenia loaded {} instead.{}",
          xe::path_to_utf8(path.filename()), DescribeParseError(error),
          problem.backup_available ? "your last working settings"
                                   : "the default settings",
          problem.kept_copy.empty()
              ? std::string()
              : fmt::format(" The broken file is kept as {}.",
                            xe::path_to_utf8(problem.kept_copy.filename()))));
  if (!problem.backup_available || !RestoreConfigBackup()) {
    ResetConfigToDefaults();
  }
#endif
}

void SetupConfig(const std::filesystem::path& config_folder) {
  config::config_folder = config_folder;
  // check if the user specified a specific config to load
  if (!cvars::config.empty()) {
    config_path = xe::to_path(cvars::config);
    if (std::filesystem::exists(config_path)) {
      // An external config file may contain only explicit overrides - in this
      // case, it will likely not contain the defaults version; don't update
      // from the version 0 in this case. Or, it may be a full config - in this
      // case, if it's recent enough (created at least in 2021), it will contain
      // the version number - updates the defaults in it.
      ConfigParseError error;
      if (ReadConfig(config_path, false, &error)) {
        return;
      }
      // Not ours to back up or rewrite: carry on with the default config.
      XELOGW("Config: ignoring --config '{}' ({})",
             xe::strip_pii(xe::path_to_utf8(config_path)),
             xe::strip_pii(DescribeParseError(error)));
#if !XE_PLATFORM_IOS
      xe::ShowSimpleMessageBox(
          xe::SimpleMessageBoxType::Warning,
          fmt::format("The config file given with --config couldn't be "
                      "read:\n\n{}\n{}\n\nXenia ignored it and left it "
                      "unchanged.",
                      xe::path_to_utf8(config_path),
                      DescribeParseError(error)));
#endif
      config_path.clear();
    }
  }
  // if the user specified a --config argument, but the file doesn't exist,
  // let's also load the default config
  if (!config_folder.empty()) {
    config_path = config_folder / config_name;
    if (std::filesystem::exists(config_path)) {
      ConfigParseError error;
      if (ReadConfig(config_path, true, &error)) {
        BackupConfig(config_path);
      } else {
        RecoverFromBrokenConfig(config_path, error);
      }
    }
    // Re-save the loaded config to present the most up-to-date list of
    // parameters to the user, if new options were added, descriptions were
    // updated, or default values were changed. Does nothing while a broken
    // config waits for the user's choice.
    SaveConfig();
  }
}

}  // namespace config
