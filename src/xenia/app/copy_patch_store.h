/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_APP_COPY_PATCH_STORE_H_
#define XENIA_APP_COPY_PATCH_STORE_H_

#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>

#include "xenia/app/copy_patch_check.h"

namespace xe {
namespace app {

// The key a copy's check result is kept under: it changes when anything the
// result depends on does (the executable, the installed title updates, the
// copy's files, the title's patch files) and only then.
std::string CopyCheckKey(const CopyCheckInputs& inputs);

// A digest of the title's patch files as the patcher reads them (the bundled
// ones merged with the user's).
uint64_t PatchFilesDigest(patcher::Patcher& patcher, uint32_t title_id);

// The checks of the library's copies (CheckCopyPatches), by copy path, each
// with the key it was made for, kept in a file between launches. Thread-safe.
class CopyPatchStore {
 public:
  // Reads |file|; a missing or broken file is an empty store.
  explicit CopyPatchStore(std::filesystem::path file);

  // The last check of |copy|, whether or not its key is still current.
  std::optional<CopyPatchCheck> Last(const std::string& copy) const;
  // Whether the stored check of |copy| was made for |key|.
  bool IsCurrent(const std::string& copy, const std::string& key) const;
  // Keeps |check| for |copy| and |key|, and writes the file. Whether what the
  // check says differs from the last one kept (a new key alone is no change).
  bool Put(const std::string& copy, const std::string& key,
           const CopyPatchCheck& check);
  // Drops the copies not in |copies|, which have left the library.
  void Keep(const std::set<std::string>& copies);

 private:
  struct Entry {
    std::string key;
    CopyPatchCheck check;
  };
  void Save() const;

  std::filesystem::path file_;
  mutable std::mutex mutex_;
  std::map<std::string, Entry> entries_;
};

// The check of |copy| through |store|: the kept one while its inputs are the
// same, otherwise a new check, kept. |ran|: whether it checked the copy;
// |changed|: whether the result differs from the one kept before.
CopyPatchCheck CheckCopyThroughStore(CopyPatchStore& store,
                                     patcher::Patcher& patcher,
                                     const std::filesystem::path& copy,
                                     const std::filesystem::path& content_root,
                                     const ExtendedEdramFn& extended_edram,
                                     bool* ran, bool* changed);

}  // namespace app
}  // namespace xe

#endif  // XENIA_APP_COPY_PATCH_STORE_H_
