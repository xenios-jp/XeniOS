/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/app/ios_display_page.h"

#import "xenia/ui/ios/shared/ios_theme.h"
#import "xenia/ui/ios/shared/ios_theme_controls.h"

@interface XeniaIOSDisplayRow ()
@property(nonatomic, assign) XeniaIOSDisplayRowKind kind;
@property(nonatomic, copy) NSString* title;
@property(nonatomic, copy) NSString* symbol;
@property(nonatomic, copy) NSArray<NSString*>* options;
@property(nonatomic, assign) NSInteger selected;
@property(nonatomic, assign) BOOL on;
@property(nonatomic, assign) BOOL enabled;
@property(nonatomic, copy) void (^choiceHandler)(NSInteger);
@property(nonatomic, copy) void (^switchHandler)(BOOL);
@property(nonatomic, copy) void (^actionHandler)(void);
@end

@implementation XeniaIOSDisplayRow
+ (instancetype)choiceWithTitle:(NSString*)title
                         symbol:(NSString*)symbol
                        options:(NSArray<NSString*>*)options
                       selected:(NSInteger)selected
                        handler:(void (^)(NSInteger))handler {
  XeniaIOSDisplayRow* row = [[[self alloc] init] autorelease];
  row.kind = XeniaIOSDisplayRowKindChoice;
  row.title = title;
  row.symbol = symbol;
  row.options = options;
  row.selected = selected;
  row.enabled = YES;
  row.choiceHandler = handler;
  return row;
}
+ (instancetype)switchWithTitle:(NSString*)title
                         symbol:(NSString*)symbol
                       subtitle:(NSString*)subtitle
                             on:(BOOL)on
                        enabled:(BOOL)enabled
                        handler:(void (^)(BOOL))handler {
  XeniaIOSDisplayRow* row = [[[self alloc] init] autorelease];
  row.kind = XeniaIOSDisplayRowKindSwitch;
  row.title = title;
  row.symbol = symbol;
  row.subtitle = subtitle;
  row.on = on;
  row.enabled = enabled;
  row.switchHandler = handler;
  return row;
}
+ (instancetype)actionWithTitle:(NSString*)title
                         symbol:(NSString*)symbol
                        enabled:(BOOL)enabled
                        handler:(void (^)(void))handler {
  XeniaIOSDisplayRow* row = [[[self alloc] init] autorelease];
  row.kind = XeniaIOSDisplayRowKindAction;
  row.title = title;
  row.symbol = symbol;
  row.enabled = enabled;
  row.actionHandler = handler;
  return row;
}
+ (instancetype)headingWithTitle:(NSString*)title {
  XeniaIOSDisplayRow* row = [[[self alloc] init] autorelease];
  row.kind = XeniaIOSDisplayRowKindHeading;
  row.title = title;
  return row;
}
- (void)dealloc {
  [_title release];
  [_symbol release];
  [_subtitle release];
  [_options release];
  [_choiceHandler release];
  [_switchHandler release];
  [_actionHandler release];
  [super dealloc];
}
@end

namespace {
constexpr CGFloat kCardRadius = 16.0;
constexpr CGFloat kRowMinHeight = 48.0;
}  // namespace

// A row's card: the thing the controller's ring is drawn on.
@interface XeniaIOSDisplayCard : UIControl
@end
@implementation XeniaIOSDisplayCard
@end

@implementation XeniaIOSDisplayPage {
  UIStackView* _header;
  UIButton* _backButton;
  UILabel* _titleLabel;
  UIScrollView* _scroll;
  UIStackView* _stack;
  NSArray<XeniaIOSDisplayRow*>* _rows;
  NSString* _rowsSignature;
  // The card of each focusable row, by row index; NSNull for a heading.
  NSMutableArray* _cards;
  NSInteger _focusedRow;
  BOOL _controllerFocusShown;
  void (^_backHandler)(void);
}

