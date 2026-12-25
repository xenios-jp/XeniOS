/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/launcher/ios_game_library_store.h"

#include <dirent.h>
#include <fcntl.h>
#include <strings.h>
#include <sys/mount.h>
#include <sys/stat.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <ctime>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <unistd.h>

#include "third_party/fmt/include/fmt/format.h"
#include "xenia/app/game_title_db.h"
#include "xenia/base/filesystem.h"
#include "xenia/base/filesystem_mac.h"
#include "xenia/base/logging.h"
#include "xenia/base/mapped_memory.h"
#include "xenia/ui/ios/launcher/ios_compat_data.h"
#include "xenia/ui/ios/launcher/ios_content_management.h"
#include "xenia/ui/ios/launcher/ios_file_transfer.h"
#include "xenia/ui/ios/launcher/ios_library_walk.h"
#include "xenia/ui/ios/shared/ios_host_capabilities.h"
#include "xenia/ui/ios/shared/ios_system_utils.h"
#include "xenia/ui/ios/shared/ios_view_helpers.h"

// The folder is already open (see HoldExternalLibraryFolder), so this neither
// starts nor stops its security scope.
@implementation XeniaIOSExternalLibraryAccess {
  NSURL* _url;
}

@synthesize url = _url;

- (instancetype)initWithURL:(NSURL*)url {
  if (!(self = [super init])) {
    return nil;
  }
  _url = [url retain];
  return self;
}

- (void)dealloc {
  [_url release];
  [super dealloc];
}

@end

