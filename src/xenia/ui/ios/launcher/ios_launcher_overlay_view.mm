/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/launcher/ios_launcher_overlay_view.h"

#import <CoreImage/CoreImage.h>

#include <cmath>

#import "xenia/ui/ios/launcher/ios_compat_data.h"
#import "xenia/ui/ios/launcher/ios_game_actions_view_controller.h"
#import "xenia/ui/ios/launcher/ios_game_art.h"
#import "xenia/ui/ios/launcher/ios_game_tile_cell.h"
#import "xenia/ui/ios/launcher/ios_library_ambient_view.h"
#import "xenia/ui/ios/launcher/ios_library_inspector_view.h"
#import "xenia/ui/ios/launcher/ios_patch_kinds.h"
#import "xenia/ui/ios/shared/ios_system_link.h"
#import "xenia/ui/ios/shared/ios_system_utils.h"
#import "xenia/ui/ios/shared/ios_art_wash.h"
#import "xenia/ui/ios/shared/ios_host_capabilities.h"
#import "xenia/ui/ios/shared/ios_online_features.h"
#import "xenia/ui/ios/shared/ios_theme.h"
#import "xenia/ui/ios/shared/ios_theme_controls.h"
#import "xenia/ui/ios/shared/ios_view_helpers.h"

// The Window menu's commands (ios_main_menu.mm), which the toolbar's Friends and Public Games
// send up the responder chain.
@protocol XeniaLauncherOnlineCommands
- (void)friendsCommand:(id)sender;
- (void)publicGamesCommand:(id)sender;
@end

// Fetches the wide background art of |title_ids| one at a time, so a game's page has it the first
// time it opens. Each title is asked for once per run while Online Features is on; titles the art
// repository has no image for are remembered by the art cache and not asked for again for a while.
UIActionIdentifier const XeniaLibraryTileMenuPlayIdentifier = @"xenia.library.tile.play";
UIActionIdentifier const XeniaLibraryTileMenuGamePageIdentifier = @"xenia.library.tile.game-page";

namespace {

// |elements| without the actions a Mac's banner has as buttons (Play, Game Page); inline groups
// that end up empty go too.
NSArray<UIMenuElement*>* XEWithoutBannerActions(NSArray<UIMenuElement*>* elements) {
  NSMutableArray<UIMenuElement*>* kept = [NSMutableArray arrayWithCapacity:elements.count];
  for (UIMenuElement* element in elements) {
    if ([element isKindOfClass:[UIAction class]]) {
      UIActionIdentifier identifier = ((UIAction*)element).identifier;
      if ([identifier isEqualToString:XeniaLibraryTileMenuPlayIdentifier] ||
          [identifier isEqualToString:XeniaLibraryTileMenuGamePageIdentifier]) {
        continue;
      }
    } else if ([element isKindOfClass:[UIMenu class]]) {
      UIMenu* menu = (UIMenu*)element;
      NSArray<UIMenuElement*>* children = XEWithoutBannerActions(menu.children);
      if (!children.count) {
        continue;
      }
      element = [menu menuByReplacingChildren:children];
    }
    [kept addObject:element];
  }
  return kept;
}

}  // namespace

static void XEPrefetchBackgroundArt(NSArray<NSNumber*>* title_ids, NSUInteger index) {
  static NSMutableSet<NSNumber*>* requested = [[NSMutableSet alloc] init];
  if (!xe_ios_online_features_enabled()) {
    return;
  }
  while (index < title_ids.count &&
         ([requested containsObject:title_ids[index]] ||
          xe_has_cached_game_background_art(title_ids[index].unsignedIntValue))) {
    ++index;
  }
  if (index >= title_ids.count) {
    return;
  }
  NSNumber* title_id = title_ids[index];
  [requested addObject:title_id];
  xe_fetch_game_background_art(title_id.unsignedIntValue, ^(UIImage* __unused image) {
    XEPrefetchBackgroundArt(title_ids, index + 1);
  });
}

@implementation XeniaIOSDashboardTile

- (void)dealloc {
  [_dashboardPath release];
  [_version release];
  [super dealloc];
}

@end

@implementation XeniaIOSLauncherGameSnapshot

- (void)dealloc {
  [_title release];
  [_contentTypeName release];
  [_compatStatus release];
  [_compatPerf release];
  [_compatNotes release];
  [_iconData release];
  [_lastPlayed release];
  [super dealloc];
}

@end

namespace {
NSString* const kLastPlayedDefaultsKey = @"XeniaLastPlayedDates";
NSString* const kLibrarySortDefaultsKey = @"XeniaLibrarySort";

NSString* xe_last_played_key(uint32_t title_id) {
  return [NSString stringWithFormat:@"%08X", title_id];
}
}  // namespace

void XeniaIOSRecordGamePlayed(uint32_t title_id) {
  if (!title_id) {
    return;
  }
  NSUserDefaults* defaults = [NSUserDefaults standardUserDefaults];
  NSMutableDictionary* dates =
      [[[defaults dictionaryForKey:kLastPlayedDefaultsKey] mutableCopy] autorelease]
          ?: [NSMutableDictionary dictionary];
  dates[xe_last_played_key(title_id)] = [NSDate date];
  [defaults setObject:dates forKey:kLastPlayedDefaultsKey];
}

NSDate* XeniaIOSLastPlayedDate(uint32_t title_id) {
  if (!title_id) {
    return nil;
  }
  id date = [[NSUserDefaults standardUserDefaults]
      dictionaryForKey:kLastPlayedDefaultsKey][xe_last_played_key(title_id)];
  return [date isKindOfClass:[NSDate class]] ? date : nil;
}

// The header's row. On a game page only its ✕ and ⋯ show, and the page's rows can reach up beside
// them (the first row sits level with ✕ on a phone on its side), so the rest of the row lets
// touches through.
// A Mac's grid starts each row at the left margin: a flow layout spreads a row that isn't full
// (a library of three games) across the whole width.
@interface XeniaLeftAlignedGridLayout : UICollectionViewFlowLayout
@end

@implementation XeniaLeftAlignedGridLayout

- (UICollectionViewLayoutAttributes*)alignedCopyOf:(UICollectionViewLayoutAttributes*)attributes {
  if (!attributes || attributes.representedElementCategory != UICollectionElementCategoryCell) {
    return attributes;
  }
  UICollectionView* view = self.collectionView;
  id<UICollectionViewDelegateFlowLayout> delegate =
      (id<UICollectionViewDelegateFlowLayout>)view.delegate;
  const NSInteger section = attributes.indexPath.section;
  const UIEdgeInsets inset =
      [delegate respondsToSelector:@selector(collectionView:layout:insetForSectionAtIndex:)]
          ? [delegate collectionView:view layout:self insetForSectionAtIndex:section]
          : self.sectionInset;
  const CGFloat spacing =
      [delegate respondsToSelector:@selector(collectionView:
                                                     layout:minimumInteritemSpacingForSectionAtIndex:)]
          ? [delegate collectionView:view
                                           layout:self
              minimumInteritemSpacingForSectionAtIndex:section]
          : self.minimumInteritemSpacing;
  const CGFloat width = CGRectGetWidth(attributes.frame);
  const CGFloat room = CGRectGetWidth(view.bounds) - inset.left - inset.right;
  const NSInteger columns =
      MAX(static_cast<NSInteger>(std::floor((room + spacing + 0.5) / (width + spacing))), 1);
  UICollectionViewLayoutAttributes* aligned = [[attributes copy] autorelease];
  CGRect frame = aligned.frame;
  frame.origin.x = inset.left + (attributes.indexPath.item % columns) * (width + spacing);
  aligned.frame = frame;
  return aligned;
}

- (NSArray<UICollectionViewLayoutAttributes*>*)layoutAttributesForElementsInRect:(CGRect)rect {
  NSArray<UICollectionViewLayoutAttributes*>* attributes =
      [super layoutAttributesForElementsInRect:rect];
  NSMutableArray* aligned = [NSMutableArray arrayWithCapacity:attributes.count];
  for (UICollectionViewLayoutAttributes* item in attributes) {
    [aligned addObject:[self alignedCopyOf:item]];
  }
  return aligned;
}

- (UICollectionViewLayoutAttributes*)layoutAttributesForItemAtIndexPath:(NSIndexPath*)indexPath {
  return [self alignedCopyOf:[super layoutAttributesForItemAtIndexPath:indexPath]];
}

@end

@interface XeniaLauncherHeaderView : UIView
@property(nonatomic, assign) BOOL passesTouchesThrough;
@end

@implementation XeniaLauncherHeaderView
- (UIView*)hitTest:(CGPoint)point withEvent:(UIEvent*)event {
  UIView* hit = [super hitTest:point withEvent:event];
  return hit == self && _passesTouchesThrough ? nil : hit;
}
@end

// Target for the empty-state button. The button's action lives inside the
// collection view's configuration, so it must not retain the overlay; the
// overlay clears `owner` in -dealloc.
@interface XeniaLauncherEmptyStateActionProxy : NSObject
@property(nonatomic, assign) XeniaIOSLauncherOverlayView* owner;
- (void)importGames;
- (void)openDashboard;
@end

@interface XeniaIOSLauncherOverlayView () <UICollectionViewDataSource,
                                           UICollectionViewDataSourcePrefetching,
                                           UICollectionViewDelegateFlowLayout,
                                           UIEditMenuInteractionDelegate,
                                           UIGestureRecognizerDelegate,
                                           UISearchResultsUpdating,
                                           UITextFieldDelegate>
@property(nonatomic, strong) NSArray<XeniaIOSLauncherGameSnapshot*>* games;
@property(nonatomic, assign) BOOL jitAcquired;
@property(nonatomic, assign) BOOL memoryEntitlementEnabled;
- (void)importTapped:(UIButton*)sender;
- (void)dashboardTapped:(UIButton*)sender;
@end

@implementation XeniaLauncherEmptyStateActionProxy
- (void)importGames {
  if (_owner.actionsEnabled) {
    [_owner importTapped:nil];
  }
}
- (void)openDashboard {
  if (_owner.actionsEnabled) {
    [_owner dashboardTapped:nil];
  }
}
@end

namespace {
// Minimum touch target for the plain icon buttons.
constexpr CGFloat kMinTapTarget = 44.0;

// The grid and the game's rows slide by transform while the page opens in place, and a frame is
// undefined under a transform: size and centre instead, keeping a scroll view's offset.
void XEPlaceSlidingView(UIView* view, CGRect frame) {
  if (!view) {
    return;
  }
  const CGRect bounds = view.bounds;
  view.bounds = CGRectMake(bounds.origin.x, bounds.origin.y, frame.size.width, frame.size.height);
  view.center = CGPointMake(CGRectGetMidX(frame), CGRectGetMidY(frame));
}
// Side margin of the library: the title, the notices and the tiles' edges all line up on it.
CGFloat XELibraryMargin() {
  // A Mac's Library runs its banner and grid edge to edge with 32-pt side margins.
  return xe_host_is_mac() ? 32.0 : 16.0;
}
// The search field in the header beside the actions (landscape): the width it likes, the least it
// is squeezed to.
constexpr CGFloat kSearchPreferredWidth = 210.0;
constexpr CGFloat kSearchMinWidth = 120.0;
// A Mac's banner over the grid, and the slim bar it becomes once scrolled away.
constexpr CGFloat kMacHeroHeight = 300.0;
constexpr CGFloat kMacMiniBarHeight = 56.0;
// A Mac's game panel beside the grid, and where its open state and tab are kept.
constexpr CGFloat kMacInspectorWidth = 340.0;
NSString* const kMacInspectorShownDefaultsKey = @"XeniaLibraryInspectorShown";
NSString* const kMacInspectorTabDefaultsKey = @"XeniaLibraryInspectorTab";
// Height over width of a tile's art: a box cover (300 x 219).
constexpr CGFloat kCoverAspect = 300.0 / 219.0;
// Space above the notices and between the Library row and the first games.
constexpr CGFloat kLibraryHeaderTop = 12.0;
constexpr CGFloat kLibraryHeaderGap = 12.0;

// What a Dashboard tile's art is drawn with.
struct DashboardTileLook {
  // The gradient's colours as 0xRRGGBB, light at the top left to deep at the bottom right.
  uint32_t top;
  uint32_t bottom;
  NSString* symbol;
};

// The look of the dashboard a build has, so the versions tell apart at a glance: the blades of
// 2005 in the orange of their Xbox Live blade, the New Xbox Experience of 2008 (from 2.0.7357) in
// its lime, the Kinect dashboard of 2010 (from 2.0.12611) in Kinect's purple, and the tiles of
// 2011 on (from 2.0.14699) in Xbox green, which is also the tile before there is a dashboard.
DashboardTileLook xe_dashboard_tile_look(XeniaIOSDashboardTile* tile) {
  const uint32_t build = tile.build;
  if (tile && !build) {
    // A version that can't be read: no era's colour.
    return {0x8a939c, 0x3c434b, @"square.grid.2x2.fill"};
  }
  if (!tile || build >= 14699) {
    return {0x3fbf5a, 0x0f5f2a, @"square.grid.2x2.fill"};
  }
  if (build >= 12611) {
    return {0xa45cd6, 0x4b1f7a, @"figure.wave"};
  }
  if (build >= 7357) {
    return {0x8fc024, 0x4a7a0c, @"rectangle.stack.fill"};
  }
  return {0xf2952e, 0xb04a08, @"rectangle.split.3x1.fill"};
}

UIColor* xe_dashboard_tile_color(uint32_t rgb) {
  return [UIColor colorWithRed:((rgb >> 16) & 0xff) / 255.0
                         green:((rgb >> 8) & 0xff) / 255.0
                          blue:(rgb & 0xff) / 255.0
                         alpha:1.0];
}

// A Dashboard tile's art, at a cover's size: its dashboard's colour with a soft highlight behind
// a symbol, and its version along the bottom. Nil is the tile before there is a dashboard, with no
// version. Drawn once for each.
UIImage* xe_dashboard_tile_art(XeniaIOSDashboardTile* tile) {
  static NSMutableDictionary<NSString*, UIImage*>* cache = nil;
  if (!cache) {
    cache = [[NSMutableDictionary alloc] init];
  }
  NSString* key =
      tile ? [NSString stringWithFormat:@"%u/%@", tile.build, tile.version ?: @""] : @"";
  if (UIImage* cached = cache[key]) {
    return cached;
  }
  const DashboardTileLook look = xe_dashboard_tile_look(tile);
  NSString* label = tile.version;
  if (tile && !label) {
    label = NSLocalizedString(@"Unknown Version",
                              @"launcher overlay view: on a Dashboard tile's art, a system "
                              @"software version that can't be read");
  }
  const CGSize size = CGSizeMake(219.0, 300.0);
  UIGraphicsImageRendererFormat* format = [UIGraphicsImageRendererFormat preferredFormat];
  format.scale = 2.0;
  format.opaque = YES;
  UIGraphicsImageRenderer* renderer =
      [[[UIGraphicsImageRenderer alloc] initWithSize:size format:format] autorelease];
  UIImageSymbolConfiguration* symbol_configuration =
      [UIImageSymbolConfiguration configurationWithPointSize:52.0 weight:UIImageSymbolWeightMedium];
  // A symbol this iOS doesn't have falls back to the tiles.
  UIImage* glyph = [UIImage systemImageNamed:look.symbol withConfiguration:symbol_configuration]
                       ?: [UIImage systemImageNamed:@"square.grid.2x2.fill"
                                  withConfiguration:symbol_configuration];
  UIImage* symbol = [glyph imageWithTintColor:UIColor.whiteColor
                                renderingMode:UIImageRenderingModeAlwaysOriginal];
  UIImage* art = [renderer imageWithActions:^(UIGraphicsImageRendererContext* context) {
    CGContextRef cg = context.CGContext;
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    // 160°: from the top left to the bottom right, light to deep.
    CGGradientRef colour =
        CGGradientCreateWithColors(space,
                                   (CFArrayRef) @[
                                     (id)xe_dashboard_tile_color(look.top).CGColor,
                                     (id)xe_dashboard_tile_color(look.bottom).CGColor
                                   ],
                                   nullptr);
    CGContextDrawLinearGradient(
        cg, colour, CGPointMake(size.width * 0.33, 0.0),
        CGPointMake(size.width * 0.67, size.height),
        kCGGradientDrawsBeforeStartLocation | kCGGradientDrawsAfterEndLocation);
    CGGradientRelease(colour);
    // The highlight, an ellipse above the middle.
    CGGradientRef glow = CGGradientCreateWithColors(
        space,
        (CFArrayRef) @[
          (id)[UIColor colorWithWhite:1.0 alpha:0.18].CGColor,
          (id)[UIColor colorWithWhite:1.0 alpha:0.0].CGColor
        ],
        nullptr);
    CGContextSaveGState(cg);
    CGContextTranslateCTM(cg, size.width * 0.5, size.height * 0.35);
    CGContextScaleCTM(cg, 1.0, (size.height * 0.6) / (size.width * 0.8));
    CGContextDrawRadialGradient(cg, glow, CGPointZero, 0.0, CGPointZero, size.width * 0.8 * 0.7,
                                0);
    CGContextRestoreGState(cg);
    CGGradientRelease(glow);
    if (label) {
      // A shade under the version, which keeps it readable on the lighter colours.
      CGGradientRef shade =
          CGGradientCreateWithColors(space,
                                     (CFArrayRef) @[
                                       (id)[UIColor colorWithWhite:0.0 alpha:0.0].CGColor,
                                       (id)[UIColor colorWithWhite:0.0 alpha:0.34].CGColor
                                     ],
                                     nullptr);
      CGContextDrawLinearGradient(cg, shade, CGPointMake(0.0, size.height * 0.64),
                                  CGPointMake(0.0, size.height), 0);
      CGGradientRelease(shade);
    }
    CGColorSpaceRelease(space);
    const CGSize symbol_size = symbol.size;
    [symbol drawInRect:CGRectMake((size.width - symbol_size.width) * 0.5,
                                  (size.height - symbol_size.height) * 0.5, symbol_size.width,
                                  symbol_size.height)];
    if (label) {
      // As large as the width takes: a tile is about half this size on an iPhone.
      const CGFloat fitting_width = size.width - 28.0;
      NSDictionary* attributes = nil;
      CGSize label_size = CGSizeZero;
      for (CGFloat point_size = 25.0; point_size >= 12.0; point_size -= 1.0) {
        attributes = @{
          NSFontAttributeName : [UIFont monospacedDigitSystemFontOfSize:point_size
                                                                 weight:UIFontWeightBold],
          NSForegroundColorAttributeName : UIColor.whiteColor,
        };
        label_size = [label sizeWithAttributes:attributes];
        if (label_size.width <= fitting_width) {
          break;
        }
      }
      [label drawAtPoint:CGPointMake((size.width - label_size.width) * 0.5,
                                     size.height - 22.0 - label_size.height)
          withAttributes:attributes];
    }
  }];
  cache[key] = art;
  return art;
}

// A cover for a game with no art and no icon: its name, set large on the surface
// colours, so the grid never shows a row of identical boxes.
UIImage* xe_title_cover_art(NSString* title, UITraitCollection* traits) {
  const CGSize size = CGSizeMake(219.0, 300.0);
  UIGraphicsImageRendererFormat* format = [UIGraphicsImageRendererFormat preferredFormat];
  format.scale = 2.0;
  format.opaque = YES;
  UIGraphicsImageRenderer* renderer =
      [[[UIGraphicsImageRenderer alloc] initWithSize:size format:format] autorelease];
  UIColor* top = [[XeniaTheme bgSurface2] resolvedColorWithTraitCollection:traits];
  UIColor* bottom = [[XeniaTheme bgSurface] resolvedColorWithTraitCollection:traits];
  UIColor* ink = [[XeniaTheme textPrimary] resolvedColorWithTraitCollection:traits];
  NSMutableParagraphStyle* paragraph = [[[NSMutableParagraphStyle alloc] init] autorelease];
  paragraph.lineHeightMultiple = 0.92;
  paragraph.lineBreakMode = NSLineBreakByWordWrapping;
  NSDictionary* attributes = @{
    NSFontAttributeName : [UIFont systemFontOfSize:30.0 weight:UIFontWeightHeavy],
    NSForegroundColorAttributeName : [ink colorWithAlphaComponent:0.88],
    NSParagraphStyleAttributeName : paragraph,
    NSKernAttributeName : @(-0.6),
  };
  return [renderer imageWithActions:^(UIGraphicsImageRendererContext* context) {
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGGradientRef gradient = CGGradientCreateWithColors(
        space, (CFArrayRef) @[ (id)top.CGColor, (id)bottom.CGColor ], nullptr);
    CGContextDrawLinearGradient(context.CGContext, gradient, CGPointZero,
                                CGPointMake(0.0, size.height), 0);
    CGGradientRelease(gradient);
    CGColorSpaceRelease(space);
    const CGRect text_rect = CGRectMake(18.0, 22.0, size.width - 36.0, size.height - 44.0);
    [title ?: @"" drawWithRect:text_rect
                       options:NSStringDrawingUsesLineFragmentOrigin |
                               NSStringDrawingTruncatesLastVisibleLine
                    attributes:attributes
                       context:nil];
  }];
}

// A cover-sized placeholder for a game without cover art: the surface
// colours in a soft gradient, with the game's own icon (or a controller
// symbol) at a modest size in the middle, never stretched to fill the tile.
UIImage* xe_placeholder_cover_art(UIImage* icon, UITraitCollection* traits) {
  const CGSize size = CGSizeMake(219.0, 300.0);
  UIGraphicsImageRendererFormat* format = [UIGraphicsImageRendererFormat preferredFormat];
  format.scale = 2.0;
  format.opaque = YES;
  UIGraphicsImageRenderer* renderer =
      [[[UIGraphicsImageRenderer alloc] initWithSize:size format:format] autorelease];
  UIColor* top = [[XeniaTheme bgSurface2] resolvedColorWithTraitCollection:traits];
  UIColor* bottom = [[XeniaTheme bgSurface] resolvedColorWithTraitCollection:traits];
  UIImage* symbol = nil;
  if (!icon) {
    symbol = [[UIImage systemImageNamed:@"gamecontroller.fill"
                      withConfiguration:[UIImageSymbolConfiguration
                                            configurationWithPointSize:44.0
                                                                weight:UIImageSymbolWeightMedium]]
        imageWithTintColor:[[XeniaTheme textMuted] resolvedColorWithTraitCollection:traits]
             renderingMode:UIImageRenderingModeAlwaysOriginal];
  }
  return [renderer imageWithActions:^(UIGraphicsImageRendererContext* context) {
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGGradientRef gradient = CGGradientCreateWithColors(
        space, (CFArrayRef) @[ (id)top.CGColor, (id)bottom.CGColor ], nullptr);
    CGContextDrawLinearGradient(context.CGContext, gradient, CGPointZero,
                                CGPointMake(0.0, size.height), 0);
    CGGradientRelease(gradient);
    CGColorSpaceRelease(space);
    if (icon) {
      const CGFloat side = 88.0;
      const CGRect rect = CGRectMake((size.width - side) * 0.5, (size.height - side) * 0.45, side,
                                     side);
      [[UIBezierPath bezierPathWithRoundedRect:rect cornerRadius:side * 0.22] addClip];
      [icon drawInRect:rect];
    } else {
      const CGSize symbol_size = symbol.size;
      [symbol drawInRect:CGRectMake((size.width - symbol_size.width) * 0.5,
                                    (size.height - symbol_size.height) * 0.45, symbol_size.width,
                                    symbol_size.height)];
    }
  }];
}

bool xe_uses_accessibility_text(UITraitCollection* traits) {
  return UIContentSizeCategoryIsAccessibilityCategory(traits.preferredContentSizeCategory);
}

// A notice above the library: a status symbol, a short title with one line of
// detail under it, and an optional action on the trailing edge. Every notice
// uses this, so they line up and read the same.
UIView* xe_new_notice_card(UIImageView* icon, UILabel* title, UILabel* detail, UIButton* action) {
  // One row of the notices group (xe_new_notice_group), which draws the background.
  UIView* card = [[UIView alloc] init];
  card.translatesAutoresizingMaskIntoConstraints = NO;

  // |icon| is a tinted symbol, sized like a Settings badge.
  icon.translatesAutoresizingMaskIntoConstraints = NO;
  icon.contentMode = UIViewContentModeCenter;
  icon.isAccessibilityElement = NO;

  // One slim line: the title, then the detail beside it, a little dimmer.
  title.textColor = [XeniaTheme textPrimary];
  xe_apply_label_font(title, UIFontTextStyleSubheadline, 15.0, UIFontWeightSemibold);
  // Never truncated: beside the detail it fits one line by construction (xe_fit_notice_card);
  // otherwise it wraps.
  title.numberOfLines = 0;
  title.accessibilityTraits = UIAccessibilityTraitHeader;
  [title setContentCompressionResistancePriority:UILayoutPriorityRequired
                                         forAxis:UILayoutConstraintAxisHorizontal];
  [title setContentHuggingPriority:UILayoutPriorityRequired
                           forAxis:UILayoutConstraintAxisHorizontal];
  // Not textSecondary: this row sits on the library's coloured backdrop, where that grey fades.
  detail.textColor = [[XeniaTheme textPrimary] colorWithAlphaComponent:0.85];
  xe_apply_label_font(detail, UIFontTextStyleSubheadline, 15.0, UIFontWeightRegular);
  // The detail wraps onto as many lines as it needs, never truncates.
  detail.numberOfLines = 0;
  detail.lineBreakMode = NSLineBreakByWordWrapping;
  [detail setContentCompressionResistancePriority:UILayoutPriorityDefaultLow
                                          forAxis:UILayoutConstraintAxisHorizontal];

  UIStackView* text = [[[UIStackView alloc] initWithArrangedSubviews:@[ title, detail ]] autorelease];
  text.axis = UILayoutConstraintAxisHorizontal;
  text.alignment = UIStackViewAlignmentFirstBaseline;
  text.spacing = 6.0;

  NSMutableArray* items = [NSMutableArray arrayWithObjects:icon, text, nil];
  if (action) {
    [action setContentHuggingPriority:UILayoutPriorityRequired
                              forAxis:UILayoutConstraintAxisHorizontal];
    [action setContentCompressionResistancePriority:UILayoutPriorityRequired
                                            forAxis:UILayoutConstraintAxisHorizontal];
    [items addObject:action];
  }
  UIStackView* row = [[[UIStackView alloc] initWithArrangedSubviews:items] autorelease];
  row.translatesAutoresizingMaskIntoConstraints = NO;
  row.axis = UILayoutConstraintAxisHorizontal;
  row.alignment = UIStackViewAlignmentCenter;
  row.spacing = 10.0;
  [card addSubview:row];
  [NSLayoutConstraint activateConstraints:@[
    [icon.widthAnchor constraintEqualToConstant:22.0],
    [icon.heightAnchor constraintEqualToConstant:22.0],
    [row.leadingAnchor constraintEqualToAnchor:card.leadingAnchor constant:14.0],
    [row.trailingAnchor constraintEqualToAnchor:card.trailingAnchor constant:-7.0],
    [row.topAnchor constraintEqualToAnchor:card.topAnchor constant:7.0],
    [row.bottomAnchor constraintEqualToAnchor:card.bottomAnchor constant:-7.0],
    [card.heightAnchor constraintGreaterThanOrEqualToConstant:44.0],
  ]];
  return card;
}

// A notice's close button stays at the row's end when its action moves under the text.
constexpr NSInteger kNoticeDismissTag = 0x2E7;

// At accessibility text sizes the action moves under the detail, so the text keeps the full
// width instead of wrapping one word per line beside the button.
void xe_set_notice_card_stacked(UIView* card, bool stacked) {
  UIStackView* row = (UIStackView*)card.subviews.firstObject;
  if (![row isKindOfClass:[UIStackView class]] || row.arrangedSubviews.count < 2) {
    return;
  }
  UIStackView* text = (UIStackView*)row.arrangedSubviews[1];
  UIView* action = nil;
  for (UIView* view in [row.arrangedSubviews arrayByAddingObjectsFromArray:text.arrangedSubviews]) {
    if ([view isKindOfClass:[UIButton class]] && view.tag != kNoticeDismissTag) {
      action = view;
    }
  }
  row.alignment = stacked ? UIStackViewAlignmentTop : UIStackViewAlignmentCenter;
  text.axis = stacked ? UILayoutConstraintAxisVertical : UILayoutConstraintAxisHorizontal;
  text.alignment = stacked ? UIStackViewAlignmentLeading : UIStackViewAlignmentFirstBaseline;
  if (!action || (action.superview == text) == stacked) {
    return;
  }
  [action retain];
  [action removeFromSuperview];
  if (stacked) {
    [text addArrangedSubview:action];
    [text setCustomSpacing:8.0 afterView:text.arrangedSubviews[text.arrangedSubviews.count - 2]];
  } else {
    [row insertArrangedSubview:action atIndex:2];
  }
  [action release];
}

// Beside the title when the whole detail fits on the row's one line; under it, wrapping, when it
// doesn't. |width| is the card's width. The title and the action keep their size; only the detail
// gives way. At accessibility sizes xe_set_notice_card_stacked has already stacked everything.
void xe_fit_notice_card(UIView* card, CGFloat width, bool accessibility_text) {
  UIStackView* row = (UIStackView*)card.subviews.firstObject;
  if (![row isKindOfClass:[UIStackView class]] || row.arrangedSubviews.count < 2 || width <= 0.0) {
    return;
  }
  UIStackView* text = (UIStackView*)row.arrangedSubviews[1];
  if (![text isKindOfClass:[UIStackView class]] || text.arrangedSubviews.count < 2) {
    return;
  }
  // What the row uses besides the text: its padding, the icon, an action that stays on the row
  // and the gaps.
  CGFloat row_taken = 14.0 + 7.0;
  CGFloat action_taken = 0.0;
  for (UIView* view in row.arrangedSubviews) {
    if (view != text && !view.hidden) {
      const CGFloat view_width =
          view == row.arrangedSubviews.firstObject
              ? 22.0
              : [view systemLayoutSizeFittingSize:UILayoutFittingCompressedSize].width;
      row_taken += view_width + row.spacing;
      if ([view isKindOfClass:[UIButton class]]) {
        action_taken = view_width + row.spacing;
      }
    }
  }
  // The labels' width is not the same in the two layouts: with the action still on the row they
  // share the text area with it, and only with the action moved under the detail (accessibility
  // sizes) do they get it all. Measure the width the text stack really has, or the card is a line
  // short and clips its last line (seen on the Duo's narrow cover display).
  const CGFloat with_action = MAX(width - row_taken, 1.0);
  const CGFloat without_action = MAX(width - row_taken + action_taken, 1.0);
  BOOL vertical = !accessibility_text;
  if (!accessibility_text) {
    CGFloat one_line = text.spacing * (text.arrangedSubviews.count - 1);
    for (UIView* view in text.arrangedSubviews) {
      if ([view isKindOfClass:[UILabel class]]) {
        UILabel* label = (UILabel*)view;
        one_line +=
            [label.text ?: @"" sizeWithAttributes:@{NSFontAttributeName : label.font}].width;
      }
    }
    vertical = ceil(one_line) > with_action;
  }
  // Set every pass: laid out once before the card had its width, a wrapping label keeps that
  // first (tiny) width through the text-size change that stacked it, and draws one character
  // per line.
  const CGFloat text_width = accessibility_text ? without_action : with_action;
  for (UIView* view in text.arrangedSubviews) {
    if ([view isKindOfClass:[UILabel class]]) {
      ((UILabel*)view).preferredMaxLayoutWidth = text_width;
    }
  }
  if (accessibility_text) {
    return;
  }
  const UILayoutConstraintAxis axis =
      vertical ? UILayoutConstraintAxisVertical : UILayoutConstraintAxisHorizontal;
  if (text.axis != axis) {
    text.axis = axis;
    text.alignment = vertical ? UIStackViewAlignmentLeading : UIStackViewAlignmentFirstBaseline;
  }
}

// The notices in one rounded group, a hairline between rows, like an inset grouped list.
UIStackView* xe_new_notice_group(NSArray<UIView*>* rows, NSArray<UIView*>** separators_out) {
  NSMutableArray<UIView*>* items = [NSMutableArray array];
  NSMutableArray<UIView*>* separators = [NSMutableArray array];
  for (UIView* row in rows) {
    if (items.count) {
      UIView* line = [[[UIView alloc] init] autorelease];
      line.translatesAutoresizingMaskIntoConstraints = NO;
      UIView* hairline = [[[UIView alloc] init] autorelease];
      hairline.translatesAutoresizingMaskIntoConstraints = NO;
      hairline.backgroundColor = [XeniaTheme border];
      [line addSubview:hairline];
      [NSLayoutConstraint activateConstraints:@[
        [line.heightAnchor constraintEqualToConstant:1.0 / UIScreen.mainScreen.scale],
        [hairline.leadingAnchor constraintEqualToAnchor:line.leadingAnchor constant:57.0],
        [hairline.trailingAnchor constraintEqualToAnchor:line.trailingAnchor],
        [hairline.topAnchor constraintEqualToAnchor:line.topAnchor],
        [hairline.bottomAnchor constraintEqualToAnchor:line.bottomAnchor],
      ]];
      [items addObject:line];
      [separators addObject:line];
    }
    [items addObject:row];
  }
  UIStackView* group = [[UIStackView alloc] initWithArrangedSubviews:items];
  group.axis = UILayoutConstraintAxisVertical;
  // A Mac's inline banner: the window's secondary background with push buttons in it.
  group.backgroundColor =
      xe_host_is_mac() ? [UIColor.secondarySystemBackgroundColor colorWithAlphaComponent:0.9]
                       : [[XeniaTheme textPrimary] colorWithAlphaComponent:0.08];
  group.layer.cornerRadius = xe_host_is_mac() ? 10.0 : 22.0;
  group.layer.cornerCurve = kCACornerCurveContinuous;
  group.clipsToBounds = YES;
  if (separators_out) {
    *separators_out = separators;
  }
  return group;
}

// "● Playable": the status's colour in the dot only, the words in the secondary colour.
NSAttributedString* xe_status_text(NSString* text, UIColor* color) {
  UIFont* font = xe_scaled_system_font(UIFontTextStyleCaption1, 12.0, UIFontWeightRegular);
  NSMutableAttributedString* out = [[[NSMutableAttributedString alloc]
      initWithString:@"\u25CF "
          attributes:@{
            NSForegroundColorAttributeName : color,
            NSFontAttributeName : [UIFont systemFontOfSize:font.pointSize * 0.7],
            NSBaselineOffsetAttributeName : @(font.pointSize * 0.1),
          }] autorelease];
  [out appendAttributedString:[[[NSAttributedString alloc]
                                  initWithString:text
                                      attributes:@{
                                        NSForegroundColorAttributeName : [XeniaTheme textSecondary],
                                        NSFontAttributeName : font,
                                      }] autorelease]];
  return out;
}

UIButton* xe_new_notice_action(NSString* title) {
  if (xe_host_is_mac()) {
    return xe_mac_push_button(title, XEMacButtonRoleNormal, nil);
  }
  // The action as plain accent text, like a table row's action: a capsule inside the row's own
  // grey made a second box at the row's edge and took the detail's room. The insets keep a
  // 44-point target and end the text as far from the row's edge as the symbol starts.
  UIButtonConfiguration* config = [UIButtonConfiguration plainButtonConfiguration];
  config.title = title;
  config.baseForegroundColor = [XeniaTheme accent];
  config.contentInsets = NSDirectionalEdgeInsetsMake(12.0, 8.0, 12.0, 7.0);
  config.titleTextAttributesTransformer = ^NSDictionary<NSAttributedStringKey, id>*(
      NSDictionary<NSAttributedStringKey, id>* attributes) {
    NSMutableDictionary* updated = [[attributes mutableCopy] autorelease];
    updated[NSFontAttributeName] =
        xe_scaled_system_font(UIFontTextStyleFootnote, 14.0, UIFontWeightSemibold);
    return updated;
  };
  UIButton* button = xe_make_custom_button(config, nil);
  button.translatesAutoresizingMaskIntoConstraints = NO;
  return button;
}

// Two snapshots show the same game with the same content when every field the
// tile reads matches.
bool xe_snapshot_same_game(XeniaIOSLauncherGameSnapshot* a, XeniaIOSLauncherGameSnapshot* b) {
  return a.titleId == b.titleId && (a.title == b.title || [a.title isEqualToString:b.title]);
}

bool xe_snapshot_same_content(XeniaIOSLauncherGameSnapshot* a, XeniaIOSLauncherGameSnapshot* b) {
  auto same_string = [](NSString* x, NSString* y) {
    return x == y || (x.length == 0 && y.length == 0) || [x isEqualToString:y];
  };
  if (!xe_snapshot_same_game(a, b) || !same_string(a.contentTypeName, b.contentTypeName) ||
      !same_string(a.compatStatus, b.compatStatus) || a.hasCompatInfo != b.hasCompatInfo ||
      !same_string(a.compatPerf, b.compatPerf) || !same_string(a.compatNotes, b.compatNotes) ||
      a.supportsCompatibility != b.supportsCompatibility ||
      a.supportsManageContent != b.supportsManageContent ||
      a.supportsDiscSelection != b.supportsDiscSelection ||
      a.supportsPatches != b.supportsPatches ||
      a.supportsZarConversion != b.supportsZarConversion ||
      a.supportsRemoteArt != b.supportsRemoteArt || a.discCount != b.discCount ||
      a.onNetworkFolder != b.onNetworkFolder) {
    return false;
  }
  return a.iconData == b.iconData || (a.iconData.length == 0 && b.iconData.length == 0) ||
         [a.iconData isEqualToData:b.iconData];
}
}  // namespace

