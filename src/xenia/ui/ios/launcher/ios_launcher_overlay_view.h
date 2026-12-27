/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_LAUNCHER_OVERLAY_VIEW_H_
#define XENIA_UI_IOS_LAUNCHER_OVERLAY_VIEW_H_

#ifdef __OBJC__

#import <UIKit/UIKit.h>

@class XeniaViewController;

// Lightweight snapshot the root controller builds from its IOSDiscoveredGame
// vector. The launcher view never imports files or launches games directly.
// A controller's focus in the Library, other than a game.
typedef NS_ENUM(NSInteger, XeniaIOSLauncherFocusTarget) {
  XeniaIOSLauncherFocusTargetNone = 0,
  XeniaIOSLauncherFocusTargetSearch,
  XeniaIOSLauncherFocusTargetSort,
  XeniaIOSLauncherFocusTargetOnline,
  XeniaIOSLauncherFocusTargetImport,
  XeniaIOSLauncherFocusTargetSettings,
  XeniaIOSLauncherFocusTargetProfile,
  XeniaIOSLauncherFocusTargetHeroPlay,
  XeniaIOSLauncherFocusTargetHeroMore,
  XeniaIOSLauncherFocusTargetLibrary,
};

// One Dashboard tile: an installed system software version with a dashboard.
@interface XeniaIOSDashboardTile : NSObject
// Its dash.xex, which the tile starts.
@property(nonatomic, copy) NSString* dashboardPath;
// Like "2.0.17559.0", drawn on the tile's art. Nil when it can't be read.
@property(nonatomic, copy) NSString* version;
// The build in the version, which picks the art's colours. 0 when it can't be read.
@property(nonatomic, assign) uint32_t build;
@end
// The game menu's Play and Game Page items (libraryTileMenuForIndex:), which a Mac's banner has as
// buttons of their own.
extern UIActionIdentifier const XeniaLibraryTileMenuPlayIdentifier;
extern UIActionIdentifier const XeniaLibraryTileMenuGamePageIdentifier;

@interface XeniaIOSLauncherGameSnapshot : NSObject
@property(nonatomic, copy) NSString* title;
@property(nonatomic, copy) NSString* contentTypeName;
@property(nonatomic, copy) NSString* compatStatus;
@property(nonatomic, assign) BOOL hasCompatInfo;
@property(nonatomic, copy) NSString* compatPerf;
@property(nonatomic, copy) NSString* compatNotes;
@property(nonatomic, assign) uint32_t titleId;
@property(nonatomic, assign) BOOL supportsCompatibility;
@property(nonatomic, assign) BOOL supportsManageContent;
@property(nonatomic, assign) BOOL supportsDiscSelection;
@property(nonatomic, assign) BOOL supportsPatches;
@property(nonatomic, assign) BOOL supportsZarConversion;
@property(nonatomic, assign) BOOL supportsRemoteArt;
@property(nonatomic, assign) NSUInteger discCount;
// Every copy of the game is on a linked network folder.
@property(nonatomic, assign) BOOL onNetworkFolder;
@property(nonatomic, strong) NSData* iconData;
// Filled in by the launcher view: the decoded `iconData`, decoded once off the
// main thread and carried across refreshes. The root controller leaves it nil.
@property(nonatomic, strong) UIImage* decodedIcon;
// When the game was last started from XeniOS (XeniaIOSLastPlayedDate), or nil.
@property(nonatomic, copy) NSDate* lastPlayed;
@end

// When a game was last started, kept per title id in the user defaults. The
// most recent one leads the library as Continue Playing.
void XeniaIOSRecordGamePlayed(uint32_t title_id);
NSDate* XeniaIOSLastPlayedDate(uint32_t title_id);

// Replaces the launcher overlay previously constructed inline in
// XeniaViewController. Owns the nav bar, JIT status card,
// game collection view, and the (detached) status label. Tells the root
// controller what was tapped and gets its data as snapshots.
@interface XeniaIOSLauncherOverlayView : UIView

// The root controller, which acts on every tap; not retained.
@property(nonatomic, assign) XeniaViewController* host;
// The pull-down menu behind +: ways to add games, and converting the library to ZAR.
@property(nonatomic, retain) UIMenu* addMenu;
// Whether the header sits over the hero art (the status bar's text is light there).
@property(nonatomic, readonly) BOOL headerOverArt;

#pragma mark - Data ingestion

