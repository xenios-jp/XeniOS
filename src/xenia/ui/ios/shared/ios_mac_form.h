/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_MAC_FORM_H_
#define XENIA_UI_IOS_MAC_FORM_H_

#import <UIKit/UIKit.h>

// The Mac's form metrics, one set for every sheet and Settings page, after System Settings:
// grouped rows of 13-pt Body text with 11-pt secondary text (xe_text_style_font), each row's
// content 12 pt in from its group's edge and 10 pt above and below it (single-line rows 36 pt
// high), a leading symbol or picture in a fixed 22-pt slot so titles line up, 13-pt bold group
// titles on the rows' text line, 20 pt between groups, footers in 11-pt secondary text under
// the group, and a group no wider than 600 pt (a wider window centres it, as System Settings
// keeps its detail column at one width). iPhone and iPad never use any of it.
constexpr CGFloat kXEMacFormRowInset = 12.0;
constexpr CGFloat kXEMacFormRowPadding = 10.0;
constexpr CGFloat kXEMacFormRowMinHeight = 36.0;
constexpr CGFloat kXEMacFormTextSpacing = 2.0;
constexpr CGFloat kXEMacFormIconSize = 22.0;
constexpr CGFloat kXEMacFormIconTextGap = 10.0;
constexpr CGFloat kXEMacFormSectionGap = 20.0;
constexpr CGFloat kXEMacFormHeaderBottom = 6.0;
constexpr CGFloat kXEMacFormFooterTop = 6.0;
constexpr CGFloat kXEMacFormMaxWidth = 600.0;
// The page's own margin outside its groups (kXEMacContentInset in ios_view_helpers.h).
constexpr CGFloat kXEMacFormPageInset = 20.0;

// The leading edge of a row's text: past the icon slot when the row has a picture.
CGFloat XEMacFormTextInset(BOOL has_icon);

// A grouped table as a Mac form: groups centred and at most kXEMacFormMaxWidth wide, group
// titles and footers on the metrics above. Call from viewDidLayoutSubviews (cheap when nothing
// changed). XESheetTableViewController does it for every page.
void XEMacFormLayoutTable(UITableView* table);

// A legacy-label row (textLabel, detailTextLabel, imageView) that sizes and lays itself out on
// the metrics: the text wraps and the row grows with it, the picture sits in the icon slot, the
// text block is centred with the row padding above and below. xe_style_table_cell adopts every
// plain UITableViewCell it styles. Mac only.
void XEMacFormAdoptLegacyCell(UITableViewCell* cell);

// A list content configuration on the metrics (margins, icon slot, spacing). Returns |content|.
UIListContentConfiguration* XEMacFormListContent(UIListContentConfiguration* content);

// A group's title and footer views for tableView:viewForHeaderInSection: / ...FooterInSection:
// on a Mac: |text| on the metrics; nil for no text. |first| drops the gap above the first group.
UIView* XEMacFormHeaderView(UITableView* table, NSString* text, BOOL first);
UIView* XEMacFormFooterView(UITableView* table, NSString* text, UIColor* color);
// Descriptive text above or below a group (a form's note, a footer): 11-pt |color| (nil:
// secondary) on the rows' text line, |top| and |bottom| points around it.
UIView* XEMacFormTextView(UITableView* table, NSString* text, UIColor* color, CGFloat top,
                          CGFloat bottom);
// The height of a view from the functions above, measured now (a table's estimate-then-measure
// pass left a page that sets its header view during layout with its first rows under a title);
// UITableViewAutomaticDimension for any other view.
CGFloat XEMacFormViewHeight(UITableView* table, UIView* view);
// The height for a group without a title (the gap between groups) or without a footer.
CGFloat XEMacFormEmptyHeaderHeight(BOOL first);
CGFloat XEMacFormEmptyFooterHeight(void);

#endif  // XENIA_UI_IOS_MAC_FORM_H_