@implementation XeniaIOSLauncherOverlayView {
  // The header: the large "Library" title, then Online, the settings capsule and,
  // with the side layout, search and sort. It floats over the art and the grid.
  XeniaLauncherHeaderView* _headerView;
  UIVisualEffectView* _headerBackdrop;
  UIStackView* _headerActions;
  // The +, settings and profile capsule, stored so the Duo's side band can lend its buttons.
  UIVisualEffectView* _headerCapsule;
  UIStackView* _headerCapsuleStack;
  NSLayoutConstraint* _headerCapsuleHeight;
  // Public Games, which sits after the search field or in the side band.
  UIButton* _publicGamesButton;
  // The Duo's status column: its icon-only header controls stand at the band's foot as separate
  // circles, away from the clock and the island at the top. Empty and hidden elsewhere.
  UIStackView* _sideRail;
  BOOL _railActive;
  UILabel* _libraryLabel;
  UIButton* _settingsButton;
  UIButton* _profileButton;
  UIButton* _openGameButton;
  // The installed dashboards, the one games use first. None: one tile that sets it up.
  NSArray<XeniaIOSDashboardTile*>* _dashboardTiles;
  UIView* _jitWarningCard;
  UIImageView* _jitStatusIcon;
  UILabel* _jitTitleLabel;
  UILabel* _jitStatusLabel;
  UIButton* _jitOpenButton;
  UIView* _memoryWarningCard;
  UIView* _zarSuggestionCard;
  UILabel* _zarSuggestionTitle;
  UILabel* _zarSuggestionDetail;
  UIImageView* _memoryStatusIcon;
  UILabel* _memoryStatusLabel;
  // Above the grid: the notices, then search and sort (search and sort move into
  // the header with the side layout).
  UIStackView* _topInfoStack;
  UIStackView* _noticeGroup;
  NSArray<UIView*>* _noticeSeparators;
  UIStackView* _searchRow;
  UISearchTextField* _searchField;
  UIButton* _sortButton;
  NSLayoutConstraint* _searchWidth;
  NSLayoutConstraint* _searchMinWidth;
  // Upright, the grid, its search row and the notices stay inside the safe area at the sides (the
  // Duo has a status column down the right); the art above them still runs to the edges.
  UIEdgeInsets _gridSideInsets;
  // The same, less the empty part of the Duo's band beside its rail: the columns are counted in
  // _gridSideInsets, but the tiles grow to sit one margin from the rail's buttons.
  UIEdgeInsets _gridTileInsets;
  NSLayoutConstraint* _topInfoLeading;
  NSLayoutConstraint* _topInfoTrailing;
  NSLayoutConstraint* _heroTextTrailing;
  // Continue Playing: the last game played, as full-bleed art with Play.
  UIView* _heroView;
  UIImageView* _heroArt;
  CAGradientLayer* _heroScrim;
  CAGradientLayer* _heroTopScrim;
  UIStackView* _heroText;
  UILabel* _heroCaption;
  UILabel* _heroTitle;
  UILabel* _heroDetail;
  UIButton* _heroPlayButton;
  UIButton* _heroMoreButton;
  NSLayoutConstraint* _heroTextLeading;
  NSLayoutConstraint* _heroTextBottom;
  XeniaIOSLauncherGameSnapshot* _heroGame;
  uint32_t _heroArtTitleId;
  // Only the box art: the art behind is a blur of it, and the cover itself sits on top as a card
  // at its own size (beside the art), rather than stretched across the page.
  BOOL _heroArtIsCover;
  // The card is the game's own icon (no art for it, as offline): square, and drawn at most at
  // twice its pixels.
  BOOL _heroArtIsIcon;
  UIImageView* _heroCover;
  // The game page beside the art: a dimmed blur of the art behind the rows, which the art fades
  // into instead of ending at an edge.
  UIImageView* _ambientArt;
  UIView* _ambientDim;
  // Behind everything: the Library Background, slow colour fields from the shown game's art.
  XeniaLibraryAmbientView* _ambientField;
  // The old game's art and text fading out over the new one; see -crossfadeHeroToGame:.
  UIView* _heroFadeSnapshot;
  // The game page in place of the grid (side layout): the game it is for, its rows, ✕ and ⋯ in
  // the header, and touch layout and settings beside Play.
  XeniaIOSLauncherGameSnapshot* _detailGame;
  // The page is animating closed: upright, its art stays pinned at the top until it has.
  BOOL _detailClosing;
  UIView* _detailRows;
  UIButton* _detailCloseButton;
  UIButton* _detailMoreButton;
  UIButton* _heroTouchButton;
  UIButton* _heroSettingsButton;
  UIButton* _heroCompatButton;
  UIStackView* _heroButtons;  // not retained; _heroText holds it
  // Art on the left and the grid on the right, for windows wider than tall.
  BOOL _sideLayout;
  UIEditMenuInteraction* _tileMenu;
  UIButton* _onlineButton;
  // How far the keyboard covers the bottom of the library.
  CGFloat _keyboardOverlap;
  // The games the grid shows, in order: all of them, sorted, or the search's matches.
  NSArray<XeniaIOSLauncherGameSnapshot*>* _shownGames;
  NSString* _query;
  NSInteger _sortMode;
  UICollectionView* _gamesCollectionView;
  XeniaLauncherEmptyStateActionProxy* _emptyStateProxy;
  NSMutableSet<NSNumber*>* _pendingArtLoads;
  CGFloat _coverPixels;  // The size covers were last asked for, on a Mac.
  CFAbsoluteTime _coverRetryAt;  // When failed cover downloads are next asked for again; 0: never.
  NSMutableSet<NSNumber*>* _pendingIconDecodes;
  // The games' own icons as decoded, by title ID: the hero's art when a game has no other.
  NSMutableDictionary<NSNumber*, UIImage*>* _heroIcons;
  BOOL _gamesLoaded;
  NSInteger _focusedGameIndex;
  BOOL _actionsEnabled;
  BOOL _controllerNavigationEnabled;
  BOOL _libraryFocusActive;
  // A Mac: the window's toolbar carries the title, search and the header's buttons
  // (-installMacToolbarInNavigationItem:), so the header over the art isn't drawn.
  BOOL _macChrome;
  UISearchController* _macSearch;
  UIBarButtonItem* _sortBarItem;
  UIBarButtonItem* _addBarItem;
  UIBarButtonItem* _settingsBarItem;
  UIBarButtonItem* _profileBarItem;
  UIBarButtonItem* _publicGamesBarItem;
  UIBarButtonItem* _friendsBarItem;
  // A Mac's hero follows the game under the pointer, else the selected one, else the last one
  // played (_heroGame): the game it shows now, the tile the pointer is over (-1 for none), and
  // whether the pointer is over the hero itself (it keeps its game while the pointer goes to Play).
  XeniaIOSLauncherGameSnapshot* _shownHeroGame;
  NSInteger _hoverItem;
  BOOL _pointerInHero;
  // Decoded art and its blur by title ID, made off the main thread for the tiles around the
  // pointer, so the hero turns without a pause: @[ image, blurred, @(is_cover) ].
  NSCache<NSNumber*, NSArray*>* _heroArtCache;
  NSMutableSet<NSNumber*>* _heroArtLoading;
  UIButton* _heroMacSettingsButton;
  UIButton* _heroMacPageButton;
  // The banner's ⋯ menu was opened: the banner keeps its game while the pointer is in the menu
  // (outside the banner), so it doesn't turn to another game under the open menu.
  BOOL _heroMenuHold;
  // A Mac's slim bar for the banner's game once the banner scrolls away, and the grid's
  // "All Games" title with the count.
  UIView* _macMiniBar;
  UIImageView* _macMiniCover;
  UILabel* _macMiniTitle;
  UILabel* _macMiniDetail;
  UIStackView* _macShelfHeader;
  UILabel* _macShelfCount;
  CGFloat _macHeroHeight;
  NSString* _macProfileGamertag;
  // A Mac's game panel in place of the banner: whether it's open, its tab, the item (game index,
  // or -2 for the Dashboard) and game its page was made for, and its toolbar button.
  XeniaLibraryInspectorView* _inspector;
  BOOL _inspectorShown;
  NSInteger _inspectorTab;
  NSInteger _inspectorContentIndex;
  // The item the pointer rested on, which the panel shows over the selection until the next
  // selection; -1 for none. _inspectorHoverPending is the one it is resting on now.
  NSInteger _inspectorPreviewItem;
  NSInteger _inspectorHoverPending;
  NSInteger _inspectorContentTab;
  XeniaIOSLauncherGameSnapshot* _inspectorContentGame;
  UIBarButtonItem* _inspectorBarItem;
  // Cover chips by title ID, each read once off the main thread (NSNull for none).
  NSMutableDictionary<NSNumber*, id>* _patchChips;
  NSMutableSet<NSNumber*>* _patchChipsLoading;
  dispatch_queue_t _patchChipsQueue;
}

// A 44 pt glass circle with a white symbol, autoreleased.
- (UIButton*)newGlassCircle:(NSString*)symbol label:(NSString*)label {
  UIButtonConfiguration* config = [UIButtonConfiguration glassButtonConfiguration];
  config.image = [UIImage systemImageNamed:symbol];
  config.baseForegroundColor = UIColor.whiteColor;
  config.cornerStyle = UIButtonConfigurationCornerStyleCapsule;
  UIButton* button = xe_make_custom_button(config, nil);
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
    [button.widthAnchor constraintEqualToConstant:kMinTapTarget],
    [button.heightAnchor constraintEqualToConstant:kMinTapTarget],
  ]];
  return button;
}

// A header icon at a fixed size: bar controls keep their symbol at every text size (the text
// controls around them grow), and 44 pt is the system's least comfortable tap target.
- (UIButtonConfiguration*)headerIconConfiguration:(NSString*)symbol {
  UIButtonConfiguration* config = [UIButtonConfiguration plainButtonConfiguration];
  config.image =
      [UIImage systemImageNamed:symbol
              withConfiguration:[UIImageSymbolConfiguration
                                    configurationWithPointSize:19.0
                                                        weight:UIImageSymbolWeightSemibold]];
  config.baseForegroundColor = [XeniaTheme textPrimary];
  config.contentInsets = NSDirectionalEdgeInsetsZero;
  return config;
}

// The Duo's side band circles: glass with one symbol, the page's primary action (+ opening Add
// Games) filled in the accent at the foot, as the system apps stack their side controls.
- (UIButtonConfiguration*)railButtonConfiguration:(NSString*)symbol filled:(BOOL)filled {
  UIButtonConfiguration* config = filled ? [UIButtonConfiguration filledButtonConfiguration]
                                         : [UIButtonConfiguration glassButtonConfiguration];
  config.image =
      [UIImage systemImageNamed:symbol
              withConfiguration:[UIImageSymbolConfiguration
                                    configurationWithPointSize:filled ? 21.0 : 19.0
                                                        weight:UIImageSymbolWeightSemibold]];
  config.cornerStyle = UIButtonConfigurationCornerStyleCapsule;
  config.contentInsets = NSDirectionalEdgeInsetsZero;
  config.baseBackgroundColor = filled ? [XeniaTheme accent] : nil;
  config.baseForegroundColor = filled ? [XeniaTheme accentFg] : [XeniaTheme textPrimary];
  return config;
}

- (UIButton*)newHeaderIconButton:(NSString*)symbol action:(SEL)action {
  UIButton* button = [xe_make_custom_button([self headerIconConfiguration:symbol], nil) retain];
  button.translatesAutoresizingMaskIntoConstraints = NO;
  if (action) {
    [button addTarget:self action:action forControlEvents:UIControlEventTouchUpInside];
  }
  [NSLayoutConstraint activateConstraints:@[
    [button.widthAnchor constraintEqualToConstant:44.0],
    [button.heightAnchor constraintEqualToConstant:44.0],
  ]];
  return button;
}

