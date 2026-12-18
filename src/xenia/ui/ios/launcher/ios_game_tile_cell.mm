/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/launcher/ios_game_tile_cell.h"

#import "xenia/ui/ios/launcher/ios_patch_kinds.h"
#import "xenia/ui/ios/shared/ios_host_capabilities.h"

@interface XeniaGameTileCell ()
@property(nonatomic, strong) UIView* footerView;
@property(nonatomic, strong) UIStackView* metadataStackView;
// The title's box: a fixed tile width, its height the lines it shows. A name longer than the box
// scrolls inside it (see -updateTitleMarquee) instead of ending in "..." or growing the tile.
@property(nonatomic, strong) UIView* titleClipView;
// The title's trailing edge: pinned in the wrapped modes, free (the label keeps its full width)
// while the name scrolls.
@property(nonatomic, strong) NSLayoutConstraint* titleWrapTrailing;
// The title's last size, as a share of its text size, so -layoutSubviews only resets the font
// when the room, the name or the text size changed.
@property(nonatomic, assign) CGFloat appliedTitleScale;
// The text size the last scale was measured at; a Dynamic Type change invalidates it even when
// the line count stays the same.
@property(nonatomic, assign) CGFloat appliedTitleBaseSize;
// The width the scrolling label has to travel, so a layout pass that changes nothing does not
// restart the scroll.
@property(nonatomic, assign) CGFloat marqueeDistance;
// How the label is set now: one line that scrolls, or two (three at accessibility sizes) that
// wrap. A trait or width change makes -layoutSubviews set it again.
@property(nonatomic, assign) BOOL titleLabelScrolls;
@property(nonatomic, assign) NSInteger titleLabelLineCount;
@end

namespace {
// The cover's corners, as in the mockups' grid.
constexpr CGFloat kCoverRadius = 8.0;

// A chip at the foot of a Mac's cover: 10-pt bold text or a symbol in |color|, on a dark blur with
// a thin outline of the same colour.
UIView* NewPatchChip(UIColor* color, NSString* text, NSString* symbol) {
  UIVisualEffectView* chip = [[[UIVisualEffectView alloc]
      initWithEffect:[UIBlurEffect effectWithStyle:UIBlurEffectStyleSystemUltraThinMaterialDark]]
      autorelease];
  chip.translatesAutoresizingMaskIntoConstraints = NO;
  chip.backgroundColor = [UIColor colorWithWhite:0.0 alpha:0.55];
  chip.layer.cornerRadius = 9.0;
  chip.layer.cornerCurve = kCACornerCurveContinuous;
  chip.layer.borderWidth = 1.0;
  chip.layer.borderColor = [color colorWithAlphaComponent:0.4].CGColor;
  chip.clipsToBounds = YES;
  UIView* mark = nil;
  if (symbol) {
    UIImageView* image = [[[UIImageView alloc]
        initWithImage:[UIImage systemImageNamed:symbol
                              withConfiguration:[UIImageSymbolConfiguration
                                                    configurationWithPointSize:10.0
                                                                        weight:
                                                                            UIImageSymbolWeightBold]]]
        autorelease];
    image.tintColor = color;
    image.contentMode = UIViewContentModeCenter;
    mark = image;
  } else {
    UILabel* label = [[[UILabel alloc] init] autorelease];
    label.text = text;
    label.font = [UIFont monospacedDigitSystemFontOfSize:10.0 weight:UIFontWeightBold];
    label.textColor = color;
    mark = label;
  }
  mark.translatesAutoresizingMaskIntoConstraints = NO;
  [chip.contentView addSubview:mark];
  const CGFloat inset = symbol ? 5.0 : 6.0;
  [NSLayoutConstraint activateConstraints:@[
    [chip.heightAnchor constraintEqualToConstant:18.0],
    [mark.leadingAnchor constraintEqualToAnchor:chip.contentView.leadingAnchor constant:inset],
    [mark.trailingAnchor constraintEqualToAnchor:chip.contentView.trailingAnchor constant:-inset],
    [mark.centerYAnchor constraintEqualToAnchor:chip.contentView.centerYAnchor],
  ]];
  return chip;
}
}  // namespace

@implementation XeniaGameTileCell {
  XeniaPatchChips* _patchChips;
  UIStackView* _chipStack;
  // The pointer's look: a light wash over the cover and a play button in a dark circle.
  UIView* _pointerWash;
  UIVisualEffectView* _pointerPlay;
}

