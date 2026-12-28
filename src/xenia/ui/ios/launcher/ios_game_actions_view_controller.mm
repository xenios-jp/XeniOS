/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/launcher/ios_game_actions_view_controller.h"

#include <algorithm>
#include <set>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "xenia/patcher/patch_db.h"
#import "xenia/ui/ios/app/windowed_app_context_ios.h"
#import "xenia/ui/ios/launcher/ios_compat_data.h"
#import "xenia/ui/ios/launcher/ios_content_management.h"
#import "xenia/ui/ios/launcher/ios_game_art.h"
#import "xenia/ui/ios/launcher/ios_game_content_view_controller.h"
#import "xenia/ui/ios/launcher/ios_game_patches_view_controller.h"
#import "xenia/ui/ios/launcher/ios_patch_kinds.h"
#import "xenia/ui/ios/launcher/ios_system_link_view_controller.h"
#import "xenia/ui/ios/launcher/ios_zar_conversion_coordinator.h"
#import "xenia/ui/ios/shared/ios_art_wash.h"
#import "xenia/ui/ios/shared/ios_host_capabilities.h"
#import "xenia/ui/ios/shared/ios_mac_form.h"
#import "xenia/ui/ios/shared/ios_online_features.h"
#import "xenia/ui/ios/shared/ios_system_link.h"
#include "xenia/ui/ios/shared/ios_system_utils.h"
#import "xenia/ui/ios/shared/ios_theme.h"
#import "xenia/ui/ios/shared/ios_theme_controls.h"

namespace {

struct XeniaIOSGameActionRow {
  XeniaIOSGameAction action;
  NSString* title;
  NSString* symbol;
};

// The art's height, behind the status bar, before it fades into the page.
constexpr CGFloat kArtHeight = 330.0;
constexpr CGFloat kArtHeightShort = 230.0;
constexpr CGFloat kMargin = 20.0;
constexpr CGFloat kCoverWidth = 88.0;
// Where a row's title starts after its symbol, which the patch switches under Patches line up with.
constexpr CGFloat kSymbolWidth = 24.0;
constexpr CGFloat kSymbolPadding = 16.0;
NSString* const kActionCellIdentifier = @"XeniaIOSGameActionCell";
NSString* const kChildCellIdentifier = @"XeniaIOSGameChildCell";

UIButton* NewGlassCircle(NSString* symbol, CGFloat side, NSString* label) {
  UIButtonConfiguration* config = [UIButtonConfiguration glassButtonConfiguration];
  config.image = [UIImage
      systemImageNamed:symbol
      withConfiguration:[UIImageSymbolConfiguration configurationWithTextStyle:UIFontTextStyleBody
                                                                         scale:
                                                                             UIImageSymbolScaleLarge]];
  config.baseForegroundColor = UIColor.whiteColor;
  config.cornerStyle = UIButtonConfigurationCornerStyleCapsule;
  UIButton* button = xe_make_button(config, nil);
  button.translatesAutoresizingMaskIntoConstraints = NO;
  button.accessibilityLabel = label;
  // A symbol alone: its name shows on hover with a pointer, and on a press and hold at the
  // larger text sizes.
  button.toolTip = label;
  button.showsLargeContentViewer = YES;
  button.largeContentTitle = label;
  button.largeContentImage = [UIImage systemImageNamed:symbol];
  [button addInteraction:[[[UILargeContentViewerInteraction alloc] init] autorelease]];
  [NSLayoutConstraint activateConstraints:@[
    [button.widthAnchor constraintEqualToConstant:side],
    [button.heightAnchor constraintEqualToConstant:side],
  ]];
  return button;
}

}  // namespace

NSNotificationName const XeniaGamePatchesDidChangeNotification =
    @"XeniaGamePatchesDidChangeNotification";

// What a row under a heading is.
typedef NS_ENUM(NSInteger, XeniaGameRowChildKind) {
  XeniaGameRowChildKindInfo,    // reads only
  XeniaGameRowChildKindItem,    // a thing to pick, such as a disc
  XeniaGameRowChildKindButton,  // does something
  XeniaGameRowChildKindSwitch,
  XeniaGameRowChildKindCheck,   // one of a set; |on| is the chosen one
};

// A row under a heading on the game page.
@interface XeniaGameRowChild : NSObject
@property(nonatomic, assign) XeniaGameRowChildKind kind;
@property(nonatomic, copy) NSString* title;
@property(nonatomic, copy) NSString* detail;
// Leads the row when set, such as an add-on's thumbnail.
@property(nonatomic, retain) UIImage* image;
@property(nonatomic, assign) BOOL on;
@property(nonatomic, assign) BOOL destructive;
// A group's title on a page without the panel's section headers: small capitals, in |color|.
@property(nonatomic, assign) BOOL heading;
@property(nonatomic, retain) UIColor* color;
// It opens a page of its own, so it has a chevron.
@property(nonatomic, assign) BOOL opensPage;
// It leaves the app (a web page), so it has an arrow out.
@property(nonatomic, assign) BOOL opensLink;
// A tap copies what it shows (its handler does), so it has a copy symbol.
@property(nonatomic, assign) BOOL copies;
// A tap opens or closes rows under it, where it is (|on|: open), so it has a chevron that turns.
@property(nonatomic, assign) BOOL opensInPlace;
// A tap, or a switch flipped (|on| is already the new state).
@property(nonatomic, copy) void (^handler)(XeniaGameRowChild* child, UIView* source);
// Swiping it away: the swipe action's title and what it does.
@property(nonatomic, copy) NSString* deleteTitle;
@property(nonatomic, copy) void (^deleteHandler)(UIView* source);
@end

@implementation XeniaGameRowChild
- (void)dealloc {
  [_title release];
  [_detail release];
  [_image release];
  [_handler release];
  [_deleteTitle release];
  [_deleteHandler release];
  [_color release];
  [super dealloc];
}
@end

@interface XeniaIOSGameActionsViewController () <UITableViewDataSource, UITableViewDelegate>
@end

@implementation XeniaIOSGameActionsViewController {
  NSString* game_title_;
  uint32_t title_id_;
  BOOL supports_compatibility_;
  BOOL supports_manage_content_;
  BOOL supports_disc_selection_;
  BOOL supports_patches_;
  BOOL supports_zar_conversion_;
  NSArray<NSValue*>* rows_;
  void (^action_handler_)(XeniaIOSGameAction action);
  NSString* status_text_;
  UIColor* status_color_;

  UITableView* table_view_;
  UIView* header_;
  UIImageView* art_view_;
  CAGradientLayer* art_fade_;
  CAGradientLayer* art_top_;
  UIImageView* cover_view_;
  // fallbackIcon in the middle of the cover's card, and whether the art behind is its blur.
  UIImageView* icon_view_;
  BOOL art_is_icon_;
  UIStackView* title_stack_;
  UIStackView* button_row_;
  UIButton* close_button_;
  UIButton* more_button_;
  UIVisualEffectView* top_bar_;
  UILabel* top_title_;
  NSLayoutConstraint* cover_top_;

  xe::ui::IOSWindowedAppContext* app_context_;
  // Each patch with the file it comes from, read when Patches first opens.
  std::vector<std::pair<std::string, xe::ui::IOSPatchEntrySummary>> patches_;
  BOOL patches_loaded_;
  // The files as read, for the tab's layout (XeniaPatchLayoutForFiles), and whether the game has
  // a title update installed, read with them.
  std::vector<xe::ui::IOSPatchFileSummary> patch_files_;
  BOOL title_update_installed_;
  // The version the patches were last applied to (0 before the game ran), its name in the
  // file if the file knows it, and the patches that were wanted but are not for it.
  uint64_t module_hash_;
  std::string build_;
  std::string patch_title_name_;
  std::vector<std::string> unavailable_;
  BOOL shows_rows_only_;
  // The rows open under each heading that is open, by action.
  NSMutableDictionary<NSNumber*, NSArray<XeniaGameRowChild*>*>* shown_children_;
  std::vector<IOSInstalledContentEntry> content_;
  std::vector<IOSInstalledContentEntry> available_updates_;
  BOOL content_loaded_;
  uint64_t content_generation_;
  XeniaGameContentImporter* content_importer_;
  id<XeniaGameContentHost> content_host_;  // not retained
  NSArray<NSString*>* disc_labels_;
  NSArray<NSString*>* disc_details_;
  void (^disc_handler_)(NSUInteger disc_index);
  NSString* compatibility_status_;
  NSString* compatibility_performance_;
  NSString* compatibility_notes_;
  void (^conversion_choices_loader_)(void (^)(NSString*, BOOL,
                                              NSArray<XeniaIOSZarConversionChoice*>*));
  NSString* conversion_summary_;
  NSArray<XeniaIOSZarConversionChoice*>* conversion_choices_;
  BOOL conversion_loading_;
  NSString* delete_title_;
  XeniaGamePagePart page_part_;
  // A panel's Patches tab: its groups, each @{title, color, rows}; the title and colour may be
  // missing. The patches load off the main thread there, the newest load wins.
  NSArray<NSDictionary*>* panel_sections_;
  // The Patches tab's list of patches for other versions of the game is open.
  BOOL panel_others_open_;
  uint64_t patches_generation_;
  std::string copy_path_;
  // Why the copy's patch check couldn't check it (a CopyCheckFailure name), or empty.
  std::string copy_failure_;
}

@synthesize actionHandler = action_handler_;
@synthesize statusText = status_text_;
@synthesize statusColor = status_color_;
@synthesize appContext = app_context_;
@synthesize copyPath = copy_path_;
@synthesize showsRowsOnly = shows_rows_only_;
@synthesize discLabels = disc_labels_;
@synthesize discDetails = disc_details_;
@synthesize discHandler = disc_handler_;
@synthesize partReadyHandler = part_ready_handler_;
@synthesize contentHost = content_host_;
@synthesize compatibilityStatus = compatibility_status_;
@synthesize compatibilityPerformance = compatibility_performance_;
@synthesize compatibilityNotes = compatibility_notes_;
@synthesize conversionChoicesLoader = conversion_choices_loader_;
@synthesize deleteTitle = delete_title_;
@synthesize fallbackIcon = fallback_icon_;
@synthesize pagePart = page_part_;

- (instancetype)initWithGameTitle:(NSString*)gameTitle
                          titleID:(uint32_t)titleID
            supportsCompatibility:(BOOL)supportsCompatibility
            supportsManageContent:(BOOL)supportsManageContent
            supportsDiscSelection:(BOOL)supportsDiscSelection
                  supportsPatches:(BOOL)supportsPatches
            supportsZarConversion:(BOOL)supportsZarConversion {
  self = [super initWithNibName:nil bundle:nil];
  if (self) {
    game_title_ = [gameTitle copy];
    title_id_ = titleID;
    supports_compatibility_ = supportsCompatibility;
    supports_manage_content_ = supportsManageContent;
    supports_disc_selection_ = supportsDiscSelection;
    supports_patches_ = supportsPatches;
    supports_zar_conversion_ = supportsZarConversion;
    shown_children_ = [[NSMutableDictionary alloc] init];
  }
  return self;
}

- (void)dealloc {
  [[NSNotificationCenter defaultCenter] removeObserver:self];
  [shown_children_ release];
  [content_importer_ release];
  [disc_labels_ release];
  [disc_details_ release];
  [disc_handler_ release];
  [part_ready_handler_ release];
  [compatibility_status_ release];
  [compatibility_performance_ release];
  [compatibility_notes_ release];
  [conversion_choices_loader_ release];
  [conversion_summary_ release];
  [conversion_choices_ release];
  [game_title_ release];
  [delete_title_ release];
  [panel_sections_ release];
  [fallback_icon_ release];
  [rows_ release];
  [action_handler_ release];
  [status_text_ release];
  [status_color_ release];
  [table_view_ release];
  [header_ release];
  [art_view_ release];
  [art_fade_ release];
  [art_top_ release];
  [cover_view_ release];
  [icon_view_ release];
  [title_stack_ release];
  [button_row_ release];
  [close_button_ release];
  [more_button_ release];
  [top_bar_ release];
  [top_title_ release];
  [cover_top_ release];
  [super dealloc];
}

// The rows under Play: what the game has, in the order people reach for it.
- (NSArray<NSValue*>*)buildRows {
  NSMutableArray<NSValue*>* values = [NSMutableArray array];
  auto add = [values](XeniaIOSGameAction action, NSString* title, NSString* symbol) {
    XeniaIOSGameActionRow row = {action, title, symbol};
    [values addObject:[NSValue valueWithBytes:&row objCType:@encode(XeniaIOSGameActionRow)]];
  };
  // On the phone page this is the one place compatibility shows: a row reads as what it is.
  if (supports_compatibility_ && shows_rows_only_) {
    add(XeniaIOSGameActionCompatibility,
        NSLocalizedString(@"Compatibility", @"game page: row"), @"checkmark.seal");
  }
  if (supports_patches_) {
    add(XeniaIOSGameActionPatches,
        NSLocalizedString(@"Patches", @"game page: row"), @"puzzlepiece.extension");
  }
  if (supports_manage_content_) {
    add(XeniaIOSGameActionManageContent,
        NSLocalizedString(@"Updates & Add-ons", @"game page: row"), @"square.stack.3d.up");
  }
  if (title_id_) {
    add(XeniaIOSGameActionSystemLink,
        NSLocalizedString(@"Online Room", @"game page: row"), @"network");
  }
  if (supports_disc_selection_) {
    add(XeniaIOSGameActionLaunchDisc,
        NSLocalizedString(@"Launch Disc", @"game page: row"), @"opticaldisc");
  }
  if (supports_zar_conversion_) {
    add(XeniaIOSGameActionConvertToZar,
        NSLocalizedString(@"Convert to ZAR", @"game page: row"), @"archivebox");
  }
  if (page_part_ == XeniaGamePagePartAll) {
    return values;
  }
  // A panel's tab keeps its own headings: Content the game's files, Online the room and how
  // well it runs. Patches has none; its switches are the rows.
  NSMutableArray<NSValue*>* part = [NSMutableArray array];
  for (NSValue* value in values) {
    XeniaIOSGameActionRow row = {};
    [value getValue:&row];
    const BOOL content = row.action == XeniaIOSGameActionManageContent ||
                         row.action == XeniaIOSGameActionLaunchDisc ||
                         row.action == XeniaIOSGameActionConvertToZar;
    const BOOL online = row.action == XeniaIOSGameActionSystemLink ||
                        row.action == XeniaIOSGameActionCompatibility;
    if ((page_part_ == XeniaGamePagePartContent && content) ||
        (page_part_ == XeniaGamePagePartOnline && online)) {
      [part addObject:value];
    }
  }
  return part;
}

