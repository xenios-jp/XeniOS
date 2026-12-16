/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// The iOS library scan's walk over a server folder that answers slowly or not
// at all. Header only, so it runs here on macOS.
#include "xenia/ui/ios/launcher/ios_library_walk.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "third_party/catch/include/catch.hpp"

namespace xe {
namespace ui {
namespace test {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

// A folder tree on a "server": every listing waits `delay`, and the folder
// named "stalled" doesn't answer until the test ends.
struct FakeServer {
  std::map<std::filesystem::path, std::vector<IOSLibraryWalkEntry>> folders;
  std::chrono::milliseconds delay{0};
  std::mutex mutex;
  std::condition_variable released_changed;
  bool released = false;

  std::atomic<int> listings{0};

  std::error_code List(const std::filesystem::path& folder,
                       std::vector<IOSLibraryWalkEntry>* entries) {
    ++listings;
    std::this_thread::sleep_for(delay);
    if (folder.filename() == "stalled") {
      std::unique_lock<std::mutex> lock(mutex);
      released_changed.wait(lock, [this] { return released; });
      return std::make_error_code(std::errc::io_error);
    }
    auto found = folders.find(folder);
    if (found != folders.end()) {
      *entries = found->second;
    }
    return {};
  }
  void Release() {
    std::lock_guard<std::mutex> lock(mutex);
    released = true;
    released_changed.notify_all();
  }
};

std::shared_ptr<FakeServer> MakeServer(bool with_stalled_folder) {
  using Type = IOSLibraryWalkEntry::Type;
  auto server = std::make_shared<FakeServer>();
  const std::filesystem::path root = "/share";
  auto& top = server->folders[root];
  for (const char* name : {"A", "B", "stalled", "C"}) {
    if (!with_stalled_folder && std::string(name) == "stalled") {
      continue;
    }
    top.push_back({root / name, Type::kFolder, false});
    IOSLibraryWalkEntry file{root / name / (std::string(name) + ".iso"),
                             Type::kFile, false};
    file.size = 7838695424;
    file.modified_ns = 1765000000000000000;
    file.has_attributes = true;
    server->folders[root / name].push_back(file);
  }
  return server;
}

struct WalkResult {
  std::vector<std::filesystem::path> files;
  IOSLibraryWalkStats stats;
};

// The scan's walk of a server folder as ios_game_library_store.mm does it: each
// listing through CallIOSLibraryIOWithTimeout, and once one times out the rest
// of the folder is skipped.
WalkResult WalkServer(std::shared_ptr<FakeServer> server,
                      std::chrono::milliseconds timeout) {
  WalkResult result;
  bool stalled = false;
  const auto list_folder = [&](const std::filesystem::path& folder,
                               std::vector<IOSLibraryWalkEntry>* entries) {
    if (stalled) {
      return std::make_error_code(std::errc::operation_canceled);
    }
    auto listed = CallIOSLibraryIOWithTimeout(
        [server, folder]() {
          std::vector<IOSLibraryWalkEntry> found;
          const std::error_code ec = server->List(folder, &found);
          return std::make_pair(ec, std::move(found));
        },
        timeout);
    if (!listed) {
      stalled = true;
      return std::make_error_code(std::errc::timed_out);
    }
    *entries = std::move(listed->second);
    return listed->first;
  };
  WalkIOSLibraryFolder(
      "/share", false, list_folder,
      [](const std::filesystem::path&) { return false; },
      [](const std::filesystem::path&) { return false; },
      [&](const std::filesystem::path& file) { result.files.push_back(file); },
      &result.stats);
  return result;
}

// Runs the walk on a "scan queue" thread while this thread plays the main
// thread: it must stay free, and the scan must end by `deadline` whatever the
// server does. Returns false if the scan didn't end in time.
bool ScanWithMainThreadWatchdog(std::shared_ptr<FakeServer> server,
                                std::chrono::milliseconds timeout,
                                std::chrono::milliseconds deadline,
                                WalkResult* result,
                                std::chrono::milliseconds* longest_main_gap) {
  auto scan = std::async(std::launch::async, [server, timeout] {
    return WalkServer(server, timeout);
  });
  const auto start = Clock::now();
  auto last_tick = start;
  *longest_main_gap = 0ms;
  while (scan.wait_for(5ms) != std::future_status::ready) {
    const auto now = Clock::now();
    *longest_main_gap = std::max(
        *longest_main_gap,
        std::chrono::duration_cast<std::chrono::milliseconds>(now - last_tick));
    last_tick = now;
    if (now - start > deadline) {
      // Let the stuck walk go so the test can end; it is reported as failed.
      server->Release();
      scan.wait();
      return false;
    }
  }
  *result = scan.get();
  return true;
}

TEST_CASE("A stalled server folder times out instead of holding the scan",
          "[ios_library_walk]") {
  auto server = MakeServer(true);
  server->delay = 20ms;
  WalkResult result;
  std::chrono::milliseconds main_gap;
  const bool ended =
      ScanWithMainThreadWatchdog(server, 300ms, 3s, &result, &main_gap);
  server->Release();
  REQUIRE(ended);
  // The main thread was never held.
  CHECK(main_gap < 100ms);
  // The folders listed before the stall are kept; the stall is reported.
  CHECK(result.files.size() >= 1);
  CHECK(result.stats.folder_errors >= 1);
  CHECK(result.stats.last_error);
  // The blocked call is counted until it returns.
  for (int i = 0; i < 200 && AllStuckIOSLibraryIOCalls() != 0; ++i) {
    std::this_thread::sleep_for(5ms);
  }
  CHECK(AllStuckIOSLibraryIOCalls() == 0);
}

TEST_CASE("A slow but answering server folder is read whole",
          "[ios_library_walk]") {
  auto server = MakeServer(false);
  server->delay = 50ms;
  WalkResult result;
  std::chrono::milliseconds main_gap;
  REQUIRE(ScanWithMainThreadWatchdog(server, 1s, 5s, &result, &main_gap));
  CHECK(main_gap < 100ms);
  CHECK(result.files.size() == 3);
  CHECK(result.stats.folder_errors == 0);
  CHECK(AllStuckIOSLibraryIOCalls() == 0);
}

// The scan's handling of one file: read it (a header read) unless the memo of
// the last scan has it at the same size and time.
struct MemoScan {
  IOSLibraryFileMemo<std::string> memo;
  int header_reads = 0;
  std::vector<std::string> games;

