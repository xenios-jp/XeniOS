/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_LAUNCHER_IOS_DOCUMENT_IMPORT_COORDINATOR_H_
#define XENIA_UI_IOS_LAUNCHER_IOS_DOCUMENT_IMPORT_COORDINATOR_H_

#ifdef __OBJC__

#import <UIKit/UIKit.h>

@class XeniaViewController;

@interface XeniaIOSDocumentImportCoordinator : NSObject <UIDocumentPickerDelegate>

- (instancetype)initWithHost:(XeniaViewController*)host;
- (void)presentGameImportPicker;
- (void)presentExternalLibraryFolderPicker;
// Games, folders of games and saves, picked or dropped on a Mac's window: nothing is copied but
// saves.
- (void)addGamesAtURLs:(NSArray<NSURL*>*)urls;
// A file opened from Files or AirDrop (scene:openURLContexts:). Takes the
// security scope, offers Import (copy, or an instant rename for an Inbox copy)
// or Link Folder, and deletes the Documents/Inbox copy afterwards.
- (void)handleOpenedDocumentURL:(NSURL*)url openInPlace:(BOOL)openInPlace;
- (void)presentTouchLayoutImportPickerFromViewController:(UIViewController*)presenter;

@end

#endif  // __OBJC__

#endif  // XENIA_UI_IOS_LAUNCHER_IOS_DOCUMENT_IMPORT_COORDINATOR_H_
