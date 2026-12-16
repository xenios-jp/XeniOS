/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_LIBRARY_WALK_H_
#define XENIA_UI_IOS_LIBRARY_WALK_H_

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace xe {
namespace ui {

// Calls of CallIOSLibraryIOWithTimeout that timed out and haven't returned.
// They are counted by generation: once a server answers again,
// ForgiveStuckIOSLibraryIOCalls starts a new one, and the calls still blocked
// from before no longer count against it.
class IOSLibraryStuckCalls {
 public:
  static IOSLibraryStuckCalls& Get() {
    static IOSLibraryStuckCalls calls;
    return calls;
  }
  // The calls of the current generation still blocked.
  int Current() {
    std::lock_guard<std::mutex> lock(mutex_);
    auto found = counts_.find(generation_);
    return found == counts_.end() ? 0 : found->second;
  }
  // Every call still blocked, of any generation.
  int All() {
    std::lock_guard<std::mutex> lock(mutex_);
    int all = 0;
    for (const auto& [generation, count] : counts_) {
      all += count;
    }
    return all;
  }
  void Forgive() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++generation_;
  }
  uint64_t Abandon() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++counts_[generation_];
    return generation_;
  }
  void Returned(uint64_t generation) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (--counts_[generation] <= 0) {
      counts_.erase(generation);
    }
  }

 private:
  std::mutex mutex_;
  uint64_t generation_ = 0;
  std::map<uint64_t, int> counts_;
};

inline int StuckIOSLibraryIOCalls() {
  return IOSLibraryStuckCalls::Get().Current();
}
inline int AllStuckIOSLibraryIOCalls() {
  return IOSLibraryStuckCalls::Get().All();
}
inline void ForgiveStuckIOSLibraryIOCalls() {
  IOSLibraryStuckCalls::Get().Forgive();
}

// Wakes a thread waiting on several IOSLibraryIOCalls when any of them returns.
class IOSLibraryIOSignal {
 public:
  uint64_t count() {
    std::lock_guard<std::mutex> lock(mutex_);
    return count_;
  }
  void Notify() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++count_;
    changed_.notify_all();
  }
  // Until a call returns after count() was `seen`, or `deadline`.
  void WaitUntil(uint64_t seen,
                 std::chrono::steady_clock::time_point deadline) {
    std::unique_lock<std::mutex> lock(mutex_);
    changed_.wait_until(lock, deadline, [&] { return count_ != seen; });
  }

 private:
  std::mutex mutex_;
  std::condition_variable changed_;
  uint64_t count_ = 0;
};

// A call to a folder on a server (list a folder, read a game's header) that
// may never return: a stalled share blocks it in the kernel, where it can't be
// cancelled. The call runs on a thread of its own; Wait gives up at a deadline,
// after which the call finishes, or stays blocked, by itself, counted in
// IOSLibraryStuckCalls until it returns. `fn` must own everything it uses.
template <typename Result>
class IOSLibraryIOCall {
 public:
  template <typename Fn>
  explicit IOSLibraryIOCall(
      Fn fn, std::shared_ptr<IOSLibraryIOSignal> signal = nullptr)
      : state_(std::make_shared<State>()) {
    std::thread([state = state_, fn = std::move(fn),
                 signal = std::move(signal)]() mutable {
      Result result = fn();
      {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->done = true;
        if (state->abandoned) {
          IOSLibraryStuckCalls::Get().Returned(state->generation);
          return;
        }
        state->result.emplace(std::move(result));
        state->done_changed.notify_all();
      }
      if (signal) {
        signal->Notify();
      }
    }).detach();
  }
  // Whether the call has returned (Wait then doesn't wait).
  bool Ready() const {
    std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->done;
  }
  // The result, or nullopt if the call didn't return by `deadline`.
  std::optional<Result> Wait(std::chrono::steady_clock::time_point deadline) {
    std::unique_lock<std::mutex> lock(state_->mutex);
    if (!state_->done_changed.wait_until(lock, deadline,
                                         [this] { return state_->done; })) {
      state_->abandoned = true;
      state_->generation = IOSLibraryStuckCalls::Get().Abandon();
      return std::nullopt;
    }
    return std::move(state_->result);
  }

