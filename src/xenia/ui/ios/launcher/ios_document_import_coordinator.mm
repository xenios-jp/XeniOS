/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/launcher/ios_document_import_coordinator.h"

#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include <objc/message.h>
#include <chrono>
#include <cstdint>
#include <thread>

#include "xenia/base/logging.h"

#import "xenia/ui/ios/launcher/ios_content_management.h"
#import "xenia/ui/ios/launcher/ios_file_transfer.h"
#import "xenia/ui/ios/launcher/ios_game_library.h"
#import "xenia/ui/ios/launcher/ios_game_library_store.h"
#import "xenia/ui/ios/shared/ios_host_capabilities.h"
#import "xenia/ui/ios/shared/ios_live_account.h"
#import "xenia/ui/ios/shared/ios_system_utils.h"
#import "xenia/ui/ios/shared/ios_view_helpers.h"

namespace {

enum class IOSDocumentImportMode : uint8_t {
  kGameImport = 0,
  kExternalLibraryFolder,
  kTouchLayoutImport,
};

void AddFilenameExtensionContentType(NSMutableArray<UTType*>* content_types, NSString* extension) {
  UTType* type = [UTType typeWithFilenameExtension:extension conformingToType:UTTypeData];
  if (!type) {
    type = [UTType typeWithFilenameExtension:extension];
  }
  if (type) {
    [content_types addObject:type];
  }
}

}  // namespace

@implementation XeniaIOSDocumentImportCoordinator {
  id<XeniaIOSDocumentImportCoordinatorHost> _host;
  IOSDocumentImportMode _mode;
  BOOL _importInProgress;
  BOOL _macGamesPanelOpen;
}

- (instancetype)initWithHost:(id<XeniaIOSDocumentImportCoordinatorHost>)host {
  if (!(self = [super init])) {
    return nil;
  }
  _host = host;
  _mode = IOSDocumentImportMode::kGameImport;
  return self;
}

- (void)refreshImportedGamesWithCompletion:(void (^)(void))completion {
  if ([_host respondsToSelector:@selector
             (documentImportCoordinatorRefreshImportedGamesWithCompletion:)]) {
    [_host documentImportCoordinatorRefreshImportedGamesWithCompletion:completion];
    return;
  }

  [_host documentImportCoordinatorRefreshImportedGames];
  if (completion) {
    dispatch_async(dispatch_get_main_queue(), completion);
  }
}

- (void)refreshImportedGamesWithScannedGamesCompletion:
    (void (^)(const std::vector<xe::ui::IOSDiscoveredGame>& games))completion {
  if ([_host respondsToSelector:@selector
             (documentImportCoordinatorRefreshImportedGamesWithScannedGamesCompletion:)]) {
    [_host documentImportCoordinatorRefreshImportedGamesWithScannedGamesCompletion:completion];
    return;
  }

  [self refreshImportedGamesWithCompletion:^{
    if (completion) {
      const std::vector<xe::ui::IOSDiscoveredGame> empty_games;
      completion(empty_games);
    }
  }];
}

- (void)promptForZarConversionAfterAddingPath:(const std::filesystem::path&)path
                                        games:(const std::vector<xe::ui::IOSDiscoveredGame>&)games
                              externalLibrary:(BOOL)externalLibrary
                                   completion:(void (^)(BOOL conversionChosen))completion {
  if ([_host respondsToSelector:@selector
             (documentImportCoordinatorPromptForZarConversionAfterAddingPath:
                                                                scannedGames:externalLibrary
                                                                            :completion:)]) {
    [_host documentImportCoordinatorPromptForZarConversionAfterAddingPath:path
                                                             scannedGames:games
                                                          externalLibrary:externalLibrary
                                                               completion:completion];
    return;
  }

  if (completion) {
    completion(NO);
  }
}

- (void)presentGameImportPicker {
  if ([_host documentImportCoordinatorGameStopInProgress]) {
    XELOGI("iOS library action: game import picker deferred because stop is in progress");
    [_host documentImportCoordinatorSetStatusText:NSLocalizedString(
                                                      @"Stopping game... Please wait.",
                                                      @"document import coordinator: label text")];
    return;
  }

  NSMutableArray<UTType*>* content_types = [NSMutableArray array];
  for (NSString* extension in @[ @"iso", @"xex", @"zar" ]) {
    AddFilenameExtensionContentType(content_types, extension);
  }
  for (NSString* identifier in @[ @"public.iso-image", @"public.disk-image" ]) {
    UTType* type = [UTType typeWithIdentifier:identifier];
    if (type) {
      [content_types addObject:type];
    }
  }
  [content_types addObject:UTTypeData];
  [content_types addObject:UTTypeItem];
  XELOGI("iOS library action: presenting game import picker");

  UIDocumentPickerViewController* picker =
      XENewImportPicker([_host documentImportCoordinatorPresenter], content_types);
  if (!picker) {
    return;
  }
  picker.delegate = self;
  picker.allowsMultipleSelection = YES;  // Saves come in any number.
  picker.shouldShowFileExtensions = YES;
  [self presentDocumentPicker:picker mode:IOSDocumentImportMode::kGameImport attemptsLeft:6];
  [picker release];
}

