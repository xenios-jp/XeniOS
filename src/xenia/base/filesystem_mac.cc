/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/base/filesystem_mac.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/attr.h>
#include <unistd.h>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>

#include "xenia/base/filesystem.h"
#include "xenia/base/logging.h"
#include "xenia/base/string.h"

namespace xe {
namespace filesystem {

namespace {

std::atomic<LostFileHandler> lost_file_handler = nullptr;

// How often and how long one open or read of a file was repeated.
class LostFileRetry {
 public:
  // After a failure with this errno, whether to open the file at *path and try
  // once more.
  bool Again(std::filesystem::path* path, int error) {
    constexpr auto kLongest = std::chrono::seconds(30);
    const LostFileHandler handler = lost_file_handler;
    return handler && std::chrono::steady_clock::now() - start_ < kLongest &&
           handler(path, error, attempts_++);
  }
  int attempts() const { return attempts_; }
  int64_t elapsed_ms() const {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now() - start_)
        .count();
  }

 private:
  std::chrono::steady_clock::time_point start_ =
      std::chrono::steady_clock::now();
  int attempts_ = 0;
};

void LogFailedRead(const std::filesystem::path& path, size_t offset,
                   size_t length, int error) {
  XELOGE("Reading {} bytes at {} of {} failed: errno {} ({})", length, offset,
         xe::strip_pii(xe::path_to_utf8(path)), error, strerror(error));
}

}  // namespace

void SetLostFileHandler(LostFileHandler handler) {
  lost_file_handler = handler;
}

bool ReadFileUncached(const std::filesystem::path& path, uint64_t offset,
                      std::span<uint8_t> buffer) {
  const int fd = open(path.c_str(), O_RDONLY);
  if (fd < 0) {
    return false;
  }
  fcntl(fd, F_NOCACHE, 1);
  fcntl(fd, F_RDAHEAD, 0);
  const uint64_t page = uint64_t(getpagesize());
  const uint64_t start = offset & ~(page - 1);
  const size_t span =
      size_t((offset - start + buffer.size() + page - 1) & ~(page - 1));
  auto* aligned = static_cast<uint8_t*>(std::aligned_alloc(page, span));
  size_t done = 0;
  while (aligned && done < span) {
    const ssize_t n =
        pread(fd, aligned + done, span - done, off_t(start + done));
    if (n <= 0) {
      break;
    }
    done += size_t(n);
  }
  close(fd);
  const bool ok = aligned && done >= offset - start + buffer.size();
  if (ok) {
    std::memcpy(buffer.data(), aligned + (offset - start), buffer.size());
  }
  std::free(aligned);
  return ok;
}

namespace internal {

bool HasLostFileHandler() { return lost_file_handler != nullptr; }

int ReopenLostFile(const std::filesystem::path& path, int error) {
  LostFileRetry retry;
  std::filesystem::path current_path = path;
  int handle = -1;
  while (handle == -1 && retry.Again(&current_path, error)) {
    handle = open(current_path.c_str(), O_RDONLY);
    error = errno;
  }
  if (handle != -1 || retry.attempts() > 1) {
    XELOGW("Opening {} {} after {} ms and {} attempts: errno {}",
           xe::strip_pii(xe::path_to_utf8(path)),
           handle != -1 ? "worked" : "failed", retry.elapsed_ms(),
           retry.attempts(), handle != -1 ? 0 : error);
  }
  errno = error;
  return handle;
}

// Short can be the end of the file or a connection lost halfway: only the next
// read tells.
bool ReadLostFileRest(const std::filesystem::path& path, int handle,
                      size_t offset, uint8_t* buffer, size_t length,
                      int64_t out, int error, size_t* out_bytes_read) {
  LostFileRetry retry;
  std::filesystem::path current_path = path;
  size_t done = 0;
  while (true) {
    if (out >= 0) {
      done += out;
      if (!out || done == length) {
        break;
      }
    } else if (error != EINTR) {
      if (!retry.attempts()) {
        LogFailedRead(path, offset + done, length - done, error);
      }
      if (!retry.Again(&current_path, error)) {
        XELOGE("Gave up reading {} after {} ms and {} attempts: errno {}",
               xe::strip_pii(xe::path_to_utf8(path)), retry.elapsed_ms(),
               retry.attempts(), error);
        *out_bytes_read = 0;
        return false;
      }
      const int reopened = open(current_path.c_str(), O_RDONLY);
      if (reopened < 0) {
        error = errno;
        continue;
      }
      // Keeps the number, which another thread may be reading from.
      dup2(reopened, handle);
      close(reopened);
    }
    out = pread(handle, buffer + done, length - done, offset + done);
    error = errno;
  }
  if (retry.attempts()) {
    XELOGW("Reading {} went on after {} ms and {} attempts",
           xe::strip_pii(xe::path_to_utf8(path)), retry.elapsed_ms(),
           retry.attempts());
  }
  *out_bytes_read = done;
  return true;
}

bool StatByAttributes(const std::filesystem::path& path, struct stat* st,
                      bool follow_link) {
  struct __attribute__((packed, aligned(4))) {
    uint32_t length;
    fsobj_type_t type;
    timespec create_time;
    timespec modify_time;
    timespec change_time;
    timespec access_time;
    off_t size;  // Of files only.
  } found = {};
  // VREG and VDIR; the iOS SDK has no sys/vnode.h.
  constexpr fsobj_type_t kVnodeFile = 1;
  constexpr fsobj_type_t kVnodeFolder = 2;
  attrlist wanted = {};
  wanted.bitmapcount = ATTR_BIT_MAP_COUNT;
  wanted.commonattr = ATTR_CMN_OBJTYPE | ATTR_CMN_CRTIME | ATTR_CMN_MODTIME |
                      ATTR_CMN_CHGTIME | ATTR_CMN_ACCTIME;
  wanted.fileattr = ATTR_FILE_DATALENGTH;
  if (getattrlist(path.c_str(), &wanted, &found, sizeof(found),
                  follow_link ? 0 : FSOPT_NOFOLLOW) == 0 &&
      (found.type == kVnodeFolder ||
       (found.type == kVnodeFile && found.length >= sizeof(found)))) {
    std::memset(st, 0, sizeof(*st));
    st->st_mode = found.type == kVnodeFolder ? S_IFDIR : S_IFREG;
    st->st_size = found.type == kVnodeFolder ? 0 : found.size;
    st->st_mtimespec = found.modify_time;
    st->st_ctimespec = found.change_time;
    st->st_atimespec = found.access_time;
    return true;
  }
  return false;
}

bool ListFolderInBulk(int folder, const BulkVisitor& visit) {
  // See StatByAttributes for the types.
  constexpr fsobj_type_t kVnodeFile = 1;
  constexpr fsobj_type_t kVnodeFolder = 2;
  constexpr fsobj_type_t kVnodeLink = 5;
  attrlist wanted = {};
  wanted.bitmapcount = ATTR_BIT_MAP_COUNT;
  wanted.commonattr = ATTR_CMN_RETURNED_ATTRS | ATTR_CMN_ERROR | ATTR_CMN_NAME |
                      ATTR_CMN_OBJTYPE | ATTR_CMN_MODTIME | ATTR_CMN_CHGTIME |
                      ATTR_CMN_ACCTIME;
  wanted.fileattr = ATTR_FILE_DATALENGTH;
  std::vector<uint32_t> buffer(256 * 1024 / sizeof(uint32_t));
  while (true) {
    const int count = getattrlistbulk(folder, &wanted, buffer.data(),
                                      buffer.size() * sizeof(uint32_t), 0);
    if (count <= 0) {
      return count == 0;
    }
    const char* record = reinterpret_cast<const char*>(buffer.data());
    for (int i = 0; i < count; ++i) {
      uint32_t length;
      std::memcpy(&length, record, sizeof(length));
      const char* field = record + sizeof(length);
      const auto take = [&field](auto* value) {
        std::memcpy(value, field, sizeof(*value));
        field += sizeof(*value);
      };
      record += length;

      attribute_set_t returned;
      take(&returned);
      if (returned.commonattr & ATTR_CMN_ERROR) {
        uint32_t entry_error;
        take(&entry_error);
      }
      if (!(returned.commonattr & ATTR_CMN_NAME)) {
        errno = EIO;
        return false;
      }
      const char* name_field = field;
      attrreference_t name;
      take(&name);
      std::string file_name = name_field + name.attr_dataoffset;
      struct stat st = {};
      fsobj_type_t type = 0;
      if (returned.commonattr & ATTR_CMN_OBJTYPE) {
        take(&type);
      }
      if (returned.commonattr & ATTR_CMN_MODTIME) {
        take(&st.st_mtimespec);
      }
      if (returned.commonattr & ATTR_CMN_CHGTIME) {
        take(&st.st_ctimespec);
      }
      if (returned.commonattr & ATTR_CMN_ACCTIME) {
        take(&st.st_atimespec);
      }
      bool described = false;
      if (type == kVnodeFolder) {
        st.st_mode = S_IFDIR;
        described = true;
      } else if (type == kVnodeFile &&
                 (returned.fileattr & ATTR_FILE_DATALENGTH)) {
        st.st_mode = S_IFREG;
        take(&st.st_size);
        described = true;
      }
      visit(std::move(file_name), described ? &st : nullptr,
            type == kVnodeLink);
    }
  }
}

}  // namespace internal

}  // namespace filesystem
}  // namespace xe
