/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_PATCH_DB_H_
#define XENIA_PATCH_DB_H_

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "xenia/base/platform.h"

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wabsolute-value"
#endif
#include "third_party/tomlplusplus/toml.hpp"
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

namespace xe {
namespace patcher {

struct PatchDataValue {
  const size_t alloc_size;
  std::vector<uint8_t> patch_data;

  template <typename T>
  PatchDataValue(const size_t size, const T value) : alloc_size(size) {
    patch_data.resize(alloc_size);
    std::memcpy(patch_data.data(), &value, alloc_size);
  };

  PatchDataValue(const std::vector<uint8_t> value) : alloc_size(value.size()) {
    patch_data.resize(alloc_size);
    std::memcpy(patch_data.data(), value.data(), alloc_size);
  };

  PatchDataValue(const std::string value) : alloc_size(value.size()) {
    patch_data.resize(alloc_size);
    std::memcpy(patch_data.data(), value.c_str(), alloc_size);
  };

  PatchDataValue(const std::u16string value) : alloc_size(value.size() * 2) {
    patch_data.resize(alloc_size);
    std::memcpy(patch_data.data(), value.c_str(), alloc_size);
  };
};

// How a value follows the screen's aspect ratio R; k = R / the game's ratio.
enum class PatchAspectKind {
  kNone,
  kRatio,    // R.
  kScale,    // value * k.
  kInverse,  // value / k.
};

// kNative: drawn natively at the ratio the game started at. kFit: any ratio
// live, used on every other screen. The unused side's aspect values are written
// for the game's own ratio and its plain values not at all.
enum class PatchAspectSide {
  kBoth,
  kFit,
  kNative,
};

enum class PatchEdram {
  kAny,
  kStandard,  // 10 MB.
  kExtended,  // 40 MB.
};

// The Picture setting's Quality (cvar screen_fill_detail).
enum class PatchPictureSize {
  kHigh,
  kMedium,
  kOriginal,
};
constexpr uint8_t PictureBit(PatchPictureSize size) {
  return uint8_t(1u << uint32_t(size));
}

// [picture_setting]: a game's Picture setting, the only thing that changes the
// size of its picture, its EDRAM and MetalFX.
struct PatchPicture {
  std::string screen;  // The patch that fills the screen.
  uint8_t levels = 0;  // PictureBit of each Quality level; Original always.
  uint8_t edram = 0;   // Those that need the 40 MB EDRAM; never Original.
  bool metalfx = false;
  std::vector<std::string> alternatives;  // Size patches: one on leaves screen.
  float pixels[3] = {};  // Each level's pixels over the console's (0: unknown).
  // A level the file doesn't have draws at the next larger one it has.
  PatchPictureSize Effective(PatchPictureSize chosen) const {
    for (int level = int(chosen); level >= 0; --level) {
      if (levels & (1u << level)) {
        return PatchPictureSize(level);
      }
    }
    return PatchPictureSize::kOriginal;
  }
};

// `b`, `bl`, `ha` or `lo` of a symbol, worked out when symbols are known.
enum class PatchValueKind {
  kNone,
  kInteger,  // A numeric value supplied by a symbol.
  kFloat,
  kBranch,
  kBranchLink,
  kHigh,
  kLow,      // lo(symbol), or lo(a - b) for "a-b".
  kAddress,  // `addr32`: the symbol's address.
};

struct PatchDataEntry {
  uint32_t address;  // 0 until |symbol| ("name+0x10") is resolved.
  std::string symbol;
  PatchValueKind value_kind = PatchValueKind::kNone;
  std::string value_symbol;
  PatchDataValue data;
  // Aspect entries are written at apply time from aspect_value.
  PatchAspectKind aspect_kind = PatchAspectKind::kNone;
  double aspect_value = 0.0;
  bool aspect_is_float = false;
  double aspect_add = 0.0;
  PatchAspectSide aspect_side = PatchAspectSide::kBoth;
  bool aspect_at_start = false;  // Kept at the ratio the game started at.
  double aspect_lo = 0.0;        // The ratio is held within these; 0: no limit.
  double aspect_hi = 0.0;
  PatchEdram edram = PatchEdram::kAny;
  // Written instead of |data| at the smaller picture sizes (empty: the same).
  std::vector<uint8_t> medium;
  std::vector<uint8_t> original;
  std::vector<std::string> builds;  // Empty: all.
  // Bytes required before the write, and 0xFF where checked (empty: all).
  std::vector<uint8_t> expect;
  std::vector<uint8_t> expect_mask;