- (void)presentExternalLibraryFolderPicker {
  if ([_host documentImportCoordinatorGameStopInProgress]) {
    XELOGI("iOS library action: external folder picker deferred because stop is in progress");
    [_host documentImportCoordinatorSetStatusText:NSLocalizedString(
                                                      @"Stopping game... Please wait.",
                                                      @"document import coordinator: label text")];
    return;
  }
  XELOGI("iOS library action: presenting external folder picker");

  if (xe_host_is_mac()) {
    [self presentMacGamesPanel];
    return;
  }
  UIDocumentPickerViewController* picker =
      XENewImportPicker([_host documentImportCoordinatorPresenter], @[ UTTypeFolder ]);
  if (!picker) {
    return;
  }
  picker.delegate = self;
  picker.allowsMultipleSelection = NO;
  picker.shouldShowFileExtensions = YES;
  [self presentDocumentPicker:picker
                         mode:IOSDocumentImportMode::kExternalLibraryFolder
                 attemptsLeft:6];
  [picker release];
}

// A Mac's only Add item: games, folders of games and saves, any number at once. AppKit's own panel,
// as the document picker takes either files or folders there.
- (void)presentMacGamesPanel {
  if (_macGamesPanelOpen) {
    return;
  }
  id panel = [NSClassFromString(@"NSOpenPanel") performSelector:@selector(openPanel)];
  if (!panel) {
    XELOGE("iOS library action: no open panel");
    return;
  }
  for (NSString* key in
       @[ @"canChooseFiles", @"canChooseDirectories", @"allowsMultipleSelection" ]) {
    [panel setValue:@YES forKey:key];
  }
  [panel setValue:NSLocalizedString(
                      @"Choose games, or the folders they are in. They stay where they are.",
                      @"document import coordinator: message (Mac)")
           forKey:@"message"];
  [panel setValue:NSLocalizedString(@"Add", @"document import coordinator: button (Mac)")
           forKey:@"prompt"];
  // The panel opens where it was last, and hangs if that is on a server that is gone.
  NSData* last_folder =
      [[NSUserDefaults standardUserDefaults] dataForKey:@"NSOSPLastRootDirectory"];
  NSString* last_path = last_folder ? [NSURL resourceValuesForKeys:@[ NSURLPathKey ]
                                                  fromBookmarkData:last_folder][NSURLPathKey] : nil;
  if (last_path && xe::ui::IsIOSNetworkSharePath([last_path UTF8String])) {
    [panel setValue:[NSURL fileURLWithPath:NSHomeDirectory() isDirectory:YES]
             forKey:@"directoryURL"];
  }
  _macGamesPanelOpen = YES;
  [self retain];
  [panel retain];
  void (^finished)(NSInteger) = ^(NSInteger response) {
    _macGamesPanelOpen = NO;
    if (response == 1) {  // NSModalResponseOK
      [self addGamesAtURLs:[panel valueForKey:@"URLs"]];
    }
    [panel release];
    [self release];
  };
  reinterpret_cast<void (*)(id, SEL, void (^)(NSInteger))>(objc_msgSend)(
      panel, NSSelectorFromString(@"beginWithCompletionHandler:"), finished);
}

// Saves go to their games; a folder is linked, and a game's folder for the game.
- (void)addGamesAtURLs:(NSArray<NSURL*>*)urls {
  [self importSavesFromURLs:urls
                     others:^(NSArray<NSURL*>* rest) {
                       // A server can take minutes to answer.
                       dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
                         [self linkFoldersOfGames:rest];
                       });
                     }];
}

- (void)linkFoldersOfGames:(NSArray<NSURL*>*)urls {
  NSMutableOrderedSet<NSURL*>* folders = [NSMutableOrderedSet orderedSet];
  NSMutableArray<NSURL*>* others = [NSMutableArray array];
  for (NSURL* url in urls) {
    const std::filesystem::path path([url.path UTF8String]);
    IOSSelectedContentPackage package;
    std::error_code ec;
    if (std::filesystem::is_directory(path, ec)) {
      [folders addObject:url];
    } else if (xe::ui::IsISOPath(path) || xe::ui::IsZarPath(path) ||
               xe::ui::IsDefaultXexPath(path) ||
               xe_read_selected_content_package(path, &package, nullptr)) {
      [folders addObject:url.URLByDeletingLastPathComponent];
    } else {
      [others addObject:url];
    }
  }
  dispatch_async(dispatch_get_main_queue(), ^{
    for (NSURL* url in others) {
      [_host documentImportCoordinatorSetStatusText:
                 [NSString
                     stringWithFormat:NSLocalizedString(@"\u201c%@\u201d isn\u2019t a game.",
                                                        @"document import coordinator: label text"),
                                      url.lastPathComponent]];
    }
    for (NSURL* folder in folders) {
      [self linkExternalLibraryAtURL:folder];
    }
  });
}