- (instancetype)initWithFrame:(CGRect)frame {
  if (!(self = [super initWithFrame:frame])) {
    return nil;
  }
  _focusedGameIndex = -1;
  _jitAcquired = NO;
  _memoryEntitlementEnabled = YES;
  _actionsEnabled = YES;
  _controllerNavigationEnabled = NO;
  _libraryFocusActive = NO;
  _shownGames = [@[] retain];
  _query = [@"" copy];
  _sortMode = [[NSUserDefaults standardUserDefaults] integerForKey:kLibrarySortDefaultsKey];
  _macChrome = xe_host_is_mac();
  _hoverItem = -1;

  self.backgroundColor = [XeniaTheme bgPrimary];
  self.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
  const CGFloat hPad = XELibraryMargin();

  // ── Continue Playing ───────────────────────────────────────────────────
  // Laid out by hand in -layoutSubviews: across the top of the page, scrolling
  // with the grid, or down the left side with the side layout.

  _heroView = [[UIView alloc] init];
  _heroView.clipsToBounds = YES;
  _heroView.hidden = YES;
  _heroView.backgroundColor = [XeniaTheme bgPrimary];
  _heroArt = [[UIImageView alloc] init];
  _heroArt.contentMode = UIViewContentModeScaleToFill;  // cropped by layoutHeroArt
  _heroArt.clipsToBounds = YES;
  _heroArt.isAccessibilityElement = NO;
  [_heroView addSubview:_heroArt];
  // A dim band under the header, and the fade into the page behind the text.
  _heroTopScrim = [[CAGradientLayer layer] retain];
  _heroTopScrim.colors =
      @[ (id)[UIColor colorWithWhite:0.0 alpha:0.4].CGColor, (id)[UIColor clearColor].CGColor ];
  [_heroView.layer addSublayer:_heroTopScrim];
  _heroScrim = [[CAGradientLayer layer] retain];
  [_heroView.layer addSublayer:_heroScrim];
  _heroCover = [[UIImageView alloc] init];
  _heroCover.contentMode = UIViewContentModeScaleAspectFill;
  _heroCover.clipsToBounds = YES;
  _heroCover.layer.cornerRadius = 10.0;
  _heroCover.layer.cornerCurve = kCACornerCurveContinuous;
  _heroCover.layer.borderWidth = 0.5;
  _heroCover.layer.borderColor = [UIColor colorWithWhite:1.0 alpha:0.18].CGColor;
  _heroCover.isAccessibilityElement = NO;
  _heroCover.hidden = YES;
  [_heroView addSubview:_heroCover];

  _ambientArt = [[UIImageView alloc] init];
  _ambientArt.contentMode = UIViewContentModeScaleAspectFill;
  _ambientArt.clipsToBounds = YES;
  _ambientArt.isAccessibilityElement = NO;
  _ambientArt.alpha = 0.0;
  _ambientDim = [[UIView alloc] init];
  _ambientDim.backgroundColor = [[XeniaTheme bgPrimary] colorWithAlphaComponent:0.55];
  [_ambientArt addSubview:_ambientDim];
  [self insertSubview:_ambientArt atIndex:0];
  _ambientField = [[XeniaLibraryAmbientView alloc] initWithFrame:self.bounds];
  _ambientField.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
  [self insertSubview:_ambientField atIndex:0];

  _heroCaption = [[UILabel alloc] init];
  _heroCaption.text =
      NSLocalizedString(@"Continue Playing", @"launcher overlay view: label above the last game");
  _heroCaption.textColor = [UIColor colorWithWhite:1.0 alpha:0.75];
  if (_macChrome) {
    _heroCaption.attributedText = [[[NSAttributedString alloc]
        initWithString:[_heroCaption.text
                           uppercaseStringWithLocale:[NSLocale currentLocale]]
            attributes:@{NSKernAttributeName : @0.7}] autorelease];
    _heroCaption.textColor = [UIColor colorWithRed:0.62 green:0.86 blue:0.75 alpha:1.0];
  }
  xe_apply_label_font(_heroCaption, UIFontTextStyleFootnote, 13.0, UIFontWeightSemibold);
  _heroTitle = [[UILabel alloc] init];
  _heroTitle.textColor = UIColor.whiteColor;
  _heroTitle.numberOfLines = 2;
  _heroTitle.adjustsFontSizeToFitWidth = YES;
  _heroTitle.minimumScaleFactor = 0.7;
  _heroTitle.accessibilityTraits = UIAccessibilityTraitHeader;
  _heroDetail = [[UILabel alloc] init];
  _heroDetail.textColor = [UIColor colorWithWhite:1.0 alpha:0.7];
  _heroDetail.numberOfLines = 0;
  xe_apply_label_font(_heroDetail, UIFontTextStyleSubheadline, 15.0, UIFontWeightRegular);

  // White on the art in either appearance: the one primary button on the page.
  UIButtonConfiguration* playCfg = [UIButtonConfiguration filledButtonConfiguration];
  playCfg.title = NSLocalizedString(@"Play", @"launcher overlay view: Continue Playing button");
  playCfg.image = [UIImage
      systemImageNamed:@"play.fill"
      withConfiguration:[UIImageSymbolConfiguration configurationWithTextStyle:UIFontTextStyleBody
                                                                         scale:
                                                                             UIImageSymbolScaleSmall]];
  playCfg.imagePadding = 6.0;
  playCfg.baseBackgroundColor = UIColor.whiteColor;
  playCfg.baseForegroundColor = UIColor.blackColor;
  playCfg.cornerStyle = UIButtonConfigurationCornerStyleCapsule;
  playCfg.contentInsets = NSDirectionalEdgeInsetsMake(0.0, 26.0, 0.0, 26.0);
  playCfg.titleLineBreakMode = NSLineBreakByClipping;
  playCfg.titleTextAttributesTransformer = ^NSDictionary<NSAttributedStringKey, id>*(
      NSDictionary<NSAttributedStringKey, id>* attributes) {
    NSMutableDictionary* updated = [[attributes mutableCopy] autorelease];
    updated[NSFontAttributeName] =
        xe_scaled_system_font(UIFontTextStyleHeadline, 16.0, UIFontWeightSemibold);
    return updated;
  };
  _heroPlayButton = [xe_make_custom_button(playCfg, nil) retain];
  _heroPlayButton.translatesAutoresizingMaskIntoConstraints = NO;
  [_heroPlayButton setContentCompressionResistancePriority:UILayoutPriorityRequired
                                                   forAxis:UILayoutConstraintAxisHorizontal];
  [_heroPlayButton addTarget:self
                      action:@selector(heroPlayTapped:)
            forControlEvents:UIControlEventTouchUpInside];

  UIButtonConfiguration* moreCfg = [UIButtonConfiguration glassButtonConfiguration];
  moreCfg.image = [UIImage systemImageNamed:@"ellipsis"];
  moreCfg.baseForegroundColor = UIColor.whiteColor;
  moreCfg.cornerStyle = UIButtonConfigurationCornerStyleCapsule;
  _heroMoreButton = [xe_make_custom_button(moreCfg, nil) retain];
  _heroMoreButton.translatesAutoresizingMaskIntoConstraints = NO;
  [_heroMoreButton addTarget:self
                      action:@selector(heroMoreTapped:)
            forControlEvents:UIControlEventTouchUpInside];
  _heroMoreButton.accessibilityLabel =
      NSLocalizedString(@"More", @"launcher overlay view: Continue Playing actions button");

  _heroTouchButton = [[self newGlassCircle:@"hand.raised"
                                     label:NSLocalizedString(@"Touch Layout",
                                                             @"game page: button")] retain];
  [_heroTouchButton addTarget:self
                       action:@selector(heroTouchLayoutTapped:)
             forControlEvents:UIControlEventTouchUpInside];
  _heroTouchButton.hidden = YES;
  _heroSettingsButton = [[self newGlassCircle:@"slider.horizontal.3"
                                        label:NSLocalizedString(@"Game Settings",
                                                                @"game page: button")] retain];
  [_heroSettingsButton addTarget:self
                          action:@selector(heroGameSettingsTapped:)
                forControlEvents:UIControlEventTouchUpInside];
  _heroSettingsButton.hidden = YES;
  _heroCompatButton = [xe_new_compat_capsule() retain];
  _heroCompatButton.hidden = YES;

  if (_macChrome) {
    // A Mac's push buttons, drawn dark as the art under them is: Play in the accent colour,
    // Game Settings… and a ⋯ pull-down with the game's menu, as on the game's page.
    [_heroPlayButton release];
    _heroPlayButton = [[UIButton buttonWithType:UIButtonTypeSystem] retain];
    UIButtonConfiguration* mac_play = [UIButtonConfiguration borderedProminentButtonConfiguration];
    mac_play.title = playCfg.title;
    mac_play.image = [UIImage systemImageNamed:@"play.fill"];
    mac_play.imagePadding = 6.0;
    mac_play.preferredSymbolConfigurationForImage =
        [UIImageSymbolConfiguration configurationWithScale:UIImageSymbolScaleSmall];
    _heroPlayButton.configuration = mac_play;
    _heroPlayButton.translatesAutoresizingMaskIntoConstraints = NO;
    [_heroPlayButton addTarget:self
                        action:@selector(heroPlayTapped:)
              forControlEvents:UIControlEventTouchUpInside];
    _heroMacSettingsButton = [xe_mac_push_button(
        NSLocalizedString(@"Game Settings…", @"game page: button (Mac)"), XEMacButtonRoleNormal,
        nil) retain];
    [_heroMacSettingsButton addTarget:self
                               action:@selector(heroGameSettingsTapped:)
                     forControlEvents:UIControlEventTouchUpInside];
    // Game Page as a button of its own, as the game's ⋯ is on iPhone and iPad.
    _heroMacPageButton = [xe_mac_push_button(
        NSLocalizedString(@"Game Page", @"Library tile menu"), XEMacButtonRoleNormal, nil) retain];
    [_heroMacPageButton addTarget:self
                           action:@selector(heroMoreTapped:)
                 forControlEvents:UIControlEventTouchUpInside];
    // The ⋯ menu has the rest of the game's menu (Show in Finder, Remove…): Play and Game Page
    // are the buttons beside it.
    __unsafe_unretained XeniaIOSLauncherOverlayView* unsafe_self = self;
    UIMenu* more = [UIMenu menuWithChildren:@[ [UIDeferredMenuElement
        elementWithUncachedProvider:^(void (^completion)(NSArray<UIMenuElement*>*)) {
          const NSUInteger index = [unsafe_self heroGameIndex];
          UIMenu* menu = index != NSNotFound && unsafe_self->_gameMenuProvider
                             ? unsafe_self->_gameMenuProvider(index)
                             : nil;
          unsafe_self->_heroMenuHold = YES;
          completion(XEWithoutBannerActions(menu.children ?: @[]));
        }] ]];
    [_heroMoreButton release];
    // A bordered button with the ⋯ symbol and no pop-up chevron (an image-only pull-down drew
    // as an empty pill with a chevron).
    UIButtonConfiguration* more_cfg = [UIButtonConfiguration borderedButtonConfiguration];
    more_cfg.image = [UIImage systemImageNamed:@"ellipsis"];
    more_cfg.indicator = UIButtonConfigurationIndicatorNone;
    _heroMoreButton = [[UIButton buttonWithType:UIButtonTypeSystem] retain];
    _heroMoreButton.configuration = more_cfg;
    _heroMoreButton.menu = more;
    _heroMoreButton.showsMenuAsPrimaryAction = YES;
    _heroMoreButton.translatesAutoresizingMaskIntoConstraints = NO;
    _heroMoreButton.accessibilityLabel =
        NSLocalizedString(@"More", @"launcher overlay view: Continue Playing actions button");
    _heroMoreButton.toolTip = _heroMoreButton.accessibilityLabel;
  }
  UIStackView* heroButtons = [[[UIStackView alloc]
      initWithArrangedSubviews:_macChrome ? @[ _heroPlayButton, _heroMacPageButton,
                                               _heroMacSettingsButton, _heroMoreButton ]
                                          : @[ _heroPlayButton, _heroMoreButton, _heroTouchButton,
                                               _heroSettingsButton ]] autorelease];
  heroButtons.spacing = _macChrome ? kXEMacButtonSpacing : 10.0;
  heroButtons.alignment = UIStackViewAlignmentCenter;
  _heroButtons = heroButtons;
  _heroText = [[UIStackView alloc]
      initWithArrangedSubviews:@[ _heroCaption, _heroTitle, _heroDetail, heroButtons ]];
  _heroText.axis = UILayoutConstraintAxisVertical;
  _heroText.alignment = UIStackViewAlignmentLeading;
  _heroText.spacing = 2.0;
  [_heroText setCustomSpacing:14.0 afterView:_heroDetail];
  _heroText.translatesAutoresizingMaskIntoConstraints = NO;
  [_heroView addSubview:_heroText];
  _heroTextLeading = [[_heroText.leadingAnchor constraintEqualToAnchor:_heroView.leadingAnchor
                                                              constant:hPad] retain];
  _heroTextBottom = [[_heroText.bottomAnchor constraintEqualToAnchor:_heroView.bottomAnchor
                                                            constant:-20.0] retain];
  _heroTextTrailing =
      [[_heroText.trailingAnchor constraintLessThanOrEqualToAnchor:_heroView.trailingAnchor
                                                          constant:-hPad] retain];
  [NSLayoutConstraint activateConstraints:@[
    _heroTextLeading,
    _heroTextBottom,
    _heroTextTrailing,
  ]];
  if (_macChrome) {
    // The art is dark under the hero's text and buttons in either appearance.
    _heroText.overrideUserInterfaceStyle = UIUserInterfaceStyleDark;
  } else {
    [NSLayoutConstraint activateConstraints:@[
      [_heroPlayButton.heightAnchor constraintGreaterThanOrEqualToConstant:kMinTapTarget],
      [_heroMoreButton.widthAnchor constraintEqualToConstant:kMinTapTarget],
      [_heroMoreButton.heightAnchor constraintEqualToConstant:kMinTapTarget],
    ]];
  }

  // ── Header: Library (left) · Online and the settings capsule (right) ───

  _headerBackdrop = [[UIVisualEffectView alloc]
      initWithEffect:[UIBlurEffect effectWithStyle:UIBlurEffectStyleSystemChromeMaterial]];
  _headerBackdrop.alpha = 0.0;
  _headerBackdrop.userInteractionEnabled = NO;
  [self addSubview:_headerBackdrop];

  _headerView = [[XeniaLauncherHeaderView alloc] init];
  [self addSubview:_headerView];

  _libraryLabel = [[UILabel alloc] init];
  _libraryLabel.translatesAutoresizingMaskIntoConstraints = NO;
  _libraryLabel.text = NSLocalizedString(@"Library", @"launcher overlay view: label text");
  _libraryLabel.textColor = [XeniaTheme textPrimary];
  _libraryLabel.adjustsFontSizeToFitWidth = YES;
  _libraryLabel.minimumScaleFactor = 0.6;
  _libraryLabel.accessibilityTraits = UIAccessibilityTraitHeader;
  // Readable over bright art.
  _libraryLabel.layer.shadowColor = UIColor.blackColor.CGColor;
  _libraryLabel.layer.shadowOpacity = 0.35f;
  _libraryLabel.layer.shadowRadius = 6.0f;
  _libraryLabel.layer.shadowOffset = CGSizeMake(0.0, 1.0);
  // The title gives way only after the search field has shrunk to its least: it is the page's
  // name, and a clipped "Li..." reads worse than a shorter field.
  [_libraryLabel setContentCompressionResistancePriority:UILayoutPriorityDefaultHigh
                                                 forAxis:UILayoutConstraintAxisHorizontal];
  [_headerView addSubview:_libraryLabel];

  _openGameButton = [self newHeaderIconButton:@"plus" action:@selector(importTapped:)];
  XEApplyAccessibility(
      _openGameButton,
      NSLocalizedString(@"Add Games", @"launcher overlay view: user-visible text"), nil,
      NSLocalizedString(@"Import games, link a folder, or convert the library.",
                        @"launcher overlay view: user-visible text"),
      UIAccessibilityTraitButton);
  _settingsButton = [self newHeaderIconButton:@"gearshape" action:@selector(settingsTapped:)];
  XEApplyAccessibility(
      _settingsButton, NSLocalizedString(@"Settings", @"launcher overlay view: user-visible text"),
      nil,
      NSLocalizedString(@"Opens XeniOS settings.", @"launcher overlay view: user-visible text"),
      UIAccessibilityTraitButton);
  _profileButton = [self newHeaderIconButton:@"person.crop.circle"
                                      action:@selector(profileTapped:)];
  XEApplyAccessibility(
      _profileButton, NSLocalizedString(@"Profile", @"launcher overlay view: user-visible text"),
      nil,
      NSLocalizedString(@"Opens profile management.", @"launcher overlay view: user-visible text"),
      UIAccessibilityTraitButton);

  // +, settings and the profile share one glass capsule. The Duo's side band takes the three
  // buttons out into its own circles (updateSideRail).
  _headerCapsule = [[UIVisualEffectView alloc] initWithEffect:xe_make_chrome_visual_effect(NO)];
  _headerCapsule.translatesAutoresizingMaskIntoConstraints = NO;
  // The glass's own shape: a layer corner radius is lost when the + menu folds back into it.
  _headerCapsule.cornerConfiguration = [UICornerConfiguration capsuleConfiguration];
  _headerCapsuleStack = [[UIStackView alloc]
      initWithArrangedSubviews:@[ _openGameButton, _settingsButton, _profileButton ]];
  _headerCapsuleStack.translatesAutoresizingMaskIntoConstraints = NO;
  _headerCapsuleStack.spacing = 2.0;
  _headerCapsuleStack.alignment = UIStackViewAlignmentCenter;
  [_headerCapsule.contentView addSubview:_headerCapsuleStack];
  _headerCapsuleHeight = [[_headerCapsule.heightAnchor constraintEqualToConstant:44.0] retain];
  [NSLayoutConstraint activateConstraints:@[
    _headerCapsuleHeight,
    [_headerCapsuleStack.leadingAnchor
        constraintEqualToAnchor:_headerCapsule.contentView.leadingAnchor
                       constant:4.0],
    [_headerCapsuleStack.trailingAnchor
        constraintEqualToAnchor:_headerCapsule.contentView.trailingAnchor
                       constant:-4.0],
    [_headerCapsuleStack.centerYAnchor
        constraintEqualToAnchor:_headerCapsule.contentView.centerYAnchor],
  ]];

  // ── Search and sort ────────────────────────────────────────────────────

  _searchField = [[UISearchTextField alloc] init];
  _searchField.translatesAutoresizingMaskIntoConstraints = NO;
  _searchField.delegate = self;
  _searchField.borderStyle = UITextBorderStyleNone;
  _searchField.backgroundColor = [[XeniaTheme textPrimary] colorWithAlphaComponent:0.1];
  _searchField.layer.cornerRadius = 22.0;
  _searchField.layer.cornerCurve = kCACornerCurveContinuous;
  _searchField.clipsToBounds = YES;
  _searchField.textColor = [XeniaTheme textPrimary];
  _searchField.font = xe_scaled_system_font(UIFontTextStyleBody, 17.0, UIFontWeightRegular);
  _searchField.adjustsFontForContentSizeCategory = YES;
  _searchField.returnKeyType = UIReturnKeySearch;
  _searchField.autocorrectionType = UITextAutocorrectionTypeNo;
  _searchField.enablesReturnKeyAutomatically = NO;
  // Sort keeps its one line; the field gives up the width.
  [_searchField setContentCompressionResistancePriority:UILayoutPriorityDefaultLow
                                                forAxis:UILayoutConstraintAxisHorizontal];
  [_searchField setContentHuggingPriority:UILayoutPriorityDefaultLow
                                  forAxis:UILayoutConstraintAxisHorizontal];
  [_searchField addTarget:self
                   action:@selector(searchChanged:)
         forControlEvents:UIControlEventEditingChanged];

  UIButtonConfiguration* sortCfg = [UIButtonConfiguration filledButtonConfiguration];
  sortCfg.baseBackgroundColor = [[XeniaTheme textPrimary] colorWithAlphaComponent:0.1];
  sortCfg.baseForegroundColor = [XeniaTheme textPrimary];
  sortCfg.cornerStyle = UIButtonConfigurationCornerStyleCapsule;
  sortCfg.image = [UIImage
      systemImageNamed:@"chevron.down"
      withConfiguration:[UIImageSymbolConfiguration
                            configurationWithTextStyle:UIFontTextStyleCaption1
                                                 scale:UIImageSymbolScaleMedium]];
  sortCfg.imagePlacement = NSDirectionalRectEdgeTrailing;
  sortCfg.imagePadding = 4.0;
  sortCfg.contentInsets = NSDirectionalEdgeInsetsMake(0.0, 16.0, 0.0, 14.0);
  sortCfg.title = NSLocalizedString(@"Sort", @"launcher overlay view: sort menu button");
  sortCfg.titleLineBreakMode = NSLineBreakByClipping;
  sortCfg.titleTextAttributesTransformer = ^NSDictionary<NSAttributedStringKey, id>*(
      NSDictionary<NSAttributedStringKey, id>* attributes) {
    NSMutableDictionary* updated = [[attributes mutableCopy] autorelease];
    updated[NSFontAttributeName] =
        xe_scaled_system_font(UIFontTextStyleSubheadline, 15.0, UIFontWeightSemibold);
    return updated;
  };
  _sortButton = [xe_make_custom_button(sortCfg, nil) retain];
  _sortButton.translatesAutoresizingMaskIntoConstraints = NO;
  _sortButton.showsMenuAsPrimaryAction = YES;
  [_sortButton setContentHuggingPriority:UILayoutPriorityRequired
                                 forAxis:UILayoutConstraintAxisHorizontal];
  [_sortButton setContentCompressionResistancePriority:UILayoutPriorityRequired
                                               forAxis:UILayoutConstraintAxisHorizontal];
  [self updateSortMenu];

  // Search, the globe (Public Games, with the players online on XeniOS) and sort. The Duo's side
  // band takes the globe into its rail, leaving the field the room the count needs.
  _publicGamesButton = [xe_ios_new_system_link_globe_button() retain];
  _searchRow = [[UIStackView alloc]
      initWithArrangedSubviews:@[ _searchField, _publicGamesButton, _sortButton ]];
  _searchRow.spacing = 10.0;
  _searchRow.alignment = UIStackViewAlignmentFill;
  _searchRow.hidden = YES;  // Until there are games.
  // 210 when there's room; in the header the field is what gives way, down to a stub, before
  // anything else is cut (and Friends drops its word first, updateHeaderActionsFit).
  _searchWidth =
      [[_searchField.widthAnchor constraintEqualToConstant:kSearchPreferredWidth] retain];
  _searchWidth.priority = UILayoutPriorityDefaultHigh - 1;
  _searchMinWidth =
      [[_searchField.widthAnchor constraintGreaterThanOrEqualToConstant:kSearchMinWidth] retain];
  [NSLayoutConstraint activateConstraints:@[
    [_searchField.heightAnchor constraintEqualToConstant:44.0],
    [_sortButton.heightAnchor constraintEqualToConstant:44.0],
  ]];

  // Online, the capsule's height and only as wide as its text.
  UIButton* online = xe_ios_new_system_link_online_button();
  _onlineButton = [online retain];
  [online setContentHuggingPriority:UILayoutPriorityRequired
                            forAxis:UILayoutConstraintAxisHorizontal];
  [online.heightAnchor constraintEqualToConstant:44.0].active = YES;
  _headerActions = [[UIStackView alloc] initWithArrangedSubviews:@[ online, _headerCapsule ]];
  _headerActions.translatesAutoresizingMaskIntoConstraints = NO;
  _headerActions.alignment = UIStackViewAlignmentCenter;
  _headerActions.spacing = 8.0;
  [_headerView addSubview:_headerActions];

  // The game page's ✕, where the header's actions were, and its ⋯, beside Play.
  _detailCloseButton = [[self newGlassCircle:@"xmark"
                                       label:NSLocalizedString(@"Close", @"sheet close button")]
      retain];
  [_detailCloseButton addTarget:self
                         action:@selector(detailCloseTapped:)
               forControlEvents:UIControlEventTouchUpInside];
  _detailCloseButton.alpha = 0.0;
  _detailCloseButton.hidden = YES;
  [_headerView addSubview:_detailCloseButton];
  _detailMoreButton = [[self newGlassCircle:@"ellipsis"
                                      label:NSLocalizedString(@"More", @"game page: more button")]
      retain];
  _detailMoreButton.showsMenuAsPrimaryAction = YES;
  _detailMoreButton.alpha = 0.0;
  _detailMoreButton.hidden = YES;
  // ✕ top right, as on every page (docs/ios_design_language.md, rule 4).
  [NSLayoutConstraint activateConstraints:@[
    [_detailCloseButton.trailingAnchor constraintEqualToAnchor:_headerActions.trailingAnchor],
    [_detailCloseButton.centerYAnchor constraintEqualToAnchor:_headerView.centerYAnchor],
  ]];
  [self placeDetailMoreButton];

  // ── Notices: one row each, while something needs fixing ────────────────

  _jitStatusIcon = [[UIImageView alloc]
      initWithImage:[UIImage systemImageNamed:@"bolt.fill"
                            withConfiguration:[UIImageSymbolConfiguration
                                                  configurationWithTextStyle:UIFontTextStyleBody
                                                                       scale:
                                                                           UIImageSymbolScaleMedium]]];
  _jitStatusIcon.tintColor = [XeniaTheme statusWarning];
  _jitTitleLabel = [[UILabel alloc] init];
  _jitTitleLabel.text = NSLocalizedString(@"JIT Is Off", @"launcher overlay view: JIT card title");
  _jitStatusLabel = [[UILabel alloc] init];
  _jitStatusLabel.text = xe_jit_waiting_status_message();
  _jitOpenButton = [xe_new_notice_action(NSLocalizedString(
      @"Turn On JIT", @"launcher overlay view: button that turns on JIT")) retain];
  if (!xe_host_is_mac()) {
    // The green accent can disappear against the library artwork.
    UIButtonConfiguration* action = _jitOpenButton.configuration;
    action.baseForegroundColor = [XeniaTheme textPrimary];
    _jitOpenButton.configuration = action;
  }
  _jitOpenButton.hidden = YES;  // Until `openStikDebugHandler` is set.
  [_jitOpenButton addTarget:self
                     action:@selector(openStikDebugTapped:)
           forControlEvents:UIControlEventTouchUpInside];
  XEApplyAccessibility(
      _jitOpenButton,
      NSLocalizedString(@"Turn On JIT", @"launcher overlay view: accessibility label"), nil,
      NSLocalizedString(@"Switches to StikDebug to enable JIT.",
                        @"launcher overlay view: accessibility hint"),
      UIAccessibilityTraitButton);
  _jitWarningCard = xe_new_notice_card(_jitStatusIcon, _jitTitleLabel, _jitStatusLabel,
                                       _jitOpenButton);

  // Shown when the installed signature lacks
  // com.apple.developer.kernel.increased-memory-limit.
  _memoryStatusIcon = [[UIImageView alloc]
      initWithImage:[UIImage systemImageNamed:@"memorychip.fill"
                            withConfiguration:[UIImageSymbolConfiguration
                                                  configurationWithTextStyle:UIFontTextStyleBody
                                                                       scale:
                                                                           UIImageSymbolScaleMedium]]];
  _memoryStatusIcon.tintColor = [XeniaTheme statusWarning];
  UILabel* memoryTitleLabel = [[[UILabel alloc] init] autorelease];
  memoryTitleLabel.text =
      NSLocalizedString(@"Memory Limit Is Low", @"launcher overlay view: memory card title");
  _memoryStatusLabel = [[UILabel alloc] init];
  _memoryStatusLabel.text = xe_memory_entitlement_missing_status_message();
  _memoryWarningCard =
      xe_new_notice_card(_memoryStatusIcon, memoryTitleLabel, _memoryStatusLabel, nil);
  _memoryWarningCard.hidden = YES;
  XEApplyAccessibility(_memoryWarningCard, memoryTitleLabel.text, _memoryStatusLabel.text, nil,
                       UIAccessibilityTraitStaticText);

  // Shown while converting the library's disc images to ZAR would save real space.
  UIImageView* zarIcon = [[[UIImageView alloc]
      initWithImage:[UIImage systemImageNamed:@"archivebox.fill"
                            withConfiguration:[UIImageSymbolConfiguration
                                                  configurationWithTextStyle:UIFontTextStyleBody
                                                                       scale:
                                                                           UIImageSymbolScaleMedium]]]
      autorelease];
  zarIcon.tintColor = [XeniaTheme accent];
  _zarSuggestionTitle = [[UILabel alloc] init];
  _zarSuggestionDetail = [[UILabel alloc] init];
  // It opens the conversion's options: a Mac's button says so.
  UIButton* zarConvert = xe_new_notice_action(
      _macChrome
          ? NSLocalizedString(@"Convert…", @"launcher overlay view: ZAR suggestion button (Mac)")
          : NSLocalizedString(@"Convert", @"launcher overlay view: ZAR suggestion button"));
  [zarConvert addTarget:self
                 action:@selector(zarSuggestionTapped:)
       forControlEvents:UIControlEventTouchUpInside];
  _zarSuggestionCard =
      xe_new_notice_card(zarIcon, _zarSuggestionTitle, _zarSuggestionDetail, zarConvert);
  UIButtonConfiguration* dismissCfg = [UIButtonConfiguration plainButtonConfiguration];
  dismissCfg.image = [UIImage
      systemImageNamed:@"xmark"
      withConfiguration:[UIImageSymbolConfiguration configurationWithTextStyle:UIFontTextStyleFootnote
                                                                         scale:
                                                                             UIImageSymbolScaleSmall]];
  dismissCfg.baseForegroundColor = [XeniaTheme textSecondary];
  dismissCfg.contentInsets = NSDirectionalEdgeInsetsMake(8.0, 6.0, 8.0, 6.0);
  UIButton* zarDismiss =
      _macChrome ? xe_mac_push_button(NSLocalizedString(@"Not Now", @"launcher overlay view: "
                                                                    @"hides the ZAR suggestion"),
                                      XEMacButtonRoleNormal, nil)
                 : xe_make_custom_button(dismissCfg, nil);
  zarDismiss.tag = kNoticeDismissTag;
  zarDismiss.accessibilityLabel =
      NSLocalizedString(@"Not Now", @"launcher overlay view: hides the ZAR suggestion");
  [zarDismiss setContentHuggingPriority:UILayoutPriorityRequired
                                forAxis:UILayoutConstraintAxisHorizontal];
  [zarDismiss addTarget:self
                 action:@selector(zarSuggestionDismissTapped:)
       forControlEvents:UIControlEventTouchUpInside];
  UIStackView* zarRow = (UIStackView*)_zarSuggestionCard.subviews.firstObject;
  if (_macChrome) {
    // Not Now, then the action at the trailing end, as a Mac's buttons are ordered.
    [zarRow insertArrangedSubview:zarDismiss atIndex:zarRow.arrangedSubviews.count - 1];
  } else {
    [zarRow addArrangedSubview:zarDismiss];
  }
  _zarSuggestionCard.hidden = YES;

  NSArray<UIView*>* noticeSeparators = nil;
  _noticeGroup = xe_new_notice_group(@[ _jitWarningCard, _memoryWarningCard, _zarSuggestionCard ],
                                     &noticeSeparators);
  _noticeSeparators = [noticeSeparators retain];

  // A Mac's search is in the window's toolbar.
  if (_macChrome) {
    UILabel* shelf_title = [[[UILabel alloc] init] autorelease];
    shelf_title.text = NSLocalizedString(@"All Games", @"launcher overlay view: grid title (Mac)");
    // 17-pt semibold on a Mac (its Title 2).
    shelf_title.font = xe_scaled_system_font(UIFontTextStyleTitle2, 22.0, UIFontWeightSemibold);
    shelf_title.textColor = [XeniaTheme textPrimary];
    shelf_title.accessibilityTraits = UIAccessibilityTraitHeader;
    _macShelfCount = [[UILabel alloc] init];
    _macShelfCount.font = xe_text_style_font(UIFontTextStyleCaption1);
    _macShelfCount.textColor = [XeniaTheme textSecondary];
    // The count follows the title; the rest of the row stays empty.
    UIView* shelf_rest = [[[UIView alloc] init] autorelease];
    [shelf_rest setContentHuggingPriority:UILayoutPriorityDefaultLow - 1.0
                                  forAxis:UILayoutConstraintAxisHorizontal];
    [_macShelfCount setContentHuggingPriority:UILayoutPriorityRequired
                                      forAxis:UILayoutConstraintAxisHorizontal];
    _macShelfHeader = [[UIStackView alloc]
        initWithArrangedSubviews:@[ shelf_title, _macShelfCount, shelf_rest ]];
    _macShelfHeader.axis = UILayoutConstraintAxisHorizontal;
    _macShelfHeader.alignment = UIStackViewAlignmentFirstBaseline;
    _macShelfHeader.spacing = 10.0;
    _macShelfHeader.hidden = YES;
  }
  _topInfoStack = [[UIStackView alloc]
      initWithArrangedSubviews:_macChrome ? @[ _noticeGroup, _macShelfHeader ]
                                          : @[ _noticeGroup, _searchRow ]];
  _topInfoStack.axis = UILayoutConstraintAxisVertical;
  _topInfoStack.spacing = 18.0;
  _topInfoStack.translatesAutoresizingMaskIntoConstraints = NO;

  // ── Games grid ─────────────────────────────────────────────────────────

  UICollectionViewFlowLayout* gridLayout = _macChrome
                                                ? [[XeniaLeftAlignedGridLayout alloc] init]
                                                : [[UICollectionViewFlowLayout alloc] init];
  gridLayout.minimumInteritemSpacing = 16;
  gridLayout.minimumLineSpacing = 20;
  gridLayout.sectionInset = UIEdgeInsetsZero;
  _gamesCollectionView = [[UICollectionView alloc] initWithFrame:CGRectZero
                                            collectionViewLayout:gridLayout];
  _gamesCollectionView.dataSource = self;
  _gamesCollectionView.prefetchDataSource = self;
  _gamesCollectionView.delegate = self;
  _gamesCollectionView.contentInsetAdjustmentBehavior = UIScrollViewContentInsetAdjustmentNever;
  _gamesCollectionView.backgroundColor = [UIColor clearColor];
  _gamesCollectionView.alwaysBounceVertical = YES;
  _gamesCollectionView.keyboardDismissMode = UIScrollViewKeyboardDismissModeOnDrag;
  [_gamesCollectionView registerClass:[XeniaGameTileCell class]
           forCellWithReuseIdentifier:@"ImportedGameCell"];
  UILongPressGestureRecognizer* hold =
      [[[UILongPressGestureRecognizer alloc] initWithTarget:self
                                                     action:@selector(tileHeld:)] autorelease];
  hold.minimumPressDuration = 0.45;
  [_gamesCollectionView addGestureRecognizer:hold];
  // A right-click (mouse or trackpad) opens the tile's menu. It is an edit menu presented from
  // the click rather than a context menu interaction, which would also take over a touch hold.
  UITapGestureRecognizer* secondary_click = [[[UITapGestureRecognizer alloc]
      initWithTarget:self
              action:@selector(tileSecondaryClicked:)] autorelease];
  secondary_click.buttonMaskRequired = UIEventButtonMaskSecondary;
  [_gamesCollectionView addGestureRecognizer:secondary_click];
  _tileMenu = [[UIEditMenuInteraction alloc] initWithDelegate:self];
  [_gamesCollectionView addInteraction:_tileMenu];
  if (xe_host_is_mac()) {
    // On a Mac a click picks a tile and a double-click plays it, as in Finder.
    UITapGestureRecognizer* double_click = [[[UITapGestureRecognizer alloc]
        initWithTarget:self
                action:@selector(tileDoubleClicked:)] autorelease];
    double_click.numberOfTapsRequired = 2;
    double_click.cancelsTouchesInView = NO;
    double_click.delaysTouchesEnded = NO;  // Or a single click never selects.
    [_gamesCollectionView addGestureRecognizer:double_click];
  }
  [self insertSubview:_gamesCollectionView belowSubview:_headerBackdrop];
  // The art, the notices and search scroll with the games, in the grid's top inset.
  [_gamesCollectionView addSubview:_topInfoStack];

  // Empty state: a content-unavailable view behind the grid, shown once the
  // first snapshot arrives with no games.
  _emptyStateProxy = [[XeniaLauncherEmptyStateActionProxy alloc] init];
  _emptyStateProxy.owner = self;
  _pendingArtLoads = [[NSMutableSet alloc] init];
  _pendingIconDecodes = [[NSMutableSet alloc] init];
  _heroIcons = [[NSMutableDictionary alloc] init];

  // ── Layout ─────────────────────────────────────────────────────────────
  // The header, the art and the grid have frames from -layoutSubviews; what is
  // inside them uses constraints.

  _topInfoLeading = [[_topInfoStack.leadingAnchor
      constraintEqualToAnchor:_gamesCollectionView.frameLayoutGuide.leadingAnchor
                     constant:hPad] retain];
  _topInfoTrailing = [[_topInfoStack.trailingAnchor
      constraintEqualToAnchor:_gamesCollectionView.frameLayoutGuide.trailingAnchor
                     constant:-hPad] retain];
  [NSLayoutConstraint activateConstraints:@[
    [_libraryLabel.leadingAnchor constraintEqualToAnchor:_headerView.leadingAnchor],
    [_libraryLabel.centerYAnchor constraintEqualToAnchor:_headerView.centerYAnchor],
    [_libraryLabel.trailingAnchor constraintLessThanOrEqualToAnchor:_headerActions.leadingAnchor
                                                           constant:-8.0],
    [_headerActions.trailingAnchor constraintEqualToAnchor:_headerView.trailingAnchor],
    [_headerActions.leadingAnchor constraintGreaterThanOrEqualToAnchor:_headerView.leadingAnchor],
    [_headerActions.centerYAnchor constraintEqualToAnchor:_headerView.centerYAnchor],

    // Notices and search, above the grid's content.
    [_topInfoStack.bottomAnchor
        constraintEqualToAnchor:_gamesCollectionView.contentLayoutGuide.topAnchor
                       constant:-kLibraryHeaderGap],
    _topInfoLeading,
    _topInfoTrailing,
  ]];

  [gridLayout release];
  [self setJITAcquired:NO];
  [self setMemoryEntitlementEnabled:YES];
  [self updateNoticeGroup];
  [self applyActionsEnabledState];
  [self updateNoticeCardsForTextSize];
  [self updateHeaderFonts];
  [self registerForTraitChanges:@[
    [UITraitPreferredContentSizeCategory class], [UITraitHorizontalSizeClass class],
    [UITraitVerticalSizeClass class]
  ]
                     withAction:@selector(layoutTraitsChanged)];
  NSNotificationCenter* center = [NSNotificationCenter defaultCenter];
  [center addObserver:self
             selector:@selector(keyboardWillChangeFrame:)
                 name:UIKeyboardWillChangeFrameNotification
               object:nil];
  [center addObserver:self
             selector:@selector(keyboardDidShow:)
                 name:UIKeyboardDidShowNotification
               object:nil];
  [center addObserver:self
             selector:@selector(libraryBackgroundChanged:)
                 name:XeniaLibraryBackgroundDidChangeNotification
               object:nil];
  [center addObserver:self
             selector:@selector(coverDidArrive:)
                 name:XeniaGameArtCoverDidArriveNotification
               object:nil];
  // Long tile names scroll; with Reduce Motion on or VoiceOver running they wrap instead, so a
  // change in either redraws the tiles on screen.
  [center addObserver:self
             selector:@selector(accessibilityMotionChanged:)
                 name:UIAccessibilityReduceMotionStatusDidChangeNotification
               object:nil];
  [center addObserver:self
             selector:@selector(accessibilityMotionChanged:)
                 name:UIAccessibilityVoiceOverStatusDidChangeNotification
               object:nil];

  // The Duo's side band (its status column) takes the icon-only header controls: see
  // -updateSideRail. Hidden everywhere else; the buttons live in the header there.
  _sideRail = [[UIStackView alloc] initWithArrangedSubviews:@[]];
  _sideRail.axis = UILayoutConstraintAxisVertical;
  _sideRail.alignment = UIStackViewAlignmentCenter;
  _sideRail.spacing = 10.0;
  _sideRail.hidden = YES;
  [self addSubview:_sideRail];

  [center addObserver:self
             selector:@selector(onlineFeaturesChanged:)
                 name:XeniaOnlineFeaturesDidChangeNotification
               object:nil];
  if (_macChrome) {
    _headerView.hidden = YES;
    _headerBackdrop.hidden = YES;
    _heroArtCache = [[NSCache alloc] init];
    _heroArtCache.countLimit = 16;
    _heroArtLoading = [[NSMutableSet alloc] init];
    UIHoverGestureRecognizer* grid_hover =
        [[[UIHoverGestureRecognizer alloc] initWithTarget:self
                                                   action:@selector(gridHovered:)] autorelease];
    grid_hover.delegate = self;
    [_gamesCollectionView addGestureRecognizer:grid_hover];
    UIHoverGestureRecognizer* hero_hover =
        [[[UIHoverGestureRecognizer alloc] initWithTarget:self
                                                   action:@selector(heroHovered:)] autorelease];
    hero_hover.delegate = self;
    [_heroView addGestureRecognizer:hero_hover];
    [self buildInspector];
  }
  // The patch chips on the covers, on every device: read off the main thread and kept per title
  // until a switch changes that game's patches.
  _patchChips = [[NSMutableDictionary alloc] init];
  _patchChipsLoading = [[NSMutableSet alloc] init];
  _patchChipsQueue = dispatch_queue_create("xenios.library.patch-chips", DISPATCH_QUEUE_SERIAL);
  [[NSNotificationCenter defaultCenter] addObserver:self
                                           selector:@selector(patchesChanged:)
                                               name:XeniaGamePatchesDidChangeNotification
                                             object:nil];
  [self applyLibraryBackground];
  return self;
}

#pragma mark - A Mac's game panel

- (void)buildInspector {
  NSUserDefaults* defaults = [NSUserDefaults standardUserDefaults];
  _inspectorShown = [defaults objectForKey:kMacInspectorShownDefaultsKey]
                        ? [defaults boolForKey:kMacInspectorShownDefaultsKey]
                        : YES;
  _inspectorTab = MIN(MAX([defaults integerForKey:kMacInspectorTabDefaultsKey], (NSInteger)0),
                      (NSInteger)XeniaLibraryInspectorTabCount - 1);
  _inspectorContentIndex = -1;
  _inspectorPreviewItem = -1;
  _inspectorHoverPending = -1;
  _inspectorContentTab = -1;
  // The backdrop is the selected game's art, blurred and dimmed to about 0.38 of its brightness.
  _ambientDim.backgroundColor = [UIColor colorWithWhite:0.0 alpha:0.62];

  _inspector = [[XeniaLibraryInspectorView alloc] initWithFrame:CGRectZero];
  _inspector.selectedTab = XeniaLibraryInspectorTab(_inspectorTab);
  _inspector.hidden = !_inspectorShown;
  __unsafe_unretained XeniaIOSLauncherOverlayView* unsafe_self = self;
  _inspector.tabChangedHandler = ^(XeniaLibraryInspectorTab tab) {
    [unsafe_self selectInspectorTab:tab];
  };
  [_inspector.playButton addTarget:self
                            action:@selector(playInspectorGame)
                  forControlEvents:UIControlEventTouchUpInside];
  _inspector.moreButton.menu = [UIMenu menuWithChildren:@[ [UIDeferredMenuElement
      elementWithUncachedProvider:^(void (^completion)(NSArray<UIMenuElement*>*)) {
        const NSInteger index = unsafe_self->_inspectorContentIndex;
        UIMenu* menu = index >= 0 && unsafe_self->_inspectorMenuProvider
                           ? unsafe_self->_inspectorMenuProvider(NSUInteger(index))
                           : nil;
        completion(menu.children ?: @[]);
      }] ]];
  [self insertSubview:_inspector aboveSubview:_gamesCollectionView];
}

- (BOOL)inspectorShown {
  return _inspector && _inspectorShown;
}

- (NSInteger)inspectorTab {
  return _inspectorTab;
}

- (void)setInspectorShown:(BOOL)shown animated:(BOOL)animated {
  if (!_inspector || shown == _inspectorShown) {
    return;
  }
  _inspectorShown = shown;
  [[NSUserDefaults standardUserDefaults] setBool:shown forKey:kMacInspectorShownDefaultsKey];
  _inspectorBarItem.selected = shown;
  if (shown) {
    _inspector.hidden = NO;
    [self updateInspector];
  }
  // The grid narrows or widens with the panel; its columns follow.
  [_gamesCollectionView.collectionViewLayout invalidateLayout];
  [self setNeedsLayout];
  void (^layout)(void) = ^{
    [self layoutIfNeeded];
  };
  void (^done)(BOOL) = ^(BOOL __unused finished) {
    if (!_inspectorShown) {
      _inspector.hidden = YES;
      // Its page goes with it; it is made again when the panel opens.
      [self reloadInspectorContent];
    }
  };
  if (animated && self.window) {
    [UIView animateWithDuration:0.25
                          delay:0.0
                        options:UIViewAnimationOptionCurveEaseInOut
                     animations:layout
                     completion:done];
  } else {
    layout();
    done(YES);
  }
}

- (void)toggleInspectorTapped:(id)__unused sender {
  [self setInspectorShown:!_inspectorShown animated:YES];
}

- (void)selectInspectorTab:(NSInteger)tab {
  if (!_inspector || tab < 0 || tab >= XeniaLibraryInspectorTabCount) {
    return;
  }
  _inspectorTab = tab;
  _inspector.selectedTab = XeniaLibraryInspectorTab(tab);
  [[NSUserDefaults standardUserDefaults] setInteger:tab forKey:kMacInspectorTabDefaultsKey];
  [self reloadInspectorContent];
}

// The item the panel is for: the selected one, else the game the backdrop shows.
- (NSInteger)inspectorItem {
  if (_inspectorPreviewItem >= 0 && _inspectorPreviewItem < [self libraryItemCount]) {
    return _inspectorPreviewItem;
  }
  if (_focusedGameIndex >= 0 && _focusedGameIndex < [self libraryItemCount]) {
    return _focusedGameIndex;
  }
  const NSUInteger index = _shownHeroGame ? [_shownGames indexOfObjectIdenticalTo:_shownHeroGame]
                                          : NSNotFound;
  return index == NSNotFound ? -1 : NSInteger(index) + [self gameItemOffset];
}

- (void)showGameInPanelAtIndex:(NSUInteger)gameIndex {
  if (!_inspector || gameIndex >= _games.count) {
    return;
  }
  const NSUInteger shown = [_shownGames indexOfObjectIdenticalTo:_games[gameIndex]];
  if (shown == NSNotFound) {
    return;
  }
  const NSInteger item = NSInteger(shown) + [self gameItemOffset];
  [self setInspectorShown:YES animated:YES];
  if (_tilePickedHandler) {
    _tilePickedHandler(item);
  }
  [_gamesCollectionView scrollToItemAtIndexPath:[NSIndexPath indexPathForItem:item inSection:0]
                               atScrollPosition:UICollectionViewScrollPositionNone
                                       animated:YES];
}

- (void)playInspectorGame {
  const NSInteger item = [self inspectorItem];
  if (item >= 0 && _actionsEnabled) {
    [self playItem:item];
  }
}