namespace xe {
namespace ui {

namespace {

NSString* const kExternalLibraryLocationsDefaultsKey = @"XeniaIOSExternalLibraryLocations";
NSString* const kExternalLibraryBookmarkKey = @"bookmark";
// Tried first; absent from links saved by older builds, which have only the
// minimal bookmark.
NSString* const kExternalLibraryFullBookmarkKey = @"fullBookmark";
NSString* const kExternalLibraryPathKey = @"path";
NSString* const kExternalLibraryNameKey = @"name";
NSString* const kExternalLibraryHiddenGamesDefaultsKey = @"XeniaIOSExternalLibraryHiddenGames";
NSString* const kExternalLibraryHiddenGamePathKey = @"path";
NSString* const kExternalLibraryHiddenGameNameKey = @"name";
NSString* const kExternalLibraryHiddenGameTitleIDKey = @"titleID";
NSString* const kExternalLibraryHiddenGameMediaIDKey = @"mediaID";
NSString* const kExternalLibraryHiddenGameDiscNumberKey = @"discNumber";
NSString* const kExternalLibraryHiddenGameDiscCountKey = @"discCount";

struct IOSGameLibraryScanRoot {
  std::filesystem::path path;
  bool is_external = false;
  bool is_network_share = false;
  // A linked folder's saved record. The folder is opened when the scan gets to it, so one that
  // doesn't answer holds up no other.
  NSDictionary* record = nil;
  // Set once a linked folder is open; valid while the scan holds its access.
  NSURL* url = nil;
  std::string external_location_name;
};

struct IOSHiddenExternalGame {
  std::filesystem::path path;
  uint32_t title_id = 0;
  uint32_t media_id = 0;
  uint8_t disc_number = 0;
  uint8_t disc_count = 0;
};

bool PathIsInDirectory(const std::filesystem::path& path, const std::filesystem::path& directory) {
  auto path_it = path.begin();
  auto directory_it = directory.begin();
  for (; directory_it != directory.end(); ++directory_it, ++path_it) {
    if (path_it == path.end() || *path_it != *directory_it) {
      return false;
    }
  }
  return true;
}

bool TryMakeRelativePathInDirectory(const std::filesystem::path& path,
                                    const std::filesystem::path& directory,
                                    std::filesystem::path* relative_path_out) {
  if (!PathIsInDirectory(path, directory)) {
    return false;
  }
  if (relative_path_out) {
    std::filesystem::path relative_path = path.lexically_relative(directory);
    if (relative_path == ".") {
      relative_path.clear();
    }
    *relative_path_out = std::move(relative_path);
  }
  return true;
}

constexpr char kSMBMountDirectory[] = "/com.apple.filesystems.smbclientd/";

// What a path is on, without asking a server.
enum class PathVolume { kStartupDisk, kLocalDrive, kServer, kGone };

#if TARGET_OS_MACCATALYST
constexpr std::string_view kVolumesDirectory = "/Volumes/";

// From the list of mounted volumes as the system has it (MNT_NOWAIT: a server that doesn't
// answer isn't waited for). A path below /Volumes that is on none of them, or one on the
// startup disk that isn't there, is on a drive or share that is disconnected.
PathVolume VolumeOfPath(const std::string& path) {
  // A few more than there are now, for any mounted in between.
  std::vector<struct statfs> mounts(std::max(getfsstat(nullptr, 0, MNT_NOWAIT), 0) + 4);
  const int count =
      getfsstat(mounts.data(), int(mounts.size() * sizeof(struct statfs)), MNT_NOWAIT);
  PathVolume volume =
      path.starts_with(kVolumesDirectory) ? PathVolume::kGone : PathVolume::kStartupDisk;
  size_t longest = 1;  // "/" says nothing.
  for (int i = 0; i < count; ++i) {
    const std::string_view mount = mounts[i].f_mntonname;
    if (mount.size() > longest && path.starts_with(mount) &&
        (path.size() == mount.size() || path[mount.size()] == '/')) {
      longest = mount.size();
      volume = mounts[i].f_flags & MNT_LOCAL ? PathVolume::kLocalDrive : PathVolume::kServer;
    }
  }
  if (volume == PathVolume::kStartupDisk && access(path.c_str(), F_OK) != 0) {
    volume = PathVolume::kGone;
  }
  return volume;
}

// A share, connected or not. A drive that is unplugged looks the same as a share that is
// disconnected; neither can be read.
bool IsNetworkSharePath(const std::string& path) {
  const PathVolume volume = VolumeOfPath(path);
  return volume == PathVolume::kServer ||
         (volume == PathVolume::kGone && path.starts_with(kVolumesDirectory));
}
#else
// iOS mounts the shares connected in the Files app in one place. What else a path is on can't be
// told: a linked folder can't be looked at until it is opened.
PathVolume VolumeOfPath(const std::string& path) {
  return path.find(kSMBMountDirectory) != std::string::npos ? PathVolume::kServer
                                                            : PathVolume::kStartupDisk;
}

bool IsNetworkSharePath(const std::string& path) {
  return VolumeOfPath(path) == PathVolume::kServer;
}
#endif

// Whether using the path can wait for a server, or for a drive or share that is gone.
bool MayAskServer(NSString* path) {
  return [path isKindOfClass:[NSString class]] &&
         VolumeOfPath([path UTF8String]) > PathVolume::kLocalDrive;
}

std::filesystem::path WeaklyCanonicalOrAbsolute(const std::filesystem::path& path) {
  // Resolving links asks the server about every folder of the path.
  if (IsNetworkSharePath(path.string())) {
    return path.lexically_normal();
  }
  std::error_code ec;
  std::filesystem::path canonical = std::filesystem::weakly_canonical(path, ec);
  if (!ec) {
    return canonical;
  }
  ec.clear();
  std::filesystem::path absolute = std::filesystem::absolute(path, ec);
  return ec ? path : absolute;
}

const char* LibraryCandidateKindForLog(const std::filesystem::path& path) {
  if (IsZarPath(path)) {
    return "zar";
  }
  if (IsISOPath(path)) {
    return "iso";
  }
  if (IsDefaultXexPath(path) || IsDefaultXbePath(path)) {
    return "xex";
  }
  if (IsLikelyGodContainerFile(path)) {
    return "god";
  }
  return "unknown";
}

const char* BoolForLog(bool value) { return value ? "true" : "false"; }

// The last listing of the linked folders, so the main thread can read their
// availability without resolving bookmarks (an unreachable share or drive can
// block a resolve for a long time). Filled by ListIOSExternalLibraryLocations,
// which the library runs on its background queue after every scan; dropped
// whenever the saved locations change.
std::mutex g_location_cache_mutex;
std::vector<IOSExternalLibraryLocation> g_location_cache;
bool g_location_cache_valid = false;
uint64_t g_location_changes = 0;  // Folders linked and unlinked.

void InvalidateExternalLibraryLocationCache() {
  std::lock_guard<std::mutex> lock(g_location_cache_mutex);
  g_location_cache.clear();
  g_location_cache_valid = false;
  ++g_location_changes;
}

// The folders on servers that couldn't be opened, by saved path: whether a call that timed out is
// still waiting for the server. Such a call can't be ended and holds a thread, so there is only
// ever one for a folder: who asks for the same folder meanwhile waits for the first call's answer.
std::mutex g_unopened_folders_mutex;
std::map<std::string, bool> g_unopened_folders;
std::set<std::string> g_folders_being_opened;
std::condition_variable g_folder_answered;

// The linked folders used since the app started, by saved path. Each is opened
// once and stays open until it is unlinked: on a network share a single
// stopAccessingSecurityScopedResource, on any URL of the folder, closes it for
// the whole process, whoever else still has it open.
struct HeldExternalLibraryFolder {
  NSString* path = nil;
  NSURL* url = nil;
};
std::mutex g_held_folders_mutex;
std::vector<HeldExternalLibraryFolder> g_held_folders;

// For unlinking only.
void CloseHeldExternalLibraryFolder(NSString* path) {
  if (![path isKindOfClass:[NSString class]]) {
    return;
  }
  std::lock_guard<std::mutex> lock(g_held_folders_mutex);
  for (auto it = g_held_folders.begin(); it != g_held_folders.end();) {
    // One that moved is still held under the path it was saved with before.
    if (![it->path isEqualToString:path] && ![it->url.path isEqualToString:path]) {
      ++it;
      continue;
    }
    [it->url stopAccessingSecurityScopedResource];
    [it->path release];
    [it->url release];
    it = g_held_folders.erase(it);
  }
}

// Where a folder is now: a held one can be at another path than its saved one. Doesn't look at it.
NSString* CurrentExternalLibraryPath(NSString* path) {
  std::lock_guard<std::mutex> lock(g_held_folders_mutex);
  for (const HeldExternalLibraryFolder& held : g_held_folders) {
    if ([held.path isEqualToString:path] && held.url.path.length > 0) {
      return [[held.url.path retain] autorelease];
    }
  }
  return path;
}

// Nil when the folder isn't held or can't be read now (the share was
// disconnected).
NSURL* HeldExternalLibraryURL(NSString* path) {
  if (![path isKindOfClass:[NSString class]]) {
    return nil;
  }
  NSURL* url = nil;
  {
    std::lock_guard<std::mutex> lock(g_held_folders_mutex);
    for (const HeldExternalLibraryFolder& held : g_held_folders) {
      if ([held.path isEqualToString:path]) {
        url = [[held.url retain] autorelease];
        break;
      }
    }
  }
  // The check asks the server, which can block for as long as it is stalled:
  // never on the main thread. A folder that went away fails when it is used.
  if (url && ![NSThread isMainThread] && access(url.fileSystemRepresentation, R_OK) != 0) {
    XELOGW("iOS: A linked folder that was open can't be read: errno {}", errno);
    return nil;
  }
  return url;
}

// The path without the six random characters iOS puts before a share's name at
// every mount, so the same folder compares equal after a reconnect, and
// without the "/private" that only some calls put before a path.
std::string StableExternalLibraryPath(NSString* path) {
  constexpr size_t kMountPrefixLength = 6;
  std::string stable = [path isKindOfClass:[NSString class]] ? [path UTF8String] : "";
  const size_t mount = stable.find(kSMBMountDirectory);
  if (mount != std::string::npos) {
    stable.erase(mount + sizeof(kSMBMountDirectory) - 1, kMountPrefixLength);
  }
  if (stable.starts_with("/private/")) {
    stable.erase(0, std::strlen("/private"));
  }
  return stable;
}

// "domain code 'text'", then the same for each underlying error.
std::string DescribeErrorForLog(NSError* error) {
  std::string text;
  for (int depth = 0; error && depth < 4; ++depth) {
    if (depth) {
      text += " <- ";
    }
    text += [error.domain UTF8String];
    text += " " + std::to_string(error.code);
    // Foundation's descriptions quote the file or folder by name.
    if (error.localizedDescription) {
      NSString* description = [error.localizedDescription
          stringByReplacingOccurrencesOfString:@"\u201c[^\u201d]*\u201d"
                                    withString:@"\u201c<name>\u201d"
                                       options:NSRegularExpressionSearch
                                         range:NSMakeRange(0, error.localizedDescription.length)];
      text += " '" + xe::strip_pii([description UTF8String]) + "'";
    }
    error = error.userInfo[NSUnderlyingErrorKey];
  }
  return text.empty() ? "no error given" : text;
}

NSArray<NSDictionary*>* ExternalLibraryLocationRecords() {
  id records =
      [[NSUserDefaults standardUserDefaults] objectForKey:kExternalLibraryLocationsDefaultsKey];
  if (![records isKindOfClass:[NSArray class]]) {
    return @[];
  }
  return (NSArray<NSDictionary*>*)records;
}

NSArray* ExternalLibraryHiddenGameRecords() {
  id records =
      [[NSUserDefaults standardUserDefaults] objectForKey:kExternalLibraryHiddenGamesDefaultsKey];
  if (![records isKindOfClass:[NSArray class]]) {
    return @[];
  }
  return (NSArray*)records;
}

NSMutableSet<NSString*>* ExternalLibraryHiddenGamePathSet() {
  NSMutableSet<NSString*>* hidden_paths = [NSMutableSet set];
  for (id record in ExternalLibraryHiddenGameRecords()) {
    if ([record isKindOfClass:[NSString class]] && [record length] > 0) {
      [hidden_paths addObject:(NSString*)record];
      continue;
    }
    if ([record isKindOfClass:[NSDictionary class]]) {
      NSString* path = [(NSDictionary*)record objectForKey:kExternalLibraryHiddenGamePathKey];
      if ([path isKindOfClass:[NSString class]] && path.length > 0) {
        [hidden_paths addObject:path];
      }
    }
  }
  return hidden_paths;
}

NSString* ExternalLibraryHiddenGamePathKey(const std::filesystem::path& path) {
  return ToNSString(WeaklyCanonicalOrAbsolute(path).string());
}

uint32_t UInt32FromObject(id value) {
  if (![value respondsToSelector:@selector(unsignedLongLongValue)]) {
    return 0;
  }
  unsigned long long raw = [value unsignedLongLongValue];
  return raw <= UINT32_MAX ? static_cast<uint32_t>(raw) : 0;
}

uint8_t UInt8FromObject(id value) {
  if (![value respondsToSelector:@selector(unsignedLongLongValue)]) {
    return 0;
  }
  unsigned long long raw = [value unsignedLongLongValue];
  return raw <= UINT8_MAX ? static_cast<uint8_t>(raw) : 0;
}

std::vector<IOSHiddenExternalGame> HiddenExternalGameRecordsForScan() {
  std::vector<IOSHiddenExternalGame> hidden_games;
  for (id record in ExternalLibraryHiddenGameRecords()) {
    IOSHiddenExternalGame hidden_game;
    if ([record isKindOfClass:[NSString class]]) {
      NSString* path = (NSString*)record;
      if (path.length == 0) {
        continue;
      }
      hidden_game.path =
          WeaklyCanonicalOrAbsolute(std::filesystem::path(std::string([path UTF8String])));
      hidden_games.push_back(std::move(hidden_game));
      continue;
    }
    if (![record isKindOfClass:[NSDictionary class]]) {
      continue;
    }
    NSDictionary* dictionary = (NSDictionary*)record;
    NSString* path = [dictionary objectForKey:kExternalLibraryHiddenGamePathKey];
    if (![path isKindOfClass:[NSString class]] || path.length == 0) {
      continue;
    }
    hidden_game.path =
        WeaklyCanonicalOrAbsolute(std::filesystem::path(std::string([path UTF8String])));
    hidden_game.title_id =
        UInt32FromObject([dictionary objectForKey:kExternalLibraryHiddenGameTitleIDKey]);
    hidden_game.media_id =
        UInt32FromObject([dictionary objectForKey:kExternalLibraryHiddenGameMediaIDKey]);
    hidden_game.disc_number =
        UInt8FromObject([dictionary objectForKey:kExternalLibraryHiddenGameDiscNumberKey]);
    hidden_game.disc_count =
        UInt8FromObject([dictionary objectForKey:kExternalLibraryHiddenGameDiscCountKey]);
    hidden_games.push_back(std::move(hidden_game));
  }
  return hidden_games;
}

NSDictionary* HiddenExternalGameRecordForPath(const std::filesystem::path& path,
                                              NSString** hiddenName) {
  IOSDiscoveredGame game;
  const bool has_game_identity = BuildDiscoveredGameFromPath(path, &game);
  NSString* path_key = ExternalLibraryHiddenGamePathKey(path);
  NSMutableDictionary* record =
      [NSMutableDictionary dictionaryWithObject:path_key forKey:kExternalLibraryHiddenGamePathKey];
  if (has_game_identity) {
    if (!game.title.empty()) {
      [record setObject:ToNSString(game.title) forKey:kExternalLibraryHiddenGameNameKey];
    }
    if (game.title_id) {
      [record setObject:@(game.title_id) forKey:kExternalLibraryHiddenGameTitleIDKey];
    }
    if (game.media_id) {
      [record setObject:@(game.media_id) forKey:kExternalLibraryHiddenGameMediaIDKey];
    }
    if (game.disc_number) {
      [record setObject:@(game.disc_number) forKey:kExternalLibraryHiddenGameDiscNumberKey];
    }
    if (game.disc_count) {
      [record setObject:@(game.disc_count) forKey:kExternalLibraryHiddenGameDiscCountKey];
    }
  }

  if (hiddenName) {
    NSString* display_name = [record objectForKey:kExternalLibraryHiddenGameNameKey];
    if (![display_name isKindOfClass:[NSString class]] || display_name.length == 0) {
      std::string filename = path.filename().string();
      display_name = ToNSString(filename.empty() ? path.string() : filename);
    }
    *hiddenName = display_name;
  }
  return record;
}

struct ExternalLibraryBookmarkStyle {
  NSString* key;
  NSURLBookmarkCreationOptions options;
  const char* name;
};
// In the order they are tried.
const ExternalLibraryBookmarkStyle kExternalLibraryBookmarkStyles[] = {
    {kExternalLibraryFullBookmarkKey, 0, "full"},
    {kExternalLibraryBookmarkKey, NSURLBookmarkCreationMinimalBookmark, "minimal"},
};

// A bookmark that resolves but reports stale (the folder moved or the volume
// was re-mounted) is still good once re-created from the resolved URL. The
// saved list is only ever edited on the main thread, so the replacement is
// hopped there; the new bookmark is made now, while the folder is open.
void RefreshStaleExternalLibraryBookmark(NSDictionary* record, NSURL* url) {
  NSMutableDictionary* fresh_bookmarks = [NSMutableDictionary dictionary];
  for (const ExternalLibraryBookmarkStyle& style : kExternalLibraryBookmarkStyles) {
    if (NSData* bookmark = [url bookmarkDataWithOptions:style.options
                         includingResourceValuesForKeys:nil
                                          relativeToURL:nil
                                                  error:nil]) {
      [fresh_bookmarks setObject:bookmark forKey:style.key];
    }
  }
  if (!fresh_bookmarks.count) {
    return;
  }
  NSDictionary* old_record = [[record copy] autorelease];
  NSString* new_path = [[url.path copy] autorelease];
  NSString* name = [[[record objectForKey:kExternalLibraryNameKey] copy] autorelease];
  dispatch_async(dispatch_get_main_queue(), ^{
    NSMutableArray<NSDictionary*>* records =
        [[ExternalLibraryLocationRecords() mutableCopy] autorelease];
    for (NSUInteger i = 0; i < records.count; ++i) {
      NSDictionary* existing = records[i];
      if (![existing isEqual:old_record]) {
        continue;
      }
      NSMutableDictionary* updated = [[existing mutableCopy] autorelease];
      [updated addEntriesFromDictionary:fresh_bookmarks];
      if (new_path.length > 0) {
        [updated setObject:new_path forKey:kExternalLibraryPathKey];
      }
      if (name.length > 0) {
        [updated setObject:name forKey:kExternalLibraryNameKey];
      }
      records[i] = updated;
      [[NSUserDefaults standardUserDefaults] setObject:records
                                                forKey:kExternalLibraryLocationsDefaultsKey];
      XELOGI("iOS: Refreshed stale external library bookmark");
      break;
    }
  });
}

// Connecting can take long: never on the main thread, and at most every ten
// seconds for a folder, as a scan resolves each one more than once.
bool MayTryConnectingExternalLibrary(NSDictionary* record) {
  NSString* path = [record objectForKey:kExternalLibraryPathKey];
  if ([NSThread isMainThread] || ![path isKindOfClass:[NSString class]]) {
    return false;
  }
  static std::mutex mutex;
  static std::map<std::string, std::chrono::steady_clock::time_point> last_tries;
  const auto now = std::chrono::steady_clock::now();
  std::lock_guard<std::mutex> lock(mutex);
  const auto [last, first_try] = last_tries.try_emplace([path UTF8String], now);
  if (!first_try && now - last->second < std::chrono::seconds(10)) {
    return false;
  }
  last->second = now;
  return true;
}

struct ExternalLibraryResolution {
  NSURLBookmarkResolutionOptions options;
  const char* name;
};
// The first is for every use; the second may connect to the server. Not on a Mac: there it asks
// the user to connect, or waits for a server that is gone.
const ExternalLibraryResolution kExternalLibraryResolutions[] = {
    {NSURLBookmarkResolutionWithoutUI | NSURLBookmarkResolutionWithoutImplicitStartAccessing,
     "no UI"},
#if !TARGET_OS_MACCATALYST
    {NSURLBookmarkResolutionWithoutImplicitStartAccessing, "may connect"},
#endif
};

// Nil, with the reason logged, if this style of the record's bookmark is absent
// or doesn't resolve.
NSURL* ResolveExternalLibraryBookmark(NSDictionary* record,
                                      const ExternalLibraryBookmarkStyle& style,
                                      const ExternalLibraryResolution& resolution, BOOL* stale,
                                      NSError** error) {
  NSData* bookmark = [record objectForKey:style.key];
  if (![bookmark isKindOfClass:[NSData class]] || bookmark.length == 0) {
    return nil;
  }
  NSError* resolve_error = nil;
  NSURL* url = [NSURL URLByResolvingBookmarkData:bookmark
                                         options:resolution.options
                                   relativeToURL:nil
                             bookmarkDataIsStale:stale
                                           error:&resolve_error];
  if (!url) {
    XELOGW("iOS: Linked folder bookmark ({}; {}) didn't resolve: {}", style.name, resolution.name,
           DescribeErrorForLog(resolve_error));
    if (error) {
      *error = resolve_error;
    }
  }
  return url;
}

// Opens the folder and keeps it open. A folder held before under this path is
// replaced without being closed, as that would close the new one too. False, and closed again,
// if the record (nil for a folder being linked) was unlinked while its server was asked.
bool HoldExternalLibraryFolder(NSString* path, NSURL* url, NSDictionary* record, bool* granted) {
  *granted = [url startAccessingSecurityScopedResource];
  if (![path isKindOfClass:[NSString class]]) {
    return true;
  }
  std::lock_guard<std::mutex> lock(g_held_folders_mutex);
  if (record && ![ExternalLibraryLocationRecords() containsObject:record]) {
    // Not closed if it was linked again or its record renewed: that would close it there too.
    const std::string url_path = StableExternalLibraryPath(url.path);
    for (const HeldExternalLibraryFolder& held : g_held_folders) {
      if (StableExternalLibraryPath(held.url.path) == url_path) {
        return true;
      }
    }
    [url stopAccessingSecurityScopedResource];
    return false;
  }
  for (HeldExternalLibraryFolder& held : g_held_folders) {
    if ([held.path isEqualToString:path]) {
      [url retain];
      [held.url release];
      held.url = url;
      return true;
    }
  }
  g_held_folders.push_back({[path copy], [url retain]});
  return true;
}

// Tries the saved bookmarks only, and keeps the folder open.
NSURL* ResolveExternalLibraryBookmarks(NSDictionary* record, NSError** error) {
  // Resolving a network folder's bookmark asks the server: never on the main
  // thread. The scans resolve it, and keep it open, in the background.
  NSString* saved_path = [record objectForKey:kExternalLibraryPathKey];
  if ([NSThread isMainThread] && MayAskServer(saved_path)) {
    XELOGW("iOS: Not resolving a network folder's bookmark on the main thread");
    return nil;
  }
  const bool may_connect = MayTryConnectingExternalLibrary(record);
  for (const ExternalLibraryResolution& resolution : kExternalLibraryResolutions) {
    const bool quiet = &resolution == &kExternalLibraryResolutions[0];
    if (!quiet && !may_connect) {
      break;
    }
    for (const ExternalLibraryBookmarkStyle& style : kExternalLibraryBookmarkStyles) {
      BOOL stale = NO;
      NSURL* url = ResolveExternalLibraryBookmark(record, style, resolution, &stale, error);
      if (!url) {
        continue;
      }
      bool granted = false;
      if (!HoldExternalLibraryFolder(saved_path, url, record, &granted)) {
        return nil;
      }
      XELOGI("iOS: Linked folder bookmark ({}; {}) resolved: stale {}, security-scoped {}",
             style.name, resolution.name, BoolForLog(stale), BoolForLog(granted));
      if (stale) {
        // Usable: renew the saved bookmark and report the folder as available.
        RefreshStaleExternalLibraryBookmark(record, url);
      }
      return url;
    }
  }
  return nil;
}

NSURL* ResolveExternalLibraryRecordNow(NSDictionary* record, NSError** error) {
  if (NSURL* held = HeldExternalLibraryURL([record objectForKey:kExternalLibraryPathKey])) {
    return held;
  }
  return ResolveExternalLibraryBookmarks(record, error);
}

// How long opening a folder on a server may take.
#if TARGET_OS_MACCATALYST
constexpr std::chrono::seconds kOpenServerFolderTimeout{5};
#else
constexpr std::chrono::seconds kOpenServerFolderTimeout = kIOSLibraryServerCallTimeout;
#endif

// Without `ask_again`, a folder on a server that couldn't be opened the last time isn't tried.
NSURL* ResolveExternalLibraryRecord(NSDictionary* record, BOOL* stale, NSError** error,
                                    bool ask_again) {
  if (stale) {
    *stale = NO;
  }
  if (![record isKindOfClass:[NSDictionary class]]) {
    return nil;
  }
  NSString* path = [record objectForKey:kExternalLibraryPathKey];
  // On the main thread a network folder isn't asked at all (see HeldExternalLibraryURL and
  // ResolveExternalLibraryBookmarks). Elsewhere a server that doesn't answer is given up on.
  if ([NSThread isMainThread] || !MayAskServer(path)) {
    return ResolveExternalLibraryRecordNow(record, error);
  }
  const std::string key = [path UTF8String];
  {
    std::unique_lock<std::mutex> lock(g_unopened_folders_mutex);
    g_folder_answered.wait(lock, [&] { return !g_folders_being_opened.contains(key); });
    const auto unopened = g_unopened_folders.find(key);
    if (unopened != g_unopened_folders.end() && (!ask_again || unopened->second)) {
      return nil;
    }
    g_folders_being_opened.insert(key);
  }
  // Written under g_unopened_folders_mutex. Whoever is done last, the call or this, frees it.
  struct Answer {
    bool returned = false;
    NSURL* url = nil;
    NSError* error = nil;
    ~Answer() {
      [url release];
      [error release];
    }
  };
  const auto answer = std::make_shared<Answer>();
  [record retain];
  const bool answered =
      CallIOSLibraryIOWithTimeout(
          [record, key, answer]() {
            NSURL* url = nil;
            NSError* resolve_error = nil;
            @autoreleasepool {
              url = [ResolveExternalLibraryRecordNow(record, &resolve_error) retain];
              [resolve_error retain];
            }
            [record release];
            std::lock_guard<std::mutex> lock(g_unopened_folders_mutex);
            answer->returned = true;
            answer->url = url;
            answer->error = resolve_error;
            if (url) {
              g_unopened_folders.erase(key);
            } else {
              g_unopened_folders[key] = false;
            }
            return true;
          },
          kOpenServerFolderTimeout)
          .has_value();
  std::lock_guard<std::mutex> lock(g_unopened_folders_mutex);
  g_folders_being_opened.erase(key);
  g_folder_answered.notify_all();
  if (!answered) {
    if (!answer->returned) {
      g_unopened_folders[key] = true;
    }
    XELOGW("iOS: A network folder didn't answer in {} s", kOpenServerFolderTimeout.count());
    return nil;
  }
  if (error) {
    *error = [[answer->error retain] autorelease];
  }
  return [[answer->url retain] autorelease];
}

NSString* ExternalLibraryRecordName(NSDictionary* record, NSURL* resolved_url) {
  NSString* name = [record objectForKey:kExternalLibraryNameKey];
  if ([name isKindOfClass:[NSString class]] && name.length > 0) {
    return name;
  }
  return resolved_url.lastPathComponent.length > 0 ? resolved_url.lastPathComponent
                                                   : resolved_url.path;
}

BOOL RecordPathContainsGamePath(NSDictionary* record,
                                const std::filesystem::path& normalized_game_path) {
  NSString* stored_path = [record objectForKey:kExternalLibraryPathKey];
  if (![stored_path isKindOfClass:[NSString class]] || stored_path.length == 0) {
    return NO;
  }
  for (NSString* path in @[ stored_path, CurrentExternalLibraryPath(stored_path) ]) {
    const std::filesystem::path root = WeaklyCanonicalOrAbsolute(std::string([path UTF8String]));
    if (PathIsInDirectory(normalized_game_path, root)) {
      return YES;
    }
  }
  return NO;
}

// Opens the folder only if its saved path doesn't say.
BOOL ExternalLibraryRecordContainsPath(NSDictionary* record,
                                       const std::filesystem::path& normalized_game_path,
                                       NSURL** resolvedURL, NSError** resolveError) {
  BOOL record_matches_path = RecordPathContainsGamePath(record, normalized_game_path);
  BOOL stale = NO;
  NSError* local_resolve_error = nil;
  NSURL* url = record_matches_path
                   ? nil
                   : ResolveExternalLibraryRecord(record, &stale, &local_resolve_error, false);
  if (url.path.length > 0) {
    std::filesystem::path root_path =
        WeaklyCanonicalOrAbsolute(std::filesystem::path(std::string([url.path UTF8String])));
    record_matches_path = record_matches_path || PathIsInDirectory(normalized_game_path, root_path);
  }
  if (resolvedURL) {
    *resolvedURL = url;
  }
  if (resolveError) {
    *resolveError = local_resolve_error;
  }
  return record_matches_path;
}

bool IsHiddenExternalGamePath(const std::filesystem::path& path, NSSet<NSString*>* hidden_paths) {
  if (!hidden_paths.count) {
    return false;
  }
  return [hidden_paths containsObject:ExternalLibraryHiddenGamePathKey(path)];
}

bool IsHiddenExternalGameIdentity(const IOSDiscoveredGame& game,
                                  const std::vector<IOSHiddenExternalGame>& hidden_games) {
  if (!game.title_id) {
    return false;
  }
  for (const IOSHiddenExternalGame& hidden_game : hidden_games) {
    if (!hidden_game.title_id || hidden_game.title_id != game.title_id) {
      continue;
    }
    // A mismatch only rules out this hidden record - other hidden records may
    // still match (e.g. several hidden discs or copies of the same title).
    if (hidden_game.media_id && game.media_id) {
      if (hidden_game.media_id == game.media_id) {
        return true;
      }
      continue;
    }
    if (hidden_game.disc_number && game.disc_number &&
        hidden_game.disc_number == game.disc_number) {
      if (hidden_game.disc_count == game.disc_count || !hidden_game.disc_count ||
          !game.disc_count) {
        return true;
      }
      continue;
    }
    if (!hidden_game.media_id && !game.media_id && !hidden_game.disc_number && !game.disc_number) {
      return true;
    }
  }
  return false;
}

std::string LibrarySourceLabel(bool is_external) { return is_external ? "External" : "Imported"; }

void ApplyScanRootSourceToGame(IOSDiscoveredGame* game, const IOSGameLibraryScanRoot& root) {
  if (!game) {
    return;
  }
  game->is_external = root.is_external;
  game->external_location_name = root.external_location_name;
  const std::string source_label = LibrarySourceLabel(root.is_external);
  for (IOSDiscoveredGame::Disc& disc : game->discs) {
    disc.is_external = root.is_external;
    disc.has_imported_source = !root.is_external;
    disc.has_external_source = root.is_external;
    disc.source_label = source_label;
  }
}

// False for the shared folders a loose file ends up in (Documents/Inbox from
// AirDrop or Open-in, the top of Downloads or iCloud Drive): relocating one of
// those would sweep up unrelated files.
bool IsGameSpecificContainerFolder(const std::filesystem::path& container,
                                   const std::filesystem::path& documents) {
  if (container == documents / "Inbox") {
    return false;
  }
  const std::string name = container.filename().string();
  static const char* const kSharedFolderNames[] = {
      "Inbox",        "Documents", "Downloads",        "Desktop",
      "tmp",          "Library",   "iCloud Drive",     "com~apple~CloudDocs",
      "Mobile Documents"};
  for (const char* shared : kSharedFolderNames) {
    if (strcasecmp(name.c_str(), shared) == 0) {
      return false;
    }
  }
  return !name.empty() && container != container.root_path();
}

}  // namespace

std::filesystem::path IOSImportedGamesDirectory() {
  return xe_get_ios_documents_path() / "games";
}

std::filesystem::path NormalizedIOSLibraryPath(const std::filesystem::path& path) {
  return WeaklyCanonicalOrAbsolute(path);
}

bool IsPathInIOSImportedGamesDirectory(const std::filesystem::path& path) {
  return PathIsInDirectory(WeaklyCanonicalOrAbsolute(path),
                           WeaklyCanonicalOrAbsolute(IOSImportedGamesDirectory()));
}

bool IsPathInIOSDocumentsInbox(const std::filesystem::path& path) {
  return PathIsInDirectory(WeaklyCanonicalOrAbsolute(path),
                           WeaklyCanonicalOrAbsolute(xe_get_ios_documents_path() / "Inbox"));
}

void CleanupIOSDocumentsInbox(const std::filesystem::path& keep_path) {
  const std::filesystem::path inbox = xe_get_ios_documents_path() / "Inbox";
  std::error_code ec;
  if (!std::filesystem::is_directory(inbox, ec)) {
    return;
  }
  const std::filesystem::path keep =
      keep_path.empty() ? std::filesystem::path() : WeaklyCanonicalOrAbsolute(keep_path);
  size_t removed = 0;
  std::filesystem::directory_iterator it(inbox, ec);
  std::filesystem::directory_iterator end;
  std::vector<std::filesystem::path> entries;
  for (; !ec && it != end; it.increment(ec)) {
    entries.push_back(it->path());
  }
  for (const std::filesystem::path& entry : entries) {
    if (!keep.empty() && PathIsInDirectory(keep, WeaklyCanonicalOrAbsolute(entry))) {
      continue;
    }
    std::error_code remove_ec;
    std::filesystem::remove_all(entry, remove_ec);
    if (!remove_ec) {
      ++removed;
    }
  }
  if (removed) {
    XELOGI("iOS: Cleared {} leftover item(s) from Documents/Inbox", removed);
  }
}

std::filesystem::path ImportGameIntoIOSLibrary(NSURL* source_url, NSError** error) {
  XeniaIOSFileTransfer* transfer = [[[XeniaIOSFileTransfer alloc] init] autorelease];
  return ImportGameIntoIOSLibrary(source_url, transfer, nil, error);
}

std::filesystem::path ImportGameIntoIOSLibrary(NSURL* source_url, XeniaIOSFileTransfer* transfer,
                                               XeniaIOSFileTransferProgress progress,
                                               NSError** error) {
  std::filesystem::path source_path([source_url.path UTF8String]);
  std::filesystem::path documents_path = xe_get_ios_documents_path();
  std::filesystem::path library_path = IOSImportedGamesDirectory();

  std::error_code ec;
  auto weak_source = std::filesystem::weakly_canonical(source_path, ec);
  if (ec) {
    weak_source = std::filesystem::absolute(source_path, ec);
    ec.clear();
  }
  std::filesystem::create_directories(library_path, ec);
  if (ec) {
    if (error) {
      *error = [NSError
          errorWithDomain:@"XeniaIOSImport"
                     code:1001
                 userInfo:@{
                   NSLocalizedDescriptionKey : [NSString
                       stringWithFormat:NSLocalizedString(@"Failed creating library folder: %s",
                                                          @"game library store: user-visible text"),
                                        ec.message().c_str()]
                 }];
    }
    return {};
  }
  XeniaIOSExcludeFromBackup(ToNSString(library_path.string()));

  auto weak_library = std::filesystem::weakly_canonical(library_path, ec);
  if (ec) {
    weak_library = std::filesystem::absolute(library_path, ec);
  }
  ec.clear();
  if (PathIsInDirectory(weak_source, weak_library)) {
    return weak_source;
  }

  auto weak_documents = std::filesystem::weakly_canonical(documents_path, ec);
  if (ec) {
    weak_documents = std::filesystem::absolute(documents_path, ec);
  }
  ec.clear();
  const bool source_inside_documents = PathIsInDirectory(weak_source, weak_documents);
  const bool source_has_sidecar = HasContentSidecarDataDirectory(source_path);
  const bool should_move_source = source_inside_documents &&
                                  std::filesystem::is_regular_file(source_path, ec) &&
                                  !source_has_sidecar;
  ec.clear();

  // A folder-based game (an extracted default.xex / default.xbe) is a whole
  // directory of companion files. Relocating only the .xex would orphan it from
  // its data and it would not boot, so move/copy the entire container folder and
  // return the launchable inside the relocated copy.
  if (IsDefaultXexPath(source_path) || IsDefaultXbePath(source_path)) {
    const std::filesystem::path container = source_path.parent_path();
    std::error_code container_ec;
    std::filesystem::path weak_container =
        std::filesystem::weakly_canonical(container, container_ec);
    if (container_ec) {
      weak_container = std::filesystem::absolute(container, container_ec);
    }
    container_ec.clear();
    const bool container_is_relocatable =
        !container.empty() && std::filesystem::is_directory(container, container_ec) &&
        weak_container != weak_documents && weak_container != weak_library &&
        !PathIsInDirectory(weak_library, weak_container) &&
        IsGameSpecificContainerFolder(weak_container, weak_documents);
    container_ec.clear();
    if (!container_is_relocatable) {
      // A lone default.xex can't boot without its folder, and the folder here
      // is shared with other files.
      if (error) {
        *error = [NSError
            errorWithDomain:@"XeniaIOSImport"
                       code:1002
                   userInfo:@{
                     NSLocalizedDescriptionKey : NSLocalizedString(
                         @"A game folder's default.xex needs the rest of its folder. Put the game "
                         @"in its own folder, then import or link that folder.",
                         @"game library store: user-visible text")
                   }];
      }
      return {};
    }
    if (container_is_relocatable) {
      std::filesystem::path destination_dir = library_path / container.filename();
      const std::string base_name = destination_dir.filename().string();
      for (int attempt = 2; std::filesystem::exists(destination_dir); ++attempt) {
        destination_dir = library_path / (base_name + " (" + std::to_string(attempt) + ")");
      }
      NSString* container_ns = ToNSString(container.string());
      NSString* destination_dir_ns = ToNSString(destination_dir.string());
      // Inside Documents this is a same-volume rename; elsewhere it is a copy
      // through ".part" with progress and cancel.
      const BOOL relocated =
          source_inside_documents
              ? [[NSFileManager defaultManager] moveItemAtPath:container_ns
                                                        toPath:destination_dir_ns
                                                         error:error]
              : [transfer copyPairs:@[ @[ container_ns, destination_dir_ns ] ]
                           progress:progress
                              error:error];
      if (!relocated) {
        return {};
      }
      XELOGD("iOS: Relocated folder game container {} -> {}", xe::strip_pii(container.string()),
             xe::strip_pii(destination_dir.string()));
      return destination_dir / source_path.filename();
    }
  }

  std::filesystem::path destination = library_path / source_path.filename();
  std::filesystem::path stem = destination.stem();
  std::filesystem::path extension = destination.extension();
  for (int attempt = 2; std::filesystem::exists(destination); ++attempt) {
    destination =
        library_path / std::filesystem::path(stem.string() + " (" + std::to_string(attempt) + ")" +
                                             extension.string());
  }

  NSString* source_ns = source_url.path;
  NSString* destination_ns = ToNSString(destination.string());
  if (should_move_source) {
    // Same-volume rename (Inbox, or anywhere else inside Documents).
    if (![[NSFileManager defaultManager] moveItemAtPath:source_ns
                                                 toPath:destination_ns
                                                  error:error]) {
      return {};
    }
    return destination;
  }

  // The main file goes first in the list so it is renamed into place last,
  // after its ".data" sidecar folder.
  NSMutableArray<NSArray<NSString*>*>* pairs =
      [NSMutableArray arrayWithObject:@[ source_ns, destination_ns ]];
  if (source_has_sidecar) {
    std::filesystem::path source_sidecar = source_path;
    source_sidecar += ".data";
    std::filesystem::path destination_sidecar = destination;
    destination_sidecar += ".data";
    std::error_code remove_ec;
    std::filesystem::remove_all(destination_sidecar, remove_ec);
    [pairs addObject:@[ ToNSString(source_sidecar.string()),
    ToNSString(destination_sidecar.string()) ]];
  }
  if (![transfer copyPairs:pairs progress:progress error:error]) {
    return {};
  }
  return destination;
}

bool IsIOSNetworkSharePath(const std::filesystem::path& path) {
  return IsNetworkSharePath(path.string());
}

namespace {

#if TARGET_OS_SIMULATOR || !defined(NDEBUG)
// A test hook's value: from the environment, or a launch argument ("-NAME value", which
// NSUserDefaults reads without saving).
std::string DebugHookValue(const char* name) {
  if (const char* value = getenv(name)) {
    return value;
  }
  NSString* argument = [[NSUserDefaults standardUserDefaults] stringForKey:@(name)];
  return argument ? std::string([argument UTF8String]) : std::string();
}

// XENIA_IOS_DEBUG_LIBRARY_DELAY_MS: N, "stall" for an hour, or "file": an hour
// for each call that starts while Documents/debug-library-stall exists (a
// server that stops answering, then answers again, with the calls made while
// it didn't still blocked); -1 when unset. Set, even to 0, every folder is
// scanned as a server's.
bool DebugLibraryStallFile() {
  static const bool stall_file =
      DebugHookValue("XENIA_IOS_DEBUG_LIBRARY_DELAY_MS") == "file";
  return stall_file;
}

int64_t DebugLibraryDelayMs() {
  static const int64_t delay_ms = [] {
    const std::string hook = DebugHookValue("XENIA_IOS_DEBUG_LIBRARY_DELAY_MS");
    const char* value = hook.c_str();
    if (!*value) {
      return int64_t(-1);
    }
    if (!strcmp(value, "stall")) {
      return int64_t(3600000);
    }
    if (!strcmp(value, "file")) {
      return int64_t(0);
    }
    return std::max(int64_t(0), int64_t(strtoll(value, nullptr, 10)));
  }();
  return delay_ms;
}
#else
bool DebugLibraryStallFile() { return false; }
int64_t DebugLibraryDelayMs() { return -1; }
#endif

}  // namespace

bool IsIOSSlowLibraryPath(const std::filesystem::path& path) {
  return DebugLibraryDelayMs() >= 0 || IsIOSNetworkSharePath(path);
}

void DelayIOSLibraryIOForTest() {
  if (DebugLibraryStallFile()) {
    std::error_code ec;
    if (std::filesystem::exists(xe_get_ios_documents_path() / "debug-library-stall", ec)) {
      std::this_thread::sleep_for(std::chrono::hours(1));
    }
    return;
  }
  if (const int64_t delay_ms = DebugLibraryDelayMs(); delay_ms > 0) {
    std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms));
  }
}