- (void)viewDidLoad {
  [super viewDidLoad];
  self.title = game_title_;
  self.view.backgroundColor = [XeniaTheme bgPrimary];
  rows_ = [[self buildRows] retain];

  // A panel's tab shows its rows in groups, as a Mac form does.
  table_view_ = [[UITableView alloc]
      initWithFrame:self.view.bounds
              style:page_part_ != XeniaGamePagePartAll ? UITableViewStyleInsetGrouped
                                                       : UITableViewStylePlain];
  table_view_.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
  table_view_.dataSource = self;
  table_view_.delegate = self;
  table_view_.backgroundColor = [UIColor clearColor];
  table_view_.contentInsetAdjustmentBehavior = UIScrollViewContentInsetAdjustmentNever;
  table_view_.separatorColor = [XeniaTheme border];
  table_view_.separatorInset = UIEdgeInsetsMake(0.0, kMargin, 0.0, kMargin);
  table_view_.rowHeight = UITableViewAutomaticDimension;
  table_view_.estimatedRowHeight = 58.0;
  table_view_.sectionHeaderTopPadding = 0.0;
  // Insets come from viewWillLayoutSubviews alone, measured from the screen edge.
  table_view_.insetsContentViewsToSafeArea = NO;
  table_view_.cellLayoutMarginsFollowReadableWidth = NO;
  [self.view addSubview:table_view_];
  NSNotificationCenter* center = [NSNotificationCenter defaultCenter];
  [center addObserver:self
             selector:@selector(contentChanged:)
                 name:XeniaGameContentDidChangeNotification
               object:nil];
  [center addObserver:self
             selector:@selector(systemLinkChanged:)
                 name:XeniaIOSSystemLinkOnlineDidChangeNotification
               object:nil];
  // The headings say what they're set to, so what they need loads now. A panel's tab loads only
  // what it shows, and its patches off the main thread: it is made again for every game picked.
  if (page_part_ == XeniaGamePagePartPatches) {
    [self loadPanelPatches];
  } else if (page_part_ != XeniaGamePagePartAll) {
    [self partReady];
  } else if (supports_patches_ && app_context_ && page_part_ == XeniaGamePagePartAll) {
    [self loadPatches];
  }
  if (supports_patches_ &&
      (page_part_ == XeniaGamePagePartAll || page_part_ == XeniaGamePagePartPatches)) {
    [self checkCopyPatches];
  }
  if (supports_manage_content_ && page_part_ != XeniaGamePagePartPatches &&
      page_part_ != XeniaGamePagePartOnline) {
    [self contentChanged:nil];
  }
  if (page_part_ != XeniaGamePagePartAll) {
    table_view_.separatorColor = [UIColor colorWithWhite:1.0 alpha:0.08];
    table_view_.sectionHeaderTopPadding = 0.0;
    table_view_.contentInset = UIEdgeInsetsMake(0.0, 0.0, 12.0, 0.0);
  }
  if (shows_rows_only_) {
    self.view.backgroundColor = [UIColor clearColor];
    return;
  }

  [self buildHeader];

  // Once the title scrolls under ✕ and ⋯, a bar blurs in behind them with the name.
  top_bar_ = [[UIVisualEffectView alloc]
      initWithEffect:[UIBlurEffect effectWithStyle:UIBlurEffectStyleSystemChromeMaterial]];
  top_bar_.alpha = 0.0;
  UIView* hairline = [[[UIView alloc] init] autorelease];
  hairline.backgroundColor = [XeniaTheme border];
  hairline.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleTopMargin;
  hairline.frame = CGRectMake(0.0, 59.5, 100.0, 0.5);
  [top_bar_.contentView addSubview:hairline];
  top_title_ = [[UILabel alloc] init];
  top_title_.text = game_title_;
  top_title_.textColor = [XeniaTheme textPrimary];
  top_title_.textAlignment = NSTextAlignmentCenter;
  xe_apply_form_label_font(top_title_, UIFontTextStyleHeadline, 17.0, UIFontWeightSemibold);
  top_title_.accessibilityTraits = UIAccessibilityTraitHeader;
  [top_bar_.contentView addSubview:top_title_];
  [self.view addSubview:top_bar_];

  // ✕ and ⋯ float over the art and stay put as the page scrolls. A Mac sheet closes with Done at
  // its bottom right instead, and ⋯ is a pull-down beside Play.
  if (xe_host_is_mac()) {
    XESetFormCancel(self, NSLocalizedString(@"Done", @"Mac sheet: button that closes it"), self,
                    @selector(cancelTapped:));
    [self loadArt];
    return;
  }
  close_button_ = [NewGlassCircle(@"xmark", 44.0,
                                  NSLocalizedString(@"Close", @"sheet close button")) retain];
  [close_button_ addTarget:self
                    action:@selector(cancelTapped:)
          forControlEvents:UIControlEventTouchUpInside];
  [self.view addSubview:close_button_];
  more_button_ = [NewGlassCircle(@"ellipsis", 44.0,
                                 NSLocalizedString(@"More", @"game page: more button")) retain];
  more_button_.menu = [self moreMenu];
  more_button_.showsMenuAsPrimaryAction = YES;
  more_button_.hidden = more_button_.menu.children.count == 0;
  [self.view addSubview:more_button_];
  UILayoutGuide* safe = self.view.safeAreaLayoutGuide;
  [NSLayoutConstraint activateConstraints:@[
    [close_button_.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor constant:16.0],
    [close_button_.topAnchor constraintEqualToAnchor:safe.topAnchor constant:8.0],
    [more_button_.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor constant:-16.0],
    [more_button_.topAnchor constraintEqualToAnchor:close_button_.topAnchor],
  ]];
  [self loadArt];
}

- (void)viewWillAppear:(BOOL)animated {
  [super viewWillAppear:animated];
  // A part in the Mac Library's panel is a child of the Library, whose toolbar stays.
  if (page_part_ == XeniaGamePagePartAll) {
    [self.navigationController setNavigationBarHidden:YES animated:animated];
  }
  // Another page may have changed the patches while this one was under it.
  if (patches_loaded_ && page_part_ == XeniaGamePagePartAll) {
    [self loadPatches];
    [self refreshChildrenForAction:XeniaIOSGameActionPatches];
  }
  // A ZAR estimate may have answered while the page was covered.
  [self refreshChildrenForAction:XeniaIOSGameActionConvertToZar];
}

- (UIMenu*)moreMenu {
  __block XeniaIOSGameActionsViewController* owner = self;  // MRC: not retained.
  NSMutableArray<UIMenuElement*>* destructive = [NSMutableArray array];
  if (delete_title_) {
    UIAction* remove = [UIAction actionWithTitle:delete_title_
                                           image:[UIImage systemImageNamed:@"trash"]
                                      identifier:nil
                                         handler:^(__unused UIAction* action) {
                                           [owner perform:XeniaIOSGameActionDeleteGame];
                                         }];
    remove.attributes = UIMenuElementAttributesDestructive;
    [destructive addObject:remove];
  }
  if (!title_id_) {
    return [UIMenu menuWithChildren:destructive];
  }
  UIAction* copy_url = [UIAction
      actionWithTitle:NSLocalizedString(@"Copy Launch URL", @"game page: more menu")
                image:[UIImage systemImageNamed:@"link"]
           identifier:nil
              handler:^(__unused UIAction* action) {
                [owner perform:XeniaIOSGameActionCopyLaunchURL];
              }];
  UIAction* reset = [UIAction
      actionWithTitle:NSLocalizedString(@"Reset Game Settings", @"game page: more menu")
                image:[UIImage systemImageNamed:@"arrow.counterclockwise"]
           identifier:nil
              handler:^(__unused UIAction* action) {
                [owner perform:XeniaIOSGameActionResetGameSettings];
              }];
  reset.attributes = UIMenuElementAttributesDestructive;
  [destructive insertObject:reset atIndex:0];
  return [UIMenu menuWithChildren:@[
    copy_url, [UIMenu menuWithTitle:@""
                              image:nil
                         identifier:nil
                            options:UIMenuOptionsDisplayInline
                           children:destructive]
  ]];
}