- (void)playClicked:(UITapGestureRecognizer*)click {
  if (click.state == UIGestureRecognizerStateRecognized && _playHandler) {
    _playHandler(self);
  }
}

- (void)dealloc {
  [_patchChips release];
  [_chipStack release];
  [_pointerWash release];
  [_pointerPlay release];
  [_playHandler release];
  [super dealloc];
}

- (XeniaPatchChips*)patchChips {
  return _patchChips;
}

// Fill screen, the frame rate a patch unlocks, and HD, in that order, or a damaged copy's warning
// alone; nothing for none.
- (void)setPatchChips:(XeniaPatchChips*)chips {
  if (chips == _patchChips) {
    return;
  }
  [_patchChips release];
  _patchChips = [chips retain];
  for (UIView* chip in _chipStack.arrangedSubviews) {
    [chip removeFromSuperview];
  }
  if (!chips || chips.empty) {
    _chipStack.hidden = YES;
    return;
  }
  if (!_chipStack) {
    _chipStack = [[UIStackView alloc] init];
    _chipStack.translatesAutoresizingMaskIntoConstraints = NO;
    _chipStack.axis = UILayoutConstraintAxisHorizontal;
    _chipStack.spacing = 4.0;
    _chipStack.userInteractionEnabled = NO;
    [self.cardView addSubview:_chipStack];
    [NSLayoutConstraint activateConstraints:@[
      [_chipStack.leadingAnchor constraintEqualToAnchor:self.cardView.leadingAnchor constant:6.0],
      [_chipStack.bottomAnchor constraintEqualToAnchor:self.cardView.bottomAnchor constant:-6.0],
      [_chipStack.trailingAnchor constraintLessThanOrEqualToAnchor:self.cardView.trailingAnchor
                                                          constant:-6.0],
    ]];
    if (xe_host_is_mac()) {
      // Clear of the disc count at the other corner of the foot (iPhone and iPad show the count
      // at the top).
      [_chipStack.trailingAnchor constraintLessThanOrEqualToAnchor:self.discBadge.leadingAnchor
                                                          constant:-4.0]
          .active = YES;
    }
  }
  _chipStack.hidden = NO;
  NSMutableArray<NSString*>* spoken = [NSMutableArray array];
  if (chips.copyDamaged) {
    [_chipStack addArrangedSubview:NewPatchChip([UIColor systemYellowColor], nil,
                                                @"exclamationmark.triangle.fill")];
    [spoken addObject:NSLocalizedString(@"Game file may be damaged",
                                        @"Library cover chip: the copy's game file doesn't "
                                        @"match its signature")];
    // Alone: the copy's patches can't be checked.
    _chipStack.accessibilityLabel = spoken.firstObject;
    return;
  }
  if (chips.fillsScreen) {
    [_chipStack addArrangedSubview:NewPatchChip(XeniaPatchKindColor(XeniaPatchKindScreen), nil,
                                                @"viewfinder")];
    [spoken addObject:NSLocalizedString(@"Fills the screen", @"Library cover chip (Mac)")];
  }
  if (chips.frameRate) {
    UIColor* green = XeniaPatchKindColor(XeniaPatchKindFrameRate);
    // An uncapped game names no rate: it goes as fast as the display shows frames.
    const NSInteger display_rate =
        (self.window.windowScene.screen ?: UIScreen.mainScreen).maximumFramesPerSecond;
    NSString* rate = chips.frameRate.length ? chips.frameRate
                     : display_rate > 0     ? [NSString stringWithFormat:@"%ld", (long)display_rate]
                                            : nil;
    [_chipStack addArrangedSubview:rate ? NewPatchChip(green, rate, nil)
                                        : NewPatchChip(green, nil, @"speedometer")];
    [spoken addObject:rate
                          ? [NSString stringWithFormat:NSLocalizedString(
                                                           @"Up to %@ frames a second",
                                                           @"Library cover chip (Mac); %@ is a "
                                                           @"number"),
                                                       rate]
                          : NSLocalizedString(@"Frame rate unlocked", @"Library cover chip (Mac)")];
  }
  if (chips.highResolution) {
    [_chipStack addArrangedSubview:NewPatchChip(XeniaPatchKindColor(XeniaPatchKindResolution),
                                                @"HD", nil)];
    [spoken addObject:NSLocalizedString(@"Renders above 720p", @"Library cover chip (Mac)")];
  }
  _chipStack.accessibilityLabel = [spoken componentsJoinedByString:@", "];
}