void StartIOSMainThreadWatchdogForTest() {
#if TARGET_OS_SIMULATOR || !defined(NDEBUG)
  if (DebugHookValue("XENIA_IOS_DEBUG_MAIN_WATCHDOG") != "1") {
    return;
  }
  XELOGI("iOS debug: main thread watchdog on");
  std::thread([] {
    while (true) {
      auto answered = std::make_shared<std::atomic<bool>>(false);
      const auto asked = std::chrono::steady_clock::now();
      dispatch_async(dispatch_get_main_queue(), ^{
        *answered = true;
      });
      std::this_thread::sleep_for(std::chrono::milliseconds(250));
      if (*answered) {
        continue;
      }
      while (!*answered) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
      XELOGW("iOS debug: main thread blocked for {} ms",
             std::chrono::duration_cast<std::chrono::milliseconds>(
                 std::chrono::steady_clock::now() - asked)
                 .count());
    }
  }).detach();
#endif
}

// The record to save for a folder, or nil. Can block on a server.
static NSDictionary* CreateExternalLibraryRecord(NSURL* folder_url, NSError** error) {
  if (!folder_url.fileURL) {
    if (error) {
      *error = [NSError errorWithDomain:@"XeniaIOSExternalLibrary"
                                   code:2001
                               userInfo:@{
                                 NSLocalizedDescriptionKey :
                                     NSLocalizedString(@"Selected location is not a folder.",
                                                       @"game library store: user-visible text")
                               }];
    }
    return nil;
  }

  NSNumber* is_directory = nil;
  if (![folder_url getResourceValue:&is_directory forKey:NSURLIsDirectoryKey error:error] ||
      !is_directory.boolValue) {
    if (error && !*error) {
      *error = [NSError errorWithDomain:@"XeniaIOSExternalLibrary"
                                   code:2002
                               userInfo:@{
                                 NSLocalizedDescriptionKey :
                                     NSLocalizedString(@"Selected location is not a folder.",
                                                       @"game library store: user-visible text")
                               }];
    }
    return nil;
  }

  NSString* path = folder_url.path ?: @"";
  NSString* name = folder_url.lastPathComponent.length > 0 ? folder_url.lastPathComponent : path;
  const bool network_share = IsNetworkSharePath([path UTF8String]);
  if (network_share) {
    // The share's own name, without what iOS puts before it.
    const std::string stable_name =
        std::filesystem::path(StableExternalLibraryPath(path)).filename().string();
    if (!stable_name.empty()) {
      name = ToNSString(stable_name);
    }
  }
  NSMutableDictionary* new_record = [NSMutableDictionary dictionaryWithDictionary:@{
    kExternalLibraryPathKey : path,
    kExternalLibraryNameKey : name
        ?: NSLocalizedString(@"External Library", @"game library store: user-visible text"),
  }];
  NSError* bookmark_error = nil;
  bool has_bookmark = false;
  for (const ExternalLibraryBookmarkStyle& style : kExternalLibraryBookmarkStyles) {
    NSData* bookmark = [folder_url bookmarkDataWithOptions:style.options
                            includingResourceValuesForKeys:nil
                                             relativeToURL:nil
                                                     error:&bookmark_error];
    if (bookmark) {
      [new_record setObject:bookmark forKey:style.key];
      has_bookmark = true;
    } else {
      XELOGW("iOS: No bookmark ({}) for the linked folder: {}", style.name,
             DescribeErrorForLog(bookmark_error));
    }
  }
  // A network folder still works for this session, through the held folder.
  if (!has_bookmark && !network_share) {
    if (error) {
      *error = bookmark_error;
    }
    return nil;
  }

  return new_record;
}

// Closes the folders that are no longer in the list. Only after it is saved: a server's late
// answer looks there whether to keep the folder open.
static void SaveExternalLibraryRecords(NSArray<NSDictionary*>* records) {
  NSArray<NSDictionary*>* old_records = ExternalLibraryLocationRecords();
  [[NSUserDefaults standardUserDefaults] setObject:records
                                            forKey:kExternalLibraryLocationsDefaultsKey];
  NSArray* paths = [records valueForKey:kExternalLibraryPathKey];
  for (NSDictionary* record in old_records) {
    NSString* path = [record objectForKey:kExternalLibraryPathKey];
    if (![paths containsObject:path]) {
      CloseHeldExternalLibraryFolder(path);
    }
  }
  InvalidateExternalLibraryLocationCache();
}

static void SaveExternalLibraryRecord(NSDictionary* new_record) {
  // Picking a folder again replaces its record. A share has a new path after
  // each reconnect, which ends the old one, so it is matched by name.
  NSString* path = [new_record objectForKey:kExternalLibraryPathKey];
  const std::string stable_path = StableExternalLibraryPath(path);
  NSMutableArray<NSDictionary*>* records =
      [[ExternalLibraryLocationRecords() mutableCopy] autorelease];
  for (NSInteger i = static_cast<NSInteger>(records.count) - 1; i >= 0; --i) {
    NSString* existing_path =
        [records[static_cast<NSUInteger>(i)] objectForKey:kExternalLibraryPathKey];
    if (![existing_path isKindOfClass:[NSString class]]) {
      continue;
    }
    if (StableExternalLibraryPath(existing_path) == stable_path) {
      [records removeObjectAtIndex:static_cast<NSUInteger>(i)];
    }
  }
  [records addObject:new_record];
  {
    // The user could open it just now, so it is asked again.
    std::lock_guard<std::mutex> lock(g_unopened_folders_mutex);
    g_unopened_folders.erase([path UTF8String]);
  }
  SaveExternalLibraryRecords(records);
}