// The panel's name, status and art for the selected item, now; its page a moment later, once the
// selection settles (a controller running along a row makes no page per game it passes).
- (void)updateInspector {
  if (!_inspector || !_inspectorShown) {
    return;
  }
  const NSInteger item = [self inspectorItem];
  _inspector.showsNothing = item < 0;
  if ([self isDashboardItem:item]) {
    XeniaIOSDashboardTile* tile = [self dashboardTileAtItem:item];
    [_inspector showTitle:NSLocalizedString(@"Xbox 360 Dashboard",
                                            @"launcher overlay view: user-visible text")
                   detail:tile.version
                   status:nil
              statusColor:nil
                     tabs:NO];
    [_inspector setCover:xe_dashboard_tile_art(tile)];
    _inspector.moreButton.hidden = YES;
    [_inspector setDiscMenu:nil];
  } else if (XeniaIOSLauncherGameSnapshot* game = [self gameAtItem:item]) {
    NSMutableArray<NSString*>* detail = [NSMutableArray array];
    if (game.titleId) {
      [detail addObject:[NSString stringWithFormat:@"%08X", game.titleId]];
    }
    if (game.lastPlayed) {
      NSRelativeDateTimeFormatter* formatter =
          [[[NSRelativeDateTimeFormatter alloc] init] autorelease];
      formatter.unitsStyle = NSRelativeDateTimeFormatterUnitsStyleFull;
      NSDate* now = [NSDate date];
      [detail addObject:[now timeIntervalSinceDate:game.lastPlayed] < 60.0
                            ? NSLocalizedString(@"Played just now",
                                                @"launcher overlay view: Continue Playing")
                            : [NSString stringWithFormat:NSLocalizedString(
                                                             @"Played %@",
                                                             @"launcher overlay view: Continue "
                                                             @"Playing; %@ is like \"2 hours "
                                                             @"ago\""),
                                                         [formatter
                                                             localizedStringForDate:game.lastPlayed
                                                                     relativeToDate:now]]];
    } else if (game.contentTypeName.length) {
      [detail addObject:game.contentTypeName];
    }
    [_inspector showTitle:game.title
                   detail:[detail componentsJoinedByString:@" · "]
                   status:game.hasCompatInfo ? xe_compat_status_label(game.compatStatus) : nil
              statusColor:game.hasCompatInfo ? xe_compat_status_color(game.compatStatus) : nil
                     tabs:YES];
    [_inspector setCover:(game.supportsRemoteArt ? (xe_cached_game_art_thumbnail(game.titleId)
                                                        ?: xe_cached_game_art(game.titleId))
                                                 : nil)
                             ?: [self placeholderImageForGame:game]];
    _inspector.moreButton.hidden = NO;
    const NSInteger game_index = [self gameIndexForItem:item];
    [_inspector setDiscMenu:game.discCount > 1 && game_index >= 0 && _inspectorDiscMenuProvider
                                ? _inspectorDiscMenuProvider(NSUInteger(game_index))
                                : nil];
  }
  [NSObject cancelPreviousPerformRequestsWithTarget:self
                                           selector:@selector(reloadInspectorContentIfChanged)
                                             object:nil];
  // Next turn of the run loop: changes made together load one page. The root keeps the shown
  // page until the new one is ready, so a click shows the game at once with no empty frame.
  [self performSelector:@selector(reloadInspectorContentIfChanged) withObject:nil afterDelay:0.0];
}

- (void)reloadInspectorContentIfChanged {
  const NSInteger item = [self inspectorItem];
  const NSInteger game_index = [self isDashboardItem:item] ? -2 : [self gameIndexForItem:item];
  XeniaIOSLauncherGameSnapshot* game =
      game_index >= 0 && game_index < NSInteger(_games.count) ? _games[game_index] : nil;
  // The same game at the same place, as it was: its page stays, scrolled and opened as it is.
  if (_inspectorShown && game_index == _inspectorContentIndex &&
      _inspectorTab == _inspectorContentTab &&
      (game == _inspectorContentGame ||
       (game && _inspectorContentGame && xe_snapshot_same_game(game, _inspectorContentGame) &&
        xe_snapshot_same_content(game, _inspectorContentGame)))) {
    return;
  }
  [self reloadInspectorContent];
}

// Asks the root for the tab's page of the panel's game, or to take the page out.
- (void)reloadInspectorContent {
  if (!_inspector) {
    return;
  }
  const NSInteger item = [self inspectorItem];
  NSInteger game_index = [self isDashboardItem:item] ? -2 : [self gameIndexForItem:item];
  if (!_inspectorShown || self.hidden) {
    game_index = -1;
  }
  XeniaIOSLauncherGameSnapshot* game =
      game_index >= 0 && game_index < NSInteger(_games.count) ? _games[game_index] : nil;
  [game retain];
  [_inspectorContentGame release];
  _inspectorContentGame = game;
  _inspectorContentIndex = game_index;
  _inspectorContentTab = _inspectorTab;
  if (_inspectorContentHandler) {
    _inspectorContentHandler(game_index >= 0 ? NSUInteger(game_index) : NSNotFound,
                             _inspectorTab, _inspector.contentView);
  }
}

// A switch changed a game's patches: its chips are read again.
- (void)patchesChanged:(NSNotification*)notification {
  const uint32_t title_id = [notification.object unsignedIntValue];
  [_patchChips removeObjectForKey:@(title_id)];
  [self loadPatchChipsForTitleId:title_id];
}

// The game's chips: from the cache, or read off the main thread and put on its tiles when read.
- (XeniaPatchChips*)patchChipsForTitleId:(uint32_t)title_id {
  if (!_patchChips || !title_id) {
    return nil;
  }
  id chips = _patchChips[@(title_id)];
  if (!chips) {
    [self loadPatchChipsForTitleId:title_id];
  }
  return [chips isKindOfClass:[XeniaPatchChips class]] ? chips : nil;
}

- (void)loadPatchChipsForTitleId:(uint32_t)title_id {
  NSNumber* key = @(title_id);
  if (!_patchChipsLoader || !title_id || [_patchChipsLoading containsObject:key]) {
    return;
  }
  [_patchChipsLoading addObject:key];
  XeniaPatchChips* (^loader)(uint32_t) = [[_patchChipsLoader copy] autorelease];
  dispatch_async(_patchChipsQueue, ^{
    XeniaPatchChips* chips = [loader(title_id) retain];
    dispatch_async(dispatch_get_main_queue(), ^{
      [_patchChipsLoading removeObject:key];
      if (!chips) {
        // Not readable yet (the app is still starting): asked again in a moment.
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC), dispatch_get_main_queue(),
                       ^{
                         [self loadPatchChipsForTitleId:title_id];
                       });
        return;
      }
      _patchChips[key] = !chips.empty ? (id)chips : (id)[NSNull null];
      [chips release];
      for (UICollectionViewCell* visible in _gamesCollectionView.visibleCells) {
        XeniaGameTileCell* cell = (XeniaGameTileCell*)visible;
        if ([cell isKindOfClass:[XeniaGameTileCell class]] && cell.representedTitleId == title_id) {
          cell.patchChips = [self patchChipsForTitleId:title_id];
        }
      }
    });
  });
}

// The page shows through where the Library Background draws.
- (void)applyLibraryBackground {
  // Like Apple Music: over the colour field the Library is drawn dark (white text) in both modes;
  // the field itself is a little brighter in light mode.
  const BOOL field = _ambientField.drawsBackground;
  self.backgroundColor = field ? UIColor.clearColor : [XeniaTheme bgPrimary];
  self.overrideUserInterfaceStyle =
      field ? UIUserInterfaceStyleDark : UIUserInterfaceStyleUnspecified;
  [self setNeedsLayout];
}

- (void)prefetchBackgroundArt {
  NSMutableArray<NSNumber*>* art_titles = [NSMutableArray array];
  for (XeniaIOSLauncherGameSnapshot* game in _games) {
    if (game.supportsRemoteArt && game.titleId) {
      [art_titles addObject:@(game.titleId)];
    }
  }
  XEPrefetchBackgroundArt(art_titles, 0);
}

// Art isn't fetched while Online Features is off; once it is on, the hero, the tiles and every
// game's background art are asked for.
- (void)onlineFeaturesChanged:(NSNotification*)__unused notification {
  if (!xe_ios_online_features_enabled()) {
    return;
  }
  _heroArtTitleId = 0;
  [self applyHeroGame:_detailGame ?: _heroGame];
  [self refreshVisibleCoversLoading:YES];
  [self prefetchBackgroundArt];
}

- (void)libraryBackgroundChanged:(NSNotification*)__unused notification {
  [self applyLibraryBackground];
  [self publishArtWash];
}

// Every sheet opened from here sits on the Library's backdrop. The game's art only when the
// Library shows the game's colours: with the green background or none, sheets are the plain dim
// page, never art the Library itself doesn't show.
- (void)publishArtWash {
  const BOOL game_colours =
      XeniaLibraryBackgroundSetting() == XeniaLibraryBackgroundGameColours;
  XESetArtWashImage(game_colours ? _ambientArt.image : nil);
}

- (void)setHidden:(BOOL)hidden {
  [super setHidden:hidden];
  // Hidden while a game runs; the background stops until the Library is back.
  [_ambientField visibilityMayHaveChanged];
  if (!hidden) {
    // Covers may have been dropped under memory pressure while the game ran.
    [self refreshVisibleCoversSoon];
  }
  if (_inspector) {
    // The panel's page goes while a game runs and comes back with the Library.
    if (hidden) {
      [self reloadInspectorContent];
    } else {
      [self updateInspector];
    }
  }
}

// Show one notice at a time, with the launch mode and memory limit ahead of storage tips.
- (void)updateNoticeGroup {
  _jitWarningCard.hidden = _jitAcquired;
  _memoryWarningCard.hidden = _memoryEntitlementEnabled || !_jitAcquired;
  _zarSuggestionCard.hidden = !_zarSuggestionTitle.text.length || !_jitWarningCard.hidden ||
                              !_memoryWarningCard.hidden;
  for (UIView* separator in _noticeSeparators) {
    separator.hidden = YES;
  }
  _noticeGroup.hidden =
      _jitWarningCard.hidden && _memoryWarningCard.hidden && _zarSuggestionCard.hidden;
  [self setNeedsLayout];
}

// Large titles: 34 pt, or 30 pt in the shorter side layout; the game's name a little bigger.
- (void)updateHeaderFonts {
  const CGFloat title_size = _sideLayout ? 30.0 : 34.0;
  _libraryLabel.font = xe_scaled_system_font(UIFontTextStyleLargeTitle, title_size,
                                             UIFontWeightBold);
  _heroTitle.font = xe_scaled_system_font(UIFontTextStyleLargeTitle, _sideLayout ? 32.0 : 34.0,
                                          _macChrome ? UIFontWeightBold : UIFontWeightHeavy);
  if (_macChrome) {
    // A Mac's banner: a 34-pt title (the size an iPad's has; a Mac's Large Title is smaller), a
    // small uppercase line above it and a 13-pt line under it.
    const CGFloat large = MAX(xe_text_style_font(UIFontTextStyleLargeTitle).pointSize, 1.0);
    _heroTitle.font =
        xe_scaled_system_font(UIFontTextStyleLargeTitle, 34.0 * 34.0 / large, UIFontWeightBold);
    _heroCaption.font =
        xe_scaled_system_font(UIFontTextStyleSubheadline, 15.0, UIFontWeightSemibold);
    _heroDetail.font = xe_scaled_system_font(UIFontTextStyleBody, 17.0, UIFontWeightRegular);
  }
}

// Friends keeps its word while the header has room for it; short of room (a large text size, a
// narrow window, a side inset) it shows the symbol alone, so no button is ever cut short.
- (void)updateHeaderActionsFitForWidth:(CGFloat)header_width {
  // In the Duo's band the controls are out of the header; there is no word to drop.
  if (_railActive) {
    return;
  }
  const CGFloat spacing = _headerActions.spacing;
  const CGFloat capsule_width =
      [_headerCapsule systemLayoutSizeFittingSize:UILayoutFittingCompressedSize].width;
  CGFloat search_least = 0.0;
  if (_searchRow.superview == _headerActions) {
    const CGFloat natural =
        [_searchRow systemLayoutSizeFittingSize:UILayoutFittingCompressedSize].width;
    search_least = natural - (kSearchPreferredWidth - kSearchMinWidth) + spacing;
  }
  // The title keeps its room: beside the actions it keeps its full width, and upright it shrinks
  // to 0.6 of itself first, before the Friends word goes.
  const CGFloat title_width = ceil([_libraryLabel sizeThatFits:CGSizeMake(10000.0, 10000.0)].width);
  const CGFloat label_least = _sideLayout ? title_width + 12.0 : ceil(0.6 * title_width) + 12.0;
  const CGFloat needed = label_least + search_least + capsule_width + spacing +
                         xe_ios_system_link_online_button_full_width();
  xe_ios_system_link_online_button_set_icon_only(_onlineButton, needed > header_width);
}

// The Duo keeps a status column in a side band (84 pt; a wide side safe-area inset tells it
// apart from an ordinary phone). Apple's layout gives that band the bar's controls, so the
// icon-only header controls stand there as a rail at the band's foot, clear of the clock and the
// camera at its top, while the text controls (the Library title, search, Sort, Friends' word)
// keep the content area whole. Other displays never see the rail.
- (void)updateSideRailForSafeInsets:(UIEdgeInsets)safe {
  const BOOL active = MAX(safe.left, safe.right) >= 72.0;
  if (active == _railActive) {
    return;
  }
  _railActive = active;
  // A stack drops an arranged subview the moment it leaves the hierarchy, so every control is
  // taken out first and placed again in the layout this display uses.
  for (UIView* view in @[
         _publicGamesButton, _onlineButton, _settingsButton, _profileButton, _openGameButton,
         _headerCapsule
       ]) {
    [view removeFromSuperview];
  }
  if (active) {
    // Down the band's foot, one glass circle per control, the + in the accent at the bottom.
    // The clock, the camera and the island keep the top of the column.
    _sideRail.hidden = NO;
    _sideRail.spacing = 10.0;
    [_sideRail addArrangedSubview:_publicGamesButton];
    [_sideRail addArrangedSubview:_onlineButton];
    [_sideRail addArrangedSubview:_settingsButton];
    [_sideRail addArrangedSubview:_profileButton];
    [_sideRail addArrangedSubview:_openGameButton];
    _settingsButton.configuration = [self railButtonConfiguration:@"gearshape" filled:NO];
    _profileButton.configuration = [self railButtonConfiguration:@"person.crop.circle" filled:NO];
    _openGameButton.configuration = [self railButtonConfiguration:@"plus" filled:YES];
    xe_ios_system_link_online_button_set_icon_only(_onlineButton, YES);
  } else {
    _sideRail.hidden = YES;
    // The header's order and look: the globe after the search field, then Friends, and the +,
    // settings and profile sharing their glass capsule.
    [_searchRow insertArrangedSubview:_publicGamesButton atIndex:1];
    [_headerActions addArrangedSubview:_onlineButton];
    [_headerActions addArrangedSubview:_headerCapsule];
    [_headerCapsuleStack addArrangedSubview:_openGameButton];
    [_headerCapsuleStack addArrangedSubview:_settingsButton];
    [_headerCapsuleStack addArrangedSubview:_profileButton];
    _openGameButton.configuration = [self headerIconConfiguration:@"plus"];
    _settingsButton.configuration = [self headerIconConfiguration:@"gearshape"];
    _profileButton.configuration = [self headerIconConfiguration:@"person.crop.circle"];
    _headerCapsuleStack.axis = UILayoutConstraintAxisHorizontal;
    _headerCapsuleStack.spacing = 2.0;
    _headerCapsuleHeight.constant = 44.0;
    xe_ios_system_link_online_button_set_icon_only(_onlineButton, NO);
  }
  [self setNeedsLayout];
}

// Search and sort sit in the header with the side layout, and above the grid otherwise.
- (void)placeSearchRow {
  _searchWidth.active = _sideLayout;
  _searchMinWidth.active = _sideLayout;
  [self updateSearchPlaceholder];
  if (_macChrome) {
    return;
  }
  if (_sideLayout) {
    if (_searchRow.superview != _headerActions) {
      [_searchRow removeFromSuperview];
      [_headerActions insertArrangedSubview:_searchRow atIndex:0];
    }
  } else if (_searchRow.superview != _topInfoStack) {
    [_searchRow removeFromSuperview];
    [_topInfoStack addArrangedSubview:_searchRow];
  }
}

// The art fills the hero pinned to its left edge, so a narrow hero crops the
// right of a wide image rather than both sides (the left is where the subject
// usually stands and where the title reads from).
- (void)layoutHeroArt {
  const CGRect bounds = _heroView.bounds;
  _heroArt.frame = bounds;
  const CGSize image_size = _heroArt.image.size;
  CGRect visible = CGRectMake(0.0, 0.0, 1.0, 1.0);
  if (image_size.width > 0.0 && image_size.height > 0.0 && !CGRectIsEmpty(bounds)) {
    const CGFloat scale =
        MAX(bounds.size.width / image_size.width, bounds.size.height / image_size.height);
    visible.size.width = MIN(1.0, bounds.size.width / (image_size.width * scale));
    visible.size.height = MIN(1.0, bounds.size.height / (image_size.height * scale));
    // A Mac's wide banner keeps the upper part of the art, where faces and titles usually are.
    visible.origin.y = (1.0 - visible.size.height) * (_macChrome ? 0.3 : 0.5);
  }
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  _heroArt.layer.contentsRect = visible;
  [CATransaction commit];
}

// Box art as a card at the top of the art column, above the title, when there is room for it.
// Upright, the blur alone carries the colour and the title stands on it.
- (void)layoutHeroCover {
  BOOL show = _heroArtIsCover && _sideLayout && !_heroView.hidden;
  if (show) {
    // The text's own frame, after a longer title wraps, not the one from the last pass.
    [_heroView layoutIfNeeded];
    const CGFloat top = CGRectGetMaxY(_headerView.frame) + 16.0;
    const CGFloat bottom = CGRectGetMinY(_heroText.frame) - 18.0;
    const CGFloat max_width = CGRectGetWidth(_heroView.bounds) - 2.0 * _heroTextLeading.constant;
    // The box art is 219x300 pixels, so an iPad keeps the card at 260 pt. A Mac window can be far
    // larger, but drawn past about 1.5 times its own pixels the art only gets softer: there the
    // card stops at that size and sits in the middle of the column's free space, the blur behind
    // it carrying the rest.
    // A game's icon (64 pixels) is held to twice its pixels everywhere, centred the same way.
    const BOOL mac = xe_host_is_mac();
    const BOOL icon = _heroArtIsIcon;
    const BOOL centred = mac || icon;
    const CGFloat screen_scale = MAX(self.traitCollection.displayScale, 1.0);
    const CGFloat image_pixels = _heroCover.image.size.height * _heroCover.image.scale;
    CGFloat height = MIN(bottom - top, 260.0);
    if (icon) {
      height = MIN(bottom - top, floor(2.0 * image_pixels / screen_scale));
    } else if (mac) {
      height = MIN(bottom - top, floor(1.5 * image_pixels / screen_scale));
    }
    const CGSize image_size = _heroCover.image.size;
    const CGFloat aspect =
        icon && image_size.height > 0.0 ? image_size.width / image_size.height : 219.0 / 300.0;
    CGFloat width = floor(height * aspect);
    if (width > max_width) {
      width = max_width;
      height = floor(width / aspect);
    }
    show = height >= (icon ? 48.0 : 96.0);
    if (show) {
      const CGFloat x =
          _heroTextLeading.constant + (centred ? floor((max_width - width) * 0.5) : 0.0);
      const CGFloat y = top + (centred ? floor((bottom - top - height) * 0.5) : 0.0);
      _heroCover.frame = CGRectMake(x, y, width, height);
    }
  }
  _heroCover.hidden = !show;
}

// The status line sits under the title on its own line, a tap away from Compatibility.
- (void)placeHeroCompatButton {
  if (_heroCompatButton.superview == _heroText) {
    return;
  }
  // A stack builds its constraints from the hidden state it last saw for a view, which a move
  // between stacks can leave stale. Moving it hidden and showing it again makes the stack lay
  // it out.
  const BOOL hidden = _heroCompatButton.hidden;
  [_heroCompatButton removeFromSuperview];
  _heroCompatButton.hidden = YES;
  [_heroText insertArrangedSubview:_heroCompatButton
                           atIndex:[_heroText.arrangedSubviews indexOfObject:_heroTitle] + 1];
  [_heroText setCustomSpacing:14.0 afterView:_heroCompatButton];
  _heroCompatButton.hidden = hidden;
}

// The game page's ⋯ joins Play and the round buttons, after them.
- (void)placeDetailMoreButton {
  if (_detailMoreButton.superview == _heroButtons) {
    return;
  }
  [_detailMoreButton removeFromSuperview];
  [_heroButtons addArrangedSubview:_detailMoreButton];
}

- (void)layoutSubviews {
  [super layoutSubviews];
  const CGRect bounds = self.bounds;
  const UIEdgeInsets safe = self.safeAreaInsets;
  [self updateSideRailForSafeInsets:safe];
  // A Mac's banner runs across the top at every window shape (the art beside the grid left the
  // grid a narrow column).
  const BOOL side = !_macChrome && bounds.size.width > bounds.size.height;
  if (side != _sideLayout) {
    _sideLayout = side;
    [self placeSearchRow];
    [self placeHeroCompatButton];
    [self placeDetailMoreButton];
    [self updateHeaderFonts];
    [_gamesCollectionView.collectionViewLayout invalidateLayout];
    // Rotating brings other tiles on screen while covers may be landing.
    [self refreshVisibleCoversSoon];
  }
  if (xe_host_is_mac() && _gamesCollectionView) {
    // Covers are decoded at the tiles' size on a Mac; a window that grew past it asks again.
    const CGFloat pixels = [self coverPixelSizeForCollectionView:_gamesCollectionView];
    if (pixels != _coverPixels) {
      _coverPixels = pixels;
      [self refreshVisibleCoversSoon];
    }
  }
  // A Mac has no banner: the game panel beside the grid shows the selected game.
  const BOOL hero =
      !_macChrome && (_heroGame != nil || _detailGame != nil || _detailClosing);
  _heroView.hidden = !hero;
  const CGFloat inspector_width = _inspector && _inspectorShown ? kMacInspectorWidth : 0.0;

  // Header: clear of the Dynamic Island and the corners on both sides.
  const CGFloat left = MAX(safe.left, XELibraryMargin());
  const CGFloat right = MAX(safe.right, XELibraryMargin());
  // A Mac's header is the window's toolbar, above the safe area.
  const CGFloat header_height = _macChrome ? 0.0 : 52.0;
  const CGFloat header_top = side && !_macChrome ? MAX(safe.top, 10.0) : safe.top;
  _headerView.frame =
      CGRectMake(left, header_top, bounds.size.width - left - right, header_height);
  [self updateHeaderActionsFitForWidth:CGRectGetWidth(_headerView.frame)];
  const CGFloat header_bottom = CGRectGetMaxY(_headerView.frame);
  _headerBackdrop.frame = CGRectMake(0.0, 0.0, bounds.size.width, header_bottom);

  // The rail at the band's foot: centred across the band's width and clear of the home
  // indicator, so the clock, the camera and the island keep the top of the column.
  if (_railActive) {
    const CGSize rail_size = [_sideRail systemLayoutSizeFittingSize:UILayoutFittingCompressedSize];
    const BOOL band_right = safe.right >= safe.left;
    const CGFloat band_width = band_right ? safe.right : safe.left;
    const CGFloat rail_x =
        band_right ? bounds.size.width - safe.right + (band_width - rail_size.width) * 0.5
                   : (band_width - rail_size.width) * 0.5;
    _sideRail.frame =
        CGRectMake(rail_x, bounds.size.height - MAX(safe.bottom, 12.0) - rail_size.height,
                   rail_size.width, rail_size.height);
  }
  // The rail stands centred in its band, so a grid kept out of the whole band sat further from
  // the rail's buttons than from the other edge: the tiles take the band's empty part back and
  // end one margin from the buttons. The columns are still counted without it.
  CGFloat rail_give_left = 0.0;
  CGFloat rail_give_right = 0.0;
  if (_railActive) {
    const CGFloat rail_width = CGRectGetWidth(_sideRail.frame);
    if (safe.right >= safe.left) {
      rail_give_right = MAX(floor((safe.right - rail_width) * 0.5), 0.0);
    } else {
      rail_give_left = MAX(floor((safe.left - rail_width) * 0.5), 0.0);
    }
  }

  // The notices and search sit in the grid's top inset, so the inset needs their height at the
  // width they will have, not their last frame: after a text-size change they wrap onto more
  // lines, and a stale height would push them up over the header.
  const CGFloat side_give_left = hero ? 0.0 : rail_give_left;
  const CGFloat grid_width =
      side ? bounds.size.width - (hero ? floor(bounds.size.width * 0.42) : safe.left) - safe.right +
                 side_give_left + rail_give_right
           : bounds.size.width - inspector_width;
  // Upright, the rows of games, the search and the notices keep clear of the side insets.
  // grid_sides counts the columns; tile_sides places the tiles (and the band's give, above).
  const UIEdgeInsets grid_sides =
      side ? UIEdgeInsetsMake(0, side_give_left, 0, rail_give_right)
           : UIEdgeInsetsMake(0, safe.left, 0, safe.right);
  const UIEdgeInsets tile_sides =
      side ? UIEdgeInsetsZero
           : UIEdgeInsetsMake(0, safe.left - rail_give_left, 0, safe.right - rail_give_right);
  if (!UIEdgeInsetsEqualToEdgeInsets(grid_sides, _gridSideInsets) ||
      !UIEdgeInsetsEqualToEdgeInsets(tile_sides, _gridTileInsets)) {
    _gridSideInsets = grid_sides;
    _gridTileInsets = tile_sides;
    [_gamesCollectionView.collectionViewLayout invalidateLayout];
  }
  // The search and the notices line up with the tiles' edges.
  _topInfoLeading.constant = XELibraryMargin() + tile_sides.left;
  _topInfoTrailing.constant = -(XELibraryMargin() + tile_sides.right);
  _heroTextTrailing.constant = side ? -XELibraryMargin() : -right;
  const CGFloat info_width =
      MAX(grid_width - 2.0 * XELibraryMargin() - tile_sides.left - tile_sides.right, 0.0);
  [self fitNoticeCardsToWidth:info_width];
  const CGFloat stack_height =
      _topInfoStack.hidden
          ? 0.0
          : [_topInfoStack
                  systemLayoutSizeFittingSize:CGSizeMake(info_width,
                                                         UILayoutFittingCompressedSize.height)
                withHorizontalFittingPriority:UILayoutPriorityRequired
                      verticalFittingPriority:UILayoutPriorityFittingSizeLevel]
                .height;
  const CGFloat stack_block =
      stack_height > 0.0 ? kLibraryHeaderTop + stack_height + kLibraryHeaderGap : kLibraryHeaderTop;

  CGRect grid_frame;
  CGFloat top_inset;
  CGFloat hero_height = 0.0;
  if (side) {
    // Art down the left side, under the header; the grid to its right, below the header.
    const CGFloat hero_width = hero ? floor(bounds.size.width * 0.42) : 0.0;
    if (hero) {
      if (_heroView.superview != self) {
        [_heroView removeFromSuperview];
        [self insertSubview:_heroView belowSubview:_gamesCollectionView];
      }
      // A Mac's art starts under the toolbar, so the window's title and items sit on the
      // Library's own background rather than on the art.
      const CGFloat hero_top = _macChrome ? safe.top : 0.0;
      _heroView.frame = CGRectMake(0.0, hero_top, hero_width, bounds.size.height - hero_top);
      _heroTextLeading.constant = left;
      _heroTextBottom.constant = -MAX(safe.bottom, 24.0);
    }
    // The grid runs up under the header, which blurs in behind it as it scrolls, so rows
    // don't end at a hard edge.
    const CGFloat grid_left = hero ? hero_width : safe.left;
    // Beside the Duo's rail the grid reaches into the empty part of its band.
    const CGFloat tiles_left = hero ? hero_width : safe.left - rail_give_left;
    grid_frame =
        CGRectMake(tiles_left, 0.0, bounds.size.width - tiles_left - safe.right + rail_give_right,
                   bounds.size.height);
    // The game's rows start at the top, level with ✕; the header has nothing else on that side.
    // Their list insets its first row past the fade at its top edge.
    XEPlaceSlidingView(_detailRows,
                       CGRectMake(grid_left, header_top - 8.0, bounds.size.width - grid_left,
                                  bounds.size.height - header_top + 8.0));
    top_inset = header_bottom + 6.0 + stack_block;
    _headerBackdrop.frame = CGRectMake(grid_left, 0.0, bounds.size.width - grid_left,
                                       header_bottom + 6.0);
    // Covers fade out as they reach the header instead of sliding under its controls or a bar.
    CAGradientLayer* fade = [CAGradientLayer layer];
    fade.frame = CGRectMake(0.0, 0.0, grid_frame.size.width, grid_frame.size.height);
    const CGFloat clear_to = (header_bottom + 2.0) / MAX(grid_frame.size.height, 1.0);
    const CGFloat solid_from = (header_bottom + 22.0) / MAX(grid_frame.size.height, 1.0);
    fade.colors = @[
      (id)[UIColor clearColor].CGColor, (id)[UIColor clearColor].CGColor,
      (id)[UIColor blackColor].CGColor, (id)[UIColor blackColor].CGColor
    ];
    fade.locations = @[ @0.0, @(clear_to), @(solid_from), @1.0 ];
    _gamesCollectionView.maskView = nil;
    UIView* mask = [[[UIView alloc] initWithFrame:fade.frame] autorelease];
    [mask.layer addSublayer:fade];
    _gamesCollectionView.maskView = mask;
  } else {
    // Art across the top, under the header, scrolling away with the grid.
    _gamesCollectionView.maskView = nil;
    grid_frame = bounds;
    if (_inspector) {
      // The panel at the right, under the toolbar; the grid takes the rest.
      grid_frame.size.width -= inspector_width;
      _inspector.frame = CGRectMake(bounds.size.width - inspector_width, header_bottom,
                                    kMacInspectorWidth,
                                    MAX(bounds.size.height - header_bottom, 0.0));
    }
    if (_macChrome) {
      // A Mac's toolbar is clear: the banner and the covers end at its bottom edge instead of
      // passing under the window's title and controls.
      UIView* mask = [[[UIView alloc] initWithFrame:CGRectMake(0.0, 0.0, bounds.size.width,
                                                               bounds.size.height)] autorelease];
      UIView* shown = [[[UIView alloc]
          initWithFrame:CGRectMake(0.0, header_bottom, bounds.size.width,
                                   MAX(bounds.size.height - header_bottom, 0.0))] autorelease];
      shown.backgroundColor = UIColor.blackColor;
      [mask addSubview:shown];
      _gamesCollectionView.maskView = mask;
    }
    if (hero) {
      [_heroText layoutIfNeeded];
      const CGFloat text_height =
          [_heroText systemLayoutSizeFittingSize:UILayoutFittingCompressedSize].height;
      // A Mac's art starts under the toolbar (header_bottom is the toolbar's bottom there).
      hero_height = _macChrome ? MAX(kMacHeroHeight, 30.0 + text_height + 30.0)
                               : MAX(318.0, header_bottom + 24.0 + text_height + 20.0);
      _heroTextLeading.constant = _macChrome ? left : left + 4.0;
      _heroTextBottom.constant = _macChrome ? -30.0 : -20.0;
    }
    _macHeroHeight = hero ? hero_height : 0.0;
    top_inset = (hero ? hero_height + (_macChrome ? header_bottom : 0.0) : header_bottom) +
                stack_block;
    // The game's rows fill the page under its art.
    XEPlaceSlidingView(_detailRows, CGRectMake(0.0, hero_height, bounds.size.width,
                                               bounds.size.height - hero_height));
  }
  XEPlaceSlidingView(_gamesCollectionView, grid_frame);
  if (hero && !side && (_detailGame || _detailClosing)) {
    // Upright, a game's page holds its art still at the top while the rows scroll under it.
    if (_heroView.superview != self) {
      [_heroView removeFromSuperview];
      [self insertSubview:_heroView belowSubview:_gamesCollectionView];
    }
    _heroView.frame = CGRectMake(0.0, 0.0, grid_frame.size.width, hero_height);
  } else if (hero && !side) {
    if (_heroView.superview != _gamesCollectionView) {
      [_heroView removeFromSuperview];
      [_gamesCollectionView insertSubview:_heroView atIndex:0];
    }
    _heroView.frame = CGRectMake(0.0, -top_inset + (_macChrome ? header_bottom : 0.0),
                                 grid_frame.size.width, hero_height);
  }
  [self layoutHeroArt];
  [self updateFieldAnchor];
  [CATransaction begin];
  [CATransaction setDisableActions:YES];
  const CGRect hero_bounds = _heroView.bounds;
  _heroTopScrim.frame = CGRectMake(0.0, 0.0, hero_bounds.size.width, 150.0);
  _heroScrim.frame = hero_bounds;
  UIColor* page = [[XeniaTheme bgPrimary] resolvedColorWithTraitCollection:self.traitCollection];
  // The art dissolves into a dimmed blur of itself: behind a game's rows, and behind the Library
  // when its background is the game's colours, so the Library and the game's page read the same.
  // The turning colour field read too saturated behind rows; it stays for the green background.
  const BOOL game_colours =
      XeniaLibraryBackgroundSetting() == XeniaLibraryBackgroundGameColours;
  // A Mac's backdrop is always the selected game's art, blurred and dimmed, with the game colours.
  const BOOL ambient = (_macChrome ? _shownHeroGame != nil && game_colours
                                   : hero && (_detailGame != nil || game_colours)) &&
                       _ambientArt.image != nil;
  _ambientArt.frame = bounds;
  _ambientDim.frame = _ambientArt.bounds;
  _ambientArt.alpha = ambient ? 1.0 : 0.0;
  // The blur covers the field; the field stops drawing while it can't be seen.
  const CGFloat field_alpha = ambient ? 0.0 : 1.0;
  if (_ambientField.alpha != field_alpha) {
    _ambientField.alpha = field_alpha;
    [_ambientField visibilityMayHaveChanged];
  }
  // The dissolve masks the art and its scrims, not the hero, so the title and buttons stay whole.
  // Each mask is in its own layer's space: solid to 55% of the hero's width, clear at its edge.
  const BOOL field = _ambientField.drawsBackground;
  const BOOL dark_page = self.traitCollection.userInterfaceStyle == UIUserInterfaceStyleDark;
  CAGradientLayer* (^dissolve_for)(CALayer*) = ^CAGradientLayer*(CALayer* layer) {
    const CGRect frame = [_heroView.layer convertRect:layer.bounds fromLayer:layer];
    const CGFloat width = MAX(frame.size.width, 1.0);
    CAGradientLayer* dissolve = [CAGradientLayer layer];
    dissolve.frame = layer.bounds;
    dissolve.colors = @[ (id)UIColor.blackColor.CGColor, (id)UIColor.blackColor.CGColor,
                         (id)UIColor.clearColor.CGColor, (id)UIColor.clearColor.CGColor ];
    // Over a light background the dark art fades over a shorter run, which would otherwise read
    // as a grey haze.
    const CGFloat solid = field && !dark_page ? 0.75 : 0.55;
    const CGFloat solid_to = (hero_bounds.size.width * solid - frame.origin.x) / width;
    const CGFloat clear_at = (hero_bounds.size.width - frame.origin.x) / width;
    dissolve.locations = @[ @0.0, @(MAX(solid_to, 0.0)), @(MAX(clear_at, 0.0)), @1.0 ];
    dissolve.startPoint = CGPointMake(0.0, 0.5);
    dissolve.endPoint = CGPointMake(1.0, 0.5);
    return dissolve;
  };
  // Over the Library Background the art dissolves into it at the bottom (or, beside the grid,
  // at its right) instead of ending in the page's colour.
  CAGradientLayer* (^fade_down)(CALayer*) = ^CAGradientLayer*(CALayer* layer) {
    const CGRect frame = [_heroView.layer convertRect:layer.bounds fromLayer:layer];
    const CGFloat height = MAX(frame.size.height, 1.0);
    CAGradientLayer* dissolve = [CAGradientLayer layer];
    dissolve.frame = layer.bounds;
    dissolve.colors = @[ (id)UIColor.blackColor.CGColor, (id)UIColor.blackColor.CGColor,
                         (id)UIColor.clearColor.CGColor, (id)UIColor.clearColor.CGColor ];
    const CGFloat solid_to =
        (hero_bounds.size.height * (dark_page ? 0.6 : 0.75) - frame.origin.y) / height;
    const CGFloat clear_at = (hero_bounds.size.height - frame.origin.y) / height;
    dissolve.locations = @[ @0.0, @(MAX(solid_to, 0.0)), @(MAX(clear_at, 0.0)), @1.0 ];
    dissolve.startPoint = CGPointMake(0.5, 0.0);
    dissolve.endPoint = CGPointMake(0.5, 1.0);
    return dissolve;
  };
  _heroView.layer.mask = nil;
  // A cover's blur behind the hero: over the Library Background the field draws it, lined up
  // and toned like the rest of the page, so the page reads as one piece from top to bottom.
  _heroArt.alpha = field && _heroArtIsCover && !ambient ? 0.0 : 1.0;
  if (side && (ambient || field)) {
    _heroArt.layer.mask = dissolve_for(_heroArt.layer);
    _heroScrim.mask = dissolve_for(_heroScrim);
    _heroTopScrim.mask = dissolve_for(_heroTopScrim);
    _heroView.backgroundColor = UIColor.clearColor;
  } else if (field || ambient) {
    _heroArt.layer.mask = fade_down(_heroArt.layer);
    _heroScrim.mask = fade_down(_heroScrim);
    _heroTopScrim.mask = nil;
    _heroView.backgroundColor = UIColor.clearColor;
  } else {
    _heroArt.layer.mask = nil;
    _heroScrim.mask = nil;
    _heroTopScrim.mask = nil;
    _heroView.backgroundColor = [XeniaTheme bgPrimary];
  }
  if ((field && !ambient) || (_macChrome && hero)) {
    // Over the Library Background, and on a Mac in either appearance: a dark shade toward the
    // white text at the bottom only. Fading
    // to the page colour would haze the art where it meets the field; the mask does that edge.
    UIColor* shade = UIColor.blackColor;
    _heroScrim.colors = @[
      (id)[shade colorWithAlphaComponent:0.0].CGColor,
      (id)[shade colorWithAlphaComponent:0.0].CGColor,
      (id)[shade colorWithAlphaComponent:0.45].CGColor
    ];
    _heroScrim.locations = @[ @0.0, @0.45, @1.0 ];
    _heroScrim.startPoint = CGPointMake(0.5, 0.0);
    _heroScrim.endPoint = CGPointMake(0.5, 1.0);
  } else if (ambient) {
    // Darkens toward the text at the bottom only; the far edge is the mask's.
    _heroScrim.colors = @[
      (id)[page colorWithAlphaComponent:0.0].CGColor, (id)[page colorWithAlphaComponent:0.0].CGColor,
      (id)[page colorWithAlphaComponent:0.5].CGColor
    ];
    _heroScrim.locations = @[ @0.0, @0.45, @1.0 ];
    _heroScrim.startPoint = CGPointMake(0.5, 0.0);
    _heroScrim.endPoint = CGPointMake(0.5, 1.0);
  } else if (side) {
    // Fades into the page on the right, where the grid starts.
    _heroScrim.colors = @[
      (id)[page colorWithAlphaComponent:0.0].CGColor, (id)[page colorWithAlphaComponent:0.0].CGColor,
      (id)[page colorWithAlphaComponent:0.65].CGColor, (id)page.CGColor
    ];
    _heroScrim.locations = @[ @0.0, @0.5, @0.8, @1.0 ];
    _heroScrim.startPoint = CGPointMake(0.0, 0.5);
    _heroScrim.endPoint = CGPointMake(1.0, 0.5);
  } else {
    // Fades into the page at the bottom, behind the text.
    _heroScrim.colors = @[
      (id)[page colorWithAlphaComponent:0.0].CGColor, (id)[page colorWithAlphaComponent:0.0].CGColor,
      (id)[page colorWithAlphaComponent:0.55].CGColor, (id)page.CGColor
    ];
    _heroScrim.locations = @[ @0.0, @0.38, @0.68, @1.0 ];
    _heroScrim.startPoint = CGPointMake(0.5, 0.0);
    _heroScrim.endPoint = CGPointMake(0.5, 1.0);
  }
  if (_macChrome && hero && !side) {
    // A Mac's banner: a dark shade from the left, under the title and buttons, as well.
    _heroTopScrim.frame = hero_bounds;
    _heroTopScrim.colors = @[
      (id)[UIColor colorWithWhite:0.07 alpha:0.9].CGColor,
      (id)[UIColor colorWithWhite:0.07 alpha:0.55].CGColor,
      (id)[UIColor colorWithWhite:0.07 alpha:0.05].CGColor
    ];
    _heroTopScrim.locations = @[ @0.0, @0.45, @0.75 ];
    _heroTopScrim.startPoint = CGPointMake(0.0, 0.5);
    _heroTopScrim.endPoint = CGPointMake(1.0, 0.5);
    _heroTopScrim.mask = _heroScrim.mask ? fade_down(_heroTopScrim) : nil;
  }
  [CATransaction commit];
  [self layoutHeroCover];
  [self layoutMacMiniBarBelow:header_bottom];

  const CGFloat bottom = MAX(side ? 0.0 : safe.bottom, _keyboardOverlap) + 16.0;
  UIEdgeInsets insets = _gamesCollectionView.contentInset;
  if (insets.top != top_inset || insets.bottom != bottom) {
    // Keep the top in view when the list was scrolled to its top.
    const BOOL at_top = _gamesCollectionView.contentOffset.y <= -insets.top + 1.0;
    insets.top = top_inset;
    insets.bottom = bottom;
    _gamesCollectionView.contentInset = insets;
    _gamesCollectionView.verticalScrollIndicatorInsets =
        UIEdgeInsetsMake(header_bottom, 0, bottom, 0);
    if (at_top) {
      _gamesCollectionView.contentOffset = CGPointMake(0.0, -top_inset);
    }
  }
  [self updateHeaderBackdrop];
}