  bool HasSizes() const { return !medium.empty() || !original.empty(); }
  const std::vector<uint8_t>& ForSize(PatchPictureSize size) const {
    if (size == PatchPictureSize::kMedium && !medium.empty()) {
      return medium;
    }
    if (size == PatchPictureSize::kOriginal && !original.empty()) {
      return original;
    }
    return data.patch_data;
  }

  PatchDataEntry(const uint32_t memory_address, const PatchDataValue patch_data)
      : address(memory_address), data(patch_data) {};
};

enum class PatchReadKind { kAddress, kUnsigned, kSigned, kFloat };

struct PatchRead {
  PatchReadKind kind = PatchReadKind::kAddress;
  uint8_t size = 0;
  bool operator==(const PatchRead&) const = default;
};

// [symbols]: a pattern found once in the module, plus |offset|, or with |ea|
// the address the instruction there loads, stores or branches to; or an
// address per build, where a pattern must still match.
struct PatchSymbolDef {
  std::string name;
  std::vector<uint8_t> pattern;
  std::vector<uint8_t> mask;
  int64_t offset = 0;
  bool ea = false;
  std::map<std::string, uint32_t> per_build;
  std::string base;
  PatchRead read;
};

// [[patch.expect_hash]]: the range must have one of |sha256s|; the entries in
// it count as checked.
struct PatchExpectHash {
  std::string symbol;
  uint32_t address = 0;
  uint32_t size = 0;
  std::vector<std::array<uint8_t, 32>> sha256s;
  std::vector<std::string> builds;
};

struct PatchInfoEntry {
  uint32_t id;
  std::string patch_name;
  std::string patch_desc;
  std::string patch_author;
  std::vector<PatchDataEntry> patch_data;
  bool is_enabled;
  bool extended_edram = false;     // Asks for the 40 MB EDRAM.
  bool lifts_refresh_cap = false;  // guest_display_refresh_cap off while on.
  bool metalfx = false;
  std::vector<std::string> effects;  // The file's [[effect]]s it turns on.
  // For an effect without guest writes, patterns required on unlisted builds.
  std::vector<std::string> effect_requires;
  bool aspect_auto = false;  // On by itself on screens wider than the game.
  double aspect_base = 16.0 / 9.0;
  double aspect_max = 0.0;
  double aspect_min = 0.0;
  double aspect_fit_base = 0.0;    // 0: aspect_base.
  double aspect_native_min = 0.0;  // 0: just above aspect_base.
  // A word the patch's code reads each frame: set to a list of count and
  // address/value pairs, the picture size changes live.
  uint32_t size_request = 0;
  std::string size_request_symbol;
  std::vector<std::string> code;  // The [code] objects it links in.
  // Leading entries supplied by [code], placed in newly allocated memory.
  size_t code_entry_count = 0;
  std::vector<PatchExpectHash> expect_hashes;
  std::vector<std::string> builds;
  bool is_unreadable = false;  // Never applied: whole or nothing.
};

// [hud]: width and height of each corner's HUD (TL, TR, BL, BR) in parts of
// the picture's height, for the frame rate counter to avoid.
using PatchHud = std::array<std::array<float, 2>, 4>;

enum class PatchFailure {
  kNone,
  kBuild,
  kSymbol,
  kAmbiguous,
  kValue,
  kExpect,
  kEdit,
  kEntry,
};
std::string_view PatchFailureName(PatchFailure failure);
PatchFailure PatchFailureFromName(std::string_view name);

enum class PatchStatus {
  kOff,
  kApplied,
  kNeedsUpdate,
};

struct PatchApplyState {
  uint32_t title_id = 0;
  std::string file;
  std::string patch_name;
  bool bundled = false;  // From one of the app's own files.
  PatchStatus status = PatchStatus::kOff;
  std::string reason;  // For the user; empty when applied or off.
  std::string why;     // For the log.
  PatchFailure failure = PatchFailure::kNone;
  bool wanted = false;
  uint64_t module_hash = 0;
  std::string build;
};

// A patch with no build matching the module found.
struct PatchUnavailable {
  std::string name;
  bool wanted = false;
};

bool HasFixedAddresses(const PatchInfoEntry& patch);
// At least one write to check, and every write to the game's image has
// an expect or an expect_hash.
bool ChecksEveryPlace(const PatchInfoEntry& patch);
bool HasSymbolicAddresses(const PatchInfoEntry& patch);

// [code]: guest memory a patch reserves for its code, the offsets of the
// symbols in it and the entries that fill it ("name+0x10").
struct PatchCode {
  uint32_t size = 0;  // 0: its file couldn't be read.
  std::map<std::string, uint32_t> symbols;
  std::vector<PatchDataEntry> entries;
};
inline constexpr uint32_t kMaxCodeSize = 16 << 20;

struct PatchFileEntry {
  uint32_t title_id;
  std::string BuildName(std::optional<uint64_t> hash) const;
  std::string title_name;
  std::string filename;
  bool bundled = false;  // One of the app's own files.
  std::vector<uint64_t> hashes;
  std::vector<uint32_t> title_ids;
  std::map<std::string, std::vector<uint64_t>> builds;
  std::map<std::string, std::string> build_modules;  // A build that is a DLL.
  bool IsForOtherModule(const PatchInfoEntry& patch) const {
    if (patch.builds.empty()) {
      return !builds.empty() &&
             std::ranges::all_of(builds, [this](const auto& build) {
               return build_modules.contains(build.first);
             });
    }
    return std::ranges::all_of(patch.builds, [this](const std::string& b) {
      return build_modules.contains(b);
    });
  }
  std::vector<PatchUnavailable> unavailable;
  std::vector<PatchInfoEntry> patch_info;
  std::string scene_toml;  // [scene], for gpu::SceneInfo::Read.
  PatchHud hud = {};
  std::string effects_toml;  // [[picture]] and [[effect]].
  std::optional<PatchPicture> picture;
  std::vector<PatchSymbolDef> symbols;
  std::map<std::string, PatchCode> code;
};

enum class PatchDataType {
  kBE8,
  kBE16,
  kBE32,
  kBE64,
  kF32,
  kF64,
  kString,
  kU16String,
  kByteArray
};

struct PatchData {
  uint8_t size;
  PatchDataType type;

