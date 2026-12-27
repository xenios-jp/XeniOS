/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/touch/touch_layout_ui_coordinator_ios.h"

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "xenia/base/logging.h"
#include "xenia/config.h"
#include "xenia/hid/touch/touch_layout_ios.h"

#import "xenia/ui/ios/shared/ios_online_features.h"
#import "xenia/ui/ios/shared/ios_view_helpers.h"
#import "xenia/ui/ios/touch/touch_layout_library_ios.h"
#import "xenia/ui/ios/touch/touch_layout_library_view_ios.h"
#import "xenia/ui/ios/touch/touch_layout_store_ios.h"

using namespace xe::hid::touch;
using namespace xe::ui;

namespace {

constexpr NSUInteger kXeniaIOSTouchLayoutMaxBytes = 64 * 1024;
constexpr NSUInteger kXeniaIOSTouchLayoutURLMaxLength = 2048;

bool TouchLayoutControlsMatch(const IOSTouchLayoutModel& layout,
                              const IOSTouchLayoutModel& reference_layout) {
  IOSTouchLayoutModel comparable_layout = layout;
  comparable_layout.layout_id = reference_layout.layout_id;
  comparable_layout.display_name = reference_layout.display_name;
  comparable_layout.author = reference_layout.author;
  comparable_layout.base_template = reference_layout.base_template;
  return TouchLayoutContentMatches(comparable_layout, reference_layout);
}

std::string DeviceDefaultAssignmentForStaleInlineLayout(const IOSTouchLayoutModel& layout) {
  const std::string default_layout_id = DefaultOfficialTouchLayoutLocalID();
  if (default_layout_id != kOfficialTouchLayoutFPSFullLocalID) {
    return std::string();
  }

  if (TouchLayoutControlsMatch(
          layout,
          MakeOfficialIOSTouchLayoutModelForLocalID(
              kOfficialTouchLayoutFPSCompactLocalID)) ||
      TouchLayoutControlsMatch(
          layout, MakeOfficialIOSTouchLayoutModelForLocalID(default_layout_id))) {
    return default_layout_id;
  }
  return std::string();
}

std::string OfficialResetLayoutIDForRuntimeLayout(const IOSTouchLayoutModel* layout) {
  const std::string default_layout_id = DefaultOfficialTouchLayoutLocalID();
  const std::string base_template = NormalizeOfficialTouchLayoutBaseTemplate(
      layout ? layout->base_template : std::string());
  if (default_layout_id == kOfficialTouchLayoutFPSFullLocalID &&
      base_template == kOfficialTouchLayoutFPSCompactLocalID) {
    return default_layout_id;
  }
  return base_template;
}

bool LoadLayoutForLocalID(const std::string& local_id, IOSTouchLayoutModel* layout,
                          NSString** error = nil) {
  if (IsOfficialTouchLayoutLocalID(local_id)) {
    *layout = MakeOfficialIOSTouchLayoutModelForLocalID(local_id);
    return true;
  }
  return LoadIOSTouchLayoutModelAtPath(IOSTouchLayoutPathForLocalID(local_id), layout, error);
}

bool ParseLayout(NSData* bytes, IOSTouchLayoutModel* layout, NSString** error = nil) {
  NSString* problem = nil;
  if (!bytes.length) {
    problem = NSLocalizedString(@"The touch layout payload was empty.",
                                @"Error text: layout payload is empty");
  } else {
    try {
      const toml::table table =
          toml::parse(std::string_view(static_cast<const char*>(bytes.bytes), bytes.length));
      *layout = MakeTouchLayoutSeedModelForTable(table);
      if (!ApplyIOSTouchLayoutModel(table, layout)) {
        problem = NSLocalizedString(@"Touch layout file could not be applied.",
                                    @"Error text: layout file could not be applied");
      }
    } catch (const std::exception& e) {
      problem = [NSString
          stringWithFormat:NSLocalizedString(@"Failed to parse touch layout: %s",
                                             @"Error text; %s is the parser's description"),
                           e.what()];
    }
  }
  if (error) {
    *error = problem;
  }
  return !problem;
}

void SaveTouchLayoutConfig(uint32_t title_id, const toml::table& config_table) {
  try {
    config::SaveGameConfig(title_id, config_table);
  } catch (const std::exception& e) {
    XELOGE("iOS: failed to save touch layout for title {:08X}: {}", title_id, e.what());
  }
}

void WriteTitleTouchLayoutAssignment(uint32_t title_id, const std::string& local_id) {
  toml::table config_table = config::LoadGameConfig(title_id);
  toml::table assignment_table;
  assignment_table.insert_or_assign("local_layout_id", local_id);
  config_table.insert_or_assign(kTouchLayoutAssignmentSection, std::move(assignment_table));
  config_table.erase("TouchLayout");
  SaveTouchLayoutConfig(title_id, config_table);
}

NSString* SuggestedLayoutName(NSString* file_name) {
  NSString* name = file_name.stringByDeletingPathExtension;
  return [name.lowercaseString hasSuffix:@".touchlayout"] ? name.stringByDeletingPathExtension
                                                          : name;
}

// Returns what is wrong with a finished download, or nil and its bytes.
NSString* ReadDownloadedLayout(NSURL* location, NSURLResponse* response, NSError* error,
                               NSData** bytes) {
  if (error || !location) {
    return error.localizedDescription
               ?: NSLocalizedString(@"The touch layout could not be downloaded.",
                                    @"Error text: download failed");
  }
  if ([response isKindOfClass:[NSHTTPURLResponse class]]) {
    const NSInteger status = ((NSHTTPURLResponse*)response).statusCode;
    if (status < 200 || status >= 300) {
      return
          [NSString stringWithFormat:NSLocalizedString(@"Download failed with HTTP %ld.",
                                                       @"Error text; %ld is the HTTP status code"),
                                     static_cast<long>(status)];
    }
  }
  NSError* file_error = nil;
  NSNumber* file_size =
      [[NSFileManager defaultManager] attributesOfItemAtPath:location.path
                                                       error:&file_error][NSFileSize];
  if (!file_size) {
    return file_error.localizedDescription
               ?: NSLocalizedString(@"The downloaded layout could not be inspected.",
                                    @"Error text: downloaded layout could not be inspected");
  }
  if (!file_size.unsignedLongLongValue) {
    return NSLocalizedString(@"The downloaded layout was empty.",
                             @"Error text: downloaded layout is empty");
  }
  if (file_size.unsignedLongLongValue > kXeniaIOSTouchLayoutMaxBytes) {
    return NSLocalizedString(@"The downloaded layout is larger than 64 KB and was rejected.",
                             @"Error text: downloaded layout is too large");
  }
  *bytes = [NSData dataWithContentsOfURL:location options:0 error:&file_error];
  if ((*bytes).length) {
    return nil;
  }
  return file_error.localizedDescription
             ?: NSLocalizedString(@"The downloaded layout could not be read.",
                                  @"Error text: downloaded layout could not be read");
}

}  // namespace

