/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/launcher/ios_library_inspector_view.h"

#import "xenia/ui/ios/shared/ios_theme.h"
#import "xenia/ui/ios/shared/ios_theme_controls.h"

namespace {
// The art's band at the top, and how far the cover reaches up into it.
constexpr CGFloat kArtHeight = 150.0;
constexpr CGFloat kCoverRise = 58.0;
constexpr CGFloat kCoverWidth = 74.0;
// Covers are 219 by 300, as on the grid.
constexpr CGFloat kCoverAspect = 300.0 / 219.0;
constexpr CGFloat kMargin = 16.0;
constexpr CGFloat kButtonHeight = 32.0;
}  // namespace

@implementation XeniaLibraryInspectorView {
  UIVisualEffectView* _glass;
  UIView* _edge;
  UIImageView* _art;
  CAGradientLayer* _artFade;
  UIImageView* _cover;
  UILabel* _title;
  UILabel* _detail;
  XeniaPaddedLabel* _status;
  UIButton* _playButton;
  UIButton* _moreButton;
  UIButton* _discButton;
  NSLayoutConstraint* _playToMore;
  NSLayoutConstraint* _playToDisc;
  UISegmentedControl* _tabs;
  UIView* _contentView;
  void (^_tabChangedHandler)(XeniaLibraryInspectorTab tab);
}

@synthesize contentView = _contentView;
@synthesize playButton = _playButton;
@synthesize moreButton = _moreButton;
@synthesize tabChangedHandler = _tabChangedHandler;