  void Run(std::shared_ptr<FakeServer> server, size_t batch) {
    games.clear();
    IOSLibraryWalkStats stats;
    WalkIOSLibraryFolderInBatches(
        "/share", false, batch,
        [server](const std::vector<std::filesystem::path>& folders) {
          std::vector<IOSLibraryIOCall<IOSLibraryListedFolder>> calls;
          calls.reserve(folders.size());
          for (const auto& folder : folders) {
            calls.emplace_back([server, folder] {
              IOSLibraryListedFolder listed;
              listed.error = server->List(folder, &listed.entries);
              return listed;
            });
          }
          std::vector<IOSLibraryListedFolder> listed(folders.size());
          const auto deadline = Clock::now() + 2s;
          for (size_t i = 0; i < calls.size(); ++i) {
            if (auto result = calls[i].Wait(deadline)) {
              listed[i] = std::move(*result);
            }
          }
          return listed;
        },
        [](const std::filesystem::path&) { return false; },
        [](const std::filesystem::path&) { return false; },
        [this](const IOSLibraryWalkEntry& file) {
          if (const std::string* known = memo.Find(file)) {
            games.push_back(*known);
            return;
          }
          ++header_reads;
          const std::string game = file.path.stem().string();
          memo.Put(file, game);
          games.push_back(game);
        },
        &stats);
  }
};

TEST_CASE("A rescan of unchanged files reads none of them",
          "[ios_library_walk]") {
  auto server = MakeServer(false);
  MemoScan scan;
  scan.Run(server, 4);
  CHECK(scan.header_reads == 3);
  CHECK(server->listings == 4);

  // Nothing changed: one listing per folder, no file read, the same games.
  server->listings = 0;
  scan.header_reads = 0;
  scan.Run(server, 4);
  CHECK(scan.header_reads == 0);
  CHECK(server->listings == 4);
  CHECK(scan.games.size() == 3);

  // One file changed, one added: only those two are read.
  server->folders["/share/A"][0].modified_ns += 1;
  IOSLibraryWalkEntry added{"/share/B/B2.iso", IOSLibraryWalkEntry::Type::kFile,
                            false};
  added.size = 1;
  added.has_attributes = true;
  server->folders["/share/B"].push_back(added);
  scan.header_reads = 0;
  scan.Run(server, 4);
  CHECK(scan.header_reads == 2);
  CHECK(scan.games.size() == 4);
}

TEST_CASE("A server's folders are listed a few at a time",
          "[ios_library_walk]") {
  auto server = MakeServer(false);
  server->delay = 100ms;
  MemoScan one_at_a_time;
  auto start = Clock::now();
  one_at_a_time.Run(server, 1);
  const auto serial = Clock::now() - start;
  MemoScan batched;
  start = Clock::now();
  batched.Run(server, 4);
  const auto parallel = Clock::now() - start;
  // The root, then its three folders at once: two round trips instead of four.
  CHECK(parallel < serial * 3 / 4);
  std::sort(one_at_a_time.games.begin(), one_at_a_time.games.end());
  std::sort(batched.games.begin(), batched.games.end());
  CHECK(batched.games == one_at_a_time.games);
}

// A wide server tree: 12 game folders, each with a title folder holding one
// file, as GOD games are laid out.
std::shared_ptr<FakeServer> MakeWideServer() {
  using Type = IOSLibraryWalkEntry::Type;
  auto server = std::make_shared<FakeServer>();
  const std::filesystem::path root = "/share";
  for (int i = 0; i < 12; ++i) {
    const std::filesystem::path game = root / ("G" + std::to_string(i));
    IOSLibraryWalkEntry title{game, Type::kFolder, false};
    title.modified_ns = 1000 + i;
    title.has_attributes = true;
    server->folders[root].push_back(title);
    IOSLibraryWalkEntry packages{game / "00007000", Type::kFolder, false};
    packages.modified_ns = 2000 + i;
    packages.has_attributes = true;
    server->folders[game].push_back(packages);
    IOSLibraryWalkEntry file{game / "00007000" / "PACKAGE", Type::kFile, false};
    file.size = 45056;
    file.has_attributes = true;
    server->folders[game / "00007000"].push_back(file);
  }
  return server;
}

struct PipelinedScan {
  std::vector<std::filesystem::path> files;
  IOSLibraryWalkStats stats;
  int timeouts = 0;
};

PipelinedScan RunPipelined(std::shared_ptr<FakeServer> server, size_t in_flight,
                           std::chrono::milliseconds timeout,
                           IOSLibraryFolderMemo* folder_memo = nullptr,
                           bool trust_dates = false) {
  PipelinedScan scan;
  WalkIOSLibraryFolderPipelined(
      "/share", false, in_flight, timeout,
      std::make_shared<IOSLibraryIOSignal>(),
      [server](const std::filesystem::path& folder) {
        IOSLibraryListedFolder listed;
        listed.error = server->List(folder, &listed.entries);
        return listed;
      },
      [] { return true; }, [](const std::filesystem::path&) { return false; },
      [](const std::filesystem::path&) { return false; },
      [&](const IOSLibraryWalkEntry& file) { scan.files.push_back(file.path); },
      [&] { ++scan.timeouts; }, [] {}, folder_memo, trust_dates, &scan.stats);
  return scan;
}

TEST_CASE(
    "A server's folders are listed many at once, each as soon as one returns",
    "[ios_library_walk]") {
  auto server = MakeWideServer();
  server->delay = 100ms;
  MemoScan batched;
  auto start = Clock::now();
  batched.Run(server, 4);
  const auto batches = Clock::now() - start;
  start = Clock::now();
  PipelinedScan pipelined = RunPipelined(server, 16, 2s);
  const auto at_once = Clock::now() - start;
  // The root, its 12 folders, their 12 title folders: three round trips, not
  // seven.
  CHECK(at_once < batches / 2);
  CHECK(pipelined.files.size() == 12);
  CHECK(pipelined.stats.folders_listed == 25);
  CHECK(pipelined.timeouts == 0);
}

TEST_CASE(
    "An unchanged rescan lists only the folders with subfolders and the "
    "changed ones",
    "[ios_library_walk]") {
  using Type = IOSLibraryWalkEntry::Type;
  auto server = MakeWideServer();
  IOSLibraryFolderMemo folders;
  PipelinedScan first = RunPipelined(server, 16, 2s, &folders, true);
  CHECK(first.stats.folders_listed == 25);
  CHECK(first.files.size() == 12);

  // Nothing changed: the root and the 12 title folders, whose listings give the
  // dates of the 12 package folders, which aren't listed.
  server->listings = 0;
  PipelinedScan again = RunPipelined(server, 16, 2s, &folders, true);
  CHECK(server->listings == 13);
  CHECK(again.stats.folders_skipped_by_date == 12);
  CHECK(again.files.size() == 12);

  // A package added beside another changes its folder's date, so the folder is
  // listed.
  IOSLibraryWalkEntry added{"/share/G3/00007000/SECOND", Type::kFile, false};
  added.has_attributes = true;
  server->folders["/share/G3/00007000"].push_back(added);
  server->folders["/share/G3"][0].modified_ns += 1;
  // A new folder in a title folder changes that folder's date.
  IOSLibraryWalkEntry content{"/share/G5/00004000", Type::kFolder, false};
  content.has_attributes = true;
  server->folders["/share/G5"].push_back(content);
  server->folders["/share"][5].modified_ns += 1;
  IOSLibraryWalkEntry installed{"/share/G5/00004000/INSTALL", Type::kFile,
                                false};
  installed.has_attributes = true;
  server->folders["/share/G5/00004000"].push_back(installed);
  server->listings = 0;
  PipelinedScan changed = RunPipelined(server, 16, 2s, &folders, true);
  CHECK(changed.files.size() == 14);
  CHECK(changed.stats.folders_skipped_by_date == 11);
  CHECK(server->listings == 15);

  // Without trusting dates (the daily full listing) every folder is listed.
  server->listings = 0;
  PipelinedScan full = RunPipelined(server, 16, 2s, &folders, false);
  CHECK(server->listings == 26);
  CHECK(full.files.size() == 14);
}

TEST_CASE(
    "A folder with game files is trusted by its date until a full listing",
    "[ios_library_walk]") {
  auto server = MakeServer(false);
  // Extracted games at the top: their folders hold the game files.
  for (IOSLibraryWalkEntry& game : server->folders["/share"]) {
    game.modified_ns = 5000;
    game.has_attributes = true;
  }
  IOSLibraryFolderMemo folders;
  PipelinedScan first = RunPipelined(server, 16, 2s, &folders, true);
  CHECK(first.stats.folders_listed == 4);

  // Unchanged: only the root is listed; the games come from the last listing.
  server->listings = 0;
  PipelinedScan again = RunPipelined(server, 16, 2s, &folders, true);
  CHECK(server->listings == 1);
  CHECK(again.stats.folders_skipped_by_date == 3);
  REQUIRE(again.files.size() == 3);
  CHECK(again.files[0].filename() == "A.iso");

  // A file rewritten in place changes no folder's date: a dated scan keeps the
  // old one,
  CHECK(server->folders["/share/A"].size() == 1);
  server->folders["/share/A"][0].modified_ns += 1;
  IOSLibraryFolderMemo::Known* known = &folders.known()["/share/A"];
  PipelinedScan dated = RunPipelined(server, 16, 2s, &folders, true);
  CHECK(known->files[0].modified_ns + 1 ==
        server->folders["/share/A"][0].modified_ns);
  // and the full listing (once a day, or asked for) finds it.
  server->listings = 0;
  PipelinedScan full = RunPipelined(server, 16, 2s, &folders, false);
  CHECK(server->listings == 4);
  CHECK(folders.known()["/share/A"].files[0].modified_ns ==
        server->folders["/share/A"][0].modified_ns);
}

TEST_CASE("A folder to list again is listed with every folder above it",
          "[ios_library_walk]") {
  auto server = MakeWideServer();
  IOSLibraryFolderMemo folders;
  RunPipelined(server, 16, 2s, &folders, true);
  // A game in G7 failed to launch: G7 and the root are listed again, G7's
  // package folder too.
  folders.Forget("/share/G7/00007000");
  server->listings = 0;
  PipelinedScan again = RunPipelined(server, 16, 2s, &folders, true);
  CHECK(again.stats.folders_skipped_by_date == 11);
  CHECK(server->listings == 14);
  CHECK(again.files.size() == 12);
}

// A whole drive linked as it is, the way users link one: extracted games with
// thousands of folders of their own, a Steam library with a Mac game holding
// thousands of folders, a sound pack of 1,200 files, and one game kept six
// levels down (Games/Xbox 360/Region/USA/Publisher/Halo/default.xex).
std::shared_ptr<FakeServer> MakeLinkedDrive() {
  using Type = IOSLibraryWalkEntry::Type;
  auto server = std::make_shared<FakeServer>();
  const auto folder = [&](const std::filesystem::path& path) {
    IOSLibraryWalkEntry entry{path, Type::kFolder, false};
    entry.modified_ns =
        static_cast<int64_t>(std::hash<std::string>()(path.string()) >> 2);
    entry.has_attributes = true;
    server->folders[path.parent_path()].push_back(entry);
    server->folders[path];
  };
  const auto file = [&](const std::filesystem::path& path) {
    IOSLibraryWalkEntry entry{path, Type::kFile, false};
    entry.size = 4096;
    entry.has_attributes = true;
    server->folders[path.parent_path()].push_back(entry);
  };
  const std::filesystem::path root = "/share";
  folder(root / "X360-Games");
  for (int i = 0; i < 10; ++i) {
    const auto game = root / "X360-Games" / ("Game " + std::to_string(i));
    folder(game);
    file(game / "default.xex");
    folder(game / "media");
    for (int j = 0; j < 300; ++j) {
      folder(game / "media" / ("m" + std::to_string(j)));
    }
  }
  const auto unturned =
      root / "SteamLibrary" / "steamapps" / "common" / "Unturned";
  folder(root / "SteamLibrary");
  folder(root / "SteamLibrary" / "steamapps");
  folder(root / "SteamLibrary" / "steamapps" / "common");
  folder(unturned);
  folder(unturned / "Unturned.app");
  file(unturned / "Preferences.json");
  folder(unturned / "Bundles");
  for (int j = 0; j < 2000; ++j) {
    folder(unturned / "Bundles" / ("b" + std::to_string(j)));
  }
  folder(root / "Sonniss");
  folder(root / "Sonniss" / "Pack");
  for (int j = 0; j < 1200; ++j) {
    file(root / "Sonniss" / "Pack" / ("sound" + std::to_string(j) + ".wav"));
  }
  folder(root / "Sonniss" / "Pack" / "Extra");
  const auto halo =
      root / "Games" / "Xbox 360" / "Region" / "USA" / "Publisher" / "Halo";
  folder(root / "Games");
  folder(root / "Games" / "Xbox 360");
  folder(root / "Games" / "Xbox 360" / "Region");
  folder(root / "Games" / "Xbox 360" / "Region" / "USA");
  folder(root / "Games" / "Xbox 360" / "Region" / "USA" / "Publisher");
  folder(halo);
  file(halo / "default.xex");
  return server;
}

struct BreadthFirstScan {
  std::vector<std::filesystem::path> games_at_top;
  std::vector<std::filesystem::path> games;
  int listings_at_top = 0;
  IOSLibraryWalkStats top;
  IOSLibraryWalkStats deep;
};

// As ScanIOSGameLibrary walks: the folders near the top first, then the ones
// they left for later.
BreadthFirstScan RunBreadthFirst(std::shared_ptr<FakeServer> server,
                                 IOSLibraryFolderMemo* folder_memo = nullptr,
                                 bool trust_dates = false) {
  BreadthFirstScan scan;
  const auto is_game = [](const std::filesystem::path& path) {
    return path.filename() == "default.xex";
  };
  if (folder_memo) {
    folder_memo->set_keep_file([is_game](const IOSLibraryWalkEntry& file) {
      return is_game(file.path);
    });
  }
  const auto walk =
      [&](IOSLibraryWalkStats* stats,
          const std::vector<detail::IOSLibraryWalkFolder>* start_from,
          std::vector<detail::IOSLibraryWalkFolder>* defer) {
        WalkIOSLibraryFolderPipelined(
            "/share", false, 16, 2s, std::make_shared<IOSLibraryIOSignal>(),
            [server](const std::filesystem::path& folder) {
              IOSLibraryListedFolder listed;
              listed.error = server->List(folder, &listed.entries);
              return listed;
            },
            [] { return true; },
            [](const std::filesystem::path&) { return false; }, is_game,
            [&](const IOSLibraryWalkEntry& file) {
              if (is_game(file.path)) {
                scan.games.push_back(file.path);
              }
            },
            [] {}, [] {}, folder_memo, trust_dates, stats, start_from, defer);
      };
  server->listings = 0;
  std::vector<detail::IOSLibraryWalkFolder> later;
  walk(&scan.top, nullptr, &later);
  scan.games_at_top = scan.games;
  scan.listings_at_top = server->listings;
  walk(&scan.deep, &later, nullptr);
  return scan;
}

TEST_CASE(
    "A linked drive's games near the top are found first, a deep one after",
    "[ios_library_walk]") {
  auto server = MakeLinkedDrive();
  BreadthFirstScan scan = RunBreadthFirst(server);
  // At the top: the root, X360-Games and its 10 games (not their 3,000
  // folders), SteamLibrary/steamapps/common, Sonniss and its pack, Games/Xbox
  // 360/Region.
  CHECK(scan.games_at_top.size() == 10);
  CHECK(scan.listings_at_top == 20);
  CHECK(scan.top.folders_deferred == 2);
  // Later: Unturned (an app: its 2,000 folders aren't walked), then
  // USA/Publisher/Halo, where the deep game is.
  CHECK(scan.games.size() == 11);
  CHECK(std::find(
            scan.games.begin(), scan.games.end(),
            "/share/Games/Xbox 360/Region/USA/Publisher/Halo/default.xex") !=
        scan.games.end());
  CHECK(server->listings == 24);
  CHECK(scan.deep.folders_listed == 4);
  // Unturned and the sound pack.
  CHECK(scan.top.folders_not_games + scan.deep.folders_not_games == 2);
}

TEST_CASE("A deep game is found again by a rescan that trusts folder dates",
          "[ios_library_walk]") {
  auto server = MakeLinkedDrive();
  IOSLibraryFolderMemo folders;
  BreadthFirstScan first = RunBreadthFirst(server, &folders, false);
  CHECK(first.games.size() == 11);
  BreadthFirstScan again = RunBreadthFirst(server, &folders, true);
  CHECK(again.games.size() == 11);
  // Only the 11 folders with subfolders are listed (the root, X360-Games,
  // SteamLibrary/steamapps/common, Sonniss, Games/Xbox
  // 360/Region/USA/Publisher): the games, Unturned, the sound pack and Halo are
  // skipped by their dates.
  CHECK(server->listings == 11);
  CHECK(again.top.folders_skipped_by_date + again.deep.folders_skipped_by_date >
        0);
  CHECK(again.top.folders_listed + again.deep.folders_listed <
        first.top.folders_listed + first.deep.folders_listed);
}

TEST_CASE("A stalled folder ends the pipelined walk at its timeout",
          "[ios_library_walk]") {
  auto server = MakeServer(true);
  const auto start = Clock::now();
  PipelinedScan scan = RunPipelined(server, 16, 300ms);
  CHECK(Clock::now() - start < 2s);
  CHECK(scan.timeouts == 1);
  CHECK(scan.stats.folder_errors == 1);
  CHECK(scan.files.size() == 3);
  server->Release();
  for (int i = 0; i < 200 && AllStuckIOSLibraryIOCalls() != 0; ++i) {
    std::this_thread::sleep_for(5ms);
  }
}

TEST_CASE(
    "A package that couldn't be read is remembered until its .data folder "
    "appears",
    "[ios_library_walk]") {
  using Type = IOSLibraryWalkEntry::Type;
  auto server = MakeServer(false);
  IOSLibraryWalkEntry package{"/share/C/PACKAGE", Type::kFile, false};
  package.size = 45056;
  package.has_attributes = true;
  server->folders["/share/C"].push_back(package);
  // A GOD package reads as a game only with its data folder beside it.
  struct GodScan : MemoScan {
    void RunGod(std::shared_ptr<FakeServer> server) {
      games.clear();
      IOSLibraryWalkStats stats;
      WalkIOSLibraryFolderInBatches(
          "/share", false, 4,
          [server](const std::vector<std::filesystem::path>& folders) {
            std::vector<IOSLibraryListedFolder> listed(folders.size());
            for (size_t i = 0; i < folders.size(); ++i) {
              listed[i].error = server->List(folders[i], &listed[i].entries);
            }
            return listed;
          },
          [](const std::filesystem::path&) { return false; },
          [](const std::filesystem::path&) { return false; },
          [this](const IOSLibraryWalkEntry& file) {
            const std::string* known = memo.Find(file);
            if (!known) {
              ++header_reads;
              const bool ok =
                  file.path.filename() != "PACKAGE" || file.has_data_folder;
              memo.Put(file, ok ? file.path.stem().string() : std::string());
              known = memo.Find(file);
            }
            if (!known->empty()) {
              games.push_back(*known);
            }
          },
          &stats);
    }
  } scan;
  scan.RunGod(server);
  CHECK(scan.header_reads == 4);
  CHECK(scan.games.size() == 3);
  // The failure is remembered: a rescan reads nothing.
  scan.header_reads = 0;
  scan.RunGod(server);
  CHECK(scan.header_reads == 0);
  CHECK(scan.games.size() == 3);
  // Its data folder arrived: only the package is read again, and now it is a
  // game.
  server->folders["/share/C"].push_back(
      {"/share/C/PACKAGE.data", Type::kFolder, false});
  scan.header_reads = 0;
  scan.RunGod(server);
  CHECK(scan.header_reads == 1);
  CHECK(scan.games.size() == 4);
}

TEST_CASE("A game the title database doesn't know gets its name read once",
          "[ios_library_walk]") {
  const std::vector<IOSLibraryNameWant> wants = {
      {IOSLibraryNameKey("/share/A/default.xex", 5713920, 1, 1),
       "/share/A/default.xex"},
      {IOSLibraryNameKey("/share/B/game.iso", 7838695424, 2, 1),
       "/share/B/game.iso"},
  };
  std::map<std::string, std::string> known;
  std::atomic<bool> stop = false;
  int reads = 0;
  std::map<size_t, std::string> named;
  const auto read =
      [&](const std::filesystem::path& path) -> std::optional<std::string> {
    ++reads;
    return path.parent_path().filename() == "A" ? std::string("Real Name")
                                                : std::string();
  };
  const auto on_named = [&](size_t index, const std::string& name) {
    named[index] = name;
  };
  CHECK(FillIOSLibraryNames(wants, &known, stop, read, on_named) == 2);
  CHECK(reads == 2);
  CHECK(named.size() == 1);
  CHECK(named[0] == "Real Name");
  // Later scans: no read, the same name; a game with no name of its own isn't
  // read again.
  named.clear();
  CHECK(FillIOSLibraryNames(wants, &known, stop, read, on_named) == 0);
  CHECK(reads == 2);
  CHECK(named[0] == "Real Name");
  // A new version of the file is read again.
  std::vector<IOSLibraryNameWant> changed = wants;
  changed[0].key = IOSLibraryNameKey("/share/A/default.xex", 5713920, 3, 1);
  CHECK(FillIOSLibraryNames(changed, &known, stop, read, on_named) == 1);
  // A read that couldn't be done isn't kept, and ends the fill.
  std::map<std::string, std::string> none;
  CHECK(FillIOSLibraryNames(
            wants, &none, stop,
            [](const std::filesystem::path&) -> std::optional<std::string> {
              return std::nullopt;
            },
            on_named) == 1);
  CHECK(none.empty());
}

TEST_CASE("A server that answers again isn't held up by calls still blocked",
          "[ios_library_walk]") {
  auto server = MakeServer(true);
  auto stalled = CallIOSLibraryIOWithTimeout(
      [server] {
        std::vector<IOSLibraryWalkEntry> entries;
        return server->List("/share/stalled", &entries);
      },
      50ms);
  CHECK_FALSE(stalled);
  CHECK(StuckIOSLibraryIOCalls() == 1);
  // The server answered a probe: the blocked call no longer counts against it.
  ForgiveStuckIOSLibraryIOCalls();
  CHECK(StuckIOSLibraryIOCalls() == 0);
  CHECK(AllStuckIOSLibraryIOCalls() == 1);
  server->Release();
  for (int i = 0; i < 200 && AllStuckIOSLibraryIOCalls() != 0; ++i) {
    std::this_thread::sleep_for(5ms);
  }
  CHECK(AllStuckIOSLibraryIOCalls() == 0);
}

TEST_CASE("A timed call returns its result", "[ios_library_walk]") {
  auto value = CallIOSLibraryIOWithTimeout([] { return 42; }, 1s);
  REQUIRE(value);
  CHECK(*value == 42);
}

}  // namespace test
}  // namespace ui
}  // namespace xe