// One document picker at a time: a second one (Link Folder again while the first is open
// or closing) is not stacked on the first, and the mode changes only with the picker that is
// shown. A presenter that is mid-transition is tried again shortly.
- (void)presentDocumentPicker:(UIDocumentPickerViewController*)picker
                         mode:(IOSDocumentImportMode)mode
                 attemptsLeft:(int)attempts {
  UIViewController* root = [_host documentImportCoordinatorPresenter];
  for (UIViewController* presented = root; presented;
       presented = presented.presentedViewController) {
    if ([presented isKindOfClass:[UIDocumentPickerViewController class]] &&
        !presented.isBeingDismissed) {
      XELOGI("iOS library action: a document picker is already open; not opening another");
      return;
    }
  }
  UIViewController* presenter = XETopPresenterAbove(root);
  if (!XEPresentationIsIdle(presenter)) {
    if (attempts <= 0) {
      XELOGW("iOS library action: document picker not presented (presenter busy)");
      return;
    }
    [picker retain];
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, static_cast<int64_t>(0.25 * NSEC_PER_SEC)),
                   dispatch_get_main_queue(), ^{
                     [self presentDocumentPicker:picker mode:mode attemptsLeft:attempts - 1];
                     [picker release];
                   });
    return;
  }
  _mode = mode;
  [presenter presentViewController:picker animated:YES completion:nil];
}

- (void)presentTouchLayoutImportPickerFromViewController:(UIViewController*)presenter {
  UIDocumentPickerViewController* picker = XENewImportPicker(presenter, @[ UTTypeData ]);
  if (!picker) {
    return;
  }
  _mode = IOSDocumentImportMode::kTouchLayoutImport;
  picker.delegate = self;
  picker.allowsMultipleSelection = NO;
  picker.shouldShowFileExtensions = YES;
  [presenter presentViewController:picker animated:YES completion:nil];
  [picker release];
}

- (void)importGameAtURL:(NSURL*)url {
  [self importGameAtURL:url removeSourceWhenDone:NO];
}