- (void)setPointerOver:(BOOL)pointerOver {
  if (_pointerOver == pointerOver) {
    return;
  }
  _pointerOver = pointerOver;
  if (pointerOver && !_pointerWash) {
    _pointerWash = [[UIView alloc] init];
    _pointerWash.translatesAutoresizingMaskIntoConstraints = NO;
    _pointerWash.userInteractionEnabled = NO;
    _pointerWash.backgroundColor = [UIColor colorWithWhite:0.0 alpha:0.18];
    // A light disc with a dark triangle, as Music and TV show Play over art.
    _pointerPlay = [[UIVisualEffectView alloc]
        initWithEffect:[UIBlurEffect effectWithStyle:UIBlurEffectStyleSystemUltraThinMaterialLight]];
    _pointerPlay.translatesAutoresizingMaskIntoConstraints = NO;
    // Clicking the button plays; elsewhere on the cover the click selects.
    [_pointerPlay addGestureRecognizer:[[[UITapGestureRecognizer alloc]
                                           initWithTarget:self
                                                   action:@selector(playClicked:)] autorelease]];
    _pointerPlay.backgroundColor = [UIColor colorWithWhite:1.0 alpha:0.78];
    _pointerPlay.layer.cornerRadius = 26.0;
    _pointerPlay.layer.cornerCurve = kCACornerCurveCircular;
    _pointerPlay.clipsToBounds = YES;
    UIImageView* play = [[[UIImageView alloc]
        initWithImage:[UIImage systemImageNamed:@"play.fill"
                              withConfiguration:[UIImageSymbolConfiguration
                                                    configurationWithPointSize:20.0
                                                                        weight:
                                                                            UIImageSymbolWeightBold]]]
        autorelease];
    play.tintColor = [UIColor colorWithWhite:0.08 alpha:1.0];
    play.translatesAutoresizingMaskIntoConstraints = NO;
    [_pointerPlay.contentView addSubview:play];
    [self.cardView insertSubview:_pointerWash aboveSubview:self.iconView];
    [self.cardView addSubview:_pointerPlay];
    [NSLayoutConstraint activateConstraints:@[
      [_pointerWash.topAnchor constraintEqualToAnchor:self.cardView.topAnchor],
      [_pointerWash.leadingAnchor constraintEqualToAnchor:self.cardView.leadingAnchor],
      [_pointerWash.trailingAnchor constraintEqualToAnchor:self.cardView.trailingAnchor],
      [_pointerWash.bottomAnchor constraintEqualToAnchor:self.cardView.bottomAnchor],
      [_pointerPlay.widthAnchor constraintEqualToConstant:52.0],
      [_pointerPlay.heightAnchor constraintEqualToConstant:52.0],
      [_pointerPlay.centerXAnchor constraintEqualToAnchor:self.cardView.centerXAnchor],
      [_pointerPlay.centerYAnchor constraintEqualToAnchor:self.cardView.centerYAnchor],
      // The triangle's weight sits left of its box; two points right reads as centred.
      [play.centerXAnchor constraintEqualToAnchor:_pointerPlay.contentView.centerXAnchor
                                         constant:2.0],
      [play.centerYAnchor constraintEqualToAnchor:_pointerPlay.contentView.centerYAnchor],
    ]];
  }
  _pointerWash.hidden = !pointerOver;
  _pointerPlay.hidden = !pointerOver;
}