 private:
  struct State {
    std::mutex mutex;
    std::condition_variable done_changed;
    bool done = false;
    bool abandoned = false;
    uint64_t generation = 0;
    std::optional<Result> result;
  };
  std::shared_ptr<State> state_;
};

template <typename Fn>
auto CallIOSLibraryIOWithTimeout(Fn fn, std::chrono::milliseconds timeout)
    -> std::optional<decltype(fn())> {
  IOSLibraryIOCall<decltype(fn())> call(std::move(fn));
  return call.Wait(std::chrono::steady_clock::now() + timeout);
}

struct IOSLibraryWalkEntry {
  enum class Type { kFolder, kFile, kOther };
  std::filesystem::path path;
  Type type;
  bool is_symlink;
  // A file's size and last change, when the listing gave them (has_attributes).
  uint64_t size = 0;
  int64_t modified_ns = 0;
  bool has_attributes = false;
  // Set by the walk: the same listing holds a folder named after the file plus
  // ".data", where a GOD package keeps its data files.
  bool has_data_folder = false;
};

// The entries of one folder, as far as they can be read.
inline std::error_code ListIOSLibraryFolder(
    const std::filesystem::path& folder,
    std::vector<IOSLibraryWalkEntry>* entries) {
  std::error_code ec;
  std::filesystem::directory_iterator it(folder, ec);
  for (; !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
    // A single unreadable entry doesn't stop the listing.
    std::error_code entry_ec;
    auto type = IOSLibraryWalkEntry::Type::kOther;
    if (it->is_directory(entry_ec)) {
      type = IOSLibraryWalkEntry::Type::kFolder;
    } else if (it->is_regular_file(entry_ec)) {
      type = IOSLibraryWalkEntry::Type::kFile;
    }
    IOSLibraryWalkEntry entry{it->path(), type, it->is_symlink(entry_ec)};
    if (type == IOSLibraryWalkEntry::Type::kFile) {
      std::error_code size_ec;
      std::error_code time_ec;
      entry.size = it->file_size(size_ec);
      entry.modified_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                              it->last_write_time(time_ec).time_since_epoch())
                              .count();
      entry.has_attributes = !size_ec && !time_ec;
    }
    entries->push_back(std::move(entry));
  }
  return ec;
}

struct IOSLibraryWalkStats {
  size_t folders_listed = 0;
  size_t entries_seen = 0;
  size_t files_seen = 0;
  size_t folders_seen = 0;
  size_t folders_pruned = 0;
  size_t game_folders = 0;
  size_t folder_errors = 0;
  // Folders not listed again because their date and the last listing say
  // nothing in them changed (IOSLibraryFolderMemo).
  size_t folders_skipped_by_date = 0;
  // Ordinary folders deeper than kIOSLibraryShallowDepth, left for later.
  size_t folders_deferred = 0;
  // Folders whose listing shows an application or a pile of other files: their
  // subfolders aren't walked (IsIOSLibrarySoftwareListing).
  size_t folders_not_games = 0;
  std::error_code last_error;
};

// Games sit near the top of a linked folder
// (Library/Shooters/Halo/default.xex), but a linked drive also holds other
// things, such as a Steam library or sound packs, with thousands of folders.
// Ordinary folders (not package folders, not inside a game) up to this deep
// below the linked folder are walked first, so its games are shown quickly; the
// deeper ones are walked after that, at a low priority, and are remembered like
// the rest (IOSLibraryFolderMemo).
constexpr size_t kIOSLibraryShallowDepth = 3;

// A folder with this many files and not one game file is a collection of
// something else (sounds, pictures, documents): its subfolders aren't walked.
constexpr size_t kIOSLibraryManyOtherFiles = 1000;

// The folders of an extracted game that can hold packages of their own, such as
// another title in Content/0000000000000000/<title ID>/<content type>.
inline bool IsIOSContentPackageFolder(const std::filesystem::path& folder) {
  std::string name = folder.filename().string();
  std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  return name == "content" ||
         ((name.size() == 8 || name.size() == 16) &&
          std::all_of(name.begin(), name.end(),
                      [](unsigned char c) { return std::isxdigit(c); }));
}