// Imports a game, DLC or title-update file. The copy runs on a background queue
// behind a progress alert with Cancel; the security scope stays open until it
// has finished. `removeSource` deletes the source afterwards (an Inbox copy of
// a file opened from Files or AirDrop).
- (void)importGameAtURL:(NSURL*)url removeSourceWhenDone:(BOOL)removeSource {
  if (_importInProgress) {
    [_host documentImportCoordinatorPresentAlertWithTitle:NSLocalizedString(
                                                              @"Import In Progress",
                                                              @"document import coordinator: title")
                                                  message:
                                                      NSLocalizedString(
                                                          @"Wait for the current import to "
                                                          @"finish, or cancel it first.",
                                                          @"document import coordinator: message")];
    return;
  }
  _importInProgress = YES;
  BOOL access_granted = [url startAccessingSecurityScopedResource];
  XELOGI("iOS: User selected game file: {} (security-scoped: {})",
         xe::strip_pii(url.path ? [url.path UTF8String] : ""), access_granted ? "yes" : "no");

  const BOOL can_install_title_updates = [_host documentImportCoordinatorCanInstallTitleUpdates];
  NSString* file_name =
      url.lastPathComponent
          ?: NSLocalizedString(@"Selected file", @"document import coordinator: user-visible text");
  XeniaIOSFileTransfer* transfer = [[XeniaIOSFileTransfer alloc] init];
  XeniaIOSTransferProgressAlert* progress_alert = [[XeniaIOSTransferProgressAlert
        presentFrom:[_host documentImportCoordinatorPresenter]
              title:NSLocalizedString(@"Importing", @"document import coordinator: title")
            message:[NSString stringWithFormat:NSLocalizedString(
                                                   @"%@\nFor very large files, Link Folder plays "
                                                   @"them in place without copying.",
                                                   @"document import coordinator: message"),
                                               file_name]
      cancelHandler:^{
        [transfer cancel];
      }] retain];

  enum class Outcome { kImported, kUpdateInstalled, kFailed, kCancelled };
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    Outcome outcome = Outcome::kFailed;
    std::filesystem::path imported_path;
    NSString* message = nil;
    @autoreleasepool {
      const std::filesystem::path selected_path([url.path UTF8String]);
      const BOOL likely_direct_game = xe::ui::IsISOPath(selected_path) ||
                                      xe::ui::IsZarPath(selected_path) ||
                                      xe::ui::IsDefaultXexPath(selected_path);
      IOSSelectedContentPackage package_info;
      const BOOL has_content_package_info =
          !likely_direct_game &&
          xe_read_selected_content_package(selected_path, &package_info, nullptr);
      const BOOL is_launchable_package =
          has_content_package_info && xe::ui::IsIOSLaunchableContentType(package_info.content_type);
      BOOL handled = NO;
      if (has_content_package_info && !is_launchable_package &&
          package_info.content_type != xe::XContentType::kInstaller) {
        // DLC and marketplace packages are installed against a game, not
        // added to the library; they would be copied in and never listed.
        outcome = Outcome::kFailed;
        message = NSLocalizedString(
            @"This is add-on content (DLC or a marketplace package), not a game. Install it "
            @"from the game's Manage Content screen.",
            @"document import coordinator: message");
        handled = YES;
      } else if (can_install_title_updates && !likely_direct_game && !is_launchable_package) {
        // The emulator copies and installs the update itself: check space up
        // front, and the Cancel button no longer applies.
        NSError* space_error = nil;
        if (!XeniaIOSCheckFreeSpace(ToNSString((xe_get_ios_storage_root() / "content").string()),
                                    XeniaIOSItemByteSize(url.path), &space_error)) {
          outcome = Outcome::kFailed;
          message = space_error.localizedDescription;
          handled = YES;
        } else {
          dispatch_async(dispatch_get_main_queue(), ^{
            [progress_alert setCancelAvailable:NO];
            [progress_alert updateCopiedBytes:0 totalBytes:0];
          });
          std::string status;
          bool not_title_update = false;
          const bool success =
              [_host documentImportCoordinatorInstallTitleUpdateAtPath:selected_path
                                                                status:&status
                                                        notTitleUpdate:&not_title_update];
          if (success) {
            outcome = Outcome::kUpdateInstalled;
            message = status.empty() ? NSLocalizedString(@"Installed title update.",
                                                         @"document import coordinator: message")
                                     : ToNSString(status);
            handled = YES;
          } else if (!not_title_update) {
            outcome = Outcome::kFailed;
            message = status.empty() ? NSLocalizedString(@"Title update installation failed.",
                                                         @"document import coordinator: message")
                                     : ToNSString(status);
            handled = YES;
          }
        }
      }
      if (!handled) {
        NSError* import_error = nil;
        imported_path = xe::ui::ImportGameIntoIOSLibrary(
            url, transfer,
            ^(uint64_t copied, uint64_t total) {
              dispatch_async(dispatch_get_main_queue(), ^{
                [progress_alert updateCopiedBytes:copied totalBytes:total];
              });
            },
            &import_error);
        if (!imported_path.empty()) {
          outcome = Outcome::kImported;
          if (transfer.skippedItemCount > 0) {
            message = [NSString
                stringWithFormat:NSLocalizedString(
                                     @"%lu item(s) in the folder (links or special files) were not "
                                     @"copied. The game may be incomplete.",
                                     @"document import coordinator: message"),
                                 static_cast<unsigned long>(transfer.skippedItemCount)];
          }
        } else if (transfer.cancelled) {
          outcome = Outcome::kCancelled;
        } else {
          outcome = Outcome::kFailed;
          message = import_error.localizedDescription
                        ?: NSLocalizedString(@"Failed to import selected game.",
                                             @"document import coordinator: message");
        }
      }
      if (removeSource && (outcome == Outcome::kImported || outcome == Outcome::kUpdateInstalled)) {
        // Only after success: on a failure or cancel the Inbox copy may be the only one.
        // Gone already if the import was a rename.
        [[NSFileManager defaultManager] removeItemAtURL:url error:nil];
      }
      [message retain];
    }

    dispatch_async(dispatch_get_main_queue(), ^{
      if (access_granted) {
        [url stopAccessingSecurityScopedResource];
      }
      _importInProgress = NO;
      [progress_alert dismissWithCompletion:^{
        switch (outcome) {
          case Outcome::kCancelled:
            [_host documentImportCoordinatorSetStatusText:
                       NSLocalizedString(@"Import cancelled.",
                                         @"document import coordinator: label text")];
            break;
          case Outcome::kFailed:
            [_host
                documentImportCoordinatorPresentAlertWithTitle:
                    NSLocalizedString(@"Import Failed", @"document import coordinator: title")
                                                       message:message
                                                                   ?: NSLocalizedString(
                                                                          @"Import failed.",
                                                                          @"document import "
                                                                          @"coordinator: message")];
            break;
          case Outcome::kUpdateInstalled:
            [_host documentImportCoordinatorSetStatusText:message];
            [_host documentImportCoordinatorRefreshImportedGames];
            [_host documentImportCoordinatorPresentAlertWithTitle:
                       NSLocalizedString(@"Title Update Installed",
                                         @"document import coordinator: title")
                                                          message:message];
            break;
          case Outcome::kImported: {
            if (message) {
              [_host documentImportCoordinatorPresentAlertWithTitle:
                         NSLocalizedString(@"Imported With Warnings",
                                           @"document import coordinator: title")
                                                            message:message];
            }
            [self listAndLaunchAddedPath:imported_path];
          } break;
        }
        [message release];
        [progress_alert release];
        [transfer release];
      }];
    });
  });
}