  PatchData(uint8_t size_, PatchDataType type_) : size(size_), type(type_) {};
};

class PatchDB {
 public:
  explicit PatchDB(std::filesystem::path patches_dir);
  ~PatchDB();

  PatchFileEntry ReadPatchFromString(const std::string& filename,
                                     std::string_view toml_content) const;

  // The files for any module or version of the title.
  std::vector<PatchFileEntry> GetTitleFiles(uint32_t title_id);
  std::vector<PatchFileEntry> GetTitlePatches(
      const uint32_t title_id, const std::optional<uint64_t> hash);

  // The user's patches folder, where their copies and loose files are.
  const std::filesystem::path& patches_dir() const { return patches_dir_; }

 private:
  void ReadHashes(PatchFileEntry& patch_entry,
                  const toml::node* patch_toml_fields) const;
  bool ReadCode(std::string_view filename, const std::string& file,
                const std::string& name, PatchCode& code) const;
  bool ReadSymbols(PatchFileEntry& patch_file,
                   const toml::table& symbols) const;
  void ReadPatchHeader(PatchInfoEntry& patch_info,
                       const toml::table* patch_fields) const;
  bool ReadPatchData(std::vector<PatchDataEntry>& patch_data,
                     const std::pair<std::string, PatchData> data_type,
                     const toml::table* patch_fields) const;