// An installed application rather than a folder of games: it holds a macOS app
// bundle (NAME.app), or Windows programs with their libraries (.exe and .dll),
// and no game file of its own. A Steam library's games are such folders, with
// thousands of folders inside. A games folder that keeps a tool beside its
// games (extract-xiso.exe, Velocity) holds those games too, so it isn't one.
inline bool IsIOSLibrarySoftwareListing(bool holds_app_bundle, bool holds_exe,
                                        bool holds_dll, bool holds_game_file) {
  return !holds_game_file && (holds_app_bundle || (holds_exe && holds_dll));
}

inline bool IOSLibraryExtensionIs(const std::filesystem::path& path,
                                  const char* extension) {
  const std::string actual = path.extension().string();
  return actual.size() == std::strlen(extension) &&
         std::equal(actual.begin(), actual.end(), extension,
                    [](unsigned char a, unsigned char b) {
                      return std::tolower(a) == std::tolower(b);
                    });
}

// Calls on_file for every file below root, except in folders prune_folder
// refuses. A folder holding a file is_game_executable accepts (default.xex,
// default.xbe) is one game: its own files are reported, but of the folders in
// it only its content packages are listed, because an extracted game can have
// thousands and each listing is a round trip on a network share. The root is
// never taken for a game folder, so a stray default.xex beside the games
// doesn't hide them. A folder that can't be listed is skipped, not the end of
// the walk.
// A folder listed by a batch lister: its entries and the error, if any.
struct IOSLibraryListedFolder {
  std::error_code error;
  std::vector<IOSLibraryWalkEntry> entries;
};

// What the last walk of a server found in each folder: the folder's date, as
// its parent's listing gave it, its game files (those keep_file accepts, with
// their sizes and dates) and the subfolders the walk went into. A folder's date
// changes when an entry is added to it, removed from it or renamed in it, but
// not for changes further down (checked on exFAT served by macOS Samba, over
// SMB and on the Mac). So a folder whose date is the same isn't listed again:
// its game files and subfolders are as they were. Its date comes from its
// parent's listing, so only folders without subfolders are skipped this way;
// the others are listed, which gives their subfolders' dates. A file rewritten
// in place under the same name changes no folder's date: the scan lists every
// folder once a day, and when asked (see ScanIOSGameLibrary).
class IOSLibraryFolderMemo {
 public:
  struct Known {
    int64_t modified_ns = 0;
    bool has_time = false;
    // It holds a default.xex or default.xbe: its subfolders are a game's.
    bool holds_game = false;
    std::vector<IOSLibraryWalkEntry> files;
    std::vector<std::filesystem::path> children;
  };
  // Which of a folder's files are kept (all, unless set).
  void set_keep_file(
      std::function<bool(const IOSLibraryWalkEntry&)> keep_file) {
    keep_file_ = std::move(keep_file);
  }
  bool KeepFile(const IOSLibraryWalkEntry& file) const {
    return !keep_file_ || keep_file_(file);
  }
  // The last listing of the folder, if its date says it is still right.
  const Known* Unchanged(const std::filesystem::path& folder,
                         std::optional<int64_t> modified_ns) {
    if (!modified_ns) {
      return nullptr;
    }
    auto found = known_.find(folder);
    if (found == known_.end() || !found->second.has_time ||
        found->second.modified_ns != *modified_ns) {
      return nullptr;
    }
    seen_.insert(folder);
    return &found->second;
  }
  void Put(const std::filesystem::path& folder, Known known) {
    seen_.insert(folder);
    known_[folder] = std::move(known);
  }
  // Lists `folder` and every folder above it again at the next walk.
  void Forget(const std::filesystem::path& folder) {
    for (std::filesystem::path path = folder; !path.empty();) {
      known_.erase(path);
      std::filesystem::path parent = path.parent_path();
      if (parent == path) {
        break;
      }
      path = std::move(parent);
    }
  }
  // Drops the folders this walk didn't reach, after a walk that reached all.
  void KeepOnlySeen() {
    std::erase_if(
        known_, [&](const auto& item) { return !seen_.contains(item.first); });
  }
  std::map<std::filesystem::path, Known>& known() { return known_; }

 private:
  std::map<std::filesystem::path, Known> known_;
  std::set<std::filesystem::path> seen_;
  std::function<bool(const IOSLibraryWalkEntry&)> keep_file_;
};

