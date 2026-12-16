/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_THEME_CONTROLS_H_
#define XENIA_UI_IOS_THEME_CONTROLS_H_

#import <UIKit/UIKit.h>

// UILabel that adds an inset around its text. Useful for pill / chip styling.
@interface XeniaPaddedLabel : UILabel
@property(nonatomic) UIEdgeInsets padding;
@end

// A profile's avatar: its gamer picture if one was set with xe_set_profile_picture, else a
// round avatar with its initials (accent when signed in, gray otherwise).
UIImage* xe_profile_avatar_image(NSString* gamertag, BOOL signed_in, CGFloat diameter);
// Remembers a local profile's gamer picture (PNG) for its avatar; nil or empty forgets it.
void xe_set_profile_picture(NSString* gamertag, NSData* png);
BOOL xe_profile_has_picture(NSString* gamertag);

// Dynamic-type aware font helpers.
// A system text style. On a Mac it is the Mac's own size (Body 13 pt), as in System Settings,
// except Footnote, XeniOS's text under a row, which takes the Mac's description size (11 pt,
// Subheadline) rather than its 10 pt Footnote. iPhone and iPad get the system font unchanged.
UIFont* xe_text_style_font(UIFontTextStyle text_style);
// Text given at its iOS size (Body 17, Footnote 13, ...). On iPhone and iPad the system font at
// that size, scaled with Dynamic Type for |text_style|. On a Mac the same step of the Mac's type
// scale (xe_text_style_font's size times |point_size| over the style's iOS size: Body 17 is 13,
// LargeTitle 34 is 26), so every screen reads at the Mac's sizes. Screens never call
// systemFontOfSize: themselves. xe_form_font is the same function under its older name.
UIFont* xe_scaled_system_font(UIFontTextStyle text_style, CGFloat point_size, UIFontWeight weight);
UIFont* xe_form_font(UIFontTextStyle text_style, CGFloat point_size, UIFontWeight weight);
UIFont* xe_scaled_monospaced_font(UIFontTextStyle text_style, CGFloat point_size,
                                  UIFontWeight weight);
// A fixed iOS point size with no text style of its own (what systemFontOfSize: gave): the system
// font at exactly that size on iPhone and iPad; on a Mac the Mac's size for the text style that
// size is on iOS (11 Caption2, 12 Caption1, 13 Footnote, 15 Subheadline, 17 Body, 20+ Title3).
UIFont* xe_system_font(CGFloat point_size, UIFontWeight weight);
void xe_apply_label_font(UILabel* label, UIFontTextStyle text_style, CGFloat point_size,
                         UIFontWeight weight);
// xe_apply_label_font with xe_form_font: a page's label at the Mac's size on a Mac.
void xe_apply_form_label_font(UILabel* label, UIFontTextStyle text_style, CGFloat point_size,
                              UIFontWeight weight);
void xe_apply_monospaced_label_font(UILabel* label, UIFontTextStyle text_style, CGFloat point_size,
                                    UIFontWeight weight);
void xe_apply_button_title_font(UIButton* button, UIFontTextStyle text_style, CGFloat point_size,
                                UIFontWeight weight);
void xe_apply_text_view_font(UITextView* text_view, UIFontTextStyle text_style, CGFloat point_size,
                             UIFontWeight weight, BOOL monospaced);

// Every button is made here. On iPhone and iPad a button keeps XeniOS's own look (white and
// glass capsules, round glass controls). On a Mac it is the Mac's own control: UIKit draws it as
// an AppKit push button (a pop-up or pull-down with a menu), at the regular control size, so the
// configuration's fill, capsule corners and glass don't show. Give a Mac screen's buttons their
// size from their content, not 44-pt constraints. A UIButtonTypeCustom button (a hit area, a
// drawn control) keeps its own look on a Mac too.
UIButton* xe_make_button(UIButtonConfiguration* configuration, UIAction* primary_action);
UIButton* xe_make_button_of_type(UIButtonType type);
// For UIButton subclasses made with -initWithFrame:.
void xe_keep_button_design(UIButton* button);
// The iPad look on a Mac as well, with the Mac's hover lift: for surfaces that draw their own
// controls over a game or art (the Library header and hero, touch controls, in-game overlays).
UIButton* xe_make_custom_button(UIButtonConfiguration* configuration, UIAction* primary_action);
UIButton* xe_make_custom_button_of_type(UIButtonType type);
void xe_keep_custom_button_design(UIButton* button);