@implementation XeniaIOSTouchLayoutUICoordinator {
  id<XeniaIOSTouchLayoutUICoordinatorHost> _host;
  std::unique_ptr<IOSTouchLayoutModel> _pendingInstall;
  NSString* _pendingInstallSuggestedName;
}

- (instancetype)initWithHost:(id<XeniaIOSTouchLayoutUICoordinatorHost>)host {
  if (!(self = [super init])) {
    return nil;
  }
  _host = host;
  return self;
}

- (void)dealloc {
  [_pendingInstallSuggestedName release];
  [super dealloc];
}

- (BOOL)hasPendingInstall {
  return _pendingInstall != nullptr;
}

- (IOSTouchRuntimeModel*)runtimeModel {
  return [_host touchLayoutCoordinatorRuntimeModel];
}

- (void)showStatus:(NSString*)text style:(XeniaIOSStatusToastStyle)style {
  [_host touchLayoutCoordinatorSetStatusText:text style:style];
}

- (void)showStatus:(NSString*)format name:(NSString*)name style:(XeniaIOSStatusToastStyle)style {
  [self showStatus:[NSString stringWithFormat:format, name] style:style];
}

- (void)showAlert:(NSString*)message {
  [_host touchLayoutCoordinatorPresentAlertWithTitle:
             NSLocalizedString(@"Touch Layout", @"Alert title for touch layout install problems")
                                             message:message];
}

- (void)setGameplayModalPending:(BOOL)pending {
  [_host touchLayoutCoordinatorSetGameplayModalPresentationPending:pending];
  [_host touchLayoutCoordinatorUpdateTouchOverlayVisibilityAnimated:YES];
}

// Finds a saved or official layout, or tells the player that it is gone.
- (BOOL)findLayout:(NSString*)local_id info:(IOSTouchLocalLayoutInfo*)info_out {
  for (IOSTouchLocalLayoutInfo& info : AvailableLocalIOSTouchLayouts()) {
    if ([local_id isEqualToString:ToNSString(info.local_id)]) {
      *info_out = std::move(info);
      return YES;
    }
  }
  [self showStatus:NSLocalizedString(@"Selected layout is no longer available.",
                                     @"Toast: the chosen layout is gone")
             style:XeniaIOSStatusToastStyleInfo];
  return NO;
}

- (void)showLibrary {
  const std::string title_default =
      ReadTitleTouchLayoutAssignment([_host touchLayoutCoordinatorActiveTitleID]);
  const std::string global_default = ReadGlobalTouchLayoutAssignment();
  NSMutableArray<XeniaTouchLayoutLibraryItem*>* items = [NSMutableArray array];
  for (const IOSTouchLocalLayoutInfo& info : AvailableLocalIOSTouchLayouts()) {
    XeniaTouchLayoutLibraryItem* item = [[[XeniaTouchLayoutLibraryItem alloc] init] autorelease];
    item.localID = ToNSString(info.local_id);
    item.displayName = ToNSString(info.display_name);
    item.author = ToNSString(info.author);
    item.official = info.official;
    item.thumbnail = RenderTouchLayoutThumbnail(info.layout, CGSizeMake(120.0, 68.0));
    item.isDefaultForCurrentTitle = title_default == info.local_id;
    item.isDefaultForAllGames = global_default == info.local_id;
    item.isFavorite = IsFavoriteTouchLayoutLocalID(info.local_id);
    [items addObject:item];
  }
  IOSTouchRuntimeModel* runtime_model = [self runtimeModel];
  [_host
      touchLayoutCoordinatorShowLayoutLibraryWithItems:items
                                  currentLayoutLocalID:runtime_model
                                                           ? ToNSString(
                                                                 runtime_model->layout().layout_id)
                                                           : @""];
}

