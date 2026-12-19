/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_APP_COPY_PATCH_CHECK_H_
#define XENIA_APP_COPY_PATCH_CHECK_H_

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "xenia/patcher/patch_db.h"

namespace xe {
namespace patcher {
class Patcher;
}  // namespace patcher

namespace app {

// A copy's files, opened (copy_patch_check.cc).
class CopyFiles;

// Why a copy wasn't checked; the words for the user are the UI's.
enum class CopyCheckFailure {
  kNone,
  // The copy's files aren't there.
  kMissing,
  // The disc image, package or folder can't be opened.
  kUnreadable,
  // Its executable can't be read, or isn't one.
  kExecutableUnreadable,
  // The executable's pages don't match its headers: cut short or modified.
  kExecutableDamaged,
  // The title update the launch would pick doesn't apply.
  kUpdateFails,
  // Its version can't be known without loading it (it imports from a module
  // other than the kernel's inside the hashed code).
  kVersionUnknown,
};
// For logs and saved results: "missing" and so on.
std::string_view CopyCheckFailureName(CopyCheckFailure failure);
CopyCheckFailure CopyCheckFailureFromName(std::string_view name);

// Which version a copy of a game is and how its patches fare on it, worked out
// from the copy without running it: the module hash and patch states the
// launch would log.
struct CopyPatchCheck {
  CopyCheckFailure failure = CopyCheckFailure::kNone;
  // The executable the states are for, relative to the copy: default.xex, or
  // the module the patch files know when default.xex is a launcher or loads
  // the game as a DLL.
  std::string module;
  bool is_title_module = true;
  uint32_t title_id = 0;
  uint32_t version = 0;
  uint64_t module_hash = 0;
  // The title update the launch would apply (its package's name), or empty.
  std::string update;
  // The build's name in the title's patch files, or empty if none knows it.
  std::string build;
  std::vector<patcher::PatchApplyState> patches;

  bool checked() const { return failure == CopyCheckFailure::kNone; }
};

// A title update package's default.xexp (or the module's own update), with the
// package's name.
struct TitleUpdateData {
  std::string name;
  std::vector<uint8_t> xexp;
};

// Whether a title gets the extended EDRAM, given whether its patches in use
// ask for it (Patcher::Delegate::SetUpExtendedEdram).
using ExtendedEdramFn = std::function<bool(bool needed)>;

// The check of one executable, |xex|, named |module| relative to the copy, with
// the title's installed updates for it in the order they're listed. Picks and
// applies the update as the launch does.
CopyPatchCheck CheckExecutablePatches(patcher::Patcher& patcher,
                                      std::string_view module,
                                      std::span<const uint8_t> xex,
                                      std::span<const TitleUpdateData> updates,
                                      const ExtendedEdramFn& extended_edram);
// A file's name, size and last write, as a folder listing gives them.
struct FileStamp {
  std::string name;
  uint64_t size = 0;
  uint64_t write_time = 0;
};

// What a copy's check depends on, read without reading any executable whole:
// what the key its result is kept under is made of (copy_patch_store.h).
struct CopyCheckInputs {
  // The copy: a folder's executables and declared modules, or the image or
  // package file and the files of its .data folder.
  std::vector<FileStamp> copy;
  // A digest of the executable's security info (the digests of its headers
  // and of each of its pages); 0 if it can't be read.
  uint64_t security = 0;
  uint32_t title_id = 0;
  uint8_t disc_number = 0;
  uint8_t disc_count = 0;
  // The title's title updates in the content folder: every file of them.
  std::vector<FileStamp> updates;
  // A digest of the title's patch files: the caller's (PatchFilesDigest).
  uint64_t patch_files = 0;
  // The copy as opened to read them, for its check to read on: on a network
  // share each open is a wait for the server.
  std::shared_ptr<const CopyFiles> files;
  bool is_folder_xex = false;
};

// Reads the inputs of |copy|'s check: listings, and the executable's headers
// only. Blocks; never fails (what can't be read is left empty).
CopyCheckInputs ReadCopyCheckInputs(const std::filesystem::path& copy,
                                    const std::filesystem::path& content_root,
                                    patcher::Patcher* patcher = nullptr);

// The check of a copy: a game's folder or its default.xex, a disc image or a
// package. |content_root| is the profile-less content folder updates are
// installed in (content/0000000000000000), or empty. Reads at most a few
// executables. A read of a drive that stops answering blocks it, so a caller
// that has to answer in time runs it on a thread of its own and stops waiting.
// Memory: the copy's executable file, then its image (an update is applied to
// it in place), one module at a time.
// |inputs|, if given, are the copy's, just read: it isn't opened again.
CopyPatchCheck CheckCopyPatches(patcher::Patcher& patcher,
                                const std::filesystem::path& copy,
                                const std::filesystem::path& content_root,
                                const ExtendedEdramFn& extended_edram,
                                const CopyCheckInputs* inputs = nullptr);

}  // namespace app
}  // namespace xe

#endif  // XENIA_APP_COPY_PATCH_CHECK_H_