- (void)buildHeader {
  header_ = [[UIView alloc] init];
  header_.insetsLayoutMarginsFromSafeArea = NO;
  header_.clipsToBounds = NO;

  art_view_ = [[UIImageView alloc] init];
  art_view_.contentMode = UIViewContentModeScaleAspectFill;
  art_view_.clipsToBounds = YES;
  art_view_.backgroundColor = [XeniaTheme bgSurface];
  art_view_.isAccessibilityElement = NO;
  [header_ addSubview:art_view_];
  art_top_ = [[CAGradientLayer layer] retain];
  art_top_.colors =
      @[ (id)[UIColor colorWithWhite:0.0 alpha:0.35].CGColor, (id)[UIColor clearColor].CGColor ];
  [art_view_.layer addSublayer:art_top_];
  art_fade_ = [[CAGradientLayer layer] retain];
  [art_view_.layer addSublayer:art_fade_];

  cover_view_ = [[UIImageView alloc] init];
  cover_view_.translatesAutoresizingMaskIntoConstraints = NO;
  cover_view_.contentMode = UIViewContentModeScaleAspectFill;
  cover_view_.clipsToBounds = YES;
  cover_view_.backgroundColor = [XeniaTheme bgSurface2];
  cover_view_.layer.cornerRadius = 8.0;
  cover_view_.layer.cornerCurve = kCACornerCurveContinuous;
  cover_view_.layer.borderWidth = 0.5;
  cover_view_.layer.borderColor = [UIColor colorWithWhite:1.0 alpha:0.12].CGColor;
  cover_view_.isAccessibilityElement = NO;
  [header_ addSubview:cover_view_];
  icon_view_ = [[UIImageView alloc] init];
  icon_view_.translatesAutoresizingMaskIntoConstraints = NO;
  icon_view_.contentMode = UIViewContentModeScaleAspectFit;
  icon_view_.clipsToBounds = YES;
  icon_view_.layer.cornerRadius = 6.0;
  icon_view_.layer.cornerCurve = kCACornerCurveContinuous;
  icon_view_.hidden = YES;
  [cover_view_ addSubview:icon_view_];

  UILabel* title = [[[UILabel alloc] init] autorelease];
  title.text = game_title_;
  title.textColor = [XeniaTheme textPrimary];
  // A Mac's page title: Title1 bold (22 pt), as Music and TV title a page.
  title.font = xe_host_is_mac() ? xe_scaled_system_font(UIFontTextStyleTitle1, 28.0, UIFontWeightBold)
                                : xe_form_font(UIFontTextStyleLargeTitle, 32.0, UIFontWeightHeavy);
  title.adjustsFontForContentSizeCategory = YES;
  title.numberOfLines = 3;
  title.adjustsFontSizeToFitWidth = YES;
  title.minimumScaleFactor = 0.6;
  title.accessibilityTraits = UIAccessibilityTraitHeader;
  NSMutableArray<UIView*>* lines = [NSMutableArray arrayWithObject:title];
  // With compatibility data, the status line below says it instead, a tap from the reports.
  if (status_text_.length && !supports_compatibility_) {
    UILabel* status = [[[UILabel alloc] init] autorelease];
    UIFont* font = xe_form_font(UIFontTextStyleSubheadline, 15.0, UIFontWeightRegular);
    NSMutableAttributedString* text = [[[NSMutableAttributedString alloc]
        initWithString:@"● "
            attributes:@{
              NSForegroundColorAttributeName : status_color_ ?: [XeniaTheme textSecondary],
              NSFontAttributeName : [UIFont systemFontOfSize:font.pointSize * 0.7],
              NSBaselineOffsetAttributeName : @(font.pointSize * 0.1),
            }] autorelease];
    [text appendAttributedString:[[[NSAttributedString alloc]
                                     initWithString:status_text_
                                         attributes:@{
                                           NSForegroundColorAttributeName :
                                               [XeniaTheme textSecondary],
                                           NSFontAttributeName : font,
                                         }] autorelease]];
    status.attributedText = text;
    [lines addObject:status];
  }
  title_stack_ = [[UIStackView alloc] initWithArrangedSubviews:lines];
  title_stack_.translatesAutoresizingMaskIntoConstraints = NO;
  title_stack_.axis = UILayoutConstraintAxisVertical;
  title_stack_.spacing = 4.0;
  // Keeps the title and status legible where they sit over bright art. On a Mac the art has
  // faded into the page under them.
  title_stack_.layer.shadowColor = UIColor.blackColor.CGColor;
  title_stack_.layer.shadowOpacity = xe_host_is_mac() ? 0.0 : 0.6;
  title_stack_.layer.shadowRadius = 10.0;
  title_stack_.layer.shadowOffset = CGSizeZero;
  [header_ addSubview:title_stack_];

  // Play is the one white button; touch layout and settings sit beside it as glass circles.
  UIButtonConfiguration* play = [UIButtonConfiguration filledButtonConfiguration];
  play.title = NSLocalizedString(@"Play", @"game page: play button");
  play.image = [UIImage
      systemImageNamed:@"play.fill"
      withConfiguration:[UIImageSymbolConfiguration configurationWithTextStyle:UIFontTextStyleBody
                                                                         scale:
                                                                             UIImageSymbolScaleSmall]];
  play.imagePadding = 8.0;
  play.baseBackgroundColor = [XeniaTheme textPrimary];
  play.baseForegroundColor = [XeniaTheme bgPrimary];
  play.cornerStyle = UIButtonConfigurationCornerStyleCapsule;
  play.titleTextAttributesTransformer = ^NSDictionary<NSAttributedStringKey, id>*(
      NSDictionary<NSAttributedStringKey, id>* attributes) {
    NSMutableDictionary* updated = [[attributes mutableCopy] autorelease];
    updated[NSFontAttributeName] =
        xe_form_font(UIFontTextStyleHeadline, 17.0, UIFontWeightSemibold);
    return updated;
  };
  UIButton* play_button = xe_make_button(play, nil);
  play_button.translatesAutoresizingMaskIntoConstraints = NO;
  if (xe_host_is_mac()) {
    // The page's main action, in the accent colour; Return stays the sheet's Done.
    UIButtonConfiguration* mac_play = [UIButtonConfiguration borderedProminentButtonConfiguration];
    mac_play.title = play.title;
    mac_play.image = [UIImage systemImageNamed:@"play.fill"];
    mac_play.imagePadding = 6.0;
    mac_play.preferredSymbolConfigurationForImage =
        [UIImageSymbolConfiguration configurationWithScale:UIImageSymbolScaleSmall];
    play_button.configuration = mac_play;
  }
  [play_button addTarget:self
                  action:@selector(playTapped:)
        forControlEvents:UIControlEventTouchUpInside];
  NSMutableArray<UIView*>* buttons = [NSMutableArray arrayWithObject:play_button];
  if (title_id_) {
    // The touch layout is only for a screen that takes touches.
    if (xe_host_has_touch_screen()) {
      UIButton* touch = NewGlassCircle(
          @"hand.raised", 54.0, NSLocalizedString(@"Touch Layout", @"game page: button"));
      [touch addTarget:self
                    action:@selector(touchLayoutTapped:)
          forControlEvents:UIControlEventTouchUpInside];
      [buttons addObject:touch];
    }
    UIButton* settings =
        xe_host_is_mac()
            ? xe_mac_push_button(NSLocalizedString(@"Game Settings…", @"game page: button (Mac)"),
                                 XEMacButtonRoleNormal, nil)
            : NewGlassCircle(@"slider.horizontal.3", 54.0,
                             NSLocalizedString(@"Game Settings", @"game page: button"));
    [settings addTarget:self
                  action:@selector(settingsTapped:)
        forControlEvents:UIControlEventTouchUpInside];
    [buttons addObject:settings];
  }
  if (xe_host_is_mac()) {
    UIMenu* more = [self moreMenu];
    if (more.children.count) {
      UIButton* more_button = xe_mac_pull_down(nil, [UIImage systemImageNamed:@"ellipsis"], more);
      more_button.accessibilityLabel = NSLocalizedString(@"More", @"game page: more button");
      more_button.toolTip = more_button.accessibilityLabel;
      [buttons addObject:more_button];
    }
  }
  if (supports_compatibility_) {
    UIButton* capsule = xe_new_compat_capsule();  // the status line, under the title
    __unsafe_unretained XeniaIOSGameActionsViewController* unsafe_self = self;
    xe_update_compat_capsule(capsule, compatibility_status_, compatibility_performance_,
                             compatibility_notes_, ^{
                               [unsafe_self perform:XeniaIOSGameActionCompatibility];
                             });
    capsule.contentHorizontalAlignment = UIControlContentHorizontalAlignmentLeading;
    [title_stack_ addArrangedSubview:capsule];
  }
  button_row_ = [[UIStackView alloc] initWithArrangedSubviews:buttons];
  button_row_.translatesAutoresizingMaskIntoConstraints = NO;
  button_row_.spacing = 12.0;
  button_row_.alignment = UIStackViewAlignmentCenter;
  [header_ addSubview:button_row_];

  cover_top_ = [[cover_view_.topAnchor constraintEqualToAnchor:header_.topAnchor
                                                      constant:kArtHeight - 150.0] retain];
  [NSLayoutConstraint activateConstraints:@[
    cover_top_,
    [cover_view_.leadingAnchor constraintEqualToAnchor:header_.layoutMarginsGuide.leadingAnchor],
    [cover_view_.widthAnchor constraintEqualToConstant:kCoverWidth],
    [cover_view_.heightAnchor constraintEqualToAnchor:cover_view_.widthAnchor
                                           multiplier:300.0 / 219.0],
    [title_stack_.leadingAnchor constraintEqualToAnchor:cover_view_.trailingAnchor
                                               constant:18.0],
    [title_stack_.trailingAnchor
        constraintEqualToAnchor:header_.layoutMarginsGuide.trailingAnchor],
    [title_stack_.bottomAnchor constraintEqualToAnchor:cover_view_.bottomAnchor constant:-4.0],
    [title_stack_.topAnchor constraintGreaterThanOrEqualToAnchor:header_.topAnchor],
    [button_row_.topAnchor constraintEqualToAnchor:cover_view_.bottomAnchor constant:26.0],
    [button_row_.leadingAnchor constraintEqualToAnchor:header_.layoutMarginsGuide.leadingAnchor],
    // Full width on a phone in portrait; a readable width beside the cover when wider.
    [button_row_.trailingAnchor
        constraintLessThanOrEqualToAnchor:header_.layoutMarginsGuide.trailingAnchor],
    [button_row_.widthAnchor constraintLessThanOrEqualToConstant:460.0],
    [button_row_.bottomAnchor constraintEqualToAnchor:header_.bottomAnchor constant:-18.0],
  ]];
  if (!xe_host_is_mac()) {
    // A Mac's push buttons keep their own size, from the leading edge.
    NSLayoutConstraint* fill = [button_row_.trailingAnchor
        constraintEqualToAnchor:header_.layoutMarginsGuide.trailingAnchor];
    fill.priority = UILayoutPriorityDefaultHigh;
    [NSLayoutConstraint activateConstraints:@[
      [play_button.heightAnchor constraintEqualToConstant:54.0],
      fill,
    ]];
  }
  table_view_.tableHeaderView = header_;
}

// Background art, or the cover blown up behind it when there is none. The cover is 219x300
// pixels: across a Mac's page that is only a blur, so there it is drawn as one, as the Library's
// hero draws it.
static UIImage* XEGamePageCoverBackdrop(UIImage* cover) {
  return cover && xe_host_is_mac() ? XEBlurredBackdropImage(cover) : cover;
}

- (void)loadArt {
  if (!title_id_) {
    return;
  }
  UIImage* cover = xe_cached_game_art(title_id_);
  cover_view_.image = cover;
  art_view_.image = xe_cached_game_background_art(title_id_) ?: XEGamePageCoverBackdrop(cover);
  if (!cover && fallback_icon_) {
    // No art yet: the game's icon, drawn at most at twice its pixels, on a blur of itself.
    UIImage* blurred = XEBlurredBackdropImage(fallback_icon_);
    cover_view_.image = blurred;
    icon_view_.image = fallback_icon_;
    icon_view_.hidden = NO;
    const CGFloat side =
        MIN(kCoverWidth - 16.0, floor(2.0 * fallback_icon_.size.width * fallback_icon_.scale /
                                      MAX(self.traitCollection.displayScale, 1.0)));
    [NSLayoutConstraint activateConstraints:@[
      [icon_view_.centerXAnchor constraintEqualToAnchor:cover_view_.centerXAnchor],
      [icon_view_.centerYAnchor constraintEqualToAnchor:cover_view_.centerYAnchor],
      [icon_view_.widthAnchor constraintEqualToConstant:side],
      [icon_view_.heightAnchor constraintEqualToConstant:side],
    ]];
    if (!art_view_.image) {
      art_view_.image = blurred;
      art_is_icon_ = YES;
    }
  }
  const uint32_t title_id = title_id_;
  [self retain];
  if (!cover) {
    xe_fetch_game_art(title_id, ^(UIImage* image) {
      if (image) {
        cover_view_.image = image;
        icon_view_.hidden = YES;
        if (!art_view_.image || art_is_icon_) {
          art_view_.image = XEGamePageCoverBackdrop(image);
          art_is_icon_ = NO;
        }
      }
    });
  }
  xe_fetch_game_background_art(title_id, ^(UIImage* image) {
    if (image) {
      art_view_.image = image;
      art_is_icon_ = NO;
    }
    [self release];
  });
}

- (void)viewWillLayoutSubviews {
  [super viewWillLayoutSubviews];
  const CGSize size = self.view.bounds.size;
  const UIEdgeInsets safe = self.view.safeAreaInsets;
  if (shows_rows_only_) {
    table_view_.frame = self.view.bounds;
    // A part in a Mac Library's panel sits right under the panel's tabs: a short fade, and its
    // first group starts below it, about 12 pt under the tabs.
    const BOOL part = page_part_ != XeniaGamePagePartAll;
    // Rows fade out as they scroll up under the Library's header, as its covers do.
    CAGradientLayer* fade = [CAGradientLayer layer];
    fade.frame = self.view.bounds;
    fade.colors = @[ (id)UIColor.clearColor.CGColor, (id)UIColor.blackColor.CGColor ];
    fade.locations = @[ @0.0, @((part ? 6.0 : 16.0) / MAX(size.height, 1.0)) ];
    UIView* mask = [[[UIView alloc] initWithFrame:self.view.bounds] autorelease];
    [mask.layer addSublayer:fade];
    self.view.maskView = mask;
    // Beside the art the rows start at the top of the screen, so the first one starts below the
    // fade rather than in it.
    const CGFloat top = part ? 4.0 : (size.width > size.height ? 16.0 : 0.0);
    const BOOL at_top = table_view_.contentOffset.y <= -table_view_.contentInset.top + 1.0;
    table_view_.contentInset = UIEdgeInsetsMake(top, 0.0, safe.bottom + 16.0, 0.0);
    if (at_top) {
      table_view_.contentOffset = CGPointMake(0.0, -top);
    }
    [self applyTableInsets];
    return;
  }
  // A phone on its side: art, cover, title and Play on the left half, the rows on the right, so
  // the whole page fits on one screen instead of a portrait page stretched wide.
  const BOOL side = size.width > size.height && size.height < 500.0;
  // The left column is as wide as Play and its two buttons need, so the rows sit right beside
  // them instead of past an empty stretch of art.
  const CGFloat column =
      side ? floor(MIN(size.width * 0.52, MAX(size.width * 0.4, safe.left + kMargin + 300.0)))
           : size.width;
  // A Mac sheet's art is a band above the title, not most of a phone's screen.
  const CGFloat art_height =
      side ? size.height
           : (xe_host_is_mac() || size.height < 500.0 ? kArtHeightShort : kArtHeight);
  const CGFloat leading = safe.left + kMargin;
  const CGFloat trailing = side ? size.width - column + 8.0 : safe.right + kMargin;
  header_.layoutMargins = UIEdgeInsetsMake(0.0, leading, 0.0, trailing);

  // In the side layout the art stays put behind the left column; otherwise it scrolls with the
  // header.
  UIView* art_parent = side ? self.view : header_;
  if (art_view_.superview != art_parent) {
    [art_view_ removeFromSuperview];
    [art_parent insertSubview:art_view_ atIndex:0];
  }

  cover_top_.constant = side ? 0.0 : art_height - 150.0;
  header_.frame = CGRectMake(0.0, 0.0, size.width, 0.0);
  [header_ layoutIfNeeded];
  const CGFloat height =
      [header_ systemLayoutSizeFittingSize:CGSizeMake(size.width, 0.0)
             withHorizontalFittingPriority:UILayoutPriorityRequired
                   verticalFittingPriority:UILayoutPriorityFittingSizeLevel]
          .height;
  if (side) {
    // Centred in the space under ✕, nudged down a little so it sits on the art's lower half.
    const CGFloat top = safe.top + 60.0;
    const CGFloat y = MAX(top, top + (size.height - top - safe.bottom - height) * 0.6);
    if (table_view_.tableHeaderView == header_) {
      table_view_.tableHeaderView = nil;
    }
    if (header_.superview != self.view) {
      [header_ removeFromSuperview];
      [self.view insertSubview:header_ aboveSubview:art_view_];
    }
    header_.frame = CGRectMake(0.0, y, size.width, height);
    table_view_.frame = CGRectMake(column, 0.0, size.width - column, size.height);
    // The first row lines up with the top of the cover.
    table_view_.contentInset = UIEdgeInsetsMake(y, 0.0, safe.bottom + 16.0, 0.0);
  } else {
    if (header_.superview == self.view) {
      [header_ removeFromSuperview];
    }
    table_view_.frame = self.view.bounds;
    if (header_.frame.size.height != height || table_view_.tableHeaderView != header_) {
      header_.frame = CGRectMake(0.0, 0.0, size.width, height);
      table_view_.tableHeaderView = header_;
    }
    table_view_.contentInset = UIEdgeInsetsMake(0.0, 0.0, safe.bottom + 16.0, 0.0);
  }
  [self.view bringSubviewToFront:top_bar_];
  [self.view bringSubviewToFront:close_button_];
  [self.view bringSubviewToFront:more_button_];

  [self applyTableInsets];

  art_view_.frame = CGRectMake(0.0, 0.0, side ? column + 120.0 : size.width, art_height);
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  // The shade under ✕ and ⋯; a Mac has neither over the art.
  art_top_.frame = CGRectMake(0.0, 0.0, art_view_.bounds.size.width, xe_host_is_mac() ? 0.0 : 120.0);
  art_fade_.frame = art_view_.bounds;
  UIColor* page = [[XeniaTheme bgPrimary] resolvedColorWithTraitCollection:self.traitCollection];
  art_fade_.colors = @[
    (id)[page colorWithAlphaComponent:0.0].CGColor, (id)[page colorWithAlphaComponent:0.0].CGColor,
    (id)[page colorWithAlphaComponent:0.7].CGColor, (id)page.CGColor
  ];
  if (side) {
    // Fades into the page towards the rows, and darkens under the title.
    art_fade_.startPoint = CGPointMake(0.0, 0.3);
    art_fade_.endPoint = CGPointMake(1.0, 0.7);
    art_fade_.locations = @[ @0.0, @0.35, @0.7, @0.9 ];
  } else {
    art_fade_.startPoint = CGPointMake(0.5, 0.0);
    art_fade_.endPoint = CGPointMake(0.5, 1.0);
    art_fade_.locations = @[ @0.0, @0.42, @0.75, @1.0 ];
  }
  [CATransaction commit];
  top_bar_.frame = CGRectMake(0.0, 0.0, size.width, safe.top + 60.0);
  top_title_.frame = CGRectMake(MAX(safe.left, 16.0) + 60.0, safe.top + 8.0,
                                size.width - 2.0 * (MAX(safe.left, safe.right) + 76.0), 44.0);
  [self scrollViewDidScroll:table_view_];
}

