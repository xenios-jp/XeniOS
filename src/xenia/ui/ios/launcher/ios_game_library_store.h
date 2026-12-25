/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_GAME_LIBRARY_STORE_H_
#define XENIA_UI_IOS_GAME_LIBRARY_STORE_H_

#import <Foundation/Foundation.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <vector>

#include "xenia/ui/ios/launcher/ios_file_transfer.h"
#include "xenia/ui/ios/launcher/ios_game_library.h"

#ifdef __OBJC__

@interface XeniaIOSExternalLibraryAccess : NSObject
@property(nonatomic, readonly) NSURL* url;
- (instancetype)initWithURL:(NSURL*)url;
@end

#endif  // __OBJC__

namespace xe {
namespace ui {

std::filesystem::path IOSImportedGamesDirectory();
// Symlink-resolved absolute form of a path that may not exist yet; for
// comparing paths.
std::filesystem::path NormalizedIOSLibraryPath(const std::filesystem::path& path);

// Synchronous convenience form. Don't call it on the main thread for real
// files: use the transfer form from a background queue.
std::filesystem::path ImportGameIntoIOSLibrary(NSURL* source_url, NSError** error);
// Blocking; call from a background queue with the source's security scope
// open for the whole call. Copies through "<name>.part" with progress and
// cancel (see ios_file_transfer.h); a source already inside Documents is
// renamed. Returns an empty path with `error` set on failure or cancel.
std::filesystem::path ImportGameIntoIOSLibrary(NSURL* source_url, XeniaIOSFileTransfer* transfer,
                                               XeniaIOSFileTransferProgress progress,
                                               NSError** error);
bool IsPathInIOSImportedGamesDirectory(const std::filesystem::path& path);
// Documents/Inbox is where iOS puts copies of files opened from other apps.
bool IsPathInIOSDocumentsInbox(const std::filesystem::path& path);
// Deletes everything in Documents/Inbox except `keep_path` (empty for none).
// Call at launch, passing the file of a launch-time open-in if there is one.
// Safe from any thread.
void CleanupIOSDocumentsInbox(const std::filesystem::path& keep_path);

// Whether the library would list this file as a game. Reads it: call it off the main thread.
bool IsIOSLibraryGame(const std::filesystem::path& path);

// Candidate update files from the last scan. Callers still validate the package header.
std::vector<std::filesystem::path> IOSLibraryUpdatePaths(uint32_t title_id);

// One linked external library folder, for the management UI.
struct IOSExternalLibraryLocation {
  std::string name;            // Display name (folder name, or stored name).
  std::filesystem::path path;  // Folder path (resolved bookmark, or stored path).
  bool available = false;      // Bookmark resolved without going stale.
  bool network_share = false;  // On a server connected in the Files app.
};
// The linked folders as they were saved, without opening any or asking a server,
// so it is cheap on the main thread. One that is on a server, or is gone, counts
// as not available.
std::vector<IOSExternalLibraryLocation> SavedIOSExternalLibraryLocations();
// Resolves every saved bookmark, which can block on an unreachable share or
// drive: call it off the main thread.
std::vector<IOSExternalLibraryLocation> ListIOSExternalLibraryLocations();
// The listing from the last ListIOSExternalLibraryLocations (every library scan
// runs one), without touching bookmarks, so it is cheap on the main thread.
// False, and nothing written, until there is one or after the locations change.
bool CachedIOSExternalLibraryLocations(std::vector<IOSExternalLibraryLocation>* locations_out);

// Whether a path is on a server connected in the Files app.
bool IsIOSNetworkSharePath(const std::filesystem::path& path);

// How long the library scan waits for one call to a server (list a folder,
// read a game's header) before it gives up on that server for this scan.
constexpr std::chrono::seconds kIOSLibraryServerCallTimeout{15};

// Whether the scan treats a path as on a server: with timeouts, off the scan's
// own thread. A network share, or, in Simulator and debug builds, any path when
// the XENIA_IOS_DEBUG_LIBRARY_DELAY_MS test hook is set (in the environment, or
// as the launch argument "-XENIA_IOS_DEBUG_LIBRARY_DELAY_MS N").
bool IsIOSSlowLibraryPath(const std::filesystem::path& path);
// In Simulator and debug builds, with XENIA_IOS_DEBUG_LIBRARY_DELAY_MS=N, waits
// N ms ("stall": an hour; "file": an hour while Documents/debug-library-stall
// exists), as a slow or stalled server would. Otherwise nothing.
void DelayIOSLibraryIOForTest();
// In Simulator and debug builds, with XENIA_IOS_DEBUG_MAIN_WATCHDOG=1, logs every
// time the main thread doesn't answer for more than 250 ms. Otherwise nothing.
void StartIOSMainThreadWatchdogForTest();

#ifdef __OBJC__

// Call on the main thread, where completion runs too; a server may be slow, so
// the rest happens in the background. Keeps the folder open until it is
// unlinked or the app quits.
void LinkIOSExternalLibraryLocation(NSURL* folder_url,
                                    void (^completion)(BOOL linked, NSError* error));
BOOL HideIOSExternalLibraryGameAtPath(const std::filesystem::path& path, NSString** hiddenName,
                                      NSError** error);
BOOL RemoveIOSExternalLibraryLocationForPath(const std::filesystem::path& path,
                                             NSString** removedName, NSError** error);
// Removes only the location whose root matches `path` exactly (for the linked
// folders list, where containment matching would also unlink parent folders).
BOOL RemoveIOSExternalLibraryLocationAtRoot(const std::filesystem::path& path,
                                            NSString** removedName, NSError** error);
XeniaIOSExternalLibraryAccess* StartIOSExternalLibraryAccessForPath(
    const std::filesystem::path& path, BOOL* matchedExternalLocation, NSError** error);
XeniaIOSExternalLibraryAccess* StartIOSExternalLibraryAccessForPath(
    const std::filesystem::path& path, BOOL* matchedExternalLocation,
    std::filesystem::path* relativePath, NSError** error);
// Security-scoped access to every linked folder that is available, resolving
// each bookmark once. Hold it for a game session so a disc swap can reach a
// disc in another linked folder.
NSArray<XeniaIOSExternalLibraryAccess*>* StartIOSExternalLibraryAccessForAllLocations();

#endif  // __OBJC__

// Walks Documents and every linked folder, blocking until done, so keep it off
// the main thread. Safe to call from any background queue (several at once are
// fine): it touches no UIKit, starts and stops its security scopes on the
// calling thread, and shares only NSUserDefaults. Also writes the cache below,
// sweeps stale ".part" files from the games folder and keeps the games and
// installed-content folders excluded from iCloud backup.
//
// Once stop is set the scan ends early. Games it didn't get to, then or because
// a network folder couldn't be read, are taken from the last result, and
// complete is false. A network folder that doesn't answer a call within
// kIOSLibraryServerCallTimeout is given up on for this scan, the same way.
//
// progress gets the games found so far: partial while a network folder is
// scanned, every second or so, to show only the games not shown yet (their
// names may still change); then once, not partial, when every folder is read.
using IOSGameLibraryScanProgress =
    std::function<void(const std::vector<IOSDiscoveredGame>& games, bool partial)>;
std::vector<IOSDiscoveredGame> ScanIOSGameLibrary(NSDictionary* title_name_cache,
                                                  const std::atomic<bool>& stop, bool* complete,
                                                  const IOSGameLibraryScanProgress& progress);

// The next scan lists every folder of every server, whatever their dates say:
// for a scan the user asks for (Refresh Library). Other scans skip a server's
// folders whose dates say nothing in them changed, and list everything once a
// day.
void RequestIOSLibraryFullListing();
// The next scan lists this folder and every folder above it, whatever their
// dates say: a game there couldn't be launched because its file is gone or
// incomplete.
void ListIOSLibraryFolderAgain(const std::filesystem::path& folder);

// After a scan: reads the own name of each game on this device, and of each
// game on a server that the title database doesn't name, once per version of
// its file, and keeps it, so later scans name it without reading it again (see
// FillIOSLocalGameNames and FillIOSServerGameNames). Blocks;
// run it on a low-priority queue, never while a game runs.
size_t FillIOSGameNames(const std::vector<IOSDiscoveredGame>& games, const std::atomic<bool>& stop,
                        const std::function<void(const IOSDiscoveredGame& named)>& on_named);

// Adds the games of from that games doesn't have, and the discs of a game it
// has that it lacks.
void AddMissingIOSGames(const std::vector<IOSDiscoveredGame>& from,
                        std::vector<IOSDiscoveredGame>* games);

// Lets a game go on reading from a linked network folder after the connection
// to the server was lost and came back.
void InstallIOSNetworkFileRecovery();

// The result of the last completed scan, read from disk (cheap, no folder
// walk). For showing the library at once while the real scan runs; entries
// are display-only until the scan replaces them. Empty on first launch.
std::vector<IOSDiscoveredGame> LoadCachedIOSGameLibrary();

// Takes out the games of the linked folders whose drive or share isn't connected
// now, for showing the last result (which has them) before a scan. Asks no
// server, so it is cheap on the main thread. Only a Mac can tell.
void DropIOSGamesOfDisconnectedFolders(std::vector<IOSDiscoveredGame>* games);

void ApplyIOSCompatibilityDataToDiscoveredGames(NSDictionary* compat_data,
                                                std::vector<IOSDiscoveredGame>* games);

}  // namespace ui
}  // namespace xe

#endif  // XENIA_UI_IOS_GAME_LIBRARY_STORE_H_