void LinkIOSExternalLibraryLocation(NSURL* folder_url,
                                    void (^completion)(BOOL linked, NSError* error)) {
  // Opened before anything else, and kept open.
  bool granted = false;
  HoldExternalLibraryFolder(folder_url.path, folder_url, nil, &granted);
  const auto start = std::chrono::steady_clock::now();
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    NSError* error = nil;
    NSDictionary* record = CreateExternalLibraryRecord(folder_url, &error);
    XELOGI("iOS: Linking '{}' took {} ms (security-scoped: {}): {}",
           folder_url.path ? xe::strip_pii([folder_url.path UTF8String]) : "",
           std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                                 start)
               .count(),
           BoolForLog(granted), record ? "ok" : DescribeErrorForLog(error));
    dispatch_async(dispatch_get_main_queue(), ^{
      if (record) {
        SaveExternalLibraryRecord(record);
      }
      completion(record != nil, error);
    });
  });
}

std::vector<IOSExternalLibraryLocation> SavedIOSExternalLibraryLocations() {
  std::vector<IOSExternalLibraryLocation> locations;
  for (NSDictionary* record in ExternalLibraryLocationRecords()) {
    NSString* path = [record objectForKey:kExternalLibraryPathKey];
    if (![path isKindOfClass:[NSString class]] || path.length == 0) {
      continue;
    }
    IOSExternalLibraryLocation location;
    NSString* name = ExternalLibraryRecordName(record, nil);
    location.name = [name UTF8String] ?: "";
    location.path = std::filesystem::path(std::string([path UTF8String]));
    location.network_share = MayAskServer(path);
    location.available = !location.network_share;
    locations.push_back(std::move(location));
  }
  return locations;
}

void DropIOSGamesOfDisconnectedFolders(std::vector<IOSDiscoveredGame>* games) {
  @autoreleasepool {
    std::vector<std::string> gone;
    for (NSDictionary* record in ExternalLibraryLocationRecords()) {
      NSString* path = [record objectForKey:kExternalLibraryPathKey];
      if ([path isKindOfClass:[NSString class]] &&
          VolumeOfPath([path UTF8String]) == PathVolume::kGone) {
        gone.push_back(StableExternalLibraryPath(path) + "/");
      }
    }
    std::erase_if(*games, [&](const IOSDiscoveredGame& game) {
      const std::string path = StableExternalLibraryPath(ToNSString(game.path.string()));
      return game.is_external &&
             std::any_of(gone.begin(), gone.end(),
                         [&](const std::string& root) { return path.starts_with(root); });
    });
  }
}

std::vector<IOSExternalLibraryLocation> ListIOSExternalLibraryLocations() {
  std::vector<IOSExternalLibraryLocation> locations;
  uint64_t changes;
  {
    std::lock_guard<std::mutex> lock(g_location_cache_mutex);
    changes = g_location_changes;
  }
  for (NSDictionary* record in ExternalLibraryLocationRecords()) {
    if (![record isKindOfClass:[NSDictionary class]]) {
      continue;
    }
    BOOL stale = NO;
    NSError* error = nil;
    NSURL* url = ResolveExternalLibraryRecord(record, &stale, &error, true);
    IOSExternalLibraryLocation location;
    NSString* name = ExternalLibraryRecordName(record, url);
    location.name =
        name.length > 0 ? std::string([name UTF8String]) : std::string("External Library");
    NSString* path_string =
        url.path.length > 0 ? url.path : [record objectForKey:kExternalLibraryPathKey];
    if ([path_string isKindOfClass:[NSString class]] && path_string.length > 0) {
      location.path = std::filesystem::path(std::string([path_string UTF8String]));
    }
    location.available = url != nil && !stale && url.path.length > 0;
    location.network_share = IsNetworkSharePath(location.path.string());
    locations.push_back(std::move(location));
  }
  {
    std::lock_guard<std::mutex> lock(g_location_cache_mutex);
    if (changes == g_location_changes) {
      g_location_cache = locations;
      g_location_cache_valid = true;
      return locations;
    }
  }
  // A folder was linked or unlinked meanwhile.
  return ListIOSExternalLibraryLocations();
}

bool CachedIOSExternalLibraryLocations(std::vector<IOSExternalLibraryLocation>* locations_out) {
  std::lock_guard<std::mutex> lock(g_location_cache_mutex);
  if (g_location_cache_valid && locations_out) {
    *locations_out = g_location_cache;
  }
  return g_location_cache_valid;
}

BOOL HideIOSExternalLibraryGameAtPath(const std::filesystem::path& path, NSString** hiddenName,
                                      NSError** error) {
  if (hiddenName) {
    *hiddenName = nil;
  }

  const std::filesystem::path normalized_game_path = WeaklyCanonicalOrAbsolute(path);
  BOOL matched = NO;
  for (NSDictionary* record in ExternalLibraryLocationRecords()) {
    if (ExternalLibraryRecordContainsPath(record, normalized_game_path, nullptr, nullptr)) {
      matched = YES;
      break;
    }
  }

  if (!matched) {
    if (error) {
      *error = [NSError errorWithDomain:@"XeniaIOSExternalLibrary"
                                   code:2005
                               userInfo:@{
                                 NSLocalizedDescriptionKey :
                                     NSLocalizedString(@"Linked external game was not found.",
                                                       @"game library store: user-visible text")
                               }];
    }
    return NO;
  }

  NSString* hidden_path_key = ExternalLibraryHiddenGamePathKey(normalized_game_path);
  NSMutableArray* records = [[ExternalLibraryHiddenGameRecords() mutableCopy] autorelease];
  for (NSInteger i = static_cast<NSInteger>(records.count) - 1; i >= 0; --i) {
    id record = records[static_cast<NSUInteger>(i)];
    NSString* record_path = nil;
    if ([record isKindOfClass:[NSString class]]) {
      record_path = (NSString*)record;
    } else if ([record isKindOfClass:[NSDictionary class]]) {
      record_path = [(NSDictionary*)record objectForKey:kExternalLibraryHiddenGamePathKey];
    }
    if ([record_path isKindOfClass:[NSString class]] &&
        [record_path isEqualToString:hidden_path_key]) {
      [records removeObjectAtIndex:static_cast<NSUInteger>(i)];
    }
  }
  [records addObject:HiddenExternalGameRecordForPath(normalized_game_path, hiddenName)];
  [[NSUserDefaults standardUserDefaults] setObject:records
                                            forKey:kExternalLibraryHiddenGamesDefaultsKey];
  [[NSUserDefaults standardUserDefaults] synchronize];
  XELOGI("iOS: Hid external library game {}", xe::strip_pii(normalized_game_path.string()));
  return YES;
}

BOOL RemoveIOSExternalLibraryLocationForPath(const std::filesystem::path& path,
                                             NSString** removedName, NSError** error) {
  if (removedName) {
    *removedName = nil;
  }

  const std::filesystem::path normalized_game_path = WeaklyCanonicalOrAbsolute(path);
  NSMutableArray<NSDictionary*>* records =
      [[ExternalLibraryLocationRecords() mutableCopy] autorelease];
  BOOL removed = NO;
  for (NSInteger i = static_cast<NSInteger>(records.count) - 1; i >= 0; --i) {
    NSDictionary* record = records[static_cast<NSUInteger>(i)];
    NSURL* url = nil;
    BOOL record_matches_path =
        ExternalLibraryRecordContainsPath(record, normalized_game_path, &url, nullptr);
    if (!record_matches_path) {
      continue;
    }

    if (removedName && !*removedName) {
      NSString* name = ExternalLibraryRecordName(record, url);
      *removedName = [[name copy] autorelease];
    }
    [records removeObjectAtIndex:static_cast<NSUInteger>(i)];
    removed = YES;
  }

  if (!removed) {
    if (error) {
      *error = [NSError errorWithDomain:@"XeniaIOSExternalLibrary"
                                   code:2004
                               userInfo:@{
                                 NSLocalizedDescriptionKey :
                                     NSLocalizedString(@"Linked external folder was not found.",
                                                       @"game library store: user-visible text")
                               }];
    }
    return NO;
  }

  SaveExternalLibraryRecords(records);
  XELOGI("iOS: Removed external library location for {}", xe::strip_pii(path.string()));
  return YES;
}

BOOL RemoveIOSExternalLibraryLocationAtRoot(const std::filesystem::path& path,
                                            NSString** removedName, NSError** error) {
  if (removedName) {
    *removedName = nil;
  }

  // Unlike RemoveIOSExternalLibraryLocationForPath, which matches by path
  // containment (intended for "remove the location providing this game"),
  // this matches the record root exactly so that unlinking a folder nested
  // inside another linked folder doesn't also unlink the parent.
  const std::filesystem::path normalized_root = WeaklyCanonicalOrAbsolute(path);
  NSMutableArray<NSDictionary*>* records =
      [[ExternalLibraryLocationRecords() mutableCopy] autorelease];
  BOOL removed = NO;
  for (NSInteger i = static_cast<NSInteger>(records.count) - 1; i >= 0; --i) {
    NSDictionary* record = records[static_cast<NSUInteger>(i)];
    BOOL record_matches_root = NO;
    NSString* stored_path = [record objectForKey:kExternalLibraryPathKey];
    if ([stored_path isKindOfClass:[NSString class]] && stored_path.length > 0) {
      record_matches_root =
          WeaklyCanonicalOrAbsolute(std::filesystem::path(
              std::string([stored_path UTF8String]))) == normalized_root;
    }
    // A folder that is found by its saved path isn't opened: its server may be gone.
    NSURL* url = nil;
    if (!record_matches_root) {
      BOOL stale = NO;
      url = ResolveExternalLibraryRecord(record, &stale, nullptr, false);
      if (url.path.length > 0) {
        record_matches_root =
            WeaklyCanonicalOrAbsolute(std::filesystem::path(std::string([url.path UTF8String]))) ==
            normalized_root;
      }
    }
    if (!record_matches_root) {
      continue;
    }

    if (removedName && !*removedName) {
      NSString* name = ExternalLibraryRecordName(record, url);
      *removedName = [[name copy] autorelease];
    }
    [records removeObjectAtIndex:static_cast<NSUInteger>(i)];
    removed = YES;
  }

  if (!removed) {
    if (error) {
      *error = [NSError errorWithDomain:@"XeniaIOSExternalLibrary"
                                   code:2004
                               userInfo:@{
                                 NSLocalizedDescriptionKey :
                                     NSLocalizedString(@"Linked external folder was not found.",
                                                       @"game library store: user-visible text")
                               }];
    }
    return NO;
  }

  SaveExternalLibraryRecords(records);
  XELOGI("iOS: Removed external library location rooted at {}", xe::strip_pii(path.string()));
  return YES;
}

XeniaIOSExternalLibraryAccess* StartIOSExternalLibraryAccessForPath(
    const std::filesystem::path& path, BOOL* matchedExternalLocation, NSError** error) {
  return StartIOSExternalLibraryAccessForPath(path, matchedExternalLocation, nullptr, error);
}

XeniaIOSExternalLibraryAccess* StartIOSExternalLibraryAccessForPath(
    const std::filesystem::path& path, BOOL* matchedExternalLocation,
    std::filesystem::path* relativePath, NSError** error) {
  if (matchedExternalLocation) {
    *matchedExternalLocation = NO;
  }
  if (relativePath) {
    relativePath->clear();
  }
  const std::filesystem::path normalized_game_path = WeaklyCanonicalOrAbsolute(path);
  // A path in the app's own container is not in a linked folder; don't resolve
  // every bookmark (each can block on an unreachable share) to find that out.
  const bool path_in_documents = PathIsInDirectory(
      normalized_game_path, WeaklyCanonicalOrAbsolute(xe_get_ios_documents_path()));
  // Only the folder the game is in is opened. The others are tried only if no saved path says
  // where it is (a folder that moved since it was linked).
  NSMutableArray<NSDictionary*>* records = [NSMutableArray array];
  for (NSDictionary* record in ExternalLibraryLocationRecords()) {
    if (RecordPathContainsGamePath(record, normalized_game_path)) {
      [records addObject:record];
    }
  }
  const bool found_by_path = records.count > 0;
  if (!found_by_path && !path_in_documents) {
    [records setArray:ExternalLibraryLocationRecords()];
  }
  for (NSDictionary* record in records) {
    BOOL stale = NO;
    NSError* resolve_error = nil;
    std::filesystem::path matched_relative_path;
    BOOL record_matches_path = NO;
    NSString* stored_path = [record objectForKey:kExternalLibraryPathKey];
    if ([stored_path isKindOfClass:[NSString class]] && stored_path.length > 0) {
      std::filesystem::path root_path =
          WeaklyCanonicalOrAbsolute(std::filesystem::path(std::string([stored_path UTF8String])));
      record_matches_path =
          TryMakeRelativePathInDirectory(normalized_game_path, root_path, &matched_relative_path);
    }
    NSURL* url = ResolveExternalLibraryRecord(record, &stale, &resolve_error, found_by_path);
    if (url.path.length > 0) {
      std::filesystem::path root_path =
          WeaklyCanonicalOrAbsolute(std::filesystem::path(std::string([url.path UTF8String])));
      std::filesystem::path resolved_relative_path;
      if (TryMakeRelativePathInDirectory(normalized_game_path, root_path,
                                         &resolved_relative_path)) {
        record_matches_path = YES;
        matched_relative_path = std::move(resolved_relative_path);
      }
    }
    if (!record_matches_path) {
      continue;
    }
    if (matchedExternalLocation) {
      *matchedExternalLocation = YES;
    }
    if (relativePath) {
      *relativePath = std::move(matched_relative_path);
    }
    if (!url || stale) {
      if (error && MayAskServer(stored_path)) {
        NSString* message =
            xe_host_is_mac()
                ? [NSString
                      stringWithFormat:
                          NSLocalizedString(
                              @"\u201c%@\u201d can\u2019t be reached. Connect the drive or server, "
                              @"or remove the folder with Manage Folders\u2026 under Add Games.",
                              @"game library store: user-visible text"),
                          ExternalLibraryRecordName(record, nil)]
                : NSLocalizedString(
                      @"The network folder isn't connected. Open the Files app, tap the server "
                      @"once, then come back. If that doesn't help, link the folder again.",
                      @"game library store: user-visible text");
        *error = [NSError errorWithDomain:@"XeniaIOSExternalLibrary"
                                     code:2006
                                 userInfo:@{NSLocalizedDescriptionKey : message}];
      } else if (error) {
        *error = resolve_error
                     ?: [NSError errorWithDomain:@"XeniaIOSExternalLibrary"
                                            code:2003
                                        userInfo:@{
                                          NSLocalizedDescriptionKey : NSLocalizedString(
                                              @"External library folder is no longer available.",
                                              @"game library store: user-visible text")
                                        }];
      }
      return nil;
    }
    XeniaIOSExternalLibraryAccess* access =
        [[[XeniaIOSExternalLibraryAccess alloc] initWithURL:url] autorelease];
    return access;
  }
  return nil;
}

NSArray<XeniaIOSExternalLibraryAccess*>* StartIOSExternalLibraryAccessForAllLocations() {
  NSMutableArray<XeniaIOSExternalLibraryAccess*>* accesses = [NSMutableArray array];
  NSArray<NSDictionary*>* records = ExternalLibraryLocationRecords();
  // Skip the folders the last scan found unreachable: resolving one on the main
  // thread (this runs at launch) can block for a long time.
  std::vector<IOSExternalLibraryLocation> cached;
  const bool use_cache =
      CachedIOSExternalLibraryLocations(&cached) && cached.size() == records.count;
  NSUInteger index = 0;
  for (NSDictionary* record in records) {
    if (use_cache && !cached[index++].available) {
      continue;
    }
    // A game that is in this folder opens it itself.
    if (xe_host_is_mac() && MayAskServer([record objectForKey:kExternalLibraryPathKey])) {
      continue;
    }
    BOOL stale = NO;
    NSURL* url = ResolveExternalLibraryRecord(record, &stale, nullptr, false);
    if (!url || stale || url.path.length == 0) {
      continue;
    }
    [accesses addObject:[[[XeniaIOSExternalLibraryAccess alloc] initWithURL:url] autorelease]];
  }
  return accesses;
}

