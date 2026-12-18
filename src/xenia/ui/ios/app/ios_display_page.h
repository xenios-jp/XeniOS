/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_APP_IOS_DISPLAY_PAGE_H_
#define XENIA_UI_IOS_APP_IOS_DISPLAY_PAGE_H_

#ifdef __OBJC__

#import <UIKit/UIKit.h>

typedef NS_ENUM(NSInteger, XeniaIOSDisplayRowKind) {
  // Choices shown side by side; one tap picks one.
  XeniaIOSDisplayRowKindChoice = 0,
  // A switch; a tap on the row turns it.
  XeniaIOSDisplayRowKindSwitch,
  // A row that does one thing when tapped.
  XeniaIOSDisplayRowKindAction,
  // A small heading over the rows after it.
  XeniaIOSDisplayRowKindHeading,
};

// One row of the Display page. The game's view controller builds them; the page shows them.
@interface XeniaIOSDisplayRow : NSObject
+ (instancetype)choiceWithTitle:(NSString*)title
                         symbol:(NSString*)symbol
                        options:(NSArray<NSString*>*)options
                       selected:(NSInteger)selected
                        handler:(void (^)(NSInteger index))handler;
+ (instancetype)switchWithTitle:(NSString*)title
                         symbol:(NSString*)symbol
                       subtitle:(NSString*)subtitle
                             on:(BOOL)on
                        enabled:(BOOL)enabled
                        handler:(void (^)(BOOL on))handler;
+ (instancetype)actionWithTitle:(NSString*)title
                         symbol:(NSString*)symbol
                        enabled:(BOOL)enabled
                        handler:(void (^)(void))handler;
+ (instancetype)headingWithTitle:(NSString*)title;
@property(nonatomic, readonly) XeniaIOSDisplayRowKind kind;
// A line of small print under the title.
@property(nonatomic, copy) NSString* subtitle;
@end

// What a controller does on the page.
typedef NS_ENUM(NSInteger, XeniaIOSDisplayPageInput) {
  XeniaIOSDisplayPageInputUp = 0,
  XeniaIOSDisplayPageInputDown,
  XeniaIOSDisplayPageInputLeft,
  XeniaIOSDisplayPageInputRight,
  XeniaIOSDisplayPageInputAccept,
  XeniaIOSDisplayPageInputBack,
};

// The in-game menu's Display page: a Back button, then the rows in a scroll view. Every row
// takes one tap, a controller and VoiceOver; nothing needs a touch and hold.
@interface XeniaIOSDisplayPage : UIView
@property(nonatomic, copy) void (^backHandler)(void);
// Display, or Picture.
@property(nonatomic, copy) NSString* pageTitle;
// Setting the rows rebuilds the page, keeping the scroll position and the controller's row.
@property(nonatomic, copy) NSArray<XeniaIOSDisplayRow*>* rows;
// Shows the controller's row while a controller is the way the menu is used.
@property(nonatomic) BOOL controllerFocusShown;
// Room under the rows for the home indicator, where the page is the bottom edge of a sheet.
@property(nonatomic) CGFloat bottomInset;
- (void)handleInput:(XeniaIOSDisplayPageInput)input;
- (void)focusFirstRow;
@end

#endif  // __OBJC__

#endif  // XENIA_UI_IOS_APP_IOS_DISPLAY_PAGE_H_