namespace detail {

struct IOSLibraryWalkFolder {
  std::filesystem::path path;
  size_t depth;
  bool in_game;
  // The folder's date, as its parent's listing gave it in this walk.
  std::optional<int64_t> modified_ns;
};

// One listed folder: reports its files, and returns its subfolders to walk,
// in listed order.
template <typename PruneFolder, typename IsGameExecutable, typename OnFile>
std::vector<IOSLibraryWalkFolder> ProcessIOSLibraryListedFolder(
    const IOSLibraryWalkFolder& folder, IOSLibraryListedFolder& listed,
    bool follow_folder_symlinks, PruneFolder& prune_folder,
    IsGameExecutable& is_game_executable, OnFile& on_file,
    IOSLibraryWalkStats* stats, IOSLibraryFolderMemo* folder_memo = nullptr,
    IOSLibraryFolderMemo::Known* known = nullptr) {
  constexpr size_t kMaxDepth = 64;
  std::vector<IOSLibraryWalkEntry> files;
  std::vector<std::pair<std::filesystem::path, std::optional<int64_t>>> folders;
  std::set<std::filesystem::path> data_folders;
  bool holds_game = false;
  bool holds_app_bundle = false;
  bool holds_exe = false;
  bool holds_dll = false;
  bool holds_game_file = false;
  ++stats->folders_listed;
  stats->entries_seen += listed.entries.size();
  for (IOSLibraryWalkEntry& entry : listed.entries) {
    if (entry.type == IOSLibraryWalkEntry::Type::kFolder) {
      ++stats->folders_seen;
      if (entry.path.extension() == ".data") {
        data_folders.insert(entry.path.filename());
      }
      holds_app_bundle |= IOSLibraryExtensionIs(entry.path, ".app");
      if (follow_folder_symlinks || !entry.is_symlink) {
        folders.emplace_back(std::move(entry.path),
                             entry.has_attributes
                                 ? std::optional<int64_t>(entry.modified_ns)
                                 : std::nullopt);
      }
    } else if (entry.type == IOSLibraryWalkEntry::Type::kFile) {
      ++stats->files_seen;
      holds_game |= is_game_executable(entry.path);
      holds_exe |= IOSLibraryExtensionIs(entry.path, ".exe");
      holds_dll |= IOSLibraryExtensionIs(entry.path, ".dll");
      holds_game_file |= folder_memo ? folder_memo->KeepFile(entry)
                                     : is_game_executable(entry.path);
      files.push_back(std::move(entry));
    }
  }
  if (listed.error) {
    ++stats->folder_errors;
    stats->last_error = listed.error;
  }
  for (IOSLibraryWalkEntry& file : files) {
    std::filesystem::path data_folder = file.path.filename();
    data_folder += ".data";
    file.has_data_folder = data_folders.contains(data_folder);
    if (known && folder_memo->KeepFile(file)) {
      known->files.push_back(file);
    }
    on_file(file);
  }
  if (known) {
    known->holds_game = holds_game;
  }
  const bool in_game = folder.in_game || (holds_game && folder.depth);
  if (in_game && !folder.in_game) {
    ++stats->game_folders;
  }
  std::vector<IOSLibraryWalkFolder> children;
  if (folder.depth >= kMaxDepth) {
    return children;
  }
  // Below the linked folder itself, an application or a pile of other files
  // leads to no games (without a memo, only a game executable counts as a
  // game file).
  if (!in_game && folder.depth &&
      (IsIOSLibrarySoftwareListing(holds_app_bundle, holds_exe, holds_dll,
                                   holds_game_file) ||
       (!holds_game_file && files.size() >= kIOSLibraryManyOtherFiles))) {
    ++stats->folders_not_games;
    return children;
  }
  for (auto& [sub, sub_modified_ns] : folders) {
    if (prune_folder(sub)) {
      ++stats->folders_pruned;
      continue;
    }
    if (in_game && !IsIOSContentPackageFolder(sub)) {
      continue;
    }
    children.push_back(
        {std::move(sub), folder.depth + 1, in_game, sub_modified_ns});
  }
  return children;
}

}  // namespace detail

// Walks the folders under root, listing up to `batch` folders at a time with
// list_batch(folders) -> std::vector<IOSLibraryListedFolder> (one per folder,
// in order). on_file gets each file's entry, with its size and time when the
// listing had them. Everything else runs on the calling thread.
template <typename ListBatch, typename PruneFolder, typename IsGameExecutable,
          typename OnFile>
