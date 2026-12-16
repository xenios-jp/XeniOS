/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_UI_IOS_GAME_TILE_CELL_H_
#define XENIA_UI_IOS_GAME_TILE_CELL_H_

#import <UIKit/UIKit.h>

#include <cstdint>

#include "xenia/ui/ios/shared/ios_theme.h"

@class XeniaPatchChips;

// Collection-view cell for the launcher's library: card with cover artwork,
// title and optional compatibility pill. Border, shadow and focus ring follow
// the cell's configuration state (focus, highlight, controller focus) and
// resolve their colors against the state's trait collection.
@interface XeniaGameTileCell : UICollectionViewCell
@property(nonatomic, strong) UIView* cardView;
@property(nonatomic, strong) UIImageView* iconView;
@property(nonatomic, strong) UILabel* titleLabel;
// Before the line under the title, for a game on a network folder.
@property(nonatomic, strong) UIImageView* networkMark;
@property(nonatomic, strong) XeniaPaddedLabel* contentTypePill;
@property(nonatomic, strong) XeniaPaddedLabel* compatPill;
// "2 Discs" in the cover's top corner; hidden for single-disc games.
@property(nonatomic, strong) XeniaPaddedLabel* discBadge;
@property(nonatomic, assign) BOOL controllerFocused;
// A Mac's chips at the foot of the cover: the patches that are on (ios_patch_kinds.h). Nil for
// none.
@property(nonatomic, retain) XeniaPatchChips* patchChips;
// A Mac's pointer is over the tile: the cover brightens and shows a play button.
@property(nonatomic, assign) BOOL pointerOver;
// A click on that play button; the tile passes itself.
@property(nonatomic, copy) void (^playHandler)(XeniaGameTileCell* cell);
// Title id of the game the cell currently shows (0 when none). Lets async
// artwork loads check that the cell has not been reused.
@property(nonatomic, assign) uint32_t representedTitleId;
@end

#endif  // XENIA_UI_IOS_GAME_TILE_CELL_H_
