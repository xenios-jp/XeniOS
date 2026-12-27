/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#import "xenia/ui/ios/touch/touch_layout_library_controller_ios.h"

#import "xenia/ui/ios/shared/ios_theme.h"
#import "xenia/ui/ios/shared/ios_theme_controls.h"
#import "xenia/ui/ios/touch/touch_layout_ui_coordinator_ios.h"

namespace {

UIContextualAction* SwipeAction(NSString* title, UIColor* color, dispatch_block_t handler,
                                UIContextualActionStyle style = UIContextualActionStyleNormal) {
  UIContextualAction* action = [UIContextualAction
      contextualActionWithStyle:style
                          title:title
                        handler:^(__unused UIContextualAction* swipe, __unused UIView* source_view,
                                  void (^completion_handler)(BOOL)) {
                          handler();
                          completion_handler(YES);
                        }];
  action.backgroundColor = color;
  return action;
}

UIAction* MenuAction(NSString* title, NSString* symbol, dispatch_block_t handler) {
  return [UIAction actionWithTitle:title
                             image:[UIImage systemImageNamed:symbol]
                        identifier:nil
                           handler:^(__unused UIAction* action) {
                             handler();
                           }];
}

}  // namespace

@implementation XeniaTouchLayoutLibraryTableController {
  NSArray<XeniaTouchLayoutLibraryItem*>* items_;
  NSString* current_layout_local_id_;
  XeniaTouchLayoutLibraryFilter filter_;
  XeniaIOSTouchLayoutUICoordinator* coordinator_;
}

- (instancetype)initWithCoordinator:(XeniaIOSTouchLayoutUICoordinator*)coordinator {
  if ((self = [super init])) {
    coordinator_ = coordinator;
  }
  return self;
}

- (void)dealloc {
  [current_layout_local_id_ release];
  [items_ release];
  [super dealloc];
}

- (void)setItems:(NSArray<XeniaTouchLayoutLibraryItem*>*)items
    currentLayoutLocalID:(NSString*)currentLayoutLocalID {
  [items_ release];
  items_ = [items copy];
  [current_layout_local_id_ release];
  current_layout_local_id_ = [currentLayoutLocalID copy];
}

- (void)setFilter:(XeniaTouchLayoutLibraryFilter)filter {
  filter_ = filter;
}

- (BOOL)itemMatchesCurrentFilter:(XeniaTouchLayoutLibraryItem*)item {
  switch (filter_) {
    case XeniaTouchLayoutLibraryFilterOfficial:
      return item.official;
    case XeniaTouchLayoutLibraryFilterSaved:
      return !item.official;
    case XeniaTouchLayoutLibraryFilterFavorites:
      return item.isFavorite || item.isDefaultForCurrentTitle || item.isDefaultForAllGames;
  }
  return YES;
}

- (XeniaTouchLayoutLibraryItem*)currentLayoutItem {
  if (!current_layout_local_id_.length) {
    return nil;
  }
  for (XeniaTouchLayoutLibraryItem* item in items_) {
    if ([item.localID isEqualToString:current_layout_local_id_]) {
      return item;
    }
  }
  return nil;
}

- (NSArray<XeniaTouchLayoutLibraryItem*>*)filteredLayoutItems {
  NSMutableArray<XeniaTouchLayoutLibraryItem*>* filtered = [NSMutableArray array];
  for (XeniaTouchLayoutLibraryItem* item in items_) {
    if (current_layout_local_id_.length &&
        [item.localID isEqualToString:current_layout_local_id_]) {
      continue;
    }
    if ([self itemMatchesCurrentFilter:item]) {
      [filtered addObject:item];
    }
  }
  return filtered;
}

- (NSInteger)tableView:(UITableView* __unused)tableView
    numberOfRowsInSection:(NSInteger)__unused section {
  return static_cast<NSInteger>(([self currentLayoutItem] ? 1 : 0) +
                                [self filteredLayoutItems].count);
}

- (CGFloat)tableView:(UITableView* __unused)tableView
    heightForHeaderInSection:(NSInteger)__unused section {
  return 0.01f;
}

- (CGFloat)tableView:(UITableView* __unused)tableView
    heightForFooterInSection:(NSInteger)__unused section {
  return 0.01f;
}