- (void)refreshLibraryIfVisible {
  if ([_host touchLayoutCoordinatorIsShowingLayoutLibrary]) {
    [self showLibrary];
  }
}

- (void)setLayout:(const IOSTouchLayoutModel&)layout localID:(const std::string&)local_id {
  [_host touchLayoutCoordinatorSetActiveLocalID:local_id];
  if (IOSTouchRuntimeModel* runtime_model = [self runtimeModel]) {
    runtime_model->SetLayout(layout);
  }
  [_host touchLayoutCoordinatorRefreshTouchOverlayLayoutModel];
}

// Sets a layout the player chose, keeps it for the running game and says so.
- (void)chooseLayout:(const IOSTouchLayoutModel&)layout
             localID:(const std::string&)local_id
              status:(NSString*)format
                name:(const std::string&)name {
  [self setLayout:layout localID:local_id];
  [self refreshLibraryIfVisible];
  [self saveCurrentLayoutForTitleID:[_host touchLayoutCoordinatorActiveTitleID]];
  [self showStatus:format name:ToNSString(name) style:XeniaIOSStatusToastStyleSuccess];
}

- (void)applyDefaultLayoutModel {
  if (![self runtimeModel]) {
    return;
  }
  std::string local_id = ReadGlobalTouchLayoutAssignment();
  IOSTouchLayoutModel layout;
  if (local_id.empty() || !LoadLayoutForLocalID(local_id, &layout)) {
    if (!local_id.empty()) {
      WriteGlobalTouchLayoutAssignment(std::string());
    }
    local_id = DefaultOfficialTouchLayoutLocalID();
    layout = MakeOfficialIOSTouchLayoutModelForLocalID(local_id);
  }
  [self setLayout:layout localID:local_id];
}

- (void)applyLayoutModelForTitleID:(uint32_t)title_id {
  [self applyDefaultLayoutModel];
  if (!title_id || ![self runtimeModel]) {
    return;
  }

  toml::table config_table = config::LoadGameConfig(title_id);
  IOSTouchLayoutModel layout;
  if (auto assigned =
          config_table[kTouchLayoutAssignmentSection]["local_layout_id"].value<std::string>()) {
    std::string local_id;
    NSString* error_message = nil;
    if (!TryNormalizeConfiguredTouchLayoutLocalID(*assigned, &local_id)) {
      XELOGW("iOS: ignoring invalid assigned touch layout id {}", *assigned);
    } else if (LoadLayoutForLocalID(local_id, &layout, &error_message)) {
      [self setLayout:layout localID:local_id];
      [self saveCurrentLayoutForTitleID:title_id];
      return;
    } else {
      XELOGW("iOS: assigned touch layout {} missing or invalid: {}", local_id,
             error_message ? error_message.UTF8String : "unknown error");
    }
  }

  const toml::table* touch_layout_table = config_table["TouchLayout"].as_table();
  if (!touch_layout_table) {
    return;
  }
  layout = MakeTouchLayoutSeedModelForTable(*touch_layout_table);
  if (!ApplyIOSTouchLayoutModel(*touch_layout_table, &layout)) {
    return;
  }

  const std::string migrated_id = DeviceDefaultAssignmentForStaleInlineLayout(layout);
  if (migrated_id.empty()) {
    [self setLayout:layout localID:std::string()];
    return;
  }
  [self setLayout:MakeOfficialIOSTouchLayoutModelForLocalID(migrated_id) localID:migrated_id];
  [self saveCurrentLayoutForTitleID:title_id];
}

- (void)saveCurrentLayoutForTitleID:(uint32_t)title_id {
  IOSTouchRuntimeModel* runtime_model = [self runtimeModel];
  if (!title_id || !runtime_model) {
    return;
  }

  const IOSTouchLayoutModel& layout = runtime_model->layout();
  const std::string active_id = [_host touchLayoutCoordinatorActiveLocalID];
  IOSTouchLayoutModel source_layout;
  if (!active_id.empty() && LoadLayoutForLocalID(active_id, &source_layout) &&
      TouchLayoutContentMatches(layout, source_layout)) {
    WriteTitleTouchLayoutAssignment(title_id, active_id);
    return;
  }
  toml::table config_table = config::LoadGameConfig(title_id);
  config_table.insert_or_assign("TouchLayout", EncodeIOSTouchLayoutModel(layout));
  config_table.erase(kTouchLayoutAssignmentSection);
  SaveTouchLayoutConfig(title_id, config_table);
}

- (void)presentLibrary {
  if ([self runtimeModel]) {
    [self showLibrary];
  }
}

- (void)applyLayoutWithLocalID:(NSString*)local_id {
  IOSTouchLocalLayoutInfo info;
  if ([self findLayout:local_id info:&info]) {
    [self applyLayoutInfo:info];
  }
}

