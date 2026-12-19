/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_PATCHER_H_
#define XENIA_PATCHER_H_

#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <vector>

#include "xenia/memory.h"
#include "xenia/patcher/patch_code.h"
#include "xenia/patcher/patch_db.h"

namespace xe {
namespace patcher {

class Patcher {
 public:
  // What the patches in use ask of the emulator for the running title
  // (PatchInfoEntry).
  struct TitleOptions {
    bool lifts_refresh_cap = false;
    bool metalfx = false;
    bool operator==(const TitleOptions&) const = default;
  };

  // How the emulator follows the running title's patches. Called with the
  // patcher's lock held.
  class Delegate {
   public:
    virtual ~Delegate() = default;
    // When a title starts, with whether one of its patches in use asks for
    // the extended EDRAM. Returns whether the title gets it, which decides
    // between the entries such a patch has for either size.
    virtual bool SetUpExtendedEdram(bool needed) = 0;
    // When a title starts, with its file's [scene] table (PatchFileEntry::
    // scene_toml), empty for most.
    virtual void SetScene(std::string_view scene_toml) = 0;
    // When a title starts, with where its HUD is (PatchFileEntry::hud).
    virtual void SetHud(const PatchHud& hud) = 0;
    // After it, with the [[effect]] tables of the file whose patches in use
    // turn effects on, and their names; both empty for none.
    virtual void SetEffects(std::string_view effects_toml,
                            const std::vector<std::string>& wanted) = 0;
    // When a title starts, before its code is compiled, and again if a patch
    // of a module it loads later asks for more.
    virtual void SetOptions(const TitleOptions& options) = 0;
    // With the ratio the title now draws at (0 = its own) whenever it
    // changes. The presenter shows the frame at that ratio.
    virtual void OnFillAspect(double aspect) = 0;
    // When a running title was asked for another picture size.
    virtual void OnPictureSizeRequest() = 0;
    // Places a patch's code: |size| bytes of guest memory at or above |near|
    // and within a branch's reach of it (32 MB), that guest code can run
    // from, named |name| for the debugger and the log. Returns its address,
    // or 0.
    virtual uint32_t AllocateCode(uint32_t near, uint32_t size,
                                  const std::string& name) = 0;
  };

  explicit Patcher(std::filesystem::path patches_dir);

  void SetDelegate(Delegate* delegate);

  // |aspect| is the ratio aspect entries are written for (0 = the game's own).
  // In a patch with sides, |fit| says which side is in use and |start| is the
  // shape of the screen the title started on; |first| is false when the patch
  // is written again for a changed screen.
  void ApplyPatch(Memory* memory, const PatchInfoEntry* patch,
                  double aspect = 0.0, bool fit = false, double start = 0.0,
                  bool first = true);
  // |image_base| and |image_size| are the module's image, which patches that
  // find their places by pattern search. For a secondary module whose hash
  // is unknown, |module_path| scopes the search to its declared patches.
  void ApplyPatchesForTitle(Memory* memory, const uint32_t title_id,
                            const std::optional<uint64_t> hash,
                            bool is_title_module = true,
                            uint32_t image_base = 0, uint32_t image_size = 0,
                            std::string_view module_path = {});

  // Reads the guest bytes at an address that patch checks compare, or gives
  // null where there are none.
  using ReadBytes =
      std::function<const uint8_t*(uint32_t address, uint32_t size)>;

  // The checks ApplyPatchesForTitle makes on a module before it writes
  // anything, on |image| (the module as it loads) and without writing or
  // logging: how each patch of the title would fare. |extended_edram| is
  // whether the title gets the extended EDRAM. For a copy of a game that isn't
  // running. A patch with code counts as placed: where its code gets memory
  // is known only when the game runs.
  std::vector<PatchApplyState> CheckPatches(uint32_t title_id,
                                            std::optional<uint64_t> hash,
                                            const PatchImage& image,
                                            bool is_title_module,
                                            bool extended_edram,
                                            std::string_view module_path = {});

