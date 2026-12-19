/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/app/copy_patch_store.h"

#include <fstream>
#include <iterator>
#include <system_error>
#include <utility>

#include "third_party/fmt/include/fmt/format.h"
#include "xenia/base/xxhash.h"
#include "xenia/patcher/patch_db.h"
#include "xenia/patcher/patcher.h"

#include "rapidjson/document.h"
#include "rapidjson/stringbuffer.h"
#include "rapidjson/writer.h"

namespace xe {
namespace app {

namespace {

// Version 2 includes checks of unlisted secondary modules, even when
// the copy and its patch files have not changed since the previous check.
constexpr int kFileVersion = 2;

void HashString(XXH3_state_t* state, std::string_view text) {
  const uint64_t size = text.size();
  XXH3_64bits_update(state, &size, sizeof(size));
  XXH3_64bits_update(state, text.data(), text.size());
}

void HashValue(XXH3_state_t* state, uint64_t value) {
  XXH3_64bits_update(state, &value, sizeof(value));
}

void HashStamps(XXH3_state_t* state, const std::vector<FileStamp>& stamps) {
  HashValue(state, stamps.size());
  for (const FileStamp& stamp : stamps) {
    HashString(state, stamp.name);
    HashValue(state, stamp.size);
    HashValue(state, stamp.write_time);
  }
}

using Writer = rapidjson::Writer<rapidjson::StringBuffer>;

void WriteCheck(Writer& w, const CopyPatchCheck& check) {
  w.StartObject();
  w.Key("failure");
  w.String(std::string(CopyCheckFailureName(check.failure)).c_str());
  w.Key("module");
  w.String(check.module.c_str());
  w.Key("title_module");
  w.Bool(check.is_title_module);
  w.Key("title_id");
  w.Uint(check.title_id);
  w.Key("version");
  w.Uint(check.version);
  w.Key("module_hash");
  w.Uint64(check.module_hash);
  w.Key("update");
  w.String(check.update.c_str());
  w.Key("build");
  w.String(check.build.c_str());
  w.Key("patches");
  w.StartArray();
  for (const patcher::PatchApplyState& state : check.patches) {
    w.StartObject();
    w.Key("file");
    w.String(state.file.c_str());
    w.Key("patch");
    w.String(state.patch_name.c_str());
    w.Key("status");
    w.Int(int(state.status));
    w.Key("reason");
    w.String(state.reason.c_str());
    w.Key("class");
    w.String(std::string(patcher::PatchFailureName(state.failure)).c_str());
    w.Key("wanted");
    w.Bool(state.wanted);
    w.Key("build");
    w.String(state.build.c_str());
    w.EndObject();
  }
  w.EndArray();
  w.EndObject();
}

std::string CheckText(const CopyPatchCheck& check) {
  rapidjson::StringBuffer buffer;
  Writer w(buffer);
  WriteCheck(w, check);
  return std::string(buffer.GetString(), buffer.GetSize());
}

std::string StringOf(const rapidjson::Value& object, const char* key) {
  const auto it = object.FindMember(key);
  return it != object.MemberEnd() && it->value.IsString()
             ? std::string(it->value.GetString(), it->value.GetStringLength())
             : std::string();
}

uint64_t UintOf(const rapidjson::Value& object, const char* key) {
  const auto it = object.FindMember(key);
  return it != object.MemberEnd() && it->value.IsUint64()
             ? it->value.GetUint64()
             : 0;
}

bool BoolOf(const rapidjson::Value& object, const char* key) {
  const auto it = object.FindMember(key);
  return it != object.MemberEnd() && it->value.IsBool() && it->value.GetBool();
}

std::optional<CopyPatchCheck> ReadCheck(const rapidjson::Value& value) {
  if (!value.IsObject()) {
    return std::nullopt;
  }
  CopyPatchCheck check;
  check.failure = CopyCheckFailureFromName(StringOf(value, "failure"));
  check.module = StringOf(value, "module");
  check.is_title_module = BoolOf(value, "title_module");
  check.title_id = uint32_t(UintOf(value, "title_id"));
  check.version = uint32_t(UintOf(value, "version"));
  check.module_hash = UintOf(value, "module_hash");
  check.update = StringOf(value, "update");
  check.build = StringOf(value, "build");
  const auto patches = value.FindMember("patches");
  if (patches != value.MemberEnd() && patches->value.IsArray()) {
    for (const auto& item : patches->value.GetArray()) {
      if (!item.IsObject()) {
        return std::nullopt;
      }
      patcher::PatchApplyState state;
      state.title_id = check.title_id;
      state.module_hash = check.module_hash;
      state.file = StringOf(item, "file");
      state.patch_name = StringOf(item, "patch");
      const uint64_t status = UintOf(item, "status");
      if (status > uint64_t(patcher::PatchStatus::kNeedsUpdate)) {
        return std::nullopt;
      }
      state.status = patcher::PatchStatus(status);
      state.reason = StringOf(item, "reason");
      state.failure = patcher::PatchFailureFromName(StringOf(item, "class"));
      state.wanted = BoolOf(item, "wanted");
      state.build = StringOf(item, "build");
      check.patches.push_back(std::move(state));
    }
  }
  return check;
}

}  // namespace

std::string CopyCheckKey(const CopyCheckInputs& inputs) {
  XXH3_state_t state;
  XXH3_64bits_reset(&state);
  HashValue(&state, kFileVersion);
  HashStamps(&state, inputs.copy);
  HashValue(&state, inputs.security);
  HashValue(&state, inputs.title_id);
  HashValue(&state, (uint64_t(inputs.disc_number) << 8) | inputs.disc_count);
  HashStamps(&state, inputs.updates);
  HashValue(&state, inputs.patch_files);
  return fmt::format("{:016X}", XXH3_64bits_digest(&state));
}

uint64_t PatchFilesDigest(patcher::Patcher& patcher, uint32_t title_id) {
  XXH3_state_t state;
  XXH3_64bits_reset(&state);
  const auto files = patcher::EnumeratePatchesForTitle(
      patcher.patch_db().patches_dir(), title_id);
  HashValue(&state, files.size());
  for (const auto& file : files) {
    HashString(&state, file.filename);
    HashString(&state, file.toml_content);
  }
  return XXH3_64bits_digest(&state);
}

CopyPatchStore::CopyPatchStore(std::filesystem::path file)
    : file_(std::move(file)) {
  std::ifstream input(file_, std::ios::binary);
  if (!input) {
    return;
  }
  const std::string json((std::istreambuf_iterator<char>(input)),
                         std::istreambuf_iterator<char>());
  rapidjson::Document document;
  document.Parse(json.data(), json.size());
  if (document.HasParseError() || !document.IsObject() ||
      UintOf(document, "version") != kFileVersion) {
    return;
  }
  const auto copies = document.FindMember("copies");
  if (copies == document.MemberEnd() || !copies->value.IsObject()) {
    return;
  }
  for (const auto& member : copies->value.GetObject()) {
    if (!member.value.IsObject()) {
      continue;
    }
    const auto check = member.value.FindMember("check");
    if (check == member.value.MemberEnd()) {
      continue;
    }
    if (auto read = ReadCheck(check->value)) {
      entries_[std::string(member.name.GetString(),
                           member.name.GetStringLength())] = {
          StringOf(member.value, "key"), std::move(*read)};
    }
  }
}

std::optional<CopyPatchCheck> CopyPatchStore::Last(
    const std::string& copy) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto it = entries_.find(copy);
  if (it == entries_.end()) {
    return std::nullopt;
  }
  return it->second.check;
}

bool CopyPatchStore::IsCurrent(const std::string& copy,
                               const std::string& key) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto it = entries_.find(copy);
  return it != entries_.end() && it->second.key == key;
}