- (instancetype)initWithFrame:(CGRect)frame {
  self = [super initWithFrame:frame];
  if (!self) {
    return nil;
  }
  // The cover on its own, with the title and status under it on the page, like
  // the Games app's library: no card behind the text.
  self.backgroundColor = [UIColor clearColor];
  self.contentView.backgroundColor = [UIColor clearColor];
  self.isAccessibilityElement = YES;
  self.accessibilityTraits = UIAccessibilityTraitButton;
  // Pointer: lift the tile under a trackpad or mouse pointer on iPad (and, below, a Mac).
  self.hoverStyle = [UIHoverStyle styleWithEffect:[UIHoverLiftEffect effect]
                                            shape:[UIShape rectShapeWithCornerRadius:kCoverRadius]];
  xe_add_hover_lift(self.contentView);

  // `cardView` is the cover: what a press dims and a long press lifts.
  self.cardView = [[UIView alloc] init];
  self.cardView.translatesAutoresizingMaskIntoConstraints = NO;
  self.cardView.backgroundColor = [XeniaTheme bgSurface2];
  self.cardView.layer.cornerRadius = kCoverRadius;
  self.cardView.layer.cornerCurve = kCACornerCurveContinuous;
  self.cardView.clipsToBounds = YES;
  [self.contentView addSubview:self.cardView];

  self.iconView = [[UIImageView alloc] init];
  self.iconView.translatesAutoresizingMaskIntoConstraints = NO;
  self.iconView.contentMode = UIViewContentModeScaleAspectFill;
  self.iconView.clipsToBounds = YES;
  if (xe_host_is_mac()) {
    // Mipmapped when a cover is drawn smaller than it was decoded (a window that shrank).
    self.iconView.layer.minificationFilter = kCAFilterTrilinear;
  }
  [self.cardView addSubview:self.iconView];

  // A hairline inside the cover's edge, so dark art keeps its shape on black.
  self.footerView = [[UIView alloc] init];
  self.footerView.translatesAutoresizingMaskIntoConstraints = NO;
  self.footerView.userInteractionEnabled = NO;
  self.footerView.layer.cornerRadius = kCoverRadius;
  self.footerView.layer.cornerCurve = kCACornerCurveContinuous;
  self.footerView.layer.borderWidth = 0.5;
  [self.cardView addSubview:self.footerView];

  self.contentTypePill = [[XeniaPaddedLabel alloc] init];
  self.contentTypePill.translatesAutoresizingMaskIntoConstraints = NO;
  self.contentTypePill.padding = UIEdgeInsetsZero;
  self.contentTypePill.textAlignment = NSTextAlignmentLeft;
  xe_apply_label_font(self.contentTypePill, UIFontTextStyleCaption1, 12.0, UIFontWeightRegular);
  self.contentTypePill.textColor = [XeniaTheme textMuted];
  self.contentTypePill.backgroundColor = [UIColor clearColor];
  self.contentTypePill.hidden = YES;
  [self.contentTypePill setContentHuggingPriority:UILayoutPriorityRequired
                                          forAxis:UILayoutConstraintAxisHorizontal];
  // The tag ("External") shows only on a tile with no status; -layoutSubviews hides it otherwise.
  self.contentTypePill.lineBreakMode = NSLineBreakByTruncatingTail;
  [self.contentTypePill setContentCompressionResistancePriority:UILayoutPriorityDefaultLow
                                                        forAxis:UILayoutConstraintAxisHorizontal];

  self.titleLabel = [[UILabel alloc] init];
  self.titleLabel.translatesAutoresizingMaskIntoConstraints = NO;
  xe_apply_label_font(self.titleLabel, UIFontTextStyleFootnote, 13.5, UIFontWeightSemibold);
  self.titleLabel.textColor = [XeniaTheme textPrimary];
  self.titleLabel.textAlignment = NSTextAlignmentLeft;
  // Two lines, as on Apple TV, so "Call of Duty: Black Ops" reads whole. A name too long for
  // those lines scrolls in one line instead (updateTitleMarquee), never truncating.
  self.titleLabel.numberOfLines = 2;
  self.titleLabel.lineBreakMode = NSLineBreakByTruncatingTail;
  self.titleLabel.allowsDefaultTighteningForTruncation = YES;
  [self.titleLabel setContentCompressionResistancePriority:UILayoutPriorityRequired
                                                   forAxis:UILayoutConstraintAxisVertical];
  self.titleClipView = [[UIView alloc] init];
  self.titleClipView.translatesAutoresizingMaskIntoConstraints = NO;
  self.titleClipView.clipsToBounds = YES;
  self.titleClipView.userInteractionEnabled = NO;
  [self.titleClipView addSubview:self.titleLabel];
  [self.contentView addSubview:self.titleClipView];

  self.compatPill = [[XeniaPaddedLabel alloc] init];
  self.compatPill.translatesAutoresizingMaskIntoConstraints = NO;
  self.compatPill.padding = UIEdgeInsetsZero;
  self.compatPill.textAlignment = NSTextAlignmentLeft;
  self.compatPill.backgroundColor = [UIColor clearColor];
  xe_apply_label_font(self.compatPill, UIFontTextStyleCaption1, 12.0, UIFontWeightRegular);
  self.compatPill.hidden = YES;
  [self.compatPill setContentHuggingPriority:UILayoutPriorityRequired
                                     forAxis:UILayoutConstraintAxisHorizontal];
  [self.compatPill setContentCompressionResistancePriority:UILayoutPriorityDefaultHigh + 10
                                                   forAxis:UILayoutConstraintAxisHorizontal];

  self.networkMark = [[UIImageView alloc]
      initWithImage:[UIImage
                         systemImageNamed:@"network"
                        withConfiguration:[UIImageSymbolConfiguration
                                              configurationWithTextStyle:UIFontTextStyleCaption1
                                                                   scale:UIImageSymbolScaleSmall]]];
  self.networkMark.tintColor = [UIColor secondaryLabelColor];
  self.networkMark.hidden = YES;
  [self.networkMark setContentHuggingPriority:UILayoutPriorityRequired
                                      forAxis:UILayoutConstraintAxisHorizontal];
  [self.networkMark setContentCompressionResistancePriority:UILayoutPriorityRequired
                                                    forAxis:UILayoutConstraintAxisHorizontal];

  self.metadataStackView = [[UIStackView alloc]
      initWithArrangedSubviews:@[ self.networkMark, self.compatPill, self.contentTypePill ]];
  self.metadataStackView.translatesAutoresizingMaskIntoConstraints = NO;
  self.metadataStackView.axis = UILayoutConstraintAxisHorizontal;
  self.metadataStackView.alignment = UIStackViewAlignmentCenter;
  self.metadataStackView.spacing = 8.0;
  [self.metadataStackView setCustomSpacing:4.0 afterView:self.networkMark];
  [self.metadataStackView setContentCompressionResistancePriority:UILayoutPriorityDefaultLow
                                                          forAxis:UILayoutConstraintAxisHorizontal];
  [self.contentView addSubview:self.metadataStackView];

  self.discBadge = [[XeniaPaddedLabel alloc] init];
  self.discBadge.translatesAutoresizingMaskIntoConstraints = NO;
  self.discBadge.padding = UIEdgeInsetsMake(2.0, 7.0, 2.0, 7.0);
  // A fixed size, like the art it sits on; the count is also in the tile's accessibility value.
  self.discBadge.font = [UIFont systemFontOfSize:11.0 weight:UIFontWeightSemibold];
  self.discBadge.layer.cornerRadius = ceil(self.discBadge.font.lineHeight + 4.0) / 2.0;
  self.discBadge.textColor = UIColor.whiteColor;
  self.discBadge.backgroundColor = [UIColor colorWithWhite:0.0 alpha:0.62];
  self.discBadge.layer.cornerCurve = kCACornerCurveContinuous;
  self.discBadge.layer.masksToBounds = YES;
  self.discBadge.hidden = YES;
  [self.cardView addSubview:self.discBadge];

  [self updateConfigurationUsingState:self.configurationState];

  // The title scrolls or wraps inside its clip box; the clip is the tile's width, and its height
  // is the label's own (one line while scrolling, two or three when wrapped).
  self.titleWrapTrailing =
      [self.titleLabel.trailingAnchor constraintEqualToAnchor:self.titleClipView.trailingAnchor];
  self.titleWrapTrailing.active = YES;
  [NSLayoutConstraint activateConstraints:@[
    [self.cardView.topAnchor constraintEqualToAnchor:self.contentView.topAnchor],
    [self.cardView.leadingAnchor constraintEqualToAnchor:self.contentView.leadingAnchor],
    [self.cardView.trailingAnchor constraintEqualToAnchor:self.contentView.trailingAnchor],
    [self.cardView.heightAnchor constraintEqualToAnchor:self.cardView.widthAnchor
                                             multiplier:300.0 / 219.0],
    [self.iconView.topAnchor constraintEqualToAnchor:self.cardView.topAnchor],
    [self.iconView.leadingAnchor constraintEqualToAnchor:self.cardView.leadingAnchor],
    [self.iconView.trailingAnchor constraintEqualToAnchor:self.cardView.trailingAnchor],
    [self.iconView.bottomAnchor constraintEqualToAnchor:self.cardView.bottomAnchor],
    [self.footerView.topAnchor constraintEqualToAnchor:self.cardView.topAnchor],
    [self.footerView.leadingAnchor constraintEqualToAnchor:self.cardView.leadingAnchor],
    [self.footerView.trailingAnchor constraintEqualToAnchor:self.cardView.trailingAnchor],
    [self.footerView.bottomAnchor constraintEqualToAnchor:self.cardView.bottomAnchor],
    [self.titleClipView.topAnchor constraintEqualToAnchor:self.cardView.bottomAnchor constant:7.0],
    [self.titleClipView.leadingAnchor constraintEqualToAnchor:self.contentView.leadingAnchor],
    [self.titleClipView.trailingAnchor constraintEqualToAnchor:self.contentView.trailingAnchor],
    [self.titleLabel.topAnchor constraintEqualToAnchor:self.titleClipView.topAnchor],
    [self.titleLabel.bottomAnchor constraintEqualToAnchor:self.titleClipView.bottomAnchor],
    [self.titleLabel.leadingAnchor constraintEqualToAnchor:self.titleClipView.leadingAnchor],
    [self.metadataStackView.topAnchor constraintEqualToAnchor:self.titleClipView.bottomAnchor
                                                     constant:1.0],
    [self.metadataStackView.leadingAnchor constraintEqualToAnchor:self.contentView.leadingAnchor],
    [self.metadataStackView.trailingAnchor
        constraintLessThanOrEqualToAnchor:self.contentView.trailingAnchor],
    [self.discBadge.trailingAnchor constraintEqualToAnchor:self.cardView.trailingAnchor
                                                  constant:-6.0],
  ]];
  if (xe_host_is_mac()) {
    // A Mac's covers keep their top band clear: the count sits at the foot, across from the
    // patch chips and in their style.
    self.discBadge.font = [UIFont systemFontOfSize:10.0 weight:UIFontWeightBold];
    self.discBadge.padding = UIEdgeInsetsMake(2.0, 6.0, 2.0, 6.0);
    self.discBadge.layer.cornerRadius = 9.0;
    self.discBadge.backgroundColor = [UIColor colorWithWhite:0.0 alpha:0.62];
    self.discBadge.layer.borderWidth = 1.0;
    self.discBadge.layer.borderColor = [UIColor colorWithWhite:1.0 alpha:0.3].CGColor;
    [NSLayoutConstraint activateConstraints:@[
      [self.discBadge.bottomAnchor constraintEqualToAnchor:self.cardView.bottomAnchor
                                                  constant:-6.0],
      [self.discBadge.heightAnchor constraintEqualToConstant:18.0],
    ]];
  } else {
    [self.discBadge.topAnchor constraintEqualToAnchor:self.cardView.topAnchor constant:6.0].active =
        YES;
  }
  return self;
}