- (void)applyLayoutInfo:(const IOSTouchLocalLayoutInfo&)info {
  if ([self runtimeModel]) {
    [self chooseLayout:info.layout
               localID:info.local_id
                status:NSLocalizedString(@"Applied %@.", @"Toast; %@ is the layout name")
                  name:info.display_name];
  }
}

- (void)askForLayoutName:(NSString*)title
             description:(NSString*)description
             defaultText:(NSString*)default_text
              completion:(void (^)(NSString* name))completion {
  [_host touchLayoutCoordinatorPresentKeyboardPromptWithTitle:title
                                                  description:description
                                                  defaultText:default_text
                                                   completion:^(BOOL cancelled, NSString* text) {
                                                     NSString* name = [text
                                                         stringByTrimmingCharactersInSet:
                                                             [NSCharacterSet
                                                                 whitespaceAndNewlineCharacterSet]];
                                                     if (!cancelled && name.length) {
                                                       completion(name);
                                                     }
                                                   }];
}

- (void)renameLayoutWithLocalID:(NSString*)local_id {
  IOSTouchLocalLayoutInfo info;
  if (![self findLayout:local_id info:&info]) {
    return;
  }
  if (info.official) {
    [self showStatus:NSLocalizedString(@"Official presets cannot be renamed.",
                                       @"Toast: bundled presets cannot be renamed")
               style:XeniaIOSStatusToastStyleInfo];
    return;
  }
  __unsafe_unretained XeniaIOSTouchLayoutUICoordinator* unsafe_self = self;
  [self askForLayoutName:NSLocalizedString(@"Rename Layout", @"Prompt title: rename a layout")
             description:NSLocalizedString(@"Enter a new name for the saved local layout.",
                                           @"Prompt text: rename a layout")
             defaultText:ToNSString(info.display_name)
              completion:^(NSString* name) {
                [unsafe_self renameLayout:info to:name];
              }];
}

// By value: a block keeps a reference as one, and the caller's copy is gone when it runs.
- (void)renameLayout:(IOSTouchLocalLayoutInfo)info to:(NSString*)name {
  const std::string new_id = UniqueIOSTouchLayoutLocalIDForBaseName(name, info.local_id);
  IOSTouchLayoutModel layout;
  NSString* error_message = nil;
  bool ok = LoadIOSTouchLayoutModelAtPath(info.path, &layout, &error_message);
  if (ok) {
    layout.layout_id = new_id;
    layout.display_name = name.UTF8String;
    if (layout.author.empty()) {
      layout.author = "Local";
    }
    ok = WriteIOSTouchLayoutModel(layout, IOSTouchLayoutPathForLocalID(new_id), &error_message);
  }
  if (!ok) {
    [self showStatus:error_message style:XeniaIOSStatusToastStyleError];
    return;
  }

  if (new_id != info.local_id) {
    std::error_code remove_ec;
    std::filesystem::remove(info.path, remove_ec);
    if (remove_ec) {
      [self showStatus:NSLocalizedString(@"Renamed %@, but the old file could not be removed.",
                                         @"Toast; %@ is the new layout name")
                  name:name
                 style:XeniaIOSStatusToastStyleError];
      return;
    }
  }

  if ([_host touchLayoutCoordinatorActiveLocalID] == info.local_id) {
    [_host touchLayoutCoordinatorSetActiveLocalID:std::string()];
  }
  if (ReadGlobalTouchLayoutAssignment() == info.local_id) {
    WriteGlobalTouchLayoutAssignment(new_id);
  }
  if (IsFavoriteTouchLayoutLocalID(info.local_id)) {
    SetFavoriteTouchLayoutLocalID(info.local_id, false);
    SetFavoriteTouchLayoutLocalID(new_id, true);
  }
  const uint32_t title_id = [_host touchLayoutCoordinatorActiveTitleID];
  if (ReadTitleTouchLayoutAssignment(title_id) == info.local_id) {
    WriteTitleTouchLayoutAssignment(title_id, new_id);
  }

  [self refreshLibraryIfVisible];
  [self showStatus:NSLocalizedString(@"Renamed %@.", @"Toast; %@ is the new layout name")
              name:name
             style:XeniaIOSStatusToastStyleSuccess];
}

- (void)deleteLayoutWithLocalID:(NSString*)local_id {
  IOSTouchLocalLayoutInfo info;
  if (![self findLayout:local_id info:&info]) {
    return;
  }
  if (info.official) {
    [self showStatus:NSLocalizedString(@"Official presets cannot be deleted.",
                                       @"Toast: bundled presets cannot be deleted")
               style:XeniaIOSStatusToastStyleInfo];
    return;
  }
  UIAlertController* confirm =
      XEAlert(NSLocalizedString(@"Delete Layout?", @"Alert title: confirm deleting a layout"),
              NSLocalizedString(@"This removes the saved local layout file.",
                                @"Alert message: confirm deleting a layout"));
  XEAddCancelButton(confirm);
  __unsafe_unretained XeniaIOSTouchLayoutUICoordinator* unsafe_self = self;
  XEAddAlertButton(confirm,
                   NSLocalizedString(@"Delete", @"Alert button: confirm deleting a layout"),
                   UIAlertActionStyleDestructive, ^{
                     [unsafe_self deleteLayout:info];
                   });
  [[_host touchLayoutCoordinatorTopPresenter] presentViewController:confirm
                                                           animated:YES
                                                         completion:nil];
}

