/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */
#include "xenia/patcher/patcher.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <utility>

#include "third_party/fmt/include/fmt/ranges.h"
#include "xenia/base/byte_order.h"
#include "xenia/base/cvar.h"
#include "xenia/base/logging.h"
#include "xenia/base/platform.h"
#include "xenia/base/utf8.h"

DEFINE_string(screen_fill_detail, "auto",
              "The size of the picture a game draws with a screen-fill patch "
              "that enlarges it. auto: what the device runs well, high where "
              "the app doesn't say. high: the largest the patch has. medium: "
              "a smaller one that's quicker to draw. original: the console's "
              "own. Applies while the game runs where the patch can do that, "
              "or when the game next starts.",
              "General");

DEFINE_string(screen_fill_aspect, "auto",
              "Screen-fill patches fit a game's view to a screen wider or "
              "narrower than 16:9. auto: match the screen or window. off: "
              "never. W:H (such as 19.5:9): always use this ratio.",
              "General");

namespace xe {
namespace patcher {

namespace {

// Within this fraction of the game's ratio the screen counts as the same.
constexpr double kMinChange = 0.01;

// Bytes for |entry| when the game is widened by k = |aspect| / base.
std::vector<uint8_t> AspectBytes(const PatchDataEntry& entry, double aspect,
                                 double base) {
  const double k = aspect / base;
  const double v = entry.aspect_value;
  double out = v;
  switch (entry.aspect_kind) {
    case PatchAspectKind::kRatio:
      out = aspect;
      break;
    case PatchAspectKind::kScale:
      out = v * k + entry.aspect_add;
      break;
    case PatchAspectKind::kInverse:
      out = v / k + entry.aspect_add;
      break;
    case PatchAspectKind::kNone:
      break;
  }
  std::vector<uint8_t> bytes(entry.data.alloc_size);
  auto put = [&bytes](auto value) {
    value = xe::byte_swap(value);
    std::memcpy(bytes.data(), &value, sizeof(value));
  };
  switch (entry.data.alloc_size) {
    case 2:
      put(static_cast<uint16_t>(std::lround(out)));
      break;
    case 4:
      if (entry.aspect_is_float) {
        put(static_cast<float>(out));
      } else {
        put(static_cast<uint32_t>(std::lround(out)));
      }
      break;
    case 8:
      put(out);
      break;
  }
  return bytes;
}

// On an unknown DLL even a patch used only at the other EDRAM size
// must match before it can be reported as available. In that case
// leave its entries for the check and return false to suppress all writes.
bool SelectEdramEntries(PatchInfoEntry& patch, bool extended_edram,
                        bool unlisted_module) {
  const PatchEdram other =
      extended_edram ? PatchEdram::kStandard : PatchEdram::kExtended;
  // The entries can't be assigned (const members), so the kept ones are copied.
  std::vector<PatchDataEntry> kept;
  for (const PatchDataEntry& entry : patch.patch_data) {
    if (entry.edram != other) {
      kept.push_back(entry);
    }
  }
  if (unlisted_module && kept.empty()) {
    return false;
  }
  patch.patch_data.swap(kept);
  return true;
}

// The ratio from which the native side of a patch with sides is used.
double NativeFrom(const PatchInfoEntry& patch) {
  return std::max(patch.aspect_native_min,
                  patch.aspect_base * (1.0 + kMinChange));
}

// Patcher::SetPictureLimits, for every title.
std::atomic<PatchPictureSize> picture_automatic = PatchPictureSize::kHigh;
std::atomic<PatchPictureSize> picture_memory_max = PatchPictureSize::kHigh;
std::atomic<double> picture_pixel_budget = 0.0;

}  // namespace

PatchPictureSize Patcher::AutomaticPictureSize(PictureState::Why* why) const {
  return AutomaticPictureSize(picture_ ? &*picture_ : nullptr, why);
}

PatchPictureSize Patcher::AutomaticPictureSize(const PatchPicture* picture,
                                               PictureState::Why* why) const {
  PictureState::Why reason = PictureState::Why::kDevice;
  PatchPictureSize size = picture_automatic;
  // High's pixels: the console's 1280x720 at High, widened with the screen.
  const double high = (picture ? picture->pixels[0] : 0.0) * 1280 * 720 *
                      std::max(1.0, TargetAspect() * 9.0 / 16.0);
  if (size == PatchPictureSize::kHigh && picture_pixel_budget > 0.0 &&
      high > picture_pixel_budget) {
    size = PatchPictureSize::kMedium;
    reason = PictureState::Why::kGpu;
  }
  // The larger of two levels is the smaller enum.
  if (picture_memory_max > size) {
    size = picture_memory_max;
    reason = PictureState::Why::kMemory;
  }
  if (why) {
    *why = reason;
  }
  return size;
}

PatchPictureSize Patcher::ChosenPictureSize() const {
  return ChosenPictureSize(picture_ ? &*picture_ : nullptr);
}

PatchPictureSize Patcher::ChosenPictureSize(const PatchPicture* picture) const {
  const std::string& size = cvars::screen_fill_detail;
  return size == "auto"       ? AutomaticPictureSize(picture, nullptr)
         : size == "medium"   ? PatchPictureSize::kMedium
         : size == "original" ? PatchPictureSize::kOriginal
                              : PatchPictureSize::kHigh;
}

double Patcher::TargetAspect() const {
  const std::string& mode = cvars::screen_fill_aspect;
  if (mode == "off" || mode.empty()) {
    return 0.0;
  }
  if (mode == "auto") {
    return display_aspect_;
  }
  double w = 0.0, h = 0.0;
  char colon = 0;
  if (std::sscanf(mode.c_str(), "%lf%c%lf", &w, &colon, &h) == 3 &&
      (colon == ':' || colon == 'x') && w > 0.0 && h > 0.0) {
    return w / h;
  }
  XELOGW("Patcher: screen_fill_aspect \"{}\" is not auto, off or W:H", mode);
  return 0.0;
}

Patcher::Patcher(std::filesystem::path patches_dir) {
  is_any_patch_applied_ = false;
  patch_db_ = new PatchDB(std::move(patches_dir));
}

void Patcher::SetDisplayAspect(double aspect) {
  std::lock_guard lock(mutex_);
  if (std::abs(aspect - display_aspect_) <= display_aspect_ * 0.002) {
    return;
  }
  display_aspect_ = aspect;
  UpdateFill();
  // "auto" can depend on the screen's shape (a wider one draws more).
  if (cvars::screen_fill_detail == "auto") {
    SendPictureSize();
  }
}

void Patcher::SetDelegate(Delegate* delegate) {
  std::lock_guard lock(mutex_);
  delegate_ = delegate;
}

bool Patcher::HasPictureSizes() {
  std::lock_guard lock(mutex_);
  return std::ranges::any_of(fills_, [](const Fill& fill) {
    return fill.patch.size_request && fill.written != 0.0;
  });
}

void Patcher::UpdatePictureSize() {
  std::lock_guard lock(mutex_);
  SendPictureSize();
}

void Patcher::SendPictureSize() {
  const PatchPictureSize size = ChosenPictureSize();
  if (size == picture_size_ || !memory_) {
    return;
  }
  // A level that needs the 40 MB EDRAM waits for the next start of a title that
  // was started without it.
  if (picture_ && !extended_edram_ &&
      picture_->edram & PictureBit(picture_->Effective(size))) {
    return;
  }
  picture_size_ = size;
  for (const Fill& fill : fills_) {
    const PatchInfoEntry& patch = fill.patch;
    // One that's not in use gets the new values when it's first written.
    if (!patch.size_request || fill.written == 0.0) {
      continue;
    }
    const uint32_t list = PictureSizeList(patch);
    if (!list) {
      continue;
    }
    XELOGI("Patcher: {} picture for patch {}",
           size == PatchPictureSize::kHigh     ? "high"
           : size == PatchPictureSize::kMedium ? "medium"
                                               : "original",
           patch.patch_name);
    if (delegate_) {
      delegate_->OnPictureSizeRequest();
    }
    // Last: the list has to be there for a title that sees it.
    std::atomic_thread_fence(std::memory_order_release);
    *memory_->TranslateVirtual<xe::be<uint32_t>*>(patch.size_request) = list;
  }
}

uint32_t Patcher::PictureSizeList(const PatchInfoEntry& patch) {
  uint32_t& list = size_lists_[{patch.size_request, picture_size_}];
  if (list) {
    return list;
  }
  std::vector<xe::be<uint32_t>> words(1);
  for (const PatchDataEntry& entry : patch.patch_data) {
    // What's for the start only is the title's own from then on.
    if (!entry.HasSizes() || entry.aspect_at_start) {
      continue;
    }
    uint32_t value;
    std::memcpy(&value, entry.ForSize(picture_size_).data(), sizeof(value));
    words.emplace_back(entry.address);
    words.emplace_back(xe::byte_swap(value));
  }
  if (words.size() == 1) {
    return 0;
  }
  words[0] = uint32_t(words.size() / 2);
  const uint32_t bytes = uint32_t(words.size() * sizeof(words[0]));
  list = memory_->SystemHeapAlloc(bytes);
  if (list) {
    std::memcpy(memory_->TranslateVirtual(list), words.data(), bytes);
  }
  return list;
}

void Patcher::ForgetFillPatches(uint32_t address, uint32_t length) {
  std::lock_guard lock(mutex_);
  std::erase_if(fills_, [&](const Fill& fill) {
    const bool gone = std::ranges::any_of(
        fill.patch.patch_data, [&](const PatchDataEntry& data) {
          return data.address - address < length;
        });
    if (gone) {
      XELOGI("Patcher: forgetting patch {}, its module was unloaded",
             fill.patch.patch_name);
    }
    return gone;
  });
}

bool Patcher::HasFillPatches() {
  std::lock_guard lock(mutex_);
  return !fills_.empty() && cvars::screen_fill_aspect == "auto";
}

bool Patcher::UsesExtendedEdram() {
  std::lock_guard lock(mutex_);
  return extended_edram_;
}

void Patcher::SetPictureLimits(PatchPictureSize automatic,
                               PatchPictureSize memory_max,
                               double high_pixel_budget) {
  picture_automatic = automatic;
  picture_memory_max = memory_max;
  picture_pixel_budget = high_pixel_budget;
}

Patcher::PictureState Patcher::Picture() {
  std::lock_guard lock(mutex_);
  PictureState state;
  state.setting = picture_;
  state.alternative = picture_alternative_;
  state.level = picture_ ? picture_->Effective(picture_size_) : picture_size_;
  state.automatic = AutomaticPictureSize(&state.why);
  state.memory_max = picture_memory_max;
  state.extended_edram = extended_edram_;
  for (const Fill& fill : fills_) {
    if (picture_ && fill.patch.patch_name == picture_->screen) {
      state.filling |= fill.written != 0.0;
      // Without the 40 MB EDRAM it can't go to the levels that need it.
      state.live |=
          fill.patch.size_request != 0 && (extended_edram_ || !picture_->edram);
    }
  }
  return state;
}

PatchPictureSize Patcher::PictureSize() {
  std::lock_guard lock(mutex_);
  return picture_size_;
}

std::vector<PatchApplyState> Patcher::PatchStates() {
  std::lock_guard lock(mutex_);
  return patch_states_;
}

void Patcher::SetPatchStateHandler(
    std::function<void(const std::vector<PatchApplyState>&)> handler) {
  std::lock_guard lock(mutex_);
  state_handler_ = std::move(handler);
}

namespace {
// The symbol |text| names: "name" in "name+0x10".
std::string_view SymbolName(std::string_view text) {
  std::string_view name = text.substr(0, text.find_first_of("+-", 1));
  while (!name.empty() && name.back() == ' ') {
    name.remove_suffix(1);
  }
  return name;
}

// What kind of failure |why| is, for the log and the opt-in report.
PatchFailure FailureOf(std::string_view why, const SymbolFailures& failures) {
  const auto it = failures.find(SymbolName(why));
  if (it == failures.end()) {
    return PatchFailure::kValue;
  }
  return it->second.is_ambiguous ? PatchFailure::kAmbiguous
                                 : PatchFailure::kSymbol;
}

std::string HexBytes(const uint8_t* bytes, size_t size) {
  return fmt::format("{:02X}", fmt::join(bytes, bytes + size, " "));
}

// For the user, where the exact reason is in the log.
std::string UserReason(uint32_t places) {
  return places > 1 ? fmt::format("game code changed at {} places", places)
                    : "game code changed";
}

bool IsFor(const PatchInfoEntry& patch, std::string_view build) {
  return patch.builds.empty() ||
         std::ranges::find(patch.builds, build) != patch.builds.end();
}

void ClearPatch(PatchInfoEntry& patch) {
  patch.is_enabled = false;
  patch.aspect_auto = false;
  patch.patch_data.clear();
  patch.expect_hashes.clear();
  patch.code.clear();
  patch.size_request = 0;
  patch.size_request_symbol.clear();
}

// Whether the game has what |patch| expects at each of its places, before
// anything is written. Returns how many places differ, the first in |first|.
uint32_t CountMismatches(const Patcher::ReadBytes& read,
                         const PatchInfoEntry& patch, std::string& first) {
  uint32_t mismatched = 0;
  auto game_bytes = [&read](uint32_t address, size_t size) {
    return read(address, uint32_t(size));
  };
  for (const PatchDataEntry& entry : patch.patch_data) {
    const std::vector<uint8_t>& expect = entry.expect;
    if (expect.empty()) {
      continue;
    }
    const uint8_t* have = game_bytes(entry.address, expect.size());
    bool same = have != nullptr;
    for (size_t i = 0; same && i < expect.size(); ++i) {
      const uint8_t mask =
          entry.expect_mask.empty() ? 0xFF : entry.expect_mask[i];
      same = ((have[i] ^ expect[i]) & mask) == 0;
    }
    if (!same && ++mismatched == 1) {
      std::string want = HexBytes(expect.data(), expect.size());
      for (size_t i = 0; i < entry.expect_mask.size(); ++i) {
        if (!entry.expect_mask[i]) {
          want.replace(i * 3, 2, "??");
        }
      }
      first = fmt::format(
          "{:08X} has {}, expected {}", entry.address,
          have ? HexBytes(have, expect.size()) : std::string("nothing"), want);
    }
  }
  for (const PatchExpectHash& hash : patch.expect_hashes) {
    const uint8_t* have = game_bytes(hash.address, hash.size);
    if ((!have || std::ranges::find(hash.sha256s, Sha256({have, hash.size})) ==
                      hash.sha256s.end()) &&
        ++mismatched == 1) {
      first = fmt::format("{:08X}, {} bytes, has other code than expected",
                          hash.address, hash.size);
    }
  }
  return mismatched;
}

// Adds the addresses of |patch|'s code blocks to |symbols|, each where |place|
// puts it from |near| (0: no memory), and the symbols in them. Empty, or why
// not.
using PlaceCode = std::function<uint32_t(uint32_t near, const std::string& name,
                                         const PatchCode& code)>;
std::string AddCode(const PatchFileEntry& file, const PatchInfoEntry& patch,
                    uint32_t near, const PlaceCode& place,
                    PatchSymbols& symbols) {
  for (const std::string& name : patch.code) {
    const auto it = file.code.find(name);
    if (it == file.code.end() || !it->second.size) {
      return "no [code] " + name;
    }
    const uint32_t base = place(near, name, it->second);
    if (!base) {
      return fmt::format("no guest memory for {} bytes", it->second.size);
    }
    // A name of the file's may not move into the code.
    bool fresh = symbols.emplace(name, base).second;
    for (const auto& [symbol, offset] : it->second.symbols) {
      fresh &= symbols.emplace(symbol, base + offset).second;
    }
    if (!fresh) {
      return fmt::format("code {}: a name in it is also defined elsewhere",
                         name);
    }
    near = base + it->second.size;
  }
  return {};
}

// Whether every entry placed in a code block ("name+0x10") is inside it.
bool InsideCode(const PatchFileEntry& file, const PatchInfoEntry& patch,
                const PatchSymbols& symbols) {
  for (const std::string& name : patch.code) {
    const PatchCode& code = file.code.at(name);
    const uint64_t base = symbols.at(name).bits;
    for (const PatchDataEntry& data : patch.patch_data) {
      const std::string_view head = SymbolName(data.symbol);
      if ((head == name || code.symbols.contains(std::string(head))) &&
          (data.address < base ||
           data.address + data.data.alloc_size > base + code.size)) {
        return false;
      }
    }
  }
  return true;
}

}  // namespace

void Patcher::NotifyTitleStart(uint32_t title_id,
                               const std::vector<PatchFileEntry>& files) {
  fills_.clear();
  size_lists_.clear();
  options_ = {};
  // The EDRAM and the scene are set up once, so what a file for a module that
  // isn't loaded yet says about them counts too.
  const std::vector<PatchFileEntry> all_files =
      patch_db_->GetTitleFiles(title_id);
  picture_.reset();
  picture_alternative_.clear();
  for (const PatchFileEntry& file : all_files) {
    if (file.picture && !picture_) {
      picture_ = file.picture;
    }
  }
  picture_size_ = ChosenPictureSize();
  if (picture_) {
    static const char* const kLevels[] = {"high", "medium", "original"};
    XELOGI("Patcher: picture {}, setting {}, auto {} (High {:.2f}x the pixels)",
           kLevels[int(picture_size_)], cvars::screen_fill_detail,
           kLevels[int(AutomaticPictureSize())], picture_->pixels[0]);
  }
  for (const PatchFileEntry& file : all_files) {
    for (const PatchInfoEntry& patch : file.patch_info) {
      if (file.picture && patch.is_enabled &&
          std::ranges::count(file.picture->alternatives, patch.patch_name)) {
        picture_alternative_ = patch.patch_name;
      }
    }
  }
  extended_edram_ =
      delegate_ && delegate_->SetUpExtendedEdram(
                       NeedsExtendedEdram(all_files, picture_size_));
  if (!delegate_) {
    return;
  }
  std::string_view scene;
  PatchHud hud = {};
  for (const std::vector<PatchFileEntry>* list : {&files, &all_files}) {
    for (const PatchFileEntry& file : *list) {
      if (scene.empty()) {
        scene = file.scene_toml;
      }
      if (list == &all_files && hud == PatchHud{}) {
        hud = file.hud;
      }
    }
  }
  delegate_->SetScene(scene);
  delegate_->SetHud(hud);
}

void Patcher::NotifyEffects(const std::vector<PatchFileEntry>& files) {
  for (const PatchFileEntry& file : files) {
    std::vector<std::string> wanted;
    for (const PatchInfoEntry& patch : file.patch_info) {
      if (patch.is_enabled) {
        wanted.insert(wanted.end(), patch.effects.begin(), patch.effects.end());
      }
    }
    if (!wanted.empty()) {
      delegate_->SetEffects(file.effects_toml, wanted);
      return;
    }
  }
  delegate_->SetEffects({}, {});
}

void Patcher::NotifyOptions(const std::vector<PatchFileEntry>& files,
                            bool is_title_module) {
  const TitleOptions before = options_;
  for (const PatchFileEntry& file : files) {
    for (const PatchInfoEntry& patch : file.patch_info) {
      if (!patch.is_enabled && !(patch.aspect_auto && TargetAspect() > 0.0)) {
        continue;
      }
      options_.metalfx |= patch.metalfx;
      options_.lifts_refresh_cap |= patch.lifts_refresh_cap;
    }
  }
  // A later module's load tells the delegate only what it adds.
  if ((is_title_module || options_ != before) && delegate_) {
    delegate_->SetOptions(options_);
  }
}

bool Patcher::NeedsExtendedEdram(const std::vector<PatchFileEntry>& all_files,
                                 PatchPictureSize size) const {
  bool needed = false;
  for (const PatchFileEntry& file : all_files) {
    const PatchPicture* picture = file.picture ? &*file.picture : nullptr;
    for (const PatchInfoEntry& patch : file.patch_info) {
      // The Picture setting's screen patch needs it at some levels only.
      const bool screen = picture && patch.patch_name == picture->screen;
      uint8_t levels = 0;
      if (screen) {
        levels = PictureBit(picture->Effective(size));
        if (patch.size_request) {
          // The player can go to any level the memory holds while it runs, and
          // the EDRAM is only chosen at the start.
          for (int level = int(picture_memory_max.load());
               level < int(PatchPictureSize::kOriginal); ++level) {
            levels |= PictureBit(picture->Effective(PatchPictureSize(level)));
          }
        }
      }
      needed |=
          patch.extended_edram && (!screen || picture->edram & levels) &&
          (patch.is_enabled || (patch.aspect_auto && TargetAspect() > 0.0));
    }
  }
  return needed;
}

bool Patcher::NeedsExtendedEdram(uint32_t title_id) {
  const std::vector<PatchFileEntry> all_files =
      patch_db_->GetTitleFiles(title_id);
  std::lock_guard lock(mutex_);
  const PatchPicture* picture = nullptr;
  for (const PatchFileEntry& file : all_files) {
    if (file.picture && !picture) {
      picture = &*file.picture;
    }
  }
  return NeedsExtendedEdram(all_files, ChosenPictureSize(picture));
}

std::optional<PatchApplyState> Patcher::CheckPatch(const ReadBytes& read,
                                                   const PatchFileEntry& file,
                                                   PatchInfoEntry& patch,
                                                   const FileSymbols& found,
                                                   const ModuleInfo& module) {
  PatchApplyState state;
  state.title_id = module.title_id;
  state.file = file.filename;
  state.patch_name = patch.patch_name;
  state.bundled = file.bundled;
  state.wanted = patch.is_enabled || patch.aspect_auto;
  state.module_hash = module.hash.value_or(0);
  state.build = found.build;
  auto fail = [&](PatchFailure failure, const std::string& user,
                  const std::string& log) {
    ClearPatch(patch);
    state.status = PatchStatus::kNeedsUpdate;
    state.failure = failure;
    state.reason = user;
    state.why = log;
    return state;
  };
  const bool other_build = !patch.builds.empty() && !found.unlisted &&
                           (found.build.empty() || !IsFor(patch, found.build));
  if (!module.is_title_module && !found.unlisted &&
      ((patch.builds.empty() && found.build.empty()) || other_build)) {
    // A module of the title's other than its executable, such as a DLL, is a
    // build of the game's file too: another build's patches aren't for it,
    // nor those for any build when the file doesn't know it.
    ClearPatch(patch);
    return std::nullopt;
  }
  if (module.is_title_module &&
      (other_build || patch.builds.empty() || found.unlisted) &&
      file.IsForOtherModule(patch)) {
    // A DLL's patch: applied, and checked, when that module loads.
    ClearPatch(patch);
    return std::nullopt;
  }
  if (other_build) {
    // Another build's variant of the patch: not this build's to apply.
    return fail(PatchFailure::kBuild,
                "no version of this patch for this version of the game",
                "no variant for this build");
  }
  if (patch.is_unreadable) {
    return fail(PatchFailure::kEntry, "the patch can't be read",
                "an entry in its file can't be read");
  }
  if (found.unlisted && patch.patch_data.empty()) {
    for (const std::string& name : patch.effect_requires) {
      const auto def =
          std::ranges::find(file.symbols, name, &PatchSymbolDef::name);
      if (def == file.symbols.end() || def->pattern.empty()) {
        return fail(PatchFailure::kEntry, "the patch can't be read",
                    fmt::format("no pattern for effect symbol {}", name));
      }
      if (!found.symbols.contains(name)) {
        const auto it = found.failures.find(name);
        const bool ambiguous =
            it != found.failures.end() && it->second.is_ambiguous;
        const auto failure =
            ambiguous ? PatchFailure::kAmbiguous : PatchFailure::kSymbol;
        return fail(failure, UserReason(1),
                    fmt::format("effect requires {}", name));
      }
    }
  }
  if (!module.image_size) {
    if (HasSymbolicAddresses(patch) || !patch.code.empty()) {
      if (state.wanted && !module.quiet) {
        XELOGW("Patcher: {} not applied: the module's image is unknown",
               patch.patch_name);
      }
      ClearPatch(patch);
    }
    return std::nullopt;
  }
  // Code blocks are placed after the image to check the patch, and given
  // memory once it is known to apply.
  std::string why;
  PatchSymbols symbols = found.symbols;
  const PatchInfoEntry unplaced = patch;
  const uint32_t near = module.image_base + module.image_size;
  why = AddCode(
      file, patch, near,
      [](uint32_t near, const std::string&, const PatchCode&) { return near; },
      symbols);
  if (!why.empty()) {
    return fail(PatchFailure::kEntry, "the patch's code file can't be read",
                why);
  }
  uint32_t failed = 0;
  if (!ResolveDataAddresses(patch, symbols, &why, found.build, &failed)) {
    const auto reason = found.failures.find(SymbolName(why));
    return fail(FailureOf(why, found.failures),
                UserReason(std::max(failed, 1u)),
                fmt::format("{}: {}", why,
                            reason != found.failures.end()
                                ? reason->second.why
                                : std::string("can't be worked out")));
  }
  if (found.unlisted && !module.is_title_module) {
    // Bound both the explicit writes and the optional live-size word to
    // this image. A symbol plus an offset could otherwise reach another DLL.
    const PatchImage bounds{nullptr, module.image_base, module.image_size};
    for (const auto& entry : patch.patch_data) {
      if (!bounds.Contains(entry.address, entry.data.alloc_size)) {
        return fail(PatchFailure::kEntry, UserReason(1),
                    "write outside module");
      }
    }
    for (const auto& hash : patch.expect_hashes) {
      if (!bounds.Contains(hash.address, hash.size)) {
        return fail(PatchFailure::kEntry, UserReason(1),
                    "check outside module");
      }
    }
    if (patch.size_request) {
      const auto* word = bounds.Contains(patch.size_request, 4)
                             ? read(patch.size_request, 4)
                             : nullptr;
      if (!word || patch.size_request % 4 || std::memcmp(word, "\0\0\0\0", 4)) {
        return fail(PatchFailure::kExpect, UserReason(1),
                    "no empty size request word in module");
      }
    }
  }
  if (!InsideCode(file, patch, symbols)) {
    return fail(PatchFailure::kEntry, "the patch can't be read",
                "an entry is outside its code");
  }
  std::string mismatch;
  if (const uint32_t mismatched = CountMismatches(read, patch, mismatch)) {
    return fail(PatchFailure::kExpect, UserReason(mismatched), mismatch);
  }
  if (state.wanted && module.is_title_module && !patch.code.empty() &&
      !module.quiet) {
    patch = PatchInfoEntry(unplaced);
    symbols = found.symbols;
    why = AddCode(
        file, patch, near,
        [&](uint32_t near, const std::string& name, const PatchCode& code) {
          const uint32_t base =
              delegate_ ? delegate_->AllocateCode(
                              near, code.size,
                              fmt::format("{:08X} {}", file.title_id, name))
                        : 0;
          XELOGI("Patcher: code {} at {:08X}, {} bytes", name, base, code.size);
          return base;
        },
        symbols);
    if (!why.empty() ||
        !ResolveDataAddresses(patch, symbols, &why, found.build)) {
      return fail(PatchFailure::kEdit, "the patch's code can't be placed", why);
    }
  }
  state.status = state.wanted ? PatchStatus::kApplied : PatchStatus::kOff;
  return state;
}

void Patcher::WritePatches(Memory* memory,
                           const std::vector<PatchFileEntry>& files,
                           const std::vector<FileSymbols>& found,
                           const ModuleInfo& module,
                           const std::vector<std::vector<int>>& state_of,
                           std::vector<PatchApplyState>& states) {
  for (size_t i = 0; i < files.size(); ++i) {
    const PatchFileEntry& file = files[i];
    for (size_t j = 0; j < file.patch_info.size(); ++j) {
      if (!file.patch_info[j].is_enabled && !file.patch_info[j].aspect_auto) {
        continue;
      }
      PatchInfoEntry patch = file.patch_info[j];
      // Code is for the title's executable. TODO(xenios-jp): a module key for
      // patches to a DLL.
      if (!patch.code.empty() && !module.is_title_module) {
        continue;
      }
      bool is_fill = patch.aspect_auto;
      for (const PatchDataEntry& data : patch.patch_data) {
        is_fill |= data.aspect_kind != PatchAspectKind::kNone;
      }
      if (!is_fill) {
        if (patch.is_enabled) {
          XELOGE("Patcher: Applying patch for: {}({:08X}) - {}",
                 file.title_name, file.title_id, patch.patch_name);
          ApplyPatch(memory, &patch);
        }
        continue;
      }
      if (!patch.is_enabled && !patch.aspect_auto) {
        continue;
      }
      // Writable from the start, so code compiled before the patch is first
      // needed doesn't fold the game's own values (see ApplyPatch).
      for (const PatchDataEntry& data : patch.patch_data) {
        if (data.aspect_kind == PatchAspectKind::kNone &&
            data.aspect_side == PatchAspectSide::kBoth && !data.HasSizes()) {
          continue;
        }
        if (xe::BaseHeap* heap = memory->LookupHeap(data.address)) {
          heap->Protect(data.address, uint32_t(data.data.alloc_size),
                        kMemoryProtectRead | kMemoryProtectWrite);
        }
      }
      if (patch.size_request) {
        if (xe::BaseHeap* heap = memory->LookupHeap(patch.size_request)) {
          heap->Protect(patch.size_request, sizeof(uint32_t),
                        kMemoryProtectRead | kMemoryProtectWrite);
          xe::store_and_swap<uint32_t>(
              memory->TranslateVirtual(patch.size_request), 0);
        }
      }
      fills_.push_back({std::move(patch)});
    }
  }
}

namespace {

// A bare name matches a leaf, a relative path matches complete trailing
// components. Game paths may use either slash and have a device prefix.
bool MatchesModule(std::string_view path, std::string_view declared) {
  if (declared.empty() || path.size() < declared.size()) {
    return false;
  }
  const size_t start = path.size() - declared.size();
  if (start && path[start - 1] != '/' && path[start - 1] != '\\') {
    return false;
  }
  std::string suffix(path.substr(start));
  std::ranges::replace(suffix, '\\', '/');
  return xe::utf8::equal_case(suffix, declared);
}

// GetTitlePatches already excludes fixed and unchecked image writes. A name
// limits which variants to try, never supplying a build's pinned addresses.
bool CanTryModule(const PatchFileEntry& file, const PatchInfoEntry& patch,
                  std::string_view path) {
  if (patch.patch_data.empty() || !patch.code.empty() ||
      std::ranges::any_of(patch.expect_hashes, [](const auto& hash) {
        return hash.symbol.empty() || !hash.builds.empty();
      })) {
    return false;
  }
  if (patch.builds.empty()) {
    // A single-module file may leave the build implicit.
    return file.builds.size() == 1 && file.build_modules.size() == 1 &&
           MatchesModule(path, file.build_modules.begin()->second);
  }
  return std::ranges::any_of(patch.builds, [&](const auto& build) {
    auto it = file.build_modules.find(build);
    return it != file.build_modules.end() && MatchesModule(path, it->second);
  });
}

}  // namespace

std::vector<PatchApplyState> Patcher::CheckFiles(
    std::vector<PatchFileEntry>& files, const ModuleInfo& module,
    const PatchImage& image, const ReadBytes& read, bool extended_edram,
    std::vector<FileSymbols>& found, std::vector<std::vector<int>>& state_of) {
  // Preserve the known-build path. On an unknown DLL, only consider
  // variants explicitly for this module, before scanning its image.
  found.assign(files.size(), {});
  for (size_t i = 0; i < files.size(); ++i) {
    found[i].build = files[i].BuildName(module.hash);
    found[i].unlisted = found[i].build.empty() &&
                        std::ranges::find(files[i].hashes, module.hash) ==
                            files[i].hashes.end();
    if (found[i].unlisted && !module.is_title_module) {
      auto& file = files[i];
      std::erase_if(file.patch_info, [&](const PatchInfoEntry& patch) {
        return !module.image_size || !CanTryModule(file, patch, module.path);
      });
    }
    if (module.image_size && !files[i].symbols.empty() &&
        !files[i].patch_info.empty()) {
      found[i].failures = ResolveSymbols(image, files[i].symbols,
                                         found[i].symbols, found[i].build);
    }
  }

  // Which patches can apply to this build is decided for all of them before
  // any is written, so that what one writes can't change another's checks.
  // A patch applies whole or not at all. The user is told, by state, which
  // didn't.
  std::vector<PatchApplyState> states;
  state_of.assign(files.size(), {});
  for (size_t i = 0; i < files.size(); ++i) {
    PatchFileEntry& file = files[i];
    state_of[i].assign(file.patch_info.size(), -1);
    std::vector<std::optional<PatchApplyState>> checked;
    const bool unlisted_module = found[i].unlisted && !module.is_title_module;
    for (PatchInfoEntry& patch : file.patch_info) {
      const bool active =
          SelectEdramEntries(patch, extended_edram, unlisted_module);
      checked.push_back(CheckPatch(read, file, patch, found[i], module));
      auto& state = checked.back();
      if (!active && state && state->failure == PatchFailure::kNone) {
        ClearPatch(patch);
        state->wanted = false;
        state->status = PatchStatus::kOff;
      }
    }
    // Several revisions may share a DLL name. Without a known build,
    // never let file order select between two successful variants.
    if (unlisted_module) {
      std::map<std::string, size_t> matches;
      for (const auto& state : checked) {
        if (state && state->failure == PatchFailure::kNone) {
          ++matches[state->patch_name];
        }
      }
      for (size_t j = 0; j < checked.size(); ++j) {
        auto& state = checked[j];
        if (state && matches[state->patch_name] > 1) {
          ClearPatch(file.patch_info[j]);
          state->status = PatchStatus::kNeedsUpdate;
          state->failure = PatchFailure::kAmbiguous;
          state->reason = "more than one patch variant matches";
          state->why = state->reason;
        }
      }
    }
    // The variants of a name are one patch: the first that fits is applied,
    // the others are silent. If none fits, one says why, a variant that was
    // tried before one for another build.
    for (size_t j = 0; j < checked.size(); ++j) {
      auto rank = [&](size_t k) {
        const auto& state = checked[k];
        return !state || state->patch_name != file.patch_info[j].patch_name ? 3
               : state->failure == PatchFailure::kNone                      ? 0
               : state->failure != PatchFailure::kBuild                     ? 1
                                                                            : 2;
      };
      size_t chosen = j;
      for (size_t k = 0; k < checked.size(); ++k) {
        chosen =
            rank(k) < rank(chosen) || (rank(k) == rank(chosen) && k < chosen)
                ? k
                : chosen;
      }
      if (chosen != j) {
        if (rank(j) == 0 && !module.quiet) {
          XELOGI(
              "Patcher: {} - {}: more than one variant fits this version; "
              "the first is applied",
              file.title_name, file.patch_info[j].patch_name);
        }
        ClearPatch(file.patch_info[j]);
        continue;
      }
      if (!checked[j]) {
        continue;
      }
      if (checked[j]->wanted && rank(j) > 0 && !module.quiet) {
        XELOGW("Patcher: {}({:08X}) - {} isn't applied to this version: {}",
               file.title_name, file.title_id, checked[j]->patch_name,
               checked[j]->why);
      }
      states.push_back(*checked[j]);
      state_of[i][j] = int(states.size()) - 1;
    }
    if (!module.is_title_module) {
      continue;
    }
    // What the file had no patch for on this module.
    for (const PatchUnavailable& gone : file.unavailable) {
      PatchApplyState& state = states.emplace_back();
      state.title_id = module.title_id;
      state.file = file.filename;
      state.patch_name = gone.name;
      state.wanted = gone.wanted;
      state.module_hash = module.hash.value_or(0);
      state.status = PatchStatus::kNeedsUpdate;
      state.failure = PatchFailure::kBuild;
      state.reason = "game code changed";
      if (gone.wanted && !module.quiet) {
        XELOGW(
            "Patcher: {}({:08X}) - {} isn't applied: this version of the "
            "game isn't one the file knows",
            file.title_name, file.title_id, gone.name);
      }
    }
  }

  return states;
}

std::vector<PatchApplyState> Patcher::CheckPatches(
    uint32_t title_id, std::optional<uint64_t> hash, const PatchImage& image,
    bool is_title_module, bool extended_edram, std::string_view module_path) {
  auto files = patch_db_->GetTitlePatches(title_id, hash);
  const ModuleInfo module{title_id,   hash, is_title_module, image.base,
                          image.size, true, module_path};
  const ReadBytes read = [&image](uint32_t address, uint32_t size) {
    return image.Contains(address, size) ? image.data + (address - image.base)
                                         : nullptr;
  };
  std::vector<FileSymbols> found;
  std::vector<std::vector<int>> state_of;
  return CheckFiles(files, module, image, read, extended_edram, found,
                    state_of);
}

void Patcher::ApplyPatchesForTitle(Memory* memory, const uint32_t title_id,
                                   const std::optional<uint64_t> hash,
                                   bool is_title_module, uint32_t image_base,
                                   uint32_t image_size,
                                   std::string_view module_path) {
  auto files = patch_db_->GetTitlePatches(title_id, hash);
  std::lock_guard lock(mutex_);
  const ModuleInfo module{title_id,   hash,  is_title_module, image_base,
                          image_size, false, module_path};
  if (is_title_module) {
    NotifyTitleStart(title_id, files);
  }

  memory_ = memory;

  const PatchImage image{
      image_size ? memory->TranslateVirtual(image_base) : nullptr, image_base,
      image_size};
  const ReadBytes read = [memory](uint32_t address, uint32_t size) {
    const bool is_there = memory->LookupHeap(address) != nullptr &&
                          memory->QueryRangeAccess(address, size) !=
                              xe::memory::PageAccess::kNoAccess;
    return is_there ? memory->TranslateVirtual<const uint8_t*>(address)
                    : nullptr;
  };
  std::vector<FileSymbols> found;
  std::vector<std::vector<int>> state_of;
  std::vector<PatchApplyState> states =
      CheckFiles(files, module, image, read, extended_edram_, found, state_of);

  NotifyOptions(files, is_title_module);
  if (is_title_module && delegate_) {
    NotifyEffects(files);
  }
  WritePatches(memory, files, found, module, state_of, states);
  if (is_title_module) {
    patch_states_ = std::move(states);
    if (state_handler_) {
      state_handler_(patch_states_);
    }
    XELOGI("Patcher: screen fill target aspect {:.4f} (display {:.4f})",
           TargetAspect(), display_aspect_);
  }
  UpdateFill();
}

void Patcher::UpdateFill() {
  const double target = TargetAspect();
  double fill = 0.0;
  for (Fill& f : fills_) {
    const PatchInfoEntry& patch = f.patch;
    bool has_fit = false;
    bool has_native = false;
    for (const PatchDataEntry& data : patch.patch_data) {
      has_fit |= data.aspect_side == PatchAspectSide::kFit;
      has_native |= data.aspect_side == PatchAspectSide::kNative;
    }
    const bool two_sided = has_fit || has_native;
    // With a fit side alone it is the one for every shape, the game's own
    // ratio too.
    const bool only_fit = has_fit && !has_native;
    // No target (fill turned off) stays none: the limits are for a screen.
    double aspect = target;
    if (aspect > 0.0 && patch.aspect_max > 0.0) {
      aspect = std::min(aspect, patch.aspect_max);
    }
    if (aspect > 0.0 && patch.aspect_min > 0.0) {
      aspect = std::max(aspect, patch.aspect_min);
    }
    bool fit = false;
    bool fits;
    if (two_sided) {
      // A patch with sides is written from the start and for every screen:
      // its code is only picked up from the start, and the game's own ratio
      // is one of the shapes it sets.
      fits = aspect > 0.0;
      if (fits) {
        // The native side is for the screen the game started on, when that
        // is wide enough for it. Every other shape, an upright one included,
        // is the fit side's.
        if (f.start == 0.0 && memory_) {
          f.start = aspect;
        }
        const double start = f.start;
        const bool own =
            std::abs(aspect / patch.aspect_base - 1.0) < kMinChange;
        const bool at_start = start >= NativeFrom(patch) &&
                              std::abs(aspect / start - 1.0) < 2.0 * kMinChange;
        if (only_fit || (has_fit && !own && (f.fit || !at_start))) {
          // Once in use the fit side stays for every shape but the game's
          // own: it takes every ratio, and a game need not come back cleanly
          // to a native wide picture from its other mode.
          fit = true;
        } else if (own) {
          // The game's own ratio is always the stock game.
          aspect = patch.aspect_base;
        } else if (!has_fit) {
          if (aspect < NativeFrom(patch)) {
            aspect = patch.aspect_base;
          }
        } else {
          aspect = start;
        }
      }
    } else {
      // A screen of about the game's own ratio needs no patch.
      fits = aspect > 0.0 &&
             std::abs(aspect / patch.aspect_base - 1.0) >= kMinChange;
    }
    if (!fits) {
      if ((!patch.is_enabled || two_sided) && f.written == 0.0) {
        continue;  // Not needed and never written.
      }
      // Turned on by hand, or written for an earlier ratio: the game's own
      // values.
      aspect = patch.aspect_base;
      fit = only_fit;
    }
    if ((aspect != f.written || fit != f.fit) && memory_) {
      XELOGI("Patcher: Applying patch {} (aspect {:.4f}{})", patch.patch_name,
             aspect, fit ? ", fit side" : "");
      ApplyPatch(memory_, &patch, aspect, fit, f.start, f.written == 0.0);
      f.written = aspect;
      f.fit = fit;
    }
    if (fits) {
      fill = aspect;
    }
  }
  if (fill != fill_aspect_) {
    fill_aspect_ = fill;
    if (delegate_) {
      delegate_->OnFillAspect(fill);
    }
  }
}

void Patcher::ApplyPatch(Memory* memory, const PatchInfoEntry* patch,
                         double aspect, bool fit, double start, bool first) {
  if (aspect <= 0.0) {
    aspect = patch->aspect_base;
  }
  const double fit_base = patch->aspect_fit_base > 0.0 ? patch->aspect_fit_base
                                                       : patch->aspect_base;
  for (const PatchDataEntry& patch_data_entry : patch->patch_data) {
    const PatchAspectSide side = patch_data_entry.aspect_side;
    const bool is_aspect =
        patch_data_entry.aspect_kind != PatchAspectKind::kNone;
    // What the game set up for the screen it started on is written once; the
    // game may change it itself afterwards.
    if (patch_data_entry.aspect_at_start && !first) {
      continue;
    }
    // Another picture size goes through the title's own code from then on.
    if (patch_data_entry.HasSizes() && patch->size_request && !first) {
      continue;
    }
    // A side's plain values are only written while that side is in use.
    if (!is_aspect && side != PatchAspectSide::kBoth &&
        (side == PatchAspectSide::kFit) != fit) {
      continue;
    }
    uint32_t old_address_protect = 0;
    uint8_t* address = memory->TranslateVirtual(patch_data_entry.address);
    xe::BaseHeap* heap = memory->LookupHeap(patch_data_entry.address);
    if (!heap) {
      continue;
    }

    heap->QueryProtect(patch_data_entry.address, &old_address_protect);

    heap->Protect(patch_data_entry.address,
                  (uint32_t)patch_data_entry.data.alloc_size,
                  kMemoryProtectRead | kMemoryProtectWrite);

    if (is_aspect) {
      const bool at_start = patch_data_entry.aspect_at_start && start > 0.0;
      double entry_aspect = at_start ? start : aspect;
      double base = patch->aspect_base;
      if (side == PatchAspectSide::kFit) {
        base = fit_base;
      } else if (side == PatchAspectSide::kNative) {
        // While the fit side is in use the native side rests at the game's
        // own ratio, but for what it sized at the start.
        if ((fit && !at_start) || entry_aspect < NativeFrom(*patch)) {
          entry_aspect = patch->aspect_base;
        }
      }
      if (patch_data_entry.aspect_lo > 0.0) {
        entry_aspect = std::max(entry_aspect, patch_data_entry.aspect_lo);
      }
      if (patch_data_entry.aspect_hi > 0.0) {
        entry_aspect = std::min(entry_aspect, patch_data_entry.aspect_hi);
      }
      const std::vector<uint8_t> bytes =
          AspectBytes(patch_data_entry, entry_aspect, base);
      std::memcpy(address, bytes.data(), bytes.size());
    } else {
      std::memcpy(address, patch_data_entry.ForSize(picture_size_).data(),
                  patch_data_entry.data.alloc_size);
    }

    // Restore previous protection. Values that change with the screen or the
    // picture size stay
    // writable: the JIT folds loads from read-only pages into constants, so a
    // value it folded would not follow a later display change.
    if (!is_aspect && side == PatchAspectSide::kBoth &&
        !patch_data_entry.HasSizes()) {
      heap->Protect(patch_data_entry.address,
                    (uint32_t)patch_data_entry.data.alloc_size,
                    old_address_protect);
    }

    is_any_patch_applied_ = true;
  }
}

}  // namespace patcher
}  // namespace xe
