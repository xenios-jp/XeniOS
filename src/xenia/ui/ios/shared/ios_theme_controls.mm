/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/shared/ios_theme_controls.h"

#import "xenia/ui/ios/shared/ios_host_capabilities.h"
#import "xenia/ui/ios/shared/ios_mac_form.h"
#import "xenia/ui/ios/shared/ios_theme.h"

@implementation XeniaPaddedLabel

// UILabel sizes itself (intrinsicContentSize, sizeThatFits:) through textRectForBounds:, which
// adds the padding once; adding it here as well left a pill's text off centre, with the extra
// space on the right.
- (void)setPadding:(UIEdgeInsets)padding {
  _padding = padding;
  [self invalidateIntrinsicContentSize];
}

- (void)drawTextInRect:(CGRect)rect {
  [super drawTextInRect:UIEdgeInsetsInsetRect(rect, _padding)];
}

- (CGRect)textRectForBounds:(CGRect)bounds limitedToNumberOfLines:(NSInteger)numberOfLines {
  CGRect inset = UIEdgeInsetsInsetRect(bounds, _padding);
  CGRect result = [super textRectForBounds:inset limitedToNumberOfLines:numberOfLines];
  result.origin.x -= _padding.left;
  result.origin.y -= _padding.top;
  result.size.width += _padding.left + _padding.right;
  result.size.height += _padding.top + _padding.bottom;
  return result;
}

@end

namespace {

// The theme's iOS size for |text_style| (Body 17, Footnote 13, ...); 0 for one it doesn't list.
CGFloat XEIOSTextStyleSize(UIFontTextStyle text_style) {
  const XeniaTextStyle scale[] = {
      XeniaTextStyleCaption2(),    XeniaTextStyleCaption1(), XeniaTextStyleFootnote(),
      XeniaTextStyleSubheadline(), XeniaTextStyleBody(),     XeniaTextStyleHeadline(),
      XeniaTextStyleTitle3(),      XeniaTextStyleTitle2()};
  for (const XeniaTextStyle& style : scale) {
    if ([style.text_style isEqualToString:text_style]) {
      return style.point_size;
    }
  }
  // iOS's own sizes for the two styles the theme's scale leaves out.
  if ([text_style isEqualToString:UIFontTextStyleTitle1]) {
    return 28.0;
  }
  if ([text_style isEqualToString:UIFontTextStyleLargeTitle]) {
    return 34.0;
  }
  return 0.0;
}

}  // namespace

UIFont* xe_text_style_font(UIFontTextStyle text_style) {
  if (xe_host_is_mac() && [text_style isEqualToString:UIFontTextStyleFootnote]) {
    return [UIFont preferredFontForTextStyle:UIFontTextStyleSubheadline];
  }
  return [UIFont preferredFontForTextStyle:text_style];
}

namespace {

// |point_size| given for |text_style| at its iOS size, as the same step of the Mac's type scale:
// the Mac's size for the style (xe_text_style_font) times |point_size| over the style's iOS size,
// to the half point. A style the scale doesn't list keeps |point_size|.
CGFloat XEMacPointSize(UIFontTextStyle text_style, CGFloat point_size) {
  const CGFloat ios_size = XEIOSTextStyleSize(text_style);
  const CGFloat mac_size = ios_size > 0.0
                               ? xe_text_style_font(text_style).pointSize * point_size / ios_size
                               : point_size;
  return round(mac_size * 2.0) * 0.5;
}

}  // namespace

UIFont* xe_scaled_system_font(UIFontTextStyle text_style, CGFloat point_size, UIFontWeight weight) {
  if (xe_host_is_mac()) {
    return [UIFont systemFontOfSize:XEMacPointSize(text_style, point_size) weight:weight];
  }
  UIFont* base_font = [UIFont systemFontOfSize:point_size weight:weight];
  return [[UIFontMetrics metricsForTextStyle:text_style] scaledFontForFont:base_font];
}

UIFont* xe_system_font(CGFloat point_size, UIFontWeight weight) {
  if (!xe_host_is_mac()) {
    return [UIFont systemFontOfSize:point_size weight:weight];
  }
  UIFontTextStyle style = point_size >= 20.0   ? UIFontTextStyleTitle3
                          : point_size >= 16.0 ? UIFontTextStyleBody
                          : point_size >= 14.0 ? UIFontTextStyleSubheadline
                          : point_size >= 13.0 ? UIFontTextStyleFootnote
                          : point_size >= 12.0 ? UIFontTextStyleCaption1
                                               : UIFontTextStyleCaption2;
  return xe_scaled_system_font(style, point_size, weight);
}