- (void)deleteLayout:(const IOSTouchLocalLayoutInfo&)info {
  std::error_code remove_ec;
  if (!std::filesystem::remove(info.path, remove_ec)) {
    [self showStatus:NSLocalizedString(@"Failed to delete saved layout.",
                                       @"Toast: deleting a layout failed")
               style:XeniaIOSStatusToastStyleError];
    return;
  }

  if ([_host touchLayoutCoordinatorActiveLocalID] == info.local_id) {
    [_host touchLayoutCoordinatorSetActiveLocalID:std::string()];
  }
  if (ReadGlobalTouchLayoutAssignment() == info.local_id) {
    WriteGlobalTouchLayoutAssignment(std::string());
  }
  SetFavoriteTouchLayoutLocalID(info.local_id, false);
  const uint32_t title_id = [_host touchLayoutCoordinatorActiveTitleID];
  if (ReadTitleTouchLayoutAssignment(title_id) == info.local_id) {
    toml::table config_table = config::LoadGameConfig(title_id);
    config_table.erase(kTouchLayoutAssignmentSection);
    SaveTouchLayoutConfig(title_id, config_table);
  }

  [self refreshLibraryIfVisible];
  [self showStatus:NSLocalizedString(@"Deleted %@.", @"Toast; %@ is the layout name")
              name:ToNSString(info.display_name)
             style:XeniaIOSStatusToastStyleSuccess];
}

- (void)saveCurrentLayoutCopy {
  IOSTouchRuntimeModel* runtime_model = [self runtimeModel];
  if (!runtime_model) {
    return;
  }
  const std::string& current_name = runtime_model->layout().display_name;
  __unsafe_unretained XeniaIOSTouchLayoutUICoordinator* unsafe_self = self;
  [self
      askForLayoutName:NSLocalizedString(@"Save Layout Copy",
                                         @"Prompt title: save a copy of the layout")
           description:NSLocalizedString(@"Enter a name for the saved local layout.",
                                         @"Prompt text: save a copy of the layout")
           defaultText:current_name.empty()
                           ? NSLocalizedString(@"Custom Layout",
                                               @"Default name suggested when saving a layout copy")
                           : ToNSString(current_name)
            completion:^(NSString* name) {
              [unsafe_self saveCurrentLayoutAs:name];
            }];
}

- (void)saveCurrentLayoutAs:(NSString*)name {
  IOSTouchRuntimeModel* runtime_model = [self runtimeModel];
  if (!runtime_model) {
    return;
  }
  IOSTouchLayoutModel layout = runtime_model->layout();
  layout.layout_id = UniqueIOSTouchLayoutLocalIDForBaseName(name);
  layout.display_name = name.UTF8String;
  layout.author = "Local";
  layout.base_template = NormalizeOfficialTouchLayoutBaseTemplate(layout.base_template);

  NSString* error_message = nil;
  if (!WriteIOSTouchLayoutModel(layout, IOSTouchLayoutPathForLocalID(layout.layout_id),
                                &error_message)) {
    [self showStatus:error_message style:XeniaIOSStatusToastStyleError];
    return;
  }
  [self refreshLibraryIfVisible];
  [self showStatus:NSLocalizedString(@"Saved copy %@.", @"Toast; %@ is the new layout name")
              name:name
             style:XeniaIOSStatusToastStyleSuccess];
}

- (void)importFromFile {
  if ([_host touchLayoutCoordinatorGameRunning]) {
    [self setGameplayModalPending:YES];
  }
  [_host touchLayoutCoordinatorOpenTouchLayoutFileImportPicker];
}

// Adds a layout from outside to the library and sets it; returns what went wrong.
- (NSString*)addLayout:(IOSTouchLayoutModel)layout baseName:(NSString*)base_name {
  layout.layout_id = UniqueIOSTouchLayoutLocalIDForBaseName(base_name);
  if (layout.author.empty()) {
    layout.author = "Imported";
  }
  layout.base_template = NormalizeOfficialTouchLayoutBaseTemplate(layout.base_template);
  NSString* error_message = nil;
  if (!WriteIOSTouchLayoutModel(layout, IOSTouchLayoutPathForLocalID(layout.layout_id),
                                &error_message)) {
    [self showStatus:error_message style:XeniaIOSStatusToastStyleError];
    return error_message;
  }
  [self chooseLayout:layout
             localID:std::string()
              status:NSLocalizedString(@"Imported %@.", @"Toast; %@ is the layout name")
                name:layout.display_name];
  return nil;
}

