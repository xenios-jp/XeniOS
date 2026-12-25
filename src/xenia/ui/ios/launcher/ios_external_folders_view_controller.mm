/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/launcher/ios_external_folders_view_controller.h"

#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

#include "xenia/base/logging.h"

#import "xenia/ui/ios/launcher/ios_game_library_store.h"
#import "xenia/ui/ios/shared/ios_host_capabilities.h"
#import "xenia/ui/ios/shared/ios_theme.h"
#import "xenia/ui/ios/shared/ios_theme_controls.h"
#import "xenia/ui/ios/shared/ios_view_helpers.h"

NSString* const kXeniaIOSExternalLibraryDidChangeNotification =
    @"XeniaIOSExternalLibraryDidChangeNotification";

@interface XeniaIOSExternalFoldersViewController () <UIDocumentPickerDelegate>
@end

@implementation XeniaIOSExternalFoldersViewController {
  std::vector<xe::ui::IOSExternalLibraryLocation> folders_;
  // Set while the picker is up to re-link an unavailable folder.
  BOOL relinking_;
  std::filesystem::path relink_old_root_;
}

- (instancetype)init {
  return [super initWithStyle:UITableViewStyleInsetGrouped];
}

- (void)dealloc {
  [[NSNotificationCenter defaultCenter] removeObserver:self];
  [super dealloc];
}

- (void)viewDidLoad {
  [super viewDidLoad];
  self.title = NSLocalizedString(@"External Folders", @"external folders view controller: title");
  self.view.backgroundColor = [UIColor systemBackgroundColor];
  self.tableView.rowHeight = UITableViewAutomaticDimension;
  self.tableView.estimatedRowHeight = 64.0;

  // Presented modally as the root of its own navigation controller (from the
  // launcher's Add-to-Library sheet) we need a Close button; pushed onto an
  // existing stack (from Settings) the back button already handles dismissal.
  if (self.navigationController.viewControllers.firstObject == self) {
    XESetSheetClose(self, self, @selector(doneTapped:));
  }

  // A share or drive may have been connected while the app was in the background.
  [[NSNotificationCenter defaultCenter] addObserver:self
                                           selector:@selector(reloadFolders)
                                               name:UIApplicationDidBecomeActiveNotification
                                             object:nil];
  [self reloadFolders];
}

- (void)viewWillAppear:(BOOL)animated {
  [super viewWillAppear:animated];
  [self reloadFolders];
}

// Shows the last known list at once and refreshes it in the background:
// resolving the bookmarks can block on an unreachable share or drive.
- (void)reloadFolders {
  // Until they are listed, as they were saved: a server that is gone can hold up the listing, and
  // its folder has to be there to be unlinked.
  if (!xe::ui::CachedIOSExternalLibraryLocations(&folders_)) {
    folders_ = xe::ui::SavedIOSExternalLibraryLocations();
  }
  if (self.isViewLoaded) {
    [self.tableView reloadData];
  }
  [self refreshFoldersInBackground];
}

- (void)refreshFoldersInBackground {
  [self retain];
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    std::vector<xe::ui::IOSExternalLibraryLocation> fresh =
        xe::ui::ListIOSExternalLibraryLocations();
    dispatch_async(dispatch_get_main_queue(), ^{
      folders_ = std::move(fresh);
      if (self.isViewLoaded) {
        [self.tableView reloadData];
      }
      [self release];
    });
  });
}

- (void)notifyExternalLibraryChanged {
  [[NSNotificationCenter defaultCenter]
      postNotificationName:kXeniaIOSExternalLibraryDidChangeNotification
                    object:nil];
}

- (void)doneTapped:(__unused id)sender {
  [self dismissViewControllerAnimated:YES completion:nil];
}

- (void)addFolderTapped:(__unused id)sender {
  relinking_ = NO;
  [self presentFolderPicker];
}