// Rescans the library, offers to convert an imported copy, then launches the game once listed.
- (void)listAndLaunchAddedPath:(const std::filesystem::path&)path {
  NSString* name = ToNSString(path.filename().string());
  const std::filesystem::path launch_path = path;
  [self refreshImportedGamesWithScannedGamesCompletion:^(
            const std::vector<xe::ui::IOSDiscoveredGame>& scanned_games) {
    const BOOL listed = [self scannedGames:scanned_games containPath:launch_path];
    void (^launch)(BOOL) = ^(BOOL conversionChosen) {
      [self launchOrWaitForImportedPath:launch_path
                            displayName:name
                       conversionChosen:conversionChosen
                                 listed:listed];
    };
    [self promptForZarConversionAfterAddingPath:launch_path
                                          games:scanned_games
                                externalLibrary:NO
                                     completion:launch];
  }];
}

// True when the library scan lists the imported file as a game (a plain
// content package or a stray file is copied in but never shows up).
- (BOOL)scannedGames:(const std::vector<xe::ui::IOSDiscoveredGame>&)games
         containPath:(const std::filesystem::path&)path {
  const std::filesystem::path normalized = xe::ui::NormalizedIOSLibraryPath(path);
  for (const xe::ui::IOSDiscoveredGame& game : games) {
    if (xe::ui::NormalizedIOSLibraryPath(game.path) == normalized) {
      return YES;
    }
    for (const xe::ui::IOSDiscoveredGame::Disc& disc : game.discs) {
      if (xe::ui::NormalizedIOSLibraryPath(disc.path) == normalized) {
        return YES;
      }
    }
  }
  return NO;
}

- (void)launchOrWaitForImportedPath:(const std::filesystem::path&)path
                        displayName:(NSString*)displayName
                   conversionChosen:(BOOL)conversionChosen
                             listed:(BOOL)listed {
  if (conversionChosen) {
    return;
  }
  if (!listed) {
    [_host documentImportCoordinatorSetStatusText:
               [NSString
                   stringWithFormat:NSLocalizedString(@"Imported %@.",
                                                      @"document import coordinator: label text"),
                                    displayName]];
    return;
  }
  if ([_host documentImportCoordinatorGameRunning] ||
      [_host documentImportCoordinatorGameStopInProgress]) {
    // Opening a file must not replace a running game (unsaved progress).
    [_host documentImportCoordinatorSetStatusText:
               [NSString
                   stringWithFormat:NSLocalizedString(@"Imported %@.",
                                                      @"document import coordinator: label text"),
                                    displayName]];
    return;
  }
  if ([_host documentImportCoordinatorCanLaunchGame]) {
    [_host documentImportCoordinatorLaunchGameAtPath:path displayName:displayName];
  } else {
    [_host documentImportCoordinatorSetStatusText:
               [NSString
                   stringWithFormat:NSLocalizedString(@"Imported %@. Waiting for JIT.",
                                                      @"document import coordinator: label text"),
                                    displayName]];
  }
}

// A file opened from Files, AirDrop or another app. With open-in-place the URL
// points at the original (security scoped); otherwise it is a private copy in
// Documents/Inbox that nothing else cleans up.
- (void)handleOpenedDocumentURL:(NSURL*)url openInPlace:(BOOL)openInPlace {
  if (!url.fileURL) {
    return;
  }
  [self importSavesFromURLs:@[ url ]
                     others:^(NSArray<NSURL*>* __unused rest) {
                       [self offerOpenedDocumentURL:url openInPlace:openInPlace];
                     }];
}