  const std::map<std::string, PatchData> patch_data_types_size_ = {
      {"string", PatchData(0, PatchDataType::kString)},
      {"u16string", PatchData(0, PatchDataType::kU16String)},
      {"array", PatchData(0, PatchDataType::kByteArray)},
      {"f64", PatchData(sizeof(uint64_t), PatchDataType::kF64)},
      {"f32", PatchData(sizeof(uint32_t), PatchDataType::kF32)},
      {"be64", PatchData(sizeof(uint64_t), PatchDataType::kBE64)},
      {"be32", PatchData(sizeof(uint32_t), PatchDataType::kBE32)},
      {"be16", PatchData(sizeof(uint16_t), PatchDataType::kBE16)},
      {"be8", PatchData(sizeof(uint8_t), PatchDataType::kBE8)}};

  std::filesystem::path patches_dir_;
};

// One game's patch file, from the embedded bundle or from the patches
// directory, named relative to it: "<game>/<game>.patch.toml", or any other
// "<name>.patch.toml" in a game folder or at the top.
struct PatchSourceFile {
  std::string filename;
  std::string toml_content;
  PatchFileEntry entry;
  bool in_folder = false;  // From the patches folder, not the app's own.
};

// The folder in the storage root that holds the user's patch files. A Mac
// shares its storage root with Xenia Edge, whose patch files are its own, so
// there the app keeps a folder of its own beside Edge's and never reads Edge's.
#if XE_PLATFORM_MACCATALYST
inline constexpr std::string_view kPatchesFolderName = "xenios-patches";
#else
inline constexpr std::string_view kPatchesFolderName = "patches";
#endif

// The patch files of |title_id|: the bundled ones, each replaced whole by a
// file of the same name in |patches_dir| (in its game folder or at the top),
// then the other files there for games the app has no file of; with the
// user's switches (SaveSwitch) over them.
std::vector<PatchSourceFile> EnumeratePatchesForTitle(
    const std::filesystem::path& patches_dir, uint32_t title_id);

// Merges two versions of one patch file, pairing patches by name. A pair keeps
// |base|'s patch, with |extra|'s is_enabled when |keep_extra_enabled|.
// |extra|'s unpaired patches are added after |base|'s. Nothing comes back when
// either file doesn't parse into one block per patch.
std::optional<std::string> MergePatchFiles(std::string_view base,
                                           std::string_view extra,
                                           bool keep_extra_enabled);

// A file in the patches the app carries, such as "halo_3.patch.toml", or
// nothing.
std::string ReadBundledPatchFile(std::string_view name);

// The game-patches repository's page for a new "version support" issue,
// filled in: the game's title, its title ID, the module hash of the version
// running, the file's name for that version if it has one, and the patches
// that weren't for it. Nothing else goes in.
std::string VersionSupportURL(std::string_view title_name, uint32_t title_id,
                              uint64_t module_hash, std::string_view build,
                              const std::vector<std::string>& patches);

// The game's title (title_name), else the filename with the "<title id> - "
// prefix and ".patch.toml" suffix trimmed.
std::string PatchDisplayName(const PatchSourceFile& file);

// Whether a patch is on as its switch shows it: is_enabled, or for a patch that
// turns on by itself (aspect_auto), aspect_auto. Such a patch keeps
// is_enabled = false so that emulators without aspect_auto leave it off.
bool IsPatchSwitchOn(const PatchInfoEntry& patch);

// Saves the user's switch of the patches named |patch| of |file| ("halo_3.
// patch.toml") in switches.toml in |patches_dir|, by file and patch name.
bool SaveSwitch(const std::filesystem::path& patches_dir, std::string_view file,
                std::string_view patch, bool on);

// [[patch.asm]] blocks to [[patch.be32]] entries, as game-patches' tools do.
bool ExpandAsmBlocks(toml::table& patch, std::string* error);

}  // namespace patcher
}  // namespace xe

#endif  // XENIA_PATCH_LOADER_H_
