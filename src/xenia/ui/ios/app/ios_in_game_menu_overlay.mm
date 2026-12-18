/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/app/ios_in_game_menu_overlay.h"

#import <GameController/GameController.h>

#import "xenia/ui/ios/app/ios_display_page.h"
#import "xenia/ui/ios/app/ios_online_panel.h"
#import "xenia/ui/ios/launcher/ios_game_art.h"
#import "xenia/ui/ios/shared/ios_alert_actions.h"
#import "xenia/ui/ios/shared/ios_host_capabilities.h"
#import "xenia/ui/ios/shared/ios_live_social_bridge.h"
#import "xenia/ui/ios/app/ios_main_menu.h"
#import "xenia/ui/ios/shared/ios_microphone.h"
#import "xenia/ui/ios/shared/ios_system_link.h"
#import "xenia/ui/ios/shared/ios_theme.h"
#import "xenia/ui/ios/shared/ios_theme_controls.h"
#import "xenia/ui/ios/shared/ios_view_helpers.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "xenia/base/cvar.h"
#include "xenia/base/logging.h"
#include "xenia/ui/ios/settings/ios_config_storage.h"

DECLARE_uint32(volume);

@interface XeniaIOSInGameMenuOverlay ()
- (UIStackView*)newRowWithButtons:(NSArray<UIButton*>*)buttons;
- (void)applyMetricsCompact:(BOOL)compact;
- (void)openDisplayPage;
- (UIStackView*)newGridStack;
- (UIStackView*)newPaneStack;
- (NSArray<UIButton*>*)tileButtons;
- (NSArray<UIButton*>*)secondaryButtons;
- (void)updateHeader;
- (void)updateMicrophoneButton;
- (NSString*)pauseEmulatorTitle;
- (NSString*)pauseEmulatorHint;
- (NSString*)exitAccessibilityHint;
@end

namespace {

constexpr CGFloat kResumeHeight = 52.0;
constexpr CGFloat kResumeHeightCompact = 44.0;
constexpr CGFloat kTileHeight = 70.0;
constexpr CGFloat kTileHeightCompact = 54.0;
constexpr CGFloat kTileRadius = 20.0;
constexpr CGFloat kQuitRowHeight = 50.0;
constexpr CGFloat kQuitRowHeightCompact = 42.0;
constexpr CGFloat kPanelRadius = 34.0;
constexpr CGFloat kOnlinePanelGap = 12.0;
// The narrowest the menu gets to keep the Online panel beside it.
constexpr CGFloat kMenuWidthBesidePanel = 340.0;
// Between the small items of a row.
constexpr CGFloat kSmallSpacing = 4.0;
// The least a small item is wide (a touch target), and the least between two of them when each
// takes the width its name needs.
constexpr CGFloat kSmallMinWidth = 44.0;
constexpr CGFloat kSmallMinGap = 8.0;
// The room the small items may shrink their names into: down to this share of the text size.
constexpr CGFloat kTitleShrinkFloor = 0.8;

// How the small items (Achievements, Friends, Mic, Pause, Log) are laid out in a width: in equal
// columns (the approved look where they fit), or in rows where each takes the width its name
// needs, and the rows are balanced and centred.
struct SmallPlan {
  NSInteger rows = 1;
  NSInteger columns = 1;  // equal columns; the longest row's length when natural
  BOOL natural = NO;
  CGFloat scale = 1.0;  // of the name's text size, natural only
};

// Row lengths for items in a number of rows, as even as they go, the longer rows first: 3 + 2.
std::vector<NSUInteger> BalancedRows(NSUInteger count, NSInteger rows) {
  std::vector<NSUInteger> sizes;
  const NSUInteger row_count = std::max<NSInteger>(1, std::min<NSInteger>(rows, count));
  for (NSUInteger i = 0; i < row_count; ++i) {
    sizes.push_back(count / row_count + (i < count % row_count ? 1 : 0));
  }
  return sizes;
}

}  // namespace

@implementation XeniaIOSInGameMenuOverlay {
  UIView* _panel;
  UIVisualEffectView* _panelBackdrop;
  UIImageView* _coverView;
  UILabel* _titleLabel;
  UILabel* _subtitleLabel;
  UILabel* _thermalLabel;
  UIView* _systemLinkLabel;
  UIStackView* _contentStack;
  UIStackView* _headerStack;
  // The four tiles and the five small items, laid out in as many columns as fit; Resume and Quit
  // sit in the left pane beside them where the card is short and wide.
  UIStackView* _tileGrid;
  UIStackView* _secondaryGrid;
  UIStackView* _leftStack;
  UIStackView* _rightStack;
  UIView* _paneSpacer;
  UIScrollView* _scroll;
  NSInteger _tileColumns;
  NSInteger _secondaryColumns;
  NSInteger _arrangement;  // 0 sheet, 1 centered card, 2 two panes
  NSLayoutConstraint* _panelBottomConstraint;
  NSLayoutConstraint* _panelCenterYConstraint;
  NSLayoutConstraint* _leftWidthConstraint;
  NSLayoutConstraint* _scrollHeightConstraint;
  NSArray<NSLayoutConstraint*>* _tileHeightConstraints;
  NSLayoutConstraint* _panelLeadingConstraint;
  NSLayoutConstraint* _panelTrailingConstraint;
  NSLayoutConstraint* _panelMaxBottomConstraint;
  // The room the card may use: the window's safe area (not the game view's bounds), as a guide
  // whose edges are set from it in layoutSubviews.
  UILayoutGuide* _roomGuide;
  NSArray<NSLayoutConstraint*>* _roomConstraints;  // top, leading, bottom, trailing
  UIEdgeInsets _appliedRoomInsets;
  BOOL _roomRecheckPending;
  // How the small items are laid out: how many rows, in equal columns or at their own widths.
  NSInteger _secondaryRows;
  BOOL _secondaryNatural;
  CGFloat _secondaryTitleSize;
  UIView* _grabber;
  // 1 on a phone, larger on a big screen; and the extra room under a sheet for the home indicator.
  NSMutableArray<NSLayoutConstraint*>* _smallWidthConstraints;
  CGFloat _metricScale;
  CGFloat _appliedScale;
  CGFloat _sheetBottomInset;
  CGFloat _appliedSheetInset;
  XeniaIOSDisplayPage* _displayPage;
  BOOL _displayPageVisible;
  NSLayoutConstraint* _displayPageMinHeightConstraint;
  NSArray<XeniaIOSDisplayRow*>* _displayRows;
  void (^_displayHandler)(void);
  UIButton* _pictureButton;
  BOOL _picturePageVisible;
  UIButton* _resumeButton;
  UIButton* _editControlsButton;
  UIButton* _achievementsButton;
  UIButton* _displayButton;
  UIButton* _settingsButton;
  UIButton* _graphicsButton;
  UIButton* _liveLogButton;
  UIButton* _friendsButton;
  NSInteger _friendsAttentionCount;
  UIButton* _microphoneButton;
  UISlider* _volumeSlider;
  UIStackView* _volumeRow;
  UIButton* _pauseEmulatorButton;
  UIButton* _exitButton;
  NSLayoutConstraint* _panelWidthConstraint;
  NSLayoutConstraint* _coverWidthConstraint;
  NSLayoutConstraint* _resumeHeightConstraint;
  NSLayoutConstraint* _quitHeightConstraint;
  NSArray<NSLayoutConstraint*>* _paddingConstraints;
  // Tracks the last applied compact-landscape mode so layoutSubviews doesn't
  // reassign button configurations (which invalidates intrinsic sizes and
  // re-dirties layout, looping at display refresh rate) on every pass.
  BOOL _hasAppliedMenuLayout;
  // The size the tiles' names are set at; 0 until the first layout.
  BOOL _appliedCompactLandscape;
  BOOL _controllerNavigationEnabled;
  XeniaIOSInGameMenuAction _focusedAction;
  void (^_graphicsHandler)(void);
  BOOL _emulatorPaused;
  uint32_t _coverTitleID;
  NSLayoutConstraint* _panelCenterXConstraint;
  XeniaIOSOnlinePanel* _onlinePanel;
  UIButton* _onlineDismissArea;
  NSArray<NSLayoutConstraint*>* _onlinePanelConstraints;
  BOOL _onlinePanelBeside;
  BOOL _onlinePanelOpen;
  // A controller is in the Online panel rather than the menu.
  BOOL _onlinePanelHasController;
}