- (instancetype)initWithFrame:(CGRect)frame {
  if (!(self = [super initWithFrame:frame])) {
    return nil;
  }
  _focusedRow = -1;
  _cards = [[NSMutableArray alloc] init];
  self.translatesAutoresizingMaskIntoConstraints = NO;

  UIButtonConfiguration* back_config = [UIButtonConfiguration plainButtonConfiguration];
  back_config.title = NSLocalizedString(@"Back", @"Display page: returns to the pause menu");
  back_config.image = [UIImage systemImageNamed:@"chevron.left"];
  back_config.imagePadding = 4.0;
  back_config.baseForegroundColor = [XeniaTheme accent];
  back_config.contentInsets = NSDirectionalEdgeInsetsMake(8, 4, 8, 12);
  _backButton = [[UIButton buttonWithConfiguration:back_config primaryAction:nil] retain];
  _backButton.translatesAutoresizingMaskIntoConstraints = NO;
  xe_apply_button_title_font(_backButton, UIFontTextStyleBody, 17.0, UIFontWeightSemibold);
  _backButton.accessibilityHint = NSLocalizedString(@"Returns to the pause menu.",
                                                    @"VoiceOver hint for the Display page's Back");
  _backButton.layer.cornerRadius = 12.0;
  [_backButton addTarget:self
                  action:@selector(backPressed:)
        forControlEvents:UIControlEventTouchUpInside];
  [_backButton setContentHuggingPriority:UILayoutPriorityRequired
                                 forAxis:UILayoutConstraintAxisHorizontal];

  _titleLabel = [[UILabel alloc] init];
  _titleLabel.translatesAutoresizingMaskIntoConstraints = NO;
  _titleLabel.text = NSLocalizedString(@"Display", @"Title of the Display page");
  _titleLabel.textColor = [XeniaTheme textPrimary];
  _titleLabel.accessibilityTraits = UIAccessibilityTraitHeader;
  xe_apply_label_font(_titleLabel, UIFontTextStyleTitle3, 20.0, UIFontWeightBold);

  UIStackView* header =
      [[UIStackView alloc] initWithArrangedSubviews:@[ _backButton, _titleLabel ]];
  _header = header;
  header.translatesAutoresizingMaskIntoConstraints = NO;
  header.alignment = UIStackViewAlignmentCenter;
  header.spacing = 8.0;

  _scroll = [[UIScrollView alloc] init];
  _scroll.translatesAutoresizingMaskIntoConstraints = NO;
  _scroll.showsVerticalScrollIndicator = YES;
  _scroll.alwaysBounceVertical = NO;
  _stack = [[UIStackView alloc] init];
  _stack.translatesAutoresizingMaskIntoConstraints = NO;
  _stack.axis = UILayoutConstraintAxisVertical;
  _stack.spacing = 8.0;
  [_scroll addSubview:_stack];
  [self addSubview:header];
  [self addSubview:_scroll];

  const CGFloat inset = 18.0;
  [NSLayoutConstraint activateConstraints:@[
    [header.topAnchor constraintEqualToAnchor:self.topAnchor constant:20.0],
    [header.leadingAnchor constraintEqualToAnchor:self.leadingAnchor constant:inset - 4.0],
    [header.trailingAnchor constraintLessThanOrEqualToAnchor:self.trailingAnchor constant:-inset],
    [_scroll.topAnchor constraintEqualToAnchor:header.bottomAnchor constant:8.0],
    [_scroll.leadingAnchor constraintEqualToAnchor:self.leadingAnchor],
    [_scroll.trailingAnchor constraintEqualToAnchor:self.trailingAnchor],
    [_scroll.bottomAnchor constraintEqualToAnchor:self.bottomAnchor],
    [_stack.topAnchor constraintEqualToAnchor:_scroll.contentLayoutGuide.topAnchor],
    [_stack.bottomAnchor constraintEqualToAnchor:_scroll.contentLayoutGuide.bottomAnchor
                                        constant:-14.0],
    [_stack.leadingAnchor constraintEqualToAnchor:_scroll.frameLayoutGuide.leadingAnchor
                                         constant:inset],
    [_stack.trailingAnchor constraintEqualToAnchor:_scroll.frameLayoutGuide.trailingAnchor
                                          constant:-inset],
    [_stack.widthAnchor constraintEqualToAnchor:_scroll.frameLayoutGuide.widthAnchor
                                       constant:-2.0 * inset],
  ]];
  return self;
}

