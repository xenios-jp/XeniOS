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
@class XeniaLiveFriend;
@class XeniaLiveInvite;

@interface XeniaIOSInGameMenuOverlay : UIView

@property(nonatomic, copy) void (^resumeHandler)(void);
@property(nonatomic, copy) void (^editControlsHandler)(void);
@property(nonatomic, copy) void (^achievementsHandler)(void);
@property(nonatomic, copy) void (^settingsHandler)(void);
@property(nonatomic, copy) void (^liveLogHandler)(void);
// Leaves the game for the library.
@property(nonatomic, copy) void (^exitHandler)(void);
// Leaves a game the dashboard started for the dashboard (see exitsToDashboard).
@property(nonatomic, copy) void (^exitToDashboardHandler)(void);
@property(nonatomic, copy) void (^graphicsHandler)(void);
// The Display page's rows, built by the game's view controller. The page opens from the Display
// tile; displayHandler runs first, so the rows show what is set now.
@property(nonatomic, copy) NSArray<XeniaIOSDisplayRow*>* displayRows;
@property(nonatomic, copy) void (^displayHandler)(void);
@property(nonatomic, readonly) BOOL displayPageVisible;
- (void)showDisplayPage;
- (void)hideDisplayPage;
// A controller's input while the Display page is open.
- (void)handleDisplayPageInput:(XeniaIOSDisplayPageInput)input;
// A page in the menu has the controller: the Display page, or the Online panel the controller
// went into. Its input goes to handleControllerPageInput:; B in the panel goes back a page, then
// closes it.
@property(nonatomic, readonly) BOOL controllerPageActive;
- (void)handleControllerPageInput:(XeniaIOSDisplayPageInput)input;
// The row at the top for the game's Picture setting: what is chosen and one plain line of what
// it gives and costs. No title hides it. The page opens with the rows of pictureHandler, which
// sets displayRows while picturePageVisible.
- (void)setPictureTitle:(NSString*)title subtitle:(NSString*)subtitle;
@property(nonatomic, copy) void (^pictureHandler)(void);
@property(nonatomic, readonly) BOOL picturePageVisible;
- (void)showPicturePage;
@property(nonatomic, copy) void (^pauseEmulatorHandler)(void);
// Game invites and friend requests waiting; shown beside "Friends".
@property(nonatomic) NSInteger friendsAttentionCount;
// The Online panel's Join on a game invite, and Join Game on a friend's card.
@property(nonatomic, copy) void (^onlineAcceptInviteHandler)(XeniaLiveInvite* invite);
@property(nonatomic, copy) void (^onlineJoinFriendHandler)(XeniaLiveFriend* peer);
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
- (void)hideOnlinePanel;

@end

#endif  // __OBJC__

#endif  // XENIA_UI_IOS_APP_IOS_IN_GAME_MENU_OVERLAY_H_