namespace {

NSString* const kScanCacheVersionKey = @"version";
NSString* const kScanCacheGamesKey = @"games";
// What each file read gave, by path, with the size and time it had then (see
// ScanFileMemo). Older builds ignore it.
NSString* const kScanCacheFilesKey = @"files";
// What each folder of a server held (IOSLibraryFolderMemo), and when every folder was last listed.
NSString* const kScanCacheFoldersKey = @"folders";
NSString* const kScanCacheListedAllAtKey = @"listed_all_at";
// 2: games carry original_xbox, and same-numbered discs their own labels.
// 4: names ranked by where they come from, discs counted once.
// 5: games' own names, from their executables.
// 6: Xbox Originals packages and title update paths in linked folders.
// 7: XNA indie games stored as launcher content.
// 8: packages with names of 42 digits.
constexpr int kScanCacheVersion = 8;
// The oldest saved list still shown at launch: every version's games read
// (GameFromCacheDictionary takes what is there), so a new build never starts
// with an empty library; the scan then puts it right.
constexpr int kScanCacheOldestShown = 1;
// The oldest whose file reads are reused: from 4 on, a game's name carries
// where it came from, and the names read since are added back as the scan
// goes (NameIOSLocalGameFromMemory, NameIOSServerGameFromMemory).
constexpr int kScanCacheOldestReused = 4;

int ScanCacheVersion(NSDictionary* root) {
  return [root isKindOfClass:[NSDictionary class]] ? [root[kScanCacheVersionKey] intValue] : 0;
}

// A file's game as read from it before its scan root's details were added, or
// none for a file that is no game.
using ScanFileMemo = IOSLibraryFileMemo<std::optional<IOSDiscoveredGame>>;

NSString* ScanCachePath() {
  NSString* caches = @(xe_get_ios_caches_path().c_str());
  return [caches stringByAppendingPathComponent:@"library-scan-cache.plist"];
}

NSString* StringOrEmpty(const std::string& value) { return ToNSString(value); }

NSDictionary* CacheDictionaryForDisc(const IOSDiscoveredGame::Disc& disc) {
  return @{
    @"path" : StringOrEmpty(disc.path.string()),
    @"label" : StringOrEmpty(disc.label),
    @"ext" : @(disc.is_external),
    @"imp" : @(disc.has_imported_source),
    @"exs" : @(disc.has_external_source),
    @"src" : StringOrEmpty(disc.source_label),
    @"mid" : @(disc.media_id),
    @"dn" : @(disc.disc_number),
    @"dc" : @(disc.disc_count),
    @"install" : @(disc.install_disc),
  };
}

NSDictionary* CacheDictionaryForGame(const IOSDiscoveredGame& game) {
  NSMutableArray* discs = [NSMutableArray array];
  for (const IOSDiscoveredGame::Disc& disc : game.discs) {
    [discs addObject:CacheDictionaryForDisc(disc)];
  }
  NSMutableDictionary* dictionary = [NSMutableDictionary dictionaryWithDictionary:@{
    @"path" : StringOrEmpty(game.path.string()),
    @"title" : StringOrEmpty(game.title),
    @"titlesrc" : @(static_cast<uint8_t>(game.title_source)),
    @"install" : @(game.install_disc),
    @"system" : @(static_cast<uint8_t>(game.system)),
    @"xb" : @(game.original_xbox),
    @"ct" : @(static_cast<uint32_t>(game.content_type)),
    @"ctn" : StringOrEmpty(game.content_type_name),
    @"tid" : @(game.title_id),
    @"mid" : @(game.media_id),
    @"dn" : @(game.disc_number),
    @"dc" : @(game.disc_count),
    @"inst" : @(game.has_installed_content),
    @"ext" : @(game.is_external),
    @"extname" : StringOrEmpty(game.external_location_name),
    @"discs" : discs,
  }];
  if (!game.icon_data.empty()) {
    dictionary[@"icon"] = [NSData dataWithBytes:game.icon_data.data() length:game.icon_data.size()];
  }
  return dictionary;
}

std::string StdString(id value) {
  return [value isKindOfClass:[NSString class]] ? std::string([(NSString*)value UTF8String])
                                                : std::string();
}

bool GameFromCacheDictionary(NSDictionary* dictionary, IOSDiscoveredGame* game) {
  if (![dictionary isKindOfClass:[NSDictionary class]]) {
    return false;
  }
  game->path = std::filesystem::path(StdString(dictionary[@"path"]));
  if (game->path.empty()) {
    return false;
  }
  game->title = StdString(dictionary[@"title"]);
  game->title_source =
      static_cast<xe::app::GameTitleSource>(UInt8FromObject(dictionary[@"titlesrc"]));
  game->install_disc = [dictionary[@"install"] boolValue];
  game->system = static_cast<IOSGameSystem>(UInt8FromObject(dictionary[@"system"]));
  game->original_xbox = [dictionary[@"xb"] boolValue];
  game->content_type = static_cast<XContentType>(UInt32FromObject(dictionary[@"ct"]));
  game->content_type_name = StdString(dictionary[@"ctn"]);
  game->title_id = UInt32FromObject(dictionary[@"tid"]);
  game->media_id = UInt32FromObject(dictionary[@"mid"]);
  game->disc_number = UInt8FromObject(dictionary[@"dn"]);
  game->disc_count = UInt8FromObject(dictionary[@"dc"]);
  game->has_installed_content = [dictionary[@"inst"] boolValue];
  game->is_external = [dictionary[@"ext"] boolValue];
  game->external_location_name = StdString(dictionary[@"extname"]);
  NSData* icon = dictionary[@"icon"];
  if ([icon isKindOfClass:[NSData class]] && icon.length > 0) {
    const uint8_t* bytes = static_cast<const uint8_t*>(icon.bytes);
    game->icon_data.assign(bytes, bytes + icon.length);
  }
  NSArray* discs = dictionary[@"discs"];
  if ([discs isKindOfClass:[NSArray class]]) {
    for (NSDictionary* disc_dictionary in discs) {
      if (![disc_dictionary isKindOfClass:[NSDictionary class]]) {
        continue;
      }
      IOSDiscoveredGame::Disc disc;
      disc.path = std::filesystem::path(StdString(disc_dictionary[@"path"]));
      disc.label = StdString(disc_dictionary[@"label"]);
      disc.is_external = [disc_dictionary[@"ext"] boolValue];
      disc.has_imported_source = [disc_dictionary[@"imp"] boolValue];
      disc.has_external_source = [disc_dictionary[@"exs"] boolValue];
      disc.source_label = StdString(disc_dictionary[@"src"]);
      disc.media_id = UInt32FromObject(disc_dictionary[@"mid"]);
      disc.disc_number = UInt8FromObject(disc_dictionary[@"dn"]);
      disc.disc_count = UInt8FromObject(disc_dictionary[@"dc"]);
      disc.install_disc = [disc_dictionary[@"install"] boolValue];
      game->discs.push_back(std::move(disc));
    }
  }
  return true;
}

void SaveCachedIOSGameLibrary(const std::vector<IOSDiscoveredGame>& games,
                              ScanFileMemo& files, IOSLibraryFolderMemo& folders,
                              int64_t listed_all_at) {
  @autoreleasepool {
    NSMutableArray* entries = [NSMutableArray arrayWithCapacity:games.size()];
    for (const IOSDiscoveredGame& game : games) {
      [entries addObject:CacheDictionaryForGame(game)];
    }
    NSMutableDictionary* file_entries =
        [NSMutableDictionary dictionaryWithCapacity:files.known().size()];
    for (const auto& [path, known] : files.known()) {
      NSMutableDictionary* entry = [NSMutableDictionary dictionary];
      entry[@"sz"] = @(known.size);
      entry[@"mt"] = @(known.modified_ns);
      if (known.data_folder) {
        entry[@"df"] = @YES;
      }
      if (known.value) {
        entry[@"g"] = CacheDictionaryForGame(*known.value);
      }
      file_entries[ToNSString(path.string())] = entry;
    }
    NSMutableDictionary* folder_entries =
        [NSMutableDictionary dictionaryWithCapacity:folders.known().size()];
    for (const auto& [path, known] : folders.known()) {
      NSMutableArray* children = [NSMutableArray arrayWithCapacity:known.children.size()];
      for (const std::filesystem::path& child : known.children) {
        [children addObject:ToNSString(child.filename().string())];
      }
      NSMutableArray* folder_files = [NSMutableArray arrayWithCapacity:known.files.size()];
      for (const IOSLibraryWalkEntry& file : known.files) {
        [folder_files addObject:@{
          @"n" : ToNSString(file.path.filename().string()),
          @"sz" : @(file.size),
          @"mt" : @(file.modified_ns),
          @"a" : @(file.has_attributes),
          @"df" : @(file.has_data_folder),
        }];
      }
      NSMutableDictionary* entry = [NSMutableDictionary dictionary];
      if (known.has_time) {
        entry[@"mt"] = @(known.modified_ns);
      }
      if (known.holds_game) {
        entry[@"g"] = @YES;
      }
      entry[@"fi"] = folder_files;
      entry[@"ch"] = children;
      folder_entries[ToNSString(path.string())] = entry;
    }
    NSDictionary* root = @{
      kScanCacheVersionKey : @(kScanCacheVersion),
      kScanCacheGamesKey : entries,
      kScanCacheFilesKey : file_entries,
      kScanCacheFoldersKey : folder_entries,
      kScanCacheListedAllAtKey : @(listed_all_at),
    };
    [root writeToFile:ScanCachePath() atomically:YES];
  }
}

IOSLibraryFolderMemo LoadScanFolderMemo(int64_t* listed_all_at) {
  IOSLibraryFolderMemo folders;
  *listed_all_at = 0;
  @autoreleasepool {
    NSDictionary* root = [NSDictionary dictionaryWithContentsOfFile:ScanCachePath()];
    // Folders were first kept in version 5.
    if (ScanCacheVersion(root) < kScanCacheVersion) {
      return folders;
    }
    NSDictionary* folder_entries = root[kScanCacheFoldersKey];
    if (![folder_entries isKindOfClass:[NSDictionary class]]) {
      return folders;
    }
    *listed_all_at = [root[kScanCacheListedAllAtKey] longLongValue];
    for (NSString* path in folder_entries) {
      NSDictionary* entry = folder_entries[path];
      if (![path isKindOfClass:[NSString class]] || ![entry isKindOfClass:[NSDictionary class]]) {
        continue;
      }
      const std::filesystem::path folder{std::string([path UTF8String])};
      std::vector<std::filesystem::path> children;
      NSArray* names = entry[@"ch"];
      if ([names isKindOfClass:[NSArray class]]) {
        for (NSString* name in names) {
          if ([name isKindOfClass:[NSString class]]) {
            children.push_back(folder / std::string([name UTF8String]));
          }
        }
      }
      // A folder saved before its files were kept is listed again.
      NSArray* folder_files = entry[@"fi"];
      if (![folder_files isKindOfClass:[NSArray class]]) {
        continue;
      }
      IOSLibraryFolderMemo::Known known;
      for (NSDictionary* item in folder_files) {
        NSString* name = [item isKindOfClass:[NSDictionary class]] ? item[@"n"] : nil;
        if (![name isKindOfClass:[NSString class]]) {
          continue;
        }
        IOSLibraryWalkEntry file{folder / std::string([name UTF8String]),
                                 IOSLibraryWalkEntry::Type::kFile, false};
        file.size = [item[@"sz"] unsignedLongLongValue];
        file.modified_ns = [item[@"mt"] longLongValue];
        file.has_attributes = [item[@"a"] boolValue];
        file.has_data_folder = [item[@"df"] boolValue];
        known.files.push_back(std::move(file));
      }
      NSNumber* modified = entry[@"mt"];
      known.has_time = [modified isKindOfClass:[NSNumber class]];
      known.modified_ns = known.has_time ? modified.longLongValue : 0;
      known.holds_game = [entry[@"g"] boolValue];
      known.children = std::move(children);
      folders.Put(folder, std::move(known));
    }
  }
  // Loaded, not seen by this scan.
  IOSLibraryFolderMemo loaded;
  loaded.known() = std::move(folders.known());
  return loaded;
}

ScanFileMemo LoadScanFileMemo() {
  ScanFileMemo files;
  @autoreleasepool {
    NSDictionary* root = [NSDictionary dictionaryWithContentsOfFile:ScanCachePath()];
    const int version = ScanCacheVersion(root);
    NSDictionary* file_entries = version >= kScanCacheOldestReused ? root[kScanCacheFilesKey] : nil;
    if (![file_entries isKindOfClass:[NSDictionary class]]) {
      return files;
    }
    for (NSString* path in file_entries) {
      NSDictionary* entry = file_entries[path];
      if (![path isKindOfClass:[NSString class]] || ![entry isKindOfClass:[NSDictionary class]]) {
        continue;
      }
      // Scans before version 7 cached Xbox Originals and indie games as non-games. Keep successful
      // reads, but probe earlier negative results once with the new scanner.
      if (version < 7 && !entry[@"g"]) {
        continue;
      }
      auto& known = files.known()[std::filesystem::path(std::string([path UTF8String]))];
      known.size = [entry[@"sz"] unsignedLongLongValue];
      known.modified_ns = [entry[@"mt"] longLongValue];
      known.data_folder = [entry[@"df"] boolValue];
      IOSDiscoveredGame game;
      if (GameFromCacheDictionary(entry[@"g"], &game)) {
        known.value = std::move(game);
      }
    }
  }
  return files;
}

}  // namespace

std::vector<IOSDiscoveredGame> LoadCachedIOSGameLibrary() {
  std::vector<IOSDiscoveredGame> games;
  @autoreleasepool {
    NSDictionary* root = [NSDictionary dictionaryWithContentsOfFile:ScanCachePath()];
    if (ScanCacheVersion(root) < kScanCacheOldestShown) {
      return games;
    }
    for (NSDictionary* dictionary in root[kScanCacheGamesKey]) {
      IOSDiscoveredGame game;
      if (!GameFromCacheDictionary(dictionary, &game)) {
        continue;
      }
      // Linked folders may be offline; only the app's own storage is cheap and
      // safe to check here. The real scan corrects the rest.
      std::error_code ec;
      if (!game.is_external && !std::filesystem::exists(game.path, ec)) {
        continue;
      }
      games.push_back(std::move(game));
    }
  }
  return games;
}