- (void)presentFolderPicker {
  UIDocumentPickerViewController* picker = XENewImportPicker(self, @[ UTTypeFolder ]);
  if (!picker) {
    relinking_ = NO;
    return;
  }
  picker.delegate = self;
  picker.allowsMultipleSelection = NO;
  [self presentViewController:picker animated:YES completion:nil];
  [picker release];
}

- (BOOL)unlinkExternalFolderAtPath:(const std::filesystem::path&)path {
  NSString* removed_name = nil;
  NSError* error = nil;
  if (!xe::ui::RemoveIOSExternalLibraryLocationAtRoot(path, &removed_name, &error)) {
    XEPresentOKAlert(
        self,
        NSLocalizedString(@"Unlink Failed", @"external folders view controller: user-visible text"),
        error.localizedDescription
            ?: NSLocalizedString(@"Could not unlink the selected folder.",
                                 @"external folders view controller: user-visible text"));
    return NO;
  }
  XELOGI("iOS external folders: unlinked '{}'", xe::strip_pii(path.string()));

  // Duplicate records resolving to the same root are all dropped at once, and
  // the list collapses to the empty-state row when nothing is left. Reload
  // rather than animate a single-row delete, which would assert on a row-count
  // mismatch.
  folders_.erase(std::remove_if(folders_.begin(), folders_.end(),
                                [&path](const xe::ui::IOSExternalLibraryLocation& folder) {
                                  return folder.path == path;
                                }),
                 folders_.end());
  [self reloadFolders];
  [self notifyExternalLibraryChanged];
  return YES;
}

#pragma mark - UIDocumentPickerDelegate

- (void)documentPicker:(__unused UIDocumentPickerViewController*)controller
    didPickDocumentsAtURLs:(NSArray<NSURL*>*)urls {
  NSURL* url = urls.firstObject;
  if (!url) {
    return;
  }
  const BOOL relinking = relinking_;
  const std::filesystem::path old_root = relink_old_root_;
  relinking_ = NO;
  relink_old_root_.clear();
  [self retain];
  // Linking first means a failed pick never loses the old entry.
  xe::ui::LinkIOSExternalLibraryLocation(url, ^(BOOL linked, NSError* error) {
    if (!linked) {
      XEPresentOKAlert(
          self,
          relinking ? NSLocalizedString(@"Re-link Failed",
                                        @"external folders view controller: user-visible text")
                    : NSLocalizedString(@"Link Failed",
                                        @"external folders view controller: user-visible text"),
          error.localizedDescription
              ?: NSLocalizedString(@"Could not link the selected folder.",
                                   @"external folders view controller: user-visible text"));
      [self release];
      return;
    }
    if (relinking && !old_root.empty() &&
        old_root != std::filesystem::path(std::string([url.path UTF8String]))) {
      xe::ui::RemoveIOSExternalLibraryLocationAtRoot(old_root, nullptr, nullptr);
    }
    XELOGI("iOS external folders: {} '{}'", relinking ? "re-linked" : "linked",
           xe::strip_pii(url.path ? [url.path UTF8String] : ""));
    [self notifyExternalLibraryChanged];
    [self reloadFolders];
    [self release];
  });
}

- (void)documentPickerWasCancelled:(__unused UIDocumentPickerViewController*)controller {
  relinking_ = NO;
  relink_old_root_.clear();
}