- (void)configureCell:(XeniaTouchLayoutLibraryRowCell*)cell
              forItem:(XeniaTouchLayoutLibraryItem*)item {
  cell.overlayTitleLabel.text = item.displayName ?: item.localID;
  NSMutableArray<NSString*>* subtitle_parts = [NSMutableArray array];
  [subtitle_parts
      addObject:(item.official
                     ? NSLocalizedString(@"Official preset",
                                         @"Layout library row detail: layout bundled with the app")
                     : NSLocalizedString(@"Saved local copy",
                                         @"Layout library row detail: layout the user saved"))];
  if (item.author.length > 0) {
    [subtitle_parts addObject:item.author];
  }
  if (item.isDefaultForCurrentTitle) {
    [subtitle_parts
        addObject:NSLocalizedString(@"Default for this game", @"Layout library row detail")];
  }
  if (item.isDefaultForAllGames) {
    [subtitle_parts
        addObject:NSLocalizedString(@"Default for all games", @"Layout library row detail")];
  }
  if (item.isFavorite) {
    [subtitle_parts addObject:NSLocalizedString(@"Favorite", @"Layout library row detail")];
  }
  if (current_layout_local_id_.length &&
      [item.localID isEqualToString:current_layout_local_id_]) {
    [subtitle_parts
        addObject:NSLocalizedString(@"Active", @"Layout library row detail: the layout in use")];
  }
  cell.overlaySubtitleLabel.text = [subtitle_parts componentsJoinedByString:@" • "];
  [cell setShowsCheckmark:[item.localID isEqualToString:current_layout_local_id_]];
  [cell setThumbnailImage:item.thumbnail];
  [cell setShowsDefaultBadge:item.isDefaultForCurrentTitle ||
                             item.isDefaultForAllGames || item.isFavorite];
}

- (UITableViewCell*)tableView:(UITableView*)tableView
        cellForRowAtIndexPath:(NSIndexPath*)indexPath {
  static NSString* const kTouchLayoutLibraryCellIdentifier = @"XeniaTouchLayoutLibraryCell";
  XeniaTouchLayoutLibraryRowCell* cell =
      [tableView dequeueReusableCellWithIdentifier:kTouchLayoutLibraryCellIdentifier];
  if (!cell) {
    cell = [[[XeniaTouchLayoutLibraryRowCell alloc] initWithStyle:UITableViewCellStyleSubtitle
                                                  reuseIdentifier:kTouchLayoutLibraryCellIdentifier]
        autorelease];
  }

  cell.overlayTitleLabel.textColor = [[UIColor whiteColor] colorWithAlphaComponent:0.96];
  cell.overlaySubtitleLabel.textColor = [[UIColor whiteColor] colorWithAlphaComponent:0.64];
  cell.overlayTitleLabel.text = @"";
  cell.overlaySubtitleLabel.text = @"";
  cell.selectionStyle = UITableViewCellSelectionStyleDefault;
  [cell setShowsDisclosure:NO];
  [cell setShowsCheckmark:NO];
  [cell setThumbnailImage:nil];
  [cell setShowsDefaultBadge:NO];

  XeniaTouchLayoutLibraryItem* item = [self layoutItemAtIndexPath:indexPath];
  if (item) {
    [self configureCell:cell forItem:item];
  }

  return cell;
}

- (void)tableView:(UITableView*)tableView didSelectRowAtIndexPath:(NSIndexPath*)indexPath {
  [tableView deselectRowAtIndexPath:indexPath animated:YES];

  XeniaTouchLayoutLibraryItem* item = [self layoutItemAtIndexPath:indexPath];
  if (!item) {
    return;
  }
  [current_layout_local_id_ release];
  current_layout_local_id_ = [item.localID copy];
  [coordinator_ applyLayoutWithLocalID:item.localID];
  [tableView reloadData];
}

- (XeniaTouchLayoutLibraryItem*)layoutItemAtIndexPath:(NSIndexPath*)indexPath {
  NSInteger filtered_row = indexPath.row;
  XeniaTouchLayoutLibraryItem* active_item = [self currentLayoutItem];
  if (active_item) {
    if (filtered_row == 0) {
      return active_item;
    }
    --filtered_row;
  }
  NSArray<XeniaTouchLayoutLibraryItem*>* filtered = [self filteredLayoutItems];
  if (filtered_row >= static_cast<NSInteger>(filtered.count)) {
    return nil;
  }
  return [filtered objectAtIndex:filtered_row];
}

- (UISwipeActionsConfiguration*)tableView:(UITableView*)__unused tableView
    trailingSwipeActionsConfigurationForRowAtIndexPath:(NSIndexPath*)indexPath {
  XeniaTouchLayoutLibraryItem* item = [self layoutItemAtIndexPath:indexPath];
  if (!item) {
    return nil;
  }

  NSString* local_id = item.localID;
  XeniaIOSTouchLayoutUICoordinator* coordinator = coordinator_;
  NSMutableArray<UIContextualAction*>* actions = [NSMutableArray array];
  [actions
      addObject:SwipeAction(NSLocalizedString(@"Export", @"Swipe action in the layout library"),
                            [XeniaTheme touchTintSky], ^{
                              [coordinator exportLayoutWithLocalID:local_id];
                            })];
  if (!item.official) {
    [actions
        addObject:SwipeAction(NSLocalizedString(@"Rename", @"Swipe action in the layout library"),
                              [[UIColor whiteColor] colorWithAlphaComponent:0.32], ^{
                                [coordinator renameLayoutWithLocalID:local_id];
                              })];
    [actions addObject:SwipeAction(
                           NSLocalizedString(@"Delete", @"Swipe action in the layout library"),
                           [XeniaTheme statusError],
                           ^{
                             [coordinator deleteLayoutWithLocalID:local_id];
                           },
                           UIContextualActionStyleDestructive)];
  }

  UISwipeActionsConfiguration* configuration =
      [UISwipeActionsConfiguration configurationWithActions:actions];
  configuration.performsFirstActionWithFullSwipe = NO;
  return configuration;
}