bool CopyPatchStore::Put(const std::string& copy, const std::string& key,
                         const CopyPatchCheck& check) {
  std::lock_guard<std::mutex> lock(mutex_);
  Entry& entry = entries_[copy];
  const bool changed =
      entry.key.empty() || CheckText(entry.check) != CheckText(check);
  entry.key = key;
  entry.check = check;
  Save();
  return changed;
}

void CopyPatchStore::Keep(const std::set<std::string>& copies) {
  std::lock_guard<std::mutex> lock(mutex_);
  const size_t before = entries_.size();
  std::erase_if(entries_, [&](const auto& entry) {
    return !copies.contains(entry.first);
  });
  if (entries_.size() != before) {
    Save();
  }
}

void CopyPatchStore::Save() const {
  if (file_.empty()) {
    return;
  }
  rapidjson::StringBuffer buffer;
  Writer w(buffer);
  w.StartObject();
  w.Key("version");
  w.Uint(kFileVersion);
  w.Key("copies");
  w.StartObject();
  for (const auto& [copy, entry] : entries_) {
    w.Key(copy.c_str(), rapidjson::SizeType(copy.size()));
    w.StartObject();
    w.Key("key");
    w.String(entry.key.c_str());
    w.Key("check");
    WriteCheck(w, entry.check);
    w.EndObject();
  }
  w.EndObject();
  w.EndObject();
  // Written whole beside the file, then moved over it.
  std::error_code ec;
  std::filesystem::create_directories(file_.parent_path(), ec);
  std::filesystem::path temp = file_;
  temp += ".new";
  {
    std::ofstream output(temp, std::ios::binary | std::ios::trunc);
    if (!output) {
      return;
    }
    output.write(buffer.GetString(), std::streamsize(buffer.GetSize()));
    if (!output) {
      return;
    }
  }
  std::filesystem::rename(temp, file_, ec);
}

CopyPatchCheck CheckCopyThroughStore(CopyPatchStore& store,
                                     patcher::Patcher& patcher,
                                     const std::filesystem::path& copy,
                                     const std::filesystem::path& content_root,
                                     const ExtendedEdramFn& extended_edram,
                                     bool* ran, bool* changed) {
  const std::string name = copy.string();
  CopyCheckInputs inputs = ReadCopyCheckInputs(copy, content_root, &patcher);
  if (inputs.title_id) {
    inputs.patch_files = PatchFilesDigest(patcher, inputs.title_id);
  }
  const std::string key = CopyCheckKey(inputs);
  if (ran) {
    *ran = false;
  }
  if (changed) {
    *changed = false;
  }
  // A copy that couldn't be read is read again: its key says nothing about it.
  if (!inputs.copy.empty() && store.IsCurrent(name, key)) {
    if (auto last = store.Last(name)) {
      return std::move(*last);
    }
  }
  CopyPatchCheck check;
  if (inputs.title_id &&
      patcher.patch_db().GetTitleFiles(inputs.title_id).empty()) {
    // No patch file for the title: there is nothing to check, so the
    // executable, all but its headers, isn't read.
    check.title_id = inputs.title_id;
  } else {
    check =
        CheckCopyPatches(patcher, copy, content_root, extended_edram, &inputs);
  }
  if (ran) {
    *ran = true;
  }
  const bool differs = store.Put(name, key, check);
  if (changed) {
    *changed = differs;
  }
  return check;
}

}  // namespace app
}  // namespace xe