namespace {

std::string ErrnoResultForLog(bool succeeded) {
  return succeeded ? "ok" : "errno " + std::to_string(errno);
}

// Whether the calls the scan and a game depend on work on this path.
std::string DescribePathAccessForLog(const std::filesystem::path& path) {
  struct stat status = {};
  std::string text = "stat " + ErrnoResultForLog(stat(path.c_str(), &status) == 0);
  const auto info = xe::filesystem::GetInfo(path);
  const bool is_file = info && info->type == xe::filesystem::FileInfo::Type::kFile;
  text += !info     ? ", no info"
          : is_file ? ", file of " + std::to_string(info->total_size) + " bytes"
                    : ", folder";
  text += ", access " + ErrnoResultForLog(access(path.c_str(), R_OK) == 0);
  const int file = open(path.c_str(), O_RDONLY | O_CLOEXEC);
  text += ", open " + ErrnoResultForLog(file >= 0);
  if (file >= 0) {
    text += ", fstat " + ErrnoResultForLog(fstat(file, &status) == 0);
    if (is_file) {
      char data[4] = {};
      text += ", read " + ErrnoResultForLog(pread(file, data, sizeof(data), 0) == sizeof(data));
      text += fmt::format(" ({:02X}{:02X}{:02X}{:02X})", uint8_t(data[0]), uint8_t(data[1]),
                          uint8_t(data[2]), uint8_t(data[3]));
      const auto mapped = xe::MappedMemory::Open(path, xe::MappedMemory::Mode::kRead);
      text += mapped ? ", mapped " + std::to_string(mapped->size()) + " bytes" : ", not mapped";
    }
    close(file);
  }
  return text;
}

// Lists through Foundation in one enumeration, with each entry's type, size
// and last change asked for up front, so no entry costs a request of its own.
// Also reads folders of a file provider that readdir and stat can't.
std::error_code ListLinkedFolderWithFoundation(const std::filesystem::path& folder,
                                               std::vector<IOSLibraryWalkEntry>* entries,
                                               std::string* error_text) {
  @autoreleasepool {
    NSError* error = nil;
    NSArray<NSURL*>* urls = [[NSFileManager defaultManager]
          contentsOfDirectoryAtURL:[NSURL fileURLWithPath:ToNSString(folder.string())
                                              isDirectory:YES]
        includingPropertiesForKeys:@[
          NSURLIsDirectoryKey, NSURLIsRegularFileKey, NSURLIsSymbolicLinkKey, NSURLFileSizeKey,
          NSURLContentModificationDateKey
        ]
                           options:0
                             error:&error];
    if (!urls) {
      *error_text = DescribeErrorForLog(error);
      return std::make_error_code(std::errc::io_error);
    }
    for (NSURL* url in urls) {
      NSDictionary<NSURLResourceKey, id>* values = [url
          resourceValuesForKeys:@[
            NSURLIsDirectoryKey, NSURLIsRegularFileKey, NSURLIsSymbolicLinkKey, NSURLFileSizeKey,
            NSURLContentModificationDateKey
          ]
                          error:&error];
      NSNumber* is_directory = values[NSURLIsDirectoryKey];
      NSNumber* is_file = values[NSURLIsRegularFileKey];
      NSNumber* size = values[NSURLFileSizeKey];
      NSDate* modified = values[NSURLContentModificationDateKey];
      IOSLibraryWalkEntry entry{folder / std::string([url.lastPathComponent UTF8String]),
                                IOSLibraryWalkEntry::Type::kOther,
                                static_cast<bool>([values[NSURLIsSymbolicLinkKey] boolValue])};
      if (is_directory.boolValue) {
        entry.type = IOSLibraryWalkEntry::Type::kFolder;
        if (modified) {
          entry.modified_ns = static_cast<int64_t>(modified.timeIntervalSince1970 * 1e9);
          entry.has_attributes = true;
        }
      } else if (is_file.boolValue) {
        entry.type = IOSLibraryWalkEntry::Type::kFile;
        if (size && modified) {
          entry.size = size.unsignedLongLongValue;
          entry.modified_ns = static_cast<int64_t>(modified.timeIntervalSince1970 * 1e9);
          entry.has_attributes = true;
        }
      } else if (!values && error_text->empty()) {
        *error_text = "entry: " + DescribeErrorForLog(error);
      }
      entries->push_back(std::move(entry));
    }
  }
  return {};
}

// One folder of a linked folder: Foundation first; where it fails, readdir,
// which gives the types but not the sizes and times (so those files are read
// again at every scan).
std::error_code ListLinkedFolder(const std::filesystem::path& folder, bool log,
                                 std::vector<IOSLibraryWalkEntry>* entries) {
  using Type = IOSLibraryWalkEntry::Type;
  std::string error_text;
  std::error_code ec = ListLinkedFolderWithFoundation(folder, entries, &error_text);
  if (log || ec) {
    XELOGI("iOS library scan: Foundation gave {} entries, error {}", entries->size(),
           error_text.empty() ? "none" : error_text);
  }
  if (!ec) {
    return ec;
  }
  entries->clear();
  ec.clear();
  size_t unknown = 0;
  if (DIR* directory = opendir(folder.c_str())) {
    errno = 0;
    while (const dirent* item = readdir(directory)) {
      if (!strcmp(item->d_name, ".") || !strcmp(item->d_name, "..")) {
        continue;
      }
      IOSLibraryWalkEntry entry{folder / item->d_name, Type::kOther, item->d_type == DT_LNK};
      if (item->d_type == DT_DIR) {
        entry.type = Type::kFolder;
      } else if (item->d_type == DT_REG) {
        entry.type = Type::kFile;
      } else {
        const auto info = xe::filesystem::GetInfo(entry.path);
        if (!info) {
          ++unknown;
        } else {
          entry.type = info->type == xe::filesystem::FileInfo::Type::kDirectory ? Type::kFolder
                                                                                : Type::kFile;
        }
      }
      entries->push_back(std::move(entry));
      errno = 0;
    }
    if (errno) {
      ec.assign(errno, std::generic_category());
    }
    closedir(directory);
  } else {
    ec.assign(errno, std::generic_category());
  }
  XELOGI("iOS library scan: readdir gave {} entries, {} of unknown type, error {} '{}'",
         entries->size(), unknown, ec.value(), ec ? ec.message() : "none");
  // What the folder's entries allow, when even listing it is a problem.
  size_t shown = 0;
  for (const IOSLibraryWalkEntry& entry : *entries) {
    if (++shown > 5) {
      break;
    }
    XELOGI("iOS library scan: entry {} is a {}{}; {}", shown,
           entry.type == Type::kFolder ? "folder"
           : entry.type == Type::kFile ? "file"
                                       : "thing of unknown type",
           entry.is_symlink ? " (link)" : "", DescribePathAccessForLog(entry.path));
  }
  return ec;
}

// Calls to servers that timed out and are still blocked, past which the scan
// leaves servers alone: each holds a thread.
constexpr int kMaxStuckServerCalls = 32;
// How long the check whether a server answers again may take.
constexpr std::chrono::seconds kServerProbeTimeout{3};
// A server's folders listed at once, and its game files read at once. Each listing costs round
// trips through the system's SMB client, not bandwidth, and SMB2 serves many requests at once on
// one connection, but iOS's SMB client serves listings mostly one after another: on an iPhone an
// unchanged rescan of 213 folders took 8.5 s at 1, 3.8 s at 4, 3.0 s at 8, 2.3 s at 16 and 3.7 s
// at 32.
// TODO(xenios-jp): settle these from the LibraryScan lines of more devices.
constexpr size_t kServerListingsAtOnce = 16;
// How often a scan lists every folder of a server, dates or not.
constexpr std::chrono::seconds kListAllFoldersEvery{24 * 60 * 60};
constexpr size_t kServerReadsAtOnce = 8;
// A call to a local drive (a listing, a game file's header) is given up on after this long.
constexpr std::chrono::seconds kLocalLibraryCallTimeout{60};

// Listings at once (reads at once are half). XENIA_IOS_DEBUG_LIBRARY_PARALLEL gives another
// number in the Simulator and debug builds, to find where more stops helping.
size_t ServerListingsAtOnce() {
#if TARGET_OS_SIMULATOR || !defined(NDEBUG)
  const int hook = std::atoi(DebugHookValue("XENIA_IOS_DEBUG_LIBRARY_PARALLEL").c_str());
  if (hook > 0) {
    return static_cast<size_t>(std::min(hook, 64));
  }
#endif
  return kServerListingsAtOnce;
}

// XENIA_IOS_DEBUG_LIBRARY_DESCRIBE=1: logs which calls work on the first network game file of
// each kind (stat, access, open, fstat, read, map). Each is a round trip to the server, so
// they are off by default.
bool DebugDescribeNetworkFiles() {
#if TARGET_OS_SIMULATOR || !defined(NDEBUG)
  static const bool describe = DebugHookValue("XENIA_IOS_DEBUG_LIBRARY_DESCRIBE") == "1";
  return describe;
#else
  return false;
#endif
}

// Asks the file provider for a folder on a server, which connects it if it can,
// and waits until it can be read. Blocks; the scan then goes on either way.
void PrepareNetworkFolderForScan(const IOSGameLibraryScanRoot& root) {
  if (access(root.path.c_str(), R_OK) == 0) {
    return;
  }
  for (int attempt = 0; attempt < 4; ++attempt) {
    if (attempt) {
      [NSThread sleepForTimeInterval:0.5];
    }
    const std::string before = DescribePathAccessForLog(root.path);
    NSFileCoordinator* coordinator = [[[NSFileCoordinator alloc] init] autorelease];
    NSError* error = nil;
    __block bool same_path = true;
    __block bool ran = false;
    [coordinator coordinateReadingItemAtURL:root.url
                                    options:NSFileCoordinatorReadingWithoutChanges
                                      error:&error
                                 byAccessor:^(NSURL* url) {
                                   ran = true;
                                   same_path = [url.path isEqualToString:root.url.path];
                                 }];
    XELOGI("iOS library scan: network folder attempt {}: {}; coordinated read {} (same path: {}), "
           "then {}",
           attempt + 1, before, ran ? "ok" : DescribeErrorForLog(error), BoolForLog(same_path),
           DescribePathAccessForLog(root.path));
    if (access(root.path.c_str(), R_OK) == 0) {
      return;
    }
  }
}

}  // namespace

// A file the scan reads as a game, by its name alone. A hidden file is no game: "._NAME" is the
// resource-fork copy macOS writes beside NAME on a drive without its own (exFAT, FAT, SMB), and
// has NAME's extension.
enum class LibraryFile { kIgnore, kGame, kUpdate };

static LibraryFile ClassifyLibraryFile(const std::filesystem::path& path) {
  // Ignore resource forks on exFAT/FAT/SMB and unfinished transfers.
  if (path.filename().string().starts_with('.') || path.extension() == ".part") {
    return LibraryFile::kIgnore;
  }
  if (ToLowerAsciiCopy(path.parent_path().filename().string()) == "000b0000") {
    return LibraryFile::kUpdate;
  }
  if (IsISOPath(path) || IsZarPath(path) || IsDefaultXexPath(path) ||
      IsDefaultXbePath(path) || IsLikelyGodContainerFile(path)) {
    return LibraryFile::kGame;
  }
  return LibraryFile::kIgnore;
}

bool IsIOSLibraryGame(const std::filesystem::path& path) {
  std::error_code ec;
  IOSDiscoveredGame game;
  return ClassifyLibraryFile(path) == LibraryFile::kGame &&
         std::filesystem::is_regular_file(path, ec) && BuildDiscoveredGameFromPath(path, &game);
}

// Keep paths only. The game page reads the matching headers on demand.
static std::mutex update_paths_mutex;
static std::set<std::filesystem::path> update_paths;

std::vector<std::filesystem::path> IOSLibraryUpdatePaths(uint32_t title_id) {
  std::vector<std::filesystem::path> paths;
  const auto title = fmt::format("{:08x}", title_id);
  std::lock_guard lock(update_paths_mutex);
  for (const auto& path : update_paths) {
    const auto folder = path.parent_path().parent_path().filename().string();
    const bool title_folder = folder.size() == 8 &&
        folder.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos;
    if (!title_folder || ToLowerAsciiCopy(folder) == title) {
      paths.push_back(path);
    }
  }
  return paths;
}

// Folders of servers to list again whatever their dates say, at the next scan.
static std::mutex g_list_again_mutex;
static bool g_list_everything_again = false;
static std::vector<std::filesystem::path> g_folders_to_list_again;

void RequestIOSLibraryFullListing() {
  std::lock_guard<std::mutex> lock(g_list_again_mutex);
  g_list_everything_again = true;
}

void ListIOSLibraryFolderAgain(const std::filesystem::path& folder) {
  std::lock_guard<std::mutex> lock(g_list_again_mutex);
  g_folders_to_list_again.push_back(folder);
}

// A scan's own figures, logged on one "LibraryScan:" line.
struct LibraryScanNumbers {
  std::set<std::filesystem::path> updates;
  std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
  size_t roots = 0;
  size_t network_roots = 0;
  size_t folders_listed = 0;
  size_t entries_listed = 0;
  size_t game_files = 0;
  size_t files_read = 0;
  size_t files_unchanged = 0;
  size_t timeouts = 0;
  // The linked folders (by StableExternalLibraryPath) the scan didn't read all of, so it missed
  // games there that may still be on them.
  struct UnreadRoot {
    bool answered = false;  // Some of it was read, so its other games can be looked for.
    bool stalled = false;   // It stopped answering: nothing more is asked of it.
  };
  std::map<std::string, UnreadRoot> unread_roots;
  size_t probes = 0;
  size_t probes_answered = 0;
  int stuck_at_start = 0;
  size_t folders_skipped_by_date = 0;
  // Listing the folders, with the reads of new game files going on beside it.
  int64_t walk_ms = 0;
  // The games of the folders near the top of each linked folder were shown this long after the
  // start; the deeper folders (deferred) were walked after that.
  int64_t found_ms = 0;
  size_t folders_deferred = 0;
  size_t folders_not_games = 0;
  // Waiting for the last reads once every folder was listed.
  int64_t reads_after_walk_ms = 0;
  // What one call to a server costs: the root's access check, and the listings and header
  // reads (each on its own thread, so summed here).
  int64_t access_us = 0;
  std::shared_ptr<std::atomic<int64_t>> list_us = std::make_shared<std::atomic<int64_t>>(0);
  std::shared_ptr<std::atomic<int64_t>> lists = std::make_shared<std::atomic<int64_t>>(0);
  std::shared_ptr<std::atomic<int64_t>> read_us = std::make_shared<std::atomic<int64_t>>(0);
  std::shared_ptr<std::atomic<int64_t>> reads = std::make_shared<std::atomic<int64_t>>(0);
};

static int64_t MicrosecondsSince(std::chrono::steady_clock::time_point start) {
  return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() -
                                                               start)
      .count();
}