- (UISwipeActionsConfiguration*)tableView:(UITableView*)__unused tableView
    leadingSwipeActionsConfigurationForRowAtIndexPath:(NSIndexPath*)indexPath {
  XeniaTouchLayoutLibraryItem* item = [self layoutItemAtIndexPath:indexPath];
  if (!item) {
    return nil;
  }

  NSString* local_id = item.localID;
  const BOOL favorite = item.isFavorite;
  XeniaIOSTouchLayoutUICoordinator* coordinator = coordinator_;
  UISwipeActionsConfiguration* configuration =
      [UISwipeActionsConfiguration configurationWithActions:@[
        SwipeAction(
            favorite ? NSLocalizedString(@"Unfavorite", @"Swipe action in the layout library")
                     : NSLocalizedString(@"Favorite", @"Swipe action in the layout library"),
            favorite ? [[UIColor whiteColor] colorWithAlphaComponent:0.32] : [XeniaTheme accent],
            ^{
              [coordinator setLayoutFavoriteWithLocalID:local_id favorite:!favorite];
            }),
        SwipeAction(NSLocalizedString(@"All Games",
                                      @"Swipe action in the layout library: use for all games"),
                    [XeniaTheme touchTintMint],
                    ^{
                      [coordinator setLayoutDefaultForAllGamesWithLocalID:local_id];
                    }),
      ]];
  configuration.performsFirstActionWithFullSwipe = NO;
  return configuration;
}

- (UIContextMenuConfiguration*)tableView:(UITableView*)__unused tableView
    contextMenuConfigurationForRowAtIndexPath:(NSIndexPath*)indexPath
                                        point:(CGPoint)__unused point {
  XeniaTouchLayoutLibraryItem* item = [self layoutItemAtIndexPath:indexPath];
  if (!item) {
    return nil;
  }

  NSString* local_id = item.localID;
  const BOOL official = item.official;
  const BOOL favorite = item.isFavorite;
  XeniaIOSTouchLayoutUICoordinator* coordinator = coordinator_;
  return [UIContextMenuConfiguration
      configurationWithIdentifier:nil
                  previewProvider:nil
                   actionProvider:^UIMenu*(__unused NSArray<UIMenuElement*>* suggested_actions) {
                     NSMutableArray<UIMenuElement*>* actions = [NSMutableArray array];
                     [actions
                         addObject:MenuAction(
                                       NSLocalizedString(
                                           @"Use for This Game",
                                           @"Context menu item in the layout library"),
                                       @"checkmark.circle", ^{
                                         [coordinator
                                             setLayoutDefaultForCurrentTitleWithLocalID:local_id];
                                       })];
                     [actions addObject:MenuAction(
                                            NSLocalizedString(
                                                @"Use for All Games",
                                                @"Context menu item in the layout library"),
                                            @"star.circle", ^{
                                              [coordinator
                                                  setLayoutDefaultForAllGamesWithLocalID:local_id];
                                            })];
                     [actions
                         addObject:MenuAction(
                                       favorite ? NSLocalizedString(
                                                      @"Unfavorite",
                                                      @"Context menu item in the layout library")
                                                : NSLocalizedString(
                                                      @"Favorite",
                                                      @"Context menu item in the layout library"),
                                       @"star", ^{
                                         [coordinator setLayoutFavoriteWithLocalID:local_id
                                                                          favorite:!favorite];
                                       })];
                     [actions addObject:MenuAction(NSLocalizedString(
                                                       @"Export",
                                                       @"Context menu item in the layout library"),
                                                   @"square.and.arrow.up", ^{
                                                     [coordinator exportLayoutWithLocalID:local_id];
                                                   })];
                     if (!official) {
                       [actions
                           addObject:MenuAction(
                                         NSLocalizedString(
                                             @"Rename", @"Context menu item in the layout library"),
                                         @"pencil", ^{
                                           [coordinator renameLayoutWithLocalID:local_id];
                                         })];
                       UIAction* delete_action = MenuAction(
                           NSLocalizedString(@"Delete", @"Context menu item in the layout library"),
                           @"trash", ^{
                             [coordinator deleteLayoutWithLocalID:local_id];
                           });
                       delete_action.attributes = UIMenuElementAttributesDestructive;
                       [actions addObject:delete_action];
                     }
                     return [UIMenu menuWithTitle:@"" children:actions];
                   }];
}

@end