// The header gets a bar behind it once the art or the first row scrolls under it.
- (void)updateHeaderBackdrop {
  CGFloat alpha = 0.0;
  if (_sideLayout || _detailGame || _macChrome) {
    alpha = 0.0;
    // A scroll view's mask moves with its content; keep the fade pinned under the header.
    UIView* mask = _gamesCollectionView.maskView;
    if (mask) {
      [CATransaction begin];
      [CATransaction setDisableActions:YES];
      mask.frame = CGRectMake(0.0, _gamesCollectionView.contentOffset.y,
                              CGRectGetWidth(mask.bounds), CGRectGetHeight(mask.bounds));
      [CATransaction commit];
    }
  } else {
    const CGFloat header_bottom = CGRectGetMaxY(_headerView.frame);
    const CGFloat content_top = -_gamesCollectionView.contentInset.top;
    const CGFloat under = _heroGame ? (CGRectGetHeight(_heroView.frame) - header_bottom) : 0.0;
    const CGFloat scrolled = _gamesCollectionView.contentOffset.y - content_top - under;
    alpha = MIN(MAX(scrolled / 24.0, 0.0), 1.0);
  }
  _headerBackdrop.alpha = alpha;
  _libraryLabel.layer.shadowOpacity = (alpha > 0.5 && !_sideLayout) ? 0.0f : 0.35f;
  // Over the art the title is white, as the hero's own text is; on the bar it takes the theme's.
  const BOOL over_art = !_macChrome && !_heroView.hidden && alpha <= 0.5;
  _libraryLabel.textColor = over_art ? UIColor.whiteColor : [XeniaTheme textPrimary];
  if (over_art != _headerOverArt) {
    _headerOverArt = over_art;
    if (_headerOverArtChangedHandler) {
      _headerOverArtChangedHandler();
    }
  }
}

- (void)scrollViewDidScroll:(UIScrollView*)scrollView {
  if (scrollView == _gamesCollectionView) {
    [self updateHeaderBackdrop];
    [self updateFieldAnchor];
    [self updateMacMiniBar];
  }
}

// Tells the Library Background where the hero's art is, so it lines a blurred copy up with it.
- (void)updateFieldAnchor {
  BOOL shown = _heroArt.image && _heroView.superview && _ambientField.superview;
  // From the hero up: the art itself may be hidden while the field draws it (a cover's blur).
  for (UIView* view = _heroView; shown && view && view != self; view = view.superview) {
    shown = !view.hidden && view.alpha > 0.01;
  }
  [_ambientField
      setAnchorFrame:shown ? [_heroArt convertRect:_heroArt.bounds toView:_ambientField]
                           : CGRectNull
        contentsRect:_heroArt.layer.contentsRect];
}

#pragma mark - Continue Playing

// The game played most recently that is still in the library.
- (void)updateHero {
  XeniaIOSLauncherGameSnapshot* latest = nil;
  for (XeniaIOSLauncherGameSnapshot* game in _games) {
    if (game.lastPlayed && (!latest || [game.lastPlayed compare:latest.lastPlayed] ==
                                           NSOrderedDescending)) {
      latest = game;
    }
  }
  [_heroGame release];
  _heroGame = [latest retain];
  if (_detailGame) {
    // The page in place keeps its game; the hero comes back to this one when it closes.
    return;
  }
  // On a Mac the game under the pointer or selected, if there is one (-wantedHeroGame).
  XeniaIOSLauncherGameSnapshot* shown = [self wantedHeroGame];
  [shown retain];
  [_shownHeroGame release];
  _shownHeroGame = shown;
  [self applyHeroGame:shown];
}

#pragma mark - The hero follows the pointer and the selection (Mac)

// The game the hero shows: on a Mac the one under the pointer, else the selected one, else the
// last one played. Elsewhere, and while no game has been played (no hero), the last one played.
- (XeniaIOSLauncherGameSnapshot*)wantedHeroGame {
  if (!_macChrome || _detailGame) {
    return _heroGame;
  }
  // The panel's game: the one the pointer rested on, else the selected one.
  if (_inspector) {
    return [self gameAtItem:[self inspectorItem]]
               ?: (_heroGame ?: [self gameAtItem:[self gameItemOffset]]);
  }
  XeniaIOSLauncherGameSnapshot* hovered = _hoverItem >= 0 ? [self gameAtItem:_hoverItem] : nil;
  if (hovered) {
    return hovered;
  }
  // The pointer went from a tile to the hero's buttons (or on into the ⋯ menu): it keeps that game.
  if ((_pointerInHero || _heroMenuHold) && _shownHeroGame && [_games indexOfObjectIdenticalTo:_shownHeroGame] !=
                                              NSNotFound) {
    return _shownHeroGame;
  }
  if (_controllerNavigationEnabled && _libraryFocusActive && _focusedGameIndex >= 0) {
    XeniaIOSLauncherGameSnapshot* selected = [self gameAtItem:_focusedGameIndex];
    if (selected) {
      return selected;
    }
  }
  // Before any game has been played, a Mac's banner shows the first game in the grid.
  return _heroGame ?: [self gameAtItem:[self gameItemOffset]];
}

// Turns the hero after |delay|, each request replacing the last: a pointer sweeping across the
// tiles settles before the art changes, so it doesn't flicker through every game.
- (void)followHeroAfter:(NSTimeInterval)delay {
  if (!_macChrome) {
    return;
  }
  [NSObject cancelPreviousPerformRequestsWithTarget:self
                                           selector:@selector(followHero)
                                             object:nil];
  [self performSelector:@selector(followHero) withObject:nil afterDelay:delay];
}

- (void)followHero {
  XeniaIOSLauncherGameSnapshot* game = [self wantedHeroGame];
  [self updateInspector];
  if (!game || _detailGame) {
    return;
  }
  const BOOL same = _shownHeroGame && xe_snapshot_same_game(game, _shownHeroGame);
  [game retain];
  [_shownHeroGame release];
  _shownHeroGame = game;
  if (same) {
    return;
  }
  if (_heroView.window && !_heroView.hidden && !self.hidden) {
    [self crossfadeHeroToGame:game];
  } else {
    [self applyHeroGame:game];
  }
}

- (void)gridHovered:(UIHoverGestureRecognizer*)hover {
  NSInteger item = -1;
  if (hover.state == UIGestureRecognizerStateBegan ||
      hover.state == UIGestureRecognizerStateChanged) {
    NSIndexPath* path =
        [_gamesCollectionView indexPathForItemAtPoint:[hover locationInView:_gamesCollectionView]];
    if (path && path.item < [self libraryItemCount]) {
      item = path.item;
    }
  }
  if (item == _hoverItem) {
    return;
  }
  if (_inspector) {
    // The tile under the pointer brightens and shows Play. The panel shows its game once the
    // pointer has rested on it for 0.6 s, the wait starting again on each cover, so passing
    // over covers on the way to the panel never changes it; off the grid (into the panel, say)
    // the wait ends and the panel keeps the game it shows.
    [NSObject cancelPreviousPerformRequestsWithTarget:self
                                             selector:@selector(previewHoveredItem)
                                               object:nil];
    _inspectorHoverPending = item;
    if (item >= 0) {
      [self performSelector:@selector(previewHoveredItem) withObject:nil afterDelay:0.6];
    }
    for (NSInteger changed : {_hoverItem, item}) {
      XeniaGameTileCell* cell = changed >= 0 ? (XeniaGameTileCell*)[_gamesCollectionView
                                                   cellForItemAtIndexPath:
                                                       [NSIndexPath indexPathForItem:changed
                                                                           inSection:0]]
                                             : nil;
      if ([cell isKindOfClass:[XeniaGameTileCell class]]) {
        cell.pointerOver = changed == item;
      }
    }
    _hoverItem = item;
    if (item >= 0) {
      [self prefetchHeroArtAroundItem:item];
    }
    return;
  }
  _hoverItem = item;
  if (item >= 0) {
    _heroMenuHold = NO;
  }
  if (item >= 0) {
    [self prefetchHeroArtAroundItem:item];
  }
  // Off the games (or in a gap between two), it waits longer before going back.
  [self followHeroAfter:item >= 0 ? 0.15 : 0.6];
}

- (void)previewHoveredItem {
  const NSInteger item = _inspectorHoverPending;
  if (!_inspector || item < 0 || item != _hoverItem || item == [self inspectorItem]) {
    return;
  }
  _inspectorPreviewItem = item == _focusedGameIndex ? -1 : item;
  [self followHero];
}

- (void)heroHovered:(UIHoverGestureRecognizer*)hover {
  _pointerInHero = hover.state == UIGestureRecognizerStateBegan ||
                   hover.state == UIGestureRecognizerStateChanged;
  if (!_pointerInHero) {
    [self followHeroAfter:0.6];
  }
}

- (BOOL)gestureRecognizer:(UIGestureRecognizer*)gestureRecognizer
    shouldRecognizeSimultaneouslyWithGestureRecognizer:(UIGestureRecognizer* __unused)other {
  return [gestureRecognizer isKindOfClass:[UIHoverGestureRecognizer class]];
}

// Decodes the art of the tile at |item| and of those around it, and blurs it, off the main
// thread, so the hero has it at once when the pointer moves on to one of them.
- (void)prefetchHeroArtAroundItem:(NSInteger)item {
  if (!_heroArtCache) {
    return;
  }
  const NSInteger columns = MAX([self columnCount], (NSInteger)1);
  for (NSInteger neighbour : {item, item + 1, item - 1, item + columns, item - columns}) {
    const uint32_t title_id = [self gameAtItem:neighbour].titleId;
    NSNumber* key = @(title_id);
    if (!title_id || [_heroArtCache objectForKey:key] || [_heroArtLoading containsObject:key]) {
      continue;
    }
    [_heroArtLoading addObject:key];
    NSCache<NSNumber*, NSArray*>* cache = _heroArtCache;
    NSMutableSet<NSNumber*>* loading = _heroArtLoading;
    [cache retain];
    [loading retain];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
      UIImage* image = xe_cached_game_background_art(title_id);
      const BOOL cover = image == nil;
      if (cover) {
        image = xe_cached_game_art(title_id);
      }
      image = [image imageByPreparingForDisplay] ?: image;
      UIImage* blurred = XEBlurredBackdropImage(image);
      dispatch_async(dispatch_get_main_queue(), ^{
        [loading removeObject:key];
        if (image && blurred) {
          [cache setObject:@[ image, blurred, @(cover) ] forKey:key];
        }
        [cache release];
        [loading release];
      });
    });
  }
}

- (void)setHeroImage:(UIImage*)image isCover:(BOOL)is_cover {
  [self setHeroImage:image isCover:is_cover isIcon:NO blurred:nil];
}

- (void)setHeroImage:(UIImage*)image isCover:(BOOL)is_cover isIcon:(BOOL)is_icon {
  [self setHeroImage:image isCover:is_cover isIcon:is_icon blurred:nil];
}

// The hero's art: wide background art fills it; box art (|is_cover|) or, with none, the game's
// icon (|is_icon|) is shown as a card over a blur of itself, since it is too small to fill the
// page sharply.
// |blurred| is the image's blur when it was made already (the Mac's art cache), else nil.
- (void)setHeroImage:(UIImage*)image
             isCover:(BOOL)is_cover
              isIcon:(BOOL)is_icon
             blurred:(UIImage*)blurred {
  _heroArtIsCover = image && (is_cover || is_icon);
  _heroArtIsIcon = image && is_icon;
  if (!blurred) {
    blurred = XEBlurredBackdropImage(image);
  }
  _heroArt.image = _heroArtIsCover ? blurred : image;
  _heroCover.image = _heroArtIsCover ? image : nil;
  if (_macChrome && _ambientArt.image && blurred && _ambientArt.window) {
    // The page's colours turn with the hero's art rather than jumping.
    [UIView transitionWithView:_ambientArt
                      duration:0.35
                       options:UIViewAnimationOptionTransitionCrossDissolve |
                               UIViewAnimationOptionAllowUserInteraction
                    animations:^{
                      _ambientArt.image = blurred;
                    }
                    completion:nil];
  } else {
    _ambientArt.image = blurred;
  }
  [self publishArtWash];
  // The panel's band at the top: the wide art, or the cover's blur.
  [_inspector setArt:_heroArtIsCover ? blurred : image];
  [_ambientField setGameImage:image
                          key:image ? [NSString stringWithFormat:@"%08X-%d", _heroArtTitleId,
                                                                 _heroArtIsCover]
                                    : nil];
  [self layoutHeroArt];
  [self setNeedsLayout];
}

// The hero's title, line under it and art, for the last game played or the open page's game.
- (void)applyHeroGame:(XeniaIOSLauncherGameSnapshot*)latest {
  if (!latest) {
    _heroArtTitleId = 0;
    [self setHeroImage:nil isCover:NO];
    return;
  }
  _heroTitle.text = latest.title;
  if (_macChrome) {
    // "Continue Playing" names the last game played, not one the pointer is over.
    _heroCaption.hidden = latest != _heroGame;
    [self applyMacMiniBarGame:latest];
  }
  NSRelativeDateTimeFormatter* formatter = [[[NSRelativeDateTimeFormatter alloc] init] autorelease];
  formatter.unitsStyle = NSRelativeDateTimeFormatterUnitsStyleFull;
  // Under a minute (or a clock a little ahead) would read "in 0 seconds".
  NSDate* now = [NSDate date];
  NSString* when =
      !latest.lastPlayed ? nil
      : [now timeIntervalSinceDate:latest.lastPlayed] < 60.0
          ? NSLocalizedString(@"Played just now", @"launcher overlay view: Continue Playing")
          : [NSString stringWithFormat:NSLocalizedString(@"Played %@",
                                                         @"launcher overlay view: Continue "
                                                         @"Playing; %@ is like \"2 hours ago\""),
                                       [formatter localizedStringForDate:latest.lastPlayed
                                                          relativeToDate:now]];
  NSString* compat = latest.hasCompatInfo ? xe_compat_status_label(latest.compatStatus) : nil;
  _heroDetail.text = when && compat ? [NSString stringWithFormat:@"%@ · %@", when, compat]
                                    : (when ?: compat);
  _heroPlayButton.accessibilityLabel = [NSString
      stringWithFormat:NSLocalizedString(@"Play %@", @"launcher overlay view: accessibility "
                                                     @"label; %@ is the game"),
                       latest.title];
  if (_heroArtTitleId != latest.titleId) {
    _heroArtTitleId = latest.titleId;
    // The wide background art, else the cover, else the game's own icon (decoded on the way when
    // it isn't yet: decodeIconForGame: shows it then).
    NSArray* cached = [_heroArtCache objectForKey:@(latest.titleId)];
    UIImage* background = nil;
    UIImage* cover = nil;
    if (cached) {
      background = [cached[2] boolValue] ? nil : cached[0];
      cover = [cached[2] boolValue] ? cached[0] : nil;
    } else {
      background = xe_cached_game_background_art(latest.titleId);
      cover = background ? nil : xe_cached_game_art(latest.titleId);
    }
    UIImage* icon = background || cover ? nil : [self heroIconForGame:latest];
    [self setHeroImage:background ?: (cover ?: icon)
               isCover:background == nil
                isIcon:icon != nil
               blurred:cached ? cached[1] : nil];
    if (_heroArtCache && !cached && (background || cover) && _heroArt.image) {
      UIImage* blurred = _heroArtIsCover ? _heroArt.image : _ambientArt.image;
      if (blurred) {
        [_heroArtCache setObject:@[ background ?: cover, blurred, @(background == nil) ]
                          forKey:@(latest.titleId)];
      }
    }
    if (latest.supportsRemoteArt && !background) {
      const uint32_t title_id = latest.titleId;
      // Art that arrives replaces the icon.
      xe_fetch_game_background_art(title_id, ^(UIImage* image) {
        if (image && self->_heroArtTitleId == title_id) {
          [self setHeroImage:image isCover:NO];
        } else if (!image && self->_heroArtTitleId == title_id &&
                   (!self->_heroArt.image || self->_heroArtIsIcon)) {
          xe_fetch_game_art(title_id, ^(UIImage* cover) {
            if (cover && self->_heroArtTitleId == title_id &&
                (!self->_heroArt.image || self->_heroArtIsIcon)) {
              [self setHeroImage:cover isCover:YES];
            }
          });
        }
      });
    }
  }
  [self setNeedsLayout];
}

// The game the hero shows: the open page's, else (on a Mac) the one it follows, else the last
// one played. A refresh while a page is open replaces the snapshots, so a game no longer in the
// list is found again by title.
- (NSUInteger)heroGameIndex {
  XeniaIOSLauncherGameSnapshot* game =
      _detailGame ?: (_macChrome ? (_shownHeroGame ?: _heroGame) : _heroGame);
  if (!game) {
    return NSNotFound;
  }
  const NSUInteger index = [_games indexOfObjectIdenticalTo:game];
  if (index != NSNotFound) {
    return index;
  }
  return [_games indexOfObjectPassingTest:^BOOL(XeniaIOSLauncherGameSnapshot* other, NSUInteger,
                                                BOOL*) {
    return xe_snapshot_same_game(other, game);
  }];
}

- (void)heroTouchLayoutTapped:(UIButton*)__unused sender {
  const NSUInteger index = [self heroGameIndex];
  if (index != NSNotFound && _touchLayoutHandler) {
    _touchLayoutHandler(index);
  }
}

- (void)heroGameSettingsTapped:(UIButton*)__unused sender {
  const NSUInteger index = [self heroGameIndex];
  if (index != NSNotFound && _gameSettingsHandler) {
    _gameSettingsHandler(index);
  }
}

- (void)detailCloseTapped:(UIButton*)__unused sender {
  [self hideGameDetailAnimated:YES];
}

#pragma mark - Game page in place

// Phones, either way up; an iPad keeps the page as a sheet.
- (BOOL)canShowGameDetailInPlace {
  // A Mac's game panel is the page in place; Game Page opens as a sheet.
  if (_inspector) {
    return NO;
  }
  const CGSize size = self.bounds.size;
  return self.window && MIN(size.width, size.height) < 500.0;
}

- (BOOL)showsGameDetail {
  return _detailGame != nil;
}

- (NSArray<UIView*>*)gameDetailForegroundViews {
  NSMutableArray<UIView*>* views = [NSMutableArray arrayWithObject:_heroText];
  if (_detailRows) {
    [views addObject:_detailRows];
  }
  [views addObject:_detailCloseButton];
  return views;
}

// What changes between the Library and a game's page; everything else stays where it is.
- (void)applyDetailState:(BOOL)detail {
  _heroCaption.hidden = detail || !_heroGame;
  _heroDetail.hidden = detail;
  _heroCaption.alpha = _heroCaption.hidden ? 0.0 : 1.0;
  _heroDetail.alpha = detail ? 0.0 : 1.0;
  _heroMoreButton.hidden = detail;
  _heroMoreButton.alpha = detail ? 0.0 : 1.0;
  const BOOL game_buttons = detail && _detailGame.titleId != 0;
  _heroTouchButton.hidden = !game_buttons;
  _heroSettingsButton.hidden = !game_buttons;
  _heroTouchButton.alpha = game_buttons ? 1.0 : 0.0;
  _heroSettingsButton.alpha = game_buttons ? 1.0 : 0.0;
  // Compatibility is the first row under Play, where it reads as what it is; a line over the
  // art was neither legible nor recognisable.
  _heroCompatButton.hidden = YES;
  _heroCompatButton.alpha = 0.0;
  [self placeHeroCompatButton];
  // Title straight onto the buttons once the lines between them have gone.
  [_heroText setCustomSpacing:detail ? 16.0 : UIStackViewSpacingUseDefault
                    afterView:_heroTitle];

  _libraryLabel.alpha = detail ? 0.0 : 1.0;
  _headerActions.alpha = detail ? 0.0 : 1.0;
  _headerActions.transform = detail ? CGAffineTransformMakeTranslation(-24.0, 0.0)
                                    : CGAffineTransformIdentity;
  _headerActions.userInteractionEnabled = !detail;
  _sideRail.alpha = detail ? 0.0 : 1.0;
  _sideRail.userInteractionEnabled = !detail;
  _headerView.passesTouchesThrough = detail;
  _detailCloseButton.alpha = detail ? 1.0 : 0.0;
  _detailCloseButton.transform =
      detail ? CGAffineTransformIdentity : CGAffineTransformMakeScale(0.8, 0.8);
  const BOOL more = detail && _detailMoreButton.menu.children.count > 0;
  _detailMoreButton.alpha = more ? 1.0 : 0.0;
  _detailMoreButton.transform =
      more ? CGAffineTransformIdentity : CGAffineTransformMakeScale(0.8, 0.8);

  // The grid gives way toward the art and the rows come in from the far side: from the right
  // beside the art, from below under it.
  _gamesCollectionView.alpha = detail ? 0.0 : 1.0;
  _gamesCollectionView.transform = !detail       ? CGAffineTransformIdentity
                                   : _sideLayout ? CGAffineTransformMakeTranslation(-40.0, 0.0)
                                                 : CGAffineTransformMakeTranslation(0.0, 40.0);
  _detailRows.alpha = detail ? 1.0 : 0.0;
  _detailRows.transform = detail ? CGAffineTransformIdentity : [self detailRowsAwayTransform];
}

- (CGAffineTransform)detailRowsAwayTransform {
  return _sideLayout ? CGAffineTransformMakeTranslation(56.0, 0.0)
                     : CGAffineTransformMakeTranslation(0.0, 56.0);
}