- (instancetype)initWithFrame:(CGRect)frame {
  if (!(self = [super initWithFrame:frame])) {
    return nil;
  }

  self.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
  self.backgroundColor = [UIColor colorWithWhite:0.0 alpha:0.5];
  // The menu sits over the game, so it keeps the dark look in light mode too.
  self.overrideUserInterfaceStyle = UIUserInterfaceStyleDark;
  self.hidden = YES;
  self.userInteractionEnabled = NO;
  // While shown, VoiceOver stays in the menu instead of reaching the touch
  // controller behind it. A hidden view is out of the accessibility tree.
  self.accessibilityViewIsModal = YES;
  _focusedAction = XeniaIOSInGameMenuActionNone;
  _controllerNavigationEnabled = NO;

  // One glass panel; the game shows through it.
  _panel = [[UIView alloc] init];
  _panel.translatesAutoresizingMaskIntoConstraints = NO;
  xe_apply_floating_window_chrome(_panel);
  _panel.layer.cornerRadius = kPanelRadius;
  _panel.layer.cornerCurve = kCACornerCurveContinuous;
  for (UIView* view in _panel.subviews) {
    if ([view isKindOfClass:[UIVisualEffectView class]]) {
      _panelBackdrop = (UIVisualEffectView*)view;
      view.layer.cornerRadius = kPanelRadius;
      view.layer.cornerCurve = kCACornerCurveContinuous;
    }
  }
  [self addSubview:_panel];

  // Header: the cover, the game and how long it has run.
  _coverView = [[UIImageView alloc] init];
  _coverView.translatesAutoresizingMaskIntoConstraints = NO;
  _coverView.contentMode = UIViewContentModeScaleAspectFill;
  _coverView.clipsToBounds = YES;
  _coverView.layer.cornerRadius = 8.0;
  _coverView.layer.cornerCurve = kCACornerCurveContinuous;
  _coverView.hidden = YES;

  _titleLabel = [[UILabel alloc] init];
  _titleLabel.translatesAutoresizingMaskIntoConstraints = NO;
  _titleLabel.text = NSLocalizedString(@"Paused", @"Title of the in-game menu without a game name");
  _titleLabel.textColor = [XeniaTheme textPrimary];
  _titleLabel.numberOfLines = 2;
  _titleLabel.accessibilityTraits = UIAccessibilityTraitHeader;

  _subtitleLabel = [[UILabel alloc] init];
  _subtitleLabel.translatesAutoresizingMaskIntoConstraints = NO;
  _subtitleLabel.textColor = [XeniaTheme textSecondary];
  _subtitleLabel.numberOfLines = 1;
  xe_apply_label_font(_subtitleLabel, UIFontTextStyleSubheadline, 13.0, UIFontWeightRegular);

  UIStackView* header_text =
      [[[UIStackView alloc] initWithArrangedSubviews:@[ _titleLabel, _subtitleLabel ]] autorelease];
  header_text.axis = UILayoutConstraintAxisVertical;
  header_text.spacing = 2.0;
  // Online or System Link: a small pill at the header's end, opening Friends or the room.
  _systemLinkLabel = xe_ios_new_system_link_status_view();
  _headerStack = [[UIStackView alloc]
      initWithArrangedSubviews:@[ _coverView, header_text, _systemLinkLabel ]];
  _headerStack.axis = UILayoutConstraintAxisHorizontal;
  _headerStack.alignment = UIStackViewAlignmentCenter;
  _headerStack.spacing = 14.0;

  // Shown while the device is Serious or hotter, so the warm state outlives the one-time toast.
  _thermalLabel = [[UILabel alloc] init];
  _thermalLabel.translatesAutoresizingMaskIntoConstraints = NO;
  _thermalLabel.text = NSLocalizedString(@"Device is warm. The game may run slower.",
                                         @"In-game menu notice while thermally limited");
  _thermalLabel.textColor = [XeniaTheme statusWarning];
  _thermalLabel.numberOfLines = 0;
  xe_apply_label_font(_thermalLabel, UIFontTextStyleFootnote, 13.0, UIFontWeightSemibold);
  _thermalLabel.hidden = YES;
  [[NSNotificationCenter defaultCenter] addObserver:self
                                           selector:@selector(thermalStateChanged:)
                                               name:NSProcessInfoThermalStateDidChangeNotification
                                             object:nil];

  // The Picture row: the symbol, what is chosen, and a line of what it gives (setPictureTitle).
  _pictureButton = [self newButtonWithTitle:nil
                                  imageName:@"photo.tv"
                                 menuAction:XeniaIOSInGameMenuActionPicture
                                     action:@selector(picturePressed:)];
  _pictureButton.hidden = YES;

  _resumeButton = [self newButtonWithTitle:NSLocalizedString(@"Resume", @"In-game menu button")
                                 imageName:@"play.fill"
                                menuAction:XeniaIOSInGameMenuActionResume
                                    action:@selector(resumePressed:)];
  // The touch controls' editor; without a touch screen, which player plays with which
  // controller (Game ▸ Controllers).
  const BOOL touch = xe_host_has_touch_screen();
  _editControlsButton = [self
      newButtonWithTitle:touch ? NSLocalizedString(@"Controls", @"In-game menu button")
                               : NSLocalizedString(@"Controllers", @"In-game menu button")
               imageName:touch ? @"hand.raised" : @"gamecontroller"
              menuAction:XeniaIOSInGameMenuActionEditControls
                  action:@selector(editControlsPressed:)];
  if (!touch) {
    _editControlsButton.menu = [UIMenu menuWithChildren:@[ XeniaControllersMenuElement() ]];
    _editControlsButton.showsMenuAsPrimaryAction = YES;
  }
  _settingsButton = [self newButtonWithTitle:NSLocalizedString(@"Settings", @"In-game menu button")
                                   imageName:@"slider.horizontal.3"
                                  menuAction:XeniaIOSInGameMenuActionSettings
                                      action:@selector(settingsPressed:)];
  // Quit Game either way; in a game the dashboard started it opens a choice: back to the
  // dashboard, as the game's own exit does, or to the library.
  _exitButton = [self
      newButtonWithTitle:NSLocalizedString(@"Quit Game", @"In-game menu button, leaves the game")
               imageName:@"power"
              menuAction:XeniaIOSInGameMenuActionExit
                  action:@selector(exitPressed:)];
  [self updateExitMenu];
  _graphicsButton = [self newButtonWithTitle:NSLocalizedString(@"Graphics", @"In-game menu button")
                                   imageName:@"cpu"
                                  menuAction:XeniaIOSInGameMenuActionGraphics
                                      action:@selector(graphicsPressed:)];
  _displayButton = [self newButtonWithTitle:NSLocalizedString(@"Display", @"In-game menu button")
                                  imageName:@"aspectratio"
                                 menuAction:XeniaIOSInGameMenuActionDisplay
                                     action:@selector(displayPressed:)];
  _displayButton.showsMenuAsPrimaryAction = YES;
  _achievementsButton =
      [self newButtonWithTitle:NSLocalizedString(@"Achievements", @"In-game menu button")
                     imageName:@"trophy"
                    menuAction:XeniaIOSInGameMenuActionAchievements
                        action:@selector(achievementsPressed:)];
  // The menu leaves the game running, so a System Link game keeps going for the other
  // players. This pauses it until the user resumes it or closes the menu.
  _pauseEmulatorButton = [self newButtonWithTitle:[self pauseEmulatorTitle]
                                        imageName:@"pause.fill"
                                       menuAction:XeniaIOSInGameMenuActionPauseEmulator
                                           action:@selector(pauseEmulatorPressed:)];
  _liveLogButton = [self newButtonWithTitle:NSLocalizedString(@"Log", @"In-game menu button, opens the live emulator log")
                                  imageName:@"doc.text"
                                 menuAction:XeniaIOSInGameMenuActionLiveLog
                                     action:@selector(liveLogPressed:)];

  _friendsButton = [self newButtonWithTitle:NSLocalizedString(@"Friends",
                                                              @"In-game menu button, opens friends, party and invites")
                                  imageName:@"person.2"
                                 menuAction:XeniaIOSInGameMenuActionFriends
                                     action:@selector(friendsPressed:)];

  // Voice chat's Microphone choice, the same one as in Settings: it applies at once.
  _microphoneButton =
      [self newButtonWithTitle:NSLocalizedString(@"Mic", @"In-game Microphone button")
                     imageName:@"mic.fill"
                    menuAction:XeniaIOSInGameMenuActionMicrophone
                        action:nil];
  _microphoneButton.showsMenuAsPrimaryAction = YES;
  // Off, This iPhone, Headset from the top, wherever the menu opens.
  _microphoneButton.preferredMenuElementOrder = UIContextMenuConfigurationElementOrderFixed;
  [self updateMicrophoneButton];
  [[NSNotificationCenter defaultCenter] addObserver:self
                                           selector:@selector(microphoneStatusChanged:)
                                               name:XeniaMicrophoneStatusDidChangeNotification
                                             object:nil];

  // Volume, live while dragged and kept when let go: the same one as Settings ▸ Audio ▸ Volume.
  _volumeSlider = [[UISlider alloc] init];
  _volumeSlider.minimumValue = 0.0f;
  _volumeSlider.maximumValue = 100.0f;
  _volumeSlider.accessibilityLabel = NSLocalizedString(@"Volume", @"In-game volume slider");
  [_volumeSlider addTarget:self
                    action:@selector(volumeChanged:)
          forControlEvents:UIControlEventValueChanged];
  [_volumeSlider addTarget:self
                    action:@selector(volumeSet:)
          forControlEvents:UIControlEventTouchUpInside | UIControlEventTouchUpOutside |
                           UIControlEventTouchCancel];
  UIImageView* speaker =
      [[[UIImageView alloc] initWithImage:[UIImage systemImageNamed:@"speaker.wave.2.fill"]]
          autorelease];
  speaker.tintColor = [XeniaTheme textSecondary];
  [speaker setContentHuggingPriority:UILayoutPriorityRequired
                             forAxis:UILayoutConstraintAxisHorizontal];
  _volumeRow = [[UIStackView alloc] initWithArrangedSubviews:@[ speaker, _volumeSlider ]];
  _volumeRow.spacing = 10.0;
  _volumeRow.alignment = UIStackViewAlignmentCenter;

  // Quit Game: full width, the symbol beside the name.
  {
    UIButtonConfiguration* quit = _exitButton.configuration;
    quit.imagePlacement = NSDirectionalRectEdgeLeading;
    quit.imagePadding = 8.0;
    _exitButton.configuration = quit;
  }
  _tileGrid = [self newGridStack];
  _secondaryGrid = [self newGridStack];
  _leftStack = [self newPaneStack];
  _rightStack = [self newPaneStack];
  _paneSpacer = [[UIView alloc] init];
  _paneSpacer.translatesAutoresizingMaskIntoConstraints = NO;
  [_paneSpacer setContentHuggingPriority:UILayoutPriorityDefaultLow - 1
                                 forAxis:UILayoutConstraintAxisVertical];

  _metricScale = 1.0;
  _appliedScale = 1.0;
  _grabber = [[UIView alloc] init];
  _grabber.translatesAutoresizingMaskIntoConstraints = NO;
  _grabber.backgroundColor = [UIColor colorWithWhite:1.0 alpha:0.35];
  _grabber.layer.cornerRadius = 2.5;
  _grabber.hidden = YES;
  _grabber.isAccessibilityElement = NO;
  _contentStack = [[UIStackView alloc] init];
  _contentStack.translatesAutoresizingMaskIntoConstraints = NO;
  _contentStack.alignment = UIStackViewAlignmentFill;
  _scroll = [[UIScrollView alloc] init];
  _scroll.translatesAutoresizingMaskIntoConstraints = NO;
  _scroll.alwaysBounceVertical = NO;
  _scroll.showsVerticalScrollIndicator = NO;
  _scroll.clipsToBounds = YES;
  _scroll.layer.cornerRadius = kPanelRadius;
  _scroll.layer.cornerCurve = kCACornerCurveContinuous;
  [_scroll addSubview:_contentStack];
  [_panel addSubview:_scroll];
  [_panel addSubview:_grabber];
  [NSLayoutConstraint activateConstraints:@[
    [_grabber.topAnchor constraintEqualToAnchor:_panel.topAnchor constant:8.0],
    [_grabber.centerXAnchor constraintEqualToAnchor:_panel.centerXAnchor],
    [_grabber.widthAnchor constraintEqualToConstant:36.0],
    [_grabber.heightAnchor constraintEqualToConstant:5.0],
  ]];
  _displayPage = [[XeniaIOSDisplayPage alloc] init];
  _displayPage.hidden = YES;
  __unsafe_unretained XeniaIOSInGameMenuOverlay* unsafe_self = self;
  _displayPage.backHandler = ^{
    [unsafe_self hideDisplayPage];
  };
  [_panel addSubview:_displayPage];
  [NSLayoutConstraint activateConstraints:@[
    [_displayPage.topAnchor constraintEqualToAnchor:_panel.topAnchor],
    [_displayPage.bottomAnchor constraintEqualToAnchor:_panel.bottomAnchor],
    [_displayPage.leadingAnchor constraintEqualToAnchor:_panel.leadingAnchor],
    [_displayPage.trailingAnchor constraintEqualToAnchor:_panel.trailingAnchor],
  ]];
  // The page has more rows than the menu: it asks for room, and scrolls where there is none.
  _displayPageMinHeightConstraint = [[_panel.heightAnchor constraintEqualToConstant:560.0] retain];
  _displayPageMinHeightConstraint.priority = UILayoutPriorityDefaultHigh + 10;

  _roomGuide = [[UILayoutGuide alloc] init];
  [self addLayoutGuide:_roomGuide];
  _roomConstraints = [@[
    [_roomGuide.topAnchor constraintEqualToAnchor:self.topAnchor],
    [_roomGuide.leadingAnchor constraintEqualToAnchor:self.leadingAnchor],
    [self.bottomAnchor constraintEqualToAnchor:_roomGuide.bottomAnchor],
    [self.trailingAnchor constraintEqualToAnchor:_roomGuide.trailingAnchor],
  ] retain];
  [NSLayoutConstraint activateConstraints:_roomConstraints];
  _panelCenterXConstraint =
      [[_panel.centerXAnchor constraintEqualToAnchor:_roomGuide.centerXAnchor] retain];
  _panelCenterYConstraint =
      [[_panel.centerYAnchor constraintEqualToAnchor:_roomGuide.centerYAnchor] retain];
  // A sheet sits on the bottom edge, where a thumb reaches.
  _panelBottomConstraint = [[_panel.bottomAnchor constraintEqualToAnchor:self.bottomAnchor] retain];
  _panelLeadingConstraint =
      [[_panel.leadingAnchor constraintGreaterThanOrEqualToAnchor:_roomGuide.leadingAnchor
                                                         constant:12] retain];
  _panelTrailingConstraint =
      [[_panel.trailingAnchor constraintLessThanOrEqualToAnchor:_roomGuide.trailingAnchor
                                                       constant:-12] retain];
  _panelMaxBottomConstraint =
      [[_panel.bottomAnchor constraintLessThanOrEqualToAnchor:_roomGuide.bottomAnchor
                                                     constant:-8] retain];
  // The card is sized to fit the room (layoutSubviews); these only keep it there, and give way to
  // its width rather than squeeze it.
  _panelLeadingConstraint.priority = UILayoutPriorityDefaultHigh;
  _panelTrailingConstraint.priority = UILayoutPriorityDefaultHigh;
  [NSLayoutConstraint activateConstraints:@[
    _panelCenterXConstraint,
    _panelCenterYConstraint,
    _panelLeadingConstraint,
    _panelTrailingConstraint,
    [_panel.topAnchor constraintGreaterThanOrEqualToAnchor:_roomGuide.topAnchor constant:8],
    _panelMaxBottomConstraint,
  ]];

  _panelWidthConstraint = [[_panel.widthAnchor constraintEqualToConstant:420] retain];
  _panelWidthConstraint.priority = UILayoutPriorityRequired - 1;
  _coverWidthConstraint = [[_coverView.widthAnchor constraintEqualToConstant:44.0] retain];
  _resumeHeightConstraint =
      [[_resumeButton.heightAnchor constraintGreaterThanOrEqualToConstant:kResumeHeight] retain];
  _quitHeightConstraint =
      [[_exitButton.heightAnchor constraintGreaterThanOrEqualToConstant:kQuitRowHeight] retain];
  _resumeHeightConstraint.priority = UILayoutPriorityDefaultHigh;
  _quitHeightConstraint.priority = UILayoutPriorityDefaultHigh;
  _leftWidthConstraint = [[_leftStack.widthAnchor constraintEqualToAnchor:_contentStack.widthAnchor
                                                               multiplier:0.38] retain];
  // The scroll view is as tall as its content where there is room, and scrolls where there is not.
  _scrollHeightConstraint =
      [[_scroll.heightAnchor constraintEqualToAnchor:_contentStack.heightAnchor
                                            constant:36] retain];
  _scrollHeightConstraint.priority = UILayoutPriorityDefaultHigh - 5;
  // [top, leading, trailing, bottom] distances of the content from the card's edges.
  _paddingConstraints = [@[
    [_contentStack.topAnchor constraintEqualToAnchor:_scroll.contentLayoutGuide.topAnchor
                                            constant:22],
    [_contentStack.leadingAnchor constraintEqualToAnchor:_scroll.frameLayoutGuide.leadingAnchor
                                                constant:22],
    [_scroll.frameLayoutGuide.trailingAnchor constraintEqualToAnchor:_contentStack.trailingAnchor
                                                            constant:22],
    [_scroll.contentLayoutGuide.bottomAnchor constraintEqualToAnchor:_contentStack.bottomAnchor
                                                            constant:14],
  ] retain];
  [NSLayoutConstraint activateConstraints:_paddingConstraints];
  [NSLayoutConstraint activateConstraints:@[
    [_scroll.topAnchor constraintEqualToAnchor:_panel.topAnchor],
    [_scroll.bottomAnchor constraintEqualToAnchor:_panel.bottomAnchor],
    [_scroll.leadingAnchor constraintEqualToAnchor:_panel.leadingAnchor],
    [_scroll.trailingAnchor constraintEqualToAnchor:_panel.trailingAnchor],
    _scrollHeightConstraint,
    _panelWidthConstraint,
    _coverWidthConstraint,
    [_coverView.heightAnchor constraintEqualToAnchor:_coverView.widthAnchor
                                          multiplier:300.0 / 219.0],
    _resumeHeightConstraint,
    _quitHeightConstraint,
  ]];
  [self applyArrangement:0];
  [self updateHeader];
  return self;
}