- (instancetype)initWithFrame:(CGRect)frame {
  if (!(self = [super initWithFrame:frame])) {
    return nil;
  }
  // Over the game's dimmed art in either appearance, so its text and controls are the dark ones.
  self.overrideUserInterfaceStyle = UIUserInterfaceStyleDark;
  self.clipsToBounds = YES;

  _glass = [[UIVisualEffectView alloc]
      initWithEffect:[UIBlurEffect effectWithStyle:UIBlurEffectStyleSystemThinMaterialDark]];
  _glass.translatesAutoresizingMaskIntoConstraints = NO;
  [self addSubview:_glass];
  UIView* glass = _glass.contentView;
  // A dark hairline where the panel meets the grid.
  _edge = [[UIView alloc] init];
  _edge.translatesAutoresizingMaskIntoConstraints = NO;
  _edge.backgroundColor = [UIColor colorWithWhite:0.0 alpha:0.45];
  [self addSubview:_edge];

  _art = [[UIImageView alloc] init];
  _art.translatesAutoresizingMaskIntoConstraints = NO;
  _art.contentMode = UIViewContentModeScaleAspectFill;
  _art.clipsToBounds = YES;
  _art.isAccessibilityElement = NO;
  // The art fades into the glass instead of ending at an edge.
  _artFade = [[CAGradientLayer layer] retain];
  _artFade.colors = @[
    (id)UIColor.blackColor.CGColor, (id)UIColor.blackColor.CGColor,
    (id)UIColor.clearColor.CGColor
  ];
  _artFade.locations = @[ @0.0, @0.25, @1.0 ];
  _art.layer.mask = _artFade;
  [glass addSubview:_art];

  _cover = [[UIImageView alloc] init];
  _cover.translatesAutoresizingMaskIntoConstraints = NO;
  _cover.contentMode = UIViewContentModeScaleAspectFill;
  _cover.clipsToBounds = YES;
  _cover.layer.cornerRadius = 6.0;
  _cover.layer.cornerCurve = kCACornerCurveContinuous;
  _cover.layer.borderWidth = 0.5;
  _cover.layer.borderColor = [UIColor colorWithWhite:1.0 alpha:0.18].CGColor;
  _cover.backgroundColor = [UIColor colorWithWhite:1.0 alpha:0.08];
  _cover.isAccessibilityElement = NO;
  // Its shadow on a view of its own: the cover clips its corners.
  UIView* cover_shadow = [[[UIView alloc] init] autorelease];
  cover_shadow.translatesAutoresizingMaskIntoConstraints = NO;
  cover_shadow.layer.shadowColor = UIColor.blackColor.CGColor;
  cover_shadow.layer.shadowOpacity = 0.6f;
  cover_shadow.layer.shadowRadius = 8.0f;
  cover_shadow.layer.shadowOffset = CGSizeMake(0.0, 4.0);
  [cover_shadow addSubview:_cover];
  [glass addSubview:cover_shadow];

  _title = [[UILabel alloc] init];
  _title.font = [UIFont systemFontOfSize:17.0 weight:UIFontWeightSemibold];
  _title.textColor = UIColor.whiteColor;
  _title.numberOfLines = 2;
  _title.accessibilityTraits = UIAccessibilityTraitHeader;
  _detail = [[UILabel alloc] init];
  _detail.font = [UIFont systemFontOfSize:11.0];
  _detail.textColor = [UIColor secondaryLabelColor];
  _detail.numberOfLines = 2;
  _status = [[XeniaPaddedLabel alloc] init];
  _status.padding = UIEdgeInsetsMake(1.0, 6.0, 1.0, 6.0);
  _status.font = [UIFont systemFontOfSize:10.0 weight:UIFontWeightSemibold];
  _status.layer.cornerRadius = 4.0;
  _status.layer.masksToBounds = YES;
  UIStackView* text =
      [[[UIStackView alloc] initWithArrangedSubviews:@[ _title, _detail, _status ]] autorelease];
  text.translatesAutoresizingMaskIntoConstraints = NO;
  text.axis = UILayoutConstraintAxisVertical;
  text.alignment = UIStackViewAlignmentLeading;
  text.spacing = 2.0;
  [text setCustomSpacing:5.0 afterView:_detail];
  [glass addSubview:text];

  // Play: the panel's default action, a wide blue button; ⋯ beside it has the game's menu.
  UIButtonConfiguration* play = [UIButtonConfiguration filledButtonConfiguration];
  play.title = NSLocalizedString(@"Play", @"launcher overlay view: Continue Playing button");
  play.image = [UIImage systemImageNamed:@"play.fill"
                       withConfiguration:[UIImageSymbolConfiguration
                                             configurationWithPointSize:11.0
                                                                 weight:UIImageSymbolWeightBold]];
  play.imagePadding = 6.0;
  play.baseBackgroundColor = [UIColor systemBlueColor];
  play.baseForegroundColor = UIColor.whiteColor;
  play.cornerStyle = UIButtonConfigurationCornerStyleFixed;
  play.background.cornerRadius = 8.0;
  play.titleTextAttributesTransformer = ^NSDictionary<NSAttributedStringKey, id>*(
      NSDictionary<NSAttributedStringKey, id>* attributes) {
    NSMutableDictionary* updated = [[attributes mutableCopy] autorelease];
    updated[NSFontAttributeName] = [UIFont systemFontOfSize:13.0 weight:UIFontWeightSemibold];
    return updated;
  };
  _playButton = [xe_make_custom_button(play, nil) retain];
  _playButton.translatesAutoresizingMaskIntoConstraints = NO;

  UIButtonConfiguration* more = [UIButtonConfiguration filledButtonConfiguration];
  more.image = [UIImage systemImageNamed:@"ellipsis"
                       withConfiguration:[UIImageSymbolConfiguration
                                             configurationWithPointSize:13.0
                                                                 weight:UIImageSymbolWeightSemibold]];
  more.baseBackgroundColor = [UIColor colorWithWhite:1.0 alpha:0.1];
  more.baseForegroundColor = [UIColor colorWithWhite:1.0 alpha:0.85];
  more.cornerStyle = UIButtonConfigurationCornerStyleFixed;
  more.background.cornerRadius = 8.0;
  // The symbol alone, centred in the square: no insets or pull-down mark to push it aside.
  more.contentInsets = NSDirectionalEdgeInsetsZero;
  more.indicator = UIButtonConfigurationIndicatorNone;
  _moreButton = [xe_make_custom_button(more, nil) retain];
  _moreButton.translatesAutoresizingMaskIntoConstraints = NO;
  _moreButton.showsMenuAsPrimaryAction = YES;
  _moreButton.accessibilityLabel = NSLocalizedString(@"More", @"game page: more button");
  _moreButton.toolTip = _moreButton.accessibilityLabel;
  _moreButton.contentHorizontalAlignment = UIControlContentHorizontalAlignmentCenter;
  _moreButton.contentVerticalAlignment = UIControlContentVerticalAlignmentCenter;
  // The disc pop-up, as ⋯ but with its name and a pull-down mark.
  UIButtonConfiguration* disc = [UIButtonConfiguration filledButtonConfiguration];
  disc.title = NSLocalizedString(@"Disc", @"Mac Library panel: pop-up that plays a chosen disc");
  disc.image = [UIImage systemImageNamed:@"chevron.down"
                       withConfiguration:[UIImageSymbolConfiguration
                                             configurationWithPointSize:9.0
                                                                 weight:UIImageSymbolWeightBold]];
  disc.imagePlacement = NSDirectionalRectEdgeTrailing;
  disc.imagePadding = 5.0;
  disc.baseBackgroundColor = [UIColor colorWithWhite:1.0 alpha:0.1];
  disc.baseForegroundColor = [UIColor colorWithWhite:1.0 alpha:0.85];
  disc.cornerStyle = UIButtonConfigurationCornerStyleFixed;
  disc.background.cornerRadius = 8.0;
  disc.contentInsets = NSDirectionalEdgeInsetsMake(0.0, 10.0, 0.0, 10.0);
  disc.indicator = UIButtonConfigurationIndicatorNone;
  disc.titleTextAttributesTransformer = play.titleTextAttributesTransformer;
  _discButton = [xe_make_custom_button(disc, nil) retain];
  _discButton.translatesAutoresizingMaskIntoConstraints = NO;
  _discButton.showsMenuAsPrimaryAction = YES;
  _discButton.hidden = YES;
  _discButton.accessibilityLabel =
      NSLocalizedString(@"Play a Disc", @"Mac Library panel: the disc pop-up's spoken name");
  _discButton.toolTip = _discButton.accessibilityLabel;
  [_discButton setContentHuggingPriority:UILayoutPriorityRequired
                                 forAxis:UILayoutConstraintAxisHorizontal];
  [_discButton setContentCompressionResistancePriority:UILayoutPriorityRequired
                                               forAxis:UILayoutConstraintAxisHorizontal];
  [glass addSubview:_playButton];
  [glass addSubview:_discButton];
  [glass addSubview:_moreButton];
  _playToMore = [[_moreButton.leadingAnchor constraintEqualToAnchor:_playButton.trailingAnchor
                                                           constant:8.0] retain];
  _playToDisc = [[_discButton.leadingAnchor constraintEqualToAnchor:_playButton.trailingAnchor
                                                           constant:8.0] retain];

  _tabs = [[UISegmentedControl alloc] initWithItems:@[
    NSLocalizedString(@"Patches", @"Mac Library panel: tab"),
    NSLocalizedString(@"Settings", @"Mac Library panel: tab"),
    NSLocalizedString(@"Content", @"Mac Library panel: tab"),
    NSLocalizedString(@"Online", @"Mac Library panel: tab"),
  ]];
  _tabs.translatesAutoresizingMaskIntoConstraints = NO;
  _tabs.selectedSegmentIndex = 0;
  [_tabs addTarget:self action:@selector(tabPicked:) forControlEvents:UIControlEventValueChanged];
  [glass addSubview:_tabs];

  _contentView = [[UIView alloc] init];
  _contentView.translatesAutoresizingMaskIntoConstraints = NO;
  // A page scrolled up goes under the tabs' edge, never over the tabs.
  _contentView.clipsToBounds = YES;
  [glass addSubview:_contentView];

  [NSLayoutConstraint activateConstraints:@[
    [_glass.topAnchor constraintEqualToAnchor:self.topAnchor],
    [_glass.leadingAnchor constraintEqualToAnchor:self.leadingAnchor],
    [_glass.trailingAnchor constraintEqualToAnchor:self.trailingAnchor],
    [_glass.bottomAnchor constraintEqualToAnchor:self.bottomAnchor],
    [_edge.topAnchor constraintEqualToAnchor:self.topAnchor],
    [_edge.bottomAnchor constraintEqualToAnchor:self.bottomAnchor],
    [_edge.leadingAnchor constraintEqualToAnchor:self.leadingAnchor],
    [_edge.widthAnchor constraintEqualToConstant:1.0],

    [_art.topAnchor constraintEqualToAnchor:glass.topAnchor],
    [_art.leadingAnchor constraintEqualToAnchor:glass.leadingAnchor],
    [_art.trailingAnchor constraintEqualToAnchor:glass.trailingAnchor],
    [_art.heightAnchor constraintEqualToConstant:kArtHeight],

    [cover_shadow.topAnchor constraintEqualToAnchor:glass.topAnchor
                                           constant:kArtHeight - kCoverRise],
    [cover_shadow.leadingAnchor constraintEqualToAnchor:glass.leadingAnchor constant:kMargin],
    [cover_shadow.widthAnchor constraintEqualToConstant:kCoverWidth],
    [cover_shadow.heightAnchor constraintEqualToConstant:round(kCoverWidth * kCoverAspect)],
    [_cover.topAnchor constraintEqualToAnchor:cover_shadow.topAnchor],
    [_cover.leadingAnchor constraintEqualToAnchor:cover_shadow.leadingAnchor],
    [_cover.trailingAnchor constraintEqualToAnchor:cover_shadow.trailingAnchor],
    [_cover.bottomAnchor constraintEqualToAnchor:cover_shadow.bottomAnchor],

    [text.leadingAnchor constraintEqualToAnchor:cover_shadow.trailingAnchor constant:12.0],
    [text.trailingAnchor constraintLessThanOrEqualToAnchor:glass.trailingAnchor
                                                  constant:-kMargin],
    [text.bottomAnchor constraintEqualToAnchor:cover_shadow.bottomAnchor],

    [_playButton.topAnchor constraintEqualToAnchor:cover_shadow.bottomAnchor constant:14.0],
    [_playButton.leadingAnchor constraintEqualToAnchor:glass.leadingAnchor constant:kMargin],
    [_playButton.heightAnchor constraintEqualToConstant:kButtonHeight],
    _playToMore,
    [_discButton.trailingAnchor constraintEqualToAnchor:_moreButton.leadingAnchor constant:-8.0],
    [_discButton.centerYAnchor constraintEqualToAnchor:_playButton.centerYAnchor],
    [_discButton.heightAnchor constraintEqualToConstant:kButtonHeight],
    [_moreButton.trailingAnchor constraintEqualToAnchor:glass.trailingAnchor constant:-kMargin],
    [_moreButton.centerYAnchor constraintEqualToAnchor:_playButton.centerYAnchor],
    [_moreButton.widthAnchor constraintEqualToConstant:kButtonHeight],
    [_moreButton.heightAnchor constraintEqualToConstant:kButtonHeight],

    [_tabs.topAnchor constraintEqualToAnchor:_playButton.bottomAnchor constant:14.0],
    [_tabs.leadingAnchor constraintEqualToAnchor:glass.leadingAnchor constant:kMargin],
    [_tabs.trailingAnchor constraintEqualToAnchor:glass.trailingAnchor constant:-kMargin],

    [_contentView.topAnchor constraintEqualToAnchor:_tabs.bottomAnchor constant:4.0],
    [_contentView.leadingAnchor constraintEqualToAnchor:glass.leadingAnchor],
    [_contentView.trailingAnchor constraintEqualToAnchor:glass.trailingAnchor],
    [_contentView.bottomAnchor constraintEqualToAnchor:glass.bottomAnchor],
  ]];
  return self;
}