- (void)dealloc {
  [_header release];
  [_backButton release];
  [_titleLabel release];
  [_scroll release];
  [_stack release];
  [_rows release];
  [_rowsSignature release];
  [_cards release];
  [_backHandler release];
  [super dealloc];
}

- (CGFloat)bottomInset {
  return _scroll.contentInset.bottom;
}
- (void)setBottomInset:(CGFloat)inset {
  UIEdgeInsets insets = _scroll.contentInset;
  insets.bottom = inset;
  _scroll.contentInset = insets;
}

- (NSString*)pageTitle {
  return _titleLabel.text;
}

- (void)setPageTitle:(NSString*)title {
  _titleLabel.text = title;
}

- (void (^)(void))backHandler {
  return _backHandler;
}
- (void)setBackHandler:(void (^)(void))handler {
  [_backHandler autorelease];
  _backHandler = [handler copy];
}

- (BOOL)accessibilityPerformEscape {
  [self backPressed:nil];
  return YES;
}

- (void)backPressed:(id)__unused sender {
  if (_backHandler) {
    _backHandler();
  }
}

- (NSArray<XeniaIOSDisplayRow*>*)rows {
  return _rows;
}

- (BOOL)isFocusable:(NSInteger)index {
  if (index < 0 || index >= (NSInteger)_rows.count) {
    return NO;
  }
  XeniaIOSDisplayRow* row = _rows[index];
  return row.kind != XeniaIOSDisplayRowKindHeading && row.enabled;
}

- (void)setRows:(NSArray<XeniaIOSDisplayRow*>*)rows {
  [_rows autorelease];
  _rows = [rows copy];
  const BOOL large_now = UIContentSizeCategoryIsAccessibilityCategory(
      self.traitCollection.preferredContentSizeCategory);
  // The rows are rebuilt on every layout of the screen; the page is rebuilt only when what it
  // shows changed, or that rebuild starts the next layout and the loop never ends.
  NSMutableString* signature = [NSMutableString stringWithFormat:@"%d|", large_now];
  for (XeniaIOSDisplayRow* row in _rows) {
    [signature appendFormat:@"%ld/%@/%@/%@/%ld/%d/%d;", (long)row.kind, row.title, row.symbol,
                            row.subtitle, (long)row.selected, row.on, row.enabled];
    for (NSString* option in row.options) {
      [signature appendFormat:@"%@,", option];
    }
  }
  if (_stack.arrangedSubviews.count && [signature isEqualToString:_rowsSignature]) {
    return;
  }
  [_rowsSignature release];
  _rowsSignature = [signature copy];
  for (UIView* view in [[_stack.arrangedSubviews copy] autorelease]) {
    [_stack removeArrangedSubview:view];
    [view removeFromSuperview];
  }
  [_cards removeAllObjects];
  const BOOL large = UIContentSizeCategoryIsAccessibilityCategory(
      self.traitCollection.preferredContentSizeCategory);
  // At the accessibility sizes the title goes under Back, so neither is cut short.
  _header.axis = large ? UILayoutConstraintAxisVertical : UILayoutConstraintAxisHorizontal;
  _header.alignment = large ? UIStackViewAlignmentLeading : UIStackViewAlignmentCenter;
  NSInteger index = 0;
  // Rows between headings share one rounded group with hairlines between them, as in Settings.
  UIStackView* group = nil;
  for (XeniaIOSDisplayRow* row in _rows) {
    UIView* view = [self newViewForRow:row index:index large:large];
    if (row.kind == XeniaIOSDisplayRowKindHeading) {
      [_stack addArrangedSubview:view];
      group = nil;
    } else {
      if (!group) {
        group = [[[UIStackView alloc] init] autorelease];
        group.axis = UILayoutConstraintAxisVertical;
        group.backgroundColor = [UIColor colorWithWhite:1.0 alpha:0.1];
        group.layer.cornerRadius = kCardRadius;
        group.layer.cornerCurve = kCACornerCurveContinuous;
        group.clipsToBounds = YES;
        [_stack addArrangedSubview:group];
      } else {
        UIView* line = [[[UIView alloc] init] autorelease];
        line.backgroundColor = [UIColor colorWithWhite:1.0 alpha:0.14];
        [line.heightAnchor constraintEqualToConstant:1.0 / UIScreen.mainScreen.scale].active = YES;
        UIView* inset = [[[UIView alloc] init] autorelease];
        line.translatesAutoresizingMaskIntoConstraints = NO;
        [inset addSubview:line];
        [NSLayoutConstraint activateConstraints:@[
          [line.leadingAnchor constraintEqualToAnchor:inset.leadingAnchor constant:14.0],
          [line.trailingAnchor constraintEqualToAnchor:inset.trailingAnchor],
          [line.topAnchor constraintEqualToAnchor:inset.topAnchor],
          [line.bottomAnchor constraintEqualToAnchor:inset.bottomAnchor],
        ]];
        [group addArrangedSubview:inset];
      }
      [group addArrangedSubview:view];
    }
    [_cards addObject:row.kind == XeniaIOSDisplayRowKindHeading ? (id)[NSNull null] : view];
    ++index;
  }
  if (_focusedRow >= (NSInteger)_rows.count || ![self isFocusable:_focusedRow]) {
    _focusedRow = -1;
    for (NSInteger i = 0; i < (NSInteger)_rows.count; ++i) {
      if ([self isFocusable:i]) {
        _focusedRow = i;
        break;
      }
    }
  }
  [self applyFocus];
}