- (void)dealloc {
  [[NSNotificationCenter defaultCenter] removeObserver:self];
  [_gameTitle release];
  [_sessionStartDate release];
  [_thermalLabel release];
  [_systemLinkLabel release];
  [_resumeHandler release];
  [_editControlsHandler release];
  [_achievementsHandler release];
  [_settingsHandler release];
  [_liveLogHandler release];
  [_exitHandler release];
  [_exitToDashboardHandler release];
  [_graphicsHandler release];
  [_pauseEmulatorHandler release];
  [_panelWidthConstraint release];
  [_coverWidthConstraint release];
  [_resumeHeightConstraint release];
  [_quitHeightConstraint release];
  [_tileGrid release];
  [_secondaryGrid release];
  [_leftStack release];
  [_rightStack release];
  [_paneSpacer release];
  [_scroll release];
  [_panelLeadingConstraint release];
  [_panelTrailingConstraint release];
  [_panelMaxBottomConstraint release];
  [_roomGuide release];
  [_roomConstraints release];
  [_grabber release];
  [_smallWidthConstraints release];
  [_panelBottomConstraint release];
  [_panelCenterYConstraint release];
  [_leftWidthConstraint release];
  [_scrollHeightConstraint release];
  [_tileHeightConstraints release];
  [_displayPage release];
  [_displayPageMinHeightConstraint release];
  [_displayRows release];
  [_displayHandler release];
  [_paddingConstraints release];
  [_contentStack release];
  [_headerStack release];
  [_coverView release];
  [_titleLabel release];
  [_subtitleLabel release];
  [_panel release];
  [_pictureButton release];
  [_pictureHandler release];
  [_resumeButton release];
  [_editControlsButton release];
  [_achievementsButton release];
  [_displayButton release];
  [_settingsButton release];
  [_graphicsButton release];
  [_liveLogButton release];
  [_friendsButton release];
  [_microphoneButton release];
  [_volumeSlider release];
  [_volumeRow release];
  [_onlineAcceptInviteHandler release];
  [_onlineJoinFriendHandler release];
  [_panelCenterXConstraint release];
  [_onlinePanel release];
  [_onlineDismissArea release];
  [_onlinePanelConstraints release];
  [_pauseEmulatorButton release];
  [_exitButton release];
  [super dealloc];
}

// Resume is the one white button; Controls, Display, Graphics and Settings are tiles, an icon over
// a short name; Achievements, Friends, Mic, Pause and Log are quiet buttons in a row of their own;
// Quit Game is the last row.
- (UIButton*)newButtonWithTitle:(NSString*)title
                      imageName:(NSString*)imageName
                     menuAction:(XeniaIOSInGameMenuAction)menuAction
                         action:(SEL)action {
  const BOOL resume = menuAction == XeniaIOSInGameMenuActionResume;
  const BOOL footer = menuAction == XeniaIOSInGameMenuActionPauseEmulator ||
                      menuAction == XeniaIOSInGameMenuActionAchievements ||
                      menuAction == XeniaIOSInGameMenuActionLiveLog ||
                      menuAction == XeniaIOSInGameMenuActionFriends ||
                      menuAction == XeniaIOSInGameMenuActionMicrophone;
  const BOOL exit = menuAction == XeniaIOSInGameMenuActionExit;
  UIButtonConfiguration* config = [UIButtonConfiguration plainButtonConfiguration];
  config.title = title;
  config.image = [UIImage systemImageNamed:imageName];
  // A name is never cut short with an ellipsis: it is sized to fit (layoutGrids), and where it
  // still does not, it takes a second line.
  config.titleLineBreakMode = NSLineBreakByWordWrapping;
  UIColor* tile_fill = [UIColor colorWithWhite:1.0 alpha:0.1];
  if (resume) {
    config.baseForegroundColor = [UIColor blackColor];
    config.background.backgroundColor = [UIColor whiteColor];
    config.cornerStyle = UIButtonConfigurationCornerStyleCapsule;
    config.imagePadding = 8.0;
    config.preferredSymbolConfigurationForImage =
        [UIImageSymbolConfiguration configurationWithTextStyle:UIFontTextStyleSubheadline];
  } else if (footer) {
    // Small items: the symbol over the name, no fill.
    config.baseForegroundColor = [XeniaTheme textSecondary];
    config.imagePlacement = NSDirectionalRectEdgeTop;
    config.imagePadding = 4.0;
    config.contentInsets = NSDirectionalEdgeInsetsMake(8, 2, 8, 2);
    config.preferredSymbolConfigurationForImage = [UIImageSymbolConfiguration
        configurationWithFont:[UIFont systemFontOfSize:18.0 weight:UIFontWeightRegular]];
  } else {
    config.baseForegroundColor = exit ? [XeniaTheme statusError] : [XeniaTheme textPrimary];
    config.background.backgroundColor = tile_fill;
    config.background.cornerRadius = kTileRadius;
    config.cornerStyle = UIButtonConfigurationCornerStyleFixed;
    config.imagePlacement = NSDirectionalRectEdgeTop;
    config.imagePadding = 5.0;
    config.contentInsets = NSDirectionalEdgeInsetsMake(8, 4, 8, 4);
    config.preferredSymbolConfigurationForImage = [UIImageSymbolConfiguration
        configurationWithFont:[UIFont systemFontOfSize:20.0 weight:UIFontWeightMedium]];
    if (menuAction == XeniaIOSInGameMenuActionPicture) {  // A wide row: the symbol leading.
      config.imagePlacement = NSDirectionalRectEdgeLeading;
      config.titleAlignment = UIButtonConfigurationTitleAlignmentLeading;
      config.imagePadding = 10.0;
      config.contentInsets = NSDirectionalEdgeInsetsMake(9, 12, 9, 12);
    }
  }
  UIButton* button = [xe_make_custom_button(config, nil) retain];
  button.translatesAutoresizingMaskIntoConstraints = NO;
  if (resume) {
    xe_apply_button_title_font(button, UIFontTextStyleBody, 17.0, UIFontWeightSemibold);
  } else {
    xe_apply_button_title_font(button, UIFontTextStyleFootnote, 13.0, UIFontWeightSemibold);
  }
  if (!resume) {
    button.titleLabel.textAlignment = NSTextAlignmentCenter;
    button.titleLabel.numberOfLines = 2;
  }
  // The controller focus ring follows the button's shape.
  button.layer.cornerRadius = resume ? kResumeHeight / 2.0 : (footer ? 12.0 : kTileRadius);
  button.layer.cornerCurve = kCACornerCurveContinuous;
  button.accessibilityLabel = title;
  button.tag = menuAction;
  switch (menuAction) {
    case XeniaIOSInGameMenuActionResume:
      button.accessibilityHint =
          NSLocalizedString(@"Returns to the game.", @"VoiceOver hint for the Resume button");
      break;
    case XeniaIOSInGameMenuActionPicture:
      button.accessibilityHint = NSLocalizedString(@"Opens the picture choices for this game.",
                                                   @"VoiceOver hint for the Picture row");
      button.contentHorizontalAlignment = UIControlContentHorizontalAlignmentLeading;
      break;
    case XeniaIOSInGameMenuActionEditControls:
      button.accessibilityHint =
          xe_host_has_touch_screen()
              ? NSLocalizedString(@"Opens the touch control editor.",
                                  @"VoiceOver hint for the Edit Controls button")
              : NSLocalizedString(@"Chooses which controller each player uses.",
                                  @"VoiceOver hint for the in-game Controllers button");
      break;
    case XeniaIOSInGameMenuActionAchievements:
      button.accessibilityHint = NSLocalizedString(@"Shows achievements for the current game.",
                                                   @"VoiceOver hint for the Achievements button");
      break;
    case XeniaIOSInGameMenuActionDisplay:
      button.accessibilityHint =
          NSLocalizedString(@"Opens the display options: screen, picture, frame rate and position.",
                            @"VoiceOver hint for the Display button");
      break;
    case XeniaIOSInGameMenuActionGraphics:
      button.accessibilityHint = NSLocalizedString(@"Opens graphics compatibility settings.",
                                                   @"VoiceOver hint for the Graphics button");
      break;
    case XeniaIOSInGameMenuActionSettings:
      button.accessibilityHint =
          NSLocalizedString(@"Opens XeniOS settings.", @"VoiceOver hint for the Settings button");
      break;
    case XeniaIOSInGameMenuActionLiveLog:
      button.accessibilityHint = NSLocalizedString(@"Opens the live emulator log.",
                                                   @"VoiceOver hint for the Live Log button");
      break;
    case XeniaIOSInGameMenuActionExit:
      button.accessibilityHint = [self exitAccessibilityHint];
      break;
    case XeniaIOSInGameMenuActionPauseEmulator:
      button.accessibilityHint = [self pauseEmulatorHint];
      break;
    case XeniaIOSInGameMenuActionFriends:
      button.accessibilityHint = NSLocalizedString(@"Shows your friends, your party and invites.",
                                                   @"VoiceOver hint for the Friends button");
      break;
    case XeniaIOSInGameMenuActionMicrophone:
      button.accessibilityLabel =
          NSLocalizedString(@"Microphone", @"VoiceOver label for the in-game Microphone button");
      button.accessibilityHint = NSLocalizedString(
          @"Chooses the microphone for voice chat, or turns it off.",
          @"VoiceOver hint for the in-game Microphone button");
      break;
    case XeniaIOSInGameMenuActionNone:
    default:
      break;
  }
  if (menuAction == XeniaIOSInGameMenuActionPauseEmulator) {
    button.accessibilityLabel = [self pauseEmulatorAccessibilityLabel];
  }
  if (action) {
    [button addTarget:self action:action forControlEvents:UIControlEventTouchUpInside];
  }
  return button;
}

- (UIStackView*)newRowWithButtons:(NSArray<UIButton*>*)buttons {
  UIStackView* row = [[UIStackView alloc] initWithArrangedSubviews:buttons];
  row.translatesAutoresizingMaskIntoConstraints = NO;
  row.axis = UILayoutConstraintAxisHorizontal;
  row.alignment = UIStackViewAlignmentFill;
  row.distribution = UIStackViewDistributionFillEqually;
  row.spacing = 10.0;
  return row;
}