- (void)tableView:(UITableView*)tableView didSelectRowAtIndexPath:(NSIndexPath*)indexPath {
  [tableView deselectRowAtIndexPath:indexPath animated:YES];
  if ([self isAddRow:indexPath]) {
    [self addFolderTapped:nil];
    return;
  }
  if (indexPath.row >= static_cast<NSInteger>(folders_.size())) {
    return;
  }
  const xe::ui::IOSExternalLibraryLocation folder = folders_[static_cast<size_t>(indexPath.row)];
  if (folder.available) {
    return;
  }
  NSString* name = folder.name.empty()
                       ? NSLocalizedString(@"this folder",
                                           @"external folders view controller: user-visible text")
                       : ToNSString(folder.name);
  NSString* message =
      folder.network_share && !xe_host_is_mac()
          ? NSLocalizedString(
                @"\"%@\" is on a server that isn't connected. Open the Files app, tap "
                @"the server once, then come back. If it still says Not connected, "
                @"pick the folder again to re-link it.",
                @"external folders view controller: message")
          : NSLocalizedString(@"XeniOS can't reach \"%@\". If the "
                              @"drive or share is connected, pick the "
                              @"folder again to re-link it.",
                              @"external folders view controller: message");
  UIAlertController* alert = [UIAlertController
      alertControllerWithTitle:NSLocalizedString(@"Folder Unavailable",
                                                 @"external folders view controller: title")
                       message:[NSString stringWithFormat:message, name]
                preferredStyle:UIAlertControllerStyleAlert];
  [alert addAction:[UIAlertAction
                       actionWithTitle:NSLocalizedString(@"Cancel",
                                                         @"external folders view controller: title")
                                 style:UIAlertActionStyleCancel
                               handler:nil]];
  const std::filesystem::path old_root = folder.path;
  [alert addAction:[UIAlertAction
                       actionWithTitle:NSLocalizedString(@"Re-link",
                                                         @"external folders view controller: title")
                                 style:UIAlertActionStyleDefault
                               handler:^(__unused UIAlertAction* action) {
                                 relinking_ = YES;
                                 relink_old_root_ = old_root;
                                 [self presentFolderPicker];
                               }]];
  [self presentViewController:alert animated:YES completion:nil];
}

#pragma mark - Table view

- (NSInteger)numberOfSectionsInTableView:(__unused UITableView*)tableView {
  return 1;
}

// The linked folders, then a last row that links another. Not on a Mac, where Add Games takes
// folders too.
- (NSInteger)tableView:(__unused UITableView*)tableView
    numberOfRowsInSection:(__unused NSInteger)section {
  return static_cast<NSInteger>(folders_.size()) + (xe_host_is_mac() ? 0 : 1);
}

- (BOOL)isAddRow:(NSIndexPath*)indexPath {
  return indexPath.row == static_cast<NSInteger>(folders_.size());
}

- (NSString*)tableView:(__unused UITableView*)tableView
    titleForFooterInSection:(__unused NSInteger)section {
  if (xe_host_is_mac() && folders_.empty()) {
    return NSLocalizedString(@"The folders of the games you add show here.",
                             @"external folders view controller: footer (Mac)");
  }
  if (xe_host_is_mac()) {
    return NSLocalizedString(
        @"Games in these folders show in your library without being copied. Control-click a "
        @"folder to unlink it; its files stay where they are.",
        @"external folders view controller: footer (Mac)");
  }
  return NSLocalizedString(
      @"Games in these folders show in your library without being copied. Swipe a folder to "
      @"unlink it; its files stay where they are.",
      @"external folders view controller: user-visible text");
}