- (UILabel*)labelWithText:(NSString*)text
                    style:(UIFontTextStyle)style
                     size:(CGFloat)size
                   weight:(UIFontWeight)weight
                    color:(UIColor*)color {
  UILabel* label = [[[UILabel alloc] init] autorelease];
  label.text = text;
  label.textColor = color;
  label.numberOfLines = 0;
  [label setContentCompressionResistancePriority:UILayoutPriorityRequired
                                         forAxis:UILayoutConstraintAxisVertical];
  xe_apply_label_font(label, style, size, weight);
  return label;
}

- (UIView*)titleViewForRow:(XeniaIOSDisplayRow*)row {
  UILabel* title = [self labelWithText:row.title
                                 style:UIFontTextStyleSubheadline
                                  size:15.0
                                weight:UIFontWeightSemibold
                                 color:[XeniaTheme textPrimary]];
  NSMutableArray* parts = [NSMutableArray array];
  if (row.symbol.length) {
    UIImageView* icon =
        [[[UIImageView alloc] initWithImage:[UIImage systemImageNamed:row.symbol]] autorelease];
    icon.tintColor = [XeniaTheme textSecondary];
    icon.contentMode = UIViewContentModeScaleAspectFit;
    icon.preferredSymbolConfiguration =
        [UIImageSymbolConfiguration configurationWithTextStyle:UIFontTextStyleSubheadline];
    [icon setContentHuggingPriority:UILayoutPriorityRequired
                            forAxis:UILayoutConstraintAxisHorizontal];
    [icon.widthAnchor constraintEqualToConstant:24.0].active = YES;
    [parts addObject:icon];
  }
  UIView* text = title;
  if (row.subtitle.length) {
    UILabel* subtitle = [self labelWithText:row.subtitle
                                      style:UIFontTextStyleCaption1
                                       size:12.0
                                     weight:UIFontWeightRegular
                                      color:[XeniaTheme textSecondary]];
    UIStackView* both =
        [[[UIStackView alloc] initWithArrangedSubviews:@[ title, subtitle ]] autorelease];
    both.axis = UILayoutConstraintAxisVertical;
    both.spacing = 1.0;
    text = both;
  }
  [parts addObject:text];
  UIStackView* line = [[[UIStackView alloc] initWithArrangedSubviews:parts] autorelease];
  line.alignment = UIStackViewAlignmentCenter;
  line.spacing = 8.0;
  return line;
}