- (UIStackView*)newGridStack {
  UIStackView* grid = [[UIStackView alloc] init];
  grid.translatesAutoresizingMaskIntoConstraints = NO;
  grid.axis = UILayoutConstraintAxisVertical;
  grid.alignment = UIStackViewAlignmentFill;
  grid.spacing = 10.0;
  return grid;
}

- (UIStackView*)newPaneStack {
  UIStackView* pane = [[UIStackView alloc] init];
  pane.translatesAutoresizingMaskIntoConstraints = NO;
  pane.axis = UILayoutConstraintAxisVertical;
  pane.alignment = UIStackViewAlignmentFill;
  pane.spacing = 10.0;
  return pane;
}

- (NSArray<UIButton*>*)tileButtons {
  NSMutableArray<UIButton*>* shown = [NSMutableArray array];
  for (UIButton* button in @[ _editControlsButton, _displayButton, _graphicsButton, _settingsButton ]) {
    if (!button.hidden) {
      [shown addObject:button];
    }
  }
  return shown;
}

- (NSArray<UIButton*>*)secondaryButtons {
  NSMutableArray<UIButton*>* shown = [NSMutableArray array];
  for (UIButton* button in @[
         _achievementsButton, _friendsButton, _microphoneButton, _pauseEmulatorButton,
         _liveLogButton
       ]) {
    if (!button.hidden) {
      [shown addObject:button];
    }
  }
  return shown;
}

// Where the pieces go. A sheet and a centered card are one column of Resume, the tiles, the
// small items and Quit; a short wide card is two panes: Resume and Quit on the left, the rest on
// the right.
- (void)applyArrangement:(NSInteger)arrangement {
  _arrangement = arrangement;
  for (UIStackView* stack in @[ _contentStack, _leftStack, _rightStack ]) {
    for (UIView* view in [[stack.arrangedSubviews copy] autorelease]) {
      [stack removeArrangedSubview:view];
      [view removeFromSuperview];
    }
  }
  if (arrangement == 2) {
    _contentStack.axis = UILayoutConstraintAxisHorizontal;
    _contentStack.spacing = 18.0;
    // The name and cover on top, level with the first row of tiles; Resume and Quit together at
    // the bottom, level with the last row of small items.
    for (UIView* view in
         @[ _headerStack, _thermalLabel, _pictureButton, _paneSpacer, _resumeButton, _exitButton ]) {
      [_leftStack addArrangedSubview:view];
    }
    [_rightStack addArrangedSubview:_tileGrid];
    [_rightStack addArrangedSubview:_secondaryGrid];
    [_rightStack addArrangedSubview:_volumeRow];
    [_contentStack addArrangedSubview:_leftStack];
    [_contentStack addArrangedSubview:_rightStack];
    _leftWidthConstraint.active = YES;
  } else {
    _leftWidthConstraint.active = NO;
    _contentStack.axis = UILayoutConstraintAxisVertical;
    for (UIView* view in
         @[ _headerStack, _thermalLabel, _pictureButton, _resumeButton, _tileGrid, _secondaryGrid,
            _volumeRow, _exitButton ]) {
      [_contentStack addArrangedSubview:view];
    }
  }
  [self applyMetricsCompact:_appliedCompactLandscape];
  _tileColumns = 0;
  _secondaryColumns = 0;
  [self setNeedsLayout];
}

// The padding, spacing and sizes of a card: smaller where the card is short.
- (void)applyMetricsCompact:(BOOL)compact {
  self.maximumContentSizeCategory =
      compact ? UIContentSizeCategoryExtraExtraLarge : UIContentSizeCategoryUnspecified;
  const CGFloat padding = compact ? 16.0 : 22.0;
  const BOOL sheet = _arrangement == 0 && _sheetBottomInset >= 0.0 && _grabber && !_grabber.hidden;
  const CGFloat bottom = (compact ? 12.0 : 16.0) + _sheetBottomInset;
  _paddingConstraints[0].constant = padding - (sheet ? 4.0 : 0.0) + (sheet ? 8.0 : 0.0);
  _paddingConstraints[1].constant = padding;
  _paddingConstraints[2].constant = padding;
  _paddingConstraints[3].constant = bottom;
  _scrollHeightConstraint.constant = _paddingConstraints[0].constant + bottom;
  const CGFloat spacing = compact ? 8.0 : 10.0;
  _contentStack.spacing = _arrangement == 2 ? 18.0 : spacing;
  _leftStack.spacing = spacing;
  _rightStack.spacing = compact ? 10.0 : 14.0;
  _tileGrid.spacing = spacing;
  _secondaryGrid.spacing = spacing;
  if (_arrangement != 2) {
    [_contentStack setCustomSpacing:compact ? 12.0 : 18.0 afterView:_headerStack];
  } else {
    [_leftStack setCustomSpacing:compact ? 12.0 : 18.0 afterView:_headerStack];
  }
  const CGFloat scale = _metricScale;
  _coverWidthConstraint.constant = (compact ? 34.0 : 44.0) * scale;
  _resumeHeightConstraint.constant = (compact ? kResumeHeightCompact : kResumeHeight) * scale;
  _resumeButton.layer.cornerRadius = _resumeHeightConstraint.constant / 2.0;
  _quitHeightConstraint.constant = (compact ? kQuitRowHeightCompact : kQuitRowHeight) * scale;
  xe_apply_label_font(_titleLabel, UIFontTextStyleTitle3, (compact ? 17.0 : 20.0) * scale,
                      UIFontWeightBold);
  for (UIButton* tile in [self tileButtons]) {
    UIButtonConfiguration* config = tile.configuration;
    config.imagePadding = compact ? 3.0 : 5.0;
    config.preferredSymbolConfigurationForImage = [UIImageSymbolConfiguration
        configurationWithFont:[UIFont systemFontOfSize:(compact ? 17.0 : 20.0) * scale
                                                weight:UIFontWeightMedium]];
    tile.configuration = config;
  }
}

// The names of these buttons at a size (a share of the text size), one line each.
- (void)setTitleScale:(CGFloat)scale
                   of:(NSArray<UIButton*>*)buttons
                style:(UIFontTextStyle)style
                 size:(CGFloat)point_size {
  UIFont* base = xe_scaled_system_font(style, point_size, UIFontWeightSemibold);
  UIFont* font = [base fontWithSize:floor(base.pointSize * scale * 2.0) / 2.0];
  UIConfigurationTextAttributesTransformer transformer =
      [[^NSDictionary<NSAttributedStringKey, id>*(NSDictionary<NSAttributedStringKey, id>* in) {
        NSMutableDictionary<NSAttributedStringKey, id>* out = [[in mutableCopy] autorelease];
        out[NSFontAttributeName] = font;
        return out;
      } copy] autorelease];
  for (UIButton* button in buttons) {
    UIButtonConfiguration* config = button.configuration;
    config.titleTextAttributesTransformer = transformer;
    button.configuration = config;
  }
}

// Whether the longest name among the buttons fits a column room wide at the smallest size it may
// shrink to (0.8 of the text size, so a name is never wrapped or cut); when apply is set, the
// names are set at the largest size that fits.
- (BOOL)fitTitlesOf:(NSArray<UIButton*>*)buttons
               room:(CGFloat)room
              style:(UIFontTextStyle)style
               size:(CGFloat)point_size
              apply:(BOOL)apply {
  UIFont* base = xe_scaled_system_font(style, point_size, UIFontWeightSemibold);
  CGFloat widest = 0.0;
  for (UIButton* button in buttons) {
    NSString* title = button.configuration.title ?: button.accessibilityLabel ?: @"";
    widest = MAX(widest, ceil([title sizeWithAttributes:@{NSFontAttributeName : base}].width));
  }
  // The button gives its label a little less than its insets say; small type is drawn wider.
  room -= 2.0;
  const BOOL fits = widest * kTitleShrinkFloor <= room;
  if (apply) {
    const CGFloat scale = widest > room ? MAX(room / widest, kTitleShrinkFloor) : 1.0;
    [self setTitleScale:scale of:buttons style:style size:point_size];
  }
  return fits;
}

// The widest text size (a share of the base size, down to 0.8) at which these buttons fit in rows
// of the given lengths in this width, each as wide as its name needs (and at least a touch
// target), or 0 when none does.
- (CGFloat)naturalScaleOf:(NSArray<UIButton*>*)buttons
                     rows:(const std::vector<NSUInteger>&)rows
                    width:(CGFloat)width
                    style:(UIFontTextStyle)style
                     size:(CGFloat)point_size {
  UIFont* base = xe_scaled_system_font(style, point_size, UIFontWeightSemibold);
  std::vector<CGFloat> text;
  for (UIButton* button in buttons) {
    NSString* title = button.configuration.title ?: button.accessibilityLabel ?: @"";
    text.push_back(ceil([title sizeWithAttributes:@{NSFontAttributeName : base}].width));
  }
  for (CGFloat scale = 1.0; scale >= kTitleShrinkFloor - 0.001; scale -= 0.05) {
    BOOL fits = YES;
    NSUInteger index = 0;
    for (NSUInteger length : rows) {
      CGFloat total = kSmallMinGap * (length - 1);
      for (NSUInteger i = 0; i < length; ++i) {
        total += MAX(text[index + i] * scale + 8.0, kSmallMinWidth);
      }
      index += length;
      if (total > width) {
        fits = NO;
        break;
      }
    }
    if (fits) {
      return scale;
    }
  }
  return 0.0;
}

// The columns a grid of these buttons gets in this width: the most that keep every name on one
// line at its smallest size; one column where none does.
- (NSInteger)columnsForButtons:(NSArray<UIButton*>*)buttons
                         width:(CGFloat)width
                       spacing:(CGFloat)spacing
                      minWidth:(CGFloat)min_width
                         style:(UIFontTextStyle)style
                          size:(CGFloat)point_size {
  const NSInteger count = (NSInteger)buttons.count;
  if (count <= 1) {
    return 1;
  }
  for (NSInteger columns : {count, (count + 1) / 2}) {
    const CGFloat column_width = (width - spacing * (columns - 1)) / columns;
    if (column_width >= min_width && [self fitTitlesOf:buttons
                                                  room:column_width - 8.0
                                                 style:style
                                                  size:point_size
                                                 apply:NO]) {
      return columns;
    }
  }
  return 1;
}

// The small items in the fewest rows that hold them: all in one row of equal columns where the
// names fit that (the approved look), or at the widths their names need; else two balanced rows
// (3 + 2), the same two ways; and so on down to one a row. The names shrink to 0.8 first.
- (SmallPlan)planSmallButtons:(NSArray<UIButton*>*)buttons width:(CGFloat)width size:(CGFloat)size {
  SmallPlan plan;
  const NSInteger count = (NSInteger)buttons.count;
  if (count <= 1) {
    return plan;
  }
  NSInteger previous_columns = count + 1;
  for (NSInteger rows = 1; rows <= count; ++rows) {
    const NSInteger columns = (count + rows - 1) / rows;
    if (columns >= previous_columns) {
      continue;
    }
    previous_columns = columns;
    const CGFloat column_width = (width - kSmallSpacing * (columns - 1)) / columns;
    if ([self fitTitlesOf:buttons
                     room:column_width - 4.0
                    style:UIFontTextStyleCaption1
                     size:size
                    apply:NO]) {
      plan.rows = rows;
      plan.columns = columns;
      return plan;
    }
    const CGFloat scale = [self naturalScaleOf:buttons
                                          rows:BalancedRows(count, rows)
                                         width:width
                                         style:UIFontTextStyleCaption1
                                          size:size];
    if (scale > 0.0) {
      plan.rows = rows;
      plan.columns = columns;
      plan.natural = YES;
      plan.scale = scale;
      return plan;
    }
  }
  plan.rows = count;
  plan.columns = 1;
  return plan;
}

