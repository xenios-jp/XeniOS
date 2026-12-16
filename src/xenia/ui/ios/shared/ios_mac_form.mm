/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/shared/ios_mac_form.h"

#import <objc/runtime.h>

#include <cmath>

#import "xenia/ui/ios/shared/ios_host_capabilities.h"
#import "xenia/ui/ios/shared/ios_theme_controls.h"

CGFloat XEMacFormTextInset(BOOL has_icon) {
  return kXEMacFormRowInset + (has_icon ? kXEMacFormIconSize + kXEMacFormIconTextGap : 0.0);
}

void XEMacFormLayoutTable(UITableView* table) {
  if (!xe_host_is_mac() || !table || table.style == UITableViewStylePlain) {
    return;
  }
  // A Settings page runs under the sidebar: its safe area starts past it, and the margins count
  // from there.
  const UIEdgeInsets safe = table.safeAreaInsets;
  const CGFloat width = table.bounds.size.width - safe.left - safe.right;
  if (width <= 0.0) {
    return;
  }
  const CGFloat margin =
      std::floor(MAX(kXEMacFormPageInset, (width - kXEMacFormMaxWidth) * 0.5));
  NSDirectionalEdgeInsets margins = table.directionalLayoutMargins;
  if (std::fabs(margins.leading - margin) < 0.5 && std::fabs(margins.trailing - margin) < 0.5) {
    return;
  }
  margins.leading = margin;
  margins.trailing = margin;
  table.directionalLayoutMargins = margins;
}

#pragma mark - Legacy-label rows

// A plain UITableViewCell as a Mac form row. No ivars (it replaces the class of a cell that is
// already made); what it needs to know rides on associated objects.
@interface XEMacFormLegacyCell : UITableViewCell
@end

namespace {

// How the cell lays out its two labels: the detail under the title (Subtitle, or Default with
// no detail label) or beside it at the trailing edge (Value1, Value2).
char kXEMacFormDetailBesideKey;

BOOL XEMacFormDetailBeside(UITableViewCell* cell) {
  return [objc_getAssociatedObject(cell, &kXEMacFormDetailBesideKey) boolValue];
}

// The width a row's accessory takes from its text, with the gap before it.
CGFloat XEMacFormAccessoryWidth(UITableViewCell* cell) {
  if (cell.accessoryView) {
    return cell.accessoryView.frame.size.width + 8.0;
  }
  return cell.accessoryType == UITableViewCellAccessoryNone ? 0.0 : 28.0;
}

BOOL XEMacFormHasText(UILabel* label) {
  return label && (label.text.length > 0 || label.attributedText.length > 0);
}

CGFloat XEMacFormLabelHeight(UILabel* label, CGFloat width) {
  if (!XEMacFormHasText(label) || width <= 0.0) {
    return 0.0;
  }
  return std::ceil([label sizeThatFits:CGSizeMake(width, CGFLOAT_MAX)].height);
}

CGFloat XEMacFormLabelWidth(UILabel* label, CGFloat limit) {
  if (!XEMacFormHasText(label)) {
    return 0.0;
  }
  return MIN(std::ceil([label sizeThatFits:CGSizeMake(CGFLOAT_MAX, CGFLOAT_MAX)].width), limit);
}

}  // namespace

@implementation XEMacFormLegacyCell

