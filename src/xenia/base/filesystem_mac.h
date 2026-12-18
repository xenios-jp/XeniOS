/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_BASE_FILESYSTEM_MAC_H_
#define XENIA_BASE_FILESYSTEM_MAC_H_

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string>

#include <sys/stat.h>

namespace xe {
namespace filesystem {

// Asked when a file opened only for reading can't be opened or read, as when
// the connection to the server it is on was lost. Returns whether to open the
// file again and repeat, after waiting as long as it sees fit (longer with
// every attempt, counted from 0), and may change the path to where the file is
// now. Called on the thread that reads, on several at once. Apple only.
using LostFileHandler = bool (*)(std::filesystem::path* path, int error,
                                 int attempt);
void SetLostFileHandler(LostFileHandler handler);

// Reads |buffer.size()| bytes at |offset| of the file past the OS file cache,
// so data the cache holds wrong isn't handed back again (a file on a network
// share can map or read with the wrong data): page-aligned reads with
// F_NOCACHE go to the file system. False if it can't be read whole.
bool ReadFileUncached(const std::filesystem::path& path, uint64_t offset,
                      std::span<uint8_t> buffer);

namespace internal {
// The Apple parts of filesystem_posix.cc.
bool HasLostFileHandler();
// Opens the file read-only again while the handler asks to. Returns the new
// descriptor, or -1 with errno set.
int ReopenLostFile(const std::filesystem::path& path, int error);
// Goes on after a read of *handle that failed (out < 0, with error) or came up
// short (out bytes).
bool ReadLostFileRest(const std::filesystem::path& path, int handle,
                      size_t offset, uint8_t* buffer, size_t length,
                      int64_t out, int error, size_t* out_bytes_read);

// When stat is refused, as on iOS for everything on a server connected in the
// Files app because it also asks for the security attributes, reads the type,
// times and size the way that is allowed.
bool StatByAttributes(const std::filesystem::path& path, struct stat* st,
                      bool follow_link);

// Lists a folder with the facts about each entry in the same pass. On a server
// this is one request per few hundred files, where stat is one or more per
// file. Each entry is visited with its stat, or null when the listing didn't
// tell it. Returns false, with errno set, if the folder can't be listed this
// way.
using BulkVisitor =
    std::function<void(std::string name, const struct stat* st, bool link)>;
bool ListFolderInBulk(int folder, const BulkVisitor& visit);
}  // namespace internal

}  // namespace filesystem
}  // namespace xe

#endif  // XENIA_BASE_FILESYSTEM_MAC_H_