UIFont* xe_form_font(UIFontTextStyle text_style, CGFloat point_size, UIFontWeight weight) {
  return xe_scaled_system_font(text_style, point_size, weight);
}

UIFont* xe_scaled_monospaced_font(UIFontTextStyle text_style, CGFloat point_size,
                                  UIFontWeight weight) {
  if (xe_host_is_mac()) {
    return [UIFont monospacedSystemFontOfSize:XEMacPointSize(text_style, point_size)
                                       weight:weight];
  }
  UIFont* base_font = [UIFont monospacedSystemFontOfSize:point_size weight:weight];
  return [[UIFontMetrics metricsForTextStyle:text_style] scaledFontForFont:base_font];
}

void xe_apply_label_font(UILabel* label, UIFontTextStyle text_style, CGFloat point_size,
                         UIFontWeight weight) {
  if (!label) {
    return;
  }
  label.font = xe_scaled_system_font(text_style, point_size, weight);
  label.adjustsFontForContentSizeCategory = YES;
}

void xe_apply_form_label_font(UILabel* label, UIFontTextStyle text_style, CGFloat point_size,
                              UIFontWeight weight) {
  if (!label) {
    return;
  }
  label.font = xe_form_font(text_style, point_size, weight);
  label.adjustsFontForContentSizeCategory = YES;
}

void xe_apply_monospaced_label_font(UILabel* label, UIFontTextStyle text_style, CGFloat point_size,
                                    UIFontWeight weight) {
  if (!label) {
    return;
  }
  label.font = xe_scaled_monospaced_font(text_style, point_size, weight);
  label.adjustsFontForContentSizeCategory = YES;
}

void xe_apply_button_title_font(UIButton* button, UIFontTextStyle text_style, CGFloat point_size,
                                UIFontWeight weight) {
  if (!button.titleLabel) {
    return;
  }
  button.titleLabel.font = xe_scaled_system_font(text_style, point_size, weight);
  button.titleLabel.adjustsFontForContentSizeCategory = YES;
}

void xe_apply_text_view_font(UITextView* text_view, UIFontTextStyle text_style, CGFloat point_size,
                             UIFontWeight weight, BOOL monospaced) {
  if (!text_view) {
    return;
  }
  text_view.font = monospaced ? xe_scaled_monospaced_font(text_style, point_size, weight)
                              : xe_scaled_system_font(text_style, point_size, weight);
  text_view.adjustsFontForContentSizeCategory = YES;
}

@interface XeniaHoverLift : NSObject
@end

@implementation XeniaHoverLift

// The contents scale, not the view, so a view's own transform (an animation) is left alone.
+ (void)hovered:(UIHoverGestureRecognizer*)hover {
  UIView* view = hover.view;
  BOOL over = hover.state == UIGestureRecognizerStateBegan ||
              hover.state == UIGestureRecognizerStateChanged;
  if ([view isKindOfClass:[UIControl class]] && !((UIControl*)view).enabled) {
    over = NO;
  }
  const CATransform3D lift =
      over ? CATransform3DMakeScale(1.04, 1.04, 1.0) : CATransform3DIdentity;
  if (CATransform3DEqualToTransform(view.layer.sublayerTransform, lift)) {
    return;
  }
  CABasicAnimation* animation = [CABasicAnimation animationWithKeyPath:@"sublayerTransform"];
  animation.fromValue = [NSValue valueWithCATransform3D:view.layer.sublayerTransform];
  animation.duration = 0.15;
  view.layer.sublayerTransform = lift;
  [view.layer addAnimation:animation forKey:@"xe.hover"];
}

@end

void xe_add_hover_lift(UIView* view) {
  if (!xe_host_is_mac()) {
    return;
  }
  [view addGestureRecognizer:[[[UIHoverGestureRecognizer alloc]
                                 initWithTarget:[XeniaHoverLift class]
                                         action:@selector(hovered:)] autorelease]];
}