// The row's height for a width: its text block, wrapped, with the padding above and below.
- (CGFloat)xe_formHeightForWidth:(CGFloat)width {
  const BOOL icon = self.imageView.image != nil;
  const CGFloat leading = XEMacFormTextInset(icon);
  const CGFloat text_width =
      width - XEMacFormAccessoryWidth(self) - leading - kXEMacFormRowInset;
  CGFloat text_height = 0.0;
  if (XEMacFormDetailBeside(self)) {
    const CGFloat detail_width = XEMacFormLabelWidth(self.detailTextLabel, text_width * 0.6);
    text_height = MAX(XEMacFormLabelHeight(self.textLabel, text_width - detail_width - 8.0),
                      XEMacFormLabelHeight(self.detailTextLabel, detail_width));
  } else {
    const CGFloat title = XEMacFormLabelHeight(self.textLabel, text_width);
    const CGFloat detail = XEMacFormLabelHeight(self.detailTextLabel, text_width);
    text_height = title + detail + (title > 0.0 && detail > 0.0 ? kXEMacFormTextSpacing : 0.0);
  }
  if (icon) {
    text_height = MAX(text_height, kXEMacFormIconSize);
  }
  return MAX(kXEMacFormRowMinHeight, std::ceil(text_height + 2.0 * kXEMacFormRowPadding));
}

- (CGSize)systemLayoutSizeFittingSize:(CGSize)target
        withHorizontalFittingPriority:(UILayoutPriority)horizontal
              verticalFittingPriority:(UILayoutPriority)vertical {
  CGSize size = [super systemLayoutSizeFittingSize:target
                     withHorizontalFittingPriority:horizontal
                           verticalFittingPriority:vertical];
  size.height = MAX(size.height, [self xe_formHeightForWidth:target.width]);
  return size;
}

- (void)layoutSubviews {
  [super layoutSubviews];
  const CGRect bounds = self.contentView.bounds;
  UIImageView* image_view = self.imageView;
  const BOOL icon = image_view.image != nil;
  if (icon) {
    image_view.contentMode = UIViewContentModeScaleAspectFit;
    image_view.frame =
        CGRectMake(kXEMacFormRowInset, std::round((bounds.size.height - kXEMacFormIconSize) * 0.5),
                   kXEMacFormIconSize, kXEMacFormIconSize);
  }
  const CGFloat x = XEMacFormTextInset(icon);
  const CGFloat right = bounds.size.width - kXEMacFormRowInset;
  const CGFloat width = MAX(right - x, 0.0);
  UILabel* title = self.textLabel;
  UILabel* detail = self.detailTextLabel;
  if (XEMacFormDetailBeside(self)) {
    const CGFloat detail_width = XEMacFormLabelWidth(detail, width * 0.6);
    const CGFloat detail_height = XEMacFormLabelHeight(detail, detail_width);
    const CGFloat title_width = MAX(width - detail_width - (detail_width > 0.0 ? 8.0 : 0.0), 0.0);
    const CGFloat title_height = XEMacFormLabelHeight(title, title_width);
    title.frame = CGRectMake(x, std::round((bounds.size.height - title_height) * 0.5), title_width,
                             title_height);
    detail.frame = CGRectMake(right - detail_width,
                              std::round((bounds.size.height - detail_height) * 0.5), detail_width,
                              detail_height);
  } else {
    const CGFloat title_height = XEMacFormLabelHeight(title, width);
    const CGFloat detail_height = XEMacFormLabelHeight(detail, width);
    const CGFloat spacing =
        title_height > 0.0 && detail_height > 0.0 ? kXEMacFormTextSpacing : 0.0;
    const CGFloat top =
        std::round((bounds.size.height - title_height - spacing - detail_height) * 0.5);
    title.frame = CGRectMake(x, top, width, title_height);
    if (detail) {
      detail.frame = CGRectMake(x, top + title_height + spacing, width, detail_height);
    }
  }
  if (std::fabs(self.separatorInset.left - x) >= 0.5) {
    UIEdgeInsets separator = self.separatorInset;
    separator.left = x;
    self.separatorInset = separator;
  }
}

@end