- (void)offerOpenedDocumentURL:(NSURL*)url openInPlace:(BOOL)openInPlace {
  const BOOL is_inbox_copy =
      xe::ui::IsPathInIOSDocumentsInbox(std::filesystem::path([url.path UTF8String]));
  XELOGI("iOS: Opened document {} (in place: {}, inbox copy: {})",
         xe::strip_pii(url.path ? [url.path UTF8String] : ""), openInPlace ? "yes" : "no",
         is_inbox_copy ? "yes" : "no");
  if ([_host documentImportCoordinatorGameStopInProgress]) {
    [_host documentImportCoordinatorSetStatusText:NSLocalizedString(
                                                      @"Stopping game... Please wait.",
                                                      @"document import coordinator: label text")];
    if (is_inbox_copy) {
      [[NSFileManager defaultManager] removeItemAtURL:url error:nil];
    }
    return;
  }

  // Hold the scope while the sheet is up; the import takes its own.
  BOOL access_granted = [url startAccessingSecurityScopedResource];
  NSString* name = url.lastPathComponent ?: @"file";
  UIAlertController* sheet = [UIAlertController
      alertControllerWithTitle:[NSString
                                   stringWithFormat:NSLocalizedString(
                                                        @"Open \"%@\"",
                                                        @"document import coordinator: title"),
                                                    name]
                       message:xe_host_is_mac()
                                   ? NSLocalizedString(
                                         @"XeniOS plays games from the folder they are in. Add "
                                         @"that folder to play this game and the ones beside it.",
                                         @"document import coordinator: message (Mac)")
                               : openInPlace
                                   ? NSLocalizedString(
                                         @"Import copies it into XeniOS (needs the file's size in "
                                         @"free storage). Link Folder plays it from its current "
                                         @"folder without copying.",
                                         @"document import coordinator: message")
                                   : NSLocalizedString(
                                         @"Import it into the XeniOS library.",
                                         @"document import coordinator: user-visible text")
                preferredStyle:UIAlertControllerStyleAlert];
  [url retain];
  void (^finish)(void) = ^{
    if (access_granted) {
      [url stopAccessingSecurityScopedResource];
    }
  };
  // A Mac plays games where they are.
  if (!xe_host_is_mac()) {
    [sheet addAction:[UIAlertAction
                         actionWithTitle:NSLocalizedString(@"Import",
                                                           @"document import coordinator: title")
                                   style:UIAlertActionStyleDefault
                                 handler:^(__unused UIAlertAction* action) {
                                   // The import takes its own scope; drop ours after.
                                   [self importGameAtURL:url removeSourceWhenDone:is_inbox_copy];
                                   finish();
                                   [url release];
                                 }]];
  }
  if (xe_host_is_mac() || (openInPlace && !is_inbox_copy)) {
    [sheet
        addAction:[UIAlertAction
                      actionWithTitle:xe_host_is_mac()
                                          ? NSLocalizedString(
                                                @"Add Folder",
                                                @"document import coordinator: title (Mac)")
                                          : NSLocalizedString(@"Link Folder...",
                                                              @"document import coordinator: title")
                                style:UIAlertActionStyleDefault
                              handler:^(__unused UIAlertAction* action) {
                                finish();
                                if (xe_host_is_mac()) {
                                  [self addGamesAtURLs:@[ url ]];
                                } else {
                                  [self presentExternalLibraryFolderPicker];
                                }
                                [url release];
                              }]];
  }
  [sheet addAction:[UIAlertAction
                       actionWithTitle:NSLocalizedString(@"Cancel",
                                                         @"document import coordinator: title")
                                 style:UIAlertActionStyleCancel
                               handler:^(__unused UIAlertAction* action) {
                                 finish();
                                 if (is_inbox_copy) {
                                   [[NSFileManager defaultManager] removeItemAtURL:url error:nil];
                                 }
                                 [url release];
                               }]];
  // Dropping the scope and the URL is the same on every path that doesn't reach a handler. The
  // Inbox copy, if any, is left for the next launch's cleanup.
  void (^abandon)(void) = [[^{
    finish();
    [url release];
  } copy] autorelease];
  [self presentOpenSheet:sheet attemptsLeft:20 abandon:abandon];
}

// A cold start from Files can get here before the main view is on screen, and a stacked alert
// can be mid-transition. Present only on a presenter that is in a window and idle; otherwise try
// again shortly, then give up through `abandon` so nothing stays held.
- (void)presentOpenSheet:(UIAlertController*)sheet
            attemptsLeft:(int)attempts
                 abandon:(void (^)(void))abandon {
  UIViewController* top = [_host documentImportCoordinatorPresenter];
  while (top.presentedViewController && !top.presentedViewController.isBeingDismissed) {
    top = top.presentedViewController;
  }
  const BOOL ready = top && top.viewIfLoaded.window && !top.isBeingPresented &&
                     !top.isBeingDismissed && !top.presentedViewController;
  if (ready) {
    [top presentViewController:sheet animated:YES completion:nil];
    return;
  }
  if (attempts <= 0) {
    XELOGW("iOS: Could not present the open-in sheet; dropping it");
    abandon();
    return;
  }
  [sheet retain];
  [abandon retain];
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, static_cast<int64_t>(0.5 * NSEC_PER_SEC)),
                 dispatch_get_main_queue(), ^{
                   [self presentOpenSheet:sheet attemptsLeft:attempts - 1 abandon:abandon];
                   [sheet release];
                   [abandon release];
                 });
}

- (void)linkExternalLibraryAtURL:(NSURL*)url {
  XELOGI("iOS library action: linking external folder path='{}'",
         xe::strip_pii(url.path ? [url.path UTF8String] : ""));
  [_host documentImportCoordinatorSetStatusText:NSLocalizedString(
                                                    @"Linking folder…",
                                                    @"document import coordinator: label text")];
  [self retain];
  xe::ui::LinkIOSExternalLibraryLocation(url, ^(BOOL linked, NSError* error) {
    [self finishLinkingExternalLibraryAtURL:url linked:linked error:error];
    [self release];
  });
}