// A Mac's push button. Default is drawn in the accent colour (Return presses the sheet's default
// button through XESetFormCommit); Cancel and Destructive set the button's role. On iPhone and
// iPad it is a plain system button: Mac screens only.
typedef NS_ENUM(NSInteger, XEMacButtonRole) {
  XEMacButtonRoleNormal,
  XEMacButtonRoleDefault,
  XEMacButtonRoleCancel,
  XEMacButtonRoleDestructive,
};
UIButton* xe_mac_push_button(NSString* title, XEMacButtonRole role, UIAction* action);
// A pull-down (a command menu: a title or symbol and a chevron) and a pop-up (a choice: shows
// the selected item of |menu|, whose actions carry their state). Mac screens only.
UIButton* xe_mac_pull_down(NSString* title, UIImage* image, UIMenu* menu);
UIButton* xe_mac_pop_up(UIMenu* menu);
// Under a Mac's pointer a button or tile grows a little, as an iPad's pointer lifts it. Buttons
// from the factory above have it already. Nothing on iPhone and iPad, where UIKit's own pointer
// effects apply.
void xe_add_hover_lift(UIView* view);

// Every switch is made here: the sliding switch everywhere. In the Mac idiom UIKit's default is
// a checkbox, which reads as a list option rather than a setting at the end of a row.
UISwitch* xe_make_switch(void);

// Every plain table row is styled here: rows with UIKit's own text (legacy textLabel and
// detailTextLabel cells, and list content configurations). In the Mac idiom UIKit draws the
// primary text in an untagged 12 pt font in 24 pt rows; there it takes the Mac's Body (13 pt, as
// in System Settings), the secondary text its own style at the Mac's size (xe_text_style_font),
// and rows a form's height. iPhone and iPad keep UIKit's rows unchanged.
// A legacy-label cell: call once, right after creating it. Fonts the page sets later win.
void xe_style_table_cell(UITableViewCell* cell);
// A list content configuration: wrap the factory call, then customise. Returns |content|.
UIListContentConfiguration* xe_style_list_content(UIListContentConfiguration* content);
// The same text for a Mac source list (the Settings sidebar): its rows keep the sidebar's own
// insets and height rather than a form row's (ios_mac_form.h).
UIListContentConfiguration* xe_style_sidebar_list_content(UIListContentConfiguration* content);
// A section footer's text (titleForFooterInSection:) at the Mac's description size (11 pt, as in
// System Settings; xe_text_style_font). In the Mac idiom UIKit draws it in its 10 pt footnote, and
// it measures the footer before willDisplayFooterView:, so a font set there is cut to the old
// height; the font has to be in the view the table measures.
// For tableView:viewForFooterInSection: (XESheetTableViewController asks it for every page):
// a footer view showing |text| on a Mac; nil on iPhone and iPad, and for no text, which keeps
// UIKit's own footer.
UIView* xe_table_footer_view(UITableView* table_view, NSString* text);

// Reusable controls.
XeniaPaddedLabel* xe_make_tag_pill(NSString* text, UIColor* text_color);
// The round glass ✕ for a sheet that draws its own header; hidden on a Mac, whose sheets close
// with Done (XESetSheetClose), Esc or Command-W.
UIButton* xe_make_ios_sheet_close_button(id target, SEL action);

#endif  // XENIA_UI_IOS_THEME_CONTROLS_H_