void XEMacFormAdoptLegacyCell(UITableViewCell* cell) {
  if (!xe_host_is_mac() || !cell || [cell class] != [UITableViewCell class]) {
    return;
  }
  // Which style the cell was made with: lay one line in each label out and see where the detail
  // goes. Value1 and Value2 put it beside the title.
  BOOL beside = NO;
  UILabel* detail = cell.detailTextLabel;
  if (detail) {
    NSString* title_text = [[cell.textLabel.text copy] autorelease];
    NSString* detail_text = [[detail.text copy] autorelease];
    const CGRect frame = cell.frame;
    cell.frame = CGRectMake(0.0, 0.0, 320.0, 44.0);
    cell.textLabel.text = @"X";
    detail.text = @"X";
    [cell layoutIfNeeded];
    beside = CGRectGetMinX(detail.frame) > CGRectGetMaxX(cell.textLabel.frame);
    cell.textLabel.text = title_text;
    detail.text = detail_text;
    cell.frame = frame;
  }
  objc_setAssociatedObject(cell, &kXEMacFormDetailBesideKey, @(beside),
                           OBJC_ASSOCIATION_RETAIN_NONATOMIC);
  object_setClass(cell, [XEMacFormLegacyCell class]);
  [cell setNeedsLayout];
}

UIListContentConfiguration* XEMacFormListContent(UIListContentConfiguration* content) {
  if (!xe_host_is_mac() || !content) {
    return content;
  }
  content.directionalLayoutMargins = NSDirectionalEdgeInsetsMake(
      kXEMacFormRowPadding, kXEMacFormRowInset, kXEMacFormRowPadding, kXEMacFormRowInset);
  content.imageProperties.reservedLayoutSize = CGSizeMake(kXEMacFormIconSize, kXEMacFormIconSize);
  content.imageProperties.maximumSize = CGSizeMake(kXEMacFormIconSize, kXEMacFormIconSize);
  content.imageToTextPadding = kXEMacFormIconTextGap;
  content.textToSecondaryTextVerticalPadding = kXEMacFormTextSpacing;
  return content;
}

#pragma mark - Group titles and footers

// A group's title or its descriptive text: one label on the rows' text line (the group's edge,
// which the table's layout margins give, plus kXEMacFormRowInset), wrapped to the group's width,
// |top| and |bottom| points around it. Laid out by hand: a list configuration's margins in a
// header view count from a content view UIKit already insets.
@interface XEMacFormTextHeaderView : UITableViewHeaderFooterView
@property(nonatomic, readonly) UILabel* label;
@property(nonatomic) CGFloat top;
@property(nonatomic) CGFloat bottom;
@property(nonatomic, assign) UITableView* table;
@end

@implementation XEMacFormTextHeaderView {
  UILabel* label_;
}

@synthesize top;
@synthesize bottom;
@synthesize table;

- (instancetype)initWithReuseIdentifier:(NSString*)identifier {
  if ((self = [super initWithReuseIdentifier:identifier])) {
    label_ = [[UILabel alloc] init];
    label_.numberOfLines = 0;
    [self.contentView addSubview:label_];
    self.automaticallyUpdatesContentConfiguration = NO;
  }
  return self;
}

// The table hands every header-footer view its section's title: it is this view's label's, not
// UIKit's.
- (void)updateConfigurationUsingState:(UIViewConfigurationState* __unused)state {
}

- (void)dealloc {
  [label_ release];
  [super dealloc];
}

- (UILabel*)label {
  return label_;
}

// The group's leading edge and width in the table.
- (CGRect)groupFrame {
  UITableView* owner = self.table;
  if (!owner) {
    return CGRectMake(0.0, 0.0, self.bounds.size.width, 0.0);
  }
  return owner.layoutMarginsGuide.layoutFrame;
}

- (CGFloat)textWidth {
  return MAX(CGRectGetWidth([self groupFrame]) - 2.0 * kXEMacFormRowInset, 40.0);
}

- (CGSize)systemLayoutSizeFittingSize:(CGSize)target
        withHorizontalFittingPriority:(UILayoutPriority __unused)horizontal
              verticalFittingPriority:(UILayoutPriority __unused)vertical {
  const CGFloat height =
      std::ceil([label_ sizeThatFits:CGSizeMake([self textWidth], CGFLOAT_MAX)].height);
  return CGSizeMake(target.width, self.top + height + self.bottom);
}

