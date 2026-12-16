/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_LAUNCHER_IOS_LIBRARY_INSPECTOR_VIEW_H_
#define XENIA_UI_IOS_LAUNCHER_IOS_LIBRARY_INSPECTOR_VIEW_H_

#ifdef __OBJC__

#import <UIKit/UIKit.h>

// The tabs of a Mac Library's game panel, in their order.
typedef NS_ENUM(NSInteger, XeniaLibraryInspectorTab) {
  XeniaLibraryInspectorTabPatches = 0,
  XeniaLibraryInspectorTabSettings,
  XeniaLibraryInspectorTabContent,
  XeniaLibraryInspectorTabOnline,
  XeniaLibraryInspectorTabCount,
};

// A Mac Library's panel for the selected game, beside the grid: the game's art fading into frosted
// glass, its cover, name and status, Play and ⋯, then four tabs over |contentView|, where the
// Library puts the tab's page (a child view controller of the window's root). Mac only.
@interface XeniaLibraryInspectorView : UIView
@property(nonatomic, readonly) UIView* contentView;
@property(nonatomic, readonly) UIButton* playButton;
@property(nonatomic, readonly) UIButton* moreButton;
@property(nonatomic, assign) XeniaLibraryInspectorTab selectedTab;
// Nothing to show (an empty library): the bare glass, with no cover, name, Play or tabs.
@property(nonatomic, assign) BOOL showsNothing;
// The user picked a tab (not called for selectedTab set in code).
@property(nonatomic, copy) void (^tabChangedHandler)(XeniaLibraryInspectorTab tab);
// The name, the line under it, and the status capsule (hidden when |status| is nil). Without
// tabs (the Dashboard) the panel is its name and Play only.
- (void)showTitle:(NSString*)title
           detail:(NSString*)detail
           status:(NSString*)status
      statusColor:(UIColor*)statusColor
             tabs:(BOOL)tabs;
// The wide art across the top (or a blur of the cover), cross-fading from the last one.
- (void)setArt:(UIImage*)art;
- (void)setCover:(UIImage*)cover;
// A game on more than one disc: a Disc pop-up beside Play, whose menu plays a chosen disc. Nil
// takes it away.
- (void)setDiscMenu:(UIMenu*)menu;
@end

#endif  // __OBJC__

#endif  // XENIA_UI_IOS_LAUNCHER_IOS_LIBRARY_INSPECTOR_VIEW_H_