- (void)fillGrid:(UIStackView*)grid
     withButtons:(NSArray<UIButton*>*)buttons
         columns:(NSInteger)columns
     columnWidth:(CGFloat)column_width
         spacing:(CGFloat)spacing {
  if (grid == _secondaryGrid) {
    if (!_smallWidthConstraints) {
      _smallWidthConstraints = [[NSMutableArray alloc] init];
    }
    [NSLayoutConstraint deactivateConstraints:_smallWidthConstraints];
    [_smallWidthConstraints removeAllObjects];
  }
  for (UIView* row in [[grid.arrangedSubviews copy] autorelease]) {
    [grid removeArrangedSubview:row];
    for (UIView* view in row.subviews) {
      [view removeFromSuperview];
    }
    [row removeFromSuperview];
  }
  // Equal columns: a button gives way to its column. Rows at natural widths (below) make each name
  // unsqueezable; kept here, one short name would pull every equal column, and the card, down to
  // its width.
  for (UIButton* button in buttons) {
    [button setContentCompressionResistancePriority:UILayoutPriorityDefaultHigh
                                            forAxis:UILayoutConstraintAxisHorizontal];
    [button setContentHuggingPriority:UILayoutPriorityDefaultLow
                              forAxis:UILayoutConstraintAxisHorizontal];
  }
  for (NSUInteger start = 0; start < buttons.count; start += columns) {
    const NSUInteger count = MIN((NSUInteger)columns, buttons.count - start);
    UIStackView* row = nil;
    if (count == (NSUInteger)columns || grid == _tileGrid) {
      NSMutableArray<UIView*>* cells = [NSMutableArray array];
      for (NSInteger column = 0; column < columns; ++column) {
        const NSUInteger index = start + column;
        if (index < buttons.count) {
          [cells addObject:buttons[index]];
        } else {
          [cells addObject:[[[UIView alloc] init] autorelease]];
        }
      }
      row = [self newRowWithButtons:(NSArray<UIButton*>*)cells];
    } else {
      // A last row with fewer items: centred, each as wide as in the full rows.
      UIView* lead = [[[UIView alloc] init] autorelease];
      UIView* trail = [[[UIView alloc] init] autorelease];
      NSMutableArray<UIView*>* cells = [NSMutableArray arrayWithObject:lead];
      for (NSUInteger i = 0; i < count; ++i) {
        [cells addObject:buttons[start + i]];
      }
      [cells addObject:trail];
      row = [self newRowWithButtons:(NSArray<UIButton*>*)cells];
      row.distribution = UIStackViewDistributionFill;
      [lead.widthAnchor constraintEqualToAnchor:trail.widthAnchor].active = YES;
      for (NSUInteger i = 0; i < count; ++i) {
        NSLayoutConstraint* fixed =
            [buttons[start + i].widthAnchor constraintEqualToConstant:column_width];
        fixed.active = YES;
        [_smallWidthConstraints addObject:fixed];
      }
    }
    row.spacing = spacing;
    [grid addArrangedSubview:row];
    [row release];
  }
}

// The small items in balanced rows, each item as wide as its name needs (and at least a touch
// target), the row centred, the gaps even.
- (void)fillSecondaryGridWithButtons:(NSArray<UIButton*>*)buttons
                                rows:(NSInteger)row_count
                               width:(CGFloat)width
                               scale:(CGFloat)scale {
  if (!_smallWidthConstraints) {
    _smallWidthConstraints = [[NSMutableArray alloc] init];
  }
  [NSLayoutConstraint deactivateConstraints:_smallWidthConstraints];
  [_smallWidthConstraints removeAllObjects];
  for (UIView* row in [[_secondaryGrid.arrangedSubviews copy] autorelease]) {
    [_secondaryGrid removeArrangedSubview:row];
    for (UIView* view in row.subviews) {
      [view removeFromSuperview];
    }
    [row removeFromSuperview];
  }
  UIFont* base =
      xe_scaled_system_font(UIFontTextStyleCaption1, 11.0 * _metricScale, UIFontWeightSemibold);
  NSUInteger start = 0;
  for (NSUInteger length : BalancedRows(buttons.count, row_count)) {
    CGFloat total = 0.0;
    NSMutableArray<UIView*>* cells = [NSMutableArray array];
    UIView* lead = [[[UIView alloc] init] autorelease];
    UIView* trail = [[[UIView alloc] init] autorelease];
    [cells addObject:lead];
    for (NSUInteger i = 0; i < length; ++i) {
      UIButton* button = buttons[start + i];
      NSString* title = button.configuration.title ?: button.accessibilityLabel ?: @"";
      total +=
          MAX(ceil([title sizeWithAttributes:@{NSFontAttributeName : base}].width) * scale + 8.0,
              kSmallMinWidth);
      NSLayoutConstraint* least =
          [button.widthAnchor constraintGreaterThanOrEqualToConstant:kSmallMinWidth];
      least.active = YES;
      [_smallWidthConstraints addObject:least];
      // A name is never squeezed: the rows were measured to fit.
      [button setContentCompressionResistancePriority:UILayoutPriorityRequired
                                              forAxis:UILayoutConstraintAxisHorizontal];
      [button setContentHuggingPriority:UILayoutPriorityRequired
                                forAxis:UILayoutConstraintAxisHorizontal];
      [cells addObject:button];
    }
    [cells addObject:trail];
    UIStackView* row = [self newRowWithButtons:(NSArray<UIButton*>*)cells];
    row.distribution = UIStackViewDistributionFill;
    row.spacing = length > 1 ? MIN(24.0, MAX(kSmallMinGap, (width - total) / (length + 1))) : 0.0;
    // The gaps are between the items only; the room left over goes to the two ends.
    [row setCustomSpacing:0.0 afterView:lead];
    [row setCustomSpacing:0.0 afterView:cells[cells.count - 2]];
    [lead.widthAnchor constraintEqualToAnchor:trail.widthAnchor].active = YES;
    [_secondaryGrid addArrangedSubview:row];
    [row release];
    start += length;
  }
}

// The tiles and the small items, in the columns this width gives them.
- (void)layoutGrids {
  const CGFloat spacing = _tileGrid.spacing;
  CGFloat width =
      _arrangement == 2 ? _rightStack.bounds.size.width : _contentStack.bounds.size.width;
  if (_arrangement != 2 && fabs(_panel.bounds.size.width - _panelWidthConstraint.constant) > 0.5) {
    // The panel is not yet the width it was asked to be (a grid held it open or narrow, or the room
    // just changed): size the grids for the width it is meant to have.
    width += _panelWidthConstraint.constant - _panel.bounds.size.width;
  }
  if (width <= 0.0) {
    return;
  }
  NSArray<UIButton*>* tiles = [self tileButtons];
  NSArray<UIButton*>* small = [self secondaryButtons];
  const NSInteger tile_columns =
      [self columnsForButtons:tiles
                        width:width
                      spacing:spacing
                     minWidth:(_appliedCompactLandscape ? 84.0 : 110.0)style:UIFontTextStyleFootnote
                         size:13.0 * _metricScale];
  const SmallPlan plan = [self planSmallButtons:small width:width size:11.0 * _metricScale];
  const BOOL changed = tile_columns != _tileColumns || plan.columns != _secondaryColumns ||
                       plan.rows != _secondaryRows || plan.natural != _secondaryNatural ||
                       plan.scale != _secondaryTitleSize;
  NSUInteger small_in_grid = 0;
  for (UIView* row in _secondaryGrid.arrangedSubviews) {
    for (UIView* view in row.subviews) {
      if ([view isKindOfClass:[UIButton class]]) {
        ++small_in_grid;
      }
    }
  }
  if (changed || small_in_grid != small.count) {
    _tileColumns = tile_columns;
    _secondaryColumns = plan.columns;
    _secondaryRows = plan.rows;
    _secondaryNatural = plan.natural;
    _secondaryTitleSize = plan.scale;
    [self fillGrid:_tileGrid
        withButtons:tiles
            columns:tile_columns
        columnWidth:(width - spacing * (tile_columns - 1)) / tile_columns
            spacing:spacing];
    if (plan.natural) {
      [self fillSecondaryGridWithButtons:small rows:plan.rows width:width scale:plan.scale];
    } else {
      [self fillGrid:_secondaryGrid
          withButtons:small
              columns:plan.columns
          columnWidth:(width - kSmallSpacing * (plan.columns - 1)) / plan.columns
              spacing:kSmallSpacing];
    }
  }
  if (!_tileHeightConstraints) {
    NSMutableArray<NSLayoutConstraint*>* heights = [NSMutableArray array];
    for (UIButton* tile in tiles) {
      NSLayoutConstraint* height =
          [tile.heightAnchor constraintGreaterThanOrEqualToConstant:kTileHeight];
      height.priority = UILayoutPriorityDefaultHigh;
      height.active = YES;
      [heights addObject:height];
    }
    _tileHeightConstraints = [heights retain];
  }
  for (NSLayoutConstraint* height in _tileHeightConstraints) {
    height.constant = (_appliedCompactLandscape ? kTileHeightCompact : kTileHeight) * _metricScale;
  }
  const CGFloat tile_width = (width - spacing * (tile_columns - 1)) / tile_columns;
  const CGFloat small_width = (width - kSmallSpacing * (plan.columns - 1)) / plan.columns;
  [self fitTitlesOf:tiles
               room:tile_width - 8.0
              style:UIFontTextStyleFootnote
               size:13.0 * _metricScale
              apply:YES];
  if (plan.natural) {
    [self setTitleScale:plan.scale of:small style:UIFontTextStyleCaption1 size:11.0 * _metricScale];
  } else {
    [self fitTitlesOf:small
                 room:small_width - 4.0
                style:UIFontTextStyleCaption1
                 size:11.0 * _metricScale
                apply:YES];
  }
}

// The game's name and cover, and "Playing · 1h 12m" (or Paused) under it.
- (void)updateHeader {
  _titleLabel.text = _gameTitle.length
                         ? _gameTitle
                         : NSLocalizedString(@"Paused",
                                             @"Title of the in-game menu without a game name");
  NSString* state = _emulatorPaused
                        ? NSLocalizedString(@"Paused", @"In-game menu: the game is paused")
                        : NSLocalizedString(@"Playing", @"In-game menu: the game is running");
  NSString* elapsed = nil;
  const NSTimeInterval seconds =
      _sessionStartDate ? -[_sessionStartDate timeIntervalSinceNow] : 0.0;
  if (seconds >= 60.0) {
    NSDateComponentsFormatter* formatter = [[[NSDateComponentsFormatter alloc] init] autorelease];
    formatter.unitsStyle = NSDateComponentsFormatterUnitsStyleAbbreviated;
    formatter.allowedUnits = seconds >= 3600.0 ? (NSCalendarUnitHour | NSCalendarUnitMinute)
                                               : NSCalendarUnitMinute;
    elapsed = [formatter stringFromTimeInterval:seconds];
  }
  _subtitleLabel.text = elapsed ? [NSString stringWithFormat:@"%@ · %@", state, elapsed] : state;

  if (_coverTitleID != _titleID) {
    _coverTitleID = _titleID;
    UIImage* cover = _titleID ? xe_cached_game_art(_titleID) : nil;
    _coverView.image = cover;
    _coverView.hidden = cover == nil;
    if (!cover && _titleID) {
      const uint32_t title_id = _titleID;
      UIImageView* cover_view = [_coverView retain];
      xe_fetch_game_art(title_id, ^(UIImage* image) {
        if (image && self->_coverTitleID == title_id) {
          cover_view.image = image;
          cover_view.hidden = NO;
        }
        [cover_view release];
      });
    }
  }
}

- (void)setGameTitle:(NSString*)gameTitle {
  if (_gameTitle == gameTitle) {
    return;
  }
  [_gameTitle release];
  _gameTitle = [gameTitle copy];
  [self updateHeader];
}

- (void)setTitleID:(uint32_t)titleID {
  _titleID = titleID;
  [self updateHeader];
}

- (void)setSessionStartDate:(NSDate*)sessionStartDate {
  if (_sessionStartDate == sessionStartDate) {
    return;
  }
  [_sessionStartDate release];
  _sessionStartDate = [sessionStartDate retain];
  [self updateHeader];
}

- (NSString*)pauseEmulatorTitle {
  return _emulatorPaused
             ? NSLocalizedString(@"Paused",
                                 @"In-game menu button while the emulator is paused; tapping it "
                                 @"runs the game again")
             : NSLocalizedString(@"Pause",
                                 @"In-game menu button, stops the game while the menu is open");
}

- (NSString*)pauseEmulatorAccessibilityLabel {
  return _emulatorPaused
             ? NSLocalizedString(@"Resume Emulator", @"VoiceOver label for the paused Pause button")
             : NSLocalizedString(@"Pause Emulator", @"VoiceOver label for the Pause button");
}

- (NSString*)pauseEmulatorHint {
  return _emulatorPaused
             ? NSLocalizedString(@"Lets the game run again.",
                                 @"VoiceOver hint for the Resume Emulator button")
             : NSLocalizedString(@"Stops the game until you resume it or close the menu.",
                                 @"VoiceOver hint for the Pause Emulator button");
}

- (NSInteger)friendsAttentionCount {
  return _friendsAttentionCount;
}