void xe_keep_custom_button_design(UIButton* button) {
  button.preferredBehavioralStyle = UIBehavioralStylePad;
  xe_add_hover_lift(button);
}

void xe_keep_button_design(UIButton* button) {
  // A custom button draws itself (a hit area, a tile): the Mac idiom would turn it into a push
  // button. Every other button is the Mac's own control on a Mac.
  if (!xe_host_is_mac() || button.buttonType == UIButtonTypeCustom) {
    xe_keep_custom_button_design(button);
  }
}

namespace {

// A Mac push button with |configuration|'s content: its title, symbol and their layout, without
// the fill, colours, capsule corners or large size the iOS design gives it. In the Mac idiom a
// bordered configuration is AppKit's push button at the regular control size.
UIButtonConfiguration* XEMacButtonConfiguration(UIButtonConfiguration* configuration) {
  if (!configuration) {
    return nil;
  }
  UIButtonConfiguration* mac = [UIButtonConfiguration borderedButtonConfiguration];
  if (configuration.attributedTitle) {
    mac.attributedTitle = configuration.attributedTitle;
  } else {
    mac.title = configuration.title;
  }
  mac.subtitle = configuration.subtitle;
  mac.image = configuration.image;
  mac.imagePlacement = configuration.imagePlacement;
  mac.imagePadding = configuration.imagePadding;
  mac.titleAlignment = configuration.titleAlignment;
  mac.showsActivityIndicator = configuration.showsActivityIndicator;
  mac.titleLineBreakMode = configuration.titleLineBreakMode;
  return mac;
}

}  // namespace

UIButton* xe_make_button(UIButtonConfiguration* configuration, UIAction* primary_action) {
  if (xe_host_is_mac()) {
    configuration = XEMacButtonConfiguration(configuration);
  }
  UIButton* button = [UIButton buttonWithConfiguration:configuration primaryAction:primary_action];
  xe_keep_button_design(button);
  return button;
}

UIButton* xe_make_button_of_type(UIButtonType type) {
  UIButton* button = [UIButton buttonWithType:type];
  xe_keep_button_design(button);
  return button;
}

UIButton* xe_make_custom_button(UIButtonConfiguration* configuration, UIAction* primary_action) {
  UIButton* button = [UIButton buttonWithConfiguration:configuration primaryAction:primary_action];
  xe_keep_custom_button_design(button);
  return button;
}

UIButton* xe_make_custom_button_of_type(UIButtonType type) {
  UIButton* button = [UIButton buttonWithType:type];
  xe_keep_custom_button_design(button);
  return button;
}

UIButton* xe_mac_push_button(NSString* title, XEMacButtonRole role, UIAction* action) {
  UIButton* button = [UIButton buttonWithType:UIButtonTypeSystem];
  [button setTitle:title forState:UIControlStateNormal];
  switch (role) {
    case XEMacButtonRoleDefault:
      button.role = UIButtonRolePrimary;
      break;
    case XEMacButtonRoleCancel:
      button.role = UIButtonRoleCancel;
      break;
    case XEMacButtonRoleDestructive:
      button.role = UIButtonRoleDestructive;
      break;
    case XEMacButtonRoleNormal:
      button.role = UIButtonRoleNormal;
      break;
  }
  if (action) {
    [button addAction:action forControlEvents:UIControlEventPrimaryActionTriggered];
  }
  button.translatesAutoresizingMaskIntoConstraints = NO;
  return button;
}

UIButton* xe_mac_pull_down(NSString* title, UIImage* image, UIMenu* menu) {
  UIButton* button = [UIButton buttonWithType:UIButtonTypeSystem];
  if (title) {
    [button setTitle:title forState:UIControlStateNormal];
  }
  if (image) {
    [button setImage:image forState:UIControlStateNormal];
  }
  button.menu = menu;
  button.showsMenuAsPrimaryAction = YES;
  button.translatesAutoresizingMaskIntoConstraints = NO;
  return button;
}

UIButton* xe_mac_pop_up(UIMenu* menu) {
  UIButton* button = [UIButton buttonWithType:UIButtonTypeSystem];
  button.menu = menu;
  button.showsMenuAsPrimaryAction = YES;
  button.changesSelectionAsPrimaryAction = YES;
  button.translatesAutoresizingMaskIntoConstraints = NO;
  return button;
}