- (void)importLayoutAtURL:(NSURL*)url {
  const BOOL access_granted = [url startAccessingSecurityScopedResource];
  NSString* error_message = nil;
  IOSTouchLayoutModel layout;
  const bool ok = LoadIOSTouchLayoutModelAtPath(url.path.UTF8String, &layout, &error_message);
  if (access_granted) {
    [url stopAccessingSecurityScopedResource];
  }
  if (!ok) {
    [self showStatus:error_message
                         ?: NSLocalizedString(@"Failed to import touch layout.",
                                              @"Toast: importing a layout failed")
               style:XeniaIOSStatusToastStyleError];
  } else if ([self runtimeModel]) {
    NSString* file_name = url.lastPathComponent.stringByDeletingPathExtension;
    [self addLayout:layout
           baseName:!layout.display_name.empty() ? ToNSString(layout.display_name)
                    : file_name.length           ? file_name
                                                 : @"imported_layout"];
  }
  [self setGameplayModalPending:NO];
}

- (void)exportLayout:(const IOSTouchLayoutModel&)layout name:(const std::string&)name {
  const std::filesystem::path export_path =
      std::filesystem::path(NSTemporaryDirectory().UTF8String) /
      ((name.empty() ? "touch_layout" : MakeTouchLayoutSlug(name)) + ".touchlayout.toml");
  NSString* error_message = nil;
  if (!WriteIOSTouchLayoutModel(layout, export_path, &error_message)) {
    [self showStatus:error_message style:XeniaIOSStatusToastStyleError];
    return;
  }

  if ([_host touchLayoutCoordinatorGameRunning]) {
    [self setGameplayModalPending:YES];
  }

  UIActivityViewController* sheet = [[[UIActivityViewController alloc]
      initWithActivityItems:@[ [NSURL fileURLWithPath:ToNSString(export_path.string())] ]
      applicationActivities:nil] autorelease];
  __unsafe_unretained XeniaIOSTouchLayoutUICoordinator* unsafe_self = self;
  sheet.completionWithItemsHandler =
      ^(__unused UIActivityType activity_type, __unused BOOL completed,
        __unused NSArray* returned_items, __unused NSError* activity_error) {
        [unsafe_self setGameplayModalPending:NO];
      };
  UIViewController* presenter = [_host touchLayoutCoordinatorTopPresenter];
  UIPopoverPresentationController* popover = sheet.popoverPresentationController;
  popover.sourceView = presenter.view;
  popover.sourceRect = CGRectMake(CGRectGetMidX(presenter.view.bounds),
                                  CGRectGetMidY(presenter.view.bounds), 1.0, 1.0);
  popover.permittedArrowDirections = 0;
  [presenter presentViewController:sheet animated:YES completion:nil];
}

- (void)exportCurrentLayout {
  if (IOSTouchRuntimeModel* runtime_model = [self runtimeModel]) {
    [self exportLayout:runtime_model->layout() name:runtime_model->layout().display_name];
  }
}

- (void)exportLayoutWithLocalID:(NSString*)local_id {
  IOSTouchLocalLayoutInfo info;
  if ([self findLayout:local_id info:&info]) {
    [self exportLayout:info.layout name:info.display_name];
  }
}

- (void)setLayoutDefaultForCurrentTitleWithLocalID:(NSString*)local_id {
  if (![_host touchLayoutCoordinatorActiveTitleID]) {
    [self
        showStatus:NSLocalizedString(@"No active game title for this layout default.",
                                     @"Toast: no game is active, so no per-game default can be set")
             style:XeniaIOSStatusToastStyleInfo];
    return;
  }
  IOSTouchLocalLayoutInfo info;
  if ([self findLayout:local_id info:&info]) {
    [self applyLayoutInfo:info];
    [self showStatus:NSLocalizedString(@"Default for this game is %@.",
                                       @"Toast; %@ is the layout name")
                name:ToNSString(info.display_name)
               style:XeniaIOSStatusToastStyleInfo];
  }
}

- (void)setLayoutDefaultForAllGamesWithLocalID:(NSString*)local_id {
  IOSTouchLocalLayoutInfo info;
  if ([self findLayout:local_id info:&info]) {
    WriteGlobalTouchLayoutAssignment(info.local_id);
    [self refreshLibraryIfVisible];
    [self showStatus:NSLocalizedString(@"Default for all games is %@.",
                                       @"Toast; %@ is the layout name")
                name:ToNSString(info.display_name)
               style:XeniaIOSStatusToastStyleInfo];
  }
}

- (void)setLayoutFavoriteWithLocalID:(NSString*)local_id favorite:(BOOL)favorite {
  IOSTouchLocalLayoutInfo info;
  if ([self findLayout:local_id info:&info]) {
    SetFavoriteTouchLayoutLocalID(info.local_id, favorite);
    [self refreshLibraryIfVisible];
    [self
        showStatus:favorite ? NSLocalizedString(@"Favorited %@.", @"Toast; %@ is the layout name")
                            : NSLocalizedString(@"Unfavorited %@.", @"Toast; %@ is the layout name")
              name:ToNSString(info.display_name)
             style:XeniaIOSStatusToastStyleInfo];
  }
}