- (void)scrollViewDidScroll:(UIScrollView*)scrollView {
  if (scrollView != table_view_) {
    return;
  }
  // The bar is fully in by the time the title would pass under it. The side layout keeps the
  // title in view, so it never needs one.
  if (table_view_.tableHeaderView != header_) {
    top_bar_.alpha = 0.0;
    return;
  }
  const CGFloat bar = self.view.safeAreaInsets.top + 60.0;
  const CGFloat start = cover_top_.constant + 40.0 - bar;
  top_bar_.alpha = MIN(1.0, MAX(0.0, (scrollView.contentOffset.y - start) / 40.0));
}

- (void)perform:(XeniaIOSGameAction)action {
  if (action_handler_) {
    action_handler_(action);
  }
}

- (void)playTapped:(UIButton*)__unused sender {
  [self perform:XeniaIOSGameActionPlay];
}

- (void)touchLayoutTapped:(UIButton*)__unused sender {
  [self perform:XeniaIOSGameActionTouchLayout];
}

- (void)settingsTapped:(UIButton*)__unused sender {
  [self perform:XeniaIOSGameActionGameSettings];
}

- (void)cancelTapped:(id)sender {
  (void)sender;
  [self dismissViewControllerAnimated:YES completion:nil];
}

// Whether the game has a title update installed: before its first run, which version of the
// game the copy is (XeniaPatchLayoutForFiles), as for its cover's chips.
static BOOL XeniaTitleUpdateInstalled(uint32_t title_id) {
  for (const IOSInstalledContentEntry& entry : xe_list_installed_content(title_id)) {
    if (entry.kind == IOSInstalledContentKind::kTitleUpdate) {
      return YES;
    }
  }
  return NO;
}

- (void)loadPatches {
  const BOOL have = app_context_ && title_id_;
  if (have) {
    copy_failure_ = app_context_->CopyPatchFailure(copy_path_);
  }
  [self applyPatchFiles:have ? app_context_->ListPatchFiles(title_id_, copy_path_)
                             : std::vector<xe::ui::IOSPatchFileSummary>()
       titleUpdateInstalled:have && XeniaTitleUpdateInstalled(title_id_)];
}

// Checks the copy against its patches now, off the main thread (the result of an earlier check
// shows until then), and shows the patches again if the result changed.
- (void)checkCopyPatches {
  if (!app_context_ || !title_id_ || copy_path_.empty()) {
    return;
  }
  // Kept until the check is done; let go on the main queue, where a view controller ends.
  std::shared_ptr<void> keep([self retain], [](void* owner) {
    dispatch_async(dispatch_get_main_queue(), ^{
      [static_cast<id>(owner) release];
    });
  });
  __unsafe_unretained XeniaIOSGameActionsViewController* unsafe_self = self;
  const uint32_t title_id = title_id_;
  app_context_->CheckCopyPatches(copy_path_, [keep, unsafe_self, title_id](bool changed) {
    if (!changed) {
      return;
    }
    [unsafe_self copyPatchesChecked];
    [[NSNotificationCenter defaultCenter] postNotificationName:XeniaGamePatchesDidChangeNotification
                                                        object:@(title_id)];
  });
}

- (void)copyPatchesChecked {
  if (page_part_ == XeniaGamePagePartPatches) {
    [self loadPanelPatches];
  } else if (patches_loaded_) {
    [self loadPatches];
    [self refreshChildrenForAction:XeniaIOSGameActionPatches];
  }
}

// A panel's patches: read off the main thread (a game's file can be thousands of lines), shown
// when they arrive unless a newer read started.
- (void)loadPanelPatches {
  if (!supports_patches_ || !app_context_ || !title_id_) {
    [self applyPatchFiles:std::vector<xe::ui::IOSPatchFileSummary>() titleUpdateInstalled:NO];
    [self refreshPanelPatches];
    [self partReady];
    return;
  }
  const uint64_t generation = ++patches_generation_;
  xe::ui::IOSWindowedAppContext* context = app_context_;
  const uint32_t title_id = title_id_;
  const std::string copy = copy_path_;
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    auto files = std::make_shared<std::vector<xe::ui::IOSPatchFileSummary>>(
        context->ListPatchFiles(title_id, copy));
    auto failure = std::make_shared<std::string>(context->CopyPatchFailure(copy));
    // Read with the files, so the tab is laid out once.
    const BOOL title_update = XeniaTitleUpdateInstalled(title_id);
    dispatch_async(dispatch_get_main_queue(), ^{
      if (generation == patches_generation_) {
        copy_failure_ = *failure;
        [self applyPatchFiles:*files titleUpdateInstalled:title_update];
        [self refreshPanelPatches];
        [self partReady];
      }
    });
  });
}

// Tells the host once, after this run of the main queue: the rows are in by then.
- (void)partReady {
  void (^handler)(void) = part_ready_handler_;
  if (!handler) {
    return;
  }
  part_ready_handler_ = nil;
  dispatch_async(dispatch_get_main_queue(), ^{
    handler();
  });
  [handler autorelease];
}

- (void)applyPatchFiles:(const std::vector<xe::ui::IOSPatchFileSummary>&)files
    titleUpdateInstalled:(BOOL)titleUpdateInstalled {
  patch_files_ = files;
  title_update_installed_ = titleUpdateInstalled;
  patches_.clear();
  module_hash_ = 0;
  build_.clear();
  patch_title_name_.clear();
  unavailable_.clear();
  {
    for (const auto& file : files) {
      if (!module_hash_ && file.module_hash) {
        module_hash_ = file.module_hash;
        build_ = file.build;
        patch_title_name_ = file.title_name;
      }
      for (const auto& patch : file.patches) {
        patches_.emplace_back(file.filename, patch);
        if (patch.apply_status == "needs_update" &&
            std::find(unavailable_.begin(), unavailable_.end(), patch.name) == unavailable_.end()) {
          unavailable_.push_back(patch.name);
        }
      }
    }
  }
  patches_loaded_ = YES;
}

// Walks the content tree off the main thread; a newer load supersedes one still in flight.
- (void)loadContentThen:(void (^)(void))then {
  const uint64_t generation = ++content_generation_;
  const uint32_t media_id = self.mediaID;
  const uint32_t title_id = self.contentTitleID;
  void (^then_copy)(void) = [[then copy] autorelease];
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    auto content = xe_game_content(title_id, media_id);
    dispatch_async(dispatch_get_main_queue(), ^{
      if (generation != content_generation_) {
        return;
      }
      content_ = std::move(content.installed);
      available_updates_ = std::move(content.available);
      content_loaded_ = YES;
      if (then_copy) {
        then_copy();
      }
    });
  });
}

- (void)contentChanged:(NSNotification* __unused)note {
  [self loadContentThen:^{
    [self refreshChildrenForAction:XeniaIOSGameActionManageContent];
  }];
}

- (void)systemLinkChanged:(NSNotification* __unused)note {
  [self refreshChildrenForAction:XeniaIOSGameActionSystemLink];
}

#pragma mark - Rows and what opens under them

- (XeniaIOSGameActionRow)actionRowAtIndex:(NSUInteger)index {
  XeniaIOSGameActionRow row = {};
  [rows_[index] getValue:&row];
  return row;
}

- (NSArray<XeniaGameRowChild*>*)shownChildrenForAction:(XeniaIOSGameAction)action {
  return shown_children_[@(action)];
}

// The table row an action's heading is on, or NSNotFound.
- (NSInteger)tableRowForAction:(XeniaIOSGameAction)action {
  NSInteger table_row = 0;
  for (NSUInteger i = 0; i < rows_.count; ++i) {
    const XeniaIOSGameActionRow row = [self actionRowAtIndex:i];
    if (row.action == action) {
      return table_row;
    }
    table_row += 1 + NSInteger([self shownChildrenForAction:row.action].count);
  }
  return NSNotFound;
}

// What a table row shows: a heading, or one of the rows open under it.
- (XeniaIOSGameActionRow)rowForTableRow:(NSInteger)table_row child:(XeniaGameRowChild**)child {
  *child = nil;
  NSInteger at = 0;
  for (NSUInteger i = 0; i < rows_.count; ++i) {
    const XeniaIOSGameActionRow row = [self actionRowAtIndex:i];
    if (at == table_row) {
      return row;
    }
    NSArray<XeniaGameRowChild*>* children = [self shownChildrenForAction:row.action];
    if (table_row <= at + NSInteger(children.count)) {
      *child = children[NSUInteger(table_row - at - 1)];
      return row;
    }
    at += 1 + NSInteger(children.count);
  }
  return XeniaIOSGameActionRow{};
}

- (NSInteger)numberOfSectionsInTableView:(UITableView*)tableView {
  if (page_part_ == XeniaGamePagePartPatches) {
    return NSInteger(panel_sections_.count);
  }
  return 1;
}

- (NSInteger)tableView:(UITableView*)tableView numberOfRowsInSection:(NSInteger)section {
  if (page_part_ == XeniaGamePagePartPatches) {
    return section < NSInteger(panel_sections_.count)
               ? NSInteger([panel_sections_[section][@"rows"] count])
               : 0;
  }
  NSInteger count = NSInteger(rows_.count);
  for (NSArray* children in shown_children_.allValues) {
    count += NSInteger(children.count);
  }
  return section == 0 ? count : 0;
}

- (void)viewDidLayoutSubviews {
  [super viewDidLayoutSubviews];
  // The table's safe area follows the frame set above only once the view has laid out, so the
  // rows take their margins again; otherwise they keep the full-width sensor-housing inset.
  [self applyTableInsets];
  // A Mac sheet is as tall as the page: the art, the header and the rows.
  if (!shows_rows_only_) {
    XEFitMacSheetToHeight(self, table_view_.contentSize.height + 16.0, 0.0);
  }

}

- (void)applyTableInsets {
  const UIEdgeInsets table_safe = table_view_.safeAreaInsets;
  const CGFloat symbol = shows_rows_only_ ? kSymbolWidth + kSymbolPadding : 40.0;
  table_view_.separatorInset = UIEdgeInsetsMake(0.0, table_safe.left + kMargin + symbol, 0.0,
                                                table_safe.right + kMargin);
  for (UITableViewCell* cell in table_view_.visibleCells) {
    [self applyMarginsToCell:cell];
  }
  // Each row copies the table's separator inset, so they follow it too.
  [self updateSeparators];
}

// The symbol sits on the page's leading edge and the chevron on its trailing one, both clear of
// the sensor housing in landscape.
- (void)applyMarginsToCell:(UITableViewCell*)cell {
  if (page_part_ != XeniaGamePagePartAll) {
    [self applyPanelMarginsToCell:cell];
    return;
  }
  const UIEdgeInsets safe = table_view_.safeAreaInsets;
  cell.insetsLayoutMarginsFromSafeArea = NO;
  cell.preservesSuperviewLayoutMargins = NO;
  cell.layoutMargins = UIEdgeInsetsMake(0.0, safe.left + kMargin, 0.0, safe.right + kMargin);
  UIListContentConfiguration* content = (UIListContentConfiguration*)cell.contentConfiguration;
  if ([content isKindOfClass:[UIListContentConfiguration class]]) {
    content = [[content copy] autorelease];
    // These margins start from the safe area already. Rows under a heading start where its
    // title does.
    const BOOL child = [cell.reuseIdentifier isEqualToString:kChildCellIdentifier];
    // A Mac's headings size to their text, with the form's row padding (ios_mac_form.h).
    const CGFloat vertical = child ? 10.0 : (xe_host_is_mac() ? kXEMacFormRowPadding : 0.0);
    // Text that wraps stops short of a switch, checkmark or chevron, as on the Mac's panel.
    const BOOL accessory =
        cell.accessoryView || cell.accessoryType != UITableViewCellAccessoryNone;
    content.directionalLayoutMargins = NSDirectionalEdgeInsetsMake(
        vertical, kMargin - 4.0 + (child ? kSymbolWidth + kSymbolPadding : 0.0), vertical,
        accessory ? kXEMacFormRowInset : 0.0);
    cell.contentConfiguration = content;
  }
}

// A panel's rows on the Mac form's metrics (ios_mac_form.h): rows under a heading start where
// its title does, past the symbol's slot.
- (void)applyPanelMarginsToCell:(UITableViewCell*)cell {
  cell.insetsLayoutMarginsFromSafeArea = NO;
  cell.preservesSuperviewLayoutMargins = NO;
  cell.layoutMargins = UIEdgeInsetsMake(0.0, kXEMacFormRowInset, 0.0, kXEMacFormRowInset);
  UIListContentConfiguration* content = (UIListContentConfiguration*)cell.contentConfiguration;
  if (![content isKindOfClass:[UIListContentConfiguration class]]) {
    return;
  }
  content = [[content copy] autorelease];
  const BOOL child = [cell.reuseIdentifier isEqualToString:kChildCellIdentifier];
  const BOOL under_heading = child && page_part_ != XeniaGamePagePartPatches;
  const CGFloat vertical = child ? 8.0 : kXEMacFormRowPadding;
  // A configuration's margins are from the cell's edge, not its layout margins: the row's inset
  // is in them, and the separator starts where the text does, as in System Settings.
  const CGFloat leading =
      kXEMacFormRowInset + (under_heading ? kXEMacFormIconSize + kXEMacFormIconTextGap : 0.0);
  content.directionalLayoutMargins =
      NSDirectionalEdgeInsetsMake(vertical, leading, vertical, kXEMacFormRowInset);
  cell.separatorInset = UIEdgeInsetsMake(
      0.0, child ? leading : kXEMacFormRowInset + kXEMacFormIconSize + kXEMacFormIconTextGap, 0.0,
      kXEMacFormRowInset);
  if (!child) {
    content.imageToTextPadding = kXEMacFormIconTextGap;
    content.imageProperties.reservedLayoutSize = CGSizeMake(kXEMacFormIconSize, 0.0);
  }
  cell.contentConfiguration = content;
}