// Signed in to the account, the Online pill is the way in (it carries the invite count), so the
// footer keeps just Pause and Log. Otherwise Friends stays, as the way to the sheet that explains.
- (void)microphoneStatusChanged:(NSNotification*)__unused notification {
  [self updateMicrophoneButton];
}

// The symbol of what is live (this device's mic, a headset's, off, no access); VoiceOver reads
// the whole status, and the menu's heading says which microphone it is.
- (void)volumeChanged:(UISlider*)slider {
  cvars::volume = uint32_t(std::lround(slider.value));
}

- (void)volumeSet:(UISlider*)slider {
  IOSConfigSetAndSaveInteger("volume", std::lround(slider.value));
}

- (void)updateMicrophoneButton {
  UIButtonConfiguration* config = _microphoneButton.configuration;
  config.title = NSLocalizedString(@"Mic", @"In-game Microphone button");
  config.image = [UIImage systemImageNamed:xe_ios_microphone_symbol_name()];
  _microphoneButton.configuration = config;
  _microphoneButton.menu = xe_ios_microphone_new_menu();
  _microphoneButton.accessibilityValue = xe_ios_microphone_status_text();
}

- (void)updateFriendsButtonVisibility {
  const BOOL online = [XeniaLiveSocial shared].state == XeniaLiveSocialStateOnline;
  if (_friendsButton.hidden == online) {
    return;
  }
  _friendsButton.hidden = online;
  [self setNeedsLayout];
  if (online && _focusedAction == XeniaIOSInGameMenuActionFriends) {
    _focusedAction = XeniaIOSInGameMenuActionPauseEmulator;
  }
}

// Invites and friend requests waiting: the count follows "Friends" in the accent color.
- (void)setFriendsAttentionCount:(NSInteger)count {
  count = MAX(count, (NSInteger)0);
  [self updateFriendsButtonVisibility];
  if (_friendsAttentionCount == count) {
    return;
  }
  _friendsAttentionCount = count;
  UIButtonConfiguration* config = _friendsButton.configuration;
  NSString* title = NSLocalizedString(@"Friends",
                                      @"In-game menu button, opens friends, party and invites");
  UIFont* font = xe_scaled_system_font(UIFontTextStyleFootnote, 13.0, UIFontWeightSemibold);
  NSMutableAttributedString* text = [[[NSMutableAttributedString alloc]
      initWithString:title
          attributes:@{NSFontAttributeName : font}] autorelease];
  if (count) {
    [text appendAttributedString:[[[NSAttributedString alloc]
                                     initWithString:[NSString stringWithFormat:@"  %ld", (long)count]
                                         attributes:@{
                                           NSFontAttributeName : xe_scaled_system_font(
                                               UIFontTextStyleFootnote, 13.0, UIFontWeightBold),
                                           NSForegroundColorAttributeName : [XeniaTheme accent],
                                         }] autorelease]];
  }
  config.attributedTitle = text;
  config.image = [UIImage systemImageNamed:count ? @"person.2.fill" : @"person.2"];
  _friendsButton.configuration = config;
  _friendsButton.accessibilityValue =
      count ? [NSString localizedStringWithFormat:
                            NSLocalizedString(@"%ld waiting",
                                              @"VoiceOver value of the in-game Friends button; "
                                              @"%ld counts invites and friend requests"),
                            (long)count]
            : nil;
}

- (BOOL)emulatorPaused {
  return _emulatorPaused;
}

- (void)setEmulatorPaused:(BOOL)emulatorPaused {
  if (_emulatorPaused == emulatorPaused) {
    return;
  }
  _emulatorPaused = emulatorPaused;
  UIButtonConfiguration* config = _pauseEmulatorButton.configuration;
  config.image = [UIImage systemImageNamed:emulatorPaused ? @"play.fill" : @"pause.fill"];
  config.title = [self pauseEmulatorTitle];
  _pauseEmulatorButton.configuration = config;
  _pauseEmulatorButton.largeContentTitle = [self pauseEmulatorTitle];
  [self updateHeader];
  _pauseEmulatorButton.accessibilityLabel = [self pauseEmulatorAccessibilityLabel];
  _pauseEmulatorButton.accessibilityHint = [self pauseEmulatorHint];
}

- (void)setGraphicsHandler:(void (^)(void))handler {
  if (_graphicsHandler == handler) return;
  [_graphicsHandler release];
  _graphicsHandler = [handler copy];
}

- (void (^)(void))graphicsHandler {
  return _graphicsHandler;
}

- (BOOL)isOverlayVisible {
  return !self.hidden;
}

- (UIButton*)buttonForAction:(XeniaIOSInGameMenuAction)action {
  switch (action) {
    case XeniaIOSInGameMenuActionResume:
      return _resumeButton;
    case XeniaIOSInGameMenuActionEditControls:
      return _editControlsButton;
    case XeniaIOSInGameMenuActionAchievements:
      return _achievementsButton;
    case XeniaIOSInGameMenuActionDisplay:
      return _displayButton;
    case XeniaIOSInGameMenuActionSettings:
      return _settingsButton;
    case XeniaIOSInGameMenuActionLiveLog:
      return _liveLogButton;
    case XeniaIOSInGameMenuActionExit:
      return _exitButton;
    case XeniaIOSInGameMenuActionGraphics:
      return _graphicsButton;
    case XeniaIOSInGameMenuActionPauseEmulator:
      return _pauseEmulatorButton;
    case XeniaIOSInGameMenuActionFriends:
      return _friendsButton;
    case XeniaIOSInGameMenuActionMicrophone:
      return _microphoneButton;
    case XeniaIOSInGameMenuActionPicture:
      return _pictureButton;
    case XeniaIOSInGameMenuActionNone:
    default:
      return nil;
  }
}

- (NSArray<NSDictionary*>*)focusItems {
  NSMutableArray<UIButton*>* buttons = [NSMutableArray arrayWithObjects:_pictureButton,
                                                                       _resumeButton, nil];
  [buttons addObjectsFromArray:[self tileButtons]];
  [buttons addObjectsFromArray:[self secondaryButtons]];
  [buttons addObject:_exitButton];
  NSMutableArray<NSDictionary*>* items = [NSMutableArray array];
  for (UIButton* button in buttons) {
    if (button.hidden || !button.enabled || !button.window) {
      continue;
    }
    [items addObject:@{
      @"action" : @(button.tag),
      @"frame" : [NSValue valueWithCGRect:[button convertRect:button.bounds toView:self]]
    }];
  }
  return items;
}

- (BOOL)isActionEnabled:(XeniaIOSInGameMenuAction)action {
  UIButton* button = [self buttonForAction:action];
  return button && button.enabled && !button.hidden;
}

- (void)performControllerAction:(XeniaIOSInGameMenuAction)action {
  // Right from the menu's edge goes into the Online panel beside it.
  if (action == XeniaIOSInGameMenuActionOnlinePanel) {
    if (_onlinePanelOpen && _onlinePanelBeside) {
      [self giveOnlinePanelController];
    }
    return;
  }
  // Friends opens the panel, or goes into it when it is open already.
  if (action == XeniaIOSInGameMenuActionFriends && [self isActionEnabled:action]) {
    if (!_onlinePanelOpen) {
      [self toggleOnlinePanel];
    }
    [self giveOnlinePanelController];
    return;
  }
  [self performAction:action];
}

- (void)performAction:(XeniaIOSInGameMenuAction)action {
  UIButton* button = [self buttonForAction:action];
  if (!button || !button.enabled || button.hidden) {
    return;
  }
  // A controller can't move through a menu (on a Mac it is an AppKit menu), but it answers
  // alerts: a button whose click opens a menu (Mic, Quit Game from the dashboard) shows its
  // choices as one. Display opens its page through its action, menu or not.
  if (button == _editControlsButton && !xe_host_has_touch_screen()) {
    XeniaPresentMenuAsAlert(XeniaControllersMenu(), nil, [self presentingController], button);
    return;
  }
  if (button.showsMenuAsPrimaryAction && button.menu) {
    NSString* title = button == _exitButton
                          ? NSLocalizedString(@"Quit Game", @"In-game menu: exit choice title")
                          : button.accessibilityLabel;
    XeniaPresentMenuAsAlert(button.menu, title, [self presentingController], button);
    return;
  }
  [button sendActionsForControlEvents:UIControlEventTouchUpInside];
}

// The view controller the menu is shown in.
- (UIViewController*)presentingController {
  UIResponder* responder = self;
  while (responder && ![responder isKindOfClass:[UIViewController class]]) {
    responder = responder.nextResponder;
  }
  return (UIViewController*)responder;
}

- (void)setButton:(UIButton*)button controllerFocused:(BOOL)focused {
  if (!button) {
    return;
  }
  button.layer.borderWidth = focused ? 2.5 : 0.0;
  button.layer.borderColor = focused ? [XeniaTheme accent].CGColor : [UIColor clearColor].CGColor;
  button.layer.shadowColor = [XeniaTheme accent].CGColor;
  button.layer.shadowOpacity = focused ? 0.35f : 0.0f;
  button.layer.shadowRadius = focused ? 6.0f : 0.0f;
  button.layer.shadowOffset = CGSizeZero;
}

- (void)setControllerNavigationEnabled:(BOOL)enabled
                         focusedAction:(XeniaIOSInGameMenuAction)focusedAction {
  _controllerNavigationEnabled = enabled;
  _focusedAction = enabled ? focusedAction : XeniaIOSInGameMenuActionNone;
  // While the controller is in the Online panel, the ring is there instead.
  const BOOL menu_ring = _controllerNavigationEnabled && !_onlinePanelHasController;

  [self setButton:_resumeButton
      controllerFocused:menu_ring && _focusedAction == XeniaIOSInGameMenuActionResume];
  [self setButton:_editControlsButton
      controllerFocused:menu_ring && _focusedAction == XeniaIOSInGameMenuActionEditControls];
  [self setButton:_achievementsButton
      controllerFocused:menu_ring && _focusedAction == XeniaIOSInGameMenuActionAchievements];
  [self setButton:_displayButton
      controllerFocused:menu_ring && _focusedAction == XeniaIOSInGameMenuActionDisplay];
  [self setButton:_settingsButton
      controllerFocused:menu_ring && _focusedAction == XeniaIOSInGameMenuActionSettings];
  [self setButton:_liveLogButton
      controllerFocused:menu_ring && _focusedAction == XeniaIOSInGameMenuActionLiveLog];
  [self setButton:_graphicsButton
      controllerFocused:menu_ring && _focusedAction == XeniaIOSInGameMenuActionGraphics];
  [self setButton:_exitButton
      controllerFocused:menu_ring && _focusedAction == XeniaIOSInGameMenuActionExit];
  [self setButton:_pauseEmulatorButton
      controllerFocused:menu_ring && _focusedAction == XeniaIOSInGameMenuActionPauseEmulator];
  [self setButton:_friendsButton
      controllerFocused:menu_ring && _focusedAction == XeniaIOSInGameMenuActionFriends];
  [self setButton:_microphoneButton
      controllerFocused:menu_ring && _focusedAction == XeniaIOSInGameMenuActionMicrophone];
  _onlinePanel.controllerFocusShown =
      _controllerNavigationEnabled && _onlinePanelHasController && _onlinePanelOpen;
  _displayPage.controllerFocusShown = _controllerNavigationEnabled && _displayPageVisible;
}

- (void)setOverlayVisible:(BOOL)visible
                 animated:(BOOL)animated
               completion:(void (^)(BOOL finished))completion {
  self.userInteractionEnabled = visible;
  if (!visible) {
    [self hideOnlinePanelAnimated:NO];
    [self hideDisplayPage];
  }
  if (visible) {
    [self updateThermalNotice];
    [self updateHeader];
    [self updateFriendsButtonVisibility];
    [self updateMicrophoneButton];
    _volumeSlider.value = float(cvars::volume);
    // After layout, so the room beside the menu is known.
    XeniaIOSInGameMenuOverlay* retained = [self retain];
    dispatch_async(dispatch_get_main_queue(), ^{
      [retained openOnlinePanelIfUseful];
      [retained release];
    });
  }
  if (visible == !self.hidden) {
    if (completion) {
      completion(YES);
    }
    return;
  }

  if (!animated) {
    self.hidden = !visible;
    self.alpha = visible ? 1.0 : 0.0;
    if (!visible) {
      self.alpha = 1.0;
    }
    if (completion) {
      completion(YES);
    }
    return;
  }

  if (visible) {
    self.alpha = 0.0;
    self.hidden = NO;
    [UIView animateWithDuration:0.18
        animations:^{
          self.alpha = 1.0;
        }
        completion:completion];
  } else {
    [UIView animateWithDuration:0.15
        animations:^{
          self.alpha = 0.0;
        }
        completion:^(BOOL finished) {
          self.hidden = YES;
          self.alpha = 1.0;
          if (completion) {
            completion(finished);
          }
        }];
  }
}