void WalkIOSLibraryFolderInBatches(const std::filesystem::path& root,
                                   bool follow_folder_symlinks, size_t batch,
                                   ListBatch&& list_batch,
                                   PruneFolder&& prune_folder,
                                   IsGameExecutable&& is_game_executable,
                                   OnFile&& on_file,
                                   IOSLibraryWalkStats* stats) {
  using Folder = detail::IOSLibraryWalkFolder;
  std::vector<Folder> pending;
  pending.push_back({root, 0, false});
  std::vector<Folder> taken;
  std::vector<std::filesystem::path> taken_paths;
  while (!pending.empty()) {
    taken.clear();
    taken_paths.clear();
    while (!pending.empty() && taken.size() < std::max<size_t>(batch, 1)) {
      taken.push_back(std::move(pending.back()));
      pending.pop_back();
      taken_paths.push_back(taken.back().path);
    }
    std::vector<IOSLibraryListedFolder> listed = list_batch(taken_paths);
    listed.resize(taken.size());
    // Subfolders of the whole batch, pushed so the walk keeps its order.
    std::vector<Folder> next;
    for (size_t i = 0; i < taken.size(); ++i) {
      std::vector<Folder> children = detail::ProcessIOSLibraryListedFolder(
          taken[i], listed[i], follow_folder_symlinks, prune_folder,
          is_game_executable, on_file, stats);
      next.insert(next.end(), std::make_move_iterator(children.begin()),
                  std::make_move_iterator(children.end()));
    }
    // Last in, first out: pushed backwards so they are walked in listed order.
    for (auto sub = next.rbegin(); sub != next.rend(); ++sub) {
      pending.push_back(std::move(*sub));
    }
  }
}

// The walk for a server, where each listing costs round trips rather than
// bandwidth: up to `in_flight` listings at once, each started as soon as one
// returns (no waiting for a whole batch). list_folder(folder) ->
// IOSLibraryListedFolder runs on a call thread of its own, so it must own what
// it uses. A listing that doesn't return within `timeout` is given up on
// (counted in IOSLibraryStuckCalls): on_timeout() is called once, and no
// listing is started after it. may_start() is asked before each listing (false
// stops the walk early). signal wakes the walk; other calls (header reads) may
// notify it too, and on_wake() runs on the walk's thread at each wake.
// prune_folder, is_game_executable and on_file run on the calling thread.
// folder_memo, if given, keeps what each listing found; with trust_dates, a
// folder it says is unchanged isn't listed (see IOSLibraryFolderMemo).
// With `defer`, ordinary folders deeper than kIOSLibraryShallowDepth aren't
// walked but added to it, to be walked later by a walk that starts from them
// (`start_from`, in place of root).
template <typename ListFolder, typename MayStart, typename PruneFolder,
          typename IsGameExecutable, typename OnFile, typename OnTimeout,
          typename OnWake>