// What a heading says on its trailing side: "2 On", "Playable", "Public Lobby".
- (NSString*)summaryForAction:(XeniaIOSGameAction)action {
  switch (action) {
    case XeniaIOSGameActionCompatibility:
      return status_text_.length
                 ? status_text_
                 : NSLocalizedString(@"Not Tested", @"game page: Compatibility row; no reports");
    case XeniaIOSGameActionPatches: {
      if (!patches_loaded_ || patches_.empty()) {
        return nil;
      }
      // As the switches: a file's patches of one name are one.
      std::set<std::pair<std::string, std::string>> on;
      for (const auto& [file, patch] : patches_) {
        if (patch.is_enabled) {
          on.emplace(file, patch.name);
        }
      }
      const size_t enabled = on.size();
      return enabled ? [NSString stringWithFormat:NSLocalizedString(
                                                      @"%lu On", @"game page: Patches row; %lu "
                                                                 @"is how many patches are on"),
                                                  static_cast<unsigned long>(enabled)]
                     : NSLocalizedString(@"Off", @"game page: Patches row; no patch is on");
    }
    case XeniaIOSGameActionManageContent:
      if (!content_loaded_) {
        return nil;
      }
      if (!available_updates_.empty()) {
        return NSLocalizedString(@"Update available", @"Game page: linked update found");
      }
      return content_.empty()
                 ? NSLocalizedString(@"None", @"game page: Updates & Add-ons row; nothing added")
                 : [NSString localizedStringWithFormat:@"%lu", (unsigned long)content_.size()];
    case XeniaIOSGameActionSystemLink: {
      if (!xe_ios_online_features_enabled()) {
        return NSLocalizedString(@"Off", @"game page: System Link row; Online Features are off");
      }
      NSString* code = xe_ios_system_link_room(title_id_);
      return code ? [NSString stringWithFormat:NSLocalizedString(
                                                   @"Room %@", @"game page: System Link row; %@ "
                                                               @"is the private room's code"),
                                               code]
                  : NSLocalizedString(@"Public Lobby", @"game page: System Link row");
    }
    case XeniaIOSGameActionLaunchDisc:
      return self.discCount > 1
                 ? [NSString
                       localizedStringWithFormat:NSLocalizedString(@"%lu Discs",
                                                                   @"game page: Launch Disc row"),
                                                 (unsigned long)self.discCount]
                 : nil;
    default:
      return nil;
  }
}

// The version the patches were last applied to, with a button that copies its hash; and when a
// patch the player wants is not for it, a way to ask for one.
- (NSArray<XeniaGameRowChild*>*)versionChildren {
  NSMutableArray<XeniaGameRowChild*>* children = [NSMutableArray array];
  NSString* hash =
      [NSString stringWithFormat:@"%016llX", static_cast<unsigned long long>(module_hash_)];
  XeniaGameRowChild* version = [self
      newChild:XeniaGameRowChildKindInfo
         title:NSLocalizedString(@"Game version", @"game page: under Patches, the version row")
        detail:build_.empty() ? hash
                              : [NSString stringWithFormat:@"%@ · %@", ToNSString(build_), hash]];
  version.copies = YES;
  version.handler = ^(XeniaGameRowChild* __unused child, UIView* __unused source) {
    [UIPasteboard generalPasteboard].string = hash;
    UIAccessibilityPostNotification(
        UIAccessibilityAnnouncementNotification,
        NSLocalizedString(@"Copied", @"game page: announced after copying the game version"));
  };
  [children addObject:version];
  if (unavailable_.empty()) {
    return children;
  }
  XeniaGameRowChild* support = [self
      newChild:XeniaGameRowChildKindButton
         title:NSLocalizedString(@"Ask for Support", @"game page: under Patches")
        detail:unavailable_.size() == 1
                   ? NSLocalizedString(@"1 patch is not for this version. Opens a GitHub issue "
                                       @"with the game, its title ID and version, and that "
                                       @"patch's name; nothing else.",
                                       @"game page: under Ask for Support")
                   : [NSString stringWithFormat:NSLocalizedString(
                                                    @"%zu patches are not for this version. Opens "
                                                    @"a GitHub issue with the game, its title ID "
                                                    @"and version, and those patches' names; "
                                                    @"nothing else.",
                                                    @"game page: under Ask for Support"),
                                                unavailable_.size()]];
  support.opensLink = YES;
  __unsafe_unretained XeniaIOSGameActionsViewController* unsafe_self = self;
  support.handler = ^(XeniaGameRowChild* __unused child, UIView* __unused source) {
    [unsafe_self askForSupport];
  };
  [children addObject:support];
  return children;
}

- (void)askForSupport {
  const std::string title_name =
      patch_title_name_.empty() ? std::string(game_title_.UTF8String ?: "") : patch_title_name_;
  NSURL* link =
      [NSURL URLWithString:ToNSString(xe::patcher::VersionSupportURL(
                               title_name, title_id_, module_hash_, build_, unavailable_))];
  if (link) {
    [[UIApplication sharedApplication] openURL:link options:@{} completionHandler:nil];
  }
}

- (XeniaGameRowChild*)newChild:(XeniaGameRowChildKind)kind
                         title:(NSString*)title
                        detail:(NSString*)detail {
  XeniaGameRowChild* child = [[[XeniaGameRowChild alloc] init] autorelease];
  child.kind = kind;
  child.title = title;
  child.detail = detail;
  return child;
}

// The rows that open under a heading, from what is known now.
- (NSArray<XeniaGameRowChild*>*)childrenForAction:(XeniaIOSGameAction)action {
  NSMutableArray<XeniaGameRowChild*>* children = [NSMutableArray array];
  __unsafe_unretained XeniaIOSGameActionsViewController* unsafe_self = self;
  switch (action) {
    case XeniaIOSGameActionPatches: {
      if (!patches_loaded_) {
        [self loadPatches];
      }
      if (patches_.empty()) {
        if (XeniaGameRowChild* damaged = [self newDamagedCopyChild]) {
          [children addObject:damaged];
        }
        [children
            addObject:[self
                          newChild:XeniaGameRowChildKindInfo
                             title:NSLocalizedString(@"No patches for this game.",
                                                     @"game page: under Patches")
                            detail:xe_host_is_mac()
                                       ? [NSString
                                             stringWithFormat:
                                                 NSLocalizedString(
                                                     @"Add its .patch.toml files to %@.",
                                                     @"game page: under Patches (Mac); "
                                                     @"%@ is a folder path"),
                                                 [@((xe_get_ios_storage_root() / xe::patcher::kPatchesFolderName).c_str())
                                                     stringByAbbreviatingWithTildeInPath]]
                                       : NSLocalizedString(
                                             @"Add its .patch.toml files to the patches "
                                             @"folder in Files.",
                                             @"game page: under Patches")]];
        break;
      }
      // The tab's groups, each under a row with its title.
      for (NSDictionary* section in [self newPanelSections]) {
        if (NSString* title = section[@"title"]) {
          XeniaGameRowChild* heading = [self newChild:XeniaGameRowChildKindInfo
                                                title:title
                                               detail:nil];
          heading.heading = YES;
          heading.color = section[@"color"];
          [children addObject:heading];
        }
        [children addObjectsFromArray:section[@"rows"]];
      }
    } break;
    case XeniaIOSGameActionManageContent: {
      for (const IOSInstalledContentEntry& entry : content_) {
        XeniaGameRowChild* child = [self newChild:XeniaGameRowChildKindItem
                                            title:xe_installed_content_display_name(entry)
                                           detail:xe_installed_content_detail(entry)];
        child.image = XeniaInstalledContentRowImage(entry, 40.0);
        child.opensPage = YES;
        const IOSInstalledContentEntry detail_entry = entry;
        child.handler = ^(XeniaGameRowChild* __unused tapped, UIView* __unused source) {
          XeniaPresentInstalledContentDetail(unsafe_self, detail_entry);
        };
        child.deleteTitle =
            entry.linked ? NSLocalizedString(@"Unlink", @"game page: swipe action")
                         : NSLocalizedString(@"Delete", @"game page: swipe action");
        const IOSInstalledContentEntry entry_copy = entry;
        child.deleteHandler = ^(UIView* source) {
          XeniaConfirmRemoveInstalledContent(
              unsafe_self, entry_copy, source,
              ^{
                [unsafe_self.contentHost refreshImportedGamesAsync];
              },
              nil);
        };
        [children addObject:child];
      }
      for (const auto& update : available_updates_) {
        XeniaGameRowChild* install = [self
            newChild:XeniaGameRowChildKindButton
               title:[NSString localizedStringWithFormat:
                        NSLocalizedString(@"Install %@", @"Install linked title update"),
                        xe_installed_content_display_name(update)]
              detail:ToNSString(update.name)];
        const IOSInstalledContentEntry entry = update;
        install.handler = ^(XeniaGameRowChild* __unused tapped, UIView* __unused source) {
          [[unsafe_self contentImporter] installUpdate:entry mediaID:unsafe_self.mediaID];
        };
        [children addObject:install];
      }
      XeniaGameRowChild* add = [self
          newChild:XeniaGameRowChildKindButton
             title:xe_host_is_mac()
                       ? NSLocalizedString(@"Add Updates or DLC…",
                                           @"game page: under Updates & Add-ons (Mac)")
                       : NSLocalizedString(@"Add from Files…", @"game page: under Updates & "
                                                               @"Add-ons")
            detail:content_.empty() ? NSLocalizedString(@"Title updates and DLC for this game.",
                                                        @"game page: under Updates & Add-ons")
                                    : nil];
      add.handler = ^(XeniaGameRowChild* __unused tapped, UIView* __unused source) {
        [unsafe_self addContent];
      };
      [children addObject:add];
      // Saves import back through Add, here or on another device.
      if (xe_title_has_saves(title_id_)) {
        XeniaGameRowChild* export_saves = [self
            newChild:XeniaGameRowChildKindButton
               title:NSLocalizedString(@"Export Saves…", @"game page: under Updates & Add-ons")
              detail:nil];
        const uint32_t title_id = title_id_;
        NSString* name = game_title_.length ? game_title_ : @"Game";
        export_saves.handler = ^(XeniaGameRowChild* __unused tapped, UIView* source) {
          xe_present_saves_export(unsafe_self, title_id, name, source);
        };
        [children addObject:export_saves];
      }
    } break;
    case XeniaIOSGameActionSystemLink:
      [self addSystemLinkChildrenTo:children];
      break;
    case XeniaIOSGameActionLaunchDisc:
      for (NSUInteger i = 0; i < disc_labels_.count; ++i) {
        XeniaGameRowChild* child =
            [self newChild:XeniaGameRowChildKindItem
                     title:disc_labels_[i]
                    detail:i < disc_details_.count ? disc_details_[i] : nil];
        child.handler = ^(XeniaGameRowChild* __unused tapped, UIView* __unused source) {
          if (unsafe_self.discHandler) {
            unsafe_self.discHandler(i);
          }
        };
        [children addObject:child];
      }
      break;
    case XeniaIOSGameActionConvertToZar:
      [children addObject:[self newChild:XeniaGameRowChildKindInfo
                                   title:conversion_summary_
                                             ?: NSLocalizedString(@"Estimating its size…",
                                                                  @"game page: Convert to ZAR")
                                  detail:nil]];
      for (XeniaIOSZarConversionChoice* choice in conversion_choices_) {
        XeniaGameRowChild* child = [self newChild:XeniaGameRowChildKindButton
                                            title:choice.title
                                           detail:choice.detail];
        child.destructive = choice.destructive;
        void (^start)(void) = choice.handler;
        child.handler = ^(XeniaGameRowChild* __unused tapped, UIView* __unused source) {
          if (start) {
            start();
          }
        };
        [children addObject:child];
      }
      break;
    default:
      break;
  }
  return children;
}

// A patch's switch, with what went wrong with it and its description under it.
- (XeniaGameRowChild*)patchChildAtIndex:(size_t)i {
  __unsafe_unretained XeniaIOSGameActionsViewController* unsafe_self = self;
  const auto& patch = patches_[i].second;
  // Only what went wrong; "Applied" under every switch that is on says nothing new.
  NSString* state = patch.apply_status == "applied" ? nil : XeniaPatchStateText(patch);
  NSString* detail = patch.description.empty() ? nil : ToNSString(patch.description);
  if (state) {
    detail = detail ? [NSString stringWithFormat:@"%@\n%@", state, detail] : state;
  }
  if (patch.picture_screen) {
    // Not a switch: the game's Picture setting, set in the game's menu.
    return [self newChild:XeniaGameRowChildKindInfo
                    title:NSLocalizedString(@"Picture", @"Patches: the game's Picture setting")
                   detail:XeniaPicturePatchLine(patch)];
  }
  if (patch.picture_alternative) {
    detail = [NSString stringWithFormat:@"%@%@%@", XeniaPicturePatchLine(patch),
                                        detail ? @"\n" : @"", detail ?: @""];
  }
  XeniaGameRowChild* child = [self newChild:XeniaGameRowChildKindSwitch
                                      title:XeniaPatchDisplayName(patch)
                                     detail:detail];
  child.on = patch.is_enabled;
  child.handler = ^(XeniaGameRowChild* toggled, UIView* __unused source) {
    [unsafe_self setPatch:i enabled:toggled.on];
  };
  return child;
}

#pragma mark - A Mac panel's Patches tab

// Over the patches when the copy's game file doesn't match its signature (its patch check); nil
// otherwise.
- (XeniaGameRowChild*)newDamagedCopyChild {
  if (copy_failure_ != "executable_damaged") {
    return nil;
  }
  XeniaGameRowChild* child = [self
      newChild:XeniaGameRowChildKindInfo
         title:NSLocalizedString(@"Game file may be damaged",
                                 @"game page: Patches; the copy's game file doesn't match its "
                                 @"signature")
        detail:NSLocalizedString(@"This copy's game file doesn't match its signature, so it may "
                                 @"be damaged or modified. Its patches can't be checked, and the "
                                 @"game may not run correctly.",
                                 @"game page: Patches; under \"Game file may be damaged\"")];
  child.image = [[UIImage systemImageNamed:@"exclamationmark.triangle.fill"]
      imageWithTintColor:[UIColor systemYellowColor]
           renderingMode:UIImageRenderingModeAlwaysOriginal];
  return child;
}