- (UIView*)newViewForRow:(XeniaIOSDisplayRow*)row index:(NSInteger)index large:(BOOL)large {
  if (row.kind == XeniaIOSDisplayRowKindHeading) {
    UILabel* heading = [self labelWithText:row.title
                                     style:UIFontTextStyleFootnote
                                      size:13.0
                                    weight:UIFontWeightSemibold
                                     color:[XeniaTheme textSecondary]];
    heading.accessibilityTraits = UIAccessibilityTraitHeader;
    UIView* wrap = [[[UIView alloc] init] autorelease];
    heading.translatesAutoresizingMaskIntoConstraints = NO;
    [wrap addSubview:heading];
    [NSLayoutConstraint activateConstraints:@[
      [heading.topAnchor constraintEqualToAnchor:wrap.topAnchor constant:8.0],
      [heading.bottomAnchor constraintEqualToAnchor:wrap.bottomAnchor constant:-2.0],
      [heading.leadingAnchor constraintEqualToAnchor:wrap.leadingAnchor constant:4.0],
      [heading.trailingAnchor constraintEqualToAnchor:wrap.trailingAnchor],
    ]];
    return wrap;
  }

  XeniaIOSDisplayCard* card = [[[XeniaIOSDisplayCard alloc] init] autorelease];
  card.tag = index;
  card.layer.cornerRadius = 12.0;
  card.layer.cornerCurve = kCACornerCurveContinuous;
  card.alpha = row.enabled ? 1.0 : 0.4;
  card.enabled = row.enabled;
  [card.heightAnchor constraintGreaterThanOrEqualToConstant:kRowMinHeight].active = YES;
  UIView* title = [self titleViewForRow:row];
  title.userInteractionEnabled = NO;
  UIStackView* content = nil;

  if (row.kind == XeniaIOSDisplayRowKindChoice) {
    UIStackView* chips = [[[UIStackView alloc] init] autorelease];
    chips.axis = large || row.options.count > 4 ? UILayoutConstraintAxisVertical
                                                : UILayoutConstraintAxisHorizontal;
    chips.distribution = UIStackViewDistributionFillEqually;
    chips.spacing = 6.0;
    NSInteger option_index = 0;
    for (NSString* option in row.options) {
      const BOOL selected = option_index == row.selected;
      UIButtonConfiguration* config = selected ? [UIButtonConfiguration filledButtonConfiguration]
                                               : [UIButtonConfiguration plainButtonConfiguration];
      config.title = option;
      config.baseForegroundColor = selected ? [UIColor blackColor] : [XeniaTheme textPrimary];
      config.baseBackgroundColor =
          selected ? [UIColor whiteColor] : [UIColor colorWithWhite:1.0 alpha:0.08];
      config.background.cornerRadius = 10.0;
      config.cornerStyle = UIButtonConfigurationCornerStyleFixed;
      config.contentInsets = NSDirectionalEdgeInsetsMake(8, 4, 8, 4);
      config.titleLineBreakMode = NSLineBreakByTruncatingTail;
      UIButton* chip = [UIButton buttonWithConfiguration:config primaryAction:nil];
      xe_apply_button_title_font(chip, UIFontTextStyleFootnote, 13.0, UIFontWeightSemibold);
      chip.titleLabel.adjustsFontSizeToFitWidth = YES;
      chip.titleLabel.minimumScaleFactor = 0.7;
      [chip setContentCompressionResistancePriority:UILayoutPriorityDefaultLow
                                            forAxis:UILayoutConstraintAxisHorizontal];
      chip.tag = index * 100 + option_index;
      chip.accessibilityLabel = option;
      chip.accessibilityTraits |= selected ? UIAccessibilityTraitSelected : 0;
      [chip.heightAnchor constraintGreaterThanOrEqualToConstant:36.0].active = YES;
      [chip addTarget:self
                    action:@selector(chipPressed:)
          forControlEvents:UIControlEventTouchUpInside];
      [chips addArrangedSubview:chip];
      ++option_index;
    }
    content = [[[UIStackView alloc] initWithArrangedSubviews:@[ title, chips ]] autorelease];
    content.axis = UILayoutConstraintAxisVertical;
    content.spacing = 8.0;
    content.layoutMargins = UIEdgeInsetsMake(10, 14, 10, 14);
  } else if (row.kind == XeniaIOSDisplayRowKindSwitch) {
    UISwitch* toggle = [[[UISwitch alloc] init] autorelease];
    toggle.onTintColor = [XeniaTheme accent];
    toggle.on = row.on;
    toggle.userInteractionEnabled = NO;
    toggle.isAccessibilityElement = NO;
    [toggle setContentHuggingPriority:UILayoutPriorityRequired
                              forAxis:UILayoutConstraintAxisHorizontal];
    [toggle setContentCompressionResistancePriority:UILayoutPriorityRequired
                                            forAxis:UILayoutConstraintAxisHorizontal];
    content = [[[UIStackView alloc] initWithArrangedSubviews:@[ title, toggle ]] autorelease];
    content.alignment = UIStackViewAlignmentCenter;
    content.spacing = 10.0;
    content.layoutMargins = UIEdgeInsetsMake(8, 14, 8, 14);
    card.accessibilityTraits = UIAccessibilityTraitButton | UIAccessibilityTraitToggleButton;
    card.accessibilityValue = row.on ? NSLocalizedString(@"On", @"VoiceOver value of a switch")
                                     : NSLocalizedString(@"Off", @"VoiceOver value of a switch");
    [card addTarget:self
                  action:@selector(cardPressed:)
        forControlEvents:UIControlEventTouchUpInside];
  } else {
    UIImageView* chevron = [[[UIImageView alloc]
        initWithImage:[UIImage systemImageNamed:@"chevron.right"]] autorelease];
    chevron.tintColor = [XeniaTheme textSecondary];
    chevron.preferredSymbolConfiguration =
        [UIImageSymbolConfiguration configurationWithTextStyle:UIFontTextStyleFootnote];
    [chevron setContentHuggingPriority:UILayoutPriorityRequired
                               forAxis:UILayoutConstraintAxisHorizontal];
    content = [[[UIStackView alloc] initWithArrangedSubviews:@[ title, chevron ]] autorelease];
    content.alignment = UIStackViewAlignmentCenter;
    content.spacing = 10.0;
    content.layoutMargins = UIEdgeInsetsMake(8, 14, 8, 14);
    card.accessibilityTraits = UIAccessibilityTraitButton;
    [card addTarget:self
                  action:@selector(cardPressed:)
        forControlEvents:UIControlEventTouchUpInside];
  }
  content.layoutMarginsRelativeArrangement = YES;
  content.translatesAutoresizingMaskIntoConstraints = NO;
  // Choice chips take the touches; the card is the touch target for the other rows.
  content.userInteractionEnabled = row.kind == XeniaIOSDisplayRowKindChoice;
  [card addSubview:content];
  [NSLayoutConstraint activateConstraints:@[
    [content.topAnchor constraintEqualToAnchor:card.topAnchor],
    [content.bottomAnchor constraintEqualToAnchor:card.bottomAnchor],
    [content.leadingAnchor constraintEqualToAnchor:card.leadingAnchor],
    [content.trailingAnchor constraintEqualToAnchor:card.trailingAnchor],
  ]];
  if (row.kind == XeniaIOSDisplayRowKindChoice) {
    // VoiceOver reaches each choice; the card itself only groups them.
    card.isAccessibilityElement = NO;
    card.accessibilityContainerType = UIAccessibilityContainerTypeSemanticGroup;
    card.accessibilityLabel = row.title;
  } else {
    card.isAccessibilityElement = YES;
    card.accessibilityLabel = row.subtitle.length
                                  ? [NSString stringWithFormat:@"%@, %@", row.title, row.subtitle]
                                  : row.title;
  }
  return card;
}