- (void)showGameDetailForGameIndex:(NSUInteger)gameIndex
                          rowsView:(UIView*)rowsView
                          moreMenu:(UIMenu*)moreMenu {
  if (gameIndex >= _games.count || !rowsView) {
    return;
  }
  XeniaIOSLauncherGameSnapshot* game = _games[gameIndex];
  if (_detailRows && _detailRows != rowsView) {
    [_detailRows removeFromSuperview];
    [_detailRows release];
    _detailRows = nil;
  }
  // Upright with the grid scrolled past the art, the art isn't on screen to turn into the page;
  // it fades in at the top instead.
  const BOOL hero_on_screen =
      _sideLayout || !_heroGame ||
      CGRectGetMaxY([_heroView convertRect:_heroView.bounds toView:self]) > 120.0;
  const BOOL had_hero = _heroGame != nil && hero_on_screen;
  const BOOL other_game = _detailGame ? _detailGame != game : _heroGame != game;
  [_detailGame release];
  _detailGame = [game retain];
  _detailRows = [rowsView retain];
  [self insertSubview:_detailRows aboveSubview:_gamesCollectionView];
  __unsafe_unretained XeniaIOSLauncherOverlayView* unsafe_self = self;
  xe_update_compat_capsule(_heroCompatButton, game.hasCompatInfo ? game.compatStatus : nil,
                           game.compatPerf, game.compatNotes, ^{
                             const NSUInteger index = [unsafe_self heroGameIndex];
                             if (index != NSNotFound && unsafe_self->_compatibilityHandler) {
                               unsafe_self->_compatibilityHandler(index);
                             }
                           });
  _detailMoreButton.menu = moreMenu;
  _detailCloseButton.hidden = NO;
  _detailMoreButton.hidden = moreMenu.children.count == 0;

  // Start from where the Library is, with the rows waiting off to the right.
  [UIView performWithoutAnimation:^{
    [self applyDetailState:NO];
    if (!had_hero) {
      // No art yet: it fades in with this game rather than sliding in.
      [self applyHeroGame:game];
      _heroView.alpha = 0.0;
    }
    [self setNeedsLayout];
    [self layoutIfNeeded];
  }];
  if (other_game && had_hero) {
    // The art and title turn to this game in place.
    [self crossfadeHeroToGame:game];
  }
  // The grid leaves first, so the rows never come in over it.
  [UIView animateWithDuration:0.16
                        delay:0.0
                      options:UIViewAnimationOptionCurveEaseIn |
                              UIViewAnimationOptionBeginFromCurrentState
                   animations:^{
                     _gamesCollectionView.alpha = 0.0;
                   }
                   completion:nil];
  UIViewPropertyAnimator* animator =
      [[[UIViewPropertyAnimator alloc] initWithDuration:0.5
                                           dampingRatio:0.88
                                             animations:^{
                                               [self applyDetailState:YES];
                                               _heroView.alpha = 1.0;
                                               [_heroText layoutIfNeeded];
                                               [self layoutIfNeeded];
                                             }] autorelease];
  [animator addCompletion:^(UIViewAnimatingPosition position) {
    if (position == UIViewAnimatingPositionEnd && _detailGame) {
      _gamesCollectionView.hidden = YES;
      UIAccessibilityPostNotification(UIAccessibilityScreenChangedNotification, _heroTitle);
    }
  }];
  [animator startAnimationAfterDelay:0.06];
}

- (void)hideGameDetailAnimated:(BOOL)animated {
  if (!_detailGame) {
    return;
  }
  XeniaIOSLauncherGameSnapshot* shown = [[_detailGame retain] autorelease];
  [_detailGame release];
  _detailGame = nil;
  // -updateHero skipped this while the page was open.
  [_shownHeroGame release];
  _shownHeroGame = [[self wantedHeroGame] retain];
  UIView* rows = [[_detailRows retain] autorelease];
  [_detailRows release];
  _detailRows = nil;
  _gamesCollectionView.hidden = NO;
  _detailClosing = YES;
  // Upright with the grid scrolled past where the art sits in it, the art fades out at the top
  // rather than dropping back into the grid off screen.
  const BOOL art_returns_on_screen =
      _sideLayout || _gamesCollectionView.contentOffset.y <=
                         -_gamesCollectionView.contentInset.top + 1.0;
  void (^finish)(void) = ^{
    // Upright, the art goes back into the grid, in the place it now covers.
    _detailClosing = NO;
    [UIView performWithoutAnimation:^{
      [self setNeedsLayout];
      [self layoutIfNeeded];
    }];
    [rows removeFromSuperview];
    _detailCloseButton.hidden = YES;
    _detailMoreButton.hidden = YES;
    _detailMoreButton.menu = nil;
    if (_gameDetailClosedHandler) {
      _gameDetailClosedHandler();
    }
  };
  // The rows keep sliding with the state below until they are gone.
  UIView* detail_rows = rows;
  void (^back)(void) = ^{
    [self applyDetailState:NO];
    detail_rows.alpha = 0.0;
    detail_rows.transform = [self detailRowsAwayTransform];
    if (!_heroGame || !art_returns_on_screen) {
      _heroView.alpha = 0.0;
    }
    [self setNeedsLayout];
    [_heroText layoutIfNeeded];
    [self layoutIfNeeded];
  };
  if (!animated) {
    back();
    _heroView.alpha = 1.0;
    [self applyHeroGame:_heroGame];
    finish();
    return;
  }
  if (_heroGame && _heroGame != shown) {
    [self crossfadeHeroToGame:_heroGame];
  }
  // The rows leave first, so they never sit over the grid coming back.
  [UIView animateWithDuration:0.16
                        delay:0.0
                      options:UIViewAnimationOptionCurveEaseIn |
                              UIViewAnimationOptionBeginFromCurrentState
                   animations:^{
                     detail_rows.alpha = 0.0;
                     detail_rows.transform = [self detailRowsAwayTransform];
                   }
                   completion:nil];
  UIViewPropertyAnimator* animator =
      [[[UIViewPropertyAnimator alloc] initWithDuration:0.45 dampingRatio:0.92 animations:back]
          autorelease];
  [animator addCompletion:^(UIViewAnimatingPosition __unused position) {
    _heroView.alpha = 1.0;
    if (!_heroGame) {
      [self applyHeroGame:nil];
    }
    finish();
    UIAccessibilityPostNotification(UIAccessibilityScreenChangedNotification, _libraryLabel);
  }];
  [animator startAnimationAfterDelay:0.08];
}

// The art and text turn to another game in place. A snapshot of the old ones fades out over the
// new: a cross-dissolve transition on the hero itself froze half-way when layout swapped the
// hero's mask and scrim during it, leaving both games' text on screen. The snapshot is removed
// when the fade ends, by the next fade, or after a deadline, whichever comes first.
- (void)crossfadeHeroToGame:(XeniaIOSLauncherGameSnapshot*)game {
  [self removeHeroFadeSnapshot];
  UIView* snapshot = _heroView.window ? [_heroView snapshotViewAfterScreenUpdates:NO] : nil;
  if (snapshot) {
    snapshot.frame = _heroView.frame;
    snapshot.userInteractionEnabled = NO;
    [_heroView.superview insertSubview:snapshot aboveSubview:_heroView];
    _heroFadeSnapshot = [snapshot retain];
  }
  [self applyHeroGame:game];
  if (!snapshot) {
    return;
  }
  [UIView animateWithDuration:0.3
      delay:0.0
      options:UIViewAnimationOptionAllowUserInteraction | UIViewAnimationOptionCurveEaseInOut
      animations:^{
        snapshot.alpha = 0.0;
      }
      completion:^(BOOL __unused finished) {
        if (_heroFadeSnapshot == snapshot) {
          [self removeHeroFadeSnapshot];
        }
      }];
  [snapshot retain];
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.6 * NSEC_PER_SEC)),
                 dispatch_get_main_queue(), ^{
                   if (_heroFadeSnapshot == snapshot) {
                     [self removeHeroFadeSnapshot];
                   }
                   [snapshot release];
                 });
}

- (void)removeHeroFadeSnapshot {
  [_heroFadeSnapshot.layer removeAllAnimations];
  [_heroFadeSnapshot removeFromSuperview];
  [_heroFadeSnapshot release];
  _heroFadeSnapshot = nil;
}

- (void)heroPlayTapped:(UIButton*)__unused sender {
  const NSUInteger index = [self heroGameIndex];
  if (index != NSNotFound && _actionsEnabled && _gameLaunchedHandler) {
    _gameLaunchedHandler(index);
  }
}

- (void)heroMoreTapped:(UIButton*)__unused sender {
  const NSUInteger index = [self heroGameIndex];
  if (index != NSNotFound && _gameActionsHandler) {
    _gameActionsHandler(index);
  }
}

#pragma mark - The banner's slim bar and the grid's title (Mac)

- (void)updateMacShelf {
  if (!_macShelfHeader) {
    return;
  }
  const NSUInteger count = _shownGames.count;
  _macShelfCount.text =
      count == 1 ? NSLocalizedString(@"1 game", @"launcher overlay view: grid count (Mac)")
                 : [NSString stringWithFormat:NSLocalizedString(
                                                  @"%lu games",
                                                  @"launcher overlay view: grid count (Mac); %lu "
                                                  @"is a number"),
                                              (unsigned long)count];
  const BOOL hidden = _games.count == 0;
  if (_macShelfHeader.hidden != hidden) {
    _macShelfHeader.hidden = hidden;
    [self setNeedsLayout];
  }
}

- (void)buildMacMiniBar {
  UIVisualEffectView* bar = [[UIVisualEffectView alloc]
      initWithEffect:[UIBlurEffect effectWithStyle:UIBlurEffectStyleSystemChromeMaterial]];
  bar.alpha = 0.0;
  bar.hidden = YES;
  UIView* line = [[[UIView alloc] init] autorelease];
  line.backgroundColor = [UIColor separatorColor];
  line.translatesAutoresizingMaskIntoConstraints = NO;
  [bar.contentView addSubview:line];
  _macMiniCover = [[UIImageView alloc] init];
  _macMiniCover.contentMode = UIViewContentModeScaleAspectFill;
  _macMiniCover.clipsToBounds = YES;
  _macMiniCover.layer.cornerRadius = 4.0;
  _macMiniCover.translatesAutoresizingMaskIntoConstraints = NO;
  _macMiniTitle = [[UILabel alloc] init];
  _macMiniTitle.font = xe_text_style_font(UIFontTextStyleHeadline);
  _macMiniTitle.textColor = [XeniaTheme textPrimary];
  _macMiniDetail = [[UILabel alloc] init];
  _macMiniDetail.font = xe_text_style_font(UIFontTextStyleCaption1);
  _macMiniDetail.textColor = [XeniaTheme textSecondary];
  UIStackView* text =
      [[[UIStackView alloc] initWithArrangedSubviews:@[ _macMiniTitle, _macMiniDetail ]]
          autorelease];
  text.axis = UILayoutConstraintAxisVertical;
  text.spacing = 1.0;
  [text setContentCompressionResistancePriority:UILayoutPriorityDefaultLow
                                        forAxis:UILayoutConstraintAxisHorizontal];
  UIButton* play = [UIButton buttonWithType:UIButtonTypeSystem];
  play.configuration = _heroPlayButton.configuration;
  [play addTarget:self
                action:@selector(heroPlayTapped:)
      forControlEvents:UIControlEventTouchUpInside];
  UIButton* page = xe_mac_push_button(NSLocalizedString(@"Game Page", @"Library tile menu"),
                                      XEMacButtonRoleNormal, nil);
  [page addTarget:self
                action:@selector(heroMoreTapped:)
      forControlEvents:UIControlEventTouchUpInside];
  UIButton* settings =
      xe_mac_push_button(NSLocalizedString(@"Game Settings…", @"game page: button (Mac)"),
                         XEMacButtonRoleNormal, nil);
  [settings addTarget:self
                action:@selector(heroGameSettingsTapped:)
      forControlEvents:UIControlEventTouchUpInside];
  UIView* spacer = [[[UIView alloc] init] autorelease];
  [spacer setContentHuggingPriority:UILayoutPriorityDefaultLow
                            forAxis:UILayoutConstraintAxisHorizontal];
  UIStackView* row = [[[UIStackView alloc]
      initWithArrangedSubviews:@[ _macMiniCover, text, spacer, play, page, settings ]] autorelease];
  row.axis = UILayoutConstraintAxisHorizontal;
  row.alignment = UIStackViewAlignmentCenter;
  row.spacing = kXEMacButtonSpacing;
  [row setCustomSpacing:14.0 afterView:_macMiniCover];
  row.translatesAutoresizingMaskIntoConstraints = NO;
  [bar.contentView addSubview:row];
  [NSLayoutConstraint activateConstraints:@[
    [_macMiniCover.heightAnchor constraintEqualToConstant:40.0],
    [_macMiniCover.widthAnchor constraintEqualToConstant:floor(40.0 / kCoverAspect)],
    [row.leadingAnchor constraintEqualToAnchor:bar.contentView.leadingAnchor
                                      constant:XELibraryMargin()],
    [row.trailingAnchor constraintEqualToAnchor:bar.contentView.trailingAnchor
                                       constant:-XELibraryMargin()],
    [row.centerYAnchor constraintEqualToAnchor:bar.contentView.centerYAnchor],
    [line.leadingAnchor constraintEqualToAnchor:bar.contentView.leadingAnchor],
    [line.trailingAnchor constraintEqualToAnchor:bar.contentView.trailingAnchor],
    [line.bottomAnchor constraintEqualToAnchor:bar.contentView.bottomAnchor],
    [line.heightAnchor constraintEqualToConstant:0.5],
  ]];
  _macMiniBar = bar;
  [self addSubview:_macMiniBar];
}

- (void)applyMacMiniBarGame:(XeniaIOSLauncherGameSnapshot*)game {
  if (!_macMiniBar) {
    return;
  }
  _macMiniTitle.text = game.title;
  _macMiniDetail.text =
      game.hasCompatInfo ? xe_compat_status_label(game.compatStatus) : nil;
  _macMiniCover.image = xe_cached_game_art(game.titleId) ?: [self heroIconForGame:game];
}

// Under the toolbar, over the grid: the banner's game once its banner has scrolled away.
- (void)layoutMacMiniBarBelow:(CGFloat)top {
  if (!_macChrome) {
    return;
  }
  if (!_macMiniBar) {
    [self buildMacMiniBar];
    if (_shownHeroGame) {
      [self applyMacMiniBarGame:_shownHeroGame];
    }
  }
  _macMiniBar.frame = CGRectMake(0.0, top, self.bounds.size.width, kMacMiniBarHeight);
  [self bringSubviewToFront:_macMiniBar];
  [self updateMacMiniBar];
}

// The banner shrinks into the bar: the bar fades in over the last stretch of the banner, and the
// banner's text fades out under it.
- (void)updateMacMiniBar {
  if (!_macMiniBar) {
    return;
  }
  CGFloat progress = 0.0;
  if (!_heroView.hidden && _macHeroHeight > 0.0 && !_detailGame) {
    const CGFloat scrolled =
        _gamesCollectionView.contentOffset.y + _gamesCollectionView.contentInset.top;
    const CGFloat collapse_at = _macHeroHeight - kMacMiniBarHeight;
    progress = MIN(MAX((scrolled - (collapse_at - kMacMiniBarHeight)) / kMacMiniBarHeight, 0.0),
                   1.0);
  }
  _macMiniBar.alpha = progress;
  _macMiniBar.hidden = progress <= 0.0;
  _heroText.alpha = 1.0 - progress;
}

#pragma mark - Search and sort

- (void)updateSortMenu {
  NSArray<NSString*>* titles = @[
    NSLocalizedString(@"Name", @"launcher overlay view: sort by name"),
    NSLocalizedString(@"Recently Played", @"launcher overlay view: sort by last played"),
  ];
  NSMutableArray<UIMenuElement*>* actions = [NSMutableArray array];
  // Not retained (MRC __block): the menu belongs to the overlay's own button.
  __block XeniaIOSLauncherOverlayView* owner = self;
  for (NSUInteger i = 0; i < titles.count; ++i) {
    UIAction* action = [UIAction actionWithTitle:titles[i]
                                           image:nil
                                      identifier:nil
                                         handler:^(__unused UIAction* a) {
                                           [owner setSortMode:static_cast<NSInteger>(i)];
                                         }];
    action.state = static_cast<NSInteger>(i) == _sortMode ? UIMenuElementStateOn
                                                          : UIMenuElementStateOff;
    [actions addObject:action];
  }
  _sortButton.menu = [UIMenu menuWithTitle:NSLocalizedString(@"Sort By",
                                                             @"launcher overlay view: sort menu")
                                  children:actions];
  _sortBarItem.menu = _sortButton.menu;
  NSString* current = titles[static_cast<NSUInteger>(
      MIN(MAX(_sortMode, (NSInteger)0), (NSInteger)titles.count - 1))];
  _sortButton.accessibilityValue = current;
  // A Mac's toolbar names the order it shows.
  _sortBarItem.title = [NSString
      stringWithFormat:NSLocalizedString(@"Sort: %@", @"launcher overlay view: toolbar sort menu "
                                                      @"(Mac); %@ is Name or Recently Played"),
                       current];
}

- (void)setSortMode:(NSInteger)mode {
  if (mode == _sortMode) {
    return;
  }
  _sortMode = mode;
  [[NSUserDefaults standardUserDefaults] setInteger:mode forKey:kLibrarySortDefaultsKey];
  [self updateSortMenu];
  [self reloadShownGames];
}