UISwitch* xe_make_switch(void) {
  UISwitch* toggle = [[[UISwitch alloc] init] autorelease];
  toggle.preferredStyle = UISwitchStyleSliding;
  return toggle;
}

namespace {

// A row's text at the Mac's size: the secondary text keeps its text style (Body or Subheadline),
// the primary text, which the Mac idiom draws in a plain 12 pt system font, is Body.
UIFont* XEMacRowFont(UIFont* font, BOOL primary) {
  NSString* text_style = font.fontDescriptor.fontAttributes[UIFontDescriptorTextStyleAttribute];
  return xe_text_style_font(primary || !text_style ? UIFontTextStyleBody : text_style);
}

}  // namespace

void xe_style_table_cell(UITableViewCell* cell) {
  if (!xe_host_is_mac()) {
    return;
  }
  cell.textLabel.font = XEMacRowFont(cell.textLabel.font, YES);
  cell.detailTextLabel.font = XEMacRowFont(cell.detailTextLabel.font, NO);
  // Legacy rows are a fixed 24 pt in the Mac idiom whatever their text; below required, so a
  // table's own row height still wins.
  NSLayoutConstraint* min_height =
      [cell.contentView.heightAnchor constraintGreaterThanOrEqualToConstant:kXEMacFormRowMinHeight];
  min_height.priority = UILayoutPriorityRequired - 1;
  min_height.active = YES;
  // And they don't grow with their text: a plain cell takes the form row's sizing and layout.
  XEMacFormAdoptLegacyCell(cell);
}

UIListContentConfiguration* xe_style_list_content(UIListContentConfiguration* content) {
  if (!xe_host_is_mac()) {
    return content;
  }
  content.textProperties.font = XEMacRowFont(content.textProperties.font, YES);
  content.secondaryTextProperties.font = XEMacRowFont(content.secondaryTextProperties.font, NO);
  return XEMacFormListContent(content);
}

UIListContentConfiguration* xe_style_sidebar_list_content(UIListContentConfiguration* content) {
  if (!xe_host_is_mac()) {
    return content;
  }
  content.textProperties.font = XEMacRowFont(content.textProperties.font, YES);
  content.secondaryTextProperties.font = XEMacRowFont(content.secondaryTextProperties.font, NO);
  NSDirectionalEdgeInsets margins = content.directionalLayoutMargins;
  margins.top = MAX(margins.top, 8.0);
  margins.bottom = MAX(margins.bottom, 8.0);
  content.directionalLayoutMargins = margins;
  return content;
}

UIView* xe_table_footer_view(UITableView* table_view, NSString* text) {
  return XEMacFormFooterView(table_view, text, nil);
}

XeniaPaddedLabel* xe_make_tag_pill(NSString* text, UIColor* text_color) {
  XeniaPaddedLabel* pill = [[[XeniaPaddedLabel alloc] init] autorelease];
  pill.translatesAutoresizingMaskIntoConstraints = NO;
  pill.padding = UIEdgeInsetsMake(1, 6, 1, 6);
  xe_apply_label_font(pill, UIFontTextStyleCaption2, 10.0, UIFontWeightMedium);
  pill.text = text ?: @"";
  pill.textColor = text_color ?: [XeniaTheme textMuted];
  pill.backgroundColor = [(text_color ?: [XeniaTheme textMuted]) colorWithAlphaComponent:0.1];
  pill.layer.cornerRadius = 6.0;
  pill.clipsToBounds = YES;
  [pill setContentHuggingPriority:UILayoutPriorityRequired
                          forAxis:UILayoutConstraintAxisHorizontal];
  [pill setContentCompressionResistancePriority:UILayoutPriorityRequired
                                        forAxis:UILayoutConstraintAxisHorizontal];
  return pill;
}