- (void)chipPressed:(UIButton*)chip {
  const NSInteger row_index = chip.tag / 100;
  const NSInteger option = chip.tag % 100;
  XeniaIOSDisplayRow* row = _rows[row_index];
  _focusedRow = row_index;
  if (option != row.selected && row.choiceHandler) {
    row.choiceHandler(option);
  }
}

- (void)cardPressed:(UIControl*)card {
  [self activateRow:card.tag];
}

- (void)activateRow:(NSInteger)index {
  if (![self isFocusable:index]) {
    return;
  }
  XeniaIOSDisplayRow* row = _rows[index];
  _focusedRow = index;
  switch (row.kind) {
    case XeniaIOSDisplayRowKindSwitch:
      if (row.switchHandler) {
        row.switchHandler(!row.on);
      }
      break;
    case XeniaIOSDisplayRowKindAction:
      if (row.actionHandler) {
        row.actionHandler();
      }
      break;
    case XeniaIOSDisplayRowKindChoice:
      if (row.options.count && row.choiceHandler) {
        row.choiceHandler((row.selected + 1) % (NSInteger)row.options.count);
      }
      break;
    default:
      break;
  }
}

- (void)setControllerFocusShown:(BOOL)shown {
  _controllerFocusShown = shown;
  [self applyFocus];
}
- (BOOL)controllerFocusShown {
  return _controllerFocusShown;
}