static std::vector<IOSDiscoveredGame> ScanIOSGameLibraryImpl(
    NSDictionary* title_name_cache, const std::atomic<bool>& stop, bool* share_failed,
    const IOSGameLibraryScanProgress& progress, ScanFileMemo* files,
    IOSLibraryFolderMemo* folder_memo, bool trust_dates, LibraryScanNumbers* numbers) {
  std::vector<IOSDiscoveredGame> games;
  // The files listed, and how many of them were read: a rescan of files that
  // didn't change reads none.
  std::set<std::filesystem::path> files_seen;
  size_t files_read = 0;
  size_t files_unchanged = 0;
  size_t folders_listed = 0;

  NSMutableArray<XeniaIOSExternalLibraryAccess*>* external_accesses = [NSMutableArray array];
  std::vector<IOSGameLibraryScanRoot> scan_roots;
  NSSet<NSString*>* hidden_external_game_paths = ExternalLibraryHiddenGamePathSet();
  const std::vector<IOSHiddenExternalGame> hidden_external_games =
      HiddenExternalGameRecordsForScan();
  const std::filesystem::path documents_root = xe_get_ios_documents_path();
  const std::filesystem::path library_root = IOSImportedGamesDirectory();
  const std::filesystem::path normalized_documents_root = WeaklyCanonicalOrAbsolute(documents_root);
  const std::filesystem::path normalized_library_root = WeaklyCanonicalOrAbsolute(library_root);
  NSArray<NSDictionary*>* external_records = ExternalLibraryLocationRecords();
  XELOGD("iOS library scan: starting documents='{}' imported='{}' "
         "external_records={} hidden_paths={} hidden_identities={}",
         xe::strip_pii(documents_root.string()), xe::strip_pii(library_root.string()),
         static_cast<unsigned long>(external_records.count),
         static_cast<unsigned long>(hidden_external_game_paths.count),
         hidden_external_games.size());
  // Housekeeping for the app's own storage, safe from any thread: drop partial
  // imports/conversions that no live transfer owns (never inside linked
  // folders), and keep the games folder out of iCloud backup.
  XeniaIOSSweepStalePartFiles(library_root);
  XeniaIOSExcludeFromBackup(ToNSString(library_root.string()));
  xe_exclude_installed_content_from_backup();
  xe_migrate_nested_dlc_packages();
  scan_roots.push_back({.path = library_root});
  if (documents_root != library_root) {
    scan_roots.push_back({.path = documents_root});
  }

  // The folders on this device first: a server that is gone holds up nothing before it.
  for (const bool on_server : {false, true}) {
    for (NSDictionary* record in external_records) {
      NSString* saved_path = [record objectForKey:kExternalLibraryPathKey];
      const std::string path =
          [saved_path isKindOfClass:[NSString class]] ? [saved_path UTF8String] : "";
      if (MayAskServer(saved_path) == on_server) {
        scan_roots.push_back({path, true, on_server, record});
      }
    }
  }

  std::set<std::filesystem::path> seen_paths;
  // Keyed by the game, not by one of its title IDs: a disc, its installed
  // package and a re-release each carry their own, which the title database
  // lists as one game.
  const auto game_key = [](uint32_t title_id) {
    const std::vector<uint32_t>* group = xe::app::GetTitleIdGroup(title_id);
    return group && !group->empty() ? group->front() : title_id;
  };
  std::map<uint32_t, size_t> title_id_to_index;
  auto last_partial = std::chrono::steady_clock::now();
  const size_t server_listings_at_once = ServerListingsAtOnce();
  const size_t server_reads_at_once = server_listings_at_once == kServerListingsAtOnce
                                          ? kServerReadsAtOnce
                                          : std::max<size_t>(server_listings_at_once / 2, 1);
  // Breadth first: the folders near the top of every root first (their games are shown), then
  // the deeper ones, behind everything else (see kIOSLibraryShallowDepth).
  std::vector<std::vector<detail::IOSLibraryWalkFolder>> deferred(scan_roots.size());
  for (int pass = 0; pass < 2; ++pass) {
    const bool deep = pass == 1;
    if (deep) {
      numbers->found_ms = MicrosecondsSince(numbers->start) / 1000;
      XELOGI("iOS library scan: found {} games near the top of the folders in {} ms; walking "
             "the deeper folders",
             games.size(), numbers->found_ms);
      if (progress && !stop) {
        std::vector<IOSDiscoveredGame> found = games;
        SortDiscoveredGames(&found);
        progress(found, false);
      }
    }
    for (size_t root_index = 0; root_index < scan_roots.size(); ++root_index) {
      IOSGameLibraryScanRoot& root = scan_roots[root_index];
      if (stop) {
        break;
      }
      if (deep && deferred[root_index].empty()) {
        continue;
      }
      if (!deep && root.record) {
        const bool on_server = root.is_network_share;
        if (on_server && progress && !games.empty()) {
          // Opening the folder can take a while: show what there is.
          progress(games, true);
        }
        BOOL stale = NO;
        NSError* resolve_error = nil;
        NSURL* url = ResolveExternalLibraryRecord(root.record, &stale, &resolve_error, true);
        if (!url || stale || url.path.length == 0) {
          XELOGW("iOS: Skipping unavailable external library bookmark: {}",
                 DescribeErrorForLog(resolve_error));
          if (on_server) {
            *share_failed = true;
            numbers->unread_roots.try_emplace(
                StableExternalLibraryPath(ToNSString(root.path.string())));
          }
          continue;
        }
        [external_accesses
            addObject:[[[XeniaIOSExternalLibraryAccess alloc] initWithURL:url] autorelease]];
        NSString* name = ExternalLibraryRecordName(root.record, url);
        XELOGD("iOS library scan: linked external root path='{}' stale={}",
               xe::strip_pii([url.path UTF8String]), BoolForLog(stale));
        const std::string path([url.path UTF8String]);
        root.path = path;
        root.is_network_share = IsNetworkSharePath(path);
        root.url = url;
        root.external_location_name = name ? std::string([name UTF8String]) : std::string();
      }
      std::error_code ec;
      // A root on a server is read with timeouts, off this thread: once a call
      // to it times out, the rest of it is skipped, and its games are kept from
      // the last scan.
      const bool slow_root = IsIOSSlowLibraryPath(root.path);
      // A local drive gets longer: a disk that went to sleep takes seconds to spin up.
      const auto call_timeout =
          slow_root ? std::chrono::duration_cast<std::chrono::seconds>(kIOSLibraryServerCallTimeout)
                    : kLocalLibraryCallTimeout;
      const std::string stable_root = StableExternalLibraryPath(ToNSString(root.path.string()));
      bool root_stalled = false;
      const auto give_up_on_root = [&](const char* what) {
        root_stalled = true;
        *share_failed = true;
        numbers->unread_roots[stable_root].stalled = true;
        ++numbers->timeouts;
        XELOGW("iOS library scan: {} didn't answer in {} s; skipping the rest of the folder ({} "
               "calls still blocked)",
               what, kIOSLibraryServerCallTimeout.count(), StuckIOSLibraryIOCalls());
      };
      if (!deep && slow_root && StuckIOSLibraryIOCalls() > 0) {
        // A call of an earlier scan is still blocked: ask the server once, briefly, before
        // anything slower. If it answers, it is back, and the calls still blocked from before
        // no longer hold it up; if not, its games stay as they were, and the next scan (see
        // the retries in refreshImportedGamesAsync) asks again.
        if (AllStuckIOSLibraryIOCalls() >= kMaxStuckServerCalls) {
          give_up_on_root("too many earlier calls");
          continue;
        }
        const std::filesystem::path root_path = root.path;
        ++numbers->probes;
        const auto answered = CallIOSLibraryIOWithTimeout(
            [root_path]() {
              DelayIOSLibraryIOForTest();
              return access(root_path.c_str(), R_OK) == 0;
            },
            kServerProbeTimeout);
        if (!answered) {
          give_up_on_root("the server, asked again");
          continue;
        }
        XELOGI("iOS library scan: the server answers again ({} calls of before still blocked)",
               AllStuckIOSLibraryIOCalls());
        ++numbers->probes_answered;
        ForgiveStuckIOSLibraryIOCalls();
      }
      if (!deep && root.is_network_share) {
        const std::filesystem::path root_path = root.path;
        NSURL* root_url = [root.url retain];
        const auto prepare_start = std::chrono::steady_clock::now();
        const bool prepared =
            CallIOSLibraryIOWithTimeout(
                [root_path, root_url]() {
                  @autoreleasepool {
                    PrepareNetworkFolderForScan({root_path, true, true, nil, root_url, {}});
                  }
                  [root_url release];
                  return true;
                },
                kIOSLibraryServerCallTimeout)
                .has_value();
        numbers->access_us = MicrosecondsSince(prepare_start);
        if (!prepared) {
          give_up_on_root("the network folder");
          continue;
        }
      }
      // A linked folder is listed whatever this says: Foundation may still read it.
      if (!deep && !root.is_external && !std::filesystem::exists(root.path, ec)) {
        XELOGD("iOS library scan: skipping missing root path='{}' external={} "
               "error='{}'",
               xe::strip_pii(root.path.string()), BoolForLog(root.is_external),
               ec ? ec.message() : "none");
        continue;
      }

      size_t candidate_files = 0;
      size_t added_games = 0;
      size_t merged_games = 0;
      size_t duplicate_paths = 0;
      size_t hidden_paths = 0;
      size_t hidden_identities = 0;
      size_t build_failures = 0;
      const bool is_documents_fallback_root =
          !root.is_external && WeaklyCanonicalOrAbsolute(root.path) == normalized_documents_root &&
          normalized_documents_root != normalized_library_root;
      XELOGD("iOS library scan: scanning root path='{}' external={} documents_fallback={}",
             xe::strip_pii(root.path.string()), BoolForLog(root.is_external),
             BoolForLog(is_documents_fallback_root));
#if TARGET_OS_SIMULATOR
      // UI work in the simulator links games from the Mac into Documents.
      constexpr bool kFollowFolderSymlinks = true;
#else
      constexpr bool kFollowFolderSymlinks = false;
#endif
      const auto prune_folder = [&](const std::filesystem::path& folder) {
        if (stop) {
          return true;
        }
        const std::string name = ToLowerAsciiCopy(folder.filename().string());
        // A hidden folder holds no games. Documents/.Trash is where the Files app
        // keeps what was deleted there until Recently Deleted is emptied. A
        // ".part" folder is an import or conversion in flight (or a stale one the
        // sweep above missed).
        return name.starts_with('.') || folder.extension() == ".part" || name.ends_with(".data") ||
               name == "cache" || name == "cache_host" ||
               (is_documents_fallback_root &&
                PathIsInDirectory(WeaklyCanonicalOrAbsolute(folder), normalized_library_root));
      };
      const auto is_game_executable = [](const std::filesystem::path& path) {
        return IsDefaultXexPath(path) || IsDefaultXbePath(path);
      };
      bool described_iso = false;
      bool described_executable = false;
      bool described_other = false;
      // A server's game files are read while its folders are listed: these are in flight.
      struct PendingRead {
        IOSLibraryWalkEntry file;
        std::filesystem::path unique_path;
        IOSLibraryIOCall<std::pair<bool, IOSDiscoveredGame>> call;
        std::chrono::steady_clock::time_point deadline;
      };
      std::vector<PendingRead> reads;
      const auto signal = std::make_shared<IOSLibraryIOSignal>();
      // The rest of a file's handling, once it is read (or known from the memo).
      const auto finish_game = [&](const IOSLibraryWalkEntry& file,
                                   const std::filesystem::path& unique_path, bool built,
                                   IOSDiscoveredGame game) {
        // The name read for it before (FillIOSGameNames).
        if (built && slow_root && file.has_attributes) {
          NameIOSServerGameFromMemory(&game, file.size, file.modified_ns);
        } else if (built && !slow_root) {
          NameIOSLocalGameFromMemory(&game);
        }
        if (!built) {
          ++build_failures;
          XELOGD("iOS library scan: failed building game metadata kind={} "
                 "path='{}'",
                 LibraryCandidateKindForLog(unique_path), xe::strip_pii(unique_path.string()));
          return;
        }
        if (root.is_external && IsHiddenExternalGameIdentity(game, hidden_external_games)) {
          ++hidden_identities;
          XELOGD("iOS library scan: skipping hidden external identity "
                 "title_id={:08X} media_id={:08X} disc={}/{} path='{}'",
                 game.title_id, game.media_id, game.disc_number, game.disc_count,
                 xe::strip_pii(unique_path.string()));
          return;
        }
        ApplyScanRootSourceToGame(&game, root);
        // An original Xbox game's run reports its certificate's name.
        if (game.title_id && !game.original_xbox && title_name_cache) {
          NSString* key = XEFormatTitleIDHexLower(game.title_id);
          NSString* cached = [title_name_cache objectForKey:key];
          if (cached.length > 0) {
            ImproveIOSGameTitle(&game, std::string([cached UTF8String]),
                                xe::app::GameTitleSource::kGame);
          }
        }
        XELOGD("iOS library scan: discovered title_id={:08X} "
               "media_id={:08X} disc={}/{} content_type='{}' kind={} "
               "external={} path='{}'",
               game.title_id, game.media_id, game.disc_number, game.disc_count,
               game.content_type_name, LibraryCandidateKindForLog(unique_path),
               BoolForLog(game.is_external), xe::strip_pii(unique_path.string()));
        if (game.title_id) {
          auto existing = title_id_to_index.find(game_key(game.title_id));
          if (existing != title_id_to_index.end()) {
            IOSDiscoveredGame& existing_game = games[existing->second];
            int old_priority = IOSDiscFormatPriority(existing_game.path);
            int new_priority = IOSDiscFormatPriority(unique_path);
            ++merged_games;
            XELOGD("iOS library scan: merging duplicate title_id={:08X} "
                   "old_priority={} new_priority={} old_path='{}' "
                   "new_path='{}'",
                   game.title_id, old_priority, new_priority,
                   xe::strip_pii(existing_game.path.string()), xe::strip_pii(unique_path.string()));
            if (new_priority < old_priority) {
              IOSDiscoveredGame previous_game = std::move(existing_game);
              existing_game = std::move(game);
              MergeDiscoveredGameDisc(&existing_game, previous_game);
            } else {
              MergeDiscoveredGameDisc(&existing_game, game);
            }
            return;
          }
          title_id_to_index[game_key(game.title_id)] = games.size();
        }
        ++added_games;
        games.push_back(std::move(game));
        // On a server, the games found so far are shown every second, but only
        // as new games (see IOSGameLibraryScanProgress): a game's name and its
        // merge with its other copies (a disc, its package, a re-release) are
        // only final once every folder has been read, and a list that loses and
        // renames games while it is on screen flickers.
        const auto now = std::chrono::steady_clock::now();
        if (progress && now - last_partial > std::chrono::seconds(1)) {
          last_partial = now;
          progress(games, true);
        }
      };
      // Finishes the reads that returned; with `wait`, waits for at least one. A read that
      // doesn't return in time gives up on the root, and the rest are dropped.
      const auto drain_reads = [&](bool wait) {
        while (!reads.empty()) {
          const uint64_t seen = signal->count();
          const auto now = std::chrono::steady_clock::now();
          bool finished = false;
          for (size_t i = 0; i < reads.size();) {
            if (!root_stalled && !reads[i].call.Ready() && reads[i].deadline > now) {
              ++i;
              continue;
            }
            PendingRead read = std::move(reads[i]);
            reads.erase(reads.begin() + i);
            auto result = read.call.Wait(now);
            if (!result) {
              if (!root_stalled) {
                give_up_on_root("a game file");
              }
              continue;
            }
            files->Put(read.file, result->first ? std::optional<IOSDiscoveredGame>(result->second)
                                                : std::nullopt);
            finish_game(read.file, read.unique_path, result->first, std::move(result->second));
            finished = true;
          }
          if (finished || !wait || reads.empty()) {
            return;
          }
          auto earliest = std::chrono::steady_clock::time_point::max();
          for (const PendingRead& read : reads) {
            earliest = std::min(earliest, read.deadline);
          }
          signal->WaitUntil(seen, earliest);
        }
      };
      const auto add_candidate = [&](const IOSLibraryWalkEntry& file) {
        const std::filesystem::path& path = file.path;
        ++candidate_files;
        files_seen.insert(path);
        // On a server the listed path is used as it is: resolving it would ask
        // the server about every folder above it, for every file.
        std::filesystem::path unique_path;
        if (slow_root) {
          unique_path = path.lexically_normal();
        } else {
          std::error_code canonical_ec;
          unique_path = std::filesystem::weakly_canonical(path, canonical_ec);
          if (canonical_ec) {
            unique_path = std::filesystem::absolute(path, canonical_ec);
          }
        }
        XELOGD("iOS library scan: candidate kind={} external={} path='{}'",
               LibraryCandidateKindForLog(unique_path), BoolForLog(root.is_external),
               xe::strip_pii(unique_path.string()));

        if (root.is_external && IsHiddenExternalGamePath(unique_path, hidden_external_game_paths)) {
          ++hidden_paths;
          XELOGD("iOS library scan: skipping hidden external path='{}'",
                 xe::strip_pii(unique_path.string()));
          return;
        }

        if (!seen_paths.insert(unique_path).second) {
          ++duplicate_paths;
          XELOGD("iOS library scan: skipping duplicate path='{}'",
                 xe::strip_pii(unique_path.string()));
          return;
        }
        if (const std::optional<IOSDiscoveredGame>* known = files->Find(file)) {
          // Unchanged since it was read (failures included): no request to the server. A GOD
          // package whose ".data" folder hasn't arrived yet (a copy in progress) is read again
          // once the listing shows that folder (has_data_folder).
          ++files_unchanged;
          finish_game(file, unique_path, known->has_value(),
                      known->has_value() ? **known : IOSDiscoveredGame());
          return;
        }
        ++files_read;
        // One of each kind: these are the calls a game needs to start.
        bool* const described = IsISOPath(path)            ? &described_iso
                                : is_game_executable(path) ? &described_executable
                                                           : &described_other;
        if (root.is_network_share && !*described && DebugDescribeNetworkFiles()) {
          *described = true;
          const auto described_path = path;
          CallIOSLibraryIOWithTimeout(
              [described_path]() {
                XELOGI("iOS library scan: network game file ({}): {}",
                       LibraryCandidateKindForLog(described_path),
                       DescribePathAccessForLog(described_path));
                return true;
              },
              kIOSLibraryServerCallTimeout);
        }
        // Read while the folders are still being listed, a few files at once.
        reads.push_back(
            {file, unique_path,
             IOSLibraryIOCall<std::pair<bool, IOSDiscoveredGame>>(
                 [unique_path, deep, read_us = numbers->read_us, read_count = numbers->reads]() {
                   if (deep) {
                     pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
                   }
                   const auto start = std::chrono::steady_clock::now();
                   DelayIOSLibraryIOForTest();
                   IOSDiscoveredGame read_game;
                   bool read_ok = false;
                   @autoreleasepool {
                     read_ok = BuildDiscoveredGameFromPath(unique_path, &read_game);
                   }
                   *read_us += MicrosecondsSince(start);
                   ++*read_count;
                   return std::make_pair(read_ok, std::move(read_game));
                 },
                 signal),
             std::chrono::steady_clock::now() + call_timeout});
        while (reads.size() >= server_reads_at_once) {
          drain_reads(true);
        }
      };
      const auto add_file = [&](const IOSLibraryWalkEntry& file) {
        if (stop || root_stalled) {
          return;
        }
        const auto kind = ClassifyLibraryFile(file.path);
        if (kind == LibraryFile::kGame) {
          add_candidate(file);
        } else if (root.is_external && kind == LibraryFile::kUpdate) {
          numbers->updates.insert(file.path);
        }
      };
      IOSLibraryWalkStats walk;
      const auto walk_start = std::chrono::steady_clock::now();
      const bool external = root.is_external || slow_root;
      const auto list = [external](const std::filesystem::path& folder, bool log) {
        IOSLibraryListedFolder result;
        result.error = external ? ListLinkedFolder(folder, log, &result.entries)
                                : ListIOSLibraryFolder(folder, &result.entries);
        return result;
      };
      // Many listings at once, each with a timeout, and the game files read as they are found (see
      // WalkIOSLibraryFolderPipelined): a server answers each call slowly, and a local drive
      // lists faster this way too.
      auto log_listing = std::make_shared<std::atomic<bool>>(root.is_network_share && !deep);
      WalkIOSLibraryFolderPipelined(
          root.path, kFollowFolderSymlinks, server_listings_at_once, call_timeout, signal,
          [list, log_listing, deep, list_us = numbers->list_us,
           lists = numbers->lists](const std::filesystem::path& folder) {
            if (deep) {
              pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
            }
            const auto start = std::chrono::steady_clock::now();
            DelayIOSLibraryIOForTest();
            @autoreleasepool {
              IOSLibraryListedFolder listed = list(folder, log_listing->exchange(false));
              *list_us += MicrosecondsSince(start);
              ++*lists;
              return listed;
            }
          },
          [&]() { return !stop && !root_stalled; }, prune_folder, is_game_executable, add_file,
          [&]() { give_up_on_root("a folder"); }, [&]() { drain_reads(false); }, folder_memo,
          trust_dates, &walk, deep ? &deferred[root_index] : nullptr,
          deep ? nullptr : &deferred[root_index]);
      numbers->folders_skipped_by_date += walk.folders_skipped_by_date;
      numbers->folders_deferred += walk.folders_deferred;
      numbers->folders_not_games += walk.folders_not_games;
      const auto reads_start = std::chrono::steady_clock::now();
      while (!reads.empty()) {
        drain_reads(true);
      }
      numbers->reads_after_walk_ms += std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::steady_clock::now() - reads_start)
                                          .count();
      if (root_stalled) {
        // The rest of a root that stopped answering isn't walked in this scan.
        deferred[root_index].clear();
      }
      numbers->walk_ms += std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - walk_start)
                              .count();
      folders_listed += walk.folders_listed;
      numbers->entries_listed += walk.entries_seen;
      if (!deep) {
        ++numbers->roots;
        numbers->network_roots += slow_root ? 1 : 0;
      }
      if (root.is_network_share && walk.folder_errors) {
        *share_failed = true;
        numbers->unread_roots.try_emplace(stable_root);
      }
      // A linked folder that couldn't be listed at all (the app lost its access to the drive) has
      // games the scan never saw, not none.
      if (!deep && walk.folder_errors && !walk.entries_seen &&
          walk.last_error != std::errc::no_such_file_or_directory) {
        *share_failed = true;
        numbers->unread_roots.try_emplace(stable_root);
      }
      if (const auto unread = numbers->unread_roots.find(stable_root);
          unread != numbers->unread_roots.end() && (deep || walk.entries_seen)) {
        unread->second.answered = true;
      }
      XELOGD("iOS library scan: finished root path='{}' external={} "
             "candidates={} added={} merged={} duplicate_paths={} "
             "hidden_paths={} hidden_identities={} build_failures={} "
             "pruned_directories={} unreadable_folders={} scan_error='{}'",
             xe::strip_pii(root.path.string()), BoolForLog(root.is_external), candidate_files,
             added_games, merged_games, duplicate_paths, hidden_paths, hidden_identities,
             build_failures, walk.folders_pruned, walk.folder_errors,
             walk.last_error ? walk.last_error.message() : "none");
      if (root.is_external) {
        const auto ms = [](std::chrono::steady_clock::duration duration) {
          return std::chrono::duration_cast<std::chrono::milliseconds>(duration).count();
        };
        XELOGI(
            "iOS library scan: linked folder ({}, {}) listed {} folders in {} ms: {} entries ({} "
            "folders, {} files), {} folders skipped, {} game "
            "folders, {} candidates, {} games, {} duplicates, {} hidden, {} not a game, {} "
            "unreadable folders, last error '{}'",
            root.is_network_share ? "network" : "local", deep ? "deeper folders" : "top",
            walk.folders_listed, ms(std::chrono::steady_clock::now() - walk_start),
            walk.entries_seen, walk.folders_seen, walk.files_seen, walk.folders_pruned,
            walk.game_folders, candidate_files, added_games + merged_games, duplicate_paths,
            hidden_paths + hidden_identities, build_failures, walk.folder_errors,
            walk.last_error ? walk.last_error.message() : "none");
      }
    }
  }

  for (auto& game : games) {
    if (!game.title_id) {
      continue;
    }
    std::error_code ec;
    if (std::filesystem::exists(xe_title_content_root(game.title_id), ec)) {
      game.has_installed_content = true;
    }
  }

  SortDiscoveredGames(&games);
  XELOGI("iOS library scan: complete games={}", games.size());
  XELOGI("iOS library scan: listed {} folders; of {} game files, {} read, {} unchanged",
         folders_listed, files_seen.size(), files_read, files_unchanged);
  numbers->folders_listed = folders_listed;
  numbers->game_files = files_seen.size();
  numbers->files_read = files_read;
  numbers->files_unchanged = files_unchanged;
  if (!stop && !*share_failed) {
    // Every file was listed: forget the ones that are gone.
    files->KeepOnly(files_seen);
  }
  return games;
}