void WalkIOSLibraryFolderPipelined(
    const std::filesystem::path& root, bool follow_folder_symlinks,
    size_t in_flight, std::chrono::steady_clock::duration timeout,
    std::shared_ptr<IOSLibraryIOSignal> signal, ListFolder list_folder,
    MayStart&& may_start, PruneFolder&& prune_folder,
    IsGameExecutable&& is_game_executable, OnFile&& on_file,
    OnTimeout&& on_timeout, OnWake&& on_wake, IOSLibraryFolderMemo* folder_memo,
    bool trust_dates, IOSLibraryWalkStats* stats,
    const std::vector<detail::IOSLibraryWalkFolder>* start_from = nullptr,
    std::vector<detail::IOSLibraryWalkFolder>* defer = nullptr) {
  using Folder = detail::IOSLibraryWalkFolder;
  using Clock = std::chrono::steady_clock;
  struct Flight {
    Folder folder;
    IOSLibraryIOCall<IOSLibraryListedFolder> call;
    Clock::time_point deadline;
  };
  std::vector<Folder> pending;
  // Last in, first out: pushed backwards so they are walked in listed order.
  const auto push_children = [&](std::vector<Folder> children) {
    for (Folder& sub : children) {
      if (defer && !sub.in_game && sub.depth > kIOSLibraryShallowDepth &&
          !IsIOSContentPackageFolder(sub.path)) {
        ++stats->folders_deferred;
        defer->push_back(std::move(sub));
        sub.path.clear();
      }
    }
    for (auto sub = children.rbegin(); sub != children.rend(); ++sub) {
      if (!sub->path.empty()) {
        pending.push_back(std::move(*sub));
      }
    }
  };
  if (start_from) {
    std::vector<Folder> starts = *start_from;
    push_children(std::move(starts));
  } else {
    pending.push_back({root, 0, false});
  }
  std::vector<Flight> flights;
  bool timed_out = false;
  const auto finish = [&](Folder folder, IOSLibraryListedFolder listed) {
    const bool listed_ok = !listed.error;
    IOSLibraryFolderMemo::Known known;
    known.modified_ns = folder.modified_ns.value_or(0);
    known.has_time = folder.modified_ns.has_value();
    std::vector<Folder> children = detail::ProcessIOSLibraryListedFolder(
        folder, listed, follow_folder_symlinks, prune_folder,
        is_game_executable, on_file, stats, folder_memo,
        folder_memo ? &known : nullptr);
    if (folder_memo && listed_ok) {
      for (const Folder& child : children) {
        known.children.push_back(child.path);
      }
      folder_memo->Put(folder.path, std::move(known));
    }
    push_children(std::move(children));
  };
  while (true) {
    while (!timed_out && !pending.empty() &&
           flights.size() < std::max<size_t>(in_flight, 1) && may_start()) {
      Folder folder = std::move(pending.back());
      pending.pop_back();
      const IOSLibraryFolderMemo::Known* known =
          trust_dates && folder_memo
              ? folder_memo->Unchanged(folder.path, folder.modified_ns)
              : nullptr;
      // Only a folder without subfolders is skipped by its date. One with
      // subfolders is listed anyway: its listing holds their dates (on exFAT a
      // folder's date is in its parent's entry), so each of them is then
      // skipped by its own. Listing it costs one call; not listing it would
      // cost one per subfolder, and a folder that isn't cached costs a disk
      // read (15-40 ms on a USB drive) or a server round trip.
      if (known && !known->children.empty()) {
        known = nullptr;
      }
      if (known) {
        ++stats->folders_skipped_by_date;
        stats->files_seen += known->files.size();
        for (const IOSLibraryWalkEntry& file : known->files) {
          on_file(file);
        }
        continue;
      }
      const std::filesystem::path path = folder.path;
      flights.push_back(
          {std::move(folder),
           IOSLibraryIOCall<IOSLibraryListedFolder>(
               [list_folder, path]() { return list_folder(path); }, signal),
           Clock::now() + timeout});
    }
    if (flights.empty()) {
      break;
    }
    const uint64_t seen = signal->count();
    on_wake();
    bool finished = false;
    for (size_t i = 0; i < flights.size();) {
      if (!flights[i].call.Ready()) {
        ++i;
        continue;
      }
      Flight flight = std::move(flights[i]);
      flights.erase(flights.begin() + i);
      std::optional<IOSLibraryListedFolder> listed =
          flight.call.Wait(Clock::now());
      finish(std::move(flight.folder),
             listed ? std::move(*listed) : IOSLibraryListedFolder{});
      finished = true;
    }
    if (finished) {
      continue;
    }
    Clock::time_point earliest = Clock::time_point::max();
    for (const Flight& flight : flights) {
      earliest = std::min(earliest, flight.deadline);
    }
    if (Clock::now() >= earliest) {
      for (size_t i = 0; i < flights.size();) {
        if (flights[i].deadline > Clock::now()) {
          ++i;
          continue;
        }
        Flight flight = std::move(flights[i]);
        flights.erase(flights.begin() + i);
        IOSLibraryListedFolder listed;
        if (auto late = flight.call.Wait(Clock::now())) {
          listed = std::move(*late);
        } else {
          listed.error = std::make_error_code(std::errc::timed_out);
          if (!timed_out) {
            timed_out = true;
            on_timeout();
          }
        }
        finish(std::move(flight.folder), std::move(listed));
      }
      continue;
    }
    signal->WaitUntil(seen, earliest);
  }
}