- (void)dealloc {
  [_glass release];
  [_edge release];
  [_art release];
  [_artFade release];
  [_cover release];
  [_title release];
  [_detail release];
  [_status release];
  [_playButton release];
  [_moreButton release];
  [_discButton release];
  [_playToMore release];
  [_playToDisc release];
  [_tabs release];
  [_contentView release];
  [_tabChangedHandler release];
  [super dealloc];
}

- (void)layoutSubviews {
  [super layoutSubviews];
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  _artFade.frame = _art.bounds;
  [CATransaction commit];
}

- (XeniaLibraryInspectorTab)selectedTab {
  return XeniaLibraryInspectorTab(MAX(_tabs.selectedSegmentIndex, (NSInteger)0));
}

- (void)setSelectedTab:(XeniaLibraryInspectorTab)tab {
  _tabs.selectedSegmentIndex = tab;
}

- (void)tabPicked:(UISegmentedControl*)__unused sender {
  if (_tabChangedHandler) {
    _tabChangedHandler(self.selectedTab);
  }
}

- (void)showTitle:(NSString*)title
           detail:(NSString*)detail
           status:(NSString*)status
      statusColor:(UIColor*)statusColor
             tabs:(BOOL)tabs {
  _title.text = title;
  _detail.text = detail;
  _detail.hidden = detail.length == 0;
  _status.hidden = status.length == 0;
  if (status.length) {
    UIColor* color = statusColor ?: [UIColor secondaryLabelColor];
    _status.text = [status uppercaseStringWithLocale:[NSLocale currentLocale]];
    _status.textColor = color;
    _status.backgroundColor = [color colorWithAlphaComponent:0.2];
  }
  _tabs.hidden = !tabs;
  _contentView.hidden = !tabs;
  _playButton.accessibilityLabel = title.length
                                       ? [NSString stringWithFormat:NSLocalizedString(
                                                                        @"Play %@",
                                                                        @"launcher overlay view: "
                                                                        @"accessibility label; %@ "
                                                                        @"is the game"),
                                                                    title]
                                       : nil;
}

- (void)setArt:(UIImage*)art {
  if (art == _art.image) {
    return;
  }
  if (_art.window && _art.image) {
    [UIView transitionWithView:_art
                      duration:0.3
                       options:UIViewAnimationOptionTransitionCrossDissolve |
                               UIViewAnimationOptionAllowUserInteraction
                    animations:^{
                      _art.image = art;
                    }
                    completion:nil];
  } else {
    _art.image = art;
  }
}

- (void)setDiscMenu:(UIMenu*)menu {
  _discButton.menu = menu;
  const BOOL shown = menu != nil;
  if (_discButton.hidden == !shown) {
    return;
  }
  _discButton.hidden = !shown;
  _playToMore.active = !shown;
  _playToDisc.active = shown;
}

- (void)setCover:(UIImage*)cover {
  _cover.image = cover;
}

- (BOOL)showsNothing {
  return _glass.contentView.hidden;
}

- (void)setShowsNothing:(BOOL)showsNothing {
  _glass.contentView.hidden = showsNothing;
}

@end
