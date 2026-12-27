/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_APP_IOS_IN_GAME_MENU_OVERLAY_H_
#define XENIA_UI_IOS_APP_IOS_IN_GAME_MENU_OVERLAY_H_

#ifdef __OBJC__

#import <UIKit/UIKit.h>

#import "xenia/ui/ios/app/ios_display_page.h"

typedef NS_ENUM(NSInteger, XeniaIOSInGameMenuAction) {
  XeniaIOSInGameMenuActionNone = -1,
  XeniaIOSInGameMenuActionResume = 0,
  XeniaIOSInGameMenuActionEditControls,
  XeniaIOSInGameMenuActionAchievements,
  XeniaIOSInGameMenuActionDisplay = 4,
  XeniaIOSInGameMenuActionSettings,
  XeniaIOSInGameMenuActionLiveLog,
  XeniaIOSInGameMenuActionExit,
  XeniaIOSInGameMenuActionGraphics = 8,
  XeniaIOSInGameMenuActionPauseEmulator,
  XeniaIOSInGameMenuActionFriends,
  // The voice chat Microphone choice, as a menu.
  XeniaIOSInGameMenuActionMicrophone,
  // Not a button: a controller going right from the menu into the Online panel beside it.
  XeniaIOSInGameMenuActionOnlinePanel,
  // The game's Picture setting: the row at the top, which opens its page.
  XeniaIOSInGameMenuActionPicture,
};

@class XeniaIOSDisplayRow;
@class XeniaViewController;

@interface XeniaIOSInGameMenuOverlay : UIView

// The main screen, which acts on the buttons; not retained.
- (instancetype)initWithHost:(XeniaViewController*)host;
// The rows of the Display page, or of the Picture page while picturePageVisible. The main
// screen's refreshInGameDisplayMenu sets them as a page opens and at each change.
- (void)setDisplayRows:(NSArray<XeniaIOSDisplayRow*>*)rows;
// A page in the menu has the controller: the Display page, or the Online panel the controller
// went into. Its input goes to handleControllerPageInput:; B in the panel goes back a page, then
// closes it.
@property(nonatomic, readonly) BOOL controllerPageActive;
- (void)handleControllerPageInput:(XeniaIOSDisplayPageInput)input;
// The row at the top for the game's Picture setting: what is chosen and one plain line of what
// it gives and costs. No title hides it.
- (void)setPictureTitle:(NSString*)title subtitle:(NSString*)subtitle;
@property(nonatomic, readonly) BOOL picturePageVisible;
- (void)showPicturePage;
// Game invites and friend requests waiting; shown beside "Friends".
@property(nonatomic) NSInteger friendsAttentionCount;
// Whether the user paused the game from the menu: the pause button then offers to resume.
@property(nonatomic, assign) BOOL emulatorPaused;
// A game the Xbox 360 Dashboard started: its Quit tile asks where to go, the dashboard or the
// library.
@property(nonatomic) BOOL exitsToDashboard;
// The header: the running game's name, its cover (from the title ID) and how long it has run.
@property(nonatomic, copy) NSString* gameTitle;
@property(nonatomic) uint32_t titleID;
@property(nonatomic, retain) NSDate* sessionStartDate;

- (BOOL)isOverlayVisible;
- (BOOL)isActionEnabled:(XeniaIOSInGameMenuAction)action;
// The shown buttons as @{@"action": action, @"frame": CGRect in this view}, for a controller to
// move between by where they are, whatever the layout.
- (NSArray<NSDictionary*>*)focusItems;
- (void)performAction:(XeniaIOSInGameMenuAction)action;
// performAction: for a controller's A: Friends also takes the controller into the Online panel.
- (void)performControllerAction:(XeniaIOSInGameMenuAction)action;
- (void)setControllerNavigationEnabled:(BOOL)enabled
                         focusedAction:(XeniaIOSInGameMenuAction)focusedAction;
- (void)setOverlayVisible:(BOOL)visible
                 animated:(BOOL)animated
               completion:(void (^)(BOOL finished))completion;

// The Online panel beside the menu (or dropped down under the Online pill when there's no room
// beside it): opened and closed by the pill.
- (void)toggleOnlinePanel;

@end

#endif  // __OBJC__

#endif  // XENIA_UI_IOS_APP_IOS_IN_GAME_MENU_OVERLAY_H_