- (void)updateThermalNotice {
  _thermalLabel.hidden =
      [NSProcessInfo processInfo].thermalState < NSProcessInfoThermalStateSerious;
}

- (void)thermalStateChanged:(NSNotification*)__unused note {
  dispatch_async(dispatch_get_main_queue(), ^{
    [self updateThermalNotice];
  });
}

// How far the card keeps in from each edge of this view: the safe area of the window it is in
// (the home indicator, the camera, a status column down one side), so the card is whole on the
// screen and as wide as the screen allows, whatever the game view around it has been given for
// insets. Only a view not yet in a window falls back on its own safe area.
- (UIEdgeInsets)roomInsets {
  UIEdgeInsets insets = UIEdgeInsetsZero;
  UIWindow* window = self.window;
  if (!window) {
    insets = self.safeAreaInsets;
  } else if (!CGRectIsEmpty(self.bounds)) {
    const CGRect safe = UIEdgeInsetsInsetRect(window.bounds, window.safeAreaInsets);
    const CGRect mine = [self convertRect:self.bounds toView:window];
    insets.top = MAX(insets.top, CGRectGetMinY(safe) - CGRectGetMinY(mine));
    insets.left = MAX(insets.left, CGRectGetMinX(safe) - CGRectGetMinX(mine));
    insets.bottom = MAX(insets.bottom, CGRectGetMaxY(mine) - CGRectGetMaxY(safe));
    insets.right = MAX(insets.right, CGRectGetMaxX(mine) - CGRectGetMaxX(safe));
  }
  // A real safe area is a camera, a status column or the home indicator, never most of the
  // window: whatever the geometry says, the card keeps at least 60% of the width and height.
  const CGFloat side_cap = self.bounds.size.width * 0.2;
  const CGFloat edge_cap = self.bounds.size.height * 0.2;
  insets.top = MIN(MAX(insets.top, 0.0), edge_cap);
  insets.left = MIN(MAX(insets.left, 0.0), side_cap);
  insets.bottom = MIN(MAX(insets.bottom, 0.0), edge_cap);
  insets.right = MIN(MAX(insets.right, 0.0), side_cap);
  return insets;
}

- (void)didMoveToWindow {
  [super didMoveToWindow];
  [self setNeedsLayout];
}

- (void)safeAreaInsetsDidChange {
  [super safeAreaInsetsDidChange];
  [self setNeedsLayout];
}

- (void)layoutSubviews {
  const UIEdgeInsets insets = [self roomInsets];
  _roomConstraints[0].constant = insets.top;
  _roomConstraints[1].constant = insets.left;
  _roomConstraints[2].constant = insets.bottom;
  _roomConstraints[3].constant = insets.right;
  [super layoutSubviews];
  CGRect safeFrame = UIEdgeInsetsInsetRect(self.bounds, insets);
  const CGFloat width = safeFrame.size.width;
  const CGFloat height = safeFrame.size.height;
  // The card follows the room it has, not the device: a short wide window is two panes, a narrow
  // one (a phone upright, Split View, Slide Over) a sheet on the bottom edge, any other a centered
  // card, larger on a big screen.
  const BOOL short_wide = width > height && height < 460.0 && width >= 560.0;
  const NSInteger arrangement = short_wide ? 2 : (width < 600.0 ? 0 : 1);
  const BOOL compact = height < 460.0 && width > height;
  const CGFloat scale = (arrangement == 1 && MIN(width, height) >= 700.0) ? 1.25 : 1.0;
  const BOOL sheet = arrangement == 0;
  const CGFloat sheet_inset = sheet ? insets.bottom : 0.0;
  // A sheet is as wide as the room beside any status column; a card keeps a margin from it.
  CGFloat menu_width = arrangement == 2   ? MIN(780.0, width - 24.0)
                       : arrangement == 0 ? width
                                          : MIN(520.0 * scale, width - 24.0);
  menu_width = MAX(menu_width, MIN(280.0, width - 24.0));
  // With the Online panel beside it, the menu gives up the room the panel needs.
  if (_onlinePanelOpen && [self onlinePanelFitsBeside]) {
    menu_width = MIN(menu_width, width - 24.0 - kOnlinePanelGap - kXeniaOnlinePanelWidth);
  }
  _panelWidthConstraint.constant = menu_width;
  // A sheet is flush to the bottom and side edges, rounded at the top; the others float.
  if (_panelBottomConstraint.active != sheet) {
    _panelCenterYConstraint.active = !sheet;
    _panelMaxBottomConstraint.active = !sheet;
    _panelBottomConstraint.active = sheet;
  }
  _panelLeadingConstraint.constant = sheet ? 0.0 : 12.0;
  _panelTrailingConstraint.constant = sheet ? 0.0 : -12.0;
  const CACornerMask corners = sheet ? (kCALayerMinXMinYCorner | kCALayerMaxXMinYCorner)
                                     : (kCALayerMinXMinYCorner | kCALayerMaxXMinYCorner |
                                        kCALayerMinXMaxYCorner | kCALayerMaxXMaxYCorner);
  _panel.layer.maskedCorners = corners;
  _panelBackdrop.layer.maskedCorners = corners;
  _scroll.layer.maskedCorners = corners;
  _grabber.hidden = !sheet;
  _displayPage.bottomInset = sheet_inset;
  // The Display page is as tall as the room allows, up to what its rows need.
  const CGFloat available =
      sheet ? self.bounds.size.height - safeFrame.origin.y - 8.0 : height - 16.0;
  // At a larger text size its rows need more room, so it takes the room there is.
  const CGFloat text_scale =
      MAX(1.0, [[UIFontMetrics defaultMetrics] scaledValueForValue:1.0
                                     compatibleWithTraitCollection:self.traitCollection]);
  _displayPageMinHeightConstraint.constant = MIN(560.0 * scale * text_scale, MAX(available, 200.0));
  if (!_hasAppliedMenuLayout || _appliedCompactLandscape != compact ||
      _arrangement != arrangement || _appliedScale != scale || _appliedSheetInset != sheet_inset) {
    _hasAppliedMenuLayout = YES;
    _appliedCompactLandscape = compact;
    _appliedScale = scale;
    _metricScale = scale;
    _appliedSheetInset = sheet_inset;
    _sheetBottomInset = sheet_inset;
    if (_arrangement != arrangement) {
      [self applyArrangement:arrangement];
    } else {
      [self applyMetricsCompact:compact];
    }
    _tileColumns = 0;
    _secondaryColumns = 0;
  }
  // After the layout, which gives the grids their width.
  [_panel layoutIfNeeded];
  [self layoutGrids];
  [_panel layoutIfNeeded];
  [_panel layoutIfNeeded];
  if (_onlinePanelOpen && [self onlinePanelFitsBeside] != _onlinePanelBeside) {
    [self placeOnlinePanel];
  }
  // The window's geometry can settle after this view's (a rotation, a fold): look again once it
  // has, and lay out afresh if the room turned out different.
  _appliedRoomInsets = insets;
  if (!_roomRecheckPending) {
    _roomRecheckPending = YES;
    XeniaIOSInGameMenuOverlay* retained = [self retain];
    dispatch_async(dispatch_get_main_queue(), ^{
      retained->_roomRecheckPending = NO;
      if (!UIEdgeInsetsEqualToEdgeInsets([retained roomInsets], retained->_appliedRoomInsets)) {
        [retained setNeedsLayout];
      }
      [retained release];
    });
  }
}

#pragma mark Online panel

// Beside the menu when both fit side by side, the menu a little narrower (a phone in landscape, an
// iPad); else it drops down under the pill, over the menu (a phone in portrait).
- (BOOL)onlinePanelFitsBeside {
  const CGRect safe = UIEdgeInsetsInsetRect(self.bounds, [self roomInsets]);
  return safe.size.width - 24.0 - kOnlinePanelGap - kXeniaOnlinePanelWidth >= kMenuWidthBesidePanel;
}

- (void)placeOnlinePanel {
  [NSLayoutConstraint deactivateConstraints:_onlinePanelConstraints];
  [_onlinePanelConstraints release];
  _onlinePanelBeside = [self onlinePanelFitsBeside];
  UILayoutGuide* safe = _roomGuide;
  NSMutableArray<NSLayoutConstraint*>* constraints = [NSMutableArray array];
  if (_onlinePanelBeside) {
    // The pair is centred: the menu moves left by half the panel.
    _panelCenterXConstraint.constant = -(kXeniaOnlinePanelWidth + kOnlinePanelGap) / 2.0;
    [constraints addObjectsFromArray:@[
      [_onlinePanel.leadingAnchor constraintEqualToAnchor:_panel.trailingAnchor
                                                 constant:kOnlinePanelGap],
      [_onlinePanel.widthAnchor constraintEqualToConstant:kXeniaOnlinePanelWidth],
      [_onlinePanel.topAnchor constraintEqualToAnchor:_panel.topAnchor],
      [_onlinePanel.bottomAnchor constraintLessThanOrEqualToAnchor:_panel.bottomAnchor],
    ]];
  } else {
    _panelCenterXConstraint.constant = 0.0;
    NSLayoutConstraint* width =
        [_onlinePanel.widthAnchor constraintEqualToConstant:kXeniaOnlinePanelWidth];
    width.priority = UILayoutPriorityDefaultHigh;
    [constraints addObjectsFromArray:@[
      [_onlinePanel.topAnchor constraintEqualToAnchor:_systemLinkLabel.bottomAnchor constant:8.0],
      [_onlinePanel.trailingAnchor constraintEqualToAnchor:_panel.trailingAnchor constant:-10.0],
      [_onlinePanel.leadingAnchor constraintGreaterThanOrEqualToAnchor:_panel.leadingAnchor
                                                              constant:10.0],
      width,
      [_onlinePanel.bottomAnchor constraintLessThanOrEqualToAnchor:safe.bottomAnchor constant:-8.0],
    ]];
  }
  _onlineDismissArea.hidden = _onlinePanelBeside;
  _onlinePanelConstraints = [constraints copy];
  [NSLayoutConstraint activateConstraints:_onlinePanelConstraints];
}

// What the player last chose for the panel beside the menu: closed, so it stays closed.
static NSString* const kOnlinePanelClosedKey = @"XeniaOnlinePanelClosedByPlayer";

- (void)toggleOnlinePanel {
  const BOOL beside = [self onlinePanelFitsBeside];
  if (_onlinePanelOpen) {
    if (beside) {
      [[NSUserDefaults standardUserDefaults] setBool:YES forKey:kOnlinePanelClosedKey];
    }
    [self hideOnlinePanelAnimated:YES];
    return;
  }
  if (beside) {
    [[NSUserDefaults standardUserDefaults] removeObjectForKey:kOnlinePanelClosedKey];
  }
  [self openOnlinePanelAnimated:YES];
}

// Beside the menu there's room, so the panel opens by itself when there's something in it:
// an invite, a party, or a friend online. Closing it once keeps it closed.
- (void)openOnlinePanelIfUseful {
  XeniaLiveSocial* social = [XeniaLiveSocial shared];
  if (_onlinePanelOpen || self.hidden || social.state != XeniaLiveSocialStateOnline ||
      ![self onlinePanelFitsBeside] ||
      [[NSUserDefaults standardUserDefaults] boolForKey:kOnlinePanelClosedKey]) {
    return;
  }
  if (social.attentionCount > 0 || social.partyMembers.count > 0 || social.onlineFriendCount > 0) {
    [self openOnlinePanelAnimated:NO];
  }
}