- (void)layoutSubviews {
  [super layoutSubviews];
  const CGRect group = [self groupFrame];
  // Anything UIKit put in (its title label, a default configuration) stays out of sight.
  for (UIView* view in self.contentView.subviews) {
    view.hidden = view != label_;
  }
  const CGFloat x =
      self.table ? [self.contentView convertPoint:group.origin fromView:self.table].x : 0.0;
  const CGFloat width = [self textWidth];
  const CGFloat height = std::ceil([label_ sizeThatFits:CGSizeMake(width, CGFLOAT_MAX)].height);
  // Held to the bottom edge, on the group, so a height the table measured before the page's own
  // header view arrived (with the first group's gap) can't push the text into the rows.
  // In the view's own space: UIKit can leave the content view shorter than the view, or offset.
  const CGFloat y = self.bottom > 0.0 || self.top == 0.0
                        ? MAX(CGRectGetHeight(self.bounds) - self.bottom - height, 0.0)
                        : self.top;
  const CGFloat content_y = [self.contentView convertPoint:CGPointMake(0.0, y) fromView:self].y;
  label_.frame = CGRectMake(x + kXEMacFormRowInset, content_y, width, height);
}

@end

namespace {

XEMacFormTextHeaderView* XEMacFormDequeueText(UITableView* table, NSString* text, UIFont* font,
                                             UIColor* color, CGFloat top, CGFloat bottom) {
  static NSString* const kIdentifier = @"XeniaMacFormText";
  XEMacFormTextHeaderView* view =
      (XEMacFormTextHeaderView*)[table dequeueReusableHeaderFooterViewWithIdentifier:kIdentifier];
  if (![view isKindOfClass:[XEMacFormTextHeaderView class]]) {
    view = [[[XEMacFormTextHeaderView alloc] initWithReuseIdentifier:kIdentifier] autorelease];
  }
  view.table = table;
  view.top = top;
  view.bottom = bottom;
  view.label.text = text;
  view.label.font = font;
  view.label.textColor = color;
  [view setNeedsLayout];
  return view;
}

}  // namespace

UIView* XEMacFormHeaderView(UITableView* table, NSString* text, BOOL first) {
  if (!xe_host_is_mac() || !text.length) {
    return nil;
  }
  UIView* header = XEMacFormDequeueText(table, text, xe_text_style_font(UIFontTextStyleHeadline),
                                        [UIColor labelColor],
                                        first ? 0.0 : kXEMacFormSectionGap, kXEMacFormHeaderBottom);
  header.accessibilityTraits = UIAccessibilityTraitHeader;
  return header;
}

UIView* XEMacFormTextView(UITableView* table, NSString* text, UIColor* color, CGFloat top,
                          CGFloat bottom) {
  if (!xe_host_is_mac() || !text.length) {
    return nil;
  }
  return XEMacFormDequeueText(table, text, xe_text_style_font(UIFontTextStyleFootnote),
                              color ?: [UIColor secondaryLabelColor], top, bottom);
}

UIView* XEMacFormFooterView(UITableView* table, NSString* text, UIColor* color) {
  return XEMacFormTextView(table, text, color, kXEMacFormFooterTop, 0.0);
}

CGFloat XEMacFormViewHeight(UITableView* table, UIView* view) {
  if (![view isKindOfClass:[XEMacFormTextHeaderView class]]) {
    return UITableViewAutomaticDimension;
  }
  return [view systemLayoutSizeFittingSize:CGSizeMake(CGRectGetWidth(table.bounds), 0.0)
             withHorizontalFittingPriority:UILayoutPriorityRequired
                   verticalFittingPriority:UILayoutPriorityFittingSizeLevel]
      .height;
}

CGFloat XEMacFormEmptyHeaderHeight(BOOL first) {
  // Not 0: a grouped table reads 0 as "the default height".
  return first ? 0.01 : kXEMacFormSectionGap;
}

CGFloat XEMacFormEmptyFooterHeight(void) { return 0.01; }