- (void)prepareForReuse {
  [super prepareForReuse];
  [self.titleLabel.layer removeAnimationForKey:@"marquee"];
  self.titleLabel.transform = CGAffineTransformIdentity;
  self.marqueeDistance = 0.0;
  self.iconView.image = nil;
  self.titleLabel.text = @"";
  self.contentTypePill.text = @"";
  self.contentTypePill.hidden = YES;
  self.contentTypePill.backgroundColor = [UIColor clearColor];
  self.contentTypePill.layer.borderColor = [UIColor clearColor].CGColor;
  self.compatPill.text = @"";
  self.compatPill.hidden = YES;
  self.compatPill.backgroundColor = [UIColor clearColor];
  self.compatPill.layer.borderColor = [UIColor clearColor].CGColor;
  self.networkMark.hidden = YES;
  self.discBadge.text = @"";
  self.discBadge.hidden = YES;
  self.titleLabelScrolls = NO;
  self.titleLabelLineCount = 0;
  self.appliedTitleScale = 0.0;
  self.appliedTitleBaseSize = 0.0;
  self.transform = CGAffineTransformIdentity;
  self.contentView.transform = CGAffineTransformIdentity;
  self.accessibilityLabel = nil;
  self.accessibilityValue = nil;
  self.representedTitleId = 0;
  _controllerFocused = NO;
  self.patchChips = nil;
  self.pointerOver = NO;
  // Setting _controllerFocused directly bypassed -setControllerFocused:, so
  // request the configuration pass by hand to keep recycled cells looking
  // identical to fresh ones.
  [self setNeedsUpdateConfiguration];
}