- (void)focusFirstRow {
  _focusedRow = -1;
  for (NSInteger i = 0; i < (NSInteger)_rows.count; ++i) {
    if ([self isFocusable:i]) {
      _focusedRow = i;
      break;
    }
  }
  [_scroll setContentOffset:CGPointZero animated:NO];
  [self applyFocus];
}

- (void)applyFocus {
  for (NSUInteger i = 0; i < _cards.count; ++i) {
    id card = _cards[i];
    if (![card isKindOfClass:[UIView class]]) {
      continue;
    }
    const BOOL focused = _controllerFocusShown && (NSInteger)i == _focusedRow;
    CALayer* layer = ((UIView*)card).layer;
    layer.borderWidth = focused ? 2.5 : 0.0;
    layer.borderColor = focused ? [XeniaTheme accent].CGColor : [UIColor clearColor].CGColor;
  }
  _backButton.layer.borderWidth = _controllerFocusShown && _focusedRow < 0 ? 2.5 : 0.0;
  _backButton.layer.borderColor = [XeniaTheme accent].CGColor;
  if (_controllerFocusShown && _focusedRow >= 0 && _focusedRow < (NSInteger)_cards.count &&
      [_cards[_focusedRow] isKindOfClass:[UIView class]]) {
    UIView* card = _cards[_focusedRow];
    [self layoutIfNeeded];
    [_scroll scrollRectToVisible:CGRectInset([card convertRect:card.bounds toView:_scroll], 0, -8.0)
                        animated:NO];
  }
}

- (void)moveFocus:(NSInteger)step {
  NSInteger next = _focusedRow;
  for (;;) {
    next += step;
    if (next < 0 || next >= (NSInteger)_rows.count) {
      return;
    }
    if ([self isFocusable:next]) {
      _focusedRow = next;
      return;
    }
  }
}

- (void)handleInput:(XeniaIOSDisplayPageInput)input {
  XeniaIOSDisplayRow* row = [self isFocusable:_focusedRow] ? _rows[_focusedRow] : nil;
  switch (input) {
    case XeniaIOSDisplayPageInputBack:
      [self backPressed:nil];
      return;
    case XeniaIOSDisplayPageInputUp:
      [self moveFocus:-1];
      break;
    case XeniaIOSDisplayPageInputDown:
      [self moveFocus:1];
      break;
    case XeniaIOSDisplayPageInputLeft:
    case XeniaIOSDisplayPageInputRight: {
      // Left and right change a choice, or turn a switch to the side they point.
      const NSInteger step = input == XeniaIOSDisplayPageInputLeft ? -1 : 1;
      if (row.kind == XeniaIOSDisplayRowKindChoice) {
        const NSInteger next = row.selected + step;
        if (next >= 0 && next < (NSInteger)row.options.count && row.choiceHandler) {
          row.choiceHandler(next);
        }
      } else if (row.kind == XeniaIOSDisplayRowKindSwitch && row.switchHandler &&
                 row.on != (step > 0)) {
        row.switchHandler(step > 0);
      }
      break;
    }
    case XeniaIOSDisplayPageInputAccept:
      if (row) {
        [self activateRow:_focusedRow];
      } else {
        [self backPressed:nil];
      }
      break;
  }
  [self applyFocus];
}

@end