// The builds a patch is for, as the file names them ("tu10, tu26"), or nil for every build.
// The note over the patches while the copy's version isn't known: why, from its patch check's
// reason (a CopyCheckFailure name; empty while it hasn't been checked).
static NSString* XeniaCopyNotCheckedNote(const std::string& failure) {
  if (failure == "missing") {
    return NSLocalizedString(@"Your copy wasn't found. Its patches are checked when the game "
                             @"starts.",
                             @"game panel: Patches tab; the game's file is gone");
  }
  if (failure == "unreadable" || failure == "executable_unreadable") {
    return NSLocalizedString(@"Your copy couldn't be read here. Its patches are checked when the "
                             @"game starts.",
                             @"game panel: Patches tab; the game's file couldn't be read");
  }
  if (failure == "update_fails") {
    return NSLocalizedString(@"Your game's update couldn't be read here. Its patches are checked "
                             @"when the game starts.",
                             @"game panel: Patches tab; the installed title update couldn't be "
                             @"read");
  }
  return NSLocalizedString(@"Checked against your copy when the game starts.",
                           @"game panel: Patches tab (Mac); shown before the game's "
                           @"first run, when its version isn't known yet");
}

static NSString* XeniaPatchBuildsText(const xe::ui::IOSPatchEntrySummary& patch) {
  if (patch.builds.empty()) {
    return nil;
  }
  NSMutableArray<NSString*>* names = [NSMutableArray array];
  for (const std::string& build : patch.builds) {
    // "tu26" as a player knows it; "stock" and "disc" are the game without an update.
    if (xe::ui::patch_layout::IsTitleUpdateBuild(build)) {
      [names addObject:[NSString stringWithFormat:NSLocalizedString(
                                                      @"Title Update %d",
                                                      @"game panel: Patches tab; a version of "
                                                      @"the game"),
                                                  std::atoi(build.c_str() + 2)]];
    } else if (build == "stock" || build == "disc" || build == "tu0") {
      [names addObject:NSLocalizedString(@"the game without an update",
                                         @"game panel: Patches tab; a version of the game")];
    } else {
      [names addObject:[ToNSString(build) stringByReplacingOccurrencesOfString:@"_"
                                                                      withString:@" "]];
    }
  }
  return [names componentsJoinedByString:@", "];
}

// The Patches tab, the same on a Mac's panel and on the game page: what applies to the copy
// (XeniaPatchLayoutForFiles, as its cover's chips) in groups by what it does;
// then one closed row with the patches for other versions of the game, the only place a version
// is named; then the game's version, once it has run. Before the patches have loaded, nothing.
- (NSArray<NSDictionary*>*)newPanelSections {
  NSMutableArray<NSDictionary*>* sections = [NSMutableArray array];
  if (!patches_loaded_) {
    return sections;
  }
  if (patches_.empty()) {
    [sections addObject:@{@"rows" : [self childrenForAction:XeniaIOSGameActionPatches]}];
    return sections;
  }
  namespace layout_ns = xe::ui::patch_layout;
  const layout_ns::Layout layout =
      XeniaPatchLayoutForFiles(patch_files_, title_update_installed_, nullptr);
  __unsafe_unretained XeniaIOSGameActionsViewController* unsafe_self = self;
  if (XeniaGameRowChild* damaged = [self newDamagedCopyChild]) {
    [sections addObject:@{@"rows" : @[ damaged ]}];
  } else if (!module_hash_) {
    [sections addObject:@{
      @"rows" : @[ [self newChild:XeniaGameRowChildKindInfo
                            title:XeniaCopyNotCheckedNote(copy_failure_)
                           detail:nil] ]
    }];
  }
  size_t applicable = 0;
  for (const auto& rows : layout.sections) {
    applicable += rows.size();
  }
  size_t other_count = layout.others.size();
  for (const auto& group : layout.by_version) {
    other_count += group.second.size();
  }
  if (!applicable) {
    XeniaGameRowChild* none = [self
        newChild:XeniaGameRowChildKindInfo
           title:module_hash_ ? NSLocalizedString(@"None of this game's patches are for your "
                                                  @"version of the game.",
                                                  @"game panel: Patches tab")
                              : NSLocalizedString(@"None of this game's patches are known to be "
                                                  @"for your copy yet.",
                                                  @"game panel: Patches tab; before the game's "
                                                  @"first run")
          detail:nil];
    [sections addObject:@{@"rows" : @[ none ]}];
  }
  // A name the list would show twice gets a number.
  NSCountedSet* names = [[[NSCountedSet alloc] init] autorelease];
  for (const auto& rows : layout.sections) {
    for (const auto& row : rows) {
      [names addObject:XeniaPatchDisplayName(patches_[row.front()].second)];
    }
  }
  NSMutableDictionary<NSString*, NSNumber*>* seen = [NSMutableDictionary dictionary];
  static const XeniaPatchKind kSectionKinds[layout_ns::kSectionCount] = {
      XeniaPatchKindScreen, XeniaPatchKindFrameRate, XeniaPatchKindGraphics, XeniaPatchKindOther};
  for (int s = 0; s < layout_ns::kSectionCount; ++s) {
    NSMutableArray<XeniaGameRowChild*>* rows = [NSMutableArray array];
    for (const auto& row : layout.sections[s]) {
      // A row's switch turns every patch of its name in the file (setPatch:enabled:).
      XeniaGameRowChild* child = [self patchChildAtIndex:row.front()];
      if ([names countForObject:child.title] > 1) {
        const NSInteger nth = [seen[child.title] integerValue] + 1;
        seen[child.title] = @(nth);
        child.title = [NSString stringWithFormat:@"%@ (%ld)", child.title, (long)nth];
      }
      [rows addObject:child];
    }
    if (!rows.count) {
      continue;
    }
    NSMutableDictionary* section = [NSMutableDictionary dictionary];
    section[@"rows"] = rows;
    section[@"title"] = XeniaPatchKindTitle(kSectionKinds[s]);
    if (UIColor* color = XeniaPatchKindColor(kSectionKinds[s])) {
      section[@"color"] = color;
    }
    [sections addObject:section];
  }
  if (other_count) {
    NSMutableArray<XeniaGameRowChild*>* rows = [NSMutableArray array];
    XeniaGameRowChild* heading = [self
        newChild:XeniaGameRowChildKindItem
           title:[NSString stringWithFormat:NSLocalizedString(
                                                @"Other versions (%zu)",
                                                @"game panel: Patches tab; the patches for other "
                                                @"versions of the game; %zu is how many"),
                                            other_count]
          detail:nil];
    heading.opensInPlace = YES;
    heading.on = panel_others_open_;
    heading.handler = ^(XeniaGameRowChild* __unused child, UIView* __unused source) {
      unsafe_self->panel_others_open_ = !unsafe_self->panel_others_open_;
      [unsafe_self refreshChildrenForAction:XeniaIOSGameActionPatches];
    };
    [rows addObject:heading];
    if (panel_others_open_) {
      // The title updates the copy may be, before it has run: their switches.
      for (const auto& [key, version_rows] : layout.by_version) {
        for (const auto& row : version_rows) {
          XeniaGameRowChild* child = [self patchChildAtIndex:row.front()];
          NSString* builds = XeniaPatchBuildsText(patches_[row.front()].second);
          NSString* line = [NSString
              stringWithFormat:NSLocalizedString(@"For %@",
                                                 @"game panel: Patches tab; %@ lists the "
                                                 @"versions a patch is for"),
                               builds];
          child.detail = child.detail.length
                             ? [NSString stringWithFormat:@"%@\n%@", line, child.detail]
                             : line;
          [rows addObject:child];
        }
      }
      // Read only: what each is and the versions it is for.
      for (size_t i : layout.others) {
        const auto& patch = patches_[i].second;
        NSString* builds = XeniaPatchBuildsText(patch);
        [rows addObject:[self newChild:XeniaGameRowChildKindInfo
                                 title:XeniaPatchDisplayName(patch)
                                detail:builds ? [NSString stringWithFormat:NSLocalizedString(
                                                                               @"For %@",
                                                                               @"game panel: "
                                                                               @"Patches tab; %@ "
                                                                               @"lists the "
                                                                               @"versions a "
                                                                               @"patch is for"),
                                                                           builds]
                                              : NSLocalizedString(
                                                    @"For another version",
                                                    @"game panel: Patches tab")]];
      }
    }
    [sections addObject:@{@"rows" : rows}];
  }
  for (const auto& file : patch_files_) {
    if (file.from_patches_folder) {
      [sections addObject:@{
        @"rows" : @[ [self
            newChild:XeniaGameRowChildKindInfo
               title:NSLocalizedString(@"Patch file", @"game panel: Patches tab")
              detail:[NSString stringWithFormat:NSLocalizedString(
                                                    @"Uses %@ from the patches folder, not the "
                                                    @"built-in file.",
                                                    @"game panel: Patches tab; %@ is the file"),
                                                ToNSString(file.filename)]] ]
      }];
    }
  }
  if (module_hash_) {
    [sections addObject:@{@"rows" : [self versionChildren]}];
  }
  return sections;
}

- (XeniaGameRowChild*)panelChildAtIndexPath:(NSIndexPath*)path {
  if (path.section >= NSInteger(panel_sections_.count)) {
    return nil;
  }
  NSArray<XeniaGameRowChild*>* rows = panel_sections_[path.section][@"rows"];
  return path.row < NSInteger(rows.count) ? rows[path.row] : nil;
}

// The groups again after a load or a switch: in place when they keep their shape, so a switch
// isn't cut short.
- (void)refreshPanelPatches {
  NSArray<NSDictionary*>* sections = [self newPanelSections];
  BOOL same = panel_sections_.count == sections.count;
  for (NSUInteger i = 0; same && i < sections.count; ++i) {
    same = [panel_sections_[i][@"rows"] count] == [sections[i][@"rows"] count];
  }
  // Held until the event ends: a switch's handler may be running this refresh.
  [[panel_sections_ retain] autorelease];
  [panel_sections_ release];
  panel_sections_ = [sections retain];
  if (!table_view_) {
    return;
  }
  if (!same) {
    [table_view_ reloadData];
    return;
  }
  for (UITableViewCell* cell in table_view_.visibleCells) {
    NSIndexPath* path = [table_view_ indexPathForCell:cell];
    XeniaGameRowChild* child = path ? [self panelChildAtIndexPath:path] : nil;
    if (child) {
      [self configureChildCell:cell child:child];
      [self applyMarginsToCell:cell];
    }
  }
}

- (UIView*)tableView:(UITableView*)tableView viewForHeaderInSection:(NSInteger)section {
  if (page_part_ != XeniaGamePagePartPatches || section >= NSInteger(panel_sections_.count)) {
    return nil;
  }
  NSString* title = panel_sections_[section][@"title"];
  if (!title) {
    return nil;
  }
  // A group's title, small and in capitals, in its chip's colour.
  UIView* header = [[[UIView alloc] init] autorelease];
  UILabel* label = [[[UILabel alloc] init] autorelease];
  label.translatesAutoresizingMaskIntoConstraints = NO;
  label.attributedText = [[[NSAttributedString alloc]
      initWithString:[title uppercaseStringWithLocale:[NSLocale currentLocale]]
          attributes:@{NSKernAttributeName : @0.3}] autorelease];
  label.font = [UIFont systemFontOfSize:11.0 weight:UIFontWeightSemibold];
  label.textColor = panel_sections_[section][@"color"] ?: [XeniaTheme textSecondary];
  label.accessibilityTraits = UIAccessibilityTraitHeader;
  [header addSubview:label];
  [NSLayoutConstraint activateConstraints:@[
    [label.leadingAnchor constraintEqualToAnchor:header.layoutMarginsGuide.leadingAnchor
                                        constant:4.0],
    [label.bottomAnchor constraintEqualToAnchor:header.bottomAnchor constant:-6.0],
  ]];
  return header;
}

- (CGFloat)tableView:(UITableView*)tableView heightForHeaderInSection:(NSInteger)section {
  if (page_part_ == XeniaGamePagePartAll) {
    return UITableViewAutomaticDimension;
  }
  const BOOL titled = page_part_ == XeniaGamePagePartPatches &&
                      section < NSInteger(panel_sections_.count) &&
                      panel_sections_[section][@"title"] != nil;
  return titled ? 26.0 : (section == 0 ? 4.0 : 14.0);
}

- (CGFloat)tableView:(UITableView*)tableView heightForFooterInSection:(NSInteger)section {
  return page_part_ == XeniaGamePagePartAll ? UITableViewAutomaticDimension : 4.0;
}