- (void)finishLinkingExternalLibraryAtURL:(NSURL*)url linked:(BOOL)linked error:(NSError*)error {
  if (!linked) {
    XELOGI("iOS library action: external folder link failed path='{}' error='{}'",
           xe::strip_pii(url.path ? [url.path UTF8String] : ""),
           error.localizedDescription ? xe::strip_pii([error.localizedDescription UTF8String])
                                      : "unknown");
    NSString* message = error.localizedDescription
                            ?: NSLocalizedString(@"Failed to link selected folder.",
                                                 @"document import coordinator: message");
    [_host documentImportCoordinatorPresentAlertWithTitle:NSLocalizedString(
                                                              @"Link Failed",
                                                              @"document import coordinator: title")
                                                  message:message];
    return;
  }
  XELOGI("iOS library action: external folder linked path='{}'",
         xe::strip_pii(url.path ? [url.path UTF8String] : ""));

  NSString* folder_name = url.lastPathComponent.length > 0 ? url.lastPathComponent : url.path;
  [_host
      documentImportCoordinatorSetStatusText:
          [NSString stringWithFormat:NSLocalizedString(@"Linked %@. Looking for games…",
                                                       @"document import coordinator: label text"),
                                     folder_name]];
  // A Mac plays linked games where they are and converts only when asked (Convert Library to
  // ZAR in the + menu or Settings, or a game's own page): linking just lists the games.
  if (xe_host_is_mac()) {
    [_host documentImportCoordinatorRefreshImportedGames];
    return;
  }
  const std::filesystem::path linked_path(url.path ? [url.path UTF8String] : "");
  [self refreshImportedGamesWithScannedGamesCompletion:^(
            const std::vector<xe::ui::IOSDiscoveredGame>& scanned_games) {
    // Estimating a conversion reads every game, too much for a server.
    if (xe::ui::IsIOSNetworkSharePath(linked_path)) {
      return;
    }
    [self promptForZarConversionAfterAddingPath:linked_path
                                          games:scanned_games
                                externalLibrary:YES
                                     completion:nil];
  }];
}

#pragma mark - UIDocumentPickerDelegate

- (void)documentPicker:(UIDocumentPickerViewController* __unused)controller
    didPickDocumentsAtURLs:(NSArray<NSURL*>*)urls {
  if (urls.count == 0) {
    return;
  }

  NSURL* url = urls[0];
  if (_mode == IOSDocumentImportMode::kTouchLayoutImport) {
    _mode = IOSDocumentImportMode::kGameImport;
    [_host documentImportCoordinatorImportTouchLayoutAtURL:url];
    return;
  }
  const BOOL link = _mode == IOSDocumentImportMode::kExternalLibraryFolder;
  _mode = IOSDocumentImportMode::kGameImport;
  [self importSavesFromURLs:urls
                     others:^(NSArray<NSURL*>* rest) {
                       for (NSURL* other in link ? rest
                                                 : @[ rest.firstObject ]) {  // One game at a time.
                         link ? [self linkExternalLibraryAtURL:other]
                              : [self importGameAtURL:other];
                       }
                     }];
}

// Saves among |urls| go to their games, for one profile; |others| gets the rest. Beside saves,
// files are skipped except on a Mac (games come one at a time). A folder goes on unless it holds
// saves and no game. A big one on a slow drive goes on after 2 s, and is searched to its end
// without |others|.
- (void)importSavesFromURLs:(NSArray<NSURL*>*)urls others:(void (^)(NSArray<NSURL*>*))others {
  for (NSURL* url in urls) {
    [url startAccessingSecurityScopedResource];
  }
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    NSMutableArray<NSURL*>* saves = [NSMutableArray array];
    NSMutableArray<NSURL*>* rest = [NSMutableArray array];
    NSMutableArray<NSURL*>* files = [NSMutableArray array];
    NSMutableArray<NSURL*>* unsearched = [NSMutableArray array];
    for (NSURL* url in urls) {
      const std::filesystem::path path(url.path.UTF8String);
      std::error_code ec;
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
      bool has_game = false;
      bool timed_out = false;
      const bool has_saves = xe_has_saves(path, [&](const std::filesystem::path& next, bool found) {
        if (others) {
          has_game = has_game || xe::ui::IsIOSLibraryGame(next);
          timed_out = std::chrono::steady_clock::now() > deadline;
          return timed_out || (found && has_game);
        }
        // A running game may be on this drive, and use the saves.
        while ([_host documentImportCoordinatorGameRunning]) {
          std::this_thread::sleep_for(std::chrono::seconds(1));
        }
        return found;
      });
      [(has_saves                                                     ? saves
        : xe_host_is_mac() || std::filesystem::is_directory(path, ec) ? rest
                                                                      : files) addObject:url];
      if (has_saves && (has_game || timed_out)) {
        [rest addObject:url];
      } else if (timed_out) {
        [unsearched addObject:url];
      }
    }
    dispatch_async(dispatch_get_main_queue(), ^{
      [self chooseSaveProfile:saves.count ? nil : @""
                         then:^(NSString* profile) {
                           NSArray<NSURL*>* go =
                               saves.count ? rest : [rest arrayByAddingObjectsFromArray:files];
                           if (go.count && others) {
                             others(go);
                           }
                           if (unsearched.count) {
                             [self importSavesFromURLs:unsearched others:nil];
                           }
                           if (profile.length) {
                             [self addSaves:saves skipping:files profile:profile];
                           }
                           for (NSURL* url in profile.length ? rest : urls) {
                             if (!profile.length || ![saves containsObject:url]) {
                               [url stopAccessingSecurityScopedResource];
                             }
                           }
                         }];
    });
  });
}