  // Whether one of the title's patches in use asks for the extended EDRAM, at
  // the title's Picture setting: what NotifyTitleStart asks the delegate for.
  bool NeedsExtendedEdram(uint32_t title_id);

  // The patch files, to read them.
  PatchDB& patch_db() { return *patch_db_; }

  bool IsAnyPatchApplied() { return is_any_patch_applied_; }

  // Width / height of the area the game is shown in (window or screen), for
  // screen_fill_aspect = auto. The running title's screen-fill patches follow
  // it at once; games that read the values every frame adapt live.
  void SetDisplayAspect(double aspect);

  // Called when a module is unloaded, with the memory it was in: its
  // screen-fill patches no longer follow the screen, as another module can take
  // its place.
  void ForgetFillPatches(uint32_t address, uint32_t length);

  // Whether the running title's picture size can change while it runs.
  bool HasPictureSizes();

  // Follows a change of the picture size (cvar screen_fill_detail). A running
  // title whose patch can take it live (PatchInfoEntry::size_request) draws its
  // next frame at the new size, others from their next start.
  void UpdatePictureSize();

  // How each patch of the running title fared on its build, by file and patch
  // name (one entry for patches of the same name for different builds).
  std::vector<PatchApplyState> PatchStates();

  // Called when a title's module is patched, with that list. The app shows
  // it, and tells the user about what they have on that can't apply.
  void SetPatchStateHandler(
      std::function<void(const std::vector<PatchApplyState>&)> handler);

  // Whether the running title has a screen-fill patch that is in use.
  bool HasFillPatches();

  // Whether the running title was started with the extended EDRAM, which is
  // for patches that make it draw a larger frame than the console could.
  bool UsesExtendedEdram();

  // The picture size screen-fill patches that have several draw at now.
  PatchPictureSize PictureSize();

  // The running title's Picture setting, for the app.
  struct PictureState {
    std::optional<PatchPicture> setting;
    std::string alternative;  // A size patch on in its place.
    PatchPictureSize level = PatchPictureSize::kOriginal;  // Drawn at now.
    // What "auto" draws at, why, and the largest level the memory holds.
    PatchPictureSize automatic = PatchPictureSize::kOriginal;
    enum class Why { kDevice, kGpu, kMemory } why = Why::kDevice;
    PatchPictureSize memory_max = PatchPictureSize::kHigh;
    bool live = false;     // Quality changes while the game runs.
    bool filling = false;  // Screen: Fill is in use now.
    bool extended_edram = false;
  };
  PictureState Picture();
  // What "auto" draws at on this device, for every title: |automatic|, but
  // Medium where High draws more than |high_pixel_budget| pixels (0: no limit),
  // and never above |memory_max|, the largest level its memory holds.
  static void SetPictureLimits(PatchPictureSize automatic,
                               PatchPictureSize memory_max,
                               double high_pixel_budget);