// Long names scroll under the cover in one line; names that read whole in the two lines the tile
// has keep wrapping, so the library does not become a wall of moving text. The two lines are a
// name that needs a third wrapped line at this width.
- (BOOL)titleNeedsToScroll {
  if (UIContentSizeCategoryIsAccessibilityCategory(
          self.traitCollection.preferredContentSizeCategory)) {
    return NO;
  }
  // A moving line is hard to read for motion sensitivity and impossible to point at with
  // VoiceOver; there the name wraps, as many lines as the tile has.
  if (UIAccessibilityIsReduceMotionEnabled() || UIAccessibilityIsVoiceOverRunning()) {
    return NO;
  }
  const CGFloat width = CGRectGetWidth(self.titleClipView.bounds);
  NSString* title = self.titleLabel.text;
  if (width <= 0.0 || title.length == 0) {
    return NO;
  }
  UIFont* base = xe_scaled_system_font(UIFontTextStyleFootnote, 13.5, UIFontWeightSemibold);
  const CGRect box = [title boundingRectWithSize:CGSizeMake(width, CGFLOAT_MAX)
                                         options:NSStringDrawingUsesLineFragmentOrigin
                                      attributes:@{NSFontAttributeName : base}
                                         context:nil];
  return ceil(box.size.height) > ceil(base.lineHeight) * 2.0 + 1.0;
}