- (void)addSaves:(NSArray<NSURL*>*)saves
        skipping:(NSArray<NSURL*>*)files
         profile:(NSString*)profile {
  [_host documentImportCoordinatorSetStatusText:NSLocalizedString(@"Adding saves…",
                                                                  @"saves import: status")];
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    IOSSaveImport result;
    for (NSURL* url in files) {
      result.skipped.push_back(std::string(url.lastPathComponent.UTF8String) +
                               ": not a save; add games one at a time");
    }
    for (NSURL* url in saves) {
      xe_import_saves(url.path.UTF8String, std::strtoull(profile.UTF8String, nullptr, 16), &result);
      if (xe::ui::IsPathInIOSDocumentsInbox(url.path.UTF8String)) {
        [NSFileManager.defaultManager removeItemAtURL:url error:nil];
      }
    }
    // Counts as "Label: N", which read right at 1 too.
    NSMutableString* message = [NSMutableString
        stringWithFormat:NSLocalizedString(@"Saves added: %1$lu · Games: %2$lu",
                                           @"saves import: result; counts"),
                         (unsigned long)result.saves, (unsigned long)result.titles.size()];
    if (result.same) {
      [message
          appendFormat:NSLocalizedString(@" · Already there: %lu", @"saves import: result; count"),
                       (unsigned long)result.same];
    }
    if (result.kept) {
      [message appendFormat:NSLocalizedString(@" · Newer there, kept: %lu",
                                              @"saves import: result; count"),
                            (unsigned long)result.kept];
    }
    for (const std::string& skipped : result.skipped) {
      [message appendFormat:@"\n%s", skipped.c_str()];
    }
    dispatch_async(dispatch_get_main_queue(), ^{
      for (NSURL* url in [saves arrayByAddingObjectsFromArray:files]) {
        [url stopAccessingSecurityScopedResource];
      }
      [_host
          documentImportCoordinatorPresentAlertWithTitle:NSLocalizedString(@"Saves Added",
                                                                           @"saves import: title")
                                                 message:message];
    });
  });
}

// |then| gets |profile| when given, else the signed-in profile, else the only one, else the one the
// player picks; nil when there is none or the pick is cancelled.
- (void)chooseSaveProfile:(NSString*)profile then:(void (^)(NSString*))then {
  id<XeniaLiveAccountService> service = profile ? nil : xe_ios_live_account_service();
  if (!service) {
    then(profile);
    return;
  }
  then = [[then copy] autorelease];
  [service localProfilesWithCompletion:^(NSArray<XeniaLiveLocalProfile*>* profiles) {
    if (!profiles.count) {
      [_host
          documentImportCoordinatorPresentAlertWithTitle:NSLocalizedString(@"No Profile",
                                                                           @"saves import: title")
                                                 message:NSLocalizedString(
                                                             @"Create a profile, then add the "
                                                             @"saves again.",
                                                             @"saves import: message")];
    }
    if (profiles.firstObject.thisProfile || profiles.count <= 1) {
      then(profiles.firstObject.profileId);
      return;
    }
    UIAlertController* menu = [UIAlertController
        alertControllerWithTitle:NSLocalizedString(@"Add Saves To", @"saves import: profile menu")
                         message:nil
                  preferredStyle:UIAlertControllerStyleAlert];
    for (XeniaLiveLocalProfile* one in profiles) {
      [menu addAction:[UIAlertAction actionWithTitle:one.gamertag
                                               style:UIAlertActionStyleDefault
                                             handler:^(UIAlertAction* __unused action) {
                                               then(one.profileId);
                                             }]];
    }
    [menu addAction:[UIAlertAction
                        actionWithTitle:NSLocalizedString(@"Cancel", @"saves import: profile menu")
                                  style:UIAlertActionStyleCancel
                                handler:^(UIAlertAction* __unused action) {
                                  then(nil);
                                }]];
    [XETopPresenterAbove([_host documentImportCoordinatorPresenter]) presentViewController:menu
                                                                                  animated:YES
                                                                                completion:nil];
  }];
}

- (void)documentPickerWasCancelled:(UIDocumentPickerViewController* __unused)controller {
  XELOGI("iOS: Document picker cancelled");
  if (_mode == IOSDocumentImportMode::kTouchLayoutImport) {
    _mode = IOSDocumentImportMode::kGameImport;
    [_host documentImportCoordinatorTouchLayoutImportCancelled];
  } else if (_mode == IOSDocumentImportMode::kExternalLibraryFolder) {
    _mode = IOSDocumentImportMode::kGameImport;
  }
}

@end