- (void)setGames:(NSArray<XeniaIOSLauncherGameSnapshot*>*)games;
- (void)setJITAcquired:(BOOL)acquired;
// The installed dashboards, the one games use first. None shows one tile that
// sets the dashboard up.
- (void)setDashboardTiles:(NSArray<XeniaIOSDashboardTile*>*)tiles;
- (void)setJITStatusText:(NSString*)text;
// Whether the JIT card's button turns JIT on here (built-in JIT) or by switching to StikDebug.
- (void)setJITTurnsOnInApp:(BOOL)inApp;
- (void)setMemoryEntitlementEnabled:(BOOL)enabled;
- (void)setMemoryEntitlementStatusText:(NSString*)text;
// The ZAR suggestion's line, as "Save 18 GB" and what it takes; nil hides it.
- (void)setZarSuggestionTitle:(NSString*)title detail:(NSString*)detail;
// The focus index counts the grid's items, the Dashboard tiles included; the
// game handlers above get indexes into the games.
- (void)setFocusedGameIndex:(NSInteger)index scroll:(BOOL)scroll;
- (NSInteger)focusedGameIndex;
- (void)reloadGames;
// Search and sort decide which games the grid shows and in what order, so the
// grid's items map to game indexes through these. -1 when there is none (a
// Dashboard tile, past the end, or a game the search hides).
- (NSInteger)libraryItemCount;
- (BOOL)isDashboardItem:(NSInteger)item;
// The dashboard a Dashboard tile starts; nil for the tile that sets it up, and
// for a game's item.
- (NSString*)dashboardPathForItem:(NSInteger)item;
- (NSInteger)gameIndexForItem:(NSInteger)item;
- (NSInteger)itemForGameIndex:(NSInteger)gameIndex;
@property(nonatomic, assign, getter=isActionsEnabled) BOOL actionsEnabled;

#pragma mark - Focus visual (called by root when controller nav state changes)

// What a controller's focus is on: one of the Library's buttons, or the games.
- (void)setControllerNavigationEnabled:(BOOL)enabled
                           focusTarget:(XeniaIOSLauncherFocusTarget)target;
// Presses the focused button: Search starts typing, Online and the hero's buttons act as if
// tapped. Sort's menu can't be opened from code, so it returns the same choices as an action sheet
// for the caller to present; everything else returns nil.
- (UIAlertController*)activateControllerFocusTarget:(XeniaIOSLauncherFocusTarget)target;
// Whether Continue Playing (Play and ⋯) and the Search row are on screen to be focused, and
// whether the art sits beside the games (landscape) rather than above them.
@property(nonatomic, readonly) BOOL controllerShowsHero;
@property(nonatomic, readonly) BOOL controllerShowsSearch;
@property(nonatomic, readonly) BOOL controllerSideLayout;
// Search can be used now: on a Mac, where it is a toolbar item, while the library has games.
@property(nonatomic, readonly) BOOL searchAvailable;
// The Sort By menu (the toolbar's), current choice checked; a Mac's View menu shows it.
@property(nonatomic, readonly) UIMenu* sortMenu;
// Typing in Search: B or A ends it.
@property(nonatomic, readonly) BOOL controllerSearchEditing;
- (void)endControllerSearch;
// A game's page: Play, the round buttons, ⋯ and the compatibility capsule, in order, as shown.
@property(nonatomic, readonly) NSUInteger controllerDetailButtonCount;
// Rings the button at the index, or none for NSNotFound.
- (void)setControllerDetailButtonFocus:(NSUInteger)index;
// Presses it; a button with a menu returns the menu as an action sheet to present instead.
- (UIAlertController*)activateControllerDetailButton:(NSUInteger)index;

#pragma mark - Read-only accessors for root layout/state queries

@property(nonatomic, readonly) UICollectionView* gamesCollectionView;
@property(nonatomic, readonly) BOOL isOverlayVisible;
- (NSInteger)columnCount;
- (NSInteger)pageStep;
- (void)refreshChromeForCurrentTraits;

// A Mac: the Library's title, search and buttons (Sort, Friends, Add, Settings, Profile, and
// Public Games) as |item|'s, which the window shows as its toolbar, in place of the header drawn
// over the art. Call once, with the root controller's navigation item. Nothing elsewhere.
- (void)installMacToolbarInNavigationItem:(UINavigationItem*)item;

#pragma mark - A Mac's game panel

// Beside the grid, the selected game's panel (ios_library_inspector_view.h) replaces the banner.
@property(nonatomic, readonly) BOOL inspectorShown;
@property(nonatomic, readonly) NSInteger inspectorTab;
- (void)setInspectorShown:(BOOL)shown animated:(BOOL)animated;
- (void)selectInspectorTab:(NSInteger)tab;
// Plays the panel's game (the selected one).
- (void)playInspectorGame;
// Selects the game at |gameIndex| (an index into the games given) and shows the panel.
- (void)showGameInPanelAtIndex:(NSUInteger)gameIndex;
// The signed-in profile's gamertag (nil: none), for the Mac toolbar's profile button.
- (void)setProfileGamertag:(NSString*)gamertag;

#pragma mark - Visibility

- (void)setOverlayVisible:(BOOL)visible animated:(BOOL)animated;

// A phone on its side opens a game's page in place: the art on the left turns to that game, Play
// gains touch layout and settings beside it, and the game's rows take the grid's place.
@property(nonatomic, readonly) BOOL canShowGameDetailInPlace;
@property(nonatomic, readonly) BOOL showsGameDetail;
- (void)showGameDetailForGameIndex:(NSUInteger)gameIndex
                          rowsView:(UIView*)rowsView
                          moreMenu:(UIMenu*)moreMenu;
- (void)hideGameDetailAnimated:(BOOL)animated;
// The game page's own title, buttons and rows: what fades back while a page is pushed inside
// it. Its art stays.
- (NSArray<UIView*>*)gameDetailForegroundViews;

@end

#endif  // __OBJC__

#endif  // XENIA_UI_IOS_LAUNCHER_OVERLAY_VIEW_H_