// The same glass "Close" capsule the navigation bars show on every other sheet, for sheets
// that draw their own header.
UIButton* xe_make_ios_sheet_close_button(id target, SEL action) {
  // The round glass ✕ iOS 26 sheets use (UIBarButtonSystemItemClose), for views outside a
  // navigation bar.
  UIButtonConfiguration* config = [UIButtonConfiguration glassButtonConfiguration];
  config.image = [UIImage systemImageNamed:@"xmark"
                         withConfiguration:[UIImageSymbolConfiguration
                                               configurationWithTextStyle:UIFontTextStyleBody
                                                                    scale:UIImageSymbolScaleMedium]];
  config.baseForegroundColor = [XeniaTheme textPrimary];
  config.cornerStyle = UIButtonConfigurationCornerStyleCapsule;
  UIButton* button = xe_make_custom_button(config, nil);
  button.translatesAutoresizingMaskIntoConstraints = NO;
  // A Mac sheet closes with its Done button (XESetSheetClose), Esc or Command-W.
  button.hidden = xe_host_is_mac();
  button.accessibilityLabel = NSLocalizedString(@"Close", @"sheet close button");
  [NSLayoutConstraint activateConstraints:@[
    [button.widthAnchor constraintEqualToConstant:44.0],
    [button.heightAnchor constraintEqualToConstant:44.0],
  ]];
  [button addTarget:target action:action forControlEvents:UIControlEventTouchUpInside];
  return button;
}

static NSMutableDictionary<NSString*, UIImage*>* ProfilePictures() {
  static NSMutableDictionary<NSString*, UIImage*>* pictures = [[NSMutableDictionary alloc] init];
  return pictures;
}

void xe_set_profile_picture(NSString* gamertag, NSData* png) {
  if (!gamertag.length) {
    return;
  }
  UIImage* image = png.length ? [UIImage imageWithData:png] : nil;
  NSMutableDictionary<NSString*, UIImage*>* pictures = ProfilePictures();
  @synchronized(pictures) {
    if (image) {
      pictures[gamertag.lowercaseString] = image;
    } else {
      [pictures removeObjectForKey:gamertag.lowercaseString];
    }
  }
}

static UIImage* ProfilePicture(NSString* gamertag) {
  if (!gamertag.length) {
    return nil;
  }
  NSMutableDictionary<NSString*, UIImage*>* pictures = ProfilePictures();
  @synchronized(pictures) {
    return [[pictures[gamertag.lowercaseString] retain] autorelease];
  }
}

BOOL xe_profile_has_picture(NSString* gamertag) { return ProfilePicture(gamertag) != nil; }

UIImage* xe_profile_avatar_image(NSString* gamertag, BOOL signed_in, CGFloat diameter) {
  const CGSize size = CGSizeMake(diameter, diameter);
  if (UIImage* picture = ProfilePicture(gamertag)) {
    // Gamer pictures are square tiles; round the corners as the dashboard does.
    UIGraphicsImageRenderer* renderer =
        [[[UIGraphicsImageRenderer alloc] initWithSize:size] autorelease];
    return [renderer imageWithActions:^(UIGraphicsImageRendererContext* __unused context) {
      const CGRect rect = CGRectMake(0, 0, size.width, size.height);
      [[UIBezierPath bezierPathWithRoundedRect:rect cornerRadius:diameter * 0.2] addClip];
      [picture drawInRect:rect blendMode:kCGBlendModeNormal alpha:signed_in ? 1.0 : 0.6];
    }];
  }
  NSMutableString* initials = [NSMutableString string];
  for (NSString* word in [gamertag componentsSeparatedByCharactersInSet:
                                       [NSCharacterSet whitespaceCharacterSet]]) {
    if (word.length && initials.length < 2) {
      [initials appendString:[[word substringToIndex:1] uppercaseString]];
    }
  }
  UIGraphicsImageRenderer* renderer =
      [[[UIGraphicsImageRenderer alloc] initWithSize:size] autorelease];
  return [renderer imageWithActions:^(UIGraphicsImageRendererContext* __unused context) {
    UIColor* fill = signed_in ? [XeniaTheme accent] : [UIColor colorWithWhite:0.25 alpha:1.0];
    [fill setFill];
    [[UIBezierPath bezierPathWithOvalInRect:CGRectMake(0, 0, size.width, size.height)] fill];
    NSDictionary* attributes = @{
      NSFontAttributeName : [UIFont systemFontOfSize:diameter * 0.38 weight:UIFontWeightBold],
      NSForegroundColorAttributeName : signed_in ? [XeniaTheme accentFg] : [UIColor whiteColor],
    };
    const CGSize text = [initials sizeWithAttributes:attributes];
    [initials drawAtPoint:CGPointMake((size.width - text.width) / 2.0,
                                      (size.height - text.height) / 2.0)
           withAttributes:attributes];
  }];
}