- (void)resetToOfficialPreset {
  EnsureOfficialIOSTouchLayoutPresets();
  IOSTouchRuntimeModel* runtime_model = [self runtimeModel];
  const std::string local_id =
      OfficialResetLayoutIDForRuntimeLayout(runtime_model ? &runtime_model->layout() : nullptr);
  const IOSTouchLayoutModel layout = MakeOfficialIOSTouchLayoutModelForLocalID(local_id);
  [self chooseLayout:layout
             localID:local_id
              status:NSLocalizedString(@"Restored %@.", @"Toast; %@ is the layout name")
                name:layout.display_name];
}

- (BOOL)handleExternalFileURL:(NSURL*)url {
  if (!url.isFileURL) {
    return NO;
  }
  NSString* lower_name = url.lastPathComponent.lowercaseString;
  static NSArray<NSString*>* const game_extensions =
      @[ @".iso", @".xex", @".zar", @".god", @".xbe", @".xbox", @".xcp", @".001" ];
  for (NSString* ext in game_extensions) {
    if ([lower_name hasSuffix:ext]) {
      return NO;
    }
  }

  const BOOL access_granted = [url startAccessingSecurityScopedResource];
  NSNumber* file_size = nil;
  [url getResourceValue:&file_size forKey:NSURLFileSizeKey error:nil];
  NSData* bytes = file_size.unsignedLongLongValue > kXeniaIOSTouchLayoutMaxBytes
                      ? nil
                      : [NSData dataWithContentsOfURL:url];
  if (access_granted) {
    [url stopAccessingSecurityScopedResource];
  }
  auto layout = std::make_unique<IOSTouchLayoutModel>();
  if (bytes.length > kXeniaIOSTouchLayoutMaxBytes || !ParseLayout(bytes, layout.get())) {
    return NO;
  }

  XELOGD("iOS: Touch layout sniff matched; stashing install");
  _pendingInstall = std::move(layout);
  [_pendingInstallSuggestedName release];
  _pendingInstallSuggestedName = [SuggestedLayoutName(url.lastPathComponent) copy];
  [self presentPendingInstallIfReady];
  return YES;
}

- (void)presentPendingInstallIfReady {
  if (!_pendingInstall || ![_host touchLayoutCoordinatorCanPresentPendingInstall]) {
    return;
  }

  const std::unique_ptr<IOSTouchLayoutModel> layout = std::move(_pendingInstall);
  NSString* name = [_pendingInstallSuggestedName autorelease];
  _pendingInstallSuggestedName = nil;
  NSString* shown_name =
      name.length
          ? name
          : NSLocalizedString(
                @"this layout",
                @"Placeholder for a layout whose name is unknown, used in the install prompt");
  XELOGD("iOS: Presenting touch layout install confirm for {}", shown_name.UTF8String);
  [self offerLayout:*layout
      suggestedName:name
            message:[NSString
                        stringWithFormat:NSLocalizedString(@"Install \"%@\" into your XeniOS "
                                                           @"touch layout library?",
                                                           @"Alert message; %@ is the layout name"),
                                         shown_name]];
}

- (BOOL)handleExternalSchemeURL:(NSURL*)url {
  if (![url.scheme.lowercaseString isEqualToString:@"xenios"] ||
      ![url.host.lowercaseString isEqualToString:@"touchlayout"]) {
    return NO;
  }
  if (NSString* problem = [self openInstallLink:url]) {
    [self showAlert:problem];
  }
  return YES;
}

// Returns what is wrong with the link.
- (NSString*)openInstallLink:(NSURL*)url {
  if (url.absoluteString.length > kXeniaIOSTouchLayoutURLMaxLength) {
    return NSLocalizedString(@"This install link is too long to be safe and was rejected.",
                             @"Alert message: install link is too long");
  }

  NSURLComponents* components = [NSURLComponents componentsWithURL:url resolvingAgainstBaseURL:NO];
  NSString* source_param = nil;
  NSString* file_param = nil;
  for (NSURLQueryItem* item in components.queryItems) {
    if ([item.name isEqualToString:@"source"]) {
      source_param = item.value;
    } else if ([item.name isEqualToString:@"file"]) {
      file_param = item.value;
    }
  }

  if (file_param.length) {
    NSData* decoded = [[[NSData alloc]
        initWithBase64EncodedString:file_param
                            options:NSDataBase64DecodingIgnoreUnknownCharacters] autorelease];
    if (!decoded.length) {
      return NSLocalizedString(@"This install link's payload could not be decoded.",
                               @"Alert message: install link payload "
                               @"cannot be decoded");
    }
    if (decoded.length > kXeniaIOSTouchLayoutMaxBytes) {
      return NSLocalizedString(@"The embedded layout is larger than 64 KB and was rejected.",
                               @"Alert message: embedded layout is too "
                               @"large");
    }
    return [self offerBytes:decoded
              suggestedName:@"shared_layout"
                    message:NSLocalizedString(@"Install the touch layout from this link?",
                                              @"Alert message: install a layout from a link")];
  }

  if (!source_param.length) {
    return NSLocalizedString(@"This link is missing a 'source' URL or 'file' payload.",
                             @"Alert message: install link has no "
                             @"source or file");
  }
  NSURL* source_url = [NSURL URLWithString:source_param];
  if (![source_url.scheme.lowercaseString isEqualToString:@"https"] || !source_url.host.length) {
    return NSLocalizedString(@"Layout downloads must use a valid https:// URL.",
                             @"Alert message: layout downloads need "
                             @"an https URL");
  }
  if (source_param.length > kXeniaIOSTouchLayoutURLMaxLength) {
    return NSLocalizedString(@"The download URL is too long to be safe and was rejected.",
                             @"Alert message: download URL is too long");
  }
  if (!xe_ios_online_features_enabled()) {
    return xe_ios_online_features_off_message();
  }

  UIAlertController* confirm = XEAlert(
      NSLocalizedString(@"Touch Layout", @"Alert title for touch layout install problems"),
      [NSString stringWithFormat:NSLocalizedString(
                                     @"Download a touch layout from %@?",
                                     @"Alert message; %@ is the host name of the download source"),
                                 source_url.host]);
  XEAddCancelButton(confirm);
  __unsafe_unretained XeniaIOSTouchLayoutUICoordinator* unsafe_self = self;
  XEAddAlertButton(confirm, NSLocalizedString(@"Download", @"Alert button: start the download"),
                   UIAlertActionStyleDefault, ^{
                     [unsafe_self downloadLayoutFromURL:source_url];
                   });
  [[_host touchLayoutCoordinatorTopPresenter] presentViewController:confirm
                                                           animated:YES
                                                         completion:nil];
  return nil;
}