- (UITableViewCell*)tableView:(UITableView*)tableView
        cellForRowAtIndexPath:(NSIndexPath*)indexPath {
  static NSString* const kFolderCellId = @"XeniaIOSExternalFoldersFolderCell";
  UITableViewCell* cell = [tableView dequeueReusableCellWithIdentifier:kFolderCellId];
  if (!cell) {
    cell = [[[UITableViewCell alloc] initWithStyle:UITableViewCellStyleSubtitle
                                   reuseIdentifier:kFolderCellId] autorelease];
    xe_style_table_cell(cell);
    cell.textLabel.numberOfLines = 0;
  }
  cell.detailTextLabel.numberOfLines = 1;
  cell.detailTextLabel.lineBreakMode = NSLineBreakByTruncatingMiddle;
  cell.accessoryType = UITableViewCellAccessoryNone;

  if ([self isAddRow:indexPath]) {
    cell.textLabel.text =
        NSLocalizedString(@"Link Folder…", @"external folders view controller: button");
    cell.textLabel.textColor = [XeniaTheme accent];
    cell.detailTextLabel.text = nil;
    cell.imageView.image = XERowSymbolImage(@"plus", [XeniaTheme accent]);
    cell.selectionStyle = UITableViewCellSelectionStyleDefault;
    cell.accessibilityTraits = UIAccessibilityTraitButton;
    return cell;
  }

  const xe::ui::IOSExternalLibraryLocation& folder = folders_[static_cast<size_t>(indexPath.row)];
  cell.textLabel.text =
      folder.name.empty()
          ? NSLocalizedString(@"External Library", @"external folders view controller: label text")
          : ToNSString(folder.name);
  cell.textLabel.textColor = [XeniaTheme textPrimary];
  if (folder.available) {
    cell.detailTextLabel.text = ToNSString(folder.path.string());
  } else if (folder.network_share) {
    cell.detailTextLabel.text =
        xe_host_is_mac()
            ? NSLocalizedString(@"Not connected. Connect to the server in Finder, then come back. "
                                @"If that doesn't help, click here to re-link.",
                                @"external folders view controller: detail text (Mac)")
            : NSLocalizedString(
                  @"Not connected. Open the Files app, tap the server once, then come back. "
                  @"If that doesn't help, tap here to re-link.",
                  @"external folders view controller: detail text");
    cell.detailTextLabel.numberOfLines = 0;
    cell.detailTextLabel.lineBreakMode = NSLineBreakByWordWrapping;
  } else {
    cell.detailTextLabel.text =
        xe_host_is_mac() ? NSLocalizedString(@"Unavailable · Click to Re-link",
                                             @"external folders view controller: detail text (Mac)")
                         : NSLocalizedString(@"Unavailable · Tap to Re-link",
                                             @"external folders view controller: detail text");
  }
  cell.detailTextLabel.textColor =
      folder.available ? [XeniaTheme textSecondary] : [XeniaTheme statusWarning];
  cell.imageView.image = folder.available ? XERowSymbolImage(@"folder.fill", nil)
                                          : XERowSymbolImage(@"exclamationmark.triangle.fill",
                                                             [XeniaTheme statusWarning]);
  cell.selectionStyle =
      folder.available ? UITableViewCellSelectionStyleNone : UITableViewCellSelectionStyleDefault;
  cell.accessibilityTraits =
      folder.available ? UIAccessibilityTraitStaticText : UIAccessibilityTraitButton;
  return cell;
}

- (BOOL)tableView:(__unused UITableView*)tableView canEditRowAtIndexPath:(NSIndexPath*)indexPath {
  return indexPath.row < static_cast<NSInteger>(folders_.size());
}

- (UISwipeActionsConfiguration*)tableView:(__unused UITableView*)tableView
    trailingSwipeActionsConfigurationForRowAtIndexPath:(NSIndexPath*)indexPath {
  if (indexPath.row >= static_cast<NSInteger>(folders_.size())) {
    return nil;
  }
  // Capture the folder path now, not the index path: a reload between opening the
  // swipe and confirming it could otherwise unlink the wrong row.
  const std::filesystem::path path = folders_[static_cast<size_t>(indexPath.row)].path;
  __unsafe_unretained XeniaIOSExternalFoldersViewController* unsafe_self = self;
  UIContextualAction* unlink = [UIContextualAction
      contextualActionWithStyle:UIContextualActionStyleDestructive
                          title:NSLocalizedString(@"Unlink",
                                                  @"external folders view controller: title")
                        handler:^(__unused UIContextualAction* action, __unused UIView* sourceView,
                                  void (^completionHandler)(BOOL)) {
                          completionHandler([unsafe_self unlinkExternalFolderAtPath:path]);
                        }];
  return [UISwipeActionsConfiguration configurationWithActions:@[ unlink ]];
}

@end