// One folder at a time, with list_folder(folder, &entries) -> error, and
// on_file(path).
template <typename ListFolder, typename PruneFolder, typename IsGameExecutable,
          typename OnFile>
void WalkIOSLibraryFolder(const std::filesystem::path& root,
                          bool follow_folder_symlinks, ListFolder&& list_folder,
                          PruneFolder&& prune_folder,
                          IsGameExecutable&& is_game_executable,
                          OnFile&& on_file, IOSLibraryWalkStats* stats) {
  WalkIOSLibraryFolderInBatches(
      root, follow_folder_symlinks, 1,
      [&](const std::vector<std::filesystem::path>& folders) {
        std::vector<IOSLibraryListedFolder> listed(folders.size());
        for (size_t i = 0; i < folders.size(); ++i) {
          listed[i].error = list_folder(folders[i], &listed[i].entries);
        }
        return listed;
      },
      prune_folder, is_game_executable,
      [&](const IOSLibraryWalkEntry& file) { on_file(file.path); }, stats);
}

// What the last scan read from each file, failures included, kept while the
// file's size and time stay the same and its ".data" folder neither appears nor
// goes, so a rescan of files that didn't change reads none of them.
template <typename Value>
class IOSLibraryFileMemo {
 public:
  struct Known {
    uint64_t size = 0;
    int64_t modified_ns = 0;
    bool data_folder = false;
    Value value;
  };
  // The value read last time, or null when the file is new, changed, or the
  // listing didn't say its size and time.
  const Value* Find(const IOSLibraryWalkEntry& file) const {
    if (!file.has_attributes) {
      return nullptr;
    }
    auto found = known_.find(file.path);
    if (found == known_.end() || found->second.size != file.size ||
        found->second.modified_ns != file.modified_ns ||
        found->second.data_folder != file.has_data_folder) {
      return nullptr;
    }
    return &found->second.value;
  }
  void Put(const IOSLibraryWalkEntry& file, Value value) {
    if (file.has_attributes) {
      known_[file.path] = {file.size, file.modified_ns, file.has_data_folder,
                           std::move(value)};
    }
  }
  // Drops every file not in `seen`, after a scan that read everything.
  template <typename Seen>
  void KeepOnly(const Seen& seen) {
    std::erase_if(known_,
                  [&](const auto& item) { return !seen.contains(item.first); });
  }
  std::map<std::filesystem::path, Known>& known() { return known_; }

 private:
  std::map<std::filesystem::path, Known> known_;
};

// A game's own name, kept per version of its file (path, size, time) and
// console language.
inline std::string IOSLibraryNameKey(const std::filesystem::path& path,
                                     uint64_t size, int64_t modified_ns,
                                     unsigned language) {
  return std::to_string(language) + "|" + std::to_string(size) + "|" +
         std::to_string(modified_ns) + "|" + path.string();
}

// A game whose own name is wanted: its key (IOSLibraryNameKey) and its file.
struct IOSLibraryNameWant {
  std::string key;
  std::filesystem::path path;
};

// Reads the own name of each wanted game once per version of its file, after
// the list is shown, one at a time. `known` holds the names read before; a
// read that found no name is kept too (empty), so it isn't read again.
// read_name(path) returns the name, or nullopt if the file couldn't be read
// (a stalled server, or stop): nothing is kept and the rest wait for the next
// fill. on_named(index, name) gets each name, known or read. Returns the reads.
template <typename ReadName, typename OnNamed>
size_t FillIOSLibraryNames(const std::vector<IOSLibraryNameWant>& wants,
                           std::map<std::string, std::string>* known,
                           const std::atomic<bool>& stop, ReadName&& read_name,
                           OnNamed&& on_named) {
  size_t reads = 0;
  for (size_t i = 0; i < wants.size() && !stop; ++i) {
    auto found = known->find(wants[i].key);
    if (found == known->end()) {
      ++reads;
      std::optional<std::string> name = read_name(wants[i].path);
      if (!name || stop) {
        break;
      }
      found = known->emplace(wants[i].key, std::move(*name)).first;
    }
    if (!found->second.empty()) {
      on_named(i, found->second);
    }
  }
  return reads;
}

}  // namespace ui
}  // namespace xe

#endif  // XENIA_UI_IOS_LIBRARY_WALK_H_