- (void)downloadLayoutFromURL:(NSURL*)source_url {
  if (!xe_ios_online_features_enabled()) {
    [self showAlert:xe_ios_online_features_off_message()];
    return;
  }

  [self showStatus:NSLocalizedString(@"Downloading touch layout from %@...",
                                     @"Toast; %@ is the host name of the download source")
              name:source_url.host
             style:XeniaIOSStatusToastStyleInfo];

  NSMutableURLRequest* request =
      [NSMutableURLRequest requestWithURL:source_url
                              cachePolicy:NSURLRequestReloadIgnoringLocalCacheData
                          timeoutInterval:20.0];
  [request setValue:@"text/plain, application/toml, */*;q=0.1" forHTTPHeaderField:@"Accept"];

  __unsafe_unretained XeniaIOSTouchLayoutUICoordinator* unsafe_self = self;
  [[[NSURLSession sharedSession]
      downloadTaskWithRequest:request
            completionHandler:^(NSURL* location, NSURLResponse* response, NSError* error) {
              // The file is gone once this returns.
              NSData* bytes = nil;
              NSString* problem = ReadDownloadedLayout(location, response, error, &bytes);
              dispatch_async(dispatch_get_main_queue(), ^{
                [unsafe_self finishDownloadFromURL:source_url bytes:bytes problem:problem];
              });
            }] resume];
}

- (void)finishDownloadFromURL:(NSURL*)source_url bytes:(NSData*)bytes problem:(NSString*)problem {
  if (problem) {
    [self showStatus:problem style:XeniaIOSStatusToastStyleError];
  } else {
    NSString* name = SuggestedLayoutName(source_url.lastPathComponent);
    problem =
        [self offerBytes:bytes
            suggestedName:name.length ? name : @"downloaded_layout"
                  message:[NSString
                              stringWithFormat:
                                  NSLocalizedString(
                                      @"Install the touch layout from %@?",
                                      @"Alert message; %@ is the host name of the download source"),
                                  source_url.host]];
  }
  if (problem) {
    [self showAlert:problem];
  }
}

// Returns why the bytes are no layout.
- (NSString*)offerBytes:(NSData*)bytes
          suggestedName:(NSString*)suggested_name
                message:(NSString*)message {
  IOSTouchLayoutModel layout;
  NSString* problem = nil;
  if (ParseLayout(bytes, &layout, &problem)) {
    [self offerLayout:layout suggestedName:suggested_name message:message];
  }
  return problem;
}

- (void)offerLayout:(IOSTouchLayoutModel)layout
      suggestedName:(NSString*)suggested_name
            message:(NSString*)message {
  NSString* base_name = !layout.display_name.empty() ? ToNSString(layout.display_name)
                        : suggested_name.length      ? suggested_name
                                                     : @"Imported Layout";
  UIAlertController* alert = XEAlert(
      NSLocalizedString(@"Install Touch Layout", @"Alert title: install a touch layout"), message);
  __unsafe_unretained XeniaIOSTouchLayoutUICoordinator* unsafe_self = self;
  XEAddCancelButton(alert, ^{
    [unsafe_self->_host touchLayoutCoordinatorEvaluateAutomaticStikDebugJITHandoffIfNeeded];
  });
  XEAddAlertButton(
      alert, NSLocalizedString(@"Install", @"Alert button: install"), UIAlertActionStyleDefault, ^{
        if (NSString* problem = [unsafe_self addLayout:layout baseName:base_name]) {
          [unsafe_self showAlert:problem];
        }
        [unsafe_self->_host touchLayoutCoordinatorEvaluateAutomaticStikDebugJITHandoffIfNeeded];
      });
  dispatch_async(dispatch_get_main_queue(), ^{
    [[unsafe_self->_host touchLayoutCoordinatorTopPresenter] presentViewController:alert
                                                                          animated:YES
                                                                        completion:nil];
  });
}

@end