// A name is never broken mid-word: when its longest word is wider than the tile, the title's
// text size comes down (to 0.7 of itself) until that word fits on one line. The rest of the
// name still wraps at its spaces. A name that scrolls keeps its full size: it is the movement
// that reveals it, not a smaller face.
- (void)fitTitleToWidth {
  const CGFloat width = CGRectGetWidth(self.titleClipView.bounds);
  NSString* title = self.titleLabel.text;
  if (width <= 0.0 || title.length == 0) {
    return;
  }
  UIFont* base = xe_scaled_system_font(UIFontTextStyleFootnote, 13.5, UIFontWeightSemibold);
  CGFloat scale = 1.0;
  if (!self.titleLabelScrolls) {
    CGFloat widest = 0.0;
    NSCharacterSet* breaks = [NSCharacterSet whitespaceAndNewlineCharacterSet];
    for (NSString* word in [title componentsSeparatedByCharactersInSet:breaks]) {
      if (word.length) {
        widest = MAX(widest, ceil([word sizeWithAttributes:@{NSFontAttributeName : base}].width));
      }
    }
    scale = widest > 0.0 ? MIN(1.0, width / widest) : 1.0;
    scale = floor(MAX(scale, 0.7) * 20.0) / 20.0;
  }
  if (fabs(scale - self.appliedTitleScale) < 0.001) {
    return;
  }
  self.appliedTitleScale = scale;
  self.titleLabel.font = [base fontWithSize:floor(base.pointSize * scale * 2.0) / 2.0];
}

// A long name travels left until its end has been read, waits, and comes back: the tile keeps
// its one-line height and the name stays whole.
- (void)updateTitleMarquee {
  CALayer* layer = self.titleLabel.layer;
  const CGFloat clip_width = CGRectGetWidth(self.titleClipView.bounds);
  const CGFloat text_width =
      self.titleLabelScrolls
          ? ceil([self.titleLabel sizeThatFits:CGSizeMake(CGFLOAT_MAX, CGFLOAT_MAX)].width)
          : 0.0;
  const CGFloat distance = text_width - clip_width;
  if (!self.titleLabelScrolls || clip_width <= 0.0 || distance <= 1.0) {
    if (self.marqueeDistance != 0.0 || [layer animationForKey:@"marquee"]) {
      [layer removeAnimationForKey:@"marquee"];
      self.titleLabel.transform = CGAffineTransformIdentity;
      self.marqueeDistance = 0.0;
    }
    return;
  }
  if ([layer animationForKey:@"marquee"] && fabs(distance - self.marqueeDistance) < 0.5) {
    return;
  }
  self.marqueeDistance = distance;
  [layer removeAnimationForKey:@"marquee"];
  const CGFloat speed = 30.0;  // points a second: slow enough to read at a glance.
  const CGFloat travel = distance / speed;
  const CGFloat hold = 1.6;
  const CGFloat total = 2.0 * (hold + travel);
  CAKeyframeAnimation* marquee =
      [CAKeyframeAnimation animationWithKeyPath:@"transform.translation.x"];
  marquee.values = @[ @0.0, @0.0, @(-distance), @(-distance), @0.0 ];
  marquee.keyTimes = @[
    @0.0, @(hold / total), @((hold + travel) / total), @((hold + travel + hold) / total), @1.0
  ];
  marquee.timingFunctions = @[
    [CAMediaTimingFunction functionWithName:kCAMediaTimingFunctionLinear],
    [CAMediaTimingFunction functionWithName:kCAMediaTimingFunctionEaseInEaseOut],
    [CAMediaTimingFunction functionWithName:kCAMediaTimingFunctionLinear],
    [CAMediaTimingFunction functionWithName:kCAMediaTimingFunctionEaseInEaseOut]
  ];
  marquee.duration = total;
  marquee.repeatCount = HUGE_VALF;
  [layer addAnimation:marquee forKey:@"marquee"];
}

