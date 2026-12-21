/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_APP_TITLE_UPDATE_DB_H_
#define XENIA_APP_TITLE_UPDATE_DB_H_

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace xe {
namespace app {

// Metadata from the bundled title update index.
struct KnownTitleUpdate {
  // The TU number, 0 when it's unknown.
  uint32_t tu = 0;
  // The version of the release the update applies to, as an xex2_version.
  uint32_t base_version = 0;
};

// A title's updates by the media id of the release they're for.
using KnownTitleUpdates =
    std::unordered_map<uint32_t, std::vector<KnownTitleUpdate>>;

// The updates known to exist for the title, empty when there are none. The
// reference is stable for the lifetime of the process.
const KnownTitleUpdates& GetKnownTitleUpdates(uint32_t title_id);

}  // namespace app
}  // namespace xe

#endif  // XENIA_APP_TITLE_UPDATE_DB_H_