- (void)searchChanged:(UITextField*)__unused field {
  NSString* query = [_searchField.text
      stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
  if ([query isEqualToString:_query]) {
    return;
  }
  [_query release];
  _query = [query copy];
  [self reloadShownGames];
}

- (void)updateSearchResultsForSearchController:(UISearchController*)searchController {
  NSString* query = [searchController.searchBar.text ?: @""
      stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
  if ([query isEqualToString:_query]) {
    return;
  }
  [_query release];
  _query = [query copy];
  [self reloadShownGames];
}

// The toolbar sends its items' actions to their target; the commands are the view controller's.
- (void)friendsBarItemTapped:(id)__unused sender {
  id target = [self targetForAction:@selector(friendsCommand:) withSender:self];
  [target friendsCommand:self];
}

- (void)publicGamesBarItemTapped:(id)__unused sender {
  id target = [self targetForAction:@selector(publicGamesCommand:) withSender:self];
  [target publicGamesCommand:self];
}

// A toolbar button: a symbol, with its name as the label Customize Toolbar and the tooltip show.
- (UIBarButtonItem*)newMacBarItem:(NSString*)symbol title:(NSString*)title action:(SEL)action {
  UIBarButtonItem* item = [[UIBarButtonItem alloc] initWithImage:[UIImage systemImageNamed:symbol]
                                                           style:UIBarButtonItemStylePlain
                                                          target:self
                                                          action:action];
  item.title = title;
  item.accessibilityLabel = title;
  return item;
}

- (UIMenu*)sortMenu {
  return _sortButton.menu;
}

- (void)installMacToolbarInNavigationItem:(UINavigationItem*)item {
  if (!_macChrome || _macSearch) {
    return;
  }
  item.title = NSLocalizedString(@"Library", @"launcher overlay view: label text");
  // The window's one page: no large title.
  item.largeTitleDisplayMode = UINavigationItemLargeTitleDisplayModeNever;

  _macSearch = [[UISearchController alloc] initWithSearchResultsController:nil];
  _macSearch.searchResultsUpdater = self;
  _macSearch.obscuresBackgroundDuringPresentation = NO;
  _macSearch.hidesNavigationBarDuringPresentation = NO;
  _macSearch.searchBar.placeholder =
      NSLocalizedString(@"Search", @"launcher overlay view: search placeholder");
  item.searchController = _macSearch;
  item.preferredSearchBarPlacement = UINavigationItemSearchBarPlacementIntegrated;
  item.hidesSearchBarWhenScrolling = NO;

  // Sort and Add Games as text pull-downs.
  _sortBarItem = [[UIBarButtonItem alloc] initWithTitle:@""
                                                  style:UIBarButtonItemStylePlain
                                                 target:nil
                                                 action:nil];
  _sortBarItem.accessibilityLabel =
      NSLocalizedString(@"Sort By", @"launcher overlay view: sort menu");
  [self updateSortMenu];
  _addBarItem = [[UIBarButtonItem alloc]
      initWithTitle:NSLocalizedString(@"Add Games", @"launcher overlay view: user-visible text")
              style:UIBarButtonItemStylePlain
             target:nil
             action:nil];
  _addBarItem.menu = _addMenu;
  _settingsBarItem = [self
      newMacBarItem:@"gearshape"
              title:NSLocalizedString(@"Settings", @"launcher overlay view: user-visible text")
             action:@selector(settingsTapped:)];
  _profileBarItem =
      [self newMacBarItem:@"person.crop.circle"
                    title:NSLocalizedString(@"Profile", @"launcher overlay view: user-visible text")
                   action:@selector(profileTapped:)];
  [self applyMacProfileImage];
  // Public Games (the globe) and Friends, as the iOS Library has them. They run the view
  // controller's Window menu commands, which open the Mac sheets.
  _publicGamesBarItem = [self
      newMacBarItem:@"globe"
              title:NSLocalizedString(@"Public Games", @"launcher overlay view: toolbar button "
                                                       @"that opens Public Games (Mac)")
             action:@selector(publicGamesBarItemTapped:)];
  _friendsBarItem = [self
      newMacBarItem:@"person.2"
              title:NSLocalizedString(@"Friends", @"launcher overlay view: toolbar button that "
                                                  @"opens the Online panel (Mac)")
             action:@selector(friendsBarItemTapped:)];
  // The game panel's button, as Finder's preview and Keynote's inspector have one (⌥⌘I).
  _inspectorBarItem = [self
      newMacBarItem:@"sidebar.right"
              title:NSLocalizedString(@"Game Panel", @"launcher overlay view: toolbar button that "
                                                     @"shows or hides the game panel (Mac)")
             action:@selector(toggleInspectorTapped:)];
  _inspectorBarItem.selected = _inspectorShown;
  // Right to left: the panel's button at the window's edge, over the panel; then the profile.
  item.rightBarButtonItems =
      _inspector ? @[
        _inspectorBarItem, _profileBarItem, _settingsBarItem, _friendsBarItem, _publicGamesBarItem,
        _addBarItem, _sortBarItem
      ]
                 : @[
                     _profileBarItem, _settingsBarItem, _friendsBarItem, _publicGamesBarItem,
                     _addBarItem, _sortBarItem
                   ];
  [self applyActionsEnabledState];
}

// The toolbar's profile button shows the signed-in profile's picture (its initial without one).
- (void)setProfileGamertag:(NSString*)gamertag {
  if ((gamertag == _macProfileGamertag) || [gamertag isEqualToString:_macProfileGamertag]) {
    return;
  }
  [_macProfileGamertag release];
  _macProfileGamertag = [gamertag copy];
  [self applyMacProfileImage];
}

- (void)applyMacProfileImage {
  if (!_profileBarItem) {
    return;
  }
  _profileBarItem.image =
      _macProfileGamertag.length
          ? [xe_profile_avatar_image(_macProfileGamertag, YES, 24.0)
                imageWithRenderingMode:UIImageRenderingModeAlwaysOriginal]
          : [UIImage systemImageNamed:@"person.crop.circle"];
}

- (BOOL)textFieldShouldReturn:(UITextField*)textField {
  [textField resignFirstResponder];
  return NO;
}

#pragma mark - Keyboard

- (void)keyboardWillChangeFrame:(NSNotification*)notification {
  if (!self.window) {
    return;
  }
  const CGRect frame =
      [self convertRect:[notification.userInfo[UIKeyboardFrameEndUserInfoKey] CGRectValue]
               fromView:nil];
  const CGFloat overlap = MAX(0.0, CGRectGetMaxY(self.bounds) - CGRectGetMinY(frame));
  if (overlap == _keyboardOverlap) {
    return;
  }
  _keyboardOverlap = overlap;
  [self setNeedsLayout];
  [self layoutIfNeeded];
  if (overlap == 0.0) {
    // Back inside the list's range: typing can leave it scrolled past either end.
    UIScrollView* grid = _gamesCollectionView;
    const CGFloat min_y = -grid.contentInset.top;
    const CGFloat max_y = MAX(min_y, grid.contentSize.height + grid.contentInset.bottom -
                                         CGRectGetHeight(grid.bounds));
    const CGFloat y = MIN(MAX(grid.contentOffset.y, min_y), max_y);
    if (y != grid.contentOffset.y) {
      [grid setContentOffset:CGPointMake(grid.contentOffset.x, y) animated:YES];
    }
  }
}

// Searching upright, the search row moves up under the header so the matches show above the keys.
- (void)keyboardDidShow:(NSNotification*)__unused notification {
  if (!_searchField.isFirstResponder || _searchRow.superview != _topInfoStack) {
    return;
  }
  UIScrollView* grid = _gamesCollectionView;
  const CGFloat row_top =
      CGRectGetMinY([_searchRow convertRect:_searchRow.bounds toView:grid]);
  const CGFloat header_bottom = CGRectGetMaxY(_headerView.frame) - CGRectGetMinY(grid.frame);
  const CGFloat y = MAX(row_top - header_bottom - 8.0, -grid.contentInset.top);
  // After UIKit's own keyboard adjustment, which runs once this notification has been handled.
  dispatch_async(dispatch_get_main_queue(), ^{
    [grid setContentOffset:CGPointMake(grid.contentOffset.x, y) animated:YES];
  });
}

// The games to show from `games`: the search's matches, in the chosen order.
- (NSArray<XeniaIOSLauncherGameSnapshot*>*)shownGamesFrom:
    (NSArray<XeniaIOSLauncherGameSnapshot*>*)games {
  NSArray<XeniaIOSLauncherGameSnapshot*>* shown = games ?: @[];
  if (_query.length) {
    shown = [shown filteredArrayUsingPredicate:[NSPredicate predicateWithBlock:^BOOL(
                                                   XeniaIOSLauncherGameSnapshot* game,
                                                   __unused NSDictionary* bindings) {
                     return [game.title rangeOfString:_query
                                              options:NSCaseInsensitiveSearch |
                                                      NSDiacriticInsensitiveSearch]
                                .location != NSNotFound;
                   }]];
  }
  if (_sortMode == 1) {
    // Most recent first; games never played keep their order after them.
    shown = [shown sortedArrayWithOptions:NSSortStable
                          usingComparator:^NSComparisonResult(XeniaIOSLauncherGameSnapshot* a,
                                                              XeniaIOSLauncherGameSnapshot* b) {
                            if (a.lastPlayed && b.lastPlayed) {
                              return [b.lastPlayed compare:a.lastPlayed];
                            }
                            if (a.lastPlayed || b.lastPlayed) {
                              return a.lastPlayed ? NSOrderedAscending : NSOrderedDescending;
                            }
                            return NSOrderedSame;
                          }];
  }
  return shown;
}

- (void)updateSearchPlaceholder {
  // The header's field is narrow beside the title; the count would be cut off at larger sizes.
  _searchField.placeholder =
      _sideLayout ? NSLocalizedString(@"Search", @"launcher overlay view: search placeholder")
      : _games.count == 1
          ? NSLocalizedString(@"Search 1 Game", @"launcher overlay view: search placeholder")
          : [NSString stringWithFormat:NSLocalizedString(@"Search %lu Games",
                                                         @"launcher overlay view: search "
                                                         @"placeholder; %lu is the game count"),
                                       (unsigned long)_games.count];
}

- (void)reloadShownGames {
  // A Mac's panel stays on its game while a search narrows the grid, if the game is still in it;
  // else it goes to the first game shown.
  XeniaIOSLauncherGameSnapshot* selected =
      _inspector ? [[self gameAtItem:_focusedGameIndex] retain] : nil;
  [_shownGames release];
  _shownGames = [[self shownGamesFrom:_games] copy];
  if (_inspector) {
    _inspectorPreviewItem = -1;
    const NSUInteger index = selected ? [_shownGames indexOfObjectIdenticalTo:selected]
                                      : NSNotFound;
    if (index != NSNotFound) {
      _focusedGameIndex = NSInteger(index) + [self gameItemOffset];
    } else if (_shownGames.count) {
      _focusedGameIndex = [self gameItemOffset];
    }
    [selected release];
  }
  if (_focusedGameIndex >= [self libraryItemCount]) {
    _focusedGameIndex = [self libraryItemCount] > 0 ? 0 : -1;
  }
  [_gamesCollectionView reloadData];
  [self updateMacShelf];
  if (_inspector) {
    [self followHero];
  }
}

- (void)dealloc {
  [[NSNotificationCenter defaultCenter] removeObserver:self];
  [_tileMenu release];
  [_gameMenuProvider release];
  [_tilePickedHandler release];
  _emptyStateProxy.owner = nil;
  [_emptyStateProxy release];
  [_pendingArtLoads release];
  [_pendingIconDecodes release];
  [_heroIcons release];
  [_openStikDebugHandler release];
  [_headerOverArtChangedHandler release];
  [_games release];
  [_gamesCollectionView release];
  [_settingsHandler release];
  [_profileHandler release];
  [_importHandler release];
  [_addMenu release];
  [_gameLaunchedHandler release];
  [_gameSettingsHandler release];
  [_touchLayoutHandler release];
  [_compatibilityHandler release];
  [_headerView release];
  [_headerBackdrop release];
  [_headerActions release];
  [_headerCapsule release];
  [_headerCapsuleStack release];
  [_headerCapsuleHeight release];
  [_publicGamesButton release];
  [_sideRail release];
  [_searchRow release];
  [_searchField release];
  _macSearch.searchResultsUpdater = nil;
  [_macSearch release];
  [_sortBarItem release];
  [_addBarItem release];
  [_settingsBarItem release];
  [_profileBarItem release];
  [_publicGamesBarItem release];
  [_friendsBarItem release];
  [_sortButton release];
  [_searchWidth release];
  [_searchMinWidth release];
  [_topInfoLeading release];
  [_topInfoTrailing release];
  [_heroTextTrailing release];
  [_heroView release];
  [_heroArt release];
  [self removeHeroFadeSnapshot];
  [_heroScrim release];
  [_heroCover release];
  [_ambientArt release];
  [_ambientDim release];
  [_ambientField release];
  [_heroTopScrim release];
  [_heroText release];
  [_heroCaption release];
  [_heroTitle release];
  [_heroDetail release];
  [_heroPlayButton release];
  [_heroMoreButton release];
  [_heroTextLeading release];
  [_heroTextBottom release];
  [NSObject cancelPreviousPerformRequestsWithTarget:self];
  [_heroGame release];
  [_shownHeroGame release];
  [_heroArtCache release];
  [_heroArtLoading release];
  [_heroMacSettingsButton release];
  [_heroMacPageButton release];
  [_macMiniBar release];
  [_macMiniCover release];
  [_macMiniTitle release];
  [_macMiniDetail release];
  [_macShelfHeader release];
  [_macShelfCount release];
  [_macProfileGamertag release];
  [_inspector release];
  [_inspectorContentGame release];
  [_inspectorBarItem release];
  [_inspectorContentHandler release];
  [_inspectorMenuProvider release];
  [_inspectorDiscMenuProvider release];
  [_patchChipsLoader release];
  [_patchChips release];
  [_patchChipsLoading release];
  if (_patchChipsQueue) {
    dispatch_release(_patchChipsQueue);
  }
  [_detailGame release];
  [_detailRows release];
  [_onlineButton release];
  [_detailCloseButton release];
  [_detailMoreButton release];
  [_heroTouchButton release];
  [_heroSettingsButton release];
  [_heroCompatButton release];
  [_gameDetailClosedHandler release];
  [_shownGames release];
  [_query release];
  [_gameActionsHandler release];
  [_settingsButton release];
  [_profileButton release];
  [_openGameButton release];
  [_dashboardHandler release];
  [_dashboardTiles release];
  [_dashboardSystemSoftwareHandler release];
  [_jitWarningCard release];
  [_jitStatusIcon release];
  [_jitTitleLabel release];
  [_jitStatusLabel release];
  [_jitOpenButton release];
  [_memoryWarningCard release];
  [_zarSuggestionCard release];
  [_zarSuggestionTitle release];
  [_zarSuggestionDetail release];
  [_zarSuggestionHandler release];
  [_zarSuggestionDismissHandler release];
  [_memoryStatusIcon release];
  [_memoryStatusLabel release];
  [_libraryLabel release];
  [_topInfoStack release];
  [_noticeGroup release];
  [_noticeSeparators release];
  [super dealloc];
}

#pragma mark - Button actions (forward to handlers)

- (void)settingsTapped:(UIButton*)__unused sender {
  if (_settingsHandler) {
    _settingsHandler();
  }
}

- (void)profileTapped:(UIButton*)__unused sender {
  if (_profileHandler) {
    _profileHandler();
  }
}

- (void)importTapped:(UIButton*)__unused sender {
  if (_importHandler) {
    _importHandler();
  }
}

// The empty library's button: the dashboard games use, which is the first, or its setup.
- (void)dashboardTapped:(UIButton*)__unused sender {
  [self openDashboardTile:_dashboardTiles.firstObject];
}

- (void)openDashboardTile:(XeniaIOSDashboardTile*)tile {
  if (_dashboardHandler) {
    _dashboardHandler(tile.dashboardPath);
  }
}

- (void)setDashboardTiles:(NSArray<XeniaIOSDashboardTile*>*)tiles {
  const NSInteger oldOffset = [self gameItemOffset];
  const BOOL wasInstalled = _dashboardTiles.count > 0;
  [_dashboardTiles release];
  _dashboardTiles = [tiles copy];
  const NSInteger newOffset = [self gameItemOffset];
  if (!newOffset) {
    if (wasInstalled != (_dashboardTiles.count > 0)) {
      _gamesCollectionView.backgroundView = nil;
      [self updateEmptyState];
    }
    return;
  }
  if (oldOffset != newOffset) {
    // A tile came or went, and the games' items moved with it: the focus stays on its game.
    if (_focusedGameIndex >= oldOffset) {
      _focusedGameIndex += newOffset - oldOffset;
    } else if (_focusedGameIndex >= newOffset) {
      _focusedGameIndex = newOffset - 1;
    }
    [_gamesCollectionView reloadData];
    return;
  }
  NSMutableArray<NSIndexPath*>* tilePaths = [NSMutableArray array];
  for (NSInteger item = 0; item < newOffset; ++item) {
    [tilePaths addObject:[NSIndexPath indexPathForItem:item inSection:0]];
  }
  [_gamesCollectionView reconfigureItemsAtIndexPaths:tilePaths];
}

#pragma mark - Library items

// The Dashboard tiles lead the grid while the library has games and no search
// is narrowing it, so the games' items come after them: one tile for each
// installed dashboard, or one that sets the dashboard up.
- (NSInteger)gameItemOffsetFor:(NSArray<XeniaIOSLauncherGameSnapshot*>*)games {
  if (games.count == 0 || _query.length != 0) {
    return 0;
  }
  return std::max<NSInteger>(1, static_cast<NSInteger>(_dashboardTiles.count));
}

- (NSInteger)gameItemOffset {
  return [self gameItemOffsetFor:_games];
}

- (NSInteger)libraryItemCount {
  return static_cast<NSInteger>(_shownGames.count) + [self gameItemOffset];
}

- (BOOL)isDashboardItem:(NSInteger)item {
  return item >= 0 && item < [self gameItemOffset];
}

// The dashboard a Dashboard tile's item shows: nil for the tile that sets it up.
- (XeniaIOSDashboardTile*)dashboardTileAtItem:(NSInteger)item {
  if (item < 0 || item >= static_cast<NSInteger>(_dashboardTiles.count)) {
    return nil;
  }
  return _dashboardTiles[static_cast<NSUInteger>(item)];
}

- (NSString*)dashboardPathForItem:(NSInteger)item {
  return [self isDashboardItem:item] ? [self dashboardTileAtItem:item].dashboardPath : nil;
}

// The game an item shows: nil for a Dashboard tile and past the end.
- (XeniaIOSLauncherGameSnapshot*)gameAtItem:(NSInteger)item {
  const NSInteger index = item - [self gameItemOffset];
  if (index < 0 || index >= static_cast<NSInteger>(_shownGames.count)) {
    return nil;
  }
  return _shownGames[static_cast<NSUInteger>(index)];
}

- (NSInteger)gameIndexForItem:(NSInteger)item {
  XeniaIOSLauncherGameSnapshot* game = [self gameAtItem:item];
  const NSUInteger index = game ? [_games indexOfObjectIdenticalTo:game] : NSNotFound;
  return index == NSNotFound ? -1 : static_cast<NSInteger>(index);
}

- (NSInteger)itemForGameIndex:(NSInteger)gameIndex {
  if (gameIndex < 0 || gameIndex >= static_cast<NSInteger>(_games.count)) {
    return -1;
  }
  const NSUInteger shown =
      [_shownGames indexOfObjectIdenticalTo:_games[static_cast<NSUInteger>(gameIndex)]];
  return shown == NSNotFound ? -1 : static_cast<NSInteger>(shown) + [self gameItemOffset];
}

- (void)configureDashboardCell:(XeniaGameTileCell*)cell item:(NSInteger)item {
  XeniaIOSDashboardTile* tile = [self dashboardTileAtItem:item];
  const BOOL installed = _dashboardTiles.count > 0;
  NSString* title =
      NSLocalizedString(@"Xbox 360 Dashboard", @"launcher overlay view: user-visible text");
  if (tile.version) {
    // Several dashboards are told apart by their version, which the art shows.
    title = [NSString
        stringWithFormat:NSLocalizedString(@"Xbox 360 Dashboard, version %@",
                                           @"launcher overlay view: accessibility label of a "
                                           @"Dashboard tile; %@ is like 2.0.17559.0"),
                         tile.version];
  }
  cell.representedTitleId = 0;
  // The full name doesn't fit under a cover; the art already says Xbox.
  cell.titleLabel.text =
      NSLocalizedString(@"Dashboard", @"launcher overlay view: the Xbox 360 Dashboard tile");
  cell.iconView.image = xe_dashboard_tile_art(tile);
  cell.contentTypePill.text = @"";
  cell.contentTypePill.hidden = YES;
  // Same form as a game's status: the dot says whether it's ready.
  cell.compatPill.attributedText = xe_status_text(
      installed
          ? NSLocalizedString(@"Ready", @"launcher overlay view: Dashboard tile status, once the "
                                        @"system software is installed")
          : NSLocalizedString(@"Not Set Up", @"launcher overlay view: Dashboard tile status, "
                                             @"before the system software is installed"),
      installed ? [XeniaTheme accent] : [XeniaTheme statusWarning]);
  cell.contentTypePill.backgroundColor = [UIColor clearColor];
  cell.contentTypePill.layer.borderColor = [UIColor clearColor].CGColor;
  cell.compatPill.hidden = NO;
  cell.controllerFocused =
      _focusedGameIndex == item &&
      ((_controllerNavigationEnabled && _libraryFocusActive) || _inspector != nil);
  cell.pointerOver = _inspector && _hoverItem == item;
  cell.accessibilityLabel = title;
  cell.accessibilityValue =
      installed ? nil
                : NSLocalizedString(@"Not set up", @"launcher overlay view: accessibility value");
  cell.accessibilityHint = installed
                               ? NSLocalizedString(@"Starts the Xbox 360 Dashboard.",
                                                   @"launcher overlay view: user-visible text")
                               : NSLocalizedString(@"Sets up the Xbox 360 Dashboard.",
                                                   @"launcher overlay view: accessibility hint");
  cell.accessibilityTraits = UIAccessibilityTraitButton;
}

- (void)setZarSuggestionTitle:(NSString*)title detail:(NSString*)detail {
  _zarSuggestionTitle.text = title;
  _zarSuggestionDetail.text = detail;
  _zarSuggestionCard.accessibilityLabel = title;
  [self updateNoticeGroup];
}

- (void)zarSuggestionTapped:(UIButton*)__unused sender {
  if (_zarSuggestionHandler) {
    _zarSuggestionHandler();
  }
}

- (void)zarSuggestionDismissTapped:(UIButton*)__unused sender {
  [UIView animateWithDuration:0.25
                   animations:^{
                     [self setZarSuggestionTitle:nil detail:nil];
                     [self layoutIfNeeded];
                   }];
  if (_zarSuggestionDismissHandler) {
    _zarSuggestionDismissHandler();
  }
}

- (void)openStikDebugTapped:(UIButton*)__unused sender {
  if (_openStikDebugHandler) {
    _openStikDebugHandler();
  }
}

- (void)setOpenStikDebugHandler:(void (^)(void))handler {
  if (_openStikDebugHandler == handler) {
    return;
  }
  [_openStikDebugHandler release];
  _openStikDebugHandler = [handler copy];
  _jitOpenButton.hidden = _openStikDebugHandler == nil;
}

// Touch opens the menu straight from +; a controller press still goes through importHandler.
- (void)setAddMenu:(UIMenu*)addMenu {
  if (_addMenu == addMenu) {
    return;
  }
  [_addMenu release];
  _addMenu = [addMenu retain];
  _openGameButton.menu = addMenu;
  _openGameButton.showsMenuAsPrimaryAction = addMenu != nil;
  _addBarItem.menu = addMenu;
}

#pragma mark - Focus visuals

- (void)applyActionsEnabledState {
  _settingsButton.enabled = _actionsEnabled;
  _profileButton.enabled = _actionsEnabled;
  _openGameButton.enabled = _actionsEnabled;

  _settingsBarItem.enabled = _actionsEnabled;
  _profileBarItem.enabled = _actionsEnabled;
  _addBarItem.enabled = _actionsEnabled;

  CGFloat actionAlpha = _actionsEnabled ? 1.0 : 0.5;
  _settingsButton.alpha = actionAlpha;
  _profileButton.alpha = actionAlpha;
  _openGameButton.alpha = actionAlpha;
}

- (void)setActionsEnabled:(BOOL)actionsEnabled {
  if (_actionsEnabled == actionsEnabled) {
    return;
  }
  _actionsEnabled = actionsEnabled;
  [self applyActionsEnabledState];
}

- (BOOL)isActionsEnabled {
  return _actionsEnabled;
}

- (void)setButton:(UIButton*)button controllerFocused:(BOOL)focused {
  if (!button) {
    return;
  }
  // Every focusable control is a capsule or a circle.
  button.layer.cornerRadius = CGRectGetHeight(button.bounds) / 2.0;
  button.layer.borderWidth = focused ? 2.0 : 0.0;
  button.layer.borderColor = focused ? [XeniaTheme accent].CGColor : [UIColor clearColor].CGColor;
  button.layer.shadowColor = [XeniaTheme accent].CGColor;
  button.layer.shadowOpacity = focused ? 0.35f : 0.0f;
  button.layer.shadowRadius = focused ? 6.0f : 0.0f;
  button.layer.shadowOffset = CGSizeZero;
}

- (void)clearButtonFocusChrome:(UIButton*)button {
  if (!button) {
    return;
  }
  if (CGRectGetHeight(button.bounds) > 0.0) {
    button.layer.cornerRadius = CGRectGetHeight(button.bounds) / 2.0;
  }
  button.layer.borderWidth = 0.0f;
  button.layer.borderColor = [UIColor clearColor].CGColor;
  button.layer.shadowOpacity = 0.0f;
  button.layer.shadowRadius = 0.0f;
  button.layer.shadowOffset = CGSizeZero;
}

// The views a controller can focus besides the games, with the ring drawn round each one's shape.
- (NSArray<UIView*>*)controllerFocusViews {
  NSMutableArray<UIView*>* views = [NSMutableArray array];
  for (UIView* view in @[ _searchField, _sortButton, _onlineButton, _openGameButton,
                          _settingsButton, _profileButton, _heroPlayButton, _heroMoreButton ]) {
    if (view) {
      [views addObject:view];
    }
  }
  return views;
}

- (UIView*)viewForControllerFocusTarget:(XeniaIOSLauncherFocusTarget)target {
  switch (target) {
    case XeniaIOSLauncherFocusTargetSearch:
      return _searchField;
    case XeniaIOSLauncherFocusTargetSort:
      return _sortButton;
    case XeniaIOSLauncherFocusTargetOnline:
      return _onlineButton;
    case XeniaIOSLauncherFocusTargetImport:
      return _openGameButton;
    case XeniaIOSLauncherFocusTargetSettings:
      return _settingsButton;
    case XeniaIOSLauncherFocusTargetProfile:
      return _profileButton;
    case XeniaIOSLauncherFocusTargetHeroPlay:
      return _heroPlayButton;
    case XeniaIOSLauncherFocusTargetHeroMore:
      return _heroMoreButton;
    default:
      return nil;
  }
}

- (void)setControllerNavigationEnabled:(BOOL)enabled
                           focusTarget:(XeniaIOSLauncherFocusTarget)target {
  BOOL previousLibraryFocusActive = _libraryFocusActive;
  _controllerNavigationEnabled = enabled;
  _libraryFocusActive = enabled && target == XeniaIOSLauncherFocusTargetLibrary;

  UIView* focused = enabled ? [self viewForControllerFocusTarget:target] : nil;
  for (UIView* view in [self controllerFocusViews]) {
    if (view == focused) {
      [self setButton:(UIButton*)view controllerFocused:YES];
    } else {
      [self clearButtonFocusChrome:(UIButton*)view];
    }
  }
  // Upright, Continue Playing and Search scroll with the games: bring them back to be seen.
  if (focused && !_sideLayout &&
      (target == XeniaIOSLauncherFocusTargetHeroPlay ||
       target == XeniaIOSLauncherFocusTargetHeroMore ||
       target == XeniaIOSLauncherFocusTargetSearch || target == XeniaIOSLauncherFocusTargetSort)) {
    [_gamesCollectionView
        setContentOffset:CGPointMake(0.0, -_gamesCollectionView.adjustedContentInset.top)
                animated:YES];
  }

  if (_libraryFocusActive && _focusedGameIndex < 0 && _games.count > 0) {
    [self setFocusedGameIndex:0 scroll:NO];
  }
  if (previousLibraryFocusActive != _libraryFocusActive) {
    [self followHeroAfter:0.15];
  }

  if (previousLibraryFocusActive != _libraryFocusActive && _focusedGameIndex >= 0 &&
      _focusedGameIndex < [self libraryItemCount]) {
    NSIndexPath* focusedPath = [NSIndexPath indexPathForItem:_focusedGameIndex inSection:0];
    [_gamesCollectionView reconfigureItemsAtIndexPaths:@[ focusedPath ]];
  }
}

- (BOOL)controllerShowsHero {
  return _heroGame != nil && _detailGame == nil && !_heroView.hidden;
}

- (BOOL)controllerShowsSearch {
  // A Mac's search is a toolbar item, out of a controller's reach.
  return !_macChrome && !_searchRow.hidden && _searchRow.superview != nil;
}

- (BOOL)searchAvailable {
  return _macChrome ? _games.count > 0 : [self controllerShowsSearch];
}

- (BOOL)controllerSideLayout {
  return _sideLayout;
}

- (BOOL)controllerSearchEditing {
  return _searchField.isFirstResponder || _macSearch.searchBar.searchTextField.isFirstResponder;
}

- (void)endControllerSearch {
  [_searchField resignFirstResponder];
  [_macSearch.searchBar.searchTextField resignFirstResponder];
}

- (UIAlertController*)activateControllerFocusTarget:(XeniaIOSLauncherFocusTarget)target {
  switch (target) {
    case XeniaIOSLauncherFocusTargetSearch:
      if (_macSearch) {
        _macSearch.active = YES;
        [_macSearch.searchBar.searchTextField becomeFirstResponder];
      } else {
        [_searchField becomeFirstResponder];
      }
      return nil;
    case XeniaIOSLauncherFocusTargetOnline:
      [_onlineButton sendActionsForControlEvents:UIControlEventTouchUpInside];
      return nil;
    case XeniaIOSLauncherFocusTargetHeroPlay:
      [self heroPlayTapped:_heroPlayButton];
      return nil;
    case XeniaIOSLauncherFocusTargetHeroMore:
      [self heroMoreTapped:_heroMoreButton];
      return nil;
    case XeniaIOSLauncherFocusTargetSort:
      return [self controllerSheetForMenu:_sortButton.menu
                                    title:NSLocalizedString(@"Sort", @"launcher overlay view: "
                                                                     @"sort sheet title")
                                   source:_sortButton];
    default:
      return nil;
  }
}

// A menu as an action sheet, for a controller, which can't open the menu itself. Its current
// choice is in bold.
- (UIAlertController*)controllerSheetForMenu:(UIMenu*)menu
                                       title:(NSString*)title
                                      source:(UIView*)source {
  UIAlertController* sheet =
      [UIAlertController alertControllerWithTitle:title
                                          message:nil
                                   preferredStyle:XEActionSheetStyle()];
  NSMutableArray<UIMenuElement*>* pending =
      [NSMutableArray arrayWithArray:menu.children ?: @[]];
  while (pending.count) {
    UIMenuElement* element = [[pending.firstObject retain] autorelease];
    [pending removeObjectAtIndex:0];
    if ([element isKindOfClass:[UIMenu class]]) {
      [pending insertObjects:((UIMenu*)element).children
                   atIndexes:[NSIndexSet
                                 indexSetWithIndexesInRange:NSMakeRange(
                                                                0, ((UIMenu*)element)
                                                                       .children.count)]];
      continue;
    }
    if (![element isKindOfClass:[UIAction class]]) {
      continue;
    }
    UIAction* action = (UIAction*)element;
    UIAlertAction* choice = [UIAlertAction
        actionWithTitle:action.title
                  style:(action.attributes & UIMenuElementAttributesDestructive)
                            ? UIAlertActionStyleDestructive
                            : UIAlertActionStyleDefault
                                                   handler:^(UIAlertAction* __unused alert) {
                                                     [action performWithSender:nil target:nil];
                                                   }];
    [sheet addAction:choice];
    if (action.state == UIMenuElementStateOn) {
      sheet.preferredAction = choice;
    }
  }
  [sheet addAction:[UIAlertAction actionWithTitle:NSLocalizedString(@"Cancel", @"Alert button: cancel")
                                            style:UIAlertActionStyleCancel
                                          handler:nil]];
  sheet.popoverPresentationController.sourceView = source;
  sheet.popoverPresentationController.sourceRect = source.bounds;
  return sheet;
}

- (NSArray<UIButton*>*)controllerDetailButtons {
  NSMutableArray<UIButton*>* buttons = [NSMutableArray array];
  if (!_detailGame) {
    return buttons;
  }
  for (UIButton* button in @[ _heroPlayButton, _heroTouchButton, _heroSettingsButton,
                              _detailMoreButton, _heroCompatButton ]) {
    if (button && !button.hidden && button.alpha > 0.01 && button.window) {
      [buttons addObject:button];
    }
  }
  return buttons;
}

- (NSUInteger)controllerDetailButtonCount {
  return [self controllerDetailButtons].count;
}

- (void)setControllerDetailButtonFocus:(NSUInteger)index {
  NSArray<UIButton*>* buttons = [self controllerDetailButtons];
  for (UIButton* button in @[ _heroPlayButton, _heroTouchButton, _heroSettingsButton,
                              _detailMoreButton, _heroCompatButton ]) {
    if (button) {
      [self clearButtonFocusChrome:button];
    }
  }
  if (index < buttons.count) {
    [self setButton:buttons[index] controllerFocused:YES];
  }
}

- (UIAlertController*)activateControllerDetailButton:(NSUInteger)index {
  NSArray<UIButton*>* buttons = [self controllerDetailButtons];
  if (index >= buttons.count) {
    return nil;
  }
  UIButton* button = buttons[index];
  if (button.showsMenuAsPrimaryAction && button.menu) {
    return [self controllerSheetForMenu:button.menu title:_detailGame.title source:button];
  }
  [button sendActionsForControlEvents:UIControlEventTouchUpInside];
  return nil;
}

#pragma mark - Data ingestion

- (void)updateEmptyState {
  if (!_gamesLoaded || _games.count > 0) {
    _gamesCollectionView.backgroundView = nil;
    return;
  }
  if (_gamesCollectionView.backgroundView) {
    return;
  }
  UIContentUnavailableConfiguration* empty = [UIContentUnavailableConfiguration emptyConfiguration];
  empty.image = [UIImage systemImageNamed:@"gamecontroller"];
  empty.text = NSLocalizedString(@"No Games", @"launcher overlay view: empty library title");
  // A Mac plays games where they are.
  empty.secondaryText =
      xe_host_is_mac() ? NSLocalizedString(@"Add games to play them where they are.",
                                           @"launcher overlay view: empty library message (Mac)")
                       : NSLocalizedString(@"Add games with Files or Finder.",
                                           @"launcher overlay view: empty library message");
  // A Mac gets its own default push button (accent bezel, white title) and a plain one beside
  // it, at Mac size; iPhone and iPad keep the white capsule.
  UIButtonConfiguration* importCfg = xe_host_is_mac()
                                         ? [UIButtonConfiguration borderedProminentButtonConfiguration]
                                         : [UIButtonConfiguration filledButtonConfiguration];
  importCfg.title =
      xe_host_is_mac()
          ? NSLocalizedString(@"Add Games…", @"launcher overlay view: button title (Mac)")
          : NSLocalizedString(@"Import Games", @"launcher overlay view: button title");
  if (!xe_host_is_mac()) {
    importCfg.baseBackgroundColor = [XeniaTheme textPrimary];
    importCfg.baseForegroundColor = [XeniaTheme bgPrimary];
    importCfg.cornerStyle = UIButtonConfigurationCornerStyleCapsule;
  }
  empty.button = importCfg;
  XeniaLauncherEmptyStateActionProxy* proxy = _emptyStateProxy;
  empty.buttonProperties.primaryAction =
      [UIAction actionWithHandler:^(__unused UIAction* action) {
        [proxy importGames];
      }];
  UIButtonConfiguration* dashboardCfg = xe_host_is_mac()
                                            ? [UIButtonConfiguration borderedButtonConfiguration]
                                            : [UIButtonConfiguration plainButtonConfiguration];
  dashboardCfg.title = _dashboardTiles.count > 0
                           ? NSLocalizedString(@"Start the Xbox 360 Dashboard",
                                               @"launcher overlay view: button title")
                           : NSLocalizedString(@"Set Up the Xbox 360 Dashboard",
                                               @"launcher overlay view: button title");
  if (!xe_host_is_mac()) {
    dashboardCfg.baseForegroundColor = [XeniaTheme accent];
  }
  empty.secondaryButton = dashboardCfg;
  empty.secondaryButtonProperties.primaryAction =
      [UIAction actionWithHandler:^(__unused UIAction* action) {
        [proxy openDashboard];
      }];
  UIContentUnavailableView* emptyView =
      [[UIContentUnavailableView alloc] initWithConfiguration:empty];
  _gamesCollectionView.backgroundView = emptyView;
  [emptyView release];
}

- (void)setGames:(NSArray<XeniaIOSLauncherGameSnapshot*>*)games {
  // The grid shows `_shownGames`, so the diff runs over what it showed and what it will show.
  const BOOL hadGames = _games != nil;
  // The game the panel previews for the pointer, found again in the new list below.
  XeniaIOSLauncherGameSnapshot* previewGame = [[self gameAtItem:_inspectorPreviewItem] retain];
  NSArray<XeniaIOSLauncherGameSnapshot*>* oldGames = [_shownGames retain];
  const NSInteger oldOffset = [self gameItemOffset];
  [_games release];
  _games = [games copy];
  [_shownGames release];
  _shownGames = [[self shownGamesFrom:_games] copy];
  const NSInteger newOffset = [self gameItemOffset];
  _gamesLoaded = YES;
  [self updateEmptyState];
  [self updateSearchPlaceholder];
  _searchRow.hidden = _games.count == 0;
  [self updateMacShelf];
  [self updateHero];
  [self prefetchBackgroundArt];

  // Pair the games that are in both lists (identity: title id and title) so
  // that only inserted, removed and changed tiles are touched.
  NSOrderedCollectionDifference<XeniaIOSLauncherGameSnapshot*>* diff = [_shownGames
      differenceFromArray:oldGames ?: @[]
              withOptions:0
     usingEquivalenceTest:^BOOL(XeniaIOSLauncherGameSnapshot* a,
                                XeniaIOSLauncherGameSnapshot* b) {
       return xe_snapshot_same_game(a, b);
     }];
  NSMutableIndexSet* removedOld = [NSMutableIndexSet indexSet];
  NSMutableIndexSet* insertedNew = [NSMutableIndexSet indexSet];
  NSMutableArray<NSIndexPath*>* deletes = [NSMutableArray array];
  NSMutableArray<NSIndexPath*>* inserts = [NSMutableArray array];
  for (NSOrderedCollectionChange* change in diff) {
    const BOOL removed = change.changeType == NSCollectionChangeRemove;
    NSIndexPath* path = [NSIndexPath
        indexPathForItem:static_cast<NSInteger>(change.index) + (removed ? oldOffset : newOffset)
               inSection:0];
    if (removed) {
      [removedOld addIndex:change.index];
      [deletes addObject:path];
    } else {
      [insertedNew addIndex:change.index];
      [inserts addObject:path];
    }
  }
  NSMutableArray<NSIndexPath*>* changed = [NSMutableArray array];
  NSInteger newFocus = -1;
  NSUInteger oldIndex = 0;
  NSUInteger newIndex = 0;
  while (oldIndex < oldGames.count && newIndex < _shownGames.count) {
    if ([removedOld containsIndex:oldIndex]) {
      ++oldIndex;
      continue;
    }
    if ([insertedNew containsIndex:newIndex]) {
      ++newIndex;
      continue;
    }
    XeniaIOSLauncherGameSnapshot* before = oldGames[oldIndex];
    XeniaIOSLauncherGameSnapshot* after = _shownGames[newIndex];
    if (xe_snapshot_same_content(before, after)) {
      // Carry the decoded fallback icon over so it is not decoded again.
      if (!after.decodedIcon) {
        after.decodedIcon = before.decodedIcon;
      }
    } else {
      [changed addObject:[NSIndexPath indexPathForItem:static_cast<NSInteger>(newIndex) + newOffset
                                             inSection:0]];
    }
    if (static_cast<NSInteger>(oldIndex) + oldOffset == _focusedGameIndex) {
      newFocus = static_cast<NSInteger>(newIndex) + newOffset;
    }
    ++oldIndex;
    ++newIndex;
  }

  if (_games.count == 0) {
    _focusedGameIndex = -1;
  } else if (newFocus >= 0) {
    _focusedGameIndex = newFocus;
  } else if (_focusedGameIndex < 0 || _focusedGameIndex >= [self libraryItemCount]) {
    _focusedGameIndex = 0;
  }
  if (_inspector && !hadGames && _heroGame) {
    // A Mac's panel opens on the last game played, selected as a click would select it.
    const NSUInteger hero = [_shownGames indexOfObjectIdenticalTo:_heroGame];
    if (hero != NSNotFound && _tilePickedHandler) {
      const NSInteger item = NSInteger(hero) + newOffset;
      _focusedGameIndex = item;
      void (^picked)(NSInteger) = [[_tilePickedHandler copy] autorelease];
      dispatch_async(dispatch_get_main_queue(), ^{
        picked(item);
      });
    }
  }
  if (_inspector) {
    NSUInteger preview = NSNotFound;
    if (previewGame) {
      preview = [_shownGames indexOfObjectPassingTest:^BOOL(XeniaIOSLauncherGameSnapshot* game,
                                                            NSUInteger __unused index,
                                                            BOOL* __unused stop) {
        return xe_snapshot_same_game(game, previewGame);
      }];
    }
    _inspectorPreviewItem = preview == NSNotFound ? -1 : NSInteger(preview) + newOffset;
  }
  [previewGame release];
  [self applyActionsEnabledState];
  [self updateInspector];
  // Every game's chips are read in the background now, the visible ones first, so each cover
  // has them when it scrolls into view.
  for (UICollectionViewCell* visible in _gamesCollectionView.visibleCells) {
    XeniaGameTileCell* cell = (XeniaGameTileCell*)visible;
    if ([cell isKindOfClass:[XeniaGameTileCell class]] && cell.representedTitleId) {
      cell.patchChips = [self patchChipsForTitleId:cell.representedTitleId];
    }
  }
  for (XeniaIOSLauncherGameSnapshot* game in _games) {
    if (game.titleId) {
      [self patchChipsForTitleId:game.titleId];
    }
  }

  if (deletes.count == 0 && inserts.count == 0 && changed.count == 0) {
    // Nothing the grid shows has changed: leave the cells alone.
    [oldGames release];
    return;
  }
  if (!hadGames || !self.window || self.hidden || oldOffset != newOffset) {
    // Not on screen (or first load), or the Dashboard tile came or went: a
    // plain reload is cheaper than a diff.
    [_gamesCollectionView reloadData];
    [oldGames release];
    return;
  }
  UICollectionView* collectionView = _gamesCollectionView;
  [collectionView performBatchUpdates:^{
    [collectionView deleteItemsAtIndexPaths:deletes];
    [collectionView insertItemsAtIndexPaths:inserts];
  }
      completion:^(__unused BOOL finished) {
        if (changed.count > 0) {
          [collectionView reconfigureItemsAtIndexPaths:changed];
        }
      }];
  [oldGames release];
}

- (void)setJITAcquired:(BOOL)acquired {
  BOOL previous_acquired = _jitAcquired;
  _jitAcquired = acquired;

  [self updateNoticeGroup];
  if (previous_acquired != acquired) {
    UIAccessibilityPostNotification(
        UIAccessibilityAnnouncementNotification,
        acquired ? NSLocalizedString(@"JIT is enabled", @"launcher overlay view: user-visible text")
                 : _jitStatusLabel.text);
  }
  [self applyActionsEnabledState];
}

- (void)setJITStatusText:(NSString*)text {
  _jitStatusLabel.text = text ?: @"";
}

- (void)setJITTurnsOnInApp:(BOOL)inApp {
  _jitOpenButton.accessibilityHint =
      inApp ? NSLocalizedString(@"Turns on JIT, or shows how to set it up.",
                                @"launcher overlay view: accessibility hint, built-in JIT")
            : NSLocalizedString(@"Switches to StikDebug to enable JIT.",
                                @"launcher overlay view: accessibility hint");
}

- (void)setMemoryEntitlementEnabled:(BOOL)enabled {
  BOOL previous_enabled = _memoryEntitlementEnabled;
  _memoryEntitlementEnabled = enabled;

  [self updateNoticeGroup];

  if (!enabled && !_memoryStatusLabel.text.length) {
    _memoryStatusLabel.text = xe_memory_entitlement_missing_status_message();
  }
  _memoryWarningCard.accessibilityValue =
      enabled ? NSLocalizedString(@"Increased memory entitlement is enabled",
                                  @"launcher overlay view: accessibility value")
              : _memoryStatusLabel.text;
  if (previous_enabled != enabled) {
    UIAccessibilityPostNotification(
        UIAccessibilityAnnouncementNotification,
        enabled ? NSLocalizedString(@"Increased memory entitlement is enabled",
                                    @"launcher overlay view: user-visible text")
                : _memoryStatusLabel.text);
  }
}

- (void)setMemoryEntitlementStatusText:(NSString*)text {
  _memoryStatusLabel.text = text ?: @"";
  _memoryWarningCard.accessibilityValue = _memoryStatusLabel.text;
}

- (void)setFocusedGameIndex:(NSInteger)index scroll:(BOOL)scroll {
  const NSInteger itemCount = [self libraryItemCount];
  if (itemCount == 0) {
    index = -1;
  } else {
    if (index < 0) {
      index = 0;
    }
    NSInteger maxIndex = itemCount - 1;
    if (index > maxIndex) {
      index = maxIndex;
    }
  }
  NSInteger previous = _focusedGameIndex;
  _focusedGameIndex = index;
  if (_inspectorPreviewItem >= 0) {
    // A selection (a click, the keyboard, a controller) takes the panel back from the pointer.
    _inspectorPreviewItem = -1;
    if (index == previous) {
      [self followHeroAfter:0.0];
    }
  }

  NSMutableArray<NSIndexPath*>* reloadPaths = [NSMutableArray array];
  if (previous >= 0 && previous < itemCount) {
    [reloadPaths addObject:[NSIndexPath indexPathForItem:previous inSection:0]];
  }
  if (_focusedGameIndex >= 0 && _focusedGameIndex < itemCount && _focusedGameIndex != previous) {
    [reloadPaths addObject:[NSIndexPath indexPathForItem:_focusedGameIndex inSection:0]];
  }
  if (reloadPaths.count > 0) {
    [_gamesCollectionView reconfigureItemsAtIndexPaths:reloadPaths];
  }

  if (scroll && _focusedGameIndex >= 0 && _focusedGameIndex < itemCount) {
    NSIndexPath* path = [NSIndexPath indexPathForItem:_focusedGameIndex inSection:0];
    [_gamesCollectionView scrollToItemAtIndexPath:path
                                 atScrollPosition:UICollectionViewScrollPositionCenteredVertically
                                         animated:YES];
  }
  if (_macChrome && _focusedGameIndex != previous) {
    if (_focusedGameIndex >= 0) {
      [self prefetchHeroArtAroundItem:_focusedGameIndex];
    }
    // The panel's name and art follow the selection at once.
    [self followHeroAfter:_inspector ? 0.0 : 0.15];
  }
}

- (NSInteger)focusedGameIndex {
  return _focusedGameIndex;
}

- (void)reloadGames {
  [self reconfigureVisibleGames];
}

// Re-applies cell content to the tiles on screen without recreating them.
- (void)reconfigureVisibleGames {
  NSArray<NSIndexPath*>* visible = _gamesCollectionView.indexPathsForVisibleItems;
  if (visible.count > 0) {
    [_gamesCollectionView reconfigureItemsAtIndexPaths:visible];
  }
}

- (void)updateNoticeCardsForTextSize {
  const bool stacked = xe_uses_accessibility_text(self.traitCollection);
  xe_set_notice_card_stacked(_jitWarningCard, stacked);
  xe_set_notice_card_stacked(_memoryWarningCard, stacked);
  xe_set_notice_card_stacked(_zarSuggestionCard, stacked);
}

// Each notice puts its detail beside the title or under it, from the width it has now.
- (void)fitNoticeCardsToWidth:(CGFloat)width {
  const bool accessibility = xe_uses_accessibility_text(self.traitCollection);
  for (UIView* card in @[ _jitWarningCard, _memoryWarningCard, _zarSuggestionCard ]) {
    xe_fit_notice_card(card, width, accessibility);
  }
}

- (void)layoutTraitsChanged {
  [self updateNoticeCardsForTextSize];
  [self setNeedsLayout];  // The grid's top inset follows the notices' new height.
  [_gamesCollectionView.collectionViewLayout invalidateLayout];
  [self reconfigureVisibleGames];
}

// Reduce Motion or VoiceOver turned on or off: the tiles' names scroll or wrap.
- (void)accessibilityMotionChanged:(NSNotification*)__unused notification {
  [self reconfigureVisibleGames];
}

- (UICollectionView*)gamesCollectionView {
  return _gamesCollectionView;
}

- (BOOL)isOverlayVisible {
  return !self.hidden;
}

- (NSInteger)pageStep {
  NSArray<NSIndexPath*>* visible = _gamesCollectionView.indexPathsForVisibleItems;
  if (visible.count > 0) {
    return visible.count;
  }
  return 6;
}

- (void)refreshChromeForCurrentTraits {
  _jitWarningCard.layer.borderColor = [XeniaTheme border].CGColor;
  _memoryWarningCard.layer.borderColor = [XeniaTheme border].CGColor;
  [self reconfigureVisibleGames];
}

- (void)setOverlayVisible:(BOOL)visible animated:(BOOL)animated {
  if (visible == !self.hidden) {
    return;
  }
  if (!animated) {
    self.hidden = !visible;
    self.alpha = visible ? 1.0 : 0.0;
    return;
  }
  if (visible) {
    self.hidden = NO;
    self.alpha = 0.0;
    [UIView animateWithDuration:0.3
                     animations:^{
                       self.alpha = 1.0;
                     }];
  } else {
    [UIView animateWithDuration:0.3
        animations:^{
          self.alpha = 0.0;
        }
        completion:^(__unused BOOL finished) {
          self.hidden = YES;
          self.alpha = 1.0;
        }];
  }
}

#pragma mark - Grid sizing helpers

- (BOOL)usesCompactLandscapeLayoutForContentSize:(CGSize)contentSize {
  // Landscape with little vertical room: a phone in landscape, or a short
  // Split View / Stage Manager window on iPad. Regular-height windows keep
  // the roomy layout even when they are wider than tall.
  if (contentSize.width <= contentSize.height) {
    return NO;
  }
  return contentSize.height < 430.0f ||
         self.traitCollection.verticalSizeClass == UIUserInterfaceSizeClassCompact;
}

- (NSInteger)columnCountForContentSize:(CGSize)contentSize {
  // A Mac's columns fit between the grid's margins.
  CGFloat contentWidth = _macChrome ? contentSize.width - 2.0 * XELibraryMargin()
                                    : contentSize.width - _gridSideInsets.left -
                                          _gridSideInsets.right;
  BOOL compactLandscape = [self usesCompactLandscapeLayoutForContentSize:contentSize];
  CGFloat gridSpacing = [self interitemSpacingForCollectionView:_gamesCollectionView];
  // Phones in portrait show three covers across, like Photos' and Files' grids.
  const BOOL compactWidth =
      self.traitCollection.horizontalSizeClass == UIUserInterfaceSizeClassCompact;
  // A Mac's grid is Finder's and Music's: covers from 160 pt.
  CGFloat minimumTileWidth = compactLandscape ? 170.0f
                             : xe_host_is_mac() ? 160.0f
                                                : (compactWidth ? 100.0f : 190.0f);
  NSInteger minimumColumns = compactLandscape ? 4 : 2;
  // Wide iPad windows (13-inch, Stage Manager) have room for more columns.
  BOOL wideRegular = !compactLandscape && contentWidth >= 1100.0f &&
                     self.traitCollection.horizontalSizeClass == UIUserInterfaceSizeClassRegular;
  NSInteger maximumColumns = compactLandscape ? 5 : (wideRegular ? 8 : 6);
  // A Mac window can be far wider than any iPad: past the iPad's columns it shows more games
  // rather than larger, softer covers (the box art is 219x300 pixels).
  if (xe_host_is_mac() && !compactLandscape) {
    maximumColumns = NSIntegerMax;
  }

  NSInteger columns = static_cast<NSInteger>(
      floor((contentWidth + gridSpacing) / (minimumTileWidth + gridSpacing)));
  columns = MAX(columns, minimumColumns);
  columns = MIN(columns, maximumColumns);
  return columns;
}

- (NSInteger)columnCount {
  return [self columnCountForContentSize:_gamesCollectionView.bounds.size];
}

- (CGFloat)interitemSpacingForCollectionView:(UICollectionView* __unused)collectionView {
  return _macChrome ? 18.0f : 12.0f;
}

- (CGFloat)lineSpacingForCollectionView:(UICollectionView*)collectionView {
  if (_macChrome) {
    return 22.0f;
  }
  return [self usesCompactLandscapeLayoutForContentSize:collectionView.bounds.size] ? 14.0f : 18.0f;
}

// Footer height under the cover, from the fonts it shows (the title, then the status line in
// xe_status_text's font), so it fits its text at every Dynamic Type size.
- (CGFloat)titleHeightForCollectionView:(UICollectionView*)collectionView {
  BOOL accessibilitySize = xe_uses_accessibility_text(collectionView.traitCollection);
  CGFloat titleLine =
      xe_scaled_system_font(UIFontTextStyleFootnote, 13.5, UIFontWeightSemibold).lineHeight;
  CGFloat metaLine =
      xe_scaled_system_font(UIFontTextStyleCaption1, 12.0, UIFontWeightRegular).lineHeight;
  // Room for the longest title (two lines, three at accessibility sizes) so every tile in a row
  // has the same height; the status follows the title.
  const CGFloat title_lines = accessibilitySize ? 3.0 : 2.0;
  // 7 above the title + title + 1 gap + status.
  return 7.0 + ceil(titleLine * title_lines) + 1.0 + ceil(metaLine);
}

- (CGFloat)tileWidthForCollectionView:(UICollectionView*)collectionView
                              columns:(NSInteger)columns
                     interitemSpacing:(CGFloat)spacing {
  CGFloat contentWidth =
      collectionView.bounds.size.width - _gridTileInsets.left - _gridTileInsets.right;
  CGFloat totalSpacing = spacing * MAX(columns - 1, 0);
  CGFloat availableWidth = MAX(contentWidth - totalSpacing - 2.0 * XELibraryMargin(), 0.0f);
  CGFloat tileWidth = availableWidth / MAX(columns, 1);
  CGFloat screenScale =
      collectionView.window.screen ? collectionView.window.screen.scale : UIScreen.mainScreen.scale;
  tileWidth = floor(tileWidth * screenScale) / screenScale;
  return MAX(tileWidth, 100.0f);
}

#pragma mark - UICollectionViewDataSource

- (NSInteger)collectionView:(UICollectionView* __unused)collectionView
     numberOfItemsInSection:(NSInteger)__unused section {
  return [self libraryItemCount];
}

- (UICollectionViewCell*)collectionView:(UICollectionView*)collectionView
                 cellForItemAtIndexPath:(NSIndexPath*)indexPath {
  XeniaGameTileCell* cell =
      [collectionView dequeueReusableCellWithReuseIdentifier:@"ImportedGameCell"
                                                forIndexPath:indexPath];
  if (!cell.playHandler) {
    // The hover play button plays the tile's game, whichever the reused cell shows now.
    __unsafe_unretained XeniaIOSLauncherOverlayView* unsafe_self = self;
    __unsafe_unretained UICollectionView* unsafe_view = collectionView;
    cell.playHandler = ^(XeniaGameTileCell* tapped) {
      NSIndexPath* path = [unsafe_view indexPathForCell:tapped];
      if (path && path.item < [unsafe_self libraryItemCount]) {
        [unsafe_self playItem:path.item];
      }
    };
  }
  if ([self isDashboardItem:indexPath.item]) {
    [self configureDashboardCell:cell item:indexPath.item];
    xe_ios_system_link_show_online_label(cell.compatPill.superview, 0);
    return cell;
  }
  XeniaIOSLauncherGameSnapshot* game = [self gameAtItem:indexPath.item];
  if (!game) {
    cell.networkMark.hidden = YES;
    cell.titleLabel.text = @"";
    cell.iconView.image = nil;
    cell.contentTypePill.text = @"";
    cell.contentTypePill.hidden = YES;
    cell.compatPill.text = @"";
    cell.compatPill.hidden = YES;
    cell.controllerFocused = NO;
    cell.accessibilityLabel = nil;
    cell.accessibilityValue = nil;
    xe_ios_system_link_show_online_label(cell.compatPill.superview, 0);
    return cell;
  }

  cell.titleLabel.text = game.title;
  cell.discBadge.text =
      game.discCount > 1
          ? [NSString stringWithFormat:NSLocalizedString(@"%lu Discs",
                                                         @"launcher overlay view: badge on a "
                                                         @"game's cover; %lu is the disc count"),
                                       (unsigned long)game.discCount]
          : @"";
  cell.discBadge.hidden = game.discCount <= 1;
  cell.networkMark.hidden = !game.onNetworkFolder;
  cell.contentTypePill.text = game.contentTypeName ?: @"";
  // One line under the title: the status when there is one, otherwise the tag. A reused cell
  // doesn't always lay out again, so this is decided here rather than left to -layoutSubviews.
  cell.contentTypePill.hidden = game.contentTypeName.length == 0 || game.hasCompatInfo;
  cell.contentTypePill.textColor = [XeniaTheme textMuted];
  cell.contentTypePill.backgroundColor = [UIColor clearColor];
  cell.contentTypePill.layer.borderColor = [UIColor clearColor].CGColor;
  if (game.hasCompatInfo) {
    cell.compatPill.attributedText =
        xe_status_text(xe_compat_status_label(game.compatStatus),
                       xe_compat_status_color(game.compatStatus));
    cell.compatPill.backgroundColor = [UIColor clearColor];
    cell.compatPill.layer.borderWidth = 0.0;
    cell.compatPill.layer.borderColor = [UIColor clearColor].CGColor;
    cell.compatPill.hidden = NO;
  } else {
    cell.compatPill.text = @"";
    cell.compatPill.hidden = YES;
  }
  // A Mac's selection keeps its ring without a controller too: the panel shows that game.
  cell.controllerFocused =
      _focusedGameIndex == indexPath.item &&
      ((_controllerNavigationEnabled && _libraryFocusActive) || _inspector != nil);
  cell.patchChips = game.titleId ? [self patchChipsForTitleId:game.titleId] : nil;
  if (_inspector) {
    cell.pointerOver = _hoverItem == indexPath.item;
  }
  NSMutableArray<NSString*>* accessibility_values = [NSMutableArray array];
  if (game.onNetworkFolder) {
    [accessibility_values
        addObject:NSLocalizedString(@"On network folder",
                                    @"launcher overlay view: accessibility value of a game")];
  }
  if (game.contentTypeName.length) {
    [accessibility_values addObject:game.contentTypeName];
  }
  if (cell.discBadge.text.length) {
    [accessibility_values addObject:cell.discBadge.text];
  }
  if (game.hasCompatInfo) {
    [accessibility_values addObject:xe_compat_status_label(game.compatStatus)];
  }
  if (NSString* online = xe_ios_system_link_online_description(game.titleId)) {
    [accessibility_values addObject:online];
  }
  cell.accessibilityLabel =
      game.title.length
          ? game.title
          : NSLocalizedString(@"Untitled game", @"launcher overlay view: accessibility label");
  cell.accessibilityValue = [accessibility_values componentsJoinedByString:@", "];
  cell.accessibilityHint =
      xe_host_is_mac()
          ? NSLocalizedString(@"Opens the game. Control-click for more actions.",
                              @"launcher overlay view: accessibility hint (Mac)")
          : NSLocalizedString(@"Opens the game. Long press for more actions.",
                              @"launcher overlay view: accessibility hint");
  cell.accessibilityTraits = UIAccessibilityTraitButton;

  cell.representedTitleId = game.titleId;
  xe_ios_system_link_show_online_label(cell.compatPill.superview, game.titleId);
  UIImage* cover = game.supportsRemoteArt ? xe_cached_game_art_thumbnail(game.titleId) : nil;
  if (cover) {
    cell.iconView.image = cover;
    if (xe_host_is_mac()) {
      // Decoded for smaller tiles, before the window grew: asks again (needsCover:pixels:).
      [self loadCoverForTitleId:game.titleId collectionView:collectionView];
    }
  } else {
    cell.iconView.image = [self placeholderImageForGame:game];
    if (game.supportsRemoteArt) {
      [self loadCoverForTitleId:game.titleId collectionView:collectionView];
    }
  }
  return cell;
}

#pragma mark - Cover art (off the main thread)

// Longest side, in pixels, to decode covers at: the tile height at screen
// scale, rounded up to a bucket so rotations reuse the same cache entry.
- (CGFloat)coverPixelSizeForCollectionView:(UICollectionView*)collectionView {
  CGSize size = [self collectionView:collectionView
                              layout:collectionView.collectionViewLayout
              sizeForItemAtIndexPath:[NSIndexPath indexPathForItem:0 inSection:0]];
  CGFloat scale =
      collectionView.window.screen ? collectionView.window.screen.scale : UIScreen.mainScreen.scale;
  CGFloat pixels = size.height * scale;
  return MAX(ceil(pixels / 128.0) * 128.0, 384.0);
}

// Placeholder shown until the cover arrives: the game's own icon (decoded once
// off the main thread), then the app icon.
- (UIImage*)placeholderImageForGame:(XeniaIOSLauncherGameSnapshot*)game {
  if (game.decodedIcon) {
    return game.decodedIcon;
  }
  if (game.iconData.length) {
    [self decodeIconForGame:game];
  }
  // The game's name as its cover, drawn once per name and appearance.
  static NSCache<NSString*, UIImage*>* covers = [[NSCache alloc] init];
  NSString* key = [NSString
      stringWithFormat:@"%d|%@",
                       (int)(self.traitCollection.userInterfaceStyle == UIUserInterfaceStyleDark),
                       game.title ?: @""];
  UIImage* cover = [covers objectForKey:key];
  if (!cover) {
    cover = xe_title_cover_art(game.title, self.traitCollection);
    [covers setObject:cover forKey:key];
  }
  return cover;
}

// The game's own icon for the hero, or nil while it is decoded (the hero picks it up then).
- (UIImage*)heroIconForGame:(XeniaIOSLauncherGameSnapshot*)game {
  if (!game.titleId) {
    return nil;
  }
  UIImage* icon = _heroIcons[@(game.titleId)];
  if (!icon && game.iconData.length) {
    [self decodeIconForGame:game];
  }
  return icon;
}

- (void)decodeIconForGame:(XeniaIOSLauncherGameSnapshot*)game {
  NSNumber* key = @(game.titleId);
  if (game.titleId && [_pendingIconDecodes containsObject:key]) {
    return;
  }
  [_pendingIconDecodes addObject:key];
  NSData* data = [game.iconData retain];
  uint32_t titleId = game.titleId;
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    UIImage* decoded = [[UIImage imageWithData:data] imageByPreparingForDisplay];
    [decoded retain];
    dispatch_async(dispatch_get_main_queue(), ^{
      [_pendingIconDecodes removeObject:key];
      if (decoded) {
        if (titleId) {
          _heroIcons[@(titleId)] = decoded;
          // The hero waiting for this icon, with no art of its own.
          if (_heroArtTitleId == titleId && !_heroArt.image) {
            [self setHeroImage:decoded isCover:NO isIcon:YES];
          }
        }
        UIImage* placeholder = xe_placeholder_cover_art(decoded, self.traitCollection);
        for (XeniaIOSLauncherGameSnapshot* candidate in _games) {
          if (candidate.titleId == titleId && candidate.iconData.length &&
              !candidate.decodedIcon) {
            candidate.decodedIcon = placeholder;
          }
        }
        [self reconfigureVisibleGamesWithTitleId:titleId];
      }
      [decoded release];
      [data release];
    });
  });
}