// The room choices from the System Link sheet: the public lobby or a private room.
- (void)addSystemLinkChildrenTo:(NSMutableArray<XeniaGameRowChild*>*)children {
  __unsafe_unretained XeniaIOSGameActionsViewController* unsafe_self = self;
  const uint32_t title_id = title_id_;
  if (!xe_ios_online_features_enabled()) {
    XeniaGameRowChild* turn_on =
        [self newChild:XeniaGameRowChildKindButton
                 title:NSLocalizedString(@"Turn On Online Features",
                                         @"game page: under System Link")
                detail:NSLocalizedString(@"System Link plays over the internet.",
                                         @"game page: under System Link")];
    turn_on.handler = ^(XeniaGameRowChild* __unused tapped, UIView* __unused source) {
      xe_ios_confirm_turn_on_online_features(unsafe_self, ^{
        xe_ios_set_online_features_enabled(YES);
        [unsafe_self refreshChildrenForAction:XeniaIOSGameActionSystemLink];
      });
    };
    [children addObject:turn_on];
    return;
  }
  NSString* code = xe_ios_system_link_room(title_id);
  NSString* lobby_detail = NSLocalizedString(@"Everyone playing this game.",
                                             @"game page: under System Link");
  if (NSString* players = xe_ios_system_link_lobby_players_text(title_id)) {
    lobby_detail = [lobby_detail stringByAppendingFormat:@" %@", players];
  }
  XeniaGameRowChild* lobby =
      [self newChild:XeniaGameRowChildKindCheck
               title:NSLocalizedString(@"Public Lobby", @"game page: under System Link")
              detail:lobby_detail];
  lobby.on = code == nil;
  lobby.handler = ^(XeniaGameRowChild* __unused tapped, UIView* __unused source) {
    xe_ios_set_system_link_room(title_id, nil);
    [unsafe_self refreshChildrenForAction:XeniaIOSGameActionSystemLink];
  };
  [children addObject:lobby];
  if (code) {
    XeniaGameRowChild* room = [self
        newChild:XeniaGameRowChildKindCheck
           title:[NSString stringWithFormat:NSLocalizedString(@"Private Room %@",
                                                              @"game page: under System Link; "
                                                              @"%@ is the room code"),
                                            code]
          detail:NSLocalizedString(@"Only players with the code.",
                                   @"game page: under System Link")];
    room.on = YES;
    [children addObject:room];
  }
  XeniaGameRowChild* create =
      [self newChild:XeniaGameRowChildKindButton
               title:NSLocalizedString(@"Create Private Room", @"game page: under System Link")
              detail:nil];
  create.handler = ^(XeniaGameRowChild* __unused tapped, UIView* source) {
    xe_ios_set_system_link_room(title_id, xe_ios_new_system_link_room_code());
    [unsafe_self refreshChildrenForAction:XeniaIOSGameActionSystemLink];
    xe_ios_share_system_link_invite(unsafe_self, title_id, unsafe_self->game_title_, source);
  };
  [children addObject:create];
  XeniaGameRowChild* join =
      [self newChild:XeniaGameRowChildKindButton
               title:NSLocalizedString(@"Join with Code…", @"game page: under System Link")
              detail:nil];
  join.handler = ^(XeniaGameRowChild* __unused tapped, UIView* __unused source) {
    xe_ios_present_system_link_join_alert(unsafe_self, title_id, ^{
      [unsafe_self refreshChildrenForAction:XeniaIOSGameActionSystemLink];
    });
  };
  [children addObject:join];
  if (code) {
    XeniaGameRowChild* share =
        [self newChild:XeniaGameRowChildKindButton
                 title:NSLocalizedString(@"Share Invite…", @"game page: under System Link")
                detail:nil];
    share.handler = ^(XeniaGameRowChild* __unused tapped, UIView* source) {
      xe_ios_share_system_link_invite(unsafe_self, title_id, unsafe_self->game_title_, source);
    };
    [children addObject:share];
  }
}

- (UITableViewCell*)childCell:(XeniaGameRowChild*)child tableView:(UITableView*)tableView {
  UITableViewCell* cell = [tableView dequeueReusableCellWithIdentifier:kChildCellIdentifier];
  if (!cell) {
    cell = [[[UITableViewCell alloc] initWithStyle:UITableViewCellStyleDefault
                                   reuseIdentifier:kChildCellIdentifier] autorelease];
    cell.backgroundColor = [UIColor clearColor];
  }
  [self configureChildCell:cell child:child];
  return cell;
}

// A row under a heading: its title, a line or two under it, and a switch or a checkmark when it
// has one. Rows that do something read in the accent colour; information reads quieter.
- (void)configureChildCell:(UITableViewCell*)cell child:(XeniaGameRowChild*)child {
  UIListContentConfiguration* content =
      xe_style_list_content([UIListContentConfiguration subtitleCellConfiguration]);
  content.text = child.title;
  if (child.heading) {
    // As the panel's section headers: small capitals in the group's colour.
    content.text = [child.title uppercaseStringWithLocale:[NSLocale currentLocale]];
    content.textProperties.font = [UIFont systemFontOfSize:11.0 weight:UIFontWeightSemibold];
    content.textProperties.color = child.color ?: [XeniaTheme textSecondary];
    cell.contentConfiguration = content;
    cell.accessoryView = nil;
    cell.accessoryType = UITableViewCellAccessoryNone;
    cell.accessibilityValue = nil;
    cell.accessibilityHint = nil;
    cell.selectionStyle = UITableViewCellSelectionStyleNone;
    cell.accessibilityTraits = UIAccessibilityTraitHeader;
    return;
  }
  const BOOL button = child.kind == XeniaGameRowChildKindButton;
  content.textProperties.color = child.destructive ? [UIColor systemRedColor]
                                 : button          ? [XeniaTheme accent]
                                 : child.kind == XeniaGameRowChildKindInfo
                                     ? [XeniaTheme textSecondary]
                                     : [XeniaTheme textPrimary];
  content.textProperties.font = xe_form_font(UIFontTextStyleBody, 17.0, UIFontWeightRegular);
  if (child.image) {
    content.image = child.image;
    content.imageProperties.maximumSize = CGSizeMake(40.0, 40.0);
  }
  if (child.detail.length) {
    content.secondaryText = child.detail;
    content.secondaryTextProperties.color = [XeniaTheme textSecondary];
    content.secondaryTextProperties.font =
        xe_scaled_system_font(UIFontTextStyleSubheadline, 14.0, UIFontWeightRegular);
    content.secondaryTextProperties.numberOfLines = 0;
    // The whole text shows already; a Mac would otherwise also float it over the row on hover.
    content.secondaryTextProperties.showsExpansionTextWhenTruncated = NO;
    content.textToSecondaryTextVerticalPadding = 2.0;
  }
  cell.contentConfiguration = content;
  cell.accessoryView = nil;
  cell.accessoryType = UITableViewCellAccessoryNone;
  cell.tintColor = [XeniaTheme accent];
  cell.accessibilityHint = nil;
  switch (child.kind) {
    case XeniaGameRowChildKindSwitch: {
      UISwitch* toggle = xe_make_switch();
      toggle.on = child.on;
      toggle.accessibilityLabel = child.title;
      __unsafe_unretained XeniaIOSGameActionsViewController* unsafe_self = self;
      [toggle addAction:[UIAction actionWithHandler:^(UIAction* action) {
                [unsafe_self child:child switchedTo:((UISwitch*)action.sender).on];
              }]
          forControlEvents:UIControlEventValueChanged];
      cell.accessoryView = toggle;
    } break;
    case XeniaGameRowChildKindCheck:
      cell.accessoryType =
          child.on ? UITableViewCellAccessoryCheckmark : UITableViewCellAccessoryNone;
      break;
    default:
      break;
  }
  if (child.opensPage) {
    cell.accessoryView = [self newChevron];
  }
  if (child.opensInPlace) {
    UIImageView* chevron = [self newChevron];
    chevron.transform = child.on ? CGAffineTransformMakeRotation(M_PI_2) : CGAffineTransformIdentity;
    cell.accessoryView = chevron;
    cell.accessibilityValue =
        child.on ? NSLocalizedString(@"Open", @"game page: accessibility value of a list shown")
                 : NSLocalizedString(@"Closed", @"game page: accessibility value of a list hidden");
  } else {
    cell.accessibilityValue = nil;
  }
  if (child.opensLink) {
    UIImageView* arrow = [[[UIImageView alloc]
        initWithImage:[UIImage systemImageNamed:@"arrow.up.right"]] autorelease];
    arrow.tintColor = [XeniaTheme textSecondary];
    cell.accessoryView = arrow;
  }
  if (child.copies) {
    UIImageView* copy =
        [[[UIImageView alloc] initWithImage:[UIImage systemImageNamed:@"doc.on.doc"]] autorelease];
    copy.tintColor = [XeniaTheme accent];
    cell.accessoryView = copy;
    cell.accessibilityHint =
        NSLocalizedString(@"Copies it.", @"game page: accessibility hint of a row a tap copies");
  }
  cell.selectionStyle = child.kind == XeniaGameRowChildKindInfo && !child.copies
                            ? UITableViewCellSelectionStyleNone
                            : UITableViewCellSelectionStyleDefault;
  cell.accessibilityTraits =
      (child.kind == XeniaGameRowChildKindInfo && !child.copies ? UIAccessibilityTraitStaticText
                                                                : UIAccessibilityTraitButton) |
      (child.kind == XeniaGameRowChildKindCheck && child.on ? UIAccessibilityTraitSelected : 0) |
      (child.opensLink ? UIAccessibilityTraitLink : 0);
}

- (UIImageView*)newChevron {
  UIImageView* chevron = [[[UIImageView alloc]
      initWithImage:[UIImage
                        systemImageNamed:@"chevron.right"
                        withConfiguration:[UIImageSymbolConfiguration
                                              configurationWithPointSize:14.0
                                                                  weight:
                                                                      UIImageSymbolWeightSemibold]]]
      autorelease];
  chevron.tintColor = [UIColor tertiaryLabelColor];
  return chevron;
}

// Every heading is one 53-pt row (rule 3's 52-pt row plus the hairline), scaled with the text
// size. Self-sizing gave a heading with no value, Convert to ZAR, ~30 pt more than the rest;
// the rows under a heading still size to what they hold.
- (CGFloat)tableView:(UITableView*)tableView heightForRowAtIndexPath:(NSIndexPath*)indexPath {
  if (page_part_ == XeniaGamePagePartPatches) {
    return UITableViewAutomaticDimension;
  }
  XeniaGameRowChild* child = nil;
  [self rowForTableRow:indexPath.row child:&child];
  // A Mac's rows are the form's (ios_mac_form.h): as tall as their text and padding.
  if (child || xe_host_is_mac()) {
    return UITableViewAutomaticDimension;
  }
  return ceil([[UIFontMetrics metricsForTextStyle:UIFontTextStyleBody]
      scaledValueForValue:53.0 compatibleWithTraitCollection:tableView.traitCollection]);
}

- (UITableViewCell*)tableView:(UITableView*)tableView
        cellForRowAtIndexPath:(NSIndexPath*)indexPath {
  XeniaGameRowChild* child = nil;
  if (page_part_ == XeniaGamePagePartPatches) {
    child = [self panelChildAtIndexPath:indexPath];
  } else {
    [self rowForTableRow:indexPath.row child:&child];
  }
  UITableViewCell* cell = child ? [self childCell:child tableView:tableView]
                                : [self actionCellAtIndexPath:indexPath tableView:tableView];
  if (page_part_ != XeniaGamePagePartAll) {
    // A panel's rows sit in groups a little lighter than the glass under them.
    cell.backgroundColor = [UIColor colorWithWhite:1.0 alpha:0.06];
  }
  [self applyMarginsToCell:cell];
  [self applySeparatorToCell:cell atRow:indexPath.row];
  return cell;
}

// Separators go between rows only, never under the last one.
- (void)applySeparatorToCell:(UITableViewCell*)cell atRow:(NSInteger)row {
  // A panel's groups end their own separators.
  if (page_part_ != XeniaGamePagePartAll) {
    return;
  }
  const BOOL last = row == [table_view_ numberOfRowsInSection:0] - 1;
  cell.separatorInset =
      last ? UIEdgeInsetsMake(0.0, CGRectGetWidth(table_view_.bounds) + 1000.0, 0.0, 0.0)
           : table_view_.separatorInset;
}

// After rows come or go, the row that is last changes.
- (void)updateSeparators {
  for (UITableViewCell* cell in table_view_.visibleCells) {
    NSIndexPath* path = [table_view_ indexPathForCell:cell];
    if (path) {
      [self applySeparatorToCell:cell atRow:path.row];
    }
  }
}

- (UITableViewCell*)actionCellAtIndexPath:(NSIndexPath*)indexPath
                                tableView:(UITableView*)tableView {
  UITableViewCell* cell = [tableView dequeueReusableCellWithIdentifier:kActionCellIdentifier];
  if (!cell) {
    cell = [[[UITableViewCell alloc] initWithStyle:UITableViewCellStyleDefault
                                   reuseIdentifier:kActionCellIdentifier] autorelease];
    cell.backgroundColor = [UIColor clearColor];
  }
  [self configureActionCell:cell atIndexPath:indexPath];
  return cell;
}

// A heading: its symbol, title, what it is set to, and a chevron that turns down while it's open.
- (void)configureActionCell:(UITableViewCell*)cell atIndexPath:(NSIndexPath*)indexPath {
  XeniaGameRowChild* child = nil;
  const XeniaIOSGameActionRow row = [self rowForTableRow:indexPath.row child:&child];
  NSString* summary = [self summaryForAction:row.action];
  // Every heading takes the value layout, with or without a value, so rows share one height.
  UIListContentConfiguration* content =
      xe_style_list_content([UIListContentConfiguration valueCellConfiguration]);
  content.text = row.title;
  content.textProperties.color = [XeniaTheme textPrimary];
  content.textProperties.font = xe_form_font(UIFontTextStyleBody, 17.0, UIFontWeightRegular);
  content.image = [UIImage systemImageNamed:row.symbol];
  content.imageProperties.tintColor = [XeniaTheme textSecondary];
  content.imageToTextPadding = kSymbolPadding;
  content.imageProperties.reservedLayoutSize = CGSizeMake(kSymbolWidth, 0.0);
  if (summary) {
    content.secondaryText = summary;
    content.secondaryTextProperties.color = [XeniaTheme textSecondary];
    content.secondaryTextProperties.font =
        xe_form_font(UIFontTextStyleBody, 17.0, UIFontWeightRegular);
    // Status is a dot and words (rule 5).
    if (row.action == XeniaIOSGameActionCompatibility && status_color_) {
      NSMutableAttributedString* value = [[[NSMutableAttributedString alloc]
          initWithString:[@"\u25CF  " stringByAppendingString:summary]
              attributes:@{NSForegroundColorAttributeName : [XeniaTheme textSecondary]}]
          autorelease];
      [value addAttribute:NSForegroundColorAttributeName value:status_color_
                    range:NSMakeRange(0, 1)];
      content.secondaryAttributedText = value;
    }
  }
  cell.contentConfiguration = content;
  const BOOL open = [self shownChildrenForAction:row.action] != nil;
  UIImageView* chevron = [self newChevron];
  chevron.transform = open ? CGAffineTransformMakeRotation(M_PI_2) : CGAffineTransformIdentity;
  cell.accessoryType = UITableViewCellAccessoryNone;
  cell.accessoryView = chevron;
  cell.accessibilityTraits = UIAccessibilityTraitButton;
  cell.accessibilityValue =
      [NSString stringWithFormat:@"%@%@", summary ? [summary stringByAppendingString:@", "] : @"",
                                 open ? NSLocalizedString(@"Expanded", @"game page: row state")
                                      : NSLocalizedString(@"Collapsed", @"game page: row state")];
}