// The line count is decided from what this name needs at this width, so it follows the layout
// rather than the configuration alone.
- (void)updateTitleTextView {
  const BOOL accessibility = UIContentSizeCategoryIsAccessibilityCategory(
      self.traitCollection.preferredContentSizeCategory);
  // The system raises the base font with Dynamic Type even when the label's own font was set
  // here, so a new base invalidates the scale that was applied for the old one.
  const CGFloat base_size =
      xe_scaled_system_font(UIFontTextStyleFootnote, 13.5, UIFontWeightSemibold).pointSize;
  if (fabs(base_size - self.appliedTitleBaseSize) > 0.01) {
    self.appliedTitleBaseSize = base_size;
    self.appliedTitleScale = 0.0;
  }
  const BOOL scrolls = [self titleNeedsToScroll];
  const NSInteger lines = scrolls ? 1 : (accessibility ? 3 : 2);
  if (scrolls == self.titleLabelScrolls && lines == self.titleLabelLineCount) {
    return;
  }
  self.titleLabelScrolls = scrolls;
  self.titleLabelLineCount = lines;
  self.titleWrapTrailing.active = !scrolls;
  self.titleLabel.numberOfLines = lines;
  self.titleLabel.lineBreakMode = scrolls ? NSLineBreakByClipping : NSLineBreakByWordWrapping;
  self.appliedTitleScale = 0.0;
}

- (void)layoutSubviews {
  [super layoutSubviews];
  // The clip's width comes from this pass; the title's mode (wrap or scroll) then follows it, and
  // a reused cell may be switching from the other mode, so lay the label out again before the
  // scroll is measured. Without the second pass a reused cell keeps the old mode's label width.
  [self.contentView layoutIfNeeded];
  [self updateTitleTextView];
  [self fitTitleToWidth];
  [self.contentView layoutIfNeeded];
  [self updateTitleMarquee];
  // One line under the title: the status when there is one, otherwise the tag.
  const BOOL show_tag = self.contentTypePill.text.length && self.compatPill.hidden;
  if (self.contentTypePill.hidden == show_tag) {
    self.contentTypePill.hidden = !show_tag;
  }
}

- (void)setControllerFocused:(BOOL)controllerFocused {
  if (_controllerFocused == controllerFocused) {
    return;
  }
  _controllerFocused = controllerFocused;
  [self setNeedsUpdateConfiguration];
}

// Called by UIKit on every state change (focus, highlight, selection) and on
// trait changes, so the CGColor-backed border and shadow follow light/dark
// without a trait-change workaround. Colors are resolved against the state's
// trait collection because CGColor does not track appearance on its own.
- (void)updateConfigurationUsingState:(UICellConfigurationState*)state {
  [super updateConfigurationUsingState:state];
  UITraitCollection* traits = state.traitCollection;
  auto resolved = ^CGColorRef(UIColor* color) {
    return [color resolvedColorWithTraitCollection:traits].CGColor;
  };

  // Accessibility text sizes: a three-line title and stacked metadata.
  BOOL accessibilityText =
      UIContentSizeCategoryIsAccessibilityCategory(traits.preferredContentSizeCategory);
  // The title's line count follows the name's width at this size; the next layout sets it from
  // the new bounds and text size.
  self.titleLabelLineCount = 0;
  [self setNeedsLayout];
  self.metadataStackView.axis =
      accessibilityText ? UILayoutConstraintAxisVertical : UILayoutConstraintAxisHorizontal;
  self.metadataStackView.alignment =
      accessibilityText ? UIStackViewAlignmentLeading : UIStackViewAlignmentCenter;
  self.metadataStackView.spacing = accessibilityText ? 4.0 : 8.0;

  self.footerView.layer.borderColor =
      resolved([[XeniaTheme textPrimary] colorWithAlphaComponent:0.1]);
  // Controller focus: an accent ring around the cover. Keyboard focus gets the system's halo.
  const BOOL focused = self.controllerFocused;
  self.cardView.layer.borderWidth = focused ? 2.5f : 0.0f;
  self.cardView.layer.borderColor = focused ? resolved([XeniaTheme accent]) : nil;
  self.layer.zPosition = focused ? 1.0f : 0.0f;
  // Pressed look: dim the card slightly while the tile is highlighted.
  self.cardView.alpha = state.isHighlighted ? 0.85 : 1.0;
  self.contentTypePill.textColor = [XeniaTheme textMuted];
  self.contentTypePill.backgroundColor = [UIColor clearColor];
  self.contentTypePill.layer.borderColor = [UIColor clearColor].CGColor;
  self.compatPill.backgroundColor = [UIColor clearColor];
}

@end