 private:
  // The module being patched.
  struct ModuleInfo {
    uint32_t title_id;
    std::optional<uint64_t> hash;
    bool is_title_module;
    uint32_t image_base;
    uint32_t image_size;
    // Checks only: nothing is logged, and code isn't given memory.
    bool quiet = false;
    std::string_view path;
  };
  // A file's symbols found in the module, and its build's name in the file.
  struct FileSymbols {
    PatchSymbols symbols;
    SymbolFailures failures;
    std::string build;
    bool unlisted = false;  // No known hash. Resolve by pattern only.
  };
  // Clears the running title's fill patches and tells the delegate what its
  // files ask of the EDRAM, the scene and the HUD. Needs mutex_.
  void NotifyTitleStart(uint32_t title_id,
                        const std::vector<PatchFileEntry>& files);
  // Tells the delegate what the patches in use ask of the emulator. Needs
  // mutex_.
  void NotifyEffects(const std::vector<PatchFileEntry>& files);
  void NotifyOptions(const std::vector<PatchFileEntry>& files,
                     bool is_title_module);
  // Whether |patch| can apply to the module, all of it, before anything is
  // written; clears it if not. Its state, or none for a patch that isn't the
  // module's.
  std::optional<PatchApplyState> CheckPatch(const ReadBytes& read,
                                            const PatchFileEntry& file,
                                            PatchInfoEntry& patch,
                                            const FileSymbols& found,
                                            const ModuleInfo& module);
  // CheckPatch for each patch of |files| on |image|, which |read| reads,
  // after dropping their entries for the other EDRAM size, keeping one
  // variant of each name. Gives each file's symbols in |found|, and in
  // |state_of| the index in the result of each patch's state, or -1.
  std::vector<PatchApplyState> CheckFiles(
      std::vector<PatchFileEntry>& files, const ModuleInfo& module,
      const PatchImage& image, const ReadBytes& read, bool extended_edram,
      std::vector<FileSymbols>& found, std::vector<std::vector<int>>& state_of);
  // Whether a patch in use of |all_files| asks for the extended EDRAM at the
  // picture |size|. Needs mutex_.
  bool NeedsExtendedEdram(const std::vector<PatchFileEntry>& all_files,
                          PatchPictureSize size) const;
  // Writes the patches that passed CheckPatch, and keeps the screen-fill ones
  // for UpdateFill. Needs mutex_.
  void WritePatches(Memory* memory, const std::vector<PatchFileEntry>& files,
                    const std::vector<FileSymbols>& found,
                    const ModuleInfo& module,
                    const std::vector<std::vector<int>>& state_of,
                    std::vector<PatchApplyState>& states);
  // The ratio screen-fill patches should target now, or 0 for none.
  double TargetAspect() const;
  // Writes the screen-fill patches for the current target and tells the
  // listener when the title's ratio changes. Needs mutex_.
  void UpdateFill();
  // The list of |patch|'s values at the current picture size, for its
  // size_request: a guest address, or 0. Made once for each size. Needs mutex_.
  uint32_t PictureSizeList(const PatchInfoEntry& patch);
  // For the running title's Picture setting, or |picture|'s.
  PatchPictureSize ChosenPictureSize() const;
  PatchPictureSize ChosenPictureSize(const PatchPicture* picture) const;
  PatchPictureSize AutomaticPictureSize(PictureState::Why* why = nullptr) const;
  PatchPictureSize AutomaticPictureSize(const PatchPicture* picture,
                                        PictureState::Why* why) const;
  // UpdatePictureSize. Needs mutex_.
  void SendPictureSize();

  PatchDB* patch_db_;
  bool is_any_patch_applied_;

  std::mutex mutex_;
  double display_aspect_ = 0.0;
  Memory* memory_ = nullptr;
  // A screen-fill patch of the running title: the ratio it was last written
  // for (0 = not written), and for one with sides whether its fit side is in
  // use and the shape of the screen the title started on (0 = not started).
  struct Fill {
    PatchInfoEntry patch;
    double written = 0.0;
    bool fit = false;
    double start = 0.0;
  };
  std::vector<Fill> fills_;
  double fill_aspect_ = 0.0;
  PatchPictureSize picture_size_ = PatchPictureSize::kHigh;
  // The running title's Picture setting, and the size patch on in its place.
  std::optional<PatchPicture> picture_;
  std::string picture_alternative_;
  // By guest address of the size_request and size.
  std::map<std::pair<uint32_t, PatchPictureSize>, uint32_t> size_lists_;
  Delegate* delegate_ = nullptr;
  std::function<void(const std::vector<PatchApplyState>&)> state_handler_;
  std::vector<PatchApplyState> patch_states_;
  TitleOptions options_;
  // Whether the running title has the extended EDRAM.
  bool extended_edram_ = false;
};

}  // namespace patcher
}  // namespace xe
#endif