// A heading's summary and chevron, on the cell already showing.
- (void)refreshHeadingForAction:(XeniaIOSGameAction)action animated:(BOOL)animated {
  const NSInteger table_row = [self tableRowForAction:action];
  if (table_row == NSNotFound) {
    return;
  }
  NSIndexPath* path = [NSIndexPath indexPathForRow:table_row inSection:0];
  UITableViewCell* cell = [table_view_ cellForRowAtIndexPath:path];
  if (!cell) {
    return;
  }
  const CGAffineTransform turned = cell.accessoryView.transform;
  [self configureActionCell:cell atIndexPath:path];
  [self applyMarginsToCell:cell];
  if (animated && cell.accessoryView) {
    const CGAffineTransform target = cell.accessoryView.transform;
    cell.accessoryView.transform = turned;
    [UIView animateWithDuration:0.3
                     animations:^{
                       cell.accessoryView.transform = target;
                     }];
  }
}

- (NSArray<NSIndexPath*>*)childPathsFromRow:(NSInteger)heading_row count:(NSUInteger)count {
  NSMutableArray<NSIndexPath*>* paths = [NSMutableArray array];
  for (NSUInteger i = 0; i < count; ++i) {
    [paths addObject:[NSIndexPath indexPathForRow:heading_row + 1 + NSInteger(i) inSection:0]];
  }
  return paths;
}

// Opens or closes the rows under a heading. Some of what they show loads first.
- (void)toggleAction:(XeniaIOSGameAction)action {
  if (![self shownChildrenForAction:action]) {
    if (action == XeniaIOSGameActionManageContent && !content_loaded_) {
      [self loadContentThen:^{
        [self toggleAction:action];
      }];
      return;
    }
    if (action == XeniaIOSGameActionSystemLink) {
      xe_ios_system_link_refresh_online();
    }
    if (action == XeniaIOSGameActionConvertToZar && conversion_choices_loader_ &&
        !conversion_loading_) {
      conversion_loading_ = YES;
      // The estimate answers again after it reads the game, seconds later and maybe after the
      // page has closed: the page is kept until then, and let go on the main queue.
      std::shared_ptr<void> keep([self retain], [](void* owner) {
        dispatch_async(dispatch_get_main_queue(), ^{
          [static_cast<id>(owner) release];
        });
      });
      __unsafe_unretained XeniaIOSGameActionsViewController* unsafe_self = self;
      conversion_choices_loader_(^(NSString* summary, BOOL __unused estimating,
                                   NSArray<XeniaIOSZarConversionChoice*>* choices) {
        (void)keep;
        [unsafe_self->conversion_summary_ release];
        unsafe_self->conversion_summary_ = [summary copy];
        [unsafe_self->conversion_choices_ release];
        unsafe_self->conversion_choices_ = [choices copy];
        // A closed or covered page shows the answer when it next appears.
        if (unsafe_self.viewIfLoaded.window) {
          [unsafe_self refreshChildrenForAction:XeniaIOSGameActionConvertToZar];
        }
      });
    }
  }
  if ([self tableRowForAction:action] == NSNotFound) {
    return;
  }
  NSArray<XeniaGameRowChild*>* shown = [self shownChildrenForAction:action];
  NSArray<XeniaGameRowChild*>* children = shown ? nil : [self childrenForAction:action];
  // One heading is open at a time, so the page keeps its shape: opening one closes the other.
  NSMutableArray<NSNumber*>* closing = [NSMutableArray array];
  NSMutableArray<NSIndexPath*>* removed = [NSMutableArray array];
  for (NSNumber* open in shown_children_.allKeys) {
    if (shown && open.integerValue != action) {
      continue;
    }
    const XeniaIOSGameAction open_action = XeniaIOSGameAction(open.integerValue);
    [closing addObject:open];
    [removed addObjectsFromArray:[self childPathsFromRow:[self tableRowForAction:open_action]
                                                   count:shown_children_[open].count]];
  }
  __block NSInteger heading_row = NSNotFound;
  const NSUInteger count = children.count;
  [table_view_ performBatchUpdates:^{
    [shown_children_ removeObjectsForKeys:closing];
    [table_view_ deleteRowsAtIndexPaths:removed withRowAnimation:UITableViewRowAnimationFade];
    heading_row = [self tableRowForAction:action];
    if (!shown) {
      shown_children_[@(action)] = children;
      [table_view_ insertRowsAtIndexPaths:[self childPathsFromRow:heading_row count:count]
                         withRowAnimation:UITableViewRowAnimationFade];
    }
  }
                        completion:^(BOOL) {
                          // After the rows have their real heights, or the page moves twice.
                          if (count) {
                            [self revealHeadingRow:heading_row childCount:count];
                          }
                        }];
  // The headings keep their places, so their chevrons and summaries change in place.
  for (NSNumber* closed in closing) {
    if (closed.integerValue != action) {
      [self refreshHeadingForAction:XeniaIOSGameAction(closed.integerValue) animated:YES];
    }
  }
  [self refreshHeadingForAction:action animated:YES];
  [self updateSeparators];
}

// Shows the rows just opened under a heading: all of them, or the heading at the top when
// they don't fit.
- (void)revealHeadingRow:(NSInteger)heading_row childCount:(NSUInteger)count {
  const CGFloat needed = table_view_.estimatedRowHeight * (count + 1);
  if (needed <= CGRectGetHeight(table_view_.bounds) - table_view_.contentInset.bottom) {
    [table_view_
        scrollToRowAtIndexPath:[NSIndexPath indexPathForRow:heading_row + NSInteger(count)
                                                  inSection:0]
              atScrollPosition:UITableViewScrollPositionNone
                      animated:YES];
    return;
  }
  // Under the page's title bar, which comes in as the page scrolls and covers the top.
  const CGRect heading =
      [table_view_ rectForRowAtIndexPath:[NSIndexPath indexPathForRow:heading_row inSection:0]];
  const CGFloat bar = table_view_.tableHeaderView == header_
                          ? MAX(CGRectGetMaxY(top_bar_.frame), table_view_.adjustedContentInset.top)
                          : table_view_.adjustedContentInset.top;
  const CGFloat bottom =
      MAX(-table_view_.adjustedContentInset.top,
          table_view_.contentSize.height - CGRectGetHeight(table_view_.bounds) +
              table_view_.adjustedContentInset.bottom);
  [table_view_ setContentOffset:CGPointMake(0.0, MIN(CGRectGetMinY(heading) - bar, bottom))
                       animated:YES];
}

// What's open under a heading changed: the rows follow, in place when there are as many.
- (void)refreshChildrenForAction:(XeniaIOSGameAction)action {
  if (page_part_ == XeniaGamePagePartPatches) {
    if (action == XeniaIOSGameActionPatches) {
      [self refreshPanelPatches];
    }
    return;
  }
  // Held past the swap below: the old rows (and a handler that may be running this refresh)
  // stay alive until the event ends.
  NSArray<XeniaGameRowChild*>* shown = [[[self shownChildrenForAction:action] retain] autorelease];
  if (shown && table_view_) {
    NSArray<XeniaGameRowChild*>* children = [self childrenForAction:action];
    const NSInteger heading_row = [self tableRowForAction:action];
    if (children.count == shown.count) {
      shown_children_[@(action)] = children;
      for (NSUInteger i = 0; i < children.count; ++i) {
        UITableViewCell* cell = [table_view_
            cellForRowAtIndexPath:[NSIndexPath indexPathForRow:heading_row + 1 + NSInteger(i)
                                                     inSection:0]];
        if (cell) {
          [self configureChildCell:cell child:children[i]];
          [self applyMarginsToCell:cell];
        }
      }
    } else {
      [table_view_ performBatchUpdates:^{
        shown_children_[@(action)] = children;
        [table_view_ deleteRowsAtIndexPaths:[self childPathsFromRow:heading_row count:shown.count]
                           withRowAnimation:UITableViewRowAnimationFade];
        [table_view_
            insertRowsAtIndexPaths:[self childPathsFromRow:heading_row count:children.count]
                  withRowAnimation:UITableViewRowAnimationFade];
      }
                            completion:nil];
      [self updateSeparators];
    }
  }
  [self refreshHeadingForAction:action animated:NO];
}

- (void)child:(XeniaGameRowChild*)child switchedTo:(BOOL)on {
  child.on = on;
  if (child.handler) {
    child.handler(child, nil);
  }
}

// One switch per name: the file's patches of that name for other versions of the game (its
// title updates, or campaign and multiplayer) are turned with it, so a patch that is on stays on
// in the version the game runs as next.
- (void)setPatch:(size_t)index enabled:(BOOL)enabled {
  if (index >= patches_.size()) {
    return;
  }
  std::vector<size_t> same = {index};
  for (size_t j = 0; j < patches_.size() && !patches_[index].second.name.empty(); ++j) {
    if (j != index && patches_[j].first == patches_[index].first &&
        patches_[j].second.name == patches_[index].second.name) {
      same.push_back(j);
    }
  }
  std::string status;
  bool saved = app_context_ != nullptr;
  for (size_t j : same) {
    auto& entry = patches_[j];
    saved = saved &&
            app_context_->SetPatchEnabled(title_id_, entry.first, entry.second, enabled, &status);
    if (saved) {
      entry.second.is_enabled = enabled;
    }
  }
  if (!saved) {
    XEPresentOKAlert(
        self, NSLocalizedString(@"Patch Not Saved", @"game patches view controller: user-visible text"),
        status.empty() ? NSLocalizedString(@"Failed to update patch state.",
                                           @"game patches view controller: user-visible text")
                       : ToNSString(status));
  } else {
    [[NSNotificationCenter defaultCenter] postNotificationName:XeniaGamePatchesDidChangeNotification
                                                        object:@(title_id_)];
  }
  // A switch that didn't save goes back.
  [self refreshChildrenForAction:XeniaIOSGameActionPatches];
}

- (XeniaGameContentImporter*)contentImporter {
  if (!content_importer_) {
    content_importer_ = [[XeniaGameContentImporter alloc] initWithTitleID:self.contentTitleID
                                                                     host:content_host_
                                                                presenter:self];
  }
  return content_importer_;
}

- (void)addContent {
  [[self contentImporter] present];
}

- (void)tableView:(UITableView*)tableView didSelectRowAtIndexPath:(NSIndexPath*)indexPath {
  [tableView deselectRowAtIndexPath:indexPath animated:YES];
  XeniaGameRowChild* child = nil;
  XeniaIOSGameActionRow row = {};
  if (page_part_ == XeniaGamePagePartPatches) {
    child = [self panelChildAtIndexPath:indexPath];
    if (!child) {
      return;
    }
  } else {
    row = [self rowForTableRow:indexPath.row child:&child];
  }
  if (child) {
    UITableViewCell* cell = [tableView cellForRowAtIndexPath:indexPath];
    switch (child.kind) {
      case XeniaGameRowChildKindInfo:
        if (child.copies && child.handler) {
          child.handler(child, cell ?: tableView);
        }
        break;
      case XeniaGameRowChildKindSwitch: {
        // The whole row flips its switch.
        UISwitch* toggle = (UISwitch*)cell.accessoryView;
        if ([toggle isKindOfClass:[UISwitch class]]) {
          [toggle setOn:!toggle.on animated:YES];
        }
        [self child:child switchedTo:!child.on];
      } break;
      default:
        if (child.handler) {
          child.handler(child, cell ?: tableView);
        }
        break;
    }
    return;
  }
  // Compatibility is its own page; every other heading opens in place.
  if (row.action == XeniaIOSGameActionCompatibility) {
    [self perform:XeniaIOSGameActionCompatibility];
    return;
  }
  [self toggleAction:row.action];
}

- (UISwipeActionsConfiguration*)tableView:(UITableView*)tableView
    trailingSwipeActionsConfigurationForRowAtIndexPath:(NSIndexPath*)indexPath {
  XeniaGameRowChild* child = nil;
  if (page_part_ == XeniaGamePagePartPatches) {
    child = [self panelChildAtIndexPath:indexPath];
  } else {
    [self rowForTableRow:indexPath.row child:&child];
  }
  if (!child.deleteHandler) {
    return [UISwipeActionsConfiguration configurationWithActions:@[]];
  }
  void (^remove)(UIView*) = child.deleteHandler;
  UIContextualAction* action = [UIContextualAction
      contextualActionWithStyle:UIContextualActionStyleDestructive
                          title:child.deleteTitle
                        handler:^(UIContextualAction* __unused contextual, UIView* source,
                                  void (^completion)(BOOL)) {
                          remove([tableView cellForRowAtIndexPath:indexPath] ?: source);
                          completion(YES);
                        }];
  return [UISwipeActionsConfiguration configurationWithActions:@[ action ]];
}

// A Mac deletes an update, add-on or disc from its row's Control-click menu; iPhone and iPad
// keep long presses as they were.
- (BOOL)respondsToSelector:(SEL)selector {
  if (selector == @selector(tableView:contextMenuConfigurationForRowAtIndexPath:point:) &&
      !xe_host_is_mac()) {
    return NO;
  }
  // Group titles and spacing are a Mac panel's; the page keeps the table's own.
  if ((selector == @selector(tableView:viewForHeaderInSection:) ||
       selector == @selector(tableView:heightForHeaderInSection:) ||
       selector == @selector(tableView:heightForFooterInSection:)) &&
      page_part_ == XeniaGamePagePartAll) {
    return NO;
  }
  return [super respondsToSelector:selector];
}

- (UIContextMenuConfiguration*)tableView:(UITableView*)tableView
    contextMenuConfigurationForRowAtIndexPath:(NSIndexPath*)indexPath
                                        point:(CGPoint __unused)point {
  return XEContextMenuForSwipeActions(
      tableView, indexPath,
      [self tableView:tableView trailingSwipeActionsConfigurationForRowAtIndexPath:indexPath]);
}

@end