- (void)openOnlinePanelAnimated:(BOOL)animated {
  if (_onlinePanelOpen) {
    return;
  }
  if (!_onlinePanel) {
    __unsafe_unretained XeniaIOSInGameMenuOverlay* unsafe_self = self;
    // Below the panel, over the menu: a tap beside a dropped-down panel closes it.
    _onlineDismissArea = [xe_make_custom_button_of_type(UIButtonTypeCustom) retain];
    _onlineDismissArea.frame = self.bounds;
    _onlineDismissArea.autoresizingMask =
        UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    _onlineDismissArea.isAccessibilityElement = NO;
    [_onlineDismissArea addAction:[UIAction actionWithHandler:^(__kindof UIAction* __unused a) {
                          [unsafe_self hideOnlinePanelAnimated:YES];
                        }]
                 forControlEvents:UIControlEventTouchUpInside];
    [self addSubview:_onlineDismissArea];
    _onlinePanel = [[XeniaIOSOnlinePanel alloc] initWithFrame:CGRectZero];
    _onlinePanel.acceptInviteHandler = ^(XeniaLiveInvite* invite) {
      if (unsafe_self->_onlineAcceptInviteHandler) {
        unsafe_self->_onlineAcceptInviteHandler(invite);
      }
    };
    _onlinePanel.joinFriendHandler = ^(XeniaLiveFriend* peer) {
      if (unsafe_self->_onlineJoinFriendHandler) {
        unsafe_self->_onlineJoinFriendHandler(peer);
      }
    };
    [self addSubview:_onlinePanel];
  }
  [_onlinePanel showList];
  _onlinePanelOpen = YES;
  _onlinePanel.hidden = NO;
  [self placeOnlinePanel];
  [self setNeedsLayout];
  if (!animated) {
    _onlinePanel.alpha = 1.0;
    _onlinePanel.transform = CGAffineTransformIdentity;
    [self layoutIfNeeded];
    UIAccessibilityPostNotification(UIAccessibilityLayoutChangedNotification, _onlinePanel);
    return;
  }
  _onlinePanel.alpha = 0.0;
  _onlinePanel.transform = _onlinePanelBeside ? CGAffineTransformMakeTranslation(-16.0, 0.0)
                                              : CGAffineTransformMakeTranslation(0.0, -12.0);
  [UIView animateWithDuration:0.28
                        delay:0.0
       usingSpringWithDamping:0.9
        initialSpringVelocity:0.0
                      options:UIViewAnimationOptionBeginFromCurrentState
                   animations:^{
                     self->_onlinePanel.alpha = 1.0;
                     self->_onlinePanel.transform = CGAffineTransformIdentity;
                     [self layoutIfNeeded];
                   }
                   completion:nil];
  UIAccessibilityPostNotification(UIAccessibilityLayoutChangedNotification, _onlinePanel);
}

- (void)hideOnlinePanel {
  [self hideOnlinePanelAnimated:YES];
}

- (void)hideOnlinePanelAnimated:(BOOL)animated {
  if (!_onlinePanelOpen) {
    return;
  }
  _onlinePanelOpen = NO;
  if (_onlinePanelHasController) {
    // The controller comes back to the menu.
    _onlinePanelHasController = NO;
    [self setControllerNavigationEnabled:_controllerNavigationEnabled focusedAction:_focusedAction];
  }
  [self.window endEditing:YES];
  _onlineDismissArea.hidden = YES;
  [self setNeedsLayout];
  _panelCenterXConstraint.constant = 0.0;
  void (^finish)(BOOL) = ^(BOOL __unused finished) {
    self->_onlinePanel.hidden = YES;
    self->_onlinePanel.alpha = 1.0;
    self->_onlinePanel.transform = CGAffineTransformIdentity;
  };
  if (!animated) {
    finish(YES);
    [self setNeedsLayout];
    return;
  }
  [UIView animateWithDuration:0.2
                   animations:^{
                     self->_onlinePanel.alpha = 0.0;
                     [self layoutIfNeeded];
                   }
                   completion:finish];
}

- (void)resumePressed:(UIButton*)__unused sender {
  if (_resumeHandler) {
    _resumeHandler();
  }
}

- (void)editControlsPressed:(UIButton*)__unused sender {
  if (_editControlsHandler) {
    _editControlsHandler();
  }
}

- (void)achievementsPressed:(UIButton*)__unused sender {
  if (_achievementsHandler) {
    _achievementsHandler();
  }
}

- (void)settingsPressed:(UIButton*)__unused sender {
  if (_settingsHandler) {
    _settingsHandler();
  }
}

- (void)liveLogPressed:(UIButton*)__unused sender {
  if (_liveLogHandler) {
    _liveLogHandler();
  }
}

- (void)graphicsPressed:(UIButton*)__unused sender {
  if (_graphicsHandler) {
    _graphicsHandler();
  }
}

// Display opens its own page in the menu: every display option is a row there.
- (void)displayPressed:(UIButton*)__unused sender {
  [self showDisplayPage];
}

- (void)picturePressed:(UIButton*)__unused sender {
  [self showPicturePage];
}

- (void)setPictureTitle:(NSString*)title subtitle:(NSString*)subtitle {
  _pictureButton.hidden = title.length == 0;
  UIButtonConfiguration* config = [[_pictureButton.configuration copy] autorelease];
  if (title.length && (![config.title isEqualToString:title] ||
                       ![config.subtitle isEqualToString:subtitle])) {  // Else no new layout.
    config.title = title;
    config.subtitle = subtitle;
    config.subtitleTextAttributesTransformer = ^NSDictionary*(NSDictionary* attributes) {
      NSMutableDictionary* out = [[attributes mutableCopy] autorelease];
      out[NSForegroundColorAttributeName] = [XeniaTheme textSecondary];
      return out;
    };
    _pictureButton.configuration = config;
    _pictureButton.accessibilityLabel = [NSString stringWithFormat:@"%@. %@", title, subtitle];
  }
}

- (void)showPicturePage {
  if (_displayPageVisible) {
    return;
  }
  _picturePageVisible = YES;
  _displayPage.pageTitle = NSLocalizedString(@"Picture", @"Title of the Picture page");
  if (_pictureHandler) {
    _pictureHandler();
  }
  [self openDisplayPage];
}

- (NSArray<XeniaIOSDisplayRow*>*)displayRows {
  return _displayRows;
}

- (void)setDisplayRows:(NSArray<XeniaIOSDisplayRow*>*)rows {
  [_displayRows autorelease];
  _displayRows = [rows copy];
  _displayPage.rows = _displayRows;
}

- (void (^)(void))displayHandler {
  return _displayHandler;
}

- (void)setDisplayHandler:(void (^)(void))handler {
  [_displayHandler autorelease];
  _displayHandler = [handler copy];
}

- (BOOL)displayPageVisible {
  return _displayPageVisible;
}

- (void)showDisplayPage {
  if (_displayPageVisible) {
    return;
  }
  _picturePageVisible = NO;
  _displayPage.pageTitle = NSLocalizedString(@"Display", @"Title of the Display page");
  if (_displayHandler) {
    // The rows are built as the page opens, so they show what is set now.
    _displayHandler();
  }
  [self openDisplayPage];
}

- (void)openDisplayPage {
  _displayPageVisible = YES;
  _displayPage.hidden = NO;
  _scroll.alpha = 0.0;
  _scroll.userInteractionEnabled = NO;
  _scroll.accessibilityElementsHidden = YES;
  _displayPageMinHeightConstraint.active = YES;
  [_displayPage focusFirstRow];
  _displayPage.controllerFocusShown = _controllerNavigationEnabled;
  [self setNeedsLayout];
  UIAccessibilityPostNotification(UIAccessibilityScreenChangedNotification, _displayPage);
}

- (void)hideDisplayPage {
  if (!_displayPageVisible) {
    return;
  }
  _displayPageVisible = NO;
  _displayPage.hidden = YES;
  _displayPage.controllerFocusShown = NO;
  _scroll.alpha = 1.0;
  _scroll.userInteractionEnabled = YES;
  _scroll.accessibilityElementsHidden = NO;
  _displayPageMinHeightConstraint.active = NO;
  [self setNeedsLayout];
  UIAccessibilityPostNotification(UIAccessibilityScreenChangedNotification,
                                  _picturePageVisible ? _pictureButton : _displayButton);
  _picturePageVisible = NO;
}

- (void)handleDisplayPageInput:(XeniaIOSDisplayPageInput)input {
  [_displayPage handleInput:input];
}

- (BOOL)controllerPageActive {
  return _displayPageVisible || (_onlinePanelOpen && _onlinePanelHasController);
}

- (void)handleControllerPageInput:(XeniaIOSDisplayPageInput)input {
  if (_displayPageVisible) {
    [_displayPage handleInput:input];
    return;
  }
  if (!_onlinePanelOpen || !_onlinePanelHasController) {
    return;
  }
  switch (input) {
    case XeniaIOSDisplayPageInputUp:
      [_onlinePanel moveControllerFocusX:0 y:-1];
      break;
    case XeniaIOSDisplayPageInputDown:
      [_onlinePanel moveControllerFocusX:0 y:1];
      break;
    case XeniaIOSDisplayPageInputLeft:
      [_onlinePanel moveControllerFocusX:-1 y:0];
      break;
    case XeniaIOSDisplayPageInputRight:
      [_onlinePanel moveControllerFocusX:1 y:0];
      break;
    case XeniaIOSDisplayPageInputAccept:
      [_onlinePanel activateControllerFocus];
      break;
    case XeniaIOSDisplayPageInputBack:
      // Back a page, and from the first page out of the panel, closing it as Friends does.
      if (![_onlinePanel goBack]) {
        [self toggleOnlinePanel];
      }
      break;
  }
}

// The controller goes into the Online panel: its ring moves from the menu to the panel.
- (void)giveOnlinePanelController {
  _onlinePanelHasController = YES;
  [self layoutIfNeeded];
  [self setControllerNavigationEnabled:_controllerNavigationEnabled focusedAction:_focusedAction];
}

- (void)friendsPressed:(UIButton*)__unused sender {
  // The same Online panel as the pill; signed out, it says why and how to go online.
  [self toggleOnlinePanel];
}

- (void)pauseEmulatorPressed:(UIButton*)__unused sender {
  if (_pauseEmulatorHandler) {
    _pauseEmulatorHandler();
  }
}

- (NSString*)exitAccessibilityHint {
  return _exitsToDashboard
             ? NSLocalizedString(@"Stops the game. Choose the Xbox 360 Dashboard or the library.",
                                 @"VoiceOver hint for the Exit button in a game the dashboard "
                                 @"started")
             : NSLocalizedString(@"Stops the game and returns to the library.",
                                 @"VoiceOver hint for the Exit button");
}

- (void)updateExitMenu {
  _exitButton.accessibilityHint = [self exitAccessibilityHint];
  // One or the other: a tap quits to the library, or opens the choice.
  [_exitButton removeTarget:self
                     action:@selector(exitPressed:)
           forControlEvents:UIControlEventTouchUpInside];
  if (!_exitsToDashboard) {
    _exitButton.showsMenuAsPrimaryAction = NO;
    _exitButton.menu = nil;
    [_exitButton addTarget:self
                    action:@selector(exitPressed:)
          forControlEvents:UIControlEventTouchUpInside];
    return;
  }
  __unsafe_unretained XeniaIOSInGameMenuOverlay* unsafe_self = self;
  UIAction* dashboard = [UIAction
      actionWithTitle:NSLocalizedString(@"Quit to Dashboard",
                                        @"In-game menu: leaves a game the Xbox 360 Dashboard "
                                        @"started for the dashboard")
                image:[UIImage systemImageNamed:@"arrow.uturn.backward"]
           identifier:nil
              handler:^(__kindof UIAction* __unused action) {
                if (unsafe_self->_exitToDashboardHandler) {
                  unsafe_self->_exitToDashboardHandler();
                }
              }];
  dashboard.attributes = UIMenuElementAttributesDestructive;
  UIAction* library = [UIAction
      actionWithTitle:NSLocalizedString(@"Quit to Library",
                                        @"In-game menu: leaves a game the Xbox 360 Dashboard "
                                        @"started for the XeniOS library")
                image:[UIImage systemImageNamed:@"square.grid.2x2"]
           identifier:nil
              handler:^(__kindof UIAction* __unused action) {
                [unsafe_self exitPressed:nil];
              }];
  library.attributes = UIMenuElementAttributesDestructive;
  _exitButton.menu = [UIMenu menuWithTitle:@"" children:@[ dashboard, library ]];
  _exitButton.showsMenuAsPrimaryAction = YES;
}

- (void)setExitsToDashboard:(BOOL)exitsToDashboard {
  if (_exitsToDashboard == exitsToDashboard) {
    return;
  }
  _exitsToDashboard = exitsToDashboard;
  [self updateExitMenu];
}

- (void)exitPressed:(UIButton*)__unused sender {
  if (_exitHandler) {
    _exitHandler();
  }
}

@end