- (void)reconfigureVisibleGamesWithTitleId:(uint32_t)titleId {
  NSMutableArray<NSIndexPath*>* paths = [NSMutableArray array];
  for (NSIndexPath* path in _gamesCollectionView.indexPathsForVisibleItems) {
    if ([self gameAtItem:path.item].titleId == titleId) {
      [paths addObject:path];
    }
  }
  if (paths.count > 0) {
    [_gamesCollectionView reconfigureItemsAtIndexPaths:paths];
  }
}

// No cover in the cache yet, or, on a Mac, one decoded for smaller tiles: there covers are scaled
// up to the tile's size as they are decoded (xe_load_game_art_thumbnail), so a window that grew
// asks again. Elsewhere covers are never scaled up and any cached one does.
- (BOOL)needsCover:(UIImage*)cover pixels:(CGFloat)pixels {
  if (!cover) {
    return YES;
  }
  return xe_host_is_mac() && MAX(cover.size.width, cover.size.height) * cover.scale < pixels;
}

// Decodes the cover for `titleId` on a background queue, downloading it first
// when it is not on disk. The block retains the overlay until it finishes.
- (void)loadCoverForTitleId:(uint32_t)titleId collectionView:(UICollectionView*)collectionView {
  NSNumber* key = @(titleId);
  if (!titleId || [_pendingArtLoads containsObject:key]) {
    return;
  }
  CGFloat pixels = [self coverPixelSizeForCollectionView:collectionView];
  if (![self needsCover:xe_cached_game_art_thumbnail(titleId) pixels:pixels]) {
    return;
  }
  [_pendingArtLoads addObject:key];
  xe_load_game_art_thumbnail(titleId, pixels, ^(UIImage* image) {
    if (image) {
      [_pendingArtLoads removeObject:key];
      [self refreshVisibleCoversLoading:NO];
      return;
    }
    // Nothing on disk yet: download, then decode what arrived.
    xe_fetch_game_art(titleId, ^(UIImage* fetched) {
      if (!fetched) {
        [_pendingArtLoads removeObject:key];
        [self retryCoversAt:xe_game_art_retry_date(titleId)];
        return;
      }
      xe_load_game_art_thumbnail(titleId, pixels, ^(UIImage* decoded) {
        [_pendingArtLoads removeObject:key];
        if (decoded) {
          [self refreshVisibleCoversLoading:NO];
        }
      });
    });
  });
}

// A failed download is held back until |date| (xe_fetch_art's backoff), and only scrolling asked
// for it again after that: the tiles on screen then are asked for again at the earliest such date,
// with one timer. A title still held back then sets the timer to its own date.
- (void)retryCoversAt:(NSDate*)date {
  if (!date) {
    return;
  }
  const CFAbsoluteTime when = date.timeIntervalSinceReferenceDate + 0.25;
  if (_coverRetryAt > 0 && _coverRetryAt <= when) {
    return;
  }
  _coverRetryAt = when;
  [self retain];
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW,
                               int64_t(MAX(when - CFAbsoluteTimeGetCurrent(), 0.0) * NSEC_PER_SEC)),
                 dispatch_get_main_queue(), ^{
                   if (_coverRetryAt == when) {
                     _coverRetryAt = 0;
                     // Hidden while a game runs: setHidden: refreshes the covers when it's back.
                     if (self.window && !self.hidden) {
                       [self refreshVisibleCoversLoading:YES];
                     }
                   }
                   [self release];
                 });
}

// A cover fetched for anyone (the dashboard, the hero card, an earlier tile whose fetch this one
// had given up on) goes on the tiles showing its title.
- (void)coverDidArrive:(NSNotification*)notification {
  const uint32_t titleId = [notification.object unsignedIntValue];
  if (titleId && _gamesCollectionView) {
    [self loadCoverForTitleId:titleId collectionView:_gamesCollectionView];
  }
  if (_inspector && titleId && [self gameAtItem:[self inspectorItem]].titleId == titleId) {
    [self updateInspector];
  }
}

// Puts the cached cover on every visible tile that isn't showing it, and with |load| starts loading
// the ones that aren't cached. Tiles are matched by the title they show, not by index path: a cover
// that lands while the grid is mid-update or mid-rotation would otherwise miss its tile, which then
// kept its placeholder with the cover sitting in the cache.
- (void)refreshVisibleCoversLoading:(BOOL)load {
  for (UICollectionViewCell* visible in _gamesCollectionView.visibleCells) {
    if (![visible isKindOfClass:[XeniaGameTileCell class]]) {
      continue;
    }
    XeniaGameTileCell* cell = (XeniaGameTileCell*)visible;
    const uint32_t titleId = cell.representedTitleId;
    if (!titleId) {
      continue;
    }
    UIImage* cover = xe_cached_game_art_thumbnail(titleId);
    if (cover) {
      if (cell.iconView.image != cover) {
        cell.iconView.image = cover;
      }
      if (!load || ![self needsCover:cover pixels:_coverPixels]) {
        continue;
      }
    }
    if (!load) {
      continue;
    }
    for (XeniaIOSLauncherGameSnapshot* game in _shownGames) {
      if (game.titleId == titleId) {
        if (game.supportsRemoteArt) {
          [self loadCoverForTitleId:titleId collectionView:_gamesCollectionView];
        }
        break;
      }
    }
  }
}

// After the grid has laid out its new tiles.
- (void)refreshVisibleCoversSoon {
  [self retain];
  dispatch_async(dispatch_get_main_queue(), ^{
    [self refreshVisibleCoversLoading:YES];
    [self release];
  });
}

#pragma mark - UICollectionViewDataSourcePrefetching

- (void)collectionView:(UICollectionView*)collectionView
    prefetchItemsAtIndexPaths:(NSArray<NSIndexPath*>*)indexPaths {
  for (NSIndexPath* path in indexPaths) {
    XeniaIOSLauncherGameSnapshot* game = [self gameAtItem:path.item];
    if (game.supportsRemoteArt) {
      [self loadCoverForTitleId:game.titleId collectionView:collectionView];
    }
  }
}

#pragma mark - UICollectionViewDelegate

// A tile the grid made ahead of scrolling (cell prefetching) isn't among the visible cells, so a
// cover that landed after it was made missed it (refreshVisibleCoversLoading:) and it came on screen
// with its placeholder. It gets the cover as it comes on screen: one cache lookup.
- (void)collectionView:(UICollectionView*)collectionView
       willDisplayCell:(UICollectionViewCell*)cell
    forItemAtIndexPath:(NSIndexPath*)__unused indexPath {
  if (collectionView != _gamesCollectionView || ![cell isKindOfClass:[XeniaGameTileCell class]]) {
    return;
  }
  XeniaGameTileCell* tile = (XeniaGameTileCell*)cell;
  UIImage* cover = xe_cached_game_art_thumbnail(tile.representedTitleId);
  if (cover && tile.iconView.image != cover) {
    tile.iconView.image = cover;
  }
}

- (void)collectionView:(UICollectionView*)collectionView
    didSelectItemAtIndexPath:(NSIndexPath*)indexPath {
  [collectionView deselectItemAtIndexPath:indexPath animated:YES];
  if (indexPath.item < 0 || indexPath.item >= [self libraryItemCount]) {
    return;
  }
  [self pickTileItem:indexPath.item];
  if (!xe_host_is_mac()) {
    [self playItem:indexPath.item];
  }
}

- (void)pickTileItem:(NSInteger)item {
  if (_tilePickedHandler) {
    _tilePickedHandler(item);
  } else {
    [self setFocusedGameIndex:item scroll:NO];
  }
}

- (void)playItem:(NSInteger)item {
  if ([self isDashboardItem:item]) {
    [self openDashboardTile:[self dashboardTileAtItem:item]];
    return;
  }
  if (_gameLaunchedHandler) {
    const NSInteger gameIndex = [self gameIndexForItem:item];
    if (gameIndex >= 0) {
      _gameLaunchedHandler(static_cast<NSUInteger>(gameIndex));
    }
  }
}

- (void)tileDoubleClicked:(UITapGestureRecognizer*)click {
  NSIndexPath* indexPath =
      [_gamesCollectionView indexPathForItemAtPoint:[click locationInView:_gamesCollectionView]];
  if (click.state == UIGestureRecognizerStateRecognized && indexPath &&
      indexPath.item < [self libraryItemCount]) {
    [self playItem:indexPath.item];
  }
}

// Holding a tile does what X does on a controller: it opens the game's page (the tile becomes the
// hero, which expands into the page), or System Software for the Dashboard. There is no
// long-press menu; everything it held lives on the game page.
- (void)tileHeld:(UILongPressGestureRecognizer*)hold {
  if (hold.state == UIGestureRecognizerStateBegan) {
    [self openTilePageAtGesture:hold];
  }
}

// A right-click opens the tile's menu.
- (void)tileSecondaryClicked:(UITapGestureRecognizer*)click {
  const CGPoint point = [click locationInView:_gamesCollectionView];
  NSIndexPath* indexPath = [_gamesCollectionView indexPathForItemAtPoint:point];
  if (click.state != UIGestureRecognizerStateRecognized || !indexPath ||
      indexPath.item >= [self libraryItemCount]) {
    return;
  }
  [_tileMenu presentEditMenuWithConfiguration:[UIEditMenuConfiguration
                                                  configurationWithIdentifier:nil
                                                                  sourcePoint:point]];
}

- (UIMenu*)editMenuInteraction:(UIEditMenuInteraction*)__unused interaction
          menuForConfiguration:(UIEditMenuConfiguration*)configuration
              suggestedActions:(NSArray<UIMenuElement*>*)__unused suggested_actions {
  NSIndexPath* indexPath = [_gamesCollectionView indexPathForItemAtPoint:configuration.sourcePoint];
  const NSInteger item = indexPath ? indexPath.item : NSNotFound;
  if (item >= [self libraryItemCount]) {
    return nil;
  }
  // The Mac opens this menu on a right-click by itself, so the tile is picked here rather than
  // in the click's handler, which then never runs.
  [self pickTileItem:item];
  __unsafe_unretained XeniaIOSLauncherOverlayView* unsafe_self = self;
  if ([self isDashboardItem:item]) {
    return [UIMenu menuWithChildren:@[
      [UIAction actionWithTitle:NSLocalizedString(@"Open Dashboard",
                                                  @"Library tile menu: starts the Dashboard")
                          image:[UIImage systemImageNamed:@"play.fill"]
                     identifier:nil
                        handler:^(__kindof UIAction* __unused action) {
                          [unsafe_self openDashboardTile:[unsafe_self dashboardTileAtItem:item]];
                        }],
      [UIAction
          actionWithTitle:NSLocalizedString(@"Copy Launch Link", @"Library game panel: more menu")
                    image:[UIImage systemImageNamed:@"link"]
               identifier:nil
                  handler:^(__kindof UIAction* __unused action) {
                    [unsafe_self->_host copyDashboardLaunchURL];
                  }],
      [UIAction actionWithTitle:NSLocalizedString(@"System Software…",
                                                  @"Library tile menu: the System Software page")
                          image:[UIImage systemImageNamed:@"square.stack.3d.up"]
                     identifier:nil
                        handler:^(__kindof UIAction* __unused action) {
                          if (unsafe_self->_dashboardSystemSoftwareHandler) {
                            unsafe_self->_dashboardSystemSoftwareHandler();
                          }
                        }],
    ]];
  }
  const NSInteger gameIndex = [self gameIndexForItem:item];
  return gameIndex >= 0 && _gameMenuProvider
             ? _gameMenuProvider(static_cast<NSUInteger>(gameIndex))
             : nil;
}

- (void)openTilePageAtGesture:(UIGestureRecognizer*)gesture {
  NSIndexPath* indexPath =
      [_gamesCollectionView indexPathForItemAtPoint:[gesture locationInView:_gamesCollectionView]];
  if (!indexPath || indexPath.item >= [self libraryItemCount]) {
    return;
  }
  [self setFocusedGameIndex:indexPath.item scroll:NO];
  UIImpactFeedbackGenerator* haptic = [[[UIImpactFeedbackGenerator alloc]
      initWithStyle:UIImpactFeedbackStyleMedium] autorelease];
  if ([self isDashboardItem:indexPath.item]) {
    if (_dashboardSystemSoftwareHandler) {
      [haptic impactOccurredAtLocation:[gesture locationInView:self]];
      _dashboardSystemSoftwareHandler();
    }
    return;
  }
  const NSInteger gameIndex = [self gameIndexForItem:indexPath.item];
  if (gameIndex >= 0 && _gameActionsHandler) {
    [haptic impactOccurredAtLocation:[gesture locationInView:self]];
    _gameActionsHandler(static_cast<NSUInteger>(gameIndex));
  }
}

#pragma mark - UICollectionViewDelegateFlowLayout

- (CGSize)collectionView:(UICollectionView*)collectionView
                    layout:(UICollectionViewLayout* __unused)collectionViewLayout
    sizeForItemAtIndexPath:(NSIndexPath* __unused)indexPath {
  NSInteger columns = [self columnCountForContentSize:collectionView.bounds.size];
  CGFloat spacing = [self interitemSpacingForCollectionView:collectionView];
  CGFloat tileWidth = [self tileWidthForCollectionView:collectionView
                                               columns:columns
                                      interitemSpacing:spacing];
  CGFloat imageHeight = ceil(tileWidth * kCoverAspect);
  return CGSizeMake(tileWidth, imageHeight + [self titleHeightForCollectionView:collectionView]);
}

- (CGFloat)collectionView:(UICollectionView*)collectionView
                                      layout:(UICollectionViewLayout* __unused)collectionViewLayout
    minimumInteritemSpacingForSectionAtIndex:(NSInteger)__unused section {
  return [self interitemSpacingForCollectionView:collectionView];
}

- (CGFloat)collectionView:(UICollectionView*)collectionView
                                 layout:(UICollectionViewLayout* __unused)collectionViewLayout
    minimumLineSpacingForSectionAtIndex:(NSInteger)__unused section {
  return [self lineSpacingForCollectionView:collectionView];
}

- (UIEdgeInsets)collectionView:(UICollectionView*)collectionView
                        layout:(UICollectionViewLayout* __unused)collectionViewLayout
        insetForSectionAtIndex:(NSInteger)__unused section {
  NSInteger columns = [self columnCountForContentSize:collectionView.bounds.size];
  CGFloat spacing = [self interitemSpacingForCollectionView:collectionView];
  CGFloat tileWidth = [self tileWidthForCollectionView:collectionView
                                               columns:columns
                                      interitemSpacing:spacing];
  CGFloat consumedWidth = tileWidth * columns + spacing * MAX(columns - 1, 0);
  CGFloat remainder = MAX(collectionView.bounds.size.width - _gridTileInsets.left -
                              _gridTileInsets.right - consumedWidth,
                          0.0f);
  CGFloat screenScale =
      collectionView.window.screen ? collectionView.window.screen.scale : UIScreen.mainScreen.scale;
  CGFloat leftInset = floor((remainder * 0.5f) * screenScale) / screenScale;
  CGFloat rightInset = MAX(remainder - leftInset, 0.0f);
  return UIEdgeInsetsMake(0.0f, leftInset + _gridTileInsets.left, 0.0f,
                          rightInset + _gridTileInsets.right);
}

@end