void AddMissingIOSGames(const std::vector<IOSDiscoveredGame>& from,
                        std::vector<IOSDiscoveredGame>* games) {
  std::map<uint32_t, size_t> title_ids;
  std::set<std::filesystem::path> paths;
  for (size_t i = 0; i < games->size(); ++i) {
    title_ids.emplace((*games)[i].title_id, i);
    paths.insert((*games)[i].path);
  }
  for (const IOSDiscoveredGame& game : from) {
    if (paths.contains(game.path)) {
      continue;
    }
    // A scan that stopped early can have found only some of a game's discs, so
    // the ones it missed are kept with them.
    if (auto found = title_ids.find(game.title_id); game.title_id && found != title_ids.end()) {
      MergeDiscoveredGameDisc(&(*games)[found->second], game);
      continue;
    }
    games->push_back(game);
  }
}

// The games of the last result that a scan which didn't get everywhere may have
// missed: all of them if it was stopped, else those in the folders it didn't
// read all of. A linked folder's games are gone once it is unlinked.
static std::vector<IOSDiscoveredGame> GamesAScanMissed(
    bool stopped, const std::map<std::string, LibraryScanNumbers::UnreadRoot>& unread_roots) {
  std::vector<std::string> roots;
  for (NSDictionary* record in ExternalLibraryLocationRecords()) {
    const std::string root =
        StableExternalLibraryPath([record objectForKey:kExternalLibraryPathKey]);
    if (!root.empty()) {
      roots.push_back(root + "/");
    }
  }
  // Whether the folders still answer. Once one doesn't, the rest of the games are kept unasked.
  bool answers = true;
  std::vector<IOSDiscoveredGame> missed = LoadCachedIOSGameLibrary();
  std::erase_if(missed, [&](const IOSDiscoveredGame& game) {
    const std::string path = StableExternalLibraryPath(ToNSString(game.path.string()));
    if (game.is_external && std::none_of(roots.begin(), roots.end(), [&](const auto& root) {
          return path.starts_with(root);
        })) {
      return true;
    }
    if (stopped) {
      return false;
    }
    const auto unread =
        std::find_if(unread_roots.begin(), unread_roots.end(),
                     [&](const auto& root) { return path.starts_with(root.first + "/"); });
    if (unread == unread_roots.end()) {
      return true;
    }
    if (!answers || !unread->second.answered || unread->second.stalled) {
      return false;
    }
    const auto gone = CallIOSLibraryIOWithTimeout(
        [file = game.path]() {
          return access(file.c_str(), F_OK) != 0 && (errno == ENOENT || errno == ENOTDIR);
        },
        kServerProbeTimeout);
    answers = gone.has_value();
    return gone.value_or(false);
  });
  return missed;
}

std::vector<IOSDiscoveredGame> ScanIOSGameLibrary(NSDictionary* title_name_cache,
                                                  const std::atomic<bool>& stop, bool* complete,
                                                  const IOSGameLibraryScanProgress& progress) {
  std::vector<IOSDiscoveredGame> games;
  const auto scan_start = std::chrono::steady_clock::now();
  // What the last scan read from each file; only new and changed files are read.
  ScanFileMemo files = LoadScanFileMemo();
  const size_t memo_files = files.known().size();
  // A server's folders whose date says nothing in them changed aren't listed again
  // (IOSLibraryFolderMemo), except once a day, when every folder is listed: a change the dates
  // don't show (a game copied over another in place) is found by then at the latest.
  int64_t listed_all_at = 0;
  IOSLibraryFolderMemo folders = LoadScanFolderMemo(&listed_all_at);
  const int64_t now_seconds = static_cast<int64_t>(std::time(nullptr));
  bool list_everything = false;
  {
    std::lock_guard<std::mutex> lock(g_list_again_mutex);
    list_everything = std::exchange(g_list_everything_again, false);
    for (const std::filesystem::path& folder : g_folders_to_list_again) {
      folders.Forget(folder);
    }
    g_folders_to_list_again.clear();
  }
  folders.set_keep_file([](const IOSLibraryWalkEntry& file) {
    return ClassifyLibraryFile(file.path) != LibraryFile::kIgnore;
  });
  const bool trust_dates = !list_everything && !folders.known().empty() && listed_all_at > 0 &&
                           now_seconds - listed_all_at < kListAllFoldersEvery.count() &&
                           now_seconds >= listed_all_at;
  LibraryScanNumbers numbers;
  numbers.start = scan_start;
  numbers.stuck_at_start = AllStuckIOSLibraryIOCalls();
  const std::time_t start_time = std::time(nullptr);
  size_t found_ms = 0;
  size_t deep_ms = 0;
  // The pool drains the security-scope holders created by the scan, so every
  // scope starts and stops on the thread that ran it.
  @autoreleasepool {
    bool share_failed = false;
    games = ScanIOSGameLibraryImpl(title_name_cache, stop, &share_failed, progress, &files,
                                   &folders, trust_dates, &numbers);
    // The games near the top were shown at found_ms (see ScanIOSGameLibraryImpl). The names
    // games give themselves are read after the scan, behind everything else (FillIOSGameNames).
    found_ms = static_cast<size_t>(numbers.found_ms);
    deep_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now() - scan_start)
                  .count();
    XELOGI("iOS library scan: found {} games in {} ms, the deeper folders walked by {} ms",
           games.size(), found_ms, deep_ms);
    const bool stopped = stop;
    *complete = !stopped && !share_failed;
    if (!stopped) {
      // The games of a folder that couldn't be opened are kept for one scan, as its server may
      // only be waking up, then go until it answers. At once on a Mac, where a share that is
      // connected answers, and when the user asked for the scan.
      static std::mutex unopened_mutex;
      static std::set<std::string> unopened_before;
      std::lock_guard<std::mutex> lock(unopened_mutex);
      std::set<std::string> unopened;
      std::erase_if(numbers.unread_roots, [&](const auto& root) {
        if (root.second.answered) {
          return false;
        }
        unopened.insert(root.first);
        return list_everything || xe_host_is_mac() || unopened_before.contains(root.first);
      });
      unopened_before = std::move(unopened);
    }
    if (!*complete) {
      const size_t found = games.size();
      AddMissingIOSGames(GamesAScanMissed(stopped, numbers.unread_roots), &games);
      SortDiscoveredGames(&games);
      XELOGI("iOS library scan: {}: found {} games, kept {} from the last scan",
             stopped ? "stopped early" : "a folder couldn't be read", found,
             games.size() - found);
    }
  }
  if (!stop) {
    std::lock_guard lock(update_paths_mutex);
    update_paths = std::move(numbers.updates);
  }
  if (*complete) {
    folders.KeepOnlySeen();
    if (!trust_dates) {
      listed_all_at = now_seconds;
    }
  }
  SaveCachedIOSGameLibrary(games, files, folders, listed_all_at);
  const auto total_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - scan_start)
                            .count();
  XELOGI("iOS library scan: took {} ms for {} games", total_ms, games.size());
  // kind: cold (nothing remembered), unchanged (no file read), changed, or how it ended early.
  // calls: the app's calls to the folders (listings, file reads, probes); a reconnect after the
  // share's own cache was dropped costs the server more requests per call.
  char start_text[16] = {};
  char end_text[16] = {};
  const std::time_t end_time = std::time(nullptr);
  std::strftime(start_text, sizeof(start_text), "%H:%M:%S", std::localtime(&start_time));
  std::strftime(end_text, sizeof(end_text), "%H:%M:%S", std::localtime(&end_time));
  const char* kind = stop                    ? "stopped"
                     : !complete || !*complete ? "failed"
                     : !memo_files           ? "cold"
                     : !numbers.files_read   ? "unchanged"
                                             : "changed";
  XELOGI("LibraryScan: kind={} start={} end={} ms={} found_ms={} games={} roots={} net_roots={} "
         "folders={} entries={} game_files={} read={} unchanged={} calls={} timeouts={} "
         "probes={}/{} stuck_before={} stuck_now={} remembered={} at_once={} walk_ms={} "
         "reads_after_ms={} after_ms={} access_ms={:.1f} list_avg_ms={:.1f} read_avg_ms={:.1f} "
         "skipped_by_date={} listed_all={} deep_ms={} deferred={} not_games={}",
         kind, start_text, end_text, total_ms, found_ms, games.size(), numbers.roots,
         numbers.network_roots, numbers.folders_listed, numbers.entries_listed,
         numbers.game_files, numbers.files_read, numbers.files_unchanged,
         numbers.folders_listed + numbers.files_read + numbers.probes, numbers.timeouts,
         numbers.probes_answered, numbers.probes, numbers.stuck_at_start,
         AllStuckIOSLibraryIOCalls(), memo_files, ServerListingsAtOnce(), numbers.walk_ms,
         numbers.reads_after_walk_ms, total_ms - static_cast<int64_t>(found_ms),
         numbers.access_us / 1000.0,
         *numbers.lists ? *numbers.list_us / 1000.0 / *numbers.lists : 0.0,
         *numbers.reads ? *numbers.read_us / 1000.0 / *numbers.reads : 0.0,
         numbers.folders_skipped_by_date, trust_dates ? 0 : 1, deep_ms, numbers.folders_deferred,
         numbers.folders_not_games);
  return games;
}

size_t FillIOSGameNames(const std::vector<IOSDiscoveredGame>& games,
                        const std::atomic<bool>& stop,
                        const std::function<void(const IOSDiscoveredGame& named)>& on_named) {
  // This device's games first: their files answer quickly.
  size_t reads = FillIOSLocalGameNames(games, stop, on_named);
  std::vector<IOSServerGameFile> server_games;
  bool any = false;
  for (const IOSDiscoveredGame& game : games) {
    any |= IsIOSSlowLibraryPath(game.path) &&
           game.title_source < xe::app::GameTitleSource::kTitleDatabase;
  }
  if (!any || stop) {
    return reads;
  }
  ScanFileMemo files = LoadScanFileMemo();
  for (const IOSDiscoveredGame& game : games) {
    if (!IsIOSSlowLibraryPath(game.path)) {
      continue;
    }
    auto found = files.known().find(game.path);
    if (found != files.known().end()) {
      server_games.push_back({game, found->second.size, found->second.modified_ns});
    }
  }
  return reads + FillIOSServerGameNames(server_games, stop, on_named);
}

// See xe::filesystem::LostFileHandler.
static bool RecoverNetworkFile(std::filesystem::path* path, int error, int attempt) {
  const std::string path_string = path->string();
  if (!IsNetworkSharePath(path_string)) {
    return false;
  }
  @autoreleasepool {
    const std::string stable_path = StableExternalLibraryPath(ToNSString(path_string));
    for (NSDictionary* record in ExternalLibraryLocationRecords()) {
      const std::string stable_root =
          StableExternalLibraryPath([record objectForKey:kExternalLibraryPathKey]);
      if (stable_root.empty() || !stable_path.starts_with(stable_root + "/")) {
        continue;
      }
      const std::string in_root = stable_path.substr(stable_root.size());
      if (!attempt && (error == ENOENT || error == ENOTDIR || error == EACCES || error == EPERM)) {
        // The truth about this file, unless the whole folder is gone. Later
        // attempts can fail like this while the folder is coming back.
        const std::string root = path_string.substr(0, path_string.size() - in_root.size());
        if (access(root.c_str(), R_OK) == 0) {
          return false;
        }
      }
      if (attempt) {
        [NSThread sleepForTimeInterval:std::min(0.25 * attempt, 2.0)];
      }
      // Connects the share again if it can; it may be mounted at another path.
      BOOL stale = NO;
      if (NSURL* url = ResolveExternalLibraryRecord(record, &stale, nil, true)) {
        *path = std::string([url.path UTF8String]) + in_root;
      }
      return true;
    }
  }
  return false;
}

void InstallIOSNetworkFileRecovery() { xe::filesystem::SetLostFileHandler(RecoverNetworkFile); }

void ApplyIOSCompatibilityDataToDiscoveredGames(
    NSDictionary* compat_data, std::vector<IOSDiscoveredGame>* games) {
  if (!games) {
    return;
  }
  for (auto& game : *games) {
    game.has_compat_info = false;
    game.compat_status.clear();
    game.compat_perf.clear();
    game.compat_notes.clear();
    if (!compat_data || !game.title_id) {
      continue;
    }
    NSString* key = XEFormatTitleIDHexUpper(game.title_id);
    NSDictionary* info = [compat_data objectForKey:key];
    if (!info) {
      continue;
    }
    NSString* title = xe_string_from_object(info[@"title"]);
    if (title.length > 0) {
      // The list's names come from reports: only for games nothing else names.
      ImproveIOSGameTitle(&game, std::string([title UTF8String]),
                          xe::app::GameTitleSource::kCompatList);
    }
    NSDictionary* summary = xe_preferred_summary_from_compat_info(info);
    NSDictionary* source = summary ?: info;
    NSString* status = xe_string_from_object(source[@"status"]);
    NSString* perf = xe_string_from_object(source[@"perf"]);
    NSString* notes = xe_string_from_object(source[@"notes"]);
    if ([status isKindOfClass:[NSString class]] && status.length > 0) {
      game.has_compat_info = true;
      game.compat_status = std::string([status UTF8String]);
      game.compat_perf =
          [perf isKindOfClass:[NSString class]] ? std::string([perf UTF8String]) : "";
      game.compat_notes =
          [notes isKindOfClass:[NSString class]] ? std::string([notes UTF8String]) : "";
    }
  }
}

}  // namespace ui
}  // namespace xe
